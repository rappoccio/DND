#!/usr/bin/env python3
"""
Sleep, SRD 5.2:
  · each creature in a 5-foot-radius Sphere makes a WIS save; on a failure it is Incapacitated
    until the end of its next turn, then repeats the save;
  · a second failure makes it Unconscious for the duration; a success ends the spell on it;
  · the spell ends on a target that takes damage, or that someone within 5 ft spends an action
    to shake awake;
  · creatures that don't sleep (elves) or are immune to Exhaustion automatically succeed.

The spell is loaded from gui/spells.json through the real loader (helpers._dict_to_spell).
Saves are made deterministic: a DC-24 caster against a WIS-1 target always lands the first
save; the target's WIS is then set to 1 (fail again) or 50 (always pass) before its turn ends.
"""

import json
import os
import sys

_GUI_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
sys.path.insert(0, _GUI_DIR)

import rpg_battle_map as rpg
import helpers
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle


def _sleep_spell():
    with open(os.path.join(_GUI_DIR, "spells.json")) as f:
        for entry in json.load(f):
            if entry.get("name") == "Sleep":
                return helpers._dict_to_spell(entry)
    raise AssertionError("Sleep not in spells.json")


def _place(engine, bm, name, col, row, faction):
    idx = add_agent_to_battle(engine, bm, create_test_agent(name, col, row), hp=100)
    bm.set_agent_faction(idx, faction)
    return idx


def _set_wis(engine, bm, idx, wis):
    s = engine.get_agent_stats(bm, idx)
    s.wis = wis
    engine.set_agent_stats(bm, idx, s)


def _scene(engine=None):
    """Caster (DC 24) at (2,5); target (6,5) with WIS 1; an ally of the target at (7,5)."""
    bm = setup_battle_map()
    engine = engine or setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 2, 5, 1)
    target = _place(engine, bm, "Orc", 6, 5, 2)
    friend = _place(engine, bm, "Orc Friend", 7, 5, 2)
    s = engine.get_agent_stats(bm, caster)
    s.can_cast_spell = True
    s.spellcasting_ability = 5
    s.cha = 30
    s.prof_bonus = 6                     # DC 8 + 6 + 10 = 24
    engine.set_agent_stats(bm, caster, s)
    _set_wis(engine, bm, target, 1)      # −5: a d20 tops out at 15
    engine.set_agent_spells(bm, caster, [_sleep_spell()])
    return bm, engine, caster, target, friend


def _cast(engine, bm, caster, target):
    a = rpg.SpellAction()
    a.caster_idx = caster
    a.spell_idx = 0
    a.slot_level = 1
    a.target_indices = [target]
    a.aoe_col, a.aoe_row = 5, 5          # the target (6,5) is inside; its friend (7,5) is not
    engine.execute_spell(bm, a)
    assert _names(engine, 2) == [], "the target's friend stays outside the sphere"


def _names(engine, idx):
    return sorted(c.condition_name for c in engine.active_agent_conditions if c.agent_idx == idx)


def _asleep(engine, bm, idx):
    c = engine.get_agent_conditions(bm, idx)
    return c.incapacitated, c.unconscious


def _hit(engine, bm, attacker, target):
    w = rpg.Weapon()
    w.name = "Club"
    w.type = rpg.WeaponType.Melee
    w.proficient = True
    w.bonus_hit = 30
    roll = rpg.PhysicalDamageRoll()
    roll.type = rpg.PhysicalDamage.Bludgeoning
    roll.num_dice, roll.die_size = 1, 4
    w.physical_damage_types = [roll]
    engine.set_agent_weapons(bm, attacker, [w, rpg.Weapon(), rpg.Weapon()])
    for _ in range(20):
        r = engine.execute_action(bm, rpg.Attack(attacker, target, 0))
        if r.hit and r.total_damage > 0:
            return
    raise AssertionError("the attack never dealt damage")


def test_data_is_srd_52():
    sp = _sleep_spell()
    assert sp.radius == 5, f"5-foot-radius Sphere, got {sp.radius}"
    assert sp.requires_concentration
    c = sp.conditions[0]
    assert c.condition_name == "Incapacitated" and c.fail_into == "Unconscious", (c.condition_name, c.fail_into)
    assert c.save_at_end_of_turn and c.save_repeat_turns == 1
    assert c.on_damage == rpg.OnDamage.End
    print("✅ test_data_is_srd_52 passed")


def test_fail_then_fail_is_unconscious():
    bm, engine, caster, target, _ = _scene()
    _cast(engine, bm, caster, target)
    assert _asleep(engine, bm, target) == (True, False), "a failed save: Incapacitated, not yet Unconscious"
    assert _names(engine, target) == ["Incapacitated"], _names(engine, target)
    res = engine.begin_turn(bm, target)
    assert res.turn_skipped, "an Incapacitated target loses its turn"
    assert _asleep(engine, bm, target) == (True, False), "no save at the start of its turn"
    engine.end_turn(bm, target)                          # the second save fails
    assert _asleep(engine, bm, target) == (True, True), "a second failure: Unconscious"
    assert engine.get_agent_conditions(bm, target).prone, "an Unconscious creature falls Prone"
    assert engine.get_agent_stats(bm, target).hp_cur == 100, "Sleep is no 0-HP drop"
    assert not engine.get_agent_conditions(bm, target).dead
    assert _names(engine, target) == ["Unconscious"], _names(engine, target)
    for _ in range(3):                                   # Unconscious makes no further saves
        _set_wis(engine, bm, target, 50)
        engine.begin_turn(bm, target)
        engine.end_turn(bm, target)
    assert _asleep(engine, bm, target) == (True, True), "Unconscious lasts the duration"
    assert engine.get_agent_conditions(bm, caster).concentrating
    print("✅ test_fail_then_fail_is_unconscious passed")


