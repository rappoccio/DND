#!/usr/bin/env python3
"""Themed monster groups bought with an XP budget (NPC_LEARNING_PLAN.md 6b.2, K7 as amended
2026-12-21).

A group is a **boss** plus **minions** of one creature type, bought with the SRD 5.2
encounter XP budget. The arena draws its mobs this way, and any other generator can
too (the dungeon generator, the ``fight`` CLI below). The rules:

  · **Mode.** Half the groups are *melee-heavy* (physical slots want melee creatures),
    half are *mixed* (physical slots split about evenly between melee and ranged, at
    least one of each when the count allows).
  · **Boss.** The most expensive creature of the type within a 40–50% share of the budget
    (drawn per group). A legendary costing 60–100% of that share wins over the rest. The
    boss may be any role, a caster included.
  · **Minions.** 3–5 physical slots and 2 caster slots (1 if the boss is a caster), so at
    most 8 creatures in all. Each slot buys the most expensive creature that fits its share
    of the budget left (at least 40% of the share, as the arena always did), and always costs
    less than the boss, so a big budget can be left partly unspent. Minions prefer
    the boss's subtype, then its base type; Devils and Demons may mix (both are Fiend).
  · **Borrowing.** Humanoid, Construct and Elemental creatures fill a slot the type can't,
    and about one group in five borrows one physical slot on purpose (cultists serving a
    fiend, a golem guarding a lich). A caster slot nobody can fill becomes a physical slot.
  · **Roles.** *caster*: at least 2 real spells (monster features such as breath weapons,
    whose names are run-together CamelCase, don't count), at least one a combat spell
    (Harm / Heal / Help). *ranged*: not a caster, DEX ≥ STR and a ranged weapon. *melee*:
    every other creature.
  · **Small budgets.** When the boss plus 3 minions can't be bought, the group is a
    same-type pack with no boss, the budget split evenly.
  · **Type.** Drawn uniformly over the types that can field a group at this budget. Named
    campaign characters (Curse of Strahd, Descent into Avernus, Ravenloft) are never drawn.
  · **Formation.** Each member has a rank: 0 front (melee), 1 middle (the boss), 2 back
    (ranged and casters). Placement code puts lower ranks nearest the enemy.

Library use:

    import mob_groups
    index = mob_groups.MobIndex()                      # once; reads the bestiary
    g = mob_groups.build_group(index, budget, rng)     # a Group
    agents = mob_groups.group_agents(g, index)         # save-format agent dicts, ranked

CLI (in the container):

    python3 tools/mob_groups.py --level 10 --difficulty Moderate -n 5
    python3 tools/mob_groups.py --budget 9200 --type Fiend --seed 3 --out-dir /tmp/fights
"""

from __future__ import annotations

import argparse
import os
import random
import re
import sys
from dataclasses import dataclass, field

_THIS_DIR = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.dirname(_THIS_DIR)
_GUI_DIR = os.path.join(_REPO, "gui")
for _p in (_THIS_DIR, _GUI_DIR):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import encounter_generator as eg     # noqa: E402
import xp                            # noqa: E402

# ── Tunables (K7 as amended 2026-12-21) ─────────────────────────────────────
BOSS_SHARE = (0.40, 0.50)            # the boss's share of the budget, drawn per group
LEGENDARY_WINDOW = (0.60, 1.00)      # a legendary in this part of the boss share wins
SLOT_FLOOR = 0.40                    # a pick costs at least this much of its share
PHYSICAL_SLOTS = (3, 5)
CASTER_SLOTS = 2                     # 1 when the boss is itself a caster
MIN_MINIONS = 3                      # fewer than this and the group becomes a pack
PACK_SIZE = (3, 6)
MAX_GROUP = 8
BORROW_TYPES = ("Humanoid", "Construct", "Elemental")
BORROW_CHANCE = 0.20                 # one physical slot borrowed on purpose
MODES = ("melee-heavy", "mixed")
COMBAT_SPELL_TYPES = ("Harm", "Heal", "Help")
# Named campaign characters: never drawn (matched against meta.source).
EXCLUDED_SOURCES = ("Curse of Strahd", "Descent into Avernus", "Ravenloft")
# Named characters whose meta.source doesn't say so (Izek is Curse of Strahd's, listed as MM).
EXCLUDED_NAMES = ("Izek Strazni",)
OWN_FLOOR = 0.20                     # an own-type pick this cheap still beats borrowing
_TYPE_FIXES = {"Humaniod": "Humanoid", "Monstrosities": "Monstrosity"}
_FEATURE_NAME = re.compile(r"[a-z][A-Z]")    # BreathFireConeHigh, BalorTeleport, …

