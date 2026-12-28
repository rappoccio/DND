#!/usr/bin/env python3
"""Headless arena: whole fights with no human and no window (NPC_LEARNING_PLAN.md Step 3).

    run_episode(scenario, seed, npc_policy, pc_mode) -> outcome dict (+ an optional trace)

A **scenario** is a party (saved PCs) against a themed mob group (``tools/mob_groups.py``:
a boss and minions of one creature type, 6b.2) bought with the SRD 5.2 XP budget, placed
on a map from ``maps/`` in formation, front rank nearest the party. Train and held-out scenarios are split by a
hash of the scenario's content, never by the combat seed, so a held-out fight is one the
policy has never seen under any seed.

How a fight runs. The board is built by a headless ``App`` used **only as a loader**
(``_load_map_png`` / ``_load_terrain`` / ``_load_agents``, the GUI's full-fidelity paths:
spells, class features, armor, NPC spell groups). The fight itself is an engine-only loop
that mirrors the GUI's turn chain (``_proceed_to_new_turn`` → ``_finish_turn_start`` →
``_drive_npc_turn_if_pending`` → ``_advance_turn``) with every creature automated:

  · both sides are driven by ``run_npc_turn``: the NPCs at ``npc_policy``'s level, the PCs at
    Level 4 (``pc_mode`` ``Heuristic``) or, in ``SelfPlay``, at Level 5 through a learned PC
    policy (``pc_model`` / ``pc_policy_factory``, Step 7);
  · a parked reaction window (``AwaitingDecision``) is answered by ``auto_reaction``, the
    side's policy: Level 4 rules take any reaction the engine offers. Episodes never block.

Not modelled (GUI-only, human-driven today): legendary actions, Keeper of Souls, Tides of
Chaos on initiative, Thief's Reflexes' extra first-round turn. Fights end when one side has
no creature standing, or as a draw at the round cap.

CLI (in the container; see ``--help``):
    python3 gui/arena.py run   --episodes 200 --jobs 4 --out arena_runs/l4.jsonl
    python3 gui/arena.py bench --episodes 20 --jobs 1
"""

from __future__ import annotations

import argparse
import copy
import glob
import hashlib
import json
import os
import random
import shutil
import sys
import tempfile
import time
from collections import deque
from dataclasses import asdict, dataclass, field

_GUI_DIR = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.dirname(_GUI_DIR)
for _p in (_GUI_DIR, os.path.join(_REPO, "tools")):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import mob_groups                    # noqa: E402
import party_gen                     # noqa: E402
import rpg_battle_map as rpg          # noqa: E402
import sim_trace                      # noqa: E402
import xp                             # noqa: E402

PC_FACTION, NPC_FACTION = 2, 1        # the GUI's convention (encounter_generator, saves)
SIDES = {PC_FACTION: "pc", NPC_FACTION: "npc"}

NPC_POLICIES = {"level1": 1, "level2": 2, "level3": 3, "level4": 4,
                # Python-driven macro-action policies (Step 5), run at Level 5 through set_npc_policy.
                "l4-macro": 5, "random-macro": 5,
                # Step 6: a trained gui/ml checkpoint (``model=`` / ``--model``), run greedily.
                "bc": 5,
                # Step 7: a PPO checkpoint; the same as "bc" (greedy) unless a trainer installs its
                # own sampling factory. The name is what the outcome records.
                "ppo": 5}
MODEL_POLICIES = ("bc", "ppo")       # NPC policies that run a gui/ml checkpoint
PC_MODES = ("Heuristic", "SelfPlay")
PC_HEURISTIC_LEVEL = 4
PC_POLICY_LEVEL = 5                   # SelfPlay: PCs ask the installed policy (Step 7)
ROUND_CAP = 20                        # a fight still going after this many rounds is a draw
TRACE_SAMPLE = 10                     # D13: arena episodes keep a trace 1 time in 10 (seeded)
HELDOUT_MOD = 5                       # 1 scenario in 5 is held out (by content hash)
PARTY_SIZE = 4
GENERATED = "generated"               # party source: PCs built by party_gen (Step 3b)
GENERATED_SHARE = 0.8                 # B13: its share of draws when other sources are in the pool
MAX_PARKS_PER_TURN = 64               # a reaction loop this long is an engine bug, not a fight

# SRD 5.2 "XP Budget per Character" and the three difficulties live in xp.py (shared with
# tools/mob_groups.py); the names stay here for the arena's callers.
XP_BUDGET = xp.XP_BUDGET
DIFFICULTIES = xp.DIFFICULTIES

# Placement: the mob group's anchor sits this many cells' walk from the party's.
ANCHOR_DIST = (6, 12)


# ── Scenarios ───────────────────────────────────────────────────────────────

@dataclass
class Scenario:
    map: str                          # repo-relative PNG path
    terrain: str | None               # repo-relative terrain JSON, or None
    agents: list                      # agent records, save format, placed (col/row set)
    meta: dict = field(default_factory=dict)

    @property
    def hash(self) -> str:
        """Content hash: map, terrain, and each creature's name, side and cell. The seed
        that generated it is not part of it, so two seeds landing on the same fight agree."""
        key = {"map": self.map, "terrain": self.terrain,
               "agents": [[a["name"], int(a.get("faction", 0)), int(a["col"]), int(a["row"])]
                          for a in self.agents]}
        return hashlib.sha256(json.dumps(key, sort_keys=True).encode()).hexdigest()

    @property
    def split(self) -> str:
        return "heldout" if int(self.hash[:8], 16) % HELDOUT_MOD == 0 else "train"

    def to_dict(self) -> dict:
        return asdict(self) | {"hash": self.hash, "split": self.split}

    @classmethod
    def from_dict(cls, d: dict) -> "Scenario":
        return cls(map=d["map"], terrain=d.get("terrain"), agents=d["agents"],
                   meta=d.get("meta", {}))


def _rel(path: str) -> str:
    return os.path.relpath(os.path.abspath(path), _REPO)


def _abs(path: str) -> str:
    return path if os.path.isabs(path) else os.path.join(_REPO, path)


def _is_npc(t: dict) -> bool:
    """A saved agent's NPC flag (main.App._saved_is_npc)."""
    sd = t.get("stats") or {}
    return bool(sd["is_npc"] if "is_npc" in sd else t.get("is_npc", False))


def load_party_source(path: str) -> list[dict]:
    """The PCs in a party source: an agents file (its non-NPC agents on the PC side), a
    single-PC file, or a campaign ``pcs/`` directory of single-PC files. Sorted by name."""
    path = _abs(path)
    records = []
    files = sorted(glob.glob(os.path.join(path, "*.json"))) if os.path.isdir(path) else [path]
    for f in files:
        with open(f) as fh:
            d = json.load(fh)
        records.extend(d.get("agents", []) if "agents" in d else [d])
    pcs = [r for r in records
           if not _is_npc(r) and int(r.get("faction", PC_FACTION)) == PC_FACTION]
    return sorted(pcs, key=lambda r: r["name"])


def default_party_sources() -> list[str]:
    """Generated parties (Step 3b) and the tracked party, the PCs in
    ``maps/TestDNDMap_agents.json``; ``pick_party_source`` draws them 80 / 20."""
    return [GENERATED, "maps/TestDNDMap_agents.json"]


def pick_party_source(rng: random.Random, parties: list[str]) -> str:
    """``generated`` takes GENERATED_SHARE of the draws when the pool has other sources too
    (B13); a pool without it is drawn uniformly, as before."""
    if GENERATED in parties and len(parties) > 1:
        if rng.random() < GENERATED_SHARE:
            return GENERATED
        return rng.choice([p for p in parties if p != GENERATED])
    return rng.choice(parties)


def default_maps() -> list[tuple[str, str | None]]:
    """Every ``maps/*.png`` big enough for a fight, with its ``_terrain.json`` if any."""
    out = []
    for png in sorted(glob.glob(os.path.join(_REPO, "maps", "*.png"))):
        terr = os.path.splitext(png)[0] + "_terrain.json"
        out.append((_rel(png), _rel(terr) if os.path.exists(terr) else None))
    return out


_char_level = sim_trace.char_level
party_makeup = sim_trace.party_makeup


def _passable(bm, c: int, r: int, size: int) -> bool:
    if c < 0 or r < 0 or c + size > bm.grid_cols or r + size > bm.grid_rows:
        return False
    return not bm.is_blocked(rpg.Cell(c, r), size)


