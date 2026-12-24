#!/usr/bin/env python3
"""WIN_PROB_PLAN W8b (F2, F3): the slot an automated cast spends.

A target-scaling Harm spell (Multiple, targets_per_upcast_level > 0, not darts or rays: Command,
Hold Person, Banishment) takes the lowest open slot whose target count covers every valid enemy in
range, capped at the highest open slot. A dice-scaling spell keeps the lowest slot. Level 4
(npcPlanControlCast + runCasterTurn) and the band / scripts (a macro candidate at slot 0) both use it.
"""
import sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_macro_actions import (_board, _add, _slots, _drive, _blast_spell, K, S)
from test_npc_automation import _automate, _control_spell

WIZ9 = [4, 3, 3, 3, 1, 0, 0, 0, 0]


def _hold_person():
    hp = _control_spell("Hold Person", rpg.SpellGeometry.Multiple, "Paralyzed")
    hp.level = 2
    hp.num_targets = 1
    hp.targets_per_upcast_level = 1
    hp.affects_creature_mask = int(rpg.CreatureType.Humanoid)
    return hp


def _wizard(n_foes, slots=WIZ9, beast=False, far=False):
    """A Wizard 9 (a PC: pays slots) at (1,1) with Hold Person, n_foes Humanoids in range; optionally a
    Beast in range and a Humanoid out of range (90 ft > 60 ft)."""
    bm, engine = _board()
    wiz = _add(bm, engine, "Wizard", 1, 1, 1, hp=60)
    foes = [_add(bm, engine, f"H{k}", 3 + k, 1, 2, hp=60) for k in range(n_foes)]
    extra = []
    if beast:
        b = _add(bm, engine, "Wolf", 3, 3, 2)
        s = engine.get_agent_stats(bm, b); s.is_humanoid = False; engine.set_agent_stats(bm, b, s)
        extra.append(b)
    if far:
        extra.append(_add(bm, engine, "Far", 1, 20, 2))
    s = engine.get_agent_stats(bm, wiz)
    s.is_npc = False
    s.char_level = 9
    engine.set_agent_stats(bm, wiz, s)
    engine.set_agent_spells(bm, wiz, [_hold_person()])
    _slots(engine, bm, wiz, slots)
    return bm, engine, wiz, foes, extra


def _left(engine, bm, idx):
    return list(engine.get_agent_stats(bm, idx).spell_slots_remaining)[:5]


def test_cover_slot_counts_targets():
    bm, engine, wiz, foes, _ = _wizard(3)
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 4, "three Humanoids: the 4th-level slot, not 2nd or 5th"
    bm, engine, wiz, foes, _ = _wizard(1)
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 2, "one target: the lowest slot"
    bm, engine, wiz, foes, extra = _wizard(1, beast=True, far=True)
    assert engine.npc_cover_target_count(bm, wiz, _hold_person()) == 1, "no Beast, nobody out of range"
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 2
    print("✅ test_cover_slot_counts_targets passed")


def test_cover_slot_skips_spent_levels_and_caps():
    bm, engine, wiz, foes, _ = _wizard(3, slots=[4, 3, 3, 0, 1, 0, 0, 0, 0])
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 5, "no 4th-level slot left: the next one that covers"
    bm, engine, wiz, foes, _ = _wizard(6)
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 5, "nothing covers six: the highest open slot"
    bm, engine, wiz, foes, _ = _wizard(2, slots=[4, 0, 3, 0, 0, 0, 0, 0, 0])
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 3, "lowest open slot is 3rd and covers two"
    print("✅ test_cover_slot_skips_spent_levels_and_caps passed")


def test_dice_scaling_keeps_lowest():
    bm, engine, wiz, foes, _ = _wizard(3)
    engine.set_agent_spells(bm, wiz, [_blast_spell("Test Ray", 1, 2, upcast=1)])
    assert engine.npc_cover_cast_slot(bm, wiz, 0) == 1
    print("✅ test_dice_scaling_keeps_lowest passed")


def test_level4_control_holds_everyone_it_covers():
    bm, engine, wiz, foes, _ = _wizard(3)
    _automate(bm, wiz, S.PreferControl)
    bm.set_agent_npc_automation_difficulty(wiz, 4)
    engine.begin_turn(bm, wiz)
    _drive(engine, bm, wiz, lambda: engine.run_npc_turn(bm, wiz))
    held = [f for f in foes if engine.get_agent_conditions(bm, f).paralyzed]
    assert held == foes, held
    assert _left(engine, bm, wiz) == [4, 3, 3, 2, 1], _left(engine, bm, wiz)
    print("✅ test_level4_control_holds_everyone_it_covers passed")


def test_level4_one_target_stays_low():
    bm, engine, wiz, foes, _ = _wizard(1)
    _automate(bm, wiz, S.PreferControl)
    bm.set_agent_npc_automation_difficulty(wiz, 4)
    engine.begin_turn(bm, wiz)
    _drive(engine, bm, wiz, lambda: engine.run_npc_turn(bm, wiz))
    assert engine.get_agent_conditions(bm, foes[0]).paralyzed
    assert _left(engine, bm, wiz) == [4, 2, 3, 3, 1], _left(engine, bm, wiz)
    print("✅ test_level4_one_target_stays_low passed")


def test_slot0_candidate_uses_cover_slot():
    """The band and scripts play a macro candidate at slot 0: it now spends the covering slot."""
    bm, engine, wiz, foes, _ = _wizard(3)
    acts = engine.available_macro_actions(bm, wiz)
    own = [a for a in acts if a.kind == K.Control and a.target_agent == foes[0] and a.slot_level == 0]
    assert own and own[0].legal
    engine.begin_turn(bm, wiz)
    _drive(engine, bm, wiz, lambda: engine.execute_macro_action(bm, wiz, own[0]))
    assert all(engine.get_agent_conditions(bm, f).paralyzed for f in foes)
    assert _left(engine, bm, wiz) == [4, 3, 3, 2, 1], _left(engine, bm, wiz)
    print("✅ test_slot0_candidate_uses_cover_slot passed")


if __name__ == "__main__":
    tests = [v for k, v in list(globals().items()) if k.startswith("test_") and callable(v)]
    for t in tests:
        t()
    print(f"\nAll {len(tests)} slot-cover tests passed.")
