#include "session.h"
#include "protocol.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <arpa/inet.h>
#include <sys/random.h>
#include <unistd.h>

namespace Protocol {

namespace {

AcceptResult recordAccept(AcceptResult result, ValidationCounters* counters)
{
    if (counters == nullptr)
        return result;

    switch (result) {
        case AcceptResult::Ok:             break;
        case AcceptResult::E_UNKNOWN_PEER: ++counters->unknown_peer; break;
        case AcceptResult::E_ADDRESS:      ++counters->address;      break;
        case AcceptResult::E_SESSION:      ++counters->session;      break;
        case AcceptResult::E_ACK:          ++counters->ack;          break;
        case AcceptResult::E_SEQ_WINDOW:   ++counters->seq_window;   break;
    }
    return result;
}

} // namespace

bool fillSecureRandom(void* dst, size_t len)
{
    auto* bytes = static_cast<uint8_t*>(dst);
    size_t offset = 0;

    while (offset < len) {
        const ssize_t n = getrandom(bytes + offset, len - offset, 0);
        if (n > 0) {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }

    if (offset == len)
        return true;

    // Fallback to /dev/urandom if getrandom() is unavailable.
    const int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
        return false;

    while (offset < len) {
        const ssize_t n = read(fd, bytes + offset, len - offset);
        if (n > 0) {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

uint32_t generateNonZeroId()
{
    uint32_t v = 0;
    while (v == 0) {
        if (!fillSecureRandom(&v, sizeof(v)))
            return 1;
    }
    return v;
}

uint64_t generateNonZeroSession()
{
    uint64_t v = 0;
    while (v == 0) {
        if (!fillSecureRandom(&v, sizeof(v)))
            return 1;
    }
    return v;
}

std::array<uint8_t, COOKIE_SIZE> generateCookie()
{
    std::array<uint8_t, COOKIE_SIZE> cookie{};
    fillSecureRandom(cookie.data(), cookie.size());
    return cookie;
}

EndpointAddr EndpointAddr::fromSockAddr(const sockaddr_in& addr)
{
    EndpointAddr out;
    out.ip_be = addr.sin_addr.s_addr;
    out.port_be = addr.sin_port;
    return out;
}

bool EndpointAddr::fromIPv4Port(const std::string& ip, uint16_t host_port, EndpointAddr& out)
{
    in_addr addr{};
    if (inet_pton(AF_INET, ip.c_str(), &addr) != 1)
        return false;
    out.ip_be = addr.s_addr;
    out.port_be = htons(host_port);
    return true;
}

sockaddr_in EndpointAddr::toSockAddr() const
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ip_be;
    addr.sin_port = port_be;
    return addr;
}

std::string EndpointAddr::toString() const
{
    char ip_buf[INET_ADDRSTRLEN]{};
    in_addr addr{};
    addr.s_addr = ip_be;
    if (inet_ntop(AF_INET, &addr, ip_buf, sizeof(ip_buf)) == nullptr)
        return "0.0.0.0:0";
    return std::string(ip_buf) + ":" + std::to_string(ntohs(port_be));
}

const char* linkFailReasonText(LinkFailReason reason)
{
    switch (reason) {
        case LinkFailReason::RETRIES_EXHAUSTED: return "RETRIES_EXHAUSTED";
        case LinkFailReason::REPLACED:          return "REPLACED";
        case LinkFailReason::LEFT:              return "LEFT";
    }
    return "UNKNOWN";
}

const char* acceptResultText(AcceptResult result)
{
    switch (result) {
        case AcceptResult::Ok:             return "ok";
        case AcceptResult::E_UNKNOWN_PEER: return "unknown peer";
        case AcceptResult::E_ADDRESS:      return "source address mismatch";
        case AcceptResult::E_SESSION:      return "stale or invalid session";
        case AcceptResult::E_ACK:          return "invalid ACK or SACK range";
        case AcceptResult::E_SEQ_WINDOW:   return "sequence number outside receive window";
    }
    return "unknown";
}

SessionTable::SessionTable()
    : local_id_(generateNonZeroId())
{
}

SessionTable::SessionTable(uint32_t local_id)
    : local_id_(local_id != 0 ? local_id : generateNonZeroId())
{
}

PeerLink* SessionTable::findLink(uint32_t peer_id)
{
    const auto it = links_.find(peer_id);
    return (it != links_.end()) ? &it->second : nullptr;
}

const PeerLink* SessionTable::findLink(uint32_t peer_id) const
{
    const auto it = links_.find(peer_id);
    return (it != links_.end()) ? &it->second : nullptr;
}

bool SessionTable::canReplaceLink(uint32_t peer_id, const EndpointAddr& addr) const
{
    const PeerLink* existing = findLink(peer_id);
    if (existing == nullptr)
        return true;
    if (existing->status != LinkStatus::Alive)
        return true;
    return existing->address == addr;
}

PeerLink& SessionTable::installLink(uint32_t peer_id,
                                    const EndpointAddr& addr,
                                    uint64_t local_session,
                                    uint64_t remote_session,
                                    uint64_t now_ms,
                                    bool* replaced_alive)
{
    auto it = links_.find(peer_id);
    const bool had_alive = (it != links_.end() && it->second.status == LinkStatus::Alive);
    if (replaced_alive != nullptr)
        *replaced_alive = had_alive;

    PeerLink& link = links_[peer_id];
    link.peer_id = peer_id;
    link.address = addr;
    link.local_session = local_session;
    link.remote_session = remote_session;
    link.status = LinkStatus::Alive;
    link.last_heard_ms = now_ms;
    link.channels[0].reset();
    link.channels[1].reset();
    link.next_rr_stream = 0;
    return link;
}

bool SessionTable::markLinkFailed(uint32_t peer_id, LinkFailReason /*reason*/)
{
    PeerLink* link = findLink(peer_id);
    if (link == nullptr || link->status != LinkStatus::Alive)
        return false;

    link->status = LinkStatus::Failed;
    link->channels[0].reset();
    link->channels[1].reset();
    link->next_rr_stream = 0;
    return true;
}

Packet PeerLink::buildAckPacket(uint32_t local_id, uint8_t stream, bool probe) const
{
    const uint8_t safe_stream = (stream == 0) ? 0 : 1;
    const AckFields fields = channels[safe_stream].buildAckFields();

    Packet ack;
    ack.header.type             = PacketType::ACK;
    ack.header.flags            = Flag::ACK_VALID | (probe ? Flag::PROBE : 0);
    ack.header.stream           = safe_stream;
    ack.header.window           = fields.window;
    ack.header.sender_id        = local_id;
    ack.header.sender_session   = local_session;
    ack.header.receiver_session = remote_session;
    ack.header.seq              = 0;
    ack.header.ack              = fields.ack;
    ack.header.sack             = fields.sack;
    ack.header.payload_len      = 0;
    return ack;
}

ReceivePacketResult PeerLink::handleReliableData(uint32_t local_id,
                                                 const ParsedDatagram& dgram,
                                                 std::vector<ReceivedMessage>& out_delivered,
                                                 Packet& out_ack,
                                                 bool& should_send_ack)
{
    should_send_ack = false;
    if (dgram.header.stream > 1)
        return ReceivePacketResult::OutOfWindow;

    const ReceivePacketResult res = channels[dgram.header.stream].onReliableReceive(
        dgram.header.seq, dgram.header.type, dgram.payload, dgram.payload_size, out_delivered);

    if (res == ReceivePacketResult::Accepted || res == ReceivePacketResult::Duplicate) {
        out_ack = buildAckPacket(local_id, dgram.header.stream, false);
        should_send_ack = true;
    }
    return res;
}

bool PeerLink::popNextPacketToSend(uint32_t local_id, uint64_t now_ms, Packet& out_packet)
{
    if (status != LinkStatus::Alive)
        return false;

    const uint8_t first  = (next_rr_stream == 0) ? 0 : 1;
    const uint8_t second = first ^ 1;

    for (uint8_t stream : {first, second}) {
        const InFlightPacket* sent = channels[stream].popNextToTransmit(now_ms);
        if (sent != nullptr) {
            out_packet = Packet{};
            out_packet.header.type             = sent->type;
            out_packet.header.flags            = Flag::RELIABLE;
            out_packet.header.stream           = stream;
            out_packet.header.window           = 0;
            out_packet.header.sender_id        = local_id;
            out_packet.header.sender_session   = local_session;
            out_packet.header.receiver_session = remote_session;
            out_packet.header.seq              = sent->seq;
            out_packet.header.ack              = 0;
            out_packet.header.sack             = 0;
            out_packet.payload                 = sent->payload;
            out_packet.header.payload_len      = static_cast<uint16_t>(out_packet.payload.size());

            next_rr_stream = stream ^ 1;
            return true;
        }
    }
    return false;
}

AcceptResult SessionTable::acceptPacket(const ParsedDatagram& datagram,
                                        const EndpointAddr& src_addr,
                                        uint64_t now_ms,
                                        ValidationCounters* counters,
                                        PeerLink** out_link)
{
    const PacketHeader& h = datagram.header;

    // Step 10: known sender_id
    PeerLink* link = findLink(h.sender_id);
    if (link == nullptr)
        return recordAccept(AcceptResult::E_UNKNOWN_PEER, counters);

    // Step 11: source IP:port matches link address
    if (link->address != src_addr)
        return recordAccept(AcceptResult::E_ADDRESS, counters);

    // Step 12: link alive and both session IDs match this incarnation
    if (link->status != LinkStatus::Alive ||
        h.receiver_session != link->local_session ||
        h.sender_session != link->remote_session) {
        return recordAccept(AcceptResult::E_SESSION, counters);
    }

    // Step 12 passed: refresh liveness timestamp (protocol.md section 7).
    link->last_heard_ms = now_ms;

    ChannelState& ch = link->channels[h.stream];

    // Step 13: ACK_VALID range and SACK check
    if ((h.flags & Flag::ACK_VALID) != 0) {
        if (!ch.isAckValid(h.ack, h.sack))
            return recordAccept(AcceptResult::E_ACK, counters);
    }

    // Step 14: reliable sequence window check (duplicates < recv_next are allowed so caller can re-ACK)
    if ((h.flags & Flag::RELIABLE) != 0) {
        if (ch.classifyReceiveSeq(h.seq) == ReceiveSeqStatus::OutOfWindow)
            return recordAccept(AcceptResult::E_SEQ_WINDOW, counters);
    }

    if (out_link != nullptr)
        *out_link = link;
    return AcceptResult::Ok;
}

} // namespace Protocol
