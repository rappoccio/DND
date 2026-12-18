#!/usr/bin/env python3
"""Agent and cell picks from the browser (MULTIPLAYER_PLAN.md D-M5-3, slice M5d).

An armed `pending_*` pick for a player's token reaches that player as a target prompt
(`net/picks.py`), and the answer runs `App.resolve_pick`, the chain the DM's map click
runs. These checks pin:

  · the arm table is the click chain, in its order          (test_the_arm_table_is_the_chain)
  · an attack from the offer, picked over the bus           (test_an_attack_picked_over_the_bus)
  · an empty square leaves the pick armed and re-posts       (test_an_empty_square_keeps_the_pick)
  · cancelling a fresh attack undoes the arm                 (test_cancelling_a_fresh_attack_undoes_it)
  · cancelling mid-sequence keeps the count                  (test_cancelling_mid_sequence_keeps_the_count)
  · Esc and the remote cancel leave the same state           (test_esc_and_the_remote_cancel_agree)
  · a resolved pick ends the undo                          (test_a_resolved_pick_ends_the_undo)
  · a cancelled punch gives the weapon back                  (test_a_cancelled_punch_restores_the_weapons)
  · a cancelled Hew gives the Hew back                       (test_a_cancelled_hew_is_refunded)
  · Hew mid-Attack, resolved or cancelled, leaves the remaining swing
                   (test_hew_mid_attack_keeps_the_remaining_swing, test_a_cancelled_hew_mid_attack_*)
  · a cancelled Sweep continues the sequence                 (test_a_cancelled_sweep_continues_the_sequence)
  · a cancelled Vitality submits its Skip                    (test_a_cancelled_vitality_submits_its_skip)
  · every wired arm projects, and its cancel disarms         (test_every_wired_arm_projects_and_cancels)
  · an unwired arm still holds the offer back                (test_an_unwired_arm_holds_the_offer)
  · a parked window holds every pick but Vitality          (test_a_parked_window_holds_every_pick_but_vitality)
  · no prompt for the DM's own token                       (test_no_pick_prompt_for_the_dms_token)
  · a multi-pick carries Done                                (test_a_multi_pick_carries_done)
  · cells do not depend on where creatures stand             (test_cells_do_not_leak_positions)
  · a DM map click takes over and resolves the pick          (test_a_dm_click_takes_over_the_pick)
  · the long jump, picked over the bus                       (test_a_long_jump_picked_over_the_bus)
  · Lay on Hands refuses a full-HP creature, keeps the pick  (test_lay_on_hands_on_a_full_hp_creature_keeps_the_pick)
  · Rally, Misty Escape, Shadow Step, Elemental Burst, Invoke Duplicity at 17 and
    Arcane Charge, each from the offer to resolution          (test_*_picked_over_the_bus)
  · Rally and Feint refuse an out-of-reach or own-token tap, and keep the pick
                                   (test_rally_out_of_range_keeps_the_pick, test_feint_*)
  · Dash after an unswung Attack undoes the arm; Attack after a Dash is refused; a Bite
    is one of the Attack's swings; a player's Cancel then Dash, and the DM's takeover
    then Dash, leave no attack           (test_dash_after_an_unswung_attack_undoes_the_arm,
    test_attack_after_a_dash_is_refused, test_a_bite_after_an_unswung_attack_is_one_of_its_swings,
    test_a_player_cancels_then_dashes, test_a_dm_takeover_then_dash_leaves_no_attack)
  · M5e.0: an unplaced summon is cleared at the turn boundary, holds the offer, and a
    cancelled form menu disarms it (test_a_summon_does_not_outlive_its_turn,
    test_an_armed_summon_holds_the_offer, test_a_cancelled_summon_form_disarms)
  · M5e.0: a spell chosen after an unswung Attack undoes the Attack first, and cancelling
    the spell leaves Attack on offer (test_a_spell_after_an_unswung_attack_undoes_the_arm,
    test_a_cancelled_spell_after_an_unswung_attack_leaves_the_attack_open)
  · M5e.1: each spell shape from the offer to resolution with a remote cell: one target,
    N targets counted, an area as a cell, a wall's two picks (Cancel clears the anchor),
    a Bonus Action teleport, a body, a binding, a door, a dispel that finds nothing;
    Chromatic Orb's Done, a summon placed and cancelled, Mantle of Majesty, Twinned from
    the offer, the Beguiling rider, Radiance arming nothing, and Esc agreeing with the
    remote spell cancel
                         (test_a_single_target_spell_picked_over_the_bus … test_esc_and_the_remote_spell_cancel_agree)
  · M5e.2: Wish's and Divine Intervention's spell lists are one bus `choice` prompt each,
    drawn on the DM console by the spell browser. A player picks the duplicate, cancels
    it for free, and casts DI; Greater DI lists Wish, and a cancelled Wish leaves no free
    Wish behind (F-M5e-12); the DM's Esc on the browser cancels it, and a DM click
    answers it with the spell clicked
                         (test_wish_is_one_choice_prompt_over_the_bus,
                          test_a_cancelled_wish_spends_nothing,
                          test_divine_intervention_from_the_offer,
                          test_greater_divine_intervention_offers_wish,
                          test_a_cancelled_greater_di_wish_leaves_no_free_wish,
                          test_the_dm_console_draws_the_browser)
  · M5e.3: the Magic Circle ward is a toggle loop of plain `choice` prompts. Each pick
    re-posts it with that type toggled, Done arms the center pick, and the ward carries
    exactly what was checked; Done with nothing checked wards every type; a Cancel, or
    the DM's Esc on the popup, spends nothing
                         (test_the_ward_is_a_toggle_loop_over_the_bus,
                          test_done_with_nothing_checked_wards_every_type,
                          test_a_cancelled_ward_spends_nothing)
  · M5e.4: a remote tap on an area spell aims it, and a `confirm` (Cast here / Re-aim)
    carries the template as `you.aoe`, cut to the explored mask; a Cancel cancels the
    cast, and a DM click takes over and casts where the DM clicked
                         (test_an_area_tap_aims_and_asks_to_confirm,
                          test_a_cancelled_confirm_cancels_the_cast,
                          test_a_dm_click_during_the_confirm_casts_where_the_dm_clicked,
                          test_the_aoe_is_cut_to_the_explored_mask)
  · end to end: an attack over the socket                    (test_an_attack_over_the_wire)

The scene is `test_offer.py`'s: Aria (Fighter 5) at (3,3) with Skarn, a foe, at (4,3);
Kira controls Aria, Wen controls Cyra.
"""

import ast
import os
import shutil
import sys
import tempfile

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pygame
import rpg_battle_map as rpg
import app_spells

import pending
from net import offer as net_offer, picks as net_picks, view as net_view
from net.roster import DM_PRINCIPAL_ID
from prompts import Response, SPELL_BROWSER_RENDER

from gui_driver import cell_center, post_click
from test_combat_panel import _idx, _preserve_cwd_logs, _restore_cwd_logs
from test_live import _auth_frame, _ws
from test_offer import _aria_turn, _frame, _log, _offer, _table, _action_prompt
from test_submit import _drain, _next, _submit

_MAIN = os.path.join(_ROOT, "gui", "main.py")


# ─────────────────────────────────────────────────────────────────────────────
#  Rig
# ─────────────────────────────────────────────────────────────────────────────

def _pos(app, idx):
    o = app.bm.placed_agents[idx].origin
    return (o.col, o.row)


def _pick(app):
    live = app.prompts.live
    return live if live is not None and live.is_live and net_picks.is_pick_prompt(app, live) else None


def _choose(app, who, option_id):
    offer = _offer(app)
    assert offer is not None, "no offer is up"
    res = app.prompts.submit(offer.id, Response(option=option_id), who.id)
    assert res.ok, res
    return offer


def _until_pick(app, who, first=0):
    """Answer the choice sub-prompts an action opens (a weapon, Damage / Grapple / Shove)
    with option `first` of the first one, then the first option after, until the target
    prompt is up. Returns it."""
    for _ in range(6):
        _frame(app)
        pick = _pick(app)
        if pick is not None:
            return pick
        live = app.prompts.live
        assert live is not None and live.is_live, "nothing is asking anything"
        assert live.owner == who.id, f"{live.title!r} is owned by {live.owner}"
        enabled = [o for o in live.options if o.enabled]
        res = app.prompts.submit(live.id, Response(option=enabled[first].id), who.id)
        assert res.ok, res
        first = 0
    raise AssertionError("no target prompt was posted")


def _make(app, idx, cls, level, **subclass):
    """Re-class agent `idx` in place, single-class. `subclass` fields (`fighter_subclass`,
    `monk_subclass`, …) are set BEFORE `initialize_class_resources`, so the resources
    that depend on them are granted. The turn does not move."""
    s = app.combat.get_agent_stats(app.bm, idx)
    s.set_class_level(cls, level)
    for k, v in subclass.items():
        setattr(s, k, v)
    s.initialize_class_resources(cls, level)
    app.combat.set_agent_stats(app.bm, idx, s)
    return s


def _free_cell(app, near, within, beyond=0, size=1):
    """The first cell, nearest first, more than `beyond` and at most `within` cells
    (Chebyshev) from agent `near`, where a `size` token can stand (`_can_place`, the
    check Invoke Duplicity makes). Asserts one exists, so a changed map fails loudly."""
    c0, r0 = _pos(app, near)
    found = sorted(
        (max(abs(c - c0), abs(r - r0)), r, c)
        for r in range(max(0, r0 - within), min(app.bm.grid_rows, r0 + within + 1))
        for c in range(max(0, c0 - within), min(app.bm.grid_cols, c0 + within + 1))
        if beyond < max(abs(c - c0), abs(r - r0))
        and app._can_place(rpg.Cell(c, r), size))
    assert found, f"no free cell within {within} (beyond {beyond}) of agent {near}"
    _, r, c = found[0]
    return (c, r)


def _res(app, idx, name):
    r = app.combat.get_agent_stats(app.bm, idx).get_resource(name)
    return r.current if r else 0


def _record(app):
    """Every combat-log line from here on, oldest first. `combat_log` itself is newest
    first and keeps ten, so a test cannot slice it."""
    lines = []
    real = app._combat_log_add
    app._combat_log_add = lambda msg: (lines.append(msg), real(msg))
    return lines


def _attack_fields(app):
    return (app._armed_slot(pending.Attack), app.attack_seq.remaining, app.attack_seq.slot,
            app.attack_seq.offhand, app.attack_seq.resource, app.action_used)


def _esc(app):
    pygame.event.post(pygame.event.Event(pygame.KEYDOWN, key=pygame.K_ESCAPE, mod=0,
                                         unicode="\x1b", scancode=41))
    assert app._handle_events() is not False


def _arm(app, arm, value):
    """Arm `arm` with `value`: a click pick through `app.pick`, a base mode through
    `app.pending`, any other arm by its attribute."""
    if arm.idle is net_picks.PICK:
        app._set_pick(arm.name, value)
    elif isinstance(arm.idle, type):
        app.pending = value
    else:
        setattr(app, arm.name, value)


def _armed_value(app, arm, aria, skarn):
    if arm.name in ("cleave", "sweep"):
        return {"action": None, "result": None, "first": skarn, "attacker": aria}
    if arm.name in ("rally", "feint"):
        return aria
    if arm.idle is pending.Shove:
        return pending.Shove("bonus", "push")
    if arm.idle is pending.Unarmed:
        return pending.Unarmed("grapple")
    if isinstance(arm.idle, type):
        return arm.idle("action")
    idle = pending.idle(arm.name) if arm.idle is net_picks.PICK else arm.idle
    if idle is False:
        return True
    if idle == -1:
        return 0
    if idle == "":
        return "action"
    raise AssertionError(arm.name)


# ─────────────────────────────────────────────────────────────────────────────
#  The table holds to the chain
# ─────────────────────────────────────────────────────────────────────────────

def _tested(n):
    """What an `if` in the chain tests: a click pick's kind (`self._picking("k")`,
    `self._pick_data("k")`), a base mode (`self._armed(pending.Attack)` → "attack") or a
    `self.` attribute."""
    if (isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute)
            and n.func.attr in ("_picking", "_pick_data")):
        return n.args[0].value
    if isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute) and n.func.attr == "_armed":
        return n.args[0].attr.lower()
    if (isinstance(n, ast.Attribute) and isinstance(n.value, ast.Name) and n.value.id == "self"
            and n.attr not in ("_picking", "_pick_data")):
        return n.attr
    return None


def test_the_arm_table_is_the_chain():
    """`ARMS` is `resolve_pick`'s if/elif chain, in its order, plus the jump. The order
    matters: the arm the prompt is posted for must be the arm the answer resolves."""
    tree = ast.parse(open(_MAIN, encoding="utf-8").read())
    fn = next(n for n in ast.walk(tree)
              if isinstance(n, ast.FunctionDef) and n.name == "resolve_pick")
    node = next(n for n in fn.body if isinstance(n, ast.If))
    chain = []
    while isinstance(node, ast.If):
        chain.append(next(_tested(n) for n in ast.walk(node.test) if _tested(n)))
        node = node.orelse[0] if len(node.orelse) == 1 else None
    names = [a.name for a in net_picks.ARMS]
    assert names[-1] == "jump_overlay_active", names[-1]
    assert names[:-1] == chain, (names, chain)

    # Every field the offer waits on is an arm here. `pending_beguiling_bard` is the one
    # exception: it is armed beside the `beguiling` pick, which the chain tests instead.
    # Every click pick is waited on through `app.pick`.
    from main import App
    waits = {n for n, _ in App._TARGET_PICK_ARMS} - {"pending_beguiling_bard"}
    waits |= {m.__name__.lower() for m in App._TARGET_PICK_MODES}
    assert waits <= set(names), sorted(waits - set(names))
    for arm in net_picks.ARMS:
        if arm.name in net_picks.WIRED:
            assert arm.cancel is not None, f"{arm.name} is wired with no cancel"
    print("✅ test_the_arm_table_is_the_chain")


