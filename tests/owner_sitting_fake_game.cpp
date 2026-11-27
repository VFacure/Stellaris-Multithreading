// A stand-in game for the dry run of tools/owner_sitting.ps1 (tests/test_owner_sitting.py). It is copied as
// stellaris.exe into a fake game folder, so the kit finds it by name. It holds a game state the way Stellaris does: a
// global pointer (exported as smt_fake_game_state, so the test can pass its RVA to the kit) to an object whose date,
// in hours, sits at +0xc0. The "owner" is a control file the kit writes in its unattended mode:
//   paused      the date stands still
//   run:<ms>    the date advances by one day (24 hours) every <ms> milliseconds
//   save        the owner saves: a new save file in SMT_FAKE_SAVE_DIR (once), the date standing still
//   close       the game exits
// The game state appears only after a short "load", as a loaded save would.
// Like the real game, it may touch the owner's files (environment, for the test): SMT_FAKE_SAVE_DIR gets a new autosave
// and loses autosave_old.sav (the game's rotation), SMT_FAKE_SETTINGS is rewritten. SMT_FAKE_STALL_AFTER=<days> stops
// the date after that many days even while running (a game day that never ends).
// While running, the main thread works as the game loop does (it spins rather than sleeps) and a second thread works a
// quarter of the time, as a worker would, so the kit's CPU measure (M-67) has a busiest thread to find. SMT_FAKE_THREAD_FILE
// names a file that gets a line with the main thread's id at each start.
// Usage: stellaris.exe <control file>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    Sleep(300);  // the save loads
    touch_owner_files();
    wchar_t thread_file[1024];
    if (GetEnvironmentVariableW(L"SMT_FAKE_THREAD_FILE", thread_file, 1024))
        if (FILE* file = _wfopen(thread_file, L"ab")) { std::fprintf(file, "%lu\n", GetCurrentThreadId()); std::fclose(file); }
    CloseHandle(CreateThread(nullptr, 0, &worker, nullptr, 0, nullptr));
    wchar_t stall_text[32] = {};
    const long stall_after = GetEnvironmentVariableW(L"SMT_FAKE_STALL_AFTER", stall_text, 32) ? std::wcstol(stall_text, nullptr, 10) : -1;
    long days = 0;
    state.date_hours = 19008000;  // 2200.01.01 in a 360-day calendar
    smt_fake_game_state = &state;
    ULONGLONG last = GetTickCount64();
    bool saved = false;
    for (;;) {
        const std::string control = read_control(argv[1]);
        if (control == "close") return 0;
        wchar_t dir[1024];
        if (control == "save" && !saved && GetEnvironmentVariableW(L"SMT_FAKE_SAVE_DIR", dir, 1024)) {
            if (FILE* file = _wfopen((std::wstring(dir) + L"\\manual_save.sav").c_str(), L"wb")) { std::fputs("a manual save", file); std::fclose(file); }
            saved = true;
        }
        const ULONGLONG now = GetTickCount64();
        running = control.rfind("run:", 0) == 0;
        if (running) {
            const unsigned long ms = std::strtoul(control.c_str() + 4, nullptr, 10);
            if (ms && now - last >= ms && (stall_after < 0 || days < stall_after)) { state.date_hours = state.date_hours + 24; last = now; ++days; }
            spin(5);
        } else {
            last = now;
            Sleep(5);
        }
    }
}
