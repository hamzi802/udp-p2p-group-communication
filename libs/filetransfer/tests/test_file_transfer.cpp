#include "filetransfer/file_transfer.hpp"

#include "filetransfer/chunk_messages.hpp"
#include "hashing/sha256.hpp"

#include <deque>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace cn;
using namespace cn::filetransfer;

static int failures = 0;
#define CHECK(cond)                                                   \
    do {                                                              \
        if (!(cond)) {                                                \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; \
            ++failures;                                               \
        }                                                             \
    } while (0)

// ---- fakes ---------------------------------------------------------------

struct Sent {
    PeerId peer;
    StreamId stream;
    MessageType type;
    Bytes payload;
};

class FakeTransport : public ITransport {
public:
    explicit FakeTransport(PeerId id) : id_(id) {}
    PeerId local_id() const override { return id_; }
    SendResult send(PeerId peer, StreamId stream, MessageType type, const Bytes& payload) override {
        if (result != SendResult::OK) return result;
        sent.push_back({peer, stream, type, payload});
        return SendResult::OK;
    }
    SendResult send_unreliable(PeerId, MessageType, const Bytes&) override { return SendResult::OK; }
    SendResult send_to_addr(const NetAddress&, MessageType, const Bytes&) override {
        return SendResult::OK;
    }
    size_t cancel_queued(PeerId peer, StreamId stream) override {
        cancelled.push_back({peer, stream});
        return 0;
    }
    void set_callbacks(TransportCallbacks) override {}

    PeerId id_;
    SendResult result = SendResult::OK;
    std::vector<Sent> sent;
    std::vector<std::pair<PeerId, StreamId>> cancelled;
};

class FakeStore : public IChunkStore {
public:
    bool has_chunk(const ChunkKey& k) const override { return chunks.count(k) != 0; }
    std::error_code read_chunk(const ChunkKey& k, Bytes& out) const override {
        auto it = chunks.find(k);
        if (it == chunks.end()) return std::make_error_code(std::errc::no_such_file_or_directory);
        out = it->second;
        return {};
    }
    std::error_code put_verified_chunk(const ChunkKey& k, const Bytes& b) override {
        chunks[k] = b;
        return {};
    }
    std::optional<FileManifest> find_manifest(const FileId& id) const override {
        auto it = manifests.find(id);
        if (it == manifests.end()) return std::nullopt;
        return it->second;
    }
    std::map<ChunkKey, Bytes> chunks;
    std::map<FileId, FileManifest> manifests;
};

// ---- helpers -------------------------------------------------------------

static FileId fileId(std::uint8_t seed) {
    FileId f{};
    f.fill(seed);
    return f;
}

static Bytes makeChunk(std::size_t size, std::uint8_t seed) {
    Bytes b(size);
    for (std::size_t i = 0; i < size; ++i) b[i] = static_cast<std::uint8_t>((i * 7 + seed) & 0xFF);
    return b;
}

static FileManifest manifestFor(const FileId& id, const std::vector<Bytes>& chunks) {
    FileManifest m;
    m.file_id = id;
    m.display_name = "test.bin";
    m.chunk_size = 16384;
    m.chunk_count = static_cast<std::uint32_t>(chunks.size());
    for (const auto& c : chunks) m.chunk_hashes.push_back(hashing::sha256(c));
    return m;
}

// Delivers everything A sent to B and B sent to A until both are quiet.
static void pump(FakeTransport& ta, FileTransfer& fa, FakeTransport& tb, FileTransfer& fb) {
    for (int guard = 0; guard < 1000; ++guard) {
        if (ta.sent.empty() && tb.sent.empty()) return;
        auto fromA = ta.sent;
        auto fromB = tb.sent;
        ta.sent.clear();
        tb.sent.clear();
        for (const auto& s : fromA) fb.onMessage(ta.id_, s.type, s.payload);
        for (const auto& s : fromB) fa.onMessage(tb.id_, s.type, s.payload);
    }
}

