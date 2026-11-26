#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "task_trace.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "MinHook.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
static void counter_task(void* argument){InterlockedIncrement(static_cast<volatile LONG*>(argument));}
static void error_task(void* argument) {
    check(GetLastError()==0x1357,"incoming LastError preserved");
    counter_task(argument);SetLastError(0x2468);
}
static void throwing_task(void* argument){counter_task(argument);throw 17;}
static void nested_task(void* argument){smt::observe_task(*static_cast<smt::TraceBuffer*>(argument),2,[](void*){},nullptr);}
static std::unique_ptr<smt::TraceBuffer> fresh() {
    auto buffer=std::make_unique<smt::TraceBuffer>();
    check(smt::begin_trace(*buffer,1)==nullptr,"uninitialized trace is inactive");
    // A mask with a bit in each half: the header carries both halves.
    check(smt::initialize_trace(*buffer,(1ull<<40)|16),"initialize trace");
    check(buffer->header.requested_features==16 && buffer->header.requested_features_high==(1u<<8),
          "trace header keeps both halves of the 64-bit feature mask");
    check(!smt::initialize_trace(*buffer,16),"reject buffer reuse");return buffer;
}
static smt::ObservedTask trampoline=nullptr;
static smt::TraceBuffer* hooked_buffer=nullptr;
__declspec(noinline) static void hook_target(void* argument){counter_task(argument);SetLastError(0x9753);}
static void hook_entry(void* argument){smt::observe_task(*hooked_buffer,5,trampoline,argument);}
static smt::ObservedTask engine_trampolines[7]{};
static smt::ObservedRangeTask engine_range_trampoline=nullptr;
template<std::size_t I> static void engine_observer(void* argument) {
    smt::observe_task(*hooked_buffer,I+1,engine_trampolines[I],argument);
}
static void engine_range_observer(void* argument,const void* range) {
    smt::observe_range_task(*hooked_buffer,6,engine_range_trampoline,argument,range);
}
// One executable slot per entry; a forwarding entry carries its body at the original relative offset.
// The extractor refuses an entry that does not fit (TRACE_SLOT in tools/extract_test_kernels.py).
constexpr std::size_t slot=0x4000;
static void engine_hook_tests(const smt::BuildAdapter* build,const char* path) {
    auto buffer=fresh();hooked_buffer=buffer.get();
    FILE* input=std::fopen(path,"rb");check(input,"open private observation-entry fixture");
    char magic[8];unsigned count=0;
    check(std::fread(magic,1,8,input)==8 && std::memcmp(magic,"SMTTRC01",8)==0 &&
          std::fread(&count,4,1,input)==1 && count==7,"observation fixture header");
    auto* code=static_cast<unsigned char*>(VirtualAlloc(nullptr,7*slot,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(code,"allocate observation entries");
    check(build->trace_target_count==7 && build->trace_dependency_count>0,"named build qualifies task tracing");
    std::printf("Fixture build: %s (%zu forwarded bodies)\n",build->id,build->trace_dependency_count);
    unsigned forwarded=0;
    for(unsigned i=0;i<7;++i) {
        unsigned size=0;char hash[65];
        check(std::fread(&size,4,1,input)==1 && size<=slot,"observation fixture size");
        check(std::fread(code+i*slot,1,size,input)==size,"read observation entry");
        const auto& target=build->trace_targets[i];
        check(target.body<static_cast<std::int32_t>(build->trace_dependency_count),"forwarded body is a reviewed dependency");
        const auto* body=target.body<0?nullptr:&build->trace_dependencies[target.body];
        check(size==(body?body->rva-target.rva+body->size:target.size),"observation fixture size matches build");
        check(smt::sha256_memory(code+i*slot,target.size,hash) && std::strcmp(hash,target.sha256)==0,"observation entry fingerprint");
        if(body) {
            check(smt::sha256_memory(code+i*slot+(body->rva-target.rva),body->size,hash) &&
                  std::strcmp(hash,body->sha256)==0,"forwarded body fingerprint");
            ++forwarded;
        }
    }
    check(forwarded==build->trace_dependency_count,"every reviewed body is forwarded to and fingerprinted");
    check(std::fgetc(input)==EOF,"no trailing observation fixture data");std::fclose(input);
    DWORD old;check(VirtualProtect(code,7*slot,PAGE_EXECUTE_READ,&old),"observation fixtures RX");
    check(FlushInstructionCache(GetCurrentProcess(),code,7*slot),"flush observation fixtures");
    auto* guarded=static_cast<std::byte*>(VirtualAlloc(nullptr,8192,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(guarded && VirtualProtect(guarded+4096,4096,PAGE_NOACCESS,&old),"guard range arguments");
    auto* range=reinterpret_cast<std::int32_t*>(guarded+4096-8);
    auto native_range=reinterpret_cast<smt::ObservedRangeTask>(code+5*slot);
    constexpr std::int32_t bounds[]={INT32_MIN,-7,0,17,INT32_MAX};
    for(auto bound:bounds) {
        range[0]=range[1]=bound;
        native_range(guarded+4096,range); // Empty ranges must not read the capture.
        check(range[0]==bound && range[1]==bound,"unhooked range arguments unchanged");
    }
    auto native_flush=reinterpret_cast<smt::ObservedTask>(code+6*slot);
    // Every case must return before graph/context/result dependencies. Model
    // noncanonical flag bytes too: the original xchg normalizes busy to 1.
    struct FlushGate {unsigned char disabled,busy,pending;};
    constexpr FlushGate flush_gates[]={{1,0,7},{7,255,7},{255,0,255},{0,1,7},{0,7,255},{0,255,0},{0,0,0}};
    const auto& at=build->trace_flush;
    const std::size_t manager_size=std::max({at.disabled,at.busy,at.pending})+1;
    check(manager_size<=0x1000,"flush gate layout fits the manager model");
    auto run_flush_gates=[&](smt::ObservedTask entry) {
        for(auto gate:flush_gates) {
            // The buffer ends immediately after the highest field needed by
            // these gates; its unused pointer-shaped bytes are intentionally invalid.
            std::vector<unsigned char> manager(manager_size,0xa5);
            manager[at.disabled]=gate.disabled;manager[at.busy]=gate.busy;manager[at.pending]=gate.pending;
            auto expected=manager;
            if(!gate.disabled)expected[at.busy]=gate.busy?1:0;
            entry(manager.data());
            check(manager==expected,"modifier flush gate preserves full controlled manager state");
        }
    };
    run_flush_gates(native_flush);
    struct State {volatile LONG next=0;std::byte pad[20]{};std::int32_t total=0;
                  std::byte pad2[4]{};std::int32_t chunk=7;};
    static_assert(offsetof(State,total)==24 && offsetof(State,chunk)==32);
    State states[5];
    struct Callable {void* ignored=nullptr;State* state=nullptr;} callables[5];
    smt::ObservedTask observers[]={&engine_observer<0>,&engine_observer<1>,&engine_observer<2>,&engine_observer<3>,&engine_observer<4>};
    check(MH_Initialize()==MH_OK,"initialize engine-entry fixture hooks");
    for(unsigned i=0;i<5;++i) {
        callables[i].state=&states[i];auto original=reinterpret_cast<smt::ObservedTask>(code+i*slot);
        original(&callables[i]);check(states[i].next==7,"unhooked empty workset claims one range");states[i].next=0;
        check(MH_CreateHook(code+i*slot,reinterpret_cast<void*>(observers[i]),reinterpret_cast<void**>(&engine_trampolines[i]))==MH_OK,"create engine-entry observer");
        check(MH_QueueEnableHook(code+i*slot)==MH_OK,"queue engine-entry observer");
    }
    check(MH_CreateHook(code+5*slot,reinterpret_cast<void*>(&engine_range_observer),
                       reinterpret_cast<void**>(&engine_range_trampoline))==MH_OK,"create two-argument range observer");
    check(MH_QueueEnableHook(code+5*slot)==MH_OK,"queue range observer");
    check(MH_CreateHook(code+6*slot,reinterpret_cast<void*>(&engine_observer<6>),
                       reinterpret_cast<void**>(&engine_trampolines[6]))==MH_OK,"create whole-flush observer");
    check(MH_QueueEnableHook(code+6*slot)==MH_OK,"queue whole-flush observer");
    check(MH_ApplyQueued()==MH_OK,"enable all seven observation entries");
    for(unsigned i=0;i<5;++i) {
        reinterpret_cast<smt::ObservedTask>(code+i*slot)(&callables[i]);
        check(states[i].next==7,"observed original executed exactly once");
        engine_trampolines[i](&callables[i]);check(states[i].next==14,"direct trampoline preserves empty workset");
        smt::TraceRecord record;
        check(smt::completed_trace(buffer->records[i],record) && record.task==i+1,"native entry publishes correct task identity");
    }
    for(unsigned i=0;i<5;++i) {
        range[0]=range[1]=bounds[i];native_range(guarded+4096,range);
        engine_range_trampoline(guarded+4096,range);
        check(range[0]==bounds[i] && range[1]==bounds[i],"observed/trampoline range unchanged");
        smt::TraceRecord record;
        check(smt::completed_trace(buffer->records[5+i],record) && record.task==6,"range task ID and completion");
    }
    run_flush_gates(native_flush);run_flush_gates(engine_trampolines[6]);
    for(unsigned i=10;i<17;++i) {
        smt::TraceRecord record;
        check(smt::completed_trace(buffer->records[i],record) && record.task==7,"flush task ID and completion");
    }
    check(buffer->header.claimed==17,"direct trampolines not traced twice");
    check(MH_DisableHook(MH_ALL_HOOKS)==MH_OK,"disable engine-entry fixtures");
    for(unsigned i=0;i<7;++i)check(MH_RemoveHook(code+i*slot)==MH_OK,"remove engine-entry fixture hook");
    check(MH_Uninitialize()==MH_OK,"uninitialize engine-entry fixture hooks");
    for(unsigned i=0;i<5;++i) {
        reinterpret_cast<smt::ObservedTask>(code+i*slot)(&callables[i]);check(states[i].next==21,"restored native entry");
    }
    for(auto bound:bounds){range[0]=range[1]=bound;native_range(guarded+4096,range);}
    run_flush_gates(native_flush);
    check(buffer->header.claimed==17,"restored entries do not emit events");
    VirtualFree(guarded,0,MEM_RELEASE);VirtualFree(code,0,MEM_RELEASE);
    std::printf("PASS: all seven extracted engine observation entries and %zu forwarded bodies; empty-workset state, five guarded ranges, seven modifier flush gate states, grouped hooks, trampolines, task IDs and restoration. Dirty graph/game callbacks not executed.\n",
                build->trace_dependency_count);
}

static void* expected_capture=nullptr;
static const void* expected_range=nullptr;
static unsigned range_calls=0;
static void range_spy(void* capture,const void* range) {
    check(capture==expected_capture && range==expected_range,"both range callback pointers preserved");
    check(GetLastError()==0x1357,"range callback incoming LastError preserved");
    ++range_calls;SetLastError(0x2468);
}
static void throwing_range_spy(void* capture,const void* range){range_spy(capture,range);throw 19;}
static void range_unit_tests() {
    auto buffer=fresh();int first=71,second=93;
    const std::array<std::pair<void*,const void*>,5> cases={{{&first,&second},{&first,&first},{nullptr,&second},{&first,nullptr},{nullptr,nullptr}}};
    range_calls=0;
    for(unsigned i=0;i<cases.size();++i) {
        expected_capture=cases[i].first;expected_range=cases[i].second;SetLastError(0x1357);
        smt::observe_range_task(*buffer,6,range_spy,expected_capture,expected_range);
        smt::TraceRecord record;
        check(range_calls==i+1 && GetLastError()==0x2468 && smt::completed_trace(buffer->records[i],record) && record.task==6,
              "two-argument observer invokes once and publishes correct task");
    }
    SetLastError(0x1357);
    try{smt::observe_range_task(*buffer,6,throwing_range_spy,expected_capture,expected_range);check(false,"range exception swallowed");}
    catch(int value){check(value==19,"range exception preserved");}
    check(range_calls==6 && buffer->records[5].state==1 && GetLastError()==0x2468,"range exception leaves unfinished event");
    auto inactive=std::make_unique<smt::TraceBuffer>();SetLastError(0x1357);
    smt::observe_range_task(*inactive,6,range_spy,expected_capture,expected_range);
    check(range_calls==7 && inactive->header.claimed==0 && GetLastError()==0x2468,"inactive two-argument observer still calls original");
    for(unsigned i=6;i<smt::trace_capacity;++i){SetLastError(0x1357);smt::observe_range_task(*buffer,6,range_spy,expected_capture,expected_range);}
    SetLastError(0x1357);smt::observe_range_task(*buffer,6,range_spy,expected_capture,expected_range);
    check(range_calls==smt::trace_capacity+2 && buffer->header.dropped==1 && GetLastError()==0x2468,"full range buffer drops only telemetry");
    check(first==71 && second==93,"range observer never writes caller data");
    std::puts("PASS: two-argument observer preserves distinct, aliased and null pointers, call count, LastError and exceptions; inactive/full-buffer behavior matches.");
}

static void unit_tests() {
    auto buffer=fresh();volatile LONG calls=0;
    SetLastError(0x1357);smt::observe_task(*buffer,1,error_task,const_cast<LONG*>(&calls));
    check(calls==1 && GetLastError()==0x2468,"single callback and outgoing LastError preserved");
    smt::TraceRecord record;
    check(smt::completed_trace(buffer->records[0],record) && record.sequence==1 && record.task==1 &&
          record.thread_id==GetCurrentThreadId() && record.end>=record.start,"complete record identity and time");
    smt::observe_task(*buffer,1,nested_task,buffer.get());
    smt::TraceRecord outer,inner;
    check(smt::completed_trace(buffer->records[1],outer) && smt::completed_trace(buffer->records[2],inner),"nested records");
    check(outer.start<=inner.start && inner.end<=outer.end,"nested interval containment");
    try{smt::observe_task(*buffer,3,throwing_task,const_cast<LONG*>(&calls));check(false,"exception swallowed");}
    catch(int value){check(value==17,"exception preserved");}
    check(calls==2 && buffer->records[3].state==1 && !smt::completed_trace(buffer->records[3],record),"exception leaves unfinished span");

    hooked_buffer=buffer.get();check(MH_Initialize()==MH_OK,"initialize hook library");
    check(MH_CreateHook(reinterpret_cast<void*>(&hook_target),reinterpret_cast<void*>(&hook_entry),reinterpret_cast<void**>(&trampoline))==MH_OK,"create observer hook");
    check(MH_EnableHook(reinterpret_cast<void*>(&hook_target))==MH_OK,"enable observer hook");
    smt::ObservedTask volatile callable=&hook_target;
    callable(const_cast<LONG*>(&calls));
    check(calls==3 && GetLastError()==0x9753 && smt::completed_trace(buffer->records[4],record),"trampoline calls original exactly once");
    check(MH_DisableHook(reinterpret_cast<void*>(&hook_target))==MH_OK &&
          MH_RemoveHook(reinterpret_cast<void*>(&hook_target))==MH_OK && MH_Uninitialize()==MH_OK,"restore observer hook");
    callable(const_cast<LONG*>(&calls));check(calls==4 && buffer->header.claimed==5,"restored callback unobserved");

    buffer=fresh();calls=0;
    std::atomic<bool> done=false;
    std::thread reader([&]{
        do {
            auto count=InterlockedCompareExchange64(&buffer->header.claimed,0,0);
            for(LONG64 i=0;i<count && i<smt::trace_capacity;++i) {
                smt::TraceRecord event;
                if(smt::completed_trace(buffer->records[i],event))
                    check(event.sequence==std::uint64_t(i+1) && event.thread_id && event.task>=1 && event.task<=4 && event.end>=event.start,"concurrent publication is coherent");
            }
            std::this_thread::yield();
        }while(!done.load());
    });
    std::array<DWORD,4> thread_ids{};std::vector<std::thread> workers;
    for(unsigned w=0;w<4;++w)workers.emplace_back([&,w]{
        thread_ids[w]=GetCurrentThreadId();
        for(unsigned i=0;i<500;++i)smt::observe_task(*buffer,w+1,counter_task,const_cast<LONG*>(&calls));
    });
    for(auto& worker:workers)worker.join();done=true;reader.join();
    check(calls==2000 && buffer->header.claimed==2000 && buffer->header.dropped==0,"all concurrent callbacks recorded");
    for(unsigned i=0;i<2000;++i) {
        check(smt::completed_trace(buffer->records[i],record),"every concurrent record complete");
        check(record.thread_id==thread_ids[record.task-1],"worker identity retained");
    }

    buffer=fresh();calls=0;
    smt::observe_task(*buffer,1,counter_task,const_cast<LONG*>(&calls));smt::TraceRecord first;
    check(smt::completed_trace(buffer->records[0],first),"first capacity record");
    for(unsigned i=1;i<smt::trace_capacity+17;++i)smt::observe_task(*buffer,1,counter_task,const_cast<LONG*>(&calls));
    check(calls==smt::trace_capacity+17 && buffer->header.claimed==smt::trace_capacity+17 && buffer->header.dropped==17,"full buffer drops telemetry only");
    check(smt::completed_trace(buffer->records[0],record) && std::memcmp(&record,&first,sizeof(record))==0,"completed records never overwritten");
    std::puts("PASS: task observation preserves single invocation, arguments, LastError and C++ exception propagation; nested spans, 2,000 concurrent events, finite-buffer drops, hook/trampoline/restore. Game exception ABI and runtime overhead unqualified.");
}
int main(int argc,char** argv) {
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
    if(argc==2 && std::strcmp(argv[1],"--fixture")==0) {
        check(smt::initialize_trace(SMT_TraceData,16),"initialize exported fixture trace");
        volatile LONG calls=0;std::vector<std::thread> workers;
        for(unsigned w=0;w<4;++w)workers.emplace_back([&,w]{
            for(unsigned i=0;i<100;++i)smt::observe_task(SMT_TraceData,w+1,counter_task,const_cast<LONG*>(&calls));
        });
        for(auto& worker:workers)worker.join();check(calls==400,"fixture callback count");
        std::printf("READY %lu\n",GetCurrentProcessId());std::fflush(stdout);
        char line[32];std::fgets(line,sizeof(line),stdin);return 0;
    }
    if(argc!=1 && argc!=3)return 2;
    unit_tests();range_unit_tests();
    if(argc==3) {
        const smt::BuildAdapter* build=smt::find_build_id(argv[1]);check(build,"named build is reviewed");
        engine_hook_tests(build,argv[2]);
    }
    return 0;
}
