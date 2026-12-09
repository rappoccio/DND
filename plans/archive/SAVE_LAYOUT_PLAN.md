# Save layout: campaigns, maps, encounters, PCs

**Status 2026-12-09: CLOSED.** Steps 1–5b done here (c8914a9, e6211d4, migration applied 2026-11-05, 9059b50). The rest was absorbed by later plans, checked against code 2026-12-09: campaign Save/Load → Dungeon Releases (Save Game / Load Save File, `runs/<run>/saves/`); PCs folder (6) → `pc_sheets.py` + Load PCs; session (7) → 5b; autosave (8) lands under the run as `runs/<run>/<map>_autosave/`; Generate Dungeon → Dungeon Wizard / New Dungeon; v1 reading kept on purpose (New Dungeon). Not built, moved to OPEN_ITEMS as new work: Save run as / run picker, and encounters added to the run with On Deck by encounter. The blocked-cell load bug below was fixed in aaba9a6; Swarm of Bats 9 and Pixie 18, lost before the fix, are not restored (user's call).

_Earlier: Step 0 frozen (D1–D12)._ Came out of the Sithicus folder: seven
copies of one map's terrain, names compounding (`_dungeon_dungeon_dungeon_agents.json`),
and edge doors "missing" from generated encounters.

## Why

Every file today is keyed by the *agents file's* name (`_sidecar_base`, `main.py:2374`):
terrain, lighting, effects, combat, session and the autosave ring all follow it. So:

- **Every encounter carries a full copy of the map.** Grid, detection, edge overrides and
  doors are map facts, but each encounter has its own ~300 KB `_terrain.json`, and the
  copies drift.
- **Names compound.** Single-map Generate Dungeon writes `<current base>_dungeon_agents.json`
  (`_dungeon_out_path`, `main.py:13986`); generating again from that gives
  `_dungeon_dungeon`. Save As takes whatever is typed (`_pc`, `_pcagents`, `_pc_dungeon`).
- **The edge-door loss.** Generate Dungeon saves terrain to the *old* base, re-points the
  encounter at the new one, and never writes the new `_terrain.json`
  (`main.py:14403–14422`). Until something saves, the generated encounter has no terrain
  file; loading it then gives no doors, grid, edge walls or fog. Sithicus timestamps fit
  (`_dungeon_agents` 10:29, `_dungeon_terrain` 10:33). Not fixed separately: one shared
  `map.json` removes it.
- Also seen: an autosave ring nested inside a slot (`…_autosave/slot_0/…_autosave/…`,
  Nov 4, before or despite the M6.4 guard) and a roster that stacked to 44 agents
  (`_pc_dungeon_agents.json`: 19 Pixies, duplicate Sabalath).

## Model

```
campaign ─┬─ pcs                 the party, one file per character
          ├─ maps                the art library (originals)
          └─ dungeons ─┬─ maps         N maps, each a library map (or a local override)
                       │    └─ encounters   M per map: named creature groups
                       └─ runs         the party's traversal: live state of every map
```

A single map is a dungeon with one map. Players traverse a dungeon; a run is that
traversal saved.

## Target layout

```
encounters/
  Curse of Strahd/                       campaign
    campaign.json                        marker + metadata (name, version)
    session.json                         join code, seats, autosave_slots
    pcs/
      aodhan.json                        one PC per file
    maps/                                library: original art, shared by dungeons
      main-floor/
        main-floor.png
        map.json                         (optional) calibration/walls/doors for this art
        lighting.json                    (optional)
    castle-ravenloft/                    dungeon
      dungeon.json                       maps [{id, map, origin, cols, rows}], entry map,
                                         staircases, ladders, door staples, room labels
      maps/
        main-floor/                      local override, checked first (D3)
          main-floor.png                 e.g. the framed / rescaled-to-grid copy
          map.json                       grid, detection, walls_enabled, edge overrides,
                                         regions, doors (where, lock/DC defaults)
          lighting.json
          encounters/
            k10-dining-hall.json         creatures + map items + conditions,
                                         on_deck per creature, generator meta
      runs/
        main/                            the default run
          run.json                       every map's creatures (PCs included), fog,
                                         door open/broken/locked, effects, current map
          combat.json                    mid-combat resume (only while a fight runs)
          autosave/slot_<k>/
    church-of-st-andral/                 a one-map dungeon
      ...
```

## Step 0 — decisions (to freeze)

- **D1. Campaign is the root.** A directory with `campaign.json`. The app always runs
  inside one; the campaign is found by walking up from whatever was opened.
- **D2. Map library.** `<campaign>/maps/<map>/` holds original art plus optional
  `map.json` / `lighting.json`. Importing an image outside the campaign copies it here.
- **D3. Child-first resolution, copy-on-write.** For each of a dungeon map's files (image,
  `map.json`, `lighting.json`) the app uses `<dungeon>/maps/<map>/<file>` if present, else
  `<campaign>/maps/<map>/<file>`. Edits are always written to the dungeon copy, so the
  library never changes from inside a dungeon. A rescale-to-grid writes the new image
  into the dungeon copy. The image and `map.json` should come from the same level (a grid
  calibrated for one image is wrong for a rescaled one): an override image without its
  own `map.json` is a warning.
