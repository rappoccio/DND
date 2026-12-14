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

5b.3 (S6, S7): the Buff macro-action — the Action-cost self buffs (self-aura spells, Corona of
Light, Elemental Attunement, Psychic Veil) as candidates, legal per resource / not-active /
concentration; Level 4 takes one when combat is imminent and nobody is adjacent, and still closes
in; the label matches; the entity tokens carry the buff bits.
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


# ── 5b.3: the Buff macro-action (S6, S7) and the observation bits ────────────

K = rpg.NpcMacroKind


def _mantle_paladin(b, idx):
    """A level-9 paladin with Crusader's Mantle (an Action-cost, concentration self aura)."""
    _spellcaster(b, idx, rpg.CharacterClass.Paladin, 9, ["Crusader's Mantle"], slots=(4, 3, 2))
    b.arm_melee(idx)


def _buffs_listed(b, idx):
    return [a for a in b.eng.available_macro_actions(b.bm, idx) if a.kind == K.Buff]


def test_buff_candidates_and_legality():
    b = Board()
    pal = b.add("Pal", 1, 1, 1)
    b.add("Orc", 6, 1, 2)
    _mantle_paladin(b, pal)
    cands = _buffs_listed(b, pal)
    assert len(cands) == 1, cands
    c = cands[0]
    assert c.spell_idx == 0 and c.feature == -1 and c.target_agent == pal and c.legal, c
    assert b.eng.macro_action_mask(b.bm, pal)[int(K.Buff)]
    assert b.eng.describe_macro_action(b.bm, pal, c) == "Buff: Crusader's Mantle"
    # Concentrating (on anything, the aura itself included) makes it illegal.
    cond = b.eng.get_agent_conditions(b.bm, pal)
    cond.concentrating = True; cond.concentrating_on = "Bless"
    b.eng.set_agent_conditions(b.bm, pal, cond)
    assert not _buffs_listed(b, pal)[0].legal
    assert not b.eng.macro_action_mask(b.bm, pal)[int(K.Buff)]
    # A creature with no Action-cost buff has no Buff candidate at all.
    plain = b.add("Plain", 1, 3, 1)
    assert _buffs_listed(b, plain) == []
    print("✅ test_buff_candidates_and_legality passed")


def test_level4_buffs_then_still_closes_in():
    """S7: imminent, nobody adjacent → Level 4 casts the aura with its Action and walks in anyway."""
    b = Board()
    pal = b.add("Pal", 1, 1, 1)
    orc = b.add("Orc", 6, 1, 2)
    _mantle_paladin(b, pal)
    b.arm_melee(orc)
    b.automate(pal)
    b.bm.set_agent_npc_automation_difficulty(pal, 4)
    lab = b.eng.npc_heuristic_macro_action(b.bm, pal)
    assert lab.kind == K.Buff and lab.spell_idx == 0 and lab.legal, lab
    d = b.turn(pal)
    assert d.has_macro and d.macro.kind == K.Buff, d.macro
    assert d.macro_text == "Buff: Crusader's Mantle", d.macro_text
    assert b.eng.get_agent_conditions(b.bm, pal).concentrating_on == "Crusader's Mantle"
    assert b.stats(pal).spell_slots_remaining[2] == 1, "a level-3 slot paid"
    (c, r), (oc, orr) = b.origin(pal), b.origin(orc)
    assert max(abs(c - oc), abs(r - orr)) == 1, f"still walked in: {b.origin(pal)}"
    tr = sim_trace.decision_to_dict(d)
    assert tr["macro"]["kind"] == "Buff" and tr["macro"]["text"] == "Buff: Crusader's Mantle", tr
    assert "Buff: Crusader's Mantle" in playback.decision_text(tr)
    # Next turn the aura is up (concentration): Level 4 fights as before.
    d = b.turn(pal)
    assert not (d.has_macro and d.macro.kind == K.Buff), d.macro
    print("✅ test_level4_buffs_then_still_closes_in passed")


