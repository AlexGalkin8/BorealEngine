# 032. Add auto exposure and eye adaptation

Status: In progress. GPU metering supplies a target EV to tone mapping.
Manual exposure remains the default. Auto exposure uses the 10th through
90th percentiles and applies the target immediately. Temporal adaptation,
configurable metering and diagnostics are pending.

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

## Acceptance criteria

- Use a fixed camera path from a dark interior to a sunlit street and back.
  The initial brightness overshoot resolves smoothly in both directions.
- Compare adaptation at different frame rates and verify the EV limits.
- A bright point source, Bloom and Lens Flare do not drive unintended exposure
  changes. Manual exposure remains stable across camera motion.
- Verify scene changes, camera cuts and resize. Record GPU time at 1920 × 1080.
