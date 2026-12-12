#pragma once

#include "common/peer_directory.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace cn::membership {

class PeerDirectory : public cn::IPeerDirectory {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    
    std::optional<cn::PeerRecord> find_peer(cn::PeerId id) const override;
    std::vector<cn::PeerRecord> active_peers() const override;

    void upsert_peer(cn::PeerId id,
                     const cn::NetAddress& address,
                     TimePoint now,
                     std::uint64_t session = 0);
    bool remove_peer(cn::PeerId id);
    bool record_heartbeat(cn::PeerId id, std::uint64_t counter, TimePoint now);
    std::vector<cn::PeerId> expire_peers(TimePoint now, std::chrono::milliseconds timeout);

private:
    struct Entry {
        cn::NetAddress address;
        TimePoint last_seen;
        std::optional<std::uint64_t> heartbeat_counter;
        std::uint64_t session = 0;
    };

    std::map<cn::PeerId, Entry> peers_;
};

} // namespace cn::membership
