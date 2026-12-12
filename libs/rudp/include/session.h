// session.h -- Stage 4 peer identity, endpoint addresses, link session records,
// and stateful validation steps 10-14 (protocol.md sections 7 & 8).
#ifndef SESSION_H
#define SESSION_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <netinet/in.h>
#include <string>
#include <unordered_map>

#include "channel.h"
#include "common/transport.hpp"
#include "reliability.h"
#include "validation.h"

namespace Protocol {

constexpr size_t COOKIE_SIZE = 8;

// Cryptographically random bytes from getrandom() (or /dev/urandom fallback).
bool fillSecureRandom(void* dst, size_t len);
uint32_t generateNonZeroId();
uint64_t generateNonZeroSession();
std::array<uint8_t, COOKIE_SIZE> generateCookie();

// Canonical IPv4 + UDP port endpoint (network byte order).
struct EndpointAddr {
    uint32_t ip_be   = 0;
    uint16_t port_be = 0;

    static EndpointAddr fromSockAddr(const sockaddr_in& addr);
    static bool fromIPv4Port(const std::string& ip, uint16_t host_port, EndpointAddr& out);
    sockaddr_in toSockAddr() const;
    std::string toString() const;

    bool operator==(const EndpointAddr& other) const
    {
        return ip_be == other.ip_be && port_be == other.port_be;
    }
    bool operator!=(const EndpointAddr& other) const
    {
        return !(*this == other);
    }
    bool operator<(const EndpointAddr& other) const
    {
        if (ip_be != other.ip_be) return ip_be < other.ip_be;
        return port_be < other.port_be;
    }
};

enum class LinkStatus {
    Alive,
    Failed
};

// Link failure reasons shared with cn::ITransport (protocol.md section 10).
using LinkFailReason = cn::LinkFailReason;
using cn::linkFailReasonText;

// Per-peer state for one link incarnation (protocol.md sections 1, 7, 8).
struct PeerLink {
    uint32_t peer_id        = 0;
    EndpointAddr address{};
    uint64_t local_session  = 0;
    uint64_t remote_session = 0;
    LinkStatus status       = LinkStatus::Alive;
    uint64_t last_heard_ms  = 0;
    std::array<ChannelState, 2> channels{};
    RttEstimator rtt{};           // Per-link RTT/RTO estimator (shared by both streams)
    uint8_t next_rr_stream  = 0;  // Round-robin stream alternation (0 or 1)

    // Builds an outgoing RELIABLE packet from an InFlightPacket entry.
    Packet buildDataPacket(uint32_t local_id, uint8_t stream, const InFlightPacket& pkt) const;

    // Stage 8: builds an immediate ACK (or zero-window PROBE) for `stream`.
    Packet buildAckPacket(uint32_t local_id, uint8_t stream, bool probe = false) const;

    // Stage 7 + 8: feeds a validated reliable packet into `channels[stream]`, delivers
    // consecutive in-order messages, and builds an immediate ACK on Accepted/Duplicate.
    ReceivePacketResult handleReliableData(uint32_t local_id,
                                             const ParsedDatagram& dgram,
                                             std::vector<ReceivedMessage>& out_delivered,
                                             Packet& out_ack,
                                             bool& should_send_ack);

    // Stage 9: dequeues the next packet to transmit across streams 0 and 1 in round-robin
    // order (returns false if neither stream can send right now).
    bool popNextPacketToSend(uint32_t local_id, uint64_t now_ms, Packet& out_packet);

    // Stages 10, 11, 12: processes ACK/SACK/window (updating RTT with Karn's rule),
    // appends any fast-retransmit packets, and replies with an immediate ACK on PROBE.
    bool handleIncomingAck(uint32_t local_id,
                           const ParsedDatagram& dgram,
                           uint64_t now_ms,
                           std::vector<Packet>& out_packets);

    // Stages 10 & 12: checks retransmission timers (with backoff and MAX_RETRIES failure)
    // and zero-window PROBE timers across both streams.
    // Sets `out_link_failed = true` once if retries exhaust and link transitions Alive -> Failed.
    void pollTimers(uint32_t local_id,
                    uint64_t now_ms,
                    std::vector<Packet>& out_packets,
                    bool& out_link_failed);

    // Earliest upcoming timeout or zero-window probe deadline (UINT64_MAX if idle).
    uint64_t nextTimerDeadlineMs() const;
};

// Stateful validation results (protocol.md section 7 steps 10-14).
enum class AcceptResult {
    Ok = 0,
    E_UNKNOWN_PEER,  // Step 10: sender_id has no link
    E_ADDRESS,       // Step 11: source IP:port != link.address
    E_SESSION,       // Step 12: link not alive or session IDs mismatch
    E_ACK,           // Step 13: ack/sack outside [send_una, send_next]
    E_SEQ_WINDOW     // Step 14: reliable seq >= recv_next + 32
};

const char* acceptResultText(AcceptResult result);

class SessionTable {
public:
    SessionTable();
    explicit SessionTable(uint32_t local_id);

    uint32_t localId() const { return local_id_; }
    uint64_t localSessionTag() const { return local_session_tag_; }

    PeerLink* findLink(uint32_t peer_id);
    const PeerLink* findLink(uint32_t peer_id) const;

    // Collision / restart guard (protocol.md section 8):
    // Returns true if no link exists, the old link is not ALIVE, or `addr` matches
    // the existing link's address. Drops live cross-address hijacks.
    bool canReplaceLink(uint32_t peer_id, const EndpointAddr& addr) const;

    // Installs a new link incarnation for `peer_id` with fresh channel state (seq = 1).
    // Sets `*replaced_alive = true` if an active ALIVE link was replaced.
    PeerLink& installLink(uint32_t peer_id,
                          const EndpointAddr& addr,
                          uint64_t local_session,
                          uint64_t remote_session,
                          uint64_t now_ms,
                          bool* replaced_alive = nullptr);

    // Transitions an ALIVE link to Failed and discards channel queues/state.
    // Returns true only on the ALIVE -> Failed transition (fire link_failed once).
    bool markLinkFailed(uint32_t peer_id, LinkFailReason reason);

    // Runs protocol.md section 7 steps 10-14 in order. Refreshes last_heard_ms after step 12.
    AcceptResult acceptPacket(const ParsedDatagram& datagram,
                              const EndpointAddr& src_addr,
                              uint64_t now_ms,
                              ValidationCounters* counters = nullptr,
                              PeerLink** out_link = nullptr);

    std::unordered_map<uint32_t, PeerLink>& links() { return links_; }
    const std::unordered_map<uint32_t, PeerLink>& links() const { return links_; }

private:
    uint32_t local_id_;
    uint64_t local_session_tag_;
    std::unordered_map<uint32_t, PeerLink> links_;
};

} // namespace Protocol

#endif
