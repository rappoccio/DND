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

5c.3 (C13, C14): Haste's extra attack, War Priest, Healing Light, Bardic Inspiration (and its holder
spending the die), the Soulknife's second blade, Steps of the Fey; then Moon Wild Shape (no spells in
the form), Invoke Duplicity (engine-made, intangible, fades with its cleric) and moving it to flank,
Mantle of Inspiration once a combat, Mantle of Majesty's free Command, Preserve Life for two hurt
allies, Bastion of Law on an engaged ally, and War Magic's cantrip in place of an attack.

5c.4 (C14): Protective Field is an engine reaction window, offered before the damage lands to a Psi
Warrior for itself or an ally it sees within 30 ft (never an enemy); an automated Diviner spends its
lowest Portent die on the enemy whose save against its control spell the die makes fail, once a
turn, and keeps a die no save used. (Beguiling Twist was already automated: test_ranger_subclasses.)

5c.5 (C15): Projected Ward soaks an ally's hit (a reaction window) or spell damage (an automated
Abjurer, inline) with the Arcane Ward; Sculpt Spells adds an Evoker's visible allies in an Evocation
area to the cast's safe set, up to 1 + the spell's level; Call Lightning is a 5-ft area whose storm
re-bolts as an Action (no slot, concentration kept, within 60 ft of the cloud), and an automated
caster bolts the most enemies with no ally in the burst.
"""

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_buffs import Board
from test_helpers import create_ranged_weapon
from test_cantrip_scaling import _load_spell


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


# ── W3.0 (WIN_PROB_PLAN.md T1): Sneak Attack ─────────────────────────────────

def _rogue(ally):
    """An automated level-5 Rogue (3d6 Sneak Attack) with a Finesse blade and two swings a turn,
    so a second qualifying hit shows the once-a-turn limit. An ally beside the foe qualifies it."""
    b, me, foe = _duel(5, C.Rogue, ally_hp=40 if ally else None)
    s = b.stats(me); s.num_attacks = 2; s.dex = 18
    b.eng.set_agent_stats(b.bm, me, s)
    w = b.eng.get_agent_weapons(b.bm, me)
    w[0].name = "Shortsword"; w[0].finesse = True; w[0].damage_dice = 6
    b.eng.set_agent_weapons(b.bm, me, w)
    return b, me, foe


def _sneak_lines(b, me):
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    return [ln for ln in log.flush() if "Sneak Attack:" in ln]


def test_automated_rogue_sneak_attacks_once_a_turn():
    b, me, foe = _rogue(ally=True)
    for turn in range(3):
        lines = _sneak_lines(b, me)
        assert len(lines) == 1, (turn, lines)
        assert "3d6" in lines[0], lines
        c = b.eng.get_agent_conditions(b.bm, me)
        assert c.sneak_attack_used and not c.cunning_strike_available, "the offer must not linger"
    print("✅ test_automated_rogue_sneak_attacks_once_a_turn passed")


def test_no_sneak_attack_without_a_qualifier():
    b, me, foe = _rogue(ally=False)       # no ally beside the foe, no Advantage
    for _ in range(2):
        assert _sneak_lines(b, me) == []
        assert not b.eng.get_agent_conditions(b.bm, me).sneak_attack_used
    print("✅ test_no_sneak_attack_without_a_qualifier passed")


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


# ── 5c.3: Haste's extra action, the spare Bonus Action, Steps of the Fey ─────

def test_hasted_creature_takes_one_more_attack():
    b, me, foe = _duel(1, C.Fighter, hasted=True)
    hp0 = b.stats(foe).hp_cur
    lines = _logged_turn(b, me)
    assert any("Haste action" in ln for ln in lines), "Haste's extra action is an attack"
    assert not b.stats(me).haste_action_available
    assert b.stats(foe).hp_cur < hp0
    print("✅ test_hasted_creature_takes_one_more_attack passed")


def test_use_haste_action_binding():
    b, me, foe = _duel(1, C.Fighter)
    assert not b.eng.use_haste_action(b.bm, me), "no Haste, no extra action"
    b.edit(me, haste_action_available=True)
    c = b.eng.get_agent_conditions(b.bm, me); c.action_used = True; b.eng.set_agent_conditions(b.bm, me, c)
    assert b.eng.use_haste_action(b.bm, me)
    assert not b.eng.get_agent_conditions(b.bm, me).action_used and not b.stats(me).haste_action_available
    print("✅ test_use_haste_action_binding passed")


def test_war_cleric_takes_the_war_priest_attack():
    b, me, foe = _duel(3, C.Cleric, cleric_subclass=rpg.ClericSubclass.WarDomain, wis=16)
    uses0 = _res(b, me, "War Priest")
    assert uses0 > 0 and b.eng.can_war_priest(b.bm, me)
    lines = _logged_turn(b, me)
    assert any("War Priest" in ln for ln in lines)
    assert _res(b, me, "War Priest") == uses0 - 1
    assert not b.eng.has_bonus_action(b.bm, me)
    print("✅ test_war_cleric_takes_the_war_priest_attack passed")


def test_celestial_warlock_sends_healing_light():
    b, me, foe = _duel(3, C.Warlock, ally_hp=5, warlock_subclass=rpg.WarlockSubclass.Celestial, cha=16)
    dice0 = _res(b, me, "Healing Light")
    b.turn(me)
    assert b.stats(b.ally).hp_cur > 5, "the ally below half HP is healed"
    assert _res(b, me, "Healing Light") == dice0 - 3, "CHA +3: three dice"
    assert not b.eng.has_bonus_action(b.bm, me)
    print("✅ test_celestial_warlock_sends_healing_light passed")


def test_no_healing_light_without_a_wounded_ally():
    b, me, foe = _duel(3, C.Warlock, ally_hp=40, warlock_subclass=rpg.WarlockSubclass.Celestial, cha=16)
    dice0 = _res(b, me, "Healing Light")
    b.turn(me)
    assert _res(b, me, "Healing Light") == dice0
    print("✅ test_no_healing_light_without_a_wounded_ally passed")


def test_bard_inspires_an_ally():
    b, me, foe = _duel(3, C.Bard, ally_hp=40, bard_subclass=rpg.BardCollege.Valor, cha=16)
    uses0 = _res(b, me, "Bardic Inspiration")
    b.turn(me)
    assert b.stats(b.ally).bardic_inspiration_die > 0, "the ally holds a Bardic Inspiration die"
    assert _res(b, me, "Bardic Inspiration") == uses0 - 1
    b.turn(me)
    assert _res(b, me, "Bardic Inspiration") == uses0 - 1, "never a second die to a holder"
    print("✅ test_bard_inspires_an_ally passed")


def test_holder_spends_its_die_on_a_miss():
    b, me, foe = _duel(1, C.Cleric, target_ac=18)
    b.eng.grant_bardic_die(b.bm, me, 12)
    spent = []
    for _ in range(20):
        spent += [ln for ln in _logged_turn(b, me) if "spends Bardic Inspiration" in ln]
        if b.stats(me).bardic_inspiration_die == 0:
            break
    assert spent and b.stats(me).bardic_inspiration_die == 0, "a miss the d12 can turn spends it"
    print("✅ test_holder_spends_its_die_on_a_miss passed")


def _psychic_blade(die, off_hand):
    w = rpg.Weapon()
    w.name = "PsychicBlade"; w.type = rpg.WeaponType.Melee; w.proficient = True
    w.finesse = True; w.thrown = True; w.returns_after_throw = True; w.psychic_blade = True
    w.off_hand = off_hand; w.reach_ft = 5
    w.normal_range_ft = 60; w.long_range_ft = 120; w.range_short_feet = 60; w.range_long_feet = 120
    d = rpg.MagicDamageRoll(); d.type = rpg.MagicDamage.Psychic; d.num_dice = 1; d.die_size = die; d.bonus = 0
    w.magic_damage_types = [d]
    return w


def test_soulknife_throws_the_second_blade():
    b, me, foe = _duel(3, C.Rogue, rogue_subclass=rpg.RogueSubclass.Soulknife, dex=18)
    b.eng.set_agent_weapons(b.bm, me, [_psychic_blade(6, False), _psychic_blade(4, True), rpg.Weapon()])
    lines = _logged_turn(b, me)
    assert any("second Psychic Blade" in ln for ln in lines)
    assert b.eng.get_agent_conditions(b.bm, me).offhand_attack_used
    assert not b.eng.has_bonus_action(b.bm, me)
    print("✅ test_soulknife_throws_the_second_blade passed")


def test_archfey_steps_away_from_an_adjacent_enemy():
    b, me, foe = _duel(3, C.Warlock, warlock_subclass=rpg.WarlockSubclass.Archfey, cha=16)
    bow = create_ranged_weapon(); bow.proficient = True
    bow.type = rpg.WeaponType.Ranged; bow.normal_range_ft = 80; bow.long_range_ft = 320
    b.eng.set_agent_weapons(b.bm, me, [bow, rpg.Weapon(), rpg.Weapon()])   # it shoots from where it lands
    b.automate(me, rpg.NpcAutomationStrategy.PreferRange)
    uses0 = _res(b, me, "Steps of the Fey")
    lines = _logged_turn(b, me)
    assert any("Steps of the Fey" in ln for ln in lines)
    assert _res(b, me, "Steps of the Fey") == uses0 - 1
    (mc, mr), (fc, fr) = b.origin(me), b.origin(foe)
    assert max(abs(mc - fc), abs(mr - fr)) >= 2, "no longer adjacent"
    print("✅ test_archfey_steps_away_from_an_adjacent_enemy passed")


def test_archfey_stays_put_with_no_enemy_adjacent():
    b, me, foe = _duel(3, C.Warlock, foe_col=12, warlock_subclass=rpg.WarlockSubclass.Archfey, cha=16)
    b.automate(me, rpg.NpcAutomationStrategy.PreferRange)
    uses0 = _res(b, me, "Steps of the Fey")
    b.turn(me)
    assert _res(b, me, "Steps of the Fey") == uses0
    print("✅ test_archfey_stays_put_with_no_enemy_adjacent passed")


# ── 5c.3, second half: Wild Shape, Invoke Duplicity, the Mantles, Preserve Life, Bastion of Law,
#    War Magic ────────────────────────────────────────────────────────────────

def _caster(b, idx, ability, spells, slots=(4, 3, 3)):
    s = b.stats(idx)
    s.can_cast_spell = True
    s.spellcasting_ability = ability
    s.spell_slots_remaining = list(slots) + [0] * (9 - len(slots))
    b.eng.set_agent_stats(b.bm, idx, s)
    b.eng.set_agent_spells(b.bm, idx, [_load_spell(n) for n in spells])


def test_moon_druid_wild_shapes_and_bites():
    b, me, foe = _duel(3, C.Druid, druid_circle=rpg.DruidCircle.CircleOfMoon, wis=16)
    _caster(b, me, 4, ["Moonbeam"])
    uses0, hp0 = _res(b, me, "Wild Shape"), b.stats(foe).hp_cur
    b.turn(me)
    s = b.stats(me)
    assert s.wild_shape_active and s.wild_shape_form_name == "Giant Spider", s.wild_shape_form_name
    assert _res(b, me, "Wild Shape") == uses0 - 1
    assert not b.eng.available_castable_spells(b.bm, me), "no spells in a beast form"
    assert b.stats(foe).hp_cur < hp0, "it fights in the form"
    b.turn(me)
    assert _res(b, me, "Wild Shape") == uses0 - 1, "the form still has its Temporary HP"
    print("✅ test_moon_druid_wild_shapes_and_bites passed")


def _dups(b, cleric):
    return [i for i, p in enumerate(b.bm.placed_agents)
            if p.summoner_idx == cleric and not p.removed_from_play and p.summon_spell == "Invoke Duplicity"]


def test_trickery_cleric_invokes_duplicity_beside_the_foe():
    b, me, foe = _duel(3, C.Cleric, foe_col=8, cleric_subclass=rpg.ClericSubclass.TrickeryDomain, wis=16)
    cd0 = _res(b, me, "Channel Divinity")
    b.turn(me)
    dups = _dups(b, me)
    assert len(dups) == 1, dups
    (dc, dr), (fc, fr) = b.origin(dups[0]), b.origin(foe)
    assert max(abs(dc - fc), abs(dr - fr)) == 1, "beside the foe"
    assert _res(b, me, "Channel Divinity") == cd0 - 1
    assert b.bm.get_agent_faction(dups[0]) == b.bm.get_agent_faction(me)
    b.turn(me)
    assert _res(b, me, "Channel Divinity") == cd0 - 1 and len(_dups(b, me)) == 1, "one illusion at a time"
    # The illusion takes no turn, and fades once its cleric is down.
    b.edit(me, hp_cur=0)
    assert b.eng.run_npc_turn(b.bm, dups[0]) == rpg.FlowStatus.Completed
    assert b.bm.placed_agents[dups[0]].removed_from_play
    print("✅ test_trickery_cleric_invokes_duplicity_beside_the_foe passed")


def test_trickery_duplicate_moves_to_flank():
    b, me, foe = _duel(3, C.Cleric, cleric_subclass=rpg.ClericSubclass.TrickeryDomain, wis=16)
    far = rpg.Cell(); far.col, far.row = 2, 5
    assert b.eng.invoke_duplicity(b.bm, me, [far]) == 1
    dup = _dups(b, me)[0]
    b.turn(me)
    (dc, dr), (fc, fr) = b.origin(dup), b.origin(foe)
    assert max(abs(dc - fc), abs(dr - fr)) == 1, ("the illusion flanks the foe", b.origin(dup))
    assert not b.eng.has_bonus_action(b.bm, me)
    print("✅ test_trickery_duplicate_moves_to_flank passed")


def test_glamour_bard_weaves_mantle_of_inspiration_once():
    b, me, foe = _duel(3, C.Bard, ally_hp=40, bard_subclass=rpg.BardCollege.Glamour, cha=16)
    uses0 = _res(b, me, "Bardic Inspiration")
    b.turn(me)
    assert b.stats(b.ally).temp_hp > 0, "the ally gains Temporary HP"
    assert _res(b, me, "Bardic Inspiration") == uses0 - 1
    assert b.eng.get_agent_conditions(b.bm, me).mantle_inspiration_used_this_combat
    assert b.stats(b.ally).bardic_inspiration_die == 0, "Glamour keeps its uses for the Mantle"
    b.turn(me)
    assert _res(b, me, "Bardic Inspiration") == uses0 - 1, "once a combat"
    print("✅ test_glamour_bard_weaves_mantle_of_inspiration_once passed")


def test_glamour_bard_commands_under_mantle_of_majesty():
    b, me, foe = _duel(6, C.Bard, ally_hp=40, bard_subclass=rpg.BardCollege.Glamour, cha=18)
    _caster(b, me, 5, ["Command"])
    b.edit(foe, wis=1)
    maj0 = _res(b, me, "Mantle of Majesty")
    b.turn(me)                                       # turn 1: Mantle of Inspiration
    assert _res(b, me, "Mantle of Majesty") == maj0
    lines = _logged_turn(b, me)                      # turn 2: the Mantle opens with a free Command
    assert _res(b, me, "Mantle of Majesty") == maj0 - 1
    assert b.stats(me).mantle_majesty_turns > 0
    # The word follows the W8a rule: the unarmed Ogre stands in the Squire's reach, so Grovel.
    assert any("Command (Grovel)" in ln for ln in lines), [ln for ln in lines if "Command" in ln]
    slots = list(b.stats(me).spell_slots_remaining)
    b.eng.tick_agent_conditions_for_caster(b.bm, me)   # the round passes
    lines = _logged_turn(b, me)                      # turn 3: Command again, no use, no slot
    assert any(ln.startswith("Command (") for ln in lines), [ln for ln in lines if "Command" in ln]
    assert _res(b, me, "Mantle of Majesty") == maj0 - 1
    assert list(b.stats(me).spell_slots_remaining) == slots
    assert b.eng.get_agent_conditions(b.bm, me).concentrating, "the Mantle's concentration holds"
    print("✅ test_glamour_bard_commands_under_mantle_of_majesty passed")


def _life_cleric(hurt):
    """A Life Cleric (level 5: 25-HP pool) with two allies at 40 HP max, `hurt` of them at 5 HP."""
    b = Board()
    me = b.add("Cleric", 5, 5, faction=1, hp=40)
    foe = b.add("Ogre", 6, 5, faction=2, hp=500)
    allies = [b.add("A", 4, 5, faction=1, hp=40), b.add("B", 5, 4, faction=1, hp=40)]
    for a in allies[:hurt]:
        b.edit(a, hp_cur=5)
    s = b.stats(me)
    s.character_class = C.Cleric; s.char_level = 5; s.wis = 16
    s.cleric_subclass = rpg.ClericSubclass.LifeDomain
    s.initialize_class_resources(C.Cleric, 5)
    b.eng.set_agent_stats(b.bm, me, s)
    b.arm_melee(me)
    b.automate(me)
    return b, me, foe, allies


def test_life_cleric_preserves_life():
    b, me, foe, allies = _life_cleric(hurt=2)
    cd0, hp0 = _res(b, me, "Channel Divinity"), b.stats(foe).hp_cur
    d = b.turn(me)
    assert _res(b, me, "Channel Divinity") == cd0 - 1
    assert [b.stats(a).hp_cur for a in allies] == [20, 15], [b.stats(a).hp_cur for a in allies]   # 15 + 10 = the 25-HP pool
    assert b.stats(foe).hp_cur == hp0, "Preserve Life is the turn's Action"
    assert d.macro_text == "Preserve Life" and d.agent_idx == me
    print("✅ test_life_cleric_preserves_life passed")


def test_no_preserve_life_for_one_hurt_ally():
    b, me, foe, allies = _life_cleric(hurt=1)
    cd0 = _res(b, me, "Channel Divinity")
    b.turn(me)
    assert _res(b, me, "Channel Divinity") == cd0
    print("✅ test_no_preserve_life_for_one_hurt_ally passed")


def test_clockwork_sorcerer_wards_an_engaged_ally():
    b, me, foe = _duel(6, C.Sorcerer, foe_col=9, ally_hp=40,
                       sorcerer_subclass=rpg.SorcererSubclass.Clockwork, cha=16)
    b.bm.set_agent_position(b.ally, _cell(8, 5))     # beside the foe, 15 ft from the Sorcerer
    _caster(b, me, 5, ["Haste"])
    a = rpg.SpellAction(); a.caster_idx = me; a.spell_idx = 0; a.slot_level = 3; a.target_indices = [b.ally]
    assert b.eng.execute_spell(b.bm, a).valid
    sp0 = _res(b, me, "Sorcery Points")
    d = b.turn(me)
    assert b.stats(b.ally).bastion_ward > 0, "the engaged ally is warded"
    assert _res(b, me, "Sorcery Points") == sp0 - min(5, sp0)
    assert d.macro_text == "Bastion of Law"
    print("✅ test_clockwork_sorcerer_wards_an_engaged_ally passed")


def _cell(col, row):
    c = rpg.Cell(); c.col, c.row = col, row
    return c


def test_eldritch_knight_swaps_an_attack_for_a_cantrip():
    b, me, foe = _duel(7, C.Fighter, fighter_subclass=rpg.FighterSubclass.EldritchKnight, intel=16)
    _caster(b, me, 3, ["Fire Bolt", "Shocking Grasp"], slots=(4, 2))
    lines = _logged_turn(b, me)
    assert any("War Magic" in ln and "Shocking Grasp" in ln for ln in lines), \
        [ln for ln in lines if "War Magic" in ln]
    assert b.eng.get_agent_conditions(b.bm, me).war_magic_used
    print("✅ test_eldritch_knight_swaps_an_attack_for_a_cantrip passed")


# ── 5c.4: Protective Field, Portent ─────────────────────────────────────────

def _psi_board(psi_col):
    """An automated Ogre beside a Squire (both easy to hit), and a level-3 Psi Warrior on the
    Squire's side at column `psi_col` (the Squire stands at 5)."""
    b = Board()
    ally = b.add("Squire", 5, 5, faction=1, hp=60)
    psi = b.add("Psi", psi_col, 5, faction=1, hp=60)
    foe = b.add("Ogre", 6, 5, faction=2, hp=500)
    s = b.stats(psi)
    s.character_class = C.Fighter
    s.char_level = 3
    s.fighter_subclass = rpg.FighterSubclass.PsiWarrior
    s.intel = 16
    s.initialize_class_resources(C.Fighter, 3)
    b.eng.set_agent_stats(b.bm, psi, s)
    b.edit(ally, base_ac=1)
    b.edit(foe, str=18)
    b.arm_melee(foe)
    b.automate(foe)
    return b, ally, psi, foe


