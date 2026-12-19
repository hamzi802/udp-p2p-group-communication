# UDP P2P Group Communication

A decentralized **peer-to-peer group chat and distributed file-sharing system** written in **C++17 on Linux** directly on top of a custom **Reliable UDP (RUDP)** protocol. Every peer runs the exact same application with no central server, no central file storage, and no TCP fallback.

You can run each peer from the **terminal (`peer`)**, the **native Qt 6 desktop app (`peer_qt`)**, or the **browser workspace (`apps/peer/gui.py`)**.

---

## Team & Module Ownership

| Role | Member | Responsibility |
|---|---|---|
| **M1** | @Musab-Farooq | Shared interfaces (`libs/common/`), application-layer Reliable UDP protocol & socket transport (`libs/rudp/`) |
| **M2** | @hamzi802 | Peer discovery & membership (`libs/membership/`), ordered group chat (`libs/chat/`), CLI event loop (`apps/peer/`) & desktop/web GUIs |
| **M3** | @Byte-sized-Ali | SHA-256 integrity (`libs/hashing/`), atomic chunk/manifest disk store, replica placement & self-healing (`libs/filestore/`) |
| **M4** | @hamzayousuf717-ops | Chunk transfer protocol, multi-source parallel download scheduler, crash failover & E2E verification (`libs/filetransfer/`, `tests/`, CI) |

---

## How the System Works

Every node participates equally in a **full-mesh P2P overlay** over UDP:

```mermaid
flowchart TD
    PeerApp["PeerApp / GUI Frontend"] --> Membership["M2: Membership & Chat"]
    PeerApp --> FileStore["M3: FileStore & Replica Placement"]
    PeerApp --> FileTransfer["M4: FileTransfer & DownloadJob"]
    Membership --> Transport["M1: ReliableTransport (RUDP over POSIX UDP)"]
    FileStore --> Transport
    FileTransfer --> Transport
    FileStore <-->|"IChunkStore / IChunkFetcher"| FileTransfer
```

### Key Implemented Features

- **Custom Reliable UDP (`cn_rudp`)**
  - **48-byte big-endian header** (`MAGIC 0x5032` `"P2"`, `VERSION 1`, `CRC32C` checksum across every datagram, `MAX_DATAGRAM = 1200`, `MAX_PAYLOAD = 1152`).
  - **4-way stateless-cookie handshake** (`JOIN` → `WELCOME` → `HELLO` → `ACK`) with random 32-bit peer IDs and 64-bit session tags to block spoofing and stale replays.
  - **Dual-stream multiplexing** per peer link: **Stream 0** (control, membership, chat, file announcements) and **Stream 1** (manifests, chunk bitmaps, chunk blocks), eliminating head-of-line blocking between chat and bulk file transfers.
  - **Reliability & flow control:** Sliding window (`WINDOW_MAX = 32`), Selective Repeat SACK bitmasks, RFC 6298 RTT/RTO estimator (`200 ms`–`4000 ms`) with Karn's rule and exponential backoff, fast retransmit after 3 duplicate SACKs, zero-window probing, and retry exhaustion after `MAX_RETRIES = 8`.
- **Decentralized Membership & Ordered Group Chat**
  - New peers join any existing node (`--bootstrap`) and discover the rest of the mesh dynamically via `PEER_LIST_REQUEST` / `PEER_LIST_PAGE` gossip.
  - `1 s` heartbeats detect crashes within `5 s`; `/leave` broadcasts a clean exit.
  - Group chat fans out across active peers on Stream 0 with per-sender ordered, duplicate-free delivery.
- **Distributed File Storage (`>= 2` Replicas, No Single Full Copy)**
  - Any file type (`.pdf`, `.docx`, `.zip`, `.bin`, media, etc.) is split into `16 KiB` chunks and hashed per chunk and as a whole file with SHA-256.
  - Each chunk is deterministically replicated across **2 distinct confirmed peers** (`make_placement_plan`). Once `>= 3` peers exist, the original publisher prunes redundant chunks so **no single peer holds the entire file**.
  - Joining peers automatically sync catalogs and take over their storage share; surviving peers re-replicate missing copies if a node leaves or crashes.
- **Multi-Source Parallel Download & Crash Failover**
  - `/get` pulls chunks in parallel from confirmed holders (`maxPerSource = 2`, `maxTotal = 4`), verifies every chunk SHA-256 and the final reassembled file SHA-256, and seamlessly switches to alternate or local replicas if a source crashes or prunes a chunk mid-download.

---

## Prerequisites

- **OS:** Linux (POSIX UDP sockets `<sys/socket.h>`, `<arpa/inet.h>`, `<poll.h>`) — *(on Windows, run inside WSL2 with mirrored networking or a Linux VM)*.
- **Build tools:** C++17 compiler (`g++` or `clang++`), `cmake` 3.16+, Make or Ninja, and OpenSSL development headers (`libssl-dev` on Debian/Ubuntu).
- **Optional GUI dependencies:**
  - **Native Qt 6 GUI (`peer_qt`):** `qt6-base-dev` (Qt6 Widgets + Network).
  - **Browser Workspace GUI (`apps/peer/gui.py`):** Python 3.9+ and any modern web browser.

