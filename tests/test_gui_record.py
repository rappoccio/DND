"""GUI fights on the encounter record (NPC_LEARNING_PLAN.md Step 5d.3: E13–E15, E17).

A real ``App`` fight (the restore oracle's hard scene: two PCs, two foes, an automated
Gnasher, summons and spells) records from initiative to its end and writes a
one-encounter batch:
  · the batch reads back through ``encounter_store.open_batches`` (source gui, map, outcome);
  · initiative is on the record, and no die is rolled off it;
  · Gnasher's turn is driver ``npc`` with its decision row on the recorder's turn index;
    the PCs' turns are driver ``human`` with no decision row (E15);
  · the fight's ``sim_trace.jsonl`` header carries the same ``encounter_id`` (E17);
  · a Python-side feature (Second Wind) rolls inside its own Bonus Action segment;
  · loading a save into a running fight writes the old record as ``superseded`` and starts
    a fresh ``resumed`` one, which is written when the fight ends.
"""

import glob
import os
import shutil
import sys
import tempfile

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.join(_ROOT, "tests"))

import rpg_battle_map as rpg          # noqa: E402

import autosave                       # noqa: E402
import encounter_store as es          # noqa: E402
import gui_record                     # noqa: E402
import sim_trace                      # noqa: E402
from main import App                  # noqa: E402
from test_restore_oracle import _fight, _idx   # noqa: E402


def _batches(root):
    return sorted(d for d in glob.glob(os.path.join(root, "*"))
                  if os.path.isfile(os.path.join(d, "manifest.json")))


def _tables(batch_dir):
    ds = es.open_batches(batch_dir)
    return {t: ds[t].to_table().to_pylist() for t in es.TABLES}


class _Env:
    """Batches and the trace go to a temp directory for the test's lifetime."""

    def __enter__(self):
        self.tmp = tempfile.mkdtemp()
        self.root = os.path.join(self.tmp, "records")
        self.trace = os.path.join(self.tmp, "sim_trace.jsonl")
        self._saved = (gui_record.ROOT_OVERRIDE, App.SIM_TRACE_FILE)
        gui_record.ROOT_OVERRIDE, App.SIM_TRACE_FILE = self.root, self.trace
        return self

    def __exit__(self, *exc):
        gui_record.ROOT_OVERRIDE, App.SIM_TRACE_FILE = self._saved
        shutil.rmtree(self.tmp, ignore_errors=True)


def test_gui_fight_writes_a_batch():
    with _Env() as env:
        app = _fight(env.tmp, hard=True)
        assert app.combat.recording and app._enc is not None
        gnasher = _idx(app, "Gnasher")
        app._drive_npc_turn_if_pending()
        app._npc_anim_finish()                      # → _advance_turn: the next turn begins
        n_init = len(app.initiative_order)
        app._end_combat()
        assert not app.combat.recording and app._enc is None
        batches = _batches(env.root)
        assert len(batches) == 1, batches
        tr = sim_trace.load_trace(env.trace)
        t = _tables(batches[0])
        man = es.read_manifest(batches[0])

    enc = t["encounters"]
    assert len(enc) == 1
    e = enc[0]
    eid = e["encounter_id"]
    assert eid == f"{e['batch']}:0" and e["source"] == "gui" and not e["resumed"]
    assert e["npc_policy"] == "gui" and e["pc_mode"] == "Human"
    assert e["map"].endswith("TestGrid12x12.png") and e["reason"] == "end"
    assert e["turns"] == len(t["turns"]) >= 2
    assert "TestGrid12x12" in e["batch"]
    assert man["record_version"] == es.RECORD_VERSION and man["encounter_id"] == eid
    # E17: the trace and the record join on the id.
    assert tr.header["encounter_id"] == eid
    # Every die is on the record; initiative included.
    assert man["completeness"]["orphans"] == 0, man["completeness"]
    inits = [r for r in t["rolls"] if r["kind"] == "initiative"]
    assert len(inits) == n_init, (len(inits), n_init)
    # E15: Gnasher's turn is automated, with its decision row; the PCs' are human.
    turns = {r["turn"]: r for r in t["turns"]}
    mine = [r for r in t["turns"] if r["actor"] == gnasher]
    assert mine and all(r["driver"] == "npc" for r in mine)
    assert t["decisions"] and all(d["actor"] == gnasher for d in t["decisions"])
    for d in t["decisions"]:
        assert turns[d["turn"]]["actor"] == gnasher
    pcs = {_idx(app, "Aria"), _idx(app, "Brannor")}
    humans = [r for r in t["turns"] if r["actor"] in pcs]
    assert all(r["driver"] == "human" for r in humans)
    # The roster: every placed creature, summons marked spawned.
    names = [c["name"] for c in t["creatures"]]
    assert names == [pt.name for pt in app.bm.placed_agents]
    assert {c["name"] for c in t["creatures"] if c["spawned"]} == {"Wolf", "Imp"}
    print("✅ test_gui_fight_writes_a_batch passed")