def _largest_region(bm) -> list[tuple[int, int]]:
    """The largest 4-connected set of passable cells, in BFS order from its first cell."""
    seen, best = set(), []
    for r in range(bm.grid_rows):
        for c in range(bm.grid_cols):
            if (c, r) in seen or not _passable(bm, c, r, 1):
                continue
            comp, q = [], deque([(c, r)])
            seen.add((c, r))
            while q:
                cc, rr = q.popleft()
                comp.append((cc, rr))
                for nc, nr in ((cc + 1, rr), (cc - 1, rr), (cc, rr + 1), (cc, rr - 1)):
                    if (nc, nr) not in seen and _passable(bm, nc, nr, 1):
                        seen.add((nc, nr))
                        q.append((nc, nr))
            if len(comp) > len(best):
                best = comp
    return best


def _bfs_dist(bm, start, region: set) -> dict:
    dist, q = {start: 0}, deque([start])
    while q:
        c, r = q.popleft()
        for n in ((c + 1, r), (c - 1, r), (c, r + 1), (c, r - 1)):
            if n in region and n not in dist:
                dist[n] = dist[(c, r)] + 1
                q.append(n)
    return dist


def _place_group(bm, agents: list, anchor, region: set, occupied: set) -> list:
    """Give each agent the nearest free cell (walk order from ``anchor``) whose footprint
    is passable and unoccupied. Returns the agents placed; one that fits nowhere is dropped."""
    order = sorted(_bfs_dist(bm, anchor, region).items(), key=lambda kv: (kv[1], kv[0]))
    placed = []
    for a in agents:
        size = int(a.get("size", 1))
        for (c, r), _ in order:
            foot = {(c + dc, r + dr) for dc in range(size) for dr in range(size)}
            if foot & occupied or not _passable(bm, c, r, size):
                continue
            a["col"], a["row"] = c, r
            occupied |= foot
            placed.append(a)
            break
    return placed


def _place_ranked(bm, agents: list, anchor, region: set, occupied: set,
                  toward: dict) -> list:
    """Place a mob group in formation around ``anchor``. ``toward`` is each cell's walk
    distance from the enemy (the party's anchor). The group takes the cells nearest the
    anchor, twice its footprint (whole rings); inside them the front rank (melee) takes the
    cells nearest the enemy, the back rank (ranged, casters) the farthest, and the middle
    rank (the boss) what is nearest the anchor. A creature that fits nowhere in the cluster
    takes the nearest free cell beyond it, as ``_place_group`` would; one that fits nowhere
    at all is dropped. Returns the agents placed, in their given order."""
    order = sorted(_bfs_dist(bm, anchor, region).items(), key=lambda kv: (kv[1], kv[0]))
    d_anchor = dict(order)
    need = sum(int(a.get("size", 1)) ** 2 for a in agents)
    k = min(len(order), 2 * need)
    cut = order[k - 1][1] if k else -1
    cluster = [c for c, d in order if d <= cut]
    rest = [c for c, d in order if d > cut]
    front, middle, back = mob_groups.FRONT, mob_groups.MIDDLE, mob_groups.BACK
    prefs = {front: sorted(cluster, key=lambda c: (toward.get(c, 0), d_anchor[c], c)),
             back: sorted(cluster, key=lambda c: (-toward.get(c, 0), d_anchor[c], c)),
             middle: cluster}
    # Front claims its cells first, then back, then the middle fills in.
    turn = {front: 0, back: 1, middle: 2}
    placed = {}
    for i in sorted(range(len(agents)),
                    key=lambda i: (turn.get(agents[i].get("formation_rank", front), 0), i)):
        a = agents[i]
        size = int(a.get("size", 1))
        for c, r in prefs.get(a.get("formation_rank", front), cluster) + rest:
            foot = {(c + dc, r + dr) for dc in range(size) for dr in range(size)}
            if foot & occupied or not _passable(bm, c, r, size):
                continue
            a["col"], a["row"] = c, r
            occupied |= foot
            placed[i] = a
            break
    return [placed[i] for i in sorted(placed)]


# ── The loader: a headless App, used only to build boards ───────────────────

