#include "world/container/ContainerKind.hpp"
#include "world/inventory/Inventory.hpp"

#include <unordered_map>
#include "world/crafting/Recipes.hpp"
#include "world/inventory/ItemNbt.hpp"

#include "world/level/block/BlockCatalog.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <tuple>
#include <limits>
#include <string>

namespace perlite {
    namespace proto = proto2259;
    using Container = proto::ContainerSlotType;
    using Action = proto::ItemStackRequestActionsEntryTypeId;

    int MaxStack(int16_t networkId) {
        const CatalogItem* item = BlockCatalog::Instance().ItemById(networkId);
        if (!item)
            return 64;
        const std::string& n = item->name;
        const auto ends = [&](const char* suffix) {
            const std::string s = suffix;
            return n.size() >= s.size() && n.compare(n.size() - s.size(), s.size(), s) == 0;
        };
        const auto has = [&](const char* s) { return n.contains(s); };
        if (ends("_shulker_box") || n == "minecraft:shulker_box")
            return 1;
        if (item->maxStack > 0)
            return item->maxStack; // straw beds, unlike regular beds, stack to 16.
        if (ends("_bed") || n == "minecraft:bed")
            return 1;
        if (!item->block) {
            if (has("_sword") || has("_pickaxe") || has("_axe") || has("_shovel") || has("_hoe") ||
                has("_helmet") || has("_chestplate") || has("_leggings") || has("_boots") ||
                has("_horse_armor") || has("_boat") || has("_raft") || has("_minecart") || has("_bed") ||
                has("_bundle") || has("_harness") || has("potion") || has("_pottery_sherd") && false)
                return 1;
            for (const char* single : {"bow",
                                       "crossbow",
                                       "shield",
                                       "trident",
                                       "mace",
                                       "fishing_rod",
                                       "carrot_on_a_stick",
                                       "warped_fungus_on_a_stick",
                                       "flint_and_steel",
                                       "shears",
                                       "elytra",
                                       "saddle",
                                       "totem_of_undying",
                                       "brush",
                                       "spyglass",
                                       "compass",
                                       "recovery_compass",
                                       "clock",
                                       "map",
                                       "filled_map",
                                       "writable_book",
                                       "written_book",
                                       "enchanted_book",
                                       "bucket",
                                       "water_bucket",
                                       "lava_bucket",
                                       "milk_bucket",
                                       "powder_snow_bucket",
                                       "cod_bucket",
                                       "salmon_bucket",
                                       "pufferfish_bucket",
                                       "tropical_fish_bucket",
                                       "axolotl_bucket",
                                       "tadpole_bucket",
                                       "armor_stand",
                                       "lead",
                                       "name_tag",
                                       "goat_horn",
                                       "music_disc"})
                if (n == std::string("minecraft:") + single)
                    return 1;
            if (has("music_disc") || ends("_banner_pattern") || ends("_smithing_template"))
                return 1;
            if (has("ender_pearl") || has("snowball") || ends("_egg") && !has("spawn") || ends("_sign") ||
                ends("_banner") || n == "minecraft:honey_bottle" || n == "minecraft:bucket")
                return 16;
            return 64;
        }
        if (ends("_sign") || ends("_banner"))
            return 16;
        return 64;
    }

    ItemStack* PlayerInventory::Resolve(Container type, int slot) {
        switch (type) {
        case Container::HotbarAndInventory:
            return slot >= 0 && slot < kMainSlots ? &main[static_cast<size_t>(slot)] : nullptr;
        case Container::Hotbar:
            return slot >= 0 && slot < kHotbar ? &main[static_cast<size_t>(slot)] : nullptr;
        case Container::Inventory:
            return slot >= 0 && slot < kMainSlots - kHotbar ? &main[static_cast<size_t>(slot + kHotbar)]
                                                            : nullptr;
        case Container::Armor:
            return slot >= 0 && slot < 4 ? &armor[static_cast<size_t>(slot)] : nullptr;
        case Container::Offhand:
            return &offhand;
        case Container::Cursor:
            return &cursor;
        case Container::CreativeOutput:
            return &output;
        case Container::CraftingOutput:
            // Enchanting uses the common UI result in the stack-request protocol.
            return containerKind == -1 || containerKind == 5 || containerKind == 12 ? &output : nullptr;
        case Container::SmithingTableResult:
            return containerKind == 7 ? &output : nullptr;
        case Container::StonecutterResult:
            return containerKind == 6 ? &output : nullptr;
        case Container::AnvilResult:
            return containerKind == 11 ? &output : nullptr;
        case Container::GrindstoneResult:
            return containerKind == 8 ? &output : nullptr;
        case Container::LoomResult:
            return containerKind == 9 ? &output : nullptr;
        case Container::CartographyResult:
            return containerKind == 10 ? &output : nullptr;
        case Container::CraftingInput:
            return (containerKind == -1 && slot >= 28 && slot <= 31) || (containerKind == 5 && slot >= 32 && slot <= 40)
                ? &craft[static_cast<size_t>(slot)] : nullptr;
        case Container::StonecutterInput:
            return containerKind == 6 && slot >= 0 && slot < static_cast<int>(craft.size()) ? &craft[static_cast<size_t>(slot)] : nullptr;
        case Container::SmithingTableInput:
            return containerKind == 7 && slot == 51 ? &craft[51] : nullptr;
        case Container::SmithingTableMaterial:
            return containerKind == 7 && slot == 52 ? &craft[52] : nullptr;
        case Container::SmithingTableTemplate:
            return containerKind == 7 && slot == 53 ? &craft[53] : nullptr;
        case Container::AnvilInput:
            return containerKind == 11 && slot == 1 ? &craft[1] : nullptr;
        case Container::AnvilMaterial:
            return containerKind == 11 && slot == 2 ? &craft[2] : nullptr;
        case Container::GrindstoneInput:
            return containerKind == 8 && slot == 16 ? &craft[16] : nullptr;
        case Container::GrindstoneAdditional:
            return containerKind == 8 && slot == 17 ? &craft[17] : nullptr;
        case Container::LoomInput:
            return containerKind == 9 && slot == 9 ? &craft[9] : nullptr;
        case Container::LoomDye:
            return containerKind == 9 && slot == 10 ? &craft[10] : nullptr;
        case Container::LoomMaterial:
            return containerKind == 9 && slot == 11 ? &craft[11] : nullptr;
        case Container::CartographyInput:
        case Container::CartographyAdditional:
            return containerKind == 10 && slot >= 0 && slot < static_cast<int>(craft.size()) ? &craft[static_cast<size_t>(slot)] : nullptr;
        case Container::EnchantingInput:
            return containerKind == 12 && slot == 14 ? &craft[14] : nullptr;
        case Container::EnchantingLapis:
            return containerKind == 12 && slot == 15 ? &craft[15] : nullptr;
        case Container::BeaconPayment:
            return nullptr;
        case Container::Crafter:
            return containerKind == container::Crafter && slot >= 0 && slot < 9 && container.size() == 9 &&
                !(crafterDisabled & (1u << slot)) ? &container[static_cast<size_t>(slot)] : nullptr;
        case Container::Container:
        case Container::Barrel:
        case Container::Shulker:
            if (containerKind == container::Crafter) return nullptr;
            return container::GeneralStorage(containerKind) && slot >= 0 && slot < static_cast<int>(container.size())
                       ? &container[static_cast<size_t>(slot)]
                       : nullptr;
        case Container::BrewingInput:
            return containerKind == 13 && container.size() == 5 ? &container[0] : nullptr;
        case Container::BrewingResult:
            return containerKind == 13 && container.size() == 5 && slot >= 1 && slot <= 3 ? &container[static_cast<size_t>(slot)] : nullptr;
        case Container::BrewingFuel:
            return containerKind == 13 && container.size() == 5 ? &container[4] : nullptr;
        case Container::FurnaceIngredient:
        case Container::BlastFurnaceIngredient:
        case Container::SmokerIngredient:
            return containerKind >= 2 && containerKind <= 4 && container.size() == 3 ? &container[0] : nullptr;
        case Container::FurnaceFuel:
            return containerKind >= 2 && container.size() == 3 ? &container[1] : nullptr;
        case Container::FurnaceOutput:
            return containerKind >= 2 && container.size() == 3 ? &container[2] : nullptr;
        default:
            return nullptr;
        }
    }

