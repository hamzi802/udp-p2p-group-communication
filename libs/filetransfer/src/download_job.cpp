#include "filetransfer/download_job.hpp"

#include "hashing/sha256.hpp"

#include <exception>

namespace cn::filetransfer {

namespace {
std::error_code errc(std::errc e) { return std::make_error_code(e); }
}  // namespace

DownloadJob::DownloadJob(IChunkFetcher& fetcher, FileManifest manifest,
                         std::vector<std::vector<PeerIdentity>> holders,
                         std::filesystem::path outputDir, DownloadOptions options)
    : fetcher_(fetcher),
      manifest_(std::move(manifest)),
      holders_(std::move(holders)),
      options_(options),
      writer_(std::move(outputDir), manifest_.display_name, manifest_.file_size) {}

DownloadJob::~DownloadJob() {
    *alive_ = false;  // late completions from the fetcher become no-ops
    writer_.close();
}

std::uint32_t DownloadJob::expectedSize(std::uint32_t index) const {
    return index + 1 == manifest_.chunk_count ? manifest_.final_chunk_size
                                              : manifest_.chunk_size;
}

std::error_code DownloadJob::start(Done done) {
    if (state_ != State::Idle) return errc(std::errc::operation_in_progress);

    // ---- validate the setup before touching the disk ----
    const std::uint32_t count = manifest_.chunk_count;
    if (holders_.size() != count || manifest_.chunk_hashes.size() != count ||
        writer_.chunkCount() != count) {
        return errc(std::errc::invalid_argument);
    }
    if (count == 0) {
        if (manifest_.file_size != 0) return errc(std::errc::invalid_argument);
    } else {
        if (manifest_.chunk_size != OutputWriter::kChunkSize ||
            manifest_.final_chunk_size == 0 ||
            manifest_.final_chunk_size > manifest_.chunk_size ||
            manifest_.file_size != static_cast<std::uint64_t>(count - 1) * manifest_.chunk_size +
                                       manifest_.final_chunk_size) {
            return errc(std::errc::invalid_argument);
        }
    }

    switch (writer_.open()) {
        case WriteResult::Ok: break;
        case WriteResult::BadName: return errc(std::errc::invalid_argument);
        default: return errc(std::errc::io_error);
    }

    // ---- build the scheduler; sources are named by peer id ----
    std::vector<std::vector<std::string>> names(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        for (const auto& p : holders_[i]) {
            const std::string name = std::to_string(p.id);
            peers_.emplace(name, p);
            names[i].push_back(name);
        }
    }
    scheduler_ = std::make_unique<ChunkScheduler>(std::move(names), options_.maxPerSource,
                                                  options_.maxTotal);
    attempt_.assign(count, 0);
    done_ = std::move(done);
    state_ = State::Running;

    if (count == 0) {
        finalize();  // empty file: nothing to fetch, only verify
    } else {
        pump();
    }
    return {};
}

void DownloadJob::tick() { pump(); }

void DownloadJob::onPeerDown(PeerId id) {
    if (state_ != State::Running) return;
    const std::string name = std::to_string(id);
    if (peers_.count(name) == 0) return;
    scheduler_->markSourceDown(name);
    pump();
}

void DownloadJob::cancel() { finish(errc(std::errc::operation_canceled)); }

void DownloadJob::pump() {
    if (state_ != State::Running || pumping_) return;
    pumping_ = true;
    while (state_ == State::Running) {
        auto a = scheduler_->next();
        if (!a) break;
        if (!issue(*a)) break;
    }
    pumping_ = false;
    if (state_ != State::Running) return;

    if (scheduler_->failed()) {
        finish(errc(std::errc::host_unreachable));  // some chunk has no usable holder
    } else if (inFlight_ == 0 && rejectedStreak_ > options_.maxRejectedPumps) {
        finish(errc(std::errc::resource_unavailable_try_again));
    }
}

bool DownloadJob::issue(const Assignment& a) {
    const std::uint32_t index = a.chunk;
    const std::uint64_t attempt = ++nextAttempt_;
    attempt_[index] = attempt;
    ++inFlight_;  // before the call: the completion may run inside it

    std::weak_ptr<bool> alive = alive_;
    const bool accepted = fetcher_.fetch_chunk(
        peers_.at(a.source), ChunkKey{manifest_.file_id, index}, expectedSize(index),
        [this, alive, index, attempt](ChunkFetchResult r) {
            if (alive.expired()) return;
            onFetched(index, attempt, std::move(r));
        });
    if (!accepted) {
        // Local refusal (queue full). The completion is never called.
        --inFlight_;
        attempt_[index] = 0;
        scheduler_->requeue(index);  // not the source's fault
        ++stats_.rejected;
        ++rejectedStreak_;
        return false;
    }
    rejectedStreak_ = 0;
    return true;
}

void DownloadJob::onFetched(std::uint32_t index, std::uint64_t attempt, ChunkFetchResult r) {
    if (state_ != State::Running) return;
    if (inFlight_ > 0) --inFlight_;
    if (index >= attempt_.size() || attempt_[index] != attempt) {
        ++stats_.staleIgnored;  // we already moved this chunk to another source
        return;
    }
    attempt_[index] = 0;

    if (r.error) {  // timeout, not found, busy, link lost, ...
        ++stats_.retries;
        scheduler_->retryElsewhere(index);
        pump();
        return;
    }
    if (r.bytes.size() != expectedSize(index) ||
        hashing::sha256(r.bytes) != manifest_.chunk_hashes[index]) {
        ++stats_.retries;
        ++stats_.badChunks;
        scheduler_->retryElsewhere(index);  // never write unverified bytes
        pump();
        return;
    }

    switch (writer_.writeChunk(index, r.bytes)) {
        case WriteResult::Ok: break;
        case WriteResult::WriteFailed: finish(errc(std::errc::io_error)); return;
        default: finish(errc(std::errc::invalid_argument)); return;
    }
    if (store_ && store_->put_verified_chunk(ChunkKey{manifest_.file_id, index}, r.bytes)) {
        ++stats_.storeErrors;  // not fatal: the file on disk is still correct
    }
    scheduler_->markDone(index);
    ++stats_.chunksDone;
    stats_.bytesWritten += r.bytes.size();

    if (scheduler_->finished()) {
        finalize();
    } else {
        pump();
    }
}

void DownloadJob::finalize() {
    writer_.close();
    try {
        if (hashing::sha256_file(writer_.path().string()) != manifest_.file_id) {
            finish(errc(std::errc::bad_message));  // every chunk matched but the file does not
            return;
        }
    } catch (const std::exception&) {
        finish(errc(std::errc::io_error));
        return;
    }
    finish({});
}

void DownloadJob::finish(std::error_code ec) {
    if (state_ != State::Running) return;
    state_ = ec ? State::Failed : State::Succeeded;
    result_ = ec;
    writer_.close();
    if (ec) {
        // Never leave a partial or wrong file that looks like a real download.
        // Only plain files: the path could in principle be a device node.
        std::error_code ignore;
        if (std::filesystem::is_regular_file(writer_.path(), ignore)) {
            std::filesystem::remove(writer_.path(), ignore);
        }
    }
    Done cb = std::move(done_);
    if (cb) cb(ec);  // last: the callback may destroy this object
}

}  // namespace cn::filetransfer
