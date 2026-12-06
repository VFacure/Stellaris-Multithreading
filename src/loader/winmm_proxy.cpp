// The loader: a winmm.dll that sits beside stellaris.exe and starts the extension with the game.
//
// Where it hooks in. stellaris.exe imports WINMM.dll, and winmm is not a known DLL, so Windows loads this file from the
// game folder in place of the system copy. Every winmm export is forwarded to the system copy by the linker
// (winmm.def), so this file holds no code for them. Its DllMain runs while the game's imports are being loaded, under
// the loader lock, so it only does one thing there: it finds the game's WinMain from the entry point (game_start.hpp)
// and replaces its first 14 bytes with a jump to game_main. When the C runtime then calls WinMain, game_main puts those
// bytes back, starts the extension and calls the real WinMain with the same arguments.
//
// Why that moment. It is late enough: the game's C runtime has started (its heap exists, its static constructors have
// run), every DLL the game imports is loaded and initialized, and the loader lock is released, so loading a DLL,
// installing hooks and calling any routine of the game are all safe. Earlier, at the entry point, the runtime's heap
// handle is still null, and a feature that allocates through the game as it starts faults inside RtlAllocateHeap
// (backlog I10). It is early enough: the game's own start (WinMain) is still ahead, so the game runs with every feature
// from its first frame, and a define the static constructors already read is tuned with the rest (tune_loaded_defines).
//
// What it starts. stellaris_mt.ini beside this file chooses the features (settings_file.hpp). stellaris_mt.dll beside
// it is loaded by full path and must report this loader's own version; then SMT_Initialize checks the exact build,
// the reviewed bytes of every hooked routine and the multiplayer flag before it hooks anything, and keeps every
// feature out of a multiplayer session opened later (multiplayer_latch.hpp). Each start writes one
// short stellaris_mt.log beside this file, replacing the last one. A missing or invalid file, an unknown build, a game
// start this file does not recognise, or any refusal leaves the game running unmodified.
//
// All or nothing (docs/DIRECTION.md). Whenever the extension stays off, the player is told once, at launch, in one
// warning box (the one window the owner asked for): an unknown game build, a feature that could not start (the DLL
// then starts none), a missing or mismatched file. A start that reports success with fewer features than were asked
// for is turned off whole. Built with SMT_STABLE (tools/build.ps1 -Stable), the loader reads no settings file: it
// starts the fixed set of the game's build (SMT_InitializeStable). The suites set SMT_WARNING_FILE, and the warning's
// text then goes to that file instead of a window.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "smt_api.hpp"
#include "settings_file.hpp"
#include "game_start.hpp"
#include "loader/start_text.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)
#ifndef SMT_VERSION
#error "SMT_VERSION must be defined by the build (the VERSION file)"
#endif

namespace {
constexpr char loader_version[]=SMT_STRINGIZE(SMT_VERSION);
constexpr std::size_t jump_size=smt::game_start_jump_size;  // jmp qword ptr [rip+0] ; dq target
// The start report beside the game (start_text.hpp), its name in one place.
constexpr wchar_t start_report_name[]=L"stellaris_mt_start.txt";
// The settings file and the game's launcher-settings.json are read whole, up to this size.
constexpr DWORD max_small_file_bytes=65536;
// WinMain(HINSTANCE, HINSTANCE, LPSTR, int): four register arguments, an int result. game_main forwards all four
// registers unchanged, whatever their types.
using GameMain=std::uintptr_t (*)(std::uintptr_t,std::uintptr_t,std::uintptr_t,std::uintptr_t);
using Exported=DWORD (WINAPI*)(void*);
using VersionQuery=const char* (WINAPI*)();

HMODULE self=nullptr;
unsigned char* game_main_routine=nullptr;
unsigned char saved_main[jump_size];

// The path of a module, read into a heap buffer: a 32,768-character array on the stack would be 64 KB in every frame that
// holds it (DllMain's and WinMain's among them).
std::wstring module_path(HMODULE module) {
    std::wstring path(32768,L'\0');
    const DWORD n=GetModuleFileNameW(module,path.data(),32768);
    if(!n || n>=32768) return {};
    path.resize(n);
    return path;
}

std::wstring own_folder() {
    std::wstring folder=module_path(self);
    if(folder.empty()) return {};
    const auto slash=folder.find_last_of(L"\\/");
    return slash==std::wstring::npos?std::wstring{}:folder.substr(0,slash+1);
}

std::string utf8(const std::wstring& text) {
    if(text.empty()) return {};
    const int n=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    std::string out(n>0?n:0,'\0');
    if(n>0) WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),out.data(),n,nullptr,nullptr);
    return out;
}

