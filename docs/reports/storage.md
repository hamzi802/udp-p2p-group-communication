# M3: storage, chunks, and placement

## Responsibility

M3 identifies file contents, splits files into fixed-size chunks, checks and saves those chunks, chooses replica holders, and exchanges file metadata. It does not implement UDP, the peer handshake, chat, or the transfer scheduler.

The storage code has working implementations for SHA-256, manifests, local chunk storage, deterministic placement, metadata page encoding, `FileStore` coordination, and the `chunk_tool` demonstration. The tests cover local storage and a simulated network built from fake transport and download services. The simulation does not establish real peer connections or send UDP packets.

## How a file is handled

`build_manifest` reads a source file in 16 KiB pieces and calculates a SHA-256 fingerprint for the whole file and for every piece. The whole-file fingerprint becomes the file ID. `ChunkStore::store_file` reads the source again, checks each piece and the complete file, and only then publishes the stored pieces and manifest. It leaves the user's source file untouched.

Each peer builds the same placement plan from the file ID and sorted peer IDs. The plan assigns two different peers to each chunk when there are enough peers. A peer downloads a missing assigned chunk through the fetcher, checks it against the manifest, saves it, and then advertises that it has the chunk. A previous copy is kept until replacement holders confirm their verified storage. When a source disappears, M3 tries another confirmed holder and reports a chunk unavailable if no usable holder remains.

## Metadata and storage limits

The metadata messages are `CATALOG_REQUEST` (0x30), `FILE_ANNOUNCE` (0x31), `MANIFEST_PAGE` (0x32), and `HAVE_PAGE` (0x33). A payload is limited to 1,152 bytes. Announcements and catalog requests belong on stream 0; manifest and HAVE pages belong on stream 1. Manifest pages carry up to 34 chunk hashes. HAVE pages carry up to 8,192 chunk-presence bits.

Manifests allow at most 1,000,000 chunks and display names of at most 512 bytes. Incomplete manifest and HAVE page sets have memory limits and expire after 30 seconds without activity. Display names are never used as storage paths. Metadata and chunk writes use temporary files or folders and are published only after the write and validation finish.

With one active peer, two distinct copies are impossible. With two peers, both must keep every chunk to make two copies. The code reports these degraded placements. With enough peers and chunks, it spreads the managed copies so no peer is assigned the whole managed file.

## Integration alignment

M3 now uses the shared `cn::ITransport::send(peer, stream, type, payload)` shape and selects the stream from the message type:

- Stream 0 for `CATALOG_REQUEST` and `FILE_ANNOUNCE`.
- Stream 1 for `MANIFEST_PAGE` and `HAVE_PAGE`.

The duplicate transport declaration has been removed from the storage interfaces; those interfaces now hold only the peer-directory, chunk-store, and chunk-fetcher promises. The M3 fake transport records the peer ID, stream, type, and payload, and the simulated-network test checks the stream mapping for every message. Because the cleaned copy no longer contained M1's original transport header, the restored declaration follows the method signature in the audit; its aliases and result enum still need comparison with M1's original header before the branches are merged.

M3 also stores a `PeerIdentity` made from a peer ID and a non-zero session value. The transport send operation uses only the peer ID, while `IPeerDirectory` and `FileStore::on_message` use the full identity. M2 must supply the negotiated remote session (or an agreed non-zero link-incarnation value) whenever it builds these identities. A locally invented value must not be used for remote holders.

The working copy had been filtered to retain the storage, hashing, and application folders. The small shared type and interface headers needed by M3 have now been restored under `libs/common`; this adds declarations only, not an M1 transport implementation. CMake now adds only module and application targets that exist in this filtered copy, so M3 can be built separately. The peer app and real UDP integration remain unavailable until the removed M1, M2, and M4 modules are restored. M2 must also provide real session identities as described above.

## Verification record

The current filtered copy configured and built with CMake, GCC 15.2, Ninja, and OpenSSL 3.5.5. The build produced the hashing and filestore libraries, `chunk_tool`, and both test executables. CTest passed `hashing_behavior` and `filestore_behavior` (2/2); the fake-network test checks stream 0 for catalog/announce messages and stream 1 for manifest/HAVE pages. Earlier project-wide test results predate the filtered copy. These checks do not demonstrate real UDP integration or verify M2's session handoff.
