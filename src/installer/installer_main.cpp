// smt_install.exe: the one executable a player runs. It carries the loader and the extension as resources
// (installer_payload.rc, written by tools\build.ps1) and installs them beside stellaris.exe (install.hpp).
//
//   smt_install                      install into the Stellaris folder it finds
//   smt_install install   [--game DIR] [--replace]
//   smt_install uninstall [--game DIR]
//   smt_install rollback  [--game DIR]
//   smt_install status    [--game DIR]
//   smt_install contents             the embedded files and their SHA-256
//   smt_install --version
//
// The exit code is install::Exit. Started by a double click, it waits for Enter before its window closes.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include "install.hpp"
#include "build_guard.hpp"
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)
#ifndef SMT_VERSION
#error "SMT_VERSION must be defined by the build (the VERSION file)"
#endif

namespace {
using namespace smt::install;

bool embedded(const wchar_t* name, PayloadFile& file) {
    HRSRC resource=FindResourceW(nullptr,name,reinterpret_cast<LPCWSTR>(RT_RCDATA));
    if(!resource) return false;
    HGLOBAL loaded=LoadResource(nullptr,resource);
    const DWORD size=SizeofResource(nullptr,resource);
    const void* data=loaded?LockResource(loaded):nullptr;
    if(!data || !size) return false;
    file.data=static_cast<const unsigned char*>(data);
    file.size=size;
    return true;
}

std::wstring full_path(const std::wstring& path) {
    wchar_t out[32768];
    const DWORD n=GetFullPathNameW(path.c_str(),32768,out,nullptr);
    std::wstring result=(n && n<32768)?std::wstring(out,n):path;
    while(result.size()>3 && (result.back()==L'\\' || result.back()==L'/')) result.pop_back();
    return result;
}
bool has_game(const std::wstring& folder) {
    const DWORD attributes=GetFileAttributesW((folder+L"\\stellaris.exe").c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES && !(attributes&FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring registry_text(HKEY root, const wchar_t* key, const wchar_t* value) {
    wchar_t text[32768];
    DWORD bytes=sizeof(text);
    if(RegGetValueW(root,key,value,RRF_RT_REG_SZ,nullptr,text,&bytes)!=ERROR_SUCCESS) return {};
    return text;
}
std::string read_small_file(const std::wstring& path) {
    std::string text;
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return text;
    LARGE_INTEGER size{};
    if(GetFileSizeEx(file,&size) && size.QuadPart<1024*1024) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got=0;
        if(!ReadFile(file,text.data(),static_cast<DWORD>(text.size()),&got,nullptr)) got=0;
        text.resize(got);
    }
    CloseHandle(file);
    return text;
}

// Where Stellaris may be: beside this installer, every Steam library, then GOG. The first folder holding
// stellaris.exe whose build is supported wins; otherwise the first holding stellaris.exe at all, so the refusal names it.
std::vector<std::wstring> candidate_folders() {
    std::vector<std::wstring> folders;
    wchar_t self[32768];
    const DWORD n=GetModuleFileNameW(nullptr,self,32768);
    if(n && n<32768) {
        std::wstring here(self,n);
        folders.push_back(here.substr(0,here.find_last_of(L"\\/")));
    }
    std::vector<std::wstring> steam_roots={registry_text(HKEY_CURRENT_USER,L"Software\\Valve\\Steam",L"SteamPath"),
                                           registry_text(HKEY_LOCAL_MACHINE,L"SOFTWARE\\WOW6432Node\\Valve\\Steam",L"InstallPath")};
    for(const auto& root:steam_roots) {
        if(root.empty()) continue;
        std::vector<std::wstring> libraries={root};
        for(const auto& library:steam_library_paths(read_small_file(root+L"\\steamapps\\libraryfolders.vdf"))) libraries.push_back(library);
        for(const auto& library:libraries) folders.push_back(library+L"\\steamapps\\common\\Stellaris");
    }
    HKEY games=nullptr;
    if(RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\WOW6432Node\\GOG.com\\Games",0,KEY_READ,&games)==ERROR_SUCCESS) {
        wchar_t id[256];
        for(DWORD i=0;;++i) {
            DWORD length=256;
            if(RegEnumKeyExW(games,i,id,&length,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS) break;
            const std::wstring key=std::wstring(L"SOFTWARE\\WOW6432Node\\GOG.com\\Games\\")+id;
            if(registry_text(HKEY_LOCAL_MACHINE,key.c_str(),L"gameName")==L"Stellaris")
                folders.push_back(registry_text(HKEY_LOCAL_MACHINE,key.c_str(),L"path"));
        }
        RegCloseKey(games);
    }
    for(auto& folder:folders) folder=full_path(folder);
    return folders;
}
std::wstring find_game() {
    std::wstring first;
    for(const auto& folder:candidate_folders()) {
        if(folder.empty() || !has_game(folder)) continue;
        if(first.empty()) first=folder;
        char hex[65];
        if(smt::sha256_file((folder+L"\\stellaris.exe").c_str(),hex) && smt::find_build(hex)) return folder;
    }
    return first;
}

// True when a process runs that executable. A stellaris.exe whose path cannot be read counts as running.
bool running(const std::wstring& executable) {
    const auto wanted=full_path(executable);
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W row{};
    row.dwSize=sizeof(row);
    bool found=false;
    for(bool more=Process32FirstW(snapshot,&row);more && !found;more=Process32NextW(snapshot,&row)) {
        if(_wcsicmp(row.szExeFile,L"stellaris.exe")!=0) continue;
        HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,row.th32ProcessID);
        if(!process) { found=true; break; }
        wchar_t path[32768];
        DWORD size=32768;
        found=!QueryFullProcessImageNameW(process,0,path,&size) || _wcsicmp(full_path(path).c_str(),wanted.c_str())==0;
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return found;
}

void print(const std::wstring& line) {
    HANDLE out=GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode=0;
    const std::wstring text=line+L"\r\n";
    DWORD written=0;
    if(GetConsoleMode(out,&mode)) { WriteConsoleW(out,text.data(),static_cast<DWORD>(text.size()),&written,nullptr); return; }
    const int n=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    std::string bytes(n>0?n:0,'\0');
    if(n>0) WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),bytes.data(),n,nullptr,nullptr);
    WriteFile(out,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr);
}
std::wstring hash_text(const PayloadFile& file) {
    char hex[65];
    if(!smt::sha256_memory(file.data,file.size,hex)) return L"(hash failed)";
    return std::wstring(hex,hex+64);
}
int finish(int code) {
    DWORD processes[2];
    if(GetConsoleProcessList(processes,2)==1) {  // our own window: a double click
        print(L"Press Enter to close.");
        wchar_t line[8];
        DWORD got=0;
        ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE),line,8,&got,nullptr);
    }
    return code;
}
int print_usage() {
    print(L"Usage: smt_install [install [--replace] | uninstall | rollback | status] [--game DIR]");
    print(L"       smt_install contents | --version");
    return finish(Exit::usage);
}
}

