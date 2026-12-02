#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "script_sampler.hpp"
#include <mutex>
#include <unordered_map>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace smt {
std::atomic<bool> script_marks_on{false};

std::atomic<std::uint64_t>& script_mark_slot() noexcept {
    static thread_local std::atomic<std::uint64_t> slot{0};
    return slot;
}

namespace {
std::atomic<std::atomic<std::uint64_t>*> watched{nullptr};
std::mutex counts_lock;
std::unordered_map<std::uint64_t, std::uint64_t>* counts = nullptr;  // guarded by counts_lock
std::uint64_t none_ticks = 0, total_ticks = 0;                       // guarded by counts_lock
std::uint32_t period = 1000;
HANDLE thread = nullptr, timer = nullptr, stop_event = nullptr;

DWORD WINAPI run(void*) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(period) * 10;  // relative, in 100 ns
    if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) return 1;
    HANDLE waits[2] = {stop_event, timer};
    for (;;) {
        // A finite wait: the timer fires every period; a stop or a failed wait ends the thread.
        const DWORD woke = WaitForMultipleObjects(2, waits, FALSE, 1000);
        if (woke == WAIT_TIMEOUT) continue;
        if (woke != WAIT_OBJECT_0 + 1) return 0;
        script_sampler_tick();
        if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) return 1;
    }
}
}

bool script_sampler_counts_only() noexcept {
    std::lock_guard<std::mutex> hold(counts_lock);
    try { if (!counts) counts = new std::unordered_map<std::uint64_t, std::uint64_t>; }
    catch (...) { return false; }
    return true;
}

void script_sampler_watch(std::atomic<std::uint64_t>* slot) noexcept { watched.store(slot, std::memory_order_release); }

void script_sampler_tick() noexcept {
    const auto* slot = watched.load(std::memory_order_acquire);
    if (!slot) return;
    const std::uint64_t word = slot->load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> hold(counts_lock);
    ++total_ticks;
    if (script_mark_kind(word) == ScriptKind::none || !counts) { ++none_ticks; return; }
    try { ++(*counts)[word]; }
    catch (...) { ++none_ticks; }  // no memory for a new row: counted as unattributed
}

bool start_script_sampler(std::uint32_t period_us) noexcept {
    if (thread || stop_event) return thread != nullptr;
    period = period_us ? period_us : 1000;
    {
        std::lock_guard<std::mutex> hold(counts_lock);
        try { if (!counts) counts = new std::unordered_map<std::uint64_t, std::uint64_t>; }
        catch (...) { return false; }
        none_ticks = total_ticks = 0;
    }
    script_sampler_watch(&script_mark_slot());
    // A high-resolution timer keeps the 1 ms period without changing the system's timer resolution; older Windows
    // falls back to a normal one.
    timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!timer || !stop_event) return false;
    // 256 KB, as the crash dump thread: every loaded DLL's DllMain runs on a new thread before `run` does (the game's
    // and the mods' too), so a small reservation can overflow before the sampler's first line.
    thread = CreateThread(nullptr, 256 * 1024, &run, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) return false;
    SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);  // samples on time; the work per tick is tiny
    script_marks_on.store(true, std::memory_order_release);
    return true;
}

void stop_script_sampler() noexcept {
    // The hooks stop marking at once; the thread sees the event and ends by itself. Nothing waits for it (the DLL
    // never joins a thread: tools/lifecycle_audit.py). Its timer and event stay open, for the thread may still be in
    // its last wait; a stopped sampler is never started again.
    script_marks_on.store(false, std::memory_order_release);
    if (stop_event) SetEvent(stop_event);
    if (thread) { CloseHandle(thread); thread = nullptr; }
}

ScriptSample script_sample_snapshot() {
    ScriptSample out;
    std::lock_guard<std::mutex> hold(counts_lock);
    out.none = none_ticks;
    out.total = total_ticks;
    out.period_us = period;
    if (counts) {
        out.objects.reserve(counts->size());
        for (const auto& [word, ticks] : *counts) out.objects.push_back({word, ticks});
    }
    return out;
}
}
