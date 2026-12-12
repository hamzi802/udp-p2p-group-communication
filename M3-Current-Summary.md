# Beginner guide: hashing, chunks, metadata, and replica placement

This page explains the working storage code for people who have not written code before. The programs were not changed. It covers only the files that are built and that actually contain this behavior: fingerprints, file pieces, the ID card for a file, and the plan for which peers keep copies.

## The idea in one picture

A file is split into small pieces. Each piece gets a fingerprint. The fingerprint of the whole file becomes the file’s ID. The program saves those pieces in a folder, writes an ID card next to them, and calculates which peers should keep which copies. A small command-line tool, `chunk_tool`, lets you try the local half of that on one computer.

```mermaid
flowchart LR
    you["You and a file"] --> tool["chunk_tool"]
    tool --> pieces["Small pieces plus a checklist"]
    pieces --> disk["A folder on this computer"]
    pieces --> plan["A plan: which pretend peers would keep each piece"]
```

## Words used in this project

| Word | Plain meaning |
|---|---|
| Peer | One computer in the storage plan. |
| Hash / checksum | A fingerprint of some bytes. If one byte changes, the fingerprint changes. This code uses SHA-256, which is always 32 bytes long. |
| File ID | The fingerprint of the **whole file**. Storage uses that fingerprint as the file’s name, so two different files cannot share one ID. |
| Chunk / piece | One slice of a file. Normal slices are 16 KiB, which is 16,384 bytes. The last slice can be shorter. |
| Manifest | The file’s ID card: friendly name, total size, how many pieces, and one fingerprint per piece. This is the metadata. |
| Catalog | The list of manifests this computer knows. |
| Placement | The plan that says which peers should keep which pieces. |
| Holder | A peer that really has a piece, and has said so with a checklist. |
| Replica | An extra copy. The plan tries to give every piece **two different** keepers. |
| Interface | A promise. It says what a piece of the program must be able to do, without saying how. |
| Function | A named job. You give it information, it does one task, and it may give an answer back. |
| Class | A blueprint for a thing that holds data and has jobs (functions) attached to it. |

A few more facts that the code enforces:

- Pieces are always 16,384 bytes, except the last piece of a file.
- A file can have at most one million pieces.
- A display name can be at most 512 bytes and cannot contain a hidden zero byte.
- A file ID, once saved, cannot later mean different content.
- With 3 or more peers and 3 or more pieces, the plan avoids giving any one peer every piece.
- With only 2 peers, both peers must keep every piece. That is a known limit, not a bug.
- With 1 peer, there is only one copy.
- The original file you point at is never deleted or edited. Restored files are written somewhere else.

## Files this guide covers

| File | What it does |
|---|---|
| `libs/common/include/common/file_types.hpp` | Shared names for a peer, a piece, and a file’s ID card |
| `libs/common/include/common/transport.hpp` | Shared promise for sending a message to a peer on a chosen stream |
| `libs/common/include/common/storage_interfaces.hpp` | Promises for storing a piece, listing peers, and fetching a missing copy |
| `libs/hashing/include/hashing/sha256.hpp` and `libs/hashing/src/module.cpp` | Fingerprints |
| `libs/filestore/include/filestore/manifest.hpp` and `src/manifest.cpp` | Build and check the ID card |
| `libs/filestore/include/filestore/placement.hpp` and `src/placement.cpp` | Decide which peers keep which copies |
| `libs/filestore/include/filestore/wire.hpp` and `src/wire.cpp` | Pack and unpack metadata messages |
| `libs/filestore/include/filestore/chunk_store.hpp` and `src/chunk_store.cpp` | Save pieces, ID cards, and holder checklists on disk |
| `libs/filestore/include/filestore/file_store.hpp` and `src/file_store.cpp` | Share a file and repair the replica plan |
| `apps/chunk_tool/main.cpp` | Try hashing, storage, and placement on one computer |
| `libs/hashing/tests/test_sha256.cpp` | Checks the fingerprints |
| `libs/filestore/tests/test_filestore.cpp` | Checks chunks, metadata, and replica placement |

## Diagram 1: the classes

A **class diagram** shows the important “things” in this storage code and how they connect. An arrow labeled “is a kind of” means one thing keeps the promise of another. A plain arrow means “uses.”

