#pragma once
#include "world/monster_definition.h"
#include "world/pet_command_wire.h"
#include "world/pet_vessel.h"
#include "world/pet_stance.h"
#include "abilities/ability_history.h"
#include "world/fishing/sport_state.h"
#include "world/gathering/foliage_regrowth_index.h"
// ============================================================================
//  client_state.h — everything the server knows about one connection.
//
//  One of these exists per connected client, from the first handshake packet
//  until the connection goes away, and almost every path in the server
//  reaches into one: the handshake fields, the sequence numbers in both
//  directions, the channels opened for actors, what has already been shown
//  to this client and must not be sent twice, and the reliable bunches still
//  waiting to be acknowledged.
//
//  It is a record, deliberately: no logic beyond keeping its own sequence
//  numbers straight. What *does* things with a connection lives elsewhere,
//  and the fact that this record is five hundred lines long is a fair
//  measure of how much of the wire format has been worked out.
//
//  Lifted out of game_server.h unchanged, so that the connection table can
//  become a type of its own -- which is what the world half of the server
//  needs before it can be lifted out in turn.
// ============================================================================

#include "abilities/charged_cooldown.h"
#include "abilities/ability_cost.h"
#include "abilities/held_drain.h"
#include "abilities/effect_lifetime.h"
#include "abilities/recursion_caps.h"
#include "abilities/scaled_inputs.h"
#include "abilities/timing_log.h"
#include "features/combat/net/resurrection_service.h"
#include "features/combat/net/pet_actor_view.h"
#include "features/combat/net/mount_status_effect_view.h"
#include "features/pvp/data/combat_logout_linger.h"
#include "features/pvp/data/opt_in_protection.h"
#include "features/pvp/net/pvp_hostility.h"
// What the record names, included here rather than left to whoever
// includes it first: test_connection_teardown is the first thing to
// include this header without game_server.h in front of it. CharacterPosition
// joins them for the same reason -- outgoing_packet.cpp is the second
// (net/connection/outgoing_packet.h's own frame_bunch takes a ClientState&).
#include "abilities/animation_gate.h"
#include "abilities/parked_trigger.h"
#include "abilities/use_receipt.h"
// CharacterPosition (position_last_saved/position_current
// below): every prior consumer happened to include this ahead of
// client_state.h (game_server.h:53, connection_teardown.h:36,
// native_connect_sequencer.h:77), which hid that client_state.h never
// included its own dependency until test_periodic_keepalive reached this
// header on its own via net/connection/periodic_keepalive.h.
#include "items/inventory.h"
#include "net/character/character_position.h"
#include "net/boats/boat_state.h"
#include "world/boats/ship_radar.h"
#include "net/character/character_replicator.h"
#include "net/character/character_state_sync_gate.h"
#include "net/connection/active_ability_expiry_tracker.h"
#include "net/connection/inbound_move_probe_cache.h"
#include "net/character/emberspring_attunement.h"
#include "net/character/login_weapon_passes.h"
#include "net/character/player_death.h"
#include "net/character/player_respawn.h"
#include "net/character/player_teleport.h"
#include "net/character/walk_hold.h"
#include "net/character/wallet_replication.h"
#include "features/players/net/character_profile.h"
#include "features/anticheat/net/connection_guard.h"
#include "features/players/net/move_stream.h"
#include "features/players/net/fall_tracker.h"
#include "features/players/net/breath_service.h"
#include "features/crafting/net/known_recipes_replication.h"
#include "features/nodes/net/node_reputation_replication.h"
#include "features/professions/net/certification_replication.h"
#include "net/connection/crate_drop_views.h"
#include "features/caravans/net/caravan_event.h"
#include "features/caravans/net/caravan_views.h"
#include "features/freeholds/net/freehold_views.h"
#include "features/crafting/net/crafting_state.h"
#include "features/nodes/net/node_roles_view.h"
#include "features/plots/net/plot_actor_views.h"
#include "net/connection/crowd_control_shadow.h"
#include "net/connection/inbound_partial_bunch.h"
#include "net/connection/incoming_receipts.h"
#include "net/connection/reliable_resend.h"
#include "net/connection/ue5_handshake.h"
#include "net/connection/world_traffic_window.h"
#include "net/npc/mount_sprint.h"
#include "net/npc/population_channels.h"
#include "net/npc/population_delivery.h"
#include "protocol/emit/alignment_codec.h"
#include "protocol/emit/combat_settings_codec.h"
#include "protocol/emit/crafting_codec.h"
#include "protocol/emit/dialogue_codec.h"
#include "protocol/emit/resource_storage_replication_codec.h"
// What the mount, pet and ability records below name, for the same reason
// as above: this header is compiled without game_server.h in front of it.
// NpcBrain is the pet's (`ActivePet::brain`), CastSectionCatalog::Montage
// its swing's montage, and ObjectReference what a confirmation was aimed
// at (`last_confirm_targets`).
#include "abilities/cast_section_catalog.h"
#include "protocol/emit/active_ability_codec.h"
#include "world/npc_brain.h"
#include "world/nav_course.h"
// The pet's standing orders (`ActivePet::orders`).
#include "world/pet_orders.h"
// Where the player has walked, for a creature's grounded chase (`ground_trail`).
#include "world/ground_trail.h"
// Whether a ridden mount's moves are on a floor (`ActiveMount::footing`).
#include "world/contender_ground.h"
// A mount's health (`ActiveMount::vitals`, `ActiveMount::sheet`).
#include "world/mount_vitals.h"
// What the restricted volumes remember of the player between two moves (`volume_hold`).
#include "world/volume_hold.h"
// A story quest offer's reward (`story_offers`).
#include "world/story_quest_state.h"
// The time of day this client was last told (`world_time`).
#include "world/world_time.h"
#include "world/combat_clock.h"
#include "features/nodes/net/node_levels.h"
#include "world/gathering/active_gatherable_views.h"
#include "world/gathering/gathering.h"

// For `sockaddr_in`. Guarded the way platform/win_sock_compat.h is:
// <winsock2.h> brings in <windows.h>, whose `min`/`max` macros break every
// `std::max(...)` included after it (world/npc_aggro.h in
// test_connection_teardown), and a target that does not set NOMINMAX itself
// must not have to know that.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#else
#include <netinet/in.h>
#endif

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include "net/ability_trace.h"
#include "net/server_cast.h"
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Forward-declared, not included: only a pointer is needed here, and
// net/connection/outgoing_packet.h already forward-declares ClientState the
// same way for the same reason.
namespace aoc { namespace net { class OutgoingPacketBuilder; struct SummonedMount; } }
namespace aoc { namespace world { struct RoadShape; } }

// Whether `dest` is a real socket to send a UDP packet to. A test bot
// (`ClientState::bot`, net/test_player.h) is entered in `clients_` with its
// `addr` left zeroed -- `sockaddr_in{}` has `sin_family` 0, never `AF_INET`
// -- so this is what `send_to_client_impl` (game_server_receive.inl) checks
// before calling `sendto` at all.
namespace aoc { namespace net { inline bool has_socket(const sockaddr_in& dest) { return dest.sin_family == AF_INET; } } }

// ─── Client Connection State ────────────────────────────────────────────────

struct ClientState {
    enum Phase {
        AWAITING_INITIAL,
        HANDSHAKE_COMPLETE,
        CONNECTED,
    };

