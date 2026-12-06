// The offload framework (src/offload.hpp): the three shapes, the check, the guard and the fallback. Runs no game code.
#include "offload.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

static void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}

namespace {
std::vector<std::string> lines;
void keep_line(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }
bool logged(const char* part) {
    for (const std::string& line : lines) if (line.find(part) != std::string::npos) return true;
    return false;
}

constexpr smt::OffloadCheckPolicy unchecked{0, 0, true};
constexpr smt::OffloadCheckPolicy first_checked{1, 0, true};

// A model pass: item i's result is a function of input[i]; apply appends to a log on the calling thread.
struct Model {
    std::vector<std::uint64_t> input;
    std::vector<std::pair<std::size_t, std::uint64_t>> applied;
    std::thread::id caller = std::this_thread::get_id();
    bool applied_elsewhere = false;
    std::atomic<std::uint64_t> computes{0};
    std::atomic<std::uint64_t> counter{0};      // a shared value: a compute that reads it is not repeatable
    unsigned char* shared = nullptr;            // memory a compute may wrongly write
    enum class Fault { none, unrepeatable, write_declared, write_neighbour, slow_off_caller, throws } fault = Fault::none;
};
std::uint64_t mix(std::uint64_t x) { x ^= x >> 31; x *= 0x9e3779b97f4a7c15ull; return x ^ (x >> 29); }
void spin_microseconds(unsigned us) {
    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    do QueryPerformanceCounter(&now);
    while ((now.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart < us);
}
void model_compute(void* context, std::size_t index, void* result) {
    auto& model = *static_cast<Model*>(context);
    model.computes.fetch_add(1);
    std::uint64_t value = mix(model.input[index]);
    switch (model.fault) {
    case Model::Fault::unrepeatable: value = model.counter.fetch_add(1); break;
    case Model::Fault::write_declared: model.shared[index % 64] = 1; break;
    case Model::Fault::write_neighbour: model.shared[2000] = 1; break;
    case Model::Fault::slow_off_caller:
        spin_microseconds(20);
        if (std::this_thread::get_id() != model.caller) Sleep(5);
        break;
    case Model::Fault::throws: if (index == 7) throw std::runtime_error("item 7"); break;
    default: break;
    }
    std::memcpy(result, &value, sizeof value);
}
void model_apply(void* context, std::size_t index, const void* result) {
    auto& model = *static_cast<Model*>(context);
    std::uint64_t value;
    std::memcpy(&value, result, sizeof value);
    model.applied.emplace_back(index, value);
    model.applied_elsewhere |= std::this_thread::get_id() != model.caller;
}
smt::OffloadItems items_of(Model& model) {
    smt::OffloadItems pass;
    pass.count = model.input.size();
    pass.result_size = sizeof(std::uint64_t);
    pass.context = &model;
    pass.compute = &model_compute;
    pass.apply = &model_apply;
    pass.chunk = 4;
    pass.minimum = 8;
    return pass;
}
void fill(Model& model, std::size_t count) {
    model.input.resize(count);
    for (std::size_t i = 0; i < count; ++i) model.input[i] = i * 7919 + 3;
}
bool applied_in_order(const Model& model) {
    if (model.applied.size() != model.input.size() || model.applied_elsewhere) return false;
    for (std::size_t i = 0; i < model.applied.size(); ++i)
        if (model.applied[i].first != i) return false;
    return true;
}

// A lean model (OffloadItems::apply_anywhere): apply writes only its index's slot. Each compute reads the result it was
// handed (it must be zero), writes the value, and dirties the spare word, so a scratch reused without zeroing shows.
struct LeanModel {
    std::vector<std::uint64_t> input, slots;
    std::vector<unsigned char> zero_seen;       // per index: the handed result was all zero
    std::atomic<std::uint64_t> computes{0}, applies{0}, applied_off_caller{0};
    std::thread::id caller = std::this_thread::get_id();
    bool throws = false;                        // item 11 throws
    bool slow_worker = false;                   // the first item a worker takes sleeps 20 ms
    std::atomic<bool> slept{false};
};
struct LeanResult { std::uint64_t value, spare; };
void lean_compute(void* context, std::size_t index, void* result) {
    auto& model = *static_cast<LeanModel*>(context);
    model.computes.fetch_add(1);
    LeanResult handed;
    std::memcpy(&handed, result, sizeof handed);
    model.zero_seen[index] = handed.value == 0 && handed.spare == 0;
    if (model.throws && index == 11) throw std::runtime_error("item 11");
    spin_microseconds(10);
    bool expected = false;
    if (model.slow_worker && std::this_thread::get_id() != model.caller && model.slept.compare_exchange_strong(expected, true))
        Sleep(20);
    const LeanResult out{mix(model.input[index]), 1};
    std::memcpy(result, &out, sizeof out);
}
void lean_apply(void* context, std::size_t index, const void* result) {
    auto& model = *static_cast<LeanModel*>(context);
    LeanResult in;
    std::memcpy(&in, result, sizeof in);
    model.slots[index] = in.value;
    model.applies.fetch_add(1);
    if (std::this_thread::get_id() != model.caller) model.applied_off_caller.fetch_add(1);
}
void lean_fill(LeanModel& model, std::size_t count) {
    model.input.resize(count);
    model.slots.assign(count, 0);
    model.zero_seen.assign(count, 0);
    for (std::size_t i = 0; i < count; ++i) model.input[i] = i * 104729 + 11;
}
smt::OffloadItems lean_items(LeanModel& model, bool anywhere) {
    smt::OffloadItems pass;
    pass.count = model.input.size();
    pass.result_size = sizeof(LeanResult);
    pass.context = &model;
    pass.compute = &lean_compute;
    pass.apply = &lean_apply;
    pass.chunk = 2;
    pass.minimum = 8;
    pass.apply_anywhere = anywhere;
    return pass;
}
bool lean_values(const LeanModel& model) {
    for (std::size_t i = 0; i < model.input.size(); ++i)
        if (model.slots[i] != mix(model.input[i]) || !model.zero_seen[i]) return false;
    return model.applies.load() == model.input.size();
}

smt::OffloadSite items_site{"test_items"};
smt::OffloadSite task_site{"test_task"};
smt::OffloadSite other_site{"test_other"};

// A model task: sums a snapshot, or watches live memory twice with a pause between.
struct TaskModel {
    std::vector<std::uint64_t> snapshot;
    std::atomic<std::uint64_t> runs{0};
    std::atomic<std::uint64_t> counter{0};
    bool unrepeatable = false;
    HANDLE hold = nullptr;                      // when set, the first run waits for it
    HANDLE started = nullptr;                   // when set, the first run signals it
    const volatile unsigned char* live = nullptr;
    std::atomic<int> first_seen{-1}, second_seen{-1};
    std::thread::id ran_on;
};
void task_run(void* context, void* result) {
    auto& model = *static_cast<TaskModel*>(context);
    const std::uint64_t run = model.runs.fetch_add(1);
    if (run == 0) model.ran_on = std::this_thread::get_id();
    std::uint64_t value = 0;
    for (const std::uint64_t x : model.snapshot) value += mix(x);
    if (model.unrepeatable) value = model.counter.fetch_add(1);
    if (model.live && run == 0) {
        model.first_seen.store(model.live[0]);
        if (model.started) SetEvent(model.started);
        Sleep(60);
        model.second_seen.store(model.live[0]);
    } else if (run == 0 && model.started) {
        SetEvent(model.started);
    }
    if (run == 0 && model.hold) WaitForSingleObject(model.hold, INFINITE);
    std::memcpy(result, &value, sizeof value);
}
smt::OffloadWork work_of(TaskModel& model, std::uint64_t& result) {
    smt::OffloadWork work;
    work.context = &model;
    work.task = &task_run;
    work.result = &result;
    work.result_size = sizeof result;
    return work;
}
}

int main() {
    smt::set_offload_log(&keep_line);

    // The machine: lanes are what is left beside the main thread and the engine's workers.
    check(smt::offload_lane_count(8, 3) == 4, "8 threads, 3 engine workers: 4 lanes");
    check(smt::offload_lane_count(4, 3) == 0, "4 threads, 3 engine workers: no lane");
    check(smt::offload_lane_count(2, 1) == 0, "2 threads: no lane");
    check(smt::offload_lane_count(1, 0) == 0, "1 thread: no lane");
    check(smt::offload_lane_count(64, 3) == 8, "lanes are capped");

    // Without the single-player guard nothing is offloaded.
    {
        Model model; fill(model, 256);
        items_site.reset_for_tests(unchecked);
        check(!smt::offload_items(items_site, items_of(model)), "no pass without the single-player guard");
        check(model.computes.load() == 0 && model.applied.empty(), "a refused pass does nothing");
        std::uint64_t result = 0; TaskModel task;
        check(!smt::offload_start(task_site, work_of(task, result)).valid(), "no task without the single-player guard");
    }
    smt::allow_offload_without_guard_for_tests(true);
    check(smt::start_offload(1) == 1, "one background lane");

    // Shape 1, unchecked: each item computed once, applied in index order on the caller, values those of a serial run.
    {
        Model model; fill(model, 1000);
        items_site.reset_for_tests(unchecked);
        check(smt::offload_items(items_site, items_of(model)), "an unchecked pass runs");
        check(model.computes.load() == 1000, "each item is computed exactly once");
        check(applied_in_order(model), "results are applied in index order on the calling thread");
        for (std::size_t i = 0; i < 1000; ++i) check(model.applied[i].second == mix(model.input[i]), "applied values equal the serial values");
        const smt::OffloadTotals totals = items_site.totals();
        check(totals.offloaded == 1 && totals.items == 1000 && totals.checked == 0, "the pass is counted");
        // Too few items: handed back.
        Model small; fill(small, 4);
        check(!smt::offload_items(items_site, items_of(small)) && small.applied.empty(), "a pass below the minimum is refused");
        check(items_site.totals().refused == 1, "the refusal is counted");
    }

    // Shape 1, checked: computed both ways, compared, the site stays active.
    {
        Model model; fill(model, 500);
        items_site.reset_for_tests(first_checked);
        check(smt::offload_items(items_site, items_of(model)), "a checked pass runs");
        check(model.computes.load() == 1000, "a checked pass computes every item both ways");
        check(applied_in_order(model) && items_site.state() == smt::OffloadState::active, "equal results keep the site active");
        check(items_site.totals().checked == 1 && items_site.totals().mismatches == 0, "the check is counted");
        check(smt::offload_items(items_site, items_of(model)) && model.computes.load() == 1500, "the next pass is not checked");
    }

    // The lean passes. Off: a site that allows the workers to apply is still applied on the calling thread.
    {
        check(!smt::offload_lean(), "the lean passes start off");
        LeanModel model; lean_fill(model, 400);
        items_site.reset_for_tests(unchecked);
        check(smt::offload_items(items_site, lean_items(model, true)) && lean_values(model), "a pass with the lean passes off");
        check(model.applied_off_caller.load() == 0, "off, every item is applied on the calling thread");
        check(smt::offload_lean_totals().passes == 0 && smt::offload_lean_totals().joins == 0, "off, nothing is lean");
    }
    smt::set_offload_lean(true);
    // On, unchecked: the workers compute and apply each item once, each into a result zeroed for it alone.
    {
        LeanModel model; lean_fill(model, 400);
        items_site.reset_for_tests(unchecked);
        const smt::OffloadLeanTotals before = smt::offload_lean_totals();
        check(smt::offload_items(items_site, lean_items(model, true)), "a lean pass runs");
        check(model.computes.load() == 400 && lean_values(model), "each item is computed and applied once, with the serial values");
        check(model.applied_off_caller.load() > 0, "the workers apply items");
        const smt::OffloadLeanTotals after = smt::offload_lean_totals();
        check(after.passes == before.passes + 1 && after.items == before.items + 400 && after.joins > before.joins,
              "the lean pass and its join are counted");
        check(items_site.totals().offloaded == 1 && items_site.totals().items == 400, "the site counts the pass");
    }
    // On, checked: both ways, compared, applied in index order on the calling thread, as without the lean passes.
    {
        LeanModel model; lean_fill(model, 400);
        items_site.reset_for_tests(first_checked);
        const std::uint64_t lean_before = smt::offload_lean_totals().passes;
        check(smt::offload_items(items_site, lean_items(model, true)), "a checked pass with the lean passes on");
        check(model.computes.load() == 800 && model.applies.load() == 400 && model.applied_off_caller.load() == 0,
              "a checked pass computes both ways and applies on the calling thread");
        check(items_site.state() == smt::OffloadState::active && items_site.totals().checked == 1, "the check passes");
        check(smt::offload_lean_totals().passes == lean_before, "a checked pass is not a lean one");
        for (std::size_t i = 0; i < 400; ++i) check(model.slots[i] == mix(model.input[i]), "checked values");
    }
    // On, a site that does not allow it: applied in index order on the calling thread.
    {
        Model model; fill(model, 1000);
        items_site.reset_for_tests(unchecked);
        const std::uint64_t lean_before = smt::offload_lean_totals().passes;
        check(smt::offload_items(items_site, items_of(model)) && applied_in_order(model), "a site without apply_anywhere");
        check(smt::offload_lean_totals().passes == lean_before, "a site without apply_anywhere is not applied on the workers");
    }
    // On, a slow last worker: the join spins, then sleeps, and returns only once every item is applied.
    {
        LeanModel model; lean_fill(model, 400);
        model.slow_worker = true;
        items_site.reset_for_tests(unchecked);
        const std::uint64_t slept_before = smt::offload_lean_totals().joins_slept;
        check(smt::offload_items(items_site, lean_items(model, true)), "a pass with a slow worker");
        check(model.slept.load() && lean_values(model), "every item is applied before the pass returns");
        check(smt::offload_lean_totals().joins_slept > slept_before, "the join slept for the slow worker");
    }
    // On, a throwing compute: the pass is handed back and the site fails; the site reads none of what was applied.
    {
        LeanModel model; lean_fill(model, 400);
        model.throws = true;
        items_site.reset_for_tests(unchecked);
        check(!smt::offload_items(items_site, lean_items(model, true)), "a throwing lean pass is handed back");
        check(items_site.state() == smt::OffloadState::failed && items_site.reason() == smt::OffloadReason::error,
              "a throwing lean pass fails the site");
    }
    smt::set_offload_lean(false);

    // The check: a compute that is not repeatable fails the site; the serial run's results are the ones applied.
    {
        Model model; fill(model, 300);
        model.fault = Model::Fault::unrepeatable;
        items_site.reset_for_tests(first_checked);
        lines.clear();
        check(smt::offload_items(items_site, items_of(model)), "the failing pass still completes");
        check(items_site.state() == smt::OffloadState::failed && items_site.reason() == smt::OffloadReason::mismatch,
              "a differing result fails the site");
        check(applied_in_order(model), "the failing pass applies every item in order");
        for (std::size_t i = 0; i < 300; ++i) check(model.applied[i].second == 300 + i, "the serial run's results are applied");
        check(logged("offload test_items: failed") && logged("differed"), "the failure is logged with the site's name");
        Model next; fill(next, 300);
        check(!smt::offload_items(items_site, items_of(next)) && next.computes.load() == 0, "a failed site refuses every later pass");
    }

    // The guard: a worker that writes a declared range fails the site; a write beside it on the page does not.
    {
        auto* shared = static_cast<unsigned char*>(VirtualAlloc(nullptr, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        check(shared != nullptr, "shared pages");
        const smt::OffloadGuardRange range{shared, shared + 64};
        Model model; fill(model, 200);
        model.shared = shared;
        model.fault = Model::Fault::write_neighbour;
        items_site.reset_for_tests(first_checked);
        smt::OffloadItems pass = items_of(model);
        pass.guard = &range; pass.guard_count = 1;
        check(smt::offload_items(items_site, pass), "a pass with a neighbour write runs");
        check(items_site.state() == smt::OffloadState::active && items_site.totals().neighbour_writes >= 1 &&
              items_site.totals().guard_hits == 0, "a write beside the range is counted and does not fail the site");
        check(shared[2000] == 1, "the neighbour write landed");

        Model writer; fill(writer, 200);
        writer.shared = shared;
        writer.fault = Model::Fault::write_declared;
        items_site.reset_for_tests(first_checked);
        pass = items_of(writer);
        pass.guard = &range; pass.guard_count = 1;
        check(smt::offload_items(items_site, pass), "the guarded pass completes");
        check(items_site.state() == smt::OffloadState::failed && items_site.reason() == smt::OffloadReason::guard_worker_write &&
              items_site.totals().guard_hits >= 1, "a worker's write to a declared range fails the site");
        check(shared[0] == 1, "the write itself went through");
        DWORD old = 0;
        MEMORY_BASIC_INFORMATION info{};
        VirtualQuery(shared, &info, sizeof info);
        check(info.Protect == PAGE_READWRITE, "the fence is down after the pass");
        (void)old;

        // An unchecked pass raises no fence: the guard is the checking mode's.
        items_site.reset_for_tests(unchecked);
        Model quiet; fill(quiet, 200);
        quiet.shared = shared; quiet.fault = Model::Fault::write_declared;
        pass = items_of(quiet);
        pass.guard = &range; pass.guard_count = 1;
        check(smt::offload_items(items_site, pass) && items_site.state() == smt::OffloadState::active &&
              items_site.totals().guard_hits == 0, "an unchecked pass is not fenced");
        VirtualFree(shared, 0, MEM_RELEASE);
    }

    // A compute that throws: nothing is applied, the site fails, the caller runs the serial path.
    {
        Model model; fill(model, 100);
        model.fault = Model::Fault::throws;
        items_site.reset_for_tests(unchecked);
        check(!smt::offload_items(items_site, items_of(model)), "a throwing pass is handed back");
        check(model.applied.empty() && items_site.state() == smt::OffloadState::failed &&
              items_site.reason() == smt::OffloadReason::error, "nothing is applied and the site fails");
    }

    // Stepping aside: checked passes that are slower offloaded than serial end the offload; a site that does not judge
    // its gain stays.
    {
        Model model; fill(model, 64);
        model.fault = Model::Fault::slow_off_caller;
        items_site.reset_for_tests({64, 0, true});
        lines.clear();
        for (int pass = 0; pass < 8; ++pass) {
            model.applied.clear();
            check(smt::offload_items(items_site, items_of(model)), "a slow pass still completes");
        }
        check(items_site.state() == smt::OffloadState::stepped_aside && items_site.reason() == smt::OffloadReason::no_gain,
              "an offload slower than the serial run steps aside");
        check(logged("stepped aside"), "stepping aside is logged");
        items_site.reset_for_tests({64, 0, false});
        for (int pass = 0; pass < 9; ++pass) {
            model.applied.clear();
            check(smt::offload_items(items_site, items_of(model)), "the unjudged pass completes");
        }
        check(items_site.state() == smt::OffloadState::active, "a site that does not judge its gain stays active");
    }

    // Shape 2: a task on the lane; the join returns its result; a second task of the site is refused while one flies.
    {
        TaskModel model;
        for (std::uint64_t i = 0; i < 100; ++i) model.snapshot.push_back(i);
        std::uint64_t expected = 0;
        for (const std::uint64_t x : model.snapshot) expected += mix(x);
        model.started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        model.hold = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        task_site.reset_for_tests(unchecked);
        std::uint64_t result = 0, second_result = 0;
        const smt::OffloadTicket ticket = smt::offload_start(task_site, work_of(model, result));
        check(ticket.valid(), "the task starts");
        check(WaitForSingleObject(model.started, 5000) == WAIT_OBJECT_0, "the lane runs the task beside the caller");
        check(model.ran_on != std::this_thread::get_id(), "the task runs on another thread");
        check(!smt::offload_start(task_site, work_of(model, second_result)).valid(), "one task per site at a time");

        // The only lane is busy: another site's task runs at its join, on the joining thread.
        TaskModel inline_model;
        inline_model.snapshot = {1, 2, 3};
        other_site.reset_for_tests(unchecked);
        std::uint64_t inline_result = 0;
        const smt::OffloadTicket inline_ticket = smt::offload_start(other_site, work_of(inline_model, inline_result));
        check(inline_ticket.valid() && smt::offload_join(other_site, inline_ticket), "a task no lane took runs at its join");
        check(inline_model.ran_on == std::this_thread::get_id() && inline_result == mix(1) + mix(2) + mix(3),
              "the joining thread ran it and has its result");

        SetEvent(model.hold);
        check(smt::offload_join(task_site, ticket) && result == expected, "the join returns the lane's result");
        check(model.runs.load() == 1, "an unchecked task runs once");
        check(!smt::offload_join(task_site, ticket), "a ticket joins once");
        check(!smt::offload_join(task_site, {}), "an invalid ticket joins nothing");
        CloseHandle(model.started); CloseHandle(model.hold);
    }

    // Shape 2, checked: run again at the join and compared; an unrepeatable task fails the site and the join returns
    // the second run's result.
    {
        TaskModel model;
        model.snapshot = {5, 6, 7};
        task_site.reset_for_tests(first_checked);
        std::uint64_t result = 0;
        smt::OffloadTicket ticket = smt::offload_start(task_site, work_of(model, result));
        check(smt::offload_join(task_site, ticket) && model.runs.load() == 2 && result == mix(5) + mix(6) + mix(7),
              "a checked task runs both ways");
        check(task_site.state() == smt::OffloadState::active && task_site.totals().checked == 1, "equal results keep the site");

        TaskModel wrong;
        wrong.unrepeatable = true;
        task_site.reset_for_tests(first_checked);
        ticket = smt::offload_start(task_site, work_of(wrong, result));
        check(smt::offload_join(task_site, ticket) && result == 1, "the join returns the second run's result");
        check(task_site.state() == smt::OffloadState::failed && task_site.reason() == smt::OffloadReason::mismatch,
              "a differing task result fails the site");
        check(!smt::offload_start(task_site, work_of(wrong, result)).valid(), "a failed site starts no task");
    }

    // Shape 3: the task reads live memory beside the caller. A write to it from the caller trips the guard, waits for
    // the task to end (the task never sees it), then lands; the site fails.
    {
        auto* live = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        check(live != nullptr, "live page");
        live[0] = 7;
        const smt::OffloadGuardRange range{live, live + 16};
        TaskModel model;
        model.live = live;
        model.started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        task_site.reset_for_tests(first_checked);
        std::uint64_t result = 0;
        smt::OffloadWork work = work_of(model, result);
        work.guard = &range; work.guard_count = 1;
        const smt::OffloadTicket ticket = smt::offload_start(task_site, work);
        check(ticket.valid(), "the overlap task starts");
        check(WaitForSingleObject(model.started, 5000) == WAIT_OBJECT_0, "the overlap task is running");
        live[0] = 99;                           // the caller breaks the read-only stretch
        check(model.second_seen.load() == 7, "the write waited until the task had ended");
        check(smt::offload_join(task_site, ticket), "the barrier returns");
        check(model.first_seen.load() == 7 && model.second_seen.load() == 7, "the task never saw the write");
        check(live[0] == 99, "the write landed");
        check(task_site.state() == smt::OffloadState::failed && task_site.reason() == smt::OffloadReason::guard_outside_write &&
              task_site.totals().guard_hits == 1, "a write into the task's read set fails the site");
        MEMORY_BASIC_INFORMATION info{};
        VirtualQuery(live, &info, sizeof info);
        check(info.Protect == PAGE_READWRITE, "the fence is down after the barrier");
        CloseHandle(model.started);
        VirtualFree(live, 0, MEM_RELEASE);
    }

    // The report: one line per site that ran, with its state.
    lines.clear();
    smt::offload_report(30);
    check(logged("offload test_task: failed") && logged("offload test_items: active") && logged("ms a day over the last 30 days"),
          "the report names each site, its state and its time per day");
    const auto items_per_day = [] {
        for (const std::string& line : lines) {
            const std::size_t at = line.find("offload test_items:") == std::string::npos ? std::string::npos : line.find("main thread ");
            if (at != std::string::npos) return std::atof(line.c_str() + at + 12);
        }
        return -1.0;
    };
    check(items_per_day() > 0.0, "the first report holds the time of the passes that ran");
    // No pass ran since: the second report's time per day is zero, not the total since start-up over again.
    lines.clear();
    smt::offload_report(30);
    check(items_per_day() == 0.0, "a report covers the passes since the report before it");
    lines.clear();
    items_site.note("a line of the site's own");
    check(logged("offload test_items: a line of the site's own"), "a site writes its own line under its name");

    std::puts("offload framework tests passed");
    return 0;
}