class Arena:
    """One per process. Holds the headless App whose loaders build each episode's board."""

    def __init__(self):
        os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
        os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
        os.environ["RPG_AUTOSAVE"] = "0"
        from main import App
        # The App points its session sidecar next to its map, so it is built on a private
        # copy of a tiny map. Scenario maps are only ever read.
        self._tmp = tempfile.mkdtemp(prefix="arena_")
        base = os.path.join(self._tmp, "arena_base.png")
        shutil.copy(os.path.join(_GUI_DIR, "TestGrid12x12.png"), base)
        # The engine and the App load their data JSONs relative to the working directory,
        # as the test runner arranges: an Arena process works from gui/ for good.
        os.chdir(_GUI_DIR)
        self.app = App(base, seed=0)
        self.app.autosave_enabled = False
        rpg.set_battlemap_verbose(False)          # no per-board / per-turn console chatter
        self._mobs: mob_groups.MobIndex | None = None
        self._parties: dict[str, list] = {}
        self.last_record: dict | None = None

    def close(self):
        shutil.rmtree(self._tmp, ignore_errors=True)

    @property
    def mobs(self) -> mob_groups.MobIndex:
        if self._mobs is None:
            self._mobs = mob_groups.MobIndex()
        return self._mobs

    def _party(self, source: str) -> list:
        if source not in self._parties:
            self._parties[source] = load_party_source(source)
        return self._parties[source]

    def load_board(self, map_path: str, terrain: str | None, seed: int):
        """Fresh ``bm`` and a bare ``CombatEngine(seed)`` (no RecordingCombat: nothing is
        written to the checked replay log) with its own logger, on the loader App."""
        app = self.app
        app._load_map_png(_abs(map_path), detect=not terrain)
        if terrain:
            app._load_terrain(_abs(terrain))
        app.combat = rpg.CombatEngine(int(seed) % (2 ** 32))
        app.logger = rpg.MessageLogger()
        app.combat.set_logger(app.logger)
        return app.bm, app.combat

    def load_agents(self, agents: list) -> None:
        tmp = os.path.join(self._tmp, "episode_agents.json")
        with open(tmp, "w") as f:
            json.dump({"agents": agents}, f)
        self.app._load_agents(tmp)
        if len(self.app.bm.placed_agents) != len(agents):
            raise RuntimeError(f"board placed {len(self.app.bm.placed_agents)} of "
                               f"{len(agents)} agents (a blocked start cell?)")

    # ── scenario generator ──
    def generate_scenario(self, scenario_seed: int, *, maps=None, parties=None,
                          party_size: int = PARTY_SIZE) -> Scenario:
        """One scenario, a pure function of ``scenario_seed`` and the pools."""
        rng = random.Random(scenario_seed)
        maps = list(maps or default_maps())
        parties = list(parties or default_party_sources())
        map_path, terrain = rng.choice(maps)
        source = pick_party_source(rng, parties)
        generated = None
        if source == GENERATED:
            party, generated = party_gen.generate_party(rng.randrange(2 ** 31))
        else:
            pool = self._party(source)
            if not pool:
                raise ValueError(f"no PCs in party source {source}")
            party = [copy.deepcopy(p) for p in
                     (rng.sample(pool, party_size) if len(pool) > party_size else pool)]
        level = round(sum(_char_level(p) for p in party) / len(party))
        difficulty = rng.choice(DIFFICULTIES)
        budget = XP_BUDGET[level][DIFFICULTIES.index(difficulty)] * len(party)
        group = mob_groups.build_group(self.mobs, budget, rng)
        if group is None:
            raise ValueError(f"no mob group fits a {budget} XP budget")
        mobs = mob_groups.group_agents(group, self.mobs, faction=NPC_FACTION)
        for a in mobs:
            a["on_deck"] = False

        bm, _ = self.load_board(map_path, terrain, 0)
        region_list = _largest_region(bm)
        if not region_list:
            raise ValueError(f"{map_path}: no passable cells")
        region = set(region_list)
        pc_anchor = rng.choice(region_list)
        dist = _bfs_dist(bm, pc_anchor, region)
        lo, hi = ANCHOR_DIST
        ring = sorted(c for c, d in dist.items() if lo <= d <= hi)
        mob_anchor = rng.choice(ring) if ring else max(dist, key=lambda c: (dist[c], c))

        occupied: set = set()
        for p in party:
            p["faction"] = PC_FACTION
            p["on_deck"] = False
        party = _place_group(bm, party, pc_anchor, region, occupied)
        mob_agents = _place_ranked(bm, mobs, mob_anchor, region, occupied, dist)
        _unique_names(party + mob_agents)
        index = self.mobs
        spent = sum(index.mobs[a["base_name"]].xp for a in mob_agents)
        mob_cr = [str(index.bestiary.mobs[a["base_name"]]["meta"]["cr"]) for a in mob_agents]
        mob_role = [index.mobs[a["base_name"]].role for a in mob_agents]
        for a in mob_agents:
            a.pop("base_name", None)
        for a in party:
            a.pop("base_name", None)
        meta = {"scenario_seed": int(scenario_seed), "party_source": source,
                "party": party_makeup(party),
                "party_level": level, "difficulty": difficulty, "xp_budget": budget,
                # 6b.2: mob_mix stays, empty, so older batches and readers still parse;
                # "group" is how mob_groups drew the mobs (budget/spent are before placement).
                "xp_spent": spent, "mob_mix": "", "mobs": [a["name"] for a in mob_agents],
                # 5d.2: the creatures table's CR and role (meta is not in the scenario hash)
                "mob_cr": mob_cr, "mob_role": mob_role, "group": group.meta()}
        if generated:
            meta["generated_party"] = generated
        return Scenario(map=map_path, terrain=terrain, agents=party + mob_agents, meta=meta)

    # ── one fight ──
    def run_episode(self, scenario: Scenario, seed: int, npc_policy: str = "level4",
                    pc_mode: str = "Heuristic", *, trace_path: str | None = None,
                    round_cap: int = ROUND_CAP, model: str | None = None,
                    policy_factory=None, pc_model: str | None = None,
                    pc_policy_factory=None, record: bool = False,
                    encounter_id: str | None = None, fork_at: int | None = None,
                    on_fork=None) -> dict:
        """``model``: the checkpoint a ``bc`` / ``ppo`` policy runs. ``policy_factory``: a
        factory (engine, battle map, seed) -> rank installed in place of ``npc_policy``'s own;
        the name still sets the NPCs' level and is what the outcome records.

        ``SelfPlay`` needs a PC policy: ``pc_model`` (a checkpoint, run greedily) or
        ``pc_policy_factory``. The PCs then run at Level 5 and the engine's one policy slot
        holds a dispatcher that hands each decision to its own side's rank.

        ``record``: the engine records the fight (Step 5d); ``self.last_record`` then holds
        ``{"record", "creatures", "decisions"}`` for ``encounter_store.encounter_tables``.
        Recording draws nothing from the RNG, so the fight is the same either way (E13).
        ``encounter_id``: the recorded encounter's id, written into the trace header (E17).

        ``fork_at`` / ``on_fork`` (WIN_PROB_PLAN W1, S3/S5): stop at the start of turn
        ``fork_at`` (1-based, Playback's "Turn N"), before its ``begin_turn_flow``, and call
        ``on_fork(fight)`` with the live ``_Fight``; the outcome's reason is then ``fork``.
        A fight that ends first never calls it."""
        if npc_policy not in NPC_POLICIES:
            raise ValueError(f"unknown npc_policy {npc_policy!r} ({sorted(NPC_POLICIES)})")
        if pc_mode not in PC_MODES:
            raise ValueError(f"unknown pc_mode {pc_mode!r} ({PC_MODES})")
        if npc_policy in MODEL_POLICIES and policy_factory is None:
            if not model:
                raise ValueError(f"npc_policy {npc_policy!r} needs a model checkpoint")
            from ml import policy as ml_policy      # torch is loaded only when a model runs
            policy_factory = ml_policy.factory(model)
        if pc_mode == "SelfPlay" and pc_policy_factory is None:
            if not pc_model:
                raise ValueError("pc_mode 'SelfPlay' needs a PC policy (pc_model or pc_policy_factory)")
            from ml import policy as ml_policy
            pc_policy_factory = ml_policy.factory(pc_model)
        if pc_mode == "Heuristic" and (pc_model or pc_policy_factory is not None):
            raise ValueError("a PC policy needs pc_mode 'SelfPlay'")
        t0 = time.perf_counter()
        bm, eng = self.load_board(scenario.map, scenario.terrain, seed)
        npc_rank = None
        features = None
        fight = None
        if policy_factory is not None:
            npc_rank = policy_factory(eng, bm, seed)
        elif record and npc_policy == "l4-macro":
            # E6 / E18: a recorded l4-macro arm also keeps each decision's features and label.
            features = []
            npc_rank = l4_label_policy(eng, bm, features,
                                       turn_of=lambda: fight.turns - 1 if fight else -1)
        elif npc_policy in MACRO_POLICIES:
            npc_rank = MACRO_POLICIES[npc_policy](eng, bm, seed)
        pc_rank = pc_policy_factory(eng, bm, seed) if pc_policy_factory is not None else None
        agents = copy.deepcopy(scenario.agents)
        # Heuristic PCs with a Turn script (generated parties, Step 5c C8) play it through the
        # policy seam at Level 5, Level 4 where it has nothing. PCs without one stay plain Level 4.
        # 6b.1 (K3/K4): a generated PC's current band (``band_spells``) gets the band draw too.
        scripts, bands = {}, {}
        if pc_rank is None:
            pcs = [(i, a) for i, a in enumerate(agents) if int(a.get("faction", 0)) == PC_FACTION]
            scripts = {i: list(a.get("pc_script") or []) for i, a in pcs
                       if a.get("pc_script") or a.get("band_spells")}
            bands = {i: list(a["band_spells"]) for i, a in pcs if a.get("band_spells")}
        band_draws: dict = {}
        pc_policy_name = ("level4" if pc_rank is None else
                          os.path.basename(pc_model) if pc_model else "policy")
        if scripts:
            pc_rank = script_policy(eng, bm, scripts, round_of=lambda: fight.round_num if fight else 0,
                                    bands=bands, draws=band_draws,
                                    turn_of=lambda: fight.turns - 1 if fight else -1)
            pc_policy_name = "level4+script"
        if pc_rank is not None:
            eng.set_npc_policy(_side_dispatch(bm, npc_rank, pc_rank))
        elif npc_rank is not None:
            eng.set_npc_policy(npc_rank)
        npc_level = NPC_POLICIES[npc_policy]
        for i, a in enumerate(agents):
            pc_side = int(a.get("faction", 0)) == PC_FACTION
            a["is_npc_automated"] = True
            a["on_deck"] = False
            if not pc_side:
                level = npc_level
            elif pc_policy_factory is not None or i in scripts:
                level = PC_POLICY_LEVEL
            else:
                level = PC_HEURISTIC_LEVEL
            a["npc_automation_difficulty_level"] = level
        self.load_agents(agents)
        t_loaded = time.perf_counter()
        fight = _Fight(self.app, eng, bm, round_cap)
        fight.band_draws = band_draws
        fight.fork_at, fight.on_fork = fork_at, on_fork
        self.last_record = None
        if record:
            eng.record_start(bm)
            fight.recording = True
        trace = None
        if trace_path:
            trace = sim_trace.TraceWriter(
                # Absolute, as the GUI records it: Playback opens the PNG from its own cwd.
                trace_path, map_path=_abs(scenario.map), agents={"agents": agents}, seed=seed,
                npc_policy=npc_policy, pc_mode=pc_mode, initiative=(),
                extra={"arena": True, "scenario_hash": scenario.hash,
                       # W1 (S5): what a fork needs to re-run the fight from the header.
                       "terrain": scenario.terrain, "round_cap": int(round_cap),
                       "model": model, "pc_model": pc_model,
                       "party": party_makeup(agents),
                       "scenario": {k: v for k, v in scenario.meta.items() if k != "party"},
                       "manual_grid": self.app._manual_grid,
                       "encounter_id": encounter_id})
            fight.trace = trace
        try:
            outcome = fight.run()
        finally:
            # The policy closures hold eng and fight, and the engine holds the policy: a cycle
            # through C++ that Python's GC can't see, so without this every episode's engine leaks.
            eng.clear_npc_policy()
        if record:
            eng.record_stop(bm)
            self.last_record = {"record": eng.encounter_record(),
                                "completeness": eng.record_completeness(),
                                "creatures": _creature_rows(eng, bm, agents, scenario.meta),
                                "decisions": fight.decisions, "features": features}
        outcome.update({"scenario_hash": scenario.hash, "split": scenario.split,
                        "seed": int(seed), "npc_policy": npc_policy, "pc_mode": pc_mode,
                        "pc_policy": pc_policy_name,
                        "load_s": round(t_loaded - t0, 4),
                        "fight_s": round(time.perf_counter() - t_loaded, 4)})
        if trace is not None:
            trace.close(outcome)
            outcome["trace"] = trace_path
        return outcome


# ── Python-driven NPC policies (NPC_LEARNING_PLAN.md Step 5) ─────────────────
# Each factory takes (engine, battle map, seed) and returns the rank callable set_npc_policy
# installs: rank(agent_idx, archetype, actions) -> candidate indices, best first.

