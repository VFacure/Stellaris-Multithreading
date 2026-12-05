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
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "smt_api.hpp"
#include "settings_file.hpp"
#include "game_start.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)
#ifndef SMT_VERSION
#error "SMT_VERSION must be defined by the build (the VERSION file)"
#endif

namespace {
constexpr char loader_version[]=SMT_STRINGIZE(SMT_VERSION);
constexpr std::size_t jump_size=smt::game_start_jump_size;  // jmp qword ptr [rip+0] ; dq target
constexpr DWORD max_settings_bytes=65536;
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
    default: return "unknown status";
    }
}

bool read_settings(const std::wstring& path, std::string& text, DWORD& error) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) { error=GetLastError(); return false; }
    LARGE_INTEGER size{};
    bool ok=GetFileSizeEx(file,&size) && size.QuadPart<=max_settings_bytes;
    if(ok) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got=0;
        ok=text.empty() || (ReadFile(file,text.data(),static_cast<DWORD>(text.size()),&got,nullptr) && got==text.size());
    }
    error=ok?ERROR_SUCCESS:ERROR_INVALID_DATA;
    CloseHandle(file);
    return ok;
}

void start_extension(const std::wstring& folder, Log& log) {
    const std::wstring game=module_path(nullptr);
    log.line("Stellaris Multithreading loader %s",loader_version);
    log.line("game: %s",utf8(game).c_str());
    std::string text;
    DWORD error=0;
    if(!read_settings(folder+L"stellaris_mt.ini",text,error)) {
        log.line("settings: stellaris_mt.ini cannot be read (error %lu); nothing started",error);
        return;
    }
    const auto settings=smt::parse_settings(text);
    if(!settings.valid) {
        log.line("settings: stellaris_mt.ini line %zu: %s; nothing started",settings.error_line,settings.error.c_str());
        return;
    }
    const smt::FeatureSet started=smt::started_features(settings);
    log.line("settings: %sfeatures 0x%llx, second word 0x%llx",settings.profile_only?"profile only: ":"",
             static_cast<unsigned long long>(started.first),static_cast<unsigned long long>(started.second));
    const std::wstring path=folder+L"stellaris_mt.dll";
    HMODULE extension=LoadLibraryExW(path.c_str(),nullptr,LOAD_WITH_ALTERED_SEARCH_PATH);
    if(!extension) { log.line("extension: stellaris_mt.dll cannot be loaded (error %lu); nothing started",GetLastError()); return; }
    const auto version=reinterpret_cast<VersionQuery>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_Version")));
    const char* found=version?version():nullptr;
    if(!found || std::strcmp(found,loader_version)!=0) {
        log.line("extension: stellaris_mt.dll is version %s, the loader is %s; nothing started",found?found:"(none)",loader_version);
        FreeLibrary(extension);
        return;
    }
    const auto start=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_Initialize")));
    if(!start) { log.line("extension: SMT_Initialize is missing; nothing started"); FreeLibrary(extension); return; }
    smt::StartConfig config;
    config.features=started.first;
    config.features2=started.second;
    // From here the extension owns its module: on a hook error it keeps its trampolines, so it is never unloaded.
    const DWORD status=start(&config);
    std::uint64_t active=0,active2=0;
    if(const auto query=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_ActiveFeatures"))))
        query(&active);
    if(const auto query=reinterpret_cast<Exported>(reinterpret_cast<void*>(GetProcAddress(extension,"SMT_ActiveFeatures2"))))
        query(&active2);
    log.line("extension: status %lu (%s), active features 0x%llx, second word 0x%llx",status,status_name(status),
             static_cast<unsigned long long>(active),static_cast<unsigned long long>(active2));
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
        Log log(folder+L"stellaris_mt.log");
        if(!folder.empty()) start_extension(folder,log);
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

// Kept out of DllMain: its path buffers take about 64 KB of stack, and DllMain runs on every new thread of the game
// (DisableThreadLibraryCalls does not stop that for a DLL with TLS). A thread started with a small stack reservation
// would overflow on entry if DllMain's own frame held them.
__attribute__((noinline)) void process_attach(HINSTANCE instance) {
    self=instance;
    DisableThreadLibraryCalls(instance);
    if(main_module_is_game() && !arm_main_hook()) {
        Log log(own_folder()+L"stellaris_mt.log");
        log.line("Stellaris Multithreading loader %s: the game's WinMain cannot be found from its entry point; nothing started",
                 loader_version);
    }
}

// Under the loader lock: no DLL loading and no hooks here, only the jump at WinMain (kernel32 calls only). Its own frame
// stays small (see process_attach).
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) process_attach(instance);
    return TRUE;
}
