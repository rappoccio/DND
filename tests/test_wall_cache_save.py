#!/usr/bin/env python3
"""
Wall cache save (plans/archive/WALL_CACHE_PLAN.md WC2).

A terrain save with walls enabled writes ``resolved_walls`` to map.json: the engine's
blocked cells, its static edge walls (not doors) and the grid fingerprint (D4). With
walls off the key is absent. An unchanged set saves to identical JSON.
"""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.join(_ROOT, "tests"))

import json
import shutil
import tempfile

import rpg_battle_map as rpg

import save_layout as sl
from test_campaign_open import _campaign, _open

failures = 0


def check(cond, msg):
    global failures
    print(("PASS " if cond else "FAIL ") + msg)
    if not cond:
        failures += 1


def _map_doc(dl):
    with open(dl.resolve("hall", sl.MAP_FILE)) as f:
        return json.load(f)


def main():
    tmp = tempfile.mkdtemp(prefix="wall_cache_save_")
    try:
        camp, dl = _campaign(tmp)
        app = _open(camp.root)
        bm = app.bm

        # Walls off (the fixture's map): no cache written.
        app._walls_enabled = False
        app._save_terrain()
        check("resolved_walls" not in _map_doc(dl), "walls off: no resolved_walls")

        # Walls on, with a hand-made set: cells and an edge wall round-trip to map.json.
        app._walls_enabled = True
        cells = {(1, 1), (2, 1), (3, 4)}
        bm.set_disallowed_cells([rpg.Cell(c, r) for c, r in cells])
        bm.clear_edge_walls()
        bm.set_edge_wall(rpg.Cell(2, 2), rpg.EdgeSide.East)
        bm.set_edge_wall(rpg.Cell(0, 3), rpg.EdgeSide.South)
        app._save_terrain()
        doc = _map_doc(dl)
        rw = doc.get("resolved_walls")
        check(rw is not None, "walls on: resolved_walls written")
        rw = rw or {}
        check({tuple(c) for c in rw.get("cells", [])} == cells, "cells match the engine set")
        check({tuple(e) for e in rw.get("edges", [])} == {(2, 2, "E"), (0, 3, "S")},
              "edges match the static edge walls")
        check(rw.get("grid") == [bm.grid_cols, bm.grid_rows, bm.cell_pixel_size],
              "grid fingerprint is cols, rows, cell px")
        door_cells = {tuple(c) for d in doc.get("doors", []) for c in d.get("cells", [])}
        check(not (door_cells & {tuple(c) for c in rw.get("cells", [])}),
              "door cells are not in the cached wall set")

        # Unchanged set → identical file.
        before = json.dumps(doc, sort_keys=True)
        app._save_terrain()
        check(json.dumps(_map_doc(dl), sort_keys=True) == before, "re-save is byte-stable")

        # Walls switched off again drops the key.
        app._walls_enabled = False
        app._save_terrain()
        check("resolved_walls" not in _map_doc(dl), "walls turned off: key dropped")
    finally:
        shutil.rmtree(tmp)
    print(f"\n{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
