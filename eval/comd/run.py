#!/usr/bin/env python3
"""Phase 3.2: P05 vs the expert OpenMP version of CoMD (CPU, this machine).

    eval/comd/run.py [--reps N] [--threads 4,10] [--configs a,b] [--out CSV]
                     [--no-time] [--p05-flags "..."]

1. Strip every `#pragma omp` line from CoMD's src-openmp sources (fetched by
   fetch_comd.sh at a pinned commit). Each pragma line becomes an empty line,
   so every loop keeps its line number. CoMD_info.h (made by CoMD's Makefile)
   is written with fixed contents.
2. Run P05 on all the stripped files together (cross-file calls resolved;
   -whole-program, since they are all of CoMD without MPI), gated, with
   -machine machine/m4.json, writing a rewrite and -reasons; once
   by default and once with -fp-reductions (the expert's reductions are all
   floating point; P05 keeps them behind that flag by default).
3. Coverage: for each loop the expert annotated, P05's verdict and target
   there (or its rejection categories), for both runs; also loops P05
   parallelizes that the expert does not (pragmas the rewrite emits: none
   inside another parallelized loop).
4. Build seq (stripped), expert (the originals), p05 and p05-fp with the same
   compiler and flags (-O3 -std=c99 -DDOUBLE -fopenmp, no MPI). Each run's
   energy table (total, potential, kinetic energy and temperature every
   printRate steps) must agree with the sequential run's to a relative 1e-9
   (reductions reorder sums; the expert's do too), and the atom counts
   exactly. CoMD's own "loop" timer (the time steps, without initialization)
   and the process wall time are recorded, min over the repetitions, which
   interleave the variants; the 1-minute load average too.

Results go to eval/comd/results/<name>.csv; the coverage table to
results/coverage.txt.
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
SRC = os.path.join(WORK, "comd", "src-openmp")
POTS = os.path.join(WORK, "comd", "pots")
TOOL = os.path.join(REPO, "build", "p05tool")
MACHINE = os.path.join(REPO, "machine", "m4.json")
CC = "/opt/homebrew/opt/llvm/bin/clang"
CLANG_INC = "/opt/homebrew/opt/llvm/lib/clang/22/include"  # omp.h, for parsing
CFLAGS = ["-O3", "-std=c99", "-DDOUBLE", "-fopenmp"]
LINK = ["-L/opt/homebrew/opt/llvm/lib", "-Wl,-rpath,/opt/homebrew/opt/llvm/lib", "-lm"]
INFO = """#ifndef CoMD_info_hpp
#define CoMD_info_hpp
#define CoMD_VARIANT "CoMD-openmp"
#define CoMD_HOSTNAME "host"
#define CoMD_KERNEL_NAME "'unknown'"
#define CoMD_KERNEL_RELEASE "'unknown'"
#define CoMD_PROCESSOR "'unknown'"
#define CoMD_COMPILER "'clang'"
#define CoMD_COMPILER_VERSION "'unknown'"
#define CoMD_CFLAGS "'-O3'"
#define CoMD_LDFLAGS "'-lm'"
#endif
"""
# name -> CoMD arguments (-N steps, -n print rate).
CONFIGS = {
    "lj-40": ["-x", "40", "-y", "40", "-z", "40", "-N", "100", "-n", "10"],
    "eam-40": ["-e", "-d", POTS, "-x", "40", "-y", "40", "-z", "40", "-N", "100", "-n", "10"],
}
VARIANTS = {"p05": [], "p05-fp": ["-fp-reductions"]}
PRAGMA = re.compile(r"^\s*#\s*pragma\s+omp\b(.*)$")


def sdk():
    r = subprocess.run(["xcrun", "--show-sdk-path"], capture_output=True, text=True)
    return ["-isysroot", r.stdout.strip()] if r.returncode == 0 else []


SYSROOT = sdk()


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def cfiles(d):
    return sorted(n for n in os.listdir(d) if n.endswith(".c"))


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
    with open(os.path.join(seq, "CoMD_info.h"), "w") as f:
        f.write(INFO)
    return expert


def p05(variant, flags):
    """P05's rewrite in work/<variant> and its per-loop records."""
    src = os.path.join(WORK, variant + "-src")
    dst = os.path.join(WORK, variant)
    for d in (src, dst):
        if os.path.exists(d):
            shutil.rmtree(d)
    shutil.copytree(os.path.join(WORK, "seq"), src)
    reasons = os.path.join(src, "reasons.jsonl")
    files = cfiles(src)
    # -whole-program: the inputs are all of CoMD (no MPI, no other files).
    r = run([TOOL, "-rewrite", "-whole-program", "-machine=" + MACHINE,
             "-reasons=" + reasons] + flags + files +
            ["--", "-std=c99", "-DDOUBLE", "-I" + CLANG_INC] + SYSROOT, cwd=src)
    if r.returncode != 0:
        sys.exit("p05tool failed: " + r.stderr[-600:])
    with open(os.path.join(src, "report.txt"), "w") as f:
        f.write(r.stdout)
    os.makedirs(dst)
    for name in os.listdir(src):
        if name.endswith(".h"):
            shutil.copy(os.path.join(src, name), dst)
    for name in files:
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


