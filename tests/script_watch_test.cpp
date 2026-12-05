// The script watch (script_watch.hpp, script_watch_mods.hpp) on synthetic events: per-event runs and self time, the
// report every N game days ranked by time and by runs with each event's mod (and ids only, said so, while the mod names
// are still being read), a load resetting the window, the detour's overhead; and the mod index on fixtures (load order,
// same-path replacement, read order, relative paths, missing and zip mods) and on profiler/'s own fixture mods, where it
// must name the same owners profiler/tests expects. The game is not launched; the engine routines' facts are proven by
// tools/script_watch.py on each build.
//
//   script_watch_test.exe <scratch folder> <profiler/tests/fixtures/mods>
#include "game_epoch.hpp"
#include "script_watch.hpp"
#include "script_watch_mods.hpp"
#include "script_sampler.hpp"
#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

static std::string stage = "start";
static void check(bool ok, const std::string& message) {
    if (ok) return;
    std::printf("FAIL (%s): %s\n", stage.c_str(), message.c_str());
    std::exit(1);
}

// ---- A stand-in engine: events laid out as the engine's, its two routines --------------------------------------------
// The event's id is the engine's own string type at event+0x10: a 4-byte kind, then an MSVC std::string 0x10 in, so the
// characters' string is at event+0x20. The run routine's `this` is the event's second table pointer, at event+0x78.
struct Name {   // MSVC std::string: inline buffer (or heap pointer), size at +0x10, capacity at +0x18
    union { char inline_text[16]; char* heap; };
    std::uint64_t size, capacity;
};
static_assert(sizeof(Name) == 0x20);
struct Event {
    char before[0x10];
    std::uint32_t kind;   // event+0x10: the engine string's kind; the trigger hands this holder to the profiler
    char pad[0xc];
    Name name;            // event+0x20: the id as an MSVC std::string (the trigger routine's this is the event)
    char middle[0x78 - 0x40];
    char run_this[8];     // event+0x78: the run routine's this; the name is at this-0x58
    std::uint32_t work;   // stand-in cost of one run, in spin iterations
    Event* child;         // an event this one starts from its run (a chain)
};
static Event make_event(const char* id, std::uint32_t work, Event* child = nullptr) {
    Event e{};
    const std::size_t n = std::strlen(id);
    if (n < 16) {
        std::memcpy(e.name.inline_text, id, n);
        e.name.capacity = 15;
    } else {
        e.name.heap = new char[n + 1];
        std::memcpy(e.name.heap, id, n + 1);
        e.name.capacity = n;
    }
    e.name.size = n;
    e.work = work;
    e.child = child;
    return e;
}
static volatile std::uint64_t sink_value;
static void spin(std::uint32_t n) {
    std::uint64_t x = 1;
    for (std::uint32_t i = 0; i < n; ++i) x = x * 6364136223846793005ull + 1442695040888963407ull;
    sink_value = x;
}
static std::uintptr_t engine_trigger(void* event, void*, void*, void*) {
    spin(static_cast<Event*>(event)->work / 4);
    return 1;
}
static std::uintptr_t engine_run(void* run_this, void* scope, void* r8, void*) {
    Event* e = reinterpret_cast<Event*>(static_cast<char*>(run_this) - 0x78);
    spin(e->work);
    if (e->child) smt::event_run_entry(e->child->run_this, scope, r8, nullptr);   // started from inside: not double counted
    return 0x1234;
}

