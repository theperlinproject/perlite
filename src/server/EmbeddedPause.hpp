#pragma once
#include "network/Connection.hpp"

namespace perlite {
    // Serialize host controls with the actual loopback message queue, never
    // change server simulation state on the embedding thread.
    inline bool QueueEmbeddedPause(EventQueue& events, bool loopbackOnly, bool paused) {
        if (!loopbackOnly)
            return false;
        NetEvent event;
        event.type = paused ? NetEvent::Type::HostPause : NetEvent::Type::HostResume;
        events.Push(std::move(event));
        return true;
    }

    constexpr bool AdvanceWorldTick(bool paused, bool frozen, int64_t steps, int64_t sprint) {
        return !paused && (!frozen || steps > 0 || sprint > 0);
    }
}
