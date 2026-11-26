#include "country_rng.hpp"

namespace smt {
namespace {
thread_local RandomStream* bound=nullptr;
}

std::uint32_t random_value(std::uint32_t seed,std::uint32_t counter) noexcept {
    std::uint32_t v=seed-counter*0x4ad685b3u;
    v=(v^(v>>8))+0x68e31da4u;
    v=(v^(v<<8))*0x1b56c4e9u;
    v=(v^(v>>8))*0x92d68ca2u;
    return (v^(v>>8))&0x7fffffffu;
}

void bind_random_stream(RandomStream* stream) noexcept { bound=stream; }
RandomStream* bound_random_stream() noexcept { return bound; }

std::uint32_t random_entry(RandomEntry original,const void* position,std::uint32_t line) {
    if(RandomStream* stream=bound) return draw(*stream);
    return original(position,line);
}
}
