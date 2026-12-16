# PC Stats Viewer Plan

An interactive matplotlib viewer (TkAgg, in the `rpg_map` container, seen over noVNC) for
the per-PC stats in `experiments/<batch>/analysis/pc_stats.parquet`. The same renderer
writes the saved PNGs, so the window and the files can't drift apart. It replaces
`analysis/class_hists.py`.

Background: each batch file has 24k rows and 48 columns, including `cls`, `sub`, `role`,
`party_level`, `difficulty` and `winner`. Two batches exist, `bc_l4macro_6k` and
`bc_l4macro_6k_b7c`. Each has 12 classes with at most 5 subclasses per class (Cleric 5,
Wizard 3, the rest 4), and between 242 and 1,698 rows per subclass.

**Status (2026-12-16):** V0 committed bc4026c, V1 committed 1f665d0, V2 committed (see
*V2 notes* below); `class_hists.py` deleted by the user after comparing the PNGs. V3
implemented (341/0; see *V3 notes*); V4 live check passed 2026-12-16. **Plan COMPLETE.**
Note: `METRICS` has **37** stats, so the default view writes 37 PNGs per run, not the 36
that D15 says.

### V2 notes (what V3 builds on)
- `analysis/viewer/view.py`: `View(stat, plots_by="cls", colors_by="sub", filters={},
  batches=(), zoom=None)`; `load(batches)` adds a `batch` column; `select(df, view)` is the
  pure filter-and-group step, returning `Plot(key, curves=[Curve(group, color_index, batch,
  batch_index, values)])`. `options(df, col)` gives a filter's choices, sorted, with
  missing values as `NONE = "—"` last. `filters` maps column → set of kept values
  (`NONE` included); a column not named is unfiltered.
- A group's color index is its place among all the plot's groups in the **unfiltered**
  data, so filters never repaint survivors. A 6th+ group is drawn gray (`OVERFLOW`), never a
  cycled hue (matters for colors-by `role`, which has six values with `—`).
- `analysis/viewer/render.py`: `render(data, view, figsize=SAVE_FIGSIZE) -> Figure`, built
  with `matplotlib.figure.Figure` and constrained layout; the three title lines are
  `fig.text`s above a `rect` that keeps `TITLE_INCHES` free, computed from the figure
  height at render time (V3 should re-render, or reset the rect, on window resize).
  `SAVE_FIGSIZE = (17, 11)`, `SAVE_DPI = 110`.
- Palette: dataviz reference slots 1–5 (`#257de0 #f47230 #00b894 #f2a600 #ee7fac`), passes
  the skill's validator on adjacent pairs (run with the container's `node`); no five hues
  pass all-pairs, so the legend carries identity.
- Batch labels drop the shared `_`-separated prefix (`6k`, `b7c`); with one batch the
  legend omits the batch. Legend means are of the unclipped values.
- All plots share one y axis, as `class_hists.py` did; a tall bin in one class (Bard's
  first bin, ~0.97, on `dmg_total`) flattens the others. Open question for V3.
- Tests: `tests/test_pc_stats_viewer.py` (6 tests, golden edges/heights read from the
  `StepPatch` artists), registered after `test_analysis_metrics.py`.

### V3 notes
- `analysis/viewer/app.py`: `ViewerApp` (Tk + `FigureCanvasTkAgg`); `python3 analysis/viewer
  [BATCH ...]` opens it (default: the last batch by name). Every change, and a window resize
  (debounced 300 ms), re-renders through `render(figsize=canvas size)`, so the title rect is
  always right; the canvas's own resize hook is unbound.
- Stat combobox: category headers (`── offense ──`) in D11 order, selecting one reverts.
  Batch checkbuttons list every `experiments/*/analysis/pc_stats.parquet`; a 5th tick is
  refused; line styles follow tick order. Filter checkbox sets are rebuilt from the ticked
  batches' values, keeping unticked values unticked.
