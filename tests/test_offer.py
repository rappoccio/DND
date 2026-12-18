#!/usr/bin/env python3
"""The action offer: a player's own turn, played from the browser (MULTIPLAYER_PLAN.md
D-M5-2, slice M5b).

`net/offer.py` posts a `kind:"action"` prompt on each step of a turn whose token a player
controls, derived once per frame from the menu the panel just built. These checks pin
what it offers, when, to whom, and that the DM console neither sees it nor loses it:

  · the class table is the dispatch, row for row            (test_the_class_table_is_the_dispatch)
  · the pick predicate covers the turn-boundary clear       (test_the_pick_predicate_covers_the_clear)
  · DM tools never reach the wire (D-M5-9's last row)       (test_the_wire_never_carries_dm_tools)
  · no offer on a DM-controlled or NPC turn                 (test_no_offer_on_a_dm_or_npc_turn)
  · the DM console is unchanged with the offer up           (test_the_dm_console_does_not_draw_the_offer)
  · a DM popup click-away does not cancel the offer         (test_a_dm_click_away_keeps_the_offer)
  · a remote Dodge, then a fresh offer without it           (test_a_remote_dodge_then_a_fresh_offer)
  · End Turn moves the offer to the next owner, or none     (test_end_turn_moves_the_offer)
  · an unwired pick row goes out disabled, and is refused  (test_a_pick_row_is_offered_disabled)
  · a DM click takes the turn over, and is logged           (test_a_dm_click_takes_over)
  · a pause withdraws the offer, without a takeover line    (test_a_pause_withdraws_the_offer)
  · each row carries the DM's section and colour (QOL Q4)   (test_the_offer_carries_the_dm_look)
  · the rows come in the DM panel's draw order (QOL Q4)     (test_the_offer_is_in_the_dm_draw_order)
  · the client draws the DM's sections and colours (Q4)     (test_the_offer_in_the_client)
  · a door beside the token is on the offer, and opens      (test_a_door_beside_the_token)

The scene is `test_combat_panel.py`'s, through `test_action_menu.py`'s `_app`: Aria is a
Fighter 5 with Skarn adjacent, and Kira, a player, controls her.
"""

import ast
import collections
import contextlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pending
from menus import panel
from net import link as net_link, offer as net_offer
from net.roster import Role
from prompts import Option, PromptState, Response

from gui_driver import post_click
from test_action_menu import _app, _draw
from test_combat_panel import (PanelCapture, _goto, _idx, _item, _preserve_cwd_logs,
                               _restore_cwd_logs, _set_conditions)
from test_live import _auth_frame, _faster_cadence, _ws
from test_submit import _Table, _drain, _next, _submit

_MAIN = os.path.join(_ROOT, "gui", "main.py")
_DM_TOOLS = ("pause_resume", "reaction_timer", "end_combat", "table", "place_terrain",
             "lair_actions", "legendary_actions")


# ─────────────────────────────────────────────────────────────────────────────
#  Rig
# ─────────────────────────────────────────────────────────────────────────────

def _seated(app):
    """Kira controls Aria and Wen controls Cyra, who acts after her; Brannor and Skarn
    stay the DM's."""
    kira = app.roster.add_principal("Kira", role=Role.PLAYER)
    wen = app.roster.add_principal("Wen", role=Role.PLAYER)
    app.bm.set_agent_controller(_idx(app, "Aria"), kira.id)
    app.bm.set_agent_controller(_idx(app, "Cyra"), wen.id)
    app._sync_roster_tokens()
    return kira, wen


def _frame(app):
    """What `run()` does after its input half: the panel, then the offer."""
    app._draw_panel()
    net_offer.ensure(app)


def _aria_turn(tmp=None):
    app = _app()
    if tmp is not None:
        app.submit_log.path = os.path.join(tmp, "submit_log.jsonl")
    kira, wen = _seated(app)
    _goto(app, "Aria")
    _frame(app)
    return app, kira, wen


