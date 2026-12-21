#!/usr/bin/env python3
"""Generated parties (NPC_LEARNING_PLAN.md Step 3b, gui/party_gen.py + gui/pc_templates.json).

Every build in the role table resolves against the catalogs and loads in the engine at levels
1, 5, 11 and 17 with the HP, AC, spells and slots the rules say; a seed always gives the same
party; the composition, role-split and level proportions hold over many draws; the arena draws
generated parties 80% of the time; and in a fight, a generated PC plays its subclass's Turn script (Step 5c).
"""

import json
import os
import random
from collections import Counter

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
import arena
import party_gen as G
import import_character

LEVELS = (1, 5, 11, 17)
_GUI = os.path.dirname(os.path.abspath(G.__file__))


def _features() -> set:
    with open(os.path.join(_GUI, "classfeatures.json")) as f:
        return {x["name"] for x in json.load(f)}


# ── The data ─────────────────────────────────────────────────────────────────
def test_role_table_and_catalog_names_resolve():
    subs = G.subclasses()
    assert len(subs) == 48 and len(G.builds()) == 98      # 94 + four Blade warlocks (BT3)
    t = G.data().t
    cat = G.data().spells
    feats_ok = import_character.KNOWN_FEATS
    for key, sc in subs.items():
        cls = key.split(".")[0]
        enum_names = getattr(rpg, {"Barbarian": "BarbianSubclass", "Druid": "DruidCircle",
                                   "Paladin": "PaladinOath", "Bard": "BardCollege"}
                             .get(cls, f"{cls}Subclass")).__members__
        assert sc["enum"] in enum_names, key
        sigs = sc.get("signatures") or {}
        bands = sigs.get("spells", {})
        assert isinstance(bands, dict), f"{key}: signatures.spells is a band map (6b.1, K2)"
        for name in sigs.get("cantrips", []):
            assert cat.get(name, {}).get("level") == 0, f"{key}: cantrip {name!r}"
        for band, names in bands.items():
            for name in names:
                assert name in cat, f"{key}: band {band} spell {name!r} unknown"
                assert cat[name]["level"] > 0, f"{key}: band {band} {name!r} is a cantrip"
    for (key, role) in G.builds():
        b = G.resolved_build(key, role)
        assert f"{key.split('.')[0]}.{role}" in t["builds"]
        for w in (b.get("weapons") or {}).values():
            assert w in G.data().weapons, f"{key}/{role}: weapon {w!r}"
        for f in (b.get("origin_feat"), b.get("feat"), b.get("style")):
            assert f is None or f in feats_ok, f"{key}/{role}: feat {f!r}"
        for n in b.get("cantrips", []):
            assert cat.get(n, {}).get("level") == 0, f"{key}/{role}: cantrip {n!r}"
        for lv, names in (b.get("spells") or {}).items():
            for n in names:
                assert n in cat and cat[n]["level"] == int(lv), f"{key}/{role}: {n!r} at {lv}"
    print("✅ test_role_table_and_catalog_names_resolve passed")


def test_ability_scores_hp_and_asis():
    pc = G.build_pc("Fighter.Champion", "ST", 1)
    s = pc["stats"]
    assert sorted((s[a] for a in G.ABILITIES), reverse=True) == list(G.SCORES)
    assert (s["str"], s["con"], s["dex"]) == (17, 16, 14)
    assert s["hp_max"] == 10 + 3 and s["feats"] == ["Savage Attacker", "Great Weapon Fighting"]
    hi = G.build_pc("Fighter.Champion", "ST", 20)["stats"]
    # Fighter ASIs at 4 6 8 12 14 16 (19 ignored): the feat, then 10 points: STR 17→20,
    # CON 16→20, DEX 14→17.
    assert hi["feats"][-1] == "Great Weapon Master"
    assert hi["str"] == 20 and hi["con"] == 20 and hi["dex"] == 17
    assert hi["num_attacks"] == 4 and hi["prof_bonus"] == 6
    tough = G.build_pc("Barbarian.WildHeart", "DEF", 10)["stats"]
    con = (tough["con"] - 10) // 2
    assert tough["hp_max"] == 12 + con + 9 * (7 + con) + 2 * 10
    print("✅ test_ability_scores_hp_and_asis passed")


