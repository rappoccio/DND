#!/usr/bin/env python3
"""
Ranger (2024 PHB) — Phase 1 (chassis) + Phase 2 (Hunter's Mark marked-target rider).

Covered here (the engine-level pieces):
  Chassis (initializeClassResources):
    · WIS spellcasting, STR+DEX save proficiencies, can_cast_spell
    · Extra Attack (num_attacks=2) at L5
    · Roving (+10 Speed, climb/swim = Speed) at L6
    · Favored Enemy free-cast uses = Proficiency Bonus (2/3/4/5/6 at L1/5/9/13/17)
    · Foe Slayer (L20) seeds the Hunter's Mark die to d10
  Marked-target rider (applyAttackResult, generic — also powers Warlock Hex):
    · a hit on the marked target adds the rider dice (Force for Hunter's Mark)
    · the rider fires ONLY on the marked target
    · die size / damage type are honoured (Hex = Necrotic; Foe Slayer = d10)
  Relentless Hunter (L13): damage can't break Concentration on Hunter's Mark.

The free-cast accounting (spend the "Favored Enemy" resource instead of a slot) and the
GUI re-mark-on-kill bonus action live in main.py and are not exercised here.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import json
import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle
from helpers import compute_companion_loadout, _dict_to_weapon

FORCE    = 3   # MagicDamage_t::Force
NECROTIC = 5   # MagicDamage_t::Necrotic
PSYCHIC  = 7   # MagicDamage_t::Psychic


# ─────────────────────────────────────────────────────────────────────────────
#  Helpers
# ─────────────────────────────────────────────────────────────────────────────

def _place(engine, bm, name, col, row):
    return add_agent_to_battle(engine, bm, create_test_agent(name, col, row))


def _weapon(name="Sword", die=6):
    w = rpg.Weapon()
    w.name = name
    w.type = rpg.WeaponType.Melee
    w.reach_ft = 5
    w.range_short_feet = 5
    w.range_long_feet = 5
    w.proficient = True
    w.bonus_hit = 50          # always land vs AC 10
    pr = rpg.PhysicalDamageRoll()
    pr.type = rpg.PhysicalDamage.Slashing
    pr.num_dice = 1
    pr.die_size = die
    w.physical_damage_types = [pr]
    return w


def _arm(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    s.str = 14
    s.prof_bonus = 2
    s.hp_max = 80
    s.hp_cur = 80
    engine.set_agent_stats(bm, idx, s)
    engine.set_agent_weapons(bm, idx, [_weapon(), rpg.Weapon(), rpg.Weapon()])


def _target(engine, bm, idx, hp=400, ac=10):
    s = engine.get_agent_stats(bm, idx)
    s.hp_max = hp
    s.hp_cur = hp
    s.base_ac = ac
    engine.set_agent_stats(bm, idx, s)


def _set_mark(engine, bm, attacker, target, dice=1, die=6, dtype=FORCE):
    s = engine.get_agent_stats(bm, attacker)
    s.hunters_mark_target    = target
    s.hunters_mark_dice      = dice
    s.hunters_mark_die_size  = die
    s.hunters_mark_damage_type = dtype
    engine.set_agent_stats(bm, attacker, s)


def _attack(engine, bm, a, t):
    return engine.execute_action(bm, rpg.Attack(a, t, 0))


def _land(engine, bm, a, t, tries=40):
    for _ in range(tries):
        r = _attack(engine, bm, a, t)
        if r.hit:
            return r
    raise AssertionError("attack never landed")


def _rider_amount(r):
    """Return the 'hunter's mark' rider amount in the breakdown, or None if absent."""
    for label, amount in r.damage_breakdown:
        if label == "hunter's mark":
            return amount
    return None


def _fresh(target_hp=400):
    bm = setup_battle_map()
    engine = setup_combat_engine()
    a = _place(engine, bm, "Ranger", 5, 5)
    t = _place(engine, bm, "Quarry", 5, 6)
    other = _place(engine, bm, "Bystander", 6, 5)
    _arm(engine, bm, a)
    _target(engine, bm, t, hp=target_hp)
    _target(engine, bm, other, hp=target_hp)
    return bm, engine, a, t, other


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 1 — chassis
# ─────────────────────────────────────────────────────────────────────────────

def test_chassis_spellcasting_and_saves():
    s = rpg.Stats()
    s.initialize_class_resources(rpg.CharacterClass.Ranger, 1)
    assert s.can_cast_spell, "Ranger can cast spells at L1"
    assert s.spellcasting_ability == 4, f"WIS (4) spellcasting, got {s.spellcasting_ability}"
    assert s.save_prof_str and s.save_prof_dex, "Ranger has STR + DEX save proficiencies"
    assert not s.save_prof_con, "Ranger does NOT have CON save proficiency"
    assert s.has_feat("Weapon Mastery"), "Ranger gains Weapon Mastery at L1"
    print("✅ test_chassis_spellcasting_and_saves")


def test_extra_attack_l5():
    s4 = rpg.Stats(); s4.initialize_class_resources(rpg.CharacterClass.Ranger, 4)
    assert s4.num_attacks == 1, f"no Extra Attack before L5, got {s4.num_attacks}"
    s5 = rpg.Stats(); s5.initialize_class_resources(rpg.CharacterClass.Ranger, 5)
    assert s5.num_attacks == 2, f"Extra Attack at L5, got {s5.num_attacks}"
    print("✅ test_extra_attack_l5")


def test_roving_speed_l6():
    # Roving's +10 ft (and climb/swim = Speed) is expected to be baked into the imported
    # stats; initialize_class_resources must NOT mutate speed_walk (doing so accumulated
    # +10 on every save/load roundtrip).
    base = rpg.Stats().speed_walk
    s6 = rpg.Stats(); s6.initialize_class_resources(rpg.CharacterClass.Ranger, 6)
    assert s6.speed_walk == base, f"initialize must not change speed_walk (was {base}, got {s6.speed_walk})"
    print("✅ test_roving_speed_l6")


def test_favored_enemy_uses_track_proficiency_bonus():
    # Favored Enemy column: 2/3/4/5/6 at L1/5/9/13/17 — exactly the proficiency bonus.
    for level, expect in [(1, 2), (4, 2), (5, 3), (8, 3), (9, 4), (13, 5), (17, 6), (20, 6)]:
        s = rpg.Stats()
        s.initialize_class_resources(rpg.CharacterClass.Ranger, level)
        fe = s.get_resource("Favored Enemy")
        assert fe is not None, f"L{level}: Favored Enemy resource exists"
        assert fe.max == expect, f"L{level}: expected {expect} free casts, got {fe.max}"
    print("✅ test_favored_enemy_uses_track_proficiency_bonus")


def test_foe_slayer_seeds_d10():
    s17 = rpg.Stats(); s17.initialize_class_resources(rpg.CharacterClass.Ranger, 17)
    assert s17.hunters_mark_die_size == 6, "die stays d6 before L20"
    s20 = rpg.Stats(); s20.initialize_class_resources(rpg.CharacterClass.Ranger, 20)
    assert s20.hunters_mark_die_size == 10, f"Foe Slayer seeds d10, got {s20.hunters_mark_die_size}"
    print("✅ test_foe_slayer_seeds_d10")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 2 — marked-target rider
# ─────────────────────────────────────────────────────────────────────────────

