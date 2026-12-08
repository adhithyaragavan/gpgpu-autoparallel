#!/usr/bin/env python3
"""Draw the poster's result figures into docs/poster/figures/ ({svg,png}).

    python3 docs/poster/figures.py   (needs matplotlib, like eval/rejection/plot.py)

Every number is read from committed results (the same files eval/RESULTS.md
cites; see docs/poster/sources.md), never typed in here:
  apps.svg         P05 speed relative to the expert's OpenMP, per configuration
                   (XSBench; CoMD with -fp-reductions), at 4 and 10 threads.
  t4.svg           PolyBench on the T4: P05 vs offloading every SAFE loop,
                   speedup over sequential nvc per kernel (log scale).
  correctness.svg  Share of wrong parallelizations: P05 vs learned tools.

Static print figures (A0 poster): light surface only, no hover layer; the
table view is eval/RESULTS.md. Colors are the dataviz reference palette's
first two slots (blue, orange), which validate for all pairs, plus text inks.
"""
import csv
import math
import os
import re
import subprocess
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
EVAL = os.path.join(ROOT, "eval")
OUT = os.path.join(HERE, "figures")

BLUE, ORANGE = "#257de0", "#f47230"
TEXT, TEXT2, GRID, AXIS, SURFACE = "#191919", "#666666", "#eeeeee", "#cccccc", "#ffffff"


def rows(path):
    with open(path) as f:
        return list(csv.DictReader(f))


def style(ax):
    for side in ("top", "right", "left"):
        ax.spines[side].set_visible(False)
    ax.spines["bottom"].set_color(AXIS)
    ax.tick_params(axis="y", length=0, colors=TEXT)
    ax.tick_params(axis="x", colors=TEXT2)
    ax.grid(axis="x", color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)


def save(fig, name):
    os.makedirs(OUT, exist_ok=True)
    for ext in ("svg", "png", "pdf"):
        fig.savefig(os.path.join(OUT, f"{name}.{ext}"), facecolor=SURFACE)
    plt.close(fig)
    print("wrote", os.path.relpath(os.path.join(OUT, name + ".{svg,png,pdf}"), ROOT))


def dot_legend(ax, labels_colors, **kw):
    handles = [plt.Line2D([], [], marker="o", linestyle="", markersize=8,
                          markerfacecolor=c, markeredgecolor=SURFACE, markeredgewidth=1.5)
               for _, c in labels_colors]
    ax.legend(handles, [l for l, _ in labels_colors], frameon=False, labelcolor=TEXT,
              handletextpad=0.3, **kw)


def apps():
    """expert time / P05 time per config and thread count (> 1: P05 faster)."""
    items = []  # (label, {threads: ratio})
    for app, timecol, variant, title in (
            ("xsbench", "runtime_s", "p05", "XSBench"),
            ("comd", "loop_s", "p05-fp", "CoMD")):
        t = {}
        order = []
        for r in rows(os.path.join(EVAL, app, "results", "m4.csv")):
            if r["status"] != "ok":
                continue
            if r["config"] not in order:
                order.append(r["config"])
            t[(r["config"], r["variant"], r["threads"])] = float(r[timecol])
        for c in order:
            ratios = {th: t[(c, "expert", th)] / t[(c, variant, th)]
                      for th in ("4", "10")
                      if (c, "expert", th) in t and (c, variant, th) in t}
            items.append((f"{title}  {c}", ratios))

    fig, ax = plt.subplots(figsize=(7.2, 0.34 * len(items) + 1.2), dpi=200)
    style(ax)
    n = len(items)
    for k, (label, ratios) in enumerate(items):
        y = n - 1 - k
        vals = [ratios[th] for th in ("4", "10") if th in ratios]
        ax.plot([min(vals), max(vals)], [y, y], color=AXIS, linewidth=2, zorder=1)
        for th, color in (("4", BLUE), ("10", ORANGE)):
            if th in ratios:
                ax.plot(ratios[th], y, "o", markersize=8, markerfacecolor=color,
                        markeredgecolor=SURFACE, markeredgewidth=1.5, zorder=3)
    ax.axvline(1.0, color=TEXT2, linewidth=1, linestyle=(0, (3, 3)), zorder=0)
    ax.text(1.0, n - 0.35, " expert", color=TEXT2, fontsize=9, va="bottom", ha="left")
    ax.set_yticks(range(n))
    ax.set_yticklabels([l for l, _ in reversed(items)])
    ax.set_xlim(0, 1.1)
    ax.set_ylim(-0.6, n - 0.1)
    ax.set_xlabel("P05 speed relative to the expert's OpenMP (1 = same speed)\n"
                  "Apple M4; CoMD whole-program, FP reductions enabled", color=TEXT2)
    dot_legend(ax, [("4 threads", BLUE), ("10 threads", ORANGE)], ncol=2, fontsize=9,
               loc="lower left", bbox_to_anchor=(-0.02, 1.0))
    fig.tight_layout()
    save(fig, "apps")


