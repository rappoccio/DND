#!/usr/bin/env python3
"""
Spell Tiers 6–7, step T7.1 (plans/SPELL_IMPLEMENTATION_PLAN.md): the save and HP-gate spells.

  - Synaptic Static     : INT save, 8d6 Psychic; a failure muddles the target (-1d6 to attack
                          rolls, ability checks and concentration saves), INT save ends it.
  - Psychic Scream      : up to ten targets, INT save, 14d6 Psychic and Stunned; INT 2 or lower
                          is unaffected (min_target_int).
  - Wail of the Banshee : up to ten targets that can hear; 50 HP or fewer dies, others CON save
                          for 12d10 Psychic and Deafened (requires_hearing, instant_kill_threshold).
  - Detonate            : CON save on the target, then a 60-ft DEX-save burst around it
                          (burst_radius_ft / burst_save_ability).
  - Power Word Pain     : 6d8 Force always; at 100 HP or fewer the target is Pained (S4): Charmed,
                          Speed at most 10 ft, Disadvantage bar CON saves, CON save before casting.

Every spell is loaded straight from spells.json through helpers._dict_to_spell, so this also
checks the new fields' JSON parsing and bindings.
"""

import sys
import os
import json

GUI_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
sys.path.insert(0, GUI_DIR)

import rpg_battle_map as rpg
from helpers import _dict_to_spell, _spell_to_dict
from test_helpers import (setup_battle_map, setup_combat_engine, create_test_agent,
                          add_agent_to_battle)

TEAM = 1
ENEMY = 2

with open(os.path.join(GUI_DIR, "spells.json")) as _f:
    ALL_SPELLS = {s["name"]: s for s in json.load(_f)}


def _spell(name):
    return _dict_to_spell(ALL_SPELLS[name])


def _place(engine, bm, name, col, row, faction=TEAM, hp=10, **abilities):
    idx = add_agent_to_battle(engine, bm, create_test_agent(name, col, row), hp=hp, **abilities)
    bm.set_agent_faction(idx, faction)
    return idx


