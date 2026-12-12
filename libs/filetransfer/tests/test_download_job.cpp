#include "filetransfer/download_job.hpp"

#include "hashing/sha256.hpp"

#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace cn;
using namespace cn::filetransfer;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(cond)                                                   \
    do {                                                              \
        if (!(cond)) {                                                \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; \
            ++failures;                                               \
        }                                                             \
    } while (0)

// ---- test file and manifest ----------------------------------------------

constexpr std::uint32_t kChunk = OutputWriter::kChunkSize;

struct Fixture {
    Bytes content;
    FileManifest manifest;
    fs::path outDir;

    explicit Fixture(const std::string& name, std::size_t size = 5 * kChunk + 1000) {
        content.resize(size);
        for (std::size_t i = 0; i < size; ++i) {
            content[i] = static_cast<std::uint8_t>((i * 31 + i / 7) & 0xFF);
        }
        manifest.display_name = name + ".bin";
        manifest.file_size = size;
        manifest.chunk_size = kChunk;
        manifest.chunk_count = static_cast<std::uint32_t>((size + kChunk - 1) / kChunk);
        manifest.final_chunk_size =
            static_cast<std::uint32_t>(size - (manifest.chunk_count - 1) * std::size_t{kChunk});
        manifest.file_id = hashing::sha256(content);
        for (std::uint32_t i = 0; i < manifest.chunk_count; ++i) {
            manifest.chunk_hashes.push_back(hashing::sha256(chunk(i)));
        }
        outDir = fs::temp_directory_path() / ("dj_test_" + name);
        fs::remove_all(outDir);
    }
    ~Fixture() { std::error_code ec; fs::remove_all(outDir, ec); }

    Bytes chunk(std::uint32_t i) const {
        const std::size_t start = std::size_t{i} * kChunk;
        const std::size_t len = std::min<std::size_t>(kChunk, content.size() - start);
        return Bytes(content.begin() + static_cast<std::ptrdiff_t>(start),
                     content.begin() + static_cast<std::ptrdiff_t>(start + len));
    }
    std::vector<std::vector<PeerIdentity>> holders(std::vector<PeerId> ids) const {
        std::vector<PeerIdentity> peers;
        for (auto id : ids) peers.push_back(PeerIdentity{id, 1});
        return std::vector<std::vector<PeerIdentity>>(manifest.chunk_count, peers);
    }
    Bytes readOutput(const fs::path& p) const {
        std::ifstream in(p, std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(in), {});
    }
};

// ---- fake fetcher: requests queue up, the test decides how they end ------

struct Request {
    PeerIdentity peer;
    ChunkKey key;
    std::uint32_t size;
    IChunkFetcher::Completion done;
};

class FakeFetcher final : public IChunkFetcher {
public:
    // policy(request) -> result. Returning nullopt keeps the request held.
    std::function<std::optional<ChunkFetchResult>(const Request&)> policy;
    std::size_t rejectNext = 0;   // refuse this many calls (queue full)
    bool rejectAlways = false;
    std::deque<Request> held;
    std::vector<PeerId> asked;    // every accepted request, in order

    bool fetch_chunk(PeerIdentity source, const ChunkKey& key, std::uint32_t size,
                     Completion completion) override {
        if (rejectAlways) return false;
        if (rejectNext > 0) { --rejectNext; return false; }
        asked.push_back(source.id);
        queue_.push_back(Request{source, key, size, std::move(completion)});
        return true;
    }

