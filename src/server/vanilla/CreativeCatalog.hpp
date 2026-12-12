#pragma once
#include "protocol/Packets.hpp"
#include "world/level/block/BlockCatalog.hpp"

namespace perlite {
    struct CreativeContent {
        proto2259::CreativeContentPacket packet;
        std::vector<CreativeItemEntry> entries;
        std::vector<std::string> missing;
    };

    // Build the packet and the server-side entry lookup together, using the same ordered data.
    CreativeContent BuildCreativeContent(const BlockCatalog& catalog);
}
