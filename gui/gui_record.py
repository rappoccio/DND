"""GUI fights on the encounter record (NPC_LEARNING_PLAN.md Step 5d.3, E13–E15, E17).

Recording is always on in the GUI (E13). Every engine fight records from initiative to its
end, and writes a **one-encounter batch** (E14), the arena's layout in miniature::

    runs/<run>/records/<batch>/manifest.json
    runs/<run>/records/<batch>/<table>/part-000.parquet

``<batch>`` is ``<YYYYmmdd-HHMMSS.mmm>_<dungeon>_<map>`` and the ``encounter_id`` is ``<batch>:0``,
so a later tool can gather live encounters across runs (``encounter_store.open_batches``).
A board outside a campaign dungeon writes under ``experiments/from_gui/`` instead.

Human turns are recorded by the same recorder with ``driver`` human and no decision row
(E15); automated turns add their decision row, as the arena does. The fight's
``sim_trace.jsonl`` header carries the same ``encounter_id`` (E17).

Lifecycle, driven from app_initiative / app_persist / main:
  start(app)            begin_combat, before initiative is rolled
  start(app, True)      a fight restored from a save (a fresh, ``resumed`` record)
  on_round(app)         the round tick
  note_decision(...)    after each automated step of an NPC's turn
  finish(app, reason)   end of combat ("end", "discarded"), or "superseded" by a load
Tracker mode (dice at the table) is not recorded: the engine rolls nothing there.

Ground rule, as for the trace: a recording failure prints one line and never stops a fight.
"""

from __future__ import annotations

import os
import re
import time

# Write batches here instead (tests; the suite runner sets RPG_RECORD_ROOT to a scratch folder).
ROOT_OVERRIDE: str | None = os.environ.get("RPG_RECORD_ROOT") or None
RECORDS_DIR = "records"


# ── Where a fight's batch goes ───────────────────────────────────────────────

def _where(app) -> tuple[str, str | None, str | None]:
    """(root directory, dungeon, run) for this board's batches."""
    from scene_store import CampaignStore
    store = getattr(app, "store", None)
    if isinstance(store, CampaignStore):
        dungeon, run = store.layout.name, store.run_name
        root = os.path.join(store.layout.run_dir(run), RECORDS_DIR)
    else:
        import encounter_store
        dungeon, run = None, None
        root = os.path.join(encounter_store.EXPERIMENTS, "from_gui")
    return (ROOT_OVERRIDE or root), dungeon, run


def _map_name(app) -> str:
    page = getattr(app, "dungeon_page", None)
    if page is not None and getattr(page, "id", None):
        return str(page.id)
    path = getattr(app, "_map_path", "") or "map"
    return os.path.splitext(os.path.basename(path))[0]


def _safe(s: str) -> str:
    return re.sub(r"[^A-Za-z0-9._-]+", "-", s).strip("-") or "x"


# ── Lifecycle ────────────────────────────────────────────────────────────────

def start(app, resumed: bool = False) -> None:
    """Start a fresh record of the fight on the board (any open one is dropped unwritten:
    callers ``finish`` first when it should be kept)."""
    app._enc = None
    if getattr(app, "tracker_mode", False):
        return
    try:
        root, dungeon, run = _where(app)
        map_name = _map_name(app)
        now = time.time()
        stamp = f"{time.strftime('%Y%m%d-%H%M%S', time.localtime(now))}.{int(now * 1000) % 1000:03d}"
        batch = _safe(f"{stamp}_{dungeon or 'board'}_{map_name}")
        doc = app._trace_agents_doc() or {}
        app.combat.record_start(app.bm)
        app.combat.record_round(int(app.round_num) if resumed else 0)
        app._enc = {"batch": batch, "id": f"{batch}:0", "root": root, "dungeon": dungeon,
                    "run": run, "map": map_name, "resumed": resumed,
                    "agents": list(doc.get("agents") or []), "decisions": [],
                    "t0": time.perf_counter()}
    except Exception as e:                       # noqa: BLE001 — never stop a fight
        print(f"[ENCOUNTER RECORD] not recording this fight: {e}")
        app._enc = None


def encounter_id(app) -> str | None:
    enc = getattr(app, "_enc", None)
    return enc["id"] if enc else None


def on_round(app) -> None:
    if getattr(app, "_enc", None):
        app.combat.record_round(int(app.round_num))


