// The loader (winmm.dll) in a stand-in game, in temporary folders; never the real game.
//
// Usage: loader_test BUILD_DIRECTORY\winmm.dll
// The loader's folder holds winmm.dll (the loader), stellaris_mt.dll (the real extension), loader_msvc_host.exe,
// loader_host.exe and loader_fake_extension.dll (tests/loader_msvc_host.cpp, tests/loader_host.cpp,
// tests/loader_fake_extension.cpp).
//
// The main stand-in, loader_msvc_host.exe, starts like the game: Microsoft's start-up stub, then a runtime start that
// creates its heap, then WinMain. Its stand-in extension allocates through it as it starts.
//
// What it shows: every winmm export of this machine resolves through the loader to the system copy; in a host named
// stellaris.exe the loader starts the extension with exactly the features stellaris_mt.ini turns on, after the host's
// runtime has started (an allocation through the host works) and with the entry point's and WinMain's bytes already put
// back, and WinMain gets its own arguments; a missing or invalid settings file, a missing extension or one of another
// version start nothing; a host whose start the loader does not recognise starts nothing and says so; a host with
// another name is left alone; the real extension refuses the stand-in game as an unknown build. In every case the host
// runs to the end. A loader that starts the extension at the entry point (the I10 crash) fails here: the host dies with
// an access violation in RtlAllocateHeap.
//
// All or nothing: whenever nothing is started, the player is warned (each case's warning goes to a file through
// SMT_WARNING_FILE, so no window ever opens): a start that reports a refusal (an unknown build, a feature that could
// not start) or fewer features than it was asked for (then turned off whole). The stable loader (winmm_stable.dll)
// starts the build's fixed set through SMT_InitializeStable and never reads the settings file, even an invalid one.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "smt_api.hpp"
#include <cstdio>
#include <map>
#include <string>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)

static int failures=0;
static void check(bool ok,const std::string& why){ if(!ok){ std::fprintf(stderr,"FAIL: %s\n",why.c_str()); ++failures; } }

static std::wstring join(const std::wstring& a,const std::wstring& b) { return a+L"\\"+b; }
static std::string read(const std::wstring& path) {
    std::string text;
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    if(file==INVALID_HANDLE_VALUE) return {};
    char buffer[8192]; DWORD got=0;
    while(ReadFile(file,buffer,sizeof(buffer),&got,nullptr) && got) text.append(buffer,got);
    CloseHandle(file);
    return text;
}
static void write(const std::wstring& path,const std::string& text) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,0,nullptr);
    DWORD written=0;
    WriteFile(file,text.data(),static_cast<DWORD>(text.size()),&written,nullptr);
    CloseHandle(file);
}
static void remove_tree(const std::wstring& folder) {
    WIN32_FIND_DATAW row;
    HANDLE find=FindFirstFileW(join(folder,L"*").c_str(),&row);
    if(find!=INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name=row.cFileName;
            if(name==L"." || name==L"..") continue;
            if(row.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) remove_tree(join(folder,name)); else DeleteFileW(join(folder,name).c_str());
        } while(FindNextFileW(find,&row));
        FindClose(find);
    }
    RemoveDirectoryW(folder.c_str());
}

struct Run {
    DWORD exit=~0u; std::map<std::string,std::string> facts; std::string log; bool has_log=false; std::string warning;
    std::string start; bool has_start=false;   // stellaris_mt_start.txt, the start report
    std::string console;                       // the console's command line (a case run with SMT_CONSOLE_FILE)
};
struct Case {
    const char* name;
    const wchar_t* host_name;      // what the stand-in game is called
    const wchar_t* extension;      // which DLL becomes stellaris_mt.dll, or nullptr for none
    const char* settings;          // stellaris_mt.ini, or nullptr for none
    const char* fake_version;      // SMT_FAKE_VERSION, or nullptr
    const wchar_t* host=L"loader_msvc_host.exe";  // which stand-in game
    const wchar_t* loader=L"winmm.dll";           // which loader becomes winmm.dll
    const char* fake_status=nullptr;              // SMT_FAKE_STATUS, or nullptr
    const char* fake_partial=nullptr;             // SMT_FAKE_PARTIAL, or nullptr
    bool console=false;  // the start-up console's command goes to a file (SMT_CONSOLE_FILE) instead of SMT_NO_CONSOLE
};

