#!/usr/bin/env python3
"""
Layer 1 forecast (WIN_PROB_PLAN.md W2b, decision L8).

(a) Hand-worked exact cases: plain d20 vs AC, advantage, adv+dis cancel, Bless, Luck, crit range
    19, resistance with the primary-type rounding, GWF, half on a save, Evasion, the automatic
    failure when Paralyzed, Indomitable Might, and a concentration save.
(b) Drift guard: for each case the real resolver (execute_action / execute_spell /
    check_concentration_on_damage) is rolled 20k times on a seeded engine, the scene restored
    between rolls, and the observed (outcome, damage) distribution must sit within total
    variation 0.02 of the forecast. A rider or rule the forecast reads wrongly shows up here.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

from collections import Counter

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, create_test_agent, add_agent_to_battle

EPS = 1e-9
N_DRIFT = 20000
TV_MAX = 0.02


# ── Scene helpers ────────────────────────────────────────────────────────────

def _scene(seed=7):
    bm = setup_battle_map()
    engine = rpg.CombatEngine(seed)
    a = add_agent_to_battle(engine, bm, create_test_agent("Attacker", 5, 5), hp=500)
    t = add_agent_to_battle(engine, bm, create_test_agent("Target", 6, 5), hp=500)
    bm.set_agent_faction(a, 1)
    bm.set_agent_faction(t, 2)
    return bm, engine, a, t


def _stats(engine, bm, idx, **kw):
    s = engine.get_agent_stats(bm, idx)
    for k, v in kw.items():
        setattr(s, k, v)
    engine.set_agent_stats(bm, idx, s)
    return s


def _conds(engine, bm, idx, **kw):
    c = engine.get_agent_conditions(bm, idx)
    for k, v in kw.items():
        setattr(c, k, v)
    engine.set_agent_conditions(bm, idx, c)


def _weapon(engine, bm, idx, num_dice=1, die_size=8, bonus_hit=0, bonus_damage=0,
            dtype=None, two_handed=False, heavy=False, extra=None):
    w = rpg.Weapon()
    w.name = "Testblade"
    w.type = rpg.WeaponType.Melee
    w.proficient = False
    pr = rpg.PhysicalDamageRoll()
    pr.type = dtype if dtype is not None else rpg.PhysicalDamage.Slashing
    pr.num_dice = num_dice
    pr.die_size = die_size
    w.physical_damage_types = [pr]
    w.bonus_hit = bonus_hit
    w.bonus_damage = bonus_damage
    w.two_handed = two_handed
    w.heavy = heavy
    engine.set_agent_weapons(bm, idx, [w] + (extra or [rpg.Weapon(), rpg.Weapon()]))


def _save_spell(engine, bm, caster, num_dice=4, die_size=6, ability=None, dc=13, name="Testburst"):
    sp = rpg.Spell()
    sp.name = name
    sp.level = 0
    sp.type = rpg.SpellType.Harm
    sp.attack_type = rpg.SpellAttack.Save
    sp.save_ability = ability if ability is not None else rpg.SaveAbility.Dexterity
    sp.geometry = rpg.SpellGeometry.Single
    sp.range = 60
    sp.fixed_save_dc = dc
    d = rpg.MagicDamageRoll()
    d.type = rpg.MagicDamage.Fire
    d.num_dice = num_dice
    d.die_size = die_size
    sp.magic_damage_rolls = [d]
    engine.set_agent_spells(bm, caster, [sp])
    _stats(engine, bm, caster, can_cast_spell=True)
    return sp


def _attack_spell(engine, bm, caster, num_dice=1, die_size=10, name="Testbolt"):
    sp = rpg.Spell()
    sp.name = name
    sp.level = 0
    sp.type = rpg.SpellType.Harm
    sp.attack_type = rpg.SpellAttack.AttackRoll
    sp.geometry = rpg.SpellGeometry.Single
    sp.range = 120
    d = rpg.MagicDamageRoll()
    d.type = rpg.MagicDamage.Fire
    d.num_dice = num_dice
    d.die_size = die_size
    sp.magic_damage_rolls = [d]
    engine.set_agent_spells(bm, caster, [sp])
    _stats(engine, bm, caster, can_cast_spell=True)
    return sp


def _uniform(lo, hi):
    p = [0.0] * (hi + 1)
    for v in range(lo, hi + 1):
        p[v] = 1.0 / (hi - lo + 1)
    return p


def _close(a, b, msg):
    n = max(len(a), len(b))
    a = list(a) + [0.0] * (n - len(a))
    b = list(b) + [0.0] * (n - len(b))
    for i in range(n):
        assert abs(a[i] - b[i]) < 1e-9, f"{msg}: P({i}) {a[i]} != {b[i]}"


# ── Drift guard ──────────────────────────────────────────────────────────────

def _tv(observed, expected):
    keys = set(observed) | set(expected)
    return 0.5 * sum(abs(observed.get(k, 0.0) - expected.get(k, 0.0)) for k in keys)


def _snapshot(engine, bm):
    n = len(bm.placed_agents)
    return [(engine.get_agent_stats(bm, i), engine.get_agent_conditions(bm, i)) for i in range(n)]


def _restore(engine, bm, snap):
    for i, (s, c) in enumerate(snap):
        engine.set_agent_stats(bm, i, s)
        engine.set_agent_conditions(bm, i, c)


def _expected_attack(f):
    exp = Counter()
    p_miss = 1.0 - f["p_hit"]
    for v, p in enumerate(f["miss_pmf"]):
        exp[("miss", v)] += p_miss * p
    for v, p in enumerate(f["hit_pmf"]):
        exp[("hit", v)] += (f["p_hit"] - f["p_crit"]) * p
    for v, p in enumerate(f["crit_pmf"]):
        exp[("crit", v)] += f["p_crit"] * p
    return {k: v for k, v in exp.items() if v > 0}


def _drift_weapon(engine, bm, a, t, f, label):
    snap = _snapshot(engine, bm)
    obs = Counter()
    for _ in range(N_DRIFT):
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        kind = "crit" if (r.hit and r.critical) else ("hit" if r.hit else "miss")
        obs[(kind, r.total_damage)] += 1
        _restore(engine, bm, snap)
    tv = _tv({k: v / N_DRIFT for k, v in obs.items()}, _expected_attack(f))
    assert tv < TV_MAX, f"{label}: drift TV {tv:.4f} >= {TV_MAX}"
    return tv


def _cast(engine, bm, caster, target):
    act = rpg.SpellAction()
    act.caster_idx = caster
    act.spell_idx = 0
    act.target_indices = [target]
    res = engine.execute_spell(bm, act)
    for tr in res.target_results:
        if tr.target_idx == target:
            return tr
    raise AssertionError("the target was not resolved")


def _drift_save(engine, bm, c, t, f, label):
    snap = _snapshot(engine, bm)
    obs = Counter()
    for _ in range(N_DRIFT):
        tr = _cast(engine, bm, c, t)
        obs[("saved" if tr.saved else "failed", tr.total_damage)] += 1
        _restore(engine, bm, snap)
    exp = Counter()
    for v, p in enumerate(f["fail_pmf"]):
        exp[("failed", v)] += f["p_fail"] * p
    for v, p in enumerate(f["success_pmf"]):
        exp[("saved", v)] += (1.0 - f["p_fail"]) * p
    tv = _tv({k: v / N_DRIFT for k, v in obs.items()}, {k: v for k, v in exp.items() if v > 0})
    assert tv < TV_MAX, f"{label}: drift TV {tv:.4f} >= {TV_MAX}"
    return tv


def _drift_spell_attack(engine, bm, c, t, f, label):
    snap = _snapshot(engine, bm)
    obs = Counter()
    for _ in range(N_DRIFT):
        tr = _cast(engine, bm, c, t)
        kind = "crit" if (tr.hit and tr.critical) else ("hit" if tr.hit else "miss")
        obs[(kind, tr.total_damage)] += 1
        _restore(engine, bm, snap)
    tv = _tv({k: v / N_DRIFT for k, v in obs.items()}, _expected_attack(f))
    assert tv < TV_MAX, f"{label}: drift TV {tv:.4f} >= {TV_MAX}"
    return tv


# ── (a) + (b): weapon attacks ────────────────────────────────────────────────

def _plain(seed=7, **wkw):
    """+4 to hit (STR 18) with 1d8 (+4) vs AC 15."""
    bm, engine, a, t = _scene(seed)
    _stats(engine, bm, a, str=18)
    _stats(engine, bm, t, base_ac=15)
    _weapon(engine, bm, a, **wkw)
    return bm, engine, a, t


def test_plain_d20():
    bm, engine, a, t = _plain()
    f = engine.forecast_attack(bm, a, t, 0)
    assert f["valid"]
    assert abs(f["p_hit"] - 0.5) < EPS, f["p_hit"]          # d20 >= 11
    assert abs(f["p_crit"] - 0.05) < EPS, f["p_crit"]
    _close(f["hit_pmf"], _uniform(5, 12), "1d8+4")
    _close(f["crit_pmf"], [0.0] * 6 + [x for x in [1, 2, 3, 4, 5, 6, 7, 8, 7, 6, 5, 4, 3, 2, 1]
                                       for x in [x / 64.0]], "2d8+4")
    tv = _drift_weapon(engine, bm, a, t, f, "plain")
    print(f"✅ test_plain_d20 passed (TV {tv:.4f})")


def test_advantage():
    bm, engine, a, t = _plain()
    _conds(engine, bm, a, has_advantage=True)
    f = engine.forecast_attack(bm, a, t, 0)
    assert abs(f["p_hit"] - 0.75) < EPS, f["p_hit"]
    assert abs(f["p_crit"] - (1 - 0.95 ** 2)) < EPS, f["p_crit"]
    tv = _drift_weapon(engine, bm, a, t, f, "advantage")
    print(f"✅ test_advantage passed (TV {tv:.4f})")


def test_adv_dis_cancel():
    bm, engine, a, t = _plain()
    _conds(engine, bm, a, has_advantage=True, has_disadvantage=True)
    f = engine.forecast_attack(bm, a, t, 0)
    assert abs(f["p_hit"] - 0.5) < EPS, f["p_hit"]
    tv = _drift_weapon(engine, bm, a, t, f, "adv+dis")
    print(f"✅ test_adv_dis_cancel passed (TV {tv:.4f})")


def test_bless():
    bm, engine, a, t = _plain()
    _stats(engine, bm, a, blessed=True)
    f = engine.forecast_attack(bm, a, t, 0)
    # d20 + 4 + d4 >= 15: P = (10 + b) / 20 averaged over b = 1..4 → 12.5 / 20.
    assert abs(f["p_hit"] - 0.625) < EPS, f["p_hit"]
    tv = _drift_weapon(engine, bm, a, t, f, "bless")
    print(f"✅ test_bless passed (TV {tv:.4f})")


def test_luck():
    bm, engine, a, t = _plain()
    s = engine.get_agent_stats(bm, a)
    s.set_species("Halfling")
    engine.set_agent_stats(bm, a, s)
    f = engine.forecast_attack(bm, a, t, 0)
    # A natural 1 is rerolled once: 0.5 + 0.05 * 0.5.
    assert abs(f["p_hit"] - 0.525) < EPS, f["p_hit"]
    tv = _drift_weapon(engine, bm, a, t, f, "luck")
    print(f"✅ test_luck passed (TV {tv:.4f})")


def test_crit_19():
    bm, engine, a, t = _plain()
    _stats(engine, bm, a, crit_threshold=19)
    f = engine.forecast_attack(bm, a, t, 0)
    assert abs(f["p_crit"] - 0.10) < EPS, f["p_crit"]
    assert abs(f["p_hit"] - 0.5) < EPS, f["p_hit"]
    tv = _drift_weapon(engine, bm, a, t, f, "crit 19")
    print(f"✅ test_crit_19 passed (TV {tv:.4f})")


def test_resistance_rounds_once():
    """1d6 + 9 Slashing vs Resistance: int((d + 9) * 0.5), the flat and the primary dice together."""
    bm, engine, a, t = _plain(die_size=6, bonus_damage=5)
    s = engine.get_agent_stats(bm, t)
    m = list(s.physical_damage_multipliers)
    m[2] = 0.5
    s.physical_damage_multipliers = m
    engine.set_agent_stats(bm, t, s)
    f = engine.forecast_attack(bm, a, t, 0)
    exp = [0.0] * 8
    for d in range(1, 7):
        exp[int((d + 9) * 0.5)] += 1 / 6
    _close(f["hit_pmf"], exp, "resisted 1d6+9")
    tv = _drift_weapon(engine, bm, a, t, f, "resistance")
    print(f"✅ test_resistance_rounds_once passed (TV {tv:.4f})")


def test_gwf():
    bm, engine, a, t = _plain(num_dice=2, die_size=6, two_handed=True)
    s = engine.get_agent_stats(bm, a)
    s.add_feat("Great Weapon Fighting")
    engine.set_agent_stats(bm, a, s)
    f = engine.forecast_attack(bm, a, t, 0)
    face = {3: 3 / 6, 4: 1 / 6, 5: 1 / 6, 6: 1 / 6}
    exp = [0.0] * 17
    for x, px in face.items():
        for y, py in face.items():
            exp[x + y + 4] += px * py
    _close(f["hit_pmf"], exp, "GWF 2d6+4")
    tv = _drift_weapon(engine, bm, a, t, f, "GWF")
    print(f"✅ test_gwf passed (TV {tv:.4f})")


def test_raging_barbarian():
    """A raging L5 Barbarian (+2 Rage) with GWF, and a Berserker's Frenzy dice on its first hit."""
    bm, engine, a, t = _plain(num_dice=2, die_size=6, two_handed=True, heavy=True)
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Barbarian, 5)
    s.add_feat("Great Weapon Fighting")
    s.barbarian_subclass = rpg.BarbianSubclass.Berserker
    engine.set_agent_stats(bm, a, s)
    _conds(engine, bm, a, raging=True, reckless_attack=True)   # Frenzy needs Reckless (2024)
    f = engine.forecast_attack(bm, a, t, 0)
    assert f["valid"] and not f["unmodelled"], f["unmodelled"]
    tv = _drift_weapon(engine, bm, a, t, f, "rage")
    print(f"✅ test_raging_barbarian passed (TV {tv:.4f})")


