// Included inside GameServer (game_server.h), after mob_loot.inl. A file split, not a class split.
//
// Sport fishing (docs/sport-fishing.md): chum a fishing ground, cast a rod with a lure into it, a fish
// bites and fights -- five moves, five counters -- and is caught (a crate on the back, sold to a harbour's
// Sportfishing Vendor) or escapes, as retail's 13 sport-fishing captures show it:
//
//   * Grounds. design/sport-fishing.json's (the nine the Corsair's radar listed, one per other saltwater set,
//     INFERRED) and a GM's (`!sf ground here`). Every ground within ground_tracking_range_cm of a player is an
//     item of that player's ActorTrackingComponent (`sport_track_grounds`), with its ChumExpirationTimestamp --
//     the only way retail ever told a client about a ground (sf84, sf86, sf87).
//   * Ground actors (`sport_ground_actors`): each ground in range is a BP_FishingGroundMed_C actor open on the
//     client, its bIsChummed kept, and PlayerInfo CurrentFishingGrounds names the ones the player stands in --
//     all the client's own IsWithinFishingGround / IsWithinActiveFishingGround read, so without them the chum
//     item is never thrown and the cast never sent (docs/sport-fishing.md 7.1).
//   * Chum. Economy_SportFishingChum is an item's cast and goes through the item path; its requirement
//     (inside a ground, not an active one, no fish on the line) is answered here (`sport_fishing_requirement`),
//     and 2 s after the throw the ground is active for chum_duration_s (`sport_fishing_chum_thrown`).
//   * The cast (`sport_fishing_trigger`): rod in 35, lure in 74, the bobber inside an active ground. Confirmed
//     with its placement and the 1 s cooldown, PlayerInfo bIsSportFishing, FISH_Player_IsFishing at +0.327 s,
//     then a hook roll at 6, 9, 12 ... 120 s, each the lure's Hook_Rate.
//   * The bite: a SportFish_<Species> actor opened on the fisher's connection (world/fishing/sport_wire.h,
//     bit for bit retail's open), registered as an untouchable NpcCombatant so the loot plumbing knows it;
//     HookedFish, NpcAttackers, the SportFisher alignment, +75 Fishing XP, the hooked montage, the callout.
//   * The fight: a problem every ~5.8 s (the fish's ability, its root motion, its effect), passive strain
//     every 0.5 s, the counters' 0.5 s ticks (solved: health and strain down; wrong: strain up), the fish's
//     2 s regeneration, the critical catch below 7.5 % on the third decision, the escape at 30 strain.
//   * The catch: +125 XP, the lure lost (or kept), the rod -10, a corpse holding the crate with its
//     FishLength and FishWeight, taken with F onto the back; the crate sold at the Sportfishing Vendor for
//     ceil(base + k x weight x mult) copper (`sport_fishing_vendor_transaction`).
//
// Every switch is config/sport-fishing.json's (world/fishing/sport_settings.h); every step logs
// "[SportFishing] ...". Only the fisher sees the fish (a limitation: docs/sport-fishing.md).

// ---- Data and switches ---------------------------------------------------------------------------------------

