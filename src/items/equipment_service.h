#pragma once
#include "items/design_catalogs.h"
#include "items/inventory_session.h"
#include "items/resource_bag_layout.h"
#include "items/stack_size_rule.h"
#include "items/item_creation_rules.h"
#include "items/durability.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include "items/set_bonus_catalog.h"
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <set>
#include <string>
#include <unordered_map>
#include <string_view>
#include <vector>

namespace aoc::items {
// Whether `item_id` is carried on the back: its record names the CargoHold (slot 53) among its equip slots -- a
// trade or construction crate, a relic, and the five FTUE quest crates (1035's gears, 1100's and 1101's
// materials, 1102's and 1103's supplies). Such an item goes onto the back or nowhere, never into the bags: a
// crate in the bags is one carried without its -50% speed (docs/trading.md "As built", docs/starter-quests.md
// 9.4 "The quest crates"). An item the catalog does not know is not.
inline bool carried_on_back(const ItemDefinitionCatalog& definitions,uint64_t item_id) {
    try {
        const auto& slots=definitions.at(item_id).equip_slots;
        return std::find(slots.begin(),slots.end(),static_cast<uint8_t>(EquipSlot::CargoHold))!=slots.end();
    } catch(const std::invalid_argument&) { return false; }
}
// Whether `item` is a crate: an item the CargoHold slot takes (carried_on_back), or an instance that carries a CrateGuid. An origin that names a node only is a vendor's
// certificate (items/inventory.h, CrateOrigin), which is no crate. The player trade's settle refuses a crate (docs/player-trade.md section 14, "The settle") and a death
// never drops one (docs/player-death-ashes.md R5): both ask this.
inline bool is_crate(const ItemDefinitionCatalog& definitions, const ItemInstance& item) {
    return carried_on_back(definitions, item.variant.item_id) || (item.crate && !item.crate->crate_guid.empty());
}
// Application service for a character's equipment: starter grants, login
// preparation and equipping new items. The caller supplies the durable
// repository, the design catalogs and the identity/time sources. Transport and
// replication are deliberately outside this class.
class EquipmentService {
public:
    using EnchantmentStatBonus = std::function<float(uint64_t item_id, uint32_t level, uint64_t stat_id, float base)>;
    EquipmentService(const StartingEquipmentCatalog& equipment,
        const ItemDefinitionCatalog& definitions,IInventoryRepository& repository,EnchantmentStatBonus bonus={})
        : equipment_(equipment),rules_(definitions),repository_(repository),enchantment_stat_bonus_(std::move(bonus)) {}
    // The set bonuses come with the catalogs (DesignCatalogs::set_bonuses); the other constructor has none.
    EquipmentService(const DesignCatalogs& catalogs,IInventoryRepository& repository,EnchantmentStatBonus bonus={})
        : EquipmentService(catalogs.equipment,catalogs.definitions,repository,std::move(bonus)) {
        set_bonuses_=&catalogs.set_bonuses;
    }
    ItemInstance prepare_durable_slot(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,EquipSlot slot,const std::function<std::string()>& new_id,
        uint64_t creation_time) const;
    // Every equipped starter item that has a supported creation policy, for
    // login delivery: fully repaired when the definition fixes MaxDurability,
    // non-durable when it has no such stat. Items with a ranged durability keep
    // their identity but are reported, never fabricated.
    //
    // It also sorts what the character carries, in one stored step, before
    // anything is delivered: a quest item left in the backpack or a resource
    // bag -- granted there before the quest storage existed -- moves to the
    // first free quest storage slot, a quest item worn (not a crate on the
    // back) comes off into it too, and anything in the quest storage that
    // is no quest item moves to the first free backpack slot, each keeping
    // its identity (docs/inventory-domain.md "Quest items"). What finds no
    // room stays where it is and is reported. A catalog that knows no quest
    // item (read without design/quest-items.json) sorts nothing.
    struct Sorted {
        ItemInstance item;
        Container from=Container::backpack(); uint32_t from_slot=0;
        Container to=Container::backpack(); uint32_t to_slot=0;
        std::optional<EquipSlot> worn;  // came off this equipment slot (then `from` is not read)
    };
    struct DurableEquipment {
        std::map<EquipSlot,ItemInstance> ready;
        std::vector<EquipSlot> without_policy;
        std::map<uint32_t,ItemInstance> backpack; // initialized backpack items by slot
        std::map<uint32_t,ItemInstance> quest;    // initialized quest storage items by slot
        std::vector<Sorted> sorted;               // moved by the sort, in its order
        std::vector<ItemInstance> unsorted;       // left where they are: no room where they belong
        std::string sort_error;                   // the sort's save failed: nothing moved
        bool sort_skipped=false;                  // the catalog knows no quest item: nothing was sorted
    };
    DurableEquipment prepare_durable_equipment(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::function<std::string()>& new_id,uint64_t creation_time) const;
    // Equips a new instance of `item_id` in `slot`; the item currently there
    // moves to the backpack. The session persists the whole replacement at
    // once, so a rejected request leaves the inventory unchanged.
    struct EquipResult {
        ItemInstance equipped;
        std::optional<ItemInstance> previous;
        std::optional<uint32_t> previous_backpack_slot;
        InventorySnapshot inventory;
    };
    EquipResult equip_new_item(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,uint64_t item_id,EquipSlot slot,
        const std::function<std::string()>& new_id,uint64_t creation_time) const;
    // A new instance of `item_id` straight into the empty `slot`, never
    // through the backpack (CharacterInventory::grant_equipped): the crate a
    // trader hands over goes onto the back at the certificate's quality,
    // stamped with where it came from (docs/trading.md 4.3). Throws when the
    // slot is taken or the item does not go there; nothing is stored then.
    struct SlotGrant {
        ItemInstance item; InventorySnapshot before, inventory;
        std::vector<ItemInstance> made;   // craft_equipped's `beside` outputs as made, in their order; empty from grant_equipped and without them
    };
    SlotGrant grant_equipped(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                             uint64_t item_id,EquipSlot slot,std::optional<uint32_t> quality,
                             std::optional<CrateOrigin> origin,const std::function<std::string()>& new_id,
                             uint64_t creation_time) const {
        if(!supported_slot(slot)) throw std::invalid_argument("Unsupported equip slot");
        const auto creation=rules_.create(item_id,creation_time,quality);
        if(!creation) throw std::invalid_argument("No creation policy for the requested item");
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        SlotGrant result;
        result.before=session.snapshot();
        result.item=ItemInstance{new_id(),{item_id,0},creation,1,std::move(origin)};
        session.grant_equipped(slot,result.item);
        result.inventory=session.snapshot();
        return result;
    }
    // What a profession craft makes (docs/crafting.md C2), one line an
    // output: `equip` names the equipment slot a tool goes into when it is
    // empty and the item goes there; else it goes to the bags like the rest.
    // `origin` stamps each new stack as a vendor's purchase does: the node
    // it was bought at (docs/trading.md "Vendors"). `equip_only`: the item
    // goes into `equip` or the craft throws, storing nothing -- a crafted
    // crate onto the back (docs/crafting.md "Construction crates as built").
    // `top_up`: the output -- a box's or a chest's reward, a commission's or
    // a story quest's, a vendor's goods, a station's craft that is no crate
    // -- goes onto the equal stacks already held first (EquipmentService::
    // tops_up), as retail's server adds an item (docs/inventory-domain.md
    // "Grants top up an equal stack"; inferred for all but a reward scroll);
    // the rest makes new stacks as below. A share that joined a stack is in
    // `made` as that stack's id with the share.
    // `equal_stacks`: a resource output joins an equal stack by same_stack
    // alone -- one another node's stamp marks too -- as
    // grant_up_to places a resource roll, instead of by tops_up as a
    // purchase's resource does. Set only for a plot station's processing claim
    // (world::kPlotProcessingClaim): by its dry run (craft_items_refusal), which has
    // to place the rolls as the grants after it will, and by the capacity query in
    // front of its queue (output_capacity_refusal), which has to place
    // them as that dry run does; it changes nothing for an item that is no resource.
    struct CraftOutput {
        uint64_t item_id=0;
        uint32_t quantity=1;
        std::optional<uint32_t> quality;
        std::optional<EquipSlot> equip;
        std::optional<CrateOrigin> origin;
        bool equip_only=false;
        bool top_up=false;
        bool equal_stacks=false;
    };
    // Pure capacity query over CURRENT carried space less `takes`: no repository access, reservation, clock,
    // RNG or real instance ids. After its work-limit checks it runs stage_craft, craft_items' own staging, on a copy
    // (placeholder ids, creation time 1), so every output is placed as the craft or claim places it: the takes applied
    // first, so the cells they empty count (#1584: a job's wood fills the satchel its timber goes into), equip, equip_only,
    // top_up and equal_stacks as stage_craft honours them, the hands rule included, and the words it throws.
    // Bag preference is accepting_slots' #157 order.
    // This is a placement answer, not a promise of future claim space; claim-time validation still applies.
    // Project work limits, NOT free-cell estimates. Requests beyond them fail closed before staging;
    // plan_room and its real footprints/limits are the sole authority on whether the rest fits.
    static constexpr size_t kMaxCapacityOutputs=256, kMaxCapacityPlacements=4096;
    std::optional<std::string> output_capacity_refusal(const InventorySnapshot& before,const std::string& class_name,
        std::span<const CraftOutput> outputs,const std::vector<InventorySession::Take>& takes={}) const;
    // A craft at a station (docs/trading.md "M6 as built"): the materials'
    // shares taken and the new instance of `item_id` straight into the empty
    // `slot`, in one stored step -- the crafted crate onto the back. Throws,
    // storing nothing, when a share is not held or the slot is taken.
    // `beside`, when given: outputs of the same step, made as
    // craft_items makes them (a resource into the first worn bag that takes
    // it and has room, the cells the takes empty counted) and returned in
    // `made`, in their order -- the change a commodity crate's Glint fee gives
    // back (docs/trading.md "Packing a node's commodity crates"). Throws,
    // storing nothing, when they have no room. Without them the step is
    // grant_equipped's.
    SlotGrant craft_equipped(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                             const std::vector<InventorySession::Take>& takes,uint64_t item_id,EquipSlot slot,
                             std::optional<uint32_t> quality,std::optional<CrateOrigin> origin,
                             const std::function<std::string()>& new_id,uint64_t creation_time,
                             const std::vector<CraftOutput>& beside={}) const {
        if(!supported_slot(slot)) throw std::invalid_argument("Unsupported equip slot");
        const auto creation=rules_.create(item_id,creation_time,quality);
        if(!creation) throw std::invalid_argument("No creation policy for the requested item");
        SlotGrant result;
        if(!beside.empty()) {
            // The crate is the last output: it must go onto the back (equip_only), and `beside` takes its room in the bags first.
            auto crafted=craft_items(owner,class_name,backpack_capacity,takes,
                                     with_crate(beside,item_id,slot,quality,std::move(origin)),new_id,creation_time);
            result.item=std::move(crafted.made.back());
            crafted.made.pop_back();
            result.made=std::move(crafted.made);
            result.before=std::move(crafted.before);
            result.inventory=std::move(crafted.inventory);
            return result;
        }
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        result.before=session.snapshot();
        result.item=ItemInstance{new_id(),{item_id,0},creation,1,std::move(origin)};
        session.take_and_grant_equipped(takes,slot,result.item);
        result.inventory=session.snapshot();
        return result;
    }
    // Whether the `beside` form of craft_equipped would refuse, asked of `before` -- the inventory as
    // InventorySession::snapshot reads it -- and storing nothing: the words craft_items throws (a share not held, or
    // an output with no room: no worn bag that takes a resource and has a cell for it, the backpack or the quest
    // storage full, the back taken or no place for the crate), else nullopt, and then craft_equipped goes through.
    // It runs craft_items' own staging (stage_craft) on a copy, so it has no placement rule of its own: the cells the
    // takes empty count, `beside` is placed before the crate, and a bag takes what bag_accepts says.
    // Without `beside` the craft is grant_equipped's, which refuses a share not held, a back already taken and an
    // item that does not go there too, in CharacterInventory's own words. Not asked: craft_equipped's checks of the
    // crate itself (an unsupported slot, no creation policy -- here those are craft_items' words), what
    // take_and_grant validates of the new stacks, and a `given_up` item (the dry run gives nothing up).
    // `before` carries the capacity it was read with.
    std::optional<std::string> craft_equipped_refusal(const InventorySnapshot& before,const std::string& class_name,
                                                      const std::vector<InventorySession::Take>& takes,uint64_t item_id,
                                                      EquipSlot slot,std::optional<uint32_t> quality,
                                                      const std::vector<CraftOutput>& beside) const;
    // Whether craft_items(owner,...,takes,outputs,...,given_up) would refuse, asked of what is stored for `owner` and storing nothing: the words
    // it throws (a share not held, an output with no room), else nullopt. The same staging (stage_craft) as craft_items runs, on a copy of the
    // inventory it reads, so it has no placement rule of its own. The ids the staging would draw are not kept.
    std::optional<std::string> craft_items_refusal(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                                   const std::vector<InventorySession::Take>& takes,const std::vector<CraftOutput>& outputs,
                                                   const std::vector<std::string>& given_up={}) const;
    // `made`: every new stack, in the outputs' order -- and a share that
    // joined a stack held, as that stack's id with the share: a `top_up`
    // output's (EquipmentService::tops_up), and a quest item's onto a quest
    // stack held.
    struct CraftResult {
        std::vector<ItemInstance> made; InventorySnapshot before, inventory;
        // `inventory` with the costs taken and nothing made: each share in
        // `made` taken back off the stack it is in, wherever that is (the
        // backpack, the quest storage, a worn bag, the equipment). A new
        // stack goes; a stack the share joined is left as it was. What a
        // craft's Removes lead to before its Adds (station_craft.cpp).
        InventorySnapshot without_made() const {
            auto out=inventory;
            const auto take_back=[](std::map<uint32_t,ItemInstance>& cells,const ItemInstance& share) {
                for(auto it=cells.begin();it!=cells.end();++it) if(it->second.id==share.id) {
                    if(it->second.quantity>share.quantity) it->second.quantity-=share.quantity;
                    else cells.erase(it);
                    return true;
                }
                return false;
            };
            for(const auto& share:made) {
                if(take_back(out.backpack,share) || take_back(out.quest,share)) continue;
                bool found=false;
                for(auto& [bag,cells]:out.resource_bags) if(!found) found=take_back(cells,share);
                if(found) continue;
                std::erase_if(out.equipment,[&](const auto& worn){ return worn.second.id==share.id; });
            }
            return out;
        }
    };
    // A profession craft at a station (docs/crafting.md C2): the materials'
    // shares taken and each output made as NEW stacks, never onto one
    // already held unless the output is `top_up` (a station's craft that is
    // no crate, a grant; docs/inventory-domain.md "Grants top up an equal
    // stack": the "645 of 645" new-stack count cannot see a top-up whose Add
    // carries a new GUID).
    // An item goes to the first free backpack slot, a resource to the
    // first cell of a worn resource bag that takes it and where it fits
    // (the bags that prefer it first, accepting_slots), split at the stack
    // limit there; a quest item -- a quest's start item,
    // a quest object's gift, a pickup -- to the quest storage, onto an equal
    // stack there first. In one stored step, the takes' room
    // counting: throws, storing nothing, when a share is not held or the
    // bags have no room. `given_up` are WORN items handed over whole in the same step, by instance id -- a crate
    // sold off the back for its payout: one not worn throws like a share not held, storing nothing.
    // The inventory is read, stage_craft stages the craft on a copy of it, and take_and_grant stores the staged
    // takes and stacks once: craft_equipped_refusal asks the staging alone.
    CraftResult craft_items(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                            const std::vector<InventorySession::Take>& takes,const std::vector<CraftOutput>& outputs,
                            const std::function<std::string()>& new_id,uint64_t creation_time,
                            const std::vector<std::string>& given_up={}) const;
    // A crafted output's stack as craft_items makes one (stage_craft): `quantity` of `item_id` at `quality`, created at
    // `creation_time`, no instance id yet -- what a Claim to Warehouse places (WarehouseService::plan_claim). Throws when
    // the item has no creation policy, as stage_craft does.
    ItemInstance crafted_stack(uint64_t item_id,uint32_t quantity,std::optional<uint32_t> quality,uint64_t creation_time) const {
        const auto creation=rules_.create(item_id,creation_time,quality);
        if(!creation) throw std::invalid_argument("No creation policy for a crafted item");
        return ItemInstance{"",{item_id,0},creation,quantity,std::nullopt};
    }
    // A TierUpItem used (docs/crafting.md "Glint"): `rate` of the stack
    // `used_id` taken -- the whole stack, a Glint's MaxStackSize being its
    // TieredConversionRate -- and one new instance of `into` made at its
    // default quality, in one stored step. It lands as retail's condense
    // does (rogue inventory_management pkt445, tank ability_rotation
    // pkt3666): onto the first equal stack with room where it goes -- a
    // resource in the worn resource bags that take it (the bags that prefer
    // it first, accepting_slots), bag by bag and cell by cell, anything else
    // in the backpack -- which keeps its own GUID and
    // grows by one; else as a new stack in the first cell it fits once the
    // used stack is gone. `made` is the new instance, x1, with its own GUID:
    // what the Add carries even when it joined a stack. Anything but Done
    // stores nothing.
    struct TierUpResult {
        enum class Status { Done, NotHeld, ShortStack, NoRoom } status=Status::Done;
        ItemInstance taken;                 // the used stack as it was
        uint32_t taken_quantity=0;
        Container from=Container::backpack();
        uint32_t from_slot=0;
        ItemInstance made;                  // the new instance, x1
        Container to=Container::backpack();
        uint32_t to_slot=0;
        bool merged=false;                  // onto the equal stack at `to_slot`
        uint32_t stack_after=0;             // what that cell holds afterwards
        InventorySnapshot before,inventory;
    };
    TierUpResult tier_up(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                         const std::string& used_id,uint32_t rate,uint64_t into,
                         const std::function<std::string()>& new_id,uint64_t creation_time) const;
    // A loot take (docs/mob-drops.md): items that already exist -- a corpse's,
    // each with its own instance, quality and creation time -- into the bags
    // in one stored step, placed by the server as retail's is (it answered a
    // client's one planned target with 6 + 3 and 3 + 4 + 2). A quest item
    // goes to the quest storage, a resource (glint, reagents, emblems,
    // bones) to the worn resource bags that take it, anything else to the
    // backpack; each first tops up an equal
    // stack (same item and quality) with room, then fills free cells at the
    // stack limit. The first new stack keeps the looted instance, as retail's
    // Add into an empty cell does (captured_mobloot_add_236_newslot_
    // breakhold_pkt1934); a merge names the stack it joined. An item that does
    // not fit whole stays behind (`placed` empty for it) and the rest go in.
    struct LootPlacement {
        Container where=Container::backpack();
        uint32_t slot=0;
        uint32_t quantity=0;
        std::string instance_id;  // the stack it went into, or its own new one
        bool merged=false;
    };
    struct LootResult {
        std::vector<std::vector<LootPlacement>> placed;  // per item offered, in order
        InventorySnapshot before, inventory;
    };
    // The capacity planner every grant of existing items shares (loot takes,
    // grant_all for trades, mail and vendor buys): `item` into `trial` as
    // loot_items places it -- a quest item to the quest storage, a resource
    // to the worn resource bags that accept it (any worn bag, bag_accepts;
    // the bags that prefer it first, accepting_slots), anything else to
    // the backpack; first onto equal stacks (same item, rarity variant and
    // rarity tier: CharacterInventory::same_stack) that have room, then free
    // cells at the stack limit. `trial` is updated as it goes, so the next
    // item planned on it sees this one's reservations: two outputs of
    // different rarity tiers never share a stack. Returns what did not fit (0
    // when it all did); `placed`/`grants` gain the placements that were
    // made, whether or not the whole quantity fitted.
    // EqualStacks, the default, merges by same_stack: loot and trade takes, a
    // resource's or quest item's grant and a tier-up, which always joined that
    // way (a gathered unit tops up a stack bought at a vendor). The item's own
    // id goes to its first new stack; any other new stack, and one for an item
    // with no id, is given a minted one.
    // CompatibleStacks merges by tops_up: a backpack grant's and a craft's or
    // purchase's top-up, which never take a stack another node's stamp or
    // custom data tells apart. NewStacks never merges (`top_up` false).
    enum class PlacementPolicy { EqualStacks, CompatibleStacks, NewStacks };
    // single_stack preserves grant_item's one destination/receipt: skip a merge
    // or free cell that cannot take the whole quantity instead of splitting it.
    uint32_t plan_room(InventorySnapshot& trial,const ItemInstance& item,const std::function<std::string()>& new_id,
                       std::vector<LootPlacement>& placed,std::vector<InventorySession::Grant>& grants,
                       PlacementPolicy policy=PlacementPolicy::EqualStacks,bool single_stack=false) const;
    // Repair only carried containers; never restore/login-sort or merge stacks.
    // Each move records the whole source and its new-stack destinations. Only
    // what the login's sort (prepare_durable_equipment, which runs right after
    // the repair) leaves is planned: a resource in the backpack or the quest
    // storage (to the worn bags in accepting_slots order; one already in a
    // worn bag stays) and an ordinary item in a bag (to the backpack). A
    // quest item in the backpack, a bag or worn, and an ordinary item in the
    // quest storage, are the sort's: a report counts none of them.
    struct BagRepairPlan {
        struct Source {
            ItemInstance item;
            Container from=Container::backpack();
            uint32_t from_slot=0;
        };
        struct Move {
            Source source;
            std::vector<LootPlacement> placed;
        };
        enum class SkipReason { UnknownDefinition, MissingQuestCatalog, UnknownBag, Cargo, InvalidStack };
        struct Skipped { Source source; SkipReason reason=SkipReason::UnknownDefinition; };
        InventorySnapshot before, inventory;
        std::vector<Move> moves;
        std::vector<Source> leftovers; // misplaced sources that cannot fit whole
        std::vector<Skipped> skipped;
    };
    BagRepairPlan plan_bag_repair(const InventorySnapshot& inventory,
                                 const std::function<std::string()>& new_id) const;
    // Report mode returns the proposed inventory without saving. Apply saves
    // once at before.revision, adopts the returned revision, and propagates
    // save failures without publishing a repaired snapshot. Missing is a no-op.
    BagRepairPlan repair_bags(const std::string& owner,const std::string& class_name,
                             uint32_t backpack_capacity,const std::function<std::string()>& new_id,bool apply) const;
    LootResult loot_items(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                          const std::vector<ItemInstance>& items,const std::function<std::string()>& new_id) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        LootResult result;
        result.before=session.snapshot();
        auto staged=result.before;
        std::vector<InventorySession::Grant> grants;
        for(const auto& looted:items) {
            if(!looted.quantity || !looted.creation) { result.placed.push_back({}); continue; }
            auto trial=staged;
            std::vector<LootPlacement> placed;
            std::vector<InventorySession::Grant> trial_grants;
            if(plan_room(trial,looted,new_id,placed,trial_grants)) { result.placed.push_back({}); continue; }  // does not fit whole: it stays
            staged=std::move(trial);
            grants.insert(grants.end(),trial_grants.begin(),trial_grants.end());
            result.placed.push_back(std::move(placed));
        }
        if(!grants.empty()) session.take_and_grant({},grants);
        result.inventory=session.snapshot();
        return result;
    }
    // Several existing items received together -- a trade's whole other
    // side, a mail's attachments, a vendor buy -- all or nothing: every item
    // is planned on one staged copy (plan_room, so they see each other's
    // reservations) and, only if every unit of every item fits, stored in
    // one commit. NoRoom stores nothing and leaves `inventory == before`;
    // a caller checks this before it takes anything from the other side.
    // `takes` (the receiver's own side of a trade, a buy's price in
    // currency items) leave in the same commit and are planned out first,
    // so the room they free counts. A resource is only ever planned into
    // the worn resource bags that accept it (never the backpack, as with
    // loot), so with no accepting bag worn it is NoRoom. An item with no
    // quantity or creation, or a take naming a stack the character does
    // not hold, throws invalid_argument -- also before anything is stored.
    struct GrantAllResult {
        enum class Status { Done, NoRoom } status=Status::Done;
        std::vector<std::vector<LootPlacement>> placed;  // per item, in order (all empty on NoRoom)
        InventorySnapshot before, inventory;
    };
    GrantAllResult grant_all(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                             const std::vector<ItemInstance>& items,const std::function<std::string()>& new_id,
                             const std::vector<InventorySession::Take>& takes={}) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        GrantAllResult result;
        result.before=session.snapshot();
        result.inventory=result.before;
        for(const auto& item:items)
            if(!item.quantity || !item.creation) throw std::invalid_argument("A received item needs a quantity and a creation");
        auto staged=result.before;
        for(const auto& take:takes) take_from(staged,take);
        std::vector<InventorySession::Grant> grants;
        for(const auto& item:items) {
            std::vector<LootPlacement> placed;
            if(plan_room(staged,item,new_id,placed,grants)) {
                result.status=GrantAllResult::Status::NoRoom;
                result.placed.clear();
                return result;
            }
            result.placed.push_back(std::move(placed));
        }
        if(grants.empty() && takes.empty()) return result;  // nothing received: no save
        session.take_and_grant(takes,grants);
        result.inventory=session.snapshot();
        return result;
    }
    // An instance that already exists -- the crate a mule's saddle bag gives
    // back (docs/trading.md 4.6) -- straight into the empty `slot`, as it was:
    // its GUID, creation, CrateGuid and node unchanged, so the crate that
    // comes out is the one that went in. Throws, storing nothing, when the
    // slot is taken, the item does not go there or its id is already owned.
    SlotGrant place_equipped(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                             ItemInstance item,EquipSlot slot) const {
        if(!supported_slot(slot)) throw std::invalid_argument("Unsupported equip slot");
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        SlotGrant result;
        result.before=session.snapshot();
        result.item=std::move(item);
        session.grant_equipped(slot,result.item);
        result.inventory=session.snapshot();
        return result;
    }
    // Whether `slot` holds cargo: a crate leaves the back for a mule, a
    // warehouse or a buyer (docs/trading.md M3-M5), never for the backpack --
    // no capture shows one there, and a crate in the backpack would be one
    // carried without its weight.
    static bool holds_cargo(EquipSlot slot) { return slot==EquipSlot::CargoHold; }
    // Whether `variant` goes into that slot and nowhere else (items::carried_on_back): a crate.
    bool carried_on_back(ItemVariant variant) const { return items::carried_on_back(rules_.definitions(),variant.item_id); }
    // The worn resource bag as a container: its grid from the bag item's
    // definition plus the persisted contents. Empty when no bag is worn or the
    // worn bag has no decoded definition.
    struct ResourceBagContainer {
        EquipSlot slot=EquipSlot::ResourceBag; // the bag slot this container belongs to
        ResourceBagDefinition grid;
        std::map<uint32_t,ItemInstance> items;
        uint32_t capacity() const { return grid.capacity(); }
    };
    // Grid rules of an item; unknown definitions count as single 1x1 items.
    ItemFootprint footprint_of(ItemVariant variant) const {
        try { return rules_.definitions().at(variant.item_id).footprint; }
        catch(const std::invalid_argument&) { return {}; }
    }
    uint32_t max_stack_of(ItemVariant variant) const {
        try { return rules_.definitions().at(variant.item_id).max_stack_size; }
        catch(const std::invalid_argument&) { return 1; }
    }
    // Whether the server puts `incoming` onto the stack `held` when it grants
    // it (CraftOutput::top_up, grant_item): the same stack to the player
    // (CharacterInventory::same_stack: the item, its rarity tier and its
    // enchantment level) and nothing else that tells the two apart -- the
    // same NodeGuidPurchasedFrom stamp (a vendor's goods carry the node they
    // were bought at, docs/trading.md "Buying") and no custom data. A drag
    // still merges what same_stack calls compatible. Exact quality does not
    // have to match; the destination keeps its own.
    static bool tops_up(const ItemInstance& held,const ItemInstance& incoming,const ItemDefinitionCatalog* catalog = nullptr) {
        return CharacterInventory::same_stack(held,incoming,catalog) && held.crate==incoming.crate &&
               held.custom_data.empty() && incoming.custom_data.empty();
    }
    // The stats the worn equipment grants: each item's stat block at the
    // item's quality (ItemDefinitionCatalog::stat_value). A broken item
    // (items/durability.h is_broken) grants none unless
    // `broken_items_give_stats` is on (docs/durability.md "Broken": INFERRED,
    // config/durability.json `broken_gear_gives_stats`), but for the crate on
    // the back, whose slow a break never takes off (worn_item_counts).
    std::vector<StatValue> worn_stats(const InventorySnapshot& inventory) const;
    /// Worn equipment and set-bonus stats evaluated at Common rarity (tier 0) with zero enchantment,
    /// used to compute the Common +0 observer vital baseline for disguised developer characters.
    std::vector<StatValue> worn_stats_at_common(const InventorySnapshot& inventory) const;
    // The set bonuses this inventory currently earns. Stats are folded into
    // worn_stats. Effects are granted and revoked on the server tick, the
    // same path skill passives use, so the client buff bar shows them.
    SetBonusCatalog::Active active_set_bonus(const InventorySnapshot& inventory) const;
    void remember_set_bonus_effects(const std::string& character_id,
                                    const InventorySnapshot& inventory) const;
    std::set<uint64_t> set_bonus_effects_for(const std::string& character_id) const;
    // Counts the changes of the gear's stats since the character was first remembered: it moves whenever the worn
    // stats (set bonus stats included) or the earned effects differ from the last `remember_set_bonus_effects`, and
    // stays put for an inventory change that touches neither (a pickup, a bag move). A set bonus effect's amounts are
    // read off the character when it goes on (ArmorType_Force_STR_n is a share of Strength), so an effect that went
    // on before the rest of the gear was worn holds the wrong amount; the server puts the effects on again when this
    // number moves (GameServer::sync_set_bonus_effects). 0 for a character never remembered.
    uint64_t set_bonus_generation_for(const std::string& character_id) const;

    // Whether a broken worn item still grants its stats (above). On here, how
    // every item counted before anything wore; the server sets it from
    // config/durability.json before it counts any, whose default is OFF since
    // R14-4 (docs/durability.md "Broken"): an item worn down to nothing is
    // ineffective, its enchantment and set membership too, until repaired.
    void set_broken_items_give_stats(bool give) { broken_items_give_stats_=give; }
    bool broken_items_give_stats() const { return broken_items_give_stats_; }
    // Whether the item worn in `slot` carries `tag` among its ItemTypeTags,
    // a child tag counting as its parent: the design's
    // `EquippedItemInSlotHasTag`. The item's own record, not a skin that
    // dresses it. False for an empty slot and for an item the catalog does
    // not know -- all 52 shields in design/item-definitions.json carry
    // "Item.Gear.Weapon.Shield", `Gear_Weapon_Shield_OH_Starter` among them.
    bool worn_item_has_tag(const InventorySnapshot& inventory,EquipSlot slot,std::string_view tag) const;
    // Whether the item worn in `slot` counts towards the wearer's stats, the
    // test worn_stats and active_set_bonus make of every piece: false for an
    // empty slot, and for a broken item while broken_items_give_stats is off.
    // CharacterEquipmentSync::apply asks it of the off hand, so a broken
    // shield is no shield to the block stats either (all 52 shields carry a
    // MaxDurability). The crate in CargoHold always counts: its stat block
    // is the carrier's slow (MoveSpeedMult -0.5, -0.9 on 11 harbour crates:
    // all 329 durable ones, docs/trading.md 4.4 "Carry"), and a broken crate
    // is no lighter. Both INFERRED (docs/durability.md "Broken").
    bool worn_item_counts(const InventorySnapshot& inventory,EquipSlot slot) const {
        const auto worn=inventory.equipment.find(slot);
        return worn!=inventory.equipment.end() && counts_toward_stats(slot,worn->second);
    }
    // The stats that apply inside the bag worn in `bag`: the bag's own stats
    // (a profession bag's MaxStack bonus is the bag's, not the character's)
    // plus those of every worn item that is not another bag.
    std::vector<StatValue> bag_stats(const InventorySnapshot& inventory,EquipSlot bag) const;
    // The StorageMaxStackSizeModifiers of the bag worn in `bag`
    // (items/stack_size_rule.h); replicated on its component so the client
    // computes the same limits.
    std::vector<StackModifier> stack_modifiers(const InventorySnapshot& inventory,EquipSlot bag) const {
        return items::stack_modifiers(bag_stats(inventory,bag));
    }
    // Stack limit of `variant` inside the bag worn in `bag`.
    uint32_t max_stack_of(ItemVariant variant,const InventorySnapshot& inventory,EquipSlot bag) const {
        try { return stack_limit(rules_.definitions().at(variant.item_id),stack_modifiers(inventory,bag)); }
        catch(const std::invalid_argument&) { return 1; }
    }
    // Carried-container policy: profession modifiers are local to that bag;
    // backpack and quest storage use the base definition (docs/resource-bag-wire.md).
    uint32_t max_stack_of(ItemVariant variant,const InventorySnapshot& inventory,Container container) const {
        if(container.kind==ContainerKind::ResourceBag) return max_stack_of(variant,inventory,container.bag);
        return max_stack_of(variant);
    }
    // Resources (ItemDefinition::is_resource) live in resource bags only; everything else
    // never enters one. Unknown definitions count as non-resources.
    bool is_resource(ItemVariant variant) const {
        try { return rules_.definitions().at(variant.item_id).is_resource(); }
        catch(const std::invalid_argument&) { return false; }
    }
    // Quest items (ItemDefinition::quest_item, design/quest-items.json) live
    // in the quest storage only, and it holds nothing else: the client's
    // storage-event validators answer InvalidContainer (11) otherwise
    // (docs/inventory-domain.md "Quest items"). This comes before
    // is_resource: Token_Narrative_Gear is both, and goes to the quest
    // storage. Unknown definitions count as no quest items.
    //
    // An item carried on the back (items::carried_on_back) is none here,
    // though the client's rule lists the five FTUE quest crates (1035,
    // 1100-1103: InventoryFilterType Quest, equip slot 53 alone): a crate
    // goes onto the back or nowhere (docs/inventory-domain.md "Quest items",
    // "Crates stay on the back"). So no route to the quest storage takes
    // one -- not a grant (grant_item, grant_up_to, craft_items, loot_items,
    // tier_up, place_item), the login's sort or apply_move's validator --
    // and what counts or takes a crate finds it where it is.
    bool is_quest_item(ItemVariant variant) const {
        try {
            return rules_.definitions().at(variant.item_id).quest_item &&
                   !items::carried_on_back(rules_.definitions(),variant.item_id);
        }
        catch(const std::invalid_argument&) { return false; }
    }
    // Whether the bag worn in `bag` takes `variant`: any resource, whatever the
    // bag's profession (ItemDefinition::bag_accepts: retail's worn bags held
    // other professions' gathers).
    bool bag_accepts(const InventorySnapshot& inventory, EquipSlot bag, ItemVariant variant) const;
    // Occupancy of the worn bag, optionally ignoring one slot (the item being moved).
    ResourceBagLayout bag_layout(const ResourceBagContainer& bag, std::optional<uint32_t> except_slot=std::nullopt) const;
    std::optional<ResourceBagContainer> resource_bag(const InventorySnapshot& inventory, EquipSlot bag=EquipSlot::ResourceBag) const;
    // Every worn bag with a known grid, in slot order.
    std::vector<ResourceBagContainer> resource_bags(const InventorySnapshot& inventory) const;
    // A client-requested move between the player's containers, already
    // resolved from storage NetGUIDs to container kinds by the caller.
    enum class StorageKind { Backpack, Equipment, ResourceBag, Quest };
    struct StorageMove {
        StorageKind from = StorageKind::Backpack; uint32_t from_slot = 0;
        StorageKind to = StorageKind::Backpack; uint32_t to_slot = 0;
        std::string instance_id;
        uint32_t quantity = 0; // 0 = the whole stack
        EquipSlot from_bag = EquipSlot::ResourceBag, to_bag = EquipSlot::ResourceBag; // which bag, for ResourceBag ends
        // StorageEvent_Swap: the client dropped onto an occupied slot and names
        // the item there. Equal stacks with room merge, anything else exchanges places.
        bool swap = false; std::string target_instance_id;
    };
    // EItemStorageErrors values the client understands in the event status.
    // SlotLockedByTransaction is ItemStorage_SlotLockedByTransaction
    // (client type layout): the answer
    // to an event that names an item in the offer of the player's trade. No
    // function of this service returns it; GameServer::handle_storage_event
    // answers it before any container is asked (docs/player-trade.md:3295-3315).
    enum class StorageError : uint8_t {
        Success = 0, Failed = 1,
        SlotLimitReached = 2,   // EItemStorageErrors::ItemStorage_SlotLimitReached, client type layout
        NoItemInSlot = 5, InvalidSlot = 7, SlotLockedByTransaction = 8,
        InvalidItem = 10, InvalidContainer = 11, InvalidEvent = 12
    };
    struct MoveResult { StorageError status; InventorySnapshot inventory; InventorySnapshot previous; };
    // Validates and applies one move; equipment-to-equipment moves are
    // rejected as InvalidEvent until they are modeled. A backpack item dragged
    // onto a worn one swaps, like a right-click (equip_from_backpack, with the
    // weapon-hand rules). Nothing is persisted when the result is not Success.
    // `new_id` names the part split off a stack when `move.quantity` is
    // smaller than the stack. Stacks of the same item merge up to the
    // definition's MaxStackSize; anything else on the destination is rejected.
    MoveResult apply_move(const std::string& owner,const std::string& class_name,
                          uint32_t backpack_capacity,const StorageMove& move,
                          const std::function<std::string()>& new_id={}) const;
    // Thrown only by `grant_item`'s closing `throw NoRoom` (no cell in any
    // accepting bag takes the quantity); `grant_item`'s explicit-`slot`
    // misfit stays a plain invalid_argument, and so does `accepting_bags`'
    // "no resource bag with a known grid is worn", which is a different
    // situation retail's own willow_no_inventory_space capture does not
    // evidence (docs/gathering-wire.md "Bag full: callout instead of
    // loot"). `accepting_bags`' other throw (no worn bag accepts the item)
    // cannot fire for a resource: every worn bag takes every resource
    // (ItemDefinition::bag_accepts; docs/resource-bag-wire.md "Which
    // resources a bag takes (2026-10-17)"), and grant_item and grant_up_to
    // ask accepting_bags about resources only.
    struct NoRoom : std::invalid_argument { using std::invalid_argument::invalid_argument; };
    // Grants a new stack of `item_id`: a quest item goes into the quest
    // storage (onto an equal stack with room, else its first free slot, or
    // `slot` there), resources into the worn resource bag (onto an equal
    // stack with room, else the first cell where the footprint fits),
    // everything else into the first free backpack slot (or `slot`).
    // Quantity must fit the stack limit of the receiving bag unless `top_up` is false (below). GM/inbox edits and, later, gathering.
    struct GrantResult { ItemInstance item; Container container; uint32_t slot; InventorySnapshot inventory; };
    // Without `slot`, a backpack item goes onto the first equal backpack
    // stack (tops_up) the whole quantity fits on before it takes a free slot,
    // as a resource does in its bag and a quest item in the quest storage
    // (equal by same_stack alone, a vendor's stamp or not); `item` is then
    // that stack as it is now.
    // `top_up` false keeps a backpack item a new stack, as every grant made
    // it before 2026-10-11: grant_up_to's gathering and processing rolls and
    // a loot pile's take (the client plans those cells: retail's loot takes
    // went to new cells beside equal stacks). A resource kept apart takes a
    // free cell too, and joins equal stacks with room only when free cells do
    // not take it all. Kept apart, a quantity above the stack limit spans as
    // many cells as it needs, all or nothing (`item` is then its first
    // stack): a loot pile's slot holds what was rolled, Dull Glint x1269 at a
    // limit of 10 (#1709, #1756). A caravan's deploy item (Caravan_Spawn_Item), whose
    // id its vehicle names, stacks to 1 and so never joins one.
    GrantResult grant_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                           uint64_t item_id,uint32_t quantity,std::optional<uint32_t> slot,
                           const std::function<std::string()>& new_id,uint64_t creation_time,
                           std::optional<uint32_t> quality=std::nullopt,std::optional<CrateOrigin> origin=std::nullopt,
                           bool top_up=true) const;
    // Grants as much of a roll as fits, splitting at the destination's stack limit.
    // Resources always fill equal bag stacks first. `top_up` also fills compatible
    // backpack stacks in one save (processing claims, #642); the default keeps
    // gathering's backpack rolls separate. Quest items remain all-or-nothing.
    struct PartialGrant { uint32_t granted = 0; InventorySnapshot inventory; };
    PartialGrant grant_up_to(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                             uint64_t item_id,uint32_t quantity,const std::function<std::string()>& new_id,
                             uint64_t creation_time,std::optional<uint32_t> quality=std::nullopt,bool top_up=false) const;
    // StorageEvent_Remove: the client dragged an item out of a container to
    // destroy it. The event names no source -- the item leaves the world
    // rather than moving anywhere -- so the container it leaves is the
    // event's single target (docs/inventory-domain.md).
    struct StorageRemoval {
        StorageKind from=StorageKind::Backpack; uint32_t slot=0;
        std::string instance_id; uint32_t quantity=0; EquipSlot from_bag{};
    };
    MoveResult destroy_item(const std::string& owner,const std::string& class_name,
                            uint32_t backpack_capacity,const StorageRemoval& removal) const;
    // An item that exists already -- what a warehouse gives back (docs/warehouse.md) -- into the empty `slot` the
    // client chose, as it was: its GUID, creation state and crate origin unchanged. A backpack takes plain items, a
    // worn resource bag (`bag`) the resources it accepts where their footprint fits, an equipment slot what
    // place_equipped allows (the crate onto the back), the quest storage the quest items -- and a quest item asked
    // into the backpack or a bag goes to the quest storage's first free slot instead. Throws, storing nothing, when
    // the slot is taken or outside the container, the item does not go there or its id is already owned.
    SlotGrant place_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                         ItemInstance item,StorageKind kind,uint32_t slot,EquipSlot bag=EquipSlot::ResourceBag) const {
        if(kind==StorageKind::Equipment)
            return place_equipped(owner,class_name,backpack_capacity,std::move(item),static_cast<EquipSlot>(slot));
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        SlotGrant result;
        result.before=session.snapshot();
        result.item=std::move(item);
        // A quest item lives in the quest storage and nowhere else, whatever
        // the backpack or bag cell asked: one an older build let into the
        // warehouse comes back to the first free quest storage slot, not the
        // backpack (where apply_move would refuse every way out of it).
        if((kind==StorageKind::Backpack || kind==StorageKind::ResourceBag) && is_quest_item(result.item.variant)) {
            kind=StorageKind::Quest;
            slot=result.before.first_free_quest_slot();
        }
        if(kind==StorageKind::Quest) {
            if(!is_quest_item(result.item.variant)) throw std::invalid_argument("Only a quest item goes in the quest storage");
            session.grant_quest_item(slot,result.item);
        } else if(kind==StorageKind::Backpack) {
            if(is_resource(result.item.variant)) throw std::invalid_argument("A resource does not go in the backpack");
            session.grant_item(slot,result.item);
        } else {
            const auto container=resource_bag(result.before,bag);
            if(!container) throw std::invalid_argument("No such resource bag");
            if(!is_resource(result.item.variant) || !bag_accepts(result.before,bag,result.item.variant))
                throw std::invalid_argument("The bag does not take that item");
            if(slot>=container->capacity() || container->items.contains(slot) ||
               !bag_layout(*container).fits(slot,footprint_of(result.item.variant)))
                throw std::invalid_argument("The bag cell is unavailable");
            session.grant_bag_item(bag,slot,container->capacity(),result.item);
        }
        result.inventory=session.snapshot();
        return result;
    }
    // What a warehouse transfer does to the carried side (docs/warehouse.md section 4), in ONE stored step: `takes` -- whole stacks or parts of them, by instance id -- leave the
    // backpack and the worn bags, then each `put` lands: a stack that exists already into an EMPTY cell of the container (as place_item: a backpack takes plain items, a worn
    // bag the resources it accepts where their footprint fits, the takes counted), or, with `onto` naming the stack in the cell, `item.quantity` more onto that equal stack up to the
    // limit of its container (the bag's own StorageMaxStackSizeModifiers). A swap is a whole take and a put into the cell it freed. A quest item (is_quest_item) goes to none of
    // them: as in place_item, one an older build let into the warehouse comes back to the quest storage's first free slot, whatever cell was asked (apply_move would refuse every
    // way out of a backpack cell), and it joins no carried stack. Throws std::invalid_argument, storing nothing, when a take is not held, a cell is taken or does not fit, the
    // stack is not equal or would pass the limit, the quest storage is full, a quest item would join a stack, or an id is already owned.
    struct CarriedPut {
        Container where=Container::backpack();
        uint32_t slot=0;
        ItemInstance item;
        std::string onto;
    };
    InventorySnapshot exchange_carried(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                       const std::vector<InventorySession::Take>& takes,const std::vector<CarriedPut>& puts) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        auto staged=session.snapshot();
        for(const auto& take:takes) take_from(staged,take);
        std::vector<InventorySession::Grant> grants;
        for(const auto& put:puts) {
            const auto& variant=put.item.variant;
            if(is_quest_item(variant)) {
                if(put.item.quantity==0) throw std::invalid_argument("Nothing to put");
                if(!put.onto.empty()) throw std::invalid_argument("A quest item joins no carried stack");
                if(put.item.quantity>std::max<uint32_t>(1,max_stack_of(variant,staged,Container::quest()))) throw std::invalid_argument("The stack passes the limit of that container");
                InventorySession::Grant grant;
                grant.where=Container::quest(); grant.slot=staged.first_free_quest_slot(); grant.item=put.item;
                staged.quest.emplace(grant.slot,put.item);
                grants.push_back(std::move(grant));
                continue;
            }
            const bool bag=put.where.kind==ContainerKind::ResourceBag;
            auto& cells=bag?staged.resource_bags[put.where.bag]:staged.backpack;
            InventorySession::Grant grant;
            grant.where=put.where; grant.slot=put.slot; grant.item=put.item;
            if(bag && !resource_bag(staged,put.where.bag)) throw std::invalid_argument("No such resource bag");
            if(put.item.quantity==0) throw std::invalid_argument("Nothing to put");
            if(bag!=is_resource(variant)) throw std::invalid_argument("That item does not go in that container");
            // A worn resource bag takes every resource, so the two checks above are the whole rule (docs/resource-bag-wire.md "Which resources a bag takes (2026-10-17)").
            const uint32_t limit=std::max<uint32_t>(1,max_stack_of(variant,staged,put.where));
            if(!put.onto.empty()) {
                const auto held=cells.find(put.slot);
                if(held==cells.end() || held->second.id!=put.onto || !CharacterInventory::same_stack(held->second,put.item,&rules_.definitions()))
                    throw std::invalid_argument("The stack to join is not there");
                if(put.item.quantity>limit || held->second.quantity>limit-put.item.quantity) throw std::invalid_argument("The stack would pass its limit");
                grant.onto=put.onto; grant.max_stack=limit;
                held->second.quantity+=put.item.quantity;
            } else {
                if(put.item.quantity>limit) throw std::invalid_argument("The stack passes the limit of that container");
                if(cells.contains(put.slot)) throw std::invalid_argument("The cell is taken");
                if(bag) {
                    const auto container=resource_bag(staged,put.where.bag);
                    if(put.slot>=container->capacity() || !bag_layout(*container).fits(put.slot,footprint_of(variant)))
                        throw std::invalid_argument("The bag cell is unavailable");
                    grant.bag_capacity=container->capacity();
                } else if(put.slot>=backpack_capacity) throw std::invalid_argument("Backpack destination unavailable");
                cells.emplace(put.slot,put.item);
            }
            grants.push_back(std::move(grant));
        }
        session.take_and_grant(takes,grants);
        return session.snapshot();
    }
    // Removes an owned item by instance id (GM/inbox edits).
    InventorySnapshot remove_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                  const std::string& instance_id) const;
    // Consumes several stacks (or parts of them) in one commit: crafting
    // costs. A wrong id or too small a stack rolls everything back and saves
    // nothing (nullopt). Each take names its container and slot
    // (InventorySession::StackTake); the playtest crafts above name only the
    // instance (InventorySession::Take) -- two ways in, one inventory.
    std::optional<InventorySnapshot> take_stacks(const std::string& owner,const std::string& class_name,
                                                 uint32_t backpack_capacity,const std::vector<InventorySession::StackTake>& takes) const;
    // A worn item worn down by `loss` (never below 0), stored in one step: an AFK fishing cast's rod
    // (docs/fishing.md "The result of a cycle"). Throws std::invalid_argument when the slot is empty or the item
    // has no creation state, or -- when `expected_id` is given -- holds another item than that instance; nothing is
    // stored then.
    struct Wear { ItemInstance item; float before=0, after=0; InventorySnapshot inventory; };
    Wear wear_equipped(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                       EquipSlot slot,float loss,const std::string& expected_id={}) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        const auto snapshot=session.snapshot();
        const auto worn=snapshot.equipment.find(slot);
        if(worn==snapshot.equipment.end()) throw std::invalid_argument("Nothing is worn in the slot");
        if(!expected_id.empty() && worn->second.id!=expected_id) throw std::invalid_argument("The worn item changed");
        if(!worn->second.creation) throw std::invalid_argument("The worn item has no durability");
        Wear result;
        result.before=worn->second.creation->durability;
        result.after=result.before>loss ? result.before-loss : 0.0f;
        session.set_equipped_durability(slot,worn->second.id,result.after);
        result.inventory=session.snapshot();
        result.item=result.inventory.equipment.at(slot);
        return result;
    }
    // Several worn items set to the durability each change names (`after`), stored in one commit: a death's wear on
    // every worn piece, a repair (items/durability.h plan_death_wear / plan_repair, docs/durability.md). Each change
    // names the instance it expects in its slot; a stale one throws std::invalid_argument and stores nothing.
    // Returns the stored inventory; nothing is loaded or stored for no changes.
    std::optional<InventorySnapshot> set_equipped_durabilities(const std::string& owner,const std::string& class_name,
                                                               uint32_t backpack_capacity,
                                                               const std::vector<DurabilityChange>& changes) const {
        if(changes.empty()) return std::nullopt;
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        std::vector<CharacterInventory::EquippedDurability> sets;
        for(const auto& change:changes) sets.push_back({change.slot,change.id,change.after,change.in_backpack,change.backpack_slot});
        session.set_equipped_durabilities(sets);
        return session.snapshot();
    }
    // Takes the scroll and charm, if any, and changes or removes the backpack item in one save. The before and
    // after snapshots identify every stack that shrank or left for the caller's storage events.
    struct EnchantResult { InventorySnapshot before, inventory; uint32_t slot=0; };
    EnchantResult enchant(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                          const std::vector<InventorySession::Take>& takes,const std::string& instance_id,
                          uint32_t level,bool remove_item) const;
    // A worn stack used up by `quantity` in one stored step: an AFK fishing cast's lure (docs/fishing.md "The result of
    // a cycle"). Throws std::invalid_argument when the slot holds another item or fewer than `quantity`; nothing is
    // stored then, and the stack is never off the slot between two saves.
    InventorySnapshot take_equipped(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                    EquipSlot slot,const std::string& expected_id,uint32_t quantity) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        session.take_from_equipped(slot,quantity,expected_id);
        return session.snapshot();
    }
    // Restores `quantity` unit(s) of a previously-taken worn stack `taken` (its state BEFORE `take_equipped` ran)
    // back into `slot` in ONE stored step (optimistic-revision guarded via InventorySession), with no backpack
    // fallback:
    //   1. If `slot` holds `taken.id` or another compatible stack (`tops_up`) with room up to the stack limit,
    //      increments that worn stack in place (`in_place` is true iff `slot` held `taken.id` and now holds
    //      `taken.quantity`, matching what an unresynced client still displays).
    //   2. Else if `slot` is empty, permitted for `taken`, and not blocked by a worn two-hander:
    //      - If `taken.quantity == quantity` (the take emptied `slot` and retired `taken.id` from storage and
    //        item.instances), re-places `taken` under its original id (`ReplacedSlot`, `in_place` is true).
    //      - Otherwise (`taken.quantity > quantity`: `taken.id` survived the take and may now live elsewhere),
    //        mints a fresh id via `new_id` and places `quantity` in `slot` (`MintedInSlot`, `in_place` is false).
    //   3. Else (`slot` holds a different item, the compatible stack is already full, or `slot` cannot hold
    //      `taken`): stores nothing and returns `Placement::NotRestored` with `inventory == before`.
    // Throws `std::invalid_argument` (storing nothing) if inputs are invalid, or if `creation` / `new_id` is
    // absent when placing into an empty slot.
    struct RestoreEquippedResult {
        enum class Placement : uint8_t { NotRestored, IncrementedSlot, ReplacedSlot, MintedInSlot };
        Placement placement = Placement::NotRestored;
        bool in_place = false;   // true iff `slot` now holds `taken.id` at `taken.quantity`
        InventorySnapshot before, inventory;
        bool restored() const { return placement != Placement::NotRestored; }
    };
    RestoreEquippedResult restore_equipped(const std::string& owner,const std::string& class_name,
                                           uint32_t backpack_capacity,EquipSlot slot,const ItemInstance& taken,
                                           uint32_t quantity,const std::function<std::string()>& new_id={}) const;
    // The slot an owned item equips into: its class starter slot, else the
    // first free slot its definition declares, else the first declared one
    // (a bag goes into an empty bag slot before it would replace a worn bag).
    std::optional<EquipSlot> equip_slot_for(const std::string& class_name,ItemVariant variant,
                                            const InventorySnapshot* inventory=nullptr) const;
    // ServerActivateItem: activating a backpack item equips it (swapping with
    // whatever is worn, and taking a weapon set's other hand off where the hand
    // rules say so, equip_from_backpack), activating a worn item unequips it
    // into the first free backpack slot. `requested_slot` (-1 = none) overrides
    // the target.
    struct ActivationResult { StorageError status; InventorySnapshot inventory; InventorySnapshot previous; };
    ActivationResult activate_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                   bool from_equipment,uint32_t slot,const std::string& instance_id,int32_t requested_slot) const;
