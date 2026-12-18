// Definitions for EquipmentService.
// Bodies moved out of equipment_service.h.

#include "items/equipment_service.h"
#include "items/weapon_hands.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace aoc::items {

ItemInstance EquipmentService::prepare_durable_slot(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,EquipSlot slot,const std::function<std::string()>& new_id,
        uint64_t creation_time) const {
        std::optional<ItemVariant> variant;
        for(const auto& entry:equipment_.for_class(class_name)) if(entry.slot==slot) variant=entry.variant;
        if(!variant) throw std::invalid_argument("Starting class has no requested slot");
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        // Never generate replacement identities or silently re-equip a moved item.
        const auto before=session.snapshot();
        if(before.starting_equipment_granted) {
            const auto found=before.equipment.find(slot);
            if(found==before.equipment.end()) throw std::invalid_argument("Starting item was moved");
            if(!found->second.creation)
                session.initialize_item(found->second.id,rules_.fully_repaired(variant->item_id,creation_time));
        } else {
            const auto creation=rules_.fully_repaired(variant->item_id,creation_time);
            session.grant_starting_equipment(new_id,[&](ItemVariant item)->std::optional<ItemCreationState> {
                if(item==*variant) return creation;
                return std::nullopt; // Other starter identities await their creation policy.
            });
        }
        return session.snapshot().equipment.at(slot);
    }

EquipmentService::DurableEquipment EquipmentService::prepare_durable_equipment(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::function<std::string()>& new_id,uint64_t creation_time) const {
        auto policy=[&](uint64_t item_id)->std::optional<ItemCreationState> {
            try { return rules_.create(item_id,creation_time); }
            catch(const std::invalid_argument&) { return std::nullopt; } // unknown item
        };
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        if(!session.snapshot().starting_equipment_granted)
            session.grant_starting_equipment(new_id,[&](ItemVariant item){ return policy(item.item_id); });
        for(const auto& [slot,item]:session.snapshot().equipment)
            if(!item.creation) if(const auto creation=policy(item.variant.item_id)) session.initialize_item(item.id,*creation);
        DurableEquipment result;
        sort_quest_items(session,result);
        for(const auto& [slot,item]:session.snapshot().equipment) {
            if(item.creation) result.ready.emplace(slot,item);
            else result.without_policy.push_back(slot);
        }
        for(const auto& [slot,item]:session.snapshot().backpack)
            if(item.creation) result.backpack.emplace(slot,item);
        for(const auto& [slot,item]:session.snapshot().quest)
            if(item.creation) result.quest.emplace(slot,item);
        return result;
    }

void EquipmentService::sort_quest_items(InventorySession& session,DurableEquipment& result) const {
        // A catalog read without design/quest-items.json knows no quest item:
        // sorting on its word would empty the quest storage into the backpack
        // at every login, and apply_move would refuse every way back. So
        // nothing is sorted, and what the quest storage holds stays there;
        // GameServer::design_catalogs says so loudly once, at load.
        if(!knows_quest_items()) { result.sort_skipped=true; return; }
        const auto now=session.snapshot();
        auto staged=now;
        std::vector<InventorySession::Move> moves;
        const auto move=[&](const ItemInstance& item,Container from,uint32_t from_slot,Container to,uint32_t to_slot) {
            moves.push_back({from,from_slot,to,to_slot,item.id});
            result.sorted.push_back({item,from,from_slot,to,to_slot});
        };
        // What the quest storage holds that is no quest item leaves first, so
        // its slot is free for what comes in. A quest crate is none (it is
        // carried on the back, is_quest_item): one an earlier build of this
        // branch put here goes to the backpack too, where a right-click puts
        // it onto an empty back; a crate in the backpack or on the back is
        // never sorted in.
        for(const auto& [slot,item]:now.quest) {
            if(is_quest_item(item.variant)) continue;
            // A resource would need a worn bag's grid: it stays, reported.
            if(is_resource(item.variant)) { result.unsorted.push_back(item); continue; }
            uint32_t cell=0;
            try { cell=staged.first_free_backpack_slot(); }
            catch(const std::invalid_argument&) { result.unsorted.push_back(item); continue; }
            staged.backpack[cell]=item; staged.quest.erase(slot);
            move(item,Container::quest(),slot,Container::backpack(),cell);
        }
        const auto into_quest=[&](const ItemInstance& item,Container from,uint32_t from_slot) {
            if(!is_quest_item(item.variant)) return;
            uint32_t cell=0;
            try { cell=staged.first_free_quest_slot(); }
            catch(const std::invalid_argument&) { result.unsorted.push_back(item); return; }
            staged.quest[cell]=item;
            move(item,from,from_slot,Container::quest(),cell);
        };
        for(const auto& [slot,item]:now.backpack) into_quest(item,Container::backpack(),slot);
        for(const auto& [bag,cells]:now.resource_bags)
            if(is_resource_bag_slot(bag)) for(const auto& [cell,item]:cells) into_quest(item,Container::resource_bag(bag),cell);
        // A quest item worn -- put on under an older build, as Tinkerer's
        // Rosethorn Bracer (CSQ_0083_FB_Bracer, wrists) could be -- comes off
        // into the quest storage as well: apply_move refuses it every other
        // way out (retail's validators) and destroy_item refuses the
        // equipment, so it would be stuck there. A crate on the back
        // (CargoHold) is cargo, which has its own ways off, and a worn bag
        // is never a quest item.
        for(const auto& [slot,item]:now.equipment) {
            if(slot==EquipSlot::CargoHold || is_resource_bag_slot(slot) || !is_quest_item(item.variant)) continue;
            uint32_t cell=0;
            try { cell=staged.first_free_quest_slot(); }
            catch(const std::invalid_argument&) { result.unsorted.push_back(item); continue; }
            staged.quest[cell]=item; staged.equipment.erase(slot);
            // `worn` names where it comes off; `from` is not read then.
            moves.push_back({Container::backpack(),0,Container::quest(),cell,item.id,slot});
            result.sorted.push_back({item,Container::backpack(),0,Container::quest(),cell,slot});
        }
        if(moves.empty()) return;
        // A sort that cannot be stored leaves everything where it was; the
        // login goes on with it, and the next one tries again.
        try { session.move_items(moves); }
        catch(const std::exception& ex) {
            result.sort_error=ex.what();
            result.sorted.clear();
        }
    }

EquipmentService::EquipResult EquipmentService::equip_new_item(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,uint64_t item_id,EquipSlot slot,
        const std::function<std::string()>& new_id,uint64_t creation_time) const {
        if(!supported_slot(slot)) throw std::invalid_argument("Unsupported equip slot");
        const auto creation=rules_.create(item_id,creation_time);
        if(!creation) throw std::invalid_argument("No creation policy for the requested item");
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        EquipResult result;
        result.equipped=ItemInstance{new_id(),{item_id,0},creation};
        const auto replacement=session.replace_equipped(slot,result.equipped);
        result.previous=replacement.previous;
        result.previous_backpack_slot=replacement.previous_backpack_slot;
        result.inventory=session.snapshot();
        return result;
    }

std::vector<StatValue> EquipmentService::worn_stats(const InventorySnapshot& inventory) const {
        std::vector<StatValue> stats;
        for(const auto& [slot,item]:inventory.equipment) {
            if(!item.creation) continue;
            if(!counts_toward_stats(slot,item)) continue;
            try {
                const auto& definition=rules_.definitions().at(item.variant.item_id);
                for(const auto& [stat_id,ranges]:definition.stats) {
                    if(!is_character_stat(stat_id)) continue;
                    if(const auto value=rules_.definitions().stat_value(item.variant.item_id,stat_id,item.creation->quality))
                        stats.push_back({stat_id, item.enchantment != 0 && enchantment_stat_bonus_
                            ? *value + enchantment_stat_bonus_(item.variant.item_id,item.enchantment,stat_id,*value) : *value});
                }
            } catch(const std::invalid_argument&) {}
        }
        for(const auto& stat:active_set_bonus(inventory).stats)
            if(stat.value!=0.f) stats.push_back({stat.stat_id,stat.value});
        return stats;
    }

