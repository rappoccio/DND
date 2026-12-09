#!/usr/bin/env python3
"""
Terrain group — ADDRESSING_OPEN_ITEMS.md SP4 (D6).

Four spells that reshape the map through one terrain-effect path,
BattleMap.place_terrain_shape: each effect paints its cells (set_terrain, parallel to
cell_indices) and/or blocks sight over them (blocks_sight), and puts back what it painted
when it ends.

* Passwall: the wall cells in a 5 ft x 20 ft strip from the clicked wall cell toward the
  second click open for an hour (600 rounds, not concentration). Detected walls open too.
* Fabricate: Water / Chasm cells in the clicked area become floor, permanently.
* Major Image: an illusory wall over its cube. It blocks sight, not movement. Concentration.
* Move Earth: two clicks. The wall cells in the source area open and rise again at the
  destination, the same pattern, skipping occupied cells. Concentration.

Spells come straight from gui/spells.json via the real helpers._dict_to_spell.
"""

import sys
import os
import json

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
import run_state
from test_cantrip_scaling import _load_spell, _place, _caster
from test_helpers import setup_battle_map, setup_combat_engine

WALL = rpg.TerrainType.Wall
FLOOR = rpg.TerrainType.Standard


def _cast(engine, bm, caster, name, aim, aim2=(-1, -1), slot=9):
    c = engine.get_agent_conditions(bm, caster)      # a fresh action for each cast
    c.action_used = False
    engine.set_agent_conditions(bm, caster, c)
    engine.set_agent_spells(bm, caster, [_load_spell(name)])
    a = rpg.SpellAction()
    a.caster_idx = caster
    a.spell_idx = 0
    a.slot_level = slot
    a.aoe_col, a.aoe_row = aim
    a.aoe_col2, a.aoe_row2 = aim2
    return engine.execute_spell(bm, a)


def _setup():
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Wizard", 1, 5, 1)
    _caster(engine, bm, me, {rpg.CharacterClass.Wizard: 17})
    return bm, engine, me


def _paint(bm, cols, rows, t):
    for c in cols:
        for r in rows:
            bm.set_terrain_type(rpg.Cell(c, r), t)


def _reach(bm, idx, speed=120):
    origin = bm.placed_agents[idx].origin
    return {(c.col, c.row) for c in bm.reachable_cells(origin, 1, speed, rpg.MovementType.Walk, idx)}


def _effects(bm, name):
    return [e for e in bm.active_terrain_effects if e.name == name]


def _t(bm, col, row):
    return bm.get_terrain_type(rpg.Cell(col, row))


# ── Passwall ─────────────────────────────────────────────────────────────────

def test_passwall_opens_a_20ft_passage_for_an_hour():
    bm, engine, me = _setup()
    rows = range(bm.grid_rows)
    _paint(bm, range(3, 8), rows, WALL)               # a 25 ft-thick wall, cols 3-7
    walker = _place(engine, bm, "Fighter", 2, 5, 1)
    assert (8, 5) not in _reach(bm, walker)

    r = _cast(engine, bm, me, "Passwall", (3, 5), (8, 5), slot=5)
    assert r.valid
    [e] = _effects(bm, "Passwall")
    assert not e.requires_concentration and e.turns_remaining == 600
    assert [_t(bm, c, 5) for c in range(3, 7)] == [FLOOR] * 4, "20 ft deep: cols 3-6 open"
    assert _t(bm, 7, 5) == WALL, "the fifth cell is beyond 20 ft"
    assert _t(bm, 3, 4) == WALL and _t(bm, 3, 6) == WALL, "5 ft wide"

    _paint(bm, [7], rows, FLOOR)                       # thin the wall to 20 ft: the passage goes through
    assert (8, 5) in _reach(bm, walker), "a walker passes through the passage"

    bm.remove_terrain_effect(e.id)
    assert [_t(bm, c, 5) for c in range(3, 7)] == [WALL] * 4, "the wall comes back when it ends"
    print("✅ test_passwall_opens_a_20ft_passage_for_an_hour passed")


