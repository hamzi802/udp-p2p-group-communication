#pragma once
#include "common/file_types.hpp"
#include "common/storage_interfaces.hpp"
#include "filetransfer/chunk_scheduler.hpp"
#include "filetransfer/output_writer.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace cn::filetransfer {

struct DownloadOptions {
    std::size_t maxPerSource = 2;       // requests in flight per source
    std::size_t maxTotal = 4;           // requests in flight for this job
    std::size_t maxRejectedPumps = 50;  // fetcher refused this many times in a row
};

struct DownloadStats {
    std::size_t chunksDone = 0;
    std::size_t retries = 0;       // chunks re-requested from another source
    std::size_t badChunks = 0;     // wrong size or hash (subset of retries)
    std::size_t rejected = 0;      // fetch_chunk() returned false
    std::size_t staleIgnored = 0;  // late answers for an abandoned attempt
    std::size_t storeErrors = 0;   // optional store refused a verified chunk
    std::uint64_t bytesWritten = 0;
};

// Downloads one whole file. Single-threaded and non-blocking: it never waits,
// it reacts to completions from the fetcher. The caller must keep calling
// tick() now and then (for example from the same timer as FileTransfer).
class DownloadJob {
public:
    // Called exactly once when the job ends. Empty error_code means the file
    // is complete AND its SHA-256 matches the file id.
    using Done = std::function<void(std::error_code)>;

    // holders[i] = peers that hold chunk i (one entry per chunk).
    DownloadJob(IChunkFetcher& fetcher, FileManifest manifest,
                std::vector<std::vector<PeerIdentity>> holders,
                std::filesystem::path outputDir, DownloadOptions options = {});
    ~DownloadJob();
    DownloadJob(const DownloadJob&) = delete;
    DownloadJob& operator=(const DownloadJob&) = delete;

    // Optional: also hand every verified chunk to the local store.
    void setStore(IChunkStore* store) { store_ = store; }

    // Returns an error (and never calls done) if the setup is invalid.
    // Otherwise done is called later, possibly before start() returns.
    std::error_code start(Done done);

    void tick();                // retry chunks the fetcher refused earlier
    void onPeerDown(PeerId id); // a source left or crashed: move its chunks
    void cancel();              // ends with operation_canceled, removes output

    bool running() const { return state_ == State::Running; }
    bool finished() const { return state_ == State::Succeeded || state_ == State::Failed; }
    std::error_code result() const { return result_; }
    std::filesystem::path outputPath() const { return writer_.path(); }
    const DownloadStats& stats() const { return stats_; }

private:
    enum class State { Idle, Running, Succeeded, Failed };

    void pump();
    bool issue(const Assignment& a);
    void onFetched(std::uint32_t index, std::uint64_t attempt, ChunkFetchResult result);
    void finalize();
    void finish(std::error_code ec);
    std::uint32_t expectedSize(std::uint32_t index) const;

    IChunkFetcher& fetcher_;
    FileManifest manifest_;
    std::vector<std::vector<PeerIdentity>> holders_;
    DownloadOptions options_;
    OutputWriter writer_;
    IChunkStore* store_ = nullptr;

    std::unique_ptr<ChunkScheduler> scheduler_;
    std::unordered_map<std::string, PeerIdentity> peers_;  // scheduler name -> peer
    std::vector<std::uint64_t> attempt_;  // id of the live attempt per chunk, 0 = none
    std::uint64_t nextAttempt_ = 0;
    std::size_t inFlight_ = 0;
    std::size_t rejectedStreak_ = 0;
    bool pumping_ = false;

    State state_ = State::Idle;
    std::error_code result_;
    Done done_;
    DownloadStats stats_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace cn::filetransfer
