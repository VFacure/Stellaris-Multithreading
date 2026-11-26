// A stand-in stellaris_mt.dll for tests/loader_test.cpp. It records what the loader asked for and when, and checks
// that the host's entry point holds its own bytes again (the loader's jump removed) when the extension starts.
// SMT_FAKE_VERSION in the environment makes it report another version.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
    unsigned long long features2;   // the second mask word; last, so the host reads the fields above where they were
} state{};
char version[32];

bool entry_matches_file() {
    wchar_t path[MAX_PATH];
    if(!GetModuleFileNameW(nullptr,path,MAX_PATH)) return false;
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const DWORD entry=nt->OptionalHeader.AddressOfEntryPoint;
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
}

extern "C" __declspec(dllexport) const char* WINAPI SMT_Version() {
    const char* forced=std::getenv("SMT_FAKE_VERSION");
    std::snprintf(version,sizeof(version),"%s",forced?forced:SMT_STRINGIZE(SMT_VERSION));
    return version;
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_Initialize(void* parameter) {
    const auto* config=static_cast<const smt::StartConfig*>(parameter);
    state.started_at=++state.sequence;
    const bool known=config->magic==smt::api_magic && config->size==sizeof(smt::StartConfig);
    state.features=known?config->features:~0ull;
    state.features2=known?config->features2:~0ull;
    state.entry_restored=entry_matches_file();
    return smt::ok;
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures(void* mask) {
    std::memcpy(mask,&state.features,sizeof(state.features));
    return state.features!=0;
}
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures2(void* mask) {
    std::memcpy(mask,&state.features2,sizeof(state.features2));
    return state.features2!=0;
}
// Called by the host's static constructor, during its C runtime start-up.
extern "C" __declspec(dllexport) void Fake_MarkCrt() { state.crt_at=++state.sequence; }
extern "C" __declspec(dllexport) const State* Fake_State() { return &state; }

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
