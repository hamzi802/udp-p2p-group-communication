# Component diagram

The optional Qt and browser interfaces launch the same `peer` executable and exchange commands and output through its process streams. Within that executable, `PeerApp` wires the libraries together, services the event loop, and dispatches transport callbacks. The component view shows runtime responsibilities.

```mermaid
flowchart LR
    Terminal["Terminal"]
    Qt["Qt desktop<br/>peer_qt"]
    Browser["Web browser"]
    Python["Local HTTP workspace<br/>gui.py"]

    subgraph Process["peer executable"]
        App["PeerApp<br/>commands, callbacks, and timers"]
        Member["Membership<br/>PeerDirectory"]
        Chat["Chat<br/>send and receive functions"]
        Store["FileStore<br/>manifests and replica tracking"]
        Transfer["FileTransfer and DownloadJob<br/>requests and assembly"]
        RUDP["ReliableTransport<br/>UDP, sessions, and delivery"]
    end

    Disk[("Peer data directory<br/>chunk store and downloads")]
    Network["Other peer processes"]

    Terminal <-->|stdin and stdout| App
    Qt <-->|QProcess pipes| App
    Browser <-->|loopback HTTP| Python
    Python <-->|subprocess pipes| App
    App --> Member & Chat & Store & Transfer
    App <-->|transport API and callbacks| RUDP
    Store <-->|storage and fetch interfaces| Transfer
    Store -->|manifests and chunks| Disk
    Transfer -->|verified download output| Disk
    Store -->|metadata messages| RUDP
    Transfer -->|chunk messages| RUDP
    RUDP <-->|UDP| Network
```
