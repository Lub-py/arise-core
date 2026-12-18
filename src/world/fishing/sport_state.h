#pragma once
// Sport fishing's state (docs/sport-fishing.md "State"): one session per
// fisher, from the cast to the corpse; the grounds; and what one connection
// has been told -- its ActorTrackingComponent's items and keys.
//
// The session is driven by a timeline: everything retail does a measured
// time after something else (the hooked montage 0.06 s after the bite, the
// first problem 2.53 s after it, a counter's eleven 0.5 s ticks, the escape's
// close 2.04 s after its ability) is an event due at a world-clock second,
// and the server's tick runs those that are due, in order
// (sport_fishing.inl `tick_sport_fishing`). An event carries the serial of
// what scheduled it -- a problem, a counter -- so one left over from a
// problem or counter that has since been replaced does nothing.
#include "items/inventory.h"
#include "protocol/emit/actionbar_codec.h"
#include "protocol/emit/active_ability_codec.h"
#include "world/fishing/sport_catalog.h"
#include "world/fishing/sport_rules.h"
#include "world/fishing/sport_settings.h"
#include "world/fishing/sport_wire.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace aoc::world::fishing {

/// A fishing ground as the server runs it: spawned from a CacheDB population area, observed, or a GM's.
struct SportGround {
    SportGroundDefinition definition;
    SportGuid tracking_guid{};
    size_t area_index = SIZE_MAX;    // index into SportFishingCatalog::areas() (SIZE_MAX: observed or GM)
    size_t circle_index = SIZE_MAX;  // sub-area circle occupied within area_index
    int64_t cell_x = 0, cell_y = 0;  // partition grid cell when area.prevent_overlap is set
    bool has_cell = false;
    double area_respawn_s = 0;       // area's retail RespawnTime (300 s salt, 150 s fresh)
    double chummed_until = 0;        // world-clock seconds; 0: never chummed
    double retired_at = 0;           // world-clock seconds when depleted (FishHooked >= MaxFishHookedCount)
    std::string chummed_by;
    uint32_t hooked = 0;             // monotonic fish hooked count (AFishingGround::FishHooked, protocol-ref)
    bool active(double now) const { return now < chummed_until && (retired_at == 0 || now < retired_at); }
    // Retail destroys the actor on chum expiry (InitialLifeSpan=3600) or FishHooked >= MaxFishHookedCount (200).
    // Never-chummed, undepleted grounds stay.
    bool expired(double now) const {
        return (retired_at > 0 && now >= retired_at) || (chummed_until != 0 && now >= chummed_until);
    }
    double expiry_time() const {
        if (retired_at > 0 && chummed_until > 0) return std::min(retired_at, chummed_until);
        return retired_at > 0 ? retired_at : chummed_until;
    }
    bool depleted(uint32_t max_hooked) const { return max_hooked > 0 && hooked >= max_hooked; }
    // Respawns after `respawn_s` (retail CacheDB RespawnTime: 300 s salt / 150 s fresh); 0 keeps retired.
    bool respawns(double now, double respawn_s) const {
        return expired(now) && respawn_s > 0 && now >= expiry_time() + respawn_s;
    }
};

enum class SportPhase : uint8_t { Idle, Casting, Hooked, Fighting, Executing, Escaping, Caught };
inline const char* sport_phase_name(SportPhase phase) {
    switch (phase) {
    case SportPhase::Idle: return "idle";
    case SportPhase::Casting: return "casting";
    case SportPhase::Hooked: return "hooked";
    case SportPhase::Fighting: return "fighting";
    case SportPhase::Executing: return "executing";
    case SportPhase::Escaping: return "escaping";
    case SportPhase::Caught: return "caught";
    }
    return "idle";
}

