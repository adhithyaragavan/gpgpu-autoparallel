#!/usr/bin/env python3
"""Phase 3 item 5: offload/threading decision accuracy, analytic vs learned.

    python3 eval/decisions/accuracy.py

Per PolyBench kernel and machine, the measured times of the pure strategies
(sequential, and every SAFE loop parallel) give the measured best; a
decision maker is "right" on a kernel when its run is within 10% of that
best, and its regret is (its time) / (best time). Machines and data:

  m4  eval/ablation/results/m4-polybench.csv (one session, 2026-12-03):
      clang-seq; all-cpu (every SAFE loop threaded); p05 (gated, calibrated
      machine/m4.json); builtin-cpu (gated, the built-in uncalibrated model);
      at 4 and 10 threads.
  t4  eval/ablation/results/ablation-t4.csv when present (one Kaggle
      session, the current tool): seq; p05-naive (every SAFE loop on the GPU
      where it can map, threads elsewhere: -naive-host=threads); p05 (gated,
      machine/kaggle-t4.json); p05-builtin (gated, built-in model). Else
      eval/polybench/results/t4-large-6.csv (run 6: seq, p05-naive, p05),
      measured before the Phase 3.3 hoisting fix (said in the table).

Decision makers:
  analytic (calibrated)  P05's gated run: its own per-loop choices
  analytic (built-in)    the same with the built-in machine model
  always sequential / always parallel   the two pure strategies
  learned (LOOCV)        our re-implementation of a learned offload model,
      not COMPOFF (its artifact was not available): a depth-2 decision tree
      (Gini) over per-kernel features, trained on the other 29 kernels of
      the same machine and thread count, predicting which pure strategy is
      fastest; its run is that strategy's measured time. Features: from
      P05's report on the kernel_* loops (SAFE loops, share of loops SAFE,
      deepest nest, ops and bytes per iteration summed over the shallowest
      SAFE loops, flop/byte) plus log10 of the measured sequential time,
      which a static model can't see (a profile; it favours the learned
      model).
The learned model decides per kernel, the analytic one per loop (its gated
run can beat both pure strategies).

Writes results/accuracy.md and accuracy.csv.
"""
import csv
import math
import os
import re
import subprocess
import sys
import importlib.util

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
RESULTS = os.path.join(HERE, "results")
TOOL = os.path.join(REPO, "build", "p05tool")
PB = os.path.join(REPO, "eval", "llm_baseline", "work", "polybench")
RIGHT = 1.10


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


cov = load("coverage", os.path.join(REPO, "eval", "ablation", "coverage.py"))


def times(path, threads_of):
    """{(kernel, variant, threads): seconds}; 'same' rows take p05's time."""
    t, same = {}, []
    for r in csv.DictReader(open(path)):
        n = int(r["threads"]) if r["threads"] else 1
        if r["status"] == "ok" and r["time_s"]:
            t[r["kernel"], r["variant"], threads_of(r["variant"], n)] = float(r["time_s"])
        elif r["status"] == "same":
            same.append((r["kernel"], r["variant"], threads_of(r["variant"], n)))
    for k, v, n in same:
        if (k, "p05", n) in t:
            t[k, v, n] = t[k, "p05", n]
    return t