```mermaid
classDiagram
    direction TB

    class PeerIdentity {
        id
        session
    }
    class ChunkKey {
        file_id
        index
    }
    class FileManifest {
        file_id
        display_name
        file_size
        chunk_size
        chunk_count
        final_chunk_size
        chunk_hashes
    }
    class Digest256 {
        32 fingerprint bytes
    }

    class ITransport {
        <<promise>>
        send(peer, stream, type, payload)
    }
    class IPeerDirectory {
        <<promise>>
        active_peers()
    }
    class IChunkStore {
        <<promise>>
        has_chunk()
        read_chunk()
        put_verified_chunk()
        find_manifest()
    }
    class IChunkFetcher {
        <<promise>>
        fetch_chunk()
    }

    class Sha256 {
        update()
        finish()
    }
    class ChunkStore {
        save pieces and ID cards on disk
    }
    class FileStore {
        share files and talk to other peers
    }
    class PlacementPlan {
        ordered_peers
        chunks
        has_two_distinct_holders
        avoids_a_complete_managed_copy
    }
    class ChunkPlacement {
        chunk_index
        holders
    }
    class ManifestPage {
        one packet of fingerprints
    }
    class HavePage {
        one packet of "I have these pieces"
    }

    FileManifest --> Digest256 : file_id and each piece hash
    ChunkKey --> Digest256 : which file
    FileStore --|> IChunkStore : is a kind of
    ChunkStore --|> IChunkStore : is a kind of
    FileStore --> ChunkStore : saves pieces here
    FileStore --> ITransport : sends messages
    FileStore --> IPeerDirectory : asks who is online
    FileStore --> IChunkFetcher : asks for a missing piece
    FileStore --> PlacementPlan : asks for the keeper plan
    PlacementPlan --> ChunkPlacement : one row per piece
    ChunkPlacement --> PeerIdentity : the keepers
    FileStore --> FileManifest : knows these files
    FileStore --> HavePage : receives checklists
    FileStore --> ManifestPage : receives fingerprints
```

How to read the important boxes:

- **PeerIdentity** is “which computer” plus “which time it started.” Both numbers must match. Zero is not allowed for a real peer inside `FileStore`.
- **FileManifest** is the ID card. The friendly name is for people. Storage uses the fingerprint, never the friendly name, as the folder name.
- **IChunkStore** is the promise for saving and reading pieces. **IPeerDirectory** supplies the peer list the placement plan sorts. **ITransport** carries the metadata messages. **IChunkFetcher** fetches a missing replica. Tests stand in for those three so the storage code can be checked without a live network.
- **ChunkStore** is the filing cabinet on disk.
- **FileStore** is the librarian. It uses the cabinet, tells other peers about files, and asks for missing pieces.
- **PlacementPlan** is the seating chart for pieces.

## Diagram 2: what happens when a file is shared

The class diagram shows the pieces. This second diagram shows the **order of work**, which is the part that is hard to see from class names alone. It follows the real `FileStore.share_file` path. `chunk_tool share` does the first half of this story (fingerprint, save, print a pretend plan) and stops before any network message.

```mermaid
flowchart TD
    start["Someone chooses a file"] --> read["Read the file in 16384-byte slices"]
    read --> finger["Fingerprint the whole file and each slice"]
    finger --> card["Build the ID card, the manifest"]
    card --> check{"Do the numbers agree?"}
    check -->|no| stop["Stop and explain the problem"]
    check -->|yes| save["Save slices under chunk_store, then save the ID card"]
    save --> local["Mark this computer as holding the slices it saved"]
    local --> tell["Tell each online peer: file facts, fingerprint pages, and I-have checklist"]
    tell --> peers["Each peer collects pages until the card is complete"]
    peers --> plan["Every peer builds the same keeper plan from the file ID and the sorted peer list"]
    plan --> need{"Is this peer supposed to keep a slice it does not have?"}
    need -->|yes| ask["Ask a confirmed holder for that slice"]
    ask --> verify{"Does the slice match the fingerprint?"}
    verify -->|no| ask
    verify -->|yes| stored["Save it and tell the group I have it"]
    need -->|no, and replacements already confirmed it| drop["Delete the extra local copy"]
    stored --> done["Two different peers hold each slice, and nobody holds every slice, when the group is large enough"]
    drop --> done
```

Two safety rules in that picture:

1. A slice is saved only after its fingerprint matches the ID card.
2. An extra local copy is deleted only after the peers who are supposed to keep it have confirmed they really have it.

## How a message about a file is split

One metadata message can hold at most **1,152 bytes** of content. A big file’s fingerprint list does not fit in one message, so it is cut into pages:

- A **file announce** carries the ID card without the long fingerprint list.
- A **manifest page** carries up to 34 fingerprints.
- A **have page** carries a compact yes/no checklist, up to 8,192 pieces per page. One bit means “I have this piece.”
- A **catalog request** is empty. It only means “please send me what you know.”

Pages that arrive out of order are held until the set is complete. If a set sits quiet for 30 seconds, it is thrown away. Unfinished fingerprint pages are limited to 64 sets and 64 MiB. Unfinished checklists are limited to 1,024 sets and 16 MiB.

