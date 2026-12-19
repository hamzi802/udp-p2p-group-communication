#include "peer_app.hpp"

#include "bytes.h"
#include "chat/module.hpp"
#include "hashing/sha256.hpp"
#include "protocol.h"

#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <iostream>
#include <limits>
#include <string_view>

namespace cn {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace Type = Protocol::PacketType;

constexpr StreamId control_stream = 0;
constexpr StreamId bulk_stream = 1;
constexpr auto heartbeat_interval = 1s;
constexpr auto peer_timeout = 5s;
constexpr auto join_retry_interval = 500ms;
constexpr auto peer_list_interval = 2s;
constexpr auto storage_timer_interval = 500ms;
constexpr auto leave_grace = 1s;
constexpr int poll_interval_ms = 25;
constexpr unsigned max_join_attempts = 12;
constexpr std::size_t max_pending_joins = 128;
constexpr std::size_t heartbeat_size = 8;
constexpr std::size_t peer_ip_offset = 4;
constexpr std::size_t peer_port_offset = 8;
constexpr std::size_t ipv4_size = 4;
constexpr std::size_t peer_entry_size = 10;
constexpr std::size_t full_page_size = Protocol::MAX_PAYLOAD / peer_entry_size * peer_entry_size;

bool parse_port(std::string_view text, std::uint16_t& port) {
    if (text.empty()) {
        return false;
    }
    unsigned value = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end ||
        value > std::numeric_limits<std::uint16_t>::max()) {
        return false;
    }
    port = static_cast<std::uint16_t>(value);
    return true;
}

bool is_unicast(in_addr ip) {
    const auto host = ntohl(ip.s_addr);
    return host != INADDR_ANY && host != INADDR_BROADCAST && !IN_MULTICAST(host);
}

bool parse_bootstrap(std::string_view text, NetAddress& address) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos ||
        !parse_port(text.substr(colon + 1), address.port) || address.port == 0) {
        return false;
    }
    address.ip = text.substr(0, colon);
    in_addr ip{};
    return inet_pton(AF_INET, address.ip.c_str(), &ip) == 1 && is_unicast(ip);
}

std::string trim_copy(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

} // namespace

std::vector<PeerIdentity> PeerApp::StoragePeerDirectory::active_peers() const {
    std::vector<PeerIdentity> result;
    const auto records = dir_.active_peers();
    result.reserve(records.size());
    for (const auto& rec : records) {
        if (rec.session != 0) {
            result.push_back(PeerIdentity{rec.id, rec.session});
        }
    }
    return result;
}

bool PeerApp::DownloadFetcher::fetch_chunk(PeerIdentity source,
                                           const ChunkKey& key,
                                           std::uint32_t expected_size,
                                           Completion completion) {
    return fetch_with_redirect(source, key, expected_size, std::move(completion), 2);
}

bool PeerApp::DownloadFetcher::fetch_with_redirect(PeerIdentity source,
                                                   const ChunkKey& key,
                                                   std::uint32_t expected_size,
                                                   Completion completion,
                                                   int redirects_left) {
    if (!completion) {
        return false;
    }
    if (source.id == self_.id) {
        Bytes bytes;
        const std::error_code ec = store_.read_chunk(key, bytes);
        if (!ec) {
            if (bytes.size() != expected_size) {
                completion(ChunkFetchResult{std::make_error_code(std::errc::protocol_error), {}});
                return true;
            }
            completion(ChunkFetchResult{{}, std::move(bytes)});
            return true;
        }
        if (redirects_left > 0) {
            bool had_remote = false;
            for (const auto& h : store_.confirmed_holders(key)) {
                if (h.id != self_.id) {
                    had_remote = true;
                    if (fetch_with_redirect(h, key, expected_size, completion, redirects_left - 1)) {
                        return true;
                    }
                }
            }
            if (had_remote) {
                return false;
            }
        }
        completion(ChunkFetchResult{ec, {}});
        return true;
    }

    auto wrapped = [this, source, key, expected_size, redirects_left,
                    done = std::move(completion)](ChunkFetchResult r) mutable {
        if (r.error && redirects_left > 0) {
            if (store_.has_chunk(key)) {
                Bytes bytes;
                const std::error_code ec = store_.read_chunk(key, bytes);
                if (!ec && bytes.size() == expected_size) {
                    done(ChunkFetchResult{{}, std::move(bytes)});
                    return;
                }
            }
            const auto holders = store_.confirmed_holders(key);
            PeerIdentity fallback{};
            for (const auto& h : holders) {
                if (h.id != source.id && h.id != self_.id) {
                    fallback = h;
                    break;
                }
            }
            if (fallback.id != 0 &&
                fetch_with_redirect(fallback, key, expected_size, done, redirects_left - 1)) {
                return;
            }
        }
        done(std::move(r));
    };

    return remote_.fetch_chunk(source, key, expected_size, std::move(wrapped));
}

