// A stand-in game for the dry run of tools/owner_sitting.ps1 (tests/test_owner_sitting.py). It is copied as
// stellaris.exe into a fake game folder, so the kit finds it by name. It holds a game state the way Stellaris does: a
// global pointer (exported as smt_fake_game_state, so the test can pass its RVA to the kit) to an object whose date,
// in hours, sits at +0xc0. The "owner" is a control file the kit writes in its unattended mode:
//   paused      the date stands still
//   run:<ms>    the date advances by one day (24 hours) every <ms> milliseconds
//   save        the tester saves: a new save file in SMT_FAKE_SAVE_DIR (once), the date standing still
//   close       the game exits
// The game state appears only after a short "load", as a loaded save would.
// Like the real game, it may touch the files (environment, for the test): SMT_FAKE_SAVE_DIR gets a new autosave
// and loses autosave_old.sav (the game's rotation), SMT_FAKE_SETTINGS is rewritten. SMT_FAKE_STALL_AFTER=<days> stops
// the date after that many days even while running (a game day that never ends); <run>:<days>:<ms> makes the <run>th
// run (counting each change from not running to running) advance one day every <ms> milliseconds, whatever the control
// asks, and stop after <days> of them. The slow, counted days fall inside the kit's timed window however long a busy PC
// makes the kit take to start reading (at the control's own 25 ms a day, they were over before it looked).
// While running, the main thread works as the game loop does (it spins rather than sleeps) and a second thread works a
// quarter of the time, as a worker would, so the kit's CPU measure has a busiest thread to find. SMT_FAKE_THREAD_FILE
// names a file that gets a line with the main thread's id at each start.
// Like the game it imports WINMM.dll, so a winmm.dll in its folder (the loader, step P of the kit) is loaded in place of the
// system copy and starts what sits beside it. SMT_FAKE_EXIT_AT_START=<code>[:<ms>] makes it exit with that code as it
// starts (after <ms> milliseconds), after the loader has run, as the game did in I10; with SMT_FAKE_WER_DIR it first
// leaves a Windows Error Reporting folder there (AppCrash_stellaris.exe_<pid>\Report.wer), as Windows does for a crash.
// SMT_FAKE_IGNORE_PAUSE=1 keeps it running when told to pause once it has run (an owner who missed the pause prompt).
// SMT_FAKE_UNLOAD_EXTENSION=1 unloads stellaris_mt.dll after the loader started it, so its log says ok while the
// module is gone.
// Its entry point has the shape of the game's (Microsoft's static runtime), which the loader reads to find WinMain
// (src/loader/game_start.hpp, I10):
//     fake_entry:       sub rsp,28h ; call fake_cookie ; add rsp,28h ; jmp fake_common_main
//     fake_common_main: ... lea rcx,[__ImageBase] ; call fake_winmain
// fake_winmain, where the loader starts the extension, hands over to MinGW's own start-up (mainCRTStartup), which sets up
// this program's C runtime and calls wmain. The build links it with -Wl,-e,fake_entry.
// Usage: stellaris.exe <control file>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>

extern "C" void fake_cookie() {}
asm(R"(
    .intel_syntax noprefix
    .text
    .globl fake_entry
fake_entry:
    sub rsp,0x28
    call fake_cookie
    add rsp,0x28
    .byte 0xe9
    .long fake_common_main-.-4
    int3
    int3
fake_common_main:
    push rbx
    sub rsp,0x20
    xor r9d,r9d
    xor r8d,r8d
    xor edx,edx
    lea rcx,[rip+__ImageBase]
    call fake_winmain
    int3
fake_winmain:
    sub rsp,0x28
    call mainCRTStartup
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    int3
    .att_syntax prefix
)");

struct GameState {
    unsigned char head[0xc0];
    volatile std::int32_t date_hours;
};
static GameState state{};
extern "C" __declspec(dllexport) GameState* volatile smt_fake_game_state = nullptr;

static void touch_owner_files() {
    wchar_t dir[1024], settings[1024];
    if (GetEnvironmentVariableW(L"SMT_FAKE_SAVE_DIR", dir, 1024)) {
        std::wstring folder(dir);
        if (FILE* file = _wfopen((folder + L"\\autosave_fake.sav").c_str(), L"wb")) { std::fputs("autosave", file); std::fclose(file); }
        DeleteFileW((folder + L"\\autosave_old.sav").c_str());
    }
    if (GetEnvironmentVariableW(L"SMT_FAKE_SETTINGS", settings, 1024))
        if (FILE* file = _wfopen(settings, L"wb")) { std::fputs("changed by the game", file); std::fclose(file); }
}

// The kit ends every state with a newline. A read that lacks it caught the file half rewritten (for example "run:2"
// of "run:25"), so the previous state stands.
static std::string read_control(const wchar_t* path) {
    static std::string previous = "paused";
    FILE* file = _wfopen(path, L"rb");
    if (!file) return previous;
    char text[64] = {};
    const std::size_t got = std::fread(text, 1, sizeof text - 1, file);
    std::fclose(file);
    std::string value(text, got);
    if (value.empty() || value.back() != '\n') return previous;
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r' || value.back() == ' ')) value.pop_back();
    previous = value;
    return value;
}

