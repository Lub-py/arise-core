#pragma once
// Sport fishing's switches, config/sport-fishing.json (docs/sport-fishing.md
// "What is inferred"). Every piece of the minigame retail's 13 captures do
// not show is one of these, with retail's behaviour -- where a capture shows
// it -- as the default. An absent file is the defaults; a value of the wrong
// kind keeps its default and is said once (`warnings`).
#include "world/fishing/sport_catalog.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace aoc::world::fishing {

struct SportFishingSettings {
    bool enabled = true;                  // off: every sport cast and chum is refused
    bool saltwater = true;                // CacheDB Sport_Fishing_Deep_Sea areas (or observed TUR grounds)
    bool freshwater = true;               // CacheDB Sport_Fishing_Fresh_Water areas (Anvils, Riverlands, Jundark)
    bool inferred_grounds = true;         // spawn all CacheDB population areas; false: only the 9 observed TUR points
    bool grant_records_to_load = true;    // the 8 fishing abilities in RecordsToLoad (retail's list)
    // The five counters in KnownAbilities for a character that knows the sport cast: the client fails an ability
    // it does not know (sport_rules.h sport_known_abilities). INFERRED: that they come with the cast.
    bool counters_known = true;
    bool require_chum = true;             // a cast needs a chummed ground
    double ground_radius_cm = 5000;       // legacy override; retail capsules are 5000 cm salt / 4000 cm fresh
    double ground_radius_salt_cm = 5000;  // BP_FishingGroundMed_C FishingGroundCapsule.CapsuleRadius
    double ground_radius_fresh_cm = 4000; // BP_FishingGroundFreshwaterMed_C FishingGroundCapsule.CapsuleRadius
    std::string ground_tracking = "range";  // "range": every ground in range on the radar; "off": none
    double ground_tracking_range_cm = 150000;  // the Corsair radar's "Fish Node Scan Range 1500 m"
    double ground_tracking_interval_s = 1.0;
    bool send_current_fishing_grounds = false;  // PlayerInfo CurrentFishingGrounds = [] on leaving one
    // Each ground in range is an AFishingGround actor open on the client, and PlayerInfo CurrentFishingGrounds
    // names the ones the player stands in -- what the client's IsWithinFishingGround / IsWithinActiveFishingGround
    // read for the chum's and the cast's requirements. Range matches BP_FishingGroundBase_C NetCullDistance (250 m).
    bool ground_actors = true;
    double ground_actor_range_cm = 25000;
    std::string ground_actor_class_salt = "/Game/Blueprints/BP_FishingGroundMed.BP_FishingGroundMed_C";
    std::string ground_actor_class_fresh =
        "/Game/Blueprints/BP_FishingGroundFreshwaterMed.BP_FishingGroundFreshwaterMed_C";
    double chum_duration_s = 3600;
    // < 0: use each area's retail CacheDB RespawnTime (300 s salt / 150 s fresh); 0: never respawn; > 0: override.
    double ground_respawn_s = -1;
    int max_fish_hooked = 200;            // BP_FishingGround{Med,FreshwaterMed}_C MaxFishHookedCount; 0: unlimited
    double hook_first_roll_s = 6.0;
    double hook_roll_interval_s = 3.0;
    double hook_chance_scale = 1.0;       // times the lure's Hook_Rate per roll
    double cast_cancel_move_cm = 100;     // INFERRED: the CancelOnMove branch's distance ("distance" only)
    // What ends a cast still waiting for a bite when the player moves. "moving": retail's CancelOnMove
    // branch, IsMoving(GetOwner()) -- a step with input, on land or on a deck (retail's first step, ~9 cm,
    // ended the cast 0.1 s later, aoc_tank_sports_fishing_20260203_234713 pkt23361); "distance": the old rule,
    // cast_cancel_move_cm from where the cast was made, which a deck never moves.
    std::string cast_cancel_on = "moving";
    double cast_cancel_move_grace_s = 0.5;  // a step this soon after the press is the cast's own (fishing.json's)
    // INFERRED: the sport cast pressed again while it waits is a fresh cast (its one montage variant, a new
    // DefaultGroup use replacing the old, as retail's pkt19666 and pkt1793 replace theirs); off: refused.
    bool recast_replaces = true;
    // INFERRED: Cast Fishing Pole and the sport cast are one DefaultGroup use at a time. The AFK cast pressed
    // during a sport cast's wait replaces it (a fish on the line refuses it); the sport cast is refused while
    // Cast Fishing Pole runs (its only montage variant needs Fishing_Buff == 0). Off: both run side by side.
    bool exclusive_with_afk = true;
    // What taking the gear off does to a sport session at once: "rod_and_lure" (the rod or the lure leaving
    // slot 35 / 74 ends a cast and lets a hooked fish escape), "rod" (the lure's leaving waits for the next
    // hook roll), "off" (only the hook roll looks). Retail's Durability_Cancel reads the rod's slot; no branch
    // reads the lure (INFERRED either way).
    std::string end_on_unequip = "rod_and_lure";
    // EActionBarType::Fishing (19), slots 0-4: the five counters (Pull Right, Pull Left, Rapid Reel, Slow Reel,
    // Ease Line) the "Sport Fishing - Ability 1-5" keys press. Off: none goes out, not even the ones a hook stored.
    bool fishing_bar = true;
    // When bank 19 gets them. "hook": retail's HookFish (protocol-ref) fills the bank at the bite, and the character
    // keeps it -- into the stored bar, so every later full bar carries them. Retail's full bars of players who had
    // fished hold the five, and those of players with none on the bar hold no bank 19 at all (docs/sport-fishing.md
    // 9 and 12). "every_bar": the old way, added to every full bar and sent at a connection's first cast, never
    // stored -- every character's every full bar holds the five, a fresh one's too (Round 11, reports 17 and 20).
    std::string fishing_bar_at = "hook";
    bool no_bite_callout = false;         // retail's 120 s with no bite was never captured
    std::string tick_source = "server";   // "server": 0.5 s ticks on our clock; "client_requests": answer 22s
    std::string problem_weights = "observed";  // "observed": retail's frequencies; "uniform"
    double repeat_weight_factor = 0.5;    // the weight of repeating the last problem
    std::string root_motion = "velocity_table";  // "velocity_table": the fish moves; "in_place": it does not
    double movement_hz = 15;
    bool send_idle_movement = false;
    bool execute = true;                  // the critical catch
    double execute_threshold = 0.075;
    int execute_after_turns = 2;
    std::string execute_flight = "teleport";  // "teleport" (the arc of retail's keyframes is not built)
    int escape_strain_limit = 30;
    bool fight_timer = true;              // TEMP_FISH_FightTimer by size, then the fish escapes
    bool debug_timer_despawn = true;      // 30 s without a problem: the fish despawns
    // INFERRED: farther from the fish than where it surfaced plus this, it escapes. Retail's line never parted
    // and its fish were up to 70 m from the fisher; 5000 ended most fights a fisher answered right.
    double max_line_cm = 30000;
    // INFERRED (#1875): deepest a hooked fish may dive below where it surfaced. One retail Dive drops 403 cm/s for
    // 3 s (1209 cm); without a floor below surface_z, consecutive Dives with the 3.07 s gap sank fish 25-50+ m into
    // deep ocean water where they became unfishable. 0 disables the depth clamp.
    double max_dive_depth_cm = 1250;
    // INFERRED (#1875, #1912): 2D distance from the fisher at which the next decision forces FISHING_Fish_Breach so
    // the fish swims back before crossing the counters' 80 m client range (design/ability-targeting.json
    // valid_distance 8000; retail's 13 captures drifted up to ~70 m). At 68 m, any properly answered Run stays
    // inside 80 m 3D (~78.6 m max at max_dive_depth_cm), while a missed/unanswered Run past ~60 m can still escape
    // as on retail without inflating Breach (Rapid Reel) frequency. 0 disables distance-forced Breach.
    double breach_return_distance_cm = 6800;
    // INFERRED (optional): maximum FISHING_Fish_Run (swim-away) moves allowed without a reel/attack move (Dive or
    // Breach) in between. 0 (retail default) disables the cap so observed retail problem weights (~24% Run) hold.
    int max_runs_without_reel = 0;
    bool encounter_ending_callout = false;
    bool passive_strain_confirmation = false;
    bool keep_lure = true;                // U < keep_per_level x Fishing level recovers the lure
    double critical_keep_lure_mult = 4.0; // multiplier on lure recovery chance for critical catches (resulting chance clamped to [0, 1])
    bool lure_kept_callout = true;
    double rod_durability_loss = 10;
    std::string crate_roll = "correlated";  // "correlated" or "independent"
    double crate_weight_noise = 0.12;
    double corpse_lifetime_s = 120;
    double corpse_close_after_take_ms = 30;
    // INFERRED: a caught fish's corpse farther than this from the fisher (2D) is laid 2.6 m from them, where a
    // Breach's swim back leaves a fish; retail's ten lay 1.5-20.6 m off and were all taken. 0: never.
    double corpse_bring_in_cm = 2000;
    bool clear_npc_attackers_on_escape = true;
    std::map<std::string, std::vector<double>> info_ranges{{"Small", {1, 10}}, {"Medium", {10, 20}},
                                                           {"Large", {20, 30}}};
    bool gm_commands = true;
    // This server's own, beside the spec's:
    bool fish_lawless_buff = true;        // retail's open-sea fish carried Lawless_Buff in its open
    bool fish_to_watchers = true;         // the players watching a fisher are shown the hooked fish (#1775)
    bool player_in_combat = true;         // the fisher shows in combat from the first landed tick
    bool crate_custom_data = true;        // the crate carries FishLength (6) and FishWeight (7)
    double sale_reach_cm = 1000;          // a crate sale's reach, as the trader's