FRONT, MIDDLE, BACK = 0, 1, 2
_STRATEGY = {"melee": eg.STRAT_SIMPLE, "ranged": eg.STRAT_PREFER_RANGE,
             "caster": eg.STRAT_PREFER_AOE}


# ── The bestiary, indexed for group building ────────────────────────────────
@dataclass(frozen=True)
class Mob:
    name: str
    xp: int
    types: tuple          # base types; "Celestial or Fiend" is both
    subtype: str          # the parenthesised part of meta.type, or ""
    role: str             # "melee" | "ranged" | "caster"
    legendary: bool


def _types_of(type_str: str) -> tuple[tuple, str]:
    base, _, rest = (type_str or "").partition("(")
    subtype = rest.rstrip(") ").strip()
    names = [_TYPE_FIXES.get(t.strip(), t.strip()) for t in base.split(" or ")]
    return tuple(t for t in names if t), subtype


class MobIndex:
    """Every drawable monster, with its XP, type, role and legendary flag."""

    def __init__(self, bestiary: eg.Bestiary | None = None):
        import json
        self.bestiary = bestiary or eg.Bestiary(_GUI_DIR)
        with open(os.path.join(_GUI_DIR, "spells.json")) as f:
            spells = {s["name"]: s for s in json.load(f)}
        self.mobs: dict[str, Mob] = {}
        for name in sorted(self.bestiary.mobs):
            rec = self.bestiary.mobs[name]
            meta = rec.get("meta") or {}
            if not rec.get("stats") or not (rec.get("weapons") or rec.get("spell_indices")):
                continue
            if any(s in (meta.get("source") or "") for s in EXCLUDED_SOURCES):
                continue
            if name in EXCLUDED_NAMES:
                continue
            mxp = xp.cr_to_xp(meta.get("cr"))
            if mxp <= 0:
                continue
            types, subtype = _types_of(meta.get("type", ""))
            if not types:
                continue
            self.mobs[name] = Mob(name, mxp, types, subtype,
                                  self._role(rec, spells), self._legendary(meta))
        self.types = sorted({t for m in self.mobs.values() for t in m.types})

    def _role(self, rec: dict, spells: dict) -> str:
        real = [spells[n] for n in rec.get("spell_indices") or []
                if n in spells and not _FEATURE_NAME.search(n)]
        if len(real) >= 2 and any(s.get("type") in COMBAT_SPELL_TYPES for s in real):
            return "caster"
        st = rec.get("stats") or {}
        if st.get("dex", 0) >= st.get("str", 0) and self.bestiary.has_ranged(rec):
            return "ranged"
        return "melee"

    @staticmethod
    def _legendary(meta: dict) -> bool:
        return bool((meta.get("legendary") or {}).get("actions"))

    def of_type(self, t: str) -> list[Mob]:
        return [m for m in self.mobs.values() if t in m.types]


# ── A built group ───────────────────────────────────────────────────────────
@dataclass
class Member:
    name: str
    role: str             # melee | ranged | caster
    rank: int             # FRONT / MIDDLE / BACK
    xp: int
    is_boss: bool = False
    borrowed: bool = False


