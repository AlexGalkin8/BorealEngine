# 035. Prototype a game HUD with RmlUi

Status: In progress. The Showcase level-transition overlay is the first RmlUi document.

## Scope

- Pin a release and record its license and required build dependencies before
  integrating it into the Visual Studio solution.
- Implement the RmlUi render interface through the render device. Cover indexed
  geometry, texture creation and release, scissor clipping and alpha blending
  for the prototype. Use the resource manager and respect GPU completion before
  reclaiming resources.
- Render the HUD after postprocessing and before debug ImGui. Use the existing
  input and window-size contracts where the HUD needs them.
- Start with the Showcase level-transition overlay. Show the destination while
  the transition is pending, hide the indicator on success, and report failure.
- Follow up with a crosshair, health bar, and numeric counter. Use Figma for
  layout reference and exported assets, and bind dynamic values to a C++ data model.
- Defer an automatic Figma exporter, world-space UI, menus and localization
  until the prototype has been evaluated.

## Acceptance criteria

- The HUD appears above the scene, and postprocess effects affect only the
  scene beneath it. The crosshair stays centered and edge-anchored elements
  remain aligned at 1920 × 1080 and after resize.
- Health and the counter update from C++ without reloading the RML document.
  Verify text legibility, alpha blending and scissor clipping.
- Reload the document and close the sample with D3D12 validation enabled.
  Verify resource lifetimes and record CPU update and GPU draw cost.
