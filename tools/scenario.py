#!/usr/bin/env python3
"""Scenario files: a fight the DM console resumes (WIN_PROB_PLAN.md W1, D9, S1–S8).

A scenario is a loose-encounter folder, ``scenarios/<name>/`` (S1)::

    <name>.png  <name>_agents.json  <name>_terrain.json  <name>_combat.json

Open it by hand (S2): ``./run.sh scenarios/<name>/<name>.png``, then **Agents… → Load…** on
``<name>_agents.json``. The snapshot is taken at the start of a turn, before its
``begin_turn_flow`` (S3), so the load starts that turn. PCs come back DM-driven; NPCs stay
automated, at Level 4 when the fight's policy is one the GUI cannot run (S4).

Two sources:

``fork`` (S5): re-run a recorded arena fight with its seed and policies up to turn N
(1-based, Playback's "Turn N") and write that moment::

    python3 tools/scenario.py fork <trace.jsonl> --turn N
    python3 tools/scenario.py fork --batch <batch> --encounter <id> --turn N

The re-run must agree with the record, or the fork is refused (the trace came from another
commit): for a trace, every creature's cell, HP and alive flag in the turn-N snapshot and
the turn's actor and round; for a batch record, the scenario hash and the turn's actor and
round. A GUI trace has human turns and cannot be re-run.

``spec`` (S6): a hand-written scene, built with the arena's loader::

    python3 tools/scenario.py spec scenarios/<name>.json

    {"map": "maps/TestGrid12x12.png", "terrain": null, "seed": 0,
     "round": 1,                       # 1-based, as the initiative tracker shows it
     "turn": "Goblin",                 # whose turn it is (default: the top of initiative)
     "creatures": [
       {"monster": "Goblin Warrior", "name": "Goblin", "side": "npc", "cell": [6, 3],
        "hp": 4, "conditions": ["prone"], "initiative": 18},
       {"pc": "maps/TestDNDMap_agents.json#Laan", "cell": [3, 3],
        "slots_used": {"1": 2}, "initiative": 12},
       {"build": {"subclass": "Barbarian.Berserker", "role": "ST", "level": 5},
        "name": "Brak", "cell": [4, 4], "stats": {"feats": ["Great Weapon Fighting"]}},
       {"record": {...a save-format agent...}, "side": "pc", "cell": [2, 2]}]}

``build`` is a PC from ``party_gen.build_pc`` (role defaults to the subclass's primary;
``species`` optional). ``stats`` overrides fields of the creature's save-format ``stats``
before it loads (``{"blessed": true}``, a whole ``feats`` list), so the GUI loads the same.

``conditions`` is a list of flag names, or ``{name: value}``, on the engine's Conditions.
``slots_used`` is ``{slot level: count}``. Paths are repo-relative or absolute.
"""

from __future__ import annotations

import argparse
import copy
import json
import os
import shutil
import sys

_TOOLS = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.dirname(_TOOLS)
_GUI = os.path.join(_REPO, "gui")
for _p in (_GUI, _TOOLS):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import arena                        # noqa: E402
import rpg_battle_map as rpg        # noqa: E402
import sim_trace                    # noqa: E402

# S1: Claude writes scenarios here for checks (gitignored). Tests point it elsewhere.
SCENARIOS = os.environ.get("RPG_SCENARIOS_DIR") or os.path.join(_REPO, "scenarios")
GUI_LEVEL_CAP = 4                   # S4: the GUI runs Levels 1–4 on its own
SIDE_FACTION = {"pc": arena.PC_FACTION, "npc": arena.NPC_FACTION}


class Refused(Exception):
    """The scenario cannot be written (a divergence, a bad spec). The message says why."""


def _abs(path: str) -> str:
    return path if os.path.isabs(path) else os.path.join(_REPO, path)


def default_out(name: str) -> str:
    return os.path.join(SCENARIOS, name)


# ── Writing the folder (S1, S3, S4) ──────────────────────────────────────────

