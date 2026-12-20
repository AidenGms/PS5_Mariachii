# PS5 Pro gameplay measurements

Intervals use the preceding present as their anchor. A selected subset keeps each original interval. A dash indicates missing evidence. A partial set of displayed intervals has no whole-route display rate.

A missed deadline means the display held a frame longer than the stable guest interval allowed. A change in guest mode is excluded from that count. Reported drops are the emulator’s separate counter. The held refresh count measures extra display time. It cannot identify different presents with identical pixels.

Times use milliseconds unless marked otherwise. P95, P99 and P99.9 are nearest ranks from per-frame data. The CPU path is elapsed time from the earlier of guest exit and the first submission to host queue submission return. JIT, scheduler, compiler and memory totals can include concurrent threads. The GPU timestamps bracket the primary command buffer. Preceding uploads are outside that interval. Memory gauges are sampled. Diagnostics and burst captures follow the timed route.

## Workload C · Town manual gameplay, direct4

Build `9bae04c7f9f26b114067b191283fd66ddc802decde6999f9d6a56b1ddea78ff8`

Input `DualSense, no scripted movement`

### Entire range

Presents 2191–12930 cover 10740 intervals. Guest requests per second averaged 50.014, queue returns 50.016 and observed displays 50.015.

Guest modes 10740 × 60Hz/1. Observed refresh intervals by length in vblanks were 9111 × 1, 1570 × 2, 16 × 3, 9 × 4, 34 × 5+.

Reported drops 3305. Missed deadlines 1629 across 10740 comparable intervals. Extra held refreshes 2123.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 10740 | 15.854 | 19.994 | 16.687 | 33.374 | 33.405 | 300.342 | 600.334 | 2531 |
| Guest requests | 10740 | 14.821 | 19.995 | 18.986 | 22.132 | 27.809 | 300.322 | 601.059 | 2532 |
| Queue returns | 10740 | 8.899 | 19.994 | 17.043 | 28.944 | 30.558 | 308.378 | 609.841 | 2531 |
| Request to display | 10740 | 19.309 | 34.526 | 33.722 | 42.095 | 44.997 | 316.261 | 615.287 | 2531 |
| Draws | 10740 | 1011 | 2978.383 | 3063.000 | 3658 | 4347 | 4700 | 5028 | 2747 |
| Passes | 10740 | 99 | 143.595 | 149.000 | 163 | 165 | 170 | 178 | 3716 |
| Macros | 10740 | 21873 | 49587.574 | 51663.500 | 58486 | 64327 | 69182 | 73516 | 2747 |
| Compute dispatches | 10740 | 115 | 134.094 | 129.000 | 157 | 168 | 181 | 183 | 3342 |
| Guest wall | 10740 | 1.971 | 7.549 | 7.524 | 10.454 | 12.687 | 20.937 | 24.913 | 2882 |
| Request to vertex | 10740 | 2.250 | 5.694 | 5.711 | 7.041 | 7.578 | 8.680 | 9.911 | 2755 |
| Vertex to snapshot | 10740 | 3.168 | 6.726 | 5.781 | 7.469 | 9.100 | 291.063 | 592.725 | 2531 |
| Snapshot to guest exit | 10740 | 0.007 | 0.025 | 0.013 | 0.018 | 0.037 | 3.502 | 7.109 | 12885 |
| Producer cycle | 10740 | 12.544 | 19.994 | 19.005 | 22.569 | 29.222 | 308.221 | 609.605 | 2531 |
| Guest JIT sum | 10740 | 9.804 | 72.447 | 71.421 | 90.310 | 106.104 | 218.693 | 671.646 | 2920 |
| Guest scheduler waits | 10740 | 0.010 | 20.470 | 14.155 | 57.694 | 114.796 | 224.640 | 292.693 | 2878 |
| Stage 1 active | 10740 | 3.312 | 7.473 | 7.724 | 8.880 | 10.071 | 10.864 | 11.336 | 2243 |
| Vertex | 10740 | 0.539 | 2.354 | 1.549 | 2.246 | 3.261 | 283.220 | 528.850 | 3329 |
| Resolve | 10740 | 2.602 | 4.378 | 4.112 | 5.591 | 6.219 | 17.074 | 355.780 | 2531 |
| Vertex and resolve | 10740 | 3.173 | 6.732 | 5.786 | 7.473 | 9.104 | 291.126 | 592.730 | 2531 |
| Record | 10740 | 1.181 | 2.571 | 2.624 | 3.017 | 3.192 | 3.533 | 5.396 | 2939 |
| Worker span | 10740 | 0.947 | 2.158 | 2.202 | 2.564 | 2.721 | 3.010 | 4.941 | 2939 |
| Primary | 10740 | 0.947 | 2.158 | 2.202 | 2.564 | 2.721 | 3.010 | 4.941 | 2939 |
| GPU primary | 10740 | 8.808 | 10.806 | 10.933 | 11.460 | 11.618 | 11.778 | 12.280 | 2653 |
| Next parse overlap | 10740 | 0.000 | 0.029 | 0.000 | 0.050 | 0.946 | 1.588 | 1.992 | 2299 |
| CPU path | 10740 | 11.068 | 22.571 | 21.621 | 25.311 | 31.791 | 311.082 | 612.260 | 2531 |
| CPU exposed | 10740 | 11.068 | 19.990 | 18.987 | 22.597 | 29.185 | 308.378 | 609.826 | 2531 |
| First queued relative to window | 10740 | -0.137 | 4.054 | 3.871 | 7.401 | 9.627 | 16.693 | 21.359 | 2882 |
| Shader compilation | 10740 | 0.000 | 0.501 | 0.000 | 0.000 | 0.000 | 191.086 | 475.954 | 3329 |
| Swap reads | 10740 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12930 |
| Swap writes | 10740 | 0.000 | 0.069 | 0.000 | 0.000 | 0.000 | 0.000 | 737.741 | 2955 |
| Guest faults | 10740 | 0.000 | 0.085 | 0.000 | 0.205 | 2.141 | 8.892 | 23.633 | 2470 |
| Lazy storage reads | 10740 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12930 |
| Residency locks | 10740 | 0.000 | 0.042 | 0.000 | 0.004 | 1.597 | 5.274 | 13.444 | 2470 |
| IO pinning | 10740 | 0.000 | 0.001 | 0.000 | 0.001 | 0.007 | 0.141 | 0.277 | 3612 |
| Free DM in MiB | 10740 | 240.328 | 522.921 | 510.781 | 625.359 | 729.688 | 820.703 | 820.797 | 2764 |
| Largest free DM in MiB | 10740 | 3.812 | 69.889 | 37.234 | 394.000 | 418.000 | 418.000 | 418.000 | 2390 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 297 | 1.383 |
| Evictions | 69 | 0.321 |
| Reuploads | 2 | 0.009 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 1 | 0.005 |