def test_auto_crit_paralyzed():
    """Paralyzed and adjacent: attacks have Advantage and every hit is a crit."""
    bm, engine, a, t = _plain()
    _conds(engine, bm, t, paralyzed=True)
    f = engine.forecast_attack(bm, a, t, 0)
    assert abs(f["p_crit"] - f["p_hit"]) < EPS
    assert f["hit_pmf"] == f["crit_pmf"]
    tv = _drift_weapon(engine, bm, a, t, f, "paralyzed")
    print(f"✅ test_auto_crit_paralyzed passed (TV {tv:.4f}, p_hit {f['p_hit']:.4f})")


def test_riders_mark_savage_dueling_ham():
    """Hunter's Mark (1d6 Force), Savage Attacker, Dueling, and the target's Heavy Armor Master."""
    bm, engine, a, t = _plain(die_size=10)
    s = engine.get_agent_stats(bm, a)
    s.add_feat("Savage Attacker")
    s.add_feat("Dueling")
    s.hunters_mark_target = t
    s.hunters_mark_dice = 1
    s.hunters_mark_die_size = 6
    s.hunters_mark_damage_type = int(rpg.MagicDamage.Force)
    engine.set_agent_stats(bm, a, s)
    ts = engine.get_agent_stats(bm, t)
    ts.add_feat("Heavy Armor Master")
    ts.prof_bonus = 3
    engine.set_agent_stats(bm, t, ts)
    plate = rpg.Armor()
    plate.name = "Plate"
    plate.ac_base = 18
    plate.dex_mod_cap = 0
    engine.set_agent_armor(bm, t, [plate] + [rpg.Armor() for _ in range(5)])
    f = engine.forecast_attack(bm, a, t, 0)
    assert f["valid"]
    tv = _drift_weapon(engine, bm, a, t, f, "riders")
    print(f"✅ test_riders_mark_savage_dueling_ham passed (TV {tv:.4f})")


