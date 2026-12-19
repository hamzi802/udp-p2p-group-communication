#include "transport.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <limits>
#include <poll.h>
#include <unistd.h>

#include "protocol.h"

namespace Protocol {

namespace {

constexpr size_t kMaxDatagramsPerTick = 64;

uint64_t steadyNowMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void setNonBlockingFd(int fd)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

} // namespace

ReliableTransport::ReliableTransport()
    : owned_socket_(std::make_unique<PosixUdpSocket>()),
      socket_(owned_socket_.get()),
      clock_fn_(steadyNowMs),
      sessions_(),
      handshake_(sessions_)
{
}

ReliableTransport::ReliableTransport(IDatagramSocket& socket,
                                     uint32_t local_id,
                                     ClockFn clock_fn)
    : socket_(&socket),
      clock_fn_(clock_fn ? std::move(clock_fn) : steadyNowMs),
      sessions_(local_id),
      handshake_(sessions_)
{
}

ReliableTransport::~ReliableTransport()
{
    stop();
    if (owned_socket_)
        owned_socket_->closeSocket();
}

uint64_t ReliableTransport::nowMs() const
{
    return clock_fn_();
}

bool ReliableTransport::bind(uint16_t port, const std::string& bind_ip)
{
    if (!owned_socket_)
        return false;
    std::lock_guard<std::mutex> lock(mu_);
    return owned_socket_->bindPort(port, bind_ip);
}

uint16_t ReliableTransport::boundPort() const
{
    if (!owned_socket_)
        return 0;
    std::lock_guard<std::mutex> lock(mu_);
    return owned_socket_->boundPort();
}

int ReliableTransport::socketFd() const
{
    return (socket_ != nullptr) ? socket_->fd() : -1;
}

bool ReliableTransport::start()
{
    if (running_.load())
        return true;

    if (socket_ == nullptr || socket_->fd() < 0)
        return false;

    if (::pipe(pipe_fds_) != 0) {
        pipe_fds_[0] = -1;
        pipe_fds_[1] = -1;
        return false;
    }
    setNonBlockingFd(pipe_fds_[0]);
    setNonBlockingFd(pipe_fds_[1]);

    running_.store(true);
    worker_thread_ = std::thread(&ReliableTransport::workerLoop, this);
    return true;
}

void ReliableTransport::stop()
{
    if (running_.exchange(false)) {
        wakeWorker();
        if (worker_thread_.joinable())
            worker_thread_.join();
    }

    if (pipe_fds_[0] >= 0) {
        ::close(pipe_fds_[0]);
        pipe_fds_[0] = -1;
    }
    if (pipe_fds_[1] >= 0) {
        ::close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }
}

void ReliableTransport::wakeWorker()
{
    if (pipe_fds_[1] >= 0) {
        const uint8_t b = 1;
        const ssize_t ignored = ::write(pipe_fds_[1], &b, 1);
        (void)ignored;
    }
}

void ReliableTransport::workerLoop()
{
    while (running_.load()) {
        int wait_ms = 50;
        {
            std::lock_guard<std::mutex> lock(mu_);
            wait_ms = computePollTimeoutMsLocked(nowMs(), 50);
        }

        pollfd fds[2]{};
        fds[0].fd     = socket_->fd();
        fds[0].events = POLLIN;
        fds[1].fd     = pipe_fds_[0];
        fds[1].events = POLLIN;

        const int ready = ::poll(fds, 2, wait_ms);
        if (ready < 0 && errno == EINTR)
            continue;

        if (fds[1].revents & POLLIN) {
            uint8_t drain[64];
            while (::read(pipe_fds_[0], drain, sizeof(drain)) > 0) {}
        }

        if (!running_.load())
            break;

        step(nowMs());
    }
}

void ReliableTransport::pollOnce(int timeout_ms)
{
    const int fd = socketFd();
    if (timeout_ms > 0 && fd >= 0) {
        int wait_ms = timeout_ms;
        {
            std::lock_guard<std::mutex> lock(mu_);
            wait_ms = computePollTimeoutMsLocked(nowMs(), timeout_ms);
        }
        pollfd pfd{fd, POLLIN, 0};
        const int ready = ::poll(&pfd, 1, wait_ms);
        if (ready < 0 && errno != EINTR)
            return;
    }
    step(nowMs());
}

void ReliableTransport::step(uint64_t now_ms)
{
    PendingCallbacks events;
    {
        std::lock_guard<std::mutex> lock(mu_);
        drainIncomingLocked(now_ms, events);
        processTimersAndFlushLocked(now_ms, events);
    }
    dispatchCallbacks(events);
}

bool ReliableTransport::sendEncodedLocked(const EndpointAddr& dst, const Packet& pkt)
{
    if (socket_ == nullptr)
        return false;

    uint8_t buffer[MAX_DATAGRAM];
    size_t len = 0;
    if (encodePacket(pkt, buffer, sizeof(buffer), len) != EncodeResult::Ok)
        return false;

    return socket_->sendTo(dst, buffer, len);
}

void ReliableTransport::drainIncomingLocked(uint64_t now_ms, PendingCallbacks& events)
{
    if (socket_ == nullptr)
        return;

    uint8_t buffer[RECV_BUFFER];
    for (size_t count = 0; count < kMaxDatagramsPerTick; ++count) {
        EndpointAddr src_addr{};
        const ssize_t n = socket_->recvFrom(buffer, sizeof(buffer), src_addr);
        if (n < 0)
            break; // empty queue (-1) or socket error (-2)

        ParsedDatagram dgram;
        if (parseHeader(buffer, static_cast<size_t>(n), dgram, &counters_) != ParseResult::Ok)
            continue; // invalid packets are dropped silently and counted

        const uint8_t type = dgram.header.type;
        if (type == PacketType::JOIN || type == PacketType::WELCOME || type == PacketType::HELLO) {
            Packet reply;
            HandshakeEvents hs_ev;
            const HandshakeAction act =
                handshake_.handlePacket(dgram, src_addr, now_ms, reply, hs_ev, &counters_);

            if (hs_ev.established) {
                if (hs_ev.replaced_old_link) {
                    events.failed.push_back({hs_ev.peer_id, cn::LinkFailReason::REPLACED});
                }
                events.established.push_back(hs_ev.peer_id);
            }
            if (act != HandshakeAction::None)
                sendEncodedLocked(src_addr, reply);
            continue;
        }

        PeerLink* link = nullptr;
        if (sessions_.acceptPacket(dgram, src_addr, now_ms, &counters_, &link) != AcceptResult::Ok ||
            link == nullptr) {
            continue;
        }

        const uint32_t my_id = sessions_.localId();

        if ((dgram.header.flags & Flag::ACK_VALID) != 0) {
            std::vector<Packet> ack_replies;
            link->handleIncomingAck(my_id, dgram, now_ms, ack_replies);
            for (const auto& out : ack_replies)
                sendEncodedLocked(link->address, out);
        }

        if ((dgram.header.flags & Flag::RELIABLE) != 0) {
            std::vector<ReceivedMessage> delivered;
            Packet ack_pkt;
            bool should_ack = false;
            link->handleReliableData(my_id, dgram, delivered, ack_pkt, should_ack);
            if (should_ack)
                sendEncodedLocked(link->address, ack_pkt);

            for (auto& m : delivered) {
                events.messages.push_back({
                    link->peer_id,
                    dgram.header.stream,
                    m.type,
                    std::move(m.payload)
                });
            }
        } else if (type != PacketType::ACK) {
            // Unreliable application message (e.g., HEARTBEAT).
            std::vector<uint8_t> copy;
            if (dgram.payload != nullptr && dgram.payload_size > 0)
                copy.assign(dgram.payload, dgram.payload + dgram.payload_size);
            events.messages.push_back({
                link->peer_id,
                dgram.header.stream,
                type,
                std::move(copy)
            });
        }
    }
}

void ReliableTransport::processTimersAndFlushLocked(uint64_t now_ms, PendingCallbacks& events)
{
    handshake_.expirePending(now_ms);
    const uint32_t my_id = sessions_.localId();

    for (auto& kv : sessions_.links()) {
        PeerLink& link = kv.second;
        if (link.status != LinkStatus::Alive)
            continue;

        std::vector<Packet> timer_pkts;
        bool link_failed = false;
        link.pollTimers(my_id, now_ms, timer_pkts, link_failed);
        if (link_failed) {
            events.failed.push_back({link.peer_id, cn::LinkFailReason::RETRIES_EXHAUSTED});
            continue;
        }

        for (const auto& p : timer_pkts)
            sendEncodedLocked(link.address, p);

        Packet queued_pkt;
        while (link.popNextPacketToSend(my_id, now_ms, queued_pkt))
            sendEncodedLocked(link.address, queued_pkt);
    }
}

int ReliableTransport::computePollTimeoutMsLocked(uint64_t now_ms, int max_wait_ms) const
{
    if (max_wait_ms <= 0)
        return 0;

    uint64_t earliest = std::numeric_limits<uint64_t>::max();
    for (const auto& kv : sessions_.links()) {
        const uint64_t d = kv.second.nextTimerDeadlineMs();
        if (d < earliest)
            earliest = d;
    }

    if (earliest == std::numeric_limits<uint64_t>::max())
        return max_wait_ms;

    if (earliest <= now_ms)
        return 0;

    const uint64_t delta = earliest - now_ms;
    return static_cast<int>(std::min<uint64_t>(delta, static_cast<uint64_t>(max_wait_ms)));
}

void ReliableTransport::dispatchCallbacks(const PendingCallbacks& events)
{
    cn::TransportCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cb = callbacks_;
    }

