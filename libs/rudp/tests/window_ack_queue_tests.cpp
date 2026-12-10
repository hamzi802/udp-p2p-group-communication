#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "channel.h"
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

std::vector<uint8_t> bytesOf(const std::string& s)
{
    return std::vector<uint8_t>(s.begin(), s.end());
}

std::string strOf(const std::vector<uint8_t>& v)
{
    return std::string(v.begin(), v.end());
}

std::vector<uint8_t> encodeWire(const Protocol::Packet& pkt)
{
    uint8_t buf[Protocol::MAX_DATAGRAM]{};
    size_t len = 0;
    CHECK(Protocol::encodePacket(pkt, buf, sizeof(buf), len) == Protocol::EncodeResult::Ok);
    return std::vector<uint8_t>(buf, buf + len);
}

Protocol::ParsedDatagram parseWire(const std::vector<uint8_t>& wire)
{
    Protocol::ParsedDatagram dgram;
    CHECK(Protocol::parseHeader(wire.data(), wire.size(), dgram) == Protocol::ParseResult::Ok);
    return dgram;
}

// ---- Stage 7: Receive window & ordered delivery -------------------------------------------

void testReceiveWindowAndOrderedDelivery()
{
    Protocol::ChannelState ch;
    std::vector<Protocol::ReceivedMessage> delivered;

    auto recv = [&](uint32_t seq, const std::string& msg) {
        const auto payload = bytesOf(msg);
        return ch.onReliableReceive(seq, Protocol::PacketType::CHAT,
                                    payload.data(), payload.size(), delivered);
    };

    // 1. In-order packet delivers immediately.
    CHECK(recv(1, "m1") == Protocol::ReceivePacketResult::Accepted);
    CHECK_EQ(delivered.size(), size_t{1});
    CHECK_EQ(strOf(delivered[0].payload), std::string("m1"));
    CHECK_EQ(ch.recv_next, 2u);

    // 2. Out-of-order packets (3, 5, 4) are buffered while 2 is missing.
    CHECK(recv(3, "m3") == Protocol::ReceivePacketResult::Accepted);
    CHECK(recv(5, "m5") == Protocol::ReceivePacketResult::Accepted);
    CHECK(recv(4, "m4") == Protocol::ReceivePacketResult::Accepted);
    CHECK_EQ(delivered.size(), size_t{1});
    CHECK_EQ(ch.bufferedOutOfOrderCount(), size_t{3});

    // Duplicate of buffered out-of-order slot (seq 4) and already-delivered (seq 1).
    CHECK(recv(4, "m4-dup") == Protocol::ReceivePacketResult::Duplicate);
    CHECK(recv(1, "m1-dup") == Protocol::ReceivePacketResult::Duplicate);
    CHECK_EQ(delivered.size(), size_t{1});
    CHECK_EQ(ch.bufferedOutOfOrderCount(), size_t{3});

    // 3. Outside receive window (>= recv_next + 32 = 34) is rejected.
    CHECK(recv(34, "too-far") == Protocol::ReceivePacketResult::OutOfWindow);
    CHECK_EQ(ch.bufferedOutOfOrderCount(), size_t{3});

    // 4. Arrival of missing seq 2 releases 2, 3, 4, 5 in exact order!
    CHECK(recv(2, "m2") == Protocol::ReceivePacketResult::Accepted);
    CHECK_EQ(delivered.size(), size_t{5});
    CHECK_EQ(strOf(delivered[1].payload), std::string("m2"));
    CHECK_EQ(strOf(delivered[2].payload), std::string("m3"));
    CHECK_EQ(strOf(delivered[3].payload), std::string("m4"));
    CHECK_EQ(strOf(delivered[4].payload), std::string("m5"));
    CHECK_EQ(ch.recv_next, 6u);
    CHECK_EQ(ch.bufferedOutOfOrderCount(), size_t{0});
}

