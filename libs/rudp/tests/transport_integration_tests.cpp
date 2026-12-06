#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bytes.h"
#include "common/transport.hpp"
#include "packet.h"
#include "protocol.h"
#include "socket.h"
#include "transport.h"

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

// ---- Deterministic fault-injecting virtual network (Stage 16) ---------------------------

class SimNetwork;

class SimSocket : public Protocol::IDatagramSocket {
public:
    SimSocket(SimNetwork& net, const Protocol::EndpointAddr& addr)
        : net_(net), addr_(addr) {}

    bool sendTo(const Protocol::EndpointAddr& dst, const uint8_t* data, size_t length) override;
    ssize_t recvFrom(uint8_t* buf, size_t capacity, Protocol::EndpointAddr& src) override;

    void pushIncoming(const Protocol::EndpointAddr& src, std::vector<uint8_t> data)
    {
        rx_.push_back({src, std::move(data)});
    }

    const Protocol::EndpointAddr& addr() const { return addr_; }

private:
    struct RecvItem {
        Protocol::EndpointAddr src;
        std::vector<uint8_t> data;
    };
    SimNetwork& net_;
    Protocol::EndpointAddr addr_;
    std::deque<RecvItem> rx_;
};

class SimNetwork {
public:
    struct WireAction {
        bool drop = false;
        uint64_t delay_ms = 1;
        bool duplicate = false;
        bool corrupt = false;
        size_t corrupt_offset = Protocol::HEADER_SIZE;
    };

    using FilterFn = std::function<WireAction(uint64_t seq_tx_index,
                                              const Protocol::EndpointAddr& src,
                                              const Protocol::EndpointAddr& dst,
                                              const std::vector<uint8_t>& pkt)>;

    void registerNode(SimSocket* sock, Protocol::ReliableTransport* transport)
    {
        sockets_[sock->addr()] = sock;
        transports_.push_back(transport);
    }

    void setFilter(FilterFn fn) { filter_ = std::move(fn); }
    uint64_t nowMs() const { return now_ms_; }

    void send(const Protocol::EndpointAddr& src,
              const Protocol::EndpointAddr& dst,
              std::vector<uint8_t> data)
    {
        ++tx_count_;
        WireAction act;
        if (filter_)
            act = filter_(tx_count_, src, dst, data);

        if (act.drop)
            return;

        if (act.corrupt && !data.empty()) {
            const size_t idx = std::min(act.corrupt_offset, data.size() - 1);
            data[idx] ^= 0x5Au;
        }

        const uint64_t deliver_at = now_ms_ + act.delay_ms;
        in_wire_.push_back({deliver_at, src, dst, data});
        if (act.duplicate)
            in_wire_.push_back({deliver_at + 2, src, dst, std::move(data)});
    }

    void advance(uint64_t step_ms)
    {
        now_ms_ += step_ms;

        // Deliver any datagrams whose arrival time has elapsed.
        std::vector<WirePacket> remaining;
        for (auto& wp : in_wire_) {
            if (wp.deliver_at <= now_ms_) {
                auto it = sockets_.find(wp.dst);
                if (it != sockets_.end())
                    it->second->pushIncoming(wp.src, std::move(wp.data));
            } else {
                remaining.push_back(std::move(wp));
            }
        }
        in_wire_ = std::move(remaining);

        for (auto* t : transports_)
            t->step(now_ms_);
    }

    void runUntil(uint64_t max_ms, const std::function<bool()>& done, uint64_t tick_ms = 5)
    {
        const uint64_t end_ms = now_ms_ + max_ms;
        while (now_ms_ < end_ms && !done())
            advance(tick_ms);
    }

private:
    struct WirePacket {
        uint64_t deliver_at = 0;
        Protocol::EndpointAddr src;
        Protocol::EndpointAddr dst;
        std::vector<uint8_t> data;
    };

