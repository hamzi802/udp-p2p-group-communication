#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "bytes.h"
#include "crc32.h"
#include "packet.h"
#include "protocol.h"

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

#define CHECK_EQ(a, b)                                                               \
    do {                                                                             \
        const auto& va = (a);                                                        \
        const auto& vb = (b);                                                        \
        if (!(va == vb)) {                                                           \
            std::ostringstream oss;                                                  \
            oss << #a << " == " << #b;                                               \
            fail(__FILE__, __LINE__, oss.str());                                     \
        }                                                                            \
    } while (false)

std::vector<uint8_t> hexToBytes(const std::string& hex)
{
    std::vector<uint8_t> out;
    for (size_t i = 0; i < hex.size();) {
        if (hex[i] == ' ' || hex[i] == '\n' || hex[i] == '\r' || hex[i] == '|') {
            ++i;
            continue;
        }
        if (i + 1 >= hex.size()) {
            fail(__FILE__, __LINE__, "odd hex string length");
            return {};
        }
        const unsigned int byte = std::stoul(hex.substr(i, 2), nullptr, 16);
        out.push_back(static_cast<uint8_t>(byte));
        i += 2;
    }
    return out;
}

std::vector<uint8_t> encodeChecked(const Protocol::Packet& pkt)
{
    uint8_t buf[Protocol::MAX_DATAGRAM]{};
    size_t len = 0;
    const auto res = Protocol::encodePacket(pkt, buf, sizeof(buf), len);
    CHECK(res == Protocol::EncodeResult::Ok);
    return std::vector<uint8_t>(buf, buf + len);
}

void testByteHelpers()
{
    uint8_t buf[8]{};

    Protocol::writeU16(buf, 0x81FEu);
    CHECK_EQ(buf[0], 0x81u);
    CHECK_EQ(buf[1], 0xFEu);
    CHECK_EQ(Protocol::readU16(buf), 0x81FEu);

    Protocol::writeU32(buf, 0x89ABCDEFu);
    CHECK_EQ(buf[0], 0x89u);
    CHECK_EQ(buf[1], 0xABu);
    CHECK_EQ(buf[2], 0xCDu);
    CHECK_EQ(buf[3], 0xEFu);
    CHECK_EQ(Protocol::readU32(buf), 0x89ABCDEFu);

    Protocol::writeU64(buf, 0xFEDCBA9876543210ULL);
    CHECK_EQ(buf[0], 0xFEu);
    CHECK_EQ(buf[1], 0xDCu);
    CHECK_EQ(buf[7], 0x10u);
    CHECK_EQ(Protocol::readU64(buf), 0xFEDCBA9876543210ULL);
}

void testCrc32StandardVectors()
{
    const char* check = "123456789";
    CHECK_EQ(Protocol::crc32(reinterpret_cast<const uint8_t*>(check), 9), 0xCBF43926u);
    CHECK_EQ(Protocol::crc32(nullptr, 0), 0x00000000u);

    // Incremental update must match single-shot crc32.
    uint32_t state = Protocol::CRC32_INIT;
    state = Protocol::crc32Update(state, reinterpret_cast<const uint8_t*>(check), 4);
    state = Protocol::crc32Update(state, reinterpret_cast<const uint8_t*>(check + 4), 5);
    CHECK_EQ(~state, 0xCBF43926u);
}