def test_level4_does_not_buff_when_adjacent_or_out_of_reach():
    for orc_col, why in ((2, "adjacent"), (14, "beyond a full move")):
        b = Board()
        pal = b.add("Pal", 1, 1, 1)
        b.add("Orc", orc_col, 1, 2)
        _mantle_paladin(b, pal)
        b.automate(pal)
        b.bm.set_agent_npc_automation_difficulty(pal, 4)
        assert _buffs_listed(b, pal)[0].legal, "the candidate itself is legal"
        lab = b.eng.npc_heuristic_macro_action(b.bm, pal)
        assert lab.kind != K.Buff, (why, lab)
        d = b.turn(pal)
        assert not (d.has_macro and d.macro.kind == K.Buff), (why, d.macro)
        assert b.eng.get_agent_conditions(b.bm, pal).concentrating_on != "Crusader's Mantle", why
    print("✅ test_level4_does_not_buff_when_adjacent_or_out_of_reach passed")


def test_level3_never_takes_the_buff():
    b = Board()
    pal = b.add("Pal", 1, 1, 1)
    b.add("Orc", 6, 1, 2)
    _mantle_paladin(b, pal)
    b.automate(pal)
    b.bm.set_agent_npc_automation_difficulty(pal, 3)
    d = b.turn(pal)
    assert not d.has_macro
    print("✅ test_level3_never_takes_the_buff passed")


def _feature_actor(b, idx, cls, level, attr, subclass):
    s = b.stats(idx)
    s.add_class_level(cls, level)
    setattr(s, attr, subclass)
    s.initialize_class_resources(cls, level)
    b.eng.set_agent_stats(b.bm, idx, s)
    b.arm_melee(idx)


def _run_buff(b, idx, feature):
    cand = [a for a in _buffs_listed(b, idx) if a.feature == int(feature)]
    assert len(cand) == 1 and cand[0].legal, cand
    b.eng.begin_turn(b.bm, idx)
    b.bm.placed_agents[idx].init_movement(30)
    assert b.eng.execute_macro_action(b.bm, idx, cand[0]) == rpg.FlowStatus.Completed
    return cand[0]


def test_buff_features_activate_and_then_go_illegal():
    F = rpg.NpcBuffFeature
    # Psychic Veil (Soulknife 13): invisible, its own use spent.
    b = Board()
    rogue = b.add("Rogue", 1, 1, 1)
    b.add("Orc", 7, 1, 2)
    _feature_actor(b, rogue, rpg.CharacterClass.Rogue, 13, "rogue_subclass", rpg.RogueSubclass.Soulknife)
    veil = b.stats(rogue).get_resource("Psychic Veil").current
    a = _run_buff(b, rogue, F.PsychicVeil)
    assert b.eng.describe_macro_action(b.bm, rogue, a) == "Buff: Psychic Veil"
    assert b.eng.get_agent_conditions(b.bm, rogue).invisible
    assert b.stats(rogue).get_resource("Psychic Veil").current == veil - 1
    assert not _buffs_listed(b, rogue)[0].legal, "already invisible"
    # Elemental Attunement (Four Elements 3): attuned, a Focus Point spent.
    b = Board()
    monk = b.add("Monk", 1, 1, 1)
    b.add("Orc", 7, 1, 2)
    _feature_actor(b, monk, rpg.CharacterClass.Monk, 3, "monk_subclass", rpg.MonkSubclass.WarriorOfFourElements)
    fp = b.stats(monk).get_resource("Focus Points").current
    _run_buff(b, monk, F.ElementalAttunement)
    assert b.eng.get_agent_conditions(b.bm, monk).elemental_attunement_active
    assert b.stats(monk).get_resource("Focus Points").current == fp - 1
    assert not _buffs_listed(b, monk)[0].legal, "already attuned"
    # Corona of Light (Light 17).
    b = Board()
    cl = b.add("Cleric", 1, 1, 1)
    b.add("Orc", 7, 1, 2)
    _feature_actor(b, cl, rpg.CharacterClass.Cleric, 17, "cleric_subclass", rpg.ClericSubclass.LightDomain)
    _run_buff(b, cl, F.CoronaOfLight)
    assert b.stats(cl).corona_of_light_turns > 0
    assert not [a for a in _buffs_listed(b, cl) if a.feature == int(F.CoronaOfLight)][0].legal
    print("✅ test_buff_features_activate_and_then_go_illegal passed")


