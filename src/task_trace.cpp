#include "task_trace.hpp"
#include <cstring>

extern "C" {
__declspec(dllexport) constinit smt::TraceBuffer SMT_TraceData{};
}
namespace smt {
bool initialize_trace(TraceBuffer& buffer,std::uint64_t features) noexcept {
    auto& h=buffer.header;
    if(InterlockedCompareExchange(&h.initialized,-1,0)!=0)return false;
    LARGE_INTEGER frequency,start;
    if(!QueryPerformanceFrequency(&frequency) || frequency.QuadPart<=0 || !QueryPerformanceCounter(&start)) {
        InterlockedExchange(&h.initialized,0);return false;
    }
    h.magic=trace_magic;h.version=trace_version;h.record_size=sizeof(TraceRecord);h.capacity=trace_capacity;
    h.frequency=frequency.QuadPart;h.started=start.QuadPart;
    h.process_id=GetCurrentProcessId();
    h.requested_features=static_cast<std::uint32_t>(features);h.requested_features_high=static_cast<std::uint32_t>(features>>32);
    InterlockedExchange(&h.initialized,1);return true;
}
TraceRecord* begin_trace(TraceBuffer& buffer,std::uint32_t task) noexcept {
    if(InterlockedCompareExchange(&buffer.header.initialized,1,1)!=1)return nullptr;
    const DWORD saved_error=GetLastError();
    const auto index=InterlockedIncrement64(&buffer.header.claimed)-1;
    if(index<0 || index>=trace_capacity) {
        InterlockedIncrement64(&buffer.header.dropped);SetLastError(saved_error);return nullptr;
    }
    LARGE_INTEGER start;
    if(!QueryPerformanceCounter(&start)) {
        InterlockedIncrement64(&buffer.header.dropped);SetLastError(saved_error);return nullptr;
    }
    auto& record=buffer.records[index];
    record.task=task;record.thread_id=GetCurrentThreadId();record.sequence=index+1;record.start=start.QuadPart;
    InterlockedExchange(&record.state,1);
    SetLastError(saved_error);return &record;
}
void finish_trace(TraceRecord* record) noexcept {
    if(!record)return;
    const DWORD saved_error=GetLastError();
    LARGE_INTEGER end;
    if(QueryPerformanceCounter(&end)) {
        record->end=end.QuadPart;InterlockedExchange(&record->state,2);
    }
    SetLastError(saved_error);
}
bool completed_trace(TraceRecord& source,TraceRecord& destination) noexcept {
    if(InterlockedCompareExchange(&source.state,2,2)!=2)return false;
    // No writer touches any field after publishing state 2.
    std::memcpy(reinterpret_cast<std::byte*>(&destination)+sizeof(LONG),
                reinterpret_cast<const std::byte*>(&source)+sizeof(LONG),sizeof(destination)-sizeof(LONG));
    destination.state=2;return true;
}
void observe_task(TraceBuffer& buffer,std::uint32_t task,ObservedTask original,void* argument) {
    auto* record=begin_trace(buffer,task);
    original(argument);
    finish_trace(record);
    // No catch/translation or second callback invocation. If control does not
    // return normally, a started record remains unfinished (not a timed result).
}
void observe_range_task(TraceBuffer& buffer,std::uint32_t task,ObservedRangeTask original,
                        void* argument,const void* range) {
    auto* record=begin_trace(buffer,task);
    original(argument,range);
    finish_trace(record);
}
}