void testStream1ReorderingDoesNotBlockStream0()
{
    Protocol::PeerLink link;
    link.peer_id = 0x22;
    link.local_session = 100;
    link.remote_session = 200;

    std::vector<Protocol::ReceivedMessage> delivered0;
    std::vector<Protocol::ReceivedMessage> delivered1;

    // Stream 1 receives seq 2 (seq 1 missing -> buffered, nothing delivered).
    const auto p1 = bytesOf("chunk2");
    CHECK(link.channels[1].onReliableReceive(2, Protocol::PacketType::CHUNK_DATA,
                                             p1.data(), p1.size(), delivered1) ==
          Protocol::ReceivePacketResult::Accepted);
    CHECK(delivered1.empty());

    // Stream 0 receives seq 1 -> delivered immediately, unaffected by stream 1.
    const auto p0 = bytesOf("chat1");
    CHECK(link.channels[0].onReliableReceive(1, Protocol::PacketType::CHAT,
                                             p0.data(), p0.size(), delivered0) ==
          Protocol::ReceivePacketResult::Accepted);
    CHECK_EQ(delivered0.size(), size_t{1});
    CHECK_EQ(strOf(delivered0[0].payload), std::string("chat1"));
}

// ---- Stage 8: ACK and SACK generation & sender processing ---------------------------------

void testAckAndSackGenerationAndProcessing()
{
    Protocol::ChannelState rx;
    std::vector<Protocol::ReceivedMessage> delivered;
    const auto dummy = bytesOf("x");

    // Initial ACK state: ack=1, sack=0, window=32.
    {
        const auto a = rx.buildAckFields();
        CHECK_EQ(a.ack, 1u);
        CHECK_EQ(a.sack, 0u);
        CHECK_EQ(a.window, Protocol::WINDOW_MAX);
    }

    // Receive seq 1 in order -> ack=2, sack=0, window=32.
    CHECK(rx.onReliableReceive(1, Protocol::PacketType::CHAT, dummy.data(), 1, delivered) ==
          Protocol::ReceivePacketResult::Accepted);
    {
        const auto a = rx.buildAckFields();
        CHECK_EQ(a.ack, 2u);
        CHECK_EQ(a.sack, 0u);
        CHECK_EQ(a.window, Protocol::WINDOW_MAX);
    }

    // Receive seq 3 and seq 5 (seq 2 missing) -> ack=2, sack bits 0 (3) and 2 (5) => 0x5, window=30.
    CHECK(rx.onReliableReceive(3, Protocol::PacketType::CHAT, dummy.data(), 1, delivered) ==
          Protocol::ReceivePacketResult::Accepted);
    CHECK(rx.onReliableReceive(5, Protocol::PacketType::CHAT, dummy.data(), 1, delivered) ==
          Protocol::ReceivePacketResult::Accepted);
    {
        const auto a = rx.buildAckFields();
        CHECK_EQ(a.ack, 2u);
        CHECK_EQ(a.sack, 0x5u);
        CHECK_EQ(a.window, static_cast<uint16_t>(30));
    }

    // Receive farthest in-window slot (recv_next + 31 = 33) -> SACK bit 30, bit 31 MUST stay 0!
    CHECK(rx.onReliableReceive(33, Protocol::PacketType::CHAT, dummy.data(), 1, delivered) ==
          Protocol::ReceivePacketResult::Accepted);
    {
        const auto a = rx.buildAckFields();
        CHECK_EQ(a.ack, 2u);
        CHECK_EQ(a.sack, (0x5u | (1u << 30)));
        CHECK_EQ((a.sack & 0x80000000u), 0u);
        CHECK_EQ(a.window, static_cast<uint16_t>(29));
    }

    // Receive seq 2 -> releases 2, 3 (4 still missing) -> ack=4, seq 5 moves to bit 0, seq 33 to bit 28.
    CHECK(rx.onReliableReceive(2, Protocol::PacketType::CHAT, dummy.data(), 1, delivered) ==
          Protocol::ReceivePacketResult::Accepted);
    {
        const auto a = rx.buildAckFields();
        CHECK_EQ(a.ack, 4u);
        CHECK_EQ(a.sack, (1u << 0) | (1u << 28));
        CHECK_EQ(a.window, static_cast<uint16_t>(30));
    }

    // Sender-side ACK/SACK processing.
    Protocol::ChannelState tx;
    for (int i = 1; i <= 5; ++i) {
        CHECK(tx.enqueueSend(Protocol::PacketType::CHAT, bytesOf("p")) ==
              Protocol::EnqueueResult::Ok);
        CHECK(tx.popNextToTransmit(100 + i) != nullptr);
    }
    CHECK_EQ(tx.send_una, 1u);
    CHECK_EQ(tx.send_next, 6u);
    CHECK_EQ(tx.inFlightSpan(), size_t{5});
    CHECK_EQ(tx.unackedInFlightCount(), size_t{5});

    // Invalid ACKs must be rejected without modifying state.
    CHECK(!tx.processAck(7, 0, 32));          // ack > send_next
    CHECK(!tx.processAck(2, (1u << 3), 32));  // ack=2 + bit 3 => seq 6 (not sent yet)
    CHECK_EQ(tx.send_una, 1u);

    // Cumulative ack=2 + SACK bits for 3 (bit 0) and 5 (bit 2).
    uint32_t newly_sacked = 0;
    CHECK(tx.processAck(2, 0x5u, 30, &newly_sacked));
    CHECK_EQ(tx.send_una, 2u);
    CHECK_EQ(tx.peer_window, static_cast<uint16_t>(30));
    CHECK_EQ(newly_sacked, 2u);
    CHECK_EQ(tx.inFlightSpan(), size_t{4});         // 2, 3, 4, 5 remain until cum-ack passes them
    CHECK_EQ(tx.unackedInFlightCount(), size_t{2}); // only 2 and 4 are unacked!

    // Duplicate SACK info must report newly_sacked = 0.
    CHECK(tx.processAck(2, 0x5u, 30, &newly_sacked));
    CHECK_EQ(newly_sacked, 0u);

    // Cumulative ack=6 frees everything.
    CHECK(tx.processAck(6, 0, 32, &newly_sacked));
    CHECK_EQ(tx.send_una, 6u);
    CHECK_EQ(tx.inFlightSpan(), size_t{0});
    CHECK_EQ(tx.unackedInFlightCount(), size_t{0});
}

