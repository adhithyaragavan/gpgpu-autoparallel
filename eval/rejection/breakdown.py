#!/usr/bin/env python3
"""Phase 3 item 4: the rejection breakdown, and what the tool's hints fix.

    python3 eval/rejection/breakdown.py [--suites polybench xsbench comd]

Same inputs as eval/ablation/coverage.py (PolyBench kernels' kernel_*
functions, XSBench and CoMD with their expert pragmas stripped; CoMD with
-whole-program, as its harness runs it), default flags, -machine m4.json.
For every loop P05 does not prove SAFE (Rejection.h):

  categories  every category among its reasons
  primary     the first of them in PRIORITY: what blocks it before anything
              else is looked at (a loop with an opaque callee is counted
              there, not under the dependence its callee also leaves open)
  fixable     every reason carries a hint that claims to fix it
  fixed       the hints' edits applied to a copy of the inputs (and their
              flags added), P05 run again: the loop is now SAFE. Each loop's
              hints are applied alone. An edit outside the suite's own files
              counts as unverified, as in scripts/check_hints.py.

Writes results/rejection.csv (one row per rejected loop), rejection.md
(tables) and rejection.json (counts the figure is drawn from; see
plot.py). Re-strips the XSBench/CoMD work directories, like coverage.py:
don't run it alongside those harnesses.
"""
import argparse
import collections
import csv
import json
import os
import shutil
import subprocess
import sys
import tempfile
import importlib.util

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
RESULTS = os.path.join(HERE, "results")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


cov = load("coverage", os.path.join(REPO, "eval", "ablation", "coverage.py"))

# Rejection.h's categories, the most basic blocker first: the shape of the
# loop and what it calls come before what its accesses look like, and those
# before what the dependence tests concluded about them.
PRIORITY = ["loop-shape", "early-exit", "indirect-call", "opaque-callee", "recursion",
            "atomic-or-asm", "callee-side-effect", "unknown-base", "indirect-subscript",
            "non-affine-subscript", "pointer-overlap", "array-dependence",
            "scalar-dependence", "unproven-dependence", "shared-scalar", "live-out-scalar",
            "fp-reduction", "other"]


def primary(cats):
    known = [c for c in PRIORITY if c in cats]
    return known[0] if known else sorted(cats)[0] if cats else "other"


def key3(x):
    return (os.path.basename(x["file"]), x["function"], x["line"])


