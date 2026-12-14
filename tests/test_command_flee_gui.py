#!/usr/bin/env python3
"""Command (Flee/Approach) in the action panel: the creature spends its turn moving away from (or
toward) the caster, so its only Action is Dash and it takes no Bonus Action (Suggestion, Mass
Suggestion and Geas reuse the same CommandFlee condition). Before the fix the panel only restricted its movement, like Frightened's
"can't move closer" rule, and left every Action and Bonus Action open.
"""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg

from test_action_menu import _app, _group
from test_combat_panel import _idx, _goto


def _command(app, idx, caster_idx, name):
    c = rpg.ActiveAgentCondition()
    c.agent_idx = idx
    c.caster_idx = caster_idx
    c.condition_name = name
    c.turns_remaining = 1
    c.save_repeat_turns = -1
    app.combat.add_agent_condition(app.bm, c)


def _check_dash_only(name):
    app = _app()
    aria = _goto(app, "Aria")
    assert "atk_action" in _group(app, aria, "action"), "baseline: Aria can attack"
    assert _group(app, aria, "bonus"), "baseline: Aria has Bonus Actions"
    assert app.combat.command_move_source(aria) == -1
    _command(app, aria, _idx(app, "Skarn"), name)
    assert app.combat.command_move_source(aria) == _idx(app, "Skarn")
    assert _group(app, aria, "action") == ["dash"], _group(app, aria, "action")
    assert _group(app, aria, "bonus") == [], _group(app, aria, "bonus")


def test_command_flee_dash_only():
    _check_dash_only("CommandFlee")
    print("✅ test_command_flee_dash_only")


def test_command_approach_dash_only():
    _check_dash_only("CommandApproach")
    print("✅ test_command_approach_dash_only")


if __name__ == "__main__":
    test_command_flee_dash_only()
    test_command_approach_dash_only()
    print("All Command (Flee/Approach) GUI tests passed.")