    // Answer queued requests (those the policy does not hold) until none remain.
    void run() {
        bool progress = true;
        while (progress) {
            progress = false;
            for (std::size_t n = queue_.size(); n > 0; --n) {
                Request r = std::move(queue_.front());
                queue_.pop_front();
                auto res = policy ? policy(r) : std::nullopt;
                if (res) { progress = true; r.done(std::move(*res)); }
                else held.push_back(std::move(r));
            }
        }
    }
    // Fail every held request that was sent to this peer, as FileTransfer
    // would after a link failure.
    void failHeld(PeerId id, std::errc e) {
        std::deque<Request> keep;
        std::deque<Request> fail;
        for (auto& r : held) (r.peer.id == id ? fail : keep).push_back(std::move(r));
        held = std::move(keep);
        for (auto& r : fail) r.done(ChunkFetchResult{std::make_error_code(e), {}});
    }
    void releaseHeld() {
        while (!held.empty()) { queue_.push_back(std::move(held.front())); held.pop_front(); }
    }

private:
    std::deque<Request> queue_;
};

static ChunkFetchResult ok(const Fixture& f, const Request& r) {
    return ChunkFetchResult{{}, f.chunk(r.key.index)};
}
static ChunkFetchResult err(std::errc e) { return ChunkFetchResult{std::make_error_code(e), {}}; }

struct Outcome { bool called = false; std::error_code ec; };

// ---- scenarios ------------------------------------------------------------

static void happyPath() {
    Fixture f("happy");
    FakeFetcher net;
    net.policy = [&](const Request& r) { return ok(f, r); };
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(out.called && !out.ec);
    CHECK(job.finished() && !job.running());
    CHECK(f.readOutput(job.outputPath()) == f.content);
    CHECK(job.stats().chunksDone == f.manifest.chunk_count);
    CHECK(job.stats().bytesWritten == f.content.size());
    CHECK(job.stats().retries == 0);
    // both sources were used
    bool one = false, two = false;
    for (auto id : net.asked) { one |= id == 1; two |= id == 2; }
    CHECK(one && two);
}

static void corruptChunkRetriedElsewhere() {
    Fixture f("corrupt");
    FakeFetcher net;
    net.policy = [&](const Request& r) {
        ChunkFetchResult res = ok(f, r);
        if (r.peer.id == 1 && r.key.index == 2) res.bytes[10] ^= 0xFF;  // flipped byte
        return res;
    };
    // chunk 2 is offered by peer 1 first, then peer 2
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(out.called && !out.ec);
    CHECK(f.readOutput(job.outputPath()) == f.content);  // bad bytes never reached disk
    CHECK(job.stats().badChunks >= 1);
    CHECK(job.stats().retries >= 1);
}

static void corruptEverywhereFails() {
    Fixture f("corruptall");
    FakeFetcher net;
    net.policy = [&](const Request& r) {
        ChunkFetchResult res = ok(f, r);
        if (r.key.index == 3) res.bytes[0] ^= 0x01;  // every holder serves bad data
        return res;
    };
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(out.called && out.ec == std::make_error_code(std::errc::host_unreachable));
    CHECK(!fs::exists(job.outputPath()));  // no partial file left behind
}

static void wrongSizeIsRejected() {
    Fixture f("wrongsize");
    FakeFetcher net;
    net.policy = [&](const Request& r) {
        ChunkFetchResult res = ok(f, r);
        if (r.peer.id == 1 && r.key.index == 5) res.bytes.pop_back();  // short final chunk
        return res;
    };
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(out.called && !out.ec);
    CHECK(f.readOutput(job.outputPath()) == f.content);
}

static void missingChunkFallsBackThenFails() {
    {   // peer 1 says NotFound for chunk 1, peer 2 has it
        Fixture f("missing1");
        FakeFetcher net;
        net.policy = [&](const Request& r) -> std::optional<ChunkFetchResult> {
            if (r.peer.id == 1 && r.key.index == 1) return err(std::errc::no_such_file_or_directory);
            return ok(f, r);
        };
        DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
        Outcome out;
        CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
        net.run();
        CHECK(out.called && !out.ec);
        CHECK(f.readOutput(job.outputPath()) == f.content);
    }
    {   // the only holder does not have chunk 1
        Fixture f("missing2");
        FakeFetcher net;
        net.policy = [&](const Request& r) -> std::optional<ChunkFetchResult> {
            if (r.key.index == 1) return err(std::errc::no_such_file_or_directory);
            return ok(f, r);
        };
        DownloadJob job(net, f.manifest, f.holders({1}), f.outDir);
        Outcome out;
        CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
        net.run();
        CHECK(out.called && out.ec == std::make_error_code(std::errc::host_unreachable));
        CHECK(!fs::exists(job.outputPath()));
    }
}