std::vector<StatValue> EquipmentService::worn_stats_at_common(const InventorySnapshot& inventory) const {
        std::vector<StatValue> stats;
        std::vector<SetBonusCatalog::Piece> common_pieces;
        for(const auto& [slot,item]:inventory.equipment) {
            if(!item.creation) continue;
            if(!counts_toward_stats(slot,item)) continue;
            try {
                const auto& definition=rules_.definitions().at(item.variant.item_id);
                for(const auto& [stat_id,ranges]:definition.stats) {
                    if(!is_character_stat(stat_id)) continue;
                    if(const auto value=rules_.definitions().common_stat_value(item.variant.item_id,stat_id))
                        stats.push_back({stat_id, *value});
                }
                if (set_bonuses_) {
                    for (const auto set_id : set_bonuses_->sets_for_item(item.variant.item_id))
                        common_pieces.push_back({set_id, /*rarity=*/0});
                }
            } catch(const std::invalid_argument&) {}
        }
        if (set_bonuses_ && !common_pieces.empty()) {
            for (const auto& stat : set_bonuses_->evaluate(common_pieces).stats)
                if (stat.value != 0.f) stats.push_back({stat.stat_id, stat.value});
        }
        return stats;
    }

SetBonusCatalog::Active EquipmentService::active_set_bonus(const InventorySnapshot& inventory) const {
    if (!set_bonuses_) return SetBonusCatalog::Active{};
    std::vector<SetBonusCatalog::Piece> pieces;
    for (const auto& [slot, item] : inventory.equipment) {
        if (!item.creation) continue;
        // A broken piece is no piece of a set (worn_item_counts).
        if (!counts_toward_stats(slot, item)) continue;
        uint8_t rarity = 0;
        try {
            rarity = rules_.definitions().rarity(item.variant.item_id, item.creation->quality);
        } catch (const std::invalid_argument&) {
            continue;
        }
        for (const auto set_id : set_bonuses_->sets_for_item(item.variant.item_id)) pieces.push_back({set_id, rarity});
    }
    return set_bonuses_->evaluate(pieces);
}

// Both run under the server's lock (client_mu_): CharacterEquipmentSync::apply from the handlers, and
// set_bonus_effects_for from connection_upkeep_locked.
void EquipmentService::remember_set_bonus_effects(const std::string& character_id,
                                                  const InventorySnapshot& inventory) const {
    std::set<uint64_t> wanted;
    for (const auto& effect : active_set_bonus(inventory).effects) wanted.insert(effect.effect_id);
    // Also include non-crate FItemRecord.EquippedEffects (e.g. Gear_Weapon_Sword_1H_HarbingerQluud -> Proc_VoidCurse)
    // within the worn item's rarity band, respecting durability via counts_toward_stats.
    for (const auto& [slot, item] : inventory.equipment) {
        if (slot == EquipSlot::CargoHold || !item.creation || !counts_toward_stats(slot, item)) continue;
        try {
            const auto& def = rules_.definitions().at(item.variant.item_id);
            if (def.equipped_effects.empty()) continue;
            const uint8_t rarity = rules_.definitions().rarity(item.variant.item_id, item.creation->quality);
            for (const auto& ee : def.equipped_effects)
                if (ee.effect_id && rarity >= ee.minimum_rarity && rarity <= ee.maximum_rarity)
                    wanted.insert(ee.effect_id);
        } catch (const std::invalid_argument&) {
        }
    }
    // The gear's stats as a whole, summed per stat: a different order of the same pieces is the same gear.
    std::map<uint64_t, double> worn;
    for (const auto& stat : worn_stats(inventory)) worn[stat.stat_id] += stat.value;
    auto& memory = set_bonus_memory_[character_id];
    const auto earlier = set_bonus_effects_.find(character_id);
    if (memory.generation == 0 || memory.worn != worn || earlier == set_bonus_effects_.end() || earlier->second != wanted)
        ++memory.generation;
    memory.worn = std::move(worn);
    set_bonus_effects_[character_id] = std::move(wanted);
}

uint64_t EquipmentService::set_bonus_generation_for(const std::string& character_id) const {
    const auto found = set_bonus_memory_.find(character_id);
    return found == set_bonus_memory_.end() ? 0 : found->second.generation;
}

std::set<uint64_t> EquipmentService::set_bonus_effects_for(const std::string& character_id) const {
    const auto found = set_bonus_effects_.find(character_id);
    return found == set_bonus_effects_.end() ? std::set<uint64_t>{} : found->second;
}

EquipmentService::EnchantResult EquipmentService::enchant(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::vector<InventorySession::Take>& takes,const std::string& instance_id,
        uint32_t level,bool remove_item) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        EnchantResult result;
        result.before=session.snapshot();
        const auto item=std::find_if(result.before.backpack.begin(),result.before.backpack.end(),
                                     [&](const auto& entry){ return entry.second.id==instance_id; });
        if(item==result.before.backpack.end()) throw std::invalid_argument("Unknown backpack item");
        result.slot=item->first;
        session.take_and_enchant(takes,instance_id,level,remove_item);
        result.inventory=session.snapshot();
        return result;
    }

bool EquipmentService::worn_item_has_tag(const InventorySnapshot& inventory,EquipSlot slot,std::string_view tag) const {
        const auto worn=inventory.equipment.find(slot);
        if(worn==inventory.equipment.end()) return false;
        try {
            for(const auto& carried:rules_.definitions().at(worn->second.variant.item_id).item_type_tags)
                if(tag_matches(carried,tag)) return true;
        } catch(const std::invalid_argument&) {}
        return false;
    }

std::vector<StatValue> EquipmentService::bag_stats(const InventorySnapshot& inventory,EquipSlot bag) const {
        InventorySnapshot others=inventory;
        for(const auto slot:kResourceBagSlots) if(slot!=bag) others.equipment.erase(slot);
        return worn_stats(others);
    }

bool EquipmentService::bag_accepts(const InventorySnapshot& inventory, EquipSlot bag, ItemVariant variant) const {
        const auto worn=inventory.equipment.find(bag);
        if(worn==inventory.equipment.end()) return false;
        try { return rules_.definitions().at(worn->second.variant.item_id).bag_accepts(rules_.definitions().at(variant.item_id)); }
        catch(const std::invalid_argument&) { return false; }
    }

std::vector<EquipSlot> EquipmentService::accepting_slots(const InventorySnapshot& inventory, ItemVariant variant) const {
        std::vector<EquipSlot> slots;
        for(const auto slot:kResourceBagSlots) if(resource_bag(inventory,slot) && bag_accepts(inventory,slot,variant)) slots.push_back(slot);
        // Every slot here holds a bag the catalog knows (bag_accepts said so), and so does the item.
        const auto& defs=rules_.definitions();
        const auto rank=[&](EquipSlot slot){ return defs.at(inventory.equipment.at(slot).variant.item_id).bag_rank(defs.at(variant.item_id)); };
        std::stable_sort(slots.begin(),slots.end(),[&](EquipSlot a,EquipSlot b){ return rank(a)<rank(b); });
        return slots;
    }

ResourceBagLayout EquipmentService::bag_layout(const ResourceBagContainer& bag, std::optional<uint32_t> except_slot) const {
        ResourceBagLayout layout(bag.grid);
        for(const auto& [slot,item]:bag.items) if(slot!=except_slot) layout.place(slot,footprint_of(item.variant));
        return layout;
    }

std::optional<EquipmentService::ResourceBagContainer> EquipmentService::resource_bag(const InventorySnapshot& inventory, EquipSlot bag) const {
        if(!is_resource_bag_slot(bag)) return std::nullopt;
        const auto worn=inventory.equipment.find(bag);
        if(worn==inventory.equipment.end()) return std::nullopt;
        try {
            const auto& definition=rules_.definitions().at(worn->second.variant.item_id);
            if(!definition.resource_bag) return std::nullopt;
            return ResourceBagContainer{bag,*definition.resource_bag,inventory.resource_bag(bag)};
        } catch(const std::invalid_argument&) { return std::nullopt; }
    }

std::vector<EquipmentService::ResourceBagContainer> EquipmentService::resource_bags(const InventorySnapshot& inventory) const {
        std::vector<ResourceBagContainer> bags;
        for(const auto slot:kResourceBagSlots) if(auto bag=resource_bag(inventory,slot)) bags.push_back(std::move(*bag));
        return bags;
    }

