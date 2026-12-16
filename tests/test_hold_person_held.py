#!/usr/bin/env python3
"""Hold Person holds for its whole duration, not just the first turn.

Recorded batch bc_l4macro_6k (2026-12): a creature Paralyzed by Hold Person lost its first
turn, failed its end-of-turn save, and then acted on its second turn while still Paralyzed.
These tests drive several consecutive turns through the arena's own entry points
(begin_turn_flow → last_turn_start_result, tick_agent_conditions_for_caster, end_turn).
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle


def _paralyze(engine, bm, caster, target):
    c = rpg.ActiveAgentCondition()
    c.agent_idx = target
    c.caster_idx = caster
    c.condition_name = "Paralyzed"
    c.save_ability = rpg.SaveAbility.Wisdom
    c.save_dc = 30                      # can't be beaten: the hold never ends on a save
    c.save_repeat_turns = 1
    c.next_save_turn = 0
    c.turns_remaining = 10
    c.save_at_end_of_turn = True
    return engine.add_agent_condition(bm, c)


def _turn(engine, bm, idx):
    engine.begin_turn_flow(bm, idx, True)
    start = engine.last_turn_start_result()
    engine.tick_agent_conditions_for_caster(bm, idx)
    engine.end_turn(bm, idx)
    return start


def test_paralyzed_skips_every_turn():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    caster = add_agent_to_battle(engine, bm, create_test_agent("Cleric", 5, 5))
    target = add_agent_to_battle(engine, bm, create_test_agent("Victim", 5, 6))
    s = engine.get_agent_stats(bm, target); s.wis = 1; engine.set_agent_stats(bm, target, s)
    _paralyze(engine, bm, caster, target)
    for n in range(1, 4):
        _turn(engine, bm, caster)
        start = _turn(engine, bm, target)
        c = engine.get_agent_conditions(bm, target)
        assert c.paralyzed, f"turn {n}: still Paralyzed (DC 30 can't be saved)"
        assert start.turn_skipped, (f"turn {n}: a Paralyzed creature's turn must be skipped "
                                    f"(incapacitated={c.incapacitated})")
    print("✅ test_paralyzed_skips_every_turn passed")


def _catalog_spell(name):
    import json
    import helpers
    gui_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
    with open(os.path.join(gui_dir, "spells.json")) as f:
        for entry in json.load(f):
            if entry.get("name") == name:
                return helpers._dict_to_spell(entry)
    raise AssertionError(f"{name} not found in spells.json")


def test_cast_hold_person_skips_every_turn():
    """The catalog spell, cast for real: the creature it holds loses every turn while held."""
    bm = setup_battle_map()
    engine = rpg.CombatEngine(1)
    caster = add_agent_to_battle(engine, bm, create_test_agent("Cleric", 5, 5))
    target = add_agent_to_battle(engine, bm, create_test_agent("Victim", 7, 5))
    bm.set_agent_faction(caster, 1)
    bm.set_agent_faction(target, 2)
    cs = engine.get_agent_stats(bm, caster)
    cs.can_cast_spell = True; cs.wis = 30; cs.prof_bonus = 10
    engine.set_agent_stats(bm, caster, cs)
    ts = engine.get_agent_stats(bm, target); ts.wis = 1
    engine.set_agent_stats(bm, target, ts)
    hp = _catalog_spell("Hold Person"); hp.level = 0
    engine.set_agent_spells(bm, caster, [hp])
    engine.begin_turn_flow(bm, caster, True)
    a = rpg.SpellAction(); a.caster_idx = caster; a.spell_idx = 0; a.target_indices = [target]
    r = engine.execute_spell(bm, a)
    assert r.valid, "Hold Person cast"
    engine.tick_agent_conditions_for_caster(bm, caster)
    engine.end_turn(bm, caster)
    assert engine.get_agent_conditions(bm, target).paralyzed, "target Paralyzed by the cast"
    for n in range(1, 4):
        start = _turn(engine, bm, target)
        c = engine.get_agent_conditions(bm, target)
        held = [x.condition_name for x in engine.active_agent_conditions if x.agent_idx == target]
        assert c.paralyzed, f"turn {n}: still Paralyzed ({held})"
        assert start.turn_skipped, (f"turn {n}: a Paralyzed creature's turn must be skipped "
                                    f"(incapacitated={c.incapacitated}, conditions={held})")
        _turn(engine, bm, caster)
    print("✅ test_cast_hold_person_skips_every_turn passed")


def test_command_expiring_under_hold_person():
    """Recorded case: Command's 1-turn Incapacitated expired while Hold Person's Paralyzed was
    still up, and its teardown cleared the shared incapacitated flag: the creature acted."""
    bm = setup_battle_map()
    engine = setup_combat_engine()
    caster = add_agent_to_battle(engine, bm, create_test_agent("Cleric", 5, 5))
    target = add_agent_to_battle(engine, bm, create_test_agent("Victim", 5, 6))
    s = engine.get_agent_stats(bm, target); s.wis = 1; engine.set_agent_stats(bm, target, s)
    _paralyze(engine, bm, caster, target)
    cmd = rpg.ActiveAgentCondition()
    cmd.agent_idx = target; cmd.caster_idx = caster; cmd.condition_name = "Incapacitated"
    cmd.turns_remaining = 1; cmd.save_repeat_turns = -1; cmd.next_save_turn = -1
    engine.add_agent_condition(bm, cmd)
    _turn(engine, bm, caster)                    # Command's Incapacitated expires on the caster's tick
    held = [x.condition_name for x in engine.active_agent_conditions if x.agent_idx == target]
    assert held == ["Paralyzed"], held
    c = engine.get_agent_conditions(bm, target)
    assert c.paralyzed and c.incapacitated, "Paralyzed still incapacitates"
    assert _turn(engine, bm, target).turn_skipped, "the held creature's turn is skipped"
    print("✅ test_command_expiring_under_hold_person passed")


def _run_all():
    tests = [test_paralyzed_skips_every_turn, test_cast_hold_person_skips_every_turn,
             test_command_expiring_under_hold_person]
    for t in tests:
        t()
    print(f"\n✅ All {len(tests)} Hold Person hold tests passed")


if __name__ == "__main__":
    _run_all()