def test_rider_adds_force_damage_on_marked_target():
    bm, engine, a, t, other = _fresh()
    _set_mark(engine, bm, a, t, dice=1, die=6, dtype=FORCE)
    r = _land(engine, bm, a, t)
    amt = _rider_amount(r)
    assert amt is not None, "the marked-target rider appears in the damage breakdown"
    assert 1 <= amt <= 6, f"a 1d6 Force rider is in [1,6], got {amt}"
    assert FORCE in [int(x) for x in r.magic_damage_types], "rider tags Force damage"
    print("✅ test_rider_adds_force_damage_on_marked_target")


def test_rider_only_on_marked_target():
    bm, engine, a, t, other = _fresh()
    _set_mark(engine, bm, a, t, dice=1, die=6, dtype=FORCE)
    # Attack the OTHER creature (not marked) — no rider.
    r = _land(engine, bm, a, other)
    assert _rider_amount(r) is None, "no rider when hitting a creature that isn't the mark"
    print("✅ test_rider_only_on_marked_target")


def test_no_rider_without_a_mark():
    bm, engine, a, t, other = _fresh()
    # hunters_mark_target defaults to -1 (no mark)
    r = _land(engine, bm, a, t)
    assert _rider_amount(r) is None, "no rider when the attacker has no active mark"
    print("✅ test_no_rider_without_a_mark")


def test_foe_slayer_rider_uses_d10():
    bm, engine, a, t, other = _fresh()
    _set_mark(engine, bm, a, t, dice=1, die=10, dtype=FORCE)
    # Sample several hits; at least one should exceed 6 (impossible on a d6), proving d10 is in effect.
    seen = []
    for _ in range(40):
        r = _attack(engine, bm, a, t)
        if r.hit:
            amt = _rider_amount(r)
            if amt is not None and r.critical:     # BT1: a crit doubles the die (2d10)
                assert 2 <= amt <= 20, f"critical 2d10 stays in [2,20], got {amt}"
            elif amt is not None:
                seen.append(amt)
        # keep the quarry alive
        _target(engine, bm, t, hp=400)
    assert seen, "rider fired at least once"
    assert all(1 <= x <= 10 for x in seen), f"d10 rider stays in [1,10], got {seen}"
    assert max(seen) > 6, f"a d10 rider should sometimes exceed 6, got max {max(seen)}"
    print("✅ test_foe_slayer_rider_uses_d10")


def test_hex_rider_is_necrotic():
    bm, engine, a, t, other = _fresh()
    _set_mark(engine, bm, a, t, dice=1, die=6, dtype=NECROTIC)
    r = _land(engine, bm, a, t)
    assert _rider_amount(r) is not None, "Hex-style rider fires on the marked target"
    assert NECROTIC in [int(x) for x in r.magic_damage_types], "Hex rider tags Necrotic damage"
    print("✅ test_hex_rider_is_necrotic")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 2 — Relentless Hunter (L13)
# ─────────────────────────────────────────────────────────────────────────────

def _make_concentrator(engine, bm, idx, level, spell_name):
    s = engine.get_agent_stats(bm, idx)
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.con = 10
    s.hp_max = 200
    s.hp_cur = 200
    engine.set_agent_stats(bm, idx, s)
    c = engine.get_agent_conditions(bm, idx)
    c.concentrating = True
    c.concentrating_on = spell_name
    engine.set_agent_conditions(bm, idx, c)


def test_relentless_hunter_holds_hunters_mark():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    idx = _place(engine, bm, "Ranger", 5, 5)
    _make_concentrator(engine, bm, idx, level=13, spell_name="Hunter's Mark")
    # Massive damage (DC would be 500) — without Relentless Hunter this always breaks.
    lost = engine.check_concentration_on_damage(bm, idx, 1000)
    assert lost is False, "Relentless Hunter: damage can't break Concentration on Hunter's Mark"
    c = engine.get_agent_conditions(bm, idx)
    assert c.concentrating, "still concentrating after the hit"
    print("✅ test_relentless_hunter_holds_hunters_mark")


def test_relentless_hunter_does_not_protect_other_spells():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    idx = _place(engine, bm, "Ranger", 5, 5)
    _make_concentrator(engine, bm, idx, level=13, spell_name="Conjure Animals")
    lost = engine.check_concentration_on_damage(bm, idx, 1000)
    assert lost is True, "Relentless Hunter is specific to Hunter's Mark; other spells still break"
    print("✅ test_relentless_hunter_does_not_protect_other_spells")


def test_relentless_hunter_requires_level_13():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    idx = _place(engine, bm, "Ranger", 5, 5)
    _make_concentrator(engine, bm, idx, level=12, spell_name="Hunter's Mark")
    lost = engine.check_concentration_on_damage(bm, idx, 1000)
    assert lost is True, "before L13, Hunter's Mark concentration can still be broken"
    print("✅ test_relentless_hunter_requires_level_13")


# ─────────────────────────────────────────────────────────────────────────────
#  Hunter's Mark / Hex — moving the mark when its creature drops to 0 HP
# ─────────────────────────────────────────────────────────────────────────────

def _marked_ranger(spell_name="Hunter's Mark"):
    bm, engine, a, t, other = _fresh()
    _make_concentrator(engine, bm, a, level=5, spell_name=spell_name)
    _set_mark(engine, bm, a, t)
    return bm, engine, a, t, other


def _kill(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    s.hp_cur = 0
    engine.set_agent_stats(bm, idx, s)


def test_mark_moves_only_after_target_drops():
    bm, engine, a, t, other = _marked_ranger()
    assert not engine.can_move_hunters_mark(bm, a), "the mark stays put while its creature lives"
    assert not engine.move_hunters_mark(bm, a, other)
    _kill(engine, bm, t)
    assert engine.can_move_hunters_mark(bm, a), "a mark on a creature at 0 HP can move"
    assert not engine.can_move_hunters_mark_to(bm, a, t), "not onto the creature at 0 HP"
    assert not engine.can_move_hunters_mark_to(bm, a, a), "not onto the caster"
    assert engine.move_hunters_mark(bm, a, other)
    assert engine.get_agent_stats(bm, a).hunters_mark_target == other
    assert not engine.has_bonus_action(bm, a), "moving the mark spends the Bonus Action"
    r = _land(engine, bm, a, other)
    assert _rider_amount(r) is not None, "the moved mark's rider fires on the new creature"
    print("✅ test_mark_moves_only_after_target_drops")


def test_mark_move_needs_bonus_action_and_concentration():
    bm, engine, a, t, other = _marked_ranger()
    _kill(engine, bm, t)
    engine.spend_bonus_action(bm, a)
    assert not engine.can_move_hunters_mark(bm, a), "no Bonus Action, no move"
    engine.reset_bonus_actions(bm, a)
    c = engine.get_agent_conditions(bm, a)
    c.concentrating_on = "Bless"
    engine.set_agent_conditions(bm, a, c)
    assert not engine.can_move_hunters_mark(bm, a), "only while concentrating on the mark spell"
    print("✅ test_mark_move_needs_bonus_action_and_concentration")


def test_hex_moves_too():
    bm, engine, a, t, other = _marked_ranger("Hex")
    _kill(engine, bm, t)
    assert engine.move_hunters_mark(bm, a, other)
    assert engine.get_agent_stats(bm, a).hunters_mark_target == other
    print("✅ test_hex_moves_too")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 2 — Precise Hunter (L17, now testable via r.advantage)
# ─────────────────────────────────────────────────────────────────────────────

def test_precise_hunter_advantage_vs_mark():
    bm, engine, a, t, other = _fresh()
    s = engine.get_agent_stats(bm, a)
    s.set_class_level(rpg.CharacterClass.Ranger, 17)
    engine.set_agent_stats(bm, a, s)
    _set_mark(engine, bm, a, t)
    r = _attack(engine, bm, a, t)
    assert r.advantage, "Precise Hunter grants Advantage on attacks vs the marked target"
    # A non-marked creature gets no Precise Hunter advantage.
    r2 = _attack(engine, bm, a, other)
    assert not r2.advantage, "no Precise Hunter advantage vs an unmarked creature"
    print("✅ test_precise_hunter_advantage_vs_mark")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3.1 — Hunter subclass
# ─────────────────────────────────────────────────────────────────────────────

def _make_hunter(engine, bm, idx, level, prey=None, tactics=None):
    s = engine.get_agent_stats(bm, idx)
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.ranger_subclass = rpg.RangerSubclass.Hunter
    if prey is not None:
        s.hunter_prey = prey
    if tactics is not None:
        s.defensive_tactics = tactics
    s.str = 14
    s.prof_bonus = 2 + (level - 1) // 4
    s.hp_max = 200
    s.hp_cur = 200
    engine.set_agent_stats(bm, idx, s)
    engine.set_agent_weapons(bm, idx, [_weapon(), rpg.Weapon(), rpg.Weapon()])


def _colossus_amount(r):
    for label, amount in r.damage_breakdown:
        if label == "colossus slayer":
            return amount
    return None


def test_colossus_slayer_hits_wounded_target():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 3, prey=rpg.HunterPrey.ColossusSlayer)
    _target(engine, bm, t, hp=400)
    s = engine.get_agent_stats(bm, t); s.hp_cur = 300; engine.set_agent_stats(bm, t, s)  # wounded
    r = _land(engine, bm, a, t)
    amt = _colossus_amount(r)
    assert amt is not None and 1 <= amt <= 8, f"Colossus Slayer adds 1d8 to a wounded target, got {amt}"
    print("✅ test_colossus_slayer_hits_wounded_target")


