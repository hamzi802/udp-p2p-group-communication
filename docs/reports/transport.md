# M1: Protocol, Reliable UDP Transport & Shared Interfaces

**Owner:** M1 (@Musab-Farooq)  
**Status:** Implemented & unit/integration tested (`libs/common/`, `libs/rudp/`, `apps/rudp_demo/`). Protocol spec (`docs/protocol.md`) remains `PROPOSED v1.0` until M2, M3, and M4 sign off on their payload layouts in Section 13.

This document summarizes what M1 was responsible for building, what was implemented, every protocol constant and public API contract, the complete packet/data flow, and what **M2**, **M3**, and **M4** need to know to integrate and defend the system.

---

## 1. What M1 Was Supposed to Do vs. What Was Built

| Area | Assigned Responsibility | Implemented Files |
|---|---|---|
| **Wire protocol specification** | Define header layout, byte order, CRC32, message types, handshake, reliability, and API contract | [docs/protocol.md](../../docs/protocol.md), [steps.md](../../steps.md) |
| **Shared transport contract** | Define header-only interface & result/failure types in `libs/common/` so M2–M4 never depend on `libs/rudp/` internals | [libs/common/include/common/transport.hpp](../../libs/common/include/common/transport.hpp) |
| **48-byte big-endian codec & CRC32** | Explicit field-by-field serialization, no struct casting, CRC-32/IEEE 802.3 (`0xCBF43926`) | [bytes.h](../../libs/rudp/include/bytes.h), [packet.h](../../libs/rudp/include/packet.h), [packet.cpp](../../libs/rudp/src/packet.cpp), [crc32.h](../../libs/rudp/include/crc32.h), [crc32.cpp](../../libs/rudp/src/crc32.cpp) |
| **Stateless validation** | 9-step ordered check (`parseHeader`), message type registry, zero heap allocation before peer/address checks, per-reason drop counters | [protocol.h](../../libs/rudp/include/protocol.h), [validation.h](../../libs/rudp/include/validation.h), [validation.cpp](../../libs/rudp/src/validation.cpp) |
| **Identity, sessions & handshake** | `getrandom()`/`/dev/urandom` IDs & 64-bit sessions, 3-way `JOIN`/`WELCOME`/`HELLO` with 8-byte cookie, anti-amplification, restart collision guard, stateful steps 10–14 | [session.h](../../libs/rudp/include/session.h), [session.cpp](../../libs/rudp/src/session.cpp), [handshake.h](../../libs/rudp/include/handshake.h), [handshake.cpp](../../libs/rudp/src/handshake.cpp) |
| **Sliding window, SACK, RTT/RTO & flow control** | Independent Stream 0 & Stream 1 channels, 32-slot reorder buffer, cumulative ACK + 31-bit SACK, 256-slot send queue, round-robin stream alternation, RFC 6298 RTT/RTO + Karn's rule, fast retransmit, zero-window `PROBE`, cancellation & link failure | [channel.h](../../libs/rudp/include/channel.h), [channel.cpp](../../libs/rudp/src/channel.cpp), [reliability.h](../../libs/rudp/include/reliability.h), [reliability.cpp](../../libs/rudp/src/reliability.cpp) |
| **Non-blocking UDP socket & transport API** | `PosixUdpSocket`, `ReliableTransport` (`cn::ITransport`) supporting both `pollOnce()` and a background `poll()` + self-pipe worker thread | [socket.h](../../libs/rudp/include/socket.h), [socket.cpp](../../libs/rudp/src/socket.cpp), [transport.h](../../libs/rudp/include/transport.h), [transport.cpp](../../libs/rudp/src/transport.cpp) |
| **Standalone demo & test suite** | Two-process / `--self-test` demo and 6 automated CTest suites with fault injection & 4-peer loopback mesh | [apps/rudp_demo/main.cpp](../../apps/rudp_demo/main.cpp), `libs/rudp/tests/*` |

---

## 2. All Important Constants (Wire & Reliability Limits)

Defined in [packet.h](../../libs/rudp/include/packet.h), [session.h](../../libs/rudp/include/session.h), [handshake.h](../../libs/rudp/include/handshake.h), and [docs/protocol.md](../../docs/protocol.md):

