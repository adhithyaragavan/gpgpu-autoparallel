#!/usr/bin/env python3
"""Phase 3.3: static ablations. Each of P05's rules turned off on its own, on
PolyBench/C 4.2.1 (kernel_* functions), XSBench and CoMD (pragmas stripped).

    python3 eval/ablation/coverage.py [--suites polybench,xsbench,comd] [--jobs 8]

Needs the fetched suites (eval/llm_baseline/fetch_polybench.sh,
eval/xsbench/fetch_xsbench.sh, eval/comd/fetch_comd.sh) and build/p05tool.
The stripped XSBench and CoMD sources are made by those harnesses' own
strip(), so the inputs are the ones their run.py analyses.

Every configuration runs P05 the way the suite's harness does (gated,
-machine machine/m4.json; CoMD with -whole-program), plus the
configuration's flags. Per suite and configuration:

  analyzed    loops in scope (PolyBench: inside kernel_* functions)
  safe        loops proven SAFE (with or without a run-time guard)
  outer       SAFE loops with no SAFE loop around them: the parallelism
              found, without counting inner loops of the same nest
  par         loops given a pragma (CPU or GPU) with no such loop around
              them: what the gated rewrite emits
  expert      XSBench/CoMD: the expert's `omp parallel for` loops that are
              SAFE / given a pragma (XSBench 5 loops, CoMD 15)
  lost/gained loops whose SAFE verdict differs from the default run

Analysis rules ("rule" table): each off-switch is the flag the rule was
added with; every one is documented as byte-identical to the commit before
the rule. -alias=assume is not a rule off: it is Phase 1.6's baseline
(assume no two named pointers overlap; unsound), byte-identical to the
tool before the alias analysis. Rules built on the alias analysis are off
with it too: the -iter-locals/-typed-reads oracle and fresh-write test
(no AliasAnalyzer, SafetyAnalysis), and the inspector retry of
-bound-checks (main.cpp, Check mode only); so it can lose loops (XSBench:
the -iter-locals set; CoMD: the -bound-checks set). Loops SAFE behind a
run-time overlap guard stay SAFE either way, so guards are not visible
here (the report's "alias guard" lines count them).

Losing an outermost SAFE loop makes the SAFE loops inside it outermost,
so outer and par can rise when a rule is off: read lost (outer) first.

Decision rules ("decision" table): flags that change only where a loop
runs or how it is guarded, never SAFE. Counted as loops whose target or
pragma changes against the default, on the CPU machine (m4.json) and on
the GPU machine (kaggle-t4.json); their effect on run time is measured
by eval/ablation/timing.py, not here.

Writes eval/ablation/results/coverage.csv, coverage.md (tables) and
coverage-loops.txt (which loops each rule recovers); with only some
suites, coverage-<suites>.*. It re-strips XSBench and CoMD into their
work/seq (as their run.py does): don't run it alongside those harnesses.
"""
import argparse
import concurrent.futures as cf
import csv
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
WORK = os.path.join(HERE, "work")
RESULTS = os.path.join(HERE, "results")
TOOL = os.path.join(REPO, "build", "p05tool")
M4 = os.path.join(REPO, "machine", "m4.json")
T4 = os.path.join(REPO, "machine", "kaggle-t4.json")
PB = os.path.join(REPO, "eval", "llm_baseline", "work", "polybench")
CLANG_INC = "/opt/homebrew/opt/llvm/lib/clang/22/include"

