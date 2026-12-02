# 038 — RmlUi Designer in Boreal Editor

Status: Planned.
Dependency: The Showcase RmlUi integration in [035](035-rmlui-hud.md).

## Outcome

Author project-owned RML documents and RCSS styles in Boreal Editor. Render the
preview through the existing RmlUi backend. Use the Showcase level menu and
loading overlay as the first editable document.

## Plan

1. Add a UI Designer tab that opens a project RML document and renders it in an
   isolated preview. Provide resolution controls and preview states for Levels,
   Loading and Load Failed. Use fixture data to preview the loading animation
   without requesting a scene change. Refresh the preview when styles change.
2. Add an element tree and a property inspector. Select the same element from
   either the tree or the preview. Start by editing a button label, then add
   dimensions, spacing and color. Save supported changes to the project's RML
   and RCSS files and preserve rules and bindings outside the edited properties.
3. Add insertion of containers, text, buttons and images. Use container layout
   so screens can adapt to different viewport sizes. Keep runtime actions such
   as level selection in Showcase. Keep the authoring tool editor-only.

## Acceptance criteria

- Preview the Showcase menu at 1920 × 1080 and at a smaller resolution. Switch
  to Loading and see the dots animate, then switch to Load Failed and see the
  failure message.
- Select a button in the preview, edit its label and spacing, and save. Reopen
  the document and run Showcase to verify that the changes persist and the
  button still triggers its original action.
- Add an image and a text element inside a container. Verify their layout
  after resize and confirm that saving preserves existing bindings and styles.

Figma can provide layout references and assets. Automated import and visual
scripting for UI actions are outside the first version.
