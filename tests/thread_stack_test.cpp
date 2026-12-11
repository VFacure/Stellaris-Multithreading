// The built winmm.dll (the loader) and stellaris_mt.dll, loaded into a process, must let a thread with a small stack
// reservation start. Windows runs every loaded DLL's entry point on each new thread (DisableThreadLibraryCalls does not
// stop that for a DLL with TLS), before the thread's own function, so an entry point whose frame is large overflows a
// small thread on entry. An early development build did that: the loader's DllMain held 64 KB of path buffers, and the script
// sampler's 64 KB thread died at game start with a stack overflow.
// Usage: thread_stack_test.exe <winmm.dll> <stellaris_mt.dll>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

static DWORD WINAPI quiet(void*) { return 7; }

// A thread with `reserve` bytes of stack reserved runs and returns.
static void small_thread(SIZE_T reserve) {
    HANDLE thread = CreateThread(nullptr, reserve, &quiet, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    check(thread != nullptr, "create a small thread");
    check(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "the small thread ends");
    DWORD code = 0;
    check(GetExitCodeThread(thread, &code) && code == 7, "the small thread starts and returns (no stack overflow on entry)");
    CloseHandle(thread);
}

int wmain(int argc, wchar_t** argv) {
    check(argc == 3, "usage: thread_stack_test.exe <winmm.dll> <stellaris_mt.dll>");
    // The loader under another name, so the system's winmm.dll stays what the process uses. Its DllMain arms nothing
    // here: the main module is not stellaris.exe.
    wchar_t temp[MAX_PATH];
    check(GetTempPathW(MAX_PATH, temp) > 0, "temp folder");
    const std::wstring folder = std::wstring(temp) + L"smt_thread_stack_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    check(CreateDirectoryW(folder.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS, "test folder");
    const std::wstring loader = folder + L"smt_loader_copy.dll", extension = folder + L"stellaris_mt.dll";
    check(CopyFileW(argv[1], loader.c_str(), FALSE) && CopyFileW(argv[2], extension.c_str(), FALSE), "copy the built DLLs");
    HMODULE a = LoadLibraryW(loader.c_str());
    check(a != nullptr, "load the loader");
    HMODULE b = LoadLibraryW(extension.c_str());
    check(b != nullptr, "load the extension");
    for (SIZE_T reserve : {SIZE_T{16 * 1024}, SIZE_T{64 * 1024}, SIZE_T{128 * 1024}})
        for (int k = 0; k < 4; ++k) small_thread(reserve);
    FreeLibrary(b);
    FreeLibrary(a);
    DeleteFileW(loader.c_str());
    DeleteFileW(extension.c_str());
    RemoveDirectoryW(folder.c_str());
    std::printf("thread_stack_test: threads with 16, 64 and 128 KB stacks start and end with the loader and the extension loaded\n");
    return 0;
}
