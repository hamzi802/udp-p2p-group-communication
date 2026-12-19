#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cn {

using PeerId      = uint32_t;
using StreamId    = uint8_t;
using MessageType = uint8_t;

struct NetAddress {
    std::string ip;
    uint16_t port = 0;

    bool operator==(const NetAddress& other) const
    {
        return ip == other.ip && port == other.port;
    }
    bool operator!=(const NetAddress& other) const
    {
        return !(*this == other);
    }
};

// Result codes defined in docs/protocol.md section 10.
enum class SendResult {
    OK,
    PEER_UNKNOWN,
    PAYLOAD_TOO_LARGE,  // > 1152 bytes
    QUEUE_FULL,
    LINK_FAILED,
    BAD_TYPE
};

// Link failure reasons defined in docs/protocol.md section 10.
enum class LinkFailReason {
    RETRIES_EXHAUSTED,
    REPLACED,
    LEFT
};

struct TransportCallbacks {
    // Delivered in order, once per reliable message per stream (also delivers unreliable app packets).
    // Must not block; heavy application work should be queued elsewhere.
    std::function<void(PeerId peer,
                       StreamId stream,
                       MessageType type,
                       const std::vector<uint8_t>& payload)> on_message;

    std::function<void(PeerId peer)> on_link_established;
    std::function<void(PeerId peer, LinkFailReason reason)> on_link_failed;
};

// Shared transport contract used by M2, M3, and M4 (implemented by M1 in libs/rudp).
class ITransport {
public:
    virtual ~ITransport() = default;

    virtual PeerId local_id() const = 0;

    virtual SendResult send(PeerId peer,
                            StreamId stream,
                            MessageType type,
                            const std::vector<uint8_t>& payload) = 0;

    virtual SendResult send_unreliable(PeerId peer,
                                       MessageType type,
                                       const std::vector<uint8_t>& payload) = 0;

    // Restricted to multicast / bootstrap JOIN only.
    virtual SendResult send_to_addr(const NetAddress& addr,
                                    MessageType type,
                                    const std::vector<uint8_t>& payload) = 0;

    // Drops only unsent queued messages on (peer, stream); in-flight packets keep retrying.
    virtual size_t cancel_queued(PeerId peer, StreamId stream) = 0;

    virtual void set_callbacks(TransportCallbacks callbacks) = 0;
};

inline const char* sendResultText(SendResult res)
{
    switch (res) {
        case SendResult::OK:                return "OK";
        case SendResult::PEER_UNKNOWN:      return "PEER_UNKNOWN";
        case SendResult::PAYLOAD_TOO_LARGE: return "PAYLOAD_TOO_LARGE";
        case SendResult::QUEUE_FULL:        return "QUEUE_FULL";
        case SendResult::LINK_FAILED:       return "LINK_FAILED";
        case SendResult::BAD_TYPE:          return "BAD_TYPE";
    }
    return "UNKNOWN";
}

inline const char* linkFailReasonText(LinkFailReason reason)
{
    switch (reason) {
        case LinkFailReason::RETRIES_EXHAUSTED: return "RETRIES_EXHAUSTED";
        case LinkFailReason::REPLACED:          return "REPLACED";
        case LinkFailReason::LEFT:              return "LEFT";
    }
    return "UNKNOWN";
}

} // namespace cn