Install core dependencies on Ubuntu/Debian:

```bash
sudo apt update
sudo apt install -y build-essential cmake libssl-dev
# Optional for native Qt 6 GUI:
sudo apt install -y qt6-base-dev
```

---

## Build & Run Automated Tests

From the repository root:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure --no-tests=error
```

The test suite runs **23 CTest targets** covering RUDP codecs/CRCs, packet validation, handshake security, Selective Repeat windows/queues, RTT/RTO/flow control, simulated packet-loss/reordering fault injection, membership, ordered chat, hashing, `FileStore` replication/pruning, `DownloadJob` failover, CLI validation, and `p2p_e2e_tests` (a 4/5-peer real-UDP E2E scenario with mid-download crash recovery).

---

## Running in the Terminal (CLI Mode)

### CLI Options

```bash
./build/apps/peer/peer --port PORT [--data-dir PATH] [--bootstrap IPV4:PORT]
./build/apps/peer/peer [--help | --version]
```

| Flag | Description |
|---|---|
| `--port PORT` | Local UDP port to bind (`0` chooses an automatic free port). |
| `--data-dir PATH` | Directory for this peer's `chunks/`, `manifests/`, `holders/`, and `downloads/` (defaults to `./peer-data`). **Every running peer instance must use its own separate `--data-dir`.** |
| `--bootstrap IPV4:PORT` | IPv4 and UDP port of any already-running peer to join (omit on the very first peer). |

> **Important:** Running `./build/apps/peer/peer` with *no arguments* launches a minimal offline standalone demo. Always pass `--port ...` for real networking. Also, never share one `--data-dir` between two peer processes on the same machine.

### Example: Launch 4 Peers on One Machine

Open **4 separate terminals** from the repository root:

```bash
# Terminal 1 (first peer — no bootstrap needed)
./build/apps/peer/peer --port 8000 --data-dir /tmp/p2p/peer1

# Terminal 2
./build/apps/peer/peer --port 8001 --data-dir /tmp/p2p/peer2 --bootstrap 127.0.0.1:8000

# Terminal 3
./build/apps/peer/peer --port 8002 --data-dir /tmp/p2p/peer3 --bootstrap 127.0.0.1:8000

# Terminal 4 (can bootstrap off any live peer, e.g., Peer 2)
./build/apps/peer/peer --port 8003 --data-dir /tmp/p2p/peer4 --bootstrap 127.0.0.1:8001
```

### Interactive Terminal Commands

| Command | Action |
|---|---|
| `<any text>` | Broadcasts a chat message (up to `1152` bytes) reliably on **Stream 0** to all connected peers. |
| `/peers` | Shows all active connected peers and their `IPv4:PORT`. |
| `/share <file_path>` | Chunks, SHA-256 hashes, announces, and distributes any local file across peers. |
| `/files` *(or `/catalog`)* | Lists all known shared files with SHA-256 `file_id`, byte size, and confirmed chunk availability (`chunks=X/N`). |
| `/get <id_or_name>` | Downloads a shared file in parallel from confirmed holders and writes it to `<data-dir>/downloads/<filename>`. Accepts filename, full 64-char hex ID, or a 6+ character hex prefix. |
| `/help` | Prints available commands. |
| `/leave` | Cleanly notifies peers (`LEAVE`) and exits. *(Use `Ctrl+C` to simulate an abrupt crash.)* |

Example workflow across terminals:

```text
# In Terminal 1:
/peers
hello everyone!
/share /path/to/report.pdf

# In Terminal 3 (after [storage] messages settle):
/files
/get report.pdf
# Output saved to /tmp/p2p/peer3/downloads/report.pdf
```

### Storage Layout Inside `--data-dir`

```text
<data-dir>/
├── chunk_store/
│   ├── chunks/<file_id_hex>/<chunk_index>.chunk
│   ├── manifests/<file_id_hex>.manifest
│   └── holders/<file_id_hex>.holders
└── downloads/<downloaded_filename>
```

---

## Running with a GUI

Two graphical front ends wrap the exact same C++ `peer` binary (both handle separate ports and separate data folders automatically).

### Option 1: Native Qt 6 Desktop App (`peer_qt`)

Build with Qt 6 enabled and launch from a graphical desktop session:

```bash
cmake -S . -B build -DBUILD_PEER_QT=ON
cmake --build build --target peer_qt --parallel
./build/apps/peer/peer_qt
```

How to use it:
1. **First peer:** Leave **Join address** empty and click **Start peer**. Copy the generated address from **Your join address** (choose the **Wi-Fi / LAN** address for other computers, or **This computer only** for local testing).
2. **Additional peers:** Open `./build/apps/peer/peer_qt` on another laptop (or in another local window), paste that address into **Join address**, and click **Start peer**.
3. Use the **Chat** tab for messaging, **Files** → **Share file** / **Download selected** for file sharing, **Header Reference** to inspect the 48-byte RUDP header & packet sizes live, and **Quick Guide (`F1`)** for built-in help.
4. Open **Advanced settings** before starting if you want to pin a specific UDP port or `--data-dir`.

See [docs/peer-qt.md](docs/peer-qt.md) for Qt Creator setup and troubleshooting.

### Option 2: Browser Workspace (`apps/peer/gui.py`)

If you do not have Qt 6 installed, build the regular CLI target and launch the Python local web UI:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
python3 apps/peer/gui.py
```

