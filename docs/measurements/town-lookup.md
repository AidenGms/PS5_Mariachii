# PS5 Pro gameplay measurements

Intervals use the preceding present as their anchor. A selected subset keeps each original interval. A dash indicates missing evidence. A partial set of displayed intervals has no whole-route display rate.

A missed deadline means the display held a frame longer than the stable guest interval allowed. A change in guest mode is excluded from that count. Reported drops are the emulator’s separate counter. The held refresh count measures extra display time. It cannot identify different presents with identical pixels.

Times use milliseconds unless marked otherwise. P95, P99 and P99.9 are nearest ranks from per-frame data. The CPU path is elapsed time from the earlier of guest exit and the first submission to host queue submission return. JIT, scheduler, compiler and memory totals can include concurrent threads. The GPU timestamps bracket the primary command buffer. Preceding uploads are outside that interval. Memory gauges are sampled. Diagnostics and burst captures follow the timed route.

## Workload C · Town direct load

Build `1873658a3657a15a483dec7f98bf7ec5096542f4547a079a3d14d8ea752c4029`

Input `movement and camera arcs`

64 acknowledged legs over 128.477 s. Boundary margins were 8.14 ms before the anchor and 37.96 ms after the last complete request. Input log SHA-256 `77109f084d66380f848c5748077def1bf3ec4c8341e0d341b8547f5cdcc3ff78`.

### Entire range

Presents 2424–8804 cover 6381 intervals. Guest requests per second averaged 49.684, queue returns 49.685 and observed displays —.

Guest modes 6381 × 60Hz/1. Observed refresh intervals by length in vblanks were 5064 × 1, 1314 × 2, 1 × 3.

Reported drops 2941. Missed deadlines 1315 across 6379 comparable intervals. Extra held refreshes 1316.

