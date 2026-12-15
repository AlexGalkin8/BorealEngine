# 019. Improve SSAO stability and filtering

Status: Open

The current world-oriented sampling kernel reduces changes during camera roll,
but translation still changes the result where depth visibility changes. The raw
mask also shows edges from individual depth samples.

- Reproduce the artifacts with fixed camera poses and a repeatable camera pan.
  Use the material spheres and a dielectric plane with an object resting on it.
- Compare AO at reprojected points that remain visible in both frames. Track
  silhouette and viewport-edge changes separately from stable contact regions.
- Evaluate depth- and normal-aware filtering. Tune radius and bias against
  contact loss, halos and self-occlusion. Evaluate temporal accumulation only
  if spatial filtering leaves visible flicker.
- Keep background visibility at 1 and verify that only diffuse IBL is modulated.
- Capture before and after masks and final frames. Record AO GPU time at 1080p
  and document the remaining screen-space limitations.

## Compute implementation

- Select Raster SSAO or Compute SSAO in Render → Passes → Ambient Occlusion.
  The sample settings can select either backend with `"ambient_occlusion": "compute"`
  or `"ambient_occlusion": "raster"` in the renderer section.
- **Noise pattern** selects **IGN** or **2D Blue Noise** for either backend.
  Both options rotate the same kernel using a screen-space sample per pixel.
- **Sample count** selects 8, 16, 24, or 32 probes for either backend. The default is 32.
- Both modes share the 32-probe kernel in
  [ssao_sampling.hlsli](../../engine/shaders/ssao_sampling.hlsli) and the
  depth- and normal-aware filter in
  [ssao_filter.hlsli](../../engine/shaders/ssao_filter.hlsli).
- The compute pass allocates two R32_FLOAT targets through FrameTargetResize.
  The first dispatch produces raw visibility and the second filters it. Both
  use 8 × 8 groups on the direct queue. A UAV-to-SRV transition makes each
  result readable by the following pass.
- Both modes use R32_FLOAT targets and the same viewport edge fade.
  Raster writes render targets, and compute writes UAVs.

Debug x64 readback on test_pbr_material verified Raster → Compute → Raster
at 1280 × 720 and after resizing to 641 × 359. The filtered R32_FLOAT targets
matched texel for texel at the default framing and with geometry clipped by
the viewport. D3D12 GPU-based validation reported no errors.
The compute filter now caches a 12 × 12 tile of visibility, world positions,
and normal data per 8 × 8 group. After introducing the tile, the maximum
absolute raster/compute difference across the same checks was 1.1e-6.

An isolated 1920 × 1080 compute blur benchmark on the RTX 3070 Ti Laptop GPU
measured median GPU times of 0.357 ms with direct texture reads and 0.336 ms
with the shared tile. Each of three Debug x64 runs used 32 samples per variant
with GPU-based validation disabled. Broader camera-motion testing is pending.

The 1920 × 1080 fixed-camera check in `cornell_box_spheres` switched IGN → 2D Blue Noise → IGN
in one renderer. The raw and filtered SSAO views changed with the pattern and reproduced their
original output byte-for-byte after switching back, in both Raster and Compute.

The 1920 × 1080 probe-count check in the same scene exercised all four counts in Raster and
Compute, with and without the blur. Each lower count changed the output. Returning to 32
restored the starting capture byte-for-byte. Logs are under `engine/build/checks/sample-counts-runtime/`.

The 1920 × 1080 preset comparison used both backends, both noise patterns, all four sample counts,
and the spatial filter in Cornell Box Spheres and `test_pbr_material`. Compute with 32 samples and IGN
was selected. The filtered masks for both backends differed by at most five 8-bit pixels across a five-pose sequence.
In Cornell Box Spheres, the median GPU time of the 32-sample IGN pass including blur was 1.35 ms in Compute
and 1.56 ms in Raster. The 24-sample Compute pass took 1.30 ms, and its contact-mask error relative to the mean
of both 32-sample variants was higher in both scenes. The full matrix is under `engine/build/checks/screen-space-defaults/results/`.

## XeGTAO

Render → Passes → Ambient Occlusion and the Ambient Occlusion card in Pass Map both select
XeGTAO alongside the two SSAO implementations. The window shows the last frame's AO status,
offers Final, Ambient Occlusion and Diffuse IBL Only views, and separates Settings and Profile.
Use `"ambient_occlusion": "xegtao"` in renderer settings to select it at startup.
The pass uses Intel's MIT-licensed [XeGTAO shaders](https://github.com/GameTechDev/XeGTAO/tree/e7698f874e90f2516fca26c696ec3cd2c70e505a).
It prefilters depth into five mips, integrates the visible horizons using G-buffer normals, and optionally runs the edge-aware denoiser.
The four Intel quality levels are available. The default preset is High with a 0.20 m radius,
Final Power 1.60 and NVIDIA NRD RELAX. Soft is used when NRD is unavailable.
The XeGTAO Settings tab offers Off, Sharp, Medium and Soft denoising with zero to three filter passes.
Sharp preserves the one-pass filter. SSAO retains its own Blur setting.
Both raw and filtered visibility use the existing diffuse IBL and Debug View contract.

