#!/usr/bin/env python3
"""Behaviour-cloning data (NPC_LEARNING_PLAN.md Step 6), read from encounter records (5d.5, E18).

The data is an ordinary recorded arena batch (Step 5d) with the NPCs on ``l4-macro``: Level 4's
own choice, run through the macro-action path. A recorded ``l4-macro`` arm keeps one
``features`` row per policy call (``arena.l4_label_policy``): the featurized decision
(``features.featurize``) and its label, the index of Level 4's choice among the candidates. A
choice no legal candidate matches (e.g. Simple with no enemy it can target) is labelled
``DEFER`` (-1): the engine then runs the Step 4 chain from rung 3, and the model learns to do
the same. A decision with no legal candidate at all is not kept.

Scenarios come from both splits (``--split any``); a sample's split is its encounter's, so
training never sees a held-out scenario. One writer (the arena's recorder), one reader
(``Decisions``), used by ``train.py`` and ``gate.py``.

CLI (in the container) — record, then train on the batch:
    python3 gui/ml/dataset.py --episodes 4000 --jobs 16 --out bc_data      # experiments/bc_data
    python3 gui/arena.py run --split any --npc-policy l4-macro --record bc_data ...   # the same
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time

import numpy as np

_GUI = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if _GUI not in sys.path:
    sys.path.insert(0, _GUI)

import encounter_store as es       # noqa: E402
from ml import features as F       # noqa: E402

DEFER = -1                         # label: hand the turn to the engine's fallback chain
_COLUMNS = ("encounter_id", "turn", "call", "actor", "archetype", "label", "want_kind",
            "n_tokens", "tokens", "map", "n_cand", "cand", "cand_target", "legal")


def record(out: str, episodes: int, *, base_seed: int = 1, jobs: int = 1,
           round_cap: int | None = None, quiet: bool = False) -> str:
    """Record ``episodes`` l4-macro arena encounters (both splits) as a batch; its directory.
    ``out``: a bare name goes under ``experiments/``, a path is used as is."""
    import contextlib
    import io
    import arena
    argv = ["run", "--episodes", str(episodes), "--jobs", str(jobs), "--seed", str(base_seed),
            "--split", "any", "--npc-policy", "l4-macro", "--record", out,
            "--round-cap", str(round_cap if round_cap is not None else arena.ROUND_CAP)]
    sink = io.StringIO() if quiet else None
    with contextlib.redirect_stdout(sink) if quiet else contextlib.nullcontext():
        arena.main(argv)
    return es.batch_dir_for(out)


def _flat(col, dtype) -> np.ndarray:
    """A list column's values, flattened, as numpy."""
    arr = col.combine_chunks() if hasattr(col, "combine_chunks") else col
    return arr.flatten().to_numpy(zero_copy_only=False).astype(dtype, copy=False)


