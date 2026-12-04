#include "install.hpp"
#include "adapters/build_adapters.generated.hpp"
#include "build_guard.hpp"
#include "feature_names.hpp"
#include "settings_file.hpp"
#include <windows.h>
#include <algorithm>
#include <functional>

namespace smt::install {
namespace {
constexpr wchar_t loader_name[]=L"winmm.dll";
constexpr wchar_t extension_name[]=L"stellaris_mt.dll";
constexpr wchar_t settings_name[]=L"stellaris_mt.ini";
constexpr wchar_t log_name[]=L"stellaris_mt.log";
constexpr wchar_t record_name[]=L"stellaris_mt_install.txt";
constexpr wchar_t backup_name[]=L"stellaris_mt_backup";
constexpr char record_heading[]="stellaris_mt install record";
const wchar_t* const installed_names[]={loader_name,extension_name,settings_name};

std::wstring join(const std::wstring& folder, const std::wstring& name) { return folder+L"\\"+name; }
bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES; }
bool is_file(const std::wstring& path) {
    const DWORD attributes=GetFileAttributesW(path.c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES && !(attributes&FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring wide(const std::string& text) {
    if(text.empty()) return {};
    const int n=MultiByteToWideChar(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0);
    std::wstring out(n>0?n:0,L'\0');
    if(n>0) MultiByteToWideChar(CP_UTF8,0,text.data(),static_cast<int>(text.size()),out.data(),n);
    return out;
}
std::string narrow(const std::wstring& text) {
    if(text.empty()) return {};
    const int n=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    std::string out(n>0?n:0,'\0');
    if(n>0) WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),out.data(),n,nullptr,nullptr);
    return out;
}
std::string file_hash(const std::wstring& path) {
    char hex[65];
    return smt::sha256_file(path.c_str(),hex)?std::string(hex):std::string();
}
std::string memory_hash(const void* data, std::size_t size) {
    char hex[65];
    return smt::sha256_memory(data,size,hex)?std::string(hex):std::string();
}
bool read_file(const std::wstring& path, std::string& text) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok=GetFileSizeEx(file,&size) && size.QuadPart<16*1024*1024;
    if(ok) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got=0;
        ok=text.empty() || (ReadFile(file,text.data(),static_cast<DWORD>(text.size()),&got,nullptr) && got==text.size());
    }
    CloseHandle(file);
    return ok;
}
std::vector<std::wstring> files_in(const std::wstring& folder) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW row;
    HANDLE find=FindFirstFileW(join(folder,L"*").c_str(),&row);
    if(find==INVALID_HANDLE_VALUE) return names;
    do if(!(row.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)) names.emplace_back(row.cFileName);
    while(FindNextFileW(find,&row));
    FindClose(find);
    return names;
}
// Deletes a folder this installer made (backup leftovers only). True when nothing is left.
bool remove_tree(const std::wstring& folder) {
    WIN32_FIND_DATAW row;
    HANDLE find=FindFirstFileW(join(folder,L"*").c_str(),&row);
    if(find!=INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name=row.cFileName;
            if(name==L"." || name==L"..") continue;
            const auto path=join(folder,name);
            if(row.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) remove_tree(path);
            else { SetFileAttributesW(path.c_str(),FILE_ATTRIBUTE_NORMAL); DeleteFileW(path.c_str()); }
        } while(FindNextFileW(find,&row));
        FindClose(find);
    }
    return RemoveDirectoryW(folder.c_str()) || !exists(folder);
}

