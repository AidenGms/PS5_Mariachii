# PS5 Pro gameplay measurements

Intervals use the preceding present as their anchor. A selected subset keeps each original interval. A dash indicates missing evidence. A partial set of displayed intervals has no whole-route display rate.

A missed deadline means the display held a frame longer than the stable guest interval allowed. A change in guest mode is excluded from that count. Reported drops are the emulator’s separate counter. The held refresh count measures extra display time. It cannot identify different presents with identical pixels.

Times use milliseconds unless marked otherwise. P95, P99 and P99.9 are nearest ranks from per-frame data. The CPU path is elapsed time from the earlier of guest exit and the first submission to host queue submission return. JIT, scheduler, compiler and memory totals can include concurrent threads. The GPU timestamps bracket the primary command buffer. Preceding uploads are outside that interval. Memory gauges are sampled. Diagnostics and burst captures follow the timed route.

## Workload C · Town direct load

Build `9922f9931575851a0a92f2a6a1dc2886e9b981017d1e85938dc94045b25ccf51`

Input `motion --cycles 24 --route arcs`

96 acknowledged legs over 192.701 s. Boundary margins were 4.49 ms before the anchor and 54.13 ms after the last complete request. Input log SHA-256 `5bdb6371da54072035a95f3efaa8438548047dffb81dc899f1dc2cf84be0b5a4`.

### Entire range

Presents 3865–13037 cover 9173 intervals. Guest requests per second averaged 47.617, queue returns 47.616 and observed displays 47.619.

Guest modes 9173 × 60Hz/1. Observed refresh intervals by length in vblanks were 6821 × 1, 2331 × 2, 21 × 3.

Reported drops 5011. Missed deadlines 2352 across 9173 comparable intervals. Extra held refreshes 2373.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 9173 | 16.104 | 21.000 | 16.695 | 33.375 | 33.398 | 50.062 | 50.084 | 5539 |
| Guest requests | 9173 | 14.679 | 21.001 | 20.556 | 24.093 | 35.663 | 37.738 | 39.572 | 12826 |
| Queue returns | 9173 | 10.292 | 21.001 | 19.099 | 29.518 | 33.498 | 36.670 | 39.820 | 6316 |
| Request to display | 9173 | 26.291 | 37.270 | 37.328 | 45.164 | 47.063 | 49.190 | 55.775 | 4873 |
| Draws | 9173 | 3851 | 4404.229 | 4357 | 4843 | 4914 | 4946 | 4963 | 7697 |
| Passes | 9173 | 101 | 137.704 | 138 | 175 | 181 | 190 | 194 | 7795 |
| Macros | 9173 | 55616 | 63552.438 | 63292 | 70265 | 70973 | 71542 | 72520 | 10305 |
| Compute dispatches | 9173 | 108 | 125.168 | 126 | 132 | 135 | 136 | 137 | 10375 |
| Guest wall | 9173 | 3.002 | 6.793 | 6.402 | 9.389 | 21.917 | 22.958 | 23.624 | 9105 |
| Guest JIT sum | 9173 | 9.852 | 76.197 | 75.462 | 96.426 | 136.985 | 146.896 | 160.440 | 7233 |
| Guest scheduler waits | 9173 | 0.000 | 15.330 | 13.430 | 33.313 | 47.829 | 69.554 | 92.094 | 4892 |
| Stage 1 active | 9173 | 8.370 | 10.233 | 10.209 | 11.221 | 11.623 | 11.970 | 14.162 | 3879 |
| Vertex | 9173 | 1.572 | 2.264 | 2.196 | 2.812 | 3.263 | 3.717 | 13.088 | 3873 |
| Resolve | 9173 | 3.672 | 4.969 | 4.723 | 6.395 | 6.646 | 7.072 | 17.473 | 4873 |
| Record | 9173 | 2.370 | 2.922 | 2.882 | 3.374 | 3.513 | 3.720 | 3.820 | 8329 |
| Worker span | 9173 | 1.935 | 2.429 | 2.389 | 2.851 | 2.983 | 3.118 | 3.235 | 8329 |
| Primary | 9173 | 1.935 | 2.429 | 2.389 | 2.851 | 2.983 | 3.118 | 3.235 | 8329 |
| GPU primary | 9173 | 10.071 | 11.175 | 11.179 | 11.738 | 11.903 | 12.050 | 12.234 | 10769 |
| Next parse overlap | 9173 | 0.000 | 0.523 | 0.090 | 1.599 | 1.820 | 2.031 | 2.200 | 12225 |
| CPU path | 9173 | 18.903 | 23.938 | 23.411 | 27.448 | 38.427 | 40.760 | 41.869 | 8281 |
| CPU exposed | 9173 | 16.036 | 21.001 | 20.497 | 24.522 | 35.316 | 37.561 | 38.854 | 9369 |
| First queued relative to window | 9173 | -0.033 | 1.619 | 0.937 | 3.800 | 16.525 | 17.425 | 18.158 | 8351 |
| Shader compilation | 9173 | 0.000 | 0.061 | 0.000 | 0.000 | 0.000 | 2.156 | 155.669 | 7359 |
| Swap reads | 9173 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 13037 |
| Swap writes | 9173 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 13037 |
| Guest faults | 9173 | 0.000 | 0.004 | 0.000 | 0.000 | 0.071 | 1.015 | 3.644 | 3879 |
| Lazy storage reads | 9173 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 13037 |
| Residency locks | 9173 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.003 | 0.173 | 3975 |
| IO pinning | 9173 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.062 | 0.074 | 9341 |
| Free DM in MiB | 9173 | 1247.938 | 1302.275 | 1292.953 | 1364.812 | 1437.734 | 1482.141 | 1482.188 | 3871 |
| Largest free DM in MiB | 9173 | 478.000 | 478.000 | 478.000 | 478.000 | 478.000 | 478.000 | 478.000 | 13037 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 117 | 0.607 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 561.40 ms.