@dataclass
class Group:
    type: str
    mode: str
    budget: int
    members: list = field(default_factory=list)
    pack: bool = False

    @property
    def boss(self) -> str | None:
        return next((m.name for m in self.members if m.is_boss), None)

    @property
    def spent(self) -> int:
        return sum(m.xp for m in self.members)

    @property
    def names(self) -> list[str]:
        return [m.name for m in self.members]

    def meta(self) -> dict:
        """The record a scenario or an agents file keeps about how the group was drawn."""
        return {"group_type": self.type, "group_mode": self.mode, "group_pack": self.pack,
                "boss": self.boss, "budget": self.budget, "spent": self.spent,
                "borrowed": [m.name for m in self.members if m.borrowed],
                "roles": [m.role for m in self.members]}


# ── Picking ─────────────────────────────────────────────────────────────────
def _best_fit(pool: list[Mob], share: float, rng: random.Random) -> Mob | None:
    """The top of what fits ``share``: at least SLOT_FLOOR of it if any, else the dearest."""
    fits = [m for m in pool if m.xp <= share]
    if not fits:
        return None
    top = [m for m in fits if m.xp >= SLOT_FLOOR * share]
    if not top:
        dearest = max(m.xp for m in fits)
        top = [m for m in fits if m.xp == dearest]
    return rng.choice(top)


def _pick_boss(pool: list[Mob], share: float, rng: random.Random) -> Mob | None:
    lo, hi = LEGENDARY_WINDOW
    legends = [m for m in pool if m.legendary and lo * share <= m.xp <= hi * share]
    if legends:
        return rng.choice(legends)
    return _best_fit(pool, share, rng)


def _slot_pools(index: MobIndex, t: str, subtype: str, roles: tuple,
                exclude: set) -> tuple[list[list[Mob]], list[list[Mob]]]:
    """(own-type pools, borrowed pools) for one slot, each most preferred first."""
    def pool(types, want_sub, want_roles):
        return [m for m in index.mobs.values()
                if any(x in m.types for x in types) and m.role in want_roles
                and (not want_sub or m.subtype == want_sub) and m.name not in exclude]
    own = [pool((t,), subtype, roles[:1]) if subtype else [],
           pool((t,), "", roles[:1]),
           pool((t,), "", roles)]
    borrowed_types = tuple(b for b in BORROW_TYPES if b != t)
    return own, [pool(borrowed_types, "", roles[:1]), pool(borrowed_types, "", roles)]


def _fill_slot(index, t, subtype, roles, share, rng, borrow_first=False, exclude=frozenset(),
               allow_borrow=True):
    """(mob, borrowed) for one slot, or (None, False).

    Order, first hit wins: own type before borrowed; within each, the wanted role in the
    boss's subtype, then the wanted role in the base type, then either role; within each
    pool a pick at 40–100% of the share, then at 20–100%. Last, the dearest fit anywhere.
    ``borrow_first`` (the deliberate borrowed slot) puts borrowed ahead of own type."""
    own, borrow = _slot_pools(index, t, subtype, roles, set(exclude))
    groups = [(own, False), (borrow, True)] if allow_borrow else [(own, False)]
    if borrow_first:
        groups.reverse()
    for pools, borrowed in groups:
        for p in pools:
            for floor in (SLOT_FLOOR, OWN_FLOOR):
                good = [m for m in p if floor * share <= m.xp <= share]
                if good:
                    return rng.choice(good), borrowed
    for pools, borrowed in groups:
        for p in pools:
            m = _best_fit(p, share, rng)
            if m is not None:
                return m, borrowed
    return None, False


def _physical_roles(mode: str, n: int, rng: random.Random) -> list[tuple]:
    """Role preferences per physical slot: (wanted, fallback)."""
    if mode == "melee-heavy":
        return [("melee", "ranged")] * n
    n_ranged = n // 2 + (rng.random() < 0.5 if n % 2 else 0)
    want = ["ranged"] * n_ranged + ["melee"] * (n - n_ranged)
    rng.shuffle(want)
    return [(w, "ranged" if w == "melee" else "melee") for w in want]


