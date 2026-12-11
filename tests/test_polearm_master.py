#!/usr/bin/env python3
"""
GF5 (plans/ADDRESSING_OPEN_ITEMS.md D7): Polearm Master — Pole Strike, 2024 PHB.

After taking the Attack action with a Quarterstaff, a Spear, or a Heavy + Reach weapon, a Bonus
Action makes one melee attack with the weapon's other end: 1d4 Bludgeoning (plus the ability
modifier and the weapon's magic bonus). A use-time override (Attack.pole_strike): the stored
weapon is never changed.

  · engine: a Pole Strike with a Glaive rolls one d4, Bludgeoning, + STR mod; refused without the
    feat or with a Longsword; the Glaive's stored damage is unchanged; which weapons qualify
  · GUI: not offered before the Attack action, nor after a Longsword swing; offered after a Glaive
    swing; taken mid-Attack it spends the Bonus Action and the remaining swing is still owed
"""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine
from test_feats import _place, _arm, _mk_weapon, _target


def _glaive():
    w = _mk_weapon("Glaive", die=10)
    w.heavy = True
    w.two_handed = True
    w.reach_ft = 10
    w.range_short_feet = 10
    w.range_long_feet = 10
    return w


def _setup(weapon, feat=True):
    """A STR 16 (+3) wielder at (5,5), a 400-HP AC 10 target at (6,5)."""
    bm = setup_battle_map(); engine = setup_combat_engine()
    a = _place(engine, bm, "Polearm", 5, 5)
    t = _place(engine, bm, "Target", 6, 5)
    _arm(engine, bm, a, [weapon], feats=["Polearm Master"] if feat else [], strv=16)
    _target(engine, bm, t)
    engine.begin_turn(bm, a)
    return bm, engine, a, t


def _pole(a, t):
    act = rpg.Attack(a, t, 0)
    act.attack_slot = "bonus"
    act.is_offhand = False
    act.pole_strike = True
    return act


# ─────────────────────────────────────────────────────────────────────────────
#  Engine
# ─────────────────────────────────────────────────────────────────────────────

def test_pole_strike_rolls_a_d4_bludgeoning():
    seen = set()
    for _ in range(80):
        bm, engine, a, t = _setup(_glaive())
        r = engine.execute_action(bm, _pole(a, t))
        assert r.valid, "a Pole Strike with a Glaive was refused"
        if not r.hit or r.critical:
            continue
        assert len(r.dice_results) == 1 and 1 <= r.dice_results[0] <= 4, list(r.dice_results)
        assert list(r.physical_damage_types) == [rpg.PhysicalDamage.Bludgeoning], \
            list(r.physical_damage_types)
        assert r.total_damage == r.dice_results[0] + 3, (r.total_damage, list(r.dice_results))
        seen.add(r.dice_results[0])
    assert seen and max(seen) <= 4, seen
    print("✅ test_pole_strike_rolls_a_d4_bludgeoning")


def test_stored_glaive_is_unchanged():
    bm, engine, a, t = _setup(_glaive())
    for _ in range(5):
        engine.execute_action(bm, _pole(a, t))
    w = engine.get_agent_weapons(bm, a)[0]
    pr = w.physical_damage_types[0]
    assert (pr.num_dice, pr.die_size, pr.type) == (1, 10, rpg.PhysicalDamage.Slashing), \
        (pr.num_dice, pr.die_size, pr.type)
    print("✅ test_stored_glaive_is_unchanged")


def test_refused_without_feat_or_with_longsword():
    bm, engine, a, t = _setup(_glaive(), feat=False)
    assert not engine.execute_action(bm, _pole(a, t)).valid, "no feat: must be refused"
    bm, engine, a, t = _setup(_mk_weapon("Longsword"))
    assert not engine.execute_action(bm, _pole(a, t)).valid, "Longsword: must be refused"
    print("✅ test_refused_without_feat_or_with_longsword")


