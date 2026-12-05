#!/usr/bin/env python3
"""Draw results/rejection.{svg,png} from results/rejection.json (breakdown.py).

    python3 eval/rejection/plot.py

One horizontal bar per suite: its rejected loops, stacked by primary
category grouped into six families; after each bar, how many of the suite's
loops P05 proves SAFE and how many rejected loops its own hints make SAFE.
The numbers are also in results/rejection.md (the table view).
"""
import json
import os

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.patches import FancyBboxPatch  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
RESULTS = os.path.join(HERE, "results")

# Families in the order breakdown.py's PRIORITY visits them; colors are the
# dataviz reference palette's first six slots, in order (validated: adjacent
# CVD dE >= 11.8, normal-vision >= 20.5; four sit below 3:1 on white, so
# every segment wide enough prints its count, and the table view exists).
FAMILIES = [
    ("Loop shape, early exit", ["loop-shape", "early-exit"], "#257de0"),
    ("Calls (opaque, indirect, recursive)", ["indirect-call", "opaque-callee", "recursion",
                                            "atomic-or-asm", "callee-side-effect"], "#f47230"),
    ("Unnamed base, non-affine subscript", ["unknown-base", "indirect-subscript",
                                            "non-affine-subscript"], "#00b894"),
    ("Pointers may overlap", ["pointer-overlap"], "#f2a600"),
    ("Dependences", ["array-dependence", "scalar-dependence",
                                               "unproven-dependence", "shared-scalar",
                                               "live-out-scalar", "other"], "#ee7fac"),
    ("FP reduction (off by default)", ["fp-reduction"], "#008a17"),
]
NAMES = {"polybench": "PolyBench/C (30 kernels)", "xsbench": "XSBench", "comd": "CoMD"}
TEXT, TEXT2, SURFACE = "#191919", "#666666", "#ffffff"


def main():
    d = json.load(open(os.path.join(RESULTS, "rejection.json")))
    suites = d["suites"]
    vals = {n: {s: sum(d["primary"][s].get(c, 0) for c in cs) for s in suites}
            for n, cs, _ in FAMILIES}
    total = max(d["rejected"][s] for s in suites)

    plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10})
    fig, ax = plt.subplots(figsize=(9.0, 3.4), dpi=200)
    fig.patch.set_facecolor(SURFACE)
    bar_h = 0.5
    # 1 pt of surface on each side of a segment: a 2 pt gap between them.
    ax.set_xlim(0, total * 1.42)
    px = total * 1.42 / (ax.get_window_extent().width / fig.dpi * 72)
    for row, s in enumerate(suites):
        y = len(suites) - 1 - row
        x = 0.0
        for n, _, color in FAMILIES:
            v = vals[n][s]
            if not v:
                continue
            w = max(v - 2 * px, 0.1)
            ax.add_patch(FancyBboxPatch((x + px, y - bar_h / 2), w, bar_h,
                                        boxstyle="round,pad=0,rounding_size=0.06",
                                        mutation_aspect=1 / 40, linewidth=0,
                                        facecolor=color))
            if v >= 3:
                # White on the two dark fills, near-black on the light ones.
                ink = SURFACE if color in ("#257de0", "#008a17") else TEXT
                ax.text(x + v / 2, y, str(v), ha="center", va="center", fontsize=9,
                        color=ink, fontweight="bold")
            x += v
        fixed = d["hint_outcome"][s]["fixed"]
        ax.text(x + total * 0.015, y,
                f"{d['rejected'][s]} of {d['loops'][s]} loops rejected"
                f" ({d['safe'][s]} SAFE)\n{fixed} made SAFE by P05's own hints",
                ha="left", va="center", fontsize=8.5, color=TEXT2)
    ax.set_yticks(range(len(suites)))
    ax.set_yticklabels([NAMES.get(s, s) for s in reversed(suites)], color=TEXT)
    ax.set_xlim(0, total * 1.42)
    ax.set_ylim(-0.6, len(suites) - 0.4)
    ax.set_xlabel("loops P05 cannot prove SAFE, by first blocker", color=TEXT2)
    for side in ("top", "right", "left"):
        ax.spines[side].set_visible(False)
    ax.spines["bottom"].set_color("#cccccc")
    ax.tick_params(axis="y", length=0)
    ax.tick_params(axis="x", colors=TEXT2)
    ax.set_xticks([t for t in range(0, total + 1, 20)])
    ax.grid(axis="x", color="#eeeeee", linewidth=0.8)
    ax.set_axisbelow(True)
    handles = [plt.Rectangle((0, 0), 1, 1, color=c) for _, _, c in FAMILIES]
    ax.legend(handles, [n for n, _, _ in FAMILIES], ncol=3, frameon=False, fontsize=8.5,
              loc="lower left", bbox_to_anchor=(-0.25, 1.0), handlelength=1.0,
              labelcolor=TEXT)
    fig.tight_layout()
    for ext in ("svg", "png"):
        fig.savefig(os.path.join(RESULTS, "rejection." + ext), facecolor=SURFACE)
    print("wrote", os.path.join(RESULTS, "rejection.{svg,png}"))


if __name__ == "__main__":
    main()