# (name, flags, phase that added the rule, what it does)
RULES = [
    ("default", [], "", "all rules on"),
    ("ipa=coarse", ["-ipa=coarse"], "1.5",
     "call-site summaries off: any callee write blocks the loop"),
    ("value-bounds=off", ["-value-bounds=off"], "2.5", "bounds of i%3, x&7, i/2, j*j"),
    ("size-bounds=off", ["-size-bounds=off"], "2.5", "access range from the array's size"),
    ("tri-ranges=off", ["-tri-ranges=off"], "2.5", "triangular range ends bounded"),
    ("sibling-ranges=off", ["-sibling-ranges=off"], "2.5", "span of sibling loops' ranges"),
    ("reuse-counters=off", ["-reuse-counters=off"], "2.5", "counter reused by sibling loops"),
    ("field-bases=off", ["-field-bases=off"], "2.5", "s->a[i] as a base"),
    ("field-scalars=off", ["-field-scalars=off"], "2.5", "integer fields as symbols"),
    ("known-functions=off", ["-known-functions=off"], "2.5", "builtin const functions (sqrt, ...)"),
    ("cross-tu=off", ["-cross-tu=off"], "2.5", "callees from other files"),
    ("linked-counters=off", ["-linked-counters=off"], "2.5", "for (a = .., b = ..; ..; a++, b++)"),
    ("bound-checks=off", ["-bound-checks=off"], "2.5", "inspector for inner bound B[iv]"),
    ("box-offsets=off", ["-box-offsets=off"], "3.2", "v = S; v < S + X boxes"),
    ("iter-locals=off", ["-iter-locals=off"], "3.2", "objects declared in the body"),
    ("typed-reads=off", ["-typed-reads=false"], "3.2", "unnamed reads no write may alias by type"),
    ("field-allocs=off", ["-field-allocs=false"], "3.2", "fields holding own allocations (whole-program)"),
    ("row-args=off", ["-row-args=off"], "4", "rows of 2-D arrays passed to callees"),
    ("whole-program=off", ["-whole-program=false"], "1.6", "no closed-world proofs (CoMD only)"),
    ("all rules off", ["-ipa=coarse", "-value-bounds=off", "-size-bounds=off", "-tri-ranges=off",
                       "-sibling-ranges=off", "-reuse-counters=off", "-field-bases=off",
                       "-field-scalars=off", "-known-functions=off", "-cross-tu=off",
                       "-linked-counters=off", "-bound-checks=off", "-box-offsets=off",
                       "-iter-locals=off", "-typed-reads=false", "-field-allocs=false",
                       "-row-args=off", "-whole-program=false"], "", "Phase 1.6 core: affine tests, alias proofs"),
    ("+fp-reductions", ["-fp-reductions"], "1.4", "floating-point reductions allowed (opt-in)"),
    ("alias=assume (unsound)", ["-alias=assume"], "1.6",
     "Phase 1.6 baseline: named pointers assumed apart; rules on the alias analysis off too"),
]
# (name, flags, machines); flags None = no -machine (the built-in defaults).
# naive, hoisting, map sizing and GPU alias checks only matter with a GPU.
DECISIONS = [
    ("default", [], ("m4", "t4")),
    ("policy=naive", ["-policy", "naive"], ("t4",)),
    ("policy=all-cpu", ["-policy", "all-cpu"], ("m4", "t4")),
    ("machine=built-in", None, ("m4", "t4")),
    # The built-in CPU numbers without a GPU: the uncalibrated model on the M4.
    ("machine=builtin-cpu", ["-machine=" + os.path.join(HERE, "builtin-cpu.json")], ("m4",)),
    ("symbolic-trips=off", ["-symbolic-trips=off"], ("m4", "t4")),
    ("fixed-sections=off", ["-fixed-sections=off"], ("m4", "t4")),
    # m4.json has no strided_* keys, so -strided never prices anything there.
    ("strided=off", ["-strided=off"], ("t4",)),
    ("box-work=off", ["-box-work=false"], ("m4", "t4")),
    ("cpu-branches=off", ["-cpu-branches=off"], ("m4", "t4")),
    # Phase 4: callee loops priced by their length at the call, and the
    # calling loop keeps its pragma over a callee's GPU loop.
    ("callee-trips=off", ["-callee-trips=off"], ("m4", "t4")),
    ("outer-wins=off", ["-outer-wins=off"], ("m4", "t4")),
    ("maps=bound", ["-maps=bound"], ("m4", "t4")),
    ("hoist=off", ["-hoist=off"], ("t4",)),
    ("gpu-alias-checks=off", ["-gpu-alias-checks=off"], ("t4",)),
    # Phase 3.3: before -hoist-checks, a region needed its arrays statically
    # apart, which PolyBench's pointer parameters never are (main passes
    # malloc'd arrays): hoisting never fired gated. -hoist-checks tests the
    # hulls apart in the region's condition; -hoist-macros lets a macro
    # bound (`_PB_TSTEPS`) into it (both off = the earlier behaviour).
    ("hoist-checks=off", ["-hoist-checks=off"], ("t4",)),
    ("hoist-macros=off", ["-hoist-macros=off"], ("t4",)),
    ("policy=naive,hoist=off", ["-policy", "naive", "-hoist=off"], ("t4",)),
    # Phase 3.3: GPU compute scaled by S / P below saturation (only with
    # saturation_iterations in the machine file; static counts change only
    # through guards, so expect "same" here: the T4 run measures it).
    ("gpu-occupancy=off", ["-gpu-occupancy=off"], ("t4",)),
]
MACHINES = {"m4": M4, "t4": T4}
# Rows compared against another row than the default (same machine).
BASE = {"policy=naive,hoist=off": "policy=naive"}


