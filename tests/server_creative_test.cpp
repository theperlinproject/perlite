#include "test_util.hpp"

#include "server/vanilla/CreativeCatalog.hpp"
#include "server/vanilla/CreativeCatalogData.hpp"
#include "world/inventory/Inventory.hpp"

#include <algorithm>
#include <iterator>
#include <set>
#include <string_view>

using namespace perlite;
namespace proto = perlite::proto2259;

int main(int argc, char** argv) {
    if (argc != 2)
        return 1;
    const std::string root = argv[1];
    auto& catalog = BlockCatalog::Instance();
    std::string error;
    if (!catalog.Load(root + "/blocks/block_states.json", root + "/blocks/block_destroy.tsv", error,
                      root + "/items/extra_items.txt")) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    // Deliberately put the registry in the reverse alphabetical order and use unrelated IDs.
    // A registry change must not change the BDS menu order or its creative entry lookup.
    std::set<std::string, std::greater<>> names{"minecraft:barrier", "minecraft:command_block"};
    for (const auto& spec : creative_data::kItems)
        names.insert(spec.name);
    for (const auto& group : creative_data::kGroups)
        if (*group.icon.name)
            names.insert(group.icon.name);
    std::vector<CatalogItem> registry;
    for (const auto& name : names) {
        CatalogItem item;
        item.name = name;
        item.networkId = static_cast<int16_t>(-static_cast<int>(registry.size()) - 100);
        registry.push_back(std::move(item));
    }
    catalog.UseVanillaItems(registry);
    const auto* shield = catalog.ItemByName("minecraft:shield");
    CHECK(shield != nullptr);
    if (!shield)
        return 1;
    net::context::SetShieldItemID(shield->networkId);
    auto built = BuildCreativeContent(catalog);
    CHECK(built.missing.empty());
    CHECK(built.packet.items.size() == 1805);
    CHECK(built.packet.groups.size() == 120);
    CHECK(built.entries.size() == built.packet.items.size());
    if (built.packet.items.size() != std::size(creative_data::kItems) ||
        built.packet.groups.size() != std::size(creative_data::kGroups))
        return 1;
    catalog.SetCreativeEntries(std::move(built.entries));

    std::vector<uint8_t> body;
    CHECK(net::EncodeChecked(built.packet, body));
    net::ReadStream reader(body.data(), body.size());
    proto::CreativeContentPacket decoded;
    CHECK(Read(reader, decoded) && reader.remaining() == 0);
    CHECK(decoded.items.size() == 1805);
    CHECK(decoded.groups.size() == 120);
    if (decoded.items.size() != std::size(creative_data::kItems) ||
        decoded.groups.size() != std::size(creative_data::kGroups))
        return 1;

    size_t unnamed = 0;
    size_t categories[5] = {};
    for (size_t g = 0; g < std::size(creative_data::kGroups); ++g) {
        const auto& source = creative_data::kGroups[g];
        const auto& actual = decoded.groups[g];
        CHECK(static_cast<uint8_t>(actual.category) == source.category);
        CHECK(actual.name == source.key);
        if (actual.name.empty()) {
            ++unnamed;
            CHECK(actual.iconItem.networkId == 0 && actual.iconItem.count == 0);
        } else {
            const auto* icon = catalog.ItemByName(source.icon.name);
            CHECK(icon && actual.iconItem.networkId == icon->networkId);
            CHECK(actual.iconItem.metadata == source.icon.meta);
        }
        for (size_t i = source.first; i < source.first + source.count; ++i) {
            const auto& expected = creative_data::kItems[i];
            const auto& actualEntry = decoded.items[i];
            const auto* item = catalog.ItemByName(expected.name);
            CHECK(item && actualEntry.item.networkId == item->networkId);
            CHECK(actualEntry.entryId == i + 1 && actualEntry.groupIndex == g);
            CHECK(actualEntry.item.metadata == expected.meta && actualEntry.item.count == 1);
            const auto entry = catalog.CreativeEntry(actualEntry.entryId);
            CHECK(entry && entry->networkId == actualEntry.item.networkId && entry->meta == expected.meta);
            ++categories[source.category];
        }
    }
    CHECK(unnamed == 36);
    CHECK(categories[1] == 567 && categories[2] == 439 && categories[3] == 367 && categories[4] == 432);
    CHECK(std::string_view(creative_data::kItems[0].name) == "minecraft:oak_planks");
    CHECK(std::string_view(creative_data::kItems[1804].name) == "minecraft:ominous_trial_key");
    CHECK(catalog.CreativeEntryOf(catalog.ItemByName("minecraft:barrier")->networkId) == 0);
    CHECK(!catalog.CreativeEntry(0) && !catalog.CreativeEntry(1806) && !catalog.CreativeEntry(UINT32_MAX));

    PlayerInventory inventory;
    const auto verifyVariant = [&](const char* name, uint16_t meta, int32_t expectedBlockHash = 0) {
        const auto* item = catalog.ItemByName(name);
        CHECK(item != nullptr);
        if (!item)
            return;
        const auto id = catalog.CreativeEntryOf(item->networkId, meta);
        CHECK(id > 0 && id <= decoded.items.size());
        if (!id || id > decoded.items.size())
            return;
        const ItemStack selected = inventory.MakeCreativeStack(id);
        CHECK(!selected.Empty() && selected.networkId == item->networkId && selected.meta == meta);
        CHECK(ToWire(selected).metadata == meta);
        CHECK(static_cast<int32_t>(ToWire(selected).blockRuntimeId) == decoded.items[id - 1].item.blockRuntimeId);
        if (expectedBlockHash) {
            CHECK(decoded.items[id - 1].item.blockRuntimeId == expectedBlockHash);
        }
    };
    verifyVariant("minecraft:potion", 42);
    verifyVariant("minecraft:arrow", 47);
    verifyVariant("minecraft:bed", 15);
    verifyVariant("minecraft:goat_horn", 7);
    verifyVariant("minecraft:suspicious_stew", 12);
    verifyVariant("minecraft:brown_mushroom_block", 14, 203547508);
    verifyVariant("minecraft:red_mushroom_block", 14, -1161199409);
    verifyVariant("minecraft:dropper", 3, -1277280225);
    verifyVariant("minecraft:dispenser", 3, 1036524128);
    verifyVariant("minecraft:piston", 1, 1961230256);
    verifyVariant("minecraft:sticky_piston", 1, -1993329665);
    CHECK(inventory.MakeCreativeStack(0).Empty());
    const auto* potion = catalog.ItemByName("minecraft:potion");
    CHECK(catalog.CreativeEntryOf(potion->networkId, 42) + 1 == catalog.CreativeEntryOf(potion->networkId, 19));
    CHECK(catalog.CreativeEntryOf(potion->networkId, 65535) == 0);

    // A reduced registry must skip absent entries without desynchronizing entry IDs or groups.
    std::erase_if(registry, [](const auto& item) { return item.name == "minecraft:oak_planks"; });
    catalog.UseVanillaItems(registry);
    auto reduced = BuildCreativeContent(catalog);
    CHECK(reduced.packet.items.size() == 1804 && reduced.packet.groups.size() == 120);
    CHECK(reduced.missing.size() == 2); // absent item and its group icon
    CHECK(reduced.packet.items.front().entryId == 1 && reduced.packet.items.front().groupIndex == 0);
    CHECK(reduced.packet.groups.front().iconItem.networkId == reduced.packet.items.front().item.networkId);
    catalog.SetCreativeEntries(std::move(reduced.entries));
    CHECK(!catalog.CreativeEntry(1805));
    catalog.SetCreativeEntries({});
    CHECK(!catalog.CreativeEntry(1)); // an empty packet must not allow arbitrary registry IDs
    if (!g_failed)
        std::puts("BDS creative catalog: all 1805 entries and 120 groups, wire round-trip, variants and reduced registry passed");
    return g_failed ? 1 : 0;
}
