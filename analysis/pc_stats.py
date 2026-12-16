#!/usr/bin/env python3
"""Per-PC, per-combat stats from a recorded batch: one row per (encounter, PC).

Writes ``experiments/<batch>/analysis/pc_stats.parquet`` (what ``class_hists.py`` and
``class_tables.py`` read) and prints the per-class means::

    python3 analysis/pc_stats.py                    # experiments/bc_l4macro_6k
    python3 analysis/pc_stats.py mybatch            # a bare name under experiments/
    python3 analysis/pc_stats.py path/to/batch

A PC's summons (Primal Companion, Summon Fey, Invoke Duplicity) are credited to the PC.
"Enemy" means the other side. Rates are NaN for a PC that never had the chance (no attacks
made, no saves forced). Every stat is listed with its meaning in ``metrics.METRICS``.

Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import os
import sys

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import records  # noqa: E402
from metrics import METRICS  # noqa: E402

KEY = ["encounter_id", "agent"]

# Conditions that cost the creature its turn.
DENY = {"Paralyzed", "Incapacitated", "Stunned", "Unconscious", "Petrified"}
# Conditions that give attackers advantage against the creature.
ADV_CONDS = {"Paralyzed", "Stunned", "Unconscious", "Restrained", "Blinded", "Prone",
             "Petrified"}
# Ally buffs, for buff uptime.
BUFFS = {"Aided", "Blessed", "BladeWarded", "Invisible", "GreaterInvisible", "Hasted",
         "Sanctuary", "Longstriding", "MindBlank", "Barkskinned"}
# condition_on rows that are not a harmful condition on an enemy.
NOT_HARMFUL = BUFFS | {"Push", "Pull", "StunningStrikeSaved", "HasteLethargy", "Shapechange",
                       "WindWalk", "Gaseous"}
# Healing rolls that grant temp HP, not hit points.
TEMP_HEAL_LABELS = {"Vitality of the Tree", "Mantle of Inspiration", "Refreshing Step"}
UNPRODUCTIVE_ACTIONS = {"Dodge"}

REQUESTED = list(METRICS)[:6]


def _count(df: pd.DataFrame, col: str = "agent", name: str = "n") -> pd.Series:
    return df.groupby(["encounter_id", col]).size().rename(name).rename_axis(KEY)


def _sum(df: pd.DataFrame, val: str, col: str = "own") -> pd.Series:
    return df.groupby(["encounter_id", col])[val].sum().rename_axis(KEY)


def covered_turns(iv: pd.DataFrame, turns: pd.DataFrame, inclusive: bool = False) -> pd.DataFrame:
    """Rows of iv (encounter_id, target, on_seg, end_seg, ...) joined to each of the target's
    turns that began while the interval was up. inclusive also takes a turn whose first segment
    is the one the interval ended in (a condition cleared at the start of that turn)."""
    m = iv.merge(turns[["encounter_id", "actor", "turn", "round", "start_seg"]],
                 left_on=["encounter_id", "target"], right_on=["encounter_id", "actor"])
    late = (m.start_seg <= m.end_seg) if inclusive else (m.start_seg < m.end_seg)
    return m[(m.on_seg < m.start_seg) & late]


def hp_timeline(B: records.Batch):
    """Walk each real PC's damage and healing in order. Returns (end HP per PC, heals that
    picked a PC up from 0 with the healer, intervals spent at 0 HP, every heal with whether it
    left the target at max HP)."""
    pcs = B.pcs.set_index(KEY)
    pc_keys = set(pcs.index)
    d = B.damage[["encounter_id", "segment", "roll", "target", "hp_after"]].copy()
    d = d[[k in pc_keys for k in zip(d.encounter_id, d.target)]]
    d["kind"], d["amount"], d["source"], d["order"] = "damage", 0, -1, 0
    h = B.effects[B.effects.kind == "healing"][["encounter_id", "segment", "source", "target",
                                                "amount"]].copy()
    h = h[[k in pc_keys for k in zip(h.encounter_id, h.target)]]
    h["kind"], h["hp_after"], h["roll"], h["order"] = "healing", 0, -1, 1
    ev = pd.concat([d, h]).sort_values(["encounter_id", "target", "segment", "order", "roll"])

    end_hp, pickups, downs, heals = {}, [], [], []
    for (e, a), g in ev.groupby(["encounter_id", "target"], sort=False):
        mx = int(pcs.at[(e, a), "max_hp"])
        hp, down_at = mx, None
        for kind, seg, amt, after, src in zip(g.kind, g.segment, g.amount, g.hp_after, g.source):
            if kind == "damage":
                hp = int(after)
                if hp <= 0 and down_at is None:
                    down_at = seg
            else:
                if hp <= 0 and down_at is not None:
                    pickups.append((e, src, a, seg))
                    downs.append((e, a, down_at, seg))
                    down_at = None
                heals.append((e, src, a, seg, hp + int(amt) >= mx))
                hp = min(mx, hp + int(amt))
        if down_at is not None:
            downs.append((e, a, down_at, np.inf))
        end_hp[(e, a)] = hp
    end = pd.Series(end_hp, name="hp_end", dtype=float)
    end.index.names = KEY
    return (end,
            pd.DataFrame(pickups, columns=["encounter_id", "source", "target", "segment"]),
            pd.DataFrame(downs, columns=["encounter_id", "target", "on_seg", "end_seg"]),
            pd.DataFrame(heals, columns=["encounter_id", "source", "target", "segment", "capped"]))


def compute(B: records.Batch) -> pd.DataFrame:
    pcs = B.pcs.set_index(KEY)
    out = pcs[["name", "cls", "sub", "role", "level", "party_level", "difficulty", "winner",
               "max_hp"]].copy()
    turns = B.turns
    first_round = turns.groupby("encounter_id")["round"].min()
    enc = B.encounters.set_index("encounter_id")

    # --- damage dealt / taken -------------------------------------------------------------
    d = B.damage.copy()
    d["own"] = B.owner_col(d, "source")
    d["tside"] = B.side_col(d, "target")
    d = d.merge(turns[["encounter_id", "turn", "round"]], on=["encounter_id", "turn"],
                how="left")
    ed = d[(d.own >= 0) & (d.tside == "npc")]
    out["dmg_total"] = _sum(ed, "amount")
    out["dmg_r1"] = _sum(ed[ed["round"] == ed.encounter_id.map(first_round)], "amount")
    dealt = out.dmg_total.replace(0, np.nan)
    out["resisted_frac"] = _sum(ed[ed.mult < 1], "amount").reindex(out.index).fillna(0) / dealt
    out["vuln_frac"] = _sum(ed[ed.mult > 1], "amount").reindex(out.index).fillna(0) / dealt
    per_seg = ed.groupby(["encounter_id", "own", "segment"]).target.nunique()
    out["aoe_targets"] = per_seg.groupby(level=[0, 1]).mean().rename_axis(KEY)

    kills_d = ed[(ed.hp_after <= 0) & (ed.roll >= 0)]
    by_roll = kills_d.groupby(["encounter_id", "roll", "target", "own"]).agg(
        amount=("amount", "sum"), mult=("mult", "first")).reset_index()
    by_roll = by_roll.merge(B.rolls[["encounter_id", "roll", "total"]], on=["encounter_id", "roll"])
    by_roll["overkill"] = np.maximum(0, np.round(by_roll.total * by_roll.mult) - by_roll.amount)
    out["overkill"] = _sum(by_roll, "overkill")

    td = d[d.tside == "pc"]
    out["dmg_taken"] = _sum(td, "amount", "target")
    out["temp_absorbed"] = _sum(td, "temp_absorbed", "target")

    # --- kills, downs, deaths --------------------------------------------------------------
    ef = B.effects
    deaths = ef[ef.kind == "death"].copy()
    deaths["own"] = B.owner_col(deaths, "source")
    deaths["tside"] = B.side_col(deaths, "target")
    deaths = deaths.merge(turns[["encounter_id", "turn", "round"]], on=["encounter_id", "turn"],
                          how="left")
    k = deaths[(deaths.own >= 0) & (deaths.tside == "npc")]
    out["kills"] = _count(k, "own")
    k = k.assign(rnd=k["round"] - k.encounter_id.map(first_round) + 1)   # 1-based
    out["first_kill_round"] = k.groupby(["encounter_id", "own"]).rnd.min().rename_axis(KEY)
    out["downs"] = _count(ef[ef.kind == "down"], "target")
    out["died"] = _count(deaths[deaths.tside == "pc"], "target").clip(upper=1)

    # --- healing ---------------------------------------------------------------------------
    hl = ef[ef.kind == "healing"].copy()
    hl["own"] = B.owner_col(hl, "source")
    hl["tside"] = B.side_col(hl, "target")
    hl = hl[(hl.own >= 0) & (hl.tside == "pc")]
    out["heal_total"] = _sum(hl, "amount")
    end_hp, pickups, down_iv, heals = hp_timeline(B)
    # Overheal proxy. A healing roll records only its dice (the spellcasting modifier and
    # bonuses like Disciple of Life are not in the record), so the amount a heal *would* have
    # restored is unknown. What is known: a heal that restored nothing (a roll with no HP
    # gained) and one that hit the target's max HP. Both wasted some healing.
    hr = B.rolls[(B.rolls.kind == "healing") & (B.rolls.target >= 0)
                 & ~B.rolls.label.isin(TEMP_HEAL_LABELS)].copy()
    hr["own"] = B.owner_col(hr, "roller")
    hr = hr[hr.own >= 0]
    got = set(zip(hl.encounter_id, hl.segment, hl.target))
    hr = hr[[(e, sg, t) not in got for e, sg, t in zip(hr.encounter_id, hr.segment, hr.target)]]
    heals["own"] = B.owner_col(heals, "source")
    capped = pd.concat([hr[["encounter_id", "own"]].assign(capped=True),
                        heals[heals.own >= 0][["encounter_id", "own", "capped"]]])
    out["overheal_frac"] = (capped.groupby(["encounter_id", "own"]).capped.mean()
                            .rename_axis(KEY))
    out["hp_end_frac"] = (end_hp.reindex(out.index).fillna(out.max_hp) / out.max_hp)
    out.loc[out.died.fillna(0) > 0, "hp_end_frac"] = 0.0
    pickups["own"] = B.owner_col(pickups, "source")
    out["heal_from_zero"] = _count(pickups[pickups.own >= 0], "own")

    # --- conditions ------------------------------------------------------------------------
    iv = B.condition_intervals()
    iv["own"] = B.owner_col(iv, "source")
    iv["tside"] = B.side_col(iv, "target")
    mine = iv[iv.own >= 0]
    harm = mine[(mine.tside == "npc") & ~mine.name.isin(NOT_HARMFUL)]
    out["conditions_landed"] = _count(harm, "own")

    # A turn counts as skipped when a turn-denying condition was up as it began AND the creature
    # took no action or bonus action in it: the records' condition_off rows are not always where
    # the engine actually lifted the condition, so the turn itself is the evidence.
    sg = B.segments
    acted = sg[sg.kind.isin(["Action", "Bonus Action"])]
    acted = set(zip(acted.encounter_id, acted.turn, acted.actor))
    denied = covered_turns(harm[harm.name.isin(DENY)], turns, inclusive=True)
    denied = denied[[(e, t, a) not in acted
                     for e, t, a in zip(denied.encounter_id, denied.turn, denied.actor)]]
    denied = denied.drop_duplicates(["encounter_id", "own", "target", "turn"])
    out["turns_denied"] = _count(denied, "own")
    out["enemies_denied"] = denied.groupby(["encounter_id", "own"]).target.nunique().rename_axis(KEY)

    buffs = covered_turns(mine[(mine.tside == "pc") & mine.name.isin(BUFFS)], turns)
    buffs = buffs.drop_duplicates(["encounter_id", "own", "target", "turn"])
    out["buff_turns"] = _count(buffs, "own")

    # --- attack rolls ----------------------------------------------------------------------
    r = B.rolls
    at = r[(r.kind == "attack") & r.result.isin(["hit", "miss"])].copy()
    at["own"] = B.owner_col(at, "roller")
    at["rside"] = B.side_col(at, "roller")
    at["tside"] = B.side_col(at, "target")
    mine_at = at[(at.own >= 0) & (at.tside == "npc")]
    n_at = _count(mine_at, "own")
    out["hit_rate"] = _count(mine_at[mine_at.result == "hit"], "own").reindex(n_at.index).fillna(0) / n_at
    out["crit_rate"] = _count(mine_at[mine_at.crit], "own").reindex(n_at.index).fillna(0) / n_at
    out["dmg_per_attack"] = out.dmg_total.fillna(0) / n_at
    vs = at[(at.rside == "npc") & (at.tside == "pc")]
    out["times_targeted"] = _count(vs, "target")
    out["enemy_miss_rate"] = (_count(vs[vs.result == "miss"], "target")
                              .reindex(out.times_targeted.dropna().index).fillna(0)
                              / out.times_targeted)

    adv = mine_at[mine_at.adv > 0][["encounter_id", "roll", "segment", "target", "own"]]
    adv = adv.merge(harm[harm.name.isin(ADV_CONDS)][["encounter_id", "target", "own", "on_seg",
                                                     "end_seg"]].rename(columns={"own": "giver"}),
                    on=["encounter_id", "target"])
    adv = adv[(adv.on_seg < adv.segment) & (adv.segment <= adv.end_seg) & (adv.giver != adv.own)]
    adv = adv.drop_duplicates(["encounter_id", "roll", "giver"])
    out["adv_granted"] = _count(adv, "giver")

    # --- saves forced ----------------------------------------------------------------------
    sv = r[(r.kind == "save") & r.result.isin(["success", "fail"])].copy()
    sv["own"] = B.owner_col(sv, "target")
    sv["rside"] = B.side_col(sv, "roller")
    sv = sv[(sv.own >= 0) & (sv.rside == "npc")]
    out["saves_forced"] = _count(sv, "own")
    out["save_fail_rate"] = (_count(sv[sv.result == "fail"], "own").reindex(
        out.saves_forced.dropna().index).fillna(0) / out.saves_forced)
    landed = harm[["encounter_id", "on_seg", "target", "own"]].drop_duplicates().assign(hit=1)
    sv = sv.merge(landed.rename(columns={"on_seg": "segment", "target": "roller"}),
                  on=["encounter_id", "segment", "roller", "own"], how="left")
    cond_labels = set(sv[sv.hit == 1].label)
    att = sv[sv.label.isin(cond_labels)].drop_duplicates(["encounter_id", "roll"])
    out["cond_success_rate"] = (_count(att[att.hit == 1], "own").reindex(
        _count(att, "own").index).fillna(0) / _count(att, "own"))

    # --- turns and action economy ----------------------------------------------------------
    own_turns = turns[[k in out.index for k in zip(turns.encounter_id, turns.actor)]]
    n_turns = _count(own_turns, "actor")
    out["dmg_per_turn"] = out.dmg_total.fillna(0) / n_turns

    acts = sg[sg.kind.isin(["Action", "Bonus Action"]) & ~sg.action.isin(UNPRODUCTIVE_ACTIONS)]
    busy = set(zip(acts.encounter_id, acts.turn, acts.actor))
    pc_iv = iv[(iv.tside == "pc") & iv.name.isin(DENY)][["encounter_id", "target", "on_seg",
                                                        "end_seg"]]
    unable = covered_turns(pd.concat([pc_iv, down_iv]), turns)
    unable = set(zip(unable.encounter_id, unable.turn))
    able = own_turns[[(e, t) not in unable for e, t in zip(own_turns.encounter_id, own_turns.turn)]]
    wasted = able[[(e, t, a) not in busy for e, t, a in zip(able.encounter_id, able.turn, able.actor)]]
    out["wasted_turn_frac"] = (_count(wasted, "actor").reindex(_count(able, "actor").index)
                               .fillna(0) / _count(able, "actor"))

    sg_pc = sg[[k in out.index for k in zip(sg.encounter_id, sg.actor)]]
    on_own = sg_pc.merge(turns[["encounter_id", "turn", "actor"]], on=["encounter_id", "turn", "actor"])
    out["ba_rate"] = _count(on_own[on_own.kind == "Bonus Action"], "actor").reindex(n_turns.index).fillna(0) / n_turns
    out["feet_per_turn"] = _sum(on_own[on_own.kind == "Move"], "feet", "actor").reindex(n_turns.index).fillna(0) / n_turns
    rounds = out.index.get_level_values(0).map(enc["rounds"]).astype(float).values
    out["reactions_per_round"] = (_count(sg_pc[sg_pc.kind == "Reaction"], "actor")
                                  .reindex(out.index).fillna(0) / np.where(rounds > 0, rounds, np.nan))
    casts = sg_pc[(sg_pc.action == "Cast") & (sg_pc.slot_level > 0)]
    out["slots_spent"] = _count(casts, "actor")
    out["slot_levels_spent"] = _sum(casts, "slot_level", "actor")

    # --- counts default to 0; rates stay NaN where undefined ----------------------------------
    counts = ["dmg_total", "dmg_r1", "overkill", "dmg_taken", "temp_absorbed", "kills", "downs",
              "died", "heal_total", "heal_from_zero", "conditions_landed", "turns_denied",
              "enemies_denied", "buff_turns", "times_targeted", "adv_granted", "saves_forced",
              "slots_spent", "slot_levels_spent"]
    out[counts] = out[counts].fillna(0)
    party = out.groupby(level=0).dmg_total.transform("sum")
    out["dmg_share"] = out.dmg_total / party.replace(0, np.nan)
    return out.reset_index()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("batch", nargs="?", default=records.DEFAULT_BATCH)
    args = ap.parse_args()
    B = records.load(args.batch)
    df = compute(B)
    path = os.path.join(records.out_dir(args.batch), "pc_stats.parquet")
    df.to_parquet(path, index=False)
    print(f"{len(df)} PC-combats from {df.encounter_id.nunique()} encounters -> {path}\n")
    cols = REQUESTED
    with pd.option_context("display.width", 200, "display.max_columns", 20,
                           "display.float_format", "{:.2f}".format):
        print("Per-class means:")
        t = df.groupby("cls")[cols].mean()
        t.insert(0, "n", df.groupby("cls").size())
        print(t.rename(columns={c: METRICS[c][1] for c in cols}).to_string())


if __name__ == "__main__":
    main()
