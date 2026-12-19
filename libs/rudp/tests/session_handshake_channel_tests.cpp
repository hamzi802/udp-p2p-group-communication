#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "channel.h"
#include "handshake.h"
#include "packet.h"
#include "protocol.h"
#include "session.h"
#include "validation.h"

namespace {

int g_failures = 0;

void fail(const char* file, int line, const std::string& msg)
{
    ++g_failures;
    std::cerr << file << ':' << line << ": FAIL: " << msg << '\n';
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fail(__FILE__, __LINE__, std::string("condition failed: ") + #cond); \
        }                                                                        \
    } while (false)

#define CHECK_EQ(a, b)                                                 \
    do {                                                               \
        const auto& va = (a);                                          \
        const auto& vb = (b);                                          \
        if (!(va == vb)) {                                             \
            std::ostringstream oss;                                    \
            oss << #a << " == " << #b;                                 \
            fail(__FILE__, __LINE__, oss.str());                       \
        }                                                              \
    } while (false)

Protocol::EndpointAddr makeAddr(const std::string& ip, uint16_t port)
{
    Protocol::EndpointAddr addr;
    CHECK(Protocol::EndpointAddr::fromIPv4Port(ip, port, addr));
    return addr;
}

std::vector<uint8_t> encodeWire(const Protocol::Packet& pkt)
{
    uint8_t buf[Protocol::MAX_DATAGRAM]{};
    size_t len = 0;
    CHECK(Protocol::encodePacket(pkt, buf, sizeof(buf), len) == Protocol::EncodeResult::Ok);
    return std::vector<uint8_t>(buf, buf + len);
}

Protocol::ParsedDatagram parseWire(const std::vector<uint8_t>& wire,
                                    Protocol::ValidationCounters* counters = nullptr)
{
    Protocol::ParsedDatagram dgram;
    CHECK(Protocol::parseHeader(wire.data(), wire.size(), dgram, counters) ==
          Protocol::ParseResult::Ok);
    return dgram;
}

// ---- Stage 6 tests: ChannelState & serial arithmetic --------------------------------------

void testChannelIndependenceAndWraparound()
{
    // Independent stream 0 and stream 1 state.
    Protocol::PeerLink link;
    CHECK_EQ(link.channels[0].send_una, 1u);
    CHECK_EQ(link.channels[0].send_next, 1u);
    CHECK_EQ(link.channels[0].recv_next, 1u);
    CHECK_EQ(link.channels[1].send_una, 1u);
    CHECK_EQ(link.channels[1].send_next, 1u);
    CHECK_EQ(link.channels[1].recv_next, 1u);

    CHECK_EQ(link.channels[0].allocateSendSeq(), 1u);
    CHECK_EQ(link.channels[0].allocateSendSeq(), 2u);
    CHECK_EQ(link.channels[0].send_next, 3u);
    // Stream 1 unaffected.
    CHECK_EQ(link.channels[1].send_next, 1u);
    CHECK_EQ(link.channels[1].recv_next, 1u);

    link.channels[1].recv_next = 10;
    CHECK_EQ(link.channels[0].recv_next, 1u);

    // Serial arithmetic near UINT32_MAX wraparound.
    CHECK(Protocol::seqBefore(0xFFFFFFFFu, 0u));
    CHECK(Protocol::seqBefore(0xFFFFFFFEu, 1u));
    CHECK(Protocol::seqAfter(1u, 0xFFFFFFFEu));
    CHECK(!Protocol::seqBefore(1u, 0xFFFFFFFEu));

    Protocol::ChannelState wrap;
    wrap.send_una = 0xFFFFFFFEu;
    wrap.send_next = 0xFFFFFFFEu;
    CHECK_EQ(wrap.allocateSendSeq(), 0xFFFFFFFEu);
    CHECK_EQ(wrap.allocateSendSeq(), 0xFFFFFFFFu);
    CHECK_EQ(wrap.allocateSendSeq(), 1u); // skips 0
    CHECK_EQ(wrap.send_next, 2u);

    // ACK/SACK validation across wraparound.
    CHECK(wrap.isAckValid(0xFFFFFFFFu, 0x2u)); // SACK bit 1 => 0xFFFFFFFF + 2 = 1 (< send_next=2)
    CHECK(wrap.isAckValid(1u, 0u));
    CHECK(!wrap.isAckValid(2u, 0x1u));         // SACK bit 0 => 3 (not sent yet)
    CHECK(!wrap.isAckValid(3u, 0u));           // ack > send_next
    CHECK(!wrap.isAckValid(0xFFFFFFFDu, 0u));  // ack < send_una

    // Receive window across wraparound.
    wrap.recv_next = 0xFFFFFFFEu;
    CHECK(wrap.classifyReceiveSeq(0xFFFFFFFDu) == Protocol::ReceiveSeqStatus::Duplicate);
    CHECK(wrap.classifyReceiveSeq(0xFFFFFFFEu) == Protocol::ReceiveSeqStatus::InWindow);
    CHECK(wrap.classifyReceiveSeq(0xFFFFFFFFu) == Protocol::ReceiveSeqStatus::InWindow);
    CHECK(wrap.classifyReceiveSeq(1u) == Protocol::ReceiveSeqStatus::InWindow);
    CHECK(wrap.classifyReceiveSeq(0xFFFFFFFEu + Protocol::WINDOW_MAX - 1u) ==
          Protocol::ReceiveSeqStatus::InWindow);
    CHECK(wrap.classifyReceiveSeq(0xFFFFFFFEu + Protocol::WINDOW_MAX) ==
          Protocol::ReceiveSeqStatus::OutOfWindow);
}

// ---- Stage 4 tests: Identity, sessions & stateful validation ------------------------------

void testIdentityAndStatefulValidation()
{
    const uint32_t id1 = Protocol::generateNonZeroId();
    const uint64_t s1 = Protocol::generateNonZeroSession();
    const uint64_t s2 = Protocol::generateNonZeroSession();
    CHECK(id1 != 0);
    CHECK(s1 != 0);
    CHECK(s2 != 0);
    CHECK(s1 != s2);

    Protocol::SessionTable table(0x11111111u);
    CHECK_EQ(table.localId(), 0x11111111u);

    const auto peer_addr = makeAddr("127.0.0.1", 5001);
    const auto wrong_port = makeAddr("127.0.0.1", 5002);
    const auto wrong_ip = makeAddr("127.0.0.2", 5001);

    auto& link = table.installLink(0x22222222u, peer_addr, 0xAAAABBBBCCCCDDDDULL,
                                   0x1111222233334444ULL, 100);
    link.channels[0].send_una = 5;
    link.channels[0].send_next = 8; // sent 5, 6, 7
    link.channels[0].recv_next = 10;

    auto makeIncomingChat = [&](uint32_t sender_id, uint64_t ss, uint64_t rs,
                                uint32_t seq, uint32_t ack = 0, uint32_t sack = 0,
                                uint8_t flags = Protocol::Flag::RELIABLE) {
        Protocol::Packet p;
        p.header.type = Protocol::PacketType::CHAT;
        p.header.flags = flags;
        p.header.stream = 0;
        p.header.window = (flags & Protocol::Flag::ACK_VALID) ? 16 : 0;
        p.header.sender_id = sender_id;
        p.header.sender_session = ss;
        p.header.receiver_session = rs;
        p.header.seq = seq;
        p.header.ack = ack;
        p.header.sack = sack;
        p.payload = {'o', 'k'};
        return encodeWire(p);
    };

    Protocol::ValidationCounters counters;
    Protocol::PeerLink* out_link = nullptr;

    // Step 10: E_UNKNOWN_PEER
    {
        auto wire = makeIncomingChat(0x99999999u, 0x1111222233334444ULL,
                                     0xAAAABBBBCCCCDDDDULL, 10);
        auto dgram = parseWire(wire, &counters);
        CHECK(table.acceptPacket(dgram, peer_addr, 150, &counters, &out_link) ==
              Protocol::AcceptResult::E_UNKNOWN_PEER);
    }

    // Step 11: E_ADDRESS (wrong port and wrong IP)
    {
        auto wire = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                     0xAAAABBBBCCCCDDDDULL, 10);
        auto dgram = parseWire(wire, &counters);
        CHECK(table.acceptPacket(dgram, wrong_port, 150, &counters, &out_link) ==
              Protocol::AcceptResult::E_ADDRESS);
        CHECK(table.acceptPacket(dgram, wrong_ip, 150, &counters, &out_link) ==
              Protocol::AcceptResult::E_ADDRESS);
    }

