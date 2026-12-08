# M2: Membership and Chat

**Owner: Hamza (@hamzi802)**

> Historical scaffold notes. See the [current M2 implementation report](reports/membership-chat.md) for the live membership and chat functions, payload formats, and verification commands.

---

## What this module does

M2 is the "who is here" layer. It keeps a list of all active peers, helps a new peer join the group, and lets any peer send a chat message to every other peer. M2 also owns the `PeerApp` — the main entry point that wires all the other modules together.

You can think of M2 as the reception desk: it knows who is in the building and lets people talk to each other.

---

## Files you own

| File / dir | What it holds |
|---|---|
| `libs/membership/` | Peer list: add, remove, update, display peers |
| `libs/chat/` | Send/receive a chat message to/from the peer group |
| `apps/peer/` | `PeerApp` — the CLI binary and event loop that ties everything together |

---

## The layers, top to bottom

Every computer in the project runs the **same** peer app. There is no central server. Here is how the layers stack inside one process:

```
┌─────────────────────────────────────────────┐
│  PeerApp (M2)                              │
│  CLI input, event loop, wires modules       │
├─────────────────────────────────────────────┤
│  Membership (M2)  +  ChatService (M2)       │
│  Peer list, JOIN/HELLO, chat to group      │
├─────────────────────────────────────────────┤
│  FileStore (M3)   +  FileTransfer (M4)     │
│  Chunk storage, chunk fetching, failover    │
├─────────────────────────────────────────────┤
│  ReliableTransport (M1)                    │
│  Sends/receives UDP packets, ACKs, retries  │
├─────────────────────────────────────────────┤
│  UdpSocket + PacketCodec (M1)              │
│  Raw UDP socket, packet encode/decode       │
└─────────────────────────────────────────────┘
```

