# Boreal Editor third-party notices

Paths are relative to Editor.exe in the Windows preview or release archive.

The original Boreal Engine code and shaders use the MIT License in `LICENSE`.
Third-party components and adaptations retain their own licenses. The engine
license excludes scene data, models, textures, fonts, logos and other media.

- Assimp, tinygltf, DirectXTex and meshoptimizer are used by the asset pipeline. See
  `licenses/assimp.txt`, `licenses/tinygltf.txt`, `licenses/directxtex.txt` and `licenses/meshoptimizer.txt`.
  The `licenses/assimp-*.txt` files cover the import library's dependencies.
  Notices for the bundled single-header libraries are in `licenses/JSON-for-Modern-CPP.txt`,
  `licenses/stb_image.txt` and `licenses/stb_image_write.txt`.
- Texture and mesh compression uses LZ4 and Zstandard. See `licenses/lz4-license.txt` and `licenses/zstd-license.txt`.
- See `licenses/D3D12MA.txt` for D3D12 Memory Allocator, `licenses/xegtao.txt` for Intel XeGTAO
  and `licenses/FidelityFX-SSSR.txt` for the screen-space trace adapted from AMD FidelityFX SSSR.
- The package includes NVIDIA Real-Time Denoisers (`licenses/NRD-LICENSE.txt`), Radeon Rays
  (`radeonrays-license.txt`) and spdlog (`radeonrays-spdlog-license.txt`). The adapted intersection
  shader has its own notice in `licenses/RadeonRays-intersections.txt`.
  For MathLib, ShaderMakeBlob and fmt see `licenses/MathLib.txt`, `licenses/ShaderMake.txt`
  and `licenses/fmt.txt`.
- ImGuizmo uses the MIT license. See `licenses/ImGuizmo.txt` and `licenses/ImGuizmo-source.txt`.
- Dear ImGui, Tracy and the RenderDoc API header are covered by `licenses/ImGui.txt`,
  `licenses/Tracy.txt` and `licenses/RenderDoc.txt`. See also `licenses/Tracy-concurrentqueue.txt`
  and `licenses/Tracy-SPSCQueue.txt` for Tracy's queue implementations.
  ImGui's stb text, packing and font code uses the same notice as `licenses/stb_image.txt`.
  ProggyClean.ttf, copyright © 2004, 2005 Tristan Grimmer, is embedded in ImGui and uses
  the MIT terms in `licenses/ImGui.txt`.
- Source Sans 3 uses the SIL Open Font License in `fonts/LICENSE-source-sans.md`.
  See also `licenses/RmlUi-LICENSE.txt`, `licenses/RmlUi-containers.txt` and `licenses/FreeType-FTL.txt`.
  Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved.
- For the SDK compiler and validator see `licenses/sdk_license.rtf` and `licenses/sdk_third_party_notices.rtf`.
  For the PIX runtime see `licenses/WinPixEventRuntime-license.txt` and `licenses/WinPixEventRuntime-ThirdPartyNotices.txt`.

The Editor requires the x64 Microsoft Visual C++ v14 Redistributable at least as recent as the build toolset.
Building a game project requires the matching engine source checkout and toolchain.
