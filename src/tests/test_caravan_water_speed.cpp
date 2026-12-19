// Standalone unit tests for the temporary Caravan water-speed UI-visibility workaround
// (`caravans.water_speed_from_offroad` and `caravans.water_speed_offroad_mult` in BalanceConfig).
//
// Why this workaround exists:
//   In-game caravan part tooltips currently show Base Speed and Road Speed, NOT Water Movement Speed
//   (Caravan_MoveSpeedWaterBaseRating). Until a larger client UI rework exposes Water Speed to players,
//   enabling `water_speed_from_offroad` derives Caravan_MoveSpeedWater from visible offroad speed
//   (Mount Base Speed + Wheels Base Speed) multiplied by `water_speed_offroad_mult` (default 1.25 = +25%).
//
// Requires ZERO retail design/ files, ZERO external fixtures, and ZERO PostgreSQL instance.
#undef NDEBUG
#include "features/caravans/data/basic_caravan.h"
#include "features/caravans/data/stabled_vehicle.h"
#include "features/caravans/net/caravan_collect.h"
#include "features/caravans/net/caravan_service.h"
#include "features/caravans/net/caravan_turn_in.h"
#include "features/caravans/wire/caravan_boost_codec.h"
#include "features/caravans/wire/caravan_open_codec.h"
#include "features/caravans/wire/caravan_ride_codec.h"
#include "features/live_rates/data/balance_settings.h"
#include "net/connection/client_state.h"
#include "protocol/emit/bunch_writer.h"
#include "protocol/emit/guid_hex.h"
#include "protocol/net_guid_allocator.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition, message)                                                                  \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, std::string(message).c_str()); \
            std::abort();                                                                          \
        }                                                                                          \
    } while (0)

namespace {

using ::ClientState;
using ::ClientTable;
using aoc::balance::BalanceConfig;
using aoc::net::BasicCaravan;
using aoc::net::CaravanPlayer;
using aoc::net::CaravanRider;
using aoc::net::CaravanService;
using aoc::net::CharacterPosition;
using aoc::net::CommitOutcome;
using aoc::net::CrateBackChange;
using aoc::net::CrateMoved;
using aoc::net::CrateStore;
using aoc::net::CrateStored;
using aoc::net::CrateWay;
using aoc::net::ICaravanCollectSink;
using aoc::net::ICaravanSink;
using aoc::net::ICaravanTurnInSink;
using aoc::net::PopulationDelivery;
using aoc::net::StabledVehicle;
using aoc::net::VehicleMint;
using aoc::net::WagonCargoDrop;
using aoc::protocol::emit::ActionbarSlot;
using aoc::protocol::emit::BunchWriter;
using aoc::protocol::emit::CaravanBoostCodec;
using aoc::protocol::emit::CaravanGuid;
using aoc::protocol::emit::CaravanOpenCodec;
using aoc::protocol::emit::CaravanRideCodec;
using aoc::protocol::emit::CaravanSlot;
using aoc::protocol::emit::FIntrepidNetworkGUID;
using aoc::protocol::emit::GuidHex;
using aoc::world::CaravanNodeBoons;
using Clock = std::chrono::steady_clock;
using std::chrono::seconds;

constexpr double kRadius = 25000.0;
constexpr double kWorldSeconds = 4321.5;
constexpr double kEffectSeconds = 13900000.25;
constexpr uint64_t kMade = 639058533760000000ULL;
const CaravanGuid kOwner{0x52a0237bu, 0xe1d04b58u, 0xb2a8a405u, 0x6a80fc86u};

CaravanGuid guid_of(uint32_t n) { return {0x10000000u + n, 0x20000000u + n, 0x30000000u + n, 0x40000000u + n}; }

std::string bits_of(const BunchWriter& writer) {
    std::string out;
    out.reserve(writer.bit_pos());
    for (size_t i = 0; i < writer.bit_pos(); ++i)
        out.push_back(((writer.data()[i >> 3] >> (i & 7)) & 1) ? '1' : '0');
    return out;
}

struct Recorder final : ICaravanSink {
    struct Sent {
        std::string kind;
        std::string client_key;
        uint32_t channel = 0;
        std::string bits;
    };