std::optional<aoc::world::fishing::SportFishingCatalog> sport_catalog_;
bool sport_catalog_tried_ = false;
std::optional<aoc::world::fishing::SportFishingSettings> sport_settings_;
std::optional<std::filesystem::file_time_type> sport_settings_written_;
std::chrono::steady_clock::time_point sport_settings_checked_{};
std::vector<aoc::world::fishing::SportGround> sport_grounds_;
bool sport_grounds_built_ = false;
uint64_t sport_grounds_version_ = 0;
uint64_t sport_ground_serial_ = 0;
std::map<std::string, aoc::world::fishing::SportSession> sport_sessions_;   // by client key
std::mt19937_64 sport_dice_{aoc::util::random_seed64()};
uint64_t sport_fish_serial_ = 0;
bool sport_hooks_installed_ = false;
/// A chum thrown: the ground goes active `chum_cast` seconds on, when the throw's montage puts it in the water.
struct SportChumThrow {
    double due = 0;
    size_t ground = 0;
    std::string who;
    std::string client_key;
};
std::vector<SportChumThrow> sport_chum_throws_;
/// A caught fish's corpse, after its session went back to idle: closed when emptied, or when mob_loot takes
/// it away.
struct SportCorpse {
    std::string client_key;
    std::string block_key;
    uint32_t channel = 0;
    std::string species;
    double died_at = 0;
    double close_at = 0;          // set once it is emptied
};
std::map<uint64_t, SportCorpse> sport_corpses_;   // by the fish's actor
/// A crate sale open at a Sportfishing Vendor, by client key: one 685 a window.
struct SportCrateSale {
    uint64_t vendor_def = 0;
    aoc::protocol::emit::FIntrepidNetworkGUID vendor;
    std::string crate;
    std::chrono::steady_clock::time_point opened{};
};
std::map<std::string, SportCrateSale> sport_crate_sales_;
/// A crate's length and weight by its instance id, for a build whose ItemInstance carries no custom data
/// (request R10): the sale's price reads the weight from here then, for as long as the server runs.
std::map<std::string, std::pair<double, double>> sport_crate_measures_;
/// A fish's open still going out, by client key: the fragments left when a send could not go (channel
/// pressure), sent again each tick until the fish is open (deliver_open, as the cargo crates do).
std::map<std::string, aoc::net::PopulationDelivery> sport_deliveries_;
/// The players watching a fisher are shown the hooked fish too (#1775, fish_to_watchers): by the fish's actor, then
/// by the watcher's client key, its own channel and its open, as the fisher's own (sport_deliveries_). Every block of
/// the fish after its open is the same on each connection (NetGUIDs of the fish's own block, montages by their
/// server-wide ids, exported to the watcher with its open), so the watchers are sent the fisher's blocks as they go.
/// A watcher whose open is not complete when a reliable block is due, or to whom one cannot be sent, is closed out:
/// its client must hold every delta of the fish's fast arrays from the open on, or no fish at all.
struct SportWatcher {
    uint32_t channel = 0;
    bool opened = false;
    aoc::net::PopulationDelivery delivery;
};
std::map<uint64_t, std::map<std::string, SportWatcher>> sport_watchers_;
/// The lure callouts to take out of the queue 3 s on, by client key: (when, item id).
std::map<std::string, std::vector<std::pair<double, uint32_t>>> sport_callout_removals_;
/// Each ground's actor NetGUID (ground_actors), by TrackingGuid: a block of its own, kept for the server's run.
std::map<aoc::world::fishing::SportGuid, aoc::world::fishing::SportNetRef> sport_ground_actor_ids_;
/// A ground actor's open still going out, by (client key, actor).
std::map<std::pair<std::string, uint64_t>, aoc::net::PopulationDelivery> sport_ground_deliveries_;
/// Where the pawn's ActorTrackingComponent sits in the player's NetGUID block (exported lazily, the first time
/// a ground is listed). Clear of 19..25, the bag range 26..125 and 126/127.
static constexpr uint64_t kSportTrackingOffset = 141;

/// design/sport-fishing.json, read once (design generator). Missing: no sport fishing.
const aoc::world::fishing::SportFishingCatalog* sport_catalog();

/// config/sport-fishing.json, read again whenever it changes (looked at once in two seconds).
const aoc::world::fishing::SportFishingSettings& sport_settings();

/// The grounds the server runs: the catalog's (the inferred ones only with inferred_grounds), of the waters
/// switched on, then a GM's, which stay across a rebuild; chum stays on a ground that stays. Every rebuild (any
/// change to config/sport-fishing.json makes one) moves what holds a ground by its index along with it.
void sport_build_grounds();

/// Everything that holds a ground by its index -- a cast or a fight, a chum in the air, each radar's items --
/// follows its ground (by TrackingGuid) from sport_grounds_ into `built`. A ground that is gone is no ground
/// (SIZE_MAX: a cast on it ends "the ground is gone"), and a radar item of one is kept under an index no ground
/// has, so the next listing deletes it.
void sport_reindex_grounds(const std::vector<aoc::world::fishing::SportGround>& built);
void sport_mark_grounds_dirty();
void sport_release_ground_actor(const aoc::world::fishing::SportGuid& guid);
bool sport_ground_in_flight(size_t ground) const;

double sport_now() const;
double sport_uniform();
double sport_normal();
/// ReplicatedServerLastTransformUpdateTimeStamp: a float of the server's own clock (retail's ran in the
/// hundreds of thousands of seconds; the world clock is too big for a float's precision).
float sport_timestamp() const;

