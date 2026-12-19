#pragma once
// ============================================================================
//  features/caravans/net/caravan_views.h
//
//  One connection's view of the trade wagons (features/caravans/net/caravan_service.h, docs/caravans.md M7.1): which
//  of them it has open and how far each open has got, and which of the wagon classes it has been sent already -- and which
//  wagons' rafts' hulls (CharacterMesh0), which a raft's ride exports once -- and the key of the wagon's public stat array each
//  view holds, which the speed boost's changes build on -- and what it has been told of the crate windows of the wagons (`Cargo`,
//  features/caravans/net/caravan_cargo.h, docs/caravans.md M7.3) -- and which construction piles it has open (`piles`, CaravanDeploy, docs/caravans.md M7.4
//  slice 4) and whether it holds the character's launch node. A member of ClientState, reset with a new
//  handshake (ClientState::init_sequences): a client that starts again has no package map, so the first wagon it is shown
//  exports its classes again, as the first one of a session does, and the first raft ride exports its hull again, and the first F
//  creates the container again.
// ============================================================================
#include "net/npc/population_delivery.h"
#include "protocol/emit/intrepid_netguid.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace aoc::net {

/// The three classes the first wagon a connection is shown exports and the next ones do not
/// (CaravanOpenExports in features/caravans/wire/caravan_open_codec.h names them).
struct CaravanClassExports {
    bool wagon = false;              // Default__Caravan_Base_C
    bool rider_animation = false;    // PC_Master_MountHorse_AnimBP_C
    bool vehicle_component = false;  // CaravanVehicleComponent's native class

    bool any() const { return wagon || rider_animation || vehicle_component; }
    void add(const CaravanClassExports& more) {
        wagon = wagon || more.wagon;
        rider_animation = rider_animation || more.rider_animation;
        vehicle_component = vehicle_component || more.vehicle_component;
    }
};

struct CaravanViews {
    /// One wagon's open on this connection, keyed by the wagon's actor ObjectId.
    struct View {
        PopulationDelivery delivery;
        uint32_t channel = 0;           // the population channel it was opened on
        CaravanClassExports carried;    // the class exports this open's export section holds
        /// The wagon is not the plain ground wagon the open describes -- it is a raft, it is under construction, or it changed
        /// mode while the open was still going out -- so the connection is owed one block that says what mode it is in, once the
        /// open is whole (CaravanService, docs/caravans.md M7.7).
        bool owes_state = false;
        /// A conversion ended while this view was whole -- it was shown the start, with the interaction component handed to the construction's cancel and the timer flag set -- and
        /// the end could not be sent to it: it is owed the END (`owes_state` is set with it), the blocks every other connection got, because the wagon's state alone would give
        /// it the new mode and leave those as the start set them (CaravanService::settle_owed, the reviewer review CR1 of the caravans, finding 5). A view whose open was still going
        /// out never saw the start and is owed the state only.
        bool owes_completion = false;
        /// The wagon's `CharacterMesh0` -- the hull a raft is drawn on, and the component its rider is seated on -- has been exported to this
        /// connection, by the first ride of the wagon as a raft (CaravanService::ride; the open exports no such component). Set only once the
        /// export went out; it goes with the view when the connection starts again (`reset`) or the view is closed.
        bool character_mesh_exported = false;
        /// The ArrayReplicationKey of the wagon's public stat array (StatRepInt32EveryoneProxy) as this connection holds it: the open's
        /// (CaravanOpenCodec::kStatsArrayKey) once the open is made, then the key of each change sent since -- the speed boost's start and end
        /// (CaravanService, docs/caravans.md M7.7d). A change builds on it, so it moves only when the change went out.
        uint32_t stats_key = 0;
        /// The public array this connection holds has the boost's speeds in it: the boost's start went out to it and its end has not.
        bool boost_shown = false;
        double road_mod_shown = 0;
        double node_mod_shown = 0;   // the Caravan boons' Caravan_MoveSpeedBaseMod the public speeds this connection holds include
        // CurrentEffects is independent of the public stat array. Advance only after its successful send.
        uint32_t effects_key = 0;
        uint64_t road_effect_shown = 0;
        /// The Caravan boons' items this connection holds, one record per item from CaravanOpenCodec::kNodeBoonFirstReplicationId on
        /// (0: that item deleted). The open carries none; CaravanService::reconcile_node_effects adds them after it.
        std::vector<uint64_t> node_effects_shown;
        /// How many times the owner's F at this wagon has been answered on this connection, which is the count the wagon's interactable says its
        /// cargo input has been used with (CaravanCargoCodec::input_used): the client's own starts at 0 with the open, so the count does as well,
        /// and the first answer names the player's pawn too. It goes with the view.
        uint32_t cargo_uses = 0;
        /// The wagon's handle 67 (CurrentMovementInput) as this connection was last told it while somebody else drove it, and how many
        /// more updates repeat it: retail sends 67 only when it changes, and an unreliable update can be lost, so a change goes out in
        /// the next CaravanService::kRelayInputRepeats updates (as RemotePlayers does for a player). The open states 0.
        uint8_t relay_input = 0;
        uint8_t relay_input_owed = 0;
        /// The driver's remote body GUID this viewer was last told sits on the wagon ({0,0,0}: nobody; nullopt: never told).
        std::optional<aoc::protocol::emit::FIntrepidNetworkGUID> rider_sent;
        // ---- what this connection holds of a KILLED wagon (features/caravans/net/caravan_service.h, "THE DEATH"; docs/caravans-kill.md section 7). Per view, as the stat chain is: the death and the combat are reconciled
        // to each connection on its own, so that one whose send failed is told again on the next tick and a viewer who comes late is opened at the wagon's state. ----
        /// The Health the public array holds on this connection (the open's, then each delta's). Starts at the wagon's Health at the open.
        float health_shown = 0;
        /// The Mana the public array holds on this connection (the open's, then each delta's): the speed boost's charge changes it (docs/caravans.md M7.7d).
        float mana_shown = 0;
        /// The Caravan_MoveSpeedWater the public array holds on this connection (the open's, then each delta's): tracks boosts, node boons,
        /// and live balance toggles of the offroad-derived water-speed workaround.
        float water_speed_shown = 0;
        /// The CombatInfo's bInCombat as this connection holds it (CaravanDeathCodec::combat_state), and with it the Caravan_MoveSpeed in the public array being the halved one (CaravanDeathCodec::move_speed_in_combat): the two
        /// travel in one send. An open writes bIsDead only and the speed as it is at rest, so it starts false.
        bool combat_info_shown = false;
        /// The death tick went out to this connection (or the open it holds was made of a dead wagon): bIsDead, Health 0, the Busy inputs.
        bool dead_shown = false;
        /// The second actor block (AuthServerIDReplicated alone, `CaravanDeathCodec::second_actor_block()`, ~30 ms after the death tick) is still to be sent to this connection.
        bool second_owed = false;
        /// The wagon's event quest row was in the open snapshot or an accepted consumer update; the failure tick must delete it.
        bool quest_held = false;
        /// A late consumer update still needs the local pawn's UI refresh after the wagon channel is acknowledged.
        bool event_offer_refresh_owed = false;
        uint64_t event_offer_checkpoint = 0; // consumer and earlier wagon receipts; later combat updates do not delay the offer
        /// The failure tick (the quest row deleted, FadeStart) went out to this connection, or the open it holds was made after it.
        bool failed_shown = false;
        /// `land_unstuck` ran while this open was still in flight (`!delivery.opened`); Pass 0 closes it once delivery finishes so Pass 2 reopens it fresh at the landed pose.
        bool reopen_owed = false;
        /// This owner view's AbilityComponent Cooldowns array holds the active Caravan_Unstuck cooldown item (`kCooldownItem`).
        bool unstuck_cooldown_shown = false;
        /// Bitmask of `Wagon::utilities` slot indices whose active cooldown item has been sent to this owner view.
        uint32_t utility_cooldowns_shown = 0;
    };
    std::map<uint64_t, View> views;