def sdk():
    r = subprocess.run(["xcrun", "--show-sdk-path"], capture_output=True, text=True)
    return ["-isysroot", r.stdout.strip()] if r.returncode == 0 else []


SYSROOT = sdk()


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def kernel_spans(text):
    """[(first, last)] lines of each kernel_* function (as eval/polybench/run.py)."""
    lines = text.split("\n")
    spans = []
    for i, l in enumerate(lines):
        if re.match(r"\s*(static\s+)?void\s+kernel_\w+\s*\(", l):
            depth, started = 0, False
            for j in range(i, len(lines)):
                depth += lines[j].count("{") - lines[j].count("}")
                started |= "{" in lines[j]
                if started and depth == 0:
                    spans.append((i + 1, j + 1))
                    break
    return spans


class Unit:
    """One p05tool invocation's input: a suite's file set."""

    def __init__(self, suite, name, cwd, files, cargs, base, scope=None, expert=()):
        self.suite, self.name, self.cwd, self.files = suite, name, cwd, files
        self.cargs, self.base, self.scope, self.expert = cargs, base, scope, set(expert)


def units(suites):
    out = []
    if "polybench" in suites:
        if not os.path.isdir(PB):
            sys.exit("run eval/llm_baseline/fetch_polybench.sh first")
        for l in open(os.path.join(PB, "utilities", "benchmark_list")):
            kpath = l.strip()[2:]
            if not kpath:
                continue
            src = os.path.join(PB, kpath)
            spans = kernel_spans(open(src).read())
            out.append(Unit("polybench", os.path.basename(kpath)[:-2], os.path.dirname(src),
                            [src], ["-DLARGE_DATASET", "-I", os.path.dirname(src), "-I",
                                    os.path.join(PB, "utilities")] + SYSROOT, [],
                            scope=lambda f, line, s=spans: any(a <= line <= b for a, b in s)))
    if "xsbench" in suites:
        xs = load("xs_run", os.path.join(REPO, "eval", "xsbench", "run.py"))
        if not os.path.isdir(xs.SRC):
            sys.exit("run eval/xsbench/fetch_xsbench.sh first")
        expert = xs.strip()
        seq = os.path.join(xs.WORK, "seq")
        out.append(Unit("xsbench", "xsbench", seq, xs.FILES, ["-std=gnu99"] + SYSROOT, [],
                        expert=[(n, l) for n, _, l, _ in expert if l]))
    if "comd" in suites:
        cm = load("comd_run", os.path.join(REPO, "eval", "comd", "run.py"))
        if not os.path.isdir(cm.SRC):
            sys.exit("run eval/comd/fetch_comd.sh first")
        expert = cm.strip()
        seq = os.path.join(cm.WORK, "seq")
        out.append(Unit("comd", "comd", seq, cm.cfiles(seq),
                        ["-std=c99", "-DDOUBLE", "-I" + CLANG_INC] + SYSROOT, ["-whole-program"],
                        expert=[(n, l) for n, _, l, _ in expert if l]))
        # The CoMD harness's second run: the expert's reductions are all
        # floating point, so rules that only matter there show only with it.
        out.append(Unit("comd+fp", "comd", seq, cm.cfiles(seq),
                        ["-std=c99", "-DDOUBLE", "-I" + CLANG_INC] + SYSROOT,
                        ["-whole-program", "-fp-reductions"],
                        expert=[(n, l) for n, _, l, _ in expert if l]))
    return out


