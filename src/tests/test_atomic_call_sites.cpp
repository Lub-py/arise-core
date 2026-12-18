// GameServer needs a live database, so these checks pin the call sites of the ship, fishing and harbour writes that
// the correctness review of MR !142 found non-atomic (seven SHOULD findings, boats.inl, sport_fishing.inl,
// harbours.inl): a change that committed its inventory half and wrote the other half separately -- ignoring that
// write's failure, or "compensating" with a second write that can fail as well -- is now ONE transaction, the other
// half riding as the companion of the inventory save, and what memory holds follows the commit. The component tests
// hold the transactions themselves (test_boat_atomicity, test_harbour_sale_atomicity, test_fishing_session,
// test_equipment_service); this one holds that the server calls them. Read from the source as test_class_pass_pins
// does (AOC_REPO_ROOT). Needs no database.
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "source_pins.h"

namespace {

std::string read_source(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "test_atomic_call_sites: cannot read " << path << "\n";
        std::exit(2);
    }
    std::ostringstream contents;
    contents << input.rdbuf();
    auto source = contents.str();
    source.erase(std::remove(source.begin(), source.end(), '\r'), source.end());   // a checkout with CRLF line ends reads the same
    return source;
}

/// The source from `first` to the next `last`: one function, between the markers that open it and the next one.
std::string_view between(std::string_view source, std::string_view first, std::string_view last) {
    const auto begin = source.find(first);
    if (begin == std::string_view::npos) {
        std::cerr << "test_atomic_call_sites: marker not found: " << first << "\n";
        std::exit(2);
    }
    const auto end = source.find(last, begin);
    if (end == std::string_view::npos) {
        std::cerr << "test_atomic_call_sites: marker not found after it: " << last << "\n";
        std::exit(2);
    }
    return source.substr(begin, end - begin);
}
// The view points into `source`, so a source that is a temporary (`between(read_source(path), ...)`) is a view of freed memory once the full expression ends: it compiles, because a std::string converts to
// std::string_view, and reads freed memory (ASan: heap-use-after-free; the MSVC build crashed). Name the source first. These overloads bind to any temporary std::string before that conversion is considered.
std::string_view between(std::string&&, std::string_view, std::string_view) = delete;
std::string_view between(const std::string&&, std::string_view, std::string_view) = delete;

bool has(std::string_view where, std::string_view what) { return where.find(what) != std::string_view::npos; }

/// The text without its // comments, every run of white space as one space: a pin on a statement does not depend on how the statement is wrapped or on a comment that quotes it. None of the code pinned this way holds a // in a string.
std::string squashed(std::string_view text) { return source_pins::squash(source_pins::without_comments(text)); }

size_t count(std::string_view where, std::string_view what) {
    size_t found = 0;
    for (auto at = where.find(what); at != std::string_view::npos; at = where.find(what, at + what.size())) ++found;
    return found;
}

int failures = 0;

void pin(bool condition, const char* what) {
    if (condition) return;
    std::cerr << "test_atomic_call_sites: FAILED: " << what << "\n";
    ++failures;
}

}  // namespace