## Where files land on disk

`ChunkStore` creates a folder you choose, then uses three children:

| Folder | What is inside | File names |
|---|---|---|
| `manifests/` | ID cards | the file fingerprint in hex, ending in `.manifest` |
| `chunks/` | the actual slices | one folder per file, then `0.chunk`, `1.chunk`, and so on |
| `holders/` | who said they have which slices | the file fingerprint, ending in `.holders` |

Writes go to a temporary name first and are renamed only when the write finishes. That way a crash is less likely to leave a half-written ID card pretending to be complete. `chunk_tool` puts this cabinet inside `<data-dir>/chunk_store`.

---

# File by file

For every function below:

- **Use** is when the program calls it.
- **Purpose** is the job it exists to do.
- **Extra** is behavior that is easy to miss.

## `libs/common/include/common/file_types.hpp`

The shared vocabulary. Again, the jobs are tiny comparison functions on the data, not a separate program.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `PeerId` | Everywhere a peer is numbered | A 32-bit number naming one peer | It is a nickname for a standard integer, not a class |
| `Digest256` | Hashes | Exactly 32 bytes | SHA-256 always has this length |
| `FileId` | File identity | The same 32 bytes, used as the file’s ID | Equal content produces the same ID |
| `Bytes` | Messages and slices | A list of raw bytes that can grow | |
| `PeerIdentity` | Placement and metadata | Holds `id` and `session` | Two runs of the same peer are different if the session number differs |
| `operator==` for `PeerIdentity` | Comparing peers | True only when both numbers match | |
| `operator!=` for `PeerIdentity` | Comparing peers | The opposite of `==` | |
| `operator<` for `PeerIdentity` | Sorting | Peer number first, then session | Lets lists stay in a stable order |
| `ChunkKey` | Naming one slice | File ID plus piece number | Piece 0 is the start of the file |
| `operator==`, `operator!=`, `operator<` for `ChunkKey` | Comparing or sorting slices | Match or order by file, then by piece number | |
| `FileManifest` | The ID card | Stores the fields listed in the class diagram | `display_name` must never be used as a disk path |
| `message_type::catalog_request` | Network type byte `0x30` | “Send me your file list” | |
| `message_type::file_announce` | Type byte `0x31` | “Here are the basic facts about one file” | Does not include every fingerprint |
| `message_type::manifest_page` | Type byte `0x32` | “Here is one page of fingerprints” | |
| `message_type::have_page` | Type byte `0x33` | “Here is one page of my yes/no checklist” | |

## `libs/common/include/common/transport.hpp`

The shared promise for sending a message over an established peer link. M1 implements the network behavior; M3 chooses the stream that matches each message type.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `SendResult` | Answer from sending | Says whether the message was accepted into the transport | `ok` means queued, not that the other peer saved a chunk |
| `ITransport` destructor | Cleanup | Allows safe cleanup through the shared interface | |
| `ITransport::send` | `FileStore` sending metadata | Queues one message to a peer ID on a chosen stream | M3 uses stream 0 for catalog requests and file announcements, and stream 1 for manifest and HAVE pages. A non-`ok` result means the message was not queued and can be retried later |

## `libs/common/include/common/storage_interfaces.hpp`

The storage and membership promises the chunk cabinet and librarian rely on. The transport promise lives separately in `transport.hpp`. `ChunkStore` and `FileStore` keep the piece-storage promise. `FileStore` also asks for the peer list and for a missing replica.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `ChunkFetchResult` | Answer from a download | Either an error, or the downloaded bytes | An empty error means success |
| `IPeerDirectory` destructor | Cleanup | Same cleanup idea for the peer list | |
| `IPeerDirectory::active_peers` | Deciding who is online | Returns connected peer IDs with their session values | The caller adds itself when it needs the full group |
| `IChunkStore` destructor | Cleanup | Cleanup for anything that stores slices | |
| `IChunkStore::has_chunk` | “Do we have it?” | True when that slice is stored | |
| `IChunkStore::read_chunk` | Reading a slice | Copies the bytes into `output`, or returns an error | Callers must not trust bytes if an error is returned |
| `IChunkStore::put_verified_chunk` | Saving a slice | Saves bytes only when they match the expected fingerprint | The name says “verified” because the check happens inside |
| `IChunkStore::find_manifest` | Looking up an ID card | Returns the card, or “nothing” if unknown | |
| `IChunkFetcher::Completion` | Callback type | The function that will be called when a download finishes | |
| `IChunkFetcher` destructor | Cleanup | Cleanup for the downloader | |
| `IChunkFetcher::fetch_chunk` | Repairing a missing slice | Queues a download from one peer | Returns false only when it could not queue, for example because the queue is full. Then the completion function is not called. A queued request finishes later, exactly once |

