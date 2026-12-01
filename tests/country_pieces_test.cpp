// Country pieces and split enablers (Feature2::piece_*; country_pieces.hpp, split_enablers.hpp), over a model galaxy
// with the reviewed 4.6.0 layout.
//
//   country_pieces_test <build-id>
//
// A fake image places the game-state, multiplayer, country-registry, random-state and shared-null-message globals at
// their reviewed RVAs, the null message's and the ordinary message's vtables at theirs, and a jump at each reviewed
// routine the enablers call (the default constructor, operator new, the kill predicate) into a model of it. Behind the
// hooks stand models of the engine: the message build (an empire that receives no messages gets the shared null
// message), the post (slot 7, then the game state's counter and list, main thread only), the post-or-destroy wrapper, the
// generator over the fake image's state words, and the scoped-seed routine (it saves the words, zeroes them, draws,
// yields, and puts them back). The pieces are one model routine: it draws, fills a message for itself, posts messages to
// the human empire (some the post refuses), writes its own country, and records which thread ran it.
//
// The test fails unless:
//   - outside a split every hook is the engine's routine;
//   - inside a split an empire's null message is its own (never the shared one, which is never written or destroyed),
//     its post answers false, a caller destroys it exactly once through the ordinary destructor, and the shared null
//     message's destructor never runs;
//   - real posts are replayed on the main thread in country order with increasing counters, a refused one is destroyed
//     once, and nothing allocated is lost or freed twice;
//   - streams: a worker never moves the main generator, and each pass draws exactly one seed per empire from it;
//   - the scoped-seed routine draws the zero-seed sequence on every worker at once and leaves the words as it found them;
//   - over three weeks: the first call of a day runs one pass of every AI empire not killed today; each such empire's
//     piece runs once that day, ahead, and its own call returns at once; human and killed empires run in their own call
//     on the main thread; some pieces ran on workers; the date argument is the game state's date;
// - the projects piece runs its pass only on a day when the objects its empires' lists name are apart: a day
//     where two empires name one project, or a situation id the registry does not hold, runs no pass, and every
//     empire's piece runs in its own call on the main thread;
//   - a multiplayer session runs no pass.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "game_epoch.hpp"
#include "country_pieces.hpp"
#include "country_rng.hpp"
#include "country_split.hpp"
#include "parallel_guard.hpp"
#include "parallel_pool.hpp"
#include "smt_api.hpp"
#include "split_enablers.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr std::size_t page=0x1000, countries=20, killed=7;
constexpr std::size_t progress_offset=0x2000, draws_offset=0x2008, flags_offset=0x2010;   // model fields of the model country
constexpr std::uint32_t receives=1;                                  // flags: the empire receives messages
// Model message fields (inside the reviewed size).
constexpr std::size_t m_country=0x10, m_text=0x40, m_text_size=0x200, m_postable=0x300, m_counter=0x308, m_alive=0x310;
constexpr std::uint64_t alive_mark=0x5a5a5a5a5a5a5a5aull;

const smt::BuildAdapter* build=nullptr;
unsigned char* image=nullptr;
unsigned char* array=nullptr;
std::size_t stride=0;
DWORD main_thread=0;
std::vector<unsigned char> state;

unsigned char* country(std::size_t i) { return array+i*stride; }
template<class T> T& at(void* base,std::size_t offset) { return *reinterpret_cast<T*>(static_cast<unsigned char*>(base)+offset); }
std::size_t index_of(const void* c) { return (static_cast<const unsigned char*>(c)-array)/stride; }

// Bookkeeping.
std::atomic<long> allocated{0}, freed{0}, null_destroyed{0}, constructed{0};
std::mutex posted_mutex;
std::vector<std::pair<std::uint32_t,std::uint32_t>> posted;    // (country id, counter) in post order
std::uint32_t post_counter=0;
std::atomic<long> ran[countries], ran_on_main[countries], ran_on_worker{0};
std::atomic<long> bad_date{0}, scoped_bad{0};
void* expected_date=nullptr;
std::size_t piece_offset=0;