def note_decision(app, idx: int, decision) -> None:
    """The open turn's decision row. A parked turn's resume reports its launch's decision
    again: the last one wins, as in the arena."""
    enc = getattr(app, "_enc", None)
    if not enc:
        return
    import encounter_store
    row = encounter_store.decision_row(app.combat.record_turn(), idx, decision)
    if row is None or row["turn"] < 0:
        return
    rows = enc["decisions"]
    if rows and rows[-1]["turn"] == row["turn"]:
        rows[-1] = row
    else:
        rows.append(row)


def abandon(app) -> None:
    """Stop without writing (a fight that never started: no initiative)."""
    if getattr(app, "_enc", None):
        app.combat.record_stop(app.bm)
    app._enc = None


def _outcome(app, reason: str, n_turns: int) -> dict:
    import encounter_store as es
    alive: dict[int, int] = {}
    for i, pt in enumerate(app.bm.placed_agents):
        if pt.removed_from_play or pt.conditions.dead or app.bm.is_agent_on_deck(i):
            continue
        if pt.summon_spell == es.ILLUSION or pt.stats.hp_cur <= 0:
            continue
        alive[pt.faction] = alive.get(pt.faction, 0) + 1
    winner = None
    if len(alive) == 1:
        f = next(iter(alive))
        winner = es.SIDES.get(f, str(f))
    return {"winner": winner, "reason": reason, "rounds": int(app.round_num) + 1,
            "turns": n_turns,
            "standing": {side: alive.get(f, 0) for f, side in es.SIDES.items()},
            "hp_frac": {side: round(es.side_hp_frac(app.bm, f), 4)
                        for f, side in es.SIDES.items()}}


def finish(app, reason: str) -> str | None:
    """Stop recording and write the fight's batch. Returns its directory, or None."""
    enc = getattr(app, "_enc", None)
    app._enc = None
    if not enc:
        return None
    try:
        import encounter_store as es
        eng, bm = app.combat, app.bm
        eng.record_stop(bm)
        record = eng.encounter_record()
        completeness = eng.record_completeness()
        n_turns = len(record["turns"]["turn"])
        outcome = _outcome(app, reason, n_turns)
        fight_s = round(time.perf_counter() - enc["t0"], 3)
        tables = es.gui_encounter_tables(
            encounter_id=enc["id"], batch=enc["batch"], outcome=outcome, record=record,
            creatures=es.creature_rows(eng, bm, enc["agents"]), decisions=enc["decisions"],
            map_path=getattr(app, "_map_path", "") or enc["map"], dungeon=enc["dungeon"],
            run=enc["run"], resumed=enc["resumed"], seed=getattr(app, "combat_seed", None),
            fight_s=fight_s)
        d = os.path.join(enc["root"], enc["batch"])
        k = 2
        while os.path.exists(d):                 # two fights started in the same millisecond
            d = os.path.join(enc["root"], f"{enc['batch']}-{k}")
            k += 1
        w = es.BatchWriter(d)
        w.add(0, tables)
        w.close()
        es.write_manifest(
            d, batch=enc["batch"], argv=[], encounters=1, wall_s=fight_s,
            config={"source": "gui", "map": enc["map"], "dungeon": enc["dungeon"],
                    "run": enc["run"], "resumed": enc["resumed"]},
            arms={"gui": {"npc_policy": "gui", "pc_mode": "Human"}},
            extra={"encounter_id": enc["id"], "outcome": outcome,
                   "completeness": {k2: completeness[k2] for k2 in
                                    ("dice", "orphans", "unsegmented", "orphan_sites")}})
        if completeness["orphans"]:
            print(f"[ENCOUNTER RECORD] {completeness['orphans']} dice off the record: "
                  f"{completeness['orphan_sites']}")
        return d
    except Exception as e:                       # noqa: BLE001 — never stop a fight
        print(f"[ENCOUNTER RECORD] fight not written: {e}")
        return None


# ── Python-side features that roll (Second Wind, Tireless, Planar Binding) ─────

def segment(app, kind: str, actor: int, action: str) -> None:
    """Open a top-level segment of the open turn (no-op when not recording)."""
    app.combat.record_segment(kind, actor, action)


def open_roll(app, kind: str, roller: int, target: int = -1, label: str = "") -> int:
    return app.combat.record_open_roll(kind, roller, target, label)


def close_roll(app, roll_id: int, **kw) -> None:
    app.combat.record_close_roll(roll_id, **kw)
