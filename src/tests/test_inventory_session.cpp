// InventorySession transaction staging, repository persistence, and equipment lifecycle.
#include "items/inventory_session.h"
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#undef NDEBUG
#include <cassert>

using namespace aoc::items;

struct FakeInventoryRepository final : public IInventoryRepository {
    std::optional<InventorySnapshot> state;
    size_t save_count = 0;
    bool throw_on_save = false;

    std::optional<InventorySnapshot> load(const std::string& owner) const override {
        if (state && state->owner_id == owner) {
            return state;
        }
        return std::nullopt;
    }

    void save(const InventorySnapshot& snapshot) override {
        if (throw_on_save) {
            throw std::runtime_error("Simulated repository save failure");
        }
        ++save_count;
        state = snapshot;
    }
};

int main() {
    std::map<std::string, std::vector<StartingItem>> starter_records{
        {"Fighter", {
            StartingItem{EquipSlot::Chest, ItemVariant{0x1001, 0}},
            StartingItem{EquipSlot::Hands, ItemVariant{0x1002, 0}},
            StartingItem{EquipSlot::Legs,  ItemVariant{0x1003, 0}},
            StartingItem{EquipSlot::ResourceBag, ItemVariant{0x1004, 0}}
        }}
    };
    StartingEquipmentCatalog catalog(starter_records);
    catalog.allow(ItemVariant{0x2001, 0}, EquipSlot::Chest);
    catalog.allow(ItemVariant{0x2002, 0}, EquipSlot::Hands);
    catalog.allow(ItemVariant{0x2003, 0}, EquipSlot::ResourceBag1);
    catalog.allow_item(ItemVariant{0x3001, 0});
    catalog.allow_item(ItemVariant{0x3002, 0});
    catalog.allow_item(ItemVariant{0x3003, 0});

    uint64_t serial = 0;
    auto make_id = [&]() -> std::string {
        std::ostringstream out;
        out << std::hex << std::setfill('0') << std::setw(32) << ++serial;
        return out.str();
    };

    // Session constructor rejects invalid character identity and zero capacity.
    {
        FakeInventoryRepository repo_reject;
        bool caught_empty_owner = false;
        try {
            InventorySession session(catalog, repo_reject, "", "Fighter", 10);
        } catch (const std::invalid_argument&) {
            caught_empty_owner = true;
        }
        assert(caught_empty_owner);

        bool caught_empty_class = false;
        try {
            InventorySession session(catalog, repo_reject, "hero", "", 10);
        } catch (const std::invalid_argument&) {
            caught_empty_class = true;
        }
        assert(caught_empty_class);

        bool caught_zero_cap = false;
        try {
            InventorySession session(catalog, repo_reject, "hero", "Fighter", 0);
        } catch (const std::invalid_argument&) {
            caught_zero_cap = true;
        }
        assert(caught_zero_cap);
        assert(repo_reject.save_count == 0);
    }

    // Session initialization over an empty repository starts clean with zero saves.
    FakeInventoryRepository repo;
    InventorySession session(catalog, repo, "hero", "Fighter", 10);
    assert(repo.save_count == 0);
    const auto snap0 = session.snapshot();
    assert(snap0.owner_id == "hero");
    assert(snap0.class_name == "Fighter");
    assert(snap0.backpack_capacity == 10);
    assert(!snap0.starting_equipment_granted);
    assert(snap0.revision == 0);
    assert(snap0.backpack.empty());
    assert(snap0.equipment.empty());
    assert(snap0.resource_bags.empty());

    // Successful grant_starting_equipment equips all starter slots, increments revision, and saves once.
    assert(session.grant_starting_equipment(make_id));
    assert(repo.save_count == 1);
    const auto snap1 = session.snapshot();
    assert(snap1.starting_equipment_granted);
    assert(snap1.revision == 1);
    assert(snap1.equipment.size() == 4);
    assert(snap1.backpack.empty());
    assert(snap1.equipment.contains(EquipSlot::Chest));
    assert(snap1.equipment.contains(EquipSlot::Hands));
    assert(snap1.equipment.contains(EquipSlot::Legs));
    assert(snap1.equipment.contains(EquipSlot::ResourceBag));
    assert(repo.state.has_value());
    assert(*repo.state == snap1);

    const auto starter_chest = snap1.equipment.at(EquipSlot::Chest);
    const auto starter_hands = snap1.equipment.at(EquipSlot::Hands);
    const auto starter_legs = snap1.equipment.at(EquipSlot::Legs);
    const auto starter_bag = snap1.equipment.at(EquipSlot::ResourceBag);
    assert(starter_chest.variant.item_id == 0x1001);
    assert(starter_hands.variant.item_id == 0x1002);
    assert(starter_legs.variant.item_id == 0x1003);
    assert(starter_bag.variant.item_id == 0x1004);
    assert(!starter_chest.creation.has_value());
    assert(!starter_hands.creation.has_value());

    // Repeating grant_starting_equipment returns false and commits no change.
    assert(!session.grant_starting_equipment(make_id));
    assert(repo.save_count == 1);
    assert(session.snapshot() == snap1);

    // An ID generator failure during grant rolls back without saving or mutating.
    {
        FakeInventoryRepository repo_fail;
        InventorySession session_fail(catalog, repo_fail, "other", "Fighter", 10);
        bool caught_id_fail = false;
        try {
            session_fail.grant_starting_equipment([]() -> std::string {
                throw std::runtime_error("ID generator error");
            });
        } catch (const std::exception&) {
            caught_id_fail = true;
        }
        assert(caught_id_fail);
        assert(repo_fail.save_count == 0);
        assert(!session_fail.snapshot().starting_equipment_granted);
        assert(session_fail.snapshot().revision == 0);
        assert(session_fail.snapshot().equipment.empty());
    }

    // grant_starting_equipment applies optional item creation policy when supplied.
    {
        FakeInventoryRepository repo_policy;
        InventorySession session_policy(catalog, repo_policy, "hero_pol", "Fighter", 10);
        auto policy = [](ItemVariant) -> std::optional<ItemCreationState> {
            return ItemCreationState{2, 75.0f, 4000};
        };
        assert(session_policy.grant_starting_equipment(make_id, policy));
        assert(repo_policy.save_count == 1);
        const auto snap_pol = session_policy.snapshot();
        assert(snap_pol.equipment.at(EquipSlot::Chest).creation.has_value());
        assert((*snap_pol.equipment.at(EquipSlot::Chest).creation == ItemCreationState{2, 75.0f, 4000}));
    }

    // Constructing a session over a populated repository restores its snapshot without saving.
    {
        InventorySession restored(catalog, repo, "hero", "Fighter", 10);
        assert(repo.save_count == 1);
        assert(restored.snapshot() == snap1);
    }

    // A repository snapshot from a mismatched owner or class is rejected on session construct.
    {
        FakeInventoryRepository bad_repo;
        bad_repo.state = snap1;
        bad_repo.state->class_name = "Mage";
        bool caught_bad_restore = false;
        try {
            InventorySession bad_session(catalog, bad_repo, "hero", "Fighter", 10);
        } catch (const std::invalid_argument&) {
            caught_bad_restore = true;
        }
        assert(caught_bad_restore);
    }

    // initialize_item validates and attaches creation state to an uninitialized item, saving once.
    const ItemCreationState chest_state{1, 100.0f, 5000};
    assert(session.initialize_item(starter_chest.id, chest_state));
    assert(repo.save_count == 2);
    const auto snap2 = session.snapshot();
    assert(snap2.revision == 2);
    assert(snap2.equipment.at(EquipSlot::Chest).creation.has_value());
    assert((*snap2.equipment.at(EquipSlot::Chest).creation == chest_state));
    assert(repo.state.has_value());
    assert(*repo.state == snap2);

    // Re-initializing an item with the same state is idempotent and saves nothing.
    assert(!session.initialize_item(starter_chest.id, chest_state));
    assert(repo.save_count == 2);
    assert(session.snapshot() == snap2);

    // Re-initializing an item with different quality or time throws and saves nothing.
    const ItemCreationState diff_state{2, 100.0f, 6000};
    bool caught_init_diff = false;
    try {
        session.initialize_item(starter_chest.id, diff_state);
    } catch (const std::invalid_argument&) {
        caught_init_diff = true;
    }
    assert(caught_init_diff);
    assert(repo.save_count == 2);
    assert(session.snapshot() == snap2);

    // Initializing an unknown item identity throws and leaves state unchanged.
    bool caught_init_unknown = false;
    try {
        session.initialize_item(make_id(), chest_state);
    } catch (const std::invalid_argument&) {
        caught_init_unknown = true;
    }
    assert(caught_init_unknown);
    assert(repo.save_count == 2);
    assert(session.snapshot() == snap2);

    // Invalid creation state parameters are rejected before mutation.
    const ItemCreationState invalid_state{1, -1.0f, 1000};
    bool caught_init_invalid = false;
    try {
        session.initialize_item(starter_hands.id, invalid_state);
    } catch (const std::invalid_argument&) {
        caught_init_invalid = true;
    }
    assert(caught_init_invalid);
    assert(repo.save_count == 2);
    assert(session.snapshot() == snap2);

    // replace_equipped on an occupied slot moves old item to first free backpack slot, equips new item, and commits once.
    const ItemInstance new_chest{make_id(), ItemVariant{0x2001, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
    const auto repl1 = session.replace_equipped(EquipSlot::Chest, new_chest);
    assert(repl1.previous.has_value());
    assert((*repl1.previous == snap2.equipment.at(EquipSlot::Chest)));
    assert(repl1.previous_backpack_slot.has_value());
    assert(*repl1.previous_backpack_slot == 0);
    assert(repo.save_count == 3);
    const auto snap3 = session.snapshot();
    assert(snap3.revision == 5);
    assert(snap3.equipment.at(EquipSlot::Chest) == new_chest);
    assert(snap3.backpack.size() == 1);
    assert(snap3.backpack.at(0) == *repl1.previous);
    assert(repo.state.has_value());
    assert(*repo.state == snap3);

    // unequip_item moves an equipped item into a specified free backpack slot.
    session.unequip_item(EquipSlot::Hands, 1, starter_hands.id);
    assert(repo.save_count == 4);
    const auto snap3_unequipped = session.snapshot();
    assert(snap3_unequipped.revision == 6);
    assert(!snap3_unequipped.equipment.contains(EquipSlot::Hands));
    assert(snap3_unequipped.backpack.at(1) == starter_hands);

    // initialize_item successfully initializes an uninitialized item stored in the backpack.
    const ItemCreationState hands_state{1, 80.0f, 5500};
    assert(session.initialize_item(starter_hands.id, hands_state));
    assert(repo.save_count == 5);
    const auto snap3_init_bp = session.snapshot();
    assert(snap3_init_bp.revision == 7);
    assert(snap3_init_bp.backpack.at(1).creation.has_value());
    assert((*snap3_init_bp.backpack.at(1).creation == hands_state));

    // replace_equipped on an empty slot equips directly without previous item or previous slot.
    const ItemInstance new_hands{make_id(), ItemVariant{0x2002, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
    const auto repl2 = session.replace_equipped(EquipSlot::Hands, new_hands);
    assert(!repl2.previous.has_value());
    assert(!repl2.previous_backpack_slot.has_value());
    assert(repo.save_count == 6);
    const auto snap4 = session.snapshot();
    assert(snap4.revision == 9);
    assert(snap4.equipment.at(EquipSlot::Hands) == new_hands);
    assert(snap4.backpack.size() == 2);
    assert(snap4.backpack.at(0) == *repl1.previous);
    assert(snap4.backpack.at(1).id == starter_hands.id);
    assert(repo.state.has_value());
    assert(*repo.state == snap4);

    // replace_equipped on an occupied slot requires two free backpack slots and throws if only one is available.
    {
        FakeInventoryRepository small_repo;
        InventorySession small_session(catalog, small_repo, "small", "Fighter", 1);
        assert(small_session.grant_starting_equipment(make_id));
        assert(small_repo.save_count == 1);
        const auto small_before = small_session.snapshot();
        const ItemInstance another_chest{make_id(), ItemVariant{0x2001, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
        bool caught_full = false;
        try {
            small_session.replace_equipped(EquipSlot::Chest, another_chest);
        } catch (const std::invalid_argument&) {
            caught_full = true;
        }
        assert(caught_full);
        assert(small_repo.save_count == 1);
        assert(small_session.snapshot() == small_before);
    }

    // replace_equipped rejects an item lacking creation state.
    const ItemInstance uncreated_item{make_id(), ItemVariant{0x2001, 0}, std::nullopt, 1};
    bool caught_uncreated = false;
    try {
        session.replace_equipped(EquipSlot::Chest, uncreated_item);
    } catch (const std::invalid_argument&) {
        caught_uncreated = true;
    }
    assert(caught_uncreated);
    assert(repo.save_count == 6);
    assert(session.snapshot() == snap4);

    // replace_equipped rejects an item not permitted for the target equipment slot.
    const ItemInstance wrong_slot_item{make_id(), ItemVariant{0x2001, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
    bool caught_wrong_slot = false;
    try {
        session.replace_equipped(EquipSlot::Legs, wrong_slot_item);
    } catch (const std::invalid_argument&) {
        caught_wrong_slot = true;
    }
    assert(caught_wrong_slot);
    assert(repo.save_count == 6);
    assert(session.snapshot() == snap4);

    // move_backpack_item transfers an item between valid free slots and updates revision.
    const auto moved_item = session.snapshot().backpack.at(0);
    session.move_backpack_item(0, 3, moved_item.id);
    assert(repo.save_count == 7);
    const auto snap5 = session.snapshot();
    assert(snap5.revision == 10);
    assert(snap5.backpack.at(3) == moved_item);
    assert(!snap5.backpack.contains(0));

    // move_backpack_item validates boundary conditions: out of range, occupied target, missing source.
    bool caught_out_of_range = false;
    try {
        session.move_backpack_item(3, 10, moved_item.id);
    } catch (const std::invalid_argument&) {
        caught_out_of_range = true;
    }
    assert(caught_out_of_range);

    bool caught_dest_occupied = false;
    try {
        session.move_backpack_item(3, 1, moved_item.id);
    } catch (const std::invalid_argument&) {
        caught_dest_occupied = true;
    }
    assert(caught_dest_occupied);

    bool caught_src_missing = false;
    try {
        session.move_backpack_item(0, 5, moved_item.id);
    } catch (const std::invalid_argument&) {
        caught_src_missing = true;
    }
    assert(caught_src_missing);

    bool caught_id_mismatch = false;
    try {
        session.move_backpack_item(3, 5, make_id());
    } catch (const std::invalid_argument&) {
        caught_id_mismatch = true;
    }
    assert(caught_id_mismatch);
    assert(repo.save_count == 7);
    assert(session.snapshot() == snap5);

    // move_backpack_item succeeds at the upper capacity boundary slot capacity-1.
    session.move_backpack_item(3, 9, moved_item.id);
    assert(repo.save_count == 8);
    const auto snap6 = session.snapshot();
    assert(snap6.revision == 11);
    assert(snap6.backpack.at(9) == moved_item);
    assert(!snap6.backpack.contains(3));

    // grant_item places a new item in backpack at boundary slot capacity-2.
    const ItemInstance extra_item{make_id(), ItemVariant{0x3001, 0}, ItemCreationState{1, 100.0f, 1000}, 5};
    bool caught_grant_boundary = false;
    try {
        session.grant_item(10, extra_item);
    } catch (const std::invalid_argument&) {
        caught_grant_boundary = true;
    }
    assert(caught_grant_boundary);

    bool caught_grant_occupied = false;
    try {
        session.grant_item(9, extra_item);
    } catch (const std::invalid_argument&) {
        caught_grant_occupied = true;
    }
    assert(caught_grant_occupied);

    session.grant_item(8, extra_item);
    assert(repo.save_count == 9);
    const auto snap7 = session.snapshot();
    assert(snap7.revision == 12);
    assert(snap7.backpack.at(8) == extra_item);

    // equip_item moves an allowed item from backpack into an empty equipment slot.
    const ItemInstance bag1_item{make_id(), ItemVariant{0x2003, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
    session.grant_item(4, bag1_item);
    assert(repo.save_count == 10);

    bool caught_equip_occupied = false;
    try {
        session.equip_item(4, EquipSlot::Chest, bag1_item.id);
    } catch (const std::invalid_argument&) {
        caught_equip_occupied = true;
    }
    assert(caught_equip_occupied);

    bool caught_equip_wrong_id = false;
    try {
        session.equip_item(4, EquipSlot::ResourceBag1, make_id());
    } catch (const std::invalid_argument&) {
        caught_equip_wrong_id = true;
    }
    assert(caught_equip_wrong_id);

    bool caught_equip_unsupported = false;
    try {
        session.equip_item(4, EquipSlot::Legs, bag1_item.id);
    } catch (const std::invalid_argument&) {
        caught_equip_unsupported = true;
    }
    assert(caught_equip_unsupported);
    assert(repo.save_count == 10);

    session.equip_item(4, EquipSlot::ResourceBag1, bag1_item.id);
    assert(repo.save_count == 11);
    const auto snap8 = session.snapshot();
    assert(snap8.revision == 14);
    assert(snap8.equipment.at(EquipSlot::ResourceBag1) == bag1_item);
    assert(!snap8.backpack.contains(4));

    // unequip_item moves an equipped item back to the backpack with boundary checks.
    session.unequip_item(EquipSlot::ResourceBag1, 4, bag1_item.id);
    assert(repo.save_count == 12);
    const auto snap9 = session.snapshot();
    assert(snap9.revision == 15);
    assert(!snap9.equipment.contains(EquipSlot::ResourceBag1));
    assert(snap9.backpack.at(4) == bag1_item);

    bool caught_unequip_out = false;
    try {
        session.unequip_item(EquipSlot::Chest, 10, new_chest.id);
    } catch (const std::invalid_argument&) {
        caught_unequip_out = true;
    }
    assert(caught_unequip_out);

    bool caught_unequip_occupied = false;
    try {
        session.unequip_item(EquipSlot::Chest, 4, new_chest.id);
    } catch (const std::invalid_argument&) {
        caught_unequip_occupied = true;
    }
    assert(caught_unequip_occupied);

    bool caught_unequip_empty = false;
    try {
        session.unequip_item(EquipSlot::ResourceBag1, 2, bag1_item.id);
    } catch (const std::invalid_argument&) {
        caught_unequip_empty = true;
    }
    assert(caught_unequip_empty);
    assert(repo.save_count == 12);

    session.equip_item(4, EquipSlot::ResourceBag1, bag1_item.id);
    assert(repo.save_count == 13);
    assert(session.snapshot().equipment.contains(EquipSlot::ResourceBag1));

    // grant_bag_item adds items to worn resource bags respecting slot bounds.
    const ItemInstance flower1{make_id(), ItemVariant{0x3002, 0}, ItemCreationState{1, 100.0f, 1000}, 5};
    bool caught_bag_out = false;
    try {
        session.grant_bag_item(EquipSlot::ResourceBag, 6, 6, flower1);
    } catch (const std::invalid_argument&) {
        caught_bag_out = true;
    }
    assert(caught_bag_out);

    bool caught_bag_unworn = false;
    try {
        session.grant_bag_item(EquipSlot::ResourceBag2, 0, 6, flower1);
    } catch (const std::invalid_argument&) {
        caught_bag_unworn = true;
    }
    assert(caught_bag_unworn);
    assert(repo.save_count == 13);

    session.grant_bag_item(EquipSlot::ResourceBag, 5, 6, flower1);
    assert(repo.save_count == 14);
    const auto snap10 = session.snapshot();
    assert(snap10.revision == 17);
    assert(snap10.resource_bag(EquipSlot::ResourceBag).at(5) == flower1);

    bool caught_bag_occupied = false;
    try {
        session.grant_bag_item(EquipSlot::ResourceBag, 5, 6, flower1);
    } catch (const std::invalid_argument&) {
        caught_bag_occupied = true;
    }
    assert(caught_bag_occupied);
    assert(repo.save_count == 14);

    // move_to_resource_bag and move_from_resource_bag transfer items between backpack and bag.
    session.move_to_resource_bag(EquipSlot::ResourceBag, 8, 0, 6, extra_item.id);
    assert(repo.save_count == 15);
    const auto snap11 = session.snapshot();
    assert(snap11.revision == 18);
    assert(!snap11.backpack.contains(8));
    assert(snap11.resource_bag(EquipSlot::ResourceBag).at(0) == extra_item);

    session.move_from_resource_bag(EquipSlot::ResourceBag, 0, 8, extra_item.id);
    assert(repo.save_count == 16);
    const auto snap12 = session.snapshot();
    assert(snap12.revision == 19);
    assert(snap12.backpack.at(8) == extra_item);
    assert(!snap12.resource_bag(EquipSlot::ResourceBag).contains(0));

    // move_resource_bag_item moves items within a bag and between different worn bags.
    session.move_resource_bag_item(EquipSlot::ResourceBag, 5, EquipSlot::ResourceBag, 2, 6, flower1.id);
    assert(repo.save_count == 17);
    const auto snap13 = session.snapshot();
    assert(snap13.revision == 20);
    assert(!snap13.resource_bag(EquipSlot::ResourceBag).contains(5));
    assert(snap13.resource_bag(EquipSlot::ResourceBag).at(2) == flower1);

    session.move_resource_bag_item(EquipSlot::ResourceBag, 2, EquipSlot::ResourceBag1, 1, 8, flower1.id);
    assert(repo.save_count == 18);
    const auto snap14 = session.snapshot();
    assert(snap14.revision == 21);
    assert(!snap14.resource_bag(EquipSlot::ResourceBag).contains(2));
    assert(snap14.resource_bag(EquipSlot::ResourceBag1).at(1) == flower1);

    bool caught_target_bag_unworn = false;
    try {
        session.move_resource_bag_item(EquipSlot::ResourceBag1, 1, EquipSlot::ResourceBag2, 0, 8, flower1.id);
    } catch (const std::invalid_argument&) {
        caught_target_bag_unworn = true;
    }
    assert(caught_target_bag_unworn);
    assert(repo.save_count == 18);

    // add_to_stack enforces stack limits and updates item quantities in both bag and backpack.
    bool caught_stack_overflow = false;
    try {
        session.add_to_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 16, flower1.id, 20);
    } catch (const std::invalid_argument&) {
        caught_stack_overflow = true;
    }
    assert(caught_stack_overflow);

    bool caught_stack_zero_qty = false;
    try {
        session.add_to_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 0, flower1.id, 20);
    } catch (const std::invalid_argument&) {
        caught_stack_zero_qty = true;
    }
    assert(caught_stack_zero_qty);

    bool caught_stack_zero_max = false;
    try {
        session.add_to_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 5, flower1.id, 0);
    } catch (const std::invalid_argument&) {
        caught_stack_zero_max = true;
    }
    assert(caught_stack_zero_max);
    assert(repo.save_count == 18);

    session.add_to_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 15, flower1.id, 20);
    assert(repo.save_count == 19);
    const auto snap15 = session.snapshot();
    assert(snap15.revision == 22);
    assert(snap15.resource_bag(EquipSlot::ResourceBag1).at(1).quantity == 20);

    session.add_to_stack(Container::backpack(), 8, 3, extra_item.id, 10);
    assert(repo.save_count == 20);
    assert(session.snapshot().backpack.at(8).quantity == 8);

    // split_stack validates bounds and divides a stack into a new instance.
    bool caught_split_zero = false;
    try {
        session.split_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 0, make_id(),
                            Container::resource_bag(EquipSlot::ResourceBag1), 3, 8, flower1.id);
    } catch (const std::invalid_argument&) {
        caught_split_zero = true;
    }
    assert(caught_split_zero);

    bool caught_split_all = false;
    try {
        session.split_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 20, make_id(),
                            Container::resource_bag(EquipSlot::ResourceBag1), 3, 8, flower1.id);
    } catch (const std::invalid_argument&) {
        caught_split_all = true;
    }
    assert(caught_split_all);

    bool caught_split_dest_out = false;
    try {
        session.split_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 6, make_id(),
                            Container::resource_bag(EquipSlot::ResourceBag1), 8, 8, flower1.id);
    } catch (const std::invalid_argument&) {
        caught_split_dest_out = true;
    }
    assert(caught_split_dest_out);
    assert(repo.save_count == 20);

    const auto split_id = make_id();
    session.split_stack(Container::resource_bag(EquipSlot::ResourceBag1), 1, 6, split_id,
                        Container::resource_bag(EquipSlot::ResourceBag1), 3, 8, flower1.id);
    assert(repo.save_count == 21);
    const auto snap16 = session.snapshot();
    assert(snap16.revision == 24);
    assert(snap16.resource_bag(EquipSlot::ResourceBag1).at(1).quantity == 14);
    assert(snap16.resource_bag(EquipSlot::ResourceBag1).at(3).quantity == 6);
    assert(snap16.resource_bag(EquipSlot::ResourceBag1).at(3).id == split_id);

    // transfer_quantity moves a partial amount between matching stacks.
    bool caught_transfer_zero = false;
    try {
        session.transfer_quantity(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                                  Container::resource_bag(EquipSlot::ResourceBag1), 1, 0, split_id, 20);
    } catch (const std::invalid_argument&) {
        caught_transfer_zero = true;
    }
    assert(caught_transfer_zero);

    bool caught_transfer_all = false;
    try {
        session.transfer_quantity(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                                  Container::resource_bag(EquipSlot::ResourceBag1), 1, 6, split_id, 20);
    } catch (const std::invalid_argument&) {
        caught_transfer_all = true;
    }
    assert(caught_transfer_all);

    bool caught_transfer_over = false;
    try {
        session.transfer_quantity(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                                  Container::resource_bag(EquipSlot::ResourceBag1), 1, 7, split_id, 20);
    } catch (const std::invalid_argument&) {
        caught_transfer_over = true;
    }
    assert(caught_transfer_over);
    assert(repo.save_count == 21);

    session.transfer_quantity(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                              Container::resource_bag(EquipSlot::ResourceBag1), 1, 4, split_id, 20);
    assert(repo.save_count == 22);
    const auto snap17 = session.snapshot();
    assert(snap17.revision == 25);
    assert(snap17.resource_bag(EquipSlot::ResourceBag1).at(3).quantity == 2);
    assert(snap17.resource_bag(EquipSlot::ResourceBag1).at(1).quantity == 18);

    // merge_stacks combines compatible stacks and erases the source slot.
    bool caught_merge_over = false;
    try {
        session.merge_stacks(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                             Container::resource_bag(EquipSlot::ResourceBag1), 1, split_id, 19);
    } catch (const std::invalid_argument&) {
        caught_merge_over = true;
    }
    assert(caught_merge_over);

    bool caught_merge_self = false;
    try {
        session.merge_stacks(Container::resource_bag(EquipSlot::ResourceBag1), 1,
                             Container::resource_bag(EquipSlot::ResourceBag1), 1, flower1.id, 20);
    } catch (const std::invalid_argument&) {
        caught_merge_self = true;
    }
    assert(caught_merge_self);

    bool caught_merge_diff = false;
    try {
        session.merge_stacks(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                             Container::backpack(), 8, split_id, 20);
    } catch (const std::invalid_argument&) {
        caught_merge_diff = true;
    }
    assert(caught_merge_diff);
    assert(repo.save_count == 22);

    session.merge_stacks(Container::resource_bag(EquipSlot::ResourceBag1), 3,
                         Container::resource_bag(EquipSlot::ResourceBag1), 1, split_id, 20);
    assert(repo.save_count == 23);
    const auto snap18 = session.snapshot();
    assert(snap18.revision == 26);
    assert(snap18.resource_bag(EquipSlot::ResourceBag1).at(1).quantity == 20);
    assert(!snap18.resource_bag(EquipSlot::ResourceBag1).contains(3));

    // swap_items exchanges two items across containers.
    bool caught_swap_self = false;
    try {
        session.swap_items(Container::backpack(), 8, extra_item.id,
                           Container::backpack(), 8, extra_item.id);
    } catch (const std::invalid_argument&) {
        caught_swap_self = true;
    }
    assert(caught_swap_self);
    assert(repo.save_count == 23);

    session.swap_items(Container::backpack(), 8, extra_item.id,
                       Container::resource_bag(EquipSlot::ResourceBag1), 1, flower1.id);
    assert(repo.save_count == 24);
    const auto snap19 = session.snapshot();
    assert(snap19.revision == 27);
    assert(snap19.backpack.at(8).id == flower1.id);
    assert(snap19.resource_bag(EquipSlot::ResourceBag1).at(1).id == extra_item.id);

    // swap_equipped exchanges a backpack item with an equipped item.
    bool caught_swap_eq_empty_bp = false;
    try {
        session.swap_equipped(0, EquipSlot::Chest, starter_chest.id);
    } catch (const std::invalid_argument&) {
        caught_swap_eq_empty_bp = true;
    }
    assert(caught_swap_eq_empty_bp);

    bool caught_swap_eq_empty_eq = false;
    try {
        session.swap_equipped(9, EquipSlot::Feet, starter_chest.id);
    } catch (const std::invalid_argument&) {
        caught_swap_eq_empty_eq = true;
    }
    assert(caught_swap_eq_empty_eq);

    bool caught_swap_eq_nonempty_bag = false;
    try {
        session.swap_equipped(9, EquipSlot::ResourceBag1, starter_chest.id);
    } catch (const std::invalid_argument&) {
        caught_swap_eq_nonempty_bag = true;
    }
    assert(caught_swap_eq_nonempty_bag);
    assert(repo.save_count == 24);

    session.swap_equipped(9, EquipSlot::Chest, starter_chest.id);
    assert(repo.save_count == 25);
    const auto snap20 = session.snapshot();
    assert(snap20.revision == 28);
    assert(snap20.equipment.at(EquipSlot::Chest).id == starter_chest.id);
    assert(snap20.backpack.at(9).id == new_chest.id);

    // remove_item guards against deleting a non-empty resource bag and removes empty items cleanly.
    const auto worn_bag1 = session.snapshot().equipment.at(EquipSlot::ResourceBag1);
    bool caught_remove_nonempty_bag = false;
    try {
        session.remove_item(worn_bag1.id);
    } catch (const std::invalid_argument&) {
        caught_remove_nonempty_bag = true;
    }
    assert(caught_remove_nonempty_bag);
    assert(repo.save_count == 25);

    const auto bag_content = session.snapshot().resource_bag(EquipSlot::ResourceBag1).at(1);
    session.remove_item(bag_content.id);
    assert(repo.save_count == 26);
    assert(session.snapshot().resource_bag(EquipSlot::ResourceBag1).empty());

    session.remove_item(worn_bag1.id);
    assert(repo.save_count == 27);
    assert(!session.snapshot().equipment.contains(EquipSlot::ResourceBag1));

    const auto bp_item = session.snapshot().backpack.at(9);
    session.remove_item(bp_item.id);
    assert(repo.save_count == 28);
    assert(!session.snapshot().backpack.contains(9));

    bool caught_remove_unknown = false;
    try {
        session.remove_item(make_id());
    } catch (const std::invalid_argument&) {
        caught_remove_unknown = true;
    }
    assert(caught_remove_unknown);
    assert(repo.save_count == 28);

    // A repository failure during save rolls back runtime session state without committing.
    const auto snap_before_fail = session.snapshot();
    repo.throw_on_save = true;
    const ItemInstance doomed{make_id(), ItemVariant{0x3001, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
    bool caught_repo_fail = false;
    try {
        session.grant_item(0, doomed);
    } catch (const std::runtime_error&) {
        caught_repo_fail = true;
    }
    assert(caught_repo_fail);
    assert(repo.save_count == 28);
    assert(session.snapshot() == snap_before_fail);

    repo.throw_on_save = false;
    session.grant_item(0, doomed);
    assert(repo.save_count == 29);
    assert(session.snapshot().backpack.at(0) == doomed);

    // equip_taking_off puts a backpack item on while worn items come off, in one commit. Own catalog and ids: a
    // melee set (main hand 0x4001, off hand 0x4002) and a two-hander 0x4003 allowed in the main hand.
    {
        StartingEquipmentCatalog hands({{"Fighter", {StartingItem{EquipSlot::Chest, ItemVariant{0x4000, 0}}}}});
        hands.allow(ItemVariant{0x4001, 0}, EquipSlot::Primary);
        hands.allow(ItemVariant{0x4002, 0}, EquipSlot::Secondary);
        hands.allow(ItemVariant{0x4003, 0}, EquipSlot::Primary);
        const auto made = [&](uint64_t item_id) {
            return ItemInstance{make_id(), ItemVariant{item_id, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
        };
        const auto main_hand = made(0x4001), off_hand = made(0x4002), two_hander = made(0x4003);
        InventorySnapshot start;
        start.owner_id = "hero";
        start.class_name = "Fighter";
        start.backpack_capacity = 10;
        start.starting_equipment_granted = true;
        start.equipment[EquipSlot::Primary] = main_hand;
        start.equipment[EquipSlot::Secondary] = off_hand;
        start.backpack[5] = two_hander;

        // Two items off: the main hand's to cell 4, the off hand's to the cell the two-hander leaves.
        {
            FakeInventoryRepository two_repo;
            two_repo.state = start;
            InventorySession two(hands, two_repo, "hero", "Fighter", 10);
            two.equip_taking_off(5, EquipSlot::Primary, two_hander.id,
                                 {{EquipSlot::Primary, main_hand.id, 4}, {EquipSlot::Secondary, off_hand.id, 5}});
            const auto after = two.snapshot();
            assert(two_repo.save_count == 1);   // one commit
            assert(after.equipment.size() == 1 && after.equipment.at(EquipSlot::Primary) == two_hander);
            assert(after.backpack.size() == 2 && after.backpack.at(4) == main_hand && after.backpack.at(5) == off_hand);
            assert(two_repo.state && *two_repo.state == after);
        }

        // A refused save stores nothing: no state change in the session, none in the repository.
        {
            FakeInventoryRepository failing;
            failing.state = start;
            InventorySession session(hands, failing, "hero", "Fighter", 10);
            const auto untouched = session.snapshot();
            failing.throw_on_save = true;
            bool caught = false;
            try {
                session.equip_taking_off(5, EquipSlot::Primary, two_hander.id,
                                         {{EquipSlot::Primary, main_hand.id, 4}, {EquipSlot::Secondary, off_hand.id, 5}});
            } catch (const std::runtime_error&) {
                caught = true;
            }
            assert(caught);
            assert(session.snapshot() == untouched);
            assert(failing.save_count == 0 && failing.state == start);
        }

        // A step the snapshot refuses (a wrong instance id for the worn off hand) throws and changes nothing.
        {
            FakeInventoryRepository wrong;
            wrong.state = start;
            InventorySession session(hands, wrong, "hero", "Fighter", 10);
            bool caught = false;
            try {
                session.equip_taking_off(5, EquipSlot::Primary, two_hander.id,
                                         {{EquipSlot::Primary, main_hand.id, 4}, {EquipSlot::Secondary, make_id(), 5}});
            } catch (const std::invalid_argument&) {
                caught = true;
            }
            assert(caught);
            assert(session.snapshot() == start && wrong.save_count == 0);
        }

        // One item off, into the incoming item's own cell, is what swap_equipped does.
        {
            FakeInventoryRepository a_repo, b_repo;
            a_repo.state = start;
            b_repo.state = start;
            InventorySession taking(hands, a_repo, "hero", "Fighter", 10), swapping(hands, b_repo, "hero", "Fighter", 10);
            taking.equip_taking_off(5, EquipSlot::Primary, two_hander.id, {{EquipSlot::Primary, main_hand.id, 5}});
            swapping.swap_equipped(5, EquipSlot::Primary, two_hander.id);
            assert(taking.snapshot() == swapping.snapshot());
            assert(taking.snapshot().backpack.at(5) == main_hand && taking.snapshot().equipment.at(EquipSlot::Primary) == two_hander);
            assert(a_repo.save_count == b_repo.save_count);
        }
    }

    // take_from_equipped and add_to_equipped mutate a worn stack in one commit with full validation.
    {
        StartingEquipmentCatalog lures({{"Fighter", {StartingItem{EquipSlot::Chest, ItemVariant{0x5000, 0}}}}});
        lures.allow(ItemVariant{0x5001, 0}, EquipSlot::FishingLure);
        lures.allow(ItemVariant{0x5002, 0}, EquipSlot::ResourceBag);
        const ItemInstance lure{make_id(), ItemVariant{0x5001, 0}, ItemCreationState{1, 100.0f, 1000}, 5};
        const ItemInstance bag{make_id(), ItemVariant{0x5002, 0}, ItemCreationState{1, 100.0f, 1000}, 1};
        InventorySnapshot start;
        start.owner_id = "fisher";
        start.class_name = "Fighter";
        start.backpack_capacity = 10;
        start.starting_equipment_granted = true;
        start.equipment[EquipSlot::FishingLure] = lure;
        start.equipment[EquipSlot::ResourceBag] = bag;

        FakeInventoryRepository lure_repo;
        lure_repo.state = start;
        InventorySession lure_session(lures, lure_repo, "fisher", "Fighter", 10);

        lure_session.take_from_equipped(EquipSlot::FishingLure, 1, lure.id);
        assert(lure_repo.save_count == 1 && lure_session.snapshot().equipment.at(EquipSlot::FishingLure).quantity == 4);

        lure_session.add_to_equipped(EquipSlot::FishingLure, 1, lure.id, 10);
        assert(lure_repo.save_count == 2 && lure_session.snapshot().equipment.at(EquipSlot::FishingLure).quantity == 5);

        // Validation failures throw before any save.
        auto rejects = [&](auto&& fn) {
            bool threw = false;
            try { fn(); } catch (const std::invalid_argument&) { threw = true; }
            assert(threw);
        };
        rejects([&] { lure_session.add_to_equipped(EquipSlot::FishingLure, 0, lure.id, 10); });
        rejects([&] { lure_session.add_to_equipped(EquipSlot::FishingLure, 1, lure.id, 5); });
        rejects([&] { lure_session.add_to_equipped(EquipSlot::FishingLure, 6, lure.id, 10); });
        rejects([&] { lure_session.add_to_equipped(EquipSlot::FishingLure, 1, make_id(), 10); });
        rejects([&] { lure_session.add_to_equipped(EquipSlot::ResourceBag, 1, bag.id, 10); });
        assert(lure_repo.save_count == 2 && lure_session.snapshot().equipment.at(EquipSlot::FishingLure).quantity == 5);

        // Repository save failure rolls back cleanly.
        lure_repo.throw_on_save = true;
        bool save_failed = false;
        try { lure_session.add_to_equipped(EquipSlot::FishingLure, 1, lure.id, 10); }
        catch (const std::runtime_error&) { save_failed = true; }
        assert(save_failed && lure_repo.save_count == 2 &&
               lure_session.snapshot().equipment.at(EquipSlot::FishingLure).quantity == 5);
    }

    std::cout << "test_inventory_session passed\n";
    return 0;
}