- **D4. Dungeon.** `<campaign>/<dungeon>/dungeon.json` replaces `.dungeon.json`: maps,
  global origins, staircases, ladders, door staples, room labels, entry map. A one-map
  dungeon is the ordinary single-map case.
- **D5. Encounters are definitions.** `<dungeon>/maps/<map>/encounters/<name>.json`: a
  named group of creatures (plus map items and conditions) on that map. Each creature
  carries `on_deck`. Adding an encounter to a run copies its creatures in: on-deck ones
  wait in On Deck, the rest are placed. Each run creature remembers its encounter, and
  On Deck groups/deploys by encounter.
- **D6. Runs are play state.** `<dungeon>/runs/<run>/run.json` holds the live state of
  every map: creatures (PCs included), fog, door open/broken/locked, effects, the current
  map. A new run starts fogged, doors at their `map.json` defaults, with the
  encounters a starting set names. Doors are matched map↔run by their edges/cells key.
  A different run is another folder under `runs/` ("Save run as…").
- **D7. Generate Dungeon** writes encounters (one per room, `generated-<seed>-<room>`)
  onto the current map and adds them to the run. It never creates or renames files
  outside `encounters/`. The multi-floor generator writes generated maps into the
  dungeon's `maps/` and one dungeon over them.
- **D8. PCs.** `<campaign>/pcs/<slug>.json`. Load PCs shows a checklist (join/split the
  party per session). Writes back only on an explicit Save PCs, so a bad fight can be
  abandoned.
- **D9. Session per campaign.** `<campaign>/session.json`. Switching dungeons/runs keeps
  the roster, so players are not logged out. The join code persists; the host address is
  never stored (read at startup).
- **D10. Autosave per run.** `<run>/autosave/slot_<k>/` holds the whole run; restoring
  never re-points anything (as M6.4).
- **D11. Migration, not dual reading.** A one-time tool converts the old layout; the
  loader reads only the new one. Old files move to `<campaign>/_archive/`, never deleted.
- **D12. One path module.** All path construction and the D3 lookup live in a new
  `gui/save_layout.py`. Nothing else concatenates sidecar suffixes. Tests use a fixture
  campaign built in a temp dir by `test_helpers.py`.

## Migration (step 9)

Dry run by default (prints every move and merge), `--apply` to execute. Old files go to
`<campaign>/_archive/` as-is.

**Sithicus** — PCs Sabalath, Java of the Indies. Library map `nedragaard-keep` (the jpg
and the newest `map.json`: all seven terrains share the same 25 doors and edge overrides).
Dungeon `nedragaard-keep`, one map.
| old base | → | note |
|---|---|---|
| `…-player`, `…_pcagents` | PCs → `pcs/` | byte-identical; archived |
| `…_pc` | PCs → `pcs/` | duplicate Sabalath dropped |
| `…_dungeon`, `_dungeon_dungeon`, `_dungeon_dungeon_dungeon` | encounters `generated-1/2/3` | |
| `…_pc_dungeon` | run `main` | 44 agents kept as-is for the DM to prune; confirm in the dry run that this is the live one |

**Descent Into Avernus** — PCs Fergus, Tiza. Every image (18) into the library;
Elfsong's `map.json` with it. Dungeon `boneyard`: its creatures → run `main`, its
non-PC creatures also → encounter `boneyard`; autosave moves with the run.

**Curse of Strahd** (renamed from Castle Ravenloft) — PCs Aodhan, Hilaria, Keef Girgo,
Seungho, The Menacing Shadow.
- Library: the original page images (`main_floor_ravenloft.png`, …).
- Dungeon `castle-ravenloft`: the manifest's 10 maps, staircases, room labels. Each map's
  `_frame.png` and terrain go in as the dungeon override (D3). Each page's current
  creatures → run `main` (the campaign is mid-run); its non-PC creatures also → one
  encounter per map (`migrated`), for the DM to split later. Orphan pages
  (`high_tower_peak_map10`, `north_tower_peak_map9`) are archived.
- Dungeon `church-of-st-andral`: `ChurchOfStAndral.png` (moved in from `encounters/`) and
  its terrain/lighting; Feast phase 2 → encounter `feast-phase-2` + run `main`. Phase 1
  is archived (not saved correctly; to be redesigned).
- Archived untouched: `before_*`, `ladders_v*`, `staircases_v*`, `pre_*`, `standalone`,
  `*.bak`/`.before_*`, `*_32px.png`, raw `00x.jpg`, `simplemap_strahd_*`,
  `randencounters.py`, the random-encounters `.md`.