| Constant | Value | Meaning / Impact on Teammates |
|---|---|---|
| `MAGIC` | `0x5032` (`"P2"`) | First 2 bytes of every datagram |
| `VERSION` | `1` | Protocol version (other versions dropped silently) |
| `HEADER_SIZE` | `48` bytes | Fixed big-endian header before payload |
| `MAX_DATAGRAM` | `1200` bytes | Max UDP datagram size (header + payload); stays below Ethernet MTU |
| `MAX_PAYLOAD` | `1152` bytes | **Hard limit per `send()` call** (`1200 - 48`). Payloads `> 1152` return `PAYLOAD_TOO_LARGE` |
| `RECV_BUFFER` | `2048` bytes | `recvfrom()` buffer size so oversized datagrams (`> 1200`) are detected and dropped |
| `WINDOW_MAX` | `32` packets | Max in-flight packets & receive reorder buffer slots per `(peer, stream)` |
| `SEND_QUEUE_MAX` | `256` packets | Max unsent queued messages per `(peer, stream)`; beyond this `send()` returns `QUEUE_FULL` |
| `RTO_INIT_MS` | `500 ms` | Initial retransmission timeout before first RTT sample |
| `RTO_MIN_MS` / `RTO_MAX_MS` | `200 ms` / `4000 ms` | Clamp bounds for adaptive RTO (and exponential backoff ceiling) |
| `MAX_RETRIES` | `8` | Max timeout retransmissions of one packet before link fails (`RETRIES_EXHAUSTED`) |
| `FAST_RETX_DUP` | `3` | Later packets SACKed before triggering immediate fast retransmit |
| `PENDING_TTL_MS` | `5000 ms` | Lifetime of a half-open `JOIN`/`WELCOME` entry |
| `PENDING_MAX` | `32` | Max concurrent half-open handshakes per peer |
| `PENDING_PER_SRC` | `4` | Max half-open handshakes per source IP |
| `JOIN_MIN_PAYLOAD` | `64` bytes | `JOIN` payload is zero-padded to at least 64 bytes (anti-amplification) |
| `COOKIE_SIZE` | `8` bytes | Random cookie prefix in `WELCOME` and echoed in `HELLO` |

---

## 3. Message Types & Stream Ownership

Defined in [protocol.h](../../libs/rudp/include/protocol.h) and enforced by [validation.cpp](../../libs/rudp/src/validation.cpp):

| Type | Name | Owner | Reliable | Stream | Notes |
|---|---|---|---|---|---|
| `0x01` | `ACK` | M1 | No | `0` or `1` | Empty payload; `ACK_VALID` required; optional `PROBE` |
| `0x10` | `JOIN` | M2 | No | `0` | `receiver_session = 0`; padded to `>= 64` bytes; sent via `send_to_addr` |
| `0x11` | `WELCOME` | M2 | No | `0` | Built/sent by M1 handshake; payload starts with 8-byte cookie |
| `0x12` | `HELLO` | M2 | Yes | `0` | Built/sent by M1 handshake (`seq = 1`); payload starts with 8-byte cookie echo |
| `0x13` | `HEARTBEAT` | M2 | No | `0` | Sent via `send_unreliable`; refreshes liveness |
| `0x14` | `LEAVE` | M2 | Yes | `0` | Ordered graceful leave notice |
| `0x15` | `PEER_LIST_REQUEST` | M2 | Yes | `0` | Membership sync request |
| `0x16` | `PEER_LIST_PAGE` | M2 | Yes | `0` | Membership snapshot page |
| `0x20` | `CHAT` | M2 | Yes | `0` | Group chat message |
| `0x30` | `CATALOG_REQUEST` | M3 | Yes | `0` | File catalog query |
| `0x31` | `FILE_ANNOUNCE` | M3 | Yes | `0` | File availability announcement |
| `0x32` | `MANIFEST_PAGE` | M3 | Yes | `1` | Bulk manifest page |
| `0x33` | `HAVE_PAGE` | M3 | Yes | `1` | Chunk replica advertisement page |
| `0x50` | `CHUNK_REQUEST` | M4 | Yes | `1` | Request chunk/block from a holder |
| `0x51` | `CHUNK_DATA` | M4 | Yes | `1` | Chunk block data (`<= 1152` bytes payload) |
| `0x52` | `CHUNK_ERROR` | M4 | Yes | `1` | Missing/unreadable chunk response |