# ── In the engine ────────────────────────────────────────────────────────────
def _expected_ac(rec, b, eng_stats) -> int | None:
    """The AC B7 promises, or None where the engine's Unarmored Defense decides."""
    cls, lv = rec["agent_class"], rec["agent_char_level"]
    dex = (rec["stats"]["dex"] - 10) // 2
    armor = b["armor"]
    shield = 2 if (b.get("weapons") or {}).get("off_hand") == "Shield" else 0
    if armor == "unarmored" or cls in ("Barbarian", "Monk"):
        return None
    if cls == "Sorcerer" and rec["agent_sorcerer_subclass"] == "Draconic" and lv >= 3:
        return None
    if cls == "Warlock" and 5 in rec.get("agent_eldritch_invocations", []):
        return 13 + dex + shield
    defense = 1 if "Defense" in rec["stats"]["feats"] else 0
    ac = {"heavy": 16 if lv < 9 else 18, "medium": (14 if lv < 5 else 15) + min(dex, 2),
          "light": 12 + dex, "mage": 13 + dex}[armor]
    return ac + shield + (defense if armor != "mage" else 0)


def test_every_build_loads_at_each_tier():
    ar = arena.arena()
    for lv in LEVELS:
        recs = []
        for i, (key, role) in enumerate(G.builds()):
            r = G.build_pc(key, role, lv, name=f"{key}/{role}")
            r["col"], r["row"] = i % 12, i // 12
            recs.append(r)
        bm, eng = ar.load_board("gui/TestGrid12x12.png", None, 1)
        ar.load_agents(recs)
        for i, r in enumerate(recs):
            key, role = r["pc_build"]["subclass"], r["pc_build"]["role"]
            st = eng.get_agent_stats(bm, i)
            assert st.character_class.name == r["agent_class"] and st.char_level == lv, r["name"]
            # The engine adds Draconic Resilience (+1 HP per level from 3) when it loads the PC.
            resil = lv if key == "Sorcerer.Draconic" and lv >= 3 else 0
            assert st.hp_max == r["stats"]["hp_max"] + resil, (r["name"], lv, st.hp_max)
            names = {sp.name for sp in eng.get_agent_spells(bm, i)}
            missing = set(r["spell_indices"]) - names
            assert not missing, f"{r['name']} L{lv}: spells not loaded {missing}"
            want = _expected_ac(r, G.resolved_build(key, role), st)
            if want is not None:
                assert eng.calculate_ac(bm, i) == want, (r["name"], lv, eng.calculate_ac(bm, i), want)
            caster = G.data().t["classes"][r["agent_class"]].get("caster")
            if G.subclasses()[key].get("third_caster"):
                caster = "third"
            top = G.max_spell_level(caster, lv)
            if top and lv >= 5:
                assert st.spell_slots_max[top - 1] > 0, f"{r['name']} L{lv}: no level-{top} slot"
                assert all(st.spell_slots_max[k] == 0 for k in range(top, 9)) or caster == "pact", r["name"]
            for n in r["spell_indices"]:
                lvl = G.data().spells[n]["level"]
                assert lvl <= max(top, 0), f"{r['name']} L{lv}: {n} above level {top}"
    print(f"✅ test_every_build_loads_at_each_tier passed ({len(G.builds())} builds × {len(LEVELS)})")


def test_signatures_are_prepared_first():
    light = G.build_pc("Cleric.LightDomain", "MT", 5)
    # 6b.1 (K2): every band reached, highest first; the current band is band_spells.
    assert light["signature_spells"][:4] == ["Fireball", "Spirit Guardians", "Guiding Bolt",
                                             "Scorching Ray"], light["signature_spells"]
    assert light["band_spells"] == ["Fireball", "Spirit Guardians"]
    assert "Radiance of the Dawn" in light["signature_features"]
    assert "Fireball" in light["spell_indices"]
    low = G.build_pc("Cleric.LightDomain", "MT", 3)          # Fireball needs 3rd-level slots
    assert "Fireball" not in low["spell_indices"] and "Fireball" not in low["signature_spells"]
    abj = G.build_pc("Wizard.Abjurer", "DEF", 1)
    assert "Blade Ward" in abj["spell_indices"] and "Shield" in abj["spell_indices"]
    print("✅ test_signatures_are_prepared_first passed")