// The record of one installed version: what it wrote and each file's hash at that moment.
struct Record {
    std::string version;
    std::string build;
    std::vector<std::pair<std::wstring,std::string>> files;
    const std::string* hash_of(const std::wstring& name) const {
        for(const auto& [file,hash]:files) if(_wcsicmp(file.c_str(),name.c_str())==0) return &hash;
        return nullptr;
    }
};
std::string render_record(const Record& record) {
    std::string text=std::string(record_heading)+"\r\nversion "+record.version+"\r\nbuild "+record.build+"\r\n";
    for(const auto& [name,hash]:record.files) text+="file "+narrow(name)+" "+hash+"\r\n";
    return text;
}
bool parse_record(const std::string& text, Record& record) {
    std::size_t at=0,line=0;
    while(at<text.size()) {
        auto end=text.find('\n',at);
        if(end==std::string::npos) end=text.size();
        std::string row=text.substr(at,end-at);
        at=end+1;
        if(!row.empty() && row.back()=='\r') row.pop_back();
        if(row.empty()) continue;
        if(line++==0) { if(row!=record_heading) return false; continue; }
        if(row.starts_with("version ")) record.version=row.substr(8);
        else if(row.starts_with("build ")) record.build=row.substr(6);
        else if(row.starts_with("file ")) {
            const auto space=row.rfind(' ');
            if(space<=5 || row.size()-space-1!=64) return false;
            record.files.emplace_back(wide(row.substr(5,space-5)),row.substr(space+1));
        } else return false;
    }
    return line>0 && !record.version.empty() && !record.files.empty();
}
// A file this installer wrote and nobody changed since. The settings file is the player's to edit, so it always counts.
bool unchanged(const std::wstring& folder, const Record& record, const std::wstring& name) {
    if(_wcsicmp(name.c_str(),settings_name)==0) return true;
    const auto* hash=record.hash_of(name);
    return hash && file_hash(join(folder,name))==*hash;
}

// Every move, write and new folder is logged with its undo; a failure undoes them in reverse order.
class Transaction {
    std::vector<std::function<void()>> undo;
public:
    DWORD error=ERROR_SUCCESS;
    std::wstring failed;
    ~Transaction() { for(auto step=undo.rbegin();step!=undo.rend();++step) (*step)(); }
    bool fail(const std::wstring& what) { error=GetLastError(); failed=what; return false; }
    bool folder(const std::wstring& path) {
        if(exists(path)) return true;
        if(!CreateDirectoryW(path.c_str(),nullptr)) return fail(L"create folder "+path);
        undo.emplace_back([path]{ RemoveDirectoryW(path.c_str()); });
        return true;
    }
    bool move(const std::wstring& from, const std::wstring& to) {
        if(!MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_WRITE_THROUGH)) return fail(L"move "+from+L" to "+to);
        undo.emplace_back([from,to]{ MoveFileExW(to.c_str(),from.c_str(),MOVEFILE_WRITE_THROUGH); });
        return true;
    }
    // Written beside the target first and moved into place, so a half-written file never carries the real name.
    bool write(const std::wstring& path, const void* data, std::size_t size) {
        const auto staging=path+L".smt_new";
        HANDLE file=CreateFileW(staging.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE) return fail(L"write "+staging);
        DWORD written=0;
        const bool ok=(size==0 || WriteFile(file,data,static_cast<DWORD>(size),&written,nullptr)) && written==size &&
                      FlushFileBuffers(file);
        const DWORD write_error=GetLastError();
        CloseHandle(file);
        if(!ok) { DeleteFileW(staging.c_str()); SetLastError(write_error); return fail(L"write "+staging); }
        if(!MoveFileExW(staging.c_str(),path.c_str(),MOVEFILE_WRITE_THROUGH)) {
            const DWORD move_error=GetLastError();
            DeleteFileW(staging.c_str());
            SetLastError(move_error);
            return fail(L"move "+staging+L" to "+path);
        }
        undo.emplace_back([path]{ DeleteFileW(path.c_str()); });
        return true;
    }
    void commit() { undo.clear(); }
};

Result refused(int exit, std::wstring line) {
    Result result;
    result.exit=exit;
    result.lines.push_back(std::move(line));
    return result;
}
Result io_failed(const Transaction& work) {
    wchar_t text[512]=L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,nullptr,work.error,0,text,512,nullptr);
    std::wstring reason=text;
    while(!reason.empty() && (reason.back()==L'\n' || reason.back()==L'\r' || reason.back()==L' ')) reason.pop_back();
    Result result=refused(io_failure,L"Failed to "+work.failed+L": "+reason+L" (error "+std::to_wstring(work.error)+L").");
    result.lines.push_back(L"Nothing was changed: every step already taken was undone.");
    if(work.error==ERROR_ACCESS_DENIED) result.lines.push_back(L"The game folder may need administrator rights.");
    return result;
}
std::wstring supported_labels() {
    std::wstring labels;
    for(const auto* build:smt::supported_builds) {
        if(!offered_features(*build) || !build->multiplayer.routine.size) continue;
        if(!labels.empty()) labels+=L", ";
        labels+=wide(build->game_label);
    }
    return labels.empty()?std::wstring(L"none"):labels;
}

