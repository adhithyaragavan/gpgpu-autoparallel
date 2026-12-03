# PolyBench ablation timing on the M4 (eval/ablation/timing.py, 2026-12-03)

LARGE, clang -O3 -fopenmp, min of 5 interleaved runs (seq, default p05 and the variants that changed, per kernel), speedup over clang-seq; machine/m4.json unless the variant names its own; every changed rewrite's dump exact against clang-seq at T10. Load average 2-3 from other apps during the run (not a quiet machine).

Geomeans over the 30 kernels every variant ran. changed: kernels whose rewrite differs / whose timed kernel_* code differs (the rest differ only in init_array); faster/slower: of the latter, against p05 at T10 by more than 10%.

| variant | changed | wrong | geomean T4 | geomean T10 | faster / slower than p05 |
|---|---|---|---|---|---|
| p05 | - | 0 | 1.92x | 2.24x | 0 / 0 |
| all-cpu | 30 / 25 | 0 | 1.48x | 1.47x | 2 / 5 (atax, bicg, doitgen, durbin, jacobi-1d) |
| builtin-cpu | 30 / 25 | 0 | 1.85x | 2.03x | 2 / 2 (atax, doitgen) |
| symbolic-off | 28 / 21 | 0 | 1.04x | 1.05x | 0 / 19 |
| fixed-off | 3 / 3 | 0 | 1.82x | 2.04x | 0 / 1 (atax) |
| branches-off | 15 / 15 | 0 | 1.90x | 2.22x | 0 / 2 (durbin, jacobi-1d) |
| rules-off | 12 / 6 | 0 | 1.61x | 1.75x | 0 / 5 (gemm, syr2k, syrk, gramschmidt, adi) |
| reuse-off | 10 / 5 | 0 | 1.62x | 1.75x | 0 / 5 (gemm, syr2k, syrk, gramschmidt, adi) |
| sibling-off | 9 / 5 | 0 | 1.67x | 1.85x | 0 / 4 (syr2k, syrk, gramschmidt, adi) |
| tri-off | 7 / 2 | 0 | 1.82x | 2.05x | 0 / 2 (syr2k, syrk) |
| known-off | 1 / 1 | 0 | 1.92x | 2.24x | 0 / 0 |

Per kernel whose timed code changed, speedup over clang-seq at T10 (default p05 / variant):
  all-cpu: correlation 3.30/3.35; covariance 3.24/3.27; 2mm 6.20/5.85; 3mm 6.16/6.02; atax 0.93/0.06; bicg 1.00/0.79; doitgen 0.94/0.25; mvt 4.23/4.16; gemm 5.39/5.26; gemver 3.80/3.72; gesummv 4.48/4.84; symm 2.92/3.23; syr2k 3.67/3.65; syrk 5.62/5.77; trmm 1.94/3.06; durbin 0.97/0.01; gramschmidt 3.53/3.29; lu 1.35/1.39; ludcmp 1.50/1.54; deriche 3.58/3.56; adi 6.37/6.39; fdtd-2d 1.67/1.60; heat-3d 2.82/2.82; jacobi-1d 0.95/0.01; jacobi-2d 3.05/3.04
  builtin-cpu: correlation 3.30/3.31; covariance 3.24/3.16; 2mm 6.20/5.93; 3mm 6.16/5.94; atax 0.93/0.05; bicg 1.00/1.00; doitgen 0.94/0.47; mvt 4.23/4.19; gemm 5.39/4.97; gemver 3.80/3.85; gesummv 4.48/4.79; symm 2.92/3.23; syr2k 3.67/3.77; syrk 5.62/5.88; trmm 1.94/3.12; durbin 0.97/0.97; gramschmidt 3.53/3.28; lu 1.35/1.39; ludcmp 1.50/1.54; deriche 3.58/3.57; adi 6.37/6.38; fdtd-2d 1.67/1.64; heat-3d 2.82/2.82; jacobi-1d 0.95/0.96; jacobi-2d 3.05/3.05
  symbolic-off: correlation 3.30/1.01; covariance 3.24/1.00; 2mm 6.20/1.00; 3mm 6.16/0.99; doitgen 0.94/1.01; mvt 4.23/1.02; gemm 5.39/1.03; gemver 3.80/1.04; gesummv 4.48/1.15; symm 2.92/0.99; syr2k 3.67/1.11; syrk 5.62/1.00; trmm 1.94/0.98; gramschmidt 3.53/1.01; lu 1.35/0.98; ludcmp 1.50/1.01; deriche 3.58/3.54; adi 6.37/0.99; fdtd-2d 1.67/1.00; heat-3d 2.82/0.95; jacobi-2d 3.05/1.26
  fixed-off: atax 0.93/0.05; doitgen 0.94/1.01; fdtd-2d 1.67/1.67
  branches-off: correlation 3.30/3.33; covariance 3.24/3.28; atax 0.93/0.91; doitgen 0.94/0.99; symm 2.92/2.92; trmm 1.94/1.94; durbin 0.97/0.87; gramschmidt 3.53/3.49; lu 1.35/1.29; ludcmp 1.50/1.50; adi 6.37/6.40; fdtd-2d 1.67/1.67; heat-3d 2.82/2.82; jacobi-1d 0.95/0.82; jacobi-2d 3.05/3.07
  rules-off: correlation 3.30/3.30; gemm 5.39/1.03; syr2k 3.67/1.09; syrk 5.62/1.41; gramschmidt 3.53/0.98; adi 6.37/0.99
  reuse-off: gemm 5.39/1.03; syr2k 3.67/1.09; syrk 5.62/1.41; gramschmidt 3.53/0.98; adi 6.37/1.00
  sibling-off: gemm 5.39/5.43; syr2k 3.67/1.10; syrk 5.62/1.42; gramschmidt 3.53/0.98; adi 6.37/0.99
  tri-off: syr2k 3.67/1.09; syrk 5.62/1.42
  known-off: correlation 3.30/3.29

XSBench with -iter-locals=off (eval/xsbench/run.py --p05-flags=-iter-locals=off; expert loops matched 1 of 5; every checksum matches; load 2.3-2.6):

```
speedup over seq (kernel runtime; wall incl. init in parentheses):
  event-unionized-small      T4   expert  3.84x (3.62x)  p05  1.00x (1.00x)  p05/expert  0.26
  event-unionized-small      T10  expert  5.62x (5.13x)  p05  1.00x (1.00x)  p05/expert  0.18
  event-hash-large           T4   expert  3.65x (3.51x)  p05  1.00x (1.00x)  p05/expert  0.27
  event-hash-large           T10  expert  5.04x (4.74x)  p05  1.00x (1.00x)  p05/expert  0.20
  history-unionized-small    T4   expert  3.99x (3.79x)  p05  1.02x (1.02x)  p05/expert  0.25
  history-unionized-small    T10  expert  6.21x (5.68x)  p05  1.01x (1.01x)  p05/expert  0.16
  event-opt1-small           T4   expert  3.41x (3.12x)  p05  1.16x (1.15x)  p05/expert  0.34
  event-opt1-small           T10  expert  5.54x (4.70x)  p05  1.19x (1.19x)  p05/expert  0.22
  event-nuclide-small        T4   expert  4.05x (4.01x)  p05  1.00x (1.00x)  p05/expert  0.25
  event-nuclide-small        T10  expert  5.70x (5.63x)  p05  1.00x (1.00x)  p05/expert  0.18
```