**Key rule:** M2 never talks to the UDP socket directly. It sends a message through `ITransport` (M1's interface). M1 handles all the hard work: sequencing, ACKs, retries, duplicate rejection. M2 just says "send this to peer 20 on port 8080" and M1 makes sure it actually gets there, in order.

M2 also uses `IPeerDirectory` to ask "who is in the group right now?" before sending chat. This is the link to M3 and M4: they both read the same peer list to know where to send or fetch chunks.

---

## How M2 links to the other parts

### M2 → M1 (Transport)

- M2 calls M1's `ITransport` to send JOIN, HELLO, CHAT, HEARTBEAT, LEAVE, etc.
- M1 returns ACKs. If M1 fails, M2 knows the message didn't arrive and can retry.
- M2 does **not** implement reliable delivery itself — that is M1's job.

### M2 → M3 (FileStore) and M2 → M4 (FileTransfer)

- M3 and M4 both use M2's peer list (`IPeerDirectory`) to find out who is online.
- When M3 announces "I hold chunk 7", it updates M2's peer list so M4 knows where to fetch from.
- M4 asks M3's peer list which peers are holding which chunks, then fetches from them through M1.
- M2's `PeerApp` is where all four modules are created and connected together.

### M3/M4 → M2 (indirect)

- M3 and M4 call into M2's peer directory to discover peers.
- They do **not** call M2's chat code directly.
- M2's heartbeat (I19) is the signal that a peer is still alive. If M2 stops receiving heartbeats from a peer, it removes that peer from the list, and M3/M4 stop considering it a valid source.

---

## How four computers start the app

Today's stub does not do this yet — it just hardcodes four fake peers and prints them. The real flow, once M1–M4 are integrated (task #52), works like starting a group chat: the first person creates the group, everyone else is invited in.

1. **Same build on all four computers.** No computer is a "server". All four run the identical `peer` binary, all on the same LAN.
2. **Computer 1 starts first.** It is the seed — the one existing peer newcomers can find. It is told its port (5001) and its own data folder.
3. **Computer 2 starts.** It sends its JOIN to Computer 1 (Story 1 below). Computer 1 welcomes it with the peer list. Both now know each other.
4. **Computers 3 and 4 start.** Each one JOINs to whoever is already in, receives the updated list, and says HELLO to everyone.
5. **A few seconds later, every computer's peer list holds all four.** From that moment, group chat and file sharing work.

The exact command-line flags (for example `./peer --id 1 --port 5001 --data data1/`) are not frozen yet — the team will agree on them during integration. What is fixed: distinct ports, distinct data folders, one seed peer, and no central server.

---

## The scenarios, told as stories

Think of the peer group as a group of four friends in a chat app. There is no admin and no server — each friend keeps their own updated contact list and they all gossip with each other until every list matches.

### Story 1 — A new friend joins

Zain wants into the group, but nobody has his number. So he texts one friend, A: "I'm here!" (that is the **JOIN** packet). A replies: "Welcome! Here is everyone's number" (**WELCOME**) — and bounces back Zain's one-time code (the **nonce**) so nobody can fake being Zain. Zain then says hi to everyone on the list (**HELLO**). The group now knows Zain.

- If Zain's first text got lost on the way, he just texts again. A never adds him twice, because of the nonce.
- If Zain's JOIN arrives while the group is busy, A still answers: here is my current list, deal with it.

### Story 2 — Someone sends a message

A types "hello". The app mails a copy to B, C and D — every friend gets their own envelope (**CHAT** packet). Each friend's app waits for delivery proof (**ACK**) for its own copy, independently.

- If C's envelope gets lost, the app re-mails **only C** a new envelope. B and D are not bothered.
- C reads each message number only once. If the same number arrives again, C quietly throws it away and does **not** display the message twice.
- Order is kept **per sender**: A's "hi" then "there" always lands in that order at every friend. But B's messages may slip in between A's — that is normal and fine.

### Story 3 — A friend leaves politely

D types `/leave`. D's app says "bye" to everyone (**LEAVE**) and then goes quiet. Everyone removes D from their contact list right away, so nobody keeps texting a ghost. D's heartbeats stop, and the others confirm D is gone within one heartbeat interval.

### Story 4 — A friend's phone just dies

C's app crashes without saying bye. No LEAVE ever arrives. Meanwhile the others keep checking on C every few seconds: "you still there?" (**HEARTBEAT**). After a few unanswered checks, they conclude C is gone, remove C from their lists, and stop offering C any chunk of any file.

- This is why heartbeats exist: without them, a dead peer would sit on every list forever and each chat send would sit and time out.
- If C held file chunks, the other peers still have the backup copies, so downloads can fail over to the survivor (that is M4's job, but M2's heartbeat is what tells the group C is gone).

### Story 5 — A message is lost and re-sent

A's "hello" — message number **42** — vanishes on the wire. A's app does not know it vanished, so a timer runs out and A re-sends number 42.

- B's first copy is also late, so B gets two copies of number 42.
- B displays the message on the **first** copy and silently tosses the second. No double text, ever.
- B still replies "got 42" (**ACK**) for every copy, so A's timer stops and the re-sending ends.
- This is the project rule "repeated packets must be safe": the whole system may resend anything, and nothing breaks.

### Story 6 — Two new friends join at the same time

Zain and Sam both text A at the same moment. A welcomes both, but maybe Zain's welcome list does not yet include Sam (or vice versa). No problem: Zain and Sam each say hi to everyone on their list, the extra "hi"s just get ignored by number, and within a few rounds everyone's list matches.

- No locks, no coordinator, no admin. The groups simply keep gossiping until they agree.

**The golden thread:** there is no server — each computer keeps its own contact list, and the lists are repaired by gossip (WELCOME, HELLO, HEARTBEAT) until they all match.

---

## Public API (what other code calls)

### `cn::membership`

| Function | What it does |
|---|---|
| `add_peer(peers, peer)` | Adds a peer to the list. Returns `false` if the ID already exists. |
| `removepeer_by_id(peers, id)` | Removes a peer by ID. Returns `false` if not found. |
| `update_peer(peers, id, new_ip, new_port)` | Updates a peer's IP and port (e.g. after a move). |
| `display_peer(peers)` | Prints the peer table to the console. |
| `checkduplicate(peers, id)` | Returns `true` if a peer with this ID is already in the list. |

### `cn::chat`

| Function | What it does |
|---|---|
| `send_chat(peers, my_id, message)` | Sends the message to every peer in the list except `my_id`. In the current stub it prints the destination; in the real version it calls M1's `ITransport`. |
| `receive_chat(peer, sender_id, message)` | Handles an incoming chat message. In the current stub it prints it; in the real version it deduplicates by sequence number before displaying. |

---

## Test commands

```bash
# Build everything
cmake -S . -B build -G Ninja
ninja -C build

# Run the peer app (current stub: adds 4 fake peers, accepts /peers or a chat line)
./build/apps/peer/peer

# Run CTest (membership and chat test suites, when they are registered)
ctest --test-dir build -R "membership|chat" -v
```

When writing tests, cover at minimum:
- `add_peer` rejects a duplicate ID.
- `removepeer_by_id` returns `false` for a missing ID.
- `update_peer` changes the IP and port of an existing peer.
- `send_chat` does not send to yourself.
- `receive_chat` does not display a duplicate sequence number twice.

---

## Limitations of the current stub

The code in `libs/membership/`, `libs/chat/`, and `apps/peer/` is a **scaffold**, not the finished implementation. What is missing:

- No real UDP: `send_chat` just prints to the console. It does not call M1's transport yet.
- No network join: the peer list is hardcoded in `apps/peer/main.cpp`. The JOIN/WELCOME/HELLO flow is not implemented.
- No heartbeat: there is no timer that removes silent peers.
- No sequence tracking: duplicate chat messages are not yet deduplicated by sequence number.
- No `IPeerDirectory` interface: M2 currently uses a raw `std::vector<peer_list>`. The interface (in `libs/common/`) is the agreed contract for M3 and M4 to read from.

---

## How to explain this in the instructor defense

> M2 is the membership and chat layer. It keeps a live list of all peers in the group. When a new peer starts, it sends a JOIN to an existing peer; that peer replies with WELCOME containing the current peer list. The new peer then says HELLO to everyone. This is how a peer discovers the group without a central server.
>
> For chat, M2 looks up who is currently in the group, then asks M1's transport to deliver a copy of the message to each peer. M1 handles reliable delivery — retries, ACKs, duplicate rejection. M2 is responsible for making sure the message is addressed to the right set of peers and that duplicates are dropped at the application level.
>
> M2 also owns the peer app — the entry point that creates M1, M3, and M4, wires them together, and runs the event loop. That is why M2 is the "top layer": it is what the user interacts with.