def test_colossus_slayer_not_on_full_hp_first_hit():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 3, prey=rpg.HunterPrey.ColossusSlayer)
    _target(engine, bm, t, hp=400)  # full HP
    r = _land(engine, bm, a, t)
    assert _colossus_amount(r) is None, "no Colossus Slayer on the first hit against a full-HP target"
    print("✅ test_colossus_slayer_not_on_full_hp_first_hit")


def test_colossus_slayer_once_per_turn():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 3, prey=rpg.HunterPrey.ColossusSlayer)
    _target(engine, bm, t, hp=400)
    s = engine.get_agent_stats(bm, t); s.hp_cur = 300; engine.set_agent_stats(bm, t, s)
    r1 = _land(engine, bm, a, t)
    assert _colossus_amount(r1) is not None, "first hit gets Colossus Slayer"
    # Same turn (no turn() reset), second hit must NOT get it.
    fired_again = False
    for _ in range(20):
        r2 = _attack(engine, bm, a, t)
        if r2.hit and _colossus_amount(r2) is not None:
            fired_again = True
            break
    assert not fired_again, "Colossus Slayer is once per turn"
    print("✅ test_colossus_slayer_once_per_turn")


def test_horde_breaker_sets_available_flag():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 3, prey=rpg.HunterPrey.HordeBreaker)
    _target(engine, bm, t, hp=400)
    _land(engine, bm, a, t)
    c = engine.get_agent_conditions(bm, a)
    assert c.horde_breaker_available, "a weapon hit flags the Horde Breaker extra attack as available"
    print("✅ test_horde_breaker_sets_available_flag")


def test_escape_the_horde_opportunity_disadvantage():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    atk = _place(engine, bm, "Goblin", 5, 5)
    hunter = _place(engine, bm, "Hunter", 5, 6)
    _arm(engine, bm, atk)
    _make_hunter(engine, bm, hunter, 7, tactics=rpg.DefensiveTactics.EscapeTheHorde)
    # An Opportunity Attack against the Hunter has Disadvantage.
    action = rpg.Attack(atk, hunter, 0)
    action.opportunity = True
    r = engine.execute_action(bm, action)
    assert r.disadvantage, "Escape the Horde imposes Disadvantage on Opportunity Attacks vs the Hunter"
    # A normal (non-OA) attack is unaffected.
    r2 = engine.execute_action(bm, rpg.Attack(atk, hunter, 0))
    assert not r2.disadvantage, "Escape the Horde only affects Opportunity Attacks"
    print("✅ test_escape_the_horde_opportunity_disadvantage")


