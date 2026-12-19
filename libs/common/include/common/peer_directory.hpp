#pragma once

#include "common/transport.hpp"

#include <optional>
#include <vector>

namespace cn {

struct PeerRecord {
    PeerId id;
    NetAddress address;
    std::uint64_t session = 0;
};

class IPeerDirectory {
public:
    virtual ~IPeerDirectory() = default;

    virtual std::optional<PeerRecord> find_peer(PeerId id) const = 0;
    virtual std::vector<PeerRecord> active_peers() const = 0;
};

} // namespace cn