def _offer(app):
    live = app.prompts.live
    return live if live is not None and live.kind == "action" and live.is_live else None


def _log(app):
    path = app.submit_log.path
    if not path or not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as fh:
        return [json.loads(line) for line in fh]


class _OfferTable(_Table):
    """`test_submit._Table`, with the frame tick's drawing half: `run()` rebuilds the menu
    and runs `ensure` every frame, and the offer is derived from nothing else."""

    def _tick(self, interval):
        import time
        while self._ticking:
            net_link.pump_submits(self.app)
            self.app._net_commands.pump(self.app)
            net_link.push_cycle(self.app)
            _frame(self.app)
            time.sleep(interval)


@contextlib.contextmanager
def _table():
    tmp = tempfile.mkdtemp()
    table = None
    try:
        app, kira, wen = _aria_turn()
        table = _OfferTable(app, tmp)
        table.kira, table.wen = kira, wen
        with _faster_cadence():
            yield table
    finally:
        if table is not None:
            table.close()
        shutil.rmtree(tmp, ignore_errors=True)


def _action_prompt(sock, exclude=()):
    return _next(sock, "prompt",
                 match=lambda f: f["kind"] == "action" and f["id"] not in exclude)


# ─────────────────────────────────────────────────────────────────────────────
#  Static: the tables hold to the code they describe
# ─────────────────────────────────────────────────────────────────────────────

def _method(name):
    tree = ast.parse(open(_MAIN, encoding="utf-8").read())
    return next(n for n in ast.walk(tree)
                if isinstance(n, ast.FunctionDef) and n.name == name)


def test_the_class_table_is_the_dispatch():
    """`CLASS` names exactly the ids `_perform_action` dispatches, with Step 0.12's counts.

    A row missing here would send that action disabled forever; an extra row would be a
    class for an action that no longer exists."""
    import actions
    dispatched = set()
    for node in ast.walk(_method("_perform_action")):
        if (isinstance(node, ast.Compare) and isinstance(node.left, ast.Name)
                and node.left.id == "action_id"
                and isinstance(node.comparators[0], ast.Constant)):
            dispatched.add(node.comparators[0].value)
        # A loop dispatch: `for x, … in TABLE.items(): if x != action_id: continue`.
        # Every key of `actions.TABLE` is then an id (the nine Metamagic toggles, E-7).
        if (isinstance(node, ast.For) and isinstance(node.iter, ast.Call)
                and isinstance(node.iter.func, ast.Attribute)
                and node.iter.func.attr == "items"
                and isinstance(node.iter.func.value, ast.Name)
                and isinstance(node.target, ast.Tuple)):
            key = node.target.elts[0].id
            if any(isinstance(n, ast.Compare) and isinstance(n.left, ast.Name)
                   and n.left.id == key and isinstance(n.comparators[0], ast.Name)
                   and n.comparators[0].id == "action_id" for n in ast.walk(node)):
                dispatched |= set(getattr(actions, node.iter.func.value.id))
    assert len(dispatched) == 150, len(dispatched)     # T7.4 `repeat_action`; Sleep `shake_awake`; Step 5c `brutal_strike` (declared before the roll); GF5 `pole_strike`; SP3 `wind_walk_end`; `legendary_actions`; Lair `lair_actions`; M7.5 added `table`; Grave Domain `path_to_the_grave`; Ranger R1 `horde_breaker`; R2 `sudden_strike` for `dread_ambusher`; R3 `fey_reinforcements`, `misty_wanderer`; R4 `beasts_strike`, `command_companion`; Ravenloft RI6 `use_luck`, `regain_slot`; `move_hunters_mark`; Dhampir `vampiric_bite`; Orc `adrenaline_rush`; Dragonborn `draconic_flight`, `draconic_flight_end`; Goliath `large_form`, `large_form_end`, `clouds_jaunt`; Lupin `howl`; Aasimar `healing_hands`, `celestial_revelation`, `celestial_revelation_end`; Barbarian L14 `rage_of_the_gods`, `travel_along_tree`
    assert set(net_offer.CLASS) == dispatched, (
        f"missing {sorted(dispatched - set(net_offer.CLASS))}, "
        f"extra {sorted(set(net_offer.CLASS) - dispatched)}")
    counts = collections.Counter(net_offer.CLASS.values())
    assert counts == {"I": 79, "C→I": 9, "A": 23, "A*": 1, "C→A": 8, "X": 15,
                      "C→X": 1, "S": 7, "DM": 7}, counts
    assert sorted(i for i, c in net_offer.CLASS.items() if c == "DM") == sorted(_DM_TOOLS)
    assert all(net_offer.CLASS[i] == "I" for i in actions.METAMAGIC_VALUE_BY_ID)
    # M5d: every pick row is wired. M5e.2: every S row, Divine Intervention last.
    picks = {i for i, c in net_offer.CLASS.items() if c in ("A", "A*", "C→A", "X", "C→X")}
    spells = {i for i, c in net_offer.CLASS.items() if c == "S"}
    assert net_offer.WIRED == picks | spells, (sorted((picks | spells) - net_offer.WIRED),
                                               sorted(net_offer.WIRED - picks - spells))
    print("✅ test_the_class_table_is_the_dispatch")