## `libs/hashing/include/hashing/sha256.hpp` and `libs/hashing/src/module.cpp`

The header declares the hashing tools. `module.cpp` is the file that implements them. There is a private helper, `Sha256::Impl`, that holds the OpenSSL calculator so the rest of the project does not have to know OpenSSL’s details.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `Sha256::Sha256` | Starting a fingerprint | Creates a fresh calculator | Fails immediately if OpenSSL cannot start SHA-256 |
| `Sha256::~Sha256` | End of the object’s life | Releases the calculator | |
| Move constructor and move assignment | Handing a calculator to another object | Transfers ownership | Copying is forbidden, so two objects cannot share one half-finished fingerprint |
| `Sha256::update` (raw bytes) | Adding data in chunks | Folds more bytes into the running fingerprint | Refuses a null pointer if the size is not zero. Refuses more data after `finish` |
| `Sha256::update` (text) | Hashing text | Sends the characters to the raw-byte version | |
| `Sha256::update` (byte list) | Hashing a `Bytes` list | Sends that list to the raw-byte version | |
| `Sha256::finish` | Getting the answer | Returns the 32-byte fingerprint | Can be called only once |
| `sha256` (text) | One-shot text hash | Update then finish | |
| `sha256` (bytes) | One-shot byte hash | Update then finish | |
| `sha256_file` | Hashing a file on disk | Reads the file in 64 KiB blocks and returns its fingerprint | If you pass a size pointer, it also writes how many bytes were read. Does not change the file. Stops if the file cannot be opened or a read fails |
| `to_hex` | Printing a fingerprint | Turns 32 bytes into 64 lowercase hex characters | Hex is 0–9 and a–f, so people can read and copy the ID |
| `from_hex` | Reading a fingerprint someone typed | Turns 64 hex characters back into 32 bytes | Accepts upper or lower case. Rejects the wrong length and any character that is not hex |

`Sha256::Impl` constructor prepares OpenSSL. Its destructor frees that memory. Those two are not called by name from other files.

## `libs/filestore/include/filestore/manifest.hpp` and `libs/filestore/src/manifest.cpp`

Rules for building and checking an ID card.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `default_chunk_size` | Every split | The number 16384 | Other sizes are rejected |
| `max_chunk_count` | Safety cap | One million pieces | Stops a bad card from asking for a huge list |
| `max_display_name_bytes` | Name cap | 512 bytes | |
| `contains_nul` (private) | Name checks | True if the name contains a zero byte | Hidden inside this file |
| `build_manifest` | Starting a share | Reads a file once, fingerprints the whole file and every slice, and returns the ID card | Uses the file’s own name if you do not give a display name. Does not write the managed store. Does not edit the source file |
| `validate_manifest` | Before save, plan, or send | Rejects cards whose size, piece count, last-piece length, name, or fingerprint list do not agree | `require_hashes` false allows a card that has not received its fingerprint pages yet, which is how an announcement is checked |
| `expected_chunk_size` | Reading or writing one slice | Returns 16384, or the shorter size if this is the last slice | Throws if the piece number is past the end |

## `libs/filestore/include/filestore/placement.hpp` and `libs/filestore/src/placement.cpp`

The seating chart. Every peer who has the same file card and the same peer list gets the **same** chart, because the math does not use random numbers.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `ChunkPlacement` | One row of the chart | Piece number plus the peers who should keep it | Usually two peers |
| `PlacementPlan` | The whole chart | Sorted peers, one row per piece, and two yes/no facts | `has_two_distinct_holders` needs at least two peers. `avoids_a_complete_managed_copy` needs at least three peers and three pieces |
| `make_placement_plan` | Whenever the group or file is known | Sorts peers by ID, then walks around the circle | The starting seat comes from the first 8 bytes of the file ID, so different files start at different seats. Duplicate peer IDs are rejected. Zero peers produces an empty assignment list. The chart is a wish. It is not proof that those peers already stored the bytes |

The walk is: for piece number `c`, keeper 1 is seat `(start + c)` and keeper 2 is the next seat, wrapping around at the end of the peer list.

## `libs/filestore/include/filestore/wire.hpp` and `libs/filestore/src/wire.cpp`

