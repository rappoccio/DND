#!/usr/bin/env python3
"""Summarize the PC class makeup and assigned roles across a recorded batch.

Reads a batch's ``creatures`` and ``encounters`` Parquet tables (Step 5d records) and prints
party sources and templates, roles, classes, archetypes, a class × role table, which
subclasses fill the SUP slot, healer coverage, and the most common role lineups::

    python3 analysis/party_makeup.py                    # experiments/bc_l4macro_6k
    python3 analysis/party_makeup.py mybatch            # a bare name under experiments/
    python3 analysis/party_makeup.py path/to/batch      # or a batch directory

Fixed parties (``party_source`` other than ``generated``) carry no role or subclass; their
class comes from ``class_text`` and their role prints as ``(none)``.

Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import os
import re
from collections import Counter, defaultdict

import pyarrow.dataset as pads

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROLES = ("DEF", "ST", "MT", "CC", "SUP", "(none)")
HEALER_CLASSES = {"Cleric", "Druid", "Bard", "Paladin"}


def batch_dir(name: str) -> str:
    if os.path.isdir(name):
        return name
    return os.path.join(ROOT, "experiments", name)


def load(batch: str):
    creatures = pads.dataset(os.path.join(batch, "creatures")).to_table(
        columns=["encounter_id", "side", "spawned", "summon", "subclass", "role",
                 "archetype", "class_text"]).to_pylist()
    encounters = {r["encounter_id"]: r for r in pads.dataset(os.path.join(batch, "encounters"))
                  .to_table(columns=["encounter_id", "party_template", "party_level", "winner",
                                     "party_source", "map"]).to_pylist()}
    pcs = [r for r in creatures if r["side"] == "pc" and not r["spawned"] and not r["summon"]]
    for r in pcs:
        r["cls"] = (r["subclass"].split(".")[0] if r["subclass"]
                    else re.split(r"[ (/]", r["class_text"] or "?")[0])
        r["role"] = r["role"] or "(none)"
    parties = defaultdict(list)
    for r in pcs:
        parties[r["encounter_id"]].append(r)
    return pcs, parties, encounters


def table(title: str, counts: Counter, total: int, top: int | None = None) -> None:
    print(title)
    for key, n in counts.most_common(top):
        print(f"  {str(key):28s}{n:6d}  {100 * n / total:5.1f}%")
    print()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("batch", nargs="?", default="bc_l4macro_6k",
                    help="a batch directory, or a bare name under experiments/")
    args = ap.parse_args()

    pcs, parties, enc = load(batch_dir(args.batch))
    n_enc, n_pc = len(parties), len(pcs)
    print(f"{n_enc} encounters, {n_pc} PCs ({n_pc / n_enc:.2f}/party)\n")

    table("Party source", Counter(enc[e]["party_source"] for e in parties), n_enc)
    fixed = Counter((enc[e]["map"], " / ".join(r["class_text"] for r in parties[e]))
                    for e in parties if enc[e]["party_source"] != "generated")
    table("Non-generated parties (map, lineup)", fixed, max(1, sum(fixed.values())), 8)
    table("Party template", Counter(enc[e]["party_template"] for e in parties), n_enc)
    table("Role (per PC)", Counter(r["role"] for r in pcs), n_pc)
    table("Class (per PC)", Counter(r["cls"] for r in pcs), n_pc)
    table("PC archetype", Counter(r["archetype"] for r in pcs), n_pc)

    classes = sorted({r["cls"] for r in pcs})
    cxr = Counter((r["cls"], r["role"]) for r in pcs)
    print("Class x role".ljust(12) + "".join(f"{x:>7}" for x in ROLES) + "  total")
    for c in classes:
        print(f"  {c:10s}" + "".join(f"{cxr[(c, x)]:7d}" for x in ROLES)
              + f"{sum(cxr[(c, x)] for x in ROLES):7d}")
    print()

    sup = [r for r in pcs if r["role"] == "SUP"]
    table("SUP slot filled by (subclass)", Counter(r["subclass"] for r in sup), max(1, len(sup)), 12)

    def has_healer(ps):
        return any(p["cls"] in HEALER_CLASSES for p in ps)

    with_sup = sum(1 for ps in parties.values() if any(p["role"] == "SUP" for p in ps))
    with_healer = sum(1 for ps in parties.values() if has_healer(ps))
    print(f"Parties with a SUP-role PC:               {with_sup:5d} ({100 * with_sup / n_enc:.1f}%)")
    print(f"Parties with a Cleric/Druid/Bard/Paladin: {with_healer:5d} "
          f"({100 * with_healer / n_enc:.1f}%)")
    for label, want in (("has healer class", True), ("no healer class", False)):
        es = [e for e, ps in parties.items() if has_healer(ps) == want]
        if es:
            wins = sum(enc[e]["winner"] == "pc" for e in es)
            print(f"  PC win rate, {label}: {100 * wins / len(es):.1f}% of {len(es)}")
    print()

    table("Most common role lineups",
          Counter(" ".join(sorted(p["role"] for p in ps)) for ps in parties.values()), n_enc, 10)


if __name__ == "__main__":
    main()
