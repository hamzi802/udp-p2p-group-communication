#pragma once
#include "common/storage_interfaces.hpp"
#include "common/transport.hpp"
#include "filetransfer/block_assembler.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace cn::filetransfer {

struct FileTransferOptions {
    std::size_t maxActiveFetches = 8;                 // fetches in flight at once
    std::chrono::milliseconds requestTimeout{3000};   // no progress for this long = timed out
};

struct FileTransferStats {
    std::size_t chunksServed = 0;     // chunks sent to other peers
    std::size_t errorsSent = 0;       // CHUNK_ERROR replies sent
    std::size_t fetchesStarted = 0;
    std::size_t fetchesCompleted = 0; // finished with success
    std::size_t fetchesFailed = 0;    // finished with an error
    std::size_t malformed = 0;        // payloads that did not decode
    std::size_t ignored = 0;          // late, unknown or wrong-peer messages
};

// Moves chunks between peers over ITransport stream 1 (CHUNK_REQUEST / DATA / ERROR).
//   - fetch_chunk(): ask ONE peer for ONE chunk, collect its blocks, check the size
//     and SHA-256, then call the completion exactly once.
//   - onMessage(): answers requests from other peers using IChunkStore and
//     feeds replies to pending fetches.
// Single threaded: call everything from the main event loop. Never blocks.
// FileTransfer does NOT call ITransport::set_callbacks (the app owns that);
// PeerApp forwards messages and link failures to onMessage / onLinkFailed.
//
// Error codes passed to completions:
//   timed_out                     no progress before the timeout
//   connection_aborted            the link to the source failed
//   no_such_file_or_directory     the source does not have the chunk
//   resource_unavailable_try_again  the source is busy
//   invalid_argument              the source rejected the request
//   protocol_error                bad blocks or wrong chunk size
//   bad_message                   SHA-256 of the chunk does not match the manifest
class FileTransfer final : public cn::IChunkFetcher {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    using Logger = std::function<void(const std::string&)>;

    explicit FileTransfer(cn::ITransport& transport, FileTransferOptions options = {});

    // FileStore needs the fetcher and FileTransfer needs the store, so the store
    // is attached after both exist. Until then requests from peers get CHUNK_ERROR
    // (Busy) and fetched chunks are not hash-checked here.
    void setStore(cn::IChunkStore& store);
    void setClock(Clock clock);    // for tests
    void setLogger(Logger logger);

    // IChunkFetcher. Returns false (and never calls completion) if the request
    // could not be queued: too many active fetches, bad arguments or a send error.
    bool fetch_chunk(cn::PeerIdentity source, const cn::ChunkKey& key,
                     std::uint32_t expected_size, Completion completion) override;

    // Returns true if the message type is one of ours (0x50-0x52), even if the
    // payload was malformed and dropped.
    bool onMessage(cn::PeerId from, cn::MessageType type, const cn::Bytes& payload);

    // Drops queued bulk messages to that peer and fails every fetch that used it.
    void onLinkFailed(cn::PeerId peer, cn::LinkFailReason reason);

    // Call regularly (about once a second). Fails fetches that made no progress.
    void onTimer();

    std::size_t activeFetches() const { return fetches_.size(); }
    const FileTransferStats& stats() const { return stats_; }

private:
    struct Fetch {
        cn::PeerIdentity source;
        cn::ChunkKey key;
        std::uint32_t expectedSize = 0;
        Completion completion;
        BlockAssembler assembler;
        std::chrono::steady_clock::time_point deadline;
    };

    void serveRequest(cn::PeerId from, const std::vector<std::uint8_t>& payload);
    void handleData(cn::PeerId from, const std::vector<std::uint8_t>& payload);
    void handleError(cn::PeerId from, const std::vector<std::uint8_t>& payload);
    void sendError(cn::PeerId to, const std::array<std::uint8_t, 32>& file,
                   std::uint64_t requestId, std::uint32_t chunk, std::uint8_t code);
    void finish(std::uint64_t id, std::error_code error, cn::Bytes bytes);
    std::chrono::steady_clock::time_point now() const;
    void log(const std::string& line) const;

    cn::ITransport& transport_;
    cn::IChunkStore* store_ = nullptr;
    FileTransferOptions options_;
    Clock clock_;
    Logger logger_;
    std::uint64_t nextRequestId_ = 1;
    std::map<std::uint64_t, Fetch> fetches_;
    FileTransferStats stats_;
};

}  // namespace cn::filetransfer
