#pragma once
#include "build_adapter.hpp"
#include "feature_names.hpp"

// The release defaults (I2, the merged build): the one definition of what the shipped build starts. Every feature the
// build offers (its manifest's qualified features) is on, except the observers (timing spans) and the injector-only
// diagnostics, which feature_names.hpp names. The loader reads them from stellaris_mt.ini, which smt_settings writes
// from this function; `smt_inject PID DLL defaults` starts the same set. FEATURES.md lists every bit and its default.
namespace smt {
constexpr FeatureSet release_features(const BuildAdapter& build) noexcept { return default_features(offered_features(build)); }
}
