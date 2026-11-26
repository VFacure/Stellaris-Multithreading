// The country split on model countries: what a split of the per-country daily pass must guarantee.
//
// Each model country draws random numbers, writes only itself, and hands its "effects" and "messages" to defer().
// The test fails when a country is worked twice or not at all, when two threads are inside one country, when a
// deferred call runs off the calling thread or out of country order, when a country's draws depend on scheduling or
// reach the main generator from the parallel step, when seeding happens after work began, or when a throwing
// country leaves calls applied or bindings behind.
#include "country_split.hpp"
#include "parallel_pool.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr int draws_per_country=5;
struct Country {
    std::atomic<int> inside{0}, runs{0};
    std::uint32_t drawn[draws_per_country]{};
    std::thread::id worked_on;
};
struct Applied { std::size_t country; std::uint64_t sequence; std::uint32_t value; };
struct World {
    std::vector<Country> countries;
    std::vector<Applied> ledger;             // shared state: only deferred calls on the calling thread may touch it
    std::thread::id main_thread=std::this_thread::get_id();
    std::atomic<bool> work_started{false}, overlap{false}, deferred_off_main{false}, main_generator_in_work{false};
    std::atomic<int> split_flag_missing{0};
    std::size_t seeds_drawn=0; bool seeded_late=false;
    std::uint32_t main_seed=0, main_counter=0;
    std::size_t throw_at=static_cast<std::size_t>(-1);
    bool nested=false;
    explicit World(std::size_t n) : countries(n) {}
};
World* world=nullptr;

// Stands for the engine's generator: main thread only.
std::uint32_t main_generator(const void*,std::uint32_t) {
    if(smt::inside_country_split()) world->main_generator_in_work=true;
    return smt::random_value(world->main_seed,world->main_counter++);
}
std::uint32_t seed_source(void*) {
    if(world->work_started) world->seeded_late=true;
    ++world->seeds_drawn;
    return main_generator(nullptr,0);
}
void apply(void*,std::uint64_t country,std::uint64_t packed) {
    if(std::this_thread::get_id()!=world->main_thread || smt::inside_country_split()) world->deferred_off_main=true;
    world->ledger.push_back({static_cast<std::size_t>(country),packed>>32,static_cast<std::uint32_t>(packed)});
}
std::uint32_t nested_seed(void*) { return 7; }
void nested_work(void*,std::size_t index) { smt::defer(apply,nullptr,1000+index,0); }
void work(void*,std::size_t index) {
    world->work_started=true;
    Country& c=world->countries[index];
    if(c.inside.fetch_add(1)!=0) world->overlap=true;
    if(!smt::inside_country_split() || !smt::bound_random_stream()) ++world->split_flag_missing;
    c.worked_on=std::this_thread::get_id();
    for(int i=0;i<draws_per_country;++i) {
        c.drawn[i]=smt::random_entry(main_generator,nullptr,0);
        smt::defer(apply,nullptr,index,(static_cast<std::uint64_t>(i)<<32)|c.drawn[i]);
    }
    if(world->nested && index==1) smt::run_country_split(3,nested_work,nullptr,nested_seed,nullptr);
    if(index==world->throw_at) { c.inside.fetch_sub(1); throw std::runtime_error("country failed"); }
    ++c.runs;
    c.inside.fetch_sub(1);
}