- Opens `http://127.0.0.1:<port>` in your browser automatically (each launched `gui.py` gets its own workspace directory and UDP port).
- Useful optional flags: `--no-browser`, `--web-port <PORT>`, `--peer-bin <PATH>`, `--port <UDP_PORT>`, `--data-dir <PATH>`, `--bootstrap <IPV4:PORT>`.
- Click **Start peer** (or paste another peer's join address into **Join a group** first), then use the **Chat**, **Files**, and **Activity** views.

See [docs/peer-workspace.md](docs/peer-workspace.md) for full browser workspace details and SSH port-forwarding instructions.

---

## Running Across Multiple Computers on the Same LAN / Wi-Fi

1. `ReliableTransport::bind()` binds `0.0.0.0` by default, so `peer` listens on all interfaces.
2. Allow your chosen UDP port through the firewall on each machine (e.g., on Ubuntu with UFW: `sudo ufw allow 8000/udp`).
3. Always use **LAN IPv4 addresses** (not `127.0.0.1`) in `--bootstrap`:
   ```bash
   # Laptop A (LAN IP 192.168.1.10):
   ./build/apps/peer/peer --port 8000 --data-dir ~/p2p-data

   # Laptop B (LAN IP 192.168.1.11):
   ./build/apps/peer/peer --port 8000 --data-dir ~/p2p-data --bootstrap 192.168.1.10:8000
   ```
   *(If mixing CLI and GUI across laptops, copy the Wi-Fi join address from `peer_qt` / `gui.py`.)*

---

## Verifying Reliable UDP & Generating Demo Files

- **Generate reproducible `>= 2 MiB` test files (2 MiB to 8 MiB with SHA-256 checksums):**
  ```bash
  ./scripts/make_fixtures.sh fixtures
  ```
- **Run only the M1 RUDP protocol & fault-injection tests:**
  ```bash
  ctest --test-dir build -R "rudp_" --output-on-failure -V
  ```
- **Run the standalone M1 transport demo without M2/M3/M4:**
  ```bash
  ./build/apps/rudp_demo/rudp_demo --self-test
  ```
- **Stress-test RUDP over real Linux kernel packet loss & reordering (`tc netem`):**
  ```bash
  # Inject 15% packet loss, 10% reordering, 5% duplication, 30ms delay on loopback:
  sudo tc qdisc add dev lo root netem delay 30ms 15ms loss 15% reorder 10% duplicate 5%

  # Run chat and /share + /get across peers, then verify downloaded SHA-256 checksums.
  # Remove the fault-injection rule immediately when done:
  sudo tc qdisc del dev lo root
  ```

---

## Repository Structure & Documentation

| Path | Purpose |
|---|---|
| [apps/peer/](apps/peer/) | Integrated CLI peer (`main.cpp`, `peer_app.*`), Qt 6 desktop app (`peer_qt.cpp`), and browser workspace (`gui.py`, `web/`) |
| [apps/rudp_demo/](apps/rudp_demo/) | Standalone M1 Reliable UDP demo & `--self-test` |
| [apps/chunk_tool/](apps/chunk_tool/) | Standalone M3 chunking/hashing tool |
| [apps/download_demo/](apps/download_demo/) | Standalone M4 scheduler/download failover demo |
| [libs/common/](libs/common/) | Shared types & abstract interfaces (`ITransport`, `IStoragePeerDirectory`, `IChunkStore`, `IChunkFetcher`) |
| [libs/rudp/](libs/rudp/) | M1 POSIX UDP wrapper, packet codec, CRC32C, cookie handshake, SACK/RTO, and `ReliableTransport` |
| [libs/membership/](libs/membership/) & [libs/chat/](libs/chat/) | M2 peer directory, heartbeat expiry, and ordered chat |
| [libs/hashing/](libs/hashing/) & [libs/filestore/](libs/filestore/) | M3 SHA-256, `ChunkStore`, placement plan, and `FileStore` coordinator |
| [libs/filetransfer/](libs/filetransfer/) | M4 `FileTransfer`, `BlockAssembler`, `ChunkScheduler`, `OutputWriter`, and `DownloadJob` |
| [tests/integration/](tests/integration/) | Full-stack real-UDP multi-peer integration test (`p2p_e2e_tests.cpp`) |
| [docs/](docs/) | [Protocol Spec](docs/protocol.md), [Architecture](docs/architecture.md), [Qt GUI Guide](docs/peer-qt.md), [Browser GUI Guide](docs/peer-workspace.md), [Storage Format](docs/storage-format.md), and module reports in `docs/reports/` |
