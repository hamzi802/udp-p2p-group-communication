#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "bytes.h"
#include "crc32.h"
#include "packet.h"
#include "protocol.h"
#include "validation.h"

namespace {

int g_failures = 0;

void fail(const char* file, int line, const std::string& msg)
{
    ++g_failures;
    std::cerr << file << ':' << line << ": FAIL: " << msg << '\n';
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fail(__FILE__, __LINE__, std::string("condition failed: ") + #cond); \
        }                                                                        \
    } while (false)

#define CHECK_EQ(a, b)                                                 \
    do {                                                               \
        const auto& va = (a);                                          \
        const auto& vb = (b);                                          \
        if (!(va == vb)) {                                             \
            std::ostringstream oss;                                    \
            oss << #a << " == " << #b;                                 \
            fail(__FILE__, __LINE__, oss.str());                       \
        }                                                              \
    } while (false)

std::vector<uint8_t> buildRawPacket(const Protocol::Packet& pkt)
{
    std::vector<uint8_t> buf(Protocol::HEADER_SIZE + pkt.payload.size(), 0);
    const auto& h = pkt.header;
    Protocol::writeU16(buf.data() + 0, h.magic);
    buf[2] = h.version;
    buf[3] = h.type;
    buf[4] = h.flags;
    buf[5] = h.stream;
    Protocol::writeU16(buf.data() + 6, h.window);
    Protocol::writeU32(buf.data() + 8, h.sender_id);
    Protocol::writeU64(buf.data() + 12, h.sender_session);
    Protocol::writeU64(buf.data() + 20, h.receiver_session);
    Protocol::writeU32(buf.data() + 28, h.seq);
    Protocol::writeU32(buf.data() + 32, h.ack);
    Protocol::writeU32(buf.data() + 36, h.sack);
    Protocol::writeU16(buf.data() + 40, h.payload_len);
    Protocol::writeU16(buf.data() + 42, h.reserved);
    if (!pkt.payload.empty()) {
        std::copy(pkt.payload.begin(), pkt.payload.end(), buf.begin() + Protocol::HEADER_SIZE);
    }
    Protocol::writeU32(buf.data() + Protocol::CRC_OFFSET,
                       Protocol::datagramCrc(buf.data(), buf.size()));
    return buf;
}

Protocol::Packet makeValidChat()
{
    Protocol::Packet pkt;
    pkt.header.type = Protocol::PacketType::CHAT;
    pkt.header.flags = Protocol::Flag::RELIABLE;
    pkt.header.stream = 0;
    pkt.header.sender_id = 0x11223344u;
    pkt.header.sender_session = 0x0102030405060708ULL;
    pkt.header.receiver_session = 0xA1A2A3A4A5A6A7A8ULL;
    pkt.header.seq = 1;
    pkt.payload = {'h', 'i'};
    pkt.header.payload_len = static_cast<uint16_t>(pkt.payload.size());
    return pkt;
}

Protocol::Packet makeValidAck(uint8_t stream, bool probe = false)
{
    Protocol::Packet pkt;
    pkt.header.type = Protocol::PacketType::ACK;
    pkt.header.flags = Protocol::Flag::ACK_VALID | (probe ? Protocol::Flag::PROBE : 0);
    pkt.header.stream = stream;
    pkt.header.window = 16;
    pkt.header.sender_id = 0x11223344u;
    pkt.header.sender_session = 0x0102030405060708ULL;
    pkt.header.receiver_session = 0xA1A2A3A4A5A6A7A8ULL;
    pkt.header.ack = 5;
    pkt.header.sack = 0x3;
    pkt.header.payload_len = 0;
    return pkt;
}

Protocol::Packet makeValidJoin()
{
    Protocol::Packet pkt;
    pkt.header.type = Protocol::PacketType::JOIN;
    pkt.header.flags = 0;
    pkt.header.stream = 0;
    pkt.header.sender_id = 0xDEADBEEFu;
    pkt.header.sender_session = 0x1122334455667788ULL;
    pkt.header.receiver_session = 0;
    pkt.payload.assign(Protocol::JOIN_MIN_PAYLOAD, 0);
    pkt.header.payload_len = static_cast<uint16_t>(pkt.payload.size());
    return pkt;
}

void expectFailure(const std::vector<uint8_t>& wire,
                   Protocol::ParseResult expected,
                   Protocol::ValidationCounters& counters)
{
    Protocol::ParsedDatagram out;
    out.header.sender_id = 0xBADF00Du;
    out.payload_size = 999;

    const auto res = Protocol::parseHeader(wire.data(), wire.size(), out, &counters);
    CHECK(res == expected);
    // Output must stay untouched on failure.
    CHECK_EQ(out.header.sender_id, 0xBADF00Du);
    CHECK_EQ(out.payload_size, size_t{999});
}

void testAllRegisteredTypesValid()
{
    Protocol::ValidationCounters counters;

    auto verify = [&](const Protocol::Packet& pkt) {
        const auto wire = buildRawPacket(pkt);
        Protocol::ParsedDatagram out;
        CHECK(Protocol::parseHeader(wire.data(), wire.size(), out, &counters) ==
              Protocol::ParseResult::Ok);
        CHECK_EQ(out.header.type, pkt.header.type);
        CHECK_EQ(out.payload_size, pkt.payload.size());
    };

    verify(makeValidAck(0, false));
    verify(makeValidAck(1, true));
    verify(makeValidJoin());
    verify(makeValidChat());

    // Remaining registered M2/M3/M4 types.
    struct Case { uint8_t type; bool reliable; uint8_t stream; };
    const Case cases[] = {
        { Protocol::PacketType::WELCOME,           false, 0 },
        { Protocol::PacketType::HELLO,             true,  0 },
        { Protocol::PacketType::HEARTBEAT,         false, 0 },
        { Protocol::PacketType::LEAVE,             true,  0 },
        { Protocol::PacketType::PEER_LIST_REQUEST, true,  0 },
        { Protocol::PacketType::PEER_LIST_PAGE,    true,  0 },
        { Protocol::PacketType::CATALOG_REQUEST,   true,  0 },
        { Protocol::PacketType::FILE_ANNOUNCE,     true,  0 },
        { Protocol::PacketType::MANIFEST_PAGE,     true,  1 },
        { Protocol::PacketType::HAVE_PAGE,         true,  1 },
        { Protocol::PacketType::CHUNK_REQUEST,     true,  1 },
        { Protocol::PacketType::CHUNK_DATA,        true,  1 },
        { Protocol::PacketType::CHUNK_ERROR,       true,  1 },
    };

    for (const auto& c : cases) {
        Protocol::Packet p = makeValidChat();
        p.header.type = c.type;
        p.header.stream = c.stream;
        p.header.flags = c.reliable ? Protocol::Flag::RELIABLE : 0;
        p.header.seq = c.reliable ? 1u : 0u;
        p.payload = {1, 2, 3, 4, 5, 6, 7, 8};
        p.header.payload_len = 8;
        verify(p);
    }

    CHECK_EQ(counters.accepted, uint64_t{17});
    CHECK_EQ(counters.totalStatelessDropped(), uint64_t{0});
}

void testSteps1Through7Rejections()
{
    Protocol::ValidationCounters counters;
    Protocol::ParsedDatagram out;

    // Step 1: E_LENGTH_RANGE
    CHECK(Protocol::parseHeader(nullptr, 48, out, &counters) ==
          Protocol::ParseResult::E_LENGTH_RANGE);
    expectFailure(std::vector<uint8_t>(0), Protocol::ParseResult::E_LENGTH_RANGE, counters);
    expectFailure(std::vector<uint8_t>(47, 0), Protocol::ParseResult::E_LENGTH_RANGE, counters);
    expectFailure(std::vector<uint8_t>(1201, 0), Protocol::ParseResult::E_LENGTH_RANGE, counters);
    CHECK_EQ(counters.length_range, uint64_t{4});

    // Step 2: E_MAGIC
    {
        auto p = makeValidChat();
        p.header.magic = 0x5033;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_MAGIC, counters);
    }
    CHECK_EQ(counters.magic, uint64_t{1});

