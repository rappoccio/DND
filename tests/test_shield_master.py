#!/usr/bin/env python3
"""
GF4 (plans/ADDRESSING_OPEN_ITEMS.md D3, D4): Shield Master, 2024 PHB.

  · Shield Bash — a melee-weapon hit on a creature within 5 ft, in the Attack action, with a
    Shield held, once per turn: STR save (DC 8 + STR mod + PB) or pushed 5 ft / knocked Prone.
  · Interpose Shield — a successful DEX save against a half-on-success effect, Shield held,
    reaction available: no damage, reaction spent. Automatic.
  · rules::dexSaveForHalf carries Rogue Evasion too; Evasion wins over Interpose. Evasion is
    checked at all four sites the helper replaced: a single/multi-target save spell, an area
    spell (one shared roll), a one-shot zone effect (death burst), and Elemental Burst.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle
from test_feats import _place, _arm, _mk_weapon, _target
from test_reaction_feats import _shield
from test_death_burst import _make_burster, _arm_burst, _victim, _kill
from test_monk import _burst_battle, _LIGHTNING


# ─────────────────────────────────────────────────────────────────────────────
#  Shield Bash
# ─────────────────────────────────────────────────────────────────────────────

def _bash_setup(shield=True, feat=True, strv=30, prof=6, tgt_str=1, tgt_col=6):
    """Shield Master fighter at (5,5) with a Longsword (+ Shield); a target at (tgt_col,5).
    STR 30 + PB 6 → DC 24 against a STR 1 target: the bash always lands."""
    bm = setup_battle_map(); engine = setup_combat_engine()
    a = _place(engine, bm, "Fighter", 5, 5)
    t = _place(engine, bm, "Target", tgt_col, 5)
    weapons = [_mk_weapon("Longsword")] + ([_shield()] if shield else [])
    _arm(engine, bm, a, weapons, feats=["Shield Master"] if feat else [], strv=strv, prof=prof)
    _target(engine, bm, t)
    s = engine.get_agent_stats(bm, t); s.str = tgt_str; engine.set_agent_stats(bm, t, s)
    engine.begin_turn(bm, a)
    return bm, engine, a, t


def _hit(engine, bm, a, t, slot="action", opportunity=False, tries=40):
    for _ in range(tries):
        act = rpg.Attack(a, t, 0)
        act.attack_slot = slot
        act.opportunity = opportunity
        r = engine.execute_action(bm, act)
        if r.hit:
            return r
    raise AssertionError("attack never landed")


def _origin(bm, idx):
    o = bm.placed_agents[idx].origin
    return (o.col, o.row)


def test_shield_bash_push():
    bm, engine, a, t = _bash_setup()
    _hit(engine, bm, a, t)
    c = engine.get_agent_conditions(bm, a)
    assert c.shield_bash_available and c.shield_bash_target == t, "a qualifying hit offers Shield Bash"
    res = engine.apply_shield_bash(bm, a, t, False)
    assert res.valid and not res.saved and res.save_dc == 8 + 10 + 6, f"DC 24, failed save ({res.save_dc})"
    assert res.pushed_ft == 5 and _origin(bm, t) == (7, 5), f"pushed 5 ft away ({res.pushed_ft}, {_origin(bm, t)})"
    assert not engine.get_agent_conditions(bm, t).prone
    print("✅ test_shield_bash_push passed")


def test_shield_bash_prone():
    bm, engine, a, t = _bash_setup()
    _hit(engine, bm, a, t)
    res = engine.apply_shield_bash(bm, a, t, True)
    assert res.valid and res.knocked_prone and engine.get_agent_conditions(bm, t).prone, "knocked Prone"
    assert _origin(bm, t) == (6, 5), "Prone does not move the target"
    print("✅ test_shield_bash_prone passed")


def test_shield_bash_save_succeeds():
    bm, engine, a, t = _bash_setup(strv=1, prof=2, tgt_str=30)   # DC 5 vs STR +10: always saves
    _hit(engine, bm, a, t)
    res = engine.apply_shield_bash(bm, a, t, True)
    assert res.valid and res.saved and not res.knocked_prone and res.pushed_ft == 0
    assert not engine.get_agent_conditions(bm, t).prone
    assert engine.get_agent_conditions(bm, a).shield_bash_used, "a saved bash still spends the turn's use"
    print("✅ test_shield_bash_save_succeeds passed")


def test_shield_bash_once_per_turn():
    bm, engine, a, t = _bash_setup()
    _hit(engine, bm, a, t)
    assert engine.apply_shield_bash(bm, a, t, True).valid
    _hit(engine, bm, a, t)
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "once per turn"
    assert not engine.apply_shield_bash(bm, a, t, True).valid
    engine.end_turn(bm, a)
    engine.begin_turn(bm, a)
    _hit(engine, bm, a, t)
    assert engine.get_agent_conditions(bm, a).shield_bash_available, "a new turn offers it again"
    print("✅ test_shield_bash_once_per_turn passed")


def test_shield_bash_skip_does_not_ride_later_swing():
    """An unanswered offer is replaced by the next attack's own eligibility."""
    bm, engine, a, t = _bash_setup()
    _hit(engine, bm, a, t)
    assert engine.get_agent_conditions(bm, a).shield_bash_available
    _hit(engine, bm, a, t, slot="bonus")
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "the bonus-action swing clears it"
    print("✅ test_shield_bash_skip_does_not_ride_later_swing passed")


