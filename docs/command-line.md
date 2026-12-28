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

## Examples

Run from `samples/borealshowcase` after [building the sample](running-showcase.md).
The first command selects the material sphere grid. The second enables
RenderDoc with the standard sample settings.

```powershell
.\build\bin\x64\Debug\BorealShowcase.exe --settings 'config/motion_vectors_settings.json'
.\build\bin\x64\Debug\BorealShowcase.exe --tool renderdoc --settings 'config/settings.json'
```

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
