#include "offload.hpp"
#include "feature_activity.hpp"
#include "parallel_guard.hpp"
#include "parallel_pool.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
#include <windows.h>

namespace smt {
namespace {
constexpr std::size_t page_size = 4096;
constexpr std::size_t max_fenced_pages = 8192;   // 32 MB of declared ranges; a larger set is not fenced
constexpr std::size_t max_guard_ranges = 64;
constexpr std::size_t task_slots = 16;
constexpr std::size_t max_lanes = 8;
constexpr DWORD outside_wait_ms = 2000;          // how long a write from outside waits for the workers to end
constexpr std::uint32_t gain_checks = 8;         // checked passes before a site is judged for gain

std::atomic<OffloadSite*> site_head{nullptr};
std::atomic<OffloadLineSink> line_sink{nullptr};
std::atomic<bool> test_override{false};
thread_local int worker_role = 0;                // above 0 while this thread computes for an offload

std::uint64_t now_ticks() noexcept {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return static_cast<std::uint64_t>(value.QuadPart);
}
double ticks_to_ms(std::uint64_t ticks) noexcept {
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(ticks) * 1000.0 / static_cast<double>(frequency.QuadPart);
}
bool may_offload() noexcept { return parallel_work_allowed() || test_override.load(std::memory_order_relaxed); }

const char* reason_text(OffloadReason reason) noexcept {
    switch (reason) {
    case OffloadReason::mismatch: return "the offloaded result differed from the serial one";
    case OffloadReason::guard_worker_write: return "a worker wrote memory the site declared read-only";
    case OffloadReason::guard_outside_write: return "another thread wrote memory the workers were reading";
    case OffloadReason::no_gain: return "the offload was not faster than the serial run on this machine";
    case OffloadReason::error: return "the work threw";
    default: return "none";
    }
}
const char* state_text(OffloadState state) noexcept {
    switch (state) {
    case OffloadState::active: return "active";
    case OffloadState::stepped_aside: return "stepped aside";
    default: return "failed";
    }
}

// --- The fence ---------------------------------------------------------------------------------------------------
// One fence at a time, process-wide. While it is up, every page that holds a byte of a declared range and was plain
// read-write is read-only. A write that trips it is counted, the page is opened for the rest of the pass, and the
// write goes on; a write from a thread that is not computing for the offload first waits for the workers to end.
struct FencedPage { std::uintptr_t base; DWORD original; };
struct Fence {
    std::atomic<bool> held{false};               // a pass owns the fence
    std::atomic<bool> up{false};                 // pages are protected
    std::atomic<bool> workers_running{false};
    std::atomic<std::uint32_t> hits{0}, neighbours{0};
    std::atomic<std::uint32_t> first_reason{0};
    FencedPage pages[max_fenced_pages];
    std::size_t page_count = 0;
    OffloadGuardRange ranges[max_guard_ranges];
    std::size_t range_count = 0;
    std::mutex open_mutex;                       // one thread opens a page at a time
};
Fence fence;
std::atomic<void*> fence_handler{nullptr};

bool writable_now(std::uintptr_t address) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof info)) return false;
    const DWORD plain = info.Protect & 0xff;
    return info.State == MEM_COMMIT &&
           (plain == PAGE_READWRITE || plain == PAGE_WRITECOPY || plain == PAGE_EXECUTE_READWRITE ||
            plain == PAGE_EXECUTE_WRITECOPY);
}

