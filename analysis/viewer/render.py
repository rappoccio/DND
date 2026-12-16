"""Draw a ``View`` as a matplotlib Figure (PC_STATS_VIEWER_PLAN.md D5–D10, D13, D18).

``render`` builds the figure with ``matplotlib.figure.Figure`` and never touches pyplot's
global state, so ``--save`` (Agg) and the Tk window (TkAgg, V3) draw the same thing.

Each curve is an unfilled step outline of one group in one batch, normalized to its own
count. Color is the group, line style the batch. Bins are shared by every curve in the
figure; a folded tail is clipped into the last bin, marked "≥" on the x label.
"""

from __future__ import annotations

import math

import numpy as np
import pandas as pd
from matplotlib.figure import Figure
from matplotlib.ticker import MaxNLocator

from metrics import METRICS, RATES, bins_for
from viewer.view import NONE, View, apply_filters, ordered, select

# The dataviz skill's reference categorical slots 1–5 (blue, orange, aqua, yellow, magenta),
# checked with its validate_palette.js --mode light: every check passes on adjacent pairs,
# with the contrast WARN that the legend's labels answer. No five hues pass all-pairs, so
# the legend, not color alone, names each curve.
PALETTE = ("#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac")
OVERFLOW = "#9c9c9c"           # a sixth group and beyond: gray, never a cycled hue
LINESTYLES = ("solid", "dashed", "dotted", "dashdot")
LINEWIDTH = 1.6
TEXT, TEXT2, GRID = "#191919", "#666666", "#e6e6e6"

SAVE_FIGSIZE = (17.0, 11.0)    # inches, for every saved PNG whatever the window size
SAVE_DPI = 110
TITLE_INCHES = 0.95            # room kept above the plots for the three title lines


def color_for(index: int) -> str:
    return PALETTE[index] if index < len(PALETTE) else OVERFLOW


def short_batches(batches) -> dict:
    """Batch name -> legend label: what follows the ``_``-separated prefix they share.

    A name that is the whole shared prefix keeps its last part, so ``bc_l4macro_6k`` and
    ``bc_l4macro_6k_b7c`` become ``6k`` and ``b7c``. One batch keeps its whole name.
    """
    parts = {b: b.split("_") for b in batches}
    common = 0
    if len(parts) > 1:
        lists = list(parts.values())
        while all(len(p) > common for p in lists) and len({p[common] for p in lists}) == 1:
            common += 1
    return {b: "_".join(p[common:]) or p[-1] for b, p in parts.items()}


def group_label(group, colors_by: str) -> str:
    if group is NONE or group == NONE:
        return NONE
    s = str(group)
    return s.split(".", 1)[1] if colors_by == "sub" and "." in s else s


def filter_text(filters: dict) -> str:
    parts = []
    for col, allowed in filters.items():
        if allowed is None:
            continue
        vals = ordered(allowed)
        ints = [v for v in vals if isinstance(v, (int, np.integer))]
        if len(ints) == len(vals) > 1 and ints == list(range(ints[0], ints[-1] + 1)):
            parts.append(f"{col} {ints[0]}–{ints[-1]}")
        else:
            parts.append(f"{col} " + ", ".join(str(v) for v in vals))
    return "; ".join(parts) if parts else "no filters"


def grid_shape(n: int) -> tuple:
    cols = min(4, max(1, n))
    return max(1, math.ceil(n / cols)), cols


def render(data, view: View, figsize=SAVE_FIGSIZE) -> Figure:
    """The figure for ``view`` over ``data`` (the loaded batches)."""
    _, label, meaning = METRICS[view.stat]
    batches = list(view.batches) or ordered(data["batch"])
    short = short_batches(batches)
    plots = select(data, view)

    pooled = [c.values for p in plots for c in p.curves]
    pooled = np.concatenate(pooled) if pooled else np.array([], dtype=float)
    edges, folded = bins_for(pd.Series(pooled, dtype=float), view.stat)
    integer_bins = view.stat not in RATES and edges[0] == -0.5

    fig = Figure(figsize=figsize, layout="constrained")
    rows, cols = grid_shape(len(plots))
    axes = fig.subplots(rows, cols, sharex=True, sharey=True, squeeze=False)
    for ax in axes.flat[len(plots):]:
        ax.set_visible(False)

    for ax, plot in zip(axes.flat, plots):
        for c in plot.curves:
            v = np.minimum(c.values, edges[-1] - 1e-9) if folded else c.values
            n = len(v)
            heights, _ = np.histogram(v, bins=edges)
            heights = heights / n if n else heights.astype(float)
            mean = float(np.mean(c.values)) if n else float("nan")
            name = group_label(c.group, view.colors_by)
            if len(batches) > 1:
                name += f" · {short[c.batch]}"
            ax.stairs(heights, edges, color=color_for(c.color_index),
                      linestyle=LINESTYLES[c.batch_index % len(LINESTYLES)],
                      linewidth=LINEWIDTH, label=f"{name}  n={n} μ={mean:.3g}")
        ax.set_title(str(plot.key), fontsize=10, color=TEXT, loc="left")
        if plot.curves:
            ax.legend(fontsize=7, frameon=False, loc="upper right", handlelength=2.6)
        else:
            ax.text(0.5, 0.5, "no rows", transform=ax.transAxes, ha="center",
                    va="center", color=TEXT2, fontsize=9)
        ax.grid(axis="y", color=GRID, linewidth=0.6)
        ax.set_axisbelow(True)
        for s in ("top", "right"):
            ax.spines[s].set_visible(False)
        for s in ("left", "bottom"):
            ax.spines[s].set_color(GRID)
        ax.tick_params(colors=TEXT2, labelsize=8)
    for ax in axes[-1]:
        ax.set_xlabel(label + ("  (last bin ≥)" if folded else ""), fontsize=9, color=TEXT2)
    for ax in axes[:, 0]:
        ax.set_ylabel("share of combats", fontsize=9, color=TEXT2)
    if integer_bins:
        axes[0][0].xaxis.set_major_locator(MaxNLocator(integer=True))
    axes[0][0].set_xlim(edges[0], edges[-1])

    kept = apply_filters(data[data["batch"].isin(batches)], view.filters)
    counts = kept["batch"].value_counts()
    per_batch = ", ".join(
        f"{b}" + (f" ({LINESTYLES[i % 4]}, '{short[b]}')" if len(batches) > 1 else "")
        + f" n={int(counts.get(b, 0))}"
        for i, b in enumerate(batches))
    split = f"plots by {view.plots_by}, colors by {view.colors_by}"
    if view.zoom is not None:
        split += f", zoomed to {view.zoom}"
    h = fig.get_figheight()
    fig.text(0.01, 1 - 0.10 / h, label, fontsize=14, color=TEXT, fontweight="bold",
             ha="left", va="top")
    fig.text(0.01, 1 - 0.42 / h, meaning, fontsize=10, color=TEXT2, ha="left", va="top")
    fig.text(0.01, 1 - 0.64 / h, f"{per_batch} PC-combats · {filter_text(view.filters)} · {split}",
             fontsize=9, color=TEXT2, ha="left", va="top")
    fig.get_layout_engine().set(rect=(0, 0, 1, 1 - TITLE_INCHES / h))
    return fig
