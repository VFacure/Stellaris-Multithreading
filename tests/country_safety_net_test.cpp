// The safety net (country_safety_net.hpp) on model countries.
//
//   country_safety_net_test
//
// The "engine" is this test's own `.engine` code section: the model country work lives there, so the net treats it as
// engine code it may abandon, and everything else (the C runtime, the system, the net itself) as code it must not.
// Countries are objects of the reviewed 4.6.0 size side by side in one array, as in the game. Each pass gives every
// country a behaviour:
//
//   clean      reads its own and its neighbours' inputs, writes a partial and then a final result to its own buffer,
//              and defers one call;
//   other      a clean run that then adds to another country's tally (a write past the fence);
//   own        the same into its own country (also past the fence: no country is writable during a pass);
//   global     writes the watched global;
//   neighbour  writes an unwatched byte that shares a page with the global;
//   fault      dereferences an unmapped address;
//   locked     takes a spinlock that lives in its country: the exchange is a write past the fence, so the run is
//              abandoned before the lock is taken;
//   foreign    asks the C runtime (memset) to fill another country's tally: let through, the run tainted, and every
//              run in progress meanwhile discarded (the page was open).
//
// The test fails unless, for every pass:
//   - results, tallies and the global equal a plain serial run of the same behaviours, in index order;
//   - exactly the clean countries are kept, each committed once on the calling thread in index order, and every other
//     country runs the serial path once, in index order, after all commits;
//   - each discarded run's partial result and deferred call are thrown away, and each discard is counted under its kind;
//   - an abandoned spinlock was never taken, and every page has its own protection back afterwards;
//   - a thread beside the pass that writes a country waits for the fence and its write lands.
// It also checks the fence that cannot be put up (every country serial), a pass inside a run (serial), and a
// throwing run (nothing kept, the exception passed on, the fence down). Thousands of passes on eight threads with random
// behaviours provoke the interleavings; TSan does not exist for this toolchain.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_safety_net.hpp"
#include "parallel_pool.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr std::size_t page=0x1000, country_size=0x3c48, countries=64;
constexpr std::size_t input_offset=0x100, tally_offset=0x208, lock_offset=0x300, bystander_offset=0x2400;
enum Behaviour : int { clean, other, own, global, neighbour, fault, locked, foreign, behaviours };

struct World {
    unsigned char* array=nullptr;           // the countries, side by side
    unsigned char* globals=nullptr;         // one page: the watched word at 0, an unwatched byte at 0x800
    std::uint64_t* results=nullptr;         // each country's own buffer (pages of their own)
    std::uint64_t* partials=nullptr;
    int behaviour[countries]{};
    std::vector<smt::FenceRange> fence;
    unsigned char* country(std::size_t i) const { return array+i*country_size; }
};
World world;

#define ENGINE __attribute__((section(".engine"),noinline))
// The C runtime's memset, called through a pointer so that no copy of it is inlined into the engine section.
void* (*volatile system_fill)(void*,int,std::size_t)=std::memset;
template<class T> inline volatile T& at(unsigned char* p) { return *reinterpret_cast<volatile T*>(p); }