std::optional<PeerOptions> parse_peer_options(int argc, char* argv[]) {
    PeerOptions options;
    for (int i = 1; i < argc; i += 2) {
        const std::string_view flag = argv[i];
        if (i + 1 >= argc) {
            return std::nullopt;
        }
        const std::string_view value = argv[i + 1];
        if (flag == "--port") {
            if (!parse_port(value, options.port)) {
                return std::nullopt;
            }
        } else if (flag == "--data-dir") {
            if (value.empty() || value.substr(0, 2) == "--") {
                return std::nullopt;
            }
            options.data_dir = value;
        } else if (flag == "--bootstrap") {
            NetAddress bootstrap;
            if (!parse_bootstrap(value, bootstrap)) {
                return std::nullopt;
            }
            options.bootstrap = std::move(bootstrap);
        } else {
            return std::nullopt;
        }
    }
    return options;
}

PeerApp::PeerApp(PeerOptions options) : options_(std::move(options)) {}
PeerApp::~PeerApp() = default;

int PeerApp::run() {
    std::error_code error;
    std::filesystem::create_directories(options_.data_dir, error);
    if (error) {
        std::cerr << "Cannot create data directory " << options_.data_dir << ": "
                  << error.message() << '\n';
        return 1;
    }
    if (!transport_.bind(options_.port)) {
        std::cerr << "Cannot bind UDP port " << options_.port << '\n';
        return 1;
    }

    const PeerIdentity self{transport_.local_id(), transport_.localSession()};
    file_transfer_ = std::make_unique<filetransfer::FileTransfer>(
        transport_, filetransfer::FileTransferOptions{8, std::chrono::milliseconds(3000)});
    file_store_ = std::make_unique<filestore::FileStore>(
        options_.data_dir, self, transport_, storage_peers_, *file_transfer_,
        [](const filestore::StorageEvent& ev) {
            using Kind = filestore::StorageEventKind;
            if (ev.kind == Kind::manifest_received ||
                ev.kind == Kind::replica_repaired ||
                ev.kind == Kind::replica_unavailable ||
                ev.kind == Kind::storage_error) {
                std::cout << "[storage] " << ev.detail << '\n';
            }
        });
    file_transfer_->setStore(*file_store_);
    download_fetcher_ = std::make_unique<DownloadFetcher>(self, *file_store_, *file_transfer_);

    TransportCallbacks callbacks;
    callbacks.on_message = [this](PeerId peer, StreamId stream, MessageType type, const Bytes& payload) {
        on_message(peer, stream, type, payload);
    };
    callbacks.on_link_established = [this](PeerId peer) { on_link_established(peer); };
    callbacks.on_link_failed = [this](PeerId peer, LinkFailReason reason) { on_link_failed(peer, reason); };
    transport_.set_callbacks(std::move(callbacks));

    std::cout << std::unitbuf << "Peer " << transport_.local_id()
              << " listening on UDP port " << transport_.boundPort() << '\n';
    if (options_.bootstrap) {
        start_join(*options_.bootstrap, Clock::now());
    }

    pollfd fds[] = {{STDIN_FILENO, POLLIN, 0}, {transport_.socketFd(), POLLIN, 0}};
    while (!leaving_) {
        if (poll(fds, 2, poll_interval_ms) < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "poll failed: " << std::strerror(errno) << '\n';
            return 1;
        }
        transport_.pollOnce();
        if (fds[0].revents != 0) {
            read_cli_input();
        }
        if (leaving_) {
            break;
        }

        update_membership(Clock::now());
    }

    for (auto& job : downloads_) {
        if (job && job->running()) {
            job->cancel();
        }
    }
    downloads_.clear();

    send_leave();
    const auto deadline = Clock::now() + leave_grace;
    while (Clock::now() < deadline && !directory_.active_peers().empty()) {
        transport_.pollOnce(poll_interval_ms);
    }
    return 0;
}