def _turn_taking(b, idx, feature):
    """Run idx's turn, taking every offered `feature` reaction; returns the windows that offered it."""
    seen = []
    b.eng.begin_turn(b.bm, idx)
    status = b.eng.run_npc_turn(b.bm, idx)
    while status == rpg.FlowStatus.AwaitingDecision:
        ctx = b.eng.pending_decision().ctx
        resp = rpg.ReactionResponse(); resp.option = -1
        for i, o in enumerate(ctx.options):
            if o.feature == feature:
                resp.option = i
                seen.append((ctx.reactor_idx, ctx.damage))
        b.eng.submit_decision(b.bm, resp)
        status = b.eng.run_npc_turn(b.bm, idx)
    return seen


def test_psi_warrior_shields_an_ally_with_protective_field():
    b, ally, psi, foe = _psi_board(psi_col=2)          # 15 ft from the Squire, out of the Ogre's reach
    pe0, hp0 = _res(b, psi, "Psionic Energy"), b.stats(ally).hp_cur
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    seen = _turn_taking(b, foe, "ProtectiveField")
    lines = log.flush()
    assert seen and seen[0][0] == psi and seen[0][1] > 0, seen
    assert _res(b, psi, "Psionic Energy") == pe0 - 1
    assert b.eng.get_agent_conditions(b.bm, psi).reaction_used
    cut = [ln for ln in lines if "Protective Field" in ln and "Squire" in ln]
    assert cut, [ln for ln in lines if "Protective" in ln]
    assert b.stats(ally).hp_cur > hp0 - seen[0][1], "the cut comes off before the damage lands"
    print("✅ test_psi_warrior_shields_an_ally_with_protective_field passed")