ENGINE std::uint64_t model_value(std::size_t i) {
    std::uint64_t v=at<std::uint64_t>(world.country(i)+input_offset)*31;
    v+=at<std::uint64_t>(world.country((i+1)%countries)+input_offset);
    v^=at<std::uint64_t>(world.country((i+countries-1)%countries)+input_offset)<<7;
    return v;
}
// One country's work. The same code runs fenced on a worker and, on the serial path, with the fence down.
ENGINE void model_work(std::size_t i) {
    const int b=world.behaviour[i];
    *reinterpret_cast<volatile std::uint64_t*>(world.partials+i)=0xdead0000u+i;
    if(b==locked) {
        volatile long* lock=reinterpret_cast<volatile long*>(world.country(i)+lock_offset);
        const ULONGLONG start=GetTickCount64();
        for(std::uint64_t spins=1;__atomic_exchange_n(lock,1,__ATOMIC_ACQUIRE);++spins)
            if(!(spins&0xfffff) && GetTickCount64()-start>10000) { std::fprintf(stderr,"FAIL: a model spinlock was left taken\n"); std::_Exit(3); }
        *reinterpret_cast<volatile std::uint64_t*>(world.results+i)=model_value(i);
        __atomic_store_n(lock,0,__ATOMIC_RELEASE);
        return;
    }
    std::uint64_t v=model_value(i);
    if(b==other) at<std::uint64_t>(world.country((i+5)%countries)+tally_offset)+=i+1;
    if(b==own) at<std::uint64_t>(world.country(i)+tally_offset)+=i+1;
    if(b==global) at<std::uint64_t>(world.globals)+=i+1;
    if(b==neighbour) at<std::uint8_t>(world.globals+0x800)=static_cast<std::uint8_t>(i);
    if(b==fault) v+=*reinterpret_cast<volatile std::uint64_t*>(static_cast<std::uintptr_t>(0x10));
    if(b==foreign) system_fill(world.country((i+9)%countries)+tally_offset+8,0x40+static_cast<int>(i%64),8);
    *reinterpret_cast<volatile std::uint64_t*>(world.results+i)=v;
}

struct Ledger { std::vector<std::size_t> committed, serial, deferred; std::vector<std::size_t> deferred_order; };
Ledger ledger;
std::vector<std::uint64_t> kept_results;
const std::thread::id main_thread=std::this_thread::get_id();
std::atomic<bool> off_main{false};

void deferred(void*,std::uint64_t index,std::uint64_t) {
    if(std::this_thread::get_id()!=main_thread) off_main=true;
    ledger.deferred.push_back(static_cast<std::size_t>(index));
}
void work(void*,std::size_t i) {
    model_work(i);
    if(world.behaviour[i]!=fault) smt::defer(deferred,nullptr,i);
}
void commit(void*,std::size_t i) {
    if(std::this_thread::get_id()!=main_thread) off_main=true;
    ledger.committed.push_back(i);
    kept_results[i]=world.results[i];
}
void serial(void*,std::size_t i) {
    if(std::this_thread::get_id()!=main_thread) off_main=true;
    ledger.serial.push_back(i);
    world.behaviour[i]=world.behaviour[i]==fault?clean:world.behaviour[i];   // the engine's own fault would crash it too
    model_work(i);
    smt::defer(deferred,nullptr,i);
    kept_results[i]=world.results[i];
}

const IMAGE_SECTION_HEADER* section(const char* name) {
    auto* base=reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* s=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i) if(!std::strncmp(reinterpret_cast<const char*>(s[i].Name),name,8)) return &s[i];
    return nullptr;
}
bool all_writable() {
    const auto ok=[](const void* p,std::size_t n) {
        for(std::size_t o=0;o<n;o+=page) {
            MEMORY_BASIC_INFORMATION info{};
            if(!VirtualQuery(static_cast<const unsigned char*>(p)+o,&info,sizeof(info)) || info.Protect!=PAGE_READWRITE) return false;
        }
        return true;
    };
    return ok(world.array,countries*country_size) && ok(world.globals,page);
}

struct Snapshot { std::vector<std::uint64_t> results, tallies; std::uint64_t global=0; std::uint8_t neighbour=0; };
Snapshot snapshot(const std::vector<std::uint64_t>& results) {
    Snapshot s{results,{},at<std::uint64_t>(world.globals),at<std::uint8_t>(world.globals+0x800)};
    for(std::size_t i=0;i<countries;++i) {
        s.tallies.push_back(static_cast<std::uint64_t>(at<std::uint64_t>(world.country(i)+tally_offset)));
        s.tallies.push_back(static_cast<std::uint64_t>(at<std::uint64_t>(world.country(i)+tally_offset+8)));
    }
    return s;
}
void reset_state() {
    for(std::size_t i=0;i<countries;++i) {
        at<std::uint64_t>(world.country(i)+tally_offset)=0;
        at<std::uint64_t>(world.country(i)+tally_offset+8)=0;
        at<long>(world.country(i)+lock_offset)=0;
        world.results[i]=world.partials[i]=0;
    }
    at<std::uint64_t>(world.globals)=0;
    at<std::uint8_t>(world.globals+0x800)=0;
}
// The reference: the same behaviours, run serially in index order with nothing fenced.
Snapshot reference(const int* behaviours) {
    reset_state();
    std::vector<std::uint64_t> results(countries);
    for(std::size_t i=0;i<countries;++i) {
        world.behaviour[i]=behaviours[i]==fault?clean:behaviours[i];
        model_work(i);
        results[i]=world.results[i];
    }
    return snapshot(results);
}

