# Handoff: arena batch recording runs out of memory

*Written 2026-12-22 at 05168dc, with 6b.5 work uncommitted in the tree (355/0). Found during 6b.5
(`plans/NPC_6B5_HANDOFF.md`).*

## Resolved 2026-12-22

The workers leaked, not the main process. `run_episode` installs its rank closure with
`eng.set_npc_policy`; the engine holds the closure and the closure holds `eng` and the fight, a
cycle through C++ that Python's GC can't see, so every episode's engine stayed alive (223 of 280
`_Fight`s still alive in one process). Fix: `eng.clear_npc_policy()` in a `finally` after
`fight.run()`. A 20k `--jobs 16 --record` run then held workers flat at ~272 MB (was 280→450 MB
over 6k) and container use at ~4.6 GB. The main process still grows ~11 KB/episode (the `outs`
list), ~1.4 GB at 60k, left as is. Suite 355/0, determinism golden unchanged.

## Symptom

```bash
docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND/gui && \
  python3 arena.py run --episodes 60000 --jobs 16 --seed 1 --split train \
  --npc-policy l4-macro --round-cap 20 --record spellvals_60k_train_05168dc"
```

This was killed with **exit 137** (the OOM killer) at about episode **6,380**. Nothing went to stderr
besides the pygame banners. The same command at `--episodes 6000` finishes, and ten 6k runs (seeds
1–10) all finished. Their wall time crept up from 74 s to about 88 s, which may or may not matter.
A 6k run finishing and a 60k run dying just past 6.4k suggests memory grows with episodes, and 6k
sits just under the limit.

Leftover: `experiments/spellvals_60k_train_05168dc/` is unreadable (the writer never closed, so
the Parquet files have no footers). The user deletes it; don't `rm -rf` it.

## What's measured so far

- The Docker VM has **8 GB** (`docker info`: MemTotal 8317267968) and 18 CPUs.
- A 2000-episode `--jobs 16 --record` run: at 15 s, container used memory was **about 5 GB**, and
  the worker processes averaged **about 324 MB RSS** (max about 667 MB). So the 16 workers alone
  start near 5 GB. Only two samples were taken, because the run finished too fast. **Not yet
  known: whether the workers, the main process, or both grow per episode.**
- A 6000-episode run sampling every 5 s was set up to answer that, but not run (the user stopped
  it to hand off). Its approach: a background `ps -eo pid,ppid,rss,args` loop inside the same
  container, with the main process found by `arena.py` in its args and the workers as its
  children, plus `free -m`.

## Where to look (code read, nothing confirmed)

- `gui/arena.py` `run_batch`: a `spawn` `multiprocessing.Pool` with `pool.imap`, and **no
  `maxtasksperchild`**. Each worker keeps one `Arena` (`_ARENA`, built in `_worker_init`) for
  its whole life, so any per-episode growth in the worker (engine objects, Python caches, the
  pybind `.so`) accumulates for about 3,750 episodes per worker on a 60k run.
- Main process (`main`, `cmd run`): `outs.append(o)` keeps every outcome dict (with `scenario`
  details) for `_summary`. That's small per episode but grows linearly. `imap` also buffers
  results that arrive out of order.
- `gui/encounter_store.py` `BatchWriter`: buffers per worker and flushes every 64 encounters, so
  it should be flat. The `ParquetWriter` row-group metadata grows slowly.
- With `--record`, each result ships its Arrow tables (`_tables`) back through the pool's
  result pipe.

## Suggested steps

1. Measure: a 6k `--jobs 16 --record` run with the RSS sampler. Plot or tabulate main RSS and
   mean/max worker RSS against time or episodes done. Repeat without `--record`, and at
   `--jobs 1`, to separate the recorder from the engine.
2. If the workers grow: find out where, with `tracemalloc` snapshots in one worker across N
   episodes (Python side). If Python stays flat while RSS grows, the leak is in C++ (engine
   / `BattleMap` not freed); bisect with `run_episode` in a loop.
3. Mitigations, in order of preference: fix the leak itself; else `maxtasksperchild` on the
   pool (keep `_WORKER_ID` part numbering unique per process: today it comes from a shared
   counter, so a replacement worker gets a new part number, which is fine for the writer);
   else drop the full `outs` list for a running summary in the main process.
4. Check: a 60k recording finishes (or 20k+, with flat RSS), and the suite passes (`./test.sh`).
   The determinism golden must not change.

All runs happen in the container. Building and testing are fine as Opus; commit only when asked.
