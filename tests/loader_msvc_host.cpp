// A stand-in game for tests/loader_test.cpp that starts the way stellaris.exe does (backlog I10). Copied into a temporary
// folder as stellaris.exe, it imports WINMM.dll, so Windows loads the loader from its folder.
//
// It is linked without a C runtime (-nostartfiles) and its entry point has the shape of Microsoft's static runtime:
//     msvc_entry:  sub rsp,28h ; call host_cookie ; add rsp,28h ; jmp host_common_main
//     host_common_main: ... call host_runtime_start ... lea rcx,[__ImageBase] ; call host_winmain
// host_runtime_start is its "runtime start": only then does host_heap hold a heap, as the game's __acrt_heap does. Before
// it, Host_Allocate is HeapAlloc on a null heap, which faults in RtlAllocateHeap exactly as the game did when the old
// loader started the extension at the entry point. The stand-in extension (tests/loader_fake_extension.cpp) allocates
// through Host_Allocate as it starts, like the allocation cache's probe.
//
// host_winmain writes what it saw to host_result.txt beside itself, with Win32 calls only.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <cstddef>

extern "C" {
HANDLE host_heap=nullptr;
__declspec(dllexport) void* Host_Allocate(std::size_t bytes) { return HeapAlloc(host_heap,0,bytes); }
__declspec(dllexport) void Host_Free(void* block) { HeapFree(host_heap,0,block); }
// Asked by the stand-in extension as it starts: 1 once host_runtime_start has run.
__declspec(dllexport) int Host_RuntimeStarted() { return host_heap!=nullptr; }
void host_cookie() {}
void host_runtime_start();
__declspec(dllexport) int host_winmain(HINSTANCE instance,HINSTANCE previous,char* command_line,int show);
}

asm(R"(
    .intel_syntax noprefix
    .text
    .globl msvc_entry
msvc_entry:
    sub rsp,0x28
    call host_cookie
    add rsp,0x28
    .byte 0xe9
    .long host_common_main-.-4
    int3
    int3
host_common_main:
    push rbx
    sub rsp,0x20
    call host_runtime_start
    mov r9d,7
    lea r8,[rip+host_command_line]
    xor edx,edx
    lea rcx,[rip+__ImageBase]
    call host_winmain
    mov ecx,eax
    call qword ptr [rip+__imp_ExitProcess]
    int3
    .att_syntax prefix
)");

namespace {
struct FakeState { LONG sequence,started_at,crt_at; unsigned long long features; int entry_restored; unsigned long long features2;
                   int main_restored,allocated,runtime_started; };
using MarkCrt=void(*)();
using QueryState=const FakeState*(*)();

// A tiny writer: no C runtime here.
struct Out {
    HANDLE file;
    void text(const char* s) { DWORD w=0; DWORD n=0; while(s[n]) ++n; WriteFile(file,s,n,&w,nullptr); }
    void number(unsigned long long v) {
        char digits[24]; int n=0;
        do { digits[n++]=static_cast<char>('0'+v%10); v/=10; } while(v);
        char reversed[24]; for(int i=0;i<n;++i) reversed[i]=digits[n-1-i];
        reversed[n]=0; text(reversed);
    }
    void fact(const char* key,unsigned long long value) { text(key); text("="); number(value); text("\n"); }
};

// The folder of `module`, with its trailing backslash; `out` holds MAX_PATH characters.
DWORD folder_of(HMODULE module,wchar_t* out) {
    DWORD n=GetModuleFileNameW(module,out,MAX_PATH);
    while(n && out[n-1]!=L'\\') --n;
    out[n]=0;
    return n;
}
}

extern "C" const char host_command_line[]="stand-in";

extern "C" void host_runtime_start() {
    host_heap=GetProcessHeap();
    if(HMODULE fake=GetModuleHandleW(L"stellaris_mt.dll"))
        if(auto mark=reinterpret_cast<MarkCrt>(reinterpret_cast<void*>(GetProcAddress(fake,"Fake_MarkCrt")))) mark();
}

extern "C" int host_winmain(HINSTANCE instance,HINSTANCE previous,char* command_line,int show) {
    wchar_t here[MAX_PATH],path[MAX_PATH],other[MAX_PATH];
    const DWORD n=folder_of(nullptr,here);
    for(DWORD i=0;i<=n;++i) path[i]=here[i];
    const wchar_t name[]=L"host_result.txt";
    for(DWORD i=0;i<sizeof(name)/sizeof(wchar_t);++i) path[n+i]=name[i];
    Out out{CreateFileW(path,GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr)};
    if(out.file==INVALID_HANDLE_VALUE) return 3;
    HMODULE winmm=GetModuleHandleW(L"winmm.dll");
    out.fact("winmm_from_host_folder",winmm && folder_of(winmm,other)==n && CompareStringOrdinal(other,-1,here,-1,TRUE)==CSTR_EQUAL);
    // timeGetTime is forwarded to the system copy; it must count milliseconds like GetTickCount.
    const DWORD a=timeGetTime(),b=GetTickCount();
    out.fact("time_works",(a>b?a-b:b-a)<1000);
    // WinMain got the runtime's own arguments, through the loader's jump and back.
    out.fact("arguments_forwarded",instance==GetModuleHandleW(nullptr) && !previous && command_line==host_command_line && show==7);
    HMODULE fake=GetModuleHandleW(L"stellaris_mt.dll");
    out.fact("extension_loaded",fake!=nullptr);
    const auto query=fake?reinterpret_cast<QueryState>(reinterpret_cast<void*>(GetProcAddress(fake,"Fake_State"))):nullptr;
    if(query) {
        const auto* state=query();
        out.fact("started",state->started_at!=0);
        out.fact("started_after_runtime",state->started_at!=0 && state->runtime_started==1);
        out.fact("features",state->features);
        out.fact("entry_restored",state->entry_restored);
        out.fact("main_restored",state->main_restored);
        out.fact("allocated",state->allocated);
        out.fact("features2",state->features2);
    }
    out.fact("host_main_ran",1);
    CloseHandle(out.file);
    return 0;
}