// The vtables' models.
void* model_base_dtor(void* m,std::uint32_t flags) {
    check(at<std::uint64_t>(m,m_alive)==alive_mark,"a message is destroyed once");
    at<std::uint64_t>(m,m_alive)=0;
    if(flags&1) { freed.fetch_add(1); std::free(m); }
    return m;
}
void* model_null_dtor(void* m,std::uint32_t) {
    null_destroyed.fetch_add(1);
    *reinterpret_cast<void**>(image+build->split_enablers.scratch_global_rva)=nullptr;
    return m;
}
bool model_base_may_post(void* m) { return at<std::uint8_t>(m,m_postable)!=0; }
bool model_null_may_post(void*) { return false; }
void* model_secondary_dtor(void*,std::uint32_t) { check(false,"the secondary destructor is not called through the model"); return nullptr; }

void* model_default_constructor(void* m) {
    constructed.fetch_add(1);
    at<const void*>(m,0)=image+build->split_enablers.base_vtable_rva;
    at<const void*>(m,8)=image+build->split_enablers.base_secondary_vtable_rva;
    at<std::uint32_t>(m,m_country)=0xffffffffu;
    at<std::uint64_t>(m,m_alive)=alive_mark;
    return m;
}
void* model_operator_new(std::size_t size) { allocated.fetch_add(1); return std::malloc(size); }
bool model_kill_check(const void* c) { return index_of(c)==killed; }

void* model_build(void*,void* recipient,void*,void*,std::uint64_t) {
    if(!(at<std::uint32_t>(recipient,flags_offset)&receives)) return *reinterpret_cast<void**>(image+build->split_enablers.scratch_global_rva);
    void* m=model_operator_new(build->split_enablers.message_size);
    std::memset(m,0,build->split_enablers.message_size);
    model_default_constructor(m);
    at<std::uint32_t>(m,m_country)=static_cast<std::uint32_t>(index_of(recipient));
    at<std::uint8_t>(m,m_postable)=1;
    return m;
}
using Slot7=bool(*)(void*);
bool model_post(void* m,std::uint8_t) {
    if(!(*reinterpret_cast<Slot7* const*>(m))[7](m)) return false;
    check(GetCurrentThreadId()==main_thread,"the post runs on the main thread");
    std::lock_guard<std::mutex> lock(posted_mutex);
    at<std::uint32_t>(m,m_counter)=++post_counter;
    posted.push_back({at<std::uint32_t>(m,m_text),post_counter});
    return true;
}
bool model_post_or_destroy(void* m,std::uint8_t check_duplicates) {
    if(smt::message_post_entry(m,check_duplicates)) return true;
    if(m!=*reinterpret_cast<void**>(image+build->split_enablers.scratch_global_rva) && m) {
        using Dtor=void*(*)(void*,std::uint32_t);
        (*reinterpret_cast<Dtor* const*>(m))[0](m,1);
    }
    return false;
}
std::uint32_t model_generator(const void*,std::uint32_t) {
    auto& counter=*reinterpret_cast<std::uint32_t*>(image+0x334de08);
    const std::uint32_t seed=*reinterpret_cast<std::uint32_t*>(image+0x334de0c);
    const std::uint32_t value=smt::random_value(seed,counter);
    ++counter;
    *reinterpret_cast<std::uint32_t*>(image+0x3381b78)=counter;
    return value;
}
void model_batch(const void* p,std::uint32_t line,std::uint32_t* out,std::uint32_t count) {
    for(std::uint32_t i=0;i<count;++i) out[i]=model_generator(p,line);
}
// Saves the words, zeroes them, draws through the hooked generator, yields, puts them back.
std::uintptr_t model_scoped_seed(void* out,void*,void*,void*) {
    auto* words=reinterpret_cast<std::uint32_t*>(image+0x334de08);
    const std::uint32_t saved_counter=words[0], saved_seed=words[1];
    words[0]=0; words[1]=0;
    for(std::uint32_t i=0;i<4;++i) {
        if(smt::random_generator_entry(nullptr,0)!=smt::random_value(0,i)) scoped_bad.fetch_add(1);
        SwitchToThread();
    }
    words[0]=saved_counter; words[1]=saved_seed;
    return reinterpret_cast<std::uintptr_t>(out);
}