def test_passwall_opens_detected_walls():
    """A wall the image detection found (not painted terrain) opens as well."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Wizard", 1, 5, 1)
    _caster(engine, bm, me, {rpg.CharacterClass.Wizard: 17})
    p = bm.params
    p.dark_cell_threshold = 256.0                        # every cell reads as a dark wall
    bm.params = p
    bm.detect_walls()
    assert bm.is_wall_cell(rpg.Cell(5, 5))
    r = _cast(engine, bm, me, "Passwall", (2, 5), (8, 5), slot=5)
    assert r.valid and _effects(bm, "Passwall")
    for c in range(2, 6):
        assert not bm.is_wall_cell(rpg.Cell(c, 5)), f"({c},5) opened"
        assert not bm.is_blocked(rpg.Cell(c, 5), 1, rpg.MovementType.Walk), f"({c},5) walkable"
    assert bm.is_wall_cell(rpg.Cell(6, 5)) and bm.is_wall_cell(rpg.Cell(2, 4))
    [e] = _effects(bm, "Passwall")
    bm.remove_terrain_effect(e.id)
    assert bm.is_wall_cell(rpg.Cell(3, 5)), "the detected wall is back"
    print("✅ test_passwall_opens_detected_walls passed")


def test_passwall_outlives_a_concentration_swap():
    """Casting a concentration spell drops only concentration terrain, not the passage."""
    bm, engine, me = _setup()
    _paint(bm, [3], range(bm.grid_rows), WALL)
    _cast(engine, bm, me, "Passwall", (3, 5), (6, 5), slot=5)
    assert _cast(engine, bm, me, "Major Image", (1, 9)).valid     # this side of the wall
    assert _cast(engine, bm, me, "Major Image", (1, 1)).valid     # swap concentration: the first image goes
    assert len(_effects(bm, "Passwall")) == 1 and _t(bm, 3, 5) == FLOOR
    assert len(_effects(bm, "Major Image")) == 1
    print("✅ test_passwall_outlives_a_concentration_swap passed")


# ── Fabricate ────────────────────────────────────────────────────────────────

def test_fabricate_bridges_water_and_chasm_permanently():
    bm, engine, me = _setup()
    _paint(bm, [5], range(bm.grid_rows), rpg.TerrainType.Chasm)
    _paint(bm, [6], range(bm.grid_rows), rpg.TerrainType.Water)
    _paint(bm, [4], [6], WALL)                           # a wall in the area stays a wall
    walker = _place(engine, bm, "Fighter", 3, 5, 1)
    assert (7, 5) not in _reach(bm, walker)

    r = _cast(engine, bm, me, "Fabricate", (5, 5), slot=4)
    assert r.valid
    [e] = _effects(bm, "Fabricate")
    assert e.turns_remaining == -1 and not e.requires_concentration
    for c in (5, 6):
        for row in (4, 5, 6):
            assert _t(bm, c, row) == FLOOR, f"({c},{row}) bridged"
    assert _t(bm, 5, 3) == rpg.TerrainType.Chasm, "only the clicked area"
    assert _t(bm, 4, 6) == WALL, "Fabricate covers water and chasm only"
    assert (7, 5) in _reach(bm, walker), "the bridge carries a walker across"

    for _ in range(5):                                    # permanent: turns never run it out
        bm.tick_terrain_effects(me)
    assert _effects(bm, "Fabricate")
    print("✅ test_fabricate_bridges_water_and_chasm_permanently passed")


# ── Major Image ──────────────────────────────────────────────────────────────

def test_major_image_blocks_sight_not_movement():
    bm, engine, me = _setup()
    a = rpg.Cell(2, 5)
    b = rpg.Cell(8, 5)
    assert bm.has_line_of_sight(a, 1, b, 1)
    r = _cast(engine, bm, me, "Major Image", (5, 5), slot=3)
    assert r.valid
    [e] = _effects(bm, "Major Image")
    assert e.blocks_sight and e.requires_concentration and list(e.set_terrain) == []
    assert not bm.has_line_of_sight(a, 1, b, 1), "the illusory wall blocks sight"
    assert _t(bm, 5, 5) == FLOOR, "no terrain change"
    assert not bm.is_blocked(rpg.Cell(5, 5), 1, rpg.MovementType.Walk), "creatures pass through it"

    engine.drop_concentration(bm, me)
    assert not _effects(bm, "Major Image")
    assert bm.has_line_of_sight(a, 1, b, 1), "gone when concentration ends"
    print("✅ test_major_image_blocks_sight_not_movement passed")


# ── Move Earth ───────────────────────────────────────────────────────────────

def test_move_earth_moves_walls():
    bm, engine, me = _setup()
    _paint(bm, [3], range(2, 9), WALL)                   # a wall segment, col 3 rows 2-8
    blocker = _place(engine, bm, "Orc", 9, 4, 2)         # stands where one wall cell would land
    r = _cast(engine, bm, me, "Move Earth", (3, 5), (9, 6), slot=6)
    assert r.valid
    [e] = _effects(bm, "Move Earth")
    assert e.requires_concentration
    for row in range(2, 9):
        assert _t(bm, 3, row) == FLOOR, f"source (3,{row}) opened"
    for row in range(3, 10):                              # rows 2-8 shifted down one
        want = FLOOR if row == 4 else WALL                # (9,4) is occupied by the Orc
        assert _t(bm, 9, row) == want, f"destination (9,{row})"
    assert _t(bm, 9, 2) == FLOOR and _t(bm, 9, 10) == FLOOR
    assert bm.placed_agents[blocker].origin.col == 9

    engine.drop_concentration(bm, me)
    for row in range(2, 9):
        assert _t(bm, 3, row) == WALL
    assert all(_t(bm, 9, row) == FLOOR for row in range(bm.grid_rows))
    print("✅ test_move_earth_moves_walls passed")


# ── Saves ────────────────────────────────────────────────────────────────────

def test_shapes_survive_a_snapshot():
    bm, engine, me = _setup()
    _paint(bm, [3], range(bm.grid_rows), WALL)
    _cast(engine, bm, me, "Passwall", (3, 5), (6, 5), slot=5)
    _cast(engine, bm, me, "Major Image", (8, 5), slot=3)
    text = bm.snapshot_json()

    bm2, _engine2, _me2 = _setup()                       # the same creatures: a snapshot's basis
    assert bm2.restore_json(text)
    assert _t(bm2, 3, 5) == FLOOR and _t(bm2, 3, 4) == WALL
    assert not bm2.has_line_of_sight(rpg.Cell(6, 5), 1, rpg.Cell(10, 5), 1), "the image still blocks"
    [e] = [x for x in bm2.active_terrain_effects if x.name == "Passwall"]
    bm2.remove_terrain_effect(e.id)
    assert _t(bm2, 3, 5) == WALL
    print("✅ test_shapes_survive_a_snapshot passed")


def test_keep_current_design_repaints_shapes():
    """A fight snapshot laid on today's design re-paints each shaped cell (run_state)."""
    wall = int(rpg.TerrainType.Wall)
    live = {"terrain_type": [0] * 6, "terrain_mult": [1.0] * 6, "base_light": [0] * 6,
            "light_effects": []}
    live["terrain_type"][2] = wall
    board = {"terrain_effects": [{"cell_indices": [2, 4], "set_terrain": [0, wall]}]}
    out = run_state.keep_current_design(board, live, wall)
    assert out["terrain_type"][2] == 0 and out["terrain_type"][4] == wall
    assert out["terrain_effects"][0]["saved_terrain"] == [wall, 0]
    print("✅ test_keep_current_design_repaints_shapes passed")


if __name__ == "__main__":
    test_passwall_opens_a_20ft_passage_for_an_hour()
    test_passwall_opens_detected_walls()
    test_passwall_outlives_a_concentration_swap()
    test_fabricate_bridges_water_and_chasm_permanently()
    test_major_image_blocks_sight_not_movement()
    test_move_earth_moves_walls()
    test_shapes_survive_a_snapshot()
    test_keep_current_design_repaints_shapes()
    print("\n✅ All SP4 terrain-group tests passed")
