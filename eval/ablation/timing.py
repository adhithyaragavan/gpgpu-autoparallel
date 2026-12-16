#!/usr/bin/env python3
"""Phase 3.3: what the ablations cost in run time, PolyBench on this machine (M4).

    python3 eval/ablation/timing.py [--kernels gemm adi] [--variants all-cpu ...]
                                    [--runs 5] [--csv out.csv]
    python3 eval/ablation/timing.py --summary [--csv out.csv]

Same build and checks as eval/polybench/run.py (LARGE, clang -O3 -fopenmp,
exact %a dumps against clang-seq at 10 threads), with P05's rewrite made
under each ablation's flags (machine/m4.json unless the variant names its
own). A variant whose rewrite of a kernel is byte-identical to the default
rewrite is not built or timed again: its row says "same" and the summary
uses the default's time. The others run interleaved with seq and the
default, repetition by repetition, so a burst of load hits them alike;
min over --runs, and the 1-minute load average after each run.

Variants (decision flags, then analysis rules that change PolyBench):
  p05              the default (gated, m4.json)
  all-cpu          -policy all-cpu: every SAFE loop threaded, no cost model
  builtin-cpu      the built-in machine model (eval/ablation/builtin-cpu.json)
  symbolic-off     -symbolic-trips=off (inner trips priced as 1)
  fixed-off        -fixed-sections=off
  branches-off     -cpu-branches=off
  rules-off        every analysis rule off (coverage.py's "all rules off")
  reuse-off, sibling-off, tri-off, known-off   one rule off each
"""
import argparse
import csv
import importlib.util
import math
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
WORK = os.path.join(HERE, "work", "timing")
BUILTIN = os.path.join(HERE, "builtin-cpu.json")
RULES_OFF = ["-ipa=coarse", "-value-bounds=off", "-size-bounds=off", "-tri-ranges=off",
             "-sibling-ranges=off", "-reuse-counters=off", "-field-bases=off",
             "-field-scalars=off", "-known-functions=off", "-cross-tu=off",
             "-linked-counters=off", "-bound-checks=off", "-box-offsets=off",
             "-iter-locals=off", "-typed-reads=false", "-field-allocs=false",
             "-row-args=off", "-whole-program=false"]
ABLATIONS = {
    "all-cpu": ["-policy", "all-cpu"],
    "builtin-cpu": ["-machine=" + BUILTIN],
    "symbolic-off": ["-symbolic-trips=off"],
    "fixed-off": ["-fixed-sections=off"],
    "branches-off": ["-cpu-branches=off"],
    "rules-off": RULES_OFF,
    "reuse-off": ["-reuse-counters=off"],
    "sibling-off": ["-sibling-ranges=off"],
    "tri-off": ["-tri-ranges=off"],
    "known-off": ["-known-functions=off"],
}
THREADS = (4, 10)
FIELDS = ["kernel", "variant", "threads", "status", "time_s", "times", "correct",
          "max_rel_err", "load1"]