# ─────────────────────────────────────────────────────────────────────────────
#  Weapon attacks (M5d.1)
# ─────────────────────────────────────────────────────────────────────────────

def test_an_attack_picked_over_the_bus():
    """Kira chooses Attack. The target prompt is hers, `kind:"target"`, expects a cell,
    hangs from the offer, and accepts Skarn's square. Her cell resolves the swing against
    Skarn, exactly as the DM's click would, and the offer comes back with a swing owed."""
    app, kira, _ = _aria_turn()
    skarn = _idx(app, "Skarn")
    offer = _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert pick.owner == kira.id and pick.kind == "target" and pick.expects == "cell", pick
    assert pick.parent_id == offer.id, (pick.parent_id, offer.id)
    assert pick.render == net_picks.PICK_RENDER
    assert _pos(app, skarn) in pick.cells
    new = _record(app)
    res = app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id)
    assert res.ok, res
    assert any("Aria→Skarn" in line for line in new), new
    assert app.action_used and app.attack_seq.remaining == 1, _attack_fields(app)
    assert app._armed_slot(pending.Attack) == "", "the swing left the map armed"
    _frame(app)
    again = _offer(app)
    assert again is not None and again.id != offer.id, "no fresh offer after the swing"
    assert any(o.id == "atk_action" and o.enabled for o in again.options), "no swing owed"
    print("✅ test_an_attack_picked_over_the_bus")


def test_an_empty_square_keeps_the_pick():
    """A cell with nobody on it is accepted on the wire (it is a square she may see), but
    no branch takes it: one log line, the attack stays armed, and the next frame posts the
    prompt again. Nothing is spent."""
    app, kira, _ = _aria_turn()
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    res = app.prompts.submit(pick.id, Response(cell=(0, 0)), kira.id)
    assert res.ok, res
    assert app.combat_log[0] == net_picks.NOT_TAKEN, app.combat_log[0]
    assert app._armed_slot(pending.Attack) == "action" and not app.action_used, _attack_fields(app)
    _frame(app)
    again = _pick(app)
    assert again is not None and again.id != pick.id, "the pick was not posted again"
    print("✅ test_an_empty_square_keeps_the_pick")


def test_cancelling_a_fresh_attack_undoes_it():
    """No swing yet: the cancel leaves the attack fields as they were before Attack, so no
    seeded count survives, and the offer comes back."""
    app, kira, _ = _aria_turn()
    before = _attack_fields(app)
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert app.attack_seq.remaining > 0, "Attack did not seed its count"
    res = app.prompts.cancel_as(pick.id, kira.id)
    assert res.ok, res
    assert _attack_fields(app) == before, (_attack_fields(app), before)
    _frame(app)
    assert _offer(app) is not None, "the offer did not come back"
    print("✅ test_cancelling_a_fresh_attack_undoes_it")


def test_cancelling_mid_sequence_keeps_the_count():
    """After one swing of two, Attack (1) re-arms. A cancel then only disarms: the count and
    the Action already spent stay, and Attack (1) is still on the offer."""
    app, kira, _ = _aria_turn()
    skarn = _idx(app, "Skarn")
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    _frame(app)
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    mid = _attack_fields(app)
    assert mid[0] == "action" and mid[1] == 1, mid
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert _attack_fields(app) == ("",) + mid[1:], (_attack_fields(app), mid)
    _frame(app)
    assert any(o.id == "atk_action" and o.enabled for o in _offer(app).options)
    print("✅ test_cancelling_mid_sequence_keeps_the_count")


def test_esc_and_the_remote_cancel_agree():
    """D-M5-9's cancel row: the DM's Esc and Kira's cancel run the same function, so they
    leave the same state behind. Before M5d an armed attack had no Esc at all."""
    def remote():
        app, kira, _ = _aria_turn()
        _choose(app, kira, "atk_action")
        pick = _until_pick(app, kira)
        assert app.prompts.cancel_as(pick.id, kira.id).ok
        return _attack_fields(app), app.combat_log[0]

    def esc():
        app, kira, _ = _aria_turn()
        _choose(app, kira, "atk_action")
        pick = _until_pick(app, kira)
        _esc(app)
        fields, line = _attack_fields(app), app.combat_log[0]
        # The DM's Esc does not go through the bus: the frame after it withdraws Kira's
        # prompt, which no longer has a pick behind it, and posts her offer again.
        _frame(app)
        assert not pick.is_live, "Kira's prompt outlived the pick"
        assert _offer(app) is not None, "the offer did not come back after Esc"
        return fields, line

    a, b = remote(), esc()
    assert a == b, (a, b)
    assert a[1] == "Attack cancelled.", a
    print("✅ test_esc_and_the_remote_cancel_agree")


def test_a_resolved_pick_ends_the_undo():
    """`perform`'s snapshot is good only until a pick resolves. A sequence that re-arms on
    its own after a swing (a bonus sequence, a rider's continuation) is not undone back
    past that swing: its cancel only disarms."""
    app, kira, _ = _aria_turn()
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    app._snapshot_attack_arm(aria)
    app._start_extra_attack(weapon_idx=0, label="Extra attack", slot="action")
    _frame(app)
    assert app.prompts.submit(_pick(app).id, Response(cell=_pos(app, skarn)), kira.id).ok
    app._start_extra_attack(weapon_idx=0, label="Extra attack", slot="action")
    seq = app.attack_seq.slot
    _frame(app)
    assert app.prompts.cancel_as(_pick(app).id, kira.id).ok
    assert app.attack_seq.slot == seq == "action", (app.attack_seq.slot, seq)
    print("✅ test_a_resolved_pick_ends_the_undo")


def test_a_cancelled_punch_restores_the_weapons():
    """Unarmed Strike → Damage swaps a punch into slot 0 when it arms. Cancelling puts the
    weapons back, by name and order."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    names = [w.name for w in app.combat.get_agent_weapons(app.bm, aria)]
    _choose(app, kira, "unarmed")
    pick = _until_pick(app, kira)            # the first option is Damage
    assert app._armed_slot(pending.Attack) == "action", "Damage did not arm the attack"
    assert [w.name for w in app.combat.get_agent_weapons(app.bm, aria)] != names
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert [w.name for w in app.combat.get_agent_weapons(app.bm, aria)] == names
    assert app._unarmed_strike_original_weapons is None
    print("✅ test_a_cancelled_punch_restores_the_weapons")


def test_a_cancelled_hew_is_refunded():
    """Hew clears `gwm_hew_available` when it arms. `perform`'s snapshot holds it, so a
    cancel before the swing hands it back."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    cond = app.combat.get_agent_conditions(app.bm, aria)
    cond.gwm_hew_available = True
    app.combat.set_agent_conditions(app.bm, aria, cond)
    app._snapshot_attack_arm(aria)             # what `perform` does before any action
    cond = app.combat.get_agent_conditions(app.bm, aria)
    cond.gwm_hew_available = False             # what `_start_gwm_hew` does when it arms
    app.combat.set_agent_conditions(app.bm, aria, cond)
    app._start_extra_attack(weapon_idx=0, label="Great Weapon Master: Hew")
    _frame(app)
    pick = _pick(app)
    assert pick is not None and pick.owner == kira.id
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert app.combat.get_agent_conditions(app.bm, aria).gwm_hew_available, "Hew not refunded"
    assert app.attack_seq.remaining == 0 and app.attack_seq.slot == ""
    print("✅ test_a_cancelled_hew_is_refunded")


def _hew_after_one_swing(app, kira):
    """Aria swings once of her two, then a crit/kill arms Hew (her Longsword made Heavy)."""
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    weapons = app.combat.get_agent_weapons(app.bm, aria)
    weapons[0].heavy = True
    app.combat.set_agent_weapons(app.bm, aria, weapons)
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    _frame(app)
    assert app.attack_seq.slot == "action" and app.attack_seq.remaining == 1
    cond = app.combat.get_agent_conditions(app.bm, aria)
    cond.gwm_hew_available = True
    app.combat.set_agent_conditions(app.bm, aria, cond)
    _frame(app)
    _choose(app, kira, "gwm_hew")
    pick = _until_pick(app, kira)
    assert app._armed_slot(pending.Attack) == "bonus", "Hew did not arm a bonus attack"
    return aria, skarn, pick


def test_hew_mid_attack_keeps_the_remaining_swing():
    """Hew taken between the Attack action's swings is its own Bonus Action attack: once it
    resolves, the Attack action's remaining swing is still owed and on offer."""
    app, kira, _ = _aria_turn()
    aria, skarn, pick = _hew_after_one_swing(app, kira)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    _frame(app)
    assert app.bonus_used, "Hew did not spend the bonus action"
    assert app.attack_seq.slot == "action" and app.attack_seq.remaining == 1, _attack_fields(app)
    assert app.hew_paused_action_seq is None
    assert any(o.id == "atk_action" and o.enabled for o in _offer(app).options), \
        "Attack (1) not on offer after Hew"
    print("✅ test_hew_mid_attack_keeps_the_remaining_swing")


def test_a_cancelled_hew_mid_attack_keeps_the_remaining_swing():
    """Cancelling Hew mid-Attack refunds Hew and leaves the Attack action's swing owed."""
    app, kira, _ = _aria_turn()
    aria, _skarn, pick = _hew_after_one_swing(app, kira)
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    _frame(app)
    assert app.combat.get_agent_conditions(app.bm, aria).gwm_hew_available, "Hew not refunded"
    assert app.attack_seq.slot == "action" and app.attack_seq.remaining == 1, _attack_fields(app)
    assert app.hew_paused_action_seq is None
    assert any(o.id == "atk_action" and o.enabled for o in _offer(app).options)
    print("✅ test_a_cancelled_hew_mid_attack_keeps_the_remaining_swing")


def test_a_cancelled_sweep_continues_the_sequence():
    """Sweeping Attack interrupts an Extra Attack sequence. Declining the second target must
    continue it, as a refused pick does; a flag reset alone would leave it stalled."""
    app, kira, _ = _aria_turn()
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    calls = []
    real = app._continue_attack_sequence_after_rider
    app._continue_attack_sequence_after_rider = lambda i: (calls.append(i), real(i))
    app._set_pick("sweep", {"action": None, "result": None, "first": skarn, "attacker": aria})
    _frame(app)
    pick = _pick(app)
    assert pick is not None and pick.kind == "target", pick
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert app._pick_data("sweep") is None
    assert calls == [aria], calls
    print("✅ test_a_cancelled_sweep_continues_the_sequence")


def test_a_cancelled_vitality_submits_its_skip():
    """Vitality of the Tree arms inside a parked reaction window. Its cancel submits the
    window's Skip; a flag reset alone would leave the engine waiting forever."""
    app, kira, _ = _aria_turn()
    skips = []
    app._submit_reaction_skip = lambda: skips.append(True)
    app._arm_pick("vitality_target")
    app._vitality_option_index = 0
    _esc(app)
    assert skips == [True], "the Skip was not submitted"
    assert not app._picking("vitality_target") and app._vitality_option_index == -1
    print("✅ test_a_cancelled_vitality_submits_its_skip")


def test_a_cancelled_shadowy_dodge_stays_put():
    """Shadowy Dodge's teleport cell is picked inside the parked AfterAttack window, so its
    cancel submits the window's Skip (stay put), exactly as Vitality's does."""
    app, kira, _ = _aria_turn()
    skips = []
    app._submit_reaction_skip = lambda: skips.append(True)
    app._arm_pick("shadowy_dodge_cell")
    app._shadowy_dodge_option_index = 1
    _esc(app)
    assert skips == [True], "the Skip was not submitted"
    assert not app._picking("shadowy_dodge_cell") and app._shadowy_dodge_option_index == -1
    print("✅ test_a_cancelled_shadowy_dodge_stays_put")


# ─────────────────────────────────────────────────────────────────────────────
#  Every arm (M5d.2 – M5d.4)
# ─────────────────────────────────────────────────────────────────────────────

def test_every_wired_arm_projects_and_cancels():
    """Each wired arm, armed on Aria's turn, is posted to Kira with its own kind and title;
    her cancel runs its cancel, which leaves it idle, and the offer comes back. Vitality
    needs a live window, and the jump its own landing set: both are checked on their own (as is
    Shadowy Dodge's cell, which is Vitality's case)."""
    skip = {"vitality_target", "jump_overlay_active", "shadowy_dodge_cell",
            "masterful_shots_cell", "indomitable_teleport_cell"}
    for arm in net_picks.ARMS:
        if arm.name not in net_picks.WIRED or arm.name in skip:
            continue
        app, kira, _ = _aria_turn()
        aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
        app.pending_flurry_atk_idx = aria
        if arm.name == "beguiling":
            app.pending_beguiling_bard = aria
        _arm(app, arm, _armed_value(app, arm, aria, skarn))
        _frame(app)
        pick = _pick(app)
        assert pick is not None, f"{arm.name}: no target prompt"
        assert (pick.owner, pick.kind, pick.title) == (kira.id, arm.kind_for(app),
                                                       arm.title(app)), (
            arm.name, pick.owner, pick.kind, pick.title)
        assert app.prompts.cancel_as(pick.id, kira.id).ok
        assert not arm.armed(app), f"{arm.name}: the cancel left it armed"
        _frame(app)
        assert _offer(app) is not None, f"{arm.name}: the offer did not come back"
    print("✅ test_every_wired_arm_projects_and_cancels")


def test_an_unwired_arm_holds_the_offer():
    """Since M5e.1 the unwired arms are the legendary picks (attack and spell), which are
    NPC-only. While an unwired arm is armed the offer is held back, as in M5b, and no
    target prompt is posted: the DM resolves it."""
    unwired = [a.name for a in net_picks.ARMS if a.name not in net_picks.WIRED]
    assert unwired == ["legendary_target", "legendary_spell", "lair"], unwired
    for name, armed in (("legendary_target", True), ("legendary_spell", "cell")):
        app, kira, _ = _aria_turn()
        app._set_pick(name, armed)
        _frame(app)
        assert _offer(app) is None and _pick(app) is None, (name, app.prompts.live)
    print("✅ test_an_unwired_arm_holds_the_offer")