// The piece: what an AI empire's daily piece does, through the hooks.
void model_piece(void* first,void* second) {
    unsigned char* c=static_cast<unsigned char*>(first)-piece_offset;
    const std::size_t i=index_of(c);
    ran[i].fetch_add(1);
    if(GetCurrentThreadId()==main_thread) ran_on_main[i].fetch_add(1); else ran_on_worker.fetch_add(1);
    if(second!=expected_date) bad_date.fetch_add(1);
    // Draws.
    std::uint32_t batch[3];
    smt::random_batch_entry(nullptr,0,batch,3);
    at<std::uint64_t>(c,draws_offset)+=smt::random_generator_entry(nullptr,0)+batch[0];
    // Its own message, as the engine fills one for an empire that receives none: then posted through the wrapper.
    void* own=smt::message_build_entry(nullptr,c,nullptr,nullptr,7);
    std::memset(static_cast<unsigned char*>(own)+m_text,static_cast<int>(i),m_text_size);
    smt::message_post_or_destroy_entry(own,1);
    // A second one, posted directly, with the callers' pattern: refused and not the shared one, so destroyed.
    void* direct=smt::message_build_entry(nullptr,c,nullptr,nullptr,7);
    std::memset(static_cast<unsigned char*>(direct)+m_text,static_cast<int>(i),m_text_size);
    if(!smt::message_post_entry(direct,1) && direct!=*reinterpret_cast<void**>(image+build->split_enablers.scratch_global_rva)) {
        using Dtor=void*(*)(void*,std::uint32_t);
        (*reinterpret_cast<Dtor* const*>(direct))[0](direct,1);
    }
    // Messages to the human empire: one through the wrapper, one direct (the post refuses it for every third country).
    void* real=smt::message_build_entry(nullptr,country(0),nullptr,nullptr,7);
    at<std::uint32_t>(real,m_text)=static_cast<std::uint32_t>(i);
    smt::message_post_or_destroy_entry(real,1);
    void* second_real=smt::message_build_entry(nullptr,country(0),nullptr,nullptr,7);
    at<std::uint32_t>(second_real,m_text)=static_cast<std::uint32_t>(i);
    if(i%3==0) at<std::uint8_t>(second_real,m_postable)=0;
    if(!smt::message_post_entry(second_real,1)) {
        using Dtor=void*(*)(void*,std::uint32_t);
        (*reinterpret_cast<Dtor* const*>(second_real))[0](second_real,1);
    }
    // A portrait-style scoped seed.
    smt::scoped_seed_entry(nullptr,nullptr,nullptr,nullptr);
    // Its own country.
    at<std::uint64_t>(c,progress_offset)+=1;
}

// The projects piece's model: it only records where it ran.
std::size_t projects_offset=0;
std::atomic<long> projects_ran[countries], projects_on_main[countries];
void model_projects(void* first,void*) {
    const std::size_t i=index_of(static_cast<unsigned char*>(first)-projects_offset);
    projects_ran[i].fetch_add(1);
    if(GetCurrentThreadId()==main_thread) projects_on_main[i].fetch_add(1);
}

void commit(std::uintptr_t rva,std::size_t bytes,DWORD protection=PAGE_READWRITE) {
    const std::uintptr_t low=rva&~(page-1);
    check(VirtualAlloc(image+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,protection)!=nullptr,"commit a page of the fake image");
}
// A jump at `rva` into `target`: mov rax, imm64; jmp rax.
void thunk(std::uintptr_t rva,const void* target) {
    commit(rva,12,PAGE_EXECUTE_READWRITE);
    unsigned char code[12]={0x48,0xb8,0,0,0,0,0,0,0,0,0xff,0xe0};
    std::memcpy(code+2,&target,8);
    std::memcpy(image+rva,code,sizeof(code));
    FlushInstructionCache(GetCurrentProcess(),image+rva,sizeof(code));
}
void vtable(std::uintptr_t rva,std::initializer_list<const void*> slots,std::size_t length) {
    commit(rva,length*8);
    auto* v=reinterpret_cast<const void**>(image+rva);
    std::size_t k=0;
    for(const void* s:slots) v[k++]=s;
    while(k<length) v[k++]=reinterpret_cast<const void*>(&model_secondary_dtor);
}
}

