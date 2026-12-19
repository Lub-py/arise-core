#include "features/live_rates/storage/live_rates_poller.h"

#include "features/metrics/data/server_metrics.h"
#include "features/nodes/data/node_experience.h"
#include "protocol/emit/owner_info_codec.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <exception>
#include <iomanip>
#include <sstream>

#include <spdlog/spdlog.h>

namespace aoc::live_rates {

namespace {

std::string utc_now_iso() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

std::string pg_text_array(const std::vector<std::string>& items) {
    std::string out = "{";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) out.push_back(',');
        out.push_back('"');
        for (const char ch : items[i]) {
            if (ch == '"' || ch == '\\') out.push_back('\\');
            out.push_back(ch);
        }
        out.push_back('"');
    }
    out.push_back('}');
    return out;
}

}  // namespace

std::vector<Row> read_rows(storage::pg::Database& database) {
    auto session = database.session();
    const auto result = session.exec("select key, factor from world.live_rates");
    std::vector<Row> rows;
    for (int row = 0; row < result.rows(); ++row) rows.push_back({result.text(row, 0), result.real(row, 1)});
    return rows;
}

std::vector<DesignOverride> read_design_overrides(storage::pg::Database& database) {
    auto session = database.session();
    const auto result = session.exec("select catalog, record, field, op, value from world.design_overrides order by catalog, record, field");
    std::vector<DesignOverride> rows;
    for (int row = 0; row < result.rows(); ++row)
        rows.push_back({result.text(row, 0), result.text(row, 1), result.text(row, 2), result.text(row, 3), result.real(row, 4)});
    return rows;
}