    // Step 3: E_VERSION
    {
        auto p = makeValidChat();
        p.header.version = 2;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_VERSION, counters);
    }
    CHECK_EQ(counters.version, uint64_t{1});

    // Step 4: E_RESERVED (reserved header bytes or flag bits 3-7)
    {
        auto p = makeValidChat();
        p.header.reserved = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_RESERVED, counters);
    }
    {
        auto p = makeValidChat();
        p.header.flags |= 0x08;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_RESERVED, counters);
    }
    {
        auto p = makeValidChat();
        p.header.flags |= 0x80;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_RESERVED, counters);
    }
    CHECK_EQ(counters.reserved, uint64_t{3});

    // Step 5: E_STREAM
    {
        auto p = makeValidChat();
        p.header.stream = 2;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_STREAM, counters);
    }
    CHECK_EQ(counters.stream, uint64_t{1});

    // Step 6: E_TYPE (unregistered types, wrong RELIABLE flag, wrong stream)
    for (uint8_t bad_type : {uint8_t{0x00}, uint8_t{0x02}, uint8_t{0x17},
                             uint8_t{0x40}, uint8_t{0x70}, uint8_t{0xFF}}) {
        auto p = makeValidChat();
        p.header.type = bad_type;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_TYPE, counters);
    }
    {
        // CHAT requires RELIABLE.
        auto p = makeValidChat();
        p.header.flags = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_TYPE, counters);
    }
    {
        // HEARTBEAT must NOT be RELIABLE.
        auto p = makeValidChat();
        p.header.type = Protocol::PacketType::HEARTBEAT;
        p.header.flags = Protocol::Flag::RELIABLE;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_TYPE, counters);
    }
    {
        // ACK must NOT be RELIABLE.
        auto p = makeValidAck(0);
        p.header.flags |= Protocol::Flag::RELIABLE;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_TYPE, counters);
    }
    {
        // CHAT belongs on stream 0 only.
        auto p = makeValidChat();
        p.header.stream = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_TYPE, counters);
    }
    {
        // CHUNK_DATA belongs on stream 1 only.
        auto p = makeValidChat();
        p.header.type = Protocol::PacketType::CHUNK_DATA;
        p.header.stream = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_TYPE, counters);
    }
    CHECK_EQ(counters.type, uint64_t{11});

    // Step 7: E_PAYLOAD_LEN
    {
        auto p = makeValidChat();
        p.header.payload_len = 99;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_PAYLOAD_LEN, counters);
    }
    CHECK_EQ(counters.payload_len, uint64_t{1});
}