enum class SportEvent : uint8_t {
    IsFishing,        // +0.327 s after the cast: FISH_Player_IsFishing on the player
    HookRoll,         // every 3 s from +6 s: does a fish bite?
    CastTimeout,      // +120 s: no bite
    HookedMontage,    // +0.06 s after the bite: the cast plays the hooked montage
    TargetFish,       // +0.13 s: the player's ActiveTargets name the fish
    HookCallout,      // +0.53 s: "You've hooked a ... fish!", the fish's DebugTimer
    FacePlayer,       // +0.6 s: the fish turns to the player
    CastEnd,          // +1.0 s: the cast's montage null
    Decision,         // a problem starts (or the execute)
    ProblemEnd,       // the problem's montage is over
    ProblemEffectEnd, // its effect, 5 s after it went on, comes off
    PassiveStrain,    // the standing problem's 0.5 s tick
    CounterTick,      // a counter's 0.5 s tick
    Regen,            // the fish's 2 s regeneration
    Move,             // a root-motion or resurfacing step
    ExecuteFly,       // the critical catch: the fish leaves the water
    ExecuteGravity,   //   GravityScale 10000
    ExecuteLand,      //   it lands on the deck
    ExecuteCatch,     //   and is caught
    EscapeFish,       // the escape: the fish's nameplate, ability and effects
    EscapeTarget,     //   the player lets go of it
    EscapeClose,      //   2.04 s after its ability, the fish is gone
    CatchFollowUp,    // +0.06 s after the catch: the counter's montage null; +0.1 s ActiveTargets [null]
    LureCalloutGone,  // the lure's callout leaves the queue 3 s on
    CorpseClose,      // the emptied corpse goes
    FightTimer,       // TEMP_FISH_FightTimer
    DebugTimer,       // 30 s without a new problem
};

struct SportDue {
    SportEvent event;
    uint32_t serial = 0;   // the problem's, the counter's, or 0
};

/// One effect standing on the fish: its fast-array item and EffectId.
struct SportFishEffect {
    uint32_t item = 0;
    int64_t id = 0;
    protocol::emit::EffectInstance instance;
};

/// The fish and what its fisher's client has been told about it.
struct SportFish {
    SportNetRef actor;                 // its components at SportWire's offsets
    std::string block_key;             // its NetGUID block (allocate_player_block)
    uint32_t channel = 0;
    bool opened = false;
    SportGuid character{};             // its CharacterGuid
    const SportSpecies* species = nullptr;
    SportFishSize size = SportFishSize::Small;
    float info_weight = 0, info_length = 0;   // SportFishInfo's
    double crate_length = 0, crate_weight = 0;
    double health = 0, max_health = 0, regen_per_s = 0;
    int strain = 0;
    uint32_t execution_turns = 0;
    std::array<double, 3> position{};
    double yaw = 0, surface_z = 0;
    bool dead = false;
    // Its ReplicatedActiveAbilities: the one item retail keeps there.
    uint32_t ability_key = 0;          // the last key sent
    uint32_t ability_item = 0;         // 0: none yet
    int64_t ability_instance = -1;
    int32_t ability_counter = -1;
    std::optional<protocol::emit::ActiveAbility> ability_last;
    // Its stats and effects: the open sent stats key 6 (items 2, 4, 6) and
    // effects key 2.
    uint32_t stats_key = 6;
    uint32_t effects_key = 2;
    uint32_t next_effect_item = 0;     // the open's are 1 (Lawless_Buff) and 2 (FISH_BrinyBattle)
    int64_t next_effect_id = 0;
    std::map<std::string, SportFishEffect> effects;   // by effect name
    float gravity = 1.0f;
    // Root motion.
    bool root_motion_sent = false;     // RepRootMotion.bIsActive went out with the first
    std::optional<SportNetRef> montage;
    double montage_started = 0;
    std::array<double, 3> velocity{};  // in the fish's frame
    bool moving = false;
    bool resurfacing = false;
    size_t resurface_step = 0;
    double last_move_at = 0;
    // A Breach's swim back to the fisher (sport_rules.h kSportBreachReturn): when it sets off (0: none due),
    // and whether it is under way.
    double return_at = 0;
    bool returning = false;
};