    ItemStack PlayerInventory::MakeStack(int16_t networkId, int count) {
        ItemStack s;
        s.networkId = networkId;
        s.count = static_cast<uint16_t>(count);
        s.stackId = NewStackId();
        return s;
    }

    ItemStack PlayerInventory::MakeCreativeStack(uint32_t entryId) {
        const auto entry = BlockCatalog::Instance().CreativeEntry(entryId);
        if (!entry)
            return {};
        ItemStack stack = MakeStack(entry->networkId, MaxStack(entry->networkId));
        stack.meta = entry->meta;
        return stack;
    }

    int PlayerInventory::Give(int16_t networkId, int count) {
        if (networkId == 0 || count <= 0)
            return std::max(0, count);
        ItemStack stack;
        stack.networkId = networkId;
        int remaining = count;
        while (remaining > 0) {
            stack.count = static_cast<uint16_t>(std::min(remaining, 65535));
            const int left = Give(stack);
            remaining -= stack.count - left;
            if (left != 0)
                break;
        }
        return remaining;
    }

    int PlayerInventory::Give(const ItemStack& stack) {
        if (stack.Empty())
            return 0;
        int left = stack.count;
        const int limit = MaxStack(stack.networkId);
        for (ItemStack& s : main) {
            if (left <= 0)
                break;
            if (!s.Empty() && s.Same(stack) && s.count < limit) {
                const int add = std::min<int>(left, limit - s.count);
                s.count = static_cast<uint16_t>(s.count + add);
                if (s.stackId <= 0) s.stackId = NewStackId();
                left -= add;
            }
        }
        for (ItemStack& s : main) {
            if (left <= 0)
                break;
            if (s.Empty()) {
                s = stack;
                const int add = std::min(left, limit);
                s.count = static_cast<uint16_t>(add);
                s.stackId = NewStackId();
                left -= add;
            }
        }
        return left;
    }

    bool PlayerInventory::TakeHeld(int count) {
        ItemStack& s = HeldRef();
        if (count <= 0 || s.Empty() || s.count < count)
            return false;
        s.count = static_cast<uint16_t>(s.count - count);
        if (s.count == 0)
            s = ItemStack{};
        // A count-only mutation does not replace the surviving stack. Keep its ID
        // so another in-flight action for the same stack is not rejected as stale.
        else if (s.stackId <= 0)
            s.stackId = NewStackId();
        return true;
    }

    bool PlayerInventory::ConsumeHeldTotem() {
        const auto* def = BlockCatalog::Instance().ItemByName("minecraft:totem_of_undying");
        if (!def) return false;
        for (ItemStack* hand : {&main[static_cast<size_t>(selected)], &offhand}) {
            if (hand->Empty() || hand->networkId != def->networkId) continue;
            if (--hand->count == 0) *hand = {};
            return true;
        }
        return false;
    }

    bool PlayerInventory::MatchesHeld(const proto::ItemV4& quoted) const {
        const ItemStack& held = Held();
        // Legacy/synthetic item-use packets may omit the snapshot entirely.
        if (quoted.networkId == 0 && quoted.count == 0 && !quoted.stackId) return true;
        return !held.Empty() && quoted.networkId == held.networkId && quoted.metadata == held.meta &&
            (!quoted.stackId || *quoted.stackId <= 0 || *quoted.stackId == held.stackId);
    }

