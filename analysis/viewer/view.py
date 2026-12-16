"""What the PC stats viewer shows, and the data behind it (PC_STATS_VIEWER_PLAN.md D4, D12, D13).

``View`` names one figure: a stat, which column splits it into plots, which column colors
the curves, the filters, the batches and an optional zoom. ``load`` reads the batches'
``pc_stats.parquet``. ``select`` is the pure filter-and-group step that ``render`` draws.

Missing values (``role`` and ``winner`` are None in some rows) become ``NONE`` wherever a
value is shown or filtered on, so sets of them sort and match like any other value.
"""

from __future__ import annotations

import os
from dataclasses import dataclass, field

import numpy as np
import pandas as pd

import records

NONE = "—"                 # how a missing value is shown and filtered on
FILTER_COLUMNS = ("cls", "role", "party_level", "difficulty", "winner")


@dataclass(frozen=True)
class View:
    stat: str
    plots_by: str = "cls"
    colors_by: str = "sub"
    # column -> the values to keep (NONE for missing). A column not named is not filtered.
    filters: dict = field(default_factory=dict)
    batches: tuple = ()
    zoom: object = None    # a plots_by value: draw only that plot, filling the canvas


@dataclass
class Curve:
    group: object          # the colors_by value (NONE for missing)
    color_index: int       # position of the group in its plot's alphabetical order
    batch: str
    batch_index: int       # position of the batch in View.batches: picks the line style
    values: np.ndarray     # the stat, NaN dropped


@dataclass
class Plot:
    key: object            # the plots_by value
    curves: list


def batch_name(batch: str) -> str:
    return os.path.basename(records.batch_dir(batch).rstrip("/"))


def load(batches) -> pd.DataFrame:
    """Every batch's ``pc_stats.parquet``, stacked, with a ``batch`` column."""
    frames = []
    for b in batches:
        src = os.path.join(records.batch_dir(b), "analysis", "pc_stats.parquet")
        if not os.path.exists(src):
            raise FileNotFoundError(f"{src} not found: run analysis/pc_stats.py {b} first")
        frames.append(pd.read_parquet(src).assign(batch=b))
    return pd.concat(frames, ignore_index=True)


def shown(series: pd.Series) -> pd.Series:
    """The column with missing values replaced by NONE."""
    return series.astype(object).where(series.notna(), NONE)


def ordered(values) -> list:
    """Distinct values, sorted, with NONE last. Mixed types sort by their text."""
    vals = set(values)
    has_none = NONE in vals
    vals.discard(NONE)
    try:
        out = sorted(vals)
    except TypeError:
        out = sorted(vals, key=str)
    return out + ([NONE] if has_none else [])


def options(df: pd.DataFrame, column: str) -> list:
    """The choices a filter on ``column`` offers."""
    return ordered(shown(df[column]))


def apply_filters(df: pd.DataFrame, filters: dict) -> pd.DataFrame:
    keep = np.ones(len(df), dtype=bool)
    for col, allowed in filters.items():
        if allowed is None:
            continue
        keep &= shown(df[col]).isin(list(allowed)).to_numpy()
    return df[keep]


def select(df: pd.DataFrame, view: View) -> list:
    """The plots of ``view``, each with its curves: pure, no drawing.

    Plots come in sorted order of ``plots_by`` (only ``zoom``'s plot if set). In a plot,
    curves go group by group, then batch by batch in ``view.batches`` order. A group's
    color index is its place among every group the plot has in the unfiltered data, so a
    filter never repaints the curves that survive it. Groups or batches with no rows after
    the filters get no curve.
    """
    batches = list(view.batches) or ordered(df["batch"])
    df = df[df["batch"].isin(batches)]
    plot_col, color_col = shown(df[view.plots_by]), shown(df[view.colors_by])
    color_order = {
        k: ordered(color_col[plot_col == k]) for k in ordered(plot_col)
    }
    kept = apply_filters(df, view.filters)
    kp, kc = plot_col.loc[kept.index], color_col.loc[kept.index]
    keys = [view.zoom] if view.zoom is not None else list(color_order)
    plots = []
    for key in keys:
        curves = []
        in_plot = kp == key
        for ci, g in enumerate(color_order.get(key, [])):
            in_group = in_plot & (kc == g)
            for bi, b in enumerate(batches):
                rows = kept[in_group & (kept["batch"] == b)]
                if not len(rows):
                    continue
                v = rows[view.stat].to_numpy(dtype=float)
                curves.append(Curve(g, ci, b, bi, v[~np.isnan(v)]))
        plots.append(Plot(key, curves))
    return plots
