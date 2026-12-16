# Asset Resolution Flow with Caching

## Mermaid2 Diagram

```mermaid
flowchart TD
    A[Resolve assetPath] --> B{assetPath empty?}
    B -- yes --> Z1[Return empty ArResolvedPath]
    B -- no --> C[Pick context chain:\n 1. current bound context\n2. fallback context]

    C --> D{Mapping pair for assetPath exists?}
    D -- yes --> E[Use mappedPath]
    D -- no --> F[Use original assetPath]
    E --> G
    F --> G

    G{Is AYON URI?} -- no --> P{Relative path?}
    P -- yes --> Q[_ResolveAnchored cwd + path]
    P -- no --> R[_ResolveAnchored absolute/anchored path]
    Q --> Z2[Return resolved or passthrough path]
    R --> Z2

    G -- yes --> H[Iterate contexts and fetch context cache]
    H --> I[Strip SDF args from key]
    I --> J[getAsset key, AYONCACHE, true]

    subgraph CACHE_FLOW [ResolverContextCache getAsset cache emphasis]
        J --> S0{Static cache mode?}
        S0 -- yes --> S1[Pinning file lookup]
        S1 --> S2{Hit?}
        S2 -- yes --> SRET[Return pinned asset]
        S2 -- no --> SMISS[Return empty]

        S0 -- no --> K1{Local URI cache hit?}
        K1 -- yes --> KRET[Return cached asset]
        K1 -- no --> K3{Memcached enabled and connected?}
        K3 -- yes --> K4{Memcached hit?}
        K4 -- yes --> K5[Apply rootReplace to cached value]
        K5 --> K6[Insert into local URI cache]
        K6 --> KRET3[Return memcached asset]
        K4 -- no --> K7[Call AYON API resolvePath]
        K3 -- no --> K7
        K7 --> K8[Insert into local URI cache]
        K8 --> K9[Write-through to memcached]
        K9 --> KRET4[Return API asset]
    end

    SRET --> L
    SMISS --> L
    KRET --> L
    KRET2 --> L
    KRET3 --> L
    KRET4 --> L

    L[Re-append SDF args] --> N{Resolved path valid?}
    N -- yes --> Z3[Return resolved path]
    N -- no --> O[Try next context]

    O --> O2{More contexts?}
    O2 -- yes --> I
    O2 -- no --> Z4[Return unresolved AYON URI as ArResolvedPath]

    X[Process-wide shared cache instance] -. shared by .-> H
```

## Summary

- Resolution begins by evaluating the current context, then fallback context, and applying any mapping pair substitution before path-type logic.
- Non-AYON paths bypass AYON cache logic and resolve through anchored filesystem resolution.
- AYON paths use a cache-first strategy in this order: local URI cache, memcached, then AYON REST API.
- Memcached acts as a distributed second-level cache:
  - On hit, values are root-replaced and inserted into the local URI cache.
  - On miss, the resolver calls AYON API and writes through to memcached.
- The local cache is one URI-keyed map protected by one shared mutex. There is no local cache migration step.
- In static cache mode, dynamic resolution is bypassed and pinning-file data is returned directly.
- A process-wide shared ResolverContextCache instance is used by contexts, which improves reuse across resolutions in the same process.
