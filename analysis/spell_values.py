#!/usr/bin/env python3
"""6b.5: measured band-spell values and the per-spell bonuses they set
(NPC_LEARNING_PLAN.md 6b.5, plans/NPC_6B5_HANDOFF.md N1–N10).

A generated PC's band draw (``arena.band_draw``) picks between its default choice and each
castable band spell, at recorded probabilities (``decisions.band_*``). For each band spell *s*
this measures the value of picking *s* minus the value of picking the default, on the draws
where both were offered (N2):

  reward    the change in φ = PC side's HP share − NPC side's, from the start of the decision's
            turn to the same initiative slot k rounds later (or the fight's end, if that comes
            first). k = 2 is the reward that sets bonuses; k = 3 is the check; the fight
            result (+1 PC win, −1 NPC win, 0 otherwise) is reported and never used (N3).
            φ counts the starting roster only: summons are left out of both sides' shares, so a
            summon spell is credited only through the HP it takes and saves.
  estimate  self-normalised inverse-propensity weighting with the recorded ``band_probs``,
            each arm on its own; 95% CI from a bootstrap that resamples encounters (N2).
  bonus     δ̂ shrunk toward 0 (normal–normal empirical Bayes), then
            bonus = clip(1.1 + δ̃/σ, 0, 2.5), σ = the inter-quartile range of δ̃ over spells
            with ≥ 200 offers. A spell keeps 1.1 if it has < 200 offers, its 2-round CI covers
            0, or its 2- and 3-round estimates disagree in sign (N6).
  check     IPW estimate of the new draw policy's mean 2-round reward against the recorded
            one's (N8).

    python3 analysis/spell_values.py bc_l4macro_6k_4de
    python3 analysis/spell_values.py BATCH --boot 400 --seed 1
    python3 analysis/spell_values.py BATCH1 BATCH2 ...        # read as one; output in BATCH1

Writes ``experiments/<batch>/analysis/spell_values.md`` (the report) and ``spell_bonus.json``
(the ``pc_band_draw.spell_bonus`` snippet, N7; the config edit itself is made by hand). Like
every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from dataclasses import dataclass

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import records  # noqa: E402

BASE_BONUS = 1.1
BONUS_RANGE = (0.0, 2.5)
MIN_OFFERS = 200          # N6: fewer offers keeps the default bonus
MIN_BIN = 100             # N4: smaller context bins merge into the row total
BANDS = ((1, 4), (5, 8), (9, 12), (13, 16), (17, 20))
HORIZONS = (2, 3)         # N3: 2 sets bonuses, 3 is the check
PRIMARY = "r2"


# ── Inputs ──────────────────────────────────────────────────────────────────────────────────

@dataclass
class Frames:
    """The tables 6b.5 reads, as pandas frames (a batch's, or hand-built in a test)."""
    encounters: pd.DataFrame   # encounter_id, winner, hp_frac_pc, hp_frac_npc
    creatures: pd.DataFrame    # encounter_id, agent, side, spawned, summon, level, max_hp
    turns: pd.DataFrame        # encounter_id, turn, round, actor
    damage: pd.DataFrame       # encounter_id, turn, segment, roll, target, hp_after
    effects: pd.DataFrame      # encounter_id, turn, segment, kind, target, amount
    decisions: pd.DataFrame    # encounter_id, turn, actor, band_options/probs/pick/default
    segments: pd.DataFrame | None = None   # encounter_id, turn, actor, spell, slot_level, targets


def load(batches) -> Frames:
    """One batch, or several read as one (encounter ids carry their batch name)."""
    batches = [batches] if isinstance(batches, str) else list(batches)

    def t(_, name, cols):
        return pd.concat([records.table(b, name, cols) for b in batches], ignore_index=True)
    dec = t(None, "decisions", ["encounter_id", "turn", "actor", "band_options", "band_probs",
                                 "band_pick", "band_default"])
    dec = dec[dec.band_options.notna()].reset_index(drop=True)
    ef = t(None, "effects", ["encounter_id", "turn", "segment", "kind", "target", "amount"])
    return Frames(
        encounters=t(None, "encounters", ["encounter_id", "winner", "hp_frac_pc",
                                           "hp_frac_npc", "split"]),
        creatures=t(None, "creatures", ["encounter_id", "agent", "side", "spawned", "summon",
                                         "level", "max_hp"]),
        turns=t(None, "turns", ["encounter_id", "turn", "round", "actor"]),
        damage=t(None, "damage", ["encounter_id", "turn", "segment", "roll", "target",
                                   "hp_after"]),
        effects=ef[ef.kind == "healing"].reset_index(drop=True),
        decisions=dec,
        segments=t(None, "segments", ["encounter_id", "turn", "actor", "spell", "slot_level",
                                       "targets"]))


# ── φ over time (N3) ────────────────────────────────────────────────────────────────────────

def phi_by_turn(f: Frames) -> dict[str, np.ndarray]:
    """encounter_id -> φ at the start of each turn index, plus one final entry for the fight's
    end (φ[t] is the state before turn t's events; φ[-1] after the last)."""
    cr = f.creatures
    real = cr[(~cr.spawned.fillna(False).astype(bool)) & (cr.summon.fillna("") == "")
              & cr.side.isin(["pc", "npc"])]
    roster = {e: g for e, g in real.groupby("encounter_id")}
    nturns = f.turns.groupby("encounter_id").turn.max()
    dmg = f.damage.assign(_k=0, _v=f.damage.hp_after.astype(float))[
        ["encounter_id", "turn", "segment", "_k", "target", "_v"]]
    heal = f.effects
    heal = heal[heal.kind == "healing"] if "kind" in heal else heal
    heal = heal.assign(_k=1, _v=heal.amount.astype(float))[
        ["encounter_id", "turn", "segment", "_k", "target", "_v"]]
    ev = pd.concat([dmg, heal], ignore_index=True)
    ev = ev.sort_values(["encounter_id", "turn", "segment", "_k"], kind="stable")
    by_enc = {e: g for e, g in ev.groupby("encounter_id", sort=False)}
    out = {}
    for e, g in roster.items():
        if e not in nturns.index:
            continue
        T = int(nturns[e]) + 1
        agents = g.agent.to_numpy()
        slot = {int(a): i for i, a in enumerate(agents)}
        mx = np.maximum(1, g.max_hp.to_numpy().astype(float))
        hp = mx.copy()
        pc = (g.side == "pc").to_numpy()
        tot_pc, tot_npc = mx[pc].sum(), mx[~pc].sum()

        def phi():
            h = np.maximum(hp, 0.0)
            a = h[pc].sum() / tot_pc if tot_pc else 0.0
            b = h[~pc].sum() / tot_npc if tot_npc else 0.0
            return a - b

        res = np.empty(T + 1)
        cur = 0
        res[0] = phi()
        evs = by_enc.get(e)
        if evs is not None:
            for turn, k, tgt, v in zip(evs.turn.to_numpy(), evs._k.to_numpy(),
                                       evs.target.to_numpy(), evs._v.to_numpy()):
                turn = int(turn)
                while cur < turn and cur < T:
                    cur += 1
                    res[cur] = phi()
                i = slot.get(int(tgt))
                if i is None:
                    continue
                hp[i] = v if k == 0 else min(mx[i], max(hp[i], 0.0) + v)
        while cur < T:
            cur += 1
            res[cur] = phi()
        out[e] = res
    return out


def horizon_ends(turns: pd.DataFrame, k: int) -> dict[tuple[str, int], int]:
    """(encounter_id, turn) -> the turn index k rounds on: the first later turn in round r+k at
    or after this turn's place in its round, else the first of round r+k+1, else the end
    (= number of turns)."""
    out = {}
    for e, g in turns.sort_values(["encounter_id", "turn"]).groupby("encounter_id", sort=False):
        t = g.turn.to_numpy().astype(int)
        r = g["round"].to_numpy().astype(int)
        first = {}
        for ti, ri in zip(t, r):
            first.setdefault(ri, ti)
        pos = t - np.array([first[ri] for ri in r])
        n = int(t.max()) + 1
        for i in range(len(t)):
            end = n
            for j in range(i + 1, len(t)):
                if (r[j] == r[i] + k and pos[j] >= pos[i]) or r[j] > r[i] + k:
                    end = int(t[j])
                    break
            out[(e, int(t[i]))] = end
    return out


def draws_table(f: Frames) -> pd.DataFrame:
    """One row per band draw with its rewards (r2, r3, result) and the PC's level."""
    phi = phi_by_turn(f)
    ends = {k: horizon_ends(f.turns, k) for k in HORIZONS}
    win = dict(zip(f.encounters.encounter_id, f.encounters.winner))
    lvl = {(e, int(a)): (int(v) if pd.notna(v) else 0)
           for e, a, v in zip(f.creatures.encounter_id, f.creatures.agent, f.creatures.level)}
    d = f.decisions.copy()
    for k in HORIZONS:
        col = []
        for e, t in zip(d.encounter_id, d.turn):
            p = phi.get(e)
            if p is None:
                col.append(np.nan)
                continue
            t = int(t)
            end = min(ends[k].get((e, t), len(p) - 1), len(p) - 1)
            col.append(p[end] - p[min(t, len(p) - 1)])
        d[f"r{k}"] = col
    d["result"] = [1.0 if win.get(e) == "pc" else -1.0 if win.get(e) == "npc" else 0.0
                   for e in d.encounter_id]
    d["pc_level"] = [lvl.get((e, int(a)), 0) for e, a in zip(d.encounter_id, d.actor)]
    return d[d[PRIMARY].notna()].reset_index(drop=True)


# ── IPW contrasts (N2) ──────────────────────────────────────────────────────────────────────

def spell_of(label: str) -> str | None:
    return label.split(": ", 1)[1] if ": " in label else None


def contrast_rows(d: pd.DataFrame) -> pd.DataFrame:
    """Long form: one row per (draw, band spell offered as a non-default option), with the
    spell's and the default's probability and which of the two (if either) was picked."""
    rows = []
    for i, (opts, probs, pick, dflt) in enumerate(zip(d.band_options, d.band_probs,
                                                      d.band_pick, d.band_default)):
        opts, probs, pick, dflt = list(opts), list(probs), int(pick), int(dflt)
        dspell = spell_of(opts[dflt])
        p_def = float(probs[dflt])
        by_spell: dict[str, float] = {}
        for j, o in enumerate(opts):
            s = spell_of(o)
            if j == dflt or s is None or s == dspell:
                continue
            by_spell[s] = by_spell.get(s, 0.0) + float(probs[j])
        picked = spell_of(opts[pick]) if pick != dflt else None
        for s, p in by_spell.items():
            arm = 1 if picked == s else 0 if pick == dflt else -1
            rows.append((i, s, p, p_def, arm))
    c = pd.DataFrame(rows, columns=["draw", "spell", "p_s", "p_def", "arm"])
    return c


def _arm_sums(c: pd.DataFrame, r: np.ndarray):
    """Per row: (num_s, den_s, num_d, den_d) contributions."""
    rr = r[c.draw.to_numpy()]
    s = (c.arm == 1).to_numpy()
    dd = (c.arm == 0).to_numpy()
    ws = np.where(s, 1.0 / c.p_s.to_numpy(), 0.0)
    wd = np.where(dd, 1.0 / c.p_def.to_numpy(), 0.0)
    return ws * rr, ws, wd * rr, wd


def estimate(d: pd.DataFrame, reward: str, *, boot: int = 400, seed: int = 1,
             c: pd.DataFrame | None = None) -> pd.DataFrame:
    """Per spell: offers, picks, V_s, V_def, δ̂ = V_s − V_def, bootstrap se and 95% CI."""
    c = contrast_rows(d) if c is None else c
    if c.empty:
        return pd.DataFrame(columns=["spell", "offers", "picks", "v_s", "v_def", "delta",
                                     "se", "lo", "hi"])
    r = d[reward].to_numpy().astype(float)
    enc_codes, encs = pd.factorize(d.encounter_id)
    E = len(encs)
    rng = np.random.default_rng(seed)
    W = np.stack([np.bincount(rng.integers(0, E, E), minlength=E) for _ in range(boot)]) \
        if boot else np.zeros((0, E))
    ns, ds_, nd, dd = _arm_sums(c, r)
    c = c.assign(e=enc_codes[c.draw.to_numpy()], ns=ns, ds=ds_, nd=nd, dd=dd)
    out = []
    for s, g in c.groupby("spell", sort=False):
        agg = g.groupby("e")[["ns", "ds", "nd", "dd"]].sum()
        idx = agg.index.to_numpy()
        a = agg.to_numpy()
        tot = a.sum(0)
        if tot[1] <= 0 or tot[3] <= 0:
            out.append((s, len(g), int((g.arm == 1).sum()), np.nan, np.nan, np.nan,
                        np.nan, np.nan, np.nan))
            continue
        v_s, v_d = tot[0] / tot[1], tot[2] / tot[3]
        delta = v_s - v_d
        if boot:
            b = W[:, idx] @ a
            with np.errstate(invalid="ignore", divide="ignore"):
                bd = b[:, 0] / b[:, 1] - b[:, 2] / b[:, 3]
            bd = bd[np.isfinite(bd)]
            se = float(bd.std(ddof=1)) if len(bd) > 1 else np.nan
            lo, hi = (np.percentile(bd, [2.5, 97.5]) if len(bd) > 1 else (np.nan, np.nan))
        else:
            se, lo, hi = np.nan, np.nan, np.nan
        out.append((s, len(g), int((g.arm == 1).sum()), v_s, v_d, delta, se, lo, hi))
    res = pd.DataFrame(out, columns=["spell", "offers", "picks", "v_s", "v_def", "delta",
                                     "se", "lo", "hi"])
    return res.sort_values("offers", ascending=False).reset_index(drop=True)


# ── Bonuses (N6) ────────────────────────────────────────────────────────────────────────────

def bonuses(primary: pd.DataFrame, check: pd.DataFrame) -> pd.DataFrame:
    """Shrink δ̂ (primary reward) toward 0 and map it to a bonus; see the module doc."""
    t = primary.merge(check[["spell", "delta"]].rename(columns={"delta": "delta_check"}),
                      on="spell", how="left")
    big = t[(t.offers >= MIN_OFFERS) & t.delta.notna() & t.se.notna()]
    tau2 = max(0.0, float(big.delta.var(ddof=1)) - float((big.se ** 2).mean())) \
        if len(big) > 1 else 0.0
    t["shrunk"] = [dl * tau2 / (tau2 + se ** 2) if (pd.notna(dl) and pd.notna(se)
                                                    and tau2 + se ** 2 > 0) else 0.0
                   for dl, se in zip(t.delta, t.se)]
    sh = t.loc[big.index, "shrunk"]
    sigma = float(sh.quantile(0.75) - sh.quantile(0.25)) if len(sh) > 1 else 0.0
    why, bonus = [], []
    for r in t.itertuples():
        if r.offers < MIN_OFFERS:
            w = "few offers"
        elif pd.isna(r.delta) or pd.isna(r.lo):
            w = "no estimate"
        elif r.lo <= 0 <= r.hi:
            w = "CI covers 0"
        elif pd.isna(r.delta_check) or np.sign(r.delta_check) != np.sign(r.delta):
            w = "3-round disagrees"
        elif sigma <= 0:
            w = "no spread"
        else:
            w = ""
        why.append(w)
        b = BASE_BONUS if w else float(np.clip(BASE_BONUS + r.shrunk / sigma, *BONUS_RANGE))
        bonus.append(round(b, 2))
    t["bonus"] = bonus
    t["kept_because"] = why
    t.attrs.update(tau2=tau2, sigma=sigma)
    return t


def policy_probs(opts, probs, dflt: int, table: dict[str, float]) -> np.ndarray:
    """The draw's probabilities under ``table`` (spell -> bonus; others BASE_BONUS): the
    recorded ones with each band option's logit moved by (its new bonus − BASE_BONUS), at
    temperature 1. The default moves only if it was itself scored as a band option, which
    the recording shows as all probabilities equal."""
    probs = np.asarray(probs, float)
    default_is_band = np.allclose(probs, probs[0])
    shift = np.zeros(len(opts))
    for j, o in enumerate(opts):
        s = spell_of(o)
        if s and (j != dflt or default_is_band):
            shift[j] = table.get(s, BASE_BONUS) - BASE_BONUS
    x = probs * np.exp(shift)
    return x / x.sum()


def off_policy(d: pd.DataFrame, table: dict[str, float], reward: str = PRIMARY, *,
               boot: int = 400, seed: int = 2) -> dict:
    """N8: self-normalised IPW of the new policy's mean reward per draw vs the recorded one."""
    r = d[reward].to_numpy().astype(float)
    w = np.array([policy_probs(o, p, int(df), table)[int(pk)] / float(p[int(pk)])
                  for o, p, pk, df in zip(d.band_options, d.band_probs, d.band_pick,
                                          d.band_default)])
    enc_codes, encs = pd.factorize(d.encounter_id)
    E = len(encs)
    agg = np.stack([np.bincount(enc_codes, weights=w * r, minlength=E),
                    np.bincount(enc_codes, weights=w, minlength=E),
                    np.bincount(enc_codes, weights=r, minlength=E),
                    np.bincount(enc_codes, minlength=E).astype(float)], 1)
    tot = agg.sum(0)
    v_new, v_old = tot[0] / tot[1], tot[2] / tot[3]
    rng = np.random.default_rng(seed)
    diffs = []
    for _ in range(boot):
        b = np.bincount(rng.integers(0, E, E), minlength=E) @ agg
        diffs.append(b[0] / b[1] - b[2] / b[3])
    lo, hi = np.percentile(diffs, [2.5, 97.5]) if boot else (np.nan, np.nan)
    return {"v_old": v_old, "v_new": v_new, "diff": v_new - v_old, "lo": lo, "hi": hi,
            "ess": float(w.sum() ** 2 / (w ** 2).sum())}


# ── Context bins (N4) and cast details ──────────────────────────────────────────────────────

def band_of(level: int) -> str:
    for lo, hi in BANDS:
        if lo <= level <= hi:
            return f"{lo}–{hi}"
    return "?"


def by_level_band(d: pd.DataFrame, spells: list[str], reward: str, c: pd.DataFrame) -> dict:
    """spell -> [(band, offers, δ̂)] for bins with ≥ MIN_BIN offers (no bootstrap)."""
    out: dict[str, list] = {s: [] for s in spells}
    bands = d.pc_level.map(band_of)
    for b in sorted(set(bands)):
        keep = (bands == b).to_numpy()
        sub_c = c[keep[c.draw.to_numpy()]]
        if sub_c.empty:
            continue
        est = estimate(d, reward, boot=0, c=sub_c)
        for r in est.itertuples():
            if r.spell in out and r.offers >= MIN_BIN and pd.notna(r.delta):
                out[r.spell].append((b, r.offers, r.delta))
    return out


def cast_details(f: Frames, d: pd.DataFrame) -> dict:
    """spell -> (slot-level counts, mean targets) over the turns a draw picked it."""
    if f.segments is None:
        return {}
    picked = {}
    for e, t, a, o, pk in zip(d.encounter_id, d.turn, d.actor, d.band_options, d.band_pick):
        s = spell_of(list(o)[int(pk)])
        if s:
            picked[(e, int(t), int(a))] = s
    seg = f.segments[f.segments.spell.fillna("") != ""]
    out: dict[str, list] = {}
    seen = set()
    for e, t, a, sp, sl, tg in zip(seg.encounter_id, seg.turn, seg.actor, seg.spell,
                                   seg.slot_level, seg.targets):
        key = (e, int(t), int(a))
        if picked.get(key) != sp or key in seen:
            continue
        seen.add(key)
        out.setdefault(sp, []).append((int(sl) if pd.notna(sl) else 0,
                                       len(tg) if tg is not None else 0))
    res = {}
    for sp, v in out.items():
        slots = pd.Series([x[0] for x in v]).value_counts().sort_index()
        res[sp] = (", ".join(f"{k}:{n}" for k, n in slots.items()),
                   float(np.mean([x[1] for x in v])))
    return res


# ── Report ──────────────────────────────────────────────────────────────────────────────────

def hp_check(f: Frames, phi: dict) -> str:
    """The rebuilt final φ against the recorded end-of-fight HP shares (which count summons)."""
    en = f.encounters.dropna(subset=["hp_frac_pc", "hp_frac_npc"])
    err = [abs(phi[e][-1] - (pc - npc)) for e, pc, npc in
           zip(en.encounter_id, en.hp_frac_pc, en.hp_frac_npc) if e in phi]
    if not err:
        return "no encounters to check"
    err = np.array(err)
    return (f"rebuilt end φ vs recorded: median |err| {np.median(err):.4f}, "
            f"{(err < 0.01).mean():.1%} within 0.01 (summons count in the recorded share only)")


def run(f: Frames, *, boot: int = 400, seed: int = 1, name: str = "?"):
    d = draws_table(f)
    c = contrast_rows(d)
    ests = {k: estimate(d, k, boot=boot, seed=seed, c=c) for k in ("r2", "r3", "result")}
    t = bonuses(ests["r2"], ests["r3"])
    attrs = dict(t.attrs)
    t = t.merge(ests["result"][["spell", "delta", "lo", "hi"]].rename(
        columns={"delta": "d_res", "lo": "res_lo", "hi": "res_hi"}), on="spell", how="left")
    t.attrs.update(attrs)
    table = {r.spell: r.bonus for r in t.itertuples() if r.bonus != BASE_BONUS}
    opc = off_policy(d, table, boot=boot)
    return d, t, table, opc


def render(f: Frames, d, t, table, opc, *, name: str, top_bins: int = 40) -> str:
    phi = phi_by_turn(f)
    L = [f"# 6b.5 spell values: {name}", "",
         f"{len(f.encounters)} encounters, {len(d)} band draws, {t.offers.ge(MIN_OFFERS).sum()} "
         f"spells with ≥ {MIN_OFFERS} offers, {len(table)} bonuses changed from {BASE_BONUS}.",
         f"Shrinkage τ² = {t.attrs.get('tau2', 0):.3g}; σ (IQR of shrunk δ) = "
         f"{t.attrs.get('sigma', 0):.4f}.", "", hp_check(f, phi), "",
         "## N8: off-policy check (2-round reward per draw)", "",
         f"recorded {opc['v_old']:+.4f}, new {opc['v_new']:+.4f}, difference "
         f"{opc['diff']:+.4f} (95% CI {opc['lo']:+.4f} … {opc['hi']:+.4f}); "
         f"effective sample {opc['ess']:.0f} of {len(d)}.", "",
         "## Per spell", "",
         "δ is (value of picking the spell) − (value of the default), on draws offering both. "
         "r2 sets the bonus, r3 is the check, the fight result is reported only.", "",
         "| spell | offers | picks | δ r2 | 95% CI | δ r3 | δ result | shrunk | bonus | kept because |",
         "|---|---|---|---|---|---|---|---|---|---|"]
    for r in t.itertuples():
        def f4(x):
            return "—" if pd.isna(x) else f"{x:+.4f}"
        ci = "—" if pd.isna(r.lo) else f"{r.lo:+.4f} … {r.hi:+.4f}"
        L.append(f"| {r.spell} | {r.offers} | {r.picks} | {f4(r.delta)} | {ci} | "
                 f"{f4(r.delta_check)} | {f4(r.d_res)} | {f4(r.shrunk)} | {r.bonus:.2f} | "
                 f"{r.kept_because} |")
    big = list(t[t.offers >= MIN_OFFERS].spell)[:top_bins]
    c = contrast_rows(d)
    bins = by_level_band(d, big, PRIMARY, c)
    det = cast_details(f, d)
    L += ["", f"## N4: by PC level band (r2, bins with ≥ {MIN_BIN} offers; no CI)", "",
          "Slot levels and targets are over the casts a draw picked (counts by slot level, "
          "mean targets listed). The HP-gate bins are not split out: the engine offers Power "
          "Word Kill / Stun / Pain only where their gate holds, so every offer is inside it.",
          "", "| spell | by band: offers, δ | slots | mean targets |", "|---|---|---|---|"]
    for s in big:
        cells = "; ".join(f"{b} {n} {dl:+.3f}" for b, n, dl in bins.get(s, [])) or "—"
        sl, mt = det.get(s, ("—", float("nan")))
        L.append(f"| {s} | {cells} | {sl} | {'—' if np.isnan(mt) else f'{mt:.1f}'} |")
    return "\n".join(L) + "\n"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("batch", nargs="+", help="batch names under experiments/, or paths")
    ap.add_argument("--boot", type=int, default=400, help="bootstrap replicates")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--split", default=None, help="only encounters of this split")
    a = ap.parse_args(argv)
    f = load(a.batch)
    if a.split:
        keep = set(f.encounters.encounter_id[f.encounters.split == a.split])
        for name in ("encounters", "creatures", "turns", "damage", "effects", "decisions",
                     "segments"):
            df = getattr(f, name)
            setattr(f, name, df[df.encounter_id.isin(keep)].reset_index(drop=True))
    name = " + ".join(a.batch)
    d, t, table, opc = run(f, boot=a.boot, seed=a.seed, name=name)
    md = render(f, d, t, table, opc, name=name)
    out = records.out_dir(a.batch[0])
    with open(os.path.join(out, "spell_values.md"), "w") as fh:
        fh.write(md)
    with open(os.path.join(out, "spell_bonus.json"), "w") as fh:
        json.dump({"spell_bonus": dict(sorted(table.items()))}, fh, indent=2)
        fh.write("\n")
    print(md)
    print(f"wrote {out}/spell_values.md and spell_bonus.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
