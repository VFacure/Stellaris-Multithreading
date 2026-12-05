#include "weekly_jobs.hpp"
#include "feature_activity.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>
#include <new>
#include <vector>

namespace smt {
DailyJobs original_daily_jobs=nullptr;
namespace {
// Written once by configure_weekly_jobs before the hook is enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout weekly{};
WeeklyJobsLayout bound{};
std::atomic<std::uint64_t> held{0},passed{0};

template<class T> T load(const unsigned char* at) noexcept { T value; std::memcpy(&value,at,sizeof value); return value; }

// One registry lookup, the layout every engine registry shares (checked per registry by the extractor): index = low 24
// bits, bound-checked against the count, then the entry's object must carry the full id.
const unsigned char* lookup(const unsigned char* registry,const WeeklyAiLayout& w,std::size_t id_offset,std::uint32_t id) noexcept {
    if(!registry) return nullptr;
    const std::uint32_t index=id&0xffffffu;
    if(index>=load<std::uint32_t>(registry+w.registry_count_offset)) return nullptr;
    const auto* entries=load<const unsigned char*>(registry+w.registry_entries_offset);
    if(!entries) return nullptr;
    const auto* object=load<const unsigned char*>(entries+index*w.registry_entry_stride+w.registry_entry_object_offset);
    if(!object || load<std::uint32_t>(object+id_offset)!=id) return nullptr;
    return object;
}
}

const unsigned char* colony_host(const unsigned char* base,const WeeklyAiLayout& w,const WeeklyJobsLayout& layout,std::uint64_t handle) noexcept {
    // The resolver's own dispatch: the handle's type is the signed low byte of its high half. -1 is invalid (the engine
    // stops there); 0 selects hosts[0]; every other type selects hosts[1].
    const auto type=static_cast<std::int8_t>(handle>>32);
    if(type==-1) return nullptr;
    const ColonyHost& host=layout.hosts[type==0?0:1];
    // Same registry layout as the country registry (registry_* fields of the weekly AI layout).
    const auto* object=lookup(load<const unsigned char*>(base+host.registry_global_rva),w,host.id_offset,
                              static_cast<std::uint32_t>(handle));
    return object?object+host.interface_offset:nullptr;
}

const unsigned char* colony_owner(const unsigned char* base,const WeeklyAiLayout& w,const WeeklyJobsLayout& jobs,std::uint32_t colony_id) {
    const auto* colony=lookup(load<const unsigned char*>(base+jobs.colony_registry_global_rva),w,jobs.colony_id_offset,colony_id);
    if(!colony) return nullptr;
    const auto* host=colony_host(base,w,jobs,load<std::uint64_t>(colony+jobs.colony_host_offset));
    if(!host) return nullptr;
    // The host's owner getter, called as the job driver calls it: (interface, scratch id) -> pointer to the owner id.
    using OwnerGetter=const std::uint32_t*(*)(const void* self,std::uint32_t* scratch);
    const auto* vtable=load<const unsigned char*>(host);
    if(!vtable) return nullptr;
    const auto getter=load<OwnerGetter>(vtable+jobs.owner_slot_offset);
    if(!getter) return nullptr;
    std::uint32_t scratch=0;
    const std::uint32_t* owner=getter(host,&scratch);
    if(!owner) return nullptr;
    return country_by_id(base,w,*owner);
}

void configure_weekly_jobs(const unsigned char* base,const WeeklyAiLayout& w,const WeeklyJobsLayout& layout) noexcept {
    weekly=w;
    bound=layout;
    image=base;
}
std::uint64_t weekly_jobs_held() noexcept { return held.load(std::memory_order_relaxed); }
std::uint64_t weekly_jobs_passed() noexcept { return passed.load(std::memory_order_relaxed); }

void daily_jobs_entry(void* manager,std::uintptr_t flag,void* date) {
    const auto* m=static_cast<const unsigned char*>(manager);
    if(!image || !m) return original_daily_jobs(manager,flag,date);
    const auto* ids=load<const std::uint32_t*>(m+bound.manager_ids_offset);
    const auto count=load<std::int32_t>(m+bound.manager_count_offset);
    if(!ids || count<=0) return original_daily_jobs(manager,flag,date);
    std::vector<std::uint32_t> kept;
    try { kept.reserve(static_cast<std::size_t>(count)); }
    catch(const std::bad_alloc&) { return original_daily_jobs(manager,flag,date); }
    for(std::int32_t i=0;i<count;++i) {
        const std::uint32_t id=ids[i];
        if(ai_cadence_skip(colony_owner(image,weekly,bound,id))) continue;
        kept.push_back(id);
    }
    const auto skipped=static_cast<std::uint64_t>(count)-kept.size();
    passed.fetch_add(kept.size(),std::memory_order_relaxed);
    if(!skipped) return original_daily_jobs(manager,flag,date);
    held.fetch_add(skipped,std::memory_order_relaxed);
    // The stand-in manager: the two fields the pass reads, nothing else.
    alignas(16) unsigned char stand_in[WeeklyJobsLayout::stand_in_size]{};
    const std::uint32_t* data=kept.data();
    const auto size=static_cast<std::int32_t>(kept.size());
    std::memcpy(stand_in+bound.manager_ids_offset,&data,sizeof data);
    std::memcpy(stand_in+bound.manager_count_offset,&size,sizeof size);
    original_daily_jobs(stand_in,flag,date);
}
}

// The activity summary's view of the counts above (feature_activity.hpp): colonies whose job pass waited for their
// owner's weekday, and those that ran it today.
namespace {
void read_jobs_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::weekly_jobs_held();
    t[1] = smt::weekly_jobs_passed();
}
smt::ActivityCounter jobs_activity{"weekly_jobs", smt::weekly_jobs,
                                   {{smt::activity_work, "colony job passes held to the weekday"},
                                    {smt::activity_declined, "ran today (the owner's day, a human's, a war kept daily)"}},
                                   &read_jobs_activity};
}
