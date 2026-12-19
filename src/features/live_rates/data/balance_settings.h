#pragma once
// Server-side combat, sustain, caravan, and corruption balance switches (config/balance.json, docs/dev-settings.md).
// Header-only lock-free runtime store with ZERO third-party dependencies so combat, regen, caravan, and PvP hot paths
// read relaxed atomics cleanly without dragging JSON headers into lightweight libraries/tests.
// Everything defaults to exact retail (1.0 / false) until config/balance.json is loaded in native mode.
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aoc::balance {

enum class CombatRate : size_t {
    PlayerDamagePve,
    PlayerDamagePvp,
    CreatureDamage,
    PlayerHealing,
    OocHealthRegen,
    OocManaRegen,
    SalveHeal,
    Count
};

struct BalanceConfig {
    bool enabled = false;
    double player_damage_pve = 1.0;
    double player_damage_pvp = 1.0;
    double creature_damage = 1.0;
    double player_healing = 1.0;
    double ooc_health_regen = 1.0;
    double ooc_mana_regen = 1.0;
    double salve_heal_mult = 1.0;
    std::vector<std::string> salve_hit_prefixes;
    bool incapacitated_locks_players = false;
    bool guard_break_stun_enabled = false;
    std::string guard_break_stun_effect;

    bool driver_defense_enabled = false;
    std::string driver_defense_effect;
    bool part_mitigation_enabled = false;
    double caravan_road_speed_mult = 1.0;
    double caravan_mana_regen_per_second = 0.0;
    double caravan_combat_boost_speed_mult = 0.5;
    bool caravan_utility_abilities_enabled = false;
    // Temporary UI-visibility workaround: in-game caravan part tooltips currently display Base Speed and Road Speed
    // but do NOT display Water Movement Speed (Caravan_MoveSpeedWaterBaseRating). Until a larger client UI rework
    // exposes Water Speed to players, enabling this derives water speed from visible offroad speed (Mount Base Speed
    // + Wheels Base Speed) multiplied by caravan_water_speed_offroad_mult (default 1.25 = +25%).
    bool caravan_water_speed_from_offroad = false;
    double caravan_water_speed_offroad_mult = 1.25;

    bool corruption_anti_laundering_enabled = false;
    bool corruption_hostile_cleanse_only = false;
    double corruption_hostile_assist_window_seconds = 30.0;
    double corruption_hostile_assist_min_damage_ratio = 0.25;
    uint32_t corruption_hostile_max_level_gap = 10;
    bool corruption_ally_loot_block_enabled = false;
    double corruption_ex_ally_grace_seconds = 1800.0;
    double corruption_killer_loot_priority_seconds = 45.0;
    double corruption_drop_durability_loss_fraction = 0.0;
    bool corruption_refuse_services_enabled = false;
    bool corruption_drop_return_block_enabled = false;
    double corruption_same_killer_cleanse_cooldown_seconds = 0.0;
    bool corruption_blight_decay_enabled = false;
    double corruption_blight_cap = 0.0;
    double corruption_blight_clean_grace_seconds = 1800.0;
    double corruption_blight_npc_kill_ratio = 0.0;
    double corruption_blight_online_decay_per_hour = 0.0;
    bool corruption_wilderness_respawn_enabled = false;
    double corruption_wilderness_respawn_min_distance_m = 600.0;
    double corruption_wilderness_respawn_max_distance_m = 800.0;
    double corruption_wilderness_respawn_min_town_distance_m = 200.0;
    double corruption_wilderness_respawn_min_emberspring_distance_m = 200.0;
    double corruption_wilderness_respawn_min_clearance_floor_m = 100.0;
    uint32_t corruption_wilderness_respawn_max_attempts = 128;

    static BalanceConfig parse_json_text(const std::string& json_text, std::vector<std::string>* warnings = nullptr);
    static BalanceConfig load(const std::filesystem::path& path, std::vector<std::string>* warnings = nullptr,
                              bool* missing = nullptr);
};

namespace detail {
struct State {
    std::atomic<bool> enabled{false};
    std::array<std::atomic<double>, static_cast<size_t>(CombatRate::Count)> combat;
    std::atomic<bool> incapacitated_locks_players{false};
    std::atomic<bool> guard_break_stun_enabled{false};
    std::atomic<bool> driver_defense_enabled{false};
    std::atomic<bool> part_mitigation_enabled{false};
    std::atomic<double> caravan_road_speed_mult{1.0};
    std::atomic<double> caravan_mana_regen_per_second{0.0};
    std::atomic<double> caravan_combat_boost_speed_mult{0.5};
    std::atomic<bool> caravan_utility_abilities_enabled{false};
    std::atomic<bool> caravan_water_speed_from_offroad{false};
    std::atomic<double> caravan_water_speed_offroad_mult{1.0};

    std::atomic<bool> corruption_anti_laundering_enabled{false};
    std::atomic<bool> corruption_hostile_cleanse_only{false};
    std::atomic<double> corruption_hostile_assist_window_seconds{30.0};
    std::atomic<double> corruption_hostile_assist_min_damage_ratio{0.25};
    std::atomic<uint32_t> corruption_hostile_max_level_gap{10};
    std::atomic<bool> corruption_ally_loot_block_enabled{false};
    std::atomic<double> corruption_ex_ally_grace_seconds{1800.0};
    std::atomic<double> corruption_killer_loot_priority_seconds{45.0};
    std::atomic<double> corruption_drop_durability_loss_fraction{0.0};
    std::atomic<bool> corruption_refuse_services_enabled{false};
    std::atomic<bool> corruption_drop_return_block_enabled{false};
    std::atomic<double> corruption_same_killer_cleanse_cooldown_seconds{0.0};
    std::atomic<bool> corruption_blight_decay_enabled{false};
    std::atomic<double> corruption_blight_cap{0.0};
    std::atomic<double> corruption_blight_clean_grace_seconds{1800.0};
    std::atomic<double> corruption_blight_npc_kill_ratio{0.0};
    std::atomic<double> corruption_blight_online_decay_per_hour{0.0};
    std::atomic<bool> corruption_wilderness_respawn_enabled{false};
    std::atomic<double> corruption_wilderness_respawn_min_distance_m{600.0};
    std::atomic<double> corruption_wilderness_respawn_max_distance_m{800.0};
    std::atomic<double> corruption_wilderness_respawn_min_town_distance_m{200.0};
    std::atomic<double> corruption_wilderness_respawn_min_emberspring_distance_m{200.0};
    std::atomic<double> corruption_wilderness_respawn_min_clearance_floor_m{100.0};
    std::atomic<uint32_t> corruption_wilderness_respawn_max_attempts{128};

    mutable std::mutex text_mu;
    std::atomic<uint64_t> text_version{1};
    std::atomic<uint64_t> guard_break_stun_effect_id{0};
    BalanceConfig base_cfg;
    std::optional<bool> enabled_override;
    std::vector<std::string> salve_hit_prefixes;
    std::string guard_break_stun_effect;
    std::string driver_defense_effect;

    State() {
        for (auto& value : combat) value.store(1.0, std::memory_order_relaxed);
    }
};

inline State& state() {
    static State instance;
    return instance;
}

inline void apply_effective_locked(State& s) {
    const BalanceConfig& cfg = s.base_cfg;
    const bool eff = s.enabled_override.value_or(cfg.enabled);
    s.enabled.store(eff, std::memory_order_relaxed);
    const auto set_rate = [&](CombatRate rate, double v) {
        s.combat[static_cast<size_t>(rate)].store(eff ? v : 1.0, std::memory_order_relaxed);
    };
    set_rate(CombatRate::PlayerDamagePve, cfg.player_damage_pve);
    set_rate(CombatRate::PlayerDamagePvp, cfg.player_damage_pvp);
    set_rate(CombatRate::CreatureDamage, cfg.creature_damage);
    set_rate(CombatRate::PlayerHealing, cfg.player_healing);
    set_rate(CombatRate::OocHealthRegen, cfg.ooc_health_regen);
    set_rate(CombatRate::OocManaRegen, cfg.ooc_mana_regen);
    set_rate(CombatRate::SalveHeal, cfg.salve_heal_mult);
    s.incapacitated_locks_players.store(eff && cfg.incapacitated_locks_players, std::memory_order_relaxed);
    s.guard_break_stun_enabled.store(eff && cfg.guard_break_stun_enabled, std::memory_order_relaxed);
    s.driver_defense_enabled.store(eff && cfg.driver_defense_enabled, std::memory_order_relaxed);
    s.part_mitigation_enabled.store(eff && cfg.part_mitigation_enabled, std::memory_order_relaxed);
    s.caravan_road_speed_mult.store(eff ? cfg.caravan_road_speed_mult : 1.0, std::memory_order_relaxed);
    s.caravan_mana_regen_per_second.store(eff ? cfg.caravan_mana_regen_per_second : 0.0, std::memory_order_relaxed);
    s.caravan_combat_boost_speed_mult.store(eff ? cfg.caravan_combat_boost_speed_mult : 0.5, std::memory_order_relaxed);
    s.caravan_utility_abilities_enabled.store(eff && cfg.caravan_utility_abilities_enabled, std::memory_order_relaxed);
    s.caravan_water_speed_from_offroad.store(eff && cfg.caravan_water_speed_from_offroad, std::memory_order_relaxed);
    s.caravan_water_speed_offroad_mult.store(eff ? cfg.caravan_water_speed_offroad_mult : 1.0, std::memory_order_relaxed);

    const bool anti_launder = eff && cfg.corruption_anti_laundering_enabled;
    s.corruption_anti_laundering_enabled.store(anti_launder, std::memory_order_relaxed);
    s.corruption_hostile_cleanse_only.store(anti_launder && cfg.corruption_hostile_cleanse_only, std::memory_order_relaxed);
    s.corruption_hostile_assist_window_seconds.store(
        anti_launder ? cfg.corruption_hostile_assist_window_seconds : 0.0, std::memory_order_relaxed);
    s.corruption_hostile_assist_min_damage_ratio.store(
        anti_launder ? cfg.corruption_hostile_assist_min_damage_ratio : 1.0, std::memory_order_relaxed);
    s.corruption_hostile_max_level_gap.store(cfg.corruption_hostile_max_level_gap, std::memory_order_relaxed);
    s.corruption_ally_loot_block_enabled.store(anti_launder && cfg.corruption_ally_loot_block_enabled,
                                               std::memory_order_relaxed);
    s.corruption_ex_ally_grace_seconds.store(anti_launder ? cfg.corruption_ex_ally_grace_seconds : 0.0,
                                             std::memory_order_relaxed);
    s.corruption_killer_loot_priority_seconds.store(anti_launder ? cfg.corruption_killer_loot_priority_seconds : 0.0,
                                                    std::memory_order_relaxed);
    s.corruption_drop_durability_loss_fraction.store(anti_launder ? cfg.corruption_drop_durability_loss_fraction : 0.0,
                                                     std::memory_order_relaxed);
    s.corruption_refuse_services_enabled.store(anti_launder && cfg.corruption_refuse_services_enabled,
                                               std::memory_order_relaxed);
    s.corruption_drop_return_block_enabled.store(anti_launder && cfg.corruption_drop_return_block_enabled,
                                                 std::memory_order_relaxed);
    s.corruption_same_killer_cleanse_cooldown_seconds.store(
        anti_launder ? cfg.corruption_same_killer_cleanse_cooldown_seconds : 0.0, std::memory_order_relaxed);
    const bool blight_decay = eff && cfg.corruption_blight_decay_enabled;
    s.corruption_blight_decay_enabled.store(blight_decay, std::memory_order_relaxed);
    s.corruption_blight_cap.store(blight_decay ? cfg.corruption_blight_cap : 0.0, std::memory_order_relaxed);
    s.corruption_blight_clean_grace_seconds.store(blight_decay ? cfg.corruption_blight_clean_grace_seconds : 0.0,
                                                  std::memory_order_relaxed);
    s.corruption_blight_npc_kill_ratio.store(blight_decay ? cfg.corruption_blight_npc_kill_ratio : 0.0,
                                             std::memory_order_relaxed);
    s.corruption_blight_online_decay_per_hour.store(blight_decay ? cfg.corruption_blight_online_decay_per_hour : 0.0,
                                                    std::memory_order_relaxed);
    const bool wilderness = eff && cfg.corruption_wilderness_respawn_enabled;
    s.corruption_wilderness_respawn_enabled.store(wilderness, std::memory_order_relaxed);
    s.corruption_wilderness_respawn_min_distance_m.store(cfg.corruption_wilderness_respawn_min_distance_m,
                                                         std::memory_order_relaxed);
    s.corruption_wilderness_respawn_max_distance_m.store(cfg.corruption_wilderness_respawn_max_distance_m,
                                                         std::memory_order_relaxed);
    s.corruption_wilderness_respawn_min_town_distance_m.store(cfg.corruption_wilderness_respawn_min_town_distance_m,
                                                              std::memory_order_relaxed);
    s.corruption_wilderness_respawn_min_emberspring_distance_m.store(
        cfg.corruption_wilderness_respawn_min_emberspring_distance_m, std::memory_order_relaxed);
    s.corruption_wilderness_respawn_min_clearance_floor_m.store(cfg.corruption_wilderness_respawn_min_clearance_floor_m,
                                                                std::memory_order_relaxed);
    s.corruption_wilderness_respawn_max_attempts.store(cfg.corruption_wilderness_respawn_max_attempts,
                                                       std::memory_order_relaxed);

    s.salve_hit_prefixes = eff ? cfg.salve_hit_prefixes : std::vector<std::string>{};
    const std::string next_gb_effect = (eff && cfg.guard_break_stun_enabled) ? cfg.guard_break_stun_effect : std::string{};
    if (next_gb_effect != s.guard_break_stun_effect) {
        s.guard_break_stun_effect = next_gb_effect;
        s.guard_break_stun_effect_id.store(0, std::memory_order_relaxed);
    }
    if (!cfg.driver_defense_effect.empty()) s.driver_defense_effect = cfg.driver_defense_effect;
    else if (eff) s.driver_defense_effect.clear();
    s.text_version.fetch_add(1, std::memory_order_release);
}
}  // namespace detail

/// Applies `cfg` from config/balance.json to the process-wide atomic store, respecting any live GM runtime override.
inline void apply(const BalanceConfig& cfg) {
    auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    s.base_cfg = cfg;
    detail::apply_effective_locked(s);
}

/// Hot-toggles balance enabled/disabled from the GM console without editing read-only config/ files.
/// Pass std::nullopt to follow config/balance.json again. Takes effect immediately.
inline void set_runtime_enabled_override(std::optional<bool> override_enabled) {
    auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    s.enabled_override = override_enabled;
    detail::apply_effective_locked(s);
}

inline std::optional<bool> runtime_enabled_override() {
    const auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    return s.enabled_override;
}

inline BalanceConfig base_config() {
    const auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    return s.base_cfg;
}

/// Resets every balance factor and runtime override back to exact retail (1.0 / off).
inline void reset() {
    auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    s.base_cfg = BalanceConfig{};
    s.enabled_override.reset();
    detail::apply_effective_locked(s);
}

/// Persisted hot-override file (`<data_dir>/tuning-override.json`) so emergency GM kill-switches survive restarts.
struct TuningOverrideFile {
    std::optional<bool> balance_enabled;
    std::optional<bool> dynamic_enabled;
    std::optional<std::string> dynamic_mode;  // "active" | "shadow"
    bool empty() const { return !balance_enabled && !dynamic_enabled && !dynamic_mode; }
};

bool load_tuning_override_file(const std::filesystem::path& path, TuningOverrideFile& out);
bool save_tuning_override_file(const std::filesystem::path& path, const TuningOverrideFile& overrides);

inline bool enabled() { return detail::state().enabled.load(std::memory_order_relaxed); }

inline double combat_factor(CombatRate rate) {
    return detail::state().combat[static_cast<size_t>(rate)].load(std::memory_order_relaxed);
}

inline bool is_salve_hit(std::string_view hit_name) {
    const auto& s = detail::state();
    if (!s.enabled.load(std::memory_order_relaxed)) return false;
    thread_local uint64_t cached_version = 0;
    thread_local std::vector<std::string> cached_prefixes;
    const uint64_t version = s.text_version.load(std::memory_order_acquire);
    if (cached_version != version) {
        std::lock_guard<std::mutex> lock(s.text_mu);
        cached_prefixes = s.salve_hit_prefixes;
        cached_version = s.text_version.load(std::memory_order_relaxed);
    }
    for (const auto& prefix : cached_prefixes)
        if (!prefix.empty() && hit_name.size() >= prefix.size() && hit_name.substr(0, prefix.size()) == prefix)
            return true;
    return false;
}

inline bool incapacitated_locks_players() {
    return detail::state().incapacitated_locks_players.load(std::memory_order_relaxed);
}

inline bool guard_break_stun_enabled() {
    return detail::state().guard_break_stun_enabled.load(std::memory_order_relaxed);
}

inline uint64_t guard_break_stun_effect_id() {
    return detail::state().guard_break_stun_effect_id.load(std::memory_order_relaxed);
}

inline void set_guard_break_stun_effect_id(uint64_t effect_id) {
    detail::state().guard_break_stun_effect_id.store(effect_id, std::memory_order_relaxed);
}

inline bool is_guard_break_stun_effect(uint64_t effect_record_id, std::string_view effect_name) {
    const auto& s = detail::state();
    if (!s.guard_break_stun_enabled.load(std::memory_order_relaxed)) return false;
    if (const uint64_t cached_id = s.guard_break_stun_effect_id.load(std::memory_order_relaxed); cached_id != 0)
        return effect_record_id == cached_id;
    thread_local uint64_t cached_version = 0;
    thread_local std::string cached_name;
    const uint64_t version = s.text_version.load(std::memory_order_acquire);
    if (cached_version != version) {
        std::lock_guard<std::mutex> lock(s.text_mu);
        cached_name = s.guard_break_stun_effect;
        cached_version = s.text_version.load(std::memory_order_relaxed);
    }
    return !cached_name.empty() && effect_name == cached_name;
}

inline std::string guard_break_stun_effect() {
    const auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    return s.guard_break_stun_effect;
}

inline bool caravan_driver_defense_enabled() {
    return detail::state().driver_defense_enabled.load(std::memory_order_relaxed);
}

inline std::string caravan_driver_defense_effect() {
    const auto& s = detail::state();
    std::lock_guard<std::mutex> lock(s.text_mu);
    return s.driver_defense_effect;
}

inline bool caravan_part_mitigation_enabled() {
    return detail::state().part_mitigation_enabled.load(std::memory_order_relaxed);
}

inline double caravan_road_speed_mult() {
    return detail::state().caravan_road_speed_mult.load(std::memory_order_relaxed);
}

inline double caravan_mana_regen_per_second() {
    return detail::state().caravan_mana_regen_per_second.load(std::memory_order_relaxed);
}

inline double caravan_combat_boost_speed_mult() {
    return detail::state().caravan_combat_boost_speed_mult.load(std::memory_order_relaxed);
}

inline bool caravan_utility_abilities_enabled() {
    return detail::state().caravan_utility_abilities_enabled.load(std::memory_order_relaxed);
}

inline bool caravan_water_speed_from_offroad() {
    return detail::state().caravan_water_speed_from_offroad.load(std::memory_order_relaxed);
}

inline double caravan_water_speed_offroad_mult() {
    return detail::state().caravan_water_speed_offroad_mult.load(std::memory_order_relaxed);
}

inline bool corruption_anti_laundering_enabled() {
    return detail::state().corruption_anti_laundering_enabled.load(std::memory_order_relaxed);
}

inline bool corruption_hostile_cleanse_only() {
    return detail::state().corruption_hostile_cleanse_only.load(std::memory_order_relaxed);
}

inline double corruption_hostile_assist_window_seconds() {
    return detail::state().corruption_hostile_assist_window_seconds.load(std::memory_order_relaxed);
}

inline double corruption_hostile_assist_min_damage_ratio() {
    return detail::state().corruption_hostile_assist_min_damage_ratio.load(std::memory_order_relaxed);
}

inline uint32_t corruption_hostile_max_level_gap() {
    return detail::state().corruption_hostile_max_level_gap.load(std::memory_order_relaxed);
}

inline bool corruption_ally_loot_block_enabled() {
    return detail::state().corruption_ally_loot_block_enabled.load(std::memory_order_relaxed);
}

inline double corruption_ex_ally_grace_seconds() {
    return detail::state().corruption_ex_ally_grace_seconds.load(std::memory_order_relaxed);
}

inline double corruption_killer_loot_priority_seconds() {
    return detail::state().corruption_killer_loot_priority_seconds.load(std::memory_order_relaxed);
}

inline double corruption_drop_durability_loss_fraction() {
    return detail::state().corruption_drop_durability_loss_fraction.load(std::memory_order_relaxed);
}

inline bool corruption_refuse_services_enabled() {
    return detail::state().corruption_refuse_services_enabled.load(std::memory_order_relaxed);
}

inline bool corruption_drop_return_block_enabled() {
    return detail::state().corruption_drop_return_block_enabled.load(std::memory_order_relaxed);
}

inline double corruption_same_killer_cleanse_cooldown_seconds() {
    return detail::state().corruption_same_killer_cleanse_cooldown_seconds.load(std::memory_order_relaxed);
}

inline bool corruption_blight_decay_enabled() {
    return detail::state().corruption_blight_decay_enabled.load(std::memory_order_relaxed);
}

inline double corruption_blight_cap() {
    return detail::state().corruption_blight_cap.load(std::memory_order_relaxed);
}

inline double corruption_blight_clean_grace_seconds() {
    return detail::state().corruption_blight_clean_grace_seconds.load(std::memory_order_relaxed);
}

inline double corruption_blight_npc_kill_ratio() {
    return detail::state().corruption_blight_npc_kill_ratio.load(std::memory_order_relaxed);
}

inline double corruption_blight_online_decay_per_hour() {
    return detail::state().corruption_blight_online_decay_per_hour.load(std::memory_order_relaxed);
}

inline bool corruption_wilderness_respawn_enabled() {
    return detail::state().corruption_wilderness_respawn_enabled.load(std::memory_order_relaxed);
}

inline double corruption_wilderness_respawn_min_distance_m() {
    return detail::state().corruption_wilderness_respawn_min_distance_m.load(std::memory_order_relaxed);
}

inline double corruption_wilderness_respawn_max_distance_m() {
    return detail::state().corruption_wilderness_respawn_max_distance_m.load(std::memory_order_relaxed);
}

inline double corruption_wilderness_respawn_min_town_distance_m() {
    return detail::state().corruption_wilderness_respawn_min_town_distance_m.load(std::memory_order_relaxed);
}

inline double corruption_wilderness_respawn_min_emberspring_distance_m() {
    return detail::state().corruption_wilderness_respawn_min_emberspring_distance_m.load(std::memory_order_relaxed);
}

inline double corruption_wilderness_respawn_min_clearance_floor_m() {
    return detail::state().corruption_wilderness_respawn_min_clearance_floor_m.load(std::memory_order_relaxed);
}

inline uint32_t corruption_wilderness_respawn_max_attempts() {
    return detail::state().corruption_wilderness_respawn_max_attempts.load(std::memory_order_relaxed);
}

}  // namespace aoc::balance
