# Package, class, and object diagrams

## Package dependencies

The arrows point from each CMake source package to a package it depends on. This view shows the direct internal dependencies of the CLI and its libraries.

```mermaid
flowchart TD
    App["apps/peer: peer CLI"]
    subgraph Libraries["libs"]
        RUDP["rudp"]
        Member["membership"]
        Chat["chat"]
        Store["filestore"]
        Transfer["filetransfer"]
        Hash["hashing"]
        Common["common: shared interfaces and types"]
    end
    App --> RUDP & Member & Chat & Store & Transfer & Common
    Chat --> Member & Common
    Member --> Common
    RUDP --> Common
    Store --> Hash & Common
    Transfer --> Hash & Common
    Hash --> Common
    Hash --> OpenSSL["OpenSSL Crypto"]
```

## Core class diagram

The diagram shows selected implemented classes and interfaces. Composition indicates ownership. Dashed dependency arrows indicate that a class uses a service through its interface.

```mermaid
classDiagram
    direction TB
    class PeerApp {
        +run() int
        -on_link_established(peer)
        -on_link_failed(peer, reason)
    }
    class ReliableTransport {
        +pollOnce()
    }
    class PeerDirectory {
        +active_peers()
        +find_peer(id)
        +record_heartbeat(id, counter, now)
    }
    class FileStore {
        +share_file(path)
        +catalog()
    }
    class ChunkStore
    class FileTransfer {
        +fetch_chunk(source, key, expected_size, completion)
    }
    class DownloadJob {
        +start(callback)
        +onPeerDown(id)
        +cancel()
    }
    class ChunkScheduler
    class OutputWriter
    class DownloadFetcher
    class StoragePeerDirectory
    class ITransport {
        <<interface>>
    }
    class IPeerDirectory {
        <<interface>>
    }
    class IStoragePeerDirectory {
        <<interface>>
    }
    class IChunkFetcher {
        <<interface>>
    }
    class IChunkStore {
        <<interface>>
    }

    PeerApp *-- ReliableTransport
    PeerApp *-- PeerDirectory
    PeerApp *-- FileStore
    PeerApp *-- FileTransfer
    PeerApp *-- "0..*" DownloadJob
    PeerApp *-- DownloadFetcher
    PeerApp *-- StoragePeerDirectory
    ReliableTransport ..|> ITransport
    PeerDirectory ..|> IPeerDirectory
    StoragePeerDirectory ..|> IStoragePeerDirectory
    StoragePeerDirectory --> PeerDirectory
    FileStore ..|> IChunkStore
    ChunkStore ..|> IChunkStore
    FileTransfer ..|> IChunkFetcher
    DownloadFetcher ..|> IChunkFetcher
    DownloadFetcher --> FileStore
    DownloadFetcher ..> IChunkFetcher : delegates remote fetches
    FileStore *-- ChunkStore
    FileStore ..> IStoragePeerDirectory
    FileStore ..> IChunkFetcher
    FileStore ..> ITransport
    FileTransfer ..> ITransport
    FileTransfer ..> IChunkStore
    DownloadJob *-- ChunkScheduler
    DownloadJob *-- OutputWriter
    DownloadJob ..> IChunkFetcher
```

## Object snapshot of chunk placement

This example represents one file with three chunks after all intended replicas have been confirmed. It assumes sorted peers A, B, and C and a starting offset of zero. Each managed chunk has two holders. Original files and retrieved outputs are stored separately.

```mermaid
flowchart LR
    Manifest["example : FileManifest<br/>chunk_count = 3"]
    C0["piece0 : ChunkKey<br/>index = 0"]
    C1["piece1 : ChunkKey<br/>index = 1"]
    C2["piece2 : ChunkKey<br/>index = 2"]
    A["alpha : PeerIdentity"]
    B["bravo : PeerIdentity"]
    C["charlie : PeerIdentity"]
    Manifest --> C0 & C1 & C2
    C0 --> A & B
    C1 --> B & C
    C2 --> C & A
```
