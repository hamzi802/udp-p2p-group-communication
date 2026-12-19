# M2 membership and chat

`PeerApp` connects the membership directory and chat to M1's `ReliableTransport`. A peer starts by itself or joins through a known IPv4 endpoint. Directory entries represent established links. Every peer sends heartbeats and exchanges lists with its neighbors, so a bootstrap peer is only needed to enter the group.

## Source files

| File | Responsibility |
| --- | --- |
| [`apps/peer/main.cpp`](../../apps/peer/main.cpp) | Selects network mode, the standalone demo, or help/version output. |
| [`apps/peer/peer_app.hpp`](../../apps/peer/peer_app.hpp) and [`peer_app.cpp`](../../apps/peer/peer_app.cpp) | CLI options, event loop, transport callbacks, discovery, and membership messages. |
| [`libs/common/include/common/peer_directory.hpp`](../../libs/common/include/common/peer_directory.hpp) | Read-only `IPeerDirectory` contract and public peer records. |
| [`libs/membership/src/peer_directory.cpp`](../../libs/membership/src/peer_directory.cpp) | Active peers, heartbeat counters, and expiry. |
| [`libs/chat/src/module.cpp`](../../libs/chat/src/module.cpp) | Chat fan-out and display. The network overload uses the full 32-bit `PeerId`. |

## PeerApp functions

| Function | Arguments and behavior |
| --- | --- |
| `parse_peer_options(argc, argv)` | Parses `--port`, `--data-dir`, and `--bootstrap IPV4:PORT`. Port `0` requests an available local UDP port. |
| `run()` | Creates the data directory, binds UDP, attaches callbacks, and polls stdin and the transport socket. Drives discovery, transport timers, and membership expiry on one thread. |
| `update_membership(now)` | Runs expiry, JOIN retries, heartbeat sends, and periodic peer-list requests from the event loop. |
| `start_join(address, now)` | Schedules a JOIN to an IPv4 address and port. The pending list deduplicates endpoints. |
| `retry_pending_joins(now)` | Sends due JOIN attempts through `send_to_addr`. The local policy is one attempt every 500 ms, with at most 12 attempts per pending entry and 128 concurrent pending endpoints. M1 pads JOIN and supplies the session and cookie handshake. |
| `on_link_established(peer)` | Reads the linked endpoint from M1, clears the matching pending JOIN, adds or replaces the peer record, and requests a peer list. |
| `on_link_failed(peer, reason)` | Removes the peer from active membership. The app can discover the endpoint again through later gossip. |
| `send_heartbeats(now)` | Sends an unreliable unicast heartbeat to each active link once per second. The same increasing sender counter may be used for that tick's fan-out. |
| `request_peer_list(peer)` | Sends a reliable request on establishment and repeats it every two seconds for active links. |
| `handle_peer_list_request(peer, payload)` | Accepts an empty request and replies with pages of active endpoints, omitting the requester. |
| `handle_peer_list_page(payload)` | Validates page length and candidate addresses. The lower peer ID initiates a discovered link to avoid simultaneous joins. Candidates become active through the transport callback. |
| `on_message(peer, stream, type, payload)` | Dispatches stream 0 CHAT, HEARTBEAT, LEAVE, and peer-list messages from active peers. M1 handles reliability and ordered delivery. |
| `send_leave()` | Queues reliable LEAVE for active peers. After `/leave` or stdin EOF, `run()` keeps polling for up to one second to give transport time to send and retry. |
| `handle_cli_line(line)` and `read_cli_input()` | Process complete input lines. `/peers` prints the directory, `/leave` starts shutdown, and other nonempty lines broadcast CHAT. Partial lines are buffered while UDP processing continues. |
| `finish_input_line()` | Normalizes line endings, dispatches a valid line, and resets the input buffer. |

