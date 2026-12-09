# Wall cache — stop re-detecting walls on every floor load

Drafted 2026-12-09 from `plans/QOL.md` (Open) / `plans/OPEN_ITEMS.md` (QOL).
**Status: COMPLETE 2026-12-09.** Step 0 frozen (D1–D5 as recommended; D3 resolved below);
WC1–WC5 done, live check of the Ravenloft spire floors passed.

## Problem

Every map load runs wall detection from the image, twice:

- `app_persist.py:112` — `load_map_png` calls `app.bm.detect_walls()` right after `analyze_grid`.
- `app_persist.py:1480` — `load_terrain` ends with `app._redetect_walls()`
  (`main.py:7542`: `clear_walls` → detection params → `detect_walls` → Floor regions).

So a floor the DM has walled by hand is rebuilt from pixels on every page turn. Anything
that changes the image's appearance (padding pages to one frame, a re-export) silently
changes the walls: the Castle Ravenloft padding came back blocked on the next load.

## What is already in `_terrain.json`

`detection` (detector settings), `edge_overrides` (DM add/remove edges), `regions`
(Floor/Wall/… regions), `manual_grid`, `walls_enabled`, doors. **Not** the resolved result:
the blocked-cell set (`bm.disallowed_cells`) and the static edge walls (`bm.edge_walls`).

## Engine surface

Present: `clear_walls`, `detect_walls`, `allow_cell`, `set_edge_wall`, `disallowed_cells`,
`edge_walls` (`bind_battle_map.cpp`). **Missing:** a way to *add* a disallowed cell.
`BattleMap::walls_` (the `Wall` vector behind `bm.walls`) is also detection output; check
whether anything still reads it once the cells are restored (D3).

## Proposed steps

- **WC1 — engine.** `BattleMap::disallowCell(Cell)` (bounds-checked, mirror of `allowCell`)
  and a bulk `setDisallowedCells(const std::vector<Cell>&)` that replaces the set. Bind as
  `disallow_cell` / `set_disallowed_cells`. Unit test: set, read back, `is_blocked` agrees,
  `clear_walls` empties it.
- **WC2 — save.** `save_terrain` writes `"resolved_walls": {"cells": [[c,r],…],
  "edges": [[c,r,"E"|"S"],…]}` from the engine, only when walls are enabled. Floor regions
  are already applied at that point, so the saved set is the final one.
  *Done:* `app_persist.resolved_walls(bm)` also writes `"grid": [cols, rows, cell_px]` (D4),
  lists sorted so an unchanged set re-saves identically; `resolved_walls` added to
  `run_state.MAP_KEYS` so it lands in map.json. Test: `tests/test_wall_cache_save.py`.
- **WC3 — load.** `load_terrain`: if `resolved_walls` is present and walls are enabled,
  `clear_walls` + `set_disallowed_cells` + `set_edge_wall` for each edge, instead of
  `_redetect_walls()`. Without the key (never-walled page, old file) behaviour is unchanged.
  Drop or guard the unconditional `detect_walls()` in `load_map_png` so it doesn't run
  only to be thrown away (D2).
  *Done:* `app_persist.restore_resolved_walls` (grid must match, else falls back);
  `load_map_png(..., detect=True)` — callers that run `load_terrain` next pass
  `detect=False` (startup, page switch, Rescale, blank dungeon, arena with terrain);
  playback and terrain-less arena still detect. The blank startup load also restores the
  cache (walls are map-intrinsic). Test: `tests/test_wall_cache_load.py`.
- **WC4 — explicit re-detect.** Wall Detection…, Set Grid…, Rescale, and the terrain
  editor's Floor/edge callbacks still call `_redetect_walls()`; their save then rewrites
  `resolved_walls`. Any action that re-detects but is cancelled leaves the file untouched.
  *Done:* audit — every re-detecting path saves after it (Toggle walls, edge carry, the
  terrain editor's confirmed close, Wall Detection… Save); Set Grid forces walls off, so
  its save drops the cache; page switch saves the scene it leaves. Fixed: Wall Detection…
  Cancel restored the settings but re-detected, so a later save (page switch, quit)
  overwrote the cache with detection — it now puts back the walls it opened with
  (`restore_resolved_walls` on a snapshot). Rescale: `grid_rescale.apply` drops the old
  image's `resolved_walls` (same cell size, so the grid fingerprint could still match),
  and `_apply_rescale` saves after the reload. Tests: `tests/test_wall_cache_redetect.py`,
  `test_rescale_to_grid.py` (menu path).
- **WC5 — tests + live check.** Round-trip test (detect → save → alter image-independent
  state → load → same cells/edges, `detect_walls` not called). Live: page through the
  Ravenloft spire floors; padding stays open.
  *Test done:* `tests/test_wall_cache_roundtrip.py` — art with a drawn wall is detected,
  saved, repainted blank; a page switch and a fresh App's dungeon open both restore the
  detected set with `BattleMap.detect_walls` never called; with the cache deleted the
  blank art detects differently. Found: `App.__init__`'s blank startup scene still runs
  one detection before the dungeon opens (thrown away; once per launch, not per page).
  *Live:* Ravenloft spire floors paged through, padding stays open — confirmed 2026-12-09.

## Step 0 — decisions (frozen 2026-12-09)

- **D1 — trigger to cache.** Write `resolved_walls` on every terrain save (simple), or only
  once the DM has touched walls on that page (`detection`/`edge_overrides`/Floor regions
  present)? Recommendation: every save while walls are enabled — any saved page is
  "walled" from then on.
- **D2 — first load of a never-walled page.** Keep detecting (as today) and don't write the
  cache until the DM saves? Recommendation: yes.
- **D3 — `bm.walls` (`Wall` list).** Not restored. Only the detector's own flood fill
  (`battle_map.cpp` `floodFillPassable`) reads `walls_`; no Python reads `bm.walls`.
- **D4 — stale cache.** If the grid changes (Set Grid…, Rescale) the cache is invalid; those
  paths already re-detect (WC4). Add a grid fingerprint (cols×rows + cell size) to the key and
  ignore a mismatched cache? Recommendation: yes, cheap insurance.
- **D5 — a "Re-detect walls" action** for a page that has a cache, so the DM can throw it away
  without opening Wall Detection…. Recommendation: Wall Detection… → Save already does this;
  no new button.