## Workload C · Town direct load

Build `e6bb7c87aa49d67a5bd1242c80435c5a87cb6fcbf19626146073a1a1661d20b8`

Input `motion --cycles 24 --route arcs`

96 acknowledged legs over 192.727 s. Boundary margins were 12.46 ms before the anchor and 35.19 ms after the last complete request. Input log SHA-256 `c91284ec697ae3e93e7c56a3fdbe9622c76dddc7b389f2d6e94f3dd6d19ce005`.

### Entire range

Presents 2551–11677 cover 9127 intervals. Guest requests per second averaged 47.369, queue returns 47.370 and observed displays 47.370.

Guest modes 9127 × 60Hz/1. Observed refresh intervals by length in vblanks were 6767 × 1, 2331 × 2, 17 × 3, 7 × 4, 5 × 5+.

Reported drops 4998. Missed deadlines 2360 across 9127 comparable intervals. Extra held refreshes 2422.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 9127 | 16.555 | 21.111 | 16.695 | 33.374 | 33.398 | 66.728 | 283.668 | 3179 |
| Guest requests | 9127 | 15.455 | 21.111 | 20.552 | 24.040 | 35.933 | 59.735 | 283.701 | 3180 |
| Queue returns | 9127 | 10.539 | 21.111 | 19.096 | 29.664 | 34.168 | 60.559 | 282.122 | 3179 |
| Request to display | 9127 | 26.561 | 37.614 | 37.578 | 45.315 | 47.117 | 81.016 | 308.083 | 3179 |
| Draws | 9127 | 4002 | 4430.190 | 4373 | 4855 | 4922 | 4940 | 4968 | 11138 |
| Passes | 9127 | 101 | 145.836 | 148 | 189 | 197 | 205 | 215 | 10212 |
| Macros | 9127 | 55890 | 63723.133 | 63408 | 70348 | 71008 | 71642 | 72236 | 7394 |
| Compute dispatches | 9127 | 108 | 126.955 | 128 | 133 | 135 | 136 | 137 | 10197 |
| Guest wall | 9127 | 2.870 | 6.700 | 6.342 | 9.180 | 21.845 | 23.107 | 24.806 | 2776 |
| Guest JIT sum | 9127 | 8.767 | 75.717 | 75.133 | 95.524 | 135.779 | 146.975 | 155.603 | 7360 |
| Guest scheduler waits | 9127 | 0.008 | 15.775 | 13.949 | 33.531 | 48.668 | 65.413 | 91.815 | 5673 |
| Stage 1 active | 9127 | 8.556 | 10.283 | 10.262 | 11.299 | 11.685 | 12.014 | 12.227 | 3234 |
| Vertex | 9127 | 1.547 | 2.404 | 2.210 | 2.845 | 3.352 | 41.426 | 264.250 | 3179 |
| Resolve | 9127 | 3.767 | 4.940 | 4.707 | 6.326 | 6.584 | 6.942 | 15.133 | 2706 |
| Record | 9127 | 2.343 | 2.895 | 2.848 | 3.365 | 3.543 | 3.764 | 14.088 | 8384 |
| Worker span | 9127 | 1.941 | 2.412 | 2.363 | 2.848 | 3.001 | 3.146 | 13.596 | 8384 |
| Primary | 9127 | 1.941 | 2.412 | 2.363 | 2.848 | 3.001 | 3.146 | 13.596 | 8384 |
| GPU primary | 9127 | 10.472 | 11.334 | 11.335 | 11.884 | 12.035 | 12.179 | 12.301 | 3391 |
| Next parse overlap | 9127 | 0.000 | 0.504 | 0.089 | 1.565 | 1.818 | 2.014 | 9.751 | 8384 |
| CPU path | 9127 | 19.457 | 24.022 | 23.454 | 26.857 | 38.831 | 63.466 | 285.584 | 3179 |
| CPU exposed | 9127 | 15.041 | 21.111 | 20.572 | 24.011 | 35.674 | 60.609 | 282.570 | 3179 |
| First queued relative to window | 9127 | 0.042 | 1.563 | 0.892 | 3.689 | 16.550 | 17.746 | 19.811 | 2553 |
| Shader compilation | 9127 | 0.000 | 0.009 | 0.000 | 0.000 | 0.000 | 3.082 | 13.129 | 3179 |
| Swap reads | 9127 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 11677 |
| Swap writes | 9127 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 11677 |
| Guest faults | 9127 | 0.000 | 0.051 | 0.000 | 0.054 | 1.694 | 8.392 | 13.921 | 3365 |
| Lazy storage reads | 9127 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 11677 |
| Residency locks | 9127 | 0.000 | 0.030 | 0.000 | 0.001 | 1.285 | 5.004 | 7.705 | 3018 |
| IO pinning | 9127 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.061 | 0.095 | 2582 |
| Free DM in MiB | 9127 | 758.281 | 1173.159 | 1186.359 | 1228.359 | 1232.625 | 1239.078 | 1241.156 | 3668 |
| Largest free DM in MiB | 9127 | 482.000 | 482.000 | 482.000 | 482.000 | 482.000 | 482.000 | 482.000 | 11677 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 100 | 0.519 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 81.22 ms.

