#!/usr/bin/env python3
"""
Wall cache load (plans/archive/WALL_CACHE_PLAN.md WC3).

``load_terrain`` restores a saved ``resolved_walls`` block instead of re-detecting:
the engine ends up with exactly the saved cells and edges and ``_redetect_walls`` is
not called. A block for another grid (D4), or walls off, falls back to re-detection.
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


def _state(bm):
    return ({(c.col, c.row) for c in bm.disallowed_cells},
            {(e.cell.col, e.cell.row, "E" if e.side == rpg.EdgeSide.East else "S")
             for e in bm.edge_walls})


def main():
    tmp = tempfile.mkdtemp(prefix="wall_cache_load_")
    try:
        camp, dl = _campaign(tmp)
        app = _open(camp.root)
        bm = app.bm

        calls = []
        real = app._redetect_walls
        app._redetect_walls = lambda *a, **k: (calls.append(1), real(*a, **k))

        # A hand-made set no detector would produce, saved with walls on.
        app._walls_enabled = True
        cells = {(1, 1), (2, 1), (3, 4)}
        edges = {(2, 2, "E"), (0, 3, "S")}
        bm.clear_walls()
        bm.set_disallowed_cells([rpg.Cell(c, r) for c, r in cells])
        for c, r, s in edges:
            bm.set_edge_wall(rpg.Cell(c, r),
                             rpg.EdgeSide.East if s == "E" else rpg.EdgeSide.South)
        app._save_terrain()

        # Scramble the engine, then load: the saved set comes back, no detection.
        bm.clear_walls()
        bm.set_disallowed_cells([rpg.Cell(0, 0)])
        calls.clear()
        app._load_terrain()
        check(_state(app.bm) == (cells, edges), "restored cells and edges match the save")
        check(not calls, "no re-detection when the cache is present")
        check(app.bm.is_blocked(rpg.Cell(3, 4), 1), "restored cell blocks movement")

        # A cache for another grid is ignored (D4): load re-detects.
        path = dl.resolve("hall", sl.MAP_FILE)
        with open(path) as f:
            doc = json.load(f)
        doc["resolved_walls"]["grid"][0] += 1
        with open(path, "w") as f:
            json.dump(doc, f)
        calls.clear()
        app._load_terrain()
        check(calls == [1], "grid mismatch: falls back to re-detection")
        check(_state(app.bm) != (cells, edges), "grid mismatch: cached set not applied")

        # No cache at all (old file): re-detects, as before WC3.
        del doc["resolved_walls"]
        with open(path, "w") as f:
            json.dump(doc, f)
        calls.clear()
        app._load_terrain()
        check(calls == [1], "no cache: re-detects")

        # Walls off with a cache present: nothing restored, every wall cleared.
        app._walls_enabled = True
        bm = app.bm
        bm.set_disallowed_cells([rpg.Cell(c, r) for c, r in cells])
        app._save_terrain()
        with open(path) as f:
            doc = json.load(f)
        doc["walls_enabled"] = False
        with open(path, "w") as f:
            json.dump(doc, f)
        app._load_terrain()
        check(not app.bm.disallowed_cells and not app.bm.edge_walls,
              "walls off: cache ignored, walls cleared")
    finally:
        shutil.rmtree(tmp)
    print(f"\n{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