def load_pb():
    spec = importlib.util.spec_from_file_location(
        "pb_run", os.path.join(REPO, "eval", "polybench", "run.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    m.WORK = WORK  # its build() and headers() write under our work dir
    return m


pb = load_pb()


def rewrite(kpath, name, flags):
    out = os.path.join(WORK, "src", name, os.path.basename(kpath))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    if os.path.exists(out):
        os.remove(out)
    src = os.path.join(pb.PB, kpath)
    rc, _, se = pb.run([pb.TOOL, "-rewrite", "-o", out, "-machine=" + pb.MACHINE] + flags +
                       [src, "--", pb.DATASET, "-I", pb.headers(kpath, False), "-I",
                        os.path.join(pb.PB, "utilities")] + pb.SYSROOT)
    if rc != 0:
        sys.exit(f"p05tool failed on {kpath} ({name}): {se[-400:]}")
    if not os.path.exists(out):  # no pragma: the file is unchanged
        shutil.copy(src, out)
    return out


def measure(args):
    os.makedirs(WORK, exist_ok=True)
    names = args.variants or list(ABLATIONS)
    done = set()
    if os.path.exists(args.csv):
        done = {(r["kernel"], r["variant"], r["threads"]) for r in csv.DictReader(open(args.csv))}
    new = not os.path.exists(args.csv)
    os.makedirs(os.path.dirname(args.csv), exist_ok=True)
    out = open(args.csv, "a", newline="")
    w = csv.DictWriter(out, FIELDS)
    if new:
        w.writeheader()
    seq = pb.Variant("clang-seq", pb.CLANG, ["-O3"], threads=(1,))
    omp = ["-O3", "-fopenmp"] + pb.OMP_LINK
    for kpath in pb.kernels():
        k = os.path.splitext(os.path.basename(kpath))[0]
        if args.kernels and k not in args.kernels:
            continue
        srcs = {"p05": rewrite(kpath, "p05", [])}
        base = open(srcs["p05"]).read()
        timed = [("clang-seq", seq, os.path.join(pb.PB, kpath))]
        timed.append(("p05", pb.Variant("abl-p05", pb.CLANG, omp), srcs["p05"]))
        for n in names:
            s = rewrite(kpath, n, ABLATIONS[n])
            if open(s).read() == base:
                for t in THREADS:
                    if (k, n, str(t)) not in done:
                        w.writerow(dict(kernel=k, variant=n, threads=t, status="same"))
                continue
            timed.append((n, pb.Variant("abl-" + n, pb.CLANG, omp), s))
        out.flush()
        # Correctness at 10 threads against clang-seq's dump.
        checks, ref = {}, None
        for n, v, s in timed:
            # clang-seq's dump is the reference even when its times are done.
            if n != "clang-seq" and all((k, n, str(t)) in done for t in v.threads):
                continue
            exe, _ = pb.build(v, kpath, s, max(v.threads), exact=True)
            if not exe:
                checks[n] = ("build-failed", 0.0)
                continue
            rc, _, se = pb.run([exe], env={"OMP_NUM_THREADS": str(max(v.threads))},
                               timeout=args.timeout)
            if n == "clang-seq":
                ref = se if rc == 0 else None
                checks[n] = ("", 0.0)
            elif rc != 0:
                checks[n] = (f"exit {rc}", 0.0)
            elif ref is None:
                checks[n] = ("no-ref", 0.0)
            else:
                checks[n] = pb.compare(ref, se)
        plan, exes = [], {}
        for n, v, s in timed:
            for t in v.threads:
                if (k, n, str(t)) in done:
                    continue
                exe, log = pb.build(v, kpath, s, t, exact=False)
                if not exe:
                    w.writerow(dict(kernel=k, variant=n, threads=t, status="build-failed"))
                    continue
                plan.append((n, t))
                exes[(n, t)] = exe
        times = {p: [] for p in plan}
        loads = {p: [] for p in plan}
        status = {p: "ok" for p in plan}
        for _ in range(args.runs):
            for p in plan:
                if status[p] != "ok":
                    continue
                rc, so, _ = pb.run([exes[p]], env={"OMP_NUM_THREADS": str(p[1])},
                                   timeout=args.timeout)
                if rc != 0:
                    status[p] = "timeout" if rc == -1 else f"exit {rc}"
                    continue
                times[p].append(float(so.strip().split()[-1]))
                loads[p].append(os.getloadavg()[0])
        for n, t in plan:
            c, err = checks.get(n, ("", 0.0))
            x = times[(n, t)]
            w.writerow(dict(kernel=k, variant=n, threads=t, status=status[(n, t)],
                            time_s=f"{min(x):.6f}" if x else "",
                            times=" ".join(f"{y:.6f}" for y in x), correct=c,
                            max_rel_err=f"{err:.3g}" if c else "",
                            load1=" ".join(f"{l:.1f}" for l in loads[(n, t)])))
            print(f"{k:16} {n:13} T={t:<3} {status[(n, t)]:8} "
                  f"{min(x) if x else float('nan'):9.4f}s  {c}", flush=True)
        out.flush()
    out.close()


def kernel_text(path):
    """The kernel_* functions of a source (what POLYBENCH_TIME times)."""
    text = open(path).read().split("\n")
    return "\n".join("\n".join(text[a - 1:b]) for a, b in pb.kernel_spans("\n".join(text)))


def kernel_changed(k, v):
    """Did variant v's rewrite change k's timed code (not just init_array)?
    None when the rewrites are not in the work directory."""
    kp = next((p for p in pb.kernels() if os.path.basename(p) == k + ".c"), None)
    a = os.path.join(WORK, "src", "p05", k + ".c")
    b = os.path.join(WORK, "src", v, k + ".c")
    if not (kp and os.path.exists(a) and os.path.exists(b)):
        return None
    return kernel_text(a) != kernel_text(b)


def summary(path):
    rows = list(csv.DictReader(open(path)))
    t, st, ok = {}, {}, {}
    for r in rows:
        key = (r["kernel"], r["variant"], int(r["threads"]))
        st[key] = r["status"]
        ok[key] = r["correct"]
        if r["status"] == "ok" and r["time_s"]:
            t[key] = float(r["time_s"])
    kernels = list(dict.fromkeys(r["kernel"] for r in rows))
    variants = ["p05"] + [v for v in ABLATIONS if any(r["variant"] == v for r in rows)]

    def time(k, v, n):
        if st.get((k, v, n)) == "same":
            return t.get((k, "p05", n))
        return t.get((k, v, n))

    # One kernel set for every geomean: kernels every variant has a time for
    # (a timeout or failure would otherwise drop out of one variant only).
    common = [k for k in kernels if (k, "clang-seq", 1) in t and
              all(time(k, v, n) for v in variants for n in THREADS)]
    dropped = [k for k in kernels if k not in common]
    lines = [f"Geomeans over the {len(common)} kernels every variant ran"
             + (f" (dropped: {', '.join(dropped)})" if dropped else "") + ". changed: "
             "kernels whose rewrite differs / whose timed kernel_* code differs (the rest "
             "differ only in init_array); faster/slower: of the latter, against p05 at T10 "
             "by more than 10%.", "",
             "| variant | changed | wrong | geomean T4 | geomean T10 | faster / slower than p05 |",
             "|---|---|---|---|---|---|"]
    for v in variants:
        changed = [k for k in kernels if st.get((k, v, 10)) not in (None, "same")]
        inkern = [k for k in changed if kernel_changed(k, v) is not False]
        wrong = [k for k in changed if ok.get((k, v, 10)) not in ("exact", "tolerance")]
        g = []
        for n in THREADS:
            sp = [t[(k, "clang-seq", 1)] / time(k, v, n) for k in common]
            g.append(f"{math.exp(sum(map(math.log, sp)) / len(sp)):.2f}x" if sp else "n/a")
        fs = [k for k in inkern if time(k, v, 10) and time(k, "p05", 10)]
        faster = [k for k in fs if time(k, "p05", 10) / time(k, v, 10) >= 1.1]
        slower = [k for k in fs if time(k, "p05", 10) / time(k, v, 10) <= 1 / 1.1]
        lines.append(f"| {v} | {f'{len(changed)} / {len(inkern)}' if v != 'p05' else '-'} | "
                     f"{', '.join(wrong) or 0} | {g[0]} | {g[1]} | "
                     f"{len(faster)} / {len(slower)}"
                     + (f" ({', '.join(slower)})" if slower and len(slower) <= 6 else "") + " |")
    print("\n".join(lines))
    print("\nPer kernel whose timed code changed, speedup over clang-seq at T10 "
          "(default p05 / variant):")
    for v in variants[1:]:
        cells = []
        for k in kernels:
            if st.get((k, v, 10)) in (None, "same") or kernel_changed(k, v) is False:
                continue
            a, b = time(k, "p05", 10), time(k, v, 10)
            s = t.get((k, "clang-seq", 1))
            cells.append(f"{k} {s / a:.2f}/{s / b:.2f}" if a and b and s else
                         f"{k} {st.get((k, v, 10))}")
        print(f"  {v}: " + ("; ".join(cells) if cells else "no kernel changes"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernels", nargs="*")
    ap.add_argument("--variants", nargs="*", choices=list(ABLATIONS))
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--timeout", type=int, default=600)
    ap.add_argument("--csv", default=os.path.join(HERE, "results", "m4-polybench.csv"))
    ap.add_argument("--summary", action="store_true")
    a = ap.parse_args()
    if not a.summary:
        measure(a)
    summary(a.csv)


if __name__ == "__main__":
    main()
