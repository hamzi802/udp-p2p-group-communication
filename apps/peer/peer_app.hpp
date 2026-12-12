#pragma once

#include "common/storage_interfaces.hpp"
#include "filestore/file_store.hpp"
#include "filetransfer/download_job.hpp"
#include "filetransfer/file_transfer.hpp"
#include "membership/peer_directory.hpp"
#include "transport.h"

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cn {

struct PeerOptions {
    std::uint16_t port = 0;
    std::filesystem::path data_dir = "peer-data";
    std::optional<NetAddress> bootstrap;
};

std::optional<PeerOptions> parse_peer_options(int argc, char* argv[]);

class PeerApp {
public:
    explicit PeerApp(PeerOptions options);
    ~PeerApp();
    int run();

private:
    using Bytes = std::vector<std::uint8_t>;
    using TimePoint = membership::PeerDirectory::TimePoint;

    struct PendingJoin {
        TimePoint next_attempt;
        unsigned attempts = 0;
    };

    class StoragePeerDirectory final : public IStoragePeerDirectory {
    public:
        explicit StoragePeerDirectory(const membership::PeerDirectory& dir) : dir_(dir) {}
        std::vector<PeerIdentity> active_peers() const override;

    private:
        const membership::PeerDirectory& dir_;
    };

    class DownloadFetcher final : public IChunkFetcher {
    public:
        DownloadFetcher(PeerIdentity self, filestore::FileStore& store, IChunkFetcher& remote)
            : self_(self), store_(store), remote_(remote) {}

        bool fetch_chunk(PeerIdentity source,
                         const ChunkKey& key,
                         std::uint32_t expected_size,
                         Completion completion) override;

    private:
        bool fetch_with_redirect(PeerIdentity source,
                                 const ChunkKey& key,
                                 std::uint32_t expected_size,
                                 Completion completion,
                                 int redirects_left);

        PeerIdentity self_;
        filestore::FileStore& store_;
        IChunkFetcher& remote_;
    };

    void start_join(const NetAddress& address, TimePoint now);
    void retry_pending_joins(TimePoint now);
    void on_link_established(PeerId peer);
    void on_link_failed(PeerId peer, LinkFailReason reason);
    void send_heartbeats(TimePoint now);
    void request_peer_list(PeerId peer);
    void handle_peer_list_request(PeerId peer, const Bytes& payload);
    void handle_peer_list_page(const Bytes& payload);
    void on_message(PeerId peer, StreamId stream, MessageType type, const Bytes& payload);
    void update_membership(TimePoint now);
    void send_leave();
    void handle_share_command(const std::string& path_arg);
    void handle_files_command();
    void handle_get_command(const std::string& query);
    void handle_cli_line(const std::string& line);
    void read_cli_input();
    void finish_input_line();

    PeerOptions options_;
    Protocol::ReliableTransport transport_;
    membership::PeerDirectory directory_;
    StoragePeerDirectory storage_peers_{directory_};
    std::unique_ptr<filetransfer::FileTransfer> file_transfer_;
    std::unique_ptr<filestore::FileStore> file_store_;
    std::unique_ptr<DownloadFetcher> download_fetcher_;
    std::vector<std::unique_ptr<filetransfer::DownloadJob>> downloads_;
    std::map<std::pair<std::string, std::uint16_t>, PendingJoin> pending_joins_;
    TimePoint next_heartbeat_{};
    TimePoint next_peer_list_request_{};
    TimePoint next_storage_timer_{};
    std::uint64_t heartbeat_counter_ = 0;
    std::string input_;
    bool discard_line_ = false;
    bool leaving_ = false;
};

} // namespace cn
