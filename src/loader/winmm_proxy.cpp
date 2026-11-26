// The loader: a winmm.dll that sits beside stellaris.exe and starts the extension with the game.
//
// Where it hooks in. stellaris.exe imports WINMM.dll, and winmm is not a known DLL, so Windows loads this file from the
// game folder in place of the system copy. Every winmm export is forwarded to the system copy by the linker
// (winmm.def), so this file holds no code for them. Its DllMain runs while the game's imports are being loaded, under
// the loader lock, so it only does one thing there: it replaces the first 14 bytes of the executable's entry point with
// a jump to game_entry. When Windows then starts the game, game_entry puts those bytes back, starts the extension and
// jumps on to the real entry point.
//
// Why that moment. It is early enough: the game's C runtime has not started, so no allocation, define read or
// database load has happened yet, which is what the load-time features and the define reader hooks need. It is late
// enough: every DLL the game imports is loaded and initialized, the loader lock is released, and only the game's main
// thread exists, so loading a DLL and installing hooks are both safe.
//
// What it starts. stellaris_mt.ini beside this file chooses the features (settings_file.hpp). stellaris_mt.dll beside
// it is loaded by full path and must report this loader's own version; then SMT_Initialize checks the exact build,
// the reviewed bytes of every hooked routine and the multiplayer flag before it hooks anything, and keeps every
// feature out of a multiplayer session opened later (multiplayer_latch.hpp). Each start writes one
// short stellaris_mt.log beside this file, replacing the last one. A missing or invalid file, an unknown build or any
// refusal leaves the game running unmodified.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "smt_api.hpp"
#include "settings_file.hpp"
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
constexpr std::size_t jump_size=14;  // jmp qword ptr [rip+0] ; dq target
constexpr DWORD max_settings_bytes=65536;
using EntryPoint=DWORD (WINAPI*)(void*);
using Exported=DWORD (WINAPI*)(void*);
using VersionQuery=const char* (WINAPI*)();

HMODULE self=nullptr;
unsigned char* entry_point=nullptr;
unsigned char saved_entry[jump_size];

std::wstring own_folder() {
    wchar_t path[32768];
    const DWORD n=GetModuleFileNameW(self,path,32768);
    if(!n || n>=32768) return {};
    std::wstring folder(path,n);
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
class Log {
    HANDLE file=INVALID_HANDLE_VALUE;
public:
    explicit Log(const std::wstring& path) {
        file=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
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
    wchar_t game[32768];
    const DWORD n=GetModuleFileNameW(nullptr,game,32768);
    log.line("Stellaris Multithreading loader %s",loader_version);
    log.line("game: %s",utf8(std::wstring(game,n<32768?n:0)).c_str());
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
    log.line("settings: features 0x%llx, second word 0x%llx",static_cast<unsigned long long>(settings.enabled.first),
             static_cast<unsigned long long>(settings.enabled.second));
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
    config.features=settings.enabled.first;
    config.features2=settings.enabled.second;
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

// The game's real entry point runs right after this returns; the bytes are back before anything else reads them.
extern "C" DWORD WINAPI game_entry(void* parameter) {
    DWORD protection=0;
    if(VirtualProtect(entry_point,jump_size,PAGE_EXECUTE_READWRITE,&protection)) {
        std::memcpy(entry_point,saved_entry,jump_size);
        VirtualProtect(entry_point,jump_size,protection,&protection);
        FlushInstructionCache(GetCurrentProcess(),entry_point,jump_size);
    }
    {
        const auto folder=own_folder();
        Log log(folder+L"stellaris_mt.log");
        if(!folder.empty()) start_extension(folder,log);
    }
    return reinterpret_cast<EntryPoint>(entry_point)(parameter);
}

bool main_module_is_game() {
    wchar_t path[32768];
    const DWORD n=GetModuleFileNameW(nullptr,path,32768);
    if(!n || n>=32768) return false;
    const wchar_t* name=path;
    for(const wchar_t* c=path;*c;++c) if(*c==L'\\' || *c==L'/') name=c+1;
    return _wcsicmp(name,L"stellaris.exe")==0;
}

bool arm_entry_hook() {
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE) return false;
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
       !nt->OptionalHeader.AddressOfEntryPoint) return false;
    entry_point=base+nt->OptionalHeader.AddressOfEntryPoint;
    unsigned char jump[jump_size]={0xff,0x25,0,0,0,0};
    const auto target=reinterpret_cast<std::uint64_t>(&game_entry);
    std::memcpy(jump+6,&target,sizeof(target));
    DWORD protection=0;
    if(!VirtualProtect(entry_point,jump_size,PAGE_EXECUTE_READWRITE,&protection)) return false;
    std::memcpy(saved_entry,entry_point,jump_size);
    std::memcpy(entry_point,jump,jump_size);
    VirtualProtect(entry_point,jump_size,protection,&protection);
    FlushInstructionCache(GetCurrentProcess(),entry_point,jump_size);
    return true;
}
}

// Under the loader lock: no DLL loading and no hooks here, only the entry-point jump (kernel32 calls only).
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) {
        self=instance;
        DisableThreadLibraryCalls(instance);
        if(main_module_is_game() && !arm_entry_hook()) {
            Log log(own_folder()+L"stellaris_mt.log");
            log.line("Stellaris Multithreading loader %s: the game's entry point cannot be found; nothing started",loader_version);
        }
    }
    return TRUE;
}