smt::SafetyNetPass make_pass() {
    smt::SafetyNetPass pass;
    pass.count=countries; pass.work=work; pass.commit=commit; pass.serial=serial;
    pass.fence=world.fence.data(); pass.fence_count=world.fence.size();
    return pass;
}

// One pass of the given behaviours, checked against the reference.
smt::SafetyNetStats run_and_check(const int* behaviours) {
    const Snapshot expected=reference(behaviours);
    reset_state();
    ledger=Ledger{};
    kept_results.assign(countries,0);
    for(std::size_t i=0;i<countries;++i) world.behaviour[i]=behaviours[i];
    const smt::SafetyNetStats stats=smt::run_guarded_country_split(make_pass());
    check(!off_main,"commits, serial runs and deferred calls happen on the calling thread");
    check(all_writable(),"every fenced page has its own protection back after the pass");
    const Snapshot got=snapshot(kept_results);
    check(got.results==expected.results,"every country's result equals the serial run's");
    check(got.tallies==expected.tallies,"writes past the fence happen once, by the serial path, as in the serial run");
    check(got.global==expected.global && got.neighbour==expected.neighbour,"the global and its page equal the serial run's");
    // Which countries were kept, and in what order.
    std::vector<std::size_t> want_kept,want_serial;
    for(std::size_t i=0;i<countries;++i) (behaviours[i]==clean?want_kept:want_serial).push_back(i);
    if(std::getenv("SMT_NET_DEBUG") && ledger.committed!=want_kept) {
        for(std::size_t i=0;i<countries;++i) std::fprintf(stderr,"%d",behaviours[i]);
        std::fprintf(stderr,"\nkept %llu fb %llu v %llu nb %llu f %llu t %llu fs %llu bw %llu bs %llu unf %llu pf %llu\n",
            (unsigned long long)stats.kept,(unsigned long long)stats.fallbacks,(unsigned long long)stats.violations,
            (unsigned long long)stats.neighbour_writes,(unsigned long long)stats.faults,(unsigned long long)stats.tainted,
            (unsigned long long)stats.foreign_steps,(unsigned long long)stats.bystander_waits,(unsigned long long)stats.bystander_steps,
            (unsigned long long)stats.unfenced_passes,(unsigned long long)stats.protect_failures);
    }
    check(ledger.committed==want_kept,"exactly the clean countries are kept, in index order");
    check(ledger.serial==want_serial,"every other country runs the serial path once, in index order");
    std::vector<std::size_t> want_deferred=want_kept;
    want_deferred.insert(want_deferred.end(),want_serial.begin(),want_serial.end());
    check(ledger.deferred==want_deferred,"kept runs' calls are replayed first, in order; discarded runs' calls are thrown away");
    for(std::size_t i=0;i<countries;++i)
        check(at<long>(world.country(i)+lock_offset)==0,"a spinlock inside the fence is never left taken");
    std::uint64_t n[Behaviour::behaviours]{};
    for(std::size_t i=0;i<countries;++i) ++n[behaviours[i]];
    check(stats.kept==want_kept.size() && stats.fallbacks==want_serial.size() && stats.countries==countries,"kept and fallback counts");
    check(stats.violations==n[other]+n[own]+n[global]+n[locked],"each write to a fence range by engine code is counted as a violation");
    check(stats.neighbour_writes==n[neighbour],"each write to another byte of a fenced page is counted apart");
    check(stats.faults==n[fault],"each other fault of engine code is counted");
    check(stats.tainted==n[foreign] && stats.foreign_steps>=n[foreign],"each fenced write by the system is stepped through and taints its run");
    return stats;
}