EquipmentService::MoveResult EquipmentService::apply_move(const std::string& owner,const std::string& class_name,
                          uint32_t backpack_capacity,const StorageMove& move,
                          const std::function<std::string()>& new_id) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        const auto before=session.snapshot();
        auto reject=[&](StorageError error){ return MoveResult{error,before,before}; };
        if(move.instance_id.empty()) return reject(StorageError::InvalidItem);
        if(move.from==StorageKind::Equipment && move.to==StorageKind::Equipment) return reject(StorageError::InvalidEvent);
        // Bag contents never touch equipment directly: the client moves items
        // between the bag and the backpack only.
        if((move.from==StorageKind::ResourceBag && move.to==StorageKind::Equipment) ||
           (move.from==StorageKind::Equipment && move.to==StorageKind::ResourceBag)) return reject(StorageError::InvalidEvent);
        const auto from_bag=move.from==StorageKind::ResourceBag?resource_bag(before,move.from_bag):std::nullopt;
        const auto to_bag=move.to==StorageKind::ResourceBag?resource_bag(before,move.to_bag):std::nullopt;
        if((move.from==StorageKind::ResourceBag && !from_bag) || (move.to==StorageKind::ResourceBag && !to_bag))
            return reject(StorageError::InvalidContainer);
        const ItemInstance* moving=nullptr;
        if(move.from==StorageKind::Backpack || move.from==StorageKind::Quest) {
            const auto& cells=move.from==StorageKind::Quest ? before.quest : before.backpack;
            const auto it=cells.find(move.from_slot);
            if(it==cells.end() || it->second.id!=move.instance_id) return reject(StorageError::NoItemInSlot);
            moving=&it->second;
        } else if(move.from==StorageKind::ResourceBag) {
            const auto it=from_bag->items.find(move.from_slot);
            if(it==from_bag->items.end() || it->second.id!=move.instance_id) return reject(StorageError::NoItemInSlot);
            moving=&it->second;
        } else {
            const auto slot=static_cast<EquipSlot>(move.from_slot);
            if(!supported_slot(slot)) return reject(StorageError::InvalidSlot);
            if(holds_cargo(slot)) return reject(StorageError::InvalidEvent);
            const auto it=before.equipment.find(slot);
            if(it==before.equipment.end() || it->second.id!=move.instance_id) return reject(StorageError::NoItemInSlot);
            moving=&it->second;
        }
        if(move.quantity>moving->quantity) return reject(StorageError::InvalidEvent);
        // Retail's storage-event validators (protocol-ref the source, protocol-ref
        // each target): a container's being the quest storage must agree with
        // the item's being a quest item at both ends, or the answer is
        // InvalidContainer. So a quest item moves within the quest storage
        // only, and nothing else ever enters it.
        const bool quest_item=is_quest_item(moving->variant);
        if((move.from==StorageKind::Quest)!=quest_item || (move.to==StorageKind::Quest)!=quest_item)
            return reject(StorageError::InvalidContainer);
        if(move.to!=move.from && ((move.to==StorageKind::ResourceBag)!=is_resource(moving->variant)) &&
           move.to!=StorageKind::Equipment && move.from!=StorageKind::Equipment) return reject(StorageError::InvalidContainer);
        if(move.to==StorageKind::ResourceBag && !(move.from==StorageKind::ResourceBag && move.from_bag==move.to_bag) &&
           !bag_accepts(before,move.to_bag,moving->variant)) return reject(StorageError::InvalidItem);
        // A stack of the same item on the destination merges; anything else there is a swap.
        const ItemInstance* target=nullptr;
        if(move.to==StorageKind::Backpack) {
            if(move.to_slot>=before.backpack_capacity) return reject(StorageError::InvalidSlot);
            if(const auto it=before.backpack.find(move.to_slot);it!=before.backpack.end()) target=&it->second;
        } else if(move.to==StorageKind::Quest) {
            if(move.to_slot>=kQuestStorageCapacity) return reject(StorageError::InvalidSlot);
            if(const auto it=before.quest.find(move.to_slot);it!=before.quest.end()) target=&it->second;
        } else if(move.to==StorageKind::ResourceBag) {
            if(move.to_slot>=to_bag->capacity()) return reject(StorageError::InvalidSlot);
            if(const auto it=to_bag->items.find(move.to_slot);it!=to_bag->items.end()) target=&it->second;
            // The grid-fit check for an empty destination cell moves below,
            // once `partial` is known -- a split leaves the source's own
            // footprint in the bag, and a check made before that is known
            // always excludes it, which lets the new part overlap it.
        } else {
            // Only a backpack item gets here (a quest item, a bag's content and a worn item were all refused
            // above). A drag onto a worn item swaps, exactly as a right-click does, and the weapon-hand rules
            // apply (equip_from_backpack, docs/inventory-domain.md "Two hands (2026-10-28)").
            const auto slot=static_cast<EquipSlot>(move.to_slot);
            if(!supported_slot(slot)) return reject(StorageError::InvalidSlot);
            if(!equipment_.permits(class_name,moving->variant,slot)) return reject(StorageError::InvalidItem);
            if(move.quantity && move.quantity<moving->quantity) return reject(StorageError::InvalidEvent);
            if(move.swap) {
                const auto worn=before.equipment.find(slot);
                if(worn==before.equipment.end() || worn->second.id!=move.target_instance_id) return reject(StorageError::NoItemInSlot);
            }
            try {
                const auto status=equip_from_backpack(session,before,class_name,move.from_slot,move.instance_id,slot);
                if(status!=StorageError::Success) return reject(status);
            } catch(const std::invalid_argument&) { return reject(StorageError::Failed); }
            return MoveResult{StorageError::Success,session.snapshot(),before};
        }
        if(target && move.swap && target->id!=move.target_instance_id) return reject(StorageError::NoItemInSlot);
        // The destination's stack limit caps what moves: a bag with a smaller
        // limit takes what fits there and the rest stays behind, so 20 of a
        // 43 stack leave the herbalism bag for a plain one.
        const auto target_container=move.to==StorageKind::ResourceBag ? Container::resource_bag(move.to_bag)
                                  : move.to==StorageKind::Quest ? Container::quest() : Container::backpack();
        const uint32_t limit=max_stack_of(moving->variant,before,target_container);
        const bool equal_stack=target && move.from!=StorageKind::Equipment && CharacterInventory::same_stack(*target,*moving,&rules_.definitions()) && target->id!=moving->id;
        const uint32_t room=equal_stack?(target->quantity<limit?limit-target->quantity:0):(target?0:limit);
        uint32_t quantity=move.quantity?move.quantity:moving->quantity;
        if(move.from!=StorageKind::Equipment && room && quantity>room) quantity=room;
        const bool partial=quantity<moving->quantity;
        if(partial && (move.from==StorageKind::Equipment || !new_id))
            return reject(StorageError::InvalidEvent);
        // Grid fit for an empty destination cell in a resource bag. Only leave
        // the source's own slot out of the layout when the whole stack leaves
        // it -- a split (partial move within the same bag) keeps the source
        // stack exactly where it was, so its footprint must still count, or
        // the new part can be placed on top of it (docs/open-defects.md).
        if(move.to==StorageKind::ResourceBag && !target) {
            const bool whole_leaves=move.from==StorageKind::ResourceBag && move.from_bag==move.to_bag && !partial;
            if(!bag_layout(*to_bag,whole_leaves?std::optional(move.from_slot):std::nullopt)
                   .fits(move.to_slot,footprint_of(moving->variant))) return reject(StorageError::InvalidSlot);
        }
        const bool mergeable=equal_stack && quantity<=room;
        // Container models Backpack, ResourceBag and Quest (items/inventory.h);
        // an Equipment end never builds one -- session.equip_item/
        // unequip_item take slot indices, not a Container -- so it falls
        // back to backpack() rather than
        // resource_bag(bag), which would throw "Not a resource bag slot" for
        // the value-initialised EquipSlot{} the caller passes for Backpack
        // and Equipment ends (game_server_inventory.inl). This cannot throw
        // here: a ResourceBag end whose bag is not a resource-bag slot was
        // already refused as InvalidContainer above (:252-253).
        const auto container_of=[](StorageKind kind,EquipSlot bag) {
            return kind==StorageKind::ResourceBag ? Container::resource_bag(bag)
                 : kind==StorageKind::Quest ? Container::quest() : Container::backpack();
        };
        const auto source=container_of(move.from,move.from_bag);
        const auto destination=container_of(move.to,move.to_bag);
        if(target && !mergeable) {
            // Exchange places: both items must be allowed in each other's container
            // and fit there; equipment is not a stack container.
            if(!move.swap || partial || move.from==StorageKind::Equipment) return reject(StorageError::InvalidEvent);
            if(move.to!=move.from && (move.from==StorageKind::ResourceBag)!=is_resource(target->variant)) return reject(StorageError::InvalidContainer);
            if(move.from==StorageKind::ResourceBag && !(move.to==StorageKind::ResourceBag && move.from_bag==move.to_bag) &&
               !bag_accepts(before,move.from_bag,target->variant)) return reject(StorageError::InvalidItem);
            if(move.from==StorageKind::ResourceBag && move.to==StorageKind::ResourceBag && move.from_bag==move.to_bag) {
                // A same-bag swap moves both footprints at once. Checking each
                // slot against a layout that only ever excludes its own item
                // never sees the other item's new footprint, so the two new
                // positions can overlap each other (docs/open-defects.md).
                // Leave both out, place the incoming item, then check the
                // outgoing one against that same updated layout.
                auto layout=bag_layout(*to_bag,move.to_slot);
                layout.release(move.from_slot,footprint_of(moving->variant));
                if(!layout.fits(move.to_slot,footprint_of(moving->variant))) return reject(StorageError::InvalidSlot);
                layout.place(move.to_slot,footprint_of(moving->variant));
                if(!layout.fits(move.from_slot,footprint_of(target->variant))) return reject(StorageError::InvalidSlot);
            } else {
                if(move.to==StorageKind::ResourceBag) {
                    auto layout=bag_layout(*to_bag,move.to_slot);
                    if(!layout.fits(move.to_slot,footprint_of(moving->variant))) return reject(StorageError::InvalidSlot);
                }
                if(move.from==StorageKind::ResourceBag) {
                    auto layout=bag_layout(*from_bag,move.from_slot);
                    if(!layout.fits(move.from_slot,footprint_of(target->variant))) return reject(StorageError::InvalidSlot);
                }
            }
            try { session.swap_items(source,move.from_slot,move.instance_id,destination,move.to_slot,target->id); }
            catch(const std::invalid_argument&) { return reject(StorageError::Failed); }
            return MoveResult{StorageError::Success,session.snapshot(),before};
        }
        try {
            if(target)
                if(partial) session.transfer_quantity(source,move.from_slot,destination,move.to_slot,
                                                      quantity,move.instance_id,limit,&rules_.definitions());
                else session.merge_stacks(source,move.from_slot,destination,move.to_slot,move.instance_id,limit,
                                          &rules_.definitions());
            else if(partial)
                session.split_stack(source,move.from_slot,quantity,new_id(),destination,move.to_slot,
                                    move.to==StorageKind::ResourceBag?to_bag->capacity()
                                    : move.to==StorageKind::Quest?kQuestStorageCapacity:before.backpack_capacity,move.instance_id);
            else if(move.from==StorageKind::Quest)  // and so into the quest storage (above)
                session.move_items({{source,move.from_slot,destination,move.to_slot,move.instance_id}});
            else if(move.from==StorageKind::Backpack && move.to==StorageKind::Backpack)
                session.move_backpack_item(move.from_slot,move.to_slot,move.instance_id);
            else if(move.from==StorageKind::Backpack && move.to==StorageKind::ResourceBag)
                session.move_to_resource_bag(move.to_bag,move.from_slot,move.to_slot,to_bag->capacity(),move.instance_id);
            else if(move.from==StorageKind::ResourceBag && move.to==StorageKind::Backpack)
                session.move_from_resource_bag(move.from_bag,move.from_slot,move.to_slot,move.instance_id);
            else if(move.from==StorageKind::ResourceBag)
                session.move_resource_bag_item(move.from_bag,move.from_slot,move.to_bag,move.to_slot,to_bag->capacity(),move.instance_id);
            else
                // InventorySession refuses non-empty bags. Bag modifiers are local
                // to that bag, so an empty bag cannot lower another container's cap.
                session.unequip_item(static_cast<EquipSlot>(move.from_slot),move.to_slot,move.instance_id);
        } catch(const std::invalid_argument&) { return reject(StorageError::Failed); }
        return MoveResult{StorageError::Success,session.snapshot(),before};
    }