struct Game { std::wstring executable; std::string hash; const BuildAdapter* build=nullptr; };
// The game must be there, be a build this version supports (exact hash, with the multiplayer guard) and not be running.
bool check_game(const Environment& environment, Game& game, Result& result) {
    game.executable=join(environment.game,L"stellaris.exe");
    if(!is_file(game.executable)) { result=refused(game_not_found,L"No stellaris.exe in "+environment.game+L"."); return false; }
    const auto hash=file_hash(game.executable);
    if(hash.empty()) { result=refused(io_failure,L"Cannot read "+game.executable+L"."); return false; }
    game.hash=hash;
    game.build=environment.identify(hash.c_str());
    if(!game.build || !offered_features(*game.build) || !game.build->multiplayer.routine.size) {
        result=refused(unsupported_build,L"This Stellaris build is not supported (stellaris.exe SHA-256 "+wide(hash.substr(0,16))+
                       L"...). Supported: "+supported_labels()+L". Nothing was changed.");
        return false;
    }
    if(environment.game_running(game.executable)) {
        result=refused(game_running,L"Stellaris is running. Close the game and try again. Nothing was changed.");
        return false;
    }
    return true;
}
bool read_record(const std::wstring& path, Record& record) {
    std::string text;
    return read_file(path,text) && parse_record(text,record);
}
// The executable archive: a copy of each supported game build, kept outside the game folder. A game update overwrites
// stellaris.exe, and porting the extension to the new build needs the old one, which Steam may no longer offer. Copied
// once per build (through a temporary name, then a rename); never a reason for the install to fail.
void archive_game(const Environment& environment, const Game& game, Result& result) {
    if(environment.archive_folder.empty() || !game.build) return;
    const auto target=join(environment.archive_folder,wide(game.build->id)+L".exe");
    if(exists(target)) return;
    const auto parent=environment.archive_folder.substr(0,environment.archive_folder.find_last_of(L"\\/"));
    if(!exists(parent)) return;  // no Stellaris user folder: nothing to keep it beside
    if(!exists(environment.archive_folder) && !CreateDirectoryW(environment.archive_folder.c_str(),nullptr)) {
        result.lines.push_back(L"The game build could not be archived in "+environment.archive_folder+L" (the install is complete).");
        return;
    }
    const auto partial=target+L".partial";
    if(!CopyFileW(game.executable.c_str(),partial.c_str(),FALSE) || file_hash(partial)!=game.hash ||
       !MoveFileExW(partial.c_str(),target.c_str(),0)) {
        DeleteFileW(partial.c_str());
        result.lines.push_back(L"The game build could not be archived as "+target+L" (the install is complete).");
        return;
    }
    result.lines.push_back(L"Archived this game build as "+target+L" (kept for porting to the next game update).");
}
}

