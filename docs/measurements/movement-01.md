# PS5 Pro gameplay measurements

Intervals use the preceding present as their anchor. A selected subset keeps each original interval. A dash indicates missing evidence. A partial set of displayed intervals has no whole-route display rate.

A missed deadline means the display held a frame longer than the stable guest interval allowed. A change in guest mode is excluded from that count. Reported drops are the emulator’s separate counter. The held refresh count measures extra display time. It cannot identify different presents with identical pixels.

Times use milliseconds unless marked otherwise. P95, P99 and P99.9 are nearest ranks from per-frame data. The CPU path is elapsed time from the earlier of guest exit and the first submission to host queue submission return. JIT, scheduler, compiler and memory totals can include concurrent threads. The GPU timestamps bracket the primary command buffer. Preceding uploads are outside that interval. Memory gauges are sampled. Diagnostics and burst captures follow the timed route.

## Workload B · Cave, wide sweep, ended against terrain

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab`

Input `motion --cycles 16 --route sweep`

64 acknowledged legs over 128.499 s. Boundary margins were 6.42 ms before the anchor and 70.02 ms after the last complete request. Input log SHA-256 `811b14cf1bbe6697e81790505d39be598891b14627801ecda01671e5d4dcd9de`.

### Entire range

Presents 3366–8008 cover 4643 intervals. Guest requests per second averaged 36.154, queue returns 36.148 and observed displays 36.152.

Guest modes 1762 × 60Hz/1, 2768 × 60Hz/2, 113 × 60Hz/3. Observed refresh intervals by length in vblanks were 1735 × 1, 2773 × 2, 133 × 3, 2 × 5+.

Reported drops 2951. Missed deadlines 82 across 4548 comparable intervals. Extra held refreshes 94.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 4643 | 16.493 | 27.661 | 33.350 | 33.413 | 50.055 | 50.100 | 183.547 | 3827 |
| Guest requests | 4643 | 9.837 | 27.659 | 33.281 | 33.871 | 50.058 | 50.208 | 186.193 | 3828 |
| Queue returns | 4643 | 5.381 | 27.664 | 33.354 | 33.429 | 50.051 | 50.119 | 174.713 | 3827 |
| Request to display | 4643 | 25.549 | 44.510 | 49.521 | 50.676 | 66.303 | 66.546 | 199.692 | 3827 |
| Draws | 4643 | 661 | 6518.120 | 8959 | 9535 | 9641 | 9887 | 10404 | 3518 |
| Passes | 4643 | 55 | 69.792 | 63 | 111 | 111 | 126 | 126 | 7546 |
| Macros | 4643 | 8964 | 38104.928 | 49808 | 53093 | 53966 | 55195 | 56461 | 3518 |
| Compute dispatches | 4643 | 11 | 39.510 | 39 | 54 | 64 | 74 | 74 | 7504 |
| Guest wall | 4643 | 0.629 | 1.647 | 1.982 | 2.211 | 2.361 | 3.187 | 7.627 | 3453 |
| Guest JIT sum | 4643 | 4.782 | 27.567 | 28.145 | 34.562 | 43.973 | 63.451 | 141.980 | 3399 |
| Guest scheduler waits | 4643 | 0.000 | 5.259 | 5.011 | 8.685 | 11.100 | 17.165 | 38.326 | 3399 |
| Stage 1 active | 4643 | 1.177 | 6.293 | 8.212 | 8.964 | 9.732 | 10.768 | 11.119 | 4964 |
| Vertex | 4643 | 0.308 | 2.609 | 3.406 | 3.873 | 4.072 | 6.215 | 14.416 | 3492 |
| Resolve | 4643 | 1.935 | 7.889 | 7.418 | 19.290 | 25.623 | 30.616 | 172.105 | 3827 |
| Record | 4643 | 0.720 | 2.523 | 3.145 | 3.520 | 3.847 | 4.123 | 5.387 | 3398 |
| Worker span | 4643 | 0.572 | 1.942 | 2.394 | 2.703 | 3.051 | 3.241 | 4.430 | 3398 |
| Primary | 4643 | 0.572 | 1.942 | 2.394 | 2.703 | 3.051 | 3.241 | 4.430 | 3398 |
| GPU primary | 4643 | 3.912 | 5.244 | 5.375 | 6.238 | 6.439 | 6.714 | 6.840 | 4136 |
| Next parse overlap | 4643 | 0.000 | 0.179 | 0.000 | 1.882 | 2.827 | 3.110 | 3.220 | 4541 |
| CPU path | 4643 | 5.297 | 20.467 | 23.807 | 35.563 | 42.288 | 47.500 | 189.949 | 3827 |
| CPU exposed | 4643 | 5.297 | 20.168 | 23.695 | 33.892 | 39.856 | 44.171 | 189.949 | 3827 |
| First queued relative to window | 4643 | 0.344 | 10.237 | 12.031 | 14.035 | 17.778 | 28.343 | 29.929 | 3529 |
| Shader compilation | 4643 | 0.000 | 0.208 | 0.000 | 0.000 | 0.000 | 58.593 | 197.389 | 3827 |
| Swap reads | 4643 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8008 |
| Swap writes | 4643 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8008 |
| Guest faults | 4643 | 0.000 | 0.001 | 0.000 | 0.000 | 0.038 | 0.111 | 0.196 | 3376 |
| Lazy storage reads | 4643 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8008 |
| Residency locks | 4643 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.002 | 0.003 | 3399 |
| IO pinning | 4643 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.046 | 0.150 | 5247 |
| Free DM in MiB | 4643 | 6130.000 | 6185.513 | 6178.359 | 6251.219 | 6273.484 | 6285.578 | 6289.578 | 3367 |
| Largest free DM in MiB | 4643 | 4012.000 | 4017.088 | 4016.000 | 4020.000 | 4024.000 | 4028.000 | 4028.000 | 3377 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 37 | 0.288 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 964.86 ms.

### Draws >= 8500 (possibly discontinuous)

Presents 3366–8008 cover 2737 intervals. Guest requests per second averaged 29.628, queue returns 29.627 and observed displays 29.656.

Guest modes 79 × 60Hz/1, 2548 × 60Hz/2, 110 × 60Hz/3. Observed refresh intervals by length in vblanks were 76 × 1, 2539 × 2, 120 × 3, 2 × 5+.

Reported drops 2676. Missed deadlines 41 across 2675 comparable intervals. Extra held refreshes 53.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 2737 | 16.609 | 33.720 | 33.367 | 33.433 | 50.064 | 50.116 | 183.547 | 3827 |
| Guest requests | 2737 | 19.535 | 33.752 | 33.366 | 38.657 | 50.118 | 50.282 | 186.193 | 3828 |
| Queue returns | 2737 | 16.657 | 33.753 | 33.367 | 38.217 | 50.056 | 55.906 | 174.713 | 3827 |
| Request to display | 2737 | 28.820 | 49.885 | 49.608 | 54.396 | 66.340 | 67.685 | 199.692 | 3827 |
| Draws | 2737 | 8500 | 9171.957 | 9160 | 9578 | 9685 | 10012 | 10404 | 3518 |
| Passes | 2737 | 60 | 70.716 | 63 | 111 | 111 | 126 | 126 | 4146 |
| Macros | 2737 | 46298 | 51202.950 | 51219 | 53429 | 54184 | 55282 | 56461 | 3518 |
| Compute dispatches | 2737 | 11 | 38.573 | 38 | 48 | 53 | 56 | 57 | 4784 |
| Guest wall | 2737 | 1.762 | 2.075 | 2.067 | 2.249 | 2.441 | 2.656 | 2.679 | 4108 |
| Guest JIT sum | 2737 | 6.219 | 29.660 | 29.193 | 35.083 | 45.360 | 71.506 | 141.980 | 3399 |
| Guest scheduler waits | 2737 | 0.199 | 5.434 | 5.181 | 8.932 | 11.290 | 19.444 | 38.326 | 3399 |
| Stage 1 active | 2737 | 7.469 | 8.526 | 8.477 | 9.188 | 9.926 | 11.025 | 11.119 | 4964 |
| Vertex | 2737 | 2.865 | 3.600 | 3.595 | 3.933 | 4.127 | 5.557 | 6.579 | 3619 |
| Resolve | 2737 | 5.806 | 9.053 | 7.642 | 19.308 | 25.378 | 30.691 | 172.105 | 3827 |
| Record | 2737 | 2.854 | 3.289 | 3.262 | 3.665 | 3.911 | 4.162 | 5.387 | 3398 |
| Worker span | 2737 | 2.193 | 2.506 | 2.472 | 2.866 | 3.093 | 3.271 | 4.430 | 3398 |
| Primary | 2737 | 2.193 | 2.506 | 2.472 | 2.866 | 3.093 | 3.271 | 4.430 | 3398 |
| GPU primary | 2737 | 4.897 | 5.768 | 5.812 | 6.309 | 6.504 | 6.795 | 6.840 | 4136 |
| Next parse overlap | 2737 | 0.000 | 0.174 | 0.000 | 2.210 | 2.917 | 3.144 | 3.220 | 4541 |
| CPU path | 2737 | 21.628 | 25.830 | 24.419 | 36.601 | 42.992 | 49.689 | 189.949 | 3827 |
| CPU exposed | 2737 | 19.374 | 25.536 | 24.356 | 35.193 | 40.472 | 45.784 | 189.949 | 3827 |
| First queued relative to window | 2737 | 0.424 | 11.687 | 12.833 | 14.173 | 18.687 | 28.881 | 29.929 | 3529 |
| Shader compilation | 2737 | 0.000 | 0.170 | 0.000 | 0.000 | 0.000 | 58.593 | 197.389 | 3827 |
| Swap reads | 2737 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8008 |
| Swap writes | 2737 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8008 |
| Guest faults | 2737 | 0.000 | 0.001 | 0.000 | 0.000 | 0.038 | 0.147 | 0.196 | 3376 |
| Lazy storage reads | 2737 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 8008 |
| Residency locks | 2737 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.003 | 0.003 | 3399 |
| IO pinning | 2737 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.004 | 0.078 | 5251 |
| Free DM in MiB | 2737 | 6130.000 | 6185.448 | 6182.359 | 6251.219 | 6273.578 | 6285.578 | 6289.578 | 3367 |
| Largest free DM in MiB | 2737 | 4012.000 | 4017.024 | 4016.000 | 4020.000 | 4024.000 | 4028.000 | 4028.000 | 3377 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 15 | 0.162 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 466.21 ms.

## Workload B · Cave, open arcs

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab`

