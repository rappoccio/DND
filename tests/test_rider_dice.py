#!/usr/bin/env python3
"""
W3b1 (WIN_PROB_PLAN.md T12, T13): BattleMap.clone() and the choice riders' dice specs.

(a) clone(): the copy's board snapshot equals its source's, and writing to the copy (stats,
    conditions, a move, an attack resolved on it) leaves the source as it was. The movement
    budgets come over raw, even under Stunning Strike's slow.
(b) Each rider's dice builder, by hand: Divine Smite (slot scaling, the cap, +1d8 vs Undead),
    Eldritch Smite, Psionic Strike and Hand of Harm (the modifier, floored at 0), Lifedrinker,
    Brutal Strike, the maneuver die (the attack's first damage type), Sneak Attack (the Cunning
    Strike cost; today's rule: not doubled on a crit).
(c) Drift guard: each applier rolled 30k times on a seeded engine, on a normal hit and on a crit,
    the scene restored between rolls; the damage it deals must sit within total variation 0.02 of
    its builder's PMF (forecast_rider_dice). An applier that stops reading its builder shows here.
(d) The offer spec: forecast_attack_spec's 'offers' names the riders a hit would offer, and a real
    hit sets exactly those flags.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import json
from collections import Counter

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, create_test_agent, add_agent_to_battle

N_DRIFT = 30000
TV_MAX = 0.02
HP = 500

FORCE = int(rpg.MagicDamage.Force)
RADIANT = int(rpg.MagicDamage.Radiant)
NECROTIC = int(rpg.MagicDamage.Necrotic)


# ── Scene helpers ────────────────────────────────────────────────────────────

def _scene(seed=11):
    bm = setup_battle_map()
    engine = rpg.CombatEngine(seed)
    a = add_agent_to_battle(engine, bm, create_test_agent("Attacker", 5, 5), hp=HP)
    t = add_agent_to_battle(engine, bm, create_test_agent("Target", 6, 5), hp=HP, ac=1)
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


def _sword(name="Longsword", finesse=False, pact=False):
    w = rpg.Weapon()
    w.name = name
    w.type = rpg.WeaponType.Melee
    w.proficient = True
    w.finesse = finesse
    w.pact_weapon = pact
    w.reach_ft = 5
    w.range_short_feet = 5
    w.range_long_feet = 5
    w.bonus_hit = 50
    pr = rpg.PhysicalDamageRoll()
    pr.type = rpg.PhysicalDamage.Slashing
    pr.num_dice = 1
    pr.die_size = 8
    w.physical_damage_types = [pr]
    return w


def _magic_mult(engine, bm, idx, mtype, m):
    s = engine.get_agent_stats(bm, idx)
    mm = list(s.magic_damage_multipliers)
    mm[mtype] = m
    s.magic_damage_multipliers = mm
    engine.set_agent_stats(bm, idx, s)


def _snapshot(engine, bm):
    n = len(bm.placed_agents)
    return [(engine.get_agent_stats(bm, i), engine.get_agent_conditions(bm, i)) for i in range(n)]


def _restore(engine, bm, snap):
    for i, (s, c) in enumerate(snap):
        engine.set_agent_stats(bm, i, s)
        engine.set_agent_conditions(bm, i, c)


def _hit(engine, bm, a, t, crit):
    """A real weapon hit's AttackResult, normal or critical; the scene is restored after."""
    snap = _snapshot(engine, bm)
    _stats(engine, bm, a, crit_threshold=2 if crit else 20)
    for _ in range(200):
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        _restore(engine, bm, snap)
        _stats(engine, bm, a, crit_threshold=2 if crit else 20)
        if r.hit and r.critical == crit:
            _restore(engine, bm, snap)
            return r
    raise AssertionError("no hit of the wanted kind")


def _tv(observed, expected):
    keys = set(observed) | set(expected)
    return 0.5 * sum(abs(observed.get(k, 0.0) - expected.get(k, 0.0)) for k in keys)


def _drift(engine, bm, a, t, spec, apply, label):
    """Roll `apply(r)` N_DRIFT times on a normal hit and a crit; compare the target's HP loss with
    the spec's PMFs. The flags and resources are restored before every roll."""
    worst = 0.0
    for crit, key in ((False, "pmf"), (True, "crit_pmf")):
        r = _hit(engine, bm, a, t, crit)
        snap = _snapshot(engine, bm)
        obs = Counter()
        for _ in range(N_DRIFT):
            _restore(engine, bm, snap)
            apply(r)
            obs[HP - engine.get_agent_stats(bm, t).hp_cur] += 1
        _restore(engine, bm, snap)
        exp = {v: p for v, p in enumerate(spec[key]) if p > 0}
        tv = _tv({k: v / N_DRIFT for k, v in obs.items()}, exp)
        assert tv < TV_MAX, f"{label} ({'crit' if crit else 'hit'}): drift TV {tv:.4f} >= {TV_MAX}"
        worst = max(worst, tv)
    return worst