def test_buff_macro_closes_in_with_the_remaining_speed():
    """S6: a melee actor's Buff turn still walks toward the nearest enemy."""
    b = Board()
    monk = b.add("Monk", 1, 1, 1)
    orc = b.add("Orc", 6, 1, 2)
    _feature_actor(b, monk, rpg.CharacterClass.Monk, 3, "monk_subclass", rpg.MonkSubclass.WarriorOfFourElements)
    _run_buff(b, monk, rpg.NpcBuffFeature.ElementalAttunement)
    (c, r), (oc, orr) = b.origin(monk), b.origin(orc)
    assert max(abs(c - oc), abs(r - orr)) == 1, f"closed in: {b.origin(monk)}"
    print("✅ test_buff_macro_closes_in_with_the_remaining_speed passed")


def test_a_concentration_buff_turn_skips_the_mark():
    """Level 4 takes Crusader's Mantle as its Action: the buff phase doesn't cast Hunter's Mark
    first, which the aura's concentration would only drop."""
    b = Board()
    pal = b.add("Pal", 1, 1, 1)
    b.add("Orc", 6, 1, 2)
    _spellcaster(b, pal, rpg.CharacterClass.Paladin, 9, ["Crusader's Mantle", "Hunter's Mark"], slots=(4, 3, 2))
    b.arm_melee(pal)
    b.automate(pal)
    b.bm.set_agent_npc_automation_difficulty(pal, 4)
    d = b.turn(pal)
    assert d.has_macro and d.macro.kind == K.Buff, d.macro
    assert b.buffs(d) == [], b.buffs(d)
    assert b.eng.get_agent_conditions(b.bm, pal).concentrating_on == "Crusader's Mantle"
    print("✅ test_a_concentration_buff_turn_skips_the_mark passed")


def test_entity_tokens_carry_the_buff_bits():
    fields = list(rpg.CombatEngine.entity_observation_fields())
    for f in ("raging", "form_active", "buff_active", "marked"):
        assert f in fields, f
    b = Board()
    barb = b.add("Barb", 2, 5, 1)
    orc = b.add("Orc", 4, 5, 2)
    _barbarian(b, barb, level=3)
    b.eng.begin_turn(b.bm, barb)
    assert b.eng.activate_rage(b.bm, barb)
    s = b.stats(barb); s.hunters_mark_target = orc; b.eng.set_agent_stats(b.bm, barb, s)
    obs = b.eng.get_entity_observation(b.bm, barb)
    tok = {int(a): t for a, t in zip(obs.agent_indices, obs.creature_tokens)}
    at = lambda j, f: tok[j][fields.index(f)]
    assert at(barb, "raging") == 1.0 and at(orc, "raging") == 0.0
    assert at(orc, "marked") == 1.0 and at(barb, "marked") == 0.0
    # The orc's own view: the mark is from the other side, so not "marked" for it.
    obs = b.eng.get_entity_observation(b.bm, orc)
    tok = {int(a): t for a, t in zip(obs.agent_indices, obs.creature_tokens)}
    assert tok[orc][fields.index("marked")] == 0.0
    print("✅ test_entity_tokens_carry_the_buff_bits passed")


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
    test_buff_candidates_and_legality()
    test_level4_buffs_then_still_closes_in()
    test_level4_does_not_buff_when_adjacent_or_out_of_reach()
    test_level3_never_takes_the_buff()
    test_buff_features_activate_and_then_go_illegal()
    test_buff_macro_closes_in_with_the_remaining_speed()
    test_a_concentration_buff_turn_skips_the_mark()
    test_entity_tokens_carry_the_buff_bits()
    print("\nAll NPC buff tests passed!")