Input `motion --cycles 16 --route arcs`

64 acknowledged legs over 128.473 s. Boundary margins were 31.07 ms before the anchor and 86.92 ms after the last complete request. Input log SHA-256 `92841bf4a51247a8d4acdf87c82954d1678f492a459b0dd81c99a00612486b5e`.

### Entire range

Presents 13788–17961 cover 4174 intervals. Guest requests per second averaged 32.519, queue returns 32.519 and observed displays —.

Guest modes 3387 × 60Hz/2, 787 × 60Hz/1. Observed refresh intervals by length in vblanks were 659 × 1, 3508 × 2, 5 × 3.

Reported drops 3676. Missed deadlines 173 across 3952 comparable intervals. Extra held refreshes 173.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 4172 | 16.463 | 30.737 | 33.363 | 33.395 | 33.412 | 46.984 | 50.078 | 14556 |
| Guest requests | 4174 | 17.809 | 30.751 | 33.331 | 33.526 | 33.665 | 34.000 | 93.924 | 14837 |
| Queue returns | 4174 | 16.583 | 30.751 | 33.363 | 33.410 | 33.443 | 44.560 | 93.661 | 14835 |
| Request to display | 4173 | 26.689 | 50.861 | 55.749 | 56.004 | 56.104 | 62.511 | 116.364 | 14836 |
| Draws | 4174 | 7625 | 8724.436 | 8750.000 | 9283 | 9373 | 9448 | 9541 | 14006 |
| Passes | 4174 | 60 | 84.229 | 77.000 | 125 | 126 | 127 | 130 | 14506 |
| Macros | 4174 | 43111 | 49036.139 | 49263.500 | 52085 | 53027 | 53613 | 54498 | 16486 |
| Compute dispatches | 4174 | 17 | 36.414 | 37.000 | 48 | 52 | 59 | 62 | 16487 |
| Guest wall | 4174 | 1.660 | 1.993 | 1.979 | 2.172 | 2.327 | 4.542 | 12.893 | 16315 |
| Guest JIT sum | 4174 | 0.194 | 29.786 | 29.693 | 40.069 | 52.849 | 67.498 | 213.669 | 14836 |
| Guest scheduler waits | 4174 | 0.000 | 5.278 | 5.053 | 8.820 | 11.225 | 16.504 | 66.802 | 14836 |
| Stage 1 active | 4174 | 6.751 | 8.222 | 8.145 | 9.189 | 9.609 | 10.158 | 11.006 | 14246 |
| Vertex | 4174 | 2.804 | 3.491 | 3.478 | 3.820 | 4.001 | 6.126 | 64.433 | 14836 |
| Resolve | 4174 | 5.923 | 8.585 | 7.656 | 16.121 | 18.887 | 20.911 | 21.531 | 15090 |
| Record | 4174 | 2.607 | 3.169 | 3.138 | 3.582 | 3.765 | 3.956 | 4.098 | 17502 |
| Worker span | 4174 | 2.012 | 2.435 | 2.383 | 2.827 | 2.961 | 3.116 | 3.177 | 17502 |
| Primary | 4174 | 2.012 | 2.435 | 2.383 | 2.827 | 2.961 | 3.116 | 3.177 | 17502 |
| GPU primary | 4174 | 5.609 | 6.260 | 6.251 | 6.630 | 6.773 | 6.895 | 6.913 | 17240 |
| Next parse overlap | 4174 | 0.000 | 0.474 | 0.000 | 2.544 | 2.807 | 3.037 | 3.297 | 17502 |
| CPU path | 4174 | 20.370 | 24.871 | 24.008 | 32.405 | 35.492 | 37.199 | 83.562 | 14836 |
| CPU exposed | 4174 | 17.724 | 24.096 | 23.700 | 31.838 | 35.150 | 37.157 | 83.562 | 14836 |
| First queued relative to window | 4174 | 0.383 | 9.639 | 12.695 | 14.494 | 15.166 | 15.861 | 16.328 | 15017 |
| Shader compilation | 4174 | 0.000 | 0.004 | 0.000 | 0.000 | 0.000 | 2.390 | 2.880 | 13971 |
| Swap reads | 4174 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 17961 |
| Swap writes | 4174 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 17961 |
| Guest faults | 4174 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.077 | 0.151 | 13818 |
| Lazy storage reads | 4174 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 17961 |
| Residency locks | 4174 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.005 | 0.009 | 13813 |
| IO pinning | 4174 | 0.000 | 0.000 | 0.000 | 0.000 | 0.002 | 0.009 | 0.132 | 15975 |
| Free DM in MiB | 4174 | 5891.703 | 5908.052 | 5891.766 | 5951.859 | 5965.875 | 5997.875 | 6001.875 | 13817 |
| Largest free DM in MiB | 4174 | 3976.000 | 3976.097 | 3976.000 | 3976.000 | 3980.000 | 3984.000 | 3984.000 | 13817 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 497 | 3.872 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 17.26 ms.

