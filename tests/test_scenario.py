#!/usr/bin/env python3
"""Scenario files (WIN_PROB_PLAN.md W1, S1–S8; tools/scenario.py).

A spec builds the scene it asks for (HP, conditions, slots, initiative, whose turn); a fork
of a seeded arena episode at turn N reproduces the trace's snapshot; a changed seed is
refused by the divergence check; the folder loads through ``on_load_path_chosen`` and the
fight resumes on the right actor, its turn started; Playback's "Fork here" runs the fork
as a subprocess and names the folder.
"""

import json
import os
import shutil
import sys
import tempfile

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

_REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_REPO, "tools"))

import arena                 # noqa: E402
import playback              # noqa: E402
import scenario              # noqa: E402
import sim_trace             # noqa: E402
import app_persist           # noqa: E402

MAP = "gui/TestGrid12x12.png"


def _load(agents_path: str):
    """A fresh DM console on the scenario's PNG, then Table → Load… on its agents file."""
    from main import App
    base = os.path.dirname(agents_path)
    png = os.path.join(base, os.path.basename(base) + ".png")
    app = App(png, seed=0)
    app.autosave_enabled = False
    app_persist.on_load_path_chosen(app, agents_path)
    return app


def _files(out_dir: str) -> list[str]:
    name = os.path.basename(out_dir)
    return [os.path.join(out_dir, name + s) for s in
            (".png", "_agents.json", "_terrain.json", "_combat.json")]


