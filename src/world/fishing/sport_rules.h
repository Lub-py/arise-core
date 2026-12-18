#pragma once
// Sport fishing's rules, as retail runs them (docs/sport-fishing.md "The
// rules"): pure functions of the catalog, the dice handed in and the numbers
// the server keeps -- no I/O, no clock, no wire. test_sport_fishing_rules
// holds each to the retail values the spec lists: the power and the reel
// damage of the Bucktail capture, the three crate payouts, the strain
// arithmetic, the critical-catch decision against the six recorded health
// sequences, the hook clock and the root motion of the first SwimLeft.
#include "protocol/emit/character_guid_codec.h"
#include "world/fishing/sport_catalog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aoc::world::fishing {

// ---- gear ------------------------------------------------------------------
/// Power = the rod's Artisan_Gathering_Fishing_Sport_Power + the lure's +
/// 10 x Fishing level (rod 200 + Bucktail 150 + 10 x 38 = 730).
inline double sport_power(double rod, double lure, int fishing_level) {
    return rod + lure + 10.0 * std::max(0, fishing_level);
}
/// FISH_ReelIn_Damage: Power x 0.75 + 10 (730 -> 557.5).
inline double sport_slow_reel_damage(double power) { return power * 0.75 + 10.0; }
/// FISH_ReelIn_Big_Damage: Power + 310 (730 -> 1040).
inline double sport_rapid_reel_damage(double power) { return power + 310.0; }
/// FISH_SolvedProblem_Damage: a pull or the eased line takes 1.
inline constexpr double kSportSolvedProblemDamage = 1.0;
/// What a solved tick of `problem` takes off the fish.
inline double sport_solved_damage(const SportProblem& problem, double power) {
    if (problem.solved_hit == "FISH_Hit_ReelIn_Damage") return sport_slow_reel_damage(power);
    if (problem.solved_hit == "FISH_Hit_ReelIn_Big_Damage") return sport_rapid_reel_damage(power);
    return kSportSolvedProblemDamage;
}
/// Whether a solved tick of `problem` puts FISH_Cautious on (ProblemSolved
/// and ReelIn_Big_Damage do; ReelIn_Damage does not -- sf27, sf37, sf38).
inline bool sport_solved_cautious(const SportProblem& problem) {
    return problem.solved_hit != "FISH_Hit_ReelIn_Damage";
}

// ---- a counter's tick ----------------------------------------------------------
enum class SportTick { Idle, Solved, Failed };
inline const char* sport_tick_name(SportTick tick) {
    switch (tick) {
    case SportTick::Idle: return "idle";
    case SportTick::Solved: return "solved";
    case SportTick::Failed: return "failed";
    }
    return "idle";
}
/// No problem standing on the fish: nothing. The counter that answers it:
/// solved. Any other: failed.
inline SportTick sport_tick_outcome(const SportFishingCatalog& catalog, uint64_t counter, int active_problem) {
    if (active_problem < 0) return SportTick::Idle;
    const auto* answers = catalog.problem_by_counter(counter);
    return answers && static_cast<int>(answers->index) == active_problem ? SportTick::Solved : SportTick::Failed;
}

// ---- strain --------------------------------------------------------------------
/// A solved tick: -1, -1 more for a fish of size 2 or less, -1 more for a
/// small one (ExtraStrainRemoval_1/_2) -- the rules' table, never below 0.
inline int sport_strain_after_solved(int strain, SportFishSize size, const SportRules& rules) {
    return std::max(0, strain - rules.strain_removed_per_solved_tick[sport_size_index(size)]);
}
/// A wrong counter's tick: FISH_Hit_ProblemFailed adds FishSize stacks.
inline int sport_strain_after_failed(int strain, SportFishSize size, int limit) {
    return std::min(limit, strain + static_cast<int>(size));
}
/// The standing problem's 0.5 s tick: FISH_Hit_Passive_Strain, +1.
inline int sport_strain_after_passive(int strain, int stacks, int limit) {
    return std::min(limit, strain + std::max(0, stacks));
}
inline bool sport_escapes(int strain, int limit) { return strain >= limit; }

