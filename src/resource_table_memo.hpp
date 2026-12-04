#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature resource_table_memo (second mask word, bit 36; on by default): every economy update evaluates each ship's
// upkeep table and its second table (research/Resource Table Memo.md). For each entry, after the table's script, the
// engine applies the entry's economic category to the resource vector: the category's own modifiers and its parents',
// read from the ship's modifier list. That step is 85% of the passes' time on the 61-mod save, and ships of one design in
// one fleet usually carry the same list. The memo remembers the step's result per input and answers a repeat from memory.
//
// Exact by construction. A call is answered from memory only when every input the step reads is equal to a remembered
// call's, compared in full, never by hash alone:
// - which step (upkeep or second table), the category (whose fields are fixed after the game's database loads), the
//   multiplier, the clamp global, the input vector's values, and the ship's modifier ids and values;
// - and only when no triggered rule can run. A category's rules of the kind the step consults (a triggered modifier,
//   `triggered_upkeep_modifier` and the like, in it or in a parent the step visits) have triggers that read the ship's
//   scope, but a trigger runs only after one of its rule's modifier ids is found in the ship's list. So the first time
//   the economy uses a category, the ids its rules wait for are read once (logged); a call whose list holds one of them
//   runs the engine, and any other is the memo's. A category whose rules cannot be read always runs the engine. Never
//   with the script profiler on or a tooltip breakdown asked for.
// Calls from anywhere but the two reviewed per-ship call sites run the engine's step. The step's only writes are the
// vector, which the memo replays, and the caller's scratch vector, which the caller never reads after the call.
// Memory is per thread, at most 8 MiB, and is dropped when it fills and when another game is loaded. A miss costs more
// than the engine's step alone, so a category that a thread answers from memory less than 40% of the time after 4,096
// calls stops being remembered on that thread until the next game (logged once). Multiplayer
// sessions run the engine alone.
namespace smt {
struct ResourceMemoWorld {
    std::int64_t (*day_key)(void* context);  // game_day_key: (epoch << 32) | (day + 1); 0 without a game
    bool (*allowed)(void* context);           // single player; nullptr: always
    void* context;
    void (*sink)(const char* line);           // nullptr: stellaris_mt.log
};
// Where the step's inputs live: the globals it reads and the return addresses of the two reviewed call sites. The DLL
// passes base + RVA; the test its own.
struct ResourceMemoPlaces {
    const volatile unsigned char* profiler_flag = nullptr;
    const volatile std::int64_t* clamp = nullptr;
    void* const volatile* resource_db = nullptr;
    const void* upkeep_return = nullptr;
    const void* second_return = nullptr;
};
ResourceMemoPlaces resource_memo_places(unsigned char* base, const ResourceTableMemoLayout& layout) noexcept;

void configure_resource_table_memo(const ResourceTableMemoLayout& layout, const ResourceMemoPlaces& places,
                                   const ResourceMemoWorld& world) noexcept;
// Every routine the memo relies on holds its reviewed bytes, and the layout is complete.
bool resource_table_memo_routines_match(const unsigned char* base, const ResourceTableMemoLayout& layout) noexcept;

// The engine's modifier step: (unused, category, scope, modifier list, multiplier, vector, scratch vector, breakdown).
using ModifierStep = void (*)(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier,
                              void* vector, void* scratch, void* breakdown);
extern ModifierStep original_upkeep_step;
extern ModifierStep original_second_step;
void upkeep_step_entry(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector,
                       void* scratch, void* breakdown);
void second_step_entry(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector,
                       void* scratch, void* breakdown);

struct ResourceMemoTotals {
    // refused: a category with triggered rules whose modifier ids cannot be read; cold: a category this thread stopped
    // remembering (hit rate under 40%); passed: another call site, a breakdown, the profiler, multiplayer; live: a call in
    // a category with triggered rules whose list holds one of their modifier ids (a trigger may run: the engine's step).
    std::uint64_t calls, hits, misses, refused, cold, passed, live;
};
ResourceMemoTotals resource_table_memo_totals() noexcept;
// Drops the calling thread's memory (tests).
void forget_resource_table_memo() noexcept;
}