LONG CALLBACK fence_fault(EXCEPTION_POINTERS* info) noexcept {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2 ||
        record->ExceptionInformation[0] != 1)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto address = static_cast<std::uintptr_t>(record->ExceptionInformation[1]);
    const std::uintptr_t base = address & ~(page_size - 1);
    bool declared = false;
    {
        std::lock_guard lock(fence.open_mutex);
        // With the fence down, or the page not one of its own: a fenced page that was opened or restored between the
        // fault and this handler is writable again, so the write can go; anything else is not the fence's fault.
        const FencedPage* first = fence.pages;
        const FencedPage* end = first + fence.page_count;
        const FencedPage* page = fence.up.load(std::memory_order_acquire)
            ? std::lower_bound(first, end, base, [](const FencedPage& p, std::uintptr_t b) { return p.base < b; })
            : end;
        if (page == end || page->base != base)
            return writable_now(address) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
        for (std::size_t i = 0; i < fence.range_count; ++i) {
            const auto begin = reinterpret_cast<std::uintptr_t>(fence.ranges[i].begin);
            const auto stop = reinterpret_cast<std::uintptr_t>(fence.ranges[i].end);
            if (address >= begin && address < stop) { declared = true; break; }
        }
    }
    if (declared) {
        fence.hits.fetch_add(1, std::memory_order_relaxed);
        std::uint32_t none = 0;
        fence.first_reason.compare_exchange_strong(
            none, static_cast<std::uint32_t>(worker_role > 0 ? OffloadReason::guard_worker_write
                                                             : OffloadReason::guard_outside_write));
        if (worker_role == 0) {
            // The write would change what the workers read. Hold it until they have ended.
            const DWORD started = GetTickCount();
            while (fence.workers_running.load(std::memory_order_acquire) && GetTickCount() - started < outside_wait_ms)
                Sleep(0);
        }
    } else {
        fence.neighbours.fetch_add(1, std::memory_order_relaxed);
    }
    {
        // Every fenced page was plain read-write before the fence (fence_raise takes no other).
        std::lock_guard lock(fence.open_mutex);
        DWORD old = 0;
        if (!writable_now(address)) VirtualProtect(reinterpret_cast<void*>(base), page_size, PAGE_READWRITE, &old);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Takes the fence for this pass and protects the ranges. False when another pass holds it or the ranges do not fit:
// the pass then runs without a guard.
bool fence_raise(const OffloadGuardRange* ranges, std::size_t count) noexcept {
    if (!ranges || !count || count > max_guard_ranges) return false;
    bool expected = false;
    if (!fence.held.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return false;
    if (!fence_handler.load(std::memory_order_acquire)) {
        void* handler = AddVectoredExceptionHandler(1, &fence_fault);
        if (!handler) { fence.held.store(false, std::memory_order_release); return false; }
        fence_handler.store(handler, std::memory_order_release);
    }
    std::lock_guard lock(fence.open_mutex);
    fence.page_count = 0;
    fence.range_count = count;
    fence.hits.store(0); fence.neighbours.store(0); fence.first_reason.store(0);
    std::size_t pages = 0;
    for (std::size_t i = 0; i < count; ++i) {
        fence.ranges[i] = ranges[i];
        const auto begin = reinterpret_cast<std::uintptr_t>(ranges[i].begin) & ~(page_size - 1);
        const auto stop = reinterpret_cast<std::uintptr_t>(ranges[i].end);
        for (std::uintptr_t page = begin; page < stop; page += page_size) {
            if (pages == max_fenced_pages) { fence.held.store(false, std::memory_order_release); return false; }
            fence.pages[pages++] = {page, 0};
        }
    }
    std::sort(fence.pages, fence.pages + pages, [](const FencedPage& a, const FencedPage& b) { return a.base < b.base; });
    std::size_t kept = 0;
    for (std::size_t i = 0; i < pages; ++i) {
        if (kept && fence.pages[kept - 1].base == fence.pages[i].base) continue;
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(fence.pages[i].base), &info, sizeof info)) continue;
        if (info.State != MEM_COMMIT || info.Protect != PAGE_READWRITE) continue;   // only plain read-write pages
        fence.pages[kept++] = {fence.pages[i].base, PAGE_READWRITE};
    }
    fence.page_count = kept;
    fence.workers_running.store(true, std::memory_order_release);
    fence.up.store(true, std::memory_order_release);
    for (std::size_t i = 0; i < kept; ++i) {
        DWORD old = 0;
        VirtualProtect(reinterpret_cast<void*>(fence.pages[i].base), page_size, PAGE_READONLY, &old);
    }
    return true;
}

