# 002 — Minimal Dear ImGui level editor

Date: 2026-11-20. Status: accepted.
Basis: the user selected a minimal custom ImGui editor.
Related milestone: M5 in [Roadmap](../Roadmap.md).

## Context and choice

The baseline must support level creation and adding objects. Options discussed
were a custom editor, Blender and JSON editing. A custom Dear ImGui editor was
selected; external tools may remain sources of models.

## Scope and consequences

Proposed initial scope: viewport, object list, add/remove models, transform inspector,
and level save/load. This breakdown is an agent proposal; expand it in separate tasks.
UI/input/render integration, object identity and serialization are needed.
This decision left editor code placement, level format, gizmos and layout open.
Editor dependencies should have a clear boundary with runtime code.

## Startup project browser

The editor starts with a project browser. It lists sample projects and recently
opened projects, and offers to open an existing project or create a new one.
Samples live outside the engine and are opened in the editor as projects.

Use the editor's empty scene as the starting point for new projects. The project
descriptor should identify the data directory and startup scene. Keep recent
projects in per-user editor state and add entries after a project opens successfully.

## Verification and revisit conditions

Create a level, add and modify objects, save, restart the application and restore
the result. Verify input and viewport resize. Revisit if the user changes the
level-authoring approach or tooling requirements expand substantially.

## Implementation follow-up

The [editor guide](../../docs/editor.md) describes the workspace available at
`1204218`. The [project descriptor](../../docs/scenes.md#find-the-settings-and-data)
points to the settings file, which selects the data root and startup level.