Result install(const Environment& environment, const Payload& payload, bool replace_foreign) {
    Result result;
    Game game;
    if(!check_game(environment,game,result)) return result;
    if(_wcsicmp(environment.system_folder.c_str(),forwarded_system_folder)!=0)
        return refused(unsupported_system,L"Windows is installed in "+environment.system_folder+L"; the loader needs "+
                       forwarded_system_folder+L". Nothing was changed.");
    const auto& folder=environment.game;
    const auto record_path=join(folder,record_name);
    const auto backup=join(folder,backup_name);
    const auto original=join(backup,L"original");
    const auto previous=join(backup,L"previous");
    Record current;
    const bool upgrading=exists(record_path);
    if(upgrading && !read_record(record_path,current))
        return refused(damaged_record,record_path+L" cannot be read. Remove the installed files by hand. Nothing was changed.");
    if(!upgrading && exists(backup))
        return refused(damaged_record,backup+L" exists without an install record. Move it out of the game folder first. Nothing was changed.");
    if(upgrading && current.version==payload.version && unchanged(folder,current,loader_name) &&
       unchanged(folder,current,extension_name) &&
       *current.hash_of(loader_name)==memory_hash(payload.loader.data,payload.loader.size) &&
       *current.hash_of(extension_name)==memory_hash(payload.extension.data,payload.extension.size)) {
        result.lines.push_back(L"Stellaris Multithreading "+wide(payload.version)+L" is already installed in "+folder+L". Nothing was changed.");
        archive_game(environment,game,result);
        return result;
    }
    // Files that are not ours: anything at our names on a fresh install; on an upgrade, an installed file someone replaced.
    std::vector<std::wstring> foreign;
    for(const auto* name:installed_names) {
        const auto path=join(folder,name);
        if(!exists(path)) continue;
        if(!is_file(path)) return refused(foreign_files,path+L" is a folder. Nothing was changed.");
        if(!upgrading || !unchanged(folder,current,name)) foreign.emplace_back(name);
    }
    if(!foreign.empty() && !replace_foreign) {
        result.exit=foreign_files;
        for(const auto& name:foreign) result.lines.push_back(name+L" in the game folder belongs to another program.");
        result.lines.push_back(L"Run the installer with --replace to move it aside (uninstall puts it back). Nothing was changed.");
        return result;
    }
    for(const auto& name:foreign)
        if(exists(join(original,name)))
            return refused(foreign_files,join(original,name)+L" already holds a saved file. Nothing was changed.");
    Settings existing;
    std::string text;
    if(read_file(join(folder,settings_name),text)) existing=parse_settings(text);
    const auto offered=offered_features(*game.build);
    const auto choices=merged_choices(existing,offered);
    // The report names the features an upgrade from before 1.4 turned off (settings_file.hpp, safety_reset_features).
    const auto reset=safety_reset_applied(existing,offered);
    const auto settings=render_settings(offered,choices,payload.version,existing.valid?existing.spam:SpamGuardSettings{},
                                        existing.valid?existing.watch:ScriptWatchSettings{},
                                        existing.valid?existing.fleet:FleetCeilingSettings{});

    Transaction work;
    if(!work.folder(backup)) return io_failed(work);
    const auto superseded=join(backup,L"previous.superseded");
    if(upgrading) {
        if(exists(previous) && !work.move(previous,superseded)) return io_failed(work);
        if(!work.folder(previous)) return io_failed(work);
        for(const auto* name:installed_names) {
            const auto path=join(folder,name);
            const bool theirs=std::find(foreign.begin(),foreign.end(),name)!=foreign.end();
            if(exists(path) && !theirs && !work.move(path,join(previous,name))) return io_failed(work);
        }
        if(!work.move(record_path,join(previous,record_name))) return io_failed(work);
    }
    if(!foreign.empty() && !work.folder(original)) return io_failed(work);
    for(const auto& name:foreign) if(!work.move(join(folder,name),join(original,name))) return io_failed(work);
    Record record{payload.version,game.build->id,{}};
    const struct { const wchar_t* name; const void* data; std::size_t size; } files[]={
        {loader_name,payload.loader.data,payload.loader.size},
        {extension_name,payload.extension.data,payload.extension.size},
        {settings_name,settings.data(),settings.size()}};
    for(const auto& file:files) {
        if(!work.write(join(folder,file.name),file.data,file.size)) return io_failed(work);
        record.files.emplace_back(file.name,memory_hash(file.data,file.size));
    }
    const auto record_text=render_record(record);
    if(!work.write(record_path,record_text.data(),record_text.size())) return io_failed(work);
    work.commit();
    if(exists(superseded)) remove_tree(superseded);

    unsigned on=0,total=0;
    for(const auto& feature:feature_names)
        if((offered&feature.bit) && !(feature.bit&injector_only_features)) { ++total; on+=static_cast<bool>(choices&feature.bit); }
    result.lines.push_back(L"Installed Stellaris Multithreading "+wide(payload.version)+L" for "+wide(game.build->game_label)+L" in "+folder+L".");
    if(reset) {
        std::string names;
        for(const auto& feature:feature_names)
            if(reset&feature.bit) { if(!names.empty()) names+=", "; names+=feature.name; }
        result.lines.push_back(L"Your settings were from before 1.4: "+wide(names)+L" now start off (a race with the engine, or "
                               L"no measurable gain). Turn one back on in stellaris_mt.ini if you want it.");
    }
    result.lines.push_back(L"Features on: "+std::to_wstring(on)+L" of "+std::to_wstring(total)+L" (stellaris_mt.ini).");
    if(upgrading) result.lines.push_back(L"Version "+wide(current.version)+L" is kept; the rollback command restores it.");
    for(const auto& name:foreign) result.lines.push_back(L"Moved aside: "+name+L" (uninstall puts it back).");
    result.lines.push_back(L"Start Stellaris as usual. Single-player only: a multiplayer session runs the unmodified game.");
    archive_game(environment,game,result);
    return result;
}

