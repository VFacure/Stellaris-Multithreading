#include "settings_file.hpp"
#include "feature_names.hpp"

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
    bool in_features=false;
    std::size_t number=0;
    while(!text.empty()) {
        const auto end=text.find('\n');
        std::string_view line=trim(text.substr(0,end));
        text=end==std::string_view::npos?std::string_view{}:text.substr(end+1);
        ++number;
        if(line.empty() || line.front()==';' || line.front()=='#') continue;
        if(line.front()=='[') {
            if(line!="[features]") return refuse(settings,number,"unknown section "+std::string(line));
            in_features=true;
            continue;
        }
        if(!in_features) return refuse(settings,number,"a setting before the [features] section");
        const auto equals=line.find('=');
        if(equals==std::string_view::npos) return refuse(settings,number,"not a 'name = on|off' line");
        const auto name=trim(line.substr(0,equals));
        const auto value=trim(line.substr(equals+1));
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

std::string render_settings(FeatureSet offered, FeatureSet enabled, std::string_view version) {
    std::string file="; Stellaris Multithreading ";
    file+=version;
    file+=". The game reads this file when it starts; restart the game after a change.\r\n[features]\r\n";
    for(const auto& feature:feature_names) {
        if(!(offered&feature.bit) || (feature.bit&injector_only_features)) continue;
        file+=feature.name;
        file+=(enabled&feature.bit)?" = on\r\n":" = off\r\n";
    }
    return file;
}

FeatureSet merged_choices(const Settings& existing, FeatureSet offered) {
    const auto defaults=default_features(offered);
    if(!existing.valid) return defaults;
    return ((existing.enabled&existing.named)|(defaults&~existing.named))&offered&~injector_only_features;
}
}
