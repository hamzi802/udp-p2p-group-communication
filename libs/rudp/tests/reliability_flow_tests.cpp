#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "packet.h"
#include "protocol.h"
#include "reliability.h"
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

Protocol::ParsedDatagram encodeAndParse(const Protocol::Packet& pkt,
                                        std::vector<uint8_t>& backing_wire)
{
    uint8_t buf[Protocol::MAX_DATAGRAM]{};
    size_t len = 0;
    CHECK(Protocol::encodePacket(pkt, buf, sizeof(buf), len) == Protocol::EncodeResult::Ok);
    backing_wire.assign(buf, buf + len);

    Protocol::ParsedDatagram dgram;
    CHECK(Protocol::parseHeader(backing_wire.data(), backing_wire.size(), dgram) ==
          Protocol::ParseResult::Ok);
    return dgram;
}

Protocol::Packet makeAckPacket(uint32_t sender_id, uint64_t ss, uint64_t rs,
                               uint8_t stream, uint32_t ack, uint32_t sack,
                               uint16_t window, bool probe = false)
{
    Protocol::Packet p;
    p.header.type             = Protocol::PacketType::ACK;
    p.header.flags            = Protocol::Flag::ACK_VALID | (probe ? Protocol::Flag::PROBE : 0);
    p.header.stream           = stream;
    p.header.window           = window;
    p.header.sender_id        = sender_id;
    p.header.sender_session   = ss;
    p.header.receiver_session = rs;
    p.header.seq              = 0;
    p.header.ack              = ack;
    p.header.sack             = sack;
    p.header.payload_len      = 0;
    return p;
}

// ---- Stage 10: RFC 6298 RTT/RTO, Karn's rule, backoff & retry exhaustion ------------------

void testRttEstimatorRfc6298()
{
    Protocol::RttEstimator rtt;
    CHECK(!rtt.hasSample());
    CHECK_EQ(rtt.rtoMs(), Protocol::RTO_INIT_MS);

    // First sample R = 100 ms: SRTT = 100, RTTVAR = 50, RTO = 300 ms.
    rtt.addSample(100);
    CHECK(rtt.hasSample());
    CHECK(std::abs(rtt.srttMs() - 100.0) < 1e-6);
    CHECK(std::abs(rtt.rttvarMs() - 50.0) < 1e-6);
    CHECK_EQ(rtt.rtoMs(), uint64_t{300});

    // Second sample R = 200 ms:
    // RTTVAR = 0.75*50 + 0.25*100 = 62.5
    // SRTT   = 0.875*100 + 0.125*200 = 112.5
    // RTO    = round(112.5 + 4*62.5) = 363 ms
    rtt.addSample(200);
    CHECK(std::abs(rtt.rttvarMs() - 62.5) < 1e-6);
    CHECK(std::abs(rtt.srttMs() - 112.5) < 1e-6);
    CHECK_EQ(rtt.rtoMs(), uint64_t{363});

    // Lower clamp (RTO_MIN_MS = 200 ms).
    Protocol::RttEstimator low;
    low.addSample(10); // 10 + 4*5 = 30 -> clamped to 200
    CHECK_EQ(low.rtoMs(), Protocol::RTO_MIN_MS);

    // Upper clamp (RTO_MAX_MS = 4000 ms).
    Protocol::RttEstimator high;
    high.addSample(5000); // 5000 + 4*2500 = 15000 -> clamped to 4000
    CHECK_EQ(high.rtoMs(), Protocol::RTO_MAX_MS);

    // Exponential backoff doubles RTO up to 4000 ms.
    Protocol::RttEstimator bo;
    CHECK_EQ(bo.rtoMs(), uint64_t{500});
    bo.onTimeout();
    CHECK_EQ(bo.rtoMs(), uint64_t{1000});
    bo.onTimeout();
    CHECK_EQ(bo.rtoMs(), uint64_t{2000});
    bo.onTimeout();
    CHECK_EQ(bo.rtoMs(), uint64_t{4000});
    bo.onTimeout();
    CHECK_EQ(bo.rtoMs(), uint64_t{4000});
}