// ---- the critical catch ---------------------------------------------------------
/// At a problem decision: below `threshold` x MaxHealth, the third such
/// decision executes (`after_turns` earlier ones counted in `turns`, which
/// is not reset when health rises again).
inline bool sport_execute(double health, double max_health, double threshold, int after_turns, uint32_t& turns) {
    if (!(max_health > 0) || !(health < threshold * max_health)) return false;
    if (static_cast<int>(turns) >= after_turns) return true;
    ++turns;
    return false;
}

// ---- the hook ---------------------------------------------------------------------
// The rolls themselves are scheduled one at a time by sport_fishing.inl (`hook_first_roll_s` after the cast, then every
// `hook_roll_interval_s`); what is decided here is the chance of each.
inline double sport_hook_chance(const SportLure& lure, double scale) {
    return std::clamp(lure.hook_rate * scale, 0.0, 1.0);
}

/// The index `u` (in [0,1)) lands on among `weights`; the last positive one
/// for u at the top; 0 when nothing weighs anything.
inline size_t sport_pick_weighted(const std::vector<double>& weights, double u) {
    double total = 0;
    for (const auto w : weights) total += std::max(0.0, w);
    if (!(total > 0)) return 0;
    double at = std::clamp(u, 0.0, 1.0) * total;
    size_t last = 0;
    for (size_t i = 0; i < weights.size(); ++i) {
        const double w = std::max(0.0, weights[i]);
        if (w <= 0) continue;
        last = i;
        if (at < w) return i;
        at -= w;
    }
    return last;
}

struct SportBite {
    const SportSpecies* species = nullptr;
    SportFishSize size = SportFishSize::Small;
    bool rare = false;           // rolled and logged only: no rare table exists
};
/// The fish a lure brings up in `water`: its species by the lure's
/// Type_Fish0N weights over the water's spawn slots, its size by the lure's
/// size weights, and the rare roll. Nothing when the water has no species.
inline std::optional<SportBite> sport_roll_bite(const SportFishingCatalog& catalog, const SportLure& lure,
                                                SportWater water, double u_species, double u_size, double u_rare) {
    const auto species = catalog.species_of(water);
    if (species.empty()) return std::nullopt;
    std::vector<double> weights;
    // AFishingGround::RollForFish (protocol-ref): adds the player's matching Type_Fish0N stat to entry.DistributionWeight.
    for (const auto* sp : species)
        weights.push_back(std::max(0.0, sp->base_weight) + lure.type_weights[static_cast<size_t>(sp->spawn_slot - 1)]);
    SportBite bite;
    bite.species = species[sport_pick_weighted(weights, u_species)];
    const std::vector<double> sizes(lure.size_weights.begin(), lure.size_weights.end());
    bite.size = kSportFishSizes[sport_pick_weighted(sizes, u_size)];
    bite.rare = u_rare < lure.rare_chance;
    return bite;
}

