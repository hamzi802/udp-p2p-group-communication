// channel.h -- Stage 6 per-stream reliable sequence state and 32-bit serial arithmetic
// (protocol.md sections 5, 7, 9.1).
#ifndef CHANNEL_H
#define CHANNEL_H

#include <cstdint>

#include "packet.h"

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

enum class ReceiveSeqStatus {
    Duplicate,  // seq < recv_next
    InWindow,   // recv_next <= seq < recv_next + WINDOW_MAX
    OutOfWindow // seq >= recv_next + WINDOW_MAX
};

// Independent reliable sequence state for one (link incarnation, stream).
// First reliable sequence number in each direction is 1.
struct ChannelState {
    // Sending direction
    uint32_t send_una    = 1;           // oldest unacknowledged reliable seq
    uint32_t send_next   = 1;           // next reliable seq to assign
    uint16_t peer_window = WINDOW_MAX;  // peer's advertised free reorder slots (0..32)

    // Receiving direction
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
};

} // namespace Protocol

#endif