def t4():
    t = {}
    order = []
    for r in rows(os.path.join(EVAL, "ablation", "results", "ablation-t4.csv")):
        if r["status"] != "ok" or not r["time_s"]:
            continue
        if r["kernel"] not in order:
            order.append(r["kernel"])
        t[(r["kernel"], r["variant"])] = float(r["time_s"])
    sp = {}
    for k in order:
        if (k, "seq") in t and (k, "p05") in t and (k, "p05-naive") in t:
            sp[k] = (t[(k, "seq")] / t[(k, "p05")], t[(k, "seq")] / t[(k, "p05-naive")])
    ks = sorted(sp, key=lambda k: sp[k][1])  # by offload-everything speedup
    geo = [math.exp(sum(math.log(sp[k][i]) for k in ks) / len(ks)) for i in (0, 1)]

    fig, ax = plt.subplots(figsize=(7.2, 0.16 * len(ks) + 1.3), dpi=200)
    style(ax)
    ax.set_xscale("log")
    n = len(ks)
    for j, k in enumerate(ks):
        y = n - 1 - j
        g, a = sp[k]
        ax.plot([min(g, a), max(g, a)], [y, y], color=AXIS, linewidth=2, zorder=1)
        ax.plot(a, y, "o", markersize=7, markerfacecolor=ORANGE, markeredgecolor=SURFACE,
                markeredgewidth=1.5, zorder=3)
        ax.plot(g, y, "o", markersize=7, markerfacecolor=BLUE, markeredgecolor=SURFACE,
                markeredgewidth=1.5, zorder=4)
    ax.axvline(1.0, color=TEXT2, linewidth=1, linestyle=(0, (3, 3)), zorder=0)
    ax.set_yticks(range(n))
    ax.set_yticklabels(list(reversed(ks)), fontsize=8)
    ticks = [0.01, 0.03, 0.1, 0.3, 1, 3]
    ax.set_xticks(ticks)
    ax.set_xticklabels([f"{x:g}x" for x in ticks])
    ax.minorticks_off()
    ax.set_xlim(0.007, 5)
    ax.set_ylim(-0.6, n - 0.2)
    ax.set_xlabel("speedup over sequential nvc -O3 (log scale; < 1 = slower)", color=TEXT2)
    dot_legend(ax, [(f"P05, cost model (geomean {geo[0]:.2f}x)", BLUE),
                    (f"offload every SAFE loop ({geo[1]:.2f}x)", ORANGE)],
               ncol=1, fontsize=9, loc="lower left", bbox_to_anchor=(-0.02, 1.0))
    ax.set_title("PolyBench/C LARGE, Tesla T4 + 4 vCPUs", loc="right", fontsize=9,
                 color=TEXT2, y=1.0)
    fig.tight_layout()
    save(fig, "t4")


def correctness():
    names = [("p05.archer.csv", "P05"), ("openai_gpt-oss-120b.archer.csv", "gpt-oss-120b (LLM)"),
             ("ompar-long.archer.csv", "OMPar, longer output limit"),
             ("ompar.archer.csv", "OMPar, as published")]
    d = os.path.join(EVAL, "llm_baseline")
    files = [os.path.join(d, "results", f) for f, _ in names]
    r = subprocess.run([sys.executable, os.path.join(d, "summarize.py")] + files,
                       capture_output=True, text=True, cwd=d, check=True)
    lines = [l for l in r.stdout.splitlines() if l.startswith("|")]
    head = [c.strip() for c in lines[0].strip("|").split("|")]
    wi, ci = head.index("wrong (rate)"), head.index("correct")
    got = {}
    for l in lines[2:]:
        c = [x.strip() for x in l.strip("|").split("|")]
        m = re.match(r"([\d.]+) \((\d+)%\)", c[wi])
        # summarize.py's rate: wrong / (wrong + correct); groups wrong only
        # through a nested group, fp-sensitive or not compiling are outside it.
        got[c[0]] = (float(m.group(1)), float(m.group(1)) + float(c[ci]), int(m.group(2)))
    tools = [(f[:-len(".archer.csv")], label) for f, label in names]
    fig, ax = plt.subplots(figsize=(7.2, 2.3), dpi=200)
    style(ax)
    n = len(tools)
    for j, (tool, label) in enumerate(tools):
        y = n - 1 - j
        wrong, decided, pct = got[tool]
        rate = 100 * wrong / decided
        assert round(rate) == pct, (tool, rate, pct)
        ax.barh(y, max(rate, 0.0001), height=0.55, color=BLUE, linewidth=0)
        ax.text(rate + 1, y, f"{rate:.0f}%  ({wrong:g} of {decided:g})",
                va="center", ha="left", fontsize=9, color=TEXT)
    ax.set_yticks(range(n))
    ax.set_yticklabels([l for _, l in reversed(tools)])
    ax.set_xlim(0, 65)
    ax.set_xticks([0, 10, 20, 30, 40, 50])
    ax.set_xticklabels([f"{x}%" for x in (0, 10, 20, 30, 40, 50)])
    ax.set_xlabel("wrong / (wrong + correct) pragma groups\n"
                  "(exact outputs at 2/8/16 threads; Archer race detector at 4)",
                  color=TEXT2, fontsize=9)
    ax.set_title("PolyBench/C kernels (MEDIUM, CPU pragmas); LLM counts: means over 3 samples", loc="right",
                 fontsize=9, color=TEXT2)
    fig.tight_layout()
    save(fig, "correctness")


def main():
    plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10, "svg.fonttype": "none"})
    apps()
    t4()
    correctness()


if __name__ == "__main__":
    main()