def test_psi_warrior_shields_itself():
    b, ally, psi, foe = _psi_board(psi_col=7)          # beside the Ogre, on its other side
    b.edit(ally, hp_cur=0)                              # only the Psi Warrior is left to hit
    c = b.eng.get_agent_conditions(b.bm, ally); c.dead = True
    b.eng.set_agent_conditions(b.bm, ally, c)
    b.edit(psi, base_ac=1)
    pe0 = _res(b, psi, "Psionic Energy")
    seen = _turn_taking(b, foe, "ProtectiveField")
    assert seen and seen[0][0] == psi, seen
    assert _res(b, psi, "Psionic Energy") == pe0 - 1
    print("✅ test_psi_warrior_shields_itself passed")


def test_no_protective_field_beyond_30_ft():
    b, ally, psi, foe = _psi_board(psi_col=12)          # 35 ft from the Squire
    assert not b.eng.can_protective_field(b.bm, psi, ally)
    assert b.eng.can_protective_field(b.bm, psi, psi)
    assert not b.eng.can_protective_field(b.bm, psi, foe), "never for an enemy"
    assert not _turn_taking(b, foe, "ProtectiveField")
    print("✅ test_no_protective_field_beyond_30_ft passed")


def _diviner(dice, foe_wis=10):
    b, me, foe = _duel(3, C.Wizard, wizard_subclass=rpg.WizardSubclass.Diviner, intel=18)
    _caster(b, me, 3, ["Hold Person", "Fire Bolt"])
    b.edit(foe, wis=foe_wis)
    b.edit(me, portent_dice=list(dice))
    return b, me, foe


