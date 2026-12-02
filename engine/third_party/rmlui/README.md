# Showcase game UI

Showcase renders the level-transition overlay with RmlUi 6.2 and FreeType 2.13.3.
The engine's render project builds the pinned sources with CMake 3.25 or newer
and the Visual Studio 2026 x64 toolchain. The first build downloads the archives
and verifies their SHA-256 hashes. The dependency build uses Debug libraries for
Debug and Release libraries for Release and Deploy.

In Showcase, click **Levels** or press **F6** to open the level menu. The active level is marked.
Choose a level with the mouse or use the arrow keys and **Enter**. The overlay shows the
destination and animates three dots while the transition is pending. It reports failed loads.

In the editor, open the repository Showcase project and start Play. Use the menu in the game
viewport, including fullscreen Play. Stop returns to the authored level.

The render interface uses the engine RHI and the direct queue. It supports
indexed geometry, image and font textures, rectangular clipping and
premultiplied alpha blending. Advanced RCSS transforms, masks, and filters are unsupported.

RmlUi uses the MIT license, FreeType uses the FreeType License, and the bundled
Source Sans 3 font uses the SIL Open Font License. Showcase owns the screen in
`source/ui` and its assets in `data/ui`. The build stages that asset tree
recursively. The font license travels with the font under `data/ui/fonts`,
while the RmlUi and FreeType notices are staged under `licenses`.
