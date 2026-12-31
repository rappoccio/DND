#!/usr/bin/env python3
"""
Test suite for the Alhoon (CR 10 undead mind flayer wizard): a data-only monster.

The creature is built from the shipped bestiary record through the App's own loaders
(stats, weapons, innate spells), then exercised in the engine:

  · Stat block: AC / HP / speeds / saves / resistances / condition immunities / creature type.
  · Attacks: Chilling Grasp and Arcane Bolt are +8 to hit; the Bolt is a flat 8d6 Force.
  · Chilling Grasp is modeled on the Vampire's Bite (the reduceHPMax rider): it heals the
    Alhoon by the Necrotic damage dealt and lowers the target's HP maximum by as much.
  · Mind Blast (Recharge 5-6): 60 ft cone, DC 16 INT; a failure takes 4d8+4 Psychic and is
    Stunned (save ends), a success takes nothing, and no zone or repeating damage is left.
  · Negate Spell: Counterspell, 3/day.

Saves are made certain by the numbers rather than by the seed: INT 1 tops out at 15 against
DC 16, +20 can't roll under it, and the Counterspell test raises the DC out of reach.
"""

import copy
import json
import os
import sys

# Must precede the first pygame import (main imports it).
os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_GUI = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
sys.path.insert(0, _GUI)

import rpg_battle_map as rpg
from main import App
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle
from test_counterspell import CounterspellDecider, _magic_missile, _mm_action

NECROTIC = int(rpg.MagicDamage.Necrotic)


# ── Setup ────────────────────────────────────────────────────────────────────

def _record():
    with open(os.path.join(_GUI, "DND2024_MonsterStats.json"), encoding="utf-8") as f:
        return json.load(f)["Alhoon"]


def _loader(bm, engine):
    """An App with only what the bestiary loaders read: no window, no map."""
    app = App.__new__(App)
    app.bm, app.combat = bm, engine
    app.weapon_name_to_dict = {}
    with open(os.path.join(_GUI, "spells.json"), encoding="utf-8") as f:
        app.all_spells = json.load(f)
    app.spell_name_to_idx = {s["name"]: i for i, s in enumerate(app.all_spells)}
    app._spell_metadata, app._agent_meta = {}, {}
    app._sync_item_spells = lambda _idx: None
    return app