def _caster() -> tuple[str, int]:
    """A PC in the tracked party with at least two level-1 slots."""
    ar = arena.arena()
    pcs = arena.load_party_source("maps/TestDNDMap_agents.json")
    bm, eng = ar.load_board(MAP, None, 0)
    for k, p in enumerate(pcs):
        rec = dict(p, col=1 + (k % 5) * 2, row=1 + (k // 5) * 2, faction=arena.PC_FACTION)
        ar.load_agents([rec])
        st = eng.get_agent_stats(ar.app.bm, 0)
        if st.spell_slots_max[0] >= 2:
            return p["name"], st.spell_slots_max[0]
    raise AssertionError("no caster in maps/TestDNDMap_agents.json")


# ── spec (S6) ────────────────────────────────────────────────────────────────
def test_spec_builds_and_loads_the_scene():
    caster, slots1 = _caster()
    tmp = tempfile.mkdtemp()
    try:
        spec = {"map": MAP, "round": 2, "turn": "Gob B", "creatures": [
            {"monster": "Goblin Warrior", "name": "Gob A", "side": "npc", "cell": [8, 3],
             "hp": 3, "conditions": ["prone"], "initiative": 5},
            {"pc": f"maps/TestDNDMap_agents.json#{caster}", "cell": [3, 3],
             "slots_used": {"1": 1}, "initiative": 20},
            {"monster": "Goblin Warrior", "name": "Gob B", "side": "npc", "cell": [8, 6],
             "conditions": {"poisoned": True}, "initiative": 12}]}
        spec_path = os.path.join(tmp, "spec1.json")
        with open(spec_path, "w") as f:
            json.dump(spec, f)
        assert scenario.main(["spec", spec_path]) == 0        # S6: the folder sits beside it
        out = os.path.join(tmp, "spec1")
        assert all(os.path.exists(p) for p in _files(out)), os.listdir(out)
        with open(_files(out)[3]) as f:
            doc = json.load(f)
        assert doc["turn_start_pending"] and doc["scenario"]["kind"] == "spec"

        app = _load(_files(out)[1])
        bm, eng = app.bm, app.combat
        names = [pt.name for pt in bm.placed_agents]
        idx = {n: i for i, n in enumerate(names)}
        assert app.combat_active
        order = [names[e.agent_idx] for e in app.initiative_order]
        assert order == [caster, "Gob B", "Gob A"], order
        assert [e.total for e in app.initiative_order] == [20, 12, 5]
        # Whose turn, and its turn has started (S3): the actor is the one turn start armed.
        assert names[app.initiative_order[app.turn_idx].agent_idx] == "Gob B"
        assert app.round_num == 1
        assert app._turn_start_idx == idx["Gob B"]
        assert eng.get_agent_stats(bm, idx["Gob A"]).hp_cur == 3
        assert eng.get_agent_conditions(bm, idx["Gob A"]).prone
        assert eng.get_agent_conditions(bm, idx["Gob B"]).poisoned
        st = eng.get_agent_stats(bm, idx[caster])
        assert st.spell_slots_remaining[0] == slots1 - 1, list(st.spell_slots_remaining)
        assert (bm.placed_agents[idx["Gob A"]].origin.col,
                bm.placed_agents[idx["Gob A"]].origin.row) == (8, 3)
        # S4: the PC is DM-driven, the NPCs automated at a GUI level.
        assert not bm.is_agent_npc_automated(idx[caster])
        assert bm.is_agent_npc_automated(idx["Gob A"])
        assert bm.get_agent_npc_automation_difficulty(idx["Gob A"]) <= 4

        # A bad spec is refused, and says why.
        bad = dict(spec, creatures=[dict(spec["creatures"][0], conditions=["levitating"])])
        try:
            scenario.build_spec(bad, os.path.join(tmp, "bad"))
            raise AssertionError("an unknown condition was accepted")
        except scenario.Refused as e:
            assert "levitating" in str(e)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_spec_builds_and_loads_the_scene passed")


# ── fork (S5) ────────────────────────────────────────────────────────────────
def _episode(tmp):
    ar = arena.arena()
    sc = arena.generate_scenario(4242)
    path = os.path.join(tmp, "arena.jsonl")
    ar.run_episode(sc, 99, trace_path=path)
    tr = sim_trace.load_trace(path)
    assert tr.header["terrain"] == sc.terrain        # S5: the header has the terrain
    return path, tr, playback.playable_turns(tr)


def test_fork_reproduces_the_trace_and_loads():
    tmp = tempfile.mkdtemp()
    try:
        path, tr, turns = _episode(tmp)
        assert len(turns) >= 6, len(turns)
        n = len(turns) // 2 + 1
        rec = turns[n - 1]
        out = os.path.join(tmp, "fork")
        agents_path = scenario.fork_trace(path, n, out)
        assert agents_path == _files(out)[1]
        assert all(os.path.exists(p) for p in _files(out))
        with open(_files(out)[3]) as f:
            doc = json.load(f)
        assert doc["round_num"] == rec.round
        assert doc["initiative_order"][doc["turn_idx"]]["agent_idx"] == rec.actor
        assert doc["scenario"] == {"kind": "fork", "trace": path, "turn": n, "seed": 99,
                                   "npc_policy": "level4", "pc_mode": "Heuristic"}

        app = _load(agents_path)
        bm, eng = app.bm, app.combat
        assert app.combat_active and app.round_num == rec.round
        assert app.initiative_order[app.turn_idx].agent_idx == rec.actor
        assert app._turn_start_idx == rec.actor
        for i, s in rec.snapshot.items():
            pt = bm.placed_agents[i]
            assert (pt.origin.col, pt.origin.row) == tuple(int(v) for v in s["pos"]), pt.name
            if i != rec.actor:        # the actor's turn start may tick it (regen, ongoing)
                assert eng.get_agent_stats(bm, i).hp_cur == s["hp"], pt.name
        for i, pt in enumerate(bm.placed_agents):
            if pt.faction == arena.PC_FACTION:
                assert not bm.is_agent_npc_automated(i), pt.name
            elif not pt.removed_from_play:
                assert bm.is_agent_npc_automated(i), pt.name
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_fork_reproduces_the_trace_and_loads passed")


def test_divergence_is_refused():
    tmp = tempfile.mkdtemp()
    try:
        path, tr, turns = _episode(tmp)
        n = len(turns)
        try:          # mid-fight: the snapshot (or the actor) differs
            scenario.fork_trace(path, n // 2 + 1, os.path.join(tmp, "x"), seed=100)
            raise AssertionError("a re-run with another seed was not refused")
        except scenario.Refused as e:
            assert "diverged at turn" in str(e) or "diverged: turn" in str(e), e
        try:          # the last turn: this seed's fight may be over by then
            scenario.fork_trace(path, n, os.path.join(tmp, "x"), seed=100)
            raise AssertionError("a re-run with another seed was not refused")
        except scenario.Refused as e:
            assert "diverged" in str(e), e
        assert not os.path.exists(os.path.join(tmp, "x"))
        # The CLI says so on stderr and exits 2.
        assert scenario.main(["fork", path, "--turn", str(n), "--seed", "100",
                              "--out", os.path.join(tmp, "y")]) == 2
        # Out of range, and a GUI trace, are refused too.
        for bad in (0, n + 1):
            try:
                scenario.fork_trace(path, bad, os.path.join(tmp, "z"))
                raise AssertionError(f"turn {bad} was accepted")
            except scenario.Refused:
                pass
        gui = os.path.join(tmp, "gui.jsonl")
        with open(path) as f, open(gui, "w") as g:
            lines = f.readlines()
            h = json.loads(lines[0])
            h.pop("arena")
            g.write(json.dumps(h) + "\n" + "".join(lines[1:]))
        try:
            scenario.fork_trace(gui, 1, os.path.join(tmp, "z"))
            raise AssertionError("a GUI trace was forked")
        except scenario.Refused as e:
            assert "GUI" in str(e)
        assert playback.fork_blocked(sim_trace.load_trace(gui), 0, 3).startswith("GUI trace")
        assert playback.fork_blocked(tr, len(turns), len(turns)).startswith("at the end")
        assert playback.fork_blocked(tr, 0, len(turns)) is None
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_divergence_is_refused passed")


def test_fork_of_a_recorded_encounter():
    tmp = tempfile.mkdtemp()
    cwd = os.getcwd()
    try:
        bdir = os.path.join(tmp, "b1")
        assert arena.main(["run", "--episodes", "1", "--seed", "3", "--record", bdir]) == 0
        os.chdir(cwd)
        import encounter_store
        enc = encounter_store.open_batches(bdir)["encounters"].to_table().to_pylist()[0]
        n = min(3, int(enc["turns"]))
        out = os.path.join(tmp, "rec")
        scenario.fork_record(bdir, enc["encounter_id"], n, out)
        with open(_files(out)[3]) as f:
            doc = json.load(f)
        assert doc["scenario"]["encounter_id"] == enc["encounter_id"]
        try:
            scenario.fork_record(bdir, "nope:0", 1, os.path.join(tmp, "z"))
            raise AssertionError("an unknown encounter was forked")
        except scenario.Refused:
            pass
    finally:
        os.chdir(cwd)
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_fork_of_a_recorded_encounter passed")


# ── Fork here (S7) ───────────────────────────────────────────────────────────
def test_fork_here_runs_the_subprocess():
    tmp = tempfile.mkdtemp()
    old = os.environ.get("RPG_SCENARIOS_DIR")
    os.environ["RPG_SCENARIOS_DIR"] = os.path.join(tmp, "scenarios")   # the child inherits it
    try:
        path, tr, turns = _episode(tmp)
        app = arena.arena().app
        pb = playback.enter(app, path)
        assert pb is not None
        flashed = []
        real = app._flash_status
        app._flash_status = lambda msg, *a, **k: flashed.append(msg)
        try:
            pb.goto(len(turns))                       # at the end: refused, nothing runs
            assert pb.fork_here() is not None and pb._fork is None
            pb.goto(2)
            assert playback.fork_command(path, 3)[2:] == ["fork", path, "--turn", "3"]
            assert pb.fork_here() is None and pb._fork is not None
            pb._fork.wait(timeout=300)
            pb.tick()
        finally:
            app._flash_status = real
        want = os.path.join(tmp, "scenarios", "fork_arena_t3")
        assert all(os.path.exists(p) for p in _files(want)), flashed
        assert flashed[-1].startswith("Fork here: wrote ") and "fork_arena_t3" in flashed[-1], \
            flashed
        pb.exit()
    finally:
        if old is None:
            os.environ.pop("RPG_SCENARIOS_DIR", None)
        else:
            os.environ["RPG_SCENARIOS_DIR"] = old
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_fork_here_runs_the_subprocess passed")


if __name__ == "__main__":
    test_spec_builds_and_loads_the_scene()
    test_fork_reproduces_the_trace_and_loads()
    test_divergence_is_refused()
    test_fork_of_a_recorded_encounter()
    test_fork_here_runs_the_subprocess()
    arena.arena().close()
    print("\nAll scenario tests passed! 🎉")
