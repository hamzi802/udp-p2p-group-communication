// transport.h -- Stages 13-15 ReliableTransport implementing cn::ITransport with
// non-blocking event loop, optional background worker thread, and deterministic
// step() support for fault-injection testing (protocol.md sections 9 & 10).
#ifndef RUDP_TRANSPORT_H
#define RUDP_TRANSPORT_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "common/transport.hpp"
#include "handshake.h"
#include "session.h"
#include "socket.h"
#include "validation.h"

namespace Protocol {

// Thread-safety and callback execution rules (steps.md Stage 14):
// - All public methods are thread-safe and guarded by an internal mutex.
// - Callbacks (`on_message`, `on_link_established`, `on_link_failed`) are always
//   dispatched AFTER releasing the internal mutex, so callbacks may safely invoke
//   `send()`, `cancel_queued()`, or `disconnect_peer()` without deadlocking.
// - Callbacks must still remain non-blocking (queue heavy work elsewhere) so the
//   receive/timer loop stays responsive.
class ReliableTransport : public cn::ITransport {
public:
    using ClockFn = std::function<uint64_t()>;

    // Default constructor owns a PosixUdpSocket and uses steady_clock.
    ReliableTransport();

    // Test constructor using an injected socket (and optional deterministic clock).
    explicit ReliableTransport(IDatagramSocket& socket,
                               uint32_t local_id = 0,
                               ClockFn clock_fn = nullptr);

    ~ReliableTransport() override;

    ReliableTransport(const ReliableTransport&) = delete;
    ReliableTransport& operator=(const ReliableTransport&) = delete;

    // Binds the owned PosixUdpSocket to `port` (pass 0 for ephemeral port).
    bool bind(uint16_t port, const std::string& bind_ip = "0.0.0.0");
    uint16_t boundPort() const;
    int socketFd() const;

    // Starts/stops the background poll()+timer receiver thread (Stage 15).
    // Callers using an external single-threaded event loop may skip start() and
    // call pollOnce() directly instead.
    bool start();
    void stop();
    bool isRunning() const { return running_.load(); }

    // Runs one non-blocking or bounded-wait (up to `timeout_ms`) event-loop cycle:
    // polls the socket, drains datagrams, advances timers, flushes sends, and
    // dispatches callbacks.
    void pollOnce(int timeout_ms = 0);

    // Deterministic single-step driver using an explicit timestamp `now_ms`.
    void step(uint64_t now_ms);

    // ---- cn::ITransport contract (Stage 14) -------------------------------------------------

    cn::PeerId local_id() const override;

    cn::SendResult send(cn::PeerId peer,
                        cn::StreamId stream,
                        cn::MessageType type,
                        const std::vector<uint8_t>& payload) override;

    cn::SendResult send_unreliable(cn::PeerId peer,
                                   cn::MessageType type,
                                   const std::vector<uint8_t>& payload) override;

    cn::SendResult send_to_addr(const cn::NetAddress& addr,
                                cn::MessageType type,
                                const std::vector<uint8_t>& payload) override;

    size_t cancel_queued(cn::PeerId peer, cn::StreamId stream) override;

    void set_callbacks(cn::TransportCallbacks callbacks) override;

    // ---- Stage 13 & diagnostics -------------------------------------------------------------

    // Tears down an established link cleanly with reason LEFT (fires on_link_failed once).
    bool disconnect_peer(cn::PeerId peer);

    ValidationCounters stats() const;
    uint64_t localSession() const;
    bool hasAliveLink(cn::PeerId peer) const;
    bool linkAddress(cn::PeerId peer, cn::NetAddress& out_addr) const;
    bool linkSession(cn::PeerId peer, uint64_t& out_remote_session) const;

private:
    struct PendingCallbacks {
        struct Msg {
            cn::PeerId peer = 0;
            cn::StreamId stream = 0;
            cn::MessageType type = 0;
            std::vector<uint8_t> payload;
        };
        struct Fail {
            cn::PeerId peer = 0;
            cn::LinkFailReason reason = cn::LinkFailReason::RETRIES_EXHAUSTED;
        };
        std::vector<cn::PeerId> established;
        std::vector<Fail>       failed;
        std::vector<Msg>        messages;
    };

    uint64_t nowMs() const;
    bool sendEncodedLocked(const EndpointAddr& dst, const Packet& pkt);
    void drainIncomingLocked(uint64_t now_ms, PendingCallbacks& events);
    void processTimersAndFlushLocked(uint64_t now_ms, PendingCallbacks& events);
    int computePollTimeoutMsLocked(uint64_t now_ms, int max_wait_ms) const;
    void dispatchCallbacks(const PendingCallbacks& events);
    void wakeWorker();
    void workerLoop();

    std::unique_ptr<PosixUdpSocket> owned_socket_;
    IDatagramSocket* socket_ = nullptr;
    ClockFn clock_fn_;

    mutable std::mutex mu_;
    SessionTable sessions_;
    HandshakeManager handshake_;
    ValidationCounters counters_{};
    cn::TransportCallbacks callbacks_{};

    int pipe_fds_[2] = {-1, -1};
    std::atomic<bool> running_{false};
    std::thread worker_thread_;
};

} // namespace Protocol

#endif
