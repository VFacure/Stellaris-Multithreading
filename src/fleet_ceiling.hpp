#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature fleet_ceiling (second mask word, bit 27): no country may use more than a set naval capacity (4,000 by default,
// `[fleet_ceiling] naval_capacity` in stellaris_mt.ini; 0 turns it off). The engine's own value is the one the save
// stores as `used_naval_capacity`.
//
// Where it acts. Every way of starting a ship ends in one engine routine, the one that adds a buildable to a construction
// queue and pays for it (research/Fleet Ceiling.md): the player's shipyard and the AI's orders through their command,
// and the fleet templates' reinforcements directly. That routine is hooked. When the buildable is a military ship (a new
// ship, a federation or galactic community ship, or a reinforcement) and its paying country's used naval capacity plus
// the military ships it already has queued reaches the ceiling, the routine is not run: nothing is queued or paid, and
// the buildable is deleted the engine's way. Queued ships count because the engine's used capacity counts finished
// ships only: a country just below the ceiling could otherwise queue twenty ships at once and finish far above it.
// - Science and construction ships are ship buildables too; they pass, because their ship size uses no naval capacity.
//   Colony ships, upgrades, defence platforms, armies, buildings and every other buildable pass.
// - Ships already built are never touched. Ships already in a queue when the country reaches the ceiling finish.
// - Ships created by script (crisis spawns, Fallen Empire awakenings, guardians, events) do not go through a queue and
//   are never blocked, so no event chain can wait for a fleet that never comes.
// - Below the ceiling nothing changes. Multiplayer sessions run the engine alone.
// - The player sees the order not appear in the queue, with nothing spent; stellaris_mt.log says why.
// Each country gets one log line when it is first stopped (per loaded game, at most 32), and every 30 game days a line
// counts the orders stopped.
namespace smt {
struct FleetCeilingWorld {
    std::int64_t (*day_key)(void* context);   // game_day_key: (epoch << 32) | (day + 1); 0 without a game
    bool (*allowed)(void* context);            // single player; nullptr: always
    void* context;
    void (*sink)(const char* line);            // nullptr: stellaris_mt.log
};

// `naval_capacity` in whole units (0: off). Call before the hook is enabled.
void configure_fleet_ceiling(unsigned char* base, const FleetCeilingLayout& layout, std::uint32_t naval_capacity,
                             const FleetCeilingWorld& world) noexcept;
// The routine and the layouts it relies on hold their reviewed bytes.
bool fleet_ceiling_routines_match(const unsigned char* base, const FleetCeilingLayout& layout) noexcept;

// The queue add: (queue, result id, paying country, slot holding the buildable it takes).
using QueueAdd = void* (*)(void* queue, void* result, void* country, void** buildable_slot);
extern QueueAdd original_queue_add;
void* queue_add_entry(void* queue, void* result, void* country, void** buildable_slot);

enum class FleetVerdict : std::uint8_t { pass_not_military, pass_civilian, pass_no_country, pass_under, pass_off, block };
// What the hook decides for one buildable and its paying country (tests call it directly).
FleetVerdict fleet_ceiling_verdict(std::uintptr_t country, std::uintptr_t buildable) noexcept;
struct FleetCeilingTotals { std::uint64_t commands, military, blocked, civilian, countries_logged; };
FleetCeilingTotals fleet_ceiling_totals() noexcept;
}