def test_band_spells_are_the_current_band_and_prepared():
    """6b.1 (K2): band_spells is the highest band reached, and every one of them is castable
    (prepared, or a Warlock's granted Mystic Arcanum from 11)."""
    evo = G.build_pc("Wizard.Evoker", "MT", 17)
    assert evo["band_spells"] == ["Meteor Swarm", "Power Word Kill"]
    assert G.build_pc("Wizard.Evoker", "MT", 16)["band_spells"] == ["Incendiary Cloud", "Sunburst"]
    assert G.build_pc("Wizard.Abjurer", "DEF", 5)["band_spells"] == ["Hypnotic Pattern", "Counterspell"]
    assert G.build_pc("Cleric.LifeDomain", "SUP", 16)["band_spells"] == ["Power Word Fortify"]
    ek = G.build_pc("Fighter.EldritchKnight", "DEF", 2)
    assert ek["band_spells"] == []
    fiend = G.build_pc("Warlock.Fiend", "MT", 13)
    granted = {g["unlock_level"]: g["name"] for g in fiend["stats"]["granted_spells"]}
    assert fiend["band_spells"] == [granted[13]] and granted[13] in ("Forcecage", "Power Word Pain")
    assert G.build_pc("Warlock.Fiend", "MT", 9)["band_spells"] == ["Hold Monster"]
    for key, role in G.builds():
        for lv in (1, 5, 9, 13, 17, 20):
            r = G.build_pc(key, role, lv)
            have = set(r["spell_indices"]) | {g["name"] for g in r["stats"].get("granted_spells", [])}
            missing = [n for n in r["band_spells"] if n not in have]
            assert not missing, (key, role, lv, missing)
    print("✅ test_band_spells_are_the_current_band_and_prepared passed")


# ── Parties ──────────────────────────────────────────────────────────────────
def test_party_is_a_function_of_the_seed():
    a, ma = G.generate_party(7)
    b, mb = G.generate_party(7)
    assert a == b and ma == mb and len(a) == G.PARTY_SIZE
    assert len({p["pc_build"]["subclass"] for p in a}) == G.PARTY_SIZE
    assert len({p["agent_char_level"] for p in a}) == 1
    assert G.generate_party(8) != (a, ma)
    print("✅ test_party_is_a_function_of_the_seed passed")


def test_composition_proportions():
    n = 4000
    kinds, tiers, split = Counter(), Counter(), Counter()
    for seed in range(n):
        _, m = G.generate_party(seed)
        kinds[m["template"].split(":")[0]] += 1
        tiers[next(k for k, (lo, hi) in enumerate(G.TIERS) if lo <= m["level"] <= hi)] += 1
        for key, role in zip(m["builds"], m["roles"]):
            sc = G.subclasses()[key]
            split["primary" if sc["primary"] == role else "secondary"] += 1
    for kind, w in G.TEMPLATE_WEIGHTS:
        assert abs(kinds[kind] / n - w) < 0.03, (kind, kinds[kind] / n)
    for k in range(4):
        assert abs(tiers[k] / n - 0.25) < 0.03, (k, tiers[k] / n)
    share = split["primary"] / sum(split.values())
    # 3:1 per slot, shaped by how many subclasses list each role as primary vs secondary.
    assert 0.6 < share < 0.9, share
    print(f"✅ test_composition_proportions passed (primary share {share:.2f})")


def test_arena_draws_generated_parties_eighty_percent():
    rng = random.Random(3)
    pool = arena.default_party_sources()
    draws = Counter(arena.pick_party_source(rng, pool) for _ in range(10000))
    assert abs(draws[arena.GENERATED] / 10000 - arena.GENERATED_SHARE) < 0.02
    only = ["maps/TestDNDMap_agents.json"]
    assert arena.pick_party_source(random.Random(1), only) == only[0]
    print("✅ test_arena_draws_generated_parties_eighty_percent passed")


SCRIPT_KEYS = {"spell", "kind", "turn1", "concentrating", "min_enemies", "adjacent_enemy",
               "target_hp_below", "target_down", "min_hurt_allies", "upcast", "target",
               # BT4
               "spells", "pick", "chance", "min_level", "max_level", "drop_concentration",
               "target_hp_below_abs"}


