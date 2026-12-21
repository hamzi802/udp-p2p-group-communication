# Protocol and application sequence diagrams

## Joining and discovering peers

The transport completes the handshake for each endpoint. The peer directory and file catalog synchronize after a link is established.

```mermaid
sequenceDiagram
    actor User as Participant
    participant J as Joining peer
    participant A as Reachable peer
    participant B as Another peer
    User->>J: Start with bootstrap IP and UDP port
    J->>A: JOIN (stream 0, unreliable)
    A-->>J: WELCOME with 8-byte cookie
    J->>A: HELLO echoing cookie (stream 0, reliable)
    A->>A: Validate cookie and install link
    A-->>J: ACK for HELLO
    J->>A: PEER_LIST_REQUEST
    A-->>J: PEER_LIST_PAGE with active endpoints
    opt Previously unknown peer B is listed
        J->>B: JOIN
        B-->>J: WELCOME
        J->>B: HELLO
        B-->>J: ACK
    end
    Note over J,B: The peers exchange catalog and availability messages over established links.
```

## Group chat with a lost acknowledgment

The transport handles retries and duplicate suppression independently per link. Each recipient displays the first delivery and the sender ID once.

```mermaid
sequenceDiagram
    actor User as Sender
    participant A as Local peer
    participant B as Remote peer B
    participant C as Remote peer C
    User->>A: Enter chat text
    A->>A: Read the active peer directory
    par Link to B
        A->>B: Reliable CHAT on stream 0
        B->>B: Display sender ID and text
        B--xA: ACK is lost
        A->>B: Retransmit the same sequence number
        B->>B: Suppress duplicate delivery
        B-->>A: ACK again
    and Link to C
        A->>C: Reliable CHAT on stream 0
        C->>C: Display sender ID and text
        C-->>A: ACK
    end
```

## Sharing a file and confirming a replica

```mermaid
sequenceDiagram
    actor User as Publisher
    participant A as Publishing peer
    participant B as Selected remote holder
    User->>A: Share a local file
    A->>A: Build manifest and calculate chunk hashes
    A->>A: Store source chunks and plan placement
    A->>B: FILE_ANNOUNCE on stream 0
    A->>B: MANIFEST_PAGE and HAVE_PAGE on stream 1
    B->>B: Assemble manifest and determine needed local chunks
    loop For each assigned chunk available from A
        B->>A: CHUNK_REQUEST on stream 1
        A-->>B: CHUNK_DATA blocks on stream 1
        B->>B: Verify chunk and store it on disk
    end
    B->>A: HAVE_PAGE advertising verified local chunks
    A->>A: Update confirmed holders
```

## Download with source failover

This scenario assumes two known holders for the illustrated chunk. Completed chunks remain in the output after a source fails. An unrecoverable download reports failure and removes its partial output.

```mermaid
sequenceDiagram
    actor User as Requester
    participant D as Downloading peer
    participant A as Original holder
    participant B as Surviving holder
    User->>D: Download file by name or ID
    D->>D: Resolve manifest and confirmed holders
    D->>A: CHUNK_REQUEST for an unfinished chunk
    alt Source answers successfully
        A-->>D: CHUNK_DATA blocks
    else Source leaves or the request fails
        D->>D: Requeue the affected chunk
        opt Surviving holder exists
            D->>B: Request the chunk with a new request ID
            B-->>D: CHUNK_DATA blocks
        end
    end
    alt Every required chunk is verified
        D->>D: Write chunks by offset and verify final SHA-256
        alt Final file hash matches
            D-->>User: Report retrieval success
        else Final file hash fails
            D->>D: Remove invalid output
            D-->>User: Report integrity failure
        end
    else No usable copy remains
        D->>D: Remove partial output
        D-->>User: Report retrieval failure
    end
```
