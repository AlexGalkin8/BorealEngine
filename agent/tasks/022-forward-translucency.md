# 022. Add forward translucency

Status: Open

## Outcome and scope

Render glTF BLEND materials in a forward pass after opaque lighting and sky,
before tone mapping. Start with straight alpha blending in linear HDR.
Use the lamp glass in village_street as the visual reference.

## Acceptance criteria

- Preserve the alpha mode and opacity from the base-color texture, material
  factor, and vertex color. Keep the foliage cutout behavior for the existing
  legacy materials through an explicit material override.
- Route translucent draws to the forward pass. Depth-test against opaque
  geometry with depth writes disabled and sort draws back to front per view.
- The lamp glass shows the background through its surface. Verify overlapping
  layers and occlusion by an opaque object in a small test scene.
- Verify that opaque and cutout materials retain their coverage and shadows.

Refraction, order-independent transparency, and translucent shadows are outside
the first implementation.