void testStep8AndStep9Rejections()
{
    Protocol::ValidationCounters counters;

    // sender_id == 0
    {
        auto p = makeValidChat();
        p.header.sender_id = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // sender_session == 0
    {
        auto p = makeValidChat();
        p.header.sender_session = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // RELIABLE packet with seq == 0
    {
        auto p = makeValidChat();
        p.header.seq = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // Unreliable packet with seq != 0
    {
        auto p = makeValidChat();
        p.header.type = Protocol::PacketType::HEARTBEAT;
        p.header.flags = 0;
        p.header.seq = 7;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // Without ACK_VALID: ack, sack, window must each be 0
    {
        auto p = makeValidChat();
        p.header.ack = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    {
        auto p = makeValidChat();
        p.header.sack = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    {
        auto p = makeValidChat();
        p.header.window = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // window > 32
    {
        auto p = makeValidAck(0);
        p.header.window = 33;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // SACK bit 31 set
    {
        auto p = makeValidAck(0);
        p.header.sack = 0x80000000u;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // PROBE only allowed on ACK
    {
        auto p = makeValidChat();
        p.header.type = Protocol::PacketType::HEARTBEAT;
        p.header.flags = Protocol::Flag::PROBE;
        p.header.seq = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // ACK must have ACK_VALID and empty payload
    {
        auto p = makeValidAck(0);
        p.header.flags = 0;
        p.header.ack = 0;
        p.header.sack = 0;
        p.header.window = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    {
        auto p = makeValidAck(0);
        p.payload = {0x01};
        p.header.payload_len = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // JOIN and WELCOME must have ACK_VALID clear
    {
        auto p = makeValidJoin();
        p.header.flags = Protocol::Flag::ACK_VALID;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    {
        auto p = makeValidChat();
        p.header.type = Protocol::PacketType::WELCOME;
        p.header.flags = Protocol::Flag::ACK_VALID;
        p.header.seq = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    // receiver_session == 0 only for JOIN; JOIN requires receiver_session == 0 and >= 64 bytes
    {
        auto p = makeValidChat();
        p.header.receiver_session = 0;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    {
        auto p = makeValidJoin();
        p.header.receiver_session = 1;
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    {
        auto p = makeValidJoin();
        p.payload.assign(Protocol::JOIN_MIN_PAYLOAD - 1, 0);
        p.header.payload_len = static_cast<uint16_t>(p.payload.size());
        expectFailure(buildRawPacket(p), Protocol::ParseResult::E_FIELDS, counters);
    }
    CHECK_EQ(counters.fields, uint64_t{17});

    // Step 9: E_CRC
    {
        auto wire = buildRawPacket(makeValidChat());
        wire[Protocol::CRC_OFFSET] ^= 0x01;
        expectFailure(wire, Protocol::ParseResult::E_CRC, counters);
    }
    {
        auto wire = buildRawPacket(makeValidChat());
        wire.back() ^= 0xFF;
        expectFailure(wire, Protocol::ParseResult::E_CRC, counters);
    }
    CHECK_EQ(counters.crc, uint64_t{2});
    CHECK_EQ(counters.accepted, uint64_t{0});
}

void testValidationStepOrdering()
{
    Protocol::ValidationCounters counters;

    // Bad magic + bad CRC -> must fail at Step 2 (E_MAGIC), not Step 9 (E_CRC).
    {
        auto wire = buildRawPacket(makeValidChat());
        wire[0] = 0x00;
        wire[Protocol::CRC_OFFSET] ^= 0xFF;
        expectFailure(wire, Protocol::ParseResult::E_MAGIC, counters);
    }

    // Bad version + reserved bits + bad CRC -> must fail at Step 3 (E_VERSION).
    {
        auto wire = buildRawPacket(makeValidChat());
        wire[2] = 9;
        wire[42] = 1;
        wire[Protocol::CRC_OFFSET] ^= 0xFF;
        expectFailure(wire, Protocol::ParseResult::E_VERSION, counters);
    }

    // Bad stream + unknown type + bad CRC -> must fail at Step 5 (E_STREAM).
    {
        auto wire = buildRawPacket(makeValidChat());
        wire[5] = 4;
        wire[3] = 0xFF;
        wire[Protocol::CRC_OFFSET] ^= 0xFF;
        expectFailure(wire, Protocol::ParseResult::E_STREAM, counters);
    }

    CHECK_EQ(counters.magic, uint64_t{1});
    CHECK_EQ(counters.version, uint64_t{1});
    CHECK_EQ(counters.stream, uint64_t{1});
    CHECK_EQ(counters.crc, uint64_t{0});
}

} // namespace

int main()
{
    testAllRegisteredTypesValid();
    testSteps1Through7Rejections();
    testStep8AndStep9Rejections();
    testValidationStepOrdering();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All RUDP Stage 3 validation tests passed.\n";
    return 0;
}