def _cast(b, me, foe, spell_idx=0):
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.target_indices = me, spell_idx, [foe]
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.eng.resolve_cast(b.bm, a)
    return log.flush()


def test_diviner_portents_the_save_against_its_control_spell():
    b, me, foe = _diviner([2, 19])
    b.eng.begin_turn(b.bm, me)
    pd0 = _res(b, me, "Portent Dice")
    lines = _cast(b, me, foe)
    assert any("uses Portent" in ln for ln in lines), lines
    assert any("foretold 2" in ln for ln in lines), [ln for ln in lines if "Portent" in ln]
    assert list(b.stats(me).portent_dice) == [19], "the low die is spent, the high one kept"
    assert _res(b, me, "Portent Dice") == pd0 - 1
    # Once a turn: a second control cast this turn rolls normally.
    lines = _cast(b, me, foe)
    assert not any("uses Portent" in ln for ln in lines)
    print("✅ test_diviner_portents_the_save_against_its_control_spell passed")


def test_diviner_keeps_portent_it_cannot_use():
    b, me, foe = _diviner([15], foe_wis=10)            # 15 + 0 meets the DC: the die can't make it fail
    b.eng.begin_turn(b.bm, me)
    pd0 = _res(b, me, "Portent Dice")
    assert not any("uses Portent" in ln for ln in _cast(b, me, foe))
    b, me, foe = _diviner([1])
    b.eng.begin_turn(b.bm, me)
    assert not any("uses Portent" in ln for ln in _cast(b, me, foe, spell_idx=1)), "not on an attack cantrip"
    assert list(b.stats(me).portent_dice) == [1]
    assert _res(b, me, "Portent Dice") == pd0
    print("✅ test_diviner_keeps_portent_it_cannot_use passed")