/// One player's sport fishing, from the cast to the corpse.
struct SportSession {
    SportPhase phase = SportPhase::Idle;
    std::string who;
    std::string character_id;
    SportGuid player{};                // the fisher's CharacterGuid
    size_t ground = SIZE_MAX;
    // The cast.
    std::array<double, 3> bobber{}, cast_from{};
    double cast_at = 0;
    std::chrono::steady_clock::time_point cast_pressed{};   // the press, on the clock IsMoving reads
    uint32_t rolls = 0;
    std::string rod_instance, lure_instance;
    uint64_t rod_item = 0, lure_item = 0;
    double power = 0;
    int fishing_level = 0;
    std::optional<protocol::emit::ActiveAbility> cast_item;   // the player's cast, as last sent
    // The lure: always deducted and stored at the hook (sport_take_lure); recovery rolls once when a completed
    // encounter ends (sport_recover_lure) and is reported to the client in sport_tell_lure.
    bool lure_kept = false;
    bool lure_recovery_eligible = true;              // false on gear-unequip escape (forfeits recovery roll)
    bool lure_slot_changed = false;                  // slot 74 changed after hook (client no longer holds pre-hook stack)
    uint64_t lure_taken_restore_epoch = 0;           // ClientState::equipment_restore_epoch when sport_take_lure ran
    std::optional<items::ItemInstance> lure_taken;   // the worn stack as it was before one came off
    std::string lure_said;
    uint32_t cast_item_id = 0;
    std::optional<int32_t> cast_client_instance;  // trigger's ClientInstanceId for ClientEndAbility on cancel (#2014)
    // The forced roll a GM asked for (`!sf hook`).
    std::optional<std::pair<std::string, std::optional<SportFishSize>>> forced_bite;
    std::optional<std::string> forced_problem;
    // The fish.
    std::optional<SportFish> fish;
    double hooked_at = 0;
    double line_limit = 5000;          // farther than this from the fish, it escapes
    // The problem standing on the fish.
    int problem = -1;                  // its index; -1: none (its effect is off)
    int last_problem = -1;
    int runs_since_reel = 0;           // FISHING_Fish_Run picks since the last Dive or Breach (#1912)
    uint32_t problem_serial = 0;
    double problem_started = 0;
    bool slowed = false;
    // The counter running.
    int counter_problem = -1;          // the problem the running counter answers
    uint64_t counter_id = 0;
    uint32_t counter_serial = 0;
    uint32_t counter_item_id = 0;
    std::optional<protocol::emit::ActiveAbility> counter_item;
    int32_t counter_instance = 0;      // its trigger's client instance: a held cancel naming it is its own
    int ticks_done = 0;
    bool fought = false;               // a tick landed: the player is in combat
    double fight_over_at = 0;          // when the player leaves combat again
    // The end.
    bool critical = false;
    std::string end_reason;
    // The timeline.
    std::multimap<double, SportDue> due;
    // The running counter's last tick outcome said at info (one line a press and a change, not eleven).
    int counter_logged = -1;
    void at(double when, SportEvent event, uint32_t serial = 0) { due.emplace(when, SportDue{event, serial}); }
    void clear_due(SportEvent event) {
        for (auto it = due.begin(); it != due.end();)
            it = it->second.event == event ? due.erase(it) : std::next(it);
    }
    bool active() const { return phase != SportPhase::Idle; }
    // The last counter_id remains available for wire cleanup after its hold ends.
    bool counter_active() const { return counter_id != 0 && counter_problem >= 0; }
    bool fish_on_line() const {
        return phase == SportPhase::Hooked || phase == SportPhase::Fighting || phase == SportPhase::Executing;
    }
};

// ---- How a session ends, and what may start one (docs/sport-fishing.md 2.1) --------------------------------

/// What the server knows of the player's moves at a tick.
struct SportMoveReading {
    bool moving = false;                    // abilities::moving(last_moved_at, now): a step within the last second
    double last_step_after_press_s = -1;    // that step's time less the cast's press; negative: none since
    std::optional<double> moved_cm;         // 2D from where the cast was made, when the position is known
};
/// Whether a cast still waiting for a bite ends because the player moved: retail's CancelOnMove,
/// IsMoving(GetOwner()), on a step after the press's own grace -- or the old distance rule.
inline bool sport_cast_moved(const SportFishingSettings& settings, const SportMoveReading& reading) {
    if (settings.cast_cancel_on == "distance") return reading.moved_cm && *reading.moved_cm > settings.cast_cancel_move_cm;
    return reading.moving && reading.last_step_after_press_s > settings.cast_cancel_move_grace_s;
}

/// The sport cast pressed: a first cast, a fresh one replacing the cast still waiting, or a refusal (a fish is on
/// the line, or the encounter is ending -- the client's own !HasHookedFish blocks most of those presses).
enum class SportPress : uint8_t { Start, Replace, Refuse };
inline SportPress sport_press(const SportFishingSettings& settings, SportPhase phase) {
    if (phase == SportPhase::Idle) return SportPress::Start;
    if (phase == SportPhase::Casting && settings.recast_replaces) return SportPress::Replace;
    return SportPress::Refuse;
}

