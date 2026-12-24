#!/usr/bin/env python3
"""WIN_PROB_PLAN W8c (F4): the target of an automated single-target control spell.

Level 4 (npcPlanControlCast) and the band draw (arena._band_candidate) aim a single-target save
spell at the enemy maximizing P(fail) x its damage per round (npcControlTargetValue), ties to the
lowest HP. A target with Legendary Resistance left counts as a certain save. npcDamagePerRound is
the better of the creature's weapon turn and its best damage spell, averaged over its enemies.
"""
import sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
import arena
from test_helpers import create_melee_weapon
from test_npc_macro_actions import _board, _add, _drive, K, S
from test_npc_automation import _automate, _control_spell


def _save_hold():
    """Hold Person (Single, cantrip-level so it is always castable) with a real WIS save."""
    sp = _control_spell("Hold Person", rpg.SpellGeometry.Single, "Paralyzed")
    sp.attack_type = rpg.SpellAttack.Save
    sp.save_ability = rpg.SaveAbility.SaveWis
    c = sp.conditions[0]
    c.requires_save = True
    sp.conditions = [c]
    return sp


def _arm(engine, bm, idx, dice, count, attacks=1, wis=10):
    w = create_melee_weapon()
    w.damage_dice = dice
    w.damage_dice_count = count
    w.range_short_feet = 5
    w.range_long_feet = 5
    engine.set_agent_weapons(bm, idx, [w, rpg.Weapon(), rpg.Weapon()])
    s = engine.get_agent_stats(bm, idx)
    s.num_attacks = attacks
    s.wis = wis
    engine.set_agent_stats(bm, idx, s)


def _scene(lr=False, twin=False):
    """A caster at (1,1); a Sage (dagger, WIS 20) close at (3,1); a Brute (2 x 2d6, WIS 6) at (6,1);
    optionally the Brute's Twin, hurt, at (1,4)."""
    bm, engine = _board()
    mage = _add(bm, engine, "Mage", 1, 1, 1, hp=40)
    sage = _add(bm, engine, "Sage", 3, 1, 2, hp=20)
    brute = _add(bm, engine, "Brute", 6, 1, 2, hp=60)
    tw = _add(bm, engine, "Twin", 1, 4, 2, hp=30) if twin else None
    for i in (sage, brute, tw):
        if i is not None:
            s = engine.get_agent_stats(bm, i); s.is_npc = True; engine.set_agent_stats(bm, i, s)
    _arm(engine, bm, sage, 4, 1, wis=20)
    _arm(engine, bm, brute, 6, 2, attacks=2, wis=6)
    if twin:
        _arm(engine, bm, tw, 6, 2, attacks=2, wis=6)
    if lr:
        s = engine.get_agent_stats(bm, brute)
        s.legendary_resistance_max = 3
        s.legendary_resistance_current = 1
        engine.set_agent_stats(bm, brute, s)
    s = engine.get_agent_stats(bm, mage); s.wis = 16; s.prof_bonus = 3; engine.set_agent_stats(bm, mage, s)
    engine.set_agent_spells(bm, mage, [_save_hold()])
    if twin:
        return bm, engine, mage, sage, brute, tw
    return bm, engine, mage, sage, brute


def _level4_target(bm, engine, mage):
    _automate(bm, mage, S.PreferControl)
    bm.set_agent_npc_automation_difficulty(mage, 4)
    calls = []
    engine.set_render_attack_hook(lambda a, t: calls.append((a, t)))
    engine.begin_turn(bm, mage)
    _drive(engine, bm, mage, lambda: engine.run_npc_turn(bm, mage))
    hit = [t for a, t in calls if a == mage]
    assert hit, "the control spell was cast"
    return hit[0]


def _band_target(bm, engine, mage):
    acts = engine.available_macro_actions(bm, mage)
    cands = [i for i, a in enumerate(acts) if a.kind == K.Control and a.legal]
    assert len(cands) >= 2, [(a.kind, a.target_agent) for a in acts]
    direct = (rpg.SpellGeometry.Single, rpg.SpellGeometry.Multiple)
    return int(acts[arena._band_candidate(engine, bm, mage, acts, cands, direct)].target_agent)


def test_damage_per_round():
    bm, engine, mage, sage, brute = _scene()
    d_sage, d_brute = engine.npc_damage_per_round(bm, sage), engine.npc_damage_per_round(bm, brute)
    assert 0 < d_sage < d_brute, (d_sage, d_brute)
    # Brute: two swings of 2d6 (avg 7) vs AC 10: p_hit 0.55, crit adds 7 more 5% of the time.
    assert abs(d_brute - 2 * (0.55 * 7 + 0.05 * 7)) < 1e-6, d_brute
    c = engine.get_agent_conditions(bm, brute); c.paralyzed = True; engine.set_agent_conditions(bm, brute, c)
    assert engine.npc_damage_per_round(bm, brute) == 0.0, "a creature that can't act denies nothing"
    print("✅ test_damage_per_round passed")


def test_control_value_and_legendary_resistance():
    bm, engine, mage, sage, brute = _scene()
    sp = _save_hold()
    v_sage = engine.npc_control_target_value(bm, mage, sage, sp)
    v_brute = engine.npc_control_target_value(bm, mage, brute, sp)
    assert v_brute > v_sage > 0, (v_sage, v_brute)
    p_fail = 1.0 - engine.npc_save_chance(bm, mage, brute, sp)
    assert abs(v_brute - p_fail * engine.npc_damage_per_round(bm, brute)) < 1e-9
    bm, engine, mage, sage, brute = _scene(lr=True)
    assert engine.npc_control_target_value(bm, mage, brute, sp) == 0.0, "Legendary Resistance left: a sure save"
    print("✅ test_control_value_and_legendary_resistance passed")


def test_level4_targets_the_dangerous_weak_saver():
    bm, engine, mage, sage, brute = _scene()
    assert _level4_target(bm, engine, mage) == brute, "not the nearest (Sage): the Brute denies more"
    bm, engine, mage, sage, brute = _scene(lr=True)
    assert _level4_target(bm, engine, mage) == sage, "the Brute's Legendary Resistance makes it a sure save"
    print("✅ test_level4_targets_the_dangerous_weak_saver passed")


def test_band_targets_the_dangerous_weak_saver():
    bm, engine, mage, sage, brute = _scene()
    assert _band_target(bm, engine, mage) == brute
    bm, engine, mage, sage, brute = _scene(lr=True)
    assert _band_target(bm, engine, mage) == sage, "not the most HP left: the Brute would resist"
    print("✅ test_band_targets_the_dangerous_weak_saver passed")


def test_ties_go_to_lowest_hp():
    """Two identical Brutes: the one with less HP left is the target, in Level 4 and the band."""
    for pick in (_level4_target, _band_target):
        bm, engine, mage, sage, brute, twin = _scene(twin=True)
        sp = _save_hold()
        assert abs(engine.npc_control_target_value(bm, mage, twin, sp)
                   - engine.npc_control_target_value(bm, mage, brute, sp)) < 1e-9
        assert pick(bm, engine, mage) == twin, pick.__name__
    print("✅ test_ties_go_to_lowest_hp passed")


if __name__ == "__main__":
    tests = [v for k, v in list(globals().items()) if k.startswith("test_") and callable(v)]
    for t in tests:
        t()
    print(f"\nAll {len(tests)} control-target tests passed.")