- "Limit to class" with plots by `cls` also zooms to that class, so the other 11 plots don't
  show as "no rows". Filters that empty a plot otherwise (e.g. plots by difficulty, Low
  unticked) still show it as "no rows".
- Save PNG: `views/<stat>_<sha1[:8] of the view>.png`, at `SAVE_FIGSIZE`/`SAVE_DPI`.
- `viewer.sh`: refuses if any container publishes `:6080->`; runs `/entrypoint.sh` (no map
  arg) in the background, waits for `/tmp/.X11-unix/X99`, then the viewer on `:99`.
- Checked headless (Xvfb + `PIL.ImageGrab`, driven by calling the handlers): default grid,
  filter, class limit/zoom, plots by difficulty × colors by role, resize to 1200×800, Save
  PNG. `test_window_helpers` covers the stat list and view hash without a window.

## Step 0: decisions (FROZEN 2026-12-16)

Agreed in a grilling session on 2026-12-16. Q-numbers are the ones from that session.

### Housekeeping
- **D1 (Q2)** The `experiments/gui` → `experiments/from_gui` rename (`gui/gui_record.py`,
  `plans/NPC_LEARNING_PLAN.md`, a comment in `tests/run_all_tests.py`) is committed on
  its own, before any viewer work.
- **D2 (Q3, Q20)** `analysis/pc_stats.py` and `analysis/records.py` get tracked along
  with the viewer. `class_hists.py` is **not** tracked: it is retired in V2. `class_tables.py`,
  `condition_cases.py` and `party_makeup.py` stay untracked.

### One source of truth
- **D3 (Q4)** New `analysis/metrics.py` holds `METRICS`, `RATES` and `bins_for`.
  `pc_stats.py` and the viewer import them from there. Labels and binning are presentation,
  not computation.

### What a plot shows
- **D4 (Q6, Q14)** The layout has two choosers: **plots by** (default `cls`) and **colors by**
  (default `sub`). The default is one plot per class with one curve per subclass, and the
  other columns (`role`, `difficulty`, …) work in either chooser.
- **D5 (Q11)** Every curve is an unfilled step outline. Color shows the colors-by group,
  and line style shows the batch.
- **D6 (Q12)** Each curve is normalized to its own count ("share of combats"), so a
  subclass with 242 rows reads as clearly as one with 1,698.
- **D7 (Q13)** The window shows all plots together, a 3×4 grid for the 12 classes. A
  "zoom to" picker enlarges one plot to fill the canvas.
- **D8 (Q15)** A fixed 5-color categorical palette, validated with the dataviz skill's
  checker. Colors go to groups in alphabetical order within their plot, so a subclass
  keeps its color whatever the filters are.
- **D9 (Q7, Q16)** Up to 4 batches can be ticked at once. Line styles go solid, dashed,
  dotted, dash-dot, in the order the batches are ticked.
- **D10 (Q17)** Means appear in the legend only, one entry per group × batch, for example
  `Life · b7c  n=412 μ=18.3`. No vertical mean lines.
- **D11 (Q26)** The stat combobox groups stats by `METRICS` category (offense, defense,
  control, support, economy), in `METRICS` order, and shows each stat's label. The stat's
  meaning goes on a line under the figure title.
- Bins are shared across every curve in a figure and come from `bins_for` on the pooled
  values, with the folded last bin (`≥`) as now.

### Filters
- **D12 (Q8)** Multi-select checkbox sets for `role`, `party_level`, `difficulty` and
  `winner`, plus a "limit to class" combobox for `cls`, so you can see one class's
  subclasses on their own.

### One renderer, window and PNGs
- **D13 (Q19)** One pure function, `render(data, view) -> Figure`, draws both. `View` is
  a small dataclass holding stat, plots-by, colors-by, filters, batches and zoom. The Tk
  window shows the figure through `FigureCanvasTkAgg`. `--save` draws it with Agg and
  needs no display.
- **D14 (Q5)** Controls are real Tk widgets (ttk Combobox and Checkbuttons) beside the
  canvas, not `matplotlib.widgets`.
