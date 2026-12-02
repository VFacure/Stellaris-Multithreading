// The installer on fake game folders (a dummy stellaris.exe in a temporary folder; never the real game):
// unknown builds, running games, foreign files and an unsupported system folder are refused with nothing changed;
// install, upgrade, rollback and uninstall leave exactly the files they promise, byte for byte; a failure part-way
// through is undone completely. The real build table is used, with the dummy's hash standing in for 4.6.0's.
#include "installer/install.hpp"
#include "build_guard.hpp"
#include "feature_names.hpp"
#include "settings_file.hpp"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

using namespace smt::install;
static int failures=0;
static void check(bool ok,const std::string& why){ if(!ok){ std::fprintf(stderr,"FAIL: %s\n",why.c_str()); ++failures; } }

static std::string dummy_hash;
static const smt::BuildAdapter* stand_in=nullptr;
static const smt::BuildAdapter* identify(const char* sha256) { return dummy_hash==sha256?stand_in:smt::find_build(sha256); }
static bool game_is_running=false;
static bool running(const std::wstring&) { return game_is_running; }

static std::wstring join(const std::wstring& a,const std::wstring& b) { return a+L"\\"+b; }
static bool exists_path(const std::wstring& path) { return GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES; }
static void write(const std::wstring& path,const std::string& bytes) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    DWORD written=0;
    WriteFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr);
    CloseHandle(file);
}
static std::string read(const std::wstring& path) {
    std::string text;
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    if(file==INVALID_HANDLE_VALUE) return "<missing>";
    char buffer[65536]; DWORD got=0;
    while(ReadFile(file,buffer,sizeof(buffer),&got,nullptr) && got) text.append(buffer,got);
    CloseHandle(file);
    return text;
}
// Every file and folder under `folder`, with its content, so two moments can be compared byte for byte.
static void snapshot(const std::wstring& folder,const std::wstring& prefix,std::map<std::wstring,std::string>& out) {
    WIN32_FIND_DATAW row;
    HANDLE find=FindFirstFileW(join(folder,L"*").c_str(),&row);
    if(find==INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name=row.cFileName;
        if(name==L"." || name==L"..") continue;
        if(row.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) { out[prefix+name+L"\\"]="<folder>"; snapshot(join(folder,name),prefix+name+L"\\",out); }
        else out[prefix+name]=read(join(folder,name));
    } while(FindNextFileW(find,&row));
    FindClose(find);
}
static std::map<std::wstring,std::string> snapshot(const std::wstring& folder) { std::map<std::wstring,std::string> out; snapshot(folder,L"",out); return out; }
static void remove_tree(const std::wstring& folder) {
    WIN32_FIND_DATAW row;
    HANDLE find=FindFirstFileW(join(folder,L"*").c_str(),&row);
    if(find!=INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name=row.cFileName;
            if(name==L"." || name==L"..") continue;
            if(row.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) remove_tree(join(folder,name));
            else DeleteFileW(join(folder,name).c_str());
        } while(FindNextFileW(find,&row));
        FindClose(find);
    }
    RemoveDirectoryW(folder.c_str());
}
static std::string narrow(const std::wstring& text) { std::string out; for(wchar_t c:text) out+=c<128?static_cast<char>(c):'?'; return out; }
static std::string describe(const Result& result) {
    std::string text="exit "+std::to_string(result.exit);
    for(const auto& line:result.lines) text+=" | "+narrow(line);
    return text;
}
static bool mentions(const Result& result,const wchar_t* words) {
    for(const auto& line:result.lines) if(line.find(words)!=std::wstring::npos) return true;
    return false;
}

static const std::string loader_v1="loader version one",extension_v1="extension version one";
static const std::string loader_v2="loader version two!",extension_v2="extension version two!";
static Payload payload(const char* version,const std::string& loader,const std::string& extension) {
    return {version,{L"winmm.dll",reinterpret_cast<const unsigned char*>(loader.data()),loader.size()},
                    {L"stellaris_mt.dll",reinterpret_cast<const unsigned char*>(extension.data()),extension.size()}};
}