void testPacketSizesAndLimits()
{
    Protocol::Packet empty;
    empty.header.type = Protocol::PacketType::ACK;
    empty.header.flags = Protocol::Flag::ACK_VALID;
    empty.header.sender_id = 1;
    empty.header.sender_session = 1;
    empty.header.receiver_session = 2;

    const auto empty_wire = encodeChecked(empty);
    CHECK_EQ(empty_wire.size(), Protocol::HEADER_SIZE);

    Protocol::Packet two_bytes = empty;
    two_bytes.header.type = Protocol::PacketType::CHAT;
    two_bytes.header.flags = Protocol::Flag::RELIABLE;
    two_bytes.header.seq = 1;
    two_bytes.payload = {'h', 'i'};
    const auto two_wire = encodeChecked(two_bytes);
    CHECK_EQ(two_wire.size(), Protocol::HEADER_SIZE + 2);

    // Maximum payload (1152 bytes) succeeds and round-trips.
    Protocol::Packet max_pkt = two_bytes;
    max_pkt.payload.assign(Protocol::MAX_PAYLOAD, 0xAB);
    const auto max_wire = encodeChecked(max_pkt);
    CHECK_EQ(max_wire.size(), Protocol::MAX_DATAGRAM);

    Protocol::Packet decoded_max;
    CHECK(Protocol::decodePacket(max_wire.data(), max_wire.size(), decoded_max) ==
          Protocol::DecodeResult::Ok);
    CHECK_EQ(decoded_max.payload, max_pkt.payload);
    CHECK_EQ(decoded_max.header.payload_len, static_cast<uint16_t>(Protocol::MAX_PAYLOAD));

    // Payload > 1152 bytes is rejected.
    Protocol::Packet too_big = two_bytes;
    too_big.payload.assign(Protocol::MAX_PAYLOAD + 1, 0x01);
    uint8_t buf[Protocol::RECV_BUFFER]{};
    size_t out_len = 999;
    CHECK(Protocol::encodePacket(too_big, buf, sizeof(buf), out_len) ==
          Protocol::EncodeResult::PayloadTooLarge);
    CHECK_EQ(out_len, size_t{0});

    // Output buffer errors.
    CHECK(Protocol::encodePacket(empty, nullptr, sizeof(buf), out_len) ==
          Protocol::EncodeResult::NullOutput);
    CHECK(Protocol::encodePacket(empty, buf, Protocol::HEADER_SIZE - 1, out_len) ==
          Protocol::EncodeResult::OutputTooSmall);
}

void testRoundTripHighBitsAndCanonicalFields()
{
    Protocol::Packet pkt;
    pkt.header.magic = 0x1234;   // encodePacket must overwrite with MAGIC
    pkt.header.version = 99;     // encodePacket must overwrite with VERSION
    pkt.header.type = Protocol::PacketType::CHUNK_DATA;
    pkt.header.flags = Protocol::Flag::RELIABLE | Protocol::Flag::ACK_VALID;
    pkt.header.stream = 1;
    pkt.header.window = 0x801Fu;
    pkt.header.sender_id = 0x80000001u;
    pkt.header.sender_session = 0x8123456789ABCDEFULL;
    pkt.header.receiver_session = 0xFEDCBA9876543210ULL;
    pkt.header.seq = 0xFFFFFFFEu;
    pkt.header.ack = 0x80000005u;
    pkt.header.sack = 0x40000003u;
    pkt.header.payload_len = 999; // encodePacket must overwrite with real payload size
    pkt.header.reserved = 0xBEEF; // encodePacket must overwrite with 0
    pkt.payload = {0x00, 0xFF, 0x80, 0x7F, 0x42};

    const auto wire = encodeChecked(pkt);

    Protocol::Packet out;
    CHECK(Protocol::decodePacket(wire.data(), wire.size(), out) ==
          Protocol::DecodeResult::Ok);

    CHECK_EQ(out.header.magic, Protocol::MAGIC);
    CHECK_EQ(out.header.version, Protocol::VERSION);
    CHECK_EQ(out.header.type, pkt.header.type);
    CHECK_EQ(out.header.flags, pkt.header.flags);
    CHECK_EQ(out.header.stream, pkt.header.stream);
    CHECK_EQ(out.header.window, pkt.header.window);
    CHECK_EQ(out.header.sender_id, pkt.header.sender_id);
    CHECK_EQ(out.header.sender_session, pkt.header.sender_session);
    CHECK_EQ(out.header.receiver_session, pkt.header.receiver_session);
    CHECK_EQ(out.header.seq, pkt.header.seq);
    CHECK_EQ(out.header.ack, pkt.header.ack);
    CHECK_EQ(out.header.sack, pkt.header.sack);
    CHECK_EQ(out.header.payload_len, static_cast<uint16_t>(pkt.payload.size()));
    CHECK_EQ(out.header.reserved, static_cast<uint16_t>(0));
    CHECK_EQ(out.header.crc32, Protocol::datagramCrc(wire.data(), wire.size()));
    CHECK_EQ(out.payload, pkt.payload);
}