void testKarnsRuleAndSharedEstimator()
{
    Protocol::SessionTable tx_table(0x1111u);
    Protocol::EndpointAddr rx_addr;
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5002, rx_addr));
    auto& link = tx_table.installLink(0x2222u, rx_addr, 0xAAAAULL, 0xBBBBULL, 0);

    // Send seq 1 on stream 0 at t=1000.
    CHECK(link.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf("a")) ==
          Protocol::EnqueueResult::Ok);
    Protocol::Packet p1;
    CHECK(link.popNextPacketToSend(tx_table.localId(), 1000, p1));

    // Timeout at t=1500 -> retransmits seq 1, doubles RTO to 1000 ms.
    std::vector<Protocol::Packet> out;
    bool failed = false;
    link.pollTimers(tx_table.localId(), 1500, out, failed);
    CHECK(!failed);
    CHECK_EQ(out.size(), size_t{1});
    CHECK_EQ(out[0].header.seq, 1u);
    CHECK_EQ(link.rtt.rtoMs(), uint64_t{1000});

    // ACK for retransmitted seq 1 arrives at t=1600 -> Karn's rule ignores RTT sample!
    std::vector<uint8_t> wire;
    auto ack1 = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 0, 2, 0, 32), wire);
    out.clear();
    CHECK(link.handleIncomingAck(tx_table.localId(), ack1, 1600, out));
    CHECK(!link.rtt.hasSample());
    CHECK_EQ(link.rtt.rtoMs(), uint64_t{1000}); // backoff not cleared by retransmitted ACK

    // Fresh packet on stream 1 sent at t=1700, ACKed at t=1800 -> shared estimator updates!
    CHECK(link.channels[1].enqueueSend(Protocol::PacketType::CHUNK_DATA, bytesOf("b")) ==
          Protocol::EnqueueResult::Ok);
    Protocol::Packet p2;
    CHECK(link.popNextPacketToSend(tx_table.localId(), 1700, p2));
    CHECK_EQ(p2.header.stream, static_cast<uint8_t>(1));

    auto ack2 = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 1, 2, 0, 32), wire);
    out.clear();
    CHECK(link.handleIncomingAck(tx_table.localId(), ack2, 1800, out));
    CHECK(link.rtt.hasSample());
    CHECK_EQ(link.rtt.rtoMs(), uint64_t{300}); // R=100 -> 100 + 4*50 = 300 ms
}

void testTimeoutBackoffAndRetryExhaustion()
{
    Protocol::SessionTable table(0x1111u);
    Protocol::EndpointAddr addr;
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5002, addr));
    auto& link = table.installLink(0x2222u, addr, 0xAAAAULL, 0xBBBBULL, 0);

    CHECK(link.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf("lost")) ==
          Protocol::EnqueueResult::Ok);
    Protocol::Packet p;
    CHECK(link.popNextPacketToSend(table.localId(), 0, p));

    // Exact expected timeout schedule: 500, +1000=1500, +2000=3500, +4000=7500, ... (8 retries).
    const uint64_t expected_times[] = {500, 1500, 3500, 7500, 11500, 15500, 19500, 23500};
    std::vector<Protocol::Packet> out;
    bool failed = false;

    for (uint64_t t : expected_times) {
        // 1 ms before timeout: nothing fires.
        out.clear();
        link.pollTimers(table.localId(), t - 1, out, failed);
        CHECK(!failed);
        CHECK(out.empty());

        // At timeout: retransmits seq 1.
        link.pollTimers(table.localId(), t, out, failed);
        CHECK(!failed);
        CHECK_EQ(out.size(), size_t{1});
        CHECK_EQ(out[0].header.seq, 1u);
    }

    // 9th timeout (retries > MAX_RETRIES = 8) fails the link once.
    out.clear();
    link.pollTimers(table.localId(), 27500, out, failed);
    CHECK(failed);
    CHECK(out.empty());
    CHECK(link.status == Protocol::LinkStatus::Failed);

    // Subsequent timer polls on the failed link do not fire failure again.
    link.pollTimers(table.localId(), 35000, out, failed);
    CHECK(!failed);
}

// ---- Stage 11: Fast retransmit ------------------------------------------------------------

void testFastRetransmit()
{
    Protocol::SessionTable table(0x1111u);
    Protocol::EndpointAddr addr;
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5002, addr));
    auto& link = table.installLink(0x2222u, addr, 0xAAAAULL, 0xBBBBULL, 0);

    for (int i = 1; i <= 5; ++i) {
        CHECK(link.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf("m")) ==
              Protocol::EnqueueResult::Ok);
        Protocol::Packet p;
        CHECK(link.popNextPacketToSend(table.localId(), 100, p));
    }

    std::vector<uint8_t> wire;
    std::vector<Protocol::Packet> out;

    // SACK for seq 2 and seq 3 (only 2 later SACKed packets < FAST_RETX_DUP=3) -> no fast retx.
    auto sack_2_3 = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 0, 1, 0b0011u, 30), wire);
    CHECK(link.handleIncomingAck(table.localId(), sack_2_3, 150, out));
    CHECK(out.empty());

    // Duplicate SACK for seq 2 and seq 3 -> still no fast retransmit.
    CHECK(link.handleIncomingAck(table.localId(), sack_2_3, 160, out));
    CHECK(out.empty());

    // SACK for seq 4 (3rd later SACKed packet!) -> triggers fast retransmit for seq 1 once.
    auto sack_2_3_4 = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 0, 1, 0b0111u, 29), wire);
    CHECK(link.handleIncomingAck(table.localId(), sack_2_3_4, 170, out));
    CHECK_EQ(out.size(), size_t{1});
    CHECK_EQ(out[0].header.seq, 1u);

    // SACK for seq 5 (4th later SACKed packet) -> must NOT fast-retransmit seq 1 again!
    out.clear();
    auto sack_2_3_4_5 = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 0, 1, 0b1111u, 28), wire);
    CHECK(link.handleIncomingAck(table.localId(), sack_2_3_4_5, 180, out));
    CHECK(out.empty());

    // Timeout fallback: if fast-retransmitted seq 1 is also lost, timeout at 170 + rto still resends seq 1
    // (and does NOT resend SACKed packets 2, 3, 4, 5).
    const uint64_t rto = link.rtt.rtoMs();
    bool failed = false;
    link.pollTimers(table.localId(), 170 + rto, out, failed);
    CHECK(!failed);
    CHECK_EQ(out.size(), size_t{1});
    CHECK_EQ(out[0].header.seq, 1u);
}

