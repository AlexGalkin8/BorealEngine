# Command-line reference

These options apply to games that call `Engine::create()`, including
BorealShowcase and BorealTerrain. The [editor](editor.md) opens the selected
project's settings through its project browser.

| Command | Behavior |
|---|---|
| `--settings <path>` | Selects a settings file in any configuration. The default is `config/settings.json`. |
| `--tool <name> [options]` | Selects one tool in Debug or Release. See [RenderDoc and PIX](gpu-capture-tools.md) or [Tracy](tools.md#tracy). |

Debug and Release resolve relative settings paths and `data_root_path` from
the working directory. An empty or unreadable settings file leaves the
built-in defaults in effect. Deploy resolves both relative paths from the
executable directory and stops if the settings file is missing.

The [settings loader](../engine/source/engine/source/settings.cpp) reads the
`engine` and `renderer` sections as arrays of option objects or a single object.
The first occurrence in an array wins, including when Deploy selects the startup
level. A missing section falls back to top-level keys for older files. JSON
strings use UTF-8 and standard escapes. Invalid JSON leaves all defaults in place.
A field of the wrong type or outside its accepted range keeps its own default.
Changing the startup level in the editor preserves other options.

## Examples

Run from `samples/borealshowcase` after [building the sample](running-showcase.md).
The first command selects the moving cubes. The second enables
RenderDoc with the standard sample settings.

```powershell
.\build\bin\x64\Debug\BorealShowcase.exe --settings 'config/motion_vectors_settings.json'
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc --settings 'config/settings.json'
```

## Ray tracing backend

Editor and games read `BOREAL_RAY_TRACING` from the process environment when the renderer starts.
The default `auto` tries DXR Tier 1.1 inline queries on eligible devices. If a capability or
pipeline is missing, Auto selects Radeon Rays. Use `software` to force Radeon Rays and
`dxr` to fail startup when DXR is unavailable. Invalid values stop initialization.
The [selection rules](rendering.md#ray-tracing-backend-selection) apply independently of quality
presets. The Ray Tracing window shows the actual backend and the fallback reason.

## Fullscreen software tracing check

From `samples/borealshowcase` run the Release sample on a 1920 × 1080 desktop.

```powershell
$previousTracing = $env:BOREAL_RAY_TRACING
try {
    $env:BOREAL_RAY_TRACING = 'software'
    .\build\bin\x64\Release\BorealShowcase.exe --settings 'config/software_tracing_settings.json'
} finally {
    $env:BOREAL_RAY_TRACING = $previousTracing
}
```

This optional [profile](../samples/borealshowcase/config/software_tracing_settings.json) starts
Intel Sponza in borderless fullscreen. The output follows the monitor. Verify the actual back
buffer before comparing results on another display. The editor keeps its own window. The
ordinary sample settings stay windowed. Saved Debug Menu overrides can change rendering
options on subsequent launches of the same profile.

The profile requests two Full BRDF hits, one ray per receiver, Half diffuse and specular grids
(960 × 540 at 1080p), Any Hit + Bounces compaction and 64 linear SSR steps. This profile
sets a 30 FPS limit. Set `frame_rate_limit` to `0` for the uncapped comparison. Camera
motion in the benchmark is scripted separately. The ordinary sample has no application cap.
VSync still applies in either case. The editor keeps its own presentation cadence.
For rates that evenly divide the monitor refresh rate, the timer uses recent DXGI refresh
timestamps to align Present. It keeps a time-based schedule when statistics are unavailable.
A missed deadline never requires rendering multiple frames in quick succession.

| Settings field | Accepted values |
|---|---|
| Engine `fullscreen` | Boolean, defaults to `false` |
| Engine `frame_rate_limit` | Integer FPS from 1 through 1000, or 0 to disable the limiter (default) |
| Renderer `software_gi_bounces` | Integer from 1 through 6 |
| Renderer `software_gi_rays_per_pixel` | Integer from 1 through 16 |
| Renderer `ssr_step_count` | 0 for automatic selection or an integer from 16 through 256 |

## Parsing and errors

- Use each option once. Tool parameters such as `tool-path` follow the tool
  name without a prefix and end at the next `--` option. Quote paths with spaces.
  A standalone `--` ends startup parsing.
- Missing values, duplicate options, unknown tools, and invalid tool parameters
  produce a `Startup` warning and stop launch. PIX rejects `open-capture-tool live`.
  Tracy rejects any `open-capture-tool` argument.
- Debug and Release warn about and ignore unknown top-level arguments. Deploy
  accepts only `--settings` before the terminator and rejects other arguments.

See the [startup parser](../engine/source/engine/source/commandlinehandler.cpp)
and [settings loader](../engine/source/engine/source/settings.cpp).
