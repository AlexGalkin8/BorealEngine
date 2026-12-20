# Boreal Showcase

Use the [launch guide](../../docs/running-showcase.md) to build and run the
sample. The following comparisons use Debug or Release, **F6** for the level
menu and **F1** for the debug menu. The current [settings](data/settings.json)
select Intel Sponza, XeGTAO and hybrid reflections.

## Intel Sponza

Git LFS stores the binary geometry, textures and HDR environments for the
default level. If the checkout skipped large files, run this from the repository
root before launching Showcase or opening it in the editor.

```powershell
git lfs pull --include="samples/borealshowcase/data/scenes/intel_sponza/**"
```

The [level](data/scenes/intel_sponza/intel_sponza.json) defines a comparison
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
when restoring the scene. See the [asset credits](data/scenes/intel_sponza/credits_license.txt).

## Cornell Box

Choose `cornell_box` or `cornell_box_spheres` from **Levels**. The presets
share the same red and green walls, camera, ceiling light and manual exposure
of 0 EV. The first has two matte blocks. The second has a matte sphere and a
polished metal sphere. The ceiling panel is emissive, a point light supplies
direct lighting, and both presets use a black HDR environment.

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
to install Radeon Rays for software GI and software reflections. Install NRD
to compare NVIDIA denoisers with the built-in filter. Rebuild Showcase after
installing the runtimes.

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
