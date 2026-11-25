#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "task_context.hpp"
#include "build_guard.hpp"
#include "build_adapter.hpp"
#include "MinHook.h"
#include <array>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void check(bool value,const char* why) {
    if(!value){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}
}
template<class T> static void put(void* p,std::size_t off,T value) {
    std::memcpy(static_cast<std::byte*>(p)+off,&value,sizeof(value));
}
template<class T> static T get(const void* p,std::size_t off) {
    T value;std::memcpy(&value,static_cast<const std::byte*>(p)+off,sizeof(value));return value;
}
using Context=std::array<std::byte,56>;
// Set from the reviewed build whose getter matches the fixture, before any model is used.
static smt::TaskContextLayout layout{};
struct Model {
    alignas(8) std::array<std::byte,0x10700> tls;
    alignas(8) std::array<std::byte,64> manager;
    alignas(8) Context allocated,existing,alternate;
    void* vector[1]{tls.data()};
    unsigned allocations=0,registrations=0,fallbacks=0;
    bool replace_on_registration=false;

    void reset(std::uint32_t flags,unsigned pointer_kind,bool replace) {
        tls.fill(std::byte{0xa5});manager.fill(std::byte{0x3c});
        allocated.fill(std::byte{0xac});existing.fill(std::byte{0xbe});alternate.fill(std::byte{0xcd});
        put(manager.data(),0,std::uint32_t{0});put(manager.data(),28,std::uint32_t{17});
        put(tls.data(),layout.flags_offset,flags);
        put(tls.data(),layout.pointer_offset,pointer_kind==0?nullptr:
            pointer_kind==1?static_cast<void*>(existing.data()):static_cast<void*>(alternate.data()));
        allocations=registrations=fallbacks=0;replace_on_registration=replace;
    }
};
static thread_local Model* current=nullptr;
static smt::TaskContextGetter delegate=nullptr;
static const void* fixture_literal=nullptr;

static void* tls_vector() {check(current,"fixture thread owns TLS model");return current->vector;}
static void* allocate(std::size_t size) {
    check(size==56,"original initializer allocation size");
    check(++current->allocations==1,"single allocation");return current->allocated.data();
}
static void register_context(void* list,std::uint32_t position,void** slot) {
    auto& m=*current;
    check(list==m.manager.data()+8 && position==17,"original manager and registration arguments");
    check(reinterpret_cast<void*>(slot)==m.tls.data()+layout.pointer_offset,"registration uses live TLS slot");
    check(*slot==m.allocated.data() && get<std::uint32_t>(m.manager.data(),0)==1,"context published under manager lock");
    check((get<std::uint32_t>(m.tls.data(),layout.flags_offset)&1u)!=0,"initialization flag set");
    auto* context=m.allocated.data();
    for(std::size_t offset:{0u,8u,32u,40u})check(get<std::uint64_t>(context,offset)==0,"zero context pointer fields");
    for(std::size_t offset:{16u,48u})check(get<std::uint32_t>(context,offset)==0,"zero context integer fields");
    check(get<const void*>(context,24)==fixture_literal,"context literal retained");
    check(++m.registrations==1,"single registration");
    if(m.replace_on_registration)*slot=m.alternate.data();
}
static void* counted_original(void* manager) {
    ++current->fallbacks;return delegate(manager);
}
static void* replacement(void* manager) {
    return smt::task_context_with_tls(manager,current->vector[0],counted_original,layout);
}

struct Snapshot {
    decltype(Model::tls) tls;
    decltype(Model::manager) manager;
    Context allocated,existing,alternate;
    unsigned allocations,registrations;
    void* result;
    Snapshot(const Model& m,void* value):tls(m.tls),manager(m.manager),allocated(m.allocated),
        existing(m.existing),alternate(m.alternate),allocations(m.allocations),registrations(m.registrations),result(value){}
    bool operator==(const Snapshot&)const=default;
};

