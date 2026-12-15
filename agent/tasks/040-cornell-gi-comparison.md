# 040 — Cornell Box indirect lighting comparison

- Date 2026-12-07
- Status in progress
- Related work [Technology roadmap](../TechnologyRoadmap.md)
- Authorization user request to try the GI methods reviewed for Boreal

## Outcome and scope

Use `cornell_box_spheres` to compare baked, mixed, screen-space, light-space, world-space, and hardware ray-traced diffuse GI. External renderer experiments establish references. Boreal prototypes use the same test scene and share the comparison procedure.

## Comparison procedure

- Record the scene revision, renderer, adapter, camera, exposure, render resolution, light settings, and active GI method with each capture.
- Use the preset camera at 60° vertical FOV, 1920 × 1080, 0 EV, a black environment, and the ceiling point source. Keep light settings, point-shadow behavior, materials, and postprocessing fixed within each pair.
- Save linear HDR with GI disabled and enabled. Compare the difference on the matte sphere, the floor, and both colored wall regions. Retain display previews for inspection.
- Rotate the camera to put a contributing wall outside the frame. Insert an occluder between a lit wall and the sphere. Record what each method does in both tests.
- Measure the entire GI path in Release, including setup or updates, tracing, filtering, and compositing. Report elapsed time and memory on the tested adapter. Offline render and bake durations have their own measurements.

## Experiments

| Experiment | Scope | Status |
|---|---|---|
| Direct control and Cycles references | Direct-only, one diffuse bounce, and multiple bounces with optional glossy reflections | Boreal direct and normal captures verified. Cycles one-bounce EXRs verified and multi-bounce reference rendered. |
| Baked GI | Runtime sampling of diffuse irradiance probes and a separate UV lightmap comparison. Test CPU and hardware-assisted baking where available. | EEVEE 7 × 7 × 7 baked probe volume verified. UV lightmaps pending. |
| Mixed GI | Baked indirect light with a moving direct light and receiver. Observe which lighting reacts and which needs a new bake. | EEVEE light move verified. Moving receiver pending. |
| SSGI / SSIL | Trace diffuse directions in camera depth, read opaque HDR, filter, and test temporal stability. | Fixed-camera, lateral camera, and off-screen wall tests complete. Moving occluder test pending. |
| RSM / LPV | Gather one bounce from a point-light capture. Evaluate volume propagation separately with an RSM as input. | Point-light RSM with software visibility compared with Cycles. LPV pending. |
| World-space software GI | Evaluate one-bounce lighting through the scene BVH and a runtime probe cache if off-screen lighting limits Hybrid quality. | Candidate for the software milestone. |
| Runtime hardware RT | Validate DXR visibility, build a one-bounce diffuse RTGI baseline, and add ReSTIR GI. | Planned after the software GI milestone. Cycles reference available. |

## Software GI milestone

Use the measurements from this milestone as the baseline for the next GI
implementation, the [Brixelizer GI diffuse prototype](045-brixelizer-gi.md).

Start with Hybrid SSGI/RSM and capture its current 1080p defaults in Release. Use Cornell Box at 0 EV, with one ceiling light and
100% point-shadow strength. Compare static HDR against the existing Cycles reference, then capture a lateral camera move, a contributing
wall leaving the viewport, a moving light and a moving occluder. Track visible flicker, light leaks and how long stale lighting persists.
Record median and P95 frame time and the entire GI cost. Check the budget in `many_lights` with its normal light set.

Use the measurements to select the smallest change that improves the remaining artifacts. If visibility of off-screen geometry is the
quality limit, prototype a software BVH closest-hit query and one diffuse bounce from automatically placed probes. Compare the probe
lighting and update cost against Hybrid before selecting the software runtime path.

The milestone is a documented 1080p software preset with stable indirect light during the camera and lighting tests and measured
headroom against the frame budget. Keep its captures and timings as the baseline for the DXR comparison.

### Radeon Rays D3D12 feasibility

The Radeon Rays 4.1 software path built and traced a BLAS and a two-instance TLAS on the Boreal D3D12 command list and queue
on an RTX 3070 Ti Laptop GPU. Six closest-hit rays matched the expected instances and misses, including a scaled instance and
finite ray intervals. The SDK was compiled in the test directory with one logging cast for compatibility with spdlog 1.15.3.

Building a second TLAS on the same context changed the closest hit in the first scene from instance 1 to instance 0. The SDK
reserves one descriptor per scene build and writes one per instance, causing overlapping ranges. A test-only correction sized
by instance count preserved the first result. An any-hit query also matched the expected visibility for the same six rays.
A runtime integration would need fence-safe range recycling and a strategy for transform changes, since the SDK scene API
exposes a build while Boreal can refit its TLAS.

Radeon Rays traces a separate array of rays. The D3D12 software path reserves 256 bytes of scratch per ray, in addition to a
32-byte ray and a 4-byte instance-only result. A dense 1920 × 1080 Gather with 16 rays per pixel would need about 9.02 GiB per
light before compaction, excluding acceleration structures. Keep RSM on the existing inline traversal. Evaluate Radeon Rays
first on bounded closest-hit batches for the Cornell Box GI probe prototype and measure build cost, query cost, and memory.
The smoke runner and stock/patched logs are under `engine/build/checks/software-bvh-probe/`.

### Cornell Box software GI prototype

Software GI is opt-in through the Showcase SSGI settings. It uses a Radeon Rays world-space BLAS and 216 probes with 96 rays per
probe by default. Closest-hit queries gather surfaces. Any-hit queries check visibility to the first active point light. A compute pass
stores directional irradiance and distance moments, and a fullscreen pass resolves the probes at the G-buffer surfaces.
Camera motion leaves the probe cache intact. Changes to opaque geometry rebuild the BLAS and primary hits. Changes to the
selected light update the shadow rays and probe lighting.

Release A/B captures used a 1920 × 1080 target, 0 EV, 100% shadow strength, a 0.65 m side step, and a 27° turn with SSR disabled.
The red wall left the frame. A patch on the rear wall retained a red-minus-green linear HDR difference of 0.0724 in Software GI.
Hybrid changed from 0.0582 to 0.0362 at the same patch. The luminance of a floor patch near the matte sphere changed by about
0.04% with Software GI and 28% with Hybrid on this path. The coarse irradiance field still shows local variations on the walls.
The captures and measurement scripts are under `engine/build/checks/software-gi-cornell/`.

The separate timing runs recorded a 1.61 ms median and 2.02 ms P95 for the cached Software GI resolve on the RTX 3070 Ti Laptop
GPU. Point RSM, SSGI trace, SSGI filter and Hybrid composite totaled 35.44 ms at the median and 39.47 ms at P95 on the same
camera move. These samples cover the steady camera path. The Software GI numbers exclude BVH construction and probe updates
after changes to geometry or lighting.

Showcase Release built successfully. DXC compiled the resolve and both compute variants. The isolated Software GI run with
D3D12 GPU-based validation, GPU mesh culling disabled, and raster point shadows disabled reported zero errors and warnings.
Software GI's own shadow rays were active during that validation run.

#### Probe diagnostics and ray budget

