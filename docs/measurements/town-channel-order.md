# PS5 Pro gameplay measurements

Intervals use the preceding present as their anchor. A selected subset keeps each original interval. A dash indicates missing evidence. A partial set of displayed intervals has no whole-route display rate.

A missed deadline means the display held a frame longer than the stable guest interval allowed. A change in guest mode is excluded from that count. Reported drops are the emulator’s separate counter. The held refresh count measures extra display time. It cannot identify different presents with identical pixels.

Times use milliseconds unless marked otherwise. P95, P99 and P99.9 are nearest ranks from per-frame data. The CPU path is elapsed time from the earlier of guest exit and the first submission to host queue submission return. JIT, scheduler, compiler and memory totals can include concurrent threads. The GPU timestamps bracket the primary command buffer. Preceding uploads are outside that interval. Memory gauges are sampled. Diagnostics and burst captures follow the timed route.

## Workload C · Town direct load

Build `6c45e66cbd8a63a73001f1dfe73d85bf176e104022e4d02bc1c58b4109cbeb0e`

Input `movement and camera arcs with one 33 ms input gap`

### Entire range

Presents 2282–10218 cover 7937 intervals. Guest requests per second averaged 49.351, queue returns 49.350 and observed displays 49.352.

Guest modes 7937 × 60Hz/1. Observed refresh intervals by length in vblanks were 6251 × 1, 1686 × 2.

Reported drops 3772. Missed deadlines 1686 across 7937 comparable intervals. Extra held refreshes 1686.