uint32_t EquipmentService::plan_room(InventorySnapshot& trial,const ItemInstance& item,
        const std::function<std::string()>& new_id,std::vector<LootPlacement>& placed,
        std::vector<InventorySession::Grant>& grants,PlacementPolicy policy,bool single_stack) const {
    uint32_t left=item.quantity;
    bool own_id_used=false;
    // ponytail: a stack plan_room splits off (the stack limit) takes a fresh id and books no from_instance in the item ledger -- only the callers that mint one
    // id before the save (trade, mail, marketplace, corpse and pile takes, a player's split) pair it. Upgrade: return the pairs from plan_room if that gap matters.
    const auto fresh=[&](uint32_t n) {
        auto stack=item;
        stack.quantity=n;
        if(own_id_used || stack.id.empty()) stack.id=new_id();
        own_id_used=true;
        return stack;
    };
    const auto merge=[&](Container where,std::map<uint32_t,ItemInstance>& cells,uint32_t limit) {
        if(policy==PlacementPolicy::NewStacks) return;
        for(auto& [slot,held]:cells) {
            if(!left) return;
            const bool compatible=policy==PlacementPolicy::CompatibleStacks
                                      ? tops_up(held,item,&rules_.definitions())
                                      : CharacterInventory::same_stack(held,item,&rules_.definitions());
            if(!compatible || held.quantity>=limit) continue;
            if(single_stack && left>limit-held.quantity) continue;
            const uint32_t n=std::min(left,limit-held.quantity);
            InventorySession::Grant grant;
            grant.where=where; grant.slot=slot; grant.item=item; grant.item.quantity=n;
            grant.onto=held.id; grant.max_stack=limit;
            grants.push_back(grant);
            placed.push_back({where,slot,n,held.id,true});
            held.quantity+=n;
            left-=n;
        }
    };
    if(is_quest_item(item.variant)) {
        const uint32_t limit=std::max<uint32_t>(1,max_stack_of(item.variant,trial,Container::quest()));
        merge(Container::quest(),trial.quest,limit);
        while(left && (!single_stack || left<=limit)) {
            uint32_t slot=0;
            try { slot=trial.first_free_quest_slot(); }
            catch(const std::invalid_argument&) { break; }
            const uint32_t n=std::min(left,limit);
            InventorySession::Grant grant;
            grant.where=Container::quest(); grant.slot=slot; grant.item=fresh(n);
            trial.quest[slot]=grant.item;
            placed.push_back({grant.where,slot,n,grant.item.id,false});
            grants.push_back(std::move(grant));
            left-=n;
        }
    } else if(is_resource(item.variant)) {
        const auto footprint=footprint_of(item.variant);
        // The worn bags that take it, in accepting_slots' order (ItemDefinition::bag_rank); both walks below.
        const auto slots=accepting_slots(trial,item.variant);
        for(const auto bag:slots)
            merge(Container::resource_bag(bag),trial.resource_bags[bag],
                  std::max<uint32_t>(1,max_stack_of(item.variant,trial,Container::resource_bag(bag))));
        for(const auto bag:slots) {
            const auto worn=resource_bag(trial,bag);
            if(!left || !worn) continue;
            const uint32_t limit=std::max<uint32_t>(1,max_stack_of(item.variant,trial,Container::resource_bag(bag)));
            if(single_stack && left>limit) continue;
            for(uint32_t cell=0;cell<worn->capacity() && left;++cell) {
                if(!bag_layout(*resource_bag(trial,bag)).fits(cell,footprint)) continue;
                const uint32_t n=std::min(left,limit);
                InventorySession::Grant grant;
                grant.where=Container::resource_bag(bag); grant.slot=cell; grant.bag_capacity=worn->capacity();
                grant.item=fresh(n);
                trial.resource_bags[bag][cell]=grant.item;
                placed.push_back({grant.where,cell,n,grant.item.id,false});
                grants.push_back(std::move(grant));
                left-=n;
            }
        }
    } else {
        const uint32_t limit=std::max<uint32_t>(1,max_stack_of(item.variant,trial,Container::backpack()));
        merge(Container::backpack(),trial.backpack,limit);
        while(left && (!single_stack || left<=limit)) {
            uint32_t slot=0;
            try { slot=trial.first_free_backpack_slot(); }
            catch(const std::invalid_argument&) { break; }
            const uint32_t n=std::min(left,limit);
            InventorySession::Grant grant;
            grant.slot=slot; grant.item=fresh(n);
            trial.backpack[slot]=grant.item;
            placed.push_back({grant.where,slot,n,grant.item.id,false});
            grants.push_back(std::move(grant));
            left-=n;
        }
    }
    return left;
}

