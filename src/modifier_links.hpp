#pragma once
#include <cstddef>
#include <cstdint>
#include "mid_hook.hpp"

// The engine's deferred modifier links, kept exact (part of mimalloc_heap, the second agent; research/an earlier change Modifier
// Links.md).
//
// A script value (variable_values.cpp) that names a modifier not yet defined when it is parsed stores the unresolved
// index 0x7fffffff and appends a link {target: the value, location, name} to a global registry. Init Game's link pass
// walks the registry and stores each named modifier's index into its link's target, then frees every link. The engine
// never removes a link when its value is destroyed (a definition a mod replaces, for one), so the pass stores the index
// into freed memory. The Win32 heap usually leaves that memory unused; mimalloc hands it to the next object at once, and
// the store lands in a live vtable or pointer: the modded load crash.
//
// So the value's destructor records each value destroyed while the registry holds links, with the registry's count at
// that moment, and a mid-routine run, the registry's load just before the pass's loop, first clears the target of
// every link that outlived its value: the link at index i names a destroyed value when its target's address died with a
// count above i (the registry only appends, so that link was made before the death). A later value at the same address
// makes its links at higher indices, and they stay. The pass already skips a link without a target, as it does for any
// value it never had.
//
// Each pass writes one line, stellaris_mt_modifier_links.jsonl beside the module (replaced at each game start): the
// links, those skipped, the distinct destroyed values recorded, and whether a death could not be kept.
namespace smt {
struct HeapSwapLayout;

using ValueRelease = void (*)(void*);
extern ValueRelease original_value_release;

// Binds the registry global and the registry's layout. Call once, before the hooks are enabled.
void modifier_links_start(unsigned char* base, const HeapSwapLayout& layout) noexcept;
// The destructor's hook entry: records the death, then runs the engine's destructor.
void value_release_entry(void* value);
// The run before the pass's loop.
MidHookSpec modifier_links_pass_spec(unsigned char* base, const HeapSwapLayout& layout) noexcept;

struct ModifierLinkCounts {
    std::uint64_t deaths;   // values destroyed while the registry held links
    std::uint64_t passes;   // link passes run
    std::uint64_t links;    // links the passes found
    std::uint64_t skipped;  // links whose value was destroyed, cleared before the pass stored through them
    bool lost;              // a death that could not be kept (no memory for the table)
};
ModifierLinkCounts modifier_link_counts() noexcept;

// The run's work on a registry: clears the target of every link whose value was destroyed, forgets the deaths, and
// writes the pass's line. Returns the links cleared. The mid-routine run calls it; tests call it directly.
std::size_t skip_destroyed_links(std::uintptr_t registry) noexcept;
}