// ---- The world: days, the log, the mods ---------------------------------------------------------------------------
static std::int32_t today = 100;
static std::int32_t epoch_bump = 0;
static std::vector<std::string> lines;
static std::int64_t test_day_key(void*) { return smt::game_day_key_of(today) + (static_cast<std::int64_t>(epoch_bump) << 32); }
static void capture(const char* line) { lines.emplace_back(line); }
static bool test_mod_of(const char* id, std::string& mod, std::string& workshop) {
    if (std::strncmp(id, "giga_", 5) == 0) { mod = "Gigastructural Engineering & More (4.6)"; workshop = "1121692237"; return true; }
    if (std::strncmp(id, "acot_", 5) == 0) { mod = "Ancient Cache of Technologies"; workshop = "1419304439"; return true; }
    return false;
}
// Who defines a scripted trigger or an on_action (the sampled section's rows).
static bool test_object_mod_of(const char* kind, const char* name, std::string& mod, std::string& workshop) {
    if (!std::strcmp(kind, "scripted_trigger") && std::strncmp(name, "giga_", 5) == 0) {
        mod = "Gigastructural Engineering & More (4.6)"; workshop = "1121692237"; return true;
    }
    if (!std::strcmp(kind, "on_action") && !std::strcmp(name, "on_monthly_pulse_country")) {
        mod = "Stellaris (base game), Ancient Cache of Technologies"; workshop.clear(); return true;
    }
    return false;
}
static bool names_ready = true;
static bool test_mods_ready() { return names_ready; }
static void configure(std::uint32_t top = 5, std::uint32_t every_days = 30, bool name_mods = true) {
    smt::ScriptWatchSettings s;
    s.top = top;
    s.every_days = every_days;
    smt::ScriptWatchWorld w{};
    w.day_key = &test_day_key;
    w.sink = &capture;
    w.trigger_name_offset = 0x20;
    w.run_name_offset = -0x58;
    w.mod_of = name_mods ? &test_mod_of : nullptr;
    w.scripted_trigger_name_offset = 0x50;   // a scripted trigger call site: its name's string (engine string at +0x40)
    w.on_action_name_offset = 0x20;          // an on_action: its id's string, as an event's
    w.object_mod_of = name_mods ? &test_object_mod_of : nullptr;
    w.mods_ready = &test_mods_ready;
    smt::original_event_trigger = &engine_trigger;
    smt::original_event_run = &engine_run;
    smt::configure_script_watch(s, w);
    lines.clear();
}
static bool has(const std::string& needle, std::size_t* where = nullptr) {
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i].find(needle) != std::string::npos) { if (where) *where = i; return true; }
    return false;
}