    if (cb.on_link_failed) {
        for (const auto& f : events.failed)
            cb.on_link_failed(f.peer, f.reason);
    }
    if (cb.on_link_established) {
        for (const auto peer : events.established)
            cb.on_link_established(peer);
    }
    if (cb.on_message) {
        for (const auto& m : events.messages)
            cb.on_message(m.peer, m.stream, m.type, m.payload);
    }
}

cn::PeerId ReliableTransport::local_id() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return sessions_.localId();
}

cn::SendResult ReliableTransport::send(cn::PeerId peer,
                                       cn::StreamId stream,
                                       cn::MessageType type,
                                       const std::vector<uint8_t>& payload)
{
    if (stream > 1)
        return cn::SendResult::BAD_TYPE;

    const MessageTypeSpec* spec = lookupMessageType(type);
    const uint8_t stream_bit = (stream == 0) ? STREAM_0_MASK : STREAM_1_MASK;
    if (spec == nullptr || !spec->reliable || (spec->stream_mask & stream_bit) == 0)
        return cn::SendResult::BAD_TYPE;

    if (payload.size() > MAX_PAYLOAD)
        return cn::SendResult::PAYLOAD_TOO_LARGE;

    {
        std::lock_guard<std::mutex> lock(mu_);
        PeerLink* link = sessions_.findLink(peer);
        if (link == nullptr)
            return cn::SendResult::PEER_UNKNOWN;
        if (link->status != LinkStatus::Alive)
            return cn::SendResult::LINK_FAILED;

        const EnqueueResult res = link->channels[stream].enqueueSend(type, payload);
        if (res == EnqueueResult::PayloadTooLarge)
            return cn::SendResult::PAYLOAD_TOO_LARGE;
        if (res == EnqueueResult::QueueFull)
            return cn::SendResult::QUEUE_FULL;

        const uint64_t now_ms = nowMs();
        const uint32_t my_id  = sessions_.localId();
        Packet out;
        while (link->popNextPacketToSend(my_id, now_ms, out))
            sendEncodedLocked(link->address, out);
    }

    wakeWorker();
    return cn::SendResult::OK;
}

