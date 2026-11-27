#include "country_pieces.hpp"
#include "game_epoch.hpp"
#include "country_owned.hpp"
#include "country_safety_net.hpp"
#include "country_split.hpp"
#include "parallel_guard.hpp"
#include "parallel_pool.hpp"
#include "split_enablers.hpp"
#include "weekly_ai.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace smt {
namespace {
using KillCheck=bool(*)(const void* country);

struct Piece {
    bool enabled=false;
    CountryPiece original=nullptr;
    std::size_t candidate=0;
    std::size_t country_offset=0;
    PieceArgument second=PieceArgument::none;
    // Main thread only: the country loop calls the piece from CCountry::DailyUpdate.
    std::int64_t day=0;   // the day key of the last pass (game_epoch.hpp, M-66); 0 before the first
    std::vector<unsigned char*> ahead;
    std::unordered_set<const unsigned char*> done;
    void* second_value=nullptr;
    std::vector<const unsigned char*> named;   // run_pass's scratch: the objects today's empires' lists name
    std::atomic<std::uint64_t> passes{0}, empires{0}, skipped{0}, deferred{0}, refused{0};
};

// Written once by configure_country_pieces before the hooks are enabled, then only read (except each Piece's
// main-thread fields).
const unsigned char* image=nullptr;
WeeklyAiLayout weekly{};
CountryWriteWatchLayout watch{};
KillCheck kill_check=nullptr;
Piece pieces[split_piece_capacity];
std::size_t piece_count=0;

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

std::uint32_t main_seed(void*) {
    static const char position[]="country_pieces.cpp";
    return original_random_generator(position,0);
}

void* date_argument() noexcept {
    const auto* state=load<const unsigned char*>(image+weekly.game_state_global_rva);
    return state?const_cast<unsigned char*>(state+weekly.date_offset):nullptr;
}

void work(void* context,std::size_t index) {
    Piece& piece=*static_cast<Piece*>(context);
    piece.original(piece.ahead[index]+piece.country_offset,piece.second_value);
}

// Today's AI empires, in registry order: those the loop runs (not killed today) and no human controls.
void collect(Piece& piece) {
    piece.ahead.clear();
    piece.done.clear();
    const auto* registry=load<const unsigned char*>(image+weekly.country_registry_global_rva);
    const std::uint32_t count=registry?load<std::uint32_t>(registry+weekly.registry_count_offset):0;
    const auto* entries=registry?load<const unsigned char*>(registry+weekly.registry_entries_offset):nullptr;
    if(!entries) return;
    for(std::uint32_t i=0;i<count;++i) {
        auto* object=load<unsigned char*>(entries+i*weekly.registry_entry_stride+weekly.registry_entry_object_offset);
        if(!object || load<const unsigned char*>(object)!=image+watch.country_vtable_rva) continue;
        if(!country_is_ai(object,weekly) || kill_check(object)) continue;
        piece.ahead.push_back(object);
    }
}

// A worker writes the objects its empire's lists name (country_owned.hpp: a project, a situation), so the pass runs only
// when each object is named once, and every entry names one: two empires naming one object would write it from two
// threads, and an entry that names none sends the engine to a shared null object.
bool owned_objects_apart(Piece& piece) {
    if(!candidate_owns_lists(watch,piece.candidate)) return true;
    piece.named.clear();
    for(unsigned char* country:piece.ahead) {
        const OwnedWalk walk=for_each_owned_object(image,watch,piece.candidate,country+piece.country_offset,
            [&piece](const unsigned char* object,std::size_t) { piece.named.push_back(object); });
        if(walk.unresolved) return false;
    }
    std::sort(piece.named.begin(),piece.named.end());
    return std::adjacent_find(piece.named.begin(),piece.named.end())==piece.named.end();
}

void run_pass(Piece& piece) {
    collect(piece);
    if(piece.ahead.empty()) return;
    // Today every empire takes the engine's own path at its turn in the loop.
    if(!owned_objects_apart(piece)) { piece.ahead.clear(); piece.refused.fetch_add(1,std::memory_order_relaxed); return; }
    piece.second_value=piece.second==PieceArgument::date?date_argument():nullptr;
    if(piece.second==PieceArgument::date && !piece.second_value) { piece.ahead.clear(); return; }
    const SplitStats stats=run_country_split(piece.ahead.size(),work,&piece,main_seed,nullptr);
    for(unsigned char* country:piece.ahead) piece.done.insert(country);
    piece.passes.fetch_add(1,std::memory_order_relaxed);
    piece.empires.fetch_add(stats.countries,std::memory_order_relaxed);
    piece.deferred.fetch_add(stats.deferred_calls,std::memory_order_relaxed);
}

template<std::size_t K> void entry(void* first,void* second) {
    if(country_piece_call(K,first,second)) return;
    pieces[K].original(first,second);
}
template<std::size_t... K> std::array<void*,sizeof...(K)> entries(std::index_sequence<K...>) {
    return {reinterpret_cast<void*>(&entry<K>)...};
}
}