def _feasible(index: MobIndex, t: str, budget: float, boss_share: float,
              n_minions: int) -> bool:
    """Can type ``t`` buy a boss worth 40–100% of its share and, with the rest split evenly,
    one of its own physical minions at a fair price (40–100% of a slot's share)? Without the
    price floor a type with only cheap minions would field a mostly borrowed group."""
    own = index.of_type(t)
    boss = [m for m in own if SLOT_FLOOR * boss_share <= m.xp <= boss_share]
    if not boss:
        return False
    top = max(m.xp for m in boss)
    rest = min((budget - top) / max(1, n_minions), top - 1)
    return any(m.role != "caster" and SLOT_FLOOR * rest <= m.xp <= rest for m in own)


def _build_boss_group(index, t, budget, boss_share, n_phys, mode, rng) -> Group | None:
    boss = _pick_boss(index.of_type(t), boss_share, rng)
    if boss is None:
        return None
    g = Group(t, mode, int(budget))
    g.members.append(Member(boss.name, boss.role, MIDDLE, boss.xp, is_boss=True))
    n_cast = 1 if boss.role == "caster" else CASTER_SLOTS
    n_phys = min(n_phys, MAX_GROUP - 1 - n_cast)
    slots = [("phys", r) for r in _physical_roles(mode, n_phys, rng)] + \
            [("cast", ("caster",))] * n_cast
    borrow_slot = rng.randrange(n_phys) if rng.random() < BORROW_CHANCE else -1
    remaining = budget - boss.xp
    casters: set = set()
    for i, (kind, roles) in enumerate(slots):
        # A minion always costs less than its boss, whatever the budget left.
        share = min(remaining / (len(slots) - i), boss.xp - 1)
        mob, borrowed = None, False
        if kind == "cast":
            mob, borrowed = _fill_slot(index, t, boss.subtype, roles, share, rng,
                                       exclude=casters)
            if mob is None:
                mob, borrowed = _fill_slot(index, t, boss.subtype, roles, share, rng)
            if mob is None:                       # nobody casts at this price: a physical slot
                kind, roles = "phys", ("melee", "ranged")
        if mob is None:
            mob, borrowed = _fill_slot(index, t, boss.subtype, roles, share, rng,
                                       borrow_first=(i == borrow_slot))
        if mob is None:
            continue
        if mob.role == "caster":
            casters.add(mob.name)
        g.members.append(Member(mob.name, mob.role, FRONT if mob.role == "melee" else BACK,
                                mob.xp, borrowed=borrowed))
        remaining -= mob.xp
    if len(g.members) - 1 < MIN_MINIONS:
        return None
    return g


def _build_pack(index, t, budget, mode, rng) -> Group | None:
    n = rng.randint(*PACK_SIZE)
    for size in range(n, 0, -1):
        roles = _physical_roles(mode, size, rng) if size >= 2 else [("melee", "ranged")]
        g = Group(t, mode, int(budget), pack=True)
        remaining = budget
        for i, r in enumerate(roles):
            mob, borrowed = _fill_slot(index, t, "", r, remaining / (size - i), rng,
                                       allow_borrow=False)
            if mob is None:
                break
            g.members.append(Member(mob.name, mob.role, FRONT if mob.role == "melee" else BACK,
                                    mob.xp, borrowed=borrowed))
            remaining -= mob.xp
        if len(g.members) == size:
            return g
    return None


