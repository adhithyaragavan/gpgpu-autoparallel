#!/usr/bin/env python3
"""Phase 3.2: P05 vs the expert OpenMP version of XSBench (CPU, this machine).

    eval/xsbench/run.py [--reps N] [--threads 4,10] [--configs a,b] [--out CSV]
                        [--p05-flags "..."]

1. Strip every `#pragma omp` line from XSBench's openmp-threading sources
   (fetched by fetch_xsbench.sh at a pinned commit). Each pragma line becomes
   an empty line, so every loop keeps its line number.
2. Run P05 on the six stripped files together (cross-file calls resolved),
   gated, with -machine machine/m4.json, writing a rewrite and -reasons.
3. Coverage: for each loop the expert annotated (`#pragma omp parallel for`),
   P05's verdict and target there, or its rejection categories; also loops P05
   parallelizes that the expert does not. The expert's other constructs (the
   quicksort's tasks) are listed as out of P05's scope: it emits loop
   pragmas only.
4. Build seq (the stripped sources), expert (the originals) and p05 (the
   rewrite) with the same compiler and flags (-O3 -fopenmp -DOPENMP: the
   driver code is identical, only the pragmas differ). Run each
   configuration; the verification checksum of every run must equal the
   sequential one. XSBench's own "Runtime" (the lookup kernel, without
   initialization) and the process wall time (initialization included) are
   recorded, min over the repetitions, which interleave the variants; the
   1-minute load average after each run is recorded too.

Results go to eval/xsbench/results/<name>.csv; the coverage table to
results/coverage.txt (with --p05-flags, e.g. an ablation's
"-iter-locals=off": to <out>-coverage.txt next to the CSV).
"""
import argparse
import csv
import json
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
WORK = os.path.join(HERE, "work")
SRC = os.path.join(WORK, "xsbench", "openmp-threading")
TOOL = os.path.join(REPO, "build", "p05tool")
MACHINE = os.path.join(REPO, "machine", "m4.json")
CC = "/opt/homebrew/opt/llvm/bin/clang"
FILES = ["Simulation.c", "GridInit.c", "Materials.c", "XSutils.c", "io.c", "Main.c"]
CFLAGS = ["-O3", "-std=gnu99", "-DOPENMP", "-fopenmp"]
LINK = ["-L/opt/homebrew/opt/llvm/lib", "-Wl,-rpath,/opt/homebrew/opt/llvm/lib", "-lm"]
# name -> XSBench arguments. Problem sizes are XSBench's own presets.
CONFIGS = {
    "event-unionized-small": ["-m", "event", "-s", "small"],
    "event-hash-large": ["-m", "event", "-G", "hash"],
    "history-unionized-small": ["-m", "history", "-s", "small"],
    "event-opt1-small": ["-m", "event", "-k", "1", "-s", "small"],
    "event-nuclide-small": ["-m", "event", "-G", "nuclide", "-s", "small"],
}
PRAGMA = re.compile(r"^\s*#\s*pragma\s+omp\b(.*)$")


def sdk():
    r = subprocess.run(["xcrun", "--show-sdk-path"], capture_output=True, text=True)
    return ["-isysroot", r.stdout.strip()] if r.returncode == 0 else []


SYSROOT = sdk()


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def strip():
    """Stripped copy in work/seq; the expert's pragmas, by file."""
    seq = os.path.join(WORK, "seq")
    if os.path.exists(seq):
        shutil.rmtree(seq)
    os.makedirs(seq)
    expert = []  # (file, pragma line, loop line or None, text)
    for name in sorted(os.listdir(SRC)):
        if not name.endswith((".c", ".h")):
            continue
        lines = open(os.path.join(SRC, name)).read().split("\n")
        out = []
        for i, l in enumerate(lines, 1):
            m = PRAGMA.match(l)
            if not m:
                out.append(l)
                continue
            out.append("")
            text = "omp" + m.group(1).rstrip()
            loop = None
            if re.match(r"omp\s+parallel\s+for\b", text):
                for j in range(i, len(lines)):
                    if lines[j].strip():
                        loop = j + 1
                        assert lines[j].lstrip().startswith("for"), (name, j + 1)
                        break
            expert.append((name, i, loop, text))
        with open(os.path.join(seq, name), "w") as f:
            f.write("\n".join(out))
    return expert


