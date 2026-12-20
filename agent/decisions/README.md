# Architectural decisions

| Decision | Status |
|---|---|
| [001 — deferred pipeline](001-deferred-pipeline.md) | Accepted by the user on 2026-11-20 |
| [002 — ImGui editor](002-imgui-editor.md) | Accepted by the user on 2026-11-20 |
| [003 — resource ownership](003-resource-ownership.md) | Accepted by the user on 2026-11-20 |

These records preserve the context at the time of each decision. For the
implementation at `1204218` and uncommitted changes, see
[rendering](../../docs/rendering.md), [the editor](../../docs/editor.md) and
[GPU lifetimes](../../docs/gpu-resources.md).

Record significant choices and their alternatives in `NNN-short-topic.md`.
Examples include pipeline design, ownership, scene format and subsystem
boundaries. Minor local edits need no separate decision.

## Template

```markdown
# NNN — Decision title

Date:
Status: proposed / accepted / superseded
Acceptance basis: user instruction or authority in a specific task
Related task:

## Context and requirements
Concrete problem, constraints and verifiable requirements.

## Alternatives
Reasonable options and implications for quality, time, memory and maintenance.

## Decision
Chosen approach and rationale. Clearly label proposals as not yet accepted.

## Consequences and verification
Tradeoffs, affected interfaces and verification approach.

## Revisit conditions
New requirements or measurements that would justify changing the choice.
```

When superseding an accepted decision, preserve history and link its replacement.
