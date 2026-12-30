# Rendering research

Use [the starter prompt](starter-prompt.md) to set up **BorealEngine: Rendering Research**.
Each study should help Main decide what to prototype, what to measure and what might rule out the technique.

| Topic | Starting point | Status |
|---|---|---|
| [Snow](snow/research.md) | [Video and supporting references](snow/references.md) | [Integration plan and BVH tests](snow/implementation-plan.md) proposed for Main |
| [Terrain authoring](terrain-authoring/research.md) | Native generators and external editor bridges | Integration options reviewed |
| [Ground microrelief](terrain-microrelief/research.md) | [Firtoz article and WebGPU source](terrain-microrelief/references.md) | Height-aware terrain blending proposed for a first A/B |
| [Software tracing budget](software-tracing-budget/research.md) | [Sources](software-tracing-budget/references.md) and Intel Sponza A/B tests | [GPU and HDR](software-tracing-budget/traversal.md) and [fullscreen pacing](software-tracing-budget/frame-pacing.md) for [30 FPS](../tasks/094-30-fps.md), then [graphics presets](../tasks/095-graphics-presets.md) |
| [Volumetric clouds](volumetric-clouds/) | Cloud rendering and lighting | Reserved |
| [Water](water/) | Surface shading and reflections | Reserved |
| [Vegetation](vegetation/) | Wind, foliage shading and LOD | Reserved |

## Starting a study

1. Reuse the topic folder or create a lowercase folder with hyphens. Add a row above.
2. In `research.md`, state the question, date and Boreal revision. Identify any local
   changes relevant to the analysis. Start with the [snow outline](snow/research.md).
3. In `references.md`, record links, dates or revisions, timestamps and the claims
   they support. Keep relevant diagrams and permitted excerpts under `images/`.
   Link each image from the study and give its origin. Keep full videos and GPU captures outside Git.
4. End the study with a short handoff for Main. Include a recommendation, the main
   uncertainty, a small A/B test and a criterion for accepting or rejecting it.

Use the [reference guide](../RenderingReferences.md) for sources and the
[comparison procedure](../tasks/064-editor-render-comparison.md) for controlled tests.
The [technology roadmap](../TechnologyRoadmap.md) and [backlog](../tasks/Backlog.md)
track priorities separately. A research result is a proposal until Main accepts it.