void PeerApp::update_membership(TimePoint now) {
    for (PeerId expired_peer : directory_.expire_peers(now, peer_timeout)) {
        transport_.disconnect_peer(expired_peer);
        std::cout << "Peer " << expired_peer << " timed out\n";
    }
    retry_pending_joins(now);
    send_heartbeats(now);

    if (now >= next_peer_list_request_) {
        next_peer_list_request_ = now + peer_list_interval;
        for (const PeerRecord& peer : directory_.active_peers()) {
            request_peer_list(peer.id);
        }
    }

    if (now >= next_storage_timer_) {
        next_storage_timer_ = now + storage_timer_interval;
        if (file_transfer_) {
            file_transfer_->onTimer();
        }
        for (auto& job : downloads_) {
            if (job && job->running()) {
                job->tick();
            }
        }
        downloads_.erase(
            std::remove_if(downloads_.begin(), downloads_.end(),
                           [](const auto& job) { return !job || job->finished(); }),
            downloads_.end());
        if (file_store_) {
            file_store_->on_timer();
        }
    }
}

void PeerApp::start_join(const NetAddress& address, TimePoint now) {
    if (pending_joins_.size() < max_pending_joins) {
        const auto endpoint = std::make_pair(address.ip, address.port);
        pending_joins_.try_emplace(endpoint, PendingJoin{now});
    }
}

void PeerApp::retry_pending_joins(TimePoint now) {
    auto pending = pending_joins_.begin();
    while (pending != pending_joins_.end()) {
        PendingJoin& join = pending->second;
        if (now < join.next_attempt) {
            ++pending;
            continue;
        }
        const auto& endpoint = pending->first;
        const NetAddress address{endpoint.first, endpoint.second};
        if (join.attempts == max_join_attempts) {
            std::cerr << "No JOIN response from " << address.ip << ':' << address.port << '\n';
            pending = pending_joins_.erase(pending);
            continue;
        }
        transport_.send_to_addr(address, Type::JOIN, {});
        ++join.attempts;
        join.next_attempt = now + join_retry_interval;
        ++pending;
    }
}

void PeerApp::on_link_established(PeerId peer) {
    NetAddress address;
    std::uint64_t remote_session = 0;
    if (!leaving_ && transport_.linkAddress(peer, address) &&
        transport_.linkSession(peer, remote_session)) {
        pending_joins_.erase({address.ip, address.port});
        directory_.upsert_peer(peer, address, Clock::now(), remote_session);
        request_peer_list(peer);
        if (file_store_) {
            file_store_->on_peer_joined(PeerIdentity{peer, remote_session});
        }
    }
}

void PeerApp::on_link_failed(PeerId peer, LinkFailReason reason) {
    const auto rec = directory_.find_peer(peer);
    const std::uint64_t session = rec ? rec->session : 0;

    if (directory_.remove_peer(peer)) {
        std::cout << "Peer " << peer << " disconnected (" << linkFailReasonText(reason) << ")\n";
    }
    if (file_transfer_) {
        file_transfer_->onLinkFailed(peer, reason);
    }
    for (auto& job : downloads_) {
        if (job && job->running()) {
            job->onPeerDown(peer);
        }
    }
    if (file_store_ && session != 0) {
        file_store_->on_peer_left(PeerIdentity{peer, session});
    }
}