def test_multiattack_defense_second_attack_disadvantage():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    atk = _place(engine, bm, "Ogre", 5, 5)
    hunter = _place(engine, bm, "Hunter", 5, 6)
    _arm(engine, bm, atk)
    _make_hunter(engine, bm, hunter, 7, tactics=rpg.DefensiveTactics.MultiattackDefense)
    # First attack must HIT to register the attacker.
    _land(engine, bm, atk, hunter)
    c = engine.get_agent_conditions(bm, hunter)
    assert atk in list(c.multiattack_def_hit_by), "the attacker is recorded after hitting the Hunter"
    # Subsequent attacks by the same creature this turn have Disadvantage.
    r2 = engine.execute_action(bm, rpg.Attack(atk, hunter, 0))
    assert r2.disadvantage, "Multiattack Defense: a creature that hit the Hunter has Disadvantage on later attacks"
    print("✅ test_multiattack_defense_second_attack_disadvantage")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3.2 — Gloom Stalker subclass (Dread Ambusher / Iron Mind / Stalker's Flurry)
# ─────────────────────────────────────────────────────────────────────────────

def _gloom_stats(level, wis=16):
    """A bare Stats configured as a Gloom Stalker Ranger of the given level."""
    s = rpg.Stats()
    s.wis = wis
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.ranger_subclass = rpg.RangerSubclass.GloomStalker
    s.initialize_class_resources(rpg.CharacterClass.Ranger, level)
    return s


def _make_gloom(engine, bm, idx, level=3, wis=16):
    s = engine.get_agent_stats(bm, idx)
    s.wis = wis
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.ranger_subclass = rpg.RangerSubclass.GloomStalker
    s.initialize_class_resources(rpg.CharacterClass.Ranger, level)
    s.str = 14
    s.hp_max = 200
    s.hp_cur = 200
    engine.set_agent_stats(bm, idx, s)
    engine.set_agent_weapons(bm, idx, [_weapon(), rpg.Weapon(), rpg.Weapon()])


def _take_dreadful(engine, bm, idx, r):
    """The hit offered Dreadful Strike; take it (the GUI prompt / NpcDriver call this)."""
    assert engine.get_agent_conditions(bm, idx).dreadful_strike_available, "the hit offers Dreadful Strike"
    assert engine.apply_dreadful_strike_effect(bm, idx, r), "Dreadful Strike applies"
    return r


def _new_turn(engine, bm, idx):
    """Clear the once-per-turn mark (as the Ranger's next turn would)."""
    c = engine.get_agent_conditions(bm, idx)
    c.dreadful_strike_used = False
    c.dreadful_strike_available = False
    engine.set_agent_conditions(bm, idx, c)


def _dreadful_amount(r):
    for label, amount in r.damage_breakdown:
        if label == "dreadful strike":
            return amount
    return None


def test_gloom_stalker_chassis():
    s = _gloom_stats(3, wis=16)   # WIS +3
    assert s.dread_ambusher, "Dread Ambusher Initiative Bonus flag set at L3"
    assert s.dreadful_strike_dice == 2, "Dreadful Strike is 2 dice"
    assert s.dreadful_strike_die_size == 6, "Dreadful Strike is 2d6 before L11"
    da = s.get_resource("Dread Ambusher")
    assert da is not None and da.max == 3, f"uses = WIS mod (3), got {da.max if da else None}"
    assert not s.save_prof_wis, "Iron Mind (WIS save) only kicks in at L7"
    # A non-Gloom-Stalker Ranger has neither the flag nor the resource.
    plain = rpg.Stats(); plain.initialize_class_resources(rpg.CharacterClass.Ranger, 3)
    assert not plain.dread_ambusher, "no Initiative Bonus without Gloom Stalker"
    assert plain.get_resource("Dread Ambusher") is None, "no Dread Ambusher resource without the subclass"
    print("✅ test_gloom_stalker_chassis")


def test_dread_ambusher_uses_min_one():
    s = _gloom_stats(3, wis=8)    # WIS -1 → min one use
    da = s.get_resource("Dread Ambusher")
    assert da is not None and da.max == 1, f"at least 1 use even with a negative WIS mod, got {da.max}"
    print("✅ test_dread_ambusher_uses_min_one")


def test_initiative_bonus_adds_wis():
    # initiativeModifier folds in the WIS mod only when dread_ambusher is set.
    s = _gloom_stats(3, wis=16)   # DEX 10 (+0), WIS 16 (+3)
    s.dex = 10
    assert s.initiative_modifier == 3, f"Gloom Stalker initiative = DEX(0)+WIS(3), got {s.initiative_modifier}"
    plain = rpg.Stats(); plain.dex = 10; plain.wis = 16
    plain.initialize_class_resources(rpg.CharacterClass.Ranger, 3)
    assert plain.initiative_modifier == 0, "a plain Ranger gets no WIS-to-initiative"
    print("✅ test_initiative_bonus_adds_wis")


def test_iron_mind_wis_save_l7():
    s6 = _gloom_stats(6)
    assert not s6.save_prof_wis, "no WIS save proficiency before L7"
    s7 = _gloom_stats(7)
    assert s7.save_prof_wis, "Iron Mind grants WIS save proficiency at L7"
    print("✅ test_iron_mind_wis_save_l7")


def test_stalkers_flurry_upgrades_die_l11():
    s10 = _gloom_stats(10)
    assert s10.dreadful_strike_die_size == 6, "still 2d6 before L11"
    s11 = _gloom_stats(11)
    assert s11.dreadful_strike_die_size == 8, "Stalker's Flurry upgrades Dreadful Strike to 2d8 at L11"
    print("✅ test_stalkers_flurry_upgrades_die_l11")


def test_dreadful_strike_adds_psychic():
    bm, engine, a, t, other = _fresh()
    _make_gloom(engine, bm, a, level=3)
    r = _take_dreadful(engine, bm, a, _land(engine, bm, a, t))
    amt = _dreadful_amount(r)
    assert amt is not None and 2 <= amt <= 12, f"Dreadful Strike adds 2d6 Psychic, got {amt}"
    assert PSYCHIC in [int(x) for x in r.magic_damage_types], "Dreadful Strike tags Psychic damage"
    assert engine.get_agent_stats(bm, a).get_resource("Dread Ambusher").current == 2, "a use is spent"
    print("✅ test_dreadful_strike_adds_psychic")


def test_dreadful_strike_is_offered_not_automatic():
    bm, engine, a, t, other = _fresh()
    _make_gloom(engine, bm, a, level=3)
    r = _land(engine, bm, a, t)
    assert _dreadful_amount(r) is None, "the hit only offers Dreadful Strike"
    c = engine.get_agent_conditions(bm, a)
    assert c.dreadful_strike_available and c.dreadful_strike_target == t and c.dreadful_strike_weapon == 0
    assert engine.get_agent_stats(bm, a).get_resource("Dread Ambusher").current == 3, "nothing spent yet"
    print("✅ test_dreadful_strike_is_offered_not_automatic")


def test_dreadful_strike_once_per_turn():
    bm, engine, a, t, other = _fresh()
    _make_gloom(engine, bm, a, level=3)
    _take_dreadful(engine, bm, a, _land(engine, bm, a, t))
    c = engine.get_agent_conditions(bm, a)
    assert c.dreadful_strike_used and not c.dreadful_strike_available
    _land(engine, bm, a, t)
    assert not engine.get_agent_conditions(bm, a).dreadful_strike_available, "no second offer this turn"
    print("✅ test_dreadful_strike_once_per_turn")


def test_dreadful_strike_needs_a_use():
    bm, engine, a, t, other = _fresh()
    _make_gloom(engine, bm, a, level=3, wis=10)     # 1 use
    _take_dreadful(engine, bm, a, _land(engine, bm, a, t))
    _new_turn(engine, bm, a)
    _land(engine, bm, a, t)
    assert not engine.get_agent_conditions(bm, a).dreadful_strike_available, "no uses left → no offer"
    print("✅ test_dreadful_strike_needs_a_use")


def test_dreadful_strike_l11_uses_2d8():
    bm, engine, a, t, other = _fresh()
    seen = []
    for _ in range(40):
        _make_gloom(engine, bm, a, level=11)       # refills the Dread Ambusher uses
        _new_turn(engine, bm, a)
        r = _take_dreadful(engine, bm, a, _land(engine, bm, a, t))
        amt = _dreadful_amount(r)
        if r.critical:                              # BT1: a crit doubles the dice (4d8)
            assert 4 <= amt <= 32, f"critical 4d8 stays in [4,32], got {amt}"
        else:
            seen.append(amt)
        engine.choose_stalkers_flurry(bm, a, 0)
        _target(engine, bm, t, hp=400)
    assert all(2 <= x <= 16 for x in seen), f"2d8 stays in [2,16], got {seen}"
    assert max(seen) > 12, f"a 2d8 rider should sometimes exceed 12 (2d6 max), got max {max(seen)}"
    print("✅ test_dreadful_strike_l11_uses_2d8")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3.4 — Fey Wanderer: Dreadful Strikes (rider) + Beguiling Twist (saves)
# ─────────────────────────────────────────────────────────────────────────────

def _fey_stats(level, wis=16):
    """A bare Stats configured as a Fey Wanderer Ranger of the given level."""
    s = rpg.Stats()
    s.wis = wis
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.ranger_subclass = rpg.RangerSubclass.FeyWanderer
    s.initialize_class_resources(rpg.CharacterClass.Ranger, level)
    return s


def _make_fey(engine, bm, idx, level=3, wis=16):
    s = engine.get_agent_stats(bm, idx)
    s.wis = wis
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.ranger_subclass = rpg.RangerSubclass.FeyWanderer
    s.initialize_class_resources(rpg.CharacterClass.Ranger, level)
    s.str = 14
    s.hp_max = 200
    s.hp_cur = 200
    engine.set_agent_stats(bm, idx, s)
    engine.set_agent_weapons(bm, idx, [_weapon(), rpg.Weapon(), rpg.Weapon()])


def _fey_amount(r):
    for label, amount in r.damage_breakdown:
        if label == "dreadful strikes":
            return amount
    return None


def _reset_fey_used(engine, bm, idx):
    """Clear the once-per-turn flag, simulating a fresh turn."""
    c = engine.get_agent_conditions(bm, idx)
    c.fey_dreadful_strikes_used = False
    engine.set_agent_conditions(bm, idx, c)


def test_fey_wanderer_chassis():
    s3 = _fey_stats(3)
    assert s3.fey_dreadful_strikes, "Dreadful Strikes flag set at FeyWanderer L3"
    assert s3.fey_dreadful_strikes_die_size == 4, "Dreadful Strikes is 1d4 before L11"
    # Not before L3, and not for a plain Ranger.
    s2 = _fey_stats(2)
    assert not s2.fey_dreadful_strikes, "no Dreadful Strikes before L3"
    plain = rpg.Stats(); plain.initialize_class_resources(rpg.CharacterClass.Ranger, 3)
    assert not plain.fey_dreadful_strikes, "no Dreadful Strikes without the Fey Wanderer subclass"
    print("✅ test_fey_wanderer_chassis")


def test_fey_dreadful_strikes_upgrades_die_l11():
    s10 = _fey_stats(10)
    assert s10.fey_dreadful_strikes_die_size == 4, "still 1d4 before L11"
    s11 = _fey_stats(11)
    assert s11.fey_dreadful_strikes_die_size == 6, "Dreadful Strikes upgrades to 1d6 at L11"
    print("✅ test_fey_dreadful_strikes_upgrades_die_l11")


def test_fey_dreadful_strikes_adds_psychic_once_per_turn():
    bm, engine, a, t, other = _fresh()
    _make_fey(engine, bm, a, level=3)
    r1 = _land(engine, bm, a, t)
    amt = _fey_amount(r1)
    assert amt is not None and 1 <= amt <= 4, f"Dreadful Strikes adds 1d4 Psychic, got {amt}"
    assert PSYCHIC in [int(x) for x in r1.magic_damage_types], "Dreadful Strikes tags Psychic damage"
    # Once per turn: a second hit this turn carries no rider.
    r2 = _land(engine, bm, a, t)
    assert _fey_amount(r2) is None, "Dreadful Strikes fires only once per turn"
    # Fresh turn re-arms it.
    _reset_fey_used(engine, bm, a)
    r3 = _land(engine, bm, a, t)
    assert _fey_amount(r3) is not None, "Dreadful Strikes fires again on a new turn"
    print("✅ test_fey_dreadful_strikes_adds_psychic_once_per_turn")


def test_fey_dreadful_strikes_d6_at_l11():
    bm, engine, a, t, other = _fresh()
    _make_fey(engine, bm, a, level=11)
    seen = []
    for _ in range(80):
        _reset_fey_used(engine, bm, a)   # one rider per (simulated) turn
        r = _attack(engine, bm, a, t)
        if r.hit:
            amt = _fey_amount(r)
            if amt is not None and r.critical:     # BT1: a crit doubles the die (2d6)
                assert 2 <= amt <= 12, f"critical 2d6 stays in [2,12], got {amt}"
            elif amt is not None:
                seen.append(amt)
        _target(engine, bm, t, hp=400)
    assert seen, "Dreadful Strikes fired at least once"
    assert all(1 <= x <= 6 for x in seen), f"1d6 stays in [1,6], got {seen}"
    assert max(seen) > 4, f"a 1d6 rider should sometimes exceed 4 (1d4 max), got max {max(seen)}"
    print("✅ test_fey_dreadful_strikes_d6_at_l11")


def _cause_fear_spell():
    """Single-target WIS-save spell that applies Frightened on a fail."""
    sp = rpg.Spell(); sp.name = "Cause Fear"; sp.level = 1
    sp.attack_type = rpg.SpellAttack.Save
    sp.save_ability = rpg.SaveAbility.SaveWis
    sp.geometry = rpg.SpellGeometry.Single
    c = rpg.AttackCondition()
    c.condition_name = "Frightened"; c.requires_save = True
    c.save_ability = rpg.SaveAbility.SaveWis; c.condition_duration = 10
    sp.conditions = [c]
    return sp


def _fear_caster(engine, bm, idx):
    """A moderate-DC fear caster (CHA 14, prof 2 → spell save DC 12)."""
    s = engine.get_agent_stats(bm, idx)
    s.cha = 14; s.prof_bonus = 2; s.spellcasting_ability = 5  # 5 = CHA
    s.spell_slots_remaining = [99, 0, 0, 0, 0, 0, 0, 0, 0]
    s.hp_max = 40; s.hp_cur = 40
    engine.set_agent_stats(bm, idx, s)
    engine.set_agent_spells(bm, idx, [_cause_fear_spell()])


def _fear_save_failures(engine, bm, caster, tgt, trials=300):
    """Cast Cause Fear `trials` times at tgt; count Frightened applications (failed saves).
    Clears Frightened/reaction between casts so each cast is an independent save."""
    fails = 0
    for _ in range(trials):
        c = engine.get_agent_conditions(bm, tgt)
        c.frightened = False; c.reaction_used = False; c.incapacitated = False
        engine.set_agent_conditions(bm, tgt, c)
        a = rpg.SpellAction(); a.caster_idx = caster; a.spell_idx = 0; a.target_indices = [tgt]
        engine.execute_spell(bm, a)
        if engine.get_agent_conditions(bm, tgt).frightened:
            fails += 1
    return fails


def test_beguiling_twist_advantage_vs_fear():
    # A Fey Wanderer L7 saving vs a Frighten spell rolls with Advantage and so fails the
    # save substantially less often than a plain Ranger L7 with identical ability scores.
    bm = setup_battle_map(); engine = setup_combat_engine()
    caster = _place(engine, bm, "Caster", 5, 5)
    fey    = _place(engine, bm, "FeyWanderer", 6, 5)
    plain  = _place(engine, bm, "PlainRanger", 7, 5)
    _fear_caster(engine, bm, caster)
    for idx, sub in [(fey, rpg.RangerSubclass.FeyWanderer), (plain, rpg.RangerSubclass.NONE)]:
        s = engine.get_agent_stats(bm, idx)
        s.set_class_level(rpg.CharacterClass.Ranger, 7)
        s.ranger_subclass = sub
        s.wis = 10  # +0, no proficiency seeded here → fails the DC 12 save often
        s.save_prof_wis = False
        s.initialize_class_resources(rpg.CharacterClass.Ranger, 7)
        s.hp_max = 200; s.hp_cur = 200
        engine.set_agent_stats(bm, idx, s)

    fey_fails   = _fear_save_failures(engine, bm, caster, fey)
    plain_fails = _fear_save_failures(engine, bm, caster, plain)
    assert plain_fails > 0, "control should fail the save sometimes"
    assert fey_fails < plain_fails * 0.8, \
        f"Beguiling Twist (Advantage) should fail markedly less: fey={fey_fails} vs plain={plain_fails}"
    print(f"✅ test_beguiling_twist_advantage_vs_fear (fey={fey_fails} < plain={plain_fails})")


def test_beguiling_twist_requires_l7():
    # A Fey Wanderer L6 does NOT yet have Beguiling Twist, so it fails like a plain Ranger.
    bm = setup_battle_map(); engine = setup_combat_engine()
    caster = _place(engine, bm, "Caster", 5, 5)
    fey6   = _place(engine, bm, "FeyL6", 6, 5)
    plain  = _place(engine, bm, "PlainRanger", 7, 5)
    _fear_caster(engine, bm, caster)
    for idx, lvl, sub in [(fey6, 6, rpg.RangerSubclass.FeyWanderer),
                          (plain, 6, rpg.RangerSubclass.NONE)]:
        s = engine.get_agent_stats(bm, idx)
        s.set_class_level(rpg.CharacterClass.Ranger, lvl)
        s.ranger_subclass = sub
        s.wis = 10; s.save_prof_wis = False
        s.initialize_class_resources(rpg.CharacterClass.Ranger, lvl)
        s.hp_max = 200; s.hp_cur = 200
        engine.set_agent_stats(bm, idx, s)
    fey_fails   = _fear_save_failures(engine, bm, caster, fey6, trials=200)
    plain_fails = _fear_save_failures(engine, bm, caster, plain, trials=200)
    # No advantage at L6 → roughly comparable failure rates (within 25%).
    assert abs(fey_fails - plain_fails) <= plain_fails * 0.25 + 10, \
        f"L6 Fey Wanderer should NOT get advantage: fey={fey_fails} vs plain={plain_fails}"
    print(f"✅ test_beguiling_twist_requires_l7 (fey={fey_fails} ≈ plain={plain_fails})")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3.3 — Beast Master: Primal Companion (engine-level invariants)
#
#  The summon flow itself lives in main.py (GUI); these tests pin the engine-facing
#  pieces: the PrimalCompanion enum round-trips on Stats, the level/PB scaling
#  (helpers.compute_companion_loadout), and that an attack built from that loadout
#  resolves with to-hit = the Ranger's spell-attack modifier and damage bonus = PB.
# ─────────────────────────────────────────────────────────────────────────────

def _companion_blocks():
    path = os.path.join(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"), "primal_companions.json")
    with open(path) as f:
        return {b["form"]: b for b in json.load(f)}


def _spawn_companion(engine, bm, block, pb, level, wis_mod, col, row):
    """Apply a Primal Companion loadout to a fresh agent; return its index."""
    stats_d, weapon_d = compute_companion_loadout(block, pb, level, wis_mod)
    idx = _place(engine, bm, block["name"], col, row)
    cs = engine.get_agent_stats(bm, idx)
    for k, v in stats_d.items():
        setattr(cs, k, v)
    engine.set_agent_stats(bm, idx, cs)
    engine.set_agent_weapons(bm, idx, [_dict_to_weapon(weapon_d), rpg.Weapon(), rpg.Weapon()])
    return idx


def test_primal_companion_enum_roundtrips():
    bm = setup_battle_map(); engine = setup_combat_engine()
    a = _place(engine, bm, "BeastMaster", 5, 5)
    s = engine.get_agent_stats(bm, a)
    for form in (rpg.PrimalCompanion.Land, rpg.PrimalCompanion.Sea, rpg.PrimalCompanion.Sky):
        s.primal_companion = form
        engine.set_agent_stats(bm, a, s)
        assert engine.get_agent_stats(bm, a).primal_companion == form
    print("✅ test_primal_companion_enum_roundtrips")


def test_companion_hp_ac_scale_with_ranger():
    blocks = _companion_blocks()
    land, _ = compute_companion_loadout(blocks["Land"], pb=4, level=11, wis_mod=3)
    assert land["hp_max"] == 5 + 5 * 11, land["hp_max"]   # Land: 5 + 5×level
    assert land["base_ac"] == 13 + 4, land["base_ac"]      # AC = 13 + PB
    sky, _ = compute_companion_loadout(blocks["Sky"], pb=3, level=5, wis_mod=2)
    assert sky["hp_max"] == 4 + 4 * 5, sky["hp_max"]       # Sky: 4 + 4×level
    print("✅ test_companion_hp_ac_scale_with_ranger")


def test_companion_attack_uses_spell_attack_mod():
    bm = setup_battle_map(); engine = setup_combat_engine()
    blocks = _companion_blocks()
    pb, wis_mod = 4, 3                       # Ranger spell-attack mod = 7
    # Place the target FIRST: _place() runs apply_agent_configs(), which recreates every agent
    # from its config and wipes stats/weapons set afterward. Spawning the companion last keeps its
    # loadout intact; the target's stats are then set with no further apply_agent_configs after.
    t = _place(engine, bm, "Dummy", 5, 6)
    comp = _spawn_companion(engine, bm, blocks["Land"], pb, 11, wis_mod, 5, 5)
    _target(engine, bm, t, hp=400, ac=1)
    r = _land(engine, bm, comp, t)
    assert r.attack_mod == pb + wis_mod, f"to-hit should be spell-attack mod {pb+wis_mod}, got {r.attack_mod}"
    assert r.damage_mod == pb, f"damage bonus should equal PB {pb}, got {r.damage_mod}"
    print("✅ test_companion_attack_uses_spell_attack_mod")


def test_sky_companion_attacks_with_dex():
    # The Sky beast has STR 6 but a finesse beak, so its to-hit still equals the
    # Ranger's spell-attack modifier rather than collapsing to the STR penalty.
    bm = setup_battle_map(); engine = setup_combat_engine()
    blocks = _companion_blocks()
    pb, wis_mod = 3, 2
    # Target placed before the companion: _place() → apply_agent_configs() recreates all agents and
    # would wipe a previously-configured companion. Spawn the companion last (see sibling test).
    t = _place(engine, bm, "Dummy", 5, 6)
    comp = _spawn_companion(engine, bm, blocks["Sky"], pb, 5, wis_mod, 5, 5)
    _target(engine, bm, t, hp=400, ac=1)
    r = _land(engine, bm, comp, t)
    assert r.attack_mod == pb + wis_mod, r.attack_mod
    assert r.damage_mod == pb, r.damage_mod
    print("✅ test_sky_companion_attacks_with_dex")


def test_bestial_fury_second_attack_at_l11():
    # R4 (D9): Bestial Fury's second strike is not baked into the loadout — the engine grants it
    # only on a commanded turn / a Beast's Strike (test_ranger_subclasses.py covers that).
    blocks = _companion_blocks()
    at, _ = compute_companion_loadout(blocks["Land"], pb=4, level=11, wis_mod=3)
    assert at["num_attacks"] == 1, at["num_attacks"]
    print("✅ test_bestial_fury_second_attack_at_l11")


def test_exceptional_training_l7():
    # R4 (D9): the loadout keeps the natural damage type and no Cunning Action at any level. The
    # engine picks Force-or-natural per attack and gives Dash/Disengage/Hide only on a commanded turn.
    blocks = _companion_blocks()
    at, w_at = compute_companion_loadout(blocks["Land"], pb=3, level=7, wis_mod=2)
    assert not at["has_cunning_action"], "Cunning Action is per commanded turn, not baked in"
    assert w_at["physical_damage_types"] and not w_at["magic_damage_types"], "natural type kept"
    print("✅ test_exceptional_training_l7")


def test_bestial_fury_hm_splash_once_per_turn():
    # L11 Bestial Fury: the first time each turn the companion hits the creature marked by its
    # owning Ranger's Hunter's Mark, it deals extra (Force) damage equal to the mark's dice.
    bm = setup_battle_map(); engine = setup_combat_engine()
    blocks = _companion_blocks()
    pb, wis_mod, lvl = 4, 3, 11
    # Place everyone FIRST (each _place runs apply_agent_configs and wipes prior stats), then config.
    t      = _place(engine, bm, "Quarry", 5, 6)
    ranger = _place(engine, bm, "BeastMaster", 6, 6)
    comp   = _place(engine, bm, blocks["Land"]["name"], 5, 5)
    _target(engine, bm, t, hp=600, ac=1)
    rs = engine.get_agent_stats(bm, ranger)
    rs.character_class = rpg.CharacterClass.Ranger
    rs.ranger_subclass = rpg.RangerSubclass.BeastMaster
    rs.char_level = lvl
    rs.prof_bonus = pb
    rs.hunters_mark_target     = t
    rs.hunters_mark_dice       = 1
    rs.hunters_mark_die_size   = 6
    rs.hunters_mark_damage_type = FORCE
    engine.set_agent_stats(bm, ranger, rs)
    stats_d, weapon_d = compute_companion_loadout(blocks["Land"], pb, lvl, wis_mod)
    cs = engine.get_agent_stats(bm, comp)
    for k, v in stats_d.items():
        setattr(cs, k, v)
    engine.set_agent_stats(bm, comp, cs)
    engine.set_agent_weapons(bm, comp, [_dict_to_weapon(weapon_d), rpg.Weapon(), rpg.Weapon()])
    bm.set_agent_summoner_idx(comp, ranger)
    bm.set_agent_summon_spell(comp, "Primal Companion")

    def _has_fury(r):
        return any(lbl == "bestial fury" for lbl, _ in r.damage_breakdown)

    r1 = _land(engine, bm, comp, t)
    assert _has_fury(r1), f"first marked hit should carry Bestial Fury: {r1.damage_breakdown}"
    r2 = _land(engine, bm, comp, t)
    assert not _has_fury(r2), f"once per turn — second hit no Fury: {r2.damage_breakdown}"
    print("✅ test_bestial_fury_hm_splash_once_per_turn")


def test_bestial_fury_only_on_marked_target():
    # The splash fires only against the Ranger's Hunter's Mark target, not bystanders.
    bm = setup_battle_map(); engine = setup_combat_engine()
    blocks = _companion_blocks()
    pb, wis_mod, lvl = 4, 3, 11
    marked   = _place(engine, bm, "Quarry", 5, 6)
    other    = _place(engine, bm, "Bystander", 6, 6)
    ranger   = _place(engine, bm, "BeastMaster", 7, 6)
    comp     = _place(engine, bm, blocks["Land"]["name"], 5, 5)
    _target(engine, bm, marked, hp=600, ac=1)
    _target(engine, bm, other, hp=600, ac=1)
    rs = engine.get_agent_stats(bm, ranger)
    rs.character_class = rpg.CharacterClass.Ranger
    rs.ranger_subclass = rpg.RangerSubclass.BeastMaster
    rs.char_level = lvl
    rs.prof_bonus = pb
    rs.hunters_mark_target     = marked
    rs.hunters_mark_dice       = 1
    rs.hunters_mark_die_size   = 6
    rs.hunters_mark_damage_type = FORCE
    engine.set_agent_stats(bm, ranger, rs)
    stats_d, weapon_d = compute_companion_loadout(blocks["Land"], pb, lvl, wis_mod)
    cs = engine.get_agent_stats(bm, comp)
    for k, v in stats_d.items():
        setattr(cs, k, v)
    engine.set_agent_stats(bm, comp, cs)
    engine.set_agent_weapons(bm, comp, [_dict_to_weapon(weapon_d), rpg.Weapon(), rpg.Weapon()])
    bm.set_agent_summoner_idx(comp, ranger)
    bm.set_agent_summon_spell(comp, "Primal Companion")
    r = _land(engine, bm, comp, other)
    assert not any(lbl == "bestial fury" for lbl, _ in r.damage_breakdown), \
        f"no Fury vs an unmarked bystander: {r.damage_breakdown}"
    print("✅ test_bestial_fury_only_on_marked_target")


def test_companion_movement_modes():
    blocks = _companion_blocks()
    sky, _  = compute_companion_loadout(blocks["Sky"],  pb=2, level=3, wis_mod=2)
    land, _ = compute_companion_loadout(blocks["Land"], pb=2, level=3, wis_mod=2)
    sea, _  = compute_companion_loadout(blocks["Sea"],  pb=2, level=3, wis_mod=2)
    assert sky["speed_fly"] == 60 and land["speed_fly"] == 0
    assert sea["speed_swim"] == 40 and land["speed_swim"] == 0
    assert land["speed_walk"] == 40
    print("✅ test_companion_movement_modes")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 4 — Class utility (Tireless / Nature's Veil / Feral Senses)
# ─────────────────────────────────────────────────────────────────────────────

def _ranger_stats(level, wis=16):
    """A bare Stats configured as a plain (no-subclass) Ranger of the given level."""
    s = rpg.Stats()
    s.wis = wis
    s.set_class_level(rpg.CharacterClass.Ranger, level)
    s.initialize_class_resources(rpg.CharacterClass.Ranger, level)
    return s


def test_tireless_resource_scales_with_wis():
    # Uses = max(1, WIS mod) per Long Rest, only from L10.
    assert _ranger_stats(9).get_resource("Tireless") is None, "no Tireless before L10"
    s = _ranger_stats(10, wis=16)   # WIS +3
    tl = s.get_resource("Tireless")
    assert tl is not None and tl.max == 3, f"uses = WIS mod (3), got {tl.max if tl else None}"
    low = _ranger_stats(10, wis=8)  # WIS -1 → min one use
    tll = low.get_resource("Tireless")
    assert tll is not None and tll.max == 1, f"at least 1 use even with negative WIS mod, got {tll.max}"
    print("✅ test_tireless_resource_scales_with_wis")


def test_natures_veil_resource_l14():
    assert _ranger_stats(13).get_resource("Nature's Veil") is None, "no Nature's Veil before L14"
    s = _ranger_stats(14, wis=16)   # WIS +3
    nv = s.get_resource("Nature's Veil")
    assert nv is not None and nv.max == 3, f"uses = WIS mod (3), got {nv.max if nv else None}"
    print("✅ test_natures_veil_resource_l14")


def test_feral_senses_blindsight_l18():
    assert _ranger_stats(17).blindsight_range == 0, "no Blindsight before L18"
    assert _ranger_stats(18).blindsight_range == 30, "Feral Senses grants Blindsight 30 ft at L18"
    print("✅ test_feral_senses_blindsight_l18")


def _hunters_mark_spell():
    """Mirrors spells.json: Hunter's Mark just marks the quarry — Automatic (no attack roll / no save),
    no on-cast damage. The +1d6 lives in the marked-target rider (applyAttackResult), not here."""
    sp = rpg.Spell()
    sp.name = "Hunter's Mark"
    sp.level = 1
    sp.geometry = rpg.SpellGeometry.Single
    sp.attack_type = rpg.SpellAttack.Automatic
    sp.range = 90
    sp.duration = 1
    sp.requires_concentration = True
    return sp


def test_hunters_mark_cast_no_attack_no_damage():
    """Casting Hunter's Mark marks the quarry with no attack roll, no save, and no on-cast damage.
    Regression: it used to be attack_type=AttackRoll carrying a 1d6, so a high-AC target could dodge
    the mark and a hit dealt phantom damage on cast."""
    bm = setup_battle_map(); engine = setup_combat_engine()
    ranger = _place(engine, bm, "Ranger", 5, 5)
    quarry = _place(engine, bm, "Quarry", 6, 5)
    engine.set_agent_spells(bm, ranger, [_hunters_mark_spell()])
    rs = engine.get_agent_stats(bm, ranger)
    rs.spell_slots_remaining = [9, 0, 0, 0, 0, 0, 0, 0, 0]
    rs.spellcasting_ability = 4  # WIS
    engine.set_agent_stats(bm, ranger, rs)
    qs = engine.get_agent_stats(bm, quarry)
    qs.hp_max = 50; qs.hp_cur = 50; qs.base_ac = 100   # unhittable by any attack roll
    engine.set_agent_stats(bm, quarry, qs)

    action = rpg.SpellAction()
    action.caster_idx = ranger
    action.spell_idx = 0
    action.target_indices = [quarry]
    engine.resolve_cast(bm, action)

    assert engine.get_agent_stats(bm, quarry).hp_cur == 50, "Hunter's Mark deals no damage on cast"
    assert engine.get_agent_stats(bm, ranger).hunters_mark_target == quarry, \
        "the quarry is marked despite AC 100 (no attack roll gates the mark)"
    c = engine.get_agent_conditions(bm, ranger)
    assert c.concentrating and c.concentrating_on == "Hunter's Mark", "the caster concentrates on the mark"
    print("✅ test_hunters_mark_cast_no_attack_no_damage")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3 — Hunter L11 Superior Hunter's Prey (HM-damage splash within 30 ft)
# ─────────────────────────────────────────────────────────────────────────────

def test_superior_hunters_prey_splashes_second_creature():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 11)
    _set_mark(engine, bm, a, t, dice=1, die=6)
    before = engine.get_agent_stats(bm, other).hp_cur
    _land(engine, bm, a, t)
    after = engine.get_agent_stats(bm, other).hp_cur
    assert after < before, \
        f"Superior Hunter's Prey splashes HM damage to a 2nd creature within 30 ft ({before}->{after})"
    assert engine.get_agent_conditions(bm, a).superior_prey_used, "the splash sets the once/turn flag"
    print("✅ test_superior_hunters_prey_splashes_second_creature")


def test_superior_hunters_prey_once_per_turn():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 11)
    _set_mark(engine, bm, a, t, dice=1, die=6)
    _land(engine, bm, a, t)
    h1 = engine.get_agent_stats(bm, other).hp_cur   # after the one allowed splash
    # Same turn (no turn() reset): further hits on the mark must NOT splash again.
    for _ in range(20):
        _attack(engine, bm, a, t)
        _target(engine, bm, t, hp=400)              # keep the mark alive so we keep hitting it
    assert engine.get_agent_stats(bm, other).hp_cur == h1, "Superior Hunter's Prey is once per turn"
    print("✅ test_superior_hunters_prey_once_per_turn")


def test_superior_hunters_prey_requires_l11():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, a, 10)                 # one level short
    _set_mark(engine, bm, a, t, dice=1, die=6)
    before = engine.get_agent_stats(bm, other).hp_cur
    _land(engine, bm, a, t)
    assert engine.get_agent_stats(bm, other).hp_cur == before, "no splash before Hunter L11"
    assert not engine.get_agent_conditions(bm, a).superior_prey_used
    print("✅ test_superior_hunters_prey_requires_l11")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3 — Hunter L15 Superior Hunter's Defense (resist a hit — OnHit reaction)