std::atomic<bool> bystander_stop{false};
std::atomic<std::uint64_t> bystander_writes{0};
void bystander() {
    // A game thread beside the pass: it writes a field of country 3 that no country's work reads.
    while(!bystander_stop.load()) {
        at<std::uint64_t>(world.country(3)+bystander_offset)+=1;
        bystander_writes.fetch_add(1);
        std::this_thread::yield();
    }
}

void throwing_work(void*,std::size_t i) { if(i==17) throw std::runtime_error("model"); model_work(i); }
std::atomic<int> nested_serial{0};
smt::SafetyNetStats nested_stats{};
void nested_serial_path(void*,std::size_t) { nested_serial.fetch_add(1); }
void nesting_work(void*,std::size_t i) {
    if(i==0) {
        smt::SafetyNetPass inner;
        inner.count=3; inner.work=nesting_work; inner.serial=nested_serial_path;
        nested_stats=smt::run_guarded_country_split(inner);
    }
}
}

int main() {
    const IMAGE_SECTION_HEADER* engine=section(".engine");
    check(engine!=nullptr,"the model engine code has its own section");
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    check(smt::configure_safety_net(base+engine->VirtualAddress,engine->Misc.VirtualSize,50),"the net installs its handler");
    check(!smt::configure_safety_net(base,1),"the net is configured once");
    smt::allow_parallel_without_guard_for_tests(true);
    check(smt::start_parallel_pool(7)==7,"seven workers beside the calling thread");

    world.array=static_cast<unsigned char*>(VirtualAlloc(nullptr,countries*country_size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    world.globals=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    world.results=static_cast<std::uint64_t*>(VirtualAlloc(nullptr,page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    world.partials=static_cast<std::uint64_t*>(VirtualAlloc(nullptr,page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(world.array && world.globals && world.results && world.partials,"allocate the model");
    for(std::size_t i=0;i<countries;++i) at<std::uint64_t>(world.country(i)+input_offset)=0x1000+i*i;
    for(std::size_t i=0;i<countries;++i) {
        const auto b=reinterpret_cast<std::uintptr_t>(world.country(i));
        world.fence.push_back({b,b+country_size});
    }
    world.fence.push_back({reinterpret_cast<std::uintptr_t>(world.globals),reinterpret_cast<std::uintptr_t>(world.globals)+8});

    // 1. Every country clean, then each behaviour alone at a few positions.
    int b[countries]{};
    smt::SafetyNetStats s=run_and_check(b);
    check(s.kept==countries && s.fallbacks==0,"a pass of clean countries keeps them all");
    for(int kind=other;kind<behaviours;++kind) for(std::size_t at_index:{std::size_t{0},std::size_t{31},countries-1}) {
        for(auto& x:b) x=clean;
        b[at_index]=kind;
        run_and_check(b);
    }
    // 2. Random mixtures, many passes, with a thread writing a country beside them.
    std::thread side(bystander);
    std::mt19937 random(12345);
    std::uint64_t discarded=0,waits=0;
    for(int round=0;round<1500;++round) {
        const int dirty=static_cast<int>(random()%5);   // how many kinds of trouble this pass
        for(auto& x:b) x=clean;
        for(std::size_t i=0;i<countries;++i) if(dirty && random()%8==0) b[i]=1+static_cast<int>(random()%(behaviours-1));
        if(round%3==0) for(auto& x:b) if(x==clean && random()%4==0) x=locked;
        s=run_and_check(b);
        discarded+=s.fallbacks;
        waits+=s.bystander_waits;
    }
    bystander_stop=true;
    side.join();
    check(at<std::uint64_t>(world.country(3)+bystander_offset)==bystander_writes.load(),"every write of the thread beside the pass landed");
    check(waits>0,"the thread beside the pass met the fence and waited");
    check(discarded>0,"the random passes discarded runs");
    check(smt::parallel_stats().parallel_calls>0,"the passes really ran on the pool");

    // 3. A fence that cannot be put up whole: more separate page runs than the net holds. Every country runs serially.
    {
        constexpr std::size_t pieces=4100;
        auto* spread=static_cast<unsigned char*>(VirtualAlloc(nullptr,pieces*2*page,MEM_RESERVE,PAGE_NOACCESS));
        check(spread!=nullptr,"reserve the spread fence");
        std::vector<smt::FenceRange> wide;
        for(std::size_t i=0;i<pieces;++i) {
            check(VirtualAlloc(spread+i*2*page,page,MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a spread page");
            wide.push_back({reinterpret_cast<std::uintptr_t>(spread+i*2*page),reinterpret_cast<std::uintptr_t>(spread+i*2*page)+8});
        }
        reset_state(); ledger=Ledger{}; kept_results.assign(countries,0);
        for(auto& x:b) x=clean;
        for(std::size_t i=0;i<countries;++i) world.behaviour[i]=clean;
        smt::SafetyNetPass pass=make_pass();
        pass.fence=wide.data(); pass.fence_count=wide.size();
        s=smt::run_guarded_country_split(pass);
        check(s.unfenced_passes==1 && s.fallbacks==countries && s.kept==0 && ledger.committed.empty() && ledger.serial.size()==countries,
              "a fence that cannot be put up whole runs every country serially");
        bool restored=true;
        for(std::size_t i=0;i<pieces;++i) {
            MEMORY_BASIC_INFORMATION info{};
            VirtualQuery(spread+i*2*page,&info,sizeof(info));
            restored&=info.Protect==PAGE_READWRITE;
        }
        check(restored,"the part of a failed fence that went up comes down again");
    }
    // 4. A pass inside a run: serial, unfenced, and the outer pass is unharmed.
    {
        reset_state(); ledger=Ledger{}; kept_results.assign(countries,0);
        smt::SafetyNetPass pass=make_pass();
        pass.work=nesting_work; pass.commit=nullptr;
        s=smt::run_guarded_country_split(pass);
        check(nested_serial.load()==3 && nested_stats.unfenced_passes==1 && nested_stats.fallbacks==3,"a pass inside a run runs serially");
        check(s.kept==countries,"the outer pass keeps its runs");
    }
    // 5. A throwing run: the exception is passed on, nothing is kept, the fence is down.
    {
        reset_state(); ledger=Ledger{}; kept_results.assign(countries,0);
        for(std::size_t i=0;i<countries;++i) world.behaviour[i]=clean;
        smt::SafetyNetPass pass=make_pass();
        pass.work=throwing_work;
        bool thrown=false;
        try { smt::run_guarded_country_split(pass); } catch(const std::runtime_error&) { thrown=true; }
        check(thrown && ledger.committed.empty() && ledger.serial.empty() && all_writable(),"a throwing run keeps nothing and lowers the fence");
    }
    // 6. Not engine code: a write past the fence by the net's caller outside a run is the game's own business. The fence
    //    is down between passes, so it simply happens.
    at<std::uint64_t>(world.country(0)+tally_offset)=7;
    check(at<std::uint64_t>(world.country(0)+tally_offset)==7,"nothing is fenced between passes");

    const smt::SafetyNetStats total=smt::safety_net_totals();
    check(total.passes>=1500 && total.violations>0 && total.neighbour_writes>0 && total.faults>0 && total.tainted>0,
          "the totals add up every pass");
    std::printf("country safety net: %llu passes, %llu countries, %llu kept, %llu fallbacks (%llu violations, %llu neighbour, "
                "%llu faults, %llu tainted), %llu bystander waits, %llu bystander steps\n",
                static_cast<unsigned long long>(total.passes),static_cast<unsigned long long>(total.countries),
                static_cast<unsigned long long>(total.kept),static_cast<unsigned long long>(total.fallbacks),
                static_cast<unsigned long long>(total.violations),static_cast<unsigned long long>(total.neighbour_writes),
                static_cast<unsigned long long>(total.faults),static_cast<unsigned long long>(total.tainted),
                static_cast<unsigned long long>(total.bystander_waits),
                static_cast<unsigned long long>(total.bystander_steps));
    return 0;
}
