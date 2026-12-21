#!/usr/bin/env python3
"""Encounter records on disk: the Parquet batch writer and reader (NPC_LEARNING_PLAN.md 5d.2).

A **batch** is a directory (E9)::

    experiments/<batch>/manifest.json
    experiments/<batch>/<table>/part-NNN.parquet      one part per worker, per table

read back as one pyarrow dataset per table. Every row carries ``encounter_id`` =
``<batch>:<index>`` (E9). The tables (E8):

  encounters   one row per encounter: config, seeds, arm, split, map, outcome, HP left
  creatures    the roster: name, side, class / level or CR, archetype, role, start cell, max HP
  turns, segments, rolls, modifiers, replacements, damage, effects
               the C++ recorder's tables (5d.1), keyed by (encounter_id, turn / segment / roll)
  decisions    one row per automated turn: level, archetype, rung, strategy, the macro taken,
               and a generated PC's band draw (6b.1, K5: options, probabilities, the pick)
  features     one row per policy call of a recorded ``l4-macro`` arm (5d.5, E6/E18): the
               model's input (``ml.features``, flattened), the candidates' legality and targets,
               and Level 4's label (the candidate index; -1 = Defer). Keyed by (encounter_id,
               turn, call): a turn that parks and resumes asks the policy again.

Schemas are fixed here, so every part file of every batch agrees; a change to any of them bumps
``RECORD_VERSION`` (E11). ``features`` rows also follow ``FEATURE_VERSION``.
"""

from __future__ import annotations

import glob
import hashlib
import json
import os
import subprocess
import time
import warnings

import pyarrow as pa
import pyarrow.dataset as pads
import pyarrow.parquet as pq

RECORD_VERSION = 4         # 2 (5d.3): encounters gains source, dungeon, run, resumed
                           # 3 (5d.5): the features table
                           # 4 (6b.1, K5): decisions gains band_options / band_probs /
                           #   band_pick / band_default, a generated PC's band draw
_GUI_DIR = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.dirname(_GUI_DIR)
EXPERIMENTS = os.path.join(_REPO, "experiments")

I32, I64, F32, F64 = pa.int32(), pa.int64(), pa.float32(), pa.float64()
STR, BOOL = pa.string(), pa.bool_()
CELL = pa.struct([("col", I32), ("row", I32)])

