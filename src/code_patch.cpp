#include "code_patch.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace smt {
namespace {
std::atomic<std::uint32_t> thread_conflicts{0};

// The ranges apply_live_patches wrote and has not put back, each with its two images (reviewed_beneath_our_patches).
struct Written {
    std::uintptr_t at = 0;
    std::uint32_t length = 0;
    std::uint8_t original[live_patch_max_bytes]{}, patched[live_patch_max_bytes]{};
};
SRWLOCK ranges_lock = SRWLOCK_INIT;
std::vector<Written> our_ranges;

// After a direction is written in full: record each range (written) or drop it (restored). A range that cannot be
// recorded (no memory) only makes the check below fail for its routine, which leaves a span out: never the reverse.
void note_written(const LivePatch* patches, std::size_t count, bool restore) noexcept {
    AcquireSRWLockExclusive(&ranges_lock);
    for (std::size_t i = 0; i < count; ++i) {
        const auto at = reinterpret_cast<std::uintptr_t>(patches[i].at);
        auto same = our_ranges.begin();
        while (same != our_ranges.end() && same->at != at) ++same;
        if (restore) {
            if (same != our_ranges.end()) our_ranges.erase(same);
            continue;
        }
        Written record;
        record.at = at;
        record.length = patches[i].length;
        std::memcpy(record.original, patches[i].original, patches[i].length);
        std::memcpy(record.patched, patches[i].patched, patches[i].length);
        if (same != our_ranges.end()) {
            *same = record;
            continue;
        }
        try {
            our_ranges.push_back(record);
        } catch (...) {}
    }
    ReleaseSRWLockExclusive(&ranges_lock);
}

bool requested(const CodePatch& patch, std::uint64_t features) noexcept { return (patch.feature & features) != 0; }

bool site_in_routine(const CodePatch& patch) noexcept {
    return patch.length > 0 && patch.length <= code_patch_max_bytes && patch.routine.size &&
           patch.site >= patch.routine.rva && patch.site - patch.routine.rva <= patch.routine.size - patch.length;
}

// Every other thread of this process, suspended. Resumed by the destructor.
class OtherThreads {
public:
    OtherThreads() {
        const DWORD self = GetCurrentThreadId(), process = GetCurrentProcessId();
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) { failed_ = true; return; }
        THREADENTRY32 entry{};
        entry.dwSize = sizeof entry;
        for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self) continue;
            HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                       entry.th32ThreadID);
            if (!thread) continue;  // exited since the snapshot
            if (SuspendThread(thread) == static_cast<DWORD>(-1)) { CloseHandle(thread); continue; }
            threads_.push_back(thread);
        }
        CloseHandle(snapshot);
    }
    ~OtherThreads() {
        for (HANDLE thread : threads_) { ResumeThread(thread); CloseHandle(thread); }
    }
    OtherThreads(const OtherThreads&) = delete;
    OtherThreads& operator=(const OtherThreads&) = delete;
    bool failed() const noexcept { return failed_; }
    // True when a suspended thread's instruction pointer is strictly inside [begin, begin + length). GetThreadContext
    // also waits for the suspension to take effect. A context that cannot be read counts as inside: never guess.
    bool any_inside(std::uintptr_t begin, std::size_t length) const noexcept {
        for (HANDLE thread : threads_) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            if (!GetThreadContext(thread, &context)) return true;
            if (context.Rip > begin && context.Rip < begin + length) return true;
        }
        return false;
    }
private:
    std::vector<HANDLE> threads_;
    bool failed_ = false;
};