def test_the_pick_predicate_covers_the_clear():
    """Every field the turn boundary resets is either an arm the offer waits on or a
    companion named as one. A new arm added to the clear and forgotten here would let the
    offer run another action over a pick in progress."""
    reset = set()
    for node in ast.walk(_method("_clear_pending_target_picks")):
        if isinstance(node, ast.Assign):
            for t in node.targets:
                if (isinstance(t, ast.Attribute) and isinstance(t.value, ast.Name)
                        and t.value.id == "self"):
                    reset.add(t.attr)
    from main import App
    arms = {name for name, _ in App._TARGET_PICK_ARMS}
    companions = set(App._TARGET_PICK_COMPANIONS)
    assert not arms & companions, arms & companions
    assert "pick" in reset, "the clear does not drop the click pick"
    reset.discard("pick")
    assert reset <= arms | companions, f"unaccounted for: {sorted(reset - arms - companions)}"
    assert companions <= reset, f"not reset at all: {sorted(companions - reset)}"

    app, _, _ = _aria_turn()
    assert not app._target_pick_armed(), "a clean turn reads as a pick in progress"
    for name, idle in App._TARGET_PICK_ARMS:
        saved = getattr(app, name)
        setattr(app, name, True if idle in (False, None) else ("action" if idle == "" else 1))
        assert app._target_pick_armed(), f"{name} armed is not seen"
        setattr(app, name, saved)
    for mode in App._TARGET_PICK_MODES:
        app.pending = mode("bonus", "push") if mode is pending.Shove else mode("action")
        assert app._target_pick_armed(), f"{mode.__name__} armed is not seen"
    app.pending = pending.Unarmed("grapple")
    assert not app._target_pick_armed(), "an Unarmed option now holds the offer back"
    app.pending = None
    app._arm_pick("shadow_step")
    assert app._target_pick_armed(), "an armed click pick is not seen"
    app._drop_pick("shadow_step")
    print("✅ test_the_pick_predicate_covers_the_clear")


# ─────────────────────────────────────────────────────────────────────────────
#  When there is an offer, and who sees it
# ─────────────────────────────────────────────────────────────────────────────

def test_no_offer_on_a_dm_or_npc_turn():
    """Skarn is the DM's: his turn posts nothing. Aria's, with an NPC drive pending, posts
    nothing either; it appears once the drive is done."""
    app, kira, _ = _aria_turn()
    assert _offer(app) is not None and _offer(app).owner == kira.id, "Aria's turn has no offer"

    app.prompts.withdraw(_offer(app).id)
    _goto(app, "Skarn")
    _frame(app)
    assert app.prompts.live is None, "the DM's own turn was offered"

    _goto(app, "Aria")
    app._npc_drive_idx = _idx(app, "Aria")
    _frame(app)
    assert app.prompts.live is None, "an offer went up under a pending NPC drive"
    app._npc_drive_idx = -1
    _frame(app)
    assert _offer(app) is not None
    print("✅ test_no_offer_on_a_dm_or_npc_turn")


