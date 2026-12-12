#pragma once

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <optional>
#include <vector>

namespace perlite {
    inline constexpr int kMinViewDistance = 2;
    inline constexpr int kMaxViewDistance = 128;

    constexpr uint32_t NormalizeViewDistanceLimit(int64_t value) {
        return value == 0 ? 0u : static_cast<uint32_t>(std::clamp<int64_t>(value, kMinViewDistance, kMaxViewDistance));
    }

    constexpr uint32_t EmbeddedViewDistanceLimit(uint32_t configured, bool loopbackOnly,
                                                  std::optional<int64_t> legacyViewDistance,
                                                  std::optional<int64_t> explicitMaximum) {
        if (explicitMaximum)
            return NormalizeViewDistanceLimit(*explicitMaximum);
        if (loopbackOnly)
            return 0; // A saved public-server cap must never pin a local world.
        if (legacyViewDistance)
            return NormalizeViewDistanceLimit(*legacyViewDistance);
        return NormalizeViewDistanceLimit(configured);
    }

    constexpr int GrantViewDistance(int32_t requested, uint32_t configuredMaximum) {
        const int maximum = configuredMaximum == 0 ? kMaxViewDistance
            : static_cast<int>(NormalizeViewDistanceLimit(configuredMaximum));
        return std::clamp(requested, kMinViewDistance, maximum);
    }

    constexpr int64_t ChunkDistanceSquared(int64_t dx, int64_t dz) {
        return dx * dx + dz * dz;
    }

    constexpr bool InStreamingViewDistance(int64_t dx, int64_t dz, int radius, bool rounded) {
        if (radius <= 0 || dx < -radius || dx > radius || dz < -radius || dz > radius)
            return false;
        if (rounded) {
            dx = std::max<int64_t>(0, (dx < 0 ? -dx : dx) - 1);
            dz = std::max<int64_t>(0, (dz < 0 ? -dz : dz) - 1);
            return ChunkDistanceSquared(dx, dz) < static_cast<int64_t>(radius) * radius;
        }
        return ChunkDistanceSquared(dx, dz) <= static_cast<int64_t>(radius) * radius;
    }

    template<class Pos>
    std::vector<Pos> BuildChunkStreamOffsets(int radius, bool rounded) {
        std::vector<Pos> order;
        if (radius <= 0)
            return order;
        const int diameter = radius * 2 + 1;
        order.reserve(static_cast<std::size_t>(diameter) * diameter);
        for (int dx = -radius; dx <= radius; ++dx)
            for (int dz = -radius; dz <= radius; ++dz)
                if (InStreamingViewDistance(dx, dz, radius, rounded))
                    order.push_back({dx, dz});
        std::ranges::sort(order, {}, [](const Pos& p) { return ChunkDistanceSquared(p.x, p.z); });
        return order;
    }

    template<class Pos>
    std::optional<Pos> FlightStreamLead(Pos center, int radius, double motionX, double motionZ) {
        const double speed = std::hypot(motionX, motionZ);
        if (!std::isfinite(speed) || speed < 1.0 || radius < 3)
            return std::nullopt;
        constexpr double lookAheadTicks = 14.0;
        constexpr double blocksPerChunk = 16.0;
        const double lead = std::clamp(speed * lookAheadTicks / blocksPerChunk, 2.0,
                                       static_cast<double>(std::min(radius - 1, 5)));
        return Pos{center.x + static_cast<int>(std::lround(lead * motionX / speed)),
                   center.z + static_cast<int>(std::lround(lead * motionZ / speed))};
    }

    template<class Pos>
    constexpr int64_t ChunkGenerationPriority(Pos pos, Pos center, std::optional<Pos> flightLead) {
        const auto distance = [pos](Pos point) {
            return ChunkDistanceSquared(static_cast<int64_t>(pos.x) - point.x,
                                        static_cast<int64_t>(pos.z) - point.z);
        };
        const int64_t current = distance(center);
        return flightLead ? std::min(current, 4 + distance(*flightLead)) : current;
    }
}
