#include "chat/module.hpp"
#include "common/storage_interfaces.hpp"
#include "common/transport.hpp"
#include "filestore/file_store.hpp"
#include "filetransfer/download_job.hpp"
#include "filetransfer/file_transfer.hpp"
#include "hashing/sha256.hpp"
#include "membership/peer_directory.hpp"
#include "protocol.h"
#include "transport.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void fail(const char* file, int line, const std::string& msg)
{
    ++g_failures;
    std::cerr << file << ':' << line << ": FAIL: " << msg << '\n';
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fail(__FILE__, __LINE__, std::string("condition failed: ") + #cond); \
        }                                                                        \
    } while (false)

#define CHECK_EQ(a, b)                                                 \
    do {                                                               \
        const auto& va = (a);                                          \
        const auto& vb = (b);                                          \
        if (!(va == vb)) {                                             \
            std::ostringstream oss;                                    \
            oss << #a << " == " << #b;                                 \
            fail(__FILE__, __LINE__, oss.str());                       \
        }                                                              \
    } while (false)

class TempDir {
public:
    explicit TempDir(const std::string& name)
        : path_(std::filesystem::temp_directory_path() / name)
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

class DirAdapter final : public cn::IStoragePeerDirectory {
public:
    explicit DirAdapter(const cn::membership::PeerDirectory& d) : dir_(d) {}
    std::vector<cn::PeerIdentity> active_peers() const override
    {
        std::vector<cn::PeerIdentity> out;
        for (const auto& rec : dir_.active_peers()) {
            if (rec.session != 0)
                out.push_back({rec.id, rec.session});
        }
        return out;
    }

private:
    const cn::membership::PeerDirectory& dir_;
};

class LocalOrRemoteFetcher final : public cn::IChunkFetcher {
public:
    LocalOrRemoteFetcher(cn::PeerIdentity self, cn::filestore::FileStore& store, cn::IChunkFetcher& remote)
        : self_(self), store_(store), remote_(remote) {}

    bool fetch_chunk(cn::PeerIdentity source,
                     const cn::ChunkKey& key,
                     std::uint32_t expected_size,
                     Completion completion) override
    {
        return fetchWithRedirect(source, key, expected_size, std::move(completion), 2);
    }

private:
    bool fetchWithRedirect(cn::PeerIdentity source,
                           const cn::ChunkKey& key,
                           std::uint32_t expected_size,
                           Completion completion,
                           int redirects_left)
    {
        if (source.id == self_.id) {
            cn::Bytes b;
            const auto ec = store_.read_chunk(key, b);
            if (!ec) {
                completion(cn::ChunkFetchResult{{}, std::move(b)});
                return true;
            }
            if (redirects_left > 0) {
                bool had_remote = false;
                for (const auto& h : store_.confirmed_holders(key)) {
                    if (h.id != self_.id) {
                        had_remote = true;
                        if (fetchWithRedirect(h, key, expected_size, completion, redirects_left - 1)) {
                            return true;
                        }
                    }
                }
                if (had_remote) {
                    return false;
                }
            }
            completion(cn::ChunkFetchResult{ec, {}});
            return true;
        }
        auto wrapped = [this, source, key, expected_size, redirects_left,
                        done = std::move(completion)](cn::ChunkFetchResult r) mutable {
            if (r.error && redirects_left > 0) {
                if (store_.has_chunk(key)) {
                    cn::Bytes b;
                    const auto ec = store_.read_chunk(key, b);
                    if (!ec && b.size() == expected_size) {
                        done(cn::ChunkFetchResult{{}, std::move(b)});
                        return;
                    }
                }
                const auto holders = store_.confirmed_holders(key);
                cn::PeerIdentity fallback{};
                for (const auto& h : holders) {
                    if (h.id != source.id && h.id != self_.id) {
                        fallback = h;
                        break;
                    }
                }
                if (fallback.id != 0 &&
                    fetchWithRedirect(fallback, key, expected_size, done, redirects_left - 1)) {
                    return;
                }
            }
            done(std::move(r));
        };
        return remote_.fetch_chunk(source, key, expected_size, std::move(wrapped));
    }