def test_every_subclass_has_a_valid_script():
    """C2: a Turn script per subclass, each step naming a known spell (or feature) or macro kind."""
    scripts = G.data().t["scripts"]
    cat = G.data().spells
    blades = {f"{k}.{G.BLADE}" for k, sc in G.subclasses().items() if sc.get("blade")}
    assert set(scripts) == set(G.subclasses()) | blades, set(scripts) ^ (set(G.subclasses()) | blades)
    kinds = set(rpg.NpcMacroKind.__members__)
    for key, steps in scripts.items():
        assert steps, key
        for st in steps:
            assert set(st) <= SCRIPT_KEYS, (key, st)
            assert "spell" in st or "spells" in st or "kind" in st, (key, st)
            for name in ([st["spell"]] if "spell" in st else []) + st.get("spells", []):
                assert name in cat or name in _features(), (key, name)
            for name in st.get("drop_concentration", []):
                assert cat[name]["requires_concentration"], (key, name)
            assert st.get("pick") in (None, "random") and ("pick" not in st or "spells" in st), (key, st)
            assert 0 < float(st.get("chance", 1)) <= 1, (key, st)
            assert int(st.get("min_level", 1)) <= int(st.get("max_level", 20)), (key, st)
            if "kind" in st:
                assert st["kind"] in kinds, (key, st["kind"])
            assert st.get("upcast") in (None, "max"), (key, st)
            assert st.get("target") in (None, "self", "strongest_ally", "toughest", "nearest"), (key, st)
    rec = G.build_pc("Bard.Lore", "CC", 9)
    assert rec["pc_script"] == scripts["Bard.Lore"]
    assert "Scorching Ray" not in G.subclasses()["Warlock.Fiend"]["signatures"]["spells"]
    print("✅ test_every_subclass_has_a_valid_script passed")


class _NS:
    def __init__(self, **kw):
        self.__dict__.update(kw)


def _fake(conc=False, level=5, holding="Hold Person", rolls=None):
    """A caster (0) with Hold Person (0, concentration), Healing Word (1) and Fire Bolt (2), an ally
    (1) at a third of its HP and two enemies (2, 3)."""
    cell = lambda c, r: _NS(col=c, row=r)
    sp = [_NS(name="Hold Person", requires_concentration=True, geometry=rpg.SpellGeometry.Multiple),
          _NS(name="Healing Word", requires_concentration=False, geometry=rpg.SpellGeometry.Single),
          _NS(name="Fire Bolt", requires_concentration=False, geometry=rpg.SpellGeometry.Single)]

    def ag(i, fac, hp, mx, c):
        return _NS(origin=cell(c, 0), size=1, faction=fac, removed_from_play=False, spells=sp,
                   conditions=_NS(dead=False, unconscious=False, concentrating=conc and i == 0,
                                  concentrating_on=holding if conc and i == 0 else ""),
                   stats=_NS(hp_cur=hp, hp_max=mx, num_attacks=1, total_level=lambda: level))
    agents = [ag(0, 2, 20, 20, 0), ag(1, 2, 10, 30, 1), ag(2, 1, 9, 9, 5), ag(3, 1, 9, 9, 3)]
    K = rpg.NpcMacroKind

    def act(kind, tgt, si, slot=0):
        return _NS(kind=kind, target_agent=tgt, spell_idx=si, legal=True, slot_level=slot,
                   target_cell=agents[tgt].origin)
    actions = [act(K.Attack, 2, -1), act(K.Attack, 3, -1),
               act(K.Control, 2, 0), act(K.Control, 2, 0, 4), act(K.Control, 3, 0), act(K.Control, 3, 0, 4),
               act(K.Heal, 0, 1), act(K.Heal, 1, 1),
               act(K.Blast, 2, 2), act(K.Blast, 3, 2)]
    bm = _NS(placed_agents=agents)
    want = _NS(kind=K.Attack, target_agent=2, spell_idx=-1, slot_level=0,
               target_cell=agents[2].origin)
    queue = list(rolls or [])
    drawn = []

    def roll(sides, mod=0):
        v = queue.pop(0) if queue else 1
        drawn.append((sides, v))
        return v
    eng = _NS(npc_heuristic_macro_action=lambda bm_, i: want, roll=roll, drawn=drawn,
              record_open_roll=lambda kind, roller, target=-1, label="": -1,
              record_close_roll=lambda rid: None)
    return eng, bm, actions


