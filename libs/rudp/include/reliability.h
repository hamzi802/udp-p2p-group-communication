// reliability.h -- Stage 10 RFC 6298 RTT/RTO estimation with Karn's rule and
// exponential backoff (protocol.md sections 2 & 9.2).
#ifndef RELIABILITY_H
#define RELIABILITY_H

#include <cstdint>

#include "packet.h"

namespace Protocol {

class RttEstimator {
public:
    void reset();

    // Updates SRTT, RTTVAR, and RTO from a non-retransmitted RTT sample (Karn's rule).
    // Also clears any prior timeout backoff by recomputing RTO from SRTT + 4*RTTVAR.
    void addSample(uint64_t rtt_ms);

    // Doubles RTO on timeout, clamped to RTO_MAX_MS (4000 ms).
    void onTimeout();

    uint64_t rtoMs() const { return rto_ms_; }
    bool hasSample() const { return has_sample_; }
    double srttMs() const { return srtt_ms_; }
    double rttvarMs() const { return rttvar_ms_; }

private:
    bool     has_sample_ = false;
    double   srtt_ms_    = 0.0;
    double   rttvar_ms_  = 0.0;
    uint64_t rto_ms_     = RTO_INIT_MS;
};

} // namespace Protocol

#endif
