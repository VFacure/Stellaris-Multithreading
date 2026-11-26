#include "country_split.hpp"
#include "parallel_pool.hpp"

namespace smt {
namespace {
struct Slot { RandomStream stream; std::vector<DeferredRecord> calls; };
struct Pass { std::vector<Slot> slots; CountryWork work; void* context; };

thread_local std::vector<DeferredRecord>* recording=nullptr;

void run_one(void* context,std::size_t index) {
    auto& pass=*static_cast<Pass*>(context);
    Slot& slot=pass.slots[index];
    CountryBinding binding(slot.calls,slot.stream);
    pass.work(pass.context,index);
}
}

CountryBinding::CountryBinding(std::vector<DeferredRecord>& log,RandomStream& stream) noexcept
    : previous_log_(recording),previous_stream_(bound_random_stream()) {
    recording=&log;
    bind_random_stream(&stream);
}
CountryBinding::~CountryBinding() {
    recording=previous_log_;
    bind_random_stream(previous_stream_);
}

void defer(DeferredCall call,void* context,std::uint64_t first,std::uint64_t second) {
    if(auto* log=recording) log->push_back({call,context,first,second});
    else call(context,first,second);
}

bool inside_country_split() noexcept { return recording!=nullptr; }

void replay_deferred(const std::vector<DeferredRecord>& log) {
    for(const DeferredRecord& d:log) defer(d.call,d.context,d.first,d.second);
}

SplitStats run_country_split(std::size_t count,CountryWork work,void* context,SeedSource seed,void* seed_context) {
    Pass pass{std::vector<Slot>(count),work,context};
    for(Slot& slot:pass.slots) slot.stream.seed=seed(seed_context);
    parallel_for(count,run_one,&pass);
    SplitStats stats{count,0};
    for(const Slot& slot:pass.slots) {
        replay_deferred(slot.calls);
        stats.deferred_calls+=slot.calls.size();
    }
    return stats;
}
}