SCHEMAS: dict[str, pa.Schema] = {
    "encounters": pa.schema([
        ("encounter_id", STR), ("batch", STR), ("index", I64), ("source", STR),
        ("dungeon", STR), ("run", STR), ("resumed", BOOL), ("episode", I64), ("arm", STR),
        ("npc_policy", STR), ("pc_mode", STR), ("pc_policy", STR), ("model", STR),
        ("scenario_seed", I64), ("seed", I64), ("scenario_hash", STR), ("split", STR),
        ("map", STR), ("terrain", STR), ("party_source", STR), ("party_template", STR),
        ("party_level", I32), ("difficulty", STR), ("xp_budget", I32), ("xp_spent", I32),
        ("mob_mix", STR), ("winner", STR), ("reason", STR), ("rounds", I32), ("turns", I32),
        ("reactions", I32), ("standing_pc", I32), ("standing_npc", I32),
        ("hp_frac_pc", F32), ("hp_frac_npc", F32), ("load_s", F32), ("fight_s", F32)]),
    "creatures": pa.schema([
        ("encounter_id", STR), ("agent", I32), ("name", STR), ("side", STR),
        ("spawned", BOOL), ("summon", STR), ("class_text", STR), ("level", I32),
        ("subclass", STR), ("species", STR), ("cr", STR), ("archetype", STR), ("role", STR),
        ("start", CELL), ("max_hp", I32), ("ac", I32)]),
    "turns": pa.schema([
        ("encounter_id", STR), ("turn", I32), ("round", I32), ("actor", I32), ("driver", STR)]),
    "segments": pa.schema([
        ("encounter_id", STR), ("segment", I32), ("turn", I32), ("parent", I32), ("kind", STR),
        ("actor", I32), ("action", STR), ("spell", STR), ("slot_level", I32),
        ("targets", pa.list_(I32)), ("path", pa.list_(CELL)), ("mode", STR), ("feet", I32)]),
    "rolls": pa.schema([
        ("encounter_id", STR), ("roll", I32), ("turn", I32), ("segment", I32), ("parent", I32),
        ("kind", STR), ("label", STR), ("ability", STR), ("roller", I32), ("target", I32),
        ("dice_sides", pa.list_(I32)), ("dice_faces", pa.list_(I32)), ("kept", I32),
        ("adv", I32), ("adv_sources", pa.list_(STR)), ("dis_sources", pa.list_(STR)),
        ("total", I32), ("target_number", I32), ("result", STR), ("crit", BOOL), ("nat1", BOOL),
        ("damage_types", pa.list_(STR)), ("damage_amounts", pa.list_(I32)),
        ("damage_mults", pa.list_(F32))]),
    "modifiers": pa.schema([
        ("encounter_id", STR), ("roll", I32), ("name", STR), ("value", I32)]),
    "replacements": pa.schema([
        ("encounter_id", STR), ("roll", I32), ("from", I32), ("to", I32), ("source", STR),
        ("by", I32)]),
    "damage": pa.schema([
        ("encounter_id", STR), ("roll", I32), ("turn", I32), ("segment", I32), ("source", I32),
        ("target", I32), ("type", STR), ("amount", I32), ("mult", F32), ("temp_absorbed", I32),
        ("hp_before", I32), ("hp_after", I32)]),
    "effects": pa.schema([
        ("encounter_id", STR), ("turn", I32), ("segment", I32), ("kind", STR), ("source", I32),
        ("target", I32), ("name", STR), ("amount", I32), ("from", CELL), ("to", CELL)]),
    "decisions": pa.schema([
        ("encounter_id", STR), ("turn", I32), ("actor", I32), ("level", I32),
        ("archetype", STR), ("rung", STR), ("strategy", STR), ("macro_kind", STR),
        ("macro_target", I32), ("macro_cell", CELL), ("macro_spell", I32),
        ("macro_feature", I32), ("macro_text", STR), ("buffs", pa.list_(STR)),
        # 6b.1 (K5): a generated PC's band draw, null when it made none. The options in order
        # (the default first unless it is itself a band option), each one's probability, the
        # option drawn and the default's index; a band option reads "Kind: Spell".
        ("band_options", pa.list_(STR)), ("band_probs", pa.list_(F32)), ("band_pick", I32),
        ("band_default", I32)]),
    "features": pa.schema([
        ("encounter_id", STR), ("turn", I32), ("call", I32), ("actor", I32),
        ("archetype", I32), ("label", I32), ("want_kind", STR),
        ("n_tokens", I32), ("tokens", pa.list_(F32)), ("map", pa.list_(F32)),
        ("n_cand", I32), ("cand", pa.list_(F32)), ("cand_target", pa.list_(I32)),
        ("legal", pa.list_(BOOL))]),
}
TABLES = tuple(SCHEMAS)
ENGINE_TABLES = ("turns", "segments", "rolls", "modifiers", "replacements", "damage", "effects")


# ── Building one encounter's tables ─────────────────────────────────────────

def _cells(col):
    return [None if c is None else {"col": int(c[0]), "row": int(c[1])} for c in col]


def _table(name: str, cols: dict, encounter_id: str) -> pa.Table:
    schema = SCHEMAS[name]
    n = len(next(iter(cols.values()))) if cols else 0
    data = {"encounter_id": [encounter_id] * n}
    for f in schema:
        if f.name == "encounter_id":
            continue
        v = cols[f.name]
        if f.type == CELL:
            v = _cells(v)
        elif pa.types.is_list(f.type) and f.type.value_type == CELL:
            v = [_cells(p) for p in v]
        data[f.name] = v
    return pa.Table.from_pydict(data, schema=schema)


def _list_col(arrays, value_type) -> pa.Array:
    """Numpy arrays (one per row) as one Arrow list column, without a trip through Python lists."""
    import numpy as np
    lens = [int(np.size(a)) for a in arrays]
    offsets = np.concatenate([[0], np.cumsum(lens)]).astype(np.int32)
    flat = (np.concatenate([np.ravel(a) for a in arrays]) if arrays
            else np.zeros(0))
    return pa.ListArray.from_arrays(pa.array(offsets, I32),
                                    pa.array(flat.astype(value_type.to_pandas_dtype()),
                                             value_type))


_FEATURE_LISTS = {"tokens": F32, "map": F32, "cand": F32, "cand_target": I32, "legal": BOOL}


def _features_table(encounter_id: str, rows: list[dict]) -> pa.Table:
    schema = SCHEMAS["features"]
    cols = []
    for f in schema:
        if f.name == "encounter_id":
            cols.append(pa.array([encounter_id] * len(rows), STR))
        elif f.name in _FEATURE_LISTS:
            cols.append(_list_col([r[f.name] for r in rows], _FEATURE_LISTS[f.name]))
        else:
            cols.append(pa.array([r[f.name] for r in rows], f.type))
    return pa.Table.from_arrays(cols, schema=schema)


