# 062 — Output Log and shader diagnostics

Status: planned. Priority: P1. Stage: E5.

## Starting point

[Engine logging](006-engine-logging.md) already records severity, category and
source. [Shader reload](../../engine/source/render/source/interface/d3d12/d3d12pipelinestatemanager.cpp)
keeps the previous pipelines active on a failed update. Make those outcomes
visible in the editor.

## Steps

1. Feed a bounded, thread-safe Output Log from the engine logger. Keep current
   debugger and stderr output. Show severity, category, time, message and source
   location with text filtering, copy, clear and a dropped-message count.
2. Capture model import, scene loading, project validation and packaging errors.
   Link to an affected asset or build log when its path is known.
3. Group compiler and pipeline diagnostics by shader, variant and reload attempt.
   Show whether a candidate took effect, failed with a previous pipeline active
   or has no usable pipeline. Link [043](043-shader-profile-export.md) reports
   when available.

## Acceptance criteria

- Trigger an invalid asset and a shader syntax error in disposable fixtures.
  Identify both in Output Log, follow the source location and confirm the
  previous shader still renders. Fix it and verify a successful reload.
- Flood the log from workers, filter by severity, clear it and close the editor.
  Check bounded memory and responsive input. Verify existing external output
  and Deploy behavior remain intact.