/// The ground whose water `at` stands in: the nearest within the radius, of `water` when given.
std::optional<size_t> sport_ground_at(const std::array<double, 3>& at,
                                      std::optional<aoc::world::fishing::SportWater> water = std::nullopt,
                                      double slack_cm = 0);

std::string sport_ground_label(size_t index) const;

// ---- Entry points the shared code calls (docs/sport-fishing.md "Requests") -----------------------------------

/// Whether a ServerTriggerAbility is sport fishing's to answer: the cast, the five counters, the release.
bool sport_fishing_owns(uint64_t ability_id);

/// The player's own RecordsToLoad additions: retail's list (ranger_skill_thorns_toggle_off pkt183) -- the AFK
/// cast, the survey, the sport cast and the five counters -- by name, those the ability catalog knows.
std::vector<uint64_t> sport_fishing_records_to_load();

/// What `loadout_for` hands out as KnownAbilities, with the five counters for a character that knows the sport
/// cast (world/fishing/sport_rules.h sport_known_abilities; config/sport-fishing.json counters_known). Without
/// them the client fails every counter as AbilityInvalid and its button stays grey.
std::vector<uint64_t> with_sport_fishing_known(std::vector<uint64_t> known);

/// Whether the fisher shows in combat: from the first landed tick until 5.1 s after the fish is gone, as
/// retail's player did (sf28a; out of combat 5.1 s after the catch). The hate map cannot say it: the combat
/// loop forgets any grudge of a creature with no Blueprint intelligence, which the fish has none of.
bool sport_fishing_in_combat(const std::string& client_key);

/// Economy_SportFishingChum's activation requirement -- IsWithinFishingGroundWithTag(GetInstigator(), Water.Salt/Fresh)
/// && !IsWithinActiveFishingGround(GetInstigator()) && !HasHookedFish(GetInstigator()) -- which the expression
/// evaluator has no functions for, answered from the grounds. When `item_id` is provided (from item_cast_for),
/// enforces the chum item's water tag before the item is consumed. Nothing for any other ability.
std::optional<bool> sport_fishing_requirement(const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                                              const aoc::abilities::AbilityDefinition& definition,
                                              uint64_t item_id = 0);

/// The chum's cast went through (use_item_cast, after the item was taken): the ground of the chum's water
/// nearest the thrower goes active when the throw lands, chum_cast seconds on (sf84: the expiration is the
/// throw + 2.0 + 3600).
void sport_fishing_chum_thrown(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                               uint64_t ability_id, uint64_t item_id);

/// A counter tick the client asks for (RequestHitVerification_Server, field 22): with tick_source
/// "client_requests" the running counter ticks on it. Retail's client sends two a tick, FISH_Hit_ProblemFailed
/// first (key 1) and the solved hit second (key 2, sf25a/b): the second ticks.
void sport_fishing_hit_request(ClientState& cs, const std::string& client_key, uint64_t hit_guid);

/// ServerNotifyHeldAbilityCancelled naming `instance`, or the release (no instance): the counter's key let go --
/// its ticks stop. A held cancel naming another use (Sprint let go mid-fight) is not the counter's: it runs on.
void sport_fishing_held_cancel(ClientState& cs, const std::string& client_key,
                               std::optional<int32_t> instance = std::nullopt);

/// The connection is gone: its fish closes, its session and sale with it. The lure stays taken (sport_take_lure).
void sport_fishing_disconnect(const std::string& client_key);

/// The bar going out whole (game_server.h `push_actionbar`, request R14). Bank 19's five counters are the only
/// way the client has to press a counter (live 2026-10-03: four problems, 22 s, not one counter sent). "hook"
/// (retail's way, Round 11): the bar as stored, which holds them once the character hooked a fish
/// (`sport_fishing_hook_bar`). "every_bar": added where the stored bar leaves their slots empty, to every full bar.
/// Off: none, not even the ones a hook stored (they stay in the stored bar for when it is on again).
std::vector<aoc::protocol::emit::ActionbarSlot> sport_fishing_bar_default(ClientState& cs,
                                                                          std::vector<aoc::protocol::emit::ActionbarSlot> bar);

