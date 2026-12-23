#!/usr/bin/env python3
"""Find turns where a turn-denying condition did not deny the turn, and print each one with the
turn before and the turn after (plus the turn the condition was applied, when that is earlier).

Two kinds of case:

* ``lifted`` — the condition was removed in the first segment of the held creature's own turn,
  and the creature then took an action or bonus action (the Stunning Strike pattern);
* ``acted``  — the condition was still up when the turn began (no removal recorded before or at
  its start), and the creature took an action or bonus action anyway.

    python3 analysis/condition_cases.py                         # summary, then 3 of each kind
    python3 analysis/condition_cases.py --kind acted --name Paralyzed -n 5
    python3 analysis/condition_cases.py --kind lifted --name Stunned --seed 2

Turns are rendered by tools/print_encounter.py. Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import os
import sys

import pandas as pd

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "gui"))
import records  # noqa: E402
from pc_stats import DENY  # noqa: E402


def find_cases(B: records.Batch) -> pd.DataFrame:
    iv = B.condition_intervals()
    iv = iv[iv.name.isin(DENY)].copy()
    iv["tside"] = B.side_col(iv, "target")
    m = iv.merge(B.turns[["encounter_id", "actor", "turn", "round", "start_seg"]],
                 left_on=["encounter_id", "target"], right_on=["encounter_id", "actor"])
    m = m[m.on_seg < m.start_seg]
    sg = B.segments
    act = sg[sg.kind.isin(["Action", "Bonus Action"])]
    acted = set(zip(act.encounter_id, act.turn, act.actor))
    m = m[[(e, t, a) in acted for e, t, a in zip(m.encounter_id, m.turn, m.actor)]]
    lifted = m[m.start_seg == m.end_seg].assign(kind="lifted")
    held = m[m.start_seg < m.end_seg].assign(kind="acted")
    cases = pd.concat([lifted, held])
    # the turn the condition went on
    seg_turn = sg.drop_duplicates(["encounter_id", "segment"]).set_index(
        ["encounter_id", "segment"]).turn
    cases["on_turn"] = [seg_turn.get((e, s), -1) for e, s in zip(cases.encounter_id, cases.on_seg)]
    return cases.drop_duplicates(["encounter_id", "turn", "name", "kind"])


def show(batch: str, case: pd.Series, ds, cache: dict) -> None:
    import print_encounter as pe
    eid = case.encounter_id
    if eid not in cache:
        cache[eid] = pe.Encounter(pe.load(ds, eid))
    enc = cache[eid]
    text = pe.Text(enc, verbose=False)
    by_turn = {t["turn"]: t for t in enc.turns}
    t0 = int(case.turn)
    wanted = sorted({int(case.on_turn), t0 - 1, t0, t0 + 1} - {-1})
    held_state = "removed at the start of its turn" if case.kind == "lifted" else "still up"
    print(f"=== {eid}  turn {t0} (round {case['round'] + 1}): {enc.name(case.target)} "
          f"[{case.tside}] {case['name']} from {enc.name(case.source)}, {held_state}, and it acted")
    prev = None
    for t in wanted:
        if t not in by_turn:
            continue
        if prev is not None and t > prev + 1:
            print("   ...")
        tag = {t0: ">>", int(case.on_turn): "on"}.get(t, "  ")
        print(f"{tag} [turn {t}] {text.turn(by_turn[t])}")
        prev = t
    print()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("batch", nargs="?", default=records.DEFAULT_BATCH)
    ap.add_argument("--kind", choices=["lifted", "acted", "both"], default="both")
    ap.add_argument("--name", choices=sorted(DENY), help="only this condition")
    ap.add_argument("--side", choices=["pc", "npc"], help="only held creatures on this side")
    ap.add_argument("-n", type=int, default=3, help="cases to print per kind")
    ap.add_argument("--seed", type=int, default=0)
    args = ap.parse_args()

    B = records.load(args.batch)
    cases = find_cases(B)
    print("Turns where a creature held by a turn-denying condition still acted:")
    print(cases.groupby(["kind", "name", "tside"]).size().rename("turns").to_string(), "\n")

    if args.name:
        cases = cases[cases.name == args.name]
    if args.side:
        cases = cases[cases.tside == args.side]
    import encounter_store as es
    ds = es.open_batches(es.batch_dir_for(args.batch))
    cache: dict = {}
    for kind in (["lifted", "acted"] if args.kind == "both" else [args.kind]):
        sel = cases[cases.kind == kind]
        if sel.empty:
            continue
        print(f"##### {kind}: {len(sel)} turns, showing {min(args.n, len(sel))}\n")
        for _, c in sel.sample(min(args.n, len(sel)), random_state=args.seed).iterrows():
            show(args.batch, c, ds, cache)


if __name__ == "__main__":
    main()