    // Step 12: E_SESSION (stale receiver_session and stale sender_session)
    {
        auto wire1 = makeIncomingChat(0x22222222u, 0x1111222233334444ULL, 0xDEADBEEFULL, 10);
        auto wire2 = makeIncomingChat(0x22222222u, 0xDEADBEEFULL, 0xAAAABBBBCCCCDDDDULL, 10);
        CHECK(table.acceptPacket(parseWire(wire1), peer_addr, 150, &counters) ==
              Protocol::AcceptResult::E_SESSION);
        CHECK(table.acceptPacket(parseWire(wire2), peer_addr, 150, &counters) ==
              Protocol::AcceptResult::E_SESSION);
        CHECK_EQ(link.last_heard_ms, uint64_t{100}); // step 12 failed => not refreshed
    }

    // Step 13: E_ACK (ack < send_una, ack > send_next, unsent SACK bit)
    {
        const uint8_t f = Protocol::Flag::RELIABLE | Protocol::Flag::ACK_VALID;
        auto bad_low = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                        0xAAAABBBBCCCCDDDDULL, 10, 4, 0, f);
        auto bad_high = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                         0xAAAABBBBCCCCDDDDULL, 10, 9, 0, f);
        // ack=6, sack bit 1 => seq 8, which has not been sent (send_next=8)
        auto bad_sack = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                         0xAAAABBBBCCCCDDDDULL, 10, 6, 0x2u, f);
        CHECK(table.acceptPacket(parseWire(bad_low), peer_addr, 200, &counters) ==
              Protocol::AcceptResult::E_ACK);
        CHECK(table.acceptPacket(parseWire(bad_high), peer_addr, 201, &counters) ==
              Protocol::AcceptResult::E_ACK);
        CHECK(table.acceptPacket(parseWire(bad_sack), peer_addr, 202, &counters) ==
              Protocol::AcceptResult::E_ACK);
        CHECK_EQ(link.last_heard_ms, uint64_t{202}); // step 12 passed => refreshed
    }

    // Step 14: E_SEQ_WINDOW (seq >= recv_next + 32)
    {
        auto too_far = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                        0xAAAABBBBCCCCDDDDULL, 10 + Protocol::WINDOW_MAX);
        CHECK(table.acceptPacket(parseWire(too_far), peer_addr, 250, &counters) ==
              Protocol::AcceptResult::E_SEQ_WINDOW);
    }

    // Valid packet (including duplicate seq < recv_next and valid piggybacked ACK/SACK)
    {
        const uint8_t f = Protocol::Flag::RELIABLE | Protocol::Flag::ACK_VALID;
        // ack=6, sack bit 0 => seq 7 (< send_next=8)
        auto valid = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                      0xAAAABBBBCCCCDDDDULL, 9, 6, 0x1u, f);
        CHECK(table.acceptPacket(parseWire(valid), peer_addr, 300, &counters, &out_link) ==
              Protocol::AcceptResult::Ok);
        CHECK(out_link == &link);
        CHECK_EQ(link.last_heard_ms, uint64_t{300});
    }

    CHECK_EQ(counters.unknown_peer, uint64_t{1});
    CHECK_EQ(counters.address, uint64_t{2});
    CHECK_EQ(counters.session, uint64_t{2});
    CHECK_EQ(counters.ack, uint64_t{3});
    CHECK_EQ(counters.seq_window, uint64_t{1});

    // Collision guard and failure semantics.
    CHECK(table.canReplaceLink(0x22222222u, peer_addr));   // same address allowed
    CHECK(!table.canReplaceLink(0x22222222u, wrong_port)); // live link at other addr blocked

    CHECK(table.markLinkFailed(0x22222222u, Protocol::LinkFailReason::RETRIES_EXHAUSTED));
    CHECK(!table.markLinkFailed(0x22222222u, Protocol::LinkFailReason::RETRIES_EXHAUSTED)); // once

    // Packets from a failed link must be rejected.
    {
        auto stale = makeIncomingChat(0x22222222u, 0x1111222233334444ULL,
                                      0xAAAABBBBCCCCDDDDULL, 10);
        CHECK(table.acceptPacket(parseWire(stale), peer_addr, 400, &counters) ==
              Protocol::AcceptResult::E_SESSION);
    }
    // Dead link can now be replaced from a new address.
    CHECK(table.canReplaceLink(0x22222222u, wrong_port));
}