def same_macro(a, b) -> bool:
    """Two NpcMacroActions name the same choice (``legal`` aside), at the same slot (C19)."""
    return (a.kind == b.kind and a.target_agent == b.target_agent and a.spell_idx == b.spell_idx
            and a.target_cell.col == b.target_cell.col and a.target_cell.row == b.target_cell.row
            and a.slot_level == b.slot_level)


def l4_macro_policy(eng, bm, seed: int):
    """Level 4's own choice (``npc_heuristic_macro_action``) run through the macro-action path.
    Its win rate should track ``level4``'s: a check of the macro executors, and the shape of
    Step 6's behaviour-cloning labels."""
    def rank(idx, archetype, actions):
        want = eng.npc_heuristic_macro_action(bm, idx)
        return [i for i, a in enumerate(actions) if same_macro(a, want)][:1]
    return rank


def random_macro_policy(eng, bm, seed: int):
    """A uniformly random legal macro-action, seeded by the episode."""
    rng = random.Random(seed)

    def rank(idx, archetype, actions):
        legal = [i for i, a in enumerate(actions) if a.legal]
        rng.shuffle(legal)
        return legal
    return rank


def l4_label_policy(eng, bm, rows: list, turn_of=lambda: -1):
    """``l4_macro_policy``, keeping each decision as a ``features`` row (Step 5d.5, E6 / E18):
    ``ml.features.featurize``'s arrays plus Level 4's label, the index of its choice among the
    candidates. A choice no legal candidate matches (e.g. Simple with no enemy it can target)
    is labelled Defer (-1), and the turn goes to the Step 4 chain as under ``l4-macro``. A
    decision with no legal candidate is not kept. The engine is asked exactly what
    ``l4_macro_policy`` asks it (featurizing only reads), so the fight is the same."""
    from ml import features as F               # numpy only; torch stays unloaded

    def rank(idx, archetype, actions):
        want = eng.npc_heuristic_macro_action(bm, idx)
        pick = [i for i, a in enumerate(actions) if same_macro(a, want)][:1]
        if any(a.legal for a in actions):
            label = next((i for i in pick if actions[i].legal), -1)
            s = F.featurize(eng, bm, idx, archetype, actions)
            turn = int(turn_of())
            call = sum(1 for r in reversed(rows) if r["turn"] == turn) if rows else 0
            rows.append({"turn": turn, "call": call, "actor": int(idx),
                         "archetype": int(s["arch"]), "label": label,
                         "want_kind": F.KIND_NAMES[int(want.kind)],
                         "n_tokens": len(s["tokens"]), "tokens": s["tokens"], "map": s["map"],
                         "n_cand": len(s["cand"]), "cand": s["cand"],
                         "cand_target": s["cand_target"], "legal": s["legal"]})
        return pick
    return rank


MACRO_POLICIES = {"l4-macro": l4_macro_policy, "random-macro": random_macro_policy}


def script_policy(eng, bm, scripts: dict, round_of=lambda: 0, *, bands: dict | None = None,
                  draws: dict | None = None, turn_of=lambda: -1):
    """Each generated PC plays its subclass's Turn script (Step 5c, C2 / C8). ``scripts``: agent
    index -> the ``pc_script`` steps, in order (``pc_templates.json`` ``scripts`` documents them).
    Each turn the first step that has a legal matching candidate whose conditions hold is taken;
    if none does, Level 4's own choice through the macro path, like ``l4-macro``. ``round_of``
    gives the fight's 0-based round, for ``turn1``. A concentration spell is never picked while
    the caster concentrates, unless the step's ``drop_concentration`` names the spell it holds.

    BT4: a step's ``chance`` and ``pick: random`` draw from the engine's seeded RNG, each recorded
    as a "choice" roll for the encounter record (5d). A turn's chance draws are made once per
    (round, step) and kept, so a second decision in the same turn sees the same outcome.

    6b.1 (K3/K4): ``bands`` maps a PC's index to its current band (``band_spells``). That choice
    (the script's, else Level 4's) then goes through ``band_draw`` against the band spells it
    could cast, and ``draws[turn]`` keeps the draw's options and probabilities (K5)."""
    kinds = {name: getattr(rpg.NpcMacroKind, name) for name in
             ("Attack", "Kite", "AoE", "Control", "Heal", "Support", "Hide", "Dash", "Disengage",
              "Dodge", "Flee", "Buff", "Blast")}
    heal = rpg.NpcMacroKind.Heal
    direct = (rpg.SpellGeometry.Single, rpg.SpellGeometry.Multiple)
    drawn: dict = {}

    def cheb(a, b):
        return max(abs(a.col - b.col), abs(a.row - b.row))

    def rank(idx, archetype, actions):
        script = scripts.get(idx)
        if script:
            r = round_of()
            for key in [k for k in drawn if k[0] == idx and k[1] != r]:
                del drawn[key]

            def draw(k, sides, label):
                key = (idx, r, k, label, sides)
                if key not in drawn:
                    drawn[key] = _script_draw(eng, idx, sides, label)
                return drawn[key]
            pick = _script_pick(eng, bm, idx, script, actions, kinds, heal, direct, cheb, r, draw)
            if pick >= 0:
                return _banded(idx, actions, pick)
        want = eng.npc_heuristic_macro_action(bm, idx)
        return _banded(idx, actions, next((i for i, a in enumerate(actions)
                                           if same_macro(a, want)), -1))

    def _banded(idx, actions, pick):
        band = (bands or {}).get(idx)
        if band:
            pick, info = band_draw(eng, bm, idx, actions, pick, band, direct)
            if info is not None and draws is not None:
                draws[int(turn_of())] = {"actor": int(idx), **info}
        return [pick] if pick >= 0 else []
    return rank


# ── 6b.1: the band draw (K3/K4/K5) ──────────────────────────────────────────

BAND_DRAW_DEFAULTS = {"bonus": 1.1, "temperature": 1.0, "heal_below": 0.5}
DRAW_SIDES = 10000                    # the draw's resolution: one engine roll of 1..DRAW_SIDES
_BAND_CFG: dict | None = None


def band_draw_config() -> dict:
    """``pc_band_draw`` in ``npc_automation_config.json`` over the defaults (read once)."""
    global _BAND_CFG
    if _BAND_CFG is None:
        cfg = dict(BAND_DRAW_DEFAULTS)
        try:
            with open(os.path.join(_GUI_DIR, "npc_automation_config.json")) as f:
                cfg.update(json.load(f).get("pc_band_draw") or {})
        except (OSError, ValueError):
            pass
        _BAND_CFG = cfg
    return _BAND_CFG


def band_score(key, is_band: bool, cfg: dict) -> float:
    """An option's draw score: 0 for the default (unless it is itself a band option), else the
    spell's ``spell_bonus`` (6b.5, measured; N7), else ``bonus``. ``key`` is (kind, spell)."""
    if not is_band:
        return 0.0
    return float((cfg.get("spell_bonus") or {}).get(key[1], cfg["bonus"]))


def band_draw(eng, bm, idx: int, actions, default: int, band: list, direct, cfg=None):
    """(candidate index or -1, draw info or None): K3's seeded softmax for a generated PC.

    The options are the PC's default choice (``default``: the script's or Level 4's; -1 is a
    Defer) and each band spell it can cast now, grouped by (macro kind, spell). A band option
    scores its spell's measured ``spell_bonus`` (6b.5), else ``bonus``, and anything else 0,
    so a band spell is weighed against the default both as the kind of turn and as the spell
    within it. The draw is a softmax at ``temperature``, from
    one engine roll recorded as a "choice". A band option's candidate is then picked by rule:
    the most enemies caught for an area spell, the most hurt ally for a heal, the strongest ally
    for a buff, the toughest enemy otherwise, at the spell's own level where it can. A band heal
    is an option only for an ally under ``heal_below`` of its HP, and a concentration spell never
    while the PC concentrates. No draw is made (None) when the default is the only option."""
    import math
    cfg = cfg or band_draw_config()
    agents = bm.placed_agents
    me = agents[idx]
    spells = me.spells
    concentrating = bool(me.conditions.concentrating)
    band = set(band)

    def spell_of(a):
        si = int(a.spell_idx)
        return spells[si] if 0 <= si < len(spells) else None

    def key_of(a):
        sp = spell_of(a)
        return (a.kind.name, sp.name if sp is not None else None)

    options: dict = {}
    for i, a in enumerate(actions):
        sp = spell_of(a)
        if not a.legal or sp is None or sp.name not in band:
            continue
        if concentrating and sp.requires_concentration:
            continue
        if a.kind == rpg.NpcMacroKind.Heal:
            t = int(a.target_agent)
            tgt = agents[t] if 0 <= t < len(agents) else None
            if tgt is None or tgt.stats.hp_cur >= float(cfg["heal_below"]) * max(1, tgt.stats.hp_max):
                continue
        options.setdefault(key_of(a), []).append(i)
    dkey = key_of(actions[default]) if default >= 0 else ("Defer", None)
    if not options or list(options) == [dkey]:
        return default, None
    keys = list(options)
    if dkey not in options:
        keys.insert(0, dkey)
    temp = max(1e-6, float(cfg["temperature"]))
    scores = [band_score(k, k in options, cfg) / temp for k in keys]
    top = max(scores)
    w = [math.exp(x - top) for x in scores]
    probs = [x / sum(w) for x in w]
    u = _script_draw(eng, idx, DRAW_SIDES, "Band draw") / DRAW_SIDES
    acc, pick = 0.0, len(keys) - 1
    for k, p in enumerate(probs):
        acc += p
        if u <= acc:
            pick = k
            break
    chosen = keys[pick]
    cand = default if chosen == dkey else _band_candidate(eng, bm, idx, actions,
                                                          options[chosen], direct)
    labels = [f"{k[0]}: {k[1]}" if k[1] else k[0] for k in keys]
    return cand, {"band_options": labels, "band_probs": [round(p, 6) for p in probs],
                  "band_pick": pick, "band_default": keys.index(dkey)}


