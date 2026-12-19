#include "membership/peer_directory.hpp"

namespace cn::membership {

std::optional<cn::PeerRecord> PeerDirectory::find_peer(cn::PeerId id) const {
    const auto found = peers_.find(id);
    if (found == peers_.end()) {
        return std::nullopt;
    }
    return cn::PeerRecord{id, found->second.address, found->second.session};
}

std::vector<cn::PeerRecord> PeerDirectory::active_peers() const {
    std::vector<cn::PeerRecord> records;
    records.reserve(peers_.size());
    for (const auto& peer : peers_) {
        const cn::PeerId id = peer.first;
        const Entry& entry = peer.second;
        records.push_back({id, entry.address, entry.session});
    }
    return records;
}

void PeerDirectory::upsert_peer(cn::PeerId id,
                                const cn::NetAddress& address,
                                TimePoint now,
                                std::uint64_t session) {
    peers_.insert_or_assign(id, Entry{address, now, std::nullopt, session});
}

bool PeerDirectory::remove_peer(cn::PeerId id) {
    return peers_.erase(id) != 0;
}

bool PeerDirectory::record_heartbeat(cn::PeerId id, std::uint64_t counter, TimePoint now) {
    const auto found = peers_.find(id);
    if (found == peers_.end()) {
        return false;
    }

    Entry& entry = found->second;
    if (entry.heartbeat_counter && counter <= *entry.heartbeat_counter) {
        return false;
    }

    entry.heartbeat_counter = counter;
    entry.last_seen = now;
    return true;
}

std::vector<cn::PeerId> PeerDirectory::expire_peers(TimePoint now,
                                                   std::chrono::milliseconds timeout) {
    std::vector<cn::PeerId> expired_ids;
    auto peer = peers_.begin();
    while (peer != peers_.end()) {
        const auto silence = now - peer->second.last_seen;
        if (silence >= timeout) {
            expired_ids.push_back(peer->first);
            peer = peers_.erase(peer);
        } else {
            ++peer;
        }
    }
    return expired_ids;
}

} // namespace cn::membership
