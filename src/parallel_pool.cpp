#include "parallel_pool.hpp"
#include "parallel_guard.hpp"
#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

namespace smt {
namespace {
struct Job {
    std::size_t count=0, chunk=1;
    ParallelBody body=nullptr;
    void* context=nullptr;
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};       // indices finished or skipped
    std::atomic<bool> failed{false};
    std::size_t active=0;                   // workers inside work(); guarded by pool_mutex
    std::exception_ptr error;               // written once, by whoever sets `failed` first
};

thread_local bool in_parallel=false;
std::atomic<bool> test_override{false};
std::atomic<std::uint64_t> parallel_count{0}, serial_count{0};

std::mutex pool_mutex;                      // guards `current`, `generation`, Job::active
std::condition_variable wake, finished;
Job* current=nullptr;
std::uint64_t generation=0;
std::atomic<std::size_t> worker_count{0};           // detached workers live until process exit, like the pinned DLL
std::mutex submit_mutex;                    // one parallel_for at a time from different outside threads

void work(Job& job) {
    in_parallel=true;
    for(;;) {
        const std::size_t begin=job.next.fetch_add(job.chunk,std::memory_order_relaxed);
        if(begin>=job.count) break;
        const std::size_t end=begin+job.chunk<job.count?begin+job.chunk:job.count;
        if(!job.failed.load(std::memory_order_acquire)) {
            try {
                for(std::size_t i=begin;i<end;++i) job.body(job.context,i);
            } catch(...) {
                bool expected=false;
                if(job.failed.compare_exchange_strong(expected,true,std::memory_order_acq_rel)) job.error=std::current_exception();
            }
        }
        job.done.fetch_add(end-begin,std::memory_order_acq_rel);
    }
    in_parallel=false;
}

void worker_loop() {
    std::uint64_t seen=0;
    for(;;) {
        Job* job=nullptr;
        {
            std::unique_lock lock(pool_mutex);
            wake.wait(lock,[&]{ return generation!=seen; });
            seen=generation;
            job=current;                    // null when the job already finished: nothing to do
            if(!job) continue;
            ++job->active;                  // the submitter cannot free `job` while this is non-zero
        }
        work(*job);
        {
            std::lock_guard lock(pool_mutex);
            --job->active;
            finished.notify_all();
        }
    }
}

void run_serial(std::size_t count,ParallelBody body,void* context) {
    serial_count.fetch_add(1,std::memory_order_relaxed);
    for(std::size_t i=0;i<count;++i) body(context,i);
}
}

std::size_t start_parallel_pool(std::size_t count) noexcept {
    std::lock_guard submit(submit_mutex);
    if(const auto n=worker_count.load()) return n;
    if(!count) {
        const unsigned hardware=std::thread::hardware_concurrency();
        count=hardware>1?hardware-1:0;
    }
    if(count>31) count=31;
    try {
        for(std::size_t i=0;i<count;++i) { std::thread(worker_loop).detach(); worker_count.fetch_add(1); }
    } catch(...) {}
    return worker_count.load();
}

bool start_detached_thread(void (*loop)() noexcept) noexcept {
    try { std::thread(loop).detach(); } catch(...) { return false; }
    return true;
}

void allow_parallel_without_guard_for_tests(bool allow) noexcept { test_override.store(allow); }
bool inside_parallel_for() noexcept { return in_parallel; }
ParallelStats parallel_stats() noexcept { return {parallel_count.load(),serial_count.load()}; }

void parallel_for(std::size_t count,ParallelBody body,void* context,std::size_t chunk,std::size_t minimum_parallel) {
    if(!chunk) chunk=1;
    const bool allowed=parallel_work_allowed() || test_override.load(std::memory_order_relaxed);
    if(!allowed || in_parallel || count<minimum_parallel || count<2 || !worker_count)
        return run_serial(count,body,context);
    std::lock_guard submit(submit_mutex);
    Job job;
    job.count=count; job.chunk=chunk; job.body=body; job.context=context;
    {
        std::lock_guard lock(pool_mutex);
        current=&job;
        ++generation;
    }
    wake.notify_all();
    work(job);                              // the caller claims chunks too
    {
        std::unique_lock lock(pool_mutex);
        current=nullptr;                    // workers waking from now on take nothing
        finished.wait(lock,[&]{ return job.active==0; });
    }
    // The caller's own work() returned only when every chunk was claimed, and every worker that claimed one has
    // left work(), so every index ran (or was skipped after a failure) exactly once.
    parallel_count.fetch_add(1,std::memory_order_relaxed);
    if(job.failed.load(std::memory_order_acquire)) std::rethrow_exception(job.error);
}
}