std::optional<std::string> EquipmentService::output_capacity_refusal(const InventorySnapshot& before,
        const std::string& class_name,std::span<const CraftOutput> outputs,const std::vector<InventorySession::Take>& takes) const {
    try {
        if(outputs.size()>kMaxCapacityOutputs) throw std::invalid_argument("Too many capacity outputs");
        // A lower bound on placement WORK, not available space: even the largest applicable stack
        // cannot put this quantity into fewer receipts. Reject giant requests before making any stacks.
        uint64_t minimum_placements=0;
        for(const auto& output:outputs) {
            if(!output.item_id || !output.quantity) throw std::invalid_argument("An output makes at least one known item");
            const auto& definition=rules_.definitions().at(output.item_id); // no unknown-as-backpack fallback
            if(!definition.max_stack_size || !definition.footprint.width || !definition.footprint.height)
                throw std::invalid_argument("Invalid output definition");
            const ItemVariant variant{output.item_id,0};
            if(!equipment_.known(variant)) throw std::invalid_argument("Unknown item for this catalog");
            uint32_t largest=definition.max_stack_size;
            if(is_resource(variant) && !is_quest_item(variant))
                for(const auto bag:accepting_slots(before,variant))
                    largest=std::max(largest,max_stack_of(variant,before,Container::resource_bag(bag)));
            minimum_placements+=1+(static_cast<uint64_t>(output.quantity)-1)/largest;
            if(minimum_placements>kMaxCapacityPlacements)
                throw std::invalid_argument("Output capacity planning work limit exceeded");
            // The exact creation policy used at claim, with a fixed valid time, never a clock read. stage_craft asks it
            // again per output while it places; asked here for every output first, a recipe with no policy is never told
            // "Backpack full" because an earlier output did not fit.
            if(!rules_.create(output.item_id,1,output.quality))
                throw std::invalid_argument("No creation policy for a crafted item");
        }
        size_t next_placeholder=0;
        const auto placeholder=[&] {
            if(next_placeholder>=kMaxCapacityPlacements)
                throw std::invalid_argument("Output capacity planning work limit exceeded");
            // Deliberately not a real GUID: these ids never leave the staged copy.
            return std::string("capacity:")+std::to_string(++next_placeholder);
        };
        // The craft's own staging (see craft_equipped_refusal), so the question and the act cannot drift apart: the takes
        // the craft or the queue makes, creation time 1 (as above), and the ids it draws are the placeholders.
        stage_craft(before,class_name,takes,std::vector<CraftOutput>(outputs.begin(),outputs.end()),
                    placeholder,1,std::vector<std::string>{});
    } catch(const std::invalid_argument& ex) { return std::string(ex.what()); }
    return std::nullopt;
}

EquipmentService::BagRepairPlan EquipmentService::plan_bag_repair(const InventorySnapshot& inventory,
        const std::function<std::string()>& new_id) const {
    BagRepairPlan result;
    result.before=inventory;
    result.inventory=inventory;
    using Source=BagRepairPlan::Source;
    using Reason=BagRepairPlan::SkipReason;
    std::vector<Source> pending;
    const auto inspect=[&](Container from,const std::map<uint32_t,ItemInstance>& cells,bool known_bag) {
        for(const auto& [slot,item]:cells) {
            Source source{item,from,slot};
            const auto skip=[&](Reason reason){ result.skipped.push_back({source,reason}); };
            if(!known_bag) { skip(Reason::UnknownBag); continue; }
            try { (void)rules_.definitions().at(item.variant.item_id); }
            catch(const std::invalid_argument&) { skip(Reason::UnknownDefinition); continue; }
            if(carried_on_back(item.variant)) { skip(Reason::Cargo); continue; }
            // Without quest data, a known definition still cannot be classified
            // safely as ordinary/resource rather than quest. Do not guess it away.
            if(!knows_quest_items()) { skip(Reason::MissingQuestCatalog); continue; }
            if(item.id.empty() || !item.quantity || !item.creation) { skip(Reason::InvalidStack); continue; }
            // The login's sort (sort_quest_items) runs right after and moves every quest item, worn ones
            // included, to the quest storage, and what the quest storage holds that is no resource out of it. The
            // repair plans what the sort leaves: a resource not in a bag that takes it, an ordinary item in a bag.
            if(is_quest_item(item.variant)) continue;
            const bool bagged=from.kind==ContainerKind::ResourceBag;
            const bool correct=is_resource(item.variant) ? bagged && bag_accepts(inventory,from.bag,item.variant) : !bagged;
            if(!correct) pending.push_back(std::move(source));
        }
    };
    inspect(Container::backpack(),inventory.backpack,true);
    inspect(Container::quest(),inventory.quest,true);
    for(const auto bag:kResourceBagSlots)
        inspect(Container::resource_bag(bag),inventory.resource_bag(bag),resource_bag(inventory,bag).has_value());

    // A relocation can free the last cell needed by an earlier source. Retry
    // only failed sources until no move succeeds, so a rerun cannot discover
    // additional room created by this same plan.
    while(!pending.empty()) {
        std::vector<Source> remaining;
        bool moved=false;
        for(const auto& source:pending) {
            auto trial=result.inventory;
            CharacterInventory::container(trial,source.from).erase(source.from_slot);
            std::vector<LootPlacement> placed;
            std::vector<InventorySession::Grant> grants;
            // Only destination resource-bag caps may require repair splits.
            const bool single_stack=!is_resource(source.item.variant);
            if(plan_room(trial,source.item,new_id,placed,grants,PlacementPolicy::NewStacks,single_stack)) {
                remaining.push_back(source);
                continue;
            }
            result.inventory=std::move(trial);
            result.moves.push_back({source,std::move(placed)});
            moved=true;
        }
        pending=std::move(remaining);
        if(!moved) break;
    }
    result.leftovers=std::move(pending);
    return result;
}

EquipmentService::BagRepairPlan EquipmentService::repair_bags(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::function<std::string()>& new_id,bool apply) const {
    // Load the persisted value directly: InventorySession::restore may sort
    // quest contents before this planner has a chance to inspect them.
    const auto saved=repository_.load(owner);
    if(!saved) {
        BagRepairPlan result;
        result.before.owner_id=owner;
        result.before.class_name=class_name;
        result.before.backpack_capacity=backpack_capacity;
        result.inventory=result.before;
        return result;
    }
    auto result=plan_bag_repair(*saved,new_id);
    if(apply && !result.moves.empty())
        result.inventory.revision=repository_.save_from(result.inventory,result.before.revision);
    return result;
}

EquipmentService::CraftResult EquipmentService::craft_items(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::vector<InventorySession::Take>& takes,
        const std::vector<CraftOutput>& outputs,const std::function<std::string()>& new_id,uint64_t creation_time,
        const std::vector<std::string>& given_up) const {
    InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
    CraftResult result;
    result.before=session.snapshot();
    auto staging=stage_craft(result.before,class_name,takes,outputs,new_id,creation_time,given_up);
    result.made=std::move(staging.made);
    session.take_and_grant(takes,staging.grants,given_up);
    result.inventory=session.snapshot();
    return result;
}

EquipmentService::TierUpResult EquipmentService::tier_up(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::string& used_id,uint32_t rate,uint64_t into,
        const std::function<std::string()>& new_id,uint64_t creation_time) const {
    if(!rate || !into) throw std::invalid_argument("Nothing to tier up into");
    InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
    TierUpResult result;
    result.before=session.snapshot();
    result.inventory=result.before;
    const auto refuse=[&](TierUpResult::Status status){ result.status=status; return result; };
    bool held=false;
    if(const auto it=std::find_if(result.before.backpack.begin(),result.before.backpack.end(),
                                 [&](const auto& entry){ return entry.second.id==used_id; });
       it!=result.before.backpack.end()) {
        result.taken=it->second; result.from=Container::backpack(); result.from_slot=it->first; held=true;
    }
    for(const auto& [bag,entries]:result.before.resource_bags)
        for(const auto& [cell,item]:entries)
            if(!held && item.id==used_id) {
                result.taken=item; result.from=Container::resource_bag(bag); result.from_slot=cell; held=true;
            }
    for(const auto& [slot,item]:result.before.quest)
        if(!held && item.id==used_id) {
            result.taken=item; result.from=Container::quest(); result.from_slot=slot; held=true;
        }
    if(!held) return refuse(TierUpResult::Status::NotHeld);
    if(result.taken.quantity<rate) return refuse(TierUpResult::Status::ShortStack);
    result.taken_quantity=rate;
    const auto creation=rules_.create(into,creation_time);
    if(!creation) throw std::invalid_argument("No creation policy for the next tier");
    result.made=ItemInstance{new_id(),{into,0},creation,1};
    auto staged=result.before;
    take_from(staged,{used_id,rate});
    std::vector<LootPlacement> placed;
    std::vector<InventorySession::Grant> grants;
    if(plan_room(staged,result.made,new_id,placed,grants,PlacementPolicy::EqualStacks))
        return refuse(TierUpResult::Status::NoRoom);
    const auto& placement=placed.front();
    result.to=placement.where; result.to_slot=placement.slot; result.merged=placement.merged;
    const auto& cells=CharacterInventory::container(std::as_const(staged),result.to);
    result.stack_after=cells.at(result.to_slot).quantity;
    session.take_and_grant({{used_id,rate}},grants);
    result.inventory=session.snapshot();
    return result;
}