/// Cast Fishing Pole (the AFK cast) pressed afresh while a sport session runs: let it be, end the sport cast it
/// replaces, or refuse it while a fish is on the line.
enum class SportAfkPress : uint8_t { Allow, EndCast, Refuse };
inline SportAfkPress sport_afk_press(const SportFishingSettings& settings, SportPhase phase) {
    if (!settings.exclusive_with_afk || phase == SportPhase::Idle) return SportAfkPress::Allow;
    if (phase == SportPhase::Casting) return SportAfkPress::EndCast;
    if (phase == SportPhase::Hooked || phase == SportPhase::Fighting || phase == SportPhase::Executing)
        return SportAfkPress::Refuse;
    return SportAfkPress::Allow;   // escaping or caught: the encounter is over but for its last steps
}

/// Slot 35 after an equip change, against the rod the session holds (`held`). Retail's only rod check is the cast's
/// Economy_SportFishing_Durability_Cancel, `GetEquipmentDurabilityInSlot(GetOwnerGuid(),EEquipSlot::FishingRod) <= 0.0`
/// (design/ability-branches.json:6173-6175); it reads the slot's durability, never which rod, and no counter reads the
/// rod at all. So another rod with durability left is Swapped and fishes on (#1810: a hotbar press on a Novice pole in
/// the bags swapped it in mid-fight and the fish escaped); an empty slot or a broken rod is Gone. `durability` nullopt:
/// the rod keeps none and counts as whole, as fishing.cpp reads a rod.
enum class SportRodChange : uint8_t { Same, Swapped, Gone };
inline SportRodChange sport_rod_change(const std::string& held, const std::string& worn, std::optional<float> durability) {
    if (worn == held) return SportRodChange::Same;
    if (worn.empty() || (durability && *durability <= 0.0f)) return SportRodChange::Gone;
    return SportRodChange::Swapped;
}

/// The gear changed under a session (an equip, an unequip, a swap): the rod or the lure the cast was made with is
/// no longer worn. Ends a cast; lets a fish on the line escape; leaves a critical catch in the air, an escape and
/// a catch to finish.
enum class SportUnequip : uint8_t { None, EndCast, Escape };
inline SportUnequip sport_unequip(const SportFishingSettings& settings, SportPhase phase, bool rod_gone, bool lure_gone) {
    if (settings.end_on_unequip == "off") return SportUnequip::None;
    const bool ends = rod_gone || (lure_gone && settings.end_on_unequip == "rod_and_lure");
    if (!ends) return SportUnequip::None;
    if (phase == SportPhase::Casting) return SportUnequip::EndCast;
    if (phase == SportPhase::Hooked || phase == SportPhase::Fighting) return SportUnequip::Escape;
    return SportUnequip::None;
}

// ---- The fishing bar --------------------------------------------------------------------------------------

/// Retail's bank 19, slots 0-4, in every full bar payload of a player who had fished (ClientReceiveActionbarSlotPayload:
/// Sportsfishing - Bucktail Lure 3 pkt10314, the critical catch pkt13699, Corsair ship entering radar
/// pkt324/939/1169/1667, Corsair ship movement pkt191, Corsair docking pkt393): ability slots (use type 1) of the
/// player (instigator 0). Other retail players' full bars hold no bank 19 at all (metalworking_construction_crates
/// pkt2834, aoc_tank_mounts_20260208_195241 pkt140, docs/sport-fishing.md 12).
inline constexpr std::array<const char*, 5> kSportFishingBarOrder{
    "FISHING_PLAYER_Pull_Right", "FISHING_PLAYER_Pull_Left", "FISHING_PLAYER_Rapid_Reel",
    "FISHING_PLAYER_Slow_Reel", "FISHING_PLAYER_EaseLine"};
