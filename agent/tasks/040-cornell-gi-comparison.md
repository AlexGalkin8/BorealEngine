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
| SSGI / SSIL | Trace diffuse directions in camera depth, read direct HDR, filter, and test temporal stability. | EEVEE screen-space approximation verified at the fixed camera. Boreal implementation and camera-motion checks pending. |
| RSM / LPV | Gather one bounce from a point-light capture. Evaluate volume propagation separately with an RSM as input. | Pending |
| World-space software GI | Compare voxel and local SDF representations for off-screen hits and secondary visibility. | Pending |
| Runtime hardware RT | Validate adapter support, static BLAS/TLAS, and a visibility query. Compare one-bounce RTGI, dynamic probes, and a path-traced reference. Evaluate path resampling and radiance caching once the reference works. | Pending in Boreal. External OptiX reference available. |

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

Start Boreal's screen-space comparison with opaque HDR lighting, camera depth and normals at the existing deferred pass boundary. Add a switchable indirect-only view and run the camera and occluder cases before choosing quality settings. The light-space comparison can reuse the point shadow pass's six depth views for RSM.