// ---- Stage 5 tests: Handshake (JOIN / WELCOME / HELLO) ------------------------------------

void testHandshakeSuccessAndIdempotency()
{
    Protocol::SessionTable j_sessions(0x10000001u);
    Protocol::SessionTable a_sessions(0x20000002u);
    Protocol::HandshakeManager j_hs(j_sessions);
    Protocol::HandshakeManager a_hs(a_sessions);

    const auto j_addr = makeAddr("127.0.0.1", 5001);
    const auto a_addr = makeAddr("127.0.0.1", 5002);

    // 1. J builds JOIN (and retrying JOIN reuses the exact same Sj).
    const auto join1 = j_hs.buildJoin(a_addr, 1000);
    const auto join2 = j_hs.buildJoin(a_addr, 1100);
    CHECK_EQ(join1.header.receiver_session, uint64_t{0});
    CHECK(join1.header.sender_session != 0);
    CHECK_EQ(join1.header.sender_session, join2.header.sender_session);
    CHECK(join1.payload.size() >= Protocol::JOIN_MIN_PAYLOAD);

    const auto join_wire = encodeWire(join1);
    const auto join_dgram = parseWire(join_wire);

    // 2. A handles JOIN twice -> idempotent WELCOME (same Sa and cookie), anti-amplification.
    Protocol::Packet welcome1, welcome2;
    Protocol::HandshakeEvents ev_a;
    CHECK(a_hs.handlePacket(join_dgram, j_addr, 1010, welcome1, ev_a) ==
          Protocol::HandshakeAction::SendWelcome);
    CHECK(a_hs.handlePacket(join_dgram, j_addr, 1110, welcome2, ev_a) ==
          Protocol::HandshakeAction::SendWelcome);
    CHECK(!ev_a.established);
    CHECK_EQ(a_hs.pendingCount(), size_t{1});

    const auto welcome_wire1 = encodeWire(welcome1);
    const auto welcome_wire2 = encodeWire(welcome2);
    CHECK_EQ(welcome_wire1, welcome_wire2);
    CHECK(welcome_wire1.size() <= join_wire.size()); // anti-amplification rule
    CHECK_EQ(welcome1.header.receiver_session, join1.header.sender_session);

    // 3. J receives WELCOME -> establishes link to A and builds reliable HELLO (seq=1, stream=0).
    Protocol::Packet hello;
    Protocol::HandshakeEvents ev_j;
    CHECK(j_hs.handlePacket(parseWire(welcome_wire1), a_addr, 1020, hello, ev_j) ==
          Protocol::HandshakeAction::SendHello);
    CHECK(ev_j.established);
    CHECK(!ev_j.replaced_old_link);
    CHECK_EQ(ev_j.peer_id, a_sessions.localId());
    CHECK_EQ(hello.header.type, Protocol::PacketType::HELLO);
    CHECK_EQ(hello.header.flags, Protocol::Flag::RELIABLE);
    CHECK_EQ(hello.header.stream, static_cast<uint8_t>(0));
    CHECK_EQ(hello.header.seq, 1u);

    // 4. A receives HELLO -> establishes link to J and emits ACK(ack=2).
    const auto hello_wire = encodeWire(hello);
    Protocol::Packet hello_ack;
    CHECK(a_hs.handlePacket(parseWire(hello_wire), j_addr, 1030, hello_ack, ev_a) ==
          Protocol::HandshakeAction::SendAck);
    CHECK(ev_a.established);
    CHECK(!ev_a.replaced_old_link);
    CHECK_EQ(ev_a.peer_id, j_sessions.localId());
    CHECK_EQ(a_hs.pendingCount(), size_t{0});
    CHECK_EQ(hello_ack.header.type, Protocol::PacketType::ACK);
    CHECK_EQ(hello_ack.header.ack, 2u);

    // Both endpoints share mirrored session IDs and correct stream-0 sequence state.
    const auto* link_on_j = j_sessions.findLink(a_sessions.localId());
    const auto* link_on_a = a_sessions.findLink(j_sessions.localId());
    CHECK(link_on_j != nullptr && link_on_a != nullptr);
    CHECK_EQ(link_on_j->local_session, link_on_a->remote_session);
    CHECK_EQ(link_on_j->remote_session, link_on_a->local_session);
    CHECK_EQ(link_on_j->channels[0].send_next, 2u);
    CHECK_EQ(link_on_a->channels[0].recv_next, 2u);

    // J validates A's ACK for HELLO.
    const auto ack_wire = encodeWire(hello_ack);
    CHECK(j_sessions.acceptPacket(parseWire(ack_wire), a_addr, 1040) ==
          Protocol::AcceptResult::Ok);

    // Retransmitted HELLO (lost ACK) re-ACKs without firing established again.
    Protocol::Packet hello_ack2;
    CHECK(a_hs.handlePacket(parseWire(hello_wire), j_addr, 1050, hello_ack2, ev_a) ==
          Protocol::HandshakeAction::SendAck);
    CHECK(!ev_a.established);
    CHECK_EQ(hello_ack2.header.ack, 2u);
}

