#pragma once
#include <cstddef>
#include <cstdint>
#include <windows.h>

namespace smt {
// One recovered SPdxParallelFor instantiation, not a universal engine ABI. Its
// address and fingerprint per build are in the build adapter (economic_batch).
using EconomicTask=void(*)(void* callable);
using EconomicCompute = void(*)(void* unit,void* output,std::int64_t scale);
struct EconomicBatchPolicy {
    EconomicCompute compute;
    // 0 preserves vanilla chunk size. A positive cap also changes when the
    // batch reloads context/count; real callback compatibility is unqualified.
    std::int32_t maximum_chunk;
    // The engine's live-id table (4.6.1 and later): an item is computed only when its index is below *id_count and
    // (*id_table)[index] equals its whole id, read for each item as the engine does. Both null on earlier builds.
    const std::uint32_t* const* id_table = nullptr;
    const std::uint32_t* id_count = nullptr;
};
// Only reassigns work already admitted to this native parallel phase. Existing
// engine workers execute it; no second worker pool or game-rule changes.
void run_economic_container_batch(void* callable,const EconomicBatchPolicy& policy);

// Set before hook activation, then immutable while engine workers can enter.
extern EconomicTask original_economic;
extern EconomicBatchPolicy economic_policy;
// Production entry retains the original wrapper for unsupported batch bounds.
// Valid engine pointers and an in-range shared claim counter are preconditions.
void economic_batch_entry(void* callable);
}
