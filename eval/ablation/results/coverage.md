# Static ablations (eval/ablation/coverage.py)

Analysis rules off one at a time (machine/m4.json, gated). PolyBench: loops in the kernel_* functions of 30 kernels; comd+fp: CoMD with -fp-reductions. Cells: SAFE loops / outermost SAFE loops (no SAFE loop around them) / loops given a pragma; expert: the expert's `parallel for` loops SAFE / given a pragma (XSBench 5, CoMD 15); lost: default-SAFE loops no longer SAFE (outermost ones in parentheses), +n: loops SAFE only with the flag. Read lost first: when an outermost loop is lost, the SAFE loops inside it become outermost, so outer/par can rise. alias=assume is Phase 1.6's unsound baseline, with the rules built on the alias analysis (iter-locals, typed-reads, the bound-check inspector) off too.

| rule off | phase | polybench | lost | xsbench | expert | lost | comd | expert | lost | comd+fp | expert | lost |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| default |  | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| ipa=coarse | 1.5 | 79/53/53 | 0 | 4/4/1 | 0/0 | 4 (4) | 32/28/13 | 4/4 | 2 (2) | 40/32/16 | 6/6 | 3 (3) |
| value-bounds=off | 2.5 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| size-bounds=off | 2.5 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| tri-ranges=off | 2.5 | 77/55/55 | 2 (2) | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| sibling-ranges=off | 2.5 | 75/54/54 | 4 (4) | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| reuse-counters=off | 2.5 | 73/54/54 | 6 (6) | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| field-bases=off | 2.5 | 79/53/53 | 0 | 6/6/3 | 3/3 | 2 (2) | 15/15/8 | 0/0 | 19 (15) | 19/17/10 | 2/2 | 24 (17) |
| field-scalars=off | 2.5 | 79/53/53 | 0 | 7/7/4 | 4/4 | 1 (1) | 32/30/11 | 2/2 | 2 (2) | 40/34/14 | 4/4 | 3 (3) |
| known-functions=off | 2.5 | 76/51/51 | 3 (2) | 8/8/5 | 4/4 | 0 | 32/28/13 | 4/4 | 2 (2) | 40/32/16 | 6/6 | 3 (3) |
| cross-tu=off | 2.5 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 29/25/13 | 4/4 | 5 (5) | 38/29/16 | 7/7 | 5 (5) |
| linked-counters=off | 2.5 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 22/22/9 | 0/0 | 12 (8) | 29/26/12 | 3/3 | 14 (8) |
| bound-checks=off | 2.5 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 30/30/9 | 0/0 | 4 (4) | 38/34/12 | 2/2 | 5 (5) |
| box-offsets=off | 3.2 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 42/34/16 | 6/6 | 1 (1) |
| iter-locals=off | 3.2 | 79/53/53 | 0 | 5/5/2 | 1/1 | 3 (3) | 34/30/13 | 4/4 | 0 | 43/34/16 | 7/7 | 0 |
| typed-reads=off | 3.2 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 34/30/13 | 4/4 | 0 | 42/34/16 | 6/6 | 1 (1) |
| field-allocs=off | 3.2 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 23/22/11 | 2/2 | 11 (8) | 27/24/13 | 4/4 | 16 (10) |
| whole-program=off | 1.6 | 79/53/53 | 0 | 8/8/5 | 4/4 | 0 | 23/22/11 | 2/2 | 11 (8) | 27/24/13 | 4/4 | 16 (10) |
| all rules off |  | 70/52/52 | 9 (8) | 3/3/0 | 0/0 | 5 (5) | 12/12/8 | 0/0 | 22 (18) | 14/14/10 | 2/2 | 29 (20) |
| +fp-reductions | 1.4 | 86/58/58 | 0 +7 | 9/9/5 | 4/4 | 0 +1 | 43/34/16 | 7/7 | 0 +9 | 43/34/16 | 7/7 | 0 |
| alias=assume (unsound) | 1.6 | 79/53/53 | 0 | 5/5/2 | 1/1 | 3 (3) | 31/31/10 | 0/0 | 4 (4) +1 | 39/35/13 | 2/2 | 5 (5) +1 |

Decision flags (never change SAFE), on the CPU machine (m4.json) and the GPU machine (kaggle-t4.json): par = loops given a pragma; gpu = of those, sent to the GPU; changed = loops given a pragma in either run whose target or guard differs from the default on the same machine (naive,hoist=off: from naive) / lines of the rewrite that differ (hoisting and branches show only there). strided=off runs on t4 only: m4.json has no column-walk costs.

| flag | machine | polybench par/gpu | changed | xsbench par/gpu | changed | comd par/gpu | changed | comd+fp par/gpu | changed |
|---|---|---|---|---|---|---|---|---|---|
| default | m4 | 53/0 | 0/0 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| policy=all-cpu | m4 | 53/0 | 53/128 | 8/0 | 8/13 | 26/0 | 26/41 | 30/0 | 30/49 |
| machine=built-in | m4 | 53/42 | 53/508 | 5/0 | 5/10 | 13/0 | 13/26 | 16/0 | 16/32 |
| machine=builtin-cpu | m4 | 53/0 | 53/106 | 5/0 | 5/10 | 13/0 | 13/26 | 16/0 | 16/32 |
| symbolic-trips=off | m4 | 53/0 | 42/84 | 5/0 | 0/0 | 9/0 | 4/8 | 12/0 | 7/15 |
| fixed-sections=off | m4 | 53/0 | 3/6 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| box-work=off | m4 | 53/0 | 0/0 | 5/0 | 0/0 | 12/0 | 4/9 | 15/0 | 7/16 |
| cpu-branches=off | m4 | 53/0 | 0/259 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| maps=bound | m4 | 53/0 | 45/90 | 5/0 | 3/6 | 9/0 | 6/12 | 12/0 | 9/19 |
| default | t4 | 54/45 | 0/0 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| policy=naive | t4 | 53/47 | 25/311 | 5/3 | 8/10 | 26/10 | 26/83 | 30/10 | 30/91 |
| policy=all-cpu | t4 | 53/0 | 58/552 | 8/0 | 8/13 | 26/0 | 26/41 | 30/0 | 30/49 |
| machine=built-in | t4 | 53/42 | 29/294 | 5/0 | 3/6 | 13/0 | 6/10 | 16/0 | 9/16 |
| symbolic-trips=off | t4 | 55/13 | 40/465 | 5/0 | 0/0 | 13/0 | 4/10 | 16/0 | 7/17 |
| fixed-sections=off | t4 | 54/45 | 3/52 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| strided=off | t4 | 53/41 | 19/190 | 5/0 | 0/0 | 13/0 | 4/8 | 16/0 | 6/12 |
| box-work=off | t4 | 54/45 | 0/0 | 5/0 | 0/0 | 13/0 | 4/10 | 16/0 | 7/17 |
| cpu-branches=off | t4 | 54/45 | 0/183 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| maps=bound | t4 | 53/0 | 55/556 | 5/0 | 3/6 | 13/0 | 6/14 | 16/0 | 9/21 |
| hoist=off | t4 | 54/39 | 33/147 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| gpu-alias-checks=off | t4 | 47/4 | 44/498 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| hoist-checks=off | t4 | 54/39 | 33/147 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| hoist-macros=off | t4 | 54/40 | 8/86 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
| policy=naive,hoist=off | t4 | 53/47 | 0/86 | 5/3 | 0/0 | 26/10 | 0/0 | 30/10 | 0/0 |
| gpu-occupancy=off | t4 | 54/45 | 8/88 | 5/0 | 0/0 | 13/0 | 0/0 | 16/0 | 0/0 |
