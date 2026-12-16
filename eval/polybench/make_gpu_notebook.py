#!/usr/bin/env python3
"""Write eval/colab/polybench_t4.ipynb: P05 on PolyBench with a T4 (Phase 3.2).

    eval/llm_baseline/fetch_polybench.sh       # the pinned suite, once
    ninja -C build
    python3 eval/polybench/make_gpu_notebook.py [--dataset LARGE_DATASET]
    python3 eval/polybench/make_gpu_notebook.py --dataset MINI_DATASET --dump-to DIR
                       # rewrites only, into DIR/{gated,naive} (smoke tests)
    python3 eval/polybench/make_gpu_notebook.py --diag
                       # eval/colab/fp_diag.ipynb: fp_diag.py on ludcmp and lu
    python3 eval/polybench/make_gpu_notebook.py --ablation
                       # eval/colab/ablation_t4.ipynb: gated P05 against P05
                       # with one decision flag changed (Phase 3.3), see ABLATIONS
    python3 eval/polybench/make_gpu_notebook.py --baseline
                       # eval/colab/baseline_t4.ipynb: gated P05 against
                       # -policy all-cpu and naive in one session (Phase 4), see BASELINES

Runs p05tool on every kernel with -machine (default machine/kaggle-t4.json), gated and
-policy naive, and embeds the rewrites and gpu_run.py in the notebook, so it
needs nothing from the repository at run time and runs the exact rewrites
committed with it (it fetches PolyBench itself at the commit
fetch_polybench.sh pins). Run this again after changing the tool, the
machine file or gpu_run.py.

The rewrites hold the dataset's array sizes as constants (map sections such
as `A[i:1][0:1900]`), so they are only valid at the dataset they were made for.
"""
import argparse
import base64
import gzip
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PB = os.path.join(REPO, "eval", "llm_baseline", "work", "polybench")
TOOL = os.path.join(REPO, "build", "p05tool")
MACHINE = os.path.join(REPO, "machine", "kaggle-t4.json")
OUT = os.path.join(REPO, "eval", "colab", "polybench_t4.ipynb")
DIAG_OUT = os.path.join(REPO, "eval", "colab", "fp_diag.ipynb")
ABL_OUT = os.path.join(REPO, "eval", "colab", "ablation_t4.ipynb")
BASE_OUT = os.path.join(REPO, "eval", "colab", "baseline_t4.ipynb")
# Phase 3.3: rewrite set -> flags in place of / besides -machine (None: no
# -machine, the built-in model, GPU included). naive is here too, so one
# session has every strategy eval/decisions/accuracy.py compares (the sixth
# T4 run's naive predates the Phase 3.3 hoisting fix).
# gpu_run.py's own rewrite sets: their variants exist without --extra (and
# --extra refuses them), so an ablation set by that name is listed in
# --variants only.
BUILTIN_SETS = ("gated", "naive")
ABLATIONS = {
    "naive": ["-policy", "naive"],
    "builtin": None,
    "symbolic-off": ["-symbolic-trips=off"],
    "fixed-off": ["-fixed-sections=off"],
    "strided-off": ["-strided=off"],
    "maps-bound": ["-maps=bound"],
    "branches-off": ["-cpu-branches=off"],
    "checks-off": ["-gpu-alias-checks=off"],
    # Phase 3.3: regions over arrays checked apart at run time (and macro
    # bounds): off = hoisting as before, which never fired gated.
    "hoist-checks-off": ["-hoist-checks=off", "-hoist-macros=off"],
    "hoist-off": ["-hoist=off"],
    # Phase 3.3: no occupancy term (every GPU loop fills the device).
    "occupancy-off": ["-gpu-occupancy=off"],
}
# Phase 4: the baselines a reviewer asks for, in one session (Kaggle noise is
# ~12 % per kernel across sessions): threading every loop P05 proves safe on
# the T4's host (all-cpu: does the cost model's GPU/CPU choice add anything
# over plain host threads?) and offloading every loop it can (naive).
BASELINES = {
    "naive": ["-policy", "naive"],
    "all-cpu": ["-policy", "all-cpu"],
}
DIAG_KERNELS = ("ludcmp", "lu")
FETCH = os.path.join(REPO, "eval", "llm_baseline", "fetch_polybench.sh")