# ─────────────────────────────────────────────────────────────────────────────

class _SHDDecider(rpg.CombatDecider):
    """At an OnHit defender window, pick Superior Hunter's Defense (else Skip)."""
    def __init__(self):
        super().__init__()
        self.onhit_offers = 0
    def choose_reaction(self, ctx):
        resp = rpg.ReactionResponse(); resp.option = -1
        if ctx.window == rpg.ReactionWindow.OnHit:
            self.onhit_offers += 1
            for i, o in enumerate(ctx.options):
                if o.kind == rpg.ReactionOptionKind.Feature and o.feature == "SuperiorHuntersDefense":
                    resp.option = i
                    break
        return resp


def test_superior_hunters_defense_gate_l15():
    bm, engine, a, t, other = _fresh()
    _make_hunter(engine, bm, t, 14)
    assert not engine.can_superior_hunter_defense(bm, t), "no Superior Hunter's Defense before L15"
    _make_hunter(engine, bm, t, 15)
    assert engine.can_superior_hunter_defense(bm, t), "Hunter L15 may use Superior Hunter's Defense"
    # Spending the reaction closes the window.
    c = engine.get_agent_conditions(bm, t); c.reaction_used = True; engine.set_agent_conditions(bm, t, c)
    assert not engine.can_superior_hunter_defense(bm, t), "no reaction left → unavailable"
    print("✅ test_superior_hunters_defense_gate_l15")


