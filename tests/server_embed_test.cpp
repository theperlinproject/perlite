#include "test_util.hpp"
#include "test_auth.hpp"

#include "support/EmbeddedServer.hpp"
#include "network/Batch.hpp"
#include "protocol/Packets.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace perlite;
namespace proto = perlite::proto2259;

template <class P> static bool SendPacket(Transport& t, BatchCodec& codec, const P& packet) {
    std::vector<uint8_t> body, content;
    net::EncodeChecked(packet, body);
    BatchCodec::AppendPacket(content, P::kId, body);
    return t.SendReliable(codec.Seal(content));
}

static bool WaitFor(Transport& t, BatchCodec& codec, uint32_t id,
                    std::vector<std::pair<uint32_t, std::vector<uint8_t>>>& seen,
                    std::vector<uint8_t>* received = nullptr) {
    for (int i = 0; i < 200; i++) {
        std::vector<uint8_t> wire;
        while (t.TryReceive(wire)) {
            std::vector<uint8_t> content;
            if (!codec.Open(wire, content))
                continue;
            BatchCodec::Split(content, [&](uint32_t pid, std::span<const uint8_t> body) {
                seen.emplace_back(pid, std::vector<uint8_t>(body.begin(), body.end()));
                if (pid == proto::NetworkSettingsPacket::kId)
                    codec.EnableCompression(256);
            });
        }
        for (auto it = seen.begin(); it != seen.end(); ++it)
            if (it->first == id) {
                if (received)
                    *received = std::move(it->second);
                seen.erase(it);
                return true;
            }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

int main() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "perlite_embed_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    {
        std::ofstream properties(dir / "server.properties");
        properties << "online-mode=true\nview-distance=8\n";
        CHECK(properties.good());
    }

    EmbeddedServer embedded;
    CHECK(!embedded.Running());
    std::string error;
    CHECK(embedded.Start(dir.string(),
                         "{\"terrain_backend\":\"cpu\",\"generator\":\"flat\",\"view_distance\":8,\"world_storage\":\"none\"}", error));
    if (!embedded.Running()) {
        std::fprintf(stderr, "start: %s\n", error.c_str());
        return 1;
    }

    std::unique_ptr<Transport> transport = embedded.Connect();
    CHECK(transport != nullptr);
    if (!transport)
        return 1;
    CHECK(transport->IsConnected());
    CHECK(transport->Info().protocol == kBedrockProtocol && transport->Info().version == kBedrockVersion);

    BatchCodec codec;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> seen;
    proto::RequestNetworkSettingsPacket req;
    req.clientProtocol = kBedrockProtocol;
    CHECK(SendPacket(*transport, codec, req));
    CHECK(WaitFor(*transport, codec, proto::NetworkSettingsPacket::kId, seen));

    testauth::Account me("Solo", "");
    proto::LoginPacket login;
    login.protocolVersion = kBedrockProtocol;
    login.tokens.identity = me.Identity(me.Chain(false), 2);
    login.tokens.client = me.ClientToken();
    CHECK(SendPacket(*transport, codec, login));
    std::vector<uint8_t> loginStatus;
    CHECK(WaitFor(*transport, codec, proto::PlayStatusPacket::kId, seen, &loginStatus));
    proto::PlayStatusPacket status;
    net::ReadStream statusStream(loginStatus.data(), loginStatus.size());
    CHECK(Read(statusStream, status) && statusStream.ok && status.status == proto::PlayStatusPacketStatus::LoginSuccess);
    CHECK(WaitFor(*transport, codec, proto::ResourcePacksInfoPacket::kId, seen));

    proto::ResourcePackClientResponsePacket have;
    have.responseStatus = proto::ResourcePackClientResponsePacketResponseStatus::HaveAllPacks;
    CHECK(SendPacket(*transport, codec, have));
    CHECK(WaitFor(*transport, codec, proto::ResourcePackStackPacket::kId, seen));
    proto::ResourcePackClientResponsePacket done;
    done.responseStatus = proto::ResourcePackClientResponsePacketResponseStatus::Completed;
    CHECK(SendPacket(*transport, codec, done));
    CHECK(WaitFor(*transport, codec, proto::StartGamePacket::kId, seen));

    CHECK(WaitFor(*transport, codec, proto::CreativeContentPacket::kId, seen));

    int centerX = 0, centerZ = 0;
    const auto requestRadius = [&](int requested, int expected) {
        proto::RequestChunkRadiusPacket radius;
        radius.chunkRadius = requested;
        radius.maxRadius = 128;
        CHECK(SendPacket(*transport, codec, radius));
        std::vector<uint8_t> body;
        if (!WaitFor(*transport, codec, proto::ChunkRadiusUpdatePacket::kId, seen, &body)) {
            CHECK(false);
            return;
        }
        proto::ChunkRadiusUpdatePacket granted;
        net::ReadStream stream(body.data(), body.size());
        CHECK(Read(stream, granted) && stream.ok && granted.chunkRadius == expected);
        if (!WaitFor(*transport, codec, proto::NetworkChunkPublisherUpdatePacket::kId, seen, &body)) {
            CHECK(false);
            return;
        }
        proto::NetworkChunkPublisherUpdatePacket publisher;
        net::ReadStream publisherStream(body.data(), body.size());
        CHECK(Read(publisherStream, publisher) && publisherStream.ok && publisher.radius == expected * 16u);
        centerX = static_cast<int>(std::floor(publisher.coordinates.x / 16.0));
        centerZ = static_cast<int>(std::floor(publisher.coordinates.z / 16.0));
    };
    requestRadius(8, 8);
    CHECK(WaitFor(*transport, codec, proto::PlayStatusPacket::kId, seen));
    proto::SetLocalPlayerAsInitializedPacket initialized;
    CHECK(SendPacket(*transport, codec, initialized));
    CHECK(embedded.SetPaused(true));
    requestRadius(24, 24);
    requestRadius(2, 2);
    requestRadius(12, 12);

    bool outsideInitial = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!outsideInitial && std::chrono::steady_clock::now() < deadline) {
        std::vector<uint8_t> body;
        if (!WaitFor(*transport, codec, proto::LevelChunkPacket::kId, seen, &body))
            continue;
        proto::LevelChunkPacket chunk;
        net::ReadStream stream(body.data(), body.size());
        if (Read(stream, chunk) && stream.ok)
            outsideInitial = std::abs(chunk.x - centerX) > 8 || std::abs(chunk.z - centerZ) > 8;
    }
    CHECK(outsideInitial);
    CHECK(embedded.SetPaused(false));
    requestRadius(16, 16);
    CHECK(embedded.SetPaused(true)); // stopping a paused server must not hang

    transport->Disconnect();
    CHECK(!transport->IsConnected());
    embedded.Stop();
    CHECK(!embedded.Running());
    std::filesystem::remove_all(dir);
    if (g_failed) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failed);
        return 1;
    }
    std::puts("server_embed_test ok");
    return 0;
}
