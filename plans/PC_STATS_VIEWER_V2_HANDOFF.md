# Handoff: PC Stats Viewer, step V2

Read `plans/PC_STATS_VIEWER_PLAN.md` first. Its Step 0 (D1 to D21) is frozen. This note covers
only what V2 needs and what V0 and V1 left behind.

## Where things stand
- V0 `bc4026c`: `experiments/gui` was renamed to `experiments/from_gui`.
- V1 `1f665d0`: `analysis/metrics.py` holds `METRICS` (37 stats, as name → (category, label,
  meaning), in plotting order), `RATES` and `bins_for(values, metric) -> (edges, folded)`.
  `pc_stats.py` and `records.py` are now tracked. `tests/test_analysis_metrics.py` is
  registered in the runner and passes. `class_hists.py` is untracked; it now imports from
  `metrics.py` and still works.
- Nothing is pushed.

## V2 scope (D4 to D13, D15, D16, D18, D21)
Create these files:
- `analysis/viewer/__init__.py`, plus `__main__.py`, which puts `analysis/` on `sys.path`
  the same way `pc_stats.py` does. It takes
  `--save BATCH [BATCH …] [--levels 1-4] [--difficulty High]`. V2 needs only `--save`; the
  window comes in V3. With no `--save` it can print "window not built yet (V3)".
- `analysis/viewer/view.py`:
  - a `View` dataclass with stat, plots_by (default `cls`), colors_by (default `sub`),
    filters, batches and zoom;
  - a loader that reads `experiments/<batch>/analysis/pc_stats.parquet` for each batch
    and adds a `batch` column;
  - a **pure** filter-and-group function.
- `analysis/viewer/render.py`: `render(data, view) -> Figure`. It holds the palette, the line
  styles (solid, dashed, dotted, dash-dot), and the save-size constants `SAVE_FIGSIZE` and
  `SAVE_DPI`. It must not call pyplot's global state: build the figure with
  `matplotlib.figure.Figure` so that Agg (`--save`) and TkAgg (V3) share the code.
- `tests/test_pc_stats_viewer.py`, registered in `tests/run_all_tests.py` next to
  `test_analysis_metrics.py`.

How the figures must look (from the plan):
- **Curves:** each curve is an unfilled step outline (`ax.stairs` or `hist(histtype="step")`).
  Color shows the colors-by group and line style shows the batch.
- **Normalization:** each curve is normalized to its own count.
- **Bins:** use `bins_for` on the values pooled over every curve in the figure. Clip the
  folded tail into the last bin (`edges[-1] - 1e-9`, as `class_hists.draw` does) and put
  `(last bin ≥)` on the x label.
- **Legend:** one entry per group × batch, e.g. `Life · b7c  n=412 μ=18.3`. Means go in the
  legend only, with no vertical mean lines. Keep the labels short: drop the `Cleric.` prefix
  from `sub`, and shorten a batch name to its suffix after the shared prefix
  (`bc_l4macro_6k` / `bc_l4macro_6k_b7c` become `6k` / `b7c`). The exact form of the
  shortening is your call; say what you chose.
- **Colors (D8):** a fixed 5-color palette, checked with the **dataviz skill's** validator.
  Load the skill with the Skill tool; do not search the disk for it. Groups take colors in
  alphabetical order within their plot.
- **Layout:** the default view is a 3×4 grid of the 12 classes. With zoom set, one plot fills
  the canvas.
- **Title:** stat label as the title, `METRICS` meaning on the line under it, then the batch(es),
  the n, and the filters.

`--save` output paths (D16):
- one batch: `experiments/<batch>/analysis/hists[_tag]/NN_<stat>.png`;
- several batches: `experiments/<last>/analysis/hists_vs_<others>[_tag]/`.

`NN` is the stat's 1-based position in `METRICS`. Build `_tag` the way `class_hists.py`
does (`L1-4`, `High`). There are 37 PNGs per run.

## Data facts that matter
- Each batch has 24,000 rows and 48 columns. Both batches already have
  `analysis/pc_stats.parquet`: `bc_l4macro_6k` and `bc_l4macro_6k_b7c` (`pc_stats.py`
  reproduces the b7c one exactly).
- **There are None values.** `role` is None in 4,788 rows; the other roles are
  ST, SUP, MT, DEF and CC. `winner` is None in 844 rows (draws); otherwise it is `pc` or `npc`.
  `sorted()` on those columns raises a TypeError, so the filter sets need an explicit
  "none" option. Decide how to show it (for example "—") and test it.
- `difficulty` takes the values Low, Moderate and High. `party_level` runs from 1 to 20, and
  level 5 is heavy, with 5,628 rows.
- `sub` is written `Class.Subclass` (for example `Cleric.LifeDomain`), so it is always
  unique within a `cls`. There are at most 5 per class: Cleric has 5, Wizard 3, the rest 4.
- matplotlib is 3.9.2 in `rpg_map`.

## The golden test (D21)
Build the test's data by hand: 2 classes × 2 subclasses × 2 batches. Pick values so that
the bin edges and the normalized heights can be worked out on paper. Check that
`render()` on the default view for one stat produces those edges and heights, reading
them back from the Figure's artists (for example, the `StepPatch` values and edges), not
from PNG bytes. Add a test of the pure filter-and-group function as well, including the
None role and winner. No parquet goes into git.

## Acceptance for V2
1. `tests/test_pc_stats_viewer.py` and `tests/test_analysis_metrics.py` pass in the
   container.
2. `--save` runs on each batch and on the pair:
   ```bash
   docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND && \
     python3 analysis/viewer --save bc_l4macro_6k && \
     python3 analysis/viewer --save bc_l4macro_6k_b7c && \
     python3 analysis/viewer --save bc_l4macro_6k bc_l4macro_6k_b7c"
   ```
   **Warning:** the single-batch runs write into `hists/`, which already holds the old
   `class_hists.py` PNGs (`NN_<stat>_class.png` and `NN_<stat>_subclass.png`). The new
   names are `NN_<stat>.png`, so nothing is overwritten. But the old files are still there for
   the user to compare against. Don't delete them; the user does.
3. The user compares the PNGs with the old ones, then deletes `class_hists.py` (D19). Do
   not delete it yourself.
4. Commit when the user asks. Stage files by name. Don't push.

## Rules for this session
- Every run happens in `rpg_map`. Don't run anything on the host, and never run
  `docker build`.
- Don't search the whole filesystem (`find /`): it hangs. The repo, `~/.claude` and the
  Skill tool are enough.