### Draws >= 8500 (possibly discontinuous)

Presents 13788–17958 cover 3169 intervals. Guest requests per second averaged 31.786, queue returns 31.790 and observed displays —.

Guest modes 2734 × 60Hz/2, 435 × 60Hz/1. Observed refresh intervals by length in vblanks were 371 × 1, 2796 × 2.

Reported drops 2891. Missed deadlines 94 across 3018 comparable intervals. Extra held refreshes 94.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 3167 | 16.463 | 31.406 | 33.364 | 33.394 | 33.410 | 33.423 | 33.442 | 14014 |
| Guest requests | 3169 | 17.967 | 31.461 | 33.344 | 33.528 | 33.677 | 34.000 | 93.924 | 14837 |
| Queue returns | 3169 | 16.612 | 31.457 | 33.364 | 33.409 | 33.438 | 44.377 | 93.661 | 14835 |
| Request to display | 3168 | 28.600 | 51.706 | 55.763 | 55.973 | 56.078 | 56.486 | 116.364 | 14836 |
| Draws | 3169 | 8500 | 8889.642 | 8855 | 9313 | 9379 | 9450 | 9541 | 14006 |
| Passes | 3169 | 60 | 84.698 | 77 | 125 | 126 | 127 | 130 | 14506 |
| Macros | 3169 | 44984 | 49802.017 | 49829 | 52290 | 53129 | 53831 | 54498 | 16486 |
| Compute dispatches | 3169 | 17 | 36.849 | 37 | 48 | 53 | 59 | 62 | 16487 |
| Guest wall | 3169 | 1.660 | 2.004 | 1.991 | 2.178 | 2.338 | 3.037 | 12.865 | 16066 |
| Guest JIT sum | 3169 | 0.194 | 29.932 | 29.880 | 38.809 | 52.032 | 67.498 | 213.669 | 14836 |
| Guest scheduler waits | 3169 | 0.000 | 5.319 | 5.098 | 8.879 | 11.225 | 16.782 | 66.802 | 14836 |
| Stage 1 active | 3169 | 7.174 | 8.307 | 8.199 | 9.250 | 9.656 | 10.224 | 11.006 | 14246 |
| Vertex | 3169 | 2.928 | 3.540 | 3.519 | 3.847 | 4.016 | 6.567 | 64.433 | 14836 |
| Resolve | 3169 | 6.039 | 8.398 | 7.717 | 15.252 | 18.195 | 20.433 | 21.531 | 15090 |
| Record | 3169 | 2.777 | 3.191 | 3.150 | 3.602 | 3.786 | 3.980 | 4.098 | 17502 |
| Worker span | 3169 | 2.074 | 2.440 | 2.387 | 2.835 | 2.965 | 3.119 | 3.177 | 17502 |
| Primary | 3169 | 2.074 | 2.440 | 2.387 | 2.835 | 2.965 | 3.119 | 3.177 | 17502 |
| GPU primary | 3169 | 5.609 | 6.261 | 6.258 | 6.630 | 6.774 | 6.905 | 6.913 | 17240 |
| Next parse overlap | 3169 | 0.000 | 0.367 | 0.000 | 2.519 | 2.824 | 3.069 | 3.297 | 17502 |
| CPU path | 3169 | 21.070 | 24.830 | 24.124 | 31.748 | 34.995 | 37.157 | 83.562 | 14836 |
| CPU exposed | 3169 | 17.862 | 24.235 | 23.876 | 31.043 | 34.718 | 37.157 | 83.562 | 14836 |
| First queued relative to window | 3169 | 0.389 | 10.388 | 12.804 | 14.261 | 14.991 | 15.687 | 15.873 | 14778 |
| Shader compilation | 3169 | 0.000 | 0.005 | 0.000 | 0.000 | 0.000 | 2.411 | 2.880 | 13971 |
| Swap reads | 3169 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 17958 |
| Swap writes | 3169 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 17958 |
| Guest faults | 3169 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.087 | 0.151 | 13818 |
| Lazy storage reads | 3169 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 17958 |
| Residency locks | 3169 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.005 | 0.009 | 13813 |
| IO pinning | 3169 | 0.000 | 0.000 | 0.000 | 0.000 | 0.002 | 0.009 | 0.132 | 15975 |
| Free DM in MiB | 3169 | 5891.703 | 5908.756 | 5891.766 | 5951.875 | 5977.875 | 5997.875 | 6001.875 | 13817 |
| Largest free DM in MiB | 3169 | 3976.000 | 3976.122 | 3976.000 | 3976.000 | 3980.000 | 3984.000 | 3984.000 | 13817 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 443 | 4.443 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 17.26 ms.