Renderer CPU masks 6381 × 0xa00.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 6379 | 16.260 | 20.122 | 16.691 | 33.375 | 33.392 | 33.410 | 50.056 | 4221 |
| Guest requests | 6381 | 15.439 | 20.127 | 19.921 | 22.822 | 24.891 | 34.196 | 43.995 | 6381 |
| Queue returns | 6381 | 9.324 | 20.127 | 18.158 | 29.003 | 29.982 | 34.110 | 41.278 | 6380 |
| Request to display | 6380 | 24.282 | 34.998 | 34.985 | 42.696 | 44.308 | 47.398 | 66.137 | 6380 |
| Draws | 6381 | 3868 | 4396.756 | 4357 | 4858 | 4924 | 4961 | 5005 | 3962 |
| Passes | 6381 | 101 | 129.539 | 125 | 163 | 170 | 180 | 183 | 2908 |
| Macros | 6381 | 54996 | 63532.151 | 63233 | 70369 | 71154 | 71776 | 72626 | 7562 |
| Compute dispatches | 6381 | 107 | 121.776 | 122 | 129 | 131 | 134 | 135 | 5714 |
| Guest wall | 6381 | 3.002 | 8.514 | 8.466 | 11.083 | 12.784 | 21.986 | 23.491 | 6265 |
| Request to vertex | 6381 | 3.585 | 5.905 | 5.846 | 7.120 | 7.815 | 8.440 | 10.448 | 4376 |
| Vertex to snapshot | 6381 | 4.210 | 5.692 | 5.608 | 6.476 | 7.313 | 13.240 | 28.938 | 6380 |
| Snapshot to guest exit | 6381 | 0.008 | 0.016 | 0.015 | 0.021 | 0.027 | 0.046 | 0.775 | 4315 |
| Producer cycle | 6381 | 14.765 | 20.127 | 19.968 | 23.311 | 25.571 | 35.139 | 48.646 | 6380 |
| Guest JIT sum | 6381 | 11.005 | 77.431 | 77.192 | 92.172 | 103.916 | 133.970 | 200.029 | 6380 |
| Guest scheduler waits | 6381 | 0.015 | 16.709 | 14.811 | 35.859 | 50.166 | 74.450 | 117.922 | 6511 |
| Stage 1 active | 6381 | 7.859 | 9.246 | 9.206 | 10.062 | 10.331 | 10.555 | 10.812 | 2586 |
| Renderer queue | 6381 | 0.008 | 0.013 | 0.012 | 0.017 | 0.024 | 0.037 | 0.053 | 4151 |
| Vertex preflight | 6381 | 0.748 | 1.162 | 1.126 | 1.415 | 2.136 | 5.475 | 13.860 | 2720 |
| Geometry plan | 6381 | 0.409 | 0.589 | 0.578 | 0.742 | 0.807 | 0.851 | 0.891 | 6530 |
| Plan during resolve | 6381 | 0.405 | 0.583 | 0.572 | 0.736 | 0.800 | 0.844 | 0.880 | 6530 |
| Geometry join | 6381 | 0.000 | 0.000 | 0.000 | 0.001 | 0.001 | 0.002 | 0.005 | 6602 |
| Geometry publication | 6381 | 0.349 | 0.568 | 0.515 | 0.837 | 0.909 | 1.068 | 3.465 | 2675 |
| Resolve | 6381 | 3.315 | 4.537 | 4.491 | 5.124 | 5.816 | 7.770 | 27.935 | 6380 |
| Vertex and resolve | 6381 | 4.215 | 5.699 | 5.616 | 6.483 | 7.317 | 13.246 | 28.945 | 6380 |
| Record | 6381 | 2.340 | 2.983 | 2.979 | 3.412 | 3.543 | 3.843 | 17.596 | 4375 |
| Worker span | 6381 | 1.920 | 2.503 | 2.496 | 2.906 | 3.017 | 3.199 | 17.094 | 4375 |
| Primary | 6381 | 1.920 | 2.503 | 2.496 | 2.906 | 3.017 | 3.199 | 17.094 | 4375 |
| GPU primary | 6381 | 10.567 | 11.446 | 11.439 | 11.990 | 12.173 | 12.384 | 12.560 | 2802 |
| Next parse overlap | 6381 | 0.000 | 0.066 | 0.000 | 0.416 | 1.286 | 1.730 | 8.741 | 4375 |
| CPU path | 6381 | 17.698 | 23.135 | 22.955 | 26.306 | 28.591 | 37.770 | 51.713 | 6380 |
| CPU exposed | 6381 | 14.907 | 20.127 | 19.957 | 23.047 | 25.339 | 34.605 | 48.464 | 6380 |
| First queued relative to window | 6381 | 0.047 | 3.174 | 3.184 | 5.497 | 7.499 | 16.767 | 17.403 | 6265 |
| First queued relative to prior recording end | 6381 | -15.765 | 0.187 | 0.239 | 2.187 | 4.524 | 13.682 | 14.319 | 6265 |
| Queued wait within prior recording window | 6381 | 0.000 | 0.004 | 0.000 | 0.012 | 0.015 | 0.037 | 0.045 | 3861 |
| Request to parse completion | 6381 | 3.564 | 5.888 | 5.829 | 7.104 | 7.789 | 8.417 | 8.707 | 7847 |
| Guest exit to first submission | 6381 | 0.121 | 3.197 | 3.206 | 5.521 | 7.517 | 16.782 | 17.423 | 6265 |
| Guest exit to busiest submission | 6381 | 1.819 | 7.124 | 7.103 | 9.813 | 11.524 | 20.861 | 22.341 | 6265 |
| Busiest submission enqueue | 6381 | 0.282 | 0.494 | 0.490 | 0.595 | 0.635 | 0.678 | 0.710 | 7809 |
| Busiest submission queue wait | 6381 | 0.008 | 2.119 | 2.059 | 3.597 | 3.941 | 4.883 | 5.532 | 3654 |
| Busiest submission parse | 6381 | 2.296 | 3.035 | 3.026 | 3.429 | 3.547 | 3.656 | 3.741 | 2455 |
| Busiest submission words | 6381 | 87184 | 131353.379 | 131002 | 139736 | 146708 | 150079 | 154200 | 2650 |
| External fence bypasses | 6381 | 0 | 0.000 | 0 | 0 | 0 | 0 | 0 | 8804 |
| GPU watchdog bypasses | 6381 | 0 | 0.000 | 0 | 0 | 0 | 0 | 0 | 8804 |
| GPU frame boundary bypasses | 6381 | 0 | 0.000 | 0 | 0 | 0 | 0 | 0 | 8804 |
| Cold pipeline path | 6381 | 0.068 | 0.142 | 0.125 | 0.169 | 0.188 | 4.152 | 13.056 | 2720 |
| Constant join | 6381 | 0.229 | 0.518 | 0.512 | 0.624 | 0.667 | 0.808 | 23.920 | 6380 |
| Compute resolve | 6381 | 0.406 | 0.717 | 0.716 | 0.803 | 0.874 | 1.899 | 3.012 | 2432 |
| Geometry and bindings | 6381 | 1.291 | 1.838 | 1.775 | 2.285 | 2.429 | 2.714 | 4.915 | 2675 |
| Serial bindings | 6381 | 0.014 | 0.055 | 0.035 | 0.063 | 0.880 | 1.058 | 5.034 | 2457 |
| Storage relocations | 6381 | 0 | 0.021 | 0 | 0 | 1 | 1 | 6 | 3033 |
| Storage relocation | 6381 | 0.000 | 0.009 | 0.000 | 0.000 | 0.443 | 0.505 | 0.570 | 3033 |
| Snapshot commit | 6381 | 0.049 | 0.485 | 0.499 | 0.606 | 0.639 | 0.704 | 6.272 | 4376 |
| Shader compilation | 6381 | 0.000 | 0.018 | 0.000 | 0.000 | 0.000 | 4.784 | 19.703 | 2720 |
| Swap reads | 6381 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8804 |
| Swap writes | 6381 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8804 |
| Guest faults | 6381 | 0.000 | 0.106 | 0.000 | 0.207 | 2.543 | 9.677 | 18.682 | 3646 |
| Lazy storage reads | 6381 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8804 |
| Residency locks | 6381 | 0.000 | 0.065 | 0.000 | 0.002 | 1.994 | 5.515 | 10.651 | 3619 |
| IO pinning | 6381 | 0.000 | 0.000 | 0.000 | 0.000 | 0.002 | 0.093 | 0.214 | 3580 |
| Free DM in MiB | 6381 | 501.672 | 970.712 | 1009.703 | 1030.641 | 1034.906 | 1036.938 | 1036.969 | 3779 |
| Largest free DM in MiB | 6381 | 460.000 | 460.588 | 460.000 | 460.000 | 474.000 | 482.000 | 482.000 | 2448 |
| Core 0 JIT | 6381 | 1.634 | 13.535 | 13.426 | 17.519 | 19.932 | 24.042 | 26.269 | 4631 |
| Core 0 wait | 6381 | 0.000 | 0.775 | 0.473 | 2.219 | 3.244 | 4.124 | 4.951 | 6905 |
| Core 1 JIT | 6381 | 1.679 | 14.802 | 14.776 | 18.927 | 21.394 | 26.453 | 41.348 | 6380 |
| Core 1 wait | 6381 | 0.000 | 12.784 | 10.884 | 31.265 | 45.848 | 68.608 | 92.801 | 6511 |
| Core 2 JIT | 6381 | 1.783 | 12.521 | 12.555 | 15.302 | 17.166 | 23.174 | 41.496 | 6380 |
| Core 2 wait | 6381 | 0.000 | 0.885 | 0.683 | 2.129 | 4.860 | 8.018 | 19.559 | 8738 |
| Core 3 JIT | 6381 | 1.400 | 12.365 | 12.336 | 15.829 | 18.190 | 21.477 | 23.062 | 2670 |
| Core 3 wait | 6381 | 0.000 | 0.731 | 0.524 | 2.079 | 3.249 | 5.077 | 8.380 | 6647 |
| Core 4 JIT | 6381 | 0.730 | 12.081 | 12.084 | 15.280 | 17.666 | 21.888 | 40.848 | 6380 |
| Core 4 wait | 6381 | 0.000 | 0.660 | 0.456 | 1.898 | 2.933 | 4.265 | 8.338 | 6511 |
| Core 5 JIT | 6381 | 1.312 | 12.128 | 12.112 | 15.163 | 17.517 | 21.400 | 39.735 | 6380 |
| Core 5 wait | 6381 | 0.000 | 0.874 | 0.657 | 2.314 | 3.345 | 5.221 | 8.612 | 4249 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 96 | 0.747 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 116.27 ms.

