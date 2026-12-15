# Command-line reference

Startup commands begin with `--`. Tool parameters follow the tool name without
a prefix.

| Command | Behavior |
|---|---|
| `--settings <path>` | Loads the specified settings file. The default is `data/settings.json`. |
| `--tool <name> [options]` | Enables RenderDoc, PIX, or Tracy. See [GPU capture tools](gpu-capture-tools.md) and [Tracy](tools.md#tracy). |

A tool's parameters end at the next startup command or at the end of the
argument list. Quote paths that contain spaces. A standalone `--` ends startup
command parsing.

Invalid values and duplicate startup options produce a `Startup` warning and
stop the launch. Debug and Release warn about and ignore unknown startup
arguments. Deploy accepts `--settings` and warns before rejecting other
startup arguments.

Run from `samples/borealshowcase`.

```powershell
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc --settings 'data/settings.json'
```