def test_shield_bash_not_offered():
    bm, engine, a, t = _bash_setup(shield=False)
    _hit(engine, bm, a, t)
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "no Shield → nothing"
    assert not engine.apply_shield_bash(bm, a, t, True).valid

    bm, engine, a, t = _bash_setup(feat=False)
    _hit(engine, bm, a, t)
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "no feat → nothing"

    bm, engine, a, t = _bash_setup()
    _hit(engine, bm, a, t, slot="bonus")
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "Bonus Action attack → nothing"

    bm, engine, a, t = _bash_setup()
    _hit(engine, bm, a, t, opportunity=True)
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "Opportunity Attack → nothing"

    # A reach weapon at 10 ft: not within 5 ft.
    bm, engine, a, t = _bash_setup(tgt_col=7)
    ws = engine.get_agent_weapons(bm, a)
    ws[0].reach_ft = 10; ws[0].range_short_feet = 10; ws[0].range_long_feet = 10
    engine.set_agent_weapons(bm, a, ws)
    _hit(engine, bm, a, t)
    assert not engine.get_agent_conditions(bm, a).shield_bash_available, "target 10 ft away → nothing"
    print("✅ test_shield_bash_not_offered passed")


# ─────────────────────────────────────────────────────────────────────────────
#  Interpose Shield + Evasion through a save spell (the per-target branch)
# ─────────────────────────────────────────────────────────────────────────────

def _defender(engine, bm, idx, *, dex, shield=True, feat=True, rogue=0):
    s = engine.get_agent_stats(bm, idx)
    if rogue:
        s.set_class_level(rpg.CharacterClass.Rogue, rogue)
        s.initialize_class_resources(rpg.CharacterClass.Rogue, rogue)
    else:
        s.character_class = rpg.CharacterClass.Fighter
    if feat:
        s.add_feat("Shield Master")
    s.dex = dex
    s.hp_max = 100; s.hp_cur = 100
    engine.set_agent_stats(bm, idx, s)
    engine.set_agent_weapons(bm, idx, [_mk_weapon("Longsword")] + ([_shield()] if shield else []))


def _caster(engine, bm, idx, *, high_dc):
    """INT 8 / PB 2 → DC 9 (DEX 30 always saves); INT 30 / PB 6 → DC 24 (DEX 1 always fails)."""
    cs = engine.get_agent_stats(bm, idx)
    cs.set_class_level(rpg.CharacterClass.Wizard, 1)
    cs.intel = 30 if high_dc else 8
    cs.prof_bonus = 6 if high_dc else 2
    cs.spellcasting_ability = 3
    cs.can_cast_spell = True
    engine.set_agent_stats(bm, idx, cs)


def _dex_spell(*, geometry=rpg.SpellGeometry.Multiple, cantrip=False):
    """DEX save, 10 Force (10d1: deterministic), half on a success."""
    sp = rpg.Spell()
    sp.name = "Test Burst"
    sp.level = 0 if cantrip else 1
    sp.type = rpg.SpellType.Harm
    sp.attack_type = rpg.SpellAttack.Save
    sp.save_ability = rpg.SaveAbility.Dexterity
    sp.geometry = geometry
    sp.num_targets = 1
    sp.radius = 5
    sp.range = 60
    if cantrip:
        sp.cantrip_dice_per_tier = 1
    d = rpg.MagicDamageRoll()
    d.type = rpg.MagicDamage.Force
    d.num_dice = 10
    d.die_size = 1
    sp.magic_damage_rolls = [d]
    return sp