void testSpecVectorA()
{
    const auto expected = hexToBytes(
        "5032 01 20 03 00 0020 11223344 0102030405060708 a1a2a3a4a5a6a7a8 "
        "00000005 00000003 00000005 0002 0000 4d6d3d4e 6869");

    Protocol::Packet pkt;
    pkt.header.type = Protocol::PacketType::CHAT;
    pkt.header.flags = Protocol::Flag::RELIABLE | Protocol::Flag::ACK_VALID;
    pkt.header.stream = 0;
    pkt.header.window = 32;
    pkt.header.sender_id = 0x11223344u;
    pkt.header.sender_session = 0x0102030405060708ULL;
    pkt.header.receiver_session = 0xa1a2a3a4a5a6a7a8ULL;
    pkt.header.seq = 5;
    pkt.header.ack = 3;
    pkt.header.sack = 0x5;
    pkt.payload = {'h', 'i'};

    const auto wire = encodeChecked(pkt);
    CHECK_EQ(wire, expected);

    Protocol::Packet decoded;
    CHECK(Protocol::decodePacket(expected.data(), expected.size(), decoded) ==
          Protocol::DecodeResult::Ok);
    CHECK_EQ(decoded.header.crc32, 0x4d6d3d4eu);
    CHECK_EQ(decoded.header.seq, 5u);
    CHECK_EQ(decoded.header.ack, 3u);
    CHECK_EQ(decoded.header.sack, 0x5u);
    CHECK_EQ(decoded.header.window, static_cast<uint16_t>(32));
    CHECK_EQ(decoded.payload, pkt.payload);
}

void testSpecVectorB()
{
    const auto expected = hexToBytes(
        "5032 01 01 02 01 0011 11223344 0102030405060708 a1a2a3a4a5a6a7a8 "
        "00000000 00000009 00000003 0000 0000 c95e3262");

    Protocol::Packet pkt;
    pkt.header.type = Protocol::PacketType::ACK;
    pkt.header.flags = Protocol::Flag::ACK_VALID;
    pkt.header.stream = 1;
    pkt.header.window = 17;
    pkt.header.sender_id = 0x11223344u;
    pkt.header.sender_session = 0x0102030405060708ULL;
    pkt.header.receiver_session = 0xa1a2a3a4a5a6a7a8ULL;
    pkt.header.seq = 0;
    pkt.header.ack = 9;
    pkt.header.sack = 0x3;

    const auto wire = encodeChecked(pkt);
    CHECK_EQ(wire, expected);

    Protocol::Packet decoded;
    CHECK(Protocol::decodePacket(expected.data(), expected.size(), decoded) ==
          Protocol::DecodeResult::Ok);
    CHECK_EQ(decoded.header.crc32, 0xc95e3262u);
    CHECK_EQ(decoded.header.stream, static_cast<uint8_t>(1));
    CHECK_EQ(decoded.header.window, static_cast<uint16_t>(17));
    CHECK_EQ(decoded.header.ack, 9u);
    CHECK_EQ(decoded.header.sack, 0x3u);
    CHECK(decoded.payload.empty());
}

void testSpecVectorC()
{
    std::vector<uint8_t> expected = hexToBytes(
        "5032 01 10 00 00 0000 deadbeef 1122334455667788 0000000000000000 "
        "00000000 00000000 00000000 0040 0000 86d5b20d");
    expected.insert(expected.end(), 64, 0x00);

    Protocol::Packet pkt;
    pkt.header.type = Protocol::PacketType::JOIN;
    pkt.header.flags = 0;
    pkt.header.stream = 0;
    pkt.header.window = 0;
    pkt.header.sender_id = 0xdeadbeefu;
    pkt.header.sender_session = 0x1122334455667788ULL;
    pkt.header.receiver_session = 0;
    pkt.payload.assign(64, 0x00);

    const auto wire = encodeChecked(pkt);
    CHECK_EQ(wire.size(), size_t{112});
    CHECK_EQ(wire, expected);

    Protocol::Packet decoded;
    CHECK(Protocol::decodePacket(expected.data(), expected.size(), decoded) ==
          Protocol::DecodeResult::Ok);
    CHECK_EQ(decoded.header.crc32, 0x86d5b20du);
    CHECK_EQ(decoded.header.payload_len, static_cast<uint16_t>(64));
    CHECK_EQ(decoded.payload.size(), size_t{64});
}

