#!/usr/bin/env python3
"""
Time Stop — ADDRESSING_OPEN_ITEMS.md SP7 (D10).

The caster takes 1d4+1 turns in a row after the casting turn; no time passes for anyone else, so
nobody else may react. It ends early when an action or effect of the caster's affects another
creature (an attack roll, a shove or grapple, a spell that reaches it), and otherwise when the
caster's last extra turn ends. The GUI asks `takes_time_stop_turn` before ending a turn; True
means the next turn is the caster's again, and `end_turn` counts it down.
"""

import sys
import os

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_cantrip_scaling import _spell_dicts, _load_spell, _place, _caster
from test_helpers import setup_battle_map, setup_combat_engine
from test_reactions import equip_oa_weapon, ready_mover


def _cast(engine, bm, caster, name, targets, slot):
    engine.set_agent_spells(bm, caster, [_load_spell(name)])
    a = rpg.SpellAction()
    a.caster_idx = caster
    a.spell_idx = 0
    a.slot_level = slot
    a.target_indices = list(targets)
    return engine.execute_spell(bm, a)


def _party():
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Wizard", 5, 5, 1)
    ally = _place(engine, bm, "Fighter", 6, 5, 1)
    foe = _place(engine, bm, "Orc", 5, 6, 2)
    _caster(engine, bm, me, {rpg.CharacterClass.Wizard: 17})
    return bm, engine, me, ally, foe


def _cond(engine, bm, i):
    return engine.get_agent_conditions(bm, i)


def _stop(engine, bm, me):
    r = _cast(engine, bm, me, "Time Stop", [me], 9)
    assert r.valid
    return _cond(engine, bm, me).time_stop_turns


def test_time_stop_json():
    d = next(x for x in _spell_dicts() if x["name"] == "Time Stop")
    assert d["type"] == "Help" and d["range"] == 0 and d["level"] == 9
    print("✅ test_time_stop_json passed")


def test_cast_freezes_everyone_else():
    bm, engine, me, ally, foe = _party()
    n = _stop(engine, bm, me)
    assert 2 <= n <= 5, f"1d4+1 extra turns, got {n}"
    assert _cond(engine, bm, me).time_stop and not _cond(engine, bm, me).time_frozen
    assert _cond(engine, bm, ally).time_frozen and _cond(engine, bm, foe).time_frozen
    print("✅ test_cast_freezes_everyone_else passed")


def test_extra_turns_count_down_then_time_resumes():
    bm, engine, me, ally, foe = _party()
    n = _stop(engine, bm, me)
    turns = 0
    while engine.takes_time_stop_turn(bm, me):     # the casting turn ends: the caster goes again
        engine.end_turn(bm, me)
        engine.begin_turn(bm, me)
        turns += 1
        assert turns <= 5
    assert turns == n, f"{n} extra turns after the casting one, got {turns}"
    assert _cond(engine, bm, me).time_stop, "still stopped during the last extra turn"
    engine.end_turn(bm, me)                        # the last extra turn ends
    assert not _cond(engine, bm, me).time_stop
    assert not _cond(engine, bm, foe).time_frozen and not _cond(engine, bm, ally).time_frozen
    assert not engine.takes_time_stop_turn(bm, me)
    print("✅ test_extra_turns_count_down_then_time_resumes passed")


def _assert_ended(engine, bm, me, foe, what):
    assert not _cond(engine, bm, me).time_stop, f"{what} must end Time Stop"
    assert not _cond(engine, bm, foe).time_frozen
    assert not engine.takes_time_stop_turn(bm, me)


def test_attacking_another_creature_ends_it():
    bm, engine, me, ally, foe = _party()
    _stop(engine, bm, me)
    equip_oa_weapon(engine, bm, me)
    res = engine.execute_action(bm, rpg.Attack(me, foe, 0))
    assert res.valid
    _assert_ended(engine, bm, me, foe, "an attack")
    print("✅ test_attacking_another_creature_ends_it passed")


def test_shove_ends_it():
    bm, engine, me, ally, foe = _party()
    _stop(engine, bm, me)
    sa = rpg.ShoveAction()
    sa.attacker_idx, sa.target_idx, sa.knock_prone = me, foe, True
    assert engine.execute_shove(bm, sa).valid
    _assert_ended(engine, bm, me, foe, "a shove")
    print("✅ test_shove_ends_it passed")


def test_spell_on_an_ally_ends_it_self_spell_does_not():
    bm, engine, me, ally, foe = _party()
    _stop(engine, bm, me)
    assert _cast(engine, bm, me, "Etherealness", [me], 7).valid
    assert _cond(engine, bm, me).time_stop, "a spell on yourself keeps time stopped"
    assert _cast(engine, bm, me, "Cure Wounds", [ally], 1).valid
    _assert_ended(engine, bm, me, foe, "a spell on an ally")
    print("✅ test_spell_on_an_ally_ends_it_self_spell_does_not passed")


def test_control_the_same_move_draws_an_oa_without_time_stop():
    bm, engine, me, ally, foe = _party()
    equip_oa_weapon(engine, bm, foe)
    ready_mover(engine, bm, me)
    status = engine.begin_move(bm, me, rpg.Cell(9, 2), rpg.MovementType.Walk)
    assert status == rpg.FlowStatus.AwaitingDecision, f"control: the Orc's OA window parks, got {status}"
    print("✅ test_control_the_same_move_draws_an_oa_without_time_stop passed")


def test_frozen_creatures_take_no_opportunity_attacks():
    bm, engine, me, ally, foe = _party()
    equip_oa_weapon(engine, bm, foe)
    ready_mover(engine, bm, me)
    _stop(engine, bm, me)
    # No decider: an OA window would park (AwaitingDecision). A frozen Orc opens none.
    status = engine.begin_move(bm, me, rpg.Cell(9, 2), rpg.MovementType.Walk)
    assert status == rpg.FlowStatus.Completed, f"no OA while time is stopped, got {status}"
    assert not _cond(engine, bm, foe).reaction_used
    print("✅ test_frozen_creatures_take_no_opportunity_attacks passed")


if __name__ == "__main__":
    test_time_stop_json()
    test_cast_freezes_everyone_else()
    test_extra_turns_count_down_then_time_resumes()
    test_attacking_another_creature_ends_it()
    test_shove_ends_it()
    test_spell_on_an_ally_ends_it_self_spell_does_not()
    test_control_the_same_move_draws_an_oa_without_time_stop()
    test_frozen_creatures_take_no_opportunity_attacks()
    print("\nAll SP7 tests passed.")
