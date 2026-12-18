#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "modifier_scratch.hpp"
#include "build_guard.hpp"
#include "build_adapter.hpp"
#include "MinHook.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}
template<class T> static T get(const void* p,std::size_t off){T value;std::memcpy(&value,static_cast<const std::byte*>(p)+off,sizeof(value));return value;}
template<class T> static void put(void* p,std::size_t off,T value){std::memcpy(static_cast<std::byte*>(p)+off,&value,sizeof(value));}
template<std::size_t N> using Bytes=std::array<std::byte,N>;
using Context=Bytes<32>;
struct Counters {
    unsigned zeroes=0,destructors=0,map_allocations=0,map_lookups=0,scratch_allocations=0,owner_callbacks=0,stamps=0,sentinels=0;
    bool operator==(const Counters&)const=default;
};
// Where one compiled getter calls each dependency the harness replaces, bound to the reviewed routine bytes.
// Offsets are within the routine; 0 marks a dependency that variant does not have. The extractor's HARNESS
// table lists the same patch points by routine size.
struct Harness {
    const char* sha256;std::size_t size;
    std::size_t gs,clear_call,destructor_literal,destructor_call,map_allocation;
    std::size_t map_literal;             // RIP literal stored at overflow map +8 (4.4.6)
    std::array<std::size_t,3> sentinels; // calls whose result is stored at overflow map +8 (4.6.0)
    std::size_t allocator_literal,map_free,map_lookup,stamp,error;
    std::size_t clear_from,clear_size;   // initial zeroing request, relative to the inline entries
};
constexpr Harness harnesses[]={
    {"03c63e30493d8ca9cb7df17f0b2eb37f80eefced9c36edfae1fbe523ddbd60b6",503,
     0x15,0x4f,0x78,0x7f,0xb3,0xbd,{0,0,0},0xd7,0x117,0x160,0x19e,0x1f1,0,480},
    {"8d46b3f9e21412ad0c49305a53196c94e40a9931f1acc56ac8fd880d7d34c338",548,
     0x13,0x49,0x78,0x7f,0xb7,0,{0xc4,0x100,0x120},0xdc,0x13f,0x188,0x1c6,0x21f,0x10,0x1d0},
    // 4.6.1: the 548-byte getter with its per-thread offsets moved 0x10 in place; every patch point is the same.
    {"be8a3e339e6bd9191ef719778d0dbab690044236406c15537b40ec71a69288b1",548,
     0x13,0x49,0x78,0x7f,0xb7,0,{0xc4,0x100,0x120},0xdc,0x13f,0x188,0x1c6,0x21f,0x10,0x1d0},
    // 4.6.2: 4.6.1's getter with only its references moved; the same per-thread offsets and patch points.
    {"8243ddc4b738b214b1794bd0e68c58a203b30f704b42d62774f64131af2e0bad",548,
     0x13,0x49,0x78,0x7f,0xb7,0,{0xc4,0x100,0x120},0xdc,0x13f,0x188,0x1c6,0x21f,0x10,0x1d0},
};
static smt::ModifierScratchLayout layout{};
static const Harness* harness=nullptr;
struct Model {
    alignas(8) Bytes<0x10800> tls;   // 4.6.1's inline cache ends at 0x10608
    alignas(8) Bytes<24> descriptor;
    alignas(8) Bytes<80> owner;
    alignas(8) Bytes<16> allocator,callback;
    alignas(8) Bytes<40> new_map,old_map;
    alignas(8) Context map_node,live,previous;
    alignas(8) std::array<Context,4> allocated;
    void* vector[1]{tls.data()};
    Counters counts{};unsigned fallbacks=0;bool mutate_token=false;
    void reset(std::uint32_t flags,std::uint32_t index,unsigned token_mode,bool null_value,bool have_map);
};
static thread_local Model* current=nullptr;
static smt::ModifierScratchGetter original_getter=nullptr;
static const void* destructor_literal=nullptr;
static const void* map_literal=nullptr;
static const void* allocator_literal=nullptr;

