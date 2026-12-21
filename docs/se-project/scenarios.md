# Use case and activity diagrams

## Use case diagram

A participant uses the local app through a CLI or optional GUI. Remote peer processes take part in networked use cases. The first reachable peer can introduce others, and established peers continue to communicate directly.

```mermaid
flowchart LR
    User["Actor: Local participant"]
    Remote["Actor: Remote peer process"]
    subgraph Boundary["System boundary: Local P2P peer"]
        Host(["Start a peer"])
        Join(["Join using a peer address"])
        List(["List active peers"])
        Chat(["Send and receive group chat"])
        Share(["Share a file"])
        Browse(["Browse the file catalog"])
        Download(["Retrieve a file"])
        Leave(["Leave the group"])
    end
    User --- Host
    User --- Join
    User --- List
    User --- Chat
    User --- Share
    User --- Browse
    User --- Download
    User --- Leave
    Join --- Remote
    Chat --- Remote
    Share --- Remote
    Download --- Remote
    Leave --- Remote
```

## Main peer activity diagram

```mermaid
flowchart TD
    Start((Start)) --> Setup["Open data directory and bind UDP socket"]
    Setup --> Ready{"Setup successful?"}
    Ready -->|No| Error["Report startup error"]
    Ready -->|Yes| Bootstrap{"Bootstrap address supplied?"}
    Bootstrap -->|Yes| Join["Schedule JOIN to the given address"]
    Bootstrap -->|No| Poll
    Join --> Poll["Poll UDP and standard input"]
    Poll --> Dispatch["Process transport traffic and any ready command"]
    Dispatch --> Leaving{"Leaving requested?"}
    Leaving -->|No| Timers["Service JOIN retries, heartbeats, peer expiry, storage, and downloads"]
    Timers --> Poll
    Leaving -->|Yes| Cancel["Cancel unfinished downloads"]
    Cancel --> Leave["Send LEAVE and service transport briefly"]
    Leave --> Stop((Exit))
    Error --> Stop
```

The command handler lists peers or files, submits chat, registers a share, starts a retrieval, or requests departure. Network callbacks route the received messages to the corresponding module.
