#!/usr/bin/env python3
"""The encounter printer, tools/print_encounter.py (NPC_LEARNING_PLAN.md Step 5d.4, E16).

A recorded arena batch prints as one line per turn under round headers, and its nested JSON
holds every roll, damage row and effect of the encounter exactly once. Hand-built rows check
the E16 shorthand: plain, advantage and disadvantage d20s (kept face starred), a replaced d20,
saves, crits, resistance, and --verbose naming modifiers (a Bless d4 as ``+1d4(3)[Bless]``).
"""

import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import warnings

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import arena

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import print_encounter as pe   # noqa: E402


def _print(argv) -> str:
    buf = io.StringIO()
    with warnings.catch_warnings(), contextlib.redirect_stdout(buf):
        warnings.simplefilter("ignore")
        assert pe.main(argv) == 0
    return buf.getvalue()


def _walk_rolls(rolls, out):
    for r in rolls:
        out.append(r["roll"])
        _walk_rolls(r.get("rolls", []), out)


def _walk_segs(segs, rolls, hp, effects):
    for s in segs:
        _walk_rolls(s["rolls"], rolls)
        hp += s.get("hp", [])
        effects += s["effects"]
        for r in s["rolls"]:
            stack = [r]
            while stack:
                x = stack.pop()
                hp += x.get("hp", [])
                stack += x.get("rolls", [])
        _walk_segs(s["reactions"], rolls, hp, effects)


# ── A real batch, end to end ────────────────────────────────────────────────
def test_batch_prints():
    tmp = tempfile.mkdtemp(prefix="print_enc_")
    try:
        d = os.path.join(tmp, "b")
        with contextlib.redirect_stdout(io.StringIO()):
            arena.main(["run", "--episodes", "3", "--jobs", "1", "--seed", "11",
                        "--record", d, "--out", os.path.join(tmp, "o.jsonl")])
        listing = _print([d, "--list"]).splitlines()
        assert len(listing) == 3 and listing[0].startswith("b:0 "), listing
        ds = pe.es.open_batches(d)
        for k in range(3):
            eid = pe.resolve_encounter(ds, str(k))
            data = pe.load(ds, eid)
            text = _print([d, "-e", str(k)])
            lines = text.splitlines()
            assert lines[0].startswith(eid + " "), lines[0]
            assert any(ln.startswith("Initiative: ") for ln in lines), k
            rounds = sorted({t["round"] for t in data["turns"]})
            assert sum(ln.startswith("── Round ") for ln in lines) == len(rounds), k
            start = next(i for i, ln in enumerate(lines) if ln.startswith("── Round 1"))
            turn_lines = [ln for ln in lines[start:] if not ln.startswith("── ")]
            assert len(turn_lines) == len(data["turns"]), (k, len(turn_lines), len(data["turns"]))
            names = {c["agent"]: c["name"] for c in data["creatures"]}
            for ln, t in zip(turn_lines, sorted(data["turns"], key=lambda t: t["turn"])):
                assert ln.startswith(names[t["actor"]] + ": "), (ln, t)
            # Every HP change shows up as before→after.
            for dmg in data["damage"]:
                assert f"{names[dmg['target']]} {dmg['hp_before']}→{dmg['hp_after']}" in text, dmg
            verbose = _print([d, "-e", str(k), "--verbose"])
            assert "[ability " in verbose or "[proficiency " in verbose, k
            # JSON: every roll, damage row and effect exactly once.
            j = json.loads(_print([d, "-e", eid, "--json"]))
            assert j["encounter"]["encounter_id"] == eid
            rolls, hp, effects = [], [], list(j["before_effects"])
            _walk_rolls(j["before_turns"], rolls)
            for rnd in j["rounds"]:
                for t in rnd["turns"]:
                    _walk_segs(t["segments"], rolls, hp, effects)
                    effects += t["effects"]          # effects outside any segment
            assert sorted(rolls) == sorted(r["roll"] for r in data["rolls"]), k
            assert len(hp) == len(data["damage"]), (k, len(hp), len(data["damage"]))
            assert len(effects) == len(data["effects"]), (k, len(effects), len(data["effects"]))
            assert sum(len(r["turns"]) for r in j["rounds"]) == len(data["turns"])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_batch_prints passed")


# ── The E16 shorthand on hand-built rows ────────────────────────────────────
def _roll(roll, kind, **kw):
    r = {"roll": roll, "turn": 0, "segment": 1, "parent": -1, "kind": kind, "label": "",
         "ability": "", "roller": 0, "target": 1, "dice_sides": [], "dice_faces": [], "kept": 0,
         "adv": 0, "adv_sources": [], "dis_sources": [], "total": 0, "target_number": 0,
         "result": "", "crit": False, "nat1": False, "damage_types": [], "damage_amounts": [],
         "damage_mults": []}
    r.update(kw)
    return r