The Showcase Debug view shows probe irradiance as circles and rejected probes as red crosses. The 96, 192, and 384 ray budgets
allocate their own trace buffers and share the existing scene BLAS. The Release capture switched through all three budgets and
returned to 96 rays. It built the BLAS once and reproduced the original 96-ray HDR image and marker overlay byte for byte.

The comparison uses a fixed camera and ceiling light at 1920 × 1080 and 0 EV. Local luminance variation measures the RMS of
the linear back-wall crop after subtracting a 77 × 77 local box average and discarding the crop border. Rejected probe markers
were identical across budgets. The fixed-grid lighting became smoother as the ray budget increased.

| Rays per probe | Back-wall luminance residual RMS | Light update median (GPU) | Light update P95 (GPU) |
| ---: | ---: | ---: | ---: |
| 96 | 0.02805 | 1.42 ms | 1.52 ms |
| 192 | 0.01739 | 2.62 ms | 2.74 ms |
| 384 | 0.01174 | 5.27 ms | 5.34 ms |

Light update timings sum shadow-ray generation, any-hit traversal, and probe lighting while shifting the ceiling light by
3 cm per frame. The steady 1080p resolve took about 2.06 ms at each budget. Probe lighting was the largest update cost at
384 rays (4.46 ms median). BVH construction and closest hits are measured separately when the budget changes.
Captures, the comparison sheet, and timing logs are under `engine/build/checks/software-gi-probe-budget/`.

#### Half-resolution pixel rays

The optional pixel mode shares the probe mode's scene BLAS and point-light hit shader. It traces one cosine-weighted diffuse ray
per half-resolution G-buffer sample, then traces a finite visibility ray from each eligible hit to the light. Reprojection uses
the previous view-projection matrix, depth, and normal. The history blends with an effective sample count capped at 64.
A depth- and normal-weighted 3 × 3 filter also upsamples the result. Geometry changes, light changes, and mode switches invalidate
history. The trace size is capped at 960 × 540.

The comparison keeps the 1920 × 1080 Cornell Box camera, one ceiling light, 100% shadow strength and 0 EV fixed, with SSR disabled.
The pixel result develops a localized red and green contact shadow under the matte sphere. It resolves the wall junctions with
fewer broad probe-grid lighting variations. Fine noise remains visible in the accumulated result. Captures and timing data are
under `engine/build/checks/software-gi-pixel-ab/`.

In a separate Release timing run on the RTX 3070 Ti Laptop GPU, pixel GI took 1.16 ms median (1.83 ms P95) and cached 192-ray
probe GI took 1.17 ms median (2.06 ms P95). These are the GI passes in Indirect Only with a stable camera and light. Pixel GI
includes both ray queries, temporal accumulation, and the full-resolution bilateral resolve. BVH construction is outside the
measured frames. The selected 85 × 23 floor patch under the matte sphere averaged 0.0079 linear luminance with pixel GI and
0.5892 with the probe grid.

Showcase Release and the shader variants built successfully. The isolated D3D12 GPU-based validation run switched from probes to
pixel GI and reported zero errors and warnings.

## ReSTIR GI plan

Begin after the software GI milestone.

1. Query DXR Tier 1.1 support, build BLAS for static geometry and TLAS for scene instances, and validate inline visibility against
   the software BVH on identical RSM rays. Measure acceleration-structure build and update cost separately from ray queries.
2. Trace a diffuse ray from the deferred G-buffer surface and shade the nearest hit with direct lighting, shadows and emission.
   Start with the Cornell Box ceiling light. Save the secondary hit position, normal, outgoing radiance and source solid-angle PDF.
   Verify the raw one-bounce HDR output against Cycles and test with a contributing wall outside the viewport.
3. Initialize a reservoir per GI pixel and validate final shading with reuse disabled against the raw one-bounce result. Add
   temporal reuse with motion vectors and reset checks, then spatial reuse with sample reweighting and visibility validation
   from the current receiver.
4. Add denoising and composite the result as the diffuse bounce contribution. Compare the raw trace and ReSTIR GI at the same
   fresh-ray budget. Measure full GI GPU time and memory in Release, including acceleration-structure updates, resampling and
   denoising. Use Cornell Box camera motion, a moving light and a moving occluder to check for noise, leaks and stale lighting.

