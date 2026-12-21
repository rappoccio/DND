#!/usr/bin/env python3
"""Print a random sample of recorded encounters as a Markdown table, as a sanity check.

One row per encounter: PC makeup (subclass, class and level), the NPCs, rounds lasted, the
winner, and every spell cast in the fight. NPC features that work like spells (breath weapons,
auras, gazes and the like: anything the engine casts through the spell system) are included,
with readable names: ``BreathColdConeMedium`` prints as ``Breath Weapon (Cold Cone)``.
PC and NPC casts are listed separately::

    python3 analysis/audit_sample.py                       # 20 from experiments/bc_l4macro_6k_b7c
    python3 analysis/audit_sample.py mybatch -n 10 --seed 7
    python3 analysis/audit_sample.py path/to/batch --ids 210 382

The default seed is fixed, so the same command gives the same sample.

Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import re
from collections import Counter

import records

DEFAULT_BATCH = "bc_l4macro_6k_b7c"
DEFAULT_SEED = 20261216

BREATH = re.compile(r"^Breath([A-Z][a-z]+)(Cone|Line|Emanation|Sphere)(Low|Medium|High|Enormous|Colossal)?$")


def words(camel: str) -> str:
    return re.sub(r"(?<=[a-z])(?=[A-Z])", " ", camel)


def spell_label(name: str) -> str:
    """Readable name for a spell or spell-like NPC feature."""
    m = BREATH.match(name)
    if m:
        return f"Breath Weapon ({m.group(1)} {m.group(2)})"
    if " " not in name and re.search(r"[a-z][A-Z]", name):   # engine id such as YetiChillingGaze
        return words(name)
    return name


def pc_label(class_text: str | None, fallback: str) -> str:
    m = re.match(r"(\w+)\s*\(([^)]+)\)\s*(\d+)", class_text or "")
    if not m:
        return fallback
    return f"{words(m.group(2))} {m.group(1)} ({m.group(3)})"


def npc_base(name: str) -> str:
    return re.sub(r"\s+\d+$", "", name)          # "Skeleton 2" counts with "Skeleton"


def winner_label(winner: str | None) -> str:
    return {"pc": "PCs", "npc": "NPCs"}.get(winner or "", "Draw")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("batch", nargs="?", default=DEFAULT_BATCH)
    ap.add_argument("-n", type=int, default=20, help="encounters to sample (default 20)")
    ap.add_argument("--seed", type=int, default=DEFAULT_SEED)
    ap.add_argument("--ids", type=int, nargs="*", help="encounter indices instead of a sample")
    args = ap.parse_args()

    enc = records.table(args.batch, "encounters", ["encounter_id", "index", "rounds", "winner",
                                                   "reason"])
    if args.ids:
        pick = enc[enc["index"].isin(args.ids)]
    else:
        pick = enc.sample(min(args.n, len(enc)), random_state=args.seed)
    pick = pick.sort_values("index")
    ids = set(pick.encounter_id)

    cr = records.table(args.batch, "creatures", ["encounter_id", "agent", "name", "side",
                                                 "spawned", "summon", "class_text"])
    cr = cr[cr.encounter_id.isin(ids)]
    seg = records.table(args.batch, "segments", ["encounter_id", "actor", "spell"])
    seg = seg[seg.encounter_id.isin(ids) & (seg.spell.fillna("") != "")]

    print("| # | PC makeup | NPCs | Rounds lasted | Winner (PC, NPC, Draw) | Any spells cast |")
    print("|---|---|---|---|---|---|")
    for e in pick.itertuples():
        c = cr[cr.encounter_id == e.encounter_id]
        real = c[~c.spawned & c.summon.isna()]
        pcs = ", ".join(pc_label(x.class_text, x.name) for x in real[real.side == "pc"].itertuples())
        counts = Counter(npc_base(n) for n in real[real.side == "npc"].name)
        npcs = ", ".join(f"{k}x {n}" for n, k in sorted(counts.items(), key=lambda t: (-t[1], t[0])))
        side = dict(zip(c.agent, c.side))
        s = seg[seg.encounter_id == e.encounter_id]
        cast = {}
        for who in ("pc", "npc"):
            names = sorted({spell_label(x) for x in s[s.actor.map(side) == who].spell})
            cast[who] = ", ".join(names) or "—"
        win = winner_label(e.winner) + (" (round cap)" if e.reason == "round_cap" else "")
        print(f"| {e.index} | {pcs} | {npcs} | {e.rounds} | {win} | "
              f"PC: {cast['pc']} · NPC: {cast['npc']} |")


if __name__ == "__main__":
    main()
