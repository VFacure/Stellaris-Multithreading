#include "income_target_rounds.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <climits>
#include <cstring>

extern "C" {
void* smt_income_original_scaling=nullptr;
// The return address of the loop's call; written once by configure_income_target_rounds, before the hook is enabled.
std::uintptr_t smt_income_return_site=0;
int smt_income_round(void* total, void* target, int round, std::uintptr_t frame) {
    return smt::income_target_round(total,target,round,frame);
}
}

// On entry rbx, r12 and r13 still hold the caller's values (callee-saved, untouched by MinHook's jump). For a call
// from the loop: save the argument registers, ask smt_income_round with (rbx, r12, r13d, the caller's rsp), put the
// answer in r13d and continue into the engine's routine, which saves r13 and restores it to the new count on return.
// Every other caller goes straight on. rsp is 8 mod 16 at entry; four pushes and 0x28 align it for the call.
extern "C" __attribute__((naked)) void smt_income_scaling_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "mov rax, qword ptr [rsp]\n"
        "cmp rax, qword ptr [rip + smt_income_return_site]\n"
        "jne 1f\n"
        "push rcx\n"
        "push rdx\n"
        "push r8\n"
        "push r9\n"
        "sub rsp, 0x28\n"
        "mov rcx, rbx\n"
        "mov rdx, r12\n"
        "mov r8d, r13d\n"
        "lea r9, [rsp + 0x50]\n"   // 0x28 + four pushes + the return address: the caller's rsp
        "call smt_income_round\n"
        "mov r13d, eax\n"
        "add rsp, 0x28\n"
        "pop r9\n"
        "pop r8\n"
        "pop rdx\n"
        "pop rcx\n"
        "1:\n"
        "jmp qword ptr [rip + smt_income_original_scaling]\n"
        ".att_syntax prefix\n");
}

namespace smt {
namespace {
constexpr int max_resources=256;
constexpr int max_depth=16;
// One CalculateIncomeTarget loop in progress on this thread. The routine recurses into subplans, whose loops nest.
struct Loop { std::uintptr_t frame; int count; std::int64_t t0[max_resources]; };
thread_local Loop loops[max_depth];
thread_local int depth=0;
std::atomic<std::uint64_t> shortened{0},skipped{0};

// A resource table as the loop reads it: the table holds a pointer to {int64 data*, ..., int count at +0xc}.
std::int64_t* table_data(void* table, int& count) noexcept {
    auto* inner=*static_cast<unsigned char**>(table);
    std::memcpy(&count,inner+0xc,sizeof(count));
    std::int64_t* data;
    std::memcpy(&data,inner,sizeof(data));
    return data;
}
bool fits(__int128 value) noexcept { return value>=INT64_MIN && value<=INT64_MAX; }
}

std::int64_t income_target_count(const std::int64_t* t0, const std::int64_t* r, const std::int64_t* target, int n,
                                 std::int64_t done) noexcept {
    if(n<=0 || done<0 || done>=INT32_MAX) return -1;
    // The loop leaves at count c when, for some resource, total > target with target >= 0, or total > 0 with
    // target < 0: total > max(target, 0).
    __int128 best=-1;
    for(int i=0;i<n;++i) {
        const __int128 now=__int128(t0[i])+__int128(r[i])*done;
        if(!fits(now)) return -1;
        const __int128 threshold=target[i]<0?0:target[i];
        if(now>threshold) return -1;  // the loop would have left already
        if(r[i]<=0) continue;         // never starts to pass
        const __int128 c=(threshold-t0[i])/r[i]+1;  // the first count past the threshold
        if(best<0 || c<best) best=c;
    }
    if(best<0 || best<=done || best>INT32_MAX) return -1;
    for(int i=0;i<n;++i) if(!fits(__int128(t0[i])+__int128(r[i])*best)) return -1;
    return static_cast<std::int64_t>(best);
}

namespace {
// The activity summary (feature_activity.hpp): loops shortened and rounds not run, and the loops that ran on (no
// closed form, or the next round is the last). Slots 0 and 1 are read from the counts below.
void read_income_activity(std::uint64_t (&t)[activity_slots]) noexcept;
ActivityCounter income_activity{"income_target_rounds", income_target_rounds,
                                {{activity_work, "loops shortened"},
                                 {activity_work, "rounds counted, not run"},
                                 {activity_declined, "loops run on"}},
                                &read_income_activity};
}

int income_target_round(void* total_table, void* target_table, int round, std::uintptr_t frame) noexcept {
    // Records of deeper frames belong to calls that returned; a record of this frame at round 0 is a new loop there.
    while(depth>0 && (loops[depth-1].frame<frame || (round==0 && loops[depth-1].frame==frame))) --depth;
    int n=0,targets=0;
    std::int64_t* total=table_data(total_table,n);
    const std::int64_t* target=table_data(target_table,targets);
    if(round==0) {
        if(depth==max_depth || n!=targets || n<=0 || n>max_resources) return round;
        Loop& loop=loops[depth++];
        loop.frame=frame;
        loop.count=n;
        std::memcpy(loop.t0,total,sizeof(std::int64_t)*n);
        return round;
    }
    if(round!=1 || depth==0 || loops[depth-1].frame!=frame) return round;
    const Loop& loop=loops[--depth];
    if(loop.count!=n || n!=targets) return round;
    std::int64_t r[max_resources];
    for(int i=0;i<n;++i) {
        const __int128 added=__int128(total[i])-loop.t0[i];
        if(!fits(added)) return round;
        r[i]=static_cast<std::int64_t>(added);
    }
    const std::int64_t k=income_target_count(loop.t0,r,target,n,round);
    if(k<0 || k==round+1) {
        income_activity.add(2);
        return round;
    }
    // Every value is computed before the table changes (income_target_count proved they fit).
    for(int i=0;i<n;++i) total[i]=loop.t0[i]+r[i]*(k-1);
    shortened.fetch_add(1,std::memory_order_relaxed);
    skipped.fetch_add(static_cast<std::uint64_t>(k-1-round),std::memory_order_relaxed);
    return static_cast<int>(k-1);
}

bool income_target_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& layout=build.income_target_rounds;
    if(!layout.calculate.size || !layout.scaling.size) return false;
    if(!expected_code(base+layout.calculate.rva,layout.calculate.size,layout.calculate.sha256) ||
       !expected_code(base+layout.scaling.rva,layout.scaling.size,layout.scaling.sha256)) return false;
    // The return site follows a direct call to CalcScalingSubplans inside CalculateIncomeTarget (whose bytes matched).
    const auto site=layout.return_site;
    if(site<layout.calculate.rva+5 || site>layout.calculate.rva+layout.calculate.size || base[site-5]!=0xe8) return false;
    std::int32_t displacement;
    std::memcpy(&displacement,base+site-4,sizeof(displacement));
    return site+static_cast<std::intptr_t>(displacement)==layout.scaling.rva;
}

void configure_income_target_rounds(unsigned char* base, const IncomeTargetLayout& layout) noexcept {
    smt_income_return_site=reinterpret_cast<std::uintptr_t>(base+layout.return_site);
}

std::uint64_t income_target_loops_shortened() noexcept { return shortened.load(std::memory_order_relaxed); }
std::uint64_t income_target_rounds_skipped() noexcept { return skipped.load(std::memory_order_relaxed); }
}

namespace smt {
namespace {
void read_income_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[0] = income_target_loops_shortened();
    t[1] = income_target_rounds_skipped();
}
}
}