def _pick(script, round_num=1, conc=False, **kw):
    eng, bm, actions = _fake(conc, **kw)
    rank = arena.script_policy(eng, bm, {0: script}, round_of=lambda: round_num)
    return rank(0, None, actions), actions


def test_script_steps_and_conditions():
    """C8: the first step whose conditions hold and that has a legal candidate is taken."""
    (i,), acts = _pick([{"spell": "Hold Person", "upcast": "max"}])
    assert acts[i].slot_level == 4 and acts[i].target_agent == 3, "upcast twin, nearest enemy"
    (i,), acts = _pick([{"spell": "Hold Person"}])
    assert acts[i].slot_level == 0, "no upcast asked: the lowest slot"
    (i,), acts = _pick([{"spell": "Hold Person"}, {"kind": "Blast"}], conc=True)
    assert acts[i].kind == rpg.NpcMacroKind.Blast, "no concentration spell while concentrating"
    (i,), acts = _pick([{"kind": "Blast", "concentrating": True}, {"spell": "Healing Word",
                        "target_hp_below": 0.5}])
    assert acts[i].kind == rpg.NpcMacroKind.Heal and acts[i].target_agent == 1, "ally below half"
    (i,), acts = _pick([{"spell": "Fire Bolt", "turn1": True}, {"kind": "Attack"}], round_num=1)
    assert acts[i].kind == rpg.NpcMacroKind.Attack and acts[i].target_agent == 2, \
        "turn1 skipped after round 0; Attack takes Level 4's own target"
    (i,), acts = _pick([{"spell": "Fire Bolt", "turn1": True}], round_num=0)
    assert acts[i].kind == rpg.NpcMacroKind.Blast
    (i,), acts = _pick([{"spell": "Fire Bolt", "adjacent_enemy": True}, {"spell": "Fire Bolt",
                        "target": "toughest"}])
    assert acts[i].kind == rpg.NpcMacroKind.Blast, "no enemy adjacent: the next step"
    (i,), acts = _pick([{"spell": "Healing Word", "target_down": True}])
    assert acts[i].kind == rpg.NpcMacroKind.Attack, "no step matches: Level 4's own choice"
    print("✅ test_script_steps_and_conditions passed")


def test_script_bt4_conditions():
    """BT4: level bands, seeded chance draws kept for the turn, a random pick among the castable
    spells, a concentration spell over a named one, and an absolute HP ceiling on the target."""
    K = rpg.NpcMacroKind
    blast = [{"spell": "Fire Bolt", "min_level": 9}, {"kind": "Blast", "max_level": 4}, {"kind": "Attack"}]
    (i,), acts = _pick(blast, level=5)
    assert acts[i].kind == K.Attack, "level 5 is outside both bands"
    (i,), acts = _pick(blast, level=9)
    assert acts[i].kind == K.Blast
    # chance: a d100 at or under 100p takes the step, over it falls through.
    step = [{"kind": "Blast", "chance": 0.8}, {"kind": "Attack"}]
    (i,), acts = _pick(step, rolls=[80])
    assert acts[i].kind == K.Blast
    (i,), acts = _pick(step, rolls=[81])
    assert acts[i].kind == K.Attack
    # The draw is made once a turn: a second decision in the same round sees the same outcome.
    eng, bm, actions = _fake(rolls=[95, 10])
    rnd = {"r": 1}
    rank = arena.script_policy(eng, bm, {0: step}, round_of=lambda: rnd["r"])
    assert actions[rank(0, None, actions)[0]].kind == K.Attack
    assert actions[rank(0, None, actions)[0]].kind == K.Attack and len(eng.drawn) == 1
    rnd["r"] = 2
    assert actions[rank(0, None, actions)[0]].kind == K.Blast and len(eng.drawn) == 2
    # pick: random, uniform among the castable names (sorted), then that spell's candidates.
    rand = [{"spells": ["Hold Person", "Fire Bolt", "Shield"], "pick": "random"}]
    (i,), acts = _pick(rand, rolls=[1])
    assert acts[i].kind == K.Blast, "Fire Bolt sorts first; Shield is not castable"
    (i,), acts = _pick(rand, rolls=[2])
    assert acts[i].kind == K.Control
    eng, bm, actions = _fake(rolls=[2])
    arena.script_policy(eng, bm, {0: rand})(0, None, actions)
    assert eng.drawn == [(2, 2)], "a die the size of the castable pool"
    # drop_concentration: only over the spell it names.
    hold = [{"spell": "Hold Person", "drop_concentration": ["Hex"]}, {"kind": "Attack"}]
    (i,), acts = _pick(hold, conc=True, holding="Hex")
    assert acts[i].kind == K.Control
    (i,), acts = _pick(hold, conc=True, holding="Hold Person")
    assert acts[i].kind == K.Attack
    # target_hp_below_abs: enemies at 9 HP; the ally (10) and caster (20) are not.
    (i,), acts = _pick([{"kind": "Blast", "target_hp_below_abs": 10}, {"kind": "Attack"}])
    assert acts[i].kind == K.Blast
    (i,), acts = _pick([{"kind": "Blast", "target_hp_below_abs": 9}, {"kind": "Attack"}])
    assert acts[i].kind == K.Attack
    print("✅ test_script_bt4_conditions passed")