def parse(report):
    """(file, line) -> parent line, and (file, line) -> profitability text."""
    parent, prof, key = {}, {}, None
    for ln in report.splitlines():
        h = re.match(r"\S*?([^/\s]+\.c):(\d+):\d+$", ln)
        if h:
            key = (h.group(1), int(h.group(2)))
            continue
        if key is None:
            continue
        m = re.match(r"\s*nest\s*: depth \d+, parent (\d+):", ln)
        if m:
            parent[key] = int(m.group(1))
        m = re.match(r"\s*profitability\s*: (.*)", ln)
        if m:
            prof[key] = m.group(1).strip()
    return parent, prof


def rewrite_lines(d, files, spans_only):
    """Lines of each input's rewrite in d, or of the input itself where P05
    wrote none (unchanged); PolyBench: inside kernel_* functions only."""
    out = []
    for f in sorted(os.path.basename(f) for f in files):
        rew = os.path.join(d, f[:-2] + ".omp.c")
        text = open(rew if os.path.exists(rew) else os.path.join(d, f)).read()
        spans = kernel_spans(text) if spans_only else None
        out += [(f, l.strip()) for i, l in enumerate(text.split("\n"), 1)
                if l.strip() and (spans is None or any(a <= i <= b for a, b in spans))]
    return out


def analyse(u, tag, flags, machine, rewrite):
    """Run P05 once; per-loop records in scope, plus the rewrite's pragmas."""
    d = os.path.join(WORK, u.suite, u.name, tag.replace(" ", "_").replace("/", "_"))
    if os.path.exists(d):
        shutil.rmtree(d)
    os.makedirs(d)
    reasons = os.path.join(d, "reasons.jsonl")
    cmd = [TOOL] + u.base + (["-machine=" + machine] if machine else []) + flags
    cmd += ["-reasons=" + reasons]
    if rewrite:
        # -o only takes one file: copy the inputs and rewrite next to them.
        for f in u.files:
            shutil.copy(os.path.join(u.cwd, f), d)
        for h in os.listdir(u.cwd):
            if h.endswith(".h"):
                shutil.copy(os.path.join(u.cwd, h), d)
        cmd += ["-rewrite"] + [os.path.basename(f) for f in u.files]
        cwd = d
    else:
        cmd += u.files
        cwd = u.cwd
    r = subprocess.run(cmd + ["--"] + u.cargs, capture_output=True, text=True, cwd=cwd)
    if r.returncode != 0:
        raise RuntimeError(f"{u.name} {tag}: p05tool failed: {r.stderr[-400:]}")
    parent, prof = parse(r.stdout)
    loops = {}
    for l in open(reasons):
        x = json.loads(l)
        key = (os.path.basename(x["file"]), x["line"])
        if u.scope and not u.scope(*key):
            continue
        x["parent"] = parent.get(key)
        x["prof"] = prof.get(key, "")
        loops[key] = x
    # No .omp.c: nothing to rewrite, the file is unchanged.
    prag = rewrite_lines(d, u.files, u.scope is not None) if rewrite else []
    shutil.rmtree(d)
    return loops, prag


def inside(loops, key, pred):
    """A loop around key (same file) satisfies pred."""
    f, line = key
    seen = set()
    while loops.get((f, line), {}).get("parent") is not None and line not in seen:
        seen.add(line)
        line = loops[(f, line)]["parent"]
        if (f, line) in loops and pred(loops[(f, line)]):
            return True
    return False


def is_par(x):
    return x["target"] in ("CPU_PARALLEL", "GPU_OFFLOAD")