int main() {
    const std::filesystem::path root = AOC_REPO_ROOT;
    const auto boats = read_source(root / "src/net/game_server/boats.cpp");
    const auto fishing = read_source(root / "src/net/game_server/sport_fishing.cpp");
    const auto harbours = read_source(root / "src/net/game_server/harbours.cpp");
    const auto server = read_source(root / "src/net/game_server/game_server.cpp");
    const auto master = read_source(root / "src/features/caravans/net/caravan_master.cpp");
    const auto master_inl = read_source(root / "src/net/game_server/caravan_master.cpp");

    // The enchant relay supplies one goods lambda to one money transaction per attempt.
    // The two source call sites are mutually exclusive: zero cost uses an empty money change,
    // nonzero cost debits copper. Both invoke the same one EquipmentService::enchant.
    const auto enchant = between(server, "GameServer::EnchantingRelay::save(",
                                 "bool GameServer::EnchantingRelay::send_controller_rpc(");
    const auto goods = between(enchant, "const auto goods = [&] {", "};");
    pin(count(goods, "server.equipment_service().enchant(") == 1,
        "enchant: goods contains exactly one EquipmentService::enchant");
    const auto zero_cost = between(enchant, "if (cost == 0)", "else");
    const auto priced = between(enchant, "else", "aoc::net::world_state::CharacterEquipmentSync");
    pin(count(enchant, "store_with_money(") == 2 && count(zero_cost, "store_with_money(") == 1 &&
        count(priced, "store_with_money(") == 1,
        "enchant: exactly one of the zero-cost and copper transaction calls executes");
    pin(has(enchant, "std::vector<aoc::net::CharacterPersistence::MoneyChange>{}, goods)") &&
        has(enchant, "server.copper_currency(), -cost, {aoc::storage::pg::MoneyReason::Enchant}, goods)"),
        "enchant: both money branches carry the same goods into the transaction");
    pin(enchant.find("store_with_money(") > enchant.find("const auto goods = [&] {") &&
        enchant.find("CharacterEquipmentSync") > enchant.rfind("store_with_money("),
        "enchant: equipment memory follows the money and goods transaction");

    // The money ledger's tags at the shared writers (migration 131), where a test cannot drive the GameServer: a station craft's fee is a station_fee row and the
    // treasury's share a station_tax row naming the crafter, in the one store_with_money transaction; the marketplace purchase books the buyer's coin naming the
    // seller, the seller's naming the buyer and the treasury's tax naming the buyer, all in run_marketplace_write's one transaction (test_node_writes,
    // test_mail_stored_steps and test_marketplace_write run those compositions against a database and read the transfer).
    {
        const auto relay = between(server, "int64_t GameServer::StationCraftRelay::store(", "bool GameServer::StationCraftRelay::nothing_committed");
        // The fee's tier is copper, or a commodity crate pack's purse tier (Node_Currency, round 18: store_with_currency goes through this store too).
        pin(has(relay, "{currency ? currency : server.copper_currency(), delta, {aoc::storage::pg::MoneyReason::StationFee}}") &&
                has(relay, "aoc::storage::pg::MoneyReason::StationTax, aoc::storage::pg::PartyKind::Character, id") &&
                count(relay, "store_with_money(") == 1,
            "station fee: a station_fee wallet leg and a station_tax treasury leg naming the crafter, in one store_with_money");
        const auto market_plan = read_source(root / "src/features/marketplace/net/marketplace_plan.cpp");
        const auto market_write = read_source(root / "src/features/marketplace/net/marketplace_write.cpp");
        pin(has(market_plan, "aoc::storage::pg::MoneyReason::MarketplaceBuy, aoc::storage::pg::PartyKind::Character, listing.seller") &&
                has(market_write, "MoneyReason::MarketplaceSale, PartyKind::Character, job.character") &&
                has(market_write, "MoneyReason::MarketplaceTax, PartyKind::Character, job.character") &&
                count(market_write, "Transaction transaction(session);") == 1,
            "marketplace purchase: buyer, seller and treasury legs name each other, in run_marketplace_write's one transaction");
    }

    // A purchase: the copper, the hull and the new ship's row are one transaction. No row is written first and taken
    // back by a delete that can fail too (finding: boats.inl purchase).
    const auto purchase = between(boats, "void GameServer::boat_purchase(", "void GameServer::boat_launch(");
    pin(has(purchase, "aoc::storage::pg::StabledShipStore::save(session, ship)"), "purchase: the ship's row is a companion of the hull's save");
    pin(!has(purchase, "save_ship("), "purchase: no ship row is written on its own");
    pin(!has(purchase, "stabled_ship_store().remove("), "purchase: no compensating delete of the ship's row");
    pin(count(purchase, "boat_reread(cs, state);") == 2, "purchase: both failure paths read the ships and the inventory again");
    pin(count(purchase, "reread_purse(cs, client_key, state);") == 2, "purchase: both failure paths read the purse again");
    pin(has(purchase, "boat_ships_unread("), "purchase: ships that cannot be read are said so");

    // A launch: the fee, the deed and the ship's WaitingDeploy row are one transaction; the list takes the ship after
    // the commit (finding: boats.inl launch saved the row after the commit and ignored its failure).
    const auto launch = between(boats, "void GameServer::boat_launch(", "void GameServer::boat_install(");
    pin(has(launch, "aoc::storage::pg::StabledShipStore::save(session, staged)"), "launch: the ship's row is a companion of the deed's save");
    pin(!has(launch, "save_ship("), "launch: no ship row is written after the commit");
    pin(has(launch, "*ship = std::move(staged);"), "launch: the list takes the staged ship");
    pin(launch.find("*ship = std::move(staged);") > launch.find("StabledShipStore::save(session, staged)"),
        "launch: the list takes the staged ship only after the transaction");
    pin(count(launch, "boat_reread(cs, state);") == 2, "launch: both failure paths read the ships and the inventory again");
    pin(count(launch, "reread_purse(cs, client_key, state);") == 2, "launch: both failure paths read the purse again");
    pin(has(launch, "boat_ships_unread("), "launch: ships that cannot be read are said so");

    // An install: the part leaves the backpack and the ship's row takes it in one transaction (finding: boats.inl
    // install removed the part first and ignored the failure of the row's write).
    const auto install = between(boats, "void GameServer::boat_install(", "void GameServer::handle_stabled_inventories_fetch(");
    pin(has(install, "postgres_inventory().with_companion("), "install: the removal is the operation of a companion transaction");
    pin(has(install, "aoc::storage::pg::StabledShipStore::save(session, staged)"), "install: the ship's row is the companion");
    pin(!has(install, "save_ship("), "install: no ship row is written on its own");
    pin(has(install, "*ship = std::move(staged);"), "install: the list takes the staged ship");
    pin(count(install, "boat_reread(cs, state);") == 1, "install: a failed transaction reads the ships and the inventory again");
    pin(has(install, "boat_ships_unread("), "install: ships that cannot be read are said so");

    // A crate into a tank and out of it (finding: boats.inl tank transfers committed the inventory first and ignored
    // the failure of the ship's row: a lost deposit, or a withdrawal that stayed in the stored tank and could be taken
    // again).
    const auto tank = between(boats, "bool GameServer::boat_storage_event(", "void GameServer::boat_fit_as_retail(");
    pin(count(tank, "postgres_inventory().with_companion(") == 2, "tank: the deposit and the withdrawal are companion transactions");
    pin(count(tank, "aoc::storage::pg::StabledShipStore::save(session, staged)") == 2, "tank: both write the staged ship as the companion");
    pin(!has(tank, "save_ship("), "tank: no ship row is written on its own");
    pin(count(tank, "*ship = std::move(staged);") == 2, "tank: the list takes the staged ship after each commit");
    pin(count(tank, "boat_reread(cs, state);") == 2, "tank: both failure paths read the ships and the inventory again");

    // The ships that could not be read are not an empty stable that can be written over.
    const auto reading = between(boats, "GameServer::stabled_ships(ClientState& cs,", "void GameServer::save_ship(");
    pin(has(reading, "return nullptr;"), "stabled_ships: a failed read gives no list");
    pin(!has(reading, "keeps them in memory only"), "stabled_ships: a failed read is not kept as an empty writable list");
    pin(has(reading, "session.stabled_loaded = false;"), "stabled_ships: a failed read stays not read");
    // ... and the player is told so wherever a ship action needs the list (the 510 window, a deed's use).
    const auto fetch = between(boats, "void GameServer::boat_fetch(", "void GameServer::boat_purchase(");
    pin(has(fetch, "boat_ships_unread("), "window: ships that cannot be read are said so");
    const auto deed_use = between(boats, "bool GameServer::deed_used(", "bool GameServer::rowboat_used(");
    pin(has(deed_use, "boat_ships_unread("), "deed: ships that cannot be read are said so");
    pin(has(deed_use, "send_launch_node(cs, client_key, use.launch_node)"), "deed: CaravanLaunchNode is sent before the preview (ticket #534)");
    pin(deed_use.find("send_launch_node(cs, client_key, use.launch_node)") < deed_use.find("send_deploy_preview("),
        "deed: launch node is sent before the preview opens");

    // The connection's cache of the controller's CaravanLaunchNode is what was sent, on every road that sends one outside CaravanDeploy -- the boats' four, and the Caravan Master's one sink method, which both of its
    // senders (the launch, and the reset that brings the node to the vehicles left) ask for: CaravanDeploy::use skips its own send when the cache equals the node it
    // needs, so a send the cache does not know of makes a caravan placed after a cancelled preview refuse "Too far from deploy radius!". All five go through GameServer::send_launch_node, which writes the cache
    // only after a send that went out; pinned once there, and each road pinned to call it. Squashed, so a wrapped statement reads the same;
    // `\n}` ends a function at the column-0 brace, which a CRLF checkout has as well once source_pins drops the carriage return.
    pin(has(master_inl, "bool GameServer::send_launch_node(ClientState& cs, const std::string& key, uint64_t node) {"), "send_launch_node: the one sender of the controller's launch node, in caravan_master.inl");
    if (has(master_inl, "bool GameServer::send_launch_node(ClientState& cs, const std::string& key, uint64_t node) {")) {
        const auto sending = squashed(between(master_inl, "bool GameServer::send_launch_node(", "\n}"));
        pin(has(sending, "kControllerChannel, aoc::protocol::emit::StabledVehicleCodec::launch_node_block(node))) return false; cs.caravan_views.launch_node = node; return true;"),
            "send_launch_node: the block goes on the controller's channel, the cache is the node once it went out, and is left alone when it did not");
    }
    const auto launching = squashed(between(boats, "void GameServer::boat_launch(", "\n}"));
    pin(has(launching, "if (!send_launch_node(cs, client_key, harbor->node_id))"), "launch: the harbour's node goes through send_launch_node");
    const auto deed = squashed(deed_use);
    pin(has(deed, "if (!send_launch_node(cs, client_key, use.launch_node))"), "deed: the ship's home node (deed_use's launch_node) goes through send_launch_node");
    const auto rowboat = squashed(between(boats, "void GameServer::rowboat_deploy(", "\n}"));
    pin(has(rowboat, "send_launch_node(cs, client_key, 0);"), "rowboat: node 0 goes through send_launch_node");
    const auto rowboat_preview = squashed(between(boats, "bool GameServer::rowboat_used(", "\n}"));
    pin(has(rowboat_preview, "if (cs.caravan_views.launch_node != 0) send_launch_node(cs, client_key, 0); send_deploy_preview("),
        "rowboat preview: a node left on the controller is cleared through send_launch_node before the preview (#1814)");
    pin(count(squashed(boats), "send_launch_node(") == 4 && !has(squashed(boats), "launch_node_block(") && !has(squashed(boats), "caravan_views.launch_node ="),
        "boats.cpp sends the controller's launch node on four roads, all through send_launch_node: a fifth, or a block or a cache write of its own, is a road these pins do not cover");
    pin(count(squashed(master), "sink_.launch_node(client_key, ") == 2 && !has(squashed(master), "controller_block(") && !has(squashed(master), "launch_node_block("),
        "master: both senders of the controller's CaravanLaunchNode (the launch's and the reset's) ask the sink for the node, and neither builds or sends a block of its own");
    pin(has(master_inl, "bool GameServer::caravan_master_launch_node("), "master: the sink's launch_node is the .inl's caravan_master_launch_node");
    if (has(master_inl, "bool GameServer::caravan_master_launch_node(")) {
        const auto sink_method = squashed(between(master_inl, "bool GameServer::caravan_master_launch_node(", "\n}"));
        pin(has(sink_method, "return cs && send_launch_node(*cs, key, node);"), "master: the sink's launch_node is send_launch_node to the connection");
    }
    pin(count(squashed(master_inl), "StabledVehicleCodec::launch_node_block(") == 1 && count(squashed(master_inl), "caravan_views.launch_node =") == 1,
        "caravan_master.inl builds the controller's launch node and writes its cache in one function, send_launch_node: a second is a road whose cache write these pins do not cover");

    // AFK fishing: one lure off the worn stack, and the rod's wear, each in one save (findings: sport_fishing.inl
    // removed the whole stack and restored the rest in a second save; removed the rod and restored it worn).
    const auto lure = between(fishing, "bool GameServer::sport_take_lure(", "void GameServer::sport_tell_lure(");
    pin(has(lure, "equipment_service().take_equipped("), "lure: one off the worn stack in one save");
    pin(!has(lure, "remove_item("), "lure: the stack is not removed whole");
    pin(!has(lure, "place_equipped("), "lure: the rest is not placed back in a second save");
    const auto lure_recover = between(fishing, "void GameServer::sport_recover_lure(", "\n}");
    pin(has(lure_recover, "equipment_service().restore_equipped("), "lure recovery: one back in one save");
    pin(!has(lure_recover, "remove_item(") && !has(lure_recover, "place_equipped("),
        "lure recovery: no two-step remove/place dance");
    pin(has(lure_recover, "postgres_inventory().resync(state.identity.id);"),
        "lure recovery: a failed save reads the inventory cache again");
    const auto rod = between(fishing, "std::string GameServer::sport_wear_rod(", "\n}");
    pin(has(rod, "equipment_service().wear_equipped("), "rod: the wear is one save");
    pin(has(rod, "static_cast<float>(loss), s.rod_instance)"), "rod: the wear names the instance this cast holds");
    pin(!has(rod, "remove_item("), "rod: the rod is not removed");
    pin(!has(rod, "place_equipped("), "rod: the rod is not restored worn in a second save");
    // A save that ended with an exception may have landed (the connection died around the COMMIT): the cache is read again,
    // or the next save writes the stale stack or rod back (finding: the lure came back, the sale was paid twice).
    pin(has(lure, "postgres_inventory().resync(state.identity.id);"), "lure: a failed save reads the inventory cache again");
    pin(has(rod, "postgres_inventory().resync(state.identity.id);"), "rod: a failed save reads the inventory cache again");
    const auto vendor = between(fishing, "bool GameServer::sport_fishing_vendor_transaction(", "\n}");
    pin(has(vendor, "postgres_inventory().resync(id);"), "vendor sale: a failed transaction reads the inventory cache again");
    pin(has(vendor, "reread_purse(cs, client_key, state);"), "vendor sale: a failed transaction reads the purse again");
    pin(has(vendor, "cs.equipment_restore_sent = false;"), "vendor sale: a failed transaction sends the containers again");

    // A ship that does not rise is taken down as a ship (its row back to Stabled), not just its actors closed, and a
    // half-sent open is closed; a recovered ship starts its replication counters again (review findings).
    const auto raise = between(boats, "void GameServer::raise_boat(", "void GameServer::open_boat_attachments(");
    pin(count(raise, "finish_boat(") == 3, "raise: all three failures take the ship down");
    pin(!has(raise, "close_boat_actors("), "raise: no failure leaves the ship's row Active");
    const auto opening = between(boats, "std::optional<aoc::net::BoatActor> GameServer::send_boat_open(", "\n}");
    pin(has(opening, "if (i > 0) send_channel_close("), "open: pieces already sent do not leave the channel half open");
    const auto recovery = between(boats, "void GameServer::boat_recover_placed(", "\n}");
    pin(has(recovery, "boat.forget_actors();"), "recovery: the new ship actor starts its replication counters again");

    // The crate sale (crate_sales.inl): the crate off the back, the payout and the node's turn-in count are one transaction in every tier. The items
    // tiers (a guild crate's Seal of Valor, a harbour's Verdant Flux) give the crate up in the craft that pays for it (finding of MR !142:
    // harbours.inl removed the crate first, and put it back with a write that can fail too); the purse tiers carry the count as the companion.
    const auto sales = read_source(root / "src/net/game_server/crate_sales.inl") + "\n" + read_source(root / "src/net/game_server/crate_sales.cpp");
    const auto commit = between(sales, "Committed GameServer::commit_crate_sale(", "return Committed{aoc::commodity_crates::ICrateSaleSink::Paid{");
    pin(commit.size() > 3000, "sale: the function was found whole");
    const auto items = between(commit, "const auto split = payout->split(paid);", "} catch (const std::exception& ex) {");
    pin(has(items, "fdatetime_now_ticks(), {crate.id})"), "sale: the crate is given up in the craft that pays for it");
    pin(has(items, "postgres_inventory().with_companion(count,"), "sale: the turn-in count is the craft's companion");
    pin(has(commit, "aoc::storage::pg::CommodityTurnInStore::add(session, vendor.node, today, crate.variant.item_id)"),
        "sale: the turn-in count is CommodityTurnInStore::add");
    pin(!has(items, "remove_item(") && !has(commit, "place_equipped("), "sale: the crate is not removed before the payout, and no write puts it back");
    pin(has(commit, "store_taxed_income(client_key, id, player.name, aoc::guilds::kSourceCrate, aoc::guilds::kKindTaxCrate, net,\n"
                    "                                                   aoc::storage::pg::MoneyReason::CrateSale,\n"
                    "                                                   [&] { remove_crate(after); }, count)"),
        "sale: a copper payout stores the crate's removal, the tax and the count together");
    pin(has(commit, "stored_.store_with_money(postgres_inventory(), id, {{payout->currency, net, {aoc::storage::pg::MoneyReason::CrateSale}}}, [&] { remove_crate(after); }, count)"),
        "sale: a currency payout stores the crate's removal and the count together");
    pin(has(commit, "commodity_crates().turn_in_crate_id(crate.variant.item_id, aoc::net::ConstructionDelivery::kCrateType)") && !has(commit, "crate_type_of_item"),
        "sale: the Destinies' TurnInCrate type is the catalog's CrateId (a construction crate: kCrateType), never a table of item ids in the code");
    pin(has(commit, "commodity_turn_ins_.reset();"), "sale: a failed transaction reads the node counts again");
    pin(has(commit, "!aoc::net::CharacterPersistence::nothing_committed(ex)"), "sale: a store in doubt is read again whatever its tier");
    const auto pack = between(harbours, "void GameServer::settle_harbour_craft(", "\n}");
    pin(has(pack, "!aoc::net::CharacterPersistence::nothing_committed(ex)") && has(pack, "postgres_inventory().resync(id);") &&
            has(pack, "cs.equipment_restore_sent = false;"),
        "harbour pack: a store in doubt is read again, and the containers go out again");
    const auto sale_failure = between(commit, "postgres_inventory().resync(id);", "const std::string what");
    pin(has(sale_failure, "cs->equipment_restore_sent = false;"), "sale: a failed transaction sends the containers again");

    // The routing (crate_sales.inl): a node's commodity vendor is answered before the starter NPC handler, on a vendor open here and within the ICD's reach, and its
    // input 0 opens the crate sale at the plot's node, input 1 the store; every harbour and trader sale goes through CrateSale as well.
    const auto trading = read_source(root / "src/net/game_server/trading.cpp");
    const auto interact = between(trading, "void GameServer::handle_interact(", "/// A 78 on a trader's InteractableComponent");
    pin(count(interact, "handle_commodity_vendor_interact(") == 1 &&
            interact.find("handle_commodity_vendor_interact(") < interact.find("handle_starter_npc_interact("),
        "routing: the commodity vendor is answered before the starter NPC handler");
    const auto vendor_interact = between(sales, "bool GameServer::handle_commodity_vendor_interact(", "return true;\n}");
    pin(has(vendor_interact, "npc_observed(cs, plot->actor.ObjectId)") && has(vendor_interact, "entry->icd->reach_cm()"),
        "routing: a vendor open here, from within its ICD's reach");
    pin(has(sales, "crate_sales_.open(client_key, aoc::commodity_crates::SaleVendor{words, static_cast<uint64_t>(plot->node)") &&
            has(sales, "open_node_vendor(cs, client_key, who, plot->actor.ObjectId"),
        "routing: input 0 sells at the plot's node, input 1 opens the store");
    pin(has(harbours, "crate_sales_.open(client_key, aoc::commodity_crates::SaleVendor{vendor_words(npc), here->node") &&
            !has(harbours, "sell_harbour_crate("),
        "routing: a harbour vendor sells through CrateSale");
    // The rules the relay hands to crate_sale.h (sale_refusal, sale_window, crate_facts) are crate_sale.cpp's: the harbour tier's is read there, in both.
    const auto sale_rules = read_source(root / "src/features/commodity_crates/net/crate_sale.cpp");
    pin(count(sale_rules, "pays_harbour_trade(catalog, *buys)") == 2 && has(sale_rules, "pays_harbour_trade(catalog, *buys) && !reads.harbour_trade_open") &&
            has(sales, "reads.harbour_trade_open = server.harbour_settings().crate_trade.enabled;") &&
            has(sales, "spec.harbour_nodes ? server.harbour_sell_window_nodes() : server.sell_window_nodes()"),
        "routing: the harbour crate trade's switch and sell window follow the Verdant Flux tier, wherever the vendor stands");
    pin(has(trading, "crate_sales_.open(client_key, aoc::commodity_crates::SaleVendor{\"the \" + outpost->display_name + \" trader\""),
        "routing: the starter trader sells through CrateSale");
    // The sale's rules are one text, crate_sale.h's (docs/trading.md "Selling at a node's commodity vendors"): the relay hands sale_refusal what it reads and sale_window the
    // trader's VendorDef, and price_crate asks crate_facts what the equation is told of a crate. test_starter_crate_node_sale runs those functions as the server does; this
    // keeps the server calling them, with no copy of a rule left in the relay or in price_crate for the test to miss.
    const auto relay_refuses = between(sales, "std::optional<GameServer::CrateSaleRelay::Refusal> GameServer::CrateSaleRelay::refuses(", "std::optional<aoc::commodity_crates::CratePrice> GameServer::CrateSaleRelay::price(");
    pin(has(relay_refuses, "aoc::commodity_crates::sale_refusal(server.commodity_crates(), vendor, crate, reads)") &&
            !has(relay_refuses, "CommodityCrateCatalog::takes(") && !has(relay_refuses, "->harbour_trade") && !has(relay_refuses, "is not tagged"),
        "sale rules: the relay's refusal is crate_sale.h's sale_refusal, with no second copy of what a vendor takes");
    const auto relay_window = between(sales, "GameServer::CrateSaleRelay::Window GameServer::CrateSaleRelay::window(", "std::optional<double> GameServer::CrateSaleRelay::distance(");
    pin(has(relay_window, "aoc::commodity_crates::sale_window(server.commodity_crates(), vendor, server.trade_catalog().vendor().interaction_def,") &&
            has(relay_window, "spec.harbour_nodes ? server.harbour_sell_window_nodes() : server.sell_window_nodes()") &&
            !has(relay_window, "vendor_for_icd(") && !has(relay_window, "buys->vendor_def"),
        "sale rules: the relay's window is crate_sale.h's sale_window, with no second copy of which VendorDef a vendor names");
    const auto price_fn = between(trading, "std::optional<GameServer::CrateQuote> GameServer::price_crate(", "/// A starter crate sold at `at`: price_crate at the outpost's node.");
    pin(has(price_fn, "aoc::commodity_crates::crate_facts(crate, *tags)") && !has(price_fn, "facts.origin_node =") && !has(price_fn, "facts.quality ="),
        "sale rules: price_crate tells the equation what crate_facts makes of the crate, never a copy of it");
    // What the player is told of a commit the store refused is crate_sale.h's payout_refusal_callout (test_store_refusal maps each of EquipmentService's wordings): the relay hands it the store's
    // words and has neither the callout texts nor a reading of those words of its own.
    const auto refused = between(commit, "const std::string what = ex.what();", "nothing was stored: {}");
    pin(has(refused, "aoc::commodity_crates::payout_refusal_callout(what)") && !has(commit, "Your bags have no room for the payout.") && !has(refused, "The vendor could not take the crate.") &&
            !has(refused, ".find(\"room\")") && !has(refused, "resource bag") && !has(refused, "Backpack full") &&
            has(sale_rules, "const char* payout_refusal_callout(const std::string& what)") && has(sale_rules, "\"Your bags have no room for the payout.\""),
        "sale rules: the callout of a commit the store refused is payout_refusal_callout's, with no mapping of the store's words in the relay");
    // The two rules the sale's test would otherwise have to copy: GameServer::home_sale_refused (two callers, so it stays) hands the switch to crate_sale.h's home_sale_refused,
    // and the starter trader's sell window VendorDef is crate_sale.h's sell_window_vendor_def, asked by the relay's window (its only caller; the member is gone).
    const auto home_rule = between(trading, "bool GameServer::home_sale_refused(", "\n}");
    pin(has(home_rule, "return aoc::commodity_crates::home_sale_refused(crate, node, trade_settings().allow_home_sale);") && !has(home_rule, "node_purchased_from") &&
            !has(home_rule, "crate.crate"),
        "sale rules: GameServer::home_sale_refused hands crate_sale.h's home_sale_refused the switch, with no second copy of the test");
    pin(has(relay_window, "aoc::commodity_crates::sell_window_vendor_def(server.trade_settings(), server.trade_catalog().vendor().vendor_def, *outpost)") &&
            !has(trading, "uint64_t sell_window_vendor_def(") && !has(trading, "sell_window_vendor_def_id()") && !has(trading, "sell_window_vendor_def == \"node\""),
        "sale rules: the starter trader's sell window VendorDef is crate_sale.h's sell_window_vendor_def, with no second copy of config/trade.json's choice");

    // The Construction Crate Vendor (docs/trading.md "The Construction Crate Vendor"): the vendor sell chain, one stored step with no turn-in counter, and the
    // plot and harbour routes into the same CrateSale (the refusal "Construction crates are not bought here yet." is gone).
    const auto sale_price = between(sales, "std::optional<aoc::commodity_crates::CratePrice> GameServer::CrateSaleRelay::price(", "GameServer::CrateSaleRelay::Window GameServer::CrateSaleRelay::window(");
    pin(has(sale_price, "price_chain_crate(*chain, crate.variant.item_id, why)") && sale_price.find("price_chain_crate(") < sale_price.find("server.price_crate("),
        "construction sale: a vendor sell chain prices before the commodity equation, from the item alone (no quality, origin or turn-in)");
    pin(has(commit, "const bool counted = price.counts_as_turn_in();") && has(commit, "if (counted) aoc::storage::pg::CommodityTurnInStore::add(") &&
            has(commit, "auto* turn_ins = counted ? commodity_turn_ins() : nullptr;"),
        "construction sale: the node's turn-in counter is written for a commodity sale only, in the same companion otherwise");
    pin(has(sales, "return buys && buys->chain ? buys->sell_fail_message : \"You carry no crate to sell.\";") &&
            has(sale_rules, "buys->chain ? buys->sell_fail_message : \"The vendor does not buy this crate.\""),
        "construction sale: nothing sellable on the back says the ICD's FailMessage");
    pin(!has(harbours, "Construction crates are not bought here yet.") && count(harbours, "open_construction_crate_sale(client_key, ") == 2 &&
            has(harbours, "void GameServer::open_construction_crate_sale("),
        "construction sale: both harbour inputs open the crate sale");
    // The Guild Commodity Vendor takes guild members only: the sale (asked at the 193 and again at the 685), the store input and every purchase from a store, all from the
    // guilds' registry (in_guild), never from anything the client sent.
    const auto guilds = read_source(root / "src/net/game_server/guild.inl");
    pin(has(guilds, "bool in_guild(const std::string& character_id) const { return guild_registry_.guild_of(character_id) != nullptr; }"),
        "guild vendor: membership is the registry's");
    pin(has(sales, "if (!buys || !buys->members_only || server.in_guild(player.id)) return std::nullopt;") &&
            has(sales, "return Refusal{buys->sell_fail_message, player.name + \" is in no guild\"};"),
        "guild vendor: a non-member's sale is refused with the ICD's FailMessage");
    pin(has(vendor_interact, "!sells && vendor->members_only && !(state && in_guild(state->identity.id))") &&
            has(vendor_interact, "refuse_sale(cs, client_key, who, vendor->store_fail_message,") &&
            vendor_interact.find("vendor->members_only") < vendor_interact.find("count_destiny_interact("),
        "guild vendor: a non-member's store is refused with the ICD's FailMessage, before anything is counted or opened");
    const auto vendors_src = read_source(root / "src/net/game_server/vendors.cpp");
    const auto open_store = between(vendors_src, "std::optional<GameServer::StoreVendor> GameServer::vendor_of_open_store(", "/// 684 `ServerHandleVendorPurchase` naming a vendor's VendorDef");
    pin(has(open_store, "commodity_crates().store_refusal(vd.id, state && in_guild(state->identity.id))") &&
            open_store.find("store_refusal(") < open_store.find("distance_to_trader("),
        "guild vendor: every purchase and sale to a store asks membership again, in the one function they all pass");
    pin(has(open_store, "apply_buyer_standing(vendor->place, state->identity.id)"),
        "a purchase at a plot or node vendor's store asks the buyer's rank and citizenship again");
    const auto stamp = between(vendors_src, "void GameServer::apply_buyer_standing(", "\n}");
    pin(has(stamp, "stored_.node_roles(character_id)") &&
            has(stamp, "aoc::world::apply_buyer(place, roles.mayor, roles.citizen,") &&
            has(stamp, "node_reputations_.rank(character_id, static_cast<int64_t>(place.node))"),
        "apply_buyer_standing fills current mayor, citizenship and rank through the shared buyer rule");
    // AOC_CITIZEN_VENDOR=off: the citizen store opens on no path. Every store open -- F at a plot or catalog vendor, the Citizenship
    // Manager's 727 and dialogue (open_node_vendor), an item giver -- sends its 205 from the one open_vendor_store, which asks the switch
    // before it sends; the starter trader's 205 (trading.inl) names its own fixed VendorDef.
    const auto store_send = between(vendors_src, "const std::string& words, const std::string& vendor_id, uint64_t vendor_def) {",
                                    "/// The Citizenship Manager's store");
    pin(has(store_send, "if (vendor_def == kCitizenVendorDef && !citizen_vendor_on()) {") &&
            store_send.find("citizen_vendor_on()") < store_send.find("send_controller_rpc(") &&
            count(vendors_src, "emit::VendorCodec::kClientOpenVendor") == 1,
        "AOC_CITIZEN_VENDOR=off: the one function every store open passes refuses the citizen store before its 205 is sent");
    const auto citizenship_src = read_source(root / "src/net/game_server/citizenship.cpp");
    const auto open_727 = between(citizenship_src, "void GameServer::handle_server_open_vendor(", "open_node_vendor(cs, key, who, manager.actor");
    pin(has(open_727, "members_only_store(open->vendor_def)") && has(open_727, "aoc::anticheat::Kind::sale") &&
            open_727.find("members_only_store(") < open_727.find("citizenship_manager"),
        "guild vendor: a forged 727 naming its store is refused and reported before anything opens");
    pin(!has(read_source(root / "src/net/game_server/monster_population.cpp"), "commodity_vendor_opens_for"),
        "guild vendor: the prompt is not made per viewer by the population tick (it is a plot NPC)");
    // A plot crate vendor's IC is made from its ICD whatever the dressing gave it: a greeting vendor (Market, Citizen, Settlement, Guild) was dressed with the talk-only IC of its
    // dialogue, which has no Sell Crate and no store, and a branch that waited for an empty IC never ran for it, so no crate sold at any node. The dialogue input comes with `opens`.
    const auto dressing = read_source(root / "src/net/game_server/starter_npcs.cpp");
    const auto crate_branch = between(dressing, "// A crate vendor", "return placement;");
    pin(has(crate_branch, "commodity_crates().vendor_for_icd(npc->icd->id)") &&
            has(crate_branch, "aoc::commodity_crates::crate_vendor_icd(*npc->icd, *crate_vendor, opens)") &&
            !has(crate_branch, "!placement.interactable"),
        "crate sale: a plot crate vendor's IC is made from its ICD's inputs, the dialogue's with the greeting, whatever the dressing gave it");
    // Merging develop's crate vendor into the starting-area round 3 (24a3ff983) kept develop's vendor_interactable call with the pop
    // instance, asset and exact location, which this line's vendor_interactable no longer takes: aoc_server did not build. As the plot
    // vendor and the Requisition Agent beside it, the IC is its ICD's alone and dress_starter_npc fills the InteractInfo's pop ids.
    const auto crate_ic = between(dressing, "commodity_crates().vendor_for_icd(npc->icd->id)", "// The Sportfishing Vendor (a plot's too)");
    pin(has(crate_ic, "placement.interactable = aoc::world::vendor_interactable(icd, vendor_ic_maps());") &&
            has(crate_ic, "placement.interact_info.exact_location_spawn = true;"),
        "construction sale: the plot crate vendor's IC is vendor_interactable(icd, maps) and its InteractInfo says ExactLocation");

    // A plot's Sportfishing Vendor (the harbour's ICD, fish-crate sale at zone 0, lure store at zone 1, no Talk): stamped with the harbour's IC, and its 78 handled before the
    // starter NPCs' (which would answer a dialogue it does not have), after the commodity vendors'.
    const auto sport_branch = between(dressing, "plot_sportfishing_vendor(vendor_catalog(), *harbour_icd)", "return placement;");
    pin(has(sport_branch, "aoc::world::harbour_interactable(*harbour_icd, vendor_ic_maps()") &&
            has(sport_branch, "placement.interact_info.exact_location_spawn = true;"),
        "sportfishing vendor: a plot Sportfishing Vendor's IC is the harbour ICD's (its two inputs, no Talk)");
    pin(count(interact, "handle_plot_sportfishing_interact(") == 1 &&
            interact.find("handle_commodity_vendor_interact(") < interact.find("handle_plot_sportfishing_interact(") &&
            interact.find("handle_plot_sportfishing_interact(") < interact.find("handle_starter_npc_interact("),
        "sportfishing vendor: its 78 is handled once, after the commodity vendors' and before the starter NPCs'");
    const auto sport_interact = between(vendors_src, "bool GameServer::handle_plot_sportfishing_interact(", "/// 205 `ClientOpenVendor`");
    pin(has(sport_interact, "sport_fishing_open_crate_sale(") && has(sport_interact, "open_vendor_store(") && !has(sport_interact, "open_dialogue") && !has(sport_interact, "talk"),
        "sportfishing vendor: zone 0 opens the fish-crate sale, zone 1 the lure store, and nothing opens a conversation");

    // ---- the fresh review of MR !142 (head cd00488b7): the superfluous and regression axes, minor and should findings ----
    // A shut window forgets its harbour: a purchase, a launch and an install ride on an open window, and the 438 that closes it left the
    // node behind for a hand-crafted 695 to use from anywhere.
    const auto closing = between(boats, "if (field == kServerCloseCaravansary) {", "if (!settings.enabled) {");
    pin(has(closing, "cs.boats.window_node = 0;"), "438: the closed window forgets its harbour");

    // The boat's ability component is read with the helpers every component handler shares, and the field indices are the net function
    // table's (kServerTriggerAbility, kRequestHitVerification), not literals of its own.
    const auto component = between(boats, "bool GameServer::handle_boat_component_rpc(", "\n}");
    pin(has(component, "aoc::net::rpc::read_component_call(") && has(component, "aoc::net::rpc::read_triggered_ability("),
        "component RPC: the shared header and record readers");
    pin(has(component, "kServerTriggerAbility") && has(component, "kRequestHitVerification"),
        "component RPC: the field indices are the net function table's");
    pin(!has(component, "kTrigger = 28") && !has(component, "kHitVerification = 22") && !has(component, "ue5::read_bits"),
        "component RPC: no literal index and no hand-parsed header");

    // One helper for each fact: a ship's guid text, the durability call, the preview's five minutes.
    pin(!has(boats, "boat_guid_hex(") && has(boats, "aoc::protocol::emit::GuidHex::format(request->guid)"),
        "boats: a ship's guid text is GuidHex's");
    pin(!has(boats, "ItemDurabilityCodec::update("), "boats: one name for the durability call");
    const auto expiry = between(boats, "if (cs.boats.pending_deploy && !cs.boats.pending_cast &&", "if (!cs.active_boat) return;");
    pin(has(expiry, "aoc::world::boats::kPreviewLifetime") && has(expiry, "PreviewEvent::Expired"),
        "settle: an unplaced preview's expiry is the state machine's, on its one clock");
    pin(!has(expiry, "std::chrono::minutes(5)"), "settle: no second five-minute literal");

    // The rarity floors and names are written once (items/item_rarity.h).
    pin(has(fishing, "aoc::items::rarity_tier_of_quality(quality)") && !has(fishing, "kFloors"),
        "lure link: the shared rarity table");
    pin(has(harbours, "aoc::items::kRarityQualityFloors[r]") && !has(harbours, "kRarityQuality{"),
        "harbour commands: the shared rarity table");
    const auto enchanting_catalog = read_source(root / "src/features/enchanting/data/enchanting_catalog.cpp");
    pin(has(enchanting_catalog, "aoc::items::kRarityNames[i]") && !has(enchanting_catalog, "\"Uncommon\""),
        "enchanting catalog: the shared rarity names");

    // A probe of a member that always exists is a compile error waiting to be a silent no-op: gone.
    const auto stabled = read_source(root / "src/world/boats/stabled_vehicles.h");
    pin(!has(fishing, "requires {") && !has(fishing, "requires(const"), "sport_fishing.inl: no requires-probe of a member that always exists");
    pin(!has(stabled, "requires {") && !has(stabled, "requires(const"), "stabled_vehicles.h: no requires-probe of a member that always exists");

    // A placement (735): the deed leaves the bags and the ship goes Active in ONE transaction, the row the companion of the removal
    // (the fresh review's minor 5: they were two writes and the first one's failure was ignored, so a ship could be Active with its
    // deed still in the bags).
    const auto placing = between(boats, "void GameServer::boat_place(", "\n}");
    pin(has(placing, "postgres_inventory().with_companion("), "place: the deed's removal is the operation of a companion transaction");
    pin(has(placing, "aoc::storage::pg::StabledShipStore::save(session, staged)"), "place: the ship's Active row is the companion");
    pin(!has(placing, "boat_take_item(") && !has(placing, "save_ship("), "place: no deed is taken and no row is saved on its own");
    pin(has(placing, "*ship = std::move(staged);"), "place: the list takes the staged ship");
    pin(placing.find("*ship = std::move(staged);") > placing.find("StabledShipStore::save(session, staged)"),
        "place: the list takes the staged ship only after the transaction");
    pin(has(placing, "cs.active_boat.reset();") && has(placing, "boat_reread(cs, state);"),
        "place: a failed transaction forgets the boat it began and reads the ships and the inventory again");

    // Anti-cheat wave 2 (docs/anticheat.md, the duplication entries): a grant and the row that records it are ONE transaction, the row the
    // companion of the inventory save, and what memory holds follows the commit. A swallowed write after a committed grant duplicated the
    // reward on a restart (processing claim and cancel, commission, story quest paid as it completes, loot pile).
    {
        const auto jobs = read_source(root / "src/net/game_server/processing_jobs.cpp");
        const auto claim = between(jobs, "void GameServer::claim_processing_job(", "\n}");
        pin(has(claim, "postgres_inventory().with_companion(") && has(claim, "StationProcessingJobStore::remove(session, id, craft_id)") &&
                claim.find("StationProcessingJobStore::remove(") < claim.find("equipment_service().craft_items("),
            "claim: the job's row is deleted as the companion of the grant");
        pin(!has(claim, "forget_processing_job"), "claim: no swallowed delete after the grant");
        pin(claim.find("(void)queue.claim(") > claim.find("equipment_service().craft_items("), "claim: the queue follows the commit");
        const auto cancel = between(jobs, "void GameServer::cancel_processing_job(", "\n}");
        pin(has(cancel, "postgres_inventory().with_companion(") && has(cancel, "StationProcessingJobStore::remove(session, id, job.craft_id)") &&
                has(cancel, "processing_job_store().remove(id, job.craft_id)"),
            "cancel: the refund carries the row delete; with no refund the delete alone is checked");
        pin(!has(cancel, "forget_processing_job") && cancel.find("(void)queue.cancel(") > cancel.find("processing_job_store().remove("),
            "cancel: no swallowed delete, and the queue follows it");
        pin(!has(jobs, "void forget_processing_job("), "processing_jobs.inl: the swallowing delete is gone");
        // A town or plot bench's cancel (features/crafting/net/processing_jobs.cpp cancel_job) reads the starting places' switch,
        // each time, through GameServer's relay; and every 842 naming a plot station still goes to ProcessingJobs, whatever its
        // RequestType (the cancel was refused there in silence, live 2026-10-25 13:55:34).
        const auto plot_relay = read_source(root / "src/net/game_server/game_server.h");
        const auto plot_sink = between(plot_relay, "struct StationCraftRelay final : aoc::net::IProcessingJobsSink {", "StationCraftRelay station_craft_relay_{*this};");
        pin(has(plot_sink, "bool cancel_gives_back() override { return server.crafting_settings().processing_cancel_refund == \"materials\"; }"),
            "plot cancel: the relay answers cancel_gives_back from config/crafting.json's processing_cancel_refund");
        const auto request_842 = between(server, "field == aoc::protocol::emit::CraftStateCodec::kServerSendProcessingStationRequest) {",
                                         "handle_processing_request(cs, client_key, data, data_len, pos, payload_bits);");
        pin(has(request_842, "if (plot_station_request(field, data, pos, payload_bits))") &&
                has(request_842, "processing_jobs().claim(cs, client_key, data, pos + payload_bits, pos);"),
            "842: a plot station's request, a cancel among them, goes to ProcessingJobs::claim");

        const auto commissions = read_source(root / "src/net/game_server/commissions.cpp");
        const auto complete = between(commissions, "std::optional<std::string> GameServer::complete_commission(", "/// 719 ServerNCSCompleteCommission");
        pin(has(complete, "auto staged_book = *book;") && has(complete, "staged_book.complete(instance, completed_at)") &&
                has(complete, "aoc::storage::pg::QuestStore::save(session, id, *staged)") &&
                complete.find("QuestStore::save(session") < complete.find("equipment_service().craft_items("),
            "commission: the completion is staged on a copy and stored as the companion of the rewards");
        pin(has(complete, "book->complete(instance, completed_at)") && !has(complete, "store_commission("),
            "commission: the book completes after the commit and nothing stores it again, swallowed");
        pin(complete.find("book->complete(instance, completed_at)") > complete.find("equipment_service().craft_items("),
            "commission: the book follows the commit");

        const auto story = read_source(root / "src/net/game_server/story_quests.cpp");
        const auto reward = between(story, "std::optional<std::string> GameServer::give_story_reward_whole(", "const auto adventuring = reward.xp(\"Adventuring\");");
        pin(has(reward, "const std::vector<aoc::world::StoryQuestInstance>* also") &&
                has(reward, "postgres_inventory().with_companion(") &&
                has(reward, "aoc::storage::pg::StoryQuestStore::save(session, state.identity.id, q)") &&
                has(reward, "story_store().save(state.identity.id, q)"),
            "story reward: the completed quests ride as the companion of the grant, or are stored alone when no item is given");
        const auto grants = between(story, "std::optional<std::string> GameServer::give_story_grants_whole(", "/// The grants noted as given that");
        pin(has(grants, "give_story_reward_whole(cs, client_key, state, whole, said, aoc::drop_log::Kind::Quest, again, also)"),
            "story grants: the quests to record reach the reward");
        const auto talk = between(story, "const std::vector<aoc::world::StoryQuestInstance> recorded{q};", "story_paid_ahead_.insert(");
        pin(has(talk, "&q.reward") && has(talk, "&recorded"), "story talk: the quest paid ahead is recorded with its reward");

        const auto relic_server = read_source(root / "src/net/game_server/game_server.cpp");
        const auto relic_start = between(relic_server, "node_relics_.emplace(", "spdlog::info(\"[NodeRelics]");
        pin(has(relic_start, "node_relic_store_.load_all()") && has(relic_start, "node_relic_store_.save(state)") &&
                has(relic_start, "node_relics_->set_bounded_save(") && has(relic_start, "node_relic_store_.save_checked(") &&
                has(relic_start, "node_relics_->set_paired_save(") && has(relic_start, "postgres_inventory().with_companion(") &&
                has(relic_start, "NodeRelicStore::write(session, state)") && has(relic_start, "return revision;"),
            "relics: startup loads durable state and deposits pair node rows with the inventory commit");
        const auto relic_commands = read_source(root / "src/net/game_server/node_commands.inl");
        const auto deposit = between(relic_commands, "if (sub == \"deposit\") {", "aoc::protocol::emit::NodeSummary summary;");
        pin(count(deposit, "take_relic_from_back(") == 1 && !has(deposit, "equipment_service().remove_item(") &&
                deposit.find("give_node_relic(") < deposit.find("take_relic_from_back(") &&
                deposit.find("take_relic_from_back(") < deposit.find("&err);"),
            "relic deposit: inventory removal is the staged node write's goods callback, never a second committed step");
        pin(has(deposit, "transient_inventories_->holds(id)") && has(deposit, "reconcile_relic_inventory(cs, client_key, *state)") &&
                deposit.find("if (!given)") < deposit.find("CharacterEquipmentSync{") &&
                deposit.find("if (!given)") < deposit.find("notify_node_relics_changed("),
            "relic deposit: an uncertain commit resyncs inventory and success notifications follow the paired result");
        const auto activate_relic = between(relic_commands, "if (sub == \"activate\") {", "const std::string node_part =");
        pin(has(activate_relic, "if (maybe_slot >= 0xFF)") &&
                activate_relic.find("if (maybe_slot >= 0xFF)") < activate_relic.find("static_cast<uint8_t>(maybe_slot)") &&
                has(activate_relic, "Activation slot must be 0-254"),
            "relic activate: chat input cannot wrap256 to slot0 or turn255 into a deactivation reported as activation");
        pin(has(reward, "if (also || stored || consumes)") && has(reward, "relic->quantity_limit > 0") &&
                has(reward, "NodeRelicStore::check_quantity(") &&
                has(reward, "session, relic->relic_id, relic->item_id, relic->quantity_limit") &&
                has(reward, "exchange_relic_pedestal_items(") && has(reward, "runtime_relic_item_count(relic->item_id)") &&
                has(reward, "reconcile_relic_inventory(cs, client_key, state)"),
            "relic pedestal: key exchange and the exported world quantity limit share the inventory transaction");
        const auto relic_admission = between(relic_server, "int32_t GameServer::relic_instances_available(",
                                              "void GameServer::notify_node_relics_changed(");
        pin(has(relic_admission, "node_relic_store_.item_count(def->item_id)") &&
                has(relic_admission, "transient_inventories_->holds(cs.char_id)") &&
                has(relic_admission, "if (!node_relics_ || !node_relics_->available()) return 0;"),
            "relic admission: durable offline cargo counts once, transient bots separately, storage failure refuses new grants");
        const auto relic_loot_source = read_source(root / "src/net/game_server/mob_loot.cpp");
        const auto relic_loot = between(relic_loot_source, "std::vector<bool> placed_on_back(offered.size(), false);",
                                        "// What left the corpse.");
        pin(has(relic_loot, "relic->quantity_limit > 0") && has(relic_loot, "postgres_inventory().with_companion(") &&
                has(relic_loot, "NodeRelicStore::check_quantity(") && has(relic_loot, "equipment_service().place_equipped(") &&
                has(relic_loot, "runtime_relic_item_count(relic->item_id)") && has(relic_loot, "runtime - offered[i].quantity"),
            "direct relic loot: its exported quantity cap and CargoHold grant commit together");
        pin(has(relic_loot, "reconcile_relic_inventory(cs, client_key, *state)") &&
                has(relic_loot, "back->second.id == offered[i].id") && has(relic_loot, "result.inventory = *fresh;"),
            "direct relic loot: a commit with a lost reply adopts the exact saved instance once before consuming its corpse slot");
        const auto relic_reconcile = between(relic_server, "std::optional<aoc::items::InventorySnapshot> GameServer::reconcile_relic_inventory(",
                                               "void GameServer::notify_node_relics_changed(");
        pin(has(relic_reconcile, "postgres_inventory().resync(state.identity.id)") &&
                has(relic_reconcile, "CharacterEquipmentSync{") && has(relic_reconcile, "sync_trader_sell_crate(") &&
                has(relic_reconcile, "cs.equipment_restore_sent = false;"),
            "relic reconciliation: durable inventory, equipped world state and the crate on the back agree after a failed reply");
        const auto caravan_delivery = between(relic_server, "aoc::net::CaravanRelicDelivery GameServer::deliver_caravan_relics(",
                                              "std::optional<aoc::items::InventorySnapshot> GameServer::reconcile_relic_inventory(");
        pin(has(caravan_delivery, "if (!config_.native_mode || is_relay_mode()) return out;") &&
                caravan_delivery.find("if (!config_.native_mode || is_relay_mode()) return out;") <
                    caravan_delivery.find("caravan_turn_in_character(owner)"),
            "relic caravan arrival: replay and dynamically enabled relay return before any authority read or goods mutation");
        pin(has(caravan_delivery, "caravan_turn_in_nodes()") && has(caravan_delivery, "find_relic_caravan_destination(") &&
                has(caravan_delivery, "node_relic_store_.transfer_from_caravan(") && has(caravan_delivery, "delivery.deposit(") &&
                has(caravan_delivery, "stored_.adopt_vehicle_crates(") && has(caravan_delivery, "stored_.mark_vehicle_crates_unread(") &&
                !has(caravan_delivery, "remove_item(") && !has(caravan_delivery, "identity.game_master"),
            "relic caravan arrival: live geometry and exact durable cargo exchange, no back consumption or GM gate");
        pin(caravan_delivery.find("delivery.deposit(") < caravan_delivery.find("send_chat_line(") &&
                caravan_delivery.find("delivery.deposit(") < caravan_delivery.rfind("notify_node_relics_changed("),
            "relic caravan arrival: success feedback and node publication follow the transaction");
        pin(has(caravan_delivery, "if (attempted && node_relics_->available()) notify_node_relics_changed(destination->node);") &&
                has(caravan_delivery, "attempted = attempted || result.attempted;") &&
                caravan_delivery.find("attempted = attempted || result.attempted;") < caravan_delivery.find("if (!result.committed)"),
            "relic caravan arrival: a lost COMMIT reply refreshes recovered node authority, unavailable state is never published");
        const auto caravan_source = read_source(root / "src/features/caravans/net/caravan_service.cpp");
        const auto automatic = between(caravan_source, "bool CaravanService::step_relic_deliveries(", "void CaravanService::tick(");
        const auto recovery_source = read_source(root / "src/features/caravans/net/caravan_relic_recovery.cpp");
        pin(has(caravan_delivery, "steps.vehicles = [&] { return stored_.vehicles(id); };") &&
                has(recovery_source, "out.recovered_vehicles = steps.vehicles();") &&
                has(automatic, "if (recovered.count(wagon.params.owner_guid)) continue;") &&
                has(automatic, "for (const auto& [owner, vehicles] : recovered) vehicles_read(owner, vehicles);"),
            "relic cargo recovery: reconcile every owner wagon after iteration, without an intervening sibling write");
        pin(has(automatic, "sink_.deliver_relic_cargo(") && has(automatic, "wagon.params.owner_guid, wagon.vehicle,") &&
                has(automatic, "{wagon.params.x_cm, wagon.params.y_cm, wagon.params.z_cm}") &&
                automatic.find("sink_.deliver_relic_cargo(") < automatic.find("wagon.vehicle.crates = *result.store;") &&
                automatic.find("wagon.vehicle.crates = *result.store;") < automatic.find("cargo_.send_storage("),
            "relic caravan arrival: one live-wagon call, authoritative adoption then cargo replication");
        const auto npc_source = read_source(root / "src/net/game_server/starter_npcs.cpp");
        pin(!has(npc_source, "deliver_caravan_relics(") && !has(npc_source, "transfer_from_caravan(") &&
                !has(npc_source, "take_relic_from_back("),
            "relic arrival: NPC dialogues never consume a relic; transport completion belongs to caravan cargo");

        const auto piles = read_source(root / "src/net/game_server/loot_piles.cpp");
        const auto take = between(piles, "void GameServer::handle_loot_request_element(", "void GameServer::handle_loot_request(");
        pin(has(take, "auto staged_pile = entry->pile;") && has(take, "LootPileStore::remove(session, pile_id)") &&
                has(take, "LootPileStore::set_item_quantity(session, pile_id, slot, slot_quantity, quantity_left)") &&
                has(take, "LootPileStore::remove_item(session, pile_id, slot, slot_quantity)") && has(take, "postgres_inventory().with_companion("),
            "loot pile: the pile's rows change as the companion of the grant, on a staged copy");
        pin(!has(take, "loot_pile_store_.set_item_quantity(") && !has(take, "loot_pile_store_.remove_item("),
            "loot pile: no second transaction for the rows");
        pin(take.find("entry->pile.take(") > take.find("equipment_service().grant_item("), "loot pile: the real pile follows the commit");
    }

    // `!giverecipe` on a node's crate recipe (crafting_stations.inl): the profession stations' recipes are CraftingRecipes::named's, a node's crate recipes are the
    // commodity catalog's, and the handler asks the catalog when no station has the name (the lookup itself is held by test_pack_recipe_names).
    {
        const auto stations = read_source(root / "src/net/game_server/crafting_stations.cpp");
        const auto give_recipe = between(stations, "table.add({\"!giverecipe\"", "table.add({\"!stations\"");
        pin(has(give_recipe, "pack_recipes_named(commodity_crates(), "),
            "giverecipe: a node's crate recipe is looked up in the commodity catalog");
    }

    // The tax a station's 192 is written from is the unlocked, overriding row both captured 192s carry (test_crafting_codec.cpp:143, :155). FRuntimeTaxDetails is all zero by
    // default (its members are the SDK's ZeroConstructor ones, protocol/emit/runtime_tax_details.h), so station_tax sets both bools itself and the window is written from it.
    // It takes the character's id as well, as the craft's fee does: a citizen's reputation tier scales the node's rate (GameServer::node_tax_modifier), and the window shows the rate the player is charged.
    {
        const auto stations = read_source(root / "src/net/game_server/crafting_stations.cpp");
        const auto station_tax = between(stations, "RuntimeTaxDetails GameServer::station_tax(const StationSite& site, const std::string& character_id) {", "\n}");
        pin(has(station_tax, ".unlocked = true") && has(station_tax, ".use_override = true"),
            "station tax: bIsUnlocked and bUseOverride are 1, as both captured 192s carry them");
        pin(has(stations, "const auto tax = station_tax(site, state ? state->identity.id : std::string{});") &&
                has(stations, "open_station_ui_parameters(site.placement.actor, tax, jobs)"),
            "station tax: the 192 is written from station_tax(site, the character's id)");
    }

    // A commodity crate's Glint fee is told as retail tells it, one Remove a take (design generator:24-32), not
    // as the inventory diff, which merges the takes of one stack into one Remove (T2 8 and T2 1 of a stack of 10 are one event of 9). The pack asks the sink for them after the
    // materials' Removes and before the change's Add; the relay builds them with the one event builder (StorageEventReplies::removals) and sends them with the one sender
    // (GameServer::send_storage_events), the one send_storage_change ends in as well. The builder is held by test_storage_event_replies and the order by test_station_crate_pack;
    // this holds that the server calls them. The materials' Removes and the crate's Add are a craft's events, not a storage change: retail names the character on them (lines 11, 15, 19, 23 and 42 of the
    // same timeline), and send_storage_change tells "" -- so they go through send_craft_events, which the relay builds with the one craft builder (aoc::world::craft_storage_events).
    {
        const auto crafting = read_source(root / "src/features/crafting/net/station_craft.cpp");
        const auto finish = between(crafting, "void StationCraft::finish_crate(", "}  // namespace aoc::net");
        pin(count(finish, "sink_.send_stack_takes(") == 1, "crate pack: the Glint's takes are told once, through the sink");
        pin(finish.find("sink_.send_craft_events(cs, addr, client_key, stages.before, stages.materials_taken") < finish.find("sink_.send_stack_takes(") &&
                finish.find("sink_.send_stack_takes(") < finish.find("stages.removed, stages.with_change") &&
                finish.find("stages.removed, stages.with_change") < finish.find("sink_.send_currency_callout("),
            "crate pack: the materials' Removes, then the Glint's, then the change's Add, then the fee's callout");
        // The sends are chained as a harbour pack's are (`described`, pinned below): the first storage send the client did not get stops the ones after it, the 266 is no storage event and always goes
        // with its result only logged, and the containers are marked to go out again. The behaviour is held by test_station_crate_pack; this holds that the pack is not back to attempting every send. The crate's Add is the Drop Crate bracket's `add` (pinned below) and keeps its place in the chain: it runs only while `sent` holds.
        pin(has(finish, "if (sent && !stages.glint_takes.empty()) sent = sink_.send_stack_takes(") && has(finish, "if (sent && !made->made.empty()) sent = sink_.send_storage_change(") &&
                has(finish, "const bool called = sink_.send_currency_callout(") && has(finish, "called ? \"\" : ") &&
                has(finish, "[&] { return sent && sink_.send_craft_events(cs, addr, client_key, stages.with_change, stages.with_crate, {}, {made->item.id}, transaction); }") && has(finish, "sent = crate_told.added;") &&
                has(finish, "if (!sent) cs.equipment_restore_sent = false;") && !has(finish, "&& sent"),
            "crate pack: the first storage send the client did not get stops the ones after it, the 266 always goes, and the containers are marked to go out again");
        // The inventories those sends are told between, the Glint's takes and the change's outputs are the two functions a harbour's pack calls as well (pinned with its, below): the
        // pack has no staging or conversion of its own, and the Glint's stacks are put back into the materials' Removes where those are staged.
        pin(has(finish, "const auto stages = stage_crate_pack(*made, crate.glint);") && has(finish, "const auto store_args = crate_pack_store_args(crate.plan.takes, crate.glint);") &&
                has(finish, "store_args.takes, pack->crate,") && has(finish, "sink_.now_ticks(), store_args.change);") &&
                has(finish, "send_stack_takes(cs, addr, client_key, stages.before, stages.glint_takes)"),
            "crate pack: the stages, the Glint's takes and the store's takes and change come from the shared functions");
        pin(!has(finish, "with_takes_put_back(") && !has(finish, "without_made(") && !has(finish, "has_glint_takes") && !has(finish, "StorageEventReplies::Take") &&
                !has(finish, "CraftOutput output;") && !has(finish, "takes.push_back(") && !has(finish, "craft_outputs_of("),
            "crate pack: no staging and no conversion of its own");
        pin(has(crafting, "stages.materials_taken = stages.glint_takes.empty() ? stages.removed : aoc::world::with_takes_put_back(stored.before, stages.removed, glint->takes);"),
            "crate pack: the materials' Removes leave the Glint's stacks to the Glint's own Removes");

        const auto relay = between(server, "bool GameServer::StationCraftRelay::send_stack_takes(", "bool GameServer::StationCraftRelay::send_currency_callout(");
        pin(has(relay, ".removals(before, takes, \"\")") &&
                has(relay, "server.send_storage_events(cs, addr, client_key, events, \"Crafting\", before.owner_id)"),
            "crate pack relay: the Glint's takes are built by StorageEventReplies::removals and sent by send_storage_events");
        pin(!has(relay, "send_controller_rpc(") && !has(relay, "ItemStorageEventCodec"), "crate pack relay: no second encoder and no second sender");

        // The materials' Removes and the crate's Add name the character (Inventory__aoc_inventory_CRAFT_item_Commodity_CRATE.txt:11, :15, :19, :23, :42), the Glint's Removes and the change's Add nobody
        // (:26-36). Both of the pack's sends go through send_craft_events: the materials with the stacks they are ordered by (the plan's takes, the certificate last) and no item made, the crate with the item
        // made, its 943's transaction and nothing taken. The relay builds them with the one craft builder, with the instigator a harbour's pack uses (`emit::CharacterGuidCodec::parse(id) ? id : ""`), and sends
        // them with the one sender; the sink's default says "not sent", so the header must override it or every pack would tell the client nothing. The builder and its toasts are held by test_recipe_craft
        // (Kal Torhum's four Removes and the crate's Add, bit for bit) and the order by test_station_crate_pack.
        pin(count(finish, "sink_.send_craft_events(") == 2 && has(finish, "stages.before, stages.materials_taken, taken_ids, {}, \"\")") &&
                !has(finish, "stages.materials_taken, \"\", false)") && !has(finish, "stages.with_crate, transaction, true)"),
            "crate pack: the materials' Removes and the crate's Add are told through send_craft_events, not as a storage change with no instigator");
        pin(has(finish, "const std::vector<std::string> taken_ids = aoc::world::craft_taken_ids(crate.plan.takes);") && !has(finish, "taken_ids.push_back(") && !has(finish, "std::find(taken_ids"),
            "crate pack: the Removes are ordered by the plan's takes, the certificate last, through aoc::world::craft_taken_ids and no ordering loop of its own");
        const auto craft_relay = between(server, "bool GameServer::StationCraftRelay::send_craft_events(", "bool GameServer::StationCraftRelay::send_stack_takes(");
        pin(has(craft_relay, "const std::string instigator = emit::CharacterGuidCodec::parse(before.owner_id) ? before.owner_id : \"\";") &&
                has(craft_relay, "aoc::world::craft_storage_events(server.storage_event_replies(cs, client_key), before, after, instigator, taken_ids, made_ids, transaction,") &&
                has(craft_relay, "server.send_storage_events(cs, addr, client_key, events, \"Crafting\", before.owner_id)"),
            "crate pack relay: the materials' Removes and the crate's Add are built by craft_storage_events with the character as the instigator and sent by send_storage_events");
        pin(!has(craft_relay, "send_controller_rpc(") && !has(craft_relay, "ItemStorageEventCodec") && !has(craft_relay, "replies.events(") && !has(craft_relay, ".events(before") &&
                !has(craft_relay, "send_storage_change(") && !has(craft_relay, "instigator = \"\""),
            "crate pack relay: no second event builder, no second encoder or sender, and no empty instigator");
        const auto relay_header = read_source(root / "src/net/game_server/game_server.h");
        pin(has(relay_header, "const std::vector<std::string>& taken_ids, const std::vector<std::string>& made_ids, const std::string& transaction) override;"),
            "crate pack relay: GameServer's relay overrides send_craft_events, or the sink's default would tell the client nothing");

        const auto inventory = read_source(root / "src/features/inventory/net/game_server_inventory.cpp");
        const auto change = between(inventory, "bool GameServer::send_storage_change(", "bool GameServer::send_storage_events(");
        pin(has(change, "return send_storage_events(cs, addr, client_key, events, tag, after.owner_id, batch);") && !has(change, "send_controller_rpc("),
            "storage change: it ends in the sender every storage event goes out through");
        const auto sender = between(inventory, "bool GameServer::send_storage_events(", "void GameServer::handle_storage_event(");
        pin(count(sender, "send_controller_rpc(") == 1 && has(sender, "ItemStorageEventCodec::encode_batches(events,") && has(sender, "ItemStorageEventCodec::encode(event)"),
            "storage events: one sender, with the one encoder, for the batch and for the single event");
    }

    // Claim to Warehouse (docs/warehouse.md "Claim to Warehouse"): the job row's delete and the warehouse rows are ONE transaction in one door both pipelines
    // claim through, the session's copy follows the commit, a copy in doubt or refused is forgotten, and the door sends nothing -- the pipelines send retail's 299,
    // the 240s and the XP after it, in that order. A processing station's F lists the warehouse after its 192, and the walk-away has its heartbeat step.
    {
        const auto door_file = read_source(root / "src/net/game_server/processing_warehouse.inl");
        const auto door = between(door_file, "aoc::world::WarehouseClaimResult processing_warehouse_claim(", "\n}");
        pin(count(door, "aoc::storage::pg::Transaction transaction(session);") == 1 && has(door, "delete_job(session);") &&
                door.find("delete_job(session);") < door.find("WarehouseStore::replace_container(session") &&
                door.find("WarehouseStore::replace_container(session") < door.find("transaction.commit();"),
            "warehouse claim: one transaction, the job's delete before the containers, both before the commit");
        pin(door.find("service->adopt_claim(key, deposit);") > door.find("transaction.commit();") && count(door, "adopt_claim(") == 1,
            "warehouse claim: the session adopts the deposit only after the commit");
        const auto failure = between(door, "} catch (const std::exception& ex) {\n        const bool rolled_back", "service->adopt_claim(");
        pin(has(failure, "if (!rolled_back || dynamic_cast<const aoc::storage::pg::VehicleWriteRefused*>(&ex)) service->forget(key);"),
            "warehouse claim: an outcome in doubt, or rows another writer changed, forget the session's copy");
        pin(!has(door, "send_controller_rpc(") && !has(door, "send_storage_events(") && !has(door, "send_processing_update(") && !has(door, "grant_artisan_xp("),
            "warehouse claim: the door sends nothing and pays no XP");
        pin(has(door, "service->plan_claim(key, station_node, stacks);"),
            "warehouse claim: planned for the station's node, whose warehouse it goes into or none (an open clerk's window aside)");

        const auto jobs = read_source(root / "src/net/game_server/processing_jobs.cpp");
        const auto claim = between(jobs, "void GameServer::claim_processing_job(", "\n}");
        pin(claim.find("if (warehouse) return claim_processing_job_to_warehouse(") < claim.find("postgres_inventory().with_companion("),
            "starting places: a Claim to Warehouse leaves before the bags' grant");
        pin(!has(claim, "no warehouse at a starter place"), "starting places: no claim to the warehouse goes into the bags");
        const auto to_warehouse = between(jobs, "void GameServer::claim_processing_job_to_warehouse(", "\n}");
        const auto door_call = between(to_warehouse, "processing_warehouse_claim(", "});");
        pin(has(door_call, "aoc::storage::pg::StationProcessingJobStore::remove(s, id, craft_id);") && has(door_call, "require_station_job_row(job, removed);") &&
                has(door_call, "row_gone = aoc::world::processing_job_row_replayed(job, removed);") && !has(door_call, "throw std::logic_error(") && !has(door_call, "row_gone = !removed"),
            "starting places: the row's delete rides in the door's transaction and must find its row (ECON-03: a row already gone pays nothing), unless the job was never stored");
        // ECON-03's exemption: a job whose save failed lives in memory alone (store_processing_job), so its row is not there to find and a
        // missing row is no replay. The decision is the world's one function, asked with the job at all three deletes; the saves say which
        // jobs were stored.
        const auto cancel_body = between(jobs, "void GameServer::cancel_processing_job(", "\n}");
        const auto world_jobs_header = read_source(root / "src/world/processing_jobs.h");
        const auto row_helper = between(world_jobs_header, "inline void require_station_job_row(", "\n}");
        const auto job_save = between(jobs, "void GameServer::store_processing_job(", "\n}");
        pin(count(jobs, "require_station_job_row(job, removed);") == 3 && count(jobs, "row_gone = aoc::world::processing_job_row_replayed(job, removed);") == 3 &&
                has(claim, "require_station_job_row(job, removed);") && has(claim, "row_gone = aoc::world::processing_job_row_replayed(job, removed);") &&
                has(cancel_body, "require_station_job_row(job, removed);") && has(cancel_body, "row_gone = aoc::world::processing_job_row_replayed(job, removed);") &&
                !has(jobs, "row_gone = !removed") && !has(jobs, "require_station_job_row(removed)"),
            "processing jobs: the bag claim, the Claim to Warehouse and the refund each ask whether the job's row was required, not just whether it was removed");
        pin(has(row_helper, "processing_job_row_replayed(job, removed)") && has(row_helper, "throw std::logic_error(") && !has(row_helper, "!removed") &&
                count(world_jobs_header, "inline void require_station_job_row(") == 1 && !has(jobs, "inline void require_station_job_row("),
            "processing jobs: the one throwing helper throws only for a row that was required and is gone");
        pin(count(job_save, "mark_stored(job.craft_id)") == 1 && job_save.find("return;") < job_save.find("mark_stored(job.craft_id)") &&
                job_save.find("} catch (const std::exception& ex) {") < job_save.find("return;") && has(job_save, "processing_queues_.find(state.identity.id)"),
            "processing jobs: a save that failed leaves the job never_stored, one that went through marks it stored in the character's queue");
        pin(!has(read_source(root / "src/storage/postgres/processing_job_store.h"), "never_stored"),
            "processing jobs: a job read from the store is not marked never_stored (its row is there)");
        const auto queue_read = between(jobs, "aoc::world::ProcessingQueue* GameServer::processing_queue(", "void GameServer::store_processing_job(");
        pin(has(queue_read, "if (cs.processing_jobs_seen == id) queue.reread(std::move(jobs));") && has(queue_read, "else queue.restore(std::move(jobs));") &&
                queue_read.find("queue.restore(std::move(jobs));") < queue_read.find("cs.processing_jobs_seen = id;") && count(jobs, "processing_jobs_seen") == 2,
            "processing jobs: the jobs read again in one session keep the open jobs only memory holds (a claim in doubt elsewhere does not lose them); a session's first read takes the store's whole");
        const auto client_state = read_source(root / "src/net/connection/client_state.h");
        pin(count(client_state, "processing_jobs_seen.clear();") == 1 &&
                client_state.find("processing_jobs_seen.clear();") < client_state.find("processing_jobs_retry = {};") &&
                client_state.find("processing_jobs_of.clear();") < client_state.find("processing_jobs_seen.clear();"),
            "processing jobs: a session that ends forgets it read the jobs, so the next one starts from the store");
        pin(count(jobs, "queue.mark_stored(craft_id);   // the store speaks") == 2 && count(jobs, "queue.mark_stored(job.craft_id);   // the store speaks") == 1 &&
                jobs.find("queue.mark_stored(craft_id);   // the store speaks") < jobs.find("cs.processing_jobs_of.clear();\n        }\n        return;"),
            "processing jobs: a claim or a refund in doubt leaves its own job to the store, so the read after it cannot bring a paid job back");
        const auto done_at = to_warehouse.find("(void)queue.claim(craft_id, transaction, site.job_key);");
        pin(done_at != std::string_view::npos && done_at > to_warehouse.find("if (result.outcome != Outcome::Done) {") &&
                to_warehouse.find("send_processing_update(") > done_at &&
                to_warehouse.find("send_processing_update(") < to_warehouse.find("send_storage_events(cs, cs.addr, client_key, batch, \"Craft\", id, true)") &&
                to_warehouse.find("send_storage_events(") < to_warehouse.find("grant_artisan_xp("),
            "starting places: the queue follows the commit; then 299, the 240s, the XP");
        const auto not_done = between(to_warehouse, "if (result.outcome != Outcome::Done) {", "(void)queue.claim(");
        const auto in_doubt = between(not_done, "if (result.outcome == Outcome::Unknown) {", "return;");
        pin(count(not_done, "cs.processing_jobs_of.clear();") == 2 && has(in_doubt, "cs.processing_jobs_of.clear();") &&
                !has(to_warehouse, "equipment_service().craft_items("),
            "starting places: an outcome in doubt, or a row already gone, reads the jobs again (an ordinary rollback keeps the queue, and the jobs only it holds); nothing goes into the bags");

        const auto header = read_source(root / "src/net/game_server/game_server.h");
        const auto relay = between(header, "struct StationCraftRelay final : aoc::net::IProcessingJobsSink {", "StationCraftRelay station_craft_relay_{*this};");
        const auto town_door = between(relay, "aoc::world::WarehouseClaimResult claim_to_warehouse(", "bool send_event_batch(");
        pin(has(town_door, "return server.processing_warehouse_claim(client_key, lines, station_node,") &&
                has(town_door, "aoc::storage::pg::ProcessingJobStore::remove(session, character_id, craft_id)") && has(town_door, "throw std::logic_error("),
            "town benches: the claim goes through the same door, the plot job's row deleted in its transaction");
        const auto town_send = between(server, "bool GameServer::StationCraftRelay::send_event_batch(", "\n}");
        pin(has(town_send, "server.send_storage_events(cs, addr, client_key, batch, \"Processing\",") && has(town_send, ", true);") &&
                !has(town_send, "send_controller_rpc(") && !has(town_send, "ItemStorageEventCodec"),
            "town benches: the 240s go out through the one storage-event sender, batched");
        const auto interaction = between(header, "struct StationInteractionRelay final : aoc::net::IStationInteractionSink {", "StationInteractionRelay station_interaction_relay_{*this};");
        pin(has(interaction, "server.list_station_warehouse(cs, client_key, static_cast<uint64_t>(station.node), station.at);"),
            "town benches: the station's F lists its node's warehouse");

        const auto stations = read_source(root / "src/net/game_server/crafting_stations.cpp");
        const auto press = between(stations, "bool GameServer::handle_station_interact(", "\n}");
        const auto sent_at = press.find("emit::CraftingCodec::kClientOpenCraftingStationUI, parameters)");
        const auto listed_at = press.find("list_station_warehouse(cs, client_key, site.placement.node,");
        pin(sent_at != std::string_view::npos && listed_at != std::string_view::npos && listed_at > sent_at &&
                has(press.substr(listed_at - 40, 40), "if (site.processing())"),
            "starting places: a processing station's F lists the warehouse after its 192, and only a processing station's");
        pin(has(server, "step(\"settle_station_warehouse\", [&] { settle_station_warehouse(cs, client_key); });") &&
                server.find("step(\"settle_warehouse\"") < server.find("step(\"settle_station_warehouse\""),
            "the walk-away from a station that listed the warehouse is a heartbeat step");
        const auto town_jobs = read_source(root / "src/features/crafting/net/processing_jobs.cpp");
        const auto town_claim = between(town_jobs, "void ProcessingJobs::claim_job(", "std::vector<CraftExperience::Award> ProcessingJobs::awards_of(");
        pin(town_claim.find("if (request.warehouse) return claim_to_warehouse(") < town_claim.find("inventory_.grant_up_to("),
            "town benches: a Claim to Warehouse leaves before the bags' grant");
        const auto town_to = between(town_jobs, "void ProcessingJobs::claim_to_warehouse(", "std::optional<std::pair<int64_t, int64_t>> ProcessingJobs::station_place(");
        pin(town_to.find("sink_.send_station_update(") < town_to.find("sink_.send_event_batch(") &&
                town_to.find("sink_.send_event_batch(") < town_to.find("experience_.grant(") && !has(town_to, "grant_up_to(") &&
                !has(town_to, "sink_.delete_job("),
            "town benches: 299, the 240s, the XP; nothing into the bags, and no second delete");
    }

    // A refused commodity crate pack is told (docs/crafting-wire.md "Rules"): the callout and a 174, through the one refusal every station of the world uses (GameServer::refuse_craft,
    // crafting_stations.inl), with the pack's `interrupt` and the "[Crafting]" tag. Without the 174 the client refuses the player's next craft itself ("You are already crafting an item",
    // docs/crafting.md:1246-1247). That every refusal of the pack is told, once, with a 174, is held by test_station_crate_pack; this holds that the server's sink sends no refusal of its own.
    {
        const auto refusal = between(server, "void GameServer::StationCraftRelay::refuse_craft(", "void GameServer::StationCraftRelay::offer_wallet(");
        pin(has(refusal, "server.refuse_craft(cs, client_key, who, callout, why, interrupt, \"[Crafting]\");"),
            "crate pack relay: a refusal goes through GameServer::refuse_craft with the pack's interrupt and the [Crafting] tag");
        pin(!has(refusal, "send_trade_callout(") && !has(refusal, "send_interrupt_craft(") && !has(refusal, ", true, ") && !has(refusal, ", false, "),
            "crate pack relay: no second sender, and the 174 is the pack's to ask for, not hard-coded");
    }

    // A town's or a plot's Crate Packing bench makes its crate as the starting places' stations do (docs/crafting.md "Construction crates as built"; live 2026-10-26, "you can craft but it cancels instantly"): the plan
    // reads a currency cost whose base equals its value as that one cost, refuses a crate recipe while one is on the back and makes the crate at quality 0; StationCraft::finish puts it onto the back -- the CargoHold or
    // nowhere, a CrateGuid of its own and the station's node -- through the one store, tells the Removes and the crate's Add as a craft's events with the Add after the 266 and inside the Drop Crate bracket, and then tells
    // the traders and the scaffolds through the sink, which GameServer's relay answers with the call every crate onto the back makes (sync_trader_sell_crate). What the finish does is test_station_crate_pack's (bit for
    // bit against Winstead's and Bonfire Trade Outpost's packs) and test_station_craft's; no test drives GameServer's relay, so its answer is pinned here, and so is the shape of the finish's crate branch.
    {
        constexpr auto npos = std::string_view::npos;
        const auto crafting = read_source(root / "src/features/crafting/net/station_craft.cpp");
        const auto plot_finish = between(crafting, "void StationCraft::finish(ClientState& cs", "// ---- A commodity crate's pack");
        // The crate's destination is fast_craft_output's (CargoHold, equip_only, no top_up: test_output_capacity), the same line the plan's preflight asks the room for.
        pin(has(plot_finish, "aoc::world::fast_craft_output(craft.output_item, craft.outputs[0].count, made_quality, crate, std::nullopt)") &&
                !has(plot_finish, "output.equip_only = true;") && !has(plot_finish, "output.top_up = false;") &&
                has(plot_finish, "output.origin = aoc::items::CrateOrigin{sink_.new_item_id(), static_cast<uint64_t>(station->node)};"),
            "plot crate: a crate output goes onto the back or nowhere, onto no stack, with a CrateGuid of its own and the station's node");
        const auto crate_sends = between(plot_finish, "std::vector<std::string> taken_ids;", "} else {");
        const auto callout = crate_sends.find("sink_.send_currency_callout(");
        const auto bracket = crate_sends.find("tell_crate_add(");
        pin(callout != npos && bracket != npos && callout < bracket && count(crate_sends, "sink_.send_craft_events(") == 2 &&
                has(crate_sends, "sink_.send_craft_events(cs, addr, client_key, made->before, taken, taken_ids, {}, \"\")") &&
                has(crate_sends, "sink_.send_craft_events(cs, addr, client_key, taken, made->inventory, {}, {made->made.front().id}, request.transaction_id)") &&
                !has(crate_sends, "send_storage_change("),
            "plot crate: the Removes and the crate's Add are a craft's events (the character their instigator), the Add after the 266 and inside the Drop Crate bracket, and no storage change tells the crate");
        const auto back = plot_finish.find("if (crate) sink_.crate_onto_back(cs, client_key, made->inventory);");
        pin(back != npos && back > plot_finish.find("sink_.offer_wallet("), "plot crate: the traders and scaffolds are told of the crate, after the wallet");
        pin(has(plot_finish, "store_says_back_taken(ex.what()) ? kCalloutOneCrate"), "plot crate: the store's taken slot is told as the one crate");
        const auto plan = between(crafting, "PlanResult StationCraft::plan(", "void StationCraft::start(");
        pin(has(plan, "recipe->currency->base != 0 && recipe->currency->base != *recipe->currency->value") && has(plan, "aoc::items::carried_on_back(definitions, output.item)") &&
                has(plan, "return refuse(kCalloutOneCrate, recipe->name + \": a crate is on the back already\");") && has(plan, "planned.quality = aoc::world::kCrateQuality;"),
            "plot crate: the plan reads a base equal to the value as the one cost, refuses a crate recipe while one is on the back, and makes the crate at quality 0");
        // The plan makes no commodity crate (the review of 2026-10-26): a trader prices one by its quality, and the plan's quality 0 is no rarity; asked before the back.
        const auto commodity = plan.find("commodity_crate(definitions, output.item)");
        pin(commodity != npos && commodity < plan.find("return refuse(kCalloutOneCrate,") && has(plan, "return refuse(kCalloutNotCraftable, fmt::format(\"{} makes {}, a commodity crate,"),
            "plot crate: the plan makes no commodity crate, refused before the back is asked");
        const auto pack_finish = between(crafting, "void StationCraft::finish_crate(", "}  // namespace aoc::net");
        pin(has(pack_finish, "const auto crate_told = tell_crate_add(") && has(pack_finish, "sink_.crate_onto_back(cs, client_key, made->inventory);") &&
                pack_finish.find("sink_.crate_onto_back(") > pack_finish.find("grant_crate_experience(*pack"),
            "node pack: the crate's Add goes through the one bracket helper, and the traders and scaffolds are told of the crate after the XP");
        const auto jobs = read_source(root / "src/features/crafting/net/processing_jobs.cpp");
        pin(has(jobs, "makes a crate, which goes onto the back and never into a processing job's goods"), "processing: a job whose output is a crate is refused");
        const auto relay_header = read_source(root / "src/net/game_server/game_server.h");
        const auto relay = between(relay_header, "struct StationCraftRelay final : aoc::net::IProcessingJobsSink {", "StationCraftRelay station_craft_relay_{*this};");
        pin(has(relay, "void crate_onto_back(ClientState& cs, const std::string& client_key, const aoc::items::InventorySnapshot& inventory) override {") &&
                has(relay, "server.sync_trader_sell_crate(cs, client_key, server.trader_back_of(inventory));"),
            "plot crate relay: GameServer's relay answers crate_onto_back with sync_trader_sell_crate, or the sink's default would tell no trader and no scaffold");
        // Which plot station makes a crate (the review of 2026-10-26): the one whose definition lists the recipe. The relay answers lists_recipe by net::station_class_lists over the starting places' station data,
        // or the sink's default (false) would make no crate anywhere; begin and finish ask it of a crate recipe before the bags.
        pin(has(relay, "bool lists_recipe(const Station& station, uint64_t recipe) override {") &&
                has(relay, "return aoc::net::station_class_lists(server.crafting_catalog(), server.crafting_recipes(), station.class_path, recipe);"),
            "plot crate relay: GameServer's relay answers lists_recipe with the station data's lists");
        const auto plot_begin = between(crafting, "void StationCraft::begin(ClientState& cs", "void StationCraft::interrupt(");
        const auto begin_asks = plot_begin.find("if (const auto why = crate_not_listed(*station, request.recipe)) return refuse(kCalloutNotMade, *why);");
        pin(begin_asks != npos && begin_asks > plot_begin.find("if (cs.crafting.pending)") && begin_asks < plot_begin.find("inventory = sink_.inventory(player->id);"),
            "plot crate: a 943 for a crate recipe the station does not list is refused before the bags are read");
        const auto finish_asks = plot_finish.find("if (const auto why = crate_not_listed(*station, request.recipe)) return refuse(kCalloutNotMade, \"when the craft was due, \" + *why);");
        pin(finish_asks != npos && finish_asks > plot_finish.find("sink_.dead(cs, client_key, \"finish a craft\", true)") && finish_asks < plot_finish.find("before = sink_.inventory(player->id);"),
            "plot crate: a crate recipe the station no longer lists when due is refused before the bags are read");
    }

    // A processing station's refused 943 is told through the same relay (docs/crafting-wire.md "Processing stations"): ProcessingJobs asks its IProcessingJobsSink, and the one relay object is handed to the
    // StationCraft and to the ProcessingJobs alike, so the pass-through pinned above is the one a queue's refusal takes -- with the jobs' interrupt of false, which test_processing_jobs holds for every refusal.
    {
        const auto built = between(server, "aoc::net::StationCraft& GameServer::station_craft() {", "return *station_craft_;");
        pin(count(built, "station_craft_.emplace(") == 1 && count(built, "processing_jobs_.emplace(") == 1 &&
                count(built, "equipment_service(), station_craft_relay_, kBackpackStorage.capacity);") == 2,
            "processing refusal: the jobs are built over the one relay the plot stations' refusals go through");
    }

    // A dead player's craft is refused as the world's stations refuse it (docs/crafting.md:1385-1386): no words, and a 174 ending the craft bar when the craft has one. The relay's `dead` is the world's own
    // check, GameServer::refused_while_dead (which logs it), and, when asked to, the one 174 every refusal of the world sends (send_interrupt_craft); it tells no callout of its own. That the stations ask it,
    // where and in what order, is held by test_station_craft, test_station_crate_pack and test_processing_jobs; this holds that the server's answer is the world's. A fee waits for the stored wallet the way
    // the world's flows do (crafting_stations.inl:778-780): `wallet_ready` is whether CharacterPersistence read it this session.
    {
        const auto dead = between(server, "bool GameServer::StationCraftRelay::dead(", "bool GameServer::StationCraftRelay::send_station_update(");
        pin(has(dead, "server.refused_while_dead(cs, client_key, what)") && has(dead, "if (interrupt) server.send_interrupt_craft(cs, client_key);"),
            "craft relay: a dead player is the world's refused_while_dead, and the 174 is the one send_interrupt_craft, sent only when asked for");
        pin(!has(dead, "send_trade_callout(") && !has(dead, "refuse_craft("), "craft relay: a dead player is told no words of the relay's own");
        const auto header = read_source(root / "src/net/game_server/game_server.h");
        pin(has(header, "bool wallet_ready(const std::string& character_id) override { return server.stored_.wallet_restored(character_id); }"),
            "craft relay: a fee waits for the wallet the way the world's flows do, CharacterPersistence::wallet_restored");
    }

    // A harbour pack's Glint fee is paid as a node crate's is (docs/trading.md "Packing a node's commodity crates"): by retail's rule, with change (world/glint_fee.h
    // plan_glint_payment, held against the three captured packs by test_glint_fee and against the harbour's own fee by test_harbour_crate_trade), not by the plan that
    // never made change. No test drives the two GameServer functions, so what they do with it is pinned here: the start asks the same plan and keeps it for the room check; the settle stores the change
    // with the takes and the crate (craft_equipped, `beside`), makes the change's outputs and the inventories its events are told between with the node pack's two functions
    // (net::crate_pack_store_args and net::stage_crate_pack, defined once in station_craft.cpp and driven by test_station_crate_pack), builds the Glint's Removes with
    // StorageEventReplies::removals and sends every group through send_storage_events, in the node crates' order: the materials, the Glint, the change, the 266, the crate.
    // That order is INFERRED for a harbour: no harbour pack was ever captured.
    {
        const auto start = between(harbours, "void GameServer::start_harbour_craft(", "\n}");
        pin(has(start, "aoc::world::plan_glint_payment(*inventory, glint_tiers, fee)"), "harbour start: the Glint fee is checked by the payment rule with change");

        // The room is asked at the 943, as a node pack's is (docs/crafting-wire.md "Room."; StationCraft::plan_crate calls the same function, net::crate_pack_room_refusal, in the same way): the fee's Glint payment is
        // KEPT (the settle pays by the same call), its takes ride the materials' into the dry run and its change is `beside` the crate -- the arguments craft_equipped is handed when the pack is due, built by
        // net::crate_pack_store_args -- and a store that would refuse is refused through the start's own `refuse` (a callout and a 174) after the fee and before the craft is marked pending, so nothing is pending,
        // taken or charged. The rule of the dry run is test_equipment_service's and test_station_crate_pack drives it for a node's pack; no test drives start_harbour_craft, so the call and its place are pinned here.
        constexpr auto npos = std::string_view::npos;
        const auto glint_kept = start.find("glint = aoc::world::plan_glint_payment(*inventory, glint_tiers, fee);");
        const auto room_asked = start.find("aoc::net::crate_pack_room_refusal(");
        const auto marked_pending = start.find("cs.harbour_craft = ClientState::HarbourCraft{");
        pin(glint_kept != npos && room_asked != npos && marked_pending != npos && glint_kept < room_asked && room_asked < marked_pending,
            "harbour start: the Glint payment is kept and the store asked for room, by the node pack's function, before the craft is marked pending");
        pin(!has(start, "if (!aoc::world::plan_glint_payment("), "harbour start: the Glint payment is not thrown away after the check");
        pin(has(start, "takes.insert(takes.end(), glint->takes.begin(), glint->takes.end());") &&
                has(start, "equipment_service(), *inventory, state.identity.class_name, takes, glint, plan.recipe->crate, plan.crate_quality))"),
            "harbour start: the dry run is handed the takes with the Glint's, the Glint payment for its change, and the crate at the plan's quality");
        pin(!has(start, "craft_equipped_refusal(") && !has(start, "session_takes") && !has(start, "craft_outputs_of(") && !has(start, "CraftOutput"),
            "harbour start: no dry run, no conversion of the takes and no change of its own -- the room is the node pack's net::crate_pack_room_refusal");
        const auto refusal = room_asked != npos && marked_pending != npos && room_asked < marked_pending ? start.substr(room_asked, marked_pending - room_asked) : std::string_view{};
        pin(has(refusal, "return refuse(no_room->callout, no_room->why);") && !has(refusal, "refuse_craft(") && !has(refusal, "send_trade_callout("),
            "harbour start: a pack the store would refuse is refused through the start's own `refuse`, with the callout and the store's words for the log from the shared function");

        const auto settle = between(harbours, "void GameServer::settle_harbour_craft(", "\n}");
        pin(has(settle, "glint = aoc::world::plan_glint_payment(*inventory, glint_tiers, craft.fee);"), "harbour pack: the Glint fee is paid by the payment rule with change");
        pin(!has(settle, "no change is made"), "harbour pack: the log does not say that no change is made");

        // The takes and the change ride the one stored step with the crate, built by the function the node pack's store call and its dry run use (net::crate_pack_store_args, which makes the change into outputs
        // with the one conversion a vendor's purchase uses as well).
        pin(has(settle, "const auto store_args = aoc::net::crate_pack_store_args(takes, glint);") && has(settle, "store_args.takes, plan.recipe->crate,") &&
                has(settle, "fdatetime_now_ticks(), store_args.change);") && settle.find("crate_pack_store_args(") < settle.find("craft_equipped("),
            "harbour pack: the takes and the change are the shared builder's, and go to the store that takes the Glint and makes the crate (craft_equipped, beside)");
        pin(!has(settle, "CraftOutput output;") && !has(settle, "session_takes") && !has(settle, "craft_outputs_of("), "harbour pack: no conversion of the takes or the change of its own");
        pin(count(settle, "equipment_service().") == 1, "harbour pack: one store call, none of its own for the change");

        // The events: the inventories they are told between are the node pack's stages (net::stage_crate_pack puts the Glint's stacks back into the materials' Removes and hands
        // over the Glint's takes), the Glint's Removes are StorageEventReplies::removals (one a take), and everything goes out through the one sender.
        pin(has(settle, "const auto stages = aoc::net::stage_crate_pack(made, glint);") && !has(settle, "with_takes_put_back(") && !has(settle, "without_made(") &&
                !has(settle, "has_glint_takes") && !has(settle, "StorageEventReplies::Take"),
            "harbour pack: the inventories its events are told between come from net::stage_crate_pack, no staging of its own");
        // The three groups of events a pack tells are built by the one craft builder (aoc::world::craft_storage_events, as the node pack's relay builds its two and every station's craft its own): the materials' Removes
        // and the crate's Add name the character (Inventory__aoc_inventory_CRAFT_item_Commodity_CRATE.txt:11, :15, :19, :23, :42), the change's Add nobody (:26-36), and the crate's Add carries the 943's transaction.
        // The function holds no ordering, no toast and no diff of its own: the builder's ordering and toast are test_recipe_craft's.
        pin(count(settle, "aoc::world::craft_storage_events(") == 3 &&
                has(settle, "craft_storage_events(replies, stages.before, stages.materials_taken, instigator, taken_ids, {}, \"\", toast)") &&
                has(settle, "craft_storage_events(replies, stages.removed, stages.with_change, \"\", {}, {}, \"\", toast)") &&
                has(settle, "craft_storage_events(replies, stages.with_change, stages.with_crate, instigator, {}, {made.item.id}, transaction, toast)"),
            "harbour pack: the materials' Removes, the change's Add and the crate's Add are built by craft_storage_events between the stages the node pack's are, the character the instigator of the first and the last");
        pin(has(settle, "const std::vector<std::string> taken_ids = aoc::world::craft_taken_ids(plan.takes);") && !has(settle, "taken_ids.push_back(") && !has(settle, "std::find(taken_ids"),
            "harbour pack: the materials' Removes are ordered by the plan's takes, the certificate last, through aoc::world::craft_taken_ids and no ordering loop of its own");
        pin(!has(settle, "stable_sort") && !has(settle, "toasted") && !has(settle, "replies.events(") && !has(settle, "loot_toast(*event") && !has(settle, "kLootRemoved"),
            "harbour pack: no ordering, no toast and no diff of its own beside craft_storage_events");
        pin(has(settle, "replies.removals(stages.before, stages.glint_takes, \"\")"), "harbour pack: the Glint's Removes are StorageEventReplies::removals, one a take");
        pin(count(settle, "send_storage_events(") == 1 && !has(settle, "ItemStorageEventCodec::encode(") && !has(settle, "kClientReceiveStorageEvent"),
            "harbour pack: every storage event goes out through send_storage_events, no second encoder and no second sender");
        const std::string_view groups = "send_group(materials_removed) && send_group(glint_removed) && send_group(change_added)";
        pin(has(settle, groups) && has(settle, "kClientShowCurrencyCallout") && has(settle, "send_group(crate_added)") && settle.find(groups) < settle.find("kClientShowCurrencyCallout") &&
                settle.find("kClientShowCurrencyCallout") < settle.find("send_group(crate_added)"),
            "harbour pack: the materials' Removes, the Glint's, the change's Add, the fee's 266, then the crate's Add");

        // The helpers are one function each: with_takes_put_back is defined in world/glint_fee.cpp (stage_crate_pack calls it, no pack has a copy); stage_crate_pack and
        // craft_outputs_of are defined in station_craft.cpp, called by the node pack and the harbour pack -- the conversion by a vendor's Glint purchase as well -- and copied by none.
        const auto crafting = read_source(root / "src/features/crafting/net/station_craft.cpp");
        const auto glint_fee = read_source(root / "src/world/glint_fee.cpp");
        pin(count(glint_fee, "InventorySnapshot with_takes_put_back(") == 1 && !has(crafting, "InventorySnapshot with_takes_put_back(") &&
                !has(harbours, "InventorySnapshot with_takes_put_back("),
            "Glint pack: with_takes_put_back is defined once, in glint_fee.cpp, and no pack has a copy");
        pin(count(crafting, "CratePackStages stage_crate_pack(") == 1 && count(crafting, "> craft_outputs_of(") == 1 && !has(harbours, "CratePackStages stage_crate_pack(") &&
                !has(harbours, "> craft_outputs_of("),
            "Glint pack: stage_crate_pack and craft_outputs_of are defined once, in station_craft.cpp, and the harbour pack has no copy");
        // The store's arguments and the room check of a pack are one function each as well: crate_pack_store_args and crate_pack_room_refusal are defined in station_craft.cpp, the node pack's plan_crate and
        // the harbour's start ask the room through the second, the dry run (craft_equipped_refusal) is asked once in the whole of the two files and the harbour has no copy of either.
        pin(count(crafting, "CratePackStoreArgs crate_pack_store_args(") == 1 && count(crafting, "> crate_pack_room_refusal(") == 1 && count(crafting, ".craft_equipped_refusal(") == 1 &&
                has(crafting, "crate_pack_room_refusal(inventory_, inventory, player.class_name, pack.plan.takes, pack.glint, recipe.crate, pack.plan.crate_quality)") &&
                !has(harbours, "CratePackStoreArgs crate_pack_store_args(") && !has(harbours, "> crate_pack_room_refusal(") && !has(harbours, "craft_equipped_refusal("),
            "Glint pack: crate_pack_store_args and crate_pack_room_refusal are defined once, in station_craft.cpp; the node pack and the harbour ask the room through the one, and the harbour has no dry run of its own");
        // A harbour pack pays the recipe's Adventuring XP as a node pack does (docs/trading.md "Packing a node's commodity crates", "Crafting XP"; INFERRED for both: retail follows the crate's Add with an XPTracker Adventuring
        // update but the captures hold totals only, and no harbour pack was ever captured): by the node pack's own member, StationCraft::grant_crate_experience (defined once, in station_craft.cpp, where finish_crate calls
        // it), ONCE, after the crate's Add is sent and the wallet, and only for a pack that went through -- every return of the settle is before the grant and none follows it. No test drives settle_harbour_craft, so the
        // call and its place are pinned here; the amount, the one grant and the refused packs that pay none are test_station_crate_pack's, through finish_crate.
        const auto crate_add_sent = settle.find("[&] { return described && send_group(crate_added); }");
        const auto wallet_sent = settle.find("replicate_wallet(cs, cs.addr, client_key, *now);");
        const auto xp_granted = settle.find("station_craft().grant_crate_experience(*plan.recipe, client_key, id, plan.crate_quality);");
        pin(count(settle, "grant_crate_experience(") == 1 && crate_add_sent != npos && wallet_sent != npos && xp_granted != npos && crate_add_sent < wallet_sent && wallet_sent < xp_granted,
            "harbour pack: the recipe's Adventuring XP is granted once, by StationCraft::grant_crate_experience, after the crate's Add is sent and the wallet");
        const auto before_xp = xp_granted != npos ? settle.substr(0, xp_granted) : std::string_view{};
        const auto after_xp = xp_granted != npos ? settle.substr(xp_granted) : std::string_view{};
        // The forms a refusal takes in the settle, read from the text before the grant: `return refuse(` (the lambda over refuse_craft), `return;` (the guards and the dead check), `refused_while_dead(` with its
        // `send_interrupt_craft(`, and a `catch`. Those are forbidden after the grant -- code, not the word "return", so a comment there that says "returned" cannot fail the pin.
        pin(has(before_xp, "return refuse(") && !has(after_xp, "return refuse(") && !has(after_xp, "return;") && !has(after_xp, "return false") && !has(after_xp, "refuse(") &&
                !has(after_xp, "refuse_craft(") && !has(after_xp, "refused_while_dead(") && !has(after_xp, "send_interrupt_craft(") && !has(after_xp, "catch (") && !has(after_xp, "catch("),
            "harbour pack: every refusal of the settle returns before the XP grant and none follows it, so a pack that is refused pays none");
        pin(!has(settle, "CraftExperience") && !has(settle, "amounts(") && !has(settle, "grant_experience("),
            "harbour pack: no XP rule of its own -- no amounts and no call to the sink beside the node pack's member");
        pin(count(crafting, "StationCraft::grant_crate_experience(") == 1 && has(crafting, "grant_crate_experience(*pack, client_key, player->id, crate.plan.crate_quality)") &&
                !has(crafting, "grant_crate_experience(experience_, recipes_"),
            "crate XP: StationCraft::grant_crate_experience is defined once, in station_craft.cpp, and the node pack calls it as the harbour pack does");
        // The Drop Crate button (docs/trading.md "The Drop Crate button: the 213 a pack sends"): a pack tells the client a 213 after its 266 and another after the crate's Add, the same slot, to a bar that lacks the button
        // (design generator:37-44). The node pack's order is test_station_crate_pack's, through finish_crate. The harbour's is INFERRED from it, and no test
        // drives the settle, so its order is pinned here: the 266, the crate's Add inside GameServer::bracket_crate_add (its first 213 before the Add and its second after: that order is test_actionbar_placement's), then the XP grant.
        const auto fee_callout = settle.find("kClientShowCurrencyCallout");
        const auto bracket = settle.find("bracket_crate_add(cs, cs.addr, client_key, id, [&] { return described && send_group(crate_added); })");
        pin(fee_callout != npos && bracket != npos && xp_granted != npos && fee_callout < bracket && bracket < xp_granted && count(settle, "bracket_crate_add(") == 1,
            "harbour pack: the 266, the crate's Add inside the Drop Crate bracket, then the XP grant");
        pin(!has(settle, "drop_crate_button(") && !has(settle, "tell_button") && !has(settle, "drop_crate_bar_slot(") && !has(settle, "save_actionbar(") && !has(settle, "stored_.bar(") && !has(settle, "slot_payload("),
            "harbour pack: no question of the button, no 213 and no bar rule of its own -- the pair is GameServer::bracket_crate_add's, which asks once so both 213s carry one slot");
        pin(count(crafting, "sink_.drop_crate_slot(") == 1 && count(crafting, "sink_.send_bar_slot(") == 1 && count(crafting, "bracket_with_drop_crate_button(") == 1 && !has(crafting, "tell_button") &&
                count(crafting, "DropCrateBracketed<bool> StationCraft::tell_crate_add(") == 1 && count(crafting, "tell_crate_add(") == 3,
            "a crate's Add -- the node pack's and a plot craft's -- asks the sink for the button once and sends through one call, inside the one bracket (StationCraft::tell_crate_add, defined once and called by the two)");
        // GameServer's two members behind the button are a question and a send. Retail stores nothing of the auto-grant (Kal Torhum's bar 36 minutes after the pack lacks the button), so neither pushes onto the stored bar,
        // sorts it or saves it; the question waits for the bar to have been read this session (an unread bar looks empty and the button would go over a real slot), as apply_automatic_bar_changes does for the skills.
        const auto button_question = between(server, "std::optional<aoc::protocol::emit::ActionbarSlot> GameServer::drop_crate_button(", "bool GameServer::send_drop_crate_button(");
        const auto button_send = between(server, "bool GameServer::send_drop_crate_button(", "aoc::net::DropCrateBracketed<bool> GameServer::bracket_crate_add(");
        pin(has(button_question, "stored_.actionbar_restored(character_id)") && has(button_question, "drop_crate_bar_slot(stored_.bar(character_id))") &&
                button_question.find("actionbar_restored(") < button_question.find("drop_crate_bar_slot("),
            "Drop Crate button: GameServer::drop_crate_button answers the rule on the stored bar, and only after checking that the bar was restored this session");
        pin(has(button_question, "aoc::net::drop_crate_bar_is_full(stored_.bar(character_id))") && has(button_question, "has no free slot for Drop Crate; the button is not sent") && !has(button_question, "kDropCrateLastSlot"),
            "Drop Crate button: a bar with no free slot for it logs one info line and sends none; the limit is aoc::net::drop_crate_bar_slot's, with no bank width of its own here");
        pin(!has(button_question, "save_actionbar(") && !has(button_question, "push_back(") && !has(button_question, "emplace_back(") && !has(button_question, "insert(") && !has(button_question, "std::sort(") &&
                !has(button_question, "erase("),
            "Drop Crate button: drop_crate_button neither pushes onto, sorts nor saves the stored bar -- retail stores nothing of the auto-grant");
        pin(has(button_send, "ActionbarCodec::slot_payload({slot}, true)") && has(button_send, "kClientReceiveActionbar") && !has(button_send, "save_actionbar(") && !has(button_send, "push_back(") &&
                !has(button_send, "stored_.bar(") && !has(button_send, "firing_slot("),
            "Drop Crate button: send_drop_crate_button sends the one slot as it is, bAutoGranted true, and touches no bar");
        const auto game_server_header = read_source(root / "src/net/game_server/game_server.h");
        const auto button_relay = between(game_server_header, "drop_crate_slot(const std::string& id) override", "// One wallet (develop-sync D1)");
        pin(has(button_relay, "return server.drop_crate_button(id);") && has(button_relay, "return server.send_drop_crate_button(cs, addr, client_key, slot);") && !has(button_relay, "stored_") &&
                !has(button_relay, "slot_payload("),
            "Drop Crate button: the node pack's sink forwards to GameServer's two members, the ones a harbour's pack calls, with no copy of the rule");
        // A store's refusal is told by ONE mapping, net::store_refusal_callout (declared in station_craft.h, defined once in station_craft.cpp, where the node pack's finish_crate and net::crate_pack_room_refusal call it): the harbour's
        // start tells the dry run's words by that function, which the node pack's plan_crate asks as well, and the settle the exception the store throws when the pack is due (a bag filled within the 3 s), so the no-room words
        // and the pack's own are written in one place and neither site holds a test of its own for them. The settle's DatabaseError is a failure of the database, no verdict of the store's: it says the pack's words directly, as
        // finish_crate does. The mapping's cases are test_station_crate_pack's.
        pin(has(refusal, "return refuse(no_room->callout, no_room->why);") && !has(start, "\"room\"") && !has(start, "\"full\"") && !has(start, "could not pack the crate") && !has(start, "store_refusal_callout(") &&
                has(crafting, "return aoc::world::StationCraftRefusal{store_refusal_callout(*no_room), \"the store would refuse the pack: \" + *no_room};"),
            "harbour start: the store's refusal is told by net::crate_pack_room_refusal, whose callout is net::store_refusal_callout's, with no room/full test and no words of its own here");
        pin(has(settle, "return refuse(aoc::net::store_refusal_callout(ex.what()), std::string(\"the inventory refused the pack: \") + ex.what());") && !has(settle, "\"room\"") && !has(settle, "\"full\""),
            "harbour pack: the store's refusal when the pack is due is told by net::store_refusal_callout, with no room/full test of its own");
        // A vendor's Glint purchase pays as a crate's fee does (docs/trading.md "TaxVouchers"): its takes and its change are world::plan_glint_payment's, the one reading of the
        // rule (GlintPayment, world/glint_fee.h) over the stacks held, with no held count, take listing or change split of its own beside it. The Removes and Adds it sends are
        // the difference between the bags before and after the one stored step (send_trade_storage_events), so the order and split of the takes never reach the wire.
        const auto glint_buy = between(vendors_src, "bool GameServer::buy_with_glint(", "/// 685 `ServerHandleVendorTransaction`, Sell");
        pin(has(glint_buy, "aoc::world::plan_glint_payment(*inventory, glint, total)") && has(glint_buy, "payment->takes") && has(glint_buy, "payment->change"),
            "Glint purchase: the items and the change come from world::plan_glint_payment, the rule the crate fees are paid by");
        pin(!has(glint_buy, "GlintPayment::plan(") && !has(glint_buy, "payment->take[") && !has(glint_buy, "std::vector<uint64_t> held"),
            "Glint purchase: no held count and no count rule of its own");
        pin(!has(glint_buy, "take_from") && !has(glint_buy, "takes.push_back({stack.id"), "Glint purchase: no take listing of its own, stack by stack");
        pin(!has(glint_buy, "split_glint(") && !has(glint_buy, "size_t top"), "Glint purchase: no change split of its own, nor a highest tier taken to split by");
        pin(has(glint_buy, "aoc::net::craft_outputs_of(payment->change)") && !has(glint_buy, "CraftOutput output;"),
            "Glint purchase: the change is made into outputs by net::craft_outputs_of, not by a loop of its own");
        // The order of the sends is a node crate's pack (design generator:24-39; INFERRED for a vendor, none is captured with change): the
        // Glint's Removes and the change's Adds (before -> with_change), the 266, then the goods' Adds (with_change -> after). The change told after the 266, with the goods, is the order this replaced.
        const auto removes = glint_buy.find("made.before, with_change, EventType::Remove)");
        const auto change_adds = glint_buy.find("made.before, with_change, EventType::Add)");
        const auto callout = glint_buy.find("emit::VendorCodec::kClientShowCurrencyCallout");
        const auto goods_adds = glint_buy.find("with_change, made.inventory, EventType::Add)");
        pin(removes != npos && change_adds != npos && callout != npos && goods_adds != npos && removes < change_adds && change_adds < callout && callout < goods_adds,
            "Glint purchase: the Removes and the change's Adds go before the 266 and the goods' Adds after it, as the crate pack's do");
        // A send the client did not get ends the sends after it, as the node pack's finish_crate and the harbour's settle chain theirs: the change's Adds and the goods' Adds go only while `sent` holds. The change takes the
        // cell a whole stack's Remove empties (the takes' cells count as free), so an Add sent after a Remove that never went lands in a cell the client still shows full. The 266 goes whatever came before, its result only logged.
        pin(has(glint_buy, "if (sent) sent = send_trade_storage_events(cs, addr, client_key, state, made.before, with_change, EventType::Add);") &&
                has(glint_buy, "if (sent) sent = send_trade_storage_events(cs, addr, client_key, state, with_change, made.inventory, EventType::Add);") && !has(glint_buy, "&& sent;"),
            "Glint purchase: the change's Adds and the goods' Adds are sent only while every send before them went, as the crate packs' are");
        pin(has(glint_buy, "aoc::items::EquipmentService::CraftResult{goods_made, made.before, made.inventory}.without_made()") && count(glint_buy, "send_trade_storage_events(") == 3 &&
                !has(glint_buy, "made.before, made.inventory, EventType::"),
            "Glint purchase: the bags between the change and the goods are the stored step's without the goods, and no send tells before -> after whole");
        // Which of the stacks made are the goods is net::goods_made_of's (station_craft.cpp, driven over the real store by test_station_crate_pack): the purchase calls it with the change it appended to the outputs, and keeps
        // no walk of its own over `made.made` -- the loop it had was a tail assumption nothing held.
        pin(has(glint_buy, "const auto goods_made = aoc::net::goods_made_of(made.made, change_outputs);") && !has(glint_buy, "change_left") && !has(glint_buy, "made.made[") && !has(glint_buy, "made.made.begin()"),
            "Glint purchase: the goods are split from the change by net::goods_made_of, not by a loop of its own over the stacks made");
        pin(glint_buy.find("goods_made_of(") != npos && glint_buy.find("goods_made_of(") < glint_buy.find("CraftResult{goods_made,"),
            "Glint purchase: the goods are split off before the bags between the change and the goods are made of them");
    }

    // A crate MADE onto the back or PICKED UP from the ground has its Add bracketed by the Drop Crate button's 213 (docs/trading.md "The Drop Crate button", "Where the pair goes"; captured at the node pack and the pickup,
    // INFERRED for the harbour's, the outpost's, a crafted crate, a trader's packed purchase and a quest's crate), and the bracket is written once: aoc::net::bracket_with_drop_crate_button
    // (net/character/actionbar_placement.h; its order and its failures are test_actionbar_placement's), which the node pack reaches through its sink (pinned above) and every GameServer site through
    // GameServer::bracket_crate_add. No test drives these sites (GameServer needs a database), so they are pinned here: ONE bracket at the site, around the Add and no other send, and neither a question of the button nor
    // a 213 of its own. A crate TAKEN OUT of a container (a mule, a caravan, a boat's tank, a fish's catch, a warehouse) has none: KT pkt791, probe P4, pinned below. A game master's `!givecrate` (both forms),
    // `!harbour crate` and `!takecrate` use none, and a Remove is no crate's Add.
    {
        constexpr auto npos = std::string_view::npos;
        const auto wrapper = between(server, "aoc::net::DropCrateBracketed<bool> GameServer::bracket_crate_add(", "std::vector<aoc::protocol::emit::SkillReplicationCodec::RecordKey>");
        // `drop_crate_button(` is also the tail of the two names that contain it, so those two are taken off the count: what is left are the asks, and there is one, for the character.
        pin(has(wrapper, "return aoc::net::bracket_with_drop_crate_button(") &&
                count(wrapper, "drop_crate_button(") - count(wrapper, "send_drop_crate_button(") - count(wrapper, "bracket_with_drop_crate_button(") == 1 &&
                has(wrapper, "drop_crate_button(character_id)") && has(wrapper, "send_drop_crate_button(cs, addr, client_key, slot)") &&
                has(wrapper, ", add);") && !has(wrapper, "save_actionbar(") && !has(wrapper, "stored_.bar(") && !has(wrapper, "slot_payload("),
            "crate Add bracket: GameServer::bracket_crate_add hands the one answer of drop_crate_button and the one send to the helper with the Add, and keeps no rule and no store of its own");
        pin(count(server, "send_drop_crate_button(") == 2 && count(server, "bracket_with_drop_crate_button(") == 1,
            "crate Add bracket: send_drop_crate_button is defined once and called once, by the wrapper, and game_server.cpp calls the helper once");
        // One bracket at the site, around the Add: the site neither asks for the button nor sends a 213 itself.
        const auto brackets = [](std::string_view site, std::string_view call) {
            return count(site, "bracket_crate_add(") == 1 && has(site, call) && !has(site, "drop_crate_button(") && !has(site, "send_bar_slot(") && !has(site, "slot_payload(") &&
                   !has(site, "drop_crate_bar_slot(") && !has(site, "save_actionbar(") && !has(site, "tell_button");
        };
        const auto crate_drop = read_source(root / "src/net/game_server/crate_drop.cpp");
        const auto stations = read_source(root / "src/net/game_server/crafting_stations.cpp");
        const auto caravans = read_source(root / "src/net/game_server/caravans.cpp");
        const auto stories = read_source(root / "src/net/game_server/story_quests.cpp");
        const auto warehouses = read_source(root / "src/net/game_server/warehouse.inl");

        // The crate pickup (captured: probe P2, the 110858 PICKUP capture, pkt167 and pkt168): the 213, the Add, the 213, then the close, the pawn and the IC's lock; no 266.
        const auto pickup = between(crate_drop, "void GameServer::finish_crate_pickup(", "\n}");
        pin(brackets(pickup, "bracket_crate_add(cs, cs.addr, client_key, id, [&] { return send_trade_storage_events(cs, cs.addr, client_key, *state, grant.before, grant.inventory); }).added"),
            "crate pickup: the crate's Add is bracketed once, with no question and no 213 of its own");
        const std::string_view channel_close = "send_crate_channeling(cs, client_key, *crate, emit::CargoActorCodec::kChannelFinished);";
        const auto pickup_bracket = pickup.find("bracket_crate_add(");
        const auto pickup_close = pickup_bracket != npos ? pickup.find(channel_close, pickup_bracket) : npos;
        pin(pickup_bracket != npos && pickup_close != npos && count(pickup, channel_close) == 2 && pickup.find(channel_close) < pickup_bracket && pickup.find("place_equipped(") < pickup_bracket &&
                pickup_close < pickup.find("ic_pickup_lock("),
            "crate pickup: the refusal's close comes before the bracket, and the pickup's own close, then the IC's lock, after it -- the pair is the Add's, the close follows");
        pin(!has(pickup, "kClientShowCurrencyCallout") && !has(pickup, "send_currency_callout("), "crate pickup: no 266, the pickup has none");

        // The outpost's pack: the removes, the 266, then the 213, the crate's Add, the 213.
        const auto outpost_pack = between(stations, "void GameServer::settle_station_craft(", "\n}");
        pin(brackets(outpost_pack, "bracket_crate_add(cs, cs.addr, client_key, id, [&] { return described && send_all(adds); }).added") && outpost_pack.find("send_all(removes)") < outpost_pack.find("kClientShowCurrencyCallout") &&
                outpost_pack.find("kClientShowCurrencyCallout") < outpost_pack.find("bracket_crate_add("),
            "outpost pack: the Removes, the 266, then the crate's Add inside the bracket, once");
        // :1179, a profession station's craft whose recipe makes a crate (the Winstead lumber crate, pkt991, the Bonfire Trade Outpost's, pkt943): only a craft that made a crate has the bracket.
        const auto fast = between(stations, "void GameServer::settle_fast_craft(", "\n}");
        pin(brackets(fast, "described = crate ? bracket_crate_add(cs, cs.addr, client_key, id, send_adds).added : send_adds();") && has(fast, "const auto send_adds = [&] { return described && send_all(adds); };") &&
                fast.find("kClientShowCurrencyCallout") < fast.find("bracket_crate_add(") &&
                has(fast, "aoc::world::fast_craft_output(output.item, output.count, output.quality, output.crate, tool_slot)"),   // a crate: CargoHold, equip_only (test_output_capacity)
            "profession craft: a craft that made a crate has its Adds bracketed once, after the 266; any other craft sends them as before");

        // A trader's packed purchase.
        const auto trader_purchase = between(trading, "void GameServer::handle_vendor_purchase(", "/// The trade's GM commands (docs/chat-commands.md)");
        pin(brackets(trader_purchase, "pack ? bracket_crate_add(cs, addr, client_key, id, send_adds).added : send_adds()") &&
                has(trader_purchase, "const auto send_adds = [&] { return send_trade_storage_events(cs, addr, client_key, *state, before, after); };") &&
                trader_purchase.find("kClientShowCurrencyCallout") < trader_purchase.find("bracket_crate_add("),
            "trader purchase: a packed purchase has its Adds bracketed once, after the 266; an unpacked one sends them as before");
        pin(count(trading, "bracket_crate_add(") == 1,
            "trade: only the packed purchase brackets an Add -- the mule's unload and !givecrate, a game master's, send no 213");

        // A crate TAKEN OUT of a container sends no 213 (KT's warehouse take, pkt791, probe P4: no 213 while his stored bar lacked the button; docs/trading.md "The Drop Crate button", "Where the pair goes"). The five
        // functions send their Add as they did before the bracket: a mule's unload, a caravan's or the Pack Crates box's, a boat's tank, a fish's crate, a warehouse's crate tab (the guild bank shares that function).
        // Each slice must hold the function's own send as well, so a slice that came up empty cannot pass for one that is clean.
        const auto mule = between(trading, "void GameServer::unload_saddle_bag(", "// ---- M4: selling a crate");
        const auto caravan = between(caravans, "bool GameServer::caravan_announce_back_change(", "// ---- Collect Cargo");
        const auto tank_take = between(boats, "// Out of the tank onto the back.", "spdlog::info(\"[Boat] {} takes {} out of the tank in {} of {} onto the back\"");
        const auto fish = between(fishing, "bool GameServer::sport_fishing_corpse_take(", "corpse->slots.clear();");
        const auto warehouse = between(warehouses, "bool warehouse_send_inventory_events(", "    return true;\n}");
        const auto sends_no_pair = [](std::string_view site, std::string_view own_send) {
            return has(site, own_send) && !has(site, "bracket_crate_add(") && !has(site, "send_drop_crate_button(") && !has(site, "drop_crate_button(") && !has(site, "bracket_with_drop_crate_button(");
        };
        pin(sends_no_pair(mule, "send_trade_storage_events(cs, cs.addr, client_key, state, grant.before, grant.inventory)") &&
                sends_no_pair(caravan, "send_storage_change(cs, cs.addr, client_key, change.before, change.after, instigator, \"Caravan\")") &&
                sends_no_pair(tank_take, "send_trade_storage_events(cs, addr, client_key, state, grant.before, grant.inventory)") &&
                sends_no_pair(fish, "send_trade_storage_events(cs, cs.addr, client_key, *state, grant.before, grant.inventory)") &&
                sends_no_pair(warehouse, "send_trade_storage_events(*cs, cs->addr, key, *state, change.first, change.second)"),
            "crate taken out of a container (a mule, a caravan, a boat's tank, a fish's catch, a warehouse): its Add goes as before, with no bracket_crate_add and no Drop Crate 213 (KT pkt791, probe P4)");

        // A quest's crate: the one given alone, and the one that comes with a whole reward.
        const auto story_crate = between(stories, "std::string GameServer::give_story_crate(", "sync_trader_sell_crate(cs, client_key, trader_back_of(grant.inventory));");
        pin(brackets(story_crate, "bracket_crate_add(cs, cs.addr, client_key, state.identity.id, [&] { return send_trade_storage_events(cs, cs.addr, client_key, state, grant.before, grant.inventory); }).added"),
            "quest crate: the crate's Add is bracketed once");
        const auto story_whole = between(stories, "std::optional<std::string> GameServer::give_story_reward_whole(", "said = items + (crate ? \" given (the crate on the back)\" : \" given\");");
        pin(brackets(story_whole, "crate ? bracket_crate_add(cs, cs.addr, client_key, state.identity.id, send_adds).added : send_adds()") &&
                has(story_whole, "const auto send_adds = [&] { return send_trade_storage_events(cs, cs.addr, client_key, state, made.before, made.inventory); };"),
            "quest reward: a reward with a crate has its Adds bracketed once, one without sends them as before");
    }

    // A Crate Packing outpost's pack (settle_station_craft, crafting_stations.inl) tells its events by the one craft builder, as the node pack's relay, the harbour's pack and every profession
    // station's craft do (aoc::world::craft_storage_events, settle_fast_craft the pattern): the Removes of the materials in the plan's takes' order, then the crate's Add with the 943's
    // transaction, the character the instigator, the toast saying the count moved. The function holds no ranking, no toast and no diff of its own: the builder's ordering, toast and
    // transaction are test_recipe_craft's (the outpost's own packs bit for bit, and CoA's partial take and crate through the one call this function makes).
    {
        const auto stations = read_source(root / "src/net/game_server/crafting_stations.cpp");
        const auto settle = between(stations, "void GameServer::settle_station_craft(", "\n}");
        pin(count(settle, "aoc::world::craft_storage_events(") == 1 && has(settle, "made.before, made.inventory, instigator, taken_ids, made_ids,") &&
                has(settle, "transaction, [this](const emit::PlainItemWireState& item, uint8_t type) { return loot_toast(item, type); });"),
            "outpost pack: the materials' Removes and the crate's Add are built by one craft_storage_events call, the character the instigator and the 943's transaction on the crate's Add");
        pin(has(settle, "const std::vector<std::string> taken_ids = aoc::world::craft_taken_ids(plan.takes);") && !has(settle, "taken_ids.push_back(") && !has(settle, "std::find(taken_ids") &&
                has(settle, "made_ids{made.item.id}") && has(settle, "made_ids.push_back(item.id);"),
            "outpost pack: the Removes are ranked by the plan's takes through aoc::world::craft_taken_ids (each stack once, no loop of its own), the Adds by the crate and then what was made beside it");
        pin(!has(settle, "stable_sort") && !has(settle, ".events(") && !has(settle, "loot_toast(*event") && !has(settle, "kLootRemoved") && !has(settle, "transaction_ids"),
            "outpost pack: no ranking, no diff, no toast and no transaction of its own beside craft_storage_events");
        // A store's refusal when the pack is due is told by net::store_refusal_callout (the node's and the harbour's mapping): bags with no room hear the no-room words, the rest "The station could
        // not pack the crate.". The DatabaseError arm before it is the database's failure, no verdict of the store's, and says the pack's words directly. The fast craft's taken slot ("Only one crate may
        // be carried.") is the plan's here: world::plan_station_craft refuses a crate on the back first, against the bags settle_station_craft has just read.
        constexpr auto npos = std::string_view::npos;
        const auto database_error = settle.find("catch (const aoc::storage::pg::DatabaseError& ex)");
        const auto store_refusal = settle.find("aoc::net::store_refusal_callout(ex.what())");
        pin(database_error != npos && store_refusal != npos && database_error < store_refusal && count(settle, "could not pack the crate") == 1 && !has(settle, "\"room\"") && !has(settle, "\"full\""),
            "outpost pack: the store's refusal when the pack is due is told by net::store_refusal_callout, with no room/full test and no 'could not pack' of its own after the DatabaseError arm");
    }

    // A profession station's craft (settle_fast_craft, crafting_stations.inl) ranks its Removes by the same function the packs do: the instance ids of the plan's takes, each stack once, in the order
    // the plan first takes from it (aoc::world::craft_taken_ids, held by test_recipe_craft), handed to the one craft builder; the made ids stay the loop over what was made.
    {
        const auto stations = read_source(root / "src/net/game_server/crafting_stations.cpp");
        const auto settle = between(stations, "void GameServer::settle_fast_craft(", "\n}");
        pin(has(settle, "const std::vector<std::string> taken_ids = aoc::world::craft_taken_ids(plan.takes);") && !has(settle, "taken_ids.push_back(") && !has(settle, "std::find(taken_ids") &&
                has(settle, "made_ids.push_back(item.id);") && has(settle, "instigator, taken_ids, made_ids,"),
            "station craft: the Removes are ranked by the plan's takes through aoc::world::craft_taken_ids (each stack once, no loop of its own) and handed to craft_storage_events");
    }

    // A processing job's start (start_processing_job, processing_jobs.inl) ranks its Removes by the same function, over the plan's takes, and tells no Add of a craft (`made` empty, the job's items come at the claim).
    {
        const auto jobs = read_source(root / "src/net/game_server/processing_jobs.cpp");
        const auto start = between(jobs, "void GameServer::start_processing_job(", "void GameServer::refuse_processing_request(");
        pin(has(start, "const std::vector<std::string> taken_ids = aoc::world::craft_taken_ids(plan.takes);") && !has(start, "taken_ids.push_back(") && !has(start, "std::find(taken_ids") &&
                has(start, "instigator, taken_ids, {}, \"\","),
            "processing job: the Removes are ranked by the plan's takes through aoc::world::craft_taken_ids (each stack once, no loop of its own) and handed to craft_storage_events");
    }

    // A processing job's Duration carries the crafter's Processing Speed (docs/crafting.md "Processing Speed (2026-10-31)"). The factor's rule and the town and plot benches' queue are held by
    // test_artisan_rating and test_processing_jobs; GameServer needs a live database, so these pin that the starting places' queue (start_processing_job) and the benches' switch read it,
    // under AOC_PROCESSING_SPEED, into the one Duration the job stores: at the starting places develop's processing_rating_effects' Time factor (9fe12b877), at the benches the station
    // recipe's own DurationFormula on the crafter's sheet.
    {
        const auto jobs = read_source(root / "src/net/game_server/processing_jobs.cpp");
        const auto start = between(jobs, "void GameServer::start_processing_job(", "void GameServer::refuse_processing_request(");
        pin(has(start, "const auto effects = processing_rating_effects(id, recipe, plan.quality);") &&
                has(start, "const double time_factor = processing_speed_on() ? effects.time_factor : 1.0;") &&
                has(start, "job.duration = aoc::world::processing_duration(recipe, request.quantity, settings.processing_time_scale, time_factor);") &&
                count(start, "processing_duration(") == 1 && count(start, "job.duration =") == 1,
            "processing job: the starting places' Duration is processing_duration times the crafter's Time factor (processing_rating_effects), under the switch, set once");
        const auto artisan = read_source(root / "src/net/game_server/artisan_xp.cpp");
        const auto on = between(artisan, "bool GameServer::processing_speed_on() {", "double GameServer::crafting_quality_bonus(");
        pin(has(on, "aoc::config::dev_settings::choice(\"AOC_PROCESSING_SPEED\") != \"off\""),
            "processing_speed_on: on unless AOC_PROCESSING_SPEED is off");
        const auto bench = between(server, "aoc::net::StationCraft& GameServer::station_craft() {", "return *station_craft_;");
        pin(has(bench, "processing_jobs_->set_processing_speed(processing_speed_on());"),
            "station_craft: the town and plot benches' queue reads the crafter's Processing Speed under the same switch");
        // And their rolls read the crafter's Processing Quantity and Rarity by the starting places' own reading (docs/crafting.md
        // "Processing ratings at every station"): develop's processing_rating_effects hands its sheet to the one pure reader the
        // benches call, so a Novice station and an Apprentice or higher one cannot read them apart.
        const auto effects = between(artisan, "aoc::world::ProcessingRatingEffects GameServer::processing_rating_effects(", "bool GameServer::bench_processing_ratings_on() {");
        pin(has(effects, "return aoc::world::processing_rating_effects_on(*design, *xp, std::move(*input), quality);") &&
                !has(effects, "artisan_sibling_formula(") && !has(effects, "aoc::stats::StatSheet sheet("),
            "processing_rating_effects: the starting places read the ratings through world::processing_rating_effects_on, with no reading of their own");
        const auto ratings_on = between(artisan, "bool GameServer::bench_processing_ratings_on() {", "std::string GameServer::artisan_xp_factor_text(");
        pin(has(ratings_on, "aoc::config::dev_settings::choice(\"AOC_BENCH_PROCESSING_RATINGS\") != \"off\""),
            "bench_processing_ratings_on: on unless AOC_BENCH_PROCESSING_RATINGS is off");
        pin(has(bench, "processing_jobs_->set_processing_ratings(bench_processing_ratings_on());"),
            "station_craft: the town and plot benches' rolls read the crafter's Processing Quantity and Rarity under their switch");
    }

    // An automatic skill's bar place (hotbar_slot_for) walks to the next free slot through aoc::net::free_bar_slot, the one walk of the bar (net/character/actionbar_placement.h, held by
    // test_actionbar_placement); it keeps no loop over the bar of its own, and the hinted bank and slot are the walk's start.
    {
        const auto hotbar = between(server, "GameServer::hotbar_slot_for(", "bool GameServer::apply_automatic_bar_changes(");
        pin(has(hotbar, "slot.slot = aoc::net::free_bar_slot(bar, slot.bank, slot.slot);") && !has(hotbar, "std::any_of") && !has(hotbar, "++slot.slot"),
            "hotbar_slot_for: the next free slot comes from aoc::net::free_bar_slot, starting at the hinted bank and slot, with no walk of its own");
        pin(has(server, "#include \"net/character/actionbar_placement.h\""), "game_server.cpp includes the bar's placement rules");
    }

    // The Rowboat goes with its owner (BP_RowBoatBase bDestroyIfCreatureOwnerInvalid, docs/boats.md "Rowboat cleanup"):
    // a death puts it away (a ship's rider only gets off), every teleport -- they all end in EmberspringService's
    // sink_.teleported -- puts it away, and the boat's settle looks for its item.
    {
        const auto death = between(server, "void GameServer::settle_player_death(", "\nvoid GameServer::");
        pin(has(death, "cs.active_boat->kind == aoc::net::BoatKind::Rowboat)\n        rowboat_put_away(cs, client_key, \"its owner died\");") &&
                has(death, "else if (state->dead) boat_dismount(cs, client_key, \"its rider died\");"),
            "settle_player_death: a dead owner's Rowboat is put away, a ship's dead rider gets off");
        const auto header = read_source(root / "src/net/game_server/game_server.h");
        const auto relay = between(header, "struct EmberspringRelay", "EmberspringRelay emberspring_relay_");
        pin(has(relay, "server.trade_service_.teleported(client_key);") && has(relay, "server.boats_teleported(client_key);"),
            "EmberspringRelay::teleported: a teleport puts the owner's Rowboat away");
        const auto settle = between(boats, "void GameServer::settle_boats(", "\nvoid GameServer::rowboat_check_item(");
        pin(has(settle, "rowboat_check_item(cs, client_key, now);"), "settle_boats: the Rowboat looks for its item");
        const auto check = between(boats, "void GameServer::rowboat_check_item(", "\n}");
        pin(has(check, "aoc::net::rowboat_item_held(*inventory, boat.vehicle_guid)") &&
                has(check, "rowboat_put_away(cs, client_key, \"its item left its owner\");") &&
                has(check, "catch (const std::exception& ex)"),
            "rowboat_check_item: an unread inventory keeps the boat, an item gone puts it away");
        const auto moved = between(boats, "void GameServer::boats_teleported(", "\n}");
        pin(has(moved, "BoatKind::Rowboat") &&
                has(moved, "rowboat_put_away(*cs, client_key, \"its owner was moved away\", cs->position_current ? &*cs->position_current : nullptr);") &&
                has(moved, "rowboat_owner_moved_away(*cs->position_current, cs->active_boat->where, kMountDesummonDistanceCm)"),
            "boats_teleported: only a Rowboat is put away, only past the left-behind distance, its rider set down at the "
            "teleport's destination");
        pin(has(death, "if (state->dead) cancel_deploy_preview(cs, client_key, state->identity.name, \"its owner died\");"),
            "settle_player_death: a death ends a deploy preview and its Deploy_Vehicle cast");
    }

    // A vendor purchase's node tax reaches the vendor node's treasury (docs/node-taxes.md "Treasury"; round 11, bug 11: "General
    // Vendors ... do not generate tax income"): the credit is the companion of the goods and the coin, as a station's fee and a
    // marketplace sale's tax are, planned by NodePlots::creditable before and adopted only after the commit, and the switch is read.
    {
        const auto vendors = read_source(root / "src/net/game_server/vendors.cpp");
        const auto buy = between(vendors, "bool GameServer::buy_from_vendor(", "bool GameServer::buy_with_glint(");
        const auto store = between(buy, "left = stored_.store_with_money(", "} catch (const aoc::storage::pg::DatabaseError& ex) {");
        pin(has(store, "{{copper, -static_cast<int64_t>(total), {aoc::storage::pg::MoneyReason::VendorBuy}}}") &&
                has(store, "treasury = aoc::storage::pg::NodePlotStore::credit_copper("),
            "vendor purchase: the treasury's credit rides in the transaction of the goods and the coin");
        // The money ledger (migration 131): the coin is a vendor_buy row, the tax a vendor_tax row naming the buyer; both legs run in the one
        // transaction above, so they share one transfer (test_money_ledger_db: one transaction, one transfer).
        pin(has(store, "aoc::storage::pg::MoneyReason::VendorTax, aoc::storage::pg::PartyKind::Character, id") &&
                !has(store, "MoneyReason::VendorBuy, aoc::storage::pg::PartyKind"),
            "vendor purchase: the coin is a vendor_buy row with no other side and the tax a vendor_tax row naming the buyer");
        pin(has(buy, "charged.to_treasury(tier, treasury_income(), aoc::config::dev_settings::flag(\"AOC_VENDOR_TAX_TREASURY\"))") &&
                has(buy, "node_plots_->creditable(node, to_treasury)"),
            "vendor purchase: the cart's tax in copper (a Node_Currency cart's at config/trade.json's rate), behind AOC_VENDOR_TAX_TREASURY, capped by what the treasury can take");
        pin(count(buy, "node_plots_->adopt_copper(node, treasury);") == 1 &&
                buy.find("node_plots_->adopt_copper(node, treasury);") > buy.rfind("} catch (const std::exception& ex) {"),
            "vendor purchase: the treasury in memory takes the stored total only after the commit");
        pin(has(buy, "charged.add(unit, line.quantity);") && !has(buy, "total += "),
            "vendor purchase: the charge and its tax are one sum (VendorPricing::Cart)");
        // Round 18 bugs 5 and 14: a Glint cart's tax (the Citizenship Manager's TaxVouchers) reaches the treasury too, at config/trade.json's rate for the tier,
        // as the companion of the one inventory save that takes the Glint and makes the goods; memory takes the stored total only after the commit.
        pin(has(buy, "buy_with_glint(cs, addr, client_key, state, *vendor, tier, total, charged.tax, bought, outputs)"),
            "vendor purchase: a Glint cart hands its tax to the Glint purchase");
        const auto glint = between(vendors, "bool GameServer::buy_with_glint(", "/// 685 `ServerHandleVendorTransaction`, Sell");
        const auto glint_store = between(glint, "const auto store = [&] {", "} catch (const std::exception& ex) {");
        pin(has(glint, "treasury_income().copper_of(tier, tax)") && has(glint, "aoc::config::dev_settings::flag(\"AOC_VENDOR_TAX_TREASURY\")") &&
                has(glint, "node_plots_->creditable(node, to_treasury)"),
            "Glint purchase: the tax at the Glint tier's copper rate, behind AOC_VENDOR_TAX_TREASURY, capped by what the treasury can take");
        pin(has(glint_store, "postgres_inventory().with_companion(") &&
                has(glint_store, "aoc::storage::pg::MoneyReason::VendorTax, aoc::storage::pg::PartyKind::Character, id"),
            "Glint purchase: the treasury's credit is the companion of the save that takes the Glint and makes the goods, a vendor_tax row naming the buyer");
        pin(count(glint, "node_plots_->adopt_copper(node, treasury);") == 1 &&
                glint.find("node_plots_->adopt_copper(node, treasury);") > glint.find("} catch (const std::exception& ex) {"),
            "Glint purchase: the treasury in memory takes the stored total only after the commit");

        // #1404: Artisan Commodity Vendors stamp their outpost node as AssociatedNode and charge VendorPricing::buy_unit
        // with vendor_node_tax_percent, crediting the outpost node's treasury in the same transaction behind AOC_VENDOR_TAX_TREASURY.
        const auto stamp = between(trading, "bool GameServer::stamp_trader(", "\n}");
        pin(has(stamp, "aoc::world::stamp_trader_placement(placement, trade_catalog(), trader_ic_variant())"),
            "trader stamp: delegates to world::stamp_trader_placement (sets AssociatedNode to outpost->node)");
        const auto trader_buy = between(trading, "void GameServer::handle_vendor_purchase(", "/// The trade's GM commands (docs/chat-commands.md)");
        const auto trader_store = between(trader_buy, "left = stored_.store_with_money(", "} catch (const std::exception& ex) {");
        pin(has(trader_buy, "vendor_catalog().buy_modifier(money_tier)") &&
                has(trader_buy, "vendor_node_tax_percent(outpost->node, id)") &&
                has(trader_buy, "aoc::world::VendorPricing::buy_unit(") &&
                has(trader_buy, "charged.add("),
            "trader purchase: prices certificates via VendorPricing::buy_unit with Money buy_modifier and outpost node tax");
        pin(has(trader_buy, "charged.to_treasury(money_tier, treasury_income(), aoc::config::dev_settings::flag(\"AOC_VENDOR_TAX_TREASURY\"))") &&
                has(trader_buy, "node_plots_->creditable(node, to_treasury)") &&
                has(trader_store, "aoc::storage::pg::MoneyReason::OutpostBuy") &&
                has(trader_store, "treasury = aoc::storage::pg::NodePlotStore::credit_copper(") &&
                has(trader_store, "aoc::storage::pg::MoneyReason::VendorTax, aoc::storage::pg::PartyKind::Character, id"),
            "trader purchase: credits outpost node treasury inside the purchase transaction behind AOC_VENDOR_TAX_TREASURY");
        pin(count(trader_buy, "node_plots_->adopt_copper(node, treasury);") == 1 &&
                trader_buy.find("node_plots_->adopt_copper(node, treasury);") > trader_buy.rfind("} catch (const std::exception& ex) {"),
            "trader purchase: adopts the treasury credit in memory only after the commit");
    }

    // Round 18 bug 5 ("Town income missing"): a commodity crate sold at a settlement credits its treasury a cut, MINTED beside the payout (retail paid the
    // seller the whole price), in the sale's own transaction in every payout tier -- the companion the turn-in count already is -- and memory adopts it after
    // the commit. A Glint or Node_Currency pack fee's tax reaches the treasury as a copper fee's does, through the station relay.
    {
        const auto sales_src = read_source(root / "src/net/game_server/crate_sales.cpp");
        const auto commit_src = between(sales_src, "Committed GameServer::commit_crate_sale(", "return Committed{aoc::commodity_crates::ICrateSaleSink::Paid{");
        const auto count_lambda = between(commit_src, "const auto count = [&](aoc::storage::pg::Session& session) {", "};");
        pin(has(commit_src, "const int64_t cut = counted ? crate_sale_treasury_cut(vendor.node, price.tier_id, paid) : 0;") &&
                has(count_lambda, "aoc::storage::pg::NodePlotStore::credit_copper(") &&
                has(count_lambda, "aoc::storage::pg::MoneyReason::CrateSale, aoc::storage::pg::PartyKind::Character, id"),
            "crate sale: a commodity sale's settlement cut is credited in the count's companion, a crate_sale row naming the seller");
        pin(count(commit_src, "node_plots_->adopt_copper(town, treasury);") == 1 &&
                commit_src.find("node_plots_->adopt_copper(town, treasury);") > commit_src.find("} catch (const std::exception& ex) {"),
            "crate sale: the treasury in memory takes the stored total only after the commit");
        pin(!has(commit_src, "net - cut") && !has(commit_src, "net -= cut") && !has(commit_src, "paid - cut"), "crate sale: the cut is not withheld from the payout");
        const auto cut = between(sales_src, "int64_t GameServer::crate_sale_treasury_cut(", "/// The crate off the back");
        pin(has(cut, "node_taxes_->tag_tax(static_cast<int64_t>(node), income.crate_sale_tax_tag)") && has(cut, "income.crate_sale_cut(income.copper_of(tier, paid), tax_percent)") &&
                has(cut, "node_plots_->creditable(static_cast<int64_t>(node), cut)"),
            "crate sale: the cut is config/trade.json's share of the node's trade tax, of the payout's copper, capped by what the treasury can take");

        const auto server_src = read_source(root / "src/net/game_server/game_server.cpp");
        const auto credit = between(server_src, "int64_t GameServer::StationCraftRelay::store_with_credit(", "int64_t GameServer::StationCraftRelay::treasury_copper_of(");
        pin(has(credit, "server.postgres_inventory().with_companion(") &&
                has(credit, "aoc::storage::pg::MoneyReason::StationTax, aoc::storage::pg::PartyKind::Character, id") &&
                credit.find("server.node_plots_->adopt_copper(credit.node, treasury);") > credit.find("server.postgres_inventory().with_companion("),
            "Glint pack: the fee's tax is credited as the companion of the pack's one save, a station_tax row, adopted after the commit");
        const auto currency = between(server_src, "int64_t GameServer::StationCraftRelay::store_with_currency(", "int64_t GameServer::StationCraftRelay::store_with_credit(");
        pin(has(currency, "store(id, delta, goods, {}, credit, currency)"), "Node_Currency pack: the fee, the goods and the treasury's share go through store()'s one transaction");
        pin(has(server_src, "server.treasury_income().copper_of(tier, static_cast<uint64_t>(amount))"), "pack: a fee tier's copper is config/trade.json's rate");
    }

    // A despawning crate mule's crates (#646, crate_drop.cpp drop_mule_cargo): the bags stored without them and each crate's row of item.ground_crates are ONE transaction -- the rows are the
    // companion of MuleCargoStore::save, run after the bag rows and before the COMMIT -- so a crate is in its bag or in its ground row, never both (the instance registry refuses it), never
    // neither. test_money_writers runs the transaction against a database; this holds that the server hands the rows to it and that the persistence passes them on.
    {
        const auto mule_drop_source = read_source(root / "src/net/game_server/crate_drop.cpp");
        const auto mule_persistence = read_source(root / "src/net/character/character_persistence.h");
        const auto mule_rows_store = read_source(root / "src/storage/postgres/mule_cargo_store.h");
        const auto despawn = between(mule_drop_source, "size_t GameServer::drop_mule_cargo(", "void GameServer::drop_despawning_mule_cargo(");
        const auto emptied = between(mule_persistence, "bool store_mule_cargo_emptied(", "std::optional<aoc::items::MuleCargo> stored_mule_cargo(");
        const auto save = between(mule_rows_store, "void save(", "static void write(");
        pin(count(despawn, "store_mule_cargo_emptied(id, mule_item, emptied, ground_rows)") == 1 && count(despawn, "crate_ground_relay_.lay_row(session, *laid_crate);") == 1,
            "mule despawn: the crates' rows of the ground are the companion of the one store that empties the bags");
        pin(!has(despawn, "ground_crate_store_") && !has(despawn, "remove_row("), "mule despawn: no row is written or deleted outside that transaction");
        pin(count(emptied, "mule_cargo_store_.save(character_id, mount_item_id, next, ground_rows);") == 1 && count(emptied, "mule_cargo_store_.save(") == 1,
            "mule despawn: the persistence hands the rows to the one save of the mule's bags");
        pin(count(save, "Transaction transaction(session);") == 1 && save.find("write(session, character_id, mount_item_id, cargo);") < save.find("if (also) also(session);") &&
                save.find("if (also) also(session);") < save.find("transaction.commit();"),
            "mule despawn: the rows run in the bags' transaction, after the bag rows and before the COMMIT");
    }

    // The item ledger's tag (migration 133, storage/postgres/item_reason.h): every inventory save the server makes names its reason, at the chokepoint that makes it.
    // A save without one books 'unspecified' and warns, so a site that loses its tag is a pin that fails here, not a ledger that says nothing. Each needle is the tag
    // (or the pairing of a minted id with the one it came from) as the site spells it.
    {
        struct Pin { const char* file; std::vector<const char*> needles; };
        const std::vector<Pin> pins{
            {"src/net/game_server/game_server_gathering.cpp", {"with_reason({harvest_reason}"}},
            {"src/net/game_server/mob_loot.cpp", {"with_reason(take_tag", "take_tag.from.emplace(item.id, held->second.item.id)", "ItemReason::CorpseTake"}},
            {"src/net/game_server/loot_piles.cpp", {"with_reason(take_tag", "take_tag.from.emplace(planned_id, item.instance_id)", "slot_emptied ? item.instance_id", "ItemReason::PileTake"}},
            {"src/net/game_server/mail.cpp", {"ItemReason::MailClaim", "claim_tag.from.emplace(order.granted[i].id, order.items[i].item.id)"}},
            {"src/net/character/character_persistence.cpp", {"ItemReason::PlayerTrade", "tag.from.insert(side->from.begin(), side->from.end())", "inventory.with_reason(std::move(tag)"}},
            {"src/features/player_trade/net/trade_settlement.cpp", {"lineage->emplace(item.id, entry.item.id)", "store_side.from = std::move(lineage[i])"}},
            {"src/features/marketplace/net/marketplace_plan.cpp", {"ItemReason::MarketplaceList", "ItemReason::MarketplaceBuy", "ItemReason::MarketplaceRemove",
                                                                    "job.reason->from.emplace(step.granted.id, listing.item.id)", "plan.job.reason->from.emplace(step.returned.id, step.listing.item.id)"}},
            {"src/net/game_server/game_server.cpp", {"ItemReason::PlayerDeath", "ItemReason::StationCraft", "ItemReason::StationProcess", "ItemReason::Enchant", "ItemReason::ConstructionDelivery", "ItemReason::RelicDeposit",
                                                     "Kind::Destiny", "edit[\"operator\"] = by->username"}},
            {"src/net/game_server/game_server.h", {"ItemReason::Deconstruct"}},
            {"src/features/deconstruction/net/deconstruction_service.cpp", {"sink_.saving("}},
            {"src/net/game_server/story_quests.cpp", {"arrival_reason(source->kind)", "arrival_reason(kind)", "ItemReason::Quest", "ItemReason::QuestDrop"}},
            {"src/net/game_server/consumables.cpp", {"ItemReason::Consume", "ItemReason::Box", "ItemReason::RewardChoice"}},
            {"src/net/game_server/consumables.inl", {"with_reason(tag, [&] {"}},
            {"src/net/game_server/item_givers.inl", {"ItemReason::Giver"}},
            {"src/net/game_server/vendors.cpp", {"ItemReason::Vendor", "ItemReason::VendorSell"}},
            {"src/net/game_server/crate_sales.cpp", {"ItemReason::CrateSale"}},
            {"src/net/game_server/crate_drop.cpp", {"ItemReason::Pickup", "ItemReason::CrateDrop", "with_reason(take_tag", "take_tag.from.emplace(item.id, held->second.id)", "ItemReason::PileTake"}},
            {"src/net/game_server/trading.cpp", {"ItemReason::Outpost", "ItemReason::MuleLoad", "ItemReason::MuleUnload", "ItemReason::GmGive, id", "ItemReason::GmTake, id"}},
            {"src/net/game_server/boats.cpp", {"ItemReason::BoatPurchase", "ItemReason::BoatInstall", "ItemReason::VehicleDeploy", "ItemReason::VehicleCargo"}},
            {"src/net/game_server/warehouse.inl", {"carried_reason(tag, true)", "carried_reason(tag, false)", "carried_reason(\"Warehouse\", !takes.empty())"}},
            {"src/net/game_server/guild.inl", {"ItemReason::GuildWithdraw", "ItemReason::GuildDeposit"}},
            {"src/features/inventory/net/game_server_inventory.cpp", {"ItemReason::ItemUse", "ItemReason::Destroy", "ItemReason::Move", "move_tag.from.emplace(split_id, move.instance_id)",
                                                                       "ItemReason::BagRepair", "ItemReason::LoginSort"}},
            {"src/net/world_state/inventory_edit_inbox.h", {"ItemReason::GmTake", "ItemReason::GmGive", "actor_of(request)", "\"edit_inbox\""}},
            {"src/net/game_server/commissions.cpp", {"ItemReason::Commission", "ItemReason::CommissionTurnIn", "ItemReason::GmGive, state->identity.id"}},
            {"src/net/game_server/buy_orders.cpp", {"ItemReason::BuyOrderTurnIn"}},
            {"src/net/game_server/freehold_planting.inl", {"ItemReason::FreeholdPlant"}},
            {"src/net/game_server/item_actions.cpp", {"ItemReason::ItemUse"}},
            {"src/net/game_server/world_pickups.inl", {"ItemReason::Pickup"}},
            {"src/net/game_server/processing_jobs.cpp", {"ItemReason::Process"}},
            {"src/net/game_server/crafting_stations.cpp", {"ItemReason::Craft", "ItemReason::GmGive"}},
            {"src/net/game_server/harbours.cpp", {"ItemReason::Harbour", "ItemReason::GmGive, id"}},
            {"src/net/game_server/caravan_master.cpp", {"ItemReason::Caravan", "ItemReason::VehicleDeploy"}},
            {"src/net/game_server/caravan_deploy.cpp", {"ItemReason::VehicleDeploy"}},
            {"src/net/game_server/caravans.cpp", {"ItemReason::VehicleCargo"}},
            {"src/net/game_server/sport_fishing.cpp", {"ItemReason::SportFish", "ItemReason::CorpseTake", "ItemReason::CrateSale"}},
            {"src/net/game_server/fishing.cpp", {"ItemReason::GmGive"}},
            {"src/net/game_server/game_server_console.cpp", {"{\"operator\", character_id}", "{\"operator\", id}", "ItemReason::GmGive, id}"}},
        };
        for (const auto& pinned : pins) {
            const auto text = read_source(root / pinned.file);
            for (const char* needle : pinned.needles)
                if (!has(text, needle)) {
                    std::cerr << "test_atomic_call_sites: FAILED: the item ledger's tag: " << pinned.file << " lost `" << needle << "`\n";
                    ++failures;
                }
        }
    }

    // One slot test for a warehouse component GUID (t_b5493b96, test_warehouse_service): WarehouseService::on_specialize asks warehouse_can_mint_component before the store is
    // touched and takes the GUID from warehouse_mint_component after it, so the two answer from one check. Each had its own copy of `warehouse_creations < kWarehouseComponentSlots`,
    // and the ponytail in warehouse_service.cpp ("recycling the destroyed ones") would have changed one of them: a free GUID refused, or the kind stored and the mint answering 0.
    {
        const auto warehouse_inl = read_source(root / "src/net/game_server/warehouse.inl");
        const auto mint = squashed(between(warehouse_inl, "uint64_t warehouse_mint_component(const std::string& key) {", "\n}"));
        const auto can_mint = squashed(between(warehouse_inl, "bool warehouse_can_mint_component(const std::string& key) const {", "\n}"));
        const auto asked = mint.find("warehouse_can_mint_component(key)");
        const auto looked_up = mint.find("clients_.find(key)");
        pin(asked != std::string::npos && looked_up != std::string::npos && asked < looked_up,
            "warehouse component GUID: warehouse_mint_component asks warehouse_can_mint_component(key) before it looks the connection up");
        pin(!has(mint, "kWarehouseComponentSlots"),
            "warehouse component GUID: warehouse_mint_component holds no slot test of its own, the constant stands in warehouse_can_mint_component alone");
        pin(count(can_mint, "kWarehouseComponentSlots") == 1,
            "warehouse component GUID: warehouse_can_mint_component tests the slot constant exactly once");
    }

    if (failures) {
        std::cerr << "test_atomic_call_sites: " << failures << " pin(s) failed\n";
        return 1;
    }
    std::cout << "test_atomic_call_sites: ok\n";
    return 0;
}
