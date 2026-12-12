#include "server/vanilla/CreativeCatalog.hpp"
#include "server/vanilla/CreativeCatalogData.hpp"

#include <iterator>

namespace perlite {
    namespace {
        using namespace proto2259;

        ItemLegacy Stack(const BlockCatalog& catalog, const CatalogItem& item, uint16_t meta) {
            ItemLegacy stack;
            stack.networkId = item.networkId;
            stack.count = 1;
            stack.metadata = meta;
            stack.blockRuntimeId = item.block ? catalog.BlockHashForItem(item, meta) : 0;
            if (stack.networkId == net::context::ShieldItemID())
                stack.extra = ItemExtraDataWithBlockingTick{};
            else
                stack.extra = ItemExtraDataWithoutBlockingTick{};
            return stack;
        }
    }

    CreativeContent BuildCreativeContent(const BlockCatalog& catalog) {
        using namespace proto2259;
        CreativeContent out;
        out.packet.groups.reserve(std::size(creative_data::kGroups));
        out.packet.items.reserve(std::size(creative_data::kItems));
        out.entries.reserve(std::size(creative_data::kItems));
        for (const auto& def : creative_data::kGroups) {
            const auto groupIndex = static_cast<uint32_t>(out.packet.groups.size());
            const size_t first = out.packet.items.size();
            for (size_t i = def.first; i < def.first + def.count; ++i) {
                const auto& spec = creative_data::kItems[i];
                const CatalogItem* item = catalog.ItemByName(spec.name);
                if (!item) {
                    out.missing.emplace_back(std::string(spec.name) + ":" + std::to_string(spec.meta));
                    continue;
                }
                out.entries.push_back({item->networkId, spec.meta});
                CreativeContentPacketItemsEntry entry;
                entry.entryId = static_cast<uint32_t>(out.entries.size());
                entry.item = Stack(catalog, *item, spec.meta);
                entry.groupIndex = groupIndex;
                out.packet.items.push_back(std::move(entry));
            }
            if (out.packet.items.size() == first)
                continue; // no dangling empty group when running with a reduced item registry
            CreativeContentPacketGroupsEntry group;
            group.category = static_cast<CreativeContentPacketGroupsEntryCategory>(def.category);
            group.name = def.key;
            if (*def.icon.name) {
                if (const CatalogItem* icon = catalog.ItemByName(def.icon.name))
                    group.iconItem = Stack(catalog, *icon, def.icon.meta);
                else {
                    out.missing.emplace_back(std::string("group icon: ") + def.icon.name);
                    group.iconItem = out.packet.items[first].item;
                }
            } else {
                // Unnamed ranges are not expandable creative groups. Preserve their position and
                // empty name/icon instead of assigning a fabricated group or sorting them away.
                group.iconItem.extra = ItemExtraDataWithoutBlockingTick{};
            }
            out.packet.groups.push_back(std::move(group));
        }
        return out;
    }
}