    uint64_t now_ms_ = 1000;
    uint64_t tx_count_ = 0;
    FilterFn filter_;
    std::map<Protocol::EndpointAddr, SimSocket*> sockets_;
    std::vector<Protocol::ReliableTransport*> transports_;
    std::vector<WirePacket> in_wire_;
};

bool SimSocket::sendTo(const Protocol::EndpointAddr& dst, const uint8_t* data, size_t length)
{
    net_.send(addr_, dst, std::vector<uint8_t>(data, data + length));
    return true;
}

ssize_t SimSocket::recvFrom(uint8_t* buf, size_t capacity, Protocol::EndpointAddr& src)
{
    if (rx_.empty())
        return -1;
    const auto item = std::move(rx_.front());
    rx_.pop_front();
    const size_t n = std::min(capacity, item.data.size());
    std::copy_n(item.data.begin(), n, buf);
    src = item.src;
    return static_cast<ssize_t>(n);
}

Protocol::EndpointAddr makeAddr(const std::string& ip, uint16_t port)
{
    Protocol::EndpointAddr a;
    CHECK(Protocol::EndpointAddr::fromIPv4Port(ip, port, a));
    return a;
}

cn::NetAddress netAddr(const std::string& ip, uint16_t port)
{
    return cn::NetAddress{ip, port};
}

std::vector<uint8_t> bytesOf(const std::string& s)
{
    return std::vector<uint8_t>(s.begin(), s.end());
}

// ---- Stage 14: Public ITransport API & all SendResult codes --------------------------------

