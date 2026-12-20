# GPU capture tools

Use a Debug or Release build of [BorealShowcase](running-showcase.md). Run
the examples from `samples/borealshowcase` or put the flags in **Debugging >
Command Arguments** in the Visual Studio project properties.

1. Start the sample with `--tool renderdoc` or `--tool pix`.
2. Navigate to the scene and camera position you want to inspect.
3. Press **F1** and choose **Tools > Capture frame**. The engine brackets the
   render, overlays, and presentation of one frame. Check the log for the
   saved path.

If **Capture frame** is disabled, check the startup log for a capture API
initialization warning. A missing or incompatible capture DLL lets the
sample continue with capture disabled.

## Launch options

Use `--tool <name> [options]`. See the [command-line reference](command-line.md)
for how to combine it with other startup commands.

| Option | Behavior |
|---|---|
| `tool-path <path>` | Overrides the selected tool's library path. |
| `open-capture-tool live` | RenderDoc only. Opens the UI at startup and connects to the running sample. |
| `open-capture-tool capture` | RenderDoc and PIX. Opens the saved capture after a manual frame capture. |

## RenderDoc

Use `--tool renderdoc` to enable the in-process capture API. The sample loads
`%ProgramFiles%\RenderDoc\renderdoc.dll` by default before initializing D3D12.
For a custom installation, pass `tool-path` with the path to the DLL. The
engine logs the `.rdc` path when RenderDoc reports it.

```powershell
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc open-capture-tool live
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc open-capture-tool capture
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc tool-path 'C:\Tools\RenderDoc\renderdoc.dll'
```

## PIX on Windows

Install [PIX on Windows](https://learn.microsoft.com/windows/pix/). With
`--tool pix`, the engine loads `WinPixGpuCapturer.dll` from the latest
installation under `%ProgramFiles%\Microsoft PIX` before creating the D3D12
device. With a custom installation, pass `tool-path` with the DLL path.

The engine saves a `.wpix` file under `%TEMP%\BorealEngine\captures` and
logs its path. Add
`open-capture-tool capture` to open the file with the Windows association
for `.wpix`. To attach to a running sample, use the PIX UI with the matching
installed version.

The D3D12 backend uses [WinPixEventRuntime](https://www.nuget.org/packages/WinPixEventRuntime/1.0.240308001)
for named GPU events. The sample build copies the runtime DLL from the restored
NuGet package. PIX installation is required for GPU capture.

```powershell
.\build\bin\x64\Debug\BorealShowcase.exe --tool pix
.\build\bin\x64\Debug\BorealShowcase.exe --tool pix open-capture-tool capture
.\build\bin\x64\Debug\BorealShowcase.exe --tool pix tool-path 'C:\Tools\PIX\WinPixGpuCapturer.dll'
```
