# Snow pipelines

[Study](../research.md) / [Source register](../references.md)

## Wobble FX demo

Diagram based on the pinned field, tracks, ground and lighting files.

```mermaid
flowchart LR
    A["Base terrain and drift height"] --> C["Compose height and slope"]
    B["Boot stamps and swept ball"] --> T["Track state: height offset, compaction, loose snow"]
    T --> C
    T --> U["Neighbor slumping and periodic refill"]
    U --> T
    C --> G["Displace nested grids"]
    C --> L["Trace sun and sky visibility in XZ"]
    L --> S["Filter incident light and thin-rim transmission"]
    G --> R["Shade ground and test glints"]
    S --> R
```

## Boreal A/B prototype

Proposed dependency flow for the fixed-domain experiment.

```mermaid
flowchart LR
    E["World-space contact events"] --> U["Proposed contact update"]
    P["Previous track field"] --> U
    U --> F["Current track field"]
    F --> A["A: terrain G-buffer normals"]
    F --> B["B: displaced patch in depth, G-buffer and CSM"]
    P --> B
    A --> L["Existing deferred sun and sky"]
    B --> L
```
