# BorealEngine weekly devlog · December 12–18, 2026

Prepared December 19 for @alexandgalkin. Ready for review. Unpublished.

## Post for X

```text
This week in BorealEngine, I batched Sponza's 1,203 shadow draws into 6 ExecuteIndirect calls. Same depth, bit for bit!

Software RT now handles GI and fills in SSR misses. I added XeGTAO, point light PCSS, Hi-Z, LODs, BC textures and a pass map.

#gamedev #graphicsprogramming
```

## What changed this week

### From 1,203 submissions to six

The best part of this week's shadow work was seeing two identical depth buffers. Sponza has 401 static meshes in the shadow test. Drawing them separately across three cascades took 1,203 submissions. Grouping compatible draws let me submit the same work in six `ExecuteIndirect` calls. I read back the full depth atlas and every bit matched.

I also batched the opaque depth prepass and G-buffer. In Sponza the G-buffer went from 401 indirect calls to 105. At 1280×720, all seven render targets matched in both depth modes. These numbers count CPU submissions. The GPU still has geometry to process inside each batch.

![Sponza draw submission counts before and after batching](media/2026-12-19/02-draw-submissions.png)

### Which geometry is worth drawing?

The GPU now culls shadow casters per cascade. I also added mesh LODs for depth, G-buffer and directional shadows. The two camera passes share a screen-space error criterion, while the shadow pass can use the size of a shadow texel. Static geometry now lives in GPU-local buffers.

In a separate 1080p Sponza test, a Hi-Z pass reduced the visible instance count from 252 to 220, but median GPU time for geometry rose from 0.851 to 0.975 ms. The extra culling work cost more than it saved at that viewpoint. A scene with more occlusion would make a useful follow-up test.

### Following light through the scene

Software rays now trace indirect diffuse light, test sky visibility and fill in missing screen-space reflections. The paths share scene geometry through Radeon Rays. At a partial reflection hit, I use the screen-space confidence to blend the two sources before NRD REBLUR filters the result. I also tested hierarchical screen tracing, alternative BVH layouts, ray sorting, adaptive ray budgets and reuse of lighting at ray hits.

The last two images use one camera. Look at the red and green bounce on the matte sphere. The metal sphere is black in the diffuse-only view because its reflection belongs to the specular pass.

| Indirect diffuse only | Final frame |
| --- | --- |
| ![Diffuse color bleeding on the matte sphere](media/2026-12-19/03-cornell-indirect.png) | ![Full Cornell Box with a polished sphere reflecting both walls](media/2026-12-19/04-cornell-final.png) |

I added XeGTAO with optional NRD RELAX filtering, exposed directional shadow filters, and added PCSS for point lights with a nonzero source radius. The sun disk now follows the directional light. I also worked on keeping diffuse skylight and GI stable as the camera moves.

### Tools, textures and builds

Pass Map lets me inspect render passes and their resources. CPU Map lets me pin a frame and compare worker activity. New ray counters help me check how many rays actually reach the traversal stage.

Deploy now cooks block-compressed texture mip chains during packaging. A test run loaded 72 packaged textures in Sponza with an empty local cache. I also moved LOD preparation ahead of GPU uploads, reused texture upload pages and fixed an ordering issue between GPU culling and indirect draws.

Showcase now includes Intel Sponza through Git LFS and starts with hybrid reflections enabled. I updated settings staging, startup argument diagnostics and Brixelizer setup, simplified the deferred pipeline, and moved frame capture and RmlUi into their own modules.

## Attachments in order

1. [Walk through Intel Sponza](media/2026-12-19/01-sponza-walk.mp4) · 9 s, 960×540. The opening frame shows both the bright courtyard and shaded arches.
2. [Draw submissions](media/2026-12-19/02-draw-submissions.png) · 1600×900. A chart of the two batching tests.
3. [Cornell Box · indirect diffuse only](media/2026-12-19/03-cornell-indirect.png) · 1920×1080.
4. [Cornell Box · final frame](media/2026-12-19/04-cornell-final.png) · 1920×1080.

### Alt text and scene credits

