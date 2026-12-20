# PS5 Pro gameplay measurements

Intervals use the preceding present as their anchor. A selected subset keeps each original interval. A dash indicates missing evidence. A partial set of displayed intervals has no whole-route display rate.

A missed deadline means the display held a frame longer than the stable guest interval allowed. A change in guest mode is excluded from that count. Reported drops are the emulator’s separate counter. The held refresh count measures extra display time. It cannot identify different presents with identical pixels.

Times use milliseconds unless marked otherwise. P95, P99 and P99.9 are nearest ranks from per-frame data. The CPU path is elapsed time from the earlier of guest exit and the first submission to host queue submission return. JIT, scheduler, compiler and memory totals can include concurrent threads. The GPU timestamps bracket the primary command buffer. Preceding uploads are outside that interval. Memory gauges are sampled. Diagnostics and burst captures follow the timed route.

## Workload C · Town direct load

Build `317ce99e4e8d0861065016d8e4916cfcfaffa913eebecfbf33069399994a36b9`

Input `movement and camera arcs`

80 acknowledged legs over 160.718 s. Boundary margins were 6.98 ms before the anchor and 50.65 ms after the last complete request. Input log SHA-256 `3bd3b4ee7107c54fa78d611ec7db131a7996ba648c42ae6dc7fcffff54183eb3`.

### Entire range

Presents 2372–10267 cover 7896 intervals. Guest requests per second averaged 49.147, queue returns 49.147 and observed displays 49.146.

Guest modes 7896 × 60Hz/1. Observed refresh intervals by length in vblanks were 6199 × 1, 1679 × 2, 8 × 3, 9 × 4, 1 × 5+.

Reported drops 3724. Missed deadlines 1697 across 7896 comparable intervals. Extra held refreshes 1732.