def test_divine_fury_graze():
    """A raging Zealot's Divine Fury (1d6 + 2), and Graze on a miss."""
    bm, engine, a, t = _plain()
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Barbarian, 5)
    s.barbarian_subclass = rpg.BarbianSubclass.Zealot
    s.weapon_mastery = 1
    engine.set_agent_stats(bm, a, s)
    ws = engine.get_agent_weapons(bm, a)
    ws[0].proficient = True
    ws[0].mastery = rpg.WeaponMastery.Graze
    engine.set_agent_weapons(bm, a, ws)
    _conds(engine, bm, a, raging=True)
    f = engine.forecast_attack(bm, a, t, 0)
    assert f["miss_pmf"][4] == 1.0, f["miss_pmf"]       # Graze: the STR modifier
    tv = _drift_weapon(engine, bm, a, t, f, "divine fury")
    print(f"✅ test_divine_fury_graze passed (TV {tv:.4f})")


# ── (a) + (b): saves ─────────────────────────────────────────────────────────

def test_half_on_save():
    bm, engine, c, t = _scene()
    _save_spell(engine, bm, c, dc=13)
    f = engine.forecast_save(bm, c, t, 0)
    assert f["valid"]
    assert abs(f["p_fail"] - 0.6) < EPS, f["p_fail"]      # DEX 10: d20 < 13
    # 4d6 on a fail; int(t / 2) on a success.
    full = [0.0] * 25
    for d1 in range(1, 7):
        for d2 in range(1, 7):
            for d3 in range(1, 7):
                for d4 in range(1, 7):
                    full[d1 + d2 + d3 + d4] += 1 / 1296
    half = [0.0] * 13
    for v, p in enumerate(full):
        half[v // 2] += p
    _close(f["fail_pmf"], full, "4d6")
    _close(f["success_pmf"], half, "4d6 halved")
    tv = _drift_save(engine, bm, c, t, f, "half on save")
    print(f"✅ test_half_on_save passed (TV {tv:.4f})")


def test_evasion():
    bm, engine, c, t = _scene()
    _save_spell(engine, bm, c, dc=13)
    s = engine.get_agent_stats(bm, t)
    s.set_class_level(rpg.CharacterClass.Rogue, 7)
    s.dex = 14
    engine.set_agent_stats(bm, t, s)
    f = engine.forecast_save(bm, c, t, 0)
    assert len(f["success_pmf"]) == 1 and abs(f["success_pmf"][0] - 1.0) < EPS, f["success_pmf"]
    assert max(i for i, p in enumerate(f["fail_pmf"]) if p > 0) == 12   # 24 // 2
    tv = _drift_save(engine, bm, c, t, f, "evasion")
    print(f"✅ test_evasion passed (TV {tv:.4f}, p_fail {f['p_fail']:.4f})")


def test_auto_fail_paralyzed():
    bm, engine, c, t = _scene()
    _save_spell(engine, bm, c, dc=13)
    _conds(engine, bm, t, paralyzed=True)
    f = engine.forecast_save(bm, c, t, 0)
    assert f["p_auto_fail"] == 1.0 and f["p_fail"] == 1.0, f
    tv = _drift_save(engine, bm, c, t, f, "auto-fail")
    print(f"✅ test_auto_fail_paralyzed passed (TV {tv:.4f})")


def test_indomitable_might():
    bm, engine, c, t = _scene()
    _save_spell(engine, bm, c, dc=20, ability=rpg.SaveAbility.Strength)
    s = engine.get_agent_stats(bm, t)
    s.set_class_level(rpg.CharacterClass.Barbarian, 18)
    s.str = 20
    engine.set_agent_stats(bm, t, s)
    f = engine.forecast_save(bm, c, t, 0)
    assert f["p_fail"] == 0.0, f["p_fail"]              # the total is at least 20
    tv = _drift_save(engine, bm, c, t, f, "indomitable might")
    print(f"✅ test_indomitable_might passed (TV {tv:.4f})")


def test_blessed_save():
    bm, engine, c, t = _scene()
    _save_spell(engine, bm, c, dc=13)
    _stats(engine, bm, t, blessed=True)
    f = engine.forecast_save(bm, c, t, 0)
    # d20 + d4 < 13: P = (12 - b) / 20 averaged over b → 9.5 / 20.
    assert abs(f["p_fail"] - 0.475) < EPS, f["p_fail"]
    tv = _drift_save(engine, bm, c, t, f, "blessed save")
    print(f"✅ test_blessed_save passed (TV {tv:.4f})")


# ── (a) + (b): spell attacks ─────────────────────────────────────────────────

def test_spell_attack_potent_cantrip():
    """An Evoker's attack cantrip: half damage on a miss (Potent Cantrip)."""
    bm, engine, c, t = _scene()
    _attack_spell(engine, bm, c, num_dice=2, die_size=10)
    s = engine.get_agent_stats(bm, c)
    s.set_class_level(rpg.CharacterClass.Wizard, 3)
    s.wizard_subclass = rpg.WizardSubclass.Evoker
    s.intel = 16
    s.spellcasting_ability = 3
    engine.set_agent_stats(bm, c, s)
    _stats(engine, bm, t, base_ac=14)
    f = engine.forecast_spell_attack(bm, c, t, 0)
    assert f["valid"]
    assert len(f["miss_pmf"]) == 11, f["miss_pmf"]      # int(2d10 / 2)
    tv = _drift_spell_attack(engine, bm, c, t, f, "potent cantrip")
    print(f"✅ test_spell_attack_potent_cantrip passed (TV {tv:.4f}, p_hit {f['p_hit']:.4f})")


# ── (a) + (b): concentration and the HP pool ─────────────────────────────────

def test_concentration_war_caster():
    bm, engine, a, t = _scene()
    s = engine.get_agent_stats(bm, t)
    s.con = 14
    s.add_feat("War Caster")
    engine.set_agent_stats(bm, t, s)
    _conds(engine, bm, t, concentrating=True, concentrating_on="Bless")
    pmf = [0.0] * 30 + [1.0]       # 30 damage → DC 15
    p = engine.forecast_concentration_break(bm, t, pmf, a)
    assert abs(p - 0.6 ** 2) < EPS, p   # max(d20, d20) + 2 < 15 → both dice <= 12
    snap = _snapshot(engine, bm)
    broke = 0
    for _ in range(N_DRIFT):
        broke += bool(engine.check_concentration_on_damage(bm, t, 30, a))
        _restore(engine, bm, snap)
    assert abs(broke / N_DRIFT - p) < TV_MAX, (broke / N_DRIFT, p)
    # A drop to 0 HP always ends it.
    assert engine.forecast_concentration_break(bm, t, pmf, a, 25, 0) == 1.0
    print(f"✅ test_concentration_war_caster passed ({broke / N_DRIFT:.4f} vs {p:.4f})")


def test_p_drop():
    pmf = [0.0, 0.25, 0.25, 0.25, 0.25]
    assert rpg.CombatEngine.forecast_p_drop(pmf, 3, 0) == 0.5
    assert rpg.CombatEngine.forecast_p_drop(pmf, 2, 1) == 0.5
    assert rpg.CombatEngine.forecast_p_drop(pmf, 5, 0) == 0.0
    print("✅ test_p_drop passed")


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    failed = 0
    for fn in tests:
        try:
            fn()
        except Exception as e:  # noqa: BLE001 — report every failure, then exit non-zero
            failed += 1
            import traceback
            traceback.print_exc()
            print(f"❌ {fn.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)
