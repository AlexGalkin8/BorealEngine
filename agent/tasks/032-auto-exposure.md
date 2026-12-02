# 032. Add auto exposure and eye adaptation

Status: In progress. GPU metering and temporal adaptation are implemented.
Manual exposure remains the default. Auto exposure uses the 10th through
90th percentiles. Configurable metering and an on-screen EV readout are pending.

## Scope

- Add manual exposure in EV as a fixed reference for scene and material checks.
- Build a GPU histogram of log luminance from linear HDR after TAA and before
  motion blur, depth of field, bloom and lens flare. Derive a target EV from a
  configurable percentile range and clamp it to the configured limits.
- Adapt the current EV toward the target using frame delta time. Expose
  independent rates for increasing and decreasing exposure.
- Keep adapted exposure on the GPU for tone mapping. Initialize its history
  on scene changes and camera cuts. Handle frame-target resize without
  introducing an exposure flash.
- Provide a debug readout or view for metered luminance, target EV and current EV.

## Implementation

The resolve shader stores current EV and target EV in a pair of 1×1 GPU textures.
The current EV approaches the target exponentially using the frame delta. The
Debug Menu exposes separate rates for brightening in shade (1/s by default) and
darkening in sun (3/s by default). Changing levels, entering or leaving Play,
and disabling auto exposure invalidate history. The next valid meter initializes
the new history. A render-target resize preserves the current EV.

## Verification — 2026-12-02

- Showcase Release x64 built with zero warnings and errors. The exposure resolve
  and postprocess shaders compiled with DXC.
- A 1920×1080 Sponza route on an RTX 3070 Ti Laptop GPU moved from under an arch
  into direct sun and back. On arrival in sun, current EV was -1.43 against a
  -2.56 EV target. After 1.2 seconds in sun, it reached -2.53 EV. On return to
  shade it rose from -0.75 to +1.00 EV over 1.4 seconds, toward +1.57 EV.
- At simulated 30 and 60 Hz, the moving-route results differed by at most 0.064
  EV at common sample times. With a fixed luminance step, they agreed within
  0.000001 EV. Manual output matched at both tested frame deltas. The explicit
  history reset and preservation through resize passed GPU readback checks.
- The local evidence is in `editor/build/intel-sponza/rdc-comparison-20261202`,
  alongside `exposure-live-samples.csv` and `sponza-auto-exposure-verification.png`.
  Scene switching end to end, bright-source rejection and GPU timings remain open.

## Acceptance criteria

- Use a fixed camera path from a dark interior to a sunlit street and back.
  The initial brightness overshoot resolves smoothly in both directions.
- Compare adaptation at different frame rates and verify the EV limits.
- A bright point source, Bloom and Lens Flare do not drive unintended exposure
  changes. Manual exposure remains stable across camera motion.
- Verify scene changes, camera cuts and resize. Record GPU time at 1920 × 1080.
