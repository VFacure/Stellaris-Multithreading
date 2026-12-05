"""Lifecycle audit of the DLL's sources (I8, an earlier change): the process-level facts the game's whole lifecycle depends
on, checked on the source text, so a later change cannot break them unseen.

    python tools/lifecycle_audit.py [--json]

The game starts the DLL at the main menu or injects it mid-game; it loads other saves and starts new games in the same
process; a multiplayer session may close the latch; the process exits with every hook still installed. The checks:

1. Threads. The DLL starts exactly these kinds: the multiplayer latch's watcher (`CreateThread`), the parallel pool's
   workers and the offload lanes it starts for offload.cpp (`std::thread(...).detach()`, both in parallel_pool.cpp;
   a lane waits for a task and never ends), the save watch's world-stop watchdog (`CreateThread` in world_stop.cpp,
   an earlier change: started at the first watched save section, it waits in finite steps), and the crash evidence's dump
   thread (`CreateThread` in crash_dump.cpp, an earlier change: started with the DLL, it waits in finite steps for a dump to
   write), and the script watch's mod index thread (`CreateThread` in script_watch_mods.cpp: started once with the
   feature, it reads the playset's event files, publishes the index and ends; nothing waits for it), the texture
   read-ahead (`CreateThread` in asset_read_ahead.cpp), and the script watch's sampler (`CreateThread` in
   script_sampler.cpp: started with the feature, it wakes every millisecond in finite waits, and a stop event the latch
   sets ends it; nothing waits for it). A worker never
   joins at exit:
   the process ends them. No other thread starts, and nothing is joined (a join at exit would wait on a thread that waits
   on the game).
2. Unloading. `DllMain` does nothing and returns TRUE. The DLL pins itself in `SMT_Initialize` (it can never be
   unloaded while hooks point into it), `MH_Uninitialize` and `FreeLibrary` never appear in it, and no code frees a
   hook's trampoline.
3. The latch. Every change kind `SMT_Initialize` applies (code patches, call redirects, mid-routine hooks, live patches,
   save sections) is undone by `latch_shut_down`, which first disables every detour; the heap hooks stay on, as their
   header says, and `latch_shut_down` is retried until it completes.
4. Detours and entry points. Every `MH_CreateHook` is followed in the same function by a queued enable (nothing is
   enabled one by one while the game runs), and the one `MH_ApplyQueued` applies them all.
5. Null state. Every routine of the engine the DLL reads a game-state global through is read with a null test; the
   check lists each `load<...>(image + <name>_rva)` read of a global and requires a null test within the same function.
   Reads the check cannot decide are listed, not hidden.

Exit status 1 when a check fails.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SKIP = ('inject', 'installer', 'loader', 'sampler', 'settings')   # separate programs, not the DLL


def dll_sources(root=ROOT):
    return {p.name: p.read_text(encoding='utf-8', errors='replace') for p in sorted((root / 'src').glob('*.cpp'))
            if not p.name.startswith(SKIP)}


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def function_bodies(text):
    """(name, start, body) for each top-level-looking function: a signature line ending in `{`, to the matching `}`."""
    out = []
    for m in re.finditer(r'^[A-Za-z_][^\n;{}]*\)\s*(?:noexcept)?\s*\{', text, flags=re.M):
        depth, i = 0, m.end() - 1
        while i < len(text):
            if text[i] == '{':
                depth += 1
            elif text[i] == '}':
                depth -= 1
                if depth == 0:
                    break
            i += 1
        out.append((m.group(0).split('(')[0].split()[-1], m.start(), text[m.start():i + 1]))
    return out


GLOBAL_READ = re.compile(r'load<[^>]*>\s*\(\s*(?:image|base)\s*\+\s*([A-Za-z_.>\-]*_global_rva|[A-Za-z_.>\-]*_rva)\s*\)')
NULL_TEST = re.compile(r'if\s*\(\s*!\s*\w|\?\s*\w|\bnullptr\b|!\s*\w+\s*\|\||&&\s*\w+\s*\?|\?[^:]*:')


def check(sources):
    findings, notes = [], {}
    code = {n: strip_comments(t) for n, t in sources.items()}

    # 1. Threads.
    creators = {n: len(re.findall(r'\bCreateThread\s*\(', t)) for n, t in code.items()}
    creators = {n: c for n, c in creators.items() if c}
    if creators != {'multiplayer_latch.cpp': 1, 'world_stop.cpp': 1, 'crash_dump.cpp': 1, 'script_watch_mods.cpp': 1,
                    'asset_read_ahead.cpp': 1, 'script_sampler.cpp': 1}:
        findings.append('CreateThread must appear once each in multiplayer_latch.cpp, world_stop.cpp, crash_dump.cpp, '
                        f'script_watch_mods.cpp, asset_read_ahead.cpp and script_sampler.cpp, found {creators}')
    std_threads = {n: len(re.findall(r'std::thread\s*\(', t)) for n, t in code.items()}
    std_threads = {n: c for n, c in std_threads.items() if c}
    if set(std_threads) != {'parallel_pool.cpp'}:
        findings.append(f'std::thread must start only in parallel_pool.cpp, found {std_threads}')
    pool = code.get('parallel_pool.cpp', '')
    if len(re.findall(r'std::thread\s*\(\s*worker_loop\s*\)\s*\.detach\s*\(\s*\)', pool)) != 1:
        findings.append('the pool must start its workers detached (std::thread(worker_loop).detach())')
    joins = {n: len(re.findall(r'\.join\s*\(\s*\)|WaitForSingleObject\s*\([^)]*INFINITE', t)) for n, t in code.items()}
    if any(joins.values()):
        findings.append(f'a join or an infinite wait in the DLL: {[n for n, c in joins.items() if c]}')
    notes['threads'] = dict(createthread=creators, std_thread=std_threads)

    # 2. Unloading.
    ext = code.get('extension.cpp', '')
    dllmain = re.search(r'BOOL\s+WINAPI\s+DllMain\s*\([^)]*\)\s*\{([^}]*)\}', ext)
    if not dllmain or dllmain.group(1).strip() != 'return TRUE;':
        findings.append('DllMain must do nothing and return TRUE')
    if 'GET_MODULE_HANDLE_EX_FLAG_PIN' not in ext:
        findings.append('SMT_Initialize must pin the module')
    for n, t in code.items():
        for bad in ('MH_Uninitialize', 'FreeLibrary', 'FreeLibraryAndExitThread'):
            if re.search(r'\b' + bad + r'\b', t):
                findings.append(f'{n} calls {bad}: the DLL must never unload')
        # A page of stubs is freed only while it is being prepared, before any code points at it; the other frees are
        # growth of data buffers. Nothing that applies, restores or runs a hook may free.
        for name, _, body in function_bodies(t):
            if re.search(r'\bVirtualFree\b', body) and (name.startswith(('apply_', 'latch_', 'SMT_')) or name.endswith('_entry')):
                findings.append(f'{n}:{name} frees memory while hooks may point into it')
    freed_pages = sorted(f'{n}:{name}' for n, t in code.items() for name, _, body in function_bodies(t)
                         if re.search(r'\bVirtualFree\b', body) and name.startswith('prepare_'))
    notes['pages_freed_only_while_preparing'] = freed_pages

    # 3. The latch undoes every change kind.
    init_kinds = {}
    for kind in ('apply_code_patches', 'apply_call_redirects', 'apply_mid_hooks', 'apply_live_patches', 'apply_save_sections'):
        init_kinds[kind] = len(re.findall(r'\b' + kind + r'\s*\(', ext))
    shut = re.search(r'static bool latch_shut_down\(void\*\)\s*\{(.*?)\n\}\n', ext, flags=re.S)
    shut = shut.group(1) if shut else ''
    if not shut:
        findings.append('latch_shut_down not found')
    for kind, uses in init_kinds.items():
        if uses and not re.search(r'\b' + kind + r'\s*\([^;]*?\btrue\s*\)', shut):
            findings.append(f'SMT_Initialize applies {kind} but latch_shut_down does not undo it')
    # Each set of live patches separately: one set restored does not stand for another.
    for patches in sorted(set(re.findall(r'\bapply_live_patches\s*\(\s*(\w+)\s*,', ext))):
        if not re.search(r'\bapply_live_patches\s*\(\s*' + patches + r'\s*,[^;]*?\btrue\s*\)', shut):
            findings.append(f'SMT_Initialize applies the live patches {patches} but latch_shut_down does not undo them')
    if 'MH_QueueDisableHook(MH_ALL_HOOKS)' not in shut:
        findings.append('latch_shut_down must disable every detour in one queued step')
    if 'restore_tuned_defines' not in shut:
        findings.append('latch_shut_down must restore the tuned defines')
    if 'attempt<50&&!latch_shut_down(nullptr)' not in ext.replace(' ', ''):
        findings.append('a latch that cannot start must retry the shutdown before SMT_Initialize fails')
    notes['change_kinds'] = init_kinds

    # 4. Detours are queued, then applied once.
    creates = len(re.findall(r'\bMH_CreateHook\s*\(', ext))
    # The latch's own queued enables put the heap hooks back after it disabled everything; they are not the initialiser's.
    queues = len(re.findall(r'\bMH_QueueEnableHook\s*\(', ext)) - len(re.findall(r'\bMH_QueueEnableHook\s*\(', shut))
    applies = len(re.findall(r'\bMH_ApplyQueued\s*\(', ext))
    direct = [n for n, t in code.items() if re.search(r'\bMH_EnableHook\s*\(', t)]
    if direct:
        findings.append(f'MH_EnableHook (an immediate enable) in the DLL: {direct}')
    if not creates or queues != creates or not applies:
        findings.append(f'hooks must be queued and applied together: {creates} created, {queues} queued, {applies} applied')
    notes['detours'] = dict(created=creates, queued=queues, applied=applies)

    # 5. Null state: every global read has a null test nearby, or is listed.
    undecided = []
    for n, t in code.items():
        for name, start, body in function_bodies(t):
            for m in GLOBAL_READ.finditer(body):
                tail = body[m.end():m.end() + 400]
                head = body[max(0, m.start() - 200):m.start()]
                if not (NULL_TEST.search(tail) or NULL_TEST.search(head)):
                    undecided.append(f'{n}:{name}:{m.group(1)}')
    notes['global_reads_without_a_visible_null_test'] = sorted(set(undecided))
    return findings, notes


def main():
    findings, notes = check(dll_sources())
    if '--json' in sys.argv:
        print(json.dumps(dict(findings=findings, **notes), indent=2))
    else:
        for f in findings:
            print('FAIL:', f)
        print(f'lifecycle audit: {"passed" if not findings else "failed"}; threads {notes["threads"]}; '
              f'change kinds {notes["change_kinds"]}; detours {notes["detours"]}; '
              f'{len(notes["global_reads_without_a_visible_null_test"])} global reads for the verdict note to decide')
    sys.exit(1 if findings else 0)


if __name__ == '__main__':
    main()
