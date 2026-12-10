// handshake.h -- Stage 5 JOIN / WELCOME / HELLO 3-way handshake, pending table,
// cookie verification, anti-amplification, and restart/collision handling
// (protocol.md sections 2, 7, 8).
#ifndef HANDSHAKE_H
#define HANDSHAKE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "packet.h"
#include "session.h"
#include "validation.h"

namespace Protocol {

constexpr uint64_t PENDING_TTL_MS  = 5000;  // 5 s lifetime of a half-open entry
constexpr size_t   PENDING_MAX     = 32;    // max half-open entries per peer
constexpr size_t   PENDING_PER_SRC = 4;     // max half-open entries per source IP

enum class HandshakeAction {
    None,         // Dropped or no reply needed
    SendWelcome,  // Responder: send out_packet to src_addr
    SendHello,    // Initiator: send out_packet to src_addr (reliable seq=1 on stream 0)
    SendAck       // Responder: send ACK for HELLO to src_addr
};

struct HandshakeEvents {
    bool     established       = false;
    bool     replaced_old_link = false;
    uint32_t peer_id           = 0;
};

struct PendingKey {
    EndpointAddr addr{};
    uint64_t     client_session = 0;

    bool operator<(const PendingKey& other) const
    {
        if (addr != other.addr) return addr < other.addr;
        return client_session < other.client_session;
    }
};

struct PendingEntry {
    PendingKey key{};
    uint32_t peer_id           = 0;
    uint64_t responder_session = 0;
    std::array<uint8_t, COOKIE_SIZE> cookie{};
    uint64_t created_at_ms     = 0;
};

class HandshakeManager {
public:
    explicit HandshakeManager(SessionTable& sessions);

    // Initiator: creates (or reuses on retry) a JOIN packet for `target`.
    // Repeated calls for the same target reuse the same local session Sj.
    Packet buildJoin(const EndpointAddr& target,
                     uint64_t now_ms,
                     const std::vector<uint8_t>& extra_payload = {});

    void clearOutboundJoin(const EndpointAddr& target);

    // Removes responder pending entries older than PENDING_TTL_MS.
    void expirePending(uint64_t now_ms);

    size_t pendingCount() const { return pending_.size(); }
    size_t outboundJoinCount() const { return outbound_.size(); }

    // Dispatches JOIN, WELCOME, or HELLO after parseHeader() has succeeded.
    HandshakeAction handlePacket(const ParsedDatagram& dgram,
                                 const EndpointAddr& src_addr,
                                 uint64_t now_ms,
                                 Packet& out_packet,
                                 HandshakeEvents& events,
                                 ValidationCounters* counters = nullptr);

private:
    struct OutboundJoin {
        uint64_t local_session = 0;
        uint64_t created_at_ms = 0;
    };

    HandshakeAction handleJoin(const ParsedDatagram& dgram,
                               const EndpointAddr& src_addr,
                               uint64_t now_ms,
                               Packet& out_welcome);

    HandshakeAction handleWelcome(const ParsedDatagram& dgram,
                                  const EndpointAddr& src_addr,
                                  uint64_t now_ms,
                                  Packet& out_hello,
                                  HandshakeEvents& events,
                                  ValidationCounters* counters);

    HandshakeAction handleHello(const ParsedDatagram& dgram,
                                const EndpointAddr& src_addr,
                                uint64_t now_ms,
                                Packet& out_ack,
                                HandshakeEvents& events,
                                ValidationCounters* counters);

    size_t countPendingForIp(uint32_t ip_be) const;

    SessionTable& sessions_;
    std::map<EndpointAddr, OutboundJoin> outbound_;
    std::map<PendingKey, PendingEntry>   pending_;
};

} // namespace Protocol

#endif
