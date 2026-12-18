#pragma once
#include "items/inventory.h"
#include <optional>

namespace aoc::items {
class IInventoryRepository {
public:
    virtual ~IInventoryRepository()=default;
    virtual std::optional<InventorySnapshot> load(const std::string& owner) const=0;
    virtual void save(const InventorySnapshot& snapshot)=0;
    // Stores `snapshot`, which was derived from the stored inventory at `loaded_revision`, and returns the revision
    // that is stored now. A repository that guards against a concurrent writer (Postgres, item.replace_inventory)
    // throws instead when the stored revision is no longer `loaded_revision`; the session then holds the old
    // inventory still, and the next operation loads a fresh one. The default has no other writer to guard against.
    virtual uint64_t save_from(const InventorySnapshot& snapshot,uint64_t loaded_revision) {
        (void)loaded_revision;save(snapshot);return snapshot.revision;
    }
};
// Application boundary. One session per character; its caller must serialize
// access (as WorldState does). A failed save never publishes a runtime mutation.
// The catalog/repository must outlive this session.
class InventorySession {
public:
    InventorySession(const StartingEquipmentCatalog& catalog,IInventoryRepository& repository,
                     std::string owner,std::string class_name,uint32_t capacity)
        : catalog_(catalog),repository_(repository),inventory_(owner,std::move(class_name),capacity) {
        if (auto saved=repository_.load(owner)) inventory_.restore(catalog_,std::move(*saved));
    }
    InventorySnapshot snapshot() const { return inventory_.snapshot(); }
    bool grant_starting_equipment(const std::function<std::string()>& new_id,
                                 const std::function<std::optional<ItemCreationState>(ItemVariant)>& create = {});
    bool initialize_item(const std::string& id, ItemCreationState creation);
    // Atomic replacement of an equipped slot by a new item: the current item
    // (if any) moves to the first free backpack slot, the new item is granted
    // and equipped. Staged on a copy and committed once, so a rejected step
    // persists nothing.
    struct Replacement { std::optional<ItemInstance> previous; std::optional<uint32_t> previous_backpack_slot; };
    Replacement replace_equipped(EquipSlot slot,ItemInstance item);
    void swap_equipped(uint32_t backpack_slot,EquipSlot slot,const std::string& expected_id) {
        auto next=inventory_;next.swap_equipped(catalog_,backpack_slot,slot,expected_id);
        commit(std::move(next));
    }
    // A backpack item put on while other worn items come off, in one commit: a two-hander that takes the
    // main hand and the off hand with it, an off-hand item that takes a two-hander off (docs/inventory-domain.md
    // "Two hands (2026-10-28)"). Each TakeOff is a worn item and the backpack cell it lands in, chosen by the
    // caller (EquipmentService::equip_from_backpack): a free cell, or `backpack_slot` itself, the cell the
    // incoming item leaves. Those to other cells come off first; the one for `backpack_slot` follows -- a plain
    // swap when it is worn in `slot` itself, otherwise the incoming item goes on and it then takes the cell.
    struct TakeOff { EquipSlot slot; std::string id; uint32_t to=0; };
    void equip_taking_off(uint32_t backpack_slot,EquipSlot slot,const std::string& expected_id,const std::vector<TakeOff>& off);
    void grant_bag_item(EquipSlot bag,uint32_t bag_slot,uint32_t bag_capacity,ItemInstance item) {
        auto next=inventory_;next.grant_bag_item(catalog_,bag,bag_slot,bag_capacity,std::move(item));
        commit(std::move(next));
    }
    void add_to_stack(Container where,uint32_t slot,uint32_t quantity,const std::string& expected_id,uint32_t max_stack) {
        auto next=inventory_;next.add_to_stack(where,slot,quantity,expected_id,max_stack);
        commit(std::move(next));
    }
    // Several stack takes staged on one copy and committed once: all or nothing.
    // Each names its container and slot (origin/develop's plot stations);
    // `Take` below names only the instance (playtest's crafts).
    struct StackTake { Container where; uint32_t slot=0; uint32_t quantity=0; std::string expected_id; };
    void take_stacks(const std::vector<StackTake>& takes) {
        auto next=inventory_;
        for(const auto& t:takes) next.take_from_stack(t.where,t.slot,t.quantity,t.expected_id);
        commit(std::move(next));
    }
    // A worn item's durability, stored (CharacterInventory::set_equipped_durability; docs/fishing.md). Returns what
    // it was. The one-item case of set_equipped_durabilities below.
    float set_equipped_durability(EquipSlot slot,const std::string& expected_id,float durability) {
        return set_equipped_durabilities(std::vector<CharacterInventory::EquippedDurability>{
            CharacterInventory::EquippedDurability{slot,expected_id,durability}}).front();
    }
    // Several worn items' durability, stored in one commit (CharacterInventory::set_equipped_durabilities;
    // docs/durability.md): a death's wear, a repair. Returns what each was before, in the order of `changes`.
    std::vector<float> set_equipped_durabilities(const std::vector<CharacterInventory::EquippedDurability>& changes) {
        auto next=inventory_;auto before=next.set_equipped_durabilities(changes);
        commit(std::move(next));return before;
    }
    // A worn stack used up by `quantity`, stored in one step (CharacterInventory::take_from_equipped).
    void take_from_equipped(EquipSlot slot,uint32_t quantity,const std::string& expected_id) {
        auto next=inventory_;next.take_from_equipped(slot,quantity,expected_id);
        commit(std::move(next));
    }
    // Adds `quantity` back onto an existing worn stack in one stored step (CharacterInventory::add_to_equipped).
    void add_to_equipped(EquipSlot slot,uint32_t quantity,const std::string& expected_id,uint32_t max_stack) {
        auto next=inventory_;next.add_to_equipped(slot,quantity,expected_id,max_stack);
        commit(std::move(next));
    }
    void remove_item(const std::string& expected_id) {
        auto next=inventory_;next.remove_item(expected_id);
        commit(std::move(next));
    }
    void grant_item(uint32_t backpack_slot,ItemInstance item) {
        auto next=inventory_;next.grant_item(catalog_,backpack_slot,std::move(item));
        commit(std::move(next));
    }
    void grant_quest_item(uint32_t quest_slot,ItemInstance item) {
        auto next=inventory_;next.grant_quest_item(catalog_,quest_slot,std::move(item));
        commit(std::move(next));
    }
    // Stacks moved whole between the backpack and the quest storage (or
    // within one), identities kept, staged on one copy and committed once:
    // the login's sort of quest items (EquipmentService::prepare_durable_
    // equipment), and a move inside the quest storage. `worn`: the stack
    // comes off that equipment slot instead -- a quest item worn, into the
    // quest storage (`from` is not read then).
    struct Move {
        Container from; uint32_t from_slot=0; Container to; uint32_t to_slot=0; std::string expected_id;
        std::optional<EquipSlot> worn{};
    };
    void move_items(const std::vector<Move>& moves) {
        auto next=inventory_;
        for(const auto& m:moves) {
            if(!m.worn) { next.move_item(m.from,m.from_slot,m.to,m.to_slot,m.expected_id); continue; }
            if(m.to.kind!=ContainerKind::Quest) throw std::invalid_argument("A worn item is sorted into the quest storage only");
            next.unequip_to_quest(*m.worn,m.to_slot,m.expected_id);
        }
        commit(std::move(next));
    }
    void grant_equipped(EquipSlot slot,ItemInstance item) {
        auto next=inventory_;next.grant_equipped(catalog_,slot,std::move(item));
        commit(std::move(next));
    }
    // A craft in one step: every stack's share taken, then what was made
    // straight into `slot`. Staged on a copy and committed once, so a craft
    // that cannot finish takes nothing.
    struct Take { std::string id; uint32_t quantity=0; };
    void take_and_grant_equipped(const std::vector<Take>& takes,EquipSlot slot,ItemInstance item) {
        auto next=inventory_;
        for(const auto& take:takes) next.take_quantity(take.id,take.quantity);
        next.grant_equipped(catalog_,slot,std::move(item));
        commit(std::move(next));
    }
    // A profession craft in one step (docs/crafting.md C2): every stack's
    // share taken, then each new stack where it was placed -- a backpack
    // slot, a worn resource bag's cell, a quest storage slot (a quest item),
    // or an empty equipment slot. Staged
    // on a copy and committed once: a craft that cannot finish takes and
    // makes nothing.
    struct Grant {
        Container where=Container::backpack();
        uint32_t slot=0;
        uint32_t bag_capacity=0;               // a resource bag's cells
        std::optional<EquipSlot> equipped;     // into this equipment slot instead
        ItemInstance item;
        // Not a new stack: `item.quantity` more onto the equal stack already
        // at `slot`, whose id this is, up to `max_stack` -- a condensed
        // Glint joining its tier's stack, which keeps its own GUID, or a loot
        // take (EquipmentService::loot_items).
        std::optional<std::string> onto;
        uint32_t max_stack=0;
    };
    // `given_up` are owned items handed over whole in the same commit, wherever they are -- a worn crate sold for
    // its payout (EquipmentService::craft_items).
    void take_and_grant(const std::vector<Take>& takes,const std::vector<Grant>& grants,
                        const std::vector<std::string>& given_up={}) {
        auto next=inventory_;
        for(const auto& id:given_up) next.remove_item(id);
        for(const auto& take:takes) next.take_quantity(take.id,take.quantity);
        for(const auto& grant:grants) {
            if(grant.onto) next.add_to_stack(grant.where,grant.slot,grant.item.quantity,*grant.onto,grant.max_stack);
            else if(grant.equipped) next.grant_equipped(catalog_,*grant.equipped,grant.item);
            else if(grant.where.kind==ContainerKind::Quest) next.grant_quest_item(catalog_,grant.slot,grant.item);
            else if(grant.where.kind==ContainerKind::Backpack) next.grant_item(catalog_,grant.slot,grant.item);
            else next.grant_bag_item(catalog_,grant.where.bag,grant.slot,grant.bag_capacity,grant.item);
        }
        commit(std::move(next));
    }
    // The target must be in the backpack. All takes and the level change or removal are staged before one save.
    void take_and_enchant(const std::vector<Take>& takes,const std::string& expected_id,
                          uint32_t level,bool remove) {
        auto next=inventory_;
        bool in_backpack=false;
        const auto before=next.snapshot();
        for(const auto& [slot,item]:before.backpack)
            if(item.id==expected_id) { in_backpack=true; break; }
        if(!in_backpack) throw std::invalid_argument("Unknown backpack item");
        for(const auto& take:takes) next.take_quantity(take.id,take.quantity);
        if(remove) next.remove_item(expected_id);
        else next.set_enchantment(expected_id,level);
        commit(std::move(next));
    }
    void equip_item(uint32_t backpack_slot,EquipSlot slot,const std::string& expected_id) {
        auto next=inventory_;next.equip_item(catalog_,backpack_slot,slot,expected_id);
        commit(std::move(next));
    }
    void move_backpack_item(uint32_t from_slot,uint32_t to_slot,const std::string& expected_id) {
        auto next=inventory_;next.move_backpack_item(from_slot,to_slot,expected_id);
        commit(std::move(next));
    }
    void unequip_item(EquipSlot slot,uint32_t backpack_slot,const std::string& expected_id) {
        auto next=inventory_;next.unequip_item(slot,backpack_slot,expected_id);
        commit(std::move(next));
    }
    void move_to_resource_bag(EquipSlot bag,uint32_t backpack_slot,uint32_t bag_slot,uint32_t bag_capacity,const std::string& expected_id) {
        auto next=inventory_;next.move_to_resource_bag(bag,backpack_slot,bag_slot,bag_capacity,expected_id);
        commit(std::move(next));
    }
    void move_from_resource_bag(EquipSlot bag,uint32_t bag_slot,uint32_t backpack_slot,const std::string& expected_id) {
        auto next=inventory_;next.move_from_resource_bag(bag,bag_slot,backpack_slot,expected_id);
        commit(std::move(next));
    }
    void move_resource_bag_item(EquipSlot from_bag,uint32_t from_slot,EquipSlot to_bag,uint32_t to_slot,uint32_t to_capacity,const std::string& expected_id) {
        auto next=inventory_;next.move_resource_bag_item(from_bag,from_slot,to_bag,to_slot,to_capacity,expected_id);
        commit(std::move(next));
    }
    void swap_items(Container a,uint32_t a_slot,const std::string& a_id,Container b,uint32_t b_slot,const std::string& b_id) {
        auto next=inventory_;next.swap_items(a,a_slot,a_id,b,b_slot,b_id);
        commit(std::move(next));
    }
    void merge_stacks(Container from,uint32_t from_slot,Container to,uint32_t to_slot,const std::string& expected_id,uint32_t max_stack,
                      const ItemDefinitionCatalog* catalog = nullptr) {
        auto next=inventory_;next.merge_stacks(from,from_slot,to,to_slot,expected_id,max_stack,catalog);
        commit(std::move(next));
    }
    void transfer_quantity(Container from,uint32_t from_slot,Container to,uint32_t to_slot,uint32_t quantity,
                           const std::string& expected_id,uint32_t max_stack, const ItemDefinitionCatalog* catalog = nullptr) {
        auto next=inventory_;next.transfer_quantity(from,from_slot,to,to_slot,quantity,expected_id,max_stack,catalog);
        commit(std::move(next));
    }
    void split_stack(Container from,uint32_t from_slot,uint32_t quantity,const std::string& new_id,
                     Container to,uint32_t to_slot,uint32_t to_capacity,const std::string& expected_id) {
        auto next=inventory_;next.split_stack(from,from_slot,quantity,new_id,to,to_slot,to_capacity,expected_id);
        commit(std::move(next));
    }
private:
    // The store comes first, the in-memory inventory after it: a failed or refused save publishes nothing, and the
    // revision the repository returns is the one the inventory then carries.
    void commit(CharacterInventory next) {
        next.adopt_revision(repository_.save_from(next.snapshot(),inventory_.revision()));
        inventory_=std::move(next);
    }
    const StartingEquipmentCatalog& catalog_;
    IInventoryRepository& repository_;
    CharacterInventory inventory_;
};
}