struct Outcome { std::vector<std::uint32_t> draws; bool used_workers=false; };
Outcome run(std::size_t n,std::uint32_t seed) {
    World w(n); w.main_seed=seed; world=&w;
    const smt::SplitStats stats=smt::run_country_split(n,work,nullptr,seed_source,nullptr);
    check(stats.countries==n && stats.deferred_calls==n*draws_per_country,"statistics count every country and call");
    check(w.seeds_drawn==n && !w.seeded_late,"one seed per country, all drawn before any work");
    check(!w.overlap,"no two threads inside one country");
    check(!w.deferred_off_main,"deferred calls run on the calling thread, outside the parallel step");
    check(!w.main_generator_in_work,"the parallel step never reaches the main generator");
    check(w.split_flag_missing==0,"work runs with its country's stream bound");
    check(!smt::inside_country_split() && !smt::bound_random_stream(),"no binding survives the split");
    check(w.ledger.size()==n*draws_per_country,"every deferred call is applied once");
    Outcome out;
    for(std::size_t i=0;i<n;++i) {
        check(w.countries[i].runs==1,"each country is worked exactly once");
        if(w.countries[i].worked_on!=w.main_thread) out.used_workers=true;
        for(int k=0;k<draws_per_country;++k) {
            const Applied& a=w.ledger[i*draws_per_country+k];
            check(a.country==i && a.sequence==static_cast<std::uint64_t>(k),"calls replay in country order, then in recorded order");
            check(a.value==w.countries[i].drawn[k],"a replayed call carries what its country recorded");
            // Country i's stream is seeded with the main generator's i-th draw and starts at counter 0.
            check(a.value==smt::random_value(smt::random_value(seed,static_cast<std::uint32_t>(i)),static_cast<std::uint32_t>(k)),
                  "a country's draws follow from the main generator's state alone");
            out.draws.push_back(a.value);
        }
    }
    world=nullptr;
    return out;
}
}

int main() {
    // Without workers or a permitting guard the pass runs serially through the same recording and replay.
    const std::size_t shapes[]={0,1,2,3,7,64,500};
    const std::size_t shape_count=sizeof(shapes)/sizeof(shapes[0]);
    std::vector<Outcome> serial;
    for(std::size_t n:shapes) { serial.push_back(run(n,0xc0ffee)); check(!serial.back().used_workers,"guarded pool keeps the pass on the calling thread"); }

    check(smt::start_parallel_pool(4)==4,"pool starts four workers");
    smt::allow_parallel_without_guard_for_tests(true);
    bool any_worker=false; unsigned runs=0;
    for(int repeat=0;repeat<30;++repeat) for(std::size_t s=0;s<shape_count;++s) {
        const Outcome parallel=run(shapes[s],0xc0ffee);
        check(parallel.draws==serial[s].draws,"parallel and serial passes end in the same state");
        any_worker|=parallel.used_workers; ++runs;
    }
    check(any_worker,"the parallel pass really used worker threads");
    check(run(64,0xc0ffee).draws!=run(64,0xc0ffef).draws,"a different main-generator state gives different streams");

    // defer() outside a split makes the call at once.
    { World w(0); world=&w; smt::defer(apply,nullptr,9,0); check(w.ledger.size()==1 && w.ledger[0].country==9,"defer outside a split calls immediately"); world=nullptr; }

    // A throwing country: the exception reaches the caller, nothing recorded is applied, no binding is left.
    for(std::size_t at:{std::size_t{0},std::size_t{31},std::size_t{63}}) {
        World w(64); w.throw_at=at; world=&w; bool thrown=false;
        try { smt::run_country_split(64,work,nullptr,seed_source,nullptr); } catch(const std::runtime_error&) { thrown=true; }
        check(thrown,"a country's exception reaches the caller");
        check(w.ledger.empty(),"no deferred call is applied after a failure");
        check(!smt::inside_country_split() && !smt::bound_random_stream(),"a failure leaves no binding on the calling thread");
        world=nullptr;
    }
    check(run(64,0xc0ffee).draws==serial[5].draws,"the pool works normally after a failed pass");

    // A split started inside a country's work hands its calls to that country, in place.
    {
        World w(4); w.nested=true; world=&w;
        smt::run_country_split(4,work,nullptr,seed_source,nullptr);
        check(!w.deferred_off_main && !w.overlap,"nested calls also run on the calling thread");
        check(w.ledger.size()==4*draws_per_country+3,"nested calls are all applied");
        const std::size_t first=2*draws_per_country;   // after the own calls of countries 0 and 1
        for(std::size_t i=0;i<3;++i) check(w.ledger[first+i].country==1000+i,"nested calls replay inside their outer country's turn");
        check(w.ledger[first+3].country==2,"the next country follows the nested calls");
        world=nullptr;
    }
    std::printf("country_split_test: %u parallel passes equal the serial pass over %zu shapes; failure, nesting and immediate-defer cases pass\n",runs,shape_count);
    return 0;
}