def features():
    """{kernel: [features]} from P05's report on its kernel_* loops (m4 file)."""
    out = {}
    for u in cov.units(["polybench"]):
        cmd = [TOOL, "-machine=" + cov.M4] + u.files + ["--"] + u.cargs
        rep = subprocess.run(cmd, capture_output=True, text=True, cwd=u.cwd).stdout
        loops, cur = [], None
        for ln in rep.splitlines():
            h = re.match(r"\S*?([^/\s]+\.c):(\d+):\d+$", ln)
            if h:
                line = int(h.group(2))
                cur = {"line": line, "depth": 0, "safe": False, "ops": 0.0, "bytes": 0.0,
                       "in": u.scope(h.group(1), line)}
                loops.append(cur)
                continue
            if cur is None:
                continue
            m = re.match(r"\s*nest\s*: depth (\d+)", ln)
            if m:
                cur["depth"] = int(m.group(1))
            if re.match(r"\s*safety\s*: SAFE", ln):
                cur["safe"] = True
            m = re.match(r"\s*- ops/iteration: ([\d.]+)", ln)
            if m:
                cur["ops"] = float(m.group(1))
            m = re.match(r"\s*- data/iteration: ([\d.]+) B", ln)
            if m:
                cur["bytes"] = float(m.group(1))
        ks = [x for x in loops if x["in"]]
        outer = [x for x in ks if x["safe"]]
        ops = sum(x["ops"] for x in outer if x["depth"] == min(y["depth"] for y in outer))\
            if outer else 0.0
        byt = sum(x["bytes"] for x in outer if x["depth"] == min(y["depth"] for y in outer))\
            if outer else 0.0
        out[u.name] = [len(outer), len(outer) / max(len(ks), 1),
                       max((x["depth"] for x in ks), default=0), math.log10(1 + ops),
                       math.log10(1 + byt), ops / byt if byt else 0.0]
    return out


FEATURE_NAMES = ["SAFE loops", "share SAFE", "deepest nest", "log ops/iter", "log bytes/iter",
                 "flop/byte", "log seq time"]


def gini(ys):
    n = len(ys)
    if not n:
        return 0.0
    p = sum(ys) / n
    return 1 - p * p - (1 - p) ** 2


def fit(X, y, depth=2):
    """A depth-limited CART tree over binary labels: (feature, threshold, left, right)
    or a leaf label."""
    if depth == 0 or len(set(y)) <= 1 or len(y) < 4:
        return int(round(sum(y) / len(y))) if y else 0
    best = None
    for f in range(len(X[0])):
        vals = sorted(set(x[f] for x in X))
        for a, b in zip(vals, vals[1:]):
            th = (a + b) / 2
            L = [yy for xx, yy in zip(X, y) if xx[f] <= th]
            R = [yy for xx, yy in zip(X, y) if xx[f] > th]
            g = (len(L) * gini(L) + len(R) * gini(R)) / len(y)
            if best is None or g < best[0]:
                best = (g, f, th)
    if best is None or best[0] >= gini(y):
        return int(round(sum(y) / len(y)))
    _, f, th = best
    Li = [i for i, x in enumerate(X) if x[f] <= th]
    Ri = [i for i, x in enumerate(X) if x[f] > th]
    return (f, th, fit([X[i] for i in Li], [y[i] for i in Li], depth - 1),
            fit([X[i] for i in Ri], [y[i] for i in Ri], depth - 1))


def predict(tree, x):
    while isinstance(tree, tuple):
        f, th, l, r = tree
        tree = l if x[f] <= th else r
    return tree


def geo(xs):
    return math.exp(sum(math.log(x) for x in xs) / len(xs)) if xs else float("nan")


