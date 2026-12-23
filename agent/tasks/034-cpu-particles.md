# 034. Add CPU particles and billboard rendering

Status: Planned. Depends on [forward translucency](022-forward-translucency.md).

## First implementation

- Add a scene emitter with a bounded particle count, spawn rate, lifetime,
  initial velocity, size and color.
- Simulate particles on the CPU before rendering. Submit camera-facing
  billboards to forward translucency in linear HDR.
- Render with opaque depth testing and depth writes disabled. Sort translucent
  submissions back to front and check ordering against other translucent draws.
- Use one smoke emitter on a chimney in village_street as the reference.

## Acceptance criteria

- Verify spawning, movement and expiry at different frame rates. Stop or
  unload the emitter and confirm that particle counts and resources are freed.
- Inspect the smoke during camera motion and against buildings. Check opaque
  occlusion, overlapping particles and translucent layers.
- Record CPU simulation time and draw cost at 1920 × 1080 with a fixed count.

## Follow-up

Add depth fading for soft particles once billboard rendering is stable.
Evaluate GPU simulation and indirect draws against the CPU baseline.
After [shared wind](084-shared-wind.md), sample the local air velocity and
apply per-emitter drag during particle simulation. Test smoke, dust and leaves
with calm, directional wind and local gust conditions at different time steps.