# ── 5c.5: Projected Ward, Sculpt Spells, Call Lightning ──────────────────────

def _abjurer_board(abj_col, ward=20, automated=False):
    """The Psi board's Ogre and Squire, with a level-6 Abjurer (ward `ward`) at column `abj_col`."""
    b = Board()
    ally = b.add("Squire", 5, 5, faction=1, hp=60)
    abj = b.add("Abjurer", abj_col, 5, faction=1, hp=60)
    foe = b.add("Ogre", 6, 5, faction=2, hp=500)
    s = b.stats(abj)
    s.character_class = C.Wizard
    s.char_level = 6
    s.wizard_subclass = rpg.WizardSubclass.Abjurer
    s.intel = 16
    s.initialize_class_resources(C.Wizard, 6)
    s.temp_hp = ward
    b.eng.set_agent_stats(b.bm, abj, s)
    b.edit(ally, base_ac=1)
    b.edit(foe, str=18)
    b.arm_melee(foe)
    b.automate(foe)
    if automated:
        b.automate(abj)
    return b, ally, abj, foe


def test_abjurer_projects_its_ward_over_an_ally():
    b, ally, abj, foe = _abjurer_board(abj_col=2)
    hp0 = b.stats(ally).hp_cur
    seen = _turn_taking(b, foe, "ProjectedWard")
    assert seen and seen[0][0] == abj and seen[0][1] > 0, seen
    assert b.stats(abj).temp_hp == 20 - seen[0][1], "the ward soaks the whole hit"
    assert b.stats(ally).hp_cur == hp0, "nothing gets through a ward bigger than the hit"
    assert b.eng.get_agent_conditions(b.bm, abj).reaction_used
    print("✅ test_abjurer_projects_its_ward_over_an_ally passed")