def write_scenario(ar: "arena.Arena", fight, out_dir: str, *, map_path: str,
                   source: dict) -> str:
    """Write the loader App's board at ``fight``'s turn loop into ``out_dir``. Returns the
    agents file. ``fight`` needs ``order``, ``turn_idx`` and ``round_num``."""
    app, bm = ar.app, ar.app.bm
    out_dir = os.path.abspath(out_dir)
    name = os.path.basename(out_dir.rstrip(os.sep))
    os.makedirs(out_dir, exist_ok=True)
    base = os.path.join(out_dir, name)
    shutil.copyfile(_abs(map_path), base + ".png")
    # S4: PCs (and their summons) DM-driven; automated NPCs at a level the GUI runs.
    for i, pt in enumerate(bm.placed_agents):
        if pt.faction == arena.PC_FACTION:
            bm.set_agent_npc_automated(i, False)
        if bm.get_agent_npc_automation_difficulty(i) > GUI_LEVEL_CAP:
            bm.set_agent_npc_automation_difficulty(i, GUI_LEVEL_CAP)
    agents_path, combat_path = base + "_agents.json", base + "_combat.json"
    app._save_agents(agents_path, raw=True)       # raw: the snapshot's index basis
    app._save_terrain(base + "_terrain.json")
    keys = ("initiative_order", "turn_idx", "round_num", "combat_active", "combat_paused",
            "tracker_mode")
    saved = {k: getattr(app, k) for k in keys}
    try:
        app.initiative_order = list(fight.order)
        app.turn_idx, app.round_num = int(fight.turn_idx), int(fight.round_num)
        app.combat_active, app.combat_paused, app.tracker_mode = True, False, False
        app._save_combat_state(combat_path)
    finally:
        for k, v in saved.items():
            setattr(app, k, v)
    with open(combat_path) as f:
        doc = json.load(f)
    doc["turn_start_pending"] = True              # S3: the load starts this turn
    doc["scenario"] = source
    with open(combat_path, "w") as f:
        json.dump(doc, f)
    for stale in ("_lighting.json", "_effects.json"):   # a re-fork into the same folder
        if os.path.exists(base + stale):
            os.remove(base + stale)
    return agents_path


# ── fork (S5) ────────────────────────────────────────────────────────────────

def _snap_key(snap: dict) -> dict:
    return {int(i): (int(round(s["pos"][0])), int(round(s["pos"][1])), int(s["hp"]),
                     bool(s["was_alive"])) for i, s in snap.items()}


def _diff(want: dict, got: dict, names) -> str:
    out = []
    for i in sorted(set(want) | set(got)):
        if want.get(i) != got.get(i):
            out.append(f"{names(i)}: recorded {want.get(i)}, re-run {got.get(i)}")
    return "; ".join(out[:4]) + (" …" if len(out) > 4 else "")


def _trace_terrain(header: dict, map_rel: str) -> str | None:
    """The header's terrain (written since W1); for an older trace, the one of None and
    the map's own ``_terrain.json`` whose scenario hash matches."""
    if "terrain" in header:
        return header["terrain"]
    sib = os.path.splitext(map_rel)[0] + "_terrain.json"
    for terr in (None, sib if os.path.exists(_abs(sib)) else None):
        sc = arena.Scenario(map=map_rel, terrain=terr, agents=header["agents"]["agents"])
        if sc.hash == header.get("scenario_hash"):
            return terr
    return None


def _run_fork(ar, scenario, *, seed, npc_policy, pc_mode, turn, model, pc_model, round_cap,
              check, out_dir, source) -> str:
    """Re-run up to ``turn``; ``check(fight)`` raises Refused on a divergence."""
    if turn < 1:
        raise Refused("--turn counts from 1")
    wrote = {}

    def on_fork(fight):
        check(fight)
        wrote["path"] = write_scenario(ar, fight, out_dir, map_path=scenario.map,
                                       source=source)
    out = ar.run_episode(scenario, seed, npc_policy, pc_mode, model=model, pc_model=pc_model,
                         round_cap=round_cap, fork_at=turn, on_fork=on_fork)
    if "path" not in wrote:
        raise Refused(f"diverged: the re-run ended after {out['turns']} turns "
                      f"({out['reason']}), before turn {turn}")
    return wrote["path"]


