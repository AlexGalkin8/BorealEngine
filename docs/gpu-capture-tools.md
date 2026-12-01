# GPU capture tools

BorealShowcase selects RenderDoc or PIX on Windows with `--tool <name>`. Run the
examples from `samples/borealshowcase` or add the
flags to the sample project's **Debugging > Command Arguments** in Visual Studio.
See [Run the sample](../README.md#run-the-sample) for the working directory and
runtime dependencies.

## Launch options

Use `--tool <name> [options]`. See the [command-line reference](command-line.md)
for how to combine it with other startup commands.

| Option | Behavior |
|---|---|
| `tool-path <path>` | Overrides the selected tool's library path. |
| `open-capture-tool live` | Opens the RenderDoc UI and connects to the running sample. |
| `open-capture-tool capture` | Opens the saved capture after a manual frame capture. |

## RenderDoc

Use `--tool renderdoc` to enable the in-process capture API. The sample loads
`%ProgramFiles%\RenderDoc\renderdoc.dll` by default before initializing D3D12.
For a custom installation, pass `tool-path` with the path to the DLL. If the
capture API is unavailable, the sample logs a warning and starts normally.
Press **F1** in the sample, then select **Tools > Capture frame**. The sample logs the saved `.rdc` path.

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
If the library is unavailable, the engine logs a warning and starts normally.

Press **F1**, then select **Tools > Capture frame**. The engine saves a
`.wpix` file under `%TEMP%\BorealEngine\captures` and logs its path. Add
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
