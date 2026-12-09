#!/usr/bin/env python3
"""
Wall cache round trip (plans/archive/WALL_CACHE_PLAN.md WC5).

End to end on a headless App: a page with walls drawn in its art is detected on first
open (D2), the save caches the result, then the art is repainted (as padding or a
re-export would) and the page is loaded again — by a page switch and by a fresh App.
Both loads give back the detected cells and edges, and ``BattleMap.detect_walls`` is
never called. With the cache removed the repainted art detects differently, so the
match is the cache's doing.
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

import pygame
import rpg_battle_map as rpg

import save_layout as sl
import main as app_main
from main import App
from test_campaign_open import _campaign, _open, _png, CELL, COLS, ROWS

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


def _walled_png(path):
    """The fixture grid with a solid dark wall down column 5, rows 0–5."""
    _png(path)
    surf = pygame.image.load(path)
    pygame.draw.rect(surf, (10, 10, 10), (5 * CELL, 0, CELL, 6 * CELL))
    pygame.image.save(surf, path)


def _hall_pngs(root):
    return [os.path.join(d, f) for d, _, fs in os.walk(root) for f in fs if f == "hall.png"]


def main():
    tmp = tempfile.mkdtemp(prefix="wall_cache_roundtrip_")
    real_detect = rpg.BattleMap.detect_walls
    calls = []

    def counting_detect(self, *a, **k):
        calls.append(1)
        return real_detect(self, *a, **k)

    try:
        camp, dl = _campaign(tmp)
        for p in _hall_pngs(camp.root):
            _walled_png(p)
        lib = os.path.join(camp.library_map_dir("hall"), sl.MAP_FILE)
        with open(lib) as f:
            doc = json.load(f)
        doc["walls_enabled"] = True
        with open(lib, "w") as f:
            json.dump(doc, f)

        rpg.BattleMap.detect_walls = counting_detect

        # First open: no cache yet, so the art is detected (D2).
        app = _open(camp.root)
        app.confirm_overwrites = False
        check(app.dungeon_page.id == "hall", "opens on the hall")
        detected = _state(app.bm)
        check(calls, "first open detects")
        check((5, 2) in detected[0], "the drawn wall is detected as blocked")

        # Save: the detected set becomes the cache.
        app._save_terrain()
        path = dl.resolve("hall", sl.MAP_FILE)
        with open(path) as f:
            saved = json.load(f)["resolved_walls"]
        check({tuple(c) for c in saved["cells"]} == detected[0], "save caches the cells")
        check(saved["grid"][:2] == [COLS, ROWS], "cache carries the grid fingerprint")

        # Repaint the art: no wall in it any more.
        for p in _hall_pngs(camp.root):
            _png(p)

        # Page switch away and back: the cache comes back, no detection.
        check(app._switch_to_page(app.dungeon.page_by_id("tower")), "switch to tower")
        calls.clear()
        check(app._switch_to_page(app.dungeon.page_by_id("hall")), "switch back to hall")
        check(_state(app.bm) == detected, "page switch: cached walls restored")
        check(not calls, "page switch: detect_walls not called")

        # A fresh App reopening the run on the hall: same. (The constructor's blank
        # startup scene detects before the dungeon is known; only the open is counted.)
        png, manifest = app_main.resolve_start_path(camp.root)
        again = App(png, seed=1)
        calls.clear()
        again._on_open_dungeon_chosen(manifest)
        check(again.dungeon_page.id == "hall", "fresh App reopens on the hall")
        check(_state(again.bm) == detected, "fresh App: cached walls restored")
        check(not calls, "fresh App: opening the dungeon does not call detect_walls")
        check(again.bm.is_blocked(rpg.Cell(5, 2), 1), "fresh App: cached wall blocks")

        # Control: without the cache the repainted art detects differently.
        with open(path) as f:
            doc = json.load(f)
        del doc["resolved_walls"]
        with open(path, "w") as f:
            json.dump(doc, f)
        calls.clear()
        again._load_terrain()
        check(calls, "no cache: detects")
        check(_state(again.bm) != detected, "no cache: repainted art gives other walls")
    finally:
        rpg.BattleMap.detect_walls = real_detect
        shutil.rmtree(tmp)
    print(f"\n{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