## Steps

Re-sequenced 2026-11-05 (D1–D12 unchanged): the app cannot open a one-map dungeon until it
also reads `map.json` and keeps creatures in a run, so steps 2–3 build those as standalone
models, the migration produces real campaigns from them, and step 5 switches `main.py`
over in one change.

1. `gui/save_layout.py` (D12, D3 lookup) + fixture campaign + unit tests. No behaviour
   change. **Done (c8914a9):** `Campaign` / `DungeonLayout` (paths, listings, `resolve` /
   `write_path` / `image` / `calibration_warning`), `slugify` / `unique_slug`,
   `find_campaign`; `make_fixture_campaign` in `tests/test_helpers.py`;
   `tests/test_save_layout.py` (7).
2. `dungeon.json` v2 in `gui/dungeon.py` (D4). **Done:** `version` on `Dungeon`;
   v2 writes `entry_map` and `maps` (a page's id is its map name; repeats and names that
   leave their folder refused); pages carry `ladders`, `door_links`, `staging_cells`;
   `Dungeon.single_map`; atomic `save`. Version 1 still reads/writes as 1 until step 5.
   `tests/test_dungeon_layout.py` (6).
3. Map / page / play-state model, `gui/run_state.py` (D3, D5, D6). **Done:**
   `split_terrain` / `merge_terrain` (old `_terrain.json` shape ⇄ map.json + dungeon page
   + run state; doors matched by edges/cells key), run doc (`new_run`, `map_section`,
   `creatures`, `set_creatures`, `add_encounter` with tag + shifted condition indices,
   `load_run` / `save_run`). `tests/test_run_state.py` (6). All 334 real terrain files
   under `encounters/` round-trip unchanged.
4. `tools/migrate_layout.py` on steps 1–3: dry run reviewed with the user, then applied
   to the three campaigns (D11). **Applied 2026-11-05.** User's calls: Sithicus map.json
   from the newest terrain (its 25 Wall rects kept), run = `_pc_dungeon`; sessions are
   the union of each campaign's old ones (newest join code); the church's map.json from
   Feast phase 2. Checks: every map's terrain rebuilds from the new files (Sithicus
   differs only by those Wall rects), every run controller is seated, Ravenloft keeps
   36 staircases and 135 room labels. Until step 5 the three campaigns open only from
   `_archive/` (old layout, and the game would save there).
5. Switchover in `main.py`, in sub-steps that each keep the suite green:
   - **5a done:** `gui/scene_store.py`; every terrain / creature read and write in
     `main.py` and `floor_overlay.py` goes through `app.store` (`LegacyStore`: today's
     files, no behaviour change).
   - **5b done:** `CampaignStore` (terrain = merge of map.json + dungeon page + run state;
     creatures = run section; map.json written to the dungeon copy only when changed;
     a door's design is kept, so play never rewrites the map). Opening a v2 `dungeon.json`
     (Dungeon → Open, or `run.sh` / `main.py` with a campaign folder, dungeon folder or
     dungeon.json) enters campaign mode on the run's current map; page switches go
     through the store; an unmeasured map learns cols/rows; a v1 manifest leaves campaign
     mode. Session = the campaign's (D9, done here). Effects: `runs/<run>/effects/<map>.json`
     (the engine loads them by path; nothing in the app writes them). Combat:
     `runs/<run>/combat.json`. `tests/test_campaign_open.py` (3). Smoke-opened all four
     migrated dungeons on copies: grids, doors, fog and creatures as before.
   - **Open:** a creature on a blocked cell is skipped on load and dropped by the next save.
     Pre-existing (old page switches lose Ravenloft's Swarm of Bats 9), but terrain-first
     loading also hits the church's Aodhan and Ireena Kolyana and Sithicus's Pixie 18.
   - **Next (5c+):** Save / Save run as / Load in campaign mode, encounters added to the
     run with On Deck by encounter, Generate Dungeon and the multi-floor generator, Load
     PCs from `pcs/` (step 6 folds in), autosave ring paths (step 8), `_map_dir` and file
     browsers.
   Original scope of step 5: open a campaign / dungeon / run; a lone map opens as a
   one-map dungeon; terrain load/save through `merge_terrain` / `split_terrain` (map.json
   written to the dungeon copy only when it changed); page switching through run
   sections; Save / Save run as / Load; encounters added to the run with On Deck by
   encounter; Generate Dungeon and the multi-floor generator (D5, D7). Version 1 dungeon
   reading removed.
6. PCs folder: Save PCs, Load PCs checklist (D8).
7. Campaign session + roster lifetime (D9).
8. Autosave ring under the run (D10).
9. File browser / DM menus / `run.sh` / tools (`encounter_generator.py`,
   `dungeon_from_png.py`, `rescale_to_grid.py`, `ladders_to_staircases.py`), import
   into library (D2).
10. Docs (`memory/`, `CLAUDE.md` file names), suite green.
