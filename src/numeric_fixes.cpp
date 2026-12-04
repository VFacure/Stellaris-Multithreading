#include "numeric_fixes.hpp"
#include "build_guard.hpp"
#include "smt_api.hpp"
#include <cstring>
#include "feature_activity.hpp"

namespace smt {
namespace {
bool wanted(std::uint64_t features2) noexcept { return (features2 & bit(Feature2::numeric_resource_amount)) != 0; }
// The patched sites, for the 30-day activity summary (feature_activity.hpp): the patches run nothing of ours, so the
// evidence is the patch itself, read at each summary.
LivePatch prepared[2];
std::size_t prepared_count = 0;
void read_numeric_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    for (std::size_t i = 0; i < prepared_count; ++i) {
        const LivePatch& p = prepared[i];
        ++out[std::memcmp(p.at, p.patched, p.length) == 0 ? 0 : 1];
    }
}
ActivityCounter activity{"numeric_resource_amount", Feature2::numeric_resource_amount,
                         {{activity_in_place, "sites patched"}, {activity_missing, "sites not patched"}},
                         &read_numeric_activity};
}

bool numeric_fixes_match(const unsigned char* base, const NumericFixesLayout& l, std::uint64_t features2) noexcept {
    if (!wanted(features2)) return true;
    const Routine& r = l.add_resource;
    if (!r.size || !expected_code(base + r.rva, r.size, r.sha256)) return false;
    for (std::size_t i = 0; i < 2; ++i) {
        const std::uint32_t n = l.lengths[i];
        if (!n || n > sizeof l.original[i] || l.sites[i] < r.rva || l.sites[i] + n > r.rva + r.size ||
            std::memcmp(base + l.sites[i], l.original[i], n) != 0)
            return false;
    }
    return true;
}

std::size_t numeric_fix_patches(unsigned char* base, const NumericFixesLayout& l, std::uint64_t features2, LivePatch* out) noexcept {
    if (!wanted(features2)) return 0;
    for (std::size_t i = 0; i < 2; ++i) out[i] = prepared[i] = LivePatch{base + l.sites[i], l.lengths[i], l.original[i], l.patched[i]};
    prepared_count = 2;
    return 2;
}
}
