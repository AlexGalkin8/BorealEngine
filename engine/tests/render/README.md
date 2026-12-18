# GPU resource manager smoke check

Requires a working Debug x64 engine build, a D3D12 device and driver, and the DXC
and WinPixEventRuntime DLLs in the sample's Debug executable directory.
Run from Developer PowerShell at the repository root:

```powershell
cl /nologo /std:c++20 /EHsc /MDd /DBOREAL_DEBUG /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNOMINMAX /Iengine/include `
  engine/tests/render/gpuresourcemanager_smoke.cpp `
  /Fe:engine/build/checks/gpumanagercheck.exe /Fo:engine/build/checks/gpumanagercheck.obj /link `
  /LIBPATH:engine/build/lib/render/x64/Debug /LIBPATH:engine/build/lib/core/x64/Debug /LIBPATH:engine/build/lib/platform/x64/Debug `
  /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 `
  render.lib core.lib platform.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib shell32.lib WinPixEventRuntime.lib `
  /PDB:engine/build/checks/gpumanagercheck.pdb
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

## Radeon Rays wide BVH check

`radeonwidebvhcheck.cpp` compares the BVH4, BVH8 and Compressed BVH4 compute traversals against
the original Radeon Rays flat BVH for the same geometry and rays. The test
covers a single triangle, partial wide nodes, shuffled geometry, overlapping
depth layers, a 65,537-triangle depth stack, geometry translated far from the
world origin, miss and inactive rays, nonzero
ray offsets, direct and compacted queries, primary sorting, hierarchy
replacement and return to Flat BVH.
Closest-hit primitive IDs and barycentrics and any-hit visibility must match.
For Compressed BVH4 the test repeats each query with deferred-node pruning
disabled and enabled, including compacted and sorted queries.
It enables D3D12 GPU-based validation when available.

Build Release x64 Showcase first, including its Radeon Rays runtime. From a
Developer PowerShell at the repository root:

```powershell
$check = "engine/build/checks/radeonwidebvhcheck"
New-Item -ItemType Directory -Force $check | Out-Null
cl /nologo /std:c++20 /EHsc /O2 /MD /Gy /DBOREAL_RELEASE /DBOREAL_NRD /DBOREAL_PROFILING /DUSE_DEBUG_NAMES `
  /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE /Iengine/include /Iengine/include/engine/render `
  /Iengine/source/render/source /Iengine/source/core/include /Iengine/source/engine/source `
  /Iengine/build/nrd/NRD-4.18.0/Include /Iengine/third_party/imgui /Iengine/third_party/implot `
  engine/tests/render/radeonwidebvhcheck.cpp /Fo:$check/check.obj /Fe:$check/check.exe /link /LTCG `
  /LIBPATH:engine/build/lib/engine/x64/Release engine.lib engine/build/assimp/install/release/lib/Assimp.lib `
  /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 WinPixEventRuntime.lib `
  d3d12.lib dxgi.lib dxguid.lib kernel32.lib user32.lib gdi32.lib winspool.lib comdlg32.lib advapi32.lib `
  shell32.lib ole32.lib oleaut32.lib uuid.lib odbc32.lib odbccp32.lib delayimp.lib /DELAYLOAD:d3d12.dll
```

Copy the Release runtime DLLs and `radeonrays-kernels` directory from the
Showcase executable directory beside `check.exe`. Run it from the repository
root so the engine shader directory is discoverable. A nonzero exit status
indicates a comparison or validation failure.
