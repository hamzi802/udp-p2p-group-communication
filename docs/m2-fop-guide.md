# M2 membership and chat from the ground up

A **Fundamentals of Programming (FOP)** guide to the M2 code on `feature/48-peer-chat`. You can follow it with basic knowledge of variables, `if` statements, loops, and functions. The examples use the current C++ code and explain the newer syntax as it appears.

## 1. What the program does

Each running copy of `peer` can send and receive chat. It keeps a list of the peers it is currently connected to. M2 decides **who is active, who should receive a message, and what the terminal should show**. M1's `ReliableTransport` handles the UDP socket, the JOIN/WELCOME/HELLO handshake, and the acknowledgments, retries, and ordering for reliable messages.

| Open this file | Read it to understand |
| --- | --- |
| [main.cpp](../apps/peer/main.cpp) | How the program starts and how the fake-peer demo works. |
| [chat/module.hpp](../libs/chat/include/chat/module.hpp) and [chat/module.cpp](../libs/chat/src/module.cpp) | How a chat line is sent to several recipients and displayed on receipt. |
| [The shared directory header](../libs/common/include/common/peer_directory.hpp) | What other modules can read from the directory. |
| [The membership directory header](../libs/membership/include/membership/peer_directory.hpp) and [its implementation](../libs/membership/src/peer_directory.cpp) | How the program stores, updates, and removes active peers. |
| [peer_app.hpp](../apps/peer/peer_app.hpp) and [peer_app.cpp](../apps/peer/peer_app.cpp) | Which functions run when the program receives input, gets a packet, or reaches a timer deadline. |

```mermaid
flowchart LR
    Input[Terminal input] --> App[PeerApp]
    App --> Directory[Active peer directory]
    App --> Chat[Chat recipient loop]
    Chat --> Transport[M1 ReliableTransport]
    Transport --> Network[UDP network]
    Network --> Transport
    Transport --> Callback[M2 receive callback]
    Callback --> Output[Terminal output]
```

The standalone demo follows the same chat recipient loop with a fake sender. Network mode supplies a sender that calls M1.

Start with `run_demo()` and `send_chat()`, then read the six directory functions. In `PeerApp`, follow `run()` for the order of events, `update_membership()` for timer work, and `finish_input_line()` for what happens to one completed input line.

## 2. C++ and network terms you will see

| Term or syntax | Beginner meaning in this project |
| --- | --- |
| Function parameter | An input variable in a function declaration. In `find_peer(PeerId id)`, `id` is the parameter. In `find_peer(20)`, `20` is the argument. |
| Return value | The result passed back to the caller. `bool` means `true` or `false`. `void` means the function returns no value, though it can still update an object or send a message. |
| `const T&` | Uses an existing object without copying it and permits reading through that reference. `const std::string& message` is a read-only reference to the caller's text. |
| `T&` | Refers to an existing object and lets the function change it. An output parameter such as `std::uint16_t& port` lets the parser fill a variable owned by the caller. |
| `auto`, `auto&`, `const auto&` | `auto` lets the compiler infer the type. `auto&` modifies an existing object. `const auto&` reads an existing object without copying it. |
| `std::vector<T>` | A resizable list of items of type `T`. Think of `active_peers()` as returning a list of rows. |
| `std::map<Key, Value>` | A container that stores one value per key. The live directory uses a peer ID as its key. |
| `std::optional<T>` and `std::nullopt` | A container with either a value of type `T` or no value. Check that it has a value before using `*` or `->` to access it. An optional holding the number `0` still has a value. |
| `const` after a function | Marks a read-only operation on the object. For example, `active_peers() const` can build and return a separate vector while leaving the directory alone. |
| `virtual`, `= 0`, and `override` | A virtual function can call the concrete implementation through a base interface. `= 0` requires a concrete class to implement it. `override` lets the compiler check that the signatures match. |
| `std::function` and lambda | `std::function` is a type for a callable. A lambda such as `[](int id) { /* work */ }` defines a callable inline. The part in square brackets tells it which outside variables or object it can use. |
| Callback | A function handed to another part of the program so that part can call it later. M2 registers `on_message()` so M1 can deliver messages as they arrive. |
| `PeerId`, `NetAddress`, and endpoint | `PeerId` is a 32-bit unsigned identifier. `NetAddress` holds `ip` as text and `port` as a 16-bit unsigned number. The combination of IP and port is an endpoint, such as `127.0.0.1:4100`. |
| `StreamId`, `MessageType`, and `Bytes` | A stream is a logical channel in M1. M2 uses stream `0` for control and chat. A message type tells M2 which handler to call. `Bytes` is a vector of 8-bit unsigned values holding the payload. |
| `TimePoint` and `Clock::now()` | A `TimePoint` is a reading from `std::chrono::steady_clock`. Subtracting two readings gives elapsed time. The steady clock is suitable for timeouts because adjusting the calendar clock does not move it backward. |

