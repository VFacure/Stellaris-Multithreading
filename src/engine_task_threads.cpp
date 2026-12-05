#include "engine_task_threads.hpp"
#include "dll_files.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>

namespace smt {
EngineSpawn original_engine_spawn=nullptr;
namespace {
// Written by configure_engine_task_threads before the hook is enabled, then only read.
unsigned char* image=nullptr;
EngineTaskThreadsLayout bound{};
unsigned hardware=0;
// The last grow's result: written on the main thread at start-up, published by `ready`.
EngineTaskThreadsResult last{};
std::atomic<bool> ready{false};
char line[240]={};

template<class T> T load(const unsigned char* at) noexcept { T value; std::memcpy(&value,at,sizeof value); return value; }

unsigned char* pool() noexcept {
    return image && bound.pool_global_rva ? load<unsigned char*>(image+bound.pool_global_rva) : nullptr;
}

// The activity summary (feature_activity.hpp): the workers the feature added to the engine's normal group, read now
// from the published pool. 0, NO WORK, on a machine where the engine already runs one worker per hardware thread.
void read_added(std::uint64_t (&totals)[activity_slots]) noexcept {
    if(!ready.load(std::memory_order_acquire)) return;
    const std::int32_t now=engine_task_threads_count();
    totals[0]=last.before>=0 && now>last.before?static_cast<std::uint64_t>(now-last.before):0;
}
ActivityCounter engine_threads_activity{"engine_task_threads", Feature2::engine_task_threads,
                                        {{activity_in_place, "engine workers added"}}, &read_added};

void write(const char* text) noexcept {
    std::snprintf(line,sizeof line,"%s",text);
    append_dll_log(line);
}
}

std::int32_t engine_task_threads_target(unsigned threads,std::uint32_t capacity) noexcept {
    if(threads<=1 || capacity<2) return 0;
    std::uint32_t target=threads-1;
    if(target>31) target=31;
    if(target>capacity-1) target=capacity-1;
    return static_cast<std::int32_t>(target);
}

void configure_engine_task_threads(unsigned char* base,const EngineTaskThreadsLayout& layout,unsigned threads) noexcept {
    bound=layout;
    hardware=threads?threads:std::thread::hardware_concurrency();
    image=base;
}

std::int32_t engine_task_threads_count() noexcept {
    const unsigned char* p=pool();
    return p?load<std::int32_t>(p+bound.count_offset):-1;
}

EngineTaskThreadsResult grow_engine_task_threads() noexcept {
    EngineTaskThreadsResult r{};
    r.target=engine_task_threads_target(hardware,bound.capacity);
    unsigned char* p=pool();
    char text[240];
    if(!p) {
        std::snprintf(text,sizeof text,"engine_task_threads: the engine published no task pool; nothing changed");
    } else {
        r.pool=true;
        r.before=load<std::int32_t>(p+bound.count_offset);
        if(r.before<0 || static_cast<std::uint32_t>(r.before)>=bound.capacity) {
            r.after=r.before;
            std::snprintf(text,sizeof text,"engine_task_threads: the engine's normal task group reads %d workers, outside "
                          "its %u slots; nothing changed",r.before,bound.capacity);
        } else if(r.before>=r.target) {
            r.after=r.before;
            std::snprintf(text,sizeof text,"engine_task_threads: the engine's normal task group keeps its %d workers "
                          "(%u hardware threads); nothing to add",r.before,hardware);
        } else {
            using Resize=void(*)(void* pool,std::int32_t count,std::int32_t group);
            const auto resize=reinterpret_cast<Resize>(reinterpret_cast<std::uintptr_t>(image+bound.resize.rva));
            resize(p,r.target,static_cast<std::int32_t>(bound.normal_group));
            r.resized=true;
            r.after=load<std::int32_t>(p+bound.count_offset);
            std::snprintf(text,sizeof text,"engine_task_threads: the engine's normal task group grew from %d to %d workers "
                          "(%u hardware threads); its parallel passes make up to %d tasks%s",r.before,r.after,hardware,
                          r.after+1,r.after==r.target?"":" (the resize stopped short)");
        }
    }
    last=r;
    ready.store(true,std::memory_order_release);
    write(text);
    return r;
}

bool note_engine_task_threads_running() noexcept {
    const std::int32_t now=engine_task_threads_count();
    if(now<0) return false;
    char text[200];
    std::snprintf(text,sizeof text,"engine_task_threads: the engine's task pool already runs (an injected start); its "
                  "normal group keeps its %d workers",now);
    write(text);
    return true;
}

EngineTaskThreadsResult engine_task_threads_last() noexcept {
    return ready.load(std::memory_order_acquire)?last:EngineTaskThreadsResult{};
}
const char* engine_task_threads_line() noexcept { return line; }

bool engine_spawn_entry(std::int32_t threads) {
    const bool started=original_engine_spawn(threads);
    grow_engine_task_threads();
    return started;
}
}