EquipmentService::GrantResult EquipmentService::grant_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                           uint64_t item_id,uint32_t quantity,std::optional<uint32_t> slot,
                           const std::function<std::string()>& new_id,uint64_t creation_time,
                           std::optional<uint32_t> quality,std::optional<CrateOrigin> origin,bool top_up) const {
        const auto creation=rules_.create(item_id,creation_time,quality);
        if(!creation) throw std::invalid_argument("No creation policy for the requested item");
        const ItemVariant variant{item_id,0};
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        const auto before=session.snapshot();
        if(!quantity) throw std::invalid_argument("Quantity must be positive");
        // `origin` is a vendor's stamp: the node a certificate was bought at
        // (captured_trade_certificate_add_bonfire_pkt690).
        GrantResult result{ItemInstance{new_id(),variant,creation,quantity,std::move(origin)},Container::backpack(),0,{}};
        // A grant that names no cell is placed by the planner.
        if(!slot) {
            // Kept apart (`top_up` false), a grant may span several cells, whole or not at all: a loot pile's slot holds
            // what was rolled, above the stack limit (a treasure's Dull Glint x1269, stack 10), and the client plans its
            // take into as many cells (#1709, #1756). Topping up, a grant keeps its one destination stack.
            const bool single_stack=top_up;
            if(is_resource(variant) && !is_quest_item(variant))
                (void)accepting_bags(before,variant); // retain no-bag/type errors, not NoRoom
            else if(single_stack && quantity>max_stack_of(variant,before,is_quest_item(variant)?Container::quest():Container::backpack()))
                throw std::invalid_argument("Quantity exceeds the item's stack limit");
            auto trial=before;
            std::vector<LootPlacement> placed;
            std::vector<InventorySession::Grant> grants;
            // A quest item goes to the quest storage and nowhere else (docs/inventory-domain.md "Quest items"), onto
            // an equal stack the whole quantity fits on as a resource joins its bag's: retail's quest storages hold
            // stacks (x9, x13), though no capture shows the Add of one. It and a resource topping up join by
            // same_stack as they always have; a backpack item tops up only a stack nothing else tells apart
            // (tops_up), and only when the caller lets it (`top_up` false: a gathering roll, a loot
            // pile's take; docs/inventory-domain.md "Grants top up an equal stack"). An item of MaxStackSize 1, the
            // caravan's deploy item whose id its vehicle names, never joins one.
            const auto policy=is_quest_item(variant) || (top_up && is_resource(variant)) ? PlacementPolicy::EqualStacks
                              : top_up ? PlacementPolicy::CompatibleStacks : PlacementPolicy::NewStacks;
            auto left=plan_room(trial,result.item,new_id,placed,grants,policy,single_stack);
            // Kept apart (`top_up` false: a loot pile's take), a resource without free cells for all of it still joins
            // equal stacks with room, as every resource grant did before, rather than be refused. The plan starts over:
            // the cells the first one took are free again.
            if(left && policy==PlacementPolicy::NewStacks && is_resource(variant)) {
                trial=before; placed.clear(); grants.clear();
                left=plan_room(trial,result.item,new_id,placed,grants,PlacementPolicy::EqualStacks,single_stack);
            }
            if(left) {
                if(is_resource(variant) && !is_quest_item(variant))
                    throw NoRoom("No room in the worn resource bags for that quantity");
                throw std::invalid_argument(is_quest_item(variant) ? "Quest items full" : "Backpack full");
            }
            result.container=placed.front().where; result.slot=placed.front().slot;
            result.item=CharacterInventory::container(std::as_const(trial),result.container).at(result.slot);
            session.take_and_grant({},grants);
            result.inventory=session.snapshot();
            return result;
        }
        // Explicit targets keep their existing validation; they are not automatic routing. A grant reaches here only
        // with its `slot` named; a slot-less one was placed above.
        if(is_quest_item(variant)) {
            if(quantity>max_stack_of(variant,before,Container::quest())) throw std::invalid_argument("Quantity exceeds the item's stack limit");
            result.container=Container::quest(); result.slot=*slot;
            session.grant_quest_item(result.slot,result.item);
        } else if(is_resource(variant)) {
            // Destination: the cell `slot` names, in the first accepting bag (in accepting_slots' order,
            // ItemDefinition::bag_rank) whose stack limit takes the quantity.
            auto bags=accepting_bags(before,variant);
            const auto footprint=footprint_of(variant);
            for(const auto& worn:bags) {
                if(quantity>max_stack_of(variant,before,Container::resource_bag(worn.slot))) continue;
                const auto layout=bag_layout(worn);
                if(!layout.fits(*slot,footprint)) throw std::invalid_argument("Item does not fit at that bag position");
                result.container=Container::resource_bag(worn.slot); result.slot=*slot;
                session.grant_bag_item(worn.slot,*slot,worn.capacity(),result.item);
                result.inventory=session.snapshot();
                return result;
            }
            throw NoRoom("No room in the worn resource bags for that quantity");
        } else {
            if(quantity>max_stack_of(variant,before,Container::backpack())) throw std::invalid_argument("Quantity exceeds the item's stack limit");
            result.slot=*slot;
            session.grant_item(result.slot,result.item);
        }
        result.inventory=session.snapshot();
        return result;
    }

EquipmentService::PartialGrant EquipmentService::grant_up_to(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                             uint64_t item_id,uint32_t quantity,const std::function<std::string()>& new_id,
                             uint64_t creation_time,std::optional<uint32_t> quality,bool top_up) const {
        const auto creation=rules_.create(item_id,creation_time,quality);
        if(!creation) throw std::invalid_argument("No creation policy for the requested item");
        const ItemVariant variant{item_id,0};
        if(!quantity) throw std::invalid_argument("Quantity must be positive");
        // A quest item goes to the quest storage, all or nothing, even one tagged a resource.
        if(is_quest_item(variant))
            return {quantity,grant_item(owner,class_name,backpack_capacity,item_id,quantity,std::nullopt,
                                        new_id,creation_time,quality,std::nullopt,/*top_up=*/false).inventory};
        if(!is_resource(variant) && !top_up) {
            // A backpack item lands as stacks of at most its limit: a tamed bear or mount (MaxStackSize 1) rolled x2
            // at a Husbandry station was refused whole by grant_item's limit check and the claim did nothing (#115).
            // A full backpack stops the pile with what landed, as the bags do below; nothing landed rethrows.
            const uint32_t limit=std::max<uint32_t>(1,max_stack_of(variant));
            uint32_t remaining=quantity,granted=0;
            std::optional<InventorySnapshot> last;
            try {
                while(remaining) {
                    const uint32_t place=std::min(remaining,limit);
                    last=grant_item(owner,class_name,backpack_capacity,item_id,place,std::nullopt,new_id,creation_time,
                                    quality,std::nullopt,/*top_up=*/false).inventory;
                    remaining-=place; granted+=place;
                }
            } catch(const std::exception&) {
                if(!granted) throw;
            }
            return {granted,*last};
        }
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        const auto before=session.snapshot();
        if(is_resource(variant)) (void)accepting_bags(before,variant);
        auto trial=before;
        std::vector<LootPlacement> placed;
        std::vector<InventorySession::Grant> grants;
        const auto policy=is_resource(variant) ? PlacementPolicy::EqualStacks : PlacementPolicy::CompatibleStacks;
        const uint32_t remaining=plan_room(trial,ItemInstance{"",variant,creation,quantity},new_id,placed,grants,policy);
        // A partial receipt still commits all its fragments together; zero room saves nothing.
        if(!grants.empty()) session.take_and_grant({},grants);
        return {quantity-remaining,session.snapshot()};
    }

EquipmentService::MoveResult EquipmentService::destroy_item(const std::string& owner,const std::string& class_name,
                            uint32_t backpack_capacity,const StorageRemoval& removal) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        const auto before=session.snapshot();
        auto reject=[&](StorageError error){ return MoveResult{error,before,before}; };
        if(removal.instance_id.empty()) return reject(StorageError::InvalidItem);
        // Worn equipment is not destroyed where it is worn: the client
        // unequips first, and a worn bag would take its contents with it.
        if(removal.from==StorageKind::Equipment) return reject(StorageError::InvalidEvent);
        uint32_t held_quantity=0;
        if(removal.from==StorageKind::Backpack || removal.from==StorageKind::Quest) {
            // The Quest Items tab's own delete (UInventory::PromptDeleteQuestItem) is a Remove on the quest storage.
            const auto& cells=removal.from==StorageKind::Quest ? before.quest : before.backpack;
            const auto it=cells.find(removal.slot);
            if(it==cells.end() || it->second.id!=removal.instance_id) return reject(StorageError::NoItemInSlot);
            held_quantity=it->second.quantity;
        } else {
            const auto bag=resource_bag(before,removal.from_bag);
            if(!bag) return reject(StorageError::InvalidContainer);
            const auto it=bag->items.find(removal.slot);
            if(it==bag->items.end() || it->second.id!=removal.instance_id) return reject(StorageError::NoItemInSlot);
            // resource_bag returns a copy; keep the quantity before that copy leaves scope.
            held_quantity=it->second.quantity;
        }
        // A count the client named has to be this stack. Zero means the whole
        // stack, the same as a move that omits the count (apply_move). A
        // smaller count would be a split followed by a removal, and no capture
        // of the client asking for one exists. A larger count is a stale
        // stack: deleting what is left would not be the count the client chose.
        // Either mismatch is refused, and the handler logs it.
        if(removal.quantity && removal.quantity!=held_quantity) return reject(StorageError::InvalidEvent);
        session.remove_item(removal.instance_id);
        MoveResult result{StorageError::Success,before,before};
        result.inventory=session.snapshot();
        return result;
    }

