#!/usr/bin/env python3
"""
Etherealness and Wind Walk — ADDRESSING_OPEN_ITEMS.md SP3.

* Etherealness (D8): the caster steps into the Border Ethereal: the DM's Untouchable two-way
  seal. It ends by the same toggle (the DM condition menu), so there is no timer here.
* Wind Walk (D7): the caster and up to ten willing creatures within 30 ft take a cloud form:
  Fly 300 ft (no other speed), immune to Prone, can't attack or cast (only Dash/Disengage),
  and Resistance to Bludgeoning/Piercing/Slashing (2024 text). It is Gaseous Form's machinery at
  Fly 300; reverting is a free click (`end_wind_walk`) that restores each creature's own speeds.

Spells come straight from gui/spells.json via the real helpers._dict_to_spell.
"""

import sys
import os

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_cantrip_scaling import _spell_dicts, _load_spell, _place, _caster
from test_helpers import setup_battle_map, setup_combat_engine


def _cast(engine, bm, caster, name, targets, slot):
    engine.set_agent_spells(bm, caster, [_load_spell(name)])
    a = rpg.SpellAction()
    a.caster_idx = caster
    a.spell_idx = 0
    a.slot_level = slot
    a.target_indices = list(targets)
    return engine.execute_spell(bm, a)


def _speeds(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    return (s.speed_walk, s.speed_fly, s.speed_swim, s.speed_burrow)


def _party():
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Druid", 5, 5, 1)
    ally = _place(engine, bm, "Fighter", 6, 5, 1)
    foe = _place(engine, bm, "Orc", 5, 6, 2)
    _caster(engine, bm, me, {rpg.CharacterClass.Druid: 13})
    return bm, engine, me, ally, foe


# ── Etherealness ─────────────────────────────────────────────────────────────

def test_etherealness_json():
    d = next(x for x in _spell_dicts() if x["name"] == "Etherealness")
    assert d["type"] == "Help" and d["range"] == 0 and d["level"] == 7
    print("✅ test_etherealness_json passed")


def test_etherealness_makes_the_caster_untouchable():
    bm, engine, me, ally, foe = _party()
    assert not engine.get_agent_conditions(bm, me).untouchable
    r = _cast(engine, bm, me, "Etherealness", [me], 7)
    assert r.valid
    assert engine.get_agent_conditions(bm, me).untouchable
    assert not engine.get_agent_conditions(bm, ally).untouchable, "self only"

    # The seal holds: the adjacent Orc can't land a blow on the ethereal caster.
    for _ in range(20):
        c = engine.get_agent_conditions(bm, foe)
        c.action_used = False
        engine.set_agent_conditions(bm, foe, c)
        res = engine.execute_action(bm, rpg.Attack(foe, me, 0))
        assert not res.hit, "Untouchable: out of reach"

    # The DM toggle ends it (menus/board.py toggles the same flag).
    c = engine.get_agent_conditions(bm, me)
    c.untouchable = False
    engine.set_agent_conditions(bm, me, c)
    assert not engine.get_agent_conditions(bm, me).untouchable
    print("✅ test_etherealness_makes_the_caster_untouchable passed")


# ── Wind Walk ────────────────────────────────────────────────────────────────

def test_wind_walk_json():
    d = next(x for x in _spell_dicts() if x["name"] == "Wind Walk")
    assert d["type"] == "Help" and d["geometry"] == "Multiple"
    assert d["range"] == 30 and d["num_targets"] == 11 and not d["requires_concentration"]
    assert d["conditions"][0]["condition_name"] == "WindWalk"
    print("✅ test_wind_walk_json passed")


def test_wind_walk_cloud_form():
    bm, engine, me, ally, foe = _party()
    before = {i: _speeds(engine, bm, i) for i in (me, ally)}
    r = _cast(engine, bm, me, "Wind Walk", [me, ally], 6)
    assert r.valid

    for i in (me, ally):
        c = engine.get_agent_conditions(bm, i)
        assert c.wind_walk and c.gaseous_form
        assert _speeds(engine, bm, i) == (0, 300, 0, 0), _speeds(engine, bm, i)
        s = engine.get_agent_stats(bm, i)
        assert s.physical_damage_multipliers[int(rpg.PhysicalDamage.Slashing)] == 0.5
    assert not engine.get_agent_conditions(bm, foe).wind_walk

    # Immune to Prone.
    engine.apply_prone(bm, ally)
    assert not engine.get_agent_conditions(bm, ally).prone

    # Can't attack in cloud form.
    res = engine.execute_action(bm, rpg.Attack(ally, foe, 0))
    assert not res.hit

    # Reverting is a free click, per creature: the ally gets its own speeds back,
    # the caster stays a cloud.
    assert engine.end_wind_walk(bm, ally)
    c = engine.get_agent_conditions(bm, ally)
    assert not c.wind_walk and not c.gaseous_form
    assert _speeds(engine, bm, ally) == before[ally]
    assert engine.get_agent_conditions(bm, me).wind_walk
    assert not engine.end_wind_walk(bm, ally), "already reverted"

    assert engine.end_wind_walk(bm, me)
    assert _speeds(engine, bm, me) == before[me]
    print("✅ test_wind_walk_cloud_form passed")


def test_wind_walk_ends_at_zero_hp():
    bm, engine, me, ally, foe = _party()
    before = _speeds(engine, bm, ally)
    _cast(engine, bm, me, "Wind Walk", [ally], 6)
    assert engine.get_agent_conditions(bm, ally).wind_walk
    s = engine.get_agent_stats(bm, ally)
    s.hp_cur = 0
    engine.set_agent_stats(bm, ally, s)
    engine.apply_unconscious(bm, ally)
    c = engine.get_agent_conditions(bm, ally)
    assert not c.wind_walk and not c.gaseous_form
    assert _speeds(engine, bm, ally) == before
    assert not engine.end_wind_walk(bm, ally), "the tracked condition went with it"
    print("✅ test_wind_walk_ends_at_zero_hp passed")


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)
             and v.__module__ == __name__]
    failed = 0
    for t in tests:
        try:
            t()
        except Exception as e:  # noqa: BLE001
            failed += 1
            print(f"❌ {t.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)