void testDecodeFailuresAndCorruption()
{
    Protocol::Packet sentinel;
    sentinel.header.sender_id = 0xCAFEBABEu;
    sentinel.payload = {0x99};

    // Null and truncated headers.
    CHECK(Protocol::decodePacket(nullptr, 48, sentinel) == Protocol::DecodeResult::TooShort);
    std::vector<uint8_t> short_buf(Protocol::HEADER_SIZE - 1, 0);
    CHECK(Protocol::decodePacket(short_buf.data(), 0, sentinel) == Protocol::DecodeResult::TooShort);
    CHECK(Protocol::decodePacket(short_buf.data(), short_buf.size(), sentinel) ==
          Protocol::DecodeResult::TooShort);
    CHECK_EQ(sentinel.header.sender_id, 0xCAFEBABEu);
    CHECK_EQ(sentinel.payload, (std::vector<uint8_t>{0x99}));

    // Oversized datagram (> 1200).
    std::vector<uint8_t> long_buf(Protocol::MAX_DATAGRAM + 1, 0);
    CHECK(Protocol::decodePacket(long_buf.data(), long_buf.size(), sentinel) ==
          Protocol::DecodeResult::TooLong);
    CHECK_EQ(sentinel.header.sender_id, 0xCAFEBABEu);

    // Valid baseline packet for mutation tests.
    Protocol::Packet base;
    base.header.type = Protocol::PacketType::CHAT;
    base.header.flags = Protocol::Flag::RELIABLE;
    base.header.sender_id = 42;
    base.header.sender_session = 100;
    base.header.receiver_session = 200;
    base.header.seq = 1;
    base.payload = {'t', 'e', 's', 't'};
    const auto valid_wire = encodeChecked(base);

    // Payload length mismatch.
    {
        auto mutated = valid_wire;
        mutated[41] ^= 0x01; // change payload_len low byte
        CHECK(Protocol::decodePacket(mutated.data(), mutated.size(), sentinel) ==
              Protocol::DecodeResult::BadPayloadLength);
        CHECK_EQ(sentinel.header.sender_id, 0xCAFEBABEu);
    }

    // Corrupting any non-payload_len header byte or CRC byte must trigger BadCrc.
    for (const size_t idx : {size_t{0}, size_t{2}, size_t{3}, size_t{12},
                            size_t{28}, size_t{42}, size_t{44}, size_t{47}}) {
        auto mutated = valid_wire;
        mutated[idx] ^= 0x01;
        CHECK(Protocol::decodePacket(mutated.data(), mutated.size(), sentinel) ==
              Protocol::DecodeResult::BadCrc);
        CHECK_EQ(sentinel.header.sender_id, 0xCAFEBABEu);
    }

    // Corrupting payload bytes must trigger BadCrc.
    for (size_t idx = Protocol::HEADER_SIZE; idx < valid_wire.size(); ++idx) {
        auto mutated = valid_wire;
        mutated[idx] ^= 0x80;
        CHECK(Protocol::decodePacket(mutated.data(), mutated.size(), sentinel) ==
              Protocol::DecodeResult::BadCrc);
        CHECK_EQ(sentinel.header.sender_id, 0xCAFEBABEu);
    }
}

} // namespace

int main()
{
    testByteHelpers();
    testCrc32StandardVectors();
    testPacketSizesAndLimits();
    testRoundTripHighBitsAndCanonicalFields();
    testSpecVectorA();
    testSpecVectorB();
    testSpecVectorC();
    testDecodeFailuresAndCorruption();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All RUDP codec & CRC32 tests passed.\n";
    return 0;
}