## Workload C · Forest, first load

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab`

Input `motion --cycles 5 --route arcs`

20 acknowledged legs over 40.174 s. Boundary margins were 9.53 ms before the anchor and 59.42 ms after the last complete request. Input log SHA-256 `0c11ba0ed2da128493a69e44cee0166f3087d798229edbdbe85f57ffd9d5b611`.

### Entire range

Presents 3429–5827 cover 2399 intervals. Guest requests per second averaged 59.817, queue returns 59.815 and observed displays 59.815.

Guest modes 2399 × 60Hz/1. Observed refresh intervals by length in vblanks were 2395 × 1, 3 × 2, 1 × 3.

Reported drops 10. Missed deadlines 4 across 2399 comparable intervals. Extra held refreshes 5.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 2399 | 16.616 | 16.718 | 16.684 | 16.711 | 16.728 | 33.385 | 50.097 | 5085 |
| Guest requests | 2399 | 13.227 | 16.718 | 16.666 | 17.973 | 19.248 | 29.164 | 61.511 | 5086 |
| Queue returns | 2399 | 1.279 | 16.718 | 16.683 | 16.738 | 17.465 | 29.425 | 49.741 | 5085 |
| Request to display | 2399 | 26.584 | 48.281 | 49.019 | 49.344 | 49.449 | 49.649 | 81.068 | 5085 |
| Draws | 2399 | 2287 | 2514.154 | 2536 | 2728 | 2765 | 2784 | 2801 | 4246 |
| Passes | 2399 | 94 | 108.721 | 108 | 121 | 124 | 126 | 126 | 5723 |
| Macros | 2399 | 31544 | 34774.658 | 35120 | 37113 | 37486 | 37796 | 37828 | 4246 |
| Compute dispatches | 2399 | 132 | 143.141 | 145 | 148 | 151 | 152 | 153 | 4242 |
| Guest wall | 2399 | 1.699 | 2.797 | 2.448 | 4.304 | 6.630 | 15.664 | 17.267 | 3789 |
| Guest JIT sum | 2399 | 7.494 | 51.687 | 51.514 | 57.301 | 65.467 | 85.530 | 107.842 | 3789 |
| Guest scheduler waits | 2399 | 0.009 | 11.519 | 11.946 | 21.158 | 26.685 | 46.677 | 53.324 | 4765 |
| Stage 1 active | 2399 | 5.172 | 5.882 | 5.885 | 6.312 | 6.461 | 6.576 | 6.605 | 3721 |
| Vertex | 2399 | 0.672 | 0.905 | 0.875 | 1.069 | 1.521 | 4.278 | 9.006 | 5085 |
| Resolve | 2399 | 2.970 | 3.908 | 3.622 | 5.003 | 6.152 | 18.804 | 45.051 | 5085 |
| Record | 2399 | 1.485 | 1.925 | 1.944 | 2.132 | 2.205 | 2.258 | 2.297 | 4958 |
| Worker span | 2399 | 1.176 | 1.564 | 1.586 | 1.761 | 1.825 | 1.888 | 1.922 | 4958 |
| Primary | 2399 | 1.176 | 1.564 | 1.586 | 1.761 | 1.825 | 1.888 | 1.922 | 4958 |
| GPU primary | 2399 | 10.131 | 11.124 | 11.209 | 11.800 | 11.877 | 12.227 | 12.376 | 4131 |
| Next parse overlap | 2399 | 0.000 | 0.004 | 0.000 | 0.000 | 0.043 | 0.733 | 0.859 | 3483 |
| CPU path | 2399 | 12.697 | 14.702 | 14.397 | 16.997 | 20.657 | 30.996 | 64.936 | 5085 |
| CPU exposed | 2399 | 12.697 | 14.583 | 14.378 | 16.007 | 18.917 | 30.206 | 64.936 | 5085 |
| First queued relative to window | 2399 | -0.164 | 4.283 | 4.408 | 5.405 | 5.825 | 13.124 | 17.218 | 3789 |
| Shader compilation | 2399 | 0.000 | 0.092 | 0.000 | 0.000 | 2.678 | 26.455 | 32.888 | 5085 |
| Swap reads | 2399 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 5827 |
| Swap writes | 2399 | 0.000 | 0.430 | 0.000 | 0.000 | 14.316 | 18.508 | 27.181 | 3447 |
| Guest faults | 2399 | 0.000 | 0.117 | 0.000 | 0.235 | 3.698 | 11.338 | 17.581 | 4158 |
| Lazy storage reads | 2399 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 5827 |
| Residency locks | 2399 | 0.000 | 0.065 | 0.000 | 0.004 | 2.742 | 7.243 | 9.349 | 4158 |
| IO pinning | 2399 | 0.000 | 0.000 | 0.000 | 0.000 | 0.002 | 0.091 | 0.197 | 3525 |
| Free DM in MiB | 2399 | 605.312 | 703.723 | 707.938 | 732.562 | 734.531 | 737.031 | 737.031 | 4255 |
| Largest free DM in MiB | 2399 | 186.000 | 220.619 | 204.000 | 318.000 | 326.000 | 344.000 | 344.000 | 3436 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 108 | 2.693 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 285 | 7.106 |

Cumulative time in read calls 0.00 ms, write calls 1032.04 ms, shader compilation 220.51 ms.

## Workload C · Town, first load

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab`