def _make_caster(engine, bm, idx, cha=30):
    """A CHA caster with DC 8 + 2 + 10 = 20 at CHA 30: an INT/CON 1-3 target can't make it."""
    s = engine.get_agent_stats(bm, idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 5  # CHA
    s.cha = cha
    s.prof_bonus = 2
    engine.set_agent_stats(bm, idx, s)


def _cast(engine, bm, caster, spell, targets=(), aoe=None):
    engine.set_agent_spells(bm, caster, [spell])
    action = rpg.SpellAction()
    action.caster_idx = caster
    action.spell_idx = 0
    action.slot_level = spell.level
    action.target_indices = list(targets)
    if aoe is not None:
        action.aoe_col, action.aoe_row = aoe
    return engine.execute_spell(bm, action)


def _hp(engine, bm, idx):
    return engine.get_agent_stats(bm, idx).hp_cur


def _conds_named(engine, idx, name):
    return [c for c in engine.active_agent_conditions
            if c.agent_idx == idx and c.condition_name == name]


# ── Data round-trip ──────────────────────────────────────────────────────────

def test_new_fields_round_trip():
    """The T7.1 Spell fields survive spells.json → Spell → dict → Spell."""
    for name, field, want in [("Psychic Scream", "min_target_int", 3),
                              ("Wail of the Banshee", "requires_hearing", True),
                              ("Detonate", "burst_radius_ft", 60)]:
        s = _spell(name)
        assert getattr(s, field) == want, f"{name}.{field} = {getattr(s, field)}, want {want}"
        back = _dict_to_spell(_spell_to_dict(s))
        assert getattr(back, field) == want, f"{name}.{field} lost in the save round-trip"
    d = _spell("Detonate")
    assert d.burst_save_ability == rpg.SaveAbility.SaveDex
    assert _dict_to_spell(_spell_to_dict(d)).burst_save_ability == rpg.SaveAbility.SaveDex
    pwp = _spell("Power Word Pain")
    assert not pwp.conditions[0].requires_save, "Power Word Pain has no initial save"
    print("✅ test_new_fields_round_trip passed")


# ── Synaptic Static ──────────────────────────────────────────────────────────

def test_synaptic_static_damages_and_muddles():
    """A failed INT save: 8d6 Psychic and the muddled flag; removing the condition clears it."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 5, 5, hp=60)
    victim = _place(engine, bm, "Ogre", 9, 5, faction=ENEMY, hp=100, intel=1)
    _make_caster(engine, bm, caster)

    _cast(engine, bm, caster, _spell("Synaptic Static"), aoe=(9, 5))

    assert 100 - 48 <= _hp(engine, bm, victim) <= 100 - 8, f"8d6 expected, hp {_hp(engine, bm, victim)}"
    assert engine.get_agent_stats(bm, victim).synaptic_static, "a failed save muddles the target"
    conds = _conds_named(engine, victim, "SynapticStatic")
    assert len(conds) == 1 and conds[0].save_at_end_of_turn, "INT save at the end of each turn"
    assert conds[0].save_ability == rpg.SaveAbility.SaveInt
    engine.remove_agent_condition(bm, conds[0].condition_id)
    assert not engine.get_agent_stats(bm, victim).synaptic_static, "the flag ends with the condition"
    print("✅ test_synaptic_static_damages_and_muddles passed")


def test_synaptic_static_penalizes_concentration():
    """A muddled creature subtracts 1d6 from its concentration save."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    idx = _place(engine, bm, "Cleric", 5, 5, hp=50)
    s = engine.get_agent_stats(bm, idx)
    s.synaptic_static = True
    engine.set_agent_stats(bm, idx, s)
    for _ in range(5):
        c = engine.get_agent_conditions(bm, idx)
        c.concentrating = True
        c.concentrating_on = "Bless"
        engine.set_agent_conditions(bm, idx, c)
        r = engine.concentration_save(bm, idx, 0)
        assert -6 <= r.con_mod <= -1, f"CON 10, no proficiency, -1d6: got {r.con_mod}"
    print("✅ test_synaptic_static_penalizes_concentration passed")


# ── Psychic Scream ───────────────────────────────────────────────────────────

def test_psychic_scream_stuns_and_skips_low_int():
    """INT 3+ targets take 14d6 and are Stunned on a failure; INT 2 or lower is unaffected."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Bard", 5, 5)
    smart = _place(engine, bm, "Cultist", 7, 5, faction=ENEMY, hp=200, intel=3)
    beast = _place(engine, bm, "Wolf", 7, 6, faction=ENEMY, hp=200, intel=2)
    _make_caster(engine, bm, caster)

    spell = _spell("Psychic Scream")
    assert spell.num_targets == 10
    _cast(engine, bm, caster, spell, targets=[smart, beast])

    assert 200 - 84 <= _hp(engine, bm, smart) <= 200 - 14, f"14d6 expected, hp {_hp(engine, bm, smart)}"
    assert engine.get_agent_conditions(bm, smart).stunned, "a failed save Stuns"
    stun = _conds_named(engine, smart, "Stunned")
    assert stun and stun[0].save_at_end_of_turn and stun[0].save_ability == rpg.SaveAbility.SaveInt
    assert _hp(engine, bm, beast) == 200, "INT 2 is unaffected"
    assert not engine.get_agent_conditions(bm, beast).stunned
    print("✅ test_psychic_scream_stuns_and_skips_low_int passed")


# ── Wail of the Banshee ──────────────────────────────────────────────────────

def test_wail_of_the_banshee():
    """50 HP or fewer dies; a deaf creature is unaffected; the rest take 12d10 and are Deafened."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Bard", 5, 5)
    weak = _place(engine, bm, "Goblin", 7, 5, faction=ENEMY, hp=50)
    deaf = _place(engine, bm, "Ogre", 7, 6, faction=ENEMY, hp=40)
    tough = _place(engine, bm, "Giant", 7, 4, faction=ENEMY, hp=200, con=1)
    c = engine.get_agent_conditions(bm, deaf)
    c.deafened = True
    engine.set_agent_conditions(bm, deaf, c)
    _make_caster(engine, bm, caster)

    _cast(engine, bm, caster, _spell("Wail of the Banshee"), targets=[weak, deaf, tough])

    assert _hp(engine, bm, weak) == 0 and engine.get_agent_conditions(bm, weak).dead, \
        "50 HP or fewer dies outright"
    assert not _conds_named(engine, weak, "Deafened"), "a creature killed outright takes no rider"
    assert _hp(engine, bm, deaf) == 40, "a creature that can't hear is unaffected"
    assert 200 - 120 <= _hp(engine, bm, tough) <= 200 - 12, f"12d10 expected, hp {_hp(engine, bm, tough)}"
    assert engine.get_agent_conditions(bm, tough).deafened, "a failed CON save Deafens"
    print("✅ test_wail_of_the_banshee passed")