// The workers of the fenced pass have ended: a write that waited may go on.
void fence_workers_ended() noexcept { fence.workers_running.store(false, std::memory_order_release); }

struct FenceResult { std::uint32_t hits = 0, neighbours = 0; OffloadReason reason = OffloadReason::none; };
FenceResult fence_lower() noexcept {
    fence_workers_ended();
    {
        std::lock_guard lock(fence.open_mutex);
        for (std::size_t i = 0; i < fence.page_count; ++i) {
            DWORD old = 0;
            VirtualProtect(reinterpret_cast<void*>(fence.pages[i].base), page_size, fence.pages[i].original, &old);
        }
        fence.up.store(false, std::memory_order_release);
    }
    FenceResult result{fence.hits.load(), fence.neighbours.load(), static_cast<OffloadReason>(fence.first_reason.load())};
    fence.held.store(false, std::memory_order_release);
    return result;
}

// --- Background lanes --------------------------------------------------------------------------------------------
enum class SlotState : std::uint32_t { free = 0, queued, running, done };
struct TaskSlot {
    std::atomic<SlotState> state{SlotState::free};
    OffloadSite* site = nullptr;
    OffloadWork work;
    std::uint64_t serial = 0;
    bool checked = false, fenced = false;
    std::uint64_t started = 0;
};
TaskSlot slots[task_slots];
std::mutex lane_mutex;                           // guards the slots' queue transitions and `next_serial`
std::condition_variable lane_wake, lane_done;
std::uint64_t next_serial = 0;
std::atomic<std::size_t> lane_total{0};
std::mutex start_mutex;

void run_task(TaskSlot& slot) noexcept {
    ++worker_role;
    try { slot.work.task(slot.work.context, slot.work.result); } catch (...) {}
    --worker_role;
    if (slot.fenced) fence_workers_ended();
    {
        std::lock_guard lock(lane_mutex);
        slot.state.store(SlotState::done, std::memory_order_release);
    }
    lane_done.notify_all();
}

void lane_loop() noexcept {
    for (;;) {
        TaskSlot* taken = nullptr;
        {
            std::unique_lock lock(lane_mutex);
            lane_wake.wait(lock, [&] {
                for (TaskSlot& slot : slots)
                    if (slot.state.load(std::memory_order_relaxed) == SlotState::queued) { taken = &slot; return true; }
                return false;
            });
            taken->state.store(SlotState::running, std::memory_order_release);
        }
        run_task(*taken);
    }
}

// Whether pass number `seen` (0 first) of a site is checked.
bool pass_is_checked(const OffloadCheckPolicy& policy, std::uint64_t seen) noexcept {
    if (seen < policy.first) return true;
    return policy.every && (seen - policy.first) % policy.every == policy.every - 1;
}
}

