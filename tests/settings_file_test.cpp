// stellaris_mt.ini: the name table covers every feature bit once, the reader fails closed on every malformed line,
// what the installer writes reads back to the same choices, and an upgrade keeps the player's choices.
#include "feature_names.hpp"
#include "settings_file.hpp"
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <string>

static int failures=0;
static void check(bool ok,const std::string& why){ if(!ok){ std::fprintf(stderr,"FAIL: %s\n",why.c_str()); ++failures; } }

int main() {
    // Every bit of both mask words has exactly one name, each name is distinct, and no name is an unknown bit.
    smt::FeatureSet named;
    for(std::size_t i=0;i<std::size(smt::feature_names);++i) {
        const auto& feature=smt::feature_names[i];
        check(std::popcount(feature.bit.first)+std::popcount(feature.bit.second)==1,std::string(feature.name)+" is one bit of one word");
        check((feature.bit&smt::every_feature)==feature.bit,std::string(feature.name)+" is a known feature");
        check(!(named&feature.bit),std::string(feature.name)+"'s bit is named once");
        named|=feature.bit;
        for(std::size_t j=0;j<i;++j) check(smt::feature_names[j].name!=feature.name,std::string(feature.name)+" is named once");
    }
    check(named==smt::every_feature,"every feature of both mask words has a name in feature_names.hpp");
    // A feature that was cut keeps its bit out of both words, and its name still reads: ignored, starting nothing.
    check(!(smt::every_feature&smt::retired_feature_set),"no feature uses a cut feature's bit");
    for(const auto retired:smt::retired_feature_names) {
        for(const auto& feature:smt::feature_names) check(feature.name!=retired,std::string(retired)+" is not a feature any more");
        const auto old=smt::parse_settings("[features]\n"+std::string(retired)+" = on\nweekly_ai = on\n");
        check(old.valid && old.enabled==smt::FeatureSet{smt::weekly_ai} && old.named==smt::FeatureSet{smt::weekly_ai},
              "a file naming the cut "+std::string(retired)+" still reads, and starts only what else it names");
        check(!smt::parse_settings("[features]\n"+std::string(retired)+" = maybe\n").valid,std::string(retired)+" still takes only on or off");
    }
    // The two words stay apart: a second-word feature is not the first-word feature with the same bit value.
    check(smt::FeatureSet(smt::Feature2::country_write_watch)==smt::FeatureSet(0,1) &&
          !(smt::FeatureSet(smt::Feature2::country_write_watch)&smt::FeatureSet(smt::byte_compare)),"a second-word bit is not a first-word bit");
    const smt::FeatureSet startable=smt::every_feature&~smt::injector_only_features;
    check((smt::observer_features&smt::every_feature)==smt::observer_features &&
          (smt::injector_only_features&smt::every_feature)==smt::injector_only_features &&
          (smt::evidence_gated_features&smt::every_feature)==smt::evidence_gated_features &&
          (smt::release_off_features&smt::every_feature)==smt::release_off_features &&
          smt::default_features(smt::every_feature)==(startable&~smt::observer_features&~smt::evidence_gated_features&
                                                      ~smt::release_off_features),
          "defaults are every offered feature but the observers, the injector-only, the evidence-gated and the release-off ones");
    const smt::FeatureSet three_pieces=smt::FeatureSet{smt::Feature2::piece_projects}|smt::Feature2::research_split|
                                       smt::Feature2::piece_diplomacy;
    check(smt::release_off_features==three_pieces,
          "the release-off features are exactly piece_projects, research_split and piece_diplomacy");
    // 1.4 adds to 1.3 and turns off nothing else: every feature 1.3's installer started (its stellaris_mt.log, settings
    // line) starts in 1.4 too, but the three pieces.
    const smt::FeatureSet started_by_1_3{0xf0ff3fff7ffff16full,0x7c027de0001aull};
    const smt::FeatureSet kept_from_1_3=started_by_1_3&~three_pieces&~smt::retired_feature_set;
    check((kept_from_1_3&smt::default_features(smt::every_feature))==kept_from_1_3,
          "every feature 1.3 started is on in a fresh 1.4 install, but the three pieces and the features cut since");
    const smt::FeatureSet restored=smt::FeatureSet{smt::render_cap|smt::define_tuning|smt::mimalloc_heap}|
                                   smt::Feature2::asset_read_ahead;
    check((smt::default_features(smt::every_feature)&restored)==restored,
          "render_cap, define_tuning, mimalloc_heap and asset_read_ahead are on in a fresh install");
    // The written file lists a developer or unvalidated feature only when it is on; the reader still takes its name.
    {
        const auto fresh=smt::render_settings(smt::every_feature,smt::default_features(smt::every_feature),"9.99");
        for(const auto& feature:smt::feature_names)
            if(feature.bit&smt::unlisted_features)
                check(fresh.find(std::string(feature.name)+" = ")==std::string::npos,std::string(feature.name)+" is not listed when off");
        check(fresh.find("piece_projects = off")!=std::string::npos && fresh.find("research_split = off")!=std::string::npos &&
              fresh.find("piece_diplomacy = off")!=std::string::npos,
              "release-off features are listed, off");
        check(fresh.find("render_cap = on")!=std::string::npos && fresh.find("define_tuning = on")!=std::string::npos &&
              fresh.find("mimalloc_heap = on")!=std::string::npos && fresh.find("asset_read_ahead = on")!=std::string::npos,
              "render_cap, define_tuning, mimalloc_heap and asset_read_ahead are listed, on");
        const auto by_hand=smt::parse_settings("[features]\ntask_trace = on\n");
        check(by_hand.valid && (by_hand.enabled&smt::task_trace),"an unlisted feature added by hand is read");
    }

    // Round trip: what the installer writes reads back to the same choices, for each single feature and for all. An
    // injector-only feature is never written, whatever is offered or chosen.
    for(const auto& feature:smt::feature_names) {
        const auto on=smt::parse_settings(smt::render_settings(smt::every_feature,feature.bit,"9.99"));
        const smt::FeatureSet listed=startable&~(smt::unlisted_features&~feature.bit);
        check(on.valid && on.enabled==(feature.bit&startable) && on.named==listed,std::string("round trip with only ")+std::string(feature.name)+" on");
    }
    for(const auto& feature:smt::feature_names) {
        if(!(feature.bit&smt::injector_only_features)) continue;
        const auto asked=smt::parse_settings("[features]\n"+std::string(feature.name)+" = on\n");
        check(!asked.valid && !asked.enabled && asked.error_line==2,std::string("refuses the injector-only ")+std::string(feature.name));
        const auto off=smt::parse_settings("[features]\n"+std::string(feature.name)+" = off\n");
        check(!off.valid,std::string("refuses the injector-only ")+std::string(feature.name)+" set to off too");
    }
    const smt::FeatureSet offered=startable&~smt::FeatureSet(smt::fleet_trace);
    const auto subset=smt::parse_settings(smt::render_settings(offered,offered,"9.99"));
    check(subset.valid && subset.enabled==offered && subset.named==offered,"a feature the build does not offer is not written");

    // Accepted forms: a BOM, CRLF, comments, blank lines, spaces around '='; an empty file is valid and starts nothing.
    const auto forms=smt::parse_settings("\xEF\xBB\xBF; comment\r\n\r\n# another\r\n[features]\r\n  weekly_ai=on  \r\ntick_batch\t=\toff\r\n");
    check(forms.valid && forms.enabled==smt::FeatureSet(smt::weekly_ai) && forms.named==smt::FeatureSet(smt::weekly_ai|smt::tick_batch),"BOM, CRLF, comments and spacing");
    const auto empty=smt::parse_settings("");
    check(empty.valid && !empty.enabled,"an empty file is valid and enables nothing");

    // Fails closed, naming the line: nothing is enabled when any line is wrong.
    const struct { const char* text; std::size_t line; const char* why; } bad[]={
        {"[features]\nweekly_ai = on\nweekly_aj = on\n",3,"unknown feature"},
        {"[features]\nweekly_ai = on\nweekly_ai = off\n",3,"repeated feature"},
        {"[features]\nweekly_ai = yes\n",2,"value other than on/off"},
        {"[features]\nweekly_ai = ON\n",2,"value in another case"},
        {"[features]\nweekly_ai\n",2,"line without '='"},
        {"weekly_ai = on\n",1,"setting before the section"},
        {"[features]\n[options]\n",2,"unknown section"},
        {"[features]\n = on\n",2,"empty name"}};
    for(const auto& c:bad) {
        const auto result=smt::parse_settings(c.text);
        check(!result.valid && !result.enabled && result.error_line==c.line && !result.error.empty(),std::string("refuses: ")+c.why);
    }

    // [spam_guard]: the defaults when absent, written only when the build offers the guard, read back exactly, each key
    // optional, either section first; every out-of-range, malformed, unknown or repeated key refused on its line.
    const smt::SpamGuardSettings defaults;
    check(empty.spam.threshold==64 && empty.spam.budget==2 && empty.spam.every_days==30 &&
          defaults.threshold==64 && defaults.budget==2 && defaults.every_days==30,"spam guard defaults: threshold 64, budget 2, every 30 days");
    const smt::FeatureSet guard(smt::Feature2::spam_guard);
    const auto plain=smt::render_settings(startable&~guard,startable&~guard,"9.99");
    check(plain.find("[spam_guard]")==std::string::npos,"no [spam_guard] section when the build does not offer the guard");
    const auto written=smt::render_settings(startable,guard,"9.99");
    const auto read_back=smt::parse_settings(written);
    check(written.find("[spam_guard]\r\n")!=std::string::npos && read_back.valid && read_back.enabled==guard &&
          read_back.spam.threshold==64 && read_back.spam.budget==2 && read_back.spam.every_days==30,"the default section round trips");
    const auto kept=smt::parse_settings(smt::render_settings(startable,guard,"9.99",smt::SpamGuardSettings{500,5,10}));
    check(kept.valid && kept.spam.threshold==500 && kept.spam.budget==5 && kept.spam.every_days==10,"a player's numbers round trip");
    const auto partial=smt::parse_settings("[spam_guard]\r\nbudget = 7\r\n[features]\r\nspam_guard = on\r\n");
    check(partial.valid && partial.enabled==guard && partial.spam.threshold==64 && partial.spam.budget==7 && partial.spam.every_days==30,
          "one key given, the others keep their defaults, the section may come first");
    const auto edges=smt::parse_settings("[spam_guard]\nthreshold = 8\nbudget = 1000\nevery_days = 3600\n");
    check(edges.valid && edges.spam.threshold==8 && edges.spam.budget==1000 && edges.spam.every_days==3600,"the range edges are accepted");
    const struct { const char* text; std::size_t line; const char* why; } bad_spam[]={
        {"[spam_guard]\nthreshold = 7\n",2,"threshold below 8"},
        {"[spam_guard]\nthreshold = 100001\n",2,"threshold above 100000"},
        {"[spam_guard]\nbudget = 0\n",2,"budget of 0"},
        {"[spam_guard]\nbudget = 1001\n",2,"budget above 1000"},
        {"[spam_guard]\nevery_days = 0\n",2,"every_days of 0"},
        {"[spam_guard]\nevery_days = 3601\n",2,"every_days above 3600"},
        {"[spam_guard]\nthreshold = 6x\n",2,"a number with a letter"},
        {"[spam_guard]\nthreshold = -64\n",2,"a negative number"},
        {"[spam_guard]\nthreshold = 64.5\n",2,"a fraction"},
        {"[spam_guard]\nthreshold =\n",2,"an empty value"},
        {"[spam_guard]\nthreshold = 99999999999999999999\n",2,"a number too long to hold"},
        {"[spam_guard]\nlimit = 5\n",2,"an unknown key"},
        {"[spam_guard]\nbudget = 2\nbudget = 3\n",3,"a repeated key"},
        {"[spam_guard]\nspam_guard = on\n",2,"a feature line in the spam_guard section"},
        {"[features]\nthreshold = 64\n",2,"a spam_guard key in the features section"},
        {"[features]\nspam_guard = on\n[spam_guard]\nthreshold = 0x40\n",4,"a hexadecimal number"},
        {"[spam_guard]\ndetect = yes\n",2,"detect neither on nor off"},
        {"[spam_guard]\ncut = 1\n",2,"cut as a number"},
        {"[spam_guard]\ncut = off\ncut = on\n",3,"a repeated switch"},
        {"[features]\ndetect = on\n",2,"a spam_guard switch in the features section"}};
    for(const auto& c:bad_spam) {
        const auto result=smt::parse_settings(c.text);
        check(!result.valid && !result.enabled && result.error_line==c.line && !result.error.empty(),std::string("refuses: ")+c.why);
    }

    // The detector switches: on by default, written and read back, each on its own.
    check(defaults.detect && defaults.cut && empty.spam.detect && empty.spam.cut && read_back.spam.detect && read_back.spam.cut &&
          written.find("detect = on\r\n")!=std::string::npos && written.find("cut = on\r\n")!=std::string::npos,
          "detect and cut default to on and round trip");
    smt::SpamGuardSettings watch_only;
    watch_only.cut=false;
    const auto watching=smt::parse_settings(smt::render_settings(startable,guard,"9.99",watch_only));
    check(watching.valid && watching.spam.detect && !watching.spam.cut && watching.spam.threshold==64,"cut = off round trips");
    const auto quiet=smt::parse_settings("[spam_guard]\ndetect = off\n");
    check(quiet.valid && !quiet.spam.detect && quiet.spam.cut,"detect = off alone");

    // [fleet_ceiling]: 4,000 by default, written only when offered, read back, 0 is off; out of range or unknown refused.
    const smt::FleetCeilingSettings fleet_defaults;
    const smt::FeatureSet ceiling(smt::Feature2::fleet_ceiling);
    check(fleet_defaults.naval_capacity==4000 && empty.fleet.naval_capacity==4000,"the fleet ceiling defaults to 4000");
    check(smt::render_settings(startable&~ceiling,startable&~ceiling,"9.99").find("[fleet_ceiling]")==std::string::npos,
          "no [fleet_ceiling] section when the build does not offer it");
    const auto ceiling_file=smt::render_settings(startable,ceiling,"9.99");
    const auto ceiling_back=smt::parse_settings(ceiling_file);
    check(ceiling_file.find("[fleet_ceiling]\r\n")!=std::string::npos && ceiling_file.find("naval_capacity = 4000\r\n")!=std::string::npos &&
          ceiling_back.valid && ceiling_back.fleet.naval_capacity==4000,"the fleet ceiling section round trips");
    smt::FleetCeilingSettings ceiling_off;
    ceiling_off.naval_capacity=0;
    check(smt::parse_settings(smt::render_settings(startable,ceiling,"9.99",{},{},ceiling_off)).fleet.naval_capacity==0,"0 (off) round trips");
    check(smt::parse_settings("[fleet_ceiling]\nnaval_capacity = 1000000\n").fleet.naval_capacity==1000000,"the range edge");
    const struct { const char* text; const char* why; } bad_ceiling[]={
        {"[fleet_ceiling]\nnaval_capacity = 1000001\n","above the range"},
        {"[fleet_ceiling]\nnaval_capacity = -5\n","negative"},
        {"[fleet_ceiling]\nnaval_capacity = 4k\n","a letter"},
        {"[fleet_ceiling]\nships = 10\n","an unknown key"},
        {"[fleet_ceiling]\nnaval_capacity = 4000\nnaval_capacity = 5000\n","a repeated key"}};
    for(const auto& c:bad_ceiling) {
        const auto result=smt::parse_settings(c.text);
        check(!result.valid && !result.error.empty(),std::string("fleet_ceiling refuses: ")+c.why);
    }

    // Upgrades: a valid file keeps the player's choices, new features take their defaults, an invalid file gives defaults.
    const auto player=smt::parse_settings("[features]\nweekly_ai = off\ntask_trace = on\n");
    const auto merged=smt::merged_choices(player,smt::every_feature);
    check(!(merged&smt::weekly_ai) && (merged&smt::task_trace) && (merged&smt::tick_batch) && !(merged&smt::fleet_trace),
          "upgrade keeps the player's on and off and gives new features their defaults");
    check(!(merged&smt::injector_only_features),"an upgrade never turns an injector-only feature on");
    check(smt::merged_choices(smt::parse_settings("[features]\nnope = on\n"),smt::every_feature)==smt::default_features(smt::every_feature),
          "an invalid file gives the defaults");
    check(!(smt::merged_choices(player,smt::every_feature&~smt::FeatureSet(smt::task_trace))&smt::task_trace),"a choice the build no longer offers is dropped");
    // The safety reset: a file from before 1.4 (or without the installer's version line) takes the 1.4 default for the
    // split pieces, whatever it said; a 1.4 file keeps the player's choice; the rest is kept as before.
    {
        const smt::FeatureSet risky=three_pieces;
        const char* all_on="[features]\nmimalloc_heap = on\nrender_cap = on\ndefine_tuning = on\npiece_projects = on\n"
                           "research_split = on\npiece_diplomacy = on\nweekly_ai = off\n";
        const auto old13=smt::parse_settings(std::string("; Stellaris Multithreading 1.3. The game reads this file when it starts.\n")+all_on);
        check(old13.valid && old13.version=="1.3","the version line is read");
        const auto from13=smt::merged_choices(old13,smt::every_feature);
        check(!(from13&risky),"a 1.3 file's split pieces are set back to the 1.4 default (off)");
        check(!(from13&smt::weekly_ai) && (from13&smt::tick_batch),"a 1.3 file's other choices are kept");
        check((from13&smt::mimalloc_heap) && (from13&smt::render_cap) && (from13&smt::define_tuning) &&
              (from13&smt::Feature2::asset_read_ahead),
              "a 1.3 file keeps mimalloc_heap, render_cap and define_tuning on, and asset_read_ahead (new) takes its default, on");
        check(smt::safety_reset_applied(old13,smt::every_feature)==risky,"the reset names the three pieces it turned off");
        const auto nameless=smt::parse_settings(all_on);
        check(nameless.version.empty() && !(smt::merged_choices(nameless,smt::every_feature)&risky),
              "a file without the version line is treated as from before 1.4");
        const auto own14=smt::parse_settings(std::string("; Stellaris Multithreading 1.4. The game reads this file when it starts.\n")+all_on);
        check((smt::merged_choices(own14,smt::every_feature)&risky)==risky && !smt::safety_reset_applied(own14,smt::every_feature),
              "a 1.4 file keeps the player's choice for them");
        const auto later=smt::parse_settings(std::string("; Stellaris Multithreading 1.10.\n")+all_on);
        check(later.version=="1.10" && (smt::merged_choices(later,smt::every_feature)&risky)==risky,"1.10 is after 1.4");
        const auto old12=smt::parse_settings(std::string("; Stellaris Multithreading 1.2.\n[features]\npiece_projects = off\n"));
        check(!smt::safety_reset_applied(old12,smt::every_feature),"a feature already off is not reported as reset");
    }
    // profile_only: one line in [features] starts the measurement alone (profile_features), whatever the other lines say.
    {
        const auto profile=smt::parse_settings("[features]\nweekly_ai = on\nprofile_only = on\nfleet_hibernate = on\n");
        check(profile.valid && profile.profile_only && smt::started_features(profile)==smt::profile_features,
              "profile_only = on starts exactly the measurement, whatever the other lines say");
        const auto plain=smt::parse_settings("[features]\nweekly_ai = on\nprofile_only = off\n");
        check(plain.valid && !plain.profile_only && smt::started_features(plain)==smt::FeatureSet(smt::weekly_ai),
              "profile_only = off starts the features set on");
        const auto absent=smt::parse_settings("[features]\nweekly_ai = on\n");
        check(absent.valid && !absent.profile_only && smt::started_features(absent)==absent.enabled,
              "without profile_only the features set on start");
        for(const char* refused:{"[features]\nprofile_only = on\nprofile_only = on\n","[features]\nprofile_only = yes\n",
                                 "[spam_guard]\nprofile_only = on\n"})
            check(!smt::parse_settings(refused).valid,std::string("profile_only refused: ")+refused);
        check(!(smt::profile_features&~smt::observer_features),"every profile feature is an observer: it changes nothing in the game");
    }

    if(failures) return 1;
    std::printf("settings file: %zu feature names, %zu refusals, %zu spam guard refusals, round trips and upgrades passed\n",
                std::size(smt::feature_names),std::size(bad),std::size(bad_spam));
    return 0;
}