# ── Detonate ─────────────────────────────────────────────────────────────────

def test_detonate_burst():
    """The target takes 10d10 Fire, then every other creature within 60 ft makes a DEX save."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 5, 5, hp=300)
    target = _place(engine, bm, "Cultist", 7, 5, faction=ENEMY, hp=5, con=1)
    near = _place(engine, bm, "Knight", 8, 5, faction=ENEMY, hp=300, dex=1)
    far_col = 7 + 13   # 65 ft from the target
    far = None
    if far_col < bm.grid_cols:
        far = _place(engine, bm, "Scout", far_col, 5, faction=ENEMY, hp=300)
    _make_caster(engine, bm, caster)

    r = _cast(engine, bm, caster, _spell("Detonate"), targets=[target])

    assert _hp(engine, bm, target) == 0, "10d10 drops a 5 HP target"
    assert _hp(engine, bm, near) < 300, "a creature 5 ft from the target is caught in the burst"
    assert _hp(engine, bm, near) >= 300 - 100
    assert _hp(engine, bm, caster) < 300, "the burst catches every other creature, the caster too"
    if far is not None:
        assert _hp(engine, bm, far) == 300, "a creature 65 ft away is outside the burst"
    burst_rows = [t for t in r.target_results if t.target_idx in (near, caster)]
    assert len(burst_rows) == 2, "each burst creature gets a target_results row"
    print("✅ test_detonate_burst passed")


# ── Power Word Pain ──────────────────────────────────────────────────────────

def test_power_word_pain_pains_and_charms():
    """6d8 Force, then Pained + Charmed by the caster at 100 HP or fewer."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Sorcerer", 5, 5)
    victim = _place(engine, bm, "Knight", 6, 5, faction=ENEMY, hp=60)
    _make_caster(engine, bm, caster)

    _cast(engine, bm, caster, _spell("Power Word Pain"), targets=[victim])

    assert 60 - 48 <= _hp(engine, bm, victim) <= 60 - 6, f"6d8 expected, hp {_hp(engine, bm, victim)}"
    c = engine.get_agent_conditions(bm, victim)
    assert c.pained and c.charmed and c.charmed_by == caster, "Pained brings Charmed by the caster"
    pain = _conds_named(engine, victim, "Pained")
    assert pain and pain[0].save_ability == rpg.SaveAbility.SaveCon and pain[0].save_at_end_of_turn
    # Disadvantage on every save but CON.
    assert engine.curse_save_disadvantage(bm, victim, rpg.SaveAbility.SaveDex)
    assert engine.curse_save_disadvantage(bm, victim, rpg.SaveAbility.SaveWis)
    assert not engine.curse_save_disadvantage(bm, victim, rpg.SaveAbility.SaveCon)
    # Speed at most 10 ft on its turn.
    s = engine.get_agent_stats(bm, victim)
    s.speed_walk = 30
    engine.set_agent_stats(bm, victim, s)
    engine.begin_turn(bm, victim)
    assert engine.get_walk_remaining(victim) <= 10, f"walk {engine.get_walk_remaining(victim)}"
    assert bm.placed_agents[victim].walk_remaining <= 10
    # The pain ends, and the Charmed with it.
    engine.remove_agent_condition(bm, pain[0].condition_id)
    c = engine.get_agent_conditions(bm, victim)
    assert not c.pained and not c.charmed, "ending the pain ends its Charmed"
    print("✅ test_power_word_pain_pains_and_charms passed")