How storage facts are packed into bytes that could later ride inside a network message. Private helpers `Writer` and `Reader` add and remove numbers in a fixed byte order and refuse messages that are cut off, too long, or have leftover bytes. `has_nul` and `page_count_for` are private helpers for names and page counts.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `max_payload_size` | Every encoded message | 1152-byte cap | Encode and decode both enforce it |
| `manifest_hashes_per_page` | Fingerprint pages | 34 hashes per page | Chosen so a page stays under the cap |
| `have_bits_per_page` | Checklists | 8192 pieces per page | |
| `ProtocolError` | Bad network data | An error whose text explains what was wrong | Callers can catch this separately from disk errors |
| `ManifestPage` | One fingerprint packet | File, page number, page count, first piece, and the hashes | |
| `HavePage` | One checklist packet | File, version number, page position, bit count, and the bit list | Version `generation` must not be zero |
| `encode_catalog_request` | Asking for a catalog | Returns an empty byte list | The message type, not the bytes, says what it is |
| `decode_catalog_request` | Receiving that ask | Accepts only an empty list | |
| `encode_file_announce` | Sending basic file facts | Packs ID, sizes, and display name | Checks the card first. Does not pack the long hash list |
| `decode_file_announce` | Receiving those facts | Unpacks and checks them | Rejects a bad name or numbers that disagree |
| `make_manifest_pages` | Before sending hashes | Splits the hash list into pages | Requires a full, valid hash list |
| `encode_manifest_page` | Sending one hash page | Packs one `ManifestPage` | Rejects inconsistent page numbers |
| `decode_manifest_page` | Receiving one hash page | Unpacks and checks bounds | |
| `make_have_pages` | Before sending a checklist | Turns a yes/no list into bit pages | A 1 in the input list becomes a set bit |
| `encode_have_page` | Sending one checklist page | Packs one `HavePage` | Unused bits at the end of the last byte must be zero |
| `decode_have_page` | Receiving one checklist page | Unpacks and checks the same rules | |
| `have_page_contains` | Reading one answer | True if this page says the peer has that piece | False if the piece is outside this page |

## `libs/filestore/include/filestore/chunk_store.hpp` and `libs/filestore/src/chunk_store.cpp`

The filing cabinet. It keeps the promise `IChunkStore`, and it also saves manifests, holder tables, and whole files.

Private helpers in the `.cpp` file, used only while reading and writing the cabinet:

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `BinaryWriter::raw`, `u16`, `u32`, `u64` | Building a save file | Append bytes or a number, high byte first | |
| `BinaryReader::raw`, `u16`, `u32`, `u64`, `text`, `bytes`, `finish` | Reading a save file | Pull those fields back out | `finish` fails if extra bytes remain. Reading past the end fails |
| `encode_manifest` | Saving an ID card | Bytes that start with the letters `CNMF` and version 1 | Refuses an invalid card |
| `decode_manifest` | Loading an ID card | Turns those bytes back into a `FileManifest` | Rejects the wrong marker, wrong version, bad name, or extra bytes |
| `read_all` | Any full-file read | Reads a whole small file into memory | Refuses files over the caller’s maximum |
| `write_file` | Direct write | Creates or replaces a file with the given bytes | |
| `write_atomic` | Safe publish | Writes a temp file, then renames it | Deletes the temp file if anything fails |
| `error` | Returning failures | Turns a simple error name into the standard error type | |

Public cabinet functions:

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `ChunkStore` constructor | Opening storage | Remembers the folder and creates `chunks/` and `manifests/` | The folder path cannot be empty. It is stored as a full path. `holders/` is created when a holder file is first saved |
| `root` | Inspecting the folder | Returns the chosen top folder | |
| `manifest_path` | Private path builder | `manifests/<hex-id>.manifest` | |
| `holders_path` | Private path builder | `holders/<hex-id>.holders` | |
| `chunk_directory` | Private path builder | `chunks/<hex-id>/` | |
| `chunk_path` | Private path builder | that folder plus `<index>.chunk` | |
| `save_manifest` | After a card is trusted | Writes the ID card | If a card for that ID already exists, it must be identical. A different card for the same ID is refused |
| `load_manifest` | Private load | Reads and checks one card | The ID inside the file must match the ID in the file name |
| `find_manifest` | Public lookup | The card, or nothing if the file is absent | |
| `load_manifests` | Catalog listing | Every `.manifest` file in the folder | |
| `save_confirmed_holders` | After checklists change | Writes who has what, marker `CNHR` version 1 | At most 1024 peer sessions. Each checklist must have one entry per piece |
| `load_confirmed_holders` | Startup and reload | Reads that table back | Missing file means “nobody recorded.” Rejects bad markers, mismatched file IDs, duplicate peers, and padding bits that are not zero |
| `store_file` | Putting a source file into the cabinet | Re-reads the source, checks every slice and the whole-file fingerprint, then publishes the slices | If the source changed after the card was built, nothing is kept. New files are renamed into place as a folder. If slices already exist, only damaged or missing ones are replaced. The card is saved after the slices |
| `has_chunk` | Quick existence check | True if that slice path is a normal file | Does not hash the bytes. `read_chunk` is the trust check |
| `read_chunk` | Getting slice bytes | Loads the slice and checks length and fingerprint | `illegal_byte_sequence` means damaged. `no_such_file_or_directory` means missing. Other problems become an I/O error |
| `put_verified_chunk` | Saving one downloaded slice | Checks length and fingerprint, then atomic-writes | Refuses a piece number past the end. The manifest must already be saved |
| `local_presence` | “Which slices do I really have?” | A list of 1 and 0, one per piece | A 1 means `read_chunk` succeeded, so damaged files count as absent |
| `erase_chunk` | Dropping one slice | Deletes that `.chunk` file | Success if it was removed. Not-found if it was already gone |