def p05(flags=()):
    """P05's rewrite in work/p05 and its per-loop records."""
    src = os.path.join(WORK, "p05-src")
    dst = os.path.join(WORK, "p05")
    for d in (src, dst):
        if os.path.exists(d):
            shutil.rmtree(d)
    shutil.copytree(os.path.join(WORK, "seq"), src)
    reasons = os.path.join(src, "reasons.jsonl")
    r = run([TOOL, "-rewrite", "-machine=" + MACHINE, "-reasons=" + reasons] + list(flags) + FILES +
            ["--", "-std=gnu99"] + SYSROOT, cwd=src)
    if r.returncode != 0:
        sys.exit("p05tool failed: " + r.stderr[-600:])
    with open(os.path.join(src, "report.txt"), "w") as f:
        f.write(r.stdout)
    os.makedirs(dst)
    for name in os.listdir(src):
        if name.endswith(".h"):
            shutil.copy(os.path.join(src, name), dst)
    for name in FILES:
        rew = os.path.join(src, name[:-2] + ".omp.c")
        shutil.copy(rew if os.path.exists(rew) else os.path.join(src, name),
                    os.path.join(dst, name))
    loops = [json.loads(l) for l in open(reasons)]
    for d in loops:
        d["file"] = os.path.basename(d["file"])
    return loops, r.stdout


def guard_of(report, name, line):
    """The pragma P05 printed for a loop (its profitability line)."""
    m = re.search(re.escape(name) + r":" + str(line) + r":\d+\n(.*?)(?=\n/|\Z)",
                  report, re.S)
    if not m:
        return ""
    g = re.search(r"profitability : (.*)", m.group(1))
    return g.group(1) if g else ""


def coverage(expert, loops, report):
    by = {(d["file"], d["line"]): d for d in loops}
    rows, lines = [], []
    lines.append("Expert constructs in XSBench openmp-threading (ba08e52) and P05 there")
    lines.append("")
    matched = 0
    nloops = 0
    for name, pl, loop, text in expert:
        if loop is None:
            lines.append(f"  {name}:{pl:<4} {text:<55} not a loop construct (P05 emits loop pragmas only)")
            continue
        nloops += 1
        d = by.get((name, loop))
        if d is None:
            verdict = "NOT ANALYZED"
        elif d["target"] in ("CPU_PARALLEL", "GPU_OFFLOAD"):
            matched += 1
            verdict = "MATCHED  " + guard_of(report, name, loop)
        else:
            cats = sorted({r["category"] for r in d["reasons"]})
            verdict = f"missed   {d['safety']} {d['target']}: " + ", ".join(cats)
        lines.append(f"  {name}:{loop:<4} {text:<55} {verdict}")
        rows.append((name, loop, text, verdict))
    lines.append("")
    lines.append(f"Expert loop constructs matched: {matched} of {nloops}")
    expert_loops = {(n, l) for n, _, l, _ in expert if l}
    extra = [d for d in loops if d["target"] in ("CPU_PARALLEL", "GPU_OFFLOAD")
             and (d["file"], d["line"]) not in expert_loops]
    lines.append(f"Loops P05 parallelizes that the expert does not: {len(extra)}")
    for d in extra:
        lines.append(f"  {d['file']}:{d['line']:<4} in {d['function']}: "
                     + guard_of(report, d["file"], d["line"]))
    safe = sum(d["safety"] == "SAFE" for d in loops)
    lines.append(f"P05 loops analyzed: {len(loops)}, SAFE {safe}")
    return "\n".join(lines) + "\n"


def build():
    bins = os.path.join(WORK, "bin")
    os.makedirs(bins, exist_ok=True)
    for variant, d in (("seq", "seq"), ("expert", SRC), ("p05", "p05")):
        d = d if os.path.isabs(d) else os.path.join(WORK, d)
        out = os.path.join(bins, variant)
        r = run([CC] + CFLAGS + SYSROOT + [os.path.join(d, f) for f in FILES] +
                ["-o", out] + LINK)
        if r.returncode != 0:
            sys.exit(f"build of {variant} failed: " + r.stderr[-1500:])
    return bins