InventorySnapshot EquipmentService::remove_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                  const std::string& instance_id) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        session.remove_item(instance_id);
        return session.snapshot();
    }

std::optional<InventorySnapshot> EquipmentService::take_stacks(const std::string& owner,const std::string& class_name,
                                                               uint32_t backpack_capacity,const std::vector<InventorySession::StackTake>& takes) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        try { session.take_stacks(takes); } catch(const std::invalid_argument&) { return std::nullopt; }
        return session.snapshot();
    }

std::optional<EquipSlot> EquipmentService::equip_slot_for(const std::string& class_name,ItemVariant variant,
                                            const InventorySnapshot* inventory) const {
        // The class starter names the slots an item sits in. The first one still free wins, so a Mage with a Book in
        // 17 right-clicking a Focus (starter 18, then 16) gets 16 and keeps the Book (docs/inventory-domain.md rule 8);
        // with every named slot taken the first one is the fallback below.
        std::optional<EquipSlot> starter;
        for(const auto& entry:equipment_.for_class(class_name)) if(entry.variant==variant) {
            if(!inventory || (!inventory->equipment.contains(entry.slot) && !blocked_by_two_hander(*inventory,entry.slot))) return entry.slot;
            if(!starter) starter=entry.slot;
        }
        std::optional<EquipSlot> first;
        try {
            const auto& slots=rules_.definitions().at(variant.item_id).equip_slots;
            // A two-handed weapon names both hands of its set; it is held in the main
            // hand (replacing what is there), never put into the free off hand.
            if(two_handed(slots,kMeleeHands)) return kMeleeHands.main;
            if(two_handed(slots,kRangedHands)) return kRangedHands.main;
            for(const auto raw:slots) {
                const auto slot=static_cast<EquipSlot>(raw);
                if(!supported_slot(slot)) continue;
                if(!first) first=slot;
                // An off hand behind a worn two-hander is not free: a Focus ([16, 18]) with a Book ([17, 18]) worn
                // swaps into 16 and leaves the Book where it is, instead of going into 18 beside it.
                if(inventory && !inventory->equipment.contains(slot) && !blocked_by_two_hander(*inventory,slot)) return slot;
            }
        } catch(const std::invalid_argument&) {}
        return first ? first : starter;
    }

bool EquipmentService::blocked_by_two_hander(const InventorySnapshot& inventory,EquipSlot slot) const {
        const auto set=weapon_set_of(slot);
        if(!set || slot!=set->off) return false;
        const auto main=inventory.equipment.find(set->main);
        if(main==inventory.equipment.end()) return false;
        try { return two_handed(rules_.definitions().at(main->second.variant.item_id).equip_slots,*set); }
        catch(const std::invalid_argument&) { return false; }  // an item the catalog does not know holds one hand
    }

EquipmentService::HandPlan EquipmentService::hand_plan(const InventorySnapshot& inventory,ItemVariant variant,EquipSlot slot) const {
        HandPlan plan;
        const auto worn=[&](EquipSlot s){ return inventory.equipment.contains(s); };
        const auto set=weapon_set_of(slot);
        if(!set) { if(worn(slot)) plan.off.push_back(slot); return plan; }
        bool two=false;
        try { two=two_handed(rules_.definitions().at(variant.item_id).equip_slots,*set); }
        catch(const std::invalid_argument&) {}  // an item the catalog does not know holds one hand
        if(two) {
            // Held in the main hand and takes the off hand with it; the off hand is never its place.
            if(slot==set->off) { plan.status=StorageError::InvalidSlot; return plan; }
            if(worn(set->main)) plan.off.push_back(set->main);
            if(worn(set->off)) plan.off.push_back(set->off);
            return plan;
        }
        // Rule 4, the owner's choice (2026-10-28), not retail-cited: an off-hand item put on while a two-hander is
        // worn in the main hand takes the two-hander off. Main hand first, as every plan lists its items.
        if(slot==set->off && blocked_by_two_hander(inventory,slot)) plan.off.push_back(set->main);
        if(worn(slot)) plan.off.push_back(slot);
        return plan;
    }

EquipmentService::StorageError EquipmentService::equip_from_backpack(InventorySession& session,const InventorySnapshot& before,
        const std::string& class_name,uint32_t from_slot,const std::string& id,EquipSlot slot) const {
        // The caller has checked permits(class_name, variant, slot): apply_move before its quantity/swap checks,
        // activate_item with the target.
        const auto& item=before.backpack.at(from_slot);
        // A swap would put the worn crate into the backpack, which a crate never enters (holds_cargo): a
        // crate from the bags goes onto an empty back only, as a drag onto a taken slot 53 is refused.
        if(holds_cargo(slot) && before.equipment.contains(slot)) return StorageError::InvalidEvent;
        const auto plan=hand_plan(before,item.variant,slot);
        if(plan.status!=StorageError::Success) return plan.status;
        // k items coming off need k cells: the one the incoming item leaves and k-1 others free.
        uint32_t free_cells=0;
        for(uint32_t cell=0;cell<before.backpack_capacity;++cell) if(!before.backpack.contains(cell)) ++free_cells;
        if(free_cells+1<plan.off.size()) return StorageError::SlotLimitReached;
        // One item off goes into the cell the incoming item leaves, as a swap always has. Two: retail's placement
        // (docs/inventory-domain.md "Two hands (2026-10-28)"), the incoming item's cell counting as free once it
        // leaves and each item, main hand first, taking the lowest free cell. Both captures read so: melee, the
        // main hand's item to cell 4 and the off hand's to the greatsword's cell 5; ranged, the first to the bow's
        // own cell 12 and the second to 13.
        std::vector<InventorySession::TakeOff> off;
        uint32_t cell=0;
        for(const auto worn:plan.off) {
            if(plan.off.size()==1) cell=from_slot;
            else while(before.backpack.contains(cell) && cell!=from_slot) ++cell;
            off.push_back({worn,before.equipment.at(worn).id,cell++});
        }
        session.equip_taking_off(from_slot,slot,id,off);
        return StorageError::Success;
    }

EquipmentService::ActivationResult EquipmentService::activate_item(const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
                                   bool from_equipment,uint32_t slot,const std::string& instance_id,int32_t requested_slot) const {
        InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
        const auto before=session.snapshot();
        auto reject=[&](StorageError error){ return ActivationResult{error,before,before}; };
        if(instance_id.empty()) return reject(StorageError::InvalidItem);
        try {
            if(from_equipment) {
                const auto equip_slot=static_cast<EquipSlot>(slot);
                if(!supported_slot(equip_slot)) return reject(StorageError::InvalidSlot);
                if(holds_cargo(equip_slot)) return reject(StorageError::InvalidEvent);
                const auto worn=before.equipment.find(equip_slot);
                if(worn==before.equipment.end() || worn->second.id!=instance_id) return reject(StorageError::NoItemInSlot);
                session.unequip_item(equip_slot,before.first_free_backpack_slot(),instance_id);
            } else {
                const auto item=before.backpack.find(slot);
                if(item==before.backpack.end() || item->second.id!=instance_id) return reject(StorageError::NoItemInSlot);
                std::optional<EquipSlot> target;
                if(requested_slot>=0 && supported_slot(static_cast<EquipSlot>(requested_slot))) target=static_cast<EquipSlot>(requested_slot);
                else target=equip_slot_for(class_name,item->second.variant,&before);
                if(!target || !equipment_.permits(class_name,item->second.variant,*target)) return reject(StorageError::InvalidItem);
                const auto status=equip_from_backpack(session,before,class_name,slot,instance_id,*target);
                if(status!=StorageError::Success) return reject(status);
            }
        } catch(const std::invalid_argument&) { return reject(StorageError::Failed); }
        return ActivationResult{StorageError::Success,session.snapshot(),before};
    }