    /// What the client is known to hold: the classes a finished open carried. Not the ones an open still going out
    /// carries -- until it is whole the next wagon exports them too, which the client takes twice without a word
    /// (world_objects.inl); a wagon that left them out and reached the client first would name a class it does not
    /// have yet.
    CaravanClassExports exported;

    /// The crate windows of this connection's owner (features/caravans/net/caravan_cargo.h, docs/caravans.md M7.3): the wagon whose window it has
    /// open, which of the wagons' containers have been created on its pawn, the wagon its OwnerInfo names as the active stabled vehicle storage,
    /// and whether the containers' class has been exported to it. A container is a sub-object of the PAWN, so it outlives the wagon's view -- a
    /// window opened again finds it there -- and goes with the connection.
    struct Cargo {
        std::optional<uint64_t> window;   // the wagon (its actor's ObjectId) whose crate window is open on this connection
        std::set<uint64_t> containers;    // the wagons whose container the client was sent the creation of
        std::optional<uint64_t> active;   // the wagon the pawn's OwnerInfo names as the active stabled vehicle storage
        bool class_exported = false;      // UWarehouseResourceStorageComponent has been exported to this connection
    };
    Cargo cargo;

    /// One construction pile's open on this connection (features/caravans/net/caravan_deploy.h, docs/caravans.md M7.4 slice 4), keyed by the pile's actor ObjectId: the deployable the
    /// deploy item put into the world, which stands until its wagon opens.
    struct PileView {
        PopulationDelivery delivery;
        uint32_t channel = 0;          // the population channel it was opened on
        bool carried_class = false;    // this open's export section holds the deployable's class
    };
    std::map<uint64_t, PileView> piles;
    /// The deployable's class (Default__BP_Caravan_Deployable_C) has been sent to this connection by an open that is whole: the next pile exports nothing.
    bool pile_class_exported = false;
    /// The controller's CaravanLaunchNode has been brought to what the character's vehicles say this session -- the node of the one that waits to be placed, or 0 -- so that a
    /// character that logs in with a launched vehicle can place it (CaravanDeploy::tick): sent once per session, and the placement itself sends the change after it.
    bool launch_node_synced = false;
    /// The node the controller's CaravanLaunchNode holds on this connection as far as the server has told it -- the login's sync, the item's use before its preview, the placement's change after it and the boats' own sends (a ship's launch, a ship deed's use, a Rowboat's deploy: boats.inl) each set it --,
    /// 0 (the client's own default) until a block went out. The item's use sends the node of THAT vehicle when it is another than this one, so that the client's own placement check ("Too far from deploy radius!")
    /// measures from the vehicle's node and not from another waiting vehicle's (CaravanDeploy::use, the reviewer review CR4a of the caravans, finding 2).
    uint64_t launch_node = 0;

    /// Whether this connection holds an open wagon view with `body_actor` seated as its driver.
    bool has_seated_rider(uint64_t body_actor) const {
        if (!body_actor) return false;
        for (const auto& [_, view] : views)
            if (view.delivery.opened && view.rider_sent && view.rider_sent->ObjectId == body_actor) return true;
        return false;
    }

    /// A new handshake: nothing is open here and no class was sent.
    void reset() {
        views.clear();
        exported = CaravanClassExports{};
        cargo = Cargo{};
        piles.clear();
        pile_class_exported = false;
        launch_node_synced = false;
        launch_node = 0;
    }
};

}  // namespace aoc::net