bool write_code(unsigned char* at, const std::uint8_t* bytes, std::size_t length) noexcept {
    DWORD old;
    if (!VirtualProtect(at, length, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(at, bytes, length);
    DWORD ignored;
    VirtualProtect(at, length, old, &ignored);
    return FlushInstructionCache(GetCurrentProcess(), at, length) != 0;
}
}

bool code_patches_match(const unsigned char* base, const BuildAdapter& build, std::uint64_t features) noexcept {
    for (std::size_t i = 0; i < build.code_patch_count; ++i) {
        const auto& patch = build.code_patches[i];
        if (!requested(patch, features)) continue;
        if (!site_in_routine(patch) || !expected_code(base + patch.routine.rva, patch.routine.size, patch.routine.sha256))
            return false;
        if (std::memcmp(base + patch.site, patch.original, patch.length) != 0) {
            note_failure("code patch", base + patch.site, "the site does not hold its reviewed bytes");
            return false;
        }
    }
    // Every requested bit must have at least one patch on this build: a feature with nothing to write is refused,
    // never a silent no-op.
    for (std::uint64_t bit = 1; bit; bit <<= 1) {
        if (!(features & bit)) continue;
        bool listed = false;
        for (std::size_t i = 0; i < build.code_patch_count; ++i) listed |= (build.code_patches[i].feature == bit);
        if (!listed) {
            note_failure("code patch", nullptr, "a requested feature has no patch on this build");
            return false;
        }
    }
    return true;
}

bool apply_live_patches(const LivePatch* patches, std::size_t count, bool restore) noexcept {
    for (std::size_t i = 0; i < count; ++i)
        if (!patches[i].at || !patches[i].length || patches[i].length > live_patch_max_bytes) return false;
    if (!count) return true;
    constexpr int attempts = 50;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        bool complete = false;
        {
            OtherThreads others;
            if (others.failed()) {
                if (!restore) note_failure("live patch", patches[0].at, "the other threads could not be suspended");
                return false;
            }
            bool blocked = false;
            for (std::size_t i = 0; i < count; ++i)
                if (others.any_inside(reinterpret_cast<std::uintptr_t>(patches[i].at), patches[i].length)) blocked = true;
            if (!blocked) {
                // Every site must hold the before-image of this direction; a site already in the after-image is left.
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& patch = patches[i];
                    const auto* from = restore ? patch.patched : patch.original;
                    const auto* to = restore ? patch.original : patch.patched;
                    if (std::memcmp(patch.at, from, patch.length) != 0 && std::memcmp(patch.at, to, patch.length) != 0) {
                        if (!restore)
                            note_failure("live patch", patch.at, "the site holds neither its reviewed bytes nor the patch "
                                         "(another feature wrote there first?)");
                        return false;
                    }
                }
                std::size_t written = 0;
                for (; written < count; ++written) {
                    const auto& patch = patches[written];
                    if (!write_code(patch.at, restore ? patch.original : patch.patched, patch.length)) break;
                }
                if (written != count) {
                    if (!restore) note_failure("live patch", patches[written].at, "the code could not be written");
                    for (std::size_t i = 0; i < written; ++i)
                        write_code(patches[i].at, restore ? patches[i].patched : patches[i].original, patches[i].length);
                    return false;
                }
                complete = true;
            } else {
                thread_conflicts.fetch_add(1, std::memory_order_relaxed);
            }
        }
        // Recorded once the other threads run again: the record takes a lock and may allocate, and a suspended thread
        // could hold either.
        if (complete) {
            note_written(patches, count, restore);
            return true;
        }
        Sleep(1);  // let the thread leave the range, then look again
    }
    if (!restore) note_failure("live patch", patches[0].at, "a thread stayed inside a site through 50 tries");
    return false;
}

bool apply_code_patches(unsigned char* base, const BuildAdapter& build, std::uint64_t features, bool restore) noexcept {
    std::vector<LivePatch> chosen;
    for (std::size_t i = 0; i < build.code_patch_count; ++i) {
        const auto& patch = build.code_patches[i];
        if (!requested(patch, features)) continue;
        if (!site_in_routine(patch)) {
            if (!restore) note_failure("code patch", base + patch.site, "the site lies outside its routine");
            return false;
        }
        chosen.push_back({base + patch.site, patch.length, patch.original, patch.patched});
    }
    return apply_live_patches(chosen.data(), chosen.size(), restore);
}

std::uint32_t code_patch_thread_conflicts() noexcept { return thread_conflicts.load(std::memory_order_relaxed); }

PatchSites code_patch_sites(const unsigned char* base, const BuildAdapter& build, std::uint64_t feature) noexcept {
    PatchSites sites;
    for (std::size_t i = 0; i < build.code_patch_count; ++i) {
        const auto& patch = build.code_patches[i];
        if (patch.feature != feature || !site_in_routine(patch)) continue;
        if (std::memcmp(base + patch.site, patch.patched, patch.length) == 0) ++sites.patched;
        else ++sites.other;
    }
    return sites;
}

bool reviewed_beneath_our_patches(const void* address, std::size_t size, const char* digest, std::size_t* ours) noexcept {
    if (ours) *ours = 0;
    if (!size || !digest || !executable_range(address, size)) return false;
    const auto begin = reinterpret_cast<std::uintptr_t>(address), end = begin + size;
    const auto* code = static_cast<const std::uint8_t*>(address);
    std::vector<std::uint8_t> copy;
    std::size_t inside = 0;
    bool foreign = false;
    AcquireSRWLockShared(&ranges_lock);
    try {
        for (const Written& range : our_ranges) {
            const std::uintptr_t from = std::max(range.at, begin), to = std::min(range.at + range.length, end);
            if (from >= to) continue;
            // The whole range must still hold what this DLL wrote, the part outside the routine too.
            const auto* at = reinterpret_cast<const std::uint8_t*>(range.at);
            if (!executable_range(at, range.length) || std::memcmp(at, range.patched, range.length) != 0) {
                foreign = true;
                break;
            }
            if (copy.empty()) copy.assign(code, code + size);
            std::memcpy(copy.data() + (from - begin), range.original + (from - range.at), to - from);
            ++inside;
        }
    } catch (...) {
        foreign = true;   // no memory for the copy: the routine cannot be shown to be ours
    }
    ReleaseSRWLockShared(&ranges_lock);
    if (ours) *ours = inside;
    char hex[65];
    return !foreign && sha256_memory(inside ? copy.data() : code, size, hex) && std::strcmp(hex, digest) == 0;
}

std::size_t our_ranges_in(const void* address, std::size_t size) noexcept {
    const auto begin = reinterpret_cast<std::uintptr_t>(address), end = begin + size;
    std::size_t count = 0;
    AcquireSRWLockShared(&ranges_lock);
    for (const Written& range : our_ranges) count += range.at < end && begin < range.at + range.length;
    ReleaseSRWLockShared(&ranges_lock);
    return count;
}
}
