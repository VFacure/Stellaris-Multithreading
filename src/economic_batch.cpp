#include "economic_batch.hpp"
#include "feature_activity.hpp"
#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstring>

namespace smt {
EconomicTask original_economic=nullptr;
EconomicBatchPolicy economic_policy{};
template<class T> static T field(const void* object,std::size_t offset) {
    T out; std::memcpy(&out,static_cast<const std::byte*>(object)+offset,sizeof(out));return out;
}
namespace {
// The activity summary (feature_activity.hpp): economic worksets run in batches, and those left to the engine.
ActivityCounter economic_activity{"economic_batch", economic_batch,
                                  {{activity_work, "economic worksets batched"},
                                   {activity_declined, "left to the engine (chunk or size out of range)"}}};
}
void economic_batch_entry(void* callable) {
    const auto* state=field<const std::byte*>(callable,8);
    const auto chunk=field<std::int32_t>(state,32);
    const auto total=field<std::int32_t>(state,24);
    // Preserve the original production selection policy. This is not pointer
    // validation, and it does not make arbitrary native worksets safe to run.
    if(chunk<=0 || chunk>(1<<20) || total<0 || total>INT_MAX-(1<<24)) {
        economic_activity.add(1);
        original_economic(callable);return;
    }
    economic_activity.add(0);
    run_economic_container_batch(callable,economic_policy);
}
void run_economic_container_batch(void* callable,const EconomicBatchPolicy& policy) {
    auto* state=field<std::byte*>(callable,8);
    const auto native_chunk=field<std::int32_t>(state,32);
    const auto total=field<std::int32_t>(state,24);
    // The caller validates positive chunk sizes before selecting this path.
    const auto chunk=policy.maximum_chunk>0?std::min(native_chunk,policy.maximum_chunk):native_chunk;
    auto* next=reinterpret_cast<volatile LONG*>(state);
    std::int32_t begin=InterlockedExchangeAdd(next,chunk);
    while(begin<total) {
        // Match the original per-batch reads and per-item output-index check.
        auto* context=field<const std::byte*>(state,40);
        std::int32_t end=static_cast<std::int32_t>(std::min<std::int64_t>(std::int64_t(begin)+chunk,total));
        auto* ledger=field<const std::byte*>(context,8);
        std::uint32_t output_count=field<std::uint32_t>(ledger,20);
        for(auto i=begin;i!=end;++i) {
            auto* array=field<const std::byte*>(context,0);
            auto* items=field<void**>(array,8);
            void* unit=items[i];
            auto* identity=field<const std::byte*>(unit,0);
            const auto id=field<std::uint32_t>(identity,32);
            auto index=id&0xffffffu;
            // 4.6.1 and later: the item's id must be live in the engine's id table.
            const bool live=!policy.id_count ||
                (index<*static_cast<const volatile std::uint32_t*>(policy.id_count) &&
                 (*static_cast<const std::uint32_t* const volatile*>(policy.id_table))[index]==id);
            if(index<output_count && live) {
                // The original reloads the ledger and output buffer here.
                auto* current_ledger=field<const std::byte*>(context,8);
                auto* outputs=field<std::byte*>(current_ledger,8);
                policy.compute(unit,outputs+std::size_t(index)*48,100000);
            }
        }
        if(end==total)break;
        begin=InterlockedExchangeAdd(next,chunk);
    }
}
}