def _assemble(encounter_id: str, enc: dict, record: dict, creatures: list[dict],
              decisions: list[dict], features: list[dict] | None = None) -> dict[str, pa.Table]:
    """``enc`` names some of the encounters row's columns; the rest are null."""
    row = {f.name: [enc.get(f.name)] for f in SCHEMAS["encounters"] if f.name != "encounter_id"}
    out = {"encounters": _table("encounters", row, encounter_id)}
    rows = {f.name: [r.get(f.name) for r in creatures] for f in SCHEMAS["creatures"]
            if f.name != "encounter_id"}
    out["creatures"] = _table("creatures", rows, encounter_id)
    for t in ENGINE_TABLES:
        out[t] = _table(t, record[t], encounter_id)
    rows = {f.name: [r.get(f.name) for r in decisions] for f in SCHEMAS["decisions"]
            if f.name != "encounter_id"}
    out["decisions"] = _table("decisions", rows, encounter_id)
    out["features"] = _features_table(encounter_id, features or [])
    return out


def encounter_tables(*, encounter_id: str, batch: str, index: int, episode: int, arm: str,
                     model: str | None, scenario, outcome: dict, record: dict,
                     creatures: list[dict], decisions: list[dict],
                     features: list[dict] | None = None) -> dict[str, pa.Table]:
    """One arena encounter as ``{table: pyarrow.Table}`` under the fixed schemas. ``record`` is
    the engine's ``encounter_record()``; ``creatures`` / ``decisions`` / ``features`` are the
    arena's rows (``features`` only from an ``l4-macro`` arm)."""
    m = scenario.meta
    gen = m.get("generated_party") or {}
    st, hp = outcome.get("standing", {}), outcome.get("hp_frac", {})
    enc = {"batch": batch, "index": index, "source": "arena", "resumed": False,
           "episode": episode, "arm": arm,
           "npc_policy": outcome["npc_policy"], "pc_mode": outcome["pc_mode"],
           "pc_policy": outcome.get("pc_policy"), "model": model,
           "scenario_seed": m.get("scenario_seed"), "seed": outcome["seed"],
           "scenario_hash": scenario.hash, "split": scenario.split, "map": scenario.map,
           "terrain": scenario.terrain, "party_source": m.get("party_source"),
           "party_template": gen.get("template"), "party_level": m.get("party_level"),
           "difficulty": m.get("difficulty"), "xp_budget": m.get("xp_budget"),
           "xp_spent": m.get("xp_spent"), "mob_mix": m.get("mob_mix"),
           "winner": outcome["winner"], "reason": outcome["reason"],
           "rounds": outcome["rounds"], "turns": outcome["turns"],
           "reactions": outcome["reactions"], "standing_pc": st.get("pc"),
           "standing_npc": st.get("npc"), "hp_frac_pc": hp.get("pc"),
           "hp_frac_npc": hp.get("npc"), "load_s": outcome.get("load_s"),
           "fight_s": outcome.get("fight_s")}
    return _assemble(encounter_id, enc, record, creatures, decisions, features)


def gui_encounter_tables(*, encounter_id: str, batch: str, outcome: dict, record: dict,
                         creatures: list[dict], decisions: list[dict], map_path: str,
                         dungeon: str | None, run: str | None, resumed: bool,
                         seed: int | None, fight_s: float | None) -> dict[str, pa.Table]:
    """One GUI fight (E14) as ``{table: pyarrow.Table}``: source ``gui``, the DM's dungeon
    and run, ``npc_policy`` gui and ``pc_mode`` Human, as the GUI's trace header says."""
    st, hp = outcome.get("standing", {}), outcome.get("hp_frac", {})
    enc = {"batch": batch, "index": 0, "source": "gui", "dungeon": dungeon, "run": run,
           "resumed": resumed, "arm": "gui", "npc_policy": "gui", "pc_mode": "Human",
           "seed": seed, "map": map_path, "winner": outcome.get("winner"),
           "reason": outcome.get("reason"), "rounds": outcome.get("rounds"),
           "turns": outcome.get("turns"), "standing_pc": st.get("pc"),
           "standing_npc": st.get("npc"), "hp_frac_pc": hp.get("pc"),
           "hp_frac_npc": hp.get("npc"), "fight_s": fight_s}
    return _assemble(encounter_id, enc, record, creatures, decisions)


# ── Rows the host builds (arena and GUI alike) ──────────────────────────────

