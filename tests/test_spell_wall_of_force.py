#!/usr/bin/env python3
"""
Tests for SPELL_IMPLEMENTATION_PLAN.md Tier 6 — Wall of Force (Step 0 WF1, decisions S1–S3).

The wall is an invisible force_wall terrain effect: it blocks every kind of movement (walking,
flying, phasing) and line of effect (has_line_of_sight: attacks, spells, auras), but not sight
(has_clear_sight / can_see). It ends with concentration, Disintegrate destroys it, Dispel Magic
can't. A teleport crosses it but can't end inside it. Cast as a line (aimed with a second point)
or a dome ring (SpellAction.force_dome); creatures in the new wall are pushed off (no save).
"""

import sys
import os
import json

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
import helpers
from test_helpers import (setup_battle_map, setup_combat_engine, create_test_agent,
                          add_agent_to_battle)

_GUI_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")


def _load_spell(name):
    with open(os.path.join(_GUI_DIR, "spells.json")) as f:
        data = json.load(f)
    for entry in data:
        if entry.get("name") == name:
            return helpers._dict_to_spell(entry)
    raise AssertionError(f"{name} not found in spells.json")


def _place(engine, bm, name, col, row, faction=1):
    idx = add_agent_to_battle(engine, bm, create_test_agent(name, col, row))
    bm.set_agent_faction(idx, faction)
    s = engine.get_agent_stats(bm, idx)
    s.speed_walk = 60
    s.speed_fly = 60
    engine.set_agent_stats(bm, idx, s)
    return idx


def _caster(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 5   # CHA
    s.cha = 30
    s.prof_bonus = 6
    engine.set_agent_stats(bm, idx, s)


def _reach(bm, idx, speed=60, mt=rpg.MovementType.Walk):
    origin = bm.placed_agents[idx].origin
    return {(c.col, c.row) for c in bm.reachable_cells(origin, 1, speed, mt, idx)}


def _column(bm, col=5):
    return [rpg.Cell(col, r) for r in range(bm.grid_rows)]


def _pos(bm, idx):
    o = bm.placed_agents[idx].origin
    return (o.col, o.row)


def _cast_wall(engine, bm, caster, a, b=None, dome=False):
    engine.set_agent_spells(bm, caster, [_load_spell("Wall of Force")])
    action = rpg.SpellAction()
    action.caster_idx = caster
    action.spell_idx = 0
    action.slot_level = 5
    action.aoe_col, action.aoe_row = a
    if b is not None:
        action.aoe_col2, action.aoe_row2 = b
    action.force_dome = dome
    return engine.execute_spell(bm, action)


def _force_walls(bm):
    return [t for t in bm.active_terrain_effects if t.force_wall]


def test_wall_of_force_json_flags_round_trip():
    sp = _load_spell("Wall of Force")
    assert sp.creates_force_wall, "Wall of Force should load creates_force_wall=True"
    assert sp.requires_concentration and sp.duration == 100 and sp.radius == 10
    again = helpers._dict_to_spell(helpers._spell_to_dict(sp))
    assert again.creates_force_wall, "creates_force_wall survives the serializer round-trip"
    dis = _load_spell("Disintegrate")
    assert dis.destroys_force_wall and helpers._dict_to_spell(helpers._spell_to_dict(dis)).destroys_force_wall
    print("✅ test_wall_of_force_json_flags_round_trip passed")


def test_force_wall_blocks_movement_and_effect_not_sight():
    bm, engine = setup_battle_map(), setup_combat_engine()
    wall = _column(bm, 5)
    assert bm.has_line_of_sight(rpg.Cell(3, 5), 1, rpg.Cell(7, 5), 1)
    eid = bm.place_force_wall("Wall of Force", wall, 100, -1)
    assert eid >= 0 and bm.is_force_wall(rpg.Cell(5, 5)) and bm.force_wall_at(rpg.Cell(5, 5)) == eid
    # Terrain is unchanged: the wall is not Wall terrain.
    assert bm.get_terrain_type(rpg.Cell(5, 5)) == rpg.TerrainType.Standard

    walker = _place(engine, bm, "Fighter", 3, 5)
    viewer = _place(engine, bm, "Orc", 7, 5, faction=2)
    reach = _reach(bm, walker)
    assert (5, 5) not in reach and (7, 4) not in reach, "walking can't cross a full-height force wall"
    freach = _reach(bm, walker, mt=rpg.MovementType.Fly)
    assert (7, 4) not in freach, "flying can't cross it either"
    breach = _reach(bm, walker, mt=rpg.MovementType.Burrow)
    assert (7, 4) not in breach, "nor burrowing"
    bm.set_agent_phasing(walker, True)
    assert (7, 4) not in _reach(bm, walker), "a phasing creature (Incorporeal Movement) is stopped too"
    bm.set_agent_phasing(walker, False)

    assert not bm.has_line_of_sight(rpg.Cell(3, 5), 1, rpg.Cell(7, 5), 1), "it blocks line of effect"
    assert bm.has_clear_sight(rpg.Cell(3, 5), 1, rpg.Cell(7, 5), 1), "it does not block sight"
    assert engine.can_see(bm, walker, viewer), "creatures see each other through the invisible wall"

    bm.remove_terrain_effect(eid)
    assert not bm.is_force_wall(rpg.Cell(5, 5))
    assert bm.has_line_of_sight(rpg.Cell(3, 5), 1, rpg.Cell(7, 5), 1)
    assert (7, 4) in _reach(bm, walker), "removed: the path is open again"
    print("✅ test_force_wall_blocks_movement_and_effect_not_sight passed")


def test_force_wall_blocks_spells_through_it():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 3, 5)
    target = _place(engine, bm, "Orc", 7, 5, faction=2)
    _caster(engine, bm, caster)
    bm.place_force_wall("Wall of Force", _column(bm, 5), 100, -1)
    engine.set_agent_spells(bm, caster, [_load_spell("Disintegrate")])
    action = rpg.SpellAction()
    action.caster_idx, action.spell_idx, action.slot_level = caster, 0, 6
    action.target_indices = [target]
    hp0 = engine.get_agent_stats(bm, target).hp_cur
    res = engine.execute_spell(bm, action)
    assert not res.valid, "a spell can't target a creature behind a Wall of Force"
    assert engine.get_agent_stats(bm, target).hp_cur == hp0
    print("✅ test_force_wall_blocks_spells_through_it passed")