    bool velocity_table() const { return root_motion != "in_place"; }
    bool client_ticks() const { return tick_source == "client_requests"; }
    bool tracking_on() const { return ground_tracking != "off"; }
    bool fishing_bar_on_hook() const { return fishing_bar_at != "every_bar"; }
    double radius_for(SportWater water) const {
        return water == SportWater::Fresh ? ground_radius_fresh_cm : ground_radius_salt_cm;
    }
    double respawn_for(SportWater water, double area_respawn_s = 0.0) const {
        if (ground_respawn_s == 0.0) return 0.0;
        if (ground_respawn_s > 0.0) return ground_respawn_s;
        if (area_respawn_s > 0.0) return area_respawn_s;
        return water == SportWater::Fresh ? 150.0 : 300.0;
    }

    static SportFishingSettings from_json(const nlohmann::json& d, std::vector<std::string>* warnings = nullptr) {
        SportFishingSettings s;
        const auto warn = [&](const std::string& key, const char* kind) {
            if (warnings) warnings->push_back(key + " is not " + kind + "; its default stays");
        };
        const auto flag = [&](const char* key, bool& into) {
            const auto it = d.find(key);
            if (it == d.end()) return;
            if (it->is_boolean()) into = it->get<bool>(); else warn(key, "true or false");
        };
        const auto number = [&](const char* key, double& into) {
            const auto it = d.find(key);
            if (it == d.end()) return;
            if (it->is_number()) into = it->get<double>(); else warn(key, "a number");
        };
        const auto whole = [&](const char* key, int& into) {
            const auto it = d.find(key);
            if (it == d.end()) return;
            if (it->is_number_integer()) into = it->get<int>(); else warn(key, "a whole number");
        };
        const auto word = [&](const char* key, std::string& into, std::initializer_list<const char*> allowed) {
            const auto it = d.find(key);
            if (it == d.end()) return;
            if (!it->is_string()) return warn(key, "a word");
            const auto value = it->get<std::string>();
            for (const auto* one : allowed)
                if (value == one) { into = value; return; }
            std::string list;
            for (const auto* one : allowed) list += (list.empty() ? "" : " or ") + std::string(one);
            if (warnings) warnings->push_back(std::string(key) + " is " + list + ", not \"" + value + "\"; its default stays");
        };
        flag("enabled", s.enabled);
        flag("saltwater", s.saltwater);
        flag("freshwater", s.freshwater);
        flag("inferred_grounds", s.inferred_grounds);
        flag("grant_records_to_load", s.grant_records_to_load);
        flag("counters_known", s.counters_known);
        flag("require_chum", s.require_chum);
        const bool has_legacy_radius = d.contains("ground_radius_cm");
        number("ground_radius_cm", s.ground_radius_cm);
        number("ground_radius_salt_cm", s.ground_radius_salt_cm);
        number("ground_radius_fresh_cm", s.ground_radius_fresh_cm);
        if (has_legacy_radius) {
            if (!d.contains("ground_radius_salt_cm")) s.ground_radius_salt_cm = s.ground_radius_cm;
            if (!d.contains("ground_radius_fresh_cm")) s.ground_radius_fresh_cm = s.ground_radius_cm;
        }
        word("ground_tracking", s.ground_tracking, {"range", "off"});
        number("ground_tracking_range_cm", s.ground_tracking_range_cm);
        number("ground_tracking_interval_s", s.ground_tracking_interval_s);
        flag("send_current_fishing_grounds", s.send_current_fishing_grounds);
        flag("ground_actors", s.ground_actors);
        number("ground_actor_range_cm", s.ground_actor_range_cm);
        const auto class_path = [&](const char* key, std::string& into) {
            const auto it = d.find(key);
            if (it == d.end()) return;
            const auto value = it->is_string() ? it->get<std::string>() : std::string{};
            const auto dot = value.rfind('.');
            if (value.rfind("/Game/", 0) == 0 && dot != std::string::npos && dot + 3 < value.size() &&
                value.compare(value.size() - 2, 2, "_C") == 0)
                into = value;
            else
                warn(key, "a class path /Game/<package>.<Class>_C");
        };
        class_path("ground_actor_class_salt", s.ground_actor_class_salt);
        class_path("ground_actor_class_fresh", s.ground_actor_class_fresh);
        number("chum_duration_s", s.chum_duration_s);
        number("ground_respawn_s", s.ground_respawn_s);
        whole("max_fish_hooked", s.max_fish_hooked);
        number("hook_first_roll_s", s.hook_first_roll_s);
        number("hook_roll_interval_s", s.hook_roll_interval_s);
        number("hook_chance_scale", s.hook_chance_scale);
        number("cast_cancel_move_cm", s.cast_cancel_move_cm);
        word("cast_cancel_on", s.cast_cancel_on, {"moving", "distance"});
        number("cast_cancel_move_grace_s", s.cast_cancel_move_grace_s);
        flag("recast_replaces", s.recast_replaces);
        flag("exclusive_with_afk", s.exclusive_with_afk);
        word("end_on_unequip", s.end_on_unequip, {"rod_and_lure", "rod", "off"});
        flag("fishing_bar", s.fishing_bar);
        word("fishing_bar_at", s.fishing_bar_at, {"hook", "every_bar"});
        flag("no_bite_callout", s.no_bite_callout);
        word("tick_source", s.tick_source, {"server", "client_requests"});
        word("problem_weights", s.problem_weights, {"observed", "uniform"});
        number("repeat_weight_factor", s.repeat_weight_factor);
        word("root_motion", s.root_motion, {"velocity_table", "in_place"});
        number("movement_hz", s.movement_hz);
        flag("send_idle_movement", s.send_idle_movement);
        flag("execute", s.execute);
        number("execute_threshold", s.execute_threshold);
        whole("execute_after_turns", s.execute_after_turns);
        word("execute_flight", s.execute_flight, {"teleport"});
        whole("escape_strain_limit", s.escape_strain_limit);
        flag("fight_timer", s.fight_timer);
        flag("debug_timer_despawn", s.debug_timer_despawn);
        number("max_line_cm", s.max_line_cm);
        number("max_dive_depth_cm", s.max_dive_depth_cm);
        number("breach_return_distance_cm", s.breach_return_distance_cm);
        whole("max_runs_without_reel", s.max_runs_without_reel);
        flag("encounter_ending_callout", s.encounter_ending_callout);
        flag("passive_strain_confirmation", s.passive_strain_confirmation);
        flag("keep_lure", s.keep_lure);
        if (const auto it = d.find("critical_keep_lure_mult"); it != d.end()) {
            if (!it->is_number()) {
                warn("critical_keep_lure_mult", "a number");
            } else {
                const double value = it->get<double>();
                if (!std::isfinite(value)) {
                    warn("critical_keep_lure_mult", "a finite number >= 1.0");
                } else if (value < 1.0) {
                    if (warnings) warnings->push_back("critical_keep_lure_mult is below 1.0; clamped to 1.0");
                    s.critical_keep_lure_mult = 1.0;
                } else {
                    s.critical_keep_lure_mult = value;
                }
            }
        }
        flag("lure_kept_callout", s.lure_kept_callout);
        number("rod_durability_loss", s.rod_durability_loss);
        word("crate_roll", s.crate_roll, {"correlated", "independent"});
        number("crate_weight_noise", s.crate_weight_noise);
        number("corpse_lifetime_s", s.corpse_lifetime_s);
        number("corpse_close_after_take_ms", s.corpse_close_after_take_ms);
        number("corpse_bring_in_cm", s.corpse_bring_in_cm);
        flag("clear_npc_attackers_on_escape", s.clear_npc_attackers_on_escape);
        if (const auto it = d.find("info_ranges"); it != d.end()) {
            if (!it->is_object()) {
                warn("info_ranges", "an object of [min, max] by size");
            } else {
                for (const auto& [size, range] : it->items()) {
                    if (!range.is_array() || range.size() != 2 || !range[0].is_number() || !range[1].is_number() ||
                        range[1].get<double>() < range[0].get<double>()) {
                        warn("info_ranges." + size, "[min, max]");
                        continue;
                    }
                    s.info_ranges[size] = {range[0].get<double>(), range[1].get<double>()};
                }
            }
        }
        flag("gm_commands", s.gm_commands);
        flag("fish_lawless_buff", s.fish_lawless_buff);
        flag("fish_to_watchers", s.fish_to_watchers);
        flag("player_in_combat", s.player_in_combat);
        flag("crate_custom_data", s.crate_custom_data);
        number("sale_reach_cm", s.sale_reach_cm);
        // Bounds the rest of the code counts on.
        if (!(s.movement_hz > 0 && s.movement_hz <= 60)) s.movement_hz = 15;
        if (!(s.hook_roll_interval_s > 0)) s.hook_roll_interval_s = 3.0;
        if (s.escape_strain_limit < 1) s.escape_strain_limit = 30;
        if (s.execute_after_turns < 0) s.execute_after_turns = 2;
        if (!(s.ground_radius_cm > 0)) s.ground_radius_cm = 5000;
        if (!(s.ground_radius_salt_cm > 0)) s.ground_radius_salt_cm = 5000;
        if (!(s.ground_radius_fresh_cm > 0)) s.ground_radius_fresh_cm = 4000;
        if (!(s.ground_tracking_interval_s > 0)) s.ground_tracking_interval_s = 1.0;
        if (!(s.ground_actor_range_cm >= std::max(s.ground_radius_salt_cm, s.ground_radius_fresh_cm)))
            s.ground_actor_range_cm = 25000;
        if (s.max_fish_hooked < 0) s.max_fish_hooked = 200;
        if (!(s.cast_cancel_move_grace_s >= 0)) s.cast_cancel_move_grace_s = 0.5;
        if (!(s.max_dive_depth_cm >= 0)) s.max_dive_depth_cm = 1250;
        if (!(s.breach_return_distance_cm >= 0)) s.breach_return_distance_cm = 6800;
        if (s.max_runs_without_reel < 0) s.max_runs_without_reel = 0;
        return s;
    }
    static SportFishingSettings load(const std::filesystem::path& path, std::vector<std::string>* warnings = nullptr,
                                     bool* missing = nullptr) {
        std::ifstream input(path);
        if (missing) *missing = !input;
        if (!input) return {};
        return from_json(nlohmann::json::parse(input), warnings);
    }
    std::array<double, 2> info_range(const std::string& size, const std::array<double, 2>& fallback) const {
        const auto it = info_ranges.find(size);
        if (it == info_ranges.end() || it->second.size() != 2) return fallback;
        return {it->second[0], it->second[1]};
    }
};

}  // namespace aoc::world::fishing
