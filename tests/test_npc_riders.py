#!/usr/bin/env python3
"""Automated turns spend their class riders (NPC_LEARNING_PLAN.md Step 5c).

5c.1 (C3-C5, C7, C13): a Barbarian declares Reckless Attack and takes Brutal Strike on its first
Reckless roll, giving up that roll's Advantage; a Battle
Master spends one maneuver a turn; a Fighter surges once a combat; a Paladin smites on its first
hit with its lowest slot (highest on a critical hit), only while the bonus action is free, and a
Glory Paladin follows it with Inspiring Smite; a Psi Warrior takes Psionic Strike. Action Surge
lives in the engine (use_action_surge), which the GUI button calls.
"""

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_buffs import Board


C = rpg.CharacterClass


def _duel(level, cls, target_ac=1, target_hp=500, foe_col=6, ally_hp=None, **subclass):
    """An automated class-`cls` attacker adjacent to a tough, easy-to-hit enemy (factions 1 v 2;
    0 is no side). An ally, if asked for, is added first: adding a creature rebuilds the roster
    and drops weapons set before it."""
    b = Board()
    me = b.add("Hero", 5, 5, faction=1, hp=80)
    foe = b.add("Ogre", foe_col, 5, faction=2, hp=target_hp)
    if ally_hp is not None:
        b.ally = b.add("Squire", 5, 6, faction=1, hp=40)
        b.edit(b.ally, hp_cur=ally_hp)
    b.edit(foe, base_ac=target_ac)
    s = b.stats(me)
    s.character_class = cls
    s.char_level = level
    s.str = 18
    s.speed_walk = 30
    for k, v in subclass.items():
        setattr(s, k, v)
    s.initialize_class_resources(cls, level)
    if level >= 5 and cls in (C.Fighter, C.Paladin, C.Barbarian):
        s.num_attacks = 2
    b.eng.set_agent_stats(b.bm, me, s)
    b.arm_melee(me)
    b.automate(me)
    return b, me, foe


def _res(b, idx, name):
    r = b.stats(idx).get_resource(name)
    return r.current if r else 0


# ── C3: Reckless Attack, Brutal Strike ───────────────────────────────────────

def test_barbarian_declares_reckless_attack():
    b, me, foe = _duel(5, C.Barbarian, barbarian_subclass=rpg.BarbianSubclass.Berserker)
    assert not b.eng.get_agent_conditions(b.bm, me).reckless_attack
    b.turn(me)
    assert b.eng.get_agent_conditions(b.bm, me).reckless_attack, "Reckless Attack not declared"
    print("✅ test_barbarian_declares_reckless_attack passed")


def test_brutal_strike_on_a_reckless_hit():
    b, me, foe = _duel(9, C.Barbarian, barbarian_subclass=rpg.BarbianSubclass.Berserker)
    hp0, at0 = b.stats(foe).hp_cur, b.origin(foe)
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    lines = log.flush()
    assert any("forgoes Advantage" in ln for ln in lines), "Brutal Strike must give up the Advantage"
    c = b.eng.get_agent_conditions(b.bm, me)
    assert c.brutal_strike_used_this_turn and not c.brutal_strike_declared
    # Level 9 knows Forceful Blow (a push) and Hamstring Blow: one of them landed.
    fc = b.eng.get_agent_conditions(b.bm, foe)
    assert fc.hamstrung or b.origin(foe) != at0, "Brutal Strike not taken"
    assert not b.eng.get_agent_conditions(b.bm, me).brutal_strike_available, "the offer must not linger"
    assert b.stats(foe).hp_cur < hp0
    print("✅ test_brutal_strike_on_a_reckless_hit passed")


def test_brutal_strike_waits_out_disadvantage():
    b, me, foe = _duel(9, C.Barbarian, barbarian_subclass=rpg.BarbianSubclass.Berserker)
    c = b.eng.get_agent_conditions(b.bm, me); c.poisoned = True     # Disadvantage on attack rolls
    b.eng.set_agent_conditions(b.bm, me, c)
    b.eng.begin_turn(b.bm, me)
    c = b.eng.get_agent_conditions(b.bm, me); c.poisoned = True
    b.eng.set_agent_conditions(b.bm, me, c)
    status = b.eng.run_npc_turn(b.bm, me)
    while status == rpg.FlowStatus.AwaitingDecision:
        resp = rpg.ReactionResponse(); resp.option = -1
        b.eng.submit_decision(b.bm, resp)
        status = b.eng.run_npc_turn(b.bm, me)
    c = b.eng.get_agent_conditions(b.bm, me)
    assert c.brutal_strike_declared and not c.brutal_strike_used_this_turn, \
        "a roll with Disadvantage must not take the Brutal Strike"
    print("✅ test_brutal_strike_waits_out_disadvantage passed")


# ── C4: one maneuver a turn ──────────────────────────────────────────────────

def test_battle_master_spends_one_maneuver_a_turn():
    b, me, foe = _duel(5, C.Fighter, fighter_subclass=rpg.FighterSubclass.BattleMaster)
    dice0 = _res(b, me, "Superiority Dice")
    b.turn(me)                       # two attacks + Action Surge's two: still one maneuver
    assert _res(b, me, "Superiority Dice") == dice0 - 1, (dice0, _res(b, me, "Superiority Dice"))
    b.turn(me)
    assert _res(b, me, "Superiority Dice") == dice0 - 2
    print("✅ test_battle_master_spends_one_maneuver_a_turn passed")


# ── C5 / C13: Action Surge ───────────────────────────────────────────────────

