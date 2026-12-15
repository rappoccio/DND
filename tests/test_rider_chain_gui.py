#!/usr/bin/env python3
"""On-hit prompt chain (live check 2026-12-14): a class rider that chains the feat and Mastery
prompts (Divine Smite, Brutal Strike, …) must treat a dismissal (click away / Esc) as Skip.
Before the fix a dismissed Divine Smite dropped Shield Bash, and a dismissed Brutal Strike
dropped the Charge Attack, with their flags still set."""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg

import app_attacks
import gui_driver
import pending
from test_action_menu import _app
from test_combat_panel import _idx, _reclass
from test_feats import _mk_weapon

C = rpg.Cell
CC = rpg.CharacterClass


def _labels(app):
    cm = app.context_menu
    return [l for l, _ in cm.items] if cm and cm.items else []


def _scene(cls, level, feats, shield, dist, reckless=False):
    app = _app()
    a = _reclass(app, "Aria", cls, level)
    t = _idx(app, "Skarn")
    app.combat.begin_turn(app.bm, a)
    s = app.combat.get_agent_stats(app.bm, a)
    for f in feats:
        s.add_feat(f)
    s.speed_walk = 40
    if cls == CC.Paladin:
        sl = list(s.spell_slots_remaining); sl[:3] = [4, 3, 3]; s.spell_slots_remaining = sl
    app.combat.set_agent_stats(app.bm, a, s)
    ws = [_mk_weapon("Longsword")]
    if shield:
        sh = rpg.Weapon(); sh.name = "Shield"; sh.is_shield = True; sh.ac_bonus = 2
        ws.append(sh)
    app.combat.set_agent_weapons(app.bm, a, ws)
    ts = app.combat.get_agent_stats(app.bm, t); ts.hp_max = ts.hp_cur = 500; ts.base_ac = 5
    app.combat.set_agent_stats(app.bm, t, ts)
    ao = app.bm.placed_agents[a].origin
    assert app.bm.set_agent_position(t, C(ao.col + dist, ao.row))
    c = app.combat.get_agent_conditions(app.bm, a)
    c.raging = reckless; c.reckless_attack = reckless
    c.brutal_strike_declared = reckless   # 2024: Brutal Strike is declared before the roll
    app.combat.set_agent_conditions(app.bm, a, c)
    app.bm.placed_agents[a].init_movement(40)
    if dist > 1:
        app.combat.begin_move(app.bm, a, C(ao.col + dist - 1, ao.row), rpg.MovementType.Walk)
    return app, a, t


def _hit_then_dismiss(make, first_prompt, then_prompt, tries=40):
    for _ in range(tries):
        app, a, t = make()
        app.attack_seq.slot = "action"; app.attack_seq.remaining = 2; app.attack_seq.weapon_idx = 0
        app.pending = pending.Attack("action")
        app_attacks.resolve_combat_attack(app, t)
        r = app.combat.last_attack_result()
        if not r.hit or r.critical:
            continue
        L = _labels(app)
        assert L and L[0].startswith(first_prompt), L
        gui_driver.click_away(app)
        L = _labels(app)
        assert L and L[0].startswith(then_prompt), f"dismissing {first_prompt} lost {then_prompt}: {L}"
        return
    raise AssertionError("no plain hit landed")


def test_dismissed_divine_smite_keeps_shield_bash():
    _hit_then_dismiss(lambda: _scene(CC.Paladin, 20, ["Shield Master"], True, 1),
                      "Divine Smite", "Shield Bash")
    print("✅ test_dismissed_divine_smite_keeps_shield_bash")


def test_dismissed_brutal_strike_keeps_charge():
    _hit_then_dismiss(lambda: _scene(CC.Barbarian, 9, ["Charger"], False, 4, reckless=True),
                      "Forceful Blow", "Charge")
    print("✅ test_dismissed_brutal_strike_keeps_charge")


if __name__ == "__main__":
    test_dismissed_divine_smite_keeps_shield_bash()
    test_dismissed_brutal_strike_keeps_charge()
    print("All rider-chain GUI tests passed.")
