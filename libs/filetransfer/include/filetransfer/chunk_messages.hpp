#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace cn::filetransfer {

// Message types from docs/protocol.md section 6. All are reliable, on stream 1.
constexpr std::uint8_t kChunkRequestType = 0x50;
constexpr std::uint8_t kChunkDataType = 0x51;
constexpr std::uint8_t kChunkErrorType = 0x52;

constexpr std::size_t kFileIdBytes = 32;
constexpr std::size_t kChunkMaxBlockBytes = 1024;
constexpr std::size_t kChunkMaxBlocks = 16;
constexpr std::size_t kChunkMaxPayload = 1152;  // protocol MAX_PAYLOAD

using FileIdBytes = std::array<std::uint8_t, kFileIdBytes>;
using WireBytes = std::vector<std::uint8_t>;

enum class ChunkErrorCode : std::uint8_t {
    NotFound = 1,
    Busy = 2,
    BadRequest = 3,
};

// CHUNK_REQUEST payload (44 bytes): file id, request id, chunk index.
struct ChunkRequestMsg {
    FileIdBytes file{};
    std::uint64_t requestId = 0;
    std::uint32_t chunk = 0;
};

// CHUNK_DATA payload (48 + 1..1024 bytes): the three fields above,
// block index, block count, then the block bytes.
struct ChunkDataMsg {
    FileIdBytes file{};
    std::uint64_t requestId = 0;
    std::uint32_t chunk = 0;
    std::uint16_t blockIndex = 0;
    std::uint16_t blockCount = 0;
    WireBytes data;
};

// CHUNK_ERROR payload (45 bytes): the three fields above, then an error code.
struct ChunkErrorMsg {
    FileIdBytes file{};
    std::uint64_t requestId = 0;
    std::uint32_t chunk = 0;
    ChunkErrorCode code = ChunkErrorCode::NotFound;
};

WireBytes encodeChunkRequest(const ChunkRequestMsg& m);
WireBytes encodeChunkData(const ChunkDataMsg& m);
WireBytes encodeChunkError(const ChunkErrorMsg& m);

std::optional<ChunkRequestMsg> decodeChunkRequest(const WireBytes& payload);
std::optional<ChunkDataMsg> decodeChunkData(const WireBytes& payload);
std::optional<ChunkErrorMsg> decodeChunkError(const WireBytes& payload);

}  // namespace cn::filetransfer