cn::SendResult ReliableTransport::send_unreliable(cn::PeerId peer,
                                                  cn::MessageType type,
                                                  const std::vector<uint8_t>& payload)
{
    const MessageTypeSpec* spec = lookupMessageType(type);
    if (spec == nullptr || spec->reliable ||
        type == PacketType::ACK || type == PacketType::JOIN || type == PacketType::WELCOME) {
        return cn::SendResult::BAD_TYPE;
    }

    if (payload.size() > MAX_PAYLOAD)
        return cn::SendResult::PAYLOAD_TOO_LARGE;

    std::lock_guard<std::mutex> lock(mu_);
    const PeerLink* link = sessions_.findLink(peer);
    if (link == nullptr)
        return cn::SendResult::PEER_UNKNOWN;
    if (link->status != LinkStatus::Alive)
        return cn::SendResult::LINK_FAILED;

    Packet pkt;
    pkt.header.type             = type;
    pkt.header.flags            = 0;
    pkt.header.stream           = 0;
    pkt.header.window           = 0;
    pkt.header.sender_id        = sessions_.localId();
    pkt.header.sender_session   = link->local_session;
    pkt.header.receiver_session = link->remote_session;
    pkt.header.seq              = 0;
    pkt.header.ack              = 0;
    pkt.header.sack             = 0;
    pkt.payload                 = payload;
    pkt.header.payload_len      = static_cast<uint16_t>(pkt.payload.size());

    sendEncodedLocked(link->address, pkt);
    return cn::SendResult::OK;
}

