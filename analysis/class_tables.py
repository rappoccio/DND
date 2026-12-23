#!/usr/bin/env python3
"""Per-class tables that are not per-combat histograms:

* win rate with vs without each class (and subclass) in the party, stratified by party level
  and difficulty: the difference is averaged over (level, difficulty) cells weighted by the
  number of parties containing the class, so a class that shows up mostly in easy fights is
  not credited for the easiness;
* the damage-type mix each class deals, and how much of it lands on resistance/vulnerability;
* which spell-slot levels each class spends.

    python3 analysis/class_tables.py                    # experiments/bc_l4macro_6k
    python3 analysis/class_tables.py mybatch --min-n 50

Also writes the tables as CSV under ``experiments/<batch>/analysis/``. Like every project
tool, run it in the container.
"""

from __future__ import annotations

import argparse
import os
import sys

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import records  # noqa: E402


def win_rate_delta(B: records.Batch, col: str, min_n: int) -> pd.DataFrame:
    enc = B.encounters[["encounter_id", "party_level", "difficulty", "winner"]].copy()
    enc["win"] = (enc.winner == "pc").astype(float)
    has = B.pcs.groupby("encounter_id")[col].apply(set)
    enc["groups"] = enc.encounter_id.map(has)
    enc = enc.dropna(subset=["groups"])
    rows = []
    for g in sorted(set().union(*enc.groups)):
        enc["with"] = enc.groups.apply(lambda s: g in s)
        cells = enc.groupby(["party_level", "difficulty"]).apply(
            lambda c: pd.Series({"n_with": c["with"].sum(),
                                 "w_with": c.loc[c["with"], "win"].mean(),
                                 "w_without": c.loc[~c["with"], "win"].mean()}),
            include_groups=False).dropna()
        cells = cells[cells.n_with > 0]
        n = int(enc["with"].sum())
        if n < min_n or cells.empty:
            continue
        delta = np.average(cells.w_with - cells.w_without, weights=cells.n_with)
        rows.append({col: g, "parties": n, "win_with": enc.loc[enc["with"], "win"].mean(),
                     "win_without": enc.loc[~enc["with"], "win"].mean(),
                     "stratified_delta": delta})
    return pd.DataFrame(rows).sort_values("stratified_delta", ascending=False)


def damage_mix(B: records.Batch) -> tuple[pd.DataFrame, pd.DataFrame]:
    d = B.damage.copy()
    d["own"] = B.owner_col(d, "source")
    d["tside"] = B.side_col(d, "target")
    d = d[(d.own >= 0) & (d.tside == "npc")]
    cls = B.pcs.set_index(["encounter_id", "agent"]).cls
    d["cls"] = [cls.get((e, a)) for e, a in zip(d.encounter_id, d.own)]
    d["type"] = d["type"].replace("", "(untyped)")
    mix = d.pivot_table(index="cls", columns="type", values="amount", aggfunc="sum", fill_value=0)
    mix = mix.div(mix.sum(axis=1), axis=0)
    mix = mix.loc[:, mix.max() >= 0.02]          # drop types no class leans on
    mult = d.groupby("cls").apply(lambda g: pd.Series({
        "resisted": g.loc[g.mult < 1, "amount"].sum() / g.amount.sum(),
        "immune_hits": (g.mult == 0).mean(),
        "vulnerable": g.loc[g.mult > 1, "amount"].sum() / g.amount.sum()}),
        include_groups=False)
    return mix, mult


def slot_mix(B: records.Batch) -> pd.DataFrame:
    s = B.segments
    s = s[(s.action == "Cast") & (s.slot_level > 0)]
    cls = B.pcs.set_index(["encounter_id", "agent"]).cls
    s = s.assign(cls=[cls.get((e, a)) for e, a in zip(s.encounter_id, s.actor)]).dropna(subset=["cls"])
    t = s.pivot_table(index="cls", columns="slot_level", values="segment", aggfunc="size",
                      fill_value=0)
    per = t.div(B.pcs.groupby("cls").size(), axis=0).loc[t.index]
    per.columns = [f"L{c}" for c in per.columns]
    return per


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("batch", nargs="?", default=records.DEFAULT_BATCH)
    ap.add_argument("--min-n", type=int, default=30, help="skip groups in fewer parties")
    args = ap.parse_args()
    B = records.load(args.batch)
    out = records.out_dir(args.batch)
    fmt = {"display.width": 200, "display.max_columns": 30, "display.float_format": "{:.3f}".format}

    with pd.option_context(*[x for kv in fmt.items() for x in kv]):
        for col, title in (("cls", "class"), ("sub", "subclass")):
            t = win_rate_delta(B, col, args.min_n)
            t.to_csv(os.path.join(out, f"winrate_{title}.csv"), index=False)
            print(f"Win rate with vs without, by {title} (delta stratified by level x difficulty):")
            print(t.to_string(index=False), "\n")
        mix, mult = damage_mix(B)
        mix.to_csv(os.path.join(out, "damage_types.csv"))
        mult.to_csv(os.path.join(out, "damage_multipliers.csv"))
        print("Damage-type mix (share of each class's enemy damage):")
        print(mix.to_string(), "\n")
        print("Damage landing on resistance / vulnerability (share of damage; immune = share of hits at x0):")
        print(mult.to_string(), "\n")
        slots = slot_mix(B)
        slots.to_csv(os.path.join(out, "slot_levels.csv"))
        print("Leveled casts per combat, by slot level:")
        print(slots.to_string())
    print(f"\nCSV tables -> {out}")


if __name__ == "__main__":
    main()