def _spec(engine, bm, rider, a, t, **kw):
    return engine.forecast_rider_dice(bm, rider, a, t, **kw)


def _dice(d):
    return (d["num_dice"], d["crit_dice"], d["die_size"], d["flat"], d["scaled"], d["floor0"])


# ── (a) clone ────────────────────────────────────────────────────────────────

def test_clone_equals_source_and_is_independent():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(), rpg.Weapon(), rpg.Weapon()])
    bm.placed_agents[a].init_movement(30, 20)
    _conds(engine, bm, a, stunning_strike_slowed=True, raging=True)
    _stats(engine, bm, t, temp_hp=7)
    src_before = bm.snapshot_json()

    c = bm.clone()
    assert json.loads(c.snapshot_json()) == json.loads(src_before), "the clone's snapshot differs"
    assert c.grid_cols == bm.grid_cols and c.grid_rows == bm.grid_rows
    # The budgets come over raw: Stunning Strike's slow doesn't halve them a second time.
    assert list(c.placed_agents[a].raw_movement) == [30, 20, 0, 0], c.placed_agents[a].raw_movement

    # Writes to the copy stay there.
    moved = c.move_agent(a, rpg.Cell(5, 6), rpg.MovementType.Walk)
    assert moved and c.placed_agents[a].origin.row == 6, "the clone's agent could not move"
    _stats(engine, c, t, hp_cur=1)
    _conds(engine, c, a, raging=False, prone=True)
    engine.execute_action(c, rpg.Attack(a, t, 0))
    assert bm.snapshot_json() == src_before, "writing to the clone changed the source"
    assert engine.get_agent_stats(bm, t).hp_cur == HP
    assert engine.get_agent_conditions(bm, a).raging
    assert bm.placed_agents[a].origin.row == 5
    # And the other way round.
    clone_now = c.snapshot_json()
    _stats(engine, bm, a, hp_cur=3)
    assert c.snapshot_json() == clone_now, "writing to the source changed the clone"
    print("✅ test_clone_equals_source_and_is_independent passed")


# ── (b) the builders, by hand ────────────────────────────────────────────────

def test_builders_by_hand():
    bm, engine, a, t = _scene()
    # Divine Smite: (1 + min(slot, 5))d8, +1d8 vs Undead/Fiend, doubled on a crit, Radiant-scaled.
    _magic_mult(engine, bm, t, RADIANT, 0.5)
    assert _dice(_spec(engine, bm, "divine_smite", a, t, slot_level=1)) == (2, 4, 8, 0, True, False)
    assert _dice(_spec(engine, bm, "divine_smite", a, t, slot_level=7)) == (6, 12, 8, 0, True, False)
    _stats(engine, bm, t, is_undead=True)
    d = _spec(engine, bm, "divine_smite", a, t, slot_level=2)
    assert _dice(d) == (4, 8, 8, 0, True, False) and abs(d["mult"] - 0.5) < 1e-9
    _stats(engine, bm, t, is_undead=False)
    # Eldritch Smite: (slot + 1)d8 Force.
    assert _dice(_spec(engine, bm, "eldritch_smite", a, t, slot_level=3)) == (4, 8, 8, 0, True, False)
    # Psionic Strike: one die + INT mod, floored at 0.
    _stats(engine, bm, a, intel=7, psionic_die_size=8)
    assert _dice(_spec(engine, bm, "psionic_strike", a, t)) == (1, 2, 8, -2, True, True)
    # Hand of Harm: one Martial Arts die + WIS mod.
    s = _stats(engine, bm, a, wis=16)
    s.set_class_level(rpg.CharacterClass.Monk, 5)
    engine.set_agent_stats(bm, a, s)
    assert _dice(_spec(engine, bm, "hand_of_harm", a, t)) == (1, 2, 8, 3, True, True)
    # Lifedrinker: 1d6 of the chosen type.
    _magic_mult(engine, bm, t, NECROTIC, 2.0)
    d = _spec(engine, bm, "lifedrinker", a, t, damage_type=NECROTIC)
    assert _dice(d) == (1, 2, 6, 0, True, False) and abs(d["mult"] - 2.0) < 1e-9
    # Brutal Strike: the stat's d10s, unscaled.
    _stats(engine, bm, a, brutal_strike_damage_dice=2)
    assert _dice(_spec(engine, bm, "brutal_strike", a, t)) == (2, 4, 10, 0, False, False)
    # The maneuver die: the attack's first damage type.
    _stats(engine, bm, a, superiority_die_size=10)
    ts = engine.get_agent_stats(bm, t)
    pm = list(ts.physical_damage_multipliers)
    pm[int(rpg.PhysicalDamage.Slashing)] = 0.5
    ts.physical_damage_multipliers = pm
    engine.set_agent_stats(bm, t, ts)
    d = _spec(engine, bm, "maneuver", a, t, magic=False, first_type=int(rpg.PhysicalDamage.Slashing))
    assert _dice(d) == (1, 2, 10, 0, True, True) and abs(d["mult"] - 0.5) < 1e-9
    d = _spec(engine, bm, "maneuver", a, t, magic=False, first_type=-1)
    assert abs(d["mult"] - 1.0) < 1e-9
    # Sneak Attack: ceil(level / 2) d6 less the Cunning Strike cost; not doubled on a crit (today).
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Rogue, 9)
    engine.set_agent_stats(bm, a, s)
    assert _dice(_spec(engine, bm, "sneak_attack", a, t)) == (5, 5, 6, 0, False, False)
    assert _dice(_spec(engine, bm, "sneak_attack", a, t, cost=2)) == (3, 3, 6, 0, False, False)
    # The floor shows in the PMF: d8 - 2 puts 2/8 on 0 (a 1 and a 2).
    _stats(engine, bm, a, intel=7)
    pmf = _spec(engine, bm, "psionic_strike", a, t)["pmf"]
    assert abs(pmf[0] - 2 / 8) < 1e-9, pmf
    print("✅ test_builders_by_hand passed")


