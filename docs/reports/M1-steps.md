# Reliable UDP Protocol --- Implementation Roadmap

This README is the step-by-step implementation plan for **Protocol
Specification v1 (M1 / I03)**.

The goal is to evolve the current basic UDP implementation into a
reusable reliable UDP transport layer for the P2P chat application.
Follow the stages in order. Each stage should compile and pass its tests
before the next stage begins.

> **Important:** The protocol specification is currently marked
> **PROPOSED v1.0**. Do not silently change wire-format fields, message
> type values, or reliability semantics while implementing it. Record
> any proposed change and get agreement from the relevant project
> members. M2, M3, and M4 still need to sign off on the decisions listed
> in section 13 of the specification.

------------------------------------------------------------------------

## 1. Final target

The finished M1 transport layer should provide:

-   Explicit serialization and parsing of the 48-byte protocol header.
-   Validation of every received datagram before it reaches protocol
    state.
-   CRC32 corruption detection.
-   Peer identity and per-link session management.
-   A JOIN / WELCOME / HELLO handshake.
-   Two independent reliable streams per peer link:
    -   Stream 0: control and chat.
    -   Stream 1: bulk file data.
-   Reliable, in-order, exactly-once delivery within each stream and
    link incarnation.
-   A sliding send and receive window with cumulative ACK and SACK.
-   Retransmission timeout calculation, exponential backoff, and fast
    retransmit.
-   Receiver flow-control windows and zero-window probing.
-   Bounded queues, retry limits, link-failure reporting, and clean link
    teardown.
-   A transport API that M2, M3, and M4 can use without implementing
    their own reliability.

The target constants and exact field definitions are in `protocol.md`.
That file is the wire-protocol authority; this README is the
implementation sequence.

------------------------------------------------------------------------

## 2. Current starting point

The first milestone is already implemented:

-   A basic UDP socket can send and receive datagrams.
-   The packet has a `MAGIC`, `VERSION`, `type`, sequence number, and
    payload length.
-   The message types currently include `ACK` and `DATA`.
-   A packet builder and parser are used instead of sending a C++ struct
    directly.
-   Basic ACK-based delivery has been tested.

This is only a prototype. It does **not** yet implement the final
48-byte header, sessions, handshake, CRC, streams, SACK, or sliding
windows.

Keep the existing working version in version control before beginning
the changes. It is useful as a known-good baseline.

------------------------------------------------------------------------

## 3. Recommended source organization

Keep protocol declarations in `include/` and implementations in `src/`.
Keep tests separate.

``` text
project/
├── include/
│   └── protocol/
│       ├── protocol.h
│       ├── packet.h
│       ├── crc32.h
│       ├── peer.h
│       ├── session.h
│       ├── channel.h
│       ├── reliability.h
│       └── transport.h
├── src/
│   └── protocol/
│       ├── packet.cpp
│       ├── crc32.cpp
│       ├── peer.cpp
│       ├── session.cpp
│       ├── channel.cpp
│       ├── reliability.cpp
│       └── transport.cpp
├── tests/
│   ├── CMakeLists.txt
│   ├── packet_tests.cpp
│   ├── crc32_tests.cpp
│   ├── validation_tests.cpp
│   ├── reliability_tests.cpp
│   └── integration_tests.cpp
├── CMakeLists.txt
└── README.md
```

This is a suggested organization, not a requirement to create every file
immediately. It is fine to keep a smaller number of files while a stage
is small. Split a component out when it has a clear responsibility.

### Design boundaries

Keep these responsibilities separate:

  Component      Responsibility
  -------------- ---------------------------------------------------
  Packet codec   Encode and decode bytes; no socket or peer state
  CRC32          Calculate and verify datagram CRC
  Validation     Stateless and stateful packet checks
  Peer/session   Identity, endpoint, session IDs, link incarnation
  Handshake      JOIN, WELCOME, HELLO and pending entries
  Channel        Per-stream sequence and receive-window state
  Reliability    Queues, ACK/SACK, retransmission, RTT/RTO
  Transport      UDP socket I/O, dispatch, timers and public API

Do not put all reliability logic into `encodePacket()` or
`decodePacket()`. The codec should only convert between structured
packets and bytes.

------------------------------------------------------------------------

# Implementation stages

## Stage 0 --- Preserve the working baseline

**Goal:** Keep a known-good version before changing the protocol.

Tasks:

-   [ ] Commit or copy the current working ACK/DATA implementation.
-   [ ] Confirm the current client and server compile.
-   [ ] Confirm a basic message can be sent and acknowledged.
-   [ ] Keep the current tests or record the commands and expected
    output.