    int ArmorSlotFor(int16_t networkId) {
        const CatalogItem* item = BlockCatalog::Instance().ItemById(networkId);
        if (!item)
            return -1;
        std::string n = item->name;
        if (n.starts_with("minecraft:"))
            n.erase(0, 10);
        const auto ends = [&](const char* s) {
            const size_t l = std::char_traits<char>::length(s);
            return n.size() >= l && n.compare(n.size() - l, l, s) == 0;
        };
        if (ends("_helmet") || n == "carved_pumpkin" || ends("_skull") || ends("_head") || n == "skull")
            return 0;
        if (ends("_chestplate") || n == "elytra")
            return 1;
        if (ends("_leggings"))
            return 2;
        if (ends("_boots"))
            return 3;
        return -1;
    }

    proto::ItemV4 ToWire(const ItemStack& stack) {
        proto::ItemV4 out;
        if (stack.Empty())
            return out;
        out.networkId = stack.networkId;
        out.count = stack.count;
        out.hasStackId = true;
        out.stackId = stack.stackId;
        if (const CatalogItem* item = BlockCatalog::Instance().ItemById(stack.networkId); item && item->block)
            out.blockRuntimeId = static_cast<uint32_t>(BlockCatalog::Instance().BlockHashForItem(*item, stack.meta));
        out.metadata = stack.meta;
        nbt::Value tag = ItemTag(stack);
        if (!tag.compound.empty()) {
            std::vector<uint8_t> nbt;
            nbt::Write(tag, nbt::Encoding::LittleEndian, nbt);
            const auto fill = [&](auto& extra) {
                extra.hasNbt = decltype(extra.hasNbt)::True;
                auto& tag = extra.nbt.emplace();
                tag.version = 1;
                tag.nbt.bytes = nbt;
            };
            if (out.networkId == net::context::ShieldItemID())
                fill(out.extra.emplace<1>());
            else
                fill(out.extra.emplace<2>());
        }
        return out;
    }

    int EnchantId(const std::string& name) {
        static const char* const kNames[] = {
            "protection",    "fire_protection", "feather_falling", "blast_protection", "projectile_protection",
            "thorns",        "respiration",     "depth_strider",   "aqua_affinity",    "sharpness",
            "smite",         "bane_of_arthropods", "knockback",    "fire_aspect",      "looting",
            "efficiency",    "silk_touch",      "unbreaking",      "fortune",          "power",
            "punch",         "flame",           "infinity",        "luck_of_the_sea",  "lure",
            "frost_walker",  "mending",         "binding",         "vanishing",        "impaling",
            "riptide",       "loyalty",         "channeling",      "multishot",        "piercing",
            "quick_charge",  "soul_speed",      "swift_sneak",     "wind_burst",       "density",
            "breach"};
        const std::string n = name.starts_with("minecraft:") ? name.substr(10) : name;
        for (int i = 0; i < static_cast<int>(std::size(kNames)); i++)
            if (n == kNames[i])
                return i;
        return -1;
    }

    int MaxDurability(int16_t networkId) {
        const CatalogItem* item = BlockCatalog::Instance().ItemById(networkId);
        if (!item || item->block)
            return 0;
        if (item->maxDurability >= 0)
            return item->maxDurability;
        std::string n = item->name;
        if (n.starts_with("minecraft:"))
            n.erase(0, 10);
        const auto ends = [&](const char* s) { return n.ends_with(s); };
        const auto tier = [&](int wood, int stone, int iron, int gold, int diamond, int netherite, int copper) {
            if (n.starts_with("wooden_"))
                return wood;
            if (n.starts_with("stone_"))
                return stone;
            if (n.starts_with("iron_"))
                return iron;
            if (n.starts_with("golden_"))
                return gold;
            if (n.starts_with("diamond_"))
                return diamond;
            if (n.starts_with("netherite_"))
                return netherite;
            if (n.starts_with("copper_"))
                return copper;
            return 0;
        };
        if (ends("_sword") || ends("_pickaxe") || ends("_axe") || ends("_shovel") || ends("_hoe") || ends("_spear"))
            return tier(59, 131, 250, 32, 1561, 2031, 190);
        const auto armor = [&](int base) {
            if (n.starts_with("leather_"))
                return 5 * base;
            if (n.starts_with("chainmail_"))
                return 15 * base;
            if (n.starts_with("iron_"))
                return 15 * base;
            if (n.starts_with("copper_"))
                return 11 * base;
            if (n.starts_with("golden_"))
                return 7 * base;
            if (n.starts_with("diamond_"))
                return 33 * base;
            if (n.starts_with("netherite_"))
                return 37 * base;
            return 0;
        };
        if (ends("_helmet"))
            return n == "turtle_helmet" ? 275 : armor(11);
        if (ends("_chestplate"))
            return armor(16);
        if (ends("_leggings"))
            return armor(15);
        if (ends("_boots"))
            return armor(13);
        static const std::unordered_map<std::string, int> kOther = {
            {"bow", 384}, {"crossbow", 465}, {"shield", 336}, {"trident", 250}, {"mace", 500},
            {"fishing_rod", 384}, {"flint_and_steel", 64}, {"shears", 238}, {"elytra", 432},
            {"carrot_on_a_stick", 25}, {"warped_fungus_on_a_stick", 100}, {"brush", 64}, {"wolf_armor", 64}};
        if (const auto it = kOther.find(n); it != kOther.end())
            return it->second;
        return 0;
    }