def try_hints(u, x, machine):
    """'fixed', 'not-fixed', 'unverified' or 'does-not-compile' for loop x."""
    edits = collections.defaultdict(dict)  # basename -> offset -> text
    flags = []
    cwd_files = set(os.listdir(u.cwd))
    for r in x["reasons"]:
        for e in r["hint"]["edits"]:
            if "flag" in e:
                if e["flag"] not in flags:
                    flags.append(e["flag"])
                continue
            path = os.path.realpath(e["file"] if os.path.isabs(e["file"])
                                    else os.path.join(u.cwd, e["file"]))
            if os.path.dirname(path) != os.path.realpath(u.cwd) or \
                    os.path.basename(path) not in cwd_files:
                return "unverified"
            edits[os.path.basename(path)][e["offset"]] = e["insert"]
    d = tempfile.mkdtemp(prefix="hints.")
    try:
        for f in cwd_files:
            if f.endswith((".c", ".h")):
                shutil.copy(os.path.join(u.cwd, f), d)
        for f, es in edits.items():
            src = open(os.path.join(d, f), "rb").read()
            for off in sorted(es, reverse=True):
                src = src[:off] + es[off].encode() + src[off:]
            open(os.path.join(d, f), "wb").write(src)
        reasons = os.path.join(d, "after.jsonl")
        cmd = [cov.TOOL] + u.base + ["-machine=" + machine] + flags + \
              ["-reasons=" + reasons] + [os.path.basename(f) for f in u.files]
        r = subprocess.run(cmd + ["--"] + u.cargs, capture_output=True, text=True, cwd=d)
        if r.returncode != 0 or " error: " in r.stderr or not os.path.exists(reasons):
            return "does-not-compile"
        after = [json.loads(l) for l in open(reasons) if l.strip()]
        match = [y for y in after if key3(y) == key3(x)]
        return "fixed" if len(match) == 1 and match[0]["safety"] == "SAFE" else "not-fixed"
    finally:
        shutil.rmtree(d, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--suites", nargs="*", default=["polybench", "xsbench", "comd"])
    a = ap.parse_args()
    os.makedirs(RESULTS, exist_ok=True)
    rows, per = [], []
    for u in cov.units(a.suites):
        if u.suite == "comd+fp":
            continue  # the default run only: -fp-reductions is a hint here
        loops, _ = cov.analyse(u, "rejection", [], cov.M4, False)
        rej = {k: x for k, x in loops.items() if x["safety"] != "SAFE"}
        dup = collections.Counter(key3(x) for x in loops.values())
        for k, x in sorted(rej.items()):
            cats = sorted({r["category"] for r in x["reasons"]})
            outcome = ""
            if x["fixable"]:
                outcome = "unverified" if dup[key3(x)] > 1 else try_hints(u, x, cov.M4)
            hints = "; ".join(dict.fromkeys(r["hint"]["text"] for r in x["reasons"]
                                            if r.get("hint", {}).get("text")))
            rows.append({"suite": u.suite, "unit": u.name, "file": k[0], "line": k[1],
                         "function": x["function"], "safety": x["safety"],
                         "primary": primary(cats), "categories": " ".join(cats),
                         "fixable": int(bool(x["fixable"])), "hint_outcome": outcome,
                         "hints": hints})
        per.append((u.suite, u.name, len(loops), len(loops) - len(rej), len(rej)))
        print(f"{u.suite:9} {u.name:16} loops {len(loops):3}  rejected {len(rej):3}",
              file=sys.stderr)

    with open(os.path.join(RESULTS, "rejection.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)

    suites = list(dict.fromkeys(r["suite"] for r in rows))
    loops_by = collections.Counter()
    for s, _, n, safe, rj in per:
        loops_by[s, "loops"] += n
        loops_by[s, "safe"] += safe
        loops_by[s, "rejected"] += rj
    prim = collections.Counter((r["suite"], r["primary"]) for r in rows)
    anyc = collections.Counter((r["suite"], c) for r in rows for c in r["categories"].split())
    outc = collections.Counter((r["suite"], r["hint_outcome"]) for r in rows if r["fixable"])
    cats = [c for c in PRIORITY if any(anyc[s, c] for s in suites)]
    summary = {"suites": suites, "categories": cats,
               "loops": {s: loops_by[s, "loops"] for s in suites},
               "safe": {s: loops_by[s, "safe"] for s in suites},
               "rejected": {s: loops_by[s, "rejected"] for s in suites},
               "primary": {s: {c: prim[s, c] for c in cats} for s in suites},
               "any": {s: {c: anyc[s, c] for c in cats} for s in suites},
               "fixable": {s: sum(1 for r in rows if r["suite"] == s and r["fixable"])
                           for s in suites},
               "hint_outcome": {s: {o: outc[s, o] for o in
                                    ("fixed", "not-fixed", "unverified", "does-not-compile")}
                                for s in suites}}
    with open(os.path.join(RESULTS, "rejection.json"), "w") as f:
        json.dump(summary, f, indent=1)
        f.write("\n")

    L = ["# Rejection breakdown (Phase 3 item 4)", "",
         "Generated by `eval/rejection/breakdown.py` (default flags, -machine m4.json; CoMD "
         "-whole-program; PolyBench: kernel_* functions only). A loop counts once under its "
         "primary category (the first blocker in PRIORITY order); \"any\" counts every "
         "category among its reasons.", "",
         "| | " + " | ".join(suites) + " |", "|---|" + "---|" * len(suites)]
    for lab, key in (("loops", "loops"), ("SAFE", "safe"), ("rejected", "rejected")):
        L.append(f"| {lab} | " + " | ".join(str(summary[key][s]) for s in suites) + " |")
    L += ["", "| category | " + " | ".join(f"{s} primary (any)" for s in suites) + " |",
          "|---|" + "---|" * len(suites)]
    for c in cats:
        L.append(f"| {c} | " + " | ".join(f"{prim[s, c]} ({anyc[s, c]})" for s in suites) + " |")
    L += ["", "Hints (each fixable loop's own hints applied alone, P05 run again):", "",
          "| | " + " | ".join(suites) + " |", "|---|" + "---|" * len(suites),
          "| fixable (every reason has a fixing hint) | " +
          " | ".join(str(summary["fixable"][s]) for s in suites) + " |"]
    for o in ("fixed", "not-fixed", "unverified", "does-not-compile"):
        L.append(f"| {o} | " + " | ".join(str(outc[s, o]) for s in suites) + " |")
    with open(os.path.join(RESULTS, "rejection.md"), "w") as f:
        f.write("\n".join(L) + "\n")
    print("\n".join(L))
    return 1 if any(outc[s, "not-fixed"] or outc[s, "does-not-compile"] for s in suites) else 0


if __name__ == "__main__":
    sys.exit(main())
