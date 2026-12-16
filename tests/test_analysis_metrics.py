#!/usr/bin/env python3
"""The per-PC stat catalogue and its binning (analysis/metrics.py, PC_STATS_VIEWER_PLAN.md D3, D21).

``metrics.py`` is the one source of labels, rate membership and histogram bins for every
reader of ``pc_stats.parquet``. These checks pin down:

  · every stat pc_stats writes has a category, label, meaning (test_every_stat_is_described)
  · pc_stats.py takes METRICS from metrics.py, not a copy    (test_pc_stats_uses_the_shared_catalogue)
  · which stats count as rates                               (test_rates)
  · rates bin on [0, 1] in 20 bins, never folded             (test_rate_bins)
  · small integer stats get one bin per integer              (test_integer_bins)
  · a long integer tail folds into the last bin              (test_integer_tail_folds)
  · continuous stats get 30 bins up to the 99th percentile   (test_continuous_bins_fold_the_tail)
  · all-zero and empty columns still give usable bins        (test_degenerate_columns)

Pure Python and pandas; no engine import.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "analysis"))

import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

import metrics  # noqa: E402
from metrics import METRICS, RATES, bins_for  # noqa: E402

CATEGORIES = {"offense", "defense", "control", "support", "economy"}


def test_every_stat_is_described():
    # Exactly the stat columns pc_stats.compute() writes: none undocumented, none stale.
    import re
    src = open(os.path.join(ROOT, "analysis", "pc_stats.py")).read()
    written = set(re.findall(r'out\["(\w+)"\]\s*=', src))
    assert set(METRICS) == written, set(METRICS) ^ written
    for name, entry in METRICS.items():
        assert len(entry) == 3, name
        cat, label, meaning = entry
        assert cat in CATEGORIES, (name, cat)
        assert label and meaning, name
    print("✅ test_every_stat_is_described")


def test_pc_stats_uses_the_shared_catalogue():
    import pc_stats
    assert pc_stats.METRICS is metrics.METRICS
    assert pc_stats.REQUESTED == list(METRICS)[:6]
    print("✅ test_pc_stats_uses_the_shared_catalogue")


def test_rates():
    expected = {"hit_rate", "crit_rate", "save_fail_rate", "enemy_miss_rate",
                "cond_success_rate", "resisted_frac", "vuln_frac", "hp_end_frac",
                "overheal_frac", "wasted_turn_frac", "dmg_share", "died",
                "ba_rate"}          # at most one bonus action a turn, so bounded by 1
    assert RATES == expected, RATES ^ expected
    for m in ("dmg_total", "kills", "dmg_per_turn", "reactions_per_round"):
        assert m not in RATES, m     # "per" ratios are not bounded by 1
    print("✅ test_rates")


def test_rate_bins():
    edges, folded = bins_for(pd.Series([0.0, 0.5, 1.0, np.nan]), "hit_rate")
    assert np.allclose(edges, np.arange(21) / 20), edges
    assert folded is False
    print("✅ test_rate_bins")


def test_integer_bins():
    edges, folded = bins_for(pd.Series([0, 1, 1, 2, 3, np.nan]), "kills")
    # 99th percentile 2.96 -> top 3: one bin per value 0..3, centred on the integer.
    assert np.allclose(edges, [-0.5, 0.5, 1.5, 2.5, 3.5]), edges
    assert not folded
    print("✅ test_integer_bins")


def test_integer_tail_folds():
    v = pd.Series([1] * 99 + [2] + [40])          # one outlier past the 99th percentile
    edges, folded = bins_for(v, "kills")
    top = int(np.ceil(np.nanpercentile(v, 99)))
    assert top <= 30
    assert np.allclose(edges, np.arange(-0.5, top + 1.5)), edges
    assert folded
    print("✅ test_integer_tail_folds")


def test_continuous_bins_fold_the_tail():
    v = pd.Series(np.arange(1, 101) * 1.5)         # not integer-valued
    edges, folded = bins_for(v, "dmg_per_turn")
    hi = np.percentile(v, 99)
    assert len(edges) == 31 and edges[0] == 0 and np.isclose(edges[-1], hi), edges
    assert folded                                  # 150 > the 99th percentile
    # An integer stat whose 99th percentile passes 30 bins continuously too.
    edges, folded = bins_for(pd.Series(np.arange(0, 101)), "dmg_total")
    assert len(edges) == 31 and np.isclose(edges[-1], 99.0), edges
    assert folded
    print("✅ test_continuous_bins_fold_the_tail")


def test_degenerate_columns():
    edges, folded = bins_for(pd.Series([0, 0, 0]), "kills")
    assert np.allclose(edges, [-0.5, 0.5, 1.5]) and not folded, edges
    edges, folded = bins_for(pd.Series([np.nan], dtype=float), "dmg_per_turn")
    assert np.allclose(edges, [-0.5, 0.5, 1.5]) and not folded, edges   # nothing to bin
    print("✅ test_degenerate_columns")


if __name__ == "__main__":
    test_every_stat_is_described()
    test_pc_stats_uses_the_shared_catalogue()
    test_rates()
    test_rate_bins()
    test_integer_bins()
    test_integer_tail_folds()
    test_continuous_bins_fold_the_tail()
    test_degenerate_columns()
    print("\nAll analysis metrics tests passed! 🎉")