def _band_candidate(eng, bm, idx: int, actions, cands: list, direct) -> int:
    """The candidate a chosen band option plays (see ``band_draw``)."""
    agents = bm.placed_agents
    me = agents[idx]
    own = [i for i in cands if int(actions[i].slot_level) == 0]
    cands = own or sorted(cands, key=lambda i: (int(actions[i].slot_level), i))
    a0 = actions[cands[0]]
    sp = me.spells[int(a0.spell_idx)]

    def tgt(i):
        t = int(actions[i].target_agent)
        return agents[t] if 0 <= t < len(agents) else None
    if sp.geometry not in direct:
        return max(cands, key=lambda i: (eng.npc_area_net_enemies(bm, sp, idx,
                                                                 actions[i].target_cell), -i))
    if a0.kind == rpg.NpcMacroKind.Heal:
        return min(cands, key=lambda i: (tgt(i).stats.hp_cur / max(1, tgt(i).stats.hp_max)
                                         if tgt(i) else 1.0, i))
    if a0.kind in (rpg.NpcMacroKind.Support, rpg.NpcMacroKind.Buff):
        allies = [i for i in cands if tgt(i) is not None and int(actions[i].target_agent) != idx]
        pool = allies or cands
        return max(pool, key=lambda i: (tgt(i).stats.num_attacks if tgt(i) else 0,
                                        tgt(i).stats.hp_max if tgt(i) else 0, -i))
    if sp.attack_type == rpg.SpellAttack.Save:
        # W8c: a single-target save spell goes where it denies the most, P(fail) x the target's
        # damage per round (Legendary Resistance left = a certain save); ties to the lowest HP.
        def val(i):
            t = int(actions[i].target_agent)
            if not tgt(i):
                return (-1.0, 0, -i)
            v = eng.npc_control_target_value(bm, idx, t, sp)
            return (round(v, 9), -tgt(i).stats.hp_cur, -i)
        return max(cands, key=val)
    return max(cands, key=lambda i: (tgt(i).stats.hp_cur if tgt(i) else 0, -i))


def _script_draw(eng, idx, sides, label) -> int:
    """A 1..sides draw from the engine's RNG, recorded as a random choice (Step 5d)."""
    rid = eng.record_open_roll("choice", idx, -1, label)
    try:
        return int(eng.roll(sides, 0))
    finally:
        eng.record_close_roll(rid)


def _script_pick(eng, bm, idx, script, actions, kinds, heal, direct, cheb, round_num,
                 draw=None) -> int:
    """The candidate index the first matching script step takes, or -1. ``draw(k, sides, label)``:
    step k's 1..sides draw this turn (kept for the turn); unset, draws straight from the engine."""
    if draw is None:
        draw = lambda k, sides, label: _script_draw(eng, idx, sides, label)  # noqa: E731
    agents = bm.placed_agents
    me = agents[idx]
    spells = me.spells
    concentrating = bool(me.conditions.concentrating)
    holding = me.conditions.concentrating_on if concentrating else ""
    level = int(me.stats.total_level())
    n = len(agents)
    in_play = [j for j in range(n)
               if not agents[j].removed_from_play and not agents[j].conditions.dead]
    foes = [j for j in in_play if agents[j].faction != me.faction]
    adjacent = any(cheb(agents[j].origin, me.origin) <= max(1, agents[j].size) for j in foes
                   if not agents[j].conditions.unconscious)
    hurt = sum(1 for j in in_play if agents[j].faction == me.faction
               and agents[j].stats.hp_cur < agents[j].stats.hp_max)
    want = None
    for k, step in enumerate(script):
        if step.get("turn1") and round_num != 0:
            continue
        if not int(step.get("min_level", 0)) <= level <= int(step.get("max_level", 99)):
            continue
        if "concentrating" in step and bool(step["concentrating"]) != concentrating:
            continue
        if step.get("adjacent_enemy") and not adjacent:
            continue
        if hurt < int(step.get("min_hurt_allies", 0)):
            continue
        names = step.get("spells") or ([step["spell"]] if "spell" in step else None)
        kind = kinds.get(step.get("kind", ""))
        may_drop = holding in step.get("drop_concentration", ())
        cands = []
        for i, a in enumerate(actions):
            if not a.legal or (kind is not None and a.kind != kind):
                continue
            si = int(a.spell_idx)
            sp = spells[si] if 0 <= si < len(spells) else None
            if names is not None and (sp is None or sp.name not in names):
                continue
            if sp is not None and concentrating and sp.requires_concentration and not may_drop:
                continue
            t = int(a.target_agent)
            tgt = agents[t] if 0 <= t < n else None
            if "target_hp_below" in step or step.get("target_down") or "target_hp_below_abs" in step:
                if tgt is None:
                    continue
                frac = tgt.stats.hp_cur / max(1, tgt.stats.hp_max)
                if step.get("target_down") and tgt.stats.hp_cur > 0:
                    continue
                if "target_hp_below" in step and frac >= float(step["target_hp_below"]):
                    continue
                if ("target_hp_below_abs" in step
                        and not 0 < tgt.stats.hp_cur < int(step["target_hp_below_abs"])):
                    continue
            caught = 1
            if sp is not None and sp.geometry not in direct:
                caught = eng.npc_area_net_enemies(bm, sp, idx, a.target_cell)
            if caught < int(step.get("min_enemies", 1)):
                continue
            cands.append((i, a, sp, tgt, caught))
        if not cands:
            continue
        if "chance" in step and draw(k, 100, "Script chance") > round(100 * float(step["chance"])):
            continue
        if step.get("pick") == "random":
            # D12: uniform among the spells castable right now, then that spell's candidates.
            pool = sorted({c[2].name for c in cands if c[2] is not None})
            if pool:
                chosen = pool[draw(k, len(pool), "Script spell pick") - 1]
                cands = [c for c in cands if c[2] is not None and c[2].name == chosen]
        if step.get("upcast") == "max":
            up = [c for c in cands if int(c[1].slot_level) > 0]
            cands = up or cands
        else:
            low = [c for c in cands if int(c[1].slot_level) == 0]
            cands = low or cands
        how = step.get("target")
        if how == "self":
            mine = [c for c in cands if int(c[1].target_agent) == idx]
            if not mine:
                continue
            return mine[0][0]
        if how == "strongest_ally":
            ally = [c for c in cands if c[3] is not None and int(c[1].target_agent) != idx]
            pool = ally or cands
            return max(pool, key=lambda c: (c[3].stats.num_attacks if c[3] else 0,
                                            c[3].stats.hp_max if c[3] else 0, -c[0]))[0]
        if how == "toughest":
            return max(cands, key=lambda c: (c[3].stats.hp_cur if c[3] else 0, -c[0]))[0]
        if how is None and any(c[2] is not None and c[2].geometry not in direct for c in cands):
            return max(cands, key=lambda c: (c[4], -c[0]))[0]
        if how is None and cands[0][1].kind == heal:
            return min(cands, key=lambda c: (c[3].stats.hp_cur / max(1, c[3].stats.hp_max)
                                             if c[3] else 1.0, c[0]))[0]
        if how is None:
            if want is None:
                want = eng.npc_heuristic_macro_action(bm, idx)
            for c in cands:
                if same_macro(c[1], want):
                    return c[0]
        return min(cands, key=lambda c: (cheb(c[3].origin, me.origin) if c[3] else 0, c[0]))[0]
    return -1