def test_the_dm_console_does_not_draw_the_offer():
    """The panel capture with the offer live is the capture with nobody seated, and no
    popup is up: the offer exists only in the player's browser."""
    plain = _app()
    _goto(plain, "Aria")
    want = PanelCapture(plain).capture("Aria")

    app, _, _ = _aria_turn()
    assert _offer(app) is not None
    got = PanelCapture(app).capture("Aria")
    assert got == want, "seating a player changed the DM's panel"
    for widget in ("context_menu", "spell_grid_menu", "_element_dialog"):
        assert not getattr(app, widget).visible, f"the offer was drawn by {widget}"
    print("✅ test_the_dm_console_does_not_draw_the_offer")


def test_a_dm_click_away_keeps_the_offer():
    """The trap D-M5-2 names: a popup the DM opens and then clicks away from is reported
    with `renderer_dismissed()`, which cancels the live prompt unless its renderer says it
    is up. The offer's renderer must say so."""
    app, _, _ = _aria_turn()
    offer = _offer(app)
    app.context_menu.show((200, 200), [("Something", lambda: None)], app.screen.get_size())
    assert app.context_menu.visible
    post_click(app, (5, 5))                                   # away from the popup
    assert not app.context_menu.visible, "the click did not dismiss the popup"
    assert offer.is_live, f"the DM's click-away resolved the offer ({offer.state})"
    print("✅ test_a_dm_click_away_keeps_the_offer")


def test_a_pause_withdraws_the_offer():
    """When the gate closes under a live offer, the offer goes, and nothing is logged:
    nobody answered it and nobody took it over."""
    tmp = tempfile.mkdtemp()
    try:
        app, _, _ = _aria_turn(tmp)
        offer = _offer(app)
        app.combat_paused = True
        _frame(app)
        assert offer.state is PromptState.SUPERSEDED, offer.state
        assert app.prompts.live is None
        assert _log(app) == [], _log(app)
        app.combat_paused = False
        _frame(app)
        assert _offer(app) is not None and _offer(app) is not offer
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_a_pause_withdraws_the_offer")


def test_a_dm_click_takes_over():
    """D-M5-7: the DM's panel click on a player's turn cancels the offer as the DM before
    the action runs. That is a `takeover` line, and the player's late submit is `not_live`."""
    tmp = tempfile.mkdtemp()
    try:
        app, kira, _ = _aria_turn(tmp)
        offer = _offer(app)
        post_click(app, panel.cbt_btn(app, "dodge").rect.center)
        assert app.action_used, "the DM's Dodge did not run"
        late = app.prompts.submit(offer.id, Response(option="dash"), kira.id)
        lines = _log(app)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    assert not late.ok and late.error == "not_live", late
    assert [(l["event"], l["prompt"], l["answer"]) for l in lines] == [
        ("takeover", offer.id, {"cancel": True})], lines
    print("✅ test_a_dm_click_takes_over")


# ─────────────────────────────────────────────────────────────────────────────
#  Over the wire
# ─────────────────────────────────────────────────────────────────────────────

def test_the_wire_never_carries_dm_tools():
    """Byte level: Kira's whole stream, over enough cycles that the offer went out many
    times, never names a DM tool, even though the DM's menu holds all of them."""
    with _table() as t:
        assert all(i in t.app._action_menu
                   for i in ("pause_resume", "reaction_timer", "end_combat", "table"))
        t.start()
        with _ws(t.srv.port) as kira:
            kira.send_text(_auth_frame(t.credential(t.kira.id)))
            wire = _action_prompt(kira)
            raw = _drain(kira, 0.5)
    ids = [o["id"] for o in wire["options"]]
    assert "dodge" in ids and "end_turn" in ids, ids
    # 7(b): cancelling the offer only re-posts it, so the client is told not to show Cancel.
    assert wire["cancellable"] is False, "the offer does not say it is not cancellable"
    assert any('"kind":"action"' in r.replace(" ", "") for r in raw), "the offer was sent once"
    for tool in _DM_TOOLS:
        assert tool not in json.dumps(wire), f"{tool} is in the offer"
        assert not any(tool in r for r in raw), f"{tool} reached a player's socket"
    print("✅ test_the_wire_never_carries_dm_tools")


