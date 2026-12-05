#include "channel.h"

namespace Protocol {

void ChannelState::reset()
{
    send_una    = 1;
    send_next   = 1;
    peer_window = WINDOW_MAX;
    recv_next   = 1;
}

uint32_t ChannelState::allocateSendSeq()
{
    uint32_t seq = send_next++;
    if (seq == 0) {
        // Sequence 0 is reserved for unreliable packets; skip 0 on wraparound.
        seq = send_next++;
    }
    return seq;
}

bool ChannelState::isAckValid(uint32_t ack, uint32_t sack) const
{
    // send_una <= ack <= send_next in serial arithmetic.
    if (seqBefore(ack, send_una) || seqAfter(ack, send_next))
        return false;

    // Bit 31 is already forbidden by stateless validation; check bits 0..30.
    if ((sack & 0x80000000u) != 0)
        return false;

    for (uint32_t i = 0; i < 31; ++i) {
        if ((sack & (1u << i)) != 0) {
            const uint32_t sacked_seq = ack + 1u + i;
            // SACKed packet must already have been sent (strictly before send_next).
            if (!seqBefore(sacked_seq, send_next))
                return false;
        }
    }
    return true;
}

ReceiveSeqStatus ChannelState::classifyReceiveSeq(uint32_t seq) const
{
    if (seqBefore(seq, recv_next))
        return ReceiveSeqStatus::Duplicate;

    const uint32_t window_end = recv_next + WINDOW_MAX;
    if (seqBefore(seq, window_end))
        return ReceiveSeqStatus::InWindow;

    return ReceiveSeqStatus::OutOfWindow;
}

} // namespace Protocol