    ClientTable* table = nullptr;
    std::map<std::string, CaravanPlayer> players;
    std::map<std::string, CaravanRider> riders;
    std::map<std::string, aoc::protocol::PlayerNetGuidBlock> blocks;
    std::map<std::pair<uint64_t, uint64_t>, double> part_stats;
    std::function<std::optional<aoc::world::CaravanRoad>(double, double, double)> road_lookup;
    std::function<CaravanNodeBoons(double, double, double)> node_boons_lookup;
    std::vector<Sent> sent;
    uint32_t next_seq = 1;
    uint32_t minted = 0;
    uint64_t next_base = 0x3000000;

    uint32_t acquire_channel(ClientState& cs, uint64_t actor) override { return cs.population_channels.acquire(actor); }
    uint32_t open_sequence(ClientState&, uint32_t) override { return next_seq++; }
    bool deliver(ClientState&, const std::string&, uint32_t, PopulationDelivery& delivery) override {
        const bool was_open = delivery.opened;
        delivery.deliver([](const BunchWriter&) { return true; });
        return !was_open && delivery.opened;
    }
    bool close_and_release(ClientState& cs, const std::string&, uint32_t, uint64_t actor) override {
        cs.population_channels.release(actor);
        return true;
    }
    void reclaim_channels(ClientState& cs) override { cs.population_channels.reclaim(cs.reliable_resend); }
    aoc::protocol::PlayerNetGuidBlock allocate_block(const std::string& key) override {
        auto& block = blocks[key];
        if (!block.base) {
            block.base = next_base;
            next_base += 256;
        }
        return block;
    }
    void release_block(const std::string&) override {}
    std::optional<CaravanPlayer> player(const std::string& key) override {
        const auto it = players.find(key);
        return it == players.end() ? std::nullopt : std::optional<CaravanPlayer>(it->second);
    }
    std::string random_instance_id() override { return GuidHex::format(guid_of(++minted)); }
    uint64_t now_ticks() override { return kMade; }
    double world_seconds() override { return kWorldSeconds; }
    double effect_seconds() override { return kEffectSeconds; }
    std::optional<aoc::world::CaravanRoad> road_at(double x, double y, double z) override {
        return road_lookup ? road_lookup(x, y, z) : std::nullopt;
    }
    CaravanNodeBoons node_boons_at(double x, double y, double z) override {
        return node_boons_lookup ? node_boons_lookup(x, y, z) : CaravanNodeBoons{};
    }
    ClientState* connection(const std::string& key) override { return table ? table->find(key) : nullptr; }
    std::optional<CaravanRider> rider(const std::string& key) override {
        const auto it = riders.find(key);
        return it == riders.end() ? std::nullopt : std::optional<CaravanRider>(it->second);
    }
    bool possess(ClientState&, const std::string& key, const FIntrepidNetworkGUID&) override {
        sent.push_back({"possess", key, 0, {}});
        return true;
    }
    void leave_foot(ClientState&, const std::string&) override {}
    void camera_mode(ClientState&, const std::string&) override {}
    bool vehicle_bar(ClientState&, const std::string&, const std::vector<ActionbarSlot>&) override { return true; }
    bool component_rpc(ClientState&, const std::string&, uint32_t, const FIntrepidNetworkGUID&, uint32_t, uint32_t,
                       const BunchWriter&) override { return true; }
    bool controller_exports(ClientState&, const std::string&, const BunchWriter&) override { return true; }
    bool controller_blocks(ClientState&, const std::string&, const BunchWriter&) override { return true; }
    bool pawn_blocks(ClientState&, const std::string&, const BunchWriter&) override { return true; }
    bool wagon_blocks(ClientState&, const std::string& key, uint32_t ch, const BunchWriter& blocks) override {
        sent.push_back({"wagon_blocks", key, ch, bits_of(blocks)});
        return true;
    }
    bool wagon_unreliable(ClientState&, const std::string&, uint32_t, const BunchWriter&) override { return true; }
    std::optional<double> part_stat(uint64_t item_def_id, uint32_t, uint64_t stat_id) override {
        const auto it = part_stats.find({item_def_id, stat_id});
        return it == part_stats.end() ? std::nullopt : std::optional<double>(it->second);
    }
    ClientTable& connections() override { return *table; }
    bool controller_rpc(ClientState&, const std::string&, uint32_t, const BunchWriter&) override { return true; }
    std::optional<std::string> teleport_player(const std::string&, double, double, double, std::optional<double>) override {
        return std::nullopt;
    }
    bool cancel_teleport(const std::string&) override { return false; }
    bool pawn_exports(ClientState&, const std::string&, const BunchWriter&) override { return true; }
    bool pawn_rpc(ClientState&, const std::string&, uint32_t, const BunchWriter&) override { return true; }
    uint64_t owner_info(const std::string&) override { return 0; }
    FIntrepidNetworkGUID equipment_container(const std::string&) override { return {}; }
    std::optional<aoc::items::ItemInstance> crate_on_back(const std::string&) override { return std::nullopt; }
    CrateMoved move_crate(ClientState&, const std::string&, const std::string&, CrateWay, const CrateStore&,
                          const aoc::items::ItemInstance&) override { return {}; }
    bool announce_back_change(ClientState&, const std::string&, const CrateBackChange&, const std::string&) override {
        return true;
    }
    bool vehicles_known(const std::string&) override { return true; }
    bool vehicles_known_of(const std::array<uint32_t, 4>&) override { return true; }
    aoc::net::CaravanEvent* events() override { return nullptr; }
    WagonCargoDrop::Result drop_wagon_cargo(const std::array<uint32_t, 4>&, const std::string&, const std::string&,
                                            const CrateStore&, const std::array<double, 3>&, double) override { return {}; }
    void forget_wagon_cargo(const std::string&) override {}
    void body_stood(const aoc::net::WagonBody&) override {}
    void body_moved(uint64_t, double, double, double) override {}
    void body_gone(uint64_t) override {}
};

struct NoopCollectSink final : ICaravanCollectSink {
    double effect_seconds() override { return kEffectSeconds; }
    bool controller_rpc(const std::string&, uint32_t, const BunchWriter&) override { return true; }
    bool pawn_rpc(const std::string&, uint32_t, const BunchWriter&) override { return true; }
    bool wagon_unreliable(const std::string&, uint32_t, const BunchWriter&) override { return true; }
    bool container_ready(const std::string&, uint64_t) override { return true; }
    std::vector<aoc::net::GroundCrate> ground() override { return {}; }
    void lift(uint64_t, const std::string&) override {}
    CrateStored store(const std::string&, const std::string&, const CrateStore&, const std::optional<std::string>&) override {
        return {};
    }
    aoc::protocol::emit::LootCalloutWire loot_toast(const aoc::protocol::emit::PlainItemWireState&, uint8_t) override {
        return {};
    }
};

struct NoopTurnInSink final : ICaravanTurnInSink {
    std::vector<aoc::net::TurnInNode> nodes() override { return {}; }
    uint32_t vehicles_per_node() override { return 16; }
    std::optional<std::vector<StabledVehicle>> vehicles(const std::string&) override { return std::nullopt; }
    TurnedIn turn_in(const std::array<uint32_t, 4>&, const std::string&, uint64_t) override { return {}; }
    std::optional<std::vector<StabledVehicle>> reread_vehicles(const std::array<uint32_t, 4>&) override {
        return std::nullopt;
    }
    bool callout(const std::string&, const std::string&) override { return true; }
    std::optional<FIntrepidNetworkGUID> stabled_container(const std::string&, const StabledVehicle&, uint64_t,
                                                          const std::optional<FIntrepidNetworkGUID>&, bool) override {
        return std::nullopt;
    }
};

struct Scene {
    Recorder rec;
    NoopCollectSink collect;
    NoopTurnInSink turn_in;
    CaravanService service;
    ClientTable clients;
    uint64_t next_rider_base = 0x1000000;

