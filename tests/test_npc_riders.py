#!/usr/bin/env python3
"""Automated turns spend their class riders (NPC_LEARNING_PLAN.md Step 5c).

5c.1 (C3-C5, C7, C13): a Barbarian declares Reckless Attack and takes Brutal Strike on its first
Reckless roll, giving up that roll's Advantage; a Battle
Master spends one maneuver a turn; a Fighter surges once a combat; a Paladin smites on its first
hit with its lowest slot (highest on a critical hit), only while the bonus action is free, and a
Glory Paladin follows it with Inspiring Smite; a Psi Warrior takes Psionic Strike. Action Surge
lives in the engine (use_action_surge), which the GUI button calls.

5c.2 (Monk, C14): Stunning Strike on the first hit (Open Hand, Shadow); Flurry of Blows after the
Attack action, an Open Hand Monk Toppling then Pushing; Martial Arts when Focus is out; a Mercy
Monk's Hand of Harm on a hit and Hand of Healing in place of a Flurry strike (or on its own with
no enemy in reach); Shadow Step beside the target; Elemental Burst when two enemies fit in it.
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


# ── 5c.2: Monk ───────────────────────────────────────────────────────────────

M = rpg.MonkSubclass


def _monk(level, sub, foe_col=6, ally_hp=None, focus=None):
    """An automated Monk (WIS 20, PB 6: DC 19) beside a foe that fails every save (STR/DEX/CON 1: at most 15)."""
    b, me, foe = _duel(level, C.Monk, foe_col=foe_col, ally_hp=ally_hp, monk_subclass=sub)
    b.edit(me, wis=20, dex=18, prof_bonus=6, num_attacks=2 if level >= 5 else 1)   # Focus DC 19
    b.edit(foe, str=1, dex=1, con=1)
    b.arm_melee(me, name="MonkUnarmed")
    if focus is not None:
        s = b.stats(me); r = s.get_resource("Focus Points"); r.current = focus
        s.resources["Focus Points"] = r; b.eng.set_agent_stats(b.bm, me, s)
        c = b.eng.get_agent_conditions(b.bm, me)
        c.uncanny_metabolism_used_this_combat = True    # or the first turn refills the Focus
        b.eng.set_agent_conditions(b.bm, me, c)
    return b, me, foe


def _logged_turn(b, me):
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    return log.flush()


def test_open_hand_monk_stuns_then_flurries():
    b, me, foe = _monk(5, M.WarriorOfTheOpenHand)
    fp0 = _res(b, me, "Focus Points")
    at0 = b.origin(foe)
    lines = _logged_turn(b, me)
    assert b.eng.get_agent_conditions(b.bm, foe).stunned, "Stunning Strike on the first hit"
    assert any("Flurry of Blows" in ln for ln in lines), "Flurry after the Attack action"
    assert _res(b, me, "Focus Points") == fp0 - 2, "Stunning Strike + Flurry: 2 Focus Points"
    assert not b.eng.has_bonus_action(b.bm, me)
    # Open Hand Technique: Topple on the first Flurry hit, Push the Prone target on the second.
    assert b.eng.get_agent_conditions(b.bm, foe).prone, "Topple"
    assert b.origin(foe) != at0, "Push once the target is Prone"
    print("✅ test_open_hand_monk_stuns_then_flurries passed")


def test_monk_with_no_focus_uses_martial_arts():
    b, me, foe = _monk(5, M.WarriorOfTheOpenHand, focus=0)
    lines = _logged_turn(b, me)
    assert any("Martial Arts" in ln for ln in lines), "the free bonus Unarmed Strike"
    assert not any("Flurry of Blows" in ln for ln in lines)
    assert not b.eng.get_agent_conditions(b.bm, foe).stunned, "no Focus, no Stunning Strike"
    print("✅ test_monk_with_no_focus_uses_martial_arts passed")


def test_mercy_monk_harms_and_heals_in_the_flurry():
    b, me, foe = _monk(5, M.WarriorOfMercy, ally_hp=10)
    ally = b.ally
    fp0 = _res(b, me, "Focus Points")
    lines = _logged_turn(b, me)
    assert any("Hand of Harm" in ln for ln in lines), "Hand of Harm on a hit"
    assert any("Hand of Healing" in ln and "(free)" in ln for ln in lines), "a strike traded for the heal"
    assert b.stats(ally).hp_cur > 10, "the wounded ally was healed"
    assert _res(b, me, "Focus Points") == fp0 - 2, "Hand of Harm + Flurry; the heal is free"
    assert not b.eng.get_agent_conditions(b.bm, foe).stunned, "Mercy keeps its Focus off Stunning Strike"
    print("✅ test_mercy_monk_harms_and_heals_in_the_flurry passed")


def test_mercy_monk_heals_while_closing_in():
    b, me, foe = _monk(5, M.WarriorOfMercy, foe_col=30, ally_hp=10)
    ally = b.ally
    fp0 = _res(b, me, "Focus Points")
    b.turn(me)
    assert b.stats(ally).hp_cur > 10, "no enemy in reach: a standalone Hand of Healing"
    assert _res(b, me, "Focus Points") == fp0 - 1
    print("✅ test_mercy_monk_heals_while_closing_in passed")


def test_shadow_monk_steps_beside_its_target():
    b, me, foe = _monk(11, M.WarriorOfShadow, foe_col=10)   # 25 ft away, L11: any light
    lines = _logged_turn(b, me)
    assert any("Shadow Step" in ln for ln in lines), "Shadow Step to the target"
    assert any("Advantage" in ln for ln in lines)
    assert not any("Flurry of Blows" in ln for ln in lines), "the Bonus Action went to Shadow Step"
    assert b.eng.get_agent_conditions(b.bm, foe).stunned, "then Stunning Strike"
    print("✅ test_shadow_monk_steps_beside_its_target passed")


def _elements(foes):
    """An automated L6 Elements Monk (attunement already up) at (5,5) and enemies at `foes`."""
    b = Board()
    me = b.add("Monk", 5, 5, faction=1, hp=80)
    idx = [b.add(f"Foe{i}", c, r, faction=2, hp=60) for i, (c, r) in enumerate(foes)]
    s = b.stats(me)
    s.character_class = C.Monk
    s.char_level = 6
    s.monk_subclass = M.WarriorOfFourElements
    s.wis, s.dex, s.speed_walk, s.num_attacks = 20, 18, 30, 2
    s.initialize_class_resources(C.Monk, 6)
    b.eng.set_agent_stats(b.bm, me, s)
    for f in idx:
        b.edit(f, base_ac=1, dex=1)
    b.arm_melee(me, name="MonkUnarmed")
    b.automate(me)
    c = b.eng.get_agent_conditions(b.bm, me); c.elemental_attunement_active = True
    b.eng.set_agent_conditions(b.bm, me, c)
    return b, me, idx


def test_elements_monk_bursts_two_enemies():
    b, me, foes = _elements([(14, 5), (14, 6)])
    fp0 = _res(b, me, "Focus Points")
    hp0 = [b.stats(f).hp_cur for f in foes]
    lines = _logged_turn(b, me)
    assert any("Elemental Burst" in ln for ln in lines), "two enemies fit: Burst"
    assert all(b.stats(f).hp_cur < h for f, h in zip(foes, hp0)), "both enemies caught"
    assert _res(b, me, "Focus Points") <= fp0 - 2
    assert not any("Martial Arts" in ln for ln in lines), "no Attack action after the Burst"
    print("✅ test_elements_monk_bursts_two_enemies passed")


def test_elements_monk_holds_the_burst_for_one_enemy():
    b, me, foes = _elements([(6, 5)])
    lines = _logged_turn(b, me)
    assert not any("Elemental Burst" in ln for ln in lines), "one enemy: Melee Attacks instead"
    assert any("Flurry of Blows" in ln for ln in lines)
    print("✅ test_elements_monk_holds_the_burst_for_one_enemy passed")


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
    test_open_hand_monk_stuns_then_flurries()
    test_monk_with_no_focus_uses_martial_arts()
    test_mercy_monk_harms_and_heals_in_the_flurry()
    test_mercy_monk_heals_while_closing_in()
    test_shadow_monk_steps_beside_its_target()
    test_elements_monk_bursts_two_enemies()
    test_elements_monk_holds_the_burst_for_one_enemy()
    print("\nAll NPC rider tests passed!")
