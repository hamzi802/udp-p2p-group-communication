# Detailed use case descriptions

The local participant is the primary actor. Other peer processes and the local filesystem support relevant operations. CLI commands below show the reference interaction. The optional Qt and browser front ends expose the same core actions. Requirement IDs refer to the [Software Requirements Specification](requirements.md).

| ID | Use case | Requirements |
| --- | --- | --- |
| UC-01 | [Start a peer](#uc-01-start-a-peer) | FR-01, FR-12 |
| UC-02 | [Join an existing group](#uc-02-join-an-existing-group) | FR-02, FR-03, FR-06 |
| UC-03 | [View active peers](#uc-03-view-active-peers) | FR-03 |
| UC-04 | [Exchange group chat](#uc-04-exchange-group-chat) | FR-04, QR-01, QR-02 |
| UC-05 | [Share a file](#uc-05-share-a-file) | FR-05, FR-06, FR-07, QR-04 |
| UC-06 | [Browse the file catalog](#uc-06-browse-the-file-catalog) | FR-06 |
| UC-07 | [Retrieve a file](#uc-07-retrieve-a-file) | FR-08, FR-09, FR-10 |
| UC-08 | [Leave the group](#uc-08-leave-the-group) | FR-03, FR-09, FR-11 |

### UC-01 Start a peer

**Trigger and preconditions.** The participant wants to start a group or prepare a local peer. The application is available and the peer can use a writable local data directory.

1. The participant starts the CLI with `--port` and, optionally, `--data-dir`. To start the first peer, the participant leaves the bootstrap address blank.
2. The application prepares the data directory, binds its UDP socket, and starts the event loop.
3. The application reports its listening port. The participant can supply its reachable IPv4 address and port to others.

**Alternatives.** Port zero requests an available port. Invalid options, a failed bind, or a data directory error prevent the peer from starting.

**Outcome.** The peer is listening. Group membership grows as other participants connect.

### UC-02 Join an existing group

**Trigger and preconditions.** The participant has the reachable IPv4 address and UDP port of a running peer.

1. The participant starts the local peer with `--bootstrap IPv4:PORT` or enters the address in the GUI.
2. The local peer sends JOIN. The remote peer returns WELCOME, the joiner echoes the cookie in HELLO, and the remote transport acknowledges it.
3. The peers exchange peer endpoints. The joiner attempts links to newly discovered addresses, and connected peers synchronize catalog metadata.

**Alternatives.** The peer retries an unanswered JOIN within its retry budget. An unreachable address leaves the local peer running without an established link to that endpoint.

**Outcome.** Established neighbors appear under `/peers`. The new peer can exchange chat and file metadata directly with them.

### UC-03 View active peers

**Trigger and preconditions.** The peer is running. The participant wants to see established neighbors.

1. The participant runs `/peers` or checks the GUI’s online peers list.
2. The peer reads the active directory and displays each remote peer’s ID and endpoint.

**Alternatives.** The list is empty when no remote links are active. Graceful departure, heartbeat expiry, or transport failure removes an affected peer from later results.

**Outcome.** The participant sees the current local view of membership.

### UC-04 Exchange group chat

**Trigger and preconditions.** The peer is running and has at least one active remote peer. The participant has nonempty text within the 1,152-byte limit.

1. The participant submits the text through the terminal or chat interface.
2. The local peer queues a reliable CHAT for each active remote peer.
3. Each receiving peer displays the sender ID and message. The transport handles acknowledgments, retransmissions, and duplicate packets for each link.

**Alternatives.** The CLI reports when there are no active peers. An oversized line is discarded with an error. A queue refusal is reported for the affected recipient.

**Outcome.** Connected recipients on usable links see the message once, in order within the sending peer’s reliable chat stream.

### UC-05 Share a file

**Trigger and preconditions.** The local peer is running. The participant selects a readable local file.

1. The participant runs `/share <file_path>` or selects a file through the GUI.
2. The peer calculates the file ID and chunk hashes, stores the manifest and source chunks, and reports the shared file.
3. Connected peers receive announcement, manifest, and availability information.
4. Selected holders fetch their assigned chunks where needed, verify and store them, and announce their availability.

**Alternatives.** An empty path, unreadable file, or local storage error produces a share error. With fewer eligible peers, the system can confirm only the replicas those peers can hold.

**Outcome.** The file becomes visible as catalog metadata propagates. Availability increases as replicas are confirmed. The original file remains at its source path.

### UC-06 Browse the file catalog

**Trigger and preconditions.** The local peer is running and the participant wants to identify a shared file.

1. The participant runs `/files` or opens the GUI’s Files tab.
2. The peer shows catalog entries and the number of chunks with a confirmed holder out of the total. The CLI also shows file IDs and sizes.
3. The participant uses a name or identifier to choose a file to retrieve.

**Alternatives.** An empty catalog indicates that no entries are known yet. A partially available file may become retrievable once storage or catalog synchronization progresses.

**Outcome.** The participant has a current view of locally known files and chunk availability.

### UC-07 Retrieve a file

**Trigger and preconditions.** The local peer is running. The file is in its catalog and the data directory is writable.

1. The participant runs `/get <id_or_name>` or selects the file in the GUI.
2. The peer resolves the catalog entry and creates a download job using the manifest and confirmed holders.
3. The job schedules chunks, assembles returned blocks, verifies chunk hashes, and writes verified bytes at the correct offsets.
4. After every chunk is complete, the job verifies the whole-file SHA-256 and reports the saved path in the peer’s `downloads/` directory.

**Alternatives.** An unknown or ambiguous query is rejected. On a source error or departure, the job tries another usable holder for unfinished work. When no usable copy remains, an output write fails, or the final hash fails, the job reports failure and removes its partial or invalid output.

**Outcome.** A successful download produces a file matching the manifest’s file ID. Failed or cancelled jobs provide an error instead of a successful path.

### UC-08 Leave the group

**Trigger and preconditions.** The local peer is running and the participant chooses to disconnect.

1. The participant runs `/leave` or selects Leave in the GUI.
2. The application cancels running downloads and sends reliable LEAVE to active peers.
3. It briefly processes transport traffic before exiting. Surviving peers remove the departing peer and can update holder availability.

**Alternatives.** If the process terminates abruptly, surviving peers can detect its absence through heartbeat expiry or transport failure. A surviving download can continue when another usable holder has the remaining chunks.

**Outcome.** The local process stops. Established links between surviving peers can continue to carry chat and file transfers.

See the [use-case and activity diagrams](scenarios.md), [sequence diagrams](sequences.md), and [state machines](states.md).