// One short file per game start, so its size never grows. A log that cannot be written is not a reason to stop.
// The extension appends its own lines to the same file while the loader still holds it (SMT_Initialize runs between
// the loader's lines, and its threads may write as it returns). So the file is emptied once, then held for appending
// only and shared for writing: every write of either side goes to the end of the file in one step.
class Log {
    HANDLE file=INVALID_HANDLE_VALUE;
public:
    explicit Log(const std::wstring& path) {
        const HANDLE fresh=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL,nullptr);
        if(fresh==INVALID_HANDLE_VALUE) return;
        CloseHandle(fresh);
        file=CreateFileW(path.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,
                         nullptr);
    }
    ~Log() { if(file!=INVALID_HANDLE_VALUE) CloseHandle(file); }
    Log(const Log&)=delete;
    void line(const char* format,...) {
        if(file==INVALID_HANDLE_VALUE) return;
        char text[2048];
        va_list arguments;
        va_start(arguments,format);
        const int n=std::vsnprintf(text,sizeof(text)-2,format,arguments);
        va_end(arguments);
        if(n<0) return;
        std::size_t length=static_cast<std::size_t>(n)<sizeof(text)-2?static_cast<std::size_t>(n):sizeof(text)-3;
        text[length++]='\r'; text[length++]='\n';
        DWORD written=0;
        WriteFile(file,text,static_cast<DWORD>(length),&written,nullptr);
    }
};

const char* status_name(DWORD status) {
    switch(status) {
    case smt::ok: return "ok";
    case smt::invalid_config: return "invalid settings";
    case smt::unsupported_build: return "unsupported game build";
    case smt::modified_code: return "game code differs from the reviewed build";
    case smt::hook_error: return "hook error";
    case smt::already_initialized: return "already started";
    case smt::system_error: return "system error";
    case smt::unavailable_feature: return "a chosen feature is not available on this build";
    case smt::multiplayer_session: return "multiplayer session";
    case smt::runtime_not_started: return "the game's C runtime has not started";
    case smt::incomplete_feature_set: return "a requested feature could not start, so none started";
    default: return "unknown status";
    }
}

std::wstring wide(const char* text) {
    const int n=MultiByteToWideChar(CP_UTF8,0,text,-1,nullptr,0);
    std::wstring out(n>0?n:0,L'\0');
    if(n>0) MultiByteToWideChar(CP_UTF8,0,text,-1,out.data(),n);
    if(!out.empty() && out.back()==L'\0') out.pop_back();
    return out;
}