static void watch_tests() {
    stage = "names";
    Event shortname = make_event("pirate.48", 10), longname = make_event("giga_mega_structure_check.8000", 10);
    check(smt::script_watch_event_name(&shortname.name) == "pirate.48", "an inline (short) event id reads back");
    check(smt::script_watch_event_name(&longname.name) == "giga_mega_structure_check.8000", "a heap (long) event id reads back");
    Name garbage{};
    garbage.size = 5000;
    check(smt::script_watch_event_name(&garbage).empty(), "a name object that does not look like a string reads as empty");

    stage = "counts and self time";
    configure();
    Event cheap_many = make_event("acot_orbital_defense_events.1", 20);   // runs often, cheap
    Event costly = make_event("giga_tradition.1", 4000000);               // runs rarely, costly
    Event child = make_event("pirate.48", 1000000);
    Event parent = make_event("emo.7", 100, &child);                      // starts child from its run
    check(smt::event_trigger_entry(&cheap_many, nullptr, nullptr, nullptr) == 1, "the trigger's answer passes through");
    check(smt::event_run_entry(cheap_many.run_this, nullptr, nullptr, nullptr) == 0x1234, "the run's result passes through");
    auto t = smt::script_watch_totals();
    check(t.events == 1 && t.trigger_runs == 1 && t.run_runs == 1, "one event, one trigger check, one run counted");

    stage = "a report window";
    configure();
    today = 100;
    smt::script_watch_tick();                     // opens the window at day 100
    for (int day = 100; day < 130; ++day) {
        today = day;
        for (int i = 0; i < 200; ++i) {           // 200 trigger checks and runs a day
            smt::event_trigger_entry(&cheap_many, nullptr, nullptr, nullptr);
            smt::event_run_entry(cheap_many.run_this, nullptr, nullptr, nullptr);
        }
        smt::event_run_entry(costly.run_this, nullptr, nullptr, nullptr);   // once a day, costly
        smt::event_run_entry(parent.run_this, nullptr, nullptr, nullptr);   // once a day, with a costly child
        smt::script_watch_tick();
    }
    check(lines.empty(), "no report before the window is complete");
    today = 130;
    smt::script_watch_tick();
    check(!lines.empty() && lines[0].find("game days 100-129 (30 days)") != std::string::npos, "the report covers days 100-129");
    std::size_t time_at = 0, runs_at = 0, first_by_time = 0, first_by_runs = 0;
    check(has("by time per day", &time_at) && has("by runs per day", &runs_at) && time_at < runs_at, "both lists, time first");
    first_by_time = time_at + 1;
    first_by_runs = runs_at + 1;
    check(lines[first_by_time].find("giga_tradition.1") != std::string::npos, "the costly event leads by time: " + lines[first_by_time]);
    check(lines[first_by_time].find("Gigastructural Engineering & More (4.6) [1121692237]") != std::string::npos,
          "its mod and Workshop id are named");
    check(lines[first_by_runs].find("acot_orbital_defense_events.1") != std::string::npos &&
              lines[first_by_runs].find("400 runs/day") != std::string::npos,
          "the frequent event leads by runs, 200 trigger checks + 200 runs a day: " + lines[first_by_runs]);
    check(has("(mod not known)"), "an event whose mod is unknown says so");
    // Self time: the parent's own work is small, its child's large; the parent must rank below the child by time.
    std::size_t parent_at = 0, child_at = 0;
    for (std::size_t i = first_by_time; i < runs_at; ++i) {
        if (lines[i].find("emo.7") != std::string::npos) parent_at = i;
        if (lines[i].find("pirate.48") != std::string::npos) child_at = i;
    }
    check(child_at && parent_at && child_at < parent_at, "a chain's time is its child's, not counted again in the parent");
    check(smt::script_watch_totals().reports == 1, "one report");
    check(!has("still being read"), "with the mod names ready, no note that they are not");

    stage = "a report before the mod names are ready";
    names_ready = false;
    configure();
    today = 200;
    smt::script_watch_tick();
    for (int day = 200; day < 230; ++day) {
        today = day;
        smt::event_run_entry(costly.run_this, nullptr, nullptr, nullptr);
        smt::script_watch_tick();
    }
    today = 230;
    smt::script_watch_tick();
    names_ready = true;
    check(lines.size() >= 2 && lines[1].find("the mod names are still being read") != std::string::npos,
          "the report says the names come in the next one");
    check(has("giga_tradition.1") && !has("Gigastructural") && !has("(mod not known)"), "the rows carry ids only");

    stage = "the next window and a load";
    lines.clear();
    for (int day = 130; day < 140; ++day) {
        today = day;
        smt::event_run_entry(costly.run_this, nullptr, nullptr, nullptr);
        smt::script_watch_tick();
    }
    epoch_bump = 1;                               // a load or a new game
    today = 5;
    smt::script_watch_tick();
    today = 34;
    smt::script_watch_tick();
    check(lines.empty(), "a load restarts the window: nothing from before it is reported, and no report before 30 days");
    today = 35;
    smt::script_watch_tick();
    check(!lines.empty() && lines[0].find("game days 5-34") != std::string::npos, "the window after the load reports from its start");
    epoch_bump = 0;

    stage = "overhead";
    configure();
    Event bare = make_event("bench.1", 0);
    constexpr int calls = 2000000;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i) engine_trigger(&bare, nullptr, nullptr, nullptr);
    auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i) smt::event_trigger_entry(&bare, nullptr, nullptr, nullptr);
    auto t2 = std::chrono::steady_clock::now();
    const double direct = std::chrono::duration<double, std::nano>(t1 - t0).count() / calls;
    const double watched = std::chrono::duration<double, std::nano>(t2 - t1).count() / calls;
    std::printf("overhead: %.1f ns per event call (direct %.1f ns, watched %.1f ns)\n", watched - direct, direct, watched);
    check(watched - direct < 150, "the watch adds well under a microsecond per event call");
}

namespace fs = std::filesystem;
static void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

