# Boreal Engine for Windows

Extract each ZIP into its own folder. Keep the executable, configuration,
libraries, shaders and data together. The Editor and Showcase run independently.

Use Windows x64, a Direct3D 12 adapter with feature level 12.0 and Shader Model
6.6 or higher, a current graphics driver and the x64 Microsoft Visual C++ v14
Redistributable. The renderer selects DXR on supported hardware and falls back
to Radeon Rays if DXR initialization fails.

## Editor

Run `Editor.exe`. Select **New Project**, choose a writable location and enter
an unused name. A new scene opens with an empty grid. Save the project and
keep its folder together. Use **Open Project** with the `.borealproject` file
to reopen it. Press **Esc** to leave Play mode. Building a C++ game requires
the matching engine checkout and Visual Studio.

## Showcase

Run `BorealShowcase.exe`. The first level shows moving cubes. Press **F6**
and choose **test_pbr_material** to see the material chart under Boreal's
studio lighting. Use the right mouse button to look around, **WASD** to move
and **Q** or **E** to move down or up. Press **F6** again to return to
**motion_vectors**. The packaged levels load from `data/content.pak`.
The larger development scenes are available in the source checkout.

## Rendering credits

Boreal uses **NVIDIA Real-Time Denoisers (NRD)** to filter traced lighting.
See `licenses/NRD-LICENSE.txt`. Radeon Rays provides software
ray tracing. The credits in `third-party-notices.md` identify
the other bundled components and their terms.

The MIT terms in `LICENSE` apply to original Boreal code and shaders.
Third-party components retain their own licenses. Scene data, models,
textures, fonts, logos and other media are outside the Boreal MIT grant.