    cn::PeerIdentity self_;
    cn::filestore::FileStore& store_;
    cn::IChunkFetcher& remote_;
};

struct Node {
    std::filesystem::path dir;
    Protocol::ReliableTransport transport;
    cn::membership::PeerDirectory directory;
    DirAdapter dir_adapter{directory};
    std::unique_ptr<cn::filetransfer::FileTransfer> transfer;
    std::unique_ptr<cn::filestore::FileStore> store;
    std::unique_ptr<LocalOrRemoteFetcher> dl_fetcher;
    std::vector<std::pair<cn::PeerId, std::string>> chat_log;
    bool alive = true;

    explicit Node(std::filesystem::path data_dir) : dir(std::move(data_dir))
    {
        std::filesystem::create_directories(dir);
        CHECK(transport.bind(0, "127.0.0.1"));
        const cn::PeerIdentity self{transport.local_id(), transport.localSession()};
        transfer = std::make_unique<cn::filetransfer::FileTransfer>(
            transport, cn::filetransfer::FileTransferOptions{8, std::chrono::milliseconds(3000)});
        store = std::make_unique<cn::filestore::FileStore>(
            dir, self, transport, dir_adapter, *transfer);
        transfer->setStore(*store);
        dl_fetcher = std::make_unique<LocalOrRemoteFetcher>(self, *store, *transfer);

        transport.set_callbacks({
            [this](cn::PeerId peer, cn::StreamId stream, cn::MessageType type,
                   const std::vector<std::uint8_t>& payload) {
                const auto rec = directory.find_peer(peer);
                if (!alive || !rec) return;
                if (stream == 0) {
                    if (type == Protocol::PacketType::CHAT) {
                        chat_log.emplace_back(peer, std::string(payload.begin(), payload.end()));
                    } else if (type == Protocol::PacketType::CATALOG_REQUEST ||
                               type == Protocol::PacketType::FILE_ANNOUNCE) {
                        store->on_message({peer, rec->session}, type, payload);
                    }
                } else if (stream == 1) {
                    if (type == Protocol::PacketType::MANIFEST_PAGE ||
                        type == Protocol::PacketType::HAVE_PAGE) {
                        store->on_message({peer, rec->session}, type, payload);
                    } else if (type == Protocol::PacketType::CHUNK_REQUEST ||
                               type == Protocol::PacketType::CHUNK_DATA ||
                               type == Protocol::PacketType::CHUNK_ERROR) {
                        transfer->onMessage(peer, type, payload);
                    }
                }
            },
            [this](cn::PeerId peer) {
                cn::NetAddress addr;
                std::uint64_t sess = 0;
                if (alive && transport.linkAddress(peer, addr) &&
                    transport.linkSession(peer, sess)) {
                    directory.upsert_peer(peer, addr, std::chrono::steady_clock::now(), sess);
                    store->on_peer_joined({peer, sess});
                }
            },
            [this](cn::PeerId peer, cn::LinkFailReason reason) {
                const auto rec = directory.find_peer(peer);
                const std::uint64_t sess = rec ? rec->session : 0;
                directory.remove_peer(peer);
                transfer->onLinkFailed(peer, reason);
                if (sess != 0)
                    store->on_peer_left({peer, sess});
            }
        });
    }

    cn::PeerId id() const { return transport.local_id(); }
    cn::NetAddress addr() const { return {"127.0.0.1", transport.boundPort()}; }

    void tick(bool run_storage_timer)
    {
        if (!alive) return;
        transport.pollOnce(1);
        transfer->onTimer();
        if (run_storage_timer)
            store->on_timer();
    }

