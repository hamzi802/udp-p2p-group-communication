#include "filetransfer/file_transfer.hpp"

#include "filetransfer/chunk_messages.hpp"
#include "hashing/sha256.hpp"

#include <algorithm>
#include <system_error>
#include <utility>

namespace cn::filetransfer {
namespace {

constexpr cn::StreamId kBulkStream = 1;
constexpr std::size_t kMaxChunkBytes = kChunkMaxBlockBytes * kChunkMaxBlocks;  // 16 KiB

std::error_code makeError(std::errc e) { return std::make_error_code(e); }

std::string shortId(const std::array<std::uint8_t, 32>& id) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 4; ++i) {
        s += hex[id[static_cast<std::size_t>(i)] >> 4];
        s += hex[id[static_cast<std::size_t>(i)] & 0x0F];
    }
    return s;
}

}  // namespace

FileTransfer::FileTransfer(cn::ITransport& transport, FileTransferOptions options)
    : transport_(transport),
      options_(options),
      clock_([] { return std::chrono::steady_clock::now(); }) {}

void FileTransfer::setStore(cn::IChunkStore& store) { store_ = &store; }
void FileTransfer::setClock(Clock clock) { clock_ = std::move(clock); }
void FileTransfer::setLogger(Logger logger) { logger_ = std::move(logger); }

std::chrono::steady_clock::time_point FileTransfer::now() const { return clock_(); }

void FileTransfer::log(const std::string& line) const {
    if (logger_) logger_(line);
}

// ---------------------------------------------------------------- fetching

bool FileTransfer::fetch_chunk(cn::PeerIdentity source, const cn::ChunkKey& key,
                               std::uint32_t expected_size, Completion completion) {
    if (!completion || expected_size == 0 || expected_size > kMaxChunkBytes) return false;
    if (fetches_.size() >= options_.maxActiveFetches) return false;

    const std::uint64_t id = nextRequestId_++;
    Fetch f;
    f.source = source;
    f.key = key;
    f.expectedSize = expected_size;
    f.completion = std::move(completion);
    f.deadline = now() + options_.requestTimeout;
    // Register before sending: a fast transport may answer inside send().
    fetches_.emplace(id, std::move(f));

    ChunkRequestMsg req;
    req.file = key.file_id;
    req.requestId = id;
    req.chunk = key.index;
    const cn::SendResult r =
        transport_.send(source.id, kBulkStream, kChunkRequestType, encodeChunkRequest(req));
    if (r != cn::SendResult::OK) {
        fetches_.erase(id);
        log("REQ id=" + std::to_string(id) + " chunk=" + std::to_string(key.index) +
            " src=" + std::to_string(source.id) + " SEND_FAILED " + cn::sendResultText(r));
        return false;
    }
    ++stats_.fetchesStarted;
    log("REQ id=" + std::to_string(id) + " file=" + shortId(key.file_id) +
        " chunk=" + std::to_string(key.index) + " src=" + std::to_string(source.id) + " SENT");
    return true;
}

void FileTransfer::finish(std::uint64_t id, std::error_code error, cn::Bytes bytes) {
    auto it = fetches_.find(id);
    if (it == fetches_.end()) return;
    Completion done = std::move(it->second.completion);
    const std::uint32_t chunk = it->second.key.index;
    const cn::PeerId src = it->second.source.id;
    fetches_.erase(it);  // erase first: the callback may start a new fetch

    if (error) {
        ++stats_.fetchesFailed;
        log("REQ id=" + std::to_string(id) + " chunk=" + std::to_string(chunk) +
            " src=" + std::to_string(src) + " FAILED reason=" + error.message());
    } else {
        ++stats_.fetchesCompleted;
        log("REQ id=" + std::to_string(id) + " chunk=" + std::to_string(chunk) +
            " src=" + std::to_string(src) + " OK hash=verified");
    }
    cn::ChunkFetchResult result;
    result.error = error;
    result.bytes = std::move(bytes);
    done(std::move(result));
}

// ---------------------------------------------------------------- messages

bool FileTransfer::onMessage(cn::PeerId from, cn::MessageType type, const cn::Bytes& payload) {
    switch (type) {
        case kChunkRequestType: serveRequest(from, payload); return true;
        case kChunkDataType: handleData(from, payload); return true;
        case kChunkErrorType: handleError(from, payload); return true;
        default: return false;
    }
}

void FileTransfer::sendError(cn::PeerId to, const std::array<std::uint8_t, 32>& file,
                             std::uint64_t requestId, std::uint32_t chunk, std::uint8_t code) {
    ChunkErrorMsg e;
    e.file = file;
    e.requestId = requestId;
    e.chunk = chunk;
    e.code = static_cast<ChunkErrorCode>(code);
    if (transport_.send(to, kBulkStream, kChunkErrorType, encodeChunkError(e)) ==
        cn::SendResult::OK) {
        ++stats_.errorsSent;
    }
}