def test_power_word_pain_above_threshold_and_charm_immune():
    """Above 100 HP before the damage, or immune to Charmed: the damage only."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Sorcerer", 5, 5)
    big = _place(engine, bm, "Giant", 6, 5, faction=ENEMY, hp=300)
    # 101 HP: the 6d8 takes it to 100 or below, but the gate reads the HP before the damage.
    edge = _place(engine, bm, "Veteran", 4, 5, faction=ENEMY, hp=101)
    blank = _place(engine, bm, "Mage", 6, 6, faction=ENEMY, hp=40)
    s = engine.get_agent_stats(bm, blank)
    s.immune_charm = True   # Mind Blank
    engine.set_agent_stats(bm, blank, s)
    _make_caster(engine, bm, caster)

    _cast(engine, bm, caster, _spell("Power Word Pain"), targets=[big])
    _cast(engine, bm, caster, _spell("Power Word Pain"), targets=[blank])

    assert _hp(engine, bm, big) < 300 and not engine.get_agent_conditions(bm, big).pained
    _cast(engine, bm, caster, _spell("Power Word Pain"), targets=[edge])
    assert _hp(engine, bm, edge) <= 95, "the 6d8 still lands"
    assert not engine.get_agent_conditions(bm, edge).pained, "101 HP before the damage: no pain"
    assert _hp(engine, bm, blank) < 40, "a charm-immune creature still takes the damage"
    assert not engine.get_agent_conditions(bm, blank).pained
    assert not _conds_named(engine, blank, "Pained")
    print("✅ test_power_word_pain_above_threshold_and_charm_immune passed")


def test_power_word_pain_wastes_a_cast_not_the_slot():
    """A Pained caster that fails its CON save loses the spell and the action, not the slot."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    pc = _place(engine, bm, "Wizard", 5, 5, hp=40, con=1)
    foe = _place(engine, bm, "Orc", 6, 5, faction=ENEMY, hp=40)
    _make_caster(engine, bm, pc)
    s = engine.get_agent_stats(bm, pc)
    s.is_npc = False
    slots = list(s.spell_slots_remaining)
    slots[0] = 2
    s.spell_slots_remaining = slots
    engine.set_agent_stats(bm, pc, s)

    pain = rpg.ActiveAgentCondition()
    pain.agent_idx = pc
    pain.caster_idx = foe
    pain.condition_name = "Pained"
    pain.turns_remaining = 100
    pain.save_ability = rpg.SaveAbility.SaveCon
    pain.save_dc = 30          # CON 1 can't make it
    engine.add_agent_condition(bm, pain)
    assert engine.get_agent_conditions(bm, pc).pained

    spell = _dict_to_spell(ALL_SPELLS["Magic Missile"])
    r = _cast(engine, bm, pc, spell, targets=[foe])

    assert r.valid and r.wasted_by_pain, "the cast is spent (valid) and wasted"
    assert _hp(engine, bm, foe) == 40, "a wasted spell has no effect"
    assert engine.get_agent_stats(bm, pc).spell_slots_remaining[0] == 2, "the slot is not spent"
    print("✅ test_power_word_pain_wastes_a_cast_not_the_slot passed")


if __name__ == "__main__":
    test_new_fields_round_trip()
    test_synaptic_static_damages_and_muddles()
    test_synaptic_static_penalizes_concentration()
    test_psychic_scream_stuns_and_skips_low_int()
    test_wail_of_the_banshee()
    test_detonate_burst()
    test_power_word_pain_pains_and_charms()
    test_power_word_pain_above_threshold_and_charm_immune()
    test_power_word_pain_wastes_a_cast_not_the_slot()
    print("\nAll T7.1 spell tests passed.")
