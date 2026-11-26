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
    // Every bit of all_features has exactly one name, each name is distinct, and no name is an unknown bit.
    std::uint64_t named=0;
    for(std::size_t i=0;i<std::size(smt::feature_names);++i) {
        const auto& feature=smt::feature_names[i];
        check(std::popcount(feature.bit)==1,std::string(feature.name)+" is one bit");
        check((feature.bit&smt::all_features)==feature.bit,std::string(feature.name)+" is a known feature");
        check(!(named&feature.bit),std::string(feature.name)+"'s bit is named once");
        named|=feature.bit;
        for(std::size_t j=0;j<i;++j) check(smt::feature_names[j].name!=feature.name,std::string(feature.name)+" is named once");
    }
    check(named==smt::all_features,"every feature in all_features has a name in feature_names.hpp");
    check((smt::observer_features&smt::all_features)==smt::observer_features && smt::default_features(smt::all_features)==(smt::all_features&~smt::observer_features),
          "defaults are every offered feature but the observers");

    // Round trip: what the installer writes reads back to the same choices, for each single feature and for all.
    for(const auto& feature:smt::feature_names) {
        const auto on=smt::parse_settings(smt::render_settings(smt::all_features,feature.bit,"9.99"));
        check(on.valid && on.enabled==feature.bit && on.named==smt::all_features,std::string("round trip with only ")+std::string(feature.name)+" on");
    }
    const auto offered=smt::all_features&~smt::fleet_trace;
    const auto subset=smt::parse_settings(smt::render_settings(offered,offered,"9.99"));
    check(subset.valid && subset.enabled==offered && subset.named==offered,"a feature the build does not offer is not written");

    // Accepted forms: a BOM, CRLF, comments, blank lines, spaces around '='; an empty file is valid and starts nothing.
    const auto forms=smt::parse_settings("\xEF\xBB\xBF; comment\r\n\r\n# another\r\n[features]\r\n  weekly_ai=on  \r\ntick_batch\t=\toff\r\n");
    check(forms.valid && forms.enabled==smt::weekly_ai && forms.named==(smt::weekly_ai|smt::tick_batch),"BOM, CRLF, comments and spacing");
    const auto empty=smt::parse_settings("");
    check(empty.valid && empty.enabled==0,"an empty file is valid and enables nothing");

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
        check(!result.valid && result.enabled==0 && result.error_line==c.line && !result.error.empty(),std::string("refuses: ")+c.why);
    }

    // Upgrades: a valid file keeps the player's choices, new features take their defaults, an invalid file gives defaults.
    const auto player=smt::parse_settings("[features]\nweekly_ai = off\ntask_trace = on\n");
    const auto merged=smt::merged_choices(player,smt::all_features);
    check(!(merged&smt::weekly_ai) && (merged&smt::task_trace) && (merged&smt::tick_batch) && !(merged&smt::fleet_trace),
          "upgrade keeps the player's on and off and gives new features their defaults");
    check(smt::merged_choices(smt::parse_settings("[features]\nnope = on\n"),smt::all_features)==smt::default_features(smt::all_features),
          "an invalid file gives the defaults");
    check(!(smt::merged_choices(player,smt::all_features&~smt::task_trace)&smt::task_trace),"a choice the build no longer offers is dropped");

    if(failures) return 1;
    std::printf("settings file: %zu feature names, %zu refusals, round trips and upgrades passed\n",std::size(smt::feature_names),std::size(bad));
    return 0;
}
