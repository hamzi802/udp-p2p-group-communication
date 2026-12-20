# EC360 Software Engineering project documentation

These documents describe the UDP peer-to-peer group chat and file-sharing application on the GUI branch. The diagrams are editable Mermaid inside Markdown and render on GitHub. The CLI peer is the core executable. The Qt desktop app and browser workspace are optional front ends.

## Requirements and use cases

- [Software Requirements Specification](requirements.md)
- [Detailed use case descriptions](use-cases.md)

## Architecture diagrams

| Architectural view | Diagrams | What to look for |
| --- | --- | --- |
| Scenarios (+1) | [Use case and activity](scenarios.md) | System boundary, user actions, and the peer's main event loop |
| Logical | [Package, class, and object](logical-view.md) | Source dependencies, interfaces, ownership, and an example replica layout |
| Process | [Sequence diagrams](sequences.md) and [state machines](states.md) | Joining, reliable chat, sharing, download failover, and lifecycle transitions |
| Implementation | [Component diagram](components.md) | How front ends, peer services, transport, and disk storage fit together |
| Deployment | [Deployment diagram](deployment.md) | Direct UDP links between peers on a LAN |

The course material on UML structure, UML behavior, and the 4+1 architecture model guided the choice of views. The diagrams use the [peer application](../../apps/peer/peer_app.cpp), [protocol specification](../protocol.md), [storage format](../storage-format.md), and [Qt guide](../peer-qt.md) as project sources. Use-case, activity, package, component, and deployment views use Mermaid flowcharts for their UML-style notation.
