#include "validation.h"

#include "bytes.h"
#include "crc32.h"
#include "protocol.h"

namespace Protocol {

namespace {

constexpr MessageTypeSpec kMessageRegistry[] = {
    { PacketType::ACK,               "ACK",               false, STREAM_BOTH   },
    { PacketType::JOIN,              "JOIN",              false, STREAM_0_MASK },
    { PacketType::WELCOME,           "WELCOME",           false, STREAM_0_MASK },
    { PacketType::HELLO,             "HELLO",             true,  STREAM_0_MASK },
    { PacketType::HEARTBEAT,         "HEARTBEAT",         false, STREAM_0_MASK },
    { PacketType::LEAVE,             "LEAVE",             true,  STREAM_0_MASK },
    { PacketType::PEER_LIST_REQUEST, "PEER_LIST_REQUEST", true,  STREAM_0_MASK },
    { PacketType::PEER_LIST_PAGE,    "PEER_LIST_PAGE",    true,  STREAM_0_MASK },
    { PacketType::CHAT,              "CHAT",              true,  STREAM_0_MASK },
    { PacketType::CATALOG_REQUEST,   "CATALOG_REQUEST",   true,  STREAM_0_MASK },
    { PacketType::FILE_ANNOUNCE,     "FILE_ANNOUNCE",     true,  STREAM_0_MASK },
    { PacketType::MANIFEST_PAGE,     "MANIFEST_PAGE",     true,  STREAM_1_MASK },
    { PacketType::HAVE_PAGE,         "HAVE_PAGE",         true,  STREAM_1_MASK },
    { PacketType::CHUNK_REQUEST,     "CHUNK_REQUEST",     true,  STREAM_1_MASK },
    { PacketType::CHUNK_DATA,        "CHUNK_DATA",        true,  STREAM_1_MASK },
    { PacketType::CHUNK_ERROR,       "CHUNK_ERROR",       true,  STREAM_1_MASK },
};

ParseResult record(ParseResult result, ValidationCounters* counters)
{
    if (counters == nullptr)
        return result;

    switch (result) {
        case ParseResult::Ok:             ++counters->accepted;     break;
        case ParseResult::E_LENGTH_RANGE: ++counters->length_range; break;
        case ParseResult::E_MAGIC:        ++counters->magic;        break;
        case ParseResult::E_VERSION:      ++counters->version;      break;
        case ParseResult::E_RESERVED:     ++counters->reserved;     break;
        case ParseResult::E_STREAM:       ++counters->stream;       break;
        case ParseResult::E_TYPE:         ++counters->type;         break;
        case ParseResult::E_PAYLOAD_LEN:  ++counters->payload_len;  break;
        case ParseResult::E_FIELDS:       ++counters->fields;       break;
        case ParseResult::E_CRC:          ++counters->crc;          break;
    }
    return result;
}

bool fieldsConsistent(const PacketHeader& h)
{
    if (h.sender_id == 0 || h.sender_session == 0)
        return false;

    const bool is_reliable  = (h.flags & Flag::RELIABLE) != 0;
    const bool has_ack      = (h.flags & Flag::ACK_VALID) != 0;
    const bool is_probe     = (h.flags & Flag::PROBE) != 0;

    // RELIABLE iff seq != 0.
    if (is_reliable != (h.seq != 0))
        return false;

    // Without ACK_VALID, ack/sack/window must all be zero.
    if (!has_ack && (h.ack != 0 || h.sack != 0 || h.window != 0))
        return false;

    if (h.window > WINDOW_MAX)
        return false;

    if ((h.sack & SACK_FORBIDDEN_BIT) != 0)
        return false;

    if (is_probe && h.type != PacketType::ACK)
        return false;

    if (h.type == PacketType::ACK) {
        if (!has_ack || h.payload_len != 0)
            return false;
    }

    if ((h.type == PacketType::JOIN || h.type == PacketType::WELCOME) && has_ack)
        return false;

    // receiver_session == 0 only for JOIN; JOIN payload must be padded to >= 64 bytes.
    if (h.type == PacketType::JOIN) {
        if (h.receiver_session != 0 || h.payload_len < JOIN_MIN_PAYLOAD)
            return false;
    } else if (h.receiver_session == 0) {
        return false;
    }

    return true;
}

} // namespace

const MessageTypeSpec* lookupMessageType(uint8_t type)
{
    for (const auto& entry : kMessageRegistry) {
        if (entry.type == type)
            return &entry;
    }
    return nullptr;
}

ParseResult parseHeader(const uint8_t* buffer,
                        size_t length,
                        ParsedDatagram& out,
                        ValidationCounters* counters)
{
    // Step 1: datagram length in [48, 1200]
    if (buffer == nullptr || length < HEADER_SIZE || length > MAX_DATAGRAM)
        return record(ParseResult::E_LENGTH_RANGE, counters);

    // Step 2: magic == 0x5032
    const uint16_t magic = readU16(buffer + 0);
    if (magic != MAGIC)
        return record(ParseResult::E_MAGIC, counters);

    // Step 3: version == 1
    const uint8_t version = buffer[2];
    if (version != VERSION)
        return record(ParseResult::E_VERSION, counters);

    // Step 4: reserved == 0 and flags & 0xF8 == 0
    const uint8_t  flags    = buffer[4];
    const uint16_t reserved = readU16(buffer + 42);
    if (reserved != 0 || (flags & RESERVED_FLAGS_MASK) != 0)
        return record(ParseResult::E_RESERVED, counters);

    // Step 5: stream in {0, 1}
    const uint8_t stream = buffer[5];
    if (stream > 1)
        return record(ParseResult::E_STREAM, counters);

    // Step 6: type in registry, and RELIABLE / stream match its row
    const uint8_t type = buffer[3];
    const MessageTypeSpec* spec = lookupMessageType(type);
    if (spec == nullptr)
        return record(ParseResult::E_TYPE, counters);

    const bool is_reliable = (flags & Flag::RELIABLE) != 0;
    const uint8_t stream_bit = (stream == 0) ? STREAM_0_MASK : STREAM_1_MASK;
    if (is_reliable != spec->reliable || (spec->stream_mask & stream_bit) == 0)
        return record(ParseResult::E_TYPE, counters);

    // Step 7: payload_len == datagram_length - 48
    const uint16_t payload_len = readU16(buffer + 40);
    if (static_cast<size_t>(payload_len) != length - HEADER_SIZE)
        return record(ParseResult::E_PAYLOAD_LEN, counters);

    // Step 8: field consistency
    PacketHeader h;
    h.magic            = magic;
    h.version          = version;
    h.type             = type;
    h.flags            = flags;
    h.stream           = stream;
    h.window           = readU16(buffer + 6);
    h.sender_id        = readU32(buffer + 8);
    h.sender_session   = readU64(buffer + 12);
    h.receiver_session = readU64(buffer + 20);
    h.seq              = readU32(buffer + 28);
    h.ack              = readU32(buffer + 32);
    h.sack             = readU32(buffer + 36);
    h.payload_len      = payload_len;
    h.reserved         = reserved;
    h.crc32            = readU32(buffer + CRC_OFFSET);

    if (!fieldsConsistent(h))
        return record(ParseResult::E_FIELDS, counters);

    // Step 9: CRC32
    if (h.crc32 != datagramCrc(buffer, length))
        return record(ParseResult::E_CRC, counters);

    out.header       = h;
    out.payload      = buffer + HEADER_SIZE;
    out.payload_size = payload_len;
    return record(ParseResult::Ok, counters);
}

const char* parseResultText(ParseResult result)
{
    switch (result) {
        case ParseResult::Ok:             return "ok";
        case ParseResult::E_LENGTH_RANGE: return "datagram length outside [48, 1200]";
        case ParseResult::E_MAGIC:        return "invalid protocol magic";
        case ParseResult::E_VERSION:      return "unsupported protocol version";
        case ParseResult::E_RESERVED:     return "non-zero reserved field or flag bits";
        case ParseResult::E_STREAM:       return "invalid stream id (must be 0 or 1)";
        case ParseResult::E_TYPE:         return "unknown message type or mismatched flags/stream";
        case ParseResult::E_PAYLOAD_LEN:  return "payload_len does not match datagram length";
        case ParseResult::E_FIELDS:       return "inconsistent header fields";
        case ParseResult::E_CRC:          return "CRC32 mismatch";
    }
    return "unknown";
}

} // namespace Protocol