/// Retail's HookFish (protocol-ref, docs/sport-fishing.md 11): the third of its three steps fills bar bank 19 from
/// an array of a settings object. With fishing_bar_at "hook" the counters go into the character's stored bar where
/// it leaves their slots empty -- kept, so every later full bar carries them, as every retail full bar of a player
/// who had fished does -- and out on their own to a client that does not hold them yet.
void sport_fishing_hook_bar(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state);

/// Bank 19's counters on their own, without clearing the rest of the bar (a one-off payload, as the mount's
/// Sprint goes): the hook (fishing_bar_at "hook"), the first cast of a connection whose bar went out without them
/// ("every_bar"), or `!sf bar`. A slot the player keeps something of their own on is left out.
bool sport_fishing_send_bar(ClientState& cs, const std::string& client_key, const char* why);

/// Cast Fishing Pole pressed afresh (fishing.inl `start_fishing`): the AFK cast and the sport cast are one
/// DefaultGroup use (exclusive_with_afk). A sport cast still waiting is replaced -- ended here, as the client
/// already shows the AFK montage over it; a fish on the line refuses the press. Returns the refusal, if any.
std::optional<std::string> sport_fishing_afk_press(ClientState& cs, const std::string& client_key);

/// An equip, unequip or swap went through (game_server_inventory.inl's ServerActivateItem and storage-event
/// paths, request R15): the rod or the lure the session was cast with leaving slot 35 / 74 ends it at once
/// (end_on_unequip) -- a cast ends, FISH_Player_IsFishing off; a fish on the line escapes. The hook roll still
/// looks every 3 s besides.
void sport_fishing_gear_changed(ClientState& cs, const std::string& client_key, const aoc::items::InventorySnapshot& before,
                                const aoc::items::InventorySnapshot& after);

// ---- Sending ------------------------------------------------------------------------------------------------

aoc::world::fishing::SportNetRef sport_pawn_ref(const std::string& client_key);
/// A rep layout block on one of the pawn's stably named components (a bare object id).
bool sport_pawn_rep(ClientState& cs, const std::string& client_key, uint64_t component,
                    const aoc::protocol::emit::BunchWriter& stream, const char* what);
bool sport_player_info(ClientState& cs, const std::string& client_key, const aoc::protocol::emit::BunchWriter& stream,
                       const char* what);
bool sport_player_combat(ClientState& cs, const std::string& client_key, const aoc::protocol::emit::BunchWriter& stream,
                         const char* what);
bool sport_owner_info(ClientState& cs, const std::string& client_key, const aoc::protocol::emit::BunchWriter& stream,
                      const char* what);
/// BP_AddLocalizedCallout (119) in the artisanship string table.
bool sport_callout(ClientState& cs, const std::string& client_key, const aoc::world::fishing::SportCallout& callout);
/// The montage's NetGUID on this connection, exported the first time (montage_reference).
aoc::protocol::emit::ObjectReference sport_montage(ClientState& cs, const std::string& client_key,
                                                   const aoc::world::fishing::SportMontage& montage);
aoc::world::fishing::SportNetRef sport_montage_ref(ClientState& cs, const std::string& client_key,
                                                   const aoc::world::fishing::SportMontage& montage);

/// One of the player's own ReplicatedActiveAbilities items, confirmed as confirm_ability keeps the books: the
/// ability's previous item out, the new one in under the next item id, counter and key. Returns its item. The
/// players watching the angler are shown it too (RemotePlayers::cast_started), `name` playing `shown`.
uint32_t sport_confirm_player(ClientState& cs, const std::string& client_key, aoc::protocol::emit::ActiveAbility& ability,
                              const std::string& name, const aoc::world::fishing::SportMontage& shown);
/// The same item changed: a montage set or nulled, a jump. Its counter moves on. A null montage ends it on the
/// watchers' views too (RemotePlayers::cast_ended).
void sport_update_player_item(ClientState& cs, const std::string& client_key, uint32_t item,
                              aoc::protocol::emit::ActiveAbility& ability, const char* what);

// ---- The fish on the wire ------------------------------------------------------------------------------------

bool sport_fish_blocks(ClientState& cs, const std::string& client_key, const aoc::world::fishing::SportFish& fish,
                       const aoc::protocol::emit::BunchWriter& blocks, const char* what);
