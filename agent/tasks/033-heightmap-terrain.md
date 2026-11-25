# 033. Render a small heightmap terrain

Status: Planned for M7.

## First implementation

- Load a heightmap with an explicit world size and height scale. Build a
  grid mesh with normals and UVs and apply one opaque PBR material.
- Use the existing mesh submission, depth prepass, G-buffer and directional
  shadow paths. Exercise GPU resource creation and release through the existing
  resource manager.
- Add a small reference level with a measured flat area, a slope and an
  object casting a shadow onto the terrain.

## Acceptance criteria

- Verify heights, scale, orientation and normals against the reference map.
- Check material shading, opaque occlusion and directional shadows from
  multiple camera positions. Reload the scene and verify resource cleanup.
- Record triangle count and GPU pass timings at 1920 × 1080.

## Follow-up

Split the grid into chunks and measure frustum culling before adding LOD.
Plan seam handling, material layering and editor placement as separate steps.