Input `motion --cycles 6 --route arcs`

24 acknowledged legs over 48.198 s. Boundary margins were 422.37 ms before the anchor and 83.60 ms after the last complete request. Input log SHA-256 `8b946882082066d8aa3803807d0151a6d68d01df2419e4d62fda4af8b2b27aa7`.

### Entire range

Presents 8635–9968 cover 1334 intervals. Guest requests per second averaged 27.971, queue returns 28.252 and observed displays 28.254.

Guest modes 1334 × 60Hz/1. Observed refresh intervals by length in vblanks were 640 × 1, 511 × 2, 109 × 3, 8 × 4, 66 × 5+.

Reported drops 1017. Missed deadlines 694 across 1334 comparable intervals. Extra held refreshes 1496.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 1334 | 16.598 | 35.393 | 33.330 | 66.755 | 250.258 | 500.497 | 517.148 | 8638 |
| Guest requests | 1334 | 16.632 | 35.751 | 22.827 | 62.484 | 251.461 | 503.650 | 504.041 | 8639 |
| Queue returns | 1334 | 16.594 | 35.396 | 25.785 | 59.852 | 248.852 | 503.125 | 505.413 | 8638 |
| Request to display | 1334 | 26.298 | 51.577 | 41.528 | 79.302 | 266.541 | 527.974 | 531.779 | 8638 |
| Draws | 1334 | 4153 | 4491.600 | 4428.000 | 4905 | 4951 | 4989 | 5001 | 8817 |
| Passes | 1334 | 101 | 134.921 | 133.500 | 172 | 184 | 198 | 199 | 8907 |
| Macros | 1334 | 58256 | 64623.374 | 64231.000 | 70990 | 71769 | 72257 | 72599 | 8737 |
| Compute dispatches | 1334 | 118 | 132.909 | 129.000 | 153 | 158 | 161 | 161 | 8740 |
| Guest wall | 1334 | 3.079 | 6.732 | 5.871 | 10.306 | 22.268 | 26.848 | 139.370 | 9947 |
| Guest JIT sum | 1334 | 12.862 | 80.668 | 80.183 | 102.187 | 147.431 | 166.855 | 426.663 | 9947 |
| Guest scheduler waits | 1334 | 0.046 | 21.004 | 19.240 | 45.099 | 65.759 | 96.689 | 1067.491 | 9947 |
| Stage 1 active | 1334 | 8.819 | 10.255 | 10.224 | 11.233 | 11.635 | 11.909 | 11.915 | 8697 |
| Vertex | 1334 | 1.675 | 2.356 | 2.289 | 2.884 | 3.174 | 9.206 | 10.356 | 8662 |
| Resolve | 1334 | 3.876 | 19.159 | 5.196 | 40.855 | 232.982 | 488.848 | 489.146 | 8636 |
| Record | 1334 | 2.453 | 3.029 | 2.996 | 3.469 | 3.624 | 3.795 | 3.923 | 8760 |
| Worker span | 1334 | 1.980 | 2.516 | 2.482 | 2.932 | 3.058 | 3.268 | 3.435 | 8760 |
| Primary | 1334 | 1.980 | 2.516 | 2.482 | 2.932 | 3.058 | 3.268 | 3.435 | 8760 |
| GPU primary | 1334 | 10.106 | 11.003 | 11.009 | 11.564 | 11.823 | 12.234 | 14.095 | 9135 |
| Next parse overlap | 1334 | 0.000 | 0.668 | 0.479 | 1.676 | 1.887 | 2.103 | 2.125 | 9023 |
| CPU path | 1334 | 19.672 | 38.449 | 25.683 | 63.035 | 251.797 | 506.210 | 508.736 | 8638 |
| CPU exposed | 1334 | 17.077 | 35.391 | 22.665 | 59.809 | 248.854 | 503.143 | 505.443 | 8638 |
| First queued relative to window | 1334 | -0.320 | 1.694 | 0.185 | 4.629 | 17.035 | 22.116 | 133.647 | 9947 |
| Shader compilation | 1334 | 0.000 | 0.118 | 0.000 | 0.000 | 4.780 | 15.182 | 20.050 | 8779 |
| Swap reads | 1334 | 0.000 | 0.754 | 0.000 | 2.947 | 8.377 | 197.858 | 291.814 | 9947 |
| Swap writes | 1334 | 0.000 | 22.351 | 1.216 | 94.740 | 258.203 | 502.179 | 602.914 | 9942 |
| Guest faults | 1334 | 0.000 | 1.298 | 0.075 | 6.533 | 14.188 | 24.576 | 298.778 | 9947 |
| Lazy storage reads | 1334 | 0.000 | 0.169 | 0.000 | 0.000 | 0.351 | 6.414 | 197.858 | 9323 |
| Residency locks | 1334 | 0.000 | 0.139 | 0.001 | 0.383 | 3.326 | 12.547 | 15.990 | 9695 |
| IO pinning | 1334 | 0.000 | 0.003 | 0.000 | 0.000 | 0.056 | 0.162 | 1.916 | 9147 |
| Free DM in MiB | 1334 | 91.391 | 166.735 | 155.062 | 263.984 | 310.547 | 323.672 | 323.672 | 9674 |
| Largest free DM in MiB | 1334 | 0.688 | 12.888 | 8.000 | 40.000 | 40.000 | 40.000 | 40.000 | 9050 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 1135 | 23.798 |
| Evictions | 752 | 15.768 |
| Reuploads | 140 | 2.935 |
| SwapReads | 1550 | 32.500 |
| SwapWrites | 11241 | 235.698 |

