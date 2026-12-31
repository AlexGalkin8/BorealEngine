# Fullscreen frame pacing follow-up

**Checked on three scenes with scripted motion.** The
[latest test](release-pacing.md#30-fps-limiter) recorded 6,720 capped intervals with no drops.
The largest was 40.15 ms. The two worst Sponza cases involved late CPU waits. The longest
many_lights display interval followed an on-time Present. The [ordinary Release run with keyboard input](release-pacing.md#fullscreen-with-keyboard-input)
recorded 3,806 intervals after loading Sponza and switching to Village. Eight of nine
intervals rounding to 14 or more refreshes followed on-time Present calls. Six exceeded
40 ms. The longest interval was 42.05 ms. Keep the final build and target desktop on
the [release checklist](../../tasks/094-30-fps.md).

The [fullscreen baseline](fullscreen.md) records two displayed intervals of 55.61 and
50.04 ms in the capped courtyard run. Both intervals were already long at Present entry.
The uncapped results alone cannot establish that the cap delivers frames evenly.

Verify the packaged build with live input. Compare work before the wait,
requested and actual sleep, deadline error, Present entry and display changes on the same
timeline. Check consecutive short frames after a long interval and repeat at scene changes. Keep sign-off open until the display interval tail has been verified.

## Isolating rare delays

Two controls on the same laptop separate the wait, the work inside a command list and
the wall time visible to the caller. These controls do not measure displayed FPS.

1. Direct queue, no swap chain, one pre-recorded list, no scene or shaders. Submit
   208 copies of 16 MiB between two local buffers. Record a timestamp every 13
   copies, signal a fence, wait for the completion event, then read the timestamps.
   Use `FramePacer::wait()` with no display feedback before each submission. Compare
   90 seconds at 30 Hz with 90 seconds at 40 Hz. Discard the first two seconds and
   calibrate the CPU and GPU clocks at each end. Exclude command submission and the
   fence wait from the time between the first and last GPU stamp.
2. Run an independent executable with no Boreal code, Direct3D or window. Four
   ordinary threads each rearm a high-resolution waitable timer using a relative
   deadline after the previous wake. Use 2, 3.125, 7.3 and 33.3333 ms. Measure elapsed
   time between returns with QueryPerformanceCounter. Discard the first and last
   second of a 68 s interval. Count delays more than 3 ms above the requested duration.

| D3D12 frequency | Samples | GPU median | GPU max | Max time from wake to fence return | Max interval between calls leaving the limiter |
| --- | ---: | ---: | ---: | ---: | ---: |
| 30 Hz | 2,640 | 17.17 ms | 17.23 ms | 23.59 ms | 37.50 ms |
| 40 Hz | 3,520 | 17.17 ms | 17.23 ms | 24.21 ms | 30.24 ms |

In the timer-only control the four threads saw 15, 15, nine and three delays. Both
short timers woke within 0.13 ms of each other on all 15 occasions. These events
were separated by roughly 2.01–2.02 s or multiples of that interval. Peak overshoot
was 7.65 ms. The caller can therefore observe a similar periodic delay with no engine
or graphics work. These are separate runs. They cannot identify a service, driver or
the specific cause of a given Showcase event. No system setting or process priority
was changed. Retain the current timer and limit the spin to its existing 0.8 ms cap.

## Timing between rare events

Recheck the [two keyboard captures](release-pacing.md#fullscreen-with-keyboard-input)
and the [Auto capture](release-pacing.md#auto-and-the-medium-button). Count a frame
once if its call gap exceeded 35 ms or its display interval rounded to at least 14
refreshes at 360 Hz. Use PresentMon's time at the call. For each gap Δ within a run,
estimate how many 2.016 s cycles fit by rounding Δ / 2.016 to the nearest integer.
Divide Δ by that count. The earlier timer test suggested this period.

| Path | Events | Gaps between events, s | Implied period, s |
|---|---:|---|---:|
| Radeon Rays, Sponza | 4 | 4.0333, 28.1995, 10.0665 | 2.0133–2.0166 |
| Radeon Rays, Village | 5 | 12.0990, 16.1330, 4.0333, 20.1664 | 2.0165–2.0167 |
| Auto on DXR, Sponza | 6 | 20.1722, 4.0329, 10.0998, 16.1664, 6.0666 | 2.0165–2.0222 |

These observations test for a shared cadence. The intervals are correlated.
The 30 FPS sampling grid limits precision. Some events show a late Present call and
others a normal call with a longer wait until display. On the release machine correlate
a representative event with thread wakeups, graphics queue completion and display
events on one trace before changing the limiter.