# ── (c) drift guards ─────────────────────────────────────────────────────────

def test_drift_divine_smite():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(), rpg.Weapon(), rpg.Weapon()])
    _magic_mult(engine, bm, t, RADIANT, 0.5)
    slots = [0] * 9
    slots[0] = 1
    _stats(engine, bm, a, spell_slots_remaining=slots)
    _conds(engine, bm, a, divine_smite_available=True)
    spec = _spec(engine, bm, "divine_smite", a, t, slot_level=1)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_divine_smite_effect(bm, a, t, 1, r), "Divine Smite")
    print(f"✅ test_drift_divine_smite passed (TV {tv:.4f})")


def test_drift_eldritch_smite():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(pact=True), rpg.Weapon(), rpg.Weapon()])
    slots = [0] * 9
    slots[0] = 1
    _stats(engine, bm, a, spell_slots_remaining=slots)
    _conds(engine, bm, a, eldritch_smite_available=True)
    spec = _spec(engine, bm, "eldritch_smite", a, t, slot_level=1)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_eldritch_smite_effect(bm, a, t, 1, r), "Eldritch Smite")
    print(f"✅ test_drift_eldritch_smite passed (TV {tv:.4f})")


def test_drift_psionic_strike():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(), rpg.Weapon(), rpg.Weapon()])
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Fighter, 5)
    s.fighter_subclass = rpg.FighterSubclass.PsiWarrior
    s.initialize_class_resources(rpg.CharacterClass.Fighter, 5)
    s.intel = 7                                   # -2: the floor at 0 is exercised
    engine.set_agent_stats(bm, a, s)
    _magic_mult(engine, bm, t, FORCE, 0.5)
    _conds(engine, bm, a, psionic_strike_available=True)
    spec = _spec(engine, bm, "psionic_strike", a, t)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_psionic_strike_effect(bm, a, t, r), "Psionic Strike")
    print(f"✅ test_drift_psionic_strike passed (TV {tv:.4f})")


def test_drift_hand_of_harm():
    bm, engine, a, t = _scene()
    unarmed = _sword("MonkUnarmed")
    engine.set_agent_weapons(bm, a, [unarmed, rpg.Weapon(), rpg.Weapon()])
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Monk, 3)
    s.monk_subclass = rpg.MonkSubclass.WarriorOfMercy
    s.initialize_class_resources(rpg.CharacterClass.Monk, 3)
    s.wis = 14
    engine.set_agent_stats(bm, a, s)
    _conds(engine, bm, a, hand_of_harm_available=True)
    spec = _spec(engine, bm, "hand_of_harm", a, t)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_hand_of_harm_effect(bm, a, t, r), "Hand of Harm")
    print(f"✅ test_drift_hand_of_harm passed (TV {tv:.4f})")


def test_drift_lifedrinker():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(pact=True), rpg.Weapon(), rpg.Weapon()])
    _magic_mult(engine, bm, t, NECROTIC, 2.0)
    _conds(engine, bm, a, lifedrinker_available=True)
    spec = _spec(engine, bm, "lifedrinker", a, t, damage_type=NECROTIC)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_lifedrinker_effect(bm, a, t, NECROTIC, False, r), "Lifedrinker")
    print(f"✅ test_drift_lifedrinker passed (TV {tv:.4f})")


