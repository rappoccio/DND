"""Shared loader for Step 5d encounter-record batches (Parquet tables under experiments/).

Every analysis script starts from ``load(batch)``, which reads the tables it needs into pandas
and adds the joins they all repeat:

* ``owner``   — (encounter_id, agent) -> the PC who owns that creature. A PC owns itself; a
  summon (Primal Companion, Summon Fey, Invoke Duplicity duplicates) is credited to the PC who
  cast or commands it, so a Beast Master's companion damage counts as the ranger's.
* ``side``    — (encounter_id, agent) -> "pc" / "npc".
* ``pcs``     — one row per real PC (not spawned, not a summon) with ``cls`` and ``sub`` labels.
* ``turn_start`` — (encounter_id, turn) -> the first segment of that turn, for "was this
  condition up when the creature's turn began" tests.

Like every project tool, run it in the container.
"""

from __future__ import annotations

import os
import re

import numpy as np
import pandas as pd
import pyarrow.dataset as pads

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BATCH = "bc_l4macro_6k"

# Summons whose owner is fixed by subclass when no cast of the same name is on record.
SUMMON_SUBCLASS = {"Primal Companion": "Ranger.BeastMaster",
                   "Invoke Duplicity": "Cleric.TrickeryDomain"}


def batch_dir(name: str) -> str:
    if os.path.isdir(name):
        return name
    return os.path.join(ROOT, "experiments", name)


def out_dir(batch: str) -> str:
    d = os.path.join(batch_dir(batch), "analysis")
    os.makedirs(d, exist_ok=True)
    return d


def table(batch: str, name: str, columns: list[str] | None = None) -> pd.DataFrame:
    return pads.dataset(os.path.join(batch_dir(batch), name)).to_table(columns=columns).to_pandas()


def class_of(subclass: str | None, class_text: str | None) -> str:
    if subclass:
        return subclass.split(".")[0]
    return re.split(r"[ (/]", class_text or "?")[0] or "?"


def subclass_label(subclass: str | None, class_text: str | None) -> str:
    if subclass:
        return subclass
    m = re.match(r"\s*(\w+)\s*\(([^)·]+)", class_text or "")
    return f"{m.group(1)}.{m.group(2).strip()}" if m else class_of(None, class_text) + ".?"


class Batch:
    def __init__(self, batch: str):
        self.name = batch
        self.encounters = table(batch, "encounters")
        self.creatures = table(batch, "creatures")
        self.turns = table(batch, "turns")
        self.segments = table(batch, "segments", ["encounter_id", "segment", "turn", "parent",
                                                  "kind", "actor", "action", "spell",
                                                  "slot_level", "targets", "feet"])
        self.rolls = table(batch, "rolls", ["encounter_id", "roll", "turn", "segment", "parent",
                                            "kind", "label", "roller", "target", "adv", "total",
                                            "result", "crit"])
        self.damage = table(batch, "damage")
        self.effects = table(batch, "effects", ["encounter_id", "turn", "segment", "kind",
                                                "source", "target", "name", "amount"])
        self._build()

    def _build(self) -> None:
        c = self.creatures
        c["summon"] = c["summon"].fillna("")
        real = c[(c.side == "pc") & ~c.spawned & (c.summon == "")].copy()
        real["cls"] = [class_of(s, t) for s, t in zip(real.subclass, real.class_text)]
        real["sub"] = [subclass_label(s, t) for s, t in zip(real.subclass, real.class_text)]
        enc = self.encounters.set_index("encounter_id")
        real["party_level"] = real.encounter_id.map(enc.party_level)
        real["difficulty"] = real.encounter_id.map(enc.difficulty)
        real["winner"] = real.encounter_id.map(enc.winner)
        self.pcs = real.reset_index(drop=True)

        self.side = {(e, a): s for e, a, s in zip(c.encounter_id, c.agent, c.side)}
        self.owner = {(e, a): (e, a) for e, a in zip(real.encounter_id, real.agent)}
        self._credit_summons()

        t = self.turns.merge(self.segments.groupby(["encounter_id", "turn"]).segment.min()
                             .rename("start_seg").reset_index(), on=["encounter_id", "turn"],
                             how="left")
        self.turns = t

    def _credit_summons(self) -> None:
        c = self.creatures
        summons = c[(c.summon != "") | c.spawned]
        if summons.empty:
            return
        casts = self.segments[self.segments.spell.fillna("") != ""]
        cast_by = {}
        for e, sp, a in zip(casts.encounter_id, casts.spell, casts.actor):
            cast_by.setdefault((e, sp), a)
        pcs_by_enc = {e: g for e, g in self.pcs.groupby("encounter_id")}
        for _, r in summons.iterrows():
            e, party = r.encounter_id, pcs_by_enc.get(r.encounter_id)
            if party is None:
                continue
            own = cast_by.get((e, r.summon))
            if own is None and r.summon in SUMMON_SUBCLASS:
                hit = party[party.subclass == SUMMON_SUBCLASS[r.summon]]
                own = int(hit.agent.iloc[0]) if len(hit) else None
            if own is None:   # "<owner name> (Duplicate)"
                for a, n in zip(party.agent, party.name):
                    if r["name"].startswith(n):
                        own = a
                        break
            if own is not None and (e, own) in self.owner:
                self.owner[(e, r.agent)] = (e, own)

    # --- helpers -----------------------------------------------------------------------------

    def owner_col(self, df: pd.DataFrame, col: str) -> pd.Series:
        """The owning PC's agent id for df[col], or -1 when it is not a PC or a PC's summon."""
        return pd.Series([self.owner.get((e, a), (None, -1))[1]
                          for e, a in zip(df.encounter_id, df[col])], index=df.index)

    def side_col(self, df: pd.DataFrame, col: str) -> pd.Series:
        return pd.Series([self.side.get((e, a), "") for e, a in zip(df.encounter_id, df[col])],
                         index=df.index)

    def condition_intervals(self) -> pd.DataFrame:
        """Each condition_on with the segment it ended at (condition_off on the same target and
        name, or the target's death, or never: +inf)."""
        e = self.effects
        on = e[e.kind == "condition_on"][["encounter_id", "segment", "source", "target", "name"]]
        off = e[e.kind == "condition_off"][["encounter_id", "segment", "target", "name"]]
        death = (e[e.kind == "death"].groupby(["encounter_id", "target"]).segment.min()
                 .rename("death_seg"))
        on = on.sort_values("segment").reset_index(drop=True)
        off = off.sort_values("segment")
        # first off strictly after each on, same (encounter, target, name)
        merged = pd.merge_asof(on.rename(columns={"segment": "on_seg"}),
                               off.rename(columns={"segment": "off_seg"}).assign(
                                   key_seg=lambda d: d.off_seg),
                               left_on="on_seg", right_on="key_seg",
                               by=["encounter_id", "target", "name"],
                               direction="forward", allow_exact_matches=False)
        merged = merged.join(death, on=["encounter_id", "target"])
        end = merged.off_seg.fillna(np.inf)
        merged["end_seg"] = np.minimum(end, merged.death_seg.fillna(np.inf))
        return merged.drop(columns=["key_seg"])


def load(batch: str = DEFAULT_BATCH) -> Batch:
    return Batch(batch)
