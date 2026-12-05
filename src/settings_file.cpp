#include "settings_file.hpp"
#include "feature_names.hpp"
#include <iterator>
#include <string>

namespace smt {
namespace {
std::string_view trim(std::string_view text) {
    while(!text.empty() && (text.front()==' ' || text.front()=='\t')) text.remove_prefix(1);
    while(!text.empty() && (text.back()==' ' || text.back()=='\t' || text.back()=='\r')) text.remove_suffix(1);
    return text;
}
Settings refuse(Settings settings, std::size_t line, std::string why) {
    settings.valid=false;
    settings.enabled={};
    settings.error_line=line;
    settings.error=std::move(why);
    return settings;
}
}

Settings parse_settings(std::string_view text) {
    Settings settings;
    constexpr std::string_view bom="\xEF\xBB\xBF";  // Notepad may save one
    if(text.starts_with(bom)) text.remove_prefix(bom.size());
    enum class Section { none, features, spam, watch, fleet } section=Section::none;
    bool fleet_named=false, profile_named=false;
    bool spam_named[std::size(spam_guard_ranges)]{};
    bool switch_named[std::size(spam_guard_switches)]{};
    bool watch_named[std::size(script_watch_ranges)]{};
    std::size_t number=0;
    while(!text.empty()) {
        const auto end=text.find('\n');
        std::string_view line=trim(text.substr(0,end));
        text=end==std::string_view::npos?std::string_view{}:text.substr(end+1);
        ++number;
        if(number==1 && line.starts_with("; Stellaris Multithreading ")) {
            auto rest=line.substr(std::string_view("; Stellaris Multithreading ").size());
            const auto stop=rest.find_first_not_of("0123456789.");
            rest=rest.substr(0,stop==std::string_view::npos?rest.size():stop);
            while(!rest.empty() && rest.back()=='.') rest.remove_suffix(1);
            settings.version=std::string(rest);
        }
        if(line.empty() || line.front()==';' || line.front()=='#') continue;
        if(line.front()=='[') {
            if(line=="[features]") section=Section::features;
            else if(line=="[spam_guard]") section=Section::spam;
            else if(line=="[script_watch]") section=Section::watch;
            else if(line=="[fleet_ceiling]") section=Section::fleet;
            else return refuse(settings,number,"unknown section "+std::string(line));
            continue;
        }
        if(section==Section::none) return refuse(settings,number,"a setting before the [features] section");
        const auto equals=line.find('=');
        if(equals==std::string_view::npos) return refuse(settings,number,"not a 'name = value' line");
        const auto name=trim(line.substr(0,equals));
        const auto value=trim(line.substr(equals+1));
        if(section==Section::spam) {
            std::size_t toggle=std::size(spam_guard_switches);
            for(std::size_t i=0;i<std::size(spam_guard_switches);++i) if(spam_guard_switches[i].name==name) toggle=i;
            if(toggle<std::size(spam_guard_switches)) {
                if(switch_named[toggle]) return refuse(settings,number,"spam_guard setting '"+std::string(name)+"' is listed twice");
                if(value!="on" && value!="off") return refuse(settings,number,"spam_guard setting '"+std::string(name)+"' must be on or off");
                switch_named[toggle]=true;
                settings.spam.*spam_guard_switches[toggle].field=value=="on";
                continue;
            }
            std::size_t which=std::size(spam_guard_ranges);
            for(std::size_t i=0;i<std::size(spam_guard_ranges);++i) if(spam_guard_ranges[i].name==name) which=i;
            if(which==std::size(spam_guard_ranges)) return refuse(settings,number,"unknown spam_guard setting '"+std::string(name)+"'");
            if(spam_named[which]) return refuse(settings,number,"spam_guard setting '"+std::string(name)+"' is listed twice");
            const auto& range=spam_guard_ranges[which];
            std::uint64_t whole=0;
            bool digits=!value.empty() && value.size()<=7;
            for(const char c:value) {
                digits=digits && c>='0' && c<='9';
                if(digits) whole=whole*10+static_cast<std::uint64_t>(c-'0');
            }
            if(!digits || whole<range.low || whole>range.high)
                return refuse(settings,number,"spam_guard setting '"+std::string(name)+"' must be a whole number from "+
                                              std::to_string(range.low)+" to "+std::to_string(range.high));
            spam_named[which]=true;
            settings.spam.*range.field=static_cast<std::uint32_t>(whole);
            continue;
        }
        if(section==Section::fleet) {
            if(name!="naval_capacity") return refuse(settings,number,"unknown fleet_ceiling setting '"+std::string(name)+"'");
            if(fleet_named) return refuse(settings,number,"fleet_ceiling setting 'naval_capacity' is listed twice");
            std::uint64_t whole=0;
            bool digits=!value.empty() && value.size()<=7;
            for(const char c:value) {
                digits=digits && c>='0' && c<='9';
                if(digits) whole=whole*10+static_cast<std::uint64_t>(c-'0');
            }
            if(!digits || whole>fleet_ceiling_max)
                return refuse(settings,number,"fleet_ceiling setting 'naval_capacity' must be a whole number from 0 to "+
                                              std::to_string(fleet_ceiling_max));
            fleet_named=true;
            settings.fleet.naval_capacity=static_cast<std::uint32_t>(whole);
            continue;
        }
        if(section==Section::watch) {
            std::size_t which=std::size(script_watch_ranges);
            for(std::size_t i=0;i<std::size(script_watch_ranges);++i) if(script_watch_ranges[i].name==name) which=i;
            if(which==std::size(script_watch_ranges)) return refuse(settings,number,"unknown script_watch setting '"+std::string(name)+"'");
            if(watch_named[which]) return refuse(settings,number,"script_watch setting '"+std::string(name)+"' is listed twice");
            const auto& range=script_watch_ranges[which];
            std::uint64_t whole=0;
            bool digits=!value.empty() && value.size()<=7;
            for(const char c:value) {
                digits=digits && c>='0' && c<='9';
                if(digits) whole=whole*10+static_cast<std::uint64_t>(c-'0');
            }
            if(!digits || whole<range.low || whole>range.high)
                return refuse(settings,number,"script_watch setting '"+std::string(name)+"' must be a whole number from "+
                                              std::to_string(range.low)+" to "+std::to_string(range.high));
            watch_named[which]=true;
            settings.watch.*range.field=static_cast<std::uint32_t>(whole);
            continue;
        }
        if(name=="profile_only") {
            if(profile_named) return refuse(settings,number,"'profile_only' is listed twice");
            if(value!="on" && value!="off") return refuse(settings,number,"value for 'profile_only' must be on or off");
            profile_named=true;
            settings.profile_only=value=="on";
            continue;
        }
        bool retired=false;
        for(const auto retired_name:retired_feature_names) retired=retired || retired_name==name;
        if(retired) {
            // A feature that was cut: its name still reads, and it starts nothing.
            if(value!="on" && value!="off") return refuse(settings,number,"value for '"+std::string(name)+"' must be on or off");
            continue;
        }
        FeatureSet bit;
        for(const auto& feature:feature_names) if(feature.name==name) bit=feature.bit;
        if(!bit) return refuse(settings,number,"unknown feature '"+std::string(name)+"'");
        if(bit&injector_only_features) return refuse(settings,number,"feature '"+std::string(name)+"' is started by the injector only");
        if(settings.named&bit) return refuse(settings,number,"feature '"+std::string(name)+"' is listed twice");
        if(value!="on" && value!="off") return refuse(settings,number,"value for '"+std::string(name)+"' must be on or off");
        settings.named|=bit;
        if(value=="on") settings.enabled|=bit;
    }
    settings.valid=true;
    return settings;
}

FeatureSet started_features(const Settings& settings) noexcept {
    return settings.profile_only?profile_features:settings.enabled;
}

std::string render_settings(FeatureSet offered, FeatureSet enabled, std::string_view version, const SpamGuardSettings& spam,
                            const ScriptWatchSettings& watch, const FleetCeilingSettings& fleet) {
    std::string file="; Stellaris Multithreading ";
    file+=version;
    file+=". The game reads this file when it starts; restart the game after a change.\r\n[features]\r\n";
    for(const auto& feature:feature_names) {
        if(!(offered&feature.bit) || (feature.bit&injector_only_features)) continue;
        // Developer tools and unvalidated features are written only when on (unlisted_features).
        if((feature.bit&unlisted_features) && !(enabled&feature.bit)) continue;
        file+=feature.name;
        file+=(enabled&feature.bit)?" = on\r\n":" = off\r\n";
    }
    if(offered&Feature2::spam_guard) {
        file+="[spam_guard]\r\n"
              "; Passes (or runs) one empire, planet or fleet may take in a game day without reaching its goal before\r\n"
              "; the guard cuts it. Valid heavy work stays far below this.\r\n";
        file+="threshold = "+std::to_string(spam.threshold)+"\r\n";
        file+="; Passes a game day a cut one still gets, so it keeps working toward its goal.\r\n";
        file+="budget = "+std::to_string(spam.budget)+"\r\n";
        file+="; Game days between two runs of a cut one whose operation has no passes.\r\n";
        file+="every_days = "+std::to_string(spam.every_days)+"\r\n";
        file+="; Write a line to stellaris_mt.log for each one found spamming. If your modded game is slow, send that file.\r\n";
        file+=std::string("detect = ")+(spam.detect?"on":"off")+"\r\n";
        file+="; Cut the ones found spamming. off: only watch and log; the game then runs exactly as without the guard.\r\n";
        file+=std::string("cut = ")+(spam.cut?"on":"off")+"\r\n";
    }
    if(offered&Feature2::script_watch) {
        file+="[script_watch]\r\n"
              "; script_watch (in [features]) writes, every few game days, the events that cost the game most per day\r\n"
              "; to stellaris_mt_script.log, each with its mod. It only watches. If your modded game is slow, send that file.\r\n"
              "; How many events each list shows (by time, and by runs).\r\n";
        file+="top = "+std::to_string(watch.top)+"\r\n";
        file+="; Game days between two reports.\r\n";
        file+="every_days = "+std::to_string(watch.every_days)+"\r\n";
        file+="; 1 adds a sampled section: which events, scripted triggers and on_actions the main thread spends its time in,\r\n"
              "; with their mods. 0 (the default) lists events only.\r\n";
        file+="sampled = "+std::to_string(watch.sampled)+"\r\n";
    }
    if(offered&Feature2::fleet_ceiling) {
        file+="[fleet_ceiling]\r\n"
              "; No country (an AI empire, you, a Fallen Empire, a crisis, anyone) may start a new military ship once it\r\n"
              "; uses this much naval capacity. Ships it already has are never removed. 0 turns the ceiling off.\r\n";
        file+="naval_capacity = "+std::to_string(fleet.naval_capacity)+"\r\n";
    }
    return file;
}

namespace {
// True when `version` ("1.3", "1.10", "0.42") is older than 1.4, or empty (a file without the installer's line).
bool before_1_4(const std::string& version) {
    if(version.empty()) return true;
    unsigned major=0,minor=0;
    std::size_t i=0;
    while(i<version.size() && version[i]>='0' && version[i]<='9') major=major*10+static_cast<unsigned>(version[i++]-'0');
    if(i<version.size() && version[i]=='.') ++i;
    while(i<version.size() && version[i]>='0' && version[i]<='9') minor=minor*10+static_cast<unsigned>(version[i++]-'0');
    return major<1 || (major==1 && minor<4);
}
}

FeatureSet safety_reset_applied(const Settings& existing, FeatureSet offered) {
    if(!existing.valid || !before_1_4(existing.version)) return {};
    return existing.enabled&existing.named&safety_reset_features&offered&~default_features(offered);
}

FeatureSet merged_choices(const Settings& existing, FeatureSet offered) {
    const auto defaults=default_features(offered);
    if(!existing.valid) return defaults;
    FeatureSet kept=existing.named;
    if(before_1_4(existing.version)) kept=kept&~safety_reset_features;
    return ((existing.enabled&kept)|(defaults&~kept))&offered&~injector_only_features;
}
}