struct OffloadAccess {
    static std::uint64_t next_pass(OffloadSite& site) noexcept { return site.passes_seen_.fetch_add(1, std::memory_order_relaxed); }
    static const OffloadCheckPolicy& policy(const OffloadSite& site) noexcept { return site.policy_; }
    static void refused(OffloadSite& site) noexcept { site.refused_.fetch_add(1, std::memory_order_relaxed); }
    // The pass time since the last call, for the report.
    static std::uint64_t window_ticks(OffloadSite& site) noexcept {
        const std::uint64_t total = site.pass_ticks_.load(std::memory_order_relaxed);
        return total - site.reported_ticks_.exchange(total, std::memory_order_relaxed);
    }
    static void ran(OffloadSite& site, std::size_t items, std::uint64_t ticks) noexcept {
        site.offloaded_.fetch_add(1, std::memory_order_relaxed);
        site.items_.fetch_add(items, std::memory_order_relaxed);
        site.pass_ticks_.fetch_add(ticks, std::memory_order_relaxed);
    }
    // Books one checked pass. Returns false when the site left `active` because of it.
    static bool checked(OffloadSite& site, bool equal, std::uint64_t detail, const FenceResult& guard,
                        std::uint64_t parallel_ticks, std::uint64_t serial_ticks) noexcept {
        const std::uint64_t checks = site.checked_.fetch_add(1, std::memory_order_relaxed) + 1;
        site.guard_hits_.fetch_add(guard.hits, std::memory_order_relaxed);
        site.neighbours_.fetch_add(guard.neighbours, std::memory_order_relaxed);
        const std::uint64_t parallel = site.check_parallel_ticks_.fetch_add(parallel_ticks, std::memory_order_relaxed) + parallel_ticks;
        const std::uint64_t serial = site.check_serial_ticks_.fetch_add(serial_ticks, std::memory_order_relaxed) + serial_ticks;
        if (guard.hits) { site.leave(OffloadState::failed, guard.reason, guard.hits); return false; }
        if (!equal) {
            site.mismatches_.fetch_add(1, std::memory_order_relaxed);
            site.leave(OffloadState::failed, OffloadReason::mismatch, detail);
            return false;
        }
        if (site.policy_.step_aside && checks == gain_checks && parallel >= serial) {
            site.leave(OffloadState::stepped_aside, OffloadReason::no_gain, checks);
            return false;
        }
        return true;
    }
};

OffloadSite::OffloadSite(const char* name, OffloadCheckPolicy policy) noexcept : name_(name), policy_(policy) {
    OffloadSite* head = site_head.load(std::memory_order_relaxed);
    do next_ = head;
    while (!site_head.compare_exchange_weak(head, this, std::memory_order_release, std::memory_order_relaxed));
}

OffloadTotals OffloadSite::totals() const noexcept {
    OffloadTotals t;
    t.offloaded = offloaded_.load(); t.refused = refused_.load(); t.checked = checked_.load();
    t.mismatches = mismatches_.load(); t.guard_hits = guard_hits_.load(); t.neighbour_writes = neighbours_.load();
    t.items = items_.load(); t.pass_ticks = pass_ticks_.load();
    t.check_parallel_ticks = check_parallel_ticks_.load(); t.check_serial_ticks = check_serial_ticks_.load();
    return t;
}

void OffloadSite::leave(OffloadState state, OffloadReason reason, std::uint64_t detail) noexcept {
    OffloadState expected = OffloadState::active;
    if (!state_.compare_exchange_strong(expected, state, std::memory_order_acq_rel)) return;
    reason_.store(reason, std::memory_order_release);
    if (const OffloadLineSink sink = line_sink.load(std::memory_order_acquire)) {
        char line[320];
        std::snprintf(line, sizeof line, "offload %s: %s, serial for the rest of the session: %s (detail %llu)", name_,
                      state_text(state), reason_text(reason), static_cast<unsigned long long>(detail));
        sink(line);
    }
}

void OffloadSite::note(const char* text) const noexcept {
    if (const OffloadLineSink sink = line_sink.load(std::memory_order_acquire)) {
        char line[320];
        std::snprintf(line, sizeof line, "offload %s: %s", name_, text);
        sink(line);
    }
}

void OffloadSite::reset_for_tests(OffloadCheckPolicy policy) noexcept {
    policy_ = policy;
    state_.store(OffloadState::active); reason_.store(OffloadReason::none);
    for (auto* counter : {&offloaded_, &refused_, &checked_, &mismatches_, &guard_hits_, &neighbours_, &items_,
                          &pass_ticks_, &check_parallel_ticks_, &check_serial_ticks_, &passes_seen_, &reported_ticks_})
        counter->store(0);
}

