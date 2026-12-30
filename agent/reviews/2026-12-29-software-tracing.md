# Software tracing settings and obsolete paths

29 December 2026 · main at `8748653` plus the local working tree, including lighting control changes.
Scope covers the D3D12 software renderer, Debug Menu, persisted options, project settings, graph
planning and the first-party shaders. This is a source and CPU review for
[release polish](../tasks/083-engine-release.md#project-and-pass-polish). Recommendations are pending.

## Decisions proposed for polish

| Action | Scope | Reason |
| --- | --- | --- |
| Fix first | Optional cache pipeline failure, restored values, effective pairing status | Selected and executed paths can diverge |
| Allocate on demand | Sky cache keys and lighting, fallback history | The current software profile can omit part of the storage |
| Remove after focused checks | Standalone SSGI confidence bookkeeping, SSR local depth copy | No contribution to the displayed RGB |
| Keep available for experiments | Primary sorting, primary and shadow pairing, async GI, manual BVH shape | Each has a consumer. Keep them out of quality presets pending GPU validation |
| Preserve | Software GI, standalone SSGI, screen reuse, SSR, software reflections, direct HDR sky, CSM reuse, both caches, compaction, adaptive sampling, denoiser and BVH fallbacks | Used for rendering, fallback or correctness tests |

The [Showcase software profile](../../samples/borealshowcase/config/software_tracing_settings.json)
uses a 1920 × 1080 frame, 960 × 540 diffuse and specular traces, one primary sample per receiver,
two surface hits, Full BRDF, both caches, sun CSM reuse, SSR reuse and Any Hit + Bounces compaction.
Sorting and pairing are off. [Engine defaults](../../engine/include/engine/render/rendersettings.h#L255)
use Full resolution, one surface hit, BRDF continuation off and Any Hit compaction.
Keep the distinction when reproducing findings.

## Findings

### 1. Optional cache pipelines can disable a whole software path

**High impact on creation failure. Confirmed dependency, failure not injected.**
[RayTracedGi::create](../../engine/source/render/source/passes/lighting/diffuse/raytracedgi.cpp#L208)
requires `continue_brdf_sky` and `hit_cache.generate_cached_brdf` to succeed even for a
single hit with both caches disabled. The corresponding dispatches depend on reuse being active
in [bounce tracing](../../engine/source/render/source/passes/lighting/diffuse/raytracedgitracing.cpp#L298).
[prepareTrace](../../engine/source/render/source/passes/lighting/diffuse/softwaregipass.cpp#L166)
records initialization even when creation returns null. A retry then needs a decal variant
change or pass recreation. Diffuse may fall back to SSGI when available.

Separate mandatory and optional pipelines. Keep the uncached BRDF shaders usable when their
cached variants fail. Report the disabled feature once and retry on shader reload or
recreation. Inject each failure independently and check both paths with caches on and off.

### 2. Full BRDF requests 36 MiB of unused sky cache payload

**Medium. Confirmed from allocation descriptors and bindings.**
[SkyBounceCache::create](../../engine/source/render/source/passes/lighting/diffuse/softwaregipass.cpp#L45)
allocates 1,048,576 entries with 4 bytes of owners, 20 bytes of keys and 16 bytes of lighting each.
With an active sky and both software paths on Full BRDF, [layout](../../engine/source/render/source/passes/lighting/diffuse/raytracedgi.cpp#L267)
merges sky rays. [BRDF continuation](../../engine/source/render/source/passes/lighting/diffuse/raytracedgitracing.cpp#L330)
uses the 4 MiB owner table and a separate per-batch source buffer. The 20 + 16 MiB tables are
bound by [cached sky tracing](../../engine/source/render/source/passes/lighting/diffuse/raytracedgisky.cpp#L54)
for non-BRDF terminal or separate sampling. They still have consumers when the mode changes.

Allocate owners separately. Request keys and lighting only for passes that bind them.
Also split the [four-pipeline readiness check](../../engine/source/render/source/passes/lighting/diffuse/raytracedgi.hpp#L93)
by mode. A missing separate-sky pipeline currently blocks the merged BRDF cache.
Validate Full BRDF → diffuse continuation → separate sky → one hit → Full BRDF, including
standalone reflections, cache allocation failure and both paths in the same frame.
Compare pre-tonemap output and resource names after outstanding fences complete.

### 3. Restoring settings can select a resolution missing from the control

**Medium. Reproduced on CPU with edited saved options in Release.**
[restoreRenderOptions](../../engine/source/engine/source/debug/renderoptions.hpp#L228) accepts
`indirect_specular.resolution=0` (fixed 1080p). The [resolution selector](../../engine/source/engine/source/debug/passsettings.cpp#L391)
excludes that entry for reflections and displays its first item, Full. At 1280 × 720 the restored
value resolves to 1920 × 1080, or 2.25 times the displayed receiver count. Ordinary UI selection
does not generate this value. The same probe restored `indirect_diffuse.sky_trace_distance=9000`.
The UI limits the minimum distance to 1–500 m. [Sky setup](../../engine/source/render/source/passes/lighting/diffuse/diffuseskypass.cpp#L196)
clamps the input, then takes the maximum with scene trace distance. History still receives the raw setting.

Normalize restored values against the allowed set for each control before comparing histories.
Keep fixed 1080p for diffuse. Test normal round trips and unsupported saved values at 720p and 1080p.

### 4. Shadow pairing also changes primary traversal

**Medium. Planner reproduced on CPU, shadow eligibility checked in source.**
[Lighting planning](../../engine/source/render/source/passes/lighting/lightingplan.cpp#L89)
uses the logical OR of the two pairing flags when both software paths are eligible.

| Primary requested | Shadows requested | Primary planned | Shadow pairing in the software profile |
| --- | --- | --- | --- |
| Off | Off | No | No |
| On | Off | Yes | No |
| Off | On | Yes | Skipped |
| On | On | Yes | Skipped |

[addPairedShadows](../../engine/source/render/source/passes/lighting/diffuse/softwaregipass.cpp#L287)
returns early for matching skies eligible for hit caching, hybrid reprojection, sky isolation or no
eligible shadow source. The cache guard checks eligibility before a successful cache query.
Sun pairing additionally requires CSM reuse off. Normal individual shadow checks can still run.
The [tooltip](../../engine/source/engine/source/debug/passsettings.cpp#L557) mentions the dependency.
An A/B test using just the shadow checkbox can therefore measure a primary scheduling change alone.

Show actual primary and shadow scheduling and the first skip reason. Consider one experimental
selector with Off, Primary, Primary + eligible shadows while preserving old saved keys.
Compare Primary against Primary + eligible shadows with identical cache, CSM and light inputs.
The [specular bounce page](../../engine/source/engine/source/debug/passsettings.cpp#L1030) also
shows diffuse sky enable and merge controls. Label their scope explicitly. Reflections always
receive the available environment and merge sky, while the cache setting is shared.

### 5. Scratch and history can retain the cost of an earlier mode

**Medium. Derived buffer sizes, no VRAM measurement.**
[Traversal setup](../../engine/source/render/source/interface/d3d12/d3d12radeonrays.cpp#L250)
reserves the shared wide stack before compaction. [RadeonRaysResources](../../engine/source/render/source/interface/d3d12/radeonraysresources.cpp#L58)
reserves (64 − 8) × 4 bytes per input ray. The two paths can reuse the same capacity when
dispatched separately. [Pairing](../../engine/source/render/source/passes/lighting/diffuse/diffuseskypass.cpp#L260)
appends specular rays to the last diffuse window.

| Logical payload, MiB | Half, 1 spp | Full, 1 spp |
| --- | ---: | ---: |
| Shared wide stack for one path | 110.74 | 442.97 |
| Shared wide stack for equal paired paths | 221.48 | 885.94 |
| One diffuse primary ray and hit array, 48 bytes per sample | 23.73 | 94.92 |
| Four RGBA16F history textures per path, both paths combined | 31.64 | 126.56 |

These rows describe different allocations and alternatives. Do not sum them into frame VRAM.
They exclude allocator padding, aliasing, residency, other scratch and frames in flight.

- Origin + Direction sorting can request packed ray and hit storage even with compaction off.
  At Full that payload alone is 94.92 MiB for one primary dispatch. Indexed wide compaction
  avoids this copy. Disabling sorting or pairing does not shrink the peak reservation immediately.
- [Shared diffuse sky buffers](../../engine/source/render/source/passes/lighting/diffuse/diffuseskypass.cpp#L122)
  hold all samples even though traversal is divided into windows. At Full, 4 and 16 spp
  request 379.69 and 1,518.75 MiB for the two arrays. This is separate from the traversal stack.
- [Hit lighting](../../engine/source/render/source/passes/lighting/diffuse/hitlightingcache.cpp#L26)
  holds 36 MiB. Both cache objects can retain up to 76 MiB after switching off, including the
  sky tables in finding 2. [Submission](../../engine/source/render/source/passes/lighting/diffuse/softwaregipass.cpp#L419)
  resets the sky batch. The pass still owns the buffers.
- [History allocation](../../engine/source/render/source/passes/lighting/diffuse/raytracedgi.cpp#L739)
  recreates both pairs when ray capacity changes even at constant resolution.
  [The resolve path](../../engine/source/render/source/passes/lighting/diffuse/raytracedgiresolve.cpp#L54)
  uses surface data for NRD. The light pair is needed for local temporal accumulation on the
  bilateral path or NRD fallback. Preserve first-frame fallback if allocating that pair lazily.

Treat this as a lifetime policy issue. Show the planned scratch size, separate history
invalidation from allocation and retire cold buffers after their last GPU fence with a grace
period. Test repeated resolution, cache, spp and denoiser changes before changing policy.

### 6. Dead shader bookkeeping

**Low. Confirmed by tracing writes and readers in source.**

- [Standalone SSGI](../../engine/shaders/lighting/diffuse/screen_space_global_illumination.hlsl#L25)
  initializes `confidence` to zero. Neither the linear nor the hierarchical success path changes
  it. `kConfidenceEdgeFade` is unused and valid receivers always write coverage 1.
  [Filtering](../../engine/shaders/lighting/diffuse/ssgi_filter.hlsl#L180) propagates the excess
  through surface history, while [compositing](../../engine/shaders/lighting/diffuse/ssgi_composite.hlsl#L9)
  consumes only RGB. Remove the unused confidence chain. Preserve receiver validity, temporal
  frame count, depth, normals and the surface texture layout. No change to hybrid ray acceptance
  or SSR confidence is implied.
- [SSR](../../engine/shaders/lighting/specular/screen_space_reflections.hlsl#L26) copies
  `hit.depth_delta` into `ReflectionHit.depth_error`, which no caller reads. Drop only the local
  field and initializer. Depth rejection and the confidence calculation still need the delta.

Compile both SSGI filter permutations, exercise both traversal methods with valid hits, misses,
metal and unlit surfaces, and compare raw, filtered and final outputs. DXC may already eliminate
some of this work. No speedup is assumed.

## Paths to preserve or isolate

| Path | Evidence and recommendation |
| --- | --- |
| Hybrid SSGI | [Planner](../../engine/source/render/source/passes/lighting/lightingplan.cpp#L74) allows reuse for one hit with software GI, screen fallback and sky bounce. Two-hit Full BRDF intentionally prevents it. Keep standalone SSGI as a fallback. |
| HDR sky | `sky_visibility` still gates traced irradiance. A future rename should migrate saved settings. The old scalar visibility mask, RSM, software probes and Brixelizer are absent from this settings surface. |
| Geometry and BVH | [Scene preparation](../../engine/source/render/source/raytracing/raytracingscene.cpp#L86) needs Flat as fallback. Keep Compressed BVH4 as a reference and Spatial Shared Wide as default. Expose leaf size only for compressed BVH4 and cluster size only for shared wide. |
| Native SDK TLAS | The [scene builder](../../engine/source/render/source/raytracing/raytracingbuilder.cpp#L244) supplies world offsets for shared geometry. The [native branch](../../engine/source/render/source/interface/d3d12/radeonraystlas.cpp#L351) still serves as a [comparison path in tests](../../engine/tests/render/radeonwidebvhcheck.cpp#L501). Preserve hit remapping until there is another oracle. |
| Project compatibility | [Settings parser](../../engine/source/engine/source/settings.cpp#L197) accepts `bvh8` as compressed BVH4 and `mesh_instances` or `spatial_shared_wide_sbvh` as shared wide. Unknown input fell back to the default. Keep migrations and warn on unknown modes. |
| Async GI | [BOREAL_ASYNC_GI=1](../../engine/source/render/source/passes/lighting/diffuse/diffuseskypass.cpp#L152) can request overlap with the sun atlas for shared, unpaired primaries on shared wide without hierarchical SSGI. The environment check has no Deploy guard. Restrict it to development builds or document a supported override. Keep Direct as default. |
| Light selection | [setLights](../../engine/source/render/source/passes/lighting/diffuse/indirectdiffuse.cpp#L16) supplies the sun and the first active point light to software hit lighting. Document this limit in the tracing window. Direct and screen-space contributions may include other lights. |

## Checks and boundaries

- Reviewed 11 shared tracing, 20 diffuse and 9 specular fields. All 40 are visited by
  [saved options](../../engine/source/engine/source/debug/renderoptions.hpp#L126). The project loader
  directly handles 25 in these groups. All 11 shared controls have real consumers.
- Found source references for 26 HLSL entry files under `raytracing` and
  `lighting/{diffuse,specular,indirect}`. This check cannot prove every permutation runs.
  Preserve development diagnostics excluded from Deploy by [ShaderMake](../../engine/tools/shadermake/main.cpp#L47).
- Rebuilt and ran [lightingplancheck, renderprofilecheck and renderqualitycheck](../../engine/tests/render/README.md)
  with MSVC, both `BOREAL_RELEASE` and `BOREAL_RELEASE + BOREAL_DEPLOY`. All six runs passed.
- A separate local CPU probe used the software profile, PBR Final and an available scene.
  For each build it enumerated 1–6 hits and every combination of `software_gi`, `ssgi_fallback`,
  `sky_bounce`, `ssgi`, `brdf_bounces` and `reproject_hits`. Eight of 384 plans admitted hybrid
  diffuse, as expected. None did with the scene unavailable. All four pairing combinations
  matched the table above. Removing the scene or diffuse readiness, or selecting Indirect Only,
  prevented primary pairing. Saved-option restoration was checked in Release only.
- No full application build, shader compilation, failure injection, GPU profiling, image comparison
  or frame pacing run. The review does not justify removing complete BVH modes or changing defaults.

## Follow-up

Use [task 083](../tasks/083-engine-release.md#project-and-pass-polish) to track fixes.
Start with pipeline fallback and saved-option regression cases. Verify the memory split on D3D12
and the two shader cleanups against identical frames. Reassess experimental controls only after
the effective scheduling state can be checked.