// ---- Stage 12: Flow control & zero-window probing -----------------------------------------

void testFlowControlAndZeroWindowProbing()
{
    Protocol::SessionTable tx_table(0x1111u);
    Protocol::SessionTable rx_table(0x2222u);
    Protocol::EndpointAddr rx_addr, tx_addr;
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5002, rx_addr));
    CHECK(Protocol::EndpointAddr::fromIPv4Port("127.0.0.1", 5001, tx_addr));

    auto& tx = tx_table.installLink(0x2222u, rx_addr, 0xAAAAULL, 0xBBBBULL, 0);
    auto& rx = rx_table.installLink(0x1111u, tx_addr, 0xBBBBULL, 0xAAAAULL, 0);

    for (int i = 0; i < 4; ++i) {
        CHECK(tx.channels[0].enqueueSend(Protocol::PacketType::CHAT, bytesOf("data")) ==
              Protocol::EnqueueResult::Ok);
    }

    // Send seq 1 at t=100.
    Protocol::Packet p1;
    CHECK(tx.popNextPacketToSend(tx_table.localId(), 100, p1));

    // Peer shrinks window to 0 while seq 1 is still unacked (e.g., ack=1, window=0).
    std::vector<uint8_t> wire;
    std::vector<Protocol::Packet> out;
    auto zero_win_ack = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 0, 1, 0, 0), wire);
    CHECK(tx.handleIncomingAck(tx_table.localId(), zero_win_ack, 200, out));
    CHECK_EQ(tx.channels[0].peer_window, static_cast<uint16_t>(0));
    CHECK(tx.channels[0].isZeroWindowProbing());

    // Sender must NOT transmit new queued packets (seq 2..4) while window == 0.
    Protocol::Packet blocked;
    CHECK(!tx.popNextPacketToSend(tx_table.localId(), 210, blocked));

    // Sender MUST continue retransmitting already-in-flight seq 1 on timeout (t=100+500=600).
    bool failed = false;
    out.clear();
    tx.pollTimers(tx_table.localId(), 600, out, failed);
    CHECK(!failed);
    CHECK_EQ(out.size(), size_t{1});
    CHECK_EQ(out[0].header.seq, 1u);

    // At t=700 (200 + 500), zero-window PROBE fires.
    out.clear();
    tx.pollTimers(tx_table.localId(), 700, out, failed);
    CHECK(!failed);
    CHECK_EQ(out.size(), size_t{1});
    CHECK_EQ(out[0].header.type, Protocol::PacketType::ACK);
    CHECK((out[0].header.flags & Protocol::Flag::PROBE) != 0);

    // Receiver handles PROBE and immediately replies with a non-PROBE ACK carrying its window.
    auto probe_dgram = encodeAndParse(out[0], wire);
    std::vector<Protocol::Packet> rx_replies;
    CHECK(rx.handleIncomingAck(rx_table.localId(), probe_dgram, 720, rx_replies));
    CHECK_EQ(rx_replies.size(), size_t{1});
    CHECK_EQ(rx_replies[0].header.type, Protocol::PacketType::ACK);
    CHECK((rx_replies[0].header.flags & Protocol::Flag::PROBE) == 0);
    CHECK_EQ(rx_replies[0].header.window, Protocol::WINDOW_MAX);

    // Also verify non-zero window recovery (ack=2, window=2) resumes transmission and stops probing.
    auto resume_ack = encodeAndParse(
        makeAckPacket(0x2222u, 0xBBBBULL, 0xAAAAULL, 0, 2, 0, 2), wire);
    out.clear();
    CHECK(tx.handleIncomingAck(tx_table.localId(), resume_ack, 750, out));
    CHECK(!tx.channels[0].isZeroWindowProbing());
    CHECK_EQ(tx.channels[0].peer_window, static_cast<uint16_t>(2));

    // Now at most 2 packets (seq 2 and 3) can be transmitted, while seq 4 waits.
    Protocol::Packet p2, p3, p4;
    CHECK(tx.popNextPacketToSend(tx_table.localId(), 760, p2));
    CHECK(tx.popNextPacketToSend(tx_table.localId(), 761, p3));
    CHECK(!tx.popNextPacketToSend(tx_table.localId(), 762, p4));
    CHECK_EQ(p2.header.seq, 2u);
    CHECK_EQ(p3.header.seq, 3u);
}

} // namespace

int main()
{
    testRttEstimatorRfc6298();
    testKarnsRuleAndSharedEstimator();
    testTimeoutBackoffAndRetryExhaustion();
    testFastRetransmit();
    testFlowControlAndZeroWindowProbing();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All RUDP Stage 10, 11, and 12 tests passed.\n";
    return 0;
}
