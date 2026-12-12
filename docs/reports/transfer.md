# M4: transfers and failover

Status: implemented and tested with fake peers and a fake transport. The
chunk wire codec, FileTransfer (real IChunkFetcher over ITransport) and
DownloadJob (whole-file download) are built on top of M1's `m_udp` interfaces
(PR #62). They have not yet been run over real UDP between computers; that is
the remaining demo work.

## Design

The download side is split into small pieces, each testable without a network:

| Piece | Job | Status |
|---|---|---|
| ChunkScheduler | Chooses which source supplies which chunk, bounds requests in flight, moves a chunk to another holder when a source fails or is refused | Done (merged); `requeue` added in PR #62 |
| BlockAssembler | Collects the numbered blocks of a chunk and rebuilds it | Done (merged) |
| OutputWriter | Writes verified chunks at the right offset in the output file and rejects unsafe file names | Done (merged) |
| Chunk codec (`chunk_messages`) | Encodes and decodes CHUNK_REQUEST (0x50), CHUNK_DATA (0x51), CHUNK_ERROR (0x52); rejects malformed payloads | Done (PR #62) |
| FileTransfer | Implements `IChunkFetcher` over `ITransport`: requests one chunk from one peer, collects its blocks, verifies the chunk hash, reports success or an error code | Done (PR #62) |
| DownloadJob | Downloads a whole file: scheduler picks sources, FileTransfer fetches each chunk, OutputWriter writes it, final SHA-256 is checked against the file id | Done (PR #62) |

All code lives in `libs/filetransfer/` and the demo in `apps/download_demo/`.
It uses namespace `cn::filetransfer`. It depends only on `cn::common` and
`cn::hashing`, never on other concrete libraries, so there are no circular
links. FileTransfer never calls `set_callbacks`; the application owns the
transport callbacks and forwards types 0x50-0x52 to `FileTransfer::onMessage`.

## Public API (summary)

- `ChunkScheduler(holders, maxPerSource, maxTotal)`: `next()`, `markDone()`,
  `retryElsewhere()`, `requeue()`, `markSourceDown()`, `finished()`, `failed()`.
- `BlockAssembler`: `addBlock(index, blockCount, bytes)` returns Accepted,
  Duplicate, BadIndex, BadSize or BadBlockCount; `complete()`, `data()`.
- `OutputWriter(directory, fileName, fileSize)`: `open()`,
  `writeChunk(index, bytes)`, `complete()`, `close()`; `isSafeFileName()`.
- `FileTransfer(ITransport&, options)`: `fetch_chunk(source, key, size,
  completion)`, `onMessage()`, `onLinkFailed()`, `onTimer()`, `setStore()`.
- `DownloadJob(fetcher, manifest, holders, outputDir, options)`:
  `start(done)`, `tick()`, `onPeerDown(peerId)`, `cancel()`, `stats()`.
  `done` receives an empty `std::error_code` only if the file is complete and
  its SHA-256 equals the file id.

## Packet and data flow

Message formats (big-endian, stream 1, payload at most 1152 bytes):

- CHUNK_REQUEST, 44 bytes: file id (32), request id (8), chunk index (4).
- CHUNK_DATA, 48 bytes of header plus 1 to 1024 bytes of data: the request
  fields plus block index (2) and block count (2).
- CHUNK_ERROR, 45 bytes: the request fields plus an error code
  (1 = NotFound, 2 = Busy, 3 = BadRequest).

Flow for one file:

1. DownloadJob asks the scheduler for an assignment: chunk N from source S.
2. It calls `fetch_chunk(S, chunk N)`. FileTransfer registers the request
   first, then sends CHUNK_REQUEST.
3. S replies with CHUNK_DATA blocks (or CHUNK_ERROR). BlockAssembler rebuilds
   the chunk even if blocks arrive shuffled or duplicated.
4. The chunk size and SHA-256 are checked against the manifest. Bad bytes are
   never written. A bad chunk counts as a failure of that source.
5. OutputWriter writes the verified chunk at offset index x 16384.
6. If a source times out (3 s without progress), answers with an error, sends
   a bad chunk, or its link fails, DownloadJob asks the scheduler to move the
   chunk to another holder. If the peer leaves, `onPeerDown` moves all its
   unfinished chunks. Late answers from an abandoned attempt are ignored.
7. If the local fetch queue is full, the chunk is put back without blaming the
   source and retried on the next `tick()`.
8. When every chunk is written, the whole file is hashed and compared with the
   file id. On any failure the partial file is deleted. If no holder is left
   for some chunk, the job fails explicitly.

## Assumptions

- Chunks are 16 KiB and blocks are at most 1024 bytes. DownloadJob refuses to
  start if the manifest uses another chunk size, instead of writing a broken
  file.
- Only the last chunk or block of a file may be shorter.
- Holders come from M3's `FileStore::confirmed_holders`; ideally each chunk
  has at least two.
- Defaults: at most 2 requests per source and 4 per job in DownloadJob, at most
  8 active fetches and a 3 s progress timeout in FileTransfer.

## Test commands and evidence

    cmake -S . -B build -G Ninja
    cmake --build build --parallel
    ctest --test-dir build --output-on-failure
    ./build/apps/download_demo/download_demo --demo
    ./build/apps/download_demo/download_demo --demo-fail

Evidence:
- CTest: 19 of 19 tests pass locally and in CI on PR #62.
- `filetransfer_chunk_messages`: round trips and rejection of malformed
  payloads (wrong length, bad block counts, unknown error codes).
- `filetransfer_file_transfer`: fake transport; success, shuffled and
  duplicated blocks, corrupt chunk caught by the hash check, timeout,
  CHUNK_ERROR, link failure, full queue, late data ignored. A deliberate
  mutation (removing the hash check) made the corrupt-chunk test fail.
- `filetransfer_download_job`: 16 scenarios through DownloadJob: happy path
  with two sources, corrupt chunk retried elsewhere, corrupt everywhere,
  wrong chunk size, missing chunk (fallback and failure), full queue (retry
  and give-up), write failure (disk full via /dev/full), source crash with
  failover and stale answers, all sources crash, wrong final hash, cancel,
  job destroyed before late answers, bad setup, chunk with no holder, empty
  file. Run under AddressSanitizer and UBSan during development.
- `--demo`: sources A and B serve different chunks with request IDs logged;
  B goes down mid-download; its unfinished chunks are re-requested from A.
- `--demo-fail`: both holders of a chunk disappear and the program reports
  "EXPECTED FAILURE: chunk 0 has no reachable copy".

## Limitations

- Everything above was tested with fake transports and fake sources. Real UDP
  between computers, packet loss and a real killed process still have to be
  shown in the final demo.
- DownloadJob supports only 16 KiB chunks (OutputWriter limit).
- Wiring is the application's job (M2): create FileTransfer before FileStore,
  call `setStore`, forward 0x50-0x52, call `onLinkFailed` and `onTimer`, and
  start a DownloadJob from `/get`.
- `download_demo` still uses a simple FNV checksum and in-memory sources; the
  real SHA-256 path is the one used by FileTransfer and DownloadJob.
- A failed download deletes the partial file; resuming a partial download is
  not implemented.

## Explanation for the instructor defense

The scheduler only decides; it never touches data or the network. That is why
it can be tested alone and reused when real UDP arrives. Failover works by
remembering which sources were tried for each chunk and choosing another
holder, so progress is kept and a chunk fails only when no holder is left.
BlockAssembler makes retries safe because a duplicate block changes nothing.
OutputWriter makes out-of-order arrival safe because each chunk has a fixed
offset, and it refuses file names that could escape the downloads folder.

FileTransfer and DownloadJob follow the same rule. FileTransfer fetches exactly
one chunk from one peer and only reports success or an error; it never decides
who to ask. DownloadJob decides, using the scheduler, and it trusts nothing it
receives: every chunk is checked for size and SHA-256 before it is written, and
the whole file is checked again at the end. A bad source is simply skipped for
that chunk, and a source that crashes has its chunks moved. Late answers from an
abandoned attempt are ignored, and a failed download deletes its partial file,
so a half-finished or wrong file is never mistaken for a real one.
