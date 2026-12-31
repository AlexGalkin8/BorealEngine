# BorealShowcase third-party notices

Paths below are relative to the directory containing the packaged executable.

The original Boreal Engine code and shaders use the MIT License in `LICENSE`.
Third-party components and adaptations retain their own licenses. The engine
license excludes scene data, models, textures, fonts, logos and other media.

- **PBR Material Test** by [ft-lab](https://ft-lab.github.io/gltf.html), source
  [gltfTest_PBRMaterial.glb](https://ft-lab.github.io/gltf/pbr_material/gltfTest_PBRMaterial.glb).
  The author lists [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) on the sample page.
  The original GLB also includes a [CC0](https://creativecommons.org/publicdomain/zero/1.0/) declaration.
  Boreal adjusted texture addressing, material colors and alpha gradients and converted the
  scene, meshes, materials and textures to native products with new lighting.
- **PBR test environment.** The stock Showcase uses Boreal's procedural material studio lighting.
- **Assimp** is included when enabled at build time. See `licenses/assimp.txt`.
  Notices for the packaged import library's dependencies are in `licenses/assimp-*.txt`.
- **tinygltf and bundled single-header dependencies** are compiled into the executable. See `licenses/tinygltf.txt` and the notices in the upstream source at https://github.com/syoyo/tinygltf.
- **DirectXTex** and **meshoptimizer** are included in the asset pipeline. See `licenses/directxtex.txt` and `licenses/meshoptimizer.txt`.
- **LZ4 and Zstandard** compress assets. See `licenses/lz4-license.txt` and `licenses/zstd-license.txt`.
- **D3D12 Memory Allocator** manages GPU allocations. See `licenses/D3D12MA.txt`.
- **Intel XeGTAO** supplies ambient occlusion shaders. See `licenses/xegtao.txt`.
- **Microsoft DirectX Shader Compiler and DXIL validator** come from the selected Windows SDK. See `licenses/sdk_license.rtf` and `licenses/sdk_third_party_notices.rtf`.

- **RmlUi 6.2** is distributed under the MIT license. See `licenses/RmlUi-LICENSE.txt` and `licenses/RmlUi-containers.txt`.
- **FreeType 2.13.3** is distributed under the FreeType License. Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved. See `licenses/FreeType-FTL.txt`.
- **Source Sans 3** is distributed under the SIL Open Font License. See `data/ui/fonts/LICENSE-source-sans.md`.

- **NVIDIA Real-Time Denoisers (NRD)** are optional. See `licenses/NRD-LICENSE.txt`.
  For the bundled MathLib and ShaderMakeBlob see `licenses/MathLib.txt` and `licenses/ShaderMake.txt`.
- **Radeon Rays 4.1 and spdlog** are optional. Packages with `boreal-radeonrays.dll` include the kernels in `radeonrays-kernels/` and the notices in `radeonrays-license.txt` and `radeonrays-spdlog-license.txt`.
  The bundled fmt library is covered by `licenses/fmt.txt`.

The Editor and Showcase distribution archives include additional notices in `licenses/` for the
screen-space trace adapted from AMD FidelityFX SSSR (`FidelityFX-SSSR.txt`), the intersection
shader adapted from Radeon Rays (`RadeonRays-intersections.txt`), JSON for Modern C++
(`JSON-for-Modern-CPP.txt`), stb_image and stb_image_write (`stb_image.txt` and `stb_image_write.txt`).

The package requires the x64 Microsoft Visual C++ v14 Redistributable at least as recent as the build toolset.