void LiveRatesPoller::start() {
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void LiveRatesPoller::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void LiveRatesPoller::enable_dynamic_tuning(std::filesystem::path config_dir,
                                            std::filesystem::path override_file,
                                            std::vector<std::filesystem::path> overlay_dirs) {
    config_dir_ = std::move(config_dir);
    overlay_dirs_ = std::move(overlay_dirs);
    dynamic_enabled_ = true;
    if (!override_file.empty()) {
        set_tuning_override_path(override_file);
        aoc::balance::TuningOverrideFile saved;
        if (aoc::balance::load_tuning_override_file(override_file, saved)) {
            if (saved.balance_enabled) aoc::balance::set_runtime_enabled_override(saved.balance_enabled);
            std::optional<DynamicMode> saved_mode;
            if (saved.dynamic_mode)
                saved_mode = (*saved.dynamic_mode == "active") ? DynamicMode::Active : DynamicMode::Shadow;
            if (saved.dynamic_enabled || saved_mode) set_dynamic_runtime_override(saved.dynamic_enabled, saved_mode);
            spdlog::info("[DynamicTuning] restored GM hot override from {} (balance={}, dynamic={}, mode={})",
                         override_file.string(),
                         saved.balance_enabled ? (*saved.balance_enabled ? "on" : "off") : "config",
                         saved.dynamic_enabled ? (*saved.dynamic_enabled ? "on" : "off") : "config",
                         saved.dynamic_mode ? *saved.dynamic_mode : std::string("config"));
        }
    }
    poll_configs(/*force=*/true);
    poll_dynamic(/*force_econ=*/true);
}

void LiveRatesPoller::poll_configs(bool force) {
    if (!dynamic_enabled_) return;
    const auto check_mtime = [](const std::filesystem::path& p) -> std::optional<std::filesystem::file_time_type> {
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(p, ec);
        return ec ? std::nullopt : std::optional<std::filesystem::file_time_type>(written);
    };

    const auto resolve_file = [&](const char* filename) -> std::filesystem::path {
        std::error_code ec;
        for (auto it = overlay_dirs_.rbegin(); it != overlay_dirs_.rend(); ++it) {
            const auto candidate = *it / filename;
            if (std::filesystem::is_regular_file(candidate, ec)) return candidate;
        }
        return config_dir_ / filename;
    };

    const auto balance_path = resolve_file("balance.json");
    const auto balance_stamp = check_mtime(balance_path);
    if (force || !balance_loaded_ || balance_path != balance_loaded_path_ || balance_stamp != balance_mtime_) {
        balance_loaded_path_ = balance_path;
        balance_mtime_ = balance_stamp;
        balance_loaded_ = true;
        try {
            std::vector<std::string> warnings;
            bool missing = false;
            const auto cfg = aoc::balance::BalanceConfig::load(balance_path, &warnings, &missing);
            for (const auto& w : warnings) spdlog::warn("[Balance] config/balance.json: {}", w);
            aoc::balance::apply(cfg);
            if (missing) {
                spdlog::info("[Balance] {} missing; retail combat/caravan defaults apply", balance_path.string());
            } else {
                spdlog::info("[Balance] {} loaded (enabled={}, pve={:.2f}, pvp={:.2f}, mob={:.2f}, heal={:.2f}, "
                             "ooc_hp={:.2f}, ooc_mp={:.2f}, salve={:.2f}, driver_def={}, part_mit={}, road_mult={:.2f}, "
                             "wagon_mp_s={:.2f}, water_from_offroad={}, water_mult={:.2f})",
                             balance_path.string(), cfg.enabled, cfg.player_damage_pve, cfg.player_damage_pvp,
                             cfg.creature_damage, cfg.player_healing, cfg.ooc_health_regen, cfg.ooc_mana_regen,
                             cfg.salve_heal_mult, cfg.driver_defense_enabled, cfg.part_mitigation_enabled,
                             cfg.caravan_road_speed_mult, cfg.caravan_mana_regen_per_second,
                             cfg.caravan_water_speed_from_offroad, cfg.caravan_water_speed_offroad_mult);
            }
        } catch (const std::exception& ex) {
            spdlog::warn("[Balance] {} could not be read ({}); previous settings stay", balance_path.string(), ex.what());
        }
    }

    const auto dyn_path = resolve_file("dynamic-tuning.json");
    const auto dyn_stamp = check_mtime(dyn_path);
    if (force || !dynamic_loaded_ || dyn_path != dynamic_loaded_path_ || dyn_stamp != dynamic_mtime_) {
        dynamic_loaded_path_ = dyn_path;
        dynamic_mtime_ = dyn_stamp;
        dynamic_loaded_ = true;
        try {
            std::vector<std::string> warnings;
            bool missing = false;
            auto cfg = DynamicTuningConfig::load(dyn_path, &warnings, &missing);
            for (const auto& w : warnings) spdlog::warn("[DynamicTuning] config/dynamic-tuning.json: {}", w);
            base_dynamic_cfg_ = cfg;
            set_dynamic_config_defaults(cfg.enabled, cfg.mode);
            const auto ov = dynamic_runtime_override();
            seen_override_gen_ = ov.generation;
            if (ov.enabled) cfg.enabled = *ov.enabled;
            if (ov.mode) cfg.mode = *ov.mode;
            scaler_.configure(std::move(cfg));
            const auto& active_cfg = scaler_.config();
            if (missing) {
                spdlog::info("[DynamicTuning] {} missing; dynamic scaling disabled", dyn_path.string());
            } else {
                spdlog::info("[DynamicTuning] {} loaded (enabled={}, mode={}, fallback_n_econ={:.1f}, econ_guard={})",
                             dyn_path.string(), active_cfg.enabled,
                             active_cfg.mode == DynamicMode::Active ? "active" : "shadow",
                             active_cfg.population.fallback_n_econ, active_cfg.econ_guard.enabled);
            }
        } catch (const std::exception& ex) {
            spdlog::warn("[DynamicTuning] {} could not be read ({}); previous settings stay", dyn_path.string(), ex.what());
        }
    }
}

void LiveRatesPoller::query_n_econ() {
    const auto& pop = scaler_.config().population;
    auto session = database_.session();
    const auto result = session.exec(
        "with per_acct_day as ("
        "  select coalesce(c.account_id::text, c.id) as acct,"
        "         date_trunc('day', s.last_seen) as day,"
        "         least(sum(greatest(0.0, extract(epoch from ("
        "             least(s.last_seen, now()) - greatest(s.started_at, now() - ($1 || ' hours')::interval)"
        "         )) / 3600.0)), $2::double precision) as hrs"
        "    from player.play_sessions s"
        "    join player.characters c on c.id = s.character_id"
        "   where s.last_seen >= now() - ($1 || ' hours')::interval"
        "     and c.level >= $3"
        "   group by 1, 2"
        ")"
        // Divide by the hours the world has actually been played inside the window, not the full window: a world 4 days
        // old read as 4/7 of its players (2026-11-25: N_econ 70 at 128 online) and the curves boosted accordingly.
        "select coalesce(sum(hrs), 0.0) / greatest(least($1::double precision,"
        "           extract(epoch from now() - (select min(started_at) from player.play_sessions)) / 3600.0), 1.0) as n_econ,"
        "       count(distinct acct) as active_accounts"
        "  from per_acct_day",
        {std::to_string(pop.econ_window_hours), std::to_string(pop.max_account_hours_per_day),
         std::to_string(pop.min_level)});
    if (result.rows() > 0) {
        const double sampled_n = result.null(0, 0) ? 0.0 : result.real(0, 0);
        active_accounts_ = result.null(0, 1) ? 0 : result.integer(0, 1);
        if (active_accounts_ > 0 && sampled_n > 0.0) scaler_.set_n_econ(sampled_n);
        else scaler_.set_n_econ(pop.fallback_n_econ);
    }
}

void LiveRatesPoller::query_economy_guard() {
    const auto& g = scaler_.config().econ_guard;
    if (!g.enabled) return;
    if (g.faucet_reasons.empty() || g.sink_reasons.empty()) return;

    auto session = database_.session();
    const auto ledger = session.exec(
        "select count(*) as events,"
        "       coalesce(sum(case when holder_kind = 'character' and delta > 0 and reason = any($2::text[]) then delta else 0 end), 0)::double precision as faucets,"
        "       coalesce(sum(case when holder_kind = 'character' and delta < 0 and reason = any($3::text[]) then -delta"
        "                         when holder_kind = 'node' and delta > 0 and reason = any($3::text[]) and reason = 'marketplace_tax' then delta"
        "                         else 0 end), 0)::double precision as sinks"
        "  from economy.money_ledger"
        " where at >= now() - ($1 || ' days')::interval"
        "   and currency = $4::bigint"
        "   and ((holder_kind = 'character' and (reason = any($2::text[]) or reason = any($3::text[])))"
        "        or (holder_kind = 'node' and delta > 0 and reason = any($3::text[]) and reason = 'marketplace_tax'))",
        {std::to_string(g.window_days), pg_text_array(g.faucet_reasons), pg_text_array(g.sink_reasons),
         std::to_string(aoc::protocol::emit::OwnerInfoCodec::kCopperCurrencyDef)});

    EconomySample sample;
    sample.active_accounts = active_accounts_;
    if (ledger.rows() > 0) {
        sample.ledger_events = ledger.null(0, 0) ? 0 : ledger.integer(0, 0);
        sample.copper_faucets = ledger.null(0, 1) ? 0.0 : ledger.real(0, 1);
        sample.copper_sinks = ledger.null(0, 2) ? 0.0 : ledger.real(0, 2);
    }

    // Track rolling hub node XP rate from cumulative node.node_experience (excluding capped hubs).
    const auto node_xp = session.exec(
        "select coalesce(avg(xp), 0)::double precision from ("
        "  select xp from node.node_experience where xp < $1::bigint order by xp desc limit 3"
        ") top_hubs",
        {std::to_string(aoc::world::NodeExperience::kCap)});
    const auto now = std::chrono::steady_clock::now();
    if (node_xp.rows() > 0 && !node_xp.null(0, 0)) {
        const double current_hub_xp = node_xp.real(0, 0);
        if (prev_hub_node_xp_ && current_hub_xp > *prev_hub_node_xp_) {
            const double elapsed_hours =
                std::chrono::duration<double>(now - prev_hub_node_xp_at_).count() / 3600.0;
            if (elapsed_hours >= 1.0) {
                sample.weekly_hub_node_xp = (current_hub_xp - *prev_hub_node_xp_) * (168.0 / elapsed_hours);
                sample.has_node_xp = true;
            }
        }
        prev_hub_node_xp_ = current_hub_xp;
        prev_hub_node_xp_at_ = now;
    }

    scaler_.evaluate_economy(sample);
}

void LiveRatesPoller::poll_dynamic(bool force_econ) {
    if (!dynamic_enabled_) return;
    using namespace std::chrono;
    const auto now = steady_clock::now();
    bool override_changed = false;
    if (const auto ov = dynamic_runtime_override(); ov.generation != seen_override_gen_) {
        seen_override_gen_ = ov.generation;
        override_changed = true;
        auto effective = base_dynamic_cfg_;
        if (ov.enabled) effective.enabled = *ov.enabled;
        if (ov.mode) effective.mode = *ov.mode;
        scaler_.configure(std::move(effective));
    }
    const auto& cfg = scaler_.config();
    const uint64_t expected_gen = seen_override_gen_;

    if (!cfg.enabled) {
        if (override_changed || !disabled_cleared_) {
            if (publish_dynamic_if_generation(expected_gen, {}, scaler_.evaluate(utc_now_iso())).has_value())
                disabled_cleared_ = true;
        }
        return;
    }
    disabled_cleared_ = false;

    const bool live_due = force_econ || override_changed || !last_live_sample_.time_since_epoch().count() ||
                          (now - last_live_sample_) >= seconds(cfg.population.live_sample_seconds);
    const bool econ_due = force_econ || !last_econ_poll_.time_since_epoch().count() ||
                          (now - last_econ_poll_) >= seconds(cfg.population.econ_poll_seconds);
    const bool guard_due = cfg.econ_guard.enabled &&
                           (force_econ || !last_econ_guard_.time_since_epoch().count() ||
                            (now - last_econ_guard_) >= hours(cfg.econ_guard.eval_interval_hours));

    if (!live_due && !econ_due && !guard_due && !override_changed) return;

    if (live_due) {
        const double dt = last_live_sample_.time_since_epoch().count()
                              ? duration<double>(now - last_live_sample_).count()
                              : static_cast<double>(cfg.population.live_sample_seconds);
        last_live_sample_ = now;
        const double online = static_cast<double>(aoc::metrics::g_metrics.players_online.load(std::memory_order_relaxed));
        scaler_.sample_live_online(online, dt);
    }

    if (econ_due || guard_due) {
        try {
            if (econ_due) {
                query_n_econ();
                last_econ_poll_ = now;
            }
            if (guard_due) {
                query_economy_guard();
                last_econ_guard_ = now;
            }
        } catch (const std::exception& error) {
            if (now - last_dynamic_error_log_ >= seconds(60)) {
                last_dynamic_error_log_ = now;
                spdlog::warn("[DynamicTuning] economy/population query failed; holding last factors: {}", error.what());
            }
        }
    }

    auto snap = scaler_.evaluate(utc_now_iso());
    const auto committed = publish_dynamic_if_generation(expected_gen, dynamic_rows_of(snap), snap);
    if (!committed) return;
    const auto& changes = *committed;

    for (const auto& change : changes) {
        if (std::abs(change.to - change.from) >= std::max(0.005, change.from * 0.005)) {
            spdlog::info("[DynamicTuning] {} applied {:.3f} -> {:.3f} (N_econ={:.1f}, N_live={:.1f}, mode={})",
                         change.key, change.from, change.to, snap.n_econ, snap.n_live,
                         snap.mode == DynamicMode::Active ? "active" : "shadow");
        }
    }
    if (econ_due && snap.mode == DynamicMode::Shadow) {
        spdlog::info("[DynamicTuning] shadow sample: N_econ={:.1f}, N_live={:.1f}, copper_trim={:.3f}, node_xp_trim={:.3f}",
                     snap.n_econ, snap.n_live, snap.copper_trim, snap.node_xp_trim);
    }
}

bool LiveRatesPoller::poll_rates() {
    using namespace std::chrono;
    constexpr auto kQuietAfterError = seconds(60);
    try {
        std::vector<std::string> rejected;
        const auto changes = load(read_rows(database_), &rejected);
        for (const auto& key : rejected) spdlog::warn("[LiveRates] {} holds no usable number; it stays at 1", key);
        if (first_rates_) {
            for (size_t i = 0; i < kRates.size(); ++i)
                if (const double value = factor(static_cast<Rate>(i)); value != 1.0)
                    spdlog::info("[LiveRates] {} = {}", kRates[i].key, value);
        } else {
            for (const auto& change : changes) spdlog::info("[LiveRates] {}: {} -> {}", change.key, change.from, change.to);
        }
        first_rates_ = false;
        return true;
    } catch (const std::exception& error) {
        const auto now = steady_clock::now();
        if (now - last_rates_error_log_ >= kQuietAfterError) {
            last_rates_error_log_ = now;
            spdlog::warn("[LiveRates] cannot read world.live_rates (migration 128); the last factors stay: {}", error.what());
        }
        return false;
    }
}

bool LiveRatesPoller::read_rates_once() {
    if (poll_rates()) return true;
    spdlog::warn("[LiveRates] the first read failed: what starts now (the spawn worker's restore) runs under factor 1 for every rate");
    return false;
}

void LiveRatesPoller::run() {
    using namespace std::chrono;
    constexpr auto kQuietAfterError = seconds(60);
    auto last_overrides_error_log = steady_clock::time_point{};
    while (true) {
        poll_rates();
        poll_configs(/*force=*/false);
        poll_dynamic(/*force_econ=*/false);
        try {
            auto wanted = read_design_overrides(database_);
            if (wanted != published_) {
                published_ = wanted;
                publish_design_overrides(std::move(wanted));
            }
        } catch (const std::exception& error) {
            const auto now = steady_clock::now();
            if (now - last_overrides_error_log >= kQuietAfterError) {
                last_overrides_error_log = now;
                spdlog::warn("[LiveRates] cannot read world.design_overrides (migration 129); what is applied stays: {}", error.what());
            }
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (wake_.wait_for(lock, interval_, [this] { return stop_; })) return;
    }
}

}  // namespace aoc::live_rates