Renderer CPU masks 7896 × 0xa00.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 7896 | 16.603 | 20.347 | 16.692 | 33.373 | 33.395 | 66.744 | 183.512 | 2641 |
| Guest requests | 7896 | 15.591 | 20.347 | 20.034 | 23.041 | 28.259 | 58.241 | 174.288 | 2642 |
| Queue returns | 7896 | 10.101 | 20.347 | 18.173 | 29.336 | 30.364 | 58.965 | 175.364 | 2641 |
| Request to display | 7896 | 25.364 | 35.978 | 35.870 | 43.774 | 45.564 | 77.758 | 191.059 | 2641 |
| Draws | 7896 | 3980 | 4381.424 | 4327.000 | 4812 | 4876 | 4900 | 4919 | 9458 |
| Passes | 7896 | 101 | 142.124 | 143.000 | 182 | 191 | 198 | 200 | 3604 |
| Macros | 7896 | 56415 | 63249.799 | 62966.000 | 69902 | 70623 | 71472 | 72281 | 7410 |
| Compute dispatches | 7896 | 107 | 125.807 | 127.000 | 133 | 135 | 137 | 137 | 9494 |
| Guest wall | 7896 | 3.010 | 7.973 | 7.988 | 10.434 | 12.038 | 22.177 | 23.780 | 7002 |
| Request to vertex | 7896 | 3.592 | 5.842 | 5.756 | 7.013 | 7.828 | 8.561 | 10.847 | 4086 |
| Vertex to snapshot | 7896 | 4.511 | 6.519 | 6.196 | 7.919 | 8.513 | 46.753 | 164.081 | 2641 |
| Snapshot to guest exit | 7896 | 0.007 | 0.013 | 0.013 | 0.018 | 0.022 | 0.031 | 0.144 | 9720 |
| Producer cycle | 7896 | 14.774 | 20.347 | 20.151 | 23.076 | 31.644 | 61.316 | 180.536 | 2641 |
| Guest JIT sum | 7896 | 10.725 | 76.159 | 76.277 | 90.938 | 100.460 | 132.860 | 154.042 | 7002 |
| Guest scheduler waits | 7896 | 0.015 | 16.668 | 15.032 | 34.594 | 50.614 | 66.793 | 79.253 | 8914 |
| Stage 1 active | 7896 | 7.938 | 9.243 | 9.216 | 10.077 | 10.389 | 10.630 | 10.868 | 9338 |
| Renderer queue | 7896 | 0.007 | 0.012 | 0.012 | 0.016 | 0.022 | 0.037 | 0.046 | 6511 |
| Vertex preflight | 7896 | 0.760 | 1.285 | 1.132 | 1.466 | 2.489 | 41.851 | 160.299 | 2641 |
| Geometry plan | 7896 | 0.412 | 0.591 | 0.579 | 0.743 | 0.806 | 0.868 | 0.958 | 3186 |
| Plan during resolve | 7896 | 0.411 | 0.585 | 0.573 | 0.737 | 0.800 | 0.859 | 0.948 | 3186 |
| Geometry join | 7896 | 0.000 | 0.000 | 0.000 | 0.001 | 0.001 | 0.003 | 0.006 | 5560 |
| Geometry publication | 7896 | 0.372 | 0.614 | 0.561 | 0.879 | 0.945 | 1.079 | 1.417 | 5685 |
| Resolve | 7896 | 3.683 | 5.240 | 5.017 | 6.657 | 7.032 | 7.450 | 10.442 | 2405 |
| Vertex and resolve | 7896 | 4.516 | 6.524 | 6.203 | 7.924 | 8.517 | 46.853 | 164.085 | 2641 |
| Record | 7896 | 2.349 | 2.912 | 2.878 | 3.343 | 3.492 | 3.703 | 15.625 | 4085 |
| Worker span | 7896 | 1.943 | 2.449 | 2.412 | 2.853 | 2.986 | 3.128 | 15.249 | 4085 |
| Primary | 7896 | 1.943 | 2.449 | 2.412 | 2.853 | 2.986 | 3.128 | 15.249 | 4085 |
| GPU primary | 7896 | 10.681 | 11.581 | 11.578 | 12.161 | 12.334 | 12.467 | 14.005 | 2866 |
| Next parse overlap | 7896 | 0.000 | 0.132 | 0.017 | 1.089 | 1.560 | 1.789 | 9.264 | 4085 |
| CPU path | 7896 | 17.776 | 23.287 | 23.042 | 26.044 | 34.624 | 63.981 | 183.110 | 2641 |
| CPU exposed | 7896 | 15.204 | 20.347 | 20.132 | 22.872 | 31.453 | 60.955 | 179.806 | 2641 |
| First queued relative to window | 7896 | -0.016 | 2.639 | 2.625 | 4.813 | 6.501 | 16.835 | 17.420 | 7002 |
| First queued relative to prior recording end | 7896 | -15.127 | -0.277 | -0.156 | 1.570 | 3.162 | 13.779 | 14.302 | 6546 |
| Queued wait within prior recording window | 7896 | 0.000 | 0.006 | 0.008 | 0.013 | 0.017 | 0.045 | 0.097 | 4552 |
| Request to parse completion | 7896 | 3.579 | 5.825 | 5.741 | 6.993 | 7.799 | 8.431 | 8.937 | 7890 |
| Guest exit to first submission | 7896 | 0.116 | 2.666 | 2.650 | 4.839 | 6.525 | 16.858 | 17.443 | 7002 |
| Guest exit to busiest submission | 7896 | 1.669 | 6.513 | 6.592 | 9.206 | 10.768 | 20.963 | 22.332 | 7002 |
| Busiest submission enqueue | 7896 | 0.272 | 0.491 | 0.489 | 0.595 | 0.644 | 0.692 | 0.734 | 3803 |
| Busiest submission queue wait | 7896 | 0.007 | 2.079 | 1.936 | 3.759 | 4.079 | 5.250 | 5.561 | 3942 |
| Busiest submission parse | 7896 | 2.208 | 3.019 | 3.019 | 3.419 | 3.533 | 3.669 | 4.026 | 2447 |
| Busiest submission words | 7896 | 94099 | 131247.561 | 131174.000 | 144520 | 148039 | 153575 | 154606 | 2690 |
| Shader compilation | 7896 | 0.000 | 0.017 | 0.000 | 0.000 | 0.000 | 4.301 | 18.566 | 2641 |
| Swap reads | 7896 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 10267 |
| Swap writes | 7896 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 10267 |
| Guest faults | 7896 | 0.000 | 0.066 | 0.000 | 0.104 | 1.934 | 6.217 | 12.252 | 3419 |
| Lazy storage reads | 7896 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 10267 |
| Residency locks | 7896 | 0.000 | 0.038 | 0.000 | 0.001 | 1.628 | 4.145 | 6.540 | 3496 |
| IO pinning | 7896 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.087 | 0.168 | 2402 |
| Free DM in MiB | 7896 | 468.250 | 989.482 | 1015.422 | 1065.219 | 1079.219 | 1085.391 | 1087.562 | 3553 |
| Largest free DM in MiB | 7896 | 420.000 | 420.845 | 420.000 | 420.000 | 440.000 | 480.000 | 484.000 | 2376 |
| Core 0 JIT | 7896 | 1.437 | 13.259 | 13.201 | 16.931 | 19.725 | 23.603 | 28.006 | 7002 |
| Core 0 wait | 7896 | 0.000 | 0.791 | 0.481 | 2.282 | 3.350 | 4.609 | 11.152 | 2416 |
| Core 1 JIT | 7896 | 1.551 | 14.771 | 14.840 | 18.811 | 21.436 | 27.092 | 29.991 | 7002 |
| Core 1 wait | 7896 | 0.007 | 12.909 | 11.160 | 30.546 | 46.494 | 63.472 | 74.522 | 8914 |
| Core 2 JIT | 7896 | 1.646 | 12.208 | 12.201 | 14.989 | 16.915 | 22.492 | 24.145 | 7002 |
| Core 2 wait | 7896 | 0.000 | 0.849 | 0.648 | 2.111 | 3.565 | 9.005 | 16.808 | 7340 |
| Core 3 JIT | 7896 | 1.278 | 12.123 | 12.060 | 15.383 | 17.945 | 22.812 | 24.970 | 9721 |
| Core 3 wait | 7896 | 0.000 | 0.705 | 0.500 | 2.001 | 2.945 | 4.866 | 6.770 | 7353 |
| Core 4 JIT | 7896 | 1.430 | 11.915 | 11.883 | 15.106 | 17.711 | 21.851 | 25.260 | 7002 |
| Core 4 wait | 7896 | 0.000 | 0.618 | 0.436 | 1.746 | 2.818 | 4.492 | 5.311 | 5039 |
| Core 5 JIT | 7896 | 1.461 | 11.883 | 11.856 | 14.998 | 17.247 | 21.544 | 23.773 | 10068 |
| Core 5 wait | 7896 | 0.000 | 0.797 | 0.579 | 2.207 | 3.163 | 4.717 | 5.305 | 8505 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 100 | 0.622 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 137.14 ms.

