#!/usr/bin/env python3
"""Automated turns activate their buffs (NPC_LEARNING_PLAN.md Step 5b).

5b.1 (A1, A2): Hex is a bonus-action spell; the engine's buff entry points charge their own
bonus action and refuse when it is spent, and Rage's Instinctive Pounce reaches the agent's
own movement budget.

5b.2 (S2-S5, A3-A5): the turn-start buff phase. On an imminent-combat turn an automated actor
fires one bonus-action buff (rage/form → weapon buff → target mark) and any free one, never
re-fires it while it runs, respects concentration, leaves the bonus action to a bonus-action
heal or a Cunning Action Dash that brings an enemy into reach, still moves its full speed, and
takes Sacred Weapon / Vow of Enmity free with the Attack action. The buffs are recorded on the
decision, the trace and the Playback HUD. Both sides (S1): a PC-faction agent buffs too.
"""

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
import playback
import sim_trace
from test_helpers import (setup_battle_map, setup_combat_engine,
                          create_test_agent, add_agent_to_battle, create_melee_weapon)
from test_cantrip_scaling import _load_spell

S = rpg.NpcAutomationStrategy


# ── Board helpers ────────────────────────────────────────────────────────────

class Board:
    """A battle map whose factions survive apply_agent_configs (it rebuilds the roster)."""

    def __init__(self):
        self.bm = setup_battle_map()
        self.eng = setup_combat_engine()
        self.factions = {}

    def add(self, name, col, row, faction, hp=200):
        idx = add_agent_to_battle(self.eng, self.bm, create_test_agent(name, col, row), hp=hp)
        self.factions[idx] = faction
        for i, f in self.factions.items():
            self.bm.set_agent_faction(i, f)
        return idx

    def stats(self, idx):
        return self.eng.get_agent_stats(self.bm, idx)

    def edit(self, idx, **kw):
        s = self.stats(idx)
        for k, v in kw.items():
            setattr(s, k, v)
        self.eng.set_agent_stats(self.bm, idx, s)

    def arm_melee(self, idx, name=None):
        w = create_melee_weapon(); w.proficient = True
        if name:
            w.name = name
        self.eng.set_agent_weapons(self.bm, idx, [w, rpg.Weapon(), rpg.Weapon()])

    def automate(self, idx, strategy=S.Simple):
        self.bm.set_agent_npc_automated(idx, True)
        self.bm.set_agent_npc_automation_strategy(idx, strategy)

    def turn(self, idx):
        """begin_turn + run_npc_turn to completion (skipping any reaction it parks on)."""
        self.eng.begin_turn(self.bm, idx)
        status = self.eng.run_npc_turn(self.bm, idx)
        while status == rpg.FlowStatus.AwaitingDecision:
            resp = rpg.ReactionResponse(); resp.option = -1
            self.eng.submit_decision(self.bm, resp)
            status = self.eng.run_npc_turn(self.bm, idx)
        return self.eng.last_npc_decision()

    def buffs(self, d=None):
        d = d or self.eng.last_npc_decision()
        return [(b.name, b.target) for b in d.buffs]

    def origin(self, idx):
        o = self.bm.placed_agents[idx].origin
        return (o.col, o.row)


def _barbarian(b, idx, level=7):
    s = b.stats(idx)
    s.character_class = rpg.CharacterClass.Barbarian
    s.char_level = level
    s.barbarian_subclass = rpg.BarbianSubclass.Berserker
    s.str = 18
    s.speed_walk = 30
    s.initialize_class_resources(rpg.CharacterClass.Barbarian, level)
    b.eng.set_agent_stats(b.bm, idx, s)
    b.arm_melee(idx)


def _rage_uses(b, idx):
    return b.stats(idx).get_resource("Rage").current


