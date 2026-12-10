#include "membership/module.hpp"

#include <iostream>

namespace cn::membership {

bool checkduplicate(const std::vector<peer_list>& peers, int id) {
    for (const peer_list& peer : peers) {
        if (peer.id == id) {
            return true;
        }
    }
    return false;
}

bool add_peer(std::vector<peer_list>& peers, const peer_list& new_peer) {
    if (checkduplicate(peers, new_peer.id)) {
        return false;
    }
    peers.push_back(new_peer);
    return true;
}

bool removepeer_by_id(std::vector<peer_list>& peers, int id) {
    for (auto peer = peers.begin(); peer != peers.end(); ++peer) {
        if (peer->id == id) {
            peers.erase(peer);
            return true;
        }
    }
    return false;
}

void display_peer(const std::vector<peer_list>& peers) {
    if (peers.empty()) {
        std::cout << "Peer list is empty" << std::endl;
        return;
    }
    std::cout << "Peers details" << std::endl;
    for (const peer_list& peer : peers) {
        std::cout << peer.id << "|" << peer.ip_addr << "|"
                  << peer.name << "|" << peer.port_no << std::endl;
    }
}

bool update_peer(std::vector<peer_list>& peers, int id,
                 const std::string& new_ip, int new_port) {
    for (peer_list& peer : peers) {
        if (peer.id == id) {
            peer.ip_addr = new_ip;
            peer.port_no = new_port;
            return true;
        }
    }
    return false;
}

} // namespace cn::membership