def main():
    os.makedirs(RESULTS, exist_ok=True)
    feats = features()
    setups = []
    m4 = times(os.path.join(REPO, "eval", "ablation", "results", "m4-polybench.csv"),
               lambda v, n: n)
    for n in (4, 10):
        setups.append(("m4", n, m4, ("clang-seq", 1), ("all-cpu", n),
                       [("analytic (calibrated)", ("p05", n)),
                        ("analytic (built-in model)", ("builtin-cpu", n))]))
    # One session per machine: never judge one run against another's best.
    makers = [("analytic (calibrated)", ("p05", 4))]
    abl = os.path.join(REPO, "eval", "ablation", "results", "ablation-t4.csv")
    # ablation-t4-1.csv (tool f9d453c) has no naive run: not a setup here.
    if os.path.exists(abl):
        t4 = times(abl, lambda v, n: 1 if v == "seq" else 4)
        makers.append(("analytic (built-in model)", ("p05-builtin", 4)))
        t4name = "t4 (ablation-t4.csv)"
    else:
        t4 = times(os.path.join(REPO, "eval", "polybench", "results", "t4-large-6.csv"),
                   lambda v, n: 1 if v == "seq" else 4)
        t4name = "t4 (run 6, before the Phase 3.3 hoisting fix)"
    setups.append((t4name, 4, t4, ("seq", 1), ("p05-naive", 4), makers))

    rows, md = [], ["# Decision accuracy: analytic vs learned (Phase 3 item 5)", "",
                    "Generated by `eval/decisions/accuracy.py`; see its docstring for the data "
                    "and the definitions. Right = within 10% of the faster pure strategy "
                    "(sequential, or every SAFE loop parallel); regret = time / that best "
                    "(geomean over kernels; below 1 when per-loop choices beat both).", ""]
    for mach, n, t, seqk, park, makers in setups:
        ks = sorted(k for k in feats if (k,) + seqk in t and (k,) + park in t
                    and all((k,) + mk in t for _, mk in makers))
        best = {k: min(t[(k,) + seqk], t[(k,) + park]) for k in ks}
        label = {k: int(t[(k,) + park] < t[(k,) + seqk]) for k in ks}
        X = {k: feats[k] + [math.log10(t[(k,) + seqk])] for k in ks}
        run = {name: {k: t[(k,) + mk] for k in ks} for name, mk in makers}
        run["always sequential"] = {k: t[(k,) + seqk] for k in ks}
        run["always parallel"] = {k: t[(k,) + park] for k in ks}
        learned = {}
        for k in ks:
            others = [j for j in ks if j != k]
            tree = fit([X[j] for j in others], [label[j] for j in others])
            learned[k] = t[(k,) + (park if predict(tree, X[k]) else seqk)]
        run["learned, LOOCV (ours)"] = learned
        whole = fit([X[k] for k in ks], [label[k] for k in ks])
        md += [f"## {mach}, {n} threads ({len(ks)} kernels; parallel fastest on "
               f"{sum(label.values())})", "",
               "| decision maker | right | wrong | regret (geomean) | worst | speedup vs seq "
               "(geomean) |", "|---|---|---|---|---|---|"]
        for name, r in run.items():
            reg = {k: r[k] / best[k] for k in ks}
            right = sum(reg[k] <= RIGHT for k in ks)
            worst = max(ks, key=lambda k: reg[k])
            sp = geo([t[(k,) + seqk] / r[k] for k in ks])
            md.append(f"| {name} | {right} | {len(ks) - right} | {geo(list(reg.values())):.2f} "
                      f"| {worst} {reg[worst]:.2f} | {sp:.2f}x |")
            for k in ks:
                rows.append({"machine": mach, "threads": n, "kernel": k, "maker": name,
                             "time_s": f"{r[k]:.6f}", "best_s": f"{best[k]:.6f}",
                             "regret": f"{reg[k]:.3f}", "right": int(reg[k] <= RIGHT)})
        md += ["", f"Learned tree on all {len(ks)} kernels (for reading only; the table uses "
               f"LOOCV): {describe(whole)}", ""]
    seq_cost = {}
    for k in feats:
        if (k, "seq", 1) in t4 and (k, "p05-naive", 4) in t4:
            seq_cost[k] = t4[k, "seq", 1] + t4.get((k, "p05-naive", 4), 0)
    md += ["## Setup cost on a new machine", "",
           "- Analytic: the calibration microbenchmarks (`eval/calibrate/`, one notebook "
           "run: a few minutes on the T4), then no runs of the application.",
           f"- Learned: a training set, i.e. both pure strategies of every training kernel "
           f"measured on that machine: {sum(seq_cost.values()) / 60:.1f} min of kernel time "
           f"for one run of each on the T4 at LARGE (min of 3 runs: x3), before building "
           f"and checking, and again for each new machine or input size.", ""]
    with open(os.path.join(RESULTS, "accuracy.md"), "w") as f:
        f.write("\n".join(md) + "\n")
    with open(os.path.join(RESULTS, "accuracy.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    print("\n".join(md))


def describe(tree):
    if not isinstance(tree, tuple):
        return "parallel" if tree else "sequential"
    f, th, l, r = tree
    return f"if {FEATURE_NAMES[f]} <= {th:.3g} then ({describe(l)}) else ({describe(r)})"


if __name__ == "__main__":
    sys.exit(main())