-   [ ] Create a new implementation branch or a separate milestone
    commit.

**Tests / completion criteria:**

-   [ ] The old prototype still builds.
-   [ ] A client can send a DATA packet.
-   [ ] The receiver returns an ACK.
-   [ ] The sender recognizes the matching ACK.

Do not add new features in this stage.

------------------------------------------------------------------------

## Stage 1 --- Implement the final 48-byte header

**Goal:** Replace the prototype's 10-byte header with the exact 48-byte
header in `protocol.md`, section 3.

Implement a logical C++ header structure. Do not serialize it by copying
its memory.

Fields and offsets:

    Offset   Size Field
  -------- ------ --------------------
         0      2 `magic`
         2      1 `version`
         3      1 `type`
         4      1 `flags`
         5      1 `stream`
         6      2 `window`
         8      4 `sender_id`
        12      8 `sender_session`
        20      8 `receiver_session`
        28      4 `seq`
        32      4 `ack`
        36      4 `sack`
        40      2 `payload_len`
        42      2 `reserved`
        44      4 `crc32`

Tasks:

-   [ ] Define the constants from specification section 2:
    -   `MAGIC = 0x5032`
    -   `VERSION = 1`
    -   `HEADER_SIZE = 48`
    -   `MAX_DATAGRAM = 1200`
    -   `MAX_PAYLOAD = 1152`
    -   `RECV_BUFFER = 2048`
-   [ ] Define a logical `PacketHeader` structure with every field
    above.
-   [ ] Define a packet/message structure that contains the header and
    payload bytes.
-   [ ] Implement `writeU16`, `writeU32`, and `writeU64` helpers.
-   [ ] Implement matching `readU16`, `readU32`, and `readU64` helpers.
-   [ ] Use big-endian/network byte order for every multi-byte field.
-   [ ] Implement `encodePacket()` with explicit field offsets.
-   [ ] Implement `decodePacket()` with explicit field offsets and
    bounds checks.
-   [ ] Ensure `payload_len` equals the actual payload size.
-   [ ] Ensure the encoded datagram never exceeds 1200 bytes.
-   [ ] Do not use `memcpy()` to serialize the whole header, struct
    casts, or `#pragma pack`.

**Tests / completion criteria:**

-   [ ] An empty-payload packet encodes to exactly 48 bytes.
-   [ ] A two-byte payload encodes to exactly 50 bytes.
-   [ ] Every field can be encoded and decoded without changing its
    value.
-   [ ] Test values containing high bits prove that byte order is
    correct.
-   [ ] A payload of 1152 bytes is accepted.
-   [ ] A payload larger than 1152 bytes is rejected.
-   [ ] Truncated headers are rejected.
-   [ ] The codec reproduces all fields in the specification's test
    vectors once CRC32 is implemented in Stage 2.

**Do not implement reliability changes yet.** First make the codec
correct and independently testable.

------------------------------------------------------------------------

## Stage 2 --- Implement CRC32

**Goal:** Detect accidental corruption of a complete datagram.

Implement the exact CRC variant from specification section 3.1:

-   CRC-32/IEEE 802.3.
-   Reflected input and output.
-   Initial value `0xFFFFFFFF`.
-   Final XOR `0xFFFFFFFF`.
-   Polynomial `0x04C11DB7` (reflected implementation commonly uses
    `0xEDB88320`).

Tasks:

-   [ ] Add a dedicated `crc32` function.
-   [ ] Add a helper that calculates the CRC over the entire datagram.
-   [ ] When encoding, set the header's CRC field to zero before
    calculating the CRC.
-   [ ] Write the calculated CRC into bytes 44--47 in big-endian order.
-   [ ] When decoding, read the received CRC.
-   [ ] Temporarily treat bytes 44--47 as zero while calculating the
    verification CRC.
-   [ ] Reject a datagram if its calculated CRC differs from the
    received CRC.
-   [ ] Keep CRC code independent of socket handling.

**Tests / completion criteria:**

-   [ ] `CRC32("123456789") == 0xCBF43926`.
-   [ ] A packet encoded by the codec passes CRC verification.
-   [ ] Changing one header byte causes CRC verification to fail.
-   [ ] Changing one payload byte causes CRC verification to fail.
-   [ ] A packet with an incorrect CRC is rejected.
-   [ ] Reproduce the CRC values in test vectors A, B, and C from
    specification section 12.

------------------------------------------------------------------------

