# UDP P2P Group Communication

Decentralized group chat and distributed file sharing in **C++17 on Linux**, using UDP with reliability implemented by the team. Every peer runs the same application; no central application server or storage is required.

The integrated peer app supports live peer discovery, group chat, file sharing, and downloads. Run it from the terminal or launch the browser workspace.

## Team

| Role | Member | Owns |
|---|---|---|
| M1 | @Musab-Farooq | common interfaces, reliable UDP, protocol |
| M2 | @hamzi802 | membership, chat, main application and coordination |
| M3 | @Byte-sized-Ali | hashing, file chunks, metadata and replica placement |
| M4 | @hamzayousuf717-ops | transfer scheduler, failover, build/CI and integration evidence |

## Build and run

Requires Linux, a C++17 compiler, OpenSSL development headers, CMake 3.16+ and a build tool such as Make or Ninja. GitHub CI uses the CMake/CTest supplied by its runner.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/apps/peer/peer --help
```

If your installed CTest supports it, add `--no-tests=error` so an empty test suite fails. CI enables this.

### Run the native Qt GUI

With Qt 6 installed, run these commands from the repository root. Repeat the last command whenever you want to reopen an already-built app.

```bash
cmake -S . -B build -DBUILD_PEER_QT=ON
cmake --build build --target peer_qt --parallel
./build/apps/peer/peer_qt
```

In the app, click **Quick Guide** or press **F1** to see how to host, join, chat, and share files. To connect two laptops on the same Wi-Fi, click **Start peer** on the first laptop and copy its join address into the second laptop’s **Join address** field. Click **Start peer** on the second laptop to join. The app picks a UDP port and data folder for each peer automatically. See the [Qt desktop guide](docs/peer-qt.md) for dependencies, Qt Creator setup, and troubleshooting.

### Browser workspace

Build the peer executable as above, then launch the workspace with Python 3 and a web browser.

```bash
python3 apps/peer/gui.py
```

If a browser does not open automatically, copy the printed `http://127.0.0.1:…` URL into your browser. Click **Start peer** on the first computer. The GUI picks an available UDP port and creates a separate data directory for that workspace. Copy the join address shown in the first tab, paste it into **Join a group** in the second workspace, and click **Start peer** there. Use **Advanced settings** in the GUI if you want to choose a port or folder yourself.

Use **Chat** to send messages. In **Files**, choose **Share file** or click **Download** beside a catalog entry. Downloads go into `downloads/` inside that peer's data directory. **Activity** shows transfer results and backend messages. **Leave** shuts down the local peer and keeps the workspace available.

For peers on the same Wi-Fi, pick the address marked with the first computer's Wi-Fi interface. For two tabs on one computer, pick **This computer only**. See the [Peer Workspace guide](docs/peer-workspace.md) for troubleshooting and how the interface talks to the C++ peer.

## Networking: what to use

For this Linux C++17 project, use the operating system's **POSIX UDP socket API**. There is no extra networking package to install. M1 wraps the socket calls in `libs/rudp/`; the other modules use that wrapper when the team integrates them. UDP can lose, duplicate or reorder messages, so M1's reliability code handles ACKs, retries and ordering. See the Linux [UDP](https://man7.org/linux/man-pages/man7/udp.7.html) and [socket](https://man7.org/linux/man-pages/man2/socket.2.html) manual pages.

| Header | What it is for | When to use it |
|---|---|---|
| `<sys/socket.h>` | `socket(AF_INET, SOCK_DGRAM, 0)`, `bind`, `sendto`, `recvfrom` | M1's UDP sender/receiver |
| `<netinet/in.h>` | `sockaddr_in` and port conversion with `htons`/`ntohs` | M1's IPv4 address and port |
| `<arpa/inet.h>` | `inet_pton`/`inet_ntop` for text IP addresses | M1 when converting IP text |
| `<unistd.h>` | `close` to release a socket | M1 after using a socket |
| `<poll.h>` | `poll` with a timeout to check when a socket has data | Later, when the event loop is connected |

These are system headers, not GitHub libraries. On Linux with a working C++ compiler, CMake does not need an extra networking `find_package` or library link for this socket API. Start M1's standalone demo on one computer with `127.0.0.1` and two different ports such as `5001` and `5002`; move to LAN IP addresses during integration.

The integrated peer app uses M1's transport for M2 membership and chat, M3 chunk storage, and M4 transfers. See [integration issue #52](https://github.com/hamzi802/udp-p2p-group-communication/issues/52) for the integration scope.

## Where to work

| Path | Purpose |
|---|---|
| apps/peer/ | CLI, event loop and connecting the services (M2) |
| apps/rudp_demo/ | Independent transport demonstration (M1) |
| apps/chunk_tool/ | Local chunk/hash demonstration (M3) |
| apps/download_demo/ | Fake-based scheduler then real download demonstration (M4) |
| libs/common/ | Header-only shared types and interfaces (M1 + agreement) |
| libs/rudp/ | Socket, codec and reliable transport (M1) |
| libs/membership/, libs/chat/ | Group membership and chat (M2) |
| libs/hashing/, libs/filestore/ | Integrity, storage, manifests and placement (M3) |
| libs/filetransfer/ | Chunk requests, downloads and failover (M4) |
| tests/support/, tests/integration/ | Shared fakes and system scenarios (M4 coordinates) |
| docs/, scripts/ | Design, module reports, planning and reproducible checks |

Every compiled library has public `include/<module>/`, `src/`, `tests/` and a CMake target. Keep generated `build/` and all local runtime data out of Git.

## Start here

1. Open the [six-task project plan](docs/project-plan.md) and find your one module issue.
2. Build your own module and standalone demo. Use fake peers or fake messages; you do not need another member's code yet.
3. After all four demos work, connect them in the integration issue.
4. Follow [contribution and review steps](CONTRIBUTING.md).

See [protocol draft](docs/protocol.md), [storage draft](docs/storage-format.md), [test/demo plan](docs/testing.md) and [setup status](docs/setup-status.md).

The three active milestone dates are proposed internal targets, not confirmed instructor deadlines. The earlier 44 detailed planning issues are closed and kept only as technical reference.

## Working on a GitHub issue

Issues live on GitHub; `git clone` and `git fetch` download code and branches, not the issue descriptions. Open the [six active issues](https://github.com/hamzi802/udp-p2p-group-communication/issues), choose the one assigned to you, and read its first step. Use its real issue number in your branch and pull request.

**First time on your computer:** clone the repository and enter its folder.

```bash
git clone https://github.com/hamzi802/udp-p2p-group-communication.git
cd udp-p2p-group-communication
```

**Before each new issue:** get the latest code and make a separate branch. For example, M2 starts issue #48:

```bash
git switch main
git pull --ff-only origin main
git switch -c feature/48-peer-chat
```

Work on the files named in the issue. Build and test using the commands above, then commit and publish your branch:

```bash
git status
git add path/to/changed-file
git commit -m "Add peer list and chat demo (#48)"
git push -u origin feature/48-peer-chat
```

On GitHub, open a pull request from your branch into `main`. Describe what you changed, include your demo/test results and write `Closes #48` (or your own issue number) in the PR description. Request the reviewers listed in [CONTRIBUTING.md](CONTRIBUTING.md), respond to feedback, and merge after human approval and passing checks. Comment on your issue if you are blocked.

**Already cloned?** From the repository folder, run `git fetch origin` to download new remote branches and commits without changing your working files. Run `git pull --ff-only origin main` while on `main` to update that branch before starting the next issue. Avoid committing directly to `main`.
