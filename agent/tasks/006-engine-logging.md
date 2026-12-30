# 006 — Add engine logging

Status: implemented. Release diagnostics verified.

## Implementation

The engine logger in `engine/core/utility/log.h` provides `LOG_INFO`,
`LOG_WARNING`, and `LOG_ERROR`. Each call takes a category and a C++20 format
string. The logger records the source file and line automatically.

```cpp
LOG_WARNING("Renderer", "Resize to {}x{} skipped.", width, height);
```

Every log line starts with `[BorealEngine]`, followed by the level, category,
and message. The source file name and line appear at the end, for example
`(deferredrenderer.cpp:149)`.

Debug and Release write to `stderr` and the Windows debugger output stream.
Deploy writes warnings and errors to `stderr` and omits informational messages.
To save a session, redirect `stderr` when launching the process.

D3D12 device initialization and resize diagnostics use the shared logger.
Swapchain failures include the failed DXGI operation and its `HRESULT` where
available. `DeferredRenderer::resize` logs skipped resizes when the replacement
frame targets cannot be allocated. The editor keeps its last viewport and
throttles attempts for an unchanged size after an allocation failure.
The `D3D12_ASSERT` family reports the expression, `HRESULT` and call site in every configuration.
Only Debug breaks into the debugger. The return variants then propagate the
failure. Buffer and texture allocation errors include the requested size.

## Failure reporting

- Input configuration warnings identify the file. Mouse registration errors
  report the Win32 operation and error code. A terminal scene upload failure
  names the scene and explains why the frame loop stops.
- D3D12 reports the removal reason when a Direct fence detects a lost device,
  on presentation failure or during shutdown. Repeated idle failures are
  grouped per device until the failing queues change or a wait succeeds.
- Render Graph reports the stage and outcome of the retry without FXAA.
  The renderer suppresses consecutive identical reports for the same size.
  SSGI and mesh decal diagnostics also track their own failure state. Backend
  allocation diagnostics remain independent.
- DXC reports the source, entry point, target profile, defines and compiler
  diagnostic for initial compilation and manual reload. A changed dependency
  during reload identifies the file that invalidated the batch.

## Verification

The [CPU diagnostics test](../../engine/tests/render/README.md#d3d12-diagnostics-check)
checks all four HRESULT macros in Debug, Release and Deploy. It intercepts
the logger and the debugger break without opening a graphics device.

Debug and Release x64 builds passed. The Debug sample passed eight resizes,
minimize and restore, and a normal close. A Release probe captured `stderr`
and confirmed that two rejected DXGI resizes log the same failing operation,
dimensions, `HRESULT`, and call site. Exhausting the DSV heap logged the reason
for skipping the renderer resize. Both resize paths succeeded on retry.
The Visual Studio Output window was outside this check.

A separate assertion probe verified the expression, `HRESULT`, and macro call
site in Debug, with one debugger break. The return variant evaluated the
expression once and returned the fallback value in both configurations.
The Debug sample and Release resize probe both emitted the `[BorealEngine]`
prefix and short source locations in `stderr`.