class Decisions:
    """Every ``features`` row of one or more batches, concatenated in encounter / turn / call
    order; ``sample(i)`` gives one decision back as ``features.featurize`` produced it."""

    def __init__(self, batches):
        dirs = [batches] if isinstance(batches, str) else list(batches)
        dirs = [es.batch_dir_for(d) for d in dirs]
        for d in dirs:
            v = es.read_manifest(d).get("feature_version")
            if v != F.FEATURE_VERSION:
                raise ValueError(f"batch {d}: feature version {v} != {F.FEATURE_VERSION}; "
                                 "re-record the dataset")
        ds = es.open_batches(dirs, features=True)
        enc = ds["encounters"].to_table(columns=["encounter_id", "batch", "index", "split",
                                                 "episode"]).to_pylist()
        order = {e["encounter_id"]: (e["batch"], e["index"]) for e in enc}
        split = {e["encounter_id"]: e["split"] for e in enc}
        episode = {e["encounter_id"]: e["episode"] for e in enc}
        t = ds["features"].to_table(columns=list(_COLUMNS))
        keys = [(order[e], int(tu), int(c)) for e, tu, c in
                zip(t["encounter_id"].to_pylist(), t["turn"].to_pylist(), t["call"].to_pylist())]
        idx = sorted(range(len(keys)), key=keys.__getitem__)
        t = t.take(idx)
        if t.num_rows == 0:
            raise ValueError(f"no features rows in {dirs}: record an l4-macro arm")
        eids = t["encounter_id"].to_pylist()

        def col(name, dtype):
            return t[name].to_numpy().astype(dtype)

        def off(counts):
            return np.concatenate([[0], np.cumsum(counts)]).astype(np.int64)
        self.encounter_id = np.array(eids, dtype=object)
        self.turn, self.call = col("turn", np.int64), col("call", np.int64)
        self.agent = col("actor", np.int64)
        self.arch, self.label = col("archetype", np.int64), col("label", np.int64)
        self.want_kind = np.array(t["want_kind"].to_pylist(), dtype=object)
        self.tokens = _flat(t["tokens"], np.float32).reshape(-1, F.TOKEN_DIM)
        self.tok_off = off(col("n_tokens", np.int64))
        self.map = _flat(t["map"], np.float32).reshape(-1, F.MAP_DIM)
        self.cand = _flat(t["cand"], np.float32).reshape(-1, F.CAND_DIM)
        self.cand_off = off(col("n_cand", np.int64))
        self.cand_target = _flat(t["cand_target"], np.int64)
        self.legal = _flat(t["legal"], bool)
        self.heldout = np.array([split[e] == "heldout" for e in eids], dtype=bool)
        self.episode = np.array([episode[e] if episode[e] is not None else -1 for e in eids],
                                dtype=np.int64)

    def __len__(self) -> int:
        return len(self.label)

    def sample(self, i: int) -> dict:
        t0, t1 = self.tok_off[i], self.tok_off[i + 1]
        c0, c1 = self.cand_off[i], self.cand_off[i + 1]
        return {"tokens": self.tokens[t0:t1], "map": self.map[i], "arch": int(self.arch[i]),
                "cand": self.cand[c0:c1], "cand_target": self.cand_target[c0:c1],
                "legal": self.legal[c0:c1], "label": int(self.label[i])}

    def kind_of_label(self, i: int) -> int:
        """The label's NpcMacroKind; ``F.KIND_COUNT`` for DEFER."""
        if self.label[i] == DEFER:
            return F.KIND_COUNT
        row = self.cand[self.cand_off[i] + self.label[i]]
        return int(np.argmax(row[:F.KIND_COUNT]))

    def summary(self) -> dict:
        """Sample and Defer counts; Defers by Level 4's wanted kind and archetype."""
        by: dict[str, int] = {}
        for k, a in zip(self.want_kind[self.label == DEFER], self.arch[self.label == DEFER]):
            key = f"{k} {F.ARCH_NAMES[int(a)]}"
            by[key] = by.get(key, 0) + 1
        n, miss = len(self), int((self.label == DEFER).sum())
        return {"samples": n, "heldout": int(self.heldout.sum()), "deferred": miss,
                "defer_share": round(miss / max(1, n), 4),
                "deferred_by": dict(sorted(by.items(), key=lambda kv: -kv[1]))}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Record a Level 4 behaviour-cloning batch.")
    ap.add_argument("--out", required=True, help="batch: a bare name goes under experiments/")
    ap.add_argument("--episodes", type=int, default=1000)
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--round-cap", type=int, default=None)
    a = ap.parse_args(argv)
    out = a.out if os.sep not in a.out else os.path.abspath(a.out)
    t0 = time.perf_counter()
    path = record(out, a.episodes, base_seed=a.seed, jobs=a.jobs, round_cap=a.round_cap)
    info = Decisions(path).summary()
    info.update(wall_s=round(time.perf_counter() - t0, 1), out=path)
    print(json.dumps(info, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