/// The fish opened to the connections watching its fisher (sport_watchers_): built as the fisher's `open`, with the
/// watcher's own NetGUID of the fisher's body for ActiveFisher and ActiveTargets, the fish's montages exported first.
void sport_open_fish_to_watchers(const ClientState& fisher, const aoc::world::fishing::SportFish& fish,
                                 aoc::world::fishing::SportWire::FishOpen open);
/// One block of the fish, sent to its fisher already, to its watchers.
void sport_watchers_send(const aoc::world::fishing::SportFish& fish, const aoc::protocol::emit::BunchWriter& block,
                         bool reliable, const char* what);
/// The watchers' opens still going out, a step on.
void sport_watchers_deliver(uint64_t fish_actor);
/// One watcher's fish closed and forgotten; every watcher's, with `key` empty.
void sport_watchers_close(uint64_t fish_actor, const std::string& key, const char* why);
/// The fish's own actor block: its movement, its root motion.
bool sport_fish_actor(ClientState& cs, const std::string& client_key, const aoc::world::fishing::SportFish& fish,
                      const aoc::protocol::emit::BunchWriter& stream, const char* what, bool reliable = true);
aoc::protocol::emit::ActorMovement sport_movement(const aoc::world::fishing::SportFish& fish,
                                                  const std::array<double, 3>& velocity = {}) const;
/// The fish's one ReplicatedActiveAbilities item: replaced (the previous deleted, the next item, instance and
/// counter, sf19 and sf61) or changed in place (the counter on, sf30, sf33).
bool sport_fish_ability(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportFish& fish,
                        aoc::protocol::emit::ActiveAbility item, bool replace, const char* what);

/// One change to the fish's stats and effects, in one block, under the next keys.
struct SportFishChange {
    std::vector<std::string> remove;                                             // effect names
    std::vector<std::pair<std::string, aoc::protocol::emit::EffectInstance>> put; // name, the instance
    std::optional<float> health, gravity;
};
bool sport_fish_change(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportFish& fish,
                       const SportFishChange& change, const char* what);
/// A fresh effect instance on the fish, under a new EffectId.
aoc::protocol::emit::EffectInstance sport_fish_effect(aoc::world::fishing::SportFish& fish, std::string_view name,
                                                      const aoc::world::fishing::SportGuid& instigator,
                                                      std::optional<float> duration = std::nullopt, int32_t stacks = 1);
/// FISH_Strain as it stands now: stacked in place on its one item, deleted at zero (sf22, sf27, sf74).
void sport_strain_change(aoc::world::fishing::SportFish& fish, SportFishChange& change);

/// Opens (or keeps opening) the fish on its fisher's connection: a channel from the population pool, the
/// open in its fragments, delivered as the cargo crates are (crate_drop.inl). True once it has all gone out.
bool sport_deliver_fish(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportFish& fish,
                        aoc::net::PopulationDelivery& delivery);

/// Lets the fish go: the channel closed (reason Destroyed) and given back, the combatant forgotten, the
/// NetGUID block released. `cs` null: the connection is gone already.
void sport_release_fish(ClientState* cs, const std::string& client_key, aoc::world::fishing::SportFish& fish,
                        const char* why);

// ---- The cast -----------------------------------------------------------------------------------------------

/// The player's gear for a cast: the rod in 35 and the lure in 74, read from the stored inventory.
struct SportGear {
    aoc::items::ItemInstance rod, lure;
    const aoc::world::fishing::SportRod* rod_record = nullptr;
    const aoc::world::fishing::SportLure* lure_record = nullptr;
};
std::optional<SportGear> sport_gear(const aoc::world::CharacterSnapshot& state, std::string& why);

int sport_fishing_level(const aoc::world::CharacterSnapshot& state);

/// ServerTriggerAbility for the cast, a counter or the release (game_server.h's dispatch).
void sport_fishing_trigger(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                           const aoc::world::CharacterSnapshot& state, const aoc::protocol::emit::AbilityTrigger& trigger);

void sport_cast(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                const aoc::protocol::emit::AbilityTrigger& trigger);

/// The cast over with no fish: the cast's montage null, bIsSportFishing false, FISH_Player_IsFishing off.
/// `cancel`: the client's own branch ended it (CancelOnMove), and retail's update carries no jump (234713
/// pkt23361: montage null, jump 0, then bIsSportFishing false 67 ms on).
void sport_end_cast(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s,
                    const std::string& why, bool cancel = false);

