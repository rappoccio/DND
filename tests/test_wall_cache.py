#!/usr/bin/env python3
"""
Wall cache engine surface (plans/archive/WALL_CACHE_PLAN.md WC1).

disallow_cell / set_disallowed_cells restore a saved, already-resolved wall set without
re-running detection: what is set reads back, is_blocked agrees, out-of-grid cells are
dropped, and clear_walls empties it.
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map

C = rpg.Cell
failures = 0


def check(cond, msg):
    global failures
    print(("PASS " if cond else "FAIL ") + msg)
    if not cond:
        failures += 1


def cells(cs):
    return {(c.col, c.row) for c in cs}


def main():
    bm = setup_battle_map()
    cols, rows = bm.grid_cols, bm.grid_rows
    # The test map's detector finds few or no walls, so add a band to round-trip.
    detected = cells(bm.disallowed_cells) | {(c, 5) for c in range(min(cols, 8))}

    # Round trip: clear, restore the detected set, read back the same set.
    bm.clear_walls()
    check(len(bm.disallowed_cells) == 0, "clear_walls empties the set")
    bm.set_disallowed_cells([C(c, r) for c, r in detected])
    check(cells(bm.disallowed_cells) == detected,
          f"set_disallowed_cells round-trips a saved set ({len(detected)} cells)")

    # Replace, not merge; is_blocked agrees cell by cell.
    target = {(1, 1), (2, 3), (cols - 1, rows - 1)}
    bm.set_disallowed_cells([C(c, r) for c, r in target])
    check(cells(bm.disallowed_cells) == target, "set_disallowed_cells replaces the set")
    check(all(bm.is_blocked(C(c, r), 1) for c, r in target), "is_blocked on every set cell")
    bm.allow_cell(C(2, 3))
    check(not bm.is_blocked(C(2, 3), 1), "allow_cell reopens a restored cell")

    # disallow_cell adds one cell, ignores out-of-grid ones.
    bm.disallow_cell(C(4, 4))
    check((4, 4) in cells(bm.disallowed_cells) and bm.is_blocked(C(4, 4), 1),
          "disallow_cell blocks one cell")
    before = cells(bm.disallowed_cells)
    for bad in (C(-1, 0), C(0, -1), C(cols, 0), C(0, rows)):
        bm.disallow_cell(bad)
    check(cells(bm.disallowed_cells) == before, "disallow_cell ignores out-of-grid cells")
    bm.set_disallowed_cells([C(-5, 2), C(cols + 3, 0), C(0, 0)])
    check(cells(bm.disallowed_cells) == {(0, 0)}, "set_disallowed_cells drops out-of-grid cells")

    bm.clear_walls()
    check(len(bm.disallowed_cells) == 0, "clear_walls empties a restored set")

    print(f"\n{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
