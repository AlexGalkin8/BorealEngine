# 077 — Shader source layout and path resolution

Status: planned. Priority: P1. Related milestones: M0–M2 and M6.

## Starting point

[D3D12ShaderCompiler](../../engine/source/render/source/interface/d3d12/d3d12shadercompiler.cpp)
appends `.hlsl` when required and selects an executable-relative `shaders`
directory or a development checkout found by walking parent directories.
Its include handler also searches staged `shader-includes`. This resolution
is coupled to the executable layout and a single global shader root.

## Plan

1. Inventory shader names, include trees, third-party includes and output
   layouts in Editor, BorealShowcase, BorealTerrain and generated projects.
   Define a portable logical shader path, explicit source roots and their
   precedence. For example, use `engine:/`, `project:/` and named vendor
   roots mapped to physical directories at application initialization.
2. Route shader requests through the resolver. Preserve legacy shader names
   during migration. Support source-relative nested includes and explicit
   root-qualified shared includes. Make ambiguity, missing files and invalid
   root escapes diagnosable. Record the full attempted and resolved paths.
3. Collect canonical logical dependencies with content fingerprints for the
   shader cache and reverse dependency index. Preserve the compiler's source
   locations and the include search order. Account for a missing include
   appearing or a higher-priority source becoming available after reload.
4. Organize the existing HLSL by area incrementally and migrate each caller
   and build/staging rule together. Keep optional SDK sources under their
   own mapped roots. Support paths containing spaces and non-ASCII names.

## Acceptance criteria

- Resolve the same engine shader from Editor, both samples and a generated
  project on a different working directory or checkout drive.
- Compile two shaders with identical filenames in different roots, a
  nested relative include and a shared include. Report duplicate or missing
  resources with precise logical and physical paths.
- Editing an engine or project include invalidates the dependent shaders.
  A failed lookup corrected on disk can reload. Debug, Release and the
  current Deploy layout continue to locate their intended inputs.

## References

- [Wicked Engine shader compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/wiShaderCompiler.cpp)
- [Unreal Engine RenderCore](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/RenderCore) for virtual shader source directory mappings.
- [DXC API](https://github.com/microsoft/DirectXShaderCompiler/blob/main/include/dxc/dxcapi.h)