void testStage14ApiContract()
{
    SimNetwork net;
    const auto a_ep = makeAddr("10.0.0.1", 5001);
    const auto b_ep = makeAddr("10.0.0.2", 5002);
    SimSocket sock_a(net, a_ep), sock_b(net, b_ep);
    Protocol::ReliableTransport ta(sock_a, 0xA001u, [&] { return net.nowMs(); });
    Protocol::ReliableTransport tb(sock_b, 0xB002u, [&] { return net.nowMs(); });
    net.registerNode(&sock_a, &ta);
    net.registerNode(&sock_b, &tb);

    // Pre-handshake result codes.
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("hi")) ==
          cn::SendResult::PEER_UNKNOWN);
    CHECK(ta.send_unreliable(0xB002u, Protocol::PacketType::HEARTBEAT, bytesOf("hb")) ==
          cn::SendResult::PEER_UNKNOWN);

    // BAD_TYPE checks.
    CHECK(ta.send(0xB002u, 2, Protocol::PacketType::CHAT, {}) == cn::SendResult::BAD_TYPE);
    CHECK(ta.send(0xB002u, 1, Protocol::PacketType::CHAT, {}) == cn::SendResult::BAD_TYPE); // CHAT is stream 0
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHUNK_DATA, {}) == cn::SendResult::BAD_TYPE); // stream 1
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::HEARTBEAT, {}) == cn::SendResult::BAD_TYPE); // unreliable
    CHECK(ta.send(0xB002u, 0, 0x77, {}) == cn::SendResult::BAD_TYPE); // unknown
    CHECK(ta.send_unreliable(0xB002u, Protocol::PacketType::CHAT, {}) == cn::SendResult::BAD_TYPE);
    CHECK(ta.send_unreliable(0xB002u, Protocol::PacketType::ACK, {}) == cn::SendResult::BAD_TYPE);
    CHECK(ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::CHAT, {}) ==
          cn::SendResult::BAD_TYPE);
    CHECK(ta.send_to_addr(netAddr("not-an-ip", 5002), Protocol::PacketType::JOIN, {}) ==
          cn::SendResult::BAD_TYPE);

    // PAYLOAD_TOO_LARGE (> 1152).
    const std::vector<uint8_t> big(Protocol::MAX_PAYLOAD + 1, 0x11);
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, big) == cn::SendResult::PAYLOAD_TOO_LARGE);
    CHECK(ta.send_unreliable(0xB002u, Protocol::PacketType::HEARTBEAT, big) ==
          cn::SendResult::PAYLOAD_TOO_LARGE);
    CHECK(ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::JOIN, big) ==
          cn::SendResult::PAYLOAD_TOO_LARGE);

    // Handshake via send_to_addr(JOIN).
    bool a_est = false, b_est = false;
    std::vector<uint8_t> b_got_hb;
    ta.set_callbacks({nullptr, [&](cn::PeerId p) { if (p == 0xB002u) a_est = true; }, nullptr});
    tb.set_callbacks({
        [&](cn::PeerId p, cn::StreamId s, cn::MessageType t, const std::vector<uint8_t>& pl) {
            if (p == 0xA001u && s == 0 && t == Protocol::PacketType::HEARTBEAT)
                b_got_hb = pl;
        },
        [&](cn::PeerId p) { if (p == 0xA001u) b_est = true; },
        nullptr
    });

    CHECK(ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::JOIN, {}) ==
          cn::SendResult::OK);
    net.runUntil(200, [&] { return a_est && b_est; });
    CHECK(a_est && b_est);

    // Unreliable HEARTBEAT delivery.
    CHECK(ta.send_unreliable(0xB002u, Protocol::PacketType::HEARTBEAT, bytesOf("hb1")) ==
          cn::SendResult::OK);
    net.runUntil(50, [&] { return !b_got_hb.empty(); });
    CHECK_EQ(b_got_hb, bytesOf("hb1"));

    // QUEUE_FULL (32 in-flight + 256 queued = 288 OK, 289th returns QUEUE_FULL).
    // Note: HELLO consumed 1 seq earlier and was ACKed, so window is empty now.
    for (size_t i = 0; i < Protocol::WINDOW_MAX + Protocol::SEND_QUEUE_MAX; ++i) {
        CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("q")) == cn::SendResult::OK);
    }
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("overflow")) ==
          cn::SendResult::QUEUE_FULL);

    // Disconnect -> LINK_FAILED fired once, subsequent sends return LINK_FAILED.
    int fail_count = 0;
    cn::LinkFailReason fail_reason = cn::LinkFailReason::RETRIES_EXHAUSTED;
    ta.set_callbacks({
        nullptr, nullptr,
        [&](cn::PeerId, cn::LinkFailReason r) { ++fail_count; fail_reason = r; }
    });
    CHECK(ta.disconnect_peer(0xB002u));
    CHECK(!ta.disconnect_peer(0xB002u));
    CHECK_EQ(fail_count, 1);
    CHECK(fail_reason == cn::LinkFailReason::LEFT);
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("after")) ==
          cn::SendResult::LINK_FAILED);
}

// ---- Stage 13: Cancellation & retry exhaustion --------------------------------------------

