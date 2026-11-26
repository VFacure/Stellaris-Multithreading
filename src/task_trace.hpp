#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace smt {
constexpr std::uint32_t trace_magic=0x534d5452;
constexpr std::uint32_t trace_version=1;
constexpr std::uint32_t trace_capacity=16384;

// Append-only publication: 0=reserved/empty, 1=started, 2=returned normally.
// Fields are immutable after state 2. Never reset/reuse a published buffer.
struct alignas(64) TraceRecord {
    volatile LONG state=0;
    std::uint32_t task=0,thread_id=0,reserved=0;
    std::uint64_t sequence=0,start=0,end=0;
    std::uint64_t padding[3]{};
};
struct alignas(64) TraceHeader {
    std::uint32_t magic=0,version=0,record_size=0,capacity=0;
    std::uint64_t frequency=0;
    std::uint32_t process_id=0,requested_features=0;       // the low half of the 64-bit feature mask
    std::uint64_t started=0;
    volatile LONG64 claimed=0,dropped=0;
    volatile LONG initialized=0;
    std::uint32_t requested_features_high=0;                // its high half; the layout is unchanged
};
struct TraceBuffer { TraceHeader header;TraceRecord records[trace_capacity]; };
static_assert(sizeof(TraceHeader)==64 && sizeof(TraceRecord)==64);
static_assert(offsetof(TraceRecord,sequence)==16 && offsetof(TraceRecord,start)==24 && offsetof(TraceRecord,end)==32);
static_assert(offsetof(TraceHeader,claimed)==40 && offsetof(TraceHeader,initialized)==56);
static_assert(offsetof(TraceHeader,requested_features)==28 && offsetof(TraceHeader,requested_features_high)==60);
static_assert(offsetof(TraceBuffer,records)==64);

bool initialize_trace(TraceBuffer& buffer,std::uint64_t features) noexcept;
TraceRecord* begin_trace(TraceBuffer& buffer,std::uint32_t task) noexcept;
// The owner finishes a non-null ticket exactly once.
void finish_trace(TraceRecord* record) noexcept;
// Local reader: acquire publication before accessing immutable fields. External
// readers use two ReadProcessMemory snapshots; see capture_task_trace.py.
bool completed_trace(TraceRecord& source,TraceRecord& destination) noexcept;
using ObservedTask=void(*)(void*);
void observe_task(TraceBuffer& buffer,std::uint32_t task,ObservedTask original,void* argument);
using ObservedRangeTask=void(*)(void*,const void*);
void observe_range_task(TraceBuffer& buffer,std::uint32_t task,ObservedRangeTask original,
                        void* argument,const void* range);
}

// Exported data, not an initialization action. An external reader resolves this
// RVA from the DLL file; it neither executes a remote function nor writes memory.
extern "C" __declspec(dllexport) smt::TraceBuffer SMT_TraceData;