int main(int argc,char** argv) {
    check(argc==2,"usage: country_pieces_test <build-id>");
    build=smt::find_build_id(argv[1]);
    check(build && (build->features2&smt::bit(smt::Feature2::piece_research)),"the build offers the country pieces");
    const auto& w=build->weekly_ai; const auto& watch=build->country_write_watch; const auto& e=build->split_enablers;
    stride=watch.country_size;
    check(e.message_size>=m_alive+8 && flags_offset+8<=stride && e.piece_count>=1,"the reviewed layout fits the models");
    main_thread=GetCurrentThreadId();

    image=static_cast<unsigned char*>(VirtualAlloc(nullptr,build->image_size,MEM_RESERVE,PAGE_NOACCESS));
    check(image!=nullptr,"reserve the fake image");
    commit(w.game_state_global_rva,8);
    commit(build->multiplayer.global_rva,8);
    commit(w.country_registry_global_rva,8);
    commit(e.scratch_global_rva,8);
    commit(0x334de08,8);
    commit(0x3381b78,4);
    thunk(e.default_constructor.rva,reinterpret_cast<const void*>(&model_default_constructor));
    thunk(e.operator_new.rva,reinterpret_cast<const void*>(&model_operator_new));
    thunk(e.kill_check.rva,reinterpret_cast<const void*>(&model_kill_check));
    // The null message's vtables (slot 0 its destructor, slot 7 "may not post"), and the ordinary message's.
    std::vector<const void*> null_slots(e.primary_slots,reinterpret_cast<const void*>(&model_secondary_dtor));
    vtable(e.base_vtable_rva,{reinterpret_cast<const void*>(&model_base_dtor),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
                              reinterpret_cast<const void*>(&model_base_may_post)},e.primary_slots);
    vtable(e.base_secondary_vtable_rva,{nullptr,reinterpret_cast<const void*>(&model_secondary_dtor)},e.secondary_slots);
    vtable(e.null_vtable_rva,{reinterpret_cast<const void*>(&model_null_dtor),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
                              reinterpret_cast<const void*>(&model_null_may_post)},e.primary_slots);
    vtable(e.null_secondary_vtable_rva,{nullptr,reinterpret_cast<const void*>(&model_null_dtor)},e.secondary_slots);
    // The shared null message, made the way the engine's initialiser makes it.
    auto* shared=static_cast<unsigned char*>(std::malloc(e.message_size));
    std::memset(shared,0,e.message_size);
    model_default_constructor(shared);
    at<const void*>(shared,0)=image+e.null_vtable_rva;
    at<const void*>(shared,8)=image+e.null_secondary_vtable_rva;
    constructed.store(0);
    *reinterpret_cast<void**>(image+e.scratch_global_rva)=shared;
    const std::vector<unsigned char> shared_before(shared,shared+e.message_size);
    // The main generator's words.
    *reinterpret_cast<std::uint32_t*>(image+0x334de0c)=0x13579bdu;

    state.assign(w.date_offset+0x100,0);
    *reinterpret_cast<unsigned char**>(image+w.game_state_global_rva)=state.data();
    expected_date=state.data()+w.date_offset;
    array=static_cast<unsigned char*>(VirtualAlloc(nullptr,countries*stride,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(array!=nullptr,"allocate the model galaxy");
    std::vector<unsigned char> registry(0x100,0), entries(countries*w.registry_entry_stride+0x40,0);
    *reinterpret_cast<unsigned char**>(registry.data()+w.registry_entries_offset)=entries.data();
    *reinterpret_cast<std::uint32_t*>(registry.data()+w.registry_count_offset)=countries;
    *reinterpret_cast<unsigned char**>(image+w.country_registry_global_rva)=registry.data();
    // Countries 0 and 1 human (they receive messages); 7 killed today by the loop; the rest AI.
    for(std::size_t i=0;i<countries;++i) {
        *reinterpret_cast<const unsigned char**>(country(i))=image+watch.country_vtable_rva;
        at<std::uint32_t>(country(i),w.country_id_offset)=0x02000000u|static_cast<std::uint32_t>(i);
        at<std::int32_t>(country(i),w.human_players_offset)=i<2?1:0;
        // The killed empire receives messages too, so that its serial piece never fills the shared null message.
        at<std::uint32_t>(country(i),flags_offset)=(i<2 || i==killed)?receives:0;
        *reinterpret_cast<unsigned char**>(entries.data()+i*w.registry_entry_stride+w.registry_entry_object_offset)=country(i);
    }

    smt::arm_multiplayer_guard(image,build->multiplayer);
    smt::start_parallel_pool(5);
    smt::configure_weekly_ai(image,w);
    smt::original_message_build=&model_build;
    smt::original_message_post=&model_post;
    smt::original_message_post_or_destroy=&model_post_or_destroy;
    smt::original_random_generator=&model_generator;
    smt::original_random_batch=&model_batch;
    smt::original_scoped_seed=&model_scoped_seed;
    check(smt::configure_split_enablers(image,e),"the enablers copy the vtables");
    // Every piece uses the date argument in this model: the diplomacy piece's form.
    const std::size_t piece=smt::piece_index(e,smt::bit(smt::Feature2::piece_diplomacy));
    check(piece<e.piece_count && e.pieces[piece].second==smt::PieceArgument::date,"the diplomacy piece takes the date");
    const std::size_t diplomacy_offset=watch.candidates[e.pieces[piece].candidate].country_offset;
    piece_offset=diplomacy_offset;
    check(smt::configure_country_pieces(image,w,watch,e,smt::bit(smt::Feature2::piece_diplomacy)|smt::bit(smt::Feature2::piece_projects)),
          "the pieces bind");
    *smt::piece_original_slot(piece)=&model_piece;
    const auto entry=reinterpret_cast<smt::CountryPiece>(smt::piece_entry_for(piece));

    // Outside a split: the engine's own routines.
    {
        void* m=smt::message_build_entry(nullptr,country(5),nullptr,nullptr,1);
        check(m==shared,"outside a split an AI empire gets the shared null message");
        check(!smt::message_post_or_destroy_entry(m,1) && null_destroyed.load()==0,"outside a split the wrapper refuses and keeps the shared one");
        void* real=smt::message_build_entry(nullptr,country(0),nullptr,nullptr,1);
        at<std::uint32_t>(real,m_text)=99;
        check(smt::message_post_entry(real,1) && posted.size()==1 && posted[0].first==99,"outside a split a post is made at once");
        const std::uint32_t before=*reinterpret_cast<std::uint32_t*>(image+0x334de08);
        smt::random_generator_entry(nullptr,0);
        check(*reinterpret_cast<std::uint32_t*>(image+0x334de08)==before+1,"outside a split the main generator draws");
        posted.clear();
    }

    std::uint64_t worker_runs=0;
    for(std::int32_t day=200;day<221;++day) {
        *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+day*w.hours_per_day;
        for(auto& r:ran) r.store(0);
        for(auto& r:ran_on_main) r.store(0);
        ran_on_worker.store(0);
        posted.clear();
        const long alloc_before=allocated.load(), freed_before=freed.load();
        const std::uint32_t counter_before=*reinterpret_cast<std::uint32_t*>(image+0x334de08);
        const smt::PieceCounts before=smt::country_piece_counts(piece);
        // The engine's country loop: the piece's call from each country's daily update, except the killed one, which the
        // loop kills instead (here it still makes its call: the hook must run it on the engine's path).
        for(std::size_t i=0;i<countries;++i) entry(country(i)+diplomacy_offset,expected_date);
        const smt::PieceCounts after=smt::country_piece_counts(piece);
        check(after.passes==before.passes+1,"the first call of a day runs one pass");
        const std::size_t ahead=countries-2-1;
        check(after.empires-before.empires==ahead,"the pass runs every AI empire the loop does not kill");
        check(after.skipped_calls-before.skipped_calls==ahead,"each empire run ahead returns at once from its own call");
        for(std::size_t i=0;i<countries;++i) {
            check(ran[i].load()==1,"each empire's piece runs once a day");
            if(i<2 || i==killed) check(ran_on_main[i].load()==1,"human and killed empires run in their own call");
        }
        worker_runs+=ran_on_worker.load();
        // Seeds: one per empire run ahead. The human and killed empires run on the main thread and draw four numbers each
        // from the main generator (one, then a batch of three); their scoped seeds put the words back.
        check(*reinterpret_cast<std::uint32_t*>(image+0x334de08)==counter_before+ahead+3*4,
              "a pass draws one seed per empire from the main generator, and workers never draw from it");
        // Posts of the empires run ahead: the wrapper's message and, unless the post refuses it, the direct one. They are
        // replayed at the first call of the day (country 0's), before any message of its own, in country order.
        std::size_t k=0;
        for(std::size_t i=2;i<countries;++i) {
            if(i==killed) continue;
            const std::size_t expected=1+(i%3?1:0);
            for(std::size_t n=0;n<expected;++n,++k) check(k<posted.size() && posted[k].first==i,"replayed posts come first, in country order");
        }
        for(std::size_t n=1;n<posted.size();++n) check(posted[n].second>posted[n-1].second,"counters increase in post order");
        // Memory: every message allocated today is either posted (kept by the game state) or destroyed once.
        check(allocated.load()-alloc_before==static_cast<long>(countries*4),"four messages built per empire, all through operator new or the build");
        check(freed.load()-freed_before==static_cast<long>(allocated.load()-alloc_before-posted.size()),"every message not posted is freed once");
        check(null_destroyed.load()==0,"the shared null message's destructor never runs");
        check(std::memcmp(shared,shared_before.data(),e.message_size)==0,"the shared null message is never written");
        check(*reinterpret_cast<void**>(image+e.scratch_global_rva)==shared,"the shared pointer stays");
    }
    check(worker_runs>0,"some pieces ran on workers");
    check(bad_date.load()==0,"every piece got the game state's date");
    check(scoped_bad.load()==0,"the scoped seed draws the zero-seed sequence on every worker");
    check(*reinterpret_cast<std::uint32_t*>(image+0x334de0c)==0x13579bdu,"the scoped seed puts the seed back");
    const smt::SplitEnablerCounts counts=smt::split_enabler_counts();
    check(counts.own_null_messages>0 && counts.deferred_posts>0 && counts.refused_replays>0 && counts.scoped_seeds>0,
          "every enabler path ran");

    // an earlier change: a load in the middle of a day. The old game's pass ran every empire ahead, but only the first three called
    // in before the load. The new game, on the same day count with its countries at the same addresses, must run each
    // empire's piece once, and not take the old game's pass as its own.
    {
        *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+230*w.hours_per_day;
        for(std::size_t i=0;i<3;++i) entry(country(i)+diplomacy_offset,expected_date);
        smt::note_game_replaced();
        for(auto& r:ran) r.store(0);
        const smt::PieceCounts before=smt::country_piece_counts(piece);
        for(std::size_t i=0;i<countries;++i) entry(country(i)+diplomacy_offset,expected_date);
        check(smt::country_piece_counts(piece).passes==before.passes+1,"after a load the same day runs a new pass");
        for(std::size_t i=0;i<countries;++i) check(ran[i].load()==1,"after a load each empire's piece runs once in the new game");
        posted.clear();
    }

    // an earlier change: the projects piece's pass runs only when the objects its empires' lists name are apart.
    {
        const std::size_t projects=smt::piece_index(e,smt::bit(smt::Feature2::piece_projects));
        check(projects<e.piece_count,"the build offers the projects piece");
        projects_offset=watch.candidates[e.pieces[projects].candidate].country_offset;
        *smt::piece_original_slot(projects)=&model_projects;
        const auto projects_entry=reinterpret_cast<smt::CountryPiece>(smt::piece_entry_for(projects));
        const smt::WatchOwnedList* pointers=nullptr;
        const smt::WatchOwnedList* ids=nullptr;
        for(std::size_t i=0;i<watch.owned_count;++i) (watch.owned[i].registry_global_rva?ids:pointers)=&watch.owned[i];
        check(pointers && ids,"the projects candidate owns a list of pointers and a list of ids");
        // One project and one situation per empire, each in the empire's own lists; the situations in the registry.
        std::vector<unsigned char> objects(countries*(pointers->object_size+ids->object_size)+0x100,0);
        std::vector<unsigned char*> project_list(countries), registry(0x100,0), situation_entries;
        std::vector<std::uint32_t> situation_list(countries);
        situation_entries.assign(countries*ids->registry_entry_stride/sizeof(unsigned char*)+2,nullptr);
        commit(ids->registry_global_rva,8);
        *reinterpret_cast<unsigned char**>(image+ids->registry_global_rva)=reinterpret_cast<unsigned char*>(registry.data());
        *reinterpret_cast<void**>(reinterpret_cast<unsigned char*>(registry.data())+ids->registry_entries_offset)=situation_entries.data();
        *reinterpret_cast<std::uint32_t*>(reinterpret_cast<unsigned char*>(registry.data())+ids->registry_count_offset)=countries;
        for(std::size_t i=0;i<countries;++i) {
            unsigned char* project=objects.data()+i*pointers->object_size;
            unsigned char* situation=objects.data()+countries*pointers->object_size+i*ids->object_size;
            *reinterpret_cast<const unsigned char**>(project)=image+pointers->vtable_rva;
            *reinterpret_cast<const unsigned char**>(situation)=image+ids->vtable_rva;
            const std::uint32_t id=0x03000000u|static_cast<std::uint32_t>(i);
            at<std::uint32_t>(situation,ids->object_id_offset)=id;
            *reinterpret_cast<unsigned char**>(reinterpret_cast<unsigned char*>(situation_entries.data())+
                                               (id&ids->index_mask)*ids->registry_entry_stride+ids->registry_entry_object_offset)=situation;
            project_list[i]=project;
            situation_list[i]=id;
            unsigned char* argument=country(i)+projects_offset;
            at<unsigned char**>(argument,pointers->list_offset)=&project_list[i];
            at<std::uint32_t>(argument,pointers->count_offset)=1;
            at<std::uint32_t*>(argument,ids->list_offset)=&situation_list[i];
            at<std::uint32_t>(argument,ids->count_offset)=1;
        }
        // Each day: the loop's calls, then whether a pass ran and where every empire's piece ran.
        const auto run_day=[&](std::int32_t day,const char* what,bool pass) {
            *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+day*w.hours_per_day;
            for(auto& r:projects_ran) r.store(0);
            for(auto& r:projects_on_main) r.store(0);
            const smt::PieceCounts before=smt::country_piece_counts(projects);
            for(std::size_t i=0;i<countries;++i) projects_entry(country(i)+projects_offset,nullptr);
            const smt::PieceCounts after=smt::country_piece_counts(projects);
            bool once=true,on_main=true;
            for(std::size_t i=0;i<countries;++i) { once=once && projects_ran[i].load()==1; on_main=on_main && projects_on_main[i].load()==1; }
            if(pass) check(after.passes==before.passes+1 && after.refused_days==before.refused_days && once,what);
            else check(after.passes==before.passes && after.refused_days==before.refused_days+1 && once && on_main,what);
        };
        run_day(240,"the projects pass runs on a day when every empire's objects are its own",true);
        project_list[5]=project_list[6];
        run_day(241,"a day where two empires name one project runs no pass: every piece runs in its own call",false);
        project_list[5]=objects.data()+5*pointers->object_size;
        situation_list[9]=0x03000000u|static_cast<std::uint32_t>(countries+1);
        run_day(242,"a day where a situation id is not in the registry runs no pass",false);
        situation_list[9]=0x03000000u|9u;
        run_day(243,"the next day with the lists apart runs the pass again",true);
        for(std::size_t i=0;i<countries;++i) {
            at<std::uint32_t>(country(i)+projects_offset,pointers->count_offset)=0;
            at<std::uint32_t>(country(i)+projects_offset,ids->count_offset)=0;
        }
        posted.clear();
    }

    // Multiplayer: no pass at all.
    std::vector<unsigned char> session(build->multiplayer.flag_offset+0x10,0);
    session[build->multiplayer.flag_offset]=1;
    *reinterpret_cast<unsigned char**>(image+build->multiplayer.global_rva)=session.data();
    *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+300*w.hours_per_day;
    const std::uint64_t passes=smt::country_piece_counts(piece).passes;
    for(auto& r:ran_on_main) r.store(0);
    for(std::size_t i=0;i<countries;++i) entry(country(i)+diplomacy_offset,expected_date);
    check(smt::country_piece_counts(piece).passes==passes,"a multiplayer session runs no pass");
    for(std::size_t i=0;i<countries;++i) check(ran_on_main[i].load()==1,"in multiplayer every piece runs in its own call");
    std::printf("country pieces: %llu passes, %llu empires ahead, %llu own null messages, %llu deferred posts, %llu refused\n",
                static_cast<unsigned long long>(passes),static_cast<unsigned long long>(smt::country_piece_counts(piece).empires),
                static_cast<unsigned long long>(counts.own_null_messages),static_cast<unsigned long long>(counts.deferred_posts),
                static_cast<unsigned long long>(counts.refused_replays));
    return 0;
}
