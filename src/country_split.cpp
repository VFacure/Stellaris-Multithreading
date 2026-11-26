#include "country_split.hpp"
#include "parallel_pool.hpp"
#include <vector>

namespace smt {
namespace {
struct Deferred { DeferredCall call; void* context; std::uint64_t first, second; };
struct Slot { RandomStream stream; std::vector<Deferred> calls; };
struct Pass { std::vector<Slot> slots; CountryWork work; void* context; };

thread_local Slot* current=nullptr;

// Restores the thread's bindings when the work returns or throws.
struct Binding {
    Slot* previous_slot; RandomStream* previous_stream;
    explicit Binding(Slot& slot) noexcept : previous_slot(current), previous_stream(bound_random_stream()) {
        current=&slot; bind_random_stream(&slot.stream);
    }
    ~Binding() { current=previous_slot; bind_random_stream(previous_stream); }
};

void run_one(void* context,std::size_t index) {
    auto& pass=*static_cast<Pass*>(context);
    Binding binding(pass.slots[index]);
    pass.work(pass.context,index);
}
}

void defer(DeferredCall call,void* context,std::uint64_t first,std::uint64_t second) {
    if(Slot* slot=current) slot->calls.push_back({call,context,first,second});
    else call(context,first,second);
}

bool inside_country_split() noexcept { return current!=nullptr; }

SplitStats run_country_split(std::size_t count,CountryWork work,void* context,SeedSource seed,void* seed_context) {
    Pass pass{std::vector<Slot>(count),work,context};
    for(Slot& slot:pass.slots) slot.stream.seed=seed(seed_context);
    parallel_for(count,run_one,&pass);
    SplitStats stats{count,0};
    for(Slot& slot:pass.slots) {
        // Through defer(): a split nested inside another one's work hands its calls on to the outer country.
        for(const Deferred& d:slot.calls) defer(d.call,d.context,d.first,d.second);
        stats.deferred_calls+=slot.calls.size();
    }
    return stats;
}
}