static void index_tests(const fs::path& scratch, const fs::path& profiler_mods) {
    stage = "the sampled section";
    {
        // Stand-ins laid out as the engine's: a call site with its name at +0x50, an on_action with its id at +0x20.
        const auto named = [](Name& n, const char* id) {
            const std::size_t len = std::strlen(id);
            if (len < 16) { std::memcpy(n.inline_text, id, len); n.capacity = 15; }
            else { n.heap = new char[len + 1]; std::memcpy(n.heap, id, len + 1); n.capacity = len; }
            n.size = len;
        };
        struct CallSite { char before[0x50]; Name name; } site{};
        struct OnAction { char before[0x20]; Name name; } pulse{};
        named(site.name, "giga_is_megastructure_ok");
        named(pulse.name, "on_monthly_pulse_country");
        configure();
        check(smt::script_sampler_counts_only(), "the sampler's counts");
        smt::script_sampler_watch(&smt::script_mark_slot());
        smt::script_marks_on.store(true);
        today = 200;
        smt::script_watch_tick();                        // opens the window at day 200
        for (int day = 200; day < 230; ++day) {
            today = day;
            { smt::ScriptMarkScope m(&site, smt::ScriptKind::scripted_trigger);
              smt::script_sampler_tick(); smt::script_sampler_tick(); smt::script_sampler_tick(); }
            { smt::ScriptMarkScope m(&pulse, smt::ScriptKind::on_action); smt::script_sampler_tick(); }
            smt::script_sampler_tick();                  // outside every object
            smt::script_watch_tick();
        }
        today = 230;
        smt::script_watch_tick();
        smt::script_marks_on.store(false);
        std::size_t at = 0;
        check(has("sampled main thread", &at), "the sampled section is written");
        check(lines[at].find("scripted triggers 3.0") != std::string::npos && lines[at].find("on_actions 1.0") != std::string::npos &&
                  lines[at].find("1.0 ms a day outside") != std::string::npos,
              "its summary: 3 ms a day in the scripted trigger, 1 in the on_action, 1 outside: " + lines[at]);
        check(at + 2 < lines.size() && lines[at + 1].find("scripted trigger") != std::string::npos &&
                  lines[at + 1].find("giga_is_megastructure_ok") != std::string::npos &&
                  lines[at + 1].find("3.00 ms/day sampled") != std::string::npos &&
                  lines[at + 1].find("Gigastructural Engineering & More (4.6) [1121692237]") != std::string::npos,
              "the scripted trigger leads, named, with its mod: " + lines[at + 1]);
        check(lines[at + 2].find("on_monthly_pulse_country") != std::string::npos &&
                  lines[at + 2].find("1.00 ms/day sampled") != std::string::npos &&
                  lines[at + 2].find("Stellaris (base game), Ancient Cache of Technologies") != std::string::npos,
              "the on_action follows, with every mod that adds to it: " + lines[at + 2]);
    }

    stage = "a marked object whose memory turns unreadable under the report";
    {
        // The report names a marked object long after the mark, when the game may have freed it and the heap given its
        // page back, at any moment. Here another thread flips the object's pages between readable and no access while a
        // report a day names it: a check before a plain read is overtaken within a few hundred reports and faults.
        SYSTEM_INFO system{};
        GetSystemInfo(&system);
        const std::size_t page = system.dwPageSize;
        auto* block = static_cast<char*>(VirtualAlloc(nullptr, 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        check(block != nullptr, "two pages for the stand-in");
        struct OnAction { char before[0x20]; Name name; };
        auto* pulse = reinterpret_cast<OnAction*>(block + page - sizeof(OnAction));   // its name ends the first page
        char* text = block + page;                                                    // its characters start the second
        const char id[] = "on_flipping_page_pulse_country";
        std::memcpy(text, id, sizeof id);
        pulse->name.heap = text;
        pulse->name.size = sizeof id - 1;
        pulse->name.capacity = sizeof id - 1;
        configure(5, 1);
        check(smt::script_sampler_counts_only(), "the sampler's counts");
        smt::script_sampler_watch(&smt::script_mark_slot());
        smt::script_marks_on.store(true);
        std::atomic<bool> done{false};
        std::atomic<std::uint64_t> flips{0};
        std::thread flipper([&] {
            DWORD old = 0;
            for (bool open = false; !done.load(std::memory_order_relaxed); open = !open) {
                VirtualProtect(block, 2 * page, open ? PAGE_READWRITE : PAGE_NOACCESS, &old);
                flips.fetch_add(1, std::memory_order_relaxed);
            }
            VirtualProtect(block, 2 * page, PAGE_READWRITE, &old);
        });
        constexpr int days = 3000;
        today = 1000;
        smt::script_watch_tick();
        for (int day = 1001; day <= 1000 + days; ++day) {
            { smt::ScriptMarkScope m(pulse, smt::ScriptKind::on_action); smt::script_sampler_tick(); }
            today = day;
            smt::script_watch_tick();
        }
        done = true;
        flipper.join();
        smt::script_marks_on.store(false);
        std::size_t reports = 0, named = 0, unnamed = 0;
        for (const std::string& line : lines) {
            if (line.find("sampled main thread") != std::string::npos) ++reports;
            if (line.find("on_flipping_page_pulse_country") != std::string::npos) ++named;
            if (line.find("on_action") != std::string::npos && line.find("(unnamed)") != std::string::npos) ++unnamed;
        }
        check(reports >= days - 1, "a report a day, each with the sampled section: " + std::to_string(reports));
        check(named > 0 && unnamed > 0,
              "the pages flipped under the reads (" + std::to_string(flips.load()) + " flips): named " +
                  std::to_string(named) + " times while readable, unnamed " + std::to_string(unnamed) + " times while not");
        VirtualFree(block, 0, MEM_RELEASE);
    }

    stage = "event ids, descriptors and the mod list";
    const auto ids = smt::event_ids_in("\xEF\xBB\xBFnamespace = alpha\n# id = commented.1\ncountry_event = {\n  id = Alpha.1\n"
                                       "  option = { id = nested }\n}\nplanet_event = { id = \"alpha.2\" desc = \"x { y\" }\n"
                                       "@var = 3\nscripted = { id = not_an_event }\n");
    check(ids.size() == 2 && ids[0] == "alpha.1" && ids[1] == "alpha.2",
          "ids at depth 1 of an *event block only, lower case, a BOM, quotes and comments handled");
    const auto fields = smt::read_mod_descriptor("version=\"1\"\ntags={\n\t\"Gameplay\"\n}\nname=\"My Mod\"\npath=\"mod/my\"\n"
                                                 "remote_file_id=\"42\"\nname=\"Second name\"");
    check(fields.at("name") == "My Mod" && fields.at("path") == "mod/my" && fields.at("remote_file_id") == "42" &&
              !fields.count("Gameplay"), "descriptor fields: the first value of each top-level key, blocks skipped");
    const auto entries = smt::enabled_mods_in("{\"enabled_mods\":[\"mod/ugc_1.mod\", \"mod\\/b\\u00e9.mod\"],\"disabled_dlcs\":[]}");
    check(entries.size() == 2 && entries[0] == "mod/ugc_1.mod" && entries[1] == "mod/b\xC3\xA9.mod", "the mod list, escapes decoded");

    stage = "the mod index";
    std::error_code ignored;
    fs::remove_all(scratch / "swi", ignored);
    const fs::path docs = scratch / "swi" / "docs", game = scratch / "swi" / "game", workshop = scratch / "swi" / "workshop";
    write(game / "events" / "base.txt", "namespace = base\ncountry_event = { id = base.1 }\ncountry_event = { id = shared.1 }\n");
    write(game / "events" / "sub" / "deep.txt", "country_event = { id = deep.1 }\n");
    write(game / "events" / "readme.md", "country_event = { id = not_read.1 }\n");
    write(workshop / "111" / "events" / "a_events.txt", "country_event = { id = shared.1 }\nplanet_event = { id = first.1 }\n");
    write(workshop / "222" / "events" / "A_Events.txt", "country_event = { id = second.1 }\n");   // replaces 111's (case ignored)
    write(workshop / "222" / "events" / "z_late.txt", "country_event = { id = BASE.1 }\n");        // read last: wins base.1
    write(docs / "mod" / "local" / "events" / "m.txt", "pop_event = { id = local.1 }\n");
    write(docs / "mod" / "stemmed" / "events" / "s.txt", "pop_event = { id = stem.1 }\n");
    write(game / "common" / "scripted_triggers" / "00_base.txt", "base_trigger = { always = yes }\nshared_trigger = { always = no }\n");
    write(workshop / "111" / "common" / "scripted_triggers" / "zz_first.txt", "@var = 3\nshared_trigger = { always = yes }\n");
    write(game / "common" / "scripted_effects" / "00_effects.txt", "base_effect = { add_resource = { energy = 1 } }\n");
    write(game / "common" / "on_actions" / "00_on_actions.txt", "on_monthly_pulse = { events = { base.1 } }\n");
    write(workshop / "222" / "common" / "on_actions" / "x_more.txt", "on_monthly_pulse = { events = { second.1 } }\n"
                                                                     "on_game_start = { events = { second.1 } }\n");
    write(docs / "mod" / "ugc_111.mod", "name=\"First\"\npath=\"" + (workshop / "111").generic_string() + "\"\nremote_file_id=\"111\"\n");
    write(docs / "mod" / "ugc_222.mod", "name=\"Second\"\npath=\"" + (workshop / "222").generic_string() + "\"\nremote_file_id=\"222\"\n");
    write(docs / "mod" / "local.mod", "name=\"Local\"\npath=\"mod/local\"\n");                    // relative to the user folder
    write(docs / "mod" / "stemmed.mod", "name=\"Stemmed\"\n");                                      // no path: mod/<stem>
    write(docs / "mod" / "zipped.mod", "name=\"Zipped\"\narchive=\"mod/zipped.zip\"\n");
    write(docs / "mod" / "missing.mod", "name=\"Missing\"\npath=\"mod/nowhere\"\n");
    write(docs / "dlc_load.json", "{\"enabled_mods\":[\"mod/ugc_111.mod\",\"mod/ugc_222.mod\",\"mod/local.mod\",\"mod/stemmed.mod\","
                                  "\"mod/zipped.mod\",\"mod/missing.mod\",\"mod/absent.mod\"],\"disabled_dlcs\":[]}");
    const auto index = smt::build_event_mod_index(docs.wstring(), game.wstring(), (docs / "dlc_load.json").wstring());
    const auto owner = [&](const char* id) {
        const auto it = index.owner.find(id);
        return it == index.owner.end() ? std::string("-") : index.mods[it->second].name;
    };
    check(owner("second.1") == "Second" && owner("first.1") == "-", "a later mod's same-path file replaces the earlier one");
    check(owner("shared.1") == "Stellaris (base game)", "the replaced file's definitions are gone: shared.1 stays the base game's");
    check(owner("base.1") == "Second", "the last definition read wins (events/z_late.txt is read after events/base.txt)");
    check(owner("deep.1") == "Stellaris (base game)" && owner("not_read.1") == "-", "every .txt at any depth, nothing else");
    check(owner("local.1") == "Local" && owner("stem.1") == "Stemmed", "a relative path, and a descriptor without one");
    check(index.mods.size() == 5 && index.mods[1].workshop_id == "111" && index.mods[3].workshop_id.empty(), "mods and Workshop ids");
    const auto object_owner = [&](const char* key) {
        const auto it = index.object_owner.find(key);
        return it == index.object_owner.end() ? std::string("-") : index.mods[it->second].name;
    };
    check(object_owner("scripted_trigger:base_trigger") == "Stellaris (base game)" &&
              object_owner("scripted_trigger:shared_trigger") == "First" && object_owner("scripted_trigger:@var") == "-",
          "scripted triggers: the last definer wins, variables are not keys");
    check(object_owner("scripted_effect:base_effect") == "Stellaris (base game)", "scripted effects are indexed");
    const auto pulse = index.contributors.find("on_action:on_monthly_pulse");
    check(pulse != index.contributors.end() && pulse->second.size() == 2 && index.mods[pulse->second[0]].name == "Stellaris (base game)" &&
              index.mods[pulse->second[1]].name == "Second",
          "an on_action keeps every mod that adds to it, in read order");
    check(smt::top_level_keys_in("a = { b = { c = 1 } }\n@x = 2\nd = { }\ninline_script = { }\n") ==
              std::vector<std::string>{"a", "d"},
          "top-level keys: nested blocks, variables and inline scripts are not keys");
    check(index.warnings.size() == 3, "a zip, a missing folder and a missing descriptor are warnings, not stops: " +
                                          std::to_string(index.warnings.size()));

    stage = "profiler/'s fixture mods: the same owners as profiler/tests";
    const auto shared = smt::build_event_mod_index((profiler_mods / "documents").wstring(), (profiler_mods / "game").wstring(),
                                                   (profiler_mods / "documents" / "dlc_load.json").wstring());
    const auto shared_owner = [&](const char* id) {
        const auto it = shared.owner.find(id);
        return it == shared.owner.end() ? std::string("-") : shared.mods[it->second].name + "|" + shared.mods[it->second].workshop_id;
    };
    check(shared_owner("alpha.1") == "Alpha|111" && shared_owner("alpha.2") == "Alpha|111", "Alpha's events, with its Workshop id");
    check(shared_owner("base.1") == "Stellaris (base game)|", "the base game's event");
    check(shared_owner("nested_not_an_event") == "-", "an id nested deeper is not an event");
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: script_watch_test <scratch folder> <profiler/tests/fixtures/mods>");
    watch_tests();
    index_tests(fs::absolute(argv[1]), fs::absolute(argv[2]));
    std::printf("PASS: script watch: per-event runs and self time (a chain counted once), the report every 30 game days ranked "
                "by time and by runs with each event's mod (ids only, said so, until the names are read), a load restarting "
                "the window; the mod index (load order, same-path replacement, read order, relative paths, zip and missing "
                "mods) and profiler/'s fixture owners; the sampled section naming a scripted trigger and an on_action with "
                "their mods, and the scripted trigger, effect and on_action index. Game not launched.\n");
    return 0;
}