static void* tls_vector(){return current->vector;}
static void* zero_storage(void* target,int value,std::size_t size) {
    check(target==current->tls.data()+layout.entries_offset+harness->clear_from && value==0 && size==harness->clear_size,
          "TLS initialization zero request");
    ++current->counts.zeroes;return std::memset(target,value,size);
}
static int register_destructor(const void* callback) {
    check(callback==destructor_literal,"original destructor retained");
    // Every inline entry plus the overflow-map pointer after them.
    for(unsigned i=0;i<layout.inline_count*16+8;++i)check(current->tls[layout.entries_offset+i]==std::byte{0},"complete initial cache clear");
    ++current->counts.destructors;return 0;
}
static const void* map_sentinel(){++current->counts.sentinels;return map_literal;}
static void* allocate_map(std::size_t size) {
    check(size==40 && ++current->counts.map_allocations==1,"overflow map allocation");
    return current->new_map.data();
}
static void unexpected_free(void*,std::size_t){check(false,"unmodeled reentrant map replacement/free");}
static void map_lookup(void* map,void** output,std::uint32_t hash,const std::uint32_t* key) {
    auto& m=*current;
    check(map==m.new_map.data() || map==m.old_map.data(),"overflow map identity");
    check(reinterpret_cast<const void*>(key)==m.descriptor.data()+16,"overflow key argument");
    std::uint32_t expected=2166136261u;
    const auto* raw=reinterpret_cast<const unsigned char*>(key);
    for(unsigned i=0;i<4;++i)expected=(expected^raw[i])*16777619u;
    check(hash==expected,"original four-byte hash");
    if(map==m.new_map.data()) {
        check(get<const void*>(map,8)==map_literal && get<const void*>(map,32)==allocator_literal,"overflow map initializer fields");
        if(m.counts.map_lookups==0){put(m.map_node.data(),16,std::uint64_t{0});put(m.map_node.data(),24,static_cast<void*>(nullptr));}
    }
    ++m.counts.map_lookups;*output=m.map_node.data();
}
static void* allocate_scratch(void* allocator,std::size_t size,std::size_t alignment) {
    auto& m=*current;
    check(allocator==m.allocator.data() && size==32 && alignment==8,"engine scratch allocation arguments");
    check(m.counts.scratch_allocations<m.allocated.size(),"fixture allocation capacity");
    return m.allocated[m.counts.scratch_allocations++].data();
}
static std::uint32_t stamp(){++current->counts.stamps;return 0x12345678;}
static void owner_callback(void* callback,void** scratch) {
    auto& m=*current;auto* item=m.allocated[m.counts.scratch_allocations-1].data();
    check(callback==m.callback.data() && *scratch==item,"owner registration arguments");
    check(get<std::uint64_t>(item,0)==0 && get<std::uint64_t>(item,8)==0 &&
          get<std::uint32_t>(item,16)==0x12345678 && get<std::uint64_t>(item,24)==0,"scratch fields initialized before callback");
    ++m.counts.owner_callbacks;
    // A callback can change the token before vanilla publishes the cache entry.
    // Its post-callback reload must survive the replacement's fallback path.
    if(m.mutate_token)put(m.descriptor.data(),8,get<std::uint64_t>(m.descriptor.data(),8)+1);
    put(item,0,std::uint64_t{0xabcdef});
}
static void unexpected_error(){check(false,"unexpected error branch");}
static const std::uintptr_t allocator_vtable[]={0,reinterpret_cast<std::uintptr_t>(&allocate_scratch)};
static const std::uintptr_t callback_vtable[]={0,0,reinterpret_cast<std::uintptr_t>(&owner_callback)};

