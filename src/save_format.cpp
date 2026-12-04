#include "save_format.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <cstdarg>
#include <cstring>
#include <initializer_list>

namespace smt {
namespace {
// The runtime's entry both thunks end in, and the getter of its option word.
using Runtime = int (*)(std::uint64_t options, char* buffer, std::size_t count, const char* format, void* locale, va_list arguments);
using Options = std::uint64_t* (*)();
// Written by configure_save_format before any hook is enabled; read-only afterwards.
Runtime runtime = nullptr;
Options options = nullptr;
std::uint64_t sprintf_option = 0, snprintf_option = 0;

enum Format { signed_int, unsigned_int, signed_long, unsigned_long, fixed_point, padded_long, negated_long };
const char* const texts[save_format_count] = {"%d", "%u", "%lld", "%llu", "%s%lld.%0.5d", "%0*lld", "-%lld"};
bool in_use[save_format_count] = {};

// The longest text a fast format writes: a sign string, two 64-bit numbers with signs, a dot and padding.
constexpr int text_room = 128;
constexpr std::size_t longest_sign = 32;  // the %s of the fixed-point format is "" or "-"; anything longer is the runtime's
constexpr int widest_padding = 40;

int which(const char* format) noexcept {
    if (!format || (format[0] != '%' && format[0] != '-')) return -1;
    for (int i = 0; i < save_format_count; ++i)
        if (std::strcmp(format, texts[i]) == 0) return i;
    return -1;
}

int put_unsigned(char* out, std::uint64_t value, int minimum_digits) noexcept {
    char digits[24];
    int count = 0;
    do { digits[count++] = static_cast<char>('0' + value % 10); value /= 10; } while (value);
    int length = 0;
    for (int i = count; i < minimum_digits; ++i) out[length++] = '0';
    while (count) out[length++] = digits[--count];
    return length;
}
// A signed number: the sign, zeros up to `minimum_digits` digits, the digits.
int put_signed(char* out, std::int64_t value, int minimum_digits) noexcept {
    if (value >= 0) return put_unsigned(out, static_cast<std::uint64_t>(value), minimum_digits);
    out[0] = '-';
    return 1 + put_unsigned(out + 1, 0 - static_cast<std::uint64_t>(value), minimum_digits);
}

// The text of a fast format into `out` (text_room bytes), not terminated. Returns its length, or -1 when this call
// is the runtime's. `arguments` is the caller's list by value, so the runtime can still read it from the start.
int write_fast(int format, char* out, va_list arguments) noexcept {
    switch (format) {
    case signed_int: return put_signed(out, va_arg(arguments, int), 0);
    case unsigned_int: return put_unsigned(out, va_arg(arguments, unsigned), 0);
    case signed_long: return put_signed(out, va_arg(arguments, long long), 0);
    case unsigned_long: return put_unsigned(out, va_arg(arguments, unsigned long long), 0);
    case fixed_point: {
        const char* sign = va_arg(arguments, const char*);
        const long long whole = va_arg(arguments, long long);
        const int fraction = va_arg(arguments, int);
        if (!sign) return -1;
        const std::size_t sign_length = strnlen(sign, longest_sign + 1);
        if (sign_length > longest_sign) return -1;
        std::memcpy(out, sign, sign_length);
        int length = static_cast<int>(sign_length) + put_signed(out + sign_length, whole, 0);
        out[length++] = '.';
        return length + put_signed(out + length, fraction, 5);  // a precision: at least five digits after the sign
    }
    case padded_long: {
        const int width = va_arg(arguments, int);
        const long long value = va_arg(arguments, long long);
        if (width < 0 || width > widest_padding) return -1;       // a negative width left-justifies with spaces
        const int digits = value < 0 ? width - 1 : width;         // the zero flag pads after the sign, up to the width
        return put_signed(out, value, digits);
    }
    case negated_long:
        out[0] = '-';
        return 1 + put_signed(out + 1, va_arg(arguments, long long), 0);
    }
    return -1;
}

int ask_runtime(std::uint64_t option, char* buffer, std::size_t count, const char* format, va_list arguments) noexcept {
    const int result = runtime(*options() | option, buffer, count, format, nullptr, arguments);
    return result < 0 ? -1 : result;  // as both thunks do
}

// The comparison at configuration: one call of the runtime and one of the fast code over the same arguments.
bool agrees(int format, std::uint64_t option, std::size_t count, ...) noexcept {
    char expected[text_room], actual[text_room];
    va_list arguments;
    va_start(arguments, count);
    const int wanted = ask_runtime(option, expected, count, texts[format], arguments);
    const int length = write_fast(format, actual, arguments);
    va_end(arguments);
    return length >= 0 && length == wanted && static_cast<std::size_t>(length) < sizeof(expected) &&
           std::memcmp(expected, actual, static_cast<std::size_t>(length)) == 0 && expected[length] == 0;
}

void compare_with_runtime() noexcept {
    const long long longs[] = {0, 1, -1, 7, 42, -42, 99999, 100000, -100000, 123456789, -987654321, 2147483647LL,
                               -2147483648LL, 4294967295LL, 9007199254740993LL, 9223372036854775807LL,
                               -9223372036854775807LL - 1};
    const int ints[] = {0, 1, -1, 9, 10, 99, 100, 12345, -12345, 99999, 100000, 2147483647, -2147483647 - 1};
    const char* const signs[] = {"", "-", "a b"};
    const std::size_t all = static_cast<std::size_t>(-1);
    for (bool& ok : in_use) ok = true;
    for (int value : ints) {
        in_use[signed_int] &= agrees(signed_int, sprintf_option, all, value);
        in_use[unsigned_int] &= agrees(unsigned_int, sprintf_option, all, static_cast<unsigned>(value));
    }
    for (long long value : longs) {
        in_use[signed_long] &= agrees(signed_long, sprintf_option, all, value);
        in_use[unsigned_long] &= agrees(unsigned_long, sprintf_option, all, static_cast<unsigned long long>(value));
        in_use[negated_long] &= agrees(negated_long, snprintf_option, text_room, value);
        for (int width = 0; width <= 24; ++width)
            in_use[padded_long] &= agrees(padded_long, snprintf_option, text_room, width, value);
        for (const char* sign : signs)
            for (int fraction : ints)
                in_use[fixed_point] &= agrees(fixed_point, snprintf_option, text_room, sign, value, fraction);
    }
}
}

const char* save_format_text(int format) noexcept { return format >= 0 && format < save_format_count ? texts[format] : nullptr; }
bool save_format_in_use(int format) noexcept { return format >= 0 && format < save_format_count && in_use[format]; }

bool save_format_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& f = build.save_format;
    for (const Routine* routine : {&f.sprintf_thunk, &f.snprintf_thunk, &f.vsnprintf, &f.options_getter, &f.runtime})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    return f.sprintf_option != 0 && f.snprintf_option != 0;
}

