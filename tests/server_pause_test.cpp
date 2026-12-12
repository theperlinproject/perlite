#include "test_util.hpp"
#include "support/LoopbackClient.hpp"
#include <filesystem>

using namespace perlite;
using namespace perlite::testclient;

int main() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("perlite_pause_test_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    ServerConfig config;
    config.dataDir = dir.string();
    config.pluginDir = (dir / "plugins").string();
    config.generator = "flat";
    config.terrainBackend = "cpu";
    config.worldStorage = "none";
    config.loopbackOnly = true;
    config.nethernet = false;
    config.gameMode = 0;
    config.viewDistance = 0;
    config.maxThreads = 2;
    Server server(config);
    std::string error;
    if (!server.Start(error)) {
        std::fprintf(stderr, "start: %s\n", error.c_str());
        fs::remove_all(dir);
        return 1;
    }
    server.SetRule("dodaylightcycle", 1);
    server.SetRule("domobspawning", 0);
    Client player(server, "PauseTester");
    Join(player, 2);
    player.Send(proto::SetLocalPlayerAsInitializedPacket{});
    player.Settle();
    auto players = server.InGamePlayers();
    CHECK(players.size() == 1);
    if (players.size() != 1) {
        server.Stop();
        fs::remove_all(dir);
        return 1;
    }
    Session& session = *players.front();
    session.AddEffect(1, 0, 200);
    session.SetFood(10, 0);
    session.SetHealth(10);
    const auto effectTicks = [&]() {
        for (auto e : session.Effects())
            if (e.id == 1)
                return e.ticks;
        return 0;
    };
    const int effect = effectTicks();
    const auto tick = server.TickCount();
    const auto time = server.DayTime();
    CHECK(effect > 0);
    proto::MovePlayerPacket move;
    move.position = {static_cast<float>(session.X() + 1), static_cast<float>(session.Y()),
                     static_cast<float>(session.Z())};
    const float beforePauseX = move.position.x;
    player.Send(move);
    CHECK(server.SetEmbeddedPaused(true));
    move.position.x += 3;
    player.Send(move);
    player.Settle(1);
    CHECK(server.EmbeddedPaused());
    CHECK(session.X() == beforePauseX);
    CHECK(server.TickCount() == tick);
    CHECK(server.DayTime() == time);
    player.Take<proto::ChunkRadiusUpdatePacket>();
    for (int radius : {8, 24, 2, 12, 128, 4}) {
        proto::RequestChunkRadiusPacket request;
        request.chunkRadius = radius;
        request.maxRadius = 128;
        player.Send(request);
        player.Settle(1);
        auto granted = player.Take<proto::ChunkRadiusUpdatePacket>();
        CHECK(!granted.empty() && granted.back().chunkRadius == radius);
    }
    player.Settle(20);
    CHECK(server.TickCount() == tick);
    CHECK(server.DayTime() == time);
    CHECK(session.Health() == 10);
    CHECK(session.Food() == 10);
    CHECK(effectTicks() == effect);
    CHECK(server.SetEmbeddedPaused(false));
    player.Send(move);
    player.Settle(1);
    CHECK(!server.EmbeddedPaused());
    CHECK(server.TickCount() == tick + 1);
    CHECK(server.DayTime() == time + 1);
    CHECK(effectTicks() == effect - 1);
    CHECK(session.X() == move.position.x);
    CHECK(server.SetEmbeddedPaused(true));
    player.Settle(1);
    server.Stop();
    fs::remove_all(dir);
    if (g_failed)
        return 1;
    std::puts("server_pause_test ok");
}
