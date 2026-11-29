#pragma once
#include <cstddef>
#include <cstdint>

// Feature2::freed_block_guard (Balthazar, B-38): a diagnostic for the modded load crash (research/B-38 Trigger Node
// Writer.md). With the 61-mod playset, something stores a 32-bit number into the children pointer (+0x80) of a live
// trigger node, a 0xd8-byte block in mimalloc's 193-224 byte size class. mimalloc hands a freed block out again at
// once, so a write through a pointer the engine (or this DLL) kept after a free lands in whatever lives there next.
//
// The Star's boots of 6ce96eb3 sharpened that: in every crash the field written lies at 0xa80 within its 4 KiB page,
// whatever the victim (a node's +0x80, other objects' vtables at +0). A stale pointer into one of mimalloc's medium
// blocks does that: their size classes are multiples of 4 KiB, so each such block starts on a page.
//
// With this bit on, every block of the guarded sizes that mimalloc_heap would serve gets pages of its own instead: the
// block ends where its last page ends, and the page after it is never committed. A freed block's pages are decommitted
// and their addresses are never handed out again. The guarded sizes: mimalloc's 193-224 byte class (the crashed node),
// and 3,585 bytes up to 1 MiB (the 4 KiB class, the medium blocks, and the large ones above them). So a read or write into a block after its free, or past its end, faults at the
// instruction that makes it. The fault is logged (the instruction, the thread, the code addresses on its stack, where
// the block was allocated and freed, the offset in the block and, for a write, the value written) and the access is let
// through, one instruction, into a scratch page that is decommitted again after it: a stale write lands in no live
// block, and a stale read sees zeros. Each distinct (instruction, kind) is logged once in full; repeats are counted.
// The game goes on, so one boot can log every stale writer it meets.
//
// Limits, by construction:
// - only blocks of the guarded size class allocated after the guard started; older blocks and other sizes are mimalloc's;
// - a block reallocated from mimalloc into the guarded sizes stays a mimalloc block (realloc_base keeps it there);
// - past the commit budget (live guarded blocks) or the reserved region, new blocks are mimalloc's again (counted);
// - while one thread steps over a faulting page, another thread's access to that page passes unseen;
// - a system call that writes a freed block fails instead of faulting;
// - a wild write into a live block is not seen (the guard watches freed memory and block ends only).
//
// The log is JSON, one object per line, `stellaris_mt_guard.log` beside the DLL:
//   start   the guarded size ranges, the region and the budget;
//   trip    the first time an (instruction, kind) is seen, `kind` one of after_free, overflow, wild;
//   count   how often a key was seen, at each power of two;
//   totals  allocations, frees and trips so far, every 2^16 guarded allocations.
// Code addresses are "game+0x…" (the executable), "smt+0x…" (this DLL), or absolute.
namespace smt {
constexpr std::size_t guard_min_bytes=193;   // mimalloc's bin 15: the crashed node (0xd8) is in it
constexpr std::size_t guard_max_bytes=224;
constexpr std::size_t guard_medium_min_bytes=3585;  // mimalloc's 4 KiB class starts here
constexpr std::size_t guard_medium_max_bytes=std::size_t{1}<<20;
constexpr std::size_t guard_page_bytes=4096;
// Address space, each page used once: 64 Mi pages. A block takes its pages plus one guard page.
constexpr std::size_t guard_reserve_bytes=std::size_t{256}<<30;
constexpr std::size_t guard_commit_budget=std::size_t{3}<<30;          // live guarded pages at most

// Reserves the region, opens `log_path` and installs the fault handler. `image` is the game's module: its executable
// sections are the code that names a site. False when any step fails; nothing is guarded then. Call once, before the
// heap hooks are enabled.
bool start_block_guard(const void* image, const wchar_t* log_path) noexcept;

// True once start_block_guard succeeded. Read on every heap call: a plain load.
extern bool block_guard_active;
inline bool block_guard_wants(std::size_t size) noexcept {
    return block_guard_active && (size-guard_min_bytes<=guard_max_bytes-guard_min_bytes ||
                                  size-guard_medium_min_bytes<=guard_medium_max_bytes-guard_medium_min_bytes);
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

struct GuardCounts {
    std::uint64_t allocations=0;   // blocks the guard served
    std::uint64_t frees=0;
    std::uint64_t live=0;          // allocations - frees
    std::uint64_t declined=0;      // guarded sizes the guard handed back to mimalloc (budget, region, commit)
    std::uint64_t double_frees=0;
    std::uint64_t trips=0;         // faults handled, every kind
    std::uint64_t distinct=0;      // keys logged
};
GuardCounts block_guard_counts() noexcept;
// Writes the totals line now.
void flush_block_guard() noexcept;
}