Cumulative time in read calls 0.00 ms, write calls 737.74 ms, shader compilation 5382.77 ms.

### Draws >= 4000 (possibly discontinuous)

Presents 2191–2915 cover 371 intervals. Guest requests per second averaged 43.161, queue returns 42.664 and observed displays 42.694.

Guest modes 371 × 60Hz/1. Observed refresh intervals by length in vblanks were 257 × 1, 105 × 2, 5 × 3, 3 × 4, 1 × 5+.

Reported drops 242. Missed deadlines 114 across 371 comparable intervals. Extra held refreshes 150.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 371 | 15.854 | 23.422 | 16.694 | 33.385 | 66.694 | 451.263 | 451.263 | 2746 |
| Guest requests | 371 | 17.093 | 23.169 | 21.107 | 27.347 | 45.927 | 452.732 | 452.732 | 2747 |
| Queue returns | 371 | 11.716 | 23.439 | 20.609 | 30.021 | 50.494 | 456.164 | 456.164 | 2746 |
| Request to display | 371 | 27.036 | 39.168 | 37.321 | 46.253 | 78.308 | 468.189 | 468.189 | 2746 |
| Draws | 371 | 4000 | 4267.054 | 4216 | 4660 | 4814 | 5028 | 5028 | 2747 |
| Passes | 371 | 100 | 125.849 | 119 | 150 | 155 | 158 | 158 | 2757 |
| Macros | 371 | 54762 | 62595.615 | 62474 | 68370 | 70794 | 73516 | 73516 | 2747 |
| Compute dispatches | 371 | 131 | 145.539 | 145 | 158 | 162 | 163 | 163 | 2700 |
| Guest wall | 371 | 2.997 | 7.277 | 7.175 | 11.186 | 16.234 | 20.986 | 20.986 | 2399 |
| Request to vertex | 371 | 4.193 | 6.916 | 6.866 | 8.475 | 8.789 | 9.911 | 9.911 | 2755 |
| Vertex to snapshot | 371 | 6.110 | 9.239 | 7.108 | 9.546 | 37.492 | 440.284 | 440.284 | 2746 |
| Snapshot to guest exit | 371 | 0.008 | 0.013 | 0.013 | 0.018 | 0.025 | 0.042 | 0.042 | 2227 |
| Producer cycle | 371 | 17.237 | 23.445 | 21.330 | 29.291 | 50.163 | 456.070 | 456.070 | 2746 |
| Guest JIT sum | 371 | 57.563 | 83.221 | 81.185 | 110.327 | 136.827 | 195.884 | 195.884 | 2799 |
| Guest scheduler waits | 371 | 1.198 | 38.266 | 21.289 | 130.607 | 182.955 | 222.511 | 222.511 | 2819 |
| Stage 1 active | 371 | 8.484 | 9.766 | 9.759 | 10.746 | 11.125 | 11.336 | 11.336 | 2243 |
| Vertex | 371 | 1.666 | 4.207 | 2.207 | 3.840 | 30.630 | 435.957 | 435.957 | 2746 |
| Resolve | 371 | 4.003 | 5.038 | 4.801 | 6.455 | 7.058 | 8.879 | 8.879 | 2273 |
| Vertex and resolve | 371 | 6.115 | 9.246 | 7.114 | 9.550 | 37.752 | 440.289 | 440.289 | 2746 |
| Record | 371 | 2.467 | 2.983 | 2.946 | 3.433 | 3.696 | 3.908 | 3.908 | 2787 |
| Worker span | 371 | 2.026 | 2.488 | 2.450 | 2.928 | 3.178 | 3.384 | 3.384 | 2787 |
| Primary | 371 | 2.026 | 2.488 | 2.450 | 2.928 | 3.178 | 3.384 | 3.384 | 2787 |
| GPU primary | 371 | 10.465 | 11.166 | 11.170 | 11.653 | 11.822 | 12.011 | 12.011 | 2888 |
| Next parse overlap | 371 | 0.000 | 0.308 | 0.033 | 1.488 | 1.783 | 1.992 | 1.992 | 2299 |
| CPU path | 371 | 20.060 | 26.446 | 24.340 | 32.871 | 53.441 | 459.140 | 459.140 | 2746 |
| CPU exposed | 371 | 16.783 | 23.478 | 21.475 | 30.209 | 50.502 | 456.159 | 456.159 | 2746 |
| First queued relative to window | 371 | -0.137 | 2.336 | 2.007 | 5.832 | 10.149 | 16.407 | 16.407 | 2399 |
| Shader compilation | 371 | 0.000 | 0.334 | 0.000 | 1.264 | 7.723 | 47.705 | 47.705 | 2746 |
| Swap reads | 371 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 2915 |
| Swap writes | 371 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 2915 |
| Guest faults | 371 | 0.000 | 0.372 | 0.054 | 2.247 | 4.496 | 8.548 | 8.548 | 2239 |
| Lazy storage reads | 371 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 2915 |
| Residency locks | 371 | 0.000 | 0.171 | 0.001 | 1.493 | 3.685 | 5.326 | 5.326 | 2239 |
| IO pinning | 371 | 0.000 | 0.007 | 0.000 | 0.045 | 0.162 | 0.183 | 0.183 | 2794 |
| Free DM in MiB | 371 | 398.625 | 561.630 | 487.703 | 816.703 | 820.797 | 820.797 | 820.797 | 2764 |
| Largest free DM in MiB | 371 | 356.109 | 404.097 | 414.000 | 418.000 | 418.000 | 418.000 | 418.000 | 2388 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 58 | 6.748 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 123.94 ms.