def test_superior_hunters_defense_halves_damage():
    bm = setup_battle_map()
    engine = setup_combat_engine()
    atk = _place(engine, bm, "Brute", 5, 5)
    hunter = _place(engine, bm, "Hunter", 6, 5)
    # Big, reliable damage so the halving is unambiguous.
    w = _weapon(die=6)
    w.bonus_damage = 100
    engine.set_agent_weapons(bm, atk, [w, rpg.Weapon(), rpg.Weapon()])
    _make_hunter(engine, bm, hunter, 15)
    ht = engine.get_agent_stats(bm, hunter); ht.base_ac = 10; ht.hp_max = 500; ht.hp_cur = 500
    engine.set_agent_stats(bm, hunter, ht)

    dec = _SHDDecider(); engine.set_decider(dec)
    r = _land(engine, bm, atk, hunter)
    assert dec.onhit_offers >= 1, "the OnHit defender window should have opened for the Hunter"
    reduction = None
    for label, amount in r.damage_breakdown:
        if label == "superior hunter's defense":
            reduction = amount
    assert reduction is not None and reduction < 0, \
        f"Superior Hunter's Defense records a negative reduction, got {reduction}"
    assert sum(e[1] for e in r.damage_breakdown) == r.total_damage, "breakdown must sum to total_damage"
    assert engine.get_agent_conditions(bm, hunter).reaction_used, "the reaction is consumed"
    engine.set_decider(None)
    print("✅ test_superior_hunters_defense_halves_damage")