void FileTransfer::serveRequest(cn::PeerId from, const std::vector<std::uint8_t>& payload) {
    const auto req = decodeChunkRequest(payload);
    if (!req) {
        ++stats_.malformed;
        return;  // invalid packets are dropped silently (protocol section 7)
    }
    const auto busy = static_cast<std::uint8_t>(ChunkErrorCode::Busy);
    const auto notFound = static_cast<std::uint8_t>(ChunkErrorCode::NotFound);
    if (store_ == nullptr) {
        sendError(from, req->file, req->requestId, req->chunk, busy);
        return;
    }
    cn::Bytes bytes;
    const cn::ChunkKey key{req->file, req->chunk};
    if (store_->read_chunk(key, bytes) || bytes.empty() || bytes.size() > kMaxChunkBytes) {
        sendError(from, req->file, req->requestId, req->chunk, notFound);
        log("SERVE req=" + std::to_string(req->requestId) + " chunk=" + std::to_string(req->chunk) +
            " to=" + std::to_string(from) + " NOT_FOUND");
        return;
    }

    const std::size_t count = (bytes.size() + kChunkMaxBlockBytes - 1) / kChunkMaxBlockBytes;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t begin = i * kChunkMaxBlockBytes;
        const std::size_t end = std::min(bytes.size(), begin + kChunkMaxBlockBytes);
        ChunkDataMsg m;
        m.file = req->file;
        m.requestId = req->requestId;
        m.chunk = req->chunk;
        m.blockIndex = static_cast<std::uint16_t>(i);
        m.blockCount = static_cast<std::uint16_t>(count);
        m.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(begin),
                      bytes.begin() + static_cast<std::ptrdiff_t>(end));
        const cn::SendResult r =
            transport_.send(from, kBulkStream, kChunkDataType, encodeChunkData(m));
        if (r != cn::SendResult::OK) {
            // Blocks already queued are still delivered in order; the requester
            // will time out and ask another holder.
            log("SERVE req=" + std::to_string(req->requestId) + " block=" + std::to_string(i) +
                " SEND_FAILED " + cn::sendResultText(r));
            if (i == 0) sendError(from, req->file, req->requestId, req->chunk, busy);
            return;
        }
    }
    ++stats_.chunksServed;
    log("SERVE req=" + std::to_string(req->requestId) + " chunk=" + std::to_string(req->chunk) +
        " to=" + std::to_string(from) + " blocks=" + std::to_string(count));
}

void FileTransfer::handleData(cn::PeerId from, const std::vector<std::uint8_t>& payload) {
    const auto msg = decodeChunkData(payload);
    if (!msg) {
        ++stats_.malformed;
        return;
    }
    auto it = fetches_.find(msg->requestId);
    if (it == fetches_.end() || it->second.source.id != from ||
        it->second.key.file_id != msg->file || it->second.key.index != msg->chunk) {
        ++stats_.ignored;  // late data after a timeout/cancel, or from the wrong peer
        return;
    }
    Fetch& f = it->second;
    const std::uint64_t id = it->first;

    switch (f.assembler.addBlock(msg->blockIndex, msg->blockCount, msg->data)) {
        case BlockResult::Duplicate:
            return;  // a retransmitted block changes nothing
        case BlockResult::Accepted:
            f.deadline = now() + options_.requestTimeout;  // progress: restart the timer
            break;
        default:
            finish(id, makeError(std::errc::protocol_error), {});
            return;
    }
    if (!f.assembler.complete()) return;

    cn::Bytes chunk = f.assembler.data();
    if (chunk.size() != f.expectedSize) {
        finish(id, makeError(std::errc::protocol_error), {});
        return;
    }
    if (store_ != nullptr) {
        const auto manifest = store_->find_manifest(f.key.file_id);
        if (!manifest || f.key.index >= manifest->chunk_hashes.size()) {
            finish(id, makeError(std::errc::invalid_argument), {});
            return;
        }
        if (cn::hashing::sha256(chunk) != manifest->chunk_hashes[f.key.index]) {
            finish(id, makeError(std::errc::bad_message), {});  // corrupted data
            return;
        }
    }
    finish(id, {}, std::move(chunk));
}

void FileTransfer::handleError(cn::PeerId from, const std::vector<std::uint8_t>& payload) {
    const auto msg = decodeChunkError(payload);
    if (!msg) {
        ++stats_.malformed;
        return;
    }
    auto it = fetches_.find(msg->requestId);
    if (it == fetches_.end() || it->second.source.id != from ||
        it->second.key.file_id != msg->file || it->second.key.index != msg->chunk) {
        ++stats_.ignored;
        return;
    }
    std::errc e = std::errc::invalid_argument;
    if (msg->code == ChunkErrorCode::NotFound) e = std::errc::no_such_file_or_directory;
    if (msg->code == ChunkErrorCode::Busy) e = std::errc::resource_unavailable_try_again;
    finish(it->first, makeError(e), {});
}

// ---------------------------------------------------------------- failures

void FileTransfer::onLinkFailed(cn::PeerId peer, cn::LinkFailReason reason) {
    // Messages never transmitted are dropped. Packets already in flight keep being
    // retried by the transport, so late data is simply ignored (not in fetches_).
    const std::size_t dropped = transport_.cancel_queued(peer, kBulkStream);
    log("LINK_FAILED peer=" + std::to_string(peer) + " reason=" + cn::linkFailReasonText(reason) +
        " dropped_queued=" + std::to_string(dropped));

    std::vector<std::uint64_t> ids;
    for (const auto& kv : fetches_) {
        if (kv.second.source.id == peer) ids.push_back(kv.first);
    }
    for (const std::uint64_t id : ids) {
        finish(id, makeError(std::errc::connection_aborted), {});
    }
}

void FileTransfer::onTimer() {
    const auto t = now();
    std::vector<std::uint64_t> expired;
    for (const auto& kv : fetches_) {
        if (t >= kv.second.deadline) expired.push_back(kv.first);
    }
    for (const std::uint64_t id : expired) {
        finish(id, makeError(std::errc::timed_out), {});
    }
}

}  // namespace cn::filetransfer