bool configure_country_pieces(const unsigned char* base,const WeeklyAiLayout& weekly_layout,const CountryWriteWatchLayout& watch_layout,
                              const SplitEnablersLayout& enablers,std::uint64_t enabled) noexcept {
    if(!base || enablers.piece_count>split_piece_capacity || !enablers.kill_check.size) return false;
    image=base;
    weekly=weekly_layout;
    watch=watch_layout;
    kill_check=reinterpret_cast<KillCheck>(const_cast<unsigned char*>(base+enablers.kill_check.rva));
    piece_count=enablers.piece_count;
    for(std::size_t i=0;i<piece_count;++i) {
        const SplitPiece& p=enablers.pieces[i];
        if(p.candidate>=watch.candidate_count) return false;
        pieces[i].enabled=(enabled&p.feature2)!=0;
        pieces[i].candidate=p.candidate;
        pieces[i].country_offset=watch.candidates[p.candidate].country_offset;
        pieces[i].second=p.second;
        pieces[i].day=0;
    }
    return true;
}

void* piece_entry_for(std::size_t index) noexcept {
    static const auto table=entries(std::make_index_sequence<split_piece_capacity>{});
    return index<split_piece_capacity?table[index]:nullptr;
}
CountryPiece* piece_original_slot(std::size_t index) noexcept { return index<split_piece_capacity?&pieces[index].original:nullptr; }

std::size_t piece_index(const SplitEnablersLayout& enablers,std::uint64_t feature2) noexcept {
    for(std::size_t i=0;i<enablers.piece_count;++i) if(enablers.pieces[i].feature2==feature2) return i;
    return std::numeric_limits<std::size_t>::max();
}

bool country_piece_call(std::size_t index,void* first,void* second) {
    if(index>=piece_count || !image) return false;
    Piece& piece=pieces[index];
    // A call from a worker (a piece inside another split) or from outside the country loop's thread state is the
    // engine's own.
    if(!piece.enabled || inside_country_split() || inside_guarded_run() || inside_parallel_for() || !parallel_work_allowed())
        return false;
    // The day key: another game state on the same day count runs a new pass, so `done` never holds another game's
    // countries (a load may reuse their addresses).
    const std::int64_t today=game_day_key(image,weekly);
    if(!today) return false;
    if(today!=piece.day) {
        piece.day=today;
        piece.done.clear();
        run_pass(piece);
    }
    const auto* country=static_cast<const unsigned char*>(first)-piece.country_offset;
    if(!piece.done.erase(country)) return false;
    // The second argument the loop passes must be the one the pass used.
    if(piece.second==PieceArgument::date && second!=piece.second_value) return false;
    piece.skipped.fetch_add(1,std::memory_order_relaxed);
    return true;
}

PieceCounts country_piece_counts(std::size_t index) noexcept {
    if(index>=split_piece_capacity) return {};
    const Piece& p=pieces[index];
    return {p.passes.load(std::memory_order_relaxed),p.empires.load(std::memory_order_relaxed),
            p.skipped.load(std::memory_order_relaxed),p.deferred.load(std::memory_order_relaxed),p.refused.load(std::memory_order_relaxed)};
}
}
