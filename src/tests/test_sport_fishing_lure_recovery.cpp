// Standalone unit tests for sport fishing lure recovery rules, configuration,
// and atomic EquipmentService::restore_equipped storage transitions.
// Requires no retail design/ files, no external fixtures, and no PostgreSQL.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "items/equipment_service.h"
#include "items/inventory_ledger.h"
#include "world/fishing/sport_rules.h"
#include "world/fishing/sport_settings.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef AOC_REPO_ROOT
#define AOC_REPO_ROOT "."
#endif

using namespace aoc::items;
using namespace aoc::world::fishing;

namespace {

bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

struct CountingRepo final : public IInventoryRepository {
    std::optional<InventorySnapshot> state;
    size_t saves = 0;
    size_t fail_on = 0;

    std::optional<InventorySnapshot> load(const std::string& owner) const override {
        return state && state->owner_id == owner ? state : std::nullopt;
    }
    void save(const InventorySnapshot& snapshot) override {
        ++saves;
        if (fail_on && saves == fail_on) throw std::runtime_error("simulated DB save failure");
        state = snapshot;
    }
};

template <class Fn>
bool throws_invalid(Fn&& fn) {
    try {
        fn();
        return false;
    } catch (const std::invalid_argument&) {
        return true;
    }
}

template <class Fn>
bool throws_runtime(Fn&& fn) {
    try {
        fn();
        return false;
    } catch (const std::runtime_error&) {
        return true;
    }
}

}  // namespace

