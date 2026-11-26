#pragma once
#include <cstdint>

// Per-country random streams for the country split (parallel line, bits 128 and up).
//
// The engine's generator is counter-based: one routine reads a seed word and a counter word, returns a 31-bit mix of
// the two and adds one to the counter. It is meant for the main thread only, and it reports a draw made anywhere
// else. A split therefore gives every country its own stream: the same mix over a private seed and counter. The seed
// of each stream is drawn from the engine's generator on the main thread, before any worker starts, so a day's
// streams follow from the main generator's state alone and not from how the workers were scheduled.
//
// A country then draws different numbers than the unsplit game would. Each is still a fair draw of the same
// generator, which is the bar the owner set for the single-player build.
namespace smt {
struct RandomStream { std::uint32_t seed=0, counter=0; };

// The engine's mix for one draw: the value its generator returns for this seed and counter.
std::uint32_t random_value(std::uint32_t seed,std::uint32_t counter) noexcept;
inline std::uint32_t draw(RandomStream& stream) noexcept { return random_value(stream.seed,stream.counter++); }

// The stream this thread draws from while it works on one country; null outside a split.
void bind_random_stream(RandomStream* stream) noexcept;
RandomStream* bound_random_stream() noexcept;

// Replacement for the engine's generator entry. With a stream bound it draws from the stream and touches no engine
// state; otherwise it calls `original` with the same arguments, so unsplit code behaves exactly as before.
using RandomEntry=std::uint32_t(*)(const void* position,std::uint32_t line);
std::uint32_t random_entry(RandomEntry original,const void* position,std::uint32_t line);
}