## `libs/filestore/include/filestore/file_store.hpp` and `libs/filestore/src/file_store.cpp`

The librarian. This is the largest file. The class you call is `FileStore`. Almost all of the thinking lives in a hidden inner object, `FileStore::Impl`, so the header stays short.

Data you will see on the public class:

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `StorageEventKind` | Event labels | Names what happened: card received, checklist received, slice verified, copy repaired, slice removed, not enough peers, copy unavailable, transfer queue full, send failed, bad message, timed-out pages, storage error | |
| `StorageEvent` | One event | Kind, file, optional piece, optional peer, and a sentence | |
| `SendFailure` | One message that did not queue | Peer, message type, and the `SendResult` | |
| `SyncReport` | Summary of a sync | How many messages queued, and the failures | `complete()` is true when there are no failures |
| `MessageDisposition` | What happened to an incoming message | `handled`, `ignored`, or `malformed` | |
| `EventHandler` | Your listener | A function `FileStore` calls when something happens | It should only log or queue work. It must not call back into `FileStore` |

Public `FileStore` functions. Each one forwards to the hidden object:

| Name | Use | Purpose | Extra |
|---|---|---|---|
| Constructor | Creating the librarian | Needs a data folder, this peer’s identity, a transport, a peer list, a fetcher, and an optional listener | Identity numbers cannot be zero. Loads cards already on disk and fixes the local checklist if disk and the saved checklist disagree. Opens `data-directory/chunk_store` |
| Destructor | Cleanup | Drops the hidden state | |
| Move constructor and move assignment | Transferring a store | The new object owns the state; the old one is empty | Queries on a moved-from store return empty results or an error, depending on the function |
| Copy | Not allowed | Two librarians must not share one hidden state by accident | |
| `share_file` | Publishing a local file | Builds the card, stores slices, updates the local checklist, tells online peers, then reconciles | Returns the card. The source file stays untouched |
| `synchronize_with_peer` | Catching up with one peer | Sends “send me your catalog” and also sends our catalog | Refuses an invalid peer and refuses syncing with yourself |
| `on_peer_joined` | A peer connects | Syncs with them, then reconciles every file | |
| `on_peer_left` | A peer disconnects | Drops their checklists and unfinished pages, then reconciles | |
| `on_message` | A storage message arrives | Decodes it and updates state | Ignored if the sender is not active. Bad bytes become `malformed` plus an event, instead of crashing the program |
| `retry_pending` | After a full download queue | Runs reconcile again | |
| `recheck_placements` | Same as retry | Calls `retry_pending` | |
| `on_timer` | A periodic tick from the app | Drops page sets idle for 30 seconds, then reconciles | The app is supposed to call this. Nothing calls it automatically yet |
| `catalog` | Listing known files | Returns every in-memory ID card | |
| `placement_for` | Asking for the current chart | Builds a plan from the card and current peers | Error if the store was moved-from, or the file is unknown |
| `confirmed_holders` | “Who really has this slice?” | Active peers whose checklist says yes | Empty if the file or piece is unknown. This is confirmation, not merely the wish-list from the plan |
| `has_chunk` | Local existence | Asks the cabinet | False if the store was moved-from |
| `read_chunk` | Local read | Asks the cabinet | If the slice is missing or damaged, this computer withdraws its “I have it” claim and tells peers |
| `put_verified_chunk` | Local save of one slice | Asks the cabinet, then marks the checklist and tells peers | |
| `find_manifest` | Lookup | Memory first, then disk | |