class _ParkedWindow:
    """`app.combat`, except that a reaction window reads as parked, with `reactor` to
    answer it. Everything else is the real engine."""

    def __init__(self, real, reactor):
        from types import SimpleNamespace
        self._real = real
        self._pd = SimpleNamespace(active=True, ctx=SimpleNamespace(reactor_idx=reactor))

    def pending_decision(self):
        return self._pd

    def __getattr__(self, name):
        return getattr(self._real, name)


def test_a_parked_window_holds_every_pick_but_vitality():
    """While a reaction window is parked, an armed attack waits: its prompt would race the
    reaction. Vitality of the Tree is armed inside that window, so it alone is posted."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    real = app.combat
    app.combat = _ParkedWindow(real, aria)
    try:
        app.pending = pending.Attack("action")
        assert net_picks.wanted(app) is None, "an attack pick was wanted over a parked window"
        app._disarm(pending.Attack)
        app._arm_pick("vitality_target")
        want = net_picks.wanted(app)
        assert want is not None and want[0].name == "vitality_target", want
        assert want[1:] == (aria, kira.id), want
    finally:
        app.combat = real
    print("✅ test_a_parked_window_holds_every_pick_but_vitality")


def test_no_pick_prompt_for_the_dms_token():
    """Brannor is the DM's. An attack armed on his turn is the DM's to click: no prompt is
    posted for anyone."""
    from test_combat_panel import _goto
    app, kira, _ = _aria_turn()
    _goto(app, "Brannor")
    app.pending = pending.Attack("action")
    _frame(app)
    assert _pick(app) is None and _offer(app) is None, app.prompts.live
    print("✅ test_no_pick_prompt_for_the_dms_token")


def test_a_multi_pick_carries_done():
    """Mantle of Inspiration collects recipients one pick at a time. Its prompt carries
    Done, and Done runs the Enter branch: the collection is finalised and the arm is idle."""
    app, kira, _ = _aria_turn()
    app._arm_pick("mantle")
    app.pending_mantle_targets = []
    _frame(app)
    pick = _pick(app)
    assert [o.id for o in pick.options] == [net_picks.DONE_ID], pick.options
    assert app.prompts.submit(pick.id, Response(option=net_picks.DONE_ID), kira.id).ok
    assert not app._picking("mantle")
    assert app.combat_log[0] == "Mantle of Inspiration cancelled (no targets).", app.combat_log[0]
    print("✅ test_a_multi_pick_carries_done")


def test_cells_do_not_leak_positions():
    """With fog down the set is the grid. With fog up it is the explored mask, and moving
    a creature leaves it unchanged: the set says nothing about where anyone stands."""
    app, kira, _ = _aria_turn()
    skarn = _idx(app, "Skarn")
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert len(pick.cells) == app.bm.grid_cols * app.bm.grid_rows, len(pick.cells)
    app.show_fog = True
    _frame(app)
    fogged = _pick(app)
    explored = {(c.col, c.row) for c in app.bm.explored_cells()}
    assert fogged.cells == frozenset(explored), "the fogged set is not the explored mask"
    app.bm.set_agent_position(skarn, rpg.Cell(5, 3))
    assert net_picks.cells(app, net_picks.BY_NAME["attack"], 0) == sorted(explored)
    print("✅ test_cells_do_not_leak_positions")


def test_a_dm_click_takes_over_the_pick():
    """Step 0.6: with Kira's target prompt up, the DM clicks Skarn on the map. The prompt is
    cancelled as the DM (one `takeover` line), the pick stays armed for that click, and the
    click resolves it. Kira's late cell is `not_live`."""
    tmp = tempfile.mkdtemp()
    try:
        app, kira, _ = _aria_turn(tmp)
        skarn = _idx(app, "Skarn")
        _choose(app, kira, "atk_action")
        pick = _until_pick(app, kira)
        new = _record(app)
        post_click(app, cell_center(app, *_pos(app, skarn)))
        late = app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id)
        lines = _log(app)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    assert any("Aria→Skarn" in line for line in new), "the DM's click did not swing"
    assert not late.ok and late.error == "not_live", late
    assert ("takeover", pick.id) in [(l["event"], l["prompt"]) for l in lines], lines
    print("✅ test_a_dm_click_takes_over_the_pick")


def test_a_long_jump_picked_over_the_bus():
    """The jump is not in the chain. Its prompt carries the landing set, a `kind:"cell"`,
    and a cell from it runs the jump; a cell outside it is refused on the wire."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    _choose(app, kira, "long_jump")
    _frame(app)
    pick = _pick(app)
    assert pick is not None and pick.kind == "cell", pick
    land = {(c.col, c.row) for c in app.jump_reachable_cells}
    assert pick.cells == frozenset(land), "the prompt is not the landing set"
    assert land, "Aria can jump nowhere"
    outside = next((c, r) for r in range(app.bm.grid_rows) for c in range(app.bm.grid_cols)
                   if (c, r) not in land)
    bad = app.prompts.submit(pick.id, Response(cell=outside), kira.id)
    assert not bad.ok and bad.error == "bad_option", bad
    dest = sorted(land)[0]
    assert app.prompts.submit(pick.id, Response(cell=dest), kira.id).ok
    assert _pos(app, aria) == dest, (_pos(app, aria), dest)
    print("✅ test_a_long_jump_picked_over_the_bus")


def test_lay_on_hands_on_a_full_hp_creature_keeps_the_pick():
    """A creature at full HP is refused the way an empty square is: nothing is spent, the
    pick stays armed and Kira is asked again. A hurt creature then takes the heal. (Found
    in the M5d manual pass: the full-HP tap used to disarm the pick silently.)"""
    app, kira, _ = _aria_turn()
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    s = _make(app, aria, rpg.CharacterClass.Paladin, 3)
    pool = s.get_resource("Lay on Hands").current
    _frame(app)
    _choose(app, kira, "lay_on_hands")
    pick = _until_pick(app, kira)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    assert app._picking("lay_on_hands"), "a full-HP target disarmed the pick"
    assert not app.action_used
    assert app.combat.get_agent_stats(app.bm, aria).get_resource("Lay on Hands").current == pool
    _frame(app)
    again = _pick(app)
    assert again is not None and again.id != pick.id, "Kira was not asked again"
    t = app.combat.get_agent_stats(app.bm, skarn)
    t.hp_cur = t.hp_max - 5
    app.combat.set_agent_stats(app.bm, skarn, t)
    assert app.prompts.submit(again.id, Response(cell=_pos(app, skarn)), kira.id).ok
    assert not app._picking("lay_on_hands") and app.action_used
    t = app.combat.get_agent_stats(app.bm, skarn)
    assert t.hp_cur == t.hp_max, (t.hp_cur, t.hp_max)
    print("✅ test_lay_on_hands_on_a_full_hp_creature_keeps_the_pick")


def test_rally_picked_over_the_bus():
    """Battle Master Rally, from the offer: the maneuver prompt, then a creature. The die is
    spent, the Bonus Action is used, and the creature has temporary HP."""
    app, kira, _ = _aria_turn()
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    _make(app, aria, rpg.CharacterClass.Fighter, 3,
          fighter_subclass=rpg.FighterSubclass.BattleMaster)
    dice = _res(app, aria, "Superiority Dice")
    _frame(app)
    _choose(app, kira, "bm_maneuver")
    pick = _until_pick(app, kira)
    assert pick.title == "Rally: choose a creature", pick.title
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    assert app._pick_data("rally") is None and app.bonus_used
    assert app.combat.get_agent_stats(app.bm, skarn).temp_hp > 0
    assert _res(app, aria, "Superiority Dice") == dice - 1
    print("✅ test_rally_picked_over_the_bus")


def _maneuver_out_of_reach(option, flag, beyond):
    """Arm a maneuver (option `option` of the maneuver prompt), move Skarn more than
    `beyond` cells away, tap him. Returns (app, kira, pick, dice before)."""
    app, kira, _ = _aria_turn()
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    _make(app, aria, rpg.CharacterClass.Fighter, 3,
          fighter_subclass=rpg.FighterSubclass.BattleMaster)
    dice = _res(app, aria, "Superiority Dice")
    app.bm.set_agent_position(skarn, rpg.Cell(*_free_cell(app, aria, 12, beyond=beyond)))
    _frame(app)
    _choose(app, kira, "bm_maneuver")
    pick = _until_pick(app, kira, first=option)
    assert app._pick_data(flag) is not None
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    return app, kira, pick, dice


def test_rally_out_of_range_keeps_the_pick():
    """A creature beyond 30 ft is refused the way an empty square is: nothing is spent,
    the pick stays armed and Kira is asked again (the Lay on Hands 7(a) pattern)."""
    app, kira, pick, dice = _maneuver_out_of_reach(0, "rally", 6)
    assert app._pick_data("rally") is not None, "a far creature disarmed Rally"
    assert not app.bonus_used and _res(app, _idx(app, "Aria"), "Superiority Dice") == dice
    _frame(app)
    again = _pick(app)
    assert again is not None and again.id != pick.id, "Kira was not asked again"
    print("✅ test_rally_out_of_range_keeps_the_pick")


def test_feint_out_of_reach_keeps_the_pick():
    """The same for Feinting Attack, whose reach is 5 ft."""
    app, kira, pick, dice = _maneuver_out_of_reach(1, "feint", 1)
    assert app._pick_data("feint") is not None, "a far creature disarmed Feinting Attack"
    assert not app.bonus_used and _res(app, _idx(app, "Aria"), "Superiority Dice") == dice
    _frame(app)
    again = _pick(app)
    assert again is not None and again.id != pick.id, "Kira was not asked again"
    print("✅ test_feint_out_of_reach_keeps_the_pick")


def test_dash_after_an_unswung_attack_undoes_the_arm():
    """The arm-then-Dash question, on the DM console. Skarn is the DM's, so no prompt is
    involved. Attack arms the pick and seeds the sequence with the Action still unspent;
    Dash then spends the Action. Nothing has swung, so nothing of the attack may survive:
    no armed pick, no swings owed, and no Attack row on the menu."""
    from test_combat_panel import _goto
    app, _, _ = _aria_turn()
    _goto(app, "Skarn")
    _frame(app)
    assert app.perform("atk_action", DM_PRINCIPAL_ID), "Attack was refused"
    weapon = app.prompts.live          # Greataxe or a fist: the DM picks the axe
    assert app.prompts.submit(weapon.id, Response(option=weapon.options[0].id),
                              DM_PRINCIPAL_ID).ok
    _frame(app)
    armed = _attack_fields(app)
    assert app._armed_slot(pending.Attack) == "action", armed
    assert app.perform("dash", DM_PRINCIPAL_ID), "Dash was refused"
    _frame(app)
    after = _attack_fields(app)
    assert app.action_used, after
    assert (app._armed_slot(pending.Attack), app.attack_seq.remaining, app.attack_seq.slot) \
        == ("", 0, ""), f"armed {armed}, after the Dash {after}"
    atk = app._action_menu.get("atk_action")
    assert atk is None or not atk.enabled, "Attack is still on offer after the Dash"
    print("✅ test_dash_after_an_unswung_attack_undoes_the_arm")


def test_a_bite_after_an_unswung_attack_is_one_of_its_swings():
    """Bite (grappled) swings inside its own handler, as part of the Attack action but not
    one of its swings ("makes two attacks and uses Bite"), so it neither abandons the Attack
    nor spends a swing: Aria (Fighter 5, DM-run here, no seats) still owes both swings."""
    from test_action_menu import _app
    from test_combat_panel import _goto, _set_conditions, _weapon
    app = _app()
    aria, skarn = _goto(app, "Aria"), _idx(app, "Skarn")
    bite = _weapon(app, "Longsword")
    bite.auto_use_when_grappling = True
    app.combat.set_agent_weapons(app.bm, aria, [bite])
    _set_conditions(app, skarn, grappled=True, grappler_idx=aria)
    _frame(app)
    assert app.perform("atk_action", DM_PRINCIPAL_ID), "Attack was refused"
    weapon = app.prompts.live
    if weapon is not None and weapon.is_live:
        assert app.prompts.submit(weapon.id, Response(option=weapon.options[0].id),
                                  DM_PRINCIPAL_ID).ok
    _frame(app)
    assert app._armed_slot(pending.Attack) == "action" and app.attack_seq.remaining == 2, _attack_fields(app)
    assert app.perform("bite_grappled", DM_PRINCIPAL_ID), "the Bite was refused"
    assert app.action_used
    assert (app.attack_seq.remaining, app.attack_seq.slot) == (2, "action"), _attack_fields(app)
    _frame(app)
    assert not app.perform("bite_grappled", DM_PRINCIPAL_ID), "a second Bite in one turn"
    print("✅ test_a_bite_after_an_unswung_attack_is_one_of_its_swings")


def test_a_vampire_makes_its_attacks_and_bites_a_charmed_victim():
    """Strahd's block: num_attacks 3 = recipe [[0,2],[1,1]] (two strikes + Bite). The DM's
    Attack action is the two strikes; the Bite is extra, on a creature he has Charmed, and it
    stays on offer once after the last strike. Bite first, then both strikes."""
    from test_action_menu import _app
    from test_combat_panel import _goto, _set_conditions, _weapon
    app = _app()
    aria, skarn = _goto(app, "Aria"), _idx(app, "Skarn")
    strike = _weapon(app, "Longsword")
    bite = _weapon(app, "Longsword")
    bite.name = "Bite"
    bite.auto_use_when_grappling = True
    app.combat.set_agent_weapons(app.bm, aria, [strike, bite])
    st = app.combat.get_agent_stats(app.bm, aria)
    st.num_attacks = 3
    st.multiattack = [(0, 2), (1, 1)]
    app.combat.set_agent_stats(app.bm, aria, st)
    _set_conditions(app, skarn, charmed=True, charmed_by=aria)
    _frame(app)
    assert app.combat.pending_auto_grapple_strike(app.bm, aria) == (1, skarn), \
        "a Charmed creature is not a Bite victim"
    assert app.perform("bite_grappled", DM_PRINCIPAL_ID), "the Bite was refused"
    assert (app.attack_seq.remaining, app.attack_seq.slot) == (2, "action"), _attack_fields(app)
    _frame(app)
    assert app.perform("atk_action", DM_PRINCIPAL_ID), "Attack was refused after the Bite"
    _frame(app)
    # The Bite is not one of the Attack action's weapon choices.
    live = app.prompts.live
    labels = [o.label for o in live.options] if live is not None and live.is_live else []
    assert "Bite" not in labels and "Longsword" in labels, labels
    print("✅ test_a_vampire_makes_its_attacks_and_bites_a_charmed_victim")


def test_attack_after_a_dash_is_refused():
    """The other order: Dash spends the Action at once, so the Attack row is gone and a
    stale click on it is refused."""
    from test_combat_panel import _goto
    app, _, _ = _aria_turn()
    _goto(app, "Skarn")
    _frame(app)
    assert app.perform("dash", DM_PRINCIPAL_ID), "Dash was refused"
    _frame(app)
    atk = app._action_menu.get("atk_action")
    assert atk is None or not atk.enabled, "Attack is on offer after the Dash"
    assert not app.perform("atk_action", DM_PRINCIPAL_ID), "Attack ran after the Dash"
    assert (app._armed_slot(pending.Attack), app.attack_seq.remaining) == ("", 0), _attack_fields(app)
    print("✅ test_attack_after_a_dash_is_refused")


def test_feint_on_yourself_keeps_the_pick():
    """Feinting Attack on the fighter's own token is refused, not silently dropped."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    _make(app, aria, rpg.CharacterClass.Fighter, 3,
          fighter_subclass=rpg.FighterSubclass.BattleMaster)
    _frame(app)
    _choose(app, kira, "bm_maneuver")
    pick = _until_pick(app, kira, first=1)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, aria)), kira.id).ok
    assert app._pick_data("feint") == aria and not app.bonus_used
    print("✅ test_feint_on_yourself_keeps_the_pick")