    void kill()
    {
        alive = false;
        const auto peers = directory.active_peers();
        for (const auto& p : peers) {
            transport.disconnect_peer(p.id);
        }
    }
};

template <typename Pred>
bool pumpUntil(std::vector<std::unique_ptr<Node>>& nodes,
               Pred&& pred,
               std::chrono::milliseconds timeout,
               cn::filetransfer::DownloadJob* job = nullptr)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto next_storage = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred())
            return true;
        const auto now = std::chrono::steady_clock::now();
        const bool run_storage = (now >= next_storage);
        if (run_storage)
            next_storage = now + std::chrono::milliseconds(100);
        if (run_storage) {
            for (auto& n : nodes)
                n->tick(true);
            if (job != nullptr && job->running())
                job->tick();
        } else {
            for (auto& n : nodes)
                n->tick(false);
        }
    }
    return pred();
}

void connectPair(std::vector<std::unique_ptr<Node>>& nodes, size_t i, size_t j)
{
    const cn::PeerId id_i = nodes[i]->id();
    const cn::PeerId id_j = nodes[j]->id();
    CHECK(nodes[i]->transport.send_to_addr(nodes[j]->addr(), Protocol::PacketType::JOIN, {}) ==
          cn::SendResult::OK);
    CHECK(pumpUntil(nodes, [&] {
        return nodes[i]->directory.find_peer(id_j).has_value() &&
               nodes[j]->directory.find_peer(id_i).has_value();
    }, std::chrono::seconds(3)));
}

} // namespace