## Stage 3 --- Add message types, flags and structural validation

**Goal:** Reject malformed or inconsistent packets before they affect
protocol state.

Implement the message registry from specification section 6. Initially,
you can implement only the types needed for the current stage, but
reserve the specified values and do not assign conflicting values.

Initial types:

-   [ ] `ACK = 0x01`
-   [ ] `JOIN = 0x10`
-   [ ] `WELCOME = 0x11`
-   [ ] `HELLO = 0x12`
-   [ ] `HEARTBEAT = 0x13`
-   [ ] `LEAVE = 0x14`
-   [ ] `PEER_LIST_REQUEST = 0x15`
-   [ ] `PEER_LIST_PAGE = 0x16`
-   [ ] `CHAT = 0x20`
-   [ ] Reserve M3 values `0x30`--`0x33`.
-   [ ] Reserve M4 values `0x50`--`0x52`.

Implement flags:

-   [ ] `RELIABLE` --- bit 0.
-   [ ] `ACK_VALID` --- bit 1.
-   [ ] `PROBE` --- bit 2.
-   [ ] Bits 3--7 must be zero.

Implement stateless validation in the order specified in section 7:

-   [ ] Datagram length is between 48 and 1200 bytes.
-   [ ] Magic is correct.
-   [ ] Version is supported.
-   [ ] Reserved field and reserved flag bits are zero.
-   [ ] Stream is 0 or 1.
-   [ ] Type is registered.
-   [ ] The type's required reliability flag and stream match the
    registry.
-   [ ] Payload length matches the datagram length minus 48.
-   [ ] Sender ID and sender session are nonzero.
-   [ ] Reliable packets have nonzero sequence numbers; unreliable
    packets have sequence zero.
-   [ ] ACK fields and window are zero if `ACK_VALID` is absent.
-   [ ] Window is no greater than 32.
-   [ ] SACK bit 31 is clear.
-   [ ] `PROBE` is used only on ACK.
-   [ ] ACK has `ACK_VALID` and no `RELIABLE`.
-   [ ] JOIN and WELCOME have `ACK_VALID` clear.
-   [ ] Receiver session is zero only for JOIN.
-   [ ] CRC is valid.

Tasks:

-   [ ] Add a parse/validation result enum with a distinct result for
    each failure category.
-   [ ] Add per-reason counters for invalid packets.
-   [ ] Drop invalid packets silently; do not reply to malformed
    packets.
-   [ ] Keep stateless parsing separate from stateful peer/link
    validation.

**Tests / completion criteria:**

-   [ ] Each validation rule has at least one rejection test.
-   [ ] Valid ACK, JOIN, WELCOME, HELLO and CHAT examples pass the
    appropriate structural checks.
-   [ ] Unknown message types are rejected.
-   [ ] Invalid packets do not trigger ACKs or other responses.
-   [ ] Each failure increments the correct counter.

------------------------------------------------------------------------

## Stage 4 --- Introduce peer identity and link sessions

**Goal:** Track which process sent a packet and which incarnation of a
peer link it belongs to.

Specification section 8 defines:

-   A random, nonzero 32-bit `sender_id` per process.
-   A fresh random, nonzero 64-bit session ID per link incarnation, per
    endpoint.
-   `sender_session` identifies the sender's session.
-   `receiver_session` identifies the receiver's session.
-   Sessions are never reused.

Tasks:

-   [ ] Generate a nonzero `sender_id` using `getrandom()` or
    `/dev/urandom`.
-   [ ] Generate nonzero 64-bit session IDs using the same secure random
    source.
-   [ ] Create a peer record keyed by `sender_id`.
-   [ ] Store the peer's source IP and UDP port.
-   [ ] Store local and remote session IDs for each link.
-   [ ] Store link state and liveness timestamp.
-   [ ] Implement stateful checks for source address and session IDs.
-   [ ] Validate ACK ranges and SACK references against the sender's
    actual sent state.
-   [ ] Validate reliable sequence numbers against the receive window.
-   [ ] Reject stale packets from an earlier link incarnation.
-   [ ] Implement the peer-ID collision/restart guard described in
    section 8.

**Tests / completion criteria:**

-   [ ] Zero IDs and zero sessions are rejected where prohibited.
-   [ ] Packets with a wrong source address are rejected.
-   [ ] Packets with a stale receiver session are rejected.
-   [ ] Packets with a stale sender session are rejected.
-   [ ] A new session cannot silently replace an established live link.
-   [ ] A restarted peer can establish a new link according to the
    restart rules.