Result uninstall(const Environment& environment) {
    const auto& folder=environment.game;
    const auto record_path=join(folder,record_name);
    const auto backup=join(folder,backup_name);
    const auto original=join(backup,L"original");
    Record record;
    if(!exists(record_path)) return refused(not_installed,L"Stellaris Multithreading is not installed in "+folder+L".");
    if(!read_record(record_path,record))
        return refused(damaged_record,record_path+L" cannot be read. Remove the installed files by hand. Nothing was changed.");
    if(environment.game_running(join(folder,L"stellaris.exe")))
        return refused(game_running,L"Stellaris is running. Close the game and try again. Nothing was changed.");
    Result result;
    Transaction work;
    const auto removing=join(backup,L"removing");
    if(!work.folder(backup) || !work.folder(removing)) return io_failed(work);
    std::vector<std::wstring> kept;
    for(const auto& [name,hash]:record.files) {
        const auto path=join(folder,name);
        if(!exists(path)) continue;
        if(!unchanged(folder,record,name)) { kept.push_back(name); continue; }
        if(!work.move(path,join(removing,name))) return io_failed(work);
    }
    if(is_file(join(folder,log_name)) && !work.move(join(folder,log_name),join(removing,log_name))) return io_failed(work);
    if(!work.move(record_path,join(removing,record_name))) return io_failed(work);
    std::vector<std::wstring> restored,stranded;
    for(const auto& name:files_in(original)) {
        if(exists(join(folder,name))) { stranded.push_back(name); continue; }
        if(!work.move(join(original,name),join(folder,name))) return io_failed(work);
        restored.push_back(name);
    }
    const auto previous=join(backup,L"previous");
    if(exists(previous) && !work.move(previous,join(removing,L"previous"))) return io_failed(work);
    work.commit();
    remove_tree(removing);
    if(files_in(original).empty()) RemoveDirectoryW(original.c_str());
    RemoveDirectoryW(backup.c_str());

    result.lines.push_back(L"Uninstalled Stellaris Multithreading "+wide(record.version)+L" from "+folder+L".");
    for(const auto& name:restored) result.lines.push_back(L"Put back: "+name+L".");
    for(const auto& name:kept) result.lines.push_back(name+L" was changed by another program after the install and was left in place.");
    for(const auto& name:stranded) result.lines.push_back(L"The saved "+name+L" stays in "+original+L": a file of that name is in the game folder.");
    return result;
}