def _hex(rgb):
    return "#" + "".join(f"{int(c):02x}" for c in tuple(rgb)[:3])


def test_the_offer_carries_the_dm_look():
    """QOL Q4: every row names the DM panel's section, and its colour is the one the DM's
    `btn_cbt_<id>` widget is drawn in. Move is "movement" with no colour (no widget). Cyra,
    a Sorcerer, brings the two spell rows. A prompt that is not the offer sends neither
    field."""
    app, kira, wen = _aria_turn()
    rows = {o.id: o for o in _offer(app).options}
    want = {"atk_action": "action", "dash": "action", "end_turn": "turn",
            "move": "movement"}
    for aid, group in want.items():
        assert rows[aid].group == group, (aid, rows[aid].group)
    for aid in ("atk_action", "dash", "end_turn"):
        assert rows[aid].color == _hex(panel.cbt_btn(app, aid).color), (aid, rows[aid].color)
    assert rows["move"].color is None, rows["move"].color
    wire = rows["atk_action"].to_wire()
    assert wire["group"] == "action" and wire["color"] == rows["atk_action"].color, wire

    _goto(app, "Cyra")
    _frame(app)
    rows = {o.id: o for o in _offer(app).options}
    assert app.prompts.live.owner == wen.id
    for aid, group in (("spell_action", "action"), ("spell_bonus", "bonus")):
        assert rows[aid].group == group, (aid, rows[aid].group)
        assert rows[aid].color == _hex(panel.cbt_btn(app, aid).color), (aid, rows[aid].color)

    plain = Option("yes", "Yes").to_wire()
    assert "group" not in plain and "color" not in plain, plain
    print("✅ test_the_offer_carries_the_dm_look")


def test_the_offer_is_in_the_dm_draw_order():
    """QOL Q4: the offer lists its rows top to bottom, left to right, as the DM panel just
    drew them. The menu builds §7 in a different order from the one it is drawn in, so
    this holds `App._BON_DRAW_RUNS` to the draw code for a Fighter, a Cleric, a Sorcerer
    with Metamagic, and Skarn carrying a potion while burning, beside Aria: Use Item and
    Extinguish are built before the Shove row and the Telekinetic feat's shove, and drawn
    after them."""
    app, kira, wen = _aria_turn()
    skarn = _idx(app, "Skarn")
    s = app.combat.get_agent_stats(app.bm, skarn)
    s.add_feat("Telekinetic")
    app.combat.set_agent_stats(app.bm, skarn, s)
    _set_conditions(app, skarn, burning=True)
    app.combat.add_item_to_agent(app.bm, skarn, _item("Potion of Healing"))
    for name in ("Aria", "Brannor", "Cyra", "Skarn"):
        idx = _goto(app, name)
        _frame(app)
        ids = [o.id for o in net_offer.offered(app, idx, kira.id) if o.id != "move"]
        drawn = sorted(ids, key=lambda aid: (panel.cbt_btn(app, aid).rect.y,
                                             panel.cbt_btn(app, aid).rect.x))
        assert ids == drawn, f"{name}: offered {ids}\n  drawn {drawn}"
        assert len(ids) > 5, (name, ids)
    print("✅ test_the_offer_is_in_the_dm_draw_order")