    int ArmorPoints(int16_t networkId) {
        const CatalogItem* item = BlockCatalog::Instance().ItemById(networkId);
        if (!item)
            return 0;
        std::string n = item->name;
        if (n.starts_with("minecraft:"))
            n.erase(0, 10);
        if (n == "turtle_helmet")
            return 2;
        int slot = -1;
        if (n.ends_with("_helmet"))
            slot = 0;
        else if (n.ends_with("_chestplate"))
            slot = 1;
        else if (n.ends_with("_leggings"))
            slot = 2;
        else if (n.ends_with("_boots"))
            slot = 3;
        if (slot < 0)
            return 0;
        static const std::pair<const char*, std::array<int, 4>> kTable[] = {
            {"leather_", {1, 3, 2, 1}},  {"chainmail_", {2, 5, 4, 1}}, {"iron_", {2, 6, 5, 2}},
            {"copper_", {2, 4, 3, 1}},   {"golden_", {2, 5, 3, 1}},    {"diamond_", {3, 8, 6, 3}},
            {"netherite_", {3, 8, 6, 3}}};
        for (const auto& [prefix, points] : kTable)
            if (n.starts_with(prefix))
                return points[static_cast<size_t>(slot)];
        return 0;
    }

    float ArmorToughness(int16_t networkId) {
        const CatalogItem* item = BlockCatalog::Instance().ItemById(networkId);
        if (!item || ArmorPoints(networkId) == 0)
            return 0;
        if (item->name.contains("netherite_"))
            return 3.0f;
        if (item->name.contains("diamond_"))
            return 2.0f;
        return 0;
    }

    float KnockbackResistance(int16_t networkId) {
        const CatalogItem* item = BlockCatalog::Instance().ItemById(networkId);
        return item && ArmorPoints(networkId) > 0 && item->name.contains("netherite_") ? 0.1f : 0.0f;
    }

    namespace {
        bool StackIdMatches(const ItemStack& s, int32_t quoted) {
            // Negative IDs refer to client-predicted stacks in a compound request;
            // zero is accepted for older synthetic requests. A positive ID must name
            // the actual live stack, including when the server slot is now empty.
            return quoted <= 0 || (!s.Empty() && quoted == s.stackId);
        }

        bool Move(ItemStack& src, ItemStack& dst, int count) {
            if (count <= 0 || src.Empty() || src.count < count)
                return false;
            if (!dst.Empty()) {
                if (!dst.Same(src) || dst.count + count > MaxStack(dst.networkId))
                    return false;
                dst.count = static_cast<uint16_t>(dst.count + count);
            } else {
                if (count > MaxStack(src.networkId))
                    return false;
                dst = src;
                dst.count = static_cast<uint16_t>(count);
            }
            src.count = static_cast<uint16_t>(src.count - count);
            if (src.count == 0)
                src = ItemStack{};
            return true;
        }
    }