## 3. Start with the fake-peer program

Read [main.cpp](../apps/peer/main.cpp) with [chat/module.cpp](../libs/chat/src/module.cpp) and [the demo membership code](../libs/membership/src/module.cpp) open beside it.

### `main(argc, argv)`

- `argc` counts command-line entries, including the program name at `argv[0]`. `argv[1]` is the first extra argument when `argc` is at least `2`.
- With `argc == 1`, it calls `run_demo()` and returns `0`. The two single-flag branches print help or the `cn::project_version` value.
- For network mode, `options` holds the result of `parse_peer_options()`. If it is empty, `main` prints an error and returns `2`. Otherwise `*options` accesses the value, `std::move` lets the new `PeerApp` object `app` take its settings, and `main` returns the result of `app.run()`.

### `run_demo()`

- `peers` contains four `peer_list` records. Each has `id` for the number, `name` for the display label, `ip_addr` for the IP text, and `port_no` for the port.
- `my_id` is the compile-time constant `10`. `line` is a string filled by `std::getline(std::cin, line)`. The demo exits if it cannot read a line.
- `/peers` calls `display_peer(peers)` and returns. Any other line goes to `send_chat()` with the callable `fake_send`. Its `recipient` and `message` parameters are the destination and text for one attempt. It prints the destination and calls `receive_chat(my_id, message)` to simulate what the receiving peer displays. The function processes one line and then ends.

### The five original demo membership functions

| Function | Parameters and local variables | How it works |
| --- | --- | --- |
| `checkduplicate(peers, id)` | `peers` is a read-only vector reference. `id` is the key to find. `peer` is the current row. | Loops through the rows. Returns `true` on the first matching `peer.id` or `false` after checking every row. |
| `add_peer(peers, new_peer)` | `peers` is a writable vector reference. `new_peer` is the proposed record. | Returns `false` if `checkduplicate()` finds the ID. Otherwise it appends a copy with `push_back()` and returns `true`. |
| `removepeer_by_id(peers, id)` | `peers` is writable. `id` is the target. `peer` is an iterator pointing to the current item. | When `peer->id` matches, `peers.erase(peer)` removes the item. The function returns `true` immediately, so it never tries to advance the erased iterator. With no match it returns `false`. |
| `display_peer(peers)` | `peers` is read-only. `peer` refers to one row. | Prints the ID, IP, name, and port for each row. With an empty vector, prints `Peer list is empty`. Its result is terminal output. |
| `update_peer(peers, id, new_ip, new_port)` | `id` selects a row. `new_ip` and `new_port` are replacement values. `peer` is a writable `peer_list&` reference. | Changes the IP and port of the matching record and returns `true`. Returns `false` when the ID is absent. |

### `send_chat(...)` and `send_to_other_peers(...)`

There are two **overloads** of `send_chat`, which means two functions with the same name and different parameter types.

| Overload | `peers` | `my_id` | Sender parameter |
| --- | --- | --- | --- |
| Demo | Vector of `peer_list` | `int` | `Chatsender` named `send_to_peer` |
| Network | Vector of `cn::PeerRecord` | `cn::PeerId` | `ChatSender` named `send_to_peer` |

Both also take `message`, a read-only reference to the original string. They delegate to `send_to_other_peers()`. Its template lets `Peer`, `Id`, and `Sender` stand for the three types used by either overload. Inside the loop, `peer` is one recipient record. If `peer.id != my_id`, the helper calls `send_to_peer(peer.id, message)`. The callback handles one delivery attempt. The loop handles all destinations.

