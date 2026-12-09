#!/usr/bin/env python3
"""
DL2 (plans/ADDRESSING_OPEN_ITEMS.md): the jump preview matches the engine.

BattleMap.can_jump_to runs jump_agent's own line trace, so the GUI's jump overlay offers a
cell exactly when jump_agent would land there (distance and budget aside). A wall cell or an
edge wall between the jumper and an open landing cell refuses both; an open line allows both.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import (setup_battle_map, setup_combat_engine,
                          create_test_agent, add_agent_to_battle)

C = rpg.Cell


def jumper():
    bm = setup_battle_map()
    bm.clear_walls()
    engine = setup_combat_engine()
    j = add_agent_to_battle(engine, bm, create_test_agent("Jumper", 4, 5))
    s = engine.get_agent_stats(bm, j)
    s.speed_walk = 60
    s.str = 20
    engine.set_agent_stats(bm, j, s)
    engine.begin_turn(bm, j)
    bm.placed_agents[j].init_movement(60, 0, 0, 0)
    return bm, j


def check(label, block, expect):
    bm, j = jumper()
    block(bm)
    target = C(7, 5)
    assert not bm.is_blocked(target, 1, rpg.MovementType.Jump), f"{label}: landing cell must be open"
    can = bm.can_jump_to(j, target)
    assert can == expect, f"{label}: can_jump_to {can}, expected {expect}"
    ok = bm.jump_agent(j, target, True)
    assert ok == expect, f"{label}: jump_agent {ok}, expected {expect}"
    o = bm.placed_agents[j].origin
    assert ((o.col, o.row) == (7, 5)) == expect, f"{label}: jumper at {(o.col, o.row)}"


def test_wall_cell_between():
    check("wall cell", lambda bm: bm.set_terrain_type(C(5, 5), rpg.TerrainType.Wall), False)
    print("✅ test_wall_cell_between passed")


def test_edge_wall_between():
    check("edge wall", lambda bm: bm.set_edge_wall(C(5, 5), rpg.EdgeSide.East), False)
    print("✅ test_edge_wall_between passed")


def test_open_line():
    check("open", lambda bm: None, True)
    print("✅ test_open_line passed")


def test_chasm_cleared():
    check("chasm", lambda bm: bm.set_terrain_type(C(5, 5), rpg.TerrainType.Chasm), True)
    print("✅ test_chasm_cleared passed")


def test_own_cell_and_off_map():
    bm, j = jumper()
    assert not bm.can_jump_to(j, C(4, 5)), "own cell"
    assert not bm.can_jump_to(j, C(-1, 5)), "off the map"
    assert not bm.can_jump_to(99, C(5, 5)), "bad index"
    print("✅ test_own_cell_and_off_map passed")


if __name__ == "__main__":
    test_wall_cell_between()
    test_edge_wall_between()
    test_open_line()
    test_chasm_cleared()
    test_own_cell_and_off_map()
    print("All jump-preview tests passed.")