    RequestResult ApplyStackRequest(PlayerInventory& inv, const proto::ItemStackRequest& request,
                                    bool creative) {
        RequestResult result;
        PlayerInventory work = inv;
        std::vector<std::pair<Container, int>> touched;
        std::vector<int> minedSlots;
        const CraftRecipe* crafted = nullptr;
        int craftTimes = 0;
        bool produced = false, autoCraft = false, stationRecipe = false;
        Container producedType = Container::CraftingOutput;
        std::array<ItemStack, 54> craftAtRecipe{};
        struct Used { Container type; int slot; ItemStack item; int count; };
        std::vector<Used> consumed;
        std::vector<Used> expected;
        const auto itemName = [](const ItemStack& stack) {
            const auto* item = BlockCatalog::Instance().ItemById(stack.networkId);
            return item ? item->name : std::string();
        };
        const auto matches = [&](const RecipeIngredient& in, const ItemStack& item) {
            return !item.Empty() && Recipes::Matches(in, itemName(item), item.meta);
        };
        const auto outputContainer = [](Container type) {
            return type == Container::CreativeOutput || type == Container::CraftingOutput || type == Container::SmithingTableResult ||
                type == Container::StonecutterResult || type == Container::AnvilResult || type == Container::GrindstoneResult ||
                type == Container::LoomResult || type == Container::CartographyResult;
        };
        const auto canProduce = [&]() {
            if (produced) return false;
            produced = true;
            return true;
        };
        const auto require = [&](Container type, int slot, int count) {
            if (count == 0) return true;
            ItemStack* item = work.Resolve(type, slot);
            if (!item || item->Empty() || count > item->count) return false;
            expected.push_back({type, slot, *item, count});
            return true;
        };
        work.output = {};
        if (request.actions.size() > 1024) return result;

        const auto bound = [&](Container type,const ItemStack& s){return !creative&&type==Container::Armor&&!s.Empty()&&s.Enchant(27)>0;};
        const auto note = [&](const proto::StackRequestSlotInfo& info) {
            const auto key = std::make_pair(info.slotType.containerId, static_cast<int>(info.slot));
            if (!outputContainer(info.slotType.containerId) &&
                std::ranges::find(touched, key) == touched.end())
                touched.push_back(key);
        };

        for (const proto::ItemStackRequestActionsEntry& a : request.actions) {
            switch (a.typeId) {
            case Action::Take:
            case Action::Place: {
                ItemStack* src = work.Resolve(a.source.slotType.containerId, a.source.slot);
                ItemStack* dst = work.Resolve(a.destination.slotType.containerId, a.destination.slot);
                if (!src || !dst || src == dst || !StackIdMatches(*src, a.source.stackId) ||
                    !StackIdMatches(*dst, a.destination.stackId))
                    return result;
                if (bound(a.source.slotType.containerId,*src))return result;
                if (outputContainer(a.source.slotType.containerId) &&
                    (!produced || a.source.slotType.containerId != producedType)) return result;
                if (a.destination.slotType.containerId == Container::FurnaceOutput || outputContainer(a.destination.slotType.containerId))
                    return result;
                if (work.containerKind == container::Shulker &&
                    (a.destination.slotType.containerId == Container::Container || a.destination.slotType.containerId == Container::Shulker ||
                     a.destination.slotType.containerId == Container::Barrel)) {
                    const auto* item = BlockCatalog::Instance().ItemById(src->networkId);
                    if (item && container::ShulkerName(item->name)) return result;
                }
                if (a.destination.slotType.containerId == Container::Armor &&
                    (ArmorSlotFor(src->networkId) != static_cast<int>(a.destination.slot) || a.count != 1 ||
                     !dst->Empty()))
                    return result;
                if (!Move(*src, *dst, a.count))
                    return result;
                note(a.source);
                note(a.destination);
                break;
            }
            case Action::Swap: {
                ItemStack* src = work.Resolve(a.source.slotType.containerId, a.source.slot);
                ItemStack* dst = work.Resolve(a.destination.slotType.containerId, a.destination.slot);
                if (!src || !dst || src == dst || !StackIdMatches(*src, a.source.stackId) ||
                    !StackIdMatches(*dst, a.destination.stackId))
                    return result;
                if(bound(a.source.slotType.containerId,*src)||bound(a.destination.slotType.containerId,*dst))return result;
                if (outputContainer(a.destination.slotType.containerId) || outputContainer(a.source.slotType.containerId) ||
                    a.destination.slotType.containerId == Container::FurnaceOutput || a.source.slotType.containerId == Container::FurnaceOutput)
                    return result;
                const auto shulkerSlot = [&](Container type, const ItemStack& item) {
                    if (work.containerKind != container::Shulker || item.Empty() ||
                        (type != Container::Container && type != Container::Barrel && type != Container::Shulker)) return true;
                    const auto* def = BlockCatalog::Instance().ItemById(item.networkId);
                    return !def || !container::ShulkerName(def->name);
                };
                if (!shulkerSlot(a.destination.slotType.containerId, *src) || !shulkerSlot(a.source.slotType.containerId, *dst)) return result;
                const auto fits = [](const ItemStack& s, int slot) {
                    return s.Empty() || (ArmorSlotFor(s.networkId) == slot && s.count == 1);
                };
                if (a.destination.slotType.containerId == Container::Armor && !fits(*src, a.destination.slot))
                    return result;
                if (a.source.slotType.containerId == Container::Armor && !fits(*dst, a.source.slot))
                    return result;
                std::swap(*src, *dst);
                note(a.source);
                note(a.destination);
                break;
            }
            case Action::Drop:
            case Action::Destroy: {
                if (a.typeId == Action::Destroy && !creative) return result;
                ItemStack* src = work.Resolve(a.source.slotType.containerId, a.source.slot);
                if (!src || !StackIdMatches(*src, a.source.stackId) || src->Empty() || src->count < a.count ||
                    a.count == 0)
                    return result;
                if(bound(a.source.slotType.containerId,*src))return result;
                if (outputContainer(a.source.slotType.containerId) &&
                    (!produced || a.source.slotType.containerId != producedType)) return result;
                if (a.typeId == Action::Drop) {
                    ItemStack out = *src;
                    out.count = a.count;
                    result.dropped.push_back(out);
                    ++result.explicitDrops;
                }
                src->count = static_cast<uint16_t>(src->count - a.count);
                if (src->count == 0)
                    *src = ItemStack{};
                note(a.source);
                break;
            }
            case Action::CraftCreative: {
                if (!creative || !canProduce())
                    return result;
                producedType = Container::CreativeOutput;
                work.output = work.MakeCreativeStack(a.itemId);
                if (work.output.Empty())
                    return result;
                break;
            }
            case Action::CraftRecipe:
            case Action::CraftRecipeAuto: {
                if (!canProduce()) return result;
                autoCraft = a.typeId == Action::CraftRecipeAuto;
                if (work.containerKind == 12) {
                    // The enchanting table: the offer the player picked.
                    const PlayerInventory::EnchantOffer* offer = nullptr;
                    int index = 0;
                    for (size_t k = 0; k < work.enchantOffers.size(); k++)
                        if (static_cast<uint32_t>(work.enchantOffers[k].optionId) == a.recipeNetworkId) {
                            offer = &work.enchantOffers[k];
                            const int32_t base = static_cast<int32_t>(work.enchantSeed % 100000) * 4;
                            index = offer->optionId - base - 1;
                        }
                    ItemStack& item = work.craft[14];
                    if (!offer || index < 0 || index > 2 || item.Empty() || (!creative && work.levels < offer->cost) ||
                        !require(Container::EnchantingInput, 14, 1)) return result;
                    // The item might have changed within this request. Validate the
                    // advertised offer against the actual item and the current table seed.
                    const auto actual = EnchantOffers(item, work.bookshelves, work.enchantSeed);
                    if (std::ranges::none_of(actual, [&](const auto& v) {
                        return v.optionId == offer->optionId && v.cost == offer->cost && v.enchants == offer->enchants;
                    })) return result;
                    if (!creative && (itemName(work.craft[15]) != "minecraft:lapis_lazuli" ||
                        !require(Container::EnchantingLapis, 15, index + 1))) return result;
                    stationRecipe = true;
                    ItemStack out = item;
                    out.count = 1;
                    out.stackId = work.NewStackId();
                    out.enchants = offer->enchants;
                    if (const CatalogItem* c = BlockCatalog::Instance().ItemById(item.networkId); c && c->name == "minecraft:book")
                        if (const CatalogItem* eb = BlockCatalog::Instance().ItemByName("minecraft:enchanted_book"))
                            out.networkId = eb->networkId;
                    work.output = out;
                    result.levelsSpent = creative ? 0 : index + 1;
                    result.enchanted = true;
                    break;
                }
                crafted = Recipes::Instance().ByNetId(a.recipeNetworkId);
                if (!crafted) return result;
                const int kind = work.containerKind;
                if ((crafted->block == "crafting_table" && kind != -1 && kind != 5) ||
                    (crafted->block == "smithing_table" && kind != 7) ||
                    (crafted->block == "stonecutter" && kind != 6) ||
                    (crafted->block == "cartography_table" && kind != 10)) return result;
                if (crafted->block == "smithing_table") producedType = Container::SmithingTableResult;
                else if (crafted->block == "stonecutter") producedType = Container::StonecutterResult;
                else if (crafted->block == "cartography_table") producedType = Container::CartographyResult;
                if (crafted->block == "crafting_table" && kind == -1 &&
                    (crafted->shaped ? (crafted->width > 2 || crafted->height > 2) : crafted->input.size() > 4)) return result;
                craftTimes = std::max<int>(1, a.timesCrafted);
                if (craftTimes > 64) return result;
                craftAtRecipe = work.craft;
                if (crafted->smithing) {
                    if (craftTimes != 1 || crafted->input.size() != 3) return result;
                    const ItemStack& base = work.craft[51];
                    const ItemStack& material = work.craft[52];
                    const ItemStack& tmpl = work.craft[53];
                    if (!matches(crafted->input[0], tmpl) || !matches(crafted->input[1], base) || !matches(crafted->input[2], material) ||
                        !require(Container::SmithingTableTemplate, 53, 1) || !require(Container::SmithingTableInput, 51, 1) ||
                        !require(Container::SmithingTableMaterial, 52, 1)) return result;
                    stationRecipe = true;
                    work.output = base;
                    work.output.count = 1;
                    work.output.stackId = work.NewStackId();
                    if (crafted->trim) {
                        std::string pattern, materialId;
                        if (!TrimOf(itemName(tmpl), itemName(material), pattern, materialId) ||
                            (base.trimPattern == pattern && base.trimMaterial == materialId)) return result;
                        work.output.trimPattern = pattern;
                        work.output.trimMaterial = materialId;
                    } else {
                        work.output.networkId = crafted->outputId;
                    }
                } else {
                    const int total = crafted->outputCount * craftTimes;
                    if (total <= 0 || total > 65535) return result;
                    work.output = work.MakeStack(crafted->outputId, total);
                    work.output.meta = static_cast<uint16_t>(crafted->outputData);
                }
                break;
            }
            case Action::CraftGrindstoneRequest: {
                if (work.containerKind != 8 || !canProduce()) return result;
                producedType = Container::GrindstoneResult;
                const ItemStack& a1 = work.craft[16];
                const ItemStack& a2 = work.craft[17];
                const ItemStack& from = a1.Empty() ? a2 : a1;
                if (from.Empty() || (!a1.Empty() && !a2.Empty() && a1.networkId != a2.networkId)) return result;
                if ((!a1.Empty() && !require(Container::GrindstoneInput, 16, 1)) ||
                    (!a2.Empty() && !require(Container::GrindstoneAdditional, 17, 1))) return result;
                stationRecipe = true;
                work.output = from;
                work.output.count = 1;
                work.output.stackId = work.NewStackId();
                work.output.repairCost = 0;
                work.output.enchants.clear();
                const int max = MaxDurability(from.networkId);
                if (!a1.Empty() && !a2.Empty()) {
                    if (max <= 0) return result;
                    work.output.damage = static_cast<uint16_t>(std::max(0, static_cast<int>(a1.damage) + static_cast<int>(a2.damage) - max - max / 20));
                }
                for (const ItemStack* source : {&a1, &a2})
                    for (const auto& e : source->enchants)
                        if ((e.first == 27 || e.first == 28) && work.output.Enchant(e.first) == 0) work.output.enchants.push_back(e);
                if (itemName(from) == "minecraft:enchanted_book" && work.output.enchants.empty())
                    if (const auto* book = BlockCatalog::Instance().ItemByName("minecraft:book")) work.output.networkId = book->networkId;
                break;
            }
            case Action::CraftLoomRequest: {
                if (work.containerKind != 9 || !canProduce()) return result;
                producedType = Container::LoomResult;
                const ItemStack& banner = work.craft[9];
                const CatalogItem* dye = BlockCatalog::Instance().ItemById(work.craft[10].networkId);
                if (banner.Empty() || (itemName(banner) != "minecraft:banner" && !itemName(banner).ends_with("_banner")) || !dye || a.pattern.empty() || a.pattern.size() > 64 || banner.patterns.size() >= 6)
                    return result;
                // Banner pattern colours, as Bedrock numbers dyes.
                static const char* const kDyes[] = {"black", "red", "green", "brown", "blue", "purple", "cyan", "light_gray",
                                                    "gray", "pink", "lime", "yellow", "light_blue", "magenta", "orange", "white"};
                int color = -1;
                for (int k = 0; k < 16; k++)
                    if (dye->name == std::string("minecraft:") + kDyes[k] + "_dye" ||
                        (k == 0 && dye->name == "minecraft:ink_sac") || (k == 3 && dye->name == "minecraft:cocoa_beans") ||
                        (k == 4 && dye->name == "minecraft:lapis_lazuli") || (k == 15 && dye->name == "minecraft:bone_meal"))
                        color = k;
                if (color < 0 || !require(Container::LoomInput, 9, 1) || !require(Container::LoomDye, 10, 1)) return result;
                stationRecipe = true;
                work.output = banner;
                work.output.count = 1;
                work.output.stackId = work.NewStackId();
                work.output.patterns.push_back({a.pattern, color});
                break;
            }
            case Action::Consume: {
                ItemStack* src = work.Resolve(a.source.slotType.containerId, a.source.slot);
                if (!src || src->Empty() || src->count < a.count || a.count == 0 ||
                    !StackIdMatches(*src, a.source.stackId) || outputContainer(a.source.slotType.containerId)) return result;
                if(bound(a.source.slotType.containerId,*src))return result;
                consumed.push_back({a.source.slotType.containerId, a.source.slot, *src, a.count});
                src->count = static_cast<uint16_t>(src->count - a.count);
                if (src->count == 0)
                    *src = ItemStack{};
                note(a.source);
                break;
            }
            case Action::Optional: {
                if (work.containerKind != 11 || !canProduce()) return result;
                producedType = Container::AnvilResult;
                // The anvil: merging, repairing and renaming, for the game's level cost.
                std::string rename;
                if (a.filteredStringIndex >= 0 && static_cast<size_t>(a.filteredStringIndex) < request.customNames.size())
                    rename = request.customNames[static_cast<size_t>(a.filteredStringIndex)];
                int cost = 0, materialUsed = 0;
                ItemStack out = AnvilResult(work.craft[1], work.craft[2], rename, cost, materialUsed);
                if (out.Empty() || (!creative && (cost >= 40 || work.levels < cost)) ||
                    !require(Container::AnvilInput, 1, 1) || !require(Container::AnvilMaterial, 2, materialUsed)) return result;
                stationRecipe = true;
                out.count = 1;
                out.stackId = work.NewStackId();
                work.output = out;
                result.levelsSpent = creative ? 0 : cost;
                break;
            }
            case Action::MineBlock:
                // Breaking is applied by the authoritative block action or item-use
                // transaction. This request acknowledges its predicted durability;
                // never apply another wear operation or trust a client-supplied value.
                if (a.hotbarSlot < 0 || a.hotbarSlot >= PlayerInventory::kHotbar) return result;
                if (std::ranges::find(minedSlots, a.hotbarSlot) == minedSlots.end()) minedSlots.push_back(a.hotbarSlot);
                break;
            case Action::NonImplemented:
            case Action::ResultsDeprecated:
                break;
            default:
                return result;
            }
        }
        // A station may only consume its own actual inputs, never arbitrary inventory items.
        // Inputs and the output transfer are committed together, so failed validation cannot duplicate or destroy anything.
        if (stationRecipe) {
            for (const Used& want : expected) {
                int total = 0;
                for (const Used& got : consumed)
                    if (got.type == want.type && got.slot == want.slot && got.item.Same(want.item)) total += got.count;
                if (total != want.count) return result;
            }
            for (const Used& got : consumed)
                if (std::ranges::none_of(expected, [&](const Used& want) { return got.type == want.type && got.slot == want.slot && got.item.Same(want.item); })) return result;
        } else if (crafted) {
            const int gridSize = work.containerKind == 5 ? 3 : 2;
            const int gridStart = work.containerKind == 5 ? 32 : 28;
            const auto inGrid = [&](const Used& u) { return u.type == Container::CraftingInput && u.slot >= gridStart && u.slot < gridStart + gridSize * gridSize; };
            const auto inInventory = [](const Used& u) {
                return u.type == Container::HotbarAndInventory || u.type == Container::Hotbar || u.type == Container::Inventory;
            };
            for (const Used& got : consumed) {
                if (crafted->block == "stonecutter" && got.type != Container::StonecutterInput) return result;
                if (crafted->block == "cartography_table" && got.type != Container::CartographyInput && got.type != Container::CartographyAdditional) return result;
                if (crafted->block == "crafting_table" && !inGrid(got) && !(autoCraft && inInventory(got))) return result;
            }
            if (crafted->shaped && !autoCraft && crafted->block == "crafting_table") {
                // A manual recipe must occupy its actual shape in the grid (including mirrored patterns).
                bool matched = false;
                for (int oy = 0; oy <= gridSize - crafted->height && !matched; ++oy)
                    for (int ox = 0; ox <= gridSize - crafted->width && !matched; ++ox)
                        for (int mirror = 0; mirror < 2 && !matched; ++mirror) {
                            bool ok = true;
                            for (int y = 0; y < gridSize && ok; ++y) for (int x = 0; x < gridSize && ok; ++x) {
                                const int slot = gridStart + y * gridSize + x;
                                const RecipeIngredient* want = nullptr;
                                if (x >= ox && x < ox + crafted->width && y >= oy && y < oy + crafted->height) {
                                    const int rx = mirror ? crafted->width - 1 - (x - ox) : x - ox;
                                    const auto& i = crafted->input[static_cast<size_t>((y - oy) * crafted->width + rx)];
                                    if (!i.item.empty()) want = &i;
                                }
                                int total = 0;
                                for (const Used& got : consumed) if (got.slot == slot) {
                                    if (!want || !matches(*want, got.item)) { ok = false; break; }
                                    total += got.count;
                                }
                                if (want) ok = ok && matches(*want, craftAtRecipe[slot]) && total == want->count * craftTimes;
                                else ok = ok && craftAtRecipe[slot].Empty() && total == 0;
                            }
                            matched = ok;
                        }
                if (!matched) return result;
            } else if (!autoCraft && crafted->block == "crafting_table") {
                std::vector<const RecipeIngredient*> need;
                for (const auto& in : crafted->input) if (!in.item.empty()) need.push_back(&in);
                std::vector<int> occupied;
                std::array<int, 54> taken{};
                for (int i = gridStart; i < gridStart + gridSize * gridSize; ++i)
                    if (!craftAtRecipe[i].Empty()) occupied.push_back(i);
                if (need.size() != occupied.size()) return result;
                for (const Used& got : consumed) {
                    if (!inGrid(got) || !got.item.Same(craftAtRecipe[got.slot])) return result;
                    taken[got.slot] += got.count;
                }
                // Match one occupied slot to each ingredient. This also handles overlapping
                // item tags without permitting extra grid items or a single slot to stand in
                // for two separate ingredients.
                std::vector<int> owner(occupied.size(), -1);
                std::function<bool(int, std::vector<bool>&)> assign = [&](int ingredient, std::vector<bool>& seen) {
                    for (size_t i = 0; i < occupied.size(); ++i) {
                        const int slot = occupied[i];
                        const auto& in = *need[ingredient];
                        if (seen[i] || taken[slot] != in.count * craftTimes ||
                            !matches(in, craftAtRecipe[slot])) continue;
                        seen[i] = true;
                        if (owner[i] < 0 || assign(owner[i], seen)) { owner[i] = ingredient; return true; }
                    }
                    return false;
                };
                for (size_t i = 0; i < need.size(); ++i) {
                    std::vector<bool> seen(occupied.size());
                    if (!assign(static_cast<int>(i), seen)) return result;
                }
            } else {
                // Match exact ingredients before tags (avoids a broad tag stealing a required exact item).
                // At most nine ingredient groups; a small max-flow deals with overlapping tags and counts.
                std::vector<const RecipeIngredient*> need;
                int totalNeed = 0, totalGot = 0;
                for (const auto& in : crafted->input) if (!in.item.empty()) { need.push_back(&in); totalNeed += in.count * craftTimes; }
                for (const auto& got : consumed) totalGot += got.count;
                if (totalNeed != totalGot || totalNeed > 4096) return result;
                const int n = static_cast<int>(need.size());
                // Combine consumed actions with the same item to bound the graph.
                std::vector<Used> groups;
                for (const auto& got : consumed) {
                    auto it = std::ranges::find_if(groups, [&](const Used& v) { return v.item.Same(got.item); });
                    if (it == groups.end()) groups.push_back(got); else it->count += got.count;
                }
                if (groups.size() > 128) return result;
                const int g = static_cast<int>(groups.size()), sink = n + g + 1, nodes = sink + 1;
                std::vector<std::vector<int>> cap(nodes, std::vector<int>(nodes));
                for (int i = 0; i < n; ++i) {
                    cap[0][i+1] = need[i]->count * craftTimes;
                    for (int j = 0; j < g; ++j) if (matches(*need[i], groups[j].item)) cap[i+1][n+j+1] = totalNeed;
                }
                for (int j = 0; j < g; ++j) cap[n+j+1][sink] = groups[j].count;
                int flow = 0;
                while (flow < totalNeed) {
                    std::vector<int> parent(nodes, -1), queue{0}; parent[0] = 0;
                    for (size_t i=0; i<queue.size() && parent[sink]<0; ++i)
                        for (int v=1; v<nodes; ++v) if (parent[v]<0 && cap[queue[i]][v]>0) { parent[v]=queue[i]; queue.push_back(v); }
                    if (parent[sink] < 0) return result;
                    int amount = totalNeed - flow;
                    for (int v=sink; v!=0; v=parent[v]) amount=std::min(amount,cap[parent[v]][v]);
                    for (int v=sink; v!=0; v=parent[v]) { cap[parent[v]][v]-=amount; cap[v][parent[v]]+=amount; }
                    flow+=amount;
                }
            }
        } else if (!consumed.empty()) return result;
        if (produced && (crafted || stationRecipe) && !work.output.Empty()) return result;
        if (crafted && !crafted->byproducts.empty()) {
            const auto before = work.main;
            for (const auto& by : crafted->byproducts) {
                ItemStack stack;
                stack.networkId = by.itemId; stack.meta = static_cast<uint16_t>(by.metadata);
                stack.count = static_cast<uint16_t>(by.count * craftTimes);
                int left = work.Give(stack);
                if (left > 0) { stack.count = static_cast<uint16_t>(left); result.dropped.push_back(stack); }
            }
            for (int i = 0; i < PlayerInventory::kMainSlots; ++i)
                if (!work.main[i].Same(before[i]) || work.main[i].count != before[i].count) {
                    const auto key = std::make_pair(Container::HotbarAndInventory, i);
                    if (std::ranges::find(touched, key) == touched.end()) touched.push_back(key);
                }
            result.inventoryRefresh = true;
        }
        work.output = ItemStack{};
        for (const auto& [type, slot] : touched)
            if (ItemStack* s = work.Resolve(type, slot); s && !s->Empty())
                s->stackId = work.NewStackId();
        // MineBlock did not mutate the item, so preserve its authoritative stack ID.
        for (int slot : minedSlots) {
            const auto key = std::make_pair(Container::Hotbar, slot);
            if (std::ranges::find(touched, key) == touched.end()) touched.push_back(key);
        }
        inv = work;
        result.ok = true;
        result.touched = std::move(touched);
        return result;
    }

