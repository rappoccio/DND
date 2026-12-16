#!/usr/bin/env python3
"""Encounter records on disk (NPC_LEARNING_PLAN.md Step 5d.2; E1, E8–E11, E13).

The arena's ``--record`` writes a Parquet batch (one part per worker per table, a manifest);
this suite checks that a recorded fight is the same fight (E13), that the arena's decision rows
line up with the recorder's turns, that a two-arm batch on one or two workers reads back with
every row of every encounter and the arms paired on the same scenarios and seeds (E1, E9), that
the manifest carries its provenance (E10), and that the reader refuses mixed record versions
(E11).
"""

import json
import os
import shutil
import tempfile
import warnings

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import arena
import encounter_store as es

SEED0 = 4000           # disjoint from test_arena.py's and test_encounter_record.py's seeds
_TIMING = ("load_s", "fight_s", "wall_s", "trace")


def _stable(o):
    return {k: v for k, v in o.items() if k not in _TIMING}


# ── E13 + turn alignment, through run_episode(record=True) ──────────────────
def test_recorded_episode_is_the_same_fight():
    a = arena.arena()
    for s in range(SEED0, SEED0 + 8):
        sc = arena.generate_scenario(s)
        off = arena.run_episode(sc, s)
        assert a.last_record is None
        on = arena.run_episode(sc, s, record=True)
        assert _stable(off) == _stable(on), (s, _stable(off), _stable(on))
        rec = a.last_record
        comp = rec["completeness"]
        assert comp["orphans"] == 0 and comp["unsegmented"] == 0, (s, comp)
        T = rec["record"]["turns"]
        # The fight's turn ordinal is the recorder's turn index.
        assert len(T["turn"]) == on["turns"], (s, len(T["turn"]), on["turns"])
        assert max(T["round"]) == on["rounds"] - 1 or on["reason"] == "round_cap", (s, T["round"])
        assert T["round"] == sorted(T["round"]), s
        for d in rec["decisions"]:
            assert T["actor"][d["turn"]] == d["actor"], (s, d)
        assert rec["decisions"], s
        names = {c["name"] for c in rec["creatures"]}
        assert len(rec["creatures"]) >= len(sc.agents) and len(names) == len(rec["creatures"])
        for c in rec["creatures"]:
            assert c["side"] in ("pc", "npc") and c["max_hp"] > 0, c
            if c["side"] == "npc" and not c["spawned"]:
                assert c["cr"] is not None and c["role"], c
    print("✅ test_recorded_episode_is_the_same_fight passed")


# ── A batch end to end, through the CLI ──────────────────────────────────────
def _run_batch(tmp, name, jobs, episodes=4):
    d = os.path.join(tmp, name)
    out = os.path.join(tmp, f"{name}.jsonl")
    arena.main(["run", "--episodes", str(episodes), "--jobs", str(jobs), "--seed", "7",
                "--record", d, "--out", out, "--arm", "level4", "--arm", "l4m=l4-macro"])
    with open(out) as f:
        outs = [json.loads(ln) for ln in f]
    return d, outs


def _rows(ds, table):
    return ds[table].to_table().to_pylist()


def test_batch_round_trip():
    tmp = tempfile.mkdtemp(prefix="enc_store_")
    try:
        d1, outs = _run_batch(tmp, "one", jobs=1)
        d2, _ = _run_batch(tmp, "two", jobs=2)
        man = es.read_manifest(d1)
        assert man["record_version"] == es.RECORD_VERSION and man["encounters"] == 8
        assert man["git_sha"] and man["so_sha256"] and "spells.json" in man["data_sha256"]
        assert set(man["arms"]) == {"level4", "l4m"} and man["argv"][1:3] == ["run", "--episodes"]
        assert os.path.exists(os.path.join(d1, "rolls", "part-000.parquet"))
        assert os.path.exists(os.path.join(d2, "rolls", "part-001.parquet"))   # one per worker

        with warnings.catch_warnings():
            warnings.simplefilter("ignore")           # a dirty tree warns; not under test
            ds1, ds2 = es.open_batches(d1), es.open_batches(d2)
        enc = sorted(_rows(ds1, "encounters"), key=lambda r: r["index"])
        assert [r["encounter_id"] for r in enc] == [f"one:{i}" for i in range(8)]
        # E1: the arms play the same scenario under the same seed.
        for k in range(4):
            a, b = enc[2 * k], enc[2 * k + 1]
            assert (a["arm"], b["arm"]) == ("level4", "l4m") and a["episode"] == b["episode"] == k
            assert a["scenario_hash"] == b["scenario_hash"] and a["seed"] == b["seed"]
        by_id = {o["encounter_id"]: o for o in outs}
        for r in enc:
            o = by_id[r["encounter_id"]]
            assert (r["winner"], r["reason"], r["rounds"], r["turns"]) == \
                   (o["winner"], o["reason"], o["rounds"], o["turns"]), r

        # One worker or two, the same records (worker count only changes the part files).
        def norm(ds, t, batch):
            rows = _rows(ds, t)
            for r in rows:
                r["encounter_id"] = r["encounter_id"].split(":", 1)[1]
                for k in ("batch", "load_s", "fight_s"):
                    r.pop(k, None)
            return sorted(rows, key=lambda r: json.dumps(r, sort_keys=True, default=str))
        for t in es.TABLES:
            assert norm(ds1, t, "one") == norm(ds2, t, "two"), t

        # Every engine row is on disk: rolls per encounter equal its roll ids.
        rolls = _rows(ds1, "rolls")
        per = {}
        for r in rolls:
            per.setdefault(r["encounter_id"], []).append(r["roll"])
        for eid, ids in per.items():
            assert sorted(ids) == list(range(len(ids))), eid
        turns = {}
        for r in _rows(ds1, "turns"):
            turns[r["encounter_id"]] = turns.get(r["encounter_id"], 0) + 1
        assert all(turns[r["encounter_id"]] == r["turns"] for r in enc)

        # E11: a batch of another RECORD_VERSION is refused; E10: other code only warns.
        other = os.path.join(tmp, "other")
        shutil.copytree(d1, other)
        m = es.read_manifest(other)
        m["record_version"] = es.RECORD_VERSION + 1
        with open(os.path.join(other, "manifest.json"), "w") as f:
            json.dump(m, f)
        try:
            es.open_batches([d1, other])
            raise AssertionError("mixed RECORD_VERSIONs were merged")
        except ValueError:
            pass
        m["record_version"], m["git_sha"], m["git_dirty"] = es.RECORD_VERSION, "0" * 40, False
        with open(os.path.join(other, "manifest.json"), "w") as f:
            json.dump(m, f)
        with warnings.catch_warnings(record=True) as w:
            warnings.simplefilter("always")
            ds = es.open_batches([d1, other])
        assert any("git_sha" in str(x.message) for x in w), [str(x.message) for x in w]
        assert ds["encounters"].count_rows() == 16
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("✅ test_batch_round_trip passed")


if __name__ == "__main__":
    test_recorded_episode_is_the_same_fight()
    test_batch_round_trip()