def test_a_player_cancels_then_dashes():
    """Kira alone cannot reach Dash while her attack pick is up: the offer is gated. Her
    Cancel undoes the arm from the snapshot, so a Dash after it leaves no attack behind."""
    app, kira, _ = _aria_turn()
    _choose(app, kira, "atk_action")
    pick = _until_pick(app, kira)
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    _frame(app)
    _choose(app, kira, "dash")
    _frame(app)
    assert app.action_used
    assert (app._armed_slot(pending.Attack), app.attack_seq.remaining, app.attack_seq.slot) \
        == ("", 0, ""), _attack_fields(app)
    offer = _offer(app)
    assert offer is None or not any(o.id == "atk_action" and o.enabled
                                    for o in offer.options), offer.options
    print("✅ test_a_player_cancels_then_dashes")


def test_a_dm_takeover_then_dash_leaves_no_attack():
    """The DM takes Kira's attack pick over from the panel (which leaves the arm armed for
    the DM's click) and clicks Dash instead. That is the DM-console state above, on a
    player's token: Kira's next offer must not carry an enabled Attack."""
    app, kira, _ = _aria_turn()
    _choose(app, kira, "atk_action")
    _until_pick(app, kira)
    net_offer.take_over(app)
    assert app.perform("dash", DM_PRINCIPAL_ID), "Dash was refused"
    _frame(app)
    assert (app._armed_slot(pending.Attack), app.attack_seq.remaining, app.attack_seq.slot) \
        == ("", 0, ""), _attack_fields(app)
    offer = _offer(app)
    assert offer is None or not any(o.id == "atk_action" and o.enabled
                                    for o in offer.options), (
        "Kira's offer carries an enabled Attack", app.prompts.live)
    print("✅ test_a_dm_takeover_then_dash_leaves_no_attack")


# ─────────────────────────────────────────────────────────────────────────────
#  M5e.0 — the summon arm (F-M5e-4) and Attack → Spell (F-M5e-5)
# ─────────────────────────────────────────────────────────────────────────────

def _summon_beast(app, caster):
    """Give `caster` Summon Beast and a 2nd-level slot, and start the cast through
    `_activate_spell`, the menu's own entry point. That arms the summon and posts the
    form menu, owned by the caster's controller. Returns the form prompt."""
    from test_combat_panel import _spell
    app.combat.set_agent_spells(app.bm, caster, [_spell(app, "Summon Beast")])
    spells = app.combat.get_agent_spells(app.bm, caster)
    stats = app.combat.get_agent_stats(app.bm, caster)
    app._activate_spell("action", 0, 2, caster, spells, stats)
    form = app.prompts.live
    assert form is not None and form.is_live and "choose a form" in form.title, form
    return form


def test_a_summon_does_not_outlive_its_turn():
    """F-M5e-4.1: an unplaced summon is a pick like any other, so the turn boundary clears
    it. Left armed, the next combatant's click would spawn it, with them as the caster."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    form = _summon_beast(app, aria)
    assert app.prompts.submit(form.id, Response(option=form.options[0].id), kira.id).ok
    assert app._armed_slot(pending.Summon) == "action" and app.pending.monster, app.pending
    app._advance_turn()
    _frame(app)
    assert app._armed(pending.Summon) is None, app.pending
    print("✅ test_a_summon_does_not_outlive_its_turn")


def test_an_armed_summon_holds_the_offer():
    """F-M5e-4.2: while Aria's summon waits for a cell, Kira is not offered her turn as if
    nothing were pending. Until M5e.1 wires it, the DM places it, as for any unwired arm."""
    app, kira, _ = _aria_turn()
    form = _summon_beast(app, _idx(app, "Aria"))
    assert app.prompts.submit(form.id, Response(option=form.options[0].id), kira.id).ok
    _frame(app)
    assert app._target_pick_armed()
    assert _offer(app) is None, app.prompts.live
    print("✅ test_an_armed_summon_holds_the_offer")


def test_a_cancelled_summon_form_disarms():
    """F-M5e-4.3: the summon arms before its form menu. Cancelling the menu used to leave it
    armed with no creature, swallowing every map click."""
    app, kira, _ = _aria_turn()
    form = _summon_beast(app, _idx(app, "Aria"))
    assert app.prompts.cancel_as(form.id, kira.id).ok
    assert app._armed_slot(pending.Summon) == "", app._armed_slot(pending.Summon)
    assert not app.resolve_pick(rpg.Cell(*_pos(app, _idx(app, "Aria")))), \
        "a map click is still swallowed"
    _frame(app)
    assert _offer(app) is not None, app.prompts.live
    print("✅ test_a_cancelled_summon_form_disarms")


def _skarn_attack_armed(app):
    """Skarn (the DM's) with Fire Bolt and an Attack chosen and not yet swung."""
    from test_combat_panel import _goto, _spell
    skarn = _goto(app, "Skarn")
    app.combat.set_agent_spells(app.bm, skarn, [_spell(app, "Fire Bolt")])
    _frame(app)
    assert app.perform("atk_action", DM_PRINCIPAL_ID), "Attack was refused"
    weapon = app.prompts.live
    if weapon is not None and weapon.is_live:
        assert app.prompts.submit(weapon.id, Response(option=weapon.options[0].id),
                                  DM_PRINCIPAL_ID).ok
    _frame(app)
    assert (app._armed_slot(pending.Attack), app.action_used) == ("action", False), _attack_fields(app)
    return skarn


def test_a_spell_after_an_unswung_attack_undoes_the_arm():
    """F-M5e-5, on the DM console. Cast a Spell while an Attack is chosen and unswung used to
    arm the spell beside the attack, and the attack is first in the chain, so the "spell"
    click swung the weapon. Choosing the spell abandons the Attack, as Dash does (D3)."""
    app, _, _ = _aria_turn()
    _skarn_attack_armed(app)
    assert app.perform("spell_action", DM_PRINCIPAL_ID), "Cast a Spell was refused"
    _frame(app)
    assert (app._armed_slot(pending.Attack), app.attack_seq.remaining, app.attack_seq.slot) \
        == ("", 0, ""), _attack_fields(app)
    assert app._armed_slot(pending.Spell) == "action", app._armed_slot(pending.Spell)
    print("✅ test_a_spell_after_an_unswung_attack_undoes_the_arm")


def test_a_cancelled_spell_after_an_unswung_attack_leaves_the_attack_open():
    """The undo restores the state from before the Attack, so cancelling the spell lands on a
    clean turn with Attack still on offer: nothing was swung and nothing was spent."""
    app, _, _ = _aria_turn()
    _skarn_attack_armed(app)
    assert app.perform("spell_action", DM_PRINCIPAL_ID)
    _esc(app)                      # the spell arm's cancel is M5e.1's; Esc is the console's
    _frame(app)
    assert (app._armed_slot(pending.Spell), app._armed_slot(pending.Attack), app.attack_seq.remaining,
            app.action_used) == ("", "", 0, False), _attack_fields(app)
    atk = app._action_menu.get("atk_action")
    assert atk is not None and atk.enabled, "Attack is gone after a cancelled spell"
    print("✅ test_a_cancelled_spell_after_an_unswung_attack_leaves_the_attack_open")


def test_misty_escape_picked_over_the_bus():
    """Archfey Misty Escape spends the Reaction, not the Bonus Action. A cell beyond 30 ft
    keeps the pick and asks again; a near one teleports Aria and brings the offer back."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    _make(app, aria, rpg.CharacterClass.Warlock, 6,
          warlock_subclass=rpg.WarlockSubclass.Archfey)
    steps = _res(app, aria, "Steps of the Fey")
    assert steps > 0
    _frame(app)
    _choose(app, kira, "misty_escape")
    pick = _until_pick(app, kira)
    far = _free_cell(app, aria, 12, beyond=6)
    assert app.prompts.submit(pick.id, Response(cell=far), kira.id).ok
    assert app._picking("misty_escape"), "a far cell disarmed the pick"
    _frame(app)
    again = _pick(app)
    assert again is not None and again.id != pick.id, "Kira was not asked again"
    dest = _free_cell(app, aria, 6)
    assert app.prompts.submit(again.id, Response(cell=dest), kira.id).ok
    assert _pos(app, aria) == dest, (_pos(app, aria), dest)
    assert not app._picking("misty_escape")
    assert app.combat.get_agent_conditions(app.bm, aria).reaction_used
    assert _res(app, aria, "Steps of the Fey") == steps - 1
    assert not app.bonus_used, "Misty Escape spent the Bonus Action"
    _frame(app)
    assert _offer(app) is not None, "the offer did not come back"
    print("✅ test_misty_escape_picked_over_the_bus")


def test_shadow_step_picked_over_the_bus():
    """Shadow Step at Monk 11, so the dim-light gate of level 6 does not apply on this lit
    map. Kira's own cell cancels and spends nothing, like the Cancel button; a free cell
    then teleports her and spends the Bonus Action."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    _make(app, aria, rpg.CharacterClass.Monk, 11,
          monk_subclass=rpg.MonkSubclass.WarriorOfShadow)
    _frame(app)
    _choose(app, kira, "shadow_step")
    pick = _until_pick(app, kira)
    new = _record(app)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, aria)), kira.id).ok
    assert not app._picking("shadow_step") and not app.bonus_used
    assert "Shadow Step cancelled." in new, new
    _frame(app)
    _choose(app, kira, "shadow_step")
    pick = _until_pick(app, kira)
    dest = _free_cell(app, aria, 6)
    assert app.prompts.submit(pick.id, Response(cell=dest), kira.id).ok
    assert _pos(app, aria) == dest, (_pos(app, aria), dest)
    assert not app._picking("shadow_step") and app.bonus_used
    print("✅ test_shadow_step_picked_over_the_bus")


def test_elemental_burst_picked_over_the_bus():
    """Elemental Burst: the element picker (a `render="picker"` prompt) takes an option id
    over the bus, then the center cell. 2 Focus and the Action are spent, Skarn inside
    the sphere is hit or saves, and the arm is idle."""
    app, kira, _ = _aria_turn()
    aria, skarn = _idx(app, "Aria"), _idx(app, "Skarn")
    _make(app, aria, rpg.CharacterClass.Monk, 6,
          monk_subclass=rpg.MonkSubclass.WarriorOfFourElements)
    focus = _res(app, aria, "Focus Points")
    assert focus >= 2, focus
    _frame(app)
    _choose(app, kira, "elemental_burst")
    pick = _until_pick(app, kira)
    assert app._pick_data("elemental_burst") >= 0
    new = _record(app)
    assert app.prompts.submit(pick.id, Response(cell=_pos(app, skarn)), kira.id).ok
    assert app._pick_data("elemental_burst") == -1 and app.action_used
    assert _res(app, aria, "Focus Points") == focus - 2
    assert any("Skarn" in line for line in new), new
    print("✅ test_elemental_burst_picked_over_the_bus")