void testStage13CancelQueuedAndRetryExhaustion()
{
    SimNetwork net;
    const auto a_ep = makeAddr("10.0.0.1", 5001);
    const auto b_ep = makeAddr("10.0.0.2", 5002);
    SimSocket sock_a(net, a_ep), sock_b(net, b_ep);
    Protocol::ReliableTransport ta(sock_a, 0xA001u, [&] { return net.nowMs(); });
    Protocol::ReliableTransport tb(sock_b, 0xB002u, [&] { return net.nowMs(); });
    net.registerNode(&sock_a, &ta);
    net.registerNode(&sock_b, &tb);

    bool a_est = false, b_est = false;
    std::vector<std::string> b_s0, b_s1;
    int a_fail_count = 0;
    cn::LinkFailReason a_fail_reason = cn::LinkFailReason::LEFT;

    ta.set_callbacks({
        nullptr,
        [&](cn::PeerId) { a_est = true; },
        [&](cn::PeerId, cn::LinkFailReason r) { ++a_fail_count; a_fail_reason = r; }
    });
    tb.set_callbacks({
        [&](cn::PeerId, cn::StreamId s, cn::MessageType, const std::vector<uint8_t>& p) {
            if (s == 0) b_s0.emplace_back(p.begin(), p.end());
            else        b_s1.emplace_back(p.begin(), p.end());
        },
        [&](cn::PeerId) { b_est = true; },
        nullptr
    });

    ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::JOIN, {});
    net.runUntil(200, [&] { return a_est && b_est; });
    CHECK(a_est && b_est);
    // Let HELLO's ACK reach A so channel 0's full 32-slot window is available.
    net.advance(20);

    // Send 35 messages on stream 0 (32 go in flight immediately, 3 wait in queue) + 1 on stream 1.
    for (int i = 0; i < 35; ++i) {
        CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT,
                      bytesOf("m" + std::to_string(i))) == cn::SendResult::OK);
    }
    CHECK(ta.send(0xB002u, 1, Protocol::PacketType::CHUNK_DATA, bytesOf("s1")) ==
          cn::SendResult::OK);

    // Cancel unsent queued messages on stream 0: exactly 3 dropped, 32 in-flight & stream 1 intact.
    CHECK_EQ(ta.cancel_queued(0xB002u, 0), size_t{3});

    net.runUntil(500, [&] { return b_s0.size() == 32 && b_s1.size() == 1; });
    CHECK_EQ(b_s0.size(), size_t{32});
    CHECK_EQ(b_s1.size(), size_t{1});

    // Blackhole all traffic from A to force retry exhaustion on a new message.
    net.setFilter([](uint64_t, const Protocol::EndpointAddr&, const Protocol::EndpointAddr&,
                     const std::vector<uint8_t>&) {
        SimNetwork::WireAction act;
        act.drop = true;
        return act;
    });

    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("doomed")) == cn::SendResult::OK);
    net.runUntil(40000, [&] { return a_fail_count > 0; }, 50);
    CHECK_EQ(a_fail_count, 1);
    CHECK(a_fail_reason == cn::LinkFailReason::RETRIES_EXHAUSTED);
    CHECK(!ta.hasAliveLink(0xB002u));

    // Stepping longer never fires failure again; send() returns LINK_FAILED.
    net.advance(10000);
    CHECK_EQ(a_fail_count, 1);
    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("nope")) ==
          cn::SendResult::LINK_FAILED);
}

// ---- Stage 16: Fault injection (loss, duplication, reordering, corruption, handshake loss) -

