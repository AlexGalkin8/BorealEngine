# Tools

Run BorealShowcase with arguments from PowerShell or set **Debugging > Command
Arguments** in its Visual Studio project properties. See [Run the sample](../README.md#run-the-sample)
for the working directory and runtime dependencies.

- [Command-line reference](command-line.md) lists the sample's startup commands
  and explains how to combine them.
- [GPU capture tools](gpu-capture-tools.md) covers RenderDoc and PIX setup, frame capture,
  and opening the capture interface.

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

## Tracy

Use [Tracy 0.14.1](https://github.com/wolfpld/tracy/releases/tag/v0.14.1) to capture
the engine's CPU zones, GPU command lists, frame markers, and RHI counter plots.
From Developer PowerShell at the repository root, build the optimized sample with
symbols and the Tracy client enabled:

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m /p:Configuration=Release /p:Platform=x64 /p:BorealUseTracy=true
```

Run the Release sample from `samples/borealshowcase` and connect the matching Tracy
viewer to `127.0.0.1:8086`. Capture starts when the viewer connects. Switch to
`village_street` from **F1 → Scene** to see the scene transition on the CPU timeline.
The `RHI/` plots show draw calls, submitted triangles, compute dispatches, and
the running total of shader-visible descriptor allocation failures.

Named command lists appear on the `D3D12 Direct` and `D3D12 Compute` timelines.
`D3D12 Copy` is available on devices that support copy-queue timestamp queries.
The engine publishes each GPU zone once its submission fence has completed.

`BorealUseTracy` is also available in Debug.

To start the viewer automatically with Showcase, pass `--tool tracy`. The
viewer connects to the client at `127.0.0.1:8086`. Windows looks for
`tracy-profiler.exe` if no path is given. Use `tool-path` to select a specific
viewer executable:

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

### Frame previews

Hover over a sampled frame on the main **Frames** track to see the scene and UI
as presented by the engine. Ctrl+click the frame to open playback at that image.
Tracy receives up to ten 320×180 images per second. The GPU scales the image before
readback and the engine skips a sample when both readback slots are busy.

Previews are enabled by default and are collected while Tracy is connected.
Open **Trace parameters** from the Wi-Fi icon and use **Disable Frame Images** or
**Enable Frame Images** during capture. The setting stays in effect until changed
or the engine restarts.

### Profiler integration

`IProfiler` is the shared entry point for CPU zones, GPU timings, frame markers,
plots, messages, and images. `PROFILE_CPU` and the engine both select the active
profiler through `IProfiler::get()`. The engine supplies that same instance to
the render device. The RHI records GPU timestamps and publishes completed samples
with queue calibration after the submission fence. The Tracy implementation in
`core` translates both CPU and GPU events into the same capture.

The engine profiler owns `FramePreview`. It records the downsample and texture
readback through the RHI and sends the completed pixels to `IProfiler`. The
texture readback API is also available to clients that do not use a profiler.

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