def test_the_offer_in_the_client():
    """`offer_checks.js`, run against the real `app.js`; skipped without node."""
    node = shutil.which("node") or shutil.which("nodejs")
    if node is None:
        print("⚠️  test_the_offer_in_the_client SKIPPED — no node in this image")
        return
    checks = os.path.join(os.path.dirname(os.path.abspath(__file__)), "offer_checks.js")
    done = subprocess.run([node, checks], capture_output=True, text=True, timeout=60)
    for line in done.stdout.strip().splitlines():
        print(f"   {line}")
    assert done.returncode == 0, \
        f"the offer checks failed:\n{(done.stdout + done.stderr).strip()[-800:]}"
    print("✅ test_the_offer_in_the_client")


def test_a_pick_row_is_offered_disabled():
    """A pick row that is not wired goes out greyed with a reason, and a submit of one is
    refused before anything runs. Since M5d every A / C→A / X row is wired, so the check
    unwires Attack (C→A), Shove (A) and the long jump (X) for its duration."""
    saved = net_offer.WIRED
    net_offer.WIRED = frozenset()
    try:
        _check_unwired_rows_are_refused()
    finally:
        net_offer.WIRED = saved
    print("✅ test_a_pick_row_is_offered_disabled")


def _check_unwired_rows_are_refused():
    with _table() as t:
        t.start()
        with _ws(t.srv.port) as kira:
            kira.send_text(_auth_frame(t.credential(t.kira.id)))
            wire = _action_prompt(kira)
            rows = {o["id"]: o for o in wire["options"]}
            for aid in ("atk_action", "shove_push", "long_jump"):
                assert aid in rows, f"{aid} is not on Aria's offer: {sorted(rows)}"
                assert rows[aid]["enabled"] is False, f"{aid} was offered enabled"
                assert rows[aid].get("disabled_reason"), f"{aid} has no reason"
            assert rows["dodge"]["enabled"] is True
            kira.send_text(_submit(wire["id"], option="atk_action"))
            ack = _next(kira, "submit_ack")
        t.stop()
        assert ack["ok"] is False and ack["error"] == "bad_option", ack
        assert t.app._armed_slot(pending.Attack) == "", "a refused attack armed its pick"


def test_a_remote_dodge_then_a_fresh_offer():
    """End to end: Kira submits Dodge from the offer over a live socket. It runs as the DM's
    click would, and the next offer is a new prompt that no longer holds Dodge."""
    with _table() as t:
        aria = _idx(t.app, "Aria")
        t.start()
        with _ws(t.srv.port) as kira:
            kira.send_text(_auth_frame(t.credential(t.kira.id)))
            first = _action_prompt(kira)
            kira.send_text(_submit(first["id"], option="dodge"))
            ack = _next(kira, "submit_ack")
            assert ack["ok"] is True, ack
            second = _action_prompt(kira, exclude=(first["id"],))
        t.stop()
        assert t.app.action_used, "the remote Dodge did not spend the Action"
        assert t.app.bm.placed_agents[aria].conditions.dodging, "Aria is not dodging"
        enabled = {o["id"] for o in second["options"] if o["enabled"]}
        assert "dodge" not in enabled, "the fresh offer still holds Dodge"
        assert "end_turn" in enabled
    print("✅ test_a_remote_dodge_then_a_fresh_offer")


def test_end_turn_moves_the_offer():
    """Kira ends Aria's turn from the browser. The turn advances to Cyra, and the offer
    follows her controller: it is Wen's now, and Kira's socket hears no more of it.

    The second half is the DM advancing the turn directly, not through the panel, under a
    live offer. The offer must still not survive the turn change."""
    with _table() as t:
        app = t.app
        aria = _idx(app, "Aria")
        t.start()
        with _ws(t.srv.port) as kira:
            kira.send_text(_auth_frame(t.credential(t.kira.id)))
            first = _action_prompt(kira)
            kira.send_text(_submit(first["id"], option="end_turn"))
            ack = _next(kira, "submit_ack")
            assert ack["ok"] is True, ack
            _drain(kira, 0.3)
        t.stop()
        actor = app._current_agent_idx()
        assert actor == _idx(app, "Cyra"), "End Turn did not advance the turn to Cyra"
        offer = _offer(app)
        assert offer is not None and offer.owner == t.wen.id and offer.actor_idx == actor, \
            "the offer did not move to Wen"

    # The DM advances the turn with Kira's offer live, outside the panel.
    app, kira, _ = _aria_turn()
    offer = _offer(app)
    app._advance_turn()
    _frame(app)
    now = _offer(app)
    assert not offer.is_live, "Kira's offer outlived her turn"
    assert now is not None and now.owner != kira.id, "the offer did not follow the turn"

    # And onto a DM-controlled token, where it goes to nobody.
    _goto(app, "Skarn")
    _frame(app)
    assert _offer(app) is None, "the DM's turn carries an offer"
    print("✅ test_end_turn_moves_the_offer")


