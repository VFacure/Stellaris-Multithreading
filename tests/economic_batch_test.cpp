#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "economic_batch.hpp"
#include "build_guard.hpp"
#include "build_adapter.hpp"
#include "MinHook.h"
#include <array>
#include <vector>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <climits>

static void check(bool v,const char* why) {if(!v){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}
// 4.6.1's pass checks each item's id against the engine's live-id table (a count and a table pointer it loads RIP-relative).
// The test owns both: every item's id is live except those with index%5==3, which the native routine and the batch must
// both skip. On a build without the check the table is not read and every item is live.
static bool live_check=false;
static std::uint32_t live_ids[1024];
static const std::uint32_t* live_table=live_ids;
static std::uint32_t live_count=1024;
static bool live(int index){return !live_check || index%5!=3;}
static smt::EconomicBatchPolicy policy(smt::EconomicCompute compute,std::int32_t cap) {
    smt::EconomicBatchPolicy p{compute,cap};
    if(live_check){p.id_table=&live_table;p.id_count=&live_count;}
    return p;
}
template<class T> static void put(void* p,std::size_t off,T value){std::memcpy(static_cast<std::byte*>(p)+off,&value,sizeof(value));}
template<class T> static T get(const void* p,std::size_t off){T value;std::memcpy(&value,static_cast<const std::byte*>(p)+off,sizeof(value));return value;}
struct alignas(8) Block {std::byte bytes[64]{};};
struct alignas(8) Output {volatile LONG calls=0;std::byte unused[44]{};};
static_assert(sizeof(Output)==48);
static volatile LONG call_errors=0;
static thread_local void(*mutation_callback)(void*,void*,std::int64_t)=nullptr;
static void compute(void* unit,void* output,std::int64_t scale) {
    if(scale!=100000)InterlockedIncrement(&call_errors);
    InterlockedIncrement(&static_cast<Output*>(output)->calls);
    if(mutation_callback)mutation_callback(unit,output,scale);
}
struct Model {
    Block state,callable,context,array,ledger;
    std::vector<Block> identities,units;
    std::vector<void*> pointers;
    std::vector<Output> outputs;
    int total,chunk;
    Model(int n,int step):identities(n),units(n),pointers(n),outputs(n+1),total(n),chunk(step) {
        put(callable.bytes,8,static_cast<void*>(state.bytes));
        put(state.bytes,24,n);put(state.bytes,32,step);put(state.bytes,40,static_cast<void*>(context.bytes));
        put(context.bytes,0,static_cast<void*>(array.bytes));put(context.bytes,8,static_cast<void*>(ledger.bytes));
        put(array.bytes,8,pointers.data());put(ledger.bytes,8,outputs.data());put(ledger.bytes,20,std::uint32_t(n));
        for(int i=0;i<n;++i) {
            put(identities[i].bytes,32,std::uint32_t(i%7==0?0xffffff:i)|0xa5000000u);
            put(units[i].bytes,0,static_cast<void*>(identities[i].bytes));pointers[i]=units[i].bytes;
        }
    }
    void verify() {
        for(int i=0;i<total;++i)check(outputs[i].calls==((i%7==0 || !live(i))?0:1),"missing, duplicate, or wrong output callback");
        check(outputs.back().calls==0,"output bounds");
        check(call_errors==0,"fixed point scale argument");
    }
    LONG counter(){LONG v;std::memcpy(&v,state.bytes,4);return v;}
};

// Deliberate single-worker mutations distinguish native per-invocation,
// per-batch and per-item reloads. They do not model the game's arithmetic.
struct Event {
    int unit,bank,index;std::int64_t scale;
    bool operator==(const Event&) const=default;
};
struct Snapshot {
    std::vector<Event> events;
    std::vector<std::int64_t> state;
    bool operator==(const Snapshot&) const=default;
};
struct MutationModel {
    Block state,callable;
    std::array<Block,2> contexts,arrays,ledgers;
    std::array<Block,8> identities,units;
    std::array<std::array<void*,6>,2> pointers;
    std::array<std::array<Output,8>,2> outputs{};
    std::vector<Event> events;
    int mutation;
    MutationModel(int mode,int chunk):mutation(mode) {
        put(callable.bytes,8,static_cast<void*>(state.bytes));
        put(state.bytes,24,6);put(state.bytes,32,chunk);put(state.bytes,40,static_cast<void*>(contexts[0].bytes));
        for(int bank=0;bank<2;++bank) {
            put(contexts[bank].bytes,0,static_cast<void*>(arrays[bank].bytes));
            put(contexts[bank].bytes,8,static_cast<void*>(ledgers[bank].bytes));
            put(arrays[bank].bytes,8,pointers[bank].data());
            put(ledgers[bank].bytes,8,outputs[bank].data());put(ledgers[bank].bytes,20,std::uint32_t(8));
        }
        for(int i=0;i<8;++i) {
            put(identities[i].bytes,32,std::uint32_t(i)|0xa5000000u);
            put(units[i].bytes,0,static_cast<void*>(identities[i].bytes));
        }
        for(int i=0;i<6;++i) {
            pointers[0][i]=units[i].bytes;
            pointers[1][i]=units[7-i].bytes;
        }
    }
    void on_compute(void* unit,void* output,std::int64_t scale) {
        Event event{-1,-1,-1,scale};
        for(int i=0;i<8;++i)if(unit==units[i].bytes)event.unit=i;
        for(int bank=0;bank<2;++bank)for(int i=0;i<8;++i)
            if(output==&outputs[bank][i]){event.bank=bank;event.index=i;}
        check(event.unit>=0 && event.bank>=0 && scale==100000,"mutation callback arguments");
        events.push_back(event);
        if(events.size()!=1)return;
        switch(mutation) {
            case 1:put(contexts[0].bytes,8,static_cast<void*>(ledgers[1].bytes));break;
            case 2:put(ledgers[0].bytes,8,outputs[1].data());break;
            case 3:put(ledgers[0].bytes,20,std::uint32_t(0));break;
            case 4:put(contexts[0].bytes,0,static_cast<void*>(arrays[1].bytes));break;
            case 5:put(arrays[0].bytes,8,pointers[1].data());break;
            case 6:put(state.bytes,40,static_cast<void*>(contexts[1].bytes));break;
            case 7:put(state.bytes,24,0);put(state.bytes,32,1);break;
            case 8:put(identities[1].bytes,32,std::uint32_t(0xa5000008));break;
            default:check(false,"unknown mutation");
        }
    }
    Snapshot snapshot() const {
        Snapshot result;result.events=events;
        for(const auto& bank:outputs)for(const auto& output:bank)result.state.push_back(output.calls);
        for(auto offset:{0,24,32})result.state.push_back(get<std::int32_t>(state.bytes,offset));
        result.state.push_back(get<void*>(state.bytes,40)==contexts[1].bytes);
        for(int bank=0;bank<2;++bank) {
            result.state.push_back(get<void*>(contexts[bank].bytes,0)==arrays[1].bytes);
            result.state.push_back(get<void*>(contexts[bank].bytes,8)==ledgers[1].bytes);
            result.state.push_back(get<void*>(arrays[bank].bytes,8)==pointers[1].data());
            result.state.push_back(get<void*>(ledgers[bank].bytes,8)==outputs[1].data());
            result.state.push_back(get<std::uint32_t>(ledgers[bank].bytes,20));
        }
        for(const auto& identity:identities)result.state.push_back(get<std::uint32_t>(identity.bytes,32));
        return result;
    }
};
static thread_local MutationModel* mutation_model=nullptr;
static void mutate(void* unit,void* output,std::int64_t scale){mutation_model->on_compute(unit,output,scale);}
static Snapshot run_mutation(smt::EconomicTask task,int mode,int chunk) {
    MutationModel model(mode,chunk);mutation_model=&model;mutation_callback=&mutate;
    task(model.callable.bytes);mutation_callback=nullptr;mutation_model=nullptr;
    check(!model.events.empty(),"mutation scenario executed callback");
    return model.snapshot();
}

struct GuardedPage {
    std::byte* base;
    GuardedPage() {
        base=static_cast<std::byte*>(VirtualAlloc(nullptr,12288,MEM_RESERVE,PAGE_NOACCESS));
        check(base && VirtualAlloc(base+4096,4096,MEM_COMMIT,PAGE_READWRITE),"guarded page");
    }
    ~GuardedPage(){VirtualFree(base,0,MEM_RELEASE);}
    std::byte* end(){return base+8192;}
};
static unsigned fallback_calls=0;
static void* fallback_argument=nullptr;
static void fallback_spy(void* callable){++fallback_calls;fallback_argument=callable;}
static unsigned check_entry_selection() {
    struct Case {std::int32_t chunk,total;bool fallback;};
    constexpr auto limit=INT_MAX-(1<<24);
    const Case cases[]={{0,0,true},{-1,7,true},{INT_MIN,0,true},{(1<<20)+1,0,true},
                        {INT_MAX,0,true},{1,-1,true},{1,INT_MIN,true},{1,limit+1,true},
                        {1,INT_MAX,true},{-1,-1,true},{1,0,false},{1<<20,0,false},
                        {1,limit,false},{1<<20,limit,false},{7,31,false},{32,33,false}};
    GuardedPage callable_page,state_page;
    auto* callable=callable_page.end()-16;auto* state=state_page.end()-36;
    put(callable,8,static_cast<void*>(state));
    smt::original_economic=&fallback_spy;
    // A null compute pointer and inaccessible context detect entering work on
    // these exhausted or delegated cases. No malformed native loop is executed.
    smt::economic_policy={nullptr,0};
    for(const auto& test:cases) {
        std::memset(state,0x6c,36);put(state,0,test.total);put(state,24,test.total);put(state,32,test.chunk);
        std::array<std::byte,36> before;std::memcpy(before.data(),state,36);
        fallback_calls=0;fallback_argument=nullptr;
        smt::economic_batch_entry(callable);
        check(fallback_calls==unsigned(test.fallback),"production fallback call count");
        if(test.fallback) {
            check(fallback_argument==callable,"production fallback argument");
            check(!std::memcmp(state,before.data(),36),"fallback leaves state untouched before delegation");
        } else {
            check(get<LONG>(state,0)==test.total+test.chunk,"accepted exhausted workset claims once");
            check(!std::memcmp(state+4,before.data()+4,32),"exhausted workset writes only counter");
        }
    }
    return sizeof(cases)/sizeof(cases[0]);
}

int main(int argc,char** argv) {
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
    if(argc!=3)return 2;
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);check(build,"named build is reviewed");
    FILE* f=std::fopen(argv[2],"rb");check(f,"open fixture");
    char magic[8];check(std::fread(magic,1,8,f)==8 && std::memcmp(magic,"SMTECO01",8)==0,"fixture magic");
    // The harness variant, by the reviewed routine's size: where the callback call is, and (4.6.1) where the live-id
    // count and table are loaded (each instruction's displacement and end).
    struct Variant {std::size_t size,call;int count_disp,count_end,table_disp,table_end;};
    const Variant variants[]={{0xc9,0x94,0,0,0,0},{0xe8,0xaf,0x83,0x87,0x8f,0x93}};
    const Variant* variant=nullptr;
    for(const auto& v:variants)if(v.size==build->economic_batch.size)variant=&v;
    check(variant,"a harness variant for the reviewed routine's size");
    // One page of code, then one page of data the routine's RIP loads reach: the live count and the table pointer.
    auto* code=static_cast<unsigned char*>(VirtualAlloc(nullptr,8192,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));check(code,"allocate fixture");
    check(std::fread(code,1,variant->size,f)==variant->size,"read wrapper");std::fclose(f);
    check(smt::routine_matches(build->economic_batch,code,variant->size),"economic fixture fingerprint matches the named build");
    std::printf("Fixture build: %s\n",build->id);
    live_check=variant->count_disp!=0;
    check(live_check==(build->economic_id_check.id_table_rva!=0),"the adapter names the live-id table exactly when the routine reads it");
    for(int i=0;i<1024;++i)live_ids[i]=live(i)?(std::uint32_t(i==0||i%7==0?0xffffff:i)|0xa5000000u):0;
    for(int i=0;i<8;++i)if(live(i))live_ids[i]=std::uint32_t(i)|0xa5000000u;  // the mutation model's ids
    if(live_check) {
        unsigned char* data=code+4096;
        std::memcpy(data,&live_count,4);std::memcpy(data+8,&live_table,8);
        const std::int32_t count_disp=static_cast<std::int32_t>(4096-variant->count_end);
        const std::int32_t table_disp=static_cast<std::int32_t>(4096+8-variant->table_end);
        std::memcpy(code+variant->count_disp,&count_disp,4);std::memcpy(code+variant->table_disp,&table_disp,4);
    }
    std::int32_t disp=static_cast<std::int32_t>(512-(variant->call+5));std::memcpy(code+variant->call+1,&disp,4);
    code[512]=0x48;code[513]=0xb8;
    auto pointer=reinterpret_cast<std::uintptr_t>(&compute);std::memcpy(code+514,&pointer,8);
    code[522]=0xff;code[523]=0xe0;
    DWORD old;check(VirtualProtect(code,4096,PAGE_EXECUTE_READ,&old),"protect fixture");
    check(FlushInstructionCache(GetCurrentProcess(),code,4096),"flush fixture");
    auto original=reinterpret_cast<void(*)(void*)>(code);
    smt::original_economic=original;
    unsigned scenarios=0;
    for(int n : {0,1,7,31,32,33,127,513})for(int chunk:{1,7,32,128})for(int workers:{1,2,4}) {
        Model baseline(n,chunk),unchanged(n,chunk),bounded(n,chunk),entry(n,chunk),entry_bounded(n,chunk);
        auto run=[&](Model& m,int mode) {
            smt::economic_policy=policy(compute,mode==4?5:0);
            std::vector<std::thread> pool;
            for(int i=0;i<workers;++i)pool.emplace_back([&m,mode,original]{
                if(mode==0)original(m.callable.bytes);
                else if(mode>=3)smt::economic_batch_entry(m.callable.bytes);
                else smt::run_economic_container_batch(m.callable.bytes,policy(compute,mode==1?0:5));
            });
            for(auto& t:pool)t.join();m.verify();
        };
        run(baseline,0);run(unchanged,1);run(bounded,2);run(entry,3);run(entry_bounded,4);
        check(baseline.counter()==unchanged.counter(),"unchanged-policy atomic counter semantics");
        check(baseline.counter()==entry.counter(),"production entry atomic counter semantics");
        check(bounded.counter()==entry_bounded.counter(),"capped production entry atomic counter semantics");
        ++scenarios;
    }
    const auto selection_cases=check_entry_selection();
    smt::economic_policy=policy(compute,0);
    std::vector<Snapshot> baseline_mutations;
    for(int mode=1;mode<=8;++mode)for(int chunk:{1,2,3,8})baseline_mutations.push_back(run_mutation(original,mode,chunk));
    check(MH_Initialize()==MH_OK,"initialize economic fixture hook");
    check(MH_CreateHook(code,reinterpret_cast<void*>(&smt::economic_batch_entry),
                        reinterpret_cast<void**>(&smt::original_economic))==MH_OK,"create economic production hook");
    check(MH_EnableHook(code)==MH_OK,"enable economic production hook");
    auto verify_mutations=[&](smt::EconomicTask task) {
        unsigned i=0;
        for(int mode=1;mode<=8;++mode)for(int chunk:{1,2,3,8})
            check(run_mutation(task,mode,chunk)==baseline_mutations[i++],"callback mutation/reload contract");
    };
    verify_mutations(&smt::economic_batch_entry);verify_mutations(original);verify_mutations(smt::original_economic);
    // A callback that changes the ledger count exposes why chunk capping is
    // not generally equivalent without a recovered callback contract. Native
    // retains the initial count for all six items; a cap refreshes it sooner.
    // (With the live-id check, an item whose id is not live is skipped either way: count only the live ones.)
    const auto live_among=[](int n){std::size_t k=0;for(int i=0;i<n;++i)k+=live(i);return k;};
    const auto native_visibility=run_mutation(smt::original_economic,3,8);
    check(native_visibility.events.size()==live_among(6),"native count is cached for the batch");
    for(int cap:{1,5}) {
        smt::economic_policy=policy(compute,cap);
        const auto capped_visibility=run_mutation(original,3,8);
        check(capped_visibility.events.size()==live_among(cap) && capped_visibility!=native_visibility,
              "synthetic witness: chunk cap changes callback-visible reload cadence");
    }
    smt::economic_policy=policy(compute,0);
    // These rejected bounds terminate in the native routine without touching
    // context. Exercise genuine fallback through the installed trampoline.
    for(int chunk:{0,-1,1<<21}) {
        Model model(0,chunk);original(model.callable.bytes);
        check(model.counter()==chunk,"hook delegates rejected chunk through trampoline");
    }
    {
        Model model(0,1);put(model.state.bytes,24,-1);original(model.callable.bytes);
        check(model.counter()==1,"hook delegates negative total through trampoline");
    }
    check(MH_DisableHook(code)==MH_OK && MH_RemoveHook(code)==MH_OK && MH_Uninitialize()==MH_OK,"restore economic fixture");
    verify_mutations(original);
    smt::original_economic=nullptr;smt::economic_policy={};
    VirtualFree(code,0,MEM_RELEASE);
    std::printf("PASS: %u economic scenarios with 1/2/4 workers through loop and production entry; %u guarded selection cases; 32 callback-mutation scenarios through direct/hooked/trampoline/restored paths; four native fallbacks; two cap non-equivalence witnesses. Authoritative economic arithmetic and game exceptions not tested.\n",scenarios,selection_cases);
}