def test_projected_ward_gates():
    b, ally, abj, foe = _abjurer_board(abj_col=2)
    assert b.eng.can_projected_ward(b.bm, abj, ally)
    assert not b.eng.can_projected_ward(b.bm, abj, abj), "its own ward already shields it"
    assert not b.eng.can_projected_ward(b.bm, abj, foe), "never for an enemy"
    b.edit(abj, temp_hp=0)
    assert not b.eng.can_projected_ward(b.bm, abj, ally), "no ward, nothing to project"
    b, ally, abj, foe = _abjurer_board(abj_col=12)      # 35 ft from the Squire
    assert not b.eng.can_projected_ward(b.bm, abj, ally)
    b, ally, abj, foe = _abjurer_board(abj_col=2)
    b.edit(abj, char_level=5)
    s = b.stats(abj); s.initialize_class_resources(C.Wizard, 5); s.temp_hp = 20
    b.eng.set_agent_stats(b.bm, abj, s)
    assert not b.eng.can_projected_ward(b.bm, abj, ally), "a level-6 feature"
    print("✅ test_projected_ward_gates passed")


def _fireball_at(b, caster, col, row, slot=3):
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level = caster, 0, slot
    a.aoe_col, a.aoe_row = col, row
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    r = b.eng.resolve_cast(b.bm, a)
    return r, log.flush()


def test_automated_abjurer_wards_spell_damage():
    b, ally, abj, foe = _abjurer_board(abj_col=10, ward=60, automated=True)
    _caster(b, foe, 3, ["Fireball"])
    hp0 = b.stats(ally).hp_cur
    r, lines = _fireball_at(b, foe, 2, 5)               # the Squire inside; the Ogre, Abjurer outside
    assert r.valid
    assert any("Projected Ward" in ln and "Squire" in ln for ln in lines), lines
    assert b.stats(ally).hp_cur == hp0, "a 60-point ward soaks a Fireball"
    assert b.stats(abj).temp_hp < 60
    # A human Abjurer isn't asked in the middle of a spell.
    b, ally, abj, foe = _abjurer_board(abj_col=10, ward=60)
    _caster(b, foe, 3, ["Fireball"])
    hp0 = b.stats(ally).hp_cur
    r, lines = _fireball_at(b, foe, 2, 5)
    assert not any("Projected Ward" in ln for ln in lines)
    assert b.stats(ally).hp_cur < hp0 and b.stats(abj).temp_hp == 60
    print("✅ test_automated_abjurer_wards_spell_damage passed")