def _cast_at(defender_kw, *, high_dc=False, reaction_used=False, spell=None, area=False):
    """Cast the test spell at one defender; return (damage taken, defender reaction_used)."""
    bm = setup_battle_map(); engine = setup_combat_engine()
    c = add_agent_to_battle(engine, bm, create_test_agent("Caster", 2, 2))
    d = add_agent_to_battle(engine, bm, create_test_agent("Defender", 8, 8))
    _caster(engine, bm, c, high_dc=high_dc)
    _defender(engine, bm, d, **defender_kw)
    if reaction_used:
        dc = engine.get_agent_conditions(bm, d); dc.reaction_used = True
        engine.set_agent_conditions(bm, d, dc)
    engine.set_agent_spells(bm, c, [spell or _dex_spell(
        geometry=rpg.SpellGeometry.Sphere if area else rpg.SpellGeometry.Multiple)])
    act = rpg.SpellAction()
    act.caster_idx = c
    act.spell_idx = 0
    if area:
        act.aoe_col, act.aoe_row = 8, 8
    else:
        act.target_indices = [d]
    engine.execute_spell(bm, act)
    return 100 - engine.get_agent_stats(bm, d).hp_cur, engine.get_agent_conditions(bm, d).reaction_used


def test_interpose_on_successful_save():
    for area in (False, True):
        dmg, used = _cast_at(dict(dex=30), area=area)
        assert dmg == 0 and used, f"Interpose: success → 0 and the reaction is spent (area={area}: {dmg}, {used})"
    print("✅ test_interpose_on_successful_save passed")


def test_interpose_not_on_failure_or_without_reaction_or_shield():
    dmg, used = _cast_at(dict(dex=1), high_dc=True)
    assert dmg == 10 and not used, f"a failed save: full damage, no reaction ({dmg}, {used})"
    dmg, used = _cast_at(dict(dex=30), reaction_used=True)
    assert dmg == 5, f"no reaction left → the ordinary half ({dmg})"
    dmg, used = _cast_at(dict(dex=30, shield=False))
    assert dmg == 5 and not used, f"no Shield held → the ordinary half ({dmg}, {used})"
    dmg, used = _cast_at(dict(dex=30, feat=False))
    assert dmg == 5 and not used, f"no feat → the ordinary half ({dmg}, {used})"
    print("✅ test_interpose_not_on_failure_or_without_reaction_or_shield passed")


def test_interpose_not_spent_on_save_cantrip():
    """A save cantrip already deals nothing on a success: the reaction is kept."""
    dmg, used = _cast_at(dict(dex=30), spell=_dex_spell(cantrip=True))
    assert dmg == 0 and not used, f"cantrip success: 0 damage, reaction kept ({dmg}, {used})"
    print("✅ test_interpose_not_spent_on_save_cantrip passed")


def test_evasion_wins_over_interpose():
    dmg, used = _cast_at(dict(dex=30, rogue=7))
    assert dmg == 0 and not used, f"Evasion takes it for free; the reaction is kept ({dmg}, {used})"
    print("✅ test_evasion_wins_over_interpose passed")


def test_evasion_spell_sites_unchanged():
    for area in (False, True):
        dmg, _ = _cast_at(dict(dex=30, rogue=7, feat=False, shield=False), area=area)
        assert dmg == 0, f"Evasion success → 0 (area={area}: {dmg})"
        dmg, _ = _cast_at(dict(dex=1, rogue=7, feat=False, shield=False), high_dc=True, area=area)
        assert dmg == 5, f"Evasion failure → half (area={area}: {dmg})"
        dmg, _ = _cast_at(dict(dex=1, rogue=6, feat=False, shield=False), high_dc=True, area=area)
        assert dmg == 10, f"Rogue 6, no Evasion: failure → full (area={area}: {dmg})"
    print("✅ test_evasion_spell_sites_unchanged passed")


# ─────────────────────────────────────────────────────────────────────────────
#  The zone/one-shot effect site (death burst) and Elemental Burst
# ─────────────────────────────────────────────────────────────────────────────