struct Result {
    bool called = false;
    int calls = 0;
    std::error_code error;
    Bytes bytes;
};

static IChunkFetcher::Completion capture(Result& r) {
    return [&r](ChunkFetchResult res) {
        r.called = true;
        ++r.calls;
        r.error = res.error;
        r.bytes = std::move(res.bytes);
    };
}

// Server peer 1 holds the chunks; client peer 2 knows the manifest.
struct Pair {
    FakeTransport serverT{1}, clientT{2};
    FakeStore serverStore, clientStore;
    FileTransfer server{serverT}, client{clientT};
    FileId id = fileId(0xAB);
    std::vector<Bytes> chunks;
    PeerIdentity serverId{1, 100};

    Pair() {
        chunks = {makeChunk(16384, 1), makeChunk(16384, 2), makeChunk(5000, 3)};
        for (std::uint32_t i = 0; i < chunks.size(); ++i) serverStore.chunks[{id, i}] = chunks[i];
        serverStore.manifests[id] = manifestFor(id, chunks);
        clientStore.manifests[id] = manifestFor(id, chunks);
        server.setStore(serverStore);
        client.setStore(clientStore);
    }
};

// ---- tests ---------------------------------------------------------------

static void fetchWholeChunkFromPeer() {
    Pair p;
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r)));
    CHECK(p.client.activeFetches() == 1);
    CHECK(p.clientT.sent.size() == 1);
    CHECK(p.clientT.sent[0].type == 0x50 && p.clientT.sent[0].stream == 1);
    CHECK(p.clientT.sent[0].peer == 1);
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.called && !r.error);
    CHECK(r.bytes == p.chunks[0]);
    CHECK(p.client.activeFetches() == 0);
    CHECK(p.server.stats().chunksServed == 1);
}

static void shortLastChunkWorks() {
    Pair p;
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 2}, 5000, capture(r)));
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.called && !r.error && r.bytes == p.chunks[2]);
}

static void serverSendsSixteenBlocksOnStreamOne() {
    Pair p;
    ChunkRequestMsg req;
    req.file = p.id;
    req.requestId = 42;
    req.chunk = 0;
    CHECK(p.server.onMessage(2, 0x50, encodeChunkRequest(req)));
    CHECK(p.serverT.sent.size() == 16);
    for (std::size_t i = 0; i < 16; ++i) {
        const Sent& s = p.serverT.sent[i];
        CHECK(s.type == 0x51 && s.stream == 1 && s.peer == 2);
        CHECK(s.payload.size() <= 1152);
        auto m = decodeChunkData(s.payload);
        CHECK(m && m->requestId == 42 && m->blockIndex == i && m->blockCount == 16);
    }
}

static void missingChunkGivesError() {
    Pair p;
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 9}, 16384, capture(r)));
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.called);
    CHECK(r.error == std::make_error_code(std::errc::no_such_file_or_directory));
    CHECK(p.server.stats().errorsSent == 1);
}

static void corruptChunkIsRejected() {
    Pair p;
    // The server really holds different bytes than the manifest promises.
    p.serverStore.chunks[{p.id, 1}] = makeChunk(16384, 99);
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 1}, 16384, capture(r)));
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.called);
    CHECK(r.error == std::make_error_code(std::errc::bad_message));
    CHECK(r.bytes.empty());
}

static void wrongSizeIsRejected() {
    Pair p;
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 2}, 16384, capture(r)));  // really 5000
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.called && r.error == std::make_error_code(std::errc::protocol_error));
}

static void duplicateBlocksIgnored() {
    Pair p;
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r)));
    // Server answers; deliver every block twice (a retransmission).
    auto req = p.clientT.sent[0];
    p.clientT.sent.clear();
    p.server.onMessage(2, req.type, req.payload);
    auto blocks = p.serverT.sent;
    p.serverT.sent.clear();
    for (const auto& b : blocks) {
        p.client.onMessage(1, b.type, b.payload);
        if (!r.called) p.client.onMessage(1, b.type, b.payload);  // duplicate
    }
    CHECK(r.called && r.calls == 1 && !r.error && r.bytes == p.chunks[0]);
}