private:
    // What putting `variant` into `slot` takes off, main hand before off hand: the item worn in `slot`, and
    // the other hand's where the weapon-hand rules reach it (items/weapon_hands.h, docs/inventory-domain.md "Two hands (2026-10-28)"). `status` is not
    // Success when the rules refuse the item there at all: a two-hander in an off hand.
    struct HandPlan { StorageError status=StorageError::Success; std::vector<EquipSlot> off; };
    HandPlan hand_plan(const InventorySnapshot& inventory,ItemVariant variant,EquipSlot slot) const;
    // Whether `slot` is a set's off hand and a two-hander is worn in that set's main hand: the hand is not free
    // although nothing is stored in it.
    bool blocked_by_two_hander(const InventorySnapshot& inventory,EquipSlot slot) const;
    // Backpack item `from_slot` (instance `id`, in `before`) put into `slot` in `session`: the permits and cargo
    // checks, hand_plan's items taken off into the backpack (one item into `from_slot`; two or more, in order, each
    // into the lowest free cell, `from_slot` counting as free once the item leaves), one commit. Returns the refusal, or Success; a session step that throws is
    // std::invalid_argument, the callers' Failed. SlotLimitReached when the backpack has no room for what
    // comes off; nothing is stored then.
    StorageError equip_from_backpack(InventorySession& session,const InventorySnapshot& before,const std::string& class_name,
                                     uint32_t from_slot,const std::string& id,EquipSlot slot) const;
    // prepare_durable_equipment's sort of quest items (DurableEquipment).
    void sort_quest_items(InventorySession& session,DurableEquipment& result) const;
    // Whether the catalog knows any quest item. One read without design/quest-items.json knows none, so nothing can
    // be told from a quest item: the sort above and plan_bag_repair both leave everything where it is then.
    bool knows_quest_items() const { return rules_.definitions().quest_item_count()>0; }
    // The slots of the worn resource bags that take `variant` (bag_accepts),
    // ordered by ItemDefinition::bag_rank -- a bag of the item's own
    // profession, then a bag without one, then the others -- each group in
    // slot order: the order every walk that PICKS a bag for a resource goes
    // in (stage_craft, tier_up, plan_room; accepting_bags for the grants).
    // Our order, not retail's.
    std::vector<EquipSlot> accepting_slots(const InventorySnapshot& inventory, ItemVariant variant) const;
    // The worn resource bags eligible for `variant`: accepting_slots' bags in
    // its order (the order lives there only).
    // Throws std::invalid_argument when there is none: no resource bag with
    // a known grid is worn, or none worn takes the item. Shared start of
    // grant_item and grant_up_to.
    std::vector<ResourceBagContainer> accepting_bags(const InventorySnapshot& before,ItemVariant variant) const;
    // What craft_items stages on a copy of the inventory: the new stacks as the Grants take_and_grant stores
    // them, and the ones made (`made`) in the outputs' order -- a share that joined a stack among them.
    struct CraftStaging { std::vector<InventorySession::Grant> grants; std::vector<ItemInstance> made; };
    // craft_items' staging (equipment_service.cpp): the `given_up` worn items taken off a copy of `before`, the
    // takes applied to it and each output placed where craft_items puts it, throwing std::invalid_argument with
    // the words craft_items throws when a share is not held or an output has no room. Stores nothing; `new_id` names
    // the new stacks. craft_equipped_refusal runs this same code, so the dry run has no placement of its own.
    CraftStaging stage_craft(const InventorySnapshot& before,const std::string& class_name,
                             const std::vector<InventorySession::Take>& takes,const std::vector<CraftOutput>& outputs,
                             const std::function<std::string()>& new_id,uint64_t creation_time,
                             const std::vector<std::string>& given_up) const;
    // The outputs of craft_equipped's `beside` form: `beside`, then the crate last, onto the back (equip_only)
    // in `slot`. For the craft and for the dry run alike.
    static std::vector<CraftOutput> with_crate(std::vector<CraftOutput> beside,uint64_t item_id,EquipSlot slot,
                                               std::optional<uint32_t> quality,std::optional<CrateOrigin> origin);
    // A take applied to a copy of the inventory, as CharacterInventory::
    // take_quantity applies it: what a craft's placement counts on.
    static void take_from(InventorySnapshot& inventory,const InventorySession::Take& take) {
        if(!take.quantity) throw std::invalid_argument("Nothing to take");
        std::vector<std::map<uint32_t,ItemInstance>*> containers{&inventory.backpack,&inventory.quest};
        for(auto& [bag,entries]:inventory.resource_bags) containers.push_back(&entries);
        for(auto* entries:containers)
            for(auto it=entries->begin();it!=entries->end();++it) if(it->second.id==take.id) {
                if(take.quantity>it->second.quantity) throw std::invalid_argument("The stack holds less than is taken");
                if(take.quantity==it->second.quantity) entries->erase(it);
                else it->second.quantity-=take.quantity;
                return;
            }
        throw std::invalid_argument("Unknown owned item");
    }
    // worn_item_counts for one worn piece.
    bool counts_toward_stats(EquipSlot slot,const ItemInstance& item) const {
        return broken_items_give_stats_ || holds_cargo(slot) || !is_broken(rules_.definitions(),item);
    }

    const StartingEquipmentCatalog& equipment_;
    ItemCreationRules rules_;
    IInventoryRepository& repository_;
    bool broken_items_give_stats_=true;
    EnchantmentStatBonus enchantment_stat_bonus_;
    const SetBonusCatalog* set_bonuses_=nullptr;  // DesignCatalogs's; null: no set bonuses
    mutable std::unordered_map<std::string, std::set<uint64_t>> set_bonus_effects_;
    // What the worn gear gave at the last `remember_set_bonus_effects` (stat id -> summed value) and the generation
    // that went with it (`set_bonus_generation_for`).
    struct SetBonusMemory { std::map<uint64_t, double> worn; uint64_t generation = 0; };
    mutable std::unordered_map<std::string, SetBonusMemory> set_bonus_memory_;
};
// How many of a grant's `made` joined a stack already held (CraftOutput::
// top_up, or a quest item onto a quest stack, which craft_items always
// does): such a share carries the id of the stack it joined, which `before`
// holds in the backpack, the quest storage or a worn bag; a new stack's id
// is new.
inline size_t joined_stacks(const EquipmentService::CraftResult& result) {
    size_t joined=0;
    const auto in=[](const std::map<uint32_t,ItemInstance>& cells,const ItemInstance& share) {
        return std::any_of(cells.begin(),cells.end(),[&](const auto& cell){ return cell.second.id==share.id; });
    };
    for(const auto& share:result.made) {
        bool held=in(result.before.backpack,share) || in(result.before.quest,share);
        for(const auto& [bag,cells]:result.before.resource_bags)
            held=held || std::any_of(cells.begin(),cells.end(),[&](const auto& cell){ return cell.second.id==share.id; });
        if(held) ++joined;
    }
    return joined;
}
}