def _side_dispatch(bm, npc_rank, pc_rank):
    """One rank for the engine's single policy slot: each decision goes to the acting
    creature's side (a summon is on its summoner's). A side with no rank of its own runs at
    Level 4 and is never asked, but answers ``[]`` (the fallback chain) if it is."""
    def rank(idx, archetype, actions):
        r = pc_rank if bm.placed_agents[idx].faction == PC_FACTION else npc_rank
        return r(idx, archetype, actions) if r is not None else []
    return rank


def _unique_names(agents: list) -> None:
    """``Goblin``, ``Goblin 2``, … as the GUI names copies; ``base_name`` keeps the
    bestiary key."""
    seen: dict[str, int] = {}
    for a in agents:
        a["base_name"] = a["name"]
        n = seen.get(a["name"], 0) + 1
        seen[a["name"]] = n
        if n > 1:
            a["name"] = f"{a['name']} {n}"


# ── Reactions, answered by the side's policy ────────────────────────────────

def auto_reaction(bm, ctx) -> "rpg.ReactionResponse":
    """Level 4 rules, both sides: take the first reaction the engine offers. Its options are
    engine-vetted legal, so any non-Skip one is a real reaction. Vitality of the Tree needs a
    target, the most-wounded living ally within 10 ft; with none it is passed over."""
    resp = rpg.ReactionResponse()
    skip = next((i for i, o in enumerate(ctx.options)
                 if o.kind == rpg.ReactionOptionKind.Skip), -1)
    resp.option = skip
    for i, o in enumerate(ctx.options):
        if o.kind == rpg.ReactionOptionKind.Skip:
            continue
        if o.feature == "VitalityOfTheTree":
            tgt = _vitality_target(bm, ctx.source_idx)
            if tgt < 0:
                continue
            resp.target_idx = tgt
        resp.option = i
        break
    return resp


def _vitality_target(bm, src: int) -> int:
    agents = bm.placed_agents
    if not (0 <= src < len(agents)):
        return -1
    me = agents[src]
    best, best_missing = -1, -1
    for i, pt in enumerate(agents):
        if i == src or pt.removed_from_play or pt.faction != me.faction:
            continue
        if pt.stats.hp_cur <= 0 or pt.conditions.dead:
            continue
        gap = max(abs(pt.origin.col - me.origin.col), abs(pt.origin.row - me.origin.row))
        if gap - (max(pt.size, me.size) - 1) > 2:     # 10 ft between footprints
            continue
        missing = pt.stats.hp_max - pt.stats.hp_cur
        if missing > best_missing:
            best, best_missing = i, missing
    return best


# ── The turn loop ───────────────────────────────────────────────────────────

# A Trickery Cleric's Invoke Duplicity illusion (Step 5c.3): an intangible summon, never a combatant.
ILLUSION = "Invoke Duplicity"


def side_hp_frac(bm, faction: int) -> float:
    """A side's remaining HP as a share of its maximum, over every creature in play (the
    fallen count at 0). Step 7's reward shaping reads it at each decision."""
    cur = tot = 0
    for pt in bm.placed_agents:
        if pt.summon_spell == ILLUSION:
            continue
        if pt.faction == faction and not pt.removed_from_play:
            cur += max(0, pt.stats.hp_cur)
            tot += max(1, pt.stats.hp_max)
    return cur / tot if tot else 0.0


