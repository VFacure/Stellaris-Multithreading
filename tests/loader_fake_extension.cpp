// A stand-in stellaris_mt.dll for tests/loader_test.cpp. It records what the loader asked for and when, and checks
// that the host's entry point and its WinMain hold their own bytes (the loader's jump removed) when the extension starts.
// Like the real DLL, it allocates through the host as it starts (Host_Allocate, in
// tests/loader_msvc_host.cpp): started before the host's runtime, that faults in RtlAllocateHeap (backlog I10).
// SMT_FAKE_VERSION in the environment makes it report another version, SMT_FAKE_STATUS makes SMT_Initialize return that
// status, and SMT_FAKE_PARTIAL makes it report one feature fewer than it was asked for. SMT_InitializeStable starts a
// fixed set (weekly_ai and tick_batch) and SMT_TurnOff turns everything off; each writes a log line saying so.
// As it starts it writes one line to stellaris_mt.log through the real DLL's writer (dll_files.cpp), as the real
// extension writes its start-up lines, while the loader still holds the log.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "dll_files.hpp"
#include "feature_names.hpp"
#include "smt_api.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)

namespace {
struct State {
    LONG sequence;
    LONG started_at;        // sequence number of SMT_Initialize, 0 if never called
    LONG crt_at;            // sequence number of the host's static constructor
    unsigned long long features;
    int entry_restored;     // 1 when the entry point's bytes equal the file's at SMT_Initialize
    unsigned long long features2;   // the second mask word; after the fields above, so older hosts read them where they were
    int main_restored;      // 1 when the host's WinMain (export host_winmain) holds the file's bytes at SMT_Initialize
    int allocated;          // 1 when an allocation through the host's Host_Allocate succeeded at SMT_Initialize
    int runtime_started;    // the host's Host_RuntimeStarted at SMT_Initialize: 1 started, 0 not yet, -1 not asked
} state{};
char version[32];

// True when the 14 bytes at `rva` of the host equal its file's.
bool matches_file(DWORD entry) {
    wchar_t path[MAX_PATH];
    if(!entry || !GetModuleFileNameW(nullptr,path,MAX_PATH)) return false;
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto* section=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i,++section) {
        if(entry<section->VirtualAddress || entry>=section->VirtualAddress+section->Misc.VirtualSize) continue;
        FILE* file=_wfopen(path,L"rb");
        if(!file) return false;
        unsigned char bytes[14];
        const bool read=std::fseek(file,static_cast<long>(section->PointerToRawData+entry-section->VirtualAddress),SEEK_SET)==0 &&
                        std::fread(bytes,1,sizeof(bytes),file)==sizeof(bytes);
        std::fclose(file);
        return read && std::memcmp(bytes,base+entry,sizeof(bytes))==0;
    }
    return false;
}
bool entry_matches_file() {
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    return matches_file(nt->OptionalHeader.AddressOfEntryPoint);
}
bool main_matches_file() {
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    const auto main=reinterpret_cast<unsigned char*>(GetProcAddress(GetModuleHandleW(nullptr),"host_winmain"));
    return main && matches_file(static_cast<DWORD>(main-base));
}
}

extern "C" __declspec(dllexport) const char* WINAPI SMT_Version() {
    const char* forced=std::getenv("SMT_FAKE_VERSION");
    std::snprintf(version,sizeof(version),"%s",forced?forced:SMT_STRINGIZE(SMT_VERSION));
    return version;
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_Initialize(void* parameter) {
    const auto* config=static_cast<const smt::StartConfig*>(parameter);
    state.started_at=++state.sequence;
    smt::append_dll_log("fake extension: a start-up line written while the loader holds its log");
    const bool known=config->magic==smt::api_magic && config->size==sizeof(smt::StartConfig);
    state.features=known?config->features:~0ull;
    state.features2=known?config->features2:~0ull;
    state.entry_restored=entry_matches_file();
    state.main_restored=main_matches_file();
    using Allocate=void*(*)(std::size_t);
    using Release=void(*)(void*);
    HMODULE host=GetModuleHandleW(nullptr);
    const auto allocate=reinterpret_cast<Allocate>(reinterpret_cast<void*>(GetProcAddress(host,"Host_Allocate")));
    const auto release=reinterpret_cast<Release>(reinterpret_cast<void*>(GetProcAddress(host,"Host_Free")));
    using RuntimeStarted=int(*)();
    const auto runtime=reinterpret_cast<RuntimeStarted>(reinterpret_cast<void*>(GetProcAddress(host,"Host_RuntimeStarted")));
    state.runtime_started=runtime?runtime():-1;
    if(allocate && release) {
        void* block=allocate(64);
        state.allocated=block!=nullptr;
        if(block) release(block);
    }
    const char* forced=std::getenv("SMT_FAKE_STATUS");
    return forced?static_cast<DWORD>(std::atoi(forced)):static_cast<DWORD>(smt::ok);
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_InitializeStable(void*) {
    smt::append_dll_log("fake extension: the stable start, its fixed set");
    smt::StartConfig config;
    config.features=smt::weekly_ai|smt::tick_batch;
    return SMT_Initialize(&config);
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_TurnOff(void*) {
    smt::append_dll_log("fake extension: everything turned off");
    state.features=0;
    state.features2=0;
    return 1;
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures(void* mask) {
    const unsigned long long active=std::getenv("SMT_FAKE_PARTIAL")?state.features&(state.features-1):state.features;
    std::memcpy(mask,&active,sizeof(active));
    return active!=0;
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures2(void* mask) {
    std::memcpy(mask,&state.features2,sizeof(state.features2));
    return state.features2!=0;
}
// The start report as the real DLL gives it (smt_api.hpp StartReport): a known stand-in build, one row per feature it
// was asked for, located by the manifest and injected when the start succeeded.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_LocateReport(void* parameter) {
    auto* report=static_cast<smt::StartReport*>(parameter);
    if(!report || report->magic!=smt::api_magic || report->size!=sizeof(smt::StartReport)) return smt::invalid_config;
    const std::uint32_t status=report->status;
    report->rows=0;
    report->known_build=1;
    std::snprintf(report->build,sizeof report->build,"stand_in");
    std::snprintf(report->game_label,sizeof report->game_label,"the loader test's stand-in game");
    std::memset(report->exe_sha256,'e',64);
    std::memset(report->dll_sha256,'f',64);
    bool all=true;
    for(const auto& feature:smt::feature_names) {
        if(!((feature.bit.first&state.features) || (feature.bit.second&state.features2)) || report->rows>=smt::start_report_rows) continue;
        smt::FeatureLocation& row=report->row[report->rows++];
        std::snprintf(row.name,sizeof row.name,"%.*s",static_cast<int>(feature.name.size()),feature.name.data());
        row.first=feature.bit.first;
        row.second=feature.bit.second;
        row.how=smt::LocateHow::manifest;
        row.injected=status==smt::ok;
        all=all && row.injected;
    }
    report->on=status==smt::ok && report->rows && all;
    return smt::ok;
}
// Called by the host's static constructor, during its C runtime start-up.
extern "C" __declspec(dllexport) void Fake_MarkCrt() { state.crt_at=++state.sequence; }
extern "C" __declspec(dllexport) const State* Fake_State() { return &state; }

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