void testStage16FaultInjectionAndHandshakeLoss()
{
    SimNetwork net;
    const auto a_ep = makeAddr("10.0.0.1", 5001);
    const auto b_ep = makeAddr("10.0.0.2", 5002);
    SimSocket sock_a(net, a_ep), sock_b(net, b_ep);
    Protocol::ReliableTransport ta(sock_a, 0xA001u, [&] { return net.nowMs(); });
    Protocol::ReliableTransport tb(sock_b, 0xB002u, [&] { return net.nowMs(); });
    net.registerNode(&sock_a, &ta);
    net.registerNode(&sock_b, &tb);

    bool a_est = false, b_est = false;
    std::vector<int> b_got_s0, b_got_s1, a_got_s0;

    ta.set_callbacks({
        [&](cn::PeerId, cn::StreamId s, cn::MessageType, const std::vector<uint8_t>& p) {
            if (s == 0) a_got_s0.push_back(std::stoi(std::string(p.begin(), p.end())));
        },
        [&](cn::PeerId) { a_est = true; },
        nullptr
    });
    tb.set_callbacks({
        [&](cn::PeerId, cn::StreamId s, cn::MessageType, const std::vector<uint8_t>& p) {
            const int v = std::stoi(std::string(p.begin(), p.end()));
            if (s == 0) b_got_s0.push_back(v);
            else        b_got_s1.push_back(v);
        },
        [&](cn::PeerId) { b_est = true; },
        nullptr
    });

    // Drop the 1st JOIN, 1st WELCOME (now 2nd wire tx), and 1st HELLO ACK!
    net.setFilter([](uint64_t idx, const Protocol::EndpointAddr&, const Protocol::EndpointAddr&,
                     const std::vector<uint8_t>&) {
        SimNetwork::WireAction act;
        // idx 1: first JOIN -> drop
        // idx 3: first WELCOME -> drop
        // idx 6: first HELLO ACK -> drop
        if (idx == 1 || idx == 3 || idx == 6)
            act.drop = true;
        return act;
    });

    // Retry JOIN every 100 ms until A sees WELCOME (simulating M2 JOIN retry schedule).
    ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::JOIN, {});
    for (int r = 0; r < 20 && !(a_est && b_est); ++r) {
        net.runUntil(100, [&] { return a_est && b_est; });
        if (!a_est)
            ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::JOIN, {});
    }
    CHECK(a_est && b_est);

    // Now inject heavy loss + duplication + reordering + corruption across 60 messages!
    net.setFilter([](uint64_t idx, const Protocol::EndpointAddr&, const Protocol::EndpointAddr&,
                     const std::vector<uint8_t>&) {
        SimNetwork::WireAction act;
        if (idx % 7 == 0) {
            act.drop = true;            // drop ~14% of packets (both DATA and ACK)
        } else if (idx % 11 == 0) {
            act.corrupt = true;         // corrupt payload/header byte
            act.corrupt_offset = 10;    // header sender_id/session or payload -> bad CRC
        } else {
            act.delay_ms = 1 + ((idx * 17) % 60); // reorder arrivals
            if (idx % 5 == 0)
                act.duplicate = true;   // duplicate packets
        }
        return act;
    });

    const int kCount = 40;
    for (int i = 0; i < kCount; ++i) {
        CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT,
                      bytesOf(std::to_string(i))) == cn::SendResult::OK);
        CHECK(ta.send(0xB002u, 1, Protocol::PacketType::CHUNK_DATA,
                      bytesOf(std::to_string(i))) == cn::SendResult::OK);
        if (i < 15) {
            CHECK(tb.send(0xA001u, 0, Protocol::PacketType::CHAT,
                          bytesOf(std::to_string(i))) == cn::SendResult::OK);
        }
        net.advance(10);
    }

    net.runUntil(15000, [&] {
        return b_got_s0.size() == kCount && b_got_s1.size() == kCount && a_got_s0.size() == 15;
    });

    CHECK_EQ(b_got_s0.size(), size_t{kCount});
    CHECK_EQ(b_got_s1.size(), size_t{kCount});
    CHECK_EQ(a_got_s0.size(), size_t{15});

    for (int i = 0; i < kCount; ++i) {
        CHECK_EQ(b_got_s0[i], i);
        CHECK_EQ(b_got_s1[i], i);
    }
    for (int i = 0; i < 15; ++i)
        CHECK_EQ(a_got_s0[i], i);

    // Corrupted packets must have been detected and counted.
    CHECK(ta.stats().crc + tb.stats().crc > 0);
}

