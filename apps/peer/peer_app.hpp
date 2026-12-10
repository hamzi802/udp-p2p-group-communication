#pragma once

#include "membership/peer_directory.hpp"
#include "transport.h"

#include <filesystem>
#include <map>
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
    int run();

private:
    using Bytes = std::vector<std::uint8_t>;
    using TimePoint = membership::PeerDirectory::TimePoint;

    struct PendingJoin {
        TimePoint next_attempt;
        unsigned attempts = 0;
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
    void handle_cli_line(const std::string& line);
    void read_cli_input();
    void finish_input_line();

    PeerOptions options_;
    Protocol::ReliableTransport transport_;
    membership::PeerDirectory directory_;
    std::map<std::pair<std::string, std::uint16_t>, PendingJoin> pending_joins_;
    TimePoint next_heartbeat_{};
    TimePoint next_peer_list_request_{};
    std::uint64_t heartbeat_counter_ = 0;
    std::string input_;
    bool discard_line_ = false;
    bool leaving_ = false;
};

} // namespace cn
