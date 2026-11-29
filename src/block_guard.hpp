#pragma once
#include <cstddef>
#include <cstdint>

// Feature2::freed_block_guard (Balthazar, B-38, B-39): a diagnostic for the modded load crash (research/B-38 Trigger Node
// Writer.md, research/B-39 Guard Blind Spot.md). With the 61-mod playset, something stores a 32-bit running count
// (about 0x1e8xx) into a live object: the low half of a node's children pointer, or of another object's vtable. Every
// field hit lies at an address that is 0x80 past a multiple of 0x200. mimalloc hands a freed block out again at once,
// so a store through a pointer the engine (or this DLL) kept after a free lands in whatever lives there next.
//
// With this bit on, every block that mimalloc_heap serves is watched after its free, in one of two ways:
//
// - Pages (1,793 to 2,048 bytes, and 3,585 bytes up to 1 GiB). The block gets pages of its own instead: it ends where its last page ends, and the
//   page after it is never committed. A freed block's pages are decommitted and their addresses are never handed out
//   again. So a read or write into a block after its free, or past its end, faults at the instruction that makes it.
//   The fault is logged (the instruction, the thread, the code addresses on its stack, where the block was allocated
//   and freed, the offset in the block and, for a write, the value written) and the access is let through, one
//   instruction, into a scratch page that is decommitted again after it: a stale write lands in no live block, and a
//   stale read sees zeros. Each distinct (instruction, kind) is logged once in full; repeats are counted.
// - Quarantine (every other mimalloc block, and one the pages decline). At its free the block is zeroed and
//   held back from mimalloc, first in first out, until the quarantine is full. Then the oldest block is read: a byte
//   that is no longer zero is a stale write, logged with the offset, the value there, the block's size, where it was
//   freed, its first word at the free (a vtable names its class) and how many frees later it was read. Only then does
//   mimalloc get the block back. A stale write while the block is held lands in no live block; a stale read sees zeros.
//   The instruction is not known here: the free site, the class and the offset are what name the writer.
//
// The game goes on either way, so one boot can log every stale writer it meets.
//
// Limits, by construction:
// - only blocks allocated after the guard started; older blocks are freed to the heap they came from;
// - past the page budget (live guarded pages) or the reserved region, a new block of those sizes is mimalloc's, and is
//   quarantined at its free instead; the first decline of each kind is logged;
// - a quarantined block is checked once, when it leaves: a stale write after that is not seen;
// - a stale write of zeros into a quarantined block is not seen;
// - while one thread steps over a faulting page, another thread's access to that page passes unseen;
// - a system call that writes a freed page-guarded block fails instead of faulting;
// - a wild write into a live block is not seen (the guard watches freed memory and block ends only).
//
// The log is JSON, one object per line, `stellaris_mt_guard.log` beside the DLL:
//   start        the mode, the page-guarded size ranges, the region, the budgets;
//   trip         the first time an (instruction, kind) is seen, `kind` one of after_free, overflow, wild;
//   stale_write  the first time a (free site, size, offset) is found written in quarantine;
//   count        how often a key was seen, at each power of two;
//   declined     the first time a page-guarded size goes back to mimalloc, with the reason;
//   double_free  a second free of a page-guarded block, logged and ignored;
//   totals       every 2^16 guarded events (page allocations and quarantined frees), and when flushed.
// Code addresses are "game+0x…" (the executable), "smt+0x…" (this DLL), or absolute.
//
// The shield (B-40, research/B-40 Stale Stamp.md): the same pages, for one size class, in production. With the
// 61-mod playset the engine keeps pointers to objects of mimalloc's 2,048-byte class (1,793 to 2,048 bytes asked for)
// after they are freed, and later stores a 32-bit value (about 0x1e8xx) at +0x280 of each of them. mimalloc gives an
// emptied 64 KiB page to another size class, so those stores land inside live objects of other classes (vtables,
// vector pointers, a trigger node's children list): the load crashes. So while mimalloc_heap is on, that class always
// gets pages of its own, with no quarantine and no other class paged: the stale store faults, is logged once per
// instruction as an after_free trip (which names the writer), and goes into a scratch page. The freed_block_guard bit
// turns the shield into the whole diagnostic above, with this class paged too.
namespace smt {
constexpr std::size_t shield_min_bytes=1793;      // mimalloc's 2 KiB class: 1,793 to 2,048 bytes asked for
constexpr std::size_t shield_max_bytes=2048;
constexpr std::size_t guard_page_min_bytes=3585;  // mimalloc's 4 KiB class starts here
constexpr std::size_t guard_page_max_bytes=std::size_t{1}<<30;
constexpr std::size_t guard_page_bytes=4096;
// Address space, each page used once. A block takes its pages plus one guard page.
constexpr std::size_t guard_reserve_bytes=std::size_t{1}<<40;
constexpr std::size_t guard_commit_budget=std::size_t{8}<<30;          // live guarded pages at most
// The quarantine: blocks held, and their bytes. A block larger than quarantine_block_max_bytes is freed at once.
constexpr std::size_t quarantine_slots=std::size_t{1}<<22;
constexpr std::size_t quarantine_bytes=std::size_t{2}<<30;
constexpr std::size_t quarantine_block_max_bytes=std::size_t{1}<<20;

// shield: pages for 1,793 to 2,048 bytes only. diagnostic: those, 3,585 bytes up to 1 GiB, and the quarantine.
enum class GuardMode { shield, diagnostic };

// Reserves the region (and, for the diagnostic, the quarantine), opens `log_path` and installs the fault handler.
// `image` is the game's module: its executable sections are the code that names a site. False when any step fails;
// nothing is guarded then. Call once, before the heap hooks are enabled.
bool start_block_guard(const void* image, const wchar_t* log_path, GuardMode mode=GuardMode::diagnostic) noexcept;

// True once start_block_guard succeeded. Read on every heap call: plain loads.
extern bool block_guard_active;
extern bool block_guard_quarantines;   // the diagnostic: larger sizes paged, smaller blocks quarantined
inline bool block_guard_wants(std::size_t size) noexcept {
    return block_guard_active && (size-shield_min_bytes<=shield_max_bytes-shield_min_bytes ||
                                  (block_guard_quarantines && size-guard_page_min_bytes<=guard_page_max_bytes-guard_page_min_bytes));
}

// A new zeroed block of `size` bytes, or nullptr when the guard will not serve it (budget, region or commit): the caller
// then asks mimalloc. `slot` is the heap hook's return-address slot (its caller's stack), for the allocation site.
void* guard_allocate(std::size_t size, const std::uintptr_t* slot) noexcept;
bool guard_owns(const void* block) noexcept;
// Frees a guarded block: its page is decommitted and never reused. A second free is logged and ignored.
void guard_free(void* block, const std::uintptr_t* slot) noexcept;
// The size asked for (as the Win32 heap's _msize reports it).
std::size_t guard_size(const void* block) noexcept;
// realloc of a guarded block: a new block (guarded when the size is), the contents copied, the old block freed.
// `fallback` allocates when the guard does not serve the new size. Size 0 frees and returns nullptr.
void* guard_reallocate(void* block, std::size_t size, const std::uintptr_t* slot, void* (*fallback)(std::size_t)) noexcept;

// The free of a mimalloc block while the diagnostic is on: the block is zeroed and held; the oldest held blocks are
// checked and given back to mimalloc. False when the block is not held (too large, the shield, or the guard is off):
// free it yourself.
bool quarantine_free(void* block, const std::uintptr_t* slot) noexcept;
// Checks every held block and gives it back to mimalloc, as if each had reached the end of the quarantine.
void drain_quarantine() noexcept;

struct GuardCounts {
    std::uint64_t allocations=0;   // blocks the pages served
    std::uint64_t frees=0;
    std::uint64_t live=0;          // allocations - frees
    std::uint64_t live_pages=0;    // their pages
    std::uint64_t declined=0;      // page-guarded sizes handed back to mimalloc (budget, region, commit)
    std::uint64_t double_frees=0;
    std::uint64_t trips=0;         // faults handled, every kind
    std::uint64_t distinct=0;      // keys logged, trips and stale writes
    std::uint64_t quarantined=0;   // frees held
    std::uint64_t released=0;      // held blocks checked and given back
    std::uint64_t held_bytes=0;
    std::uint64_t stale_writes=0;  // released blocks found written
};
GuardCounts block_guard_counts() noexcept;
// Writes the totals line now.
void flush_block_guard() noexcept;
}
