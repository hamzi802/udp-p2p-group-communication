# Deployment diagram

The example runs four identical C++ peer executables on one reachable IPv4 LAN. Each host has a local data directory. The dashed edge is the initial bootstrap from B to A. The switch or access point forwards packets, and subsequent UDP communication is between peer endpoints. Existing links can continue when the original bootstrap peer leaves.

```mermaid
flowchart TB
    subgraph A["Linux host A"]
        UIA["Optional Qt or browser UI"] --> PA["peer process<br/>UDP 4100"]
        PA --> DA[("Local peer data")]
    end
    subgraph B["Linux host B"]
        UIB["Terminal or optional GUI"] --> PB["peer process<br/>UDP 4101"]
        PB --> DB[("Local peer data")]
    end
    subgraph C["Linux host C"]
        PC["peer process<br/>UDP 4102"] --> DC[("Local peer data")]
    end
    subgraph D["Linux host D"]
        PD["peer process<br/>UDP 4103"] --> DD[("Local peer data")]
    end
    LAN["Shared LAN switch or Wi-Fi access point"]
    PA <--> LAN
    PB <--> LAN
    PC <--> LAN
    PD <--> LAN
    PB -. initial JOIN .-> PA
```

For a local demonstration, run separate peer processes on `127.0.0.1` with distinct UDP ports and data directories.