def _evoker_board(level):
    b = Board()
    me = b.add("Evoker", 1, 5, faction=1, hp=60)
    ally = b.add("Squire", 6, 5, faction=1, hp=60)
    foe = b.add("Ogre", 7, 5, faction=2, hp=500)
    s = b.stats(me)
    s.character_class = C.Wizard
    s.char_level = level
    s.wizard_subclass = rpg.WizardSubclass.Evoker
    s.intel = 18
    s.initialize_class_resources(C.Wizard, level)
    b.eng.set_agent_stats(b.bm, me, s)
    _caster(b, me, 3, ["Fireball"])
    return b, me, ally, foe


def test_evoker_sculpts_its_ally_out_of_a_fireball():
    b, me, ally, foe = _evoker_board(6)
    hp0, foe0 = b.stats(ally).hp_cur, b.stats(foe).hp_cur
    r, lines = _fireball_at(b, me, 7, 5)
    assert r.valid
    assert any("Sculpt Spells" in ln and "Squire" in ln for ln in lines), lines
    assert b.stats(ally).hp_cur == hp0, "a sculpted ally is unaffected"
    assert b.stats(foe).hp_cur < foe0
    b, me, ally, foe = _evoker_board(5)                  # Sculpt Spells is level 6 (SRD 5.2)
    hp0 = b.stats(ally).hp_cur
    r, lines = _fireball_at(b, me, 7, 5)
    assert not any("Sculpt Spells" in ln for ln in lines)
    assert b.stats(ally).hp_cur < hp0
    print("✅ test_evoker_sculpts_its_ally_out_of_a_fireball passed")


def test_sculpt_spells_picks_cap_and_school():
    b, me, ally, foe = _evoker_board(6)
    a2 = b.add("Page", 6, 6, faction=1, hp=60)
    a3 = b.add("Groom", 6, 4, faction=1, hp=60)
    hands = _load_spell("Burning Hands")                 # an Evocation, level 1: 2 creatures
    picks = list(b.eng.sculpt_spells_picks(b.bm, me, hands, 1, [foe, ally, a2, a3, me], []))
    assert picks == [ally, a2], picks
    assert list(b.eng.sculpt_spells_picks(b.bm, me, hands, 1, [ally, a2, a3], [ally])) == [a2, a3]
    assert list(b.eng.sculpt_spells_picks(b.bm, me, hands, 3, [ally, a2, a3], [])) == [ally, a2, a3]
    assert not list(b.eng.sculpt_spells_picks(b.bm, me, _load_spell("Sleep"), 1, [ally], [])), \
        "Enchantment: no Sculpt"
    print("✅ test_sculpt_spells_picks_cap_and_school passed")


def _druid_board(ally_by_foe=False):
    b = Board()
    me = b.add("Druid", 1, 5, faction=1, hp=60)
    foe = b.add("Ogre", 8, 5, faction=2, hp=500)
    foe2 = b.add("Ogre 2", 8, 9, faction=2, hp=500)
    if ally_by_foe:
        b.ally = b.add("Squire", 8, 6, faction=1, hp=60)
    s = b.stats(me)
    s.character_class = C.Druid
    s.char_level = 5
    s.wis = 16
    s.initialize_class_resources(C.Druid, 5)
    b.eng.set_agent_stats(b.bm, me, s)
    _caster(b, me, 4, ["Call Lightning"], slots=(4, 3, 2))
    return b, me, foe, foe2