## Workload C · Town manual gameplay, direct5

Build `d8437260714808b6b731bc7639fdbe86be9aaae43000e527598ef4ee029a6a06`

Input `DualSense, no scripted movement`

### Entire range

Presents 2401–3510 cover 1110 intervals. Guest requests per second averaged 44.709, queue returns 44.713 and observed displays 44.713.

Guest modes 1110 × 60Hz/1. Observed refresh intervals by length in vblanks were 813 × 1, 273 × 2, 14 × 3, 3 × 4, 7 × 5+.

Reported drops 611. Missed deadlines 297 across 1110 comparable intervals. Extra held refreshes 378.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 1110 | 16.618 | 22.365 | 16.695 | 33.387 | 50.100 | 250.261 | 450.447 | 2687 |
| Guest requests | 1110 | 15.762 | 22.367 | 20.513 | 27.948 | 52.458 | 237.210 | 444.855 | 2688 |
| Queue returns | 1110 | 14.541 | 22.365 | 19.154 | 30.115 | 53.250 | 236.437 | 447.570 | 2687 |
| Request to display | 1110 | 24.238 | 36.690 | 35.365 | 44.135 | 69.148 | 254.213 | 466.138 | 2687 |
| Draws | 1110 | 3229 | 4075.473 | 4022.500 | 4589 | 4899 | 4985 | 4994 | 2426 |
| Passes | 1110 | 100 | 117.595 | 114.000 | 148 | 156 | 164 | 166 | 3500 |
| Macros | 1110 | 48777 | 59250.091 | 59592.000 | 66762 | 70716 | 71672 | 71847 | 2426 |
| Compute dispatches | 1110 | 116 | 129.951 | 130.000 | 149 | 152 | 153 | 153 | 2501 |
| Guest wall | 1110 | 2.929 | 8.134 | 7.888 | 11.900 | 20.805 | 30.863 | 33.393 | 3483 |
| Request to vertex | 1110 | 0.071 | 6.184 | 6.143 | 7.529 | 8.292 | 9.041 | 9.103 | 2695 |
| Vertex to snapshot | 1110 | 5.018 | 8.033 | 6.332 | 8.909 | 41.661 | 224.754 | 432.414 | 2687 |
| Snapshot to guest exit | 1110 | 0.008 | 0.014 | 0.013 | 0.019 | 0.027 | 0.038 | 0.427 | 3012 |
| Producer cycle | 1110 | 15.616 | 22.365 | 20.401 | 29.866 | 56.011 | 242.375 | 447.329 | 2687 |
| Guest JIT sum | 1110 | 9.560 | 82.323 | 78.729 | 110.730 | 156.652 | 290.139 | 475.941 | 2687 |
| Guest scheduler waits | 1110 | 0.020 | 41.482 | 21.296 | 167.649 | 293.527 | 486.123 | 517.171 | 3444 |
| Stage 1 active | 1110 | 7.019 | 9.070 | 9.073 | 10.223 | 10.750 | 11.460 | 11.617 | 2450 |
| Vertex | 1110 | 2.129 | 4.418 | 2.897 | 3.854 | 35.789 | 221.795 | 428.871 | 2687 |
| Resolve | 1110 | 2.595 | 3.621 | 3.324 | 4.962 | 7.481 | 18.550 | 52.164 | 2609 |
| Vertex and resolve | 1110 | 5.024 | 8.039 | 6.337 | 8.913 | 41.665 | 224.758 | 432.418 | 2687 |
| Record | 1110 | 2.178 | 2.919 | 2.890 | 3.338 | 3.506 | 3.643 | 14.131 | 2940 |
| Worker span | 1110 | 1.785 | 2.414 | 2.387 | 2.807 | 2.971 | 3.082 | 13.669 | 2940 |
| Primary | 1110 | 1.785 | 2.414 | 2.387 | 2.807 | 2.971 | 3.082 | 13.669 | 2940 |
| GPU primary | 1110 | 10.029 | 10.948 | 10.912 | 11.667 | 11.920 | 12.047 | 12.076 | 2530 |
| Next parse overlap | 1110 | 0.000 | 0.154 | 0.000 | 1.213 | 1.575 | 1.781 | 8.512 | 2940 |
| CPU path | 1110 | 18.249 | 25.301 | 23.357 | 32.638 | 58.962 | 245.292 | 450.402 | 2687 |
| CPU exposed | 1110 | 14.536 | 22.365 | 20.411 | 29.863 | 56.031 | 242.426 | 447.597 | 2687 |
| First queued relative to window | 1110 | -0.116 | 3.328 | 3.124 | 7.008 | 15.711 | 24.717 | 27.521 | 3483 |
| Shader compilation | 1110 | 0.000 | 0.453 | 0.000 | 0.000 | 10.575 | 49.857 | 99.385 | 2694 |
| Swap reads | 1110 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3510 |
| Swap writes | 1110 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3510 |
| Guest faults | 1110 | 0.000 | 0.483 | 0.088 | 2.305 | 4.705 | 10.566 | 25.485 | 2997 |
| Lazy storage reads | 1110 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3510 |
| Residency locks | 1110 | 0.000 | 0.240 | 0.002 | 1.765 | 3.120 | 7.315 | 11.632 | 2997 |
| IO pinning | 1110 | 0.000 | 0.006 | 0.000 | 0.037 | 0.124 | 0.222 | 0.735 | 3431 |
| Free DM in MiB | 1110 | 449.594 | 736.237 | 717.500 | 1200.594 | 1317.016 | 1345.234 | 1345.234 | 2402 |
| Largest free DM in MiB | 1110 | 398.000 | 529.721 | 398.000 | 1146.000 | 1262.000 | 1290.000 | 1290.000 | 2402 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 89 | 3.585 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 502.69 ms.