OffloadSite* offload_sites() noexcept { return site_head.load(std::memory_order_acquire); }
void set_offload_log(OffloadLineSink sink) noexcept { line_sink.store(sink, std::memory_order_release); }
void allow_offload_without_guard_for_tests(bool allow) noexcept {
    test_override.store(allow);
    allow_parallel_without_guard_for_tests(allow);
}

void offload_report(std::uint32_t days) noexcept {
    const OffloadLineSink sink = line_sink.load(std::memory_order_acquire);
    if (!sink) return;
    for (OffloadSite* site = offload_sites(); site; site = site->next()) {
        const OffloadTotals t = site->totals();
        if (!t.offloaded && !t.refused) continue;
        char line[480];
        const double per_day = days ? ticks_to_ms(OffloadAccess::window_ticks(*site)) / days : 0.0;
        std::snprintf(line, sizeof line,
                      "offload %s: %s; passes offloaded %llu, serial %llu; items %llu; checked %llu (mismatches %llu, "
                      "guard hits %llu, neighbour writes %llu); main thread %.3f ms a day over the last %u days; "
                      "checked passes since start-up: offloaded %.3f ms, serial %.3f ms",
                      site->name(), state_text(site->state()), static_cast<unsigned long long>(t.offloaded),
                      static_cast<unsigned long long>(t.refused), static_cast<unsigned long long>(t.items),
                      static_cast<unsigned long long>(t.checked), static_cast<unsigned long long>(t.mismatches),
                      static_cast<unsigned long long>(t.guard_hits), static_cast<unsigned long long>(t.neighbour_writes),
                      per_day, days, ticks_to_ms(t.check_parallel_ticks), ticks_to_ms(t.check_serial_ticks));
        sink(line);
    }
}

// --- Shape 1 -----------------------------------------------------------------------------------------------------
namespace {
struct ItemsRun { const OffloadItems* pass; unsigned char* results; };
void compute_item(void* context, std::size_t index) {
    auto& run = *static_cast<ItemsRun*>(context);
    ++worker_role;
    try {
        run.pass->compute(run.pass->context, index, run.results + index * run.pass->result_size);
    } catch (...) { --worker_role; throw; }
    --worker_role;
}

// The lean passes (set_offload_lean). Set once at start-up.
std::atomic<bool> lean{false};
std::atomic<std::uint64_t> lean_passes{0}, lean_items{0};

// A lean pass's item, on whichever thread claimed it: computed into this thread's own result, zeroed for it as the
// compute's contract says, then applied at once. Nothing of it is left for the calling thread.
void compute_apply_item(void* context, std::size_t index) {
    const OffloadItems& pass = *static_cast<const OffloadItems*>(context);
    thread_local std::vector<unsigned char> scratch;
    if (scratch.size() < pass.result_size) scratch.resize(pass.result_size);
    std::memset(scratch.data(), 0, pass.result_size);
    ++worker_role;
    try {
        pass.compute(pass.context, index, scratch.data());
    } catch (...) { --worker_role; throw; }
    --worker_role;
    pass.apply(pass.context, index, scratch.data());
}

void read_lean(std::uint64_t (&out)[activity_slots]) noexcept {
    const OffloadLeanTotals t = offload_lean_totals();
    out[0] = t.joins; out[1] = t.items; out[2] = t.passes; out[3] = t.joins_slept;
}
ActivityCounter lean_activity{"offload_lean", Feature2::offload_lean,
                              {{activity_work, "parallel passes joined lean"},
                               {activity_work, "items applied on the workers"},
                               {activity_other, "passes applied on the workers"},
                               {activity_other, "joins that slept after the spin"}},
                              &read_lean};
}