Showcase built in Debug, Release and Deploy x64. The `test_pbr_material` Deploy package
contains the XeGTAO shader, both includes and the MIT license. Their hashes match the sources.
All shader variants passed DXC with warnings treated as errors.
Fixed-camera readbacks in `cornell_box_spheres`, `test_pbr_material` and `intel_sponza` at 1920 × 1080
verified that the denoiser changes the raw mask and switching back from Compute SSAO restores
the original XeGTAO mask byte-for-byte. The Debug check exercised all four quality settings,
including 641 × 359 and a white AO fallback at 15 × 13.
D3D12 GPU-based validation recorded zero errors and warning #1044 in the Depth prepass ExecuteIndirect path.
In the Cornell Box AO view, the median GPU time over 16 frames on the RTX 3070 Ti Laptop GPU
was 0.58 ms for XeGTAO High with denoising and 1.49 ms for Compute SSAO with blur.
The corresponding GPU times in the Intel Sponza final view were 0.53 ms and 1.26 ms.
The passes use different sampling and occlusion models. These measurements compare the configured presets.
The Intel Sponza AO mask shows more occlusion at the column bases and arch joints.
The final image changes subtly with the scene's 0.20 diffuse IBL intensity.
These comparisons used a stationary camera. Captures and logs are under `engine/build/checks/xegtao/`.

The denoise level check selected all four modes through the ImGui dropdown and verified the matching
GPU dispatch counts. At 1920 × 1080 in Cornell Box, Off and Sharp matched the previous raw and filtered
masks byte-for-byte. Medium and Soft reduced visible grain around the sphere contacts.
Median XeGTAO times for Off, Sharp, Medium and Soft were 0.51, 0.58, 0.62 and 0.63 ms on the RTX 3070 Ti Laptop GPU.
The same check exercised 641 × 359, 15 × 13 and switching back to Compute SSAO.

### Advanced tuning

The XeGTAO Advanced section exposes Intel's final power, falloff range, thin-occluder compensation,
radius multiplier, sample distribution power and depth mip sampling offset. Reset Advanced restores
the preset values. The default sampling kernels stay specialized for the original sampling constants.
Changing a sampling heuristic selects the dynamic variants for depth prefilter and horizon integration.

A 42-configuration 1080p sweep per scene compared the Compute SSAO and XeGTAO presets in Cornell Box Spheres
and Intel Sponza. The sweep held the camera and exposure fixed and used FXAA. It tested the radius,
each advanced control individually, quality and filter alternatives, and candidate combinations.
The selected balance used High, Soft, a 0.20 m radius, and final power 1.60, with the remaining
heuristics at their Intel defaults. Its median GPU cost was 0.60 ms in Cornell Box and 0.59 ms in Intel
Sponza, compared with 0.58 ms and 0.54 ms for the original XeGTAO preset (RTX 3070 Ti Laptop GPU).
On the Cornell floor near the matte sphere, the surrounding mask patch went from 0.51 to 0.91
in displayed luminance (Compute SSAO was 0.90). The local high-frequency RMS fell from 0.0259
to 0.0027. The contact patch stayed darker than Compute SSAO in both scenes.
These are fixed-camera, display-encoded mask measurements. The three finalists were then checked
from a second camera position in both scenes. Intel Sponza final captures showed a small brightness
change at the configured diffuse IBL intensity of 0.20.
The captures and test logs are under `engine/build/checks/xegtao/tuning/`.

### NRD RELAX

The XeGTAO Denoise menu can select NVIDIA NRD RELAX. The raw visibility is decoded into the diffuse RGB
signal and filtered with G-buffer motion, world normals and linear view depth. The AO instance disables
the RELAX prepass, keeps its own history, and enables the temporal Hilbert sequence while active.
The AO window shows whether the last frame used RELAX or the Soft spatial fallback.
History restarts when XeGTAO settings change, the pass stops running, or the renderer invalidates motion history.

Showcase Release testing selected RELAX through the ImGui menu in Cornell Box at 1080p and captured
stationary and translating-camera AO. The static mask after a history reset matched the first RELAX
frame byte-for-byte. A separate executable directory without the NRD DLL reproduced the Soft mask
byte-for-byte. The full XeGTAO pass took a median 2.29 ms with RELAX and 0.65 ms with the Soft fallback
in this test on the RTX 3070 Ti Laptop GPU. Showcase Debug built and passed D3D12 GPU-based validation
through resize and filter changes with zero errors and the existing Depth prepass warning #1044.
Logs and captures are under `engine/build/checks/xegtao/nrd/`.