def cell(kind, text, hidden=False):
    meta = {"cellView": "form", "jupyter": {"source_hidden": True}} if hidden else {}
    c = {"cell_type": kind, "metadata": meta, "source": text.splitlines(keepends=True)}
    if kind == "code":
        c.update(execution_count=None, outputs=[])
    return c


def blob(text):
    """text, gzipped and base64-encoded in 76-character lines: notebook editors
    (Colab's, Kaggle's) freeze laying out a single line of hundreds of KB."""
    b = base64.b64encode(gzip.compress(text.encode(), mtime=0)).decode()
    return "\n".join(b[i:i + 76] for i in range(0, len(b), 76))


def unblob(name, text):
    """A Python statement setting name to the text blob() packed."""
    return (f"{name} = gzip.decompress(base64.b64decode(\"\"\"\n{blob(text)}\n\"\"\")).decode()\n")


def sdk():
    r = subprocess.run(["xcrun", "--show-sdk-path"], capture_output=True, text=True)
    return ["-isysroot", r.stdout.strip()] if r.returncode == 0 else []


def rewrites(dataset, machine, sets=None):
    """{"gated/k.c": text, "naive/k.c": text} for every kernel; with sets
    (name -> flags, None for no -machine), those sets in place of naive."""
    with open(os.path.join(PB, "utilities", "benchmark_list")) as f:
        kpaths = [l.strip()[2:] for l in f if l.strip()]
    tmp = os.path.join(HERE, "work", "gpu-rewrites")
    shutil.rmtree(tmp, ignore_errors=True)
    files = {}
    if sets is None:
        sets = {"gated": ["-machine=" + machine, "-policy", "gated"],
                "naive": ["-machine=" + machine, "-policy", "naive"]}
    else:
        sets = dict({"gated": ["-machine=" + machine]},
                    **{n: [] if f is None else ["-machine=" + machine] + f
                       for n, f in sets.items()})
    for kpath in kpaths:
        for policy, flags in sets.items():
            out = os.path.join(tmp, policy, os.path.basename(kpath))
            os.makedirs(os.path.dirname(out), exist_ok=True)
            r = subprocess.run([TOOL, "-rewrite", "-o", out] + flags +
                               [os.path.join(PB, kpath), "--",
                                "-D" + dataset, "-I", os.path.join(PB, os.path.dirname(kpath)),
                                "-I", os.path.join(PB, "utilities")] + sdk(),
                               capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit(f"p05tool failed on {kpath} ({policy}): {r.stderr[-400:]}")
            src = out if os.path.exists(out) else os.path.join(PB, kpath)
            files[f"{policy}/{os.path.basename(kpath)}"] = open(src).read()
    return files


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dataset", default="LARGE_DATASET")
    ap.add_argument("--dump-to", help="write the rewrites here instead of a notebook")
    ap.add_argument("--diag", action="store_true",
                    help="write fp_diag.ipynb (ludcmp/lu floating-point diagnosis) instead")
    ap.add_argument("--ablation", action="store_true",
                    help="write ablation_t4.ipynb (gated against one flag changed) instead")
    ap.add_argument("--baseline", action="store_true",
                    help="write baseline_t4.ipynb (gated against all-cpu and naive) instead")
    ap.add_argument("--machine", default=MACHINE,
                    help="the -machine file: the host the notebook will run on")
    args = ap.parse_args()
    if not os.path.isdir(PB):
        sys.exit("run eval/llm_baseline/fetch_polybench.sh first")
    fetch = open(FETCH).read()
    url = re.search(r"^URL=(\S+)", fetch, re.M).group(1)
    commit = re.search(r"^COMMIT=(\S+)", fetch, re.M).group(1)
    tool_rev = subprocess.run(["git", "-C", REPO, "rev-parse", "--short", "HEAD"],
                              capture_output=True, text=True).stdout.strip()
    if args.ablation and args.baseline:
        sys.exit("--ablation and --baseline write different notebooks: pick one")
    sets = ABLATIONS if args.ablation else BASELINES if args.baseline else None
    files = rewrites(args.dataset, args.machine, sets)
    model = json.load(open(args.machine))
    mname, mthreads = model.get("name", "?"), int(model.get("raw", {}).get("threads", 0))
    if args.dump_to:
        for p, text in files.items():
            os.makedirs(os.path.dirname(os.path.join(args.dump_to, p)), exist_ok=True)
            open(os.path.join(args.dump_to, p), "w").write(text)
        print(f"{len(files)} rewrites ({args.dataset}) in {args.dump_to}")
        return
    n_t = sum(f.count("#pragma omp target teams") for p, f in files.items() if p.startswith("gated"))
    runner = open(os.path.join(HERE, "gpu_run.py")).read()

    setup = ("# Where to work: Colab's /content or Kaggle's /kaggle/working.\n"
             "import base64, gzip, os\n"
             "ROOT = '/kaggle/working' if os.path.isdir('/kaggle/working') else '/content'\n"
             "os.makedirs(ROOT, exist_ok=True)\n"
             "os.environ['P05_ROOT'] = ROOT  # the %%bash cells cd here\n"
             "os.chdir(ROOT)\n"
             + unblob("RUNNER", runner) +
             "open(os.path.join(ROOT, 'gpu_run.py'), 'w').write(RUNNER)\n"
             "print('working in', ROOT)\n")
    cells = [
        cell("markdown", f"""# P05 on PolyBench with a T4 GPU (Phase 3.2)

Runs on **Colab** or **Kaggle** (it works in `/content` or `/kaggle/working`, whichever exists).
P05's choices were made for the host in `machine/{mname}.json` ({mthreads} threads): run it
there. The second cell checks the thread count and says so if it differs.

- **Colab:** Runtime → Change runtime type → **T4 GPU**, then Runtime → **Run all**. Keep the
  tab open; if the session disconnects, reconnect and Run all again: the run resumes from the
  rows already in the CSV (unless the runtime was reset).
- **Kaggle:** File → Import Notebook (this file). In the right-hand panel, Session options:
  **Accelerator → GPU T4 x2** and **Internet on** (both need a phone-verified account). Then
  **Save Version → Save & Run All (Commit)**: it runs in the background (up to 12 hours) with
  the browser closed, and the CSV appears under the version's **Output**.

Installing the NVIDIA HPC SDK takes about 10 minutes; the benchmark run takes longer (30
kernels, 6 variants, 3 runs each at the LARGE size, plus two strict-IEEE builds of ludcmp and lu).

Variants per kernel: `seq` (nvc -O3, no OpenMP), `seq-mp` (the same source with the OpenMP
flags: what `-mp=gpu` alone does), `p05` (P05's own choices with the `{mname}`
machine model: GPU, host threads or sequential per loop), `p05-naive` (every loop P05 can
offload goes to the GPU), and both again as `-warm` (the device started before `main`, so
the timed kernel doesn't pay the ~0.16 s start-up). For ludcmp and lu, `seq-ieee` and
`p05-ieee` are built with `-Kieee -Mnofma -Mvect=noassoc` (correctly rounded division, no
fused multiply-adds, no reassociated vector reductions), checked against each other.
Correctness: exact hex dumps against `seq`. `gpu_launches` counts kernel launches (0 = every guard chose the host).

**When it finishes, download `polybench-t4.csv` (Colab: the last cell offers it; Kaggle: the
version's Output) and give it to Claude**; it goes to `eval/polybench/results/`.

Generated by `eval/polybench/make_gpu_notebook.py` at P05 {tool_rev} ({len(files) // 2}
kernels, {args.dataset}, {n_t} GPU pragmas in the gated rewrites): edit that and `gpu_run.py`, not this
notebook.
"""),
        cell("code", setup, hidden=True),
        cell("code", """%%bash
nvidia-smi --query-gpu=name,compute_cap,driver_version,memory.total --format=csv
nproc; grep -m1 'model name' /proc/cpuinfo
if [ "$(nproc)" != "THREADS" ]; then
  echo "WARNING: this host has $(nproc) threads, but P05's rewrites were made for MNAME (THREADS)."
  echo "Its CPU choices may not fit this host: say so when you send the CSV."
fi
""".replace("THREADS", str(mthreads)).replace("MNAME", mname)),
        cell("code", """%%bash
# NVIDIA HPC SDK (nvc -mp=gpu): the compiler the GPU evaluation uses (NOTES.md, 2026-10-02).
set -e
if ls /opt/nvidia/hpc_sdk/Linux_x86_64/*/compilers/bin/nvc >/dev/null 2>&1; then echo "already installed"; exit 0; fi
curl -s https://developer.download.nvidia.com/hpc-sdk/ubuntu/DEB-GPG-KEY-NVIDIA-HPC-SDK \\
  | gpg --dearmor --yes -o /usr/share/keyrings/nvidia-hpcsdk-archive-keyring.gpg
echo 'deb [signed-by=/usr/share/keyrings/nvidia-hpcsdk-archive-keyring.gpg] https://developer.download.nvidia.com/hpc-sdk/ubuntu/amd64 /' \\
  > /etc/apt/sources.list.d/nvhpc.list
apt-get update -qq
PKG=$(apt-cache search --names-only '^nvhpc-[0-9]+-[0-9]+$' | awk '{print $1}' | sort -V | tail -1)
echo "Installing $PKG"; apt-get install -y -qq $PKG > /tmp/nvhpc.log 2>&1 || { tail -20 /tmp/nvhpc.log; exit 1; }
ls -d /opt/nvidia/hpc_sdk/Linux_x86_64/*/compilers/bin/nvc
"""),
        cell("code", f"""%%bash
# PolyBench/C 4.2.1 at the commit eval/llm_baseline/fetch_polybench.sh pins.
set -e
cd "$P05_ROOT"
[ -d polybench/.git ] || git clone -q {url} polybench
git -C polybench checkout -q {commit}
test "$(git -C polybench rev-parse HEAD)" = {commit} && echo "polybench at {commit}"
"""),
        cell("code", f"# P05's rewrites (made with -machine machine/{mname}.json), packed by\n"
                     "# make_gpu_notebook.py (gzip + base64: one long line freezes the editor).\n"
                     "import base64, gzip, json, os\nROOT = os.environ['P05_ROOT']\n"
                     + unblob("PACKED", json.dumps(files)) + "FILES = json.loads(PACKED)\n"
                     "for p, text in FILES.items():\n"
                     "    os.makedirs(os.path.dirname(os.path.join(ROOT, 'rewrites', p)), exist_ok=True)\n"
                     "    open(os.path.join(ROOT, 'rewrites', p), 'w').write(text)\n"
                     "print(len(FILES), 'files')\n", hidden=True),
        cell("code", """%%bash
cd "$P05_ROOT"
NVC=$(ls -d /opt/nvidia/hpc_sdk/Linux_x86_64/*/compilers/bin/nvc | sort -V | tail -1)
CC=$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)
$NVC --version | grep -v '^$' | head -1
python3 gpu_run.py --pb polybench --src rewrites --cc $NVC --omp-flags "-mp=gpu -gpu=cc$CC" \\
  --threads $(nproc) --runs 3 --dataset DATASET --csv polybench-t4.csv
""".replace("DATASET", args.dataset)),
        cell("code", """import csv, math, os
CSV = os.path.join(os.environ['P05_ROOT'], 'polybench-t4.csv')
rows = list(csv.DictReader(open(CSV)))
t = {(r['kernel'], r['variant']): float(r['time_s']) for r in rows if r['status'] == 'ok' and r['time_s']}
bad = [(r['kernel'], r['variant'], r['status'], r['correct']) for r in rows
       if r['status'] != 'ok' or r['correct'] not in ('', 'exact', 'tolerance')]
print('not ok / not correct:', bad or 'none')
for v in ('seq-mp', 'p05', 'p05-naive', 'p05-warm', 'p05-naive-warm', 'p05-ieee'):
    s = 'seq-ieee' if v == 'p05-ieee' else 'seq'
    xs = [t[(k, s)] / t[(k, v)] for (k, vv) in t if vv == v and (k, s) in t]
    if xs:
        print(f"{v:15} geomean speedup over {s} {math.exp(sum(map(math.log, xs)) / len(xs)):.2f} ({len(xs)} kernels)")
try:
    from google.colab import files
    files.download(CSV)
except ImportError:  # Kaggle: files in /kaggle/working are the version's Output
    from IPython.display import FileLink, display
    print('CSV at', CSV)
    display(FileLink(os.path.relpath(CSV)))
"""),
    ]
    out = OUT
    if args.diag:
        # Same setup cells (host, SDK, PolyBench), fp_diag.py in place of the
        # runner, only ludcmp and lu, and its report as the last cell.
        out = DIAG_OUT
        keep = {p: t for p, t in files.items()
                if os.path.splitext(os.path.basename(p))[0] in DIAG_KERNELS}
        diag = open(os.path.join(HERE, "fp_diag.py")).read()
        cells[0] = cell("markdown", f"""# P05: why does ludcmp differ under nvc? (Phase 3.2)

Kaggle (**GPU T4 x2**, **Internet on**) or Colab (**T4 GPU**), then Run All: about 15 minutes,
most of it installing the NVIDIA HPC SDK. No GPU kernel needs to run.

P05's ludcmp differs from sequential by 2.4e-9 under nvc (also with `-Kieee -Mnofma`), but is
bit-identical with clang; lu, with the same parallel loops, is exact. This builds ludcmp and lu
(original and P05's rewrites, made with `machine/{mname}.json`) under several nvc flag sets and
with one pragma at a time. **Copy the text the last cell prints back to Claude.**

Generated by `eval/polybench/make_gpu_notebook.py --diag` at P05 {tool_rev}.
""")
        cells[1] = cell("code", setup.replace("gpu_run.py", "fp_diag.py")
                        .replace(unblob("RUNNER", runner), unblob("RUNNER", diag)), hidden=True)
        cells[-3] = cell("code", f"# P05's rewrites of {', '.join(DIAG_KERNELS)}, packed.\n"
                         "import base64, gzip, json, os\nROOT = os.environ['P05_ROOT']\n"
                         + unblob("PACKED", json.dumps(keep)) + "FILES = json.loads(PACKED)\n"
                         "for p, text in FILES.items():\n"
                         "    os.makedirs(os.path.dirname(os.path.join(ROOT, 'rewrites', p)), exist_ok=True)\n"
                         "    open(os.path.join(ROOT, 'rewrites', p), 'w').write(text)\n"
                         "print(len(FILES), 'files')\n", hidden=True)
        cells[-2] = cell("code", """%%bash
cd "$P05_ROOT"
NVC=$(ls -d /opt/nvidia/hpc_sdk/Linux_x86_64/*/compilers/bin/nvc | sort -V | tail -1)
CC=$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)
$NVC --version | grep -v '^$' | head -1 | tee diag.txt
for K in KERNELS; do
  echo | tee -a diag.txt
  python3 fp_diag.py --pb polybench --src rewrites --kernel $K --cc $NVC \\
    --omp-flags="-mp=gpu -gpu=cc$CC" --threads $(nproc) --dataset DATASET --work diag-$K 2>&1 | tee -a diag.txt
done
""".replace("KERNELS", " ".join(DIAG_KERNELS)).replace("DATASET", args.dataset))
        cells[-1] = cell("code", """import os
print('===== copy everything below this line back to Claude =====')
print(open(os.path.join(os.environ['P05_ROOT'], 'diag.txt')).read())
""")
    if sets is not None:
        # Same setup cells; gated P05 against each ablation (or baseline)
        # set, only where the rewrite differs (gpu_run.py --extra marks the
        # rest "same").
        out, csvname = (ABL_OUT, "ablation-t4.csv") if args.ablation else (BASE_OUT, "baseline-t4.csv")
        names = list(sets)
        changed = {n: sum(1 for p, t in files.items() if p.startswith(n + "/")
                          and t != files["gated/" + p.split("/", 1)[1]]) for n in names}
        listing = "\n".join(
            f"- `p05-{n}`: " + ("no `-machine` (P05's built-in model, GPU included)" if f is None
                                else "`" + " ".join(f) + "`") + f" (rewrite differs on {changed[n]} kernels)"
            for n, f in sets.items())
        if args.baseline:
            cells[0] = cell("markdown", f"""# P05 against its baselines on PolyBench with a T4 GPU (Phase 4)

Same setup as `polybench_t4.ipynb` (Kaggle **GPU T4 x2** + **Internet on**, then **Save Version →
Save & Run All (Commit)**; or Colab **T4 GPU**, Run all). P05's choices were made for
`machine/{mname}.json` ({mthreads} threads).

Variants, all in one session: `seq`, `seq-mp` (the same source built with the OpenMP flags),
`p05` (gated, `{mname}`), and

{listing}

`p05-all-cpu` threads every loop P05 proves safe on the host and never offloads: it answers
whether P05's per-loop GPU/CPU/sequential choice adds anything over plain host threads.
A variant runs only on kernels whose rewrite differs from gated `p05` (the others are rows
with status `same`). Correctness: exact hex dumps against `seq`. 3 runs each, LARGE size.

**When it finishes, download `baseline-t4.csv` and give it to Claude**; it goes to
`eval/polybench/results/`.

Generated by `eval/polybench/make_gpu_notebook.py --baseline` at P05 {tool_rev}: edit that and
`gpu_run.py`, not this notebook.
""")
        else:
            cells[0] = cell("markdown", f"""# P05 ablations on PolyBench with a T4 GPU (Phase 3.3)

Same setup as `polybench_t4.ipynb` (Kaggle **GPU T4 x2** + **Internet on**, then **Save Version →
Save & Run All (Commit)**; or Colab **T4 GPU**, Run all). P05's choices were made for
`machine/{mname}.json` ({mthreads} threads).

Variants: `seq`, `p05` (gated, `{mname}`), and P05 with one decision flag changed:

{listing}

A variant runs only on kernels whose rewrite differs from gated `p05` (the others are rows
with status `same`). Correctness: exact hex dumps against `seq`. 3 runs each, LARGE size.

**When it finishes, download `ablation-t4.csv` and give it to Claude**; it goes to
`eval/ablation/results/`.

Generated by `eval/polybench/make_gpu_notebook.py --ablation` at P05 {tool_rev}: edit that and
`gpu_run.py`, not this notebook.
""")
        lead = "seq seq-mp p05" if args.baseline else "seq p05"
        cells[-2] = cell("code", """%%bash
cd "$P05_ROOT"
NVC=$(ls -d /opt/nvidia/hpc_sdk/Linux_x86_64/*/compilers/bin/nvc | sort -V | tail -1)
CC=$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)
$NVC --version | grep -v '^$' | head -1
python3 gpu_run.py --pb polybench --src rewrites --cc $NVC --omp-flags "-mp=gpu -gpu=cc$CC" \\
  --threads $(nproc) --runs 3 --dataset DATASET --csv CSVNAME \\
  --variants LEAD VARIANTS --extra NAMES
""".replace("DATASET", args.dataset).replace("VARIANTS", " ".join("p05-" + n for n in names))
                         .replace("CSVNAME", csvname).replace("LEAD", lead)
                         .replace("NAMES", " ".join(n for n in names if n not in BUILTIN_SETS)))
        cells[-1] = cell("code", """import csv, math, os
CSV = os.path.join(os.environ['P05_ROOT'], 'CSVNAME')
rows = list(csv.DictReader(open(CSV)))
st = {(r['kernel'], r['variant']): r['status'] for r in rows}
t = {(r['kernel'], r['variant']): float(r['time_s']) for r in rows if r['status'] == 'ok' and r['time_s']}
bad = [(r['kernel'], r['variant'], r['status'], r['correct']) for r in rows
       if r['status'] not in ('ok', 'same') or r['correct'] not in ('', 'exact', 'tolerance')]
print('not ok / not correct:', bad or 'none')
def tm(k, v):
    return t.get((k, 'p05')) if st.get((k, v)) == 'same' else t.get((k, v))
ks = sorted({k for k, _ in st})
# One kernel set for every geomean: a timeout or failure drops the kernel for all.
common = [k for k in ks if (k, 'seq') in t and all(tm(k, v) for v in ['p05'] + VARIANTS)]
print('geomeans over', len(common), 'kernels; dropped:', [k for k in ks if k not in common] or 'none')
for v in ['p05'] + VARIANTS:
    xs = [t[(k, 'seq')] / tm(k, v) for k in common]
    if xs:
        print(f"{v:18} geomean speedup over seq {math.exp(sum(map(math.log, xs)) / len(xs)):.2f}")
try:
    from google.colab import files
    files.download(CSV)
except ImportError:  # Kaggle: files in /kaggle/working are the version's Output
    from IPython.display import FileLink, display
    print('CSV at', CSV)
    display(FileLink(os.path.relpath(CSV)))
""".replace("VARIANTS", repr((["seq-mp"] if args.baseline else []) + ["p05-" + n for n in names]))
       .replace("CSVNAME", csvname))
    nb = {"cells": cells, "metadata": {"accelerator": "GPU", "colab": {"gpuType": "T4"},
          "kernelspec": {"display_name": "Python 3", "name": "python3"}},
          "nbformat": 4, "nbformat_minor": 0}
    with open(out, "w") as f:
        json.dump(nb, f, indent=1)
        f.write("\n")
    print(f"wrote {os.path.relpath(out, REPO)}: {len(files)} rewrites, {n_t} GPU pragmas (gated)")


if __name__ == "__main__":
    main()
