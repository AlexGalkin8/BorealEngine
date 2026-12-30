# Fullscreen frame pacing follow-up

**Deferred during project and render pass polish.** Stable delivery at native 1920 × 1080
and 30 FPS remains a [release requirement](../../tasks/094-30-fps.md).

The [fullscreen baseline](fullscreen.md) records two displayed intervals of 55.61 and
50.04 ms in the capped courtyard run. Both intervals were already long at Present entry.
The uncapped results alone cannot establish that the cap delivers frames evenly.

When work resumes, verify the release build with live input. Compare work before the wait,
requested and actual sleep, deadline error, Present entry and display changes on the same
timeline. Check consecutive short frames after a long interval and repeat on the other
release scenes. Keep sign-off open until the display interval tail has been verified.