- **D15 (Q21)** The **default view** is `cls`/`sub`, all filters open, no zoom, and it
  writes one PNG per stat (36 per run). The old by-class PNGs are dropped.
- **D16 (Q22)** `python3 analysis/viewer --save BATCH [BATCH …] [--levels 1-4]
  [--difficulty High]` writes the default view.
  - One batch: `experiments/<batch>/analysis/hists[_tag]/NN_<stat>.png`
    (`NN` is the stat's position in `METRICS`, as now).
  - Several batches: `experiments/<last batch>/analysis/hists_vs_<other batches>[_tag]/`.
- **D17 (Q23)** A "Save PNG" button in the window writes the current view through the
  same renderer to `experiments/<last batch>/analysis/views/<stat>_<short view hash>.png`.
- **D18 (Q24)** Saved PNGs always use one fixed figure size and dpi, defined as constants
  in the renderer, whatever size the window is.
- **D19 (Q20)** `class_hists.py` is retired. Once you've checked the V2 PNGs, you delete
  it yourself.

### Running it
- **D20 (Q9)** `viewer.sh` runs the window in `rpg_map` with 6080 bound to `127.0.0.1`.
  It refuses to start if a running container already publishes 6080 (noVNC takes one
  viewer at a time, so the viewer and the game can't both be open). It reuses the image's
  display stack without changing it: `/entrypoint.sh` with no arguments keeps
  Xvfb/x11vnc/noVNC up, so `viewer.sh` starts it in the background and then runs
  `DISPLAY=:99 python3 analysis/viewer …`. No `initgui.sh` change and no image rebuild.

### Tests
- **D21 (Q10, Q25, Q27)** Headless tests, registered in `tests/run_all_tests.py`, cover:
  - `metrics.py`: which stats count as rates, integer vs continuous bins, the folded tail.
  - the pure filter-and-group function.
  - a golden check of `render()` on the default view for one stat: the bin edges and
    curve heights behind the figure, not PNG bytes.

  The data is a synthetic DataFrame built in the test (2 classes × 2 subclasses ×
  2 batches, values chosen by hand so the expected heights can be worked out by hand). No
  parquet goes into git. Nothing in the tests drives the Tk window.

## Module layout

```
analysis/metrics.py           METRICS, RATES, bins_for (D3)
analysis/viewer/__main__.py   CLI: window by default, --save for PNGs
analysis/viewer/view.py       View dataclass, load batches, filter and group (pure)
analysis/viewer/render.py     render(data, view) -> Figure, palette, line styles, save size
analysis/viewer/app.py        Tk window: controls, canvas, Save PNG
viewer.sh                     container launch over noVNC (D20)
tests/test_analysis_metrics.py
tests/test_pc_stats_viewer.py
```

`analysis/viewer/__main__.py` puts `analysis/` on `sys.path`, the same way the existing
scripts reach `records`.

## Steps (Q28)

Each step is committed when you ask for it, and pushed only on a separate ask.

- **V0**: commit the `from_gui` rename (D1).
- **V1**: add `analysis/metrics.py`, point `pc_stats.py` at it, track `pc_stats.py` and
  `records.py`, and add `tests/test_analysis_metrics.py` (D2, D3, D21). `class_hists.py`
  is also pointed at `metrics.py` so it keeps working until V2.
- **V2**: add `view.py`, `render.py` and the `--save` mode, with the golden test (D4–D13,
  D15, D16, D18, D21). Run `--save` on both batches and on the pair. You compare the PNGs
  against the old `hists/`, then delete `class_hists.py` (D19). **Done 2026-12-16.**
- **V3**: add `app.py` (Tk window, controls, zoom, Save PNG) and `viewer.sh` (D7, D12, D14,
  D17, D20). **Done 2026-12-16.**
- **V4**: you launch `./viewer.sh` and check it live over noVNC. **Done 2026-12-16.**