def fork_trace(trace_path: str, turn: int, out_dir: str | None = None, *,
               seed: int | None = None, model: str | None = None,
               pc_model: str | None = None) -> str:
    """Fork an arena trace at ``turn``. ``seed`` overrides the header's (a test of the
    divergence check). Returns the agents file written."""
    tr = sim_trace.load_trace(trace_path)
    h = tr.header
    if not h.get("arena"):
        raise Refused("not an arena trace: a GUI fight has human turns and cannot be re-run")
    turns = [t for t in tr.turns if t.actor >= 0 and t.snapshot is not None]
    if not 1 <= turn <= len(turns):
        raise Refused(f"turn {turn} is not in the trace (1–{len(turns)})")
    rec = turns[turn - 1]
    map_rel = os.path.relpath(_abs(h["map"]), _REPO)
    scenario = arena.Scenario(map=map_rel, terrain=_trace_terrain(h, map_rel),
                              agents=copy.deepcopy(h["agents"]["agents"]),
                              meta=dict(h.get("scenario") or {}))
    if scenario.hash != h.get("scenario_hash"):
        raise Refused("the trace's agents, map and terrain do not give its scenario hash")
    stem = os.path.splitext(os.path.basename(trace_path))[0]
    out_dir = out_dir or default_out(f"fork_{stem}_t{turn}")
    roster = [a["name"] for a in (h["agents"]["agents"] + [s for t in tr.turns for s in t.spawned])]

    def check(fight):
        names = lambda i: roster[i] if i < len(roster) else f"#{i}"   # noqa: E731
        actor = fight.order[fight.turn_idx].agent_idx
        if (actor, fight.round_num) != (rec.actor, rec.round):
            raise Refused(f"diverged: turn {turn} is {names(actor)} in round "
                          f"{fight.round_num + 1} on re-run, {rec.actor_name} in round "
                          f"{rec.round + 1} in the trace (another commit or seed?)")
        want, got = _snap_key(rec.snapshot), _snap_key(fight._snapshot())
        if want != got:
            raise Refused(f"diverged at turn {turn} (another commit or seed?): "
                          + _diff(want, got, names))
    return _run_fork(
        arena.arena(), scenario, seed=int(h["seed"] if seed is None else seed),
        npc_policy=h["npc_policy"], pc_mode=h["pc_mode"], turn=turn,
        model=model or h.get("model"), pc_model=pc_model or h.get("pc_model"),
        round_cap=int(h.get("round_cap") or arena.ROUND_CAP), check=check, out_dir=out_dir,
        source={"kind": "fork", "trace": os.path.abspath(trace_path), "turn": turn,
                "seed": int(h["seed"] if seed is None else seed),
                "npc_policy": h["npc_policy"], "pc_mode": h["pc_mode"]})


def fork_record(batch: str, encounter_id: str, turn: int, out_dir: str | None = None) -> str:
    """Fork a recorded arena encounter: its scenario is generated again from
    ``scenario_seed`` with the batch's map and party pools."""
    import pyarrow.compute as pc
    import encounter_store
    bdir = encounter_store.batch_dir_for(batch)
    man = encounter_store.read_manifest(bdir)
    ds = encounter_store.open_batches(bdir)
    rows = ds["encounters"].to_table(filter=pc.field("encounter_id") == encounter_id).to_pylist()
    if not rows:
        raise Refused(f"no encounter {encounter_id} in {bdir}")
    enc = rows[0]
    if enc.get("source") != "arena" or enc.get("scenario_seed") is None:
        raise Refused(f"{encounter_id} is not an arena encounter; it cannot be re-run")
    tt = ds["turns"].to_table(filter=pc.field("encounter_id") == encounter_id).to_pylist()
    by_turn = {int(r["turn"]): r for r in tt}
    if (turn - 1) not in by_turn:
        raise Refused(f"turn {turn} is not in the record (1–{len(by_turn)})")
    rec = by_turn[turn - 1]
    cfg = man.get("config") or {}
    maps = None
    if cfg.get("map"):
        maps = []
        for m in cfg["map"]:
            terr = os.path.splitext(_abs(m))[0] + "_terrain.json"
            maps.append((os.path.relpath(_abs(m), _REPO),
                         os.path.relpath(terr, _REPO) if os.path.exists(terr) else None))
    ar = arena.arena()
    scenario = ar.generate_scenario(int(enc["scenario_seed"]), maps=maps,
                                    parties=cfg.get("party"))
    if scenario.hash != enc["scenario_hash"]:
        raise Refused("diverged: the scenario generated again from its seed has another hash "
                      "(another commit, or other map / party pools)")

    def check(fight):
        actor = fight.order[fight.turn_idx].agent_idx
        if (actor, fight.round_num) != (int(rec["actor"]), int(rec["round"])):
            raise Refused(f"diverged: turn {turn} is agent {actor} in round {fight.round_num + 1}"
                          f" on re-run, agent {rec['actor']} in round {int(rec['round']) + 1} "
                          f"in the record (another commit?)")
    safe = encounter_id.replace(":", "_").replace("/", "_")
    return _run_fork(
        ar, scenario, seed=int(enc["seed"]), npc_policy=enc["npc_policy"],
        pc_mode=enc["pc_mode"], turn=turn, model=enc.get("model"),
        pc_model=cfg.get("pc_model"), round_cap=int(cfg.get("round_cap") or arena.ROUND_CAP),
        check=check, out_dir=out_dir or default_out(f"fork_{safe}_t{turn}"),
        source={"kind": "fork", "batch": bdir, "encounter_id": encounter_id, "turn": turn})


