// External diagnostic sampler. It never patches the game or executes game code.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include <algorithm>

struct Thread {
    DWORD id;
    HANDLE handle;
    ULONG64 cycles{};
};

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: smt_sample PID SECONDS INTERVAL_MS OUTPUT.jsonl\n");
        return 2;
    }
    DWORD pid = std::wcstoul(argv[1], nullptr, 10);
    unsigned seconds = std::wcstoul(argv[2], nullptr, 10);
    unsigned interval = std::wcstoul(argv[3], nullptr, 10);
    if (!pid || !seconds || seconds > 600 || interval < 10 || interval > 1000) return 2;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid);
    if (!process) { std::fprintf(stderr, "OpenProcess error %lu\n", GetLastError()); return 3; }
    FILE* out = _wfopen(argv[4], L"wb");
    if (!out) { CloseHandle(process); return 4; }
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
    // Empty symbol path avoids contacting symbol servers. Module RVAs suffice.
    bool symbols = SymInitialize(process, "", TRUE) != FALSE;
    HANDLE mods = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    MODULEENTRY32W mod{}; mod.dwSize = sizeof(mod);
    if (mods != INVALID_HANDLE_VALUE && Module32FirstW(mods, &mod)) do {
        char name[512]{};
        WideCharToMultiByte(CP_UTF8, 0, mod.szModule, -1, name, sizeof(name), nullptr, nullptr);
        std::fprintf(out, "{\"type\":\"module\",\"name\":\"%s\",\"base\":%llu,\"size\":%lu}\n",
                     name, (unsigned long long)mod.modBaseAddr, mod.modBaseSize);
    } while (Module32NextW(mods, &mod));
    if (mods != INVALID_HANDLE_VALUE) CloseHandle(mods);
    std::vector<Thread> threads;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
    if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &entry)) do {
        if (entry.th32OwnerProcessID != pid) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
        if (!h) continue;
        Thread t{entry.th32ThreadID, h};
        QueryThreadCycleTime(h, &t.cycles);
        threads.push_back(t);
        PWSTR desc = nullptr;
        GetThreadDescription(h, &desc);
        char name[512]{};
        if (desc) { WideCharToMultiByte(CP_UTF8, 0, desc, -1, name, sizeof(name), nullptr, nullptr); LocalFree(desc); }
        // Names are diagnostic only; escape special bytes for valid JSON.
        for (char& c : name) if (c == '"' || c == '\\' || (c && (unsigned char)c < 32)) c = '_';
        std::fprintf(out, "{\"type\":\"thread\",\"tid\":%lu,\"name\":\"%s\"}\n", t.id, name);
    } while (Thread32Next(snap, &entry));
    if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
    ULONGLONG start = GetTickCount64();
    unsigned samples = 0, failures = 0;
    while (GetTickCount64() - start < seconds * 1000ULL && WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
        for (auto& t : threads) {
            ULONG64 cycles = 0;
            if (!QueryThreadCycleTime(t.handle, &cycles)) continue;
            ULONG64 delta = cycles - t.cycles;
            t.cycles = cycles;
            if (!delta) continue; // Do not attribute sleeping-thread stacks to CPU work.
            CONTEXT ctx{}; ctx.ContextFlags = CONTEXT_FULL;
            if (SuspendThread(t.handle) == DWORD(-1)) { ++failures; continue; }
            bool ok = GetThreadContext(t.handle, &ctx) != FALSE;
            DWORD64 frames[32]{}; unsigned count = 0;
            if (ok) {
                frames[count++] = ctx.Rip;
                STACKFRAME64 frame{};
                frame.AddrPC.Offset = ctx.Rip; frame.AddrPC.Mode = AddrModeFlat;
                frame.AddrStack.Offset = ctx.Rsp; frame.AddrStack.Mode = AddrModeFlat;
                frame.AddrFrame.Offset = ctx.Rbp; frame.AddrFrame.Mode = AddrModeFlat;
                while (symbols && count < 32 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, t.handle,
                         &frame, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
                    if (!frame.AddrPC.Offset || (count > 1 && frame.AddrPC.Offset == frames[count-1])) break;
                    if (frame.AddrPC.Offset != frames[0]) frames[count++] = frame.AddrPC.Offset;
                }
            }
            DWORD resumed = ResumeThread(t.handle);
            if (resumed == DWORD(-1)) { std::fprintf(stderr, "FATAL ResumeThread failed for %lu: %lu\n", t.id, GetLastError()); return 5; }
            if (!ok) { ++failures; continue; }
            std::fprintf(out, "{\"type\":\"sample\",\"ms\":%llu,\"tid\":%lu,\"cycles_since_previous\":%llu,\"stack\":[",
                         GetTickCount64()-start, t.id, (unsigned long long)delta);
            for (unsigned i=0; i<count; ++i) std::fprintf(out, "%s%llu", i?",":"", (unsigned long long)frames[i]);
            std::fprintf(out, "]}\n"); ++samples;
        }
        Sleep(interval);
    }
    std::fprintf(out, "{\"type\":\"end\",\"elapsed_ms\":%llu,\"samples\":%u,\"failures\":%u}\n", GetTickCount64()-start, samples, failures);
    for (auto& t : threads) CloseHandle(t.handle);
    if (symbols) SymCleanup(process);
    CloseHandle(process); std::fclose(out);
    std::printf("Captured %u samples; %u failures. Sampling perturbs timing.\n", samples, failures);
    return failures ? 6 : 0;
}