void testStage16BeyondWindowReorderingAndRestart()
{
    SimNetwork net;
    const auto a_ep = makeAddr("10.0.0.1", 5001);
    const auto b_ep = makeAddr("10.0.0.2", 5002);
    SimSocket sock_a(net, a_ep), sock_b(net, b_ep);
    Protocol::ReliableTransport ta(sock_a, 0xA001u, [&] { return net.nowMs(); });
    auto tb = std::make_unique<Protocol::ReliableTransport>(
        sock_b, 0xB002u, [&] { return net.nowMs(); });
    net.registerNode(&sock_a, &ta);
    net.registerNode(&sock_b, tb.get());

    bool a_est = false, b_est = false;
    std::vector<int> b_msgs;
    ta.set_callbacks({nullptr, [&](cn::PeerId) { a_est = true; }, nullptr});
    tb->set_callbacks({
        [&](cn::PeerId, cn::StreamId, cn::MessageType, const std::vector<uint8_t>& p) {
            b_msgs.push_back(std::stoi(std::string(p.begin(), p.end())));
        },
        [&](cn::PeerId) { b_est = true; },
        nullptr
    });

    ta.send_to_addr(netAddr("10.0.0.2", 5002), Protocol::PacketType::JOIN, {});
    net.runUntil(200, [&] { return a_est && b_est; });
    CHECK(a_est && b_est);
    // Let HELLO's ACK reach A so channel 0's full 32-slot window is available.
    net.advance(20);

    // Send 32 packets, hold back seq=2 (first CHAT), and deliver packets out of order.
    // Specifically delay packet with seq==2 by 700 ms, let others arrive immediately.
    net.setFilter([](uint64_t, const Protocol::EndpointAddr&, const Protocol::EndpointAddr&,
                     const std::vector<uint8_t>& raw) {
        SimNetwork::WireAction act;
        if (raw.size() >= Protocol::HEADER_SIZE && raw[3] == Protocol::PacketType::CHAT) {
            const uint32_t seq = Protocol::readU32(raw.data() + 28);
            if (seq == 2)
                act.drop = true; // force timeout/fast-retransmit recovery
        }
        return act;
    });

    for (int i = 0; i < 10; ++i) {
        CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT,
                      bytesOf(std::to_string(i))) == cn::SendResult::OK);
    }
    net.advance(20);
    // Packet 0 (seq=2) was dropped, packets 1..9 (seq=3..11) are buffered at B; nothing delivered yet!
    CHECK(b_msgs.empty());

    // Stop dropping so fast-retransmit / retransmission of seq=2 completes delivery in order.
    net.setFilter(nullptr);
    net.runUntil(2000, [&] { return b_msgs.size() == 10; });
    CHECK_EQ(b_msgs.size(), size_t{10});
    for (int i = 0; i < 10; ++i)
        CHECK_EQ(b_msgs[i], i);

    // Test peer restart on same IP:port -> REPLACED callback on A, new messages work.
    int a_replaced_count = 0;
    int a_est_count = 0;
    ta.set_callbacks({
        nullptr,
        [&](cn::PeerId) { ++a_est_count; },
        [&](cn::PeerId, cn::LinkFailReason r) {
            if (r == cn::LinkFailReason::REPLACED) ++a_replaced_count;
        }
    });

    // Replace B with a fresh peer instance (new random ID + sessions) at same address.
    SimSocket sock_b2(net, b_ep);
    std::vector<int> b2_msgs;
    bool b2_est = false;
    Protocol::ReliableTransport tb2(sock_b2, 0xB002u, [&] { return net.nowMs(); });
    tb2.set_callbacks({
        [&](cn::PeerId, cn::StreamId, cn::MessageType, const std::vector<uint8_t>& p) {
            b2_msgs.push_back(std::stoi(std::string(p.begin(), p.end())));
        },
        [&](cn::PeerId) { b2_est = true; },
        nullptr
    });
    net.registerNode(&sock_b2, &tb2);

    tb2.send_to_addr(netAddr("10.0.0.1", 5001), Protocol::PacketType::JOIN, {});
    net.runUntil(200, [&] { return b2_est && a_est_count == 1; });
    CHECK(b2_est);
    CHECK_EQ(a_replaced_count, 1);
    CHECK_EQ(a_est_count, 1);

    CHECK(ta.send(0xB002u, 0, Protocol::PacketType::CHAT, bytesOf("42")) == cn::SendResult::OK);
    net.runUntil(200, [&] { return b2_msgs.size() == 1; });
    CHECK_EQ(b2_msgs.size(), size_t{1});
    CHECK_EQ(b2_msgs[0], 42);
}

