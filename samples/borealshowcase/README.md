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

## Many Lights

Choose `many_lights` from **Levels** (F6). The gallery has 96 overlapping point
lights, twelve point shadow casters and ten emissive strips. Neutral floor and wall
materials, matte and metallic blocks, a black environment, and a fixed 0 EV
exposure make the individual contributions easier to compare.

Use **Render > Passes > Point shadows > Cubemap budget** in the Debug Menu to
compare different shadow counts. The level starts at 12 and the engine supports
up to 16. The editor lists the scene's rectangular Area Light
under **Lighting**. Its properties are saved with the scene, and its rendering
is pending.

Deferred Lighting supports up to 1024 point lights and 16 point shadow maps.
With at least 16 active lights, the renderer bins their influence into 32 × 32
pixel tiles on the CPU. The pixel shader reads the light data and tile masks from
structured buffers. Camera movement updates the masks while the light buffer is
reused until its data changes. Toggle **Render > Passes > Deferred lighting > Tiled point
lights** to compare the tiled path with a full scan over the same lights.

## Intel Sponza

Intel Sponza is an optional test level. Download the
[Intel Sponza Base Scene](https://www.intel.com/content/www/us/en/content-details/830833/sponza-base-scene.html)
archive, then run from the repository root with PowerShell 7:

```powershell
pwsh -NoProfile -File .\samples\borealshowcase\install_intel_sponza.ps1 -ArchivePath C:\Downloads\main_sponza.zip
```

The script installs the original glTF, referenced geometry and textures, the HDR
environment and the credits from the archive. The extracted data is local and
occupies about 2.04 GiB. Build Showcase in Debug or Release to stage the level in
the runtime data directory, then choose `intel_sponza` from **Levels** (F6).
The editor can open the installed level directly from the Showcase project.

The scene uses the first glTF camera and the HDR environment included in the
archive. The Showcase preset supplies the directional light used for the lighting
comparison because the glTF sun has an intensity of 0 lx. The default Deploy
package omits this optional dataset.

In the editor, **Add Model** preserves the level camera and lighting. Use
**Add Model with Camera and Light** from the Scene menu to apply the first
supported camera and directional light from the file to the current scene.
Saving the level persists those values.
