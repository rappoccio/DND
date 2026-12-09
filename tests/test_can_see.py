#!/usr/bin/env python3
"""
DL4 (plans/ADDRESSING_OPEN_ITEMS.md): one sight rule, CombatEngine.can_see.

"A creature you can see" = line of sight (wall cells, edge walls) + can_perceive_target, and the
viewer not Blinded unless its Blindsight reaches. Beguiling Magic, Interception and the d20
reactions (d20ReactorBase: Warding Flare here) all use it.
DL5: so does item use at range (use_item).
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import (setup_battle_map, setup_combat_engine,
                          create_test_agent, add_agent_to_battle)

C = rpg.Cell


def board():
    bm = setup_battle_map()
    bm.clear_walls()
    return bm, setup_combat_engine()


def blind(engine, bm, idx):
    c = engine.get_agent_conditions(bm, idx)
    c.blinded = True
    engine.set_agent_conditions(bm, idx, c)


# ── can_see itself ───────────────────────────────────────────────────────────

def test_can_see_rule():
    bm, engine = board()
    a = add_agent_to_battle(engine, bm, create_test_agent("A", 4, 5))
    b = add_agent_to_battle(engine, bm, create_test_agent("B", 7, 5))
    assert engine.can_see(bm, a, b), "open line"
    assert engine.can_see(bm, a, a), "self"
    assert not engine.can_see(bm, a, 99), "bad index"

    bm.set_terrain_type(C(5, 5), rpg.TerrainType.Wall)
    assert not engine.can_see(bm, a, b), "wall cell between"
    bm.set_terrain_type(C(5, 5), rpg.TerrainType.Standard)
    assert engine.can_see(bm, a, b), "wall cleared"

    bm.set_edge_wall(C(5, 5), rpg.EdgeSide.East)
    assert not engine.can_see(bm, a, b), "edge wall between"
    print("✅ test_can_see_rule passed")


def test_can_see_blinded_and_blindsight():
    bm, engine = board()
    a = add_agent_to_battle(engine, bm, create_test_agent("A", 4, 5))
    near = add_agent_to_battle(engine, bm, create_test_agent("Near", 5, 5))
    far = add_agent_to_battle(engine, bm, create_test_agent("Far", 8, 5))
    blind(engine, bm, a)
    assert not engine.can_see(bm, a, near), "Blinded sees nothing"
    s = engine.get_agent_stats(bm, a); s.blindsight_range = 10; engine.set_agent_stats(bm, a, s)
    assert engine.can_see(bm, a, near), "Blindsight 10 ft reaches the adjacent creature"
    assert not engine.can_see(bm, a, far), "but not 20 ft away"
    print("✅ test_can_see_blinded_and_blindsight passed")


# ── Beguiling Magic ──────────────────────────────────────────────────────────

def _glamour(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    s.set_class_level(rpg.CharacterClass.Bard, 3)
    s.cha = 20; s.prof_bonus = 3; s.is_npc = False
    s.bard_subclass = rpg.BardCollege.Glamour
    s.initialize_class_resources(rpg.CharacterClass.Bard, 3)
    s.restore_spell_slots()
    engine.set_agent_stats(bm, idx, s)


def _beguiling_left(engine, bm, idx):
    return engine.get_agent_stats(bm, idx).resources["Beguiling Magic"].current


def test_beguiling_magic_needs_sight():
    for label, setup, expect in (
        ("wall", lambda bm, engine, b: bm.set_terrain_type(C(6, 5), rpg.TerrainType.Wall), False),
        ("blinded", lambda bm, engine, b: blind(engine, bm, b), False),
        ("open", lambda bm, engine, b: None, True),
    ):
        bm, engine = board()
        b = add_agent_to_battle(engine, bm, create_test_agent("Bard", 5, 5))
        e = add_agent_to_battle(engine, bm, create_test_agent("Enemy", 8, 5))   # 15 ft, in range
        _glamour(engine, bm, b)
        setup(bm, engine, b)
        ok = engine.bard_beguiling_magic(bm, b, e, False)
        assert ok is expect, f"{label}: bard_beguiling_magic {ok}, expected {expect}"
        assert _beguiling_left(engine, bm, b) == (0 if expect else 1), f"{label}: use spent only when allowed"
    print("✅ test_beguiling_magic_needs_sight passed")


# ── Interception ─────────────────────────────────────────────────────────────

def test_interception_needs_sight_of_attacker():
    for label, setup, expect in (
        ("wall", lambda bm, engine, i: bm.set_terrain_type(C(4, 5), rpg.TerrainType.Wall), False),
        ("blinded", lambda bm, engine, i: blind(engine, bm, i), False),
        ("open", lambda bm, engine, i: None, True),
    ):
        bm, engine = board()
        atk = add_agent_to_battle(engine, bm, create_test_agent("Attacker", 2, 5))
        ally = add_agent_to_battle(engine, bm, create_test_agent("Ally", 6, 5))
        itc = add_agent_to_battle(engine, bm, create_test_agent("Interceptor", 7, 5))
        s = engine.get_agent_stats(bm, itc); s.add_feat("Interception"); engine.set_agent_stats(bm, itc, s)
        w = rpg.Weapon(); w.name = "Mace"; w.type = rpg.WeaponType.Melee; w.reach_ft = 5
        pr = rpg.PhysicalDamageRoll(); pr.type = rpg.PhysicalDamage.Bludgeoning
        pr.num_dice = 1; pr.die_size = 6
        w.physical_damage_types = [pr]
        engine.set_agent_weapons(bm, itc, [w, rpg.Weapon(), rpg.Weapon()])
        setup(bm, engine, itc)
        ok = engine.can_intercept(bm, rpg.Attack(atk, ally, 0), itc, 5)
        assert ok is expect, f"{label}: can_intercept {ok}, expected {expect}"
    print("✅ test_interception_needs_sight_of_attacker passed")


# ── d20ReactorBase (Warding Flare) ───────────────────────────────────────────

def test_warding_flare_needs_sight_of_roller():
    for label, setup, expect in (
        ("wall", lambda bm, engine, r: bm.set_terrain_type(C(5, 6), rpg.TerrainType.Wall), False),
        ("blinded", lambda bm, engine, r: blind(engine, bm, r), False),
        ("open", lambda bm, engine, r: None, True),
    ):
        bm, engine = board()
        atk = add_agent_to_battle(engine, bm, create_test_agent("Atk", 5, 5))
        tgt = add_agent_to_battle(engine, bm, create_test_agent("Def", 6, 5))
        rea = add_agent_to_battle(engine, bm, create_test_agent("Cleric", 5, 7))
        s = engine.get_agent_stats(bm, rea)
        s.set_class_level(rpg.CharacterClass.Cleric, 5)
        s.wis = 16; s.prof_bonus = 3
        s.cleric_subclass = rpg.ClericSubclass.LightDomain
        s.initialize_class_resources(rpg.CharacterClass.Cleric, 5)
        engine.set_agent_stats(bm, rea, s)
        # Warding Flare is team-gated: the target shares the cleric's team, the attacker doesn't.
        bm.set_agent_faction(atk, 2); bm.set_agent_faction(tgt, 1); bm.set_agent_faction(rea, 1)
        setup(bm, engine, rea)
        ok = engine.can_warding_flare(bm, rea, atk, tgt)
        assert ok is expect, f"{label}: can_warding_flare {ok}, expected {expect}"
    print("✅ test_warding_flare_needs_sight_of_roller passed")


# ── DL5: item use at range ──────────────────────────────────────────────────

def _potion(reach=30):
    import json
    from helpers import _dict_to_item
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui", "items.json")
    with open(path) as f:
        rec = next(r for r in json.load(f) if r["name"] == "Potion of Healing")
    it = _dict_to_item(rec)
    it.range = reach   # a long reach, so only sight can refuse
    return it


def _try_potion(engine, bm, user, target):
    engine.set_agent_items(bm, user, [_potion()])
    engine.begin_turn(bm, user)
    return engine.use_item(bm, user, 0, target).valid


def test_item_use_needs_sight():
    bm, engine = board()
    u = add_agent_to_battle(engine, bm, create_test_agent("User", 4, 5))
    a = add_agent_to_battle(engine, bm, create_test_agent("Ally", 7, 5))
    assert _try_potion(engine, bm, u, a), "ally in the open: valid"

    bm.set_terrain_type(C(5, 5), rpg.TerrainType.Wall)
    assert not _try_potion(engine, bm, u, a), "ally behind a wall cell: invalid"
    assert engine.get_agent_items(bm, u)[0].quantity == 1, "a refused use spends no charge"
    assert engine.get_agent_stats(bm, u).bonus_actions_remaining == 1, "…nor the Bonus Action"
    bm.set_terrain_type(C(5, 5), rpg.TerrainType.Standard)

    bm.set_edge_wall(C(5, 5), rpg.EdgeSide.East)
    assert not _try_potion(engine, bm, u, a), "ally behind an edge wall: invalid"
    bm.clear_edge_walls()

    c = engine.get_agent_conditions(bm, a); c.invisible = True; engine.set_agent_conditions(bm, a, c)
    assert not _try_potion(engine, bm, u, a), "Invisible ally: invalid"
    c.invisible = False; engine.set_agent_conditions(bm, a, c)

    blind(engine, bm, u)
    assert not _try_potion(engine, bm, u, a), "Blinded user: invalid"
    assert _try_potion(engine, bm, u, u), "self-use needs no sight"
    print("✅ test_item_use_needs_sight passed")


if __name__ == "__main__":
    test_can_see_rule()
    test_can_see_blinded_and_blindsight()
    test_beguiling_magic_needs_sight()
    test_interception_needs_sight_of_attacker()
    test_warding_flare_needs_sight_of_roller()
    test_item_use_needs_sight()
    print("All can-see tests passed.")