Hidden helpers inside `FileStore::Impl`. You do not call these from other files. They are listed so the team can find them while reading `file_store.cpp`.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `pages_for` | Counting pages | Rounds up a count divided by page size | Zero items means zero pages |
| `same_header` | Comparing cards | True when ID, name, and sizes match | Does not compare the hash list |
| `valid_peer` | Filtering peers | True when both id and session are nonzero | |
| `absolute_data_directory` | Startup | Turns the folder into a full path | Rejects an empty path |
| `FileRecord` | One known file | The card, holder checklists, and whether a “not enough peers” warning was already sent | |
| `ManifestAssembly` | Unfinished fingerprint pages | Header, pages, memory used, last touch time | |
| `HaveAssembly` | Unfinished checklist pages | Version, pages, memory used, last touch time | A newer version replaces an older unfinished one |
| `emit` | Reporting events | Calls the listener | If the listener throws, the error is swallowed so logging cannot break storage |
| `active_peers` | Building the group | Remote peers plus this computer, sorted, duplicates removed | Errors if one peer ID appears as two different sessions |
| `is_active` | Membership check | This computer is always active. Others must be in the directory | |
| `send_message` | One send | Calls shared `send` with the stream assigned to the message type and records success or failure | Failure also emits `send_failed` |
| `merge` | Combining reports | Adds counts and failure lists | |
| `send_local_have` | Telling one peer our checklist | Sends every have-page | Does nothing if we have no checklist yet |
| `send_file` | Telling one peer about one file | Announce, then fingerprint pages, then our checklist | |
| `send_catalog` | Telling one peer about every file | Calls `send_file` in a loop | |
| `sync_peer` | Full exchange with one peer | Catalog request plus our catalog | |
| `update_local_bitmap` | Changing our checklist | Saves a new version number if the yes/no list changed | Returns false if nothing changed. Errors if the version counter cannot grow anymore |
| `broadcast_local_have` | After our checklist changes | Sends it to every other valid peer | |
| `holders_for` | Confirmed keepers of one slice | Active peers whose bit is set | Sorted by peer ID |
| `available_sources` | Who to download from | Confirmed holders except ourselves, skipping peers that failed in the last 5 seconds | |
| `set_unavailable` | No source | Emits `replica_unavailable` once per slice until it is repaired | |
| `fetch_complete` | Download finished | On success, verifies, stores, updates the checklist, tells peers, reconciles. On failure, waits 5 seconds before retrying that peer and tries another | |
| `schedule_chunk` | Needing a slice | Asks the fetcher once | If the queue is full, emits `transfer_queue_full` once and leaves the retry to the timer |
| `holder_confirmed` | Before deleting our extra copy | True when that peer is active and its checklist says yes | |
| `reconcile_record` | One file’s repair pass | Drops offline peers, warns if the plan is degraded, downloads slices we should hold, deletes slices we should not hold only after replacements confirm them | |
| `reconcile_all` | Every file | Calls `reconcile_record` | |
| `persist_record` | Saving checklists | Writes the holder table for that file | |
| `try_finish_manifest` | Enough fingerprint pages | Builds the full card, saves it if new, refuses a card that disagrees with one already stored, then reconciles | Also tries to finish checklists that were waiting for this card |
| `accept_announce` | A file-announce arrived | Starts or updates an assembly, or replies with our checklist if we already know the file | Caps unfinished manifests at 64 |
| `accept_manifest_page` | A fingerprint page arrived | Stores it if new and consistent | Duplicate matching pages are fine. Conflicting duplicates are errors. Memory cap is 64 MiB |
| `accept_have_page` | A checklist page arrived | Collects pages for one version | Older versions are ignored. Same version with different bits is an error |
| `try_finish_have` | Enough checklist pages | Records that peer’s full yes/no list and reconciles | |
| `handle_message` | Inside `on_message` | Switches on the four storage message types | Any other type is an error |
| `update_single_local_chunk` | One local slice appeared or vanished | Updates our checklist and reconciles | |
| `share` | Inside `share_file` | The actual share steps | |
| `peer_left` | Inside `on_peer_left` | Forgets that peer’s state | |
| `expire_incomplete_assemblies` | Inside `on_timer` | Drops assemblies with no activity for 30 seconds | Emits `assembly_expired` |

## `apps/chunk_tool/main.cpp`

The working local demo. Helpers in this file are private to the tool.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `Arguments` | Parsed command line | Holds plain words, named options, and whether `--force` was set | |
| `parse_arguments` | After the command word | Reads `--force`, `--name value` pairs, and leftover words | Rejects a missing value and a repeated option |
| `required` | Commands that need an option | Returns that option’s text | Errors if it is missing or empty |
| `validate_options` | Before doing work | Rejects options the command does not allow | `--force` is allowed only for rebuild |
| `parse_peers` | `share --peers` | Splits `A,B,C,D` into names and stable pretend identities | Names must be 1–32 bytes, unique, and without spaces. The peer number is taken from the name’s fingerprint. A hash collision is rejected. Default peers are A, B, C, D. These peers are labels for the printed plan only |
| `print_help` | `--help` or no command | Prints the three commands | |
| `print_manifest` | After share or in the catalog | Prints ID, name, sizes, and piece counts | The ID is hex |
| `share_file` | Command `share` | Builds the card, stores slices under `<data-dir>/chunk_store`, prints the pretend placement | Does not contact a network. Warns if the peer count cannot avoid a complete copy, and if a slice has only one target. Says clearly that remote placement is not confirmed |
| `rebuild_file` | Command `rebuild` | Stitches saved slices into `--output` | Needs a 64-digit file ID. Refuses to overwrite an existing file unless `--force` is set. Refuses if the output is a folder. Writes a temporary file, checks the whole-file fingerprint, then renames. Deletes the temp file if anything fails |
| `print_catalog` | Command `catalog` | Lists every saved card and how many slices verify | Prints “catalog is empty” when there are none |
| `main` | Starting `chunk_tool` | Version, help, or one of share / rebuild / catalog | Failures print `chunk_tool: ...` and return 2 |