Result rollback(const Environment& environment) {
    const auto& folder=environment.game;
    const auto record_path=join(folder,record_name);
    const auto previous=join(join(folder,backup_name),L"previous");
    Record record,earlier;
    if(!exists(record_path)) return refused(not_installed,L"Stellaris Multithreading is not installed in "+folder+L".");
    if(!read_record(record_path,record))
        return refused(damaged_record,record_path+L" cannot be read. Remove the installed files by hand. Nothing was changed.");
    if(!exists(join(previous,record_name))) {
        Result result=uninstall(environment);
        if(result.exit==done) result.lines.insert(result.lines.begin(),L"No earlier version is kept, so rollback restores the game as it was before the install.");
        return result;
    }
    if(!read_record(join(previous,record_name),earlier))
        return refused(damaged_record,join(previous,record_name)+L" cannot be read. Nothing was changed.");
    if(environment.game_running(join(folder,L"stellaris.exe")))
        return refused(game_running,L"Stellaris is running. Close the game and try again. Nothing was changed.");
    for(const auto& [name,hash]:record.files)
        if(exists(join(folder,name)) && !unchanged(folder,record,name))
            return refused(foreign_files,name+L" was changed by another program after the install. Nothing was changed.");
    Transaction work;
    const auto removing=join(join(folder,backup_name),L"removing");
    if(!work.folder(removing)) return io_failed(work);
    for(const auto& [name,hash]:record.files)
        if(exists(join(folder,name)) && !work.move(join(folder,name),join(removing,name))) return io_failed(work);
    if(is_file(join(folder,log_name)) && !work.move(join(folder,log_name),join(removing,log_name))) return io_failed(work);
    if(!work.move(record_path,join(removing,record_name))) return io_failed(work);
    for(const auto& name:files_in(previous))
        if(!work.move(join(previous,name),join(folder,name))) return io_failed(work);
    work.commit();
    RemoveDirectoryW(previous.c_str());
    remove_tree(removing);
    Result result;
    result.lines.push_back(L"Rolled back Stellaris Multithreading from "+wide(record.version)+L" to "+wide(earlier.version)+L" in "+folder+L".");
    return result;
}

Result status(const Environment& environment, const Payload& payload) {
    Result result;
    const auto& folder=environment.game;
    result.lines.push_back(L"Installer version: "+wide(payload.version)+L".");
    result.lines.push_back(L"Game folder: "+folder+L".");
    const auto executable=join(folder,L"stellaris.exe");
    if(!is_file(executable)) { result.exit=game_not_found; result.lines.push_back(L"No stellaris.exe there."); return result; }
    const auto hash=file_hash(executable);
    const auto* build=hash.empty()?nullptr:environment.identify(hash.c_str());
    result.lines.push_back(build?L"Game build: "+wide(build->game_label)+L" (supported).":
                                 L"Game build: not supported (SHA-256 "+wide(hash.substr(0,16))+L"...).");
    Record record;
    const auto record_path=join(folder,record_name);
    if(!exists(record_path)) { result.exit=not_installed; result.lines.push_back(L"Installed: no."); return result; }
    if(!read_record(record_path,record)) { result.exit=damaged_record; result.lines.push_back(L"Installed: the install record cannot be read."); return result; }
    result.lines.push_back(L"Installed: version "+wide(record.version)+L".");
    for(const auto& [name,hash_at_install]:record.files) {
        const auto path=join(folder,name);
        const wchar_t* state=!exists(path)?L"missing":unchanged(folder,record,name)?L"as installed":L"changed by another program";
        result.lines.push_back(L"  "+name+L": "+state+L".");
    }
    Record earlier;
    if(read_record(join(join(join(folder,backup_name),L"previous"),record_name),earlier))
        result.lines.push_back(L"Rollback available to version "+wide(earlier.version)+L".");
    for(const auto& name:files_in(join(join(folder,backup_name),L"original")))
        result.lines.push_back(L"Saved for uninstall: "+name+L".");
    return result;
}

std::vector<std::wstring> steam_library_paths(const std::string& vdf) {
    std::vector<std::wstring> paths;
    std::size_t at=0;
    while((at=vdf.find("\"path\"",at))!=std::string::npos) {
        at+=6;
        const auto open=vdf.find('"',at);
        if(open==std::string::npos) break;
        std::string value;
        std::size_t i=open+1;
        for(;i<vdf.size() && vdf[i]!='"';++i) {
            if(vdf[i]=='\\' && i+1<vdf.size()) ++i;  // VDF escapes: \\ and \"
            value+=vdf[i];
        }
        if(i>=vdf.size()) break;
        paths.push_back(wide(value));
        at=i+1;
    }
    return paths;
}
}
