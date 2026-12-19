#include "membership/peer_directory.hpp"

#include <chrono>
#include <iostream>
#include <vector>

namespace {

using cn::membership::PeerDirectory;
using namespace std::chrono_literals;

bool lookup_update_and_remove() {
    PeerDirectory directory;
    const cn::IPeerDirectory& view = directory;
    const PeerDirectory::TimePoint now{};
    const cn::NetAddress original{"127.0.0.1", 8080};
    const cn::NetAddress updated{"127.0.0.1", 9090};

    if (!view.active_peers().empty() || view.find_peer(20)) {
        return false;
    }

    directory.upsert_peer(20, original, now);
    const auto snapshot = view.active_peers();
    directory.upsert_peer(20, updated, now);
    const auto peer = view.find_peer(20);

    return snapshot.size() == 1 && snapshot.front().id == 20 &&
           snapshot.front().address == original && view.active_peers().size() == 1 &&
           peer && peer->id == 20 && peer->address == updated &&
           directory.remove_peer(20) && !directory.remove_peer(20) &&
           !view.find_peer(20) && view.active_peers().empty();
}

bool heartbeat_expiry_and_reconnect() {
    PeerDirectory directory;
    const PeerDirectory::TimePoint start{};
    const cn::NetAddress address{"127.0.0.1", 8080};
    directory.upsert_peer(20, address, start);
    directory.upsert_peer(30, address, start);

    if (directory.record_heartbeat(40, 1, start) ||
        !directory.record_heartbeat(20, 0, start + 1ms) ||
        !directory.record_heartbeat(20, 5, start + 4ms) ||
        directory.record_heartbeat(20, 5, start + 8ms) ||
        directory.record_heartbeat(20, 4, start + 9ms)) {
        return false;
    }

    if (!directory.expire_peers(start + 9ms, 10ms).empty() ||
        directory.expire_peers(start + 10ms, 10ms) != std::vector<cn::PeerId>{30} ||
        directory.expire_peers(start + 14ms, 10ms) != std::vector<cn::PeerId>{20}) {
        return false;
    }

    directory.upsert_peer(20, address, start + 15ms);
    if (!directory.record_heartbeat(20, 9, start + 16ms)) {
        return false;
    }

    directory.upsert_peer(20, address, start + 17ms);
    return directory.record_heartbeat(20, 0, start + 18ms);
}

} // namespace

int main() {
    if (!lookup_update_and_remove()) {
        std::cerr << "Peer lookup, update, or removal failed\n";
        return 1;
    }
    if (!heartbeat_expiry_and_reconnect()) {
        std::cerr << "Heartbeat, expiry, or reconnect failed\n";
        return 1;
    }
    return 0;
}