    Phase        phase = AWAITING_INITIAL;
    sockaddr_in  addr{};
    // A test bot's own connection (net/test_player.h): a character the
    // server keeps CONNECTED for a GM's chat commands to address, with no
    // client on the other end. `addr` stays zeroed (`has_socket` above is
    // false for it), the idle reaper leaves it alone
    // (net/connection/connection_teardown.h, `idle_expired`), and it never
    // acknowledges a reliable bunch (`warn_forgotten_reliable` drains its
    // record silently instead of warning).
    bool bot = false;
    // A bot that is shown the other characters around it (`!bot watch <name> on`, net/test_player.h): RemotePlayers
    // treats it as a viewer, and what it is sent lands in its outbox (net/bot_outbox.h) for `!bot seen` to read.
    // Its upkeep acknowledges everything sent so far, as a client that keeps up would. Off for every other bot.
    bool bot_watches = false;
    /// A bot nothing is shown to: every bot but a watching one.
    bool bot_blind() const { return bot && !bot_watches; }
    uint8_t      secret[ue5_hs::SECRET_SIZE] = {};
    // The entry ticket (EntryTickets serial) this connection was opened with: a repeated Response for the same
    // ticket is the client resending, and gets the Ack again without a restart (HandshakeService::handle_response).
    uint64_t     ticket_serial = 0;
    aoc::net::CharacterReplicator character_replication;
    aoc::net::CharacterStateSyncGate character_state_sync;
    aoc::net::ActiveAbilityExpiryTracker ability_expiry;
    aoc::net::InboundMoveProbeCache move_probe;
    uint64_t shown_buffs_checked_revision = 0;
    size_t shown_buffs_checked_follows = 0;
    // What this client has been shown of its character's death: the other
    // half of `world::Character::dead`, reconciled once per keepalive
    // (`GameServer::settle_player_death`). Reset wherever the pawn is opened
    // again, because a fresh pawn believes it is alive.
    aoc::net::PlayerDeathReconciler player_death;
    // A move somewhere else the client has not finished taking
    // (net/character/player_teleport.h, `GameServer::teleport_player`).
    // While one is under way the server, not every move the character
    // sends, says where the player is. Gone once the client has landed, and
    // with a new handshake: a fresh pawn is wherever it was opened.
    std::optional<aoc::net::PlayerTeleport> teleport;
    // The pawn is hidden and its PlayerInfo phased out by a respawn (features/players/wire/phase_out_codec.h,
    // EmberspringService::phase_out); cleared when the phase-in has gone out. A new pawn is never phased out.
    bool phased_out = false;
    // A lock's walk hold and the release it owes (net/character/walk_hold.h,
    // `GameServer::handle_game_data`): while a stun, root or trip stands the
    // character's moves are corrected back into MOVE_None, and when it ends the
    // client is let fall as a teleport's is. Not a teleport: `teleport` stays
    // empty, and with it everything that reads it. Reset with it, for the same
    // reason.
    aoc::net::WalkHold walk_hold;
    // The respawn window's conversation: the Emberspring offered for this
    // death, and the one chosen until the revive has gone out with the move
    // there (net/character/player_respawn.h, `GameServer::offer_respawn_choices`).
    // Reset with the teleport, for the same reason.
    aoc::net::PlayerRespawn respawn;
    // A death's respawn point, stored as the character's position at the
    // death's first settle pass (`EmberspringService::hold_dead_respawn`, R15-4),
    // so a server that ends without asking -- the native start script's Stop-Process,
    // a crash -- still brings it back there and not where it fell. `stored`
    // keeps the corpse's grounded moves from the position writer
    // (`position_held_for_death`) until it is up again, when where it stands
    // is stored. Reset with the teleport, for the same reason.
    struct DeadRespawnHold {
        std::chrono::steady_clock::time_point died_at{};
        bool stored = false;
    };
    std::optional<DeadRespawnHold> dead_respawn_hold;
    bool position_held_for_death() const { return dead_respawn_hold && dead_respawn_hold->stored; }
    // What this client's PlayerInfo holds of the character's Emberspring
    // attunements, WorldAttunements as last sent, and since when
    // (net/character/emberspring_attunement.h,
    // `GameServer::replicate_attunements`). Reset with the pawn: a fresh
    // PlayerInfo holds none until it is told.
    aoc::net::AttunementReplication attunement;
    // The controller's callout queue as this server has filled it
    // (`GameServer::announce_discovery`, `GameServer::send_trade_callout`).
    // The controller outlives a pawn, so only a new handshake empties it.
    aoc::net::CalloutQueue callouts;
    // What this client's OwnerInfo holds of the wallet, and under which key
    // (net/character/wallet_replication.h, `GameServer::replicate_wallet`).
    // Reset with the pawn: a fresh OwnerInfo holds no map until it is sent a
    // whole one.
    aoc::net::WalletReplication wallet;
    // The same for the reputation with each node (features/nodes/net/node_reputation_replication.h,
    // `GameServer::replicate_reputation`): reset with the pawn, as a fresh OwnerInfo holds no map.
    aoc::net::NodeReputationReplication reputation;
    // And the recipe book (features/crafting/net/known_recipes_replication.h, `GameServer::replicate_known_recipes`),
    // reset with the pawn the same way.
    aoc::net::KnownRecipesReplication known_recipes;
    // And the key of the XPTracker's Certifications this client holds, which a promotion's or demotion's delta stands on
    // (features/professions/net/certification_replication.h, certifications.inl). Reset with a new handshake.
    aoc::professions::CertificationReplication certifications;
    // The trader's store this connection opened last
    // (`GameServer::open_trader_store`, trading.inl): a 684 names only the
    // VendorDef, so this is the outpost it buys from and the trader it buys
    // beside. Reset with the pawn and with a new handshake.
    struct TraderStore {
        std::string outpost;  // world::TradeOutpost::key
        uint64_t trader = 0;  // the NPC actor's ObjectId
    };
    std::optional<TraderStore> trader_store;
    // The reagent or equipment vendor's store this connection opened last
    // (`GameServer::open_vendor_store`, vendors.inl, docs/trading.md
    // "Vendors"): a 684 or a 685 names only the VendorDef, so this is the
    // vendor it buys from and sells to, by its population row, its actor and
    // the VendorDef its 205 named. Reset with the pawn and with a new
    // handshake.
    struct VendorStore {
        std::string vendor;       // its population id, world::VendorNpc::population_id
        uint64_t actor = 0;       // the NPC actor's ObjectId
        uint64_t vendor_def = 0;  // the VendorDef its 205 named
        // The Citizenship Manager's store (docs/trading.md "TaxVouchers"): `vendor` is empty -- the Manager is no
        // row of the vendor catalog -- and these name the node it sells for and the NPC, for the log and a purchase.
        uint64_t node = 0;
        std::string words;
        // A plot vendor's store (docs/trading.md "Vendors"): `vendor` is empty too, `node` is its node, and these are the
        // ExpansionRecords its plot had when the store opened, which a purchase's availability asks again.
        std::set<uint64_t> expansions;
    };
    std::optional<VendorStore> vendor_store;
    // The Citizenship Manager this connection last answered an AddNodeCitizenship / RemoveNodeCitizenship at
    // (citizenship.inl): the 261 dialog's buy button, 727 ServerOpenVendor, names the NPC by an FGuid this server has
    // no source for, so the NPC is this one. Reset with the pawn and with a new handshake.
    struct CitizenshipManager {
        uint64_t actor = 0;  // the NPC actor's ObjectId
        uint64_t node = 0;   // the node it belongs to
    };
    std::optional<CitizenshipManager> citizenship_manager;
    // M6 (crafting_stations.inl, docs/trading.md "M6 as built"): the station
    // whose window (192) this connection opened last, by its index in the
    // server's station list -- a 943 names the station, and must name this
    // one --, and the craft a 943 started, which finishes `due` (the
    // station's results go out then, retail's ~2 s later). Cleared with the
    // pawn and with a new handshake.
    struct StationWindow {
        size_t station = 0;
        std::chrono::steady_clock::time_point opened_at{};
    };
    std::optional<StationWindow> station_window;
    struct StationCraft {
        size_t station = 0;
        aoc::protocol::emit::StartCraft request;  // the 943, planned again when it finishes
        uint64_t fee = 0;                         // copper, as the 192's tax makes it
        std::chrono::steady_clock::time_point started_at{}, due{};
    };
    std::optional<StationCraft> station_craft;
    // A harbour crate being packed at a harbour's Commodity Station
    // (harbours.inl, docs/harbours.md 8.2): finished `due` by `settle_harbours`.
    struct HarbourCraft {
        size_t station = 0;
        aoc::protocol::emit::StartCraft request;  // the 943, planned again when it finishes
        std::string fee_mode;                     // glint, copper, none: config/harbours.json's at the 943
        uint64_t fee = 0;                         // in that mode's unit: Glint (T1) or copper
        std::chrono::steady_clock::time_point started{}, due{};
    };
    std::optional<HarbourCraft> harbour_craft;
    // C3 (processing_jobs.inl, docs/crafting.md C3): the character whose
    // processing jobs this connection has read from migration 43's table
    // (the jobs themselves are the server's, by character), the next try
    // after a read that failed, and the next time the heartbeat looks for a
    // job that is done. Cleared with a new handshake, so a relog reads them
    // again.
    std::string processing_jobs_of;
    std::string processing_jobs_seen;   // the character whose jobs this session read before; processing_jobs_of is cleared for a re-read, this is not
    std::chrono::steady_clock::time_point processing_jobs_retry{}, processing_jobs_next{};
    // C5 (commissions.inl, docs/crafting.md C5): the commission boards and
    // turn-in boxes open here, by their index in the server's list (channels
    // out of the population pool, as the stations'); each board's previews
    // for this connection, by the board's id -- the InstanceGuid a 718 names,
    // per quest, new at each refresh -- and the board list (handle 56) last
    // sent, whose bits are the shadow a list is sent again only when it
    // differs from; the board and the drop box whose windows (190, 191) are
    // open, by id too; the character whose commissions were read from
    // migration 44's table, and the next try after a failed read; and what
    // the controller's QuestConsumerComponent holds -- its two FastArrays'
    // keys and each commission's ReplicationID. A board's id is what a
    // commission remembers it by (CommissionInstance::board): a C5 board's is
    // its row's "<place>:<kind>"; a board PlotActors stands is "plot:" and
    // its spawn key, which is what its NetGUID block is allocated by, and
    // which no C5 id can be, for those begin with a crafting place's key. A
    // drop box has the id of the board beside it: the two windows are
    // separate members, so one string in both is two windows. Cleared with a
    // new handshake.
    std::map<size_t, aoc::net::PopulationDelivery> commission_views;
    bool commission_channel_refused = false;
    struct CommissionPreviews {
        double refresh = -1;
        std::map<uint64_t, std::array<uint32_t, 4>> by_quest;
    };
    std::map<std::string, CommissionPreviews> commission_previews;
    std::string commission_list_sent;
    struct CommissionWindow {
        std::string board;  // the board's id; for turn_in_window, the drop box's
        std::chrono::steady_clock::time_point opened_at{};
    };
    std::optional<CommissionWindow> commission_board, turn_in_window;
    // The Mayoral Commission Board whose list (229) this connection was sent last (C3, docs/mayor-commissions.md): its id
    // ("plot:" and its spawn key), the node whose bought commissions it listed and where it stands, which a 382 is held to.
    struct MayoralBoardWindow {
        std::string board, label;
        int64_t node = 0;
        std::array<double, 3> at{};
        std::chrono::steady_clock::time_point opened_at{};
    };
    std::optional<MayoralBoardWindow> mayoral_board;
    std::string commissions_of;
    std::chrono::steady_clock::time_point commissions_retry{}, commissions_next{};
    // When the Collect commissions are next set from what the bags hold (CommissionProgress::holding; every 3 s).
    std::chrono::steady_clock::time_point commission_holding_next{};
    struct QuestReplication {
        bool exported = false;  // the component's export bunch went out
        bool sent = false;
        uint32_t cache_key = 0, variables_key = 0;
        std::map<std::string, uint32_t> ids;  // a commission's InstanceGuid (hex) -> its ReplicationID
        std::set<std::string> variables_only; // the ids whose quest is NOT in field 2: a blacklisted Destiny track's variables (features/destinies)
        uint32_t next_id = 1;
        // Field 3, ObjectiveMarkerCache: its own array keys (pkt202's is at
        // 50 while field 2's is at 63), and the ReplicationIDs whose map
        // markers the client holds -- the quest's own id, in this array.
        uint32_t markers_key = 0;
        std::set<uint32_t> marker_ids;
        // The Currency each quest's field-2 item showed when it last went (InstanceGuid hex -> each CurrencyDef id and
        // amount; empty for a commission that shows none), kept from a block that went until the quest's delete: what
        // refresh_commission_currency compares with what a mayoral commission pays now (commissions.inl).
        std::map<std::string, std::vector<std::pair<uint64_t, int32_t>>> currency_shown;
        // Field 5, QuestGiverInfos: its own array keys and ReplicationIDs
        // (retail's start at 1, the Emberspring revive's pkt476), and what
        // each giver's key was last sent (story_quests.inl
        // settle_story_givers).
        uint32_t givers_key = 0, giver_next_id = 1;
        std::map<uint64_t, aoc::world::StoryGiverSent> givers;
        // Giver keys whose NPC actor newly entered this client's AOI after field 5 was first sent (#1966):
        // re-emitted on the next settle_story_givers pass so OnRep_QuestGiverInfos attaches the minimap/overhead icon.
        std::set<uint64_t> refresh_givers;
        // Field 8, QuestInstanceGuidToParticipationGroups: its own array key and ReplicationIDs, the caravan event's items
        // (features/caravans/net/caravan_event.h, ICaravanEventSink::groups_of). Sent through send_quest_fields beside the others.
        aoc::net::ParticipationGroupsReplication participation_groups;
        void reset() { *this = QuestReplication{}; }
    };
    QuestReplication quests;
    // The story quests (story_quests.inl, docs/starter-quests.md "Story
    // quests"): whose were read from migration 45's tables, the next try
    // after a failed read, the next pass of the position checks (a zone's
    // grant, a GoTo) and of the held items (Collect), and the zone of
    // influence the character was last in, whose LocationQuests were asked
    // on entering it. Cleared with a new handshake.
    std::string story_quests_of;
    std::chrono::steady_clock::time_point story_retry{}, story_next{}, story_items_next{};
    uint64_t story_zoi = 0;
    // The last non-zero zone of influence the character stood in (0 until it has stood in one): the Destinies'
    // "Travel to Another Settlement" counts a step from it into another zone, never the gap (zone 0) or the first
    // zone after a login (features/destinies/data/destiny_travel.h, #209).
    uint64_t story_zoi_last = 0;
    bool story_sent = false;
    // The quest givers' markers (field 5): asked again at the next heartbeat
    // after the book changed, and every five seconds.
    std::chrono::steady_clock::time_point story_givers_next{};
    bool story_givers_dirty = true;
    // What a quest offer shown here was rolled with, by its preview
    // InstanceGuid (hex): the quest and the reward accepting it pays, as the
    // offer showed it.
    std::map<std::string, std::pair<uint64_t, aoc::world::StoryReward>> story_offers;
    // The quest objects open here (quest_objects.inl, docs/starter-quests.md
    // "Quest objects"), by their index in the server's list: the open's
    // delivery, and what the viewer's two maps last said for each input with
    // the ArrayReplicationKey the client holds for each map -- a quest step
    // that changes what the player may see sends the deltas.
    struct QuestObjectView {
        aoc::net::PopulationDelivery delivery;
        std::vector<std::pair<bool, bool>> sent;   // per input: visible, usable
        uint32_t visible_key = 0, gameplay_key = 0;
    };
    std::map<size_t, QuestObjectView> quest_object_views;
    // A quest step since the maps were last asked: they are asked again.
    bool quest_objects_dirty = false;
    // An object being used, its channel under way (PID ChannelDuration).
    struct QuestObjectUse {
        size_t site = 0;
        int32_t zone = 0;
        std::chrono::steady_clock::time_point started{}, due{};
        uint32_t ticks = 0;
    };
    std::optional<QuestObjectUse> quest_object_use;
    // A world event's reward (net/game_server/dynamic_event_chests.inl): the reward chests open here, by the book's
    // actor id, and what each slot of the pawn's RewardStorageComponent shows -- which run's store slot, and the stack's
    // GUID; empty: a free slot. The client has one reward storage, the runtime one store per run.
    std::map<std::string, aoc::net::PopulationDelivery> event_chest_views;
    struct EventRewardSlot {
        uint64_t run = 0;
        size_t run_slot = 0;
        std::string guid;
    };
    std::vector<std::optional<EventRewardSlot>> event_reward_slots;
    // The reward chest whose press last opened the reward window here (its book actor id; empty: none did). A take goes
    // through it: the runtime refuses one when that chest is gone or the player is past its reach (M3 review F2).
    std::string event_reward_window_chest;
    // The traders' InteractableComponents open on this connection, by the
    // trader's actor ObjectId (trading.inl, `trader_opens_for`): the IC
    // variant each was opened in (world/trader_interactable.h) -- a 78 is
    // read by that variant's inputs -- and, for the "retail" variant, what
    // its InteractVisibleStateMap has told the viewer of "Sell Crate" (key
    // 0): nothing yet, true or false, under which ReplicationID, and the
    // map's ArrayReplicationKey as last sent, so a crate going on or off the
    // back goes out as a delta (`sync_trader_sell_crate`). Written when the
    // open is built, dropped once the view is gone, reset with a new
    // handshake.
    struct TraderIcView {
        std::string variant;
        uint32_t visible_array_key = 0;
        std::optional<bool> sell_crate;
        uint32_t sell_crate_replication_id = 0;
        bool resync = false;  // the back changed while the open was going out
    };
    std::map<uint64_t, TraderIcView> trader_ics;
    // The NPC dialogue on this connection's controller (dialogue.inl,
    // docs/trading.md "Dialogue"): CurrentDialogueInstance as last sent --
    // every update is a delta against it, and one that changes nothing
    // sends nothing -- and, while a dialogue is open, whose it is: the NPC
    // actor it names as its source, its root, a trader's outpost (empty for
    // any other NPC), and whether a store the dialogue opened is showing.
    // The instance lives on the controller, which outlives a pawn, so only
    // a new handshake empties it, as `callouts`.
    struct DialogueReplication {
        aoc::protocol::emit::DialogueInstanceWire sent;
        struct Active {
            uint64_t npc = 0;          // the NPC actor's ObjectId
            std::string npc_name;      // "the Aven's End trader", for the log
            uint64_t root = 0;         // its DialogueRootId
            std::string outpost;       // world::TradeOutpost::key, for a trader
            double reach_cm = 500;     // how far a choice is taken from, and where it closes
            bool store_open = false;
            uint64_t target_node = 0;  // the node the NPC belongs to (StarterNpc::node), 0: none
            uint64_t item = 0;         // an item's dialogue (features/item_dialogue): the item used, and npc 0
            // A starting-area character's (story_quests.inl): its spawn
            // record, which quests and talk objectives are keyed by, and the
            // sub-dialogue queued now -- a Confirmation's Yes/No, a quest to
            // accept -- which the next 834 SubDialogue answers.
            uint64_t spawn = 0;
            struct Pending {
                uint8_t type = 0;          // ESubDialogueType
                uint64_t node = 0;         // the Confirmation, AcceptQuest or TurnIn node
                uint64_t next = 0;         // where Yes / Accept goes: the node's OnSuccessNode
                uint64_t quest = 0;        // AcceptQuest's
                std::array<uint32_t, 4> preview{};
                aoc::protocol::emit::DialogueInstanceWire before;  // what shows again on No
                // A QuestComplete's: the dialogue actions that complete the
                // quest, held until its Accept, and where they came from.
                std::vector<aoc::world::DialogueAction> actions;
                std::string where;
                uint64_t then_node = 0;  // a choice's: the node whose OnEnter runs after them
                // A choice that also fires a Teleport (action_teleports.inl)
                // and queued this window: its response, which moves the
                // player once the window is answered, either way. 0: none.
                uint64_t then_teleport = 0;
                // A choice that closes the dialogue ("Count me in." to Merwyn)
                // and queued this window: the dialogue closes once it is
                // answered, not before (closing first took the window away).
                bool then_close = false;
                // A hand-over at a TurnIn node (Ash's "Ironface?", Soonu's
                // gear) queued this window: once accepted, what follows the
                // node shows (story_quests.inl show_after_hand_in).
                uint64_t after_hand_in = 0;
            };
            std::optional<Pending> pending;
            // The Demote the trainer asked the client to confirm (certifications.inl): gone with the dialogue.
            std::optional<aoc::professions::DemoteOffer> demote_offer;
            // The nodes this dialogue has shown, each once, first shown first (story_node_shown): when it ends, the OnExit
            // of these run (close_dialogue, world/dialogue_exit.h -- a rule of ours, approved 2026-10-17).
            std::vector<uint64_t> visited;
            void visit(uint64_t node) {
                if (node && std::find(visited.begin(), visited.end(), node) == visited.end()) visited.push_back(node);
            }
        };
        std::optional<Active> active;
        void reset() { sent = {}; active.reset(); }
    };
    DialogueReplication dialogue;
    // The player's account combat settings, auto-attack among them
    // (combat_settings.inl, protocol/emit/combat_settings_codec.h): what the
    // client's last ServerUpdateAccountCombatSettings carried, and whether
    // the controller's CharacterInGameSettings.CombatSettings went back with
    // it. The client sends them at every login, so only a new handshake
    // empties this.
    struct CombatSettingsReplication {
        std::optional<aoc::protocol::emit::CombatSettingsCodec::Values> values;
        bool sent = false;
        void reset() { values.reset(); sent = false; }
    };
    CombatSettingsReplication combat_settings;
    // Native ServerSetPvpFlag: CombatInfo+0x144 bit 2 (UCharacterCombatInfo::bPvPForceFlag, every class).
    // Read by the permission resolver GameServer::pair_permissions and echoed back to the client
    // (replicate_pvp_force_flag); reset with this connection.
    bool pvp_force_flag = false;
    // Scoped to `run_admitted_trigger` from `ServerTriggerAbility::bPvPForceFlag` so ch14 triggers
    // racing ahead of ch3 `ServerSetPvpFlag` admit without mutating persistent `pvp_force_flag`.
    bool trigger_pvp_force = false;
    bool pvp_force_sent = false;
    // Last PlayerCombatInfo bInCombat (h16) and bInPVPCombat (h17) bits sent to this pawn
    // (`replicate_player_combat_flags`, docs/duels.md:26-27); reset on reconnect.
    bool in_combat_sent = false;
    bool in_pvp_combat_sent = false;
    std::chrono::steady_clock::time_point experience_debt_death{};
    // The death (`died_at`) whose Corruption loss is settled: settle_player_death runs on every keepalive while the
    // character lies dead, and a death takes Corruption off once (PvpFlags::corruption_lost, docs/pvp-corruption.md).
    std::chrono::steady_clock::time_point corruption_lost_death{};
    std::optional<int64_t> experience_debt_sent;
    uint32_t experience_debt_key = 0;
    // The shrine a 146 (`SendClientPromptForHomeAttunement`) last asked this
    // connection about, until its 142 answers or the pawn opens again
    // (net/character/emberspring_attunement.h, `HomeAttunePrompt`; retail's
    // `CachedHomeAttuneChoice`). Every 142 clears it, whatever it answers.
    std::optional<aoc::net::HomeAttunePrompt> home_attune_prompt;
    // When the character last sent a move on its own pawn channel. A
    // teleport can only answer such a move, so one is refused while the
    // character sends none -- which is what riding a mount looks like
    // (docs/mounts.md).
    std::chrono::steady_clock::time_point pawn_move_at{};
    // What a creature's movement timestamp (handle 31) counts from on this
    // connection: when its state was made. The client rounds its own
    // smoothing clock to a float every frame (protocol-ref), so
    // a stamp past 2^18 s -- three days -- would step it in 31.25 ms and
    // one past 2^19 s stop it; a connection's own age stays far below
    // (docs/replicated-movement.md, "Handle 31 is how the client smooths a creature").
    // Every server-made movement update to this connection is stamped on it, a pet's and a mount's as a creature's:
    // stamped on the server's uptime instead, a pet stuttered from the third day and stood running in place from the
    // sixth (#1749, #1795).
    std::chrono::steady_clock::time_point movement_clock_began = std::chrono::steady_clock::now();
    float movement_stamp(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const {
        return static_cast<float>(std::chrono::duration<double>(now - movement_clock_began).count());
    }
    // When the client last had a streamed level made visible
    // (`send_client_ack_update_level_visibility`). A teleport holds a living
    // player until this has gone quiet: the ground at the new place is in.
    std::chrono::steady_clock::time_point level_visibility_at{};
    bool inventory_snapshot_probe_sent = false;
    bool equipment_restore_sent = false;
    // Incremented each time `restore_equipment` sends `kEquipmentStorage` to the client; sport fishing compares
    // this against the hook-time epoch to detect whether the client already saw a post-hook equipment snapshot.
    uint64_t equipment_restore_epoch = 0;
    // Once per login, not retried when equipment containers are re-delivered.
    bool item_bag_repair_checked = false;
    // Once per login as well: the login's delivery of the containers has
    // begun. It fills Health, Mana and Stamina, and a re-delivery leaves them
    // as they are (features/inventory/net/login_vitals.h).
    bool login_delivery_begun = false;
    // The login's sort of quest items left something where it does not
    // belong, and the log said so: every re-delivery (a mount, a death, a
    // data request) sorts again, and a full quest storage is not news twice.
    bool quest_sort_reported = false;
    // The item ids the last !giveitem search offered this connection, so the
    // player can pick one by its number instead of typing the whole name. The
    // client sends chat only on Enter, so a suggestion while typing is not
    // possible (docs/chat-commands.md); this is the round trip that replaces
    // it, and it lives as long as the connection.
    std::vector<uint64_t> giveitem_choices;
    // The same for !grant: the ability records the last ambiguous name
    // offered, for `!grant #n [slot] [bank]`.
    std::vector<uint64_t> grant_choices;
    // The placement ids the last `!rares` search listed, nearest first, for
    // `!rares tp <n>` -- the same round trip giveitem_choices/grant_choices
    // already are, keyed by GatherableSpawnApplier's own placement id rather
    // than a design-record id (net/gatherable_spawns.h).
    std::vector<uint64_t> rares_choices;
    // Which GM-spawned creatures were spawned from this connection, by their
    // placement id, and the last one `!spawnmonster` asked for. `!nudge` and
    // `!walk` move a creature by sending on its channel, and each connection
    // has its own channel for it -- a creature-class spawn stands in the
    // world for everyone, open on each viewer's channel, a captured template,
    // dummy or bot body only on its spawner's -- so the move goes to every
    // viewer on that viewer's own (net/game_server/npc_movement.inl).
    std::set<std::string> gm_spawned;
    std::string last_spawned_monster;
    // Each worn resource bag's storage component exists on the client once its
    // creation block was sent; it lives as long as the connection. The class
    // export goes out once, and the OwnerInfo container array is re-sent only
    // when the set of worn bags changes.
    // The GUID of each bag slot's component while it exists on the client;
    // every creation takes a fresh GUID from the player block.
    std::array<std::optional<uint64_t>, 3> resource_bag_component{};
    // The bag item (its instance id) each component was created for: a bag swapped straight for another in its slot is
    // a component destroyed and a new one created, as an unequip then an equip are.
    std::array<std::string, 3> resource_bag_component_item{};
    uint32_t resource_bag_creations = 0;
    // The StorageMaxStackSizeModifiers each existing bag component carries.
    std::array<std::optional<std::vector<aoc::protocol::emit::ResourceStorageReplicationCodec::StackModifier>>, 3> resource_bag_modifiers_sent{};
    // The Storage Clerk's dynamic components (features/warehouse): their GUIDs are minted from the player block's
    // 128..255, the two class exports go out once, and the carried side of the last deposit or withdrawal waits here for
    // its 236s (GameServer::warehouse_send_inventory_events).
    uint32_t warehouse_creations = 0;
    bool warehouse_classes_exported = false;
    std::optional<std::pair<aoc::items::InventorySnapshot, aoc::items::InventorySnapshot>> warehouse_change;
    // The stat FastArray the client holds: its key and every item sent, by
    // stat record, so sheet and vital changes go out as reliable deltas.
    uint32_t stat_array_key = 0;
    // What idx 26/28/29 of the node table this connection has been sent
    // (features/nodes/net/node_levels.h): the keys the next change_records()
    // needs to build its own header on top of.
    aoc::net::world_state::NodeFieldKeys node_keys;
    // The array key of the GameState's EstateIDToOwnerGuid map (field 25) this connection has been sent
    // (features/freeholds/net/freehold_service.h): the key the next change is built on. Zero while it holds no map, or
    // lost track of it with a failed send.
    uint32_t freehold_owner_key = 0;
    // The GameState's ReplicatedGlobalQuestCache (field 32: the live world events, everyone's;
    // features/dynamic_events/wire/global_quest_codec.h) as this connection holds it (net/game_server/dynamic_events.inl):
    // `global_quest_open` while it takes the changes -- from its world entry, which sends the whole list (nothing while
    // the list is empty) -- and `global_quest_key` the array key the next add, participants change or delete is built on
    // (0: it holds the empty list it entered with). A failed send ends both; its next world entry sends the list again.
    bool global_quest_open = false;
    uint32_t global_quest_key = 0;
    // The nodes whose summary (232) this connection has been sent: a change of a node's mayor message is pushed to
    // these (NodeLevelService::push_summary), the others read it when they ask.
    std::set<int64_t> node_summaries;
    // Every reliable bunch sent, by the packet that carried it, until the
    // client acknowledges the packet -- or reports it lost, when the bunch
    // goes out again (net/reliable_resend.h). The bootstrap's native bunches
    // and a population channel's close are kept since 2026-09-22, a
    // lingering field's close since 2026-09-23; the exceptions still standing
    // -- the spliced captured packets (a marker only), the mount's bunches
    // and its close, and the send_bunch_packet emitters -- and why are at
    // GameServer::send_kept.
    aoc::net::ReliableResend reliable_resend;
    // When the record last said it had to forget unacknowledged bunches
    // (GameServer::warn_forgotten_reliable); one warning per ten seconds.
    std::chrono::steady_clock::time_point reliable_resend_warned_at{};
    std::map<uint64_t, std::pair<uint32_t, float>> stat_items_sent;
    // The character's revision at the last pass of GameServer::replicate_stat_array that left the client holding every
    // item; 0, which no revision is, when stat_items_sent was set some other way.
    uint64_t stat_items_revision = 0;
    std::chrono::steady_clock::time_point last_regeneration{};
    // LastInCombatTime for PvP: a damaging blow dealt to or taken from another player (GameServer::mark_pvp_combat).
    aoc::world::CombatTimer pvp_combat;
    bool resource_bag_class_exported = false;
    std::optional<std::array<std::optional<uint64_t>, 3>> owner_info_containers_sent;
    bool chat_welcome_sent = false;
    // EMemberStatus on the OwnerInfo component, sent once for a game master
    // (docs/gm-mode.md); the client's default Member needs no bunch.
    bool member_status_sent = false;
    // The stored mayor/citizen pair and what was sent of it (node_roles_view.h).
    NodeRolesView node_roles;
    // develop-sync (decision D1): develop's WalletView is gone. What the
    // client's OwnerInfo.Currencies holds is `wallet` above
    // (net/character/wallet_replication.h, `GameServer::replicate_wallet`),
    // the one replicator for every currency, copper included.
    // Whether the ClientRestart pawn bunch exported the OwnerInfo component,
    // which it does only under --restore-equipment
    // (GameServer::send_client_restart_native). MemberStatus is addressed to
    // that component's GUID, which a client that never had it exported
    // cannot resolve.
    bool owner_info_exported = false;
    // Whether MemberStatus is still owed: a game master whose OwnerInfo went
    // out and whose pawn channel is open (ClientRestart's own readiness, not
    // the stat sheet -- MemberStatus is OwnerInfo's and owes the stat design
    // nothing, issue #3) and has not had the bunch yet.
    bool member_status_owed(const aoc::world::CharacterSnapshot& s) const {
        return s.identity.game_master && owner_info_exported && character_replication.ready()
            && !member_status_sent;
    }
    // Whether the stored mayor/citizen pair is still owed at login: the OwnerInfo
    // component the bunch is addressed to was exported and the pawn channel is
    // ready, the same two gates MemberStatus reads above -- without that one's
    // own `game_master` term, since whether *this* character has a row at all
    // is what the database read behind this flag already decides.
    bool owner_info_ready() const { return owner_info_exported && character_replication.ready(); }
    bool node_roles_owed() const { return node_roles.owed(owner_info_ready()); }
    // What GameServer::replicate_character_state does with it every
    // heartbeat: send what is owed, and only once `send` reports it went out
    // mark it sent. A failed send stays owed and is tried again on the next
    // heartbeat. The GM tag (`raise_gm_tag`) is PlayerInfo's, not
    // OwnerInfo's, so it is timed once per connection for a game master
    // whose pawn is ready: behind MemberStatus where OwnerInfo was exported,
    // at once where it was not.
    template <typename Send>
    void offer_member_status(const aoc::world::CharacterSnapshot& s, std::chrono::steady_clock::time_point now,
                             std::chrono::steady_clock::duration tag_delay, Send&& send) {
        if (member_status_owed(s) && send()) member_status_sent = true;
        if (s.identity.game_master && character_replication.ready() && !gm_tag_timed
            && (member_status_sent || !owner_info_exported)) {
            gm_tag_timed = true;
            gm_tag_due = now + tag_delay;
        }
    }
    // GameServer::replicate_character_state's heartbeat offer, and `!mayor`'s
    // immediate one, behind the OwnerInfo gate (node_roles_view.h carries the
    // rules). The wallet is `GameServer::replicate_wallet`'s (decision D1).
    template <typename Send>
    void offer_node_roles(int64_t mayor, int64_t citizen, Send&& send) {
        node_roles.offer(owner_info_ready(), mayor, citizen, std::forward<Send>(send));
    }
    uint32_t subobject_rpc_logs = 0; // research cap, see log_subobject_rpc
    // Which (field, payload bits) shapes the log already carries. A shape
    // that has not been seen is always logged, whatever the cap says, so a
    // rare call -- a hit verification among hundreds of triggers -- cannot
    // fall off the end of the research budget.
    std::set<std::pair<uint32_t, uint64_t>> subobject_rpc_shapes;
    bool known_abilities_sent = false;
    // What was sent last, so a changed loadout -- a swapped weapon brings its
    // own basic attack -- is recognised and sent again. KnownAbilities holds
    // only the drawn set's attack, so a Q swap changes this without changing
    // `records_to_load` below.
    std::vector<uint64_t> known_abilities;
    // The RecordsToLoad array last sent, separately from KnownAbilities: it
    // holds both weapon sets' attacks, and the client never unloads a record
    // once it has one (docs/abilities.md), so it changes only when equipment
    // does, never on a bare weapon-set swap.
    std::vector<uint64_t> records_to_load;
    // The subset of `records_to_load` that remote viewers of this character need on its remote
    // AbilityComponent (own abilities, weapons, mount/boat/item casts; excludes world monster shots
    // and pet attacks that each viewer's own local pawn already loads). Empty falls back to `records_to_load`.
    std::vector<uint64_t> remote_records_to_load;
    // The weapon skill line the client holds, for the same reason.
    uint64_t weapon_skill_line_sent = 0;
    // Stands in `weapon_skill_line_sent` once the empty block (no weapon drawn) is with the client, so an
    // ability refresh with the hand still empty does not send it again; a reset to 0 sends it afresh.
    static constexpr uint64_t kNoWeaponLineSent = ~uint64_t{0};
    bool alignments_sent = false;
    // The caravan events this character is in, each as an alignment (Event_Attacker or Event_Defender, the event's InstanceGuid):
    // what CaravanEvent told GameServer (alignment_added / alignment_removed), appended to GameServer::pawn_alignments so the login,
    // the guild's list, every resend and the pair permissions all carry them. Kept with the connection, not with the quest keys:
    // a new handshake resets those, and the membership is the event's.
    std::vector<aoc::protocol::emit::Alignment> event_alignments;
    // The confirmations the client is still running, by the ability each one
    // belongs to, so one can be taken back without disturbing the others.
    //
    // It is a map rather than a single item because more than one ability is
    // live at a time: a block is held while swings happen inside it, and the
    // array the client reads is a fast array that holds as many entries as
    // there are. Keeping only the newest meant every swing took the block out
    // of it, after which the client had no active block, predicted a new one
    // every 33 ms, and watched each prediction die -- the flicker.
    std::map<uint64_t, uint32_t> active_ability_items;
    // The uses the server started itself (`!cast`) whose end item is still
    // owed (net/server_cast.h).
    aoc::net::ServerCasts server_casts;
    // `Cooldowns` is its own fast array on the same component, so it counts
    // its own replication keys and keeps its own entry per ability.
    // What a charge-based ability owes (abilities/charged_cooldown.h).
    using ChargedCooldown = aoc::abilities::ChargedCooldown;
    std::map<uint64_t, ChargedCooldown> cooldowns;
    std::map<uint64_t, uint32_t> cooldown_items;
    uint32_t cooldown_array_key = 0;
    uint32_t cooldown_item_id = 0;
    // The probe's entry, kept apart from the ones a real use owns so that
    // reading the client's array back measures one of them at a time.
    uint32_t cooldown_probe_item = 0;
    uint32_t cooldown_probe_sends = 0;
    // The clock an absolute time is stated on, told to the client once at login (send_client_time).
    bool client_time_sent = false;
    // The time of day this client was last told, which clock that is, and the GameState scalars it holds
    // (world/world_time.h, net/game_server/world_time.inl). A relog opens a fresh GameState, so it starts over; the
    // client's game instance does not, so what it runs at is unknown until the scalars are stated again.
    aoc::world::ConnectionTime world_time;
    uint32_t skill_array_key = 0; // the FastMap key the client holds for the skill purchases
    // SkillTreePurchasesFastMap's own per-item replication id, one per tree
    // and stable for the life of the connection (send_skill_purchases), kept
    // the way `cooldown_items`/`cooldown_item_id` above keep one per ability.
    // The codec used to hardcode this to 1 for every tree, so a second tree
    // sent in the same session landed on the same FastMap element as the
    // first; retail gives each tree its own id, in the order first sent
    // (ten trees under ids 1 to 10 at login: captures.zip,
    // unstuck_death_dying/aoc_tank_dying_20260203_172417.pcap frames
    // 3154-3156). A purchase answer reuses the tree's own id, e.g.
    // Weapon_1H_Axe as id 7 in `aoc_axe_weapon_tree_assign_abilities.pcap`
    // #371 and `aoc_weapon_tree_confirm_changes.pcap` #248, and the Tank
    // tree as id 1 in `aoc_tank_skill_tree_assign_abilities.pcap` #225.
    std::map<uint64_t, uint32_t> skill_tree_items;
    uint32_t skill_tree_item_id = 0;
    bool stored_skills_sent = false;
    // The level the automatic ranks were last handed out for; a level-up in
    // the same session hands out the next ones (docs/abilities.md).
    uint32_t skills_granted_at_level = 0;
    // The passives standing on the character for the skills it holds, by
    // effect record id, so a change of skills grants and revokes only the
    // difference (sync_granted_passives). Only what went on: a grant that
    // did not is asked for again (`settle_passives`).
    std::set<uint64_t> passives_standing;
    uint64_t passives_synced_revision = 0;
    std::string passives_synced_weapon;
    // The guild buffs standing on the character, effect record id -> stacks
    // (sync_guild_effects, features/guilds/data/guild_effects.h): what its
    // guild's skill ranks grant, none outside a guild.
    std::map<uint64_t, int> guild_effects_standing;
    uint64_t guild_effects_synced_revision = 0;
    uint64_t guild_effects_synced_char_revision = 0;
    std::set<uint64_t> set_bonus_standing;
    // The stat-granted passives standing on the character (sync_stat_granted_effects, net/character/stat_granted_effects.h).
    std::set<uint64_t> stat_granted_standing;
    uint64_t stat_granted_synced_revision = 0;
    // The `EquipmentService::set_bonus_generation_for` the standing set bonus effects were put on against; when the
    // gear moves on, they go on again (sync_set_bonus_effects, #785).
    uint64_t set_bonus_generation = 0;
    // When the login's ability refresh and weapon nudge are owed, from the
    // first send of its abilities and again from the end of its login hold
    // (net/character/login_weapon_passes.h). The client acts on
    // OnRep_RecordsToLoad, which only fires on a change and only reaches a
    // system that is already listening, so the first send right after login
    // can go unheard (docs/abilities.md); and it builds the character's mesh
    // after the first sends, and what was attached to the hand before the
    // build is gone with it (docs/held-items-wire.md).
    aoc::net::LoginWeaponPasses login_weapon_passes;
    // The station craft in progress (crafting_state.h, features/crafting/net/station_craft.h).
    CraftingState crafting;
    // When the drawn weapon set was last answered to this client -- a swap it
    // asked for, a swap made by its own swing, a resend of both -- for
    // `WeaponSetPolicy`, which waits `kSettle` before it takes what the client
    // sends as spoken from the state the answer has since replaced.
    std::optional<std::chrono::steady_clock::time_point> weapon_set_answered;
    // When General_Unstuck's hit lands and kills the character who pressed it (GameServer::handle_unstuck_use, settle_unstuck);
    // empty when none is pending. Cancelled with the use.
    std::optional<std::chrono::steady_clock::time_point> unstuck_due;
    // How long ago that was; a day when there has been no answer yet.
    std::chrono::milliseconds since_weapon_set_answered(std::chrono::steady_clock::time_point now) const {
        if (!weapon_set_answered) return std::chrono::hours(24);
        return std::chrono::duration_cast<std::chrono::milliseconds>(now - *weapon_set_answered);
    }
    // Experience on the other clocks as last seen, so a changed weapon level
    // is stored and its tree reconciled without a relog.
    std::map<uint64_t, int64_t> leveling_seen;
    // Whether skills_granted_at_level and leveling_seen hold the character as it stood when this connection first
    // looked, so the refreshes compare against what it had then: seeded at login by send_stored_skills, and for a bot,
    // which never gets the stored skills, by its first refresh. Unseeded, a level-25 bot was compared against 0 and
    // played a level-up of everything it already had on every join (MR 14 review).
    bool leveling_baseline_set = false;
    // Seeds both from `level` and `experience` the first time it is asked on this connection and says so (the
    // caller then plays nothing); false, and nothing changed, once they are seeded.
    bool seed_leveling_baseline(uint32_t level, const std::map<uint64_t, int64_t>& experience);
    // The record name of the wielded weapon's skill line, which is also its
    // skill tree's name.
    std::string weapon_skill_line;
    // The actor the player has targeted, as the client names it: the Offensive slot of
    // ServerSetActiveTarget, which is the only one a client without Dual Mode sends.
    aoc::protocol::emit::FIntrepidNetworkGUID active_target;
    // The Defensive slot (EActiveTargetSlot::Defensive), set only with Dual Mode on
    // (Targeting.bEnableDefensiveTarget). Empty while the client names no friendly target.
    aoc::protocol::emit::FIntrepidNetworkGUID defensive_target;
    // Resolved actor from the current `ServerTriggerAbility::Targets`
    // (`TArray<UPrimitiveComponent*>`), e.g. a raid-frame mouseover cast (#1376).
    // Scoped to `run_admitted_trigger` and restored on exit; never overwrites
    // `active_target` or `defensive_target`.
    std::optional<aoc::protocol::emit::FIntrepidNetworkGUID> trigger_target_override;
    // Character FGuid last reported by `APlayerCharacter::ServerSetHoverTargetGuid`
    // (pawn field 181); used when `Targeting.bEnableHoverCasting` is on (#1428).
    std::optional<std::array<uint32_t, 4>> hover_target_guid;
    // Who a helping ability aims at: the active trigger's explicit target when
    // one resolved, else the defensive target while held, else the one
    // selection a client without Dual Mode has.
    const aoc::protocol::emit::FIntrepidNetworkGUID& help_target() const;
    // Who a harming ability aims at: the active trigger's explicit target when
    // one resolved, else the offensive active target, else the defensive target
    // (Dual Mode / Action Camera puts clicked NonCombatants there, protocol-ref).
    const aoc::protocol::emit::FIntrepidNetworkGUID& harm_target() const;
    // The harvest in progress, if any (docs/gathering-wire.md). Connection
    // state, not persisted: a restart mid-harvest simply loses it, the same
    // as retail losing an in-flight cast.
    std::optional<aoc::world::GatheringSession> gathering;
    // When `gathering` was committed, on the clock `last_moved_at` keeps: a
    // move after it (past world::kHarvestMoveGrace) ends the harvest
    // (world/gathering/harvest_interrupt.h).
    std::chrono::steady_clock::time_point gathering_began{};
    // CalloutQueueReplication bookkeeping (docs/gathering-wire.md "Bag full:
    // callout instead of loot") -- a monotonically increasing
    // ArrayReplicationKey and ReplicationID per connection, retail's delta
    // form (BaseReplicationKey = the previous ArrayReplicationKey this
    // connection sent). Not persisted: connection state, like `gathering`.
    uint32_t callout_array_key = 0;
    uint32_t callout_next_replication_id = 1;
    // The callout sent by send_expiring_callout (its ReplicationID: the bag-full
    // line of send_inventory_full_callout, the player trade's cooldown line),
    // waiting to be deleted again about 3s later by expire_gathering_callout
    // (pkt 1100 is +3.033s after pkt 904 in the capture) -- one pending
    // deletion at a time, since a second callout before this one
    // fires folds it into that send's own delta instead of scheduling a
    // second (docs/gathering-wire.md).
    std::optional<std::pair<uint32_t, std::chrono::steady_clock::time_point>> callout_pending_delete;
    bool actionbar_sent = false;
    size_t unhandled_rpc_logs = 0;
    uint32_t mounts_spawned = 0;
    // The mount this player has out, if any: one at a time, as in retail,
    // where using the item again or dismissing puts the old one away.
    // Cleared when it is put away and on a fresh connection. No sequence is
    // kept: the channel's own entry in `last_outgoing_reliable_chseq` is what
    // the close continues from (docs/mounts.md).
    using MountStatusEffectView = aoc::net::MountStatusEffectView;
    struct ActiveMount {
        aoc::protocol::emit::FIntrepidNetworkGUID actor{};
        uint32_t channel = 0;
        uint64_t item_id = 0;
        std::string name;
        bool ridden = false;
        // The owner's FGuid. The ride input is the owner's alone, and it is
        // opened again for them when a rider gets off.
        std::array<uint32_t, 4> owner{};
        // Where it is and which way it faces, so it can be stopped where the
        // rider left it and walked away from there when it is dismissed.
        // The moves the client sends on the mount's channel while it is
        // ridden keep it, so it is also where getting off puts the rider
        // down; the same moves feed `position_current` too, which the
        // character's own moves also set.
        aoc::net::CharacterPosition where{0, 0, 0};
        double facing = 0;
        // A stun or root on the mount itself (its own effects, `mount_effects_`) holds it where it stands, and the
        // rider with it, seated: the mount's moves are corrected back as a locked player's are
        // (net/character/walk_hold.h), on the mount's channel, where retail answers them. Gregory, 2026-10-13: a
        // design decision, not a capture.
        aoc::net::WalkHold ride_hold;
        // The moves on its channel the server refused (`GameServer::try_parse_bunch`): a restricted volume's (docs/restricted-volumes.md "Who is
        // asked") and the anti-cheat ride judge's (`judge_vehicle`, a Speed finding far over the class's speed; docs/anticheat.md entry 12). Each
        // move's own timestamp (`PackedCharacterMove::timestamp_bits`), kept until the receive path answers it on the mount's channel with the
        // correction that puts the mount back at `where`, through the same answer a held ride's move gets (`ride_hold` above). Emptied by the
        // packet that carried them.
        std::vector<uint32_t> refused_moves;
        // Its stat array's last key, so a change chains onto what the client
        // already holds rather than resetting the sheet.
        uint32_t stat_key = 0;
        // While its Sprint is up.
        std::optional<std::chrono::steady_clock::time_point> sprint_until;
        // Its Dash: the record the opened class's AbilityComponent knows
        // (MountClass::sprint_ability), the one the bar, the open,
        // KnownAbilities and the trigger name --
        // MountAbility_Sprint_AllowSwimming for the swimmers.
        uint64_t sprint_ability = 0;
        // The Dash's window and the mount AbilityComponent's Cooldowns as the
        // client was told them (net/npc/mount_sprint.h): a fresh actor's
        // array, so a new summon starts it over -- with the rider's last Dash
        // carried onto it while that window runs (ClientState::mount_dash).
        aoc::net::MountSprint sprint;
        // A summoned mount's appear effect runs for a moment and a dismissed
        // one walks away before its actor goes; both end on the clock rather
        // than on anything the client says.
        std::optional<std::chrono::steady_clock::time_point> summoning_until;
        std::optional<std::chrono::steady_clock::time_point> dissolving_until;
        // The mount class's own seat socket (MountClass::rider_attachment_socket,
        // world/mount_catalog.h), recorded at the summon so a later 78 seats the
        // rider on the same socket; empty falls back to kMountSocket. Last, so
        // an aggregate that names the fields above in order leaves it empty
        // rather than meaning something else.
        std::string rider_socket;
        // Compensating RelativeScale3D (1 / opened->mesh_scale) sent on FRepAttachment (handle 11) so riders
        // attached to a scaled mount's CharacterMesh0 keep 1.0 world scale (protocol-ref; retail pkt 3859).
        double rider_scale = 1.0;
        // A crate mule's saddle bags (docs/trading.md 4.6): bound after its
        // open (GameServer::send_saddle_bags), and how often each bag's
        // "Place Crate" was used on this actor -- the count its
        // InputEffectStatus carries (SaddleBagCodec::effect_status); the
        // first use names the player as well. A new summon is a new actor,
        // and counts from 0 again. What the bags hold is the mule item's, not
        // this actor's (CharacterPersistence::mule_cargo).
        bool saddle_bags = false;
        std::array<uint32_t, 2> saddle_bag_uses{};
        // The mule's MuleStorageState (SaddleBagCodec: Empty 0, Half 1, Full 2) as the server last wrote it for its
        // owner: the summon open's h12 (0 when the open has none), then every change block on its channel
        // (send_saddle_bag_used, the put-away's drop_despawning_mule_cargo), set where the block is built, whether or
        // not that send arrives. It is what RemotePlayers brings each onlooker's copy of the mule to (docs/trading.md
        // 4.6).
        uint8_t mule_storage = 0;
        // The speed factor of the summoned item's rarity (config/mount-stats.json "rarity_speed", docs/mounts.md
        // "Speed by rarity"): this server's own rule, set at the summon, multiplied into GameServer::mount_speed.
        float rarity_speed = 1.0f;
        // Its class's own run speed, cm/s (config/mount-stats.json, docs/mounts.md "Speeds by class"), set at the summon from the real mount's
        // class: what the anti-cheat's ride judge holds it to on the ground (`judge_vehicle`). 0 = unknown, the module's default. `swim_cm_s` the
        // same swimming (0: its run speed); `grounded` a class the file knows and names no fly speed for, whose flight is corrected.
        double run_cm_s = 0.0;
        double swim_cm_s = 0.0;
        bool grounded = false;
        // The class it was opened as: the item's own, or the one a worn
        // mount cosmetic dressed it as (world/mount_catalog.h, `dress_mount`),
        // and whether that class names a UMountComponent and an
        // InteractableComponent -- the summon exported each only then, so a
        // later block addressed to one is sent only then (and not by what
        // the item's own class would have named).
        std::string class_path;
        bool has_mount_component = false;
        bool has_interactable = false;
        bool allows_underwater_breathing = false;
        uint64_t cosmetic_item_id = 0;   // the cosmetic that dressed it; 0: none
        // How many of the moves on its channel were answered there
        // (protocol/emit/mount_move_ack_codec.h, game_server_receive.inl),
        // for the put-away's log line: a ride with none never had a move
        // read. Where the mount is and which way it faces are `where` and
        // `facing` above.
        uint64_t answered_moves = 0;
        // What its open was made of (the inputs of aoc::net::summoned_mount_open), kept so the players near the owner
        // can be shown the same mount (RemotePlayers). Shared, immutable: the class pointer inside names the catalog's
        // own entry, which outlives every connection.
        std::shared_ptr<const aoc::net::SummonedMount> summon;
        // What the moves its rider sends on its channel say (velocity between neighbouring moves, input bits, the clock),
        // fed by the receive path next to `where` and `facing`: the players watching the ride are told the same.
        aoc::players::MoveStream moves;
        // The InteractableComponent zone the rider got on by (ride_mount): the seat the owner has, and the one the players
        // watching are seated in.
        uint16_t ride_zone = 2;
        // Whether its moves are on a floor (world/contender_ground.h): the movement mode of each move on its channel,
        // fed next to `where`, and stood on the ground again by `ride_mount`. What a creature asks of a rider's floor
        // where the heights file has none (`contender_floor`; Discord bug #16): walking, they are noticed as anybody is.
        aoc::world::MountFooting footing;
        // Its own fall, from the moves its rider sends on its channel (features/players/net/fall_tracker.h): retail's
        // fall tick has one caller, UMountComponent::TickComponent (protocol-ref), which runs it on the mount, and a
        // landing is priced on the mount's own sheet (GameServer::land_mount_fall; docs/fall-damage.md "Mounts").
        // Fed only while ridden, and reset at every mount-up and dismount.
        aoc::players::FallTracker fall;
        // Its health (world/mount_vitals.h; docs/mounts.md "Health"): the sheet of its item's own class -- a mount a
        // cosmetic dresses keeps its item's, as retail's dressed open does -- what it has left, and the key its item's
        // health is kept under between summons (GameServer::mount_vitals_). A blow keeps it in combat until
        // `struck_until`; `combat_shown` is the bInCombat its CombatInfo was last told, and `health_sent` the Health its
        // owner's client was.
        std::shared_ptr<const aoc::world::MountSheet> sheet;
        aoc::world::MountVitals vitals;
        std::string vitals_key;
        std::optional<std::chrono::steady_clock::time_point> struck_until;
        bool combat_shown = false;
        float health_sent = 0;
        // Mount CurrentEffects is separate from Sprint's Cooldowns array.
        MountStatusEffectView status_effect_view;
        // Its road (GameServer::update_mount_road, world/road_network.h; docs/mounts.md "Roads"): the
        // Road_Tn_Speed_Mount it is on (0: none), the entry it is held as in the mount's effects (0: not held yet --
        // a summoning mount takes no effect until it is out), what that record adds to MoveSpeedMult, and the road
        // for the log. `road_judged_at`/`road_judged_generation`: where, and on which state of the roads and the node
        // levels, it was last judged, so a mount standing still is not judged again every heartbeat.
        // `road_shape`: which road `road_label` names, compared only and only while `road_judged_generation` is
        // current (a node's platform roads are placed again only when it moves on), so the label follows the mount
        // onto another road that gives the same buff. `road_unshown`: this record's entry cannot be held on this
        // mount -- one on the old sheet (no class in config/mount-stats.json) has no effect view at all -- so its speed
        // is sent, its icon is not, and it is not tried again until the record changes.
        uint64_t road_record = 0;
        uint32_t road_item = 0;
        double road_bonus = 0;
        std::string road_label;
        const aoc::world::RoadShape* road_shape = nullptr;
        bool road_unshown = false;
        std::optional<aoc::net::CharacterPosition> road_judged_at;
        uint64_t road_judged_generation = 0;
        // What its Dash adds while `sprint_until` runs: 0.35 x its MoveSpeedMult when the Dash went on
        // (aoc::world::mount_sprint_bonus), so a road it leaves or finds mid-Dash leaves the Dash's share alone.
        double sprint_bonus = 0;
        // The ship's deck it stands on while nobody rides it (docs/boats.md 4.12 "On the deck"): the one the ride's last
        // move stood on at the dismount, or its summoner's at a summon there (GameServer::dismount_mount, summon_mount).
        // `where` goes with the ship (`carry_deck_mounts`, ship_views.inl), its owner and the players watching it are told
        // this base, and it is let go when the ship is no longer out. None in the world; while ridden `moves.deck` says.
        std::optional<aoc::players::MoveStream::Deck> deck;
        // ReplicatedBasedMovement.BaseID as its owner's client was last told it (NpcEmitter::MovementBase): one step on
        // each change of base, as RemotePlayers steps the viewers'.
        uint16_t base_id = 0;
    };
    std::optional<ActiveMount> active_mount;
    // The window of this player's last mount Dash: the Cooldowns entry it sent (net/npc/mount_sprint.h). The rider's,
    // not the mount's: every summon is a fresh actor whose own array starts empty, so a mount dismissed and summoned
    // again took a Dash at once (#1713). The summon carries a window still running onto the new mount
    // (GameServer::carry_mount_dash). Kept for the connection, as `active_mount` is.
    std::optional<aoc::protocol::emit::AbilityCooldown> mount_dash;
    // The boat out (a ship or the Rowboat) and the harbour state of this
    // session (net/boats/boat_state.h, docs/boats.md 4.2): this connection's,
    // as the mount is, and forgotten with it.
    std::optional<aoc::net::ActiveBoat> active_boat;
    aoc::net::BoatSession boats;
    /// Another player's boat this connection is currently riding at the helm (docs/boats.md 4.14, t_4e00a757).
    struct RiddenBoat {
        std::string owner_key;   // the connection that holds the boat (`clients_`' key)
        uint32_t channel = 0;    // the boat's channel on THIS connection: a population channel, the viewer's ShipView
    };
    std::optional<RiddenBoat> riding_boat;
    /// The ship's radar station this connection mans, its own or its party's owner's (docs/boats.md 4.16), and the potion
    /// launcher's shots it fired that have not landed yet (they land whether or not the gunner is still at the station).
    std::optional<aoc::net::WeaponSeat> manning;
    std::vector<aoc::net::LauncherShot> launcher_shots;
    /// Ships listed on this connection's pawn ActorTrackingComponent (variant 2, docs/boats.md 4.16, #1929),
    /// sharing `sport_fishing.tracking_key`, `next_tracking_item`, and `tracking_exported`.
    aoc::world::boats::ShipRadarState ship_radar;
    /// Whether this player sits at a boat's helm: its own boat's, or as a guest at another player's (`riding_boat`).
    /// What the boat's owner is doing while a guest sails it is not this: `ActiveBoat::ridden` is somebody's.
    bool at_a_boat_helm() const { return riding_boat.has_value() || (active_boat && active_boat->owner_at_helm()); }
    // What this client's PlayerInfo holds of the three mount cosmetic slots
    // -- ground, aquatic, flying record ids, handles 44/47/50
    // (protocol/emit/mount_cosmetic_codec.h) -- once it has been told at
    // login; empty until then. An equip or unequip sends what differs.
    std::optional<std::array<uint64_t, 3>> mount_cosmetics_told;
    // The Summoner's pet, while one stands.
    //
    // A pet is not summoned by a command the way a mount is: the summon
    // ability lands a hit that puts a `Pet.Summon` effect on the caster, and
    // the effect standing IS the pet being out. So its coming and going is
    // not driven from an RPC -- `settle_pets` reconciles the world against
    // whichever of the three effects is held, which also gets the pet-swap
    // rule for free, because the summon hit removes the other two as it
    // applies its own.
    // What a pet does about enemies, and what it does about its owner, IS an
    // RPC's: the pet bar's `ServerSendPetCommand` (pawn field 81) sets the
    // stance, the orders Follow, Stay and Attack, and the skill to cast; the
    // bar's Dismiss and GotoLocation come as triggers (world/pet_orders.h).
    using PetStance = aoc::world::PetStance;
    struct ActivePet {
        aoc::protocol::emit::FIntrepidNetworkGUID actor{};
        uint32_t channel = 0;
        uint64_t effect_id = 0;   // which of the three is standing
        // The standing effect's own `applied` clock, so a recast of the
        // same pet class while it is already out (OverrideAlways evicts
        // and reapplies) is told apart from the ordinary heartbeat: a
        // newer clock than this means `summon_pet` has not sent PetArray
        // or the pet bar for the entry that stands now.
        std::chrono::steady_clock::time_point effect_applied{};
        std::string name;
        // Its record name, `Summoner_Pet_Guardian`: whose skills it casts
        // (`aoc::world::pets_skill`) and which bar it is given (`pet_bar`).
        std::string kind;
        std::array<uint32_t, 4> owner{};
        // Its stance (Defensive until told otherwise: it fights back for its
        // owner but starts nothing), whether it holds its ground and what it
        // is fighting (world/pet_orders.h).
        aoc::world::PetOrders orders;
        std::optional<aoc::world::PetSpot> go_to;   // Go To Location's spot, until it arrives or is told otherwise
        std::chrono::steady_clock::time_point swing_due{};
        // When it may cast a skill again: one takes the place of a swing.
        std::chrono::steady_clock::time_point skill_due{};
        // Its own basic attack, so a swing is something the client can play
        // rather than a number that appears. Resolved at summon from the
        // pet's name: Summoner_Pet_Guardian -> Summoner_Pet_Guardian_Attack.
        uint64_t attack_ability = 0;
        // Strikes from kPetRangedCm instead of walking in: the Mystic always,
        // the Hunter while its StanceSwap has it in ranged stance.
        bool ranged = false;
        std::string attack_name;
        aoc::abilities::CastSectionCatalog::Montage attack_montage;
        uint32_t swing_item = 0, swing_key = 0;
        uint64_t swing_ability = 0;   // what the item playing now plays (its swing or a kit ability)
        bool swing_playing = false;
        bool run_sent = false;   // its last movement update said it was moving
        // PetArray and the pet bar go out once more when this comes due, after
        // the pet's open has had time to land: the client lights a pet-bar slot
        // only while PetArray[i].PetPtr resolves to a live actor (client
        // CanEverUseActionbarSlot, protocol-ref), and the first copy rides the
        // same instant as the open.
        std::chrono::steady_clock::time_point link_resend_due{};
        bool link_resent = false;
        // Where it is, which way it faces, and its own brain: a pet follows
        // its owner with the same one a monster chased with (world/npc_brain.h)
        // before the creatures went over to world/npc_aggro.h and
        // npc_movement.inl; the pet is its one user now.
        aoc::net::CharacterPosition where{0, 0, 0};
        double facing = 0;
        bool told_moving = false;   // the client was last sent a running update
        // Ship/raft deck MovementBase when carried on a moving vessel (mirrors ActiveMount::deck, #1338).
        std::optional<aoc::players::MoveStream::Deck> deck;
        uint16_t base_id = 0;
        // How high its actor stands over the ground (PetClass::standing_height_cm):
        // 98 cm as a player for the Guardian and the Hunter, 202 for the Mystic.
        double standing_cm = aoc::world::kPlayerStandingHeightCm;
        std::optional<aoc::world::NpcBrain> brain;
        // Its way round buildings on the navmesh (world/nav_course.h), and
        // since when the navmesh has had no way to its owner: a while of that
        // and it teleports to them, the way it does past its leash.
        aoc::world::NavCourse course;
        std::optional<std::chrono::steady_clock::time_point> lost_since;
        std::chrono::steady_clock::time_point last_step{};
        aoc::world::PetPools pools;   // what Siphon / Extract Vessel drain
        // When the owner's Summoner_Essence was last compared with what the
        // pet shows (`pools.essence`); a whole point's change resends the pools.
        std::chrono::steady_clock::time_point essence_checked{};
        uint32_t stat_key = 19;       // its StatsComponent's array key (kPetStatArrayKey at the open)
        uint32_t effect_key = 0;      // the same component's CurrentEffects key
        uint32_t shields_key = 0;     // StatRepFloatArrayEveryoneProxy, independent of the scalar pools
        std::optional<std::vector<std::pair<std::array<uint32_t, 4>, float>>> shields_sent;
        // Amplify on the pet (world/pet_vessel.h): until when, and the
        // entry its StatsComponent shows it under (0: none standing).
        std::chrono::steady_clock::time_point amplified_until{};
        uint32_t amplify_item = 0;
        // Reconstruct on the pet, the same way: until when, and its entry.
        std::chrono::steady_clock::time_point reconstruct_until{};
        uint32_t reconstruct_item = 0;
        // Its own Pet.Summon effect's entry (0 until shown; see show_pet_summon).
        uint32_t summon_item = 0;
        // The Hunter's stance effect on it (Summoner_Pet_Hunter_Stance_Melee /
        // _Ranged), its entry, 0 for a pet with no stance.
        uint32_t stance_item = 0;
        bool stance_shown_ranged = false;   // which of the two `stance_item` shows
        // Its hidden class marker (Summoner_Pet_Hunter_IsHunter and the like),
        // the other effect every kit requirement counts on GetOwner(); its entry.
        uint32_t marker_item = 0;
        // Effects its kit abilities put on it (design/ability-effects.json:
        // Guard_Toggle's Summoner_Pet_Guardian_Guard_Effect_v2, Brace's), by
        // effect id: the entry each is shown under, and until when (a
        // default time point for an endless one).
        std::map<uint64_t, uint32_t> kit_effects;
        std::map<uint64_t, std::chrono::steady_clock::time_point> kit_effect_until;
        // Applied effects keep separate wire ids from the existing
        // summon, stance, kit and marker entries. Never reuse a removed id
        // during this pet's lifetime.
        std::map<uint32_t, uint32_t> status_effect_items;
        uint32_t next_status_effect_item = 0;
        // Of those, the ones an effect on its OWNER keeps on by its tick
        // (abilities/pet_landings.h: `Summoner_Bond` ticks `Summoner_Bond_Pet`
        // onto the pet every 9 s), by the pet's effect id: the owner's
        // effect, its tick and when it is next due.
        struct KeptByOwner {
            uint64_t owner_effect = 0;
            double tick_seconds = 0;
            std::chrono::steady_clock::time_point next{};
        };
        std::map<uint64_t, KeptByOwner> kept_by_owner;
        // The tick clock of each ticking effect standing on it, by effect id
        // (`Summoner_Reconstruct`'s heal every 2 s): when it went on, how many
        // ticks it has dealt, and the ability it came from, which its heal's
        // confirmation names (`tick_pet_effects`).
        struct EffectClock {
            std::chrono::steady_clock::time_point on{};
            int fired = 0;
            uint64_t ability = 0;
        };
        std::map<uint64_t, EffectClock> effect_clocks;
        // A kit ability's hits, each waiting for its moment in the ability's
        // montage (`handle_pet_ability_use`, world/pet_kit.h `kit_hit_seconds`)
        // and landed by `step_pet` when it comes. `struck` is the press's own
        // (hit, mob) tally, shared by its hits so each strikes a mob once.
        struct PendingKitHit {
            std::chrono::steady_clock::time_point due{};
            uint64_t ability = 0, hit = 0;
            std::string targeting;
            uint64_t target = 0;
            bool amplified = false;
            std::shared_ptr<std::set<std::pair<uint64_t, uint64_t>>> struck;
        };
        std::vector<PendingKitHit> pending_kit_hits;
        // When each kit ability may be pressed again: its record's cooldown,
        // for the owner (round 32: five Taunts in four seconds, the pet bar
        // showing the client no cooldown to hold the button back with).
        std::map<uint64_t, std::chrono::steady_clock::time_point> kit_ready;
        // The kit ability whose montage the pet plays now, and when it has
        // played out: `step_pet` ends it on the client then, unless a swing
        // took the item first (world/pet_kit.h `kit_pose_holds`; round 33's
        // braced Guardian kept the pose for ever).
        uint64_t kit_pose_ability = 0;
        std::chrono::steady_clock::time_point kit_pose_ends{};
        // A kit press aimed at a mob out of the pet's reach: the pet runs to
        // it and performs it there (`perform_pet_kit`), unless it is still
        // not there by `until` (Keith, round 32).
        struct QueuedKitUse {
            uint64_t ability = 0, target = 0;
            std::chrono::steady_clock::time_point until{};
        };
        std::optional<QueuedKitUse> queued_kit;
        // The friendly player a Mystic was set on (Sic with a friend
        // selected): it heals them with its Heal, from range, instead of
        // fighting (Keith, round 24). Empty when it heals nobody.
        std::string heal_target;
        uint64_t heal_pet_actor = 0; // or an allied pet (own or another summoner's) a Mystic was set to heal (#1941)
        bool heal_waiting = false;   // that friend is at full health: said once, healed when hurt
        bool self_heal_noted = false;   // heal_target == owner: said once that the capsule resolves to nothing
        // A thrown basic attack (the Mystic's, the Hunter's ranged) or a
        // Mystic heal in flight: it lands when its projectile gets there, the
        // montage's launch plus the flight (`land_pet_shots`), not at the
        // swing (Keith, round 34: "attack has no projectile").
        struct ShotInFlight {
            std::chrono::steady_clock::time_point due{};
            uint64_t mob = 0;          // the mob an attack was loosed at
            std::string friend_key;    // or the friend a heal was thrown to
            bool amplified = false;
            uint64_t heal_pet_actor = 0;  // or the allied pet a Mystic heal was thrown to (#1941)
        };
        std::vector<ShotInFlight> shots_in_flight;
    };
    std::optional<ActivePet> active_pet;
    // Rotated within the pet range, never reused at once: the client drops a
    // reopen on a channel index it has just closed.
    uint32_t pets_spawned = 0;
    // Per-owner, per-pet-class stance memory and commanded-skill lifecycle.
    // Connection lifetime only — destroyed with ClientState.
    aoc::world::PetStanceMemory pet_stances;
    // A mount item used, not yet told apart: retail sends ServerItemUsed with
    // Summon_Mount to summon and with ServerDesummonMount to dismiss, so the
    // use alone decides nothing until the packet's other calls are read.
    struct PendingMountUse {
        uint64_t item_id = 0;
        std::chrono::steady_clock::time_point at{};
        // The used copy's own id (the slot ServerItemUsed names): the summon's item instance, so a dead mount's
        // health, lock and Reviving overlay are that copy's when two items of one mount class are held.
        std::string instance;
    };
    std::optional<PendingMountUse> pending_mount_use;
    // An item whose use casts an ability (docs/crafting.md, "Consumables and
    // reward chests"): retail's ServerItemUsed names the stack, and the
    // ServerTriggerAbility that follows in the same packet casts from it
    // (game_server/consumables.inl).
    struct PendingItemUse {
        uint64_t item_id = 0;
        std::string instance;       // the stack's own item GUID
        std::chrono::steady_clock::time_point at{};
    };
    std::optional<PendingItemUse> pending_item_use;
    // What an item cast still puts on its caster at its montage time: an
    // effect notify's `EffectsIds` entry, or a hit notify's record.
    struct PendingItemLanding {
        std::chrono::steady_clock::time_point began{}, due{};
        uint64_t ability_id = 0;
        uint64_t effect_id = 0;     // an effect notify's entry
        std::string duration;       // its duration, as the ability names it
        uint64_t hit_record = 0;    // or a hit notify's record
        bool cancel_on_move = false;
        // An entry whose record never runs out (General_Rest) is the
        // montage's: this landing takes it off again when the montage ends.
        bool take_off = false;
        // A custom item's landing (items/items_tuning.h): what it puts on has no end (EffectEngine::EndlessLanding).
        bool endless = false;
    };
    std::vector<PendingItemLanding> pending_item_landings;
    // A loot box being opened: Open_Lootbox's notify opens it.
    struct PendingLootOpen {
        std::chrono::steady_clock::time_point due{};
        uint64_t item_id = 0;
        std::string instance;
    };
    std::optional<PendingLootOpen> pending_loot_open;
    // The corpse whose loot window (224) was last sent to this client: a take
    // the server cannot read is answered from it (mob_loot.inl).
    std::optional<uint64_t> corpse_window;
    // A pick-one reward chest the player has open: what it offered, until
    // ServerSelectReward picks one or ServerCancelSelectReward closes it.
    struct PendingRewardSelection {
        uint64_t item_id = 0;
        std::string instance;
        struct Offer { uint64_t item_id = 0; uint32_t quantity = 1, quality = 1; };
        std::vector<Offer> offers;
    };
    std::optional<PendingRewardSelection> pending_reward_selection;
    // The carried item records the loaded item casts were last worked out
    // from, so a change is noticed without asking the store.
    std::optional<std::vector<uint64_t>> item_casts_carried;
    // The ability confirmation, on since it was proven live on 2026-09-12:
    // the client binds the used ability as its RemoteInstanceId instead of
    // dropping it, and the connection survives the custom delta -- the fear
    // that kept this a probe. !abilitysync still turns it off
    // (docs/abilities.md).
    bool ability_sync = true;
    uint32_t ability_array_key = 0;
    // The fast array's item id, and the instance the item names: one number
    // for both.
    //
    // Retail keeps them one apart -- item 284 / instance 283 for Magma Field,
    // 250/249 for Frostbolt, five samples for five -- and pulling them apart
    // here to match cost Frostbolt its projectile, which is the client
    // dropping an ability instance it could no longer bind. Retail's offset
    // is real; what it means is not understood, and guessing at it broke a
    // working ability. One number until there is a reason beyond the
    // arithmetic.
    uint32_t ability_item_id = 0;
    // A field waiting for the cast that leaves it to finish.
    //
    // "Upon cast completion, an additional Magma Field spawns under your
    // character" -- the game's own words. When that moment is is not a number
    // this server can work out: it computed `AoCProgressEnd / play rate` and
    // got 3.02 s while the client finished at 1.60, 1.65 and 1.66 s across
    // three casts, a number that moves. The client says so itself, with
    // `ServerRequestBranchVerification`, so the field waits for that instead
    // of for a clock.
    struct PendingZone {
        uint64_t ability = 0;
        std::string owner;
        double x = 0, y = 0, z = 0;
        explicit operator bool() const { return ability != 0; }
    };
    PendingZone pending_zone;
    // The buff list under the vitals, likewise a probe until its shape is
    // proven: !buffui turns it on.
    // Whether a summon puts the rider straight on the mount and hands its
    // control to the client. Off by default: summoning is not riding.
    // Retail's summon sends no ClientRestart, attachment or MountPtr; it puts
    // the mount beside the player, who walks up and gets on (`ride_mount`).
    // `!mountdrive` turns it on, and a summon then gets on at once, as it did
    // before the two were apart. Once ridden, control is the client's either
    // way: while mounted the client sends its movement on the mount's channel
    // and stops sending any on its own pawn's, so retail possesses the mount
    // (docs/mounts.md). This is also the switch `!mountseat` was: off leaves
    // the mount standing with nobody on it, which is what a live look at
    // "riding hides its nameplate" against "it never had one" needs
    // (docs/mounts.md, defect #12).
    bool mount_handover = false;
    // Set by a summon refused because the mount is dead inside its self-revive
    // lock (GameServer::mount_summon_refused) or is in the offer of the player's
    // trade (GameServer::summon_mount): the Summon_Mount trigger it came with is
    // then ended rather than confirmed (handle_ability_trigger).
    bool mount_summon_locked = false;
    // The buff entries under the vitals. On by default; `!buffui` turns
    // them off for a session that wants the array quiet.
    bool buff_ui = true;
    // Whether a creature this player is out of reach of goes after them
    // (`chase`, npc_movement.inl). On by default; `!chase off` leaves every
    // creature fighting them waiting where it stands, as all of them did
    // before chase, for a test that wants one to stay put.
    bool chased = true;
    // `!unnoticed on`: no creature notices this player (`contender_of` marks them `unnoticeable`, as it does a rider
    // in the air), and the ones fighting them let go (`NpcAggro::forget_player`), so a test can watch creatures go
    // about their walk. Off by default and at every login; a GM who lost `player.god` loses it with the next mode
    // recheck (the `gm_permissions` step of the heartbeat).
    bool unnoticed = false;
    // `!god on`: a creature's blow, a zone's harm or another player's blow on this player is dropped before it
    // lands (`land_npc_attack`, `strike_player_in_zone`, and for a player's: `land_hit_on_player`, a pet's strike in
    // `land_pet_hit`, the zone recursion in `walk_zone_recursion`, with `land_on_player` as the Health backstop), so a test
    // can stand in a fight as long as it likes. Off by default and this
    // connection's alone; `!hurt` still hurts, being what it is for.
    bool invulnerable = false;
    std::chrono::steady_clock::time_point gm_permissions_due{};
    // When the heartbeat replicates the character state next (net/connection/upkeep_cadence.h).
    std::chrono::steady_clock::time_point character_state_due{};
    // What is drawn there, by the effect record it stands for: the entry id
    // the client knows it by, and when it runs out. An entry the server
    // never takes back stays under the vitals for ever, which is what a
    // display that was only ever a probe did.
    // `follows` marks an entry that stands for one of the character's own
    // active effects, which is then what decides whether it stays. An
    // absorb shield has no clock at all -- it ends when it is used up --
    // and an entry that only ever watches a clock sat under the vitals for
    // ever after the shield was gone.
    struct ShownBuff {
        uint32_t item = 0;
        std::chrono::steady_clock::time_point until{};
        bool follows = false;
    };
    std::map<uint64_t, ShownBuff> shown_buffs;
    // What the pawn's StealthInfo.bInStealth was last sent as; unset
    // until the first heartbeat of the connection says it.
    std::optional<bool> stealth_sent;
    // bRemovePVPOptInProtection (features/pvp/data/opt_in_protection.h): set
    // while a crate is on the back or a crate mule is out, and for the re-grant
    // delay after (GameServer::replicate_crate_carry); pair_permissions reads it.
    aoc::pvp::OptInRemoval opt_in_removal;
    // What it was last sent as; unset until the first heartbeat of the
    // connection says it.
    std::optional<bool> opt_in_removed_sent;
    // What the shield bar was last told, so an unchanged frame sends
    // nothing. The item id stays put across updates: the client keys the
    // fast array by it, and a new one every tick is a new shield every
    // tick.
    std::vector<std::pair<uint64_t, float>> shields_sent;
    uint32_t shield_item = 0;
    uint32_t shields_array_key = 0;
    bool shields_declared = false;
    // The HUD reads a buff's remaining time as start plus duration against a
    // clock the server does not share yet, so the probe can set the duration
    // by hand: !buffui on <seconds>.
    float buff_seconds = 30.0f;
    uint32_t effect_array_key = 0;
    uint32_t effect_item_id = 0;
    // When the GM nameplate tag may be raised: a few seconds after the world
    // is loaded, so the client's OnRep reaches a HUD that already listens.
    std::optional<std::chrono::steady_clock::time_point> gm_tag_due;
    // Whether this connection's tag was timed (`offer_member_status`);
    // `raise_gm_tag` clears `gm_tag_due` once it fires, so that cannot say it.
    bool gm_tag_timed = false;
    // Whether the opt-in Supporter nameplate badge (`shop.supporter_profiles.ingame_tag`) has been synced once on login.
    bool supporter_title_synced = false;
    // A projectile that has left the caster and has not arrived yet. An
    // ability that throws seven of them used to take all seven off the
    // target's health the instant it was triggered, which is not what the
    // player watches happen (docs/abilities.md).
    struct PendingHit {
        std::chrono::steady_clock::time_point due;
        uint64_t target = 0;        // the NPC's actor GUID
        uint64_t ability_id = 0;
        int32_t  damage = 0;
        int      shot = 0;          // which projectile of the volley this is
        int      shots = 1;
        int      hit_key = 0;       // which of the ability's hits the animation named
        double   planned = 0;       // seconds after the trigger, for the lag log
        // A marker past the section a cast branches to cannot be timed from
        // the trigger at all: the montage skips from its loop to that section
        // when the client branches, so where the marker falls depends on when
        // that happened. Such a hit is not due until the branch is reported
        // (`rebase_hits_on_branch`).
        bool     awaits_branch = false;
        // The trigger's own `ClientInstanceId` this landing belongs to
        // (`cs.last_trigger_instance` when it was queued). `rebase_hits_on_branch`
        // and `release_held_hits` used to resolve a release by
        // `cs.last_trigger_ability` alone, a single slot the next accepted
        // trigger overwrites -- so a hit still `awaits_branch` from a cast a
        // later press interrupted was rebased or released by whatever *that*
        // press's branch or hold-cancel reported, and then freed a second
        // time, at full charge, by a later use of its own ability landing
        // wherever the caster stood by then (docs/open-defects.md, "A hit
        // waiting on its own branch was freed by the next use of the same
        // ability instead"). Matching the instance as well keeps a release
        // from resolving any hit but its own use's.
        int32_t  instance = 0;
        // The notify's own time in montage seconds. A branch or a release
        // places the landing again from a montage position, and `planned`,
        // which is the wall clock, cannot be measured against one: doing so
        // put Lightning Strike's blow 0.30 s after the branch where the
        // montage says 0.06 s, a fifth of a second behind the client.
        float    montage = 0;
        // How far the use was charged, 0..1. A full charge unless a release
        // said otherwise; what `GetAbilityProgressRatio()` answers when a
        // recursive hit asks.
        float    charge = 1.0f;
        // How many recursive hits deep this landing is (`walk_recursion`).
        int      depth = 0;
        // The projectile record that carries this landing, by the key the
        // montage's spawn or fire notify named -- zero for a landing that
        // nothing carries. A projectile's hit is the projectile's own
        // (design/ability-damage.json, `projectile_hits`), and Quick Wit has
        // no other kind.
        int      projectile = 0;
        // Which montage the use played, the trigger's animation index: for a
        // weapon combo, which step -- and whether it was the last, which is
        // what the reactions ask of a finisher (`ComboStep.End`).
        int      animation = 0;
        // A landing on the caster: Quick Wit's Help with nobody but oneself
        // to help, the Mage's Shell, a potion. `target` is then the
        // character's own actor in the effect world, and nothing is struck.
        bool     on_self = false;
        // A landing for the caster that goes to the other player they have
        // selected instead (`GameServer::selected_player`): `on_self` stays
        // set -- it lands as the caster's own does -- and `target` is that
        // player's actor in the effect world.
        bool     helped = false;
        // Resurrect's cast waits for this exact corpse. Ordinary healing
        // still requires a living target; a later death is a different cast.
        std::optional<aoc::net::ResurrectionPlayer> resurrection;
        std::optional<uint64_t> pet_generation;
        // A landing whose record moves nothing, and deliberately so: the
        // book's bolt is "here for the primary FX and tooltips, not to do
        // damage", and all its damage rides the split it recurses into.
        // Retail confirms such a hit with no stat mod at all, so it still
        // lands -- for its confirmation, its effects and its recursion --
        // and only the number is absent (docs/abilities.md).
        bool     moves_nothing = false;
        // For one of a notify's AdditionalHitKeys, the hit record the key
        // names, resolved strictly (abilities/notify_hits.h): what it lands,
        // confirms and recurses into, behind its own requirement. Zero for a
        // HitKey's landing, which is resolved as it always was.
        uint64_t extra_hit = 0;
        // `target` is 0 and means "sweep this tick": `Mage_PrismaticBeam`'s
        // box is re-checked from the caster's live position and facing
        // instead of freezing who it caught at the cast
        // (`aoc::abilities::reaims_each_tick`, abilities/volume_sweep.h).
        // `drain_pending_hits` hands a due one to `sweep_tick`, never to
        // `land_hit`, which has no actor to look up for it.
        bool     reaim = false;
        // Set by `release_held_hits` when a hold's own release moves this
        // hit's `due` off its nominal schedule, for `land_hit`'s own
        // `[Timing]` line: "planned" then means nothing, the release does.
        bool     from_release = false;
        // What `damage` was made of when it was priced, for the combat log.
        std::optional<aoc::abilities::ScaledInputs> inputs;
        // A landing from a pass of a held ability's loop (`repeat_held_loop`):
        // due only if the key is still down when it is loosed, at `released`,
        // and taken back by a release that comes first. After every field the
        // positional `PendingHit{due, target, ...}` initializers name (they
        // stop at `awaits_branch`, `queue_hit`), so they keep meaning what
        // they meant.
        bool     looped = false;
        std::chrono::steady_clock::time_point released{};
        // Set by `rebase_hits_on_branch`: the client branched this use, so
        // its cast is over and `due` is placed from the branch, no longer
        // `planned` after the trigger (`take_moved_out_casts` leaves it).
        bool     branched = false;
        // The projectile key a landing nothing carries names as its source,
        // inherited from the landing it recursed from: the Book's split hit,
        // which retail confirms under its bolt's projectile, and which a
        // trigger asking `GetRecordTypeId(GetHitSourceRecord(...)) ==
        // GetProjectileTypeId()` reads as one (`AbilityHitCatalog::source_of`;
        // Keen Edge, bug #14). `projectile` itself stays zero, so what the
        // landing lands is unchanged (`carried_landing`, `hit_record_of`).
        int      source_projectile = 0;
        // A recursive heal: the previous recipient is Source,
        // while the original caster remains Instigator (Beam PCAP frame262).
        uint64_t source_actor = 0;
        // The PvP force flag cached when a projectile is created (`capture_pvp_force`, every class's,
        // `projectile_caches_pvp_force`); unset, the pair rule reads the flag
        // as it stands at landing (docs/pvp-corruption.md, "Force flag caching").
        std::optional<bool> pvp_force;
        // The player deliberately selected by the admitted use. Delayed
        // landings retain this pair even after another selection or cast.
        std::optional<aoc::pvp::PvpAttackIntent> pvp_attack_intent;
        // Flight time priced with this use's original montage speed. A
        // later rebase moves due without changing the projectile's flight.
        std::optional<double> projectile_flight_seconds;
        // A homing projectile's flight, timed straight at queue time
        // (`distance / speed`). The caster may turn during the cast and the
        // bolt then arcs to its target: when the launch is reached
        // (`due - straight_flight`) `drain_pending_hits` times the flight again
        // from the caster's facing then (`homing_flight_seconds`) and the
        // landing waits for that. Cleared once it has.
        struct Steering {
            double straight_flight = 0;  // seconds, what `due` was priced with
            double speed = 0;            // cm/s
            double angular_speed = 0;    // degrees/s
        };
        std::optional<Steering> steering;
        /// The key `GameServer::landing_source` asks: the landing's own
        /// projectile, else the one it inherited.
        int source_projectile_key() const { return projectile ? projectile : source_projectile; }
        /// A landing recursed off `parent` (`GameServer::walk_recursion`)
        /// names `parent`'s projectile as its source, at any depth, but is
        /// not carried by it: `projectile` is left as it is.
        void inherit_source(const PendingHit& parent) {
            source_projectile = parent.source_projectile_key();
            pvp_force = parent.pvp_force;
            pvp_attack_intent = parent.pvp_attack_intent;
        }
        // A projectile created by an admitted hit retains that use, rather
        // than a later trigger's slot. Called while planned is flight time;
        // launch-time force follows docs/pvp-corruption.md's projectile cache.
        void inherit_hit_launch(const PendingHit& parent, bool force_at_launch);
        // The native admitted variant had no montage. Keep its range
        // policy after the use's receipt is pruned by a later accepted use.
        bool admitted_instant = false;
        // Complete admitted hit cohort, captured before scalar rolls
        // or effects. Zero count means the cohort is unknown.
        uint64_t hit_primary = 0;
        int hit_num_targets = 0;
        bool weapon_admitted = false;
        bool weapon_requirement_passed = false;
        // Number of admitted recipients of this one nonweapon area hit.
        // Later recursive hits form their own cohort, not their parent's.
        int num_targets = 1;
        // Whether this landing was directly aimed at `target` (true) or swept,
        // cleaved, splashed or recursed onto an untargeted body (false; #1585).
        bool targeted = true;
        // A repeating straight projectile still in flight -- Ball Lightning's
        // orb, `ProjectilePath::repeats` (abilities/projectile_path_catalog.h).
        // Like `reaim`, `target` is 0 and means "sweep this tick":
        // `drain_pending_hits` hands a due one to `GameServer::fly_orb`, which
        // moves the orb `tick * interval` seconds along its line, lands on
        // whatever its sphere touches now and queues the next tick. Who it hits
        // used to be settled at the press, from where the mobs stood and where
        // the caster faced then (#1243).
        struct Orb {
            double speed = 0;     // cm/s, the projectile record's
            double reach = 0;     // cm, `ProjectilePath::reach`
            double radius = 0;    // cm, its collision sphere
            double interval = 0;  // s, `ProjectileHitInterval`
            int tick = 0;         // this tick, 0 at the release
            int ticks = 0;        // how many the flight has (`flight_ticks`)
            // Where it left from and the way it flies: the caster's position
            // and facing when the first tick comes due, the release.
            bool launched = false;
            double x = 0, y = 0, z = 0, dir_x = 0, dir_y = 0;
            int landed = 0;       // landings so far, for the log at its end
        };
        std::optional<Orb> orb;
    };
    std::vector<PendingHit> pending_hits;

    // What is in each weapon set's main hand, whether drawn or not -- the
    // question a class ability's weapon requirement actually asks (`may_use`).
    // Kept up to date wherever the skill line is, which is every login, equip
    // change and swap; `equipped_known` is false until the first of those.
    uint64_t equipped_primary = 0, equipped_ranged = 0;
    bool equipped_known = false;

    /// A tick of an area ability, still to be swept.
    ///
    /// An area that strikes more than once cannot decide who it strikes when
    /// it is cast. A blizzard ticks fourteen times over eight seconds and a
    /// prismatic beam ten times over three, and the mobs inside them are not
    /// the mobs that were inside them at the moment the key went down: the
    /// player walks the blizzard into a new pack, or a mob walks into the
    /// beam. Sweeping once and queueing a landing per mob froze the list, so
    /// everything that arrived late took nothing at all and everything that
    /// left kept taking damage.
    ///
    /// So a multi-tick area queues the tick rather than the landings, and
    /// `land_sweep` asks who is inside when the moment comes. A single-tick
    /// area is unchanged: there is nothing for it to re-ask.
    struct PendingSweep {
        std::chrono::steady_clock::time_point due;
        uint64_t ability_id = 0;
        int      hit_key = 0;
        int      shot = 0, shots = 1;
        double   planned = 0;
        float    montage = 0;
        float    charge = 1.0f;
        int32_t  animation = 0;
        // Where the shape stands. A ground-aimed area stays where it was
        // aimed; one centred on the caster follows them, which is what
        // "moving with the blizzard" means.
        bool     follows_caster = true;
        double   x = 0, y = 0;
        double   floor = 0;   // the height of the ground the area is measured from (`AbilityReach::reaches_floor`)
        float    facing = 0;
        bool     may_lend = true;
        // A leaping volley's arrow, landing this far along the facing from
        // where the caster is when it falls due (abilities/volley_footprint.h):
        // Air Strike's -516, 0 and +516 cm. Zero for every other sweep.
        double   ahead_cm = 0;
        // The targeting record this tick is dealt in, when it is not the
        // ability's own (`TargetingCatalog::volumes_of`): a notify's own
        // `TargetingKey` on a montage the server branched to -- the
        // Climactic Whirlwind's final swing lands in its targeting key 2,
        // `Prototype_Fighter_Whirlwind_FinalTargeting`, the box ahead of the
        // Fighter (`GameServer::take_branch`). Empty for every other sweep.
        std::string volume;
        // That record's id (`AbilityKeys::targeting_ids`, 0x630759be5679 for
        // the final swing's box), which picks the one record where two share
        // a name (`TargetingCatalog::volumes_named`; the Book's split area,
        // P232). Zero when `volume` is empty.
        uint64_t volume_id = 0;
        // An open, once-per-target hit notify sampled at current position.
        uint64_t window_token = 0;
        int32_t instance = 0;
        std::optional<aoc::pvp::PvpAttackIntent> pvp_attack_intent;
        // The companion body a basic-attack swing was aimed at, taken at launch so a
        // reselect during the windup cannot move the aim (#1585). Zero when none.
        uint64_t aimed_companion = 0;
    };
    std::vector<PendingSweep> pending_sweeps;
    // What each hit record of an ability has landed in its current use --
    // per actor and in all -- against the record's own caps: one target per
    // jump, each once, six in all for Chain Lightning's chain.
    // (abilities/recursion_caps.h, where they are counted).
    using HitTally = aoc::abilities::HitTally;
    using HitUse = std::pair<uint64_t, int32_t>; // ability and client instance, including valid instance zero
    std::map<HitUse, std::map<uint64_t, HitTally>> hit_tallies;
    // The Bard Music playing, and the endless effects its montage turned on
    // (`GameServer::play_music`): one Music at a time.
    uint64_t music_ability = 0;
    std::vector<uint64_t> music_effects;
    // SongGroup continues beside the foreground use. Its own prediction id
    // (including zero) must survive a weave until its named end or CC.
    struct MusicUse {
        uint64_t ability = 0;
        int32_t instance = 0;
        std::chrono::steady_clock::time_point started{};
    };
    std::optional<MusicUse> music_use;
    // EmoteGroup (e.g. Bard_Misc_Flourish) plays concurrently beside DefaultGroup
    // and SongGroup without claiming or overwriting `last_trigger_*` (#2045).
    struct EmoteUse {
        uint64_t ability = 0;
        int32_t instance = 0;
        std::chrono::steady_clock::time_point started{};
        std::chrono::steady_clock::time_point free_at{};
        std::chrono::steady_clock::time_point end_at{};
    };
    std::optional<EmoteUse> emote_use;
    // A Siphon or Extract Vessel waiting for its montage's hit, when retail
    // drains the pet (`GameServer::settle_vessel_drain`). It drained at the
    // press, before the 2 s cast was done (#741). A cancel takes it back
    // (`aoc::net::take_back_use`).
    struct PendingVessel {
        uint64_t ability = 0;
        int32_t instance = 0;
        std::chrono::steady_clock::time_point due{};
        uint64_t actor = 0, generation = 0;  // the actual pet this use began on
        float montage = 0;
        bool awaits_branch = false;
    };
    std::optional<PendingVessel> pending_vessel;
    // The story the last Bard Saga told ("Creation", "Return", ...), for the
    // `[Saga]` log lines (`GameServer::saga_step`).
    std::string saga_story;
    // Deaths waiting for a frame of their own (`flush_deaths`).
    std::vector<uint64_t> deaths_to_send;
    // Mob drops (net/game_server/mob_loot.inl): the corpses whose loot
    // sub-objects this connection holds, and whether the loot classes have
    // been exported to it yet -- once per connection, with its first corpse.
    std::set<uint64_t> corpse_loot_sent;
    bool mob_loot_classes_exported = false;
    // The montage assets this client has already been given a NetGUID for.
    // An export is sent once per connection per asset; sending it twice is a
    // second mapping for the same path, which the client has no reason to
    // accept.
    std::set<std::string> montages_exported;
    // The floor chains (NpcEmitter::chain_reference ids) this connection has been sent the export of, in an open or on
    // their own before an update that names them: the client keeps a NetGUID's path for the connection.
    std::set<uint64_t> floors_exported;
    // The fields this client has been shown, by zone instance, and which
    // channel each is on.
    //
    // The channel was once a one-way count, on the reasoning that the actor
    // destroys itself on its own lifetime so the server cannot know when it
    // is gone. It does not -- `Tank_Wall` and `Tank_AbsorptionField` both
    // stood on screen after their ten and nine seconds were up, reported
    // live 2026-09-19 -- and the server does know, because the zone leaves
    // `LingeringZones::all()` at exactly its lifetime. So the channel is
    // closed.
    //
    // It is still a one-way count. Handing a closed channel back to be
    // opened again is what took the connection down, half an hour after
    // the close went in: the wall stood on 200 and was closed, the field
    // reopened 200, the client logged nothing at all for it, and the close
    // that followed found no channel there --
    //
    //     LogNet: Warning: ReceivedPacket: Connection unknown channel type (None)
    //     LogNet: Error: BroadcastNetworkFailure: ConnectionLost
    //
    // Why is read out of the client binary since (2026-09-22,
    // docs/open-defects.md, "A lost packet stalled a channel"): the reopen
    // went out at the fixed 954, at or below the InReliable the wall left
    // there -- a close does not reset it (`UChannel::CleanUp`) -- and was
    // dropped; the close after it found no channel, and a close carries no
    // channel name to make one from. It is not worth a reopen anyway:
    // `kLingeringFirstChannel` to `kPopulationFirstChannel` is 4096 of them,
    // which is over five and a half hours of casting Wall on its five-second
    // cooldown without pause. The exhaustion this was guarding against does
    // not happen in a session.
    //
    // It starts past the mount channels, 200..207, not at 200 as it used to.
    // A mount and a zone on the same channel meant the zone's close took a
    // driven mount down, and a zone opened on a channel a dismount had just
    // closed was dropped -- its fixed first sequence behind the client's
    // InReliable -- so its close found nothing there and the connection went
    // the way it did above (net/npc/mount_channels.h, docs/mounts.md). And
    // it starts past the GM spawns' range, for the same reason with a spawned
    // mob in the mount's place (`kLingeringFirstChannel`).
    std::map<uint64_t, uint32_t> lingering_shown;
    // Only successful opens: Cleric field hit confirmations name the actual
    // zone actor as Source (retail Divine Flare frame 393).
    std::map<uint64_t, uint64_t> lingering_actor;
    // Which of those have had their eruption sent. It goes a tick after the
    // open and not inside it, because the notify that plays it fires on a
    // change (protocol/emit/lingering_effect_codec.h, `activation_fx`).
    std::set<uint64_t> lingering_erupted;
    // Where this connection last saw each field that follows its owner, so
    // `GameServer::move_following_zones` sends a move only when it moved.
    std::map<uint64_t, std::array<double, 2>> lingering_seen_at;
    // Fields whose open failed (`GameServer::drain_zone_actors`): their
    // channel was never opened on this connection, so nothing is sent on it.
    std::set<uint64_t> lingering_unopened;
    uint32_t lingering_next_channel = aoc::net::kLingeringFirstChannel;
    // The last ability triggered, and when it arrived. The client's
    // ServerRequestBranchVerification is the one point of an animation the
    // server can observe, so this is what it gets measured against.
    uint64_t last_trigger_ability = 0;
    // Captured only after admission for selected unit/basic attacks;
    // queued hits and sweeps keep their own immutable copy.
    std::optional<aoc::pvp::PvpAttackIntent> pvp_attack_intent;
    int last_trigger_animation = 0;
    // How many shots this use looses: one, or every charge that stood for
    // an ability that spends them all (`AbilityDefinition::spends_every_charge`).
    int volley_shots = 1;
    // The number the client gave its own prediction of that use. It is what
    // `ClientEndAbility` names, and the client will not let go of a use it
    // cannot match by it.
    int32_t last_trigger_instance = 0;
    // Whether that use is still owed its `ClientEndAbility`. The id cannot
    // say so itself: the client counts its uses from 0 for every character
    // that enters the world, and 0 is also what the id goes back to once the
    // end is sent (net/connection/predicted_use_end.h).
    bool last_trigger_live = false;
    // Whether the client has ended that use itself: its own `ServerEndAbility`
    // for the use on record, taken as the end of it and not as a cancel
    // (`GameServer::escape_cancels_use`). A basic attack no longer waits for a
    // cast the client has ended (abilities/basic_attack_wait.h), whatever
    // `animation_free_at` still says. Not `last_trigger_live`: the server's
    // own `ClientEndAbility` stays owed and goes out on the clock as before.
    // A trigger that takes the slot starts it false (`take_trigger`).
    bool last_trigger_client_ended = false;
    // The press being decided right now, for its `[Ability]` line
    // (net/ability_trace.h): its instance, and what it paid.
    aoc::net::UseLedger current_use;
    // Where the client aimed this use, when it sent a point at all. A
    // ground-placed ability carries it in `ServerTriggerAbility` and needs it
    // echoed back in `ReplicatedActiveAbilities.TargetTransforms`; a
    // confirmation without it leaves the cast standing in its first pose
    // (protocol/emit/active_ability_codec.h).
    bool last_trigger_has_location = false;
    double last_trigger_x = 0, last_trigger_y = 0, last_trigger_z = 0;
    // What that use's confirmation said it was aimed at, and whether it
    // carried a montage at all, for `release_cast` to say the same again.
    // A jump that named nobody told the client the use was aimed at nobody.
    std::vector<aoc::protocol::emit::ObjectReference> last_confirm_targets;
    // Unit casts retain their actual recipient, not a later raw
    // selection. Other viewers resolve its primitive on their own connection.
    uint64_t last_confirm_target_actor = 0;
    bool last_confirm_cast_targeted = false;
    bool last_confirm_montage = true;
    // The whole item that confirmation sent, for a progress modifier to send
    // again with its disruption: retail re-sends the running cast's item
    // as it was, counter and all, with only `NumDisruptiveHits` and
    // `TotalDisruptionSeconds` changed (Divine Infusion,
    // `GameServer::modify_running_cast`). Its ability is 0 until one went out.
    aoc::protocol::emit::ActiveAbility last_confirm_item;
    // What progress modifiers have done to the last use's cast so far, which
    // every later update of its item carries (its jump), as retail's do. A
    // new trigger starts with none (`aoc::net::take_trigger`).
    int32_t cast_disruptive_hits = 0;
    float cast_disruption_seconds = 0.0f;
    // `FReplicatedAbilityInfo::AnimationCounter`, which retail runs up one
    // per update of the item -- 438, 439, 440 across one Magma Field -- not
    // the animation index the trigger named.
    int32_t animation_counter = 0;
    // Whether this use's montage still needs to be let out of its cast loop.
    // Set when the release goes out -- and when the client's own
    // `ServerRequestBranchVerification` says it got there without help, which
    // is what `Mage_Frostbolt` does and `Mage_MagmaField` never does.
    bool cast_released = false;

    std::chrono::steady_clock::time_point last_trigger_at{};
    // A montage cannot start while the one before it is still playing, so a
    // second use inside the first one's length begins late and every launch
    // with it. `animation_free_at` is when the character is free again and
    // `ability_start` is where the current use's clock really began
    // (docs/abilities.md).
    std::chrono::steady_clock::time_point animation_free_at{};
    std::chrono::steady_clock::time_point ability_start{};
    aoc::abilities::AbilityHistory ability_history;
    // What each use still playing took when it was admitted -- its price,
    // its charges and where its montage consumes it -- so a dodge rolled
    // out of it can give back what it had not yet earned
    // (abilities/use_receipt.h, net/connection/use_cancel.h). The newest is
    // last; a use that has let the character go is dropped at the next.
    std::vector<aoc::abilities::UseReceipt> use_receipts;
    std::optional<aoc::abilities::PendingUseChoice> pending_use_choice;
    // What `pay_for_use` took for the press being decided, moved into that
    // use's receipt once the use is confirmed.
    std::vector<aoc::abilities::PaidPrice> use_paid;
    // And what the same press did to its caster: the effects
    // `apply_ability_effects` put on that were not standing before (taken off
    // by a cancel before the use is consumed), whether it renewed one that
    // was, and whether a passive's reaction to the use (`ability_consumed`)
    // moved anything -- the two a cancel cannot take back
    // (`UseReceipt::renewed`, `UseReceipt::reacted`).
    std::vector<uint64_t> use_put_on;
    bool use_renewed = false;
    bool use_reacted = false;
    bool toggle_switched_off = false;
    // A cooldown cut that the press's own `ability_consumed` asked for the
    // ability being pressed, before that ability's cooldown had started:
    // Perfect Timing's -5 s on `GetConsumedAbility()` (#126). Held, by
    // record, and applied the moment `replicate_cooldown` starts it.
    uint64_t consuming_ability = 0;
    // The affordable alternative selected before payment, reused when this
    // same use starts its cooldown. Spending must not select another entry.
    std::optional<aoc::abilities::CostQuote> use_cost;
    std::vector<std::pair<std::string, double>> held_cooldown_cuts;
    std::map<uint64_t, std::vector<std::pair<std::string, double>>> due_cooldown_cuts;
    // The speed stat the current use's montage started at, and whose use it
    // is. The client plays a montage at the rate it began with, whatever the
    // use then does to the sheet; this server read the stat live and so ran
    // Ranger_Snipe at 1.0081 -- its own Hasting, +0.2 PhysicalSpeed, was on
    // two milliseconds after the trigger -- while the client drew at 0.8081,
    // and ended the use before the client ever loosed the arrow.
    uint64_t use_ability = 0;
    double use_speed = 0;
    // The ability whose key is still down, if any (abilities/animation_gate.h).
    aoc::abilities::HeldAbility holding{};
    // The latest a hold of a held ability the client never leaves by itself
    // may last, however long the key stays down: its animation's end, from
    // the moment its use really began (`CastSectionCatalog::plays_once`,
    // `Fighter_Whirlwind`; net/connection/predicted_use_end.h). Unset for
    // every other hold. When it passes the combat loop ends the use
    // (`end_capped_hold`) -- nothing else would: the client sends nothing
    // for a Whirlwind after its trigger, and its montage spins in `Exit8`,
    // which links to itself, until it is moved on or ended.
    std::chrono::steady_clock::time_point hold_cap{};
    // The ability trigger this client sent last, as it came
    // (`GameServer::handle_ability_trigger`): what a use reads of the wire
    // past the decode -- the item an item's cast names (`item_cast_for`,
    // consumables.inl). Since develop's split a use runs in
    // `run_admitted_trigger`, which a parked trigger's retry and a `!cast`
    // reach too, without the datagram; this is kept by the use's own
    // ClientInstanceId so only that use reads it. `bytes` begins at the byte
    // holding the payload's first bit, which is bit `start` of it. A `!cast`
    // the server made has none.
    struct TriggerPayload {
        int32_t instance = 0;
        std::vector<uint8_t> bytes;
        size_t start = 0;
        uint64_t bits = 0;
    };
    std::optional<TriggerPayload> trigger_payload;
    // A press `admit` refused only because another use was still queued
    // ahead of it -- retail's own `CastInProgress` -- parked here instead of
    // dropped, and retried by the combat tick once `admit` would accept it
    // (abilities/parked_trigger.h, `GameServer::retry_parked_trigger`).
    aoc::abilities::ParkedTrigger parked_trigger;
    // The held abilities whose cost is being charged on the clock -- Sprint,
    // Guard (abilities/held_drain.h). Apart from `holding`, which is one
    // slot the next held ability overwrites, where a drain runs until the
    // release names its use.
    aoc::abilities::HeldDrains drains;
    // When Stamina may regenerate again. Every drain tick that engages
    // pushes it to a second out, and so does the end of a drain:
    // `General_Stamina_DisableRegen` is a one-second effect, put on by
    // Sprint's and Guard's end hits and by Sprint's stop-moving tick
    // (abilities/held_drain.h, `StaminaRegenBlock`).
    aoc::abilities::StaminaRegenBlock stamina_regen{};
    // How the current hold's repeats named their use, said once when the
    // hold ends (abilities/held_drain.h, `HoldRepeats`).
    aoc::abilities::HoldRepeats hold_repeats{};
    // What each hold put on the character, taken off again when that hold
    // ends (abilities/effect_lifetime.h). `General_Sprint`'s speed is one:
    // its record never runs out, so the end of the hold is the only end it
    // has. One record per ability, because a drain keeps its own until the
    // drain ends and two can run at once.
    aoc::abilities::HeldEffectsByAbility held_effects{};
    // Sitting down (General_Rest) and where it happened. The client stands
    // up by itself when the player moves or does anything else and tells
    // the server nothing, so the server ends it on the same terms
    // (`end_rest_if_broken`). Zero when nobody is sitting.
    uint64_t resting_ability = 0;
    aoc::net::CharacterPosition resting_at{};
    // The last lock a trigger was refused under, and its end: a held key
    // sends a trigger every frame, and the refusal is logged once per lock
    // rather than once per frame (`world::lock_refusing_use`).
    std::string refused_under;
    std::chrono::steady_clock::time_point refused_until{};
    // The last `ClientInstanceId` a refusal has already ended
    // (`GameServer::end_refused_trigger`, called from every refusal branch
    // of `handle_ability_trigger`, `use_ability`, `run_admitted_trigger` and
    // `retry_parked_trigger`). A held key repeats the same id every
    // frame for as long as the refusal stands; ending it again on every
    // repeat, instead of only the first, is what caused the block/attack
    // flicker (docs/open-question-block-attack-flicker.md, "one
    // confirmation then 27 `ClientEndAbility` in 840 ms"). Retail answers a
    // refused trigger the same way for any `EAbilityFailureType` but
    // `CastInProgress`: `ClientEndAbility(ClientInstanceId)`
    // (`HandleServerQueuedAbility`, protocol-ref).
    int32_t last_refused_instance = 0;
    bool refused_trigger_owed(int32_t instance) const {
        return instance != 0 && instance != last_refused_instance;
    }
    // What `GameServer::end_refused_trigger` runs: end `instance` and, only
    // once `send` reports it went out, mark it ended -- the shape
    // `offer_member_status` above uses. A failed send is tried again on the
    // next repeat, since `last_refused_instance` is left as it was.
    template <typename Send>
    void end_refused_trigger(int32_t instance, Send&& send) {
        if (refused_trigger_owed(instance) && send()) last_refused_instance = instance;
    }
    // The `[Timing]` line for a refusal a held key repeats every ~30 ms, said
    // once until the reason changes or a use gets through (abilities/timing_log.h).
    aoc::abilities::RefusalOnce refusals;
    // The last time `sweep_tick` (game_server_combat.inl) ran for each
    // window, by ability and hit key, for its own `[Timing]` line's "since
    // previous". An accepted use restarts its own ability's windows, so a
    // cast's first tick is "first", not "45000 ms since" the last cast's.
    aoc::abilities::SweepClock sweep_clock;
    std::string  position_world; // pinned at Pawn open, never follows lobby selection
    std::optional<uint16_t> position_last_seq;
    std::optional<aoc::net::CharacterPosition> position_last_saved;
    // A new character's first load: the start of its starting area the pawn
    // was opened at (`GameServer::saved_character_position`), which no
    // checkpoint stands for yet. Its first move is held there as a relog's is
    // at `position_last_saved` (`EmberspringService::answer_teleport_moves`),
    // so the end of that hold runs the ability and weapon refresh again once
    // the client has built the character (docs/held-items-wire.md, "A first
    // load has no checkpoint"). Empty whenever a checkpoint was restored.
    std::optional<aoc::net::CharacterPosition> position_login_start;
    std::optional<aoc::net::CharacterPosition> position_current;
    // When the position last moved by more than a centimetre, which is what
    // `IsMoving` is answered from (`abilities::moving`). Moved rather
    // than pressed, because the one reading of retail there is -- a single
    // reader's decode, not settled -- has Blink, a velocity with no input
    // behind it, counted as moving.
    std::chrono::steady_clock::time_point last_moved_at{};
    // What the character's own moves say about how it moves: the newest move's timestamp, acceleration and input
    // bits, the velocity between the newest two, and a dirty counter. Fed by the receive path with the newest trusted
    // move of each packet on the pawn's channel -- a mount's moves never; read by RemotePlayers to tell the players
    // who watch this one the same (features/players/net/move_stream.h).
    aoc::players::MoveStream moves;
    // The fall the character's own moves are in, if any: where it began, its speed and its time at terminal, as
    // retail's fall tick keeps them (features/players/net/fall_tracker.h). Fed by the receive path with every move of
    // an in-order packet on the pawn's channel, reset by whatever else puts the pawn somewhere (`feed_fall`,
    // game_server_receive.inl); a landing is priced by `GameServer::land_fall` (docs/fall-damage.md).
    aoc::players::FallTracker fall;
    // The underwater breath the character is in: its reserve, whether the head was under water at its newest move, and the
    // time since its last PlayerInfo send (features/players/net/breath_service.h; docs/breath.md). Owned by
    // `BreathService`, which reads and writes it through the connection walk of its sink; reset with a new session below.
    aoc::players::CharacterBreath breath;
    // Rogue_Rope's Fall_Damage_Immune, held here as "until the next landing": its record never runs out and nothing in
    // the exported data takes it off, so the effect engine refuses it (`apply_ability_effects`). While this stands the
    // next landing's sheet carries the effect and the FallDamage formula prices it at nothing (`land_fall`); a landing
    // spends it, and it lapses on its own at the time given (world/fall_damage.h kFallDamageImmuneHoldSeconds).
    std::optional<std::chrono::steady_clock::time_point> fall_immune_until;
    // What this connection is held to: its call and chat budgets and the movement judge's last accepted place
    // (features/anticheat/data/rules.h, docs/anticheat.md). Reset with a new session below.
    aoc::anticheat::ConnectionGuard anticheat;
    // What the restricted volumes (config/world/restricted-volumes.json) remember of this player between two moves: the place a refusal holds
    // them at until a move within a step of it is accepted, and whether the start of the next move is known (world/volume_hold.h,
    // docs/restricted-volumes.md). Every kind of move of the player asks it (`GameServer::judge_movement`, `GameServer::try_parse_bunch`).
    // Reset with a new session below.
    aoc::world::VolumeHold volume_hold;
    // Every floor the player has stood on, in order, cut where the walked
    // ground does not join (world/ground_trail.h): what a creature's chase
    // follows and what a creature's reach and noticing ask their floor of
    // (`GameServer::feed_ground_trail`, `contender_floor`,
    // net/game_server/npc_movement.inl; docs/creature-ai.md).
    aoc::world::GroundTrail ground_trail;
    // Where the player is looking, from the same move that carried the
    // position. A melee hurt box stands in front of the character, so without
    // this the box can only be treated as a radius.
    double facing_deg = 0;
    // The same rotation's pitch, and when the newest yaw came: what the
    // `[World]` line reports (net/world_view.h). Nothing reads either for a
    // rule.
    std::optional<double> pitch_deg;
    std::chrono::steady_clock::time_point facing_at{};
    std::string  char_id;
    // The account the ticket this connection came in on was issued for (HandshakeService, EntryTickets::redeem): who the session
    // watch (features/accounts/net/session_watch.h) kicks when that account is banned or suspended. Empty for a replayed or
    // bot connection.
    std::string  account;
    // What this connection shows about `char_id` (name, class, customization), read once from the stored row on first use
    // (GameServer::profile_locked; features/players/net/character_profile.h) -- never from a server-wide "last played".
    aoc::players::ProfileSlot profile;
    std::chrono::steady_clock::time_point last_activity;
    // Set by the client's own close on ch 0 (`aoc::net::closes_connection`,
    // net/connection/connection_teardown.h) and never cleared by a later
    // packet: 51668's ack-only packet arrives 4 ms after its close and
    // refreshes `last_activity` (capture-20260923-094513.jsonl:1290), which
    // would otherwise leave the record waiting out the idle limit anyway.
    // `idle_expired` reads this ahead of every other rule, so a closed
    // connection is reaped on the next second's pass regardless of phase.
    // Cleared by `init_from`, so a restart on the same port is not erased
    // before it gets going (docs/open-defects.md, "The client's own close").
    bool closed_by_client = false;
    // Holds a disconnecting character in the world when they leave while Corrupted, Combatant,
    // or in active PvP combat (#1907, features/pvp/data/combat_logout_linger.h).
    aoc::pvp::CombatLogoutLinger logout_linger;
    // A GM's kick is reaped between receive packets, while no handler holds this record by reference.
    bool gm_disconnect_requested = false;
    // Logged-in GM characters are exempt from inactivity idle disconnects (explicit close/kick/relog still reap).
    bool gm_idle_exempt = false;
    /// Short-lived cache for `commands.dev` used by `dev_observer_disguised_for` on every combat tick
    /// (refreshed every `aoc::gm_tools::kModeRecheckInterval` = 5 s; cleared on `gm.permissions.set` or reconnect).
    struct DevPermissionCache {
        std::optional<bool> allowed;
        std::chrono::steady_clock::time_point due{};
        void clear() {
            allowed.reset();
            due = {};
        }
    } dev_permission_cache;
    uint32_t     magic_header = 0;
    uint32_t     network_version = 0;
    uint16_t     network_features = 0;
    uint8_t      min_version = 0;
    uint8_t      cur_version = 0;
    uint8_t      session_id = 0;
    uint8_t      client_id_bits = 0;
    // Sequence number tracking (14-bit, 0-16383)
    static constexpr uint16_t SEQ_MASK = 0x3FFF;
    uint16_t out_seq     = 0;   // Next outgoing sequence
    uint16_t in_ack_seq  = 0;   // Last incoming seq we acknowledge: packet_receipts.newest()
    // Which client packets arrived, for the history words of our header, and which reliable channel sequences ran
    // already (net/connection/incoming_receipts.h). Both under client_mu_.
    aoc::net::PacketReceipts packet_receipts;
    aoc::net::ReliableReceipts reliable_receipts;
    uint16_t out_ack_seq = 0;   // Remote's last ack of our seq
    bool     has_out_ack_seq = false;
    uint16_t reliable_seq = 1;  // Outgoing reliable channel sequence (UE5 InReliable init=0, so first must be 1)
    uint16_t in_reliable_base = 0; // InReliable[ch] base = ServerSeq % 4096 (saved for bootstrap ChSeq patching)

    // Set only inside the two locked scopes that pack several bunches into
    // one packet (GameServer::combat_loop, GameServer::resend_lost_bunches;
    // net/connection/outgoing_packet.h, step 4/5 of the outgoing-burst
    // plan), and only for that scope's own duration: send_bunch_packet_locked
    // (game_server_send.inl) appends to it instead of framing immediately
    // whenever it is set, so every OTHER sender on this connection must
    // never run while it is -- both scopes already hold client_mu_ for as
    // long as this stays non-null, which every sender needs too, so nothing
    // else can run concurrently; what a batch actually guards against is a
    // sender called from *inside* the same locked scope that frames on its
    // own instead of going through send_bunch_packet_locked (none does,
    // verified: send_partial_open_chain/send_ch0_reliable_payload only run
    // from the native connect sequencer, send_keepalive/
    // send_client_ack_good_move only from the receive/heartbeat threads).
    // Non-owning: the object it points at is a local in whichever scope
    // opened it, cleared before that scope's lock releases.
    aoc::net::OutgoingPacketBuilder* active_batch = nullptr;
    int      nmt_state   = 0;   // 0=awaiting_hello, 1=sent_challenge, etc.
    uint32_t pkt_recv_count = 0; // Data packets received from this client
    std::chrono::steady_clock::time_point last_keepalive_sent; // For periodic keepalives

    // Per-client bootstrap guard — true while bootstrap_loop is running for
    // this client.  Protected by client_mu_ in the recv loop; cleared by
    // bootstrap_loop itself (under client_mu_) when it finishes.
    bool bootstrap_active = false;

    // ── AoC custom packet field ────────────────────────────────────────
    // AoC inserts a custom field right after the UE5 FNetPacketNotify
    // header (packed header + history words), BEFORE standard PacketInfo.
    // ASYMMETRIC sizes:
    //   C>S: 48 bits (6 bytes) — 4 constant + 2 varying
    //   S>C: 56 bits (7 bytes) — 5 constant + 2 varying
    // The client rejects S>C packets with wrong field size
    // ("FaultDisconnect,NotRecoverable,ZeroLastByte").
    //
    // We capture the 6-byte C>S field and extend to 7 bytes for S>C
    // by appending a zero byte.
    static constexpr int CUSTOM_FIELD_BYTES = 6;   // SAME for both C>S and S>C
    static constexpr int CUSTOM_FIELD_BITS  = 48;  // 6 × 8 = 48 bits
    uint8_t  custom_field[6] = {};  // constant per session, from IntrepidExtData[0:6]
    bool     custom_field_captured = false;

    // ── Per-channel outgoing reliable chSeq tracker (Phase B.0e2, 2026-04-27)
    //
    // We need this because cs.reliable_seq above is a SINGLE counter advanced
    // by ch=0 control bunches.  Spliced bunches on other channels (e.g., ch=3
    // for the PC) carry their own captured chSeq values inside the bunch
    // payload.  When we want to send a NATIVE bunch on ch=3 (e.g., the
    // ClientAckUpdateLevelVisibility ack), it must use a chSeq that's
    // contiguous with what the splice has already shipped — otherwise the
    // client classifies it as out-of-window (>1024 bunches from
    // InReliable[ch]) and closes with NMT_Close.
    //
    // Updated by send_captured_packet (post-build parse) and any native send
    // path that emits a reliable bunch on a non-control channel.
    // Map key = ChIndex; value = LAST chSeq we sent on that channel.
    std::unordered_map<uint32_t, uint16_t> last_outgoing_reliable_chseq;
    aoc::net::InboundPartialBunches inbound_partials;

    // ── SULV ACK queue (Phase B.0e2, 2026-04-27) ──────────────────────────
    //
    // SULV (ServerUpdateLevelVisibility) RPCs arrive from the client during
    // the bootstrap splice phase.  Sending the ACK immediately would race
    // the splice (which still has more ch=3 reliable bunches to ship), and
    // we'd have to "reserve" a chSeq value that conflicts with future
    // captured chSeq values baked into the spliced bunches.  Instead we
    // queue ACKs here; drain after WorldBootstrap === complete fires.
    struct PendingSulvAck {
        std::string  package_name;       // extracted from SULV payload
        uint32_t     triggering_ch_idx;  // logging only
        uint32_t     visibility_request_id = 0;  // echoed as CALV TransactionId (rank 2)
    };
    std::vector<PendingSulvAck> pending_sulv_acks;
    bool world_bootstrap_complete = false;
    std::map<uint64_t, aoc::net::PopulationDelivery> population_views;
    // Tree actors whose AttachmentReplication this connection already has. Cleared with the views, so a reopen sends it again.
    std::set<uint64_t> population_attach_sent;
    // World foliage cells (AIntrepidStateIFA opens), keyed by actor ObjectId
    // (docs/gathering-wire.md "AIntrepidStateIFA open"). Unlike a population
    // monster, an IFA is never closed for relevancy any more -- once a view
    // exists it stays in this map for the life of the connection, dormant
    // between opens (docs/gathering-wire.md "Depletion on the wire"): the
    // reopen after a harvest or a respawn is a delta, not a fresh open, and
    // that needs the view's own history (`client_keys`) even while the
    // player is out of range.
    struct FoliageView {
        aoc::net::PopulationDelivery delivery;
        // Not mid-delivery of an open and not awaiting its close: the
        // steady state between opens (under a fallback mode that leaves the
        // channel open instead of closing it, this is simply "nothing to do
        // right now", not "closed"). False while `delivery` is being sent
        // or a close is still owed for it.
        bool dormant = false;
        // Something on this cell changed (a harvest or a respawn) since the
        // client_keys below were last recorded. A dirty view that is out of
        // range is left alone -- it wakes and reopens with the accumulated
        // delta the next time the player is back in range.
        bool dirty = false;
        // The BaseReplicationKey this connection has for each component, in
        // `FoliageCell::components` order -- what the next delta reopen
        // reads `FoliageComponentState::fields_since` from
        // (docs/gathering-wire.md "BaseReplicationKey is the client's
        // last-acked key, not 0").
        std::vector<uint32_t> client_keys;
        // When a completed open's Dormancy close is owed. Set the tick a
        // delivery finishes, consulted the next tick -- "the first tick
        // after delivery" is naturally the next call to `tick_foliage_cells`
        // (100ms later, config/monsters/populations/world.json's own
        // cadence, inside retail's evidenced 67-271ms reopen-to-close gap).
        std::chrono::steady_clock::time_point close_at{};
    };
    std::map<uint64_t, FoliageView> foliage_views;
    // Cells whose view was dropped once because the record forgot a bunch of its channel (`recover_forgotten_foliage_views`,
    // net/game_server/foliage_cells.inl); each is recovered once a connection, so the recovery cannot loop.
    std::set<uint64_t> foliage_recovered;
    // Non-dormant subset of `foliage_views` (delivering fragments or awaiting Dormancy close),
    // keeping Pass 1 of `tick_foliage_cells` O(active) instead of scanning all dormant views.
    aoc::world::ActiveFoliageViews active_foliage_views;
    // Ground loot piles (docs/gathering-wire.md "Ground LootPile"), keyed by
    // actor ObjectId. Opens retain their exact snapshot while in flight;
    // a changed remaining rarity follows it on the live actor channel, or
    // wakes a dormant pile with its current full reopen.
    struct LootPileView {
        aoc::net::PopulationDelivery delivery;
        bool dormant = false;
        // The rarity in the immutable open snapshot, or the last update
        // accepted by the reliable sender. A mismatch with world state
        // stays pending across failed sends and dormancy.
        std::optional<uint8_t> top_rarity;
        std::optional<bool> has_equipment;
        std::chrono::steady_clock::time_point close_at{};
        // Set by an interact (field 78); while true the tick's own
        // Dormancy-close pass leaves the channel open and consults
        // `interaction_expires_at` instead of `close_at` -- review round 2's
        // fix for a pile going dormant ~500ms after an interact reopen,
        // closing the channel out from under the 797 take and the pkt 188
        // emptied update that follow it. Cleared by a successful take that
        // empties the pile (closed immediately instead), a 439
        // ServerCloseLoot naming this pile, or the timeout below.
        bool interacting = false;
        // ponytail: no capture times a real interaction window -- 30s is an
        // unevidenced guess at "long enough to pick something, short enough
        // not to hold a channel open forever if the client never sends 439".
        std::chrono::steady_clock::time_point interaction_expires_at{};
    };
    std::map<uint64_t, LootPileView> loot_pile_views;
    // A looter's channel on someone else's ashes (#1641, loot_piles.inl `start_pile_channel`): the pile, when it began
    // and when it ends, and how many IC status updates it has sent (the start's is the first).
    struct PileChannel {
        uint64_t actor = 0;
        std::chrono::steady_clock::time_point started{}, due{};
        uint32_t updates = 0;
    };
    std::optional<PileChannel> pile_channel;
    // Whether this connection has already been sent the three loot-pile
    // sub-object classes (LootComponent/ItemStorageComponent/
    // InteractableComponent) -- true after this connection's first pile
    // open, so every later one goes out with a 1-export section again
    // (docs/gathering-wire.md "Ground LootPile"). Reset on a fresh
    // handshake, the same as every other per-connection "has seen" flag.
    bool loot_pile_classes_exported = false;
    // Whether this connection has been sent Default__PlayerLootPile_C, the class a killed player's pile is drawn as (a pile of
    // LootPileKind::Player): its CDO goes out with the first one's open and no later one repeats it (PlayerPile::exports,
    // captured_playerlootpile_fresh_open_pkt308.meta.txt carries the component classes alone, ..._corpse_open_pkt329.meta.txt the CDO alone).
    bool player_pile_cdo_exported = false;
    // Standalone AGatherableActor nodes (docs/gathering-wire.md "Actor-Pfad
    // (GatherableActor)", stage 1), keyed by actor ObjectId -- the same
    // shape LootPileView follows: no delta reopen exists for this actor kind
    // either, so there is no `client_keys`/`dirty` pair, only whether an
    // open is in flight or a Dormancy close is owed for one that finished.
    struct GatherableView {
        aoc::net::PopulationDelivery delivery;
        bool dormant = false;
        std::chrono::steady_clock::time_point close_at{};
        // Set while field 78 has started (or is running) a harvest on this
        // node from this connection; the tick's own Dormancy-close pass
        // leaves the channel open while true, the same role LootPileView::
        // interacting plays for a loot pile's own 797/pkt-188 window.
        // Cleared once the harvest finishes or is abandoned.
        bool harvesting = false;
        // Set when `abandon` ran while a wake-up reopen was still mid-delivery
        // (`!dormant && !delivery.opened`): Pass 1 sends `abandon_update` on
        // the channel the moment `delivery` finishes opening (#1104, #709).
        bool abandon_after_open = false;
        // This connection has been shown the node as gathered (the h27=1
        // delta): what the respawn pass (UNVERIFIED, src/net/gatherable_
        // actors.h) uses to decide who needs the un-gather reopen when the
        // node comes back, rather than every connection that merely has a
        // view at all.
        bool shown_gathered = false;
    };
    std::map<uint64_t, GatherableView> gatherable_views;
    aoc::world::ActiveGatherableViews active_gatherable_views;
    // One node's ANodeLayoutReplicator (features/nodes/net/node_layout_replicators.h,
    // docs/node-layout-wire.md), keyed by node guid -- the same shape
    // LootPileView follows (no relevancy close, no delta reopen driven by
    // anything the client does), except a level change *does* reopen a
    // dormant one with a delta, so the key and ids this connection was last
    // sent have to be kept.
    struct NodeLayoutView {
        aoc::net::PopulationDelivery delivery;
        bool dormant = false;
        std::chrono::steady_clock::time_point close_at{};
        // ArrayReplicationKey this connection was last sent for this node --
        // compared against the node's own current one to tell a dormant view
        // needs a delta reopen (a level change bumped it) from one that does
        // not.
        uint32_t array_key = 0;
        // The ReplicationIDs this connection was last sent, in no particular
        // order -- what a later delta reopen's `deleted` is computed against.
        std::vector<uint32_t> ids;
        // What `start_delivery` actually encoded into `delivery`'s fragments
        // -- the node's array_key/item ids at that moment, not whatever they
        // are by the time `push_delivery` finishes sending them. A delivery
        // can span several ticks (a large open, a full traffic window); a
        // node_changed() in between must not be attributed to a delivery
        // that never encoded it, or this view is marked caught up with a
        // change the client was never actually sent (review finding #13).
        // `push_delivery` assigns these to `array_key`/`ids` above on
        // completion; meaningless until then.
        uint32_t pending_array_key = 0;
        std::vector<uint32_t> pending_ids;
    };
    std::map<int64_t, NodeLayoutView> node_layout_views;
    // A node in range of where the server knows the player to be has no view
    // above yet: its open is waiting for the client's world load to settle,
    // for a channel or for this tick's open budget (NodeLayoutReplicators::
    // tick, which sets this every pass it makes). A hold waiting for the town's
    // floor counts the layouts as not delivered while it is set
    // (EmberspringService::answer_teleport_moves).
    bool node_layouts_unopened = false;
    // Whether a node layout this connection was sent still waits for the
    // client's word: a reliable bunch out on a view's channel, neither
    // acknowledged nor forgotten (ReliableResend::pending_on). A dormant view
    // is asked too: a view is made on its channel and keeps it, never
    // released (INodeLayoutSink::close_dormancy), and the layout tick after
    // an open sends the Dormancy close behind it (NodeLayoutReplicators::
    // tick), so a view is dormant while its open may still wait for the
    // client's word. The client takes a layout's assets in the frame that
    // receives it and can stay in that frame for over a minute, sending
    // nothing (docs/node-layout-wire.md, "World load settle"): the idle limit
    // waits for this (net::idle_limit), as a hold waits for the town's floor
    // (EmberspringService::answer_teleport_moves).
    bool node_layout_unacknowledged() const;
    // The plot actors open here and the light classes already exported (plot_actor_views.h).
    PlotActorViews plot_actors;
    // What the population tick last did here, reported by !population. `live`
    // echoes one summary line per tick that changed something -- one line, not
    // one per monster: walking into a camp opens two dozen at once.
    bool population_live = false;
    uint32_t population_last_closed = 0, population_last_opened = 0;
    uint32_t population_reopened_total = 0;   // opens onto a channel used before
    // A population channel belongs to a connection, not to the world. The
    // world used to hand every monster one at startup, which capped the whole
    // population at the reserved range; now a channel is taken when a monster
    // is opened here and given back when it is let go, so the range bounds
    // what ONE player holds at once rather than how many monsters exist.
    // Given back once the client has acknowledged the close and everything
    // before it on the index, not when the close goes out (2026-09-22; the
    // reason is at PopulationChannelPool, net/npc/population_channels.h).
    aoc::net::PopulationChannelPool population_channels;
    bool population_channel_exhausted = false;   // warn once, not every tick
    // Set by `world_traffic_ready()` below: true while this connection's
    // ack-history window is full and the five world ticks that open or
    // update actors are holding back for it (their own relevancy/despawn
    // closes are not held -- docs/open-defects.md "Outgoing bursts overflow
    // the client").
    bool world_traffic_held = false;
    // The world objects that are not creatures -- the Embersprings -- open
    // here, keyed by their index in the loaded set. Kept apart from
    // `population_views` so that nothing counting monsters counts a shrine:
    // !population, the panel, the reroll. The channels come out of the same
    // pool above, keyed by the shrine's actor GUID.
    std::map<size_t, aoc::net::PopulationDelivery> world_object_views;
    std::map<size_t, aoc::net::PopulationDelivery> world_prop_views;
    // The crafting stations open here, by their index in the server's
    // station list (crafting_stations.inl). Apart from `world_object_views`,
    // which EmberspringService reads as shrines through and through; the
    // channels come out of the same pool, keyed by the station's actor.
    std::map<size_t, aoc::net::PopulationDelivery> station_views;
    // A station waited for a channel the pool would not give: said once, not
    // every tick, until a station opens again (docs/crafting.md C1, R7).
    bool station_channel_refused = false;
    // The lift shafts open here, by their index in the server's list
    // (elevators.inl, docs/elevators.md "The lifts"), on channels out of the
    // same pool, keyed by the shaft's actor -- and what this connection was
    // last told of each: the open's three variables and platform height, then
    // every change sent.
    struct ElevatorView {
        aoc::net::PopulationDelivery delivery;
        bool top_gate_open = false;
        bool bottom_gate_open = false;
        int32_t move_state = 0;
        double platform_z_cm = 0;
        // Opened for the client to run its own cycle (config/elevators.json's
        // `client_cycle` experiment), and when the open was built: nothing is
        // sent after it, and a rider's platform is where that cycle has it.
        bool client_cycle = false;
        std::chrono::steady_clock::time_point built_at{};
    };
    std::map<size_t, ElevatorView> elevator_views;
    bool elevator_channel_refused = false;
    // The shaft whose platform this player's moves last named as their base
    // (`ride_elevator`) and when, so a new ride is said once; and the last
    // base a move named that is no platform of this server's while the player
    // stood in a shaft, said once.
    std::optional<size_t> elevator_ride;
    std::chrono::steady_clock::time_point elevator_ride_at{};
    uint64_t elevator_unknown_base = 0;
    // The same for a ship's deck (`ride_deck`, boats.inl): the ship whose part
    // this player's moves last named as their base and when, so a new ride is
    // said once and passes the boarding gate; and the last ship a boarding was
    // refused on, reported once. With the place that move put them in the
    // world and on the deck (the part's offset, and whether it hangs under the
    // root, `deck_base_below_root_cm`), so a ride resumed after a gap is measured
    // from where the ship has carried them since (`deck_move`).
    uint64_t deck_ship = 0;
    uint64_t deck_base_part = 0; // component of the cached ship-relative point, independent of pawn/mount move-stream timing
    // ServerValidClimbSpline (native protocol-ref): only a successfully started Corsair spline may become this pawn's climb base.
    std::optional<aoc::protocol::emit::FIntrepidNetworkGUID> ship_climb_spline;
    std::chrono::steady_clock::time_point deck_at{};
    uint64_t deck_refused = 0;
    std::array<double, 3> deck_where{};
    std::array<double, 3> deck_offset{};
    bool deck_on_mesh = false;
    double deck_below_root_cm = 0.0;
    // A move off the deck was followed since the last move on it (a walk, a
    // jump, a lift, a mount's or a wagon's ride in the world): the next deck
    // move passes the boarding gate again, on the same ship within 2 s too.
    bool deck_stepped_off = false;
    // The crates on the ground open here, a General_DropCrate waiting to put
    // one down and a pick-up under way (crate_drop.inl); channels out of the
    // same pool, keyed by the crate's actor.
    aoc::net::CrateDropViews crate_drop;
    // The death whose wear on the worn gear is settled (net/durability_service.cpp
    // settle_death_wear, docs/durability.md "A death"), by the character's own
    // `died_at`: a death wears once, however many keepalives ask.
    std::optional<std::chrono::steady_clock::time_point> death_wear_for;
    // Sport fishing (net/game_server/sport_fishing.inl): this connection's ActorTrackingComponent --
    // the fishing grounds listed on it, its key -- and whether the SportFisher alignment went out.
    aoc::world::fishing::SportConnection sport_fishing;
    // The weapons and tools lying at the starting areas open here, by their
    // index in the server's list (world_pickups.inl); channels out of the
    // same pool, keyed by the pickup's actor. With each, the ArrayReplication
    // key its IC's gameplay map was last sent at, for the delta that greys
    // it out once the player holds its item.
    std::map<size_t, aoc::net::PopulationDelivery> pickup_views;
    std::map<size_t, uint32_t> pickup_gameplay_keys;
    // The GM's meshes open here -- the Kraken (net/world_state/
    // skeletal_mesh_actors.h) -- keyed by actor GUID, each on the channel it
    // was opened on, out of the same pool.
    struct MeshActorView {
        aoc::net::PopulationDelivery delivery;
        uint32_t channel = 0;
    };
    std::map<uint64_t, MeshActorView> mesh_actor_views;
    // The freeholds' buildings and wells open here, by estate (features/freeholds/net/freehold_buildings.h), each on a channel out
    // of the same pool.
    aoc::freeholds::FreeholdViews freehold_views;
    // The other players this connection is shown (features/players/net/remote_players.h), keyed by the
    // character's actor GUID; each on the channel the pool gave it (`population_channels.channel_of`).
    // `update_owed`: this viewer is owed an update at the subject's current place -- its open finished late, or
    // a stop or turn could not go out under a full traffic window.
    // `ability_key`: the last array key sent on this view's ReplicatedActiveAbilities, counted per view from 1
    // (the client builds each delta on the previous key). `casting`: the ability record whose item the view was
    // last sent as running, zero when none or when its end went out.
    struct RemotePlayerView : aoc::net::PopulationDelivery {
        bool update_owed = false;
        // The cached name in this view's open, or the last reliable CharacterInfo resend. A renamed subject
        // stays owed after backpressure or until an older open finishes (RemotePlayers::name_changed).
        uint64_t name_revision = 0;
        // The same for the worn gear (AppearanceIDs): the subject's appearance revision this view's open drew, or the
        // last reliable resend of it (RemotePlayers::appearance_changed).
        uint64_t appearance_revision = 0;
        // The same for ReplicatedRecordsToLoad on the remote AbilityComponent (OnRep_RecordsToLoad protocol-ref
        // populates that component's own +0x990 soft-asset cache): without pushing updates to already-opened views,
        // viewers that saw a player before its abilities loaded miss VFX (e.g. Bard Saga Apocalypse, #1299).
        uint64_t records_revision = 0;
        uint32_t ability_key = 0;
        uint64_t casting = 0;
        uint64_t music_casting = 0; // independent SongGroup item, beside the foreground cast
        uint64_t emote_casting = 0; // independent EmoteGroup item, beside foreground and SongGroup
        int64_t casting_instance = 0, music_casting_instance = 0, emote_casting_instance = 0;
        uint64_t casting_target_actor = 0, music_casting_target_actor = 0, emote_casting_target_actor = 0;
        // Successful per-view primitives survive a target's despawn until this same cast leaves its loop.
        std::vector<aoc::protocol::emit::ObjectReference> casting_targets, music_casting_targets, emote_casting_targets;
        // When this view's hand is nudged (the weapon set flipped and set back, RemotePlayers::nudge_hands); the
        // zero time point: nothing owed. Set when the open completes for a subject with weapons in hand.
        std::chrono::steady_clock::time_point nudge_due{};
        // The floor (RemotePlayers, docs/remote-players.md "The floor base"): the BaseID this view was last told of (the
        // open's or an update's) and how many more updates repeat it, so a lost unreliable update heals itself.
        uint16_t floor_sent = 0;
        uint8_t floor_repeat = 0;
        // The last base this view was told was a place on a ship's deck (h23-h30): getting off it, or the ship going
        // from this connection, is then told -- a null base or the floor, repeated as a floor is -- whatever the floor
        // setting, or the body stays on the deck. On a mount view, the same for the mount.
        bool deck_sent = false;
        // The same for CurrentMovementInput (h67), which an update carries only when it changed (retail's own way) and
        // then for `kInputRepeats` more: the value this view was last told (0xff: none yet, so its first update
        // carries it) and how many more updates repeat it.
        uint8_t input_sent = 0xff;
        uint8_t input_repeat = 0;
        // On a view of another player's MOUNT (`remote_mount_views`): the viewer has been told the rider is on it (the
        // mount's RiderPtr, the rider's seat and MountPtr), so getting on and off are each said once.
        bool seated = false;
        // On a mount view: OriginalMountClass (handle 4) sent reliably after the mount open finished, so
        // OnRep_OriginalMountClass runs once UMountComponent::BeginPlay has populated BaseCharacterMount.
        bool original_class_sent = false;
        // Post-open floor-settle ladder (`RemotePlayers::floor_nudge`): each rung sends a 1 cm horizontal nudge and
        // returns to the true place `kFloorSettle` later so the client runs FindFloor() once collision has streamed in.
        std::chrono::steady_clock::time_point floor_open{};
        std::chrono::steady_clock::time_point floor_due{};
        uint8_t floor_rung = 0;
        bool floor_stepped = false;
        uint64_t subject_actor = 0;   // on a mount view: the rider's body (the key of `remote_player_views`)
        // On a mount view: the ReplicatedMovementMode byte this viewer was last told of the mount (1, the ground, until
        // told otherwise: the open states none) and how many more updates repeat it. A ridden mount's update carries
        // h33 only when the owner's own mode differs from it, so a ground ride says nothing and a flight is told.
        uint8_t mode_sent = 1;
        uint8_t mode_repeat = 0;
        // On a view of another player's crate mule: the MuleStorageState this viewer was last told of it -- what the open drew
        // (0, Empty, for an open without h12), then each change (`ActiveMount::mule_storage`; docs/trading.md 4.6).
        uint8_t storage_sent = 0;
        // The body's vitals as this viewer was last told them (RemotePlayers::vitals_changed): -1 until the open completes,
        // then what the open drew; `stats_key` is the public vital/StealthLevel array's key, 1 in the open, one more per update.
        int32_t health_sent = -1;
        int32_t max_health_sent = -1;
        int32_t mana_sent = -1;
        int32_t max_mana_sent = -1;
        uint32_t stats_key = 1;
        // What this view has already been told of the subject's CrowdControlState,
        // so a later snare does not replay a stun it already has.
        aoc::net::CrowdControlShadow crowd_control;
        // The body's CurrentEffects (RemotePlayers::effect_shown): the array's key, and the entries this viewer was
        // shown, keyed by the subject's logical item id so an in-place refresh (same record and duration) keeps the
        // viewer's existing wire item id (`PostReplicatedChange`) instead of tearing down and respawning VFX.
        struct ShownEffect {
            uint32_t wire_item = 0;
            uint64_t record_id = 0;
            int32_t stacks = 1;
            float duration = 0.0f;
        };
        uint32_t effects_key = 0;
        std::map<uint32_t, ShownEffect> effects_shown;
        // The body's shield bar (RemotePlayers::shields_changed), the everyone-visible float array (#597):
        // what this viewer was last told it holds, and the array's own key, independent of the owner's (above)
        // and of CurrentEffects'. Empty until told otherwise, so a view that opens after the shield already
        // stands is still caught up on its next tick.
        std::vector<std::pair<uint64_t, float>> shields_sent;
        uint32_t shields_key = 0;
        // Last reliable bInStealth (h66), initially the snapshot built into the open.
        bool stealth_sent = false;
        // Public StealthLevel shares stats_key and field6 with the four vital rows.
        std::optional<float> stealth_level_sent;
        // The same for CombatInfo's bIsDead (RemotePlayers::dead_owed).
        bool dead_sent = false;
        // PlayerInfo's bShowGMTag (RemotePlayers::gm_tag_owed): initialized from the snapshot built into the open, and
        // updated on a post-open change via h23 followed by a two-step AlignmentComponent nudge (`gm_tag_nudge_owed`,
        // `alignments_nudged`) so `OnRep_Alignments` refreshes the simulated proxy's `GMBox`.
        bool gm_tag_sent = false;
        bool dev_tag_sent = false;
        std::string character_title_sent;
        bool gm_tag_nudge_owed = false;
        bool alignments_nudged = false;
        std::chrono::steady_clock::time_point gm_tag_due{};
    };
    std::map<uint64_t, RemotePlayerView> remote_player_views;
    // How often `init_sequences` emptied `remote_player_views` (a restart on this endpoint): RemotePlayers' viewer
    // lists hold pointers into it and drop the ones taken before (`RemotePlayers::Subject::Viewer`).
    uint64_t remote_views_cleared = 0;
    // The mounts of the players this connection is shown, keyed by the mount's actor GUID, each on the channel the
    // population pool gave it (RemotePlayers; the same RemotePlayerView as a body's). A mount is opened before its
    // rider's body and goes before it (docs/remote-players.md "Mounts").
    std::map<uint64_t, RemotePlayerView> remote_mount_views;
    // Allocated only for opened mounts, never for ordinary player pairs.
    std::map<uint64_t, MountStatusEffectView> mount_status_effect_views;
    using PetActorView = aoc::net::PetActorView;
    // Effect interest only: a pet is not known until every open fragment
    // has been delivered. Uses the existing bounded population channel pool.
    std::map<uint64_t, PetActorView> pet_actor_views;
    // Other players' boats shown here, by ship actor (net/boats/ship_view.h,
    // INFERRED from the caravan views). Same population channel pool.
    std::map<uint64_t, aoc::net::ShipView> ship_views;
    /// Whether this connection was last shown `body` (another player's body actor, as it holds it) seated at a ship's helm:
    /// at another player's ship (`ShipView::rider_sent`), or, as the boat's owner, the guest sailing the boat it has out
    /// (`ActiveBoat::guest_body_shown`, docs/boats.md 4.14). A body so seated is sent no movement of its own: the ship
    /// carries it (RemotePlayers).
    bool ship_seats_body(uint64_t body) const {
        if (!body) return false;
        if (active_boat && active_boat->guest_body_shown == body) return true;
        for (const auto& [_, view] : ship_views)
            if (view.rider_sent && *view.rider_sent == body) return true;
        return false;
    }
    /// `body` is off every ship seat this connection was shown it on -- its actor was closed here, or it was unseated --
    /// so the next pass of `sync_ship_views` (`sync_own_boat_helm` for the owner's own boat) seats it again if it still
    /// sits at a helm. RemotePlayers calls it at each of those; the owner's `guest_body_shown` is owed it as a viewer's
    /// `rider_sent` is.
    void forget_ship_seat_of(uint64_t body) {
        if (!body) return;
        if (active_boat && active_boat->guest_body_shown == body) active_boat->guest_body_shown = 0;
        for (auto& [_, view] : ship_views)
            if (view.rider_sent && *view.rider_sent == body) view.rider_sent.reset();
    }
    // The trade wagons open here and the wagon classes this connection was sent
    // (features/caravans/net/caravan_views.h, docs/caravans.md M7.1); channels
    // out of the same pool, keyed by the wagon's actor.
    aoc::net::CaravanViews caravan_views;
    // What this connection has actually been sent of each creature's
    // crowd-control state, by the creature's actor GUID
    // (`aoc::net::CrowdControlShadow`, net/connection/crowd_control_shadow.h;
    // `GameServer::send_crowd_control_state` is the only reader and writer).
    // Absent exactly when nothing has been sent to this connection about
    // that creature since it was last (re)opened here: a fresh open, or a
    // re-open after `GameServer::release_channel` erased the entry.
    std::map<uint64_t, aoc::net::CrowdControlShadow> crowd_control_sent;
    // The player's own pawn, not a creature this connection watches. Keying
    // it in `crowd_control_sent` would share the creature actor map.
    aoc::net::CrowdControlShadow own_crowd_control_sent;
    // Throttle for the [Player] track line; not the respawn checkpoint, which
    // has its own and only moves while grounded.
    std::optional<std::array<double, 3>> position_logged;
    std::chrono::steady_clock::time_point position_logged_at{};
    std::chrono::steady_clock::time_point population_last_closed_at{}, population_last_opened_at{};

    // ── PM150 (2026-06-09) — World Partition cell keepalive ───────────────
    // Cells the client currently considers relevant, harvested from its
    // ServerUpdateLevelVisibility (SULV) reports.  Key = _Generated_/ cell
    // PackageName; value = last VisibilityRequestId echoed back as the
    // keepalive's TransactionId (0 until we decode the real request id).
    // NativeConnectSequencer::do_maintain re-pins every cell in this set at
    // ~1 Hz via GameServer::drive_streaming_keepalive so the client's GC
    // sweep can't unload them after the loading screen drops.
    std::unordered_map<std::string, uint32_t> streaming_relevant_cells;
    std::chrono::steady_clock::time_point last_streaming_keepalive{};

    // ── Phase B.0p4 (2026-04-28 PM) — reactive native ClientRestart ──
    // Set true by send_bunch_packet when it ships pkt#78 (PawnEmitter path)
    // — this is the moment NetGUID 88 (the captured Pawn) becomes resolvable
    // on the client.  Until this flag is set, any reactive ClientRestart we
    // emit would arrive before the client knows about the Pawn → it would
    // call AcknowledgePossession(NULL).
    bool pkt78_emitted = false;
    // Set true the first time we successfully ship a native ClientRestart
    // RPC for this client.  Idempotent guard so we don't keep re-sending
    // every time the client retries SNLW.
    bool reactive_clientrestart_sent = false;

    void init_sequences(int16_t server_seq, int16_t client_seq) {
        out_seq     = server_seq & SEQ_MASK;
        // UE5 InitSequence: InAckSeq = IncomingSequence - 1
        // ("last seq received" before any data arrives)
        in_ack_seq  = (client_seq - 1) & SEQ_MASK;
        packet_receipts.reset(in_ack_seq);
        reliable_receipts = {};   // a new connection's channels count their sequences afresh
        out_ack_seq = (out_seq - 1) & SEQ_MASK;
        has_out_ack_seq = true;
        // Fix #14: AoC initializes InReliable[ch] = ServerSeq % 4096 (not 0).
        // Client expects first reliable ChSequence = InReliable[ch] + 1.
        // S>C ChSequence is 10-bit (MAX_CHSEQUENCE = 1024). The client reads it
        // with SerializeInt(max 1024) and masks 0x3FF (client_routine line 1441,
        // docs/re-plan/poss/fleet/mine-bunch-header.md); this comment said 4096
        // and cost an evening of chasing a two-bit shift into the channel name.
        in_reliable_base = out_seq & 0xFFF;
        reliable_seq = in_reliable_base + 1;
        // A new handshake can reuse the same UDP endpoint. Do not carry
        // its previous character's checkpoint or sequence window forward.
        character_replication.reset();
        character_state_sync.reset();
        ability_expiry.reset();
        move_probe.reset();
        dev_permission_cache.clear();
        shown_buffs_checked_revision = 0;
        shown_buffs_checked_follows = 0;
        player_death.reset();
        population_views.clear();
        population_attach_sent.clear();
        // Every actor the client holds is new after a handshake, so the
        // creatures' movement stamps may start again from nothing.
        movement_clock_began = std::chrono::steady_clock::now();
        foliage_views.clear();
        foliage_recovered.clear();
        active_foliage_views.clear();
        loot_pile_views.clear();
        loot_pile_classes_exported = false;
        player_pile_cdo_exported = false;
        pile_channel.reset();
        gatherable_views.clear();
        active_gatherable_views.clear();
        node_layout_views.clear();
        node_layouts_unopened = false;
        plot_actors.reset();
        population_channels.clear();
        corpse_loot_sent.clear();
        mob_loot_classes_exported = false;
        gm_spawned.clear();
        last_spawned_monster.clear();
        world_object_views.clear();
        world_prop_views.clear();
        station_views.clear();
        station_channel_refused = false;
        elevator_views.clear();
        elevator_channel_refused = false;
        elevator_ride.reset();
        elevator_ride_at = {};
        elevator_unknown_base = 0;
        deck_ship = 0;
        deck_base_part = 0;
        ship_climb_spline.reset();
        deck_at = {};
        deck_refused = 0;
        deck_where = {};
        deck_offset = {};
        deck_on_mesh = false;
        deck_below_root_cm = 0.0;
        deck_stepped_off = false;
        station_window.reset();
        station_craft.reset();
        harbour_craft.reset();
        processing_jobs_of.clear();
        processing_jobs_seen.clear();
        processing_jobs_retry = {};
        processing_jobs_next = {};
        commission_views.clear();
        commission_channel_refused = false;
        commission_previews.clear();
        commission_list_sent.clear();
        commission_board.reset();
        turn_in_window.reset();
        mayoral_board.reset();
        commissions_of.clear();
        commissions_retry = {};
        commissions_next = {};
        commission_holding_next = {};
        quests.reset();
        crate_drop.reset();
        sport_fishing.reset();
        ship_radar.reset();
        pickup_views.clear();
        pickup_gameplay_keys.clear();
        trader_ics.clear();
        mesh_actor_views.clear();
        freehold_views.reset();
        remote_player_views.clear();
        ++remote_views_cleared;
        remote_mount_views.clear();
        mount_status_effect_views.clear();
        pet_actor_views.clear();
        ship_views.clear();
        // A fresh client has no wagon class in its package map: the first wagon
        // it is shown exports them again (features/caravans/net/caravan_views.h).
        caravan_views.reset();
        // A restart on this endpoint is a fresh client with no shadow state
        // of its own; the last connection's record of what it was sent is
        // not this one's to compare against (`crowd_control_sent` above).
        crowd_control_sent.clear();
        own_crowd_control_sent = {};
        population_channel_exhausted = false;
        world_traffic_held = false;
        world_bootstrap_complete = false;
        // A batch is only ever a local in the scope that opened it
        // (combat_loop, resend_lost_bunches), never expected to survive
        // past it -- but a same-port relog reusing this record must not
        // start CONNECTED again with a pointer to a scope that is long
        // gone.
        active_batch = nullptr;
        position_current.reset();
        teleport.reset();
        phased_out = false;
        walk_hold = {};
        respawn.reset();
        dead_respawn_hold.reset();
        attunement.reset();
        callouts.reset();
        certifications.reset();
        dialogue.reset();
        combat_settings.reset();
        pvp_force_flag = false;
        trigger_pvp_force = false;
        pvp_force_sent = false;
        in_combat_sent = false;
        in_pvp_combat_sent = false;
        experience_debt_death = {};
        corruption_lost_death = {};
        experience_debt_sent.reset();
        experience_debt_key = 0;
        story_quests_of.clear();
        story_retry = {};
        story_next = {};
        story_items_next = {};
        story_zoi = 0;
        story_zoi_last = 0;
        story_sent = false;
        story_givers_next = {};
        story_givers_dirty = true;
        story_offers.clear();
        quest_object_views.clear();
        quest_objects_dirty = false;
        quest_object_use.reset();
        event_chest_views.clear();
        event_reward_slots.clear();
        event_reward_window_chest.clear();
        wallet.reset();
        reputation.reset();
        known_recipes.reset();
        trader_store.reset();
        vendor_store.reset();
        citizenship_manager.reset();
        pawn_move_at = {};
        level_visibility_at = {};
        // A mount channel's count goes with the population's. A mount open
        // continues from it (summon_mount), so one left over from the previous
        // client on this endpoint would have the first summon start mid-count
        // instead of at the first sequence, and the one after it be read as
        // behind the stale value and never tracked at all.
        //
        // So do the GM spawns' channels, kGmSpawnFirstChannel up to the
        // lingering zones' range (the mount ring is inside it). A restart
        // forgets the key's spawner, so the next session's first
        // `!spawnmonster` opened channel 150 again at the fixed 954; with
        // the last session's count left here, its health went out at that
        // count plus one, ahead of the fresh client's InReliable, and
        // waited behind a sequence that never came -- the creature never
        // showed damage or death (review of branch 28). A live `!spawnmonster`
        // no longer opens through this range at all -- its channel and first
        // sequence now come from the connection's own PopulationChannelPool
        // (`drain_gm_spawns`, fix/gm-spawn-channels) -- but this clear still
        // matters for the roster bootstrap and NpcSpawnService's own fallback
        // counter below, which do still open at the fixed 954.
        //
        // The roster bootstrap has the identical shape one range down
        // (kRosterFirstChannel up to kGmSpawnFirstChannel): NpcSpawnService
        // reopens every roster NPC at the same fixed 954 on each session
        // (world_bootstrap_emitter.cpp), so a villager's health announce
        // stalled the same way on a same-port restart, and this loop never
        // touched that range at all. Neither did it touch the controller's
        // PlayerState (21) and GameState (23) channels: a stale count here is
        // exactly what `open_player_state`/`open_game_state`
        // (game_server_world_entry.inl) read to decide whether to reopen
        // them, so a reused record's count skipped both, and the client
        // never received GameState's `bReplicatedHasBegunPlay` -- no HUD, no
        // movement, for the rest of that session (docs/open-defects.md, "A
        // restart on the same port reuses the record").
        //
        // Every channel below the population is reassigned by its own open
        // on the next session regardless -- the pawn and controller through
        // `send_partial_open_chain`, PlayerState/GameState and the roster
        // through the bootstrap and the ClientRestart chain -- so only the
        // lingering zones' own range needs to survive: their count goes on
        // past the last client's, so their channels are never opened twice
        // on one record and keep theirs.
        for (auto it = last_outgoing_reliable_chseq.begin(); it != last_outgoing_reliable_chseq.end();) {
            const auto channel = it->first;
            if (channel >= aoc::net::kLingeringFirstChannel && channel < aoc::net::kPopulationFirstChannel)
                ++it;
            else
                it = last_outgoing_reliable_chseq.erase(it);
        }
        // `lingering_shown` is what THIS connection has been shown, not what
        // the world holds -- unlike the channel counts above, nothing about
        // it should survive a restart. Left standing, `show_lingering_zones`
        // skips every field still up because the map says the new client
        // already has it, so the new client is never sent the actor; then
        // `close_finished_zones` still finds the stale entry when the field
        // expires and sends its close on a channel the new client never
        // opened -- the exact shape logged above `lingering_shown`'s own
        // declaration (ReceivedPacket: Connection unknown channel type
        // (None), then BroadcastNetworkFailure: ConnectionLost).
        lingering_shown.clear();
        lingering_actor.clear();
        // What of those this connection has seen erupt goes with them: a
        // stale entry would keep the new client's first open of the same
        // zone from ever playing its eruption.
        lingering_erupted.clear();
        lingering_seen_at.clear();
        lingering_unopened.clear();
        active_mount.reset();
        // The boat's actors were this connection's too (docs/boats.md 4.2);
        // a ship left at sea goes back to its harbour at the next read of the
        // character's ships (boats.inl, `stabled_ships`).
        active_boat.reset();
        riding_boat.reset();
        manning.reset();
        launcher_shots.clear();
        boats = {};
        // The pet is this connection's actor, as the mount is, and the new
        // client has never been sent it. Its effect, if it still stands on
        // the character, puts it out again (`settle_pets`).
        active_pet.reset();
        pending_mount_use.reset();
        mount_cosmetics_told.reset();
        // An item use in flight belongs to the last session's client, and the
        // new one has loaded no item casts yet.
        pending_item_use.reset();
        pending_item_landings.clear();
        pending_loot_open.reset();
        corpse_window.reset();
        pending_reward_selection.reset();
        item_casts_carried.reset();
        inventory_snapshot_probe_sent = false;
        equipment_restore_sent = false;
        equipment_restore_epoch = 0;
        item_bag_repair_checked = false;
        login_delivery_begun = false;
        quest_sort_reported = false;
        resource_bag_component = {};
        resource_bag_component_item = {};
        resource_bag_creations = 0;
        resource_bag_modifiers_sent = {};
        warehouse_creations = 0;
        warehouse_classes_exported = false;
        warehouse_change.reset();
        chat_welcome_sent = false;
        member_status_sent = false;
        node_roles.reset();
        owner_info_exported = false;
        subobject_rpc_logs = 0;
        subobject_rpc_shapes.clear();
        known_abilities_sent = false;
        // A once-per-connection latch, the same shape as the two above: the
        // only writes that clear it are inside the SNLW reactive handler
        // (game_server_inbound.inl), and both need it already false. Left
        // true across a same-port restart, neither that handler's check nor
        // `on_world_bootstrap_complete`'s (`cs.pkt78_emitted &&
        // !cs.reactive_clientrestart_sent`) is ever true again, so the
        // native ClientRestart chain -- the only path that opens the pawn,
        // PlayerState and GameState -- never fires for the new session and
        // it never leaves the loading screen.
        reactive_clientrestart_sent = false;
        // The last connection's key is not this one's; its character is
        // built afresh at login, so there is nothing left to take off.
        holding = {};
        hold_cap = {};
        held_effects = {};
        // Nor is its last use this session's to end: the new client counts
        // its own uses from 0 again (net/connection/predicted_use_end.h).
        last_trigger_live = false;
        pvp_attack_intent.reset();
        last_trigger_client_ended = false;
        // The same for the use in flight: its rate, its volley, what its
        // confirmation was aimed at, and the area ticks it still owed. Each
        // belongs to a trigger of the last session's; the new one starts
        // with none.
        use_ability = 0;
        use_speed = 0;
        volley_shots = 1;
        last_confirm_targets.clear();
        last_confirm_target_actor = 0;
        last_confirm_cast_targeted = false;
        last_confirm_montage = true;
        last_confirm_item = {};
        cast_disruptive_hits = 0;
        cast_disruption_seconds = 0.0f;
        pending_sweeps.clear();
        // What the last session's uses paid is not this one's to give back.
        use_receipts.clear();
        pending_use_choice.reset();
        use_paid.clear();
        use_put_on.clear();
        use_renewed = false;
        use_reacted = false;
        toggle_switched_off = false;
        consuming_ability = 0;
        use_cost.reset();
        held_cooldown_cuts.clear();
        due_cooldown_cuts.clear();
        // And the last trigger's payload, a datagram of the last session's.
        trigger_payload.reset();
        // A held key repeats the same ClientInstanceId every frame while its
        // trigger is refused (refused_trigger_owed, above). A restart on the
        // same endpoint starts that id low again, which a stale value here
        // could still equal, so a refusal the new session owes would look
        // already answered and never send its ClientEndAbility at all.
        last_refused_instance = 0;
        // The last lock a trigger was refused under, and its end
        // (`world::lock_refusing_use`'s own de-duplication, above): a stale
        // lock name and expiry left here could equal the new session's own
        // first lock, which would skip the "cannot use" log line a fresh
        // refusal under that lock owes.
        refused_under.clear();
        refused_until = {};
        // A trigger parked from the last session on this endpoint is not
        // this session's to retry or to end: it named a use, an instance id
        // and an aim point the new handshake's own character never offered.
        parked_trigger.clear();
        // The Music the last session had playing, and the effects its montage turned on, went with the character that
        // owned them. Left standing, the first press of that same Music on this endpoint reads as "again" and turns it
        // off (`GameServer::play_music`, `music_press`).
        music_ability = 0;
        music_effects.clear();
        music_use.reset();
        emote_use.reset();
        pending_vessel.reset();
        known_abilities.clear();
        records_to_load.clear();
        remote_records_to_load.clear();
        weapon_skill_line_sent = 0;
        alignments_sent = false;
        active_ability_items.clear();
        ability_history.reset();
        cooldowns.clear();
        cooldown_items.clear();
        cooldown_probe_item = 0;
        cooldown_probe_sends = 0;
        client_time_sent = false;
        world_time = {};
        skill_array_key = 0;
        skill_tree_items.clear();
        skill_tree_item_id = 0;
        stored_skills_sent = false;
        skills_granted_at_level = 0;
        passives_standing.clear();
        passives_synced_revision = 0;
        passives_synced_weapon.clear();
        guild_effects_standing.clear();
        guild_effects_synced_revision = 0;
        guild_effects_synced_char_revision = 0;
        set_bonus_standing.clear();
        stat_granted_standing.clear();
        stat_granted_synced_revision = 0;
        set_bonus_generation = 0;
        login_weapon_passes.reset();
        crafting.reset();
        weapon_set_answered.reset();
        leveling_seen.clear();
        leveling_baseline_set = false;
        weapon_skill_line.clear();
        // Read again at login, with the skill line, so a character that
        // logs in with other weapons is not judged by the last one's.
        equipped_primary = equipped_ranged = 0;
        equipped_known = false;
        active_target = {};
        defensive_target = {};
        hover_target_guid.reset();
        gathering.reset();
        gathering_began = {};
        callout_array_key = 0;
        callout_next_replication_id = 1;
        callout_pending_delete.reset();
        actionbar_sent = false;
        unhandled_rpc_logs = 0;
        ability_sync = true;
        ability_array_key = 0;
        ability_item_id = 0;
        server_casts.clear();
        pending_zone = {};
        mount_handover = false;
        buff_ui = true;
        shown_buffs.clear();
        stealth_sent.reset();
        opt_in_removed_sent.reset();
        shields_sent.clear();
        shield_item = 0;
        shields_array_key = 0;
        shields_declared = false;
        effect_array_key = 0;
        effect_item_id = 0;
        gm_tag_due.reset();
        gm_tag_timed = false;
        supporter_title_synced = false;
        stat_array_key = 0;
        stat_items_sent.clear();
        stat_items_revision = 0;
        node_keys = {};
        freehold_owner_key = 0;
        global_quest_open = false;
        global_quest_key = 0;
        node_summaries.clear();
        inbound_partials.clear();
        reliable_resend.clear();
        reliable_resend_warned_at = {};
        last_regeneration = {};
        pvp_combat.clear();
        // A drain belongs to the character that was holding the key, and
        // that character is logged out by the restart
        // (`on_connection_restarting`); a relog under the same endpoint
        // must not go on charging the new one.
        drains.clear();
        stamina_regen = {};
        hold_repeats = {};
        last_moved_at = {};
        moves = {};
        fall = {};
        breath = {};
        fall_immune_until.reset();
        // Nor is anybody sitting: the rest was the old character's.
        resting_ability = 0;
        resting_at = {};
        resource_bag_class_exported = false;
        // Same reasoning as the class flag above: a fresh handshake gives
        // the client an empty NetGUID cache, so a montage this server
        // exported to the last session on this endpoint
        // (`montage_reference`, game_server_abilities.inl) is one the new
        // client was never given. Naming it again without a fresh export
        // leaves the client unable to resolve it, and a ground-placed
        // ability's cast bar and its release both go out under a montage
        // nobody can see.
        montages_exported.clear();
        floors_exported.clear();
        owner_info_containers_sent.reset();
        position_world.clear();
        position_last_seq.reset();
        position_last_saved.reset();
        position_login_start.reset();
        ground_trail = {};
        anticheat = {};
        volume_hold = {};
        unstuck_due.reset();
        // The custom field of both directions is the first six bytes of this session's Challenge extension,
        // which HandshakeService sets right after this call (probe P3). Cleared here so that a restart on this
        // endpoint never carries the previous session's bytes in the gap: the client rejects a foreign field
        // outright (FaultDisconnect,NotRecoverable,ZeroLastByte).
        custom_field_captured = false;
        for (auto& b : custom_field) b = 0;
        nmt_state    = 0;
        pkt_recv_count = 0;
        pkt78_emitted = false;
        bootstrap_active = false;
        pending_sulv_acks.clear();
        streaming_relevant_cells.clear();
        last_streaming_keepalive = {};
        last_keepalive_sent = std::chrono::steady_clock::now();
        spdlog::info("[GameServer]   Sequences init: OutSeq={} InAckSeq={} OutAckSeq={} ReliableSeq={} (InReliable[0]={})",
                     out_seq, in_ack_seq, out_ack_seq, reliable_seq, (out_seq & 0xFFF));
    }

    /// Whether the five world ticks that open or update actors (monster
    /// population, foliage cells, loot piles, world objects, gatherable
    /// actors) may do so for this connection this tick: the gap between the
    /// packet about to go out (`out_seq`) and the newest one the client has
    /// acknowledged (`out_ack_seq`) is under half its 256-packet ack history
    /// (`aoc::net::kWorldTrafficWindow`, world_traffic_window.h). Their own
    /// relevancy/despawn closes are never held back by this call -- callers
    /// only guard the opens/updates with it, not the closes they send
    /// regardless (docs/open-defects.md "Outgoing bursts overflow the
    /// client"). Logs once on each transition, not on every tick that asks.
    bool world_traffic_ready(const std::string& client_key) {
        const bool room = aoc::net::world_traffic_has_room(out_seq, out_ack_seq);
        if (!room && !world_traffic_held) {
            world_traffic_held = true;
            spdlog::info("[WorldTraffic] {} held: {} packets unacknowledged, at the {}-packet window",
                         client_key, aoc::net::ReliableResend::difference(out_seq, out_ack_seq),
                         aoc::net::kWorldTrafficWindow);
        } else if (room && world_traffic_held) {
            world_traffic_held = false;
            spdlog::info("[WorldTraffic] {} resumed", client_key);
        }
        return room;
    }

    /// Copy header fields from parsed packet
    void init_from(const ue5_hs::HandshakePacket& pkt) {
        magic_header     = pkt.magic_header;
        network_version  = pkt.network_version;
        network_features = pkt.network_features;
        min_version      = pkt.min_version;
        cur_version      = pkt.cur_version;
        session_id       = pkt.session_id;
        client_id_bits   = pkt.client_id;
        // The entry token is deliberately not kept: it is a credential, and nothing reads it after the handshake.
        if (pkt.has_custom_ext) char_id = pkt.char_id;
        // A restart on the same ip:port reuses this record
        // (`HandshakeService::handle_response`); the previous session's close,
        // if any, must not carry over and have the fresh one reaped early.
        closed_by_client = false;
        logout_linger.clear();
        gm_disconnect_requested = false;
        gm_idle_exempt = false;
    }
};

// ─── The connections, as one thing ──────────────────────────────────────────

/// Every connection the server is holding, by its `address:port` key.
///
/// This is a container and nothing more, on purpose. It does **not** take a
/// lock: `client_mu_` is held by the callers, and deliberately so -- an actor
/// open must not hold it, several paths take it around a whole pass rather
/// than per lookup, and the combat tick's ordering depends on where it is
/// taken. Folding locking in here would be a behaviour change wearing a
/// refactor's clothes, and it is the one thing this type must not do.
///
/// What it does do is replace the same three lines written forty-two times --
/// find, compare against `end()`, dereference -- with a pointer that is null
/// when there is no such connection.
class ClientTable {
public:
    /// The connection with this key, or null. The pointer stays valid while
    /// the table is not modified, which is what every caller already assumed
    /// of the iterator it used before.
    ClientState* find(const std::string& key) {
        const auto at = table_.find(key);
        return at == table_.end() ? nullptr : &at->second;
    }
    const ClientState* find(const std::string& key) const {
        const auto at = table_.find(key);
        return at == table_.end() ? nullptr : &at->second;
    }

    /// The connection with this key, created empty if it is new.
    ClientState& open(const std::string& key) { return table_[key]; }

    void erase(const std::string& key) { erasures_ += table_.erase(key); }

    /// How many connections have been erased from this table, ever. An element is never moved (a node-based map), so
    /// a pointer to a connection stays valid until it is erased: a holder of such pointers (RemotePlayers' viewer
    /// lists) refreshes them when this number is not the one it saw.
    uint64_t erasures() const { return erasures_; }

    /// Iteration stays what it was: a range-for over the connections. The
    /// loops that do it use `continue` and `break`, which a callback cannot
    /// express without changing what they mean, so they are left alone --
    /// the wart this type exists to remove is the lookup, not the loop.
    auto begin() { return table_.begin(); }
    auto end() { return table_.end(); }
    auto begin() const { return table_.begin(); }
    auto end() const { return table_.end(); }

    size_t size() const { return table_.size(); }
    bool empty() const { return table_.empty(); }

private:
    // Unordered, as it was: several paths take "the first connected
    // client" and changing the iteration order would quietly change
    // which one that is.
    std::unordered_map<std::string, ClientState> table_;
    uint64_t erasures_ = 0;
};
