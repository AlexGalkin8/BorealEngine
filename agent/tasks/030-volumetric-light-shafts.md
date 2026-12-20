# 030. Add volumetric light shafts

Status: Planned. Commit `680e678` removed the fog pass scaffold. The proposal
requires a volumetric fog pass before forward translucency.

## Scope

- Add single scattering from the directional light to the frustum-aligned
  volumetric fog grid. Use directional shadow visibility in the volume.
- Integrate in-scattering and transmittance along view rays to opaque depth,
  then composite in linear HDR before forward translucency and tone mapping.
- Use scene fog density and directional-light settings. Skip directional
  in-scattering when the light is disabled.
- Establish a directional-only baseline before extending fog lighting to
  point lights or adding temporal reprojection.

## Acceptance criteria

- On village_street, building occluders form stable shafts as the camera
  moves and the sun direction changes. Test a sun direction outside the view.
- Disabling the directional light removes its shafts. Zero fog density
  preserves the input HDR image.
- Record the volumetric pass GPU time at 1920 × 1080 with the chosen grid
  resolution. Verify resource states and resizing with D3D12 validation.
