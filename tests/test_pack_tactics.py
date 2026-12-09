#!/usr/bin/env python3
"""
Pack Tactics (Wolf, Tough Boss, …): the creature has Advantage on an attack roll against a
creature if at least one of its allies is within 5 ft of that creature and the ally isn't
Incapacitated. Stats.pack_tactics carries the trait; the monster data sets it for every stat
block whose traits list "Pack Tactics".
"""

import sys
import os
import json
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from agent_loader import dict_to_stats
from test_helpers import (setup_battle_map, setup_combat_engine, create_test_agent,
                          add_agent_to_battle, STATS_PATH)


def _wpn():
    w = rpg.Weapon()
    w.name = "Bite"
    w.type = rpg.WeaponType.Melee
    w.damage_dice = 6
    w.damage_dice_count = 1
    w.range_short_feet = 5
    w.range_long_feet = 5
    return [w, rpg.Weapon(), rpg.Weapon()]


def _scene(ally_col=7, pack=True):
    """Wolf at (5,5) attacks Enemy at (6,5); a second pack member stands at (ally_col,5)."""
    bm = setup_battle_map()
    engine = setup_combat_engine()
    wolf  = add_agent_to_battle(engine, bm, create_test_agent("Wolf", 5, 5))
    ally  = add_agent_to_battle(engine, bm, create_test_agent("Wolf2", ally_col, 5))
    enemy = add_agent_to_battle(engine, bm, create_test_agent("Enemy", 6, 5))
    bm.set_agent_faction(wolf, 1)
    bm.set_agent_faction(ally, 1)
    bm.set_agent_faction(enemy, 2)
    s = engine.get_agent_stats(bm, wolf)
    s.pack_tactics = pack
    engine.set_agent_stats(bm, wolf, s)
    es = engine.get_agent_stats(bm, enemy)
    es.hp_max = es.hp_cur = 500
    engine.set_agent_stats(bm, enemy, es)
    engine.set_agent_weapons(bm, wolf, _wpn())
    return bm, engine, wolf, ally, enemy


def _attack(bm, engine, wolf, enemy):
    engine.begin_turn(bm, wolf)
    return engine.execute_action(bm, rpg.Attack(wolf, enemy, 0))


def test_ally_adjacent_to_target_grants_advantage():
    bm, engine, wolf, ally, enemy = _scene(ally_col=7)
    assert _attack(bm, engine, wolf, enemy).advantage, "an ally next to the target gives Advantage"
    print("✅ ally within 5 ft of the target → Advantage")


def test_no_trait_no_advantage():
    bm, engine, wolf, ally, enemy = _scene(ally_col=7, pack=False)
    assert not _attack(bm, engine, wolf, enemy).advantage, "without the trait, no Advantage"
    print("✅ no Pack Tactics trait → no Advantage")


def test_ally_too_far_no_advantage():
    bm, engine, wolf, ally, enemy = _scene(ally_col=9)   # 15 ft from the target
    assert not _attack(bm, engine, wolf, enemy).advantage, "an ally 15 ft away doesn't count"
    print("✅ ally beyond 5 ft → no Advantage")


def test_incapacitated_ally_no_advantage():
    bm, engine, wolf, ally, enemy = _scene(ally_col=7)
    c = engine.get_agent_conditions(bm, ally)
    c.incapacitated = True
    engine.set_agent_conditions(bm, ally, c)
    assert not _attack(bm, engine, wolf, enemy).advantage, "an Incapacitated ally doesn't count"
    print("✅ Incapacitated ally → no Advantage")


def test_enemy_next_to_target_no_advantage():
    bm, engine, wolf, other, enemy = _scene(ally_col=7)
    bm.set_agent_faction(other, 3)    # not the wolf's ally
    assert not _attack(bm, engine, wolf, enemy).advantage, "a non-ally beside the target doesn't count"
    print("✅ non-ally beside the target → no Advantage")


def test_monster_data_and_round_trip():
    with open(STATS_PATH) as f:
        data = json.load(f)
    for name in ("Wolf", "Tough Boss", "Dire Wolf", "Kobold Warrior"):
        assert data[name]["stats"].get("pack_tactics") is True, f"{name} should carry pack_tactics"
        assert dict_to_stats(data[name]["stats"]).pack_tactics is True
    for name, m in data.items():
        has_trait = "Pack Tactics" in (m.get("meta", {}).get("traits") or [])
        assert bool(m["stats"].get("pack_tactics", False)) == has_trait, \
            f"{name}: pack_tactics flag disagrees with its traits list"
    assert dict_to_stats(data["Troll"]["stats"]).pack_tactics is False
    print("✅ monster data flags every Pack Tactics stat block, and dict_to_stats reads it")


if __name__ == "__main__":
    test_ally_adjacent_to_target_grants_advantage()
    test_no_trait_no_advantage()
    test_ally_too_far_no_advantage()
    test_incapacitated_ally_no_advantage()
    test_enemy_next_to_target_no_advantage()
    test_monster_data_and_round_trip()
    print("\n✅ All Pack Tactics tests passed!")