The validated software GI preset serves as the runtime fallback.
Use the [ReSTIR GI paper](https://research.nvidia.com/publication/2021-06_restir-gi-path-resampling-real-time-path-tracing)
and [RTXDI integration guide](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RestirGI.md) as implementation references.

## First comparison

- Boreal revision `6f6d5c4`, Release engine library, fixed-camera capture harness. RenderDoc replay confirmed a 1920 × 1080 `SceneLightingHDR` target, zero diffuse IBL, and the preset camera. The local EXR and capture are under `samples/borealshowcase/build/checks/cornell-gi-baseline/`.
- Blender 5.3 used the existing reference scene and camera. EEVEE used 128 render samples and a 7 × 7 × 7 diffuse probe volume with 512 bake samples. The screen-space test used EEVEE Fast GI without the probe volume. The OptiX Cycles reference used 512 spp with caps of eight total, six diffuse, and four glossy bounces. The local 1920 × 1080 EXRs, preview sheet, run scripts, and metadata are under `samples/borealshowcase/build/checks/cornell-gi-comparison/`.
- On a fixed 11 × 11 patch near the bottom of the matte sphere at pixel `(766, 875)` from the top left, linear luminance was 0.000 in EEVEE Direct, 0.028 with screen-space GI, and 0.263 with baked probes. The Cycles one-diffuse-bounce reference was 0.126 and the multi-bounce reference was 0.308. These values characterize the tested pixels and settings.
- Moving the EEVEE point light by 0.70 m without updating the probes changed direct illumination on the right side of the matte sphere. At `(873, 820)` the direct term increased from 0.049 to 0.169. The additional baked contribution remained approximately 0.438 at both positions.
- The updated Boreal direct baseline with point shadows is under `engine/build/checks/point-shadow-bias/`. At 1920 × 1080, RenderDoc verified all six slices of the 512 × 512 cube and matching camera settings across four captures. Linear floor luminance at `(894, 966)` drops from 0.318 to 0 with shadows. A 0.70 m light shift moves the shadow footprint.

## Verification limits

Boreal applies a finite-radius window to point-light attenuation. The current Cycles reference uses an inverse-square point light and casts shadows from it. The Boreal baseline at `6f6d5c4` predates point-light shadows. Use the updated shadowed baseline for the first GI comparison. Use the GI-enabled minus GI-disabled difference within each renderer before comparing absolute HDR values across renderers.

The test adapter is an RTX 3070 Ti Laptop GPU. Showcase still targets 1080p at 60 FPS on its baseline hardware. A visual reference run does not establish a real-time budget.

## Continuation

The raster SSGI pass reads opaque HDR lighting and the G-buffer after Deferred Lighting.
It traces cosine-weighted directions, filters the incoming HDR with a 5 × 5 kernel weighted by
surface depth and normal, then applies the receiver's diffuse reflectance. SSGI is enabled by default.
Use **Render > Passes > Screen-space global illumination > Enabled** to toggle the pass and
**Render > Debug view > Indirect Only** to inspect its output.
Use **Noise pattern** in the pass settings to compare **IGN** (the default) with **2D Blue Noise**.
Both settings rotate the ray pattern once per pixel. The 64 × 64 blue-noise mask is static.
**Ray count** selects 4, 8, 16, or 32 directions. The default is 8.
**Max Trace Distance** controls the ray length with a fixed 0.10 m spacing between probes. The default is 1 m.

The 960 × 540 Release comparison in Cornell Box Spheres verified exact additive HDR composition
after RGBA16F rounding. The shadowed matte sphere received a mean indirect luminance of 0.0343.
The diffuse contribution was zero on all 27,188 classified metallic sphere pixels.
D3D12 GPU validation passed toggles and resize without warnings.

In the matched 16-ray comparison at 960 × 540, filtering reduced the local luminance RMS residual
across the shadowed matte sphere by 92.5%. Its mean indirect luminance remained about 0.03436.
All 27,188 classified metallic sphere pixels retained zero diffuse contribution.

At 1920 × 1080 and 0 EV, the red bounce remained visible during the 0.60 m lateral pass. During the fixed-position yaw,
it faded on the tracked matte sphere as the usable red wall samples left the screen. The entire wall was off-screen at the end of the 28° yaw.

### SSGI noise pattern comparison

Both modes used the same 48 camera poses on the lateral pass in Release at 1920 × 1080, 0 EV, and 16 rays. TAA and FXAA were disabled.
The IGN PNGs matched the preceding lateral pass byte-for-byte. RenderDoc confirmed identical inputs to both trace draws at frame 24.
On the same matte-sphere patch, Blue Noise decreased the raw HDR local luminance residual RMS by 3.5% and increased it by 21.4%
after spatial filtering. The residual is luminance minus the mean of its four immediate neighbors. This measurement covers one patch
in one frame. Across the pass, tracking 285 points on the matte sphere in the output PNGs gave 7.9% smaller average per-point
frame-to-frame luminance changes and 19.8% higher spatial residual RMS with Blue Noise. The frame-to-frame change of the patch mean
increased by 12.5%. The PNG analysis reconstructs approximate linear luminance and includes quantization and interpolation effects.
A live IGN → 2D Blue Noise → IGN settings change on the same renderer matched the corresponding reference PNG at each step.
Captures, poses, and comparison reports are under `engine/build/checks/ssgi-noise-ab/`.

The 1920 × 1080 ray-count check used the midpoint from that same camera pass at 0 EV. All four presets were checked with both noise
patterns. The 16-ray PNGs matched their archived reference files byte-for-byte, including after switching back from another count.
Run logs are under `engine/build/checks/ssgi-ray-count-runtime/`.

The default was set to 8 rays with IGN after measuring both noise patterns at all four ray counts. In Cornell Box Spheres at 1920 × 1080,
the live GPU median for trace plus filter was 5.27 ms at 8 rays and 9.78 ms at 16 rays. Normalized luminance RMSE relative to a 128-ray
screen-space reference was 13.81% and 9.23% on the matched camera pass. The quality reference and timing matrix are under
`engine/build/checks/ssgi-quality-bench/` and `engine/build/checks/screen-space-defaults/results/`.

### SSGI trace distance comparison

At 1920 × 1080, 0 EV, 8 rays, and IGN, the 1, 2, and 3 m presets used up to 10, 20, and 30 probes per ray.
In a 5 × 5 patch of floor shadow centered at `(850, 975)`, filtered linear indirect luminance was
0.00000465, 0.01320, and 0.03963 respectively. The matching Cycles EXR gave 0.08069 for one diffuse
bounce and zero direct lighting. The 1 m raw and filtered targets matched the previous capture byte-for-byte.
The capture data are under `engine/build/checks/ssgi-trace-distance/`.

### Wall bounce with full point shadows

RenderDoc confirmed 100% point shadow strength and zero direct light in the 5 × 5 floor patch at `(850, 975)`.
At 1920 × 1080 and 0 EV, the 8-ray, 1 m preset contributed 0.000005 linear luminance there.
The 32-ray, 3 m preset raised it to 0.04185. The lower red and green sides of the matte sphere reached 0.02319 and 0.04022.
The matching Cycles diffuse increments were 0.08069, 0.12217, and 0.14104, measured as one-bounce minus direct-only HDR.

Scene copies with each wall's diffuse color set to black separately kept the same camera, depth and normal buffers. At 32 rays and 3 m,
the red and green walls contributed 0.00132 and 0.01891 linear luminance to the floor patch. The red wall contributed 0.00206 on the red
side of the matte sphere, and the green wall contributed 0.00655 on the green side. The nearby floor patch at `(825, 963)` reached 0.35004
against 0.03051 in Cycles. Turning off the panel emission reduced that patch to 0.34299. Rejecting fully metallic hits gave 0.35004.
Keep the existing SSGI defaults for subsequent tests. Captures and HDR measurements are under `engine/build/checks/cornell-wall-bounce/`.

### SSGI flash during a lateral camera pass

A 48-frame, 0.60 m lateral pass at 1920 × 1080 used 0 EV, full point shadows, 8 IGN rays, a 3 m trace range, and a 0.10 m step. SSR,
TAA, and FXAA were disabled. The floor point near `(-0.610, 0, -0.005)` had zero opaque lighting in frames 28–30. Linear luminance
in Raw was 0.03956, 0.49964, and 0.00488. Indirect Only and Final both measured 0.11571, 0.49062, and 0.10318.

Ray 0 from neighboring floor pixel `(715, 983)` in frame 29 contributed about 57% of the spatial filter's weighted incoming luminance.
The screen-space trace read the ceiling light panel at `(959, 27)`, 2.727 m away, with incoming luminance 51.59. A triangle intersection
against the scene GLB hit the matte sphere first, 0.100 m from the ray origin. The GPU depth delta was −0.023346 m at the origin and
+0.000061 m at the first marched probe, already on the sphere. Starting with `previous_in_front = false` lost that first crossing.
The trace accepted the later crossing at the ceiling panel. Captures and per-ray measurements are under
`engine/build/checks/cornell-ssgi-flash/`.

In a diagnostic shader copy, seeding the first interval with the origin probe made the same ray hit the matte sphere at `(724, 945)`.
The filtered floor luminance fell from 0.49062 to 0.01086 with identical opaque lighting inputs. This checks the cause for the selected flash.

The SSGI trace now samples the origin once per receiver pixel and shares its result across all rays. A repeat of the full 48-frame pass
matched all 187,680 tracked projection rows. RenderDoc confirmed identical opaque HDR inputs for frames 28–30. Their Final floor luminance
changed from `0.11571 / 0.49062 / 0.10318` to `0.01320 / 0.01086 / 0.01152`.

Across 134,749 shadowed floor observations, the 99th percentile of isolated positive peaks dropped from 0.345 to 0.282. Neighborhood peaks
over 0.10 increased from 296 to 430 observations. These estimates invert tone mapping on the 8-bit output. On frame 2, RenderDoc confirmed
a remaining floor peak of 0.36860 in Indirect Only and Final, with zero opaque luminance. The neighboring frame values dropped with the fix,
which made this remaining peak stand out further. This pass verifies the original fix and still shows temporal instability. Both shader
stages compiled with Debug and Release flags. Results are under `engine/build/checks/cornell-ssgi-origin-interval/`.

### Diffuse input for SSGI

At a camera pose reconstructed from the recording of `test_pbr_material`, one SSGI ray on the green Double Sided panel read a direct GGX
highlight from the torus at `(1383, 630)`. Deferred lighting now supplies `SsgiSourceLighting`, an HDR target with diffuse direct lighting,
diffuse IBL, and emission. It is written only on frames that trace SSGI. The combined lighting target still serves the visible shading and SSR.

RenderDoc verified all four combinations of SSGI and SSR at 1920 × 992 with 1 EV, 8 IGN rays, and a 1 m trace range. Green in the final HDR
panel pixel `(1171, 327)` decreased from 0.44653 to 0.19666. Torus highlight luminance was 14.95208 in both captures. A second camera pose
confirmed that a material with emission `(1, 1, 1)` contributed that emission to the SSGI source. Over five neighboring poses, the panel region
had 263 bright pixel observations more than 20 SDR green levels above their local baseline before the change and zero after it.
GPU-based validation reported zero warnings or errors in Cornell Box. In `test_pbr_material` it reported D3D12 #1358 in the mesh material
pass when sampling a texture still in `COPY_DEST`, including with SSGI disabled.
Captures and measurements are under `engine/build/checks/ssgi-diffuse-source/`.

### Temporal SSGI filtering

The spatial filter now optionally reprojects up to eight frames of indirect lighting. It rotates the ray set each frame, rejects history
with incompatible depth, normals or motion, and clamps eligible history to the current neighborhood. The temporal filter is enabled by default
and can be switched off under the SSGI pass settings. It adds one output to the existing filter draw and uses three additional full-size targets.

At 1920 × 992 and 1 EV, RenderDoc measured 0.00571 versus 0.00151 RMS high-frequency HDR luminance on the static green panel in
test_pbr_material. Both variants used eight IGN rays and the same 1 m trace distance. Mean luminance was 0.02754 versus 0.02762.
The first temporal frame matched the spatial result bit for bit, including after reenabling SSGI and explicitly invalidating history.

The 48-frame Cornell Box lateral pass used 1920 × 1080, 0 EV, eight IGN rays and a 3 m trace distance. The projections matched across both runs.
On the shadowed floor, mean successive-frame luminance variation dropped from 0.03772 to 0.00367 while mean luminance changed from
0.10297 to 0.10205. Those values estimate HDR luminance from the tone-mapped Indirect Only output.
Captures and measurements are under engine/build/checks/ssgi-temporal/.

### Point-shadow brightness after temporal filtering

The fixed camera at 1920 × 1080 and 0 EV used 8 IGN rays and 24 warm-up frames per trace range. RenderDoc measured the center of the floor
shadow at (850, 975) before tone mapping. Direct lighting and diffuse IBL were both zero with 100% point shadow strength. Reducing strength
to 90% added 0.03128 of direct luminance to the floor but left the underside of the matte sphere at zero in Direct Only.

With full shadows, temporal SSGI measured 0.00000, 0.01363 and 0.04038 on the floor at 1, 2 and 3 m. Cycles measured 0.08069 for one
diffuse bounce. At 3 m, the lower red and green sides of the sphere reached 0.02238 and 0.03902, versus 0.12217 and 0.14104 in Cycles.
A nearby floor patch at (825, 963) already exceeded the Cycles one-bounce reference (0.05367 versus 0.03051), so a uniform gain would
increase that local error. Retain full point shadows as the baseline for a light-space diffuse bounce experiment.
Captures and measurements are under engine/build/checks/cornell-point-shadow-recheck/.


Run the occluder case before choosing temporal quality settings.

### Point Light RSM

Enable **Render > Passes > Point light RSM** in the Debug Menu. **Max RSM lights** limits the nearest shadow-casting point lights captured in PBR
mode. Fast Gather shares **Samples per pixel** across the captures. The point shadow cubemap budget also limits capture count.
It writes diffuse reflectance and normals alongside the original six 512 × 512 depth faces, samples 256 equal-solid-angle directions,
and gathers one diffuse bounce. When a capture is available, this mode replaces SSGI in Final and Indirect Only. It is disabled by default.

At 1920 × 1080, 0 EV and 100% shadow strength, RenderDoc verified that all six depth slices matched the depth-only capture byte for byte.
The 221 contributing samples also matched after moving the camera 0.30 m. At the original pose, linear luminance in the 5 × 5 floor patch
at (850, 975) was 0.04038 with SSGI at 3 m, 0.48125 with RSM and 0.08069 in Cycles with one diffuse bounce. On the lower red and green
sides of the sphere, SSGI measured 0.02238 and 0.03902, RSM measured 0.06467 and 0.07852, and Cycles measured 0.12217 and 0.14104.

At the center floor pixel, an offline ray-triangle test against the scene GLB attributed 0.41804 of the 0.48127 to samples blocked by the
matte sphere. Masking all obstructed samples in this offline calculation left 0.05763. That capture used a gather without secondary
visibility. The RSM path excludes glossy reflection and emissive indirect lighting.

The full-resolution gather took about 6.00 ms in RenderDoc replay on the RTX 3070 Ti Laptop GPU, excluding the capture. Showcase Debug
and Release built, all new shaders compiled with both flag sets, and GPU-based validation reported no warnings or errors during RSM toggles
and resize. Captures, HDR measurements, the visibility diagnostic and the tone-matched comparison are under engine/build/checks/cornell-point-rsm/.

### Point Light RSM secondary visibility

The gather now rejects blocked segments between virtual point lights and receivers using a world-space triangle BVH without hardware ray
tracing. The BVH uses opaque imported mesh draws, including their current world transforms. Masked meshes, procedural terrain and instanced
foliage are outside the prototype's occluder set. Fixed endpoint trims of 6 mm and 12 mm were verified on the Cornell scene scale.

The fixed 1920 × 1080 comparison used 0 EV, 100% shadow strength and 256 RSM directions. RenderDoc confirmed byte-identical direct shadow
cube faces and RSM samples across the visibility change. The center floor shadow patch measured 0.05961 with visibility, from 0.48125
previously and 0.08069 in Cycles. The lower red and green sides of the sphere measured 0.06249 and 0.07239, compared with 0.12217 and
0.14104 in Cycles. An independent CPU triangle test over 100 pixels matched GPU luminance within 0.000095 in all four measured patches.
Debug and Release built. D3D12 GPU validation reported no warnings or errors through transform changes, in-flight BVH replacement,
hidden geometry, mode toggles, and resize.

The gather took about 310 ms in 1080p RenderDoc replay on the RTX 3070 Ti Laptop GPU. The discrete emitters leave visible contours in the
shadow, and the full-resolution traversal is a reference experiment. The comparison and measurements are under
engine/build/checks/cornell-point-rsm-visibility/.

### Half-resolution Point Light RSM

The initial Fast Gather used half-resolution gathering and temporal accumulation by default. The Debug Menu has a
**Full-resolution reference** checkbox for the 256-candidate path. The fast gather selects eight candidates from 256, covers all
candidates over 32 frames at a stable pixel, and reprojects irradiance before applying per-pixel material reflectance during the full-size
resolve. The history rejects incompatible depth, normals and motion, and resets on changes to the point light or the occluder BVH.

A matched 1920 × 1080 Release capture at 0 EV and 100% shadow strength used the same direct HDR lighting, camera, shadow cubemap and
VPL data. The median of five RenderDoc GPU replays was 309.705 ms for full RSM and 6.504 ms for fast RSM. The fast timings were 0.009 ms
for sample preparation, 6.281 ms for the 960 × 540 gather and temporal accumulation, and 0.217 ms for full-size resolve.
The totals exclude the point-shadow capture and the rest of the frame.

After 128 warm-up frames, the center floor shadow averaged 0.05822 linear luminance versus 0.05961 in the full reference. A floor region's
RMS difference from the full reference fell from 0.05453 on the first frame to 0.00326 after warm-up. The lower red side of the sphere
measured 0.05436 versus 0.06249 and retained some visible noise. Captures and metrics are under engine/build/checks/cornell-rsm-fast/.

Showcase built in Debug and Release. D3D12 GPU validation passed the mode switch, light and geometry changes, explicit history reset, and
resize to odd frame dimensions, with zero warnings and errors. RenderDoc confirmed reuse across camera movement and resets after changing
the light and opaque occluder.

### RSM motion stability and indirect shadow bands

Direct Only showed a single shadow under the matte sphere in Cornell Box Spheres. The same view in Indirect Only showed concentric bands
in the fixed 256-VPL reference. The fast path now offsets emitters within their angular footprints while accumulation is active. History
reprojection checks the actual lookup bounds and weights taps by depth and normal agreement. The resolve blends a 3 × 3 neighborhood
using depth and normal weights to suppress noise on compatible surfaces.

A matched 1080p camera sweep used 960 × 540 gather, eight samples, 0 EV, 100% point shadows, and SSR disabled. The high-frequency
luminance error relative to the fixed-VPL reference fell from 0.00414 to 0.00248 during movement after 96 warm-up frames. The overall
moving luminance RMSE changed from 0.00655 to 0.00671. The stationary comparison showed softer bands under the sphere. Captures and
metrics are under `engine/build/checks/rsm-motion-stability/`.

### Sphere shadow terminator

The matte sphere had smooth G-buffer normals and a faceted lighting transition in full RSM with BVH visibility. The same transition was
smooth with RSM visibility disabled. A temporary 48 × 24 mesh reduced the visible facets in the matched 1080p captures. The tracked
scene uses the original 24 × 12 mesh with 528 triangles per sphere for the renderer-side comparison. The matched captures are under
`engine/build/checks/rsm-sphere-facets/`.

The G-buffer stores a smooth-surface offset derived from interpolated vertex tangent planes alongside the geometric normal. RSM uses a
bounded fraction of the offset to start grazing visibility rays above the rasterized face. The reconstructed receiver and the emitter
endpoint remain the inputs to the lighting calculation. This adds four bytes per pixel to the geometry target.

On the original asset, the matched full-RSM capture reduced high-frequency display-luma RMS from 0.2296 to 0.0424 on the matte sphere.
G-buffer normals, Direct Only, and Indirect Only with BVH visibility disabled matched byte for byte. The 365 × 75 floor contact crop
also matched byte for byte in full RSM and in both Final captures. The comparison is under `engine/build/checks/rsm-sphere-facets/engine-tangent-origin/`.

### RSM emitter footprint visibility

RSM sample preparation now captures four nearby endpoints per virtual light. It rejects taps across depth and normal discontinuities
and falls back to the center for invalid taps. The center still provides the flux and form factor. Fast Gather estimates visibility
with one query per selected emitter and accumulates different taps over time. Full-resolution reference traces two opposing taps
per emitter to estimate partial visibility.

At 1080p, 0 EV and 100% point shadow strength, the full-reference floor crop's high-frequency display-luma RMS fell from 0.6975 to
0.5222. Four taps yielded 0.4028 but increased the median GPU replay draw time from 317.75 ms to 1165.98 ms, compared with 613.96 ms
for two taps. Fast Gather at 960 × 540 and eight samples showed a subtler change, with more fine grain in the static crop. Its RSM
draws took 6.59 ms versus 6.18 ms. The measurements use five RenderDoc replays per capture. Captures and matched stills are in
`engine/build/checks/rsm-soft-visibility/`.

### Point RSM importance sampling

The prototype evaluated weighted sampling in fast Gather. Each 8 × 8 Gather tile built a distribution within each stratum from the
center receiver's estimated unoccluded contribution. The distribution reserved 25% for uniform sampling, and Gather compensated by
the actual selection probability. The prototype was removed after testing. Fast Gather uses uniform stratified sampling with eight
samples by default.

Matched Cornell Box captures used 1920 × 1080 at 0 EV, a 960 × 540 Gather, 100% point shadows, and 96 warm-up frames. Median GPU
replay time for sample preparation, distribution building when active, Gather, and resolve was 6.56 ms for uniform 8, 6.99 ms for
weighted 8, and 4.14 ms for weighted 4 on the RTX 3070 Ti Laptop GPU. The totals exclude the point-shadow capture and other passes.
Stationary floor-contact high-frequency display-luma RMS was 0.31, 0.41, and 0.70 on the 8-bit scale, respectively. Weighted 8 had
lower high-frequency RMS on the three sampled moving frames, while weighted 4 had higher RMS than uniform 8 on all three.
RenderDoc verified positive probabilities and normalized strata in all 8,160 tiles for the observed weighted captures.
D3D12 GPU validation reported no warnings or errors while switching sampling modes and Gather resolutions at 641 × 361. Captures,
GPU timings, and image measurements are under `engine/build/checks/rsm-importance/final/`.

### GPU-local Point RSM visibility buffers

The node and triangle SRVs now use DEFAULT heaps. The Direct queue copies their data from temporary upload buffers when the
visibility BVH changes. Upload staging is kept alive by the command-list pool until the submission completes, and the RSM pass
continues to retire replaced shader buffers against the frame fence.

On the RTX 3070 Ti Laptop GPU, the matched Cornell Box Gather at 960 × 540, eight uniform samples, 0 EV and 100% point shadow
strength measured 6.197 ms on the UPLOAD heap and 6.198 ms on the DEFAULT heap. These are medians of 14 RenderDoc replays per
configuration after two warm-up replays per block, with the configurations replayed in both orders. The timer covers only Gather.
The measured difference was within replay variation. Both BVH buffers (61,016 bytes combined), the HDR Gather output, and the
displayed frame matched byte for byte. Showcase Release built without warnings, and D3D12 GPU validation reported no warnings or
errors when switching visibility and replacing BVH buffers across consecutive frames. Evidence is under `engine/build/checks/rsm-bvh-gpu/`.

### Checkerboard Point RSM Gather

The optional **Checkerboard** update pattern reuses reprojected irradiance on alternating Gather pixels with temporal accumulation
enabled. Reuse requires depth- and normal-compatible history with sufficient support from pixels that actually traced in the prior
frame. Pixels without usable history trace the normal sample count. Sampling advances once per frame pair to preserve the walk
through each stratum. Changing the mode resets history. The regular Gather remains the default.

The Cornell Box comparison used Release on the RTX 3070 Ti Laptop GPU, 1920 × 1080 output, 960 × 540 Gather, 0 EV, and 100% point
shadow strength. Median Gather-only timings from five RenderDoc replays for 4, 8, and 16 uniform samples were 3.44, 6.21, and
11.72 ms with bounce visibility and 0.15, 0.21, and 0.33 ms with it disabled. At eight samples, checkerboard changed Gather from
6.45 to 5.74 ms in the stationary capture and from 5.75 to 5.22 ms in the sampled camera-motion frame. Reuse reached 50% and 34.1%
of valid pixels. The tested stationary contact crop had slightly stronger high-frequency variation with checkerboard.

An opaque panel moved between the red wall and the matte sphere. The BVH revision reset history, so both modes traced all pixels.
The measured frame was 6.23 ms with regular Gather and 6.24 ms with checkerboard, and all three sampled display frames matched byte
for byte. Showcase Release built without warnings, and D3D12 GPU validation reported no warnings or errors through mode toggles,
camera motion, and BVH updates at 641 × 361. Captures and comparison data are under `engine/build/checks/rsm-checkerboard/`.

#### Stationary Gather cost

The Release follow-up used the same Cornell Box settings at eight uniform samples. RenderDoc replayed each of two consecutive
frame phases seven times after warm-up. The table reports the mean of the two phase medians. Separate instrumented captures
counted waves with at least one valid Gather pixel entering the fresh-trace branch.

| Update pattern | Reused pixels | Waves entering fresh trace | Gather with visibility | Gather without visibility |
| --- | ---: | ---: | ---: | ---: |
| Full update | 0% | 100% | 6.51 ms | 0.206 ms |
| Checkerboard | 50% | 100% | 5.76 ms | 0.194 ms |
| Alternating 64 × 16 pixel tiles | 50% | 50% | 4.00 ms | |

All valid checkerboard waves mixed fresh and reused pixels. The tile experiment kept the same traced pixel fraction with no
mixed waves and reduced Gather time by a further 30%. Disabling visibility removed about 5.56 ms from checkerboard Gather,
including the traversal and its associated shader work. These timings do not split instruction cost from memory stalls.
The tile pattern ran only in an isolated shader copy for GPU timing. Captures and replay results are under
`engine/build/checks/rsm-gather-cost/`.

#### 64 × 16 tile update pattern

**Render → Passes → Point light RSM → Update pattern** offers **Every pixel**, **Checkerboard**, and **Tiles 64x16** when
temporal accumulation is enabled. Tiles alternate in Gather coordinates and reuse only compatible history from previously
traced pixels. Missing history traces the normal sample count. Switching patterns resets history.

The comparison rendered 49 consecutive Indirect Only frames per mode from the same camera poses, with a lateral motion
of up to 0.42 m and a yaw of up to 8°. Both runs used eight samples, 1920 × 1080 output, 960 × 540 Gather, 0 EV,
100% point shadow strength, and bounce visibility. SSGI and SSR were off to isolate RSM. Gather timings come from
one stationary and six moving frame captures, with seven counter replays per capture and the first two discarded.

| Update pattern | Stationary Gather | Moving Gather (median) | Moving history reuse (median) |
| --- | ---: | ---: | ---: |
| Checkerboard | 5.35 ms | 5.35 ms | 34.6% |
| Tiles 64 × 16 | 3.85 ms | 4.20 ms | 42.4% |

Tiles reduced Gather time by 28% in the stationary frame and 22% in the sampled motion. Both modes retained local grain
around the matte sphere and on surfaces entering the view. The comparison showed no visible tile grid. The luma change
in the cross-mode difference at nominal tile seams was within 1% of the change at adjacent rows and columns in the
central crop. The median per-frame mean absolute luma difference across modes was 0.39 on the 8-bit output scale.
The results cover this camera path. Capture files, the split-screen animation, and measurements are under
`engine/build/checks/rsm-tiles/`. Showcase Release built successfully. D3D12 GPU validation at 641 × 361 reported zero
warnings or errors when switching update patterns and toggling temporal accumulation.

### Multi-light Point RSM and camera order

Cornell Box has a second, blue fill light that can be enabled under **Render > Lights > Point lights**. It starts disabled to preserve the
single-light comparison preset. At 1920 × 1080, 0 EV, 100% shadow strength and half-resolution Fast Gather, the ceiling-only and fill-only
captures each used eight samples per Gather pixel. The combined capture used four samples for each light. Indirect Only showed both contributions.
With both lights enabled and **Max RSM lights** set to one, the capture matched the closer, fill-only image byte for byte.

With the point shadow budget set to one, the nearer light owned the cubemap. Moving the camera changed the selected light. Direct Only also
matched byte for byte with tiled and untiled lighting across multiple mask words. Release Showcase and Editor builds passed. D3D12 GPU
validation reported zero warnings or errors at 641 × 361, including a three-light Gather and full-resolution reference capture. Evidence is
under `engine/build/checks/multi-point-rsm/`.

### SSGI elevation sampling

The Release comparison on `cornell_box_spheres` used the scene camera, 1920 × 1080, 0 EV, 100% point shadow strength,
and eight IGN rays. SSR and TAA were disabled to isolate diffuse GI. Luminance is measured in linear HDR before tone mapping.
The mean in a 5 × 5 floor patch centered at `(850, 975)` was 0 with direct lighting alone, 0 with SSGI at 1 m,
0.0394 with SSGI at 3 m, and 0.0571 with half-resolution RSM at eight samples. The recorded Cycles one-bounce value is 0.0807.
At `(825, 963)`, 3 m SSGI already gives 0.0554 against the recorded Cycles value of 0.0305. A single gain cannot match both patches.
The point-light attenuation difference still applies to the comparison with Cycles.

The SSGI ray sequence now shifts within the equal-area elevation strata as well as rotating in azimuth. After 128 stationary
frames at 3 m, the rear-wall strip at `x=815..1099, y=330..619` shows weaker horizontal bands. The RMS residual of its
row-mean indirect luminance against the rows 12 pixels above and below fell from 0.02684 to 0.00788. The mean dropped from
0.332 to 0.330, and direct HDR was byte-identical. Ray count, trace range, and probe spacing are unchanged.

The nine matched moving poses stepped sideways by 0.025 m and yawed by 0.7° per frame. The median RMS band residual on the
rear-wall strip at `x=825..979, y=310..604` fell from 0.03937 to 0.01127. With temporal accumulation disabled, the stationary
frame and all nine moving frames matched byte for byte in the filtered indirect target. DXC compiled with the Debug, Release,
and Deploy optimization and debug-info flags. GPU cost and the outdoor scenes remain unmeasured for this change.
The stationary and motion A/B previews are under `engine/build/checks/cornell-ssgi-elevation/`.

### Hybrid SSGI and Point RSM

**Render > Passes > SSGI > Hybrid with Point light RSM** enables the blend when both passes are active and a Point RSM capture is available.
The filtered fraction of accepted screen hits weights SSGI. Hits near the viewport boundary fade smoothly, and dark hits still count.
The composite blends the two material-weighted HDR outputs. Without a capture, SSGI supplies the result. The default is off.

The Release run used `cornell_box_spheres` at 1920 × 1080, 0 EV, and 100% point shadow strength with SSR and TAA disabled.
SSGI used eight IGN rays at 3 m. RSM used eight samples, half-resolution Gather, bounce visibility, and one ceiling light.
After a 24° turn and a 0.15 m lateral move, the red wall occupied only a sliver at the left of the frame. In a 13 × 13 patch on
the shaded side of the matte sphere centered at `(105, 925)`, mean linear HDR luminance was 0.00096 with SSGI, 0.05131 with RSM,
and 0.05000 with Hybrid. Red minus green was −0.00057, 0.02508, and 0.02441 respectively.

| Mode | Median GPU time for the GI command lists |
| --- | ---: |
| SSGI | 14.00 ms |
| RSM | 2.41 ms |
| Hybrid | 16.44 ms |

The timing run used stationary frames on the RTX 3070 Ti Laptop GPU. The numbers exclude Point Shadow capture, Deferred Lighting,
and postprocessing. Hybrid composite took 0.07 ms. The stationary RGB samples stayed within the component-wise bounds of the two
input textures with temporal accumulation enabled and disabled. Final rendered successfully. With RSM unavailable, the largest
RGB difference from the standalone SSGI run was 0.00049 across the three saved poses. The single-light blend is an approximation.
SSGI can also capture lighting from sources outside the set of point lights selected by RSM.
The captures and timing logs are under `engine/build/checks/hybrid-gi/`.

#### Multi-light quality check

The Release checks used 1920 × 1080, 0 EV, 100% point shadow strength, eight SSGI rays at 3 m, and eight half-resolution RSM samples.
SSR and TAA were disabled. The Cornell runs toggled the white ceiling light and kept the blue fill enabled. The one-light RSM budget
captured the blue fill in both runs. Subtracting the fill-only frame from the frame with both lights isolated the ceiling-light contribution.

| Cornell receiver patch | Ceiling light in SSGI, linear luminance | Ceiling light in Hybrid, linear luminance | Retained by Hybrid |
| --- | ---: | ---: | ---: |
| Rear wall | 0.34551 | 0.18142 | 53% |
| White floor | 0.11283 | 0.07173 | 64% |
| Matte sphere | 0.02607 | 0.00504 | 19% |

The matte-sphere patch covers `x=760..780, y=865..885`. With both lights captured, its total indirect luminance rose from 0.02880 to
0.08282 in Hybrid. The one-light blend attenuates the SSGI contribution from the uncaptured ceiling light even though the RSM estimate
contains only the blue fill.

In `many_lights`, the four-light RSM budget retained the same captures over the 0.65 m, 8° camera move. The far gallery crop in four
stationary frames had mean HDR luminance of 0.000408 in SSGI, 0.000065 in RSM, and 0.000099 in Hybrid. Its temporal luminance RMS was
0.000040, 0.000002, and 0.000007 respectively. Hybrid retained some local bounce and added less frame-to-frame variation than SSGI
in this crop, while the darker indirect result suppressed several distant colored accents. The differences were subtler in the combined
HDR lighting. Captures, previews and raw measurements are under `engine/build/checks/hybrid-gi-quality/`.

#### Preserve lights outside the RSM capture set

Hybrid deferred lighting splits the two SSGI source textures using the actual reflective capture set. Both contributions use the
same screen-space ray hits and surface history, with separate radiance histories. The composite adds the uncovered SSGI result
in full and blends only the covered result with Point RSM. A change in the captured set invalidates both radiance histories.
The extra targets are allocated on the first active hybrid frame.

The Cornell rerun used the one-light RSM budget and the same ceiling and fill isolation. On the matte-sphere patch, the Hybrid
ceiling-light increment went from 0.00504 before the fix to 0.02607 after it, with 0.02608 from ceiling-only SSGI. The uncovered
SSGI buffer independently measured 0.02608. The rear-wall and floor increments kept 97% and 98% of ceiling-only SSGI respectively.

The stock `village_street` run had no point lights and fell back to SSGI. Toggling Hybrid produced a maximum RGB delta of 0.000031
in the saved HDR frames. A bench-only, shadow-casting point light activated one RSM capture without editing the scene file.
Subtracting the sun-off frame isolated sunlight in SSGI and Hybrid. Across 14,561 sampled pixels where the standalone sunlight
increment exceeded 0.005, mean linear luminance was 0.018613 in SSGI and 0.018606 in Hybrid. The uncovered buffer matched the SSGI
increment at those samples. The village Final capture also ran with Hybrid and SSR active.

The Release Showcase build finished without warnings. The HDR captures, previews, and measurement script are under
`engine/build/checks/hybrid-gi-source-split/`.

#### Fixed samples per captured light

Fast Gather exposes **Samples per light** with 8, 16, and 32 samples per Gather pixel for each captured light.
Each light's pool is split into equal strata and one representative is evaluated from each stratum. Adding a light leaves the other
lights' sample counts unchanged. The light cap comes from the RSM capture limit and point-shadow cubemap budget.
Full-resolution reference still evaluates the entire candidate pool.

In Release on `many_lights`, the comparison used a stationary 1080p camera, 960×540 Fast Gather, 0 EV, 100% point-shadow strength,
and temporal accumulation. Temporal variation is the luminance RMS across four HDR frames, divided by mean luminance over the
same lit region. The previous four-light capture with 8 total samples measured 3.17%.

| Samples per light | Captured lights | Samples per Gather pixel | Temporal variation | Median Point light RSM GPU time |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 4 | 32 | 1.63% | 2.94 ms |
| 16 | 4 | 64 | 1.05% | 5.41 ms |
| 32 | 4 | 128 | 0.74% | 9.79 ms |
| 32 | 8 | 256 | 0.68% | 18.76 ms |

The timing covers candidate generation, Gather, and Resolve. Point-shadow capture is timed separately. The eight-light row
uses a different set of lights. Captures and analysis are under `engine/build/checks/rsm-samples-per-light/`.

#### Many Lights camera pass with 96 point shadows

The scene enables shadows on all 96 point lights and uses a 96-cubemap budget. The D3D12 DSV heap holds the six face views per
cubemap alongside other scene depth views. Deferred Lighting packs RSM membership with the per-light shadow slot.

On the RTX 3070 Ti Laptop GPU in Release, each run moved the camera 0.65 m sideways and yawed 8° over 60 frames at 1080p.
Fast Gather ran at 960×540 with temporal accumulation, bounce visibility, 0 EV, and 100% point-shadow strength. All 61 camera
poses rendered 96 point shadow maps and captured the same four lights for RSM in the same order. GPU timings came from separate
passes over the same camera path with readbacks disabled. PointShadow took 2.05–2.10 ms at the median.

The noise comparison tracks 819 continuously visible receiver points at least 16 m from the starting camera, with mean linear
luminance above 0.00005 in the 32-sample run. RMS and P95 are based on absolute luminance deltas between captures two frames apart,
normalized by mean patch luminance. The two more expensive settings reduce most small variations, while the largest changes
remain similar across all settings. Mean patch luminance stays within 0.1%.

| Samples per light | RSM median | RSM P95 | Luminance delta RMS | Luminance delta P95 |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 1.47 ms | 1.65 ms | 9.73% | 7.0% |
| 16 | 2.57 ms | 2.91 ms | 9.62% | 5.2% |
| 32 | 4.44 ms | 5.15 ms | 9.54% | 3.7% |

The frame data, timings, and animated comparison are under `engine/build/checks/rsm-motion-many-lights/`. The animation adds
7 EV to the isolated indirect output for display.

#### Hybrid blend quality against Cycles

Hybrid now weights screen-space ray coverage by the estimated bounce from captured lights. The composite uses an unshadowed Lambert
estimate in the alpha channel of the existing RSM source texture to limit excessive RSM bounce. This estimate avoids transferring the
point shadow boundary into indirect lighting.

Matched Release captures at 1080p and 0 EV used 100% point-shadow strength and eight samples per captured light. The Cycles
one-bounce result was scaled to match the direct luminance on the rear wall. The table shows mean indirect luminance in linear HDR.

| Receiver patch | Previous Hybrid | Updated Hybrid | Cycles one bounce |
| --- | ---: | ---: | ---: |
| Floor under matte sphere | 0.03231 | 0.05722 | 0.06886 |
| Lower matte sphere | 0.05931 | 0.06342 | 0.10717 |
| Lit rear wall | 0.49633 | 0.25365 | 0.23669 |
| Lit floor | 0.36314 | 0.20802 | 0.19395 |

The comparison sheet and measurements are under `engine/build/checks/cornell-hybrid-mix/`. These measurements cover a static pose.

#### RSM visibility and resolve experiments

Matched Release runs at 1080p used one point light, 960 × 540 Gather, temporal accumulation, 0 EV and 100% point-shadow strength.
The table compares two-frame luminance deltas on reprojected matte-sphere points during a 0.24 m, 4° camera move. GPU times
cover sample preparation, Gather and Resolve, using the median of two run medians with capture readbacks disabled.

| Samples per light | RSM GPU time | Sphere luminance delta RMS |
| ---: | ---: | ---: |
| 8 | 2.26 ms | 0.002878 |
| 16 | 3.81 ms | 0.001970 |
| 32 | 6.82 ms | 0.001366 |

Equal-area inner and outer visibility taps left the concentric bands visible in the 256-candidate reference. A 13-tap resolve
reduced sphere variation at 16 samples by 28% and increased floor variation by 37% on the moving path. Both prototypes remain
in the benchmark directory, `engine/build/checks/cornell-rsm-disk-ab/`, with the captures and measurement logs.

#### RSM candidate pool density

The same Cornell camera move compared candidate pools of 256, 512 and 1024 per light. Fast Gather used 8 or 16 candidates per
pixel at 960 × 540 with temporal accumulation and 100% point-shadow strength. The 256-candidate still matched the previous capture
byte for byte. The full-resolution diagnostic evaluated each entire pool with visibility and without temporal history.

Relative to 256 candidates, 1024 reduced the full-resolution floor luminance residual after an 11 × 11 box filter by 16%. The
bands are visibly softer in the diagnostic image. Fast Gather with 1024 candidates increased two-frame luminance delta RMS on
tracked sphere points by 27% at eight samples and 24% at sixteen. With 512 candidates those motion deltas were within 1% of
the 256-candidate results. The tested pool sizes were scoped to the benchmark. The matched captures, timing runs, and analysis are
under `engine/build/checks/cornell-rsm-pool-density/`.

#### RSM history length debug view

The Debug View menu displays effective Fast Gather history length from the accumulated irradiance alpha channel. Red indicates
one frame, green indicates the 32-frame cap, and black indicates unavailable history. The view uses the Gather texture directly
and draws at the current viewport size.

The matched Cornell Box run used a 256-candidate pool, eight samples, 960 × 540 Gather and 100% point shadows. The median effective
length stayed at 32 on 1,872 matte-sphere points and 676 floor points, including the five percent largest luminance changes during
the camera move. The visualized history shortened along object silhouettes and newly exposed surfaces. The captures and measurements
are under `engine/build/checks/cornell-rsm-history/`.

#### Fast Gather defaults

Fast Gather defaults to the full render resolution (1920 × 1080 at 1080p) and 16 samples per captured light. The Debug Menu exposes
the Gather resolution and sample count.

#### Contact-hardening direct shadows

Point-light PCSS estimates the blocker separation in the existing depth cube and filters according to the source radius in meters.
Narrow footprints use the existing PCF filter. Cornell Box Spheres authors a 0.35 m source radius for its ceiling light. Older point
lights have a zero source radius and use PCF. The Point shadows pass settings can switch all point lights to PCF for comparison.

Directional lights default to the existing PCSS implementation with a 1° angular radius. The Editor persists the selected filter
and angle. Both shadow passes offer Unfiltered for comparison. It reads one nearest depth texel per sample with the existing bias.

The Release comparison used the scene camera at 1920 × 1080, 0 EV, 100% point-shadow strength, and Software Pixel GI with REBLUR.
The initial sparse PCSS filter produced visible bands. Bilinear-weighted blocker samples and 48 weighted visibility taps smooth
the transition at 0.35 m while retaining the dark floor contact under the matte sphere. At 0.70 m the near-contact area still
loses contrast. On the RTX 3070 Ti Laptop GPU, median Deferred Lighting time was 0.38 ms for PCF, 1.02 ms for the initial PCSS
and 1.77 ms for the refined PCSS at 0.35 m. With GI disabled, PCF and PCSS with a zero source radius produced identical final frames.

The Release Editor and Showcase builds, deferred lighting shader variants, and directional resolve and culling shaders passed.
Directional Unfiltered, PCF and 1° PCSS were captured in `test_pbr_material` at +1 EV. Captures and logs are under
`engine/build/checks/point-shadow-pcss/`.

### Second diffuse bounce in Software Pixel GI

The Pixel Rays settings expose one or two diffuse bounces and default to one. The second ray starts at the first hit, samples a
cosine-weighted hemisphere, and evaluates the directional light and its visibility at the second hit. The combined signal uses the
same REBLUR pass and first-hit distance as the single-bounce mode. Switching modes resets GI history.

The Intel Sponza Release comparison used one primary ray per pixel at 1920 × 1080, 0 EV, and sunlight only. Under the right arch
at (902, 420), REBLUR output increased from 0.01664 to 0.02003 in linear luminance. Cycles measured 0.01766 and 0.01982 with one
and two diffuse bounces on the same patch. The second-bounce increment in Boreal exceeds the Cycles increment on this patch.
Over 96 measured frames on the RTX 3070 Ti Laptop GPU, the median GI time rose from 26.79 to 62.57 ms. The extra ray generation
and tracing took 35.25 ms, including 22.69 ms for closest hits and 11.43 ms for sun visibility. These timings come from the
engine's D3D12 timestamp queries. Single-frame PIX playback measured 47.71 and 110.55 ms for the entire GI scope, with 62.31 ms
in the second-bounce scope. The Release Showcase build and all five DXC shader variants passed. Measurements and PIX captures
are under `engine/build/checks/sponza-second-bounce/`.
