# Rendering progress since the introduction

- Status: draft; not approved or published.
- Account: @alexandgalkin.
- Format: proposed four-post thread.
- Publication URL: none.

## Evidence

Inspected commit history through 3773e8a and current rendering sources on 2026-11-25. The working tree includes ongoing SSAO/filtering, shadow and UI changes. No fresh build, runtime verification or performance measurement was performed for this draft.

Relevant commits: 1e64cbe (depth prepass), 73f912a (G-buffer and normal maps), 5c603b5 (deferred lighting and postprocess), 4c071b1 (point lights), 03b73a1 (Cook-Torrance), ff6ec97 (metallic-roughness textures), a6e464d (HDR sky), 5aa0405 and 9049043 (diffuse/specular IBL), 05a12a8 (SSAO), a589aca (directional shadows), 4202377 (profiling), ce6ee7b (street scene), and 09958ec (village materials and lighting).

Checked deferredrenderer.cpp, deferred_lighting.hlsl, pbr_lighting.hlsli, postprocesspass.cpp and debugmenu.cpp. Bloom, TAA, motion blur and other scaffold effects are not claimed as completed. Task 019 still tracks SSAO stability and filtering.

## Media

Visually inspected existing captures:
- engine/build/checks/village-directional-sky.png
- engine/build/checks/material-studio-v2.png
- engine/build/checks/directional-shadows.png

Exact capture revisions are not established. These files are ignored build artifacts, not durable published assets.

Proposed recordings: a slow street flythrough; material spheres from changing view angles; debug views and light controls. New recordings have not been supplied yet.

Confirm the imported street asset's author and attribution before publication. Do not imply the engine author created the artwork.

## Draft thread

### 1

BorealEngine has moved on from wireframes!

Since the first post, I’ve added a deferred rendering pipeline, PBR materials, image-based lighting, shadows, and SSAO. Here’s where the renderer is now.

Still early days. Still plenty of bugs.

#gamedev #graphicsprogramming

### 2

The frame now goes through a depth prepass, G-buffer, HDR deferred lighting, and tone mapping.

Materials use Cook-Torrance shading with glTF base color, normal, and metallic-roughness textures, plus diffuse and specular IBL.

Yes, the shiny spheres were inevitable.

### 3

Directional and point lights are in, along with directional shadows and SSAO.

I’ve also loaded a larger street scene to test the renderer beyond material spheres. It’s very good at finding problems the spheres politely kept to themselves.

### 4

Behind the scenes: an ImGui debug UI for lighting controls and buffer views, CPU/GPU profiling, and RenderDoc capture support.

Next up: more work on SSAO stability and filtering.

Code: https://github.com/AlexGalkin8/BorealEngine

## Next step

Review wording, collect recordings, confirm final media and scene attribution, then obtain approval before publication.
