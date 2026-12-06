// protocol.h -- Wire protocol message type registry and header flag bits
// (docs/protocol.md sections 4 and 6).
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <cstdint>

namespace Protocol {

// ---- message type numbers (protocol.md section 6) ----------------------------------------
namespace PacketType {
    constexpr uint8_t ACK               = 0x01;
    constexpr uint8_t JOIN              = 0x10;
    constexpr uint8_t WELCOME           = 0x11;
    constexpr uint8_t HELLO             = 0x12;
    constexpr uint8_t HEARTBEAT         = 0x13;
    constexpr uint8_t LEAVE             = 0x14;
    constexpr uint8_t PEER_LIST_REQUEST = 0x15;
    constexpr uint8_t PEER_LIST_PAGE    = 0x16;
    constexpr uint8_t CHAT              = 0x20;
    constexpr uint8_t CATALOG_REQUEST   = 0x30;
    constexpr uint8_t FILE_ANNOUNCE     = 0x31;
    constexpr uint8_t MANIFEST_PAGE     = 0x32;
    constexpr uint8_t HAVE_PAGE         = 0x33;
    constexpr uint8_t CHUNK_REQUEST     = 0x50;
    constexpr uint8_t CHUNK_DATA        = 0x51;
    constexpr uint8_t CHUNK_ERROR       = 0x52;
}

// ---- flag bits (protocol.md section 4) -----------------------------------------------------
namespace Flag {
    constexpr uint8_t RELIABLE  = 0x01;   // consumes a sequence number, must be ACKed
    constexpr uint8_t ACK_VALID = 0x02;   // ack / sack / window fields carry data
    constexpr uint8_t PROBE     = 0x04;   // only on ACK packets
}

} // namespace Protocol

#endif