static void rel32(unsigned char* code,std::size_t at,std::size_t destination) {
    const auto displacement=static_cast<std::int32_t>(destination)-static_cast<std::int32_t>(at+5);
    code[at]=0xe8;std::memcpy(code+at+1,&displacement,4);
}
static void tail_stub(unsigned char* code,std::size_t at,std::uintptr_t function) {
    code[at]=0x48;code[at+1]=0xb8;std::memcpy(code+at+2,&function,8);
    code[at+10]=0xff;code[at+11]=0xe0;
}

static unsigned char* load_fixture(const smt::BuildAdapter* build,const char* path) {
    FILE* f=std::fopen(path,"rb");check(f,"open task-context fixture");
    char magic[8];check(std::fread(magic,1,8,f)==8 && std::memcmp(magic,"SMTTLS01",8)==0,"fixture magic");
    auto* code=static_cast<unsigned char*>(VirtualAlloc(nullptr,4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(code,"allocate fixture");
    constexpr std::size_t code_size=0xb6;
    check(std::fread(code,1,code_size,f)==code_size,"read complete getter");
    check(std::fgetc(f)==EOF,"no trailing fixture data");std::fclose(f);
    check(smt::routine_matches(build->task_context,code,code_size),"original getter hash matches the named build");
    layout=build->task_context_layout;
    check(layout.pointer_offset+8<=sizeof(Model::tls) && layout.flags_offset+4<=sizeof(Model::tls),"model TLS covers the layout");
    std::printf("Fixture build: %s (flags +%#zx, pointer +%#zx)\n",build->id,layout.flags_offset,layout.pointer_offset);

    // Substitute only external dependencies, at offsets shared by every reviewed build. The original branches, flag writes,
    // initializer, spin lock, pointer publication and return reload all execute.
    // Replacing the GS load with a call needs a bridge preserving RCX (manager),
    // 16-byte stack alignment and the Windows x64 callee's 32-byte shadow space.
    rel32(code,0x0f,512);std::memset(code+0x14,0x90,4);
    const unsigned char bridge[]={0x51,0x48,0x83,0xec,0x20,0x48,0xb8,
        0,0,0,0,0,0,0,0,0xff,0xd0,0x48,0x83,0xc4,0x20,0x59,0xc3};
    std::memcpy(code+512,bridge,sizeof(bridge));
    auto address=reinterpret_cast<std::uintptr_t>(&tls_vector);std::memcpy(code+519,&address,8);
    rel32(code,0x4f,576);tail_stub(code,576,reinterpret_cast<std::uintptr_t>(&allocate));
    rel32(code,0x9b,640);tail_stub(code,640,reinterpret_cast<std::uintptr_t>(&register_context));
    const std::int32_t literal_displacement=704-(0x54+7);
    std::memcpy(code+0x57,&literal_displacement,4);code[704]=0;
    fixture_literal=code+704;
    DWORD old;check(VirtualProtect(code,4096,PAGE_EXECUTE_READ,&old),"fixture RX");
    check(FlushInstructionCache(GetCurrentProcess(),code,4096),"flush fixture");
    return code;
}

static void compare_case(Model& m,smt::TaskContextGetter original,std::uint32_t flags,unsigned kind,bool replace) {
    current=&m;m.reset(flags,kind,replace);
    auto* result=original(m.manager.data());Snapshot expected(m,result);
    m.reset(flags,kind,replace);
    result=replacement(m.manager.data());Snapshot actual(m,result);
    check(expected==actual,"replacement result and complete controlled state match original");
    check(m.fallbacks==(((flags&1u)==0 || kind==0)?1u:0u),"fallback occurs only for uninitialized or null slot");
}

static void transitions(Model& m,smt::TaskContextGetter original) {
    current=&m;m.reset(1,1,false);
    check(replacement(nullptr)==original(nullptr),"fast path does not require manager dereference");
    put(m.tls.data(),layout.pointer_offset,static_cast<void*>(m.alternate.data()));
    check(replacement(nullptr)==m.alternate.data(),"reload changed context pointer");
    auto before=m.tls;
    check(replacement(nullptr)==original(nullptr) && m.tls==before,"fast path never writes TLS");
    put(m.tls.data(),layout.pointer_offset,static_cast<void*>(nullptr));
    check(replacement(m.manager.data())==m.allocated.data() && m.fallbacks==1,"null slot reinitializes");
    // Clearing the flag must ignore even an apparently valid nonnull pointer.
    m.reset(0,2,true);
    check(replacement(m.manager.data())==m.alternate.data() && m.allocations==1 && m.registrations==1,
          "flag takes precedence; reload pointer after registration");
}

static void* fallback_manager=nullptr;
static void* fallback_result=nullptr;
static void* guard_fallback(void* manager) {
    check(manager==fallback_manager,"forward manager unchanged");return fallback_result;
}
static void guarded_flag_test() {
    // Put the pointer on an inaccessible page. An unset flag must delegate
    // without speculatively reading the pointer field or writing to TLS.
    constexpr std::size_t payload=0x11000;
    auto* allocation=static_cast<std::byte*>(VirtualAlloc(nullptr,payload+4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(allocation,"allocate guarded TLS");
    auto* tls=allocation+payload-layout.pointer_offset;
    put(tls,layout.flags_offset,std::uint32_t{0xfffffffe});
    DWORD old;check(VirtualProtect(allocation,payload,PAGE_READONLY,&old),"read-only TLS flags");
    check(VirtualProtect(allocation+payload,4096,PAGE_NOACCESS,&old),"inaccessible pointer page");
    int manager,result;fallback_manager=&manager;fallback_result=&result;
    check(smt::task_context_with_tls(&manager,tls,guard_fallback,layout)==&result,"flag-first fallback preserves return");
    VirtualFree(allocation,0,MEM_RELEASE);
}

int main(int argc,char** argv) {
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
    if(argc!=3)return 2;
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);check(build,"named build is reviewed");
    auto* code=load_fixture(build,argv[2]);auto original=reinterpret_cast<smt::TaskContextGetter>(code);
    delegate=original;Model m;unsigned scenarios=0;
    for(std::uint32_t flags=0;flags<32;++flags)for(unsigned kind=0;kind<3;++kind)for(bool replace:{false,true}) {
        compare_case(m,original,flags,kind,replace);++scenarios;
    }
    for(std::uint32_t flags:{0x80000000u,0x80000001u,0xfffffffeu,0xffffffffu})for(unsigned kind=0;kind<3;++kind) {
        compare_case(m,original,flags,kind,true);++scenarios;
    }
    transitions(m,original);guarded_flag_test();
    std::vector<std::thread> workers;
    for(unsigned worker=0;worker<4;++worker)workers.emplace_back([original]{
        Model local;
        for(unsigned i=0;i<64;++i)compare_case(local,original,i%32,i%3,(i&1u)!=0);
        transitions(local,original);
    });
    for(auto& worker:workers)worker.join();
    current=&m;
    check(MH_Initialize()==MH_OK,"initialize fixture hooks");
    smt::TaskContextGetter trampoline=nullptr;
    check(MH_CreateHook(code,reinterpret_cast<void*>(&replacement),reinterpret_cast<void**>(&trampoline))==MH_OK,"create task-context hook");
    delegate=trampoline;
    check(MH_EnableHook(code)==MH_OK,"enable task-context hook");
    m.reset(1,1,false);check(original(nullptr)==m.existing.data() && m.fallbacks==0,"hook fast path");
    m.reset(0,2,true);check(original(m.manager.data())==m.alternate.data() && m.fallbacks==1,"hook delegates initialization through trampoline");
    check(MH_DisableHook(code)==MH_OK && MH_RemoveHook(code)==MH_OK && MH_Uninitialize()==MH_OK,"restore fixture");
    delegate=original;m.reset(0,0,false);
    check(original(m.manager.data())==m.allocated.data() && m.fallbacks==0,"restored original initialization");
    VirtualFree(code,0,MEM_RELEASE);
    std::printf("PASS: %u differential task-context scenarios plus 256 across four isolated worker models; flag and pointer transitions, complete state, guarded reads, initialization delegation, hook/trampoline/restore. Actual game TLS, allocator, registration and exceptions not tested.\n",scenarios);
}