------------------------------------------------------------------------

## Stage 5 --- Implement JOIN / WELCOME / HELLO handshake

**Goal:** Establish a link before normal reliable traffic is accepted.

Implement the three-message handshake in specification section 8.

### 5.1 JOIN

-   [ ] Build an unreliable JOIN packet.
-   [ ] Set `receiver_session = 0`.
-   [ ] Use the joining peer's session as `sender_session`.
-   [ ] Pad the payload to at least 64 bytes.
-   [ ] Implement the JOIN retry schedule in coordination with M2.
-   [ ] Repeated JOINs for the same pending key use the same session.

### 5.2 WELCOME

-   [ ] On a valid JOIN, generate a fresh responder session.
-   [ ] Generate an unpredictable 8-byte cookie.
-   [ ] Store a pending entry keyed by source address and joining
    session.
-   [ ] Put the cookie at the beginning of the WELCOME payload.
-   [ ] Set WELCOME's receiver session to the JOIN sender session.
-   [ ] Ensure the WELCOME datagram is no larger than the triggering
    JOIN.
-   [ ] Repeated JOINs for the same pending key return the same
    responder session and cookie.
-   [ ] Enforce pending-entry expiry and limits.

### 5.3 HELLO

-   [ ] The joining peer accepts WELCOME only when its receiver session
    matches its own JOIN session.
-   [ ] Send HELLO reliably with sequence number 1 on stream 0.
-   [ ] Echo the cookie in the first 8 payload bytes.
-   [ ] The responder validates the pending entry and cookie.
-   [ ] Create the established link only after a valid HELLO.
-   [ ] ACK the HELLO.
-   [ ] Allow normal reliable traffic only after the link is
    established.

**Tests / completion criteria:**

-   [ ] A valid three-message handshake establishes both endpoints.
-   [ ] A wrong cookie does not establish a link.
-   [ ] A WELCOME with the wrong receiver session is ignored.
-   [ ] An expired pending entry cannot establish a link.
-   [ ] Pending-entry total and per-source limits are enforced.
-   [ ] WELCOME never violates the anti-amplification size rule.
-   [ ] Repeated JOINs behave idempotently.

------------------------------------------------------------------------

## Stage 6 --- Implement independent channel state for streams 0 and 1

**Goal:** Maintain separate reliable sequence spaces for control/chat
and bulk data.

Each link has exactly two streams. Each direction has independent
sequence state.

Tasks:

-   [ ] Define a channel state structure.
-   [ ] Maintain `send_una` and `send_next` for each sending direction
    and stream.
-   [ ] Maintain `recv_next` for each receiving direction and stream.
-   [ ] Start the first reliable sequence number at 1 for every stream
    and direction.
-   [ ] Keep stream 0 and stream 1 independent.
-   [ ] Implement 32-bit serial-number comparison as specified in
    section 9.1.
-   [ ] Handle sequence wraparound safely.
-   [ ] Ensure a stalled stream 1 does not block stream 0.
-   [ ] Ensure packets from different peers never share sequence state.

**Tests / completion criteria:**

-   [ ] Stream 0 and stream 1 both begin at sequence 1.
-   [ ] Sending on stream 0 does not change stream 1's sequence.
-   [ ] Receiving on stream 1 does not change stream 0's receive state.
-   [ ] Two peers maintain independent sequence spaces.
-   [ ] Wraparound comparison tests pass near `UINT32_MAX`.

------------------------------------------------------------------------

## Stage 7 --- Implement the receive window and ordered delivery

**Goal:** Accept out-of-order packets, buffer them, suppress duplicates,
and deliver messages in order.

The receive window is 32 packets per channel.

Tasks:

-   [ ] Allocate a bounded receive-window structure for each channel.
-   [ ] Accept a reliable packet if its sequence is within
    `[recv_next, recv_next + 31]` using serial arithmetic.
-   [ ] Reject packets outside the receive window.
-   [ ] Detect packets below `recv_next` as duplicates.
-   [ ] Detect a packet whose receive slot is already occupied as a
    duplicate.
-   [ ] Buffer valid out-of-order packets.
-   [ ] When the `recv_next` slot is filled, deliver that packet to the
    application.
-   [ ] Continue delivering consecutive buffered packets.
-   [ ] Increment `recv_next` for each delivered packet.
-   [ ] Never deliver one reliable packet twice.
-   [ ] Never skip a missing sequence number.
-   [ ] Keep the application callback non-blocking; queue expensive
    application work elsewhere.

