#include "parallel_pool.hpp"
#include "feature_activity.hpp"
#include "parallel_guard.hpp"
#include <atomic>
#include <condition_variable>
#include <exception>
#include <immintrin.h>
#include <mutex>
#include <thread>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace smt {
namespace {
struct Job {
    std::size_t count=0, chunk=1;
    ParallelBody body=nullptr;
    void* context=nullptr;
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};       // indices finished or skipped
    std::atomic<bool> failed{false};
    // Workers inside work(). Changed only under pool_mutex; the lean join also reads it without the lock, and a worker's
    // decrement releases everything it wrote for the job.
    std::atomic<std::size_t> active{0};
    std::exception_ptr error;               // written once, by whoever sets `failed` first
};

thread_local bool in_parallel=false;
std::atomic<bool> test_override{false};
std::atomic<std::uint64_t> parallel_count{0}, serial_count{0};
std::atomic<bool> lean_join{false};
std::atomic<std::uint64_t> lean_joins{0}, lean_slept{0};
constexpr std::int64_t lean_spin_us=50;     // how long the caller spins for the last worker before it sleeps
// The wake tree (set_parallel_wake_tree): how many sleepers each wake step rouses, and its counts.
std::atomic<bool> wake_tree{false};
constexpr unsigned wake_fanout=2;
std::atomic<std::uint64_t> tree_passes{0}, submitter_wakes{0}, worker_wakes{0};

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
            job->active.fetch_add(1,std::memory_order_relaxed);   // the submitter cannot free `job` while non-zero
        }
        // The wake tree: chunks still unclaimed, so more hands help; this worker wakes the next ones, off the submitter.
        if(wake_tree.load(std::memory_order_relaxed) && job->next.load(std::memory_order_relaxed)<job->count) {
            for(unsigned k=0;k<wake_fanout;++k) wake.notify_one();
            worker_wakes.fetch_add(wake_fanout,std::memory_order_relaxed);
        }
        work(*job);
        {
            std::lock_guard lock(pool_mutex);
            // Nothing reads `job` after this decrement: under the lean join the submitter may return the moment it sees
            // zero. The lean join is woken only by the last worker to leave.
            const bool last=job->active.fetch_sub(1,std::memory_order_acq_rel)==1;
            if(last || !lean_join.load(std::memory_order_relaxed)) finished.notify_all();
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
void set_parallel_lean_join(bool on) noexcept { lean_join.store(on); }
ParallelJoinStats parallel_join_stats() noexcept { return {lean_joins.load(),lean_slept.load()}; }
void set_parallel_wake_tree(bool on) noexcept { wake_tree.store(on); }
ParallelWakeStats parallel_wake_stats() noexcept { return {tree_passes.load(),submitter_wakes.load(),worker_wakes.load()}; }

namespace {
// The activity summary (feature_activity.hpp): passes woken as a tree, and the wake calls each side made.
void read_wake_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const ParallelWakeStats s=parallel_wake_stats();
    out[0]=s.passes; out[1]=s.submitter; out[2]=s.workers;
}
ActivityCounter wake_activity{"pool_wake_tree",Feature2::pool_wake_tree,
                              {{activity_work,"passes woken as a tree"},
                               {activity_other,"wake calls by the submitting thread"},
                               {activity_other,"wake calls by the workers"}},
                              &read_wake_activity};
}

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
    if(wake_tree.load(std::memory_order_relaxed)) {
        // Two wake calls; the woken workers wake the rest while chunks remain (worker_loop).
        for(unsigned k=0;k<wake_fanout;++k) wake.notify_one();
        tree_passes.fetch_add(1,std::memory_order_relaxed);
        submitter_wakes.fetch_add(wake_fanout,std::memory_order_relaxed);
    } else {
        wake.notify_all();
    }
    work(job);                              // the caller claims chunks too
    if(!lean_join.load(std::memory_order_relaxed)) {
        std::unique_lock lock(pool_mutex);
        current=nullptr;                    // workers waking from now on take nothing
        finished.wait(lock,[&]{ return job.active.load(std::memory_order_acquire)==0; });
    } else {
        {
            std::lock_guard lock(pool_mutex);
            current=nullptr;                // workers waking from now on take nothing; the rest are counted in `active`
        }
        // Every chunk is claimed: the workers still inside are finishing their last one. Spin for them first, then sleep
        // until the last one leaves (it wakes this thread under the lock, after its decrement).
        if(job.active.load(std::memory_order_acquire)!=0) {
            static const std::int64_t frequency=[] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
            LARGE_INTEGER start, now;
            QueryPerformanceCounter(&start);
            for(unsigned round=1; job.active.load(std::memory_order_acquire)!=0; ++round) {
                _mm_pause();
                if(round%16) continue;
                QueryPerformanceCounter(&now);
                if((now.QuadPart-start.QuadPart)*1000000>=lean_spin_us*frequency) break;
            }
        }
        if(job.active.load(std::memory_order_acquire)!=0) {
            lean_slept.fetch_add(1,std::memory_order_relaxed);
            std::unique_lock lock(pool_mutex);
            finished.wait(lock,[&]{ return job.active.load(std::memory_order_acquire)==0; });
        }
        lean_joins.fetch_add(1,std::memory_order_relaxed);
    }
    // The caller's own work() returned only when every chunk was claimed, and every worker that claimed one has
    // left work(), so every index ran (or was skipped after a failure) exactly once.
    parallel_count.fetch_add(1,std::memory_order_relaxed);
    if(job.failed.load(std::memory_order_acquire)) std::rethrow_exception(job.error);
}
}