int main() {
    // ---- 1. Pure probability & outcome rules ------------------------------------------------
    assert(near(sport_keep_lure_chance(38, 0.001, 1.0), 0.038, 1e-12));
    assert(near(sport_keep_lure_chance(38, 0.001, 4.0), 0.152, 1e-12));
    assert(sport_keep_lure(38, 0.001, 0.037) && !sport_keep_lure(38, 0.001, 0.039));
    assert(sport_keep_lure(38, 0.001, 0.151, 4.0) && !sport_keep_lure(38, 0.001, 0.153, 4.0));
    assert(sport_keep_lure_chance(0, 0.001, 1.0) == 0.0 && !sport_keep_lure(0, 0.001, 0.0, 1.0));
    assert(sport_keep_lure_chance(0, 0.001, 4.0) == 0.0 && !sport_keep_lure(0, 0.001, 0.0, 4.0));
    assert(sport_keep_lure_chance(-10, 0.001, 4.0) == 0.0 && !sport_keep_lure(-10, 0.001, 0.0, 4.0));
    // Capped at 100% when level * keep_per_level * multiplier > 1.0.
    assert(sport_keep_lure_chance(300, 0.001, 4.0) == 1.0);
    assert(sport_keep_lure(300, 0.001, 0.999999, 4.0) && !sport_keep_lure(300, 0.001, 1.0, 4.0));
    assert(sport_keep_lure_chance(1500, 0.001, 1.0) == 1.0);
    // Non-positive or NaN inputs safely yield 0.0.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    assert(sport_keep_lure_chance(38, 0.0, 4.0) == 0.0);
    assert(sport_keep_lure_chance(38, -0.001, 4.0) == 0.0);
    assert(sport_keep_lure_chance(38, 0.001, 0.0) == 0.0);
    assert(sport_keep_lure_chance(38, 0.001, -2.0) == 0.0);
    assert(sport_keep_lure_chance(38, nan, 4.0) == 0.0);
    assert(sport_keep_lure_chance(38, 0.001, nan) == 0.0);
    assert(sport_keep_lure_chance(0, 0.001, inf) == 0.0);
    assert(sport_keep_lure_chance(38, 0.001, inf) == 1.0);

    // Outcome multiplier matrix.
    assert(sport_lure_recovery_multiplier(SportLureOutcome::NormalCatch, true, 4.0) == 1.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::Escape, true, 4.0) == 1.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::CriticalCatch, true, 4.0) == 4.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::CriticalCatch, true, 1.0) == 1.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::CriticalCatch, true, 0.5) == 1.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::CriticalCatch, true, nan) == 1.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::CriticalCatch, true, inf) == 1.0);
    assert(sport_lure_recovery_multiplier(SportLureOutcome::Forfeit, true, 4.0) == 0.0);
    for (const auto outcome : {SportLureOutcome::NormalCatch, SportLureOutcome::CriticalCatch,
                               SportLureOutcome::Escape, SportLureOutcome::Forfeit}) {
        assert(sport_lure_recovery_multiplier(outcome, false, 4.0) == 0.0);
    }

    // Monte Carlo check at Fishing level 38: base 3.8% vs critical 15.2% (4x), plus 0% and 100% bounds.
    {
        std::mt19937_64 rng(20261218);
        std::uniform_real_distribution<double> u(0.0, 1.0);
        constexpr int kDraws = 100000;
        int kept_base = 0, kept_crit = 0, kept_zero = 0, kept_capped = 0;
        for (int i = 0; i < kDraws; ++i) {
            if (sport_keep_lure(38, 0.001, u(rng), 1.0)) ++kept_base;
            if (sport_keep_lure(38, 0.001, u(rng), 4.0)) ++kept_crit;
            if (sport_keep_lure(0, 0.001, u(rng), 4.0)) ++kept_zero;
            if (sport_keep_lure(300, 0.001, u(rng), 4.0)) ++kept_capped;
        }
        assert(near(kept_base / double(kDraws), 0.038, 0.005));
        assert(near(kept_crit / double(kDraws), 0.152, 0.005));
        assert(kept_zero == 0);
        assert(kept_capped == kDraws);
    }

    // ---- 2. Configuration loading & validation (config/sport-fishing.json) -----------------
    {
        std::vector<std::string> warnings;
        bool missing = true;
        const auto settings =
            SportFishingSettings::load(std::string(AOC_REPO_ROOT) + "/config/sport-fishing.json", &warnings, &missing);
        assert(!missing && warnings.empty());
        assert(settings.keep_lure && settings.critical_keep_lure_mult == 4.0);
        assert(SportFishingSettings{}.critical_keep_lure_mult == 4.0);

        // Absent key preserves default 4.0.
        std::vector<std::string> said;
        assert(SportFishingSettings::from_json(nlohmann::json::object(), &said).critical_keep_lure_mult == 4.0 &&
               said.empty());
        // Valid custom values accepted.
        assert(SportFishingSettings::from_json(nlohmann::json{{"critical_keep_lure_mult", 1.0}}, &said)
                   .critical_keep_lure_mult == 1.0 &&
               said.empty());
        assert(SportFishingSettings::from_json(nlohmann::json{{"critical_keep_lure_mult", 2.5}}, &said)
                   .critical_keep_lure_mult == 2.5 &&
               said.empty());
        // Values below 1.0 clamp to 1.0 (base chance) with a warning so disabling the bonus via 0/0.5 works safely.
        for (const double bad_val : {0.99, 0.0, -4.0}) {
            std::vector<std::string> low_warn;
            assert(SportFishingSettings::from_json(nlohmann::json{{"critical_keep_lure_mult", bad_val}}, &low_warn)
                       .critical_keep_lure_mult == 1.0 &&
                   low_warn.size() == 1);
        }
        // Wrong JSON type emits warning and preserves default 4.0.
        const auto typed = SportFishingSettings::from_json(nlohmann::json{{"critical_keep_lure_mult", "4x"}}, &said);
        assert(typed.critical_keep_lure_mult == 4.0 && said.size() == 1);
    }

    // ---- 3. Atomic EquipmentService::restore_equipped transitions --------------------------
    {
        constexpr uint64_t kLureA = 0x5429e8f1c0de0001ULL;
        constexpr uint64_t kLureB = 0x5429e8f1c0de0002ULL;
        constexpr uint64_t kCrate = 0x5429e8f1c0de0003ULL;
        constexpr uint64_t kFiller = 0x5429e8f1c0de0004ULL;
        constexpr uint64_t kBag = 0x5429e8f1c0de0005ULL;
        constexpr uint64_t kTwoHander = 0x5429e8f1c0de0006ULL;
        constexpr uint64_t kShield = 0x5429e8f1c0de0007ULL;
        const auto lure_slot = EquipSlot::FishingLure;

        StartingEquipmentCatalog equipment({{"Tank", {{EquipSlot::Chest, {kFiller, 0}}}}});
        equipment.allow({kLureA, 0}, lure_slot);
        equipment.allow({kLureB, 0}, lure_slot);
        equipment.allow({kCrate, 0}, EquipSlot::CargoHold);
        equipment.allow({kBag, 0}, EquipSlot::ResourceBag);
        equipment.allow({kTwoHander, 0}, EquipSlot::Primary);
        equipment.allow({kShield, 0}, EquipSlot::Secondary);
        equipment.allow_item({kFiller, 0});

        const auto definitions = ItemDefinitionCatalog::from_json(nlohmann::json{
            {"items", nlohmann::json::array({
                          nlohmann::json{{"item_id", "0x5429e8f1c0de0001"},
                                         {"name", "Lure_A"},
                                         {"display_name", "Bucktail Jig"},
                                         {"default_quality", 1},
                                         {"level", 1},
                                         {"max_stack_size", 100},
                                         {"rarity_min", 0},
                                         {"rarity_max", 5},
                                         {"stats", nlohmann::json::array()},
                                         {"equip_slots", nlohmann::json::array({74})},
                                         {"item_type_tags", nlohmann::json::array()}},
                          nlohmann::json{{"item_id", "0x5429e8f1c0de0002"},
                                         {"name", "Lure_B"},
                                         {"display_name", "Spoon Lure"},
                                         {"default_quality", 1},
                                         {"level", 1},
                                         {"max_stack_size", 100},
                                         {"rarity_min", 0},
                                         {"rarity_max", 5},
                                         {"stats", nlohmann::json::array()},
                                         {"equip_slots", nlohmann::json::array({74})},
                                         {"item_type_tags", nlohmann::json::array()}},
                          nlohmann::json{{"item_id", "0x5429e8f1c0de0003"},
                                         {"name", "Crate_Fish"},
                                         {"display_name", "Fish Crate"},
                                         {"default_quality", 1},
                                         {"level", 1},
                                         {"max_stack_size", 1},
                                         {"rarity_min", 0},
                                         {"rarity_max", 5},
                                         {"stats", nlohmann::json::array()},
                                         {"equip_slots", nlohmann::json::array({53})},
                                         {"item_type_tags", nlohmann::json::array()}},
                          nlohmann::json{{"item_id", "0x5429e8f1c0de0004"},
                                         {"name", "Filler_Item"},
                                         {"display_name", "Filler"},
                                         {"default_quality", 1},
                                         {"level", 1},
                                         {"max_stack_size", 1},
                                         {"rarity_min", 0},
                                         {"rarity_max", 5},
                                         {"stats", nlohmann::json::array()},
                                         {"equip_slots", nlohmann::json::array({2})},
                                         {"item_type_tags", nlohmann::json::array()}},
                          nlohmann::json{{"item_id", "0x5429e8f1c0de0006"},
                                         {"name", "Greatsword_Test"},
                                         {"display_name", "Test Greatsword"},
                                         {"default_quality", 1},
                                         {"level", 1},
                                         {"max_stack_size", 1},
                                         {"rarity_min", 0},
                                         {"rarity_max", 5},
                                         {"stats", nlohmann::json::array()},
                                         {"equip_slots", nlohmann::json::array({15, 16})},
                                         {"item_type_tags", nlohmann::json::array()}},
                          nlohmann::json{{"item_id", "0x5429e8f1c0de0007"},
                                         {"name", "Shield_Test"},
                                         {"display_name", "Test Shield"},
                                         {"default_quality", 1},
                                         {"level", 1},
                                         {"max_stack_size", 1},
                                         {"rarity_min", 0},
                                         {"rarity_max", 5},
                                         {"stats", nlohmann::json::array()},
                                         {"equip_slots", nlohmann::json::array({16})},
                                         {"item_type_tags", nlohmann::json::array()}},
                      })}});

        uint64_t id_seq = 0;
        const auto next_id = [&]() -> std::string {
            std::ostringstream out;
            out << std::hex << std::setfill('0') << std::setw(32) << (0x7c0de00000000000ULL + ++id_seq);
            return out.str();
        };
        const auto make_item = [&](uint64_t item_id, uint32_t qty) {
            return ItemInstance{next_id(), {item_id, 0}, ItemCreationState{1, 100.0f, 639057593549430000ULL}, qty};
        };

        CountingRepo repo;
        const EquipmentService service(equipment, definitions, repo);

        auto base_snapshot = [&](uint32_t cap = 4) {
            InventorySnapshot snap;
            snap.owner_id = "fisher";
            snap.class_name = "Tank";
            snap.backpack_capacity = cap;
            snap.starting_equipment_granted = true;
            return snap;
        };

        // Case 1: before.quantity > 1 (5 -> take 1 -> 4 -> restore 1 -> 5 in place).
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 5);
            snap.equipment.emplace(lure_slot, before);
            repo.state = snap;
            repo.saves = 0;

            const auto after_take = service.take_equipped("fisher", "Tank", 4, lure_slot, before.id, 1);
            assert(repo.saves == 1 && after_take.equipment.at(lure_slot).quantity == 4);

            bool minted = false;
            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, [&] {
                minted = true;
                return next_id();
            });
            assert(!minted && repo.saves == 2);
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::IncrementedSlot);
            assert(res.in_place);
            assert(res.inventory.equipment.at(lure_slot).id == before.id);
            assert(res.inventory.equipment.at(lure_slot).quantity == 5);
            require_unique_instances(res.inventory);
            const auto moves = movements(res.before, res.inventory);
            assert(moves.size() == 1 && moves[0].instance_id == before.id && moves[0].quantity_delta == 1 &&
                   moves[0].from == "equipment:74" && moves[0].to == "equipment:74");
        }

        // Case 1b: same stack still worn, but its count changed further mid-fight -> in_place is false.
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 5);
            auto shrunk = before;
            shrunk.quantity = 2;
            snap.equipment.emplace(lure_slot, shrunk);
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, next_id);
            assert(repo.saves == 1);
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::IncrementedSlot);
            assert(!res.in_place);
            assert(res.inventory.equipment.at(lure_slot).id == before.id &&
                   res.inventory.equipment.at(lure_slot).quantity == 3);
        }

        // Case 1c: slot 74 holds a DIFFERENT instance of a compatible same lure with room -> increments in place,
        // in_place == false (client holds the other instance and must be resynced).
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 1);
            const auto other_same = make_item(kLureA, 3);
            snap.equipment.emplace(lure_slot, other_same);
            repo.state = snap;
            repo.saves = 0;

            bool minted = false;
            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, [&] {
                minted = true;
                return next_id();
            });
            assert(!minted && repo.saves == 1);
            assert(res.restored());
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::IncrementedSlot);
            assert(!res.in_place);
            assert(res.inventory.equipment.at(lure_slot).id == other_same.id);
            assert(res.inventory.equipment.at(lure_slot).quantity == 4);
            require_unique_instances(res.inventory);
        }

        // Case 2a: before.quantity == 1 (last lure taken -> slot 74 empty -> restored under original id).
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 1);
            snap.equipment.emplace(lure_slot, before);
            repo.state = snap;
            repo.saves = 0;

            const auto after_take = service.take_equipped("fisher", "Tank", 4, lure_slot, before.id, 1);
            assert(repo.saves == 1 && !after_take.equipment.contains(lure_slot));

            bool minted = false;
            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, [&] {
                minted = true;
                return next_id();
            });
            assert(!minted && repo.saves == 2);
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::ReplacedSlot);
            assert(res.in_place);
            assert(res.inventory.equipment.at(lure_slot) == before);
            require_unique_instances(res.inventory);
        }

        // Case 2b: before.quantity > 1, player moved remaining stack to backpack -> slot 74 empty -> mints fresh id!
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 5);
            auto moved = before;
            moved.quantity = 4;
            snap.backpack.emplace(0, moved);  // slot 74 is empty; original id lives in backpack!
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, next_id);
            assert(repo.saves == 1);
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::MintedInSlot);
            assert(!res.in_place);
            assert(res.inventory.equipment.at(lure_slot).id != before.id);
            assert(res.inventory.equipment.at(lure_slot).quantity == 1);
            assert(res.inventory.equipment.at(lure_slot).variant == before.variant);
            assert(res.inventory.backpack.at(0).id == before.id && res.inventory.backpack.at(0).quantity == 4);
            require_unique_instances(res.inventory);
        }

        // Case 3a: slot 74 holds a DIFFERENT lure -> NotRestored, zero saves, no backpack fallback.
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 5);
            auto moved = before;
            moved.quantity = 4;
            const auto other = make_item(kLureB, 3);
            snap.equipment.emplace(lure_slot, other);
            snap.backpack.emplace(1, moved);
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, next_id);
            assert(repo.saves == 0);
            assert(!res.restored());
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::NotRestored);
            assert(!res.in_place);
            assert(res.inventory == snap && *repo.state == snap);
        }

        // Case 3b: slot 74 holds the same item_id but incompatible variation -> NotRestored, zero saves.
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 1);
            auto diff_variant = make_item(kLureA, 3);
            diff_variant.variant.variation_id = 2;
            snap.equipment.emplace(lure_slot, diff_variant);
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, next_id);
            assert(repo.saves == 0);
            assert(!res.restored());
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::NotRestored);
            assert(!res.in_place);
            assert(res.inventory == snap && *repo.state == snap);
        }

        // Case 3c: compatible stack in slot 74 is already at max_stack_size (100) -> NotRestored, zero saves.
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 100);
            snap.equipment.emplace(lure_slot, before);
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, next_id);
            assert(repo.saves == 0);
            assert(!res.restored());
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::NotRestored);
            assert(!res.in_place);
            assert(res.inventory == snap && *repo.state == snap);
        }

        // Case 4a: CargoHold occupied by another crate -> NotRestored, zero saves.
        {
            auto snap = base_snapshot();
            const auto taken_crate = make_item(kCrate, 1);
            snap.equipment.emplace(EquipSlot::CargoHold, make_item(kCrate, 1));
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, EquipSlot::CargoHold, taken_crate, 1, next_id);
            assert(repo.saves == 0);
            assert(!res.restored());
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::NotRestored);
            assert(res.inventory == snap && *repo.state == snap);
        }

        // Case 4b: Empty off-hand slot blocked by a worn two-hander -> NotRestored, zero saves.
        {
            auto snap = base_snapshot();
            const auto greatsword = make_item(kTwoHander, 1);
            const auto taken_shield = make_item(kShield, 1);
            snap.equipment.emplace(EquipSlot::Primary, greatsword);
            repo.state = snap;
            repo.saves = 0;

            const auto res = service.restore_equipped("fisher", "Tank", 4, EquipSlot::Secondary, taken_shield, 1, next_id);
            assert(repo.saves == 0);
            assert(!res.restored());
            assert(res.placement == EquipmentService::RestoreEquippedResult::Placement::NotRestored);
            assert(!res.in_place);
            assert(res.inventory == snap && *repo.state == snap);
        }

        // Case 5: Invalid arguments fail before any save.
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 5);
            snap.equipment.emplace(lure_slot, before);
            repo.state = snap;
            repo.saves = 0;

            assert(throws_invalid([&] { (void)service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 0, next_id); }));
            assert(throws_invalid([&] { (void)service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 6, next_id); }));
            assert(throws_invalid([&] {
                (void)service.restore_equipped("fisher", "Tank", 4, EquipSlot::ResourceBag, before, 1, next_id);
            }));
            // Missing creation state on empty slot refused before save.
            auto bare = make_item(kLureA, 1);
            bare.creation.reset();
            snap.equipment.clear();
            repo.state = snap;
            assert(throws_invalid([&] { (void)service.restore_equipped("fisher", "Tank", 4, lure_slot, bare, 1, next_id); }));
            // Missing new_id when minting is required refused before save.
            assert(throws_invalid([&] { (void)service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1); }));
            assert(repo.saves == 0);
        }

        // Case 6: Repository save failure propagates and leaves stored state unchanged.
        {
            auto snap = base_snapshot();
            const auto before = make_item(kLureA, 5);
            auto after_take = before;
            after_take.quantity = 4;
            snap.equipment.emplace(lure_slot, after_take);
            repo.state = snap;
            repo.saves = 0;
            repo.fail_on = 1;

            assert(throws_runtime([&] { (void)service.restore_equipped("fisher", "Tank", 4, lure_slot, before, 1, next_id); }));
            assert(repo.saves == 1 && repo.state->equipment.at(lure_slot).quantity == 4);
            repo.fail_on = 0;
        }
    }

    std::printf("sport fishing lure recovery: 3.8%% base / 15.2%% critical (4x), config bounds, atomic restore\n");
    return 0;
}