PC_FACTION, NPC_FACTION = 2, 1
SIDES = {PC_FACTION: "pc", NPC_FACTION: "npc"}
ILLUSION = "Invoke Duplicity"          # a Trickery Cleric's illusion: never a combatant


def decision_row(turn: int, idx: int, d) -> dict | None:
    """An ``rpg.NpcDecision`` as a ``decisions`` row; None when the turn decided nothing."""
    if d is None or d.agent_idx < 0:
        return None
    row = {"turn": turn, "actor": idx, "level": int(d.level), "archetype": d.archetype.name,
           "rung": d.rung.name, "strategy": d.strategy.name, "macro_kind": None,
           "macro_target": None, "macro_cell": None, "macro_spell": None,
           "macro_feature": None, "macro_text": None,
           "band_options": None, "band_probs": None, "band_pick": None, "band_default": None,
           "buffs": [str(b.name) for b in (getattr(d, "buffs", []) or [])]}
    if getattr(d, "has_macro", False):
        m = d.macro
        row.update(macro_kind=m.kind.name, macro_target=int(m.target_agent),
                   macro_cell=(int(m.target_cell.col), int(m.target_cell.row)),
                   macro_spell=int(m.spell_idx), macro_feature=int(getattr(m, "feature", -1)),
                   macro_text=str(d.macro_text))
    return row


def creature_rows(eng, bm, agents: list, meta: dict | None = None) -> list[dict]:
    """The encounter's roster, one row per placed creature (summons included, ``spawned``).
    ``agents``: the saved agent records the fight started from, in board index order."""
    import sim_trace
    meta = meta or {}
    mob_cr = dict(zip(meta.get("mobs", []), meta.get("mob_cr", [])))
    mob_role = dict(zip(meta.get("mobs", []), meta.get("mob_role", [])))
    rows = []
    for i, pt in enumerate(bm.placed_agents):
        a = agents[i] if i < len(agents) else None
        pc = (a is not None and int(a.get("faction", 0)) == PC_FACTION
              and not sim_trace._is_npc(a))
        build = (a or {}).get("pc_build") or {}
        try:
            archetype = eng.npc_classify_archetype(bm, i).name
        except Exception:
            archetype = None
        rows.append({
            "agent": i, "name": pt.name, "side": SIDES.get(pt.faction, str(pt.faction)),
            "spawned": a is None, "summon": pt.summon_spell or None,
            "class_text": sim_trace.class_text(a) if pc else None,
            "level": sim_trace.char_level(a) if pc else None,
            "subclass": build.get("subclass"),
            "species": ((a or {}).get("stats") or {}).get("species") if pc else None,
            "cr": mob_cr.get(pt.name), "archetype": archetype,
            "role": build.get("role") or mob_role.get(pt.name),
            "start": (int(a["col"]), int(a["row"])) if a is not None else None,
            "max_hp": int(pt.stats.hp_max), "ac": int(pt.stats.base_ac)})
    return rows


def side_hp_frac(bm, faction: int) -> float:
    """A side's remaining HP as a share of its maximum, over every creature in play (the
    fallen count at 0)."""
    cur = tot = 0
    for pt in bm.placed_agents:
        if pt.summon_spell == ILLUSION:
            continue
        if pt.faction == faction and not pt.removed_from_play:
            cur += max(0, pt.stats.hp_cur)
            tot += max(1, pt.stats.hp_max)
    return cur / tot if tot else 0.0


# ── Writing a batch ─────────────────────────────────────────────────────────

class BatchWriter:
    """Appends encounters to a batch directory: one ``part-NNN.parquet`` per (worker, table),
    a row group every ``group`` encounters. ``close`` must run (it writes the file footers)."""

    def __init__(self, batch_dir: str, *, group: int = 64):
        self.dir = batch_dir
        self.group = group
        self._pending: dict[int, dict[str, list]] = {}
        self._writers: dict[tuple[int, str], pq.ParquetWriter] = {}
        self.encounters = 0

    def add(self, worker: int, tables: dict[str, pa.Table]) -> None:
        buf = self._pending.setdefault(worker, {t: [] for t in TABLES})
        for t in TABLES:
            buf[t].append(tables[t])
        self.encounters += 1
        if len(buf["encounters"]) >= self.group:
            self._flush(worker)

    def _flush(self, worker: int) -> None:
        buf = self._pending.get(worker)
        if not buf or not buf["encounters"]:
            return
        for t in TABLES:
            w = self._writers.get((worker, t))
            if w is None:
                d = os.path.join(self.dir, t)
                os.makedirs(d, exist_ok=True)
                w = pq.ParquetWriter(os.path.join(d, f"part-{worker:03d}.parquet"),
                                     SCHEMAS[t], compression="zstd")
                self._writers[(worker, t)] = w
            w.write_table(pa.concat_tables(buf[t]))
            buf[t] = []

    def close(self) -> None:
        for worker in list(self._pending):
            self._flush(worker)
        for w in self._writers.values():
            w.close()
        self._writers.clear()