### Draws >= 4000 (possibly discontinuous)

Presents 2401–3490 cover 625 intervals. Guest requests per second averaged 42.944, queue returns 42.394 and observed displays 41.718.

Guest modes 625 × 60Hz/1. Observed refresh intervals by length in vblanks were 426 × 1, 181 × 2, 9 × 3, 2 × 4, 7 × 5+.

Reported drops 395. Missed deadlines 199 across 625 comparable intervals. Extra held refreshes 273.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 625 | 16.625 | 23.970 | 16.699 | 33.392 | 83.398 | 450.447 | 450.447 | 2687 |
| Guest requests | 625 | 16.067 | 23.286 | 20.781 | 28.183 | 67.230 | 444.855 | 444.855 | 2688 |
| Queue returns | 625 | 16.582 | 23.588 | 20.084 | 30.487 | 75.053 | 447.570 | 447.570 | 2687 |
| Request to display | 625 | 24.616 | 38.413 | 36.286 | 45.347 | 98.751 | 466.138 | 466.138 | 2687 |
| Draws | 625 | 4001 | 4281.381 | 4255 | 4659 | 4909 | 4994 | 4994 | 2426 |
| Passes | 625 | 100 | 114.397 | 113 | 133 | 147 | 150 | 150 | 3490 |
| Macros | 625 | 55158 | 62232.024 | 61493 | 67973 | 71368 | 71847 | 71847 | 2426 |
| Compute dispatches | 625 | 116 | 132.229 | 134 | 151 | 152 | 153 | 153 | 2501 |
| Guest wall | 625 | 2.929 | 8.162 | 8.041 | 11.627 | 16.268 | 26.245 | 26.245 | 3434 |
| Request to vertex | 625 | 4.599 | 6.443 | 6.367 | 7.719 | 8.636 | 9.103 | 9.103 | 2695 |
| Vertex to snapshot | 625 | 5.510 | 9.200 | 6.624 | 12.860 | 62.382 | 432.414 | 432.414 | 2687 |
| Snapshot to guest exit | 625 | 0.008 | 0.014 | 0.013 | 0.019 | 0.027 | 0.034 | 0.034 | 2636 |
| Producer cycle | 625 | 17.066 | 23.820 | 21.137 | 33.060 | 75.230 | 447.329 | 447.329 | 2687 |
| Guest JIT sum | 625 | 12.251 | 87.168 | 84.194 | 112.034 | 159.573 | 475.941 | 475.941 | 2687 |
| Guest scheduler waits | 625 | 0.069 | 36.889 | 25.972 | 95.614 | 195.983 | 472.051 | 472.051 | 3466 |
| Stage 1 active | 625 | 8.163 | 9.474 | 9.448 | 10.445 | 11.040 | 11.617 | 11.617 | 2450 |
| Vertex | 625 | 2.562 | 5.402 | 3.087 | 8.269 | 47.615 | 428.871 | 428.871 | 2687 |
| Resolve | 625 | 2.793 | 3.804 | 3.480 | 5.029 | 7.481 | 52.164 | 52.164 | 2609 |
| Vertex and resolve | 625 | 5.514 | 9.206 | 6.630 | 12.863 | 62.388 | 432.418 | 432.418 | 2687 |
| Record | 625 | 2.360 | 2.966 | 2.953 | 3.386 | 3.515 | 3.643 | 3.643 | 3314 |
| Worker span | 625 | 1.935 | 2.451 | 2.431 | 2.864 | 2.984 | 3.082 | 3.082 | 3314 |
| Primary | 625 | 1.935 | 2.451 | 2.431 | 2.864 | 2.984 | 3.082 | 3.082 | 3314 |
| GPU primary | 625 | 10.287 | 11.055 | 10.999 | 11.773 | 11.981 | 12.076 | 12.076 | 2530 |
| Next parse overlap | 625 | 0.000 | 0.230 | 0.023 | 1.332 | 1.606 | 1.781 | 1.781 | 2626 |
| CPU path | 625 | 20.023 | 26.802 | 24.215 | 36.055 | 78.055 | 450.402 | 450.402 | 2687 |
| CPU exposed | 625 | 17.170 | 23.832 | 21.210 | 33.120 | 75.068 | 447.597 | 447.597 | 2687 |
| First queued relative to window | 625 | 0.008 | 3.116 | 3.006 | 6.069 | 9.958 | 23.155 | 23.155 | 3434 |
| Shader compilation | 625 | 0.000 | 0.614 | 0.000 | 1.628 | 10.653 | 99.385 | 99.385 | 2694 |
| Swap reads | 625 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3490 |
| Swap writes | 625 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3490 |
| Guest faults | 625 | 0.000 | 0.484 | 0.111 | 2.587 | 6.312 | 10.566 | 10.566 | 2790 |
| Lazy storage reads | 625 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3490 |
| Residency locks | 625 | 0.000 | 0.228 | 0.003 | 1.765 | 3.167 | 7.315 | 7.315 | 2790 |
| IO pinning | 625 | 0.000 | 0.008 | 0.000 | 0.042 | 0.131 | 0.735 | 0.735 | 3431 |
| Free DM in MiB | 625 | 449.594 | 773.160 | 734.312 | 1258.922 | 1329.172 | 1345.234 | 1345.234 | 2402 |
| Largest free DM in MiB | 625 | 398.000 | 623.942 | 406.000 | 1206.000 | 1274.000 | 1290.000 | 1290.000 | 2402 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 57 | 3.917 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 383.58 ms.