def test_drift_brutal_strike():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(), rpg.Weapon(), rpg.Weapon()])
    _stats(engine, bm, a, brutal_strike_damage_dice=1)
    spec = _spec(engine, bm, "brutal_strike", a, t)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_brutal_strike_effect(bm, a, t, [], r), "Brutal Strike")
    print(f"✅ test_drift_brutal_strike passed (TV {tv:.4f})")


def test_drift_maneuver():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword(), rpg.Weapon(), rpg.Weapon()])
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Fighter, 3)
    s.fighter_subclass = rpg.FighterSubclass.BattleMaster
    s.initialize_class_resources(rpg.CharacterClass.Fighter, 3)
    engine.set_agent_stats(bm, a, s)
    ts = engine.get_agent_stats(bm, t)
    pm = list(ts.physical_damage_multipliers)
    pm[int(rpg.PhysicalDamage.Slashing)] = 0.5
    ts.physical_damage_multipliers = pm
    engine.set_agent_stats(bm, t, ts)
    _conds(engine, bm, a, maneuver_available=True)
    spec = _spec(engine, bm, "maneuver", a, t, magic=False, first_type=int(rpg.PhysicalDamage.Slashing))
    # Distracting Strike (4): no save, so the die is the only roll.
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_maneuver_effect(bm, a, t, 4, r), "maneuver die")
    print(f"✅ test_drift_maneuver passed (TV {tv:.4f})")


def test_drift_sneak_attack():
    bm, engine, a, t = _scene()
    engine.set_agent_weapons(bm, a, [_sword("Rapier", finesse=True), rpg.Weapon(), rpg.Weapon()])
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Rogue, 3)
    engine.set_agent_stats(bm, a, s)
    _conds(engine, bm, a, cunning_strike_available=True)
    spec = _spec(engine, bm, "sneak_attack", a, t)
    tv = _drift(engine, bm, a, t, spec,
                lambda r: engine.apply_cunning_strike_effect(bm, a, t, [], r), "Sneak Attack")
    print(f"✅ test_drift_sneak_attack passed (TV {tv:.4f})")


# ── (d) the offer spec ───────────────────────────────────────────────────────

OFFER_FLAGS = {
    "sneak_attack": "cunning_strike_available",
    "maneuver": "maneuver_available",
    "divine_smite": "divine_smite_available",
    "psionic_strike": "psionic_strike_available",
}


def test_offer_spec_matches_a_real_hit():
    # A Rogue / Battle Master / Paladin / Psi Warrior multiclass with an ally beside the target:
    # every offer above is on, and a hit sets exactly those flags.
    bm, engine, a, t = _scene()
    ally = add_agent_to_battle(engine, bm, create_test_agent("Ally", 7, 5), hp=HP)
    # apply_agent_configs rebuilt the placed agents: the factions go on again.
    for idx, f in ((a, 1), (t, 2), (ally, 1)):
        bm.set_agent_faction(idx, f)
    engine.set_agent_weapons(bm, a, [_sword("Rapier", finesse=True), rpg.Weapon(), rpg.Weapon()])
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Rogue, 3)
    s.add_class_level(rpg.CharacterClass.Fighter, 3)
    s.add_class_level(rpg.CharacterClass.Paladin, 2)
    s.fighter_subclass = rpg.FighterSubclass.BattleMaster
    s.initialize_class_resources(rpg.CharacterClass.Fighter, 3)
    slots = [0] * 9
    slots[0] = 2
    s.spell_slots_remaining = slots
    engine.set_agent_stats(bm, a, s)
    offers = engine.forecast_attack_spec(bm, a, t, 0)["offers"]
    assert offers["sneak_attack"] and offers["sneak_ally"] == ally, offers
    assert offers["maneuver"] and offers["precision"] and offers["divine_smite"], offers
    assert not offers["psionic_strike"] and not offers["lifedrinker"], offers
    snap = _snapshot(engine, bm)
    for _ in range(50):                          # a natural 1 misses: roll again
        _restore(engine, bm, snap)
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        if r.hit:
            break
    assert r.hit
    c = engine.get_agent_conditions(bm, a)
    for key, flag in OFFER_FLAGS.items():
        assert getattr(c, flag) == offers[key], (key, flag, getattr(c, flag), offers[key])
    print("✅ test_offer_spec_matches_a_real_hit passed")


if __name__ == "__main__":
    tests = [
        test_clone_equals_source_and_is_independent,
        test_builders_by_hand,
        test_drift_divine_smite,
        test_drift_eldritch_smite,
        test_drift_psionic_strike,
        test_drift_hand_of_harm,
        test_drift_lifedrinker,
        test_drift_brutal_strike,
        test_drift_maneuver,
        test_drift_sneak_attack,
        test_offer_spec_matches_a_real_hit,
    ]
    failed = 0
    for fn in tests:
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failed += 1
            print(f"❌ {fn.__name__} FAILED: {e}")
            import traceback
            traceback.print_exc()
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)
