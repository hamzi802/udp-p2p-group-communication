#include "chat/module.hpp"

#include <iostream>

namespace cn::chat {

void receive_chat(cn::PeerId sender_id, const std::string& message) {
    std::cout << "Peer " << sender_id << ": " << message << std::endl;
}

namespace {

template <typename Peer, typename Id, typename Sender>
void send_to_other_peers(const std::vector<Peer>& peers, Id my_id,
                         const std::string& message, const Sender& send_to_peer) {
    for (const Peer& peer : peers) {
        if (peer.id != my_id) {
            send_to_peer(peer.id, message);
        }
    }
}

} // namespace

void send_chat(const std::vector<cn::membership::peer_list>& peers, int my_id,
               const std::string& message, const Chatsender& send_to_peer) {
    send_to_other_peers(peers, my_id, message, send_to_peer);
}

void send_chat(const std::vector<cn::PeerRecord>& peers, cn::PeerId my_id,
               const std::string& message, const ChatSender& send_to_peer) {
    send_to_other_peers(peers, my_id, message, send_to_peer);
}

} // namespace cn::chat
