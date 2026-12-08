#pragma once

#include <string>
#include <vector>
#include <functional>
#include "common/peer_directory.hpp"
#include "membership/module.hpp"

namespace cn::chat {

void receive_chat(cn::PeerId sender_id,
                  const std::string& message);

using Chatsender = std::function<void(int recepient_id,const std::string& message)>;
void send_chat(const std::vector<cn::membership::peer_list>& peers,
               int my_id,
               const std::string& message,
               const Chatsender& sendtopeer
            );

using ChatSender = std::function<void(cn::PeerId, const std::string&)>;
void send_chat(const std::vector<cn::PeerRecord>& peers, cn::PeerId my_id,
               const std::string& message, const ChatSender& send_to_peer);

}
