#include "features/live_rates/data/balance_settings.h"

#include <cmath>
#include <fstream>
#include <iterator>

#include <nlohmann/json.hpp>

namespace aoc::balance {

BalanceConfig BalanceConfig::parse_json_text(const std::string& json_text, std::vector<std::string>* warnings) {
    const auto doc = nlohmann::json::parse(json_text);
    BalanceConfig out;
    const auto warn = [&](const std::string& msg) {
        if (warnings) warnings->push_back(msg);
    };
    if (!doc.is_object()) {
        warn("config/balance.json is not a JSON object; retail defaults stay");
        return out;
    }
    if (const auto it = doc.find("enabled"); it != doc.end()) {
        if (it->is_boolean()) out.enabled = it->get<bool>();
        else warn("enabled is not true/false");
    }
    const auto read_double = [&](const nlohmann::json& obj, const char* key, double& dst, double lo, double hi) {
        const auto it = obj.find(key);
        if (it == obj.end()) return;
        if (!it->is_number()) {
            warn(std::string(key) + " is not a number");
            return;
        }
        const double v = it->get<double>();
        if (!std::isfinite(v) || v < lo || v > hi) {
            warn(std::string(key) + " is out of bounds");
            return;
        }
        dst = v;
    };
    const auto read_u32 = [&](const nlohmann::json& obj, const char* key, uint32_t& dst, uint32_t lo, uint32_t hi) {
        const auto it = obj.find(key);
        if (it == obj.end()) return;
        if (!it->is_number_integer()) {
            warn(std::string(key) + " is not an integer");
            return;
        }
        const int64_t v = it->get<int64_t>();
        if (v < static_cast<int64_t>(lo) || v > static_cast<int64_t>(hi)) {
            warn(std::string(key) + " is out of bounds");
            return;
        }
        dst = static_cast<uint32_t>(v);
    };
    const auto read_bool = [&](const nlohmann::json& obj, const char* key, bool& dst) {
        const auto it = obj.find(key);
        if (it == obj.end()) return;
        if (it->is_boolean()) dst = it->get<bool>();
        else warn(std::string(key) + " is not true/false");
    };
    if (const auto it = doc.find("combat"); it != doc.end() && it->is_object()) {
        const auto& c = *it;
        read_double(c, "player_damage_pve", out.player_damage_pve, 0.1, 10.0);
        read_double(c, "player_damage_pvp", out.player_damage_pvp, 0.1, 10.0);
        read_double(c, "creature_damage", out.creature_damage, 0.1, 10.0);
        read_double(c, "player_healing", out.player_healing, 0.1, 10.0);
        read_double(c, "ooc_health_regen", out.ooc_health_regen, 0.1, 20.0);
        read_double(c, "ooc_mana_regen", out.ooc_mana_regen, 0.1, 20.0);
        read_double(c, "salve_heal_mult", out.salve_heal_mult, 0.1, 10.0);
        if (const auto pit = c.find("salve_hit_prefixes"); pit != c.end() && pit->is_array()) {
            for (const auto& entry : *pit)
                if (entry.is_string() && !entry.get<std::string>().empty())
                    out.salve_hit_prefixes.push_back(entry.get<std::string>());
        }
        read_bool(c, "incapacitated_locks_players", out.incapacitated_locks_players);
        read_bool(c, "guard_break_stun_enabled", out.guard_break_stun_enabled);
        if (const auto git = c.find("guard_break_stun_effect"); git != c.end() && git->is_string())
            out.guard_break_stun_effect = git->get<std::string>();
    }
    if (const auto it = doc.find("caravans"); it != doc.end() && it->is_object()) {
        const auto& cv = *it;
        read_bool(cv, "driver_defense_enabled", out.driver_defense_enabled);
        if (const auto eit = cv.find("driver_defense_effect"); eit != cv.end() && eit->is_string())
            out.driver_defense_effect = eit->get<std::string>();
        read_bool(cv, "part_mitigation_enabled", out.part_mitigation_enabled);
        read_double(cv, "road_speed_mult", out.caravan_road_speed_mult, 0.25, 5.0);
        read_double(cv, "mana_regen_per_second", out.caravan_mana_regen_per_second, 0.0, 50.0);
        read_double(cv, "combat_boost_speed_mult", out.caravan_combat_boost_speed_mult, 0.25, 1.0);
        read_bool(cv, "utility_abilities_enabled", out.caravan_utility_abilities_enabled);
        // Temporary UI-visibility workaround: derive water speed from visible offroad base speed * bonus mult.
        read_bool(cv, "water_speed_from_offroad", out.caravan_water_speed_from_offroad);
        read_double(cv, "water_speed_offroad_mult", out.caravan_water_speed_offroad_mult, 0.25, 5.0);
    }
    if (const auto it = doc.find("corruption"); it != doc.end() && it->is_object()) {
        const auto& cp = *it;
        read_bool(cp, "anti_laundering_enabled", out.corruption_anti_laundering_enabled);
        read_bool(cp, "hostile_cleanse_only", out.corruption_hostile_cleanse_only);
        read_double(cp, "hostile_assist_window_seconds", out.corruption_hostile_assist_window_seconds, 0.0, 300.0);
        read_double(cp, "hostile_assist_min_damage_ratio", out.corruption_hostile_assist_min_damage_ratio, 0.0, 1.0);
        read_u32(cp, "hostile_max_level_gap", out.corruption_hostile_max_level_gap, 0, 100);
        read_bool(cp, "ally_loot_block_enabled", out.corruption_ally_loot_block_enabled);
        read_double(cp, "ex_ally_grace_seconds", out.corruption_ex_ally_grace_seconds, 0.0, 86400.0);
        read_double(cp, "killer_loot_priority_seconds", out.corruption_killer_loot_priority_seconds, 0.0, 600.0);
        read_double(cp, "drop_durability_loss_fraction", out.corruption_drop_durability_loss_fraction, 0.0, 1.0);
        read_bool(cp, "corrupted_refuse_services_enabled", out.corruption_refuse_services_enabled);
        read_bool(cp, "corrupted_drop_return_block_enabled", out.corruption_drop_return_block_enabled);
        read_double(cp, "same_killer_cleanse_cooldown_seconds", out.corruption_same_killer_cleanse_cooldown_seconds, 0.0,
                    86400.0);
        read_bool(cp, "blight_decay_enabled", out.corruption_blight_decay_enabled);
        read_double(cp, "blight_cap", out.corruption_blight_cap, 0.0, 100.0);
        read_double(cp, "blight_clean_grace_seconds", out.corruption_blight_clean_grace_seconds, 0.0, 604800.0);
        read_double(cp, "blight_npc_kill_ratio", out.corruption_blight_npc_kill_ratio, 0.0, 5.0);
        read_double(cp, "blight_online_decay_per_hour", out.corruption_blight_online_decay_per_hour, 0.0, 10.0);
        read_bool(cp, "wilderness_respawn_enabled", out.corruption_wilderness_respawn_enabled);
        read_double(cp, "wilderness_respawn_min_distance_m", out.corruption_wilderness_respawn_min_distance_m, 0.0, 5000.0);
        read_double(cp, "wilderness_respawn_max_distance_m", out.corruption_wilderness_respawn_max_distance_m, 0.0, 10000.0);
        read_double(cp, "wilderness_respawn_min_town_distance_m", out.corruption_wilderness_respawn_min_town_distance_m, 0.0, 5000.0);
        read_double(cp, "wilderness_respawn_min_emberspring_distance_m",
                    out.corruption_wilderness_respawn_min_emberspring_distance_m, 0.0, 5000.0);
        read_double(cp, "wilderness_respawn_min_clearance_floor_m", out.corruption_wilderness_respawn_min_clearance_floor_m, 0.0,
                    5000.0);
        read_u32(cp, "wilderness_respawn_max_attempts", out.corruption_wilderness_respawn_max_attempts, 1, 2048);
    }
    return out;
}

BalanceConfig BalanceConfig::load(const std::filesystem::path& path, std::vector<std::string>* warnings, bool* missing) {
    std::ifstream input(path);
    if (missing) *missing = !input;
    if (!input) return {};
    std::string text{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    return parse_json_text(text, warnings);
}

bool load_tuning_override_file(const std::filesystem::path& path, TuningOverrideFile& out) {
    out = TuningOverrideFile{};
    if (path.empty()) return false;
    std::ifstream input(path);
    if (!input) return false;
    try {
        const auto doc = nlohmann::json::parse(input);
        if (!doc.is_object()) return false;
        if (const auto it = doc.find("balance_enabled"); it != doc.end() && it->is_boolean())
            out.balance_enabled = it->get<bool>();
        if (const auto it = doc.find("dynamic_enabled"); it != doc.end() && it->is_boolean())
            out.dynamic_enabled = it->get<bool>();
        if (const auto it = doc.find("dynamic_mode"); it != doc.end() && it->is_string()) {
            const auto mode = it->get<std::string>();
            if (mode == "active" || mode == "shadow") out.dynamic_mode = mode;
        }
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool save_tuning_override_file(const std::filesystem::path& path, const TuningOverrideFile& overrides) {
    if (path.empty()) return false;
    std::error_code ec;
    if (overrides.empty()) {
        std::filesystem::remove(path, ec);
        return !ec;
    }
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    nlohmann::json doc = nlohmann::json::object();
    if (overrides.balance_enabled) doc["balance_enabled"] = *overrides.balance_enabled;
    if (overrides.dynamic_enabled) doc["dynamic_enabled"] = *overrides.dynamic_enabled;
    if (overrides.dynamic_mode) doc["dynamic_mode"] = *overrides.dynamic_mode;
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << doc.dump(2) << '\n';
        out.flush();
        if (!out) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(path, rm_ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
    }
    return !ec;
}

}  // namespace aoc::balance