def metrics(u, loops):
    safe = {k for k, x in loops.items() if x["safety"] == "SAFE"}
    par = {k for k, x in loops.items() if is_par(x)}
    outer = {k for k in safe if not inside(loops, k, lambda x: x["safety"] == "SAFE")}
    top = {k for k in par if not inside(loops, k, is_par)}
    m = {"analyzed": len(loops), "safe": len(safe), "outer": len(outer), "par": len(top)}
    if u.expert:
        m["expert_safe"] = len(u.expert & safe)
        m["expert_par"] = len(u.expert & par)
    return m, safe


def emitted(loops):
    """Loops the rewrite gives a pragma: parallel, nothing parallel around them."""
    return {k for k, x in loops.items() if is_par(x) and not inside(loops, k, is_par)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--suites", default="polybench,xsbench,comd")
    ap.add_argument("--jobs", type=int, default=8)
    a = ap.parse_args()
    us = units(a.suites.split(","))
    suites = list(dict.fromkeys(u.suite for u in us))
    jobs = {}
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for u in us:
            for name, flags, _, _ in RULES:
                jobs[("rule", u.suite, u.name, name)] = ex.submit(
                    analyse, u, "rule-" + name, flags, M4, False)
            for name, flags, machines in DECISIONS:
                for mname in machines:
                    f, mach = (flags, MACHINES[mname]) if flags is not None else ([], None)
                    jobs[(mname, u.suite, u.name, name)] = ex.submit(
                        analyse, u, mname + "-" + name, f, mach, True)
        res = {k: v.result() for k, v in jobs.items()}

    os.makedirs(RESULTS, exist_ok=True)
    rows, detail = [], []
    members = {s: [u for u in us if u.suite == s] for s in suites}

    def total(table, suite, name):
        tot, safe, outer = {}, set(), set()
        for u in members[suite]:
            loops, _ = res[(table, suite, u.name, name)]
            m, s = metrics(u, loops)
            for k, v in m.items():
                tot[k] = tot.get(k, 0) + v
            safe |= {(u.name,) + k for k in s}
            outer |= {(u.name,) + k for k in s
                      if not inside(loops, k, lambda x: x["safety"] == "SAFE")}
        return tot, safe, outer

    def tag(suite, k):
        return f"{k[1]}:{k[2]}" + (f" ({k[0]})" if suite.startswith("polybench") else "")

    for suite in suites:
        _, base_safe, base_outer = total("rule", suite, "default")
        for name, _, phase, what in RULES:
            tot, safe, _ = total("rule", suite, name)
            lost, gained = sorted(base_safe - safe), sorted(safe - base_safe)
            rows.append(dict(table="rule", suite=suite, config=name, phase=phase, what=what,
                             **tot, lost=len(lost), lost_outer=len(base_outer - safe),
                             gained=len(gained), gpu="", changed="", rewrite_lines=""))
            if lost or gained:
                detail.append(f"[{suite}] {name}: SAFE {len(base_safe)} -> {len(safe)}")
                detail += [f"  lost   {tag(suite, k)}" + (" (outer)" if k in base_outer else "")
                           for k in lost]
                detail += [f"  gained {tag(suite, k)}" for k in gained]
        for name, flags, machines in DECISIONS:
            for mname in machines:
                tot, _, _ = total(mname, suite, name)
                changed = plines = gpu = 0
                for u in members[suite]:
                    loops, prag = res[(mname, suite, u.name, name)]
                    bl, bp = res[(mname, suite, u.name, BASE.get(name, "default"))]
                    em, bem = emitted(loops), emitted(bl)
                    # Loops the rewrite gives a pragma in either run whose
                    # target or guard differs.
                    changed += sum(1 for k in em | bem
                                   if (loops[k]["target"], loops[k]["prof"]) !=
                                   (bl[k]["target"], bl[k]["prof"]))
                    ca, cb = Counter(prag), Counter(bp)
                    plines += sum(((ca - cb) + (cb - ca)).values())
                    gpu += sum(1 for k in em if loops[k]["target"] == "GPU_OFFLOAD")
                rows.append(dict(table="decision-" + mname, suite=suite, config=name, phase="",
                                 what="", **tot, lost="", lost_outer="", gained="", gpu=gpu,
                                 changed=changed, rewrite_lines=plines))
    stem = "coverage" if set(suites) >= {"polybench", "xsbench", "comd"} else \
        "coverage-" + "-".join(s for s in suites if "+" not in s)
    fields = ["table", "suite", "config", "phase", "what", "analyzed", "safe", "outer", "par",
              "expert_safe", "expert_par", "lost", "lost_outer", "gained", "gpu", "changed",
              "rewrite_lines"]
    with open(os.path.join(RESULTS, stem + ".csv"), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, restval="")
        w.writeheader()
        w.writerows(rows)
    with open(os.path.join(RESULTS, stem + "-loops.txt"), "w") as f:
        f.write("\n".join(detail) + "\n")
    md = tables(rows, suites)
    with open(os.path.join(RESULTS, stem + ".md"), "w") as f:
        f.write(md)
    print(md)


def tables(rows, suites):
    by = {(r["table"], r["suite"], r["config"]): r for r in rows}
    out = ["# Static ablations (eval/ablation/coverage.py)", ""]
    out.append("Analysis rules off one at a time (machine/m4.json, gated). PolyBench: loops "
               "in the kernel_* functions of 30 kernels; comd+fp: CoMD with -fp-reductions. "
               "Cells: SAFE loops / outermost SAFE loops (no SAFE loop around them) / loops "
               "given a pragma; expert: the expert's `parallel for` loops SAFE / given a "
               "pragma (XSBench 5, CoMD 15); lost: default-SAFE loops no longer SAFE "
               "(outermost ones in parentheses), +n: loops SAFE only with the flag. Read lost "
               "first: when an outermost loop is lost, the SAFE loops inside it become "
               "outermost, so outer/par can rise. alias=assume is Phase 1.6's unsound "
               "baseline, with the rules built on the alias analysis (iter-locals, "
               "typed-reads, the bound-check inspector) off too.")
    out.append("")
    head = ["rule off", "phase"]
    for s in suites:
        head += [s] + (["expert"] if by[("rule", s, "default")].get("expert_safe", "") != "" else []) + ["lost"]
    out.append("| " + " | ".join(head) + " |")
    out.append("|" + "---|" * len(head))
    for name, _, phase, _ in RULES:
        cells = [name, phase]
        for s in suites:
            r = by[("rule", s, name)]
            cells.append(f"{r['safe']}/{r['outer']}/{r['par']}")
            if r.get("expert_safe", "") != "":
                cells.append(f"{r['expert_safe']}/{r['expert_par']}")
            c = f"{r['lost']} ({r['lost_outer']})" if r["lost"] else "0"
            cells.append(c + (f" +{r['gained']}" if r["gained"] else ""))
        out.append("| " + " | ".join(cells) + " |")
    out.append("")
    out.append("Decision flags (never change SAFE), on the CPU machine (m4.json) and the GPU "
               "machine (kaggle-t4.json): par = loops given a pragma; gpu = of those, sent to "
               "the GPU; changed = loops given a pragma in either run whose target or guard "
               "differs from the default on the same machine (naive,hoist=off: from naive) / "
               "lines of the rewrite that differ (hoisting and branches show only there). "
               "strided=off runs on t4 only: m4.json has no column-walk costs.")
    out.append("")
    head = ["flag", "machine"]
    for s in suites:
        head += [f"{s} par/gpu", "changed"]
    out.append("| " + " | ".join(head) + " |")
    out.append("|" + "---|" * len(head))
    for mname in ("m4", "t4"):
        for name, _, machines in DECISIONS:
            if mname not in machines:
                continue
            cells = [name, mname]
            for s in suites:
                r = by[("decision-" + mname, s, name)]
                cells += [f"{r['par']}/{r['gpu']}", f"{r['changed']}/{r['rewrite_lines']}"]
            out.append("| " + " | ".join(cells) + " |")
    return "\n".join(out) + "\n"


if __name__ == "__main__":
    main()
