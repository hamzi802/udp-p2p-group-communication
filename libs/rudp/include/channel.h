// channel.h -- Stages 6-12 per-stream reliable sequence state, 32-bit serial arithmetic,
// 32-slot receive reorder window, ACK/SACK generation & processing, 256-slot bounded
// outgoing queue with sliding window, fast retransmit, and zero-window probing
// (protocol.md sections 5, 7, 9).
#ifndef CHANNEL_H
#define CHANNEL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "packet.h"
#include "reliability.h"

namespace Protocol {

// 32-bit serial-number comparisons (protocol.md section 9.1):
// a < b iff (int32_t)(a - b) < 0. Safe for window << 2^31 across UINT32_MAX wraparound.
inline bool seqBefore(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b) < 0;
}

inline bool seqAtOrBefore(uint32_t a, uint32_t b)
{
    return a == b || seqBefore(a, b);
}

inline bool seqAfter(uint32_t a, uint32_t b)
{
    return seqBefore(b, a);
}

inline uint32_t nextReliableSeq(uint32_t seq)
{
    uint32_t next = seq + 1u;
    return (next == 0u) ? 1u : next;
}

enum class ReceiveSeqStatus {
    Duplicate,  // seq < recv_next
    InWindow,   // recv_next <= seq < recv_next + WINDOW_MAX
    OutOfWindow // seq >= recv_next + WINDOW_MAX
};

enum class ReceivePacketResult {
    Accepted,    // Buffered or delivered; caller MUST send an ACK
    Duplicate,   // Already received/delivered; payload discarded, caller MUST re-ACK
    OutOfWindow  // Outside [recv_next, recv_next + 31]; drop silently (E_SEQ_WINDOW)
};

enum class EnqueueResult {
    Ok,
    PayloadTooLarge, // > MAX_PAYLOAD (1152)
    QueueFull        // >= SEND_QUEUE_MAX (256)
};

struct ReceivedMessage {
    uint8_t type = 0;
    std::vector<uint8_t> payload;
};

struct QueuedMessage {
    uint8_t type = 0;
    std::vector<uint8_t> payload;
};

struct InFlightPacket {
    uint32_t seq           = 0;
    uint8_t  type          = 0;
    std::vector<uint8_t> payload;
    uint64_t sent_at_ms    = 0;  // original transmission timestamp (RTT sample)
    uint64_t last_sent_ms  = 0;  // most recent send/retransmit timestamp (RTO timer)
    uint8_t  retries       = 0;
    bool     retransmitted = false;
    bool     sacked        = false;
    bool     fast_retx     = false;
};

struct AckFields {
    uint32_t ack    = 1;
    uint32_t sack   = 0;
    uint16_t window = WINDOW_MAX;
};

// Independent reliable sequence, receive-window, and send-window state for one
// (link incarnation, stream). First reliable sequence number in each direction is 1.
class ChannelState {
public:
    // Sequence & flow-control state (public for inspection and Stage 4/5 integration)
    uint32_t send_una    = 1;           // oldest unacknowledged reliable seq
    uint32_t send_next   = 1;           // next reliable seq to assign
    uint16_t peer_window = WINDOW_MAX;  // peer's advertised free reorder slots (0..32)
    uint32_t recv_next   = 1;           // next expected reliable seq

    void reset();

    // Allocates the next reliable sequence number (>= 1, skipping 0 on 32-bit wrap).
    uint32_t allocateSendSeq();

    // Stateful step 13 (protocol.md section 7):
    // Validates `ack` in [send_una, send_next] and checks every set `sack` bit
    // refers to a sequence number already sent (< send_next).
    bool isAckValid(uint32_t ack, uint32_t sack) const;

    // Stateful step 14 (protocol.md section 7):
    // Classifies an incoming reliable `seq` against [recv_next, recv_next + WINDOW_MAX - 1].
    ReceiveSeqStatus classifyReceiveSeq(uint32_t seq) const;

    // ---- Stage 7: Receive window & ordered delivery -----------------------------------------

    ReceivePacketResult onReliableReceive(uint32_t seq,
                                          uint8_t type,
                                          const uint8_t* payload,
                                          size_t payload_len,
                                          std::vector<ReceivedMessage>& out_delivered);

    size_t bufferedOutOfOrderCount() const { return buffered_count_; }

    // ---- Stage 8, 10, 11, 12: ACK/SACK, RTT sampling, fast retransmit & probing -------------

    AckFields buildAckFields() const;

    bool processAck(uint32_t ack,
                    uint32_t sack,
                    uint16_t advertised_window,
                    uint32_t* newly_sacked_out = nullptr);

    // Full ACK handler for Stages 10-12: updates RTT estimator (Karn's rule),
    // manages zero-window probing state, and triggers fast retransmit (FAST_RETX_DUP = 3).
    bool processAckWithRecovery(uint32_t ack,
                                uint32_t sack,
                                uint16_t advertised_window,
                                uint64_t now_ms,
                                RttEstimator& rtt,
                                std::vector<const InFlightPacket*>& out_fast_retransmits,
                                uint32_t* newly_sacked_out = nullptr);

    bool isZeroWindowProbing() const { return zero_window_probing_; }
    bool isProbeDue(uint64_t now_ms) const;
    uint64_t nextProbeAtMs() const { return next_probe_ms_; }
    void scheduleNextProbe(uint64_t now_ms, uint64_t rto_ms);

    // ---- Stage 9: Bounded send queue & sliding window ---------------------------------------

    EnqueueResult enqueueSend(uint8_t type, std::vector<uint8_t> payload);

    uint16_t effectiveWindow() const;
    size_t sendQueueSize() const { return send_queue_.size(); }
    size_t inFlightSpan() const { return in_flight_.size(); }
    size_t unackedInFlightCount() const;

    bool canSendNext() const;

    const InFlightPacket* popNextToTransmit(uint64_t now_ms);

    const std::deque<InFlightPacket>& inFlight() const { return in_flight_; }
    std::deque<InFlightPacket>& inFlight() { return in_flight_; }

    // Cancels unsent queued messages only (Stage 13 preview; in-flight stay intact).
    size_t cancelQueued();

private:
    bool processAckInternal(uint32_t ack,
                            uint32_t sack,
                            uint16_t advertised_window,
                            uint64_t now_ms,
                            uint64_t rto_ms,
                            RttEstimator* rtt,
                            std::vector<const InFlightPacket*>* out_fast_retransmits,
                            uint32_t* newly_sacked_out);

    struct ReceiveSlot {
        bool occupied = false;
        uint8_t type  = 0;
        std::vector<uint8_t> payload;
    };

    std::array<ReceiveSlot, WINDOW_MAX> receive_window_{};
    size_t recv_head_      = 0;
    size_t buffered_count_ = 0;

    bool     zero_window_probing_ = false;
    uint64_t next_probe_ms_       = 0;

    std::deque<QueuedMessage>  send_queue_;
    std::deque<InFlightPacket> in_flight_;
};

} // namespace Protocol

#endif
