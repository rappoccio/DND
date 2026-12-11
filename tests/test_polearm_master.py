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


# ─────────────────────────────────────────────────────────────────────────────
#  GF6 (D8): Reactive Strike, and reach-weapon opportunity attacks
# ─────────────────────────────────────────────────────────────────────────────

def _move_scene(weapons, feats, mover_at=(2, 5), reactor_at=(8, 7)):
    """A STR 16 reactor holding `weapons`, a 400-HP AC 10 mover with 60 ft of walk."""
    from test_reactions import ready_mover
    bm = setup_battle_map(); engine = setup_combat_engine()
    m = _place(engine, bm, "Mover", *mover_at)
    r = _place(engine, bm, "Polearm", *reactor_at)
    _arm(engine, bm, r, weapons, feats=feats, strv=16)
    _target(engine, bm, m)
    ready_mover(engine, bm, m)
    return bm, engine, m, r


def _pos(bm, i):
    o = bm.placed_agents[i].origin
    return (o.col, o.row)


def test_reactive_strike_on_entering_reach():
    """Walking into a Glaive's 10-ft reach opens EnteredReach with the Glaive and Skip; the strike
    resolves at the first cell inside the reach, spends the reaction, and the move completes."""
    bm, engine, m, r = _move_scene([_glaive(), _mk_weapon("Longsword")], ["Polearm Master"])
    st = engine.begin_move(bm, m, rpg.Cell(9, 5), rpg.MovementType.Walk)   # passes 10 ft from (8,7)
    assert st == rpg.FlowStatus.AwaitingDecision, "entering the reach parks"
    pd = engine.pending_decision()
    assert pd.ctx.window == rpg.ReactionWindow.EnteredReach and pd.ctx.reactor_idx == r
    assert (pd.ctx.source_cell.col, pd.ctx.source_cell.row) == (6, 5), "strike at the first cell in reach"
    labels = [o.label for o in pd.ctx.options]
    assert labels == ["[Weapon] Glaive", "Skip"], f"the Glaive only (Longsword can't reach 10 ft): {labels}"
    resp = rpg.ReactionResponse(); resp.option = 0
    hp0 = engine.get_agent_stats(bm, m).hp_cur
    st = engine.submit_decision(bm, resp)
    assert st == rpg.FlowStatus.Completed
    assert engine.get_agent_stats(bm, m).hp_cur < hp0, "the strike landed (+50 to hit vs AC 10)"
    assert engine.get_agent_conditions(bm, r).reaction_used, "Reactive Strike spends the reaction"
    assert _pos(bm, m) == (9, 5), "the mover finishes its move"
    print("✅ test_reactive_strike_on_entering_reach")


def test_reactive_strike_through_disengage_and_not_without_feat():
    bm, engine, m, r = _move_scene([_glaive()], ["Polearm Master"])
    c = engine.get_agent_conditions(bm, m); c.disengaging = True; engine.set_agent_conditions(bm, m, c)
    st = engine.begin_move(bm, m, rpg.Cell(9, 5), rpg.MovementType.Walk)
    assert st == rpg.FlowStatus.AwaitingDecision, "Disengage doesn't stop Reactive Strike"
    assert engine.pending_decision().ctx.window == rpg.ReactionWindow.EnteredReach

    bm, engine, m, r = _move_scene([_glaive()], [])
    st = engine.begin_move(bm, m, rpg.Cell(9, 5), rpg.MovementType.Walk)
    assert st == rpg.FlowStatus.Completed, "no feat, no Reactive Strike"
    assert _pos(bm, m) == (9, 5)

    # A Longsword is no qualifying weapon: no strike even with the feat.
    bm, engine, m, r = _move_scene([_mk_weapon("Longsword")], ["Polearm Master"])
    st = engine.begin_move(bm, m, rpg.Cell(9, 5), rpg.MovementType.Walk)
    assert st == rpg.FlowStatus.Completed, "a Longsword gives no Reactive Strike"
    print("✅ test_reactive_strike_through_disengage_and_not_without_feat")


