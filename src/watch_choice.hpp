#pragma once
#include "build_adapter.hpp"
#include "smt_api.hpp"
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace smt {
// StartConfig::write_watch from the injector's argument: candidate names of the build's list, `reads`, `heap` and `save`,
// joined by commas. False, with a zero choice, for an unknown, repeated or empty word, and for a choice that names
// neither a candidate nor `save`.
inline bool parse_watch_choice(std::wstring_view text,const CountryWriteWatchLayout& watch,std::uint32_t& choice) noexcept {
    choice=0;
    const auto is=[](std::wstring_view word,const char* name) noexcept {
        std::size_t i=0;
        for(;i<word.size() && name[i];++i) if(word[i]!=static_cast<wchar_t>(name[i])) return false;
        return i==word.size() && !name[i];
    };
    std::uint32_t chosen=0;
    for(;;) {
        const auto comma=text.find(L',');
        const auto word=text.substr(0,comma);
        std::uint32_t bit=is(word,"reads")?watch_reads:is(word,"heap")?watch_heap:is(word,"save")?watch_save:0u;
        for(std::size_t i=0;i<watch.candidate_count && i<watch_candidate_capacity && !bit;++i)
            if(is(word,watch.candidates[i].name)) bit=1u<<i;
        if(!bit || (chosen&bit)) return false;
        chosen|=bit;
        if(comma==std::wstring_view::npos) break;
        text.remove_prefix(comma+1);
    }
    if(!(chosen&(watch_candidate_bits|watch_save))) return false;
    choice=chosen;
    return true;
}
}