static Run run(const std::wstring& build,const std::wstring& root,const Case& c) {
    const std::wstring folder=join(root,std::wstring(c.name,c.name+std::char_traits<char>::length(c.name)));
    remove_tree(folder);
    CreateDirectoryW(folder.c_str(),nullptr);
    CopyFileW(join(build,c.host).c_str(),join(folder,c.host_name).c_str(),FALSE);
    CopyFileW(join(build,c.loader).c_str(),join(folder,L"winmm.dll").c_str(),FALSE);
    if(c.extension) CopyFileW(join(build,c.extension).c_str(),join(folder,L"stellaris_mt.dll").c_str(),FALSE);
    if(c.settings) write(join(folder,L"stellaris_mt.ini"),c.settings);
    SetEnvironmentVariableA("SMT_FAKE_VERSION",c.fake_version);
    SetEnvironmentVariableA("SMT_FAKE_STATUS",c.fake_status);
    SetEnvironmentVariableA("SMT_FAKE_PARTIAL",c.fake_partial);
    wchar_t stray[MAX_PATH];
    GetEnvironmentVariableW(L"SMT_WARNING_FILE",stray,MAX_PATH);
    SetEnvironmentVariableW(L"SMT_WARNING_FILE",join(folder,L"warning.txt").c_str());
    // A console case records the console's command line instead of opening it; every other case suppresses it.
    if(c.console) {
        SetEnvironmentVariableW(L"SMT_NO_CONSOLE",nullptr);
        SetEnvironmentVariableW(L"SMT_CONSOLE_FILE",join(folder,L"console.txt").c_str());
    }
    Run result;
    std::wstring command=L"\""+join(folder,c.host_name)+L"\"";
    STARTUPINFOW startup{}; startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    if(CreateProcessW(nullptr,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,folder.c_str(),&startup,&process)) {
        if(WaitForSingleObject(process.hProcess,30000)!=WAIT_OBJECT_0) TerminateProcess(process.hProcess,99);
        GetExitCodeProcess(process.hProcess,&result.exit);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    SetEnvironmentVariableA("SMT_FAKE_VERSION",nullptr);
    SetEnvironmentVariableA("SMT_FAKE_STATUS",nullptr);
    SetEnvironmentVariableA("SMT_FAKE_PARTIAL",nullptr);
    SetEnvironmentVariableW(L"SMT_WARNING_FILE",stray);
    SetEnvironmentVariableW(L"SMT_CONSOLE_FILE",nullptr);
    SetEnvironmentVariableW(L"SMT_NO_CONSOLE",L"1");
    result.warning=read(join(folder,L"warning.txt"));
    result.console=read(join(folder,L"console.txt"));
    result.has_start=GetFileAttributesW(join(folder,L"stellaris_mt_start.txt").c_str())!=INVALID_FILE_ATTRIBUTES;
    result.start=read(join(folder,L"stellaris_mt_start.txt"));
    const std::string facts=read(join(folder,L"host_result.txt"));
    for(std::size_t at=0;at<facts.size();) {
        auto end=facts.find('\n',at);
        if(end==std::string::npos) end=facts.size();
        std::string line=facts.substr(at,end-at);
        if(!line.empty() && line.back()=='\r') line.pop_back();  // the host writes in text mode
        const auto equals=line.find('=');
        if(equals!=std::string::npos) result.facts[line.substr(0,equals)]=line.substr(equals+1);
        at=end+1;
    }
    result.has_log=GetFileAttributesW(join(folder,L"stellaris_mt.log").c_str())!=INVALID_FILE_ATTRIBUTES;
    result.log=read(join(folder,L"stellaris_mt.log"));
    return result;
}
static bool logged(const Run& run,const char* words) { return run.log.find(words)!=std::string::npos; }
static bool reported(const Run& run,const char* words) { return run.start.find(words)!=std::string::npos; }
// 64 lowercase hex digits right after `marker` in the start report.
static bool hash_after(const Run& run,const char* marker) {
    const std::size_t at=run.start.find(marker);
    if(at==std::string::npos) return false;
    const std::string digits=run.start.substr(at+std::char_traits<char>::length(marker),64);
    return digits.size()==64 && digits.find_first_not_of("0123456789abcdef")==std::string::npos;
}

// Every export of the system winmm.dll, by name and by ordinal, resolves through the loader to the same address.
static void check_forwarders(const std::wstring& build) {
    HMODULE system=LoadLibraryW(L"C:\\Windows\\System32\\winmm.dll");
    HMODULE loader=LoadLibraryExW(join(build,L"winmm.dll").c_str(),nullptr,0);
    check(system && loader && system!=loader,"the loader and the system winmm.dll load side by side");
    if(!system || !loader) return;
    auto* base=reinterpret_cast<const unsigned char*>(system);
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& directory=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const auto* exports=reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base+directory.VirtualAddress);
    const auto* names=reinterpret_cast<const DWORD*>(base+exports->AddressOfNames);
    const auto* name_ordinals=reinterpret_cast<const WORD*>(base+exports->AddressOfNameOrdinals);
    unsigned named=0,by_ordinal=0;
    for(DWORD i=0;i<exports->NumberOfNames;++i) {
        const char* name=reinterpret_cast<const char*>(base+names[i]);
        const FARPROC expected=GetProcAddress(system,name),found=GetProcAddress(loader,name);
        check(expected && expected==found,std::string("export ")+name+" resolves to the system copy");
        named+=expected && expected==found;
    }
    for(DWORD index=0;index<exports->NumberOfFunctions;++index) {
        bool has_name=false;
        for(DWORD i=0;i<exports->NumberOfNames;++i) has_name|=name_ordinals[i]==index;
        const auto* functions=reinterpret_cast<const DWORD*>(base+exports->AddressOfFunctions);
        if(has_name || !functions[index]) continue;
        const WORD ordinal=static_cast<WORD>(exports->Base+index);
        const FARPROC expected=GetProcAddress(system,MAKEINTRESOURCEA(ordinal)),found=GetProcAddress(loader,MAKEINTRESOURCEA(ordinal));
        check(expected && expected==found,"ordinal-only export "+std::to_string(ordinal)+" resolves to the system copy");
        by_ordinal+=expected && expected==found;
    }
    check(named>=100,"the system winmm.dll has its usual exports ("+std::to_string(named)+")");
    std::printf("forwarders: %u named and %u ordinal-only exports resolve to the system winmm.dll\n",named,by_ordinal);
    FreeLibrary(loader);
}