def test_invoke_duplicity_at_17_picked_over_the_bus():
    """Improved Duplicity places up to four. Before the first placement there is no Done,
    and a cancel spends nothing. The first placement spends Channel Divinity and the Bonus
    Action, and the re-posted pick then carries Done; a second placement spends nothing
    more, and Done ends the activation with two duplicates."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    _make(app, aria, rpg.CharacterClass.Cleric, 17,
          cleric_subclass=rpg.ClericSubclass.TrickeryDomain)
    cd = _res(app, aria, "Channel Divinity")
    assert cd > 0
    _frame(app)
    _choose(app, kira, "invoke_duplicity")
    pick = _until_pick(app, kira)
    assert net_picks.DONE_ID not in [o.id for o in pick.options], pick.options
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert not app._picking("invoke_duplicity")
    assert _res(app, aria, "Channel Divinity") == cd and not app.bonus_used
    _frame(app)
    _choose(app, kira, "invoke_duplicity")
    pick = _until_pick(app, kira)
    assert app.prompts.submit(pick.id, Response(cell=_free_cell(app, aria, 2)), kira.id).ok
    assert _res(app, aria, "Channel Divinity") == cd - 1 and app.bonus_used
    assert len(app._my_duplicates(aria)) == 1
    _frame(app)
    second = _pick(app)
    assert second is not None and second.id != pick.id
    assert second.title == pick.title, (second.title, pick.title)
    assert net_picks.DONE_ID in [o.id for o in second.options], second.options
    assert app.prompts.submit(second.id, Response(cell=_free_cell(app, aria, 2)), kira.id).ok
    assert _res(app, aria, "Channel Divinity") == cd - 1, "the second placement spent again"
    assert len(app._my_duplicates(aria)) == 2
    _frame(app)
    third = _pick(app)
    assert app.prompts.submit(third.id, Response(option=net_picks.DONE_ID), kira.id).ok
    assert not app._picking("invoke_duplicity")
    assert len(app._my_duplicates(aria)) == 2
    _frame(app)
    assert _offer(app) is not None, "the offer did not come back"
    print("✅ test_invoke_duplicity_at_17_picked_over_the_bus")


def test_arcane_charge_picked_over_the_bus():
    """EK 15 has attacked; Action Surge gives the Action back and arms Arcane Charge. A
    cell beyond 30 ft keeps the pick, a near one teleports Aria, and the offer comes back
    with Attack enabled: the surge's fresh Action survives the pick."""
    app, kira, _ = _aria_turn()
    aria = _idx(app, "Aria")
    _make(app, aria, rpg.CharacterClass.Fighter, 15,
          fighter_subclass=rpg.FighterSubclass.EldritchKnight)
    surges = _res(app, aria, "Action Surge")
    app.action_used = True
    _frame(app)
    _choose(app, kira, "action_surge")
    pick = _until_pick(app, kira)
    assert pick.title.startswith("Arcane Charge: "), pick.title
    assert _res(app, aria, "Action Surge") == surges - 1 and not app.action_used
    far = _free_cell(app, aria, 12, beyond=6)
    assert app.prompts.submit(pick.id, Response(cell=far), kira.id).ok
    assert app._picking("arcane_charge"), "a far cell disarmed the pick"
    _frame(app)
    again = _pick(app)
    assert again is not None and again.id != pick.id, "Kira was not asked again"
    dest = _free_cell(app, aria, 6)
    assert app.prompts.submit(again.id, Response(cell=dest), kira.id).ok
    assert _pos(app, aria) == dest and not app._picking("arcane_charge")
    _frame(app)
    offer = _offer(app)
    assert offer is not None, "the offer did not come back"
    assert any(o.id == "atk_action" and o.enabled for o in offer.options), offer.options
    print("✅ test_arcane_charge_picked_over_the_bus")


# ─────────────────────────────────────────────────────────────────────────────
#  M5e.1 — the spell pipeline (E-1, E-2, E-3, E-7)
# ─────────────────────────────────────────────────────────────────────────────

def _caster(app, cls, level, spells, **subclass):
    """Re-class Aria with `_make`, fill her spell slots (`_make` sets the maximum, not
    what remains), give her exactly `spells`, and draw a frame so the offer is rebuilt."""
    from test_combat_panel import _spell
    aria = _idx(app, "Aria")
    s = _make(app, aria, cls, level, **subclass)
    s.restore_spell_slots()
    app.combat.set_agent_stats(app.bm, aria, s)
    app.combat.set_agent_spells(app.bm, aria, [_spell(app, n) for n in spells])
    _frame(app)
    return aria


def _slots(app, idx, level):
    return app.combat.get_agent_stats(app.bm, idx).spell_slots_remaining[level - 1]


def _answer(app, who, title_part, option=0):
    """Answer the live prompt, which must be `who`'s and name `title_part`, with its
    `option`-th enabled option. Returns it."""
    _frame(app)
    live = app.prompts.live
    assert live is not None and live.is_live, "nothing is asking anything"
    assert title_part in live.title and live.owner == who.id, (live.title, live.owner)
    enabled = [o for o in live.options if o.enabled]
    assert app.prompts.submit(live.id, Response(option=enabled[option].id), who.id).ok
    return live


def _tap(app, who, cell):
    pick = _pick(app)
    assert pick is not None, app.prompts.live
    res = app.prompts.submit(pick.id, Response(cell=cell), who.id)
    assert res.ok, res
    _frame(app)


def _cast_here(app, who):
    """Answer the area spell's confirm (M5e E-8) with Cast here. Returns the confirm."""
    confirm = _pick(app)
    assert confirm is not None and confirm.kind == net_picks.CONFIRM, app.prompts.live
    assert app.prompts.submit(confirm.id, Response(option=net_picks.CAST_ID), who.id).ok
    _frame(app)
    return confirm


def test_a_single_target_spell_picked_over_the_bus():
    """Fire Bolt: `spell_action` is offered enabled, the pick is a `target` named for the
    spell, and Skarn's square casts it and spends the Action."""
    app, kira, _ = _aria_turn()
    _caster(app, rpg.CharacterClass.Wizard, 5, ["Fire Bolt"])
    skarn = _idx(app, "Skarn")
    assert any(o.id == "spell_action" and o.enabled for o in _offer(app).options)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("target", "Fire Bolt: choose a target"), pick
    assert net_picks.spell_shape(app) == net_picks.SINGLE
    new = _record(app)
    _tap(app, kira, _pos(app, skarn))
    assert app._armed_slot(pending.Spell) == "" and app.action_used, app._armed_slot(pending.Spell)
    assert any("Fire Bolt" in line for line in new), new
    assert _offer(app) is not None, "the offer did not come back"
    print("✅ test_a_single_target_spell_picked_over_the_bus")


def test_a_multi_target_spell_counts_its_picks():
    """Magic Missile at 1st collects three darts. Each re-posted pick counts ("1 of 3", …),
    and the third casts it, spending one 1st-level slot."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Magic Missile"])
    skarn = _idx(app, "Skarn")
    before = _slots(app, aria, 1)
    _choose(app, kira, "spell_action")
    for k in (1, 2, 3):
        pick = _until_pick(app, kira)
        assert (pick.kind, pick.title) == ("target", f"Magic Missile: choose a target ({k} of 3)"), \
            pick.title
        _tap(app, kira, _pos(app, skarn))
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 1) == before - 1
    print("✅ test_a_multi_target_spell_counts_its_picks")


def test_a_multi_target_spell_finishes_early_from_the_phone():
    """Bless at 1st takes up to three targets. The first pick offers no Done; after one
    target the pick carries Done, and Done casts on that one, spending the slot."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 5, ["Bless"])
    before = _slots(app, aria, 1)
    _choose(app, kira, "spell_action")
    first = _until_pick(app, kira)
    assert net_picks.DONE_ID not in [o.id for o in first.options], first.options
    _tap(app, kira, _pos(app, aria))
    second = _until_pick(app, kira)
    assert second.title == "Bless: choose a target (2 of 3)", second.title
    assert net_picks.DONE_ID in [o.id for o in second.options], second.options
    assert app.prompts.submit(second.id, Response(option=net_picks.DONE_ID), kira.id).ok
    _frame(app)
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 1) == before - 1
    print("✅ test_a_multi_target_spell_finishes_early_from_the_phone")


def test_a_multi_target_spell_finishes_early_from_the_dm_console():
    """The DM's Enter (`_finish_multi_target_spell`) casts on the targets so far; with none
    picked it does nothing and the spell stays armed."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 5, ["Bless"])
    before = _slots(app, aria, 1)
    _choose(app, kira, "spell_action")
    _until_pick(app, kira)
    app._finish_multi_target_spell()
    assert app._armed_slot(pending.Spell) != "", "Enter with no targets cast the spell"
    app.resolve_pick(rpg.Cell(*_pos(app, aria)))
    app._finish_multi_target_spell()
    _frame(app)
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 1) == before - 1
    print("✅ test_a_multi_target_spell_finishes_early_from_the_dm_console")


def test_an_area_spell_is_a_cell_pick():
    """Fireball: the pick is a `cell` (mutant: the spell arm's kind fixed at `target`), and
    the tap on a square, not a creature, aims it; Cast here casts it."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Fireball"])
    before = _slots(app, aria, 3)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Fireball: choose the center"), pick
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    _cast_here(app, kira)
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 3) == before - 1
    print("✅ test_an_area_spell_is_a_cell_pick")


# ─────────────────────────────────────────────────────────────────────────────
#  M5e.4 — aim, then confirm (E-8)
# ─────────────────────────────────────────────────────────────────────────────

def _fireball_aimed(app, kira, center=None):
    """Arm Fireball for Kira and tap `center` (Skarn's square by default). Returns
    `(aria, center, confirm)`."""
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Fireball"])
    _choose(app, kira, "spell_action")
    _until_pick(app, kira)
    center = center or _pos(app, _idx(app, "Skarn"))
    _tap(app, kira, center)
    return aria, center, _pick(app)


def test_an_area_tap_aims_and_asks_to_confirm():
    """A tap on Fireball's center spends nothing and casts nothing. The same slot then
    holds a `confirm` choice, Cast here / Re-aim, owned by Kira and parented to the offer,
    and her view carries the template as `you.aoe`, exactly the hover preview's cells.
    Re-aim goes back to the cell pick with no overlay; a second tap and Cast here cast
    it once, and the overlay is gone."""
    app, kira, wen = _aria_turn()
    aria, center, confirm = _fireball_aimed(app, kira)
    three = _slots(app, aria, 3)
    assert app._armed_slot(pending.Spell) and not app.action_used and _slots(app, aria, 3) == three
    assert confirm is not None, app.prompts.live
    assert (confirm.kind, confirm.expects, confirm.title, confirm.owner, confirm.render) == \
        ("confirm", "choice", "Fireball: cast here?", kira.id, net_picks.PICK_RENDER), confirm
    assert [(o.id, o.label) for o in confirm.options] == \
        [("cast", "Cast here"), ("reaim", "Re-aim")], confirm.options
    assert confirm.parent_id is not None and confirm.cells is None
    sp = app._pending_spell()
    want = sorted((c.col, c.row) for c in app._area_template(aria, sp, rpg.Cell(*center)))
    assert center in want and len(want) > 1, want
    assert sorted(confirm.aoe) == want, "the confirm is not the hover preview's template"
    you = net_view.build_view(app, kira)["you"]
    assert you["prompt_id"] == confirm.id and you["aoe"] == [list(p) for p in want], you
    assert "aoe" not in net_view.build_view(app, wen)["you"], "the overlay reached Wen"
    assert "aoe" not in confirm.to_wire(), "the template rode on the prompt envelope"

    assert app.prompts.submit(confirm.id, Response(option=net_picks.REAIM_ID), kira.id).ok
    _frame(app)
    pick = _pick(app)
    assert (pick.kind, pick.title) == ("cell", "Fireball: choose the center"), pick
    assert "aoe" not in net_view.build_view(app, kira)["you"]
    assert app._armed_slot(pending.Spell) and _slots(app, aria, 3) == three

    _tap(app, kira, center)
    _cast_here(app, kira)
    assert app._armed_slot(pending.Spell) == "" and app.action_used and _slots(app, aria, 3) == three - 1
    assert app._aoe_aim is None and "aoe" not in net_view.build_view(app, kira)["you"]
    assert _offer(app) is not None, app.prompts.live
    print("✅ test_an_area_tap_aims_and_asks_to_confirm")


def test_a_cancelled_confirm_cancels_the_cast():
    """Kira's Cancel on the confirm is the spell's Cancel, and so is the DM's Esc: nothing
    is spent, nothing is armed or aimed, and Cast a Spell is back on the offer."""
    for remote in (True, False):
        app, kira, _ = _aria_turn()
        aria, _, confirm = _fireball_aimed(app, kira)
        three = _slots(app, aria, 3)
        if remote:
            assert app.prompts.cancel_as(confirm.id, kira.id).ok
        else:
            _esc(app)
        _frame(app)
        assert (app._armed_slot(pending.Spell), app._aoe_aim, app.action_used) == ("", None, False), \
            (remote, app._armed_slot(pending.Spell), app._aoe_aim)
        assert _slots(app, aria, 3) == three
        offer = _offer(app)
        assert offer is not None and any(o.id == "spell_action" and o.enabled
                                         for o in offer.options), app.prompts.live
    print("✅ test_a_cancelled_confirm_cancels_the_cast")


def test_a_dm_click_during_the_confirm_casts_where_the_dm_clicked():
    """Step 0.6 holds for the confirm: the DM's map click takes the turn over, the aim is
    dropped, and the click resolves the spell at the DM's square. Kira's late Cast here
    is `not_live`."""
    app, kira, _ = _aria_turn()
    aria, center, confirm = _fireball_aimed(app, kira)
    three = _slots(app, aria, 3)
    elsewhere = _free_cell(app, aria, 6, beyond=3)
    assert elsewhere != center
    seen = []
    real = app._resolve_spell_cast_aoe
    app._resolve_spell_cast_aoe = lambda cell: (seen.append((cell.col, cell.row)), real(cell))
    post_click(app, cell_center(app, *elsewhere))
    late = app.prompts.submit(confirm.id, Response(option=net_picks.CAST_ID), kira.id)
    assert not late.ok and late.error == "not_live", late
    assert seen == [elsewhere], seen
    assert app._armed_slot(pending.Spell) == "" and app._aoe_aim is None
    assert _slots(app, aria, 3) == three - 1
    print("✅ test_a_dm_click_during_the_confirm_casts_where_the_dm_clicked")