**Rule:** `ReliableTransport::send()` rejects any mismatch between `type`, `stream`, and `reliable` with `SendResult::BAD_TYPE`.

---

## 4. Public Transport API (`cn::ITransport`)

Include `"common/transport.hpp"` in M2/M3/M4 code. Only M2's `PeerApp` instantiates `Protocol::ReliableTransport` (from `"transport.h"`), binds one UDP port, and passes `cn::ITransport&` to all services.

```cpp
cn::PeerId local_id() const;

cn::SendResult send(cn::PeerId peer, cn::StreamId stream, cn::MessageType type,
                    const std::vector<uint8_t>& payload);

cn::SendResult send_unreliable(cn::PeerId peer, cn::MessageType type,
                               const std::vector<uint8_t>& payload);

cn::SendResult send_to_addr(const cn::NetAddress& addr, cn::MessageType type,
                            const std::vector<uint8_t>& payload); // JOIN only

size_t cancel_queued(cn::PeerId peer, cn::StreamId stream);

void set_callbacks(cn::TransportCallbacks callbacks);
// Callbacks:
// - on_message(peer, stream, type, payload)
// - on_link_established(peer)
// - on_link_failed(peer, reason)   // RETRIES_EXHAUSTED, REPLACED, LEFT
```

**Result codes:** `OK`, `PEER_UNKNOWN`, `PAYLOAD_TOO_LARGE`, `QUEUE_FULL`, `LINK_FAILED`, `BAD_TYPE`.

**Event loop modes (`Protocol::ReliableTransport`):**
- **Option A (background thread):** Call `transport.bind(port)` then `transport.start()` and `transport.stop()` on exit. Incoming packets, ACKs, and retransmission timers run automatically while `std::cin` or application code runs.
- **Option B (single-threaded `poll()` loop):** Call `transport.bind(port)` and call `transport.pollOnce(timeout_ms)` in your main loop (you can also pass `transport.socketFd()` to an external `poll()`).
- **Thread-safety rule:** Public methods are mutex-protected; callbacks are always invoked **outside** the internal mutex, so callbacks may safely call `send()` or `cancel_queued()`. Keep callbacks fast and non-blocking.

---

## 5. How M1 Works: End-to-End Packet & Data Flow

### 5.1 Receive Validation & Dispatch Pipeline

```mermaid
flowchart TD
    R["recvfrom() into 2048 B buffer"] --> P1["Stateless parseHeader() (Steps 1-9: len, magic, version, reserved, stream, type/flags, payload_len, field rules, CRC32)"]
    P1 -->|Invalid| DROP1["Drop silently + increment ValidationCounters"]
    P1 -->|Valid| HS{"Type is JOIN / WELCOME / HELLO?"}
    HS -->|Yes| HSM["HandshakeManager::handlePacket()"]
    HSM -->|"JOIN -> WELCOME / WELCOME -> HELLO / HELLO -> ACK"| OUT1["Send reply + fire on_link_established (and REPLACED if restarted)"]
    HS -->|No| SESS["SessionTable::acceptPacket() (Steps 10-14: known peer, IP:port, alive & session match, ACK/SACK range, seq window)"]
    SESS -->|Invalid| DROP2["Drop silently + increment stateful counter"]
    SESS -->|Valid| ACK{"ACK_VALID bit set?"}
    ACK -->|Yes| PROCA["ChannelState::processAckWithRecovery() -> free acked packets, update RTT (Karn's rule), fast retransmit if 3 SACKs, reply to PROBE"]
    ACK -->|No| REL{"RELIABLE bit set?"}
    PROCA --> REL
    REL -->|Yes| RXW["ChannelState::onReliableReceive() -> buffer out-of-order in 32-slot window, drop duplicates, drain consecutive messages -> send immediate ACK"]
    RXW --> CB["Dispatch on_message(peer, stream, type, payload)"]
    REL -->|"No (e.g., HEARTBEAT)"| CB
```

### 5.2 Handshake Flow (`JOIN` $\to$ `WELCOME` $\to$ `HELLO`)

