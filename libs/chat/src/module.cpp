#include "chat/module.hpp"
#include <iostream>

namespace cn::chat {

using cn::membership::peer_list;// Define the peer_list type from the membership module
using namespace std;

void receive_chat(cn::PeerId sender_id,
                  const string& message) {
    cout << "Peer " << sender_id << ": " << message << endl;
}

namespace {

template <typename Peer, typename Id, typename Sender>
void send_to_other_peers(const vector<Peer>& peers, Id my_id,
                         const string& message, const Sender& send_to_peer) {
    for (const auto& peer : peers) {
        if (peer.id != my_id) {
            send_to_peer(peer.id, message);
        }
    }
}

} // namespace

void send_chat(const vector<peer_list>& peers, int my_id,
               const string& message, const Chatsender& sendtopeer) {
    send_to_other_peers(peers, my_id, message, sendtopeer);
}

void send_chat(const vector<cn::PeerRecord>& peers, cn::PeerId my_id,
               const string& message, const ChatSender& send_to_peer) {
    send_to_other_peers(peers, my_id, message, send_to_peer);
}

}
