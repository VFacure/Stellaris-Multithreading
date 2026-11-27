#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_safety_net.hpp"
#include "parallel_pool.hpp"
#include <algorithm>
#include <cstring>
#include <atomic>
#include <exception>
#include <mutex>
#include <new>
#include <vector>

// The resume point of a run. RtlCaptureContext returns a second time when an abandoned run is resumed there, so the
// compiler must treat it like setjmp.
extern "C" __attribute__((returns_twice)) void smt_capture_resume_point(PCONTEXT context) __asm__("RtlCaptureContext");

namespace smt {
namespace {
constexpr std::uintptr_t page_size=0x1000;
constexpr std::size_t maximum_ranges=8192;   // fence ranges of one pass: countries and globals
constexpr std::size_t maximum_spans=4096;    // runs of fenced pages
constexpr std::size_t step_pages=4;          // pages one instruction can touch
constexpr DWORD trap_flag=0x100;
constexpr unsigned maximum_hold_attempts=100000;   // tries to catch one thread outside the system's code

std::uintptr_t page_floor(std::uintptr_t address) noexcept { return address&~(page_size-1); }
std::uintptr_t page_ceil(std::uintptr_t address) noexcept { return (address+page_size-1)&~(page_size-1); }

struct Span { std::uintptr_t begin,end; DWORD original; };

// One country's run. Lives in pages of its own (Arena), so nothing the net writes for a run is ever on a fenced page.
struct alignas(16) Run {
    CONTEXT resume;                      // where an abandoned run resumes: inside run_fenced, its frame intact
    volatile LONG aborted=0;             // the handler abandoned it
    volatile LONG discarded=0;           // its results must not be kept (aborted or tainted)
    std::size_t index=0;
    RandomStream stream;
    std::vector<DeferredRecord> calls;
};

struct Arena {
    Run* runs=nullptr; std::size_t capacity=0;
    bool reserve(std::size_t count) noexcept {
        if(count<=capacity) return true;
        if(runs) VirtualFree(runs,0,MEM_RELEASE);
        runs=static_cast<Run*>(VirtualAlloc(nullptr,count*sizeof(Run),MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
        capacity=runs?count:0;
        return runs!=nullptr;
    }
};

// The thread's open single step: the pages it was let through, and the instruction that tripped.
constexpr std::size_t maximum_runners=64;  // threads inside a run at one moment: the pool's workers and the caller
struct Step {
    std::uintptr_t pages[step_pages]{}; std::size_t count=0; std::uintptr_t code=0; std::uint64_t generation=0;
    HANDLE paused[maximum_runners]{}; std::size_t paused_count=0;   // the other runners, held for the one instruction
};
// A thread inside a run, with a handle that can suspend it.
struct Runner { DWORD id=0; HANDLE handle=nullptr; };

// Written once by configure_safety_net, then only read.
std::uintptr_t code_begin=0, code_end=0;
std::uintptr_t system_begin=0, system_end=0;   // ntdll
DWORD wait_ms=100;
HANDLE lifted=nullptr;                     // manual reset: signalled while no fence is up
std::atomic<bool> configured{false};

// Guarded by `state`: the fence, its pages, and the counts.
// A plain spinlock, not an SRW lock: a thread is only ever its owner after its own successful exchange, so a thread that
// a step suspended while it waited here can never be holding it (an SRW lock may hand ownership to a waiter).
std::atomic<bool> state{false};
bool fence_up=false, fence_broken=false, step_neighbours=false;
std::uint64_t generation=0;
FenceRange ranges[maximum_ranges];
std::size_t range_count=0;
Span spans[maximum_spans];
std::size_t span_count=0;
// The fence just taken down: a thread that faulted just before it came down finds its page here and retries.
Span previous_spans[maximum_spans];
std::size_t previous_count=0;
SafetyNetStats pass_counts{}, totals{};

// Under the lock: the threads inside a run, and whether one thread is stepping over an open page right now.
Runner runners[maximum_runners];
std::size_t runner_count=0;
bool stepping=false;

thread_local Run* active_run=nullptr;
thread_local Step step;
thread_local HANDLE own_handle=nullptr;     // this thread, opened once, outside any handler

std::mutex pass_mutex;                     // one pass at a time

struct Locked {
    Locked() noexcept {
        // No system call while waiting: a thread a step holds while it waits here is held in this DLL (open_step).
        while(state.exchange(true,std::memory_order_acquire)) YieldProcessor();
    }
    ~Locked() { state.store(false,std::memory_order_release); }
};

bool engine_code(std::uintptr_t address) noexcept { return address>=code_begin && address<code_end; }
bool system_code(std::uintptr_t address) noexcept { return address>=system_begin && address<system_end; }
const Span* span_of(const Span* list,std::size_t count,std::uintptr_t address) noexcept {
    for(std::size_t i=0;i<count;++i) if(address>=list[i].begin && address<list[i].end) return &list[i];
    return nullptr;
}
// Whose an address is, for the run `index`: no range holds it, every range that holds it is that run's own, or a range
// that holds it is another run's or everyone's.
enum class Holder { none, own, other };
Holder holder(std::uintptr_t address,std::size_t index) noexcept {
    // `ranges` is sorted by begin and the ranges may overlap: the ones that start at or before the address are checked.
    const FenceRange* after=std::upper_bound(ranges,ranges+range_count,address,
                                             [](std::uintptr_t value,const FenceRange& range) { return value<range.begin; });
    Holder found=Holder::none;
    for(const FenceRange* r=ranges;r<after;++r) {
        if(address>=r->end) continue;
        if(r->owner!=index || index==no_owner) return Holder::other;
        found=Holder::own;
    }
    return found;
}
bool writable(DWORD protection) noexcept {
    const DWORD kind=protection&0xff;
    return !(protection&PAGE_GUARD) && (kind==PAGE_READWRITE || kind==PAGE_WRITECOPY);
}
bool accessible_now(std::uintptr_t address,bool write) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if(!VirtualQuery(reinterpret_cast<const void*>(address),&info,sizeof(info)) || info.State!=MEM_COMMIT || (info.Protect&PAGE_GUARD))
        return false;
    const DWORD kind=info.Protect&0xff;
    if(write) return kind==PAGE_READWRITE || kind==PAGE_WRITECOPY || kind==PAGE_EXECUTE_READWRITE || kind==PAGE_EXECUTE_WRITECOPY;
    return kind!=PAGE_NOACCESS && kind!=0;
}

// Under the lock. Gives every fenced page its own protection back.
void lower_fence() noexcept {
    for(std::size_t i=0;i<span_count;++i) {
        DWORD old=0;
        if(!VirtualProtect(reinterpret_cast<void*>(spans[i].begin),spans[i].end-spans[i].begin,spans[i].original,&old))
            ++pass_counts.protect_failures;
    }
    std::copy(spans,spans+span_count,previous_spans);
    previous_count=span_count;
    span_count=0;
    fence_up=false;
    ++generation;
    SetEvent(lifted);
}
// Under the lock. A page that cannot be protected again ends the fence for the rest of the pass: every run is
// discarded, and the threads carry on unfenced.
void break_fence() noexcept {
    fence_broken=true;
    lower_fence();
}

// Under the lock. Read-only for the committed, writable part of [begin, end), one call per region of equal protection.
bool protect(std::uintptr_t begin,std::uintptr_t end) noexcept {
    while(begin<end) {
        MEMORY_BASIC_INFORMATION info{};
        if(!VirtualQuery(reinterpret_cast<const void*>(begin),&info,sizeof(info))) return false;
        const std::uintptr_t region_end=reinterpret_cast<std::uintptr_t>(info.BaseAddress)+info.RegionSize;
        const std::uintptr_t part_end=std::min(end,region_end);
        if(info.State==MEM_COMMIT && writable(info.Protect)) {
            DWORD old=0;
            if(span_count==maximum_spans ||
               !VirtualProtect(reinterpret_cast<void*>(begin),part_end-begin,PAGE_READONLY,&old)) return false;
            spans[span_count++]={begin,part_end,info.Protect};
        }
        begin=part_end;
    }
    return true;
}
// Under the lock. False, with nothing left protected, when any fenced page cannot be protected.
bool raise_fence(const FenceRange* fence,std::size_t count) noexcept {
    if(count>maximum_ranges) return false;
    range_count=0;
    for(std::size_t i=0;i<count;++i) if(fence[i].begin<fence[i].end) ranges[range_count++]=fence[i];
    std::sort(ranges,ranges+range_count,[](const FenceRange& a,const FenceRange& b) { return a.begin<b.begin; });
    span_count=0;
    fence_broken=false;
    ResetEvent(lifted);
    fence_up=true;
    ++generation;
    std::uintptr_t run_begin=0,run_end=0;
    bool whole=true;
    for(std::size_t i=0;i<range_count && whole;++i) {
        const std::uintptr_t begin=page_floor(ranges[i].begin),end=page_ceil(ranges[i].end);
        if(run_begin!=run_end && begin<=run_end) { run_end=std::max(run_end,end); continue; }
        if(run_begin!=run_end) whole=protect(run_begin,run_end);
        run_begin=begin; run_end=end;
    }
    if(whole && run_begin!=run_end) whole=protect(run_begin,run_end);
    if(!whole) { ++pass_counts.protect_failures; lower_fence(); }
    return whole;
}

// Under the lock. Opens the faulting page for one instruction; the single-step trap protects it again.
bool open_step(const Span& span,std::uintptr_t address,std::uintptr_t code,CONTEXT* context) noexcept {
    const std::uintptr_t page=page_floor(address);
    if(step.count==step_pages) {
        ++pass_counts.protect_failures;
        break_fence();
        return false;
    }
    if(!step.count) {
        // Every other thread inside a run is held for the one instruction, before the page opens, so no run's write can
        // reach the open page unseen. A held thread must hold nothing this thread needs to finish the step: it is never
        // left suspended inside the system's own code (ntdll), where it may hold the vectored-handler list or the heap
        // that this thread's return from the exception passes through. Such a thread is let go and caught again; this
        // net's own lock is waited for without a system call, so a thread waiting for it is caught in this DLL.
        const DWORD self=GetCurrentThreadId();
        for(std::size_t i=0;i<runner_count;++i) {
            if(runners[i].id==self) continue;
            bool held=false;
            for(unsigned attempt=0;attempt<maximum_hold_attempts && !held;++attempt) {
                if(SuspendThread(runners[i].handle)==static_cast<DWORD>(-1)) break;
                CONTEXT where{};
                where.ContextFlags=CONTEXT_CONTROL;
                // GetThreadContext returns only once the suspension has really taken effect.
                if(GetThreadContext(runners[i].handle,&where) && !system_code(where.Rip)) { held=true; break; }
                ResumeThread(runners[i].handle);
                for(int pause=0;pause<64;++pause) YieldProcessor();
            }
            if(!held) {
                // A thread that cannot be held: the fence ends here, and every run of the pass is discarded.
                for(std::size_t k=0;k<step.paused_count;++k) ResumeThread(step.paused[k]);
                step.paused_count=0;
                ++pass_counts.protect_failures;
                break_fence();
                return false;
            }
            step.paused[step.paused_count++]=runners[i].handle;
        }
        stepping=true;
        step.generation=generation;
        step.code=code;
    }
    DWORD old=0;
    if(!VirtualProtect(reinterpret_cast<void*>(page),page_size,span.original,&old)) {
        ++pass_counts.protect_failures;
        if(!step.count) {
            for(std::size_t k=0;k<step.paused_count;++k) ResumeThread(step.paused[k]);
            step=Step{};
            stepping=false;
        }
        break_fence();
        return false;
    }
    step.pages[step.count++]=page;
    context->EFlags|=trap_flag;
    return true;
}
// Under the lock. The stepped instruction is done: its pages are protected again while their fence still stands.
void close_step() noexcept {
    for(std::size_t i=0;i<step.count;++i) {
        DWORD old=0;
        if(fence_up && step.generation==generation && span_of(spans,span_count,step.pages[i]) &&
           !VirtualProtect(reinterpret_cast<void*>(step.pages[i]),page_size,PAGE_READONLY,&old)) {
            ++pass_counts.protect_failures;
            break_fence();
        }
    }
    for(std::size_t i=0;i<step.paused_count;++i) ResumeThread(step.paused[i]);
    step=Step{};
    stepping=false;
}

// Enters this thread into the runners for the length of one run. A thread does not start a run while another one is
// stepping over an open page: it waits for the step to end.
struct Registered {
    Registered() noexcept {
        if(!own_handle) own_handle=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT,FALSE,GetCurrentThreadId());
        for(;;) {
            {
                Locked lock;
                if(!stepping) {
                    if(runner_count<maximum_runners && own_handle) runners[runner_count++]={GetCurrentThreadId(),own_handle};
                    else fence_broken_by_runner();
                    return;
                }
            }
            SwitchToThread();
        }
    }
    ~Registered() {
        Locked lock;
        const DWORD self=GetCurrentThreadId();
        for(std::size_t i=0;i<runner_count;++i) if(runners[i].id==self) { runners[i]=runners[--runner_count]; break; }
    }
    // Under the lock. A thread that cannot be held cannot run fenced: the fence ends for the rest of the pass.
    static void fence_broken_by_runner() noexcept { ++pass_counts.protect_failures; if(fence_up) break_fence(); }
};

// Resumes the thread at its run's start: the callee-saved registers, the stack and the instruction pointer of the
// capture, so run_fenced returns from it a second time and sees `aborted`.
void abandon(Run& run,CONTEXT* context) noexcept {
    run.aborted=1;
    run.discarded=1;
    active_run=nullptr;
    const CONTEXT& r=run.resume;
    context->Rip=r.Rip; context->Rsp=r.Rsp; context->Rbp=r.Rbp;
    context->Rbx=r.Rbx; context->Rsi=r.Rsi; context->Rdi=r.Rdi;
    context->R12=r.R12; context->R13=r.R13; context->R14=r.R14; context->R15=r.R15;
    context->Rax=0; context->Rcx=0; context->Rdx=0; context->R8=0; context->R9=0; context->R10=0; context->R11=0;
    context->Xmm6=r.Xmm6; context->Xmm7=r.Xmm7; context->Xmm8=r.Xmm8; context->Xmm9=r.Xmm9; context->Xmm10=r.Xmm10;
    context->Xmm11=r.Xmm11; context->Xmm12=r.Xmm12; context->Xmm13=r.Xmm13; context->Xmm14=r.Xmm14; context->Xmm15=r.Xmm15;
    context->MxCsr=r.MxCsr; context->FltSave.MxCsr=r.MxCsr; context->FltSave.ControlWord=r.FltSave.ControlWord;
    context->EFlags=r.EFlags&~trap_flag;
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) noexcept {
    const EXCEPTION_RECORD* record=info->ExceptionRecord;
    CONTEXT* context=info->ContextRecord;
    if(record->ExceptionCode==static_cast<DWORD>(EXCEPTION_SINGLE_STEP)) {
        if(!step.count) return EXCEPTION_CONTINUE_SEARCH;
        // Still on the instruction that tripped: a repeating string instruction between two elements.
        if(context->Rip==step.code) { context->EFlags|=trap_flag; return EXCEPTION_CONTINUE_EXECUTION; }
        Locked lock;
        close_step();
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if(record->ExceptionCode!=static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION) || record->NumberParameters<2 ||
       record->ExceptionInformation[0]>1) return EXCEPTION_CONTINUE_SEARCH;
    const bool write=record->ExceptionInformation[0]==1;
    const std::uintptr_t address=record->ExceptionInformation[1];
    const auto code=reinterpret_cast<std::uintptr_t>(record->ExceptionAddress);
    Run* run=active_run;
    std::uint64_t seen=0;
    {
        Locked lock;
        if(!fence_up) {
            // A page of the fence just taken down is open by now: the access is made again.
            const bool ours=span_of(previous_spans,previous_count,address)!=nullptr;
            return ours && accessible_now(address,write)?EXCEPTION_CONTINUE_EXECUTION:EXCEPTION_CONTINUE_SEARCH;
        }
        const Span* span=write?span_of(spans,span_count,address):nullptr;
        if(run) {
            const Holder held=span?holder(address,run->index):Holder::none;
            if(engine_code(code)) {
                // Engine code inside a run writing its own range, or (when the pass allows it) a byte no range holds on
                // a fenced page: let through for one instruction, with every other runner held.
                if(span && (held==Holder::own || (held==Holder::none && step_neighbours))) {
                    ++(held==Holder::own?pass_counts.own_steps:pass_counts.neighbour_steps);
                    open_step(*span,address,code,context);
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
                // Any other fault ends the run before the faulting access happens.
                ++(span?(held==Holder::other?pass_counts.violations:pass_counts.neighbour_writes):pass_counts.faults);
                abandon(*run,context);
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if(!span) return EXCEPTION_CONTINUE_SEARCH;
            // The C runtime, the system or this DLL: never abandoned; let through for one instruction.
            // Counted once per run: one copy can trip on several instructions.
            if(held==Holder::other && !run->discarded) { ++pass_counts.tainted; run->discarded=1; }
            ++pass_counts.foreign_steps;
            open_step(*span,address,code,context);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if(!span) return EXCEPTION_CONTINUE_SEARCH;
        // A thread beside the pass: it waits for the fence to come down.
        ++pass_counts.bystander_waits;
        seen=generation;
    }
    WaitForSingleObject(lifted,wait_ms);
    Locked lock;
    if(!fence_up || generation!=seen) return EXCEPTION_CONTINUE_EXECUTION;
    const Span* span=span_of(spans,span_count,address);
    if(!span) return accessible_now(address,write)?EXCEPTION_CONTINUE_EXECUTION:EXCEPTION_CONTINUE_SEARCH;
    ++pass_counts.bystander_steps;
    open_step(*span,address,code,context);
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct Pass { const SafetyNetPass* pass; Run* runs; };

struct ActiveRun {
    explicit ActiveRun(Run* run) noexcept { active_run=run; }
    ~ActiveRun() { active_run=nullptr; }
};

// The resume point is inside this frame, after the binding: an abandoned run returns from here through the binding's
// destructor, which puts the thread's recording and stream back.
__attribute__((noinline)) void run_fenced(Run* run,const SafetyNetPass* pass) {
    Registered registered;
    CountryBinding binding(run->calls,run->stream);
    smt_capture_resume_point(&run->resume);
    if(run->aborted) return;
    ActiveRun active(run);
    pass->work(pass->context,run->index);
}
void run_one(void* context,std::size_t index) {
    auto& pass=*static_cast<Pass*>(context);
    run_fenced(&pass.runs[index],pass.pass);
}

Arena arena;

void add(SafetyNetStats& to,const SafetyNetStats& from) noexcept {
    to.passes+=from.passes; to.countries+=from.countries; to.kept+=from.kept; to.fallbacks+=from.fallbacks;
    to.violations+=from.violations; to.neighbour_writes+=from.neighbour_writes; to.faults+=from.faults;
    to.tainted+=from.tainted; to.foreign_steps+=from.foreign_steps;
    to.own_steps+=from.own_steps; to.neighbour_steps+=from.neighbour_steps; to.bystander_waits+=from.bystander_waits;
    to.bystander_steps+=from.bystander_steps;
    to.unfenced_passes+=from.unfenced_passes; to.protect_failures+=from.protect_failures; to.deferred_calls+=from.deferred_calls;
}

// The ranges a run owns, as they were before the pass. A run's own writes land in place (they are stepped through), so a
// discarded run's are put back before its serial call, which would otherwise make them a second time.
struct OwnedSnapshot {
    std::vector<unsigned char> bytes;
    bool take(const SafetyNetPass& pass) {
        std::size_t total=0;
        for(std::size_t i=0;i<pass.fence_count;++i)
            if(pass.fence[i].owner<pass.count && pass.fence[i].begin<pass.fence[i].end) total+=pass.fence[i].end-pass.fence[i].begin;
        try { bytes.resize(total); } catch(...) { return false; }
        std::size_t at=0;
        for(std::size_t i=0;i<pass.fence_count;++i) {
            const FenceRange& r=pass.fence[i];
            if(r.owner>=pass.count || r.begin>=r.end) continue;
            std::memcpy(bytes.data()+at,reinterpret_cast<const void*>(r.begin),r.end-r.begin);
            at+=r.end-r.begin;
        }
        return true;
    }
    // Fence down: the ranges of every run `undo` says, from the snapshot.
    template<class Undo> void restore(const SafetyNetPass& pass,Undo undo) const {
        std::size_t at=0;
        for(std::size_t i=0;i<pass.fence_count;++i) {
            const FenceRange& r=pass.fence[i];
            if(r.owner>=pass.count || r.begin>=r.end) continue;
            if(undo(r.owner)) std::memcpy(reinterpret_cast<void*>(r.begin),bytes.data()+at,r.end-r.begin);
            at+=r.end-r.begin;
        }
    }
};

SafetyNetStats serial_pass(const SafetyNetPass& pass) {
    SafetyNetStats stats{};
    stats.passes=1; stats.countries=pass.count; stats.unfenced_passes=1; stats.fallbacks=pass.count;
    for(std::size_t i=0;i<pass.count;++i) pass.serial(pass.context,i);
    return stats;
}
}

bool configure_safety_net(const void* code,std::size_t size,std::uint32_t bystander_wait) noexcept {
    if(configured.load() || !code || !size) return false;
    lifted=CreateEventW(nullptr,TRUE,TRUE,nullptr);
    if(!lifted) return false;
    code_begin=reinterpret_cast<std::uintptr_t>(code);
    code_end=code_begin+size;
    if(const auto* ntdll=reinterpret_cast<const unsigned char*>(GetModuleHandleW(L"ntdll.dll"))) {
        const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(ntdll+reinterpret_cast<const IMAGE_DOS_HEADER*>(ntdll)->e_lfanew);
        system_begin=reinterpret_cast<std::uintptr_t>(ntdll);
        system_end=system_begin+nt->OptionalHeader.SizeOfImage;
    }
    if(!AddVectoredExceptionHandler(1,&on_exception)) { CloseHandle(lifted); lifted=nullptr; return false; }
    wait_ms=bystander_wait;
    configured.store(true);
    return true;
}

bool inside_guarded_run() noexcept { return active_run!=nullptr; }

SafetyNetStats safety_net_totals() noexcept {
    Locked lock;
    return totals;
}

SafetyNetStats run_guarded_country_split(const SafetyNetPass& pass) {
    if(!pass.serial || !pass.work) return {};
    if(!configured.load() || inside_guarded_run() || inside_country_split() || inside_parallel_for() || !pass.count) {
        const SafetyNetStats stats=serial_pass(pass);
        Locked lock;
        add(totals,stats);
        return stats;
    }
    std::unique_lock<std::mutex> one(pass_mutex);
    if(!arena.reserve(pass.count)) {
        one.unlock();
        const SafetyNetStats stats=serial_pass(pass);
        Locked lock;
        add(totals,stats);
        return stats;
    }
    Run* runs=arena.runs;
    for(std::size_t i=0;i<pass.count;++i) { new(&runs[i]) Run(); runs[i].index=i; }
    struct Destroy {
        Run* runs; std::size_t count;
        ~Destroy() { for(std::size_t i=0;i<count;++i) runs[i].~Run(); }
    } destroy{runs,pass.count};
    // Seeds first: the main generator's state words may be inside the fence.
    if(pass.seed) for(std::size_t i=0;i<pass.count;++i) runs[i].stream.seed=pass.seed(pass.seed_context);
    // Out of memory for the snapshot: no run is speculative.
    OwnedSnapshot owned;
    const bool snapshot=owned.take(pass);
    bool fenced=false;
    {
        Locked lock;
        pass_counts=SafetyNetStats{};
        step_neighbours=pass.step_neighbours;
        if(snapshot) fenced=raise_fence(pass.fence,pass.fence_count);
    }
    if(!fenced) {
        SafetyNetStats stats=serial_pass(pass);
        Locked lock;
        stats.protect_failures+=pass_counts.protect_failures;
        add(totals,stats);
        return stats;
    }
    Pass context{&pass,runs};
    std::exception_ptr failure;
    try { parallel_for(pass.count,run_one,&context); }
    catch(...) { failure=std::current_exception(); }
    bool broken;
    {
        Locked lock;
        broken=fence_broken;
        if(fence_up) lower_fence();
    }
    if(failure) {
        owned.restore(pass,[](std::size_t) { return true; });
        std::rethrow_exception(failure);
    }
    owned.restore(pass,[&](std::size_t owner) { return broken || runs[owner].discarded; });
    SafetyNetStats stats{};
    stats.passes=1; stats.countries=pass.count;
    for(std::size_t i=0;i<pass.count;++i) {
        if(broken || runs[i].discarded) continue;
        replay_deferred(runs[i].calls);
        stats.deferred_calls+=runs[i].calls.size();
        if(pass.commit) pass.commit(pass.context,i);
        ++stats.kept;
    }
    for(std::size_t i=0;i<pass.count;++i) {
        if(!broken && !runs[i].discarded) continue;
        pass.serial(pass.context,i);
        ++stats.fallbacks;
    }
    Locked lock;
    stats.violations=pass_counts.violations; stats.neighbour_writes=pass_counts.neighbour_writes; stats.faults=pass_counts.faults;
    stats.tainted=pass_counts.tainted; stats.foreign_steps=pass_counts.foreign_steps;
    stats.own_steps=pass_counts.own_steps; stats.neighbour_steps=pass_counts.neighbour_steps; stats.bystander_waits=pass_counts.bystander_waits;
    stats.bystander_steps=pass_counts.bystander_steps;
    stats.protect_failures=pass_counts.protect_failures;
    if(broken) ++stats.unfenced_passes;
    add(totals,stats);
    return stats;
}
}
