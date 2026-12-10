#include "peer_app.hpp"

#include "chat/module.hpp"
#include "common/build_info.hpp"
#include "membership/module.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

void run_demo() {
    const std::vector<cn::membership::peer_list> peers{
        {10, "Peer_1", "192.168.10.1", 80},
        {20, "Peer_2", "192.168.10.2", 8080},
        {30, "Peer_3", "192.168.10.3", 8000},
        {40, "Peer_4", "192.168.10.4", 9000}
    };
    constexpr int my_id = 10;
    std::string line;
    if (!std::getline(std::cin, line)) {
        return;
    }
    if (line == "/peers") {
        cn::membership::display_peer(peers);
        return;
    }

    const cn::chat::Chatsender fake_send = [](int recipient, const std::string& message) {
        std::cout << "Sending message to peer with ID: " << recipient
                  << ", Message: " << message << '\n';
        cn::chat::receive_chat(my_id, message);
    };
    cn::chat::send_chat(peers, my_id, line, fake_send);
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 1) {
        run_demo();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::cout << cn::project_version << '\n';
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << "Usage: peer --port PORT [--data-dir PATH] [--bootstrap IPV4:PORT]\n"
                  << "       peer [--help | --version]\n"
                  << "Run with no arguments for the standalone chat demo.\n"
                  << "In network mode, enter chat text, /peers, or /leave.\n";
        return 0;
    }
    auto options = cn::parse_peer_options(argc, argv);
    if (!options) {
        std::cerr << "Invalid arguments. Run peer --help.\n";
        return 2;
    }
    cn::PeerApp app(std::move(*options));
    return app.run();
}
