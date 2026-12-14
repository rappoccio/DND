#!/usr/bin/env python3
"""
GF7 (plans/ADDRESSING_OPEN_ITEMS.md D9): Charger, 2024 PHB.

  · Improved Dash — the Dash action adds 10 ft more to the walk Speed (and to the fly Speed when
    the creature has one), in BattleMap::applyDash.
  · Charge Attack — the agent's last walk this turn counts as a charge on a target when it is at
    least 10 ft, straight (the route is the straight line between its ends) and every step brought
    the mover closer. A melee hit in the Attack action right after it offers, once per turn, +1d8
    damage or a push of up to 10 ft (no more than one size larger). Any attack or other move in
    between clears it.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle
from test_feats import _place, _arm, _mk_weapon, _target

C = rpg.Cell
WALK = rpg.MovementType.Walk


def _setup(feat=True, tgt_size=1, tgt_at=(6, 5)):
    """A Charger with a Longsword (+50 to hit) at (2,5); a 400-HP target at tgt_at."""
    bm = setup_battle_map(); engine = setup_combat_engine()
    a = _place(engine, bm, "Charger", 2, 5)
    cfg = create_test_agent("Target", *tgt_at); cfg.size = tgt_size
    t = add_agent_to_battle(engine, bm, cfg)
    _arm(engine, bm, a, [_mk_weapon("Longsword")], feats=["Charger"] if feat else [])
    _target(engine, bm, t)
    s = engine.get_agent_stats(bm, a); s.speed_walk = 30; engine.set_agent_stats(bm, a, s)
    return bm, engine, a, t


def _start_turn(bm, engine, a, at=(2, 5), budget=60):
    assert bm.set_agent_position(a, C(*at))
    engine.begin_turn(bm, a)
    bm.placed_agents[a].init_movement(budget)


def _walk(bm, engine, a, to):
    assert engine.move_agent(bm, a, C(*to), WALK), f"walk to {to} failed"


def _swing(engine, bm, a, t):
    act = rpg.Attack(a, t, 0)
    act.attack_slot = "action"
    return engine.execute_action(bm, act)


def _charge_hit(bm, engine, a, t, start=(2, 5), dest=(5, 5), noncrit=True, tries=60):
    """Charge start → dest, then swing; repeat the whole turn until a (non-crit) hit lands."""
    for _ in range(tries):
        _start_turn(bm, engine, a, start)
        _walk(bm, engine, a, dest)
        assert engine.is_charge_on(bm, a, t), "a straight 15-ft approach is a charge"
        r = _swing(engine, bm, a, t)
        if r.hit and not (noncrit and r.critical):
            return r
    raise AssertionError("no qualifying hit landed")


def _origin(bm, idx):
    o = bm.placed_agents[idx].origin
    return (o.col, o.row)


# ─────────────────────────────────────────────────────────────────────────────
#  Improved Dash
# ─────────────────────────────────────────────────────────────────────────────

def test_dash_adds_ten():
    for feat, walk in ((True, 70), (False, 60)):
        bm, engine, a, _t = _setup(feat=feat)
        bm.placed_agents[a].init_movement(30)
        bm.apply_dash(a)
        assert bm.placed_agents[a].walk_remaining == walk, \
            f"Dash with feat={feat}: {bm.placed_agents[a].walk_remaining} ft, expected {walk}"
    print("✅ test_dash_adds_ten passed")


def test_dash_fly_speed():
    bm, engine, a, _t = _setup()
    s = engine.get_agent_stats(bm, a); s.speed_fly = 30; engine.set_agent_stats(bm, a, s)
    bm.placed_agents[a].init_movement(30, 30)
    bm.apply_dash(a)
    assert bm.placed_agents[a].fly_remaining == 70, "a fly Speed gets the extra 10 ft too"
    bm2, engine2, a2, _ = _setup()
    bm2.placed_agents[a2].init_movement(30, 0)
    bm2.apply_dash(a2)
    assert bm2.placed_agents[a2].fly_remaining == 0, "no fly Speed, no fly bonus"
    print("✅ test_dash_fly_speed passed")


# ─────────────────────────────────────────────────────────────────────────────
#  Charge Attack
# ─────────────────────────────────────────────────────────────────────────────

def test_charge_bonus_damage():
    bm, engine, a, t = _setup()
    _charge_hit(bm, engine, a, t)
    c = engine.get_agent_conditions(bm, a)
    assert c.charge_attack_available and c.charge_attack_target == t, "a charge + hit offers the Charge Attack"
    hp_before = engine.get_agent_stats(bm, t).hp_cur
    res = engine.apply_charge_attack(bm, a, False)
    assert res.valid and 1 <= res.bonus_damage <= 8, f"+1d8 ({res.bonus_damage})"
    assert res.hp_after == hp_before - res.bonus_damage == engine.get_agent_stats(bm, t).hp_cur
    c = engine.get_agent_conditions(bm, a)
    assert c.charge_attack_used and not c.charge_attack_available
    assert not engine.apply_charge_attack(bm, a, False).valid, "spent"
    print("✅ test_charge_bonus_damage passed")


def test_charge_push():
    bm, engine, a, t = _setup()
    _charge_hit(bm, engine, a, t)
    res = engine.apply_charge_attack(bm, a, True)
    assert res.valid and res.pushed_ft == 10 and _origin(bm, t) == (8, 5), \
        f"pushed 10 ft away ({res.pushed_ft}, {_origin(bm, t)})"
    assert res.bonus_damage == 0
    print("✅ test_charge_push passed")


def test_once_per_turn():
    bm, engine, a, t = _setup()
    _charge_hit(bm, engine, a, t)
    assert engine.apply_charge_attack(bm, a, False).valid
    for _ in range(60):   # same turn: back off and charge again
        bm.placed_agents[a].init_movement(60)
        _walk(bm, engine, a, (2, 5))
        _walk(bm, engine, a, (5, 5))
        assert engine.is_charge_on(bm, a, t)
        if _swing(engine, bm, a, t).hit:
            break
    assert not engine.get_agent_conditions(bm, a).charge_attack_available, "once per turn"
    print("✅ test_once_per_turn passed")


def test_oblique_charge():
    """Live check 2026-12-14: an off-axis approach was refused whenever the pathfinder took its
    straight steps before its diagonal ones (a different cell order from getCellsAlongPath)."""
    for size, tgt in ((1, (8, 8)), (3, (8, 8))):
        for start, dest in (((3, 5), (7, 7)), ((3, 5), (7, 8)), ((3, 7), (7, 9)), ((4, 3), (7, 7)),
                            ((3, 9), (7, 8)), ((4, 9), (7, 7))):
            if size == 3 and dest[1] > 7:
                continue
            bm, engine, a, t = _setup(tgt_size=size, tgt_at=tgt)
            _start_turn(bm, engine, a, start, budget=200)
            _walk(bm, engine, a, dest)
            route = [(c.col, c.row) for c in bm.last_move_path]
            assert engine.is_charge_on(bm, a, t), f"size {size}: {start}->{dest} via {route} is a charge"
    print("✅ test_oblique_charge passed")


def test_no_charge_cases():
    # A 5-ft approach.
    bm, engine, a, t = _setup()
    _start_turn(bm, engine, a, (4, 5))
    _walk(bm, engine, a, (5, 5))
    assert not engine.is_charge_on(bm, a, t), "5 ft is not a charge"

    # A bent route: a wall at (4,5) forces the walk off the straight line.
    bm, engine, a, t = _setup()
    bm.set_terrain_type(C(4, 5), rpg.TerrainType.Wall)
    _start_turn(bm, engine, a)
    _walk(bm, engine, a, (5, 5))
    route = [(c.col, c.row) for c in bm.last_move_path]
    assert (4, 5) not in route and len(route) >= 3, f"route went round the wall ({route})"
    assert not engine.is_charge_on(bm, a, t), "a bent route is not a charge"

    # A straight walk that runs alongside the target (a step not closer).
    bm, engine, a, t = _setup(tgt_at=(5, 5))
    _start_turn(bm, engine, a, (4, 2))
    _walk(bm, engine, a, (4, 6))
    assert not engine.is_charge_on(bm, a, t), "a step that doesn't close in breaks the charge"

    # A move away after the charge.
    bm, engine, a, t = _setup(tgt_at=(7, 5))
    _start_turn(bm, engine, a)
    _walk(bm, engine, a, (6, 5))
    assert engine.is_charge_on(bm, a, t)
    _walk(bm, engine, a, (5, 5))
    assert not engine.is_charge_on(bm, a, t), "the last walk went away"

    # An attack in between: swing at a bystander first.
    bm, engine, a, t = _setup()
    b = _place(engine, bm, "Bystander", 5, 6)
    _target(engine, bm, b)
    for _ in range(60):
        _start_turn(bm, engine, a)
        _walk(bm, engine, a, (5, 5))
        assert engine.is_charge_on(bm, a, t)
        assert not engine.is_charge_on(bm, a, b), "the walk didn't close on the bystander every step"
        _swing(engine, bm, a, b)
        assert not engine.is_charge_on(bm, a, t), "any attack ends the charge"
        if _swing(engine, bm, a, t).hit:
            break
    assert not engine.get_agent_conditions(bm, a).charge_attack_available, "no Charge Attack after an attack in between"

    # No feat: the walk is a charge, but the hit offers nothing.
    bm, engine, a, t = _setup(feat=False)
    _charge_hit(bm, engine, a, t)
    assert not engine.get_agent_conditions(bm, a).charge_attack_available, "no feat, no Charge Attack"
    print("✅ test_no_charge_cases passed")


def test_too_large_to_push():
    bm, engine, a, t = _setup(tgt_size=3, tgt_at=(6, 4))   # Huge: two sizes larger
    _charge_hit(bm, engine, a, t)
    res = engine.apply_charge_attack(bm, a, True)
    assert res.valid and res.too_large and res.pushed_ft == 0 and _origin(bm, t) == (6, 4), \
        "a target two sizes larger can't be pushed"
    print("✅ test_too_large_to_push passed")


def test_crit_doubles():
    bm, engine, a, t = _setup()
    seen = 0
    for _ in range(400):
        r = _charge_hit(bm, engine, a, t, noncrit=False)
        c = engine.get_agent_conditions(bm, a)
        if r.critical:
            assert c.charge_attack_crit
            res = engine.apply_charge_attack(bm, a, False)
            assert 2 <= res.bonus_damage <= 16
            if res.bonus_damage > 8:
                seen += 1
                break
        else:
            assert not c.charge_attack_crit
    assert seen, "a crit's Charge Attack rolls 2d8"
    print("✅ test_crit_doubles passed")


def main():
    tests = [
        test_dash_adds_ten,
        test_dash_fly_speed,
        test_charge_bonus_damage,
        test_charge_push,
        test_once_per_turn,
        test_oblique_charge,
        test_no_charge_cases,
        test_too_large_to_push,
        test_crit_doubles,
    ]
    failed = 0
    for t in tests:
        try:
            t()
        except Exception as e:  # noqa: BLE001
            failed += 1
            import traceback
            traceback.print_exc()
            print(f"❌ {t.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