// The player's warning: the extension is off, and why, once at launch. SMT_WARNING_FILE (set by the suites) sends the
// text to that file instead, so no test ever opens a window.
void warn_player(const char* reason) {
    std::wstring text=L"Stellaris Multithreading is off: ";
    text+=wide(reason);
    text+=L".\r\n\r\nThe game runs without it. stellaris_mt.log beside the game says more.";
    std::wstring sink(1024,L'\0');
    const DWORD n=GetEnvironmentVariableW(L"SMT_WARNING_FILE",sink.data(),static_cast<DWORD>(sink.size()));
    if(n && n<sink.size()) {
        sink.resize(n);
        const HANDLE file=CreateFileW(sink.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file!=INVALID_HANDLE_VALUE) {
            const std::string line=utf8(text)+"\r\n";
            DWORD written=0;
            WriteFile(file,line.data(),static_cast<DWORD>(line.size()),&written,nullptr);
            CloseHandle(file);
        }
        return;
    }
    MessageBoxW(nullptr,text.c_str(),L"Stellaris Multithreading",MB_OK|MB_ICONWARNING|MB_SETFOREGROUND|MB_TOPMOST);
}

// What the warning says for a refused start.
const char* player_reason(DWORD status) {
    switch(status) {
    case smt::unsupported_build: return "this version of the game is not one it was made for";
    case smt::modified_code: return "the game's code is not the code it was made for";
    case smt::incomplete_feature_set: return "not every part of it could start, so none of it runs";
    case smt::multiplayer_session: return "it is for single-player games only";
    default: return status_name(status);
    }
}

// Reads a small file whole (the settings file, the game's launcher-settings.json).
bool read_small_file(const std::wstring& path, std::string& text, DWORD& error) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) { error=GetLastError(); return false; }
    LARGE_INTEGER size{};
    bool ok=GetFileSizeEx(file,&size) && size.QuadPart<=max_small_file_bytes;
    if(ok) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got=0;
        ok=text.empty() || (ReadFile(file,text.data(),static_cast<DWORD>(text.size()),&got,nullptr) && got==text.size());
    }
    error=ok?ERROR_SUCCESS:ERROR_INVALID_DATA;
    CloseHandle(file);
    return ok;
}

// The game's own version string ("Corona Borealis v4.6.1 (25d2)"): the "version" value of launcher-settings.json beside
// the game, which the game's launcher shows. Empty when the file or the value is missing.
std::string game_version(const std::wstring& folder) {
    std::string text;
    DWORD error=0;
    if(!read_small_file(folder+L"launcher-settings.json",text,error)) return {};
    const char key[]="\"version\"";
    const std::size_t at=text.find(key);
    if(at==std::string::npos) return {};
    std::size_t i=text.find_first_not_of(" \t\r\n",at+sizeof(key)-1);
    if(i==std::string::npos || text[i]!=':') return {};
    i=text.find_first_not_of(" \t\r\n",i+1);
    if(i==std::string::npos || text[i]!='"') return {};
    const std::size_t end=text.find('"',i+1);
    if(end==std::string::npos || end-i-1>96) return {};
    return text.substr(i+1,end-i-1);
}

// How a start ended, for the start report: the DLL when it was loaded and is this loader's version, the status its start
// returned, or the reason the start stopped before it could run.
struct StartOutcome {
    HMODULE extension=nullptr;
    bool ran=false;
    DWORD status=0;
    const char* stopped=nullptr;
    bool start_not_found=false;  // the game's WinMain could not be found (process_attach)
};

