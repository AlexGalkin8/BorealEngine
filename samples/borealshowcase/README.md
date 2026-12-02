# Boreal Showcase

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