Cumulative time in read calls 1006.29 ms, write calls 29816.19 ms, shader compilation 157.35 ms.

## Workload C · Forest, reload after Town

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab`

Input `motion --cycles 6 --route cross`

24 acknowledged legs over 48.184 s. Boundary margins were 68.82 ms before the anchor and 697.98 ms after the last complete request. Input log SHA-256 `c746a45c10029db5f6017f95a617bb67f9881cdd9f02a47f87154ad37132355c`.

### Entire range

Presents 13738–14021 cover 284 intervals. Guest requests per second averaged 5.989, queue returns 5.993 and observed displays 5.992.

Guest modes 284 × 60Hz/1. Observed refresh intervals by length in vblanks were 17 × 1, 46 × 2, 39 × 3, 28 × 4, 154 × 5+.

Reported drops 283. Missed deadlines 267 across 284 comparable intervals. Extra held refreshes 2557.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 284 | 16.622 | 166.892 | 83.398 | 800.832 | 950.978 | 984.331 | 984.331 | 14016 |
| Guest requests | 284 | 16.552 | 166.962 | 80.190 | 812.436 | 961.900 | 985.385 | 985.385 | 14016 |
| Queue returns | 284 | 16.656 | 166.865 | 79.970 | 801.983 | 950.007 | 986.475 | 986.475 | 14016 |
| Request to display | 284 | 30.662 | 104.253 | 90.498 | 182.962 | 875.275 | 923.299 | 923.299 | 13813 |
| Draws | 284 | 2296 | 2582.560 | 2578.000 | 2831 | 2903 | 2919 | 2919 | 13915 |
| Passes | 284 | 98 | 108.254 | 107.000 | 121 | 122 | 124 | 124 | 13976 |
| Macros | 284 | 31777 | 35569.542 | 35656.000 | 38293 | 38688 | 38726 | 38726 | 13915 |
| Compute dispatches | 284 | 138 | 149.194 | 151.000 | 154 | 155 | 156 | 156 | 13912 |
| Guest wall | 284 | 1.731 | 85.265 | 2.519 | 699.376 | 882.670 | 910.830 | 910.830 | 14016 |
| Guest JIT sum | 284 | 7.259 | 151.161 | 52.958 | 840.936 | 1006.583 | 1996.349 | 1996.349 | 14016 |
| Guest scheduler waits | 284 | 0.010 | 329.306 | 12.851 | 2619.948 | 4731.151 | 4886.477 | 4886.477 | 14016 |
| Stage 1 active | 284 | 5.226 | 6.136 | 6.123 | 6.768 | 6.888 | 7.113 | 7.113 | 13918 |
| Vertex | 284 | 0.655 | 0.957 | 0.957 | 1.134 | 1.337 | 1.570 | 1.570 | 13965 |
| Resolve | 284 | 11.185 | 75.563 | 60.601 | 149.529 | 840.679 | 901.074 | 901.074 | 13813 |
| Record | 284 | 1.528 | 1.881 | 1.888 | 2.101 | 2.193 | 2.291 | 2.291 | 13919 |
| Worker span | 284 | 1.220 | 1.512 | 1.512 | 1.717 | 1.779 | 1.895 | 1.895 | 13919 |
| Primary | 284 | 1.220 | 1.512 | 1.512 | 1.717 | 1.779 | 1.895 | 1.895 | 13919 |
| GPU primary | 284 | 10.098 | 11.234 | 11.174 | 12.050 | 12.226 | 12.495 | 12.495 | 13808 |
| Next parse overlap | 284 | 0.000 | 0.287 | 0.328 | 0.645 | 0.771 | 0.809 | 0.809 | 13859 |
| CPU path | 284 | 22.411 | 168.784 | 81.905 | 808.916 | 951.863 | 988.236 | 988.236 | 14016 |
| CPU exposed | 284 | 20.462 | 166.865 | 79.972 | 807.267 | 950.015 | 986.492 | 986.492 | 14016 |
| First queued relative to window | 284 | -0.137 | 59.053 | 0.133 | 623.647 | 795.050 | 906.212 | 906.212 | 14016 |
| Shader compilation | 284 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 14021 |
| Swap reads | 284 | 0.000 | 93.749 | 0.000 | 750.021 | 924.399 | 1568.943 | 1568.943 | 13773 |
| Swap writes | 284 | 0.000 | 156.415 | 0.000 | 898.407 | 958.318 | 976.581 | 976.581 | 14018 |
| Guest faults | 284 | 0.000 | 100.411 | 0.139 | 767.749 | 981.370 | 1944.631 | 1944.631 | 14016 |
| Lazy storage reads | 284 | 0.000 | 11.664 | 0.000 | 0.000 | 661.402 | 786.314 | 786.314 | 13813 |
| Residency locks | 284 | 0.000 | 0.376 | 0.002 | 2.604 | 6.093 | 11.846 | 11.846 | 13859 |
| IO pinning | 284 | 0.000 | 0.015 | 0.000 | 0.002 | 0.169 | 3.387 | 3.387 | 14016 |
| Free DM in MiB | 284 | 24.422 | 73.651 | 81.109 | 107.109 | 107.109 | 107.109 | 107.109 | 13876 |
| Largest free DM in MiB | 284 | 0.047 | 3.068 | 4.000 | 4.000 | 4.000 | 4.000 | 4.000 | 13993 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 443 | 9.343 |
| Evictions | 244 | 5.146 |
| Reuploads | 15 | 0.316 |
| SwapReads | 598 | 12.611 |
| SwapWrites | 1664 | 35.093 |

Cumulative time in read calls 26624.81 ms, write calls 44421.89 ms, shader compilation 0.00 ms.

## Workload C · Town, reload after Forest

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab`