void start_extension(const std::wstring& folder, Log& log, StartOutcome& outcome) {
    const std::wstring game=module_path(nullptr);
    log.line("Stellaris Multithreading loader %s",loader_version);
    log.line("game: %s",utf8(game).c_str());
#ifdef SMT_STABLE
    log.line("settings: none (a stable build starts the fixed set of the game's build)");
#else
    std::string text;
    DWORD error=0;
    if(!read_small_file(folder+L"stellaris_mt.ini",text,error)) {
        log.line("settings: stellaris_mt.ini cannot be read (error %lu); nothing started",error);
        warn_player(outcome.stopped="its settings file, stellaris_mt.ini, cannot be read");
        return;
    }
    const auto settings=smt::parse_settings(text);
    if(!settings.valid) {
        log.line("settings: stellaris_mt.ini line %zu: %s; nothing started",settings.error_line,settings.error.c_str());
        warn_player(outcome.stopped="its settings file, stellaris_mt.ini, is not valid");
        return;
    }
    const smt::FeatureSet started=smt::started_features(settings);
    log.line("settings: %sfeatures 0x%llx, second word 0x%llx",settings.profile_only?"profile only: ":"",
             static_cast<unsigned long long>(started.first),static_cast<unsigned long long>(started.second));
#endif
    const std::wstring path=folder+L"stellaris_mt.dll";
    HMODULE extension=LoadLibraryExW(path.c_str(),nullptr,LOAD_WITH_ALTERED_SEARCH_PATH);
    if(!extension) {
        log.line("extension: stellaris_mt.dll cannot be loaded (error %lu); nothing started",GetLastError());
        warn_player(outcome.stopped="stellaris_mt.dll cannot be loaded");
        return;
    }
    const auto version=reinterpret_cast<VersionQuery>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_Version")));
    const char* found=version?version():nullptr;
    if(!found || std::strcmp(found,loader_version)!=0) {
        log.line("extension: stellaris_mt.dll is version %s, the loader is %s; nothing started",found?found:"(none)",loader_version);
        warn_player(outcome.stopped="stellaris_mt.dll and winmm.dll come from different versions");
        FreeLibrary(extension);
        return;
    }
#ifdef SMT_STABLE
    const char* entry="SMT_InitializeStable";
#else
    const char* entry="SMT_Initialize";
#endif
    const auto start=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,entry)));
    if(!start) {
        log.line("extension: %s is missing; nothing started",entry);
        warn_player(outcome.stopped="stellaris_mt.dll is not complete");
        FreeLibrary(extension);
        return;
    }
    // From here the extension owns its module: on a hook error it keeps its trampolines, so it is never unloaded.
#ifdef SMT_STABLE
    const DWORD status=start(nullptr);
#else
    smt::StartConfig config;
    config.features=started.first;
    config.features2=started.second;
    const DWORD status=start(&config);