int wmain(int argc,wchar_t** argv) {
    if(argc!=2) { std::fprintf(stderr,"usage: loader_test BUILD_DIRECTORY\\winmm.dll\n"); return 2; }
    wchar_t full[MAX_PATH];
    GetFullPathNameW(argv[1],MAX_PATH,full,nullptr);
    std::wstring build=full;
    build=build.substr(0,build.find_last_of(L'\\'));
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH,temp);
    const std::wstring root=std::wstring(temp)+L"smt_loader_test_"+std::to_wstring(GetCurrentProcessId());
    remove_tree(root);
    CreateDirectoryW(root.c_str(),nullptr);
    // No case may open the warning box: a case's own file is set around each run, this one everywhere else.
    SetEnvironmentVariableW(L"SMT_WARNING_FILE",join(root,L"stray_warnings.txt").c_str());
    // Nor the start-up console: suppressed for every case, and the console case records its command line instead.
    SetEnvironmentVariableW(L"SMT_NO_CONSOLE",L"1");

    check_forwarders(build);

    const char* chosen="; a comment\r\n[features]\r\nweekly_ai = on\r\ntick_batch = off\r\ncombat_skip_empty = on\r\n";
    const unsigned long long chosen_mask=smt::weekly_ai|smt::combat_skip_empty;
    auto started=run(build,root,{"started",L"stellaris.exe",L"loader_fake_extension.dll",chosen,nullptr});
    check(started.exit==0 && started.facts["host_main_ran"]=="1","the host runs to the end with the loader (exit "+std::to_string(started.exit)+")");
    check(started.facts["winmm_from_host_folder"]=="1","the host got the loader from its own folder");
    check(started.facts["time_works"]=="1","a forwarded winmm call works in the host");
    check(started.facts["started"]=="1","the loader starts the extension");
    check(started.facts["features"]==std::to_string(chosen_mask),"the extension gets exactly the features turned on ("+started.facts["features"]+")");
    check(started.facts["features2"]=="0","the extension gets an empty second mask word ("+started.facts["features2"]+")");
    check(started.facts["started_after_runtime"]=="1","the extension starts after the host's C runtime");
    check(started.facts["allocated"]=="1","an allocation through the host works when the extension starts");
    check(started.facts["entry_restored"]=="1","the entry point holds its own bytes when the extension starts");
    check(started.facts["main_restored"]=="1","WinMain holds its own bytes when the extension starts");
    check(started.facts["arguments_forwarded"]=="1","WinMain gets the runtime's own arguments through the loader");
    check(logged(started,"status 0 (ok)") && logged(started,"loader " SMT_STRINGIZE(SMT_VERSION)),"the log names the version and the status:\n"+started.log);
    check(started.warning.empty(),"no warning when every feature starts:\n"+started.warning);
    {
        // The extension writes its start-up lines while the loader holds the log: each must stay whole, after the
        // loader's settings line and before its status line, not dropped and not overwritten by the loader's next line.
        const std::size_t settings=started.log.find("settings: ");
        const std::size_t own=started.log.find("\r\nfake extension: a start-up line written while the loader holds its log\r\n");
        const std::size_t status=started.log.find("extension: status ");
        check(settings!=std::string::npos && own!=std::string::npos && status!=std::string::npos && settings<own && own<status,
              "the extension's start-up line stays whole in the log, between the loader's settings and status lines:\n"+started.log);
    }
    // The start report: ON, one line per feature, nothing asked of the player, no path; no console (suppressed).
    check(started.has_start && reported(started,"Verdict:  ON. All 2 features are injected.") &&
              reported(started,"  ON   weekly_ai") && reported(started,"  ON   combat_skip_empty") &&
              reported(started,"supported: build stand_in") && !reported(started,"issues/new") && !reported(started,":\\") &&
              reported(started,"Project: https://github.com/VFacure/Stellaris-Multithreading\r\n") && started.console.empty(),
          "a full start's report says ON for each feature and asks nothing:\n"+started.start);

    const struct { Case c; const char* log; const char* why; const char* warned; } refusals[]={
        {{"no_settings",L"stellaris.exe",L"loader_fake_extension.dll",nullptr,nullptr},"stellaris_mt.ini cannot be read (error 2); nothing started","no settings file",
         "Stellaris Multithreading is off: its settings file, stellaris_mt.ini, cannot be read."},
        {{"bad_settings",L"stellaris.exe",L"loader_fake_extension.dll","[features]\r\nweekly_ai = on\r\nweekly_aj = on\r\n",nullptr},
         "line 3: unknown feature 'weekly_aj'; nothing started","an invalid settings file","is off: its settings file, stellaris_mt.ini, is not valid."},
        {{"no_extension",L"stellaris.exe",nullptr,chosen,nullptr},"cannot be loaded","no extension","is off: stellaris_mt.dll cannot be loaded."},
        {{"other_version",L"stellaris.exe",L"loader_fake_extension.dll",chosen,"0.00"},"version 0.00, the loader is","an extension of another version",
         "is off: stellaris_mt.dll and winmm.dll come from different versions."}};
    for(const auto& refusal:refusals) {
        auto result=run(build,root,refusal.c);
        check(result.exit==0 && result.facts["host_main_ran"]=="1",std::string("the host runs to the end with ")+refusal.why);
        check(result.facts["started"]!="1",std::string("nothing is started with ")+refusal.why);
        check(logged(result,refusal.log),std::string("the log says why for ")+refusal.why+":\n"+result.log);
        check(result.warning.find(refusal.warned)!=std::string::npos && result.warning.find("The game runs without it.")!=std::string::npos,
              std::string("the player is warned once for ")+refusal.why+":\n"+result.warning);
        check(reported(result,"Start:    stopped before the DLL started: ") && reported(result,"Verdict:  OFF.") &&
                  reported(result,"issues/new?template=bug_report.yml") && !reported(result,"Features ("),
              std::string("the start report says why and asks for a bug report for ")+refusal.why+":\n"+result.start);
    }

    // A start the extension refuses because a requested feature could not start (all or nothing): the player is warned.
    auto incomplete=run(build,root,{"incomplete",L"stellaris.exe",L"loader_fake_extension.dll",chosen,nullptr,L"loader_msvc_host.exe",L"winmm.dll","10"});
    check(incomplete.exit==0 && incomplete.facts["host_main_ran"]=="1" &&
              logged(incomplete,"status 10 (a requested feature could not start, so none started)"),
          "a start refused for a feature that could not start is logged:\n"+incomplete.log);
    check(incomplete.warning.find("is off: not every part of it could start, so none of it runs.")!=std::string::npos,
          "the player is warned when a feature could not start:\n"+incomplete.warning);
    check(reported(incomplete,"Verdict:  OFF. The mod is off and the game runs unmodified: a requested feature could not start") &&
              reported(incomplete,"  off  weekly_ai") && reported(incomplete,"issues/new?template=bug_report.yml"),
          "a refused start's report says OFF, each feature not injected, and asks for a bug report:\n"+incomplete.start);

    // A start that reports success with fewer features than were asked for is turned off whole, and the player is warned.
    auto partial=run(build,root,{"partial",L"stellaris.exe",L"loader_fake_extension.dll",chosen,nullptr,L"loader_msvc_host.exe",L"winmm.dll",nullptr,"1"});
    check(partial.exit==0 && partial.facts["host_main_ran"]=="1","the host runs to the end after a partial start");
    check(logged(partial,"fewer features started than were asked for; everything turned off (done)") &&
              logged(partial,"fake extension: everything turned off") && partial.facts["features"]=="0",
          "a partial start is turned off whole:\n"+partial.log);
    check(partial.warning.find("is off: not every part of it could start, so none of it runs.")!=std::string::npos,
          "the player is warned after a partial start:\n"+partial.warning);

    // The stable loader reads no settings file (this one is invalid) and starts the build's fixed set.
    auto stable=run(build,root,{"stable",L"stellaris.exe",L"loader_fake_extension.dll","[features]\r\nnot_a_feature = on\r\n",nullptr,
                                L"loader_msvc_host.exe",L"winmm_stable.dll"});
    check(stable.exit==0 && stable.facts["started"]=="1" && logged(stable,"settings: none (a stable build starts the fixed set of the game's build)") &&
              logged(stable,"fake extension: the stable start, its fixed set") && logged(stable,"status 0 (ok)"),
          "the stable loader starts the fixed set without the settings file:\n"+stable.log);
    check(stable.facts["features"]==std::to_string(smt::weekly_ai|smt::tick_batch) && stable.warning.empty(),
          "the stable start gets exactly the build's set, with no warning ("+stable.facts["features"]+")");
    check(reported(stable,"(stable): start report, ") && reported(stable,"Verdict:  ON. All 2 features are injected.") &&
              reported(stable,"  ON   tick_batch"),
          "the stable start's report names the stable loader and its set:\n"+stable.start);
    auto stable_real=run(build,root,{"stable_real",L"stellaris.exe",L"stellaris_mt.dll",nullptr,nullptr,L"loader_msvc_host.exe",L"winmm_stable.dll"});
    check(logged(stable_real,"status 2 (unsupported game build)") &&
              stable_real.warning.find("is off: this version of the game is not one it was made for.")!=std::string::npos,
          "the stable loader with the real extension refuses the stand-in game and warns:\n"+stable_real.log+stable_real.warning);

    // A start without the runtime stub's shape (this host has the MinGW runtime's): nothing starts, the log says why.
    auto unknown_start=run(build,root,{"unknown_start",L"stellaris.exe",L"loader_fake_extension.dll",chosen,nullptr,L"loader_host.exe"});
    check(unknown_start.exit==0 && unknown_start.facts["host_main_ran"]=="1","the host runs to the end with a start the loader does not know");
    check(unknown_start.facts["extension_loaded"]=="0" && logged(unknown_start,"WinMain cannot be found from its entry point; nothing started"),
          "a start the loader does not know starts nothing:\n"+unknown_start.log);
    check(unknown_start.warning.find("is off: the game's start could not be found in its executable.")!=std::string::npos,
          "a start the loader does not know warns the player:\n"+unknown_start.warning);
    check(reported(unknown_start,"Start:    stopped before the DLL started: the game's start could not be found in its executable") &&
              reported(unknown_start,"likely a game version not covered yet") &&
              reported(unknown_start,"issues/new?template=unsupported_version.yml") && reported(unknown_start,"PORTING_FOR_AGENTS.md"),
          "a start the loader does not know still writes the report, with the unsupported-version form:\n"+unknown_start.start);

    auto other=run(build,root,{"other_host",L"dowser.exe",L"loader_fake_extension.dll",chosen,nullptr});
    check(other.exit==0 && other.facts["host_main_ran"]=="1" && other.facts["winmm_from_host_folder"]=="1","a host with another name still gets winmm");
    check(other.facts["extension_loaded"]=="0" && !other.has_log && other.warning.empty() && !other.has_start,
          "a host with another name is left alone (no extension, no log, no warning, no start report)");

    auto real=run(build,root,{"real_extension",L"stellaris.exe",L"stellaris_mt.dll",chosen,nullptr});
    check(real.exit==0 && real.facts["host_main_ran"]=="1","the host runs to the end with the real extension");
    check(logged(real,"status 2 (unsupported game build), active features 0x0, second word 0x0"),"the real extension refuses the stand-in game:\n"+real.log);
    check(real.warning.find("is off: this version of the game is not one it was made for.")!=std::string::npos,
          "an unknown game build warns the player:\n"+real.warning);
    // The real extension's report on a build no release covers: the executable's and the DLL's hashes, the
    // unsupported-version form and the line for an AI agent. The settings file's start lists the features it was asked
    // for, not checked; the stable start self-locates, so it lists each stable feature with what self-location found
    // (here, in a stand-in, almost nothing) and the reviewed build's offset in each reason.
    for(const Run* unknown:{&real,&stable_real})
        check(reported(*unknown,"not supported yet: no release covers this game build") &&
                  hash_after(*unknown,"stellaris.exe SHA-256 ") && hash_after(*unknown,", SHA-256 ") &&
                  reported(*unknown,"issues/new?template=unsupported_version.yml") &&
                  reported(*unknown,"blob/main/docs/PORTING_FOR_AGENTS.md") && !reported(*unknown,"bug_report") &&
                  !reported(*unknown,":\\"),
              "the real extension's report on an unknown build asks for the unsupported-version form:\n"+unknown->start);
    check(reported(real,"  --   ") && reported(real,"not checked: no release covers this game build yet"),
          "the settings file's start on an unknown build lists its features, not checked:\n"+real.start);
    check(reported(stable_real,"  OFF  ") && reported(stable_real,"not located: ") &&
              reported(stable_real,"(reviewed at 4_6_") && !reported(stable_real,"  --   ") &&
              reported(stable_real,"features need porting to this game version"),
          "the stable start on an unknown build lists what self-location found for each stable feature, with the "
          "reviewed build's offsets in the reasons:\n"+stable_real.start);

    // The start-up console, with its command line recorded instead of a window: conhost.exe and cmd.exe from the
    // system folder, the report typed from the game folder, shown without taking the focus (SW_SHOWNOACTIVATE = 4).
    auto console=run(build,root,{"console",L"stellaris.exe",L"loader_fake_extension.dll",chosen,nullptr,L"loader_msvc_host.exe",
                                 L"winmm.dll",nullptr,nullptr,true});
    check(console.exit==0 && console.facts["host_main_ran"]=="1" && console.has_start &&
              console.console.find("\\conhost.exe\" \"")!=std::string::npos &&
              console.console.find("\\cmd.exe\" /d /c \"title Stellaris Multithreading start report & type stellaris_mt_start.txt & echo.")!=std::string::npos &&
              console.console.find("\\console\\ show=4\r\n")!=std::string::npos,
          "the console shows the report from the game folder without taking the focus:\n"+console.console);
    // A settings file cannot start an injector-only feature: the reader refuses the name, so nothing is started.
    auto injector_only=run(build,root,{"injector_only",L"stellaris.exe",L"loader_fake_extension.dll","[features]\r\ncountry_write_watch = on\r\n",nullptr});
    check(injector_only.facts["started"]!="1" && logged(injector_only,"is started by the injector only; nothing started"),
          "an injector-only feature in the settings file starts nothing:\n"+injector_only.log);
    check(injector_only.warning.find("is not valid")!=std::string::npos,"an injector-only feature in the settings file warns");
    check(read(join(root,L"stray_warnings.txt")).empty(),"no warning outside the cases");

    remove_tree(root);
    if(failures) return 1;
    std::printf("loader: starts at WinMain after the C runtime with the chosen features; refusals and unknown starts start nothing and warn; a partial start is turned off whole; the stable loader starts the build's set without the settings file; other hosts untouched; real extension refuses an unknown build; the start report (ON, OFF with the bug report form, an unknown build with the unsupported-version form) at every start, and the console's command recorded, never opened\n");
    return 0;
}
