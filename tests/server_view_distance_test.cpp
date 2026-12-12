#include "test_util.hpp"
#include "server/Config.hpp"
#include "server/ViewDistance.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>

using namespace perlite;

struct Pos {
    int x, z;
};

int main() {
    const auto autoLimit = EmbeddedViewDistanceLimit(0, true, 8, std::nullopt);
    CHECK(autoLimit == 0);
    for (int requested = 2; requested <= kMaxViewDistance; ++requested)
        CHECK(GrantViewDistance(requested, autoLimit) == requested);
    for (int requested : {8, 32, 4, 24, 128, 2, 16})
        CHECK(GrantViewDistance(requested, autoLimit) == requested);
    for (int cap : {2, 8, 12, 32, 64, 128}) {
        const auto localLimit = EmbeddedViewDistanceLimit(cap, true, 8, std::nullopt);
        CHECK(localLimit == 0);
        CHECK(EmbeddedViewDistanceLimit(cap, true, 8, cap) == static_cast<uint32_t>(cap));
        CHECK(EmbeddedViewDistanceLimit(cap, false, std::nullopt, std::nullopt) == static_cast<uint32_t>(cap));
        for (int requested = 2; requested <= kMaxViewDistance; ++requested) {
            CHECK(GrantViewDistance(requested, localLimit) == requested);
            CHECK(GrantViewDistance(requested, cap) == std::min(requested, cap));
        }
    }
    CHECK(EmbeddedViewDistanceLimit(12, true, 8, 24) == 24);
    CHECK(EmbeddedViewDistanceLimit(12, true, 8, 0) == 0);
    CHECK(EmbeddedViewDistanceLimit(0, false, 8, std::nullopt) == 8);
    CHECK(EmbeddedViewDistanceLimit(0, false, 8, 16) == 16);
    CHECK(GrantViewDistance(std::numeric_limits<int32_t>::min(), 0) == 2);
    CHECK(GrantViewDistance(std::numeric_limits<int32_t>::max(), 0) == 128);
    CHECK(GrantViewDistance(128, 1) == 2);
    CHECK(GrantViewDistance(128, std::numeric_limits<uint32_t>::max()) == 128);

    const Pos center{-142, 215};
    const auto order = [&](int radius, bool rounded, int oldRadius = 0) {
        const auto offsets = BuildChunkStreamOffsets<Pos>(radius, rounded);
        std::vector<Pos> positions;
        for (const Pos offset : offsets)
            if (!InStreamingViewDistance(offset.x, offset.z, oldRadius, rounded))
                positions.push_back({center.x + offset.x, center.z + offset.z});
        return positions;
    };
    CHECK(order(8, false).size() == 197);
    CHECK(order(8, true).size() == 257);
    for (int r : {2, 4, 8, 16, 24, 64, 128}) {
        const auto chunks = order(r, true);
        CHECK(!chunks.empty());
        CHECK(chunks.front().x == center.x && chunks.front().z == center.z);
        std::set<std::pair<int, int>> unique;
        int64_t last = -1;
        for (auto p : chunks) {
            const int dx = p.x - center.x, dz = p.z - center.z;
            const auto d = ChunkDistanceSquared(dx, dz);
            CHECK(d >= last);
            CHECK(InStreamingViewDistance(dx, dz, r, true));
            unique.emplace(p.x, p.z);
            last = d;
        }
        CHECK(chunks.size() == unique.size());
        CHECK(unique.contains({center.x + r, center.z}));
        CHECK(unique.contains({center.x, center.z - r}));
        CHECK(!unique.contains({center.x + r + 1, center.z}));
    }
    const auto expanded = order(24, true, 8);
    CHECK(expanded.size() + order(8, true).size() == order(24, true).size());
    CHECK(order(8, true, 8).empty());
    CHECK(order(4, true, 24).empty());
    CHECK(order(24, true, 4).size() + order(4, true).size() == order(24, true).size());

    CHECK(!FlightStreamLead(center, 128, 0.0, 0.0));
    CHECK(!FlightStreamLead(center, 128, 0.4, 0.4));
    CHECK(!FlightStreamLead(center, 2, 20.0, 0.0));
    const auto east = FlightStreamLead(center, 128, 10.0, 0.0);
    CHECK(east && east->x == center.x + 5 && east->z == center.z);
    const auto north = FlightStreamLead(center, 3, 0.0, -20.0);
    CHECK(north && north->x == center.x && north->z == center.z - 2);
    const auto west = FlightStreamLead(center, 128, -10.0, 0.0);
    CHECK(west && west->x == center.x - 5);
    const Pos ahead{center.x + 5, center.z}, behind{center.x - 5, center.z};
    CHECK(ChunkGenerationPriority(center, center, east) == 0);
    CHECK(ChunkGenerationPriority(ahead, center, east) < ChunkGenerationPriority(behind, center, east));
    CHECK(ChunkGenerationPriority(ahead, center, west) > ChunkGenerationPriority(behind, center, west));
    CHECK(ChunkGenerationPriority(ahead, center, std::optional<Pos>{}) == 25);

    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("perlite_view_distance_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    std::string error;
    CHECK(ServerConfig::LoadDirectory(dir.string(), &error).viewDistance == 0);
    CHECK(ServerConfig::FirstRun().viewDistance == 12);
    const auto props = dir / "server.properties";
    const auto legacy = dir / "server.json";
    for (uint32_t cap : {0u, 8u, 24u, 128u}) {
        ServerConfig config;
        config.SetProperty("view-distance", std::to_string(cap));
        CHECK(config.viewDistance == cap);
        CHECK(config.SaveProperties(props.string()));
        CHECK(ServerConfig::LoadDirectory(dir.string(), &error).viewDistance == cap);
        CHECK(config.Save(legacy.string()));
        CHECK(ServerConfig::Load(legacy.string(), &error).viewDistance == cap);
    }
    fs::remove(props);
    CHECK(ServerConfig::LoadDirectory(dir.string(), &error).viewDistance == 128);
    std::ofstream(props) << "server-name=Local\n";
    CHECK(ServerConfig::LoadDirectory(dir.string(), &error).viewDistance == 0);
    CHECK(error.empty());
    fs::remove_all(dir);
    if (g_failed)
        return 1;
    std::puts("server_view_distance_test ok");
    return 0;
}
