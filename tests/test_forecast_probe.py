#!/usr/bin/env python3
"""The forecast probe (WIN_PROB_PLAN.md W2d, L9; tools/forecast_probe.py).

A spec scene (tools/scenario.py ``build`` + ``stats``) loads through the DM console's Load…, and
the probe prints the spec's pieces: the advantage source, Bless's d4, the crit range, the
resistance with the primary-type rounding, and the forecast's own P(hit). The spec binding's
numbers agree with forecast_attack / forecast_save.
"""

import json
import os
import shutil
import sys
import tempfile

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

_REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_REPO, "tools"))

import forecast_probe        # noqa: E402
import scenario              # noqa: E402

SPEC = {"map": "gui/TestGrid12x12.png", "round": 1, "turn": "Brisa", "creatures": [
    {"build": {"subclass": "Fighter.Champion", "role": "DEF", "level": 5}, "name": "Brisa",
     "cell": [5, 5], "initiative": 20, "stats": {"blessed": True}},
    {"monster": "Ghost", "name": "Ghost", "side": "npc", "cell": [6, 5], "initiative": 5,
     "conditions": ["restrained"]},
    {"build": {"subclass": "Wizard.Evoker", "role": "MT", "level": 5}, "name": "Ilsa",
     "cell": [1, 1], "initiative": 10}]}


def test_probe_prints_the_pieces():
    tmp = tempfile.mkdtemp()
    try:
        path = os.path.join(tmp, "probe1.json")
        with open(path, "w") as f:
            json.dump(SPEC, f)
        assert scenario.main(["spec", path]) == 0
        out_dir = os.path.join(tmp, "probe1")
        with open(os.path.join(out_dir, "probe1_agents.json")) as f:
            rec = {a["name"]: a for a in json.load(f)["agents"]}
        assert rec["Brisa"]["stats"]["blessed"] is True          # the stats override is saved

        app = forecast_probe.load_scene(out_dir)
        bm, eng = app.bm, app.combat
        a, t = forecast_probe.agent_index(bm, "Brisa"), forecast_probe.agent_index(bm, "Ghost")
        spec = eng.forecast_attack_spec(bm, a, t, 0)
        f = eng.forecast_attack(bm, a, t, 0)
        assert spec["valid"] and f["valid"]
        assert spec["adv"]["adv"] and f["advantage"]
        assert [b["sides"] for b in spec["to_hit"]["bonus_dice"]] == [4]
        assert spec["to_hit"]["crit_threshold"] == 19
        g = spec["damage"]["groups"][0]
        assert g["type"] == "Slashing" and abs(g["mult"] - 0.5) < 1e-6 and g["primary"]
        assert spec["damage_crit"]["groups"][0]["num_dice"] == 2 * g["num_dice"]

        text = forecast_probe.probe(out_dir, "Brisa", "Ghost")
        for piece in ("restrained", "1d4 Bless", "crit on 19–20", "×0.5 (resistant)",
                      f"P(hit) {f['p_hit']:.4f}", f"P(crit) {f['p_crit']:.4f}"):
            assert piece in text, (piece, text)

        # A save spell: the spec's DC and the forecast agree, one block per target.
        st = eng.get_agent_spells(bm, forecast_probe.agent_index(bm, "Ilsa"))
        fb = [i for i, s in enumerate(st) if s.name == "Fireball"]
        assert fb, [s.name for s in st]
        c = forecast_probe.agent_index(bm, "Ilsa")
        ss = eng.forecast_spell_spec(bm, c, t, fb[0], 3)
        fs = eng.forecast_save(bm, c, t, fb[0], 3)
        assert ss["kind"] == "save" and ss["ability"] == "DEX" and ss["valid"] and fs["valid"]
        text = forecast_probe.probe(out_dir, "Ilsa", "Ghost,Brisa", "Fireball", 3)
        assert text.count("Spell: Ilsa casts Fireball") == 2, text
        assert f"P(fail) {fs['p_fail']:.4f}" in text, text

        try:
            forecast_probe.agent_index(bm, "Nobody")
            raise AssertionError("an unknown name was accepted")
        except forecast_probe.ProbeError as e:
            assert "Brisa" in str(e)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_probe_prints_the_pieces passed")


if __name__ == "__main__":
    test_probe_prints_the_pieces()
