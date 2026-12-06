"""I8, the lifecycle audit: tools/lifecycle_audit.py passes on the DLL's sources and catches what it must.

Usage: test_lifecycle_audit.py [BUILD_DIRECTORY]   (the argument is accepted for test.ps1 and unused: the audit reads sources)

Each mutation changes a copy of the sources in memory, never a file, and the audit must fail on it:
  a second thread creator; a std::thread outside the pool; a pool worker that is joined; a DllMain that does work; an
  unpinned DLL; MH_Uninitialize; FreeLibrary; VirtualFree in an apply function; a latch shutdown that no longer undoes
  one change kind (each of the five); one that does not disable the detours or restore the defines; one that is not
  retried; an immediate MH_EnableHook; a detour created but never queued.
"""
from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import lifecycle_audit  # noqa: E402


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def mutate(sources, name, old, new, count=1):
    text = sources[name]
    if text.count(old) < 1:
        fail(f"mutation anchor not found in {name}: {old[:60]!r}")
    out = dict(sources)
    out[name] = text.replace(old, new, count)
    return out


def main() -> None:
    sources = lifecycle_audit.dll_sources()
    findings, notes = lifecycle_audit.check(sources)
    if findings:
        fail("the audit does not pass on the sources: " + "; ".join(findings))
    if set(notes["threads"]["createthread"]) != {"multiplayer_latch.cpp", "world_stop.cpp", "crash_dump.cpp", "script_watch_mods.cpp",
                                                       "asset_read_ahead.cpp", "script_sampler.cpp"} or set(notes["threads"]["std_thread"]) != {"parallel_pool.cpp"}:
        fail("the thread inventory is not the latch's watcher, the pool's workers, the world stop's watchdog, the crash "
             "dump thread, the script watch's mod index thread, the texture read-ahead and the script sampler")
    if sorted(notes["pages_freed_only_while_preparing"]) != ["call_redirect.cpp:prepare_relays", "mid_hook.cpp:prepare_mid_hooks"]:
        fail("the executable pages freed while preparing are not the two known ones")
    if not all(notes["change_kinds"].values()) or notes["detours"]["applied"] < 1:
        fail("the audit did not see every change kind and the detour application")

    ext = "extension.cpp"
    mutations = [
        ("a second thread creator", mutate(sources, "research_cadence.cpp", "namespace smt {", "namespace smt {\nstatic void x(){CreateThread(nullptr,0,nullptr,nullptr,0,nullptr);}", 1)),
        ("a std::thread outside the pool", mutate(sources, "weekly_ai.cpp", "namespace smt {", "namespace smt {\nstatic void x(){std::thread([]{}).detach();}", 1)),
        ("a joined pool worker", mutate(sources, "parallel_pool.cpp", "std::thread(worker_loop).detach();", "std::thread(worker_loop).join();")),
        ("a DllMain that works", mutate(sources, ext, "BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }", "BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { Sleep(1); return TRUE; }")),
        ("an unpinned DLL", mutate(sources, ext, "GET_MODULE_HANDLE_EX_FLAG_PIN", "GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT")),
        ("MH_Uninitialize", mutate(sources, ext, "BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }", "static void x(){MH_Uninitialize();}\nBOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }")),
        ("FreeLibrary", mutate(sources, "weekly_ai.cpp", "namespace smt {", "namespace smt {\nstatic void x(){FreeLibrary(nullptr);}", 1)),
        ("a free inside an apply function", mutate(sources, "call_redirect.cpp", "bool apply_call_redirects(const CallRedirect* redirects, std::size_t count, bool restore) noexcept {",
                                                  "bool apply_call_redirects(const CallRedirect* redirects, std::size_t count, bool restore) noexcept {\n    VirtualFree(nullptr, 0, MEM_RELEASE);")),
        ("a shutdown that keeps the code patches", mutate(sources, ext, "smt::apply_code_patches(latch_base,*latch_build,patched,true)", "true")),
        ("a shutdown that keeps the call redirects", mutate(sources, ext, "(!calls_redirected || smt::apply_call_redirects(call_redirects,call_redirect_count,true))", "true")),
        ("a shutdown that keeps the mid hooks", mutate(sources, ext, "(!ai_mid_written || smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true))", "true")),
        ("a shutdown that keeps the live patches", mutate(sources, ext, "(!numeric_written || smt::apply_live_patches(numeric_patches,numeric_count,true))", "true")),
        ("a shutdown that keeps the square root jumps", mutate(sources, ext, "(!isqrt_written || smt::apply_live_patches(isqrt_patches,isqrt_count,true))", "true")),
        ("a shutdown that keeps the save sections", mutate(sources, ext, "(!save_sections_written || smt::apply_save_sections(true))", "true")),
        ("a shutdown that leaves the detours", mutate(sources, ext, "bool queued=MH_QueueDisableHook(MH_ALL_HOOKS)==MH_OK;", "bool queued=true;")),
        ("a shutdown that keeps the tuned defines", mutate(sources, ext, "smt::restore_tuned_defines();", "")),
        ("a shutdown that is not retried", mutate(sources, ext, "for(unsigned attempt=0;attempt<50 && !latch_shut_down(nullptr);++attempt) Sleep(10);", "latch_shut_down(nullptr);")),
        ("an immediate enable", mutate(sources, "weekly_ai.cpp", "namespace smt {", "namespace smt {\nstatic void x(){MH_EnableHook(nullptr);}", 1)),
        ("a detour never queued", mutate(sources, ext, "MH_QueueEnableHook(request)!=MH_OK", "false")),
    ]
    for name, mutated in mutations:
        found, _ = lifecycle_audit.check(mutated)
        if not found:
            fail(f"the audit missed: {name}")
    print(f"lifecycle audit: passes on the sources; threads, unloading, the latch's undo of five change kinds and the detour "
          f"queue checked; {len(mutations)} of {len(mutations)} mutations caught")


if __name__ == "__main__":
    main()