def _generated_scenario_with_scripts():
    for k in range(200):
        sc = arena.scenario_for_split(11, k, "any")
        if sc.meta.get("generated_party") and any(
                any("spell" in st for st in a.get("pc_script", [])) for a in sc.agents):
            return sc
    raise AssertionError("no generated scenario with a spell script in 200 draws")


def test_script_pcs_play_their_scripts():
    sc = _generated_scenario_with_scripts()
    out = arena.run_episode(sc, 5, "level4", "Heuristic")
    assert out["pc_policy"] == "level4+script"
    bm = arena.arena().app.bm
    for i, a in enumerate(sc.agents):
        if int(a.get("faction", 0)) != arena.PC_FACTION:
            continue
        want = arena.PC_POLICY_LEVEL if a.get("pc_script") else arena.PC_HEURISTIC_LEVEL
        assert bm.get_agent_npc_automation_difficulty(i) == want, a["name"]

    # The same policy, watched: a first step with no conditions and a legal match is always taken.
    seen = {"first": 0, "missed": 0}

    def factory(eng, bm_, seed):
        scripts = {i: a["pc_script"] for i, a in enumerate(sc.agents)
                   if int(a.get("faction", 0)) == arena.PC_FACTION and a.get("pc_script")}
        inner = arena.script_policy(eng, bm_, scripts)

        def rank(idx, archetype, actions):
            out_ = inner(idx, archetype, actions)
            step = (scripts.get(idx) or [{}])[0]
            if set(step) - {"spell", "kind", "upcast"}:
                return out_
            me = bm_.placed_agents[idx]
            sp = me.spells
            kind = getattr(rpg.NpcMacroKind, step.get("kind", ""), None)

            def fits(a):
                si = a.spell_idx
                s_ = sp[si] if 0 <= si < len(sp) else None
                return (a.legal and (kind is None or a.kind == kind)
                        and ("spell" not in step or (s_ is not None and s_.name == step["spell"]))
                        and not (s_ is not None and me.conditions.concentrating
                                 and s_.requires_concentration)
                        and (s_ is None or s_.geometry in (rpg.SpellGeometry.Single,
                                                           rpg.SpellGeometry.Multiple)
                             or eng.npc_area_net_enemies(bm_, s_, idx, a.target_cell) >= 1))
            if any(fits(a) for a in actions):
                seen["first" if out_ and fits(actions[out_[0]]) else "missed"] += 1
            return out_
        return rank
    for seed in range(4):
        arena.run_episode(sc, seed, "level4", "SelfPlay", pc_policy_factory=factory)
    assert seen["first"] > 0 and seen["missed"] == 0, seen
    print(f"✅ test_script_pcs_play_their_scripts passed ({seen['first']} first-step picks)")


# ── Pact of the Blade (BT3) ─────────────────────────────────────────────────
BLADE_LEVELS = (1, 2, 5, 7, 9, 11, 12, 13, 15, 17)
BLADE_INVOCATIONS = ((1, [13]), (2, [13, 4]), (5, [13, 4, 14, 15]), (9, [13, 4, 14, 15, 16]),
                     (12, [13, 4, 14, 15, 16, 17]), (15, [13, 4, 14, 15, 16, 17, 7]))
ARCANUM = {6: 11, 7: 13, 8: 15, 9: 17}