int main()
{
    TempDir root("cn_p2p_e2e_test");

    // 1. Start 4 peers over real UDP sockets and connect full mesh.
    std::vector<std::unique_ptr<Node>> nodes;
    for (int i = 0; i < 4; ++i) {
        nodes.push_back(std::make_unique<Node>(root.path() / ("peer" + std::to_string(i))));
    }
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = i + 1; j < 4; ++j) {
            connectPair(nodes, i, j);
        }
    }

    // 2. Group chat fan-out on Stream 0 over real UDP.
    for (size_t p = 1; p < 4; ++p) {
        const std::string text = "hello-from-0";
        CHECK(nodes[0]->transport.send(nodes[p]->id(), 0, Protocol::PacketType::CHAT,
                                       {text.begin(), text.end()}) == cn::SendResult::OK);
    }
    CHECK(pumpUntil(nodes, [&] {
        return nodes[1]->chat_log.size() == 1 &&
               nodes[2]->chat_log.size() == 1 &&
               nodes[3]->chat_log.size() == 1;
    }, std::chrono::seconds(3)));

    // 3. Peer 0 shares a > 2 MiB file (2,097,153 bytes = 129 chunks).
    const std::filesystem::path src_file = root.path() / "sample_2mib.bin";
    {
        std::ofstream out(src_file, std::ios::binary);
        std::vector<std::uint8_t> buf(2u * 1024u * 1024u + 1u);
        for (size_t i = 0; i < buf.size(); ++i) {
            buf[i] = static_cast<std::uint8_t>((i * 131u + 17u) & 0xFFu);
        }
        out.write(reinterpret_cast<const char*>(buf.data()),
                  static_cast<std::streamsize>(buf.size()));
    }

    const cn::FileManifest manifest = nodes[0]->store->share_file(src_file.string());
    CHECK_EQ(manifest.chunk_count, std::uint32_t{129});

    // Wait until all 4 peers have the manifest and every chunk has >= 2 confirmed holders,
    // with no single peer storing all 129 chunks.
    auto checkReplicated = [&] {
        for (size_t p = 0; p < 4; ++p) {
            if (!nodes[p]->store->find_manifest(manifest.file_id).has_value())
                return false;
        }
        for (std::uint32_t c = 0; c < manifest.chunk_count; ++c) {
            if (nodes[0]->store->confirmed_holders({manifest.file_id, c}).size() < 2)
                return false;
        }
        // Check publisher pruned extra chunks so no peer holds all 129.
        for (size_t p = 0; p < 4; ++p) {
            std::uint32_t local_count = 0;
            for (std::uint32_t c = 0; c < manifest.chunk_count; ++c) {
                if (nodes[p]->store->has_chunk({manifest.file_id, c}))
                    ++local_count;
            }
            if (local_count == manifest.chunk_count)
                return false;
        }
        return true;
    };

    CHECK(pumpUntil(nodes, checkReplicated, std::chrono::seconds(20)));

    // 4. Dynamic 5th peer joins via Peer 1 (bootstrap independence: not Peer 0).
    nodes.push_back(std::make_unique<Node>(root.path() / "peer4"));
    for (size_t j = 1; j < 4; ++j)
        connectPair(nodes, 4, j);
    connectPair(nodes, 4, 0);

    int quiet_ticks = 0;
    CHECK(pumpUntil(nodes, [&] {
        if (!nodes[4]->store->find_manifest(manifest.file_id).has_value()) {
            quiet_ticks = 0;
            return false;
        }
        for (size_t p = 0; p < nodes.size(); ++p) {
            if (nodes[p]->transfer->activeFetches() != 0) {
                quiet_ticks = 0;
                return false;
            }
        }
        for (std::uint32_t c = 0; c < manifest.chunk_count; ++c) {
            const auto ch = nodes[4]->store->confirmed_holders({manifest.file_id, c});
            if (ch.size() < 2) {
                quiet_ticks = 0;
                return false;
            }
            for (const auto& h : ch) {
                bool found_real = false;
                for (const auto& n : nodes) {
                    if (n->id() == h.id && n->store->has_chunk({manifest.file_id, c})) {
                        found_real = true;
                        break;
                    }
                }
                if (!found_real) {
                    quiet_ticks = 0;
                    return false;
                }
            }
        }
        return ++quiet_ticks >= 5;
    }, std::chrono::seconds(20)));

    // Verify Peer 4 actually acquired its share of chunks upon joining.
    std::uint32_t peer4_chunks = 0;
    for (std::uint32_t c = 0; c < manifest.chunk_count; ++c) {
        if (nodes[4]->store->has_chunk({manifest.file_id, c}))
            ++peer4_chunks;
    }
    CHECK(peer4_chunks > 0 && peer4_chunks < manifest.chunk_count);

    // 5. Peer 4 downloads the full file via DownloadJob, and Peer 0 (publisher) dies mid-download!
    std::vector<std::vector<cn::PeerIdentity>> holders(manifest.chunk_count);
    for (std::uint32_t c = 0; c < manifest.chunk_count; ++c) {
        // Prefer remote confirmed holders first (to exercise real UDP transfers),
        // keeping local replica if present so crash failover never loses a local copy.
        auto confirmed = nodes[4]->store->confirmed_holders({manifest.file_id, c});
        for (const auto& h : confirmed) {
            if (h.id != nodes[4]->id())
                holders[c].push_back(h);
        }
        for (const auto& h : confirmed) {
            if (h.id == nodes[4]->id())
                holders[c].push_back(h);
        }
    }

    const std::filesystem::path dl_dir = root.path() / "downloads";
    std::filesystem::create_directories(dl_dir);
    cn::filetransfer::DownloadJob job(
        *nodes[4]->dl_fetcher, manifest, std::move(holders), dl_dir);

    bool done = false;
    std::error_code dl_err;
    CHECK(!job.start([&](std::error_code ec) {
        done = true;
        dl_err = ec;
    }));

    // Pump briefly, then simulate publisher crash (Peer 0 dies)!
    pumpUntil(nodes, [&] { return done || job.stats().chunksDone >= 10; },
              std::chrono::seconds(5), &job);
    if (!done) {
        const cn::PeerId dead_id = nodes[0]->id();
        nodes[0]->kill();
        for (size_t p = 1; p < nodes.size(); ++p) {
            nodes[p]->transport.disconnect_peer(dead_id);
        }
        job.onPeerDown(dead_id);
    }

    CHECK(pumpUntil(nodes, [&] { return done; }, std::chrono::seconds(20), &job));
    if (dl_err) {
        std::cerr << "Download failed: " << dl_err.message()
                  << " chunksDone=" << job.stats().chunksDone
                  << " retries=" << job.stats().retries << '\n';
    }
    CHECK(!dl_err);
    if (!dl_err) {
        CHECK(cn::hashing::sha256_file(job.outputPath().string()) == manifest.file_id);
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "All 4/5-peer real-UDP E2E integration checks passed.\n";
    return 0;
}