static void timeoutFailsAndLateDataIsIgnored() {
    Pair p;
    auto t = std::chrono::steady_clock::now();
    p.client.setClock([&t] { return t; });
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r)));
    p.client.onTimer();
    CHECK(!r.called);                                   // not yet
    t += std::chrono::milliseconds(3500);
    p.client.onTimer();
    CHECK(r.called && r.error == std::make_error_code(std::errc::timed_out));
    CHECK(p.client.activeFetches() == 0);

    // The server was slow, not dead: its data arrives after the timeout.
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.calls == 1);                                // completion not called again
    CHECK(p.client.stats().ignored > 0);
}

static void progressRestartsTheTimer() {
    Pair p;
    auto t = std::chrono::steady_clock::now();
    p.client.setClock([&t] { return t; });
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r)));
    auto req = p.clientT.sent[0];
    p.clientT.sent.clear();
    p.server.onMessage(2, req.type, req.payload);
    auto blocks = p.serverT.sent;
    t += std::chrono::milliseconds(2500);
    p.client.onMessage(1, blocks[0].type, blocks[0].payload);   // progress at 2.5 s
    t += std::chrono::milliseconds(2500);                       // 5 s total, 2.5 s since progress
    p.client.onTimer();
    CHECK(!r.called);
}

static void linkFailureFailsFetchesAndCancelsQueue() {
    Pair p;
    Result a, b;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(a)));
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 1}, 16384, capture(b)));
    p.client.onLinkFailed(1, LinkFailReason::RETRIES_EXHAUSTED);
    CHECK(a.called && a.error == std::make_error_code(std::errc::connection_aborted));
    CHECK(b.called && b.error == std::make_error_code(std::errc::connection_aborted));
    CHECK(p.client.activeFetches() == 0);
    CHECK(p.clientT.cancelled.size() == 1);
    CHECK(p.clientT.cancelled[0].first == 1 && p.clientT.cancelled[0].second == 1);
}

static void linkFailureOnlyAffectsThatPeer() {
    Pair p;
    Result a, b;
    CHECK(p.client.fetch_chunk({1, 100}, {p.id, 0}, 16384, capture(a)));
    CHECK(p.client.fetch_chunk({3, 300}, {p.id, 1}, 16384, capture(b)));
    p.client.onLinkFailed(1, LinkFailReason::LEFT);
    CHECK(a.called && !b.called);
    CHECK(p.client.activeFetches() == 1);
}

static void callbackMayStartAnotherFetch() {
    Pair p;
    Result second;
    bool started = false;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, [&](ChunkFetchResult res) {
        CHECK(res.error);                                 // first one fails (link down)
        started = p.client.fetch_chunk({3, 300}, {p.id, 1}, 16384, capture(second));
    }));
    p.client.onLinkFailed(1, LinkFailReason::LEFT);
    CHECK(started && p.client.activeFetches() == 1);
}

static void limitsAndSendErrors() {
    Pair p;
    FileTransferOptions o;
    o.maxActiveFetches = 2;
    FileTransfer small(p.clientT, o);
    Result a, b, c;
    CHECK(small.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(a)));
    CHECK(small.fetch_chunk(p.serverId, {p.id, 1}, 16384, capture(b)));
    CHECK(!small.fetch_chunk(p.serverId, {p.id, 2}, 5000, capture(c)));   // limit reached
    CHECK(!c.called);

    p.clientT.result = SendResult::QUEUE_FULL;
    FileTransfer other(p.clientT);
    CHECK(!other.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(c)));  // send refused
    CHECK(!c.called && other.activeFetches() == 0);

    p.clientT.result = SendResult::OK;
    CHECK(!other.fetch_chunk(p.serverId, {p.id, 0}, 0, capture(c)));      // bad size
    CHECK(!other.fetch_chunk(p.serverId, {p.id, 0}, 20000, capture(c)));  // bigger than a chunk
    CHECK(!other.fetch_chunk(p.serverId, {p.id, 0}, 16384, nullptr));     // no callback
}

