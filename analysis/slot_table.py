#!/usr/bin/env python3
"""The 6b.1 slot-level table (NPC_LEARNING_PLAN.md 6b.1, K9): what level of spell PCs cast, and
at what slot, by PC level.

One row per PC-level band. Real PCs only (no summons or spawned creatures); a cast is a segment
whose ``spell`` is a leveled spell in ``spells.json`` (cantrips and features such as Second Wind
are left out). Columns:

  casts        leveled casts
  4th–5th      casts of 4th- and 5th-level spells
  6th–9th      casts of 6th- to 9th-level spells
  slot 6+      casts paid with a 6th-level slot or higher (upcasts included)
  top spells   the most cast spells in the band

    python3 analysis/slot_table.py 6b1_before
    python3 analysis/slot_table.py 6b1_after --top 8

Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import records  # noqa: E402

BANDS = ((1, 4), (5, 8), (9, 12), (13, 16), (17, 20))


def spell_levels() -> dict[str, int]:
    with open(os.path.join(records.ROOT, "gui", "spells.json")) as f:
        return {s["name"]: int(s["level"]) for s in json.load(f)}


def pc_casts(batch: str):
    """(pc_level, spell, spell_level, slot_level) for every leveled cast by a real PC."""
    lv = spell_levels()
    cr = records.table(batch, "creatures", ["encounter_id", "agent", "side", "spawned",
                                            "summon", "level"])
    cr = cr[(cr.side == "pc") & ~cr.spawned.fillna(False) & cr.summon.isna()]
    pcs = {(r.encounter_id, int(r.agent)): int(r.level or 0) for r in cr.itertuples()}
    seg = records.table(batch, "segments", ["encounter_id", "actor", "spell", "slot_level"])
    seg = seg[seg.spell.notna() & (seg.spell != "")]
    out = []
    for r in seg.itertuples():
        key = (r.encounter_id, int(r.actor))
        if key not in pcs or lv.get(r.spell, 0) <= 0:
            continue
        out.append((pcs[key], r.spell, lv[r.spell], int(r.slot_level or 0)))
    return out


def render(batch: str, top: int) -> str:
    casts = pc_casts(batch)
    lines = [f"Batch {batch}: {len(casts)} leveled PC casts", "",
             "| PC level | casts | 4th–5th | 6th–9th | slot 6+ | top spells |",
             "|---|---|---|---|---|---|"]
    for lo, hi in BANDS:
        rows = [c for c in casts if lo <= c[0] <= hi]
        mid = sum(1 for c in rows if 4 <= c[2] <= 5)
        high = sum(1 for c in rows if c[2] >= 6)
        slot6 = sum(1 for c in rows if max(c[3], c[2]) >= 6)
        names = ", ".join(f"{n} {k}" for n, k in Counter(c[1] for c in rows).most_common(top))
        lines.append(f"| {lo}–{hi} | {len(rows)} | {mid} | {high} | {slot6} | {names} |")
    return "\n".join(lines)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("batch", help="a batch name under experiments/, or a path")
    ap.add_argument("--top", type=int, default=6, help="spells listed per band")
    a = ap.parse_args(argv)
    print(render(a.batch, a.top))
    return 0


if __name__ == "__main__":
    sys.exit(main())
