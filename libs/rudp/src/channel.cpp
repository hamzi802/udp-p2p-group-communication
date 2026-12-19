#include "channel.h"

#include <algorithm>

namespace Protocol {

void ChannelState::reset()
{
    send_una    = 1;
    send_next   = 1;
    peer_window = WINDOW_MAX;
    recv_next   = 1;

    for (auto& slot : receive_window_) {
        slot.occupied = false;
        slot.type = 0;
        slot.payload.clear();
    }
    recv_head_      = 0;
    buffered_count_ = 0;

    zero_window_probing_ = false;
    next_probe_ms_       = 0;

    send_queue_.clear();
    in_flight_.clear();
}

uint32_t ChannelState::allocateSendSeq()
{
    const uint32_t seq = send_next;
    send_next = nextReliableSeq(send_next);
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

ReceivePacketResult ChannelState::onReliableReceive(uint32_t seq,
                                                    uint8_t type,
                                                    const uint8_t* payload,
                                                    size_t payload_len,
                                                    std::vector<ReceivedMessage>& out_delivered)
{
    const ReceiveSeqStatus status = classifyReceiveSeq(seq);
    if (status == ReceiveSeqStatus::Duplicate)
        return ReceivePacketResult::Duplicate;
    if (status == ReceiveSeqStatus::OutOfWindow)
        return ReceivePacketResult::OutOfWindow;

    const uint32_t offset = seq - recv_next;
    const size_t idx = (recv_head_ + offset) % WINDOW_MAX;
    ReceiveSlot& slot = receive_window_[idx];

    if (slot.occupied)
        return ReceivePacketResult::Duplicate;

    slot.occupied = true;
    slot.type = type;
    if (payload != nullptr && payload_len > 0) {
        slot.payload.assign(payload, payload + payload_len);
    } else {
        slot.payload.clear();
    }
    ++buffered_count_;

    // Drain consecutive buffered packets starting at recv_next.
    while (receive_window_[recv_head_].occupied) {
        ReceiveSlot& head_slot = receive_window_[recv_head_];
        ReceivedMessage msg;
        msg.type = head_slot.type;
        msg.payload = std::move(head_slot.payload);
        out_delivered.push_back(std::move(msg));

        head_slot.occupied = false;
        head_slot.type = 0;
        head_slot.payload.clear();
        --buffered_count_;

        recv_head_ = (recv_head_ + 1) % WINDOW_MAX;
        recv_next = nextReliableSeq(recv_next);
    }

    return ReceivePacketResult::Accepted;
}

AckFields ChannelState::buildAckFields() const
{
    AckFields fields;
    fields.ack = recv_next;
    fields.sack = 0;

    // Bits 0..30 map to offsets 1..31 ahead of recv_next (bit 31 stays 0).
    for (uint32_t i = 0; i < 31; ++i) {
        const size_t idx = (recv_head_ + 1u + i) % WINDOW_MAX;
        if (receive_window_[idx].occupied)
            fields.sack |= (1u << i);
    }

    const size_t free_slots = (buffered_count_ < WINDOW_MAX) ? (WINDOW_MAX - buffered_count_) : 0;
    fields.window = static_cast<uint16_t>(free_slots);
    return fields;
}

bool ChannelState::processAckInternal(uint32_t ack,
                                        uint32_t sack,
                                        uint16_t advertised_window,
                                        uint64_t now_ms,
                                        uint64_t rto_ms,
                                        RttEstimator* rtt,
                                        std::vector<const InFlightPacket*>* out_fast_retransmits,
                                        uint32_t* newly_sacked_out)
{
    if (!isAckValid(ack, sack))
        return false;

    bool have_rtt_sample = false;
    uint64_t best_sent_at_ms = 0;
    auto considerRtt = [&](const InFlightPacket& pkt) {
        // Karn's rule: only sample packets that were never retransmitted.
        if (rtt != nullptr && !pkt.retransmitted && now_ms >= pkt.sent_at_ms) {
            if (!have_rtt_sample || pkt.sent_at_ms > best_sent_at_ms) {
                have_rtt_sample = true;
                best_sent_at_ms = pkt.sent_at_ms;
            }
        }
    };

    // 1. Free cumulatively acknowledged packets (< ack) from the front of in_flight_.
    while (!in_flight_.empty() && seqBefore(in_flight_.front().seq, ack)) {
        if (!in_flight_.front().sacked)
            considerRtt(in_flight_.front());
        in_flight_.pop_front();
    }
    if (seqAfter(ack, send_una))
        send_una = ack;

    // 2. Mark selectively acknowledged packets via the 31-bit SACK bitmap.
    uint32_t newly_sacked = 0;
    if (sack != 0) {
        for (auto& pkt : in_flight_) {
            if (!seqAfter(pkt.seq, ack))
                continue;
            const uint32_t diff = pkt.seq - ack;
            if (diff >= 1 && diff <= 31 && (sack & (1u << (diff - 1))) != 0) {
                if (!pkt.sacked) {
                    considerRtt(pkt);
                    pkt.sacked = true;
                    pkt.payload.clear(); // free payload memory once SACKed
                    ++newly_sacked;
                }
            }
        }
    }

    if (rtt != nullptr && have_rtt_sample)
        rtt->addSample(now_ms - best_sent_at_ms);

    // 3. Flow-control window & zero-window probing state (Stage 12).
    const uint16_t new_win = std::min<uint16_t>(advertised_window, WINDOW_MAX);
    const uint64_t active_rto = (rtt != nullptr) ? rtt->rtoMs() : rto_ms;
    if (new_win == 0) {
        if (peer_window != 0 || !zero_window_probing_) {
            zero_window_probing_ = true;
            next_probe_ms_ = now_ms + active_rto;
        }
    } else {
        zero_window_probing_ = false;
        next_probe_ms_ = 0;
    }
    peer_window = new_win;

    // 4. Fast retransmit (Stage 11): if >= FAST_RETX_DUP later packets are SACKed,
    //    retransmit an earlier unacknowledged packet once.
    if (out_fast_retransmits != nullptr && newly_sacked > 0) {
        uint32_t later_sacked = 0;
        for (const auto& pkt : in_flight_) {
            if (pkt.sacked)
                ++later_sacked;
        }
        for (auto& pkt : in_flight_) {
            if (pkt.sacked) {
                --later_sacked;
            } else if (!pkt.fast_retx && later_sacked >= FAST_RETX_DUP) {
                pkt.fast_retx     = true;
                pkt.retransmitted = true;
                pkt.last_sent_ms  = now_ms;
                out_fast_retransmits->push_back(&pkt);
            }
        }
    }

    if (newly_sacked_out != nullptr)
        *newly_sacked_out = newly_sacked;

    return true;
}

bool ChannelState::processAck(uint32_t ack,
                              uint32_t sack,
                              uint16_t advertised_window,
                              uint32_t* newly_sacked_out)
{
    return processAckInternal(ack, sack, advertised_window, 0, RTO_INIT_MS,
                              nullptr, nullptr, newly_sacked_out);
}

bool ChannelState::processAckWithRecovery(uint32_t ack,
                                          uint32_t sack,
                                          uint16_t advertised_window,
                                          uint64_t now_ms,
                                          RttEstimator& rtt,
                                          std::vector<const InFlightPacket*>& out_fast_retransmits,
                                          uint32_t* newly_sacked_out)
{
    return processAckInternal(ack, sack, advertised_window, now_ms, rtt.rtoMs(),
                              &rtt, &out_fast_retransmits, newly_sacked_out);
}

bool ChannelState::isProbeDue(uint64_t now_ms) const
{
    return peer_window == 0 && zero_window_probing_ && now_ms >= next_probe_ms_;
}

void ChannelState::scheduleNextProbe(uint64_t now_ms, uint64_t rto_ms)
{
    zero_window_probing_ = true;
    next_probe_ms_ = now_ms + rto_ms;
}

EnqueueResult ChannelState::enqueueSend(uint8_t type, std::vector<uint8_t> payload)
{
    if (payload.size() > MAX_PAYLOAD)
        return EnqueueResult::PayloadTooLarge;

    if (send_queue_.size() >= SEND_QUEUE_MAX)
        return EnqueueResult::QueueFull;

    QueuedMessage msg;
    msg.type = type;
    msg.payload = std::move(payload);
    send_queue_.push_back(std::move(msg));
    return EnqueueResult::Ok;
}

uint16_t ChannelState::effectiveWindow() const
{
    return std::min<uint16_t>(WINDOW_MAX, peer_window);
}

size_t ChannelState::unackedInFlightCount() const
{
    size_t count = 0;
    for (const auto& pkt : in_flight_) {
        if (!pkt.sacked)
            ++count;
    }
    return count;
}

bool ChannelState::canSendNext() const
{
    if (send_queue_.empty())
        return false;

    const uint16_t eff_win = effectiveWindow();
    if (eff_win == 0)
        return false;

    if (unackedInFlightCount() >= eff_win)
        return false;

    // Never advance send_next more than WINDOW_MAX ahead of send_una, or the
    // receiver's [recv_next, recv_next + 31] reorder buffer would drop it as E_SEQ_WINDOW.
    if (in_flight_.size() >= WINDOW_MAX)
        return false;

    return true;
}

const InFlightPacket* ChannelState::popNextToTransmit(uint64_t now_ms)
{
    if (!canSendNext())
        return nullptr;

    QueuedMessage msg = std::move(send_queue_.front());
    send_queue_.pop_front();

    InFlightPacket pkt;
    pkt.seq           = allocateSendSeq();
    pkt.type          = msg.type;
    pkt.payload       = std::move(msg.payload);
    pkt.sent_at_ms    = now_ms;
    pkt.last_sent_ms  = now_ms;
    pkt.retries       = 0;
    pkt.retransmitted = false;
    pkt.sacked        = false;
    pkt.fast_retx     = false;

    in_flight_.push_back(std::move(pkt));
    return &in_flight_.back();
}

size_t ChannelState::cancelQueued()
{
    const size_t n = send_queue_.size();
    send_queue_.clear();
    return n;
}

} // namespace Protocol