`main()` chooses the mode and calls `run_demo()` for the standalone fake-peer version. `parse_port()` validates numeric ports, `is_unicast()` checks IPv4 addresses for unicast use, and `parse_bootstrap()` uses both to validate `IPV4:PORT`. The `PeerApp` constructor stores the parsed options. `chat::send_chat()` invokes the supplied sender once per recipient, skipping the local ID, and `chat::receive_chat()` displays the sender ID and text.

The directory exposes `find_peer(id)` and `active_peers()` to its readers. `PeerApp` calls `upsert_peer(id, address, now)` on link establishment, `remove_peer(id)` on failure, `record_heartbeat(id, counter, now)` on a valid heartbeat, and `expire_peers(now, timeout)` on each poll cycle. A new link starts with a fresh counter record. Equal and older heartbeat counters do not refresh the timer. The app disconnects links after five seconds without a fresh heartbeat.

## Application payloads

These M2 payload choices use the message types from [protocol.md](../protocol.md). They are implemented here and still need the team's Section 13 sign-off. Multi-byte integers use network byte order.

| Message | Delivery and payload |
| --- | --- |
| `HEARTBEAT` (`0x13`) | Unreliable, stream 0. Exactly eight bytes containing an unsigned monotonic counter. |
| `LEAVE` (`0x14`) | Reliable, stream 0. Empty payload. The receiver disconnects the link, which triggers the membership removal callback. |
| `PEER_LIST_REQUEST` (`0x15`) | Reliable, stream 0. Empty payload. |
| `PEER_LIST_PAGE` (`0x16`) | Reliable, stream 0. Zero to 115 ten-byte records. Each record is a four-byte peer ID, four IPv4 address octets, and a two-byte port. The payload length gives the record count. Pages are processed independently. An empty page is valid, and the next periodic request repeats discovery if queue pressure stops a response. |
| `CHAT` (`0x20`) | Reliable, stream 0. Message text as bytes, up to 1,152 bytes. A received message is displayed with the sender ID supplied by M1. |

## Build and try it

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

On this Linux machine, GCC supplies the C++ standard headers used by the project. If the editor reports that `cstddef` is missing, select the CMake kit for `/usr/bin/g++` and reconfigure. A fresh GCC build directory can also be created with `cmake -S . -B build-gcc -DCMAKE_CXX_COMPILER=/usr/bin/g++`.

Start a seed in one terminal and start three more peers in separate terminals. Give each process its own port and data directory. Replace `127.0.0.1` with the seed's LAN IPv4 address when using multiple computers.

```bash
./build/apps/peer/peer --port 4100 --data-dir /tmp/cn-peer-a
./build/apps/peer/peer --port 4101 --data-dir /tmp/cn-peer-b --bootstrap 127.0.0.1:4100
./build/apps/peer/peer --port 4102 --data-dir /tmp/cn-peer-c --bootstrap 127.0.0.1:4100
./build/apps/peer/peer --port 4103 --data-dir /tmp/cn-peer-d --bootstrap 127.0.0.1:4100
```

Type `/peers` on each process and allow a few seconds for all three other endpoints to appear. Enter a chat line on one process and check for one copy on each of the other three. Type `/leave` on a peer to verify immediate removal after receipt. Terminating a peer without LEAVE exercises the five-second heartbeat timeout.

The CTest cases `peer_directory_tests` and `chat_fans_out_to_other_peers` cover directory updates, stale heartbeat rejection, expiry, and one send per remote peer. `peer_cli_chat_line_endings` checks the chat byte limit with Windows line endings and a final command without a newline. Running the executable with no arguments opens the four-pretend-peer demo.

Verification passed all 12 registered CTest cases. An earlier four-process UDP loopback run verified delayed bootstrap, discovery of all three remote peers, continued membership across a timeout interval, one chat delivery to each remote peer, immediate removal after LEAVE, and timeout removal after a process was stopped without LEAVE.

## Integration scope

The current app runs membership and chat over M1 transport. It creates the configured data directory so storage can use it when the file-store and downloader are wired into the app. Network-mode discovery uses an explicit IPv4 bootstrap address and peer-list gossip.
