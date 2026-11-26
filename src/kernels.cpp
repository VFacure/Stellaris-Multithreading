#include "kernels.hpp"
#include <cstring>
#include <emmintrin.h>

namespace smt {
template<class T> static inline T load(const void* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
static inline int compare_block16(const unsigned char* a,const unsigned char* b) noexcept {
    const auto av=_mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
    const auto bv=_mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
    const unsigned unequal=(~unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(av,bv))))&0xffffu;
    if(!unequal)return 0;
    const unsigned i=__builtin_ctz(unequal);
    return a[i]<b[i]?-1:1;
}

int compare_bytes(const void* left, const void* right, std::size_t n) noexcept {
    const auto* a = static_cast<const unsigned char*>(left);
    const auto* b = static_cast<const unsigned char*>(right);
    if(n<=1)return n==0 || *a==*b ? 0 : (*a<*b ? -1 : 1);
    if(a==b)return 0;
    if(*a!=*b)return *a<*b?-1:1;
    if(n<=16) {
        if(n>=8) {
            auto x=load<std::uint64_t>(a),y=load<std::uint64_t>(b);
            if(x!=y)return __builtin_bswap64(x)<__builtin_bswap64(y)?-1:1;
            x=load<std::uint64_t>(a+n-8);y=load<std::uint64_t>(b+n-8);
            return x==y?0:(__builtin_bswap64(x)<__builtin_bswap64(y)?-1:1);
        }
        if(n>=4) {
            auto x=load<std::uint32_t>(a),y=load<std::uint32_t>(b);
            if(x!=y)return __builtin_bswap32(x)<__builtin_bswap32(y)?-1:1;
            x=load<std::uint32_t>(a+n-4);y=load<std::uint32_t>(b+n-4);
            return x==y?0:(__builtin_bswap32(x)<__builtin_bswap32(y)?-1:1);
        }
        auto x=load<std::uint16_t>(a),y=load<std::uint16_t>(b);
        if(x!=y)return __builtin_bswap16(x)<__builtin_bswap16(y)?-1:1;
        return a[n-1]==b[n-1]?0:(a[n-1]<b[n-1]?-1:1);
    }
    if(n<=64) {
        if(n<=32) {
            auto x=load<std::uint64_t>(a),y=load<std::uint64_t>(b);
            if(x!=y)return __builtin_bswap64(x)<__builtin_bswap64(y)?-1:1;
            x=load<std::uint64_t>(a+8);y=load<std::uint64_t>(b+8);
            if(x!=y)return __builtin_bswap64(x)<__builtin_bswap64(y)?-1:1;
            if(n>24) {
                x=load<std::uint64_t>(a+16);y=load<std::uint64_t>(b+16);
                if(x!=y)return __builtin_bswap64(x)<__builtin_bswap64(y)?-1:1;
            }
            x=load<std::uint64_t>(a+n-8);y=load<std::uint64_t>(b+n-8);
            return x==y?0:(__builtin_bswap64(x)<__builtin_bswap64(y)?-1:1);
        }
        // Ordered full blocks plus a final overlapping block cover [0,n).
        // This avoids the loop and scalar-tail dispatch on medium inputs.
        if(int result=compare_block16(a,b))return result;
        if(int result=compare_block16(a+16,b+16))return result;
        if(n>48)if(int result=compare_block16(a+32,b+32))return result;
        return compare_block16(a+n-16,b+n-16);
    }
    // Every load stays within [0,n). No page-boundary or padding assumptions.
    while(n>=64) {
        auto eq0=_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(b)));
        auto eq1=_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a+16)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(b+16)));
        auto eq2=_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a+32)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(b+32)));
        auto eq3=_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a+48)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(b+48)));
        auto all=_mm_and_si128(_mm_and_si128(eq0,eq1),_mm_and_si128(eq2,eq3));
        if(_mm_movemask_epi8(all)!=0xffff) {
            unsigned masks[4]={unsigned(_mm_movemask_epi8(eq0)),unsigned(_mm_movemask_epi8(eq1)),unsigned(_mm_movemask_epi8(eq2)),unsigned(_mm_movemask_epi8(eq3))};
            for(unsigned block=0;block<4;++block)if(masks[block]!=0xffff) {
                unsigned i=block*16+__builtin_ctz((~masks[block])&0xffffu);
                return a[i]<b[i]?-1:1;
            }
        }
        a+=64;b+=64;n-=64;
    }
    if(n>=32) {
        if(int result=compare_block16(a,b))return result;
        if(int result=compare_block16(a+16,b+16))return result;
        a+=32;b+=32;n-=32;
    }
    if(n>=16) {
        if(int result=compare_block16(a,b))return result;
        a+=16;b+=16;n-=16;
    }
    // At least 64 bytes were already inspected on this path. A short remainder
    // can overlap that verified prefix while staying inside both original buffers.
    return n ? compare_block16((a+n)-16,(b+n)-16) : 0;
}

// Equality of 16 bytes or more. It needs no order, so no block looks for its first difference: 32-byte steps while more
// than 32 bytes are left, then the last 32 bytes (the first and the last 16 of a shorter string), which overlap what
// was already compared. Every load stays within [0,n).
static inline bool equal_bytes(const char* x,const char* y,std::size_t n) noexcept {
    const auto equal16=[](const char* p,const char* q) noexcept {
        return _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(q)));
    };
    std::size_t done=0;
    for(;n-done>32;done+=32)
        if(_mm_movemask_epi8(_mm_and_si128(equal16(x+done,y+done),equal16(x+done+16,y+done+16)))!=0xffff)return false;
    const std::size_t tail=n>=32?n-32:0;
    return _mm_movemask_epi8(_mm_and_si128(equal16(x+tail,y+tail),equal16(x+n-16,y+n-16)))==0xffff;
}

bool equal_strings(const EngineString* a, const EngineString* b) noexcept {
    std::size_t n = a->length;
    if (n != b->length) return false;
    if (n == 0) return true;
    const char* x = a->data(); const char* y = b->data();
    if (x == y) return true;
    // Measured (research/Features 1-64 Review.md): the equality kernel wins up to 128 bytes; the comparator's
    // four-block loop wins on longer strings.
    if (n > 128) return compare_bytes(x, y, n) == 0;
    if (n >= 16) return equal_bytes(x, y, n);
    if (n >= 8) return load<std::uint64_t>(x) == load<std::uint64_t>(y) &&
                       load<std::uint64_t>(x+n-8) == load<std::uint64_t>(y+n-8);
    if (n >= 4) return load<std::uint32_t>(x) == load<std::uint32_t>(y) &&
                       load<std::uint32_t>(x+n-4) == load<std::uint32_t>(y+n-4);
    if (n >= 2) return load<std::uint16_t>(x) == load<std::uint16_t>(y) && x[n-1] == y[n-1];
    return *x == *y;
}
}
