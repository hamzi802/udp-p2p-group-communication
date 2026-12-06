# M4: transfers and failover

Status: partly implemented. The scheduler, block reassembly and output writer
are built and tested with fakes. Real network transfer (FileTransfer over UDP)
waits for the transport (M1) and the chunk store (M3).

## Design

The download side is split into small pieces, each testable without a network:

| Piece | Job | Status |
|---|---|---|
| ChunkScheduler | Chooses which source supplies which chunk and moves a chunk to another holder when a source fails | Done (merged) |
| BlockAssembler | Collects the numbered 1024-byte blocks of a chunk and rebuilds the 16 KiB chunk | Done |
| OutputWriter | Writes verified chunks at the right offset in the output file and rejects unsafe file names | Done |
| FileTransfer | Joins the pieces to the transport and chunk store (IChunkFetcher) | Not started, waits for M1 and M3 |

All code lives in `libs/filetransfer/` and the demo in `apps/download_demo/`.
It uses namespace `cn::filetransfer`. It depends only on `common`, never on
other concrete libraries, so there are no circular links.

## Public API (summary)

- `ChunkScheduler(holders, maxPerSource, maxTotal)`: `next()`, `markDone()`,
  `retryElsewhere()`, `markSourceDown()`, `finished()`, `failed()`.
- `BlockAssembler`: `addBlock(index, blockCount, bytes)` returns Accepted,
  Duplicate, BadIndex, BadSize or BadBlockCount; `complete()`, `data()`.
- `OutputWriter(directory, fileName, fileSize)`: `open()`,
  `writeChunk(index, bytes)`, `complete()`, `close()`; `isSafeFileName()`.

## Packet and data flow

1. The scheduler returns an assignment: chunk N from source S.
2. A request is sent to S (real transport planned; fakes today).
3. S replies with up to 16 blocks of 1024 bytes for the 16 KiB chunk.
4. BlockAssembler stores blocks by index, ignores duplicates and rebuilds
   the chunk in order even if blocks arrive shuffled.
5. The chunk hash is verified against the manifest (M3), then OutputWriter
   writes it at offset index x 16384.
6. If a source times out, leaves or sends a bad chunk, the scheduler moves the
   chunk to another confirmed holder. Verified chunks are kept.
7. If every holder of a chunk is gone, the download fails explicitly.

## Assumptions

- Chunks are 16 KiB and blocks are 1024 bytes (16 blocks per chunk).
- Only the last chunk or block of a file may be shorter.
- Each chunk has at least two holders, supplied by M3's placement.
- Defaults: at most 2 requests per source and 4 in total.

## Test commands and evidence

    cmake -S . -B build -G Ninja
    cmake --build build --parallel
    ctest --test-dir build --output-on-failure
    ./build/apps/download_demo/download_demo --demo
    ./build/apps/download_demo/download_demo --demo-fail

Evidence:
- `--demo`: sources A and B serve different chunks with request IDs logged;
  B goes down mid-download; its unfinished chunks are re-requested from A; the
  original and rebuilt checksums match.
- `--demo-fail`: both holders of a chunk disappear and the program reports
  "EXPECTED FAILURE: chunk 0 has no reachable copy".
- Unit tests cover: different chunks to different sources, failover to a
  replica, failure when all holders are gone, bounded concurrency, out-of-order
  and duplicate blocks, bad indexes and sizes, offset writes, unsafe file
  names, and open failures.

## Limitations

- Sources in the demo are in-memory fakes; no real UDP yet.
- The demo completes requests one at a time although the scheduler allows
  several in flight.
- The demo uses a simple FNV checksum; real SHA-256 verification needs M3's
  hashing library.
- Request timeouts and corrupt-chunk handling are not implemented yet.
- FileTransfer (the real network part) is not built yet.

## Explanation for the instructor defense

The scheduler only decides; it never touches data or the network. That is why
it can be tested alone and reused when real UDP arrives. Failover works by
remembering which sources were tried for each chunk and choosing another
holder, so progress is kept and a chunk fails only when no holder is left.
BlockAssembler makes retries safe because a duplicate block changes nothing.
OutputWriter makes out-of-order arrival safe because each chunk has a fixed
offset, and it refuses file names that could escape the downloads folder.