void set_offload_lean(bool on) noexcept {
    lean.store(on, std::memory_order_relaxed);
    set_parallel_lean_join(on);
}
bool offload_lean() noexcept { return lean.load(std::memory_order_relaxed); }
OffloadLeanTotals offload_lean_totals() noexcept {
    const ParallelJoinStats joins = parallel_join_stats();
    return {lean_passes.load(std::memory_order_relaxed), lean_items.load(std::memory_order_relaxed), joins.lean,
            joins.slept};
}

bool offload_items(OffloadSite& site, const OffloadItems& pass) {
    if (site.state() != OffloadState::active || pass.count < pass.minimum || pass.count < 2 || !pass.compute ||
        !pass.apply || !pass.result_size || inside_parallel_for() || !may_offload()) {
        OffloadAccess::refused(site);
        return false;
    }
    static thread_local std::vector<unsigned char> offloaded, serial;
    const std::size_t bytes = pass.count * pass.result_size;
    const bool checked = pass_is_checked(OffloadAccess::policy(site), OffloadAccess::next_pass(site));
    const std::uint64_t begin = now_ticks();
    if (!checked && pass.apply_anywhere && lean.load(std::memory_order_relaxed)) {
        // Lean: the workers compute and apply each item; no buffer of results, no apply on this thread.
        try {
            parallel_for(pass.count, &compute_apply_item, const_cast<OffloadItems*>(&pass), pass.chunk ? pass.chunk : 1, 2);
        } catch (...) {
            // Some items may be applied; the site reads none of them, since the pass returns false (apply_anywhere).
            site.leave(OffloadState::failed, OffloadReason::error);
            OffloadAccess::refused(site);
            return false;
        }
        lean_passes.fetch_add(1, std::memory_order_relaxed);
        lean_items.fetch_add(pass.count, std::memory_order_relaxed);
        OffloadAccess::ran(site, pass.count, now_ticks() - begin);
        return true;
    }
    try {
        offloaded.assign(bytes, 0);
        if (checked) serial.assign(bytes, 0);
    } catch (...) { OffloadAccess::refused(site); return false; }
    ItemsRun run{&pass, offloaded.data()};
    const bool fenced = checked && fence_raise(pass.guard, pass.guard_count);
    bool threw = false;
    try {
        parallel_for(pass.count, &compute_item, &run, pass.chunk ? pass.chunk : 1, 2);
    } catch (...) { threw = true; }
    const FenceResult guard = fenced ? fence_lower() : FenceResult{};
    if (threw) {
        // Nothing was applied, so the engine's state is as it was: the caller runs the serial path.
        site.leave(OffloadState::failed, OffloadReason::error);
        OffloadAccess::refused(site);
        return false;
    }
    const unsigned char* results = offloaded.data();
    if (checked) {
        const std::uint64_t middle = now_ticks();
        for (std::size_t i = 0; i < pass.count; ++i)
            pass.compute(pass.context, i, serial.data() + i * pass.result_size);
        const std::uint64_t after = now_ticks();
        std::uint64_t differing = 0;
        bool equal = true;
        for (std::size_t i = 0; i < pass.count && equal; ++i)
            if (std::memcmp(offloaded.data() + i * pass.result_size, serial.data() + i * pass.result_size, pass.result_size)) {
                equal = false;
                differing = i;
            }
        OffloadAccess::checked(site, equal, differing, guard, middle - begin, after - middle);
        results = serial.data();                 // the serial result is the one applied
    }
    for (std::size_t i = 0; i < pass.count; ++i) pass.apply(pass.context, i, results + i * pass.result_size);
    OffloadAccess::ran(site, pass.count, now_ticks() - begin);
    return true;
}

