#pragma once
// A feature's activity totals as the 30-day summary reads them (feature_activity.hpp): its registered counter's totals,
// summed by slot kind, so a test checks what the log line counts without copying its wording. Link
// src/feature_activity.cpp.
#include "feature_activity.hpp"
#include <cstdint>
#include <cstring>

struct ActivityReading { bool registered = false; std::uint64_t work = 0, other = 0, declined = 0; };

inline ActivityReading activity_reading(const char* name) {
    ActivityReading reading;
    for (const smt::ActivityCounter* c = smt::activity_registry.load(); c; c = c->next()) {
        if (std::strcmp(c->name(), name)) continue;
        std::uint64_t totals[smt::activity_slots];
        c->totals(totals);
        reading.registered = true;
        for (std::size_t s = 0; s < smt::activity_slots; ++s) {
            if (c->slot(s).kind == smt::activity_work) reading.work += totals[s];
            if (c->slot(s).kind == smt::activity_other) reading.other += totals[s];
            if (c->slot(s).kind == smt::activity_declined) reading.declined += totals[s];
        }
        break;
    }
    return reading;
}