## Workload C · Town direct load

Build `2b80d4ca80e7d08043a5af32c7418e89315f4cb50cb6273652b061e6498572f9`

Input `motion --cycles 24 --route arcs`

96 acknowledged legs over 192.741 s. Boundary margins were 17.30 ms before the anchor and 43.20 ms after the last complete request. Input log SHA-256 `9833547b798c291b24e1f9ffb6b21e01286f40f1153cb8c35c5899523411b1ef`.

### Entire range

Presents 2733–11843 cover 9111 intervals. Guest requests per second averaged 47.285, queue returns 47.286 and observed displays —.

Guest modes 9111 × 60Hz/1. Observed refresh intervals by length in vblanks were 6729 × 1, 2339 × 2, 31 × 3, 3 × 4, 3 × 5+.

Reported drops 5037. Missed deadlines 2376 across 9105 comparable intervals. Extra held refreshes 2436.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 9105 | 15.752 | 21.137 | 16.695 | 33.377 | 33.402 | 50.090 | 300.299 | 3018 |
| Guest requests | 9111 | 15.311 | 21.148 | 20.648 | 24.271 | 35.851 | 41.012 | 291.791 | 3019 |
| Queue returns | 9111 | 10.066 | 21.148 | 19.204 | 29.653 | 33.725 | 41.459 | 291.865 | 3018 |
| Request to display | 9108 | 25.491 | 37.340 | 37.242 | 45.243 | 47.187 | 52.532 | 316.009 | 3018 |
| Draws | 9111 | 3870 | 4396.839 | 4347 | 4844 | 4907 | 4956 | 4977 | 10530 |
| Passes | 9111 | 101 | 135.326 | 133 | 173 | 181 | 191 | 196 | 11180 |
| Macros | 9111 | 54500 | 63424.250 | 63139 | 70231 | 71079 | 71969 | 72609 | 8738 |
| Compute dispatches | 9111 | 109 | 124.341 | 124 | 131 | 133 | 136 | 136 | 11580 |
| Guest wall | 9111 | 2.919 | 6.808 | 6.460 | 9.560 | 21.905 | 23.535 | 57.300 | 5945 |
| Guest JIT sum | 9111 | 8.663 | 76.903 | 76.505 | 97.051 | 136.251 | 146.847 | 220.109 | 6662 |
| Guest scheduler waits | 9111 | 0.000 | 16.062 | 14.188 | 35.235 | 51.297 | 69.974 | 88.956 | 10497 |
| Stage 1 active | 9111 | 8.340 | 10.161 | 10.126 | 11.161 | 11.555 | 11.956 | 63.817 | 5945 |
| Vertex | 9111 | 1.626 | 2.387 | 2.242 | 2.908 | 3.418 | 13.161 | 275.984 | 3018 |
| Resolve | 9111 | 3.707 | 5.012 | 4.768 | 6.465 | 6.736 | 7.116 | 17.960 | 8617 |
| Record | 9111 | 2.329 | 2.849 | 2.807 | 3.280 | 3.444 | 3.612 | 56.604 | 5944 |
| Worker span | 9111 | 1.898 | 2.345 | 2.298 | 2.753 | 2.889 | 3.011 | 56.148 | 5944 |
| Primary | 9111 | 1.898 | 2.345 | 2.298 | 2.753 | 2.889 | 3.011 | 56.148 | 5944 |
| GPU primary | 9111 | 10.528 | 11.438 | 11.442 | 12.021 | 12.181 | 12.303 | 14.507 | 3019 |
| Next parse overlap | 9111 | 0.000 | 0.470 | 0.052 | 1.507 | 1.749 | 1.937 | 55.139 | 5944 |
| CPU path | 9111 | 19.130 | 24.014 | 23.380 | 27.626 | 38.686 | 48.956 | 297.527 | 3018 |
| CPU exposed | 9111 | 16.485 | 21.148 | 20.546 | 24.813 | 35.636 | 44.956 | 294.820 | 3018 |
| First queued relative to window | 9111 | 0.007 | 1.714 | 1.039 | 3.966 | 16.613 | 17.747 | 19.736 | 4644 |
| Shader compilation | 9111 | 0.000 | 0.016 | 0.000 | 0.000 | 0.000 | 5.663 | 22.159 | 3018 |
| Swap reads | 9111 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 11843 |
| Swap writes | 9111 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 11843 |
| Guest faults | 9111 | 0.000 | 0.053 | 0.000 | 0.076 | 1.634 | 7.570 | 15.964 | 3656 |
| Lazy storage reads | 9111 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 11843 |
| Residency locks | 9111 | 0.000 | 0.029 | 0.000 | 0.001 | 1.250 | 3.893 | 9.524 | 3615 |
| IO pinning | 9111 | 0.000 | 0.000 | 0.000 | 0.000 | 0.001 | 0.070 | 0.104 | 10421 |
| Free DM in MiB | 9111 | 565.922 | 1005.954 | 1012.172 | 1068.234 | 1080.719 | 1090.531 | 1092.656 | 3719 |
| Largest free DM in MiB | 9111 | 482.000 | 482.000 | 482.000 | 482.000 | 482.000 | 482.000 | 482.000 | 11843 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 100 | 0.519 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 148.63 ms.

