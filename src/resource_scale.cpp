#include "resource_scale.hpp"
#include <bit>
#include <cstring>

namespace smt {
template<class T> static T load(const void* object,std::size_t offset=0) noexcept {
    T result;std::memcpy(&result,static_cast<const std::byte*>(object)+offset,sizeof(result));return result;
}
static std::uint64_t scaled_product(std::int64_t value,std::int64_t factor) noexcept {
    constexpr std::uint64_t bias=0xb504f333ULL,limit=0x16a09e666ULL,scale=100000;
    const auto x=std::uint64_t(value),y=std::uint64_t(factor);
    if(x+bias<=limit && y+bias<=limit)
        return std::uint64_t(std::bit_cast<std::int64_t>(x*y)/std::int64_t(scale));

    // The factor is positive here, so the larger operand is positive. Its
    // division can be unsigned. Keep the original quotient/remainder split and
    // wrapping 64-bit products; widening the whole product changes edge cases.
    const auto larger=std::uint64_t(value>factor?value:factor);
    const auto smaller=std::uint64_t(value<factor?value:factor);
    const auto whole=(larger/scale)*smaller;
    const auto remainder=std::bit_cast<std::int64_t>((larger%scale)*smaller);
    return whole+std::uint64_t(remainder/std::int64_t(scale));
}
void scale_resources(void* destination,const void* factors) noexcept {
    const auto count=load<std::int32_t>(load<const void*>(destination),12);
    for(std::int64_t i=0;i<count;++i) {
        // Reload through both descriptors on each element. Stores can overlap
        // later inputs; retaining scalar order preserves that native behavior.
        auto* data=load<std::byte*>(load<const void*>(destination));
        auto* slot=data+std::size_t(i)*8;
        const auto value=load<std::int64_t>(slot);
        if(value==0)continue;
        const auto* multipliers=load<const std::byte*>(load<const void*>(factors));
        const auto factor=load<std::int64_t>(multipliers,std::size_t(i)*8);
        if(factor==100000)continue;
        const auto result=factor<=0?std::uint64_t(0):scaled_product(value,factor);
        std::memcpy(slot,&result,sizeof(result));
    }
}
}
