#!/usr/bin/env python3
"""
Wall cache: explicit re-detect (plans/archive/WALL_CACHE_PLAN.md WC4).

Terrain… → Wall Detection… re-detects live while open. Cancel puts back the walls the
page had (its cache), not a fresh detection, and leaves the file untouched; Save writes
the re-detected set as the new ``resolved_walls``.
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


def _read(path):
    with open(path, "rb") as f:
        return f.read()


def main():
    tmp = tempfile.mkdtemp(prefix="wall_cache_redetect_")
    try:
        camp, dl = _campaign(tmp)
        app = _open(camp.root)
        app.confirm_overwrites = False

        # A hand-made set no detector would produce, cached in the file.
        app._walls_enabled = True
        cells = {(1, 1), (2, 1), (3, 4)}
        edges = {(2, 2, "E"), (0, 3, "S")}
        app.bm.clear_walls()
        app.bm.set_disallowed_cells([rpg.Cell(c, r) for c, r in cells])
        for c, r, s in edges:
            app.bm.set_edge_wall(rpg.Cell(c, r),
                                 rpg.EdgeSide.East if s == "E" else rpg.EdgeSide.South)
        app._save_terrain()
        # After the save: the first one writes the dungeon's own copy of the map.
        path = dl.resolve("hall", sl.MAP_FILE)
        before = _read(path)

        calls = []
        real = app._redetect_walls
        app._redetect_walls = lambda *a, **k: (calls.append(1), real(*a, **k))

        # Open, change a setting (live re-detect), Cancel.
        app._open_wall_detection()
        dlg = app._wall_detect_dialog
        dlg._changed()
        check(calls == [1], "a change in the dialog re-detects live")
        check(_state(app.bm) != (cells, edges), "live re-detect replaced the cached set")
        calls.clear()
        dlg._dismiss(False)
        check(not calls, "Cancel: no re-detect")
        check(_state(app.bm) == (cells, edges), "Cancel: the cached walls are back")
        check(_read(path) == before, "Cancel: the file is untouched")

        # A save after the Cancel (page switch, quit) re-writes the same cache.
        app._save_terrain()
        with open(path) as f:
            saved = json.load(f)["resolved_walls"]
        check({tuple(c) for c in saved["cells"]} == cells, "later save keeps the cached cells")

        # Open, Save: the re-detected set becomes the cache.
        app._open_wall_detection()
        app._wall_detect_dialog._dismiss(True)
        detected = _state(app.bm)
        check(calls, "Save: re-detects")
        check(detected != (cells, edges), "Save: engine holds the detected set")
        with open(path) as f:
            saved = json.load(f)["resolved_walls"]
        check(({tuple(c) for c in saved["cells"]},
               {tuple(e) for e in saved["edges"]}) == detected,
              "Save: the file caches the re-detected set")
    finally:
        shutil.rmtree(tmp)
    print(f"\n{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
