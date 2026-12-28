#!/usr/bin/env python3
"""
Critical hits double every on-hit extra damage die (SRD 5.2: "roll the attack's damage dice
twice"). Riders added out of band after the hit used to roll their dice once; BT1 fixed them.

A crit is forced with the attacker's crit_threshold = 2 (any d20 of 2+ crits; a natural 1 still
misses). Where the rider's die size is settable it is set to 1, so the rider's total equals its
dice count exactly: 1 die normally, 2 on a crit. Fixed-size dice (d6/d8/d10) are checked over
reseeded trials instead: every crit total stays inside the doubled bounds and some exceed the
single-roll maximum, which an undoubled rider never can.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle

import test_ranger as TR
import test_fighter as TF
import test_monk as TM
import test_riposte as TRP
import test_create_thrall as TCT
import test_arcane_shot as TAS
import test_species_goliath as TG
import test_more_species_actives as TMS
import test_cleric as TC
import test_warlock_phase3 as TW

FORCE = int(rpg.MagicDamage.Force)
TRIALS = 40


def _force_crit(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    s.crit_threshold = 2
    engine.set_agent_stats(bm, idx, s)


def _amount(r, label):
    for name, amt in r.damage_breakdown:
        if name == label:
            return amt
    return None


def _land_crit(engine, bm, a, t, tries=20):
    for _ in range(tries):
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        c = engine.get_agent_conditions(bm, a)
        c.action_used = False
        engine.set_agent_conditions(bm, a, c)
        if r.hit:
            assert r.critical, "crit_threshold 2 should make every hit a crit"
            return r
    raise AssertionError("never hit")


def _bounds(name, trial, lo, hi, single_max):
    """trial(seed) returns the rider's amount on a crit. All must lie in [lo, hi] (the doubled
    dice); at least one must exceed single_max (impossible for an undoubled roll)."""
    seen = [trial(seed) for seed in range(1, TRIALS + 1)]
    assert all(x is not None for x in seen), f"{name}: rider missing on some crit: {seen}"
    assert all(lo <= x <= hi for x in seen), f"{name}: crit totals outside [{lo},{hi}]: {seen}"
    assert max(seen) > single_max, f"{name}: no crit exceeded {single_max}, dice not doubled: {seen}"


# ── Exact: settable die size 1 ────────────────────────────────────────────────

def test_hunters_mark_crit():
    bm, engine, a, t, _ = TR._fresh()
    TR._set_mark(engine, bm, a, t, dice=1, die=1, dtype=FORCE)
    _force_crit(engine, bm, a)
    r = _land_crit(engine, bm, a, t)
    assert _amount(r, "hunter's mark") == 2, r.damage_breakdown
    print("✅ test_hunters_mark_crit passed")


def test_create_thrall_crit():
    bm, engine, wl, ab, foe, _ = TCT._scene()
    s = engine.get_agent_stats(bm, wl); s.hunters_mark_die_size = 1; engine.set_agent_stats(bm, wl, s)
    _force_crit(engine, bm, ab)
    r = _land_crit(engine, bm, ab, foe)
    assert TCT._thrall(r) == [2], r.damage_breakdown
    print("✅ test_create_thrall_crit passed")


def test_bestial_fury_crit():
    bm = setup_battle_map(); engine = setup_combat_engine()
    blocks = TR._companion_blocks()
    t = TR._place(engine, bm, "Quarry", 5, 6)
    ranger = TR._place(engine, bm, "BeastMaster", 6, 6)
    comp = TR._place(engine, bm, blocks["Land"]["name"], 5, 5)
    TR._target(engine, bm, t, hp=600, ac=1)
    rs = engine.get_agent_stats(bm, ranger)
    rs.character_class = rpg.CharacterClass.Ranger
    rs.ranger_subclass = rpg.RangerSubclass.BeastMaster
    rs.char_level = 11
    rs.prof_bonus = 4
    rs.hunters_mark_target, rs.hunters_mark_dice, rs.hunters_mark_die_size = t, 1, 1
    rs.hunters_mark_damage_type = FORCE
    engine.set_agent_stats(bm, ranger, rs)
    stats_d, weapon_d = TR.compute_companion_loadout(blocks["Land"], 4, 11, 3)
    cs = engine.get_agent_stats(bm, comp)
    for k, v in stats_d.items():
        setattr(cs, k, v)
    engine.set_agent_stats(bm, comp, cs)
    engine.set_agent_weapons(bm, comp, [TR._dict_to_weapon(weapon_d), rpg.Weapon(), rpg.Weapon()])
    bm.set_agent_summoner_idx(comp, ranger)
    bm.set_agent_summon_spell(comp, "Primal Companion")
    _force_crit(engine, bm, comp)
    r = _land_crit(engine, bm, comp, t)
    assert _amount(r, "bestial fury") == 2, r.damage_breakdown
    print("✅ test_bestial_fury_crit passed")


def test_gloom_dreadful_strike_crit():
    bm, engine, a, t, _ = TR._fresh()
    TR._make_gloom(engine, bm, a, level=3)
    s = engine.get_agent_stats(bm, a); s.dreadful_strike_die_size = 1; engine.set_agent_stats(bm, a, s)
    dice = s.dreadful_strike_dice
    _force_crit(engine, bm, a)
    r = TR._take_dreadful(engine, bm, a, _land_crit(engine, bm, a, t))
    assert TR._dreadful_amount(r) == 2 * dice, (dice, r.damage_breakdown)
    print("✅ test_gloom_dreadful_strike_crit passed")


def test_fey_dreadful_strikes_crit():
    bm, engine, a, t, _ = TR._fresh()
    TR._make_fey(engine, bm, a, level=3)
    s = engine.get_agent_stats(bm, a); s.fey_dreadful_strikes_die_size = 1; engine.set_agent_stats(bm, a, s)
    _force_crit(engine, bm, a)
    r = _land_crit(engine, bm, a, t)
    assert TR._fey_amount(r) == 2, r.damage_breakdown
    print("✅ test_fey_dreadful_strikes_crit passed")


def test_psionic_strike_crit():
    bm, engine, atk, tgt = TF._psi_setup(5, intel=10)        # INT +0
    s = engine.get_agent_stats(bm, atk); s.psionic_die_size = 1; engine.set_agent_stats(bm, atk, s)
    _force_crit(engine, bm, atk)
    r = _land_crit(engine, bm, atk, tgt)
    c = engine.get_agent_conditions(bm, atk); c.psionic_strike_available = True
    engine.set_agent_conditions(bm, atk, c)
    engine.apply_psionic_strike_effect(bm, atk, tgt, r)
    assert _amount(r, "psionic strike") == 2, r.damage_breakdown
    print("✅ test_psionic_strike_crit passed")


def test_feinting_attack_crit():
    bm, engine, atk, tgt = TF._setup(3)
    s = engine.get_agent_stats(bm, atk); s.superiority_die_size = 1; engine.set_agent_stats(bm, atk, s)
    _force_crit(engine, bm, atk)
    assert engine.apply_feinting_attack(bm, atk, tgt)
    r = _land_crit(engine, bm, atk, tgt)
    assert _amount(r, "feint") == 2, r.damage_breakdown
    print("✅ test_feinting_attack_crit passed")


def test_riposte_crit():
    bm = setup_battle_map(); engine = setup_combat_engine()
    atk, dfn = TRP._setup(engine, bm, attacker_ac=1)
    s = engine.get_agent_stats(bm, dfn); s.superiority_die_size = 1; s.crit_threshold = 2
    engine.set_agent_stats(bm, dfn, s)
    engine.execute_action(bm, rpg.Attack(atk, dfn, 0))
    assert engine.get_agent_conditions(bm, dfn).riposte_available
    rip = engine.apply_riposte(bm, dfn, atk, 0)
    if rip.hit:                                    # a natural 1 can still miss
        assert rip.critical
        assert _amount(rip, "riposte") == 2, rip.damage_breakdown
    print("✅ test_riposte_crit passed")


def test_arcane_shot_crit():
    # Beguiling: 2 dice (die size 1 → 2), doubled → 4 on the hit target.
    bm, engine, arc, tgt, _ = TAS._setup([TAS.AS.Beguiling, TAS.AS.Shadow])
    s = engine.get_agent_stats(bm, arc); s.arcane_shot_die_size = 1; engine.set_agent_stats(bm, arc, s)
    _force_crit(engine, bm, arc)
    r = _land_crit(engine, bm, arc, tgt)
    res = engine.apply_arcane_shot(bm, arc, tgt, TAS.AS.Beguiling, r)
    assert res.valid and res.die_total == 2 and res.damage == 4, (res.die_total, res.damage)
    # Bursting: the hit target takes the doubled dice, the creature beside it the plain roll.
    bm, engine, arc, tgt, others = TAS._setup([TAS.AS.Bursting, TAS.AS.Shadow], extra=[(7, 5)])
    s = engine.get_agent_stats(bm, arc); s.arcane_shot_die_size = 1; engine.set_agent_stats(bm, arc, s)
    _force_crit(engine, bm, arc)
    r = _land_crit(engine, bm, arc, tgt)
    hp_other = engine.get_agent_stats(bm, others[0]).hp_cur
    res = engine.apply_arcane_shot(bm, arc, tgt, TAS.AS.Bursting, r)
    assert res.valid and res.damage == 4, res.damage
    assert hp_other - engine.get_agent_stats(bm, others[0]).hp_cur == 2, "the splash is not doubled"
    print("✅ test_arcane_shot_crit passed")


# ── Bounds: fixed die sizes ───────────────────────────────────────────────────

def test_colossus_slayer_crit():
    def trial(seed):
        bm, engine, a, t, _ = TR._fresh()
        TR._make_hunter(engine, bm, a, 3, prey=rpg.HunterPrey.ColossusSlayer)
        s = engine.get_agent_stats(bm, t); s.hp_cur = 300; engine.set_agent_stats(bm, t, s)
        _force_crit(engine, bm, a)
        engine.reseed(seed)
        return TR._colossus_amount(_land_crit(engine, bm, a, t))
    _bounds("Colossus Slayer", trial, 2, 16, 8)
    print("✅ test_colossus_slayer_crit passed")


def test_brutal_strike_crit():
    def trial(seed):
        bm = setup_battle_map(); engine = setup_combat_engine()
        atk = add_agent_to_battle(engine, bm, create_test_agent("Barb", 5, 5))
        tgt = add_agent_to_battle(engine, bm, create_test_agent("Tgt", 6, 5), ac=1, hp=500)
        s = engine.get_agent_stats(bm, atk)
        s.character_class = rpg.CharacterClass.Barbarian
        s.char_level = 9
        s.initialize_class_resources(rpg.CharacterClass.Barbarian, 9)
        s.crit_threshold = 2
        engine.set_agent_stats(bm, atk, s)
        engine.set_agent_weapons(bm, atk, [TR._weapon(), rpg.Weapon(), rpg.Weapon()])
        engine.reseed(seed)
        for _ in range(10):                           # a natural 1 spends the declaration: re-declare
            c = engine.get_agent_conditions(bm, atk)
            c.raging = c.reckless_attack = c.brutal_strike_declared = True
            c.brutal_strike_used_this_turn = False
            c.action_used = False
            engine.set_agent_conditions(bm, atk, c)
            r = engine.execute_action(bm, rpg.Attack(atk, tgt, 0))
            if r.hit:
                break
        assert r.hit and r.critical
        assert engine.get_agent_conditions(bm, atk).brutal_strike_available
        engine.apply_brutal_strike_effect(bm, atk, tgt, [1], r)
        return _amount(r, "brutal")
    _bounds("Brutal Strike", trial, 2, 20, 10)       # L9: 1d10 → 2d10
    print("✅ test_brutal_strike_crit passed")


def test_hand_of_harm_crit():
    def trial(seed):
        bm, engine, mon, tgt = TM._setup(3, wis=10)
        TM._mercy_monk(engine, bm, mon, 3, wis=10)    # WIS +0
        engine.set_agent_weapons(bm, mon, TM._monk_unarmed_weapons())
        _force_crit(engine, bm, mon)
        engine.reseed(seed)
        r = _land_crit(engine, bm, mon, tgt)
        engine.apply_hand_of_harm_effect(bm, mon, tgt, r)
        return _amount(r, "hand of harm")
    _bounds("Hand of Harm", trial, 2, 12, 6)         # L3 Martial Arts die d6
    print("✅ test_hand_of_harm_crit passed")


def test_divine_strike_crit():
    def trial(seed):
        bm = setup_battle_map(); engine = setup_combat_engine()
        cl = TC._add(engine, bm, "Cleric", 5, 5)
        t = TC._add(engine, bm, "Goblin", 6, 5, hp=500)
        TC._arm_divine_strike_cleric(engine, bm, cl, level=7)
        _force_crit(engine, bm, cl)
        engine.reseed(seed)
        r = _land_crit(engine, bm, cl, t)
        engine.apply_divine_strike_effect(bm, cl, t, True, r)
        return _amount(r, "divine strike")
    _bounds("Divine Strike", trial, 2, 16, 8)        # L7: 1d8 → 2d8
    print("✅ test_divine_strike_crit passed")


def _raging_barbarian(subclass):
    def setup(seed):
        bm = setup_battle_map(); engine = setup_combat_engine()
        atk = add_agent_to_battle(engine, bm, create_test_agent("Barb", 5, 5))
        tgt = add_agent_to_battle(engine, bm, create_test_agent("Tgt", 6, 5), ac=1, hp=500)
        s = engine.get_agent_stats(bm, atk)
        s.set_class_level(rpg.CharacterClass.Barbarian, 4)
        s.barbarian_subclass = subclass
        s.initialize_class_resources(rpg.CharacterClass.Barbarian, 4)
        s.crit_threshold = 2
        engine.set_agent_stats(bm, atk, s)
        engine.set_agent_weapons(bm, atk, [TR._weapon(), rpg.Weapon(), rpg.Weapon()])
        c = engine.get_agent_conditions(bm, atk); c.raging = True
        c.reckless_attack = True   # Frenzy (2024) needs Reckless Attack this turn; harmless for Divine Fury
        engine.set_agent_conditions(bm, atk, c)
        engine.reseed(seed)
        return _land_crit(engine, bm, atk, tgt)
    return setup


def test_divine_fury_crit():
    hit = _raging_barbarian(rpg.BarbianSubclass.Zealot)
    _bounds("Divine Fury", lambda seed: _amount(hit(seed), "divine fury"), 2 + 2, 12 + 2, 6 + 2)  # (1d6→2d6) + 2
    print("✅ test_divine_fury_crit passed")


def test_frenzy_crit():
    hit = _raging_barbarian(rpg.BarbianSubclass.Berserker)
    _bounds("Frenzy", lambda seed: _amount(hit(seed), "frenzy"), 4, 24, 12)  # Rage +2: 2d6 → 4d6
    print("✅ test_frenzy_crit passed")


def test_surprise_attack_crit():
    def trial(seed):
        bm, engine, a, t = TMS._scene()
        _force_crit(engine, bm, a)
        engine.reseed(seed)
        return _amount(_land_crit(engine, bm, a, t), "Surprise Attack")
    _bounds("Surprise Attack", trial, 4, 24, 12)     # 2d6 → 4d6
    print("✅ test_surprise_attack_crit passed")


def test_giant_ancestry_crit():
    def trial(seed):
        bm, engine, g, t, _ = TG._scene(ancestry="Fire")
        _force_crit(engine, bm, g)
        engine.reseed(seed)
        r = _land_crit(engine, bm, g, t)
        assert engine.apply_giant_ancestry_on_hit(bm, g, r)
        return _amount(r, "fire's burn")
    _bounds("Fire's Burn", trial, 2, 20, 10)         # 1d10 → 2d10
    print("✅ test_giant_ancestry_crit passed")


# ── BT2.0: the automatic crit (Paralyzed / Unconscious, within 5 ft) keeps the riders ─────────

def test_auto_crit_keeps_riders():
    """A melee hit on a Paralyzed target is a crit decided before the riders run: Hunter's Mark
    (die size 1) doubles to exactly 2, and the target loses everything the breakdown shows."""
    bm, engine, a, t, _ = TR._fresh()
    TR._set_mark(engine, bm, a, t, dice=1, die=1, dtype=FORCE)
    c = engine.get_agent_conditions(bm, t)
    c.paralyzed = True
    engine.set_agent_conditions(bm, t, c)
    for _ in range(20):
        hp0 = engine.get_agent_stats(bm, t).hp_cur
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        ac = engine.get_agent_conditions(bm, a)
        ac.action_used = False
        engine.set_agent_conditions(bm, a, ac)
        if r.hit:
            break
    else:
        raise AssertionError("never hit")
    assert r.critical, "a melee hit on a Paralyzed target is a crit"
    assert _amount(r, "hunter's mark") == 2, r.damage_breakdown
    assert r.total_damage == sum(amt for _, amt in r.damage_breakdown), r.damage_breakdown
    lost = hp0 - engine.get_agent_stats(bm, t).hp_cur
    assert lost == r.total_damage, f"target lost {lost}, attack dealt {r.total_damage}"
    print("✅ test_auto_crit_keeps_riders passed")


def test_lifedrinker_crit():
    """Lifedrinker's 1d6 is part of the hit: 2d6 on a crit (forced, and on a Paralyzed target)."""
    def trial(seed):
        bm, engine, a, t = TW._lifedrinker_setup()
        _force_crit(engine, bm, a)
        engine.reseed(seed)
        r = _land_crit(engine, bm, a, t)
        engine.apply_lifedrinker_effect(bm, a, t, int(rpg.MagicDamage.Necrotic), False, r)
        return _amount(r, "lifedrinker")
    _bounds("Lifedrinker", trial, 2, 12, 6)

    def paralyzed(seed):
        bm, engine, a, t = TW._lifedrinker_setup()
        c = engine.get_agent_conditions(bm, t)
        c.paralyzed = True
        engine.set_agent_conditions(bm, t, c)
        engine.reseed(seed)
        r = TW._hit(engine, bm, a, t)
        assert r.critical, "a melee hit on a Paralyzed target is a crit"
        engine.apply_lifedrinker_effect(bm, a, t, int(rpg.MagicDamage.Necrotic), False, r)
        return _amount(r, "lifedrinker")
    _bounds("Lifedrinker (Paralyzed)", paralyzed, 2, 12, 6)
    print("✅ test_lifedrinker_crit passed")


if __name__ == "__main__":
    test_hunters_mark_crit()
    test_create_thrall_crit()
    test_bestial_fury_crit()
    test_gloom_dreadful_strike_crit()
    test_fey_dreadful_strikes_crit()
    test_psionic_strike_crit()
    test_feinting_attack_crit()
    test_riposte_crit()
    test_arcane_shot_crit()
    test_colossus_slayer_crit()
    test_brutal_strike_crit()
    test_hand_of_harm_crit()
    test_divine_strike_crit()
    test_divine_fury_crit()
    test_frenzy_crit()
    test_surprise_attack_crit()
    test_giant_ancestry_crit()
    test_auto_crit_keeps_riders()
    test_lifedrinker_crit()
    print("\n✅ All crit-rider tests passed!")
