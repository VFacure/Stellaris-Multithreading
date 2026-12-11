#pragma once
// Self-location (tools/self_locate.py explains it; docs/dev/NEW_GAME_BUILD.md says when it runs): on a game executable whose
// hash no release knows, the stable start looks for the reviewed build's stable set by its fingerprints (hashes of the
// reviewed routines with every relocated or proven-normalised field zeroed, and the fields' kinds and source values;
// src/adapters/self_locate.generated.hpp). A routine is found only where its bytes hash the same and every field it holds
// points, consistently, at the counterpart of what it pointed at in the reviewed build. When every row (each stable
// feature, and the build guard) is found, the start runs the generated self-located adapter: the reviewed build's own,
// with every address, routine hash and byte string read from what was found. Otherwise nothing starts.
// No disassembly at start and no code bytes in the DLL: hashes, offsets and the running image only.
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace smt::self_locate {

// A field of a fingerprint: what may differ in an unchanged routine of another build.
enum class Kind : std::uint8_t {
    rip=0,        // RIP-relative displacement: target = start + end + disp32
    branch=1,     // a call or jump leaving the routine: target = start + end + rel (1 or 4 bytes)
    imagerel=2,   // an image-relative displacement: the rva itself
    abs=3,        // a 64-bit pointer the base relocations list: target = value - image base
    tls=4,        // a thread-local slot offset (proven by tools/self_locate.py's Flow): one old offset, one new
    line=5,       // a source line passed to the engine's diagnostics (a proven convention): any value
};
struct Field { std::uint32_t offset; std::uint8_t width; std::uint8_t kind; std::uint32_t end; std::uint32_t value; };
// The string a field references: fnv64 of its bytes and NUL (build checksums excluded by the generator).
struct StringHash { std::uint32_t field; std::uint64_t hash; };
// A source pointer table holding a fingerprint: the table's index and the slot's.
struct SlotRef { std::uint32_t table; std::uint32_t index; };
struct Fingerprint {
    std::uint32_t rva, size, first_len;   // first_len: the unwind range starting at rva (0: leaf code without one)
    std::uint64_t prefix, full;           // fnv64 of the first 16 and of all masked bytes
    const char* sha;                      // SHA-256 of all masked bytes, first 32 hex digits
    std::uint32_t field_begin, field_count, string_begin, string_count;
    std::uint32_t copy_begin, copy_listed;  // the plan's other fingerprints with this shape
    std::uint32_t copy_total;               // the source build's ranges with this shape, this one included
    std::uint32_t slot_begin, slot_count;
    std::uint32_t block_begin;              // (size+15)/16 fnv32 hashes of the masked bytes, 16 bytes each
};
struct Table { std::uint32_t start, slot_begin, slot_count; std::uint64_t rtti; std::uint8_t has_rtti; };
// A row: a stable feature (its two mask words) or the build guard (both zero), the fingerprints it needs located and
// the addresses its adapter holds.
struct Row {
    const char* name;
    std::uint64_t first, second;
    std::uint32_t routine_begin, routine_count, address_begin, address_count;
};
// A proven line field holding a source line the adapter copies (tools/self_locate.py, LINE_KEYS).
struct LineSite { std::uint32_t old, rva, offset; };
class Relocator;
struct Plan {
    const char* build;
    const Fingerprint* fingerprints; std::uint32_t fingerprint_count;
    const Field* fields; const StringHash* strings; const std::uint32_t* copies; const SlotRef* slots;
    const std::uint32_t* blocks;
    const Table* tables; std::uint32_t table_count; const std::uint32_t* table_slots;
    const Row* rows; std::uint32_t row_count; const std::uint32_t* row_routines; const std::uint32_t* row_addresses;
    const char* const* row_routine_names;   // each row routine's manifest path (empty for none)
    const LineSite* line_sites; std::uint32_t line_site_count;
    const BuildAdapter* (*adapter)(const Relocator&);
};

// What one row came to, for the start report (start_report.hpp; the loader's console and stellaris_mt_start.txt).
enum class RowResult : std::uint8_t { located=0, located_normalised=1, bytes_differ=2, not_unique=3,
                                      references_disagree=4, address_unresolved=5, not_reached=6 };
struct RowOutcome {
    const char* name;
    std::uint64_t first, second;
    RowResult result;
    std::uint32_t routine_rva;            // the reviewed build's rva of the first routine not located, 0 when none
    char routine[64];                     // its manifest path (routines.<name>, <section>.<key>...), empty when none
    std::uint32_t candidates;             // its candidates in this build (bytes_differ: 0)
    std::uint32_t first_difference;       // bytes_differ: the offset of its first 16-byte block that differs where the
                                          // map puts it (0xffffffff when the map puts it nowhere)
    std::uint32_t found_rva;              // bytes_differ: where the map puts that routine in this build, 0 when nowhere
    char reason[96];
};

// The image a plan is matched against: a PE32+ image mapped section by section (the running game, or a test's map of
// an executable) and the base its pointers were relocated to.
struct Image {
    const unsigned char* base=nullptr;
    std::uint32_t size=0;
};

// The result of matching one plan: rows, the new addresses, and the hashes the self-located adapter reads.
struct Located;

// What the generated self-located adapter reads (src/adapters/self_locate.generated.hpp). An rva the result cannot
// resolve reads as 0 and marks the relocator failed: the start then refuses.
class Relocator {
public:
    // Converts to any arithmetic field; to no aggregate, so the generated text's brace elision reads as written.
    struct Address {
        std::uintptr_t value;
        template<class T> requires std::is_arithmetic_v<T> constexpr operator T() const noexcept { return static_cast<T>(value); }
    };
    explicit Relocator(const Located& located) noexcept : located_(located) {}
    Address rva(std::uintptr_t old) const noexcept;
    const char* hash(std::uintptr_t old, std::size_t size) const noexcept;
    const char* exe_sha256() const noexcept;
    std::uint32_t image_size() const noexcept;
    std::uint32_t image_timestamp() const noexcept;
    std::uint8_t byte(std::uintptr_t old_site, std::size_t index) const noexcept;
    std::uint8_t relative_byte(std::uintptr_t old_site, std::uint32_t end, std::uintptr_t old_target, unsigned index) const noexcept;
    // A TLS slot offset of the reviewed build in the found one (the TLS map: one old offset, one new).
    Address tls(std::uintptr_t old) const noexcept;
    // A source line the adapter copies, read where the found code passes it (every listed field agreeing).
    Address line(std::uintptr_t old) const noexcept;
    bool failed() const noexcept;
private:
    const Located& located_;
};

// One match of one plan against one image, for tests (tests/self_locate_test.cpp): its rows, and what any address of
// the reviewed build resolves to (false when it does not).
struct Match;
Match* match_image(const Plan& plan, const Image& image) noexcept;
std::uint32_t match_rows(const Match* match, const RowOutcome** rows) noexcept;
bool match_all(const Match* match) noexcept;
bool match_resolve(const Match* match, std::uint32_t old, std::int64_t* now) noexcept;
bool match_tls(const Match* match, std::uint32_t old, std::uint32_t* now) noexcept;
bool match_line(const Match* match, std::uint32_t old, std::uint32_t* now) noexcept;
std::uint32_t match_located(const Match* match) noexcept;
void match_free(Match* match) noexcept;

// The stable start on an unknown executable: matches each plan, newest first, against the image once and returns the
// first self-located adapter whose every row was located (nullptr when none). Each plan's counts, and each row it could
// not locate with its routine and reason, go to `log` (the DLL's log; null: nowhere). The rows stay readable for the
// start report (located_rows): the winning plan's, or the newest plan's when none won.
using LogLine=void (*)(const char* line) noexcept;
const BuildAdapter* located_host(const unsigned char* base, const char* exe_sha256, LogLine log=nullptr) noexcept;
const RowOutcome* located_rows(std::uint32_t* count) noexcept;
const char* located_source() noexcept;     // the reviewed build the plan came from, or nullptr before a match
}
