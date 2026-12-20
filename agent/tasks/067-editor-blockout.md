# 067 — Blockout geometry and surface placement

Status: planned. Priority: P1. Stage: E7.

## Starting point

[Place Objects](039-level-population-tools.md) previews an imported model and places
it on terrain. The [scene BVH](../../engine/source/scene/source/scenebvh.cpp)
already exposes `Scene::raycastClosest` for visible opaque meshes. It returns a ray
parameter, mesh slot and triangle index. The editor can derive a world hit and normal.

## Steps

1. Offer Cube, Plane and Quad in an empty level, then Sphere, Cylinder, Cone and
   Capsule. Expose dimensions in metres, segment counts where applicable and
   [material assignment](059-editor-materials.md). Store enough data to recreate
   each shape in the editor, Play and Deploy.
2. Cast one viewport ray against eligible meshes and terrain. Compare distances
   in world space and use the nearest hit. Offer a virtual ground plane for
   empty scenes. Exclude previews and the object being placed from the query.
3. Add Snap to Surface, Drop to Floor, optional normal alignment, and random
   rotation and scale ranges. Keep the authored pivot and upright orientation
   as defaults. Show the final transform in the preview and retain it for Redo.
4. Reuse the hit query for a two-point distance tool in metres. Keep rulers
   out of saved level geometry and runtime draws.

## Acceptance criteria

- Build a room without imported assets. Measure a known wall length, change a
  primitive's dimensions and verify materials, winding and shadows after reload.
- Place a prop on a table above terrain, align a quad to a wall and drop a box
  to the floor. Check a miss, cancellation, resize and one undo per placement.
- On Intel Sponza, measure first-hit and post-edit BVH build costs separately
  from hovering with unchanged geometry. Check that preview movement alone
  leaves the cached BVH intact.
