# BorealShowcase third-party notices

Paths below are relative to the directory containing the packaged executable.

- **PBR Material Test.** by ft-lab, CC0. Source: https://sketchfab.com/3d-models/gltf-test-pbr-material-2fe88c82edf24a9f8b608c11a0eb6920
- **Assimp** is included when enabled at build time. See `licenses/assimp.txt`.
- **tinygltf and bundled single-header dependencies** are compiled into the executable. See `licenses/tinygltf.txt` and the notices in the upstream source at https://github.com/syoyo/tinygltf.
- **DirectXTex** and **meshoptimizer** are included in the asset pipeline. See `licenses/directxtex.txt` and `licenses/meshoptimizer.txt`.
- **Intel XeGTAO** supplies ambient occlusion shaders. See `licenses/xegtao.txt`.
- **Microsoft DirectX Shader Compiler and DXIL validator** come from the selected Windows SDK. See `licenses/sdk_license.rtf` and `licenses/sdk_third_party_notices.rtf`.

- **RmlUi 6.2** is distributed under the MIT license. See `licenses/RmlUi-LICENSE.txt`.
- **FreeType 2.13.3** is distributed under the FreeType License. Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved. See `licenses/FreeType-FTL.txt`.
- **Source Sans 3** is distributed under the SIL Open Font License. See `data/ui/fonts/LICENSE-source-sans.md`.

- **NVIDIA Real-Time Denoisers (NRD)** are optional. Packages with `NRD.dll` include `licenses/NRD-LICENSE.txt`.
- **Radeon Rays 4.1 and spdlog** are optional. Packages with `boreal-radeonrays.dll` include the kernels in `radeonrays-kernels/` and the notices in `radeonrays-license.txt` and `radeonrays-spdlog-license.txt`.

The package requires the x64 Microsoft Visual C++ v14 Redistributable at least as recent as the build toolset.