// ---- Stage 9: Bounded send queue, sliding window & round-robin streams --------------------

void testSendQueueSlidingWindowAndRoundRobin()
{
    Protocol::ChannelState ch;

    // Payload too large (> 1152) rejected.
    CHECK(ch.enqueueSend(Protocol::PacketType::CHAT,
                         std::vector<uint8_t>(Protocol::MAX_PAYLOAD + 1, 0xAA)) ==
          Protocol::EnqueueResult::PayloadTooLarge);

    // Fill queue up to SEND_QUEUE_MAX (256); 257th returns QueueFull.
    for (size_t i = 0; i < Protocol::SEND_QUEUE_MAX; ++i) {
        CHECK(ch.enqueueSend(Protocol::PacketType::CHAT, bytesOf("msg")) ==
              Protocol::EnqueueResult::Ok);
    }
    CHECK_EQ(ch.sendQueueSize(), Protocol::SEND_QUEUE_MAX);
    CHECK(ch.enqueueSend(Protocol::PacketType::CHAT, bytesOf("overflow")) ==
          Protocol::EnqueueResult::QueueFull);

    // Transmit full sliding window (WINDOW_MAX = 32) without any ACKs.
    for (size_t i = 1; i <= Protocol::WINDOW_MAX; ++i) {
        const auto* pkt = ch.popNextToTransmit(1000 + i);
        CHECK(pkt != nullptr);
        CHECK_EQ(pkt->seq, static_cast<uint32_t>(i));
    }
    CHECK_EQ(ch.inFlightSpan(), size_t{Protocol::WINDOW_MAX});
    CHECK_EQ(ch.sendQueueSize(), Protocol::SEND_QUEUE_MAX - Protocol::WINDOW_MAX);
    CHECK(ch.popNextToTransmit(2000) == nullptr); // window full

    // Peer shrinks advertised window to 2 and cumulatively acks up to seq 31.
    // Remaining in flight: 31, 32 (2 packets), so 0 more can be sent until another ACK.
    CHECK(ch.processAck(31, 0, 2));
    CHECK_EQ(ch.inFlightSpan(), size_t{2});
    CHECK(ch.popNextToTransmit(2001) == nullptr);

    // Ack seq 31 (ack=32) with peer_window=2 -> 1 in flight, 1 slot opens -> seq 33 sends.
    CHECK(ch.processAck(32, 0, 2));
    const auto* next_pkt = ch.popNextToTransmit(2002);
    CHECK(next_pkt != nullptr);
    CHECK_EQ(next_pkt->seq, 33u);
    CHECK(ch.popNextToTransmit(2003) == nullptr);

    // Zero peer_window stops all new transmissions immediately.
    CHECK(ch.processAck(34, 0, 0));
    CHECK_EQ(ch.inFlightSpan(), size_t{0});
    CHECK(ch.popNextToTransmit(2004) == nullptr);

    // Round-robin scheduling across Stream 0 and Stream 1.
    Protocol::PeerLink link;
    link.peer_id = 0x33333333u;
    link.local_session = 0x1111ULL;
    link.remote_session = 0x2222ULL;

    for (int i = 0; i < 3; ++i) {
        CHECK(link.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf("c")) ==
              Protocol::EnqueueResult::Ok);
        CHECK(link.channels[1].enqueueSend(Protocol::PacketType::CHUNK_DATA, bytesOf("d")) ==
              Protocol::EnqueueResult::Ok);
    }

    std::vector<uint8_t> sent_streams;
    Protocol::Packet out;
    while (link.popNextPacketToSend(0x11111111u, 3000, out)) {
        sent_streams.push_back(out.header.stream);
    }
    CHECK_EQ(sent_streams, (std::vector<uint8_t>{0, 1, 0, 1, 0, 1}));

    // If stream 1 is blocked (peer_window == 0), stream 0 still sends cleanly.
    link.channels[1].peer_window = 0;
    CHECK(link.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf("c4")) ==
          Protocol::EnqueueResult::Ok);
    CHECK(link.channels[1].enqueueSend(Protocol::PacketType::CHUNK_DATA, bytesOf("d4")) ==
          Protocol::EnqueueResult::Ok);
    CHECK(link.popNextPacketToSend(0x11111111u, 3001, out));
    CHECK_EQ(out.header.stream, static_cast<uint8_t>(0));
    CHECK(!link.popNextPacketToSend(0x11111111u, 3002, out));
}