def test_cast_line_pushes_creature_away_from_caster():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 2, 5)
    _caster(engine, bm, caster)
    stuck = _place(engine, bm, "Orc", 5, 5, faction=2)
    res = _cast_wall(engine, bm, caster, (5, 0), (5, bm.grid_rows - 1))
    assert res.valid
    walls = _force_walls(bm)
    assert len(walls) == 1 and walls[0].requires_concentration
    assert bm.is_force_wall(rpg.Cell(5, 5)) and bm.is_force_wall(rpg.Cell(5, 0))
    col, _ = _pos(bm, stuck)
    assert col > 5, f"the creature in the wall is pushed to the side away from the caster, got {_pos(bm, stuck)}"
    assert not bm.is_force_wall(rpg.Cell(*_pos(bm, stuck)))
    assert engine.get_agent_conditions(bm, caster).concentrating
    print("✅ test_cast_line_pushes_creature_away_from_caster passed")


def test_cast_dome_seals_enemy_in_and_pushes_ally_out():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 1, 5)
    center = (6, 5)
    enemy = _place(engine, bm, "Ogre", *center)
    enemy_on_ring = _place(engine, bm, "Orc", 8, 5)
    ally_on_ring = _place(engine, bm, "Cleric", 4, 5)
    # Factions after every placement (adding an agent re-applies the configs).
    for idx, f in ((caster, 1), (enemy, 2), (enemy_on_ring, 2), (ally_on_ring, 1)):
        bm.set_agent_faction(idx, f)
    _caster(engine, bm, caster)
    res = _cast_wall(engine, bm, caster, center, dome=True)
    assert res.valid and _force_walls(bm)
    assert bm.is_force_wall(rpg.Cell(8, 5)) and bm.is_force_wall(rpg.Cell(4, 5)), "10-ft dome ring"
    assert _pos(bm, enemy) == center, "the domed enemy at the centre stays put"
    assert not bm.is_force_wall(rpg.Cell(*center))
    ex, ey = _pos(bm, enemy_on_ring)
    assert (ex - 6) ** 2 + (ey - 5) ** 2 <= 1, f"an enemy on the ring is pushed inward, got {(ex, ey)}"
    ax, ay = _pos(bm, ally_on_ring)
    assert ax < 4, f"an ally on the ring is pushed outward, got {(ax, ay)}"
    # The inside is sealed: no walking out, and no line of effect out, but sight is clear.
    reach = _reach(bm, enemy)
    assert all((c - 6) ** 2 + (r - 5) ** 2 <= 1 for (c, r) in reach), f"the dome seals the enemy in: {reach}"
    assert not bm.has_line_of_sight(rpg.Cell(*center), 1, rpg.Cell(1, 5), 1)
    assert bm.has_clear_sight(rpg.Cell(*center), 1, rpg.Cell(1, 5), 1)
    print("✅ test_cast_dome_seals_enemy_in_and_pushes_ally_out passed")


