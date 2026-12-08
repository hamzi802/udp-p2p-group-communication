#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace cn {

using PeerId = std::uint32_t; // ELI5: a small number that names one peer.
using Digest256 = std::array<std::uint8_t, 32>; // ELI5: 32 bytes that make up one SHA-256 fingerprint.
using FileId = Digest256; // ELI5: the whole-file fingerprint also acts as its ID.
using Bytes = std::vector<std::uint8_t>; // ELI5: a growable list of raw bytes.

struct PeerIdentity {
    PeerId id{}; // ELI5: say which peer this is.
    std::uint64_t session{}; // ELI5: say which run or link incarnation this identity belongs to.

    // ELI5: two peer identities match only if both numbers match.
    friend bool operator==(const PeerIdentity& lhs, const PeerIdentity& rhs) noexcept {
        return lhs.id == rhs.id && lhs.session == rhs.session; // ELI5: compare the peer number and its session.
    }
    // ELI5: report that the two complete identities do not match.
    friend bool operator!=(const PeerIdentity& lhs, const PeerIdentity& rhs) noexcept {
        return !(lhs == rhs); // ELI5: reuse the equality check and flip its answer.
    }
    // ELI5: sort peers by number, then by session when numbers match.
    friend bool operator<(const PeerIdentity& lhs, const PeerIdentity& rhs) noexcept {
        return lhs.id < rhs.id || (lhs.id == rhs.id && lhs.session < rhs.session); // ELI5: keep peer lists in a repeatable order.
    }
};

struct ChunkKey {
    FileId file_id{}; // ELI5: say which file owns this piece.
    std::uint32_t index{}; // ELI5: say where the piece sits in that file.

    // ELI5: two piece keys match only if file and piece number both match.
    friend bool operator==(const ChunkKey& lhs, const ChunkKey& rhs) noexcept {
        return lhs.file_id == rhs.file_id && lhs.index == rhs.index; // ELI5: compare both parts of the key.
    }
    // ELI5: report that the two piece keys do not match.
    friend bool operator!=(const ChunkKey& lhs, const ChunkKey& rhs) noexcept {
        return !(lhs == rhs); // ELI5: reuse equality and flip its answer.
    }
    // ELI5: sort by file ID first, then by piece number.
    friend bool operator<(const ChunkKey& lhs, const ChunkKey& rhs) noexcept {
        return lhs.file_id < rhs.file_id || // ELI5: put different files in fingerprint order...
               (lhs.file_id == rhs.file_id && lhs.index < rhs.index); // ELI5: ...then order pieces inside the same file.
    }
};

struct FileManifest {
    FileId file_id{}; // ELI5: fingerprint ID for the complete file.
    std::string display_name; // ELI5: friendly name for people; not a storage path.
    std::uint64_t file_size{}; // ELI5: total number of bytes in the file.
    std::uint32_t chunk_size{}; // ELI5: size of each normal piece.
    std::uint32_t chunk_count{}; // ELI5: number of pieces in the file.
    std::uint32_t final_chunk_size{}; // ELI5: exact size of the last piece.
    std::vector<Digest256> chunk_hashes; // ELI5: one fingerprint for each piece, in order.
};

namespace message_type {
inline constexpr std::uint8_t catalog_request = 0x30; // ELI5: ask a peer to send its file list.
inline constexpr std::uint8_t file_announce = 0x31; // ELI5: tell peers the basic facts about a file.
inline constexpr std::uint8_t manifest_page = 0x32; // ELI5: send some of the file's piece fingerprints.
inline constexpr std::uint8_t have_page = 0x33; // ELI5: send some of a peer's yes-or-no piece checklist.
} // namespace message_type

} // namespace cn
