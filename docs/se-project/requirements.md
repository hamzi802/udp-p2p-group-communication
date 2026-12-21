# Software Requirements Specification

**Project** — UDP P2P Group Communication

**Course** — EC360 Software Engineering

## Purpose and scope

The application lets participants on a reachable IPv4 local network discover peers, exchange group messages, and distribute and retrieve files. Every participant runs the same peer executable. A participant may join through any reachable peer. Established peers communicate directly and can continue after the initial bootstrap peer leaves.

The command-line peer is the core application. The Qt desktop app and browser workspace are optional local interfaces to it. Public Internet deployment, NAT traversal, multicast discovery, user accounts, private messaging, encryption, and peer authentication are outside this specification.

## Users and environment

| Actor or system | Role |
| --- | --- |
| Local participant | Starts or joins a peer, exchanges messages, publishes and retrieves files, and leaves the group |
| Remote peer process | Participates in discovery, chat delivery, catalog exchange, and chunk transfer |
| Local filesystem | Supplies readable source files and writable storage for managed chunks and retrieved output |
| IPv4 LAN | Carries direct peer UDP traffic. Advertised peer ports must be reachable. |

The reference environment is Linux with a C++17 build, CMake, and OpenSSL development libraries. Each running peer requires its own writable data directory. Multiple peers on one computer also need distinct UDP ports. Other LAN computers use reachable LAN addresses. A peer running alone can start the group and wait for participants.

## Functional requirements

| ID | The system shall | Observable acceptance check |
| --- | --- | --- |
| FR-01 | Start a peer on a valid local UDP port with a writable data directory. Support an OS-assigned port when the CLI port is zero. | Start with valid options and observe the bound port. An occupied port or unavailable directory produces a startup error. |
| FR-02 | Join using the IPv4 address and UDP port of any reachable peer. Establish links using the protocol handshake and discover additional endpoints through peer-list exchange. | Join a peer through a running participant. Wait for discovery, then use the peer lists to confirm direct membership. |
| FR-03 | Show active peers with their peer IDs and endpoints. Refresh liveness with heartbeats and remove peers on graceful departure, timeout, or link failure. | Check that the connected peer appears in the list and disappears after a departure or expiry. An older heartbeat does not refresh liveness. |
| FR-04 | Send each accepted group message to the active remote peers on reliable stream 0. Display the sender ID and text at each receiving peer. | Two receivers display the submitted text with the correct sender. A retransmission of the same reliable packet does not repeat the displayed message. |
| FR-05 | Share a readable file by computing its SHA-256 file ID, creating a manifest and per-chunk hashes, and publishing the file announcement and metadata to connected peers. | Share a file and confirm that a remote catalog shows the corresponding file ID and size after synchronization. |
| FR-06 | Maintain catalog entries and per-chunk availability reported by confirmed holders. Provide discovery and catalog synchronization to newly connected peers. | Join after a file was shared and inspect its catalog entry and chunk availability. |
| FR-07 | Plan up to two distinct holders per chunk subject to the number of eligible peers. Count chunks as locally held only after verification and storage. | Compare planned placement with the confirmed holder records after replication settles. A missing or invalid chunk does not count as a confirmed copy. |
| FR-08 | Retrieve a catalog entry by exact filename, full file ID, or unambiguous hex prefix of at least six characters. Use confirmed holders and permit concurrent chunk requests. | Retrieve a known file and verify the selected file ID and saved output. Reject an unknown or ambiguous query with an explanation. |
| FR-09 | Reassign unfinished work when a request fails and another usable holder is available. Preserve already verified progress. Report failure when the required data cannot be recovered. | During a retrieval, remove an active source in a scenario with a surviving holder. Repeat with all usable copies of a required chunk unavailable. |
| FR-10 | Verify every retrieved chunk against its manifest and verify the completed file against its file ID before reporting success. Remove partial output on terminal download failure. | Compare the retrieved SHA-256 with the original. Invalid chunk data or a final hash mismatch does not produce a successful output. |
| FR-11 | Send a graceful departure to active peers, cancel local running download jobs, and stop the local peer process. | Run `/leave` and confirm that the process exits while the surviving peers can still communicate. |
| FR-12 | Provide optional Qt and browser front ends for starting or joining, viewing peers, chatting, sharing, retrieving, and leaving through the same core executable. | Perform the same peer and file operations from an available GUI and confirm that a CLI peer interoperates with it. |

## Interfaces and data

- **CLI** — `--port`, `--data-dir`, and optional `--bootstrap` configure a networked peer. Commands include `/peers`, `/share`, `/files`, `/get`, and `/leave`. A nonempty text line is group chat.
- **Network** — The protocol uses a 48-byte version 1 header and limits the complete application datagram to 1,200 bytes. Application payloads fit within 1,152 bytes. Stream 0 carries control and chat. Stream 1 carries bulk file traffic and selected storage metadata.
- **Storage** — A file manifest contains a whole-file SHA-256 ID, file size, and per-chunk digest information. Standard chunks are 16 KiB and the final chunk may be shorter. A peer stores managed replicas and metadata in its chunk store, with retrieved files under `downloads/` in its own data directory.
- **Optional GUIs** — Qt and the locally served browser workspace provide access to the CLI peer. Their local interfaces are separate from the peer-to-peer UDP endpoint.

The wire format and message rules are defined in the [protocol specification](../protocol.md). Storage concepts are described in the [storage notes](../storage-format.md).

## Quality and operational requirements

| ID | Requirement | Verification |
| --- | --- | --- |
| QR-01 | Reliable messages arrive in order and without duplicate application delivery within an established link, direction, and stream for as long as that link remains usable. Ordering across senders or streams is unspecified. | Run the transport reliability and integration tests. |
| QR-02 | Control and file streams have independent sequence state. A missing file packet shall not stop the control stream from advancing. | Exercise a file-stream loss while sending control or chat messages on an established link. |
| QR-03 | The peer schedules heartbeats every second and uses a five-second silence threshold. The event loop determines when the threshold is observed. | Stop a remote peer abruptly and observe that the active directory eventually removes it. |
| QR-04 | The peer shall keep original source files separate from replica maintenance and downloaded output. | Inspect the original file and the per-peer storage paths after sharing and replica updates. |
| QR-05 | The transport shall reject malformed datagrams and stale sessions. Chunk and whole-file verification shall detect file corruption. | Run packet validation and file transfer checks, including corrupt input and invalid sessions. |

The one-host timing measurements in the project report are observations. This specification does not impose a Wi-Fi latency or throughput target. The LAN is assumed to be controlled because checksum and hash validation provide integrity checks and the protocol does not authenticate users.

## Course acceptance scenario

For the physical-LAN demonstration, start four peers on four computers. Have each participant share two files of at least 2 MiB, verify the eight-file catalog and holder distribution, and demonstrate group chat. Let one peer depart and join a fifth peer through a survivor. During a download that uses at least two sources, make one source unavailable while work is pending, then verify the reconstructed file against the original. Run or record this scenario separately from loopback tests.

See the [detailed use cases](use-cases.md), [diagram index](README.md), and [integration test notes](../../tests/integration/README.md).