def test_wall_ends_with_concentration():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 2, 5)
    _caster(engine, bm, caster)
    _cast_wall(engine, bm, caster, (5, 0), (5, bm.grid_rows - 1))
    assert _force_walls(bm)
    engine.drop_concentration(bm, caster)
    assert not _force_walls(bm) and not bm.is_force_wall(rpg.Cell(5, 5)), "dropping concentration ends it"
    print("✅ test_wall_ends_with_concentration passed")


def test_disintegrate_destroys_wall_dispel_does_not():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 3, 5)
    _caster(engine, bm, caster)
    eid = bm.place_force_wall("Wall of Force", _column(bm, 5), 100, 0, 0, 5, True)
    assert eid >= 0

    def aim(spell_name, slot):
        engine.set_agent_spells(bm, caster, [_load_spell(spell_name)])
        a = rpg.SpellAction()
        a.caster_idx, a.spell_idx, a.slot_level = caster, 0, slot
        a.aoe_col, a.aoe_row = 5, 5
        return engine.execute_spell(bm, a)

    aim("Dispel Magic", 9)
    assert bm.is_force_wall(rpg.Cell(5, 5)), "Dispel Magic can't end a Wall of Force"
    assert not engine.dispel_candidates_at_cell(bm, caster, 5, 5), "the wall is no dispel candidate"
    res = aim("Disintegrate", 6)
    assert res.valid
    assert not bm.is_force_wall(rpg.Cell(5, 5)) and not _force_walls(bm), "Disintegrate destroys the wall"
    print("✅ test_disintegrate_destroys_wall_dispel_does_not passed")


def test_teleport_crosses_wall_but_not_into_it():
    bm, engine = setup_battle_map(), setup_combat_engine()
    mover = _place(engine, bm, "Wizard", 3, 5)
    bm.place_force_wall("Wall of Force", _column(bm, 5), 100, -1)
    assert not engine.is_valid_teleport_destination(bm, 5, 5), "a teleport can't end inside the wall"
    assert engine.teleport_agent(bm, mover, 7, 5), "a teleport crosses the wall"
    assert _pos(bm, mover) == (7, 5)
    print("✅ test_teleport_crosses_wall_but_not_into_it passed")


def test_force_wall_survives_save_round_trip():
    bm = setup_battle_map()
    bm.place_force_wall("Wall of Force", _column(bm, 5), 100, -1)
    text = bm.snapshot_json()
    bm2 = setup_battle_map()
    assert bm2.restore_json(text), "snapshot restores onto a fresh board"
    assert [t for t in bm2.active_terrain_effects if t.force_wall], "the force_wall flag is saved"
    assert bm2.is_force_wall(rpg.Cell(5, 5)), "the restored wall blocks again"
    assert bm2.has_clear_sight(rpg.Cell(3, 5), 1, rpg.Cell(7, 5), 1)
    print("✅ test_force_wall_survives_save_round_trip passed")


if __name__ == "__main__":
    test_wall_of_force_json_flags_round_trip()
    test_force_wall_blocks_movement_and_effect_not_sight()
    test_force_wall_blocks_spells_through_it()
    test_cast_line_pushes_creature_away_from_caster()
    test_cast_dome_seals_enemy_in_and_pushes_ally_out()
    test_wall_ends_with_concentration()
    test_disintegrate_destroys_wall_dispel_does_not()
    test_teleport_crosses_wall_but_not_into_it()
    test_force_wall_survives_save_round_trip()
    print("\nAll Wall of Force tests passed.")