| ID in the vector | Is it the local ID `10`? | Callback for `hello` |
| --- | --- | --- |
| `10` | Yes | Skipped |
| `20` | No | `send_to_peer(20, "hello")` |
| `30` | No | `send_to_peer(30, "hello")` |
| `40` | No | `send_to_peer(40, "hello")` |

### `receive_chat(sender_id, message)`

`sender_id` is the ID of the peer that sent the message. `message` is the text to display. The function prints a line such as `Peer 10: hello` and returns `void`. Each destination in the example is different, but every copy came from sender `10`. In network mode, M1 supplies that sender ID through `on_message()`.

## 4. Read the live directory before reading network code

The [shared header](../libs/common/include/common/peer_directory.hpp) defines `PeerRecord` with `id` and `address`. It also defines `IPeerDirectory`, whose public operations are `find_peer()` and `active_peers()`. Its defaulted virtual destructor, `~IPeerDirectory()`, lets C++ clean up a concrete object correctly if it is deleted through an interface pointer. [Directory implementation](../libs/membership/src/peer_directory.cpp)

The concrete `PeerDirectory` stores a `std::map<cn::PeerId, Entry> peers_`. The key is the peer ID. Each private `Entry` holds these three variables.

| Field | What it stores |
| --- | --- |
| `address` | The linked peer's IP and port. |
| `last_seen` | The time when the link was established or when M2 last accepted a heartbeat, whichever happened most recently. |
| `heartbeat_counter` | The last heartbeat number M2 accepted for this link. It starts empty, so the first heartbeat can use counter `0`. |

### `find_peer(id)`

Input `id` selects the map key. `found` is an **iterator**, an object that points to a position in the map. `peers_.find(id)` returns `peers_.end()` when the key is absent. In that case the function returns `std::nullopt`. Otherwise, `found->second` accesses the map entry and the function returns a copy of the requested ID and address.

### `active_peers()`

Takes no arguments. `records` is a new `std::vector<cn::PeerRecord>`. `reserve(peers_.size())` prepares enough capacity without creating extra rows. In the loop, `peer` refers to one map element. `peer.first` is its `id`, and `peer.second` is the full `entry`. Each `push_back({id, entry.address})` adds one public record. The function returns `records` by value. A caller can keep that snapshot while membership changes later.

This also explains the earlier compile error. `peers_` is a map whose values include private timing fields. The return type is a vector of public records. The compiler needs the loop that builds the vector from those records.

### `upsert_peer(id, address, now)`

`id` is the key, `address` is the established endpoint, and `now` is the start time for this link's heartbeat timeout. `insert_or_assign()` inserts a new entry when the key is absent and replaces the previous entry when the key is present. The expression `Entry{address, now, std::nullopt}` sets the new endpoint, the last-seen time, and an empty heartbeat counter. Upserting peer `20` with a new port leaves one record for `20`.

### `remove_peer(id)`

`peers_.erase(id)` returns the number of matching keys it erased. A map has one entry per key, so that number is either `0` or `1`. The function returns `true` if an entry was removed.

### `record_heartbeat(id, counter, now)`

`id` is the sender, `counter` is the number carried in the packet, and `now` is the local time when the app handles it. The iterator `found` locates the map element. If there is no entry, return `false`. Otherwise `Entry& entry` lets the function write directly into the stored value. If the optional counter has a value and the incoming number is equal or smaller, return `false`. When the heartbeat is accepted, assign `counter` to `entry.heartbeat_counter`, assign `now` to `entry.last_seen`, and return `true`.

### `expire_peers(now, timeout)`

`now` is the current steady-clock reading. `timeout` is the longest permitted silence, expressed in milliseconds. The `peer` iterator visits the map. `peer->first` is the ID and `peer->second` is the entry. `silence` is the elapsed time since that entry's last accepted heartbeat or link establishment. If `silence >= timeout`, add the ID to `expired_ids` and erase that element. `erase(peer)` returns the next valid iterator. If the entry is still active, advance with `++peer`. The returned vector lets `PeerApp` close the expired transport links.

### Work through a timeout by hand

