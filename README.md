# DND Battle Map & Combat Simulator

A tactical D&D 5e (2024 rules / SRD 5.2) battle-map viewer and combat engine.
A C++ core handles all the rules — attacks, spells, conditions, movement,
line-of-sight, terrain and lighting — and a pygame GUI lets you place agents on
a map image and run encounters turn by turn.

Scaffolding is human-created, code written by both Claude and human. 

## Features

- Full 2024 class/subclass features across every class, plus feats, weapon
  masteries, and reactions (opportunity attacks, Shield, Counterspell, etc.).
- Data-driven monsters from JSON stat blocks with multiattack, recharge and
  legendary/breath actions; NPCs can be auto-driven in combat.
- Terrain, lighting/darkness, obscurement, factions, summoning, and
  concentration handled by the engine.
- Encounter and dungeon generators; D&D Beyond character import.
- Multi-map dungeons: several map images on one floor plus stacked floors,
  joined by staircases, ladders and doorways. See
  [Multi-Map Dungeons](#multi-map-dungeons-floors--pages) and
  [Adding staircases](#adding-staircases).

## Architecture

- **C++ engine** (`gui/*.cpp`, `gui/*.hpp`) — the rules authority. Compiled
  with pybind11 into the `rpg_battle_map` Python module. Combat, spells,
  conditions, visibility, terrain and factions all live here.
- **Python GUI** (`gui/main.py` + `gui/*.py`) — map rendering, agent
  placement/config dialogs, and turn driving. Serializes encounters to JSON.
- **Tools** (`tools/`) — data pipelines: monster parsing, D&D Beyond character
  import, dungeon/encounter generation, breath-weapon derivation.
- **Data** — `maps/` (map images), `sprites/`, `encounters/` (saved scenes),
  and the JSON stat blocks / spell lists the engine loads.

Everything runs inside a Docker image (`rpg_map`) that bundles the toolchain and
a virtual display served to your browser over noVNC. **That image is the only
supported environment** — building, testing and playing all happen in Linux, in
the container. The installed `rpg_battle_map` extension is a Linux/py3.12 build,
so a host Python cannot import it; there is no native macOS path.

## Build

Builds the C++ extension into `gui/`:

```bash
./build.sh
```

Under the hood this is `cmake -S ./gui -B build -G Ninja` +
`cmake --build build` + `cmake --install build`, run inside the container
(`compile.sh`).

## Run

```bash
./run.sh maps/TestDNDMap.png
```

Then open **http://localhost:6080/vnc.html** in your browser. The left panel is
the battle map; the right panel configures and places agents.

## Test

The suite lives in `tests/test_*.py`, driven by `tests/run_all_tests.py`. Build
the extension and run everything with:

```bash
./test.sh
```

The tests import the compiled `rpg_battle_map` module and read data files
(`spells.json`, `DND2024_MonsterStats.json`, …) from `gui/`, so `run_all_tests.py`
runs each suite with its working directory set to `gui/`. To run a single suite
directly, do the same:

```bash
docker run --rm -v "$HOME":/home/user rpg_map \
  -c "cd /home/user/Claude/DND/gui && python3 ../tests/test_monk.py"
```

The `cd gui` is the working-directory requirement above; the `docker run` is the
environment requirement. Running that inner command on the host instead fails with
`ModuleNotFoundError: rpg_battle_map` — the extension is a Linux build.

### The one C++ suite: `test_rules`

Almost every suite is Python driving the compiled module. The exception is
`tests/test_rules.py`, which is a thin wrapper that runs a **C++ binary**
(`build/test_rules`, built from `gui/test_rules.cpp` by the normal build) and
reports through the same runner. `./test.sh` therefore covers it automatically;
to run it on its own:

```bash
docker run --rm -v "$HOME":/home/user rpg_map \
  -c "cd /home/user/Claude/DND && ./build/test_rules"
```

It is an ELF binary built in the image, so it is a container command too.

It unit-tests `gui/rules.hpp`'s free functions — dice, weapon attack/damage
modifiers, spell save DCs, and `CombatContext`'s JSON round-trip — **directly,
constructing no `CombatEngine` and no `BattleMap`**.

It is C++ rather than Python on purpose. `rules::` has **no pybind11 surface**, so
every Python route to those functions goes through a `CombatEngine` — which is
exactly what this suite is meant to avoid. The binary links `test_rules.cpp` and
nothing else (no `battle_map.cpp`, no OpenCV, no pybind11), so "no engine, no map"
is enforced by the linker rather than by the test author's restraint. That
trade-off, and what binding `rules::` would cost if it is ever wanted, is written
up in [memory/known_limitations.md](memory/known_limitations.md) under
*Architecture / Infrastructure*.

Unlike the Python suites it needs no `gui/` working directory — it reads no data
files.

## Analyzing recorded batches

Arena runs write their encounter records as Parquet tables under
`experiments/<batch>/`. The scripts in `analysis/` read them; like everything
else, they run in the container.

### Recording a batch: `gui/arena.py run --record`

The headless arena plays generated PC parties against XP-budgeted mobs with no
GUI, and `--record` saves every fight. It reads its data JSONs from `gui/`, so run
it from there. This is the command that recorded `bc_l4macro_6k_b7c`:

```bash
docker run --rm -v "$HOME":/home/user rpg_map \
  -c "cd /home/user/Claude/DND/gui && python3 arena.py run --episodes 6000 --jobs 16 \
      --seed 1 --split any --npc-policy l4-macro --round-cap 20 --record mybatch"
```

| Argument | Meaning |
|---|---|
| `--record BATCH` | a bare name is written to `experiments/BATCH/`; a path is used as is. An existing batch is refused, so pick a new name each time |
| `--episodes N` | number of fights |
| `--jobs N` | worker processes (results are the same for any `--jobs`) |
| `--seed S` | base seed: fight *k* uses scenario *k* and combat seed *k*, so the same seed reproduces the batch |
| `--split train\|heldout\|any` | which scenarios to draw from (`any` for both) |
| `--npc-policy P` | how NPCs choose actions: `level1`–`level4`, `l4-macro`, `random-macro`, `bc` / `ppo` (with `--model x.pt`) |
| `--pc-mode Heuristic\|SelfPlay` | how PCs choose actions (`SelfPlay` needs `--pc-model`) |
| `--round-cap N` | a fight still going after N rounds is a draw (default 20) |
| `--arm NAME[=POLICY[:MODEL]]` | repeatable: plays every scenario once per arm, for paired comparisons |

The batch's `manifest.json` records the exact command, the git commit, and hashes
of the `.so` and data files, so you can always tell how it was made. A 6000-fight
batch takes about a minute on 16 jobs. To read one fight in full, use
`python3 tools/print_encounter.py BATCH -e INDEX` (or `--list` to list them).

### Spot-check random fights: `audit_sample.py`

Prints a Markdown table of randomly sampled encounters, as a sanity check. Each row
gives the PC makeup (subclass, class and level), the NPCs, the rounds the fight
lasted, the winner (PCs, NPCs, or Draw when the round cap was hit) and every spell
cast, with PC and NPC casts listed separately. NPC features that work like spells,
such as breath weapons, auras and gazes, are counted as spells and get readable
names (`BreathColdConeMedium` → `Breath Weapon (Cold Cone)`).

```bash
docker run --rm -v "$HOME":/home/user rpg_map \
  -c "cd /home/user/Claude/DND && python3 analysis/audit_sample.py"
```

| Argument | Meaning |
|---|---|
| `batch` | a batch name under `experiments/`, or a path to a batch directory (default `bc_l4macro_6k_b7c`) |
| `-n N` | how many encounters to sample (default 20) |
| `--seed S` | sampling seed (default fixed, so the same command gives the same sample) |
| `--ids I …` | print these encounter indices instead of a random sample |

For example, `python3 analysis/audit_sample.py mybatch -n 10 --seed 7` or
`python3 analysis/audit_sample.py --ids 210 382`. The table is Markdown, so
redirecting the output to a `.md` file renders it as a table.

### Spell values for generated PCs: [SPELL_ANALYSIS.md](SPELL_ANALYSIS.md)

How much each spell is worth to a generated PC, measured from 60,000 recorded
fights, and the per-spell draw weights that follow from it. The method, the
results and the limits of the measurement are in
[SPELL_ANALYSIS.md](SPELL_ANALYSIS.md). The same document with sortable,
filterable tables is in [SPELL_ANALYSIS.html](SPELL_ANALYSIS.html); open it in a
browser. Both files are written by `analysis/spell_analysis.py` from the batch
names:

```bash
docker run --rm -v "$HOME":/home/user rpg_map \
  -c "cd /home/user/Claude/DND && python3 analysis/spell_analysis.py BATCH1 BATCH2 ..."
```

## Scenario files

A scenario is a fight frozen at the start of one turn, in `scenarios/<name>/`
(gitignored). To open one:

1. `./run.sh scenarios/<name>/<name>.png`
2. **Agents… → Load…** → `<name>_agents.json`. The fight resumes on that turn.
   PCs are DM-driven and NPCs are automated.

To write one (in the container, like every command here):

```bash
# a recorded arena fight at turn N (Playback's "Turn N"):
python3 tools/scenario.py fork path/to/trace.jsonl --turn N
python3 tools/scenario.py fork --batch BATCH --encounter ID --turn N
# a hand-written scene (format in the tool's docstring; example: scenarios/w1_check.json):
python3 tools/scenario.py spec scenarios/<name>.json
```

In Playback, **Fork here** does the same for the turn on screen. It works on
arena traces only. A fork refuses if the re-run doesn't match the recording,
which means the recording came from another commit.

## Forecasts: exact odds for an attack or a turn

The engine can calculate exactly what an attack or a whole weapon turn will
do, without rolling anything. It works out every possible result and how likely
each one is. The plan is [plans/WIN_PROB_PLAN.md](plans/WIN_PROB_PLAN.md). What
the forecasts leave out is listed under "Layer 2 turn forecast" in
[memory/known_limitations.md](memory/known_limitations.md).

- **Layer 1, one roll.** `forecast_attack`, `forecast_spell_attack` and
  `forecast_save` give the chance to hit, crit or fail the save, plus the damage
  distribution of each outcome. That distribution is a PMF: a list where entry
  *d* is the chance of dealing exactly *d* damage. They read the same
  modifiers the engine uses when it rolls: advantage and its sources, Bless,
  Rage, Great Weapon Fighting, Graze, resistance and so on.
  `forecast_concentration_break` gives the chance a damage PMF ends a
  creature's concentration.
- **Layer 2, one weapon turn.** `forecast_turn(bm, idx, strategy=None,
  forced_target=-1)` follows the creature's turn swing by swing, on copies of
  the board, using the same decisions the automated NPC makes. The NPC picks
  its target, picks a new one when a target drops, and steps in to reach it.
  The forecast also covers Action Surge, Haste's extra action, Horde Breaker,
  on-hit riders and smites, Precision Attack and Bardic Inspiration on a near
  miss, and a concentration check on each damage chunk. When a rider forces a
  save (Trip, Menacing, Stunning Strike, Shield Bash, Hurl Through Hell, …),
  the turn branches on it. A condition that lands (Prone, Stunned, Frightened,
  pushed, banished) changes the swings after it, and a Legendary Resistance is
  spent where the engine would spend one. It returns:

  | Key | Meaning |
  |---|---|
  | `kind` | `weapon` for a forecast turn. Otherwise it says why there is no forecast: `no_target`, `no_reach`, `conceal_cast`, `not_weapon_turn` or `cannot_act` |
  | `strategy` | the NPC strategy the turn was forecast under |
  | `creatures` | per creature it touches: `damage` and `hp` PMFs, `p_drop`, `p_concentration_break`, and `conditions` (the chance the turn applies each one: `prone`, `stunned`, `frightened`, `pushed`, `banished`, `legendary_resistance`, …) |
  | `resources` | chance the turn spends each resource (Action Surge, a smite slot, a superiority die, …) |
  | `branches` | how the turn can end, most likely first: `p`, the `events` along the way, and the HP PMFs at the end |
  | `expected_swings` | mean number of attacks made |
  | `unmodelled` | features this turn has that the forecast leaves out, so you know what the numbers ignore |

To print a forecast for a scenario, use `tools/forecast_probe.py`. It loads the
scene the way **Agents… → Load…** does, so it sees what the GUI sees:

```bash
docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND && \
  python3 tools/forecast_probe.py scenarios/w2d_gwf_rage Brak Ogre"          # one attack
docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND && \
  python3 tools/forecast_probe.py scenarios/w2d_gwf_rage Brak --turn"       # Brak's whole turn
```

| Argument | Meaning |
|---|---|
| `scenario` | a scenario folder or its `_agents.json` |
| `attacker` / `creature` | who attacks, by name |
| `targets` | one target, or several comma-separated (one forecast each, for an area spell) |
| weapon or spell | the fourth argument: a weapon slot number or name (default the first weapon), or a spell name |
| `--slot L` | spell slot level |
| `--turn` | forecast the creature's whole weapon turn instead of one attack |
| `--strategy NAME` | with `--turn`, the NPC strategy to use (default: the one the engine would pick) |

To check a forecast against play, make the same attack in the GUI: the combat
log's to-hit and damage lines should show the same pieces the probe prints.

### Checking the turn forecast against real turns: `tools/forecast_drift.py`

This tool checks Layer 2 against the engine itself. For each scene it
forecasts one creature's turn. Then it plays that same turn N times for real,
on seeded copies of the board, and compares the two. Use it after a change to
the engine, the NPC rules or the forecast, and when tuning the NPC decision
tree against the forecast.

```bash
docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND && \
  python3 tools/forecast_drift.py run --n 4000"                  # every scene
docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND && \
  python3 tools/forecast_drift.py run bm monk --n 20000 --seed 7" # some scenes, more turns
python3 tools/forecast_drift.py list                              # the scenes (in the container)
python3 tools/forecast_drift.py plot drift_out/*.json             # redraw saved results
```

For each creature the turn touches, it compares HP after the turn, mean HP
lost, P(drop), P(concentration ends) and P(each condition). It also prints the
resources the actor spends and the `unmodelled` list. Output goes to
`drift_out/`, which is gitignored:

| File | What it holds |
|---|---|
| `<scene>.json` | every number (forecast, observed counts, σ, pull), to compare runs |
| `<scene>.png` | the HP-after histogram (real turns as bars with ±1σ, the forecast as dots) and a probability panel |
| `summary.png` / `summary.txt` | the pull, (forecast − observed) / σ, of every quantity in every scene; the text flags any beyond 3σ |

Read a run like this. Pulls scatter around 0, and about 95% fall within ±2σ.
A quantity that sits beyond 3σ again on a second seed is a real disagreement.
Conditions are counted only on creatures still standing at the end of the turn,
because a downed creature is always Prone, so the scenes use tough foes. The
HP-after TV distance includes sampling noise: compare it between runs rather
than reading it on its own. Trial *k* uses engine seed `seed + 7919·k`,
because consecutive seeds correlate. To add a scene, add a builder to `SCENES`
at the top of the file. It returns the board, the actor, the foes, and an
optional hook that runs after `begin_turn`.

## Multi-Map Dungeons (floors & pages)

A dungeon is several map PNGs ("pages") placed on one shared global `(X, Y, Z)`
grid: `Z` is the floor, `(X, Y)` a cell on that floor. Each page keeps its own
encounter sidecars (`*_agents.json`, `*_terrain.json`, …); a `<name>.dungeon.json`
manifest records where each page sits on the grid and which one is the entry.
Opening an encounter whose folder holds a matching `.dungeon.json` enters dungeon
mode automatically.

**Build one by hand** (right panel → **Dungeon…**):

1. **New Dungeon (this map)** — makes the current map + encounter page 1 at
   origin `(0, 0, 0)` and writes the manifest. (The map needs a grid — use
   **Set Grid…** first if it has none.)
2. **Add Page…** — pick another PNG. It is placed east of the floor's rightmost
   page with a fresh empty encounter, and becomes the active page.
3. **Pages / Overview…** — the floor map and page list. Select a page (in the
   list or on the map) to set its global **origin** (X/Y/Z), make it the entry
   page (★), jump to it, or remove it. Pages that abut on the grid become each
   other's West/North/South/East neighbours.
4. **Save Dungeon** — writes the manifest plus the active page's scene.

**Generate one**: *Generate Dungeon* with **Floors > 1** (and/or *Each floor
N×M*) carves every floor/tile, populates it, links the floors with **ladders** and
the abutting maps on each floor with **linked doors** (one per shared edge,
tunnelled to the nearest room on both sides), and writes the manifest for you.

**Moving around:** the panel's Floor-nav block pages between abutting maps
(West/North/South/East) and changes floors (Floor ±). In play, a creature uses a
**staircase** (terrain editor type **[9]**, see below) or a **ladder** (type **[6]**) to
change floor, or an **open door linked to a neighbouring map** (terrain editor **[K]**) to
cross to it; all are explicit menu actions that carry the creature to the target page.

### Adding staircases

A staircase joins two cells on **adjacent floors** (Z and Z ± 1). Its ends need not line up:
each can be any cell on its floor. For a taller stair, place one staircase per floor
crossed. Both floors need to be pages of the open dungeon, each with a grid.

**Place one:**

1. Go to one of the two floors. Open **Terrain… → Edit…** and press **[9]**, or click that
   floor's **Stairs** item in **Dungeon… → Floors…**.
2. Left-click the staircase's square on this floor. If the yellow line at the top says
   *finish Staircase N*, an unfinished staircase is waiting; press **[F]** first, until it
   says *place Staircase N*.
3. Press **Floor +** or **Floor -** in the sidebar. The view switches to that floor, with the
   editor still open.
4. Left-click the staircase's square on the new floor. The view returns to the first floor,
   ready for the next one.
5. Press **Esc** to save and close, and choose **Overwrite** if asked.

To stop partway, press **Esc** or **Enter** before step 4. That leaves the staircase
unfinished and goes back to the first floor, with the editor still open. To finish it later,
select it, press **[B]** and carry on from step 3. If both floors already have an unfinished
staircase, right-click one and choose **Link to…**.

Click without dragging: a plain drag pans the map. **[Tab]** hides or shows the directions.

**Numbers:** a new staircase takes the lowest number not in use, so a deleted one's number
comes back. Renaming to a number (*Staircase 7*, or just *7*) changes the number on the map
too; if another staircase has it, the two swap.

**The sidebar while editing terrain:** the Floor buttons save the page and keep the editor
open on the next one. Any other button saves and closes the editor, then does its job.

**Change one** (Staircase tool on; click an end to select it):

| Input | Does |
|---|---|
| Ctrl+drag an end, or **[M]** then click | Move that end |
| **[B]** | Pick up the selected unfinished staircase: then change floors and click its square there |
| **[N]** / **[L]** | Rename or renumber / label (e.g. the book key, `K21`) |
| **[Del]** or Backspace | Delete the whole staircase, both ends |
| **Ctrl+Z** | Undo the last staircase edit |
| Right-click an end | Go to the other end, unlink, or link an unfinished end |
| Shift+click an end | Put another staircase's end on the same cell |
| Click a shared cell again | Select the next staircase there |

**Dungeon… → Staircases…** lists every staircase and marks unfinished ones. From there you
can go to either end, rename, relabel or delete.

**Use one:** out of combat, select a creature and click the staircase, then choose
**Ascend** / **Descend**, or the **Party:** row to bring every party token on the map. They
land on the other end's cell, or on open floor near it if that cell is blocked or taken. An
unfinished staircase draws grey and can't be used. A click on an end with a creature standing
on it picks the creature, so move it off the end first.

### Releases, resets and save files (campaign dungeons)

- **Release** (Dungeon Configuration) snapshots the dungeon's design and the current board,
  PCs included, as the next `V0`, `V1`, … under `<dungeon>/releases/`. Releases are read-only.
- **Reset Dungeon** (setup panel, Table menu) puts creatures, HP, fog, doors and effects back
  to the newest release, or an older one from `Releases…`. Map fixes made since then stay. It
  writes a `before reset` save first, so it can be undone.
- **Save files** are written at every turn start and by **Save Game**, under
  `<dungeon>/runs/<run>/saves/`. A run keeps the last 10 turn saves by default (`Save limit`
  in the Table menu). Saved games are never dropped.
- **Load Save File…** picks a save by fight, round and turn and returns to its map and fight,
  on the current design.

### Known limitations

- **One page is simulated at a time.** A staircase, ladder or linked door is a discrete
  transition: the current scene is saved, the target page is loaded, and the
  crossing creature is placed on it. Monsters on other pages are frozen on disk.
- **No cross-boundary combat or pursuit** — you cannot see, move, or attack
  across a portal, and initiative does not follow you to another page.
- **Portals are out-of-combat only** (as is paging/changing floors); crossing
  during a fight is refused until cross-page combat exists.
- **Pages must share a cell size** for their global coordinates to line up; use
  **Set Grid…** on each page.
- Only the acting creature crosses a portal unless you pick the menu's **Party:**
  row — the rest of the party does not follow automatically.

## License

Includes material from the System Reference Document 5.2 by Wizards of the Coast
LLC, licensed under CC BY 4.0. See [LICENSE](LICENSE).