std::vector<EquipmentService::ResourceBagContainer> EquipmentService::accepting_bags(const InventorySnapshot& before,ItemVariant variant) const {
        // accepting_slots' bags in its order, as tier_up takes them: the preference is kept there only.
        std::vector<ResourceBagContainer> bags;
        for(const auto slot:accepting_slots(before,variant)) bags.push_back(*resource_bag(before,slot));
        // None takes it: say first whether that is because no bag with a known grid is worn at all.
        if(bags.empty() && resource_bags(before).empty()) throw std::invalid_argument("No resource bag with a known grid is worn");
        if(bags.empty()) throw std::invalid_argument("No worn resource bag accepts this item");
        return bags;
    }

// craft_items' staging: the given-up worn items taken off a copy of `before`, the takes applied to it, and every
// output placed where craft_items puts it (plan_room, the one planner every grant shares), throwing the words
// craft_items throws. Nothing is stored. craft_equipped_refusal runs this same code.
EquipmentService::CraftStaging EquipmentService::stage_craft(const InventorySnapshot& before,const std::string& class_name,
        const std::vector<InventorySession::Take>& takes,const std::vector<CraftOutput>& outputs,
        const std::function<std::string()>& new_id,uint64_t creation_time,const std::vector<std::string>& given_up) const {
    auto staged=before;  // the takes applied; each new stack marked where it goes
    for(const auto& id:given_up) {
        const auto worn=std::find_if(staged.equipment.begin(),staged.equipment.end(),
                                    [&](const auto& entry){ return entry.second.id==id; });
        if(worn==staged.equipment.end()) throw std::invalid_argument("The given-up item is not worn");
        staged.equipment.erase(worn);
    }
    for(const auto& take:takes) take_from(staged,take);
    CraftStaging result;
    auto& grants=result.grants;
    for(const auto& output:outputs) {
        if(!output.quantity) throw std::invalid_argument("An output makes at least one");
        const auto creation=rules_.create(output.item_id,creation_time,output.quality);
        if(!creation) throw std::invalid_argument("No creation policy for a crafted item");
        const ItemVariant variant{output.item_id,0};
        ItemInstance item{"",variant,creation,output.quantity,output.origin};
        // A weapon that would take the other hand off (a two-hander over a worn off hand) goes to the bags
        // instead: a craft never unequips what the player did not ask to.
        const auto hands_free=[&]{ const auto hands=hand_plan(staged,variant,*output.equip);
                                   return hands.status==StorageError::Success && hands.off.empty(); };
        if(output.equip && output.quantity==1 && supported_slot(*output.equip) &&
           !staged.equipment.contains(*output.equip) && equipment_.permits(class_name,variant,*output.equip) &&
           !is_quest_item(variant) && hands_free()) {
            InventorySession::Grant grant;
            grant.equipped=*output.equip;
            item.id=new_id(); grant.item=item;
            staged.equipment[*output.equip]=item;
            result.made.push_back(item);
            grants.push_back(std::move(grant));
            continue;
        }
        if(output.equip_only)
            throw std::invalid_argument(output.equip && staged.equipment.contains(*output.equip)
                                            ? "The equipment slot it goes into is taken"
                                            : "It can only go into its equipment slot");
        // A quest output joins an equal quest stack even without output.top_up, by same_stack as it always has; so does a
        // resource that asks (`equal_stacks`: a processing claim's dry run, placed as grant_up_to places the roll).
        const auto policy=is_quest_item(variant) || (output.equal_stacks && is_resource(variant)) ? PlacementPolicy::EqualStacks
                          : output.top_up ? PlacementPolicy::CompatibleStacks : PlacementPolicy::NewStacks;
        std::vector<LootPlacement> placed;
        if(plan_room(staged,item,new_id,placed,grants,policy)) {
            if(is_quest_item(variant)) throw std::invalid_argument("Quest items full");
            if(is_resource(variant)) throw std::invalid_argument("No room in the worn resource bags");
            throw std::invalid_argument("Backpack full");
        }
        for(const auto& placement:placed) {
            const auto& cells=CharacterInventory::container(std::as_const(staged),placement.where);
            auto share=cells.at(placement.slot);
            share.quantity=placement.quantity;
            result.made.push_back(std::move(share));
        }
    }
    return result;
}

std::vector<EquipmentService::CraftOutput> EquipmentService::with_crate(std::vector<CraftOutput> beside,uint64_t item_id,
        EquipSlot slot,std::optional<uint32_t> quality,std::optional<CrateOrigin> origin) {
        CraftOutput crate;
        crate.item_id=item_id; crate.quality=quality; crate.equip=slot; crate.origin=std::move(origin); crate.equip_only=true;
        beside.push_back(std::move(crate));
        return beside;
    }

std::optional<std::string> EquipmentService::craft_equipped_refusal(const InventorySnapshot& before,const std::string& class_name,
        const std::vector<InventorySession::Take>& takes,uint64_t item_id,EquipSlot slot,
        std::optional<uint32_t> quality,const std::vector<CraftOutput>& beside) const {
        // The ids the staging would draw are not kept, and any creation time but 0 will do: ItemCreationState::validate
        // refuses 0, and a refused creation reads as an item with no creation policy.
        try {
            stage_craft(before,class_name,takes,with_crate(beside,item_id,slot,quality,std::nullopt),
                        []{ return std::string(); },1,std::vector<std::string>{});
        } catch(const std::invalid_argument& ex) { return std::string(ex.what()); }
        return std::nullopt;
    }

std::optional<std::string> EquipmentService::craft_items_refusal(const std::string& owner,const std::string& class_name,
        uint32_t backpack_capacity,const std::vector<InventorySession::Take>& takes,const std::vector<CraftOutput>& outputs,
        const std::vector<std::string>& given_up) const {
    // craft_items' own reads and staging, without the write; any creation time but 0 will do (see craft_equipped_refusal).
    InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
    try {
        stage_craft(session.snapshot(),class_name,takes,outputs,[]{ return std::string(); },1,given_up);
    } catch(const std::invalid_argument& ex) { return std::string(ex.what()); }
    return std::nullopt;
}

EquipmentService::RestoreEquippedResult EquipmentService::restore_equipped(
        const std::string& owner,const std::string& class_name,uint32_t backpack_capacity,
        EquipSlot slot,const ItemInstance& taken,uint32_t quantity,
        const std::function<std::string()>& new_id) const {
    if (!supported_slot(slot) || is_resource_bag_slot(slot))
        throw std::invalid_argument("Unsupported equip slot");
    if (!quantity || quantity > taken.quantity)
        throw std::invalid_argument("Restore quantity exceeds what was taken");
    InventorySession session(equipment_,repository_,owner,class_name,backpack_capacity);
    RestoreEquippedResult result;
    result.before=session.snapshot();
    result.inventory=result.before;

    // 1. Same stack (or another compatible stack of the same item) is worn in `slot`: increment in place if room allows.
    if (const auto worn=result.before.equipment.find(slot); worn!=result.before.equipment.end()) {
        const bool same_id=(worn->second.id==taken.id);
        if (same_id || tops_up(worn->second,taken,&rules_.definitions())) {
            const uint32_t base_limit=std::max<uint32_t>(1,max_stack_of(worn->second.variant));
            const uint32_t limit=same_id ? std::max(base_limit,taken.quantity) : base_limit;
            if (worn->second.quantity<limit && quantity<=limit-worn->second.quantity) {
                const bool matches_before=same_id && (worn->second.quantity+quantity==taken.quantity);
                session.add_to_equipped(slot,quantity,worn->second.id,limit);
                result.placement=RestoreEquippedResult::Placement::IncrementedSlot;
                result.in_place=matches_before;
                result.inventory=session.snapshot();
                return result;
            }
        }
        return result;
    }

    // 2. `slot` is empty: re-place under `taken.id` only when the take emptied the stack (so `taken.id` left
    //    storage and item.instances); otherwise mint a fresh id so it cannot collide with a moved stack.
    if (!equipment_.permits(class_name,taken.variant,slot) || blocked_by_two_hander(result.before,slot))
        return result;
    if (!taken.creation) throw std::invalid_argument("Restored item needs creation state");
    ItemInstance restored=taken;
    restored.quantity=quantity;
    if (taken.quantity==quantity) {
        session.grant_equipped(slot,std::move(restored));
        result.placement=RestoreEquippedResult::Placement::ReplacedSlot;
        result.in_place=true;
        result.inventory=session.snapshot();
        return result;
    }
    if (!new_id) throw std::invalid_argument("A fresh instance id is required to restore the item");
    restored.id=new_id();
    session.grant_equipped(slot,std::move(restored));
    result.placement=RestoreEquippedResult::Placement::MintedInSlot;
    result.in_place=false;
    result.inventory=session.snapshot();
    return result;
}

}  // namespace aoc::items
