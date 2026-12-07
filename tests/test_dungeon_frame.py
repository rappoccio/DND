#!/usr/bin/env python3
"""The dungeon frame: one window for every floor.

A dungeon sizes the window once, when it opens, to the footprint of all its pages on
every floor at floor 0's zoom. Each floor is drawn at its global origin inside that
frame, so a small floor (a tower top) sits where it belongs instead of shrinking the
window round itself:

  · opening the dungeon sizes the window to the whole frame, the frame at top-left;
  · going up to a small offset floor keeps the window, the zoom and every global
    cell's place on screen;
  · panning is bounded by the frame, not by the small floor's image;
  · Fit brings back the whole-dungeon view;
  · a dungeon of one footprint opens exactly as its map alone would.
"""

import os
import sys
import tempfile

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pygame

from main import App
from constants import PANEL_W
from dungeon import Dungeon, MapPage

CELL = 30
GRID = {"cell_px": CELL, "anchor": [0, 0], "square_ft": 5}


def _png(tmp, name, cols, rows):
    surf = pygame.Surface((cols * CELL, rows * CELL))
    surf.fill((200, 195, 185))
    for x in range(0, cols * CELL + 1, CELL):
        pygame.draw.line(surf, (60, 60, 60), (x, 0), (x, rows * CELL), 1)
    for y in range(0, rows * CELL + 1, CELL):
        pygame.draw.line(surf, (60, 60, 60), (0, y), (cols * CELL, y), 1)
    path = os.path.join(tmp, name)
    pygame.image.save(surf, path)
    return path


def _dungeon(tmp, specs):
    """An app on the first page of ``specs`` = [(id, origin, cols, rows), ...]."""
    pages = []
    for pid, origin, cols, rows in specs:
        png = _png(tmp, f"{pid}.png", cols, rows)
        with open(os.path.join(tmp, f"{pid}_terrain.json"), "w") as f:
            f.write('{"regions": [], "walls_enabled": false, "manual_grid": %s}'
                    % str(GRID).replace("'", '"'))
        pages.append(MapPage(pid, png, f"{pid}_agents.json", list(origin), cols, rows))
    app = App(pages[0].png, seed=1)
    app._dungeon_manifest_path = os.path.join(tmp, "frame.dungeon.json")
    app.dungeon = Dungeon(pages=pages, entry_page_id=pages[0].id)
    app.dungeon.save(app._dungeon_manifest_path)
    app.dungeon_page = None
    assert app._switch_to_page(pages[0], force=True)
    return app


# Ground 12×10 at the origin; a 4×3 tower top two floors up at (7, 2); a second floor
# that reaches 2 cells west and 1 north of the ground.
SPECS = [("ground", (0, 0, 0), 12, 10),
         ("second", (-2, -1, 1), 12, 9),
         ("tower", (7, 2, 2), 4, 3)]


def test_window_is_the_whole_dungeon():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp, SPECS)
        # Frame: x -2..12 (14 cols), y -1..10 (11 rows), at floor 0's 30 px cells.
        assert app.screen.get_size() == (14 * CELL + PANEL_W, 600), app.screen.get_size()
        assert abs(app.view_zoom - 1.0) < 1e-6
        # Ground's (0, 0) sits 2 cells right and 1 down of the frame's top-left corner.
        assert app._cell_to_screen(0, 0) == (2 * CELL, 1 * CELL), app._cell_to_screen(0, 0)
    print("  ✅ opening sizes the window to every floor, frame at the top-left")


def test_small_floor_sits_at_its_origin():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp, SPECS)
        size = app.screen.get_size()
        at = app._cell_to_screen(7, 2)          # the global cell the tower's (0,0) is
        assert app._switch_to_page(app.dungeon.page_by_id("second"))
        assert app._switch_to_page(app.dungeon.page_by_id("tower"))
        assert app.screen.get_size() == size
        assert abs(app.view_zoom * app.base_map_scale - 1.0) < 1e-6
        assert app._cell_to_screen(0, 0) == at, (app._cell_to_screen(0, 0), at)
        # Back down: the ground is where it was.
        assert app._switch_to_page(app.dungeon.page_by_id("second"))
        assert app._switch_to_page(app.dungeon.page_by_id("ground"))
        assert app._cell_to_screen(0, 0) == (2 * CELL, 1 * CELL)
    print("  ✅ a small floor keeps the window and sits at its global origin")


def test_pan_is_bounded_by_the_frame():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp, SPECS)
        assert app._switch_to_page(app.dungeon.page_by_id("second"))
        assert app._switch_to_page(app.dungeon.page_by_id("tower"))
        before = (app.pan_x, app.pan_y)
        app._clamp_pan()                        # the frame, not the 4×3 image, bounds it
        assert (app.pan_x, app.pan_y) == before, ((app.pan_x, app.pan_y), before)
        app._pan_by(-10000, -10000)             # the view centre stays over the frame
        x, _y = app._cell_to_screen(0, 0)
        frame_right = x + (12 - 7) * CELL       # global x = 12 is the frame's east edge
        assert frame_right == app._panel_x() // 2, (frame_right, app._panel_x() // 2)
    print("  ✅ panning is bounded by the whole dungeon")


def test_fit_returns_to_the_frame():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp, SPECS)
        assert app._switch_to_page(app.dungeon.page_by_id("second"))
        assert app._switch_to_page(app.dungeon.page_by_id("tower"))
        app._zoom_by(app.ZOOM_BTN_STEP)
        app._pan_by(-40, 25)
        app._fit_view()
        assert app._cell_to_screen(0, 0) == (9 * CELL, 3 * CELL), app._cell_to_screen(0, 0)
        assert abs(app.view_zoom * app.base_map_scale - 1.0) < 1e-6
    print("  ✅ Fit shows the whole dungeon again")


def test_one_footprint_opens_like_its_map():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp, [("a", (0, 0, 0), 10, 8), ("b", (0, 0, 1), 10, 8)])
        assert app.screen.get_size() == (10 * CELL + PANEL_W, 600)
        assert abs(app.view_zoom - 1.0) < 1e-9 and (app.pan_x, app.pan_y) == (0, 0)
    print("  ✅ a one-footprint dungeon opens as its map alone would")


def main():
    pygame.init()
    tests = [test_window_is_the_whole_dungeon, test_small_floor_sits_at_its_origin,
             test_pan_is_bounded_by_the_frame, test_fit_returns_to_the_frame,
             test_one_footprint_opens_like_its_map]
    failed = 0
    for t in tests:
        try:
            t()
        except Exception as e:                  # noqa: BLE001
            import traceback
            traceback.print_exc()
            print(f"  ❌ {t.__name__}: {e}")
            failed += 1
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
