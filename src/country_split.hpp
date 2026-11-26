#pragma once
#include "country_rng.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

// The country split (parallel line, bits 128 and up): one pass over the countries done in two steps.
//
//   1. Parallel step. `work(context, index)` runs once per country on the guarded pool (parallel_pool.hpp). While it
//      runs, the thread draws random numbers from that country's own stream (country_rng.hpp), and every call it
//      hands to defer() is recorded for that country instead of being made.
//   2. Serial step. After the full join, the recorded calls run on the calling thread, country by country in index
//      order, each country's calls in the order it recorded them.
//
// Whatever must stay on the main thread goes through defer(): posting a message, running a script effect, creating
// or destroying an object. The work itself may only read shared state and write its own country.
//
// Before the parallel step the calling thread draws one seed per country from `seed`, in index order, so the streams
// do not depend on scheduling. When the pool runs the pass serially (multiplayer, nesting, too few countries) the
// same streams, the same recording and the same replay apply, so both paths end in the same state.
//
// If `work` throws, nothing recorded is replayed and the first exception is rethrown.
//
// The guarded split (country_safety_net.hpp) runs on the same recording: a country's calls are replayed only when its
// run is kept.
namespace smt {
using DeferredCall=void(*)(void* context,std::uint64_t first,std::uint64_t second);
using CountryWork=void(*)(void* context,std::size_t index);
using SeedSource=std::uint32_t(*)(void* context);

// Inside the parallel step: records the call for the country this thread is working on. Anywhere else: makes the
// call at once.
void defer(DeferredCall call,void* context,std::uint64_t first=0,std::uint64_t second=0);
// True while this thread runs the parallel step of a split.
bool inside_country_split() noexcept;

// One recorded defer() call.
struct DeferredRecord { DeferredCall call; void* context; std::uint64_t first, second; };
// While alive, this thread's defer() calls are appended to `log` and its random draws come from `stream`; the
// thread's previous recording and stream come back when it ends, also when the work throws. The previous values are
// put back, not popped, so bindings left behind by an abandoned run below this one are undone too.
class CountryBinding {
public:
    CountryBinding(std::vector<DeferredRecord>& log,RandomStream& stream) noexcept;
    ~CountryBinding();
    CountryBinding(const CountryBinding&)=delete;
    CountryBinding& operator=(const CountryBinding&)=delete;
private:
    std::vector<DeferredRecord>* previous_log_;
    RandomStream* previous_stream_;
};
// Makes each recorded call, in order, through defer(): a split nested inside another one's work hands its calls on
// to the outer country.
void replay_deferred(const std::vector<DeferredRecord>& log);

struct SplitStats { std::size_t countries=0, deferred_calls=0; };
SplitStats run_country_split(std::size_t count,CountryWork work,void* context,SeedSource seed,void* seed_context);
}