**Tests / completion criteria:**

-   [ ] In-order packets are delivered immediately.
-   [ ] Out-of-order packets are buffered.
-   [ ] Missing packets prevent later packets from being delivered.
-   [ ] Arrival of the missing packet releases the consecutive buffered
    packets in order.
-   [ ] Duplicates are not delivered twice.
-   [ ] Packets outside the receive window are dropped.
-   [ ] Stream 1 reordering does not block stream 0.

------------------------------------------------------------------------

## Stage 8 --- Implement ACK and SACK generation and processing

**Goal:** Tell the sender exactly which packets have arrived.

The specification uses:

-   Cumulative `ack`: the next expected sequence number; all earlier
    sequence numbers have been received.
-   `sack`: bit `i` means sequence `ack + 1 + i` has been received.
-   `window`: free receive reorder slots, from 0 to 32.

Tasks:

-   [ ] Generate an ACK immediately for every valid reliable packet.
-   [ ] Re-ACK duplicates.
-   [ ] Set ACK's stream to the stream being acknowledged.
-   [ ] Set `ACK_VALID`.
-   [ ] Set `ack = recv_next`.
-   [ ] Build the SACK bitmap from buffered out-of-order packets.
-   [ ] Set `window = 32 - buffered_out_of_order`.
-   [ ] Ensure SACK bit 31 is always zero.
-   [ ] Process cumulative ACKs at the sender.
-   [ ] Process SACK bits and mark the corresponding sent packets
    acknowledged.
-   [ ] Validate that ACK values are within `[send_una, send_next]`.
-   [ ] Validate that SACK never acknowledges a sequence number that was
    not sent.
-   [ ] Ensure ACKs are not themselves reliable or retransmitted.

**Tests / completion criteria:**

-   [ ] An in-order packet advances cumulative ACK.
-   [ ] An out-of-order packet sets the correct SACK bit.
-   [ ] Receiving the missing packet advances cumulative ACK across
    buffered packets.
-   [ ] Duplicate packets cause another ACK.
-   [ ] Invalid ACKs and SACK references are rejected.
-   [ ] ACK state for stream 0 cannot acknowledge stream 1 packets.

------------------------------------------------------------------------

## Stage 9 --- Implement the sender queue and sliding window

**Goal:** Send multiple reliable packets without waiting for each
individual ACK.

Constants:

-   `WINDOW_MAX = 32`.
-   `SEND_QUEUE_MAX = 256` per channel.
-   Effective in-flight limit is `min(WINDOW_MAX, peer_window)`.

Tasks:

-   [ ] Implement a bounded outgoing queue per channel.
-   [ ] Return `QUEUE_FULL` if the queue is full.
-   [ ] Assign sequence numbers consistently when messages are accepted
    for transmission.
-   [ ] Track every transmitted packet until acknowledged.
-   [ ] Store its serialized data or enough information to retransmit it
    identically.
-   [ ] Store `sent_at`, retry count, and retransmission status.
-   [ ] Send while the in-flight count is below the effective window.
-   [ ] Free packets acknowledged cumulatively or selectively.
-   [ ] Send newly queued packets as window capacity becomes available.
-   [ ] Alternate streams when both have ready packets, using
    round-robin scheduling.

**Tests / completion criteria:**

-   [ ] Multiple packets can be in flight before ACKs arrive.
-   [ ] In-flight packets never exceed the peer's advertised window or
    32.
-   [ ] A full queue returns `QUEUE_FULL`.
-   [ ] ACKs release the correct queue/in-flight entries.
-   [ ] New packets are transmitted when capacity becomes available.
-   [ ] Both streams make progress when both have queued traffic.

------------------------------------------------------------------------

## Stage 10 --- Implement RTT estimation and retransmission timers

**Goal:** Retransmit lost packets and adapt timeout values to measured
network latency.

Use the exact rules from specification section 9.2.

Tasks:

-   [ ] Start with `RTO_INIT = 500 ms`.
-   [ ] Clamp RTO to `RTO_MIN = 200 ms` and `RTO_MAX = 4000 ms`.
-   [ ] Record send timestamps.
-   [ ] Calculate RTT samples only for packets that were not
    retransmitted (Karn's rule).
-   [ ] On the first sample, set `SRTT = R` and `RTTVAR = R / 2`.
-   [ ] On later samples, update:
    -   `RTTVAR = 3/4 * RTTVAR + 1/4 * abs(SRTT - R)`
    -   `SRTT = 7/8 * SRTT + 1/8 * R`
-   [ ] Calculate `RTO = SRTT + 4 * RTTVAR`.
-   [ ] Clamp the calculated RTO.
-   [ ] On timeout, retransmit the packet.
-   [ ] Double RTO on timeout, up to `RTO_MAX`.
-   [ ] Increment the retry count.
-   [ ] Fail the link when retries exceed `MAX_RETRIES = 8`.
-   [ ] Share the RTT/RTO estimator per link as specified.

**Tests / completion criteria:**

-   [ ] First RTT sample initializes SRTT and RTTVAR correctly.
-   [ ] Later samples update both values correctly.
-   [ ] RTO is clamped to the specified bounds.
-   [ ] Retransmitted packets do not contribute RTT samples.
-   [ ] Timeout causes retransmission of the same sequence number.
-   [ ] Backoff doubles RTO up to the maximum.
-   [ ] Retry exhaustion reports link failure once.

------------------------------------------------------------------------

## Stage 11 --- Implement fast retransmit

**Goal:** Detect a likely missing packet before its retransmission
timeout expires.

Specification rule: retransmit an earlier unacknowledged packet after
`FAST_RETX_DUP = 3` later packets have been SACKed.

Tasks:

-   [ ] Track later packets newly acknowledged by SACK.
-   [ ] Detect when three later packets are SACKed while an earlier
    packet remains unacknowledged.
-   [ ] Retransmit the missing packet once for that loss indication.
-   [ ] Avoid repeatedly fast-retransmitting the same packet from
    duplicate ACK information.
-   [ ] Keep timeout retransmission as a fallback.

**Tests / completion criteria:**

-   [ ] A missing packet followed by three later SACKed packets triggers
    fast retransmit.
-   [ ] Fewer than three later SACKed packets do not trigger it.
-   [ ] A packet already acknowledged is never fast-retransmitted.
-   [ ] Duplicate SACK information does not repeatedly count the same
    later packet.

------------------------------------------------------------------------

## Stage 12 --- Implement flow control and zero-window probing

**Goal:** Prevent sending to a peer whose receive buffer has no free
slots and recover when a window update is lost.

Tasks:

-   [ ] Store the latest advertised `peer_window` for each stream.
-   [ ] Limit in-flight packets to `min(32, peer_window)`.
-   [ ] Stop sending new reliable packets when peer window is zero.
-   [ ] Continue retransmitting packets already in flight.
-   [ ] When peer window is zero, send an ACK with `PROBE` every RTO.
-   [ ] On receiving a PROBE, immediately reply with an ACK.
-   [ ] Resume queued transmission when a nonzero window is advertised.

**Tests / completion criteria:**

-   [ ] Sender respects a reduced peer window.
-   [ ] Sender stops new transmissions at window zero.
-   [ ] Sender continues retransmitting already-sent packets.
-   [ ] PROBE causes an immediate ACK response.
-   [ ] A later nonzero window resumes transmission.
-   [ ] A lost window update does not permanently deadlock the channel.

------------------------------------------------------------------------

## Stage 13 --- Implement cancellation and link failure

**Goal:** Clean up failed links without creating sequence gaps or
delivering stale data.

Tasks:

-   [ ] Implement `cancel_queued(peer, stream)`.
-   [ ] Cancel only packets that have never been transmitted.
-   [ ] Do not abandon already-transmitted sequence numbers.
-   [ ] On retry exhaustion, mark the link failed.
-   [ ] Discard both streams and all queues for that link incarnation.
-   [ ] Report `link_failed(peer, reason)` exactly once.
-   [ ] Do not deliver any more packets from the failed incarnation.
-   [ ] Require a new handshake before communicating with that peer
    again.
-   [ ] Support the specified reasons: `RETRIES_EXHAUSTED`, `REPLACED`,
    and `LEFT`.

**Tests / completion criteria:**

-   [ ] Queued unsent packets are cancelled.
-   [ ] In-flight packets are not silently removed by cancellation.
-   [ ] Link failure clears both channels.
-   [ ] Failure callback occurs once.
-   [ ] Packets from the failed session are ignored.
-   [ ] A new session can establish a new link.

------------------------------------------------------------------------

## Stage 14 --- Implement the public transport API

**Goal:** Expose a stable interface for M2, M3, and M4.

Implement the API contract from specification section 10:

``` cpp
send(peer, stream, type, payload)
send_unreliable(peer, type, payload)
send_to_addr(addr, type, payload)
cancel_queued(peer, stream)

on_message(peer, stream, type, payload)
on_link_established(peer)
on_link_failed(peer, reason)
```

Implement the specified result codes:

-   `OK`
-   `PEER_UNKNOWN`
-   `PAYLOAD_TOO_LARGE`
-   `QUEUE_FULL`
-   `LINK_FAILED`
-   `BAD_TYPE`

Tasks:

-   [ ] Define public result-code types.
-   [ ] Validate the requested peer, stream, type, and payload size.
-   [ ] Route reliable messages through the appropriate channel.
-   [ ] Route unreliable messages without sequence allocation or
    retransmission.
-   [ ] Restrict `send_to_addr` to the permitted multicast/bootstrap
    JOIN use.
-   [ ] Deliver received application messages through callbacks or a
    documented event queue.
-   [ ] Report link establishment and failure.
-   [ ] Document thread-safety and callback execution rules.
-   [ ] Keep M1 internals hidden behind the transport interface.

**Tests / completion criteria:**

-   [ ] Each result code has a test.
-   [ ] M2/M3/M4 can send without manipulating sequence numbers or ACKs.
-   [ ] Applications receive reliable messages once and in order per
    stream.
-   [ ] Applications can send permitted unreliable messages.
-   [ ] Callbacks report link lifecycle correctly.

------------------------------------------------------------------------

## Stage 15 --- Integrate UDP socket I/O, event loop and timers

**Goal:** Run the protocol continuously rather than only while an
application is sending or waiting for input.

Tasks:

-   [ ] Create and bind the UDP socket.
-   [ ] Use a receive buffer of 2048 bytes.
-   [ ] Detect and reject datagrams outside the 48--1200 byte range.
-   [ ] Receive datagrams continuously.
-   [ ] Run stateless parsing and validation before stateful processing.
-   [ ] Dispatch valid packets to handshake, ACK, reliability, or
    application handling.
-   [ ] Schedule retransmission and handshake timers.
-   [ ] Ensure incoming packets can be ACKed even when the application
    is idle.
-   [ ] Avoid blocking the network event loop in application callbacks.
-   [ ] Make shutdown release the socket, timers, and peer state
    cleanly.

**Tests / completion criteria:**

-   [ ] The process receives and ACKs packets while no user input is
    being entered.
-   [ ] Retransmission timers fire without new application traffic.
-   [ ] Multiple peers can be serviced without one peer blocking the
    others.
-   [ ] Shutdown does not leave a running timer or receiver thread.
-   [ ] Socket errors are handled without corrupting protocol state.

------------------------------------------------------------------------

## Stage 16 --- Complete protocol test suite

**Goal:** Verify correctness under loss, duplication, reordering,
corruption, and peer failure.

### Codec and validation tests

-   [ ] Test vectors A, B, and C match exactly.
-   [ ] CRC check value matches.
-   [ ] Invalid magic, version, flags, type, length, reserved fields,
    and CRC are rejected.
-   [ ] Invalid packets receive no response.
-   [ ] Oversized datagrams are rejected.

### Reliability tests

-   [ ] No packet loss.
-   [ ] DATA packet loss.
-   [ ] ACK packet loss.
-   [ ] Duplicate DATA.
-   [ ] Duplicate ACK.
-   [ ] Out-of-order DATA.
-   [ ] Multiple lost packets in one window.
-   [ ] Reordering beyond the receive window.
-   [ ] SACK recovery.
-   [ ] Fast retransmit.
-   [ ] Timeout and exponential backoff.
-   [ ] Zero-window and PROBE recovery.
-   [ ] Sequence-number wraparound.
-   [ ] Retry exhaustion and link failure.

### Handshake and session tests

-   [ ] Normal JOIN/WELCOME/HELLO.
-   [ ] Lost JOIN.
-   [ ] Lost WELCOME.
-   [ ] Repeated JOIN.
-   [ ] Wrong cookie.
-   [ ] Expired pending entry.
-   [ ] Wrong source address.
-   [ ] Stale session packet.
-   [ ] Peer restart and re-join.
-   [ ] Peer-ID collision guard.

### Integration tests

-   [ ] Two peers exchange reliable chat messages.
-   [ ] Both peers send simultaneously.
-   [ ] Stream 0 and stream 1 progress independently.
-   [ ] Multiple peers communicate concurrently.
-   [ ] A peer can leave and rejoin.
-   [ ] A failed peer does not block healthy peers.
-   [ ] Large application data is split into datagrams no larger than
    1200 bytes by the application layer.

Use a deterministic test harness where possible. It should be able to
deliberately drop, delay, duplicate, reorder, and corrupt datagrams. Do
not rely only on testing over localhost, because localhost normally does
not reproduce realistic packet loss and reordering.

------------------------------------------------------------------------

## 4. Suggested implementation order at a glance

    Order Stage                      Main result
  ------- -------------------------- ----------------------------------
        0 Preserve baseline          Known-good ACK/DATA prototype
        1 48-byte header             Correct final wire format
        2 CRC32                      Corruption detection
        3 Types, flags, validation   Invalid packets rejected
        4 Identity and sessions      Peer/link state
        5 Handshake                  Established links
        6 Stream state               Independent sequence spaces
        7 Receive window             Ordered, duplicate-free delivery
        8 ACK and SACK               Receiver feedback
        9 Send queue/window          Multiple packets in flight
       10 RTT/RTO and retries        Timeout recovery
       11 Fast retransmit            Faster loss recovery
       12 Flow control               Receiver-window protection
       13 Cancellation/failure       Clean failure semantics
       14 Public API                 M2/M3/M4 integration
       15 Event loop/timers          Continuous operation
       16 Full test suite            Reliability verification

------------------------------------------------------------------------

## 5. Important implementation rules

1.  **One datagram, one protocol packet.** The protocol does not
    fragment or reassemble UDP datagrams. Applications split larger
    files into blocks/chunks.
2.  **Never send a C++ struct directly.** Serialize every field
    explicitly in big-endian order.
3.  **Validate before state changes.** Malformed packets must not
    allocate peer/channel state or trigger responses.
4.  **Keep per-peer and per-stream state separate.** A sequence number
    on one stream or link must not affect another.
5.  **ACKs are unreliable control packets.** They are not themselves
    acknowledged or retransmitted. Lost ACKs are recovered by
    retransmission of the original reliable packet.
6.  **Never deliver duplicates.** A retransmitted packet may be received
    many times, but the application must receive it once.
7.  **Never skip a reliable sequence number.** A missing packet blocks
    ordered delivery on that stream until recovered or the link fails.
8.  **Bound all queues and pending state.** Use the specification's
    limits; do not allow unbounded memory growth.
9.  **Do not block the receive/event loop.** The transport must continue
    processing ACKs and retransmissions while the application is idle.
10. **Keep CRC and security separate.** CRC detects accidental
    corruption; it does not authenticate a peer or encrypt data.
11. **Use the specification's test vectors.** They are the
    interoperability check for the wire format.
12. **Do not implement M2/M3/M4 payload semantics inside M1.** M1
    transports typed payload bytes and owns only the transport-level
    rules.

------------------------------------------------------------------------

## 6. Decisions and coordination still required

Before calling the protocol frozen, obtain the sign-offs identified in
`protocol.md`, section 13:

-   **M2:** JOIN/WELCOME/HELLO payload details, heartbeat behavior and
    counter, JOIN retry schedule, and re-handshake behavior after link
    failure.
-   **M3:** Stream choices and page sizes for MANIFEST_PAGE and
    HAVE_PAGE.
-   **M4:** Cancellation behavior and handling of a transfer interrupted
    by link failure.

The header-level payload limit remains 1152 bytes. Each message owner
must define its own payload layout and page limits within that bound.

------------------------------------------------------------------------

## 7. Definition of done

M1 reliable UDP is ready for integration when all of the following are
true:

-   [ ] The final 48-byte packet codec matches all published test
    vectors.
-   [ ] CRC32 is calculated and verified correctly.
-   [ ] All stateless and stateful validation rules are implemented.
-   [ ] Peer identity, sessions, and handshake work.
-   [ ] Each peer link has independent stream 0 and stream 1 state.
-   [ ] The receive window buffers out-of-order data and delivers
    exactly once, in order.
-   [ ] ACK/SACK processing correctly frees acknowledged packets.
-   [ ] The sender uses a bounded sliding window and queue.
-   [ ] RTT/RTO, retransmission, fast retransmit, and retry failure
    work.
-   [ ] Flow control and zero-window probing work.
-   [ ] Link failure and re-join work without stale packets being
    delivered.
-   [ ] The public transport API is stable and documented.
-   [ ] The event loop continues operating while the application is
    idle.
-   [ ] Loss, duplication, reordering, corruption, and multi-peer tests
    pass.
-   [ ] M2, M3, and M4 have signed off on their open specification
    decisions.

At that point, M2/M3/M4 should be able to use the transport API without
implementing ACKs, sequence numbers, retransmission, or packet ordering
themselves.
