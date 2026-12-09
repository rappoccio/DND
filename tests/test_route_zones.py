#!/usr/bin/env python3
"""
DL3 (plans/ADDRESSING_OPEN_ITEMS.md, D3): zones and opportunity attacks follow the route taken.

A walk goes round walls, so what it passes through is the Dijkstra route moveAgent takes
(BattleMap.last_move_path), not the straight line from start to end. The map here has a sealed
box of wall cells in the middle; the mover walks from one side of it to the other:

    col:  3 4 5 6 7
    row 3   # # #
    row 4   # . #        the straight line (2,5)→(8,5) runs through the box;
    row 5 M # . # D      the route cannot enter it, and must cross column 5
    row 6   # . #        above or below.
    row 7   # # #

- a zone only inside the box (on the straight line, off the route): no damage;
- a zone across every column the route must cross: damage, and only once;
- a threatener inside the box: the straight line passes next to it, the route does not — no
  opportunity attack; a threatener beside the start still gets one.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import (setup_battle_map, setup_combat_engine,
                          create_test_agent, add_agent_to_battle)
from test_reactions import ScriptedDecider, pick_weapon, equip_oa_weapon, ready_mover

C = rpg.Cell
START, DEST = C(2, 5), C(8, 5)
BOX_WALLS = [C(c, r) for c in (4, 5, 6) for r in (3, 4, 5, 6, 7) if not (c == 5 and r in (4, 5, 6))]


def boxed_map():
    bm = setup_battle_map()
    bm.clear_walls()
    for cell in BOX_WALLS:
        bm.set_terrain_type(cell, rpg.TerrainType.Wall)
    return bm


def zone_spell():
    roll = rpg.MagicDamageRoll()
    roll.type = rpg.MagicDamage.Fire
    roll.num_dice = 1
    roll.die_size = 4
    s = rpg.Spell()
    s.name = "Test Zone"
    s.level = 0
    s.type = rpg.SpellType.Harm
    s.attack_type = rpg.SpellAttack.Automatic
    s.duration = 100
    s.effects_on_enter = True
    s.magic_damage_rolls = [roll]
    return s


def walk_through_zone(zone_cells):
    """Walk START→DEST past a zone on zone_cells; return (damage taken, route)."""
    bm = boxed_map()
    engine = setup_combat_engine()
    caster = add_agent_to_battle(engine, bm, create_test_agent("Caster", 0, 0))
    mover = add_agent_to_battle(engine, bm, create_test_agent("Mover", START.col, START.row), hp=100)
    s = engine.get_agent_stats(bm, mover)
    s.hp_max = s.hp_cur = 100
    engine.set_agent_stats(bm, mover, s)
    eff = rpg.ActiveSpellEffect()
    eff.caster_idx = caster
    eff.spell = zone_spell()
    eff.cells = zone_cells
    eff.turns_remaining = 5
    bm.add_spell_effect(eff)

    ready_mover(engine, bm, mover, walk=120)
    before = engine.get_agent_stats(bm, mover).hp_cur
    assert engine.move_agent(bm, mover, DEST, rpg.MovementType.Walk), "the walk round the box must succeed"
    route = [(c.col, c.row) for c in bm.last_move_path]
    o = bm.placed_agents[mover].origin
    assert (o.col, o.row) == (DEST.col, DEST.row)
    return before - engine.get_agent_stats(bm, mover).hp_cur, route


def test_zone_on_the_straight_line_but_off_the_route():
    dmg, route = walk_through_zone([C(5, 5)])
    assert (5, 5) not in route, f"the route cannot enter the box: {route}"
    assert dmg == 0, f"a zone off the route must not hurt the mover (took {dmg}, route {route})"
    print("✅ test_zone_on_the_straight_line_but_off_the_route passed")


def test_zone_on_the_route_hits_once():
    # Every open cell of columns 3, 5 and 7: the route crosses each of them at least once.
    cells = [C(c, r) for c in (3, 5, 7) for r in range(12) if C(c, r) not in BOX_WALLS
             and not (c == 5 and r in (4, 5, 6))]
    dmg, route = walk_through_zone(cells)
    crossed = sum(1 for c, r in route if c in (3, 5, 7))
    assert crossed >= 3, f"the route should cross several zone cells: {route}"
    assert 1 <= dmg <= 4, f"a zone on the route hits exactly once (1d4), took {dmg} over {route}"
    print("✅ test_zone_on_the_route_hits_once passed")


def oa_reactors(threat_cell):
    bm = boxed_map()
    engine = setup_combat_engine()
    m = add_agent_to_battle(engine, bm, create_test_agent("Mover", START.col, START.row))
    t = add_agent_to_battle(engine, bm, create_test_agent("Threat", threat_cell.col, threat_cell.row))
    ready_mover(engine, bm, m, walk=120)
    equip_oa_weapon(engine, bm, t)
    dec = ScriptedDecider(pick_weapon)
    engine.set_decider(dec)
    engine.resolve_move(bm, m, DEST, rpg.MovementType.Walk)
    return [s[0] for s in dec.seen], t


def test_no_opportunity_attack_from_off_the_route():
    reactors, t = oa_reactors(C(5, 5))   # sealed in the box, next to the straight line only
    assert reactors == [], f"a threatener the route never passes must not react: {reactors}"
    print("✅ test_no_opportunity_attack_from_off_the_route passed")


def test_opportunity_attack_on_the_route():
    reactors, t = oa_reactors(C(1, 5))   # beside the start: every route leaves its reach
    assert reactors == [t], f"leaving reach along the route provokes once: {reactors}"
    print("✅ test_opportunity_attack_on_the_route passed")


if __name__ == "__main__":
    test_zone_on_the_straight_line_but_off_the_route()
    test_zone_on_the_route_hits_once()
    test_no_opportunity_attack_from_off_the_route()
    test_opportunity_attack_on_the_route()
    print("\nAll route-zone tests passed.")
