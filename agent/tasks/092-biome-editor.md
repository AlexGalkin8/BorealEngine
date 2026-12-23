# 092 — Biome Editor and seeded vegetation distribution

Status: planned. Priority: P2 for E8/M7, after
[069 terrain layers](069-editor-terrain-layers.md), [090 Foliage Editor](090-foliage-editor.md)
and the first [091 Vegetation Asset](091-vegetation-asset-editor.md) workflow.
Start on the existing terrain dimensions before extending to streamed worlds.

## Steps

1. Define versioned Biome Assets with weighted lists of Vegetation Assets
   (trees, shrubs, grass and ground cover), per-species density, height,
   slope, surface material/layer weight, spacing and scale/rotation rules.
   Author reusable biome defaults and local region overrides. For an initial
   coniferous forest, use a small mix of pines, spruce, shrubs and grass.
2. Add a top-down region/biome mask editor with paint, erase, fill and
   blend/falloff controls. Visualize region boundaries, species density and
   existing terrain/exclusion masks from 090. Use stable world-space candidate
   keys, species keys and generation seed. Document precedence for overlapping
   regions, exclusions and terrain rules, and a bounded deterministic
   generation order when species compete for space.
3. Provide generation preview, apply, regenerate selected region and clear
   generated content, with predictable counts and undo. Track generated IDs
   and user additions, moved instances and suppressed candidates through the
   shared Foliage Editor representation. Preserve manual changes when the same
   biome is regenerated. Revalidate grounding after terrain edits and limit
   regeneration to affected regions/adjacent cells needed for spacing.
4. Persist biome definitions, region masks, seed and authored overrides.
   Decide how generated data is baked or reproducibly rebuilt for runtime and
   Deploy based on load time, memory and reproducibility. Make dependency
   validation report missing species or regions and avoid partial application.
5. Begin with CPU generation and current instancing. Evaluate GPU procedural
   placement, spatial grouping and larger terrain support using the measured
   [scalable vegetation](085-scalable-vegetation.md) baseline. Keep authoring
   data and generated instance identities usable through renderer changes.

## Acceptance criteria

- Paint two adjacent biome regions across a terrain chunk seam, preview and
  generate from a chosen seed, and verify species mix, masks, slope/elevation
  filters, spacing and no duplicate placements. Reopen and regenerate with the
  same configuration; compare candidate identities and transforms.
- Manually plant, move and remove specimens, then change density and sculpt
  terrain. Verify the authored overrides survive regeneration and affected
  instances follow the terrain. Undo the region generation and redo it.
- Duplicate a Biome Asset, change its species weights and reuse it in a
  second level. Validate save/reload, dependency portability and Deploy output.
- Measure generation latency and peak memory separately from steady-state
  CPU/GPU frame costs, instance count and density/LOD diagnostics at 1080p.
  Use the existing terrain sizes and RTX 3060 16.67 ms target before scaling up.

## References

- [Guerrilla — GPU-Based Procedural Placement in Horizon Zero Dawn](https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn),
  already tracked in the [rendering references](../RenderingReferences.md),
  for placement rules, artist-defined density and later GPU research.
