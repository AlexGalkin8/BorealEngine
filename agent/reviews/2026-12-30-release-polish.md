# Release polish review

Reviewed on 2026-12-30 against main at `87486537` plus the uncommitted
polish changes. Three independent source inspections covered D3D12,
runtime and Editor integration, and tracing. The follow-up checked the
findings against the combined working tree. Commit IDs below identify
the fixes.

## Findings and disposition

- **P1. Unsaved Editor changes on render failure.** A failed Present could
  stop the loop without the normal close prompt and return success.
  `Engine::hasRenderFailure` now reaches both samples and Editor. The
  Editor offers native save dialogs while the scene is still alive.
  Verified the failure path in code and built all three applications
  (`584caf7`, `b4e8925`). Interactive verification is pending.
- **P2. Incorrect pointer coordinates after resize rollback.** A retained
  render target could differ from the window or embedded Play viewport.
  The input paths scale current and queued events to the retained size.
  CPU checks covered rollback, viewport offsets and outside clicks
  (`dbd827a`, `5b8cdf9`, `584caf7`).
- **P2. Incomplete GPU model in the cache.** Material allocation failure
  could publish a white substitute. A failed geometry upload also needed
  a retryable payload. `RenderMeshCache` now publishes only after all
  required copies are recorded. The active scene retries per model and
  an incomplete destination cannot replace the active scene. Injected
  material and vertex buffer failures both kept the entry out of the
  cache until retry (`d8019a5`, `26555c2`, `584caf7`).
- **P2. Device loss missed by queue shortcuts.** An empty submission or
  same-queue join could succeed before an explicit status poll. Both now
  check for failure. All twelve isolated device-removal cases reported
  one removal each and passed repeated shutdown (`5b8cdf9`).
- **P2. Ray compaction unavailable after a shader fix.** A failed first
  pipeline request could disable compaction for the session. A successful
  reload revision permits another attempt. The pipeline jobs check
  covered failure, repeated requests and recovery (`9c4fcdb`, `56546b5`).
- **P2. Extra reflection work after late GI fallback.** The declared
  shared layout could survive loss of the diffuse path. Execution now
  selects the standalone bounce limit. Lighting plan tests passed in
  Release and Deploy. The original reservations can remain for this
  frame (`94e3b29`).

## Verification and limits

Incremental x64 builds passed for Showcase in Debug, Release and Deploy
and for Editor and BorealTerrain in Release. The isolated binary Deploy
test removed a mesh, material, texture and environment dependency in turn.
Each failure preserved the published package. Restoring inputs allowed
another successful build.

The D3D12 wide BVH check recorded zero warnings and errors. The native
1080p scene transition check passed with the debug layer. The tracing
cache switches and batch tests passed with GPU validation. See the
[render checks](../../engine/tests/render/README.md) for reproduction.

Device removal was local to the test device. Allocation failures were
injected in isolated test builds. These checks do not cover a physical
driver reset, live VRAM exhaustion or frame pacing. Verify the Editor
dialogs and pointer alignment during a live resize, then confirm the late
GI fallback dispatch count in a GPU capture. Track the remaining work in
[release polish](../tasks/083-engine-release.md#project-and-pass-polish).
