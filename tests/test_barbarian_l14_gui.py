#!/usr/bin/env python3
"""GUI hooks for the Barbarian subclass features whose engine side was done but unreachable:

  • Zealot L14     — Rage of the Gods: a free button while raging (Rage has spent the Bonus Action)
  • World Tree L14 — Travel along the Tree: a Bonus Action cell pick, 60 ft or 150 ft once per Rage
  • Berserker L10  — Retaliation: a defender reaction prompt after an adjacent creature damages them

The engine halves are covered by `test_barbarian_l14.py`; this suite checks the offer, the click
and the prompt. The scene is `test_combat_panel.py`'s, through `test_action_menu._app`.
"""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import math

import rpg_battle_map as rpg

from actions import ECONOMY_FREE
from menus import reactions
from test_action_menu import _app, _ids, _by_id, _draw, _click_action
from test_combat_panel import _idx, _reclass, _set_conditions

CC = rpg.CharacterClass
BS = rpg.BarbianSubclass


def _cond(app, idx):
    return app.combat.get_agent_conditions(app.bm, idx)


def _rage(app, idx):
    """Rage through its own button, the way the table does (it pays the Bonus Action)."""
    _draw(app)
    _click_action(app, "rage")
    assert _cond(app, idx).raging, "Rage did not start"


def test_rage_of_the_gods_is_free_and_once():
    app = _app()
    cyra = _reclass(app, "Cyra", CC.Barbarian, 14, barbarian_subclass=BS.Zealot)
    assert _by_id(app, cyra).get("rage_of_the_gods") is None
    assert "rage_of_the_gods" not in _ids(app, cyra), "offered before raging"
    _rage(app, cyra)
    assert app.bonus_used, "Rage should have spent the Bonus Action"
    a = _by_id(app, cyra).get("rage_of_the_gods")
    assert a is not None, "must survive the spent Bonus Action"
    assert a.economy == ECONOMY_FREE, a.economy
    _draw(app)
    _click_action(app, "rage_of_the_gods")
    assert _cond(app, cyra).rage_of_gods_active, "the click did not reach the engine"
    s = app.combat.get_agent_stats(app.bm, cyra)
    assert s.rage_of_gods_used and s.speed_fly >= s.speed_walk
    assert "rage_of_the_gods" not in _ids(app, cyra), "once per Long Rest"
    print("✅ test_rage_of_the_gods_is_free_and_once")


def test_rage_of_the_gods_needs_zealot_14():
    app = _app()
    cyra = _reclass(app, "Cyra", CC.Barbarian, 13, barbarian_subclass=BS.Zealot)
    _rage(app, cyra)
    assert "rage_of_the_gods" not in _ids(app, cyra)
    cyra = _reclass(app, "Cyra", CC.Barbarian, 14, barbarian_subclass=BS.Berserker)
    _rage(app, cyra)
    assert "rage_of_the_gods" not in _ids(app, cyra)
    print("✅ test_rage_of_the_gods_needs_zealot_14")


def _teleport_to_band(app, idx, lo_ft, hi_ft):
    """Click cells whose distance falls in (lo_ft, hi_ft] until the pick resolves; return the
    distance travelled. A refused cell leaves the pick armed and changes nothing."""
    pt = app.bm.placed_agents[idx]
    oc, orow = pt.origin.col, pt.origin.row
    cells = []
    for dr in range(-31, 32):
        for dc in range(-31, 32):
            d = math.hypot(dc, dr) * 5.0
            if lo_ft < d <= hi_ft:
                cells.append((d, oc + dc, orow + dr))
    for d, c, r in sorted(cells, reverse=True):
        if c < 0 or r < 0:
            continue
        app.resolve_pick(rpg.Cell(c, r))
        if not app._picking("travel_along_tree"):
            moved = app.bm.placed_agents[idx].origin
            assert (moved.col, moved.row) == (c, r)
            return d
    raise AssertionError(f"no legal cell in ({lo_ft}, {hi_ft}] ft")