```mermaid
sequenceDiagram
    participant J as Joining Peer (J)
    participant A as Existing Peer (A)
    J->>A: JOIN (unreliable, stream 0, sender_session=Sj, receiver_session=0, >=64 B)
    Note over A: Creates PendingEntry keyed by (IP:port, Sj)<br/>Generates Sa + 8-byte cookie
    A->>J: WELCOME (unreliable, sender_session=Sa, receiver_session=Sj, 8-byte cookie, <= JOIN size)
    Note over J: Checks receiver_session == Sj<br/>Installs PeerLink, calls on_link_established(A)
    J->>A: HELLO (reliable seq=1, stream 0, Sj -> Sa, cookie echo)
    Note over A: Verifies cookie & collision guard<br/>Installs PeerLink (recv_next=2), calls on_link_established(J)
    A->>J: ACK (stream 0, ack=2, window=32)
```

- **Repeated `JOIN`s:** `J` keeps the same `Sj` across retries; `A` replies idempotently with the same `Sa` and cookie without consuming extra pending slots.
- **Lost `HELLO` or lost `HELLO` `ACK`:** `HELLO` sits in `J`'s `channels[0]` in-flight queue (`seq = 1`) and retries on `RTO`. If `A` already created the link, duplicate `HELLO` is recognized as `< recv_next (2)` and re-ACKed without firing `on_link_established` twice.
- **Restart & collision guard:** A new `JOIN`/`HELLO` for an existing `peer_id` replaces the old link (`REPLACED` then `established`) **only** if it comes from the same `IP:port` or the old link is already `Failed`.

### 5.3 Outbound Send, Reliability & Dual-Stream Flow

1. Caller invokes `transport.send(peer, stream, type, payload)`.
2. `ReliableTransport` checks `stream`, registry row, `payload <= 1152`, and `Alive` link status, then appends to `link.channels[stream]`'s `256`-entry `send_queue_`.
3. `PeerLink::popNextPacketToSend()` alternates Stream `0` and Stream `1` **round-robin** (`next_rr_stream ^= 1`) while `unackedInFlight < min(32, peer_window)` and `in_flight.size() < 32`.
4. Each transmitted packet receives `seq` (starting at `1` per stream/direction), is wrapped in a 48-byte big-endian header + CRC32, and stays in `in_flight_` with `sent_at_ms`, `last_sent_ms`, `retries = 0`, `retransmitted = false`.
5. **Recovery mechanisms:**
   - **Cumulative ACK + SACK:** Frees all packets `< ack`, marks out-of-order packets via the 31-bit `sack` bitmap, and updates `peer_window`.
   - **RFC 6298 RTT/RTO + Karn's rule:** Updates `SRTT`/`RTTVAR`/`RTO` only from packets that were **not** retransmitted (`!retransmitted`).
   - **Fast retransmit:** When `3` later packets are SACKed while an earlier packet is unacked, that earlier packet is retransmitted immediately once.
   - **Timeout & backoff:** On `now - last_sent >= RTO`, retransmits expired packets and doubles `RTO` (up to `4000 ms`). Exceeding `8` retries marks the link `Failed`, clears both channels, and fires `on_link_failed(peer, RETRIES_EXHAUSTED)` once.
   - **Zero-window probing:** When `peer_window == 0`, new sends pause, already-in-flight packets continue timing out/retransmitting, and an `ACK | PROBE` packet is sent every `RTO` until `window > 0` returns.

---

## 6. Integration Notes for M2, M3, and M4

- **M2 (Membership & Chat):**
  - Call `send_to_addr(bootstrap_addr, PacketType::JOIN, {})` and retry on your schedule until `on_link_established(peer)` fires; then send `PEER_LIST_REQUEST` / `PEER_LIST_PAGE` / `CHAT` / `LEAVE` on **Stream 0**, and `HEARTBEAT` via `send_unreliable()`.
  - Once you learn other peers from `PEER_LIST_PAGE`, call `send_to_addr(peer_addr, JOIN, {})` for each new peer to form the P2P mesh.
  - Note: M1 enforces `JOIN` payload `>= 64` bytes (auto-padded), `ACK` empty payload, and `HELLO` starting with the 8-byte cookie. Include a monotonic counter inside your `HEARTBEAT` payload to prevent intra-session replay.