static void dataFromWrongPeerOrUnknownRequestIgnored() {
    Pair p;
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r)));
    ChunkDataMsg m;
    m.file = p.id;
    m.requestId = 1;           // the real request id
    m.chunk = 0;
    m.blockIndex = 0;
    m.blockCount = 16;
    m.data = Bytes(1024, 1);
    p.client.onMessage(77, 0x51, encodeChunkData(m));   // wrong peer
    m.requestId = 555;
    p.client.onMessage(1, 0x51, encodeChunkData(m));    // unknown request
    CHECK(!r.called && p.client.activeFetches() == 1);
    CHECK(p.client.stats().ignored == 2);
}

static void malformedAndForeignMessages() {
    Pair p;
    CHECK(p.server.onMessage(2, 0x50, Bytes{1, 2, 3}));   // ours, but malformed: dropped
    CHECK(p.serverT.sent.empty());
    CHECK(p.server.stats().malformed == 1);
    CHECK(!p.server.onMessage(2, 0x20, Bytes{}));         // CHAT is not ours
    CHECK(p.client.onMessage(1, 0x51, Bytes(10, 0)));
    CHECK(p.client.onMessage(1, 0x52, Bytes(10, 0)));
    CHECK(p.client.stats().malformed == 2);
}

static void requestWithoutStoreGetsBusy() {
    FakeTransport t(1);
    FileTransfer ft(t);   // setStore() never called
    ChunkRequestMsg req;
    req.requestId = 5;
    ft.onMessage(2, 0x50, encodeChunkRequest(req));
    CHECK(t.sent.size() == 1 && t.sent[0].type == 0x52);
    auto e = decodeChunkError(t.sent[0].payload);
    CHECK(e && e->code == ChunkErrorCode::Busy);
}

static void unknownManifestFailsClosed() {
    Pair p;
    p.clientStore.manifests.clear();        // client forgot the file
    Result r;
    CHECK(p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r)));
    pump(p.clientT, p.client, p.serverT, p.server);
    CHECK(r.called && r.error == std::make_error_code(std::errc::invalid_argument));
}

static void logLinesAreWritten() {
    Pair p;
    std::vector<std::string> lines;
    p.client.setLogger([&](const std::string& s) { lines.push_back(s); });
    Result r;
    p.client.fetch_chunk(p.serverId, {p.id, 0}, 16384, capture(r));
    pump(p.clientT, p.client, p.serverT, p.server);
    bool sent = false, ok = false;
    for (const auto& l : lines) {
        if (l.find("SENT") != std::string::npos) sent = true;
        if (l.find("OK hash=verified") != std::string::npos) ok = true;
    }
    CHECK(sent && ok);
}

int main() {
    fetchWholeChunkFromPeer();
    shortLastChunkWorks();
    serverSendsSixteenBlocksOnStreamOne();
    missingChunkGivesError();
    corruptChunkIsRejected();
    wrongSizeIsRejected();
    duplicateBlocksIgnored();
    timeoutFailsAndLateDataIsIgnored();
    progressRestartsTheTimer();
    linkFailureFailsFetchesAndCancelsQueue();
    linkFailureOnlyAffectsThatPeer();
    callbackMayStartAnotherFetch();
    limitsAndSendErrors();
    dataFromWrongPeerOrUnknownRequestIgnored();
    malformedAndForeignMessages();
    requestWithoutStoreGetsBusy();
    unknownManifestFailsClosed();
    logLinesAreWritten();
    if (failures == 0) std::cout << "file transfer tests passed\n";
    return failures == 0 ? 0 : 1;
}
