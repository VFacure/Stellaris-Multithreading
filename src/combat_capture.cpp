#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "combat_capture.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

// Windows 8 and later (the game needs 10); the SDK declares it only for newer targets.
extern "C" __declspec(dllimport) BOOL WINAPI GetProcessMitigationPolicy(HANDLE, int, PVOID, SIZE_T);

namespace smt {
CombatStep original_combat_step = nullptr;

namespace {
constexpr std::size_t table_size = 1u << 14, max_regions = 1024, max_writable = 16;
constexpr std::uintptr_t page = 0x1000;
constexpr DWORD trap_flag = 0x100;

unsigned char* image = nullptr;
std::size_t image_bytes = 0;
const CombatSiteSpec* sites = nullptr;
std::size_t site_count = 0;
CaptureWritable writable[max_writable]{};
std::size_t writable_count = 0;
CaptureSink sink = nullptr;
PVOID handler = nullptr;

// The writable regions as they were when the capture armed, to give each its own protection back.
struct Region { std::uintptr_t begin, end; DWORD protect; };
Region regions[max_regions]{};
std::size_t region_count = 0;
std::atomic<bool> protected_now{false};
std::atomic<int> depth{0};
std::atomic<DWORD> step_thread{0};
thread_local std::uintptr_t open_page = 0;   // the page this thread is single-stepping through

struct CallPair { std::uint32_t site; std::uint64_t target, count; bool used, logged; };
struct WritePair { std::uint64_t ip, address, count; bool used, logged, step_thread; };
CallPair calls[table_size]{};
WritePair writes[table_size]{};
SRWLOCK lock = SRWLOCK_INIT;
std::atomic<std::uint64_t> steps{0}, call_traps{0}, write_traps{0}, unknown_traps{0}, call_pairs{0}, write_pairs{0};
ULONGLONG last_flush = 0;

std::uint64_t mix(std::uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; return x; }

void record_call(std::uint32_t site, std::uint64_t target) {
    AcquireSRWLockExclusive(&lock);
    for (std::size_t i = mix(site * 0x9e3779b97f4a7c15ull ^ target) & (table_size - 1), n = 0; n < table_size;
         i = (i + 1) & (table_size - 1), ++n) {
        CallPair& p = calls[i];
        if (p.used && p.site == site && p.target == target) { ++p.count; break; }
        if (!p.used) { p = {site, target, 1, true, false}; call_pairs.fetch_add(1, std::memory_order_relaxed); break; }
    }
    ReleaseSRWLockExclusive(&lock);
}
void record_write(std::uint64_t ip, std::uint64_t address, bool on_step_thread) {
    // The protection is process-wide, so other threads' writes trap too. They are not the step's: keep one entry per
    // instruction (address 0), so a busy thread elsewhere cannot fill the table the step's own writes need.
    if (!on_step_thread) address = 0;
    AcquireSRWLockExclusive(&lock);
    for (std::size_t i = mix(ip * 0x9e3779b97f4a7c15ull ^ address) & (table_size - 1), n = 0; n < table_size;
         i = (i + 1) & (table_size - 1), ++n) {
        WritePair& p = writes[i];
        if (p.used && p.ip == ip && p.address == address) { ++p.count; p.step_thread |= on_step_thread; break; }
        if (!p.used) { p = {ip, address, 1, true, false, on_step_thread}; write_pairs.fetch_add(1, std::memory_order_relaxed); break; }
    }
    ReleaseSRWLockExclusive(&lock);
}

const CombatSiteSpec* site_at(std::uintptr_t address) {
    if (!image || address < reinterpret_cast<std::uintptr_t>(image)) return nullptr;
    const std::uintptr_t rva = address - reinterpret_cast<std::uintptr_t>(image);
    std::size_t lo = 0, hi = site_count;
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (sites[mid].rva < rva) lo = mid + 1; else hi = mid;
    }
    return lo < site_count && sites[lo].rva == rva ? &sites[lo] : nullptr;
}
const Region* region_of(std::uintptr_t address) {
    for (std::size_t i = 0; i < region_count; ++i)
        if (address >= regions[i].begin && address < regions[i].end) return &regions[i];
    return nullptr;
}
bool in_writable(std::uintptr_t address) {
    for (std::size_t i = 0; i < writable_count; ++i) {
        const auto b = reinterpret_cast<std::uintptr_t>(writable[i].begin);
        if (address >= b && address < b + writable[i].size) return true;
    }
    return false;
}

void registers_of(const CONTEXT& c, std::uint64_t (&gpr)[16]) {
    const std::uint64_t r[16] = {c.Rax, c.Rcx, c.Rdx, c.Rbx, c.Rsp, c.Rbp, c.Rsi, c.Rdi,
                                 c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15};
    std::memcpy(gpr, r, sizeof r);
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) {
    EXCEPTION_RECORD* record = info->ExceptionRecord;
    CONTEXT* context = info->ContextRecord;
    if (record->ExceptionCode == EXCEPTION_BREAKPOINT) {
        const auto address = reinterpret_cast<std::uintptr_t>(record->ExceptionAddress);
        const CombatSiteSpec* site = site_at(address);
        if (!site) return EXCEPTION_CONTINUE_SEARCH;            // not ours (a debugger's, or the engine's own)
        std::uint64_t gpr[16];
        registers_of(*context, gpr);
        const std::uint64_t target = combat_site_target(*site, gpr, image);
        call_traps.fetch_add(1, std::memory_order_relaxed);
        record_call(static_cast<std::uint32_t>(site - sites), target);
        if (site->call) {                                       // the call the int3 replaced: push the return address
            context->Rsp -= 8;
            *reinterpret_cast<std::uint64_t*>(context->Rsp) = address + site->length;
        }
        context->Rip = target;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2 && record->ExceptionInformation[0] == 1) {
        const std::uintptr_t address = record->ExceptionInformation[1];
        if (!in_writable(address)) return EXCEPTION_CONTINUE_SEARCH;
        const Region* region = region_of(address);
        if (!protected_now.load(std::memory_order_acquire) || !region)
            return EXCEPTION_CONTINUE_EXECUTION;                // the capture just disarmed: the page is open again
        write_traps.fetch_add(1, std::memory_order_relaxed);
        record_write(context->Rip, address, GetCurrentThreadId() == step_thread.load(std::memory_order_relaxed));
        DWORD old;
        open_page = address & ~(page - 1);
        VirtualProtect(reinterpret_cast<void*>(open_page), page, region->protect, &old);
        context->EFlags |= trap_flag;                           // close it again after this one instruction
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (record->ExceptionCode == EXCEPTION_SINGLE_STEP && open_page) {
        DWORD old;
        if (protected_now.load(std::memory_order_acquire)) VirtualProtect(reinterpret_cast<void*>(open_page), page, PAGE_READONLY, &old);
        open_page = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void emit(const char* line) {
    if (sink) sink(line);
    else append_dll_file_line(L"stellaris_mt_combat_capture.jsonl", line);
}
void address_text(std::uint64_t a, char* out, std::size_t n, bool& in_image) {
    const auto b = reinterpret_cast<std::uint64_t>(image);
    in_image = a >= b && a < b + image_bytes;
    std::snprintf(out, n, "0x%llx", static_cast<unsigned long long>(in_image ? a - b : a));
}
}

std::size_t writable_sections(unsigned char* base, CaptureWritable* out, std::size_t max) noexcept {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    std::size_t n = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections && n < max; ++i, ++section)
        if (section->Characteristics & IMAGE_SCN_MEM_WRITE)
            out[n++] = {base + section->VirtualAddress, (section->Misc.VirtualSize + page - 1) & ~(page - 1)};
    return n;
}

std::uint64_t combat_site_target(const CombatSiteSpec& site, const std::uint64_t (&gpr)[16], const unsigned char* base) noexcept {
    if (site.kind == 1) return gpr[site.base & 15];
    std::uint64_t address;
    if (site.kind == 2) {
        address = reinterpret_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(site.disp);
    } else {
        address = gpr[site.base & 15] + static_cast<std::uint64_t>(site.disp);
        if (site.index >= 0) address += gpr[site.index & 15] * site.scale;
    }
    std::uint64_t target;
    std::memcpy(&target, reinterpret_cast<const void*>(address), 8);
    return target;
}

bool configure_combat_capture(unsigned char* image_base, std::size_t image_size, const CombatSiteSpec* list, std::size_t count,
                              const CaptureWritable* ranges, std::size_t range_count, CaptureSink line_sink) noexcept {
    if (!image_base || !list || range_count > max_writable) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (i && list[i].rva <= list[i - 1].rva) return false;   // sorted, unique
        if (image_base[list[i].rva] != list[i].first) return false;
    }
    // The site bytes are written while the game runs: their pages become writable once, here.
    for (std::size_t i = 0; i < count; ++i) {
        DWORD old;
        if (!VirtualProtect(image_base + list[i].rva, list[i].length, PAGE_EXECUTE_READWRITE, &old)) return false;
    }
    image = image_base;
    image_bytes = image_size;
    sites = list;
    site_count = count;
    std::memcpy(writable, ranges, range_count * sizeof *ranges);
    writable_count = range_count;
    sink = line_sink;
    return true;
}

bool start_combat_capture() noexcept {
    // Hardware shadow stacks: an emulated call would leave them one entry short.
    // Called directly (Windows 8 and later; the game needs 10), so the DLL names no extra module string.
    struct { DWORD flags; } shadow{};
    if (GetProcessMitigationPolicy(GetCurrentProcess(), 20 /* ProcessUserShadowStackPolicy */,
                                   &shadow, sizeof shadow) && (shadow.flags & 1))
        return false;
    if (!handler) handler = AddVectoredExceptionHandler(1, &on_exception);
    if (!handler) return false;
    char line[200];
    std::snprintf(line, sizeof line, "{\"kind\":\"start\",\"sites\":%zu,\"image_size\":%zu,\"writable_ranges\":%zu}",
                  site_count, image_bytes, writable_count);
    emit(line);
    return true;
}

void arm_combat_capture() noexcept {
    region_count = 0;
    for (std::size_t w = 0; w < writable_count; ++w) {
        auto at = reinterpret_cast<std::uintptr_t>(writable[w].begin);
        const std::uintptr_t end = at + writable[w].size;
        while (at < end && region_count < max_regions) {
            MEMORY_BASIC_INFORMATION m{};
            if (!VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof m)) break;
            const std::uintptr_t stop = std::min<std::uintptr_t>(end, reinterpret_cast<std::uintptr_t>(m.BaseAddress) + m.RegionSize);
            const DWORD protect = m.Protect & 0xff;
            if (m.State == MEM_COMMIT && (protect == PAGE_READWRITE || protect == PAGE_WRITECOPY)) {
                DWORD old;
                if (VirtualProtect(reinterpret_cast<void*>(at), stop - at, PAGE_READONLY, &old))
                    regions[region_count++] = {at, stop, protect == PAGE_WRITECOPY ? DWORD(PAGE_READWRITE) : protect};
            }
            at = stop;
        }
    }
    protected_now.store(true, std::memory_order_release);
    for (std::size_t i = 0; i < site_count; ++i) image[sites[i].rva] = 0xcc;
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
}