def test_reactive_strike_is_not_a_sentinel_halt():
    """A Sentinel + Polearm Master hit with Reactive Strike doesn't stop the mover."""
    bm, engine, m, r = _move_scene([_glaive()], ["Polearm Master"])
    s = engine.get_agent_stats(bm, r); s.has_sentinel = True; engine.set_agent_stats(bm, r, s)
    st = engine.begin_move(bm, m, rpg.Cell(9, 5), rpg.MovementType.Walk)
    assert engine.pending_decision().ctx.window == rpg.ReactionWindow.EnteredReach
    resp = rpg.ReactionResponse(); resp.option = 0
    assert engine.submit_decision(bm, resp) == rpg.FlowStatus.Completed
    assert _pos(bm, m) == (9, 5), "not an Opportunity Attack: the Sentinel halt doesn't apply"
    print("✅ test_reactive_strike_is_not_a_sentinel_halt")


def test_reach_weapon_oa_without_feat():
    """A plain Glaive wielder gets an OA when a creature leaves 10 ft, not when it leaves 5 ft."""
    bm, engine, m, r = _move_scene([_glaive(), _mk_weapon("Longsword")], [],
                                   mover_at=(7, 5), reactor_at=(8, 5))
    st = engine.begin_move(bm, m, rpg.Cell(6, 5), rpg.MovementType.Walk)
    assert st == rpg.FlowStatus.Completed, "still within 10 ft: no OA"
    st = engine.begin_move(bm, m, rpg.Cell(4, 5), rpg.MovementType.Walk)
    assert st == rpg.FlowStatus.AwaitingDecision, "leaving 10 ft provokes"
    pd = engine.pending_decision()
    assert pd.ctx.window == rpg.ReactionWindow.LeftReach
    assert (pd.ctx.source_cell.col, pd.ctx.source_cell.row) == (6, 5)
    labels = [o.label for o in pd.ctx.options]
    assert labels == ["[Weapon] Glaive", "Skip"], f"only the weapon that reaches: {labels}"
    resp = rpg.ReactionResponse(); resp.option = 1
    assert engine.submit_decision(bm, resp) == rpg.FlowStatus.Completed
    assert _pos(bm, m) == (4, 5)
    print("✅ test_reach_weapon_oa_without_feat")


def test_longsword_oa_still_at_5ft():
    bm, engine, m, r = _move_scene([_mk_weapon("Longsword")], [], mover_at=(7, 5), reactor_at=(8, 5))
    st = engine.begin_move(bm, m, rpg.Cell(6, 5), rpg.MovementType.Walk)
    assert st == rpg.FlowStatus.AwaitingDecision, "leaving 5 ft provokes a Longsword OA"
    pd = engine.pending_decision()
    assert (pd.ctx.source_cell.col, pd.ctx.source_cell.row) == (7, 5)
    labels = [o.label for o in pd.ctx.options if "Filler" not in o.label]   # _arm pads with 5-ft Fillers
    assert labels == ["[Weapon] Longsword", "Skip"], labels
    print("✅ test_longsword_oa_still_at_5ft")


if __name__ == "__main__":
    from test_combat_panel import _preserve_cwd_logs, _restore_cwd_logs
    test_pole_strike_rolls_a_d4_bludgeoning()
    test_stored_glaive_is_unchanged()
    test_refused_without_feat_or_with_longsword()
    test_which_weapons_qualify()
    test_reactive_strike_on_entering_reach()
    test_reactive_strike_through_disengage_and_not_without_feat()
    test_reactive_strike_is_not_a_sentinel_halt()
    test_reach_weapon_oa_without_feat()
    test_longsword_oa_still_at_5ft()
    _saved = _preserve_cwd_logs()
    try:
        test_gui_offer_and_paused_attack()
        test_gui_not_offered_after_longsword()
        test_gui_cancel_leaves_it_on_offer()
    finally:
        _restore_cwd_logs(_saved)
    print("\n✅ All Polearm Master tests passed!")
