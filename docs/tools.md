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
in the Showcase Debug Menu (**F1**). Boreal Editor keeps its own
**Reload Shaders** button on the menu bar. Edit files under the executable's
sibling shader directory if present, otherwise use the engine shader tree.

The command requests a single check at the beginning of the next frame. There is
no background polling. The engine checks timestamps for sources and includes
used by active graphics and compute pipelines. It recompiles affected pipelines
with their existing layouts and defines. Successful replacement waits for GPU
work to finish and can briefly pause rendering. On failure the previous pipelines
stay active. Check **Output**, correct the files and click **Reload Shaders**
again. Creating a missing include also counts as a change. Rebuild the application
for changes to C++ bindings or pipeline layouts. Deploy excludes Hot Reload.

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
groups recorded GPU passes by stage. CPU-only groups and culled or guarded
passes have no cards. Each card shows execution order, actual GPU queue,
CPU recording thread or thread count, and times in milliseconds. The graph
node named Postprocess appears as Tone mapping. Exposure histogram,
Exposure, TAA and FXAA get their own cards when recorded.

- Zoom with the wheel, pan with the middle button and recenter with **Fit to View**.
- Hover to see direct inputs (blue) and consumers (green). Right-click a
  card to lock or release focus. Click empty space to clear focus.
- **All links** expands the reduced set of resource edges. Dashed **Sync**
  edges indicate explicit waits between queues, not measured stall time.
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

**Uncommitted working-tree change.** Both **Indirect Diffuse** and
**Indirect Specular** expose a **BVH** tab for hierarchy memory and
traversal statistics. **Sample traversal** samples one in 64 ray slots in
engine-owned scene traversal. Turn it off for GPU timing comparisons.
See [BVH modes and settings](rendering.md#uncommitted-ray-tracing-changes).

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
  Simple. Click a plotted frame to inspect its Update, Render, UI, and Present
  CPU times. The selection stays visible when the graph moves on. Use **Clear**
  to dismiss it. The CPU table shows last, average, and peak main-thread times.
  **Reset Peaks** starts tracking each main-thread peak from its latest sample.
  Before Present includes Update, Render, UI, and any additional frame work.
  Present is measured separately and can include waits. The GPU table shows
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