def test_a_door_beside_the_token():
    """A door next to Aria puts a Door row under Movement on Kira's offer. Choosing it asks
    Kira the door menu; Open opens the door, and the fresh offer says so. A door out of
    reach puts no row on the offer."""
    from helpers import can_place_agent
    import rpg_battle_map as rpg
    app, kira, wen = _aria_turn()
    aria = _idx(app, "Aria")
    o = app.bm.placed_agents[aria].origin
    far = next(rpg.Cell(c, r) for r in range(app.bm.grid_rows) for c in range(app.bm.grid_cols)
               if max(abs(c - o.col), abs(r - o.row)) > 3
               and can_place_agent(app.bm, rpg.Cell(c, r), 1))
    app.bm.add_door(far, False, False, 15, False)
    _frame(app)
    assert not any(o_.id.startswith(net_offer.DOOR_PREFIX) for o_ in _offer(app).options)

    near = next(rpg.Cell(o.col + dc, o.row + dr) for dc in (-1, 0, 1) for dr in (-1, 0, 1)
                if (dc or dr) and can_place_agent(app.bm, rpg.Cell(o.col + dc, o.row + dr), 1))
    did = app.bm.add_door(near, False, False, 15, False)
    _frame(app)
    offer = _offer(app)
    rows = {o_.id: o_ for o_ in offer.options}
    row = rows[f"{net_offer.DOOR_PREFIX}{did}"]
    assert row.label == "Door (closed)" and row.enabled and row.group == "movement", row
    assert app.prompts.submit(offer.id, Response(option=row.id), kira.id).ok

    menu = app.prompts.live
    assert menu is not None and menu.title == "Door" and menu.owner == kira.id, menu
    pick = next(o_ for o_ in menu.options if o_.label == "Open door")
    assert app.prompts.submit(menu.id, Response(option=pick.id), kira.id).ok
    assert app._door_by_id(did).open, "the door did not open"
    _frame(app)
    rows = {o_.id: o_ for o_ in _offer(app).options}
    assert rows[f"{net_offer.DOOR_PREFIX}{did}"].label == "Door (open)"
    print("✅ test_a_door_beside_the_token")


if __name__ == "__main__":
    # `_start_combat` truncates the live session's logs in the cwd; put them back.
    _saved = _preserve_cwd_logs()
    try:
        test_the_class_table_is_the_dispatch()
        test_the_pick_predicate_covers_the_clear()
        test_no_offer_on_a_dm_or_npc_turn()
        test_the_dm_console_does_not_draw_the_offer()
        test_a_dm_click_away_keeps_the_offer()
        test_a_pause_withdraws_the_offer()
        test_a_dm_click_takes_over()
        test_the_wire_never_carries_dm_tools()
        test_a_pick_row_is_offered_disabled()
        test_a_remote_dodge_then_a_fresh_offer()
        test_end_turn_moves_the_offer()
        test_the_offer_carries_the_dm_look()
        test_the_offer_is_in_the_dm_draw_order()
        test_the_offer_in_the_client()
        test_a_door_beside_the_token()
    finally:
        _restore_cwd_logs(_saved)
    print("\n✅ All offer tests passed!")
