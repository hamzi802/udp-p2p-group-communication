#include "reliability.h"

#include <algorithm>
#include <cmath>

namespace Protocol {

namespace {

uint64_t clampRto(double raw_ms)
{
    const long long rounded = std::llround(raw_ms);
    if (rounded <= static_cast<long long>(RTO_MIN_MS))
        return RTO_MIN_MS;
    if (rounded >= static_cast<long long>(RTO_MAX_MS))
        return RTO_MAX_MS;
    return static_cast<uint64_t>(rounded);
}

} // namespace

void RttEstimator::reset()
{
    has_sample_ = false;
    srtt_ms_    = 0.0;
    rttvar_ms_  = 0.0;
    rto_ms_     = RTO_INIT_MS;
}

void RttEstimator::addSample(uint64_t rtt_ms)
{
    const double r = static_cast<double>(rtt_ms);

    if (!has_sample_) {
        srtt_ms_    = r;
        rttvar_ms_  = r * 0.5;
        has_sample_ = true;
    } else {
        const double diff = std::abs(srtt_ms_ - r);
        rttvar_ms_ = 0.75 * rttvar_ms_ + 0.25 * diff;
        srtt_ms_   = 0.875 * srtt_ms_ + 0.125 * r;
    }

    rto_ms_ = clampRto(srtt_ms_ + 4.0 * rttvar_ms_);
}

void RttEstimator::onTimeout()
{
    rto_ms_ = std::min<uint64_t>(rto_ms_ * 2u, RTO_MAX_MS);
}

} // namespace Protocol