Suppose peer `20` is established at elapsed time `0 seconds` and the timeout is `5 seconds`.

| Time | Event | Saved counter | Saved `last_seen` |
| --- | --- | --- | --- |
| 0 s | Link established | Empty | 0 s |
| 1 s | Counter `0` arrives | `0` | 1 s |
| 2 s | Counter `5` arrives | `5` | 2 s |
| 3 s | Counter `5` repeats | `5` | 2 s |
| 4 s | Older counter `4` arrives | `5` | 2 s |
| 7 s | Expiry check runs | Entry removed | Entry removed |

At the final check, `now` is `7 seconds` and `last_seen` is `2 seconds`.

```text
elapsed = now − last_seen
        = 7 s − 2 s
        = 5 s
```

Elapsed time equals the timeout, so the peer expires. Notice that the two ignored packets never changed the saved time.

## 5. Understand the variables that live inside `PeerApp`

A local variable such as `now` goes out of scope when its block ends. A member variable such as `input_` stays with the `PeerApp` object between calls. That difference matters when two reads are needed to collect one line. The trailing underscore marks member names in this class. [PeerApp declarations](../apps/peer/peer_app.hpp)

| Member | Purpose |
| --- | --- |
| `options_` | Stores the chosen settings. `PeerOptions.port` defaults to `0`, `data_dir` defaults to `peer-data`, and `bootstrap` is an optional remote endpoint. |
| `transport_` | M1's `ReliableTransport` object. It binds the UDP socket, runs the handshake, sends messages, and delivers events. |
| `directory_` | The `PeerDirectory` instance for established neighbors. |
| `pending_joins_` | A map whose key is the pair `(IP text, port)`. The value is `PendingJoin`, with `next_attempt` for the next due time and `attempts` for the number of sends so far. Joining starts with an address because the app may only learn the remote ID from M1. |
| `next_heartbeat_` | The next time when the app may send heartbeats. |
| `next_peer_list_request_` | The next time for periodic discovery requests. |
| `heartbeat_counter_` | The number to put in the next heartbeat. The first value is `0`, and the app increments it after taking the current value. |
| `input_` | The part of the current line collected from stdin so far. |
| `discard_line_` | Whether the current line exceeded the byte limit and its remaining characters should be ignored. |
| `leaving_` | Whether the app should leave its normal event loop and begin shutdown. |

| Constant | Value and use |
| --- | --- |
| `control_stream` | `0`, the stream used by M2 messages. |
| `heartbeat_interval` | `1 s` between outgoing heartbeat rounds. |
| `peer_timeout` | `5 s` of silence before an active entry expires. |
| `join_retry_interval` | `500 ms` between attempts for one pending endpoint. |
| `peer_list_interval` | `2 s` between periodic peer-list request rounds. |
| `leave_grace` | Up to `1 s` of continued transport polling after queuing LEAVE. |
| `poll_interval_ms` | `25 ms`, the maximum wait supplied to the application's normal `poll()` call. Input or UDP activity can wake it earlier. |
| `max_join_attempts` and `max_pending_joins` | Up to `12` attempts per pending entry and `128` pending endpoints at a time. |
| `heartbeat_size`, `peer_entry_size`, and `full_page_size` | `8` bytes for a heartbeat, `10` bytes per discovery record, and `1,150` bytes for a page of `115` complete records. |
| `peer_ip_offset`, `peer_port_offset`, and `ipv4_size` | The IP begins four bytes into a record, the port begins eight bytes in, and the binary IPv4 field takes four bytes. |

