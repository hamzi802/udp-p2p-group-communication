#include "filetransfer/chunk_messages.hpp"

#include <algorithm>

namespace cn::filetransfer {
namespace {

constexpr std::size_t kCommon = kFileIdBytes + 8 + 4;  // file, request, chunk = 44
constexpr std::size_t kDataHeader = kCommon + 2 + 2;   // + block index, count = 48

void put16(WireBytes& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v >> 8));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}
void put32(WireBytes& b, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        b.push_back(static_cast<std::uint8_t>((v >> shift) & 0xFF));
    }
}
void put64(WireBytes& b, std::uint64_t v) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        b.push_back(static_cast<std::uint8_t>((v >> shift) & 0xFF));
    }
}
std::uint16_t get16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8) | p[1]);
}
std::uint32_t get32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}
std::uint64_t get64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

void putCommon(WireBytes& b, const FileIdBytes& file, std::uint64_t requestId,
               std::uint32_t chunk) {
    b.insert(b.end(), file.begin(), file.end());
    put64(b, requestId);
    put32(b, chunk);
}

void readCommon(const WireBytes& p, FileIdBytes& file, std::uint64_t& requestId,
                std::uint32_t& chunk) {
    std::copy_n(p.begin(), kFileIdBytes, file.begin());
    requestId = get64(p.data() + kFileIdBytes);
    chunk = get32(p.data() + kFileIdBytes + 8);
}

}  // namespace

WireBytes encodeChunkRequest(const ChunkRequestMsg& m) {
    WireBytes b;
    b.reserve(kCommon);
    putCommon(b, m.file, m.requestId, m.chunk);
    return b;
}

WireBytes encodeChunkData(const ChunkDataMsg& m) {
    if (m.data.empty() || m.data.size() > kChunkMaxBlockBytes) return {};
    if (m.blockCount == 0 || m.blockCount > kChunkMaxBlocks) return {};
    if (m.blockIndex >= m.blockCount) return {};
    WireBytes b;
    b.reserve(kDataHeader + m.data.size());
    putCommon(b, m.file, m.requestId, m.chunk);
    put16(b, m.blockIndex);
    put16(b, m.blockCount);
    b.insert(b.end(), m.data.begin(), m.data.end());
    return b;
}

WireBytes encodeChunkError(const ChunkErrorMsg& m) {
    WireBytes b;
    b.reserve(kCommon + 1);
    putCommon(b, m.file, m.requestId, m.chunk);
    b.push_back(static_cast<std::uint8_t>(m.code));
    return b;
}

std::optional<ChunkRequestMsg> decodeChunkRequest(const WireBytes& p) {
    if (p.size() != kCommon) return std::nullopt;
    ChunkRequestMsg m;
    readCommon(p, m.file, m.requestId, m.chunk);
    return m;
}

std::optional<ChunkDataMsg> decodeChunkData(const WireBytes& p) {
    if (p.size() <= kDataHeader || p.size() > kDataHeader + kChunkMaxBlockBytes) {
        return std::nullopt;
    }
    ChunkDataMsg m;
    readCommon(p, m.file, m.requestId, m.chunk);
    m.blockIndex = get16(p.data() + kCommon);
    m.blockCount = get16(p.data() + kCommon + 2);
    if (m.blockCount == 0 || m.blockCount > kChunkMaxBlocks) return std::nullopt;
    if (m.blockIndex >= m.blockCount) return std::nullopt;
    m.data.assign(p.begin() + static_cast<std::ptrdiff_t>(kDataHeader), p.end());
    return m;
}

std::optional<ChunkErrorMsg> decodeChunkError(const WireBytes& p) {
    if (p.size() != kCommon + 1) return std::nullopt;
    const std::uint8_t code = p[kCommon];
    if (code < 1 || code > 3) return std::nullopt;
    ChunkErrorMsg m;
    readCommon(p, m.file, m.requestId, m.chunk);
    m.code = static_cast<ChunkErrorCode>(code);
    return m;
}

}  // namespace cn::filetransfer
