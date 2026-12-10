# GPU resource manager smoke check

Requires a working Debug x64 engine build, D3D12 hardware/driver and the matching
DXC DLLs already available in the sample's Debug executable directory.
Run from Developer PowerShell at the repository root:

```powershell
cl /nologo /std:c++20 /EHsc /MDd /DBOREAL_DEBUG /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNOMINMAX /Iengine/include engine/tests/render/gpuresourcemanager_smoke.cpp /Fe:engine/build/checks/gpumanagercheck.exe /Fo:engine/build/checks/gpumanagercheck.obj /link /LIBPATH:engine/build/lib/render/x64/Debug /LIBPATH:engine/build/lib/core/x64/Debug /LIBPATH:engine/build/lib/platform/x64/Debug render.lib core.lib platform.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib /PDB:engine/build/checks/gpumanagercheck.pdb
```

Create `engine/build/checks` first if absent. If compilation succeeds, run the
executable with the Showcase Debug output directory on `PATH` so its matching
runtime DLLs are discoverable:

```powershell
$env:PATH = "$(Resolve-Path samples/borealshowcase/build/bin/x64/Debug);$env:PATH"
.\engine\build\checks\gpumanagercheck.exe
```

The check repeats device creation and destruction three times. It verifies managed
pointer stability after resource storage grows, aligned upload suballocations
while two command lists record concurrently, page growth, fence-gated reuse,
and GPU copies from nonzero upload offsets. Nonzero exit means failure. It
requires no window.