#endif
    outcome.extension=extension;
    outcome.ran=true;
    outcome.status=status;
    std::uint64_t active=0,active2=0;
    if(const auto query=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_ActiveFeatures"))))
        query(&active);
    if(const auto query=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_ActiveFeatures2"))))
        query(&active2);
    log.line("extension: status %lu (%s), active features 0x%llx, second word 0x%llx",status,status_name(status),
             static_cast<unsigned long long>(active),static_cast<unsigned long long>(active2));
    if(status!=smt::ok) { warn_player(player_reason(status)); return; }
#ifndef SMT_STABLE
    if(active!=started.first || active2!=started.second) {
        // The DLL starts all or nothing, so this is a defect: the whole extension goes off, and the player is told.
        DWORD off=0;
        if(const auto turn_off=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_TurnOff"))))
            off=turn_off(nullptr);
        log.line("extension: fewer features started than were asked for; everything turned off (%s)",off?"done":"not confirmed");
        warn_player(player_reason(smt::incomplete_feature_set));
        outcome.status=smt::incomplete_feature_set;
    }
#endif
}

// SMT_NO_CONSOLE (any value but 0): every automated run of ours (the suites, the benches, the agents' runs) sets it, and
// the start-up console stays closed; the report file is still written.
bool console_suppressed() {
    wchar_t value[8]{};
    const DWORD n=GetEnvironmentVariableW(L"SMT_NO_CONSOLE",value,8);
    return n>0 && n<8 && !(n==1 && value[0]==L'0');
}

// The start-up console: the start report in a console window of its own process (cmd.exe in the classic console host,
// started from the game folder), never a console of the game's, so closing it cannot close or stall the game, and the
// game never waits on it. It opens before the game's window exists and without taking the focus (SW_SHOWNOACTIVATE).
// SMT_CONSOLE_FILE (the loader test's): the console's command line goes to that file, and no window opens.
void show_console(const std::wstring& folder) {
    if(console_suppressed()) return;
    wchar_t system[MAX_PATH];
    const UINT n=GetSystemDirectoryW(system,MAX_PATH);
    if(!n || n>=MAX_PATH) return;
    const std::wstring host=std::wstring(system)+L"\\conhost.exe";
    const std::wstring shell=std::wstring(system)+L"\\cmd.exe";
    const std::wstring script=L"\""+shell+L"\" /d /c \"title Stellaris Multithreading start report & type "+
        std::wstring(start_report_name)+
        L" & echo. & echo This window only shows the report. Closing it does not close the game. & pause\"";
    std::wstring command=L"\""+host+L"\" "+script;
    std::wstring dry_run(1024,L'\0');
    const DWORD dry=GetEnvironmentVariableW(L"SMT_CONSOLE_FILE",dry_run.data(),static_cast<DWORD>(dry_run.size()));
    if(dry && dry<dry_run.size()) {
        dry_run.resize(dry);
        Log record(dry_run);
        record.line("%s",utf8(command).c_str());
        record.line("folder=%s show=%d",utf8(folder).c_str(),SW_SHOWNOACTIVATE);
        return;
    }
    STARTUPINFOW startup{};
    startup.cb=sizeof startup;
    startup.dwFlags=STARTF_USESHOWWINDOW;
    startup.wShowWindow=SW_SHOWNOACTIVATE;
    PROCESS_INFORMATION process{};
    // The classic console host first (a terminal set as the default may ignore the show state); else cmd.exe in a new
    // console of its own.
    std::wstring fallback=script;
    if(CreateProcessW(host.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,folder.c_str(),&startup,&process) ||
       CreateProcessW(shell.c_str(),fallback.data(),nullptr,nullptr,FALSE,CREATE_NEW_CONSOLE,nullptr,folder.c_str(),&startup,
                      &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

// The start report (start_text.hpp): stellaris_mt_start.txt beside the game, at every start, then the console (not under
// the loader lock: a start whose WinMain was not found reports from DllMain, with the file only). The DLL's part comes
// from SMT_LocateReport when the start ran; a start that stopped before the DLL names why.
void report_start(const std::wstring& folder, const StartOutcome& outcome, bool console) {
    smt::StartFacts facts;
    facts.mod_version=loader_version;
#ifdef SMT_STABLE
    facts.stable=true;
#endif
    const std::string version=game_version(folder);
    facts.game_version=version.c_str();
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char when[32];
    std::snprintf(when,sizeof when,"%04u-%02u-%02u %02u:%02u",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute);
    facts.when=when;
    facts.stopped=outcome.stopped;
    facts.start_not_found=outcome.start_not_found;
    facts.status=outcome.status;
    facts.status_name=outcome.ran?status_name(outcome.status):"";
    // 30 KB: on the heap, not on the game's main thread's stack.
    std::unique_ptr<smt::StartReport> report;
    const auto locate=outcome.ran && outcome.extension?
        reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(outcome.extension,"SMT_LocateReport"))):nullptr;
    if(locate) {
        report.reset(new(std::nothrow) smt::StartReport);
        if(report) {
            report->status=outcome.status;
            if(locate(report.get())!=smt::ok) report.reset();
        }
    }
    facts.report=report.get();
    std::string text;
    try { text=smt::start_text(facts); } catch(...) { return; }
    {
        Log file(folder+start_report_name);
        for(std::size_t at=0;at<text.size();) {
            std::size_t end=text.find("\r\n",at);
            if(end==std::string::npos) end=text.size();
            file.line("%s",text.substr(at,end-at).c_str());
            at=end+2;
        }
    }
    if(console) show_console(folder);
}

// The C runtime has started and calls WinMain; the bytes are back before WinMain runs.
extern "C" std::uintptr_t game_main(std::uintptr_t instance,std::uintptr_t previous,std::uintptr_t command_line,std::uintptr_t show) {
    DWORD protection=0;
    if(VirtualProtect(game_main_routine,jump_size,PAGE_EXECUTE_READWRITE,&protection)) {
        std::memcpy(game_main_routine,saved_main,jump_size);
        VirtualProtect(game_main_routine,jump_size,protection,&protection);
        FlushInstructionCache(GetCurrentProcess(),game_main_routine,jump_size);
    }
    {
        const auto folder=own_folder();
        StartOutcome outcome;
        {
            Log log(folder+L"stellaris_mt.log");
            if(!folder.empty()) start_extension(folder,log,outcome);
        }
        if(!folder.empty()) report_start(folder,outcome,true);
    }
    return reinterpret_cast<GameMain>(game_main_routine)(instance,previous,command_line,show);
}

bool main_module_is_game() {
    const std::wstring path=module_path(nullptr);
    if(path.empty()) return false;
    const wchar_t* name=path.c_str();
    for(const wchar_t* c=path.c_str();*c;++c) if(*c==L'\\' || *c==L'/') name=c+1;
    return _wcsicmp(name,L"stellaris.exe")==0;
}

bool arm_main_hook() {
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE) return false;
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE) return false;
    const std::uint32_t main_rva=smt::find_game_main(base,nt->OptionalHeader.SizeOfImage);
    if(!main_rva) return false;
    game_main_routine=base+main_rva;
    unsigned char jump[jump_size]={0xff,0x25,0,0,0,0};
    const auto target=reinterpret_cast<std::uint64_t>(&game_main);
    std::memcpy(jump+6,&target,sizeof(target));
    DWORD protection=0;
    if(!VirtualProtect(game_main_routine,jump_size,PAGE_EXECUTE_READWRITE,&protection)) return false;
    std::memcpy(saved_main,game_main_routine,jump_size);
    std::memcpy(game_main_routine,jump,jump_size);
    VirtualProtect(game_main_routine,jump_size,protection,&protection);
    FlushInstructionCache(GetCurrentProcess(),game_main_routine,jump_size);
    return true;
}
}

