#pragma once

#include "common/file_types.hpp"
#include "common/transport.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <system_error>
#include <vector>

namespace cn {

struct ChunkFetchResult {
    std::error_code error; // ELI5: empty means the fetch succeeded.
    Bytes bytes; // ELI5: contains the downloaded piece when successful.
};

class IStoragePeerDirectory {
public:
    virtual ~IStoragePeerDirectory() = default; // ELI5: allow safe cleanup through this shared promise.
    virtual std::vector<PeerIdentity> active_peers() const = 0; // ELI5: return connected peers and their session values.
};

class IChunkStore {
public:
    virtual ~IChunkStore() = default; // ELI5: allow safe cleanup through this shared promise.
    virtual bool has_chunk(const ChunkKey& key) const = 0; // ELI5: answer whether a saved piece exists.
    virtual std::error_code read_chunk(const ChunkKey& key, Bytes& output) const = 0; // ELI5: copy a piece to output or report why it could not be read.
    virtual std::error_code put_verified_chunk(const ChunkKey& key, const Bytes& bytes) = 0; // ELI5: save bytes only after their fingerprint check succeeds.
    virtual std::optional<FileManifest> find_manifest(const FileId& file_id) const = 0; // ELI5: return the file card if this store knows it.
};

class IChunkFetcher {
public:
    using Completion = std::function<void(ChunkFetchResult)>; // ELI5: name the callback that hears when a download finishes.

    virtual ~IChunkFetcher() = default; // ELI5: allow safe cleanup through this shared promise.
    virtual bool fetch_chunk(PeerIdentity source,
                             const ChunkKey& key,
                             std::uint32_t expected_size,
                             Completion completion) = 0; // ELI5: ask one peer for a piece and report the result later.
};

} // namespace cn