Example, from the project README:

```bash
./build/apps/chunk_tool/chunk_tool share sample.bin --data-dir run/m3 --peers A,B,C,D
./build/apps/chunk_tool/chunk_tool catalog --data-dir run/m3
./build/apps/chunk_tool/chunk_tool rebuild <file-id> --data-dir run/m3 --output downloads/sample.bin
```

## `libs/hashing/tests/test_sha256.cpp`

A checker, not part of the product. It compares results with published SHA-256 answers.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `require` | Every check | Stops the test with a message if the condition is false | |
| `TemporaryFile` | File-hash check | Makes a scratch file and deletes it afterward | |
| `main` | Running the test | Checks empty input, the word “abc”, hashing in pieces, hex upper/lower case, bad hex, and a file that contains a zero byte | Prints `hashing behavioral checks passed` on success |

## `libs/filestore/tests/test_filestore.cpp`

A checker that uses fake peers instead of the network. The fakes are small classes that keep the promises from `storage_interfaces.hpp`.

| Name | Use | Purpose | Extra |
|---|---|---|---|
| `require` | Every check | Stops with a message if something is wrong | |
| `require_throws` | Expected failures | Passes only if the action throws | |
| `TemporaryDirectory` | Scratch disk | Creates a temp folder and deletes it at the end | |
| `make_content` | Test bytes | Builds a predictable pattern of a given length | |
| `write_bytes` | Test files | Writes those bytes to disk | |
| `chunk_from` | Slicing test bytes | Returns one 16384-byte window | The last window can be shorter |
| `synthetic_manifest` | Fake cards | Builds a valid card without reading a real file | Used when a test needs many pieces |
| `test_manifest_and_chunk_store` | Scenario | Empty file, exact one-slice file, save, reload, damaged bytes, unsafe names | |
| `test_wire_and_placement` | Scenario | Encode/decode and the two-peer placement warning | |
| `SentMessage` | Fake network mail | Target peer ID, stream, type, and bytes | |
| `FakeTransport::send` | Pretend metadata delivery | Remembers the message and says ok | Tests check that the M3 message used its assigned stream |
| `FakePeers::active_peers` | The peer list for a placement plan | Returns whatever list the test set | |
| `FakeFetcher::fetch_chunk` | Instead of a downloader | Queues the request, or returns false if the test set the queue to full | |
| `FakeFetcher::take_next` | Test driver | Hands the oldest queued download back to the test | |
| `test_large_metadata_and_atomic_have_assembly` | Scenario | Many pages, and a checklist that is not trusted until every page arrives | |
| `test_peer_exchange_and_repair` | Scenario | Peers exchange cards and repair a missing slice | |
| `test_degraded_and_unavailable_events` | Scenario | Too few peers, and a slice with nobody to ask | |
| `SimulatedPeer` | One pretend computer | Identity plus fake transport, peer list, fetcher, and a real `FileStore` | |
| `find_simulated_peer` | Looking up a pretend computer | Finds it by identity | |
| `drive_simulated_network` | Letting the fakes talk | Delivers queued messages and completes queued downloads until the work stops | Gives up if they stop making progress or loop too long |
| `require_distribution_invariants` | The success rule | Every active peer knows the file, nobody holds every slice, every slice has exactly two holders, and those holders match both the plan and the confirmed list | Needs at least three active peers |
| `test_four_peer_distribution_and_publisher_departure` | The big scenario | Shares a 2 MiB file (128 slices) across four peers, adds a fifth while its queue is full, retries, then removes the original publisher | Old copies must survive until the new keeper has really stored the slice |
| `main` | Running the file | Runs the scenarios above in one temp folder | Prints `filestore behavioral checks passed` on success |

`chunk_tool` fingerprints a file, stores the pieces, lists the catalog, rebuilds the file, and prints a placement plan for the peer labels you give it. `FileStore` does the same storage work and also exchanges metadata and repairs replicas. The filestore test supplies stand-in peers so that repair can be checked on one computer.
