#!/usr/bin/env bash
# Regenerate every evaluation table and figure (Phase 3 item 6).
#
#   eval/run_all.sh            build, tests, static results, tables (~30 min on the M4)
#   eval/run_all.sh --timing   also every CPU timing run (hours; on a quiet machine)
#
# What runs where:
#   this machine (macOS, Apple M4, LLVM 22 from Homebrew): everything below.
#   Kaggle/Colab T4: the GPU runs. Their notebooks are regenerated here
#     (eval/colab/polybench_t4.ipynb, ablation_t4.ipynb); run them there and
#     put the CSV they write into eval/polybench/results/ (t4-large-<n>.csv)
#     or eval/ablation/results/ablation-t4.csv. The calibration notebook
#     (eval/colab/calibrate.ipynb, eval/calibrate/) wrote machine/kaggle-t4.json.
#   Linux (Docker: eval/docker/Dockerfile): host-offload runtime checks and
#     Archer for the learned-parallelizer baseline (eval/llm_baseline/, see
#     its README; needs API keys in the environment, never in files).
#
# Raw CSVs are committed, so `python3 eval/report.py` alone rebuilds
# eval/RESULTS.md from them. The steps below rerun what produces them;
# every step prints its name, and the script stops at the first failure.
# The PolyBench timing harnesses resume (they skip rows already in their
# CSV), so --timing first moves those CSVs aside to *.prev.csv.
set -euo pipefail
cd "$(dirname "$0")/.."
TIMING=0
[[ "${1:-}" == --timing ]] && TIMING=1

step() { printf '\n== %s\n' "$*"; }
SYSROOT=()
[[ "$(uname)" == Darwin ]] && SYSROOT=(-isysroot "$(xcrun --show-sdk-path)")

step "build and verdict tests"
ninja -C build
.venv/bin/lit -q tests

step "suites (pinned commits; skipped when present)"
[[ -d eval/llm_baseline/work/polybench ]] || eval/llm_baseline/fetch_polybench.sh
[[ -d eval/xsbench/work/xsbench ]] || eval/xsbench/fetch_xsbench.sh
[[ -d eval/comd/work/comd ]] || eval/comd/fetch_comd.sh

step "runtime checks of the verdicts (CPU threads; offload ones need Linux)"
RUNS=${RUNS:-5} scripts/check_parallel.sh
for f in scalars summaries alias maps hoist hoistchecks amortize bounds fields known boxes \
         reuse ranges work branch strided iterlocals offsets; do
  RUNS=${RUNS:-5} scripts/check_parallel.sh "tests/$f.c" "eval/runtime/${f}_main.c"
done
RUNS=${RUNS:-5} EXTRA=tests/Inputs/crosstu_other.c scripts/check_parallel.sh tests/crosstu.c eval/runtime/crosstu_main.c
RUNS=${RUNS:-5} P05_FLAGS=-whole-program scripts/check_parallel.sh tests/allocs.c eval/runtime/allocs_main.c
RUNS=${RUNS:-5} POLICY=gated P05_FLAGS=-machine=tests/Inputs/strided.json \
  scripts/check_parallel.sh tests/strided.c eval/runtime/strided_main.c
RUNS=${RUNS:-5} scripts/check_parallel.sh tests/occupancy.c eval/runtime/occupancy_main.c
RUNS=${RUNS:-5} POLICY=gated P05_FLAGS=-machine=tests/Inputs/occupancy.json \
  scripts/check_parallel.sh tests/occupancy.c eval/runtime/occupancy_main.c
python3 scripts/check_hints.py tests/*.c benchmarks/*.c -- "${SYSROOT[@]}"
python3 eval/fuzz/fuzz.py --files 15

if [[ $TIMING == 1 ]]; then
  step "CPU timing (min of 5 runs; record the load: these want a quiet machine)"
  for f in eval/polybench/results/m4-large.csv eval/ablation/results/m4-polybench.csv; do
    [[ -f $f ]] && mv "$f" "${f%.csv}.prev.csv"
  done
  python3 eval/polybench/run.py           # -> eval/polybench/results/m4-large.csv
  python3 eval/xsbench/run.py             # -> eval/xsbench/results/m4.csv, coverage.txt
  python3 eval/xsbench/run.py --p05-flags=-iter-locals=off \
    --out eval/ablation/results/xsbench-iter-locals-off.csv
  python3 eval/comd/run.py                # -> eval/comd/results/m4.csv, coverage.txt
  python3 eval/ablation/timing.py         # -> eval/ablation/results/m4-polybench.csv
  # Its tables; eval/ablation/results/timing-m4.md adds notes by hand.
  python3 eval/ablation/timing.py --summary
else
  step "coverage of the expert loops (no timing)"
  python3 eval/comd/run.py --no-time
  # XSBench's coverage comes from its timing run (results/coverage.txt).
fi

step "static ablations, rejection breakdown and its figure"
python3 eval/ablation/coverage.py
python3 eval/rejection/breakdown.py
python3 eval/rejection/plot.py

step "decision accuracy (from the timing CSVs)"
python3 eval/decisions/accuracy.py > /dev/null

step "GPU notebooks (run them on Kaggle/Colab; see the header)"
python3 eval/polybench/make_gpu_notebook.py
python3 eval/polybench/make_gpu_notebook.py --ablation

step "collect"
python3 eval/report.py
