// validation.h -- Stage 3 message type registry, zero-allocation stateless packet
// validation (protocol.md sections 6 & 7), and per-reason drop counters.
#ifndef VALIDATION_H
#define VALIDATION_H

#include <cstddef>
#include <cstdint>

#include "packet.h"

namespace Protocol {

// Stream mask bits for the message type registry.
constexpr uint8_t STREAM_0_MASK = 0x01;
constexpr uint8_t STREAM_1_MASK = 0x02;
constexpr uint8_t STREAM_BOTH   = STREAM_0_MASK | STREAM_1_MASK;

// Flags bits 3-7 are reserved and MUST be zero.
constexpr uint8_t RESERVED_FLAGS_MASK = 0xF8;
// SACK bit 31 MUST be zero (protocol.md section 3).
constexpr uint32_t SACK_FORBIDDEN_BIT = 0x80000000u;

struct MessageTypeSpec {
    uint8_t type;
    const char* name;
    bool reliable;
    uint8_t stream_mask;
};

// Returns the registry entry for `type`, or nullptr if `type` is unknown/reserved.
const MessageTypeSpec* lookupMessageType(uint8_t type);

// Exact stateless validation steps from protocol.md section 7.
// Stateful errors (E_UNKNOWN_PEER..E_SEQ_WINDOW) belong to Stage 4+.
enum class ParseResult {
    Ok = 0,
    E_LENGTH_RANGE,  // Step 1: !(48 <= datagram_length <= 1200)
    E_MAGIC,         // Step 2: magic != 0x5032
    E_VERSION,       // Step 3: version != 1
    E_RESERVED,      // Step 4: reserved != 0 or (flags & 0xF8) != 0
    E_STREAM,        // Step 5: stream not in {0, 1}
    E_TYPE,          // Step 6: unknown type, or RELIABLE/stream disagrees with registry
    E_PAYLOAD_LEN,   // Step 7: payload_len != datagram_length - 48
    E_FIELDS,        // Step 8: field consistency rules violated
    E_CRC            // Step 9: CRC32 mismatch
};

// Per-reason statistics counters (protocol.md section 7).
struct ValidationCounters {
    uint64_t accepted       = 0;

    // Stateless drops (steps 1-9)
    uint64_t length_range   = 0;
    uint64_t magic          = 0;
    uint64_t version        = 0;
    uint64_t reserved       = 0;
    uint64_t stream         = 0;
    uint64_t type           = 0;
    uint64_t payload_len    = 0;
    uint64_t fields         = 0;
    uint64_t crc            = 0;

    // Stateful drops (steps 10-14, Stage 4+)
    uint64_t unknown_peer   = 0;
    uint64_t address        = 0;
    uint64_t session        = 0;
    uint64_t ack            = 0;
    uint64_t seq_window     = 0;

    uint64_t totalStatelessDropped() const
    {
        return length_range + magic + version + reserved + stream +
               type + payload_len + fields + crc;
    }
};

// Zero-allocation view of a validated datagram. `payload` points into the caller's
// receive buffer (valid only while that buffer remains alive).
struct ParsedDatagram {
    PacketHeader header;
    const uint8_t* payload = nullptr;
    size_t payload_size = 0;
};

// Runs protocol.md section 7 steps 1-9 strictly in order with zero heap allocation.
// On failure, increments the matching counter in `counters` (if non-null), leaves `out`
// untouched, and returns the first failing step. Invalid packets are dropped silently.
ParseResult parseHeader(const uint8_t* buffer,
                        size_t length,
                        ParsedDatagram& out,
                        ValidationCounters* counters = nullptr);

const char* parseResultText(ParseResult result);

} // namespace Protocol

#endif
