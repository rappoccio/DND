#!/usr/bin/env python3
"""6b.5's measured spell values (analysis/spell_values.py, plans/NPC_6B5_HANDOFF.md N2–N8).

Hand-built records with known answers:

  · φ is rebuilt from damage (hp_after) and healing, capped at max HP (test_phi_rebuild)
  · summons are left out of both sides' shares                        (test_phi_skips_summons)
  · the k-round horizon is the same initiative slot k rounds on, else the next round's
    first turn, else the fight's end                                 (test_horizon_ends)
  · IPW undoes confounded offer rates where the naive split does not (test_ipw_recovers_effect)
  · the default, when it is itself the spell, is no contrast         (test_default_is_not_a_contrast)
  · bootstrap CI covers the truth and resamples encounters            (test_bootstrap_ci)
  · bonuses: shrinkage, the keep-1.1 rules and the clip              (test_bonus_rules)
  · the new policy's probabilities and the off-policy check          (test_policy_probs, test_off_policy)
  · the whole pipeline on a tiny batch                               (test_run_end_to_end)

Pure Python and pandas; no engine import.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "analysis"))

import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

import spell_values as sv  # noqa: E402


def frames(creatures, turns, damage=(), heals=(), decisions=None, encounters=None):
    cr = pd.DataFrame(creatures, columns=["encounter_id", "agent", "side", "spawned", "summon",
                                          "level", "max_hp"])
    tu = pd.DataFrame(turns, columns=["encounter_id", "turn", "round", "actor"])
    dm = pd.DataFrame(list(damage), columns=["encounter_id", "turn", "segment", "roll",
                                             "target", "hp_after"])
    ef = pd.DataFrame([(e, t, s, "healing", tg, a) for e, t, s, tg, a in heals],
                      columns=["encounter_id", "turn", "segment", "kind", "target", "amount"])
    de = decisions if decisions is not None else pd.DataFrame(
        columns=["encounter_id", "turn", "actor", "band_options", "band_probs", "band_pick",
                 "band_default"])
    en = encounters if encounters is not None else pd.DataFrame(
        {"encounter_id": sorted(set(cr.encounter_id)), "winner": "pc",
         "hp_frac_pc": np.nan, "hp_frac_npc": np.nan})
    return sv.Frames(encounters=en, creatures=cr, turns=tu, damage=dm, effects=ef,
                     decisions=de)


def two_v_one(e="E"):
    # PCs 0 (20 HP), 1 (20 HP); NPC 2 (40 HP). Three rounds of turns 0,1,2.
    cr = [(e, 0, "pc", False, None, 5, 20), (e, 1, "pc", False, None, 5, 20),
          (e, 2, "npc", False, None, None, 40)]
    tu = [(e, r * 3 + i, r, a) for r in range(3) for i, a in enumerate((0, 1, 2))]
    return cr, tu


def test_phi_rebuild():
    cr, tu = two_v_one()
    dmg = [("E", 0, 1, 1, 2, 20),    # PC 0 hits the NPC to 20/40
           ("E", 2, 5, 5, 0, 5)]     # the NPC hits PC 0 to 5/20
    heals = [("E", 4, 9, 0, 30)]     # PC 1 heals PC 0 by 30: capped at 20
    phi = sv.phi_by_turn(frames(cr, tu, dmg, heals))["E"]
    assert len(phi) == 10
    assert np.isclose(phi[0], 0.0)
    assert np.isclose(phi[1], 1.0 - 0.5)               # after turn 0
    assert np.isclose(phi[3], 25 / 40 - 0.5)           # after turn 2
    assert np.isclose(phi[5], 1.0 - 0.5)               # after the capped heal
    assert np.isclose(phi[-1], 0.5)
    # a creature at 0 heals up from 0, not from a negative hp_after
    dmg2 = [("E", 0, 1, 1, 0, -3)]
    phi2 = sv.phi_by_turn(frames(cr, tu, dmg2, [("E", 1, 2, 0, 4)]))["E"]
    assert np.isclose(phi2[1], 20 / 40 - 1.0)
    assert np.isclose(phi2[2], 24 / 40 - 1.0)
    print("✅ test_phi_rebuild")


def test_phi_skips_summons():
    cr, tu = two_v_one()
    cr = cr + [("E", 3, "pc", True, "Summon Fey", None, 30)]
    dmg = [("E", 0, 1, 1, 3, 0)]                       # the summon dropped: no change
    phi = sv.phi_by_turn(frames(cr, tu, dmg))["E"]
    assert np.allclose(phi, 0.0)
    print("✅ test_phi_skips_summons")


def test_horizon_ends():
    cr, tu = two_v_one()
    h2 = sv.horizon_ends(pd.DataFrame(tu, columns=["encounter_id", "turn", "round", "actor"]), 2)
    assert h2[("E", 0)] == 6 and h2[("E", 1)] == 7 and h2[("E", 2)] == 8
    assert h2[("E", 3)] == 9 and h2[("E", 5)] == 9     # past the last round: the end
    # PC 0 died in round 1: round 2 has only (1, 2). From turn 0 (slot 0), round 2's turns
    # sit at slots 0 and 1, so the first at slot ≥ 0 is its first.
    tu2 = [("E", 0, 0, 0), ("E", 1, 0, 1), ("E", 2, 0, 2), ("E", 3, 1, 0), ("E", 4, 1, 1),
           ("E", 5, 1, 2), ("E", 6, 2, 1), ("E", 7, 2, 2), ("E", 8, 3, 1)]
    t2 = pd.DataFrame(tu2, columns=["encounter_id", "turn", "round", "actor"])
    h = sv.horizon_ends(t2, 2)
    assert h[("E", 2)] == 8                            # slot 2 not reached in round 2 → round 3
    assert h[("E", 0)] == 6
    print("✅ test_horizon_ends")


def synthetic_draws(effect=0.1):
    """Context A: the spell offered at p = 0.9 and both arms 1.0 higher; context B: p = 0.1.
    The spell adds ``effect``. 10 draws each, counts matching p exactly."""
    rows = []
    n = 0
    for p, base, n_s in ((0.9, 1.0, 9), (0.1, 0.0, 1)):
        for k in range(10):
            pick_s = k < n_s
            rows.append({"encounter_id": f"e{n}", "turn": 0, "actor": 0,
                         "band_options": ["Attack", "AoE: Foo"], "band_probs": [1 - p, p],
                         "band_pick": 1 if pick_s else 0, "band_default": 0,
                         "r2": base + (effect if pick_s else 0.0), "pc_level": 5})
            n += 1
    return pd.DataFrame(rows)


def test_ipw_recovers_effect():
    d = synthetic_draws(0.1)
    est = sv.estimate(d, "r2", boot=0)
    r = est.set_index("spell").loc["Foo"]
    assert r.offers == 20 and r.picks == 10
    assert np.isclose(r.delta, 0.1), r.delta
    naive = d[d.band_pick == 1].r2.mean() - d[d.band_pick == 0].r2.mean()
    assert naive > 0.5
    print("✅ test_ipw_recovers_effect")


def test_default_is_not_a_contrast():
    d = pd.DataFrame([{"encounter_id": "a", "turn": 0, "actor": 0,
                       "band_options": ["AoE: Fireball", "AoE: Wall of Fire"],
                       "band_probs": [0.25, 0.75], "band_pick": 0, "band_default": 0, "r2": 0.0},
                      {"encounter_id": "b", "turn": 0, "actor": 0,
                       "band_options": ["Kite", "AoE: Fireball", "Heal: Cure Wounds"],
                       "band_probs": [0.1, 0.45, 0.45], "band_pick": 2, "band_default": 0,
                       "r2": 0.0}])
    c = sv.contrast_rows(d)
    assert sorted(zip(c.draw, c.spell)) == [(0, "Wall of Fire"), (1, "Cure Wounds"),
                                            (1, "Fireball")]
    # picking Cure Wounds is in neither arm for Fireball
    fb = c[(c.draw == 1) & (c.spell == "Fireball")].iloc[0]
    assert fb.arm == -1
    print("✅ test_default_is_not_a_contrast")


def test_bootstrap_ci():
    rng = np.random.default_rng(0)
    rows = []
    for e in range(400):
        for k in range(3):                 # 3 correlated draws per encounter
            p = 0.75
            pick = rng.random() < p
            shift = (e % 7) * 0.05
            rows.append({"encounter_id": f"e{e}", "turn": k, "actor": 0,
                         "band_options": ["Attack", "Control: Bar"], "band_probs": [1 - p, p],
                         "band_pick": int(pick), "band_default": 0,
                         "r2": shift + (0.05 if pick else 0.0) + rng.normal(0, 0.05)})
    d = pd.DataFrame(rows)
    r = sv.estimate(d, "r2", boot=300, seed=3).iloc[0]
    assert r.lo < 0.05 < r.hi, (r.lo, r.hi)
    assert r.lo > 0, r.lo
    print("✅ test_bootstrap_ci")


def test_bonus_rules():
    prim = pd.DataFrame({
        "spell": ["A", "B", "C", "D", "E", "F", "G"],
        "offers": [1000, 1000, 1000, 1000, 1000, 50, 1000],
        "picks": [700] * 7,
        "delta": [0.10, -0.05, 0.02, 0.04, 0.01, 0.5, 0.30],
        "se": [0.01, 0.01, 0.01, 0.01, 0.02, 0.1, 0.01],
        "lo": [0.08, -0.07, 0.001, 0.02, -0.03, 0.3, 0.28],
        "hi": [0.12, -0.03, 0.04, 0.06, 0.05, 0.7, 0.32]})
    chk = prim[["spell", "delta"]].copy()
    chk.loc[chk.spell == "D", "delta"] = -0.01                     # 3-round disagrees
    t = sv.bonuses(prim, chk).set_index("spell")
    assert t.loc["F", "kept_because"] == "few offers" and t.loc["F", "bonus"] == 1.1
    assert t.loc["E", "kept_because"] == "CI covers 0" and t.loc["E", "bonus"] == 1.1
    assert t.loc["D", "kept_because"] == "3-round disagrees" and t.loc["D", "bonus"] == 1.1
    assert t.loc["A", "bonus"] > 1.1 > t.loc["B", "bonus"]
    assert t.loc["G", "bonus"] == 2.5                              # clipped
    assert 0.0 <= t.bonus.min()
    sh = t.shrunk[t.offers >= 200]
    assert (np.abs(sh) <= np.abs(t.delta[t.offers >= 200]) + 1e-12).all()   # shrunk toward 0
    assert np.isclose(t.attrs["sigma"], sh.quantile(0.75) - sh.quantile(0.25))
    print("✅ test_bonus_rules")


def test_policy_probs():
    p = sv.policy_probs(["Attack", "AoE: Foo"], [0.24974, 0.75026], 0, {})
    assert np.allclose(p, [0.24974, 0.75026], atol=1e-4)           # unchanged table = recorded
    p = sv.policy_probs(["Attack", "AoE: Foo"], [0.24974, 0.75026], 0, {"Foo": 2.5})
    assert np.isclose(p[1], 1 / (1 + np.exp(-2.5)), atol=1e-4)
    p = sv.policy_probs(["Attack", "AoE: Foo"], [0.1, 0.9], 0, {})
    assert np.allclose(p, [0.1, 0.9])                              # any recorded mix kept
    p = sv.policy_probs(["AoE: X", "AoE: Y"], [0.5, 0.5], 0, {"Y": 0.0})   # default is band
    assert np.isclose(p[0], np.exp(1.1) / (np.exp(1.1) + 1.0))
    print("✅ test_policy_probs")


def test_off_policy():
    d = synthetic_draws(0.1)
    same = sv.off_policy(d, {}, boot=50)
    assert np.isclose(same["diff"], 0.0, atol=1e-6)
    # always picking Foo is worth exactly V_s from the IPW: check the limit
    big = sv.off_policy(d, {"Foo": 50.0}, boot=0)
    assert np.isclose(big["v_new"], 0.6), big
    print("✅ test_off_policy")


def test_run_end_to_end():
    # 60 encounters; PC 0's draw on turn 0 (Attack vs Foo). Foo, when picked, hits the NPC for
    # 8 on turn 0; the default for 4. Nothing else happens.
    cr, tu, dmg, dec = [], [], [], []
    rng = np.random.default_rng(5)
    for i in range(60):
        e = f"E{i}"
        c_, t_ = two_v_one(e)
        cr += c_
        tu += t_
        pick = int(rng.random() < 0.75)
        dmg.append((e, 0, 1, 1, 2, 40 - (8 if pick else 4)))
        dec.append({"encounter_id": e, "turn": 0, "actor": 0,
                    "band_options": ["Attack", "AoE: Foo"], "band_probs": [0.25, 0.75],
                    "band_pick": pick, "band_default": 0})
    f = frames(cr, tu, dmg, decisions=pd.DataFrame(dec))
    d, t, table, opc = sv.run(f, boot=50)
    r = t.set_index("spell").loc["Foo"]
    assert np.isclose(r.delta, 4 / 40) and np.isclose(r.delta_check, 4 / 40)
    assert (d.r2 == d.r3).all()
    md = sv.render(f, d, t, table, opc, name="tiny")
    assert "| Foo |" in md and "N8" in md
    print("✅ test_run_end_to_end")


if __name__ == "__main__":
    test_phi_rebuild()
    test_phi_skips_summons()
    test_horizon_ends()
    test_ipw_recovers_effect()
    test_default_is_not_a_contrast()
    test_bootstrap_ci()
    test_bonus_rules()
    test_policy_probs()
    test_off_policy()
    test_run_end_to_end()
    print("all spell_values tests passed")
