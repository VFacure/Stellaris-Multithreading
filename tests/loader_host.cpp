// A stand-in game for tests/loader_test.cpp with the MinGW runtime's start, whose shape the loader does not recognise (the
// "unknown start" case; tests/loader_msvc_host.cpp is the stand-in that starts like the game). Like
// the game it imports WINMM.dll, so Windows loads the loader from its folder. It writes what it saw to
// host_result.txt beside itself: which winmm.dll it got, whether a winmm call works, and what the stand-in extension
// recorded (stellaris_mt.dll, tests/loader_fake_extension.cpp).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <cstdio>
#include <string>

namespace {
struct FakeState { LONG sequence,started_at,crt_at; unsigned long long features; int entry_restored; unsigned long long features2; };
using MarkCrt=void(*)();
using QueryState=const FakeState*(*)();

// Runs during the host's C runtime start-up, after the loader's entry hook has (or has not) started the extension.
struct CrtMarker {
    CrtMarker() {
        if(HMODULE fake=GetModuleHandleW(L"stellaris_mt.dll"))
            if(auto mark=reinterpret_cast<MarkCrt>(reinterpret_cast<void*>(GetProcAddress(fake,"Fake_MarkCrt")))) mark();
    }
} marker;

std::wstring folder_of(HMODULE module) {
    wchar_t path[MAX_PATH];
    const DWORD n=GetModuleFileNameW(module,path,MAX_PATH);
    std::wstring text(path,n);
    return text.substr(0,text.find_last_of(L'\\'));
}
}

int wmain() {
    const std::wstring here=folder_of(nullptr);
    FILE* out=_wfopen((here+L"\\host_result.txt").c_str(),L"w");
    if(!out) return 3;
    HMODULE winmm=GetModuleHandleW(L"winmm.dll");
    std::fprintf(out,"winmm_from_host_folder=%d\n",winmm && _wcsicmp(folder_of(winmm).c_str(),here.c_str())==0);
    // timeGetTime is forwarded to the system copy; it must count milliseconds like GetTickCount.
    const DWORD a=timeGetTime(),b=GetTickCount();
    std::fprintf(out,"time_works=%d\n",(a>b?a-b:b-a)<1000);
    HMODULE fake=GetModuleHandleW(L"stellaris_mt.dll");
    std::fprintf(out,"extension_loaded=%d\n",fake!=nullptr);
    const auto query=fake?reinterpret_cast<QueryState>(reinterpret_cast<void*>(GetProcAddress(fake,"Fake_State"))):nullptr;
    if(query) {
        const auto* state=query();
        std::fprintf(out,"started=%d\nstarted_before_crt=%d\nfeatures=%llu\nentry_restored=%d\nfeatures2=%llu\n",state->started_at!=0,
                     state->started_at!=0 && state->crt_at!=0 && state->started_at<state->crt_at,state->features,state->entry_restored,
                     state->features2);
    }
    std::fprintf(out,"host_main_ran=1\n");
    std::fclose(out);
    return 0;
}
