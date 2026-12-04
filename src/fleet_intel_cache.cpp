#include "fleet_intel_cache.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace smt {
IntelLookup original_intel_lookup=nullptr;
IntelSearch original_intel_searches[max_intel_searches]{};

namespace {
// Entry strides, fixed by the reviewed instruction shape (tools/fleet_intel_cache.py).
constexpr std::size_t relation_stride=0x70, system_stride=0x28, sub_stride=0x18, db_entry_stride=16, db_entry_object=8;
// Written once by configure_fleet_intel_cache, before any hook is enabled; read-only afterwards.
FleetIntelLayout layout_in_use{};
FleetIntelWorld world{};
std::atomic<std::uint64_t> cached{0},searches{0};

template<class T> T at(const unsigned char* object, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value,object+offset,sizeof(value));
    return value;
}

struct CountryCache {
    unsigned char* country=nullptr;
    std::unordered_map<std::uint32_t,bool> shared;          // owner id -> the relation's shared-intel verdict
    int own=-1;                                             // -1 not asked yet, 0 no intel of its own, 1 has some
    bool systems_built=false;
    std::unordered_map<std::int32_t,std::int32_t> systems;  // system id -> its value
};
thread_local int depth=0;
thread_local std::vector<CountryCache> caches;
thread_local std::size_t used=0;

CountryCache& cache_for(unsigned char* country) {
    for(std::size_t i=0;i<used;++i) if(caches[i].country==country) return caches[i];
    if(used==caches.size()) caches.emplace_back();
    CountryCache& cache=caches[used++];
    cache.country=country;
    cache.shared.clear();
    cache.own=-1;
    cache.systems_built=false;
    cache.systems.clear();
    return cache;
}

bool shared_intel(unsigned char* country, std::uint32_t owner) {
    const auto& l=layout_in_use;
    unsigned char* relation;
    if(owner==at<std::uint32_t>(at<unsigned char*>(country,l.self_object),l.self_id)) relation=world.self_relation;
    else {
        relation=*world.default_relation;
        unsigned char* entry=at<unsigned char*>(country,l.relations_data);
        const auto count=at<std::int32_t>(country,l.relations_count);
        for(std::int32_t i=0;i<count;++i,entry+=relation_stride)
            if(at<std::uint32_t>(entry,0)==owner) { relation=entry+l.relation_object; break; }
    }
    using Check=bool (*)(unsigned char*);
    const auto check=at<Check>(at<unsigned char*>(relation,0),l.relation_check_slot);
    return check(relation) && ((at<std::uint32_t>(relation,l.relation_flags)>>l.shared_bit)&1u);
}

std::uint64_t owner_intel(std::int32_t system, std::uint32_t owner) {
    const auto& l=layout_in_use;
    unsigned char* found=nullptr;
    if(unsigned char* db=*world.country_db) {
        const std::uint32_t index=owner&0xffffff;
        if(index<at<std::uint32_t>(db,l.db_count)) {
            unsigned char* object=at<unsigned char*>(at<unsigned char*>(db,l.db_entries),index*db_entry_stride+db_entry_object);
            if(object && at<std::uint32_t>(object,l.country_id)==owner) found=object;
        }
    }
    if(!found) found=*world.null_country;
    return world.hash_find(found+l.owner_intel,system);
}

std::uint64_t cached_lookup(unsigned char* country, std::int32_t system, std::uint32_t owner) {
    const auto& l=layout_in_use;
    CountryCache& cache=cache_for(country);
    auto known=cache.shared.find(owner);
    const bool shared=known!=cache.shared.end()?known->second:cache.shared.emplace(owner,shared_intel(country,owner)).first->second;
    if(shared) return owner_intel(system,owner);  // the engine's own hash lookup, its full return value
    if(cache.own<0) cache.own=at<std::int32_t>(country,l.no_own_intel)==0 && !world.own_intel_expired(country);
    if(!cache.own) return 0;
    if(!cache.systems_built) {
        unsigned char* entry=at<unsigned char*>(country,l.systems_data);
        const auto count=at<std::int32_t>(country,l.systems_count);
        cache.systems.reserve(count>0?static_cast<std::size_t>(count):0);
        for(std::int32_t i=0;i<count;++i,entry+=system_stride) {
            const auto key=at<std::int32_t>(entry,l.system_key);
            if(cache.systems.count(key)) continue;  // the engine's scan stops at the first entry of a system
            std::int32_t best=0;
            const unsigned char* sub=at<unsigned char*>(entry,l.subs_data);
            const auto subs=at<std::int32_t>(entry,l.subs_count);
            for(std::int32_t j=0;j<subs;++j,sub+=sub_stride) {
                const auto value=at<std::int32_t>(sub,l.sub_value);
                if(best<value) best=value;
            }
            cache.systems.emplace(key,best);
        }
        cache.systems_built=true;
    }
    const auto found=cache.systems.find(system);
    return found==cache.systems.end()?0:static_cast<std::uint32_t>(found->second);
}

// One search on this thread. The caches live until the outermost search returns.
struct SearchScope {
    SearchScope() { ++depth; searches.fetch_add(1,std::memory_order_relaxed); }
    ~SearchScope() { if(--depth==0) used=0; }
};
template<std::size_t I> std::uint64_t search_entry(void* a, void* b, void* c, void* d, void* e, void* f) {
    SearchScope scope;
    return original_intel_searches[I](a,b,c,d,e,f);
}
}

const IntelSearch intel_search_entries[max_intel_searches]={&search_entry<0>,&search_entry<1>};

std::uint64_t intel_lookup_entry(unsigned char* country, std::int32_t system, std::uint32_t owner) {
    if(!depth) return original_intel_lookup(country,system,owner);
    cached.fetch_add(1,std::memory_order_relaxed);
    return cached_lookup(country,system,owner);
}

FleetIntelWorld fleet_intel_world(unsigned char* base, const FleetIntelLayout& l) noexcept {
    return {base+l.self_relation_rva,reinterpret_cast<unsigned char* const*>(base+l.default_relation_rva),
            reinterpret_cast<unsigned char* const*>(base+l.country_db_rva),reinterpret_cast<unsigned char* const*>(base+l.null_country_rva),
            reinterpret_cast<IntelHashFind>(base+l.hash_find_rva),reinterpret_cast<IntelCountryCheck>(base+l.own_intel_expired_rva)};
}

bool fleet_intel_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& l=build.fleet_intel_cache;
    if(!l.lookup.size || !l.search_count || l.search_count>max_intel_searches ||
       !expected_code(base+l.lookup.rva,l.lookup.size,l.lookup.sha256)) return false;
    for(std::size_t i=0;i<l.search_count;++i)
        if(!expected_code(base+l.searches[i].rva,l.searches[i].size,l.searches[i].sha256)) return false;
    return true;
}

void configure_fleet_intel_cache(const FleetIntelLayout& layout, const FleetIntelWorld& bound) noexcept {
    layout_in_use=layout;
    world=bound;
}

std::uint64_t fleet_intel_cached_answers() noexcept { return cached.load(std::memory_order_relaxed); }
std::uint64_t fleet_intel_searches() noexcept { return searches.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_intel_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::fleet_intel_cached_answers();
    t[1] = smt::fleet_intel_searches();
}
smt::ActivityCounter intel_activity{"fleet_intel_cache", smt::fleet_intel_cache,
                                    {{smt::activity_work, "intel lookups answered from the tables"},
                                     {smt::activity_other, "fleet automation searches"}},
                                    &read_intel_activity};
}