class _Fight:
    """The GUI's turn chain with every creature automated and no human anywhere."""

    def __init__(self, app, eng, bm, round_cap: int):
        self.app, self.eng, self.bm = app, eng, bm
        self.round_cap = round_cap
        self.trace: sim_trace.TraceWriter | None = None
        self.order: list = []
        self.turn_idx = 0
        self.round_num = 0
        self.turns = 0
        self.reactions = 0
        self._nagents = len(bm.placed_agents)
        self.recording = False             # Step 5d: the engine records; keep rounds + decisions
        self.decisions: list[dict] = []
        self.band_draws: dict = {}           # 6b.1: turn -> the acting PC's band draw
        self.fork_at: int | None = None      # W1: stop before this turn (1-based) ...
        self.on_fork = None                  # ... and hand the fight to this callback

    # logging: the engine's logger, drained into the trace (no console, no files)
    def _flush(self):
        lines = self.app.logger.flush()
        if self.trace is not None:
            for ln in lines:
                self.trace.add_log(ln)

    def _snapshot(self):
        return {i: {"pos": (float(pt.origin.col), float(pt.origin.row)),
                    "hp": pt.stats.hp_cur, "was_alive": not pt.conditions.dead}
                for i, pt in enumerate(self.bm.placed_agents) if not pt.removed_from_play}

    def _standing(self) -> dict:
        out = {f: 0 for f in SIDES}
        for i, pt in enumerate(self.bm.placed_agents):
            if pt.removed_from_play or self.bm.is_agent_on_deck(i) or pt.faction not in out:
                continue
            if pt.summon_spell == ILLUSION:     # an Invoke Duplicity illusion isn't a combatant
                continue
            if pt.stats.hp_cur > 0 and not pt.conditions.dead:
                out[pt.faction] += 1
        return out

    def _hp_frac(self, faction: int) -> float:
        return round(side_hp_frac(self.bm, faction), 4)

    def _resolve_parks(self, status) -> bool:
        """Answer parked reaction windows until the flow completes. False: it never did."""
        for _ in range(MAX_PARKS_PER_TURN):
            pd = self.eng.pending_decision()
            if status != rpg.FlowStatus.AwaitingDecision or not pd.active:
                return True
            resp = auto_reaction(self.bm, pd.ctx)
            if resp.option >= 0 and pd.ctx.options[resp.option].kind != rpg.ReactionOptionKind.Skip:
                self.reactions += 1
            status = self.eng.submit_decision(self.bm, resp)
            self._flush()
        return False

    def _adopt_spawned(self, actor: int):
        """Creatures the turn added (summons) join initiative right after the actor, sharing
        its count, as the GUI's summon paths do; the trace gets their records."""
        n = len(self.bm.placed_agents)
        if n <= self._nagents:
            return
        pos = next((p for p, e in enumerate(self.order) if e.agent_idx == actor), self.turn_idx)
        base = self.order[pos]
        for k, new_idx in enumerate(range(self._nagents, n)):
            e = rpg.InitiativeEntry()
            e.agent_idx, e.d20, e.modifier, e.total = new_idx, base.d20, base.modifier, base.total
            self.order.insert(pos + 1 + k, e)
        self._nagents = n

    def _spawned_records(self) -> list:
        n = len(self.bm.placed_agents)
        if self.trace is None or n <= self._trace_n:
            return []
        tmp = os.path.join(os.path.dirname(self.trace.path) or ".", ".arena_spawned.tmp")
        try:
            self.app._save_agents(tmp, raw=True)
            with open(tmp) as f:
                recs = json.load(f)["agents"][self._trace_n:]
        except Exception as e:     # the trace is diagnostic; never stop a fight for it
            print(f"[ARENA] spawned agents not recorded: {e}")
            recs = []
        finally:
            if os.path.exists(tmp):
                os.remove(tmp)
        self._trace_n = n
        return recs

    def _take_turn(self, idx: int) -> bool:
        """One creature's turn. False: a reaction loop never closed (the episode aborts)."""
        bm, eng = self.bm, self.eng
        self.turns += 1
        if self.trace is not None:
            self.trace.begin_turn(round_num=self.round_num, actor=idx,
                                  actor_name=bm.placed_agents[idx].name,
                                  driver=sim_trace.DRIVER_NPC, snapshot=self._snapshot(),
                                  spawned=self._spawned_records())
        if not self._resolve_parks(eng.begin_turn_flow(bm, idx, True)):
            return False
        self._flush()
        start = eng.last_turn_start_result()
        eng.tick_agent_conditions_for_caster(bm, idx)
        if start.turn_skipped:
            return True
        eng.tick_terrain_for_turn(bm, idx)
        eng.tick_light_effects_for_turn(bm, idx)
        if bm.is_agent_on_deck(idx):
            return True
        # Fey Wanderer Summon Fey (Ranger R3) / GOO Summon Aberration (B5 P4, BT4 D7) / Fiend
        # Blade Summon Fiend (BT4): a Python-side cast that is the whole turn.
        if self.app._auto_summon(idx) >= 0:
            self._flush()
            self._adopt_spawned(idx)
            return True
        for _ in range(MAX_PARKS_PER_TURN):
            status = eng.run_npc_turn(bm, idx)
            self._flush()
            if idx < len(bm.placed_agents) and bm.placed_agents[idx].conditions.hidden:
                eng.check_hidden_agent_detection(bm, idx, True)
            events = eng.take_npc_visual_events()
            if self.recording:
                self._note_decision(idx, eng.last_npc_decision())
            if self.trace is not None:
                self.trace.set_decision(eng.last_npc_decision())
                if events:
                    self.trace.add_events(events)
            if status != rpg.FlowStatus.AwaitingDecision or not eng.pending_decision().active:
                self._adopt_spawned(idx)
                return True
            if not self._resolve_parks(status):
                return False
        return False

    def _note_decision(self, idx: int, d) -> None:
        """The turn's decision row (a resume reports its launch's again: the last one wins).
        ``turn`` is the turn's ordinal in the fight, which is the recorder's turn index."""
        row = _decision_row(self.turns - 1, idx, d)
        if row is None:
            return
        drawn = self.band_draws.get(row["turn"])        # 6b.1 K5: the PC's band draw, if any
        if drawn is not None and drawn["actor"] == idx:
            row.update({k: v for k, v in drawn.items() if k != "actor"})
        if self.decisions and self.decisions[-1]["turn"] == row["turn"]:
            self.decisions[-1] = row
        else:
            self.decisions.append(row)

    def _advance(self) -> bool:
        """``_advance_turn``: the next living combatant, the round tick, the previous turn's
        end. False: the round cap was reached."""
        bm, eng = self.bm, self.eng
        n = len(self.order)
        prev_turn, prev_idx = self.turn_idx, self.order[self.turn_idx].agent_idx
        if eng.takes_time_stop_turn(bm, prev_idx):   # Time Stop (SP7): the caster goes again
            eng.end_turn(bm, prev_idx)
            self._flush()
            return True
        for _ in range(n):
            self.turn_idx = (self.turn_idx + 1) % n
            idx = self.order[self.turn_idx].agent_idx
            if bm.is_agent_removed_from_play(idx):
                continue
            st = eng.get_agent_stats(bm, idx)
            if st.hp_cur > 0 or not eng.get_agent_conditions(bm, idx).dead:
                break
            eng.drop_concentration(bm, idx)
        if self.turn_idx < prev_turn:
            self.round_num += 1
            if self.recording:
                eng.record_round(self.round_num)
            bm.tick_dm_terrain_effects()
        eng.end_turn(bm, prev_idx)
        self._flush()
        return self.round_num < self.round_cap

    def _spawn_companions(self):
        """Ranger R5 (D11): a Beast Master (L3+) starts the fight with its Primal Companion
        out, in its stored form (Land when none is stored), through the GUI's own summon.
        The companion shares the Ranger's initiative count right after it, is automated at
        the Ranger's level, and the trace records it as a spawn on the first turn."""
        bm, eng = self.bm, self.eng
        for idx in range(self._nagents):
            pt = bm.placed_agents[idx]
            if pt.removed_from_play or pt.conditions.dead:
                continue
            st = eng.get_agent_stats(bm, idx)
            if (st.ranger_subclass != rpg.RangerSubclass.BeastMaster
                    or st.class_level(rpg.CharacterClass.Ranger) < 3):
                continue
            form = st.primal_companion
            if form == rpg.PrimalCompanion.NONE:
                form = rpg.PrimalCompanion.Land
            if self.app._find_companion_idx(idx) >= 0:
                continue
            self.app._summon_companion(idx, form.name)
            new_idx = self.app._find_companion_idx(idx)
            if new_idx < 0:
                continue
            bm.set_agent_npc_automated(new_idx, True)
            bm.set_agent_npc_automation_difficulty(
                new_idx, bm.get_agent_npc_automation_difficulty(idx))
            self._adopt_spawned(idx)

    def start(self) -> None:
        """Combat start: initiative, Beast Master companions, the start-of-fight features."""
        bm, eng = self.bm, self.eng
        self._trace_n = self._nagents
        if self.recording:
            eng.record_round(0)
        self.order = list(eng.roll_initiative(bm))
        if self.order:
            self._spawn_companions()
        eng.apply_superior_inspiration(bm)
        eng.apply_ever_ready_shot(bm)
        bm.clear_terrain_effects()
        for i in range(len(bm.placed_agents)):
            eng.apply_armor_multipliers(bm, i)
        self._flush()

    def run(self) -> dict:
        self.start()
        reason = "victory"
        if not self.order:
            reason = "no_initiative"
        else:
            while True:
                standing = self._standing()
                if not all(standing.values()):
                    break
                if self.fork_at is not None and self.turns + 1 >= self.fork_at:
                    self.on_fork(self)
                    reason = "fork"
                    break
                if not self._take_turn(self.order[self.turn_idx].agent_idx):
                    reason = "stuck"
                    break
                standing = self._standing()
                if not all(standing.values()):
                    break
                if not self._advance():
                    reason = "round_cap"
                    break
        standing = self._standing()
        winner = None
        if reason == "victory":
            alive = [SIDES[f] for f, k in standing.items() if k > 0]
            winner = alive[0] if len(alive) == 1 else None
        # round_num is 0-based, as in the GUI and the trace; at the cap it names the round
        # that was never played.
        played = self.round_num if reason == "round_cap" else self.round_num + 1
        return {"winner": winner, "reason": reason, "rounds": played,
                "turns": self.turns, "reactions": self.reactions,
                "standing": {SIDES[f]: k for f, k in standing.items()},
                "hp_frac": {SIDES[f]: self._hp_frac(f) for f in SIDES}}


# ── Encounter-record rows (Step 5d.2) ───────────────────────────────────────

# Shared with the GUI's recorder (gui_record.py): they live in encounter_store.
def _decision_row(turn: int, idx: int, d) -> dict | None:
    import encounter_store
    return encounter_store.decision_row(turn, idx, d)


def _creature_rows(eng, bm, agents: list, meta: dict) -> list[dict]:
    import encounter_store
    return encounter_store.creature_rows(eng, bm, agents, meta)


# ── Module-level entry points ───────────────────────────────────────────────

_ARENA: Arena | None = None


def arena() -> Arena:
    """This process's Arena (built on first use)."""
    global _ARENA
    if _ARENA is None:
        _ARENA = Arena()
    return _ARENA


def generate_scenario(scenario_seed: int, **kw) -> Scenario:
    return arena().generate_scenario(scenario_seed, **kw)


def run_episode(scenario: Scenario, seed: int, npc_policy: str = "level4",
                pc_mode: str = "Heuristic", **kw) -> dict:
    return arena().run_episode(scenario, seed, npc_policy, pc_mode, **kw)


def keep_trace(seed: int) -> bool:
    """D13: a seeded 1-in-``TRACE_SAMPLE`` sample of episodes keeps its trace."""
    return random.Random(f"trace:{seed}").randrange(TRACE_SAMPLE) == 0


def scenario_for_split(base_seed: int, k: int, split: str | None, **kw) -> Scenario:
    """The k-th scenario of a run, skipping ones in the other split. Deterministic."""
    for j in range(1000):
        sc = generate_scenario(base_seed * 1_000_003 + k * 1009 + j, **kw)
        if split in (None, "any") or sc.split == split:
            return sc
    raise RuntimeError(f"no {split} scenario found for episode {k}")


_WORKER_ID = 0                         # this process's part number in a recorded batch


def _episode_job(job: dict) -> dict:
    """One batch episode: scenario k, combat seed k, a trace when sampled. With ``record``
    (a batch name), the encounter's Arrow tables ride back under ``_tables``."""
    sc = scenario_for_split(job["base_seed"], job["k"], job["split"],
                            maps=job.get("maps"), parties=job.get("parties"))
    seed = job["base_seed"] * 7919 + job["k"]
    trace_path = None
    if job.get("trace_dir") and (job.get("trace_all") or keep_trace(seed)):
        trace_path = os.path.join(job["trace_dir"], f"ep{job['k']:06d}_{sc.hash[:10]}.jsonl")
    t0 = time.perf_counter()
    encounter_id = f"{job['record']}:{job['index']}" if job.get("record") else None
    out = run_episode(sc, seed, job["npc_policy"], job["pc_mode"], trace_path=trace_path,
                      round_cap=job["round_cap"], model=job.get("model"),
                      pc_model=job.get("pc_model"), record=bool(job.get("record")),
                      encounter_id=encounter_id)
    out["episode"] = job["k"]
    if job.get("arm"):
        out["arm"] = job["arm"]
    if job.get("record"):
        import encounter_store
        rec = arena().last_record
        index = job["index"]
        out["encounter_id"] = encounter_id
        out["_worker"] = _WORKER_ID
        out["_tables"] = encounter_store.encounter_tables(
            encounter_id=out["encounter_id"], batch=job["record"], index=index,
            episode=job["k"], arm=job.get("arm") or job["npc_policy"], model=job.get("model"),
            scenario=sc, outcome=out, record=rec["record"], creatures=rec["creatures"],
            decisions=rec["decisions"], features=rec["features"])
    out["wall_s"] = round(time.perf_counter() - t0, 4)
    out["scenario"] = sc.meta
    return out