## Workload C · Town direct load

Build `d3f51f93838e0bca3cac09efc17ef0730ab67a667d33bb616aaaf01e474648e3`

Input `motion --cycles 24 --route arcs`

96 acknowledged legs over 193.081 s. Boundary margins were 0.98 ms before the anchor and 39.95 ms after the last complete request. Input log SHA-256 `a65540864eb882c335ff9d13987b01889ec43e81d14b9a281805085b30e62eb8`.

### Entire range

Presents 3006–12210 cover 9205 intervals. Guest requests per second averaged 47.684, queue returns 47.686 and observed displays —.

Guest modes 9205 × 60Hz/1. Observed refresh intervals by length in vblanks were 6859 × 1, 2323 × 2, 19 × 3.

Reported drops 5166. Missed deadlines 2342 across 9201 comparable intervals. Extra held refreshes 2361.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 9201 | 15.972 | 20.961 | 16.695 | 33.376 | 33.400 | 50.055 | 50.077 | 10726 |
| Guest requests | 9205 | 15.346 | 20.971 | 20.565 | 23.820 | 35.621 | 38.017 | 57.997 | 5587 |
| Queue returns | 9205 | 9.957 | 20.971 | 19.162 | 29.556 | 32.295 | 36.919 | 58.457 | 5586 |
| Request to display | 9203 | 26.257 | 37.799 | 37.775 | 45.745 | 47.494 | 51.190 | 72.923 | 5586 |
| Draws | 9205 | 3946 | 4416.342 | 4366 | 4854 | 4920 | 4945 | 4961 | 3015 |
| Passes | 9205 | 101 | 137.036 | 137 | 174 | 181 | 190 | 193 | 11153 |
| Macros | 9205 | 56708 | 63772.147 | 63486 | 70454 | 71074 | 71765 | 72308 | 8303 |
| Compute dispatches | 9205 | 107 | 125.329 | 126 | 132 | 135 | 138 | 138 | 8390 |
| Guest wall | 9205 | 2.938 | 6.713 | 6.353 | 9.303 | 21.565 | 23.161 | 32.437 | 10027 |
| Request to vertex | 9205 | 4.380 | 7.007 | 6.906 | 8.686 | 9.483 | 10.096 | 45.390 | 5586 |
| Vertex to snapshot | 9205 | 5.186 | 7.238 | 6.979 | 8.892 | 9.529 | 13.523 | 24.818 | 5774 |
| Snapshot to guest exit | 9205 | 0.007 | 0.013 | 0.012 | 0.018 | 0.024 | 0.036 | 0.051 | 11241 |
| Producer cycle | 9205 | 16.952 | 20.971 | 20.439 | 24.000 | 34.756 | 38.119 | 58.745 | 5586 |
| Guest JIT sum | 9205 | 17.979 | 76.620 | 76.221 | 90.086 | 128.117 | 141.228 | 233.310 | 5586 |
| Guest scheduler waits | 9205 | 0.304 | 16.008 | 13.360 | 33.080 | 50.689 | 82.336 | 111.962 | 3143 |
| Stage 1 active | 9205 | 8.219 | 9.802 | 9.747 | 10.717 | 11.033 | 11.286 | 48.557 | 5586 |
| Renderer queue | 9205 | 0.006 | 0.015 | 0.014 | 0.019 | 0.029 | 0.051 | 0.071 | 8824 |
| Vertex preflight | 9205 | 0.730 | 1.195 | 1.144 | 1.466 | 2.534 | 7.051 | 19.899 | 5774 |
| Geometry plan | 9205 | 0.391 | 0.565 | 0.550 | 0.728 | 0.805 | 0.865 | 0.912 | 12151 |
| Plan during resolve | 9205 | 0.000 | 0.015 | 0.000 | 0.000 | 0.567 | 0.695 | 0.822 | 7588 |
| Geometry join | 9205 | 0.000 | 0.572 | 0.569 | 0.752 | 0.831 | 0.897 | 0.945 | 6593 |
| Geometry publication | 9205 | 0.342 | 0.554 | 0.516 | 0.790 | 0.875 | 1.012 | 1.342 | 5551 |
| Resolve | 9205 | 4.458 | 6.048 | 5.798 | 7.607 | 8.129 | 9.187 | 18.571 | 4481 |
| Vertex and resolve | 9205 | 5.191 | 7.243 | 6.984 | 8.897 | 9.533 | 13.528 | 24.823 | 5774 |
| Record | 9205 | 2.309 | 2.937 | 2.889 | 3.368 | 3.552 | 3.843 | 15.135 | 5921 |
| Worker span | 9205 | 1.886 | 2.427 | 2.380 | 2.840 | 2.983 | 3.132 | 14.643 | 5921 |
| Primary | 9205 | 1.886 | 2.427 | 2.380 | 2.840 | 2.983 | 3.132 | 14.643 | 5921 |
| GPU primary | 9205 | 10.808 | 11.743 | 11.747 | 12.304 | 12.477 | 12.602 | 12.743 | 8087 |
| Next parse overlap | 9205 | 0.000 | 0.006 | 0.000 | 0.000 | 0.000 | 0.000 | 10.684 | 6078 |
| CPU path | 9205 | 19.900 | 23.924 | 23.380 | 27.238 | 37.591 | 41.626 | 61.544 | 5586 |
| CPU exposed | 9205 | 14.937 | 20.971 | 20.426 | 24.288 | 34.511 | 38.457 | 58.464 | 5586 |
| First queued relative to window | 9205 | -0.005 | 1.457 | 0.802 | 3.778 | 16.418 | 17.361 | 18.785 | 3061 |
| First queued relative to prior recording end | 9205 | -15.029 | -1.483 | -2.081 | 0.760 | 13.265 | 14.307 | 15.348 | 7426 |
| Queued wait within prior recording window | 9205 | 0.000 | 1.826 | 2.081 | 3.207 | 3.398 | 3.552 | 15.029 | 5922 |
| Request to parse completion | 9205 | 4.361 | 6.988 | 6.886 | 8.667 | 9.463 | 10.076 | 45.373 | 5586 |
| Shader compilation | 9205 | 0.000 | 0.013 | 0.000 | 0.000 | 0.000 | 2.901 | 21.731 | 3955 |
| Swap reads | 9205 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12210 |
| Swap writes | 9205 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12210 |
| Guest faults | 9205 | 0.000 | 0.049 | 0.000 | 0.080 | 1.699 | 5.618 | 18.328 | 4049 |
| Lazy storage reads | 9205 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12210 |
| Residency locks | 9205 | 0.000 | 0.028 | 0.000 | 0.001 | 1.310 | 4.051 | 6.697 | 4049 |
| IO pinning | 9205 | 0.000 | 0.000 | 0.000 | 0.000 | 0.005 | 0.084 | 0.118 | 4567 |
| Free DM in MiB | 9205 | 445.234 | 932.728 | 953.297 | 1005.938 | 1010.266 | 1010.266 | 1010.266 | 4223 |
| Largest free DM in MiB | 9205 | 412.000 | 415.356 | 412.000 | 412.000 | 556.000 | 724.000 | 748.000 | 3009 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 101 | 0.523 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 123.78 ms.