def test_fighter_surges_once_a_combat():
    b, me, foe = _duel(5, C.Fighter, fighter_subclass=rpg.FighterSubclass.Champion)
    surges0 = _res(b, me, "Action Surge")
    hp0 = b.stats(foe).hp_cur
    b.turn(me)
    assert _res(b, me, "Action Surge") == surges0 - 1
    assert b.eng.get_agent_conditions(b.bm, me).action_surge_used_this_combat
    assert b.stats(foe).hp_cur < hp0
    # A refilled use is not spent again in the same combat.
    s = b.stats(me); r = s.get_resource("Action Surge"); r.current = 1
    s.resources["Action Surge"] = r; b.eng.set_agent_stats(b.bm, me, s)
    b.turn(me)
    assert _res(b, me, "Action Surge") == 1, "surged twice in one combat"
    print("✅ test_fighter_surges_once_a_combat passed")


def test_no_surge_without_an_attack_action():
    b, me, foe = _duel(5, C.Fighter, foe_col=30, fighter_subclass=rpg.FighterSubclass.Champion)
    surges0 = _res(b, me, "Action Surge")
    b.turn(me)                       # nobody in reach this turn: no swing, no surge
    assert _res(b, me, "Action Surge") == surges0
    print("✅ test_no_surge_without_an_attack_action passed")


def test_use_action_surge_binding():
    b, me, foe = _duel(5, C.Fighter, fighter_subclass=rpg.FighterSubclass.Champion)
    c = b.eng.get_agent_conditions(b.bm, me); c.action_used = True
    b.eng.set_agent_conditions(b.bm, me, c)
    assert b.eng.use_action_surge(b.bm, me)
    assert not b.eng.get_agent_conditions(b.bm, me).action_used
    assert not b.eng.use_action_surge(b.bm, me), "no use left at level 5"
    assert not b.eng.use_action_surge(b.bm, foe), "not a Fighter"
    print("✅ test_use_action_surge_binding passed")


# ── C7: Divine Smite, Inspiring Smite ────────────────────────────────────────

def _paladin(level=5, slots=(4, 2), **sub):
    b, me, foe = _duel(level, C.Paladin, **sub)
    s = b.stats(me)
    s.spell_slots_remaining = list(slots) + [0] * (9 - len(slots))
    b.eng.set_agent_stats(b.bm, me, s)
    return b, me, foe


def _slots(b, idx):
    return list(b.stats(idx).spell_slots_remaining[:2])


def test_divine_smite_spends_the_lowest_slot_once_a_turn():
    b, me, foe = _paladin()
    b.turn(me)
    assert _slots(b, me) == [3, 2], _slots(b, me)
    print("✅ test_divine_smite_spends_the_lowest_slot_once_a_turn passed")


def test_divine_smite_spends_the_highest_slot_on_a_crit():
    b, me, foe = _paladin()
    c = b.eng.get_agent_conditions(b.bm, foe); c.paralyzed = True   # melee hits auto-crit
    b.eng.set_agent_conditions(b.bm, foe, c)
    b.turn(me)
    assert _slots(b, me) == [4, 1], _slots(b, me)
    print("✅ test_divine_smite_spends_the_highest_slot_on_a_crit passed")


def test_no_smite_without_the_bonus_action():
    b, me, foe = _paladin()
    b.eng.begin_turn(b.bm, me)
    s = b.stats(me); s.bonus_actions_remaining = 0; b.eng.set_agent_stats(b.bm, me, s)
    status = b.eng.run_npc_turn(b.bm, me)
    while status == rpg.FlowStatus.AwaitingDecision:
        resp = rpg.ReactionResponse(); resp.option = -1
        b.eng.submit_decision(b.bm, resp)
        status = b.eng.run_npc_turn(b.bm, me)
    assert _slots(b, me) == [4, 2], _slots(b, me)
    print("✅ test_no_smite_without_the_bonus_action passed")


def test_glory_paladin_follows_with_inspiring_smite():
    b, me, foe = _paladin(level=5, paladin_oath=rpg.PaladinOath.OathOfGlory, ally_hp=10)
    ally = b.ally
    b.turn(me)
    assert _slots(b, me) == [3, 2]
    assert b.stats(ally).temp_hp > 0, "Inspiring Smite gave no temp HP to the wounded ally"
    print("✅ test_glory_paladin_follows_with_inspiring_smite passed")


# ── Psionic Strike ───────────────────────────────────────────────────────────

def test_psi_warrior_takes_psionic_strike():
    b, me, foe = _duel(3, C.Fighter, fighter_subclass=rpg.FighterSubclass.PsiWarrior)
    e0 = _res(b, me, "Psionic Energy")
    b.turn(me)
    assert _res(b, me, "Psionic Energy") == e0 - 1, (e0, _res(b, me, "Psionic Energy"))
    print("✅ test_psi_warrior_takes_psionic_strike passed")


if __name__ == "__main__":
    test_barbarian_declares_reckless_attack()
    test_brutal_strike_on_a_reckless_hit()
    test_brutal_strike_waits_out_disadvantage()
    test_battle_master_spends_one_maneuver_a_turn()
    test_fighter_surges_once_a_combat()
    test_no_surge_without_an_attack_action()
    test_use_action_surge_binding()
    test_divine_smite_spends_the_lowest_slot_once_a_turn()
    test_divine_smite_spends_the_highest_slot_on_a_crit()
    test_no_smite_without_the_bonus_action()
    test_glory_paladin_follows_with_inspiring_smite()
    test_psi_warrior_takes_psionic_strike()
    print("\nAll NPC rider tests passed!")
