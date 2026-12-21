# State machines

## Peer link lifecycle

These states describe one peer's view of a remote link. Bootstrap in progress is an application-level phase. The transport's installed links are alive or failed.

```mermaid
stateDiagram-v2
    state "No established link" as NoLink
    state "Handshake pending" as Joining
    state "Link alive" as Alive
    state "Link failed or removed" as Failed

    [*] --> NoLink
    NoLink --> Joining: Local JOIN or inbound JOIN
    Joining --> Joining: Retry while pending
    Joining --> NoLink: Handshake attempt expires
    Joining --> Alive: Valid WELCOME on joiner or HELLO on responder
    Alive --> Alive: Exchange traffic and refresh membership
    Alive --> Failed: LEAVE, heartbeat expiry, or transport failure
    Failed --> Joining: Start a fresh handshake
    Failed --> [*]: Stop tracking peer
```

## Download job lifecycle

This view uses the four states in `DownloadJob`. Invalid startup arguments produce a start error while the job remains idle. Cancellation for a running job follows the failure path.

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Idle: Reject invalid setup
    Idle --> Running: Validate setup and open output
    Running --> Running: Write a verified chunk or retry elsewhere
    Running --> Succeeded: All chunks complete and file hash matches
    Running --> Failed: No usable holder, terminal I/O or hash error, or cancel
    Succeeded --> [*]: Report completion
    Failed --> [*]: Report error and clean up partial output
```