### Draws >= 4000 (possibly discontinuous)

Presents 3006–12210 cover 9165 intervals. Guest requests per second averaged 47.681, queue returns 47.682 and observed displays —.

Guest modes 9165 × 60Hz/1. Observed refresh intervals by length in vblanks were 6827 × 1, 2316 × 2, 19 × 3.

Reported drops 5151. Missed deadlines 2335 across 9162 comparable intervals. Extra held refreshes 2354.

| Measure | N | Min | Mean | Median | P95 | P99 | P99.9 | Max | Peak present |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Display | 9162 | 15.972 | 20.967 | 16.695 | 33.376 | 33.400 | 50.055 | 50.077 | 10726 |
| Guest requests | 9165 | 15.346 | 20.973 | 20.565 | 23.820 | 35.627 | 38.017 | 57.997 | 5587 |
| Queue returns | 9165 | 9.957 | 20.972 | 19.169 | 29.557 | 32.295 | 36.680 | 47.185 | 10027 |
| Request to display | 9163 | 26.257 | 37.800 | 37.769 | 45.751 | 47.494 | 50.892 | 58.482 | 8787 |
| Draws | 9165 | 4001 | 4418.235 | 4366 | 4855 | 4920 | 4945 | 4961 | 3015 |
| Passes | 9165 | 101 | 137.130 | 137 | 174 | 181 | 190 | 193 | 11153 |
| Macros | 9165 | 57153 | 63800.608 | 63506 | 70456 | 71081 | 71765 | 72308 | 8303 |
| Compute dispatches | 9165 | 107 | 125.386 | 126 | 132 | 135 | 138 | 138 | 8390 |
| Guest wall | 9165 | 2.938 | 6.712 | 6.352 | 9.300 | 21.587 | 23.161 | 32.437 | 10027 |
| Request to vertex | 9165 | 4.380 | 7.007 | 6.909 | 8.688 | 9.483 | 10.089 | 18.980 | 5922 |
| Vertex to snapshot | 9165 | 5.324 | 7.241 | 6.980 | 8.894 | 9.531 | 13.523 | 24.818 | 5774 |
| Snapshot to guest exit | 9165 | 0.007 | 0.013 | 0.012 | 0.018 | 0.024 | 0.036 | 0.051 | 11241 |
| Producer cycle | 9165 | 16.952 | 20.972 | 20.444 | 24.000 | 34.756 | 37.913 | 47.237 | 10027 |
| Guest JIT sum | 9165 | 17.979 | 76.614 | 76.230 | 90.086 | 128.018 | 141.208 | 181.694 | 5921 |
| Guest scheduler waits | 9165 | 0.304 | 16.019 | 13.365 | 33.105 | 50.720 | 82.336 | 111.962 | 3143 |
| Stage 1 active | 9165 | 8.219 | 9.802 | 9.750 | 10.718 | 11.033 | 11.251 | 11.617 | 3340 |
| Renderer queue | 9165 | 0.006 | 0.015 | 0.014 | 0.019 | 0.029 | 0.051 | 0.071 | 8824 |
| Vertex preflight | 9165 | 0.755 | 1.196 | 1.144 | 1.468 | 2.541 | 7.051 | 19.899 | 5774 |
| Geometry plan | 9165 | 0.391 | 0.566 | 0.550 | 0.729 | 0.805 | 0.865 | 0.912 | 12151 |
| Plan during resolve | 9165 | 0.000 | 0.015 | 0.000 | 0.000 | 0.567 | 0.695 | 0.822 | 7588 |
| Geometry join | 9165 | 0.000 | 0.572 | 0.569 | 0.752 | 0.831 | 0.897 | 0.945 | 6593 |
| Geometry publication | 9165 | 0.343 | 0.554 | 0.517 | 0.790 | 0.876 | 1.012 | 1.342 | 5551 |
| Resolve | 9165 | 4.469 | 6.050 | 5.799 | 7.608 | 8.129 | 9.187 | 18.571 | 4481 |
| Vertex and resolve | 9165 | 5.328 | 7.246 | 6.985 | 8.899 | 9.535 | 13.528 | 24.823 | 5774 |
| Record | 9165 | 2.309 | 2.937 | 2.890 | 3.368 | 3.553 | 3.843 | 15.135 | 5921 |
| Worker span | 9165 | 1.886 | 2.428 | 2.381 | 2.840 | 2.984 | 3.132 | 14.643 | 5921 |
| Primary | 9165 | 1.886 | 2.428 | 2.381 | 2.840 | 2.984 | 3.132 | 14.643 | 5921 |
| GPU primary | 9165 | 10.808 | 11.744 | 11.749 | 12.305 | 12.478 | 12.602 | 12.743 | 8087 |
| Next parse overlap | 9165 | 0.000 | 0.006 | 0.000 | 0.000 | 0.000 | 0.000 | 10.684 | 6078 |
| CPU path | 9165 | 19.900 | 23.926 | 23.383 | 27.238 | 37.591 | 41.271 | 50.394 | 5921 |
| CPU exposed | 9165 | 14.937 | 20.972 | 20.431 | 24.288 | 34.511 | 38.435 | 47.184 | 10027 |
| First queued relative to window | 9165 | -0.005 | 1.454 | 0.798 | 3.777 | 16.418 | 17.361 | 18.785 | 3061 |
| First queued relative to prior recording end | 9165 | -15.029 | -1.486 | -2.082 | 0.756 | 13.265 | 14.307 | 15.348 | 7426 |
| Queued wait within prior recording window | 9165 | 0.000 | 1.828 | 2.082 | 3.209 | 3.398 | 3.552 | 15.029 | 5922 |
| Request to parse completion | 9165 | 4.361 | 6.988 | 6.891 | 8.670 | 9.463 | 10.067 | 18.960 | 5922 |
| Shader compilation | 9165 | 0.000 | 0.014 | 0.000 | 0.000 | 0.000 | 2.901 | 21.731 | 3955 |
| Swap reads | 9165 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12210 |
| Swap writes | 9165 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12210 |
| Guest faults | 9165 | 0.000 | 0.049 | 0.000 | 0.080 | 1.701 | 5.618 | 18.328 | 4049 |
| Lazy storage reads | 9165 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 12210 |
| Residency locks | 9165 | 0.000 | 0.028 | 0.000 | 0.001 | 1.319 | 4.051 | 6.697 | 4049 |
| IO pinning | 9165 | 0.000 | 0.000 | 0.000 | 0.000 | 0.005 | 0.084 | 0.118 | 4567 |
| Free DM in MiB | 9165 | 445.234 | 932.655 | 951.969 | 1005.938 | 1010.266 | 1010.266 | 1010.266 | 4223 |
| Largest free DM in MiB | 9165 | 412.000 | 415.370 | 412.000 | 412.000 | 556.000 | 724.000 | 748.000 | 3009 |

| Event | Count | Per guest second |
|---|---:|---:|
| Uploads | 101 | 0.525 |
| Evictions | 0 | 0.000 |
| Reuploads | 0 | 0.000 |
| SwapReads | 0 | 0.000 |
| SwapWrites | 0 | 0.000 |

Cumulative time in read calls 0.00 ms, write calls 0.00 ms, shader compilation 123.78 ms.