    proto::ItemStackResponsesEntry MakeResponse(PlayerInventory& inv, int32_t requestId,
                                                const RequestResult& result) {
        proto::ItemStackResponsesEntry entry;
        entry.requestId = requestId;
        entry.status = result.ok ? proto::ItemStackResponsesEntryStatus::Ok
                                 : proto::ItemStackResponsesEntryStatus::Error;
        if (!result.ok)
            return entry;
        std::vector<proto::ItemStackResponsesEntryContainersEntry> containers;
        for (const auto& [type, slot] : result.touched) {
            const ItemStack* s = inv.Resolve(type, slot);
            if (!s)
                continue;
            auto it = std::ranges::find_if(containers,
                                   [&](const auto& c) { return c.slotType.containerId == type; });
            if (it == containers.end()) {
                proto::ItemStackResponsesEntryContainersEntry c;
                c.slotType.containerId = type;
                containers.push_back(std::move(c));
                it = containers.end() - 1;
            }
            proto::ItemStackResponsesEntryContainersEntrySlotsEntry slotEntry;
            slotEntry.slot = static_cast<uint8_t>(slot);
            slotEntry.hotbarSlot = static_cast<uint8_t>(slot);
            slotEntry.count = s->Empty() ? 0 : static_cast<uint8_t>(std::min<int>(s->count, 255));
            slotEntry.itemStackId = s->Empty() ? 0 : s->stackId;
            slotEntry.customName = s->name;
            slotEntry.filteredCustomName = s->name;
            slotEntry.durabilityCorrection = s->damage;
            it->slots.push_back(std::move(slotEntry));
        }
        entry.containers = std::move(containers);
        return entry;
    }
}