// --- Shapes 2 and 3 ----------------------------------------------------------------------------------------------
OffloadTicket offload_start(OffloadSite& site, const OffloadWork& work) {
    if (site.state() != OffloadState::active || !work.task || !may_offload() || (work.exact && !work.result_size) ||
        (work.result_size && !work.result)) {
        OffloadAccess::refused(site);
        return {};
    }
    TaskSlot* slot = nullptr;
    std::uint32_t index = 0;
    {
        std::lock_guard lock(lane_mutex);
        for (std::uint32_t i = 0; i < task_slots; ++i) {
            const SlotState state = slots[i].state.load(std::memory_order_relaxed);
            if (state != SlotState::free && slots[i].site == &site) { slot = nullptr; index = task_slots; break; }
            if (state == SlotState::free && !slot) { slot = &slots[i]; index = i; }
        }
        if (!slot || index == task_slots) { OffloadAccess::refused(site); return {}; }
        slot->site = &site;
        slot->work = work;
        slot->serial = ++next_serial;
        slot->checked = pass_is_checked(OffloadAccess::policy(site), OffloadAccess::next_pass(site));
        slot->started = now_ticks();
        slot->fenced = slot->checked && fence_raise(work.guard, work.guard_count);
        slot->state.store(SlotState::queued, std::memory_order_release);
    }
    lane_wake.notify_one();
    return {index, slot->serial};
}

bool offload_join(OffloadSite& site, OffloadTicket ticket) {
    if (!ticket.valid() || ticket.slot >= task_slots) return false;
    TaskSlot& slot = slots[ticket.slot];
    const std::uint64_t entered = now_ticks();
    bool inline_run = false;
    {
        std::unique_lock lock(lane_mutex);
        if (slot.serial != ticket.serial || slot.site != &site || slot.state.load() == SlotState::free) return false;
        if (slot.state.load() == SlotState::queued) {
            slot.state.store(SlotState::running, std::memory_order_release);   // no lane took it: run it here
            inline_run = true;
        } else {
            lane_done.wait(lock, [&] { return slot.state.load() == SlotState::done; });
        }
    }
    if (inline_run) run_task(slot);
    const FenceResult guard = slot.fenced ? fence_lower() : FenceResult{};
    const std::uint64_t joined = now_ticks();
    if (slot.checked) {
        // The caller is at its fixed point: nothing else runs for this site, so a second run here is the serial one.
        // A result the guard doubts is computed again as well, so the caller always gets a serial result.
        bool equal = true;
        std::uint64_t offloaded_ticks = 0, serial_ticks = 1;   // without a second run the site is not judged for gain
        if (slot.work.exact || guard.hits) {
            std::vector<unsigned char> first(static_cast<const unsigned char*>(slot.work.result),
                                             static_cast<const unsigned char*>(slot.work.result) + slot.work.result_size);
            if (slot.work.result_size) std::memset(slot.work.result, 0, slot.work.result_size);
            slot.work.task(slot.work.context, slot.work.result);
            offloaded_ticks = joined - entered;   // what the offloaded run cost the joining thread
            serial_ticks = now_ticks() - joined;
            equal = !slot.work.exact || !std::memcmp(first.data(), slot.work.result, slot.work.result_size);
        }
        OffloadAccess::checked(site, equal, 0, guard, offloaded_ticks, serial_ticks);
    }
    OffloadAccess::ran(site, 1, joined - entered);
    {
        std::lock_guard lock(lane_mutex);
        slot.site = nullptr;
        slot.state.store(SlotState::free, std::memory_order_release);
    }
    return true;
}

// --- The machine -------------------------------------------------------------------------------------------------
std::size_t offload_lane_count(unsigned hardware_threads, unsigned engine_workers) noexcept {
    const unsigned taken = 1 + engine_workers;
    if (hardware_threads <= taken) return 0;
    const std::size_t left = hardware_threads - taken;
    return left > max_lanes ? max_lanes : left;
}

std::size_t start_offload(std::size_t lanes) noexcept {
    std::lock_guard lock(start_mutex);
    start_parallel_pool();
    if (lanes > max_lanes) lanes = max_lanes;
    while (lane_total.load() < lanes && start_detached_thread(&lane_loop)) lane_total.fetch_add(1);
    return lane_total.load();
}
}