- **M3 (Hashing, FileStore & Placement):**
  - Use **Stream 0** for `CATALOG_REQUEST` and `FILE_ANNOUNCE`, and **Stream 1** for `MANIFEST_PAGE` and `HAVE_PAGE`.
  - Keep every serialized page payload `<= 1152` bytes (`MAX_PAYLOAD`).
- **M4 (FileTransfer & Failover):**
  - Send `CHUNK_REQUEST`, `CHUNK_DATA`, and `CHUNK_ERROR` on **Stream 1**, splitting each 16 KiB chunk into `<= 1152`-byte blocks (M1 does not fragment datagrams).
  - You can keep up to `32` packets in flight + `256` queued per peer without blocking M2's Stream 0 chat.
  - On `on_link_failed(peer, reason)`, immediately call `cancel_queued(peer, 1)` to drop unsent block requests and switch remaining blocks to a surviving replica (ignore any late in-flight packets from the failed peer).

---

## 7. Verification Commands & Observed Results

### Full Project Build & CTest Suite
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure --no-tests=error
```
Observed output: **9/9 tests passed (`0.07 sec`), 0 compiler warnings**:
- `rudp_codec_crc_tests` — endian helpers, `crc32("123456789") == 0xCBF43926`, Test Vectors A/B/C, header/payload corruption checks
- `rudp_validation_tests` — all 16 registered message types, steps 1–9 ordering & drop counters
- `rudp_session_handshake_channel_tests` — 32-bit wraparound, `SessionTable` steps 10–14, `JOIN`/`WELCOME`/`HELLO` cookie handshake, pending caps, anti-amplification, collision/restart guard
- `rudp_window_ack_queue_tests` — 32-slot reorder delivery, SACK bitmaps, 256-slot queue bounds, round-robin Stream 0/1 scheduling, wire loss + reordering
- `rudp_reliability_flow_tests` — RFC 6298 RTT/RTO clamping, Karn's rule, exponential backoff, `MAX_RETRIES = 8` link failure, fast retransmit (`FAST_RETX_DUP = 3`), zero-window `PROBE` recovery
- `rudp_transport_integration_tests` — all `SendResult` codes, `cancel_queued`, retry exhaustion, lost `JOIN`/`WELCOME`/`HELLO`/`ACK`, fault-injected loss/duplication/reordering/corruption, peer restart replacement, and a 4-peer real loopback UDP mesh
- `peer_help`, `peer_version`, `peer_rejects_unsupported_option`

### Standalone Demo Verification
```bash
./build/apps/rudp_demo/rudp_demo --self-test
```
Observed output:
```text
[Peer A] link established with 9a9f254e
[Peer B] link established with 9c58dcc3
[Peer B] recv from 9c58dcc3 stream=0 text="Hello reliable UDP!"
[Peer B] recv from 9c58dcc3 stream=1 text="Stream 1 bulk payload"
Self-test succeeded.
```

Two-terminal interactive test:
```bash
# Terminal 1
./build/apps/rudp_demo/rudp_demo --port 5001

# Terminal 2
./build/apps/rudp_demo/rudp_demo --port 5002 --connect 127.0.0.1:5001
```

---

## 8. Assumptions, Limitations & Instructor Defense Summary

- **No congestion control:** Per project scope, flow control (`window`, max `32` in flight) is implemented, while TCP-style `cwnd` / slow-start congestion control is intentionally omitted.
- **No datagram fragmentation:** One message = one UDP datagram (`<= 1152` payload bytes).
- **Security scope:** CRC32 detects accidental corruption and 64-bit random sessions + cookies block off-path spoofing and stale/restarted replays, but v1 does not encrypt traffic or authenticate against an on-path LAN sniffer (optional future work).
- **One-sentence defense summary:**  
  *"M1 provides a peer-to-peer **Selective Repeat ARQ** transport over a single non-blocking POSIX UDP socket using a 48-byte big-endian header, CRC32, a 3-way cookie handshake with per-incarnation 64-bit sessions, two independent round-robin streams (chat vs. file chunks), 32-packet sliding windows with cumulative ACK + 31-bit SACK, RFC 6298 RTT/RTO estimation with Karn's rule, fast retransmit, and zero-window probing."*
