#include "test_util.hpp"
#include "server/EmbeddedPause.hpp"
#include "network/loopback/LoopbackListener.hpp"

using namespace perlite;

int main() {
    for (bool frozen : {false, true})
        for (int steps : {0, 1, 20})
            for (int sprint : {0, 1, 100}) {
                CHECK(!AdvanceWorldTick(true, frozen, steps, sprint));
                CHECK(AdvanceWorldTick(false, frozen, steps, sprint) == (!frozen || steps || sprint));
            }
    EventQueue events;
    LoopbackListener listener;
    std::string error;
    CHECK(listener.Start(events, error));
    auto client = listener.Connect();
    CHECK(client != nullptr);
    if (!client)
        return 1;
    uint8_t byte = 1;
    CHECK(client->Send(&byte, 1));
    CHECK(!QueueEmbeddedPause(events, false, true));
    CHECK(QueueEmbeddedPause(events, true, true));
    byte = 2;
    CHECK(client->Send(&byte, 1));
    CHECK(QueueEmbeddedPause(events, true, false));
    byte = 3;
    CHECK(client->Send(&byte, 1));
    std::vector<NetEvent> batch;
    events.Drain(batch);
    using Type = NetEvent::Type;
    const std::vector<Type> expected{Type::Open, Type::Message, Type::HostPause,
                                     Type::Message, Type::HostResume, Type::Message};
    CHECK(batch.size() == expected.size());
    if (batch.size() == expected.size()) {
        for (size_t i = 0; i < batch.size(); ++i)
            CHECK(batch[i].type == expected[i]);
        CHECK(batch[1].data == std::vector<uint8_t>{1});
        CHECK(batch[3].data == std::vector<uint8_t>{2});
        CHECK(batch[5].data == std::vector<uint8_t>{3});
    }
    listener.Stop();
    if (g_failed)
        return 1;
    std::puts("server_pause_policy_test ok");
}