inline std::vector<protocol::emit::ActionbarSlot> sport_fishing_bar(const SportFishingCatalog& catalog) {
    using protocol::emit::ActionbarCodec;
    std::vector<protocol::emit::ActionbarSlot> slots;
    for (size_t k = 0; k < kSportFishingBarOrder.size(); ++k)
        for (const auto& counter : catalog.counters())
            if (counter.name == kSportFishingBarOrder[k]) {
                protocol::emit::ActionbarSlot slot;
                slot.bank = ActionbarCodec::kFishingBar;
                slot.slot = static_cast<int32_t>(k);
                slot.use_type = 1;   // an ability
                slot.instigator = ActionbarCodec::kInstigatorPlayer;
                slot.ability_id = counter.id;
                slots.push_back(slot);
            }
    return slots;
}
/// `bar` with each of `fishing`'s slots that it leaves empty: a player who put something of their own on bank 19
/// keeps it; an empty slot stored there takes the counter in its place.
inline std::vector<protocol::emit::ActionbarSlot> sport_with_fishing_bar(std::vector<protocol::emit::ActionbarSlot> bar,
                                                                         const std::vector<protocol::emit::ActionbarSlot>& fishing) {
    for (const auto& slot : fishing) {
        const auto held = std::find_if(bar.begin(), bar.end(), [&](const auto& one) { return one.same_place(slot); });
        if (held == bar.end()) bar.push_back(slot);
        else if (held->empty()) *held = slot;
    }
    return bar;
}
/// The counters of `fishing` that `bar` leaves empty -- what `sport_with_fishing_bar` would put in: none for a bar
/// that holds them already, nor where a player keeps something of their own.
inline std::vector<protocol::emit::ActionbarSlot> sport_fishing_bar_missing(const std::vector<protocol::emit::ActionbarSlot>& bar,
                                                                            const std::vector<protocol::emit::ActionbarSlot>& fishing) {
    std::vector<protocol::emit::ActionbarSlot> missing;
    for (const auto& slot : fishing) {
        const auto held = std::find_if(bar.begin(), bar.end(), [&](const auto& one) { return one.same_place(slot); });
        if (held == bar.end() || held->empty()) missing.push_back(slot);
    }
    return missing;
}
/// The counters of `fishing` the client may be handed on their own against the stored `bar`: each one whose slot
/// the bar leaves empty or holds that very counter -- never over a player's own.
inline std::vector<protocol::emit::ActionbarSlot> sport_fishing_bar_free(const std::vector<protocol::emit::ActionbarSlot>& bar,
                                                                         const std::vector<protocol::emit::ActionbarSlot>& fishing) {
    std::vector<protocol::emit::ActionbarSlot> handed;
    for (const auto& slot : fishing) {
        const auto held = std::find_if(bar.begin(), bar.end(), [&](const auto& one) { return one.same_place(slot); });
        if (held == bar.end() || held->empty() ||
            (held->use_type == slot.use_type && held->ability_id == slot.ability_id))
            handed.push_back(slot);
    }
    return handed;
}
/// `bar` without each counter of `fishing` that sits in its own slot -- what a hook stored -- so the switch off
/// (`fishing_bar` false) sends none. A player's own slot on bank 19 stays, a counter in another slot among them.
inline std::vector<protocol::emit::ActionbarSlot> sport_without_fishing_bar(std::vector<protocol::emit::ActionbarSlot> bar,
                                                                            const std::vector<protocol::emit::ActionbarSlot>& fishing) {
    const auto stored = [&](const protocol::emit::ActionbarSlot& one) {
        return std::any_of(fishing.begin(), fishing.end(), [&](const auto& slot) {
            return one.same_place(slot) && one.use_type == slot.use_type && one.ability_id == slot.ability_id;
        });
    };
    bar.erase(std::remove_if(bar.begin(), bar.end(), stored), bar.end());
    return bar;
}

/// What one connection's client has been told: its ActorTrackingComponent,
/// exported lazily, and the grounds listed on it.
struct SportConnection {
    bool tracking_exported = false;
    uint32_t tracking_key = 0;         // the last key sent on ActorLocations
    uint32_t next_tracking_item = 1;
    std::map<size_t, uint32_t> tracked;          // ground index -> its item
    std::map<size_t, double> tracked_chum;       // ground index -> the ChumExpirationTimestamp sent
    double next_tracking_at = 0;
    bool fisher_alignment_sent = false;
    std::optional<size_t> in_ground;   // CurrentFishingGrounds, when send_current_fishing_grounds
    // The ground actors open on this client (ground_actors), by TrackingGuid, and what
    // CurrentFishingGrounds last named (the actors' object ids, in order).
    struct GroundView {
        uint64_t actor = 0;
        uint32_t channel = 0;
        bool opened = false;
        bool chummed = false;          // bIsChummed as this client has it
    };
    std::map<SportGuid, GroundView> ground_views;
    std::vector<uint64_t> current_grounds;
    uint64_t ground_actors_version = 0;
    std::optional<std::array<double, 3>> ground_actors_at;
    double ground_actors_next_at = 0;
    bool ground_channel_refused = false;   // said once until a channel comes
    bool fishing_bar_sent = false;         // bank 19's counters, with the bar, at the hook or at the first cast
    void reset() { *this = SportConnection{}; }
};

}  // namespace aoc::world::fishing
