#include "chat/module.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

int main() {
    const cn::PeerId sender = 0x80000001u;
    const std::vector<cn::PeerRecord> peers{{sender, {}}, {20, {}}, {30, {}}, {40, {}}};
    std::vector<std::pair<cn::PeerId, std::string>> sends;
    cn::chat::send_chat(peers, sender, "hello",
                       [&sends](cn::PeerId recipient, const std::string& message) {
                           sends.emplace_back(recipient, message);
                       });
    std::sort(sends.begin(), sends.end());
    const std::vector<std::pair<cn::PeerId, std::string>> expected{
        {20, "hello"}, {30, "hello"}, {40, "hello"}
    };
    if (sends != expected) {
        std::cerr << "Expected one copy of hello for each of peers 20, 30, and 40\n";
        return 1;
    }
    return 0;
}
