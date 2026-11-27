# 036 — Reduce build times

- Date: 2026-11-25
- Status: planned
- Related roadmap milestone: M0. Stable baseline

## Outcome and scope

Reduce developer turnaround for `engine/BorealEngine.slnx` using the existing
MSBuild projects. Optimize the bottleneck identified in the baseline.

## Plan

1. Measure Debug and Release x64 using the same toolset, machine and MSBuild
   parallelism settings. Run a clean build, a no-change build and an incremental
   build after touching a representative first-party `.cpp` file. Repeat each
   scenario at least three times and report median wall-clock times. Record
   commands and an MSBuild binary log for each scenario.
2. Inspect the build timeline for slow compilation, linking, project
   serialization or targets that rerun unnecessarily. Choose a focused change:
   for example, improve dependency boundaries, use a precompiled header for
   stable includes, or correct target inputs and outputs.
3. Repeat the baseline runs under the same conditions. Check that edits to
   affected sources and shared headers still rebuild all dependent outputs.

## Acceptance criteria

- Record before and after medians and percentage changes for each configuration
  and scenario, with the measured bottleneck and the change that addresses it.
- The targeted scenario improves beyond normal run-to-run variation. Any
  regression in the other scenarios is measured and explained.
- Clean Debug and Release x64 builds succeed. No-change builds skip unnecessary
  compilation, and incremental builds produce up-to-date outputs.