def batch_dir_for(name_or_path: str) -> str:
    """A bare name goes under ``experiments/``; anything with a slash is a path."""
    if os.sep in name_or_path or "/" in name_or_path:
        return os.path.abspath(name_or_path)
    return os.path.join(EXPERIMENTS, name_or_path)


# ── The manifest (E10, E11) ─────────────────────────────────────────────────

def _sha256(path: str) -> str | None:
    try:
        h = hashlib.sha256()
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
        return h.hexdigest()
    except OSError:
        return None


def _git(*args) -> str | None:
    try:
        return subprocess.run(["git", "-C", _REPO, *args], capture_output=True, text=True,
                              timeout=20, check=True).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None


def provenance() -> dict:
    """Git SHA + dirty flag, the extension's hash, every data JSON's hash, the versions."""
    import rpg_battle_map
    try:
        from ml.features import FEATURE_VERSION
    except Exception:          # numpy missing would be an image problem, not a record one
        FEATURE_VERSION = None
    status = _git("status", "--porcelain", "--untracked-files=no")
    return {"record_version": RECORD_VERSION, "feature_version": FEATURE_VERSION,
            "git_sha": _git("rev-parse", "HEAD"),
            "git_dirty": None if status is None else bool(status),
            "so_sha256": _sha256(rpg_battle_map.__file__),
            "data_sha256": {os.path.basename(p): _sha256(p)
                            for p in sorted(glob.glob(os.path.join(_GUI_DIR, "*.json")))}}


def write_manifest(batch_dir: str, *, batch: str, argv: list, config: dict, arms: dict,
                   encounters: int, wall_s: float, extra: dict | None = None) -> dict:
    man = {"batch": batch, "created": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
           **provenance(), "argv": list(argv), "config": config, "arms": arms,
           "encounters": encounters, "wall_s": round(wall_s, 2),
           "tables": list(TABLES)}
    if extra:
        man.update(extra)
    os.makedirs(batch_dir, exist_ok=True)
    tmp = os.path.join(batch_dir, "manifest.json.tmp")
    with open(tmp, "w") as f:
        json.dump(man, f, indent=2)
    os.replace(tmp, os.path.join(batch_dir, "manifest.json"))
    return man


# ── Reading (E9–E11) ────────────────────────────────────────────────────────

def read_manifest(batch_dir: str) -> dict:
    with open(os.path.join(batch_dir, "manifest.json")) as f:
        return json.load(f)


def check_compatible(manifests: list[dict], *, features: bool = False) -> None:
    """E11: refuse batches of different RECORD_VERSIONs (and FEATURE_VERSIONs, for features);
    E10: warn when their code or data differ."""
    if len({m.get("record_version") for m in manifests}) > 1:
        raise ValueError("batches have different RECORD_VERSIONs: "
                         + ", ".join(f"{m['batch']}={m.get('record_version')}" for m in manifests))
    if features and len({m.get("feature_version") for m in manifests}) > 1:
        raise ValueError("batches have different FEATURE_VERSIONs")
    for key in ("git_sha", "so_sha256", "data_sha256"):
        if len({json.dumps(m.get(key), sort_keys=True) for m in manifests}) > 1:
            warnings.warn(f"batches differ in {key}: "
                          + ", ".join(m["batch"] for m in manifests), stacklevel=2)
    if any(m.get("git_dirty") for m in manifests):
        warnings.warn("a batch was recorded from a dirty tree", stacklevel=2)


def open_batches(batch_dirs, *, features: bool = False) -> dict[str, pads.Dataset]:
    """``{table: pyarrow.dataset.Dataset}`` over one or more batches (E9)."""
    dirs = [batch_dirs] if isinstance(batch_dirs, str) else list(batch_dirs)
    check_compatible([read_manifest(d) for d in dirs], features=features)
    out = {}
    for t in TABLES:
        files = sorted(f for d in dirs for f in glob.glob(os.path.join(d, t, "part-*.parquet")))
        out[t] = pads.dataset(files, schema=SCHEMAS[t], format="parquet")
    return out
