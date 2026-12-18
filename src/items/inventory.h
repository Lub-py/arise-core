#pragma once
#include <algorithm>
#include <compare>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <array>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace aoc::items {
// SDK EEquipSlot values observed in starting equipment. This is intentionally
// not the complete compatibility rule set for arbitrary loot or weapons.
// EEquipSlot values of the slots the inventory models: the armor pieces,
// jewelry, weapon sets, resource bags, gathering tools and the cosmetics.
enum class EquipSlot : uint8_t {
    Helmet=1, Chest=2, Wrists=3, Hands=4, Legs=5, Feet=6, Shoulders=7, Back=8, Belt=9,
    RingRight=10, RingLeft=11, Necklace=12, EarRight=13, EarLeft=14,
    Primary=15, Secondary=16, Ranged=17, RangedOffHand=18,
    // Artisan clothing (client type layout). Retail equips
    // these through ServerActivateItem exactly like other gear (pcaps
    // equip_artisan_{shirt,legs,belt} trace, slots 19/20/21) but sends no
    // AppearanceIDs update afterwards, so they are excluded from the
    // appearance derivation like jewelry (see appearance_rules.h).
    Shirt=19, Undergarment=20, ToolBelt=21,
    ResourceBag=23, ResourceBag1=24, ResourceBag2=25,
    Pickaxe=26, Axe=29, Sickle=33, FishingRod=35, HuntingBow=38,
    // The crowbar (Item.Gear.Crowbar, Gear_Crowbar_T1..): the only equip slot
    // of its records in design/item-definitions.json (equip_slots [41]); the
    // caravansary sells it (docs/harbours.md). Not a gathering tool.
    Crowbar=41,
    // The crate on the back: every trade crate's only equip slot
    // (design/item-definitions.json), where retail's pick-up, unload and
    // craft all put one (docs/trading.md section 1). One at a time.
    CargoHold=53,
    // The cosmetic block of EEquipSlot (70-81) with the fishing lure (74) in
    // its middle: the client's character menu shows all of them on the
    // character's own equipment container, and 170 exported item records name
    // one of them as their only equip slot (163 cosmetics, 7 lures). Cosmetics
    // carry no ItemTypeTags at all, so the slot is the only thing that says a
    // record is one.
    GroundMountCosmetic=70, Costume=71, FlyingMountCosmetic=72, AquaticMountCosmetic=73,
    FishingLure=74, PrimaryCosmetic=75, SecondaryCosmetic=76, RangedCosmetic=77,
    RangedOffHandCosmetic=78, CloakCosmetic=79, CaravanCosmetic=80, BoatCosmetic=81
};
// The cosmetic slots, and the weapon skins among them. A weapon skin dresses
// the weapon set 60 below it: PrimaryCosmetic (75) skins Primary (15).
bool is_cosmetic_slot(EquipSlot slot);
inline EquipSlot cosmetic_of_weapon(EquipSlot weapon) {
    return static_cast<EquipSlot>(static_cast<uint8_t>(weapon)+60);
}
// The three bag slots (EEquipSlot ResourceBag_0..2); each worn bag is its own container.
inline bool is_resource_bag_slot(EquipSlot slot) {
    return slot==EquipSlot::ResourceBag || slot==EquipSlot::ResourceBag1 || slot==EquipSlot::ResourceBag2;
}
inline constexpr std::array<EquipSlot,3> kResourceBagSlots{EquipSlot::ResourceBag,EquipSlot::ResourceBag1,EquipSlot::ResourceBag2};
inline uint32_t resource_bag_index(EquipSlot slot) { return static_cast<uint32_t>(slot)-static_cast<uint32_t>(EquipSlot::ResourceBag); }
bool supported_slot(EquipSlot slot);
struct ItemVariant {
    uint64_t item_id=0, variation_id=0;
    auto operator<=>(const ItemVariant&) const = default;
};
struct StartingItem { EquipSlot slot; ItemVariant variant; };
class StartingEquipmentCatalog {
public:
    explicit StartingEquipmentCatalog(std::map<std::string,std::vector<StartingItem>> records);
    const std::vector<StartingItem>& for_class(const std::string& name) const;
    bool permits(const std::string& name, ItemVariant variant, EquipSlot slot) const;
    // Additional (item, slot) pairs taken from item definitions that declare
    // their equip slots (read from the client's item records), for items
    // outside the class starter set. Class-independent by design.
    void allow(ItemVariant variant, EquipSlot slot) {
        if (!variant.item_id || !supported_slot(slot)) throw std::invalid_argument("Invalid extra equipment rule");
        extra_.insert({variant,slot});
    }
    // Items that may be owned without equipping (resources, consumables).
    void allow_item(ItemVariant variant) {
        if (!variant.item_id) throw std::invalid_argument("Invalid item rule");
        owned_.insert(variant);
    }
    bool known(ItemVariant variant) const;
private:
    std::map<std::string,std::vector<StartingItem>> records_;
    std::set<std::pair<ItemVariant,EquipSlot>> extra_;
    std::set<ItemVariant> owned_;
};
// Instance identity survives moves; the design Item ID does not identify an
// owned copy. FGuid byte ordering belongs to the future network codec.
struct ItemCreationState {
    uint32_t quality=0;
    float durability=0;
    uint64_t creation_time=0;
    bool operator==(const ItemCreationState&) const = default;
    void validate() const {
        if(quality>INT32_MAX || !std::isfinite(durability) || durability<0 || !creation_time)
            throw std::invalid_argument("Invalid item creation state");
    }
};
// Where a traded item comes from: FItemInstance's CrateGuid and
// NodeGuidPurchasedFrom (client type layout, 11582). A crate
// carries both -- its own GUID, and the node whose trader or station made
// it, which the sale's price reads as its origin (docs/trading.md risk 8);
// a vendor's certificate carries the node alone
// (captured_trade_certificate_add_bonfire_pkt690). `crate_guid` is an FGuid
// as 32 lowercase hex digits like an instance id, empty for none.
struct CrateOrigin {
    std::string crate_guid;
    uint64_t node_purchased_from=0;
    bool operator==(const CrateOrigin&) const = default;
};
struct ItemInstance {
    std::string id;
    ItemVariant variant;
    std::optional<ItemCreationState> creation=std::nullopt;
    uint32_t quantity=1; // stack size; the limit is the definition's MaxStackSize
    std::optional<CrateOrigin> crate=std::nullopt;
    // PersistedItemInstanceCustomData: (EItemUniqueDataType, value) -- a sport-fishing crate's FishLength (6)
    // and FishWeight (7), "58.534733" (docs/sport-fishing.md, captured_trade_crate_add_fish_pkt309).
    std::vector<std::pair<uint8_t,std::string>> custom_data{};
    uint32_t enchantment=0; // EnchantmentLevel, 0 to 20: the third packed int of the item instance (docs/enchanting.md E2, docs/inventory-wire.md).
    bool operator==(const ItemInstance&) const = default;
};
// The slot-indexed containers stacks move between: the backpack, each worn
// resource bag (named by its bag slot) and the quest storage; equipment is
// not one.
enum class ContainerKind : uint8_t { Backpack, ResourceBag, Quest };
struct Container {
    ContainerKind kind=ContainerKind::Backpack;
    EquipSlot bag=EquipSlot::ResourceBag; // meaningful for ResourceBag only
    static Container backpack() { return {}; }
    static Container resource_bag(EquipSlot slot) {
        if (!is_resource_bag_slot(slot)) throw std::invalid_argument("Not a resource bag slot");
        return {ContainerKind::ResourceBag,slot};
    }
    static Container quest() { return {ContainerKind::Quest}; }
    bool operator==(const Container& other) const {
        return kind==other.kind && (kind!=ContainerKind::ResourceBag || bag==other.bag);
    }
};
// The pawn's QuestStorageComponent (APlayerCharacter::QuestContainer +0x1C18):
// the client's constructor makes it with MaximumItems 100 and ItemLocationType
// Quest (EItemLocation 18), and retail's 237 payloads for it carry 100 slots
// (docs/inventory-domain.md "Quest items"). Quest items live there and
// nowhere else, and it holds nothing else.
inline constexpr uint32_t kQuestStorageCapacity=100;
// ItemInstance::custom_data as the stores keep it (migration 56): "6=58.534733;7=7.179314". The values
// never hold ';' (they are numbers or account/owner tags); anything unreadable is dropped.
// Keys >= kServerOnlyCustomDataMin ride through Postgres persistence and stack-identity checks without
// ever being emitted on the UE5 wire (EItemUniqueDataType only defines 0..7).
inline constexpr uint8_t kServerOnlyCustomDataMin = 240;
inline constexpr uint8_t kCorruptedDropOwnerAccountData = 250;
inline bool is_wire_custom_data(uint8_t type) noexcept { return type < kServerOnlyCustomDataMin; }
inline std::string custom_data_text(const std::vector<std::pair<uint8_t,std::string>>& data) {
    std::string out;
    for (const auto& [type, value] : data) out += (out.empty() ? "" : ";") + std::to_string(type) + "=" + value;
    return out;
}
inline std::vector<std::pair<uint8_t,std::string>> custom_data_of(const std::string& text) {
    std::vector<std::pair<uint8_t,std::string>> out;
    size_t at = 0;
    while (at < text.size()) {
        const auto end = std::min(text.find(';', at), text.size());
        const auto entry = text.substr(at, end - at);
        const auto eq = entry.find('=');
        if (eq != std::string::npos && eq > 0 && eq <= 3) {
            const auto type = std::strtoul(entry.substr(0, eq).c_str(), nullptr, 10);
            if (type < 256) out.emplace_back(static_cast<uint8_t>(type), entry.substr(eq + 1));
        }
        at = end + 1;
    }
    return out;
}
struct InventorySnapshot {
    std::string owner_id, class_name;
    uint32_t backpack_capacity=0;
    bool starting_equipment_granted=false;
    uint64_t revision=0;
    std::map<uint32_t,ItemInstance> backpack;
    std::map<EquipSlot,ItemInstance> equipment;
    // Contents of the worn resource bags by bag slot. A bag's capacity is a
    // design rule of the bag item (ItemDefinition::resource_bag), so the
    // caller of every bag move supplies it; an unequipped bag is always empty.
    std::map<EquipSlot,std::map<uint32_t,ItemInstance>> resource_bags;
    // The quest storage's slots (kQuestStorageCapacity of them): the quest
    // items, and only those (EquipmentService::is_quest_item). Last, so an
    // aggregate written before it still reads the same.
    std::map<uint32_t,ItemInstance> quest;
    bool operator==(const InventorySnapshot&) const = default;
    bool has_resource_bag(EquipSlot bag=EquipSlot::ResourceBag) const { return equipment.contains(bag); }
    const std::map<uint32_t,ItemInstance>& resource_bag(EquipSlot bag=EquipSlot::ResourceBag) const;
    bool resource_bag_empty(EquipSlot bag) const { return resource_bag(bag).empty(); }
    // First empty backpack slot at or after `from`; throws when the backpack is full.
    uint32_t first_free_backpack_slot(uint32_t from=0) const {
        for(uint32_t i=from;i<backpack_capacity;++i) if(!backpack.contains(i)) return i;
        throw std::invalid_argument("Backpack full");
    }
    // First empty quest storage slot; throws when it is full.
    uint32_t first_free_quest_slot() const {
        for(uint32_t i=0;i<kQuestStorageCapacity;++i) if(!quest.contains(i)) return i;
        throw std::invalid_argument("Quest items full");
    }
    // Every stack the character carries and could hand over -- the backpack's,
    // the quest storage's and each worn resource bag's, in that order; worn
    // equipment is not carried this way. What a Collect objective counts, a
    // hand-over takes and a quest's leaving removes, wherever the stack is.
    template<typename F> void for_each_carried(F&& f) const {
        for(const auto& [slot,item]:backpack) f(item);
        for(const auto& [slot,item]:quest) f(item);
        for(const auto& [bag,cells]:resource_bags) for(const auto& [slot,item]:cells) f(item);
    }
    // Takes up to `quantity` off the first carried stack with this id in
    // for_each_carried's order, and returns what that stack held before;
    // nullopt when no carried container holds the id (worn equipment is never
    // looked at). A stack that reaches 0 leaves its container, and a resource
    // bag that goes empty with it leaves resource_bags: empty bags are not
    // stored, so snapshots compare by content. The take under
    // CharacterInventory::take_quantity, on any snapshot (body in inventory.cpp).
    std::optional<uint32_t> take_carried(const std::string& id, uint32_t quantity);
};
class ItemDefinitionCatalog;
class CharacterInventory {
public:
    CharacterInventory(std::string owner, std::string class_name, uint32_t capacity);
    InventorySnapshot snapshot() const { return state_; }
    uint64_t revision() const { return state_.revision; }
    // The stored revision a committed save came back with. The repository decides it (Postgres: the stored one + 1,
    // item.replace_inventory), so the in-memory inventory adopts it only after the commit, never before.
    void adopt_revision(uint64_t stored) { state_.revision=stored; }
    // All mutations stage a complete next state. The caller can additionally
    // stage this object, persist its snapshot, then publish it under a lock.
    bool grant_starting_equipment(const StartingEquipmentCatalog& catalog,
                                 const std::function<std::string()>& new_id,
                                 const std::function<std::optional<ItemCreationState>(ItemVariant)>& create = {});
    // Adds one new, already initialized item to a free backpack slot. The
    // caller supplies the unique instance identity and the creation policy.
    void grant_item(const StartingEquipmentCatalog& catalog, uint32_t backpack_slot,
                    ItemInstance item);
    // Adds one new item to a free slot of the quest storage. Which items are
    // quest items is a design rule (EquipmentService::is_quest_item); the
    // caller decides, as it does for the resource bags.
    void grant_quest_item(const StartingEquipmentCatalog& catalog, uint32_t quest_slot, ItemInstance item);
    // An owned stack moved whole into an empty slot of the backpack or the
    // quest storage, its identity kept: a quest stack moved within the quest
    // storage, and the login's sort of quest items left in the backpack or a
    // resource bag (EquipmentService::prepare_durable_equipment). A move
    // into a resource bag has moves of its own (its grid).
    void move_item(Container from, uint32_t from_slot, Container to, uint32_t to_slot, const std::string& expected_id);
    // Adds one new item straight into an empty equipment slot, never through
    // the backpack: the crate a trader hands over goes onto the back
    // (docs/trading.md 4.3), and retail's crate Adds all name equipment slot
    // 53 directly (captured_trade_crate_add_pickup_pkt225).
    void grant_equipped(const StartingEquipmentCatalog& catalog, EquipSlot slot, ItemInstance item) {
        if (!item.creation) throw std::invalid_argument("Granted item needs creation state");
        if (state_.equipment.contains(slot)) throw std::invalid_argument("Equipment slot occupied");
        if (!catalog.permits(state_.class_name,item.variant,slot))
            throw std::invalid_argument("Unsupported equipment destination");
        auto next=state_;
        validate_instance(next,item);
        next.equipment.emplace(slot,std::move(item));
        publish(std::move(next));
    }
    // Adds a new item into the worn resource bag (gathered resources go there
    // directly, never through the backpack).
    void grant_bag_item(const StartingEquipmentCatalog& catalog, EquipSlot bag, uint32_t bag_slot, uint32_t bag_capacity, ItemInstance item);
    // Adds `quantity` onto an existing stack in a container (a gathered resource
    // joining its stack); the caller enforces the stack limit.
    void add_to_stack(Container where, uint32_t slot, uint32_t quantity, const std::string& expected_id, uint32_t max_stack);
    // Consumes `quantity` from a stack (crafting costs): the stack disappears
    // when it is used up entirely, otherwise it keeps the rest.
    void take_from_stack(Container where, uint32_t slot, uint32_t quantity, const std::string& expected_id);
    // Removes an owned item wherever it is (GM edits, later destruction).
    void remove_item(const std::string& expected_id);
    // Takes `quantity` of an owned stack in the backpack, the quest storage or
    // a worn resource bag: the stack leaves when that is all of it, else it
    // shrinks. What a craft does to its materials (docs/trading.md "M6 as
    // built") and a quest hand-over to its items; worn equipment is never
    // taken this way.
    void take_quantity(const std::string& expected_id, uint32_t quantity);
    // One-time initialization of previously identity-only items. Repeating the
    // same initialization is idempotent; it must never repair or reroll an item.
    bool initialize_item(const std::string& expected_id, ItemCreationState creation);
    // A worn item's durability set (an AFK fishing cast's wear on the rod, docs/fishing.md "The result of a
    // cycle"): only an item that already has its creation state, never below 0. Returns what it was. The one-item
    // case of `set_equipped_durabilities` below, which holds the rule and throws what this throws.
    float set_equipped_durability(EquipSlot slot, const std::string& expected_id, float durability) {
        return set_equipped_durabilities(std::vector<EquippedDurability>{EquippedDurability{slot,expected_id,durability}}).front();
    }
    // Several items' durability set in one step (a death's wear, a repair; docs/durability.md): each names its
    // equip or backpack slot and the instance expected there, and has its creation state already; never below 0.
    // One stale id or an item without durability publishes nothing. Returns what each was before, in the order of `changes`.
    struct EquippedDurability {
        EquipSlot slot=EquipSlot::Helmet;
        std::string expected_id;
        float durability=0;
        bool in_backpack=false;
        uint32_t backpack_slot=0;
    };
    std::vector<float> set_equipped_durabilities(const std::vector<EquippedDurability>& changes) {
        auto next=state_;
        std::vector<float> before;
        before.reserve(changes.size());
        for (const auto& change : changes) {
            ItemInstance* item=nullptr;
            if (change.in_backpack) {
                const auto it=next.backpack.find(change.backpack_slot);
                if (it==next.backpack.end() || it->second.id!=change.expected_id) throw std::invalid_argument("Backpack item missing or changed");
                if (!it->second.creation) throw std::invalid_argument("The backpack item has no durability");
                item=&it->second;
            } else {
                const auto it=next.equipment.find(change.slot);
                if (it==next.equipment.end() || it->second.id!=change.expected_id) throw std::invalid_argument("Worn item missing or changed");
                if (!it->second.creation) throw std::invalid_argument("The worn item has no durability");
                item=&it->second;
            }
            before.push_back(item->creation->durability);
            item->creation->durability=change.durability>0.0f ? change.durability : 0.0f;
            item->creation->validate();
        }
        publish(std::move(next));
        return before;
    }
    uint32_t set_enchantment(const std::string& expected_id, uint32_t level);
    // A worn stack used up by `quantity` (an AFK fishing cast's lure, docs/fishing.md "The result of a cycle"): the
    // item leaves the slot when that is all of it, else it keeps the rest in the slot under its own id. The stack
    // containers' `take_from_stack` cannot do this -- equipment is not one of them. A worn resource bag is refused.
    void take_from_equipped(EquipSlot slot, uint32_t quantity, const std::string& expected_id) {
        auto next=state_;
        const auto it=next.equipment.find(slot);
        if (it==next.equipment.end() || it->second.id!=expected_id) throw std::invalid_argument("Worn item missing or changed");
        if (is_resource_bag_slot(slot)) throw std::invalid_argument("A worn resource bag is not a stack");
        if (!quantity || quantity>it->second.quantity) throw std::invalid_argument("The worn stack holds less than is taken");
        if (quantity==it->second.quantity) next.equipment.erase(it);
        else it->second.quantity-=quantity;
        publish(std::move(next));
    }
    // Adds `quantity` back onto an existing worn stack in `slot` up to `max_stack` (sport fishing's lure recovery):
    // equipment is not a stack container, so `add_to_stack` cannot reach it. Refuses a worn resource bag, a wrong
    // instance id, zero quantity/limit, or exceeding `max_stack`.
    void add_to_equipped(EquipSlot slot, uint32_t quantity, const std::string& expected_id, uint32_t max_stack) {
        if (is_resource_bag_slot(slot)) throw std::invalid_argument("A worn resource bag is not a stack");
        auto next=state_;
        const auto it=next.equipment.find(slot);
        if (it==next.equipment.end() || it->second.id!=expected_id) throw std::invalid_argument("Worn item missing or changed");
        if (!quantity || !max_stack || it->second.quantity>=max_stack || quantity>max_stack-it->second.quantity)
            throw std::invalid_argument("Stack would exceed the stack limit");
        it->second.quantity+=quantity;
        publish(std::move(next));
    }
    // First slice rejects occupied slots: swapping and arbitrary two-handed
    // compatibility need additional decoded design rules, not name heuristics.
    void equip_item(const StartingEquipmentCatalog& catalog, uint32_t backpack_slot,
                    EquipSlot slot, const std::string& expected_id);
    void move_backpack_item(uint32_t from_slot, uint32_t to_slot, const std::string& expected_id);
    // Backpack item into an occupied equipment slot: the worn item takes the
    // freed backpack slot. Both destinations are validated before anything moves.
    void swap_equipped(const StartingEquipmentCatalog& catalog, uint32_t backpack_slot,
                       EquipSlot slot, const std::string& expected_id);
    void unequip_item(EquipSlot slot, uint32_t backpack_slot, const std::string& expected_id);
    // A worn item off into an empty quest storage slot, its identity kept: a
    // quest item put on under an older build (the login's sort,
    // EquipmentService::prepare_durable_equipment). Never a worn bag.
    void unequip_to_quest(EquipSlot slot, uint32_t quest_slot, const std::string& expected_id);
    // Resource bag moves. `bag_capacity` is the worn bag's grid size; the
    // domain does not know item definitions, so the service passes it in.
    // No rule restricts which items a bag accepts: the resource-only rule of
    // the client is not decoded yet (docs/resource-bag-wire.md).
    void move_to_resource_bag(EquipSlot bag, uint32_t backpack_slot, uint32_t bag_slot, uint32_t bag_capacity,
                              const std::string& expected_id);
    void move_from_resource_bag(EquipSlot bag, uint32_t bag_slot, uint32_t backpack_slot, const std::string& expected_id);
    // Within one bag or between two worn bags.
    void move_resource_bag_item(EquipSlot from_bag, uint32_t from_slot, EquipSlot to_bag, uint32_t to_slot,
                                uint32_t to_capacity, const std::string& expected_id);
    // Exchanges two items between (or within) the stack containers; the
    // service has checked container rules and grid fit for both destinations.
    void swap_items(Container a, uint32_t a_slot, const std::string& a_id, Container b, uint32_t b_slot, const std::string& b_id);
    // Stacks. Merging adds the moved stack onto a compatible item up to `max_stack`
    // and forgets the moved identity; splitting creates a new identity for the
    // moved part, so both parts keep the original creation state. Compatible means
    // the same variant, enchantment and custom data (a marked item -- a custom scroll, a crate's fish
    // length -- must never fold into a plain one, and a split copies the instance), and, for a stackable
    // item, the same rarity tier of quality. Exact quality does not have to match. The destination keeps
    // its own quality and creation time; the merged-in stack's are not copied over.
    // `catalog`, when given, uses that item's own curve and rarity clamp
    // (ItemDefinitionCatalog::stacks_at_qualities). Without one, the standard floors in item_rarity.h decide.
    // The eight-rune override is creation-time (canonical_quality), not a second comparison here. Durability
    // is not a gate. Crate origin is a grant top-up gate (EquipmentService::tops_up), not this one.
    static bool same_stack(const ItemInstance& a, const ItemInstance& b,
                           const ItemDefinitionCatalog* catalog = nullptr);
    void merge_stacks(Container from, uint32_t from_slot, Container to, uint32_t to_slot,
                      const std::string& expected_id, uint32_t max_stack,
                      const ItemDefinitionCatalog* catalog = nullptr);
    // Moves part of a stack onto a compatible stack; the source keeps the rest.
    void transfer_quantity(Container from, uint32_t from_slot, Container to, uint32_t to_slot,
                           uint32_t quantity, const std::string& expected_id, uint32_t max_stack,
                           const ItemDefinitionCatalog* catalog = nullptr);
    void split_stack(Container from, uint32_t from_slot, uint32_t quantity, const std::string& new_id,
                     Container to, uint32_t to_slot, uint32_t to_capacity, const std::string& expected_id);
    void restore(const StartingEquipmentCatalog& catalog, InventorySnapshot next);
    // The cells of `where` in `state`: the backpack's, the quest storage's or the worn resource bag's. The mutable
    // form makes the bag's map when it has none; the const form of a bag with none is empty.
    static std::map<uint32_t,ItemInstance>& container(InventorySnapshot& state, Container where) {
        if (where.kind==ContainerKind::Quest) return state.quest;
        return where.kind==ContainerKind::Backpack ? state.backpack : state.resource_bags[where.bag];
    }
    static const std::map<uint32_t,ItemInstance>& container(const InventorySnapshot& state, Container where) {
        if (where.kind==ContainerKind::Quest) return state.quest;
        return where.kind==ContainerKind::Backpack ? state.backpack : state.resource_bag(where.bag);
    }
    // Empty bag containers are not stored, so snapshots compare by content.
    static void prune_empty_bags(InventorySnapshot& state) {
        for (auto it=state.resource_bags.begin();it!=state.resource_bags.end();)
            it = it->second.empty() ? state.resource_bags.erase(it) : std::next(it);
    }
private:
    void publish(InventorySnapshot next) {
        if (next.revision==std::numeric_limits<uint64_t>::max()) throw std::overflow_error("Inventory revision exhausted");
        ++next.revision; state_=std::move(next);
    }
    const ItemInstance* find(Container where, uint32_t slot) const;
    static void erase_bag_slot(InventorySnapshot& state, EquipSlot bag, uint32_t slot) {
        state.resource_bags[bag].erase(slot);
        prune_empty_bags(state);
    }
    // Also checks a crate origin's GUID (CrateOrigin): 32 lowercase hex digits
    // and not all zero, when present (body in inventory.cpp).
    static void validate_instance(const InventorySnapshot& state, const ItemInstance& item);
    void require_bag_slot(EquipSlot bag, uint32_t bag_slot, uint32_t bag_capacity) const;
    InventorySnapshot state_;
};
}
