#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// What a country owns outside its object, for one write watch candidate (C-104; WatchOwnedList): the objects its lists
// name. The write watch counts a write into one of them as the country's own (`owned`), and the country pieces refuse
// a day's split when two empires name the same object, so each owned object is written by one worker only.
//
// Header-only: the watch and the pieces read the same lists the same way. Reads only; every list and registry is
// checked before it is read. An entry that names no object of the list's class (a null pointer, an id the registry
// does not hold, an object of another class), and a list whose count is out of range, is `unresolved`: the engine
// would fall back to a shared null object there (the situation lookup does), so the pieces refuse such a day.
namespace smt {
constexpr std::uint32_t owned_list_limit=4096;   // entries one list may hold; a larger count is not a list of ours

struct OwnedWalk { std::size_t named=0, unresolved=0; };

// Calls `found(object, size)` for each object the lists of `candidate` name for the country whose candidate argument is
// `argument` (the country plus the candidate's country_offset).
template<class Found>
OwnedWalk for_each_owned_object(const unsigned char* image,const CountryWriteWatchLayout& layout,std::size_t candidate,
                                const unsigned char* argument,Found&& found) noexcept {
    const auto load_pointer=[](const unsigned char* at) { return *reinterpret_cast<const unsigned char* const volatile*>(at); };
    const auto load_u32=[](const unsigned char* at) { return *reinterpret_cast<const volatile std::uint32_t*>(at); };
    OwnedWalk walk;
    if(!image || !argument) return walk;
    for(std::size_t l=0;l<layout.owned_count;++l) {
        const WatchOwnedList& list=layout.owned[l];
        if(list.candidate!=candidate) continue;
        const auto* entries=load_pointer(argument+list.list_offset);
        const std::uint32_t count=load_u32(argument+list.count_offset);
        if(!count) continue;
        if(!entries || count>owned_list_limit) { ++walk.unresolved; continue; }
        const unsigned char* registry=nullptr;
        std::uint32_t registry_count=0;
        const unsigned char* registry_entries=nullptr;
        if(list.registry_global_rva) {
            registry=load_pointer(image+list.registry_global_rva);
            registry_count=registry?load_u32(registry+list.registry_count_offset):0;
            registry_entries=registry?load_pointer(registry+list.registry_entries_offset):nullptr;
            if(!registry_entries) { walk.unresolved+=count; continue; }
        }
        for(std::uint32_t i=0;i<count;++i) {
            const unsigned char* object=nullptr;
            if(!list.registry_global_rva) object=load_pointer(entries+i*sizeof(void*));
            else {
                const std::uint32_t id=load_u32(entries+i*sizeof(std::uint32_t));
                const std::uint32_t index=id&list.index_mask;
                object=index<registry_count?load_pointer(registry_entries+index*list.registry_entry_stride+list.registry_entry_object_offset):nullptr;
                // A stale id (a freed slot reused) names another object: only the object under this very id is it.
                if(object && load_u32(object+list.object_id_offset)!=id) object=nullptr;
            }
            if(!object || load_pointer(object)!=image+list.vtable_rva) { ++walk.unresolved; continue; }
            found(object,list.object_size);
            ++walk.named;
        }
    }
    return walk;
}

// Whether any list of `candidate` exists for this build: with none, a candidate owns nothing beyond its object.
inline bool candidate_owns_lists(const CountryWriteWatchLayout& layout,std::size_t candidate) noexcept {
    for(std::size_t l=0;l<layout.owned_count;++l) if(layout.owned[l].candidate==candidate) return true;
    return false;
}
}