def _worker_init(counter=None):
    global _WORKER_ID
    if counter is not None:
        with counter.get_lock():
            _WORKER_ID = counter.value
            counter.value += 1
    arena()


def run_batch(jobs: list[dict], n_procs: int):
    """Yield episode outcomes in job order, on ``n_procs`` worker processes (1 = inline)."""
    if n_procs <= 1:
        for j in jobs:
            yield _episode_job(j)
        return
    import multiprocessing as mp
    ctx = mp.get_context("spawn")
    counter = ctx.Value("i", 0)
    with ctx.Pool(n_procs, initializer=_worker_init, initargs=(counter,)) as pool:
        yield from pool.imap(_episode_job, jobs)


def _summary(outs: list[dict], wall: float, n_procs: int) -> dict:
    n = len(outs)
    turns = sum(o["turns"] for o in outs)
    fight = sum(o["fight_s"] for o in outs)
    load = sum(o["load_s"] for o in outs)
    by = {w: sum(1 for o in outs if o["winner"] == w) for w in ("npc", "pc", None)}
    return {"episodes": n, "jobs": n_procs, "wall_s": round(wall, 2),
            "npc_wins": by["npc"], "pc_wins": by["pc"], "draws": by[None],
            "reasons": {r: sum(1 for o in outs if o["reason"] == r)
                        for r in sorted({o["reason"] for o in outs})},
            "turns": turns,
            "turns_per_s_fight_one_core": round(turns / fight, 1) if fight else None,
            "s_per_episode_one_core": round((fight + load) / n, 3) if n else None,
            "load_share": round(load / (fight + load), 3) if fight + load else None,
            "episodes_per_hour_one_core": round(3600 * n / (fight + load)) if n else None,
            "episodes_per_hour_all_jobs": round(3600 * n / wall) if wall else None}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("run", "bench"):
        p = sub.add_parser(name)
        p.add_argument("--episodes", type=int, default=20 if name == "bench" else 100)
        p.add_argument("--jobs", type=int, default=1, help="worker processes")
        p.add_argument("--seed", type=int, default=1, help="base seed for scenarios + fights")
        p.add_argument("--split", choices=("train", "heldout", "any"), default="train")
        p.add_argument("--npc-policy", choices=sorted(NPC_POLICIES), default="level4")
        p.add_argument("--pc-mode", choices=PC_MODES, default="Heuristic")
        p.add_argument("--round-cap", type=int, default=ROUND_CAP)
        p.add_argument("--map", action="append", default=None,
                       help="map PNG (repeatable; its _terrain.json is used if present)")
        p.add_argument("--party", action="append", default=None,
                       help="party source: an agents file or a pcs/ directory (repeatable)")
        p.add_argument("--out", default=None, help="JSONL of every episode's outcome")
        p.add_argument("--trace-dir", default=None,
                       help="keep traces here for a seeded 1-in-10 sample of episodes")
        p.add_argument("--trace-all", action="store_true", help="trace every episode")
        p.add_argument("--model", default=None, help="checkpoint for --npc-policy bc / ppo")
        p.add_argument("--pc-model", default=None, help="PC checkpoint for --pc-mode SelfPlay")
        p.add_argument("--record", default=None, metavar="BATCH",
                       help="record every encounter to a Parquet batch (Step 5d): a bare name "
                            "goes under experiments/, a path is used as is")
        p.add_argument("--arm", action="append", default=None, metavar="NAME[=POLICY[:MODEL]]",
                       help="an arm (repeatable): every arm plays the same scenarios and seeds; "
                            "POLICY defaults to NAME, MODEL to --model")
    a = ap.parse_args(argv)
    # Paths are the caller's, relative to where they ran; the Arena then works from gui/.
    a.out = os.path.abspath(a.out) if a.out else None
    a.model = os.path.abspath(a.model) if a.model else None
    a.pc_model = os.path.abspath(a.pc_model) if a.pc_model else None
    a.trace_dir = os.path.abspath(a.trace_dir) if a.trace_dir else None
    a.map = [os.path.abspath(m) for m in a.map] if a.map else None
    a.party = [os.path.abspath(p) for p in a.party] if a.party else None

    maps = None
    if a.map:
        maps = []
        for m in a.map:
            terr = os.path.splitext(_abs(m))[0] + "_terrain.json"
            maps.append((_rel(m), _rel(terr) if os.path.exists(terr) else None))
    if a.trace_dir:
        os.makedirs(a.trace_dir, exist_ok=True)
    arms = parse_arms(a.arm, a.npc_policy, a.model)
    batch = batch_dir = writer = None
    if a.record:
        import encounter_store
        batch_dir = encounter_store.batch_dir_for(a.record)
        batch = os.path.basename(batch_dir.rstrip(os.sep))
        if os.path.exists(os.path.join(batch_dir, "manifest.json")):
            ap.error(f"batch {batch_dir} already exists")
        writer = encounter_store.BatchWriter(batch_dir)
    # Arms share scenario k and combat seed k (E1): one job per (episode, arm).
    jobs = [{"base_seed": a.seed, "k": k, "split": a.split, "maps": maps,
             "parties": a.party, "npc_policy": pol, "pc_mode": a.pc_mode,
             "round_cap": a.round_cap, "trace_dir": a.trace_dir, "trace_all": a.trace_all,
             "model": model, "pc_model": a.pc_model,
             "arm": name if a.arm else None, "record": batch,
             "index": k * len(arms) + j}
            for k in range(a.episodes) for j, (name, pol, model) in enumerate(arms)]
    out_f = None
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        out_f = open(a.out, "w")
    t0 = time.perf_counter()
    outs = []
    try:
        for o in run_batch(jobs, a.jobs):
            if writer is not None:
                writer.add(o.pop("_worker"), o.pop("_tables"))
            outs.append(o)
            if out_f:
                out_f.write(json.dumps(o) + "\n")
                out_f.flush()
            arm = f"{o['arm']:>8s} " if o.get("arm") else ""
            print(f"ep {o['episode']:4d}  {arm}{o['split']:7s}  winner={str(o['winner']):4s} "
                  f"{o['reason']:9s} rounds={o['rounds']:2d} turns={o['turns']:3d} "
                  f"{o['wall_s']:.2f}s  {o['scenario']['difficulty']:8s} "
                  f"L{o['scenario']['party_level']} "
                  f"[{', '.join(p['class'] for p in o['scenario']['party'])}] "
                  f"vs {', '.join(o['scenario']['mobs'])}",
                  flush=True)
    finally:
        if out_f:
            out_f.close()
        if writer is not None:
            writer.close()
    wall = time.perf_counter() - t0
    summary = _summary(outs, wall, a.jobs)
    if writer is not None:
        encounter_store.write_manifest(
            batch_dir, batch=batch, argv=sys.argv if argv is None else ["arena.py", *argv],
            config={k: v for k, v in vars(a).items() if k not in ("arm",)},
            arms={name: {"npc_policy": pol, "model": model} for name, pol, model in arms},
            encounters=writer.encounters, wall_s=wall, extra={"summary": summary})
        summary["batch"] = batch_dir
    print(json.dumps(summary, indent=2))
    return 0


def parse_arms(specs, npc_policy: str, model: str | None) -> list[tuple]:
    """``--arm`` specs as (name, npc_policy, model); none given: one arm, the --npc-policy."""
    if not specs:
        return [(npc_policy, npc_policy, model)]
    arms, seen = [], set()
    for spec in specs:
        name, _, rest = spec.partition("=")
        pol, _, arm_model = (rest or name).partition(":")
        if pol not in NPC_POLICIES:
            raise SystemExit(f"--arm {spec}: unknown policy {pol!r} ({sorted(NPC_POLICIES)})")
        if name in seen:
            raise SystemExit(f"--arm {spec}: arm {name!r} given twice")
        seen.add(name)
        arms.append((name, pol, os.path.abspath(arm_model) if arm_model else model))
    return arms


if __name__ == "__main__":
    sys.exit(main())