// ---- Stage 15 & 16: Real POSIX UDP sockets, background threads, 4-peer mesh ---------------

void testStage15RealSocketsFourPeers()
{
    constexpr int kPeers = 4;
    std::vector<std::unique_ptr<Protocol::ReliableTransport>> peers;
    std::vector<std::atomic<int>> received_counts(kPeers);
    std::vector<std::atomic<int>> est_counts(kPeers);

    for (int i = 0; i < kPeers; ++i) {
        received_counts[i].store(0);
        est_counts[i].store(0);
        auto t = std::make_unique<Protocol::ReliableTransport>();
        CHECK(t->bind(0, "127.0.0.1"));
        CHECK(t->boundPort() != 0);

        t->set_callbacks({
            [&, i](cn::PeerId, cn::StreamId, cn::MessageType, const std::vector<uint8_t>&) {
                received_counts[i].fetch_add(1);
            },
            [&, i](cn::PeerId) {
                est_counts[i].fetch_add(1);
            },
            nullptr
        });
        CHECK(t->start());
        peers.push_back(std::move(t));
    }

    // Establish links from peer 0 to peers 1, 2, 3 and between 1 <-> 2.
    const std::pair<int, int> links[] = {{0, 1}, {0, 2}, {0, 3}, {1, 2}};
    for (const auto& lp : links) {
        const cn::NetAddress dst{"127.0.0.1", peers[lp.second]->boundPort()};
        CHECK(peers[lp.first]->send_to_addr(dst, Protocol::PacketType::JOIN, {}) ==
              cn::SendResult::OK);
    }

    // Wait while main thread does no polling (background threads drive everything).
    for (int w = 0; w < 100; ++w) {
        if (est_counts[0].load() == 3 && est_counts[1].load() == 2 &&
            est_counts[2].load() == 2 && est_counts[3].load() == 1) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_EQ(est_counts[0].load(), 3);
    CHECK_EQ(est_counts[1].load(), 2);
    CHECK_EQ(est_counts[2].load(), 2);
    CHECK_EQ(est_counts[3].load(), 1);

    // Send max-payload (1152 byte) messages on stream 1 and chat on stream 0 simultaneously.
    const std::vector<uint8_t> bulk(Protocol::MAX_PAYLOAD, 0x55);
    for (int p = 1; p <= 3; ++p) {
        CHECK(peers[0]->send(peers[p]->local_id(), 0, Protocol::PacketType::CHAT, bytesOf("hi")) ==
              cn::SendResult::OK);
        CHECK(peers[0]->send(peers[p]->local_id(), 1, Protocol::PacketType::CHUNK_DATA, bulk) ==
              cn::SendResult::OK);
    }

    for (int w = 0; w < 100; ++w) {
        if (received_counts[1].load() == 2 && received_counts[2].load() == 2 &&
            received_counts[3].load() == 2) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_EQ(received_counts[1].load(), 2);
    CHECK_EQ(received_counts[2].load(), 2);
    CHECK_EQ(received_counts[3].load(), 2);

    // Stop peer 3; healthy peers (0, 1, 2) must keep communicating without blocking.
    peers[3]->stop();
    CHECK(peers[1]->send(peers[2]->local_id(), 0, Protocol::PacketType::CHAT, bytesOf("alive")) ==
          cn::SendResult::OK);
    for (int w = 0; w < 50 && received_counts[2].load() < 3; ++w)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK_EQ(received_counts[2].load(), 3);

    for (auto& t : peers)
        t->stop();
}

} // namespace

int main()
{
    testStage14ApiContract();
    testStage13CancelQueuedAndRetryExhaustion();
    testStage16FaultInjectionAndHandshakeLoss();
    testStage16BeyondWindowReorderingAndRestart();
    testStage15RealSocketsFourPeers();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All RUDP Stage 13, 14, 15, and 16 integration tests passed.\n";
    return 0;
}