# ─────────────────────────────────────────────────────────────────────────────
#  Phase 3 — Gloom Stalker L11 Stalker's Flurry: Sudden Strike (free extra attack)
# ─────────────────────────────────────────────────────────────────────────────

def test_stalkers_flurry_pending_at_l11():
    bm, engine, a, t, other = _fresh()
    _make_gloom(engine, bm, a, level=11)
    _take_dreadful(engine, bm, a, _land(engine, bm, a, t))
    assert engine.get_agent_conditions(bm, a).stalkers_flurry_pending, \
        "Dreadful Strike at L11 opens the Stalker's Flurry choice"
    assert engine.choose_stalkers_flurry(bm, a, 1)
    c = engine.get_agent_conditions(bm, a)
    assert c.sudden_strike_available and not c.stalkers_flurry_pending, "Sudden Strike chosen → armed"
    print("✅ test_stalkers_flurry_pending_at_l11")


def test_no_stalkers_flurry_before_l11():
    bm, engine, a, t, other = _fresh()
    _make_gloom(engine, bm, a, level=10)
    r = _take_dreadful(engine, bm, a, _land(engine, bm, a, t))
    assert _dreadful_amount(r) is not None, "Dreadful Strike still fires at L10"
    c = engine.get_agent_conditions(bm, a)
    assert not c.stalkers_flurry_pending and not c.sudden_strike_available, \
        "no Stalker's Flurry before Gloom Stalker L11"
    print("✅ test_no_stalkers_flurry_before_l11")


# ─────────────────────────────────────────────────────────────────────────────

def run_all():
    fns = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    for fn in fns:
        fn()
    print(f"\n🎉 All {len(fns)} Ranger tests passed")


if __name__ == "__main__":
    run_all()
