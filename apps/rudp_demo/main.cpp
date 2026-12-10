#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "common/build_info.hpp"
#include "common/transport.hpp"
#include "protocol.h"
#include "transport.h"

namespace {

bool parseHostPort(const std::string& text, cn::NetAddress& out)
{
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= text.size())
        return false;
    out.ip = text.substr(0, colon);
    try {
        const unsigned long p = std::stoul(text.substr(colon + 1));
        if (p == 0 || p > 65535)
            return false;
        out.port = static_cast<uint16_t>(p);
    } catch (...) {
        return false;
    }
    return true;
}

void printHelp()
{
    std::cout << "rudp_demo (" << cn::project_name << " " << cn::project_version << ")\n"
              << "Usage:\n"
              << "  rudp_demo --port <udp_port> [--connect <ip:port>]\n"
              << "  rudp_demo --self-test\n"
              << "  rudp_demo [--help | --version]\n";
}

int runSelfTest()
{
    Protocol::ReliableTransport peer_a;
    Protocol::ReliableTransport peer_b;

    if (!peer_a.bind(0, "127.0.0.1") || !peer_b.bind(0, "127.0.0.1")) {
        std::cerr << "Failed to bind loopback UDP sockets.\n";
        return 1;
    }

    std::atomic<uint32_t> b_received{0};
    std::atomic<uint32_t> a_link_peer{0};

    peer_a.set_callbacks({
        [](cn::PeerId peer, cn::StreamId stream, cn::MessageType, const std::vector<uint8_t>& p) {
            std::cout << "[Peer A] recv from " << std::hex << peer << std::dec
                      << " stream=" << static_cast<int>(stream)
                      << " text=\"" << std::string(p.begin(), p.end()) << "\"\n";
        },
        [&](cn::PeerId peer) {
            a_link_peer.store(peer);
            std::cout << "[Peer A] link established with " << std::hex << peer << std::dec << '\n';
        },
        [](cn::PeerId peer, cn::LinkFailReason reason) {
            std::cout << "[Peer A] link failed " << std::hex << peer << std::dec
                      << " reason=" << cn::linkFailReasonText(reason) << '\n';
        }
    });

    peer_b.set_callbacks({
        [&](cn::PeerId peer, cn::StreamId stream, cn::MessageType, const std::vector<uint8_t>& p) {
            std::cout << "[Peer B] recv from " << std::hex << peer << std::dec
                      << " stream=" << static_cast<int>(stream)
                      << " text=\"" << std::string(p.begin(), p.end()) << "\"\n";
            ++b_received;
        },
        [](cn::PeerId peer) {
            std::cout << "[Peer B] link established with " << std::hex << peer << std::dec << '\n';
        },
        nullptr
    });

    if (!peer_a.start() || !peer_b.start()) {
        std::cerr << "Failed to start transport threads.\n";
        return 1;
    }

    const cn::NetAddress b_addr{"127.0.0.1", peer_b.boundPort()};
    peer_a.send_to_addr(b_addr, Protocol::PacketType::JOIN, {});

    for (int i = 0; i < 50 && a_link_peer.load() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    const cn::PeerId b_id = a_link_peer.load();
    if (b_id == 0) {
        std::cerr << "Handshake timed out.\n";
        return 1;
    }

    const std::string msg1 = "Hello reliable UDP!";
    const std::string msg2 = "Stream 1 bulk payload";
    peer_a.send(b_id, 0, Protocol::PacketType::CHAT,
                std::vector<uint8_t>(msg1.begin(), msg1.end()));
    peer_a.send(b_id, 1, Protocol::PacketType::CHUNK_DATA,
                std::vector<uint8_t>(msg2.begin(), msg2.end()));

    for (int i = 0; i < 50 && b_received.load() < 2; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    peer_a.stop();
    peer_b.stop();

    if (b_received.load() != 2) {
        std::cerr << "Expected 2 delivered messages, got " << b_received.load() << '\n';
        return 1;
    }
    std::cout << "Self-test succeeded.\n";
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    uint16_t listen_port = 0;
    bool has_port = false;
    bool has_connect = false;
    cn::NetAddress connect_addr;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--version") {
            std::cout << cn::project_version << '\n';
            return 0;
        }
        if (arg == "--help") {
            printHelp();
            return 0;
        }
        if (arg == "--self-test") {
            return runSelfTest();
        }
        if (arg == "--port" && i + 1 < argc) {
            const unsigned long p = std::stoul(argv[++i]);
            if (p == 0 || p > 65535) {
                std::cerr << "Invalid port.\n";
                return 2;
            }
            listen_port = static_cast<uint16_t>(p);
            has_port = true;
            continue;
        }
        if (arg == "--connect" && i + 1 < argc) {
            if (!parseHostPort(argv[++i], connect_addr)) {
                std::cerr << "Invalid --connect address (expected ip:port).\n";
                return 2;
            }
            has_connect = true;
            continue;
        }
        std::cerr << "Unsupported option. Run rudp_demo --help.\n";
        return 2;
    }

    if (!has_port) {
        printHelp();
        return 0;
    }

    Protocol::ReliableTransport transport;
    if (!transport.bind(listen_port)) {
        std::cerr << "Failed to bind UDP port " << listen_port << '\n';
        return 1;
    }

    std::atomic<cn::PeerId> active_peer{0};
    transport.set_callbacks({
        [](cn::PeerId peer, cn::StreamId stream, cn::MessageType, const std::vector<uint8_t>& p) {
            std::cout << "\n[peer " << std::hex << peer << std::dec
                      << " s" << static_cast<int>(stream) << "] "
                      << std::string(p.begin(), p.end()) << "\n> " << std::flush;
        },
        [&](cn::PeerId peer) {
            active_peer.store(peer);
            std::cout << "\n[connected] peer=" << std::hex << peer << std::dec << "\n> " << std::flush;
        },
        [&](cn::PeerId peer, cn::LinkFailReason reason) {
            if (active_peer.load() == peer)
                active_peer.store(0);
            std::cout << "\n[disconnected] peer=" << std::hex << peer << std::dec
                      << " reason=" << cn::linkFailReasonText(reason) << "\n> " << std::flush;
        }
    });

    if (!transport.start()) {
        std::cerr << "Failed to start transport.\n";
        return 1;
    }

    std::cout << "Listening on UDP port " << transport.boundPort()
              << " (local_id=" << std::hex << transport.local_id() << std::dec << ")\n";

    if (has_connect) {
        transport.send_to_addr(connect_addr, Protocol::PacketType::JOIN, {});
        for (int attempt = 0; attempt < 10 && active_peer.load() == 0; ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (active_peer.load() == 0)
                transport.send_to_addr(connect_addr, Protocol::PacketType::JOIN, {});
        }
    }

    std::string line;
    std::cout << "> " << std::flush;
    while (std::getline(std::cin, line)) {
        if (line == "/quit" || line == "exit")
            break;
        if (!line.empty()) {
            const cn::PeerId target = active_peer.load();
            if (target == 0) {
                std::cout << "No peer connected yet.\n";
            } else {
                const auto res = transport.send(
                    target, 0, Protocol::PacketType::CHAT,
                    std::vector<uint8_t>(line.begin(), line.end()));
                if (res != cn::SendResult::OK)
                    std::cout << "Send failed: " << cn::sendResultText(res) << '\n';
            }
        }
        std::cout << "> " << std::flush;
    }

    transport.stop();
    return 0;
}