def once(binary, args, threads):
    t0 = time.perf_counter()
    r = run([binary] + args + ["-t", str(threads)])
    wall = time.perf_counter() - t0
    rt = re.search(r"Runtime:\s+([0-9.]+) seconds", r.stdout)
    ck = re.search(r"Verification checksum: (\d+)", r.stdout)
    if r.returncode != 0 or not rt or not ck:
        return None
    return float(rt.group(1)), wall, int(ck.group(1))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--threads", default="4,10")
    ap.add_argument("--configs", default=",".join(CONFIGS))
    ap.add_argument("--out", default=os.path.join(HERE, "results", "m4.csv"))
    ap.add_argument("--p05-flags", default="", help="extra p05tool flags (ablations)")
    a = ap.parse_args()
    if not os.path.isdir(SRC):
        sys.exit("run eval/xsbench/fetch_xsbench.sh first")
    expert = strip()
    flags = a.p05_flags.split()
    loops, report = p05(flags)
    cov = coverage(expert, loops, report)
    if flags:
        cov = "p05tool flags: " + " ".join(flags) + "\n" + cov
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    cpath = (os.path.splitext(a.out)[0] + "-coverage.txt" if flags
             else os.path.join(os.path.dirname(a.out), "coverage.txt"))
    with open(cpath, "w") as f:
        f.write(cov)
    print(cov)
    bins = build()
    threads = [int(t) for t in a.threads.split(",")]
    rows = []
    for cfg in a.configs.split(","):
        args = CONFIGS[cfg]
        plan = [("seq", 1)] + [(v, t) for t in threads for v in ("expert", "p05")]
        # Repetitions interleave the variants, so a burst of other load on
        # the machine hits all of them alike; min over the repetitions.
        res = {k: [] for k in plan}
        loads = {k: [] for k in plan}
        for _ in range(a.reps):
            for k in plan:
                res[k].append(once(os.path.join(bins, k[0]), args, k[1]))
                loads[k].append(os.getloadavg()[0])
        ref = None
        for variant, t in plan:
            ok = [x for x in res[(variant, t)] if x]
            status = "ok" if len(ok) == a.reps else "fail"
            cks = {x[2] for x in ok}
            if variant == "seq":
                ref = next(iter(cks)) if len(cks) == 1 else None
                correct = "ref"
            else:
                correct = "yes" if ref is not None and cks == {ref} else "NO"
            row = {"config": cfg, "variant": variant, "threads": t, "status": status,
                   "runtime_s": min(x[0] for x in ok) if ok else "",
                   "wall_s": round(min(x[1] for x in ok), 3) if ok else "",
                   "checksum": ",".join(map(str, sorted(cks))),
                   "correct": correct,
                   "runtimes": " ".join(str(x[0]) for x in ok),
                   "load1": " ".join(f"{l:.1f}" for l in loads[(variant, t)])}
            rows.append(row)
            print(f"{cfg:<26} {variant:<7} T{t:<3} runtime {row['runtime_s']:>8} s  "
                  f"wall {row['wall_s']:>8} s  checksum {row['checksum']} {correct}  "
                  f"load {row['load1']}", flush=True)
    with open(a.out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    print("\nspeedup over seq (kernel runtime; wall incl. init in parentheses):")
    seqt = {r["config"]: r for r in rows if r["variant"] == "seq"}
    for cfg in a.configs.split(","):
        for t in threads:
            e = next(r for r in rows if r["config"] == cfg and r["variant"] == "expert" and r["threads"] == t)
            p = next(r for r in rows if r["config"] == cfg and r["variant"] == "p05" and r["threads"] == t)
            s = seqt[cfg]
            if not (e["runtime_s"] and p["runtime_s"] and s["runtime_s"]):
                continue
            se, sp = s["runtime_s"] / e["runtime_s"], s["runtime_s"] / p["runtime_s"]
            we, wp = s["wall_s"] / e["wall_s"], s["wall_s"] / p["wall_s"]
            print(f"  {cfg:<26} T{t:<3} expert {se:5.2f}x ({we:4.2f}x)  p05 {sp:5.2f}x ({wp:4.2f}x)"
                  f"  p05/expert {sp / se:5.2f}")


if __name__ == "__main__":
    main()