void PeerApp::send_heartbeats(TimePoint now) {
    if (now < next_heartbeat_) {
        return;
    }
    next_heartbeat_ = now + heartbeat_interval;
    Bytes payload(heartbeat_size);
    Protocol::writeU64(payload.data(), heartbeat_counter_);
    ++heartbeat_counter_;
    for (const PeerRecord& peer : directory_.active_peers()) {
        transport_.send_unreliable(peer.id, Type::HEARTBEAT, payload);
    }
}

void PeerApp::request_peer_list(PeerId peer) {
    transport_.send(peer, control_stream, Type::PEER_LIST_REQUEST, {});
}

void PeerApp::handle_peer_list_request(PeerId peer, const Bytes& payload) {
    if (!payload.empty()) {
        return;
    }
    Bytes page;
    page.reserve(full_page_size);
    for (const PeerRecord& entry : directory_.active_peers()) {
        in_addr ip{};
        if (entry.id == peer || inet_pton(AF_INET, entry.address.ip.c_str(), &ip) != 1) {
            continue;
        }
        if (page.size() == full_page_size) {
            if (transport_.send(peer, control_stream, Type::PEER_LIST_PAGE, page) != SendResult::OK) {
                return;
            }
            page.clear();
        }
        const std::size_t offset = page.size();
        page.resize(offset + peer_entry_size);
        std::uint8_t* record = page.data() + offset;
        Protocol::writeU32(record, entry.id);
        std::memcpy(record + peer_ip_offset, &ip.s_addr, ipv4_size);
        Protocol::writeU16(record + peer_port_offset, entry.address.port);
    }
    transport_.send(peer, control_stream, Type::PEER_LIST_PAGE, page);
}

void PeerApp::handle_peer_list_page(const Bytes& payload) {
    if (payload.size() > Protocol::MAX_PAYLOAD || payload.size() % peer_entry_size != 0) {
        return;
    }
    const PeerId local_id = transport_.local_id();
    const TimePoint now = Clock::now();
    for (std::size_t offset = 0; offset < payload.size(); offset += peer_entry_size) {
        const std::uint8_t* record = payload.data() + offset;
        const PeerId id = Protocol::readU32(record);
        const std::uint16_t port = Protocol::readU16(record + peer_port_offset);
        // The lower ID initiates a discovered link. Periodic exchanges let both sides discover it.
        if (id == 0 || local_id >= id || port == 0 || directory_.find_peer(id)) {
            continue;
        }
        in_addr ip{};
        std::memcpy(&ip.s_addr, record + peer_ip_offset, ipv4_size);
        char text[INET_ADDRSTRLEN]{};
        if (is_unicast(ip) && inet_ntop(AF_INET, &ip, text, sizeof(text))) {
            start_join({text, port}, now);
        }
    }
}

void PeerApp::on_message(PeerId peer, StreamId stream, MessageType type, const Bytes& payload) {
    const auto rec = directory_.find_peer(peer);
    if (leaving_ || !rec) {
        return;
    }

    if (stream == control_stream) {
        switch (type) {
        case Type::CHAT:
            chat::receive_chat(peer, std::string(payload.begin(), payload.end()));
            break;
        case Type::HEARTBEAT:
            if (payload.size() == heartbeat_size) {
                directory_.record_heartbeat(peer, Protocol::readU64(payload.data()), Clock::now());
            }
            break;
        case Type::LEAVE:
            if (payload.empty()) {
                transport_.disconnect_peer(peer);
            }
            break;
        case Type::PEER_LIST_REQUEST:
            handle_peer_list_request(peer, payload);
            break;
        case Type::PEER_LIST_PAGE:
            handle_peer_list_page(payload);
            break;
        case Type::CATALOG_REQUEST:
        case Type::FILE_ANNOUNCE:
            if (file_store_ && rec->session != 0) {
                file_store_->on_message(PeerIdentity{peer, rec->session}, type, payload);
            }
            break;
        default:
            break;
        }
        return;
    }

    if (stream == bulk_stream) {
        switch (type) {
        case Type::MANIFEST_PAGE:
        case Type::HAVE_PAGE:
            if (file_store_ && rec->session != 0) {
                file_store_->on_message(PeerIdentity{peer, rec->session}, type, payload);
            }
            break;
        case Type::CHUNK_REQUEST:
        case Type::CHUNK_DATA:
        case Type::CHUNK_ERROR:
            if (file_transfer_) {
                file_transfer_->onMessage(peer, type, payload);
            }
            break;
        default:
            break;
        }
    }
}

