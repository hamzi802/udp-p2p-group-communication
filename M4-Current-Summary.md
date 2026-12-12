# M4 work summary: downloads, failover, verification, tests

Owner: M4 (Hamza Yousuf, GitHub `hamzayousuf717-ops`)
Repo: `hamzi802/udp-p2p-group-communication`
Branch: `feature/m4-on-m_udp` (built on M1's `m_udp` plus main)
Pull request: **#62**, from `feature/m4-on-m_udp` into `m_udp`
Last pushed commit when this was written: `11cb819`

## 1. What I built

All code is in `libs/filetransfer/` (namespace `cn::filetransfer`, library
`cn_filetransfer` / alias `cn::filetransfer`). It depends only on `cn::common`
and `cn::hashing`.

| Piece | Job | Where it is |
|---|---|---|
| ChunkScheduler | Chooses which source supplies which chunk, bounds requests in flight, moves a chunk to another holder on failure; `requeue()` puts a chunk back without blaming the source when the local queue is full | merged earlier; `requeue` added in PR #62 |
| BlockAssembler | Collects the numbered blocks of a chunk and rebuilds it, ignoring duplicates and out-of-order blocks | merged earlier |
| OutputWriter | Writes verified chunks at the right offset (index x 16384); rejects unsafe file names | merged earlier |
| Chunk codec (`chunk_messages`) | Encodes/decodes CHUNK_REQUEST (0x50), CHUNK_DATA (0x51), CHUNK_ERROR (0x52); rejects malformed payloads | PR #62 |
| FileTransfer | Implements `IChunkFetcher` over `ITransport`; fetches one chunk from one peer | PR #62 |
| DownloadJob | Downloads a whole file from several sources with verification and failover | PR #62 |
| `scripts/make_fixtures.sh` | Creates 8 reproducible demo files (2 to 8 MiB) plus `SHA256SUMS` | PR #62 |
| `docs/reports/transfer.md` | Report with design, API, packet flow, evidence and honest limits | PR #62 |

### Wire format (big-endian, stream 1, payload at most 1152 bytes)

- CHUNK_REQUEST, 44 bytes: file id (32), request id (8), chunk index (4)
- CHUNK_DATA, 48-byte header plus 1 to 1024 bytes of data: the request fields,
  block index (2), block count (2)
- CHUNK_ERROR, 45 bytes: the request fields plus an error code
  (1 = NotFound, 2 = Busy, 3 = BadRequest)

### FileTransfer behaviour

- Single-threaded and non-blocking.
- Registers the request before sending it.
- 3 second timeout that restarts whenever progress arrives.
- Late data for a finished or abandoned request is ignored.
- A link failure cancels the queued messages for that peer and fails its fetches.
- At most 8 active fetches by default.
- Never calls `set_callbacks`; the application owns the transport callbacks and
  forwards types 0x50-0x52 to `FileTransfer::onMessage`.
- API: `fetch_chunk(source, key, expected_size, completion)`, `onMessage`,
  `onLinkFailed`, `onTimer`, `setStore`.

### DownloadJob behaviour

- `DownloadJob(fetcher, manifest, holders, outputDir, options)`, then
  `start(done)`, `tick()`, `onPeerDown(peerId)`, `cancel()`, `stats()`.
- Asks the scheduler which source gets which chunk, then calls `fetch_chunk`.
- Checks every answer for size and SHA-256 against the manifest before it is
  written. A bad chunk is retried from another source and never reaches the disk.
- If a peer goes down, all its unfinished chunks move to other holders. Late
  answers from an abandoned attempt are ignored.
- If the local fetch queue refuses a request, the chunk is put back without
  blaming the source and retried on `tick()`; after too many refusals in a row
  the job fails with `resource_unavailable_try_again`.
- When every chunk is written, the whole file is hashed and compared with the
  file id. A mismatch fails the job with `bad_message`.
- On any failure the partial file is deleted (plain files only, never a device).
- `done` receives an empty `std::error_code` only if the file is complete and
  its SHA-256 equals the file id. If no holder is left for a chunk, the error is
  `host_unreachable`.
- Supports only 16 KiB chunks (an OutputWriter limit). With another chunk size,
  `start()` returns `invalid_argument` instead of writing a broken file.

## 2. Tests and evidence

Plain CTest, no GoogleTest. Added in PR #62:

- `filetransfer_chunk_messages`
- `filetransfer_file_transfer`
- `filetransfer_download_job`
- scheduler test extended with `requeue`

Result: **19 of 19 tests pass** locally. CI showed a green tick on commit
`ac2482c` (the DownloadJob commit) in PR #62.

DownloadJob has 16 scenarios, using a fake fetcher:

1. happy path with two sources
2. corrupt chunk retried from another source
3. corrupt chunk from every source (fails, no partial file left)
4. wrong chunk size from a source
5. missing chunk: fallback to another source, and failure when it is the only holder
6. full queue: retried, not fatal
7. full queue forever: gives up
8. write failure (disk full, simulated with `/dev/full`)
9. source crash: chunks fail over, stale answers ignored
10. all sources crash
11. wrong final file hash
12. cancel
13. job destroyed before late answers arrive
14. bad setup (wrong holder list, unsafe name, unsupported chunk size, second start)
15. chunk with no holder
16. empty file

During development the tests were also compiled with strict warnings and run
under AddressSanitizer and UBSan, and a deliberate mutation (removing the hash
check) made the corrupt-chunk tests fail, which shows they really check it.

Commands:

    cmake -S . -B build -G Ninja
    cmake --build build --parallel
    ctest --test-dir build --output-on-failure
    ./build/apps/download_demo/download_demo --demo
    ./build/apps/download_demo/download_demo --demo-fail

## 3. Demo fixtures

    scripts/make_fixtures.sh            # writes ./fixtures and fixtures/SHA256SUMS
    (cd fixtures && sha256sum -c SHA256SUMS)

Eight files, all at least 2 MiB, some ending in a partial chunk on purpose
(`+1 byte`, `+12345 bytes`, `16 KiB - 1`). Content is pseudo-random with fixed
seeds, so every computer gets identical files and the same checksums
(first checksum starts `9c2e7eed`, last starts `75c741aa`). `fixtures/` is
ignored by git.

## 4. Git history of this part

- ChunkScheduler, BlockAssembler, OutputWriter, report and demo: merged to main
  earlier (scheduler as PR #56).
- Rebuilt on M1's `m_udp` as `feature/m4-on-m_udp` (the first attempt was backed
  up as `backup/my-skeleton`).
- `ac2482c` Add DownloadJob: whole-file download with failover and verification
- `0479577` Update M4 report with FileTransfer, DownloadJob and real test evidence
- `11cb819` Add fixtures script for the final demo

## 5. Honest limits

- Everything was tested with fake transports and fake sources. Real UDP between
  computers, packet loss and a real killed process are still to be shown.
- On this branch the `peer` app is still a scaffold ("Networking and
  file-sharing features are not implemented yet"). It has no `/get` and does not
  use FileTransfer or DownloadJob. The application wiring belongs to the app
  owner, not to M4.
- DownloadJob supports only 16 KiB chunks. M2/M3's manifests must use that size.
- Resuming a partial download is not implemented; a failed download deletes the
  partial file.
- `download_demo` still uses a simple checksum and in-memory sources.
- On `main` the report is still the older version until `m_udp` is merged there.
- CI needs `libssl-dev` (OpenSSL), otherwise CMake cannot find it.

## 6. What the app owner must wire (sent to Musab and Hamza)

1. Create FileTransfer before FileStore, then call `setStore`.
2. Forward message types 0x50, 0x51, 0x52 to `FileTransfer::onMessage`.
3. Call `onLinkFailed` when a link fails and `onTimer` from the periodic loop.
4. For `/get`: build a DownloadJob with the manifest, the holders from
   `FileStore::confirmed_holders` for every chunk, and an output folder; call
   `start(done)`, then `tick()` from the timer and `onPeerDown(peerId)` when a
   peer leaves.
