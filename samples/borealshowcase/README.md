# Boreal Showcase

Use the [launch guide](../../docs/running-showcase.md) to build and run the
sample. The following comparisons use Debug or Release, **F6** for the level
menu and **F1** for the debug menu. The current [settings](config/settings.json)
select Intel Sponza, XeGTAO and hybrid reflections.

## Runtime and authoring assets

Editor, Showcase and Deploy share the binary levels in `data/scenes/<name>.bscene`.
Save edits directly in Editor. Deploy copies only the selected levels and their dependencies.

| Directory under `data/` | Contents |
| --- | --- |
| `scenes/` | Nine editable levels, one .bscene per level |
| `models/` | One directory per model with its geometry, materials and textures |
| `hdri/` | Sky and studio environments |
| `ui/` | Loading screen and fonts |

Each set contains mesh, material and optional texture products. Scenes store
the hierarchy. Use **Place mesh** to reuse individual primitives. Each `.bmesh`
contains the original geometry and any simplified index buffers. File names are
for browsing. References use the GUID and sub-ID stored in the binary header.
Move assets rather than copying them within the data root to avoid duplicate IDs.
Debug and Release record staged asset paths in `showcase-assets.txt` in the intermediate directory.
A later build moves stale tracked copies to `previous-assets/` there. Copies made
before tracking began are outside the manifest and may need a clean output directory.

The original import inputs under `authoring` are optional. To deliberately replace
the edited levels from a source snapshot, build the Deploy cooker, back up your
work and run `./engine/deploy/cook_scenes.ps1 -Projects borealshowcase -ImportRoot samples/borealshowcase/authoring -PublishShowcase`.
Publication matches imported assets to current project paths by ID. An unknown
product stops publication before replacement. Choose a project path for that
product from the loose import output first. Only the matched files are replaced.
Other levels and folders stay in place. The previous versions are in the build batch under `previous/`.

## Intel Sponza

Git LFS stores the binary geometry, textures and HDR environments for the
default level. If the checkout skipped large files, run this from the repository
root before opening the project. Only source reimport needs the original glTF and images.

```powershell
git lfs pull --include="samples/borealshowcase/data/**"
```

The [level](authoring/scenes/intel_sponza/intel_sponza.json) defines a comparison
camera and directional light, uses the sky-only environment, and aligns the
sun disk with the light. The default Deploy package uses a smaller level set.
See [Build a Deploy package](../../docs/build.md#build-a-deploy-package).

To restore original files from the published
[Intel Sponza Base Scene archive](https://www.intel.com/content/www/us/en/content-details/830833/sponza-base-scene.html),
run the following command in PowerShell 7. The installer overwrites the
extracted model files, original HDR environment, credits and level JSON.

```powershell
pwsh -NoProfile -File .\samples\borealshowcase\install_intel_sponza.ps1 -ArchivePath C:\Downloads\main_sponza.zip
```

The archive supplies `kloppenheim_05_4k.hdr`. The level also needs
`kloppenheim_05_sky_only_4k.hdr` from Git LFS. Keep both environment files
when restoring the scene. See the [asset credits](authoring/scenes/intel_sponza/credits_license.txt).

## Cornell Box

Choose `cornell_box_spheres` from **Levels**. The scene uses a matte sphere, a polished metal sphere, a ceiling panel, a point light and a black HDR environment at 0 EV.

In `cornell_box_spheres`, use these controls to isolate effects.

- **Render > Passes > Point shadows** opens the controls for the ceiling
  light's shadows. Toggle **Enabled** or compare PCSS, PCF and unfiltered
  sampling under **Shadow filter**. Each cubemap face is 512 × 512 pixels.
  **Render > Lights > Point lights** controls the individual light's position,
  source radius and shadow casting.
- **Render > Passes > Indirect Specular** offers **Software Specular** and
  **SSR + Software Specular** under **Reflection mode**. For SSR alone,
  disable **Indirect Specular** and enable **Screen-space reflections**.
  Move sideways until a wall leaves the screen and inspect the reflected wall
  on the metal sphere. **Render > Debug view > Reflection Sources** shows SSR
  in red, software specular in green and specular IBL in blue.
- **Render > Debug view > Indirect Only** isolates indirect diffuse lighting.
  Keep the camera fixed and compare the shaded side of the matte sphere, the
  floor near the walls and the lower back wall. Switch back to **Final** to
  see the combined result.

### Software GI

Follow [Optional ray tracing and denoising](../../docs/build.md#optional-ray-tracing-and-denoising)
to install Radeon Rays for software GI and software reflections. Rebuild Showcase
after installing Radeon Rays. MSBuild prepares NRD automatically by default.

**Uncommitted working-tree change** — the local
[runtime target](../../engine/applicationruntime.targets) also stages Radeon
Rays for Deploy. Build the runtime before packaging a level that uses it.

Open **Render > Passes > Indirect Diffuse**. Compare the selected **Mode**
with the actual frame status, especially when an optional runtime is missing.

| Mode | How to compare it |
|---|---|
| Software GI (Pixel Rays) | Start with the default full viewport resolution, one ray per pixel and one diffuse bounce. Compare **Temporal + Bilateral**, **NVIDIA NRD (REBLUR)** and **NVIDIA NRD (RELAX)**. The built-in filter handles unavailable NRD. |
| Software GI (Probes) | Compare 96, 192 and 384 rays per probe. **Software GI Probes** shows the 6 × 6 × 6 grid. |
| SSGI or RSM | Compare screen-space lighting with point-light reflective shadow maps. RSM needs a shadow-casting point light and cubemap budget. |
| SSGI + RSM | Inspect how point-light RSM fills low-coverage screen-space regions. |
| SSGI + Software GI | Use one diffuse bounce and enable **Sky Bounce**. Screen-space tracing runs first and Radeon Rays handles misses. |

In pixel mode, **Settings > Simple** offers shared quality presets for diffuse
and specular rays. **Settings > Advanced > Trace Resolution** lets you select
the resolutions separately in each pass. At a 1920 × 1080 viewport, **Half**
traces at 960 × 540. The diffuse pass also offers a fixed 1080p setting.

The software lighting path takes the first active point light and the
directional light when available. Use **Render > Pass Map** to inspect which
passes ran and which outputs are available.

## Many Lights

Choose `many_lights` to inspect 96 shadow-casting point lights and ten emissive
strips in a gallery with a black environment and 0 EV exposure. The level also
contains a rectangular area light. The editor saves its properties under
**Lighting**. Rendering that light is pending.

- Change **Render > Passes > Point shadows > Cubemap budget** to compare with
  the level's initial budget of 96 shadow maps.
- Open **Render > Passes > Point light culling** and toggle **Enabled**.
  At 16 or more active lights, the GPU can build light masks for 32 × 32 pixel
  tiles. Compare against a full scan and inspect **Checked lights** and
  **Lights in any tile**. The deferred lighting path supports up to 1,024
  point lights and 96 point-shadow maps.