DWORD WINAPI warning_thread(void* reason) { warn_player(static_cast<const char*>(reason)); return 0; }

// The warning from DllMain: no window under the loader lock, so the box comes from a thread once the lock is free; a
// file sink (the suites') is written at once, with kernel32 calls only.
void warn_player_soon(char* reason) {
    if(GetEnvironmentVariableW(L"SMT_WARNING_FILE",nullptr,0)) { warn_player(reason); return; }
    if(const HANDLE thread=CreateThread(nullptr,0,&warning_thread,reason,0,nullptr)) CloseHandle(thread);
}

// Kept out of DllMain: its path buffers take about 64 KB of stack, and DllMain runs on every new thread of the game
// (DisableThreadLibraryCalls does not stop that for a DLL with TLS). A thread started with a small stack reservation
// would overflow on entry if DllMain's own frame held them.
__attribute__((noinline)) void process_attach(HINSTANCE instance) {
    self=instance;
    DisableThreadLibraryCalls(instance);
    if(main_module_is_game() && !arm_main_hook()) {
        const std::wstring folder=own_folder();
        {
            Log log(folder+L"stellaris_mt.log");
            log.line("Stellaris Multithreading loader %s: the game's WinMain cannot be found from its entry point; nothing started",
                     loader_version);
        }
        static char reason[]="the game's start could not be found in its executable";
        // The report file only (file calls and the runtime's text): no console process under the loader lock.
        StartOutcome outcome;
        outcome.stopped=reason;
        outcome.start_not_found=true;
        if(!folder.empty()) report_start(folder,outcome,false);
        warn_player_soon(reason);
    }
}

// Under the loader lock: no DLL loading and no hooks here, only the jump at WinMain (kernel32 calls only). Its own frame
// stays small (see process_attach).
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) process_attach(instance);
    return TRUE;
}