void testEndToEndWireLossAndReordering()
{
    Protocol::SessionTable tx_table(0x1001u);
    Protocol::SessionTable rx_table(0x2002u);
    Protocol::EndpointAddr tx_addr, rx_addr;
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5001, tx_addr));
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5002, rx_addr));

    auto& tx_link = tx_table.installLink(rx_table.localId(), rx_addr, 0xAAAAULL, 0xBBBBULL, 100);
    rx_table.installLink(tx_table.localId(), tx_addr, 0xBBBBULL, 0xAAAAULL, 100);

    for (const char* m : {"one", "two", "three", "four"}) {
        CHECK(tx_link.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf(m)) ==
              Protocol::EnqueueResult::Ok);
    }

    // Pop 4 packets from tx_link; simulate dropping packet 2 ("two") and delivering 1, 4, 3.
    Protocol::Packet p1, p2, p3, p4;
    CHECK(tx_link.popNextPacketToSend(tx_table.localId(), 101, p1));
    CHECK(tx_link.popNextPacketToSend(tx_table.localId(), 102, p2));
    CHECK(tx_link.popNextPacketToSend(tx_table.localId(), 103, p3));
    CHECK(tx_link.popNextPacketToSend(tx_table.localId(), 104, p4));

    std::vector<Protocol::ReceivedMessage> app_delivered;

    auto deliverToRx = [&](const Protocol::Packet& pkt, Protocol::Packet& ack_out) {
        const auto wire = encodeWire(pkt);
        const auto dgram = parseWire(wire);
        Protocol::PeerLink* link_ptr = nullptr;
        CHECK(rx_table.acceptPacket(dgram, tx_addr, 110, nullptr, &link_ptr) ==
              Protocol::AcceptResult::Ok);
        bool should_ack = false;
        const auto res = link_ptr->handleReliableData(rx_table.localId(), dgram,
                                                      app_delivered, ack_out, should_ack);
        CHECK(res == Protocol::ReceivePacketResult::Accepted ||
              res == Protocol::ReceivePacketResult::Duplicate);
        CHECK(should_ack);
    };

    auto deliverAckToTx = [&](const Protocol::Packet& ack_pkt, uint32_t* newly_sacked = nullptr) {
        const auto wire = encodeWire(ack_pkt);
        const auto dgram = parseWire(wire);
        Protocol::PeerLink* link_ptr = nullptr;
        CHECK(tx_table.acceptPacket(dgram, rx_addr, 120, nullptr, &link_ptr) ==
              Protocol::AcceptResult::Ok);
        CHECK(link_ptr->channels[dgram.header.stream].processAck(
            dgram.header.ack, dgram.header.sack, dgram.header.window, newly_sacked));
    };

    Protocol::Packet ack;
    deliverToRx(p1, ack);
    deliverAckToTx(ack);
    CHECK_EQ(app_delivered.size(), size_t{1});

    // Out-of-order p4 then p3 (p2 lost).
    deliverToRx(p4, ack);
    uint32_t newly = 0;
    deliverAckToTx(ack, &newly);
    CHECK_EQ(newly, 1u);
    CHECK_EQ(app_delivered.size(), size_t{1});

    deliverToRx(p3, ack);
    deliverAckToTx(ack, &newly);
    CHECK_EQ(newly, 1u);
    CHECK_EQ(app_delivered.size(), size_t{1});

    // Duplicate p4 re-ACKs without duplicate delivery.
    deliverToRx(p4, ack);
    deliverAckToTx(ack, &newly);
    CHECK_EQ(newly, 0u);

    // Retransmitted p2 arrives -> delivers "two", "three", "four" in order and ACKs up to 5!
    deliverToRx(p2, ack);
    deliverAckToTx(ack);
    CHECK_EQ(app_delivered.size(), size_t{4});
    CHECK_EQ(strOf(app_delivered[0].payload), std::string("one"));
    CHECK_EQ(strOf(app_delivered[1].payload), std::string("two"));
    CHECK_EQ(strOf(app_delivered[2].payload), std::string("three"));
    CHECK_EQ(strOf(app_delivered[3].payload), std::string("four"));
    CHECK_EQ(tx_link.channels[0].send_una, 5u);
    CHECK_EQ(tx_link.channels[0].inFlightSpan(), size_t{0});
}

} // namespace

int main()
{
    testReceiveWindowAndOrderedDelivery();
    testStream1ReorderingDoesNotBlockStream0();
    testAckAndSackGenerationAndProcessing();
    testSendQueueSlidingWindowAndRoundRobin();
    testEndToEndWireLossAndReordering();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All RUDP Stage 7, 8, and 9 tests passed.\n";
    return 0;
}