# ── spec (S6) ────────────────────────────────────────────────────────────────

def _records(path: str) -> list[dict]:
    path = _abs(path)
    if os.path.isdir(path):
        import glob
        files = sorted(glob.glob(os.path.join(path, "*.json")))
    else:
        files = [path]
    out = []
    for f in files:
        with open(f) as fh:
            d = json.load(fh)
        out.extend(d.get("agents", []) if "agents" in d else [d])
    return out


def _creature_record(c: dict, mobs) -> dict:
    if "monster" in c:
        import encounter_generator as eg
        import mob_groups
        name = c["monster"]
        if name not in mobs.bestiary.mobs:
            raise Refused(f"no monster {name!r} in the bestiary")
        role = mobs.mobs[name].role if name in mobs.mobs else "melee"
        a = eg.make_agent(mobs.bestiary.mobs[name], mob_groups._STRATEGY[role],
                          arena.NPC_FACTION, GUI_LEVEL_CAP)
        a["faction"] = arena.NPC_FACTION
    elif "pc" in c:
        src, _, who = str(c["pc"]).partition("#")
        recs = _records(src)
        hit = [r for r in recs if r.get("name") == who] if who else recs[:1]
        if not hit:
            raise Refused(f"no {who!r} in {src}")
        a = copy.deepcopy(hit[0])
        a["faction"] = arena.PC_FACTION
    elif "build" in c:
        import party_gen
        b = c["build"]
        try:
            a = party_gen.build_pc(b["subclass"], b.get("role") or party_gen.roles_of(b["subclass"])[0],
                                   int(b.get("level", 5)), name=c.get("name"),
                                   species=b.get("species"), species_option=b.get("species_option", ""))
        except (KeyError, ValueError) as e:
            raise Refused(f"creature {c.get('name', '?')}: build {b}: {e}") from None
        a["faction"] = arena.PC_FACTION
    elif "record" in c:
        a = copy.deepcopy(c["record"])
    else:
        raise Refused(f"creature {c.get('name', '?')}: give monster, pc, build or record")
    for k, v in (c.get("stats") or {}).items():       # save-format stat overrides (Bless, feats)
        if k not in a.setdefault("stats", {}) and not hasattr(rpg.Stats(), k):
            raise Refused(f"creature {c.get('name', '?')}: no stat {k!r}")
        a["stats"][k] = copy.deepcopy(v)
    for k in ("base_name", "formation_rank", "is_boss"):
        a.pop(k, None)
    if "name" in c:
        a["name"] = c["name"]
    side = c.get("side")
    if side is not None:
        a["faction"] = SIDE_FACTION[side] if side in SIDE_FACTION else int(side)
    if "cell" not in c:
        raise Refused(f"{a.get('name')}: no cell")
    a["col"], a["row"] = int(c["cell"][0]), int(c["cell"][1])
    a["on_deck"] = False
    npc_side = int(a.get("faction", 0)) != arena.PC_FACTION
    a["is_npc_automated"] = bool(c.get("automated", npc_side))
    a["npc_automation_difficulty_level"] = int(c.get("level", GUI_LEVEL_CAP))
    a.pop("controller", None)
    return a


def _apply_state(eng, bm, idx: int, c: dict) -> None:
    name = bm.placed_agents[idx].name
    if "hp" in c:
        st = eng.get_agent_stats(bm, idx)
        st.hp_cur = int(c["hp"])
        eng.set_agent_stats(bm, idx, st)
    if c.get("slots_used"):
        st = eng.get_agent_stats(bm, idx)
        rem = list(st.spell_slots_remaining)
        for lv, n in c["slots_used"].items():
            lv = int(lv)
            if not 1 <= lv <= 9 or st.spell_slots_max[lv - 1] < int(n):
                raise Refused(f"{name}: cannot use {n} level-{lv} slot(s) "
                              f"(has {st.spell_slots_max[lv - 1] if 1 <= lv <= 9 else 0})")
            rem[lv - 1] = st.spell_slots_max[lv - 1] - int(n)
        st.spell_slots_remaining = rem
        eng.set_agent_stats(bm, idx, st)
    conds = c.get("conditions")
    if conds:
        items = conds.items() if isinstance(conds, dict) else ((k, True) for k in conds)
        co = eng.get_agent_conditions(bm, idx)
        for k, v in items:
            if k.startswith("_") or not hasattr(co, k) or callable(getattr(co, k)):
                raise Refused(f"{name}: no condition {k!r}")
            setattr(co, k, type(getattr(co, k))(v))
        eng.set_agent_conditions(bm, idx, co)