static volatile bool running = false;
static void spin(ULONGLONG ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    while (GetTickCount64() < until) {}
}
// The worker: busy 1 ms in 4 while the game runs.
static DWORD WINAPI worker(void*) {
    for (;;) {
        if (running) spin(1);
        Sleep(3);
    }
}

static void exit_at_start() {
    wchar_t code[32], dir[1024];
    if (!GetEnvironmentVariableW(L"SMT_FAKE_EXIT_AT_START", code, 32)) return;
    if (const wchar_t* delay = std::wcschr(code, L':')) Sleep(std::wcstoul(delay + 1, nullptr, 10));
    if (GetEnvironmentVariableW(L"SMT_FAKE_WER_DIR", dir, 1024)) {
        const std::wstring report = std::wstring(dir) + L"\\AppCrash_stellaris.exe_" + std::to_wstring(GetCurrentProcessId());
        CreateDirectoryW(report.c_str(), nullptr);
        if (FILE* file = _wfopen((report + L"\\Report.wer").c_str(), L"wb")) { std::fputs("EventType=APPCRASH\r\nSig[0].Value=stellaris.exe\r\n", file); std::fclose(file); }
    }
    ExitProcess(static_cast<UINT>(std::wcstoul(code, nullptr, 10)));
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    timeGetTime();  // the WINMM.dll import, as the game has it
    exit_at_start();
    wchar_t unload[8] = {};
    if (GetEnvironmentVariableW(L"SMT_FAKE_UNLOAD_EXTENSION", unload, 8) && unload[0] == L'1')
        if (HMODULE extension = GetModuleHandleW(L"stellaris_mt.dll")) FreeLibrary(extension);
    Sleep(300);  // the save loads
    touch_owner_files();
    wchar_t thread_file[1024];
    if (GetEnvironmentVariableW(L"SMT_FAKE_THREAD_FILE", thread_file, 1024))
        if (FILE* file = _wfopen(thread_file, L"ab")) { std::fprintf(file, "%lu\n", GetCurrentThreadId()); std::fclose(file); }
    CloseHandle(CreateThread(nullptr, 0, &worker, nullptr, 0, nullptr));
    wchar_t stall_text[32] = {};
    long stall_after = -1, stall_run = 0;   // stall_run 0: count every day
    unsigned long stall_day_ms = 0;          // the stall run's own day length (0: the control's)
    if (GetEnvironmentVariableW(L"SMT_FAKE_STALL_AFTER", stall_text, 32)) {
        wchar_t* colon = std::wcschr(stall_text, L':');
        if (colon) {
            stall_run = std::wcstol(stall_text, nullptr, 10);
            stall_after = std::wcstol(colon + 1, &colon, 10);
            if (*colon == L':') stall_day_ms = std::wcstoul(colon + 1, nullptr, 10);
        } else stall_after = std::wcstol(stall_text, nullptr, 10);
    }
    long days = 0, runs = 0, run_days = 0;
    bool was_running = false;
    state.date_hours = 19008000;  // 2200.01.01 in a 360-day calendar
    smt_fake_game_state = &state;
    ULONGLONG last = GetTickCount64();
    bool saved = false;
    wchar_t ignore_text[8] = {};
    const bool ignore_pause = GetEnvironmentVariableW(L"SMT_FAKE_IGNORE_PAUSE", ignore_text, 8) && ignore_text[0] == L'1';
    std::string last_run;
    for (;;) {
        std::string control = read_control(argv[1]);
        if (control.rfind("run:", 0) == 0) last_run = control;
        else if (ignore_pause && control == "paused" && !last_run.empty()) control = last_run;
        if (control == "close") return 0;
        wchar_t dir[1024];
        if (control == "save" && !saved && GetEnvironmentVariableW(L"SMT_FAKE_SAVE_DIR", dir, 1024)) {
            if (FILE* file = _wfopen((std::wstring(dir) + L"\\manual_save.sav").c_str(), L"wb")) { std::fputs("a manual save", file); std::fclose(file); }
            saved = true;
        }
        const ULONGLONG now = GetTickCount64();
        running = control.rfind("run:", 0) == 0;
        if (running && !was_running) { ++runs; run_days = 0; }
        was_running = running;
        if (running) {
            const bool stall_window = stall_run && runs == stall_run;
            const unsigned long ms = stall_window && stall_day_ms ? stall_day_ms : std::strtoul(control.c_str() + 4, nullptr, 10);
            const bool stalled = stall_after >= 0 && (stall_run ? runs == stall_run && run_days >= stall_after : days >= stall_after);
            if (ms && now - last >= ms && !stalled) { state.date_hours = state.date_hours + 24; last = now; ++days; ++run_days; }
            spin(5);
        } else {
            last = now;
            Sleep(5);
        }
    }
}