int wmain(int argc, wchar_t** argv) {
    Payload payload{SMT_STRINGIZE(SMT_VERSION),{L"winmm.dll",nullptr,0},{L"stellaris_mt.dll",nullptr,0}};
    if(!embedded(L"SMT_LOADER",payload.loader) || !embedded(L"SMT_EXTENSION",payload.extension)) {
        print(L"This installer is damaged: its embedded files are missing.");
        return finish(Exit::io_failure);
    }
    std::wstring command=argc>1?argv[1]:L"install";
    if(command==L"--version") { print(L"Stellaris Multithreading installer "+std::wstring(payload.version.begin(),payload.version.end())); return Exit::done; }
    if(command==L"contents") {
        print(L"version "+std::wstring(payload.version.begin(),payload.version.end()));
        print(L"winmm.dll "+std::to_wstring(payload.loader.size)+L" "+hash_text(payload.loader));
        print(L"stellaris_mt.dll "+std::to_wstring(payload.extension.size)+L" "+hash_text(payload.extension));
        return Exit::done;
    }
    std::wstring game;
    bool replace=false;
    for(int i=argc>1?2:1;i<argc;++i) {
        const std::wstring option=argv[i];
        if(option==L"--game" && i+1<argc) game=full_path(argv[++i]);
        else if(option==L"--replace" && command==L"install") replace=true;
        else return print_usage();
    }
    if(command!=L"install" && command!=L"uninstall" && command!=L"rollback" && command!=L"status") return print_usage();
    if(game.empty()) game=find_game();
    if(game.empty()) {
        print(L"Stellaris was not found. Run the installer with --game followed by the folder that holds stellaris.exe.");
        return finish(Exit::game_not_found);
    }
    wchar_t system[MAX_PATH];
    const UINT length=GetSystemDirectoryW(system,MAX_PATH);
    Environment environment{game,&smt::find_build,std::wstring(system,length<MAX_PATH?length:0),&running};
    // Each supported game build is kept in the user's Stellaris folder, for porting to the next game update.
    PWSTR documents=nullptr;
    if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents,0,nullptr,&documents)) && documents)
        environment.archive_folder=std::wstring(documents)+L"\\Paradox Interactive\\Stellaris\\stellaris_mt_exe_archive";
    if(documents) CoTaskMemFree(documents);
    Result result;
    if(command==L"install") result=install(environment,payload,replace);
    else if(command==L"uninstall") result=uninstall(environment);
    else if(command==L"rollback") result=rollback(environment);
    else result=status(environment,payload);
    for(const auto& line:result.lines) print(line);
    return finish(result.exit);
}