int main() {
    stand_in=smt::find_build_id("4_6_0_6b23d65a");
    check(stand_in && stand_in->multiplayer.routine.size,"the 4.6.0 adapter exists and has the multiplayer guard");
    if(!stand_in) return 1;
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH,temp);
    const std::wstring root=std::wstring(temp)+L"smt_installer_test_"+std::to_wstring(GetCurrentProcessId());
    remove_tree(root);
    CreateDirectoryW(root.c_str(),nullptr);
    const std::wstring game=join(root,L"Stellaris");
    const std::string executable="fake stellaris.exe, not a game";
    auto fresh_game=[&]{
        remove_tree(game);
        CreateDirectoryW(game.c_str(),nullptr);
        write(join(game,L"stellaris.exe"),executable);
        write(join(game,L"steam_api64.dll"),"a game file the installer must never touch");
        CreateDirectoryW(join(game,L"common").c_str(),nullptr);
        write(join(game,L"common\\defines.txt"),"script the installer must never touch");
    };
    char hex[65];
    smt::sha256_memory(executable.data(),executable.size(),hex);
    dummy_hash=hex;
    // The user's Stellaris folder, with the executable archive inside it (created by the first install).
    const std::wstring user_folder=join(root,L"Documents\\Paradox Interactive\\Stellaris");
    CreateDirectoryW(join(root,L"Documents").c_str(),nullptr);
    CreateDirectoryW(join(root,L"Documents\\Paradox Interactive").c_str(),nullptr);
    CreateDirectoryW(user_folder.c_str(),nullptr);
    const std::wstring archive=join(user_folder,L"stellaris_mt_exe_archive");
    Environment environment{game,&identify,L"C:\\Windows\\System32",&running};
    environment.archive_folder=archive;
    const auto v1=payload("0.01",loader_v1,extension_v1),v2=payload("0.02",loader_v2,extension_v2);

    // Refusals change nothing.
    fresh_game();
    auto before=snapshot(game);
    write(join(game,L"stellaris.exe"),"another build");
    auto result=install(environment,v1,true);
    check(result.exit==unsupported_build && mentions(result,L"4.6.0") && snapshot(game).size()==before.size(),"unknown build refused, naming the supported one: "+describe(result));
    write(join(game,L"stellaris.exe"),executable);
    check(snapshot(game)==before,"unknown build: nothing changed");
    game_is_running=true;
    result=install(environment,v1,true);
    check(result.exit==Exit::game_running && snapshot(game)==before,"running game refused, nothing changed: "+describe(result));
    game_is_running=false;
    result=install({game,&identify,L"D:\\Windows\\System32",&running},v1,true);
    check(result.exit==unsupported_system && snapshot(game)==before,"system folder elsewhere refused, nothing changed: "+describe(result));
    result=install({join(root,L"nowhere"),&identify,L"C:\\Windows\\System32",&running},v1,true);
    check(result.exit==game_not_found,"a folder without stellaris.exe is refused: "+describe(result));
    check(uninstall(environment).exit==not_installed && rollback(environment).exit==not_installed,"uninstall and rollback refuse when not installed");

    // Fresh install: three files and the record; the settings are the build's defaults; nothing else changes.
    result=install(environment,v1,false);
    check(result.exit==done,"fresh install: "+describe(result));
    auto after=snapshot(game);
    check(after[L"winmm.dll"]==loader_v1 && after[L"stellaris_mt.dll"]==extension_v1,"fresh install writes the loader and the extension");
    const auto settings=smt::parse_settings(after[L"stellaris_mt.ini"]);
    const auto stand_in_offers=smt::offered_features(*stand_in);
    // The developer tools and the unvalidated features are off in a fresh install, so the file does not list them.
    check(settings.valid && settings.named==(stand_in_offers&~smt::injector_only_features&~smt::unlisted_features) &&
          settings.enabled==smt::default_features(stand_in_offers),
          "fresh install lists every offered feature a player can start, unlisted ones left out, with the release defaults");
    check(after.count(L"stellaris_mt_install.txt")==1 && after.size()==before.size()+5,"fresh install adds the three files, the record and the backup folder only");
    for(const auto& [name,content]:before) check(after[name]==content,"fresh install leaves "+narrow(name)+" untouched");
    // The executable archive: the supported build's stellaris.exe, kept once, byte for byte, beside the game's user folder.
    const auto archived=snapshot(archive);
    const auto archived_name=std::wstring(L"4_6_0_6b23d65a.exe");
    check(mentions(result,L"Archived") && archived.size()==1 && archived.count(archived_name) && archived.at(archived_name)==executable,
          "fresh install archives the game build as <build id>.exe: "+describe(result));
    {
        const auto again=install(environment,v1,false);
        check(again.exit==done && snapshot(game)==after,"installing the same version again changes nothing");
        check(!mentions(again,L"Archived") && snapshot(archive)==archived,"an archived build is not copied again");
    }
    {
        Environment elsewhere=environment;
        elsewhere.archive_folder=join(root,L"No Documents\\Paradox Interactive\\Stellaris\\stellaris_mt_exe_archive");
        const auto quiet=install(elsewhere,v1,false);
        check(quiet.exit==done && !mentions(quiet,L"Archived") && !exists_path(join(root,L"No Documents")),
              "without the Stellaris user folder nothing is archived and the install still succeeds");
    }

    // Upgrade keeps the player's choices and the previous version; rollback restores it byte for byte.
    std::string edited=after[L"stellaris_mt.ini"];
    const auto at=edited.find("weekly_ai = on");
    check(at!=std::string::npos,"weekly_ai is on by default");
    edited.replace(at,14,"weekly_ai = off");
    check(settings.spam.threshold==64 && settings.spam.budget==2 && settings.spam.every_days==30,"fresh install writes the spam guard's defaults");
    const auto threshold_at=edited.find("threshold = 64");
    check(threshold_at!=std::string::npos,"the spam guard's threshold is written");
    if(threshold_at!=std::string::npos) edited.replace(threshold_at,14,"threshold = 200");
    write(join(game,L"stellaris_mt.ini"),edited);
    write(join(game,L"stellaris_mt.log"),"a log from the last game start");
    const auto v1_state=snapshot(game);
    result=install(environment,v2,false);
    check(result.exit==done && mentions(result,L"0.01"),"upgrade: "+describe(result));
    auto upgraded=snapshot(game);
    check(upgraded[L"winmm.dll"]==loader_v2 && upgraded[L"stellaris_mt.dll"]==extension_v2,"upgrade writes the new version");
    const auto kept=smt::parse_settings(upgraded[L"stellaris_mt.ini"]);
    check(kept.valid && !(kept.enabled&smt::weekly_ai) && (kept.enabled&smt::tick_batch),"upgrade keeps the player's off");
    check(kept.spam.threshold==200 && kept.spam.budget==2,"upgrade keeps the player's spam guard numbers");
    check(upgraded[L"stellaris_mt_backup\\previous\\winmm.dll"]==loader_v1 && upgraded[L"stellaris_mt_backup\\previous\\stellaris_mt.ini"]==edited,
          "upgrade keeps the previous version's files");
    result=rollback(environment);
    check(result.exit==done && mentions(result,L"0.01"),"rollback: "+describe(result));
    auto rolled=snapshot(game);
    auto expected=v1_state;
    expected.erase(L"stellaris_mt.log");  // the log belongs to a game start, not to a version
    check(rolled==expected,"rollback restores the previous version byte for byte, with the player's settings");

    // A second upgrade replaces the one kept previous version.
    check(install(environment,v2,false).exit==done,"upgrade again");
    const auto v3=payload("0.03","loader three","extension three");
    check(install(environment,v3,false).exit==done,"upgrade to a third version");
    after=snapshot(game);
    check(after[L"stellaris_mt_backup\\previous\\winmm.dll"]==loader_v2 && after.count(L"stellaris_mt_backup\\previous.superseded\\")==0,
          "only one previous version is kept");

    // Uninstall: the game folder is exactly as it was before the first install.
    result=uninstall(environment);
    check(result.exit==done,"uninstall: "+describe(result));
    check(snapshot(game)==before,"uninstall leaves the folder exactly as before the install");

    // A foreign winmm.dll: refused without --replace; with it, moved aside and put back by uninstall.
    write(join(game,L"winmm.dll"),"another mod's loader");
    const auto with_foreign=snapshot(game);
    result=install(environment,v1,false);
    check(result.exit==foreign_files && mentions(result,L"--replace") && snapshot(game)==with_foreign,"foreign winmm.dll refused, nothing changed: "+describe(result));
    result=install(environment,v1,true);
    check(result.exit==done && mentions(result,L"Moved aside"),"foreign winmm.dll replaced: "+describe(result));
    check(snapshot(game)[L"stellaris_mt_backup\\original\\winmm.dll"]=="another mod's loader","the foreign file is saved");
    check(rollback(environment).exit==done && snapshot(game)==with_foreign,"rollback with no earlier version puts the foreign file back");

    // A loader replaced by another program after the install is never deleted.
    check(install(environment,v1,true).exit==done,"install over the foreign file again");
    write(join(game,L"winmm.dll"),"replaced later by another program");
    result=uninstall(environment);
    check(result.exit==done && mentions(result,L"left in place") && read(join(game,L"winmm.dll"))=="replaced later by another program",
          "uninstall leaves a changed loader in place: "+describe(result));
    check(read(join(game,L"stellaris_mt_backup\\original\\winmm.dll"))=="another mod's loader","the saved file stays saved when its name is taken");
    fresh_game();
    before=snapshot(game);

    // A failure part-way through an upgrade is undone completely: stellaris_mt.dll is held open by another program.
    check(install(environment,v1,false).exit==done,"install before the failure case");
    const auto installed=snapshot(game);
    HANDLE held=CreateFileW(join(game,L"stellaris_mt.dll").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    result=install(environment,v2,false);
    CloseHandle(held);
    check(result.exit==io_failure && mentions(result,L"undone"),"a held file fails the upgrade: "+describe(result));
    check(snapshot(game)==installed,"the failed upgrade is undone byte for byte");
    held=CreateFileW(join(game,L"winmm.dll").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    result=uninstall(environment);
    CloseHandle(held);
    check(result.exit==io_failure && snapshot(game)==installed,"a failed uninstall is undone byte for byte: "+describe(result));
    check(uninstall(environment).exit==done && snapshot(game)==before,"uninstall after the failures");

    // Status reports what is there.
    check(status(environment,v1).exit==not_installed,"status: not installed");
    check(install(environment,v1,false).exit==done,"install for status");
    result=status(environment,v1);
    check(result.exit==done && mentions(result,L"version 0.01") && mentions(result,L"as installed"),"status: installed "+describe(result));
    check(uninstall(environment).exit==done,"final uninstall");

    // Steam's library list.
    const auto libraries=steam_library_paths("\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"C:\\\\Program Files (x86)\\\\Steam\"\n\t}\n"
                                             "\t\"1\"\n\t{\n\t\t\"path\"\t\t\"D:\\\\SteamLibrary\"\n\t\t\"label\"\t\t\"\"\n\t}\n}\n");
    check(libraries.size()==2 && libraries[0]==L"C:\\Program Files (x86)\\Steam" && libraries[1]==L"D:\\SteamLibrary","Steam library paths are read and unescaped");

    remove_tree(root);
    if(failures) return 1;
    std::printf("installer: refusals, install, upgrade, rollback, uninstall, foreign files and undone failures passed on a fake game folder\n");
    return 0;
}
