#!/usr/bin/env python3
"""WIN_PROB_PLAN W8a (F1): the automated Command word.

npcCommandWord picks, first match wins:
  Drop   (0) — the target's best attack is a held weapon;
  Grovel (2) — the target, not already Prone, is in melee reach of one of the caster's allies;
  Flee   (1) — the target is in the caster's own melee reach;
  else Approach (4) or Halt (3), 50/50 on the engine's seeded RNG.
A cast that leaves SpellAction.command_word at -1 (every automated cast) uses it, and so does
Mantle of Majesty's free Command.
"""
import sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_buffs import Board
from test_helpers import create_melee_weapon
from test_bard import _command_spell

DROP, FLEE, GROVEL, HALT, APPROACH = 0, 1, 2, 3, 4


def _board(foe_col=6, ally=None):
    """Caster at (5,5), faction 1; foe at (foe_col,5), faction 2; optional ally (col,row), faction 1.
    Everyone unarmed (no weapons) until armed."""
    b = Board()
    me = b.add("Caster", 5, 5, faction=1)
    foe = b.add("Foe", foe_col, 5, faction=2)
    al = b.add("Ally", ally[0], ally[1], faction=1) if ally else None
    for i in (me, foe) + ((al,) if al is not None else ()):
        b.eng.set_agent_weapons(b.bm, i, [rpg.Weapon(), rpg.Weapon(), rpg.Weapon()])
    return b, me, foe, al


def _weapon(name, dice=8, reach=5, natural=False):
    w = create_melee_weapon()
    w.name = name
    w.damage_dice = dice
    w.reach_ft = reach
    w.permanently_armed = natural
    return w


def _arm(b, idx, *ws):
    ws = list(ws) + [rpg.Weapon()] * (3 - len(ws))
    b.eng.set_agent_weapons(b.bm, idx, ws)


def _word(b, me, foe):
    return b.eng.npc_command_word(b.bm, me, foe)


def test_drop_when_best_attack_is_held():
    b, me, foe, al = _board(ally=(6, 6))           # an ally in reach too: Drop still wins
    _arm(b, foe, _weapon("Greatclub", dice=8))
    assert _word(b, me, foe) == DROP
    print("✅ test_drop_when_best_attack_is_held passed")


def test_natural_weapon_is_not_dropped():
    b, me, foe, al = _board(ally=(6, 6))
    _arm(b, foe, _weapon("Bite", dice=8, natural=True))
    assert _word(b, me, foe) == GROVEL, "a wolf's bite can't be dropped: next rule"
    # A held weapon that isn't its best attack doesn't make it Drop either.
    _arm(b, foe, _weapon("Dagger", dice=4), _weapon("Bite", dice=10, natural=True))
    assert _word(b, me, foe) == GROVEL
    print("✅ test_natural_weapon_is_not_dropped passed")


def test_grovel_needs_an_ally_in_reach():
    b, me, foe, al = _board(foe_col=9, ally=(9, 7))   # ally 2 cells away, 5 ft reach: out
    assert _word(b, me, foe) in (HALT, APPROACH)
    _arm(b, al, _weapon("Glaive", dice=10, reach=10))  # 10 ft reach: in
    assert _word(b, me, foe) == GROVEL
    c = b.eng.get_agent_conditions(b.bm, al)           # an Incapacitated ally doesn't count
    c.incapacitated = True
    b.eng.set_agent_conditions(b.bm, al, c)
    assert _word(b, me, foe) in (HALT, APPROACH)
    print("✅ test_grovel_needs_an_ally_in_reach passed")


def test_flee_when_in_casters_reach():
    b, me, foe, al = _board()                      # adjacent, no ally
    assert _word(b, me, foe) == FLEE
    b, me, foe, al = _board(ally=(6, 6))           # already Prone: Grovel adds nothing, so Flee
    c = b.eng.get_agent_conditions(b.bm, foe)
    c.prone = True
    b.eng.set_agent_conditions(b.bm, foe, c)
    assert _word(b, me, foe) == FLEE
    print("✅ test_flee_when_in_casters_reach passed")


def test_approach_or_halt_coin_flip():
    b, me, foe, al = _board(foe_col=10)
    words = [_word(b, me, foe) for _ in range(60)]
    assert set(words) == {HALT, APPROACH}, set(words)
    assert 15 <= words.count(HALT) <= 45, words.count(HALT)
    print("✅ test_approach_or_halt_coin_flip passed")


def test_automated_cast_uses_the_rule():
    """A Command cast with no word (-1) applies the rule's word: an armed target drops its weapon."""
    b, me, foe, al = _board()
    b.eng.set_agent_spells(b.bm, me, [_command_spell()])
    _arm(b, foe, _weapon("Longsword"))
    c = b.eng.get_agent_conditions(b.bm, foe)      # Charmed by the caster: the save auto-fails
    c.charmed, c.charmed_by = True, me
    b.eng.set_agent_conditions(b.bm, foe, c)
    act = rpg.SpellAction()
    act.caster_idx, act.spell_idx, act.target_indices = me, 0, [foe]
    act.command_word, act.free_cast, act.slot_level = -1, True, 1
    b.eng.execute_spell(b.bm, act)
    assert b.eng.get_agent_conditions(b.bm, foe).disarmed, "Drop applied"
    assert not b.eng.get_agent_conditions(b.bm, foe).incapacitated, "not the old default Halt"
    print("✅ test_automated_cast_uses_the_rule passed")


if __name__ == "__main__":
    test_drop_when_best_attack_is_held()
    test_natural_weapon_is_not_dropped()
    test_grovel_needs_an_ally_in_reach()
    test_flee_when_in_casters_reach()
    test_approach_or_halt_coin_flip()
    test_automated_cast_uses_the_rule()
    print("\nAll Command word tests passed.")