## Workload C · Town manual gameplay, direct6

Build `558175472dbaaf0c81c68e586f6fca6a9c46dff3aac0c4e173b180d5b481a811`

Input `DualSense, no scripted movement`

### Entire range

Presents 1891–4473 cover 2583 intervals. Guest requests per second averaged 48.878, queue returns 48.873 and observed displays 48.887.

Guest modes 2583 × 60Hz/1. Observed refresh intervals by length in vblanks were 2038 × 1, 526 × 2, 14 × 3, 3 × 4, 2 × 5+.

Reported drops 1142. Missed deadlines 545 across 2583 comparable intervals. Extra held refreshes 584.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 2583 | 16.602 | 20.455 | 16.691 | 33.374 | 33.410 | 66.781 | 300.308 | 3381 |
| Guest requests | 2583 | 15.683 | 20.459 | 19.774 | 23.739 | 33.771 | 73.048 | 294.078 | 3382 |
| Queue returns | 2583 | 15.764 | 20.461 | 18.047 | 29.392 | 33.142 | 74.865 | 295.791 | 3381 |
| Request to display | 2583 | 23.476 | 36.145 | 35.859 | 43.726 | 47.856 | 90.251 | 314.901 | 3381 |
| Draws | 2583 | 2218 | 3945.286 | 3950 | 4574 | 4583 | 4646 | 4869 | 3386 |
| Passes | 2583 | 98 | 124.902 | 121 | 150 | 159 | 160 | 165 | 4460 |
| Macros | 2583 | 37779 | 57892.631 | 58464 | 65240 | 65795 | 68058 | 71555 | 3386 |
| Compute dispatches | 2583 | 112 | 122.701 | 122 | 142 | 147 | 152 | 153 | 4458 |
| Guest wall | 2583 | 2.567 | 7.699 | 7.525 | 10.778 | 18.330 | 23.573 | 28.704 | 1910 |
| Request to vertex | 2583 | 3.782 | 6.106 | 6.042 | 7.365 | 8.054 | 8.690 | 9.085 | 1898 |
| Vertex to snapshot | 2583 | 4.378 | 6.639 | 6.116 | 7.818 | 16.500 | 61.267 | 282.474 | 3381 |
| Snapshot to guest exit | 2583 | 0.008 | 0.013 | 0.013 | 0.018 | 0.023 | 0.035 | 0.081 | 4364 |
| Producer cycle | 2583 | 14.496 | 20.458 | 19.861 | 23.711 | 35.243 | 74.723 | 295.611 | 3381 |
| Guest JIT sum | 2583 | 9.526 | 76.774 | 75.164 | 98.002 | 129.069 | 165.083 | 225.287 | 3474 |
| Guest scheduler waits | 2583 | 0.000 | 23.230 | 16.685 | 70.675 | 130.890 | 275.619 | 386.168 | 3431 |
| Stage 1 active | 2583 | 5.510 | 8.792 | 8.805 | 9.934 | 10.286 | 10.647 | 10.734 | 2786 |
| Vertex | 2583 | 1.555 | 3.199 | 2.829 | 3.512 | 10.763 | 57.544 | 279.225 | 3381 |
| Resolve | 2583 | 2.544 | 3.445 | 3.214 | 4.718 | 5.124 | 13.286 | 18.320 | 3447 |
| Vertex and resolve | 2583 | 4.383 | 6.645 | 6.121 | 7.824 | 16.509 | 61.276 | 282.478 | 3381 |
| Record | 2583 | 1.933 | 2.828 | 2.808 | 3.205 | 3.369 | 3.588 | 13.919 | 4300 |
| Worker span | 2583 | 1.596 | 2.352 | 2.331 | 2.704 | 2.853 | 3.011 | 13.461 | 4300 |
| Primary | 2583 | 1.596 | 2.352 | 2.331 | 2.704 | 2.853 | 3.011 | 13.461 | 4300 |
| GPU primary | 2583 | 10.494 | 11.411 | 11.434 | 11.934 | 12.068 | 12.260 | 12.599 | 2210 |
| Next parse overlap | 2583 | 0.000 | 0.113 | 0.000 | 1.015 | 1.486 | 1.859 | 7.736 | 4300 |
| CPU path | 2583 | 17.142 | 23.303 | 22.674 | 26.687 | 38.128 | 78.007 | 298.448 | 3381 |
| CPU exposed | 2583 | 14.768 | 20.457 | 19.840 | 23.702 | 35.258 | 74.858 | 295.803 | 3381 |
| First queued relative to window | 2583 | -0.169 | 3.181 | 3.000 | 6.247 | 14.326 | 18.619 | 23.441 | 1910 |
| Shader compilation | 2583 | 0.000 | 0.097 | 0.000 | 0.000 | 2.916 | 15.718 | 40.779 | 3381 |
| Swap reads | 2583 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 4473 |
| Swap writes | 2583 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 4473 |
| Guest faults | 2583 | 0.000 | 0.419 | 0.028 | 2.263 | 5.861 | 19.738 | 29.058 | 3447 |
| Lazy storage reads | 2583 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 4473 |
| Residency locks | 2583 | 0.000 | 0.227 | 0.001 | 1.821 | 3.540 | 10.486 | 16.933 | 3725 |
| IO pinning | 2583 | 0.000 | 0.002 | 0.000 | 0.004 | 0.047 | 0.127 | 1.479 | 3418 |
| Free DM in MiB | 2583 | 446.719 | 819.983 | 846.234 | 1043.219 | 1049.547 | 1053.516 | 1053.516 | 3375 |
| Largest free DM in MiB | 2583 | 422.000 | 422.338 | 422.000 | 424.000 | 424.000 | 460.000 | 464.000 | 1891 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 92 | 1.741 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 250.24 ms.