def test_fail_then_pass_ends_it():
    bm, engine, caster, target, _ = _scene()
    _cast(engine, bm, caster, target)
    _set_wis(engine, bm, target, 50)                     # +20: the repeat save always passes
    engine.begin_turn(bm, target)
    assert _asleep(engine, bm, target) == (True, False)
    engine.end_turn(bm, target)
    assert _asleep(engine, bm, target) == (False, False), "a success ends Sleep on the target"
    assert _names(engine, target) == [], _names(engine, target)
    print("✅ test_fail_then_pass_ends_it passed")


def test_damage_ends_it_at_either_stage():
    # Stage 1: Incapacitated.
    bm, engine, caster, target, friend = _scene()
    _cast(engine, bm, caster, target)
    _hit(engine, bm, friend, target)
    assert _asleep(engine, bm, target) == (False, False) and _names(engine, target) == [], \
        "damage ends the Incapacitated stage"
    # Stage 2: Unconscious.
    bm, engine, caster, target, friend = _scene()
    _cast(engine, bm, caster, target)
    engine.begin_turn(bm, target)
    engine.end_turn(bm, target)
    assert _asleep(engine, bm, target) == (True, True)
    _hit(engine, bm, friend, target)
    assert _asleep(engine, bm, target) == (False, False) and _names(engine, target) == [], \
        "damage ends the Unconscious stage"
    assert engine.get_agent_conditions(bm, target).prone, "waking leaves it Prone"
    print("✅ test_damage_ends_it_at_either_stage passed")


def test_shake_awake():
    bm, engine, caster, target, friend = _scene()
    _cast(engine, bm, caster, target)
    engine.begin_turn(bm, target)
    engine.end_turn(bm, target)
    assert _asleep(engine, bm, target) == (True, True)
    assert list(engine.shake_awake_targets(bm, caster)) == [], "the caster is not within 5 ft"
    assert not engine.shake_awake(bm, caster, target)
    assert list(engine.shake_awake_targets(bm, friend)) == [target]
    assert engine.shake_awake(bm, friend, target)
    assert _asleep(engine, bm, target) == (False, False) and _names(engine, target) == []
    assert engine.get_agent_conditions(bm, target).prone, "woken from Unconscious: still Prone"
    assert list(engine.shake_awake_targets(bm, friend)) == [], "nobody left asleep"
    # The Incapacitated stage can be shaken off too.
    bm, engine, caster, target, friend = _scene()
    _cast(engine, bm, caster, target)
    assert engine.shake_awake(bm, friend, target)
    assert _asleep(engine, bm, target) == (False, False)
    print("✅ test_shake_awake passed")


def test_elf_and_exhaustion_immune_auto_succeed():
    for how in ("elf", "exhaustion"):
        bm, engine, caster, target, _ = _scene()
        s = engine.get_agent_stats(bm, target)
        if how == "elf":
            s.set_species("Elf", "High Elf")
        else:
            s.condition_immunities = ["Exhaustion"]
        engine.set_agent_stats(bm, target, s)
        engine.record_start(bm)
        _cast(engine, bm, caster, target)
        engine.record_stop(bm)
        assert _asleep(engine, bm, target) == (False, False), f"{how}: automatically succeeds"
        assert _names(engine, target) == [], _names(engine, target)
        R = engine.encounter_record()["rolls"]
        outs = [o for k, w, o in zip(R["kind"], R["roller"], R["result"]) if k == "save" and w == target]
        assert outs == ["success"], f"{how}: one save recorded, a success: {outs}"
    print("✅ test_elf_and_exhaustion_immune_auto_succeed passed")


def test_record_reads_incapacitated_then_unconscious():
    bm, engine, caster, target, _ = _scene()
    engine.record_start(bm)
    engine.record_round(0)
    _cast(engine, bm, caster, target)
    engine.begin_turn(bm, target)
    engine.end_turn(bm, target)
    engine.record_stop(bm)
    E = engine.encounter_record()["effects"]
    rows = [(k, n) for k, n, t in zip(E["kind"], E["name"], E["target"])
            if t == target and n in ("Incapacitated", "Unconscious")]
    assert rows == [("condition_on", "Incapacitated"), ("condition_off", "Incapacitated"),
                    ("condition_on", "Unconscious")], rows
    print("✅ test_record_reads_incapacitated_then_unconscious passed")


def test_condition_round_trips_through_save():
    bm, engine, caster, target, _ = _scene()
    _cast(engine, bm, caster, target)
    c = [c for c in engine.active_agent_conditions if c.agent_idx == target][0]
    d = helpers._condition_to_dict(c)
    back = helpers._dict_to_condition(d)
    assert back.fail_into == "Unconscious" and back.save_at_end_of_turn, (back.fail_into, back.save_at_end_of_turn)
    print("✅ test_condition_round_trips_through_save passed")


if __name__ == "__main__":
    test_data_is_srd_52()
    test_fail_then_fail_is_unconscious()
    test_fail_then_pass_ends_it()
    test_damage_ends_it_at_either_stage()
    test_shake_awake()
    test_elf_and_exhaustion_immune_auto_succeed()
    test_record_reads_incapacitated_then_unconscious()
    test_condition_round_trips_through_save()
    print("\n✅ All Sleep (SRD 5.2) tests passed")
