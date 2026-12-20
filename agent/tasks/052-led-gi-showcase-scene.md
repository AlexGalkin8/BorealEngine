# 052 — Add LedGiShow to BorealShowcase

Status: planned. Extends the GI comparison scenarios in
[task 040](040-cornell-gi-comparison.md).

## Scope

Import or reconstruct the LedGiShow arena from Yothuba's LED Panel GI
Unity demo using the upstream scene geometry and permitted assets.
Use it as a dynamic emissive-light and indirect-lighting benchmark in
BorealShowcase, alongside Cornell Box and Intel Sponza.

## Plan

1. Pin the upstream repository revision and inspect
   `Assets/_LedGi/Demo/Scenes/LedGiShow.unity` and the scene builder.
   Confirm the arena, stands, ring and polygonal panels against the
   reference clip. Verify redistribution rights for the geometry, textures
   and media. Credit Yothuba (GitHub: Yothuba3) as the creator of the
   original LedGiShow scene.
2. Export the geometry and material data to a supported interchange format
   and import through the existing Boreal asset pipeline. Preserve scene
   scale, transforms and emissive panel geometry. Register the scene in
   BorealShowcase and verify editor persistence and level transitions.
3. Add a fixed camera and a reproducible moving-camera path. Drive the
   panel emission with scripted color and intensity changes and add a
   repeatable moving-occluder case. Establish a constant-exposure reference
   and verify that the panel emission contributes to GI where supported.
   Record which implementations support emissive geometry as a light
   source. Reuse the same direct-light settings across the comparisons.
4. Compare the available GI modes, including Software GI and Brixelizer,
   and extend the comparison as ReSTIR GI, SHaRC and NRC become available.
   Capture indirect-only and final images. Evaluate colored light spill,
   occlusion, light leakage and response to animation. Use a converged
   path-traced reference with matching emission and exposure where possible.

## Acceptance criteria

- The arena opens in BorealShowcase and survives save/reload and a level
  transition. Asset provenance and attribution are documented.
- Display the original author's credit in the scene description in
  BorealShowcase and its third-party asset documentation, including a link
  to the upstream project, the imported revision and applicable license.
  Include the credit in future public screenshots, videos or devlog posts
  featuring this scene. Identify BorealEngine rendering and adaptation
  separately in the credit.
- The fixed camera, camera path and light animation are reproducible.
  Record scene scale, light units and any differences from upstream.
- At 1920×1080, compare median and p95 full-frame and GI GPU times,
  cache or acceleration-structure update costs, and peak VRAM on the
  same hardware. Record visual differences and response to dynamic light
  changes alongside still frames and motion captures.

Upstream: [LED Panel GI demo scenes](https://github.com/Yothuba3/unity-led-gi#demo-scenes).