def test_the_aoe_is_cut_to_the_explored_mask():
    """E-8, the eighth mutant of E-10: with fog up, `you.aoe` holds only explored cells, even
    where the template runs on into the fog. The cast itself is not cut."""
    app, kira, _ = _aria_turn()
    cols, rows = int(app.bm.grid_cols), int(app.bm.grid_rows)
    center = _pos(app, _idx(app, "Skarn"))
    explored = {(c, r) for c in range(cols) for r in range(rows) if r <= center[1]}
    app.bm.set_explored_cells([rpg.Cell(c, r) for c, r in explored])
    app.show_fog = True
    assert app._fog_active()
    aria, _, confirm = _fireball_aimed(app, kira, center)
    sp = app._pending_spell()
    full = {(c.col, c.row) for c in app._area_template(aria, sp, rpg.Cell(*center))}
    assert full - explored, "the template no longer reaches into the fog"
    aoe = net_view.build_view(app, kira)["you"]["aoe"]
    assert aoe and {tuple(p) for p in aoe} == full & explored, aoe
    print("✅ test_the_aoe_is_cut_to_the_explored_mask")


def test_a_wall_takes_two_picks_and_cancel_clears_the_anchor():
    """Wall of Fire: start point, then end point. Kira's Cancel on the end point clears the
    anchor and keeps the cast (mutant: the wall cancel disarming), and two more taps cast it."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 7, ["Wall of Fire"])
    before = _slots(app, aria, 4)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Wall of Fire: choose the start point"), pick
    start = _free_cell(app, aria, 4, beyond=1)
    _tap(app, kira, start)
    pick = _pick(app)
    assert pick.title == "Wall of Fire: choose the end point", pick.title
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert app._armed_slot(pending.Spell) and app.spell_anchor_cell is None, \
        (app._armed_slot(pending.Spell), app.spell_anchor_cell)
    _frame(app)
    assert _pick(app).title == "Wall of Fire: choose the start point", _pick(app).title
    _tap(app, kira, start)
    _tap(app, kira, (start[0], start[1] + 2))
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 4) == before - 1
    print("✅ test_a_wall_takes_two_picks_and_cancel_clears_the_anchor")


def test_a_teleport_spell_from_the_bonus_row():
    """Misty Step is a Bonus Action teleport: `spell_bonus` offers it, the pick is a
    destination cell, and the tap moves Aria and spends the Bonus Action."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Misty Step"])
    _choose(app, kira, "spell_bonus")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Misty Step: choose a destination"), pick
    dest = _free_cell(app, aria, 6, beyond=2)
    _tap(app, kira, dest)
    assert _pos(app, aria) == dest and app.bonus_used, (_pos(app, aria), app.bonus_used)
    assert app._armed_slot(pending.Spell) == ""
    print("✅ test_a_teleport_spell_from_the_bonus_row")


def test_a_corpse_spell_picks_a_body():
    """Revivify picks a corpse, which `_agent_at` cannot see: the pick is a `cell`, and the
    tap on Skarn's body, in touch range, casts it. Animate Dead, the other corpse spell,
    is driven by the next check."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 5, ["Revivify"])
    body = _idx(app, "Skarn")
    cond = app.combat.get_agent_conditions(app.bm, body)
    cond.dead = True
    app.combat.set_agent_conditions(app.bm, body, cond)
    s = app.combat.get_agent_stats(app.bm, body)
    s.hp_cur = 0
    app.combat.set_agent_stats(app.bm, body, s)
    assert app._corpse_at(rpg.Cell(*_pos(app, body))) == body
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Revivify: choose a body"), pick
    assert net_picks.spell_shape(app) == net_picks.CORPSE
    new = _record(app)
    _tap(app, kira, _pos(app, body))
    assert app._armed_slot(pending.Spell) == "", app._armed_slot(pending.Spell)
    assert any("Revivify" in line for line in new), new
    print("✅ test_a_corpse_spell_picks_a_body")


def test_animate_dead_raises_an_undead():
    """F-M5e-9: choosing Skeleton raised `AttributeError`, because the corpse was retired by
    assigning a read-only binding property. The corpse leaves play, an undead stands on its
    square, and the slot is spent."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Animate Dead"])
    skarn = _idx(app, "Skarn")
    cond = app.combat.get_agent_conditions(app.bm, skarn)
    cond.dead = True
    app.combat.set_agent_conditions(app.bm, skarn, cond)
    s = app.combat.get_agent_stats(app.bm, skarn)
    s.hp_cur = 0
    app.combat.set_agent_stats(app.bm, skarn, s)
    before, n, spot = _slots(app, aria, 3), len(app.bm.placed_agents), _pos(app, skarn)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Animate Dead: choose a body"), pick
    _tap(app, kira, spot)
    _answer(app, kira, "Animate Dead")                      # Skeleton
    assert app.bm.placed_agents[skarn].removed_from_play, "the corpse is still on the board"
    assert len(app.bm.placed_agents) == n + 1, "no undead was raised"
    assert _pos(app, len(app.bm.placed_agents) - 1) == spot, "not raised on the corpse"
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 3) == before - 1
    print("✅ test_animate_dead_raises_an_undead")


def test_a_binding_spell_picks_a_creature():
    """Planar Binding is a `target` pick routed to the control-transfer resolve."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 9, ["Planar Binding"])
    before = _slots(app, aria, 5)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("target", "Planar Binding: choose a creature to bind"), pick
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 5) == before - 1
    print("✅ test_a_binding_spell_picks_a_creature")


def test_knock_picks_a_door():
    """Knock is a `cell` pick, and the tap on a locked door unlocks it."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Knock"])
    spot = _free_cell(app, aria, 4, beyond=1)
    app.bm.add_door(rpg.Cell(*spot), False, True, 15, False)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Knock: choose a door"), pick
    _tap(app, kira, spot)
    assert app._armed_slot(pending.Spell) == "", app._armed_slot(pending.Spell)
    assert not app.bm.doors[app.bm.door_at(rpg.Cell(*spot))].locked, "Knock did not unlock it"
    print("✅ test_knock_picks_a_door")


def test_knock_picks_an_edge_door():
    """A tap on a cell beside a locked edge door (a remote tap: no click position) aims
    Knock at it, and the engine finds the same door from that cell."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Knock"])
    spot = _free_cell(app, aria, 4, beyond=1)
    c, r = spot if spot[0] + 1 < app.bm.grid_cols else (spot[0] - 1, spot[1])
    app.bm.add_edge_door([rpg.Edge(rpg.Cell(c, r), rpg.EdgeSide.East)], False, True, 15, False)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Knock: choose a door"), pick
    _tap(app, kira, spot)
    assert app._armed_slot(pending.Spell) == "", app._armed_slot(pending.Spell)
    door = app.bm.doors[app.bm.door_at_edge(rpg.Cell(c, r), rpg.EdgeSide.East)]
    assert not door.locked and door.open, "Knock did not open the edge door"
    print("✅ test_knock_picks_an_edge_door")


def test_dispel_on_nothing_keeps_the_pick():
    """Dispel Magic takes a creature or a spot, as a `target`. With no magic there it logs,
    keeps the cast and asks again; Kira's Cancel then disarms it and spends nothing."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Dispel Magic"])
    before = _slots(app, aria, 3)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("target", "Dispel Magic: choose a creature or a spot"), pick
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    again = _pick(app)
    assert again is not None and again.id != pick.id and app._armed_slot(pending.Spell)
    assert app.prompts.cancel_as(again.id, kira.id).ok
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 3) == before
    print("✅ test_dispel_on_nothing_keeps_the_pick")


def test_chromatic_orb_done_casts_the_chain():
    """Chromatic Orb: the element picker goes out not cancellable (E-3; its Cancel would
    cast with a default), the primary is a `target`, then the leap chain carries Done, and
    Done casts (mutant: Chromatic Done not casting)."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Chromatic Orb"])
    before = _slots(app, aria, 1)
    _choose(app, kira, "spell_action")
    _answer(app, kira, "Chromatic Orb")                     # the slot level
    _frame(app)
    elem = app.prompts.live
    assert elem.title == "Chromatic Orb: damage type" and elem.cancellable is False, \
        (elem.title, elem.cancellable)
    _answer(app, kira, "damage type")
    pick = _until_pick(app, kira)
    assert pick.title == "Chromatic Orb: choose a target", pick.title
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    chain = _pick(app)
    assert chain is not None and chain.title == "Chromatic Orb: choose the next leap (0 chosen)", \
        app.prompts.live
    assert [o.id for o in chain.options] == [net_picks.DONE_ID], chain.options
    assert app.prompts.submit(chain.id, Response(option=net_picks.DONE_ID), kira.id).ok
    assert not app._picking("chromatic") and app._armed_slot(pending.Spell) == ""
    assert _slots(app, aria, 1) == before - 1, "Done did not cast"
    print("✅ test_chromatic_orb_done_casts_the_chain")


def test_steel_wind_strike_lands_where_tapped():
    """Steel Wind Strike (T7.2): its targets, Done, then a `cell` landing pick that also
    carries Done (the engine's pick). A tapped cell next to the target is where Aria lands,
    and only then is the slot spent."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 17, ["Steel Wind Strike"])
    before = _slots(app, aria, 5)
    _choose(app, kira, "spell_action")
    _answer(app, kira, "Steel Wind Strike")                 # the slot level
    pick = _until_pick(app, kira)
    assert pick.title == "Steel Wind Strike: choose a target (1 of 5)", pick.title
    skarn = _idx(app, "Skarn")
    _tap(app, kira, _pos(app, skarn))
    more = _pick(app)
    assert more is not None and net_picks.DONE_ID in [o.id for o in more.options], more
    assert app.prompts.submit(more.id, Response(option=net_picks.DONE_ID), kira.id).ok
    _frame(app)
    land = _pick(app)
    assert land is not None and (land.kind, land.title) == \
        ("cell", "Steel Wind Strike: choose where to land"), app.prompts.live
    assert [o.id for o in land.options] == [net_picks.DONE_ID], land.options
    assert app._picking("strike_landing") and _slots(app, aria, 5) == before, "nothing spent yet"
    sc, sr = _pos(app, skarn)
    cell = next((c, r) for c in range(sc - 1, sc + 2) for r in range(sr - 1, sr + 2)
                if app.combat.is_strike_landing_cell(app.bm, aria, [skarn], rpg.Cell(c, r), 5))
    _tap(app, kira, cell)
    assert not app._picking("strike_landing") and app._armed_slot(pending.Spell) == ""
    assert _pos(app, aria) == cell, (_pos(app, aria), cell)
    assert _slots(app, aria, 5) == before - 1, "the cast did not spend its slot"
    print("✅ test_steel_wind_strike_lands_where_tapped")


def test_lightning_ring_line_on_the_action_bar():
    """T7.4: while Aria concentrates on Lightning Ring, the action bar offers its line beside Cast
    Spell, and choosing it arms the line as a repeat action (no slot) aimed by a cell pick."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Sorcerer, 17, ["Lightning Ring", "Fire Bolt"])
    assert "repeat_action" not in [o.id for o in _offer(app).options], "no ring, no line"
    a = rpg.SpellAction(); a.caster_idx = aria; a.spell_idx = 0; a.slot_level = 8
    assert app.combat.execute_spell(app.bm, a).valid
    _frame(app)
    ids = [o.id for o in _offer(app).options]
    assert ids.index("repeat_action") == ids.index("spell_action") + 1, ids
    assert app.btn_cbt_repeat_action.text == "⚡ Lightning Ring Line"
    _choose(app, kira, "repeat_action")
    _frame(app)
    assert app._armed_slot(pending.Spell) == "action" and app.cast_setup.rebolt
    print("✅ test_lightning_ring_line_on_the_action_bar")


def test_cloud_of_daggers_move_on_the_action_bar():
    """While Aria concentrates on Cloud of Daggers, the action bar offers "⚡ Move Cloud of Daggers";
    a tapped cell 10 ft from the Cube teleports it there for the Action and no slot."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Cloud of Daggers"])
    cube = _free_cell(app, aria, 3, beyond=1)
    a = rpg.SpellAction(); a.caster_idx = aria; a.spell_idx = 0; a.slot_level = 2
    a.aoe_col, a.aoe_row = cube
    assert app.combat.execute_spell(app.bm, a).valid
    _frame(app)
    assert app.btn_cbt_repeat_action.text == "⚡ Move Cloud of Daggers"
    slots = _slots(app, aria, 2)
    _choose(app, kira, "repeat_action")
    _until_pick(app, kira)
    dest = (cube[0] + 2, cube[1]) if cube[0] + 2 < app.bm.grid_cols else (cube[0] - 2, cube[1])
    _tap(app, kira, dest)
    _cast_here(app, kira)
    cells = [(c.col, c.row) for e in app.bm.active_spell_effects for c in e.cells]
    assert cells == [dest], (cells, app.combat_log[:4])
    assert app.combat_log[0].endswith("Move Cloud of Daggers"), app.combat_log[:4]
    assert app.action_used and _slots(app, aria, 2) == slots
    print("✅ test_cloud_of_daggers_move_on_the_action_bar")


def test_a_summon_placed_over_the_bus():
    """Summon Beast: the form menu, then a `cell`. Kira's Cancel on the placement disarms
    the whole summon (mutant: the cancel leaving the creature set); a second cast places the
    beast on her tap."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Summon Beast"])
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert pick.kind == "cell" and pick.title.startswith("Summon: choose where to place "), pick
    assert app.prompts.cancel_as(pick.id, kira.id).ok
    assert app._armed(pending.Summon) is None, app.pending
    _frame(app)
    n = len(app.bm.placed_agents)
    _choose(app, kira, "spell_action")
    _until_pick(app, kira)
    _tap(app, kira, _free_cell(app, aria, 3, beyond=1))
    assert app._armed_slot(pending.Summon) == "" and len(app.bm.placed_agents) == n + 1
    print("✅ test_a_summon_placed_over_the_bus")


def test_mantle_of_majesty_from_the_offer():
    """Glamour Bard 6: Mantle of Majesty asks the Command word, not cancellable (E-3), then
    a Command target. The tap casts it with the Bonus Action, for no slot. This is the
    session's first cast, which F-M5e-10 made raise."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Bard, 6, ["Command"],
                   bard_subclass=rpg.BardCollege.Glamour)
    before = _slots(app, aria, 1)
    _choose(app, kira, "mantle_majesty")
    _frame(app)
    word = app.prompts.live
    assert word.title == "Command: choose a word" and word.cancellable is False, \
        (word.title, word.cancellable)
    pick = _until_pick(app, kira)
    assert pick.kind == "target" and pick.title.startswith("Command: choose a target"), pick
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    assert app._armed_slot(pending.Spell) == "" and app.bonus_used and _slots(app, aria, 1) == before
    print("✅ test_mantle_of_majesty_from_the_offer")


