// The parallel line's worker pool: exactly-once coverage, full join, serial fallbacks, exceptions, and the
// multiplayer guard. Runs no game code.
#include "parallel_pool.hpp"
#include "parallel_guard.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
struct Coverage { std::atomic<int>* hits; std::size_t* plain; std::thread::id* who; };
void cover(void* c,std::size_t i) {
    auto& cv=*static_cast<Coverage*>(c);
    cv.hits[i].fetch_add(1,std::memory_order_relaxed);
    cv.plain[i]=i*2654435761u;                       // non-atomic write; must be visible after the join
    if(cv.who) cv.who[i]=std::this_thread::get_id();
}

bool run_coverage(std::size_t count,std::size_t chunk,bool expect_parallel_threads) {
    std::unique_ptr<std::atomic<int>[]> hits(new std::atomic<int>[count?count:1]);
    std::vector<std::size_t> plain(count,0);
    std::vector<std::thread::id> who(count);
    for(std::size_t i=0;i<count;++i) hits[i]=0;
    Coverage cv{hits.get(),plain.data(),who.data()};
    smt::parallel_for(count,&cover,&cv,chunk);
    bool other_thread=false;
    for(std::size_t i=0;i<count;++i) {
        if(hits[i].load()!=1 || plain[i]!=i*2654435761u) return false;
        other_thread|=who[i]!=std::this_thread::get_id();
    }
    if(!expect_parallel_threads) return !other_thread;
    return true;
}

// Serial order witness: a serial fallback must visit indices in order on the calling thread.
struct Order { std::vector<std::size_t> seen; std::thread::id caller; bool wrong_thread=false; };
void record(void* c,std::size_t i){ auto& o=*static_cast<Order*>(c); o.seen.push_back(i); o.wrong_thread|=std::this_thread::get_id()!=o.caller; }
bool serial_in_order(std::size_t count) {
    Order o; o.caller=std::this_thread::get_id();
    smt::parallel_for(count,&record,&o,1);
    if(o.wrong_thread || o.seen.size()!=count) return false;
    for(std::size_t i=0;i<count;++i) if(o.seen[i]!=i) return false;
    return true;
}

std::atomic<int> nested_inner_parallel{0}, nested_total{0};
void inner(void*,std::size_t){ nested_total.fetch_add(1); if(!smt::inside_parallel_for()) nested_inner_parallel.fetch_add(1); }
void outer(void*,std::size_t){
    const auto before=smt::parallel_stats().serial_calls;
    smt::parallel_for(50,&inner,nullptr,1);
    if(smt::parallel_stats().serial_calls==before) nested_inner_parallel.fetch_add(1000);   // nested call must be serial
}

std::atomic<int> thrown_ran{0};
void thrower(void*,std::size_t i){ thrown_ran.fetch_add(1); if(i==137) throw std::runtime_error("index 137"); }
}

int main() {
    const std::size_t workers=smt::start_parallel_pool(4);
    check(workers==4,"pool starts four workers");
    check(smt::start_parallel_pool(8)==4,"pool start is idempotent");

    // 1. Unarmed guard, no test override: every call is serial, in order, on the caller's thread.
    for(std::size_t n:{0u,1u,2u,5u,1000u}) check(serial_in_order(n),"unarmed guard runs serially in index order");
    check(run_coverage(4096,8,false),"unarmed guard never uses a worker");

    // 2. Parallel coverage, many shapes.
    smt::allow_parallel_without_guard_for_tests(true);
    unsigned shapes=0;
    for(std::size_t n:{0u,1u,2u,3u,7u,8u,63u,64u,65u,1000u,4096u,100003u})
        for(std::size_t chunk:{0u,1u,3u,64u,1000u,200000u}) { check(run_coverage(n,chunk,true),"every index exactly once, results visible after the join"); ++shapes; }
    bool used_workers=false;
    for(int attempt=0;attempt<50 && !used_workers;++attempt) used_workers=!run_coverage(20000,1,false);
    check(used_workers,"large jobs actually reach the workers");

    // 3. Lifetime: thousands of tiny back-to-back jobs (late-waking workers must neither exit nor touch a dead job).
    for(int i=0;i<20000;++i) check(run_coverage(2+(i%5),1,true),"tiny job coverage");
    check(run_coverage(100000,7,true),"pool still complete after tiny jobs");

    // 4. Concurrent submitters from outside threads serialise safely.
    std::atomic<bool> concurrent_ok{true};
    std::vector<std::thread> outside;
    for(int t=0;t<4;++t) outside.emplace_back([&]{ for(int i=0;i<500;++i) if(!run_coverage(997,5,true)) concurrent_ok=false; });
    for(auto& t:outside) t.join();
    check(concurrent_ok.load(),"concurrent submitters");

    // 5. Nesting runs the inner loop serially.
    smt::parallel_for(64,&outer,nullptr,1);
    check(nested_total.load()==64*50,"nested loops complete");
    check(nested_inner_parallel.load()==0,"nested parallel_for runs serially inside a worker");

    // 6. An exception reaches the caller after the join; the pool keeps working.
    bool caught=false;
    try { smt::parallel_for(10000,&thrower,nullptr,16); } catch(const std::runtime_error& e) { caught=std::strcmp(e.what(),"index 137")==0; }
    check(caught,"first exception rethrown on the caller");
    check(thrown_ran.load()>=138 && thrown_ran.load()<=10000,"indices before the failure ran");
    check(run_coverage(50000,3,true),"pool usable after an exception");

    // 7. The multiplayer guard decides, live.
    smt::allow_parallel_without_guard_for_tests(false);
    alignas(64) static unsigned char image[0x2000]{};
    alignas(64) static unsigned char application[0x400]{};
    smt::MultiplayerGuard guard{{0x10,1,"x"},0x100,0x180};
    *reinterpret_cast<unsigned char**>(image+guard.global_rva)=application;
    smt::arm_multiplayer_guard(image,guard);
    application[0x180]=0;
    auto before=smt::parallel_stats();
    check(run_coverage(20000,1,true),"single-player: coverage");
    check(smt::parallel_stats().parallel_calls==before.parallel_calls+1,"single-player: the call went parallel");
    application[0x180]=1;
    before=smt::parallel_stats();
    check(run_coverage(20000,1,false),"multiplayer: serial on the caller's thread");
    check(smt::parallel_stats().serial_calls==before.serial_calls+1 && smt::parallel_stats().parallel_calls==before.parallel_calls,
          "multiplayer: the call stayed serial");
    for(std::size_t n:{3u,500u}) check(serial_in_order(n),"multiplayer: index order preserved");
    application[0x180]=0;
    *reinterpret_cast<unsigned char**>(image+guard.global_rva)=nullptr;
    before=smt::parallel_stats();
    smt::parallel_for(2000,[](void*,std::size_t){},nullptr,1);
    check(smt::parallel_stats().parallel_calls==before.parallel_calls+1,"null application pointer counts as single-player");

    std::printf("parallel_pool_test: %zu workers, %u coverage shapes, 20000 tiny jobs, 4 concurrent submitters, nesting, exceptions, live guard: passed\n",
                workers,shapes);
    return 0;
}