1. Nine seconds in Intel Sponza. The camera moves from a shaded arcade into the sunlit courtyard, circles the stone pillars and stops beneath the arches. Intel Sponza, Frank Meinl and Anton Kaplanyan, Intel Sample Library (2022), CC BY 4.0. Rendered in BorealEngine. https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-processing-research/samples.html • https://creativecommons.org/licenses/by/4.0/
2. CPU draw submissions in Intel Sponza before and after batching. The cascaded shadow atlas went from 1,203 submissions to 6. G-buffer ExecuteIndirect calls went from 401 to 105. The atlas depth and all seven G-buffer targets matched bit for bit. Intel Sponza, Frank Meinl and Anton Kaplanyan, Intel Sample Library (2022), CC BY 4.0. Rendered in BorealEngine. https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-processing-research/samples.html • https://creativecommons.org/licenses/by/4.0/
3. Indirect diffuse lighting in the Cornell Box. Red and green light from the walls spills onto the ceiling, floor and matte sphere. The metal sphere appears black because this view omits specular reflections.
4. Full render from the same camera. The ceiling light illuminates the matte sphere and the polished sphere reflects the red and green walls. Compare it with the previous image to see which parts of the scene receive bounced diffuse light.

The chart carries a short Sponza credit. Keep the source and license in the chart description when posting with the video. The [original scene credits](../../samples/borealshowcase/data/scenes/intel_sponza/credits_license.txt) include the citation. The Cornell Box uses original Showcase meshes.

### Alternatives

- [Sponza atrium](media/2026-12-19/extras/sponza-atrium.png) · A 1080p still looking up through the stone arches, for a four-image version. Use the same scene credit.
- [Reflection detail](media/2026-12-19/extras/reflection-detail.png) · Three native crops of the same sphere. From left to right, software specular, earlier hybrid, shared REBLUR.
- [Specular denoising](media/2026-12-19/extras/specular-denoising.mp4) · 2.8 s. Compare the floor on the left with the REBLUR result on the right. Use the same Sponza credit.

## Sources and checks

This entry covers 41 local commits in `6c180a1..1204218` from December 12 through 18, Moscow time. It excludes later work in progress. Publication URL pending.

| Area | Commits and evidence |
| --- | --- |
| Depth, G-buffer, shadow batching, culling | `07b489d`, `ed01c9c`, `80788bd`, `d3cb4aa`, `0033453` · [G-buffer readbacks](../tasks/011-gbuffer-pass.md), [shadow atlas tests](../tasks/041-shadow-draw-batching.md), [Hi-Z timings](../tasks/046-hiz-occlusion-culling.md) |
| Geometry, asset uploads, textures and packaging | `f90fa21`, `43d29e6`, `7ce4165`, `4079594`, `26b3aa4`, `582f575`, `8e92d2b` · [Deploy tests](../tasks/037-deploy-build.md) |
| Software tracing, sky and denoising | `ed4e7ed`, `19d7141`, `4991af4`, `368637b`, `197fff8`, `1c7e5a2`, `13a8a56`, `55005dd`, `0033453`, `529c89b` · [GI experiments](../tasks/040-cornell-gi-comparison.md), [reflection tests](../tasks/047-hybrid-reflections.md) |
| Shadow controls and ambient occlusion | `1c803fb`, `8f4644a`, `c254b98`, `b1f1121`, `5526b77` · [XeGTAO tests](../tasks/019-ssao-stability-and-filtering.md) |
| Profiling and renderer maintenance | `3568fd1`, `9b4dbc9`, `989ec83`, `d70736b`, `680e678`, `1bbcd8a`, `7b5506f`, `2062a94` |
| Showcase and startup | `17a213a`, `34955d3`, `762595d`, `c3429fe` |

The remaining planning commits record experiments and possible future work. DirectSR validation and proposed GI algorithms are outside the release claims.

- The chart uses the Sponza rows in tasks 041 and 011 at `1204218`. The Hi-Z test ran separately on an RTX 3070 Ti Laptop GPU with 16 warm-up frames and 20 measured frames per mode.
- Existing engine captures were visually checked. Both silent clips use 30 fps playback. The walk consists of 270 captured frames. Playback speed gives no measure of renderer throughput.
- The two Cornell PNGs come from the same fixed-camera software GI run with one diffuse ray per pixel, one bounce, hybrid specular and REBLUR. The log ends with `PASS hybrid checks`. The black sphere in the indirect view is expected.
- These are development captures from December 16–17. No build, rendering run or benchmark was repeated for this entry. The chart is the only newly drawn figure.

Local media sources under `engine/build/checks/` follow the attachment order.

- `01-sponza-walk.mp4` from `sponza-arch-sky-filter/intel-sponza-arch-walk.mp4`
- `03-cornell-indirect.png` from `hybrid-diffuse/cornell_box_spheres/software-indirect.png`
- `04-cornell-final.png` from `hybrid-diffuse/cornell_box_spheres/software-final.png`
- `extras/sponza-atrium.png` from `sponza-aligned-final/hdri.png`
- `extras/reflection-detail.png` from `hybrid-filtered/cornell_box_spheres/reflection-detail.png`
- `extras/specular-denoising.mp4` from `software-specular-motion/sponza/software-specular-motion.mp4`
