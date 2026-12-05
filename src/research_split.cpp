#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "research_split.hpp"
#include "game_epoch.hpp"
#include "country_pieces.hpp"
#include "feature_activity.hpp"
#include "parallel_guard.hpp"
#include "research_cadence.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace smt {
ResearchDailyUpdate original_research_daily=nullptr;
namespace {
constexpr std::size_t categories=3;

// Written once by configure_research_split before the hooks are enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout weekly{};
ResearchCadenceLayout research{};
CountryWriteWatchLayout countries{};
// The piece index of Feature2::piece_research, when that feature shares this hook (country_pieces.hpp).
std::size_t research_piece=static_cast<std::size_t>(-1);

// One empire computed ahead. The array lives in pages of its own, so the engine's stores through `out` never land on a
// fenced page (a heap block could share one with a country array).
struct Ahead { unsigned char* status; std::uint32_t id; std::int64_t values[categories]; };
template<class T> struct PageArray {
    T* items=nullptr; std::size_t size=0, capacity=0;
    bool resize(std::size_t count) noexcept {
        if(count>capacity) {
            if(items) VirtualFree(items,0,MEM_RELEASE);
            const std::size_t room=count<64?64:count*2;
            items=static_cast<T*>(VirtualAlloc(nullptr,room*sizeof(T),MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
            capacity=items?room:0;
        }
        size=items?count:0;
        return items!=nullptr;
    }
};
// Main thread only: the daily update is called from CCountry::DailyUpdate.
PageArray<Ahead> ahead;
PageArray<FenceRange> fence;
// The day key of the last pass (game_epoch.hpp, an earlier change: the day and the game state); 0 before the first.
std::int64_t pass_day=0;

struct Entry { std::uint32_t id; std::int64_t values[categories]; };
// Written by the pass on the main thread, read by the modifier hook from whichever thread asks.
std::mutex guard;
std::unordered_map<const void*,Entry> values;
std::int64_t values_day=0;   // the day key the values belong to
std::atomic<std::uint64_t> served{0};
SafetyNetStats counts{};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

void compute(void*,std::size_t index) {
    Ahead& a=ahead.items[index];
    for(std::size_t c=0;c<categories;++c) original_research_modifier(a.status,&a.values[c],static_cast<std::uint8_t>(c),nullptr);
}
void keep(void*,std::size_t index) {
    const Ahead& a=ahead.items[index];
    Entry entry{a.id,{}};
    for(std::size_t c=0;c<categories;++c) entry.values[c]=a.values[c];
    std::lock_guard<std::mutex> lock(guard);
    values[a.status]=entry;
}
void compute_serially(void* context,std::size_t index) {
    compute(context,index);
    keep(context,index);
}

// True on the day the engine's research daily update computes research (ResearchCadenceLayout::research_day): once a
// month, every country the same day. On every other day the update asks the modifier nothing, so a pass would be wasted.
bool research_day(std::int32_t today) noexcept {
    return research.month_days && today>=0 && static_cast<std::uint32_t>(today)%research.month_days==research.research_day;
}

// The registry's country objects, fenced, and every AI empire, computed ahead. No empire is left out for
// research_cadence: what it kept is a month old by the research day, so it asks for every one of them.
bool collect(std::int32_t today) {
    const auto* registry=load<const unsigned char*>(image+weekly.country_registry_global_rva);
    const std::uint32_t count=registry?load<std::uint32_t>(registry+weekly.registry_count_offset):0;
    const auto* entries=registry?load<const unsigned char*>(registry+weekly.registry_entries_offset):nullptr;
    if(!entries || !count) return false;
    if(!ahead.resize(count) || !fence.resize(count+countries.global_count)) return false;
    std::size_t empires=0, fenced=0;
    for(std::uint32_t i=0;i<count;++i) {
        auto* object=load<unsigned char*>(entries+i*weekly.registry_entry_stride+weekly.registry_entry_object_offset);
        if(!object || load<const unsigned char*>(object)!=image+countries.country_vtable_rva) continue;
        fence.items[fenced++]={reinterpret_cast<std::uintptr_t>(object),reinterpret_cast<std::uintptr_t>(object)+countries.country_size};
        if(!country_is_ai(object,weekly)) continue;
        unsigned char* status=object+research.status_offset;
        // The status must be the one embedded in its country, as the modifier hook requires.
        if(load<const unsigned char*>(status+research.owner_offset)!=object) continue;
        ahead.items[empires++]={status,load<std::uint32_t>(object+weekly.country_id_offset),{}};
    }
    for(std::size_t i=0;i<countries.global_count;++i) {
        const auto& g=countries.globals[i];
        const unsigned char* at=image+g.rva;
        if(g.pointer) at=load<const unsigned char*>(at);
        if(at) fence.items[fenced++]={reinterpret_cast<std::uintptr_t>(at),reinterpret_cast<std::uintptr_t>(at)+g.size};
    }
    ahead.size=empires;
    fence.size=fenced;
    {
        std::lock_guard<std::mutex> lock(guard);
        values.clear();
        values_day=game_day_key_of(today);
    }
    return empires!=0;
}
}

void configure_research_split(const unsigned char* base,const WeeklyAiLayout& weekly_layout,const ResearchCadenceLayout& research_layout,
                              const CountryWriteWatchLayout& country_layout) noexcept {
    weekly=weekly_layout;
    research=research_layout;
    countries=country_layout;
    image=base;
}

std::uintptr_t research_daily_entry(void* status,void* b,void* c,void* d) {
    const std::int64_t key=image?game_day_key(image,weekly):0;
    const std::int32_t today=day_of_key(key);
    if(key && key!=pass_day && research_day(today) && parallel_work_allowed() && !inside_guarded_run()) {
        pass_day=key;
        try {
            if(collect(today)) {
                SafetyNetPass pass;
                pass.count=ahead.size;
                pass.work=compute;
                pass.commit=keep;
                pass.serial=compute_serially;
                pass.fence=fence.items;
                pass.fence_count=fence.size;
                const SafetyNetStats stats=run_guarded_country_split(pass);
                std::lock_guard<std::mutex> lock(guard);
                counts.passes+=stats.passes; counts.countries+=stats.countries; counts.kept+=stats.kept;
                counts.fallbacks+=stats.fallbacks; counts.violations+=stats.violations; counts.neighbour_writes+=stats.neighbour_writes;
                counts.faults+=stats.faults; counts.tainted+=stats.tainted; counts.foreign_steps+=stats.foreign_steps;
                counts.bystander_waits+=stats.bystander_waits; counts.bystander_steps+=stats.bystander_steps;
                counts.own_steps+=stats.own_steps; counts.neighbour_steps+=stats.neighbour_steps;
                counts.unfenced_passes+=stats.unfenced_passes;
                counts.protect_failures+=stats.protect_failures;
            }
        } catch(...) {
            // Out of memory while collecting: nothing computed ahead today; the serial loop asks the engine.
            std::lock_guard<std::mutex> lock(guard);
            values.clear();
        }
    }
    // The whole research daily update ran ahead today for this empire (Feature2::piece_research).
    if(research_piece!=static_cast<std::size_t>(-1) && country_piece_call(research_piece,status,b)) return 0;
    return original_research_daily(status,b,c,d);
}

void share_research_daily_hook(std::size_t piece) noexcept { research_piece=piece; }

bool research_split_value(const void* status,std::uint32_t country_id,std::int32_t today,std::uint8_t category,
                          std::int64_t* out) noexcept {
    if(!image || category>=categories) return false;
    std::lock_guard<std::mutex> lock(guard);
    if(!values_day || values_day!=game_day_key_of(today)) return false;
    const auto found=values.find(status);
    if(found==values.end() || found->second.id!=country_id) return false;
    *out=found->second.values[category];
    served.fetch_add(1,std::memory_order_relaxed);
    return true;
}

std::uint64_t research_split_served() noexcept { return served.load(std::memory_order_relaxed); }
SafetyNetStats research_split_counts() noexcept {
    std::lock_guard<std::mutex> lock(guard);
    return counts;
}

namespace {
// The activity summary (feature_activity.hpp): values handed back from the research day's pass, the passes, and the
// empires whose run reached the fence and were computed on the main thread instead.
void read_split_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    const SafetyNetStats stats=research_split_counts();
    t[0]=research_split_served();
    t[1]=stats.passes;
    t[2]=stats.fallbacks;
}
ActivityCounter split_activity{"research_split",Feature2::research_split,
                               {{activity_work,"values handed back from the research day's pass"},
                                {activity_other,"passes (one on each monthly research day)"},
                                {activity_other,"empires recomputed on the main thread (their run reached the fence)"}},
                               &read_split_activity};
}
}
