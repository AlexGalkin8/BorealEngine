# Changelog

## Unreleased · 0.1.0-dev

### Rendering

- Added a D3D12 inline ray tracing backend for traced diffuse lighting, environment
  light, reflections and shadow visibility. [Backend selection](docs/command-line.md)
  defaults to Auto. It tries DXR first and falls back to Radeon Rays on initialization
  failure. Both backends support explicit selection.
- Updated [Low and Medium](docs/rendering.md#render-quality) for traced lighting. High is unchanged.
  Full BRDF continuation preserves the second diffuse interaction at reduced resolutions.
  The reflection composite limits bright environment leaks at thin silhouettes.
- Updated sampling at secondary hits so differences in backend triangle numbering
  no longer change the random direction for a matching indexed triangle.
- Added a frame-wide Render Graph with pass culling, transient allocation planning,
  parallel recording, explicit queue dependencies and GPU timing diagnostics.
- Added GPU occlusion and light culling, indirect draw batching, mesh LODs, Mesh
  Decals, traced hit lighting, image-space reuse and NVIDIA denoising controls.
- Retire transient upload pages after fence completion and retain one regular page
  per active graphics or compute list. See the [memory measurements](docs/gpu-resources.md).

### Editor and diagnostics

- Added a project browser and level editing with model hierarchies, mesh and light
  components, selection, transform gizmos, Play mode and persistent panel layout.
- Added an Asset Browser with folders, dependency inspection, source thumbnails,
  on-demand geometry previews and binary level editing.
- Added Render Graph inspection, render target previews, pixel inspection, per-pass
  settings, frame timing history and GPU memory breakdowns in the Debug Menu.

### Files and distribution

- Added the [MIT License](LICENSE) for original code and shaders. Both Windows
  archives include the license and third-party notices.
- Added engine and build identification in logs, executable metadata and About.
- Added versioned project and scene formats, persistent asset GUIDs and compatibility
  checks for saved files and derived caches.
- Added typed texture, material, mesh and scene products with per-chunk compression.
  Deploy packages the dependencies of selected levels without reimporting ready products.
- Added GUID-based Deploy archives for static scenes, terrain layers and foliage,
  with optional encryption. Legacy projects can stage loose dependencies. Encrypted
  builds require a fully migrated selection.
- Standalone Editor installations can create scene projects without Visual Studio.
  Input bindings now load from UTF-8 paths, including project folders with Cyrillic names.
- Stock Deploy uses the procedural material studio for the PBR demonstration.
  Editor, development scenes and custom selections retain their authored lighting.
- Added [separate Windows archives](docs/build.md#build-verified-archives) for the Editor
  and packaged Showcase, with executable metadata, content and checksum verification.

### Preview limitations

- The stock Showcase archive includes `motion_vectors` and `test_pbr_material`.
  Larger comparison levels require the development checkout.
- The [fullscreen measurements](agent/research/software-tracing-budget/release-pacing.md)
  cover one laptop and a specific tracing profile. Performance varies with the scene,
  device and quality settings.
- Verify the [release checklist](agent/tasks/083-engine-release.md) before publishing.