def test_travel_along_the_tree():
    app = _app()
    cyra = _reclass(app, "Cyra", CC.Barbarian, 14, barbarian_subclass=BS.WorldTree)
    assert "travel_along_tree" not in _ids(app, cyra), "offered before raging"
    _rage(app, cyra)
    app.bonus_used = False                  # a later turn of the same Rage
    a = _by_id(app, cyra)["travel_along_tree"]
    assert "60/150 ft" in a.label, a.label

    # Short jump: the 150-ft use stays.
    _draw(app)
    _click_action(app, "travel_along_tree")
    assert app._picking("travel_along_tree")
    d = _teleport_to_band(app, cyra, 30.0, 60.0)
    assert d <= 60.0 and app.bonus_used
    assert not _cond(app, cyra).world_tree_long_teleport_used
    assert "travel_along_tree" not in _ids(app, cyra), "the Bonus Action is spent"

    # The scene is 11×11 cells (55 ft a side), too small to land a >60-ft jump reliably, so
    # the long jump's engine half is `test_barbarian_l14.py`'s. Here: a far click must ask the
    # engine for the long jump, and a near one must not.
    calls = []
    real = app.combat

    class _Rec:
        def __getattr__(self, name):
            return getattr(real, name)

        def travel_along_tree(self, bm, i, c, r, long_range=False):
            calls.append(long_range)
            return False                       # refused: nothing moves, the pick stays

    app.bonus_used = False
    _draw(app)
    _click_action(app, "travel_along_tree")
    app.combat = _Rec()
    try:
        o = app.bm.placed_agents[cyra].origin
        app.resolve_pick(rpg.Cell(o.col + 13, o.row))      # 65 ft
        app.resolve_pick(rpg.Cell(o.col + 2, o.row))       # 10 ft
    finally:
        app.combat = real
    assert calls == [True, False], calls
    assert app._picking("travel_along_tree"), "a refused cell must leave the pick armed"

    # With the long jump spent, the label shows only 60 ft.
    _set_conditions(app, cyra, world_tree_long_teleport_used=True)
    assert "(60 ft)" in _by_id(app, cyra)["travel_along_tree"].label
    now = app.bm.placed_agents[cyra].origin

    # Clicking yourself cancels with nothing spent.
    app.resolve_pick(rpg.Cell(now.col, now.row))
    assert not app._picking("travel_along_tree") and not app.bonus_used
    print("✅ test_travel_along_the_tree")


def _offer(app, berserker, attacker):
    _set_conditions(app, berserker, retaliation_available=True,
                    retaliation_target_idx=attacker, reaction_used=False)
    continued, logged = [], []
    app._continue_attack_sequence_after_rider = lambda idx: continued.append(idx)
    reactions.offer_retaliation(app, attacker, berserker, "Skarn", "Cyra", "Skarn→Cyra: HIT 7")
    p = app.prompts.live
    assert p is not None and p.kind == "reaction"
    return continued, p


def test_retaliation_strikes_back():
    app = _app()
    cyra = _reclass(app, "Cyra", CC.Barbarian, 10, barbarian_subclass=BS.Berserker)
    skarn = _idx(app, "Skarn")
    continued, _ = _offer(app, cyra, skarn)
    assert app.prompts.choose_label("Retaliation — melee attack back (reaction)").ok
    c = _cond(app, cyra)
    assert c.reaction_used and not c.retaliation_available, "the reaction was not spent"
    assert continued == [skarn], "the attacker's sequence did not continue"
    print("✅ test_retaliation_strikes_back")


def test_retaliation_skip_spends_nothing():
    app = _app()
    cyra = _reclass(app, "Cyra", CC.Barbarian, 10, barbarian_subclass=BS.Berserker)
    skarn = _idx(app, "Skarn")
    continued, _ = _offer(app, cyra, skarn)
    assert app.prompts.choose_label("Skip").ok
    c = _cond(app, cyra)
    assert not c.reaction_used, "Skip spent the reaction"
    assert not c.retaliation_available and c.retaliation_target_idx == -1, "stale offer left"
    assert continued == [skarn]
    print("✅ test_retaliation_skip_spends_nothing")


if __name__ == "__main__":
    test_rage_of_the_gods_is_free_and_once()
    test_rage_of_the_gods_needs_zealot_14()
    test_travel_along_the_tree()
    test_retaliation_strikes_back()
    test_retaliation_skip_spends_nothing()
    print("\n✅ All Barbarian L14 GUI tests passed!")