// ---- The bite -----------------------------------------------------------------------------------------------

void sport_hook_roll(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                     aoc::world::fishing::SportSession& s);

void sport_bite(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                aoc::world::fishing::SportSession& s, const aoc::world::fishing::SportLure& lure, double roll, double chance);

// ---- The fight ----------------------------------------------------------------------------------------------

/// The player's location, for the fish's abilities' placement and the hits.
std::array<double, 3> sport_player_at(const ClientState& cs, const aoc::world::fishing::SportSession& s) const;

void sport_decision(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s, uint32_t serial);

void sport_problem_end(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s, uint32_t serial);

void sport_problem_effect_end(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s,
                              uint32_t serial);

void sport_passive_strain(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s,
                          uint32_t serial);

void sport_move(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s, uint32_t serial);

void sport_regen(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s);

// ---- The counters -------------------------------------------------------------------------------------------

void sport_counter(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                   const aoc::protocol::emit::AbilityTrigger& trigger);

/// One 0.5 s tick of the running counter (sf26-sf39): solved, failed or idle.
void sport_counter_tick(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                        aoc::world::fishing::SportSession& s);

// ---- The critical catch ---------------------------------------------------------------------------------------

void sport_execute(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s);

void sport_execute_step(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s,
                        aoc::world::fishing::SportEvent event);

// ---- The catch ------------------------------------------------------------------------------------------------

/// The lure at the hook. Always takes one off the worn stack in slot 74 and stores it at once, before the fish
/// reaches the client, before hook XP, and before anything the catch grants. A relog, death, or unequip mid-fight
/// therefore leaves it spent (anti-relog exploit protection). Post-encounter recovery (1x base, or
/// critical_keep_lure_mult on a critical catch) runs only after a completed fight in `sport_recover_lure`.
/// False when it could not be taken: nothing hooks then.
bool sport_take_lure(ClientState& cs, const aoc::world::CharacterSnapshot& state, aoc::world::fishing::SportSession& s);

/// The lure told at the encounter's end, where retail tells it (sf43, sf75): the 236 Remove with the stack as it
/// was and a count of one, and the callout queue's ConsumeLureMessage (sf64), taken out 3 s later (sf65); or the
/// kept callout. Stores nothing.
void sport_tell_lure(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s);

/// Post-encounter lure recovery: rolls once against `sport_keep_lure_chance` scaled by `outcome` (1x on a normal
/// catch or natural escape, `critical_keep_lure_mult` on a critical catch, 0x on forfeit/disconnect/abandon) and, on
/// success, restores one lure via `EquipmentService::restore_equipped`. Only marks `s.lure_kept = true` when storage
/// succeeds so the client is never falsely told a lure was kept.
void sport_recover_lure(ClientState& cs, const aoc::world::CharacterSnapshot& state,
                        aoc::world::fishing::SportSession& s, aoc::world::fishing::SportLureOutcome outcome);

void sport_queue_lure_callout(ClientState& cs, const std::string& client_key, const std::string& key,
                              const std::vector<std::pair<std::string, std::string>>& arguments);

/// The rod after a catch (sf44): its durability less rod_durability_loss, stored, and ClientUpdateItemDurability.
std::string sport_wear_rod(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                           const aoc::world::fishing::SportSession& s);

/// PersistedItemInstanceCustomData (items::ItemInstance::custom_data): a crate's FishLength and FishWeight. Used
/// directly, so that a renamed field stops the build instead of the crate silently losing its measures.
static void sport_set_measures(aoc::items::ItemInstance& item, double length, double weight);
static std::optional<double> sport_weight_of(const aoc::items::ItemInstance& item);
std::optional<double> sport_crate_weight(const aoc::items::ItemInstance& crate);

void sport_catch(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                 aoc::world::fishing::SportSession& s, bool critical);

/// After a catch: the running counter's montage null (sf50), ActiveTargets [null] (sf51), and the session is
/// done -- the corpse lives on in sport_corpses_.
void sport_catch_follow_up(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s);

// ---- The escape -----------------------------------------------------------------------------------------------

void sport_escape(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s,
                  const std::string& why, bool allow_lure_recovery = true);

void sport_escape_step(ClientState& cs, const std::string& client_key, const aoc::world::CharacterSnapshot& state,
                       aoc::world::fishing::SportSession& s, aoc::world::fishing::SportEvent event);