def test_python_side_roll_is_scoped():
    """Second Wind rolls its d10 in Python: it lands on a healing roll of its own Bonus
    Action segment, and the HP it restores is a healing effect."""
    with _Env() as env:
        app = _fight(env.tmp, hard=False)          # a PC is on turn
        idx = app._current_agent_idx()
        s = app.combat.get_agent_stats(app.bm, idx)
        s.set_class_level(rpg.CharacterClass.Fighter, 2)
        s.initialize_class_resources(rpg.CharacterClass.Fighter, 2)
        s.hp_cur = 1
        app.combat.set_agent_stats(app.bm, idx, s)
        app._use_second_wind(idx)
        app._end_combat()
        man = es.read_manifest(_batches(env.root)[0])
        t = _tables(_batches(env.root)[0])

    assert man["completeness"]["orphans"] == 0, man["completeness"]
    sw = [r for r in t["rolls"] if r["label"] == "Second Wind"]
    assert len(sw) == 1 and sw[0]["kind"] == "healing" and sw[0]["dice_sides"] == [10]
    seg = {r["segment"]: r for r in t["segments"]}[sw[0]["segment"]]
    assert seg["kind"] == "Bonus Action" and seg["action"] == "Second Wind"
    assert seg["actor"] == idx
    heal = [r for r in t["effects"] if r["kind"] == "healing" and r["target"] == idx]
    assert heal and heal[-1]["segment"] == seg["segment"]
    print("✅ test_python_side_roll_is_scoped passed")


def test_load_supersedes_and_resumes():
    """A save loaded into a running fight: the record so far is written as superseded,
    and the restored fight records afresh, marked resumed."""
    with _Env() as env:
        app = _fight(env.tmp, hard=False)
        k = autosave.save(app)
        assert k is not None
        first = app._enc["id"]
        assert autosave.restore(app, k), "the autosave restore refused"
        assert app.combat.recording and app._enc is not None and app._enc["resumed"]
        second = app._enc["id"]
        app._end_combat()
        by_id = {}
        for b in _batches(env.root):
            e = _tables(b)["encounters"][0]
            by_id[e["encounter_id"]] = e

    assert len(by_id) == 2, list(by_id)
    old = next(e for e in by_id.values() if e["reason"] == "superseded")
    new = next(e for e in by_id.values() if e["reason"] == "end")
    assert not old["resumed"] and new["resumed"]
    assert old["encounter_id"] == first and new["encounter_id"] == second
    print("✅ test_load_supersedes_and_resumes passed")


def test_tracker_mode_is_not_recorded():
    with _Env() as env:
        app = _fight(env.tmp, hard=False)
        app._end_combat()
        n = len(_batches(env.root))
        app.tracker_mode = True
        gui_record.start(app)
        assert app._enc is None and not app.combat.recording
        assert gui_record.finish(app, "end") is None
        assert len(_batches(env.root)) == n
    print("✅ test_tracker_mode_is_not_recorded passed")


if __name__ == "__main__":
    test_gui_fight_writes_a_batch()
    test_python_side_roll_is_scoped()
    test_load_supersedes_and_resumes()
    test_tracker_mode_is_not_recorded()
    print("\nAll GUI encounter record tests passed! 🎉")