cn::SendResult ReliableTransport::send_to_addr(const cn::NetAddress& addr,
                                               cn::MessageType type,
                                               const std::vector<uint8_t>& payload)
{
    if (type != PacketType::JOIN)
        return cn::SendResult::BAD_TYPE;

    if (payload.size() > MAX_PAYLOAD)
        return cn::SendResult::PAYLOAD_TOO_LARGE;

    EndpointAddr ep{};
    if (addr.port == 0 || !EndpointAddr::fromIPv4Port(addr.ip, addr.port, ep))
        return cn::SendResult::BAD_TYPE;

    std::lock_guard<std::mutex> lock(mu_);
    const Packet join = handshake_.buildJoin(ep, nowMs(), payload);
    sendEncodedLocked(ep, join);
    return cn::SendResult::OK;
}

size_t ReliableTransport::cancel_queued(cn::PeerId peer, cn::StreamId stream)
{
    if (stream > 1)
        return 0;

    std::lock_guard<std::mutex> lock(mu_);
    PeerLink* link = sessions_.findLink(peer);
    if (link == nullptr || link->status != LinkStatus::Alive)
        return 0;

    return link->channels[stream].cancelQueued();
}

void ReliableTransport::set_callbacks(cn::TransportCallbacks callbacks)
{
    std::lock_guard<std::mutex> lock(mu_);
    callbacks_ = std::move(callbacks);
}

bool ReliableTransport::disconnect_peer(cn::PeerId peer)
{
    PendingCallbacks events;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!sessions_.markLinkFailed(peer, cn::LinkFailReason::LEFT))
            return false;
        events.failed.push_back({peer, cn::LinkFailReason::LEFT});
    }
    dispatchCallbacks(events);
    return true;
}

ValidationCounters ReliableTransport::stats() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return counters_;
}

uint64_t ReliableTransport::localSession() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return sessions_.localSessionTag();
}

bool ReliableTransport::hasAliveLink(cn::PeerId peer) const
{
    std::lock_guard<std::mutex> lock(mu_);
    const PeerLink* link = sessions_.findLink(peer);
    return link != nullptr && link->status == LinkStatus::Alive;
}

bool ReliableTransport::linkAddress(cn::PeerId peer, cn::NetAddress& out_addr) const
{
    std::lock_guard<std::mutex> lock(mu_);
    const PeerLink* link = sessions_.findLink(peer);
    if (link == nullptr || link->status != LinkStatus::Alive)
        return false;

    char ip_buf[INET_ADDRSTRLEN]{};
    in_addr a{};
    a.s_addr = link->address.ip_be;
    if (::inet_ntop(AF_INET, &a, ip_buf, sizeof(ip_buf)) == nullptr)
        return false;

    out_addr.ip   = ip_buf;
    out_addr.port = ntohs(link->address.port_be);
    return true;
}

bool ReliableTransport::linkSession(cn::PeerId peer, uint64_t& out_remote_session) const
{
    std::lock_guard<std::mutex> lock(mu_);
    const PeerLink* link = sessions_.findLink(peer);
    if (link == nullptr || link->status != LinkStatus::Alive)
        return false;
    out_remote_session = link->remote_session;
    return true;
}

} // namespace Protocol