def _setup(*others):
    """The Alhoon at (5,5) plus one 500 HP, AC 1 creature per (name, col, row).
    Returns (bm, engine, alhoon, *other indices)."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    alhoon = add_agent_to_battle(engine, bm, create_test_agent("Alhoon", 5, 5))
    idxs = [add_agent_to_battle(engine, bm, create_test_agent(n, c, r), hp=500, ac=1)
            for n, c, r in others]
    # After every add: apply_agent_configs rebuilds the earlier agents.
    bm.set_agent_faction(alhoon, 1)
    for i in idxs:
        bm.set_agent_faction(i, 2)
    app, rec = _loader(bm, engine), copy.deepcopy(_record())
    engine.set_agent_stats(bm, alhoon, app._mob_stats_to_d_d_stats(rec))
    engine.set_agent_weapons(bm, alhoon, app._auto_weapons_from_mob_stats(rec))
    app._load_npc_spells_from_record(alhoon, rec)
    return (bm, engine, alhoon, *idxs)


def _edit(engine, bm, idx, **fields):
    s = engine.get_agent_stats(bm, idx)
    for k, v in fields.items():
        setattr(s, k, v)
    engine.set_agent_stats(bm, idx, s)


def _spell(engine, bm, idx, name):
    """(spell index, Spell) of a known spell."""
    for i, sp in enumerate(engine.get_agent_spells(bm, idx)):
        if sp.name == name:
            return i, sp
    raise AssertionError(f"the Alhoon doesn't know {name}")


def _swing_until_hit(engine, bm, attacker, target, weapon_idx):
    a = rpg.Attack()
    a.attacker_idx, a.target_idx, a.weapon_idx = attacker, target, weapon_idx
    for _ in range(25):
        r = engine.execute_action(bm, a)
        assert r.valid, "the attack should be legal"
        if r.hit:
            return r
    raise AssertionError("no hit in 25 swings against AC 1")


def _mind_blast(engine, bm, alhoon, col, row):
    a = rpg.SpellAction()
    a.caster_idx = alhoon
    a.spell_idx = _spell(engine, bm, alhoon, "AlhoonMindBlast")[0]
    a.aoe_col, a.aoe_row = col, row
    return engine.execute_spell(bm, a)


# ── Stat block ───────────────────────────────────────────────────────────────

def test_stat_block():
    bm, engine, alhoon = _setup()
    s = engine.get_agent_stats(bm, alhoon)
    assert (s.str, s.dex, s.con, s.intel, s.wis, s.cha) == (11, 12, 16, 19, 17, 17)
    assert (s.hp_max, s.hp_cur, s.base_ac) == (150, 150, 15)
    assert (s.speed_walk, s.speed_fly) == (30, 15)
    assert (s.prof_bonus, s.num_attacks) == (4, 2)
    saves = [s.save_prof_str, s.save_prof_dex, s.save_prof_con,
             s.save_prof_intel, s.save_prof_wis, s.save_prof_cha]
    assert saves == [False, False, True, True, True, True], saves
    assert s.is_npc and s.is_undead and not s.is_humanoid
    assert s.magic_resistance
    assert sorted(s.condition_immunities) == ["Charmed", "Exhaustion", "Frightened",
                                              "Paralyzed", "Poisoned"]
    mult = {t: s.magic_damage_multipliers[int(getattr(rpg.MagicDamage, t))]
            for t in ("Cold", "Lightning", "Necrotic", "Poison", "Psychic", "Fire")}
    assert mult == {"Cold": 0.5, "Lightning": 0.5, "Necrotic": 0.5, "Poison": 0.0,
                    "Psychic": 1.0, "Fire": 1.0}, mult
    print("✅ test_stat_block passed")


def test_spell_uses():
    """At will / 3 a day / 1 a day / recharge, as loaded onto the creature."""
    bm, engine, alhoon = _setup()
    known = {sp.name: sp for sp in engine.get_agent_spells(bm, alhoon)}
    assert len(known) == len(_record()["spell_indices"]) == 14, sorted(known)
    assert known["Counterspell"].uses_max == 3
    for name in ("Dominate Monster", "Globe of Invulnerability", "Invisibility",
                 "Modify Memory", "Plane Shift", "Wall of Force"):
        assert known[name].uses_max == 1, name
    for name in ("Detect Magic", "Detect Thoughts", "Disguise Self"):
        assert known[name].uses_max == 99, name          # the catalog's "at will" budget
    for name in ("Dancing Lights", "Mage Hand", "Prestidigitation"):
        assert known[name].level == 0, name
    blast = known["AlhoonMindBlast"]
    assert (blast.recharge_min, blast.uses_max, blast.expended) == (5, 1, False)
    print("✅ test_spell_uses passed")


# ── Attacks ──────────────────────────────────────────────────────────────────

def test_arcane_bolt():
    """+8 to hit, 120 ft, and exactly the dice: no ability modifier in the damage."""
    bm, engine, alhoon, foe = _setup(("Foe", 8, 5))
    bolt = engine.get_agent_weapons(bm, alhoon)[2]
    assert (bolt.name, bolt.normal_range_ft, bolt.long_range_ft) == ("Arcane Bolt", 120, 120)
    r = _swing_until_hit(engine, bm, alhoon, foe, 2)
    assert r.attack_mod == 8, r.attack_mod
    assert list(r.magic_damage_types) == [rpg.MagicDamage.Force]
    assert len(r.dice_results) == (16 if r.critical else 8), list(r.dice_results)
    assert r.total_damage == sum(r.dice_results), (r.total_damage, list(r.dice_results))
    print("✅ test_arcane_bolt passed")


def test_chilling_grasp_drains():
    """The Vampire Bite's rider: heal by the Necrotic dealt, target's HP maximum down by it."""
    bm, engine, alhoon, foe = _setup(("Foe", 6, 5))
    assert engine.get_agent_weapons(bm, alhoon)[0].name == "Chilling Grasp"
    _edit(engine, bm, alhoon, hp_cur=50)
    r = _swing_until_hit(engine, bm, alhoon, foe, 0)
    assert r.attack_mod == 8, r.attack_mod
    assert list(r.magic_damage_types) == [rpg.MagicDamage.Necrotic]
    assert len(r.dice_results) == (8 if r.critical else 4), list(r.dice_results)
    assert r.total_damage == sum(r.dice_results), (r.total_damage, list(r.dice_results))

    me, tgt = engine.get_agent_stats(bm, alhoon), engine.get_agent_stats(bm, foe)
    assert me.hp_cur == 50 + r.total_damage, (me.hp_cur, r.total_damage)
    assert tgt.available_hit_points == r.total_damage
    assert tgt.effective_max_hp == 500 - r.total_damage
    print("✅ test_chilling_grasp_drains passed")


def test_chilling_grasp_against_necrotic_immunity():
    """No Necrotic gets through, so nothing is drained and nothing is healed."""
    bm, engine, alhoon, foe = _setup(("Foe", 6, 5))
    _edit(engine, bm, alhoon, hp_cur=50)
    s = engine.get_agent_stats(bm, foe)
    s.set_magic_damage_multiplier(NECROTIC, 0.0)
    engine.set_agent_stats(bm, foe, s)
    _swing_until_hit(engine, bm, alhoon, foe, 0)
    assert engine.get_agent_stats(bm, alhoon).hp_cur == 50
    tgt = engine.get_agent_stats(bm, foe)
    assert (tgt.hp_cur, tgt.available_hit_points) == (500, 0)
    print("✅ test_chilling_grasp_against_necrotic_immunity passed")


# ── Mind Blast ───────────────────────────────────────────────────────────────

def test_mind_blast_failed_save():
    """In the cone: 4d8+4 and Stunned, save ends. Behind the Alhoon: untouched."""
    bm, engine, alhoon, front, behind = _setup(("Front", 7, 5), ("Behind", 3, 5))
    _edit(engine, bm, front, intel=1)
    res = _mind_blast(engine, bm, alhoon, 7, 5)
    assert res.valid
    assert [tr.target_idx for tr in res.target_results] == [front]
    tr = res.target_results[0]
    assert (tr.save_dc, tr.saved) == (16, False)
    assert len(tr.dice_results) == 4 and tr.total_damage == sum(tr.dice_results) + 4, \
        (tr.total_damage, list(tr.dice_results))
    assert engine.get_agent_stats(bm, front).hp_cur == 500 - tr.total_damage
    assert engine.get_agent_stats(bm, behind).hp_cur == 500

    assert engine.get_agent_conditions(bm, front).stunned
    assert not engine.get_agent_conditions(bm, behind).stunned
    conds = [c for c in engine.active_agent_conditions if c.agent_idx == front]
    assert [c.condition_name for c in conds] == ["Stunned"]
    c = conds[0]
    assert (c.turns_remaining, c.save_dc, c.save_repeat_turns) == (10, 16, 1)   # 1 minute
    assert c.save_ability == rpg.SaveAbility.SaveInt and c.save_at_end_of_turn
    print("✅ test_mind_blast_failed_save passed")


def test_mind_blast_successful_save():
    """A success is no damage (not half) and no stun."""
    bm, engine, alhoon, front = _setup(("Front", 7, 5))
    _edit(engine, bm, front, intel=30, prof_bonus=10, save_prof_intel=True)
    tr = _mind_blast(engine, bm, alhoon, 7, 5).target_results[0]
    assert tr.saved and tr.total_damage == 0, (tr.saved, tr.total_damage)
    assert engine.get_agent_stats(bm, front).hp_cur == 500
    assert not engine.get_agent_conditions(bm, front).stunned
    print("✅ test_mind_blast_successful_save passed")


def test_mind_blast_is_one_burst_then_recharges():
    """Nothing lingers to deal the damage again, and the blast is spent until it recharges."""
    bm, engine, alhoon, front = _setup(("Front", 7, 5))
    _edit(engine, bm, front, intel=1)
    assert _mind_blast(engine, bm, alhoon, 7, 5).valid
    assert not list(engine.active_effects), "no per-turn damage on the target"
    assert not list(bm.active_spell_effects), "no zone left on the map"

    blast = _spell(engine, bm, alhoon, "AlhoonMindBlast")[1]
    assert blast.expended and blast.uses_remaining == 0
    for _ in range(100):                      # a 5-6 on a d6: 100 misses is (2/3)^100
        engine.begin_turn(bm, alhoon)
        blast = _spell(engine, bm, alhoon, "AlhoonMindBlast")[1]
        if not blast.expended:
            break
    assert not blast.expended and blast.uses_remaining == 1, "it should recharge"
    print("✅ test_mind_blast_is_one_burst_then_recharges passed")


# ── Negate Spell ─────────────────────────────────────────────────────────────

def test_negate_spell_three_a_day():
    """Counterspell, 3/day: three spells stopped, and no window for the fourth."""
    bm, engine, alhoon, mage, victim = _setup(("Mage", 5, 7), ("Victim", 7, 7))
    engine.set_agent_spells(bm, mage, [_magic_missile()])
    _edit(engine, bm, mage, con=10, spell_slots_remaining=[9, 0, 0, 0, 0, 0, 0, 0, 0])
    _edit(engine, bm, alhoon, spell_dc_bonus=10)     # DC 26: even a natural 20 fails

    for left in (2, 1, 0):
        dec = CounterspellDecider(cast=True)
        engine.set_decider(dec)
        engine.resolve_cast(bm, _mm_action(mage, victim))
        assert engine.last_cast_countered(), f"with {left + 1} uses the spell is countered"
        assert engine.get_agent_stats(bm, victim).hp_cur == 500
        assert _spell(engine, bm, alhoon, "Counterspell")[1].uses_remaining == left
        c = engine.get_agent_conditions(bm, alhoon)
        assert c.reaction_used, "it costs the Reaction"
        c.reaction_used = False                              # the next round
        engine.set_agent_conditions(bm, alhoon, c)

    dec = CounterspellDecider(cast=True)
    engine.set_decider(dec)
    engine.resolve_cast(bm, _mm_action(mage, victim))
    assert dec.windows == [], "no uses left → no window"
    assert engine.get_agent_stats(bm, victim).hp_cur < 500, "the fourth spell lands"
    print("✅ test_negate_spell_three_a_day passed")


if __name__ == "__main__":
    test_stat_block()
    test_spell_uses()
    test_arcane_bolt()
    test_chilling_grasp_drains()
    test_chilling_grasp_against_necrotic_immunity()
    test_mind_blast_failed_save()
    test_mind_blast_successful_save()
    test_mind_blast_is_one_burst_then_recharges()
    test_negate_spell_three_a_day()
    print("\nAll Alhoon tests passed ✅")