def test_call_lightning_storm_rebolts_without_a_slot():
    b, me, foe, foe2 = _druid_board()
    b.eng.begin_turn(b.bm, me)
    r, lines = _fireball_at(b, me, 8, 5)                # cast it at the first Ogre, 3rd-level slot
    assert r.valid
    c = b.eng.get_agent_conditions(b.bm, me)
    assert c.concentrating and c.concentrating_on == "Call Lightning"
    assert (c.call_lightning_slot, c.call_lightning_col, c.call_lightning_row) == (3, 8, 5)
    assert list(b.stats(me).spell_slots_remaining[:3]) == [4, 3, 1]
    assert [t.target_idx for t in r.target_results] == [foe], "a 5-ft burst: only the Ogre"
    assert b.eng.call_lightning_spell_idx(b.bm, me) == 0
    # Next turn: the storm holds, and a bolt costs no slot.
    b.eng.begin_turn(b.bm, me)
    assert b.eng.get_agent_conditions(b.bm, me).concentrating
    hp0 = b.stats(foe2).hp_cur
    r = b.eng.call_lightning_bolt(b.bm, me, 8, 9)
    assert r.valid and b.stats(foe2).hp_cur < hp0
    assert list(b.stats(me).spell_slots_remaining[:3]) == [4, 3, 1]
    c = b.eng.get_agent_conditions(b.bm, me)
    assert c.concentrating and (c.call_lightning_col, c.call_lightning_row) == (8, 5), "the cloud stays put"
    # More than 60 ft from the cloud: refused.
    c.call_lightning_col = -20; b.eng.set_agent_conditions(b.bm, me, c)
    assert not b.eng.call_lightning_bolt(b.bm, me, 8, 9).valid
    # No storm, no bolt.
    c.concentrating = False; c.concentrating_on = ""; b.eng.set_agent_conditions(b.bm, me, c)
    assert b.eng.call_lightning_spell_idx(b.bm, me) == -1
    assert not b.eng.call_lightning_bolt(b.bm, me, 8, 5).valid
    print("✅ test_call_lightning_storm_rebolts_without_a_slot passed")


def test_automated_caster_bolts_from_its_storm():
    b, me, foe, foe2 = _druid_board()
    b.automate(me)
    b.eng.begin_turn(b.bm, me)
    assert _fireball_at(b, me, 8, 5)[0].valid
    slots = list(b.stats(me).spell_slots_remaining[:3])
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    lines = log.flush()
    assert any("another bolt" in ln for ln in lines), lines
    assert list(b.stats(me).spell_slots_remaining[:3]) == slots, "a bolt is no cast"
    assert b.eng.get_agent_conditions(b.bm, me).concentrating_on == "Call Lightning"
    print("✅ test_automated_caster_bolts_from_its_storm passed")


def test_no_bolt_onto_an_ally():
    b, me, foe, foe2 = _druid_board(ally_by_foe=True)
    b.automate(me)
    b.edit(foe2, hp_cur=0)
    c = b.eng.get_agent_conditions(b.bm, foe2); c.dead = True; b.eng.set_agent_conditions(b.bm, foe2, c)
    c = b.eng.get_agent_conditions(b.bm, me)
    c.concentrating, c.concentrating_on = True, "Call Lightning"
    c.call_lightning_slot, c.call_lightning_col, c.call_lightning_row = 3, 8, 5
    b.eng.set_agent_conditions(b.bm, me, c)
    b.eng.begin_turn(b.bm, me)
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    assert not any("another bolt" in ln for ln in log.flush()), "the only enemy stands beside an ally"
    print("✅ test_no_bolt_onto_an_ally passed")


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
    test_automated_rogue_sneak_attacks_once_a_turn()
    test_no_sneak_attack_without_a_qualifier()
    test_open_hand_monk_stuns_then_flurries()
    test_monk_with_no_focus_uses_martial_arts()
    test_mercy_monk_harms_and_heals_in_the_flurry()
    test_mercy_monk_heals_while_closing_in()
    test_shadow_monk_steps_beside_its_target()
    test_elements_monk_bursts_two_enemies()
    test_elements_monk_holds_the_burst_for_one_enemy()
    test_hasted_creature_takes_one_more_attack()
    test_use_haste_action_binding()
    test_war_cleric_takes_the_war_priest_attack()
    test_celestial_warlock_sends_healing_light()
    test_no_healing_light_without_a_wounded_ally()
    test_bard_inspires_an_ally()
    test_holder_spends_its_die_on_a_miss()
    test_soulknife_throws_the_second_blade()
    test_archfey_steps_away_from_an_adjacent_enemy()
    test_archfey_stays_put_with_no_enemy_adjacent()
    test_moon_druid_wild_shapes_and_bites()
    test_trickery_cleric_invokes_duplicity_beside_the_foe()
    test_trickery_duplicate_moves_to_flank()
    test_glamour_bard_weaves_mantle_of_inspiration_once()
    test_glamour_bard_commands_under_mantle_of_majesty()
    test_life_cleric_preserves_life()
    test_no_preserve_life_for_one_hurt_ally()
    test_clockwork_sorcerer_wards_an_engaged_ally()
    test_eldritch_knight_swaps_an_attack_for_a_cantrip()
    test_psi_warrior_shields_an_ally_with_protective_field()
    test_psi_warrior_shields_itself()
    test_no_protective_field_beyond_30_ft()
    test_diviner_portents_the_save_against_its_control_spell()
    test_diviner_keeps_portent_it_cannot_use()
    test_abjurer_projects_its_ward_over_an_ally()
    test_projected_ward_gates()
    test_automated_abjurer_wards_spell_damage()
    test_evoker_sculpts_its_ally_out_of_a_fireball()
    test_sculpt_spells_picks_cap_and_school()
    test_call_lightning_storm_rebolts_without_a_slot()
    test_automated_caster_bolts_from_its_storm()
    test_no_bolt_onto_an_ally()
    print("\nAll NPC rider tests passed!")