def test_mantle_command_does_not_inherit_a_forcecage_box():
    """F-M5e-10, the other half: Mantle of Majesty sets up its Command cast by hand, and
    left a Box choice from an earlier Forcecage in place, so the Command went out sealed."""
    app, kira, _ = _aria_turn()
    _caster(app, rpg.CharacterClass.Bard, 6, ["Command"],
            bard_subclass=rpg.BardCollege.Glamour)
    app.cast_setup.forcecage_sealed = True                     # an earlier Forcecage's Box
    _choose(app, kira, "mantle_majesty")
    _answer(app, kira, "choose a word")
    assert app._armed_slot(pending.Spell) == "bonus", app._armed_slot(pending.Spell)
    assert app.cast_setup.forcecage_sealed is False, "the Box choice leaked into Command"
    print("✅ test_mantle_command_does_not_inherit_a_forcecage_box")


def test_twinned_from_the_offer_makes_two_picks():
    """E-7: a Metamagic toggle is offered enabled. Kira arms Twinned, and Fire Bolt then
    asks for two targets ("1 of 2")."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Sorcerer, 5, ["Fire Bolt"])
    s = app.combat.get_agent_stats(app.bm, aria)
    s.metamagic_options = [rpg.MetamagicOption.Twinned]
    app.combat.set_agent_stats(app.bm, aria, s)
    _frame(app)
    row = next((o for o in _offer(app).options if o.id == "metamagic_twinned"), None)
    assert row is not None and row.enabled, row
    _choose(app, kira, "metamagic_twinned")
    assert app.armed_metamagic == rpg.MetamagicOption.Twinned
    _frame(app)
    _choose(app, kira, "spell_action")
    pick = _until_pick(app, kira)
    assert pick.title == "Fire Bolt: choose a target (1 of 2)", pick.title
    # Live play 2026-12-18: Wyll armed Twinned and Shadowheart (no Sorcerer) was asked for
    # two Guiding Bolt targets. The armed options belong to the caster who armed them.
    assert app.armed_metamagic_owner == aria
    other = next(i for i in range(len(app.bm.placed_agents)) if i != aria)
    assert app_spells.armed_metamagic_options(app, other) == [], "Twinned leaked to another caster"
    assert app_spells.armed_metamagic_options(app, aria) == [rpg.MetamagicOption.Twinned]
    print("✅ test_twinned_from_the_offer_makes_two_picks")


def test_bless_refuses_the_same_creature_twice():
    """Live play 2026-11-13: three taps on one creature blessed it three times. A
    multi-target spell takes each creature once; Magic Missile's darts may repeat."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 5, ["Bless"])
    _choose(app, kira, "spell_action")
    _answer(app, kira, "Bless")                             # the slot level
    _until_pick(app, kira)
    _tap(app, kira, _pos(app, aria))
    _tap(app, kira, _pos(app, aria))
    assert app.pending.targets == [aria], app.pending
    assert app._armed_slot(pending.Spell) != "", "a refused repeat must keep the cast armed"
    assert _pick(app) is not None, "the pick must be posted again after a refused repeat"

    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Magic Missile"])
    _choose(app, kira, "spell_action")
    _answer(app, kira, "Magic Missile")
    _until_pick(app, kira)
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    assert app.pending.targets == [_idx(app, "Skarn")] * 2, app.pending
    print("✅ test_bless_refuses_the_same_creature_twice")


def test_beguiling_rides_on_a_players_spell():
    """A Glamour Bard's slot-fueled Command offers Beguiling Magic to Kira. Accepting arms
    the rider, and its pick is hers, not the DM's: it is wired because her own spell arms it."""
    app, kira, _ = _aria_turn()
    _caster(app, rpg.CharacterClass.Bard, 6, ["Command"],
            bard_subclass=rpg.BardCollege.Glamour)
    skarn = _idx(app, "Skarn")
    _choose(app, kira, "spell_action")
    _answer(app, kira, "Command")                           # the slot level
    _answer(app, kira, "choose a word")
    _until_pick(app, kira)
    _tap(app, kira, _pos(app, skarn))
    _answer(app, kira, "Beguiling Magic after Command")     # "Use Beguiling Magic"
    pick = _until_pick(app, kira)
    assert (pick.owner, pick.kind, pick.title) == (
        kira.id, "target", "Beguiling Magic: choose a creature"), pick
    _tap(app, kira, _pos(app, skarn))
    _answer(app, kira, "Beguiling Magic")                   # Charmed
    assert not app._picking("beguiling") and app.pending_beguiling_bard == -1
    _frame(app)
    assert _offer(app) is not None, app.prompts.live
    print("✅ test_beguiling_rides_on_a_players_spell")


def test_radiance_leaves_nothing_armed():
    """The M5d handoff said `radiance` leaves its spell armed. It does not: its
    dispatch resolves at once through `_resolve_spell_cast_aoe`, which disarms before
    `begin_cast`. From the offer, the Channel Divinity is spent, nothing is armed, and the
    offer comes back."""
    from test_cleric import _radiance
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 3, [],
                   cleric_subclass=rpg.ClericSubclass.LightDomain)
    app.combat.set_agent_spells(app.bm, aria, [_radiance(3)])
    cd = _res(app, aria, "Channel Divinity")
    _frame(app)
    _choose(app, kira, "radiance")
    assert app._armed_slot(pending.Spell) == "" and not app._target_pick_armed()
    assert _res(app, aria, "Channel Divinity") == cd - 1 and app.action_used
    _frame(app)
    assert _offer(app) is not None, app.prompts.live
    print("✅ test_radiance_leaves_nothing_armed")


def test_esc_and_the_remote_spell_cancel_agree():
    """E-2: Esc on the DM console and Kira's Cancel run the same `cancel_spell`."""
    states = []
    for remote in (False, True):
        app, kira, _ = _aria_turn()
        _caster(app, rpg.CharacterClass.Wizard, 5, ["Fireball"])
        _choose(app, kira, "spell_action")
        pick = _until_pick(app, kira)
        if remote:
            assert app.prompts.cancel_as(pick.id, kira.id).ok
        else:
            _esc(app)
        states.append((app.pending, app.spell_anchor_cell, app.action_used, app.combat_log[0]))
    assert states[0] == states[1] == (None, None, False, "Spell cast cancelled."), states
    print("✅ test_esc_and_the_remote_spell_cancel_agree")


# ─────────────────────────────────────────────────────────────────────────────
#  M5e.2 — Wish and Divine Intervention (E-5)
# ─────────────────────────────────────────────────────────────────────────────

def _until_title(app, who, title_part):
    """Answer `who`'s prompts with their first enabled option until the live one names
    `title_part`. Returns it, unanswered."""
    for _ in range(6):
        _frame(app)
        live = app.prompts.live
        assert live is not None and live.is_live, "nothing is asking anything"
        if title_part in live.title:
            return live
        assert live.owner == who.id, f"{live.title!r} is owned by {live.owner}"
        enabled = [o for o in live.options if o.enabled]
        assert app.prompts.submit(live.id, Response(option=enabled[0].id), who.id).ok
    raise AssertionError(f"no prompt named {title_part!r} was posted")


def _choose_label(app, who, prompt, label):
    opt = next(o for o in prompt.options if o.label == label)
    assert app.prompts.submit(prompt.id, Response(option=opt.id), who.id).ok


def _wish_browser(app, kira):
    aria = _caster(app, rpg.CharacterClass.Wizard, 17, ["Wish"])
    _choose(app, kira, "spell_action")
    return aria, _until_title(app, kira, "Wish — duplicate a spell")


def test_wish_is_one_choice_prompt_over_the_bus():
    """Wish's duplicate is one `choice` prompt owned by the caster's player: an option per
    spell of level 8 or lower, named for it, in catalogue order (D-M1-12c). Picking
    Fireball spends Wish's 9th-level slot and arms a free Fireball, whose cell pick is
    next."""
    app, kira, _ = _aria_turn()
    aria, browser = _wish_browser(app, kira)
    expected = [d["name"] for d in app.all_spells
                if d.get("level", 0) <= 8 and not d.get("resource_name")]
    assert (browser.kind, browser.expects, browser.render) == \
        ("action", "choice", SPELL_BROWSER_RENDER), browser
    assert [o.label for o in browser.options] == expected, len(browser.options)
    assert len(expected) == 414 and "Wish" not in expected, len(expected)
    assert browser.to_wire()["options"][0].keys() == {"id", "label", "enabled"}
    nine, three = _slots(app, aria, 9), _slots(app, aria, 3)
    _choose_label(app, kira, browser, "Fireball")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Fireball: choose the center"), pick
    assert _slots(app, aria, 9) == nine - 1, "Wish's own slot was not spent"
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    _cast_here(app, kira)
    assert app._armed_slot(pending.Spell) == "" and app.action_used
    assert _slots(app, aria, 3) == three, "the duplicated Fireball spent a slot"
    print("✅ test_wish_is_one_choice_prompt_over_the_bus")


def test_a_cancelled_wish_spends_nothing():
    """Kira's Cancel on the list: no slot, no Action, nothing armed, and the offer is back
    with Cast a Spell on it. Wish pays when the duplicate is picked."""
    app, kira, _ = _aria_turn()
    aria, browser = _wish_browser(app, kira)
    nine = _slots(app, aria, 9)
    assert app.prompts.cancel_as(browser.id, kira.id).ok
    _frame(app)
    assert _slots(app, aria, 9) == nine and not app.action_used
    assert app._armed_slot(pending.Spell) == "" and not app.spell_selection_dialog.visible
    offer = _offer(app)
    assert offer is not None and any(o.id == "spell_action" and o.enabled
                                     for o in offer.options), offer
    print("✅ test_a_cancelled_wish_spends_nothing")


def test_divine_intervention_from_the_offer():
    """Cleric 10: the row is on offer and enabled. Its list is the Cleric spells of level 5
    or lower, and Guiding Bolt from it spends the use and the Action, then asks for a
    target and casts for no slot."""
    from main import CLERIC_DI_SPELL_NAMES
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 10, ["Sacred Flame"])
    assert any(o.id == "divine_intervention" and o.enabled for o in _offer(app).options)
    _choose(app, kira, "divine_intervention")
    browser = _until_title(app, kira, "Divine Intervention — choose a Cleric spell")
    expected = [d["name"] for d in app.all_spells
                if d.get("level", 0) <= 5 and d["name"] in CLERIC_DI_SPELL_NAMES]
    assert browser.render == SPELL_BROWSER_RENDER and browser.owner == kira.id
    assert [o.label for o in browser.options] == expected and len(expected) == 81, \
        len(browser.options)
    one = _slots(app, aria, 1)
    _choose_label(app, kira, browser, "Guiding Bolt")
    assert app.action_used and not app.combat.can_use_divine_intervention(app.bm, aria)
    pick = _until_pick(app, kira)
    assert pick.title == "Guiding Bolt: choose a target", pick.title
    new = _record(app)
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 1) == one
    assert any("Guiding Bolt" in line for line in new), new
    print("✅ test_divine_intervention_from_the_offer")


def _greater_di_wish(app, kira):
    """Cleric 20: Divine Intervention from the offer, then Wish from its list. Returns
    `(aria, the Wish browser)`."""
    aria = _caster(app, rpg.CharacterClass.Cleric, 20, ["Sacred Flame"])
    _choose(app, kira, "divine_intervention")
    di = _until_title(app, kira, "Divine Intervention — choose a Cleric spell")
    _choose_label(app, kira, di, "Wish")
    return aria, _until_title(app, kira, "Wish — duplicate a spell")


def test_greater_divine_intervention_offers_wish():
    """F-M5e-12, part 1: at Cleric 20 the DI list is the 80 spells plus Wish, in catalogue
    order. Wish from it spends the DI use and the Action, opens Wish's own list, and its
    Fireball costs neither a 9th- nor a 3rd-level slot."""
    from main import CLERIC_DI_SPELL_NAMES
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 20, ["Sacred Flame"])
    _choose(app, kira, "divine_intervention")
    di = _until_title(app, kira, "Divine Intervention — choose a Cleric spell")
    expected = [d["name"] for d in app.all_spells
                if (d.get("level", 0) <= 5 and d["name"] in CLERIC_DI_SPELL_NAMES)
                or d["name"] == "Wish"]
    assert [o.label for o in di.options] == expected and len(expected) == 82, \
        [o.label for o in di.options][-3:]
    nine, three = _slots(app, aria, 9), _slots(app, aria, 3)
    _choose_label(app, kira, di, "Wish")
    assert app.action_used and not app.combat.can_use_divine_intervention(app.bm, aria)
    wish = _until_title(app, kira, "Wish — duplicate a spell")
    assert len(wish.options) == 414, len(wish.options)
    _choose_label(app, kira, wish, "Fireball")
    _until_pick(app, kira)
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    _cast_here(app, kira)
    assert app._armed_slot(pending.Spell) == "" and not app._di_wish_free
    assert (_slots(app, aria, 9), _slots(app, aria, 3)) == (nine, three), \
        (_slots(app, aria, 9), _slots(app, aria, 3))
    print("✅ test_greater_divine_intervention_offers_wish")


