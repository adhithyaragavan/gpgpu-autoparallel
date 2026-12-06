# Calibration (Phase 2.3)

Measures the numbers `p05tool`'s cost model prices against and writes them as a
machine file for `p05tool -machine=<file>`:

    # host only (e.g. the M4):
    python3 eval/calibrate/calibrate.py --name m4 --out machine/m4.json \
      --cc /opt/homebrew/opt/llvm/bin/clang \
      --cflags "-O2 -fopenmp -isysroot $(xcrun --show-sdk-path) -L/opt/homebrew/opt/llvm/lib -Wl,-rpath,/opt/homebrew/opt/llvm/lib"
    # host + NVIDIA GPU: eval/colab/calibrate.ipynb (Run all, copy the JSON back)

`calibrate.c` holds the benchmarks, `calibrate.py` runs them and derives the
fields, `make_notebook.py` regenerates the Colab notebook from both (the repo
is private, so the notebook carries them).

## Machine file

    {
      "name": "m4",                       // shown in the report
      "cpu": {
        "throughput_gflops": 31.7,         // one thread, ops as p05tool counts them, per ns
        "cores": 4,                        // all threads together / one thread, rounded
        "dram_bandwidth_gbs": 96.2,        // triad, all threads
        "single_core_dram_share": 0.905,   // triad, one thread / all threads
        "thread_start_us": 23.7,           // an empty `parallel for`, runtime up
        "runtime_init_us": 48.3,           // first `parallel` in a process, minus the above
        "strided_access_ns": [[256, 1.38], ..., [3072, 9.83]],
                                           // optional: one column-walk iteration by the
                                           // rows the walk covers, one thread
        "strided_access_all_ns": [[256, 0.39], ..., [3072, 5.59]],
                                           // optional: the same, all threads together
                                           // on the same columns
        "strided_access_own_ns": [[256, ...], ...]
                                           // optional, with the tables: all threads,
                                           // each on its own columns
      },
      "gpu": {                             // leave out: no GPU, offload never chosen
        "kernel_launch_us": ...,           // an empty kernel, device up
        "pcie_bandwidth_gbs": ...,         // map(to)/map(from) of 1 MiB..256 MiB, fitted
        "throughput_gflops": ...,          // the ops kernel on the device
        "bandwidth_gbs": ...,              // triad on the device, data resident
        "init_us": ...,                    // first `target` in a process, minus a launch
        "saturation_iterations": ...       // optional: parallel iterations a kernel needs
                                           // to reach throughput_gflops (tpar sweep, S fitted at tops's rate)
      },
      "measured": ..., "host": ..., "device": ..., "compiler": ..., "notes": ..., "raw": {...}
    }

Every field of a section is required, except the two `strided_` keys (Phase
3.2: without them, column walks aren't priced) and `saturation_iterations`
(Phase 3.3: without it, every GPU loop is priced as filling the device), and
unknown keys are errors.
The `strided_` keys are both tables of `[rows, ns]` (rows increasing) or both
plain numbers (one cost at every length: older files). `strided_access_own_ns`
may be added beside the tables only.
`measured`, `host`, `device`, `compiler`, `notes` and `raw` are for
people; the tool doesn't read them. A machine flag given on the command line
(`-thread-start-us=...`) overrides the file.

## How each number is taken

- **Bytes and ops are counted the way the cost model counts them.** The
  triad touches 24 B per element, with no write-allocate traffic. The ops
  kernel is 64 multiply-adds written out, 128 ops with no loop counter
  among them (`p05tool eval/calibrate/calibrate.c -- -fopenmp` reports 128
  ops/iteration).
- **Throughputs** are the best of several runs in one process.
- **Startup costs** are the median of 7 fresh processes, minus the cost of
  the same construct once the runtime is up.
- **Column walks** (`strided_access_ns`, `strided_access_all_ns`) are gemm's
  i-j-k order with rows of 1000 doubles: `B[k][j]` moves a row (8000 B) per
  iteration of k, so every access is a new cache line. One walk per column
  length (256 to 3072 rows), because the cost depends on it: on Kaggle's
  host 1.4 ns up to 512 rows (the lines stay in L1), 3 ns at 1024 (L2),
  9-10 ns from 1536 (a page per row, beyond the TLB). NOTES 2026-11-30.
  The row length is not a power of two: rows of 1024 doubles put a whole
  column in a few cache sets and measure set conflicts. The time per
  iteration, its 9 ops included, best of 3 after a warm-up, on one thread
  and on all threads (total time / total iterations). `p05tool` prices a
  loop with N such accesses at no less than N times the table's value at
  each walk's rows (`-strided`): the innermost loop's constant trip count,
  else the walked dimension's declared extent, else the longest entry;
  interpolated linearly, clamped at the ends. All threads are measured two
  ways: splitting `i`, so every thread walks the same columns of B (2mm's
  `B[k][j]` under a parallel `i`; `strided_access_all_ns`), and splitting
  `j`, so each walks its own (adi's `u[j][i]` under a parallel `i`;
  `strided_access_own_ns`). A walk whose other subscripts mention the
  parallel loop's counter is priced by the second.
- **`cores`** is how many single threads all the threads together are
  worth. On the M4, `schedule(static)` gives the efficiency cores equal
  chunks, so 10 threads are worth about 4.
- **Transfers** are an empty `target data` mapping N bytes: allocate, copy one
  way, free, which is what a per-loop `map()` pays. They're fitted as
  latency + bytes/bandwidth over the sizes of at least 1 MiB. The model has
  one bandwidth for both directions, the per-byte average of the two; the
  fitted latencies are kept in `raw` (the model has no per-map latency term).
- `raw.first_parallel_if0_us` is a first `parallel if(c)` with c false at
  run time. It says whether a false guard still pays the runtime's start:
  about 1 µs on the M4, about 70 µs of 400 µs on Linux libomp in Docker.
- **Saturation** (`saturation_iterations`, Phase 3.3) comes from the `tpar`
  sweep: a kernel handing out p = 32 .. 2^20 parallel iterations, each a
  serial chain of the ops kernel's multiply-adds, 2^29 ops in all (best of
  3). `calibrate.py` fits rate(p) = tops min(1, p / S) in log space (S only, rounded up) and writes
  S; the sweep and the fit are under `raw`. `p05tool` scales a GPU loop's
  compute by S / P when it hands out P < S iterations (its trip count,
  times the inner loop's under collapse(2); `-gpu-occupancy`). The sweep is
  compute-bound; memory-bound loops get the same factor.