    Scene() : service(rec, collect, turn_in) { rec.table = &clients; }

    ClientState& join(const std::string& key, const CaravanGuid& who, const std::string& name, const CharacterPosition& at) {
        rec.players[key] = CaravanPlayer{who, name};
        const auto ref = [](uint64_t id) { return FIntrepidNetworkGUID{id, 60u, aoc::protocol::randomizer_for(id)}; };
        rec.riders[key] = CaravanRider{name, ref(next_rider_base + 2), ref(next_rider_base), ref(next_rider_base + 4),
                                       next_rider_base + 20};
        next_rider_base += 256;
        auto& cs = clients.open(key);
        cs.phase = ClientState::CONNECTED;
        cs.world_bootstrap_complete = true;
        cs.position_current = at;
        cs.char_id = GuidHex::format(who);
        return cs;
    }

    void tick_at(CaravanService::TimePoint now, double radius = kRadius, int opens_per_tick = 10) {
        service.tick(clients, radius, 0, opens_per_tick, now);
    }
};

constexpr uint64_t kMoveSpeedBaseRatingStat = 0x5429e6f2d8ff1201ULL;
constexpr uint64_t kMoveSpeedRoadRatingStat = 0x5429e6f303335172ULL;
constexpr uint64_t kMoveSpeedWaterBaseRatingStat = 0x5429e6f430ce6ca7ULL;
constexpr uint64_t kAccelerationBaseRatingStat = 0x5429e6f2d9181246ULL;
constexpr uint64_t kTurnRateBaseRatingStat = 0x5429e6f2d926126bULL;
constexpr uint64_t kBoostAbility = CaravanOpenCodec::kAbilities[5];
constexpr int64_t kNode = 0x5429e4d30d1f0045LL;
constexpr uint64_t kTradeBureauBoon = 0x5429e567943d0013ULL;

bool approx(double a, double b, double eps = 1e-3) {
    return std::fabs(a - b) <= eps;
}

struct ResetBalanceGuard {
    ResetBalanceGuard() { aoc::balance::reset(); }
    ~ResetBalanceGuard() { aoc::balance::reset(); }
};

void test_balance_config_parsing_and_bounds() {
    ResetBalanceGuard guard;

    // 1. Defaults preserve exact retail behavior.
    const BalanceConfig defaults;
    CHECK(!defaults.enabled, "default BalanceConfig is disabled");
    CHECK(!defaults.caravan_water_speed_from_offroad, "default water_speed_from_offroad is false");
    CHECK(approx(defaults.caravan_water_speed_offroad_mult, 1.25), "default water_speed_offroad_mult is 1.25 (+25%)");
    CHECK(!aoc::balance::caravan_water_speed_from_offroad(), "disabled state reports water_speed_from_offroad=false");
    CHECK(approx(aoc::balance::caravan_water_speed_offroad_mult(), 1.0), "disabled state reports water mult=1.0");

    // 2. Enabling the switch without an explicit multiplier picks up the 1.25 (+25%) default.
    std::vector<std::string> warnings;
    const auto cfg_default_mult = BalanceConfig::parse_json_text(
        R"({"enabled": true, "caravans": {"water_speed_from_offroad": true}})", &warnings);
    CHECK(warnings.empty(), "valid JSON without explicit mult parses with zero warnings");
    CHECK(cfg_default_mult.caravan_water_speed_from_offroad, "parsed water_speed_from_offroad=true");
    CHECK(approx(cfg_default_mult.caravan_water_speed_offroad_mult, 1.25), "omitted mult keeps default 1.25");

    aoc::balance::apply(cfg_default_mult);
    CHECK(aoc::balance::caravan_water_speed_from_offroad(), "applied accessor reports true");
    CHECK(approx(aoc::balance::caravan_water_speed_offroad_mult(), 1.25), "applied accessor reports 1.25");

    // 3. Custom multipliers (1.20 / 1.30) parse cleanly and honor runtime kill-switch override.
    warnings.clear();
    const auto cfg_130 = BalanceConfig::parse_json_text(
        R"({"enabled": true, "caravans": {"water_speed_from_offroad": true, "water_speed_offroad_mult": 1.30}})",
        &warnings);
    CHECK(warnings.empty(), "custom 1.30 mult parses with zero warnings");
    aoc::balance::apply(cfg_130);
    CHECK(approx(aoc::balance::caravan_water_speed_offroad_mult(), 1.30), "accessor reports custom 1.30");

    aoc::balance::set_runtime_enabled_override(false);
    CHECK(!aoc::balance::caravan_water_speed_from_offroad(), "runtime kill-switch disables workaround immediately");
    CHECK(approx(aoc::balance::caravan_water_speed_offroad_mult(), 1.0), "runtime kill-switch restores 1.0 mult");
    aoc::balance::set_runtime_enabled_override(std::nullopt);
    CHECK(aoc::balance::caravan_water_speed_from_offroad() && approx(aoc::balance::caravan_water_speed_offroad_mult(), 1.30),
          "clearing runtime override restores configured 1.30");

    // 4. Invalid types and out-of-bounds values (<= 0, < 0.25, > 5.0) emit warnings and preserve defaults.
    for (const char* bad_json : {
             R"({"enabled": true, "caravans": {"water_speed_offroad_mult": 0.0}})",
             R"({"enabled": true, "caravans": {"water_speed_offroad_mult": -1.25}})",
             R"({"enabled": true, "caravans": {"water_speed_offroad_mult": 0.10}})",
             R"({"enabled": true, "caravans": {"water_speed_offroad_mult": 9.5}})",
             R"({"enabled": true, "caravans": {"water_speed_offroad_mult": "fast"}})",
             R"({"enabled": true, "caravans": {"water_speed_from_offroad": "yes"}})",
         }) {
        warnings.clear();
        const auto parsed = BalanceConfig::parse_json_text(bad_json, &warnings);
        CHECK(!warnings.empty(), std::string("invalid config must warn: ") + bad_json);
        CHECK(!parsed.caravan_water_speed_from_offroad, "invalid bool keeps default false");
        CHECK(approx(parsed.caravan_water_speed_offroad_mult, 1.25), "invalid mult keeps safe default 1.25");
    }

    std::puts("  [ok] BalanceConfig parsing, defaults, runtime kill-switch, and bounds validation");
}

void test_basic_caravan_retail_and_workaround() {
    ResetBalanceGuard guard;

    // 1. Retail baseline (enabled=false): Basic Caravan water speed is exact 200.2 rest, 350.5 boosted.
    {
        Scene scene;
        ClientState& owner = scene.join("owner", kOwner, "Driver", {0, 0, 12504.5});
        const auto spawned = scene.service.spawn("owner", 620.0, 0.0, 12504.5);
        CHECK(spawned.ok(), "retail basic spawn succeeds");
        const auto t0 = Clock::now();
        scene.tick_at(t0);
        const auto& view = owner.caravan_views.views.at(spawned.actor.ObjectId);
        CHECK(view.delivery.opened, "retail open finished");
        CHECK(approx(view.water_speed_shown, 200.2), "retail Basic water speed == 200.2 cm/s");

        const auto interactable = CaravanOpenCodec::component_at(spawned.actor, CaravanOpenCodec::kInteractableOffset);
        CHECK(scene.service.interact(owner, "owner", interactable, CaravanRideCodec::kRideInput), "mounted retail wagon");
        CHECK(approx(scene.service.max_move_speed("owner"), 501.0), "retail Basic max_move_speed == 501.0 cm/s");

        CHECK(scene.service.ability(owner, "owner", view.channel, spawned.actor.ObjectId + 12, kBoostAbility, t0),
              "retail SpeedBoost fired");
        CHECK(approx(view.water_speed_shown, 350.5), "retail Basic boosted water speed == 350.5 cm/s");
    }

    // 2. Workaround enabled at default 1.25 (+25%):
    //    - Rest: 200.4 * 1.25 = 250.5 cm/s
    //    - Road contact: does NOT alter water speed (offroad base speed only)
    //    - Node Boon (+0.20 base_mod -> 1.20): 240 * 0.835 * 1.20 * 1.25 = 300.6 cm/s
    //    - SpeedBoost (+1.50 base_mod -> 2.50, no boon): 501.0 * 1.25 = 626.25 cm/s (and max_move_speed == 626.25)
    {
        BalanceConfig cfg;
        cfg.enabled = true;
        cfg.caravan_water_speed_from_offroad = true;
        cfg.caravan_road_speed_mult = 1.25;
        aoc::balance::apply(cfg);

        Scene scene;
        ClientState& owner = scene.join("owner", kOwner, "Driver", {0, 0, 12504.5});
        CaravanNodeBoons active_boons;
        scene.rec.node_boons_lookup = [&](double, double, double) { return active_boons; };
        bool on_road = false;
        scene.rec.road_lookup = [&](double, double, double) -> std::optional<aoc::world::CaravanRoad> {
            if (!on_road) return std::nullopt;
            return aoc::world::CaravanRoad{0x5429e792424a0059ULL, 1.0};
        };

        const auto spawned = scene.service.spawn("owner", 620.0, 0.0, 12504.5);
        CHECK(spawned.ok(), "workaround basic spawn succeeds");
        auto now = Clock::now();
        scene.tick_at(now);
        const auto& view = owner.caravan_views.views.at(spawned.actor.ObjectId);
        CHECK(view.delivery.opened, "workaround open finished");
        CHECK(approx(view.water_speed_shown, 250.5), "Basic +25% rest water speed == 250.5 cm/s");

        const auto interactable = CaravanOpenCodec::component_at(spawned.actor, CaravanOpenCodec::kInteractableOffset);
        CHECK(scene.service.interact(owner, "owner", interactable, CaravanRideCodec::kRideInput), "mounted wagon");
        CHECK(approx(scene.service.max_move_speed("owner"), 626.25),
              "Basic +25% max_move_speed cap honors boosted water speed 626.25 cm/s");

        // Road contact raises land speed, must NOT change water speed.
        on_road = true;
        now += seconds(1);
        scene.tick_at(now);
        CHECK(approx(view.water_speed_shown, 250.5), "road contact leaves water speed unchanged at 250.5 cm/s");
        on_road = false;

        // Node Boon (+0.20 Caravan_MoveSpeedBaseMod -> base_mod = 1.20): 240 * 0.835 * 1.20 * 1.25 = 300.6 cm/s.
        active_boons = {kNode, {kTradeBureauBoon}, 0.20};
        now += seconds(1);
        scene.tick_at(now);
        CHECK(approx(view.water_speed_shown, 300.6), "Node Boon +0.20 scales water speed to 300.6 cm/s");
        CHECK(approx(scene.service.max_move_speed("owner"), 240.0 * 0.835 * 2.70 * 1.25),
              "max_move_speed combines Node Boon + SpeedBoost + water mult");

        // Clear boon, trigger SpeedBoost (base_mod = 2.50 -> 501.0 * 1.25 = 626.25 cm/s), then expire.
        active_boons = {};
        now += seconds(1);
        scene.tick_at(now);
        CHECK(approx(view.water_speed_shown, 250.5), "clearing boon restores 250.5 cm/s");

        CHECK(scene.service.ability(owner, "owner", view.channel, spawned.actor.ObjectId + 12, kBoostAbility, now),
              "SpeedBoost fired");
        CHECK(approx(view.water_speed_shown, 626.25), "Basic +25% boosted water speed == 626.25 cm/s");
        now += seconds(15);
        scene.tick_at(now);
        CHECK(approx(view.water_speed_shown, 250.5), "SpeedBoost expiry restores 250.5 cm/s");
    }

    // 3. Custom multipliers: +20% (1.20) and +30% (1.30).
    for (const double mult : {1.20, 1.30}) {
        BalanceConfig cfg;
        cfg.enabled = true;
        cfg.caravan_water_speed_from_offroad = true;
        cfg.caravan_water_speed_offroad_mult = mult;
        aoc::balance::apply(cfg);

        Scene scene;
        ClientState& owner = scene.join("owner", kOwner, "Driver", {0, 0, 12504.5});
        const auto spawned = scene.service.spawn("owner", 620.0, 0.0, 12504.5);
        CHECK(spawned.ok(), "custom mult spawn succeeds");
        const auto t0 = Clock::now();
        scene.tick_at(t0);
        const auto& view = owner.caravan_views.views.at(spawned.actor.ObjectId);
        CHECK(approx(view.water_speed_shown, 200.4 * mult), "Basic rest water speed == 200.4 * mult");

        const auto interactable = CaravanOpenCodec::component_at(spawned.actor, CaravanOpenCodec::kInteractableOffset);
        CHECK(scene.service.interact(owner, "owner", interactable, CaravanRideCodec::kRideInput), "mounted wagon");
        CHECK(approx(scene.service.max_move_speed("owner"), 501.0 * mult),
              "Basic max_move_speed == 501.0 * mult");
    }

    std::puts("  [ok] Basic Caravan: retail (200.2/350.5) vs workaround (+20%/+25%/+30%, roads, Node Boons, SpeedBoost, cap)");
}

void test_upgraded_caravan_ignores_hidden_water_rating() {
    ResetBalanceGuard guard;

    auto stand_upgraded = [](Scene& scene, ClientState& owner, double water_rating, uint32_t seed) {
        constexpr uint64_t kFastWheel = 0x5429e6df36000001ULL;
        constexpr uint64_t kFastBeast = 0x5429e6df36000002ULL;
        // High-tier Mount + Wheels visible Base Rating = 326 + 271 = 597 (same as test_caravan_driving.cpp).
        scene.rec.part_stats[{kFastWheel, kMoveSpeedBaseRatingStat}] = 326.0;
        scene.rec.part_stats[{kFastBeast, kMoveSpeedBaseRatingStat}] = 271.0;
        scene.rec.part_stats[{kFastWheel, kMoveSpeedRoadRatingStat}] = 300.0;
        scene.rec.part_stats[{kFastWheel, kMoveSpeedWaterBaseRatingStat}] = water_rating;
        scene.rec.part_stats[{kFastBeast, kAccelerationBaseRatingStat}] = 250.0;
        scene.rec.part_stats[{kFastBeast, kTurnRateBaseRatingStat}] = 200.0;

        auto v = *VehicleMint::basic_caravan(
            [n = seed]() mutable { return GuidHex::format(guid_of(++n)); }, kMade, 0x62d024b45678ULL);
        v.state = StabledVehicle::kActive;
        aoc::items::ItemInstance wheel;
        wheel.id = GuidHex::format(guid_of(seed + 50));
        wheel.variant = {kFastWheel, 0};
        wheel.creation = aoc::items::ItemCreationState{2, 0.0f, kMade};
        wheel.quantity = 1;
        v.parts.push_back({static_cast<uint8_t>(CaravanSlot::Wheels), false, wheel});

        aoc::items::ItemInstance beast;
        beast.id = GuidHex::format(guid_of(seed + 51));
        beast.variant = {kFastBeast, 0};
        beast.creation = aoc::items::ItemCreationState{2, 0.0f, kMade};
        beast.quantity = 1;
        v.parts.push_back({static_cast<uint8_t>(CaravanSlot::BeastOfBurden), false, beast});

        CaravanService::Standing standing;
        standing.vehicle = v;
        standing.owner_guid = kOwner;
        standing.owner_name = "Driver";
        standing.owner_key = "owner";
        standing.x_cm = 500.0;
        standing.y_cm = 0.0;
        standing.z_cm = 12504.5;
        const auto stood = scene.service.stand(standing);
        CHECK(stood.ok(), "upgraded wagon stood: " + stood.error);
        scene.tick_at(Clock::now());
        CHECK(owner.caravan_views.views.at(stood.actor.ObjectId).delivery.opened, "upgraded open delivered");
        return stood.actor;
    };

    const double base = 1.67 * 597.0 / 697.0;
    const double offroad = 240.0 * base;                  // ~343.296 cm/s
    const double retail_water_300 = 120.0 * base + 80.0 * (2.5 * 300.0 / 400.0);  // ~321.648 cm/s
    const double workaround_water_125 = offroad * 1.25;   // ~429.121 cm/s

    // 1. Retail: uses hidden WaterBaseRating=300 -> 321.65 cm/s (slower than offroad 343.30!).
    {
        Scene scene;
        ClientState& owner = scene.join("owner", kOwner, "Driver", {0, 0, 12504.5});
        const auto actor = stand_upgraded(scene, owner, /*water_rating=*/300.0, 100);
        const auto& view = owner.caravan_views.views.at(actor.ObjectId);
        CHECK(approx(view.water_speed_shown, retail_water_300, 0.01),
              "retail upgraded water speed == ~321.65 cm/s");
        CHECK(scene.service.interact(owner, "owner", CaravanOpenCodec::component_at(actor, CaravanOpenCodec::kInteractableOffset),
                                     CaravanRideCodec::kRideInput),
              "mounted retail upgraded wagon");
        CHECK(approx(scene.service.max_move_speed("owner"), offroad * 2.5, 0.05),
              "retail upgraded max_move_speed == ~858.24 cm/s");
    }

    // 2. Workaround enabled (default 1.25): hidden WaterBaseRating (10 vs 300 vs 900) is completely ignored;
    //    water speed scales strictly from visible Mount + Wheels offroad speed * 1.25 (~429.12 rest, ~1072.80 boosted).
    BalanceConfig cfg;
    cfg.enabled = true;
    cfg.caravan_water_speed_from_offroad = true;
    aoc::balance::apply(cfg);

    for (const double hidden_water_rating : {10.0, 300.0, 900.0}) {
        Scene scene;
        ClientState& owner = scene.join("owner", kOwner, "Driver", {0, 0, 12504.5});
        const auto actor = stand_upgraded(scene, owner, hidden_water_rating, 200);
        const auto& view = owner.caravan_views.views.at(actor.ObjectId);
        CHECK(approx(view.water_speed_shown, workaround_water_125, 0.01),
              "workaround upgraded water speed ignores hidden WaterBaseRating and equals ~429.12 cm/s");
        CHECK(scene.service.interact(owner, "owner", CaravanOpenCodec::component_at(actor, CaravanOpenCodec::kInteractableOffset),
                                     CaravanRideCodec::kRideInput),
              "mounted workaround upgraded wagon");
        CHECK(approx(scene.service.max_move_speed("owner"), offroad * 2.5 * 1.25, 0.05),
              "workaround upgraded max_move_speed == ~1072.80 cm/s");
    }

    std::puts("  [ok] Upgraded Mount+Wheels: retail (~321.65) vs workaround (~429.12 rest / ~1072.80 cap), hidden water rating ignored");
}

void test_live_toggle_reconciles_open_views() {
    ResetBalanceGuard guard;

    Scene scene;
    ClientState& owner = scene.join("owner", kOwner, "Driver", {0, 0, 12504.5});
    const auto spawned = scene.service.spawn("owner", 620.0, 0.0, 12504.5);
    CHECK(spawned.ok(), "spawn succeeds");
    auto now = Clock::now();
    scene.tick_at(now);
    const auto& view = owner.caravan_views.views.at(spawned.actor.ObjectId);
    CHECK(view.delivery.opened && view.stats_key == 24 && approx(view.water_speed_shown, 200.2),
          "starts open at retail key 24, water speed 200.2");
    scene.rec.sent.clear();

    // Live-enable the workaround -> next tick sends a single public stat delta (key 25 against 24) with 250.5.
    BalanceConfig cfg;
    cfg.enabled = true;
    cfg.caravan_water_speed_from_offroad = true;
    aoc::balance::apply(cfg);
    now += seconds(1);
    scene.tick_at(now);

    const auto expected_on = bits_of(CaravanBoostCodec::public_change(
        spawned.actor,
        {{CaravanOpenCodec::kMoveSpeedWaterStat.replication_id, CaravanOpenCodec::kMoveSpeedWaterStat.record, 250.5f}},
        25, 24));
    const bool sent_on = std::any_of(scene.rec.sent.begin(), scene.rec.sent.end(), [&](const auto& s) {
        return s.client_key == "owner" && s.kind == "wagon_blocks" && s.bits == expected_on;
    });
    CHECK(sent_on, "live enable emits exact StatRepInt32EveryoneProxy item 20 delta (200.2 -> 250.5 on key 25/24)");
    CHECK(view.stats_key == 25 && approx(view.water_speed_shown, 250.5), "view tracks key 25 and 250.5");

    // Live-disable via runtime override -> next tick restores exact retail 200.2 on key 26 against 25.
    scene.rec.sent.clear();
    aoc::balance::set_runtime_enabled_override(false);
    now += seconds(1);
    scene.tick_at(now);

    const auto expected_off = bits_of(CaravanBoostCodec::public_change(
        spawned.actor,
        {{CaravanOpenCodec::kMoveSpeedWaterStat.replication_id, CaravanOpenCodec::kMoveSpeedWaterStat.record, 200.2f}},
        26, 25));
    const bool sent_off = std::any_of(scene.rec.sent.begin(), scene.rec.sent.end(), [&](const auto& s) {
        return s.client_key == "owner" && s.kind == "wagon_blocks" && s.bits == expected_off;
    });
    CHECK(sent_off, "live disable emits exact item 20 restore delta (250.5 -> 200.2 on key 26/25)");
    CHECK(view.stats_key == 26 && approx(view.water_speed_shown, 200.2), "view tracks key 26 and 200.2");

    std::puts("  [ok] live balance toggle reconciles Caravan_MoveSpeedWater on open views cleanly");
}

}  // namespace

int main() {
    std::puts("test_caravan_water_speed:");
    test_balance_config_parsing_and_bounds();
    test_basic_caravan_retail_and_workaround();
    test_upgraded_caravan_ignores_hidden_water_rating();
    test_live_toggle_reconciles_open_views();
    std::puts("test_caravan_water_speed: ALL PASSED");
    return 0;
}
