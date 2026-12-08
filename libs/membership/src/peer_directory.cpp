#include "membership/peer_directory.hpp"

namespace cn::membership {

std::optional<cn::PeerRecord> PeerDirectory::find_peer(cn::PeerId id) const {
    const auto peer = peers_.find(id);
    if (peer == peers_.end()) {
        return std::nullopt;
    }
    return cn::PeerRecord{id, peer->second.address};
}

std::vector<cn::PeerRecord> PeerDirectory::active_peers() const {
    std::vector<cn::PeerRecord> active;
    active.reserve(peers_.size());
    for (const auto& [id, entry] : peers_) {
        active.push_back({id, entry.address});
    }
    return active;
}

void PeerDirectory::upsert_peer(cn::PeerId id, const cn::NetAddress& address, TimePoint now) {
    peers_.insert_or_assign(id, Entry{address, now, std::nullopt});
}

bool PeerDirectory::remove_peer(cn::PeerId id) {
    return peers_.erase(id) != 0;
}

bool PeerDirectory::record_heartbeat(cn::PeerId id, std::uint64_t counter, TimePoint now) {
    const auto peer = peers_.find(id);
    if (peer == peers_.end()) {
        return false;
    }

    auto& entry = peer->second;
    if (entry.heartbeat_counter && counter <= *entry.heartbeat_counter) {
        return false;
    }

    entry.heartbeat_counter = counter;
    entry.last_seen = now;
    return true;
}

std::vector<cn::PeerId> PeerDirectory::expire_peers(TimePoint now,
                                                    std::chrono::milliseconds timeout) {
    std::vector<cn::PeerId> expired;
    for (auto peer = peers_.begin(); peer != peers_.end();) {
        if (now - peer->second.last_seen >= timeout) {
            expired.push_back(peer->first);
            peer = peers_.erase(peer);
        } else {
            ++peer;
        }
    }
    return expired;
}

} // namespace cn::membership