def build_group(index: MobIndex, budget: float, rng: random.Random, *,
                types: list[str] | None = None, mode: str | None = None) -> Group | None:
    """One themed group bought with ``budget`` XP, or None if nothing at all fits.

    ``types`` limits the type draw (a themed dungeon floor); ``mode`` forces melee-heavy or
    mixed. Everything else is drawn from ``rng``, so a seed gives the same group."""
    mode = mode or rng.choice(MODES)
    boss_share = budget * rng.uniform(*BOSS_SHARE)
    n_phys = rng.randint(*PHYSICAL_SLOTS)
    candidates = [t for t in (types or index.types) if t in index.types]
    feasible = [t for t in candidates
                if _feasible(index, t, budget, boss_share, n_phys + CASTER_SLOTS)]
    rng.shuffle(feasible)
    for t in feasible:
        g = _build_boss_group(index, t, budget, boss_share, n_phys, mode, rng)
        if g is not None:
            return g
    packable = [t for t in candidates if any(m.xp <= budget for m in index.of_type(t))]
    rng.shuffle(packable)
    for t in packable:
        g = _build_pack(index, t, budget, mode, rng)
        if g is not None:
            return g
    return None


# ── Agents ──────────────────────────────────────────────────────────────────
def group_agents(group: Group, index: MobIndex, *, faction: int = eg.ENEMY_FACTION,
                 automation_level: int = 4) -> list[dict]:
    """Save-format agent dicts for the group, front rank first, col/row unset. Each carries
    ``formation_rank``; the boss carries ``is_boss``."""
    out = []
    for m in sorted(group.members, key=lambda m: m.rank):
        a = eg.make_agent(index.bestiary.mobs[m.name], _STRATEGY[m.role], faction,
                          automation_level)
        a["formation_rank"] = m.rank
        if m.is_boss:
            a["is_boss"] = True
        out.append(a)
    return out


def describe(group: Group) -> str:
    head = (f"{group.type} {'pack' if group.pack else 'group'} ({group.mode}), "
            f"{group.spent}/{group.budget} XP")
    lines = [head]
    for m in sorted(group.members, key=lambda m: (m.rank, m.name)):
        tag = "BOSS " if m.is_boss else ""
        tag += "(borrowed) " if m.borrowed else ""
        lines.append(f"  {['front', 'middle', 'back'][m.rank]:6} {m.role:6} {m.xp:>6} XP  "
                     f"{tag}{m.name}")
    return "\n".join(lines)


# ── CLI ─────────────────────────────────────────────────────────────────────
def _layout(agents: list[dict]) -> None:
    """A loadable block layout: one row per rank, front rank at the top."""
    col = {}
    for a in agents:
        r = a.get("formation_rank", FRONT)
        c = col.get(r, 2)
        a["col"], a["row"] = c, 2 + 3 * r
        col[r] = c + a["size"] + 1


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="mob_groups.py", description=__doc__.split("\n\n")[0])
    ap.add_argument("--level", type=int, default=5, help="party level (1-20)")
    ap.add_argument("--difficulty", choices=xp.DIFFICULTIES, default="Moderate")
    ap.add_argument("--party-size", type=int, default=4)
    ap.add_argument("--budget", type=int, help="XP budget; overrides level/difficulty")
    ap.add_argument("--type", action="append", dest="types",
                    help="limit to this creature type (repeatable)")
    ap.add_argument("--mode", choices=MODES)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("-n", "--count", type=int, default=1, help="how many groups")
    ap.add_argument("--out-dir", help="write each group as <prefix>_<i>_agents.json here")
    ap.add_argument("--prefix", default="mob_group")
    args = ap.parse_args(argv)

    budget = args.budget or xp.party_budget(args.level, args.difficulty, args.party_size)
    index = MobIndex()
    rng = random.Random(args.seed)
    for i in range(args.count):
        g = build_group(index, budget, rng, types=args.types, mode=args.mode)
        if g is None:
            print(f"[{i}] nothing fits a {budget} XP budget")
            continue
        print(f"[{i}] " + describe(g))
        if args.out_dir:
            agents = group_agents(g, index)
            _layout(agents)
            path = os.path.join(args.out_dir, f"{args.prefix}_{i}_agents.json")
            eg.write_agents_file(path, agents, difficulty=args.difficulty, target_cr=0,
                                 generator_meta={"mode": "mob_group", "seed": args.seed,
                                                 "index": i, **g.meta()})
            print(f"     wrote {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
