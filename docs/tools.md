# Tools

Run BorealShowcase with arguments from PowerShell or set **Debugging > Command
Arguments** in its Visual Studio project properties. See [Run the sample](running-showcase.md)
for the working directory and runtime dependencies.

- [Command-line reference](command-line.md) lists the sample's startup commands
  and explains how to combine them.
- [GPU capture tools](gpu-capture-tools.md) covers RenderDoc and PIX setup, frame capture,
  and opening the capture interface.
- [Frame inspection](#frame-inspection) covers the pass graph, resource previews,
  ray counts, and recording threads in Debug and Release.
- [Profile Stats](#profile-stats) and [Tracy](#tracy) cover local measurements
  and connected captures.

## Shader Hot Reload

In a Debug or Release build, save your HLSL changes and choose **Tools > Reload Shaders**
in Editor or in the Showcase Debug Menu (**F1**). Edit files under the executable's
sibling shader directory if present, otherwise use the engine shader tree.

The command requests a single check at the beginning of the next frame. There is
no background polling. The engine checks timestamps for sources and includes
used by active graphics and compute pipelines. It recompiles affected pipelines
with their existing layouts and defines. Successful replacement waits for GPU
work to finish and can briefly pause rendering. On failure the previous pipelines
stay active. Check **Output**, correct the files and click **Reload Shaders**
again. Creating a missing include also counts as a change. Rebuild the application
for changes to C++ bindings or pipeline layouts. Deploy excludes Hot Reload.

Closing the application during a reload skips unclaimed pipelines and waits for
compilers already working on a pipeline. The `ShaderReload` log reports how many
pipelines were skipped. The discarded batch never replaces live pipelines.

If a shader failed on first use, it has no active pipeline to replace. After a successful
reload, Software GI, Software Specular and Diffuse Sky retry missing pipelines, even if
no registered shader changed. The affected path can recover on its next use without
restarting Showcase. A reload with no changes keeps complete paths and their history.

## Profiling builds

Debug and Release builds define `BOREAL_PROFILING` by default. Set
`BorealUseProfiling=false` for the entire solution to exclude the profiler and
make `PROFILE_CPU`, `PROFILE_GPU`, and `PROFILE_FRAME` no-ops.

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m /p:Configuration=Debug /p:Platform=x64 /p:BorealUseProfiling=false
```

Deploy always excludes profiling. `BorealUseTracy=true` enables the optional
Tracy provider only in a profiling build. Frame capture tools and debug counters
remain available in Debug and Release when profiling is disabled.

## Frame inspection

Press **F1** in Showcase to open Debug Menu. Use **Scene** for level selection,
**Render** for inspection and image settings, **Engine** for profiling and runtime
options, and **Tools** for shader reload and frame captures. The top bar shows the active scene and frame number.
With detailed timings enabled, opening the menu collects frame diagnostics
and displays CPU and GPU durations for the same frame as the graph. Missing
measurements appear as dashes. Compact windows hide timings first.

Open **Engine → About Boreal Engine** in Debug Menu or **Help → About Boreal Engine**
in the editor workspace. The dialog shows the version, build number, configuration,
platform and Git revision. Hover over the revision to see the full hash or use
**Copy build info** to include the complete build description in a bug report.
Press **Esc** or **Close** to return to the workspace.

Open **Render → Render Graph**. The single Frame canvas
groups recorded GPU passes by stage. CPU-only groups, culled passes and
passes skipped by a runtime guard have no cards. Each card shows execution
order and GPU queue. Detailed timings add CPU recording threads and durations.
The Postprocess card opens **Tone mapping** only when the frame produced
tone-mapped color. Otherwise it opens **Postprocess**, including for a TAA
debug output. Expand a group to inspect individual passes.

**Build shadow draw commands** opens **Point shadows** on frames with only
point shadows. When directional shadows run, the batch belongs to
**Directional shadows** and its time is counted once. Mesh decal uploads
and rasterization appear under **G-buffer**.

- Zoom with the wheel, pan with the middle button and recenter with **Fit to View**.
- Hover to see direct inputs (blue) and consumers (green). Right-click a
  card to lock or release focus. Click empty space to clear focus.
- **All links** expands the reduced set of resource edges. Dashed **Sync**
  edges indicate explicit waits between queues. They remain visible with
  profiling compiled out. They do not measure stall duration.
- Click a card to inspect its **Settings**, **Shaders**, **Timings** and
  **Resources**. Settings modify the live subsystem, even when inspecting
  a frozen frame. Use **Render > Passes** to re-enable disabled passes.
  Shader details come from engine PSOs. Native SDK bindings may be absent.

Enable **Engine > Collect detailed timings** for GPU data. Live mode uses up
to 16 completed samples matching the current node order and queues. **Freeze
Frame** selects a single frame shared with Profile Stats. Incomplete
or uncalibrated multi-queue timings display as unavailable.

GPU frame time spans the first to last timestamp of recorded graph command
lists, including gaps. Work outside these lists is excluded. Direct, Compute
and Copy timestamps are mapped onto the same CPU clock. A stage counts the
union of its intervals, so concurrent work within a stage counts once.
Different stages can overlap, so their percentages can sum to more than 100%.
The bar shows the share of elapsed graph time. Color stays blue through 15%,
blends to amber at 35% and reaches red at 55%. CPU recording time includes
worker joins for partitioned raster passes.

Use **Copy DXIL ID** on an expanded shader. **Paste GPU metrics** reads one
tab-separated row with six fields in order. Supply the ID, GPU name,
capture source, occupancy percentage, registers per thread and latency in
cycles. Use numeric values without units. These external samples are
session-local and tied to exact bytecode. Hardware counters require manual
input from an external profiler.

A graph card and **F1 → Render → Passes** open the same pinnable window
for a pass. Use **Settings**, **Shaders**, **Timings** and **Resources**.
**Timings → GPU zones** lists nested measurements when profiling is enabled.
Inactive passes remain configurable through the menu. Graph nodes without
editable pass settings use a separate internal inspector. For Radeon Rays,
open **Indirect Diffuse → Rays** to see the sampled frame number and ray
counts by stage. **Traced** counts active rays after visibility reuse.
**Clear** counts valid rays that missed geometry within their trace distance.

The header of **Render → Ray Tracing** shows the initialized backend even when counters are off.
Hover its name to see the [startup request](rendering.md#ray-tracing-backend-selection),
device capabilities and any DXR fallback reason. **Not initialized** means no pass has requested
the tracing scene yet. **Unavailable** means initialization failed.

With DXR active, **BVH geometry** shows BLAS and instance counts, retained BLAS, TLAS, remap
and update scratch memory, plus temporary build scratch separately. Geometry LOD still applies.
Software node counts, traversal sampling, sorting and compaction controls are hidden.
The existing Software GI and Software Specular labels identify the lighting methods.
The Ray Tracing header identifies which backend actually traverses geometry.

### Lighting modes

Open **Render → Passes → Indirect Diffuse** or **Render → Ray Tracing**. The mode selector
shows the requested method. **Last frame** reports the path that ran. A debug output or an
unavailable tracing scene can change that path.

- **SSGI** uses screen-space tracing with optional temporal accumulation.
- **Software GI** traces pixel rays. SSGI can serve as a fallback if the scene or a required GI
  pipeline is unavailable. If only the GI pipeline fails, software reflections can still run.
  They use the same single surface hit as when selecting SSGI manually.
- Selecting **SSGI + Software GI** explicitly sets one surface bounce and enables **Sky Bounce**.
  The bounce limit is shared with Software Specular. Increasing it or disabling Sky Bounce pauses
  screen reuse. The menu preserves those settings until you choose to restore the hybrid requirements.

**Reflection mode** controls both passes from either reflection window or the corresponding
**Ray Tracing** stage. Choose **Off**, **SSR only**, **Software only**, **SSR + Software (reuse)**
or **SSR + Software (separate)**. Reuse skips software rays for confident screen hits.
Separate traces both paths before composition. The individual Render Graph switches retain
that preference. Compare the selected mode with **Last frame** to see which paths ran.

Turning off the source of the active diffuse raw view returns the viewport to **Final**.
Diffuse Sky and GI can be inspected independently. Standalone software reflections use
one surface hit. Enable Software GI to adjust the shared bounce count.

Saved GI, SSR and AO methods determine which quality settings apply at startup. Manual values
take precedence over presets. Changing a method leaves inactive methods' budgets intact.
Fixed 1080p is available for diffuse rays only. Invalid saved reflection resolutions and sky
distance overrides outside 1–500 m leave the selected preset or project value in place.

**Ambient Occlusion** can report **Traced sky includes visibility**. The traced sky
already accounts for occlusion. Select the AO target or its Render Graph preview
to inspect the enabled AO method independently. **Debug output** marks a preview.
**Diffuse IBL Only** and **Sky Bounce Only** omit the directional and point shadow
maps used for direct lighting. Return to **Final** to inspect those passes together.

### Ray tracing diagnostics

In **Render → Ray Tracing → Shared → Traversal**, **Ray pairing** selects **Off**, **Primary**
or **Primary + eligible shadows**. Existing projects and saved layouts still use both original
switches. A shadow-only request implies primary pairing.

**Pairing last frame** shows the recorded primary, sun and point batches independently of GPU
counters and timings. **Paired** means both paths shared a trace call. For multiple diffuse
windows, only the first includes paired specular rays. **Hit cache eligible**
means the graph reserved separate shadow work because sharing was possible. It does not report
a cache hit. Screen reprojection can also block shadow pairing. Sun CSM reuse leaves point
pairing available. A skipped pair can still run separate visibility checks. The stage tree
marks paired reflection stages even with counters off. Links to the shared timing appear
when the profiler has a matching measurement.

Both **Indirect Diffuse** and
**Indirect Specular** expose a **BVH** tab for hierarchy memory and
traversal statistics. DXR reports acceleration structure sizes and instance counts.
For Radeon Rays, **Sample traversal** samples one in 64 ray slots in
engine-owned scene traversal. Turn it off for GPU timing comparisons.
See [BVH modes and settings](rendering.md#ray-tracing-hierarchies).

In a profiling build, enable **Engine > Collect detailed timings**.
Render Graph and the pass windows share the selected frame and the **Set A**
baseline. Each pass keeps its own timing plot. The per-project Debug Menu
layout restores tabs, resource units, shader selection, graph groups, plot
ranges and manual scales. It also remembers Profile Stats mode, the memory
filter, light guides and the render options changed through the menu.
Scene edits (including individual lights and scene exposure), debug output
previews, samples, baselines and frozen captures are session-only.

Use **F1 → UI → Reset Layout** to close and unpin debug windows, restore
their default views and reset graph navigation. The UI scale and render overrides are kept.
**Tools → Reset All Settings** also restores startup render settings and diagnostic
preferences. Both commands ask for confirmation and preserve scene edits.
They affect only the current project's Debug Menu settings.

**F1 → UI → Scale** defaults to **Auto**. It fits the output window
relative to 1920×1080, in 5% steps from 100% to 200%. **Manual** accepts
75–200% and retains the last value across mode changes and restarts. Internal
render resolution and Windows DPI do not multiply this scale. The editor
controls its own UI scale.

Timing plots share the same frame snapshot across windows. Each plot keeps
its own samples and interval peaks. Closing a pass window releases its plot
history. A frozen frame or baseline can still hold a snapshot.

In **Render Graph > Timings**, choose **Frames** for individual samples
(300 by default) or **Time** for interval averages (30 seconds by default).
Hover to pause the graph while collection continues. Click to inspect the
selected frame or the peak frame for the time interval.

See the [debug menu](../engine/source/engine/source/debugmenu.cpp) and
[graph inspector](../engine/source/engine/source/debug/graphinspection.cpp).

## Profile Stats

In Showcase, open **F1 → Engine → Profile Stats**. The window shows frame rate,
CPU frame and render timings, and memory usage without a Tracy connection.
**Simple** is the default view. It shows averaged frame time, CPU and GPU bars
on a shared scale, and color-coded usage. FPS, frame time, frame history, and
the CPU and GPU timing bars share the usage palette. The bars use the FPS
equivalent of each duration to select their color. Up to 30 FPS is red, 31 to
89 FPS is orange, and 90 FPS or above is teal. The five-second history shows
the maximum frame time and plots the slowest frame in each 20 ms interval.
Hover over the graph to see that frame's number and duration. **Freeze** holds
the displayed history while the engine keeps collecting frames. **Resume**
returns to the latest history. The GPU bar shows the largest time among the
timed queues.
Expand **Memory** to see the Showcase working set
against physical RAM and local GPU memory usage against the D3D12MA budget.
Select **Advanced** for a frame, CPU, and GPU summary that stays visible across
the detail tabs. **P95** and **P99** use the nearest-rank method across every
completed frame interval in the last ten seconds. The values update twice per
second, including while the five-second graph is frozen.

- **Frame Timing** shows the same five-second history and Freeze control as
  Simple. Click a plotted frame to inspect its Update, Render, UI, Pacing and Present
  CPU times. The selection stays visible when the graph moves on. Use **Clear**
  to dismiss it. The CPU table shows last, average, and peak main-thread times.
  **Reset Peaks** starts tracking each main-thread peak from its latest sample.
  CPU work includes Update, Render, UI and any additional work before the limiter.
  Frame pacing measures the [optional frame limiter](command-line.md#fullscreen-software-tracing-check).
  Present counts the swap-chain call separately and can include other waits. The GPU table shows
  average timed work per frame for Direct, Compute, and Copy.
  Hover over the colored markers above the plot for scene load and activation
  events, render-target resizes, and GPU captures started through the engine.
  Freeze also holds these markers.
- **Memory** shows process RAM, local and non-local usage and budgets from
  D3D12MA, and CPU asset allocations. The allocator table shows live bytes,
  reserved blocks and unused block space by Default, Upload and Readback.
  Live allocations are part of reserved memory. Pools may retain empty
  blocks after release. Adapter usage also includes other allocations.
  Detailed heap statistics are sampled only while this tab is open.
  Select **Mark Baseline** before changing scenes to compare current readings
  with that snapshot in **Change (MiB)**. The label shows the baseline scene.
  Mark again to replace the snapshot, or use **Clear Baseline** to remove it.
  Adapter changes compare usage per segment. Allocator deltas compare live
  allocation bytes per heap. Newly registered pools compare
  against zero, and unavailable readings show a dash.
- **Counters** shows descriptor heap usage, the largest contiguous free
  shader-visible range, and engine counters. **Reset Peaks** sets each
  heap's **Peak used** to its current usage. The **Render Device** group tracks draws,
  submitted triangles, compute dispatches, and accumulated shader-visible
  allocation failures. Direct triangle-list draws include instance counts.
  Indirect draws contribute to the draw counter only. For indirect batches
  the counter uses the submitted maximum, so GPU culling can reduce the
  actual draw count.

With **Engine → Collect detailed timings** enabled, Release collects local
timing zones while the menu, the graph or a pinned pass is visible.
Debug also collects zones with the windows closed.
Frame summaries and Tracy operate independently of the detailed timings switch.

CPU and GPU usage describe the Showcase
process. GPU usage is the busiest engine on the adapter selected by Showcase.
Usage is sampled every 500 ms while the window is visible. If the OS GPU
counter is unavailable, the window shows a busy estimate from timed D3D12
command lists on the busiest queue.

With profiling enabled, GPU timing shows completed command-list durations per
frame over the sample interval, separately for Direct, Compute, and Copy.
The queues can overlap. Copy timing requires GPU support for copy-queue timestamps.

Use **Pin** in a debug window's title bar to keep it visible when F1 hides the
menu. The button is highlighted while the window is pinned.
When the menu is hidden, pinned **Profile Stats** uses a translucent background
and hides its title bar. Press F1 again to access Pin and Close.

## Tracy

Use [Tracy 0.14.1](https://github.com/wolfpld/tracy/releases/tag/v0.14.1) to capture
the engine's CPU zones, GPU command lists, frame markers, and Render Device counter plots.
From Developer PowerShell at the repository root, build the optimized sample with
symbols and the Tracy client enabled.

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m /p:Configuration=Release /p:Platform=x64 /p:BorealUseTracy=true
```

Run the Release sample from `samples/borealshowcase` and connect the matching Tracy
viewer to `127.0.0.1:8086`. Capture starts when the viewer connects. Switch to
`village_street` from **F1 → Scene** to see the scene transition on the CPU timeline.
The `Render Device/` plots show draw calls, submitted triangles, compute dispatches, and
the running total of shader-visible descriptor allocation failures.

Named command lists appear on the `D3D12 Direct` and `D3D12 Compute` timelines.
`D3D12 Copy` is available on devices that support copy-queue timestamp queries.
The engine publishes each GPU zone once its submission fence has completed.

`BorealUseTracy` is also available in Debug.

To start the viewer automatically with Showcase, pass `--tool tracy`. The
viewer connects to the client at `127.0.0.1:8086`. Windows looks for
`tracy-profiler.exe` if no path is given. Use `tool-path` to select a specific
viewer executable.

```text
--tool tracy tool-path "C:\Tools\Tracy\tracy-profiler.exe"
```

For F5, put the same arguments in the Showcase project's **Debugging > Command
Arguments**. The build still needs `BorealUseTracy=true`. If the build lacks the
Tracy client or the viewer fails to launch, Showcase logs a warning and starts
normally.

### Switching SSR during a capture

While connected, click the Wi-Fi icon in the Tracy toolbar and expand **Trace
parameters**. Use **Disable SSR** or **Enable SSR** to change the
same render setting used by **F1 → Render → Passes → Screen-space reflections → Enabled**.
Tracy adds an **SSR disabled** or **SSR enabled** message when the engine applies
the request. At a fixed camera position, compare the GPU timeline around these
messages to see when the SSR passes stop and resume.

The same menu includes **D3D12MA Memory Plots**, a checkbox that controls budget
sampling, and **Frame Image FPS (1-10)**, an integer limit for preview capture.
The preview defaults to 10 FPS. Inputs are clamped to the range shown, and a
new connection receives the last applied values. The SSR and frame image
triggers remain available.

### Frame previews

Hover over a sampled frame on the main **Frames** track to see the scene and UI
as presented by the engine. Ctrl+click the frame to open playback at that image.
Tracy receives up to ten 320×180 images per second. The GPU scales the image before
readback and the engine skips a sample when both readback slots are busy.

Previews are enabled by default and are collected while Tracy is connected.
Open **Trace parameters** from the Wi-Fi icon and use **Disable Frame Images** or
**Enable Frame Images** during capture. The setting stays in effect until changed
or the engine restarts.

### Memory

Open **Memory** in Tracy and select a pool. The **D3D12 textures** and
**D3D12 buffers** pools contain allocations on default heaps.
**D3D12 upload** includes staging buffers and CPU-writable buffers, and
**D3D12 readback** includes buffers used for GPU-to-CPU copies.

**CPU mesh data** tracks imported vertex and index storage. **CPU texture
data** tracks decoded pixel storage and packed mip chains, including container
capacity. These pools cover allocations owned by the engine's model data and
texture preparation code.

Each capture starts with the live allocations, then records changes as
resources are created and destroyed. Resource sizes come from
`D3D12MA::Allocation::GetSize()` and include alignment. The pools track
placed and committed allocations with synthetic IDs in the allocation table.

The **D3D12MA/** plots show estimated process usage and budget for the local
and non-local adapter memory segments, sampled every 250 ms during a capture.
They publish bytes and use Tracy's memory format for display.
Use these plots alongside the D3D12 allocation lifetimes to inspect memory
pressure during a scene transition.

### Profiler integration

`IProfiler` is the shared entry point for CPU zones, GPU timings, memory events,
frame markers, plots, messages, and images. `PROFILE_CPU` and the engine both
select the active profiler through `IProfiler::get()`. The engine supplies that
same instance to the render device. The render device records GPU timestamps and publishes
completed samples with queue calibration after the submission fence. The Tracy
implementation in `core` translates CPU, GPU, and memory events into the same capture.

The engine profiler owns `FramePreview`. It records the downsample and texture
readback through the render device and sends the completed pixels to `IProfiler`. The
texture readback API is also available to clients that do not use a profiler.

Use `IProfiler::configurePlot` before publishing samples to set a plot's
display format. Use the same static name for configuration and samples.
Memory plots take bytes, percentage plots take percentage points, and plots
with no explicit configuration display plain numbers.

### Capture metadata and CPU zone annotations

Open **Trace info** in Tracy to see the engine version, build number,
configuration, platform and Git revision. The engine supplies these fields
automatically from [BuildInfo](../engine/include/engine/core/utility/buildinfo.h).
The same line appears in the startup log and in the Windows **Details** tab
under **Comments**. The product version includes the prerelease label.
The file version ends with the build number.

Within the innermost active `PROFILE_CPU` scope, use `PROFILE_CPU_TEXT(text)`,
`PROFILE_CPU_VALUE(value)`, or `PROFILE_CPU_COLOR(rgb)` to attach a string,
an unsigned 64-bit value, or a color in `0xRRGGBB` format. Text and values
appear in the zone details. The color applies to the zone on the timeline.
The annotation macros compile out along with `PROFILE_CPU`.

### Named intervals

Use `IProfiler::registerSectionCategory` to name a category and
`beginSection` / `endSection` to record an interval on the timeline.
Use **Options → Draw sections** to display the intervals.
Intervals can span multiple frames, overlap, and finish on another thread.
Pass the returned handle to `endSection` once. Each handle belongs to the
capture in which it was created, and category names carry across reconnects.
These APIs are available in profiling builds.

### Mutex events

Construct a `core::ProfiledMutex` from
`<engine/core/utility/profiledmutex.h>` with a static name. Use it with
`std::lock_guard`, `std::unique_lock`, or `std::condition_variable_any`.
Enable **Options → Draw locks** in Tracy to see waits, acquisitions,
and releases. Successful `try_lock` calls appear as acquisitions.
The wrapper uses a standard mutex in all builds. Deploy removes the
profiling calls and storage.

### Selective call stacks

Use `PROFILE_CPU_CALLSTACK(name, depth)` to attach a call stack to one CPU zone.
For a selected allocation, pass the depth as the fourth argument of
`IProfiler::recordMemoryAllocation`. A depth of zero is the default for both
APIs. Tracy accepts up to 62 frames in this integration. Each capture
records allocation stacks for new allocations made during that connection.
The initial snapshot of live allocations contains allocation sizes and pool
names. The CPU macro compiles out along with the other profiling macros.

### GPU zones inside a pass

Use `PROFILE_GPU(commands, "Zone name")` from `engine/render/debug/gpuprofiler.h`
to time the GPU commands recorded within a C++ scope. End the scope before
submitting its command list. The list's automatic zone contains the explicit
zones in Tracy and PIX, and explicit scopes can nest. The directional shadow
pass shows this with `Shadow cascades`, its individual cascades, and `Shadow resolve`.

The profiler owns the zone names and hierarchy. The command list records time
queries and generic debug groups. D3D12 supports up to 64 time queries per list,
including its automatic zone. Once the list reaches that limit, additional scopes
still emit PIX markers when PIX instrumentation is available. Deploy compiles out
`PROFILE_GPU`.
