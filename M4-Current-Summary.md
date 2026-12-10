# M4 Work Summary: Transfers and Failover

**Role:** M4 (downloads, failover and verification)
**Project:** Peer to Peer Chat and File Sharing, C++17, Linux, UDP
**Repository:** `hamzi802/udp-p2p-group-communication` (branch `main`)
**My folders:** `libs/filetransfer/` and `apps/download_demo/`

---

## 1. What I built

Three independent pieces plus a demo program. None of them needs a network or another module; they depend only on `common`.

| Piece | Job | Files |
|---|---|---|
| **ChunkScheduler** | Decides which source supplies which chunk, limits requests in flight, and moves a chunk to another holder when a source fails | `libs/filetransfer/include/filetransfer/chunk_scheduler.hpp`, `libs/filetransfer/src/chunk_scheduler.cpp` |
| **BlockAssembler** | Collects the numbered 1024-byte blocks of one chunk and rebuilds the chunk in the right order | `libs/filetransfer/include/filetransfer/block_assembler.hpp`, `libs/filetransfer/src/block_assembler.cpp` |
| **OutputWriter** | Writes each finished chunk into the output file at `index x 16384` and rejects unsafe file names | `libs/filetransfer/include/filetransfer/output_writer.hpp`, `libs/filetransfer/src/output_writer.cpp` |
| **download_demo** | Shows the scheduler with two fake sources | `apps/download_demo/main.cpp` |

Unit tests are in `libs/filetransfer/tests/`:
`test_scheduler.cpp`, `test_block_assembler.cpp`, `test_output_writer.cpp`.

---

## 2. How each piece works

### ChunkScheduler
- Input: for every chunk, the list of peers that hold it.
- `next()` returns "ask source S for chunk N". It prefers the source with the fewest requests in flight.
- Bounded concurrency: at most 2 requests per source and 4 in total (defaults).
- `markDone(chunk)` marks a chunk finished.
- `markSourceDown(source)` returns that source's unfinished chunks to pending. Each chunk remembers which sources it already tried, so the next call picks another holder.
- `retryElsewhere(chunk)` does the same for one chunk (timeout or bad hash).
- If every holder of a chunk is down or already tried, `failed()` becomes true. The download fails explicitly instead of hanging.
- It never touches data or the network, so it can be tested alone.

### BlockAssembler
- A 16 KiB chunk travels as up to 16 blocks of at most 1024 bytes.
- `addBlock(index, blockCount, bytes)` returns one of: `Accepted`, `Duplicate`, `BadIndex`, `BadSize`, `BadBlockCount`.
- Blocks are stored by index, so arrival order does not matter.
- A duplicate block (a retry) is ignored and changes nothing.
- Block numbers start at 0, so a 3-block chunk has indexes 0, 1, 2. Index 3 is rejected.
- Only the last block of a chunk may be shorter than 1024 bytes.
- `complete()` is true when every block has arrived; `data()` returns the rebuilt chunk.

### OutputWriter
- Chunk `i` is written at byte offset `i x 16384`, so chunks can arrive in any order.
- Every chunk must have exactly the right size. Only the last chunk may be shorter, and its size is computed from the file size.
- Writing the same chunk twice is not double-counted.
- `isSafeFileName()` rejects empty names, `.`, `..`, and names containing `/`, `\` or a NUL byte, so a download cannot escape its folder.
- Failures (bad name, cannot open, disk write error) come back as a result code, never a crash.

---

## 3. Results and what they prove

### Scheduler demo (two sources, one fails)
```
[req 1] ask A for chunk 0
[req 2] ask B for chunk 1
[req 3] ask A for chunk 2
[req 4] ask B for chunk 3
...
!! source B went down, switching unfinished work to A
[req 4] FAILED: source B unavailable, chunk 3 retried elsewhere
[req 8] ask A for chunk 3
...
original checksum: 8626053
rebuilt  checksum: 8626053
SUCCESS: file rebuilt correctly after source B stopped
```
- Different chunks go to different sources, and every request has an ID.
- No more than 4 requests are in flight at once.
- When B goes down, its unfinished chunks are re-requested from A as new requests.
- The `FAILED` lines are B's cancelled requests, not real errors.
- Matching checksums show the file is correct even though a source died.

### Scheduler failure demo (all copies lost)
```
!! source A went down
!! source B went down
EXPECTED FAILURE: chunk 0 has no reachable copy
```
- When every holder is gone, the scheduler reports failure clearly.

### BlockAssembler
```
block 2 of 3 (100 bytes) -> Accepted   received 1/3
block 0 of 3 (1024 bytes) -> Accepted   received 2/3
block 0 of 3 (1024 bytes) -> Duplicate (ignored)   received 2/3
block 3 of 3 (1024 bytes) -> BadIndex (rejected)   received 2/3
block 1 of 3 (2000 bytes) -> BadSize (rejected)   received 2/3
block 1 of 3 (1024 bytes) -> Accepted   received 3/3
complete: yes
rebuilt size: 2148 bytes
byte 0=a  byte 1024=b  last byte=c
```
- Blocks arrive out of order, yet the chunk is rebuilt in the right order.
- The duplicate changes nothing, and the bad index and oversized block are rejected.
- 1024 + 1024 + 100 = 2148 bytes.

### OutputWriter
```
open: Ok, chunks in file: 3
chunk 2 (8192 bytes) -> Ok   written 1/3
chunk 0 (16384 bytes) -> Ok   written 2/3
chunk 0 (16384 bytes) -> Ok   written 2/3
chunk 5 (16384 bytes) -> BadIndex (rejected)   written 2/3
chunk 1 (100 bytes) -> BadSize (rejected)   written 2/3
chunk 1 (16384 bytes) -> Ok   written 3/3
complete: yes
unsafe name ../evil -> BadName (rejected)
```

| Check on the written file | Result | Meaning |
|---|---|---|
| file size | `40960` | 16384 + 16384 + 8192, short last chunk has the right size |
| first 3 bytes | `aaa` | chunk 0 is at the start |
| last 3 bytes | `ccc` | chunk 2 is at the end although it was written first |

### Test summary
```
100% tests passed, 0 tests failed out of 8
```
My scheduler, BlockAssembler and OutputWriter tests, the 2 demo tests, and the team's 3 tests.

---

## 4. How the pieces fit together

1. The scheduler chooses the source for each chunk.
2. The chunk arrives as blocks.
3. BlockAssembler rebuilds the chunk from the blocks.
4. The chunk hash is checked against the manifest.
5. OutputWriter saves the chunk at its offset in the output file.
6. If a source fails, the scheduler moves the unfinished chunk to another holder.
7. If no holder is left, the download fails explicitly.

---

## 5. Limitations

- The demo uses in-memory fake sources, not real UDP.
- The demo completes requests one at a time, although the scheduler allows several in flight.
- The demo uses a simple FNV checksum instead of SHA-256.
- The three pieces are tested separately with unit tests and are not joined to the real network yet.
