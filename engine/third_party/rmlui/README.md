# Showcase game UI

Showcase renders the level-transition overlay with RmlUi 6.2 and FreeType 2.13.3.
The engine's render project builds the pinned sources with CMake 3.25 or newer
and the Visual Studio 2026 x64 toolchain. The first build downloads the archives
and verifies their SHA-256 hashes. The dependency build uses Debug libraries for
Debug and Release libraries for Release and Deploy.

Run Showcase and press **F6** to request another packaged level. The sample
tries Village Street, the PBR test, and Motion Vectors in that order, skipping
the active level and any unavailable levels. The debug menu's scene selector
also uses the async transition. The overlay shows the destination while the
transition is pending and reports a failed load.

In the editor, open the repository Showcase project, start Play, and press **F6**
with the game viewport focused. The overlay is drawn into the viewport during
Play, including fullscreen Play. Stop returns to the authored level.

The render interface uses the engine RHI and the direct queue. It supports
indexed geometry, image and font textures, rectangular clipping and
premultiplied alpha blending. The prototype document has no interactive
controls or advanced RCSS transforms, masks, or filters.

RmlUi uses the MIT license, FreeType uses the FreeType License, and the bundled
Source Sans 3 font uses the SIL Open Font License. Showcase owns the screen in
`source/ui` and its assets in `data/ui`. The build stages that asset tree
recursively. The font license travels with the font under `data/ui/fonts`,
while the RmlUi and FreeType notices are staged under `licenses`.