void Model::reset(std::uint32_t flags,std::uint32_t index,unsigned token_mode,bool null_value,bool have_map) {
    tls.fill(std::byte{0x5a});descriptor.fill(std::byte{0x2a});owner.fill(std::byte{0x3b});
    allocator.fill(std::byte{0x4c});callback.fill(std::byte{0x5d});new_map.fill(std::byte{0x6e});old_map.fill(std::byte{0x7f});
    map_node.fill(std::byte{0x12});live.fill(std::byte{0x23});previous.fill(std::byte{0x34});
    for(auto& block:allocated)block.fill(std::byte{0x45});
    counts={};fallbacks=0;mutate_token=(index&1u)!=0 && token_mode==2;
    const std::uint64_t token=token_mode==0?0:0xfedcba9876543210ull;
    const auto stored=token_mode==2?token-1:token;
    void* value=null_value?nullptr:live.data();
    put(tls.data(),layout.flags_offset,flags);
    for(unsigned i=0;i<layout.inline_count;++i){put(tls.data(),layout.entries_offset+i*16,stored);put(tls.data(),layout.entries_offset+i*16+8,value);}
    put(tls.data(),layout.entries_offset+layout.inline_count*16,have_map?static_cast<void*>(old_map.data()):nullptr);
    put(map_node.data(),16,stored);put(map_node.data(),24,value);
    put(descriptor.data(),0,static_cast<void*>(owner.data()));put(descriptor.data(),8,token);put(descriptor.data(),16,index);
    put(owner.data(),56,static_cast<void*>(callback.data()));put(owner.data(),64,static_cast<void*>(previous.data()));
    put(owner.data(),72,static_cast<void*>(allocator.data()));
    put(allocator.data(),0,allocator_vtable);put(callback.data(),0,callback_vtable);
}
static void* replacement(void* descriptor) {
    void* cached;
    if(smt::cached_modifier_scratch(current->vector[0],descriptor,layout,cached))return cached;
    ++current->fallbacks;return original_getter(descriptor);
}
struct Snapshot {
    decltype(Model::tls) tls;decltype(Model::descriptor) descriptor;decltype(Model::owner) owner;
    decltype(Model::allocator) allocator,callback;decltype(Model::new_map) new_map,old_map;
    Context map_node,live,previous;decltype(Model::allocated) allocated;Counters counts;void* result;
    Snapshot(const Model& m,void* value):tls(m.tls),descriptor(m.descriptor),owner(m.owner),allocator(m.allocator),
        callback(m.callback),new_map(m.new_map),old_map(m.old_map),map_node(m.map_node),live(m.live),previous(m.previous),
        allocated(m.allocated),counts(m.counts),result(value){}
    bool operator==(const Snapshot&)const=default;
};
static void compare_case(Model& m,smt::ModifierScratchGetter original,std::uint32_t flags,std::uint32_t index,
                         unsigned mode,bool null_value,bool have_map) {
    current=&m;m.reset(flags,index,mode,null_value,have_map);
    void* result=original(m.descriptor.data());Snapshot baseline(m,result);
    m.reset(flags,index,mode,null_value,have_map);
    result=replacement(m.descriptor.data());Snapshot changed(m,result);
    check(baseline==changed,"complete scratch-cache state/result differs from original");
    check(m.fallbacks==((!(flags&1) || index>=layout.inline_count || mode==2)?1u:0u),"cache-hit selection or null-result handling");
}
static void call_patch(unsigned char* code,std::size_t at,std::size_t stub,std::uintptr_t callback) {
    code[at]=0xe8;const auto disp=static_cast<std::int32_t>(stub-at-5);std::memcpy(code+at+1,&disp,4);
    code[stub]=0x48;code[stub+1]=0xb8;std::memcpy(code+stub+2,&callback,8);code[stub+10]=0xff;code[stub+11]=0xe0;
}
static unsigned char* fixture(const smt::BuildAdapter* build,const char* path) {
    FILE* input=std::fopen(path,"rb");check(input,"open scratch fixture");char magic[8];
    check(std::fread(magic,1,8,input)==8 && std::memcmp(magic,"SMTSCR01",8)==0,"scratch fixture header");
    const auto& routine=build->modifier_scratch;
    for(const auto& candidate:harnesses)if(!std::strcmp(candidate.sha256,routine.sha256))harness=&candidate;
    check(harness && harness->size==routine.size,"a harness variant exists for the named build's reviewed getter");
    layout=build->modifier_scratch_layout;
    check(layout.inline_count && layout.entries_offset+layout.inline_count*16+8<=sizeof(Model::tls),"layout fits the TLS model");
    auto* code=static_cast<unsigned char*>(VirtualAlloc(nullptr,4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));check(code,"allocate scratch fixture");
    check(std::fread(code,1,routine.size,input)==routine.size && std::fgetc(input)==EOF,"complete scratch fixture");std::fclose(input);
    check(smt::routine_matches(routine,code,routine.size),"scratch fixture fingerprint matches the named build");
    std::printf("Fixture build: %s (%zu-byte getter)\n",build->id,routine.size);
    // Replace the GS load with an ABI-preserving bridge to this test thread's
    // private TLS vector. No real engine TLS, allocator or registry is touched.
    call_patch(code,harness->gs,1024,reinterpret_cast<std::uintptr_t>(&tls_vector));std::memset(code+harness->gs+5,0x90,4);
    const unsigned char bridge[]={0x51,0x48,0x83,0xec,0x20,0x48,0xb8,0,0,0,0,0,0,0,0,0xff,0xd0,0x48,0x83,0xc4,0x20,0x59,0xc3};
    std::memcpy(code+1024,bridge,sizeof(bridge));auto callback=reinterpret_cast<std::uintptr_t>(&tls_vector);std::memcpy(code+1031,&callback,8);
    call_patch(code,harness->clear_call,1088,reinterpret_cast<std::uintptr_t>(&zero_storage));
    call_patch(code,harness->destructor_call,1120,reinterpret_cast<std::uintptr_t>(&register_destructor));
    call_patch(code,harness->map_allocation,1152,reinterpret_cast<std::uintptr_t>(&allocate_map));
    call_patch(code,harness->map_free,1184,reinterpret_cast<std::uintptr_t>(&unexpected_free));
    call_patch(code,harness->map_lookup,1216,reinterpret_cast<std::uintptr_t>(&map_lookup));
    call_patch(code,harness->stamp,1248,reinterpret_cast<std::uintptr_t>(&stamp));
    call_patch(code,harness->error,1280,reinterpret_cast<std::uintptr_t>(&unexpected_error));
    for(std::size_t i=0;i<harness->sentinels.size();++i)
        if(harness->sentinels[i])call_patch(code,harness->sentinels[i],1312+32*i,reinterpret_cast<std::uintptr_t>(&map_sentinel));
    const std::pair<std::size_t,std::size_t> literals[]={{harness->destructor_literal,1536},{harness->map_literal,1568},{harness->allocator_literal,1600}};
    for(auto [at,destination]:literals)if(at){const auto disp=static_cast<std::int32_t>(destination-at-7);std::memcpy(code+at+3,&disp,4);}
    destructor_literal=code+1536;map_literal=code+1568;allocator_literal=code+1600;
    DWORD old;check(VirtualProtect(code,4096,PAGE_EXECUTE_READ,&old),"scratch fixture RX");
    check(FlushInstructionCache(GetCurrentProcess(),code,4096),"flush scratch fixture");return code;
}
static void transitions(Model& m,smt::ModifierScratchGetter original) {
    current=&m;m.reset(1,0,1,false,false);
    check(replacement(m.descriptor.data())==m.live.data(),"initial scratch hit");
    // Same slot, different token: the original allocates, registers, appends to
    // its owner list and publishes the replacement token/value.
    put(m.descriptor.data(),8,std::uint64_t{7});
    check(replacement(m.descriptor.data())==m.allocated[0].data() && m.counts.scratch_allocations==1,"token change delegates allocation");
    check(get<void*>(m.owner.data(),64)==m.allocated[0].data() && get<void*>(m.allocated[0].data(),24)==m.previous.data(),"owner list links preserved");
    check(replacement(m.descriptor.data())==original(m.descriptor.data()) && m.counts.scratch_allocations==1,"new token becomes a hit");
    put(m.tls.data(),layout.entries_offset+8,static_cast<void*>(nullptr));
    check(replacement(m.descriptor.data())==nullptr && m.fallbacks==1,"null cached value is returned without allocation");
    put(m.tls.data(),layout.flags_offset,std::uint32_t{0});
    check(replacement(m.descriptor.data())==m.allocated[1].data() && m.counts.destructors==1,"flag clearing retains initializer");
}
static void guarded_reads() {
    constexpr std::size_t size=0x12000;
    auto* memory=static_cast<std::byte*>(VirtualAlloc(nullptr,size+4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));check(memory,"guarded scratch storage");
    const std::uint32_t last=layout.inline_count-1;
    auto* boundary=memory+size;auto* tls=boundary-8-layout.entries_offset-last*16;
    put(tls,layout.flags_offset,std::uint32_t{1});put(boundary-8,0,std::uint64_t{5});
    alignas(8) Bytes<24> descriptor{};put(descriptor.data(),16,last);put(descriptor.data(),8,std::uint64_t{6});
    DWORD old;check(VirtualProtect(boundary,4096,PAGE_NOACCESS,&old),"guard cached pointer");
    void* result=reinterpret_cast<void*>(0x1234);
    check(!smt::cached_modifier_scratch(tls,descriptor.data(),layout,result) && result==reinterpret_cast<void*>(0x1234),"mismatched token never reads cached pointer");
    put(tls,layout.flags_offset,std::uint32_t{0});
    check(!smt::cached_modifier_scratch(tls,boundary,layout,result),"unset flag never reads descriptor");
    VirtualFree(memory,0,MEM_RELEASE);
}
int main(int argc,char** argv) {
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);if(argc!=3)return 2;
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);check(build,"named build is reviewed");
    auto* code=fixture(build,argv[2]);auto original=reinterpret_cast<smt::ModifierScratchGetter>(code);original_getter=original;
    Model m;unsigned scenarios=0;const std::uint32_t n=layout.inline_count;
    for(std::uint32_t flags:{0u,1u,0xfffffffeu,0xffffffffu})for(std::uint32_t index:{0u,1u,n/2,n-2,n-1,n,n+1,0xffffffffu})
        for(unsigned mode=0;mode<3;++mode)for(bool null_value:{false,true})for(bool have_map:{false,true}) {
            compare_case(m,original,flags,index,mode,null_value,have_map);++scenarios;
        }
    for(unsigned index=0;index<n;++index)for(bool null_value:{false,true}) {
        compare_case(m,original,1,index,1,null_value,false);++scenarios;
    }
    transitions(m,original);guarded_reads();
    std::vector<std::thread> workers;
    for(unsigned w=0;w<4;++w)workers.emplace_back([original]{
        Model local;for(unsigned i=0;i<48;++i)compare_case(local,original,i%2,i%32,i%3,(i&1)!=0,(i&2)!=0);
        transitions(local,original);
    });
    for(auto& worker:workers)worker.join();current=&m;
    check(MH_Initialize()==MH_OK,"initialize scratch hook");smt::ModifierScratchGetter trampoline=nullptr;
    check(MH_CreateHook(code,reinterpret_cast<void*>(&replacement),reinterpret_cast<void**>(&trampoline))==MH_OK,"create scratch hook");
    original_getter=trampoline;check(MH_EnableHook(code)==MH_OK,"enable scratch hook");
    m.reset(1,n-1,1,true,false);check(original(m.descriptor.data())==nullptr && m.fallbacks==0,"hooked null-valued hit");
    m.reset(0,n+1,2,false,false);check(original(m.descriptor.data())==m.allocated[0].data() && m.fallbacks==1,"hooked overflow/initialization fallback");
    check(MH_DisableHook(code)==MH_OK && MH_RemoveHook(code)==MH_OK && MH_Uninitialize()==MH_OK,"restore scratch hook");
    original_getter=original;m.reset(0,0,2,false,false);check(original(m.descriptor.data())==m.allocated[0].data() && m.fallbacks==0,"restored scratch getter");
    VirtualFree(code,0,MEM_RELEASE);
    std::printf("PASS: %u modifier scratch differential scenarios plus 192 across four workers; all %u inline slots, null hits, token/flag transitions, initialization, controlled overflow lookup and allocation, owner-list publication, guarded reads, hook/trampoline/restore. Actual engine dependencies, reentrant map replacement and exception paths not qualified.\n",scenarios,n);
}