int configure_save_format(const unsigned char* base, const SaveFormatLayout& layout) noexcept {
    auto* image = const_cast<unsigned char*>(base);
    runtime = reinterpret_cast<Runtime>(image + layout.runtime.rva);
    options = reinterpret_cast<Options>(image + layout.options_getter.rva);
    sprintf_option = layout.sprintf_option;
    snprintf_option = layout.snprintf_option;
    compare_with_runtime();
    int matched = 0;
    for (bool ok : in_use) matched += ok;
    return matched;
}

namespace {
// The activity summary (feature_activity.hpp): numbers written by the integer code, formats left to the runtime, and
// how many of the formats matched the runtime at start-up (each one is used only then).
void read_format_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    for (bool ok : in_use) t[2] += ok;
}
ActivityCounter format_activity{"save_fast_format", save_fast_format,
                                {{activity_work, "numbers formatted by integer code"},
                                 {activity_declined, "left to the runtime"},
                                 {activity_in_place, "formats matched at start-up"}},
                                &read_format_activity};
}

int sprintf_entry(char* buffer, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    int length = -1;
    const int fast = which(format);
    if (fast >= 0 && in_use[fast] && buffer) {
        char text[text_room];
        length = write_fast(fast, text, arguments);
        if (length >= 0) {
            std::memcpy(buffer, text, static_cast<std::size_t>(length));
            buffer[length] = 0;
        }
    }
    if (length < 0) {
        format_activity.add(1);
        length = ask_runtime(sprintf_option, buffer, static_cast<std::size_t>(-1), format, arguments);
    } else {
        format_activity.add(0);
    }
    va_end(arguments);
    return length;
}

int snprintf_entry(char* buffer, std::size_t count, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    int length = -1;
    const int fast = which(format);
    if (fast >= 0 && in_use[fast] && (buffer || !count)) {
        char text[text_room];
        length = write_fast(fast, text, arguments);
        // The runtime's rule for this thunk: at most count - 1 characters and a terminator; the whole length returned.
        if (length >= 0 && count) {
            const std::size_t kept = static_cast<std::size_t>(length) < count ? static_cast<std::size_t>(length) : count - 1;
            std::memcpy(buffer, text, kept);
            buffer[kept] = 0;
        }
    }
    if (length < 0) {
        format_activity.add(1);
        length = ask_runtime(snprintf_option, buffer, count, format, arguments);
    } else {
        format_activity.add(0);
    }
    va_end(arguments);
    return length;
}
}