void PeerApp::send_leave() {
    for (const PeerRecord& peer : directory_.active_peers()) {
        const SendResult result = transport_.send(peer.id, control_stream, Type::LEAVE, {});
        if (result != SendResult::OK) {
            std::cerr << "Could not queue LEAVE for peer " << peer.id << ": "
                      << sendResultText(result) << '\n';
        }
    }
}

void PeerApp::handle_share_command(const std::string& path_arg) {
    if (!file_store_) {
        std::cout << "File store unavailable\n";
        return;
    }
    const std::string path = trim_copy(path_arg);
    if (path.empty()) {
        std::cout << "Usage: /share <file_path>\n";
        return;
    }
    try {
        const FileManifest m = file_store_->share_file(path);
        std::cout << "Shared " << m.display_name
                  << " id=" << hashing::to_hex(m.file_id)
                  << " size=" << m.file_size
                  << " chunks=" << m.chunk_count << '\n';
    } catch (const std::exception& ex) {
        std::cout << "Share failed: " << ex.what() << '\n';
    }
}

void PeerApp::handle_files_command() {
    if (!file_store_) {
        std::cout << "Catalog unavailable\n";
        return;
    }
    const auto files = file_store_->catalog();
    std::cout << "Catalog (" << files.size() << ")\n";
    for (const auto& m : files) {
        std::uint32_t available_chunks = 0;
        for (std::uint32_t i = 0; i < m.chunk_count; ++i) {
            if (!file_store_->confirmed_holders({m.file_id, i}).empty()) {
                ++available_chunks;
            }
        }
        std::cout << hashing::to_hex(m.file_id) << ' ' << m.display_name
                  << " size=" << m.file_size
                  << " chunks=" << available_chunks << '/' << m.chunk_count << '\n';
    }
}

void PeerApp::handle_get_command(const std::string& query_raw) {
    if (!file_store_ || !download_fetcher_) {
        std::cout << "Download service unavailable\n";
        return;
    }
    const std::string query = trim_copy(query_raw);
    if (query.empty()) {
        std::cout << "Usage: /get <file_id_or_name>\n";
        return;
    }

    const auto files = file_store_->catalog();
    std::vector<FileManifest> matches;
    for (const auto& m : files) {
        const std::string hex = hashing::to_hex(m.file_id);
        if (hex == query || m.display_name == query ||
            (query.size() >= 6 && hex.rfind(query, 0) == 0)) {
            matches.push_back(m);
        }
    }
    if (matches.empty()) {
        std::cout << "No matching file in catalog for: " << query << '\n';
        return;
    }
    if (matches.size() > 1) {
        std::cout << "Ambiguous file query (" << matches.size() << " matches); use full file ID\n";
        return;
    }

    const FileManifest& manifest = matches.front();
    const PeerId my_id = transport_.local_id();
    std::vector<std::vector<PeerIdentity>> holders(manifest.chunk_count);
    for (std::uint32_t i = 0; i < manifest.chunk_count; ++i) {
        const auto confirmed = file_store_->confirmed_holders({manifest.file_id, i});
        for (const auto& h : confirmed) {
            if (h.id != my_id) {
                holders[i].push_back(h);
            }
        }
        for (const auto& h : confirmed) {
            if (h.id == my_id) {
                holders[i].push_back(h);
            }
        }
    }

    const std::filesystem::path out_dir = options_.data_dir / "downloads";
    std::error_code dir_ec;
    std::filesystem::create_directories(out_dir, dir_ec);
    if (dir_ec) {
        std::cout << "Cannot create downloads directory: " << dir_ec.message() << '\n';
        return;
    }

    auto job = std::make_unique<filetransfer::DownloadJob>(
        *download_fetcher_, manifest, std::move(holders), out_dir);
    const std::string name = manifest.display_name;
    const std::string out_path = job->outputPath().string();

    const std::error_code start_ec = job->start([name, out_path](std::error_code ec) {
        if (!ec) {
            std::cout << "Downloaded " << name << " -> " << out_path << '\n';
        } else {
            std::cout << "Download failed " << name << ": " << ec.message() << '\n';
        }
    });
    if (start_ec) {
        std::cout << "Cannot start download: " << start_ec.message() << '\n';
        return;
    }
    if (job->running()) {
        std::cout << "Downloading " << name << " -> " << out_path << '\n';
        downloads_.push_back(std::move(job));
    }
}