void testHandshakeSecurityCapsAndRestart()
{
    Protocol::SessionTable j_sessions(0x30000001u);
    Protocol::SessionTable a_sessions(0x40000002u);
    Protocol::HandshakeManager j_hs(j_sessions);
    Protocol::HandshakeManager a_hs(a_sessions);

    const auto j_addr = makeAddr("10.0.0.10", 5001);
    const auto a_addr = makeAddr("10.0.0.20", 5002);

    // Wrong receiver_session on WELCOME is ignored.
    const auto join = j_hs.buildJoin(a_addr, 100);
    Protocol::Packet welcome;
    Protocol::HandshakeEvents ev;
    CHECK(a_hs.handlePacket(parseWire(encodeWire(join)), j_addr, 105, welcome, ev) ==
          Protocol::HandshakeAction::SendWelcome);

    auto bad_welcome = welcome;
    bad_welcome.header.receiver_session ^= 0x1ULL;
    Protocol::Packet out;
    CHECK(j_hs.handlePacket(parseWire(encodeWire(bad_welcome)), a_addr, 110, out, ev) ==
          Protocol::HandshakeAction::None);
    CHECK(!ev.established);
    CHECK(j_sessions.findLink(a_sessions.localId()) == nullptr);

    // Valid WELCOME -> HELLO, then corrupt HELLO cookie -> rejected without establishing link.
    CHECK(j_hs.handlePacket(parseWire(encodeWire(welcome)), a_addr, 115, out, ev) ==
          Protocol::HandshakeAction::SendHello);
    auto bad_hello = out;
    bad_hello.payload[0] ^= 0xFF;
    Protocol::Packet ack;
    CHECK(a_hs.handlePacket(parseWire(encodeWire(bad_hello)), j_addr, 120, ack, ev) ==
          Protocol::HandshakeAction::None);
    CHECK(!ev.established);
    CHECK(a_sessions.findLink(j_sessions.localId()) == nullptr);

    // Expired pending entry (>= PENDING_TTL_MS = 5000 ms) cannot complete HELLO.
    CHECK(a_hs.handlePacket(parseWire(encodeWire(out)), j_addr,
                            105 + Protocol::PENDING_TTL_MS, ack, ev) ==
          Protocol::HandshakeAction::None);
    CHECK(!ev.established);
    CHECK_EQ(a_hs.pendingCount(), size_t{0});

    // Pending per-source limit (PENDING_PER_SRC = 4) and global limit (PENDING_MAX = 32).
    for (int i = 0; i < 5; ++i) {
        Protocol::Packet j = join;
        j.header.sender_session = 1000u + static_cast<uint64_t>(i);
        const auto act = a_hs.handlePacket(parseWire(encodeWire(j)), j_addr, 6000, welcome, ev);
        if (i < 4) {
            CHECK(act == Protocol::HandshakeAction::SendWelcome);
        } else {
            CHECK(act == Protocol::HandshakeAction::None);
        }
    }
    CHECK_EQ(a_hs.pendingCount(), size_t{4});

    // Fill up to PENDING_MAX = 32 across other source IPs; 33rd is dropped.
    for (int ip_idx = 1; ip_idx <= 8; ++ip_idx) {
        const auto src = makeAddr("10.0.1." + std::to_string(ip_idx), 5001);
        for (int s = 0; s < 4; ++s) {
            Protocol::Packet j = join;
            j.header.sender_session = static_cast<uint64_t>(ip_idx * 100 + s + 1);
            const auto act = a_hs.handlePacket(parseWire(encodeWire(j)), src, 6010, welcome, ev);
            if (a_hs.pendingCount() <= Protocol::PENDING_MAX && !(ip_idx == 8 && s >= 0)) {
                CHECK(act == Protocol::HandshakeAction::SendWelcome);
            }
            if (ip_idx == 8) {
                CHECK(act == Protocol::HandshakeAction::None);
            }
        }
    }
    CHECK_EQ(a_hs.pendingCount(), Protocol::PENDING_MAX);

    // Expire all entries and verify fresh handshake + collision/restart guard.
    a_hs.expirePending(6010 + Protocol::PENDING_TTL_MS);
    CHECK_EQ(a_hs.pendingCount(), size_t{0});

    // Establish J <-> A cleanly.
    j_hs.clearOutboundJoin(a_addr);
    const auto j_fresh = j_hs.buildJoin(a_addr, 20000);
    CHECK(a_hs.handlePacket(parseWire(encodeWire(j_fresh)), j_addr, 20005, welcome, ev) ==
          Protocol::HandshakeAction::SendWelcome);
    CHECK(j_hs.handlePacket(parseWire(encodeWire(welcome)), a_addr, 20010, out, ev) ==
          Protocol::HandshakeAction::SendHello);
    CHECK(a_hs.handlePacket(parseWire(encodeWire(out)), j_addr, 20015, ack, ev) ==
          Protocol::HandshakeAction::SendAck);
    CHECK(ev.established && !ev.replaced_old_link);

    const uint64_t old_a_session = a_sessions.findLink(j_sessions.localId())->local_session;

    // Hijack attempt with J's peer_id from a different address must be blocked while Alive.
    const auto spoof_addr = makeAddr("10.0.0.99", 5555);
    Protocol::Packet spoof_join = j_fresh;
    spoof_join.header.sender_session = 999999ULL;
    Protocol::Packet spoof_welcome;
    CHECK(a_hs.handlePacket(parseWire(encodeWire(spoof_join)), spoof_addr, 20020,
                            spoof_welcome, ev) == Protocol::HandshakeAction::SendWelcome);
    Protocol::Packet spoof_hello;
    spoof_hello.header.type = Protocol::PacketType::HELLO;
    spoof_hello.header.flags = Protocol::Flag::RELIABLE;
    spoof_hello.header.stream = 0;
    spoof_hello.header.sender_id = j_sessions.localId();
    spoof_hello.header.sender_session = spoof_join.header.sender_session;
    spoof_hello.header.receiver_session = spoof_welcome.header.sender_session;
    spoof_hello.header.seq = 1;
    spoof_hello.payload = spoof_welcome.payload;
    CHECK(a_hs.handlePacket(parseWire(encodeWire(spoof_hello)), spoof_addr, 20025,
                            ack, ev) == Protocol::HandshakeAction::None);
    CHECK_EQ(a_sessions.findLink(j_sessions.localId())->local_session, old_a_session);

    // Legitimate restart from the SAME address replaces the old link.
    j_hs.clearOutboundJoin(a_addr);
    const auto j_restart = j_hs.buildJoin(a_addr, 21000);
    CHECK(a_hs.handlePacket(parseWire(encodeWire(j_restart)), j_addr, 21005, welcome, ev) ==
          Protocol::HandshakeAction::SendWelcome);
    CHECK(j_hs.handlePacket(parseWire(encodeWire(welcome)), a_addr, 21010, out, ev) ==
          Protocol::HandshakeAction::SendHello);
    CHECK(a_hs.handlePacket(parseWire(encodeWire(out)), j_addr, 21015, ack, ev) ==
          Protocol::HandshakeAction::SendAck);
    CHECK(ev.established && ev.replaced_old_link);
    CHECK(a_sessions.findLink(j_sessions.localId())->local_session != old_a_session);
}

} // namespace

int main()
{
    testChannelIndependenceAndWraparound();
    testIdentityAndStatefulValidation();
    testHandshakeSuccessAndIdempotency();
    testHandshakeSecurityCapsAndRestart();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All RUDP Stage 4, 5, and 6 tests passed.\n";
    return 0;
}