Input `motion --cycles 24 --route arcs`

96 acknowledged legs over 192.735 s. Boundary margins were 205.23 ms before the anchor and 436.38 ms after the last complete request. Input log SHA-256 `23031b2cd1140878999f6331d3f0a46cce57a6425ca17e3b52b1c3eb17a79379`.

### Entire range

Presents 17279–18638 cover 1360 intervals. Guest requests per second averaged 7.080, queue returns 7.078 and observed displays 7.078.

Guest modes 1360 × 60Hz/1. Observed refresh intervals by length in vblanks were 157 × 1, 294 × 2, 182 × 3, 110 × 4, 617 × 5+.

Reported drops 1303. Missed deadlines 1203 across 1360 comparable intervals. Extra held refreshes 10157.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 1360 | 16.629 | 141.281 | 66.709 | 700.763 | 950.950 | 1951.953 | 2802.789 | 18220 |
| Guest requests | 1360 | 16.909 | 141.245 | 63.507 | 705.131 | 939.067 | 1907.466 | 1949.869 | 17695 |
| Queue returns | 1360 | 16.621 | 141.283 | 63.296 | 702.947 | 944.341 | 1946.421 | 2797.646 | 18220 |
| Request to display | 1360 | 26.118 | 102.071 | 73.933 | 270.179 | 338.254 | 1044.286 | 1062.277 | 17342 |
| Draws | 1360 | 4035 | 4465.051 | 4397.000 | 4867 | 4923 | 4958 | 5032 | 17454 |
| Passes | 1360 | 100 | 121.510 | 119.000 | 142 | 151 | 156 | 158 | 17344 |
| Macros | 1360 | 57075 | 64419.615 | 63936.000 | 70604 | 71251 | 71723 | 71956 | 18206 |
| Compute dispatches | 1360 | 123 | 130.893 | 128.000 | 149 | 154 | 157 | 157 | 17384 |
| Guest wall | 1360 | 2.961 | 62.177 | 5.019 | 625.879 | 886.893 | 1839.528 | 1923.566 | 17695 |
| Guest JIT sum | 1360 | 0.078 | 148.706 | 81.366 | 793.159 | 1051.149 | 2838.262 | 2960.176 | 18220 |
| Guest scheduler waits | 1360 | 0.000 | 253.283 | 19.351 | 2326.005 | 4368.976 | 11074.640 | 11516.627 | 17695 |
| Stage 1 active | 1360 | 8.611 | 10.889 | 10.118 | 11.228 | 11.587 | 17.867 | 966.724 | 18220 |
| Vertex | 1360 | 1.646 | 2.464 | 2.384 | 3.129 | 3.495 | 3.708 | 3.729 | 17430 |
| Resolve | 1360 | 3.901 | 68.955 | 40.407 | 233.517 | 307.331 | 798.732 | 1008.978 | 17342 |
| Record | 1360 | 2.370 | 3.010 | 2.988 | 3.470 | 3.652 | 5.104 | 9.716 | 17717 |
| Worker span | 1360 | 1.890 | 2.501 | 2.464 | 2.938 | 3.076 | 3.268 | 9.238 | 17717 |
| Primary | 1360 | 1.890 | 2.501 | 2.464 | 2.938 | 3.076 | 3.268 | 9.238 | 17717 |
| GPU primary | 1360 | 10.206 | 10.988 | 10.975 | 11.562 | 11.766 | 12.112 | 13.059 | 17764 |
| Next parse overlap | 1360 | 0.000 | 0.939 | 1.121 | 1.755 | 1.993 | 3.503 | 4.845 | 17717 |
| CPU path | 1360 | 21.036 | 144.329 | 66.314 | 705.817 | 947.265 | 1949.309 | 2800.498 | 18220 |
| CPU exposed | 1360 | 18.005 | 141.283 | 63.311 | 702.953 | 944.337 | 1946.432 | 2797.638 | 18220 |
| First queued relative to window | 1360 | -0.286 | 40.380 | 0.134 | 364.748 | 880.673 | 1833.644 | 1918.954 | 17695 |
| Shader compilation | 1360 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 18638 |
| Swap reads | 1360 | 0.000 | 60.154 | 0.000 | 656.078 | 927.180 | 1517.641 | 1547.077 | 17537 |
| Swap writes | 1360 | 0.000 | 132.760 | 0.000 | 905.749 | 960.406 | 1918.692 | 2777.825 | 18220 |
| Guest faults | 1360 | 0.000 | 76.305 | 0.188 | 714.613 | 976.447 | 3775.169 | 4337.552 | 17554 |
| Lazy storage reads | 1360 | 0.000 | 1.988 | 0.000 | 0.000 | 0.000 | 729.193 | 755.475 | 17501 |
| Residency locks | 1360 | 0.000 | 0.920 | 0.003 | 3.079 | 12.762 | 38.902 | 355.094 | 17592 |
| IO pinning | 1360 | 0.000 | 0.001 | 0.000 | 0.001 | 0.004 | 0.184 | 0.221 | 18563 |
| Free DM in MiB | 1360 | 23.938 | 76.127 | 88.266 | 120.500 | 122.656 | 122.656 | 133.750 | 17347 |
| Largest free DM in MiB | 1360 | 0.047 | 2.896 | 2.000 | 10.000 | 10.000 | 10.000 | 10.000 | 17841 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 1780 | 9.266 |
| Evictions | 1666 | 8.673 |
| Reuploads | 31 | 0.161 |
| SwapReads | 2823 | 14.696 |
| SwapWrites | 6365 | 33.135 |

Cumulative time in read calls 81810.07 ms, write calls 180554.20 ms, shader compilation 0.00 ms.

