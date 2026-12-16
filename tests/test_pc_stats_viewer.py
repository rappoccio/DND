#!/usr/bin/env python3
"""The PC stats viewer's filter-and-group step and renderer (analysis/viewer, PC_STATS_VIEWER_PLAN.md D21).

Data is built here by hand: 2 classes × 2 subclasses × 2 batches, values picked so every
bin edge and normalized height can be worked out on paper. No parquet is read.

  · filter sets offer "—" for missing role/winner, sorted last  (test_options_with_missing)
  · filters keep "—" rows, and color stays with the group       (test_select_filters_and_colors)
  · golden: render() bin edges, heights, colors, styles, legend (test_render_golden)
  · a folded tail is clipped into the last bin, x label says ≥  (test_render_folds_the_tail)
  · zoom draws one plot; batch labels drop the shared prefix    (test_zoom_and_batch_labels)
  · saved PNG directories follow D16                            (test_save_dirs)
  · the window's stat list and Save-PNG name (no Tk window)      (test_window_helpers)

Headless (Agg); no engine import.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "analysis"))

import matplotlib  # noqa: E402
matplotlib.use("Agg")

import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402
from matplotlib.patches import StepPatch  # noqa: E402

from viewer.render import LINESTYLES, PALETTE, render, short_batches  # noqa: E402
from viewer.view import NONE, View, options, select  # noqa: E402

B1, B2 = "bc_t", "bc_t_new"          # short labels "t" and "new"
EDGES = [-0.5, 0.5, 1.5, 2.5, 3.5]

# (batch, sub) -> kills values, and the heights each must draw over EDGES.
CASES = {
    (B1, "A.x"): ([0, 0, 1, 1],          [0.5, 0.5, 0, 0]),
    (B2, "A.x"): ([0],                   [1, 0, 0, 0]),
    (B1, "A.y"): ([1, 2, 2, 2],          [0, 0.25, 0.75, 0]),
    (B2, "A.y"): ([2, 3],                [0, 0, 0.5, 0.5]),
    (B1, "B.x"): ([3, 3],                [0, 0, 0, 1]),
    (B2, "B.x"): ([1, 1, 1, 3],          [0, 0.75, 0, 0.25]),
    (B1, "B.y"): ([0, 1, 2, 3],          [0.25, 0.25, 0.25, 0.25]),
    (B2, "B.y"): ([0, 0, 0, 0, np.nan],  [1, 0, 0, 0]),   # the NaN is not counted
}


def make_data():
    rows = []
    for (batch, sub), (vals, _) in CASES.items():
        for v in vals:
            rows.append({"batch": batch, "cls": sub.split(".")[0], "sub": sub, "kills": v,
                         "role": "ST", "winner": "pc", "party_level": 3,
                         "difficulty": "Low"})
    df = pd.DataFrame(rows)
    # Missing role and winner on A.x in batch 1; A.y in batch 2 is a SUP draw.
    a1 = (df.batch == B1) & (df["sub"] == "A.x")
    df.loc[a1, "role"] = None
    a2 = (df.batch == B2) & (df["sub"] == "A.y")
    df.loc[a2, "role"] = "SUP"
    df.loc[a2, "winner"] = None
    return df


def test_options_with_missing():
    df = make_data()
    assert options(df, "role") == ["ST", "SUP", NONE], options(df, "role")
    assert options(df, "winner") == ["pc", NONE]
    assert options(df, "party_level") == [3]
    print("✅ test_options_with_missing")


def test_select_filters_and_colors():
    df = make_data()
    plots = select(df, View("kills", batches=(B1, B2)))
    assert [p.key for p in plots] == ["A", "B"]
    got = [(c.group, c.batch, c.color_index, c.batch_index, len(c.values)) for c in plots[0].curves]
    assert got == [("A.x", B1, 0, 0, 4), ("A.x", B2, 0, 1, 1),
                   ("A.y", B1, 1, 0, 4), ("A.y", B2, 1, 1, 2)], got
    assert len(plots[1].curves[-1].values) == 4          # NaN dropped

    # role "—" keeps only the missing-role rows: A.x in batch 1.
    plots = select(df, View("kills", filters={"role": {NONE}}, batches=(B1, B2)))
    assert [(c.group, c.batch) for c in plots[0].curves] == [("A.x", B1)]
    assert plots[1].curves == []

    # winner "—": the draws, A.y in batch 2. A.y keeps color 1 with A.x filtered away.
    plots = select(df, View("kills", filters={"winner": {NONE}}, batches=(B1, B2)))
    c = plots[0].curves
    assert [(x.group, x.batch, x.color_index) for x in c] == [("A.y", B2, 1)], c

    # Several values, None among them, and a class limit.
    plots = select(df, View("kills", filters={"winner": {"pc", NONE}, "cls": {"B"}},
                            batches=(B1, B2)))
    assert [len(p.curves) for p in plots] == [0, 4]
    print("✅ test_select_filters_and_colors")


def curves_of(ax):
    return [a for a in ax.patches if isinstance(a, StepPatch)]


def test_render_golden():
    df = make_data()
    fig = render(df, View("kills", batches=(B1, B2)))
    axes = [ax for ax in fig.axes if ax.get_visible()]
    assert [ax.get_title(loc="left") for ax in axes] == ["A", "B"]
    order = [(B1, "A.x"), (B2, "A.x"), (B1, "A.y"), (B2, "A.y"),
             (B1, "B.x"), (B2, "B.x"), (B1, "B.y"), (B2, "B.y")]
    patches = curves_of(axes[0]) + curves_of(axes[1])
    assert len(patches) == 8
    for (batch, sub), p in zip(order, patches):
        values, edges = p.get_data()[:2]
        assert np.allclose(edges, EDGES), edges
        assert np.allclose(values, CASES[(batch, sub)][1]), (batch, sub, values)
        assert p.get_fill() is False
        sub_i = 0 if sub.endswith("x") else 1
        assert matplotlib.colors.to_hex(p.get_edgecolor()) == PALETTE[sub_i]
        assert p.get_linestyle() == LINESTYLES[0 if batch == B1 else 1], (p.get_linestyle(), batch)
    labels = [t.get_text() for t in axes[0].get_legend().get_texts()]
    assert labels == ["x · t  n=4 μ=0.5", "x · new  n=1 μ=0",
                      "y · t  n=4 μ=1.75", "y · new  n=2 μ=2.5"], labels
    assert "(last bin ≥)" not in axes[0].get_xlabel() + axes[1].get_xlabel()
    texts = [t.get_text() for t in fig.texts]
    assert texts[0] == "Kills per combat" and texts[1] == "enemies this PC dropped", texts
    assert "bc_t_new (dashed, 'new') n=12" in texts[2], texts[2]
    assert "bc_t (solid, 't') n=14" in texts[2], texts[2]
    fig.canvas.draw()                                    # lays out without pyplot
    print("✅ test_render_golden")


def test_render_folds_the_tail():
    # 200 ones and one 40: the 99th percentile is 1, so edges are -0.5, 0.5, 1.5 and the
    # 40 is clipped into the last bin.
    rows = [{"batch": B1, "cls": "A", "sub": "A.x", "kills": 1}] * 200
    rows += [{"batch": B1, "cls": "A", "sub": "A.y", "kills": k} for k in (0, 40)]
    fig = render(pd.DataFrame(rows), View("kills", batches=(B1,)))
    ax = fig.axes[0]
    (px, py) = curves_of(ax)
    assert np.allclose(px.get_data()[1], [-0.5, 0.5, 1.5])
    assert np.allclose(px.get_data()[0], [0, 1])
    assert np.allclose(py.get_data()[0], [0.5, 0.5])
    assert ax.get_xlabel().endswith("(last bin ≥)")
    # One batch: no batch in the legend; the mean is of the unclipped values.
    assert [t.get_text() for t in ax.get_legend().get_texts()] == ["x  n=200 μ=1", "y  n=2 μ=20"]
    print("✅ test_render_folds_the_tail")


def test_zoom_and_batch_labels():
    df = make_data()
    fig = render(df, View("kills", batches=(B1, B2), zoom="B"))
    visible = [ax for ax in fig.axes if ax.get_visible()]
    assert len(visible) == 1 and visible[0].get_title(loc="left") == "B"
    assert "zoomed to B" in fig.texts[2].get_text()
    assert short_batches(["bc_l4macro_6k", "bc_l4macro_6k_b7c"]) == {
        "bc_l4macro_6k": "6k", "bc_l4macro_6k_b7c": "b7c"}
    assert short_batches(["run_a_x", "run_b_x"]) == {"run_a_x": "a_x", "run_b_x": "b_x"}
    assert short_batches(["bc_l4macro_6k"]) == {"bc_l4macro_6k": "bc_l4macro_6k"}
    print("✅ test_zoom_and_batch_labels")


def test_save_dirs():
    import runpy
    cli = runpy.run_path(os.path.join(ROOT, "analysis", "viewer", "__main__.py"),
                         run_name="viewer_cli")
    import argparse
    filters, tag = cli["parse_filters"](argparse.Namespace(levels="1-4", difficulty="High"))
    assert filters == {"party_level": {1, 2, 3, 4}, "difficulty": {"High"}}
    assert tag == ["L1-4", "High"]
    import shutil
    import tempfile
    tmp = tempfile.mkdtemp()
    try:
        b1, b2 = os.path.join(tmp, "b1"), os.path.join(tmp, "b2")
        os.makedirs(b1)
        os.makedirs(b2)
        assert cli["save_dir"]([b1], []) == os.path.join(b1, "analysis", "hists")
        assert cli["save_dir"]([b1], tag) == os.path.join(b1, "analysis", "hists_L1-4_High")
        assert cli["save_dir"]([b1, b2], tag) == os.path.join(
            b2, "analysis", "hists_vs_b1_L1-4_High")
    finally:
        shutil.rmtree(tmp)
    print("✅ test_save_dirs")


def test_window_helpers():
    from metrics import METRICS
    from viewer.app import CATEGORIES, stat_choices, view_hash
    lines, by_label = stat_choices()
    # Every stat once, under its category's header, categories in D11 order.
    assert sorted(by_label.values()) == sorted(METRICS)
    headers = [ln for ln in lines if ln not in by_label]
    assert headers == [f"── {c} ──" for c in CATEGORIES]
    cat = None
    for ln in lines:
        if ln in headers:
            cat = ln.strip("─ ")
        else:
            assert METRICS[by_label[ln]][0] == cat
    # The hash ignores set order and names the whole view.
    a = View(stat="kills", filters={"role": {"ST", NONE}}, batches=(B1, B2))
    b = View(stat="kills", filters={"role": {NONE, "ST"}}, batches=(B1, B2))
    assert view_hash(a) == view_hash(b) and len(view_hash(a)) == 8
    assert view_hash(a) != view_hash(View(stat="kills", filters=a.filters, batches=(B2, B1)))
    assert view_hash(a) != view_hash(View(stat="kills", filters=a.filters, batches=(B1, B2),
                                          zoom="A"))
    print("✅ test_window_helpers")


if __name__ == "__main__":
    test_options_with_missing()
    test_select_filters_and_colors()
    test_render_golden()
    test_render_folds_the_tail()
    test_zoom_and_batch_labels()
    test_save_dirs()
    test_window_helpers()
    print("\nAll PC stats viewer tests passed! 🎉")
