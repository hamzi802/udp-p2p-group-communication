#include "handshake.h"

#include <algorithm>
#include "protocol.h"

namespace Protocol {

HandshakeManager::HandshakeManager(SessionTable& sessions)
    : sessions_(sessions)
{
}

Packet HandshakeManager::buildJoin(const EndpointAddr& target,
                                   uint64_t now_ms,
                                   const std::vector<uint8_t>& extra_payload)
{
    auto it = outbound_.find(target);
    if (it == outbound_.end()) {
        OutboundJoin entry;
        entry.local_session = generateNonZeroSession();
        entry.created_at_ms = now_ms;
        it = outbound_.emplace(target, entry).first;
    }

    Packet join;
    join.header.type             = PacketType::JOIN;
    join.header.flags            = 0;
    join.header.stream           = 0;
    join.header.window           = 0;
    join.header.sender_id        = sessions_.localId();
    join.header.sender_session   = it->second.local_session;
    join.header.receiver_session = 0;
    join.header.seq              = 0;
    join.header.ack              = 0;
    join.header.sack             = 0;

    const size_t copy_len = std::min(extra_payload.size(), MAX_PAYLOAD);
    join.payload.assign(extra_payload.begin(),
                        extra_payload.begin() + static_cast<std::ptrdiff_t>(copy_len));
    if (join.payload.size() < JOIN_MIN_PAYLOAD)
        join.payload.resize(JOIN_MIN_PAYLOAD, 0);

    join.header.payload_len = static_cast<uint16_t>(join.payload.size());
    return join;
}

void HandshakeManager::clearOutboundJoin(const EndpointAddr& target)
{
    outbound_.erase(target);
}

void HandshakeManager::expirePending(uint64_t now_ms)
{
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (now_ms >= it->second.created_at_ms &&
            (now_ms - it->second.created_at_ms) >= PENDING_TTL_MS) {
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t HandshakeManager::countPendingForIp(uint32_t ip_be) const
{
    size_t count = 0;
    for (const auto& kv : pending_) {
        if (kv.first.addr.ip_be == ip_be)
            ++count;
    }
    return count;
}

HandshakeAction HandshakeManager::handlePacket(const ParsedDatagram& dgram,
                                               const EndpointAddr& src_addr,
                                               uint64_t now_ms,
                                               Packet& out_packet,
                                               HandshakeEvents& events,
                                               ValidationCounters* counters)
{
    events = HandshakeEvents{};

    switch (dgram.header.type) {
        case PacketType::JOIN:
            return handleJoin(dgram, src_addr, now_ms, out_packet);
        case PacketType::WELCOME:
            return handleWelcome(dgram, src_addr, now_ms, out_packet, events, counters);
        case PacketType::HELLO:
            return handleHello(dgram, src_addr, now_ms, out_packet, events, counters);
        default:
            return HandshakeAction::None;
    }
}

HandshakeAction HandshakeManager::handleJoin(const ParsedDatagram& dgram,
                                             const EndpointAddr& src_addr,
                                             uint64_t now_ms,
                                             Packet& out_welcome)
{
    expirePending(now_ms);

    const PendingKey key{src_addr, dgram.header.sender_session};
    auto it = pending_.find(key);

    if (it == pending_.end()) {
        // Enforce pending table caps (protocol.md section 2 & 8).
        if (pending_.size() >= PENDING_MAX)
            return HandshakeAction::None;
        if (countPendingForIp(src_addr.ip_be) >= PENDING_PER_SRC)
            return HandshakeAction::None;

        PendingEntry entry;
        entry.key               = key;
        entry.peer_id           = dgram.header.sender_id;
        entry.responder_session = generateNonZeroSession();
        entry.cookie            = generateCookie();
        entry.created_at_ms     = now_ms;

        it = pending_.emplace(key, entry).first;
    }

    const PendingEntry& entry = it->second;

    // Anti-amplification: WELCOME datagram MUST NOT exceed the triggering JOIN datagram.
    // JOIN is >= 48 + 64 = 112 bytes; WELCOME with 8-byte cookie is 48 + 8 = 56 bytes.
    if (COOKIE_SIZE > dgram.payload_size)
        return HandshakeAction::None;

    out_welcome = Packet{};
    out_welcome.header.type             = PacketType::WELCOME;
    out_welcome.header.flags            = 0;
    out_welcome.header.stream           = 0;
    out_welcome.header.window           = 0;
    out_welcome.header.sender_id        = sessions_.localId();
    out_welcome.header.sender_session   = entry.responder_session;
    out_welcome.header.receiver_session = dgram.header.sender_session;
    out_welcome.header.seq              = 0;
    out_welcome.header.ack              = 0;
    out_welcome.header.sack             = 0;
    out_welcome.payload.assign(entry.cookie.begin(), entry.cookie.end());
    out_welcome.header.payload_len      = static_cast<uint16_t>(out_welcome.payload.size());
    return HandshakeAction::SendWelcome;
}

HandshakeAction HandshakeManager::handleWelcome(const ParsedDatagram& dgram,
                                                const EndpointAddr& src_addr,
                                                uint64_t now_ms,
                                                Packet& out_hello,
                                                HandshakeEvents& events,
                                                ValidationCounters* counters)
{
    const auto out_it = outbound_.find(src_addr);
    if (out_it == outbound_.end()) {
        if (counters != nullptr) ++counters->unknown_peer;
        return HandshakeAction::None;
    }

    // Nonce echo check: receiver_session MUST equal our JOIN sender_session Sj.
    if (dgram.header.receiver_session != out_it->second.local_session) {
        if (counters != nullptr) ++counters->session;
        return HandshakeAction::None;
    }

    if (dgram.payload_size < COOKIE_SIZE) {
        if (counters != nullptr) ++counters->fields;
        return HandshakeAction::None;
    }

    // Collision / restart guard.
    if (!sessions_.canReplaceLink(dgram.header.sender_id, src_addr)) {
        if (counters != nullptr) ++counters->address;
        return HandshakeAction::None;
    }

    const uint64_t local_session  = out_it->second.local_session;
    const uint64_t remote_session = dgram.header.sender_session;
    outbound_.erase(out_it);

    bool replaced_old = false;
    PeerLink& link = sessions_.installLink(dgram.header.sender_id,
                                           src_addr,
                                           local_session,
                                           remote_session,
                                           now_ms,
                                           &replaced_old);

    // First reliable packet on stream 0 is HELLO (seq = 1). Enqueue + transmit it
    // into channel 0's in-flight window so lost HELLO/ACK is retried automatically.
    std::vector<uint8_t> cookie_payload(dgram.payload, dgram.payload + COOKIE_SIZE);
    link.channels[0].enqueueSend(PacketType::HELLO, cookie_payload);
    const InFlightPacket* sent_hello = link.channels[0].popNextToTransmit(now_ms);
    const uint32_t hello_seq = (sent_hello != nullptr) ? sent_hello->seq : 1u;

    out_hello = Packet{};
    out_hello.header.type             = PacketType::HELLO;
    out_hello.header.flags            = Flag::RELIABLE;
    out_hello.header.stream           = 0;
    out_hello.header.window           = 0;
    out_hello.header.sender_id        = sessions_.localId();
    out_hello.header.sender_session   = local_session;
    out_hello.header.receiver_session = remote_session;
    out_hello.header.seq              = hello_seq;
    out_hello.header.ack              = 0;
    out_hello.header.sack             = 0;
    out_hello.payload                 = std::move(cookie_payload);
    out_hello.header.payload_len      = static_cast<uint16_t>(out_hello.payload.size());

    events.established       = true;
    events.replaced_old_link = replaced_old;
    events.peer_id           = dgram.header.sender_id;
    return HandshakeAction::SendHello;
}

HandshakeAction HandshakeManager::handleHello(const ParsedDatagram& dgram,
                                              const EndpointAddr& src_addr,
                                              uint64_t now_ms,
                                              Packet& out_ack,
                                              HandshakeEvents& events,
                                              ValidationCounters* counters)
{
    expirePending(now_ms);

    const PendingKey key{src_addr, dgram.header.sender_session};
    const auto it = pending_.find(key);

    if (it == pending_.end()) {
        // Could be a retransmitted HELLO for a link we already established when our ACK was lost.
        PeerLink* existing = nullptr;
        const AcceptResult acc =
            sessions_.acceptPacket(dgram, src_addr, now_ms, counters, &existing);
        if (acc == AcceptResult::Ok && existing != nullptr &&
            existing->channels[0].classifyReceiveSeq(dgram.header.seq) ==
                ReceiveSeqStatus::Duplicate) {
            out_ack = Packet{};
            out_ack.header.type             = PacketType::ACK;
            out_ack.header.flags            = Flag::ACK_VALID;
            out_ack.header.stream           = 0;
            out_ack.header.window           = WINDOW_MAX;
            out_ack.header.sender_id        = sessions_.localId();
            out_ack.header.sender_session   = existing->local_session;
            out_ack.header.receiver_session = existing->remote_session;
            out_ack.header.seq              = 0;
            out_ack.header.ack              = existing->channels[0].recv_next;
            out_ack.header.sack             = 0;
            out_ack.header.payload_len      = 0;
            return HandshakeAction::SendAck;
        }
        return HandshakeAction::None;
    }

    const PendingEntry& entry = it->second;

    // Verify peer_id, responder session, seq == 1, stream == 0, and cookie echo.
    if (dgram.header.sender_id != entry.peer_id ||
        dgram.header.receiver_session != entry.responder_session) {
        if (counters != nullptr) ++counters->session;
        return HandshakeAction::None;
    }

    if (dgram.header.stream != 0 || dgram.header.seq != 1 || dgram.payload_size < COOKIE_SIZE) {
        if (counters != nullptr) ++counters->fields;
        return HandshakeAction::None;
    }

    uint8_t diff = 0;
    for (size_t i = 0; i < COOKIE_SIZE; ++i)
        diff |= static_cast<uint8_t>(dgram.payload[i] ^ entry.cookie[i]);
    if (diff != 0) {
        if (counters != nullptr) ++counters->session;
        return HandshakeAction::None;
    }

    // Collision / restart guard (protocol.md section 8).
    if (!sessions_.canReplaceLink(entry.peer_id, src_addr)) {
        if (counters != nullptr) ++counters->address;
        return HandshakeAction::None;
    }

    const uint32_t peer_id           = entry.peer_id;
    const uint64_t responder_session = entry.responder_session;
    const uint64_t client_session    = entry.key.client_session;
    pending_.erase(it);

    bool replaced_old = false;
    PeerLink& link = sessions_.installLink(peer_id,
                                           src_addr,
                                           responder_session,
                                           client_session,
                                           now_ms,
                                           &replaced_old);

    // HELLO was seq = 1 on stream 0; next expected seq on stream 0 is 2.
    link.channels[0].recv_next = 2;

    out_ack = Packet{};
    out_ack.header.type             = PacketType::ACK;
    out_ack.header.flags            = Flag::ACK_VALID;
    out_ack.header.stream           = 0;
    out_ack.header.window           = WINDOW_MAX;
    out_ack.header.sender_id        = sessions_.localId();
    out_ack.header.sender_session   = link.local_session;
    out_ack.header.receiver_session = link.remote_session;
    out_ack.header.seq              = 0;
    out_ack.header.ack              = link.channels[0].recv_next;
    out_ack.header.sack             = 0;
    out_ack.header.payload_len      = 0;

    events.established       = true;
    events.replaced_old_link = replaced_old;
    events.peer_id           = peer_id;
    return HandshakeAction::SendAck;
}

} // namespace Protocol