void PeerApp::handle_cli_line(const std::string& line) {
    if (line == "/leave") {
        leaving_ = true;
        return;
    }
    if (line == "/help") {
        std::cout << "Commands: /peers, /share <path>, /files, /get <id_or_name>, /leave\n";
        return;
    }
    if (line == "/share" || line.rfind("/share ", 0) == 0) {
        handle_share_command(line.size() > 7 ? line.substr(7) : "");
        return;
    }
    if (line == "/files" || line == "/catalog") {
        handle_files_command();
        return;
    }
    if (line == "/get" || line.rfind("/get ", 0) == 0) {
        handle_get_command(line.size() > 5 ? line.substr(5) : "");
        return;
    }

    const std::vector<PeerRecord> active = directory_.active_peers();
    if (line == "/peers") {
        std::cout << "Active peers (" << active.size() << ")\n";
        for (const PeerRecord& peer : active) {
            std::cout << peer.id << ' ' << peer.address.ip << ':' << peer.address.port << '\n';
        }
        return;
    }
    if (line.empty()) {
        return;
    }
    if (active.empty()) {
        std::cout << "No active peers\n";
        return;
    }

    const Bytes payload(line.begin(), line.end());
    const chat::ChatSender send_to_peer = [this, &payload](PeerId recipient, const std::string&) {
        const SendResult result = transport_.send(recipient, control_stream, Type::CHAT, payload);
        if (result != SendResult::OK) {
            std::cerr << "Could not queue chat for peer " << recipient << ": "
                      << sendResultText(result) << '\n';
        }
    };
    chat::send_chat(active, transport_.local_id(), line, send_to_peer);
}

void PeerApp::read_cli_input() {
    char buffer[4096];
    const ssize_t bytes_read = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (bytes_read < 0 && (errno == EINTR || errno == EAGAIN)) {
        return;
    }
    if (bytes_read <= 0) {
        finish_input_line();
        leaving_ = true;
        return;
    }
    for (ssize_t index = 0; index < bytes_read && !leaving_; ++index) {
        const char character = buffer[index];
        if (character == '\n') {
            finish_input_line();
            continue;
        }
        if (discard_line_) {
            continue;
        }

        const bool fits_in_payload = input_.size() < Protocol::MAX_PAYLOAD;
        const bool extra_carriage_return = input_.size() == Protocol::MAX_PAYLOAD && character == '\r';
        if (fits_in_payload || extra_carriage_return) {
            input_.push_back(character);
        } else {
            discard_line_ = true;
            std::cerr << "Chat line exceeds " << Protocol::MAX_PAYLOAD << " bytes\n";
        }
    }
}

void PeerApp::finish_input_line() {
    if (!discard_line_) {
        if (!input_.empty() && input_.back() == '\r') {
            input_.pop_back();
        }
        handle_cli_line(input_);
    }
    input_.clear();
    discard_line_ = false;
}

} // namespace cn