def build_spec(spec: dict, out_dir: str, *, spec_path: str | None = None) -> str:
    """Build the spec's scene on the arena's loader and write the folder."""
    ar = arena.arena()
    creatures = spec.get("creatures") or []
    if not creatures:
        raise Refused("the spec has no creatures")
    agents = [_creature_record(c, ar.mobs) for c in creatures]
    names = [a["name"] for a in agents]
    if len(set(names)) != len(names):
        raise Refused(f"creature names must be unique ({names})")
    seed = int(spec.get("seed", 0))
    map_path = spec.get("map") or "gui/TestGrid12x12.png"
    bm, eng = ar.load_board(map_path, spec.get("terrain"), seed)
    try:
        ar.load_agents(agents)
    except RuntimeError as e:
        raise Refused(str(e)) from None
    fight = arena._Fight(ar.app, eng, bm, arena.ROUND_CAP)
    fight.start()
    if not fight.order:
        raise Refused("nobody rolled initiative")
    by_name = {pt.name: i for i, pt in enumerate(bm.placed_agents)}
    totals = {}
    for c, a in zip(creatures, agents):
        idx = by_name[a["name"]]
        _apply_state(eng, bm, idx, c)
        if "initiative" in c:
            totals[idx] = int(c["initiative"])
    for e in fight.order:        # a summon (a Beast Master's companion) keeps its master's count
        own = e.agent_idx
        master = bm.placed_agents[own].summoner_idx
        t = totals.get(own, totals.get(master)) if master >= 0 else totals.get(own)
        if t is not None:
            e.d20, e.total = t - e.modifier, t
    fight.order.sort(key=lambda e: -e.total)       # stable: ties keep the rolled order
    who = spec.get("turn")
    fight.turn_idx = 0
    if who is not None:
        pos = [k for k, e in enumerate(fight.order) if bm.placed_agents[e.agent_idx].name == who]
        if not pos:
            raise Refused(f"turn: no creature {who!r} in initiative")
        fight.turn_idx = pos[0]
    fight.round_num = max(0, int(spec.get("round", 1)) - 1)
    ar.app.logger.flush()
    return write_scenario(ar, fight, out_dir, map_path=map_path,
                          source={"kind": "spec",
                                  "spec": os.path.abspath(spec_path) if spec_path else None})


# ── CLI ──────────────────────────────────────────────────────────────────────

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="scenario.py", description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    f = sub.add_parser("fork", help="a recorded arena fight at turn N")
    f.add_argument("trace", nargs="?", help="an arena trace (.jsonl)")
    f.add_argument("--batch", help="a recorded batch (name under experiments/, or a path)")
    f.add_argument("--encounter", help="the encounter id in --batch")
    f.add_argument("--turn", type=int, required=True, help="1-based, Playback's Turn N")
    f.add_argument("--out", help="output folder (default scenarios/fork_<trace>_t<N>)")
    f.add_argument("--seed", type=int, help=argparse.SUPPRESS)   # tests: the divergence check
    f.add_argument("--model", help="checkpoint for a bc / ppo trace (default: the header's)")
    f.add_argument("--pc-model", help="PC checkpoint for a SelfPlay trace")
    s = sub.add_parser("spec", help="a hand-written scene")
    s.add_argument("spec", help="the spec JSON")
    s.add_argument("--out", help="output folder (default scenarios/<spec name>)")
    a = ap.parse_args(argv)
    # Paths are the caller's; the Arena then works from gui/.
    out = os.path.abspath(a.out) if a.out else None
    try:
        if a.cmd == "fork":
            if a.trace and not a.batch:
                path = fork_trace(os.path.abspath(a.trace), a.turn, out, seed=a.seed,
                                  model=a.model and os.path.abspath(a.model),
                                  pc_model=a.pc_model and os.path.abspath(a.pc_model))
            elif a.batch and a.encounter and not a.trace:
                path = fork_record(a.batch, a.encounter, a.turn, out)
            else:
                ap.error("fork takes a trace, or --batch and --encounter")
        else:
            sp = os.path.abspath(a.spec)
            with open(sp) as fh:
                spec = json.load(fh)
            name = os.path.splitext(os.path.basename(sp))[0]
            path = build_spec(spec, out or os.path.join(os.path.dirname(sp), name),
                              spec_path=sp)
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    print(f"wrote {os.path.dirname(path)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
