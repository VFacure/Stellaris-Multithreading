#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ships_monthly.hpp"
#include "game_epoch.hpp"
#include "country_split.hpp"
#include "parallel_guard.hpp"
#include "parallel_pool.hpp"
#include "split_enablers.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <limits>
#include <mutex>
#include <unordered_set>

namespace smt {
FleetRoutine original_fleet_update=nullptr;
FleetRoutine original_fleet_navy=nullptr;
FleetRoutine original_fleet_growth=nullptr;
namespace {

// Written once by configure_ships_monthly before the hooks are enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout weekly{};
CountryWriteWatchLayout countries{};
ShipsMonthlyLayout ships{};

// The pass's fleets and fence, in pages of their own, so nothing the net or the runs write here is on a fenced page.
struct Fleet { unsigned char* object; bool pair; };
template<class T> struct PageArray {
    T* items=nullptr; std::size_t size=0, capacity=0;
    bool resize(std::size_t count) noexcept {
        if(count>capacity) {
            if(items) VirtualFree(items,0,MEM_RELEASE);
            const std::size_t room=count<256?256:count*2;
            items=static_cast<T*>(VirtualAlloc(nullptr,room*sizeof(T),MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
            capacity=items?room:0;
        }
        size=items?count:0;
        return items!=nullptr;
    }
};
// Main thread only: the monthly loop calls the hooks from CGameState::MonthlyUpdate.
PageArray<Fleet> fleets;
PageArray<FenceRange> fence;
std::int64_t pass_day=0;   // the day key of the last pass (game_epoch.hpp, M-66); 0 before the first
std::unordered_set<const void*> updated, paired;

std::mutex counts_guard;
ShipsMonthlyCounts counts{};
std::atomic<std::uint64_t> skipped{0};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

// An object of a registry of the weekly AI layout's shape, by full id; null when the id does not resolve.
const unsigned char* resolve(std::uintptr_t registry_rva,std::uint32_t id,std::size_t id_offset) noexcept {
    const auto* registry=load<const unsigned char*>(image+registry_rva);
    if(!registry) return nullptr;
    const std::uint32_t index=id&0xffffffu;
    if(index>=load<std::uint32_t>(registry+weekly.registry_count_offset)) return nullptr;
    const auto* entries=load<const unsigned char*>(registry+weekly.registry_entries_offset);
    const auto* object=entries?load<const unsigned char*>(entries+index*weekly.registry_entry_stride+weekly.registry_entry_object_offset):nullptr;
    return object && load<std::uint32_t>(object+id_offset)==id?object:nullptr;
}

// The loop's own test for the pair: the owner's type has the flag (an unknown owner reads the null country).
bool wants_pair(const unsigned char* fleet) noexcept {
    const auto* owner=resolve(weekly.country_registry_global_rva,load<std::uint32_t>(fleet+ships.owner_offset),weekly.country_id_offset);
    if(!owner) owner=load<const unsigned char*>(image+ships.null_country_global_rva);
    const auto* type=owner?load<const unsigned char*>(owner+ships.country_type_offset):nullptr;
    return type && (load<std::uint8_t>(type+ships.type_flag_offset)&ships.type_flag_mask)!=0;
}

std::uint32_t main_seed(void*) {
    static const char position[]="ships_monthly.cpp";
    return original_random_generator(position,0);
}

void run(void*,std::size_t index) {
    const Fleet& f=fleets.items[index];
    original_fleet_update(f.object);
    if(!f.pair) return;
    original_fleet_navy(f.object);
    original_fleet_growth(f.object);
}

// The fleets of the game state's id array that resolve to a CFleet, each fenced as its run's own; then every country
// object and the watched globals, fenced for every run.
bool collect() {
    const auto* state=load<const unsigned char*>(image+weekly.game_state_global_rva);
    if(!state) return false;
    const auto* ids=load<const std::uint32_t*>(state+ships.fleet_ids_offset);
    const std::int32_t id_count=load<std::int32_t>(state+ships.fleet_count_offset);
    const auto* registry=load<const unsigned char*>(image+weekly.country_registry_global_rva);
    const std::uint32_t country_count=registry?load<std::uint32_t>(registry+weekly.registry_count_offset):0;
    const auto* country_entries=registry?load<const unsigned char*>(registry+weekly.registry_entries_offset):nullptr;
    if(!ids || id_count<=0) return false;
    const std::size_t count=static_cast<std::size_t>(id_count);
    if(!fleets.resize(count) || !fence.resize(count+country_count+countries.global_count)) return false;
    std::size_t found=0, fenced=0;
    for(std::size_t i=0;i<count;++i) {
        auto* object=const_cast<unsigned char*>(resolve(ships.fleet_registry_global_rva,ids[i],ships.fleet_id_offset));
        if(!object || load<const unsigned char*>(object)!=image+ships.fleet_vtable_rva) continue;
        fleets.items[found]={object,wants_pair(object)};
        const auto begin=reinterpret_cast<std::uintptr_t>(object);
        fence.items[fenced++]={begin,begin+ships.fleet_size,found};
        ++found;
    }
    for(std::uint32_t i=0;country_entries && i<country_count;++i) {
        auto* object=load<unsigned char*>(country_entries+i*weekly.registry_entry_stride+weekly.registry_entry_object_offset);
        if(!object || load<const unsigned char*>(object)!=image+countries.country_vtable_rva) continue;
        fence.items[fenced++]={reinterpret_cast<std::uintptr_t>(object),reinterpret_cast<std::uintptr_t>(object)+countries.country_size,no_owner};
    }
    for(std::size_t i=0;i<countries.global_count;++i) {
        const auto& g=countries.globals[i];
        const unsigned char* at=image+g.rva;
        if(g.pointer) at=load<const unsigned char*>(at);
        if(at) fence.items[fenced++]={reinterpret_cast<std::uintptr_t>(at),reinterpret_cast<std::uintptr_t>(at)+g.size,no_owner};
    }
    fleets.size=found;
    fence.size=fenced;
    return found!=0;
}

void run_pass() {
    updated.clear();
    paired.clear();
    if(!collect()) return;
    SafetyNetPass pass;
    pass.count=fleets.size;
    pass.work=run;
    pass.serial=run;
    pass.fence=fence.items;
    pass.fence_count=fence.size;
    if(original_random_generator) pass.seed=main_seed;
    const SafetyNetStats stats=run_guarded_country_split(pass);
    for(std::size_t i=0;i<fleets.size;++i) {
        updated.insert(fleets.items[i].object);
        if(fleets.items[i].pair) paired.insert(fleets.items[i].object);
    }
    std::lock_guard<std::mutex> lock(counts_guard);
    SafetyNetStats& n=counts.net;
    n.passes+=stats.passes; n.countries+=stats.countries; n.kept+=stats.kept; n.fallbacks+=stats.fallbacks;
    n.violations+=stats.violations; n.neighbour_writes+=stats.neighbour_writes; n.own_steps+=stats.own_steps;
    n.neighbour_steps+=stats.neighbour_steps; n.faults+=stats.faults; n.tainted+=stats.tainted;
    n.foreign_steps+=stats.foreign_steps; n.bystander_waits+=stats.bystander_waits; n.bystander_steps+=stats.bystander_steps;
    n.unfenced_passes+=stats.unfenced_passes; n.protect_failures+=stats.protect_failures; n.deferred_calls+=stats.deferred_calls;
    counts.fleets+=fleets.size;
}

// The loop's thread, outside any split: the calls this feature may answer.
bool on_loop() noexcept {
    return image && !inside_country_split() && !inside_guarded_run() && !inside_parallel_for() && parallel_work_allowed();
}
bool ran_ahead(std::unordered_set<const void*>& done,const void* fleet) noexcept {
    if(!done.erase(fleet)) return false;
    skipped.fetch_add(1,std::memory_order_relaxed);
    return true;
}
}

void configure_ships_monthly(const unsigned char* base,const WeeklyAiLayout& weekly_layout,const CountryWriteWatchLayout& country_layout,
                             const ShipsMonthlyLayout& ships_layout) noexcept {
    weekly=weekly_layout;
    countries=country_layout;
    ships=ships_layout;
    pass_day=0;
    image=base;
}

void fleet_update_entry(void* fleet) {
    if(on_loop()) {
        // The day key: another game state on the same day count runs a new pass, so `updated` never holds another
        // game's fleets (a load may reuse their addresses).
        const std::int64_t today=game_day_key(image,weekly);
        if(today && today!=pass_day) {
            pass_day=today;
            try { run_pass(); } catch(...) { updated.clear(); paired.clear(); }
        }
        if(today && ran_ahead(updated,fleet)) return;
    }
    original_fleet_update(fleet);
}
void fleet_navy_entry(void* fleet) {
    // The pair ran ahead as one: the navy call keeps the fleet marked for the growth call after it.
    if(on_loop() && paired.count(fleet)) { skipped.fetch_add(1,std::memory_order_relaxed); return; }
    original_fleet_navy(fleet);
}
void fleet_growth_entry(void* fleet) {
    if(on_loop() && ran_ahead(paired,fleet)) return;
    original_fleet_growth(fleet);
}

ShipsMonthlyCounts ships_monthly_counts() noexcept {
    std::lock_guard<std::mutex> lock(counts_guard);
    ShipsMonthlyCounts now=counts;
    now.skipped_calls=skipped.load(std::memory_order_relaxed);
    return now;
}
}