def _enc(rolls, mods=(), repl=(), damage=(), effects=(), segs=None):
    segs = segs or [{"segment": 1, "turn": 0, "parent": -1, "kind": "Action", "actor": 0,
                     "action": "Attack", "spell": "", "slot_level": -1, "targets": [1],
                     "path": [], "mode": "", "feet": 0}]
    return pe.Encounter({
        "encounters": [{"encounter_id": "t:0"}],
        "creatures": [{"agent": 0, "name": "Karlach"}, {"agent": 1, "name": "Zombie"}],
        "turns": [{"turn": 0, "round": 0, "actor": 0, "driver": "npc"}],
        "segments": segs, "rolls": list(rolls),
        "modifiers": [{"roll": r, "name": n, "value": v} for r, n, v in mods],
        "replacements": [dict(zip(("roll", "from", "to", "source", "by"), x)) for x in repl],
        "damage": list(damage), "effects": list(effects), "decisions": []})


def test_shorthand():
    atk = _roll(0, "attack", label="Greataxe", dice_sides=[20], dice_faces=[14], kept=14,
                total=21, target_number=8, result="hit")
    dmg = _roll(1, "damage", parent=0, label="Greataxe", dice_sides=[12], dice_faces=[6],
                total=11, damage_types=["Slashing"], damage_amounts=[6], damage_mults=[1.0])
    hp = {"roll": 1, "turn": 0, "segment": 1, "source": 0, "target": 1, "type": "Slashing",
          "amount": 11, "mult": 1.0, "temp_absorbed": 0, "hp_before": 22, "hp_after": 11}
    mods = [(0, "ability", 4), (0, "proficiency", 3), (1, "ability", 3), (1, "Rage", 2)]
    e = _enc([atk, dmg], mods, damage=[hp])
    line = pe.Text(e, False).turn(e.turns[0])
    assert line == ("Karlach: Action: Greataxe on Zombie [d20(14)+7 = 21 vs AC 8 → hit; "
                    "1d12(6)+3+2 = 11 slashing (Zombie 22→11)]"), line

    t = pe.Text(_enc([]), False)
    adv = _roll(0, "attack", dice_sides=[20, 20], dice_faces=[14, 7], kept=14, adv=1, total=19)
    dis = _roll(1, "attack", dice_sides=[20, 20], dice_faces=[14, 7], kept=7, adv=-1, total=12)
    t.e.mods[0] = t.e.mods[1] = [("ability", 5)]
    assert t._d20_text(adv) == "adv(14*,7)+5 = 19", t._d20_text(adv)
    assert t._d20_text(dis) == "dis(14,7*)+5 = 12", t._d20_text(dis)

    port = _roll(0, "save", label="Hold Person", ability="WIS", roller=1, dice_sides=[20],
                 dice_faces=[4], kept=17, total=17, target_number=14, result="success")
    e = _enc([port], repl=[(0, 4, 17, "Portent", 0)])
    s = pe.Text(e, False).roll(port)
    assert s == "Zombie WIS save (Hold Person) d20(4→17 Portent by Karlach) = 17 vs DC 14 → success", s

    save = _roll(0, "save", ability="DEX", roller=1, dice_sides=[20], dice_faces=[9], kept=9,
                 total=10, target_number=14, result="fail")
    e = _enc([save], [(0, "DEX save", 1)])
    assert pe.Text(e, False).roll(save, with_label=False) == "Zombie DEX save d20(9)+1 = 10 vs DC 14 → fail"

    crit = _roll(0, "damage", dice_sides=[6] * 4, dice_faces=[3, 5, 1, 6], total=18, crit=True,
                 damage_types=["Slashing"], damage_mults=[1.0])
    res = _roll(1, "damage", dice_sides=[6, 6], dice_faces=[3, 5], total=5,
                damage_types=["Fire"], damage_mults=[0.5])
    e = _enc([crit, res], [(0, "ability", 3), (1, "ability", 3)])
    t = pe.Text(e, False)
    assert t.roll(crit, with_label=False) == "crit 4d6(3,5,1,6)+3 = 18 slashing", t.roll(crit)
    assert t.roll(res, with_label=False) == "2d6(3,5)+3 = 11 → 5 (resist) fire", t.roll(res)

    bless = _roll(0, "attack", dice_sides=[20, 4], dice_faces=[12, 3], kept=12, total=20)
    e = _enc([bless], [(0, "STR", 3), (0, "prof", 2), (0, "Bless", 3)])
    v = pe.Text(e, True)._d20_text(bless)
    assert v == "d20(12)+5[STR 3, prof 2] +1d4(3)[Bless] = 20", v
    assert pe.Text(e, False)._d20_text(bless) == "d20(12)+8 = 20"
    print("✅ test_shorthand passed")


if __name__ == "__main__":
    test_shorthand()
    test_batch_prints()