static void fullQueueIsRetriedNotFatal() {
    Fixture f("queue1");
    FakeFetcher net;
    net.policy = [&](const Request& r) { return ok(f, r); };
    net.rejectNext = 3;  // the very first calls are refused, even with ONE source
    DownloadJob job(net, f.manifest, f.holders({1}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    CHECK(!out.called);  // nothing in flight, waiting for tick()
    for (int i = 0; i < 10 && !out.called; ++i) { job.tick(); net.run(); }
    CHECK(out.called && !out.ec);
    CHECK(job.stats().rejected == 3);
    CHECK(f.readOutput(job.outputPath()) == f.content);
}

static void fullQueueForeverFails() {
    Fixture f("queue2");
    FakeFetcher net;
    net.rejectAlways = true;
    DownloadOptions opt;
    opt.maxRejectedPumps = 5;
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir, opt);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    for (int i = 0; i < 20 && !out.called; ++i) job.tick();
    CHECK(out.called && out.ec == std::make_error_code(std::errc::resource_unavailable_try_again));
    CHECK(!fs::exists(job.outputPath()));
}

static void writeFailureIsFatal() {
    // /dev/full accepts open() but every write fails with ENOSPC.
    if (!fs::exists("/dev/full")) { std::cout << "  (skipped: no /dev/full)\n"; return; }
    Fixture f("writefail");
    f.manifest.display_name = "full";
    FakeFetcher net;
    net.policy = [&](const Request& r) { return ok(f, r); };
    DownloadJob job(net, f.manifest, f.holders({1, 2}), "/dev");
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(out.called && out.ec == std::make_error_code(std::errc::io_error));
    CHECK(fs::exists("/dev/full"));  // the cleanup must never delete a device
}

static void sourceCrashFailsOver() {
    Fixture f("crash");
    FakeFetcher net;
    // peer 1 never answers (it is about to crash); peer 2 answers at once
    net.policy = [&](const Request& r) -> std::optional<ChunkFetchResult> {
        if (r.peer.id == 1) return std::nullopt;
        return ok(f, r);
    };
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(!out.called);          // chunks assigned to peer 1 are stuck
    CHECK(!net.held.empty());

    job.onPeerDown(1);           // M2's peer manager reports the crash
    net.failHeld(1, std::errc::connection_aborted);  // FileTransfer's late failures, now stale
    net.run();
    CHECK(out.called && !out.ec);
    CHECK(f.readOutput(job.outputPath()) == f.content);
    CHECK(job.stats().staleIgnored >= 1);
}

static void allSourcesCrashFails() {
    Fixture f("crashall");
    FakeFetcher net;
    net.policy = [&](const Request&) { return std::nullopt; };  // nobody answers
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    job.onPeerDown(1);
    CHECK(!out.called);
    job.onPeerDown(2);
    CHECK(out.called && out.ec == std::make_error_code(std::errc::host_unreachable));
}

static void wrongFileHashFails() {
    Fixture f("badfile");
    f.manifest.file_id[0] ^= 0xFF;  // chunks match their hashes, the file id does not
    FakeFetcher net;
    net.policy = [&](const Request& r) { return ok(f, r); };
    DownloadJob job(net, f.manifest, f.holders({1}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    CHECK(out.called && out.ec == std::make_error_code(std::errc::bad_message));
    CHECK(!fs::exists(job.outputPath()));
}

static void cancelStopsAndCleans() {
    Fixture f("cancel");
    FakeFetcher net;
    net.policy = [&](const Request&) { return std::nullopt; };
    DownloadJob job(net, f.manifest, f.holders({1, 2}), f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.run();
    job.cancel();
    CHECK(out.called && out.ec == std::make_error_code(std::errc::operation_canceled));
    CHECK(!fs::exists(job.outputPath()));
    net.policy = [&](const Request& r) { return ok(f, r); };
    net.releaseHeld();
    net.run();  // late answers after cancel are harmless
    CHECK(job.finished());
}

static void destroyedJobIgnoresLateAnswers() {
    Fixture f("destroyed");
    FakeFetcher net;
    net.policy = [&](const Request&) { return std::nullopt; };
    {
        DownloadJob job(net, f.manifest, f.holders({1}), f.outDir);
        CHECK(!job.start([](std::error_code) {}));
        net.run();
    }
    net.policy = [&](const Request& r) { return ok(f, r); };
    net.releaseHeld();
    net.run();  // must not touch the destroyed job (checked by ASan)
}

static void badSetupIsRejected() {
    Fixture f("setup");
    FakeFetcher net;
    {   // holders list has the wrong length
        auto h = f.holders({1});
        h.pop_back();
        DownloadJob job(net, f.manifest, h, f.outDir);
        CHECK(job.start([](std::error_code) {}) == std::make_error_code(std::errc::invalid_argument));
    }
    {   // unsafe file name
        FileManifest m = f.manifest;
        m.display_name = "../evil.bin";
        DownloadJob job(net, m, f.holders({1}), f.outDir);
        CHECK(job.start([](std::error_code) {}) == std::make_error_code(std::errc::invalid_argument));
    }
    {   // chunk size the writer does not support
        FileManifest m = f.manifest;
        m.chunk_size = 1024;
        DownloadJob job(net, m, f.holders({1}), f.outDir);
        CHECK(job.start([](std::error_code) {}) == std::make_error_code(std::errc::invalid_argument));
    }
    {   // second start
        DownloadJob job(net, f.manifest, f.holders({1}), f.outDir);
        CHECK(!job.start([](std::error_code) {}));
        CHECK(job.start([](std::error_code) {}) == std::make_error_code(std::errc::operation_in_progress));
    }
}

static void chunkWithNoHolderFailsAtOnce() {
    Fixture f("noholder");
    FakeFetcher net;
    auto h = f.holders({1});
    h[2].clear();  // nobody has chunk 2
    DownloadJob job(net, f.manifest, h, f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    net.policy = [&](const Request& r) { return ok(f, r); };
    net.run();
    CHECK(out.called && out.ec == std::make_error_code(std::errc::host_unreachable));
}

static void emptyFile() {
    Fixture f("empty", 0);
    f.manifest.chunk_count = 0;
    f.manifest.final_chunk_size = 0;
    FakeFetcher net;
    DownloadJob job(net, f.manifest, {}, f.outDir);
    Outcome out;
    CHECK(!job.start([&](std::error_code e) { out.called = true; out.ec = e; }));
    CHECK(out.called && !out.ec);
    CHECK(fs::exists(job.outputPath()) && fs::file_size(job.outputPath()) == 0);
}

int main() {
    happyPath();
    corruptChunkRetriedElsewhere();
    corruptEverywhereFails();
    wrongSizeIsRejected();
    missingChunkFallsBackThenFails();
    fullQueueIsRetriedNotFatal();
    fullQueueForeverFails();
    writeFailureIsFatal();
    sourceCrashFailsOver();
    allSourcesCrashFails();
    wrongFileHashFails();
    cancelStopsAndCleans();
    destroyedJobIgnoresLateAnswers();
    badSetupIsRejected();
    chunkWithNoHolderFailsAtOnce();
    emptyFile();
    if (failures == 0) std::cout << "download job tests passed\n";
    return failures == 0 ? 0 : 1;
}