def test_a_cancelled_greater_di_wish_leaves_no_free_wish():
    """F-M5e-12, part 2: cancelling Wish's list after Greater DI keeps the DI use spent
    (F-M5e-2 stands) but drops the free Wish, so the caster's next real Wish pays its
    9th-level slot. The turn boundary drops it too."""
    from test_combat_panel import _spell
    app, kira, _ = _aria_turn()
    aria, wish = _greater_di_wish(app, kira)
    assert app.prompts.cancel_as(wish.id, kira.id).ok
    _frame(app)
    assert not app.combat.can_use_divine_intervention(app.bm, aria)
    assert not app._di_wish_free, "the free Wish outlived its cancelled list"
    nine = _slots(app, aria, 9)
    fireball = next(d for d in app.all_spells if d["name"] == "Fireball")
    app._on_wish_duplicate(aria, "action", 9, fireball)
    assert _slots(app, aria, 9) == nine - 1, "the next real Wish was free"
    app._clear_pending_target_picks()

    app._di_wish_free = True
    app._clear_pending_target_picks()
    assert not app._di_wish_free, "the free Wish outlived the turn"
    print("✅ test_a_cancelled_greater_di_wish_leaves_no_free_wish")


def test_the_dm_console_draws_the_browser():
    """On the DM console the prompt is the tabbed dialog, listing exactly its options.
    Esc there cancels the prompt (and spends nothing); a click on a row answers it with
    that row's spell. The dialog closes before it calls back, so a callback that opens
    the browser again leaves it open."""
    app, kira, _ = _aria_turn()
    aria = _caster(app, rpg.CharacterClass.Cleric, 10, ["Sacred Flame"])
    dlg = app.spell_selection_dialog
    _choose(app, kira, "divine_intervention")
    browser = _until_title(app, kira, "Divine Intervention")
    assert dlg.visible and dlg.title == browser.title
    assert [d["name"] for d in dlg.filtered_spells] == [o.label for o in browser.options]
    _esc(app)
    assert not browser.is_live and not dlg.visible, browser.state
    assert app.combat.can_use_divine_intervention(app.bm, aria) and not app.action_used

    _frame(app)
    _choose(app, kira, "divine_intervention")
    browser = _until_title(app, kira, "Divine Intervention")
    dlg._commit(next(d for d in dlg.filtered_spells if d["name"] == "Guiding Bolt"))
    assert browser.response.option == next(o.id for o in browser.options
                                           if o.label == "Guiding Bolt")
    assert browser.resolved_by == DM_PRINCIPAL_ID
    pick = _until_pick(app, kira)
    assert pick.title == "Guiding Bolt: choose a target", pick.title

    reopened = []
    dlg.show(lambda d: (reopened.append(d["name"]), dlg.show(lambda _d: None)))
    dlg._commit(dlg.filtered_spells[0])
    assert reopened and dlg.visible, "the commit closed the picker its callback opened"
    dlg.dismiss()
    print("✅ test_the_dm_console_draws_the_browser")


# ─────────────────────────────────────────────────────────────────────────────
#  M5e.3 — the Magic Circle ward as a toggle loop (E-6)
# ─────────────────────────────────────────────────────────────────────────────

_WARD_LABELS = ["Celestials", "Elementals", "Fey", "Fiends", "Undead",
                "↺ Reverse (trap them inside)"]


def _ward_prompt(app, kira):
    aria = _caster(app, rpg.CharacterClass.Wizard, 5, ["Magic Circle"])
    _choose(app, kira, "spell_action")
    return aria, _until_title(app, kira, "Magic Circle: choose warded types")


def _wards(app):
    return [(t.ward_creature_mask, t.ward_traps)
            for t in app.bm.active_terrain_effects if t.ward_creature_mask != 0]


def test_the_ward_is_a_toggle_loop_over_the_bus():
    """The ward picker is a plain `choice` prompt owned by Kira, one option per type plus
    Reverse and Done. Each pick re-posts it with that row toggled (✓), so a type can be
    taken back. Done casts nothing yet: the center is the next pick, and the ward laid
    there carries exactly the types left checked and the Reverse flag."""
    app, kira, _ = _aria_turn()
    aria, ward = _ward_prompt(app, kira)
    assert (ward.kind, ward.expects, ward.render, ward.owner) == \
        ("action", "choice", None, kira.id), ward
    assert [o.label for o in ward.options] == _WARD_LABELS + ["Done (ward every type)"]
    assert not app._element_dialog.visible, "the multi-select widget is still drawn"
    for label in ("Fiends", "Celestials", "Undead", "✓ Celestials",
                  "↺ Reverse (trap them inside)"):
        _choose_label(app, kira, ward, label)
        _frame(app)
        nxt = app.prompts.live
        assert nxt is not None and nxt.is_live and nxt is not ward, "the loop did not re-post"
        ward = nxt
    assert [o.label for o in ward.options] == \
        ["Celestials", "Elementals", "Fey", "✓ Fiends", "✓ Undead",
         "✓ ↺ Reverse (trap them inside)", "Done (2 chosen)"], [o.label for o in ward.options]
    three = _slots(app, aria, 3)
    _choose_label(app, kira, ward, "Done (2 chosen)")
    pick = _until_pick(app, kira)
    assert (pick.kind, pick.title) == ("cell", "Magic Circle: choose the center"), pick
    assert _slots(app, aria, 3) == three and not _wards(app)
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    _cast_here(app, kira)
    assert app._armed_slot(pending.Spell) == "" and _slots(app, aria, 3) == three - 1
    assert _wards(app) == [(int(rpg.CreatureType.Fiend) | int(rpg.CreatureType.Undead), True)], \
        _wards(app)
    print("✅ test_the_ward_is_a_toggle_loop_over_the_bus")


def test_done_with_nothing_checked_wards_every_type():
    """Done with no type checked wards all five, kept out, as the widget's empty commit
    did (RAW: "one or more")."""
    app, kira, _ = _aria_turn()
    _, ward = _ward_prompt(app, kira)
    _choose_label(app, kira, ward, "Done (ward every type)")
    _until_pick(app, kira)
    _tap(app, kira, _pos(app, _idx(app, "Skarn")))
    _cast_here(app, kira)
    every = 0
    for t in ("Celestial", "Elemental", "Fey", "Fiend", "Undead"):
        every |= int(getattr(rpg.CreatureType, t))
    assert _wards(app) == [(every, False)], _wards(app)
    print("✅ test_done_with_nothing_checked_wards_every_type")


def test_a_cancelled_ward_spends_nothing():
    """Kira's Cancel, after a toggle, abandons the cast: no slot, no Action, nothing armed,
    and Cast a Spell is back on the offer. On the DM console the prompt is the popup, not
    the multi-select widget, and Esc on it does the same."""
    for remote in (True, False):
        app, kira, _ = _aria_turn()
        aria, ward = _ward_prompt(app, kira)
        _choose_label(app, kira, ward, "Fiends")
        _frame(app)
        ward = app.prompts.live
        assert app.context_menu.visible and not app._element_dialog.visible
        three = _slots(app, aria, 3)
        if remote:
            assert app.prompts.cancel_as(ward.id, kira.id).ok
        else:
            _esc(app)
        _frame(app)
        assert not ward.is_live, ward.state
        assert _slots(app, aria, 3) == three and not app.action_used
        assert app._armed_slot(pending.Spell) == "" and not _wards(app)
        offer = _offer(app)
        assert offer is not None and any(o.id == "spell_action" and o.enabled
                                         for o in offer.options), offer
    print("✅ test_a_cancelled_ward_spends_nothing")


# ─────────────────────────────────────────────────────────────────────────────
#  Over the wire
# ─────────────────────────────────────────────────────────────────────────────

def test_an_attack_over_the_wire():
    """End to end from Kira's socket: Attack, a weapon if asked, then a `target` prompt
    whose parent is the offer, a cell, and a fresh offer."""
    with _table() as t:
        app = t.app
        skarn = _idx(app, "Skarn")
        t.start()
        with _ws(t.srv.port) as kira:
            kira.send_text(_auth_frame(t.credential(t.kira.id)))
            offer = _action_prompt(kira)
            kira.send_text(_submit(offer["id"], option="atk_action"))
            assert _next(kira, "submit_ack")["ok"]
            while True:
                frame = _next(kira, "prompt", match=lambda f: f["id"] != offer["id"])
                if frame["kind"] == "target":
                    break
                kira.send_text(_submit(frame["id"], option=frame["options"][0]["id"]))
                assert _next(kira, "submit_ack")["ok"]
            assert frame["expects"] == "cell" and frame["parent_id"] == offer["id"], frame
            kira.send_text(_submit(frame["id"], cell=list(_pos(app, skarn))))
            ack = _next(kira, "submit_ack")
            assert ack["ok"], ack
            again = _action_prompt(kira, exclude=(offer["id"],))
            _drain(kira, 0.2)
        t.stop()
        assert app.action_used and app.attack_seq.remaining == 1, _attack_fields(app)
        assert any(o["id"] == "atk_action" and o["enabled"] for o in again["options"])
    print("✅ test_an_attack_over_the_wire")


if __name__ == "__main__":
    _saved = _preserve_cwd_logs()
    try:
        test_the_arm_table_is_the_chain()
        test_an_attack_picked_over_the_bus()
        test_an_empty_square_keeps_the_pick()
        test_cancelling_a_fresh_attack_undoes_it()
        test_cancelling_mid_sequence_keeps_the_count()
        test_esc_and_the_remote_cancel_agree()
        test_a_resolved_pick_ends_the_undo()
        test_a_cancelled_punch_restores_the_weapons()
        test_a_cancelled_hew_is_refunded()
        test_hew_mid_attack_keeps_the_remaining_swing()
        test_a_cancelled_hew_mid_attack_keeps_the_remaining_swing()
        test_a_cancelled_sweep_continues_the_sequence()
        test_a_cancelled_vitality_submits_its_skip()
        test_a_cancelled_shadowy_dodge_stays_put()
        test_every_wired_arm_projects_and_cancels()
        test_an_unwired_arm_holds_the_offer()
        test_a_parked_window_holds_every_pick_but_vitality()
        test_no_pick_prompt_for_the_dms_token()
        test_a_multi_pick_carries_done()
        test_cells_do_not_leak_positions()
        test_a_dm_click_takes_over_the_pick()
        test_a_long_jump_picked_over_the_bus()
        test_lay_on_hands_on_a_full_hp_creature_keeps_the_pick()
        test_rally_picked_over_the_bus()
        test_bless_refuses_the_same_creature_twice()
        test_misty_escape_picked_over_the_bus()
        test_shadow_step_picked_over_the_bus()
        test_elemental_burst_picked_over_the_bus()
        test_invoke_duplicity_at_17_picked_over_the_bus()
        test_arcane_charge_picked_over_the_bus()
        test_rally_out_of_range_keeps_the_pick()
        test_feint_out_of_reach_keeps_the_pick()
        test_feint_on_yourself_keeps_the_pick()
        test_dash_after_an_unswung_attack_undoes_the_arm()
        test_a_bite_after_an_unswung_attack_is_one_of_its_swings()
        test_a_vampire_makes_its_attacks_and_bites_a_charmed_victim()
        test_attack_after_a_dash_is_refused()
        test_a_player_cancels_then_dashes()
        test_a_dm_takeover_then_dash_leaves_no_attack()
        test_a_summon_does_not_outlive_its_turn()
        test_an_armed_summon_holds_the_offer()
        test_a_cancelled_summon_form_disarms()
        test_a_spell_after_an_unswung_attack_undoes_the_arm()
        test_a_cancelled_spell_after_an_unswung_attack_leaves_the_attack_open()
        test_a_single_target_spell_picked_over_the_bus()
        test_a_multi_target_spell_counts_its_picks()
        test_a_multi_target_spell_finishes_early_from_the_phone()
        test_a_multi_target_spell_finishes_early_from_the_dm_console()
        test_an_area_spell_is_a_cell_pick()
        test_an_area_tap_aims_and_asks_to_confirm()
        test_a_cancelled_confirm_cancels_the_cast()
        test_a_dm_click_during_the_confirm_casts_where_the_dm_clicked()
        test_the_aoe_is_cut_to_the_explored_mask()
        test_a_wall_takes_two_picks_and_cancel_clears_the_anchor()
        test_a_teleport_spell_from_the_bonus_row()
        test_a_corpse_spell_picks_a_body()
        test_animate_dead_raises_an_undead()
        test_a_binding_spell_picks_a_creature()
        test_knock_picks_a_door()
        test_knock_picks_an_edge_door()
        test_dispel_on_nothing_keeps_the_pick()
        test_chromatic_orb_done_casts_the_chain()
        test_steel_wind_strike_lands_where_tapped()
        test_lightning_ring_line_on_the_action_bar()
        test_cloud_of_daggers_move_on_the_action_bar()
        test_a_summon_placed_over_the_bus()
        test_mantle_of_majesty_from_the_offer()
        test_mantle_command_does_not_inherit_a_forcecage_box()
        test_twinned_from_the_offer_makes_two_picks()
        test_beguiling_rides_on_a_players_spell()
        test_radiance_leaves_nothing_armed()
        test_esc_and_the_remote_spell_cancel_agree()
        test_wish_is_one_choice_prompt_over_the_bus()
        test_a_cancelled_wish_spends_nothing()
        test_divine_intervention_from_the_offer()
        test_greater_divine_intervention_offers_wish()
        test_a_cancelled_greater_di_wish_leaves_no_free_wish()
        test_the_dm_console_draws_the_browser()
        test_the_ward_is_a_toggle_loop_over_the_bus()
        test_done_with_nothing_checked_wards_every_type()
        test_a_cancelled_ward_spends_nothing()
        test_an_attack_over_the_wire()
    finally:
        _restore_cwd_logs(_saved)
    print("\n✅ All pick tests passed!")