/// The fish let go without the minigame's own end: the player died, or a GM cleared it. Nothing granted; the
/// lure was taken at the hook and is told here.
void sport_abandon(ClientState& cs, const std::string& client_key, aoc::world::fishing::SportSession& s, const std::string& why);

// ---- The corpse's take (mob_loot.inl's 797 hands a fish corpse here) ---------------------------------------------

/// ServerRequestLootStorageEvents (797) or ...Event (796) on a fish's corpse: the crate onto the back (slot 53),
/// never into the bags -- 241 for the window's last item, then the 236 Add with its toast and the crate's
/// custom data (sf55, sf56) -- the crate's slowness and look with it (the equipment sync, sf57, sf58), and the
/// corpse closes 30 ms later. True when the take named a fish's corpse, whatever came of it.
bool sport_fishing_corpse_take(ClientState& cs, const std::string& client_key, const uint8_t* data, size_t data_len,
                               size_t pos, uint64_t payload_bits, bool single);

// ---- The sale at the Sportfishing Vendor ------------------------------------------------------------------------

/// "Sell Crate" on a harbour's Sportfishing Vendor (harbours.inl's `sportfish_crate_sale_hook_`): with a fish
/// crate on the back, 193 ClientOpenCrateSellWindow -- Harbor_Sportfishing_Vendor, the crate counted 0, no
/// nodes (captured_trade_sell_window_fish_pkt190) -- and the sale opens on this connection.
bool sport_fishing_open_crate_sale(ClientState& cs, const std::string& client_key, const std::string& who,
                                   const aoc::protocol::emit::FIntrepidNetworkGUID& vendor);

/// 685 ServerHandleVendorTransaction for a fish crate sale this connection has open (trading.inl's dispatch):
/// the crate off the back (236 Remove, "Removed"), 266 Money + ceil(base + k x weight x mult) (sf93-sf96),
/// the wallet. False when no fish crate sale is open here for the cart's VendorDef.
bool sport_fishing_vendor_transaction(ClientState& cs, const sockaddr_in& addr, const std::string& client_key,
                                      const aoc::world::CharacterSnapshot& state,
                                      const aoc::protocol::emit::VendorCodec::VendorTransaction& cart);

/// harbours.inl's hook: the Sportfishing Vendor's Sell Crate comes here.
void sport_install_hooks();

// ---- The grounds on each player's radar ----------------------------------------------------------------------------

/// Every ground within range is an item of the pawn's ActorTrackingComponent; one that leaves the range is
/// deleted; a chum's new expiration is the same item changed (sf84, sf86, sf87). The component is exported
/// the first time.
void sport_track_grounds(ClientState& cs, const std::string& client_key);

// ---- The ground actors ---------------------------------------------------------------------------------------------

/// A ground's actor NetGUID: a NetGUID block of its own the first time, kept by TrackingGuid (a rebuild of the
/// grounds keeps it). Zero when no block is left.
aoc::world::fishing::SportNetRef sport_ground_actor(const aoc::world::fishing::SportGround& ground);

/// One client's ground actors, every tick (ground_actors, INFERRED): each ground within ground_actor_range_cm is
/// an AFishingGround open on its own channel (its TrackingGuid the radar item's, bIsChummed set when chum lands),
/// closed out of range or when chum expires; and PlayerInfo CurrentFishingGrounds names the open ones the player stands in
/// (ground_radius_cm), nearest first. The client's IsWithinFishingGround and IsWithinActiveFishingGround -- the
/// chum's and the cast's activation requirements -- read nothing but that list and the actors' bIsChummed
/// (CL439850 protocol-ref, protocol-ref): with no ground actor named there the chum item is never thrown and the cast
/// never sent. Retail closed a ground's channel in the packet that emptied the list (critical catch pkt6533).
void sport_ground_actors(ClientState& cs, const std::string& client_key);

// ---- The tick ---------------------------------------------------------------------------------------------------

void tick_sport_fishing();

// ---- GM commands (docs/chat-commands.md) ------------------------------------------------------------------------

/// `!sf ...`: the grounds, the chum, the next bite and problem, the strain, the status, a reload.
void add_sport_fishing_commands(ChatCommandTable& table, ClientState& cs, const std::string& client_key);