### Draws >= 4000 (possibly discontinuous)

Presents 1891–4354 cover 1256 intervals. Guest requests per second averaged 48.813, queue returns 47.620 and observed displays 47.830.

Guest modes 1256 × 60Hz/1. Observed refresh intervals by length in vblanks were 964 × 1, 284 × 2, 5 × 3, 1 × 4, 2 × 5+.

Reported drops 631. Missed deadlines 292 across 1256 comparable intervals. Extra held refreshes 318.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 1256 | 16.602 | 20.907 | 16.694 | 33.375 | 33.410 | 83.430 | 300.308 | 3381 |
| Guest requests | 1256 | 15.683 | 20.486 | 19.842 | 23.441 | 33.262 | 75.662 | 294.078 | 3382 |
| Queue returns | 1256 | 15.764 | 20.999 | 18.521 | 29.642 | 34.188 | 78.970 | 295.791 | 3381 |
| Request to display | 1256 | 26.128 | 37.079 | 36.593 | 44.504 | 48.888 | 91.279 | 314.901 | 3381 |
| Draws | 1256 | 4000 | 4214.955 | 4151.000 | 4578 | 4586 | 4666 | 4869 | 3386 |
| Passes | 1256 | 99 | 113.540 | 109.000 | 143 | 146 | 146 | 148 | 3388 |
| Macros | 1256 | 57548 | 61424.679 | 61386.500 | 65472 | 66270 | 68248 | 71555 | 3386 |
| Compute dispatches | 1256 | 112 | 120.082 | 116.000 | 142 | 146 | 148 | 148 | 3450 |
| Guest wall | 1256 | 3.062 | 7.396 | 7.317 | 10.361 | 13.710 | 22.915 | 28.704 | 1910 |
| Request to vertex | 1256 | 4.295 | 6.443 | 6.386 | 7.613 | 8.190 | 8.849 | 9.085 | 1898 |
| Vertex to snapshot | 1256 | 5.278 | 7.035 | 6.355 | 8.092 | 17.504 | 63.382 | 282.474 | 3381 |
| Snapshot to guest exit | 1256 | 0.008 | 0.013 | 0.013 | 0.018 | 0.023 | 0.035 | 0.043 | 3114 |
| Producer cycle | 1256 | 15.836 | 20.888 | 20.227 | 23.718 | 34.232 | 78.831 | 295.611 | 3381 |
| Guest JIT sum | 1256 | 9.526 | 77.285 | 76.310 | 95.202 | 124.828 | 169.311 | 225.287 | 3474 |
| Guest scheduler waits | 1256 | 0.000 | 21.157 | 15.259 | 56.819 | 134.424 | 275.619 | 386.168 | 3431 |
| Stage 1 active | 1256 | 8.252 | 9.335 | 9.331 | 10.104 | 10.432 | 10.665 | 10.734 | 2786 |
| Vertex | 1256 | 2.354 | 3.514 | 2.995 | 3.574 | 11.813 | 59.831 | 279.225 | 3381 |
| Resolve | 1256 | 2.603 | 3.527 | 3.296 | 4.798 | 5.242 | 16.658 | 18.320 | 3447 |
| Vertex and resolve | 1256 | 5.282 | 7.040 | 6.360 | 8.096 | 17.511 | 63.387 | 282.478 | 3381 |
| Record | 1256 | 2.426 | 2.871 | 2.839 | 3.276 | 3.460 | 3.588 | 3.687 | 2178 |
| Worker span | 1256 | 1.985 | 2.381 | 2.345 | 2.773 | 2.916 | 3.011 | 3.023 | 1954 |
| Primary | 1256 | 1.985 | 2.381 | 2.345 | 2.773 | 2.916 | 3.011 | 3.023 | 1954 |
| GPU primary | 1256 | 10.802 | 11.502 | 11.515 | 11.980 | 12.096 | 12.303 | 12.599 | 2210 |
| Next parse overlap | 1256 | 0.000 | 0.198 | 0.022 | 1.240 | 1.628 | 1.859 | 1.897 | 2762 |
| CPU path | 1256 | 18.529 | 23.776 | 23.068 | 26.725 | 37.201 | 82.075 | 298.448 | 3381 |
| CPU exposed | 1256 | 15.666 | 20.906 | 20.277 | 23.727 | 34.571 | 78.960 | 295.803 | 3381 |
| First queued relative to window | 1256 | 0.060 | 2.598 | 2.432 | 5.376 | 8.226 | 18.619 | 23.441 | 1910 |
| Shader compilation | 1256 | 0.000 | 0.141 | 0.000 | 0.000 | 3.948 | 21.858 | 40.779 | 3381 |
| Swap reads | 1256 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 4354 |
| Swap writes | 1256 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 4354 |
| Guest faults | 1256 | 0.000 | 0.424 | 0.033 | 2.304 | 5.231 | 19.738 | 29.058 | 3447 |
| Lazy storage reads | 1256 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 4354 |
| Residency locks | 1256 | 0.000 | 0.224 | 0.001 | 1.821 | 3.040 | 5.217 | 12.850 | 3040 |
| IO pinning | 1256 | 0.000 | 0.003 | 0.000 | 0.003 | 0.070 | 0.128 | 1.479 | 3418 |
| Free DM in MiB | 1256 | 446.719 | 814.371 | 846.461 | 1043.656 | 1047.750 | 1053.516 | 1053.516 | 3375 |
| Largest free DM in MiB | 1256 | 422.000 | 422.497 | 422.000 | 424.000 | 432.000 | 460.000 | 464.000 | 1891 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 22 | 0.855 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 177.18 ms.