def test_blade_warlock_builds():
    """D1–D4, D10: each patron's Blade build has the invocations by band, a bonded Greataxe,
    Leather, the band spells on the sheet and the band arcanum, and loads in the engine."""
    patrons = [k for k, sc in G.subclasses().items() if sc.get("blade")]
    assert sorted(patrons) == ["Warlock.Archfey", "Warlock.Celestial", "Warlock.Fiend",
                               "Warlock.GreatOldOne"], patrons
    cat = G.data().spells
    ar = arena.arena()
    recs = []
    for key in patrons:
        for lv in BLADE_LEVELS:
            r = G.build_pc(key, G.BLADE, lv, name=f"{key}/BLADE/{lv}")
            r["col"], r["row"] = len(recs) % 12, len(recs) // 12
            recs.append(r)
    bm, eng = ar.load_board("gui/TestGrid12x12.png", None, 1)
    ar.load_agents(recs)
    for i, r in enumerate(recs):
        key, lv, s = r["pc_build"]["subclass"], r["agent_char_level"], r["stats"]
        assert r["pc_build"]["role"] == G.BLADE
        # D10 ability order, Leather (12 + DEX), the Greataxe as the bonded pact weapon (D4).
        assert [k for k, _ in sorted(((a, s[a]) for a in G.ABILITIES), key=lambda x: -x[1])][:3] \
            == ["cha", "dex", "con"], r["name"]
        assert r["weapons"]["main_hand"]["name"].startswith("Greataxe"), r["name"]
        assert r["weapons"]["main_hand"]["pact_weapon"] is True and r["weapons"]["off_hand"] == "Unarmed"
        w = eng.get_agent_weapons(bm, i)[0]
        assert w.name.startswith("Greataxe") and w.pact_weapon, (r["name"], w.name)
        assert eng.calculate_ac(bm, i) == 12 + (s["dex"] - 10) // 2, r["name"]
        # Invocations by band, never more than the Warlock knows.
        want_inv = [c for at, c in BLADE_INVOCATIONS if at <= lv][-1]
        assert r["agent_eldritch_invocations"] == want_inv, (r["name"], r["agent_eldritch_invocations"])
        st = eng.get_agent_stats(bm, i)
        assert all(st.has_invocation(c) for c in want_inv), r["name"]
        # Every band at or below the level: spells on the sheet, 6th+ as the arcanum.
        top = G.max_spell_level("pact", lv)
        bands = G.subclasses()[key]["blade"]["bands"]
        due = [n for b, names in bands.items() if int(b) <= lv for n in names]
        sheet = {sp.name for sp in eng.get_agent_spells(bm, i)}
        arcanum = {g["name"] for g in s.get("granted_spells", [])}
        for n in due:
            if n not in cat:
                assert n in r["signature_features"], (r["name"], n)
            elif cat[n]["level"] >= 6:
                assert n in arcanum and lv >= ARCANUM[cat[n]["level"]], (r["name"], n)
            elif cat[n]["level"] <= top:
                assert n in r["spell_indices"] and n in sheet, (r["name"], n)
                assert n in r["signature_spells"], (r["name"], n)
        assert len(arcanum) == sum(1 for u in ARCANUM.values() if lv >= u), (r["name"], arcanum)
        assert r["pc_script"] == G.data().t["scripts"][f"{key}.{G.BLADE}"]
    # Great Old One from 7 knows Summon Aberration, so Create Thrall can fire at 14 (D7).
    goo = {r["agent_char_level"]: r for r in recs if r["pc_build"]["subclass"] == "Warlock.GreatOldOne"}
    assert all(("Summon Aberration" in goo[lv]["spell_indices"]) == (lv >= 7) for lv in goo)
    assert "Create Thrall" in goo[13]["signature_features"]
    assert "Summon Fiend" in {g["name"] for g in
                              G.build_pc("Warlock.Fiend", G.BLADE, 11)["stats"]["granted_spells"]}
    print(f"✅ test_blade_warlock_builds passed ({len(recs)} builds)")