Renderer CPU masks 7937 × 0xa00.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 7937 | 16.592 | 20.262 | 16.691 | 33.376 | 33.396 | 40.851 | 40.924 | 6676 |
| Guest requests | 7937 | 15.466 | 20.263 | 20.043 | 23.087 | 25.956 | 33.733 | 35.244 | 3070 |
| Queue returns | 7937 | 8.326 | 20.263 | 18.200 | 29.086 | 29.983 | 33.414 | 43.658 | 8827 |
| Request to display | 7937 | 24.298 | 35.052 | 35.107 | 42.797 | 44.711 | 51.873 | 54.144 | 6660 |
| Draws | 7937 | 3825 | 4393.643 | 4352 | 4845 | 4913 | 4939 | 4973 | 2295 |
| Passes | 7937 | 101 | 133.409 | 130 | 168 | 178 | 184 | 189 | 6329 |
| Macros | 7937 | 55902 | 63449.519 | 63201 | 70151 | 70840 | 71579 | 71934 | 8575 |
| Compute dispatches | 7937 | 108 | 123.656 | 125 | 130 | 134 | 142 | 144 | 2313 |
| Guest wall | 7937 | 3.035 | 8.526 | 8.464 | 11.085 | 13.144 | 22.446 | 23.169 | 6215 |
| Request to vertex | 7937 | 2.470 | 5.930 | 5.880 | 7.172 | 7.872 | 8.732 | 10.160 | 4367 |
| Vertex to snapshot | 7937 | 4.184 | 5.791 | 5.716 | 6.576 | 7.379 | 14.025 | 19.592 | 5860 |
| Snapshot to guest exit | 7937 | 0.008 | 0.015 | 0.014 | 0.020 | 0.025 | 0.042 | 1.316 | 9450 |
| Producer cycle | 7937 | 14.280 | 20.263 | 20.111 | 23.463 | 26.969 | 34.395 | 35.711 | 8660 |
| Guest JIT sum | 7937 | 12.266 | 77.009 | 76.699 | 91.712 | 107.361 | 134.494 | 157.161 | 2307 |
| Guest scheduler waits | 7937 | 0.124 | 17.069 | 15.515 | 35.703 | 49.913 | 69.229 | 85.618 | 2336 |
| Stage 1 active | 7937 | 7.892 | 9.195 | 9.144 | 10.003 | 10.339 | 11.938 | 12.632 | 6655 |
| Renderer queue | 7937 | 0.008 | 0.013 | 0.012 | 0.017 | 0.022 | 0.034 | 0.040 | 5151 |
| Vertex preflight | 7937 | 0.718 | 1.172 | 1.131 | 1.429 | 2.059 | 8.446 | 12.929 | 8828 |
| Geometry plan | 7937 | 0.423 | 0.592 | 0.582 | 0.739 | 0.799 | 0.892 | 1.067 | 6655 |
| Plan during resolve | 7937 | 0.415 | 0.585 | 0.575 | 0.732 | 0.792 | 0.885 | 1.061 | 6655 |
| Geometry join | 7937 | 0.000 | 0.000 | 0.000 | 0.001 | 0.001 | 0.003 | 0.008 | 10014 |
| Geometry publication | 7937 | 0.372 | 0.605 | 0.552 | 0.878 | 0.947 | 1.103 | 14.482 | 5860 |
| Resolve | 7937 | 3.350 | 4.626 | 4.584 | 5.225 | 5.815 | 6.538 | 18.313 | 5860 |
| Vertex and resolve | 7937 | 4.194 | 5.798 | 5.723 | 6.584 | 7.384 | 14.030 | 19.597 | 5860 |
| Record | 7937 | 2.362 | 2.961 | 2.945 | 3.397 | 3.553 | 3.867 | 16.740 | 4366 |
| Worker span | 7937 | 1.912 | 2.482 | 2.466 | 2.891 | 3.019 | 3.274 | 16.278 | 4366 |
| Primary | 7937 | 1.912 | 2.482 | 2.466 | 2.891 | 3.019 | 3.274 | 16.278 | 4366 |
| GPU primary | 7937 | 10.329 | 11.232 | 11.231 | 11.773 | 11.964 | 12.180 | 12.313 | 2921 |
| Next parse overlap | 7937 | 0.000 | 0.065 | 0.000 | 0.424 | 1.324 | 1.768 | 9.799 | 4366 |
| CPU path | 7937 | 17.196 | 23.249 | 23.084 | 26.460 | 30.223 | 37.559 | 38.858 | 8660 |
| CPU exposed | 7937 | 14.718 | 20.263 | 20.108 | 23.183 | 26.829 | 34.394 | 35.589 | 8660 |
| First queued relative to window | 7937 | 0.053 | 3.168 | 3.169 | 5.452 | 7.226 | 16.919 | 17.611 | 9451 |
| First queued relative to prior recording end | 7937 | -14.393 | 0.203 | 0.269 | 2.149 | 4.173 | 13.769 | 14.951 | 9451 |
| Queued wait within prior recording window | 7937 | 0.000 | 0.005 | 0.000 | 0.012 | 0.015 | 0.041 | 0.062 | 8829 |
| Request to parse completion | 7937 | 2.453 | 5.913 | 5.863 | 7.155 | 7.852 | 8.671 | 9.199 | 6671 |
| Guest exit to first submission | 7937 | 0.126 | 3.191 | 3.194 | 5.473 | 7.253 | 16.840 | 17.385 | 3070 |
| Guest exit to busiest submission | 7937 | 1.805 | 7.085 | 7.086 | 9.825 | 11.887 | 21.325 | 21.985 | 6215 |
| Busiest submission enqueue | 7937 | 0.281 | 0.490 | 0.487 | 0.591 | 0.637 | 0.707 | 0.756 | 2581 |
| Busiest submission queue wait | 7937 | 0.007 | 2.154 | 2.147 | 3.606 | 3.951 | 5.131 | 5.558 | 3671 |
| Busiest submission parse | 7937 | 2.222 | 3.009 | 2.994 | 3.427 | 3.550 | 4.172 | 4.326 | 6703 |
| Busiest submission words | 7937 | 95110 | 131071.193 | 131003 | 141277 | 147452 | 149774 | 153689 | 9921 |
| External fence bypasses | 7937 | 0 | 0.000 | 0 | 0 | 0 | 0 | 0 | 10218 |
| GPU watchdog bypasses | 7937 | 0 | 0.000 | 0 | 0 | 0 | 0 | 0 | 10218 |
| GPU frame boundary bypasses | 7937 | 0 | 0.000 | 0 | 0 | 0 | 0 | 0 | 10218 |
| Cold pipeline path | 7937 | 0.070 | 0.140 | 0.125 | 0.166 | 0.186 | 4.879 | 11.007 | 5329 |
| Constant join | 7937 | 0.001 | 0.510 | 0.511 | 0.619 | 0.668 | 0.757 | 1.233 | 6254 |
| Compute resolve | 7937 | 0.488 | 0.713 | 0.716 | 0.809 | 0.899 | 1.974 | 5.289 | 4125 |
| Geometry and bindings | 7937 | 1.341 | 1.931 | 1.865 | 2.380 | 2.519 | 2.801 | 15.607 | 5860 |
| Serial bindings | 7937 | 0.012 | 0.055 | 0.036 | 0.062 | 0.857 | 1.075 | 4.712 | 2315 |
| Storage relocations | 7937 | 0 | 0.020 | 0 | 0 | 1 | 1 | 4 | 5546 |
| Storage relocation | 7937 | 0.000 | 0.008 | 0.000 | 0.000 | 0.435 | 0.494 | 0.565 | 5546 |
| Snapshot commit | 7937 | 0.065 | 0.490 | 0.496 | 0.622 | 0.671 | 0.760 | 4.119 | 4367 |
| Shader compilation | 7937 | 0.000 | 0.017 | 0.000 | 0.000 | 0.000 | 7.915 | 18.736 | 5329 |
| Swap reads | 7937 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 10218 |
| Swap writes | 7937 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 10218 |
| Guest faults | 7937 | 0.000 | 0.102 | 0.000 | 0.262 | 2.514 | 9.222 | 19.124 | 3220 |
| Lazy storage reads | 7937 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 10218 |
| Residency locks | 7937 | 0.000 | 0.063 | 0.000 | 0.005 | 2.085 | 5.351 | 11.592 | 3104 |
| IO pinning | 7937 | 0.000 | 0.000 | 0.000 | 0.000 | 0.004 | 0.080 | 0.110 | 5487 |
| Free DM in MiB | 7937 | 440.188 | 1032.089 | 1077.688 | 1111.312 | 1115.312 | 1115.609 | 1115.609 | 3941 |
| Largest free DM in MiB | 7937 | 398.000 | 400.488 | 398.000 | 398.000 | 468.000 | 604.000 | 612.000 | 2284 |
| Core 0 JIT | 7937 | 2.151 | 13.434 | 13.331 | 17.254 | 20.085 | 24.107 | 28.331 | 6687 |
| Core 0 wait | 7937 | 0.000 | 0.790 | 0.486 | 2.257 | 3.257 | 4.442 | 6.725 | 6665 |
| Core 1 JIT | 7937 | 1.501 | 14.844 | 14.829 | 18.909 | 21.536 | 26.456 | 30.113 | 2307 |
| Core 1 wait | 7937 | 0.000 | 12.999 | 11.491 | 30.877 | 44.772 | 60.153 | 76.047 | 2931 |
| Core 2 JIT | 7937 | 1.821 | 12.373 | 12.374 | 15.038 | 17.213 | 22.444 | 25.534 | 2307 |
| Core 2 wait | 7937 | 0.000 | 0.885 | 0.685 | 2.181 | 3.938 | 12.875 | 21.975 | 6955 |
| Core 3 JIT | 7937 | 2.072 | 12.289 | 12.189 | 15.961 | 18.609 | 22.058 | 23.709 | 2302 |
| Core 3 wait | 7937 | 0.000 | 0.737 | 0.527 | 2.016 | 3.229 | 5.960 | 7.163 | 2338 |
| Core 4 JIT | 7937 | 1.556 | 12.030 | 11.945 | 15.378 | 17.789 | 22.910 | 29.521 | 2340 |
| Core 4 wait | 7937 | 0.000 | 0.719 | 0.469 | 1.894 | 3.731 | 17.259 | 33.025 | 2282 |
| Core 5 JIT | 7937 | 1.615 | 12.038 | 11.962 | 15.271 | 18.158 | 22.664 | 30.264 | 2307 |
| Core 5 wait | 7937 | 0.000 | 0.940 | 0.663 | 2.404 | 3.915 | 16.491 | 29.012 | 2309 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 96 | 0.597 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 137.00 ms.

