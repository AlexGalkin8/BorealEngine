# Release queue and command recording comparison

[Task 088](../../tasks/088-render-thread.md) · [Per-run timings](queues.csv) · [HDR checks](queues-hdr.csv) · [Displayed frames](release-pacing.md)

Keep inline submission, a maximum of four independent graph lists, automatic geometry splitting
and Direct for the three optional overlaps. These are the existing defaults. The opt-in switches
remain available. This decision covers the current Release x64 workload on the laptop.

## Method

The offscreen test used an i7-12700H, eight job workers, a GeForce RTX 3070 Ti Laptop GPU and
the software tracing comparison profile at 1920 × 1080. Geometry stayed native. Both tracing
signals used 960 × 540 receivers, one sample and two surface interactions with Full BRDF.
GI stayed on Direct. A private driver collected graph timings and totals from the renderer.
GPU time spans the earliest calibrated list begin through the latest end. Render time measures
the CPU call. Graph recording includes worker waits and internal submissions. Submission on a
separate worker can move CPU work outside that call. The measurements exclude presentation.

Each process warmed up for 64 frames. The test repeated the same 16 camera poses and alternated
forward and reverse treatment order. The command recording comparison used six blocks per
configuration, or 96 samples. The overlap comparison used twelve blocks, or 192 samples.
The test then reversed the order of the eight processes. Tables show the mean of the two run
medians in milliseconds. Use the per-run CSV to inspect the p95 and order effects. Depth and
GBuffer list counts refer to lists in each pass. Thread counts use distinct recording labels
across the graph, including the render thread.

## Command recording

| Recording policy, inline submission | Sponza CPU record | Sponza GPU | many_lights CPU record | many_lights GPU |
|---|---:|---:|---:|---:|
| Serial graph and geometry | 1.776 | 24.461 | 2.258 | 8.097 |
| Up to two graph lists, automatic geometry | 1.831 | 24.445 | 2.173 | 8.101 |
| Up to four graph lists, automatic geometry | 1.770 | 24.410 | 1.963 | 8.116 |
| Up to four, force two lists per geometry pass | 1.994 | 24.487 | 2.365 | 8.131 |
| Up to four, force four lists per geometry pass | 2.038 | 24.447 | 2.712 | 8.153 |

In Sponza the default recorded on one thread for the median frame. In many_lights four
recording labels were active and the median record interval fell by 0.295 ms versus serial.
Both scenes chose one list for each geometry pass. Splitting these small batches by force
added work. Eight workers were available to the job system. The scheduler did not always need all eight.

## Submission and compute queues

| Scene | Submission | CPU render | CPU record | GPU span |
|---|---|---:|---:|---:|
| Sponza courtyard | Inline | 2.229 | 1.770 | 24.410 |
| Sponza courtyard | Worker | 2.061 | 1.757 | 24.535 |
| many_lights | Inline | 2.333 | 1.963 | 8.116 |
| many_lights | Worker | 2.835 | 2.511 | 8.130 |

The submission worker lowered the measured Sponza render call by 0.168 ms. It increased
the call by 0.502 ms in many_lights. The GPU measurements provide no consistent evidence
of a speedup. The comparison uses separate processes for submission policies.

The overlap test explicitly selected hierarchical SSR on Sponza to build the SSR depth pyramid.
The other scene used linear SSR and activated point light sorting and culling. Here each row
compares Direct with Compute in the same process, holding the submission policy fixed.

| Work | Submission | Direct GPU | Overlap GPU | Compute lists, summed | Change in CPU record |
|---|---|---:|---:|---:|---:|
| SSR pyramid | Inline | 24.568 | 24.475 | 0.166 | +0.588 |
| SSR pyramid | Worker | 24.584 | 24.521 | 0.167 | +0.329 |
| Point lights | Inline | 8.135 | 8.141 | 0.036 | +0.438 |
| Point lights | Worker | 8.171 | 8.163 | 0.037 | +0.288 |

Calibrated list timestamps confirm concurrency. On tick 88 of the first inline runs the
0.169 ms pyramid fell within DirectionalShadow, and the 0.014 ms sort and 0.022 ms cull
fell within PointShadow. Concurrency alone saved at most 0.102 ms across the eight paired
median comparisons. CPU and GPU deltas are separate and must not be added together.

## Image checks

Separate fence-synchronized runs read linear HDR before tone mapping after a 64-frame warm-up.
The samples cover 96 motion frames and 32 settled frames. Each saved value is the average linear
Rec.709 luminance of a 4 × 4 pixel block stored as FP16. MAE is the mean absolute block difference
divided by the mean luminance of the inline Direct control. All samples were finite.

| Change from inline Direct | Sponza courtyard MAE | many_lights MAE |
|---|---:|---:|
| Repeat control | 0.02375% | 0.00181% |
| Serial recording | 0.02036% | 0.00179% |
| Compute overlap | 0.02186% | 0.00288% |
| Submission worker | 0.02202% | 0.00219% |
| Both | 0.02143% | 0.00239% |

Mean bias stayed below 0.0014% in magnitude. The repetitions also vary at the block level.
These results cover the two recorded routes. They cannot establish bitwise correctness of
all resource transitions or rule out a single-pixel defect. The CSV names the overlap switch
`allow` and the combined configuration `allowworker`.