def test_blade_summons():
    """D7: a Great Old One Blade warlock casts Summon Aberration from 7, taking Concentration and
    ending Hex; a non-Blade one waits for 14. D5 level 13: a Fiend Blade casts Summon Fiend with
    its Mystic Arcanum use, once. Neither is cast over a concentration spell other than Hex."""
    import app_summons
    ar = arena.arena()
    recs = [G.build_pc("Warlock.GreatOldOne", G.BLADE, 7, name="goo7"),
            G.build_pc("Warlock.GreatOldOne", "CC", 7, name="goo7cc"),
            G.build_pc("Warlock.Fiend", G.BLADE, 13, name="fiend13"),
            G.build_pc("Warlock.Fiend", G.BLADE, 12, name="fiend12"),
            G.build_pc("Fighter.Champion", "ST", 5, name="foe")]
    for k, r in enumerate(recs):
        r["col"], r["row"] = 2 + 2 * k, 5
    recs[-1]["faction"] = arena.NPC_FACTION
    bm, eng = ar.load_board("gui/TestGrid12x12.png", None, 1)
    ar.load_agents(recs)
    app = ar.app
    goo, goo_cc, fiend, fiend12, foe = range(5)

    def conc(i, name):
        c = eng.get_agent_conditions(bm, i)
        c.concentrating, c.concentrating_on = bool(name), name
        eng.set_agent_conditions(bm, i, c)

    conc(goo, "Hold Monster")
    assert app_summons.auto_summon(app, goo) == -1, "not over Hold Monster"
    conc(goo, "Hex")
    st = eng.get_agent_stats(bm, goo)
    psl = st.pact_slot_level()
    left = st.spell_slots_remaining[psl - 1]
    new = app_summons.auto_summon(app, goo)
    assert new >= 0 and bm.placed_agents[new].summon_spell == "Summon Aberration"
    c = eng.get_agent_conditions(bm, goo)
    assert c.concentrating and c.concentrating_on == "Summon Aberration", "Hex ends (D11)"
    assert eng.get_agent_stats(bm, goo).spell_slots_remaining[psl - 1] == left - 1
    assert app_summons.auto_summon(app, goo) == -1, "one Aberration at a time"
    assert app_summons.auto_summon_aberration(app, goo_cc) == -1, "no Blade: Create Thrall at 14"
    assert app_summons.auto_summon(app, fiend12) == -1, "Summon Fiend at 13"
    conc(fiend, "Hex")
    new = app_summons.auto_summon(app, fiend)
    assert new >= 0 and bm.placed_agents[new].summon_spell == "Summon Fiend"
    st = eng.get_agent_stats(bm, fiend)
    assert st.granted_free_left("Summon Fiend") == 0, "the arcanum use is spent"
    assert eng.get_agent_conditions(bm, fiend).concentrating_on == "Summon Fiend"
    bm.set_agent_removed_from_play(new, True)
    conc(fiend, "")
    assert app_summons.auto_summon(app, fiend) == -1, "no arcanum use left"
    print("✅ test_blade_summons passed")


def test_one_warlock_in_three_is_blade():
    """D9: one generated Warlock in three is a Blade; the Blade draw is its own stream, so a
    seed's slots, subclasses and level do not depend on it."""
    n_lock = n_blade = 0
    for seed in range(3000):
        party, meta = G.generate_party(seed)
        for p, slot in zip(party, meta["roles"]):
            if p["agent_class"] != "Warlock":
                assert p["pc_build"]["role"] == slot
                continue
            n_lock += 1
            if p["pc_build"]["role"] == G.BLADE:
                n_blade += 1
                assert 13 in p["agent_eldritch_invocations"]
            else:
                assert p["pc_build"]["role"] == slot
    share = n_blade / n_lock
    assert abs(share - G.BLADE_SHARE) < 0.04, (share, n_lock)
    print(f"✅ test_one_warlock_in_three_is_blade passed ({n_blade}/{n_lock} = {share:.2f})")


if __name__ == "__main__":
    try:
        test_role_table_and_catalog_names_resolve()
        test_ability_scores_hp_and_asis()
        test_every_build_loads_at_each_tier()
        test_signatures_are_prepared_first()
        test_band_spells_are_the_current_band_and_prepared()
        test_party_is_a_function_of_the_seed()
        test_composition_proportions()
        test_arena_draws_generated_parties_eighty_percent()
        test_every_subclass_has_a_valid_script()
        test_script_steps_and_conditions()
        test_script_bt4_conditions()
        test_script_pcs_play_their_scripts()
        test_blade_warlock_builds()
        test_blade_summons()
        test_one_warlock_in_three_is_blade()
    finally:
        arena.arena().close()
    print("\nAll party generator tests passed! 🎉")