`Clock` is the name used for the steady clock in this file. `Type` is a shorter name for `Protocol::PacketType`, so `Type::CHAT` means the CHAT message type. The constants describe the current implementation. The team sign-off items are tracked in [protocol Section 13](protocol.md#13-decision-register-the-decisions-to-freeze-list).

## 6. Walk through the `PeerApp` functions

Read these alongside [peer_app.cpp](../apps/peer/peer_app.cpp).

### `parse_port(text, port)`

`text` is a `std::string_view`, which reads a portion of existing character data without copying it. `port` is a reference the function fills on success. `value` temporarily holds the parsed number in an `unsigned` variable, and `end` points just past the last character. `result` comes from `std::from_chars` and tells the function whether parsing succeeded and where it stopped.

The function rejects empty text, a parsing error, an unprocessed trailing character, or a number over `65535`. Only after those checks does it convert `value` to `std::uint16_t` and assign `port`. For example, `"4100"` succeeds, while `"4100abc"` and `"70000"` fail.

### `is_unicast(ip)`

`ip` is an `in_addr` with an IPv4 address. Its `s_addr` member stores the network-order bytes. `ntohl()` converts those bytes to the machine's integer order for the comparisons, and `host` holds that result. The function returns `false` for the unspecified address, the all-host broadcast address, and multicast addresses. This is the filter the app applies to bootstrap and discovered IPv4 addresses.

### `parse_bootstrap(text, address)`

`text` contains something like `127.0.0.1:4100`. `colon` is the position of `:` or `std::string_view::npos` when it is missing. The function parses the characters after `colon` into `address.port` and requires a nonzero remote port. It copies the characters before `colon` into `address.ip`. The local `ip` stores the binary form produced by `inet_pton()` so `is_unicast()` can check it. Only use the output `address` when the function returns `true`.

### `parse_peer_options(argc, argv)`

`options` begins with the `PeerOptions` defaults. Starting at `i = 1`, the loop reads the `flag` from `argv[i]` and its `value` from `argv[i + 1]`. The `if` and `else if` branches each handle one flag. The loop advances by two with `i += 2` because each flag has one value. The temporary `bootstrap` receives a parsed address before it is moved into `options.bootstrap`. A missing value, unknown flag, or invalid value returns `std::nullopt`. After all pairs succeed, the function returns `options`.

For `peer --port 4101 --data-dir /tmp/peer-b --bootstrap 127.0.0.1:4100`, the local listening port is `4101`, and the JOIN destination is `127.0.0.1:4100`. The two ports refer to different processes.

### `PeerApp(options)`

The constructor takes the parsed `options` by value and moves them into `options_` using its initializer list. You can see this in `: options_(std::move(options))`, before the empty constructor body. The other members are initialized by their types or their in-class defaults. The network work begins in `run()`.

### `run()`

1. **Prepare the process.** `error` receives any filesystem error from creating `options_.data_dir`. A directory creation or UDP bind failure prints an error and returns `1`.
2. **Register callbacks.** The `callbacks` object has named fields for incoming messages, established links, and failed links. Each field is assigned a lambda that captures `[this]`, so it can call the corresponding method on this `PeerApp` object. Their parameters carry the peer ID, stream, message type, payload, or link-failure reason. `set_callbacks()` passes them to M1. If a bootstrap address was provided, `start_join()` adds it to the pending table.
3. **Wait for activity.** `fds` is a two-element array of `pollfd` records. Element `0` watches stdin. Element `1` watches the UDP socket. `poll()` sets each record's `revents` field when an event occurs. `errno` carries the operating-system error number if the wait fails. `EINTR` means the wait was interrupted, so the loop can try again. Other poll errors return `1`.
4. **Do the ready work.** `transport_.pollOnce()` gives M1 a chance to receive packets, advance transport timers, and deliver callbacks. If stdin reports an event, `read_cli_input()` processes it. If that sets `leaving_`, the loop ends.
5. **Advance the M2 timers.** `update_membership(Clock::now())` handles the scheduled work before the next iteration.
6. **Finish shutdown.** `send_leave()` queues notices. `deadline` is the end of the grace period. The app keeps polling M1 while the deadline has yet to pass and active peers remain, then returns `0`.

### `update_membership(now)`

`now` is one steady-clock reading used across the timer work for that iteration. First it removes silent peers with `expire_peers()`. Each `expired_peer` is an ID whose link needs closing. Then it runs JOIN retries and heartbeat sends. Finally, if the peer-list request deadline has arrived, it advances `next_peer_list_request_`. The loop variable `peer` is one active `PeerRecord` whose ID is given to `request_peer_list()`.

### `start_join(address, now)`

`endpoint` is the map key built from `address.ip` and `address.port`. `now` becomes `PendingJoin.next_attempt`, so a fresh entry is due immediately. `try_emplace()` only creates an entry when the key is absent. Calling `start_join()` twice for the same endpoint preserves its existing retry count. The next call to `retry_pending_joins()` that handles the due entry sends the packet.

### `retry_pending_joins(now)`

`pending` is an iterator into `pending_joins_`. `pending->first` is the endpoint key, a pair whose `first` field is the IP and `second` field is the port. `pending->second` is the saved `PendingJoin` value. The reference `join` lets the loop update that saved value.

The loop skips entries whose next attempt is in the future. It builds an `address` from each due key and removes the entry if all 12 attempts were used. For an eligible attempt, `send_to_addr(address, Type::JOIN, {})` asks M1 to initiate the handshake. `{}` is the empty application payload. M1 supplies the JOIN padding and handshake information. M2 increments `join.attempts`, sets `join.next_attempt` to 500 ms after `now`, and goes on to the next entry.

### `on_link_established(peer)`

`peer` is the ID reported by M1. `address` is the output variable filled by `transport_.linkAddress(peer, address)`. If the app is still running and M1 finds a live endpoint, the function erases the matching pending key, upserts the active peer with the current time, and requests that peer's list. This is when a discovered endpoint becomes visible to `/peers` and eligible for live CHAT.

### `on_link_failed(peer, reason)`

`peer` identifies the failed or closed link. `reason` names the reason reported by M1, such as `RETRIES_EXHAUSTED`, `REPLACED`, or `LEFT`. The function removes the ID from the directory. If there was an entry, it prints the reason using `linkFailReasonText()`. Future calls to `active_peers()` leave that peer out. Any later connection can come through a new discovery or bootstrap attempt.

### `send_heartbeats(now)`

`now` is the timer reading. If it is earlier than `next_heartbeat_`, the function returns immediately. Otherwise it schedules the following send, allocates the eight-byte `payload`, and uses `writeU64()` to encode the current counter. The next statement, `++heartbeat_counter_`, advances the stored counter for the following round. Each loop variable `peer` represents one active record and supplies the destination `peer.id`. Every peer in that round gets the same counter through an unreliable unicast message.

### `request_peer_list(peer)`

`peer` is the ID of one connected neighbor. The function calls `send()` with that ID, stream `0`, `Type::PEER_LIST_REQUEST`, and an empty payload. It returns `void` and the app repeats requests periodically. A transport `OK` result means the transport accepted the send. A remote reply arrives later through `on_message()`.

### `handle_peer_list_request(peer, payload)`

`peer` is the requester and `payload` is the request body, which must be empty. `page` is a vector of bytes for the outgoing response. The loop reads a snapshot from `active_peers()`. In it, `entry` is a peer to advertise, `ip` holds its binary IPv4 address, and `offset` is the byte position where the next record starts.

Skip the requester and records whose IP text fails conversion. When the page fills, send it and clear `page` for the next batch. If transport rejects that full page, the function returns. Otherwise, `resize()` appends room for a record and `record` points to its first byte. Write the ID at the start of the record, the IPv4 address at `peer_ip_offset`, and the port at `peer_port_offset`. The last call to `send()` sends the remaining page, which can be empty. Periodic requests give discovery another opportunity if a response could not be queued.

### `handle_peer_list_page(payload)`

`payload` holds a complete page. It must fit within 1,152 bytes and its size must be a multiple of 10. `local_id` is this app's ID. `now` is used as the first JOIN deadline for newly discovered endpoints. The loop advances `offset` by 10 bytes at a time. `record` points to the start of the current peer's bytes. The binary readers get its `id` and `port` using the same positions used when writing a page.

The function skips zero IDs, zero ports, IDs already in the directory, and IDs less than or equal to `local_id`. The ID comparison makes the lower ID responsible for initiating a discovered link. For each remaining candidate, `ip` stores the four binary address bytes and `text` is a character array for the printable IPv4 address. If the address passes validation and conversion, `start_join({text, port}, now)` schedules the endpoint.

A byte-by-byte example uses peer ID `20` at `127.0.0.1:4101`. All values below are written in hexadecimal.

```text
Field         Size     Bytes
Peer ID       4        00 00 00 14
IPv4 address  4        7f 00 00 01
Port          2        10 05
```

The record takes 10 bytes. `1,152 ÷ 10` gives 115 complete records and 2 bytes left over, so the largest valid page of whole records is 1,150 bytes. The encoder writes each field explicitly in network byte order, which means the most significant byte comes first for multi-byte integers.

### `on_message(peer, stream, type, payload)`

`peer` is the sender ID delivered by M1. `stream` is the channel number. `type` tells the `switch` which branch to select. `payload` is the read-only vector of received bytes. M2 ignores the event when it is leaving, the stream differs from `0`, or the sender is absent from active membership.

| Type | What the selected branch does |
| --- | --- |
| `CHAT` | Builds a string from the bytes and calls `receive_chat(peer, message)`. |
| `HEARTBEAT` | Checks for exactly eight bytes, decodes the counter with `readU64()`, and calls `record_heartbeat()` with the local time. |
| `LEAVE` | Checks for an empty payload and calls `disconnect_peer()`. The link-failure callback removes the peer from active membership. |
| `PEER_LIST_REQUEST` | Passes the requester ID and payload to the request handler. |
| `PEER_LIST_PAGE` | Passes the bytes to the page handler. |
| Anything else | Reaches the `default` case, which takes no action. |

### `send_leave()`

The loop variable `peer` is one active peer record. For each ID, the function calls `send()` with reliable LEAVE and an empty payload. `result` says whether M1 accepted the request. The function prints a message for any peer whose send request failed. The grace loop in `run()` gives M1 time to send and retry.

### `handle_cli_line(line)`

`line` is one complete command or chat message. `/leave` sets `leaving_` and returns. Otherwise, `active` holds the current peer snapshot. For `/peers`, the loop variable `peer` provides the ID, IP, and port for one printed row.

For chat, an empty line returns immediately. A nonempty line with no active peers prints `No active peers` and returns. Otherwise, `payload` copies the characters into bytes once. The callable `send_to_peer` captures `[this, &payload]` so `send_chat()` can use it for every destination without rebuilding those bytes. Its `recipient` parameter is the current destination. The second parameter is unused because the payload was prepared before the loop. `result` is the outcome of `transport_.send()`, which the callable checks so it can print a queue or link error.

### `read_cli_input()`

`buffer` is a local array with room for 4,096 bytes. `bytes_read` is what the operating-system `read()` call returns. A positive value is the number of bytes read, zero means end-of-input, and a negative value reports an error. Temporary `EINTR` or `EAGAIN` errors return control to the event loop so it can try again later.

For each byte, `index` gives its position and `character` is its value. A newline calls `finish_input_line()`. After that branch, any excess characters of a discarded line are skipped. For other input, `fits_in_payload` checks whether there is room and `extra_carriage_return` names the exception for a Windows-style line ending. Accepted characters append to `input_`, which persists across reads. An overlong line sets `discard_line_` and prints one error message.

### `finish_input_line()`

This function takes no arguments because the completed text is already in `input_`. If `discard_line_` is false, it removes a trailing carriage return if one is present and passes the text to `handle_cli_line()`. It always clears `input_` and resets `discard_line_` for the next line. `read_cli_input()` also calls it when stdin ends, so a final command can be processed without a newline.

## 7. Trace one conversation from start to finish

Imagine peer A starts on port `4100` and peer B starts on port `4101` with `--bootstrap 127.0.0.1:4100`.

1. **B learns A's endpoint from the command line.** `parse_bootstrap()` creates the address. `start_join()` records it, and `retry_pending_joins()` calls M1 with JOIN.
2. **M1 establishes the link.** Each app receives an `on_link_established(peer)` event for its neighbor. A call to `find_peer()` can now locate that neighbor, and the periodic heartbeat can keep its entry fresh.
3. **B types `hello`.** B's `read_cli_input()` assembles the line. `handle_cli_line()` turns the text into bytes. `send_chat()` invokes the sender lambda once for A, using A's ID as the destination.
4. **A displays the message.** M1 delivers B's ID and the CHAT bytes to A's `on_message()`. A reconstructs the string and passes **B's ID** to `receive_chat()`. In a live run, the IDs are generated by M1 and printed when each app starts.
5. **B leaves.** B types `/leave` and sends a LEAVE message. A disconnects B when it receives it. If B exits without sending LEAVE, A still removes B when the heartbeat timeout is reached.

## 8. Run the code and inspect the tests

From the repository root, build and run the standalone demo. These commands assume the existing build directory is `build`.

```bash
cmake --build build
printf 'hello\n' | ./build/apps/peer/peer
```

Look for destination IDs `20`, `30`, and `40`. Every simulated reception should say `Peer 10: hello`. Try `printf '/peers\n' | ./build/apps/peer/peer` to exercise the other branch in `run_demo()`.

For live mode, use one command per terminal.

```bash
./build/apps/peer/peer --port 4100 --data-dir /tmp/cn-peer-a
./build/apps/peer/peer --port 4101 --data-dir /tmp/cn-peer-b --bootstrap 127.0.0.1:4100
```

Type `/peers` in both terminals, type a message in one, and type `/leave` to shut down a peer gracefully. You can see the project-wide configuration and four-peer example in the [M2 implementation report](reports/membership-chat.md).

### How the tests use variables and return values

| Test code | Variables and result |
| --- | --- |
| `lookup_update_and_remove()` | Builds a `directory` and refers to it through `view`, the shared interface. `now` is a fixed test time. `original` and `updated` are two endpoints. `snapshot` keeps the original public list, and `peer` stores the result of looking up the updated ID. The function returns whether lookup, snapshot behavior, update, and removal all matched expectations. |
| `heartbeat_expiry_and_reconnect()` | Uses `start` as a fixed clock origin and `address` as a test endpoint. It supplies explicit heartbeat times, so the test can verify expiry at the boundary without waiting. It confirms that unknown, duplicate, and older counters are ignored and that a new link accepts a fresh counter. |
| Membership test `main()` | Calls the two test functions. It prints a diagnostic and exits with `1` if either fails. `0` tells CTest that both passed. |
| Chat test `main()` | `sender` is a large unsigned peer ID, `peers` includes that ID and three destinations, and `sends` records every recipient and message reported by the fake callback. The test sorts `sends` and compares it to `expected` so order does not matter. A duplicate, missed destination, self-send, or modified message causes failure. |
| CLI line-ending test | `full_message` contains 1,152 bytes. The fixture feeds the app a valid Windows-style line, a one-byte-too-long line, and `/peers` at EOF. `status`, `output`, and `errors` capture the process results for comparison. |

[Test sources for membership](../libs/membership/tests/peer_directory_tests.cpp) · [Chat](../libs/chat/tests/chat_tests.cpp) · [CLI](../tests/peer_cli_chat_line_endings.cmake)

Use CTest to run those three checks together.

```bash
ctest --test-dir build -R 'peer_directory_tests|chat_fans_out_to_other_peers|peer_cli_chat_line_endings' --output-on-failure
```

The CLI test opens a local UDP socket. The directory and chat tests use in-memory data and fake callbacks.

## 9. Check your understanding

1. If the peer list contains `10`, `20`, and `30` and `my_id` is `20`, which IDs reach the sender callback?
2. If peer `40` is absent, what does `find_peer(40)` return? What does `remove_peer(40)` return?
3. A peer accepted counter `8` at `2 seconds` and receives counter `7` at `4 seconds`. With a timeout of `5 seconds`, when does it first qualify for removal?
4. You learn a new peer's IP and port from a `PEER_LIST_PAGE`. Which function can schedule a JOIN, and which event actually adds that peer to the directory?
5. Why does `return peers_;` fail in the current `active_peers()` implementation?

### Answers

1. `10` and `30`. The local ID `20` is skipped.
2. `find_peer(40)` returns `std::nullopt`. `remove_peer(40)` returns `false`.
3. At `7 seconds`. Counter `7` arrived late and cannot refresh the heartbeat accepted at `2 seconds`. The peer is removed on the first check at or after `7 seconds`.
4. `start_join()` can put the endpoint into the pending table. M1's link-established callback calls `on_link_established()`, which then calls `upsert_peer()`.
5. `peers_` is a map of IDs to private entries, and the function promises a vector of public `PeerRecord` objects. It must build the vector by copying each record's ID and address.