void disarm_combat_capture() noexcept {
    for (std::size_t i = 0; i < site_count; ++i) image[sites[i].rva] = sites[i].first;
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    protected_now.store(false, std::memory_order_release);
    for (std::size_t i = 0; i < region_count; ++i) {
        DWORD old;
        VirtualProtect(reinterpret_cast<void*>(regions[i].begin), regions[i].end - regions[i].begin, regions[i].protect, &old);
    }
    region_count = 0;
}

void flush_combat_capture(bool force) noexcept {
    const ULONGLONG now = GetTickCount64();
    if (!force && now - last_flush < 5000) return;
    last_flush = now;
    char line[256], a[32], b[32];
    bool image_a = false, image_b = false;
    AcquireSRWLockExclusive(&lock);
    for (auto& p : calls) {
        if (!p.used || p.logged) continue;
        p.logged = true;
        address_text(reinterpret_cast<std::uint64_t>(image) + sites[p.site].rva, a, sizeof a, image_a);
        address_text(p.target, b, sizeof b, image_b);
        std::snprintf(line, sizeof line, "{\"kind\":\"call\",\"site\":\"%s\",\"target\":\"%s\",\"image\":%s,\"count\":%llu}",
                      a, b, image_b ? "true" : "false", static_cast<unsigned long long>(p.count));
        emit(line);
    }
    for (auto& p : writes) {
        if (!p.used || p.logged) continue;
        p.logged = true;
        address_text(p.ip, a, sizeof a, image_a);
        address_text(p.address, b, sizeof b, image_b);
        std::snprintf(line, sizeof line, "{\"kind\":\"write\",\"ip\":\"%s\",\"ip_image\":%s,\"address\":\"%s\",\"step_thread\":%s,\"count\":%llu}",
                      a, image_a ? "true" : "false", b, p.step_thread ? "true" : "false", static_cast<unsigned long long>(p.count));
        emit(line);
    }
    ReleaseSRWLockExclusive(&lock);
    const CaptureTotals t = combat_capture_totals();
    std::snprintf(line, sizeof line,
                  "{\"kind\":\"totals\",\"steps\":%llu,\"call_traps\":%llu,\"write_traps\":%llu,\"call_pairs\":%llu,\"write_pairs\":%llu}",
                  static_cast<unsigned long long>(t.steps), static_cast<unsigned long long>(t.call_traps),
                  static_cast<unsigned long long>(t.write_traps), static_cast<unsigned long long>(t.call_pairs),
                  static_cast<unsigned long long>(t.write_pairs));
    emit(line);
}

std::uintptr_t combat_step_entry(void* a, void* b, void* c, void* d) {
    if (depth.fetch_add(1, std::memory_order_acq_rel) == 0) {
        step_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
        arm_combat_capture();
    }
    steps.fetch_add(1, std::memory_order_relaxed);
    const std::uintptr_t result = original_combat_step(a, b, c, d);
    if (depth.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        disarm_combat_capture();
        flush_combat_capture(false);
    }
    return result;
}

CaptureTotals combat_capture_totals() noexcept {
    return {steps.load(), call_traps.load(), write_traps.load(), call_pairs.load(), write_pairs.load(), unknown_traps.load()};
}

bool combat_capture_matches(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& c = build.combat_capture;
    if (!c.step.size || !expected_code(base + c.step.rva, c.step.size, c.step.sha256) || !c.sites || !c.site_count) return false;
    for (std::size_t i = 0; i < c.site_count; ++i)
        if (base[c.sites[i].rva] != c.sites[i].first) return false;
    return true;
}
}