def _burst_damage(*, victim_dex, high_dc, rogue=0, feat=False, shield=False):
    bm = setup_battle_map(); engine = setup_combat_engine()
    # DEX 1 / PB 2 → DC 5 (DEX 30 always saves); DEX 30 / PB 6 → DC 24 (DEX 1 always fails).
    b = _make_burster(engine, bm, 1, 5, dex=30 if high_dc else 1, pb=6 if high_dc else 2)
    v = _victim(engine, bm, 3, 5, dex=victim_dex)
    _arm_burst(engine, bm, b)
    s = engine.get_agent_stats(bm, v)
    if rogue:
        s.set_class_level(rpg.CharacterClass.Rogue, rogue)
    if feat:
        s.add_feat("Shield Master")
    engine.set_agent_stats(bm, v, s)
    if shield:
        engine.set_agent_weapons(bm, v, [_mk_weapon("Longsword"), _shield()])
    _kill(engine, bm, b)
    return 300 - engine.get_agent_stats(bm, v).hp_cur, engine.get_agent_conditions(bm, v).reaction_used


def test_death_burst_site():
    dmg, _ = _burst_damage(victim_dex=30, high_dc=False, rogue=7)
    assert dmg == 0, f"Evasion success → 0 ({dmg})"
    dmg, _ = _burst_damage(victim_dex=1, high_dc=True, rogue=7)
    assert 9 <= dmg <= 54, f"Evasion failure → half of 18d6 ({dmg})"
    dmg, _ = _burst_damage(victim_dex=30, high_dc=False)
    assert 9 <= dmg <= 54, f"plain success → half ({dmg})"
    dmg, used = _burst_damage(victim_dex=30, high_dc=False, feat=True, shield=True)
    assert dmg == 0 and used, f"Interpose success → 0, reaction spent ({dmg}, {used})"
    print("✅ test_death_burst_site passed")


def _elemental_burst(*, enemy_dex, wis, rogue=0, feat=False, shield=False):
    bm, engine, mon, enemy, ally = _burst_battle(6, wis=wis)
    s = engine.get_agent_stats(bm, enemy)
    s.dex = enemy_dex
    if rogue:
        s.set_class_level(rpg.CharacterClass.Rogue, rogue)
    if feat:
        s.add_feat("Shield Master")
    engine.set_agent_stats(bm, enemy, s)
    if shield:
        engine.set_agent_weapons(bm, enemy, [_mk_weapon("Longsword"), _shield()])
    hp = engine.get_agent_stats(bm, enemy).hp_cur
    assert engine.elemental_burst(bm, mon, 8, 5, _LIGHTNING)
    return hp - engine.get_agent_stats(bm, enemy).hp_cur, engine.get_agent_conditions(bm, enemy).reaction_used


def test_elemental_burst_site():
    # WIS 1 → DC 8 + 3 - 5 = 6: DEX 30 always saves. WIS 30 → DC 21: DEX 1 always fails, even with a Rogue's save proficiency.
    dmg, _ = _elemental_burst(enemy_dex=30, wis=1, rogue=7)
    assert dmg == 0, f"Evasion success → 0 ({dmg})"
    dmg, _ = _elemental_burst(enemy_dex=1, wis=30, rogue=7)
    assert 1 <= dmg <= 8, f"Evasion failure → half of 2d8 ({dmg})"
    dmg, _ = _elemental_burst(enemy_dex=30, wis=1)
    assert 1 <= dmg <= 8, f"plain success → half ({dmg})"
    dmg, used = _elemental_burst(enemy_dex=30, wis=1, feat=True, shield=True)
    assert dmg == 0 and used, f"Interpose success → 0, reaction spent ({dmg}, {used})"
    print("✅ test_elemental_burst_site passed")


def main():
    print("Running GF4 Shield Master tests...\n")
    test_shield_bash_push()
    test_shield_bash_prone()
    test_shield_bash_save_succeeds()
    test_shield_bash_once_per_turn()
    test_shield_bash_skip_does_not_ride_later_swing()
    test_shield_bash_not_offered()
    test_interpose_on_successful_save()
    test_interpose_not_on_failure_or_without_reaction_or_shield()
    test_interpose_not_spent_on_save_cantrip()
    test_evasion_wins_over_interpose()
    test_evasion_spell_sites_unchanged()
    test_death_burst_site()
    test_elemental_burst_site()
    print("\n✅ All GF4 Shield Master tests passed!")


if __name__ == "__main__":
    main()
