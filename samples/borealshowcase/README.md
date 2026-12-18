# Boreal Showcase

## Cornell Box

Choose `cornell_box` or `cornell_box_spheres` from **Levels** (F6).
The two presets use original meshes and share the same red and green walls,
camera, ceiling light, and manual exposure of 0 EV. The first has two matte
blocks. The second has a matte sphere and a polished metal sphere for checking
how reflections differ from diffuse shading under the same lighting.

The ceiling panel is emissive, and a point light supplies the direct lighting.
Both presets use a black HDR environment so the renderer prepares the BRDF
lookup required by SSR without adding environment light to the room.

In `cornell_box_spheres`, the ceiling point light casts shadows filtered with
3 × 3 PCF using a 512 × 512 depth cubemap. Press F1 and toggle **Render > Passes >
Point shadows** for an A/B comparison. Use **Render > Lights > Point lights**
to move the source or toggle **Cast shadows** on that light.

In `cornell_box_spheres`, use **Render > Passes > Screen-space reflections**
to toggle SSR. With the default camera, compare the colored walls on the metal
sphere. Move the camera sideways to test reflections as their source leaves the
screen. For diffuse GI, keep the camera fixed and compare the shaded side of
the matte sphere, the floor near the walls, and the lower back wall.

### Software GI

Build and stage the optional Radeon Rays 4.1 D3D12 compute runtime from the
repository root in PowerShell 7:

```powershell
pwsh -NoProfile -File .\engine\third_party\radeonrays\build.ps1
```

The script stages Showcase Release by default. Subsequent Debug and Release
builds copy the built runtime and its kernels to the application output.
Showcase Debug and Release start in `intel_sponza` with **Indirect Diffuse**
(Software GI) and **Indirect Specular** enabled. To compare with screen-space
reflections, toggle **SSR** on its own card in **Pass Map**. Under
**Render > Passes > Indirect Diffuse**, select **Probes** under **Mode**
to try 96, 192, or 384 **Rays per probe**. Choose **Indirect Only** to isolate
the lighting or **Software GI Probes** to inspect the grid. Circles show probe
irradiance and red crosses show rejected probes through geometry. Select
**SSGI + RSM** under **Mode** to compare with those two techniques combined.

For NVIDIA NRD, run `pwsh -NoProfile -File .\engine\third_party\nrd\build.ps1`
from the repository root and rebuild the application. The Windows SDK, CMake,
and Visual Studio C++ build tools are required. The build stages the pinned
NRD runtime beside the executable when the SDK is present.

Software GI defaults to **Pixel Rays** at a fixed 1920 × 1080 trace resolution
with **NVIDIA NRD (REBLUR)**. **Trace Resolution** also offers viewport-relative
presets. The **Denoiser** setting also offers
**Temporal + Bilateral** and **NVIDIA NRD (RELAX)**. The built-in filter
handles builds without the optional runtime. Use **Indirect Only** to compare
diffuse lighting and look for **NRD REBLUR Diffuse** or **NRD RELAX Diffuse**
in GPU timings.

The first version traces opaque triangles against a world-space BLAS and
lights a 6 × 6 × 6 probe grid from the first active point light. Material
evaluation uses the imported diffuse factors. The probes update when the
geometry or selected light changes. Each camera frame resolves the cached
irradiance. Masked meshes, terrain, textured hit materials, and multi-light
probe lighting are outside this prototype.

Enable **Half-resolution pixel rays** in the same settings to trace one
cosine-weighted ray per pixel at 960 × 540 for a 1080p render. This path
reprojects up to 64 samples from history and uses a depth- and normal-aware
filter for full-resolution output. In **Indirect Only**, leave the camera and
light still while the history accumulates. Compare the floor beneath the
matte sphere and the wall corners with the 192-ray probe setting.

## Many Lights

Choose `many_lights` from **Levels** (F6). The gallery has 96 overlapping point
lights that cast shadows and ten emissive strips. Neutral floor and wall
materials, matte and metallic blocks, a black environment, and a fixed 0 EV
exposure make the individual contributions easier to compare.

Use **Render > Passes > Point shadows > Cubemap budget** in the Debug Menu to
compare different shadow counts. The level starts with a budget of 96 cubemaps.
The editor lists the scene's rectangular Area Light
under **Lighting**. Its properties are saved with the scene, and its rendering
is pending.

Deferred Lighting supports up to 1024 point lights and 96 point shadow maps.
With at least 16 active lights, the renderer bins their influence into 32 × 32
pixel tiles on the CPU. The pixel shader reads the light data and tile masks from
structured buffers. Camera movement updates the masks while the light buffer is
reused until its data changes. Toggle **Render > Passes > Deferred lighting > Tiled point
lights** to compare the tiled path with a full scan over the same lights.

## Intel Sponza

Intel Sponza is a Showcase test level. Git LFS stores the binary geometry, textures and HDR environment.
To fetch just these assets after a checkout with LFS downloads skipped, run from the repository root:

```powershell
git lfs pull --include="samples/borealshowcase/data/scenes/intel_sponza/**"
```

To restore the original files from the published
[Intel Sponza Base Scene archive](https://www.intel.com/content/www/us/en/content-details/830833/sponza-base-scene.html),
run the installer with PowerShell 7:

```powershell
pwsh -NoProfile -File .\samples\borealshowcase\install_intel_sponza.ps1 -ArchivePath C:\Downloads\main_sponza.zip
```

The script installs the original glTF, referenced geometry and textures, the HDR
environment and the credits from the archive. The extracted files occupy about
2.04 GiB. Build Showcase in Debug or Release to stage the default level in
the runtime data directory.
The editor can open the installed level directly from the Showcase project.

The Showcase preset specifies the comparison camera and uses the HDR environment
included in the archive. It supplies the directional light used for the lighting
comparison because the glTF sun has an intensity of 0 lx. The default Deploy
package omits this optional dataset.

In the editor, **Add Model** preserves the level camera and lighting. Use
**Add Model with Camera and Light** from the Scene menu to apply the first
supported camera and directional light from the file to the current scene.
Saving the level persists those values.