def verdict(d, report):
    if d is None:
        return False, "NOT ANALYZED"
    if d["target"] in ("CPU_PARALLEL", "GPU_OFFLOAD"):
        return True, "MATCHED  " + guard_of(report, d["file"], d["line"])
    cats = sorted({r["category"] for r in d["reasons"]})
    return False, f"missed   {d['safety']} {d['target']}" + (": " + ", ".join(cats) if cats else "")


def coverage(expert, runs):
    lines = ["Expert constructs in CoMD src-openmp (3d48396) and P05 there", ""]
    by = {v: {(d["file"], d["line"]): d for d in loops} for v, (loops, _) in runs.items()}
    matched = {v: 0 for v in runs}
    nloops = 0
    for name, pl, loop, text in expert:
        if loop is None:
            lines.append(f"  {name}:{pl:<4} {text:<45} not a loop construct")
            continue
        nloops += 1
        lines.append(f"  {name}:{loop:<4} {text}")
        for v, (loops, report) in runs.items():
            ok, s = verdict(by[v].get((name, loop)), report)
            matched[v] += ok
            lines.append(f"      {v:<7} {s}")
    lines.append("")
    expert_loops = {(n, l) for n, _, l, _ in expert if l}
    for v, (loops, report) in runs.items():
        lines.append(f"{v}: expert loop constructs matched: {matched[v]} of {nloops}")
        # Only pragmas the rewrite emits: a loop inside a parallelized loop
        # gets none (its parent's pragma covers it).
        par = {(d["file"], d["line"]) for d in loops
               if d["target"] in ("CPU_PARALLEL", "GPU_OFFLOAD")}
        parent = {}
        key = None
        for ln in report.splitlines():
            h = re.match(r"\S*?([^/\s]+\.c):(\d+):\d+$", ln)
            if h:
                key = (h.group(1), int(h.group(2)))
                continue
            m = re.match(r"\s*nest\s*: depth \d+, parent (\d+):", ln)
            if m and key:
                parent[key] = int(m.group(1))

        def covered(f, line):
            seen = set()
            while (f, line) in parent and line not in seen:
                seen.add(line)
                line = parent[(f, line)]
                if (f, line) in par:
                    return True
            return False
        extra = [d for d in loops if (d["file"], d["line"]) in par
                 and (d["file"], d["line"]) not in expert_loops
                 and not covered(d["file"], d["line"])]
        lines.append(f"{v}: loops P05 parallelizes that the expert does not: {len(extra)}")
        for d in extra:
            lines.append(f"  {d['file']}:{d['line']:<4} in {d['function']}: "
                         + guard_of(report, d["file"], d["line"]))
        safe = sum(d["safety"] == "SAFE" for d in loops)
        lines.append(f"{v}: loops analyzed: {len(loops)}, SAFE {safe}")
        lines.append("")
    return "\n".join(lines)


def build(variants):
    bins = os.path.join(WORK, "bin")
    os.makedirs(bins, exist_ok=True)
    inc = os.path.join(WORK, "seq")  # CoMD_info.h for the expert build
    for variant in variants:
        d = SRC if variant == "expert" else os.path.join(WORK, variant)
        out = os.path.join(bins, variant)
        r = run([CC] + CFLAGS + SYSROOT + ["-I" + d, "-I" + inc] +
                [os.path.join(d, f) for f in cfiles(d)] + ["-o", out] + LINK)
        if r.returncode != 0:
            sys.exit(f"build of {variant} failed: " + r.stderr[-1500:])
    return bins


