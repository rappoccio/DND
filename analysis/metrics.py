"""Labels, grouping and binning for the per-PC stats in ``pc_stats.parquet``.

``METRICS`` names every stat ``pc_stats.py`` computes, with its category, short label and
meaning, in plotting order. ``RATES`` is the subset that lives on [0, 1]. ``bins_for`` picks
shared histogram bins for one stat. These are presentation, not computation: ``pc_stats.py``
and every reader import them from here (PC_STATS_VIEWER_PLAN.md D3).
"""

from __future__ import annotations

import math

import numpy as np
import pandas as pd

# name -> (group, short label, meaning). Order is the plotting order.
METRICS = {
    # the six asked for first
    "dmg_r1":            ("offense", "Damage, round 1", "damage dealt to enemies in round 1"),
    "dmg_total":         ("offense", "Damage per combat", "damage dealt to enemies"),
    "heal_total":        ("support", "Healing per combat", "HP restored to the party (actual, not rolled)"),
    "enemies_denied":    ("control", "Enemies made to skip a turn", "enemies that lost >= 1 turn to this PC's conditions"),
    "kills":             ("offense", "Kills per combat", "enemies this PC dropped"),
    "conditions_landed": ("control", "Conditions inflicted", "harmful conditions applied to enemies"),
    # offense
    "hit_rate":          ("offense", "Hit rate", "attack rolls that hit"),
    "crit_rate":         ("offense", "Crit rate", "attack rolls that crit"),
    "dmg_per_attack":    ("offense", "Damage per attack roll", "enemy damage / attack rolls made"),
    "dmg_per_turn":      ("offense", "Damage per turn", "enemy damage / own turns"),
    "overkill":          ("offense", "Overkill damage", "damage rolled past a killed enemy's last HP (approx.)"),
    "resisted_frac":     ("offense", "Damage into resistance", "share of enemy damage dealt at a <1 multiplier"),
    "vuln_frac":         ("offense", "Damage into vulnerability", "share of enemy damage dealt at a >1 multiplier"),
    "saves_forced":      ("offense", "Saves forced", "saving throws enemies made against this PC"),
    "save_fail_rate":    ("offense", "Enemy save failure rate", "forced saves the enemy failed"),
    "aoe_targets":       ("offense", "Enemies hit per damaging action", "mean distinct enemies damaged per segment"),
    "first_kill_round":  ("offense", "Round of first kill", "round of this PC's first kill"),
    "dmg_share":         ("offense", "Share of party damage", "this PC's enemy damage / the party's"),
    # defense
    "dmg_taken":         ("defense", "Damage taken", "damage taken (HP + temp HP)"),
    "hp_end_frac":       ("defense", "HP left at the end", "HP at combat end / max HP (0 if dead)"),
    "downs":             ("defense", "Times dropped to 0", "times reduced to 0 HP"),
    "died":              ("defense", "Died", "1 if the PC died"),
    "times_targeted":    ("defense", "Times targeted", "enemy attack rolls aimed at this PC"),
    "enemy_miss_rate":   ("defense", "Enemy miss rate", "enemy attacks against this PC that missed"),
    "temp_absorbed":     ("defense", "Temp HP absorbed", "damage soaked by temp HP"),
    # control / support
    "turns_denied":      ("control", "Enemy turns denied", "enemy turns lost to this PC's conditions"),
    "cond_success_rate": ("control", "Condition success rate", "condition-imposing saves that landed the condition"),
    "overheal_frac":     ("support", "Heals that hit max HP", "heals that restored nothing or topped the target off (some healing wasted)"),
    "heal_from_zero":    ("support", "Allies picked up from 0 HP", "heals on an ally at 0 HP"),
    "buff_turns":        ("support", "Ally turns under a buff", "party turns (self included) taken under this PC's buffs"),
    "adv_granted":       ("support", "Advantage granted", "ally attacks at advantage on an enemy this PC conditioned"),
    # action economy
    "wasted_turn_frac":  ("economy", "Wasted turns", "able turns with no action or bonus action (or only Dodge)"),
    "ba_rate":           ("economy", "Bonus actions per turn", "bonus actions / own turns"),
    "reactions_per_round": ("economy", "Reactions per round", "reactions / combat rounds"),
    "slots_spent":       ("economy", "Spell slots spent", "leveled casts"),
    "slot_levels_spent": ("economy", "Slot levels spent", "sum of slot levels of leveled casts"),
    "feet_per_turn":     ("economy", "Feet moved per turn", "feet moved / own turns"),
}

# Stats on [0, 1]: rates, fractions and shares, plus the 0/1 "died".
RATES = {m for m in METRICS if m.endswith(("_rate", "_frac", "_share")) or m == "died"}


def bins_for(values: pd.Series, metric: str) -> tuple[np.ndarray, bool]:
    """Shared bin edges for one stat, and whether the last bin folds a tail.

    Rates get 20 bins on [0, 1]. Integer-valued stats whose 99th percentile is at most 30 get
    one bin per integer, centred on it. Anything else gets 30 bins from 0 to the 99th
    percentile. Values past the last edge belong in the last bin (folded, drawn as "≥").
    """
    if metric in RATES:
        return np.linspace(0, 1, 21), False
    v = values.dropna()
    hi = float(np.nanpercentile(v, 99)) if len(v) else 1.0
    integer = np.allclose(v, np.round(v))
    if integer and hi <= 30:
        top = max(1, int(math.ceil(hi)))
        return np.arange(-0.5, top + 1.5), bool(len(v)) and v.max() > top
    edges = np.linspace(0, hi if hi > 0 else 1, 31)
    return edges, bool(len(v)) and v.max() > edges[-1]
