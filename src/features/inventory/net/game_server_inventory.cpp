// ============================================================================
//  features/inventory/net/game_server_inventory.cpp
//
//  GameServer's inventory members, defined out of line: what a character
//  carries (items, the containers they sit in, what is worn) and what is
//  ridden. The declarations, data members and nested types are in
//  game_server_inventory.inl, which game_server.h includes inside the class
//  body. A translation unit of its own (SERVER_SOURCES) since 2026-10-17.
// ============================================================================
#include "net/game_server/game_server.h"   // first: winsock order on Windows
#include "net/character/character_preferences.h"
#include "abilities/pet_landings.h"
#include "abilities/volume_sweep.h"
#include "features/inventory/net/login_vitals.h"
#include "features/inventory/net/storage_event_items.h"
#include "features/player_trade/data/trade_rules.h"
#include "features/combat/net/companion_effect_defense.h"
#include "features/live_rates/data/live_rates.h"
#include "features/nodes/data/node_roles_projection.h"
#include "items/item_locks.h"
#include "net/npc/player_body.h"
#include "protocol/emit/alignment_codec.h"
#include "protocol/emit/character_guid_codec.h"
#include "protocol/emit/pet_command_codec.h"
#include "world/monster_definition.h"
#include "world/contender_ground.h"
#include "world/dimensional_bolt.h"
#include "world/fall_damage.h"
#include "world/pet_stance.h"
#include "world/pet_command_wire.h"
#include "world/pet_kit.h"
#include "world/pet_automation.h"
#include "world/standing_height.h"
#include "util/runtime_paths.h"

void GameServer::handle_storage_data_request(ClientState& cs, const std::string& client_key, const uint8_t* data,
                                 size_t data_len, size_t pos, uint64_t payload_bits) {
    // The container the request names, whole (its 129 bits are read once): nothing when the parameter is not there.
    const auto named = aoc::protocol::emit::CaravanCargoCodec::read_storage_request(data, data_len, pos, payload_bits);
    if (!named) return;
    // The container of a trade wagon's crate window is named by the whole of its guid -- the wagon's server id and randomizer, which none of the
    // player's own containers carries -- and answered by the wagon's component (docs/caravans.md M7.3): the whole contents, on the pawn.
    if (caravans_.storage_requested(cs, client_key, *named)) return;
    // The container of a stabled vehicle the Caravan Master's window named in OwnerInfo (docs/caravans.md M7.4 slice 2): its contents are the pawn's 108, empty -- the
    // store is not persisted before Pack Crates (slice 5's second part). Its id is of the connection's own "stable:" block, which none of the player's own containers is.
    if (caravan_master_.storage_requested(client_key, *named)) return;
    const auto storage = named->ObjectId;
    // A warehouse container's payload is the service's (warehouse.inl).
    if (warehouse_service_ && warehouse_service_->on_request_data(client_key, storage)) return;
    const auto block = allocate_player_block(client_key);
    const char* which = storage == block.pawn + kBackpackStorage.index + 1 ? "backpack"
                      : storage == block.pawn + kEquipmentStorage.index + 1 ? "equipment"
                      : storage == block.pawn + kQuestStorage.index + 1 ? "quest"
                      : resource_bag_of_storage(cs, storage) ? "resource bag" : "unknown";
    spdlog::info("[StorageRequest] {} asks for the {} container ({})", client_key, which, storage);
    if (std::string_view(which) != "unknown") cs.equipment_restore_sent = false;
}

void GameServer::handle_ranged_weapon_toggle(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                                 const uint8_t* data, size_t data_len, size_t pos, uint64_t payload_bits) {
    if (payload_bits < 1) return;
    const bool ranged = ue5::read_bits(data, data_len, pos, 1) != 0;
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    using aoc::abilities::WeaponSetPolicy;
    const auto now = std::chrono::steady_clock::now();
    // When a login's first swap request came, against the passes that fill the hand and the client's last ability
    // use (net/character/login_weapon_passes.h; Discord bug round 3, R3-2). Not always a Q: a Bard's client asked for
    // its ranged set on its own 11 ms after a Story landed (docs/open-defects.md), so the last use is said with it.
    const auto last_use = cs.last_trigger_ability
                              ? std::optional<std::chrono::steady_clock::time_point>(cs.last_trigger_at)
                              : std::nullopt;
    if (const auto first = cs.login_weapon_passes.take_first_swap(now, last_use)) {
        const auto* used = first->since_ability_use ? ability_catalog().find(cs.last_trigger_ability) : nullptr;
        spdlog::info("[WeaponSet] {}'s first swap request of this login, for the {} set: {}", state->identity.name,
                     ranged ? "ranged" : "melee",
                     aoc::net::LoginWeaponPasses::describe(*first, used ? std::string_view(used->name) : std::string_view()));
    }
    switch (WeaponSetPolicy::answer(state->using_ranged_weapon, ranged, cs.since_weapon_set_answered(now))) {
    case WeaponSetPolicy::Answer::Switch:
        apply_weapon_set(cs, addr, client_key, ranged);
        return;
    case WeaponSetPolicy::Answer::Resync:
        spdlog::info("[WeaponSet] {} asks for the {} weapon set it already has: the flag, KnownAbilities and "
                     "the skill line go out again", state->identity.name, ranged ? "ranged" : "melee");
        cs.weapon_set_answered = now;
        resend_weapon_set(cs, addr, client_key, *state, /*with_abilities=*/true);
        return;
    case WeaponSetPolicy::Answer::Wait:
        spdlog::debug("[WeaponSet] {} asks for the {} weapon set it already has, and the last answer is still "
                      "on its way", state->identity.name, ranged ? "ranged" : "melee");
        return;
    }
}

void GameServer::apply_weapon_set(ClientState& cs, const sockaddr_in& addr, const std::string& client_key, bool ranged,
                      bool by_q_key) {
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    character_states_.set_using_ranged_weapon(state->identity.id, ranged);
    cs.weapon_set_answered = std::chrono::steady_clock::now();
    // Equipment changes use their own wording so test plans that count Q swaps do not count them.
    if (by_q_key) spdlog::info("[WeaponSet] {} now uses the {} weapon set", state->identity.id, ranged ? "ranged" : "melee");
    else spdlog::info("[WeaponSet] {} draws the {} set after an equipment change", state->identity.id, ranged ? "ranged" : "melee");
    stored_.save_preference(state->identity.id, [&](aoc::net::CharacterPreferences& preferences) {
        preferences.ranged_weapon = ranged;
    });
    // The other set is a different weapon, so the client has to be told
    // which one it is holding now -- and in this order: the flag first,
    // then KnownAbilities, then the skill line. The general actions bar
    // rebuilds its weapon slot when the skill line arrives and picks the
    // weapon of the set the flag names *at that moment*, so a skill line
    // that overtakes the flag leaves the bar holding the previous set's
    // attack, which the client then refuses to use ("No valid weapon
    // available", docs/abilities.md). KnownAbilities holds only the drawn
    // set's attack (abilities/ability_loadout.h), so it changes on every
    // swap; RecordsToLoad does not, because both sets' attacks are in it
    // already and the client never unloads a record it has
    // (send_changed_abilities sends RecordsToLoad only when it differs).
    //
    // Said in the log because the live round of 2026-09-29 could not tell
    // whether the flag ever went out: a Bard's client never took it.
    bool flag_sent = false;
    replicate_character_state(cs, addr, client_key, &flag_sent);
    spdlog::info("[WeaponSet] {}: the {} flag {} on the character channels", state->identity.name,
                 ranged ? "ranged" : "melee",
                 flag_sent ? "went out" : "did not go out (nothing differed from what was last sent, or a send failed)");
    const auto swapped = character_states_.snapshot(client_key);
    if (!swapped) return;
    const auto weapons = equipped_weapons_of(swapped->identity.id);
    if (cs.known_abilities_sent) {
        const auto loadout = loadout_for(*swapped, weapons);
        send_changed_abilities(cs, addr, client_key, loadout.known, loadout.records, "a weapon swap");
    }
    send_weapon_skill_line(cs, addr, client_key, *swapped, weapons);
}

bool GameServer::same_item_guid(std::string_view wire, std::string_view id) {
    if (id.size() != 32 || wire.size() != 32) return true;
    for (size_t i = 0; i < 32; ++i)
        if (std::tolower(static_cast<unsigned char>(wire[i])) != std::tolower(static_cast<unsigned char>(id[i])))
            return false;
    return true;
}

void GameServer::handle_item_used(ClientState& cs, const std::string& client_key,
                      const uint8_t* data, size_t bit_count, size_t pos) {
    namespace emit = aoc::protocol::emit;
    if (refused_while_dead(cs, client_key, "use an item")) return;
    emit::ItemActivationWire request;
    try { request = emit::ItemActivationCodec::decode(data, bit_count, pos); }
    catch (const std::exception& ex) {
        spdlog::warn("[ItemUse] Undecodable request from {}: {}", client_key, ex.what());
        return;
    }
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    // The receive thread has no catch above it (run_loop's std::thread,
    // game_server.h:1179); a Postgres outage or a stale pooled connection
    // must not leave this thread the way it would leave an uncaught throw
    // (docs/open-defects.md, the c6c078c2 entry).
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(state->identity.id); }
    catch (const std::exception& ex) {
        spdlog::warn("[ItemUse] Inventory of {} not read: {}", state->identity.name, ex.what());
        return;
    }
    if (!inventory) return;
    // The use names a container (EItemLocation) and a slot: equipment is
    // keyed by slot enum, the backpack and each worn resource bag
    // (Resource0..2 = 11..13) by index. Any other container is not read
    // at all -- a use in the resource bag was once read as the backpack's
    // same slot, so glint in the bag's first slot summoned the mule in the
    // backpack's (live 2026-09-30).
    using Location = emit::ItemActivationCodec::Location;
    std::optional<aoc::items::ItemInstance> used;
    if (request.storage == static_cast<uint8_t>(Location::Equipment)) {
        const auto it = inventory->equipment.find(static_cast<aoc::items::EquipSlot>(request.slot));
        if (it != inventory->equipment.end()) used = it->second;
    } else if (request.storage == static_cast<uint8_t>(Location::Backpack)) {
        const auto it = inventory->backpack.find(static_cast<uint32_t>(request.slot));
        if (it != inventory->backpack.end()) used = it->second;
    } else if (request.storage == static_cast<uint8_t>(Location::Quest)) {
        // A quest item used from the Quest Items tab (retail's treasure map: storage 18, slot 0).
        const auto it = inventory->quest.find(static_cast<uint32_t>(request.slot));
        if (it != inventory->quest.end()) used = it->second;
    } else if (request.storage >= static_cast<uint8_t>(Location::Resource0) &&
               request.storage <= static_cast<uint8_t>(Location::Resource2)) {
        const auto bag = aoc::items::kResourceBagSlots[request.storage - static_cast<uint8_t>(Location::Resource0)];
        const auto& held = inventory->resource_bag(bag);
        const auto it = held.find(static_cast<uint32_t>(request.slot));
        if (it != held.end()) used = it->second;
    } else {
        spdlog::info("[ItemUse] {} used storage {} slot {}, a container this server does not use items from; "
                     "ignored", state->identity.name, static_cast<unsigned>(request.storage), request.slot);
        return;
    }
    if (!used) {
        spdlog::info("[ItemUse] {} used storage {} slot {}, which holds nothing", state->identity.name,
                     static_cast<unsigned>(request.storage), request.slot);
        return;
    }
    // The request names the item it means too: a slot holding another
    // item is never used in its place.
    if (!request.expected_item.empty() && !same_item_guid(request.expected_item, used->id)) {
        spdlog::info("[ItemUse] {} used storage {} slot {} meaning item {}, and it holds {} ({:#x}); ignored",
                     state->identity.name, static_cast<unsigned>(request.storage), request.slot,
                     request.expected_item, used->id, used->variant.item_id);
        return;
    }
    std::string name = "an unknown item";
    bool mount = false;
    try {
        const auto& definition = design_catalogs().definitions.at(used->variant.item_id);
        name = definition.name;
        mount = std::any_of(definition.item_type_tags.begin(), definition.item_type_tags.end(),
                            [](const std::string& tag) { return tag.rfind("Item.Mount", 0) == 0; });
    } catch (const std::exception&) {
    }
    spdlog::info("[ItemUse] {} uses {} ({:#x}) from slot {}{}", state->identity.name, name,
                 used->variant.item_id, request.slot, mount ? " -- a mount" : "");
    // A vessel's deed or the Rowboat (boats.inl): its own flow, not a
    // mount's or a consumable's.
    if (boat_item_used(cs, client_key, *state, *used, request.storage, static_cast<uint32_t>(request.slot))) return;
    // A mount item's use alone does not say what it is for: retail sends it
    // with Summon_Mount to summon and with ServerDismountInteraction and
    // ServerDesummonMount to dismiss, all in one packet (mount_summon_raptor,
    // mount_dismiss_raptor). It waits for those; the heartbeat settles a use
    // nothing followed (settle_pending_mount_use).
    if (mount) cs.pending_mount_use = ClientState::PendingMountUse{used->variant.item_id,
                                                                   std::chrono::steady_clock::now(), used->id};
    // The slot lock of a trade (docs/player-trade.md:3316-3335): the use of an item in the offer of the player's trade does nothing, whatever the use would be -- a cast, a scroll or a kit,
    // a recipe, the action responses of an item: note_item_use hands all of them on. Not refused here: a mount (above), whose summon is refused where the copy the player named is
    // known (summon_mount), so that the callout of docs/player-trade.md:1762-1772 reaches it; and the deed of a vessel or the Rowboat (boat_item_used, above), which open a preview of the boat and nothing else.
    // One thing is written all the same, for a use that casts: the pending use, as note_item_use's cast case writes it (consumables.inl). The trigger beside this use in the same packet is then asked about THIS copy and
    // refused by item_cast_for's slot lock; with none written it would fall back on the first carried copy that casts the ability -- a stack of the same salve that is not offered -- and cast from that one.
    else if (trade_service_.offered(client_key, used->id)) {
        spdlog::info("[ItemUse] {} used {} ({:#x}) from slot {}, which is in the offer of its trade; ignored", state->identity.name, name,
                     used->variant.item_id, request.slot);
        const auto* activation = item_activations().find(used->variant.item_id);
        if (activation && activation->casts() && item_activations().is_item_cast(activation->cast_ability))
            cs.pending_item_use = ClientState::PendingItemUse{used->variant.item_id, used->id, std::chrono::steady_clock::now()};
    }
    // Anything else is what its activation archetype says: a food, a
    // salve, a scroll or a loot box casts its ability, and the trigger
    // beside this use in the same packet casts from this stack
    // (consumables.inl).
    else note_item_use(cs, client_key, *state, *used);
}

void GameServer::settle_pending_mount_use(ClientState& cs, const std::string& client_key) {
    if (!cs.pending_mount_use) return;
    if (std::chrono::steady_clock::now() - cs.pending_mount_use->at < std::chrono::milliseconds(150)) return;
    const auto item_id = cs.pending_mount_use->item_id;
    const auto used_instance = cs.pending_mount_use->instance;
    cs.pending_mount_use.reset();
    if (aoc::net::mount_item_use_dismisses(cs.active_mount ? std::optional<uint64_t>(cs.active_mount->item_id) : std::nullopt,
                                           cs.active_mount && cs.active_mount->dissolving_until.has_value(), item_id))
        return desummon_mount(cs, client_key, "its item was used again");
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    end_rest(cs, cs.addr, client_key, "summoned a mount");
    // Item-only mount summon without a trigger still consumes Summon_Mount and breaks stealth/camouflage (#1343).
    effects().ability_consumed(client_key, character_actor(client_key), kSummonMountAbility, {}, "Summon_Mount");
    consume_breaks_effects(cs, cs.addr, client_key);
    const auto* mount = mount_catalog().find(item_id);
    summon_mount(cs, client_key, *state, item_id, mount ? mount->name : fmt::format("{:#x}", item_id), used_instance);
    cs.mount_summon_locked = false;   // no trigger came with this use to end
}

void GameServer::summon_from_trigger(ClientState& cs, const std::string& client_key,
                         const aoc::world::CharacterSnapshot& state,
                         const uint8_t* data, size_t data_len, size_t payload_start, uint64_t payload_bits) {
    std::optional<uint64_t> item;
    // The receive thread has no catch above it (handle_item_used): a
    // store that cannot be read here costs the trigger's own record, and
    // the use it followed still names the mount.
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(state.identity.id); }
    catch (const std::exception& ex) {
        spdlog::warn("[Mount] Inventory of {} not read for Summon_Mount: {}", state.identity.name, ex.what());
    }
    if (inventory) {
        std::set<uint64_t> owned;
        for (const auto& [slot, held] : inventory->backpack)
            if (mount_catalog().find(held.variant.item_id)) owned.insert(held.variant.item_id);
        for (size_t bit = payload_start; !owned.empty() && bit + 64 <= payload_start + payload_bits; ++bit)
            if (const auto value = ue5::read_bits_at(data, data_len, bit, 64); owned.count(value)) {
                item = value;
                break;
            }
    }
    if (!item && cs.pending_mount_use) item = cs.pending_mount_use->item_id;
    // The copy the use named, when the use was of this mount's item (ServerItemUsed comes first in the packet).
    std::string used_instance;
    if (item && cs.pending_mount_use && cs.pending_mount_use->item_id == *item)
        used_instance = cs.pending_mount_use->instance;
    cs.pending_mount_use.reset();
    if (!item) {
        spdlog::warn("[Mount] {} cast Summon_Mount with no mount item named", state.identity.name);
        return;
    }
    // The item of the mount already out, used again: it goes away rather than being swapped for a copy of itself. A
    // mount item whose use is the CastAbility sends this trigger on every use, so this is its dismiss; a rider is
    // taken off first (desummon_mount). The cast itself is still confirmed after this (handle_ability_trigger): the client
    // predicted it and waits for the answer, so it is not skipped, and its summon animation plays on a dismiss too.
    if (aoc::net::mount_item_use_dismisses(cs.active_mount ? std::optional<uint64_t>(cs.active_mount->item_id) : std::nullopt,
                                           cs.active_mount && cs.active_mount->dissolving_until.has_value(), *item))
        return desummon_mount(cs, client_key, "its item was used again");
    const auto* mount = mount_catalog().find(*item);
    summon_mount(cs, client_key, state, *item, mount ? mount->name : fmt::format("{:#x}", *item), used_instance);
}

aoc::world::MountDress GameServer::mount_dress(const aoc::world::CharacterSnapshot& state,
                                   const aoc::world::MountClass& mount) {
    const auto slot = aoc::world::cosmetic_slot(mount.mount_type);
    if (!slot) return {&mount, nullptr, {}};
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(state.identity.id); }
    catch (const std::exception& ex) {
        spdlog::warn("[Mount] Inventory of {} not read for a mount cosmetic: {}", state.identity.name, ex.what());
        return {&mount, nullptr, {}};
    }
    uint64_t worn = 0;
    if (inventory)
        if (const auto it = inventory->equipment.find(static_cast<aoc::items::EquipSlot>(*slot));
            it != inventory->equipment.end())
            worn = it->second.variant.item_id;
    auto dress = aoc::world::dress_mount(mount_catalog(), mount, worn);
    if (!dress.refused.empty()) {
        const auto* cosmetic = mount_catalog().cosmetic(worn);
        spdlog::info("[Mount] {}'s {} in slot {} does not dress {}: {}", state.identity.name,
                     cosmetic ? cosmetic->display_name : fmt::format("{:#x}", worn), static_cast<unsigned>(*slot),
                     mount.display_name.empty() ? mount.name : mount.display_name, dress.refused);
    }
    return dress;
}

void GameServer::summon_mount(ClientState& cs, const std::string& client_key,
                  const aoc::world::CharacterSnapshot& state, uint64_t item_id, const std::string& name,
                  const std::string& used_instance) {
    namespace emit = aoc::protocol::emit;
    const auto* mount = mount_catalog().find(item_id);
    if (!mount) {
        spdlog::info("[Mount] {} has no actor class in the design data", name);
        return;
    }
    // A class the client does not have spawns nothing there, and the
    // player would be handed an actor that does not exist:
    // "LoadingScreen: Created: AAoCPlayerController - No valid pawn",
    // for good (the Horse, live 2026-09-22).
    if (!mount->in_client) {
        spdlog::warn("[Mount] {} is not summoned: its Blueprint {} is not in the installed client",
                     mount->name, mount->class_path);
        return;
    }
    // Its health is its item's (world/mount_vitals.h; docs/mounts.md "Health"): a dead mount inside its self-revive
    // lock is not summoned, and the player is told so as retail's client words it; past the lock the summon revives it.
    // Asked before anything is put away or spawned. The copy is the one the player used: retail's death writes the lock
    // on the item found by its GUID (InterServerReceivePersistedMountData protocol-ref, via protocol-ref), and
    // ServerSummonMount (protocol-ref) reads the lock of the item it is handed, so two items of one class each have
    // their own health and lock (kenways-round-4\mount-cooldown\research.md 2.1, 2.3).
    const auto instance = item_instance_guid(state.identity.id, item_id, used_instance);
    // The slot lock of a trade (docs/player-trade.md:3336-3351): a mount in the offer of the player's trade is not summoned, and the player is told so in retail's words, as ServerSummonMount does
    // when the item of the call is one of the player's own offer (docs/player-trade.md:1762-1772); a mount that is not in the offer is summoned during a trade. The copy asked about is the
    // one the use named, else the first in the bag (item_instance_guid). Asked before the dead mount's lock below: a mount both offered and dead is refused as offered, with this callout
    // (decided 2026-10-24). Both callers come through here, the use that waited (settle_pending_mount_use) and the trigger (summon_from_trigger); the trigger is ended rather than
    // confirmed (handle_ability_trigger), as a dead mount's is.
    if (trade_service_.offered(client_key, instance)) {
        send_expiring_callout(cs, cs.addr, client_key, aoc::player_trade::kMountOfferedCalloutText);
        cs.mount_summon_locked = true;
        spdlog::info("[Mount] {}'s {} is not summoned: it is in the offer of its trade (\"{}\")", client_key, name,
                     aoc::player_trade::kMountOfferedCalloutText);
        return;
    }
    const auto vitals_key = mount_vitals_key(state.identity.id, instance, item_id);
    if (mount_summon_refused(cs, client_key, vitals_key, mount->display_name.empty() ? mount->name : mount->display_name))
        return;
    // What the player wears for this kind of mount: retail spawns the
    // class that cosmetic names in place of the mount's own
    // (world/mount_catalog.h, `dress_mount`; docs/mounts.md, "Mount
    // cosmetics"). The Gilded Scarab worn, the Dynasty Beetle comes out
    // gold; nothing worn, or a cosmetic retail would refuse, and it comes
    // out as it always has.
    const auto dress = mount_dress(state, *mount);
    aoc::net::CharacterPosition where{0, 0, 0};
    if (cs.position_current) where = *cs.position_current;
    else if (cs.position_last_saved) where = *cs.position_last_saved;
    else {
        // The store can throw, and this runs on the receive thread with no
        // catch above it (handle_item_used).
        std::optional<aoc::net::CharacterPosition> stored;
        try { stored = position_store_.load(cs.char_id, cs.position_world); }
        catch (const std::exception& ex) {
            spdlog::warn("[Mount] Position of {} not read: {}", state.identity.name, ex.what());
            return;
        }
        if (stored) where = *stored;
        else {
            spdlog::info("[Mount] {} has no known position yet; nothing spawned", state.identity.name);
            return;
        }
    }
    // Asked before the mount out goes: while it is ridden, its moves are the rider's. On a floor right now, not
    // within a jump's grace: their z in the air is no floor, and the floor they left need not be under them.
    const bool rider_grounded = contender_floor(cs, std::chrono::steady_clock::now()).on_floor_now;
    // One mount out at a time: the one already out goes away first, and
    // it goes at once rather than walking off dissolving -- its channel
    // and its GUIDs are needed back before the next one can have them.
    if (cs.active_mount) {
        desummon_mount(cs, client_key, "another mount was summoned");
        if (cs.active_mount) {
            cs.active_mount->dissolving_until = std::chrono::steady_clock::now();
            settle_mount_effects(cs, client_key);
        }
    }
    constexpr double kSummonDistanceCm = 620.0, kSummonLeftDeg = 8.0;
    const double facing = cs.facing_deg;
    const double bearing = (facing - kSummonLeftDeg) * 3.14159265358979323846 / 180.0;
    const double step_x = kSummonDistanceCm * std::cos(bearing), step_y = kSummonDistanceCm * std::sin(bearing);
    // On a ship's deck the ground under that point is the sea's: the mount
    // stands on the deck, the same step from the rider's place on it, and goes
    // with the ship (`summon_deck`, `carry_deck_mounts`; docs/boats.md 4.12).
    const auto summoned_on = summon_deck(cs, step_x, step_y);
    double mount_x = 0, mount_y = 0, mount_z = 0;
    std::string ground_note;
    if (summoned_on) {
        if (const auto* boat = deck_ship_of(summoned_on->object, summoned_on->server, summoned_on->randomizer)) {
            const auto at = deck_place_now(*boat, *summoned_on);
            mount_x = at[0];
            mount_y = at[1];
            mount_z = at[2];
            ground_note = fmt::format("on {}'s deck at ({:.0f}, {:.0f}, {:.0f}) on part {:#x}", boat->name,
                                      summoned_on->relative[0], summoned_on->relative[1], summoned_on->relative[2],
                                      summoned_on->object);
        } else if (const auto at = caravan_deck_place_now(cs, *summoned_on)) {
            mount_x = (*at)[0];
            mount_y = (*at)[1];
            mount_z = (*at)[2];
            ground_note = fmt::format("on caravan deck at ({:.0f}, {:.0f}, {:.0f}) on part {:#x}",
                                      summoned_on->relative[0], summoned_on->relative[1], summoned_on->relative[2],
                                      summoned_on->object);
        }
    } else {
        // On the world's ground under that point -- the rider's own height put
        // the mount half in a slope or a rock (docs/mounts.md, "Where a summoned
        // mount stands"); no ground known there, or a rider on a floor the files
        // do not hold, the rider's height. Looked for from no lower than the
        // landscape's surface there while the rider is in the open: from the
        // rider's feet, up a steep slope, it stood on a cliff mesh buried in the
        // hill (Round 18 bug 12).
        const auto spot =
            mount_spawn_spot(where[0] + step_x, where[1] + step_y, where[0], where[1], where[2], rider_grounded);
        mount_x = spot.x;
        mount_y = spot.y;
        mount_z = spot.z;
        ground_note = spot.known ? fmt::format("on the world's ground, moved {:.0f} cm aside, z {:+.0f} cm from the rider's",
                                               spot.moved_cm, mount_z - where[2])
                                 : fmt::format("{}: {}, z {:+.0f} cm from the rider's",
                                               mount_z > where[2] ? "the landscape's height" : "rider's height",
                                               aoc::world::describe(spot.why), mount_z - where[2]);
    }
    // This runs inside the RPC dispatch, which holds the client lock, so
    // the payload is built here and shipped with the locked send. The
    // emitter's own spawn() takes the lock again and would deadlock --
    // which is exactly what the first attempt did.
    // A block per class opened (net/npc/mount_channels.h, `mount_guid_block_key`): the open exports its parts by
    // name, and a GUID the client has known under another name closes the connection (issue #225).
    const auto block = allocate_player_block(aoc::net::mount_guid_block_key(state.identity.id, dress.opened->class_path));
    if (!block.is_valid()) {
        spdlog::warn("[Mount] No NetGUID block for {}", state.identity.name);
        return;
    }
    // The next place round the ring: the channel, and the matching slot
    // of the block for the actor and its components, so both are reused
    // together and only after that channel's close (net/npc/mount_channels.h).
    // A fresh GUID per summon: the client keeps the previous actor until
    // it is told otherwise, and two actors must not share an id. Every
    // bunch on the channel is kept for resending, its close too, so the
    // ring steps over a channel the client has not acknowledged all of yet
    // -- the one just put away above among them -- or one the record ever
    // let go of unacknowledged (`next_mount_slot`; docs/mounts.md "Resent").
    static_assert(aoc::net::kMountGuidStride * aoc::net::kMountChannelCount <=
                  aoc::protocol::NetGuidAllocator::kBlockSize);
    static_assert(aoc::net::MountLayout::kSpan <= aoc::net::kMountGuidStride);
    const auto pick = aoc::net::next_mount_slot(cs.mounts_spawned, cs.reliable_resend);
    cs.mounts_spawned += pick.skipped + 1;
    const uint32_t slot = pick.slot;
    if (!pick.settled)
        spdlog::warn("[Mount] {}: none of the eight mount channels is settled (each still waits for the client's word "
                     "on a bunch, or lost one for good); the summon takes channel {} anyway",
                     state.identity.name, aoc::net::kMountFirstChannel + slot);
    else if (pick.skipped)
        spdlog::info("[Mount] {}'s summon steps over {} mount channel(s) the client has not settled, to channel {}",
                     state.identity.name, pick.skipped, aoc::net::kMountFirstChannel + slot);
    const uint64_t actor_id = block.base + aoc::net::kMountGuidStride * slot;
    emit::FIntrepidNetworkGUID actor{actor_id, 60u, aoc::protocol::randomizer_for(actor_id)};
    const uint32_t channel = aoc::net::kMountFirstChannel + slot;
    // Where this open's reliable count starts. Every mount used to open at
    // 954 on whichever of the eight channels came round, which is only
    // right the first time: on a channel put away before -- or at the
    // ninth summon, back on the first channel -- the client's InReliable
    // is already past that, and an open at or below it is dropped without
    // a word ("an open that starts over at 954 is discarded as
    // outdated"). Continue the channel's own count, and keep the fixed
    // start for a channel this connection has never used.
    const uint32_t first_seq = aoc::net::NpcEmitter::first_open_sequence(reliable_sequence_sent(cs, channel));
    // Its owner, by the character's FGuid: the ride input is the owner's alone.
    const auto owner_guid = emit::CharacterGuidCodec::parse(state.identity.id);
    const auto owner = owner_guid.value_or(std::array<uint32_t, 4>{});
    using emit::MountLinkCodec;
    static_assert(kMountRideZone == MountLinkCodec::kRiderZone);
    // Everything the open carries besides the class: its parts, named as
    // the opened class names them, and the blocks retail's summon open
    // carries about the creature, in the handle order its exports come in
    // (net/npc/summoned_mount.h, which test_mount_open builds the same
    // way). What the item decides stays the mount's own: the item
    // instance it came out of, its stats, and a crate mule's
    // MuleStorageState (trading.inl, `summoned_mule_storage`). Its Dash is
    // the opened class's, which the build sets (`sprint_ability`).
    aoc::net::SummonedMount open;
    open.actor = actor;
    open.owner_guid = owner_guid;
    open.owner_name = state.identity.name;
    open.creature_guid = creature_guid(actor);
    open.owner_alignments = guild_service_ ? guild_service_->alignments(client_key, state.identity.id)
                                           : pawn_alignments(client_key);
    open.item_instance = instance;
    // The sheet of the item's own class, dressed or not (retail's dressed open, tank_mounts_20260212_142505 pkt 73,
    // carries its item's level), and the health its item kept: full for an item that kept none, the maximum again for
    // one revived past its lock (world/mount_vitals.h, `summoned_vitals`).
    const auto sheet = mount_sheet_of(*mount);
    bool revived = false;
    const auto stored = mount_vitals_.find(vitals_key);
    const auto vitals = aoc::world::summoned_vitals(
        stored == mount_vitals_.end() ? std::nullopt : std::optional<aoc::world::MountVitals>(stored->second),
        sheet->max_health, unix_seconds(), &revived);
    // Revived: its item's lock is over (the client's own timer has already taken the overlay off at its end).
    if (revived) aoc::items::ItemLocks::instance().clear(instance);
    open.mule_storage = mount->saddle_bags ? summoned_mule_storage(state, item_id) : std::nullopt;
    const float cargo_speed_mult = open.mule_storage
                                       ? static_cast<float>(trade_settings().mule_speed_mult_for(*open.mule_storage))
                                       : 1.0f;
    // This server's own rule: the summoned item's rarity speeds the mount up (config/mount-stats.json "rarity_speed",
    // docs/mounts.md "Speed by rarity"). The mount item's own, whatever cosmetic it is dressed as. It rides in the
    // open's MoveSpeedMult with the mule's cargo, and `GameServer::mount_speed` keeps it in every later change.
    const uint8_t item_rarity = summoned_item_rarity(state.identity.id, item_id, instance);
    const float rarity_speed = static_cast<float>(mount_stats_catalog().rarity_speed(item_rarity));
    open.stats = aoc::world::mount_open_stats(*sheet, vitals.health, cargo_speed_mult * rarity_speed);
    if (dress.dressed() && sheet->from_data) open.level = static_cast<int32_t>(sheet->level);
    // The real mount's class under a cosmetic: OriginalMountClass (handle 4), with which the client takes the real
    // mount's movement stats and abilities (docs/mounts.md, "Mount cosmetics"). Not written when the cosmetic names
    // the mount's own class. The sprint ability is likewise the real mount's (`FMountCosmeticHelper` copies
    // DefaultAbilities from OriginalMount, #2069) so aquatic mounts dressed as ground-base cosmetics keep swim-sprint.
    if (dress.dressed() && dress.opened->class_path != mount->class_path) open.original_class = mount->class_path;
    open.sprint_ability = mount->sprint_ability;
    open.stat_key = kMountStatArrayKey;
    open.dissolve_step = kMountDissolveStep;
    const auto mule_storage = open.mule_storage;
    const auto label = mount->display_name.empty() ? mount->name : mount->display_name;
    // The class opened: the dressed one, unless its open cannot be cut
    // into pieces a packet carries, when the mount comes out plain
    // rather than not at all.
    const aoc::world::MountClass* opened = dress.opened;
    const auto rider = pawn_reference(client_key);
    const emit::FIntrepidNetworkGUID rider_guid{rider.object_id, rider.server_id, rider.randomizer};
    // Standing, not driven: a SimulatedProxy until someone gets on, as retail opens it. Opened autonomous, the
    // client drove an actor nobody owned -- "CallServerMovePacked: Failed to find a NetConnection" -- and its
    // unanswered moves piled up to the 96-move limit. Its authority Role and the pawn that summoned it go beside
    // the role (NpcEmitter::summoned_actor_state). The exports are cut at their entries into pieces of their own
    // when they are longer than one fragment, as retail cuts them (a dressed mount's took 14073 bits in two
    // pieces on 2026-09-30, and the exports piece was a datagram the client dropped unread), then the content in
    // pieces a packet can carry: retail's own mount open is three pieces, 12423 bits
    // (summoned_mount_open, net/npc/summoned_mount.h).
    const auto role = static_cast<uint8_t>(cs.mount_handover ? 2 : 1);
    aoc::net::SummonedMountOpen built;
    try {
        try {
            built = aoc::net::summoned_mount_open(open, *opened, mount_x, mount_y, mount_z, facing, role, rider_guid,
                                                  channel, first_seq, kMountOpenPieceBits);
        } catch (const std::invalid_argument& ex) {
            if (!dress.dressed()) throw;
            spdlog::warn("[Mount] {} dressed as {} cannot be cut into pieces a packet carries ({}); it is summoned "
                         "plain", label, dress.cosmetic->display_name, ex.what());
            opened = mount;
            open.level.reset();   // its own class: its own level, as a plain open says it
            open.original_class.clear();   // and no real mount under it
            // And its own class's GUIDs: the plain class names its parts as the dressed one may not, so the
            // same ring slot is taken in the plain class's block.
            const auto plain_block = allocate_player_block(
                aoc::net::mount_guid_block_key(state.identity.id, mount->class_path));
            if (!plain_block.is_valid()) {
                spdlog::warn("[Mount] No NetGUID block for {}", state.identity.name);
                return;
            }
            const uint64_t plain_id = plain_block.base + aoc::net::kMountGuidStride * slot;
            actor = emit::FIntrepidNetworkGUID{plain_id, 60u, aoc::protocol::randomizer_for(plain_id)};
            open.actor = actor;
            open.creature_guid = creature_guid(actor);
            built = aoc::net::summoned_mount_open(open, *opened, mount_x, mount_y, mount_z, facing, role, rider_guid,
                                                  channel, first_seq, kMountOpenPieceBits);
        }
    } catch (const std::exception& ex) {
        spdlog::warn("[Mount] {} could not be built: {}", opened->class_path, ex.what());
        return;
    }
    // Ahead of the actor, as retail sends it (3.347, 28 ms before the
    // open): the player has a mount out -- MountablePet, which also fills
    // the Skillbook's Vehicle & Mount section -- and its bar is cleared
    // and refilled with the Dash of the class the open was built for. The
    // mount then arrives into a client that already knows to expect it.
    // Built first, so a mount that cannot be opened is not announced.
    if (!send_pawn_blocks(cs, cs.addr, client_key,
                          MountLinkCodec::summoned(interact_info_guid(client_key), actor.ObjectId,
                                                   actor.ServerId, actor.Randomizer)))
        spdlog::warn("[Mount] {}'s MountablePet could not be sent", state.identity.name);
    send_mount_bar(cs, client_key, open.sprint_ability);
    const auto& pieces = built.pieces;
    const size_t payload_bits = built.payload_bits;
    // Each piece kept for resending, as deliver_open keeps a population
    // open's: a piece the client reports lost goes again under its own
    // sequence, where before it held every later bunch on the channel back
    // for the rest of the summon -- the Dash's KnownAbilities among them
    // (docs/mounts.md, "Resent"). The ring above never reopens a channel
    // while any of this is unacknowledged.
    for (size_t i = 0; i < pieces.size(); ++i) {
        const auto& bunch = pieces[i];
        const auto sent = send_bunch_packet_locked(cs, client_key, cs.addr, bunch.data(), bunch.bit_pos());
        if (!sent) {
            spdlog::warn("[Mount] {}: piece {} of the open could not be sent", mount->name, i);
            return;
        }
        remember_reliable(cs, client_key, *sent, channel, bunch.data(), bunch.bit_pos());
    }
    spdlog::warn("[Mount] ★ {} summoned for {} as actor {} on channel {} from chSeq {} at ({:.0f}, {:.0f}, {:.0f}) cm, "
                 "facing {:.0f} deg ({} bits in {} pieces), {}", label, state.identity.name, actor.ObjectId,
                 channel, first_seq, mount_x, mount_y, mount_z, facing, payload_bits, pieces.size(), ground_note);
    const bool dressed = dress.dressed() && opened == dress.opened;
    if (dressed)
        spdlog::info("[Mount] {} summons {} dressed as {} ({})", state.identity.name, label,
                     dress.cosmetic->display_name, opened->class_path.substr(opened->class_path.rfind('.') + 1));
    // From here on the actor exists on the client, so it is remembered
    // before anything else can fail: whatever the rest manages, a
    // dismiss has something to take down.
    ClientState::ActiveMount out;
    out.actor = actor;
    out.channel = channel;
    out.item_id = item_id;
    out.name = label;
    out.owner = owner;
    out.where = {mount_x, mount_y, mount_z};
    out.facing = facing;
    out.stat_key = kMountStatArrayKey;
    out.summoning_until = std::chrono::steady_clock::now() + kMountSummoningFor;
    out.rider_socket = open.socket;
    out.rider_scale = opened->rider_scale();
    out.class_path = opened->class_path;
    out.has_mount_component = !opened->mount_component.empty();
    out.has_interactable = !opened->interactable_component.empty();
    out.allows_underwater_breathing = opened->allows_underwater_breathing;
    out.cosmetic_item_id = dressed ? dress.cosmetic->item_id : 0;
    out.sprint_ability = open.sprint_ability;
    // What the open was made of, for the players watching this one: the same open, said again to each of them
    // (RemotePlayers, docs/remote-players.md "Mounts").
    out.summon = std::make_shared<const aoc::net::SummonedMount>(open);
    // A crate mule's MuleStorageState as its owner is told it by the open (no h12: Empty), kept up as it changes.
    out.mule_storage = open.mule_storage.value_or(emit::SaddleBagCodec::kEmpty);
    out.rarity_speed = rarity_speed;
    // The real mount's class's run speed, dressed or not: the client takes the real mount's movement through OriginalMountClass
    // (docs/mounts.md "Speeds by class").
    if (const auto* stats = mount_stats_catalog().find(mount->class_path)) {
        out.run_cm_s = stats->run_cm_s;
        out.swim_cm_s = stats->swim_cm_s;
        out.grounded = stats->fly_cm_s <= 0.0;
    }
    out.sheet = sheet;
    out.vitals = vitals;
    out.vitals_key = vitals_key;
    out.health_sent = vitals.health;
    out.deck = summoned_on;
    cs.active_mount = std::move(out);
    mount_effects_.bind(cs.active_mount->actor.ObjectId);
    store_mount_vitals(*cs.active_mount);
    // The rider's last Dash, if its window still runs: a dismiss and a summon do not make it ready (#1713).
    carry_mount_dash(cs, client_key);
    // The open placed it in the world; its owner's client is told the deck it stands on, after it.
    if (cs.active_mount->deck) tell_mount_base(cs, client_key, *cs.active_mount);
    static constexpr const char* kRarityNames[] = {"Common", "Uncommon", "Rare", "Heroic", "Epic", "Legendary"};
    const std::string rarity_name = item_rarity < std::size(kRarityNames) ? kRarityNames[item_rarity] : std::to_string(item_rarity);
    spdlog::info("[Mount] {} comes out at {:.0f} of {:.0f} health (level {}{}){}, rarity {}, speed x{:.2f}", label,
                 vitals.health, sheet->max_health, sheet->level,
                 sheet->from_data ? "" : ", no class stats: the old sheet",
                 revived ? ": revived, its self-revive cooldown over" : "",
                 rarity_name, rarity_speed);
    // A crate mule's saddle bags, which the open has no room for: bound
    // on its channel right after it (trading.inl, net/npc/saddle_bag_parts.h).
    if (mount->saddle_bags) send_saddle_bags(cs, client_key, *cs.active_mount, mule_storage);
    // OriginalMountClass (handle 4) goes in its own reliable bunch AFTER the open finishes: the open's
    // CallRepNotifies (protocol-ref) runs before PostNetInit/UMountComponent::BeginPlay (protocol-ref, protocol-ref)
    // sets BaseCharacterMount (+0x118), so handle 4 inside the open aborts OnRep_OriginalMountClass (protocol-ref).
    if (!open.original_class.empty() && cs.active_mount->has_mount_component) {
        const auto mcomp = mount_part(actor, aoc::net::MountLayout::kMountComponent);
        const auto orig = aoc::net::NpcEmitter::class_reference(open.original_class);
        if (!send_on_mount_channel(cs, client_key, channel,
                                   MountLinkCodec::original_mount_class(
                                       {mcomp.ObjectId, mcomp.ServerId, mcomp.Randomizer},
                                       {orig.ObjectId, orig.ServerId, orig.Randomizer})))
            spdlog::warn("[Mount] {}'s OriginalMountClass could not be sent to {}", label, state.identity.name);
    }
    if (cs.mount_handover) ride_mount(cs, client_key, kMountRideZone);
}

void GameServer::set_mount_speed(ClientState& cs, const std::string& client_key,
                     ClientState::ActiveMount& mount, float multiplier) {
    const auto previous = mount.stat_key;
    const std::vector<aoc::wire::StatArrayItem> speed{{8, 0x00006357c09a5679ULL, multiplier}};
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::CharacterReplicationCodec::stats_component_at(
                                   speed, mount_part(mount.actor, kMountStats).ObjectId, mount.actor.ServerId,
                                   mount.actor.Randomizer, ++mount.stat_key, static_cast<int32_t>(previous),
                                   aoc::protocol::emit::CharacterReplicationCodec::kEveryoneStats))) {
        spdlog::warn("[Mount] {}'s speed could not be sent", mount.name);
        return;
    }
    spdlog::info("[Mount] {} moves at {:.2f}x", mount.name, multiplier);
}

bool GameServer::handle_mount_component_rpc(ClientState& cs, const std::string& client_key, uint32_t channel,
                                const uint8_t* data, size_t data_len, size_t pos, size_t end) {
    if (!cs.active_mount || cs.active_mount->channel != channel) return false;
    // The block's header, read the way every component handler reads it (aoc::net::rpc::read_component_call).
    const auto call = aoc::net::rpc::read_component_call(data, data_len, pos, end, kAbilityComponentFieldMax);
    if (!call) return false;
    const auto& parts = *cs.active_mount;
    const bool on_ability = call->object_id == mount_part(parts.actor, kMountAbilityComponent).ObjectId;
    const bool on_mount_component = call->object_id == mount_part(parts.actor, kMountComponent).ObjectId;
    if (!on_ability && !on_mount_component) return false;
    // The MountComponent's own RPCs -- `ServerMountSpecialAction` is the
    // one a flying mount's takeoff would arrive on -- have no rule here
    // yet, and the client is the only thing that can say which field it
    // is. Naming it is how the next one gets found.
    if (on_mount_component) {
        spdlog::info("[Mount] {} sent field {} on the MountComponent ({} parameter bits); "
                     "nothing here answers it yet", client_key, call->field, call->parameter_bits);
        return false;
    }
    if (call->field != kServerTriggerAbility) return false;
    const auto triggered = aoc::net::rpc::read_triggered_ability(data, data_len, *call, end);
    if (!triggered) return false;   // too short to hold a record, or the record was not written
    const auto record = *triggered;
    // The mount's own Dash, the one its bar and KnownAbilities named.
    if (record != parts.sprint_ability) {
        spdlog::info("[Mount] {} triggered {:#x} on its mount, whose Dash is {:#x}; no rule here answers it",
                     client_key, record, parts.sprint_ability);
        return false;
    }
    auto& mount = *cs.active_mount;
    namespace emit = aoc::protocol::emit;
    // Retail's answer, 86 ms after the trigger (net/npc/mount_sprint.h): the
    // Dash's entry in the mount's own Cooldowns -- and ahead of it the last
    // Dash's removal, when this one came in the grace before that one's end
    // -- then the speed. Inside the last Dash's window it is refused and gets
    // neither: the client greys the button for those 30 s itself, so a trigger
    // inside them is a client out of step, and the server's window is what a
    // second Dash used to slip through. The refusal is retail's answer to any
    // refused trigger, `ClientEndAbility(ClientInstanceId)` on the component
    // it came in on, once per instance (MountSprint::refuse): the client's own
    // predicted use is ended rather than left to run unanswered.
    const double now = synchronized_seconds();
    const auto use = mount.sprint.trigger(record, now, mount_sprint_cooldown(record));
    const auto ability = mount_part(mount.actor, kMountAbilityComponent);
    if (!use) {
        const double ready = mount.sprint.ready_at().value_or(now);
        const int32_t instance = aoc::net::rpc::read_triggered_instance(data, data_len, *call, end);
        const bool ended = mount.sprint.refuse(instance, [&] {
            try {
                return send_on_mount_channel(cs, client_key, mount.channel,
                                             emit::EndAbilityCodec::client_end_ability_at(ability, instance));
            } catch (const std::exception& ex) {
                spdlog::warn("[Mount] {}'s refused Dash: the end of use {} not built: {}", mount.name, instance,
                             ex.what());
                return false;
            }
        });
        spdlog::info("[Mount] {}'s Dash on {} is refused (refusal {} on this mount): the last one's window runs until "
                     "{:.3f}, {:.2f} s from now; use {} {}", client_key, mount.name, mount.sprint.refusals(), ready,
                     ready - now, instance, ended ? "ended (ClientEndAbility)" : "already ended, or the end not sent");
        return true;
    }
    try {
        if (use->ended &&
            !send_on_mount_channel(cs, client_key, mount.channel,
                                   emit::CooldownCodec::cooldown_ended_at(ability, use->ended->key, use->ended->base,
                                                                          use->ended->item)))
            spdlog::warn("[Mount] {}'s last Dash entry could not be taken out", mount.name);
        if (!send_on_mount_channel(cs, client_key, mount.channel,
                                   emit::CooldownCodec::cooldown_at(ability, use->key, use->item, use->cooldown)))
            spdlog::warn("[Mount] {}'s Dash cooldown could not be sent", mount.name);
    } catch (const std::exception& ex) {
        spdlog::warn("[Mount] {}'s Dash cooldown not built: {}", mount.name, ex.what());
    }
    // The window is the rider's: a mount dismissed and summoned again inside it gets it back (carry_mount_dash).
    cs.mount_dash = use->cooldown;
    mount.sprint_until = std::chrono::steady_clock::now() +
                         std::chrono::milliseconds(static_cast<int>(kMountSprintSeconds * 1000));
    // The Dash's own share, 0.35 x the MoveSpeedMult it finds (its record's `0.35 * GetStat(GetSource(),
    // MoveSpeedMult)`): 1.35 off a road, as retail's, 1.755 on a T4 one (docs/mounts.md "Roads").
    mount.sprint_bonus = aoc::world::mount_sprint_bonus(mount.road_bonus);
    set_mount_speed(cs, client_key, mount, mount_speed(mount));
    spdlog::info("[Mount] {} sprints for {:.0f}s; its Dash {:#x} is entry {} of the mount's Cooldowns (key {}), "
                 "{:.0f} s until {:.3f}", mount.name, kMountSprintSeconds, record, use->item, use->key,
                 use->cooldown.ends - use->cooldown.started, use->cooldown.ends);
    return true;
}

double GameServer::mount_sprint_cooldown(uint64_t record) {
    const auto* definition = ability_catalog().find(record);
    if (definition && !definition->cooldown.empty()) {
        char* end = nullptr;
        const double seconds = std::strtod(definition->cooldown.c_str(), &end);
        if (end && end != definition->cooldown.c_str() && *end == '\0' && seconds >= 0.0) return seconds;
    }
    spdlog::warn("[Mount] Dash {:#x} has no plain cooldown in the design data ({}); {:.0f} s is used", record,
                 definition ? "\"" + definition->cooldown + "\"" : std::string("no record"), kMountSprintCooldownSeconds);
    return kMountSprintCooldownSeconds;
}

void GameServer::carry_mount_dash(ClientState& cs, const std::string& client_key) {
    if (!cs.active_mount || !cs.mount_dash) return;
    auto& mount = *cs.active_mount;
    const double now = synchronized_seconds();
    const auto use = mount.sprint.resume(mount.sprint_ability, *cs.mount_dash, now);
    if (!use) {
        cs.mount_dash.reset();   // its window is over: nothing left to carry
        return;
    }
    // On the new actor's AbilityComponent, after its open, as a Dash's own entry goes (handle_mount_component_rpc).
    try {
        if (!send_on_mount_channel(cs, client_key, mount.channel,
                                   aoc::protocol::emit::CooldownCodec::cooldown_at(
                                       mount_part(mount.actor, kMountAbilityComponent), use->key, use->item,
                                       use->cooldown)))
            spdlog::warn("[Mount] {}'s carried Dash cooldown could not be sent", mount.name);
    } catch (const std::exception& ex) {
        spdlog::warn("[Mount] {}'s carried Dash cooldown not built: {}", mount.name, ex.what());
    }
    spdlog::info("[Mount] {} summoned inside {}'s last Dash window: entry {} of its Cooldowns (key {}), {:.2f} s left "
                 "until {:.3f}", mount.name, client_key, use->item, use->key, use->cooldown.ends - now,
                 use->cooldown.ends);
}

void GameServer::settle_mount_effects(ClientState& cs, const std::string& client_key) {
    if (!cs.active_mount) return;
    auto& mount = *cs.active_mount;
    const auto now = std::chrono::steady_clock::now();
    const auto component = mount_component_reference(mount);
    const bool component_known = has_mount_component(mount);
    if (mount.summoning_until && now >= *mount.summoning_until) {
        mount.summoning_until.reset();
        if (component_known &&
            !send_on_mount_channel(cs, client_key, mount.channel,
                                   aoc::protocol::emit::MountLinkCodec::mount_flag(
                                       component, aoc::protocol::emit::MountLinkCodec::kIsSummoning, false)))
            spdlog::warn("[Mount] {} could not be told its summoning is over", mount.name);
    }
    // Its Sprint runs out: back to what its road gives (1.0 off every road).
    if (mount.sprint_until && now >= *mount.sprint_until) {
        mount.sprint_until.reset();
        mount.sprint_bonus = 0;
        set_mount_speed(cs, client_key, mount, mount_speed(mount));
    }
    // Its Dash's window is over: the entry comes out of the mount's
    // Cooldowns, as retail's does 30 s after it went in, two keys on
    // (net/npc/mount_sprint.h). Whether or not the mount is leaving: until
    // its close the actor is still the client's.
    if (const auto ended = mount.sprint.settle(synchronized_seconds())) {
        try {
            if (send_on_mount_channel(cs, client_key, mount.channel,
                                      aoc::protocol::emit::CooldownCodec::cooldown_ended_at(
                                          mount_part(mount.actor, kMountAbilityComponent), ended->key, ended->base,
                                          ended->item)))
                spdlog::info("[Mount] {}'s Dash is ready again: entry {} taken out of its Cooldowns (key {} on {})",
                             mount.name, ended->item, ended->key, ended->base);
            else
                spdlog::warn("[Mount] {}'s Dash entry {} could not be taken out", mount.name, ended->item);
        } catch (const std::exception& ex) {
            spdlog::warn("[Mount] {}'s Dash entry removal not built: {}", mount.name, ex.what());
        }
    }
    // Its road (features/roads/net/game_server_roads.cpp, docs/mounts.md "Roads"): judged on every heartbeat too, so
    // a mount summoned onto a road, or left standing on one, holds the buff once it is out. A mount that has not moved
    // since it was last judged costs nothing here.
    if (!mount.dissolving_until) update_mount_road(cs, client_key);
    // Left standing and its owner gone more than 100 m from it: put away, as retail's mount bases ask
    // (kMountDesummonDistanceCm). Not while it is still being summoned: its place is not settled yet.
    if (!mount.dissolving_until && !mount.ridden && !mount.summoning_until && cs.position_current &&
        !aoc::config::dev_settings::flag("AOC_MOUNT_DISTANCE_DESUMMON_OFF")) {
        const auto& at = *cs.position_current;
        const double dx = at[0] - mount.where[0], dy = at[1] - mount.where[1], dz = at[2] - mount.where[2];
        if (const double apart = std::sqrt(dx * dx + dy * dy + dz * dz); apart > kMountDesummonDistanceCm)
            desummon_mount(cs, client_key, fmt::format("its owner is {:.0f} m from it", apart / 100.0));
    }
    if (!mount.dissolving_until) return;
    // A dismissed mount runs off while it dissolves rather than fading
    // where it stands: retail's moves it about eight and a half metres a
    // second for the whole three seconds (mount_dismiss_raptor 2.431
    // onwards), which is what its running animation is playing over.
    if (now < *mount.dissolving_until) {
        // A dead mount does not run: its body lies where it fell for its DeathLifespan (`mount_dies`).
        if (mount.vitals.dead) return;
        // Nor does one on a ship's deck: three seconds at that pace is longer than the Corsair, and a run in the world
        // leaves a sailing ship behind. It dissolves where it stands, going with the ship (`carry_deck_mounts`).
        // INFERRED: no dismissal at sea was captured.
        if (mount.deck) return;
        const double bearing = mount.facing * 3.14159265358979323846 / 180.0;
        const double step = kMountLeavesAtCmPerSecond * kHeartbeatSeconds;
        const double was_x = mount.where[0], was_y = mount.where[1];
        mount.where[0] += step * std::cos(bearing);
        mount.where[1] += step * std::sin(bearing);
        // Along the ground, its height over the floor kept: at one height for
        // all its 25 m it ran into a hill it left uphill (Round 18 bug 12).
        mount.where[2] = mount_run_off_z(was_x, was_y, mount.where[0], mount.where[1], mount.where[2]);
        // The creature encoder, one for every moving actor (bit for bit
        // what `MountLinkCodec::moving` wrote, test_npc_emitter). Sent
        // unreliably, as retail sends every one of its run-off moves
        // (mount_dismiss_raptor 2.431-5.435, 222-382 bits each; on the
        // mount's channel retail sends nothing reliable from the dismiss at
        // 2.370 to the close at 5.473): each says where the mount is now,
        // and the next one 200 ms later says it again. Reliable, they
        // were fifteen more bunches a dismiss on the channel's count, each
        // one more for a lost packet to hold the close behind (Discord bug
        // R2-4, docs/mounts.md "A dismissed mount that stayed").
        if (!send_unreliable_block(cs, cs.addr, client_key, mount.channel,
                                   aoc::net::NpcEmitter::movement_update(
                                       mount.where[0], mount.where[1], mount.where[2], mount.facing,
                                       kMountLeavesAtCmPerSecond * std::cos(bearing),
                                       kMountLeavesAtCmPerSecond * std::sin(bearing), 0, false,
                                       cs.movement_stamp(), uint8_t{1})))
            spdlog::warn("[Mount] {} could not be moved while it leaves", mount.name);
        return;
    }
    // Dissolved: the player has no mount out any more, the effect ends,
    // and only then does the actor go.
    //
    // Never with a rider still on it. desummon_mount takes the rider off
    // before the run-off starts and ride_mount refuses a mount on its way
    // out, so nobody should be seated here; if somebody is, they are taken
    // off first, while the server still knows what they ride. Forgotten
    // under its rider, the mount left every later Dismount with nothing to
    // answer (dismount_mount returns without an active mount), and the
    // player sat on until a relog (Discord bug R2-4).
    if (mount.ridden) {
        spdlog::warn("[Mount] {} dissolves with {} still on it; they are taken off first", mount.name, client_key);
        dismount_mount(cs, client_key, "its mount dissolved under it");
    }
    const auto channel = mount.channel;
    const auto name = mount.name;
    const auto answered = mount.answered_moves;
    if (!send_pawn_blocks(cs, cs.addr, client_key,
                          aoc::protocol::emit::MountLinkCodec::summoned(interact_info_guid(client_key), 0, 0, 0)))
        spdlog::warn("[Mount] {}'s MountablePet could not be cleared", client_key);
    if (component_known &&
        !send_on_mount_channel(cs, client_key, channel,
                               aoc::protocol::emit::MountLinkCodec::mount_flag(
                                   component, aoc::protocol::emit::MountLinkCodec::kIsDesummoning, false)))
        spdlog::warn("[Mount] {} could not be told its dissolve is over", name);
    mount_effects_.unbind(mount.actor.ObjectId);
    cs.active_mount.reset();
    forget_breath_head(cs);   // docs/breath.md: forget the mount's last head without a free lung refill underwater
    // The actor destroyed by closing its channel, on the channel's own
    // count, and kept for resending like everything before it on the
    // channel: a lost close left the mount standing on the client. It used
    // not to be kept, because a close resent once a later mount held the
    // index would take that mount down; the summon's ring now steps over a
    // channel until its close is acknowledged (`next_mount_slot`,
    // docs/mounts.md "Resent"). The count is kept afterwards, so the next
    // summon on this channel opens past it (NpcEmitter::first_open_sequence).
    if (!send_channel_close(cs, cs.addr, client_key, channel, CloseKept::Kept))
        spdlog::warn("[Mount] {}'s channel {} could not be closed", name, channel);
    spdlog::info("[Mount] {} has dissolved for {} (channel {} closed, {} of its moves answered there)", name,
                 client_key, channel, answered);
}

aoc::protocol::emit::MountLinkCodec::Reference GameServer::mount_component_reference(
        const ClientState::ActiveMount& mount) {
    const auto part = mount_part(mount.actor, kMountComponent);
    return {part.ObjectId, part.ServerId, part.Randomizer};
}

std::array<uint32_t, 4> GameServer::creature_guid(const aoc::protocol::emit::FIntrepidNetworkGUID& actor) {
    std::array<uint32_t, 4> out{};
    uint64_t hash = actor.ObjectId * 0x9E3779B97F4A7C15ULL ^ (uint64_t(actor.Randomizer) << 32);
    for (auto& word : out) {
        hash ^= hash >> 33; hash *= 0xFF51AFD7ED558CCDULL; hash ^= hash >> 29;
        word = static_cast<uint32_t>(hash);
    }
    return out;
}

aoc::protocol::emit::BunchWriter GameServer::pet_alignment_block(
        const aoc::protocol::emit::FIntrepidNetworkGUID& actor, const std::array<uint32_t, 4>& owner,
        const std::vector<aoc::protocol::emit::Alignment>& owner_alignments) {
    namespace emit = aoc::protocol::emit;
    const auto alignments = emit::AlignmentCodec::owned_creature(
        owner_alignments, aoc::world::MonsterDefinition::kInstigatorAlignment, creature_guid(actor), owner);
    return emit::write_subobject_rep_layout_block(
        pet_part(actor, kPetAlignment),
        emit::AlignmentCodec::inherited_and_own_properties(alignments.inherited, alignments.own));
}

std::array<uint32_t, 4> GameServer::item_instance_guid(const std::string& owner_id, uint64_t item_id,
                                                       const std::string& used_instance) {
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(owner_id); }
    catch (const std::exception& ex) {
        spdlog::warn("[Mount] Inventory of {} not read for the item instance: {}", owner_id, ex.what());
        return {};
    }
    if (!inventory) return {};
    // The copy the player used, while the bag still holds it as this item.
    if (!used_instance.empty())
        for (const auto& [slot, held] : inventory->backpack)
            if (held.variant.item_id == item_id && held.id == used_instance)
                if (const auto words = aoc::protocol::emit::CharacterGuidCodec::parse(held.id)) return *words;
    // Otherwise the first in the bag (a use that named no copy, as the trigger alone names none).
    for (const auto& [slot, held] : inventory->backpack)
        if (held.variant.item_id == item_id)
            return aoc::protocol::emit::CharacterGuidCodec::parse(held.id).value_or(std::array<uint32_t, 4>{});
    return {};
}

uint8_t GameServer::summoned_item_rarity(const std::string& owner_id, uint64_t item_id,
                                         const std::array<uint32_t, 4>& instance) {
    const auto& definitions = design_catalogs().definitions;
    try {
        uint32_t quality = definitions.at(item_id).default_quality;
        if (const auto inventory = inventory_repository().load(owner_id))
            for (const auto& [slot, held] : inventory->backpack)
                if (held.variant.item_id == item_id && held.creation &&
                    aoc::protocol::emit::CharacterGuidCodec::parse(held.id) == instance) {
                    quality = held.creation->quality;
                    break;
                }
        return definitions.rarity(item_id, quality);
    } catch (const std::exception& ex) {
        spdlog::warn("[Mount] Rarity of {:#x} not read ({}): Common", item_id, ex.what());
        return 0;
    }
}

std::vector<aoc::wire::StatArrayItem> GameServer::mount_stats() {
    return {
        {17, 0x0000631f5cd65678ULL, 1179.0f}, // Health
        {3,  0x0000631f5d125679ULL, 1179.0f}, // MaxHealth
        {18, 0x0000634d48455678ULL, 0.0f},    // Mana
        {6,  0x0000634d486d5679ULL, 1.0f},    // MaxMana
        {8,  0x00006357c09a5679ULL, 1.0f},    // MoveSpeedMult
        {10, 0x000063727e7656d0ULL, 1.0f},    // PhysicalPenetration
        {12, 0x000063727e7756e2ULL, 1.0f},    // MagicalPenetration
        {14, 0x5429e7c0562f018eULL, 10.0f},   // StealthLevel
        {16, 0x5429e594439b0079ULL, 1.1f},    // CharacterType
    };
}

aoc::protocol::emit::FIntrepidNetworkGUID GameServer::mount_part(const aoc::protocol::emit::FIntrepidNetworkGUID& actor,
                                                            uint64_t part) {
    return aoc::net::MountLayout::at(actor, part);
}

void GameServer::send_mount_bar(ClientState& cs, const std::string& client_key, uint64_t sprint_ability) {
    using aoc::protocol::emit::ActionbarCodec;
    const auto clear = ActionbarCodec::clear_for_instigators(
        {ActionbarCodec::kInstigatorVehicle, ActionbarCodec::kInstigatorMount}, ActionbarCodec::kVehicleBar);
    if (kClientClearActionbars && !send_controller_rpc(cs, cs.addr, client_key, kClientClearActionbars, clear))
        spdlog::warn("[Mount] The vehicle bar could not be cleared for {}", client_key);
    aoc::protocol::emit::ActionbarSlot sprint;
    sprint.bank = ActionbarCodec::kVehicleBar;
    sprint.slot = 0;
    sprint.use_type = 1;  // an ability
    sprint.instigator = ActionbarCodec::kInstigatorMount;
    sprint.ability_id = sprint_ability;
    if (!send_controller_rpc(cs, cs.addr, client_key, kClientReceiveActionbar,
                             ActionbarCodec::slot_payload({sprint}, false)))
        spdlog::warn("[Mount] The mount bar could not be sent to {}", client_key);
}

std::vector<aoc::protocol::emit::ActionbarSlot> GameServer::mount_bar_default(
        std::vector<aoc::protocol::emit::ActionbarSlot> bar) {
    using aoc::protocol::emit::ActionbarCodec;
    for (const auto& slot : bar)
        if (slot.bank == ActionbarCodec::kVehicleBar && slot.slot == 1) return bar;
    aoc::protocol::emit::ActionbarSlot dismount;
    dismount.bank = ActionbarCodec::kVehicleBar;
    dismount.slot = 1;
    dismount.use_type = 9;  // EActionbarUseType::Dismount
    dismount.instigator = ActionbarCodec::kInstigatorPlayer;
    bar.push_back(dismount);
    return bar;
}

void GameServer::ride_mount(ClientState& cs, const std::string& client_key, uint16_t zone) {
    if (!cs.active_mount || cs.active_mount->ridden) return;
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    // Not a mount on its way out (net::may_ride_own_mount). A dismissed
    // mount keeps its ride input open while it runs off, as retail's does
    // (mount_dismiss_raptor 2.370 says it again for its owner, the same
    // 245-bit stream as a dismount's), so an F pressed in those 3.1 s --
    // or the 78 that follows a summon by a second or so (1.2-1.7 s after
    // each of retail's captured opens, net/character/mount_interaction.h)
    // -- seated the rider on a mount the dissolve then forgot
    // (settle_mount_effects): every later Dismount found nothing to
    // answer until a relog (Discord bug R2-4). Whether retail refuses it
    // is in no capture; refusing it is inferred. The saddle bags refuse a
    // departing mule the same way (trading.inl, `use_saddle_bag`).
    if (!aoc::net::may_ride_own_mount(cs.active_mount->dissolving_until.has_value(), cs.active_mount->ridden)) {
        spdlog::info("[Mount] {} is not let on {}: it is dismissed and on its way; nothing is sent",
                     state->identity.name, cs.active_mount->name);
        return;
    }
    // A player seated on a trade wagon is not on its mount as well. The wagon's own boarding refuses the opposite order (CaravanService::why_not_ride: "it is on a mount"); this is
    // the other half. Boarded from the wagon's seat the mount would be handed the controller and the rider's seat, and `ridden` set, while the wagon still names the same connection as
    // its driver -- two vehicles authorised for one player, and a dismount that runs both teardowns (the first review of the caravans, CR1). Refused with a line in the log and
    // nothing sent, as the wagon refuses it: the player gets off the wagon first.
    if (caravans_.drives_a_wagon(client_key)) {
        spdlog::info("[Mount] {} is not let on {}: it is seated on a trade wagon, which it has to get off first; nothing is sent", state->identity.name, cs.active_mount->name);
        return;
    }
    // 0. A drain the rider still runs ends here, while the client is still
    // on its own pawn: on the mount it can no longer let go of it, and the
    // mount's moves would go on paying for it out of the rider's Stamina
    // (issue #163; `end_drains`, game_server_abilities.inl). Not part of
    // retail's order below, which no capture shows with a Sprint held.
    end_drains(cs, client_key, "ends: its holder got on a mount");
    end_rest(cs, cs.addr, client_key, "got on a mount");
    auto& mount = *cs.active_mount;
    const auto& actor = mount.actor;
    const auto rider = pawn_reference(client_key);
    // The order below is retail's, and it is not incidental. Handing the
    // controller the mount comes FIRST; the rider's own seat comes LAST.
    // Sent the other way round -- the seat first -- the client is told its
    // own pawn has no Controller and no PlayerState while that pawn is
    // still the one it possesses, and it lets go of a character it has
    // nothing to replace with.
    //
    // 1. ClientRestart: the controller possesses the mount.
    const auto parameters = aoc::wire::client_restart_parameters(actor.ObjectId, actor.ServerId,
                                                                 actor.Randomizer);
    aoc::protocol::emit::BunchWriter restart;
    restart.write_bit_range(parameters.data(), 0, kClientRestartParameterBits);
    if (!send_controller_rpc(cs, cs.addr, client_key, kClientRestartField, restart))
        spdlog::warn("[Mount] {} could not be given control of the mount", state->identity.name);
    // 2. The riding camera, and the mount's own bar.
    send_camera_mode(cs, client_key);
    send_mount_bar(cs, client_key, mount.sprint_ability);
    // 3. The animation of getting on, which the component plays for the
    // character that interacted with it: without it the rider appears in
    // the seat rather than climbing into it (mount_mounting_raptor 3.583,
    // UInteractableComponent::ClientSideHandleInteractionAnimation, its
    // first net function and the class cache's field 15). A class that
    // names no interactable had none exported, and has nothing to play it.
    if (mount_class_names(mount).interactable) {
        aoc::protocol::emit::BunchWriter parameters;
        parameters.write_bit(1);          // InteractingCharacter is written
        parameters.write_uint64(rider.object_id);
        parameters.write_uint32(rider.server_id);
        parameters.write_uint32(rider.randomizer);
        parameters.write_bit(1);          // InputIndex is written
        parameters.write_uint16(zone);
        if (!send_component_rpc(cs, cs.addr, client_key, mount.channel,
                                mount_part(actor, kMountInteractable), kInteractionAnimation,
                                aoc::protocol::emit::MountLinkCodec::kInteractableFields, parameters))
            spdlog::warn("[Mount] The mounting animation for {} could not be sent", state->identity.name);
    }
    // 4. The controller itself attached to the mount, with the mount as
    // its Pawn -- which is all retail's controller carries while its
    // player rides (3.583).
    {
        const auto capsule = mount_part(actor, kMountCapsule);
        const auto drives = aoc::protocol::emit::MountLinkCodec::controller_drives(
            {actor.ObjectId, actor.ServerId, actor.Randomizer},
            {capsule.ObjectId, capsule.ServerId, capsule.Randomizer},
            {actor.ObjectId, actor.ServerId, actor.Randomizer});
        if (!send_reliable_blocks(cs, cs.addr, client_key, kControllerChannel, drives))
            spdlog::warn("[Mount] {} could not be attached to the mount it drives", state->identity.name);
    }
    // 5. The mount becomes the rider's to drive: AutonomousProxy with the
    // rider's controller as Owner and Controller and its PlayerState
    // (3.584).
    const auto player = allocate_player_block(client_key);
    const auto controller = actor_reference(player.player_controller);
    if (!cs.mount_handover) {
        const auto player_state = actor_reference(player.player_state);
        if (!send_on_mount_channel(cs, client_key, mount.channel,
                                   aoc::protocol::emit::MountLinkCodec::driven_by(2, controller, player_state)))
            spdlog::warn("[Mount] {} could not be handed to {}", mount.name, state->identity.name);
    }
    // 6. The mount learns who is on it, as a change on the live actor.
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::net::NpcEmitter::rider_block(
                                   actor, {rider.object_id, rider.server_id, rider.randomizer})))
        spdlog::warn("[Mount] The rider link for {} could not be sent", state->identity.name);
    // 7. And it knows its Dash once someone rides it: the class's own
    // record (retail's Shoalskipper: MountAbility_Sprint_AllowSwimming in
    // KnownAbilities, movement_mounts pkt 1858).
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::AbilityComponentCodec::known_abilities_block_at(
                                   mount_part(actor, kMountAbilityComponent), {mount.sprint_ability})))
        spdlog::warn("[Mount] {}'s abilities could not be sent", mount.name);
    // 8. Only now the rider's own seat, on the mount's mesh, in the zone
    // it came in by, at the class's own socket (`rider_socket`, from
    // design/mount-classes.json at the summon; kMountSocket when the
    // class names none).
    const auto mesh = mount_part(actor, kMountMesh);
    const std::string socket = mount.rider_socket.empty() ? std::string(kMountSocket) : mount.rider_socket;
    const auto seat = aoc::protocol::emit::MountLinkCodec::seated_on(
        actor.ObjectId, actor.ServerId, actor.Randomizer, socket,
        {mesh.ObjectId, mesh.ServerId, mesh.Randomizer}, zone, mount.rider_scale);
    if (!send_pawn_blocks(cs, cs.addr, client_key, seat))
        spdlog::warn("[Mount] The seat for {} could not be sent", state->identity.name);
    // 8b. The seat has just cleared the rider's Controller, so its Owner is
    // the pawn's one connection to the server for the length of the ride:
    // without one the client drops every server RPC on the pawn
    // (ServerSetActiveTarget, ServerItemUsed) instead of sending it. The
    // login gives the pawn that Owner (MountLinkCodec::possessed_pawn);
    // this says it again where losing it costs a ride, as the
    // summon-into-saddle path did until merge b884c1be (live 2026-09-23:
    // ServerItemUsed arrived mid-ride). Retail's seat leaves Owner out
    // because it never changes, and the same value again changes nothing.
    if (!send_pawn_blocks(cs, cs.addr, client_key, aoc::protocol::emit::MountLinkCodec::owned_by(controller)))
        spdlog::warn("[Mount] {}'s pawn could not be kept its controller's", state->identity.name);
    // 9. And the rider's MountPtr.
    if (!send_pawn_blocks(cs, cs.addr, client_key,
                          aoc::protocol::emit::MountLinkCodec::mounted(interact_info_guid(client_key),
                                                                       actor.ObjectId, actor.ServerId,
                                                                       actor.Randomizer)))
        spdlog::warn("[Mount] The mount link for {} could not be sent", state->identity.name);
    mount.ridden = true;
    mount.ride_zone = zone;   // the zone onlookers are seated in too (RemotePlayers)
    // The ride starts where the mount stands: on its deck or in the world (ActiveMount::deck), not on the deck a ride
    // before it last stood on. The players watching keep that base until the ride's own moves name one
    // (RemotePlayers::mount_pass).
    mount.moves.deck = mount.deck;
    // A ride leaves no trail -- its moves come on the mount's channel --
    // and the ground it ends on does not join the ground it began on
    // (world/ground_trail.h; docs/creature-ai.md). Only with the trail
    // fed at all: a cut is cleared by the next grounded move the trail
    // is fed, and with `trail_chase` off none ever is, so the player's
    // floor would stay unknown for good (`contender_floor`).
    if (creature_ai().trail_chase.enabled) cs.ground_trail.cut();
    // What a creature asks of the rider's floor instead: the mount's own
    // moves (world/contender_ground.h; Discord bug #16). A summoned mount
    // stands on the ground, and so does the rider it is mounted from.
    mount.footing = aoc::world::MountFooting{};
    // Its own fall starts afresh from the first move it is ridden by (`feed_mount_fall`).
    mount.fall.reset();
    // Retail's CanBreathe (protocol-ref): a mount with bAllowsUnderwaterBreathing clears any open bar and drowning;
    // any other mount only forgets the pawn's last head so riding underwater cannot refill the reserve (#1010).
    if (mount.allows_underwater_breathing) clear_breath(cs, client_key);
    else forget_breath_head(cs);
    spdlog::info("[Mount] {} gets on {} (zone {}, socket {})", state->identity.name, mount.name, zone, socket);
}

void GameServer::send_camera_mode(ClientState& cs, const std::string& client_key) {
    aoc::protocol::emit::BunchWriter parameters;
    parameters.write_bit(1);      // the name is written
    parameters.write_bit(1);      // a hardcoded name
    parameters.write_sip(204);
    if (!send_controller_rpc(cs, cs.addr, client_key, kClientSetCameraModeField, parameters))
        spdlog::warn("[Mount] The camera mode could not be sent to {}", client_key);
}

bool GameServer::interact_own_mount(ClientState& cs, const std::string& client_key,
                        const aoc::protocol::emit::FIntrepidNetworkGUID& target, std::optional<uint16_t> zone_id) {
    if (!cs.active_mount) return false;
    const auto part = aoc::net::part_of_own_mount(cs.active_mount->actor, target, cs.active_mount->saddle_bags);
    if (part == aoc::net::MountPart::NotOwn) return false;
    if ((part == aoc::net::MountPart::SaddleBag1 || part == aoc::net::MountPart::SaddleBag2) &&
        zone_id != kMountRideZone) {
        use_saddle_bag(cs, client_key, part == aoc::net::MountPart::SaddleBag1 ? 0 : 1, zone_id);
        return true;
    }
    const auto ride = aoc::net::decide_mule_interaction(zone_id, part, false, {}, cs.active_mount->ridden);
    spdlog::info("[Mount] {} interacts with {:#x}/{}/{:#x} in zone {}", client_key, target.ObjectId,
                 target.ServerId, target.Randomizer, ride.zone);
    ride_mount(cs, client_key, ride.zone);
    return true;
}

bool GameServer::send_on_mount_channel(ClientState& cs, const std::string& client_key, uint32_t channel,
                           const aoc::protocol::emit::BunchWriter& block) {
    const uint32_t sequence = aoc::net::NpcEmitter::first_open_sequence(reliable_sequence_sent(cs, channel));
    aoc::protocol::emit::BunchWriter bunch;
    aoc::net::NpcEmitter::write_bunch_header(bunch, channel, sequence, static_cast<uint32_t>(block.bit_pos()));
    bunch.write_bit_range(block.data(), 0, block.bit_pos());
    const auto sent = send_bunch_packet_locked(cs, client_key, cs.addr, bunch.data(), bunch.bit_pos());
    if (!sent) return false;
    // Kept for resending, as every reliable bunch is (docs/mounts.md, "Resent").
    remember_reliable(cs, client_key, *sent, channel, bunch.data(), bunch.bit_pos());
    return true;
}

void GameServer::dismount_mount(ClientState& cs, const std::string& client_key, const std::string& why) {
    if (!cs.active_mount || !cs.active_mount->ridden) return;
    auto& mount = *cs.active_mount;
    const auto rider = pawn_reference(client_key);
    const auto parameters = aoc::wire::client_restart_parameters(rider.object_id, rider.server_id,
                                                                 rider.randomizer);
    aoc::protocol::emit::BunchWriter payload;
    payload.write_bit_range(parameters.data(), 0, kClientRestartParameterBits);
    if (!send_controller_rpc(cs, cs.addr, client_key, kClientRestartField, payload))
        spdlog::warn("[Mount] {} could not be given its own character back", client_key);
    send_camera_mode(cs, client_key);
    const auto player = allocate_player_block(client_key);
    const auto controller = actor_reference(player.player_controller);
    const auto player_state = actor_reference(player.player_state);
    {
        // Retail names the player's own CharacterMesh0 as the component
        // (4.644). That one is the client's to mint -- we never exported
        // it and have no GUID for it -- so the controller goes back onto
        // the pawn's root, which is where a controller sits anyway.
        const auto drives = aoc::protocol::emit::MountLinkCodec::controller_drives(
            {rider.object_id, rider.server_id, rider.randomizer}, {},
            {rider.object_id, rider.server_id, rider.randomizer});
        if (!send_reliable_blocks(cs, cs.addr, client_key, kControllerChannel, drives))
            spdlog::warn("[Mount] {} could not be attached to its own character again", client_key);
    }
    // Where the seat is: the mount's last reported position (its moves feed
    // position_current while ridden), the rider's capsule above it, as
    // retail's mount + (5, -54, +197).
    aoc::net::CharacterPosition seat{0, 0, 0};
    if (cs.position_current) seat = *cs.position_current;
    else if (cs.position_last_saved) seat = *cs.position_last_saved;
    // On a ship's deck (docs/boats.md 4.12 "On the deck"): the ride's last move stood on a part of a ship that is out and
    // that this connection holds. The mount stays on that deck, at that place on it, and goes with the ship
    // (`carry_deck_mounts`); the seat is that place as the ship is now, not where the last move found it.
    mount.deck.reset();
    if (mount.moves.deck) {
        const auto& on = *mount.moves.deck;
        const auto* boat = deck_ship_of(on.object, on.server, on.randomizer);
        if (boat && ship_known_to(cs, *boat)) {
            mount.deck = on;
            seat = deck_place_now(*boat, on);
        } else if (const auto at = caravan_deck_place_now(cs, on)) {
            mount.deck = on;
            seat = *at;
        }
    }
    // Where the mount itself stands (#1220): the seat is the ride's last move, and a dismount in the middle of a jump
    // or a fall finds that move in the air. The client is told the mount stands still where it is put (below) and keeps
    // it hanging there, so a mount let go while falling is put on the floor under it, as a summon stands one
    // (`mount_spawn_spot`). The rider still gets off at the seat and falls on its own. On a deck, or with no floor
    // known there, where it was, as before.
    auto stands = seat;
    if (!mount.deck && aoc::world::falling_movement_mode(mount.footing.movement_mode)) {
        const auto spot = mount_spawn_spot(seat[0], seat[1], seat[0], seat[1], seat[2]);
        if (spot.known) {
            stands = {spot.x, spot.y, spot.z};
            spdlog::info("[Mount] {}'s {} was let go in the air at z {:.0f}: it stands on the floor at ({:.0f}, {:.0f}, "
                         "{:.0f})", client_key, mount.name, seat[2], stands[0], stands[1], stands[2]);
        }
    }
    // And the way it faces: the ride's moves turned the mount (`active_mount->facing`, game_server_inbound.cpp), while
    // the character's own facing is still the one it got on with -- taken for the mount, it swung the mount back to
    // that heading at every dismount. The rider stands up facing where the mount faces.
    cs.facing_deg = mount.facing;
    if (!send_pawn_blocks(cs, cs.addr, client_key,
                          aoc::protocol::emit::MountLinkCodec::unseated(
                              seat[0], seat[1], seat[2] + aoc::protocol::emit::MountLinkCodec::kRiderSeatHeightCm,
                              cs.facing_deg, controller, player_state)))
        spdlog::warn("[Mount] {} could not be taken off the seat", client_key);
    if (!send_pawn_blocks(cs, cs.addr, client_key,
                          aoc::protocol::emit::MountLinkCodec::mounted(interact_info_guid(client_key), 0, 0, 0)))
        spdlog::warn("[Mount] {}'s mount link could not be cleared", client_key);
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::net::NpcEmitter::rider_block(mount.actor, {})))
        spdlog::warn("[Mount] {}'s rider link could not be cleared", mount.name);
    // And the mount is nobody's to drive again, standing where it was left.
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::MountLinkCodec::driven_by(1, {}, {})))
        spdlog::warn("[Mount] {} could not be handed back", mount.name);
    // Its ride input is its owner's again, so the prompt comes back --
    // on a class that has one to open.
    if (mount_class_names(mount).interactable) {
        const auto interactable = mount_part(mount.actor, kMountInteractable);
        if (!send_on_mount_channel(cs, client_key, mount.channel,
                                   aoc::protocol::emit::MountLinkCodec::interaction_state(
                                       {interactable.ObjectId, interactable.ServerId, interactable.Randomizer},
                                       kMountRideZone,
                                       aoc::protocol::emit::MountLinkCodec::kIndividualInteractionOnly,
                                       mount.owner)))
            spdlog::warn("[Mount] {}'s ride input could not be opened again", mount.name);
    }
    // And it stands still. While it was ridden the client drove it, so
    // the last thing it heard about the actor was a velocity; left with
    // that and a movement input still set, a mount a rider stepped off
    // mid-run runs on the spot for ever. Retail answers a dismount with
    // an FRepMovement at the standing position, velocity zero
    // (mount_unmounting_raptor 4.644).
    // On a deck the same update names the deck and the place on it, and once a deck was named, one off a deck names
    // none (`tell_mount_base`).
    mount.where = stands;
    if (mount.deck || mount.base_id != 0)
        tell_mount_base(cs, client_key, mount);
    else if (!send_on_mount_channel(cs, client_key, mount.channel,
                                    aoc::net::NpcEmitter::movement_update(
                                        stands[0], stands[1], stands[2], mount.facing, 0, 0, 0, false,
                                        cs.movement_stamp(), uint8_t{0})))
        spdlog::warn("[Mount] {} could not be told to stand still", mount.name);
    if (mount.deck)
        spdlog::info("[Boat] {}'s {} stands on the deck at ({:.1f}, {:.1f}, {:.1f}) on part {:#x}", client_key,
                     mount.name, mount.deck->relative[0], mount.deck->relative[1], mount.deck->relative[2],
                     mount.deck->object);
    mount.ridden = false;
    // Standing, nothing moves it up or down here, so it has no fall to follow (`feed_mount_fall`). Its ride hold
    // (`ActiveMount::ride_hold`) is kept: a release still owed is paid at the next ride's first move.
    mount.fall.reset();
    // The character is on its feet where the mount stood: forget the mount's last head so recovery runs out of water
    // without granting an instant refill underwater (#1010).
    forget_breath_head(cs);
    // Reset rider fall and anticheat move tracking on dismount so the seat->ground
    // drop cannot trip MoveGate or carry stale fall height (#1548, #1550).
    cs.fall.reset();
    cs.anticheat.move = {};
    // The walk on foot starts a new segment (world/ground_trail.h), when
    // the trail is fed at all (the cut on getting on, above).
    if (creature_ai().trail_chase.enabled) cs.ground_trail.cut();
    spdlog::info("[Mount] {} gets off {}: {}", client_key, mount.name, why);
}

void GameServer::desummon_mount(ClientState& cs, const std::string& client_key, const std::string& why) {
    if (!cs.active_mount) return;
    dismount_mount(cs, client_key, why);
    auto& mount = *cs.active_mount;
    if (mount.dissolving_until) return;          // already on its way out
    const auto combat = mount_part(mount.actor, kMountCombatInfo);
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::MountLinkCodec::creature_combat(
                                   {combat.ObjectId, combat.ServerId, combat.Randomizer},
                                   false, true, true, 0)))
        spdlog::warn("[Mount] {} could not be made safe while it leaves", mount.name);
    if (has_mount_component(mount) &&
        !send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::MountLinkCodec::mount_dissolving(
                                   mount_component_reference(mount), kMountDissolveStepOut)))
        spdlog::warn("[Mount] {} could not be told to dissolve", mount.name);
    // And a second before another one may be called (2.370, a second past
    // the world clock it was sent on).
    if (!send_reliable_blocks(cs, cs.addr, client_key, kControllerChannel,
                              aoc::protocol::emit::MountLinkCodec::summon_cooldown(world_seconds() +
                                                                                   kMountSummonCooldown)))
        spdlog::warn("[Mount] {} could not be told when it may summon again", client_key);
    mount.summoning_until.reset();
    mount.dissolving_until = std::chrono::steady_clock::now() + kMountDissolvesFor;
    spdlog::info("[Mount] {} put away for {}: {}", mount.name, client_key, why);
    // A crate mule's cargo falls off where it stood (crate_drop.inl,
    // world/mule_cargo_drop.h), whatever put it away.
    drop_despawning_mule_cargo(cs, client_key, why);
}

bool GameServer::active_mount_uses_item(const ClientState& cs, const std::string& instance) const {
    if (!cs.active_mount || cs.active_mount->dissolving_until || !cs.active_mount->summon) return false;
    const auto& active = cs.active_mount->summon->item_instance;
    if (active == std::array<uint32_t, 4>{}) return false;
    const auto parsed = aoc::protocol::emit::CharacterGuidCodec::parse(instance);
    return parsed && *parsed == active;
}

void GameServer::reconcile_active_mount(ClientState& cs, const std::string& client_key,
                                        const aoc::items::InventorySnapshot& after, const char* why) {
    if (!cs.active_mount || cs.active_mount->dissolving_until || !cs.active_mount->summon) return;
    const auto& active = cs.active_mount->summon->item_instance;
    if (active == std::array<uint32_t, 4>{}) return;
    const auto matches = [&](const aoc::items::ItemInstance& item) {
        const auto parsed = aoc::protocol::emit::CharacterGuidCodec::parse(item.id);
        return parsed && *parsed == active;
    };
    for (const auto& [slot, item] : after.backpack) if (matches(item)) return;
    for (const auto& [bag, entries] : after.resource_bags)
        for (const auto& [slot, item] : entries) if (matches(item)) return;
    for (const auto& [slot, item] : after.equipment) if (matches(item)) return;
    desummon_mount(cs, client_key, why);
}

void GameServer::warn_of_gated_mounts(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                          const aoc::world::CharacterSnapshot& state) {
    if (!config_.restore_equipment_at_login) return;
    // A stateless GM receives retail's CheckMayor_OfTestNode on OwnerInfo and can right-click mayor mounts directly.
    if (state.identity.game_master) {
        const auto& roles = stored_.node_roles(state.identity.id);
        if (aoc::nodes::NodeRolesProjection::uses_gm_test_node(roles.mayor, roles.citizen, true)) return;
    }
    // A login must not fail over a courtesy line, so a store that cannot
    // be read here costs the line and nothing else.
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(state.identity.id); }
    catch (const std::exception& ex) {
        spdlog::warn("[Mount] Gated mounts of {} not checked: {}", state.identity.name, ex.what());
        return;
    }
    if (!inventory) return;
    std::vector<std::pair<std::string, const aoc::world::MountClass*>> held;
    // One entry per line as printed, not per item id: four of the five
    // gated "Eagle Gryphon" records are Mount_Mayor_Winstead, and two of
    // them would otherwise read as the same words twice.
    std::set<std::pair<std::string, std::string>> seen;
    const auto consider = [&](const aoc::items::ItemInstance& item) {
        const auto* mount = mount_catalog().find(item.variant.item_id);
        if (!mount || !mount->gated) return;
        auto name = mount->display_name.empty() ? mount->name : mount->display_name;
        if (!seen.emplace(name, mount->activation_archetype).second) return;
        held.emplace_back(std::move(name), mount);
    };
    for (const auto& [slot, item] : inventory->backpack) consider(item);
    for (const auto& [slot, item] : inventory->equipment) consider(item);
    const auto line = aoc::world::gated_mounts_held(held, state.identity.game_master);
    if (line.empty()) return;
    // A SYSBROADCAST line, like the warning !giveitem gives, so that it
    // does not read as one more notice beside the welcome line.
    if (send_chat_line(cs, addr, client_key, line, aoc::protocol::emit::ChatCategory::SysBroadcast))
        spdlog::info("[Mount] {} carries {} gated mount(s); told at login", state.identity.name, held.size());
}

// ── A mount's health (world/mount_sheet.h, world/mount_vitals.h; docs/mounts.md "Health") ─────────────────────────

const aoc::world::MountStatsCatalog& GameServer::mount_stats_catalog() {
    if (mount_stats_catalog_) return *mount_stats_catalog_;
    const auto path = aoc::util::resolve_runtime_directory("config") / "mount-stats.json";
    try {
        mount_stats_catalog_ = aoc::world::MountStatsCatalog::load(path);
    } catch (const std::exception& ex) {
        spdlog::warn("[Mount] {} not read: {}", path.string(), ex.what());
        mount_stats_catalog_.emplace();
    }
    const auto& catalog = *mount_stats_catalog_;
    if (!catalog.read())
        spdlog::warn("[Mount] No mount stats at {}: every mount keeps the one 1179 sheet it had before",
                     path.string());
    else
        spdlog::info("[Mount] Mount stats loaded: {} classes; area hits reach mounts {}, creatures pick a standing "
                     "mount {}, falls {}, item lock {}, ApplicableTypes {} ({} typed hits), combat with owner {}",
                     catalog.size(), catalog.switches().area_hits ? "ON" : "OFF",
                     catalog.switches().target_standing_mounts ? "ON" : "OFF", catalog.switches().falls ? "ON" : "OFF",
                     catalog.switches().item_lock ? "ON" : "OFF", catalog.switches().applicable_types ? "ON" : "OFF",
                     catalog.typed_hits(), catalog.switches().combat_with_owner ? "ON" : "OFF");
    return catalog;
}

std::shared_ptr<const aoc::world::MountSheet> GameServer::mount_sheet_of(const aoc::world::MountClass& mount) {
    if (const auto it = mount_sheets_.find(mount.class_path); it != mount_sheets_.end()) return it->second;
    auto sheet = std::make_shared<aoc::world::MountSheet>();
    const auto* stats = mount_stats_catalog().find(mount.class_path);
    ensure_stat_design();
    const auto label = mount.display_name.empty() ? mount.name : mount.display_name;
    if (stats && stat_design_) {
        auto computed = aoc::world::mount_sheet(*stat_design_, *stats);
        for (const auto& error : computed.errors) spdlog::warn("[Mount] {}'s sheet: {}", label, error);
        if (computed.max_health > 0) {
            *sheet = std::move(computed);
            spdlog::info("[Mount] {}'s sheet ({}): level {}, MaxHealth {:.1f}, HealthRegeneration {:.2f}/s ({:.2f} in "
                         "combat), mitigation {:.4f} physical / {:.4f} magical, body {:.0f} s", label,
                         mount.class_path.substr(mount.class_path.rfind('.') + 1), sheet->level, sheet->max_health,
                         sheet->regen_out_of_combat, sheet->regen_in_combat, sheet->physical_mitigation,
                         sheet->magical_mitigation, sheet->death_lifespan);
        } else {
            spdlog::warn("[Mount] {}'s lists come to no MaxHealth at level {}; it keeps the old 1179 sheet", label,
                         stats->level);
        }
    } else {
        spdlog::info("[Mount] {} keeps the old 1179 sheet: {}", label,
                     stat_design_ ? "config/mount-stats.json does not name its class" : "no stat design data");
    }
    mount_sheets_.emplace(mount.class_path, sheet);
    return sheet;
}

int64_t GameServer::unix_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string GameServer::mount_vitals_key(const std::string& owner_id, const std::array<uint32_t, 4>& instance,
                                         uint64_t item_id) {
    if (instance == std::array<uint32_t, 4>{}) return fmt::format("{}/item {:#x}", owner_id, item_id);
    return fmt::format("{}/{:08x}{:08x}{:08x}{:08x}", owner_id, instance[0], instance[1], instance[2], instance[3]);
}

bool GameServer::mount_summon_refused(ClientState& cs, const std::string& client_key, const std::string& key,
                                      const std::string& label) {
    const auto it = mount_vitals_.find(key);
    if (it == mount_vitals_.end()) return false;
    const auto now = unix_seconds();
    if (!it->second.locked(now)) return false;
    const auto left = it->second.seconds_left(now);
    const auto text = aoc::world::mount_dead_text(left);
    send_expiring_callout(cs, cs.addr, client_key, text);
    // The trigger this came with is ended rather than confirmed (handle_ability_trigger).
    cs.mount_summon_locked = true;
    spdlog::info("[Mount] {}'s {} is not summoned: it is dead, {} s of its self-revive cooldown left (\"{}\")",
                 client_key, label, left, text);
    return true;
}

void GameServer::store_mount_vitals(const ClientState::ActiveMount& mount) {
    if (!mount.vitals_key.empty()) mount_vitals_[mount.vitals_key] = mount.vitals;
}

void GameServer::send_mount_vitals(ClientState& cs, const std::string& client_key, ClientState::ActiveMount& mount) {
    const auto previous = mount.stat_key;
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::CharacterReplicationCodec::stats_component_at(
                                   aoc::world::mount_health_row(mount.vitals.health),
                                   mount_part(mount.actor, kMountStats).ObjectId, mount.actor.ServerId,
                                   mount.actor.Randomizer, ++mount.stat_key, static_cast<int32_t>(previous),
                                   aoc::protocol::emit::CharacterReplicationCodec::kEveryoneStats))) {
        spdlog::warn("[Mount] {}'s health could not be sent", mount.name);
        return;
    }
    mount.health_sent = mount.vitals.health;
}

void GameServer::show_mount_in_combat(ClientState& cs, const std::string& client_key, ClientState::ActiveMount& mount,
                                      bool fighting) {
    if (mount.combat_shown == fighting) return;
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::write_subobject_rep_layout_block(
                                   mount_part(mount.actor, kMountCombatInfo),
                                   aoc::protocol::emit::CombatInfoCodec::in_combat_properties(fighting)))) {
        spdlog::warn("[Mount] {}'s bInCombat could not be sent", mount.name);
        return;
    }
    mount.combat_shown = fighting;
}

bool GameServer::mount_strikable(const ClientState::ActiveMount& mount) {
    // Only a mount whose class has a sheet from the design data (config/mount-stats.json): one on the old 1179
    // sheet -- the file missing, or a class whose lists give no MaxHealth -- has no mitigation and no regeneration,
    // so it stays out of reach as every mount was before.
    return mount.sheet && mount.sheet->from_data && !mount.vitals.dead && !mount.vitals.at_nothing() &&
           !mount.summoning_until && !mount.dissolving_until;
}

aoc::world::CharacterSnapshot GameServer::mount_target(const ClientState::ActiveMount& mount) {
    static const aoc::world::MountSheet kOldSheet;
    const auto& sheet = mount.sheet ? *mount.sheet : kOldSheet;
    aoc::world::CharacterSnapshot target;
    target.identity.name = mount.name;
    target.identity.level = sheet.level;
    target.health.current = mount.vitals.health;
    target.health.maximum = mount.vitals.max;
    target.sheet_stats.reserve(sheet.values.size());
    for (const auto& [stat, value] : sheet.values) target.sheet_stats.push_back({stat, value});
    target.sheet_declared = true;
    return target;
}

void GameServer::land_mount_fall(ClientState& cs, const std::string& key, const aoc::players::FallLanding& landing) {
    if (!cs.active_mount) return;
    auto& mount = *cs.active_mount;
    if (!mount_strikable(mount) || !mount.sheet) return;
    const auto rider = character_states_.snapshot(key);
    const std::string name = rider ? rider->identity.name : key;
    const double metres = landing.distance_cm / 100.0;
    const double impact = -landing.velocity_cm_s[2] / 100.0;
    ensure_stat_design();
    if (!stat_design_) {
        spdlog::warn("[Fall] {}'s {} lands {:.1f} m lower and nothing prices it: no stat design", name, mount.name,
                     metres);
        return;
    }
    // Retail's ApplyFallDamage on the mount: the mount is the formula's owner, so its own MaxHealth prices the fall
    // and its own effects decide Fall_Damage_Immune (the rider's Rogue_Rope does not cover it).
    const auto price = aoc::world::evaluate_fall_damage(*stat_design_, aoc::world::mount_sheet_input(*mount.sheet),
                                                        landing);
    // As `land_fall`: a formula failing in itself reads as zero, so nothing is dealt on a guess; an error deeper down
    // is the one the sheet was built with, so a price that came out is still dealt, and the error said.
    const bool priced = std::isfinite(price.value) && price.value >= 0;
    if (!price.ok())
        spdlog::warn("[Fall] {}'s {} lands {:.1f} m lower; {} reports {}{}", name, mount.name, metres,
                     aoc::world::kFallDamageFormula, price.errors.front(),
                     priced && price.value > 0 ? "" : ", nothing dealt");
    if (!priced) return;
    if (!(price.value > 0)) {
        if (metres >= 5.0)
            spdlog::info("[Fall] {}'s {} lands {:.1f} m lower (impact {:.1f} m/s): {} costs nothing", name,
                         mount.name, metres, impact, aoc::world::kFallDamageFormula);
        return;
    }
    // TakeDamage on the mount: raw, as a player's fall is dealt. A fall does not put it in combat (ApplyFallDamage
    // calls no SetInCombat; whether TakeDamage does is not known), and the rider's own health is not touched.
    const auto defended = aoc::net::apply_companion_effect_defenses(mount_effects_, effects(), mount.vitals.health,
                                                            mount.actor.ObjectId, static_cast<float>(price.value), 0,
                                                            {}, aoc::world::EffectClock::now());
    const float taken = defended ? defended->health_damage : mount.vitals.take(price.value);
    store_mount_vitals(mount);
    spdlog::info("[Fall] {}'s {} lands {:.1f} m lower (impact {:.1f} m/s, {:.2f} s at terminal): {} is {:.1f}% of "
                 "{:.0f}, {:.1f} ({:.0f} left)", name, mount.name, metres, impact, landing.terminal_seconds,
                 aoc::world::kFallDamageFormula,
                 price.max_health > 0 ? 100.0 * price.value / price.max_health : 0.0, price.max_health, taken,
                 mount.vitals.health);
    send_mount_vitals(cs, key, mount);
    if (mount.vitals.at_nothing()) mount_dies(cs, key, "the fall");
}

std::optional<aoc::net::CompanionDamageResult> GameServer::land_blow_on_mount(ClientState& cs, const std::string& owner_key, const aoc::world::NpcCombatant& npc,
                                    double dealt, const std::string& with, const std::string& how,
                                    const HitRecords& records, bool magical, bool native_damage) {
    if (!cs.active_mount || !(dealt > 0)) return std::nullopt;
    auto& mount = *cs.active_mount;
    if (!mount_strikable(mount)) return std::nullopt;
    const auto actor = mount.actor.ObjectId;
    const auto generation = mount_effects_.generation(actor);
    // Dealt as a blow on a player is (`damage.fractional`): fractions and all, or rounded as before.
    const auto now = aoc::world::EffectClock::now();
    const double received = native_damage ? dealt
        : mount_effects_.mitigated_damage(mount.actor.ObjectId, dealt, magical, now);
    const double amount = creature_ai().damage.fractional ? received : std::round(received);
    aoc::world::ReactionEvent event;
    event.source_type = records.source_type;
    event.source_record = records.source;
    event.hit_record = records.hit;
    event.hit_flags = records.heal_flags;
    if (const auto* hit = effect_records().hit_by_id(records.hit)) {
        event.hit_name = hit->name;
        event.tags = hit->tags;
    }
    // The actual pool must be lowered before Owner reactions fire. A
    // temporary copy would overwrite Defiant's rescue heal on return.
    const auto defended = aoc::net::apply_companion_effect_defenses(mount_effects_, effects(), mount.vitals.health,
        mount.actor.ObjectId, static_cast<float>(amount), npc.actor_guid, event, now);
    aoc::net::CompanionDamageResult receipt;
    if (defended) receipt = *defended;
    receipt.requested_damage = static_cast<float>(amount);
    if (!cs.active_mount || cs.active_mount->actor.ObjectId != actor
        || mount_effects_.generation(actor) != generation) return receipt;
    auto& living = *cs.active_mount;
    if (!defended) {
        receipt.would_kill = amount >= living.vitals.health;
        receipt.health_damage = living.vitals.take(amount);
    }
    const float taken = receipt.health_damage;
    if (!(taken > 0) && !defended) return receipt;
    event.stat_mods = {{aoc::world::kHealthStat, -static_cast<float>(amount)}};
    event.effective_stat_mods = {{aoc::world::kHealthStat, -taken}};
    event.hit_flags = static_cast<uint8_t>(event.hit_flags.value_or(0)
        | aoc::abilities::creature_blow_flags(receipt.would_kill));
    if (!receipt.incoming_notified) {
        effects().owner_is_hit(aoc::world::npc_owner_key(actor), actor, event, npc.actor_guid);
        receipt.incoming_notified = true;
    }
    event.target_views = {effect_world_.view(actor)};
    const auto source = aoc::world::npc_owner_key(npc.actor_guid);
    effects().owner_hits(source, npc.actor_guid, event, {actor});
    effects().applying_hit_reactions(source, npc.actor_guid, event, {actor});
    effects().settled_body_and_spirit_reactions(source, npc.actor_guid, actor, event);
    if (!cs.active_mount || cs.active_mount->actor.ObjectId != actor
        || mount_effects_.generation(actor) != generation) return receipt;
    living.struck_until = std::chrono::steady_clock::now() +
                         std::chrono::milliseconds(static_cast<int>(aoc::world::kMountStruckSeconds * 1000));
    store_mount_vitals(living);
    spdlog::info("[Mount] {} hits {}'s {} with {} for {:.1f} ({}, {:.0f} of {:.0f} left)", npc.id, owner_key,
                 living.name, with, taken, how, living.vitals.health, living.vitals.max);
    send_mount_vitals(cs, owner_key, living);
    if (native_damage) {
        const std::array<double, 3> at{static_cast<double>(living.where[0]),
            static_cast<double>(living.where[1]), static_cast<double>(living.where[2])};
        send_hit_confirmation(cs, cs.addr, owner_key, records, mount_part(living.actor, kMountCapsule), at,
            -receipt.requested_damage, -receipt.health_damage, living.name,
            static_cast<int32_t>(std::lround(amount)), nullptr,
            aoc::abilities::creature_blow_flags(receipt.would_kill));
    }
    if (living.vitals.at_nothing()) {
        effects().owner_dies(aoc::world::npc_owner_key(actor), actor, npc.actor_guid);
        mount_dies(cs, owner_key, npc.id);
        return receipt;
    }
    show_mount_in_combat(cs, owner_key, living, true);
    return receipt;
}

void GameServer::mount_dies(ClientState& cs, const std::string& client_key, const std::string& by) {
    if (!cs.active_mount || cs.active_mount->vitals.dead) return;
    auto& mount = *cs.active_mount;
    // Dead, and its item locked: the item record's MountSelfReviveCooldown, which no mount item carries, so the
    // evaluator's own 600 s (world/mount_vitals.h).
    mount.vitals.die(unix_seconds());
    store_mount_vitals(mount);
    // And the lock goes onto its item, as InterServerReceivePersistedMountData writes it (protocol-ref-protocol-ref):
    // LockExpiration the death + the cooldown, SynchronizedTimestamp the death (items/item_locks.h). A GM's summon
    // names no item instance, and has no item to show it on.
    const bool item_lock = mount_stats_catalog().switches().item_lock && mount.summon &&
                           mount.summon->item_instance != std::array<uint32_t, 4>{};
    if (item_lock)
        aoc::items::ItemLocks::instance().set(mount.summon->item_instance,
                                              {mount.vitals.lock_expiration, mount.vitals.died_at}, unix_seconds());
    // ForceReturnToCharacterOnServer: the rider is put back on their own character, as any dismount puts them.
    dismount_mount(cs, client_key, "its mount died");
    // bIsDead on its CombatInfo, and SetInCombat(false, false).
    const auto combat = mount_part(mount.actor, kMountCombatInfo);
    if (!send_on_mount_channel(cs, client_key, mount.channel,
                               aoc::protocol::emit::MountLinkCodec::creature_combat(
                                   {combat.ObjectId, combat.ServerId, combat.Randomizer}, true, false, false, 0)))
        spdlog::warn("[Mount] {} could not be told it is dead", mount.name);
    show_mount_in_combat(cs, client_key, mount, false);
    // Retail writes the locked item back into its storage (protocol-ref -> protocol-ref), which is how the bag learns
    // of it; that update was never captured, so the backpack's own payload goes again in its place (OURS), the road
    // every re-delivery of the bag takes. The bag's icon redraws on the changed LockExpiration (protocol-ref).
    if (item_lock) {
        const auto until = mount.vitals.lock_expiration;
        const auto of_day = ((until % 86400) + 86400) % 86400;
        const bool sent = resend_backpack(cs, client_key, "MountDeath");
        spdlog::info("[Mount] {}'s {}: its item shows Reviving until {:02}:{:02}:{:02} UTC (LockExpiration {}, "
                     "SynchronizedTimestamp {}); the backpack {}", client_key, mount.name, of_day / 3600,
                     of_day / 60 % 60, of_day % 60, until, mount.vitals.died_at,
                     sent ? "is re-sent" : "could not be re-sent (the line above says why)");
    }
    // SetLifeSpan(DeathLifespan): the body stays where it fell, and then goes as a dissolved mount goes -- MountablePet
    // cleared, its channel closed (`settle_mount_effects`), with no run-off and no dissolve.
    const double lifespan = mount.sheet ? mount.sheet->death_lifespan : 5.0;
    mount.summoning_until.reset();
    mount.dissolving_until = std::chrono::steady_clock::now() +
                             std::chrono::milliseconds(static_cast<int>(std::max(0.0, lifespan) * 1000));
    spdlog::warn("[Mount] ★ {}'s {} is killed by {}: its rider is put on foot, its body goes in {:.0f} s, and it may "
                 "not be summoned again for {} s", client_key, mount.name, by, lifespan,
                 mount.vitals.lock_expiration - unix_seconds());
    // A crate mule's cargo falls off where it stood, and waits out the mule's self-revive cooldown too (crate_drop.inl).
    drop_despawning_mule_cargo(cs, client_key, "its mule died", true);
}

void GameServer::regenerate_mount(ClientState& cs, const std::string& client_key, double seconds) {
    if (!cs.active_mount) return;
    auto& mount = *cs.active_mount;
    if (!mount.sheet || !mount.sheet->from_data || mount.vitals.dead || mount.dissolving_until) return;
    // In combat while a blow on it is fresh: the mount's own IsInCombat, as retail's (a ridden TerrorBird regenerated
    // at its out-of-combat 35.72/s while its rider fought, and dropped to 7.144 for about five seconds after each hit
    // on it: a92f2367 ch 7 pkts 5955, 6422, 6730, 6845, 7207; world/mount_vitals.h). The switch `combat_with_owner`
    // brings back the old rule: in combat too while its owner is on any creature's map.
    const bool struck = mount.struck_until && std::chrono::steady_clock::now() < *mount.struck_until;
    if (!struck) show_mount_in_combat(cs, client_key, mount, false);
    const bool fighting = struck || (mount_stats_catalog().switches().combat_with_owner && npc_aggro_.hated_by_any(client_key));
    const float rate = fighting ? mount.sheet->regen_in_combat : mount.sheet->regen_out_of_combat;
    if (!mount.vitals.regenerate(std::min(seconds, 5.0), rate)) return;
    store_mount_vitals(mount);
    send_mount_vitals(cs, client_key, mount);
    spdlog::debug("[Mount] {} regenerates to {:.0f} of {:.0f} ({:.2f}/s{})", mount.name, mount.vitals.health,
                  mount.vitals.max, rate, fighting ? ", in combat" : "");
}

aoc::world::Contender GameServer::mount_contender(const ClientState& cs, const std::string& owner_key,
                                                  const aoc::world::Contender& owner) {
    const auto& mount = *cs.active_mount;
    aoc::world::Contender one{aoc::world::mount_hate_key(owner_key), mount.where[0], mount.where[1], mount.where[2],
                              mount_strikable(mount)};
    // Ridden, it stands where its rider's floor is: the mount's own moves are what feed that floor
    // (world/contender_ground.h). Standing, its height is not asked (no floor: the reach on the ground).
    if (mount.ridden) {
        one.floor_cm = owner.floor_cm;
        one.floor_grounded = owner.floor_grounded;
        one.mounted = true;
    }
    // Noticed by nobody unprovoked: a creature aims at a rider, not the mount under them (retail's single-target
    // blows land on the rider), and no capture shows one choosing a standing mount -- unless the switch says so.
    one.unnoticeable = mount.ridden || !mount_stats_catalog().switches().target_standing_mounts;
    return one;
}

aoc::protocol::emit::FIntrepidNetworkGUID GameServer::pet_part(
        const aoc::protocol::emit::FIntrepidNetworkGUID& actor, uint64_t part) {
    return {actor.ObjectId + part, actor.ServerId, actor.Randomizer};
}

const aoc::world::PetClass* GameServer::standing_pet(const std::string& client_key,
                                                      std::chrono::steady_clock::time_point* applied_at) {
    const auto actor = character_actor(client_key);
    if (!actor) return nullptr;
    // Most characters hold no pet's effect: asked of the seated character first, so the three lookups below (each a whole
    // effect view of the character) run only when one stands there. Every upkeep of every connection asks this.
    const bool any = character_states_.read(client_key, [&](const aoc::world::Character& character) {
        for (const auto& effect : character.standing_effects(aoc::world::EffectClock::now()))
            for (const auto& pet : pet_catalog().all())
                if (effect.record == pet.effect_id) return true;
        return false;
    }).value_or(false);
    if (!any) return nullptr;
    for (const auto& pet : pet_catalog().all())
        if (const auto when = effects().applied_at(actor, pet.effect_id)) {
            if (applied_at) *applied_at = *when;
            return &pet;
        }
    return nullptr;
}

void GameServer::settle_pets(ClientState& cs, const std::string& client_key) {
    sync_pet_actor_views(cs, client_key);
    sync_mount_effects(cs, client_key);
    // An empty seat settles nothing; the whole character is copied only for a summon, not on every pass.
    if (!character_states_.id_of(client_key)) return;
    std::chrono::steady_clock::time_point applied_at{};
    const auto* wanted = standing_pet(client_key, &applied_at);
    if (!wanted) {
        if (cs.active_pet) dismiss_pet(cs, client_key, "its effect ended");
        return;
    }
    // The same pet class recast while it already stands (OverrideAlways
    // evicts the old effect entry and applies a fresh one, Summoner pass
    // round 18: "pet bar buttons work after a summon") carries a newer
    // `applied` clock than the one `summon_pet` last recorded. Treated as
    // "still the same pet" here before, this never resent PetArray or the
    // pet bar for a recast while a pet of the same class was already out,
    // so a fresh client (reconnect, or simply this test item) never got
    // the open its own summon should have carried.
    if (cs.active_pet && cs.active_pet->effect_id == wanted->effect_id &&
        cs.active_pet->effect_applied == applied_at) {
        step_pet(cs, client_key);
        // Held still (Stay, or arrived at Go To): step_pet returns before it moves, so the stop goes out from here.
        if (cs.active_pet && !pet_quarry(cs, *cs.active_pet)) send_pet_stopped(cs, client_key, *cs.active_pet);
        return;
    }
    if (cs.active_pet) dismiss_pet(cs, client_key, "another pet was summoned");
    if (const auto state = character_states_.snapshot(client_key)) summon_pet(cs, client_key, *state, *wanted);
}

aoc::net::CharacterPosition GameServer::pet_spot_beside_owner(const ClientState& cs,
                                                              const aoc::net::CharacterPosition& where,
                                                              double standing_cm) {
    const double bearing = (cs.facing_deg + kPetSummonRightDeg) * 3.14159265358979323846 / 180.0;
    const double x = where[0] + kPetSummonDistanceCm * std::cos(bearing);
    const double y = where[1] + kPetSummonDistanceCm * std::sin(bearing);
    // On the ground where it appears, not at its owner's height two metres
    // off: on a slope that put it under the landscape (round 32, "pet went
    // under ground right away"). Off the landscape, its owner's floor.
    const auto& ground = terrain();
    const double z = aoc::world::gm_spawn_height_cm(where[2], ground.ground(where[0], where[1]), ground.ground(x, y),
                                                    standing_cm);
    return {x, y, z};
}

void GameServer::summon_pet(ClientState& cs, const std::string& client_key,
                const aoc::world::CharacterSnapshot& state, const aoc::world::PetClass& pet) {
    namespace emit = aoc::protocol::emit;
    if (!pet.in_client) {
        spdlog::warn("[Pet] {} is not summoned: its Blueprint {} is not in the installed client",
                     pet.name, pet.class_path);
        return;
    }
    aoc::net::CharacterPosition where{0, 0, 0};
    if (cs.position_current) where = *cs.position_current;
    else if (cs.position_last_saved) where = *cs.position_last_saved;
    else {
        spdlog::info("[Pet] {} has no known position yet; nothing spawned", state.identity.name);
        return;
    }
    auto pet_deck = owner_pet_deck(cs, pet.standing_height_cm());
    aoc::net::CharacterPosition spot = pet_spot_beside_owner(cs, where, pet.standing_height_cm());
    if (pet_deck) {
        if (const auto deck_pos = pet_deck_place_now(cs, *pet_deck)) spot = *deck_pos;
        else pet_deck.reset();
    }
    const double x = spot[0], y = spot[1], z = spot[2];
    if (std::abs(z - where[2]) > 1.0)
        spdlog::info("[Pet] {} stands on the ground where it appears: z {:.0f} (its owner at {:.0f})", pet.name, z,
                     where[2]);
    const auto block = allocate_player_block("pet:" + state.identity.id);
    if (!block.is_valid()) {
        spdlog::warn("[Pet] No NetGUID block for {}", state.identity.name);
        return;
    }
    // The next place round the pet ring (net/npc/mount_channels.h): the
    // channel, and the slot of the block that goes with it.
    static_assert(kPetGuidStride * aoc::net::kPetChannelCount <= aoc::protocol::NetGuidAllocator::kBlockSize);
    const uint32_t slot = cs.pets_spawned++ % aoc::net::kPetChannelCount;
    const uint64_t actor_id = block.base + kPetGuidStride * slot;
    const emit::FIntrepidNetworkGUID actor{actor_id, 60u, aoc::protocol::randomizer_for(actor_id)};
    const uint32_t channel = aoc::net::kPetFirstChannel + slot;
    // The channel's own reliable count, continued: a pet channel is
    // reopened the way a mount's is.
    const uint32_t first_seq = aoc::net::NpcEmitter::first_open_sequence(reliable_sequence_sent(cs, channel));
    const auto owner = emit::CharacterGuidCodec::parse(state.identity.id).value_or(std::array<uint32_t, 4>{});

    auto options = pet_open_options(actor, owner, state.identity.name, pawn_alignments(client_key), mount_stats());

    emit::BunchWriter payload;
    size_t split = 0, payload_bits = 0;
    std::vector<emit::BunchWriter> pieces;
    try {
        const auto summoner = pawn_reference(client_key);
        const emit::FIntrepidNetworkGUID owner_pawn{summoner.object_id, summoner.server_id, summoner.randomizer};
        // Nobody drives a pet; it is a simulated proxy, summoned and owned
        // by its owner's pawn (NpcEmitter::summoned_actor_state): the Owner
        // is what the pet bar's GetOwner() requirements read.
        const auto role = aoc::net::NpcEmitter::summoned_actor_state(1, owner_pawn, owner_pawn);
        spdlog::info("[Pet] pet Owner set to {} (handle 15, pawn {})", state.identity.name, owner_pawn.ObjectId);
        payload_bits = aoc::net::NpcEmitter::build_class_payload(pet.class_path, actor, x, y, z, cs.facing_deg,
                                                                 payload, &split, &role, &options);
        // The exports first, cut at their entries when they are longer
        // than one fragment, then the content in pieces a packet can
        // carry, as the mount's (NpcEmitter::open_pieces).
        pieces = aoc::net::NpcEmitter::open_pieces(payload, split, channel, first_seq, kPetOpenPieceBits,
                                                   kPetOpenPieceBits);
    } catch (const std::exception& ex) {
        spdlog::warn("[Pet] {} could not be built: {}", pet.class_path, ex.what());
        return;
    }
    for (size_t i = 0; i < pieces.size(); ++i) {
        const auto& bunch = pieces[i];
        if (!send_bunch_packet_locked(cs, client_key, cs.addr, bunch.data(), bunch.bit_pos())) {
            spdlog::warn("[Pet] {}: piece {} of the open could not be sent", pet.name, i);
            return;
        }
    }
    const auto label = pet.display_name.empty() ? pet.name : pet.display_name;
    spdlog::warn("[Pet] ★ {} summoned for {} as actor {} on channel {} at ({:.0f}, {:.0f}, {:.0f}) cm "
                 "({} bits in {} pieces)", label, state.identity.name, actor.ObjectId, channel,
                 x, y, z, payload_bits, pieces.size());

    std::chrono::steady_clock::time_point summoned_applied_at{};
    standing_pet(client_key, &summoned_applied_at);
    ClientState::ActivePet out;
    out.actor = actor;
    out.channel = channel;
    out.effect_id = pet.effect_id;
    out.effect_applied = summoned_applied_at;
    out.name = label;
    out.kind = pet.name;
    out.owner = owner;
    out.where = {x, y, z};
    out.standing_cm = pet.standing_height_cm();
    out.facing = cs.facing_deg;
    out.brain.emplace(aoc::world::NpcPoint{x, y, z}, cs.facing_deg, pet_brain_config());
    out.last_step = std::chrono::steady_clock::now();
    // Its basic attack, by name off its own: the records are
    // Summoner_Pet_Guardian_Attack, _Hunter_Attack_Melee and
    // _Mystic_Attack, so the suffix is tried in that order.
    for (const char* suffix : {"_Attack", "_Attack_Melee"}) {
        if (const auto* attack = ability_catalog().find_by_name(pet.name + suffix)) {
            out.attack_ability = attack->id;
            out.attack_name = attack->name;
            out.attack_montage = cast_sections().montage(attack->name, 0);
            break;
        }
    }
    if (!out.attack_ability)
        spdlog::info("[Pet] {} has no basic attack record; it will swing without an animation", label);
    // The Mystic is a caster: it attacks from range. The Hunter starts in melee
    // stance (_Attack_Melee above) until its StanceSwap is pressed.
    out.ranged = pet.name == "Summoner_Pet_Mystic";
    // The stance this kind was last given on this connection (Defensive when never given).
    out.orders.stance = cs.pet_stances.recall(out.kind);
    out.deck = pet_deck;
    cs.active_pet = std::move(out);
    if (cs.active_pet->deck) tell_pet_base(cs, client_key, *cs.active_pet);
    pet_effects_.bind(actor.ObjectId);
    if (!pet_effect_use(actor.ObjectId))
        cs.active_pet->pools = {state.health.maximum, state.health.maximum, state.mana.maximum, state.mana.maximum};
    // The owner's side of the link: its InteractInfo's PetArray names the
    // pet and PetSpawnerEffectId its summon effect (MountLinkCodec::
    // combat_pets). The pet's CreatureOwnerGuid alone left the client with a
    // pet that was nobody's: no pet bar, Amplify/Reconstruct/Vessels greyed
    // (Summoner pass round 9). After the open, so PetPtr resolves.
    send_pet_array(cs, client_key);
    show_pet_summon(cs, client_key);
    cs.active_pet->link_resend_due = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    send_pet_command_state(cs, client_key, aoc::world::kPetBar[0].ability);   // it follows
    send_pet_bar(cs, client_key);
    send_pet_pools(cs, client_key);
}

bool GameServer::send_pet_array(ClientState& cs, const std::string& client_key) {
    if (!cs.active_pet) return false;
    const auto& pet = *cs.active_pet;
    const auto component = interact_info_guid(client_key);
    const bool sent = send_pawn_blocks(
        cs, cs.addr, client_key,
        aoc::protocol::emit::MountLinkCodec::combat_pets(component, {pet.actor.ObjectId, pet.actor.ServerId, pet.actor.Randomizer},
                                          pet.effect_id));
    if (sent)
        spdlog::info("[Pet] PetArray -> component {} pet {}/{}/{} effect {}", component, pet.actor.ObjectId,
                     pet.actor.ServerId, pet.actor.Randomizer, pet.effect_id);
    else
        spdlog::warn("[Pet] {}'s PetArray could not be sent", client_key);
    return sent;
}

void GameServer::send_pet_pools(ClientState& cs, const std::string& client_key) {
    if (!cs.active_pet) return;
    auto& pet = *cs.active_pet;
    // The owner's Summoner_Essence rides along: the kit's buttons ask it of
    // the pet (world/pet_vessel.h, `pet_shown_essence`).
    pet.pools.essence = aoc::world::pet_shown_essence(owner_essence(client_key));
    send_pet_shields(cs, client_key);
    const auto previous = pet.stat_key;
    if (!send_on_mount_channel(cs, client_key, pet.channel,
                               aoc::protocol::emit::CharacterReplicationCodec::stats_component_at(
                                   aoc::world::pet_pool_stats(pet.pools), pet_part(pet.actor, kPetStats).ObjectId,
                                   pet.actor.ServerId, pet.actor.Randomizer, ++pet.stat_key,
                                   static_cast<int32_t>(previous),
                                   aoc::protocol::emit::CharacterReplicationCodec::kEveryoneStats))) {
        spdlog::warn("[Pet] {}'s pools could not be sent", pet.name);
        return;
    }
    spdlog::info("[Pet] pools of {} sent: health {:.0f}/{:.0f} mana {:.0f}/{:.0f} essence {:.0f} (array key {})",
                 pet.name, pet.pools.health, pet.pools.max_health, pet.pools.mana, pet.pools.max_mana,
                 pet.pools.essence, pet.stat_key);
}

aoc::protocol::emit::StatFloatArrayEntry GameServer::pet_shield_entry(const ClientState::ActivePet& pet) const {
    aoc::protocol::emit::StatFloatArrayEntry entry;
    entry.record_id = aoc::world::kTempHealthStat;
    const auto add = [&](uint64_t effect, uint32_t stack, float amount, float base) {
        if (!(amount > 0)) return;
        entry.values.push_back({{static_cast<uint32_t>(effect), static_cast<uint32_t>(effect >> 32), stack, 0},
                                base, amount, 0});
    };
    // Same effect-guid keys as Character::shields (Ward.pcap pkt 1056).
    // guardian_brace.pcap packets163/674: Base stays at the original grant
    // while Value is reduced by damage (1460.88 -> 1318.57).
    add(aoc::world::kGuardianBraceEffect, 0, pet.pools.temp_health, pet.pools.temp_health_base);
    const auto now = aoc::world::EffectClock::now();
    for (const auto& effect : pet_effects_.held_effects(pet.actor.ObjectId)) {
        if (effect.removed || (effect.expires.time_since_epoch().count() && effect.expires <= now)) continue;
        uint32_t stack = 0;
        for (const auto& [stat, amount] : effect.moved)
            if (stat == aoc::world::kTemporaryHealthStat) add(effect.record, stack++, amount, amount);
    }
    return entry;
}

void GameServer::send_pet_shields(ClientState& cs, const std::string& client_key) {
    if (!cs.active_pet) return;
    auto& pet = *cs.active_pet;
    const auto entry = pet_shield_entry(pet);
    std::vector<std::pair<std::array<uint32_t, 4>, float>> values;
    for (const auto& value : entry.values) values.emplace_back(value.guid, value.value);
    const auto stats = pet_part(pet.actor, kPetStats);
    // One item for TempHealth on its own float array. The reader/field are the
    // existing StatFloatArrayCodec's (docs/abilities.md, shields; #597).
    const auto send = [&](ClientState& viewer, const std::string& key, uint32_t channel, auto& state) {
        if (state.shields_sent && *state.shields_sent == values) return;
        if (state.shields_key >= 0x7fffffff) return;
        const auto block = aoc::protocol::emit::StatFloatArrayCodec::stat_values_at(
            stats.ObjectId, stats.ServerId, stats.Randomizer, state.shields_key + 1, 1, entry,
            aoc::protocol::emit::StatFloatArrayCodec::kEveryoneProxyField);
        if (!send_on_mount_channel(viewer, key, channel, block)) return;
        ++state.shields_key;
        state.shields_sent = values;
    };
    send(cs, client_key, pet.channel, pet);
    for (auto& [key, viewer] : clients_) {
        const auto found = viewer.pet_actor_views.find(pet.actor.ObjectId);
        if (found == viewer.pet_actor_views.end() || !found->second.known(pet_effects_.generation(pet.actor.ObjectId)))
            continue;
        send(viewer, key, viewer.population_channels.channel_of(pet.actor.ObjectId), found->second);
    }
}

float GameServer::owner_essence(const std::string& client_key) {
    const auto state = character_states_.snapshot(client_key);
    if (!state) return 0.0f;
    const auto it = state->effect_stats.find("Summoner_Essence");
    return it == state->effect_stats.end() ? 0.0f : it->second;
}

void GameServer::send_pet_command_state(ClientState& cs, const std::string& client_key, uint64_t command_ability) {
    if (!cs.active_pet) return;
    // EPetCommandStance: Aggressive 1, Defensive 2, Passive 3.
    const uint8_t stance = cs.active_pet->orders.stance == ClientState::PetStance::Passive ? 3
                         : cs.active_pet->orders.stance == ClientState::PetStance::Assist  ? 1 : 2;
    if (send_pawn_blocks(cs, cs.addr, client_key,
                         aoc::protocol::emit::MountLinkCodec::pet_command(interact_info_guid(client_key),
                                                                          command_ability, stance)))
        spdlog::info("[Pet] pet command state sent to {}: {} stance {}", client_key,
                     ability_catalog().label(command_ability), stance);
    else
        spdlog::warn("[Pet] {}'s pet command state could not be sent", client_key);
}

bool GameServer::handle_vessel_use(ClientState& cs, const std::string& client_key, uint64_t ability_id) {
    if (ability_id != aoc::world::kSiphonVessel && ability_id != aoc::world::kExtractVessel) return false;
    cs.pending_vessel.reset();
    const auto name = ability_catalog().label(ability_id);
    if (!cs.active_pet) {
        spdlog::info("[Combat] {} by {} has no pet to drain", name, client_key);
        return true;
    }
    // The drain is the montage's hit key 1 (design/ability-gates.json:148573, 2.1667 montage seconds), not
    // the press: Viziam, #741, "it gives mana as soon as the skill button is pressed not after cast is complete".
    // From when the montage starts, at its play rate, across a branch's jump (`AbilityTiming::at_wall`).
    const auto* definition = ability_catalog().find(ability_id);
    const auto* timing = definition ? timing_catalog().find(definition->name) : nullptr;
    if (!timing) {
        spdlog::warn("[Combat] {} drains nothing: its montage timing is unavailable", name);
        return true;
    }
    const int step = cs.last_trigger_animation;
    const auto played = timing->for_step(step);
    const auto rate = montage_speed(client_key, definition, step);
    const auto resume = cast_sections().resume_at(definition->name, step);
    const auto hit = std::find_if(played.hits.begin(), played.hits.end(), [](const auto& one) { return one.key == 1; });
    const double after = hit != played.hits.end() && rate > 0 ? played.at_wall(hit->at, rate, resume) : -1;
    if (!std::isfinite(after) || after < 0) {
        spdlog::warn("[Combat] {} drains nothing: its hit notify or play rate is unavailable", name);
        return true;
    }
    const auto starts = cs.ability_start.time_since_epoch().count() ? cs.ability_start : std::chrono::steady_clock::now();
    cs.pending_vessel = ClientState::PendingVessel{
        ability_id, cs.last_trigger_instance,
        starts + std::chrono::milliseconds(static_cast<int64_t>(std::llround(after * 1000.0))),
        cs.active_pet->actor.ObjectId, pet_effects_.generation(cs.active_pet->actor.ObjectId), hit->at,
        resume > 0 && hit->at >= resume};
    spdlog::info("[Combat] {} by {} drains {} in {:.2f}s, at its montage hit", name, client_key, cs.active_pet->name,
                 after);
    return true;
}

void GameServer::rebase_vessel_drain(ClientState& cs, const std::string& client_key) {
    if (!cs.pending_vessel || !cs.pending_vessel->awaits_branch) return;
    auto& pending = *cs.pending_vessel;
    if (pending.ability != cs.last_trigger_ability || (cs.last_trigger_instance && pending.instance != cs.last_trigger_instance))
        return;
    const auto* definition = ability_catalog().find(pending.ability);
    const auto* timing = definition ? timing_catalog().find(definition->name) : nullptr;
    if (!timing) return;
    const auto step = timing->for_step(cs.last_trigger_animation);
    const auto resume = cast_sections().resume_at(definition->name, cs.last_trigger_animation);
    const auto rate = montage_speed(client_key, definition, cs.last_trigger_animation);
    if (!(resume > 0) || !(rate > 0) || pending.montage < resume) return;
    const auto after = step.wall_from(resume, pending.montage, rate);
    pending.due = std::chrono::steady_clock::now() + std::chrono::milliseconds(
        static_cast<int64_t>(std::llround(after * 1000.0)));
    pending.awaits_branch = false;
}

void GameServer::settle_vessel_drain(ClientState& cs, const std::string& client_key) {
    if (!cs.pending_vessel) return;
    const auto now = std::chrono::steady_clock::now();
    if (cs.pending_vessel->awaits_branch || now < cs.pending_vessel->due) return;
    const auto pending = *cs.pending_vessel;
    const auto ability_id = pending.ability;
    cs.pending_vessel.reset();
    const auto name = ability_catalog().label(ability_id);
    const auto caster = character_states_.snapshot(client_key);
    const bool same_pet = cs.active_pet && cs.active_pet->actor.ObjectId == pending.actor
        && pending.generation && pet_effects_.generation(pending.actor) == pending.generation
        && cs.active_pet->pools.health > 0;
    if (!same_pet || !caster || caster->dead) {
        spdlog::info("[Combat] {} by {} drains nothing: {}", name, client_key,
                     !same_pet ? "the pet this use began on is gone" : "the caster is dead");
        return;
    }
    auto& pet = *cs.active_pet;
    aoc::abilities::note_landing(cs.use_receipts, pending.ability, pending.instance, pending.montage, 0);
    const auto drain = aoc::world::drain_pet(pet.pools, ability_id);
    const auto actor = character_actor(client_key);
    if (drain.kind == aoc::world::Vessel::Siphon) {
        const auto character = character_effects_.character_of(actor);
        const auto snapshot = character ? character_states_.find(*character) : std::nullopt;
        const float before = snapshot ? snapshot->mana.current : 0.0f;
        const auto after = effect_world_.move_stat(actor, "Mana", drain.amount, std::nullopt, std::nullopt);
        spdlog::info("[Combat] {} drains {:.0f} Mana from {} ({:.0f} left): mana +{:.0f} ({:.0f} -> {:.0f})",
                     name, drain.amount, pet.name, pet.pools.mana, after - before, before, after);
    } else {
        const auto healed = effect_world_.restore(actor, drain.amount);
        spdlog::info("[Combat] {} drains {:.0f} Health from {} ({:.0f} left): health +{:.0f}",
                     name, drain.amount, pet.name, pet.pools.health, healed);
    }
    // Both sides at once rather than at the next tick's poll: the pet's
    // bars (its StatsComponent, which nothing else ever updates) and the
    // owner's pools.
    send_pet_pools(cs, client_key);
    const bool sent = replicate_character_state(cs, cs.addr, client_key);
    spdlog::info("[Combat] {} owner pools {} to {}", name, sent ? "sent" : "unchanged on the wire", client_key);
}

bool GameServer::show_pet_effect(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                 const std::string& record_name, uint32_t item, double seconds) {
    namespace emit = aoc::protocol::emit;
    const auto* record = effect_records().find(record_name);
    emit::EffectInstance entry;
    entry.instance_id = item;
    entry.record_id = record ? record->id : 0;
    entry.start_time = synchronized_seconds();
    entry.duration = shown_duration_for(entry.record_id, seconds);
    entry.tick_time = 1.0f;
    if (const auto state = character_states_.snapshot(client_key)) {
        entry.instigator = character_guid_words(state->identity.id);
        entry.source = entry.instigator;
    }
    const auto stats = pet_part(pet.actor, kPetStats);
    try {
        if (send_on_mount_channel(cs, client_key, pet.channel,
                                  emit::EffectInstanceCodec::current_effect_at(
                                      stats.ObjectId, stats.ServerId, stats.Randomizer, ++pet.effect_key, item,
                                      entry)))
            return true;
        spdlog::warn("[Pet] {} on {} could not be shown", record_name, pet.name);
    } catch (const std::exception& ex) {
        spdlog::warn("[Pet] {} on {} not built: {}", record_name, pet.name, ex.what());
    }
    return false;
}

void GameServer::show_pet_summon(ClientState& cs, const std::string& client_key) {
    if (!cs.active_pet) return;
    auto& pet = *cs.active_pet;
    // Every pet command's requirement is GetEffectCountByTag(GetOwner(),
    // Pet.Summon) >= 1, and a pet-bar slot is used with the pet as its
    // instigator. If the client evaluates it with the pet's own ability
    // component as the context, the effect has to stand on the pet too,
    // not only on its owner (Summoner pass round 20: bar still grey with
    // PetArray resolving). Endless, as on the owner; entry 3 (Amplify 1,
    // Reconstruct 2), re-sent in place.
    const auto* record = effect_records().find_by_id(pet.effect_id);
    if (!record) {
        spdlog::warn("[Pet] {}'s summon effect {} has no record; not shown on the pet", pet.name, pet.effect_id);
        return;
    }
    pet.summon_item = kPetSummonItem;
    if (show_pet_effect(cs, client_key, pet, record->name, pet.summon_item, 0))
        spdlog::info("[Pet] Pet.Summon effect shown on the pet: {} on {} (entry {}, key {})", record->name,
                     pet.name, pet.summon_item, pet.effect_key);
    // And its hidden class marker, endless: Summoner_Pet_Hunter_IsHunter,
    // _Guardian_IsGuardian, _Mystic_IsMystic. Every kit ability's activation
    // requirement is `(GetEffectCount(GetOwner(), <pet>) >= 1 && hasCost) ||
    // (GetEffectCount(GetOwner(), <marker>) >= 1 && hasCost)`, and nothing in
    // the export puts the marker on (the pet's own Blueprint must): round 24
    // had the Hunter's Eviscerate, Incapacitate and Lunge grey with the
    // pet's own effect standing.
    if (const auto* marker = effect_records().find(aoc::world::pet_marker_name(record->name))) {
        pet.marker_item = kPetMarkerItem;
        if (show_pet_effect(cs, client_key, pet, marker->name, pet.marker_item, 0)) {
            spdlog::info("[Pet] class marker shown on the pet: {} on {} (entry {})", marker->name, pet.name,
                         pet.marker_item);
            // Hold the marker in the engine so hit requirements can find it when they ask
            // GetEffectCount(GetTarget(), <marker>) on the pet.
            effects().grant(client_key, pet.actor.ObjectId, marker->id);
        }
    }
    // The Hunter comes out in melee stance carrying Summoner_Pet_Hunter_Stance_Melee,
    // the effect its StanceSwap swaps (Keith 2026-10-04 20:55: no StanceSwap press
    // has reached the server yet).
    show_pet_stance(cs, client_key, pet);
}

void GameServer::end_pet_effect(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                const std::string& record_name, uint32_t& item) {
    if (!item) return;
    const auto stats = pet_part(pet.actor, kPetStats);
    try {
        if (!send_on_mount_channel(cs, client_key, pet.channel,
                                   aoc::protocol::emit::EffectInstanceCodec::effect_ended_at(
                                       stats.ObjectId, stats.ServerId, stats.Randomizer, ++pet.effect_key, item)))
            spdlog::warn("[Pet] {}'s end on {} could not be sent", record_name, pet.name);
    } catch (const std::exception& ex) {
        spdlog::warn("[Pet] {}'s end on {} not built: {}", record_name, pet.name, ex.what());
    }
    item = 0;
    spdlog::info("[Pet] {} ended on {}", record_name, pet.name);
}

namespace {
// An effect record's own duration in seconds, or `fallback` when it names none.
template <typename Record>
double record_seconds(const Record* record, double fallback) {
    if (record && !record->duration.empty()) {
        try { return std::stod(record->duration); } catch (const std::exception&) {}
    }
    return fallback;
}

std::chrono::steady_clock::time_point seconds_from_now(double seconds) {
    return std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                  std::chrono::duration<double>(seconds));
}

// `ActivePet::amplify_item` while Summoner_Amplify stands in the effect engine: the pet counts as amplified
// (its swings, Essence), but the engine shows and ends its own entry on the pet (`show_pet_status_effect`),
// so this value is never sent. Kept clear of the entries the engine counts up from the marker item.
constexpr uint32_t kAmplifyHeldByEngine = std::numeric_limits<uint32_t>::max();
}

bool GameServer::handle_pet_buff_use(ClientState& cs, const std::string& client_key, uint64_t ability_id) {
    if (handle_pet_aimed_use(cs, client_key, ability_id)) return true;
    if (ability_id != aoc::world::kAmplify) return land_owner_use_on_pet(cs, client_key, ability_id);
    const auto name = ability_catalog().label(ability_id);
    if (!cs.active_pet) {
        spdlog::info("[Pet] {} by {} has no pet to amplify", name, client_key);
        return true;
    }
    auto& pet = *cs.active_pet;
    // effect_durations: Summoner_Amplify 10
    const double seconds = record_seconds(effect_records().find("Summoner_Amplify"), 10.0);
    pet.amplified_until = seconds_from_now(seconds);
    // Summoner_Amplify stands on the pet in the effect engine (PetEffectWorld), so its OwnerHits reaction
    // (Parasitism) and Amplify_Tracker ticks run (#754). Landed through its own hit `Summoner_Amplify` (the
    // ability's key 1), with the owner as instigator, whose purchase Parasitism's trigger asks:
    // `EffectEngine::grant` holds infinite passives only, and refused this 10 s buff every time (#1609).
    const auto* amplify = effect_records().find("Summoner_Amplify");
    bool held = false;
    if (amplify) {
        effects().apply_hit(client_key, amplify->name, pet.actor.ObjectId, aoc::world::EffectClock::now(), ability_id);
        held = effects().holds(pet.actor.ObjectId, amplify->id);
    }
    if (held) {
        // An entry an earlier cast showed by hand goes, or the pet would show the buff twice.
        if (pet.amplify_item != kAmplifyHeldByEngine)
            end_pet_effect(cs, client_key, pet, "Summoner_Amplify", pet.amplify_item);
        pet.amplify_item = kAmplifyHeldByEngine;
    } else {
        // STACK_OverrideAlways: a recast replaces the entry in place.
        if (!pet.amplify_item) pet.amplify_item = 1;
        show_pet_effect(cs, client_key, pet, "Summoner_Amplify", pet.amplify_item, seconds);
    }
    spdlog::info("[Pet] {} on {} for {:.0f}s: damage x{:.2f}, swings {:.2f}x as often, essence per hit doubled "
                 "(entry key {})", name, pet.name, seconds, aoc::world::kAmplifyDamageMult,
                 1.0 + aoc::world::kAmplifySpeed, pet.effect_key);
    return true;
}

bool GameServer::land_owner_use_on_pet(ClientState& cs, const std::string& client_key, uint64_t ability_id) {
    const auto landings = aoc::abilities::pet_landings(ability_id, ability_hits(), effect_records());
    if (landings.empty()) return false;
    const auto name = ability_catalog().label(ability_id);
    // Soul Flare reaches its vessel through the queued Ally projectile hit.
    // Its hidden effect then owns the pet-centred explosion. Applying that
    // effect here bypasses travel, cancellation and the vessel generation.
    if (name == "Summoner_SoulFlare") return false;
    // A pet's own ability is its kit's, which `handle_pet_ability_use` performs. The one with a pet landing is the
    // Hunter's StanceSwap: its PetHit takes one stance effect off and puts the other on, each under a requirement
    // asked of the pet. Put on here, every press left the pet holding Stance_Melee and Stance_Ranged as two more
    // entries, so its client showed the Hunter in both stances whatever the button did (#1700); `show_pet_stance`
    // swaps its single stance entry instead.
    if (name.rfind("Summoner_Pet_", 0) == 0) return false;
    if (!cs.active_pet) {
        spdlog::info("[Pet] {} by {} has no pet to land on", name, client_key);
        return true;
    }
    auto& pet = *cs.active_pet;
    const auto owner = character_states_.snapshot(client_key);
    for (const auto& one : landings) {
        // The effect record's own requirement, its instigator the owner:
        // `Summoner_Bond_Pet` wants `Summoner_Passive_Bond_Mutual` bought.
        if (!one.requirement.empty() &&
            !(owner && character_states_.evaluate_expression(owner->identity.id, one.requirement, one.effect) > 0.5f)) {
            spdlog::info("[Pet] {}'s {} does not go on {}: its requirement {}", name, one.effect, pet.name,
                         aoc::world::requirement_text(one.requirement));
            continue;
        }
        put_pet_kit_effect(cs, client_key, pet, name, one.effect_id, false);
        // Kept on by the owner's ticking effect (Bond's 9 s `_Apply`), not
        // by the press: `step_pet` puts it back at each tick while the
        // owner holds that effect and still meets this requirement, and
        // takes it off once they do not.
        if (one.kept_by)
            pet.kept_by_owner[one.effect_id] = {one.kept_by, one.tick_seconds, seconds_from_now(one.tick_seconds)};
    }
    return true;
}

void GameServer::end_pet_amplify(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    // The engine's own entry runs out and is taken off by the engine.
    if (pet.amplify_item == kAmplifyHeldByEngine) {
        pet.amplify_item = 0;
        return;
    }
    end_pet_effect(cs, client_key, pet, "Summoner_Amplify", pet.amplify_item);
}

bool GameServer::handle_pet_aimed_use(ClientState& cs, const std::string& client_key, uint64_t ability_id) {
    if (!aoc::world::aimed_at_pet(ability_id)) return false;
    const auto name = ability_catalog().label(ability_id);
    if (!cs.active_pet) {
        spdlog::info("[Pet] {} by {} has no pet to land on", name, client_key);
        return true;
    }
    auto& pet = *cs.active_pet;
    if (ability_id == aoc::world::kReconstruct) {
        // Its hit `Summoner_Reconstruct` (Ally) puts the effect of that name
        // on the pet: a 10 s buff whose `Summoner_Reconstruct_Tick` heals
        // every 2 s (design/effect-records.json), `EvalFormula(HealingMod)`
        // with Base 1.5 at the owner's healing power (`tick_pet_effects`).
        const auto* record = effect_records().find("Summoner_Reconstruct");
        const double seconds = record_seconds(record, 10.0);
        pet.reconstruct_until = seconds_from_now(seconds);
        if (!pet.reconstruct_item) pet.reconstruct_item = 2;   // Amplify holds entry 1
        show_pet_effect(cs, client_key, pet, "Summoner_Reconstruct", pet.reconstruct_item, seconds);
        if (record) start_pet_effect_clock(pet, record->id, ability_id);
        spdlog::info("[Pet] {} on {} for {:.0f}s (entry key {}): it heals every {:.1f}s", name, pet.name, seconds,
                     pet.effect_key, record ? record->tick_timer : 0.0);
        return true;
    }
    // Transpose: the owner goes to the pet (its `BehindTarget` teleport,
    // the pet being the target) and the pet to where the owner stood. The
    // record names no distance behind, so the owner lands on the pet's spot.
    if (!cs.position_current) {
        spdlog::info("[Pet] {} by {}: the owner's position is not known yet", name, client_key);
        return true;
    }
    const auto owner_at = *cs.position_current;
    const auto pet_at = pet.where;
    if (const auto refused = emberspring_.teleport_player(cs, client_key, pet_at[0], pet_at[1], pet_at[2],
                                                          pet.facing)) {
        spdlog::info("[Pet] {} by {} refused: {}", name, client_key, *refused);
        return true;
    }
    pet.where = {owner_at[0], owner_at[1], owner_at[2]};
    pet.go_to.reset();
    pet.brain.emplace(aoc::world::NpcPoint{owner_at[0], owner_at[1], owner_at[2]}, pet.facing, pet_brain_config());
    if (!send_on_mount_channel(cs, client_key, pet.channel,
                               aoc::net::NpcEmitter::movement_update(owner_at[0], owner_at[1], owner_at[2],
                                                                     pet.facing, 0, 0, 0, false,
                                                                     cs.movement_stamp(), 0)))
        spdlog::warn("[Pet] {} could not be moved", pet.name);
    pet.run_sent = false;
    spdlog::info("[Pet] {}: {} to ({:.0f}, {:.0f}, {:.0f}), {} to ({:.0f}, {:.0f}, {:.0f})", name, client_key,
                 pet_at[0], pet_at[1], pet_at[2], pet.name, owner_at[0], owner_at[1], owner_at[2]);
    return true;
}

GameServer::HitRecords GameServer::pet_hit_records(uint64_t ability, uint64_t hit, uint64_t damage,
                                                   bool moves_nothing) {
    HitRecords records{aoc::protocol::emit::AbilityComponentCodec::kAbilityTypeId, ability, hit, damage,
                       moves_nothing};
    records.predicted = ability_hits().thrown_hit(ability, hit);
    return records;
}

void GameServer::start_pet_effect_clock(ClientState::ActivePet& pet, uint64_t effect_id, uint64_t ability) {
    const auto* record = effect_records().find_by_id(effect_id);
    if (!record || !record->ticks()) return;
    pet.effect_clocks[effect_id] = {std::chrono::steady_clock::now(), 0, ability};
}

void GameServer::tick_pet_effects(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                  std::chrono::steady_clock::time_point now) {
    for (auto clock = pet.effect_clocks.begin(); clock != pet.effect_clocks.end();) {
        const auto* record = effect_records().find_by_id(clock->first);
        const bool standing = record && (record->name == "Summoner_Reconstruct" ? pet.reconstruct_item != 0
                                                                              : pet.kit_effects.count(clock->first) > 0);
        if (!standing) { clock = pet.effect_clocks.erase(clock); continue; }
        const double elapsed = std::chrono::duration<double>(now - clock->second.on).count();
        const int due = aoc::world::pet_ticks_due(elapsed, record->tick_timer, record->ignore_initial_tick,
                                                  record->infinite_duration ? 0.0 : record_seconds(record, 0.0),
                                                  clock->second.fired);
        for (int tick = 0; tick < due; ++tick) {
            ++clock->second.fired;
            const auto owner = character_states_.snapshot(client_key);
            if (!owner) break;
            const auto use = effects().use_of(*owner, 1.0f, false);
            bool moved = false;
            for (const auto& hit_name : record->tick) {
                const auto* hit = effect_records().hit(hit_name);
                if (!hit) continue;
                for (const auto* magnitude : effect_records().moved_by(hit->name)) {
                    if (magnitude->stat != "Health" || !magnitude->scaled() || !magnitude->heals()) continue;
                    const double coefficient = aoc::world::leading_number(magnitude->amount()).value_or(0.0);
                    // The pet is not in the effect world: nothing of its own
                    // to scale the heal it receives by.
                    const auto amount = coefficient > 0 ? effects().scaled_heal(coefficient, use, 0) : std::nullopt;
                    if (!amount) continue;
                    moved = true;
                    spdlog::info("[Pet] {}'s tick {} heals {} ({:.2f} x HealingPower)", record->name,
                                 clock->second.fired, pet.name, coefficient);
                    heal_pet(cs, client_key, pet,
                             pet_hit_records(clock->second.ability, hit->id, magnitude->id, false), *amount);
                }
            }
            if (!moved)
                spdlog::info("[Pet] {}'s tick {} on {} moves no Health this server reads", record->name,
                             clock->second.fired, pet.name);
        }
        ++clock;
    }
}

void GameServer::heal_pet(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                          const HitRecords& records, double amount) {
    const auto restored = aoc::world::heal_pet_pools(pet.pools, amount);
    spdlog::info("[Pet] {} healed for {:.0f} of {:.0f} ({:.0f}/{:.0f})", pet.name, restored, amount, pet.pools.health,
                 pet.pools.max_health);
    if (!(restored > 0)) return;
    send_pet_pools(cs, client_key);
    const auto capsule = pet_part(pet.actor, kPetCapsule);
    const std::array<double, 3> at{static_cast<double>(pet.where[0]), static_cast<double>(pet.where[1]),
                                   static_cast<double>(pet.where[2])};
    send_hit_confirmation(cs, cs.addr, client_key, records, capsule, at, restored, restored, pet.name,
                          static_cast<int32_t>(std::lround(restored)));
}

void GameServer::refund_pet_kit_charge(ClientState& cs, const std::string& client_key, uint64_t ability_id,
                                       const std::string& name) {
    ability_id = cooldown_key(cs, ability_id);  // a PetCommand sharer's charge is its tag's entry's
    const auto owed = cs.cooldowns.find(ability_id);
    if (owed == cs.cooldowns.end()) return;
    if (owed->second.remaining + 1 < owed->second.maximum) {
        ++owed->second.remaining;
        if (owed->second.spent > 0) --owed->second.spent;
        if (owed->second.window_start > 0.0) send_cooldown(cs, cs.addr, client_key, ability_id, cooldown_entry_name(ability_id, name));
    } else {
        reset_cooldown(cs, client_key, ability_id, name);
    }
    spdlog::info("[Pet] {} was refused: its owner's charge is given back", name);
}

void GameServer::confirm_pet_blow(ClientState& cs, const std::string& owner_key, const ClientState::ActivePet& pet,
                                  const aoc::world::NpcCombatant& npc, HitRecords records, int32_t amount) {
    if (!config_.combat.cosmetic_pet_hit_numbers || amount <= 0) return;
    // The creature's own records, as `confirm_npc_hit` names them for a blow on
    // a player: its magnitude is what the number is drawn from.
    records.predicted = true;
    const std::array<double, 3> at{static_cast<double>(pet.where[0]), static_cast<double>(pet.where[1]),
                                   static_cast<double>(pet.where[2])};
    const auto value = -static_cast<float>(amount);
    send_hit_confirmation(cs, cs.addr, owner_key, records, pet_part(pet.actor, kPetCapsule), at, value, value,
                          pet.name, amount);
    const auto owner = character_states_.snapshot(owner_key);
    spdlog::info("[Pet] cosmetic number to {}: {} hits {} for {}", owner ? owner->identity.name : owner_key, npc.id,
                 pet.name, amount);
}

bool GameServer::handle_pet_ability_use(ClientState& cs, const std::string& client_key, uint64_t ability_id,
                                        bool charged) {
    const auto* definition = ability_catalog().find(ability_id);
    if (!definition || definition->name.rfind("Summoner_Pet_", 0) != 0) return false;
    // A press the pet refuses costs its owner no cooldown (round 41: Brace was
    // refused and still cooled down). Only a press through the owner's own
    // ability path was charged one; a pet bar press never was.
    const auto refused = [&] {
        if (charged) refund_pet_kit_charge(cs, client_key, ability_id, definition->name);
        return true;
    };
    if (!cs.active_pet) {
        spdlog::info("[Pet] {} pressed by {} with no pet out", definition->name, client_key);
        return refused();
    }
    auto& pet = *cs.active_pet;
    std::string kit;
    for (const auto& one : pet_catalog().all())
        if (one.effect_id == pet.effect_id) kit = one.name;
    if (!aoc::world::pet_owns_ability(kit, definition->name)) {
        spdlog::info("[Pet] {} pressed by {}: not in {}'s kit ({})", definition->name, client_key, pet.name, kit);
        return refused();
    }
    // The Hunter's StanceSwap: melee <-> ranged, and its basic attack with it
    // (Summoner_Pet_Hunter_Attack_Melee / _Attack_Ranged). Its PetHit swaps
    // the pet's Summoner_Pet_Hunter_Stance_Melee / _Ranged, which the pet
    // carries from the summon (show_pet_stance).
    if (definition->name == "Summoner_Pet_Hunter_StanceSwap") {
        pet.ranged = !pet.ranged;
        if (const auto* attack = ability_catalog().find_by_name(kit + (pet.ranged ? "_Attack_Ranged" : "_Attack_Melee"))) {
            pet.attack_ability = attack->id;
            pet.attack_name = attack->name;
            pet.attack_montage = cast_sections().montage(attack->name, 0);
        }
        show_pet_stance(cs, client_key, pet);
        spdlog::info("[Pet] {} swaps to {} stance ({})", pet.name, pet.ranged ? "ranged" : "melee", pet.attack_name);
        return true;
    }
    // A toggle pressed while its effect stands turns it off: the held pose it
    // started ends and the pet walks, runs and fights again (Keith, round 32:
    // "Guard/Brace = toggle"; Brace is no longer one, #1751). Free, and no hit
    // lands: only putting it on is paid for (round 32 charged 40 Essence for
    // every press, on or off).
    if (pet_toggles_off(pet, ability_id, definition->name)) {
        end_pet_swing(cs, client_key, pet);
        put_pet_kit_effects(cs, client_key, pet, ability_id, definition->name);
        spdlog::info("[Pet] {} ends {}: its pose is over, it walks and fights again", pet.name, definition->name);
        return true;
    }
    // Its own cooldown, from its record: the pet bar shows the client none,
    // so every press arrives (round 32: five Taunts in four seconds).
    const auto now = std::chrono::steady_clock::now();
    if (const auto ready = pet.kit_ready.find(ability_id); ready != pet.kit_ready.end() && now < ready->second) {
        spdlog::info("[Pet] {} refused: cooling down, {:.1f}s left", definition->name,
                     std::chrono::duration<double>(ready->second - now).count());
        return refused();
    }
    // One kit montage at a time: a press while another still plays is
    // refused, as a player's own cast refuses the next (round 34: two
    // Essence Eruptions 0.18 s apart, 60 Essence paid; its record's cooldown
    // is only 0.1 s).
    if (pet.kit_pose_ability && now < pet.kit_pose_ends) {
        spdlog::info("[Pet] {} refused: {} is still playing {}, {:.1f}s left", definition->name, pet.name,
                     ability_catalog().label(pet.kit_pose_ability),
                     std::chrono::duration<double>(pet.kit_pose_ends - now).count());
        return refused();
    }
    // Aimed at a mob, it is the one the OWNER has selected, and that mob
    // becomes the pet's own target too; out of reach, the pet runs to it and
    // uses it there (Keith, round 32: "taunt casts on whichever target the pet
    // has targeted, it doesn't run over and cast on my target").
    const auto selected = pet_hostile_selection(cs, client_key);
    const bool aimed = kit_aims_at_mob(ability_id);
    const auto foe = selected ? pet_foe_body(cs, client_key, selected) : std::nullopt;
    if (aimed && !foe) {
        spdlog::info("[Pet] {} refused: {} has no live mob selected for {}", definition->name, client_key, pet.name);
        return refused();
    }
    // A sitting pet stands up for any kit press but another Sit (round 41).
    if (definition->name != "Summoner_Pet_General_Sit" && pet_holds_ground(pet, true))
        release_pet_hold(cs, client_key, pet, definition->name.c_str(), true);
    // STTeleport (Summoner_Pet_LeashTeleport at Default_TargetPetOwner): the
    // pet comes to its owner, where a summon puts it, then plays its montage.
    if (definition->name == aoc::world::kPetTeleport && !teleport_pet_to_owner(cs, client_key, pet))
        return refused();
    // Sitting down drops what it was doing; it sits until told otherwise.
    if (definition->name == "Summoner_Pet_General_Sit") {
        pet.orders.target = 0;
        pet.orders.healing = false;
        pet.go_to.reset();
        pet.heal_target.clear();
        pet.heal_pet_actor = 0;
        pet.heal_waiting = false;
    }
    if (aimed) {
        const auto* mob = &*foe;
        if (pet.orders.target != selected)
            spdlog::info("[Pet] {} turns to {}, its owner's target (was {}), for {}", pet.name, mob->id, pet.orders.target,
                         definition->name);
        aoc::world::apply_pet_command(pet.orders, aoc::world::PetCommandKind::Attack, selected, 0);
        // The override above set the pet's target; a press refused from here on must not leave a Passive pet
        // swinging at it (the basic-swing loop does not look at the stance).
        const auto refused_ordered = [&] {
            if (aoc::world::stop_after_commanded_skill(pet.orders)) pet.queued_kit.reset();
            return refused();
        };
        pet.heal_target.clear();
        pet.heal_pet_actor = 0;
        const double reach = aoc::world::kit_reach_cm(kit_leaps(ability_id), pet.ranged, kPetRangedCm, kPetHeelCm,
                                                      mob->body_radius_cm);
        const double dx = mob->x - pet.where[0], dy = mob->y - pet.where[1];
        if (dx * dx + dy * dy > reach * reach) {
            if (pet_holds_ground(pet)) {
                spdlog::info("[Pet] {} refused: {} holds its ground and {} is {:.0f} cm off (reach {:.0f})",
                             definition->name, pet.name, mob->id, std::sqrt(dx * dx + dy * dy), reach);
                return refused_ordered();
            }
            pet.queued_kit = ClientState::ActivePet::QueuedKitUse{ability_id, selected, now + kPetKitRunLimit};
            spdlog::info("[Pet] {} runs to {} ({:.0f} cm off, reach {:.0f}) to use {}", pet.name, mob->id,
                         std::sqrt(dx * dx + dy * dy), reach, definition->name);
            return true;
        }
    }
    pet.queued_kit.reset();
    // Freeze the friendly mouseover/selected target at press time for non-mob kit skills
    // (Recreate 2.0 s, Cleanse 0.34 s) while trigger_target_override is still in scope (#1428).
    // Not aimed: a creature selection as before, never a hostile player, whom a friendly hit would take for
    // the friend it is commanded at and drop (`KitAim::Owner`'s commanded friend).
    uint64_t kit_target = aimed ? selected : pet_quarry_of(cs);
    if (!aimed) {
        if (const auto picked = selected_friend(cs); !picked.empty())
            kit_target = character_actor(picked);
        // The owner selected their own pet or an allied summoner's pet: friendly kit hits
        // (Recreate, Cleanse) land on that pet (#1444, #1941).
        else if (const uint64_t friendly_pet = selected_friendly_pet(cs); friendly_pet != 0)
            kit_target = friendly_pet;
        else if (cs.help_target().ObjectId == pet.actor.ObjectId)
            kit_target = pet.actor.ObjectId;
    }
    const bool done = perform_pet_kit(cs, client_key, pet, *definition, kit_target);
    // A Passive pet is done once the skill it was told to use is spent, or refused (Essence).
    if (aoc::world::stop_after_commanded_skill(pet.orders)) pet.queued_kit.reset();
    return done ? true : refused();
}

bool GameServer::dimensional_bolt_recast(ClientState& cs, const std::string& client_key, uint64_t ability_id,
                                         int32_t animation_index) {
    const auto recast = aoc::world::bolt_recast(ability_id, animation_index);
    if (recast == aoc::world::BoltRecast::None) return false;
    const auto name = ability_catalog().label(ability_id);
    if (!cs.active_pet) {
        spdlog::info("[Pet] {} pressed again (animation {}) with no pet out: a plain bolt", name, animation_index);
        return false;
    }
    auto& pet = *cs.active_pet;
    const bool behind = recast == aoc::world::BoltRecast::HunterBehindMark;
    const auto* mark = effect_records().find("Summoner_DimensionalBolt");
    const auto carries = [&](const aoc::world::NpcCombatant& body) {
        return mark && body.alive() && effects().standing_effect(body.actor_guid, mark->id).has_value();
    };
    // What its bolt marked: the owner's selection if it carries the mark,
    // else the nearest to the pet that does, inside the teleport hit's reach.
    // A marked player counts as a creature does (`pet_pvp`): `_TeleportTarget`
    // is applicable_targets Enemy, types 0 (design/effect-records.json), and
    // `pet_foe_body` asks the pair rule again now, so a duel ended or a party
    // joined since the bolt leaves the player where they are.
    std::optional<aoc::world::NpcCombatant> marked;
    double best = aoc::world::kBoltTeleportReachCm * aoc::world::kBoltTeleportReachCm;
    if (auto selected = pet_foe_body(cs, client_key, pet_hostile_selection(cs, client_key)); selected && carries(*selected))
        marked = std::move(selected);
    const auto consider = [&](const aoc::world::NpcCombatant& body) {
        if (!carries(body)) return;
        const double dx = body.x - pet.where[0], dy = body.y - pet.where[1];
        if (dx * dx + dy * dy <= best) { best = dx * dx + dy * dy; marked = body; }
    };
    if (!marked) {
        for (const auto& [actor, npc] : creatures_near_for(cs.char_id, pet.where[0], pet.where[1],
                                                           aoc::world::kBoltTeleportReachCm, 0.0))
            consider(npc);
        if (aoc::live_rates::pet_pvp_on())
            for (const auto& player : zone_players())
                if (const auto body = pet_foe_body(cs, client_key, player.actor)) consider(*body);
    }
    if (!marked) {
        spdlog::info("[Pet] {} pressed again (animation {}): nothing it may strike carries its mark within {:.0f} cm of {}; "
                     "nothing moves", name, animation_index, aoc::world::kBoltTeleportReachCm, pet.name);
        return true;
    }
    // `_Teleport` asks "no Hunter", `_Teleport_Behind` "a Hunter".
    const auto* summon = effect_records().find_by_id(pet.effect_id);
    const bool hunter = summon && summon->name == "Summoner_Pet_Hunter";
    if (hunter != behind) {
        spdlog::info("[Pet] {} pressed again (animation {}): {} does not meet {}'s requirement; nothing moves", name,
                     animation_index, pet.name,
                     behind ? "Summoner_DimensionalBolt_Teleport_Behind" : "Summoner_DimensionalBolt_Teleport");
        return true;
    }
    std::array<double, 3> from{pet.where[0], pet.where[1], pet.where[2]};
    if (behind && cs.position_current)
        from = {(*cs.position_current)[0], (*cs.position_current)[1], (*cs.position_current)[2]};
    auto spot = aoc::world::bolt_landing(from, {marked->x, marked->y, marked->z}, marked->body_radius_cm, behind);
    spot[2] = pet_ground_z(spot[0], spot[1], marked->z, pet.standing_cm);
    pet.where = {spot[0], spot[1], spot[2]};
    pet.facing = aoc::world::yaw_toward(spot[0], spot[1], marked->x, marked->y);
    pet.go_to.reset();
    pet.queued_kit.reset();
    pet.brain.emplace(aoc::world::NpcPoint{spot[0], spot[1], spot[2]}, pet.facing, pet_brain_config());
    if (!send_on_mount_channel(cs, client_key, pet.channel,
                               aoc::net::NpcEmitter::movement_update(spot[0], spot[1], spot[2], pet.facing, 0, 0, 0,
                                                                     false, cs.movement_stamp(), 0)))
        spdlog::warn("[Pet] {} could not be moved", pet.name);
    pet.run_sent = false;
    // `Summoner_DimensionalBolt_TeleportTarget` takes the caster's own mark off the mob (MaxNumEffectsToRemove 1, its
    // removal_filter GetInstigator() == GetEffectInstigator(): another Summoner's mark on the same mob stays). A
    // mark that stayed made every later press on the creature a recast, which moved the pet and fired no bolt.
    // Both `_TeleportTarget` and `_TeleportTarget_Behind` also recurse into `Summoner_DimensionalBolt_Remove` on
    // Default_Self (design/effect-records.json:156656, :164568, :156751), removing Lockout and Lockout_2 so
    // Lockout_2's remove hit (`Summoner_DimensionalBolt_Cooldown`, +12 s) starts the cooldown immediately (#1862).
    const auto now = std::chrono::steady_clock::now();
    effects().release(marked->actor_guid, mark->id, client_key, now);
    effects().apply_hit(client_key, "Summoner_DimensionalBolt_Remove", character_actor(client_key), now, ability_id);
    spdlog::info("[Pet] {} second press: {} teleports {} {} at ({:.0f}, {:.0f}, {:.0f}) through {}", name, pet.name,
                 behind ? "behind" : "to", marked->id, spot[0], spot[1], spot[2],
                 behind ? "Summoner_DimensionalBolt_TeleportTarget_Behind" : "Summoner_DimensionalBolt_TeleportTarget");
    return true;
}

bool GameServer::teleport_pet_to_owner(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    std::optional<aoc::net::CharacterPosition> owner_at;
    if (cs.position_current) owner_at = *cs.position_current;
    else if (cs.position_last_saved) owner_at = *cs.position_last_saved;
    if (!owner_at) {
        spdlog::info("[Pet] {} cannot come to {}: the owner's position is not known yet", pet.name, client_key);
        return false;
    }
    const bool had_deck = pet.deck.has_value();
    auto deck = owner_pet_deck(cs, pet.standing_cm);
    aoc::net::CharacterPosition spot = pet_spot_beside_owner(cs, *owner_at, pet.standing_cm);
    if (deck) {
        if (const auto deck_pos = pet_deck_place_now(cs, *deck)) spot = *deck_pos;
        else deck.reset();
    }
    pet.where = spot;
    pet.deck = deck;
    pet.orders.target = 0;
    pet.go_to.reset();
    pet.queued_kit.reset();
    pet.brain.emplace(aoc::world::NpcPoint{spot[0], spot[1], spot[2]}, pet.facing, pet_brain_config());
    if (pet.deck || had_deck) {
        tell_pet_base(cs, client_key, pet);
    } else if (!send_on_mount_channel(cs, client_key, pet.channel,
                                      aoc::net::NpcEmitter::movement_update(spot[0], spot[1], spot[2], pet.facing, 0, 0, 0,
                                                                            false, cs.movement_stamp(), 0)))
        spdlog::warn("[Pet] {} could not be moved", pet.name);
    pet.run_sent = false;
    spdlog::info("[Pet] {} teleports to {} at ({:.0f}, {:.0f}, {:.0f})", pet.name, client_key, spot[0], spot[1],
                 spot[2]);
    return true;
}

bool GameServer::try_pet_automatic_kit(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    const auto now = std::chrono::steady_clock::now();
    if (now < pet.swing_due || pet.queued_kit || pet_holds_ground(pet)
        || (pet.kit_pose_ability && now < pet.kit_pose_ends) || !(pet.pools.health > 0)) return false;
    const auto* automation = effect_records().find("TEMP_Pet_Automation");
    aoc::world::PetAutoContext context;
    context.enabled = automation && effects().holds(character_actor(client_key), automation->id);
    if (!context.enabled) return false;
    context.essence = owner_essence(client_key);
    uint64_t target = pet.orders.target;
    if (const auto* npc = target ? npc_combat().find(target) : nullptr; npc && npc->alive()) {
        const auto permissions = player_permissions_toward(*npc);
        context.attackable = permissions && (*permissions & aoc::world::combat_action::kHarm);
        context.hostile = permissions
            && aoc::world::combat_relationship(*permissions) == aoc::world::CombatRelationship::Hostile;
        if (const auto* fight = npc_aggro_.find(target)) {
            const auto pet_key = aoc::world::pet_hate_key(client_key);
            if (!fight->forced.empty() && now < fight->forced_until)
                context.most_hated = fight->forced == pet_key;
            else if (!fight->hate.empty()) {
                const auto top = std::max_element(fight->hate.begin(), fight->hate.end(), [&](const auto& a, const auto& b) {
                    return a.second.rank(creature_ai().targeting.soft_claim) < b.second.rank(creature_ai().targeting.soft_claim);
                });
                context.most_hated = top->first == pet_key;
            }
        }
    } else if (const auto foe = target ? pet_player_foe(cs, client_key, target) : std::nullopt) {
        // A player foe (`pet_pvp`): attackable and hostile by the owner's own pair rule; a player has no hate map.
        const auto permissions = pair_permissions(cs.char_id, target, false, {}, true).value_or(0);
        context.attackable = (permissions & aoc::world::combat_action::kHarm) != 0;
        context.hostile = aoc::world::combat_relationship(permissions) == aoc::world::CombatRelationship::Hostile;
    } else if (!pet.heal_target.empty()) {
        const auto friend_state = character_states_.snapshot(pet.heal_target);
        target = character_actor(pet.heal_target);
        if (!friend_state || friend_state->dead || !target) return false;
        const auto permissions = pet.heal_target == client_key ? aoc::world::combat_action::kHelp
            : pair_permissions(cs.char_id, target, false, {}, true).value_or(0);
        context.helpable = (permissions & aoc::world::combat_action::kHelp) != 0;
        context.friendly = aoc::world::combat_relationship(permissions) == aoc::world::CombatRelationship::Friendly;
        context.health = friend_state->health.current;
        context.max_health = friend_state->health.maximum;
        if (const auto view = effect_world_.view(target))
            for (const auto& held : view->effects) {
                const auto* record = effect_records().find(held.name);
                if (!held.granted && record && record->category.find("EFFECT_Debuff") != std::string::npos
                    && record->dispellable.value_or(false)) {
                    context.dispellable = true;
                    break;
                }
            }
    } else if (pet.heal_pet_actor != 0) {
        const auto pet_owner = pet_owner_of(pet.heal_pet_actor);
        const auto* target_owner_cs = pet_owner ? clients_.find(*pet_owner) : nullptr;
        if (!target_owner_cs || !target_owner_cs->active_pet ||
            target_owner_cs->active_pet->actor.ObjectId != pet.heal_pet_actor ||
            target_owner_cs->active_pet->pools.health <= 0.0) {
            return false;
        }
        target = pet.heal_pet_actor;
        const auto permissions = (*pet_owner == client_key)
                                     ? aoc::world::combat_action::kHelp
                                     : pair_permissions(cs.char_id, target, false, {}, true).value_or(0);
        context.helpable = (permissions & aoc::world::combat_action::kHelp) != 0;
        context.friendly = (*pet_owner == client_key) ||
                           aoc::world::combat_relationship(permissions) == aoc::world::CombatRelationship::Friendly;
        context.health = target_owner_cs->active_pet->pools.health;
        context.max_health = target_owner_cs->active_pet->pools.max_health;
        if (const auto view = effect_world_.view(target))
            for (const auto& held : view->effects) {
                const auto* record = effect_records().find(held.name);
                if (!held.granted && record && record->category.find("EFFECT_Debuff") != std::string::npos
                    && record->dispellable.value_or(false)) {
                    context.dispellable = true;
                    break;
                }
            }
    }
    const aoc::abilities::AbilityDefinition* selected = nullptr;
    aoc::world::select_pet_automation(pet.kind, context, [&](std::string_view name) {
        const auto* ability = ability_catalog().find_by_name(std::string(name));
        if (!ability) return false;
        if (const auto ready = pet.kit_ready.find(ability->id); ready != pet.kit_ready.end() && now < ready->second)
            return false;
        if (!perform_pet_kit(cs, client_key, pet, *ability, target)) return false;
        selected = ability;
        return true;
    });
    return selected != nullptr;
}

bool GameServer::perform_pet_kit(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                 const aoc::abilities::AbilityDefinition& definition_ref, uint64_t selected) {
    const auto* definition = &definition_ref;
    const uint64_t ability_id = definition->id;

    const auto* keys = ability_hits().find(ability_id);
    // The owner's price (Keith 2026-10-04 20:41 and 20:51: Stomp and Essence
    // Eruption cost nothing): the _OwnerCost hit, aimed Default_TargetPetOwner,
    // moves Summoner_Essence by its magnitude (Summoner_EssenceCost_30 is -30,
    // Guard_Toggle's Brace_OwnerCost -40, Taunt's -15), gated by the ability's
    // activation requirement `GetStat(GetCreatureOwner(GetOwner()), Essence) >= N`,
    // N being the same number for all but Guard_Toggle (>= 0).
    float price = 0;
    if (keys)
        for (const auto& [key, id] : keys->hits) {
            const auto* hit = effect_records().hit_by_id(id);
            if (!hit || !aoc::world::is_owner_cost_hit(hit->name)) continue;
            for (const auto* magnitude : effect_records().moved_by(hit->name))
                if (magnitude->stat == "Summoner_Essence") {
                    float step_price = aoc::world::owner_essence_cost(magnitude->value);
                    // Mystic Recreate (-20 + GetEffectCount(Compassion)) and EssenceEruption (-30 + Compassion) (#754).
                    if (step_price > 0 && magnitude->value.find("GetEffectCount(") != std::string::npos) {
                        if (const auto* comp = effect_records().find("Summoner_Pet_Mystic_Compassion")) {
                            const auto now_tp = aoc::world::EffectClock::now();
                            int stacks = 0;
                            for (const auto& held_fx : pet_effects_.held_effects(pet.actor.ObjectId))
                                if (!held_fx.removed && held_fx.record == comp->id
                                    && (!held_fx.expires.time_since_epoch().count() || held_fx.expires > now_tp))
                                    stacks += std::max(1, held_fx.stacks);
                            step_price = std::max(0.0f, step_price - static_cast<float>(stacks));
                        }
                    }
                    price += step_price;
                }
        }
    const float gate = aoc::world::essence_threshold(definition->activation_requirement).value_or(price);
    // The pet's own price: the record's Costs[] Mana (Taunt `25 * ManaCostMult` while the pet carries
    // Summoner_Pet_Guardian_IsGuardian), evaluated with the pet as GetOwner() and GetInstigator(): its
    // sheet, its owner's level, and the summon effect and class marker this server shows on it
    // (`show_pet_summon`), which stand in ActivePet and not in the pet's effect world. Asked before anything
    // is paid, so a pet short of Mana costs its owner no Essence. Nothing (free, as before) when the pet's
    // sheet cannot be built; a price on a stat the export names `?` (Brace, Guard_Toggle: stat 0) is not
    // a pool the pet keeps. #1230: the kit never spent the pet's Mana, so its bar never moved.
    const auto mana = [&]() -> std::optional<float> {
        auto use = pet_effect_use(pet.actor.ObjectId, false);
        if (!use) return std::nullopt;
        std::vector<uint64_t> shown;
        if (pet.summon_item) shown.push_back(pet.effect_id);
        if (const auto* summon = pet.marker_item ? effect_records().find_by_id(pet.effect_id) : nullptr)
            if (const auto* marker = effect_records().find(aoc::world::pet_marker_name(summon->name)))
                shown.push_back(marker->id);
        use->caster_press_effects = &shown;
        use->target_is_instigator = false;
        const auto now = std::chrono::steady_clock::now();
        const auto record_cost = aoc::abilities::select_cost(
            *definition,
            [&](const std::string& expression, const std::string& what) {
                return effects().number_of(expression, pet.actor.ObjectId, now, what, &*use);
            },
            {});
        if (!record_cost.quote) {
            spdlog::info("[Pet] {}'s Mana cost on {} could not be read; it is used free", definition->name, pet.name);
            return std::nullopt;
        }
        float due = 0;
        for (const auto& line : record_cost.quote->stats)
            if (line.stat_id == aoc::world::kManaStat) due += line.amount;
        return due;
    }();
    if (mana && *mana > pet.pools.mana) {
        spdlog::info("[Pet] {} refused: {} has {:.0f} Mana, needs {:.0f}", definition->name, pet.name, pet.pools.mana,
                     *mana);
        return false;
    }
    if (price > 0 || gate > 0) {
        if (const auto owner = character_states_.snapshot(client_key)) {
            const auto actor = character_actor(client_key);
            const auto [low, high] = effects().stat_bounds("Summoner_Essence", actor, std::chrono::steady_clock::now());
            const float have = character_states_.move_effect_stat(owner->identity.id, "Summoner_Essence", 0.0f, low, high);
            if (have < gate) {
                spdlog::info("[Pet] {} refused: {} has {:.0f} Summoner_Essence, needs {:.0f}", definition->name,
                             owner->identity.name, have, gate);
                return false;
            }
            const float left = character_states_.move_effect_stat(owner->identity.id, "Summoner_Essence", -price, low, high);
            spdlog::info("[Pet] {} costs {} {:.0f} Summoner_Essence ({:.0f} left)", definition->name, owner->identity.name,
                         price, left);
        }
    }
    if (mana && *mana > 0) {
        pet.pools.mana -= *mana;
        spdlog::info("[Pet] {} costs {} {:.0f} Mana ({:.0f} left)", definition->name, pet.name, *mana, pet.pools.mana);
        send_pet_pools(cs, client_key);
    }
    // Its cooldown starts with the use, read for the owner as a player's is
    // (`replicate_cooldown`): Taunt 10 s, Incapacitate 20 s, most 0.1 s.
    if (!definition->cooldown.empty())
        if (const auto owner = character_states_.snapshot(client_key)) {
            const double seconds = character_states_.evaluate_expression(owner->identity.id, definition->cooldown,
                                                                         "cooldown of " + definition->name);
            if (seconds > 0) pet.kit_ready[ability_id] = seconds_from_now(seconds);
        }
    // Its hits land from the pet (round 19: Stomp played its animation and did
    // nothing; round 23: only hit key 1's damage landed). Which ones fire is
    // world/pet_kit.h's: every own hit and projectile landing but the price,
    // those reached by recursion and the other stance's.
    std::vector<aoc::world::KitHit> hits;
    std::set<uint64_t> recursed;
    std::function<void(const aoc::abilities::EffectHit&, int)> reach = [&](const aoc::abilities::EffectHit& hit,
                                                                           int depth) {
        if (depth >= kRecursionDepthMax) return;
        for (const auto& link : hit.recursive)
            if (recursed.insert(link.hit_id).second)
                if (const auto* next = effect_records().hit_by_id(link.hit_id)) reach(*next, depth + 1);
    };
    const auto add = [&](int key, uint64_t id, bool projectile) {
        const auto* hit = effect_records().hit_by_id(id);
        if (!hit) return;
        hits.push_back({key, hit->name, id, projectile});
        reach(*hit, 0);
    };
    if (keys) {
        for (const auto& [key, id] : keys->hits) add(key, id, false);
        for (const auto& [key, projectile] : keys->projectiles)
            if (const auto* landed = ability_hits().projectile_hits(projectile))
                for (const auto id : *landed) add(key, id, true);
    }
    // The pet performs it: its own ability component plays the ability's
    // montage at what the owner has selected, as its basic swing does -- the
    // ranged stance's own montage for a ranged Hunter (`kit_stance_step`).
    const auto* full_timing = timing_catalog().find(definition->name);
    const int step = aoc::world::kit_stance_step(pet.ranged, aoc::world::kit_has_ranged_hits(hits),
                                                 full_timing ? full_timing->steps.size() : 0);
    std::optional<aoc::abilities::AbilityTiming> step_timing;
    if (full_timing && step > 0) step_timing = full_timing->for_step(step);
    const auto* timing = step_timing ? &*step_timing : full_timing;
    const auto foe = selected ? pet_foe_body(cs, client_key, selected) : std::nullopt;
    const auto* mob = foe ? &*foe : nullptr;
    // It turns to the mob before the kit's forward cone is read (land_pet_hit
    // sweeps from `pet.facing`), and only once the owner's Essence has paid
    // for the press: a refused one leaves the pet facing as it was.
    if (mob) face_pet_toward(cs, client_key, pet, mob->x, mob->y);
    const auto montage = cast_sections().montage(definition->name, step);
    play_pet_swing(cs, client_key, pet, mob, ability_id, montage);
    spdlog::info("[Pet] {} uses {} at {}{}{}", pet.name, definition->name, mob ? mob->id : std::string("its owner"),
                 montage.exportable() ? "" : " (no montage known)",
                 step > 0 && timing ? fmt::format(" (ranged stance: {})", timing->montage) : std::string());
    // What it puts on the pet itself (Guard_Toggle's guard, Brace's shield).
    put_pet_kit_effects(cs, client_key, pet, ability_id, definition->name);
    if (!keys) {
        return true;
    }
    auto fire = aoc::world::kit_hits_to_fire(hits, recursed, pet.ranged);
    if (ability_id == pet.attack_ability) fire = aoc::world::basic_attack_hits(fire, kPetAttackHitKey);
    const bool amplified = pet.amplify_item && std::chrono::steady_clock::now() < pet.amplified_until;
    // Each lands at its own moment in the montage the pet plays, not at the
    // press (round 24: Recreate healed before its cast was done).
    std::vector<aoc::world::KitMoment> at_hits, at_fires;
    if (timing) {
        for (const auto& one : timing->hits) at_hits.push_back({one.at, one.key});
        for (const auto& one : timing->fires) at_fires.push_back({one.at, one.key});
    }
    auto struck = std::make_shared<std::set<std::pair<uint64_t, uint64_t>>>();   // (hit, mob): once each
    // How far a shot has to fly: to the selected mob, from where the pet stands.
    const double gap = mob ? std::hypot(mob->x - pet.where[0], mob->y - pet.where[1], mob->z - pet.where[2]) : 0.0;
    for (const auto& one : fire) {
        // A projectile's landing is its launch plus its flight, as the basic shot's is (`pet_shot_seconds`): the
        // ranged Eviscerate's bolt leaves at 1.62 s and flew 15 m at 3500 cm/s, and its damage showed before the
        // bolt got there (Keith, Summoner full retest 1, 12:26:37: "the damage is desynced from the ability").
        const double seconds = aoc::world::kit_hit_seconds(at_hits, at_fires, one.key, one.projectile) +
                               (one.projectile && timing ? aoc::world::kit_flight_seconds(gap, timing->speed_of(one.key))
                                                         : 0.0);
        // A projectile's landing aims where its projectile's key aims.
        pet.pending_kit_hits.push_back({seconds_from_now(seconds), ability_id, one.id,
                                        ability_hits().targeting_of(ability_id, one.key), selected, amplified,
                                        struck});
        if (seconds > 0)
            spdlog::info("[Pet] {}'s {} lands {:.2f}s in, at its montage's hit", definition->name, one.name, seconds);
    }
    land_due_kit_hits(cs, client_key, pet);
    // The montage plays out before the pet's basic swing replaces it (round
    // 24: Essence Eruption showed no animation while the Mystic was fighting,
    // its next swing 1.8 s on or less taking the item straight back). To its
    // end, not to its gate: round 32's Mystic swung 0.03 s after Essence
    // Eruption's hit landed, which ended the montage before its _Explosion
    // played on the goblins ("no explosion on the npc").
    if (timing) {
        const double hold = std::max<double>(timing->gate(), timing->length);
        pet.swing_due = std::max(pet.swing_due, seconds_from_now(hold));
        spdlog::info("[Pet] {} plays {} out: its next swing waits {:.2f}s", pet.name, definition->name, hold);
        // And then the montage ends on the client, swing or no swing
        // (`kit_pose_holds`): a braced pet never swings again.
        if (!aoc::world::kit_pose_holds(definition->name)) {
            pet.kit_pose_ability = ability_id;
            pet.kit_pose_ends = seconds_from_now(hold);
        }
    }
    if (fire.empty()) spdlog::info("[Pet] {} lands no hit from {} (none in its data for this stance)", definition->name, pet.name);
    return true;
}

bool GameServer::kit_aims_at_mob(uint64_t ability_id) {
    const auto* keys = ability_hits().find(ability_id);
    if (!keys) return false;
    // One of its own hits lands on an enemy and its targeting names no
    // volume: a single mob, not everyone around the pet (Stomp_AOE).
    // Nor a hit that answers a blow (Brace_Redirect): Brace asked for a mob
    // and was refused with none selected (Keith, round 41: "nothing happened").
    const auto single_enemy = [&](int key, uint64_t id) {
        const auto* hit = effect_records().hit_by_id(id);
        if (!hit || aoc::world::is_owner_cost_hit(hit->name) || aoc::world::is_reactive_hit(hit->name)) return false;
        const std::string targeting = ability_hits().targeting_of(ability_id, key);
        if (aoc::world::kit_hit_aim(targeting, hit->targets) != aoc::world::KitAim::Enemy) return false;
        const auto* area = targeting.empty() ? nullptr : targeting_catalog().volumes_named(targeting);
        return !area || area->empty();
    };
    for (const auto& [key, id] : keys->hits)
        if (single_enemy(key, id)) return true;
    for (const auto& [key, projectile] : keys->projectiles)
        if (const auto* landed = ability_hits().projectile_hits(projectile))
            for (const auto id : *landed)
                if (single_enemy(key, id)) return true;
    return false;
}

bool GameServer::kit_leaps(uint64_t ability_id) {
    const auto* keys = ability_hits().find(ability_id);
    if (!keys) return false;
    for (const auto& [key, id] : keys->hits)
        if (aoc::world::kit_hit_leaps(ability_hits().targeting_of(ability_id, key))) return true;
    return false;
}

bool GameServer::pet_holds_ground(const ClientState::ActivePet& pet, bool rest_only) {
    return std::any_of(pet.kit_effects.begin(), pet.kit_effects.end(), [&](const auto& one) {
        const auto* record = effect_records().find_by_id(one.first);
        return record && (rest_only ? aoc::world::is_rest_effect(record->name) : aoc::world::holds_ground(record->name));
    });
}

void GameServer::release_pet_hold(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                  const char* order, bool rest_only) {
    for (auto standing = pet.kit_effects.begin(); standing != pet.kit_effects.end();) {
        const auto* record = effect_records().find_by_id(standing->first);
        const bool held = record && (rest_only ? aoc::world::is_rest_effect(record->name)
                                               : aoc::world::holds_ground(record->name));
        if (!held) { ++standing; continue; }
        uint32_t item = standing->second;
        end_pet_effect(cs, client_key, pet, record->name, item);
        pet.kit_effect_until.erase(standing->first);
        if (record->id == aoc::world::kGuardianBraceEffect) {
            pet.pools.temp_health = 0;
            pet.pools.temp_health_base = 0;
            send_pet_pools(cs, client_key);
        }
        standing = pet.kit_effects.erase(standing);
        end_pet_swing(cs, client_key, pet);
        spdlog::info("[Pet] {} drops {} for {}: its pose is over, it walks and fights again", pet.name, record->name,
                     order);
    }
}

void GameServer::run_queued_kit(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    if (!pet.queued_kit) return;
    const auto queued = *pet.queued_kit;
    const auto* definition = ability_catalog().find(queued.ability);
    const auto foe = pet_foe_body(cs, client_key, queued.target);
    const auto* mob = foe ? &*foe : nullptr;
    if (!definition || !mob || pet.orders.target != queued.target) {
        pet.queued_kit.reset();
        spdlog::info("[Pet] {} drops {}: its mob is gone or it was sent elsewhere", pet.name,
                     definition ? definition->name : std::string("a kit ability"));
        return;
    }
    const double reach = aoc::world::kit_reach_cm(kit_leaps(queued.ability), pet.ranged, kPetRangedCm, kPetHeelCm,
                                                  mob->body_radius_cm);
    const double dx = mob->x - pet.where[0], dy = mob->y - pet.where[1];
    if (dx * dx + dy * dy > reach * reach) {
        if (std::chrono::steady_clock::now() < queued.until) return;
        pet.queued_kit.reset();
        spdlog::info("[Pet] {} drops {}: it did not reach {} in time ({:.0f} cm off)", pet.name, definition->name,
                     mob->id, std::sqrt(dx * dx + dy * dy));
        // A Passive pet that ran for a skill it never used is done with that mob too.
        aoc::world::stop_after_commanded_skill(pet.orders);
        return;
    }
    pet.queued_kit.reset();
    // It stops where it stands; perform_pet_kit turns it, once the owner's Essence has paid for the press.
    send_pet_stopped(cs, client_key, pet);
    spdlog::info("[Pet] {} reached {}: it uses {}", pet.name, mob->id, definition->name);
    perform_pet_kit(cs, client_key, pet, *definition, queued.target);
    if (aoc::world::stop_after_commanded_skill(pet.orders)) pet.queued_kit.reset();
}

double GameServer::pet_ground_z(double x, double y, double z, double standing_cm) {
    // The navmesh's floor first, near where it is headed: a town's floor, a
    // slab, the ground (npc_navmesh.inl, `nav_floor_under`).
    if (const auto floor = nav_floor_under(x, y, z, standing_cm)) return *floor + standing_cm;
    const auto ground = terrain().ground(x, y);
    if (!aoc::world::on_landscape(z, ground, aoc::world::kPlayerStandingHeightCm))
        return aoc::world::floor_height_cm(z, standing_cm);
    return *ground + standing_cm;
}

void GameServer::land_due_kit_hits(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    if (pet.pending_kit_hits.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    // Taken off the list before any lands, so nothing a landing does can
    // move the list under the loop.
    std::vector<ClientState::ActivePet::PendingKitHit> due;
    auto& pending = pet.pending_kit_hits;
    for (auto it = pending.begin(); it != pending.end();) {
        if (it->due > now) { ++it; continue; }
        due.push_back(std::move(*it));
        it = pending.erase(it);
    }
    for (auto& one : due)
        if (const auto* hit = effect_records().hit_by_id(one.hit))
            land_pet_hit(cs, client_key, pet, one.ability, *hit, one.targeting, one.target,
                         {pet.where[0], pet.where[1], pet.where[2] - pet.standing_cm}, 0, one.amplified, *one.struck);
}

bool GameServer::apply_pet_stack_hit(const std::string& client_key, ClientState::ActivePet& pet, uint64_t ability,
                                     const aoc::abilities::EffectHit& hit) {
    // Route vessel passive stack hits (Fortitude, Savagery, Compassion, and their _Remove hits) through EffectEngine /
    // PetEffectWorld so stacking limits, removals, and Recharging Amplification cooldown reductions work (#754).
    const auto is_vessel_stack = [](const std::string& name) {
        return name.find("Fortitude") != std::string::npos
            || name.find("Savagery") != std::string::npos
            || name.find("Compassion") != std::string::npos;
    };
    bool matches = is_vessel_stack(hit.name);
    for (const auto& applied : hit.effects) matches = matches || is_vessel_stack(applied.effect);
    for (const auto& removed : hit.removes) matches = matches || is_vessel_stack(removed);
    if (!matches) return false;
    auto use = pet_effect_use(pet.actor.ObjectId);
    if (!use) return false;
    use->owner_key = client_key;
    aoc::net::EffectEngine::Chain chain;
    chain.use = &*use;
    const auto now = aoc::world::EffectClock::now();
    effects().apply_hit(client_key, hit.name, pet.actor.ObjectId, now, ability, chain);
    return true;
}

void GameServer::fire_pet_owner_hits(ClientState::ActivePet& pet, uint64_t ability, const aoc::abilities::EffectHit& hit,
                                     uint64_t victim, int32_t damage, std::optional<uint8_t> hit_flags) {
    aoc::world::ReactionEvent event;
    event.source_type = aoc::protocol::emit::AbilityComponentCodec::kAbilityTypeId;
    event.source_record = ability;
    event.hit_record = hit.id;
    event.hit_name = hit.name;
    event.tags = hit.tags;
    event.stat_mods = {{aoc::world::kHealthStat, -static_cast<float>(damage)}};
    event.effective_stat_mods = event.stat_mods;
    event.hit_flags = hit_flags;
    const auto source = aoc::world::npc_owner_key(pet.actor.ObjectId);
    effects().owner_hits(source, pet.actor.ObjectId, event, {victim});
    effects().applying_hit_reactions(source, pet.actor.ObjectId, event, {victim});
}

void GameServer::land_pet_hit(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                              uint64_t ability, const aoc::abilities::EffectHit& hit, const std::string& targeting,
                              uint64_t target, std::array<double, 3> origin, int depth, bool amplified,
                              std::set<std::pair<uint64_t, uint64_t>>& struck) {
    if (depth >= kRecursionDepthMax) return;
    const auto label = ability_catalog().label(ability);
    const auto owner = character_states_.snapshot(client_key);
    const auto owner_actor = character_actor(client_key);
    const auto now = std::chrono::steady_clock::now();
    // What the pet carries, for a requirement it is asked (pet_kit.h).
    std::vector<uint64_t> carried{pet.effect_id};
    if (pet.marker_item)
        if (const auto* summon = effect_records().find_by_id(pet.effect_id))
            if (const auto* marker = effect_records().find(aoc::world::pet_marker_name(summon->name)))
                carried.push_back(marker->id);
    if (amplified) if (const auto* record = effect_records().find("Summoner_Amplify")) carried.push_back(record->id);
    if (pet.stance_item)
        if (const auto* record = effect_records().find(pet.ranged ? "Summoner_Pet_Hunter_Stance_Ranged"
                                                                  : "Summoner_Pet_Hunter_Stance_Melee"))
            carried.push_back(record->id);
    for (const auto& [effect, item] : pet.kit_effects) carried.push_back(effect);
    const auto pet_says = aoc::world::pet_instigator_requirement(hit.requirement, carried);
    if (pet_says && !*pet_says) {
        spdlog::info("[Pet] {}'s {} does not land: its requirement asks the pet for what it does not carry", label,
                     hit.name);
        return;
    }
    // Its Health magnitude: damage (DamageMod) or a heal (HealingMod), the
    // number its Base term carries.
    const aoc::abilities::EffectMagnitude* health = nullptr;
    for (const auto* magnitude : effect_records().moved_by(hit.name))
        if (magnitude->stat == "Health" && magnitude->scaled()) health = magnitude;
    const double coefficient = health ? aoc::world::leading_number(health->amount()).value_or(0.0) : 0.0;
    const auto fire_on = [&](const std::array<double, 3>& from, uint64_t struck_mob) {
        for (const auto& link : hit.recursive)
            if (const auto* next = effect_records().hit_by_id(link.hit_id))
                land_pet_hit(cs, client_key, pet, ability, *next, link.targeting, struck_mob, from, depth + 1,
                             amplified, struck);
    };
    switch (aoc::world::kit_hit_aim(targeting, hit.targets)) {
    case aoc::world::KitAim::Pet:
        // Vessel passive stack hits (Fortitude, Savagery, Compassion, *_Remove) live in PetEffectWorld via
        // apply_pet_stack_hit (#754); legacy kit effects (Guard, Brace) keep put_pet_kit_effect below.
        if (!apply_pet_stack_hit(client_key, pet, ability, hit)) {
            for (const auto& applied : hit.effects)
                if (!aoc::abilities::press_puts_on(ability_effect_catalog(), ability, applied.effect_id))
                    put_pet_kit_effect(cs, client_key, pet, label, applied.effect_id, false);
        }
        spdlog::info("[Pet] {}'s {} is on {} itself{}", label, hit.name, pet.name,
                     hit.recursive.empty() ? " (nothing more lands: the ability's own effect list puts its effects on)"
                                           : "");
        fire_on({pet.where[0], pet.where[1], pet.where[2] - pet.standing_cm}, target);
        return;
    case aoc::world::KitAim::Owner: {
        if (!owner) return;
        // The friendly player it lands on: the owner, or for a hit retail
        // aims through `General_SingleTarget` (Cleanse_Hit, Recreate) the
        // friendly player the owner has selected, so a cleanse reaches the
        // ally while `_OwnerCost` (Default_TargetPetOwner) still charges the
        // owner, once. With no friendly player selected it is the owner's.
        // With the pet itself or an allied summoner's pet selected, a friendly
        // hit (Recreate / Cleanse) lands on that pet (#1444, #1941).
        if (target != 0 && aoc::world::kit_hit_takes_selected_friend(targeting, hit.targets)) {
            if (const auto target_owner_key = pet_owner_of(target)) {
                auto* target_owner_cs = clients_.find(*target_owner_key);
                if (target_owner_cs && target_owner_cs->active_pet &&
                    target_owner_cs->active_pet->actor.ObjectId == target &&
                    target_owner_cs->active_pet->pools.health > 0.0) {
                    const bool is_own_pet = (target == pet.actor.ObjectId);
                    const bool target_permitted =
                        is_own_pet
                            ? ((hit.targets & aoc::world::affected_target::kSelf) != 0)
                            : (((hit.targets & (aoc::world::affected_target::kAlly | aoc::world::affected_target::kParty)) != 0) &&
                               ((pair_permissions(cs.char_id, target, false, {}, true).value_or(0) &
                                 aoc::world::combat_action::kHelp) != 0));
                    if (target_permitted) {
                        auto& target_pet = *target_owner_cs->active_pet;
                        if (!pet_says.value_or(hit.requirement.empty())) {
                            spdlog::info("[Pet] {}'s {} does not land on {}: its requirement {}", label, hit.name,
                                         target_pet.name, aoc::world::requirement_text(hit.requirement));
                            return;
                        }
                        if (health && health->heals() && coefficient > 0) {
                            const auto use = effects().use_of(*owner, 1.0f, false);
                            // The pet is not in the effect world: nothing of its own scales the heal.
                            if (const auto amount = effects().scaled_heal(coefficient, use, 0)) {
                                spdlog::info("[Pet] {} {} heals {} through {} ({:.2f} x HealingPower)", pet.name, label,
                                             target_pet.name, hit.name, coefficient);
                                const auto recs = pet_hit_records(ability, hit.id, health->id, false);
                                const double before_hp = target_pet.pools.health;
                                heal_pet(*target_owner_cs, *target_owner_key, target_pet, recs, *amount);
                                const double restored = std::max(0.0, target_pet.pools.health - before_hp);
                                if (!is_own_pet && restored > 0.0) {
                                    if (const auto cap = hit_target_primitive(client_key, target)) {
                                        const std::array<double, 3> at{target_pet.where[0], target_pet.where[1],
                                                                       target_pet.where[2]};
                                        send_hit_confirmation(cs, cs.addr, client_key, recs, *cap, at, restored,
                                                              restored, target_pet.name,
                                                              static_cast<int32_t>(std::lround(restored)));
                                    }
                                }
                            }
                        }
                        {
                            const aoc::net::EffectEngine::RequirementsFirst one_reading(effects());
                            land_effects(cs, cs.addr, client_key, owner, target, ability, hit.id, 1.0f, owner_actor,
                                         true);
                        }
                        fire_on(origin, target);
                        return;
                    }
                }
            }
        }
        // Area party heal/buff (e.g. Summoner_Pet_Mystic_Recreate_Amplified: applicable_targets == kParty
        // with a targeting volume around origin, #1444): deliver to every party member inside the volume.
        const auto* area = targeting.empty() ? nullptr : targeting_catalog().volumes_named(targeting);
        if (area && !area->empty() && (hit.targets & aoc::world::affected_target::kParty)) {
            struct PartyTarget { std::string key; ClientState* client; std::optional<aoc::world::CharacterSnapshot> state; uint64_t actor; };
            std::vector<PartyTarget> recipients;
            const auto add_if_inside = [&](const std::string& rkey, ClientState* rcs,
                                           std::optional<aoc::world::CharacterSnapshot> rstate, uint64_t ractor) {
                if (!rcs || !rcs->position_current || !rstate || rstate->dead) return;
                const auto& pos = *rcs->position_current;
                if (!aoc::abilities::inside_any_shape(*area, pos[0] - origin[0], pos[1] - origin[1], pet.facing,
                                                      aoc::world::kPlayerCapsuleRadiusCm, 1.0, false,
                                                      pos[2] - origin[2]))
                    return;
                if (!ability_hit_visible(cs, client_key, ability, targeting, ractor, pet.actor.ObjectId)) return;
                recipients.push_back({rkey, rcs, std::move(rstate), ractor});
            };
            add_if_inside(client_key, &cs, owner, owner_actor);
            for (const auto& player : zone_players()) {
                if (player.key == client_key || !shares_party(cs, client_key, player)) continue;
                auto* other_cs = clients_.find(player.key);
                if (!other_cs) continue;
                if (!(pair_permissions(cs.char_id, player.actor, false, {}, false).value_or(0) & aoc::world::combat_action::kHelp))
                    continue;
                add_if_inside(player.key, other_cs, character_states_.snapshot(player.key), player.actor);
            }
            for (const auto& rec : recipients) {
                bool passes = pet_says.value_or(true);
                if (!pet_says && !hit.requirement.empty()) {
                    const auto use = effects().use_of(*owner, 1.0f, rec.actor == owner_actor);
                    passes = requirement_result(hit.name, hit.requirement, rec.actor, now, &use).value_or(false);
                }
                if (!passes) continue;
                if (health && health->heals() && coefficient > 0) {
                    const auto use = effects().use_of(*owner, 1.0f, false);
                    if (const auto amount = effects().scaled_heal(coefficient, use, rec.actor)) {
                        const auto restored = effect_world_.restore(rec.actor, static_cast<float>(*amount));
                        spdlog::info("[Pet] {} {} party-heals {} for {:.0f} through {} ({:.2f} x HealingPower)",
                                     pet.name, label, rec.state->identity.name, restored, hit.name, coefficient);
                        const auto recs = pet_hit_records(ability, hit.id, health->id, false);
                        confirm_self_heal(*rec.client, rec.client->addr, rec.key, recs, restored);
                        if (rec.client != &cs && rec.client->position_current) {
                            const auto& at = *rec.client->position_current;
                            confirm_help_heal(cs, cs.addr, client_key, recs,
                                              {rec.key, rec.state->identity.id, rec.actor,
                                               static_cast<double>(at[0]), static_cast<double>(at[1])},
                                              restored);
                        }
                    }
                }
                {
                    const aoc::net::EffectEngine::RequirementsFirst one_reading(effects());
                    land_effects(cs, cs.addr, client_key, owner, rec.actor, ability, hit.id, 1.0f, owner_actor, true);
                }
                replicate_character_state(*rec.client, rec.client->addr, rec.key);
            }
            // Also heal party members' active pets (and own pet) inside the area volume (#1941).
            for (const auto& zp : zone_pets()) {
                const auto pet_owner = pet_owner_of(zp.actor);
                if (!pet_owner) continue;
                auto* other_owner_cs = clients_.find(*pet_owner);
                if (!other_owner_cs || !other_owner_cs->active_pet ||
                    other_owner_cs->active_pet->actor.ObjectId != zp.actor ||
                    other_owner_cs->active_pet->pools.health <= 0.0) {
                    continue;
                }
                const bool own = (*pet_owner == client_key);
                const ZonePlayer owner_zp{*pet_owner, other_owner_cs->char_id, zp.actor, zp.x, zp.y, zp.z};
                if (!own && !shares_party(cs, client_key, owner_zp)) continue;
                if (!own && !(pair_permissions(cs.char_id, zp.actor, false, {}, false).value_or(0) &
                              aoc::world::combat_action::kHelp))
                    continue;
                auto& target_pet = *other_owner_cs->active_pet;
                if (!aoc::abilities::inside_any_shape(*area, target_pet.where[0] - origin[0],
                                                      target_pet.where[1] - origin[1], pet.facing,
                                                      aoc::world::kPlayerCapsuleRadiusCm, 1.0, false,
                                                      target_pet.where[2] - origin[2])) {
                    continue;
                }
                if (!ability_hit_visible(cs, client_key, ability, targeting, zp.actor, pet.actor.ObjectId)) continue;
                if (!pet_says.value_or(hit.requirement.empty())) continue;
                if (health && health->heals() && coefficient > 0) {
                    const auto use = effects().use_of(*owner, 1.0f, false);
                    if (const auto amount = effects().scaled_heal(coefficient, use, 0)) {
                        const auto recs = pet_hit_records(ability, hit.id, health->id, false);
                        const double before_hp = target_pet.pools.health;
                        heal_pet(*other_owner_cs, *pet_owner, target_pet, recs, *amount);
                        const double restored = std::max(0.0, target_pet.pools.health - before_hp);
                        spdlog::info("[Pet] {} {} party-heals pet {} for {:.0f} through {} ({:.2f} x HealingPower)",
                                     pet.name, label, target_pet.name, restored, hit.name, coefficient);
                        if (!own && restored > 0.0) {
                            if (const auto cap = hit_target_primitive(client_key, zp.actor)) {
                                const std::array<double, 3> at{target_pet.where[0], target_pet.where[1],
                                                               target_pet.where[2]};
                                send_hit_confirmation(cs, cs.addr, client_key, recs, *cap, at, restored, restored,
                                                      target_pet.name, static_cast<int32_t>(std::lround(restored)));
                            }
                        }
                    }
                }
                {
                    const aoc::net::EffectEngine::RequirementsFirst one_reading(effects());
                    land_effects(cs, cs.addr, client_key, owner, zp.actor, ability, hit.id, 1.0f, owner_actor, true);
                }
            }
            fire_on(origin, target);
            return;
        }
        std::string whom_key = client_key;
        ClientState* whom_cs = &cs;
        auto whom = owner;
        auto whom_actor = owner_actor;
        const auto commanded_friend = target ? client_of_actor(target) : std::nullopt;
        if (aoc::world::kit_hit_takes_selected_friend(targeting, hit.targets))
            if (const auto picked = commanded_friend.value_or(selected_friend(cs)); !picked.empty() && picked != client_key)
                if (auto* other = clients_.find(picked))
                    if (const auto other_state = character_states_.snapshot(picked);
                        other_state && !other_state->dead
                        && (pair_permissions(cs.char_id, character_actor(picked), false, {}, true).value_or(0)
                            & aoc::world::combat_action::kHelp)) {
                        whom_key = picked;
                        whom_cs = other;
                        whom = other_state;
                        whom_actor = character_actor(picked);
                    }
        if (commanded_friend && *commanded_friend != whom_key
            && aoc::world::kit_hit_takes_selected_friend(targeting, hit.targets)) return;
        bool passes = pet_says.value_or(true);
        if (!pet_says && !hit.requirement.empty()) {
            const auto use = effects().use_of(*owner, 1.0f, true);
            passes = requirement_result(hit.name, hit.requirement, whom_actor, now, &use).value_or(false);
        }
        if (!passes) {
            spdlog::info("[Pet] {}'s {} does not land on {}: its requirement {}", label, hit.name,
                         whom->identity.name, aoc::world::requirement_text(hit.requirement));
            return;
        }
        if (health && health->heals() && coefficient > 0) {
            const auto use = effects().use_of(*owner, 1.0f, false);
            if (const auto amount = effects().scaled_heal(coefficient, use, whom_actor)) {
                const auto restored = effect_world_.restore(whom_actor, static_cast<float>(*amount));
                spdlog::info("[Pet] {} {} heals {} for {:.0f} through {} ({:.2f} x HealingPower)", pet.name, label,
                             whom->identity.name, restored, hit.name, coefficient);
                confirm_self_heal(*whom_cs, whom_cs->addr, whom_key, pet_hit_records(ability, hit.id, health->id, false),
                                  restored);
            }
        }
        // A cleanse (Summoner_Pet_Mystic_Cleanse_Hit: IsDebuff, max 1,
        // bRemoveAsDispel) is the hit's own removal, taken by the engine
        // below (`EffectEngine::visit_hit_removals`, which skips what is
        // not dispellable).
        // Its effects, removals and other stat moves (a shield's TempHealth)
        // through the engine; Health is left alone there (`move_stats`).
        {
            const aoc::net::EffectEngine::RequirementsFirst one_reading(effects());
            land_effects(cs, cs.addr, client_key, owner, whom_actor, ability, hit.id, 1.0f, owner_actor, true);
        }
        replicate_character_state(*whom_cs, whom_cs->addr, whom_key);
        if (whom_cs != &cs) replicate_character_state(cs, cs.addr, client_key);
        fire_on(origin, target);
        return;
    }
    case aoc::world::KitAim::Enemy:
        break;
    }
    // On enemies: everyone in the targeting record's volume around the
    // origin (Stomp's 750 cm sphere around the pet, Essence Eruption's 600 cm
    // around the struck mob), else the one the owner has selected.
    std::vector<uint64_t> victims;
    std::vector<aoc::world::NpcCombatant> player_victims;
    const auto* area = targeting.empty() ? nullptr : targeting_catalog().volumes_named(targeting);
    if (area && !area->empty()) {
        std::string spared;
        for (const auto& [actor, npc] : creatures_near_for(cs.char_id, origin[0], origin[1], aoc::abilities::bound_of(*area),
                                                                     config_.combat.body_radius_scale)) {
            if (!npc.attackable() || !npc.alive() || struck.count({hit.id, actor})) continue;
            const double body = npc.body_radius_cm * config_.combat.body_radius_scale;
            if (!std::any_of(area->begin(), area->end(), [&](const aoc::abilities::AbilityReach& shape) {
                    return shape.contains(npc.x - origin[0], npc.y - origin[1], pet.facing, body, 1.0, true, false,
                                          npc.floor_cm() - origin[2]);
                }))
                continue;
            // Respect targeting line_of_sight (e.g. Summoner_Pet_Guardian_Stomp_AOE pulling through floors, #1985).
            if (!ability_hit_visible(cs, client_key, ability, targeting, actor, pet.actor.ObjectId)) continue;
            // Only whom the hit is for: its `applicable_targets` (Essence
            // Eruption's _Hit 2, enemies) against what the owner may do to
            // the creature, as a player's own area cast asks it
            // (`player_may_harm`). Round 33: the eruption hit the bots and
            // the friendly NPCs beside the goblins.
            if (hit.targets &&
                !aoc::world::hit_is_for(hit.targets, 0, 0,
                                        aoc::world::selected_creature(player_permissions_toward(npc)))) {
                spared += fmt::format("{}{}", spared.empty() ? "" : ", ", npc.id);
                continue;
            }
            victims.push_back(actor);
        }
        for (const auto& body : hostile_players_in(client_key, origin[0], origin[1],
                                                   aoc::abilities::bound_of(*area), {},
                                                   /*direct_player_source=*/false)) {
            if (struck.count({hit.id, body.actor_guid})) continue;
            if (!aoc::abilities::inside_any_shape(*area, body.x - origin[0], body.y - origin[1], pet.facing,
                                                  body.body_radius_cm, 1.0, true, body.floor_cm() - origin[2]))
                continue;
            if (!ability_hit_visible(cs, client_key, ability, targeting, body.actor_guid, pet.actor.ObjectId)) continue;
            // What the owner may do to this player, by retail's pair rule (pair_permissions), as a player's own
            // area cast asks it.
            aoc::world::HitCandidate player_candidate;
            player_candidate.player = true;
            player_candidate.permissions = pair_permissions(cs.char_id, body.actor_guid, false, {}, false).value_or(0);
            if (hit.targets && !aoc::world::hit_is_for(hit.targets, 0, 0, player_candidate)) continue;
            player_victims.push_back(body);
        }
        spdlog::info("[Pet] {}'s {} reaches {} mob(s) in {}{}", label, hit.name, victims.size(), targeting,
                     spared.empty() ? std::string() : " (spares " + spared + ": not whom it is for)");
    } else if (const auto foe = target ? pet_foe_body(cs, client_key, target) : std::nullopt) {
        // The creature, or a player foe's stand-in (`pet_pvp`): the pet leaps at either alike.
        const auto* mob = &*foe;
        // The pet put down at (x, y) on the ground, facing the mob, its brain re-seated there.
        const auto jump_to = [&](double x, double y) {
            pet.where = {x, y, pet_ground_z(x, y, mob->z, pet.standing_cm)};
            pet.facing = aoc::world::yaw_toward(x, y, mob->x, mob->y);
            pet.brain.emplace(aoc::world::NpcPoint{pet.where[0], pet.where[1], pet.where[2]}, pet.facing,
                              pet_brain_config());
            if (!send_on_mount_channel(cs, client_key, pet.channel,
                                       aoc::net::NpcEmitter::movement_update(pet.where[0], pet.where[1], pet.where[2],
                                                                             pet.facing, 0, 0, 0, false,
                                                                             cs.movement_stamp(), 0)))
                spdlog::warn("[Pet] {} could not be moved", pet.name);
            pet.run_sent = false;
        };
        // A melee hit that may land from 50 m is a leap: the pet closes first.
        if (aoc::world::kit_hit_leaps(targeting)) {
            const double dx = mob->x - pet.where[0], dy = mob->y - pet.where[1];
            const double gap = std::sqrt(dx * dx + dy * dy);
            const double keep = gap > aoc::world::kPetLeapShortCm ? (gap - aoc::world::kPetLeapShortCm) / gap : 0.0;
            jump_to(pet.where[0] + dx * keep, pet.where[1] + dy * keep);
            spdlog::info("[Pet] {} leaps {:.0f} cm to {} ({})", pet.name, gap * keep, mob->id, hit.name);
        }
        // The ranged Lunge's Disengage jumps the other way (Keith, Summoner full retest 1: "lunge is supposed to
        // make it jump backwards at range, it doesnt").
        if (aoc::world::kit_hit_disengages(hit.name)) {
            const auto to = aoc::world::disengage_point(pet.where[0], pet.where[1], mob->x, mob->y, pet.facing,
                                                        aoc::world::kPetDisengageCm);
            jump_to(to[0], to[1]);
            spdlog::info("[Pet] {} jumps back {:.0f} cm from {} ({})", pet.name, aoc::world::kPetDisengageCm, mob->id,
                         hit.name);
        }
        if (npc_combat().find(target)) victims.push_back(target);
        else player_victims.push_back(*foe);
    } else if (auto selected = hostile_selected_player(cs, client_key, ability)) {
        if (auto body = player_stand_in(*selected)) player_victims.push_back(std::move(*body));
    }
    if (victims.empty() && player_victims.empty()) {
        spdlog::info("[Pet] {}'s {} lands on no one: no live mob {}", label, hit.name,
                     area && !area->empty() ? "in its area" : "selected");
        return;
    }
    const auto* attack_row = pet.attack_ability ? pet_attack_row(pet.attack_ability) : nullptr;
    const auto taunt_effects = pet_effects_.held_effects(pet.actor.ObjectId);
    aoc::world::EffectUse taunt_source;
    taunt_source.caster_effects = &taunt_effects;
    for (const auto victim : victims) {
        const auto* mob = npc_combat().find(victim);
        if (!mob) continue;
        // The hit's own requirement, asked of this victim with the owner as
        // instigator, as a player's recursion asks it (`recursion_allows`):
        // Eviscerate_AOE spares the selected mob, Essence Eruption's shield
        // and weaken checks want the owner's passive.
        if (!pet_says && !hit.requirement.empty() && owner) {
            auto use = effects().use_of(*owner, 1.0f, false);
            // `GetActiveTarget(GetInstigator(), Harm)` is the mob the press was aimed at, which the hit chain
            // carries down as `target` (#1699: refused, Eviscerate_AOE spared every mob and Eviscerate struck
            // one). Not `pet.orders.target`, read when the hit lands: a Sic, Follow or an assist between the press
            // and the montage's hit moves that, and the area then spared the new target and struck the first
            // mob twice (#1732).
            use.target_is_harm_target = victim == target;
            if (!requirement_result(hit.name, hit.requirement, victim, now, &use).value_or(false)) {
                spdlog::info("[Pet] {}'s {} does not land on {}: its requirement {}", label, hit.name, mob->id,
                             aoc::world::requirement_text(hit.requirement));
                continue;
            }
        }
        struck.insert({hit.id, victim});
        bool killed = false;
        bool blamed = false;
        if (health && health->damages() && coefficient > 0) {
            if (!player_may_harm(cs, *mob)) continue;
            const auto factor = instigator_hit_mod_multiplier(taunt_source, pet.actor.ObjectId, victim);
            if (!factor) continue;
            // Its own coefficient over the pet's sheet, as the swing is; the
            // flat swing scaled by the data's ratio only when there is no sheet.
            const auto priced = pet_blow_on_npc(pet, coefficient * *factor, hit.id, *mob, ability);
            if (priced && priced->unread) continue;
            if (priced && priced->roll.miss) {
                confirm_hit(cs, cs.addr, client_key, victim, pet_hit_records(ability, hit.id, health->id, true),
                            0, aoc::protocol::emit::kHitMiss);
                continue;
            }
            const auto damage = priced ? aoc::world::pet_priced_damage(priced->amount)
                                       : aoc::world::pet_kit_damage(kPetSwingDamage, coefficient * *factor,
                                                                    attack_row ? attack_row->base : 0.0, amplified);
            const auto strike = npc_combat().strike(victim, damage);
            if (strike.hit) {
                // On the pet's own line of the creature's hate map, not the
                // owner's (world/pet_hate.h; round 24: what the pet hit came
                // for the Summoner).
                blame(victim, aoc::world::pet_hate_key(client_key), strike.damage, hit.id);
                blamed = true;
                spdlog::info("[Pet] {} {} hits {} for {} ({} left) through {}", pet.name, label, victim,
                             strike.damage, strike.remaining, hit.name);
                replicate_npc_health(cs, cs.addr, client_key, victim);
                wagon_struck(victim);   // a wagon's Health goes to CaravanService (caravans.inl)
                pet_hit_essence(client_key, pet, amplified, ability == pet.attack_ability, label);
                const auto hit_flags = priced ? std::optional<uint8_t>(aoc::abilities::npc_hit_flags(priced->roll, strike.killed)) : std::nullopt;
                confirm_hit(cs, cs.addr, client_key, victim, pet_hit_records(ability, hit.id, health->id, false),
                            strike.damage, hit_flags.value_or(0));
                fire_pet_owner_hits(pet, ability, hit, victim, strike.damage, hit_flags);
                killed = strike.killed;
                if (killed) {
                    spdlog::info("[Pet] {} killed {}", pet.name, victim);
                    pet_kills(cs, client_key, victim, strike);
                    aoc::world::pet_target_lost(pet.orders, victim);
                }
            }
        } else if (const auto* keys = ability_hits().find(ability);
                   keys && aoc::world::kit_hit_is_keyed(keys->hits, hit.id)) {
            // A hit with no blow of its own still lands where the client can
            // see it: Essence Eruption's _Apply is hit key 1, which its
            // _Explosion FX hangs off (ability-hits.json `fx` key 1), and
            // only the recursive _Hit was ever confirmed (round 32: "no
            // explosion on the npc"). Retail's shape for a hit that moves no
            // stat: the hit record and no stat mod.
            confirm_hit(cs, cs.addr, client_key, victim, pet_hit_records(ability, hit.id, 0, true), 0);
            spdlog::info("[Pet] {}'s {} confirmed on {} (no blow of its own: the landing its FX keys on)", label,
                         hit.name, mob->id);
        } else {
            // One reached by recursion names no key, so no FX of the
            // ability's hangs off it: round 34 confirmed _Weaken and
            // _ShieldAllies_Check (whose own recursion is the allies'
            // shield) bare on the goblins, and the eruption looked "like a
            // heal animation" there (Keith). Its effects still land below;
            // Weakened shows as the effect it is.
            spdlog::info("[Pet] {}'s {} lands on {} unconfirmed (reached by recursion: no FX key of its own)",
                         label, hit.name, mob->id);
        }
        // A no-damage Taunt still binds its authored ThreatBase on the pet's
        // own sheet. The same route applies multipliers to its damaging hits.
        if (!blamed && !killed) blame(victim, aoc::world::pet_hate_key(client_key), 0, hit.id);
        // Its effects (Incapacitate, Snared, Demoralized, Volatile ...) by the
        // engine that lands a player's, the owner as their instigator.
        if (!killed && (!hit.effects.empty() || !hit.removes.empty())) {
            // Either/or applications read the mob as it stood (Taunt puts on
            // Demoralized, or Humiliated on one already Demoralized, never
            // both), and a taunt among them pulls the mob onto the pet.
            const aoc::net::EffectEngine::RequirementsFirst one_reading(effects());
            taunt_hate_key_ = aoc::world::pet_hate_key(client_key);
            land_effects(cs, cs.addr, client_key, owner, victim, ability, hit.id, 1.0f, 0, true);
            taunt_hate_key_.clear();
            spdlog::info("[Pet] {}'s {} lands its effects on {}", label, hit.name, victim);
        }
        fire_on({mob->x, mob->y, mob->floor_cm()}, victim);
    }
    // A pet blow on a hostile player. Shock is an OwnerIsHit reaction on the
    // victim; `land_on_player` is the road that fires it and consumes a stack,
    // the same one an aimed hit uses. The creature loop above never sees them.
    for (const auto& body : player_victims) {
        if (struck.count({hit.id, body.actor_guid})) continue;
        auto* victim = clients_.find(body.id);
        const auto before = character_states_.snapshot(body.id);
        if (!victim || !before || before->dead) continue;
        if (victim->invulnerable) {   // `!god on`: no blow, no number, no effects (#928)
            spdlog::info("[Pet] {} {} on {} dropped under !god", pet.name, label, body.id);
            continue;
        }
        if (!pet_says && !hit.requirement.empty() && owner) {
            auto use = effects().use_of(*owner, 1.0f, false);
            use.target_is_harm_target = body.actor_guid == target;
            if (!requirement_result(hit.name, hit.requirement, body.actor_guid, now, &use).value_or(false)) continue;
        }
        struck.insert({hit.id, body.actor_guid});
        const auto at = victim->position_current ? *victim->position_current
                                                 : std::array<double, 3>{body.x, body.y, body.z};
        int32_t damage = 0;
        if (health && health->damages() && coefficient > 0 && owner) {
            const auto factor = instigator_hit_mod_multiplier(taunt_source, pet.actor.ObjectId, body.actor_guid);
            if (!factor) continue;
            // Its own coefficient over the pet's sheet against the player's (`pet_pvp`), as on a creature; the
            // flat kit number with the switch off, as before, or with no sheet.
            const ZonePlayer struck_player{body.id, victim->char_id, body.actor_guid, at[0], at[1], at[2]};
            const auto priced = aoc::live_rates::pet_pvp_on()
                ? pet_blow_on_player(pet, coefficient * *factor, hit.id, struck_player, *before, ability) : std::nullopt;
            if (priced && priced->unread) continue;
            if (priced && priced->roll.miss) {
                confirm_hit(cs, cs.addr, client_key, body.actor_guid, pet_hit_records(ability, hit.id, health->id, true),
                            0, aoc::protocol::emit::kHitMiss);
                continue;
            }
            damage = priced ? aoc::world::pet_priced_damage(priced->amount)
                            : aoc::world::pet_kit_damage(kPetSwingDamage, coefficient * *factor,
                                                         attack_row ? attack_row->base : 0.0, amplified);
            if (damage > 0) {
                aoc::world::ReactionEvent event;
                event.stat_mods = {{aoc::world::kHealthStat, -static_cast<float>(damage)}};
                const uint8_t flags = priced ? aoc::abilities::npc_hit_flags(priced->roll, false) : 0;
                if (priced) event.hit_flags = flags;
                const auto records = pet_hit_records(ability, hit.id, health->id, false);
                // A pet's blow is priced above, never by the native formula: its owner's Corruption dampens it.
                const double landed = damage * corruption_dampening_of(cs.char_id, victim->char_id);
                land_on_player(*victim, body.id, body.actor_guid, *before, landed, records,
                               event, owner_actor, owner->identity.name, hit.name, at, &client_key);
                pet_hit_essence(client_key, pet, amplified, ability == pet.attack_ability, label);
                confirm_hit(cs, cs.addr, client_key, body.actor_guid, records, damage, flags);
                spdlog::info("[Pet] {} {} hits {} for {} through {}", pet.name, label, body.id, damage, hit.name);
            }
        }
        if (!hit.effects.empty() || !hit.removes.empty()) {
            const aoc::net::EffectEngine::RequirementsFirst one_reading(effects());
            land_effects(cs, cs.addr, client_key, owner, body.actor_guid, ability, hit.id, 1.0f, 0, true,
                         false, {}, {}, true, nullptr, std::nullopt, false, area == nullptr);
        }
        fire_on({at[0], at[1], at[2] - aoc::world::kPlayerStandingHeightCm}, body.actor_guid);
    }
}

std::optional<GameServer::NpcBlow> GameServer::pet_blow_on_npc(const ClientState::ActivePet& pet, double coefficient,
                uint64_t damage_hit, const aoc::world::NpcCombatant& victim, uint64_t ability) {
    return pet_blow(pet, damage_hit, victim.actor_guid, ability, victim.id,
                    [&](const NpcAttackerSheet& sheet, int32_t level) {
                        return sheet_blow_on_npc(sheet, level, coefficient, damage_hit, victim, false);
                    });
}

std::optional<GameServer::NpcBlow> GameServer::pet_blow_on_player(const ClientState::ActivePet& pet, double coefficient,
                uint64_t damage_hit, const ZonePlayer& victim, const aoc::world::CharacterSnapshot& state, uint64_t ability) {
    return pet_blow(pet, damage_hit, victim.actor, ability, victim.key,
                    [&](const NpcAttackerSheet& sheet, int32_t level) {
                        return sheet_blow_on_player(sheet, level, coefficient, damage_hit, state);
                    });
}

GameServer::NpcBlow GameServer::sheet_blow_on_player(const NpcAttackerSheet& sheet, int32_t level, double coefficient,
                                                     uint64_t damage_hit, const aoc::world::CharacterSnapshot& target) {
    namespace ab = aoc::abilities;
    NpcBlow blow;
    ensure_stat_design();
    if (!stat_design_) return blow;
    // `npc_blow`'s pricing of a creature's blow on a player, the creature's sheet replaced by the pet's.
    const auto& rule = creature_ai().damage;
    if (rule.school_by_element) {
        const auto* hit = effect_records().hit_by_id(damage_hit);
        static const std::vector<std::string> kNoTags;
        blow.school = ab::npc_hit_school(hit ? hit->tags : kNoTags, sheet.physical.power, sheet.magical.power);
    } else {
        const auto larger = sheet.magical.power >= sheet.physical.power ? ab::NpcSchool::Magical : ab::NpcSchool::Physical;
        blow.school.power = blow.school.defence = larger;
    }
    auto& in = blow.inputs;
    in.coefficient = coefficient;
    in.attacker = blow.school.power == ab::NpcSchool::Magical ? sheet.magical : sheet.physical;
    in.target = ab::npc_target_stats(
        [&](std::string_view name) -> std::optional<double> {
            const auto id = stat_id_named(name);
            const auto it = std::find_if(target.sheet_stats.begin(), target.sheet_stats.end(),
                                         [&](const auto& value) { return value.stat_id == id; });
            if (!id || it == target.sheet_stats.end()) return std::nullopt;
            return static_cast<double>(it->value);
        },
        blow.school.defence);
    if (in.attacker.penetration < 1.0)
        in.target.mitigation = ab::DamageMath::contested_mitigation(
            stat_design_.get(), in.target.mitigation, std::clamp(in.attacker.penetration, 0.001, 1.0));
    // `npc_damage_factor`'s penalty, the pet's level over the player's.
    if (const auto* curve = stat_design_->curve(kNpcLevelPenaltyDmgCurve)) {
        const auto value = curve->evaluate(static_cast<float>(std::max(0, level - static_cast<int32_t>(target.identity.level))));
        in.level_penalty = value > 0 ? value : 1.0;
    }
    in.multipliers = rule.power_mult;
    blow.magical = blow.school.defence == ab::NpcSchool::Magical;
    if (!(in.attacker.power > 0)) return blow;
    blow.amount = ab::npc_blow(in);
    return blow;
}

std::optional<GameServer::NpcBlow> GameServer::pet_blow(const ClientState::ActivePet& pet, uint64_t damage_hit,
                uint64_t victim_actor, uint64_t ability, const std::string& victim_name,
                const std::function<NpcBlow(const NpcAttackerSheet&, int32_t)>& price) {
    const auto use = pet_effect_use(pet.actor.ObjectId);
    if (!use || !use->caster_stat) return std::nullopt;
    const aoc::abilities::NpcStatRead read = [&](std::string_view name) -> std::optional<double> {
        const auto id = stat_id_named(name);
        const auto value = id ? use->caster_stat(id) : std::nullopt;
        return value ? std::optional<double>(*value) : std::nullopt;
    };
    NpcAttackerSheet sheet;
    sheet.physical = aoc::abilities::npc_attacker_stats(read, aoc::abilities::NpcSchool::Physical);
    sheet.magical = aoc::abilities::npc_attacker_stats(read, aoc::abilities::NpcSchool::Magical);
    auto blow = price(sheet, use->caster_level);
    if (!(blow.inputs.attacker.power > 0)) return std::nullopt;
    const auto* hit = effect_records().hit_by_id(damage_hit);
    if (!hit) { blow.unread = true; return blow; }
    aoc::world::ReactionEvent event;
    event.hit_record = hit->id; event.hit_name = hit->name; event.tags = hit->tags;
    event.source_record = ability;
    event.source_type = aoc::abilities::kAbilityRecordType;
    const auto now = std::chrono::steady_clock::now();
    const auto miss = effects().hit_roll(*hit, victim_actor, *use, event, false, now);
    if (!miss) { blow.unread = true; return blow; }
    blow.inputs.miss = blow.roll.miss = *miss;
    double critical_multiplier = 1;
    if (!*miss) {
        const auto block = effects().hit_roll(*hit, victim_actor, *use, event, true, now);
        if (!block) { blow.unread = true; return blow; }
        const auto critical = effects().native_damage_critical(*hit, victim_actor, *use, now, {},
                                                              event.source_record, event.source_type);
        blow.inputs.block = blow.roll.block = *block;
        blow.roll.crit = (critical.flags & aoc::protocol::emit::kHitCrit) != 0;
        critical_multiplier = critical.multiplier;
    }
    // Native critical pricing already includes the recipient's critical mitigation.
    blow.amount = aoc::abilities::npc_blow(blow.inputs) * critical_multiplier;
    blow.inputs.crit = blow.roll.crit;
    spdlog::debug("[Pet] {}'s blow on {}: {:.3f} x {}Power {:.3f} x NPCLvPenalty {:.3f} x {} mitigation {:.5f} = {:.3f}",
                  pet.name, victim_name, blow.inputs.coefficient, aoc::abilities::school_name(blow.school.power),
                  blow.inputs.attacker.power, blow.inputs.level_penalty,
                  aoc::abilities::school_name(blow.school.defence), blow.inputs.target.mitigation, blow.amount);
    return blow;
}

const aoc::abilities::HitRow* GameServer::pet_attack_row(uint64_t attack) {
    if (const auto* own = damage_catalog().own_landing(attack, kPetAttackHitKey); own && own->damages()) return own;
    if (const auto* own = damage_catalog().own_landing(attack, 1); own && own->damages()) return own;
    return damage_catalog().projectile_landing(attack, 1);
}

void GameServer::put_pet_kit_effect(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                    const std::string& ability_name, uint64_t effect_id, bool toggle) {
    const auto* record = effect_records().find_by_id(effect_id);
    if (!record) return;
    auto standing = pet.kit_effects.find(effect_id);
    if (toggle && standing != pet.kit_effects.end()) {
        uint32_t item = standing->second;
        end_pet_effect(cs, client_key, pet, record->name, item);
        pet.kit_effects.erase(effect_id);
        pet.kit_effect_until.erase(effect_id);
        if (record->id == aoc::world::kGuardianBraceEffect) {
            pet.pools.temp_health = 0.0f;
            pet.pools.temp_health_base = 0.0f;
            send_pet_pools(cs, client_key);
        }
        spdlog::info("[Pet] {} toggles {} off {}", ability_name, record->name, pet.name);
        return;
    }
    uint32_t item = standing != pet.kit_effects.end() ? standing->second
                                                      : kPetKitEffectItem + static_cast<uint32_t>(pet.kit_effects.size());
    const double seconds = record->infinite_duration ? 0.0 : record_seconds(record, 0.0);
    if (record->id == aoc::world::kGuardianBraceEffect) {
        // ability-effects.json:11576, Brace_TempHealth = MaxHealth * 0.3.
        pet.pools.temp_health = pet.pools.max_health * 0.30f;
        pet.pools.temp_health_base = pet.pools.temp_health;
        send_pet_pools(cs, client_key);
    }
    pet.kit_effects[effect_id] = item;
    if (seconds > 0) pet.kit_effect_until[effect_id] = seconds_from_now(seconds);
    else pet.kit_effect_until.erase(effect_id);
    if (record->id == aoc::world::kGuardianBraceEffect) {
        // Retail guardian_brace.pcap: packets163->308 and625->772 remove
        // BOTH the infinite-duration effect and shield after2.470/2.472s.
        // The authored montage ends at2.5314 (ability-gates.json), so keep
        // its FLT_MAX wire duration and explicitly remove it when that act ends.
        if (const auto* timing = timing_catalog().find(ability_name); timing && timing->gate() > 0)
            pet.kit_effect_until[effect_id] = seconds_from_now(timing->gate());
    }
    if (const auto* ability = ability_catalog().find_by_name(ability_name))
        start_pet_effect_clock(pet, effect_id, ability->id);
    if (show_pet_effect(cs, client_key, pet, record->name, item, seconds))
        spdlog::info("[Pet] {} puts {} on {} ({}, entry {})", ability_name, record->name, pet.name,
                     seconds > 0 ? fmt::format("{:.0f}s", seconds) : std::string("endless"), item);
    if (record->name == kPhaseOutEffect && seconds > 0)
        phase_out_returns_pet(cs, client_key, pet, pet.kit_effect_until[effect_id]);
}

void GameServer::put_pet_kit_effects(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                     uint64_t ability_id, const std::string& ability_name) {
    const auto* listed = ability_effect_catalog().find(ability_id);
    if (!listed) return;
    const bool toggle = aoc::world::is_toggle_ability(ability_name);
    for (const auto& effect : listed->effects)
        put_pet_kit_effect(cs, client_key, pet, ability_name, effect.id, toggle);
}

void GameServer::show_pet_stance(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    const auto* summon = effect_records().find_by_id(pet.effect_id);
    if (!summon || summon->name != "Summoner_Pet_Hunter") return;
    // Summoner_Pet_Hunter_StanceSwap_PetHit removes the one and applies the
    // other (both OverrideAlways, endless): the old entry ends, the new goes on.
    const std::string was = pet.ranged ? "Summoner_Pet_Hunter_Stance_Melee" : "Summoner_Pet_Hunter_Stance_Ranged";
    const std::string now = pet.ranged ? "Summoner_Pet_Hunter_Stance_Ranged" : "Summoner_Pet_Hunter_Stance_Melee";
    // Ended only when the stance changed: the 1.5 s resend used to end and
    // re-add the same entry every time (round 24 log, "Stance_Ranged ended"
    // with the pet in melee stance all along).
    if (pet.stance_item && pet.stance_shown_ranged != pet.ranged)
        end_pet_effect(cs, client_key, pet, was, pet.stance_item);
    pet.stance_item = kPetStanceItem;
    pet.stance_shown_ranged = pet.ranged;
    if (show_pet_effect(cs, client_key, pet, now, pet.stance_item, 0))
        spdlog::info("[Pet] stance effect shown on the pet: {} on {} (entry {})", now, pet.name, pet.stance_item);
    show_owner_stance_ref(cs, client_key, pet);
}

void GameServer::show_owner_stance_ref(ClientState&, const std::string& client_key, ClientState::ActivePet& pet) {
    const auto* summon = effect_records().find_by_id(pet.effect_id);
    if (!summon || summon->name != "Summoner_Pet_Hunter") return;
    const auto actor = character_actor(client_key);
    const auto* wanted = effect_records().find(pet.ranged ? "Summoner_Pet_Hunter_SummonerStanceRef_Ranged"
                                                          : "Summoner_Pet_Hunter_SummonerStanceRef_Melee");
    const auto* other = effect_records().find(pet.ranged ? "Summoner_Pet_Hunter_SummonerStanceRef_Melee"
                                                         : "Summoner_Pet_Hunter_SummonerStanceRef_Ranged");
    if (!actor || !wanted || !other) return;
    const auto now = std::chrono::steady_clock::now();
    // StanceSwap_OwnerHit takes the one off and puts the other on; the
    // engine neither shows nor hides a hidden record, so both are told here.
    if (const auto old = effects().standing_effect(actor, other->id)) {
        effects().take_off(actor, *old, now);
        hide_character_effect(actor, *old);
    }
    if (!effects().holds(actor, wanted->id)) effects().put_on_caster(client_key, actor, 0, wanted->id, "", now);
    // Round 33: the client asks `GetEffectCount(GetOwner(), <StanceRef_Ranged>) >= 1`
    // (AOC.log 00:45:08) of a record the export does not carry, while the
    // Summoner held StanceRef_Melee on the server only, and every Hunter kit
    // button stayed grey; the Guardian's and the Mystic's kits, which have no
    // stance, lit.
    if (const auto standing = effects().standing_effect(actor, wanted->id)) {
        show_character_effect(actor, *standing, 0);
        spdlog::info("[Pet] owner's stance shown: {} on {} for {} (hidden record, entry {})", wanted->name,
                     client_key, pet.name, standing->item);
    } else {
        spdlog::warn("[Pet] {} could not be put on {}", wanted->name, client_key);
    }
}

void GameServer::pet_assists(const std::string& client_key, uint64_t victim) {
    auto* client = clients_.find(client_key);
    if (!client || !client->active_pet || !victim) return;
    auto& pet = *client->active_pet;
    const auto foe = pet_foe_body(*client, client_key, victim);
    if (!foe) return;
    const auto* fight = npc_aggro_.find(victim);
    if (!aoc::world::pet_assist(pet.orders, victim,
                              fight ? fight->began : std::chrono::steady_clock::time_point{})) return;
    spdlog::info("[Pet] {} assists {} against {}", pet.name, client_key, foe->id);
}

void GameServer::pet_hit_essence(const std::string& client_key, const ClientState::ActivePet& pet, bool amplified,
                                 bool basic_attack, const std::string& with) {
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    if (!basic_attack) {
        spdlog::info("[Pet] {}'s {} gives {} no Summoner_Essence: a kit hit, not its basic attack", pet.name, with,
                     state->identity.name);
        return;
    }
    // The owner's half of the magnitude, in the owner's own context: the
    // record asks GetCreatureOwner(GetInstigator()), the pet's owner.
    float inspiration = 0.0f;
    if (const auto* mag = effect_records().magnitude("Summoner_EssenceGen_Pet_1")) {
        const auto start = mag->value.find("SelectInt(");
        const auto end = start != std::string::npos ? mag->value.find(';', start) : std::string::npos;
        if (start != std::string::npos && end != std::string::npos) {
            std::string expr = mag->value.substr(start, end - start);
            constexpr std::string_view kOwnerCall = "GetCreatureOwner(GetInstigator())";
            if (const auto pos = expr.find(kOwnerCall); pos != std::string::npos)
                expr.replace(pos, kOwnerCall.size(), "GetInstigator()");
            inspiration = character_states_.evaluate_expression(
                state->identity.id, expr, "Summoner_EssenceGen_Pet_1");
        }
    }
    const float gain = aoc::world::essence_per_pet_hit(true, inspiration > 0.5f, amplified);
    const auto actor = character_actor(client_key);
    const auto [low, high] = effects().stat_bounds("Summoner_Essence", actor, std::chrono::steady_clock::now());
    const auto now_has = character_states_.move_effect_stat(state->identity.id, "Summoner_Essence", gain, low, high);
    spdlog::info("[Pet] {}'s hit gives {} {:.0f} Summoner_Essence (x{:.0f} local tuning, {:.0f} now)", pet.name,
                 state->identity.name, gain, aoc::world::kPetEssenceGainScale, now_has);
}

aoc::world::NpcBrainConfig GameServer::pet_brain_config() {
    aoc::world::NpcBrainConfig config;
    config.aggro_radius_cm = 1e9;        // its owner, wherever they are
    config.aggro_limit_cm = 1e9;
    config.vertical_tolerance_cm = 1e9;
    config.leash_distance_cm = 1e9;      // a pet has no home to run back to
    config.pursuit_limit_cm = 1e9;
    config.give_up_seconds = 1e9;        // and it never gives up on its owner
    config.attack_range_cm = kPetHeelCm; // where it stops: heel, not melee
    config.direct_limit_cm = 1e9;        // straight to them, never their old footsteps
    config.run_speed_cm_s = 700;         // base pace; effects scale it in step_pet
    config.half_height_cm = 88;
    return config;
}

std::optional<aoc::world::NpcPoint> GameServer::pet_quarry(ClientState& cs, ClientState::ActivePet& pet) {
    auto& orders = pet.orders;
    if (orders.target) {
        const auto* mob = npc_combat().find(orders.target);
        // Where a player would stand on its floor: the brain takes its quarry for a player (`NpcBrain::ground_for`,
        // their z less a player's half height) and the pet's navmesh goal snaps only near that floor. Its own capsule
        // middle put a Giant's goal 4 m over its feet, past any snap near the floor (#1704).
        if (mob && mob->alive())
            return aoc::world::NpcPoint{mob->x, mob->y, mob->floor_cm() + aoc::world::NpcBrain::kPlayerHalfHeightCm};
        // A player foe (`pet_pvp`): where they stand, which is what the brain takes a quarry for. A player never
        // leashes home as a creature does, so a fleeing or teleported one would draw the pet off for good: chased
        // past its leash from its owner (`pet_leash_teleport_due`, the local tuning that calls it back when following),
        // it lets them go and the leash brings it back.
        if (const auto owner_key = mob ? std::nullopt : pet_owner_of(pet.actor.ObjectId))
            if (const auto foe = pet_player_foe(cs, *owner_key, orders.target)) {
                if (!(cs.position_current && aoc::world::pet_leash_teleport_due(*cs.position_current, pet.where)))
                    return aoc::world::NpcPoint{foe->x, foe->y, foe->z};
                spdlog::info("[Pet] {} lets {} go: chased past its leash from {}", pet.name, foe->key, *owner_key);
            }
        // A skill that was waiting to reach it goes with it.
        if (orders.skill_kind == aoc::world::PetCommandKind::UseAbility) {
            spdlog::info("[Pet] {} drops {}: its target is gone", pet.name, ability_catalog().label(orders.skill));
        }
        aoc::world::end_pet_override(orders);
        pet.queued_kit.reset();
    }
    std::optional<aoc::world::PetSpot> owner_spot;
    if (cs.position_current) owner_spot = aoc::world::PetSpot{(*cs.position_current)[0], (*cs.position_current)[1], (*cs.position_current)[2]};
    else if (cs.position_last_saved) owner_spot = aoc::world::PetSpot{(*cs.position_last_saved)[0], (*cs.position_last_saved)[1], (*cs.position_last_saved)[2]};
    // Healing still closes in by following its owner, as it did when Sic
    // discarded GoTo. The saved destination waits for the heal order to end.
    const auto goal = aoc::world::pet_destination(pet.orders.healing ? std::nullopt : pet.go_to,
                                                pet.orders.staying, owner_spot, pet.where[0], pet.where[1],
                                                kPetHeelCm);
    if (!goal) return std::nullopt;   // told to hold its ground, or arrived where it was sent
    return aoc::world::NpcPoint{goal->x, goal->y, goal->z};
}

void GameServer::step_pet(ClientState& cs, const std::string& client_key) {
    if (cs.active_pet) pet_effect_use(cs.active_pet->actor.ObjectId);
    settle_vessel_drain(cs, client_key);
    if (!cs.active_pet || !cs.active_pet->brain) return;
    auto& pet = *cs.active_pet;
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - pet.last_step).count();
    if (seconds <= 0) return;
    pet.last_step = now;
    // Before anything runs out, so an effect's last tick is dealt.
    tick_pet_effects(cs, client_key, pet, now);
    if (!cs.active_pet) return;
    if (pet.amplify_item && now >= pet.amplified_until) end_pet_amplify(cs, client_key, pet);
    if (pet.reconstruct_item && now >= pet.reconstruct_until)
        end_pet_effect(cs, client_key, pet, "Summoner_Reconstruct", pet.reconstruct_item);
    // What the owner's ticking effect keeps on the pet: put back at each of
    // its ticks while the owner holds it, off at once when they do not
    // (`Summoner_Bond_Untoggle_Pet` takes `Summoner_Bond_Pet` with the
    // owner's `Summoner_Bond`). Each tick asks the kept effect's own record
    // requirement of the owner again, as the press did
    // (`land_owner_use_on_pet`): `Summoner_Bond_Pet` wants
    // `Summoner_Passive_Bond_Mutual` bought, so a refunded Mutual ends it at
    // Bond's next tick instead of keeping it up for good (#1608).
    for (auto kept = pet.kept_by_owner.begin(); kept != pet.kept_by_owner.end();) {
        const auto* owner_effect = effect_records().find_by_id(kept->second.owner_effect);
        const auto* kept_record = effect_records().find_by_id(kept->first);
        const auto take_off_pet = [&](const std::string& why) {
            if (const auto until = pet.kit_effect_until.find(kept->first); until != pet.kit_effect_until.end())
                until->second = now;   // ends in the loop below
            spdlog::info("[Pet] {} comes off {}: {}", kept_record ? kept_record->name : std::string("an effect"),
                         pet.name, why);
            kept = pet.kept_by_owner.erase(kept);
        };
        if (!owner_effect || !effects().holds(character_actor(client_key), kept->second.owner_effect)) {
            take_off_pet(fmt::format("its owner's {} is gone", owner_effect ? owner_effect->name : std::string("effect")));
            continue;
        }
        if (now >= kept->second.next && kept->second.tick_seconds > 0) {
            if (kept_record && !kept_record->requirement.empty()) {
                const auto owner = character_states_.snapshot(client_key);
                if (!(owner && character_states_.evaluate_expression(owner->identity.id, kept_record->requirement,
                                                                     kept_record->name) > 0.5f)) {
                    take_off_pet(fmt::format("its owner no longer meets its requirement {}",
                                             aoc::world::requirement_text(kept_record->requirement)));
                    continue;
                }
            }
            kept->second.next = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                          std::chrono::duration<double>(kept->second.tick_seconds));
            put_pet_kit_effect(cs, client_key, pet, owner_effect->name, kept->first, false);
        }
        ++kept;
    }
    for (auto until = pet.kit_effect_until.begin(); until != pet.kit_effect_until.end();) {
        if (now < until->second) { ++until; continue; }
        if (const auto standing = pet.kit_effects.find(until->first); standing != pet.kit_effects.end()) {
            uint32_t item = standing->second;
            if (const auto* record = effect_records().find_by_id(until->first)) {
                end_pet_effect(cs, client_key, pet, record->name, item);
                if (record->id == aoc::world::kGuardianBraceEffect) {
                    pet.pools.temp_health = 0.0f;
                    pet.pools.temp_health_base = 0.0f;
                    send_pet_pools(cs, client_key);
                    if (const auto* ability = ability_catalog().find_by_name(record->name)) {
                        if (pet.swing_playing && pet.swing_ability == ability->id)
                            end_pet_swing(cs, client_key, pet);
                        if (pet.kit_pose_ability == ability->id) pet.kit_pose_ability = 0;
                    }
                }
            }
            pet.kit_effects.erase(standing);
        }
        until = pet.kit_effect_until.erase(until);
    }
    if (!pet.link_resent && pet.link_resend_due != std::chrono::steady_clock::time_point{} &&
        now >= pet.link_resend_due) {
        pet.link_resent = true;
        send_pet_array(cs, client_key);
        show_pet_summon(cs, client_key);
        send_pet_bar(cs, client_key);
        send_pet_pools(cs, client_key);
    }
    // Essence moves with every pet hit, kit price and the owner's own casts;
    // the pet shows it in whole points, so the kit's buttons light and grey
    // with it (`pet_shown_essence`). Looked at twice a second.
    if (now - pet.essence_checked >= std::chrono::milliseconds(500)) {
        pet.essence_checked = now;
        if (aoc::world::pet_shown_essence(owner_essence(client_key)) != pet.pools.essence)
            send_pet_pools(cs, client_key);
        else
            send_pet_shields(cs, client_key); // retry a refused send and pick up engine-held shields
    }
    // A kit montage that has played out ends on the client, unless a swing
    // replaced it already (`perform_pet_kit`, round 33's braced Guardian).
    if (pet.kit_pose_ability && now >= pet.kit_pose_ends) {
        if (pet.swing_playing && pet.swing_ability == pet.kit_pose_ability) {
            end_pet_swing(cs, client_key, pet);
            spdlog::info("[Pet] {}'s {} has played out: its montage ends on the client", pet.name,
                         ability_catalog().label(pet.kit_pose_ability));
        }
        pet.kit_pose_ability = 0;
    }
    land_due_kit_hits(cs, client_key, pet);
    if (!cs.active_pet) return;
    land_pet_shots(cs, client_key, pet);
    if (!cs.active_pet) return;
    // A kit press it ran off to use: used once it is in reach.
    run_queued_kit(cs, client_key, pet);
    if (!cs.active_pet) return;
    // Strayed past its leash while following, it casts STTeleport on its own
    // (Keith, round 46: "if pet gets X distance away we need this skill auto
    // cast"), once any kit montage it is playing is over. A pet told to stay,
    // sent somewhere, set on a mob or on a friend to heal is where its owner
    // put it: a Sic on a goblin 45 m off would otherwise call itself back.
    // So does one the navmesh has had no way to its owner for a while (a
    // roof, a closed courtyard): it would otherwise stand at the wall.
    // While the owner rides or walks on a moving ship/raft deck and the pet is following, base the pet on the
    // vessel deck (mirroring ActiveMount::deck) so it rides with the hull instead of chasing in mid-air over water (#1338).
    if (!pet.orders.staying && !pet.go_to && !pet.orders.target && pet.heal_target.empty() && !pet.heal_pet_actor) {
        if (auto wanted = owner_pet_deck(cs, pet.standing_cm)) {
            if (const auto deck_pos = pet_deck_place_now(cs, *wanted)) {
                const bool ship_changed = !pet.deck || pet.deck->object != wanted->object ||
                                          pet.deck->server != wanted->server ||
                                          pet.deck->randomizer != wanted->randomizer;
                pet.lost_since.reset();
                pet.course.reset();
                pet.told_moving = false;
                pet.run_sent = false;
                if (ship_changed) {
                    pet.deck = *wanted;
                    pet.where = *deck_pos;
                    pet.facing = wanted->ship_yaw_deg;
                    pet.brain.emplace(aoc::world::NpcPoint{(*deck_pos)[0], (*deck_pos)[1], (*deck_pos)[2]},
                                      pet.facing, pet_brain_config());
                    tell_pet_base(cs, client_key, pet);
                }
                return;
            }
        } else if (pet.deck) {
            pet.deck.reset();
            tell_pet_base(cs, client_key, pet);
        }
    } else if (pet.deck) {
        pet.deck.reset();
        tell_pet_base(cs, client_key, pet);
    }
    const bool lost = pet.lost_since && now - *pet.lost_since >= kPetLostSeconds;
    if (cs.position_current && !pet.orders.staying && !pet.go_to && !pet.orders.target && pet.heal_target.empty() &&
        !pet.heal_pet_actor &&
        (aoc::world::pet_leash_teleport_due(*cs.position_current, pet.where) || lost) &&
        !(pet.kit_pose_ability && now < pet.kit_pose_ends)) {
        if (const auto* teleport = ability_catalog().find_by_name(aoc::world::kPetTeleport)) {
            const auto& owner = *cs.position_current;
            if (lost)
                spdlog::info("[Pet] {} has had no way to {} on the navmesh for {:.0f} s: it casts {} on its own",
                             pet.name, client_key, kPetLostSeconds.count(), teleport->name);
            else
                spdlog::info("[Pet] {} is {:.0f} cm from {} (leash {:.0f}, local tuning): it casts {} on its own",
                             pet.name, std::hypot(owner[0] - pet.where[0], owner[1] - pet.where[1], owner[2] - pet.where[2]),
                             client_key, aoc::world::kPetLeashTeleportCm, teleport->name);
            pet.lost_since.reset();
            pet.course.reset();
            if (pet_holds_ground(pet, true)) release_pet_hold(cs, client_key, pet, "its leash teleport", true);
            if (teleport_pet_to_owner(cs, client_key, pet)) perform_pet_kit(cs, client_key, pet, *teleport, 0);
            return;
        }
    }
    // A Mystic set on a friend or an allied pet heals them from range (`pet_heals` / `pet_heals_pet`).
    if (!pet.heal_target.empty() && pet_heals(cs, client_key, pet)) return;
    if (pet.heal_pet_actor != 0 && pet_heals_pet(cs, client_key, pet)) return;
    // Guarding or braced, it holds its ground and does not swing: it turns to
    // what it fights and walks nowhere (round 24), and its pose is never
    // replaced by a basic swing (Keith, round 32: "it wants to attack while
    // guarding then bugs out and keeps guard"). Off again, it fights on.
    // Sitting, it stands up and follows once its owner is far off.
    if (pet_holds_ground(pet, true) && cs.position_current) {
        const auto& owner = *cs.position_current;
        if (std::hypot(owner[0] - pet.where[0], owner[1] - pet.where[1]) > aoc::world::kPetRestBreakCm)
            release_pet_hold(cs, client_key, pet, "its owner going far off", true);
    }
    if (pet_holds_ground(pet)) {
        if (const auto foe = pet_foe_body(cs, client_key, pet.orders.target))
            face_pet_toward(cs, client_key, pet, foe->x, foe->y);
        send_pet_stopped(cs, client_key, pet);
        return;
    }
    const auto quarry = pet_quarry(cs, pet);
    if (!quarry) {   // holding still, or nowhere to go
        if (aoc::world::pet_stop_due(pet.told_moving, false)) {
            pet.told_moving = false;
            send_on_mount_channel(cs, client_key, pet.channel,
                                  aoc::net::NpcEmitter::movement_update(
                                      pet.where[0], pet.where[1], pet.where[2], pet.facing, 0, 0, 0, false,
                                      cs.movement_stamp(), 0));
        }
        return;
    }
    // One thing in its world at a time, under a key that never changes:
    // `NpcBrain` chases whoever sits at its target key, so switching
    // between the owner and a mob is a change of position, not a change
    // of target. Going through `provoke` instead would not work -- it
    // refuses unless the brain is Idle, and a pet following its owner
    // never is (npc_brain.h:193).
    // A ranged pet stops once its quarry is in range and strikes from there,
    // rather than walking in to melee reach.
    if (pet.orders.target && pet.ranged) {
        const double dx = quarry->x - pet.where[0], dy = quarry->y - pet.where[1];
        if (dx * dx + dy * dy <= kPetRangedCm * kPetRangedCm) {
            // It faces what it strikes from range (round 24: the Hunter in
            // ranged stance shot the goblin with its back to it).
            face_pet_toward(cs, client_key, pet, quarry->x, quarry->y);
            if (now >= pet.swing_due && !pet.queued_kit) {
                if (try_pet_automatic_kit(cs, client_key, pet)) { send_pet_stopped(cs, client_key, pet); return; }
                pet.swing_due = now + aoc::world::pet_swing_interval(kPetSwingInterval, pet_amplified(pet, now));
                pet_strikes(cs, client_key, pet);
            }
            send_pet_stopped(cs, client_key, pet);
            return;
        }
    }
    std::map<std::string, aoc::world::NpcSighting> people;
    people.emplace(kPetQuarryKey, aoc::world::NpcSighting{*quarry, true, false});
    // Round buildings on the navmesh (world/nav_course.h): its corners, the
    // last leg at the quarry itself, which moves. No navmesh there: straight
    // at it, as before. No way: it stands, and `lost_since` counts.
    bool no_way = false;
    const aoc::world::NpcBrain::Pather pather =
        [&](const aoc::world::NpcPoint& from, const aoc::world::NpcPoint& to) -> std::optional<std::vector<aoc::world::NpcPoint>> {
        const double half = pet.brain->config().half_height_cm;
        aoc::world::NavMesh::Point aim{};
        bool last = true;
        const auto way = pet.course.steer(nav_mesh(), {from.x, from.y, from.z - half}, {to.x, to.y, to.z - half},
                                          nav_now_s(), 0, aoc::world::NavMesh::Agent::Default, aim, last);
        if (way == aoc::world::NavWay::Off) return std::nullopt;
        if (way == aoc::world::NavWay::NoWay) {
            no_way = true;
            return std::vector<aoc::world::NpcPoint>{};
        }
        std::vector<aoc::world::NpcPoint> corners;
        for (const auto& corner : pet.course.ahead()) corners.push_back({corner.x, corner.y, corner.z + half});
        if (!corners.empty()) corners.back() = to;
        return corners;
    };
    // The pet's pace reads the shared movement-speed stat, the same product
    // an NPC's chase uses (`fight_walk_scale`): MoveSpeedMult's delta on
    // effects with a real end, times the snare share. The vessel base is
    // 1.0 (the open's MoveSpeedMult). Inspiration's record grants no
    // MoveSpeedMult, so it does not change this. This call owns the pet
    // brain's `restrain`: a later root must fold into it, not call restrain
    // again.
    {
        const auto held = pet_effects_.held_effects(pet.actor.ObjectId);
        for (const auto& on : held)
            if (aoc::world::move_speed_mult_without_end(on) && endless_move_speed_mults_.insert(on.name).second)
                spdlog::warn("[Pet] {} stands on {} with no end, so it never comes off MoveSpeedMult",
                             on.name, pet.name);
        const float crowd = aoc::world::movement_scale(
            held, now, effect_records(), crowd_control_records());
        const auto [low, high] = move_speed_mult_bounds();
        pet.brain->restrain(false, aoc::world::pet_run_speed_scale(held, now, crowd, low, high));
    }
    const auto step = pet.brain->tick(seconds, people, pather);
    if (!no_way) pet.lost_since.reset();
    else if (!pet.lost_since) {
        pet.lost_since = now;
        spdlog::info("[Pet] {} finds no way on the navmesh to {}: it waits", pet.name,
                     pet.orders.target ? std::string("its target") : client_key);
    }
    // In reach of something it is fighting: swing on its own clock, unless a
    // kit press it ran here for goes first (`run_queued_kit`, next step).
    if (pet.orders.target && step.in_reach && now >= pet.swing_due && !pet.queued_kit) {
        if (try_pet_automatic_kit(cs, client_key, pet)) { send_pet_stopped(cs, client_key, pet); return; }
        pet.swing_due = now + aoc::world::pet_swing_interval(kPetSwingInterval, pet_amplified(pet, now));
        pet_strikes(cs, client_key, pet);
    }
    if (!step.moved) {
        send_pet_stopped(cs, client_key, pet);
        return;
    }
    const auto& at = pet.brain->at();
    const auto& velocity = pet.brain->velocity();
    // The brain walks straight at its quarry's height; on the landscape the
    // pet stands on the ground under it instead (round 32: under the ground).
    const double z = pet_ground_z(at.x, at.y, at.z, pet.standing_cm);
    pet.where = {at.x, at.y, z};
    pet.facing = pet.brain->yaw_deg();
    pet.told_moving = pet.brain->moving();
    if (!send_on_mount_channel(cs, client_key, pet.channel,
                               aoc::net::NpcEmitter::movement_update(
                                   at.x, at.y, z, pet.facing, velocity.x, velocity.y, velocity.z, false,
                                   cs.movement_stamp(),
                                   static_cast<uint8_t>(pet.brain->moving() ? 1 : 0))))
        spdlog::warn("[Pet] {} could not be moved", pet.name);
    pet.run_sent = pet.brain->moving();
}

void GameServer::send_pet_stopped(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    // The last update the client got said it was running; without one that
    // says it stopped it plays the run until the next order.
    if (!pet.run_sent) return;
    pet.run_sent = false;
    if (!send_on_mount_channel(cs, client_key, pet.channel,
                               aoc::net::NpcEmitter::movement_update(
                                   pet.where[0], pet.where[1], pet.where[2], pet.facing, 0, 0, 0, false,
                                   cs.movement_stamp(), 0)))
        spdlog::warn("[Pet] {} could not be stopped", pet.name);
}

void GameServer::send_pet_bar(ClientState& cs, const std::string& client_key) {
    using aoc::protocol::emit::ActionbarCodec;
    const auto clear = ActionbarCodec::clear_for_instigators(
        {ActionbarCodec::kInstigatorPlayer, ActionbarCodec::kInstigatorPet}, ActionbarCodec::kPetBar);
    if (kClientClearActionbars && !send_controller_rpc(cs, cs.addr, client_key, kClientClearActionbars, clear))
        spdlog::warn("[Pet] The pet bar could not be cleared for {}", client_key);
    std::vector<aoc::protocol::emit::ActionbarSlot> slots;
    for (const auto& command : aoc::world::kPetBar) {
        aoc::protocol::emit::ActionbarSlot slot;
        slot.bank = ActionbarCodec::kPetBar;
        slot.slot = static_cast<int32_t>(slots.size());
        slot.use_type = 8;   // EActionbarUseType::PetCommand
        // Player, not Pet (Keith + chat 2026-10-04 20:20, live): with Instigator = Pet the client
        // lights the slot but UseActionbarSlot activates the command on the PET's ability
        // component, and nothing reaches the server (3 Follow presses, no RPC). A PetCommand
        // slot with Instigator = Player is what a command dragged out of the spell book is,
        // and that one works: the player's component sends ServerSendPetCommand.
        slot.instigator = ActionbarCodec::kInstigatorPlayer;
        slot.ability_id = command.ability;
        slot.pet_command_id = command.command;
        slots.push_back(slot);
    }
    // Then the kit of the pet that is out, the way the commands go: Player
    // instigated, with the PetCommandId the client writes for it when it is
    // dragged out of the spell book (aoc::world::kPetKitBar). Round 33: the
    // Hunter's kit was on no bar unless Keith dragged it there.
    std::string kit;
    if (cs.active_pet)
        for (const auto& one : pet_catalog().all())
            if (one.effect_id == cs.active_pet->effect_id) kit = one.name;
    std::string kit_buttons;
    for (const auto& entry : aoc::world::kPetKitBar) {
        const auto* ability = ability_catalog().find(entry.ability);
        if (!ability || !aoc::world::pet_owns_ability(kit, ability->name)) continue;
        aoc::protocol::emit::ActionbarSlot slot;
        slot.bank = ActionbarCodec::kPetBar;
        slot.slot = static_cast<int32_t>(slots.size());
        slot.use_type = 8;
        slot.instigator = ActionbarCodec::kInstigatorPlayer;
        slot.ability_id = entry.ability;
        slot.pet_command_id = entry.command;
        slots.push_back(slot);
        kit_buttons += fmt::format("{}{} (slot {})", kit_buttons.empty() ? "" : ", ", ability->name, slot.slot);
    }
    if (!send_controller_rpc(cs, cs.addr, client_key, kClientReceiveActionbar,
                             ActionbarCodec::slot_payload(slots, false)))
        spdlog::warn("[Pet] The pet bar could not be sent to {}", client_key);
    else if (!kit_buttons.empty())
        spdlog::info("[Pet] pet bar kit sent to {}: {}", client_key, kit_buttons);
    // Rounds 10-14: the bar arrived but every button stayed grey, while the same
    // commands worked from the spell book. A pet-bar slot is Pet-instigated
    // (FActionbarSlotUseData.Instigator = Pet), so the client asks the PET's
    // UAoCAbilityComponent (KnownAbilities, ReplicatedRecordsToLoad) about the
    // slot's ability -- the way the mount bar's Sprint lights only once the
    // mount's own component is told it (mount handover step 7). The pet's
    // component was never told anything: load and know every bar ability.
    if (!cs.active_pet) return;
    auto& pet = *cs.active_pet;
    std::vector<uint64_t> known;
    for (const auto& entry : aoc::world::kPetBar) known.push_back(entry.ability);
    if (pet.attack_ability) known.push_back(pet.attack_ability);
    // And its own kit (Summoner_Pet_Hunter_Eviscerate and the rest): the pet's
    // component is what plays a kit montage, and the client resolves that
    // montage's FX keys (Essence Eruption's _Explosion on its victims) through
    // the ability record the component has loaded (Summoner pass round 25).
    for (const auto id : ability_catalog().of_class("Summoner"))
        if (const auto* ability = ability_catalog().find(id);
            ability && aoc::world::pet_owns_ability(kit, ability->name) &&
            std::find(known.begin(), known.end(), id) == known.end())
            known.push_back(id);
    const auto component = pet_part(pet.actor, kPetAbilityComponent);
    const bool loaded = send_on_mount_channel(cs, client_key, pet.channel,
        aoc::protocol::emit::AbilityComponentCodec::records_to_load_block_at(component, known));
    const bool told = send_on_mount_channel(cs, client_key, pet.channel,
        aoc::protocol::emit::AbilityComponentCodec::known_abilities_block_at(component, known));
    if (loaded && told)
        spdlog::info("[Pet] pet abilities known: {} abilities sent to the pet's ability component for {}", known.size(),
                     client_key);
    else
        spdlog::warn("[Pet] the pet's abilities could not be sent to {}", client_key);
}

void GameServer::face_pet_toward(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                 double x, double y) {
    const double wanted = aoc::world::yaw_toward(pet.where[0], pet.where[1], x, y);
    if (!aoc::world::needs_turn(pet.facing, wanted)) return;
    pet.facing = wanted;
    if (!send_on_mount_channel(cs, client_key, pet.channel,
                               aoc::net::NpcEmitter::movement_update(pet.where[0], pet.where[1], pet.where[2],
                                                                     pet.facing, 0, 0, 0, false,
                                                                     cs.movement_stamp(), 0)))
        spdlog::warn("[Pet] {} could not be turned", pet.name);
    pet.run_sent = false;
}

std::string GameServer::selected_friend(const ClientState& cs) {
    const auto& target = cs.help_target();
    if (!target.is_valid() || npc_combat().find(target.ObjectId)) return {};
    const auto owner = caster_of(cs.char_id);
    if (!owner) return {};
    const auto own_pawn = pawn_reference(*owner);
    const bool self = target.ObjectId == own_pawn.object_id;
    std::optional<std::string> friend_key = owner;
    if (!self) {
        // A selected player's visible RemotePlayers alias is different from
        // their private owning pawn (remote_players.h, body_of). Resolve it
        // back to the actual seated character before choosing its Health pool.
        const auto character = remote_players_.character_at(target.ObjectId);
        const auto* body = character ? remote_players_.body_of(*character) : nullptr;
        if (!body || body->ServerId != target.ServerId || body->Randomizer != target.Randomizer)
            return {};
        const auto open = cs.remote_player_views.find(body->ObjectId);
        if (open == cs.remote_player_views.end() || !open->second.opened) return {};
        friend_key = caster_of(*character);
        const auto* other = friend_key ? clients_.find(*friend_key) : nullptr;
        if (!other || other->char_id != *character) return {};
    } else if (target.ServerId != own_pawn.server_id || target.Randomizer != own_pawn.randomizer) {
        return {};
    }
    const auto* other = friend_key ? clients_.find(*friend_key) : nullptr;
    const auto state = other ? character_states_.snapshot(*friend_key) : std::nullopt;
    const auto* hit = effect_records().hit("Summoner_Pet_Mystic_Heal_Projectile_Hit");
    if (!other || other->phase < ClientState::CONNECTED || !other->position_current || !state
        || state->identity.id != other->char_id || state->dead || !hit) return {};
    // The shipped Heal is Self|Ally, alive only. Party membership alone must
    // neither admit a forbidden player nor reject a permitted nonparty ally.
    aoc::world::HitCandidate candidate;
    candidate.player = true;
    candidate.alive = true;
    candidate.is_source = self;
    candidate.permissions = pair_permissions(cs.char_id, character_actor(*friend_key), false, {}, true).value_or(0);
    if (!aoc::world::hit_is_for(hit->targets, hit->applicable_types.value_or(0), hit->life_states.value_or(0), candidate)) return {};
    return *friend_key;
}

uint64_t GameServer::selected_friendly_pet(const ClientState& cs) {
    const auto& target = cs.help_target();
    if (!target.is_valid()) return 0;
    const auto owner = caster_of(cs.char_id);
    if (!owner) return 0;
    const auto pet_owner = pet_owner_of(target.ObjectId);
    if (!pet_owner) return 0;
    const auto* other = clients_.find(*pet_owner);
    if (!other || other->phase < ClientState::CONNECTED || !other->active_pet ||
        other->active_pet->actor.ObjectId != target.ObjectId || other->active_pet->pools.health <= 0.0) {
        return 0;
    }
    const auto& target_pet = *other->active_pet;
    if (target_pet.actor.ServerId != target.ServerId || target_pet.actor.Randomizer != target.Randomizer) return 0;
    const bool is_own = (*pet_owner == *owner);
    if (!is_own && !hit_target_primitive(*owner, target.ObjectId)) return 0;
    const auto* hit = effect_records().hit("Summoner_Pet_Mystic_Heal_Projectile_Hit");
    if (!hit) return 0;
    aoc::world::HitCandidate candidate;
    candidate.player = false;
    candidate.alive = true;
    candidate.is_source = is_own;
    candidate.permissions = is_own ? aoc::world::combat_action::kHelp
                                   : pair_permissions(cs.char_id, target.ObjectId, false, {}, true).value_or(0);
    if (!aoc::world::hit_is_for(hit->targets, hit->applicable_types.value_or(0), hit->life_states.value_or(0),
                                candidate)) {
        return 0;
    }
    return target.ObjectId;
}

bool GameServer::pet_heals_pet(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    const auto pet_owner = pet_owner_of(pet.heal_pet_actor);
    auto* target_owner_cs = pet_owner ? clients_.find(*pet_owner) : nullptr;
    const bool is_own = pet_owner && (*pet_owner == client_key);
    const bool permitted =
        is_own || (pet_owner && (pair_permissions(cs.char_id, pet.heal_pet_actor, false, {}, true).value_or(0) &
                                 aoc::world::combat_action::kHelp) != 0);
    if (!target_owner_cs || target_owner_cs->phase < ClientState::CONNECTED || !target_owner_cs->active_pet ||
        target_owner_cs->active_pet->actor.ObjectId != pet.heal_pet_actor ||
        target_owner_cs->active_pet->pools.health <= 0.0 || !permitted) {
        spdlog::info("[Pet] {} stops healing pet {:#x}: gone, dead, or no longer allied", pet.name, pet.heal_pet_actor);
        pet.heal_pet_actor = 0;
        pet.heal_waiting = false;
        aoc::world::end_pet_override(pet.orders);
        return false;
    }
    const auto& target_pet = *target_owner_cs->active_pet;
    const std::array<double, 3> at{target_pet.where[0], target_pet.where[1], target_pet.where[2]};
    const double dx = at[0] - pet.where[0], dy = at[1] - pet.where[1];
    if (dx * dx + dy * dy > kPetRangedCm * kPetRangedCm) return false;
    face_pet_toward(cs, client_key, pet, at[0], at[1]);
    send_pet_stopped(cs, client_key, pet);
    if (try_pet_automatic_kit(cs, client_key, pet)) return true;
    if (!aoc::world::needs_healing(target_pet.pools.health, target_pet.pools.max_health)) {
        if (!pet.heal_waiting)
            spdlog::info("[Pet] {} holds its heal: pet {} is at full health ({:.0f}/{:.0f})", pet.name,
                         target_pet.name, target_pet.pools.health, target_pet.pools.max_health);
        pet.heal_waiting = true;
        return true;
    }
    pet.heal_waiting = false;
    const auto now = std::chrono::steady_clock::now();
    if (now < pet.swing_due) return true;
    pet.swing_due = now + aoc::world::pet_swing_interval(kPetSwingInterval, pet_amplified(pet, now));
    const auto* heal = ability_catalog().find_by_name("Summoner_Pet_Mystic_Heal");
    if (!heal) return true;
    const auto capsule_guid = hit_target_primitive(client_key, pet.heal_pet_actor);
    if (!capsule_guid) {
        pet.heal_pet_actor = 0;
        pet.heal_waiting = false;
        aoc::world::end_pet_override(pet.orders);
        return false;
    }
    const aoc::protocol::emit::ObjectReference capsule{capsule_guid->ObjectId, capsule_guid->ServerId,
                                                       capsule_guid->Randomizer};
    play_pet_swing(cs, client_key, pet, nullptr, heal->id, cast_sections().montage(heal->name, 0), &capsule, &at);
    if (const auto flight = pet_shot_seconds(heal->name, pet.where, at)) {
        pet.shots_in_flight.push_back({seconds_from_now(*flight), 0, {}, false, pet.heal_pet_actor});
        spdlog::info("[Pet] {} throws {} to pet {}: lands in {:.2f}s", pet.name, heal->name, target_pet.name, *flight);
        return true;
    }
    land_pet_heal_on_pet(cs, client_key, pet, pet.heal_pet_actor);
    return true;
}

void GameServer::land_pet_heal_on_pet(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                      uint64_t target_pet_actor) {
    const auto pet_owner = pet_owner_of(target_pet_actor);
    auto* target_owner_cs = pet_owner ? clients_.find(*pet_owner) : nullptr;
    const auto* heal = ability_catalog().find_by_name("Summoner_Pet_Mystic_Heal");
    const auto owner = character_states_.snapshot(client_key);
    if (!target_owner_cs || !target_owner_cs->active_pet ||
        target_owner_cs->active_pet->actor.ObjectId != target_pet_actor ||
        target_owner_cs->active_pet->pools.health <= 0.0 || !heal || !owner) {
        return;
    }
    const bool is_own = (*pet_owner == client_key);
    if (!is_own && !(pair_permissions(cs.char_id, target_pet_actor, false, {}, true).value_or(0) &
                     aoc::world::combat_action::kHelp)) {
        return;
    }
    auto& target_pet = *target_owner_cs->active_pet;
    const auto* keys = ability_hits().find(heal->id);
    if (!keys) return;
    bool healed = false;
    for (const auto& [key, projectile] : keys->projectiles)
        if (const auto* landed = ability_hits().projectile_hits(projectile))
            for (const auto id : *landed) {
                const auto* hit = effect_records().hit_by_id(id);
                if (!hit) continue;
                for (const auto* magnitude : effect_records().moved_by(hit->name)) {
                    if (magnitude->stat != "Health" || !magnitude->scaled() || !magnitude->heals()) continue;
                    const double coefficient = aoc::world::leading_number(magnitude->amount()).value_or(0.0);
                    const auto use = effects().use_of(*owner, 1.0f, false);
                    const auto amount = coefficient > 0 ? effects().scaled_heal(coefficient, use, 0) : std::nullopt;
                    if (!amount) continue;
                    const auto recs = pet_hit_records(heal->id, hit->id, magnitude->id, false);
                    const double before_hp = target_pet.pools.health;
                    heal_pet(*target_owner_cs, *pet_owner, target_pet, recs, *amount);
                    const double restored = std::max(0.0, target_pet.pools.health - before_hp);
                    healed = true;
                    spdlog::info("[Pet] {} heals pet {} for {:.0f} through {} ({:.2f} x HealingPower)", pet.name,
                                 target_pet.name, restored, hit->name, coefficient);
                    if (!is_own && restored > 0.0) {
                        if (const auto cap = hit_target_primitive(client_key, target_pet_actor)) {
                            const std::array<double, 3> at{target_pet.where[0], target_pet.where[1],
                                                           target_pet.where[2]};
                            send_hit_confirmation(cs, cs.addr, client_key, recs, *cap, at, restored, restored,
                                                  target_pet.name, static_cast<int32_t>(std::lround(restored)));
                        }
                    }
                }
                for (const auto& link : hit->recursive) {
                    const auto* next = effect_records().hit_by_id(link.hit_id);
                    if (!next) continue;
                    if (link.targeting.find("TargetPet") == std::string::npos) continue;
                    effects().apply_hit(client_key, next->name, pet.actor.ObjectId,
                                        aoc::world::EffectClock::now(), heal->id);
                }
            }
    if (!healed) spdlog::info("[Pet] {}'s Heal on pet {} found no heal in its data", pet.name, target_pet.name);
}

bool GameServer::pet_heals(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    auto* friend_cs = clients_.find(pet.heal_target);
    struct FriendHealView { std::string id, name; bool dead = false; aoc::world::VitalSnapshot health; };
    const auto friend_state = friend_cs ? character_states_.read(pet.heal_target, [](const aoc::world::Character& c) {
        return FriendHealView{c.identity().id, c.identity().name, c.dead(), c.health()};
    }) : std::nullopt;
    if (!friend_cs || friend_cs->phase < ClientState::CONNECTED || !friend_cs->position_current
        || !friend_state || friend_state->id != friend_cs->char_id || friend_state->dead) {
        spdlog::info("[Pet] {} stops healing {}: they are gone or dead", pet.name, pet.heal_target);
        pet.heal_target.clear();
        pet.heal_pet_actor = 0;
        pet.heal_waiting = false;
        aoc::world::end_pet_override(pet.orders);
        return false;
    }
    const auto& at = *friend_cs->position_current;
    const double dx = at[0] - pet.where[0], dy = at[1] - pet.where[1];
    if (dx * dx + dy * dy > kPetRangedCm * kPetRangedCm) return false;   // it closes in as it follows
    face_pet_toward(cs, client_key, pet, at[0], at[1]);
    send_pet_stopped(cs, client_key, pet);
    if (try_pet_automatic_kit(cs, client_key, pet)) return true;
    // Only someone hurt is healed: it stands by a friend at full health and
    // heals them once they are not (Keith, round 32: "pet still heals if
    // targeted player is already full hp").
    if (!aoc::world::needs_healing(friend_state->health.current, friend_state->health.maximum)) {
        if (!pet.heal_waiting)
            spdlog::info("[Pet] {} holds its heal: {} is at full health ({:.0f}/{:.0f})", pet.name,
                         friend_state->name, friend_state->health.current, friend_state->health.maximum);
        pet.heal_waiting = true;
        return true;
    }
    pet.heal_waiting = false;
    const auto now = std::chrono::steady_clock::now();
    if (now < pet.swing_due) return true;
    pet.swing_due = now + aoc::world::pet_swing_interval(kPetSwingInterval, pet_amplified(pet, now));
    const auto* heal = ability_catalog().find_by_name("Summoner_Pet_Mystic_Heal");
    if (!heal) return true;
    // Its "attack" on a friend: the Heal montage, thrown at the friend's
    // CollisionCylinder (P284: the client's shot picker reads a use's
    // Targets as components, not actors, and keeps an entry only when its
    // owner resolves to a character -- a bare pawn reference resolves to
    // nothing). `RemotePlayers::build_open` already exports every remote
    // player's CollisionCylinder at this same offset (PlayerBody::at,
    // player_body.cpp), so the client has it bound before the Heal ever
    // fires.
    const auto pawn = pawn_reference(pet.heal_target);
    // A friend who is the summoner itself has no RemotePlayers body: "nobody
    // is shown their own body" (remote_players.h), so no CollisionCylinder
    // was ever exported for this pawn. Aiming at the bare pawn actor
    // resolves to nothing on the client's shot picker (P284: Targets are
    // read as components, kept only when the owner resolves to a
    // character), so this heal is not seen landing -- not "at least reaches
    // the right actor" as the old comment claimed -- until the owner's own
    // pawn open exports a CollisionCylinder at this offset too (investigate:
    // does the owning client accept a named-subobject export of its own
    // pawn at pawn+44, the export PlayerBody::build_open already writes for
    // remote bodies?).
    aoc::protocol::emit::ObjectReference capsule{pawn.object_id, pawn.server_id, pawn.randomizer};
    if (pet.heal_target == client_key) {
        if (!pet.self_heal_noted) {
            spdlog::info("[Pet] {} heals its own summoner: no exported capsule for the local pawn, the bare pawn "
                         "actor {} resolves to nothing on the client's shot picker", pet.name, pawn.object_id);
            pet.self_heal_noted = true;
        }
    } else {
        // Name the body this summoner actually has open, not the ally's
        // private pawn+offset. The primitive's owner must resolve on this
        // connection (the native shot picker cited in play_pet_swing).
        const auto capsule_guid = hit_target_primitive(client_key, character_actor(pet.heal_target));
        if (!capsule_guid) {
            pet.heal_target.clear();
        pet.heal_pet_actor = 0;
            pet.heal_waiting = false;
            aoc::world::end_pet_override(pet.orders);
            return false;
        }
        capsule = {capsule_guid->ObjectId, capsule_guid->ServerId, capsule_guid->Randomizer};
    }
    play_pet_swing(cs, client_key, pet, nullptr, heal->id, cast_sections().montage(heal->name, 0), &capsule, &at);
    if (const auto flight = pet_shot_seconds(heal->name, pet.where, at)) {
        pet.shots_in_flight.push_back({seconds_from_now(*flight), 0, pet.heal_target, false});
        spdlog::info("[Pet] {} throws {} to {}: lands in {:.2f}s", pet.name, heal->name, friend_state->name,
                     *flight);
        return true;
    }
    land_pet_heal(cs, client_key, pet, pet.heal_target);
    return true;
}

void GameServer::land_pet_heal(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                               const std::string& friend_key) {
    auto* friend_cs = clients_.find(friend_key);
    const auto friend_state = friend_cs ? character_states_.snapshot(friend_key) : std::nullopt;
    const auto* heal = ability_catalog().find_by_name("Summoner_Pet_Mystic_Heal");
    const auto owner = character_states_.snapshot(client_key);
    if (!friend_cs || !friend_state || friend_state->dead || !heal || !owner) return;
    // The projectile's landing (Base 1.0 HealingMod, for friends, mask 5) on
    // them, at the owner's healing power as every pet heal here is.
    const auto* keys = ability_hits().find(heal->id);
    if (!keys) return;
    const auto friend_actor = character_actor(friend_key);
    bool healed = false;
    for (const auto& [key, projectile] : keys->projectiles)
        if (const auto* landed = ability_hits().projectile_hits(projectile))
            for (const auto id : *landed) {
                const auto* hit = effect_records().hit_by_id(id);
                if (!hit) continue;
                for (const auto* magnitude : effect_records().moved_by(hit->name)) {
                    if (magnitude->stat != "Health" || !magnitude->scaled() || !magnitude->heals()) continue;
                    const double coefficient = aoc::world::leading_number(magnitude->amount()).value_or(0.0);
                    const auto use = effects().use_of(*owner, 1.0f, false);
                    const auto amount = coefficient > 0 ? effects().scaled_heal(coefficient, use, friend_actor) : std::nullopt;
                    if (!amount) continue;
                    const auto restored = effect_world_.restore(friend_actor, static_cast<float>(*amount));
                    healed = true;
                    spdlog::info("[Pet] {} heals {} for {:.0f} through {} ({:.2f} x HealingPower)", pet.name,
                                 friend_state->identity.name, restored, hit->name, coefficient);
                    const auto recs = pet_hit_records(heal->id, hit->id, magnitude->id, false);
                    confirm_self_heal(*friend_cs, friend_cs->addr, friend_key, recs, restored);
                    if (friend_key != client_key && friend_cs->position_current) {
                        const auto& at = *friend_cs->position_current;
                        confirm_help_heal(cs, cs.addr, client_key, recs,
                                          {friend_key, friend_state->identity.id, friend_actor,
                                           static_cast<double>(at[0]), static_cast<double>(at[1])},
                                          restored);
                    }
                    replicate_character_state(*friend_cs, friend_cs->addr, friend_key);
                }
                // Pet-targeted recursive hits on Mystic Heal (e.g. Summoner_Pet_Mystic_Compassion on
                // Default_TargetPet_Extended, #1444): build Compassion stacks on the Mystic.
                for (const auto& link : hit->recursive) {
                    const auto* next = effect_records().hit_by_id(link.hit_id);
                    if (!next) continue;
                    if (link.targeting.find("TargetPet") == std::string::npos) continue;
                    effects().apply_hit(client_key, next->name, pet.actor.ObjectId,
                                        aoc::world::EffectClock::now(), heal->id);
                }
            }
    if (!healed) spdlog::info("[Pet] {}'s Heal on {} found no heal in its data", pet.name, friend_state->identity.name);
}

void GameServer::play_pet_swing(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                    const aoc::world::NpcCombatant* mob, uint64_t ability,
                    const aoc::abilities::CastSectionCatalog::Montage& montage,
                    const aoc::protocol::emit::ObjectReference* friend_pawn,
                    const std::array<double, 3>* friend_at) {
    namespace emit = aoc::protocol::emit;
    if (!ability) return;
    const auto component = pet_part(pet.actor, kPetAbilityComponent);
    const emit::ObjectReference on{component.ObjectId, component.ServerId, component.Randomizer};
    const auto replaced = pet.swing_item;
    end_pet_swing(cs, client_key, pet, mob);
    pet.swing_item = ++pet_swing_serial_;
    pet.swing_playing = true;
    pet.swing_ability = ability;
    auto use = pet_swing_use(pet, mob, ability);
    // An ability that throws (the Mystic's attack and Heal, the Hunter's
    // ranged attack) aims at the mob's CAPSULE that `pet_swing_use` names,
    // never at the actor. The client finds a shot's target in its use's
    // `UAbilityInst::Targets`, a `TArray<UPrimitiveComponent*>`, and reads
    // each entry as a component whose owner (+0xC8) must be a character
    // (client protocol-ref, from General_SingleTarget's lock-on discovery
    // `PrefersActiveTargets`, protocol-ref; the pet's own `ActiveTargets` is
    // never sent). Rounds 35-51 named the goblin actor: the client fired
    // every Mystic shot at `EProjectileTargetType::NONE`, 0,0,0, and drew
    // nothing (AOC.log VeryVerbose, round 47). The capsule was not the
    // fault in rounds 26-34: the Mystic stood about 1 m too low then.
    // The Heal on its own summoner names the bare pawn (no capsule of the
    // local pawn is exported); its target goes in ActiveTargets below.
    const auto* timing = timing_catalog().find(ability_catalog().label(ability));
    if (timing && timing->throws() && friend_pawn && friend_at) {
        use.targets = {*friend_pawn};
        use.has_placement = true;
        use.place_x = (*friend_at)[0]; use.place_y = (*friend_at)[1]; use.place_z = (*friend_at)[2];
    }
    // A throw's target on the pet's own CombatInfo, ahead of the use: the
    // shot's PrefersActiveTargets discovery reads `ActiveTargets` before
    // the use's Targets (MountLinkCodec::active_targets), and a creature's
    // use in retail carries no Targets at all (`announce_npc_attack`), so
    // this is the creature's own way to name it. Offensive is the mob (an
    // actor: the array holds characters), Defensive the summoner the Heal
    // is thrown at -- the one friend with no exported capsule. Another
    // friend is shown under RemotePlayers' own actor, which is not known
    // here, so that slot stays null and the capsule in Targets aims it.
    // A player the pet swings at is named as this connection holds them (`pet_target_reference`), not by the
    // stand-in's effect actor, which no client has.
    const uint64_t player_target = mob && !npc_combat().find(mob->actor_guid) ? mob->actor_guid : 0;
    if (player_target && !(timing && timing->throws() && friend_pawn)) {
        use.targets.clear();
        if (const auto reference = pet_target_reference(client_key, player_target)) use.targets = {*reference};
    }
    // What the other connections name per connection (`show_pet_swing`): the player it swings at, or the friend a
    // Heal is thrown at -- the owner's own pawn or capsule reference means nothing on another connection.
    const uint64_t healed = friend_pawn && !pet.heal_target.empty()
                                ? character_actor(pet.heal_target)
                                : (friend_pawn && pet.heal_pet_actor ? pet.heal_pet_actor : 0);
    std::optional<std::array<uint64_t, 2>> shown_targets;
    if (timing && timing->throws())
        shown_targets = std::array<uint64_t, 2>{player_target ? player_target : (mob ? mob->actor_guid : 0), healed};
    if (timing && timing->throws()) {
        emit::MountLinkCodec::Reference offensive, defensive;
        if (player_target) {
            if (const auto ref = combat_actor_reference(client_key, player_target))
                offensive = {ref->ObjectId, ref->ServerId, ref->Randomizer};
        } else if (mob) offensive = {mob->actor_guid, mob->server_id, mob->randomizer};
        if (friend_pawn && pet.heal_target == client_key) {
            const auto pawn = pawn_reference(client_key);
            defensive = {pawn.object_id, pawn.server_id, pawn.randomizer};
        }
        const auto combat = pet_part(pet.actor, kPetCombatInfo);
        send_reliable_blocks(cs, cs.addr, client_key, pet.channel,
            emit::MountLinkCodec::active_targets({combat.ObjectId, combat.ServerId, combat.Randomizer}, offensive,
                                                 defensive));
        spdlog::info("[Pet] {} ActiveTargets sent: offensive {:#x}, defensive {:#x} ({})", pet.name,
                     offensive.object_id, defensive.object_id, ability_catalog().label(ability));
    }
    use.server_instance_id = pet.swing_item;
    use.animation_counter = ++pet_animation_counter_;
    const auto shown = use;
    use.montage = montage_reference(cs, cs.addr, client_key, montage);
    const auto key = ++pet.swing_key;
    send_reliable_blocks(cs, cs.addr, client_key, pet.channel,
        emit::ActiveAbilityCodec::monster_ability(on, key, replaced, pet.swing_item, use));
    // Everyone else who sees the pet, its victim among them, sees it swing (`pet_pvp`).
    show_pet_swing(pet, client_key, key, replaced, shown, &montage, player_target ? player_target : healed,
                   shown_targets);
}

void GameServer::end_pet_swing(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                               const aoc::world::NpcCombatant* mob) {
    namespace emit = aoc::protocol::emit;
    if (!pet.swing_playing) return;
    pet.swing_playing = false;
    const auto component = pet_part(pet.actor, kPetAbilityComponent);
    const emit::ObjectReference on{component.ObjectId, component.ServerId, component.Randomizer};
    auto ended = pet_swing_use(pet, mob, pet.swing_ability);
    ended.montage = {};
    ended.animation_counter = ++pet_animation_counter_;
    const uint64_t player_target = mob && !npc_combat().find(mob->actor_guid) ? mob->actor_guid : 0;
    if (player_target) {
        ended.targets.clear();
        if (const auto reference = pet_target_reference(client_key, player_target)) ended.targets = {*reference};
    }
    // The same item again with no montage, which stops the animation.
    // NOT a delete of it: the codec refuses a delta whose deleted
    // item is the item it carries, and a creature's own swing end
    // does not delete either.
    const auto key = ++pet.swing_key;
    send_reliable_blocks(cs, cs.addr, client_key, pet.channel,
        emit::ActiveAbilityCodec::monster_ability(on, key, 0, pet.swing_item, ended));
    show_pet_swing(pet, client_key, key, 0, ended, nullptr, player_target);
}

bool GameServer::pet_toggles_off(const ClientState::ActivePet& pet, uint64_t ability_id,
                                 const std::string& ability_name) {
    if (!aoc::world::is_toggle_ability(ability_name)) return false;
    const auto* listed = ability_effect_catalog().find(ability_id);
    if (!listed) return false;
    return std::any_of(listed->effects.begin(), listed->effects.end(),
                       [&](const auto& effect) { return pet.kit_effects.count(effect.id) > 0; });
}

aoc::protocol::emit::ActiveAbility GameServer::pet_swing_use(const ClientState::ActivePet& pet,
                                                 const aoc::world::NpcCombatant* mob, uint64_t ability) const {
    aoc::protocol::emit::ActiveAbility use;
    use.ability_id = ability;
    use.server_instance_id = pet.swing_item;
    use.instigator = {pet.actor.ObjectId, pet.actor.ServerId, pet.actor.Randomizer};
    if (mob) {
        // The struck component, as a player's own use names it (Frostbolt's
        // Targets: the creature's CollisionCylinder), not the actor. A kit's
        // target FX needs a target the client resolves: Essence Eruption's
        // _Explosion never went off on its victims while the item named the
        // actor (Keith, Summoner pass round 25; round 26 checks this).
        use.targets = {{mob->capsule_guid ? mob->capsule_guid : mob->actor_guid, mob->server_id, mob->randomizer}};
        use.has_placement = true;
        use.place_x = mob->x; use.place_y = mob->y; use.place_z = mob->z;
    }
    return use;
}

void GameServer::pet_strikes(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    const auto foe = pet_foe_body(cs, client_key, pet.orders.target);
    if (!foe) { aoc::world::end_pet_override(pet.orders); return; }
    const auto* mob = &*foe;
    // Retail's AutoValidator: no autonomous attack while the target carries
    // the Hunter's Incapacitate (`pauses_pet_auto_attack`). The order stands;
    // it swings again once the effect ends. A player's stand-in carries no
    // status of its own: what stands on the player is in the effect world.
    const auto when = std::chrono::steady_clock::now();
    for (const auto& on : mob->status.effects) {
        if (on.expires > when && aoc::world::pauses_pet_auto_attack(on.name)) {
            spdlog::debug("[Pet] {} holds its attack: {} is under {}", pet.name, mob->id, on.name);
            return;
        }
    }
    if (!npc_combat().find(mob->actor_guid))
        if (const auto view = effect_world_.view(mob->actor_guid))
            for (const auto& held : view->effects)
                if (aoc::world::pauses_pet_auto_attack(held.name)) {
                    spdlog::debug("[Pet] {} holds its attack: {} is under {}", pet.name, mob->id, held.name);
                    return;
                }
    // A stationary pet turns to its target before any forward check
    // (retail's tree: AocSTT_RotateTo, RotateToTarget, ahead of its abilities).
    face_pet_toward(cs, client_key, pet, mob->x, mob->y);
    const bool amplified = pet.amplify_item && when < pet.amplified_until;
    // An attack that throws lands when its projectile gets there, as a
    // creature's shot does (`tick_npc_attacks`): the swing now, the blow later.
    if (const auto flight = pet_shot_seconds(pet.attack_name, pet.where, {mob->x, mob->y, mob->z})) {
        play_pet_swing(cs, client_key, pet, mob, pet.attack_ability, pet.attack_montage);
        pet.shots_in_flight.push_back({seconds_from_now(*flight), pet.orders.target, {}, amplified});
        spdlog::info("[Pet] {} looses {} at {}: lands in {:.2f}s", pet.name, pet.attack_name, mob->id, *flight);
        return;
    }
    play_pet_swing(cs, client_key, pet, mob, pet.attack_ability, pet.attack_montage);
    land_pet_strike(cs, client_key, pet, pet.orders.target, amplified);
}

void GameServer::land_pet_strike(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                 uint64_t victim, bool amplified) {
    auto& world = npc_combat();
    if (!world.find(victim)) {
        if (const auto foe = pet_player_foe(cs, client_key, victim)) land_pet_strike_on_player(cs, client_key, pet, *foe, amplified);
        else aoc::world::pet_target_lost(pet.orders, victim);
        return;
    }
    const auto* mob = world.find(victim);
    if (!mob || !mob->alive()) { aoc::world::pet_target_lost(pet.orders, victim); return; }
    if (!player_may_harm(cs, *mob)) {
        aoc::world::pet_target_lost(pet.orders, victim);
        return;
    }
    const auto id = mob->id;
    // Its attack's own coefficient (the Guardian's _Hit_Single: 0.5 x
    // DamageMod) over the pet's sheet (P460: the flat 12 never outran a
    // level 25 goblin's in-combat regeneration).
    const auto* row = pet.attack_ability ? pet_attack_row(pet.attack_ability) : nullptr;
    const auto priced = row ? pet_blow_on_npc(pet, row->base, row->hit_id, *mob, pet.attack_ability) : std::nullopt;
    if (priced && priced->unread) return;
    if (priced && priced->roll.miss) {
        confirm_hit(cs, cs.addr, client_key, victim,
                    pet_hit_records(pet.attack_ability, row->hit_id, row->damage_id, true), 0,
                    aoc::protocol::emit::kHitMiss);
        return;
    }
    const auto strike = world.strike(victim, priced ? aoc::world::pet_priced_damage(priced->amount)
                                                    : aoc::world::pet_swing_damage(kPetSwingDamage, amplified));
    if (!strike.hit) { aoc::world::pet_target_lost(pet.orders, victim); return; }
    // What the pet hits fights the PET (Keith, round 24: "normal attacks
    // also aggro to caster not to pet"): the blow goes on the pet's own
    // line of the creature's hate map (world/pet_hate.h), and the creature
    // chases and swings at the pet like anyone else (npc_attacks.inl).
    blame(victim, aoc::world::pet_hate_key(client_key), strike.damage, row ? row->hit_id : 0);
    spdlog::info("[Pet] {} hits {} for {} ({} left; {})", pet.name, id, strike.damage, strike.remaining,
                 priced ? fmt::format("{:.3f}: {} x DamageMod off its sheet", priced->amount, row->base)
                        : fmt::format("the flat {}: no sheet to price it", kPetSwingDamage));
    replicate_npc_health(cs, cs.addr, client_key, victim);
    wagon_struck(victim);   // a wagon's Health goes to CaravanService (caravans.inl)
    pet_hit_essence(client_key, pet, amplified, true, pet.attack_name);
    // The number over the creature: the owner's client draws it off the hit
    // and magnitude records of the pet's own attack, as for any hit of its own.
    // An attack that only throws (the Mystic's, the Hunter's ranged) has no
    // hit of its own: its projectile's landing names the records.
    if (row) {
        confirm_hit(cs, cs.addr, client_key, victim,
                    pet_hit_records(pet.attack_ability, row->hit_id, row->damage_id, false), strike.damage,
                    priced ? aoc::abilities::npc_hit_flags(priced->roll, strike.killed) : 0);
        // What the hit changes of what stands on the victim: every pet basic
        // attack's hit (Guardian/Hunter _Hit_Single, the Mystic's and the
        // Hunter's _Projectile_Hit) fires `Summoner_Hex_1s`, -1 s off a Hex
        // its owner put on (design/effect-records.json "modify_effects").
        // Keith, 2026-10-08: "hex tick down doesn't lose seconds on pet attacks".
        if (const auto* hit = effect_records().hit_by_id(row->hit_id)) {
            if (!strike.killed) effects().modify_only(client_key, hit->name, victim, std::chrono::steady_clock::now());
            // Vessel basic attacks grant Fortitude / Savagery / Compassion via Default_Self recursive hits
            // and trigger pet OwnerHits reactions such as Summoner_Amplify_Parasitism (#754).
            for (const auto& link : hit->recursive) {
                if (link.targeting != "Default_Self" && link.targeting != "Default_TargetPet_Extended") continue;
                if (const auto* next = effect_records().hit_by_id(link.hit_id))
                    apply_pet_stack_hit(client_key, pet, pet.attack_ability, *next);
            }
            const auto hit_flags = priced ? std::optional<uint8_t>(aoc::abilities::npc_hit_flags(priced->roll, strike.killed)) : std::nullopt;
            fire_pet_owner_hits(pet, pet.attack_ability, *hit, victim, strike.damage, hit_flags);
        }
    }
    if (strike.killed) {
        spdlog::info("[Pet] {} killed {}", pet.name, id);
        pet_kills(cs, client_key, victim, strike);
        aoc::world::pet_target_lost(pet.orders, victim);
    }
}

void GameServer::land_pet_strike_on_player(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                           const ZonePlayer& foe, bool amplified) {
    auto* victim = clients_.find(foe.key);
    const auto before = character_states_.snapshot(foe.key);
    const auto owner = character_states_.snapshot(client_key);
    if (!victim || !before || before->dead || !owner) { aoc::world::pet_target_lost(pet.orders, foe.actor); return; }
    if (victim->invulnerable) {   // `!god on`: no blow, no number (#928)
        spdlog::info("[Pet] {}'s swing on {} dropped under !god", pet.name, foe.key);
        return;
    }
    // Its attack's own hit and coefficient, priced over the pet's sheet against the player's (`pet_blow_on_player`).
    // An attack with no hit of its own lands nothing here: its projectile's landing is a kit hit.
    const auto* row = pet.attack_ability ? pet_attack_row(pet.attack_ability) : nullptr;
    if (!row) {
        spdlog::info("[Pet] {}'s {} has no hit of its own to land on {}", pet.name, pet.attack_name, foe.key);
        return;
    }
    const auto priced = pet_blow_on_player(pet, row->base, row->hit_id, foe, *before, pet.attack_ability);
    if (priced && priced->unread) return;
    if (priced && priced->roll.miss) {
        confirm_hit(cs, cs.addr, client_key, foe.actor,
                    pet_hit_records(pet.attack_ability, row->hit_id, row->damage_id, true), 0,
                    aoc::protocol::emit::kHitMiss);
        return;
    }
    const auto damage = priced ? aoc::world::pet_priced_damage(priced->amount)
                               : aoc::world::pet_swing_damage(kPetSwingDamage, amplified);
    if (damage <= 0) return;
    const auto records = pet_hit_records(pet.attack_ability, row->hit_id, row->damage_id, false);
    const auto flags = priced ? aoc::abilities::npc_hit_flags(priced->roll, false) : uint8_t{0};
    aoc::world::ReactionEvent event;
    event.stat_mods = {{aoc::world::kHealthStat, -static_cast<float>(damage)}};
    event.hit_flags = flags;
    const auto* hit = effect_records().hit_by_id(row->hit_id);
    // The owner is the striker (`note_player_harm` in `land_on_player` flags them, as a blow on a mount does); a pet's
    // blow is priced above, never by the native formula, so the owner's Corruption dampens it as on the kit's.
    const auto at = victim->position_current ? *victim->position_current : std::array<double, 3>{foe.x, foe.y, foe.z};
    const double landed = damage * corruption_dampening_of(cs.char_id, victim->char_id);
    land_on_player(*victim, foe.key, foe.actor, *before, landed, records, event, character_actor(client_key),
                   owner->identity.name, hit ? hit->name : pet.attack_name, at, &client_key);
    pet_hit_essence(client_key, pet, amplified, true, pet.attack_name);
    confirm_hit(cs, cs.addr, client_key, foe.actor, records, damage, flags);
    spdlog::info("[Pet] {} hits {} for {} ({})", pet.name, foe.key, damage,
                 priced ? fmt::format("{:.3f}: {} x DamageMod off its sheet", priced->amount, row->base)
                        : fmt::format("the flat {}: no sheet to price it", kPetSwingDamage));
}

std::optional<double> GameServer::pet_shot_seconds(const std::string& ability, const std::array<double, 3>& from,
                                                   const std::array<double, 3>& to) {
    const auto* timing = timing_catalog().find(ability);
    if (!timing || !timing->throws()) return std::nullopt;
    const double gap = std::sqrt((to[0] - from[0]) * (to[0] - from[0]) + (to[1] - from[1]) * (to[1] - from[1]) +
                                 (to[2] - from[2]) * (to[2] - from[2]));
    const auto impacts = timing->impacts(gap);
    if (impacts.empty()) return std::nullopt;
    return std::max(0.0, impacts.front());
}

void GameServer::land_pet_shots(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet) {
    if (pet.shots_in_flight.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    // Taken off the list before any lands, as `land_due_kit_hits` does.
    std::vector<ClientState::ActivePet::ShotInFlight> due;
    auto& flying = pet.shots_in_flight;
    for (auto it = flying.begin(); it != flying.end();) {
        if (it->due > now) { ++it; continue; }
        due.push_back(std::move(*it));
        it = flying.erase(it);
    }
    for (const auto& shot : due) {
        if (!cs.active_pet) return;
        // Checked 2026-10-07: `dismiss_pet` (the only place that resets `active_pet`) is only
        // called from `settle_pets`, which is never in this call chain (land_pet_heal /
        // land_pet_strike / pet_kills / land_due_kit_hits do not reach it). `optional::reset`
        // and the following `emplace`/assignment reuse the same storage, so `live` and the
        // caller's `pet` are the same object here -- this re-fetch is a no-op, not a fix for
        // the aoc_server.exe+0x22c31a crash (2026-10-05 23:01, Summoner pass round 37), which
        // is still unexplained. Left in (it is harmless) as a cheap guard against entering this
        // loop with no pet at all; do not cite it as the crash fix.
        auto& live = *cs.active_pet;
        if (!shot.friend_key.empty()) land_pet_heal(cs, client_key, live, shot.friend_key);
        else if (shot.heal_pet_actor) land_pet_heal_on_pet(cs, client_key, live, shot.heal_pet_actor);
        else land_pet_strike(cs, client_key, live, shot.mob, shot.amplified);
    }
}

void GameServer::pet_kills(ClientState& cs, const std::string& client_key, uint64_t victim,
                           const aoc::world::NpcStrike& strike) {
    // A pet's killing blow is its owner's kill, the same three steps a
    // player's own landing takes (`land_hit`): the dead mob's passives and
    // debuffs answer it, its death goes out to everyone who sees it (the
    // corpse and its loot follow from that), and the kill is credited. Round 25
    // had only the health at 0 sent: "npcs didn't die correctly" (Keith).
    // The credit goes through `credit_kill`, as a player's blow does, so the
    // damage ledger and the owner's party share the kill (#917).
    spdlog::info("[Combat] {} dies (the pet's blow)", victim);
    effects().owner_dies(aoc::world::npc_owner_key(victim), victim, character_actor(client_key));
    queue_npc_death(cs, victim);
    if (const auto state = character_states_.snapshot(client_key))
        credit_kill(cs, cs.addr, client_key, *state, strike, victim);
}

void GameServer::pet_defends(const std::string& client_key, uint64_t attacker) {
    auto* client = clients_.find(client_key);
    if (!client || !client->active_pet || !attacker) return;
    auto& pet = *client->active_pet;
    // A player's blow (`note_player_harm`) is answered only on one the owner may harm back (`pet_player_foe`).
    if (!npc_combat().find(attacker) && !pet_player_foe(*client, client_key, attacker)) return;
    const auto* fight = npc_aggro_.find(attacker);
    if (!aoc::world::pet_defend(pet.orders, attacker,
                              fight ? fight->began : std::chrono::steady_clock::time_point{})) return;
    spdlog::info("[Pet] {} answers an attack on {}", pet.name, client_key);
}

void GameServer::phase_out_returns_pet(ClientState& cs, const std::string& client_key, ClientState::ActivePet& pet,
                                       std::chrono::steady_clock::time_point until) {
    const auto quarry = pet.orders.target;
    // The drop goes first: Follow takes the pet off its quarry's map itself
    // (`drop_target`), so a drop after it found nobody holding the pet and set
    // no ignore (round 4, 18:27:40: "0 creature(s) drop it" while gm-2 held it).
    const auto dropped = phase_out_drops_aggro(aoc::world::pet_hate_key(client_key), until);
    handle_pet_command(cs, client_key, aoc::world::PetCommandAbilities::kFollow, false);
    const auto* mob = quarry ? npc_combat().find(quarry) : nullptr;
    spdlog::info("[Pet] {} Phase Out: {} returns to follow, {} creature(s) drop it for {:.1f}s", pet.name,
                 mob ? fmt::format("leaves {},", mob->id) : std::string("no fight,"), dropped,
                 std::chrono::duration<double>(until - std::chrono::steady_clock::now()).count());
}

void GameServer::handle_server_send_pet_command(ClientState& cs, const std::string& client_key, const uint8_t* data,
                                                size_t pos, size_t payload_bits, const char* via) {
    // The head is the button the client pressed and the tail the ability it
    // fires, both read where the captured bunches put them
    // (src/world/pet_command_wire.h). A head no button of ours owns is the
    // client casting one of the pet's abilities through this RPC too, which
    // the Guardian's stomp does (emu-20261004-125706.log:90117).
    const auto in = aoc::world::pet_command_in(data, pos, payload_bits);
    const auto ability = in.is_command ? aoc::world::pet_command_ability(in.command) : in.ability;
    const auto* named = ability ? ability_catalog().find(ability) : nullptr;
    std::string head;
    for (size_t i = 0; i < 64 && i * 8 < payload_bits; ++i)
        head += fmt::format("{:02x}{}", data[(pos >> 3) + i], i + 1 < 64 ? " " : "");
    // The RPC names no bar slot: a press of the server's pet bar (bank
    // kPetBar, type 8) and of a button dragged out of the spellbook send the
    // same bits. The stored bar says where a dragged one sits; one on no
    // stored slot came from the pet bar (or the spellbook itself).
    const auto slots = pet_command_slots(client_key, in.command, ability);
    const auto from = slots.empty() ? std::string("on no stored slot: the pet bar or the spellbook")
                                    : "stored at " + slots;
    if (via)
        spdlog::info("[Pet] pet bar press {} via {}", named ? named->name : "?", via);
    else if (in.is_command)
        spdlog::info("[Pet] pet command {} ({:#x}) from client {}, {}", named ? named->name : "?", in.command,
                     client_key, from);
    else if (in.ability_only && named)
        spdlog::info("[Pet] pet ability {} from client {}, {}", named->name, client_key, from);
    else
        spdlog::info("[Pet] pet command ? from client {}", client_key);
    spdlog::info("[Pet] {} sent ServerSendPetCommand ({} bits): {} -> {}", client_key, payload_bits, head,
                 named ? named->name : std::string("no known pet command in it"));
    // A dead owner orders nothing (develop's ServerSendPetCommand rule, issue
    // of the corpse casting Recreate or Cleanse on itself).
    if (refused_while_dead(cs, client_key, "command a pet")) return;
    // Unit-frame mouseover healing (#1428): when Hover Casting is on, resolve either the
    // live ServerSetHoverTargetGuid (pawn 181) or the command's own TargetData.TargetGuid
    // into trigger_target_override for the duration of this command/kit press.
    auto previous_override = std::move(cs.trigger_target_override);
    if (hover_casting_enabled(cs)) {
        if (cs.hover_target_guid)
            cs.trigger_target_override = resolve_character_guid_target(cs, client_key, *cs.hover_target_guid);
        if (!cs.trigger_target_override) {
            if (const auto decoded = aoc::protocol::emit::PetCommandCodec::read(data, pos, payload_bits);
                decoded && decoded->target.guid != std::array<uint32_t, 4>{})
                cs.trigger_target_override = resolve_character_guid_target(cs, client_key, decoded->target.guid);
        }
    }
    struct RestorePetTarget {
        std::optional<aoc::protocol::emit::FIntrepidNetworkGUID>& slot;
        std::optional<aoc::protocol::emit::FIntrepidNetworkGUID> previous;
        ~RestorePetTarget() { slot = std::move(previous); }
    } restore_pet_target{cs.trigger_target_override, std::move(previous_override)};
    if (ability && !handle_pet_command(cs, client_key, ability)) handle_pet_ability_use(cs, client_key, ability);
}

std::string GameServer::pet_command_slots(const std::string& client_key, uint64_t command, uint64_t ability) {
    const auto state = character_states_.snapshot(client_key);
    if (!state) return {};
    std::string out;
    for (const auto& slot : stored_.bar(state->identity.id)) {
        if (!(command && slot.pet_command_id == command) && !(ability && slot.ability_id == ability)) continue;
        out += fmt::format("{}bank {} slot {} type {}", out.empty() ? "" : ", ", slot.bank, slot.slot,
                           static_cast<unsigned>(slot.use_type));
    }
    return out;
}

bool GameServer::handle_pet_command(ClientState& cs, const std::string& client_key, uint64_t ability_id,
                                    bool spot_in_last_trigger) {
    using Commands = aoc::world::PetCommandAbilities;
    constexpr auto kDismiss = Commands::kDismiss, kFollow = Commands::kFollow,
                   kStay = Commands::kStay, kSic = Commands::kSic,
                   kGoto = Commands::kGotoLocation, kPassive = Commands::kPassiveStance;
    const auto command = aoc::world::pet_command_from_ability(ability_id);
    if (command == aoc::world::PetCommandKind::Unknown) return false;
    if (!cs.active_pet) {
        spdlog::info("[Pet] {} commanded a pet they do not have", client_key);
        return true;
    }
    auto& pet = *cs.active_pet;
    if (ability_id == kDismiss) {
        // Taking the effect off is what puts the pet away: `settle_pets`
        // sees nothing standing on the next pass and closes the actor.
        // Nothing here touches the actor directly, so a dismiss and an
        // effect that simply ran out take exactly the same path.
        take_pet_summon_off(client_key, pet.effect_id);
        spdlog::info("[Pet] {} dismissed {}", client_key, pet.name);
        return true;
    }

    // An order that sends the pet somewhere ends Guard or Brace first (Keith,
    // round 33: "sending attack command doesn't break out and end brace
    // either"); a braced pet told to Sic used to stay where it stood.
    if ((ability_id == kFollow || ability_id == kGoto || ability_id == kSic) && pet_holds_ground(pet))
        release_pet_hold(cs, client_key, pet, ability_catalog().label(ability_id).c_str());
    // Any other order or stance stands a sitting pet up (round 41).
    else if (pet_holds_ground(pet, true))
        release_pet_hold(cs, client_key, pet, ability_catalog().label(ability_id).c_str(), true);
    // Any order but a stance ends a heal (`pet_heals`) and a kit press it was
    // running to use (`run_queued_kit`); Sic below may start a heal.
    if (ability_id == kFollow || ability_id == kStay || ability_id == kGoto || ability_id == kSic ||
        ability_id == kPassive) {
        pet.heal_target.clear();
        pet.heal_pet_actor = 0;
        pet.heal_waiting = false;
        pet.queued_kit.reset();
    }
    if (command == aoc::world::PetCommandKind::Follow) {
        const auto old_target = pet.orders.target;
        const auto* fight = npc_aggro_.find(old_target);
        aoc::world::apply_pet_command(pet.orders, command, 0, 0,
                                    fight ? fight->began : std::chrono::steady_clock::time_point{});
        // Retail Summoner_PetCommand_Follow only recalls the pet and abandons auto-reengage
        // for this encounter; it does NOT wipe mob threat or cancel in-flight swings (#2073).
        // Phase Out drops pet aggro separately in phase_out_returns_pet.
        pet.go_to.reset();
    } else if (command == aoc::world::PetCommandKind::Stay) {
        aoc::world::apply_pet_command(pet.orders, command, 0, 0);
        pet.go_to.reset();
    } else if (command == aoc::world::PetCommandKind::GoTo) {
        std::optional<aoc::world::PetSpot> spot;
        if (spot_in_last_trigger && cs.last_trigger_has_location)
            spot = aoc::world::PetSpot{cs.last_trigger_x, cs.last_trigger_y, cs.last_trigger_z};
        aoc::world::apply_pet_go_to(pet.orders, pet.go_to, spot);
    }
    else if (ability_id == kSic)  {
        const auto* summon = effect_records().find_by_id(pet.effect_id);
        uint64_t hostile = 0;
        // An explicit mouseover/command friendly override heals that ally even while an enemy
        // mob stays selected in active_target (#1428).
        if (summon && summon->name == "Summoner_Pet_Mystic"
            && cs.trigger_target_override && cs.trigger_target_override->is_valid()) {
            pet.heal_target = selected_friend(cs);
            if (!pet.heal_target.empty()) {
                spdlog::info("[Pet] {} is set on {} via hover/command target: it heals them from range",
                             pet.name, pet.heal_target);
            } else {
                pet.heal_pet_actor = selected_friendly_pet(cs);
                if (pet.heal_pet_actor)
                    spdlog::info("[Pet] {} is set on pet {:#x} via hover/command target: it heals them from range",
                                 pet.name, pet.heal_pet_actor);
            }
        }
        if (pet.heal_target.empty() && !pet.heal_pet_actor) {
            hostile = pet_hostile_selection(cs, client_key);
            // Which mob, by name: the owner's selection, nothing else (round 32's
            // "wrong goblin" was the plan's `!cast ... nearest` picking it). A
            // hostile player is one too (`pet_pvp`).
            if (const auto foe = pet_foe_body(cs, client_key, hostile))
                spdlog::info("[Pet] {} is set on {}, its owner's selection", pet.name, foe->id);
            // A Mystic set on a friend (player or allied pet, #1941) heals them from range.
            if (!hostile && summon && summon->name == "Summoner_Pet_Mystic") {
                pet.heal_target = selected_friend(cs);
                if (pet.heal_target.empty()) pet.heal_pet_actor = selected_friendly_pet(cs);
                spdlog::info("[Pet] {} is set on {}: {}", pet.name,
                             !pet.heal_target.empty() ? pet.heal_target
                                 : (pet.heal_pet_actor ? fmt::format("pet {:#x}", pet.heal_pet_actor)
                                                       : std::string("nobody it can heal")),
                             (!pet.heal_target.empty() || pet.heal_pet_actor)
                                 ? std::string("it heals them from range")
                                 : fmt::format("selection {:#x} is no mob, no player, and no allied pet",
                                               cs.active_target.ObjectId));
            }
        }
        aoc::world::apply_pet_sic(pet.orders, hostile, !pet.heal_target.empty());
        if (!hostile && pet.heal_pet_actor) {
            pet.orders.healing = true;
            pet.orders.staying = false;
        }
    }
    else {
        aoc::world::apply_pet_command(pet.orders, command, 0, 0);
        if (command == aoc::world::PetCommandKind::AggressiveStance ||
            command == aoc::world::PetCommandKind::DefensiveStance ||
            command == aoc::world::PetCommandKind::PassiveStance)
            cs.pet_stances.remember(pet.kind, pet.orders.stance);
    }
    spdlog::info("[Pet] {} is {} and {}", pet.name,
                 pet.orders.stance == ClientState::PetStance::Passive ? "passive"
                     : pet.orders.stance == ClientState::PetStance::Assist ? "assisting" : "defending",
                 pet.orders.target ? "fighting" : pet.orders.staying ? "staying" : "following");
    send_pet_command_state(cs, client_key, ability_id);
    return true;
}

uint64_t GameServer::pet_quarry_of(ClientState& cs) {
    const auto selected = cs.active_target.ObjectId;
    if (!selected) return 0;
    const auto* mob = npc_combat().find(selected);
    return mob && mob->alive() ? selected : 0;
}

uint64_t GameServer::pet_hostile_selection(ClientState& cs, const std::string& client_key) {
    if (const auto mob = pet_quarry_of(cs)) return mob;
    if (!aoc::live_rates::pet_pvp_on()) return 0;
    const auto player = selected_hostile_player(cs, client_key);
    // The actor the effect world knows the player by (`player_stand_in`), which a blow on them names.
    const auto body = player ? player_stand_in(*player) : std::nullopt;
    return body && pet_player_foe(cs, client_key, body->actor_guid) ? body->actor_guid : 0;
}

std::optional<GameServer::ZonePlayer> GameServer::pet_player_foe(const ClientState& owner, const std::string& owner_key,
                                                                 uint64_t actor) {
    if (!actor || !aoc::live_rates::pet_pvp_on()) return std::nullopt;
    const auto key = client_of_actor(actor);
    if (!key || *key == owner_key) return std::nullopt;
    const auto* other = clients_.find(*key);
    if (!other || other->phase < ClientState::CONNECTED || !other->position_current) return std::nullopt;
    // Dead, or stealthed to observers (`is_stealthed_to_observers`, the predicate behind the bInStealth bit other
    // players' clients get, so the owner has lost them from selection too): no foe. Asked at every chase step, swing
    // and landing, so a player who stealths is dropped, and never newly taken by Sic, Assist or Defensive.
    const auto hidden = character_states_.read(*key, [](const aoc::world::Character& c) {
        return c.dead() || aoc::world::is_stealthed_to_observers(c.standing_effects(aoc::world::EffectClock::now()));
    });
    if (!hidden || *hidden) return std::nullopt;
    const auto& at = *other->position_current;
    ZonePlayer player{*key, other->char_id, actor, at[0], at[1], at[2]};
    // The owner's own rule for the player (`selected_hostile_player`): Harm by the pair rule, never a party member.
    const auto permissions = pair_permissions(owner.char_id, actor, false, {}, true).value_or(0);
    if (!aoc::world::selection_is_hostile(permissions, shares_party(owner, owner_key, player))) return std::nullopt;
    return player;
}

std::optional<aoc::world::NpcCombatant> GameServer::pet_foe_body(const ClientState& owner, const std::string& owner_key,
                                                                 uint64_t actor) {
    if (!actor) return std::nullopt;
    if (const auto* mob = npc_combat().find(actor)) {
        if (mob->alive()) return *mob;
        return std::nullopt;
    }
    const auto player = pet_player_foe(owner, owner_key, actor);
    if (!player) return std::nullopt;
    return player_stand_in(*player);
}

std::optional<aoc::protocol::emit::ObjectReference> GameServer::pet_target_reference(const std::string& viewer_key,
                                                                                     uint64_t actor) {
    // As a creature's swing names a player (`send_npc_ability`): the viewer's own capsule, else the struck primitive.
    if (const auto key = client_of_actor(actor); key && *key == viewer_key) {
        if (const auto capsule = cast_target_capsules_.own_capsule(viewer_key, pawn_reference(viewer_key))) return capsule;
        return pawn_reference(viewer_key);
    }
    if (const auto primitive = hit_target_primitive(viewer_key, actor))
        return aoc::protocol::emit::ObjectReference{primitive->ObjectId, primitive->ServerId, primitive->Randomizer};
    return std::nullopt;
}

void GameServer::show_pet_swing(const ClientState::ActivePet& pet, const std::string& owner_key, uint32_t key,
                                uint32_t replaced, const aoc::protocol::emit::ActiveAbility& use,
                                const aoc::abilities::CastSectionCatalog::Montage* montage, uint64_t named_target,
                                const std::optional<std::array<uint64_t, 2>>& active_targets) {
    namespace emit = aoc::protocol::emit;
    if (!aoc::live_rates::pet_pvp_on()) return;
    const auto component = pet_part(pet.actor, kPetAbilityComponent);
    const emit::ObjectReference on{component.ObjectId, component.ServerId, component.Randomizer};
    const auto combat = pet_part(pet.actor, kPetCombatInfo);
    for (auto& [viewer_key, viewer] : clients_) {
        if (viewer_key == owner_key || viewer.bot || viewer.phase < ClientState::CONNECTED) continue;
        const auto view = viewer.pet_actor_views.find(pet.actor.ObjectId);
        if (view == viewer.pet_actor_views.end() || !view->second.opened || view->second.retiring) continue;
        auto one = use;
        if (named_target) {
            one.targets.clear();
            if (const auto reference = pet_target_reference(viewer_key, named_target)) one.targets = {*reference};
        }
        try {
            if (montage) one.montage = montage_reference(viewer, viewer.addr, viewer_key, *montage);
            emit::BunchWriter block;
            // The throw's ActiveTargets on the pet's CombatInfo, ahead of the use, as the owner's are and as a
            // creature's go to each watcher (`send_npc_ability`): NPCCombatInfo handle 7, each slot named as this
            // connection holds it (`combat_actor_reference`; MountLinkCodec::kActiveTargets cites the layout). An
            // unchanged pair is not sent again.
            std::optional<std::array<uint64_t, 2>> named;
            if (active_targets) {
                const auto slot = [&](uint64_t actor) {
                    const auto ref = actor ? combat_actor_reference(viewer_key, actor) : std::nullopt;
                    return ref ? emit::MountLinkCodec::Reference{ref->ObjectId, ref->ServerId, ref->Randomizer}
                               : emit::MountLinkCodec::Reference{};
                };
                const auto offensive = slot((*active_targets)[0]), defensive = slot((*active_targets)[1]);
                named = std::array<uint64_t, 2>{offensive.object_id, defensive.object_id};
                if (view->second.targets_sent == named) named.reset();
                else {
                    const auto names = emit::MountLinkCodec::active_targets(
                        {combat.ObjectId, combat.ServerId, combat.Randomizer}, offensive, defensive);
                    block.write_bit_range(names.data(), 0, names.bit_pos());
                }
            }
            const auto swing = emit::ActiveAbilityCodec::monster_ability(on, key, replaced, use.server_instance_id, one);
            block.write_bit_range(swing.data(), 0, swing.bit_pos());
            if (send_reliable_blocks(viewer, viewer.addr, viewer_key,
                                     viewer.population_channels.channel_of(pet.actor.ObjectId), block)
                && named)
                view->second.targets_sent = named;
        } catch (const std::exception& error) {
            // This viewer's only: a montage export not through on its connection yet.
            spdlog::warn("[Pet] {}'s swing was not built for {}: {}", pet.name, viewer_key, error.what());
        }
    }
}

bool GameServer::take_pet_summon_off(const std::string& client_key, uint64_t effect_id) {
    const auto actor = character_actor(client_key);
    if (!actor) return false;
    const auto held = effects().standing_effect(actor, effect_id);
    return held && effects().take_off(actor, *held);
}

void GameServer::dismiss_pet(ClientState& cs, const std::string& client_key, const std::string& why) {
    if (!cs.active_pet) return;
    const auto pet = *cs.active_pet;
    if (cs.pending_vessel && cs.pending_vessel->actor == pet.actor.ObjectId) cs.pending_vessel.reset();
    close_pet_actor_views(pet.actor.ObjectId);
    pet_effects_.unbind(pet.actor.ObjectId);
    cs.active_pet.reset();
    if (!send_pawn_blocks(cs, cs.addr, client_key,
                          aoc::protocol::emit::MountLinkCodec::combat_pets(interact_info_guid(client_key), {}, 0)))
        spdlog::warn("[Pet] {}'s PetArray could not be emptied", client_key);
    if (!send_channel_close(cs, cs.addr, client_key, pet.channel, CloseKept::NotKept))
        spdlog::warn("[Pet] {}'s channel {} could not be closed", pet.name, pet.channel);
    spdlog::info("[Pet] {} taken away from {}: {}", pet.name, client_key, why);
}

void GameServer::handle_item_activation(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                            const uint8_t* data, size_t bit_count, size_t pos) {
    namespace emit = aoc::protocol::emit;
    using aoc::items::EquipmentService;
    if (refused_while_dead(cs, client_key, "equip or unequip")) return;
    emit::ItemActivationWire request;
    try { request = emit::ItemActivationCodec::decode(data, bit_count, pos); }
    catch (const std::exception& ex) { spdlog::warn("[ItemActivation] Undecodable request from {}: {}", client_key, ex.what()); return; }
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    const bool from_equipment = request.storage == static_cast<uint8_t>(emit::ItemActivationCodec::Location::Equipment);
    // A quest item is never put on: it lives in the quest storage only (docs/inventory-domain.md "Quest items").
    if (request.storage == static_cast<uint8_t>(emit::ItemActivationCodec::Location::Quest)) {
        spdlog::info("[ItemActivation] {} activated quest storage slot {}: a quest item is not equipped",
                     state->identity.id, request.slot);
        return;
    }
    if (!from_equipment && request.storage != static_cast<uint8_t>(emit::ItemActivationCodec::Location::Backpack)) {
        spdlog::info("[ItemActivation] {} activated storage {} slot {}: not an inventory container", state->identity.id,
                     static_cast<unsigned>(request.storage), request.slot);
        return;
    }
    if (request.slot < 0) return;
    // The slot lock of a trade (docs/player-trade.md:3316-3335): an item in the offer of the player's trade is neither put on nor taken off, and the request gets no reply, as every
    // activation that is refused gets none (the status line below). The request names the item it means and activate_item moves no other: it refuses an empty id and an id that is not
    // the slot's (src/items/equipment_service.cpp:948, :955, :959), so the id asked about here is the one that would move. Asked before the harvest below is settled: a refused request settles nothing.
    if (trade_service_.offered(client_key, request.expected_item)) {
        spdlog::info("[ItemActivation] {} {} {} slot {} (requested {}): the item is in the offer of its trade; ignored", state->identity.id,
                     from_equipment ? "unequip" : "equip", request.expected_item, request.slot, request.requested_equip_slot);
        return;
    }
    // A harvest already due is paid with the tool it began with still worn
    // (game_server_gathering.inl, docs/durability.md "Tools").
    settle_due_harvest(cs, addr, client_key);
    try {
        const auto result = postgres_inventory().with_reason({aoc::storage::pg::ItemReason::ItemUse}, [&] {
            return equipment_service().activate_item(state->identity.id, state->identity.class_name,
                kBackpackStorage.capacity, from_equipment, static_cast<uint32_t>(request.slot), request.expected_item,
                request.requested_equip_slot);
        });
        spdlog::info("[ItemActivation] {} {} {} slot {} (requested {}): status {}", state->identity.id,
                     from_equipment ? "unequip" : "equip", request.expected_item.substr(0, 8), request.slot,
                     request.requested_equip_slot, static_cast<unsigned>(result.status));
        if (result.status != EquipmentService::StorageError::Success) {
            // A refused activation gets no reply, and the client may have moved the item on its own side (#326):
            // it re-syncs from re-delivered containers (docs/storage-events-wire.md:141-149), the same fallback
            // the failed storage change below takes.
            cs.equipment_restore_sent = false;
            return;
        }
        aoc::net::world_state::CharacterEquipmentSync{character_states_, &equipment_service()}.apply(state->identity.id, result.inventory);
        resend_known_abilities(cs, addr, client_key, result.inventory);
        if (!send_storage_change(cs, addr, client_key, result.previous, result.inventory, "", "ItemActivation")) // no instigating client
            cs.equipment_restore_sent = false; // fall back to re-delivering the containers
        else deliver_resource_bags(cs, addr, client_key, result.inventory, "ItemActivation", false);
        replicate_mount_cosmetics(cs, addr, client_key, result.inventory);
        // A sport cast or fight whose rod or lure just came off ends now (docs/sport-fishing.md R15).
        sport_fishing_gear_changed(cs, client_key, result.previous, result.inventory);
        // So does a harvest whose tool just came off or was replaced: it
        // would otherwise pay and never wear the tool (docs/durability.md).
        gathering_gear_changed(cs, addr, client_key, result.inventory);
        // A right-click (or double-click) on a tool in the backpack puts
        // it on through here, not through a storage event: the crafting
        // tutorials' "Equip a Tool" waits for it too (live 2026-10-01:
        // kenwaysmage's five FTUE tools all went on this way and 1442's
        // objective stayed 0/1).
        story_tool_put_on(cs, client_key, result.previous, result.inventory);
        destiny_relay_.equipment_changed(client_key, result.previous, result.inventory);   // the Destinies' Equip tasks
    } catch (const std::exception& ex) {
        spdlog::error("[ItemActivation] Applying activation for {} failed: {}", state->identity.id, ex.what());
    }
}

void GameServer::replicate_mount_cosmetics(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                               const aoc::items::InventorySnapshot& inventory) {
    namespace emit = aoc::protocol::emit;
    using aoc::items::EquipSlot;
    // In the codec's order: ground, aquatic, flying (handles 44, 47, 50).
    static constexpr std::array<EquipSlot, 3> kSlots{EquipSlot::GroundMountCosmetic,
                                                     EquipSlot::AquaticMountCosmetic,
                                                     EquipSlot::FlyingMountCosmetic};
    emit::MountCosmeticCodec::Worn now{};
    for (size_t i = 0; i < kSlots.size(); ++i)
        if (const auto it = inventory.equipment.find(kSlots[i]); it != inventory.equipment.end())
            now[i] = it->second.variant.item_id;
    const auto held = cs.mount_cosmetics_told.value_or(emit::MountCosmeticCodec::Worn{});
    const auto stream = emit::MountCosmeticCodec::properties(held, now);
    if (!stream.bit_pos()) {
        cs.mount_cosmetics_told = now;
        return;
    }
    // PlayerInfo, stably named at bootstrap: the player block's base + 21
    // (net/emberspring_service.h, `player_info_guid`).
    if (!send_pawn_blocks(cs, addr, client_key,
                          emit::WorldAttunementsCodec::player_info_block(allocate_player_block(client_key).base + 21,
                                                                         stream))) {
        spdlog::warn("[Mount] The mount cosmetics {} wears could not be told to its PlayerInfo", client_key);
        return;
    }
    cs.mount_cosmetics_told = now;
    for (size_t i = 0; i < now.size(); ++i) {
        if (held[i] == now[i]) continue;
        const auto* cosmetic = mount_catalog().cosmetic(now[i]);
        spdlog::info("[Mount] {}'s PlayerInfo is told slot {} holds {} (handle {})", client_key,
                     static_cast<unsigned>(kSlots[i]),
                     now[i] ? (cosmetic ? cosmetic->display_name : fmt::format("{:#x}", now[i])) : "nothing",
                     emit::MountCosmeticCodec::kHandles[i]);
    }
}

void GameServer::tell_mount_cosmetics_at_login(ClientState& cs, const sockaddr_in& addr, const std::string& client_key) {
    if (cs.mount_cosmetics_told || !cs.chat_welcome_sent) return;
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(state->identity.id); }
    catch (const std::exception& ex) {
        spdlog::warn("[Mount] Inventory of {} not read for its mount cosmetics: {}", state->identity.name, ex.what());
    }
    if (!inventory) {
        cs.mount_cosmetics_told = aoc::protocol::emit::MountCosmeticCodec::Worn{};
        return;
    }
    replicate_mount_cosmetics(cs, addr, client_key, *inventory);
    // Told or not, login is over: a send that failed is retried by the
    // next equip, which sends whatever still differs.
    if (!cs.mount_cosmetics_told) cs.mount_cosmetics_told = aoc::protocol::emit::MountCosmeticCodec::Worn{};
}

aoc::protocol::emit::StorageEventReplies GameServer::storage_event_replies(const ClientState& cs, const std::string& client_key) {
    const auto block = allocate_player_block(client_key);
    auto bag_guid = [&](aoc::items::EquipSlot bag) { return resource_bag_storage_guid(cs, bag).value_or(0); };
    return aoc::protocol::emit::StorageEventReplies({{block.pawn + kBackpackStorage.index + 1, 0, 0},
                                                     {block.pawn + kEquipmentStorage.index + 1, 0, 0},
                                                     {{{bag_guid(aoc::items::EquipSlot::ResourceBag), 0, 0},
                                                       {bag_guid(aoc::items::EquipSlot::ResourceBag1), 0, 0},
                                                       {bag_guid(aoc::items::EquipSlot::ResourceBag2), 0, 0}}},
                                                     {block.pawn + kQuestStorage.index + 1, 0, 0}});
}

bool GameServer::send_storage_change(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                         const aoc::items::InventorySnapshot& before, const aoc::items::InventorySnapshot& after,
                         const std::string& instigating_client, const char* tag, bool grant_toast,
                         const std::string& transaction, bool batch) {
    namespace emit = aoc::protocol::emit;
    std::vector<emit::ItemStorageEventWire> events;
    try {
        events = storage_event_replies(cs, client_key).events(before, after, instigating_client);
        // ServerStartCraft's ClientTransactionId, echoed on the Adds it caused (docs/crafting-wire.md).
        if (!transaction.empty())
            for (auto& event : events)
                if (event.event_type == static_cast<uint8_t>(emit::ItemStorageEventCodec::EventType::Add))
                    event.transaction_ids = {transaction};
        if (grant_toast) {
            const bool merge = loot_toast_merge_enabled();
            auto qualifies = [](const emit::ItemStorageEventWire& event) {
                return event.event_type == static_cast<uint8_t>(emit::ItemStorageEventCodec::EventType::Add) &&
                       event.item && !event.targets.empty() && !event.targets[0].slots.empty();
            };
            // (item_id, quality) -> the representative event's index and
            // its running delta total. A grant's Add events are few (a
            // stack fill plus a spillover cell at most), so a linear scan
            // beats pulling in a map for it.
            struct Group { uint64_t item_id; uint32_t quality; size_t index; uint32_t total; };
            std::vector<Group> groups;
            if (merge) {
                for (size_t i = 0; i < events.size(); ++i) {
                    if (!qualifies(events[i])) continue;
                    const auto item_id = events[i].item->instance.variant.item_id;
                    const auto quality = events[i].item->quality;
                    const auto added = events[i].targets[0].slots[0].quantity;
                    auto existing = std::find_if(groups.begin(), groups.end(), [&](const Group& g) {
                        return g.item_id == item_id && g.quality == quality;
                    });
                    if (existing != groups.end()) existing->total += added;
                    else groups.push_back({item_id, quality, i, added});
                }
            }
            for (size_t i = 0; i < events.size(); ++i) {
                auto& event = events[i];
                if (!qualifies(event)) continue;
                uint32_t added = event.targets[0].slots[0].quantity; // the delta, not ItemData's total
                if (merge) {
                    auto rep = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.index == i; });
                    if (rep == groups.end()) continue; // a later event of an already-toasted group: no block at all
                    added = rep->total;
                }
                try {
                    const auto item_id = event.item->instance.variant.item_id;
                    const auto& definition = design_catalogs().definitions.at(item_id);
                    if (definition.display_name.empty())
                        throw std::invalid_argument("Item definition has no display name");
                    const auto rarity = design_catalogs().definitions.rarity(item_id, event.item->quality);
                    // One toast block and one text rule for every
                    // "Acquired" (ItemStorageEventCodec::loot_text): a
                    // single item closes "]</>", a stack "] </>x<n>".
                    emit::LootCalloutWire callout;
                    callout.type = emit::LootCalloutWire::kLoot;
                    callout.text = emit::ItemStorageEventCodec::loot_text(
                        emit::ItemStorageEventCodec::loot_verb(callout.type),
                        emit::ItemStorageEventCodec::rarity_style(rarity), item_id, event.item->quality,
                        event.item->durability, definition.display_name, added);
                    callout.quantity = added;
                    callout.ticks = fdatetime_now_ticks();
                    event.loot = std::move(callout);
                } catch (const std::exception& ex) {
                    spdlog::info("[{}] No loot-toast text for item {:#x}: {}", tag,
                                 event.item->instance.variant.item_id, ex.what());
                }
            }
        }
    } catch (const std::exception& ex) {
        spdlog::warn("[{}] Change of {} cannot be described as storage events: {}", tag, after.owner_id, ex.what());
        return false;
    }
    return send_storage_events(cs, addr, client_key, events, tag, after.owner_id, batch);
}

bool GameServer::send_storage_events(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                         const std::vector<aoc::protocol::emit::ItemStorageEventWire>& events, const char* tag,
                         const std::string& owner_id, bool batch) {
    namespace emit = aoc::protocol::emit;
    std::vector<emit::BunchWriter> encoded;
    try {
        // One 240 for the whole change (a claimed roll, docs/crafting-wire.md) instead of a 236 per event -- or as many as
        // the reliable payload cap asks for (#1767: one 240 of 39 Adds passed it, and the throw left the claim half done).
        if (batch)
            encoded = emit::ItemStorageEventCodec::encode_batches(events, [](const emit::BunchWriter& parameters) {
                return controller_rpc_block(emit::ItemStorageEventCodec::kBatchedField, parameters).bit_pos() <=
                       emit::ReliableActorFragments::kMaxPayloadBits;
            });
        else for (const auto& event : events) encoded.push_back(emit::ItemStorageEventCodec::encode(event));
    } catch (const std::exception& ex) {
        spdlog::warn("[{}] Change of {} cannot be described as storage events: {}", tag, owner_id, ex.what());
        return false;
    }
    for (const auto& parameters : encoded) {
        // False, never a throw, as every caller reads it: an event past the cap alone is refused by the encoder.
        std::optional<size_t> sent;
        try {
            sent = send_controller_rpc(cs, addr, client_key, batch ? emit::ItemStorageEventCodec::kBatchedField : kClientReceiveStorageEvent, parameters);
        } catch (const std::exception& ex) {
            spdlog::warn("[{}] Storage event to {} cannot be sent: {}", tag, client_key, ex.what());
        }
        if (!sent) {
            spdlog::warn("[{}] Storage event to {} could not be sent", tag, client_key);
            return false;
        }
    }
    spdlog::info("[{}] {} storage events sent to {}", tag, encoded.size(), owner_id);
    return true;
}

void GameServer::handle_storage_event(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                          const uint8_t* data, size_t bit_count, size_t pos) {
    namespace emit = aoc::protocol::emit;
    using aoc::items::EquipmentService;
    emit::ItemStorageEventWire event;
    const size_t payload_start = pos;
    try { event = emit::ItemStorageEventCodec::decode(data, bit_count, pos); }
    catch (const std::exception& ex) { spdlog::warn("[StorageEvent] Undecodable request from {}: {}", client_key, ex.what()); return; }
    // The slot lock of a trade (docs/player-trade.md:3295-3315): a request that names an item instance in the offer of the player's trade -- to move, split, destroy, equip or send
    // it, wherever it is going -- is refused with SlotLockedByTransaction, the request echoed with that status. It is asked of the decoded event alone, before any component is
    // asked whether the request is its own, and reads no character: the offer is the trade service's.
    for (const std::string& named : aoc::net::storage_event_items(event))
        if (trade_service_.offered(client_key, named)) {
            refuse_storage_event(cs, addr, client_key, data, bit_count, payload_start, event, EquipmentService::StorageError::SlotLockedByTransaction);
            return;
        }
    // A request that names the container of a stabled vehicle of this connection -- the Caravan Master's window, "Pack Crates": a crate between the warehouse's crate tab, or the character's back, and the
    // vehicle's store -- is that component's (docs/caravans.md M7.4 slice 5 part 2), asked BEFORE the warehouse's: a request that names a crate tab names a warehouse component too, and the warehouse's
    // path refused it as "not a container of the character's" (the live round of 2026-10-03). Answered there, the crate moved or the request echoed with its reason.
    if (crate_packing_.storage_event(client_key, event)) return;
    // A warehouse's container as source or target (docs/warehouse.md, warehouse.inl): the service decides, every
    // other event goes the way it always has.
    if (warehouse_service_ && warehouse_service_->names_component(client_key, event)) {
        warehouse_service_->on_storage_event(client_key, event);
        return;
    }
    // A request that names the crate container of a trade wagon -- the crate on the back into the wagon's store, or out of it -- is the wagon's
    // (docs/caravans.md M7.3): answered there, the crate moved or the request echoed with its reason. Every other request, the player's own
    // containers', is the code below and is not touched.
    if (caravans_.storage_event(cs, client_key, event)) return;
    const auto state = character_states_.snapshot(client_key);
    if (!state) return;
    // A crate between the back and a boat's fish tank (boats.inl,
    // docs/boats.md 5.9): the tank's StorageComponent is the boat's.
    if (boat_storage_event(cs, addr, client_key, *state, event)) return;
    const auto block = allocate_player_block(client_key);
    struct ContainerRef { EquipmentService::StorageKind kind; aoc::items::EquipSlot bag; };
    auto kind_of = [&](const emit::FIntrepidNetworkGUID& guid) -> std::optional<ContainerRef> {
        if (guid.ObjectId == block.pawn + kBackpackStorage.index + 1) return ContainerRef{EquipmentService::StorageKind::Backpack, {}};
        if (guid.ObjectId == block.pawn + kEquipmentStorage.index + 1) return ContainerRef{EquipmentService::StorageKind::Equipment, {}};
        if (guid.ObjectId == block.pawn + kQuestStorage.index + 1) return ContainerRef{EquipmentService::StorageKind::Quest, {}};
        if (const auto bag = resource_bag_of_storage(cs, guid.ObjectId)) return ContainerRef{EquipmentService::StorageKind::ResourceBag, *bag};
        return std::nullopt;
    };
    auto status = EquipmentService::StorageError::InvalidEvent;
    std::optional<EquipmentService::MoveResult> applied;
    using EventType = emit::ItemStorageEventCodec::EventType;
    const auto from = kind_of(event.source.storage);
    const auto to = event.targets.size() == 1 ? kind_of(event.targets[0].storage) : std::nullopt;
    // Destroying an item is a Remove: the player dragged it out of the
    // window and let go of it over nothing. It names no source at all --
    // storage GUID 0 and no slots -- because the item leaves rather than
    // moves, so the container it leaves is the single target, and the
    // item itself rides along in the event (docs/inventory-domain.md).
    if (event.event_type == static_cast<uint8_t>(EventType::Remove)) {
        const bool corrupted_del = is_corrupted_for_service_refusal(client_key);
        const bool pvp_combat_del =
            aoc::balance::corruption_refuse_services_enabled() &&
            cs.pvp_combat.active(std::chrono::steady_clock::now());
        if (corrupted_del || pvp_combat_del) {
            send_player_callout(client_key, "You cannot destroy items while Corrupted or in PvP combat.");
            spdlog::info("[PvP][AntiLaunder] {} blocked from destroying item while {}",
                         state->identity.name, corrupted_del ? "Corrupted" : "in PvP combat");
            status = EquipmentService::StorageError::Failed;
        } else if (!to || event.targets[0].slots.size() != 1)
            status = EquipmentService::StorageError::InvalidContainer;
        else {
            const auto& leaving = event.targets[0].slots[0];
            const EquipmentService::StorageRemoval removal{to->kind, leaving.slot, leaving.instance_id,
                                                           leaving.quantity, to->bag};
            try {
                auto result = postgres_inventory().with_reason({aoc::storage::pg::ItemReason::Destroy}, [&] {
                    return equipment_service().destroy_item(state->identity.id, state->identity.class_name,
                                                            kBackpackStorage.capacity, removal);
                });
                status = result.status;
                if (status == EquipmentService::StorageError::Success) applied = std::move(result);
            } catch (const std::exception& ex) {
                spdlog::error("[StorageEvent] Destroying an item of {} failed: {}", state->identity.id, ex.what());
                status = EquipmentService::StorageError::Failed;
            }
        }
    }
    else if (!from || !to || event.source.slots.size() != 1 || event.targets[0].slots.size() != 1)
        status = EquipmentService::StorageError::InvalidContainer;
    else if (event.event_type != static_cast<uint8_t>(EventType::Move) &&
             event.event_type != static_cast<uint8_t>(EventType::Swap))
        status = EquipmentService::StorageError::InvalidEvent;
    else {
        // A storage event whose source or target is the equipment
        // container is a drag-based equip or unequip, same as
        // ServerActivateItem (handle_item_activation, :599); a dead
        // character equips or unequips nothing (361a9b72). That refusal
        // still owes a reply -- every other one here does
        // (docs/storage-events-wire.md: "Errors are still answered with
        // the request carrying the status") -- so it sets a status and
        // falls through to the reply below instead of returning past it.
        // `Failed` is a guess: no capture shows whether retail answers a
        // dead character's drag with this or `AccessDenied`
        // (client type layout).
        if ((from->kind == EquipmentService::StorageKind::Equipment || to->kind == EquipmentService::StorageKind::Equipment) &&
            refused_while_dead(cs, client_key, "equip or unequip"))
            status = EquipmentService::StorageError::Failed;
        else {
            // An equip or unequip by drag: a harvest already due is paid with
            // its tool still worn (game_server_gathering.inl).
            if (from->kind == EquipmentService::StorageKind::Equipment || to->kind == EquipmentService::StorageKind::Equipment)
                settle_due_harvest(cs, addr, client_key);
            EquipmentService::StorageMove move{from->kind, event.source.slots[0].slot, to->kind, event.targets[0].slots[0].slot,
                                               event.source.slots[0].instance_id, event.source.slots[0].quantity, from->bag, to->bag};
            if (event.event_type == static_cast<uint8_t>(emit::ItemStorageEventCodec::EventType::Swap)) {
                move.swap = true;
                move.target_instance_id = event.targets[0].slots[0].instance_id;
            }
            try {
                // A split mints one id for the new stack: drawn here, so the ledger books it as made from the stack it was split off.
                const auto split_id = random_item_instance_id();
                bool split_used = false;
                const auto mint = [&]() -> std::string {
                    if (split_used) return random_item_instance_id();
                    split_used = true;
                    return split_id;
                };
                aoc::storage::pg::ItemTag move_tag{aoc::storage::pg::ItemReason::Move};
                move_tag.from.emplace(split_id, move.instance_id);
                auto result = postgres_inventory().with_reason(std::move(move_tag), [&] {
                    return equipment_service().apply_move(state->identity.id, state->identity.class_name,
                                                          kBackpackStorage.capacity, move, mint);
                });
                status = result.status;
                if (status == EquipmentService::StorageError::Success) applied = std::move(result);
            } catch (const std::exception& ex) {
                spdlog::error("[StorageEvent] Applying move for {} failed: {}", state->identity.id, ex.what());
                status = EquipmentService::StorageError::Failed;
            }
        }
    }
    if (!applied) {
        refuse_storage_event(cs, addr, client_key, data, bit_count, payload_start, event, status);
    }
    auto describe = [](const std::optional<ContainerRef>& ref) -> std::string {
        if (!ref) return "?";
        if (ref->kind == EquipmentService::StorageKind::Equipment) return "equipment";
        if (ref->kind == EquipmentService::StorageKind::Backpack) return "backpack";
        if (ref->kind == EquipmentService::StorageKind::Quest) return "quest storage";
        return "bag " + std::to_string(static_cast<unsigned>(ref->bag));
    };
    if (event.event_type == static_cast<uint8_t>(EventType::Remove)) {
        const auto& leaving = event.targets.empty() || event.targets[0].slots.empty()
            ? emit::StorageSlotReference{} : event.targets[0].slots[0];
        spdlog::info("[StorageEvent] {} destroy {} from {} slot {} (qty {}): status {}",
                     state->identity.id, leaving.instance_id.empty() ? "?" : leaving.instance_id.substr(0, 8),
                     describe(to), leaving.slot, leaving.quantity, static_cast<unsigned>(status));
    } else
    spdlog::info("[StorageEvent] {} {} {} {} slot {} -> {} slot {} (qty {}): status {}",
                 state->identity.id, event.event_type == static_cast<uint8_t>(EventType::Swap) ? "swap" : "move",
                 event.source.slots.empty() ? "?" : event.source.slots[0].instance_id.substr(0, 8),
                 describe(from), event.source.slots.empty() ? 0u : event.source.slots[0].slot,
                 describe(to), event.targets.empty() || event.targets[0].slots.empty() ? 0u : event.targets[0].slots[0].slot,
                 event.source.slots.empty() ? 0u : event.source.slots[0].quantity, static_cast<unsigned>(status));
    if (!applied) return;
    // The move is already saved (equipment_service().apply_move/destroy_item
    // committed above); a sync that throws here must not leave the receive
    // thread the way handle_item_activation's identical call is guarded at
    // line 620. Falling back to a re-delivery covers what the client is
    // never told about this move.
    try {
        aoc::net::world_state::CharacterEquipmentSync{character_states_, &equipment_service()}.apply(state->identity.id, applied->inventory);
        resend_known_abilities(cs, addr, client_key, applied->inventory);
        if (!send_storage_change(cs, addr, client_key, applied->previous, applied->inventory, event.instigating_client, "StorageEvent"))
            cs.equipment_restore_sent = false; // fall back to re-delivering the containers
        else deliver_resource_bags(cs, addr, client_key, applied->inventory, "StorageEvent", false);
        replicate_mount_cosmetics(cs, addr, client_key, applied->inventory);
        reconcile_active_mount(cs, client_key, applied->inventory, "its mount item left the bags");
        // A sport cast or fight whose rod or lure just came off ends now (docs/sport-fishing.md R15).
        sport_fishing_gear_changed(cs, client_key, applied->previous, applied->inventory);
        // And a harvest whose tool came off or was replaced (docs/durability.md "Tools").
        gathering_gear_changed(cs, addr, client_key, applied->inventory);
        // A gathering tool put on is a story quest's ToolEquipped (1441's
        // "Equip a Tool", story_quests.inl) -- the drag; the right-click
        // is handle_item_activation's.
        story_tool_put_on(cs, client_key, applied->previous, applied->inventory);
        destiny_relay_.equipment_changed(client_key, applied->previous, applied->inventory);   // the Destinies' Equip tasks
    } catch (const std::exception& ex) {
        spdlog::error("[StorageEvent] Applying the change for {} failed: {}", state->identity.id, ex.what());
        cs.equipment_restore_sent = false; // fall back to re-delivering the containers
    }
}

void GameServer::refuse_storage_event(ClientState& cs, const sockaddr_in& addr, const std::string& client_key, const uint8_t* data, size_t bit_count,
                                      size_t payload_start, const aoc::protocol::emit::ItemStorageEventWire& event,
                                      aoc::items::EquipmentService::StorageError status) {
    namespace emit = aoc::protocol::emit;
    // A refused event is the only thing the server sees of a feature it
    // does not implement yet, so it is dumped in full: the type, the
    // containers as the client addressed them, and the raw parameter
    // bits. Without this a rejected event is indistinguishable from one
    // the client never sent (docs/inventory-domain.md). The status is in
    // the line: this one function answers every reason, the slot lock of
    // a trade among them.
    std::string raw;
    for (size_t bit = payload_start; bit < std::min(bit_count, payload_start + 8 * 48); bit += 8)
        raw += fmt::format("{:02x} ", static_cast<unsigned>(
            ue5::read_bits_at(data, (bit_count + 7) / 8, bit, std::min<size_t>(8, bit_count - bit))));
    std::string addressed = fmt::format("source storage {:#x} with {} slots",
                                        event.source.storage.ObjectId, event.source.slots.size());
    for (const auto& target : event.targets)
        addressed += fmt::format(", target storage {:#x} with {} slots",
                                 target.storage.ObjectId, target.slots.size());
    spdlog::warn("[StorageEvent] Refused type {} from {} with status {}: {}; item {}; raw: {}",
                 static_cast<unsigned>(event.event_type), client_key, static_cast<unsigned>(status), addressed,
                 event.item ? "carried" : "none", raw);
    // A refused Remove -- the client's delete: a trade's slot lock, a worn item, a stale instance or count (EquipmentService::destroy_item) -- is NOT echoed: the client's 236 apply reads no
    // status and carries an echoed Remove out (ItemStorageEventCodec::echo_would_remove), so the item would leave its grid until the next login while the server keeps it -- round 10's delete
    // report, on the carried containers (docs/inventory-domain.md "Destroying an item"). The client took nothing out when it asked (its delete only sends), so its grid already shows what
    // is stored; the container the request names goes again for a stale one: the backpack's payload (resend_backpack), or every worn bag's (deliver_resource_bags). The quest storage and the
    // equipment have no payload sent alone, and get nothing.
    if (emit::ItemStorageEventCodec::echo_would_remove(event)) {
        const uint64_t storage = event.targets.size() == 1 ? event.targets[0].storage.ObjectId : 0;
        if (storage && storage == allocate_player_block(client_key).pawn + kBackpackStorage.index + 1) {
            resend_backpack(cs, client_key, "StorageEvent");
        } else if (storage && cs.equipment_restore_sent && resource_bag_of_storage(cs, storage)) {
            try {
                std::optional<aoc::items::InventorySnapshot> inventory;
                if (const auto state = character_states_.snapshot(client_key)) inventory = inventory_repository().load(state->identity.id);
                if (inventory) deliver_resource_bags(cs, addr, client_key, *inventory, "StorageEvent", true);
            } catch (const std::exception& ex) {
                spdlog::warn("[StorageEvent] The bags of {} are not sent again after the refused Remove: {}", client_key, ex.what());
            }
        }
        return;
    }
    // The echo is the codec's `refusal`, not a copy of it: the request with its source and every target marked with the status, as the warehouse, the crate
    // packing and the wagon's store answer their refusals, and as test_storage_event_items proves it on the wire for status 8.
    // `decode` accepts values `encode` refuses -- an all-zero
    // InstigatingClient, or an ItemData with a zero instance GUID,
    // zero quantity/item_id, or non-finite durability/time -- none of
    // which the retail client ever sends, but a crafted one can. This
    // is the refusal path, so the request that got here is exactly
    // the kind of input a fuzzed client would send; re-encoding it
    // unguarded threw std::invalid_argument straight out of the
    // receive thread and took the whole server down
    // (docs/open-defects.md, "A refused storage event could throw
    // on re-encode and crash the server"). `refusal` writes the echo
    // through `try_encode`, the guard test_item_storage_event_codec.cpp
    // exercises directly: nothing for such a request, and its reason
    // in `encode_error`, which the warning below says.
    std::string encode_error;
    const auto reply = emit::ItemStorageEventCodec::refusal(event, static_cast<emit::ItemStorageEventCodec::Status>(static_cast<uint8_t>(status)), &encode_error);
    if (!reply)
        spdlog::warn("[StorageEvent] Refusal to {} cannot be encoded: {}", client_key, encode_error);
    else if (!send_controller_rpc(cs, addr, client_key, kClientReceiveStorageEvent, *reply))
        spdlog::warn("[StorageEvent] Reply to {} could not be sent", client_key);
}

void GameServer::restore_equipment(ClientState& cs, const sockaddr_in& addr, const std::string& client_key) {
    static_assert(kQuestStorage.capacity == aoc::items::kQuestStorageCapacity);
    if (cs.equipment_restore_sent || !config_.restore_equipment_at_login) return;
    const auto state = character_states_.snapshot(client_key);
    if (!state || cs.last_outgoing_reliable_chseq.find(3) == cs.last_outgoing_reliable_chseq.end()) return;
    cs.equipment_restore_sent = true;
    // The login's delivery fills the pools at its end; a re-delivery never
    // does, not even after a login whose sends failed (login_vitals.h).
    const bool login_delivery = aoc::net::take_login_delivery(cs);
    // Independent of container re-delivery: inspect the persisted inventory
    // before the historical preparation (including its quest sort) runs.
    if (!cs.item_bag_repair_checked) {
        cs.item_bag_repair_checked = true;
        try {
            const auto mode = aoc::config::dev_settings::choice("AOC_ITEM_BAG_REPAIR");
            if (mode == "report" || mode == "apply") {
                const bool apply = mode == "apply";
                const auto plan = postgres_inventory().with_reason({aoc::storage::pg::ItemReason::BagRepair}, [&] {
                    return equipment_service().repair_bags(state->identity.id, state->identity.class_name,
                        kBackpackStorage.capacity, random_item_instance_id, apply);
                });
                size_t placements = 0;
                for (const auto& move : plan.moves) placements += move.placed.size();
                spdlog::info("[ItemBagRepair] mode={} planned_source_stacks={} planned_placements={}"
                             " applied_source_stacks={} applied_placements={} leftover_source_stacks={} skipped_source_stacks={}",
                             mode, plan.moves.size(), placements, apply ? plan.moves.size() : 0,
                             apply ? placements : 0, plan.leftovers.size(), plan.skipped.size());
            }
        } catch (...) {
            // Exception text can contain stored inventory/custom data. Keep
            // this diagnostic aggregate-only and let the old restore continue.
            spdlog::error("[ItemBagRepair] Repair check failed; details omitted; continuing historical equipment restore");
        }
    }
    namespace emit = aoc::protocol::emit;
    try {
        // A character with no inventory row has never been outfitted. The
        // set it gets is the client's own <Class>_StartingEquipment record
        // (design/starting-equipment.json, read out of the loaded design
        // data), so what is granted is provably the game's; *when* it is
        // granted is this server's decision and not the game's — the real
        // one hands it over through the opening quests, which nothing here
        // models yet. The grant marker is persisted, so this happens once.
        if (!inventory_repository().load(state->identity.id))
            spdlog::info("[EquipmentRestore] {} has no inventory; granting the {} starting equipment,"
                         " which the opening quests would otherwise hand over",
                         state->identity.id, state->identity.class_name);
        const auto durable=postgres_inventory().with_reason({aoc::storage::pg::ItemReason::LoginSort},[&]{
            return equipment_service().prepare_durable_equipment(state->identity.id,state->identity.class_name,
                kBackpackStorage.capacity,random_item_instance_id,fdatetime_now_ticks());
        });
        emit::PlainStorageWireState backpack{kBackpackStorage.capacity,{},kBackpackStorage.container_name};
        for (const auto& [slot,item]:durable.backpack)
            backpack.occupied_slots.emplace(slot,emit::ItemInstanceCodec::from_owned(item));
        emit::PlainStorageWireState equipment{kEquipmentStorage.capacity,{},kEquipmentStorage.container_name};
        for (const auto& [slot,item]:durable.ready)
            equipment.occupied_slots.emplace(static_cast<uint32_t>(slot),emit::ItemInstanceCodec::from_owned(item));
        for (const auto slot:durable.without_policy)
            spdlog::warn("[EquipmentRestore] Slot {} of {} has no supported creation policy; not delivered",
                         static_cast<unsigned>(slot),state->identity.id);
        // The quest items, sorted where they belong before anything went out
        // (EquipmentService::prepare_durable_equipment): what an older build
        // left in the backpack or a bag is in the Quest Items tab from now on.
        const auto where=[](const aoc::items::Container& c) {
            return c.kind==aoc::items::ContainerKind::Quest ? std::string("quest storage")
                 : c.kind==aoc::items::ContainerKind::Backpack ? std::string("backpack")
                 : "bag " + std::to_string(static_cast<unsigned>(c.bag));
        };
        for (const auto& moved:durable.sorted)
            spdlog::info("[EquipmentRestore] {}: {} x{} moved from {} slot {} to {} slot {}",state->identity.name,
                         item_display_name(moved.item.variant.item_id),moved.item.quantity,
                         moved.worn ? std::string("equipment") : where(moved.from),
                         moved.worn ? static_cast<uint32_t>(*moved.worn) : moved.from_slot,where(moved.to),moved.to_slot);
        // What stays where it does not belong is tried again at every
        // re-delivery (a mount, a death, a data request): said once a
        // connection, then only at debug.
        const auto level=cs.quest_sort_reported ? spdlog::level::debug : spdlog::level::warn;
        for (const auto& left:durable.unsorted)
            spdlog::log(level,"[EquipmentRestore] {}: {} x{} stays where it is; where it belongs has no room",
                        state->identity.name,item_display_name(left.variant.item_id),left.quantity);
        if (!durable.sort_error.empty())
            spdlog::log(level,"[EquipmentRestore] {}: the quest items could not be sorted ({}); they stay where they are",
                        state->identity.name,durable.sort_error);
        if (!durable.unsorted.empty() || !durable.sort_error.empty()) cs.quest_sort_reported=true;
        emit::PlainStorageWireState quest{kQuestStorage.capacity,{},kQuestStorage.container_name};
        for (const auto& [slot,item]:durable.quest)
            quest.occupied_slots.emplace(slot,emit::ItemInstanceCodec::from_owned(item));
        // Retail's order (every re-delivery burst captured): the backpack,
        // the equipment, the quest storage, then the worn resource bags. Its
        // export is also what makes pawn + 6 a container the client resolves.
        const bool backpack_sent = send_storage(cs,addr,client_key,kBackpackStorage,backpack,"EquipmentRestore");
        const bool equipment_sent = backpack_sent && send_storage(cs,addr,client_key,kEquipmentStorage,equipment,"EquipmentRestore");
        if (equipment_sent) ++cs.equipment_restore_epoch;
        if (!equipment_sent || !send_storage(cs,addr,client_key,kQuestStorage,quest,"EquipmentRestore"))
            spdlog::warn("[EquipmentRestore] Delivery failed for {}; not retried this connection",state->identity.id);
        else if (const auto inventory=inventory_repository().load(state->identity.id)) {
            deliver_resource_bags(cs,addr,client_key,*inventory,"EquipmentRestore",true);
            // The appearance was derived before this ran, so a character
            // that was outfitted a moment ago still has none. Derive it
            // again from what it now wears.
            restore_equipment_appearance(state->identity.id);
            // Same reason as the world-entry call: worn MaxHealth/
            // MaxMana/MaxStamina raises a maximum but never `current`
            // with it, so a freshly-granted starting kit needs this to
            // log the character in full rather than short. The login's
            // delivery only: a re-delivery (a craft or a bag move whose
            // storage event did not go) leaves the pools as they are.
            if (login_delivery) character_states_.fill_vitals(state->identity.id);
        }
    } catch(const std::exception& ex) {
        spdlog::error("[EquipmentRestore] Preparation failed for {}: {}",state->identity.id,ex.what());
    }
}

bool GameServer::resend_backpack(ClientState& cs, const std::string& client_key, const char* why) {
    namespace emit = aoc::protocol::emit;
    // The login's delivery exported the backpack's component (`send_storage`), so pawn + 4 is a container the client
    // resolves. Before it, there is no bag to redraw: it comes with that delivery, and from_owned stamps it then.
    if (!cs.equipment_restore_sent) {
        spdlog::info("[{}] {}'s backpack is not sent again: its login delivery has not gone out yet", why, client_key);
        return false;
    }
    const auto state = character_states_.snapshot(client_key);
    if (!state) return false;
    std::optional<aoc::items::InventorySnapshot> inventory;
    try { inventory = inventory_repository().load(state->identity.id); }
    catch (const std::exception& ex) {
        spdlog::warn("[{}] Inventory of {} not read for the backpack: {}", why, state->identity.name, ex.what());
        return false;
    }
    if (!inventory) {
        spdlog::warn("[{}] {} has no inventory to send the backpack of", why, state->identity.name);
        return false;
    }
    emit::PlainStorageWireState backpack{kBackpackStorage.capacity, {}, kBackpackStorage.container_name};
    for (const auto& [slot, item] : inventory->backpack) {
        if (!item.creation) {
            spdlog::warn("[{}] Backpack slot {} of {} has no creation state; not delivered", why, slot,
                         state->identity.name);
            continue;
        }
        try { backpack.occupied_slots.emplace(slot, emit::ItemInstanceCodec::from_owned(item)); }
        catch (const std::exception& ex) {
            spdlog::warn("[{}] Backpack slot {} of {} not delivered: {}", why, slot, state->identity.name, ex.what());
        }
    }
    // The payload alone, to the component the login exported: not `send_storage` (no new export is needed), and never
    // by clearing the login delivery's flag: that re-delivers every container and ends by filling the character's
    // vitals, which would refill the rider mid-fight. The storage codec throws for a payload it refuses (a slot past the
    // capacity, an instance twice, an item encode_plain will not write): caught here, as restore_equipment catches the
    // same send, so mount_dies still gives the body its lifespan and drops a mule's cargo.
    try {
        if (!send_storage_payload(cs, cs.addr, client_key,
                                  allocate_player_block(client_key).pawn + kBackpackStorage.index + 1,
                                  kBackpackStorage.container_name, backpack, why)) {
            spdlog::warn("[{}] {}'s backpack could not be sent", why, state->identity.name);
            return false;
        }
    } catch (const std::exception& ex) {
        spdlog::warn("[{}] {}'s backpack could not be sent: {}", why, state->identity.name, ex.what());
        return false;
    }
    return true;
}

void GameServer::probe_empty_equipment_snapshot(ClientState& cs, const sockaddr_in& addr,
                                    const std::string& client_key) {
    // Whether a character is seated, asked by id: a whole snapshot copied on every heartbeat only to test it was a live hot spot.
    if (cs.inventory_snapshot_probe_sent || !character_states_.id_of(client_key)) return;
    // The probe file is read once per second for the whole server, not on every connection's heartbeat.
    if (once_per_second(last_equipment_probe_read_)) {
        equipment_probe_mode_=0;
        if (auto* file=std::fopen("probe_empty_equipment_snapshot.txt","r")) {
            if (std::fscanf(file,"%d",&equipment_probe_mode_)!=1) equipment_probe_mode_=0;
            std::fclose(file);
        }
    }
    const int enabled=equipment_probe_mode_;
    if (enabled!=1 && enabled!=2) return;
    if (cs.last_outgoing_reliable_chseq.find(3) == cs.last_outgoing_reliable_chseq.end()) return;
    namespace emit = aoc::protocol::emit;
    emit::PlainStorageWireState storage{kEquipmentStorage.capacity,{},"Equipment"};
    try {
        const auto identity=character_states_.snapshot(client_key)->identity;
        if(enabled==1 && inventory_repository().load(identity.id)) {
            cs.inventory_snapshot_probe_sent=true;
            spdlog::warn("[InventoryProbe] Refusing empty snapshot for an existing inventory");return;
        }
        if(enabled==2) {
            const auto chest=postgres_inventory().with_reason({aoc::storage::pg::ItemReason::LoginSort},[&]{
                return equipment_service().prepare_durable_slot(identity.id,identity.class_name,kBackpackStorage.capacity,
                    aoc::items::EquipSlot::Chest,random_item_instance_id,fdatetime_now_ticks());
            });
            storage.occupied_slots.emplace(static_cast<uint32_t>(aoc::items::EquipSlot::Chest),
                emit::ItemInstanceCodec::from_owned(chest));
            spdlog::info("[InventoryProbe] Persisted chest {} quality={} durability={}",
                chest.id,chest.creation->quality,chest.creation->durability);
        }
    } catch(const std::exception& ex) {
        cs.inventory_snapshot_probe_sent=true;
        spdlog::error("[InventoryProbe] Preparation failed: {}",ex.what());return;
    }
    cs.inventory_snapshot_probe_sent=true;
    send_equipment_storage(cs,addr,client_key,storage,"InventoryProbe");
}