def test_which_weapons_qualify():
    q = rpg.CombatEngine.pole_strike_weapon
    assert q(_glaive())
    assert q(_mk_weapon("Quarterstaff")) and q(_mk_weapon("Quarterstaff +1")) and q(_mk_weapon("Spear"))
    assert not q(_mk_weapon("Longsword"))
    heavy_short = _mk_weapon("Greatsword"); heavy_short.heavy = True
    assert not q(heavy_short), "Heavy without Reach does not qualify"
    reach_light = _mk_weapon("Whip"); reach_light.reach_ft = 10
    assert not q(reach_light), "Reach without Heavy does not qualify"
    print("✅ test_which_weapons_qualify")


# ─────────────────────────────────────────────────────────────────────────────
#  GUI: the offer and the paused Attack action
# ─────────────────────────────────────────────────────────────────────────────

def _gui_scene(glaive=True):
    from test_combat_panel import _idx
    from test_offer import _aria_turn
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    s = app.combat.get_agent_stats(app.bm, aria)
    s.add_feat("Polearm Master")
    app.combat.set_agent_stats(app.bm, aria, s)
    if glaive:
        weapons = app.combat.get_agent_weapons(app.bm, aria)
        g = _glaive(); g.bonus_hit = 0
        weapons[0] = g
        app.combat.set_agent_weapons(app.bm, aria, weapons)
    return app, kira, aria, _idx(app, "Skarn")


def _offered(app):
    from test_offer import _offer, _frame
    _frame(app)
    return any(o.id == "pole_strike" and o.enabled for o in _offer(app).options)


def _swing(app, kira, target):
    from prompts import Response
    from test_offer import _frame
    from test_picks import _choose, _until_pick, _pos
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, target)), kira.id).ok
    _frame(app)


def test_gui_offer_and_paused_attack():
    from prompts import Response
    from test_offer import _frame
    from test_picks import _choose, _until_pick, _pos
    import pending
    app, kira, aria, skarn = _gui_scene()
    assert not _offered(app), "offered before the Attack action"
    _swing(app, kira, skarn)
    assert app.attack_seq.slot == "action" and app.attack_seq.remaining == 1
    assert app.pole_strike_weapon == 0
    assert _offered(app), "not offered after a Glaive swing"
    _choose(app, kira, "pole_strike")
    pick = _until_pick(app, kira)
    assert app._armed_slot(pending.Attack) == "bonus" and app.pending_pole_strike
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    _frame(app)
    assert app.bonus_used, "Pole Strike did not spend the Bonus Action"
    assert not app.pending_pole_strike
    assert app.attack_seq.slot == "action" and app.attack_seq.remaining == 1, \
        "the Attack action's remaining swing was lost"
    assert not _offered(app), "offered twice"
    pr = app.combat.get_agent_weapons(app.bm, aria)[0].physical_damage_types[0]
    assert (pr.num_dice, pr.die_size) == (1, 10), "stored Glaive changed"
    print("✅ test_gui_offer_and_paused_attack")


def test_gui_not_offered_after_longsword():
    app, kira, aria, skarn = _gui_scene(glaive=False)
    _swing(app, kira, skarn)
    assert app.pole_strike_weapon == -1
    assert not _offered(app), "offered after a Longsword swing"
    print("✅ test_gui_not_offered_after_longsword")


def test_gui_cancel_leaves_it_on_offer():
    from test_offer import _frame
    from test_picks import _choose, _until_pick
    app, kira, aria, skarn = _gui_scene()
    _swing(app, kira, skarn)
    _choose(app, kira, "pole_strike")
    pick = _until_pick(app, kira)
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    _frame(app)
    assert not app.pending_pole_strike and not app.bonus_used
    assert app.attack_seq.slot == "action" and app.attack_seq.remaining == 1
    assert _offered(app), "a cancelled Pole Strike is no longer on offer"
    print("✅ test_gui_cancel_leaves_it_on_offer")


if __name__ == "__main__":
    from test_combat_panel import _preserve_cwd_logs, _restore_cwd_logs
    test_pole_strike_rolls_a_d4_bludgeoning()
    test_stored_glaive_is_unchanged()
    test_refused_without_feat_or_with_longsword()
    test_which_weapons_qualify()
    _saved = _preserve_cwd_logs()
    try:
        test_gui_offer_and_paused_attack()
        test_gui_not_offered_after_longsword()
        test_gui_cancel_leaves_it_on_offer()
    finally:
        _restore_cwd_logs(_saved)
    print("\n✅ All Polearm Master Pole Strike tests passed!")