def _spellcaster(b, idx, cls, level, spells, slots=(4, 3, 3)):
    s = b.stats(idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 4   # WIS
    s.wis = 16
    s.add_class_level(cls, level)
    s.spell_slots_remaining = list(slots) + [0] * (9 - len(slots))
    b.eng.set_agent_stats(b.bm, idx, s)
    b.eng.set_agent_spells(b.bm, idx, [_load_spell(n) for n in spells])


# ── 5b.1: A1 Hex data, A2 the engine charges the bonus action ───────────────

def test_hex_is_a_bonus_action_spell():
    assert _load_spell("Hex").casting_time == rpg.CastingTime.BonusAction
    print("✅ test_hex_is_a_bonus_action_spell passed")


def test_activate_rage_charges_the_bonus_action():
    b = Board()
    barb = b.add("Barb", 2, 5, 1)
    _barbarian(b, barb)
    b.eng.begin_turn(b.bm, barb)
    uses = _rage_uses(b, barb)
    assert b.eng.activate_rage(b.bm, barb)
    assert not b.eng.has_bonus_action(b.bm, barb), "Rage spends the Bonus Action"
    assert _rage_uses(b, barb) == uses - 1
    assert not b.eng.activate_rage(b.bm, barb), "already raging"
    b.eng.end_rage(b.bm, barb)
    assert not b.eng.activate_rage(b.bm, barb), "no Bonus Action left this turn"
    assert _rage_uses(b, barb) == uses - 1, "a refused Rage spends no use"
    s = b.stats(barb); r = s.get_resource("Rage"); r.current = 0
    s.resources["Rage"] = r; b.eng.set_agent_stats(b.bm, barb, s)
    b.eng.reset_bonus_actions(b.bm, barb)
    assert not b.eng.activate_rage(b.bm, barb), "no Rage use left"
    print("✅ test_activate_rage_charges_the_bonus_action passed")


def test_instinctive_pounce_reaches_the_agents_own_budget():
    b = Board()
    barb = b.add("Barb", 2, 5, 1)
    _barbarian(b, barb, level=7)
    b.eng.begin_turn(b.bm, barb)
    b.bm.placed_agents[barb].init_movement(30)
    assert b.eng.activate_rage(b.bm, barb)
    assert b.bm.placed_agents[barb].walk_remaining == 45, "L7 Instinctive Pounce: +half speed this turn"
    print("✅ test_instinctive_pounce_reaches_the_agents_own_budget passed")


def test_innate_sorcery_charges_the_bonus_action():
    b = Board()
    sorc = b.add("Sorc", 2, 5, 1)
    s = b.stats(sorc)
    s.add_class_level(rpg.CharacterClass.Sorcerer, 3)
    s.initialize_class_resources(rpg.CharacterClass.Sorcerer, 3)
    b.eng.set_agent_stats(b.bm, sorc, s)
    b.eng.begin_turn(b.bm, sorc)
    assert b.eng.activate_innate_sorcery(b.bm, sorc)
    assert not b.eng.has_bonus_action(b.bm, sorc)
    assert not b.eng.activate_innate_sorcery(b.bm, sorc), "already active"
    print("✅ test_innate_sorcery_charges_the_bonus_action passed")


# ── 5b.2: the buff phase ─────────────────────────────────────────────────────

def test_rage_fires_when_combat_is_imminent_and_the_barbarian_still_moves_and_attacks():
    b = Board()
    barb = b.add("Barb", 2, 5, 1)
    orc = b.add("Orc", 6, 5, 2)
    _barbarian(b, barb, level=7)
    b.arm_melee(orc)
    b.automate(barb)
    uses = _rage_uses(b, barb)
    d = b.turn(barb)
    assert b.buffs(d) == [("Rage", -1)], b.buffs(d)
    assert b.eng.get_agent_conditions(b.bm, barb).raging
    assert _rage_uses(b, barb) == uses - 1
    (c, r), (oc, orr) = b.origin(barb), b.origin(orc)
    assert max(abs(c - oc), abs(r - orr)) == 1, f"walked in to strike: {b.origin(barb)}"
    # 30 ft seeded + 15 ft Instinctive Pounce - 15 ft walked: without the Pounce at most 15 ft would
    # be left. More than that means it survived the turn's movement seeding (A5).
    assert b.bm.placed_agents[barb].walk_remaining > 15, b.bm.placed_agents[barb].walk_remaining
    assert "Rage → " in playback.decision_text(sim_trace.decision_to_dict(d))
    assert sim_trace.decision_to_dict(d)["buffs"] == [{"name": "Rage", "target": -1}]
    # Next turn it is still raging: no second Rage.
    d = b.turn(barb)
    assert b.buffs(d) == [], b.buffs(d)
    assert _rage_uses(b, barb) == uses - 1
    print("✅ test_rage_fires_when_combat_is_imminent_and_the_barbarian_still_moves_and_attacks passed")


def test_no_buff_when_nothing_is_imminent():
    b = Board()
    barb = b.add("Barb", 0, 0, 1)
    b.add("Orc", 11, 11, 2)   # 11 cells: beyond a 30-ft move + 5-ft reach
    _barbarian(b, barb, level=3)
    b.automate(barb)
    d = b.turn(barb)
    assert b.buffs(d) == [], b.buffs(d)
    assert not b.eng.get_agent_conditions(b.bm, barb).raging
    print("✅ test_no_buff_when_nothing_is_imminent passed")


def test_pc_side_agent_buffs_too():
    """S1: the phase is in the shared turn code; a PC-faction automated barbarian rages."""
    b = Board()
    barb = b.add("Barb", 2, 5, 1)
    orc = b.add("Orc", 4, 5, 2)
    _barbarian(b, barb, level=3)
    b.edit(barb, is_npc=False)
    b.edit(orc, is_npc=True)
    b.automate(barb)
    assert b.buffs(b.turn(barb)) == [("Rage", -1)]
    print("✅ test_pc_side_agent_buffs_too passed")


def test_hunters_mark_on_the_target_and_concentration_is_respected():
    b = Board()
    ranger = b.add("Ranger", 1, 1, 1)
    wolf = b.add("Wolf", 8, 1, 2)
    _spellcaster(b, ranger, rpg.CharacterClass.Ranger, 2, ["Hunter's Mark"])
    b.arm_melee(ranger)
    b.automate(ranger)
    d = b.turn(ranger)
    assert b.buffs(d) == [("Hunter's Mark", wolf)], b.buffs(d)
    c = b.eng.get_agent_conditions(b.bm, ranger)
    assert c.concentrating and c.concentrating_on == "Hunter's Mark"
    assert b.stats(ranger).hunters_mark_target == wolf
    assert b.stats(ranger).spell_slots_remaining[0] == 3, "an automated PC pays a slot"
    # Next turn: concentrating, so no recast.
    d = b.turn(ranger)
    assert b.buffs(d) == [], b.buffs(d)
    assert b.stats(ranger).spell_slots_remaining[0] == 3
    print("✅ test_hunters_mark_on_the_target_and_concentration_is_respected passed")


def test_hex_fires_as_a_bonus_action_mark():
    b = Board()
    lock = b.add("Lock", 1, 1, 1)
    imp = b.add("Imp", 6, 1, 2)
    _spellcaster(b, lock, rpg.CharacterClass.Warlock, 2, ["Hex"], slots=(2,))
    b.arm_melee(lock)
    b.automate(lock)
    d = b.turn(lock)
    assert b.buffs(d) == [("Hex", imp)], b.buffs(d)
    assert b.eng.get_agent_conditions(b.bm, lock).concentrating_on == "Hex"
    print("✅ test_hex_fires_as_a_bonus_action_mark passed")


def test_a_bonus_action_heal_beats_the_buff():
    """S4: Level 4 means to spend the bonus action on Healing Word, so Hunter's Mark waits."""
    b = Board()
    cleric = b.add("Cleric", 1, 1, 1)
    hurt = b.add("Hurt", 2, 1, 1)
    b.add("Ogre", 6, 1, 2)
    _spellcaster(b, cleric, rpg.CharacterClass.Ranger, 2, ["Healing Word", "Hunter's Mark"])
    b.edit(hurt, hp_cur=0)
    b.automate(cleric, S.PreferHeal)
    d = b.turn(cleric)
    assert b.buffs(d) == [], b.buffs(d)
    assert b.stats(hurt).hp_cur > 0, "the downed ally was healed"
    print("✅ test_a_bonus_action_heal_beats_the_buff passed")


def test_a_cunning_dash_that_reaches_the_enemy_keeps_the_bonus_action():
    """S4: no enemy within a move, one within a Dash: the rogue Dashes and the mark waits."""
    b = Board()
    rogue = b.add("Rogue", 0, 5, 1)
    b.add("Orc", 10, 5, 2)         # 10 cells: past 6 + 1, inside 12 + 1
    _spellcaster(b, rogue, rpg.CharacterClass.Ranger, 2, ["Hunter's Mark"])
    b.edit(rogue, has_cunning_action=True, speed_walk=30)
    b.arm_melee(rogue)
    b.automate(rogue)
    d = b.turn(rogue)
    assert b.buffs(d) == [], b.buffs(d)
    c, r = b.origin(rogue)
    assert max(abs(c - 10), abs(r - 5)) == 1, f"dashed in: {b.origin(rogue)}"
    assert not b.eng.has_bonus_action(b.bm, rogue), "the Dash took the bonus action"
    print("✅ test_a_cunning_dash_that_reaches_the_enemy_keeps_the_bonus_action passed")


def test_shillelagh_fires_for_a_club_wielder():
    b = Board()
    druid = b.add("Druid", 2, 5, 1)
    b.add("Orc", 5, 5, 2)
    _spellcaster(b, druid, rpg.CharacterClass.Druid, 1, ["Shillelagh"], slots=(2,))
    b.arm_melee(druid, name="Quarterstaff")
    b.automate(druid)
    d = b.turn(druid)
    assert b.buffs(d) == [("Shillelagh", -1)], b.buffs(d)
    assert b.stats(druid).shillelagh_turns > 0
    c, r = b.origin(druid)
    assert max(abs(c - 5), abs(r - 5)) == 1, f"still walked in: {b.origin(druid)}"
    print("✅ test_shillelagh_fires_for_a_club_wielder passed")


def test_rage_outranks_the_weapon_buff_and_the_mark():
    """S4 order: a barbarian who also knows Hunter's Mark rages first; one bonus-action buff a turn."""
    b = Board()
    barb = b.add("Barb", 2, 5, 1)
    b.add("Orc", 4, 5, 2)
    _barbarian(b, barb, level=3)
    s = b.stats(barb)
    s.can_cast_spell = True; s.spellcasting_ability = 4; s.wis = 14
    s.spell_slots_remaining = [2] + [0] * 8
    b.eng.set_agent_stats(b.bm, barb, s)
    b.eng.set_agent_spells(b.bm, barb, [_load_spell("Hunter's Mark")])
    b.automate(barb)
    d = b.turn(barb)
    assert b.buffs(d) == [("Rage", -1)], b.buffs(d)
    assert not b.eng.get_agent_conditions(b.bm, barb).concentrating
    print("✅ test_rage_outranks_the_weapon_buff_and_the_mark passed")


def _paladin(b, idx, oath, level=3):
    s = b.stats(idx)
    s.character_class = rpg.CharacterClass.Paladin
    s.char_level = level
    s.paladin_oath = oath
    s.str = 16; s.cha = 16
    s.initialize_class_resources(rpg.CharacterClass.Paladin, level)
    b.eng.set_agent_stats(b.bm, idx, s)
    b.arm_melee(idx)


def test_sacred_weapon_is_free_with_the_attack_action():
    """A3: Sacred Weapon rides on the Attack action and leaves the bonus action unspent."""
    b = Board()
    pal = b.add("Pal", 2, 5, 1)
    b.add("Orc", 3, 5, 2)
    _paladin(b, pal, rpg.PaladinOath.OathOfDevotion)
    co = b.stats(pal).get_resource("Channel Oath").current
    b.automate(pal)
    d = b.turn(pal)
    assert ("Sacred Weapon", -1) in b.buffs(d), b.buffs(d)
    assert b.stats(pal).sacred_weapon_turns > 0
    assert b.stats(pal).get_resource("Channel Oath").current == co - 1
    assert b.eng.has_bonus_action(b.bm, pal), "free: the bonus action is still there"
    d = b.turn(pal)
    assert ("Sacred Weapon", -1) not in b.buffs(d), "not re-fired while it glows"
    print("✅ test_sacred_weapon_is_free_with_the_attack_action passed")


def test_vow_of_enmity_on_the_swing_target():
    b = Board()
    pal = b.add("Pal", 2, 5, 1)
    orc = b.add("Orc", 3, 5, 2)
    _paladin(b, pal, rpg.PaladinOath.OathOfVengeance)
    b.automate(pal)
    d = b.turn(pal)
    assert ("Vow of Enmity", orc) in b.buffs(d), b.buffs(d)
    assert b.stats(pal).vow_of_enmity_target == orc
    assert b.eng.has_bonus_action(b.bm, pal)
    print("✅ test_vow_of_enmity_on_the_swing_target passed")


def test_tides_of_chaos_is_free_and_stacks_with_a_bonus_action_buff():
    b = Board()
    sorc = b.add("Sorc", 2, 5, 1)
    b.add("Orc", 4, 5, 2)
    s = b.stats(sorc)
    s.add_class_level(rpg.CharacterClass.Sorcerer, 3)
    s.sorcerer_subclass = rpg.SorcererSubclass.WildMagic
    s.initialize_class_resources(rpg.CharacterClass.Sorcerer, 3)
    b.eng.set_agent_stats(b.bm, sorc, s)
    b.arm_melee(sorc)
    b.automate(sorc)
    d = b.turn(sorc)
    assert b.buffs(d) == [("Tides of Chaos", -1), ("Innate Sorcery", -1)], b.buffs(d)
    print("✅ test_tides_of_chaos_is_free_and_stacks_with_a_bonus_action_buff passed")


if __name__ == "__main__":
    test_hex_is_a_bonus_action_spell()
    test_activate_rage_charges_the_bonus_action()
    test_instinctive_pounce_reaches_the_agents_own_budget()
    test_innate_sorcery_charges_the_bonus_action()
    test_rage_fires_when_combat_is_imminent_and_the_barbarian_still_moves_and_attacks()
    test_no_buff_when_nothing_is_imminent()
    test_pc_side_agent_buffs_too()
    test_hunters_mark_on_the_target_and_concentration_is_respected()
    test_hex_fires_as_a_bonus_action_mark()
    test_a_bonus_action_heal_beats_the_buff()
    test_a_cunning_dash_that_reaches_the_enemy_keeps_the_bonus_action()
    test_shillelagh_fires_for_a_club_wielder()
    test_rage_outranks_the_weapon_buff_and_the_mark()
    test_sacred_weapon_is_free_with_the_attack_action()
    test_vow_of_enmity_on_the_swing_target()
    test_tides_of_chaos_is_free_and_stacks_with_a_bonus_action_buff()
    print("\nAll NPC buff tests passed!")
