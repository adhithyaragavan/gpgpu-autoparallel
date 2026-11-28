#!/usr/bin/env python3
"""Phase 3.2: why does P05's ludcmp differ from sequential under nvc?

    python3 fp_diag.py --pb polybench --src rewrites --kernel ludcmp [--cc nvc]

Self-contained (stdlib only): eval/polybench/make_diag_notebook.py embeds it
in eval/colab/fp_diag.ipynb. --src holds P05's rewrites ({gated,naive}/<k>.c),
made for the same dataset (they hold its array sizes).

For each flag set, the original (seq) and each rewrite are built with the
same flags, plus the OpenMP flags for the rewrites, and their exact hex dumps
compared: "exact" or the largest relative difference. Then, with the default
flags, one build per pragma of the gated rewrite with every *other* pragma
line removed, to show which loop the difference comes from. Every row is
also checked against seq with no extra flags, which shows what the flags do
to the sequential build itself.

No GPU kernel needs to run (gated ludcmp launches none); OMP_TARGET_OFFLOAD
is left at its default.
"""
import argparse
import os
import re
import shutil
import subprocess

FLAGSETS = [
    ("default", ""),
    ("ieee", "-Kieee -Mnofma"),
    ("noassoc", "-Mvect=noassoc"),
    ("novect", "-Mnovect"),
    ("strict", "-Kieee -Mnofma -Mvect=noassoc -Mnovect"),
]


def run(cmd, env=None, timeout=900):
    e = dict(os.environ)
    e.update(env or {})
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, env=e, timeout=timeout)
        return r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        return -1, "", "timeout"


def compare(ref, got):
    if ref == got:
        return "exact"
    a, b = ref.split(), got.split()
    if len(a) != len(b):
        return "differs (length)"
    worst, n = 0.0, 0
    for x, y in zip(a, b):
        if x == y:
            continue
        try:
            fx, fy = float.fromhex(x), float.fromhex(y)
        except ValueError:
            continue
        if fx != fy:
            n += 1
            worst = max(worst, abs(fx - fy) / max(abs(fx), abs(fy), 1e-300))
    return f"differs {worst:.3g} ({n} of {len(a)} values)" if n else "exact"


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--pb", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--kernel", default="ludcmp")
    ap.add_argument("--cc", default="nvc")
    ap.add_argument("--omp-flags", default="-mp=gpu -gpu=cc75")
    ap.add_argument("--dataset", default="LARGE_DATASET")
    ap.add_argument("--threads", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--work", default="diag")
    a = ap.parse_args()

    with open(os.path.join(a.pb, "utilities", "benchmark_list")) as f:
        kpath = next(l.strip()[2:] for l in f
                     if os.path.basename(l.strip()) == a.kernel + ".c")
    kdir = os.path.join(a.pb, os.path.dirname(kpath))
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    for f in os.listdir(kdir):  # headers printing exact hex floats
        if f.endswith(".h"):
            t = open(os.path.join(kdir, f)).read()
            open(os.path.join(work, f), "w").write(
                t.replace('"%0.2lf "', '"%a "').replace('"%0.2f "', '"%a "'))
    extra = []
    probe = os.path.join(work, "probe.c")
    open(probe, "w").write("int main(void) { return (int)(__INTPTR_TYPE__)0; }\n")
    if run([a.cc, probe, "-o", probe + ".out"])[0] != 0:
        extra = ["-D__INTPTR_TYPE__=long"]

    def dump(name, text, omp, flags):
        src = os.path.join(work, name + ".c")
        open(src, "w").write(text)
        exe = os.path.join(work, name)
        cmd = ([a.cc, "-O3"] + (a.omp_flags.split() if omp else []) + flags.split() + extra
               + ["-D" + a.dataset, "-DPOLYBENCH_DUMP_ARRAYS", "-I", work, "-I",
                  os.path.join(a.pb, "utilities"), src,
                  os.path.join(a.pb, "utilities", "polybench.c"), "-lm", "-o", exe])
        rc, _, se = run(cmd)
        if rc != 0:
            return None, "build failed: " + (se.strip().splitlines() or ["?"])[-1][:150]
        rc, _, se = run([exe], env={"OMP_NUM_THREADS": str(a.threads)})
        if rc != 0:
            return None, f"exit {rc}"
        return se, ""

    orig = open(os.path.join(a.pb, kpath)).read()
    rewrites = {p: open(os.path.join(a.src, p, a.kernel + ".c")).read()
                for p in ("gated", "naive")
                if os.path.exists(os.path.join(a.src, p, a.kernel + ".c"))}
    base, why = dump("seq", orig, False, "")
    if base is None:
        raise SystemExit("seq: " + why)

    def row(label, text, omp, flags, ref):
        got, why = dump(re.sub(r"\W", "_", label), text, omp, flags)
        if got is None:
            print(f"{label:34} {why}", flush=True)
            return None
        print(f"{label:34} vs seq(same flags): {compare(ref, got):34} "
              f"vs seq(default): {compare(base, got)}", flush=True)
        return got

    print(f"{a.kernel}, {a.dataset}, {a.threads} threads, {a.cc}\n")
    print("== flag sets: seq and the rewrites built with the same extra flags")
    for tag, flags in FLAGSETS:
        ref = base if not flags else dump("seq_" + tag, orig, False, flags)[0]
        if ref is None:
            print(f"{'seq ' + tag:34} build/run failed (flags {flags!r})")
            continue
        if flags:
            print(f"{'seq ' + tag:34} vs seq(default): {compare(base, ref)}")
        row(f"seq-mp {tag}", orig, True, flags, ref)
        for p, text in rewrites.items():
            row(f"p05-{p} {tag}", text, True, flags, ref)

    print("\n== one pragma at a time (gated rewrite, default flags; others removed)")
    text = rewrites.get("gated", "")
    lines = text.splitlines(keepends=True)
    prag = [i for i, l in enumerate(lines) if l.lstrip().startswith("#pragma omp")]
    for keep in prag:
        only = "".join(l for i, l in enumerate(lines) if i == keep or i not in prag)
        row(f"only line {keep + 1}", only, True, "", base)
        print(f"    {lines[keep].strip()[:110]}")


if __name__ == "__main__":
    main()