// ---- the crate -------------------------------------------------------------------
struct SportCrateRoll {
    double length_cm = 0, weight_kg = 0;
};
/// The crate's FishLength and FishWeight: the length uniform in its range;
/// the weight either with it (`correlated`: the same draw, nudged by
/// `noise` x a standard normal `n`, as retail's pairs are) or independent
/// (`u_weight`).
inline SportCrateRoll sport_roll_crate(const SportCrate& crate, bool correlated, double noise, double u, double n,
                                       double u_weight) {
    const auto lerp = [](const std::array<double, 2>& range, double t) {
        return range[0] + (range[1] - range[0]) * std::clamp(t, 0.0, 1.0);
    };
    SportCrateRoll out;
    out.length_cm = lerp(crate.length_cm, u);
    out.weight_kg = lerp(crate.weight_kg, correlated ? u + noise * n : u_weight);
    return out;
}
/// The crate's sale price in copper: ceil(base + k x (weight x mult)) --
/// Tuna Fry 4.269497 kg -> 5193, Sailfish 7.179314 -> 9200, 96.725363 -> 61585.
/// A whisker under the ceiling so an integral price is not pushed up by the
/// last bit of a double.
inline int64_t sport_crate_value(const SportCrateValue& value, double weight_kg) {
    const double price = value.base + value.k * (weight_kg * value.weight_mult);
    return static_cast<int64_t>(std::ceil(price - 1e-7));
}
/// A measure as PersistedItemInstanceCustomData carries it: "58.534733".
inline std::string sport_measure_text(double value) {
    char text[64];
    std::snprintf(text, sizeof text, "%.6f", value);
    return text;
}
inline std::optional<double> sport_parse_measure(const std::string& text) {
    try {
        size_t used = 0;
        const double value = std::stod(text, &used);
        if (used != text.size() || !std::isfinite(value) || value < 0) return std::nullopt;
        return value;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}
/// EItemUniqueDataType: FishLength 6, FishWeight 7 (captured_trade_crate_add_fish_pkt309).
inline constexpr uint8_t kSportFishLengthData = 6, kSportFishWeightData = 7;

// ---- the fish's moves -------------------------------------------------------------
inline constexpr std::string_view kSportReturningProblem = "FISHING_Fish_Breach";
inline constexpr std::string_view kSportRunProblem = "FISHING_Fish_Run";

/// The next problem: by weight ("observed" retail frequencies, or all
/// alike), a repeat of the last one weighing `repeat_factor` of its own --
/// retail's 21 repeats in 206 problems against the ~44 independent draws
/// would give.
/// When `breach_return_distance_cm > 0` and the fish is already at or past
/// that 2D distance from the fisher, forces `FISHING_Fish_Breach` so the fish
/// swims back before crossing the counters' 80 m client range
/// (`design/ability-targeting.json` valid_distance 8000; retail's captures
/// never drifted past 70 m).
/// When `block_run` is set (the fish has already run away `max_runs_without_reel`
/// time(s) since the last Dive or Breach), `FISHING_Fish_Run` is excluded until
/// an attack/reel move is offered (#1912).
inline size_t sport_pick_problem(const std::vector<SportProblem>& problems, int previous, double repeat_factor,
                                 bool uniform, double u, double distance_2d_cm = 0.0,
                                 double breach_return_distance_cm = 0.0, bool block_run = false) {
    if (breach_return_distance_cm > 0.0 && distance_2d_cm >= breach_return_distance_cm) {
        for (const auto& p : problems)
            if (p.fish_ability == kSportReturningProblem) return p.index;
    }
    std::vector<double> weights;
    for (const auto& p : problems) {
        double w = uniform ? 1.0 : p.weight;
        if (static_cast<int>(p.index) == previous) w *= std::max(0.0, repeat_factor);
        if (block_run && p.fish_ability == kSportRunProblem) w = 0.0;
        weights.push_back(w);
    }
    return sport_pick_weighted(weights, u);
}
/// The time from this problem's start to the next's, drawn from its table.
inline double sport_next_gap(const SportProblem& problem, double u) {
    std::vector<double> weights;
    for (const auto& [gap, weight] : problem.next) weights.push_back(weight);
    return problem.next.empty() ? 5.82 : problem.next[sport_pick_weighted(weights, u)].first;
}

// ---- movement ------------------------------------------------------------------------
/// A root-motion velocity in the fish's frame (x forward along `yaw`, y to
/// its right, z up) in world terms.
inline std::array<double, 3> sport_world_velocity(const std::array<double, 3>& local, double yaw_deg) {
    const double yaw = yaw_deg * 3.14159265358979323846 / 180.0;
    const double c = std::cos(yaw), s = std::sin(yaw);
    return {local[0] * c - local[1] * s, local[0] * s + local[1] * c, local[2]};
}
/// The yaw from `from` towards `to`, in [0, 360).
inline double sport_yaw_towards(const std::array<double, 3>& from, const std::array<double, 3>& to) {
    const double yaw = std::atan2(to[1] - from[1], to[0] - from[0]) * 180.0 / 3.14159265358979323846;
    return yaw < 0 ? yaw + 360.0 : yaw;
}
inline double sport_distance(const std::array<double, 3>& a, const std::array<double, 3>& b) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
inline double sport_distance_2d(const std::array<double, 3>& a, const std::array<double, 3>& b) {
    return std::hypot(a[0] - b[0], a[1] - b[1]);
}
/// Between problems the fish rises back to its surface, faster each step
/// (127, 252, then 372 cm/s, sf35): the vertical speed of step `step`.
inline double sport_resurface_speed(const SportTiming& timing, size_t step) {
    return timing.resurface_velocity[std::min<size_t>(step, timing.resurface_velocity.size() - 1)];
}
/// One vertical step back toward `surface_z` at `speed` cm/s over `dt` s. Returns the vertical velocity still
/// carrying the fish upward (0 once it has reached `surface_z`).
inline double sport_resurface_step(double& z, double surface_z, double speed, double dt) {
    if (!(z < surface_z - 0.01) || !(speed > 0.0) || !(dt > 0.0)) return 0.0;
    z = std::min(surface_z, z + speed * dt);
    return z >= surface_z - 0.01 ? 0.0 : speed;
}
/// The Breach's swim back. In retail's captures every Breach (FISHING_Fish_Breach, the Leap) with the fish
/// more than ~10 m off brought it straight back at its fisher: plain movement (ReplicatedMovement alone, no
/// root motion) from ~1.25 s into the Leap, gathering ~1850 cm/s^2 (127, 314, 436 ... cm/s a 1/15 s step) up
/// to 1189-1192 cm/s, until it was 2.6-2.8 m from the fisher (2D; 4-8 m 3D, the fisher on a deck) or the
/// Leap's 5 s were over (21 Breaches in 11 fights; Bucktail t88.32: 40.8 -> 2.6 m in 3.46 s, heading 77.5 =
/// the bearing to the fisher). No other move brings a fish back -- a run takes it ~8 m out, a swim ~4 m, a
/// dive ~3 m in -- so between Breaches retail's fish drifted out to 70 m.
struct SportReturn {
    double delay_s = 1.25;        // into the Breach
    double acceleration = 1850;   // cm/s^2
    double max_speed = 1190;      // cm/s
    double stop_cm = 260;         // 2D, from the fisher
};
inline constexpr SportReturn kSportBreachReturn{};
/// Its speed `elapsed` seconds after it set off.
inline double sport_return_speed(const SportReturn& r, double elapsed) {
    return std::clamp(r.acceleration * elapsed, 0.0, r.max_speed);
}
/// One step of it: `fish` moved `speed` x `dt` straight at `to` in 2D (its height kept), never nearer than
/// `stop_cm`. Returns the step's world velocity; zero when there was nothing left to swim.
inline std::array<double, 3> sport_return_step(std::array<double, 3>& fish, const std::array<double, 3>& to,
                                               double speed, double dt, double stop_cm) {
    const double dx = to[0] - fish[0], dy = to[1] - fish[1];
    const double distance = std::hypot(dx, dy);
    if (!(distance > stop_cm) || !(speed > 0) || !(dt > 0)) return {0.0, 0.0, 0.0};
    const double step = std::min(speed * dt, distance - stop_cm);
    fish[0] += dx / distance * step;
    fish[1] += dy / distance * step;
    return {dx / distance * speed, dy / distance * speed, 0.0};
}

// ---- the lure ----------------------------------------------------------------------------
/// How a hooked sport-fishing encounter ended, for deciding post-encounter lure recovery.
enum class SportLureOutcome : uint8_t {
    NormalCatch,    // 1x base recovery chance
    CriticalCatch,  // critical_keep_lure_mult (default 4x) recovery chance
    Escape,         // 1x base recovery chance (strain, line limit, fight timer, GM)
    Forfeit,        // 0x (disconnect, death/abandon, or gear-unequip escape)
};
/// Lure-recovery chance multiplier for `outcome` when `keep_lure` is enabled; 0.0 disables recovery.
inline double sport_lure_recovery_multiplier(SportLureOutcome outcome, bool keep_lure, double critical_mult) {
    if (!keep_lure) return 0.0;
    switch (outcome) {
    case SportLureOutcome::NormalCatch:
    case SportLureOutcome::Escape:
        return 1.0;
    case SportLureOutcome::CriticalCatch:
        return std::isfinite(critical_mult) && critical_mult >= 1.0 ? critical_mult : 1.0;
    case SportLureOutcome::Forfeit:
        return 0.0;
    }
    return 0.0;
}
/// Lure-recovery probability for `fishing_level` at `keep_per_level`, scaled by `multiplier` and
/// clamped to [0, 1] (at level 38 with 0.001/lvl: 3.8 % base, 15.2 % at 4x).
inline double sport_keep_lure_chance(int fishing_level, double keep_per_level, double multiplier = 1.0) {
    if (fishing_level <= 0 || !(keep_per_level > 0.0) || !(multiplier > 0.0)) return 0.0;
    if (!std::isfinite(keep_per_level) || !std::isfinite(multiplier)) return 1.0;
    return std::clamp(keep_per_level * static_cast<double>(fishing_level) * multiplier, 0.0, 1.0);
}
/// U < sport_keep_lure_chance(fishing_level, keep_per_level, multiplier) keeps/recovers the lure.
inline bool sport_keep_lure(int fishing_level, double keep_per_level, double u, double multiplier = 1.0) {
    return u < sport_keep_lure_chance(fishing_level, keep_per_level, multiplier);
}

// ---- what the fisher knows ----------------------------------------------------------------
/// KnownAbilities with the five counters added when the list holds the sport cast: each once, after what was
/// there, in the catalog's order. The client uses no ability its KnownAbilities does not name: CanUseAbility
/// (protocol-ref) fails a character that is no ANPCCharacter with AbilityInvalid when
/// UAoCAbilityComponent::KnownAbilities lacks the record (protocol-ref) -- before any target test, so
/// with every record loaded and on bar bank 19 the counters' buttons stayed grey from the bite on and no press
/// was ever sent (the live round of 2026-10-08, docs/sport-fishing.md 11). No skill rank, AbilityGrant record or
/// item names the counters; that they come with the cast is INFERRED.
inline std::vector<uint64_t> sport_known_abilities(std::vector<uint64_t> known, const SportFishingCatalog& catalog) {
    const uint64_t cast = catalog.cast().id;
    if (!cast || std::find(known.begin(), known.end(), cast) == known.end()) return known;
    for (const auto& counter : catalog.counters())
        if (counter.id && std::find(known.begin(), known.end(), counter.id) == known.end())
            known.push_back(counter.id);
    return known;
}

// ---- grounds --------------------------------------------------------------------------
/// A ground's TrackingGuid as four FGuid words (CharacterGuidCodec::parse); empty text -- or text that is no 32 hex
/// digits, which the catalog refuses where it reads the data -- words made from `salt` (the ground's index and
/// centre) so it is stable across restarts.
inline std::array<uint32_t, 4> sport_ground_guid(const std::string& hex32, uint64_t salt) {
    if (const auto words = protocol::emit::CharacterGuidCodec::parse(hex32)) return *words;
    std::array<uint32_t, 4> out{};
    uint64_t hash = salt ^ 0x9E3779B97F4A7C15ULL;
    for (size_t word = 0; word < 4; ++word) {
        hash ^= hash >> 33; hash *= 0xFF51AFD7ED558CCDULL; hash ^= hash >> 33;
        hash += 0x9E3779B97F4A7C15ULL;
        out[word] = static_cast<uint32_t>(hash) | (word == 0 ? 1u : 0u);
    }
    return out;
}

}  // namespace aoc::world::fishing
