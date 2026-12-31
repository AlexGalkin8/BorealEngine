# 083 — Boreal Engine v0.1.0

**In validation** · P0 for M6 · [Roadmap](../Roadmap.md) · [Windows preview evidence](083-windows-validation.md)

## Renderer prerequisites

1. Implement the transient resource pool. Respect GPU completion when reusing
   textures and buffers. Keep imported resources and persistent history separate.
2. Build the [incremental Render Graph](../TechnologyRoadmap.md#incremental-infrastructure-prototypes).
   Declare reads and writes, compile dependencies, track lifetimes and transitions,
   then execute passes in dependency order.
3. Move geometry, lighting, translucency and postprocessing into the graph.
   Compare fixed reference frames at each step. Exercise pass toggles, history,
   resize, debug views and scene transitions before retiring redundant paths.

## Project and pass polish

- [x] [Audit experimental software tracing settings and obsolete paths](../reviews/2026-12-29-software-tracing.md).
  Check saved options, effective lighting plans, fallback dependencies and allocation sizes on CPU.
- [x] Isolate optional sky and hit lighting pipelines and retire idle tables after 30 submitted frames.
  [Cache checks](../../engine/tests/render/README.md#tracing-cache-check) cover unavailable shader
  combinations and retirement behind the last Direct fence. On D3D12 with GPU validation, the
  cache buffers occupied 8 MiB for local Full BRDF, 40 MiB with reflection sharing, 76 MiB with
  both complete caches and zero after idle retirement. A separate six-frame offscreen run of
  `test_pbr_material` at 160 × 90 confirmed the expected buffer sizes across mode changes.
  The scene test used a local Intel Iris Xe adapter override with the D3D12 debug layer enabled
  and GPU-based validation disabled.
- [x] Restore only supported sky distances and reflection resolutions. Keep fixed 1080p for diffuse.
  Check the four saved pairing combinations, 64 shadow eligibility combinations and the
  [recorded batches](../../docs/tools.md#ray-tracing-diagnostics). The Intel Iris Xe test above
  passed six additional frames covering cache exclusions, CSM, paired sun and point shadows,
  both primary producers and switches back to Primary and Off.
- [x] Remove unused SSGI confidence propagation and the SSR depth copy. Optimized DXC output
  matched byte for byte for both trace shaders. Compare the spatial and temporal filters
  with linear and hierarchical traversal on `test_pbr_material` at 160 × 90 on Intel Iris Xe.
  Of 20 RGBA8 captures of raw and filtered SSGI previews, reflection hits and Final, one channel
  of one Final pixel differed by one step. Repeating the original shaders reproduced that variation.
  All 20 frames of that repeat matched the updated shaders byte for byte.
- [x] Bound [shared traversal scratch and local denoiser history](../../docs/rendering.md#tracing-scratch-and-history).
  The focused D3D12 checks used Intel Iris Xe, the debug layer and CPU validation. Shared
  spill storage reached 56 MiB at 262,401 input rays. Direct, indexed and sorted queries
  passed with 327,693 rays, including a partial final group. A separate 65,537-triangle
  traversal passed all four leaf budgets. Check GPU time separately on the release target.
  The [scene test](../../engine/tests/render/README.md#tracing-cache-check) at 160 × 90
  reduced local history for both NRD paths from 1,536 to 384 KiB. It confirmed stable
  texture IDs at 1 and 4 spp, bilateral fallback with the NRD DLL absent and idle retirement.
  Three paired 78-frame runs compared the previous four-texture policy against lazy
  allocation using the same updated traversal. The largest relative change in frame-mean
  Final RGB8 luma was 0.02344% across policies and 0.02932% between repeats of the old policy.
  Individual channels differed by up to 41/255 in both comparisons. This is an offscreen
  check of the history policy. Fullscreen performance and HDR parity remain open.
- [x] Bound [diffuse primary and bounce buffers](../../docs/rendering.md#tracing-scratch-and-history).
  At 1080p the diffuse ray and hit pair uses 94.92 MiB at 1–16 spp. The previous
  16-sample payload was 1,518.75 MiB. These are logical buffer sizes, excluding
  the paired reflection range and hybrid screen hits. Three or more surface hits
  reuse one secondary hit array per path, saving another 31.64 MiB per full window.
  The [batch regression](../../engine/tests/render/README.md#tracing-cache-check)
  used Intel Iris Xe, D3D12 CPU validation and `test_pbr_material` at 512 × 288.
  Windows of 14 and 2 samples submitted 2,359,296 diffuse and 147,456 specular
  slots with zero duplicate GI slots. The graph reported 70,778,880 bytes for
  paired rays and 35,389,440 for hits, with a 33,030,144-byte diffuse bounce hit array.
  A separate 160 × 90 harness compared 44 RGBA8 previews and Final frames twice
  with native, three-sample and one-sample windows. Keep the sky cache direction
  tied to the global sample index. With that fix, 41 frames matched byte for byte.
  Differences were confined to six-hit Full BRDF with both caches enabled. Mean
  Final RGB8 luma changed by at most 0.00075% against the matching native run,
  with a peak channel change of 11/255. Repeats at the same size varied by up to
  0.00113% and 11/255. This check does not measure HDR error, GPU time or residency.
- [x] Check [software tracing fallbacks](../reviews/2026-12-29-software-tracing.md#follow-up)
  and pre-tonemap lighting on `test_pbr_material` at 160 × 90 with Intel Iris Xe and
  D3D12 CPU validation. The [switch check](../../engine/tests/render/README.md#tracing-cache-check)
  covered 38 offscreen frames. A separate diagnostic build recorded linear HDR and the
  history flag passed to the denoiser. After a cache switch both signals skipped old
  history on the first frame and used the new history on the next. Switching SSR reuse
  reset only the reflection history. No graph issues or blank display frames were found.
  Seven isolated runs injected conditional DXC errors in private copies of the shaders.
  Each run restored the original source after three frames. Reload recovered both
  caches, GI, reflections and traced sky without restarting, even with no registered
  sky variant. Failure of the unused sky claim variant left Full BRDF reuse enabled. A clean reload of
  complete paths preserved both histories. [Pipeline jobs](../../engine/tests/render/README.md#pipeline-jobs-and-reload)
  also verified that a failed or stale batch does not advance the reload revision.
  When the diffuse generator failed, standalone reflections inherited two surface hits
  instead of one. Use the actual diffuse producer to select the budget and record the
  same plan used for scratch allocation. Across the first three frames, the largest
  relative difference in mean linear reflection luminance against explicit SSGI fell
  from 10.22618% to 0.01145%. The difference for scene HDR fell from 0.31288% to
  0.00033%. A repeat of the explicit SSGI control varied by 0.00739% and 0.00020%
  respectively. Across the seven failure cases in the final build, the largest relative
  differences against matching controls were 0.09167% for HDR scene color and 2.68199%
  for a present software diffuse signal. Each comparison used the first three frames
  before reload. These are frame means, not bounds on individual pixels. Restoring an
  incomplete pipeline set restarts its history even if the missing variant was inactive.
- [x] Align the GI selector, sky tracing and quality controls on the requirements for screen reuse.
  Expose the reflection path used by the last frame. Restore methods before budgets and retain manual
  overrides. [CPU coverage](../../engine/tests/render/README.md#lighting-plan-check) includes unavailable
  ray tracing scenes and saved options for different lighting methods.
- [x] Check [project settings and startup level persistence](../../docs/file-formats.md#check-project-settings-without-a-gpu)
  on the CPU. The editor changed the level in a temporary project and the runtime loader
  read it back through its descriptor. Covered UTF-8 paths, JSON escapes, unrelated and
  duplicate fields, a locked destination, malformed input, and legacy flat settings.
  Verified the Deploy script's option selection separately for array and object layouts
  and an explicit level override. No scene assets were staged during this check.
  The profile, render quality and lighting plan CPU checks passed with Release and Deploy
  defines. See the runtime and packaging checks below.
- [x] Check [scene worker failures and shutdown](../../engine/tests/render/README.md#scene-jobs-and-shutdown)
  on the CPU. Verified blocked activation, retry and draining the queue. An isolated
  ResourceManager test rejected a truncated RGBA texel and prepared a valid one
  with the same worker. Unrelated file importers and registry lookups were stubbed
  to fail the test if called. The Render Thread handoff test also passed.
- [x] Build Release and Deploy Showcase. Verify all seven scenes and 1,025 files in
  the Deploy package. Run the [binary staging check](../../docs/level-transitions.md#packaged-games).
  Missing mesh, material, material texture and environment each stopped staging and
  left the published package, settings and input configuration intact. Restaging succeeded.
- [x] Check Release startup and retry in an isolated Showcase project. A missing startup
  level logged its name and data root and exited with code 1. Selecting `test_pbr_material`
  with a missing texture reported failure and kept `motion_vectors` active. Restoring
  the texture and selecting the same level again cleared the error and switched the
  active level without restarting Showcase.
- [x] Check Release Editor on the RTX 3070 Ti Laptop GPU with an isolated Showcase
  project. Select `oscillating_mesh` in `motion_vectors`, resize the viewport and
  verify the outline, gizmo, Outliner and Details. Enter Play, use Levels to switch
  to `test_pbr_material` and stop. The original level and selection returned.
  Removing one texture from the test copy made Open Level fail without replacing
  `directional_shadows`. Restoring it allowed a retry in the same session.
- [x] Change the startup level to `directional_shadows` and reopen via Recent Projects.
  The startup level, sidebar width and both splits persisted. Fixed the lost
  [viewport preferences](../../docs/editor.md#navigate-the-viewport) and verified
  them after restart. Grid visibility and 2 m spacing, snapping and 0.5 m step,
  light and camera guides, shadow coverage and 9.30 m/s camera speed all matched.
  The World Normal view returned to Final on restart. The original local editor
  profile and project history were restored after testing.
- [x] Exercise Tools > Reload Shaders in a private shader tree. A temporary tint
  appeared only after reload. A forced DXC error kept the tinted pipeline active.
  Restoring the source and retrying brought back the original colors. A later
  batch reloaded 175 pipelines. In a separate run limited to one logical CPU,
  closing Editor with 163 replacements pending exited with code 0 without a
  warning or error. The [pipeline jobs check](../../engine/tests/render/README.md#pipeline-jobs-and-reload)
  also passed, including edits during compilation and shutdown with work queued.
- [x] Exit Editor and Showcase during a scene change. In isolated Release builds,
  hold one import worker on `test_pbr_material` or one LOD worker on an uncooked
  2,048-triangle glTF grid until shutdown starts. In a third case, hold scene
  activation after upload submission. Alt+F4 exited with code 0 in all six
  cases before and after the reload fix. Both jobs completed before GPU idle.
  The recorded fence confirms submission. The GPU may have finished the
  copy before the close request.
- [x] Close Release Showcase during **Tools > Reload Shaders**. With one logical CPU
  and extra compiler work in isolated shader copies, shutdown skipped 138 of
  161 replacements, joined the remaining workers and exited with code 0.
  The pipeline jobs test verified that cancellation kept the live PSO and
  revision intact and that the same source edit could be retried.
- [x] Verify the [lighting controls](../../docs/tools.md#lighting-modes) in Release
  Showcase on `test_pbr_material`. Check GI, sky, bounce and reflection controls,
  three isolated outputs and the return to Final. After reopening, SSGI and
  independent reflections matched **Last frame**. A second restart preserved
  the hybrid request, two surface hits and Sky Bounce off. Software GI ran until
  the explicit one-hit action restored screen reuse. The history check above
  covers temporal invalidation. The frame readback checks the output separately.
- [x] Resolve D3D12 GPU validation warning 1044 in Depth Prepass. When Boreal
  enables GPU validation, Depth and GBuffer bind VB, IB and constants explicitly
  before indexed indirect draws. Shadows and translucency use direct draws.
  On the RTX 3070 Ti Laptop GPU, Release `tracingcachecheck --switches` passed
  all 38 frames on `test_pbr_material` with GPU validation. The separate
  `--cpu-validation` run passed all 38 with packed draws. Both checked GPU
  culling arguments, graph resources, lighting methods and nonempty RGB.
  Neither run reported a D3D12 warning or error.
- [x] Check [AO, shadow and postprocess lifetimes](../../engine/tests/render/README.md#pass-lifetime-check)
  offscreen on D3D12. Verify AO previews, shadow slots and isolated views, TAA history across
  resize, depth preview and AA switches, plus automatic exposure scheduling.
- [x] Run the [offscreen scene transition check](../../engine/tests/render/README.md#scene-transition-check)
  with the D3D12 debug layer on Intel Iris Xe at 160 × 90. The PBR, directional shadow and
  many lights scenes reused the same renderer. Returning to PBR reused the model and
  textures. TAA, sky, diffuse and specular started fresh on return and reused history
  on the second frame. Switching to irradiance enabled AO. Moving a sphere by one meter
  changed 35 pixels in the hard shadow visibility view. Moving it back restored all pixels.
  A separate instrumented run extended the repeat test to 36 rounds (327 frames).
  After warmup, third-frame D3D12MA default heap allocations on each visit held at
  94.70 MiB for PBR, 90.64 MiB for directional shadows and 729.08 MiB for many lights.
  Model cache hits reached 106 with three loads, 13 texture uploads and no evictions.
  Regular command list upload pages reached 134 × 256 KiB in round 28. Total upload
  allocations stayed at 35.06 MiB through round 36. These are offscreen allocation
  samples on integrated graphics. Dedicated GPU residency remains unverified.
- [x] Exercise failed TAA history allocation in an instrumented Release test on the PBR scene.
  Failing the first or fourth history allocation left zero live history textures. With tone
  mapping enabled, the unjittered frame used FXAA. Mean absolute RGB8 differences from
  explicit FXAA were 0.033 and 0.009 levels per channel, compared with 2.869 for AA off.
  With tone mapping disabled, FXAA stayed off. TAA retried on frame two and read previous
  color and depth on frame three. No fault injection is present in the renderer.
- [x] Run `scenetransitioncheck <data-root> --native` offscreen on the RTX 3070 Ti Laptop GPU
  at 1920 × 1080. Intel Sponza, Village Street, many lights and Intel Sponza each
  produced three nonempty frames. TAA started fresh on each visit and read history
  on the next two frames. No Render Graph errors or D3D12 debug layer warnings or
  errors were reported. The separate `--dynamic` check passed at 160 × 90.
  Third-frame D3D12MA default heap allocations were 3841.55, 3803.00, 4099.36 and
  4338.42 MiB. The largest observed sample was 4673.17 MiB on the first frame back in
  Sponza. Its model was reused, texture uploads held at 243 and there were no evictions.
  These snapshots measure allocations only. Readback stalls make the run unsuitable
  for frame pacing or FPS measurements.
- [x] Repeat the native route three times in a single process with `--native-repeat`.
  All 30 frames passed. On each return to Sponza, first-frame default heap allocations
  were 4673.17 MiB and third-frame allocations were 4338.42 MiB. Third-frame upload
  allocations were 12.19, 13.69 and 13.94 MiB. The final cache counters were three
  model loads, seven hits, 243 texture uploads and zero evictions. Keep tracking upload
  pages separately from default heap allocations in longer runs.
- [x] Switch from Intel Sponza to Village Street and back through F6 in windowed
  Deploy Showcase. Both scenes rendered. On a second return, Alt+F4 during the Sponza
  loading overlay exited with code 0. The overlay spans several worker phases.
- [x] Replay queued left button events in the level menu. A CPU check with simulated
  input and UI verified a press and release between updates, focus loss, held clicks,
  release outside the window and input during loading. It covered a nonzero viewport
  origin and the Deploy path. In Release Showcase, clicking Levels and selecting
  `test_pbr_material` from `motion_vectors` and back took one click per action.
- [x] Inspect the 1920 × 1080 swap chain in an instrumented fullscreen Release
  Showcase on the RTX 3070 Ti Laptop GPU. Captured 44 nonempty back buffers
  before Present, including eight loading frames, the first three frames on
  Sponza → Village Street → many lights → Sponza and 24 PBR frames. TAA started
  fresh on each visit and reused color and depth on frames two and three.
  Inspected XeGTAO, compute and raster SSAO, caster motion and sun rotation.
  Rejecting the TAA history transaction in the private build activated FXAA
  only with tone mapping. TAA retried on the next frame and reused history
  one frame later. No graph issues or D3D12 warnings or errors. The window
  lacked foreground focus. Readbacks verify submitted images only. Check
  displayed intervals and focus transitions separately during pacing work.
- [x] Extend the [dynamic scene check](../../engine/tests/render/README.md#scene-transition-check)
  to measure shadow changes outside the moving silhouette. At 160 × 90 and
  1920 × 1080, the revised sphere motion changed 17 and 2,667 pixels with
  unchanged depth and normals in the debug views. Both hard shadow masks
  returned exactly to baseline after restoring the sphere or sun. AO method
  switches and FXAA → TAA recovery passed with the CPU debug layer.
- [x] Diagnose missing Radeon Rays runtime files. The default offscreen route
  completed with SSGI when either the DLL or kernel directory was omitted.
  The two warnings identified the respective paths. Restoring both enabled
  Software GI again. Standard Release output contained both dependencies.
- [x] Audit Render Graph controls and remove the legacy dependency reconstruction.
  Cards and shader inspection share the profiler path table. Shared shadow
  preparation follows the active shadow pass. Deferred lighting consumes AO
  without an extra command list. The Release offscreen tests passed 106 frames
  across the light and native scene routes and both dynamic routes. These
  include Sponza → Village Street → many lights → Sponza at 1920 × 1080.
  No graph issues or D3D12 validation warnings or errors were reported.
  Pixel inspection matched the displayed base color and Final within one RGB8
  step per channel. The pass lifetime check and three device cycles of the
  resource smoke test passed, including waits and signals across three queues.
  A separate CPU test matched 49 recorded node names and checked all eight
  AO input combinations with profiling compiled in and out. Debug and Deploy
  checks covered compilation of the affected translation units. The offscreen
  checks do not exercise interactive UI clicks or measure frame pacing.

- [x] Trim redundant Wide BVH variants and share identical DXIL in Deploy.
  ShaderMake compiled 238 stages across 65 sources, down from 254. Each of the
  16 removed keys mapped to an identical retained blob. Each retained key
  matched its previous bytes. The local Deploy build exposed 205 IDs backed
  by 178 arrays, down from 213 arrays. Raw embedded shader data decreased
  from 2,424,688 to 2,212,300 bytes. These counts describe the generated
  payload before linking. Release Showcase and the Deploy render library built.
  CPU checks passed for the source and cooked registries, DXIL cache, pipeline
  keys, dependency conflicts and repeated packing. The packer rejected missing,
  ambiguous and truncated outputs in an isolated copy.
- [x] Run [pipeline jobs](../../engine/tests/render/README.md#pipeline-jobs-and-reload)
  and [Wide BVH](../../engine/tests/render/radeonwidebvhcheck.cpp) on D3D12
  after the shader cleanup. Release on an RTX 3070 Ti Laptop GPU passed
  reload, intentional compiler errors, rollback and cancellation. The BVH
  fixture passed direct, compacted and sorted queries with 1/2/4/8-triangle
  leaf budgets, with zero validation warnings and errors.
- [x] Audit [Debug, Release and Deploy diagnostics](../../docs/build.md#diagnostics-by-configuration).
  Keep development shader inspection. Strip Deploy reflection at cook time
  and in the runtime compiler. All 205 embedded IDs retained byte-identical
  DXIL program parts. The 178 unique containers shrank from 2,212,300 to
  1,550,544 bytes before linking. Isolated staging checks covered cooked
  builds with and without project shaders and the source fallback. Runtime
  DXC rejected the statistics shader even with a stale source present.
  [CPU checks](../../engine/tests/render/README.md#diagnostics-by-configuration)
  covered resource IDs, optional labels, failed timestamp collection and
  destruction with outstanding timings. The scene job check passed with
  profiling disabled. Keep frame diagnostics available without automatic
  names and identify unnamed resources by ID.

- [x] [Handle failed uploads and window changes](../../docs/rendering.md#frame-output-and-failure-handling).
  The [CPU recovery test](../../engine/tests/render/README.md#render-recovery-check)
  passed for scene fences, rollback, missing back buffers and retry timing.
  Isolated CPU fixtures passed six default texture allocation and upload failures,
  ten texture upload branches, six presentation branches and seven emergency
  shutdown marker failures. Changed translation units compiled individually with
  Debug, Release and Deploy defines. These checks used no GPU.
- [x] Audit assertion side effects and D3D12 command recording failures.
  The [diagnostics check](../../engine/tests/render/README.md#d3d12-diagnostics-check)
  passed with Debug, Release and Deploy defines. The camera check passed in
  Release and Deploy. An isolated CPU fixture exercised 27 recording cases
  including prologue failures and rejected retries. The shutdown fixture
  checked worker draining after device removal. Affected render and engine
  sources compiled individually with Debug, Release and Deploy defines.
  Five D3D12 test sources compiled with Release defines. No test used a GPU.
- [x] Audit background work and resource release on shutdown. Scene preparation
  retains its texture and LOD storage across cancellation and partial submission.
  Concurrent shutdown callers wait for the same worker joins. Play discards stale
  scene requests. Render owners handle a failed Direct submission even with a
  previous valid fence. Picking retains both ends of the readback.
  CPU checks passed 12 times each for scene jobs, render thread handoff, asset
  preparation and seven mock Direct fence cases. The isolated asset check used
  cooked data with unrelated source importers stubbed out. Seven affected units
  compiled individually with Debug, Release and Deploy defines.
- [x] Keep Asset Browser usable after a preview launch failure. Pause further
  requests until a successful index refresh. Asset Browser compiled with Debug
  and Release defines. An isolated CPU check injected a failed launch across
  200 requests and verified refresh, index ownership and a failed decode.
- [x] Audit [failure diagnostics](006-engine-logging.md) for shutdown, input,
  scene uploads, editor resize, frame recording, SSGI, decals and shader loading.
  The CPU recovery and D3D12 diagnostics checks passed with Debug, Release and
  Deploy defines. An isolated DXC probe covered missing files, bad HLSL and
  successful compilation in all three configurations, plus reload outside
  Deploy. A separate input probe simulated mouse registration failure. An
  isolated frame test checked repeated errors, FXAA retry and recovery.
  Changed C++ units compiled individually. Live graphics checks remain below.
- [x] Recheck scene switches, light updates, font atlas replacement, viewport
  picking and queue shutdown after the graphics interface changes. The Release
  offscreen routes covered 12 frames across Intel Sponza → Village Street →
  many lights → Intel Sponza and 17 dynamic material-test frames at 1920 × 1080.
  No graph issues or validation warnings or errors occurred. The return to
  Sponza reused the cached model and stayed at 243 texture uploads. A separate
  GPU-based validation run checked three atlas replacements, reuse at 100%,
  six R32_FLOAT IDs and mesh → background → mesh picking on motion_vectors.
  Three device cycles passed synthetic cache budget pressure, resource
  readbacks and Direct, Compute and Copy timestamps.
- [x] Build and run Showcase x64 Debug, Release and Deploy and Editor
  x64 Release on motion_vectors. Each process handled three window size
  changes and exited normally without engine warnings or errors. Deploy
  verified 110 packaged files and two levels. An isolated Editor project
  reproduced clipped viewport controls at 960 × 600. After wrapping toolbar
  rows, the controls were visible at 960 × 600 and 1248 × 712 and the window
  returned to 1422 × 693. The test preserved the layout and recent projects.
  These were incremental builds and functional checks. The clean release
  matrix and frame pacing gates remain open.
- [x] Verify device removal and repeated shutdown on an isolated D3D12
  device. The [removal check](../../engine/tests/render/deviceremovalcheck.cpp)
  reproduced a Direct queue accepting work after removal. All twelve fixed
  Release runs passed with submission threading on and off and with a
  status check, poll, wait, shutdown, same-queue join or empty submission
  as the first observer. Each reported
  one `0x887A0005` and held deferred releases until teardown.
- [x] Check recoverable allocation failures in an isolated Release harness.
  Injecting `E_OUTOFMEMORY` into DEFAULT, UPLOAD, READBACK and UPLOAD Map
  allowed retries and an exact 256-byte GPU readback. A failure on the
  second target kept both previous targets. A retry replaced both.
  The `material_studio.btex` radiance retry preserved the irradiance map,
  specular map and BRDF LUT. These injections used test-only copies of
  the two backend translation units. The production builds have no fault
  injection switches. CPU diagnostics and incremental Showcase builds
  passed in Debug, Release and Deploy. The normal Release resource and
  1080p dynamic scene checks also passed.
- [x] Complete the [independent polish review](../reviews/2026-12-30-release-polish.md).
  Verify incomplete model uploads never reach the cache, retry failed
  compaction pipelines after Hot Reload and check standalone reflection
  limits after a late diffuse fallback.
- [x] Exercise Editor recovery on a private Windows desktop. A test harness
  called `closeAfterRenderFailure` directly and answered 12 native dialogs.
  Denying writes to the model and level forced both retries. Reopening the
  files confirmed both GUIDs, model mobility and level exposure. Separate
  cases checked discard, clean documents and a different active level.
  The test did not interrupt Present in a running Editor.
- [x] Verify `d5e5ed6` in incremental x64 builds. Release Editor loaded an
  isolated motion_vectors project, rendered at three client sizes and
  exited without changing the user profile. In an active window, start
  Play, open Levels, maximize the window and close Levels at its new
  location. Stop returned to the grid. Picking the right cube selected
  the matching Outliner and Details entries and showed the gizmo. The
  scene remained byte-identical. This covers normal resize, without
  forcing an allocation failure during pointer interaction.
  Debug Showcase and a separate copy of Deploy rendered motion_vectors
  and survived three resizes.
  Deploy verified 110 files for two scenes. The package ran outside the
  checkout with its own `content.pak`.
- [x] Run the [native scene route](../../engine/tests/render/README.md#scene-transition-check)
  for three rounds through Intel Sponza, Village and many_lights. All
  30 readbacks at 1920 × 1080 passed with the D3D12 debug layer. TAA
  history reset on each of ten activations. After warm-up the GPU cache
  reached seven model hits with 243 total texture uploads and no evictions.
  No Render Graph issues or validation warnings were reported. Readback
  waits make this a correctness check only.
- [x] Resize Release Showcase on Intel Sponza seven times, including
  1824 × 1026 → 1512 × 850 → 1824 × 1026 with 2 GiB of extra D3D12 heaps
  in an isolated process. Sampled adapter usage reached 5,823 MiB and
  returned to 3,031 MiB after release and restoration of the window.
  All eight captures were nonempty. The initial attempt to set a bordered
  1920 × 1080 client exceeded the desktop window height limit. The
  separate offscreen route covered native 1080p. No live allocation
  failure or driver reset occurred. Device recreation and recovery of a
  partially submitted model batch remain outside this change.
- [x] Verify the [late diffuse fallback](../../engine/tests/render/README.md#tracing-cache-check)
  with GPU validation and again with CPU validation. Both matched all
  four continuation budgets. The dynamic scene test passed at 1080p,
  including graph controls, previews and pixel inspection. The normal
  packed geometry path passed all 38 lighting switch frames.

- Require stable 30 FPS at native 1920 × 1080 in fullscreen before the first stable release.
  Verify displayed frame intervals, including p95, p99 and hitches. Check the shipping build on
  target hardware. Complete [software tracing validation](094-30-fps.md) and [preset calibration](095-graphics-presets.md).
  Review active passes for redundant code, resource lifetime, settings, shader permutations and
  agreement between Render Graph, debug views and profiler labels.
- Exercise changes to lights, transforms, render resolution, quality presets and active scenes.
  Check history invalidation, pass fallbacks, moving edges and frame pacing.
- Review startup, logs, project loading, asset references, save/reopen and packaging in Editor and
  Showcase. Record known limitations and update the build and rendering documentation.

## Hardware ray tracing

See [task 096](096-dxr-backend.md) for the backend design, device probe and acceptance tests.
Auto is the release default. The [startup and quality checks](083-windows-validation.md#backend-selection-and-quality-checks)
passed locally. Repeat with the approved release binaries on the target machine.

- Add a D3D12 DXR backend behind [IRayTracing](../../engine/include/engine/render/interface/raytracing.h).
  Detect support before selecting the backend. Retain a working software path when DXR is unavailable.
- Build hardware BLAS and TLAS. Verify static geometry, moving and mirrored instances, scene rebuilds,
  resource lifetime and memory. Compare closest and any hits on identical rays, including primitive
  IDs, barycentrics, visibility, inactive slots and nonzero offsets.
- Run the same diffuse GI, sky, reflections and shadow queries with matching material and denoising
  settings. Compare raw and resolved HDR, motion stability and complete GPU time. Record backend
  selection in diagnostics and verify both paths in the release candidate.
- Preserve the released baseline for the post-release ReSTIR GI and NRC experiments.

## Engine logo

- The approved Khibiny [vector mark](../../media/boreal.svg) combines the northern lights,
  a mountain ridge and the North Star. The README uses light and dark wordmarks.
- Editor and Showcase embed the same [Windows icon](../../media/boreal.ico). Both x64
  Release executables passed resource checks at all ten sizes from 16 to 256 pixels.
- Checked the mark on light and dark backgrounds and in Debug Menu at 75%, 100%, 150%
  and 200% scale. The extracted Editor archive opened the project picker with its icon.
  The extracted preview opened a native project, saved a scene and displayed it again on restart.

## Versioning after renderer cleanup

- [Engine version](../../engine/version.json) is the single source for the release
  number. Use an empty prerelease string for a final release. Each numeric component
  fits in a 16-bit Windows version field.
- Include `<engine/core/utility/buildinfo.h>` and use `core::getEngineVersion().text`
  for the version label or `core::getBuildInfo()` for all fields. MSBuild runs
  [the generator](../../scripts/generate_buildinfo.ps1) before compiling core.
  Only `buildinfo.cpp` includes the generated header in the intermediate directory.
  The build number counts commits reachable from the recorded Git revision.
  Branches may share a count. Use the full revision to identify the commit.
  Uncommitted edits do not change either field. Shallow clones report zero for
  the count. Without Git metadata the revision is `unknown` and the count is zero.
- Editor, Showcase, Terrain and Texture Cooker import [version.props](../../engine/version.props).
  Import it in new engine-owned EXE or DLL projects that build after core.
  Keep the generated resource header next to the matching core library. The
  fourth numeric file version field saturates at 65535. The file version
  string, startup log and Tracy application info retain the full count.
  Third-party runtimes and user projects keep their own version resources.
- Debug Menu and Editor share the [About dialog](../../engine/source/engine/source/debug/about.cpp).
  Its copy action uses the same build description as the startup log and Tracy.
- [File inventory and compatibility](../../docs/file-formats.md) covers project
  and scene format 1, embedded terrain, checkpoints and derived data.
  [File format checks](../../editor/tests/fileformatcheck.cpp) cover legacy
  reads, save and reopen, and refusal to overwrite unsupported formats.
- The [BBTS check](../../samples/borealterrain/tests/checkpointcheck.cpp) verified byte-for-byte v1 saves
  for 64 m and 128 m levels and 28 rejected cases without overwriting data.
  Release checks also covered nested terrain versions 1–3, BC and LOD invalidation,
  shader cache dependency changes and D3D12 pipeline library recovery.
- Freeze v0.1.0 project and scene fixtures at release. Review binary headers
  for magic, format version, engine version and flags where applicable.
  Verify that stale derived caches rebuild and packaged assets remain usable.

## Release checks

The [preview](083-windows-validation.md) covers the packaging workflow, executable metadata,
isolated startup and fixture reader. The owner selected MIT for original code and shaders
and the procedural studio environment for the stock Showcase. The
[package inspection](083-windows-validation.md#environment-provenance) confirmed the source
scene stayed unchanged. Review final notices and redistribution terms on the release
revision. Final fixtures, target hardware and publication remain open. The [queue comparison](../research/software-tracing-budget/queues.md)
supports retaining inline submission, automatic geometry splitting and opt-in async compute.

- Test legacy import, save and reopen, unsupported versions and stale caches.
- Run clean x64 Debug, Release and Deploy builds for supported targets.
  Launch packaged Showcase without the source tree and verify Editor startup.
- Compare Intel Sponza, Village and Cornell Box at fixed settings. Record image
  differences, frame times, peak GPU memory and known limitations.
- Prepare CHANGELOG.md, verify dependencies and redistribution rights, and
  package Editor and Showcase separately. Verify artifact metadata against
  the release revision before tagging v0.1.0 and publishing a GitHub Release.
