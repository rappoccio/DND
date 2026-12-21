#!/usr/bin/env python3
"""Themed mob groups bought with an XP budget (tools/mob_groups.py, NPC_LEARNING_PLAN 6b.2).

  · the same seed gives the same group                         (test_deterministic)
  · a group never overspends and never passes 8 creatures      (test_budget_and_size)
  · a boss group has one boss, the dearest, minions cheaper    (test_boss_is_dearest)
  · minions are mostly the boss's type                         (test_mostly_one_type)
  · a mixed group has melee and ranged when its type has both  (test_mixed_has_both)
  · a fitting legendary is the boss                            (test_legendary_preferred)
  · a tiny budget gives a bossless pack                        (test_small_budget_is_a_pack)
  · roles follow the caster / DEX-ranged rules                 (test_roles)
  · named campaign characters are never drawn                  (test_named_excluded)
  · a type filter is obeyed                                    (test_type_filter)
  · agents come front rank first, the boss tagged              (test_agents)
"""

import os
import random
import sys

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "tools"))
sys.path.insert(0, os.path.join(_ROOT, "gui"))

import mob_groups as mg   # noqa: E402
import xp                 # noqa: E402

INDEX = mg.MobIndex()


def _groups(n=200, seed=11):
    rng = random.Random(seed)
    out = []
    for _ in range(n):
        level = rng.randint(1, 20)
        budget = xp.party_budget(level, rng.choice(xp.DIFFICULTIES), 4)
        g = mg.build_group(INDEX, budget, rng)
        assert g is not None, budget
        out.append(g)
    return out


GROUPS = _groups()


def test_deterministic():
    a = mg.build_group(INDEX, 9200, random.Random(5))
    b = mg.build_group(INDEX, 9200, random.Random(5))
    assert a.names == b.names and a.meta() == b.meta()


def test_budget_and_size():
    for g in GROUPS:
        assert g.spent <= g.budget, (g.spent, g.budget)
        assert 1 <= len(g.members) <= mg.MAX_GROUP


def test_boss_is_dearest():
    bosses = [g for g in GROUPS if not g.pack]
    assert len(bosses) > len(GROUPS) // 2
    for g in bosses:
        boss = [m for m in g.members if m.is_boss]
        assert len(boss) == 1
        assert len(g.members) - 1 >= mg.MIN_MINIONS
        assert all(m.xp < boss[0].xp for m in g.members if not m.is_boss), mg.describe(g)


def test_mostly_one_type():
    for g in GROUPS:
        own = sum(1 for m in g.members if g.type in INDEX.mobs[m.name].types)
        assert own * 2 >= len(g.members) or g.type in ("Beast", "Plant", "Ooze"), mg.describe(g)
        for m in g.members:
            if not m.borrowed:
                assert g.type in INDEX.mobs[m.name].types, mg.describe(g)
            else:
                assert any(t in INDEX.mobs[m.name].types for t in mg.BORROW_TYPES)


def test_mixed_has_both():
    rng = random.Random(3)
    for _ in range(40):
        g = mg.build_group(INDEX, 12000, rng, types=["Humanoid"], mode="mixed")
        phys = [m.role for m in g.members if not m.is_boss and m.role != "caster"]
        assert "melee" in phys and "ranged" in phys, mg.describe(g)


def test_legendary_preferred():
    # Undead at a budget whose boss share covers a legendary: the boss is one.
    rng = random.Random(1)
    hits = 0
    for _ in range(30):
        g = mg.build_group(INDEX, 60000, rng, types=["Undead"])
        if g and not g.pack:
            hits += INDEX.mobs[g.boss].legendary
    assert hits == 30


def test_small_budget_is_a_pack():
    g = mg.build_group(INDEX, 100, random.Random(2))
    assert g is not None and g.pack and g.boss is None
    assert g.spent <= 100


def test_roles():
    b = INDEX.bestiary.mobs
    assert INDEX.mobs["Archmage"].role == "caster"
    for m in INDEX.mobs.values():
        st = b[m.name]["stats"]
        if m.role == "ranged":
            assert st["dex"] >= st["str"] and INDEX.bestiary.has_ranged(b[m.name])
    breathers = [m for m in INDEX.mobs.values()
                 if all(mg._FEATURE_NAME.search(n) for n in b[m.name].get("spell_indices") or [])
                 and b[m.name].get("spell_indices")]
    assert breathers and all(m.role != "caster" for m in breathers)


def test_named_excluded():
    for name, rec in INDEX.bestiary.mobs.items():
        src = (rec.get("meta") or {}).get("source") or ""
        if any(s in src for s in mg.EXCLUDED_SOURCES):
            assert name not in INDEX.mobs


def test_type_filter():
    rng = random.Random(9)
    for _ in range(20):
        g = mg.build_group(INDEX, 20000, rng, types=["Fiend"])
        assert g.type == "Fiend"


def test_agents():
    g = mg.build_group(INDEX, 15000, random.Random(4))
    agents = mg.group_agents(g, INDEX)
    ranks = [a["formation_rank"] for a in agents]
    assert ranks == sorted(ranks)
    assert sum(1 for a in agents if a.get("is_boss")) == (0 if g.pack else 1)
    assert all(a["faction"] == 1 and a["is_npc"] for a in agents)


if __name__ == "__main__":
    test_deterministic()
    test_budget_and_size()
    test_boss_is_dearest()
    test_mostly_one_type()
    test_mixed_has_both()
    test_legendary_preferred()
    test_small_budget_is_a_pack()
    test_roles()
    test_named_excluded()
    test_type_filter()
    test_agents()
    print("test_mob_groups: all passed")