ROW = re.compile(r"^\s+(\d+)\s+[0-9.]+\s+(-?[0-9.]+)\s+(-?[0-9.]+)\s+(-?[0-9.]+)\s+([0-9.]+)\s+[0-9.]+\s+(\d+)\s*$")


def once(binary, args, threads):
    env = dict(os.environ, OMP_NUM_THREADS=str(threads))
    t0 = time.perf_counter()
    r = run([binary] + args, env=env, cwd=WORK)
    wall = time.perf_counter() - t0
    loop = re.search(r"^loop\s+1\s+[0-9.]+\s+([0-9.]+)", r.stdout, re.M)
    rows = [m.groups() for m in map(ROW.match, r.stdout.split("\n")) if m]
    if r.returncode != 0 or not loop or not rows:
        return None
    return float(loop.group(1)), wall, rows


def agree(a, b, tol=1e-9):
    if len(a) != len(b):
        return False
    for x, y in zip(a, b):
        if x[0] != y[0] or x[5] != y[5]:  # step, atom count
            return False
        for u, v in zip(x[1:5], y[1:5]):
            u, v = float(u), float(v)
            if abs(u - v) > tol * max(abs(u), abs(v), 1e-300):
                return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--threads", default="4,10")
    ap.add_argument("--configs", default=",".join(CONFIGS))
    ap.add_argument("--out", default=os.path.join(HERE, "results", "m4.csv"))
    ap.add_argument("--no-time", action="store_true", help="coverage only")
    a = ap.parse_args()
    if not os.path.isdir(SRC):
        sys.exit("run eval/comd/fetch_comd.sh first")
    expert = strip()
    runs = {v: p05(v, f) for v, f in VARIANTS.items()}
    cov = coverage(expert, runs)
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(os.path.join(os.path.dirname(a.out), "coverage.txt"), "w") as f:
        f.write(cov)
    print(cov)
    if a.no_time:
        return
    variants = ["expert"] + list(VARIANTS)
    bins = build(["seq"] + variants)
    threads = [int(t) for t in a.threads.split(",")]
    rows = []
    for cfg in a.configs.split(","):
        args = CONFIGS[cfg]
        plan = [("seq", 1)] + [(v, t) for t in threads for v in variants]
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
            if variant == "seq":
                # The sequential runs must agree with each other exactly.
                ref = ok[0][2] if ok and all(x[2] == ok[0][2] for x in ok) else None
                correct = "ref" if ref else "NO"
            else:
                correct = "yes" if ref and ok and all(agree(x[2], ref) for x in ok) else "NO"
            row = {"config": cfg, "variant": variant, "threads": t, "status": status,
                   "loop_s": min(x[0] for x in ok) if ok else "",
                   "wall_s": round(min(x[1] for x in ok), 3) if ok else "",
                   "final_energy": ok[0][2][-1][1] if ok else "",
                   "correct": correct,
                   "loops": " ".join(str(x[0]) for x in ok),
                   "load1": " ".join(f"{l:.1f}" for l in loads[(variant, t)])}
            rows.append(row)
            print(f"{cfg:<8} {variant:<7} T{t:<3} loop {row['loop_s']:>8} s  "
                  f"wall {row['wall_s']:>8} s  E {row['final_energy']} {correct}  "
                  f"load {row['load1']}", flush=True)
    with open(a.out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    print("\nspeedup over seq (loop timer; wall incl. init in parentheses):")
    seqt = {r["config"]: r for r in rows if r["variant"] == "seq"}
    for cfg in a.configs.split(","):
        s = seqt[cfg]
        for t in threads:
            line = f"  {cfg:<8} T{t:<3}"
            e = None
            for v in variants:
                r = next(r for r in rows if r["config"] == cfg and r["variant"] == v and r["threads"] == t)
                if not (r["loop_s"] and s["loop_s"]):
                    line += f"  {v} -"
                    continue
                sp = s["loop_s"] / r["loop_s"]
                line += f"  {v} {sp:5.2f}x ({s['wall_s'] / r['wall_s']:4.2f}x)"
                if v == "expert":
                    e = sp
                elif e:
                    line += f" [{sp / e:4.2f} of expert]"
            print(line)


if __name__ == "__main__":
    main()
