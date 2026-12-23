#!/usr/bin/env python3
"""The published spell-value analysis (analysis/spell_analysis.py → SPELL_ANALYSIS.md / .html).

  · each (draw, spell) pair counts once, against its default's label; a default scored as a
    band option (all probabilities equal) is counted as one        (test_compared_against)
  · Markdown tables: right-aligned number columns, escaped pipes   (test_markdown_table)
  · HTML tables sort: header types, per-cell sort keys, the script, escaping
                                                                   (test_html_table)
  · the whole document on a tiny batch, the same content in both  (test_build_end_to_end)

Pure Python and pandas; no engine import.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "analysis"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

import spell_analysis as sa  # noqa: E402
import spell_values as sv  # noqa: E402
from test_spell_values import frames, two_v_one  # noqa: E402


def draws(rows):
    return pd.DataFrame(rows, columns=["encounter_id", "band_options", "band_probs",
                                       "band_pick", "band_default"])


def test_compared_against():
    d = draws([
        # Foo vs an attack default (scored 0, so probabilities differ)
        ("A", ["Attack", "AoE: Foo"], [0.25, 0.75], 1, 0),
        # Foo vs a band-spell default (all probabilities equal); Bar too
        ("B", ["AoE: Bar", "AoE: Foo"], [0.5, 0.5], 0, 0),
        # Foo under two kinds in one draw counts once; Foo as the default is no contrast
        ("C", ["Kite", "AoE: Foo", "Control: Foo"], [0.2, 0.4, 0.4], 0, 0),
        ("D", ["AoE: Foo", "Control: Baz"], [0.5, 0.5], 0, 0),
    ])
    m = sa.compared_against(d).set_index("spell")
    assert m.loc["Foo", "n"] == 3, m
    assert np.isclose(m.loc["Foo", "vs_band"], 1 / 3)
    assert dict(m.loc["Foo", "defaults"]) == {"Attack": 1 / 3, "AoE: Bar": 1 / 3, "Kite": 1 / 3}
    assert m.loc["Baz", "n"] == 1 and m.loc["Baz", "vs_band"] == 1.0
    assert m.loc["Baz", "defaults"] == [("AoE: Foo", 1.0)]
    assert "Bar" not in m.index            # Bar only ever appears as the default
    assert sa.mix_text(sa.compared_against(d), "Nope") == "—"
    print("✅ test_compared_against")


def table():
    return sa.Table("t1", [("Spell", "text"), ("δ", "num")],
                    [[sa.txt("A|B"), sa.num(0.5)], [sa.txt("C"), sa.num(np.nan)],
                     [sa.txt("<x>"), sa.num(-0.25)]], "**Caption.**")


def test_markdown_table():
    md = sa.to_markdown([("h2", "Head"), ("table", table())])
    lines = md.splitlines()
    assert "## Head" in lines and "**Caption.**" in lines
    assert "| Spell | δ |" in lines and "|---|---:|" in lines
    assert "| A\\|B | +0.5000 |" in lines          # a pipe in a cell would split it
    assert "| C | — |" in lines
    print("✅ test_markdown_table")


def test_html_table():
    h = sa.to_html([("p", "See `x` and **y** [here](a.html)."), ("table", table())], "T")
    assert h.startswith("<!DOCTYPE html>") and "<title>T</title>" in h
    assert "<code>x</code>" in h and "<strong>y</strong>" in h and '<a href="a.html">' in h
    assert 'class="sortable" id="t1"' in h and 'data-table="t1"' in h
    assert '<th data-type="text">Spell</th>' in h and '<th data-type="num">δ</th>' in h
    assert '<td class="n" data-v="0.5">+0.5000</td>' in h
    assert '<td class="n" data-v="">—</td>' in h      # no value sorts last
    assert "&lt;x&gt;" in h and "<x>" not in h        # cell text is escaped
    assert "aria-sort" in h and "<script>" in h       # the sorter ships inline
    assert "http" not in h                            # self-contained: nothing fetched
    print("✅ test_html_table")


def test_build_end_to_end():
    cr, tu, dmg, dec = [], [], [], []
    rng = np.random.default_rng(5)
    for i in range(60):
        e = f"E{i}"
        c_, t_ = two_v_one(e)
        cr += c_
        tu += t_
        pick = int(rng.random() < 0.75)
        dmg.append((e, 0, 1, 1, 2, 40 - (8 if pick else 4)))
        dec.append({"encounter_id": e, "turn": 0, "actor": 0,
                    "band_options": ["Attack", "AoE: Foo"], "band_probs": [0.25, 0.75],
                    "band_pick": pick, "band_default": 0})
    f = frames(cr, tu, dmg, decisions=pd.DataFrame(dec))
    d, t, tab, opc = sv.run(f, boot=50)
    blocks = sa.build(f, d, t, tab, opc, batches=["tiny_abc1234"], commit="abc1234")
    md = sa.to_markdown(blocks)
    h = sa.to_html(blocks, "x")
    assert md.startswith("# Spell values for generated PCs")
    assert "60 fights from `tiny_abc1234`" in md and "`abc1234`" in md
    assert "| Foo |" in md and "Attack (100%)" in md
    tables = [b[1] for b in blocks if b[0] == "table"]
    assert [x.tid for x in tables] == ["spells", "defaults", "bands"]
    for x in tables:                                  # every table sorts in the HTML
        assert f'class="sortable" id="{x.tid}"' in h
        assert all(len(r) == len(x.columns) for r in x.rows)
    print("✅ test_build_end_to_end")


if __name__ == "__main__":
    test_compared_against()
    test_markdown_table()
    test_html_table()
    test_build_end_to_end()
    print("all spell_analysis tests passed")
