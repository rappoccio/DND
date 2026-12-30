#!/usr/bin/env python3
"""Layer 2 drift check: forecast_turn against the real turn, histogrammed (WIN_PROB_PLAN W3b).

For each scene: the forecast of one creature's turn, then N real turns on seeded copies of the same
board (run_npc_turn, reactions declined). It compares, per creature the turn touches:
  * the HP after the turn (the forecast PMF against the observed histogram, with its TV distance);
  * P(drops), P(concentration ends), and P(each condition the turn applies);
and, for the actor, the resources the forecast says it spends (printed; their names differ).

Outputs, per scene, in --out (default drift_out/, gitignored):
  <scene>.json   every number: forecast, observed counts, pulls
  <scene>.png    HP-after histogram + the probabilities, observed vs forecast, ±1σ
  summary.png    the pull (forecast − observed) / σ of every probability, every scene
  summary.txt    the same as text

Container only:
  docker run --rm -v "$HOME":/home/user rpg_map \\
    -c "cd /home/user/Claude/DND && python3 tools/forecast_drift.py run --n 4000"
  python3 tools/forecast_drift.py list                 # the scenes
  python3 tools/forecast_drift.py run bm monk --n 20000 --seed 7
  python3 tools/forecast_drift.py plot drift_out/*.json  # re-plot saved results

Conditions are observed only on a creature still up at the end of the turn (a downed creature is
Prone anyway), while the forecast counts a condition when it lands; scenes keep the foes tough so
the two agree. Trial k uses engine seed `seed + 7919 k`: consecutive seeds correlate.
"""
import argparse
import json
import math
import os
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

CONDITIONS = ("prone", "stunned", "stun_saved", "frightened", "pushed", "banished", "goaded",
              "distracted", "disarmed", "hamstrung", "staggered", "sundered", "legendary_resistance",
              "paralyzed", "restrained", "charmed", "blinded")


def _engine():
    sys.path.insert(0, os.path.join(ROOT, "tests"))
    sys.path.insert(0, os.path.join(ROOT, "gui"))
    os.chdir(os.path.join(ROOT, "gui"))
    import gui_driver  # noqa: F401  (dummy SDL drivers)
    import rpg_battle_map
    return rpg_battle_map


# ─────────────────────────────────────────────────────────────────────────────
#  Scenes: name → (description, builder). A builder returns (board, actor, foes, after_begin).
# ─────────────────────────────────────────────────────────────────────────────

def _duel(rpg, level, cls, foe_hp=(8, 8), ac=14, num_attacks=None, ally=False, foe_cells=None, **sub):
    from test_npc_buffs import Board
    C = rpg.CharacterClass
    b = Board()
    me = b.add("Hero", 5, 5, faction=1, hp=80)
    cells = foe_cells or [(6, 4 + i) for i in range(len(foe_hp))]
    foes = [b.add(f"Foe{i}", cells[i][0], cells[i][1], faction=2, hp=h) for i, h in enumerate(foe_hp)]
    if ally:
        b.add("Ally", 7, 4, faction=1, hp=40)
    for j in foes:
        b.edit(j, base_ac=ac)
    s = b.stats(me)
    if cls is not None:
        s.character_class = cls
        s.char_level = level
        for k, v in sub.items():
            setattr(s, k, v)
        s.initialize_class_resources(cls, level)
    s.str = 16
    s.dex = 16
    s.speed_walk = 30
    s.num_attacks = num_attacks or (2 if level >= 5 and cls in (C.Fighter, C.Paladin, C.Barbarian) else 1)
    b.eng.set_agent_stats(b.bm, me, s)
    b.arm_melee(me)
    b.automate(me)
    return b, me, foes


def _shield(rpg, b, me):
    s = b.stats(me)
    s.add_feat("Shield Master")
    b.eng.set_agent_stats(b.bm, me, s)
    w = b.eng.get_agent_weapons(b.bm, me)
    sh = rpg.Weapon()
    sh.name, sh.type, sh.is_shield, sh.ac_bonus = "Shield", rpg.WeaponType.Melee, True, 2
    w[1] = sh
    b.eng.set_agent_weapons(b.bm, me, w)


def _no_bonus_action(me):
    def hook(eng, bm):
        s = eng.get_agent_stats(bm, me)
        s.bonus_actions_remaining = 0
        eng.set_agent_stats(bm, me, s)
    return hook


def _scene_plain(rpg):
    b, me, foes = _duel(rpg, 1, None, foe_hp=(5, 5), num_attacks=3)
    return b, me, foes, None


def _scene_fighter(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(12, 12))
    return b, me, foes, None


def _scene_paladin(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Paladin, foe_hp=(30, 30))
    s = b.stats(me)
    s.spell_slots_remaining = [2, 1] + [0] * 7
    b.eng.set_agent_stats(b.bm, me, s)
    return b, me, foes, None


def _scene_rogue(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Rogue, foe_hp=(12, 12), ally=True)
    w = b.eng.get_agent_weapons(b.bm, me)
    w[0].finesse = True
    b.eng.set_agent_weapons(b.bm, me, w)
    return b, me, foes, None


def _scene_bm(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(25, 25), ac=17,
                        fighter_subclass=rpg.FighterSubclass.BattleMaster)
    return b, me, foes, None


def _scene_bm_maneuvers(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(60, 60), ac=14,
                        fighter_subclass=rpg.FighterSubclass.BattleMaster)
    return b, me, foes, None


def _scene_stepin(rpg):
    b, me, foes = _duel(rpg, 1, None, foe_hp=(5, 9), num_attacks=3, foe_cells=[(6, 5), (9, 5)])
    return b, me, foes, None


def _scene_hb(rpg):
    b, me, foes = _duel(rpg, 3, rpg.CharacterClass.Ranger, foe_hp=(20, 20),
                        ranger_subclass=rpg.RangerSubclass.Hunter, hunter_prey=rpg.HunterPrey.HordeBreaker)
    return b, me, foes, None


def _scene_haste(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(12, 12))
    b.edit(me, haste_action_available=True)
    return b, me, foes, None


def _scene_vex(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(40, 40), ac=18)
    b.edit(me, weapon_mastery=1)
    w = b.eng.get_agent_weapons(b.bm, me)
    w[0].mastery = rpg.WeaponMastery.Vex
    b.eng.set_agent_weapons(b.bm, me, w)
    return b, me, foes, None


def _raging(level, foe_hp, **sub):
    def build(rpg):
        b, me, foes = _duel(rpg, level, rpg.CharacterClass.Barbarian, foe_hp=foe_hp, ac=12, **sub)
        b.eng.activate_rage(b.bm, me)
        return b, me, foes, None
    return build


def _scene_conc(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(40, 40))
    c = b.eng.get_agent_conditions(b.bm, foes[0])
    c.concentrating = True
    b.eng.set_agent_conditions(b.bm, foes[0], c)
    return b, me, foes, None


def _scene_monk(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Monk, foe_hp=(60, 60), ac=12, num_attacks=2,
                        monk_subclass=rpg.MonkSubclass.WarriorOfTheOpenHand)
    return b, me, foes, _no_bonus_action(me)


def _scene_shield(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(60, 60), ac=12)
    _shield(rpg, b, me)
    return b, me, foes, None


def _scene_legendary(rpg):
    b, me, foes = _duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(60, 60), ac=12)
    _shield(rpg, b, me)
    b.edit(foes[0], legendary_resistance_current=1, legendary_resistance_max=1)
    return b, me, foes, None


def _scene_warlock(rpg):
    from test_npc_warlock_blade import _blade
    b, me, t, _ = _blade(14, rpg.WarlockSubclass.Fiend, invocations=(13, 15), foe_hp=200)
    return b, me, [t], None


def _scene_ram(rpg):
    return _raging(14, (90, 90), barbarian_subclass=rpg.BarbianSubclass.WildHeart,
                   wild_heart_power=rpg.WildHeartPower.Ram)(rpg)


def _monk_scene(level, sub, focus=None, foe_hp=(60, 60), healer=False):
    """A Monk beside two tough foes; `focus` caps the Focus Points (Uncanny Metabolism spent);
    `healer`: a wounded ally beside it (Mercy's Hand of Healing in the Flurry)."""
    def build(rpg):
        b, me, foes = _duel(rpg, level, rpg.CharacterClass.Monk, foe_hp=foe_hp, ac=12, num_attacks=2,
                            monk_subclass=sub(rpg))
        b.edit(me, wis=16)
        if focus is not None:
            s = b.stats(me)
            r = s.get_resource("Focus Points")
            r.current = focus
            s.resources["Focus Points"] = r
            b.eng.set_agent_stats(b.bm, me, s)
            c = b.eng.get_agent_conditions(b.bm, me)
            c.uncanny_metabolism_used_this_combat = True
            b.eng.set_agent_conditions(b.bm, me, c)
        if healer:
            ally = b.add("Ally", 4, 5, faction=1, hp=40)
            b.edit(ally, hp_cur=8)
        return b, me, foes, None
    return build


def _scene_war_priest(rpg):
    b, me, foes = _duel(rpg, 3, rpg.CharacterClass.Cleric, foe_hp=(14, 14), ac=12,
                        cleric_subclass=rpg.ClericSubclass.WarDomain, wis=16)
    return b, me, foes, None


def _scene_soulknife(rpg):
    from test_npc_riders import _psychic_blade
    b, me, foes = _duel(rpg, 3, rpg.CharacterClass.Rogue, foe_hp=(16, 16), ac=12, ally=True,
                        rogue_subclass=rpg.RogueSubclass.Soulknife)
    b.edit(me, dex=18)
    b.eng.set_agent_weapons(b.bm, me, [_psychic_blade(6, False), _psychic_blade(4, True), rpg.Weapon()])
    return b, me, foes, None


def _caster(cls, level, spells, strategy, foe_hp=(30, 30), foe_cells=((10, 5), (11, 6)), slots=(4, 3, 3),
            conc=(0,), ability="intel", metamagic=(), caster_cell=(2, 5), npc=False, invocations=()):
    """A spellcaster (casting stat 16) and its foes; `conc`: the foes concentrating; `npc`: a monster's
    free casts (PreferBlast casts only what costs no slot). Innate Sorcery is spent: it is the buff
    phase's, which the forecast reads as done."""
    def build(rpg):
        from test_npc_buffs import Board
        from test_cantrip_scaling import _load_spell
        b = Board()
        me = b.add("Caster", caster_cell[0], caster_cell[1], faction=1, hp=60)
        foes = [b.add(f"Foe{i}", c, r, faction=2, hp=h) for i, ((c, r), h) in enumerate(zip(foe_cells, foe_hp))]
        C = rpg.CharacterClass
        s = b.stats(me)
        s.can_cast_spell = True
        s.spellcasting_ability = {"intel": 3, "wis": 4, "cha": 5}[ability]
        setattr(s, ability, 16)
        s.add_class_level(getattr(C, cls), level)
        s.initialize_class_resources(getattr(C, cls), level)
        s.spell_slots_remaining = list(slots) + [0] * (9 - len(slots))
        s.speed_walk = 30
        if metamagic:
            s.metamagic_options = [getattr(rpg.MetamagicOption, m) for m in metamagic]
        s.is_npc = npc
        if invocations:
            s.eldritch_invocations = list(invocations)
        r = s.get_resource("Innate Sorcery")
        if r is not None:
            r.current = 0
            s.resources["Innate Sorcery"] = r
        b.eng.set_agent_stats(b.bm, me, s)
        sps = [_load_spell(n) for n in spells]
        if npc:
            for sp in sps:
                sp.uses_max = sp.uses_remaining = 3
        b.eng.set_agent_spells(b.bm, me, sps)
        b.arm_melee(me)
        b.automate(me, getattr(rpg.NpcAutomationStrategy, strategy))
        for i in conc:
            c = b.eng.get_agent_conditions(b.bm, foes[i])
            c.concentrating = True
            b.eng.set_agent_conditions(b.bm, foes[i], c)
        return b, me, foes, None
    return build


SCENES = {
    # W3b2: damage riders, drops, retargets, resources
    "plain":     ("3 swings at two 5-HP foes (retarget after a drop)", _scene_plain),
    "fighter":   ("Fighter 5, Extra Attack + Action Surge", _scene_fighter),
    "paladin":   ("Paladin 5, Divine Smite (lowest slot, highest on a crit)", _scene_paladin),
    "rogue":     ("Rogue 5, Sneak Attack with an ally beside the target", _scene_rogue),
    "bm":        ("Battle Master 5 vs AC 17 (Precision Attack, maneuvers)", _scene_bm),
    "stepin":    ("3 swings, the second foe 3 cells off (step in)", _scene_stepin),
    "hb":        ("Hunter 3, Horde Breaker", _scene_hb),
    "haste":     ("Fighter 5 hasted (Haste's extra attack)", _scene_haste),
    "vex":       ("Fighter 5 with Vex vs AC 18", _scene_vex),
    "barb":      ("Barbarian 9 raging, Brutal Strike", _raging(9, (30, 30))),
    "conc":      ("Fighter 5 vs a concentrating foe", _scene_conc),
    # W3b3a: condition branches
    "bm_maneuvers": ("Battle Master 5 vs tough foes (each maneuver's condition)", _scene_bm_maneuvers),
    "monk":      ("Open Hand Monk 5, Stunning Strike (Bonus Action blocked)", _scene_monk),
    "shield":    ("Fighter 5, Shield Master's Shield Bash", _scene_shield),
    "legendary": ("Fighter 5, Shield Bash vs a Legendary Resistance", _scene_legendary),
    "ram":       ("Wild Heart Barbarian 14 raging (Ram + Brutal Strike)", _scene_ram),
    "barb17":    ("Barbarian 17 raging (two Brutal Strike effects)", _raging(17, (90, 90))),
    "warlock":   ("Fiend Blade Warlock 14 (Eldritch Smite Prone, Hurl Through Hell)", _scene_warlock),
    # W3b3b: the bonus attacks
    "flurry":    ("Open Hand Monk 5, Flurry of Blows (Topple / Push, Stunning Strike after it)",
                  _monk_scene(5, lambda r: r.MonkSubclass.WarriorOfTheOpenHand)),
    "martial":   ("Open Hand Monk 5, 1 Focus Point (Stunning Strike, else Flurry; then Martial Arts)",
                  _monk_scene(5, lambda r: r.MonkSubclass.WarriorOfTheOpenHand, focus=1)),
    "mercy":     ("Mercy Monk 11, three-strike Flurry with free Hand of Harm and a heal",
                  _monk_scene(11, lambda r: r.MonkSubclass.WarriorOfMercy, foe_hp=(90, 90), healer=True)),
    "war_priest": ("War Domain Cleric 3, War Priest at the weakest foe", _scene_war_priest),
    "soulknife": ("Soulknife 3, the second Psychic Blade (Sneak Attack with an ally)", _scene_soulknife),
    # W3b3c: the one-spell turn
    "fireball":  ("Wizard 5, Fireball on two foes (one shared roll; one concentrating)",
                  _caster("Wizard", 5, ["Fireball"], "PreferAOE"), "PreferAOE"),
    "fireball_emp": ("Sorcerer 5, Empowered Fireball (rerolls under the average)",
                     _caster("Sorcerer", 5, ["Fireball"], "PreferAOE", ability="cha", metamagic=("Empowered",),
                             conc=()), "PreferAOE"),
    "burning":   ("Wizard 3, Burning Hands after an approach move",
                  _caster("Wizard", 3, ["Burning Hands"], "PreferAOE", foe_hp=(12, 12),
                          foe_cells=((8, 5), (8, 6)), slots=(4, 2)), "PreferAOE"),
    "hold":      ("Cleric 5, Hold Person on a concentrating foe (Paralyzed on the save)",
                  _caster("Cleric", 5, ["Hold Person"], "PreferControl", ability="wis", foe_hp=(40, 40)),
                  "PreferControl"),
    "ray":       ("a monster's Scorching Ray (three rays at one foe, each its own roll)",
                  _caster("Wizard", 5, ["Scorching Ray"], "PreferBlast", foe_hp=(20, 24), npc=True), "PreferBlast"),
    "missile":   ("a monster's Magic Missile (three darts, a concentration save each)",
                  _caster("Wizard", 5, ["Magic Missile"], "PreferBlast", foe_hp=(9, 12), npc=True), "PreferBlast"),
    "eldritch":  ("Warlock 5, Eldritch Blast with Agonizing Blast (two beams)",
                  _caster("Warlock", 5, ["Eldritch Blast"], "PreferBlast", ability="cha", foe_hp=(20, 24),
                          invocations=(0,)), "PreferBlast"),
}


# ─────────────────────────────────────────────────────────────────────────────
#  Running one scene
# ─────────────────────────────────────────────────────────────────────────────

def _observe(eng, bm, me, j, cell0, lr0):
    c = eng.get_agent_conditions(bm, j)
    s = eng.get_agent_stats(bm, j)
    out = set()
    if s.legendary_resistance_current < lr0:
        out.add("legendary_resistance")
    if s.hp_cur <= 0:
        return out
    flags = {
        "prone": c.prone, "stunned": c.stunned,
        "stun_saved": c.stunning_strike_exposed or c.stunning_strike_slowed,
        "frightened": c.frightened, "goaded": c.goaded_by == me, "distracted": c.distracted_by == me,
        "disarmed": c.disarmed, "hamstrung": c.hamstrung, "staggered": c.staggered_next_save,
        "sundered": c.sundering_target_idx == me, "banished": c.untouchable,
        "paralyzed": c.paralyzed, "restrained": c.restrained, "charmed": c.charmed, "blinded": c.blinded,
    }
    out.update(k for k, v in flags.items() if v)
    o = bm.placed_agents[j].origin
    if (o.col, o.row) != cell0:
        out.add("pushed")
    return out


def _resources(eng, bm, me):
    s = eng.get_agent_stats(bm, me)
    out = {name: r.current for name, r in s.resources.items()}
    for lvl, n in enumerate(s.spell_slots_remaining, start=1):
        out[f"slot L{lvl}"] = n
    out["sneak_attack_used"] = int(eng.get_agent_conditions(bm, me).sneak_attack_used)
    return out


def run_scene(rpg, name, n, seed):
    desc, build = SCENES[name][:2]
    strategy = getattr(rpg.NpcAutomationStrategy, SCENES[name][2] if len(SCENES[name]) > 2 else "Simple")
    b, me, foes, after_begin = build(rpg)
    b.eng.begin_turn(b.bm, me)
    s0 = b.stats(me)
    b.bm.placed_agents[me].init_movement(s0.speed_walk, s0.speed_fly, s0.speed_swim, 0)
    if after_begin:
        after_begin(b.eng, b.bm)
    f = b.eng.forecast_turn(b.bm, me, strategy)

    start = {j: b.stats(j) for j in foes}
    cell0 = {j: (b.bm.placed_agents[j].origin.col, b.bm.placed_agents[j].origin.row) for j in foes}
    conc0 = {j: b.eng.get_agent_conditions(b.bm, j).concentrating for j in foes}
    r0 = _resources(b.eng, b.bm, me)
    hp_after = {j: Counter() for j in foes}
    drops, conc, spent = Counter(), Counter(), Counter()
    conds = {j: Counter() for j in foes}
    for k in range(n):
        bm = b.bm.clone()
        eng = rpg.CombatEngine(seed + 7919 * k)
        eng.begin_turn(bm, me)
        bm.placed_agents[me].init_movement(s0.speed_walk, 0, 0, 0)
        if after_begin:
            after_begin(eng, bm)
        st = eng.run_npc_turn(bm, me)
        while st == rpg.FlowStatus.AwaitingDecision:
            r = rpg.ReactionResponse()
            r.option = -1
            eng.submit_decision(bm, r)
            st = eng.run_npc_turn(bm, me)
        r1 = _resources(eng, bm, me)
        for key, v in r0.items():
            if r1.get(key, v) != v:
                spent[key] += 1
        for j in foes:
            s = eng.get_agent_stats(bm, j)
            hp_after[j][max(0, s.hp_cur)] += 1
            if s.hp_cur <= 0:
                drops[j] += 1
            if conc0[j] and not eng.get_agent_conditions(bm, j).concentrating:
                conc[j] += 1
            for c in _observe(eng, bm, me, j, cell0[j], start[j].legendary_resistance_current):
                conds[j][c] += 1

    out = {"scene": name, "description": desc, "n": n, "seed": seed, "kind": f["kind"],
           "strategy": f["strategy"], "expected_swings": f["expected_swings"],
           "branches": len(f["branches"]), "unmodelled": list(f["unmodelled"]),
           "resources": {"forecast": dict(f["resources"]), "observed": {k: v / n for k, v in spent.items()}},
           "creatures": {}}
    for j in foes:
        c = f["creatures"].get(j)
        hp0 = start[j].hp_cur
        obs_hp = {int(v): cnt for v, cnt in hp_after[j].items()}
        entry = {"name": b.bm.placed_agents[j].name,
                 "hp_start": hp0, "touched": c is not None, "observed_hp": obs_hp}
        probs = {"drop": (c["p_drop"] if c else 0.0, drops[j] / n)}
        if conc0[j]:
            probs["concentration_break"] = (c["p_concentration_break"] if c else 0.0, conc[j] / n)
        fc = dict(c["conditions"]) if c else {}
        for name_ in sorted(set(fc) | set(conds[j])):
            probs[name_] = (fc.get(name_, 0.0), conds[j][name_] / n)
        rows = {}
        for key, (pf, po) in probs.items():
            if pf == 0.0 and po == 0.0:
                continue   # nothing to compare
            se = math.sqrt(max(po * (1 - po), pf * (1 - pf), 1.0 / n) / n)
            rows[key] = {"forecast": pf, "observed": po, "se": se, "pull": (pf - po) / se}
        entry["probabilities"] = rows
        if c:
            fhp = {v: p for v, p in enumerate(c["hp"]) if p > 0}
            entry["forecast_hp"] = {int(v): p for v, p in fhp.items()}
            keys = set(fhp) | set(obs_hp)
            entry["hp_tv"] = 0.5 * sum(abs(fhp.get(v, 0.0) - obs_hp.get(v, 0) / n) for v in keys)
            mf = sum((hp0 - v) * p for v, p in fhp.items())
            lost = [(hp0 - v, cnt) for v, cnt in obs_hp.items()]
            mo = sum(l * cnt for l, cnt in lost) / n
            so = math.sqrt(max(0.0, sum(l * l * cnt for l, cnt in lost) / n - mo * mo) / n)
            entry["mean_hp_lost"] = {"forecast": mf, "observed": mo, "se": so,
                                     "pull": (mf - mo) / so if so > 0 else 0.0}
        out["creatures"][str(j)] = entry
    return out


# ─────────────────────────────────────────────────────────────────────────────
#  Plots (matplotlib, Agg). Observed = bars (series 1, blue); forecast = markers (series 2, orange).
# ─────────────────────────────────────────────────────────────────────────────

OBS, FC = "#257de0", "#f47230"
INK, INK2, GRID = "#191919", "#666666", "#e6e6e6"


def _style(ax):
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(INK2)
    ax.tick_params(colors=INK2, labelsize=8)
    ax.grid(axis="y", color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)


def plot_scene(res, path):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    crs = [(j, c) for j, c in res["creatures"].items() if c["touched"]]
    rows = max(1, len(crs))
    fig, axes = plt.subplots(rows, 2, figsize=(12, 3.6 * rows), squeeze=False,
                             gridspec_kw={"width_ratios": [3, 2]})
    n = res["n"]
    fig.suptitle(f"{res['scene']}: {res['description']}   (N={n}, seed={res['seed']}, "
                 f"{res['branches']} branches, {res['expected_swings']:.2f} swings)",
                 color=INK, fontsize=11, x=0.01, ha="left")
    for r, (j, c) in enumerate(crs):
        ax = axes[r][0]
        _style(ax)
        obs = {int(k): v for k, v in c["observed_hp"].items()}
        fhp = {int(k): v for k, v in c.get("forecast_hp", {}).items()}
        xs = sorted(set(obs) | set(fhp))
        po = [obs.get(x, 0) / n for x in xs]
        err = [math.sqrt(max(p * (1 - p), 1.0 / n) / n) for p in po]
        ax.bar(xs, po, width=0.8, color=OBS, label="observed (±1σ)", yerr=err,
               error_kw={"ecolor": INK2, "elinewidth": 0.8, "capsize": 0})
        ax.plot(xs, [fhp.get(x, 0.0) for x in xs], "o", color=FC, markersize=4, label="forecast",
                markeredgecolor="white", markeredgewidth=0.6)
        m = c.get("mean_hp_lost", {})
        ax.set_title(f"creature {j}: HP after the turn (start {c['hp_start']})   TV {c.get('hp_tv', 0):.4f}   "
                     f"mean lost {m.get('forecast', 0):.2f} vs {m.get('observed', 0):.2f} ± {m.get('se', 0):.2f}",
                     color=INK, fontsize=9, loc="left")
        ax.set_xlabel("HP", color=INK2, fontsize=8)
        ax.set_ylabel("P", color=INK2, fontsize=8)
        ax.legend(frameon=False, fontsize=8, labelcolor=INK)

        ax = axes[r][1]
        _style(ax)
        probs = c["probabilities"]
        names = list(probs)
        ys = list(range(len(names)))
        ax.barh(ys, [probs[k]["observed"] for k in names], height=0.6, color=OBS, label="observed (±1σ)",
                xerr=[probs[k]["se"] for k in names], error_kw={"ecolor": INK2, "elinewidth": 0.8, "capsize": 0})
        ax.plot([probs[k]["forecast"] for k in names], ys, "D", color=FC, markersize=5, label="forecast",
                markeredgecolor="white", markeredgewidth=0.6)
        ax.set_yticks(ys)
        ax.set_yticklabels([f"{k}  ({probs[k]['pull']:+.1f}σ)" for k in names], color=INK, fontsize=8)
        ax.invert_yaxis()
        ax.set_xlim(0, 1)
        ax.grid(axis="x", color=GRID, linewidth=0.8)
        ax.grid(axis="y", visible=False)
        ax.set_title("probabilities (pull = (forecast − observed) / σ)", color=INK, fontsize=9, loc="left")
        ax.legend(frameon=False, fontsize=8, labelcolor=INK, loc="lower right")
    fig.text(0.01, 0.005, "Conditions are observed only on creatures still up at the end of the turn.",
             color=INK2, fontsize=7)
    fig.tight_layout(rect=(0, 0.02, 1, 0.95))
    fig.savefig(path, dpi=110)
    plt.close(fig)


def plot_summary(results, path):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    labels, pulls = [], []
    for res in results:
        for j, c in res["creatures"].items():
            if not c["touched"]:
                continue
            if "mean_hp_lost" in c:
                labels.append(f"{res['scene']} · {j} · mean HP lost")
                pulls.append(c["mean_hp_lost"]["pull"])
            for k, v in c["probabilities"].items():
                labels.append(f"{res['scene']} · {j} · {k}")
                pulls.append(v["pull"])
    if not labels:
        return
    fig, ax = plt.subplots(figsize=(8, 0.22 * len(labels) + 1.2))
    _style(ax)
    ys = list(range(len(labels)))
    ax.axvspan(-2, 2, color="#f2f2f2", zorder=0)
    ax.axvline(0, color=INK2, linewidth=0.8)
    ax.plot(pulls, ys, "o", color=FC, markersize=5, markeredgecolor="white", markeredgewidth=0.6)
    for y, p in zip(ys, pulls):
        if abs(p) > 3:
            ax.annotate(f"{p:+.1f}", (p, y), xytext=(4, -3), textcoords="offset points", fontsize=7, color=INK)
    ax.set_yticks(ys)
    ax.set_yticklabels(labels, fontsize=7, color=INK)
    ax.invert_yaxis()
    lim = max(4.0, min(10.0, max(abs(p) for p in pulls) + 0.5))
    ax.set_xlim(-lim, lim)
    ax.grid(axis="x", color=GRID, linewidth=0.8)
    ax.grid(axis="y", visible=False)
    ax.set_xlabel("pull = (forecast − observed) / σ   (shaded: ±2σ)", color=INK2, fontsize=8)
    ax.set_title("Layer 2 drift: every quantity, every scene", color=INK, fontsize=10, loc="left")
    fig.tight_layout()
    fig.savefig(path, dpi=110)
    plt.close(fig)


def summary_text(results):
    lines = []
    for res in results:
        lines.append(f"== {res['scene']}: {res['description']}  N={res['n']} seed={res['seed']} kind={res['kind']} "
                     f"branches={res['branches']} swings={res['expected_swings']:.3f}")
        for j, c in res["creatures"].items():
            if not c["touched"]:
                lines.append(f"   {j}: not touched")
                continue
            m = c["mean_hp_lost"]
            lines.append(f"   {j}: HP TV {c['hp_tv']:.4f}   mean lost {m['forecast']:.3f} vs {m['observed']:.3f} "
                         f"± {m['se']:.3f} ({m['pull']:+.1f}σ)")
            for k, v in c["probabilities"].items():
                flag = "   <-- |pull| > 3" if abs(v["pull"]) > 3 else ""
                lines.append(f"      {k:22s} forecast {v['forecast']:.4f} observed {v['observed']:.4f} "
                             f"± {v['se']:.4f} ({v['pull']:+.1f}σ){flag}")
        lines.append(f"   resources forecast: {json.dumps({k: round(v, 4) for k, v in res['resources']['forecast'].items()})}")
        lines.append(f"   resources observed: {json.dumps({k: round(v, 4) for k, v in res['resources']['observed'].items()})}")
        lines.append(f"   unmodelled: {res['unmodelled']}")
    return "\n".join(lines) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list", help="list the scenes")
    rp = sub.add_parser("run", help="run scenes (all by default)")
    rp.add_argument("scenes", nargs="*")
    rp.add_argument("--n", type=int, default=4000, help="real turns per scene (default 4000)")
    rp.add_argument("--seed", type=int, default=1000)
    rp.add_argument("--out", default=os.path.join(ROOT, "drift_out"))
    rp.add_argument("--no-plot", action="store_true")
    pp = sub.add_parser("plot", help="re-plot saved <scene>.json results")
    pp.add_argument("files", nargs="+")
    pp.add_argument("--out", default=None, help="where to write (default: beside the first file)")
    a = ap.parse_args(argv)

    if a.cmd == "list":
        for k, (d, *_) in SCENES.items():
            print(f"  {k:14s} {d}")
        return 0
    if a.cmd == "plot":
        results = [json.load(open(p)) for p in a.files]
        out = a.out or os.path.dirname(os.path.abspath(a.files[0]))
        os.makedirs(out, exist_ok=True)
        for res in results:
            plot_scene(res, os.path.join(out, f"{res['scene']}.png"))
        plot_summary(results, os.path.join(out, "summary.png"))
        print(summary_text(results), end="")
        return 0

    names = a.scenes or list(SCENES)
    bad = [s for s in names if s not in SCENES]
    if bad:
        ap.error(f"unknown scene(s) {bad}; try `list`")
    out = os.path.abspath(a.out)
    rpg = _engine()
    os.makedirs(out, exist_ok=True)
    results = []
    for name in names:
        res = run_scene(rpg, name, a.n, a.seed)
        results.append(res)
        with open(os.path.join(out, f"{name}.json"), "w") as fh:
            json.dump(res, fh, indent=1)
        if not a.no_plot:
            plot_scene(res, os.path.join(out, f"{name}.png"))
        print(summary_text([res]), end="", flush=True)
    text = summary_text(results)
    with open(os.path.join(out, "summary.txt"), "w") as fh:
        fh.write(text)
    if not a.no_plot:
        plot_summary(results, os.path.join(out, "summary.png"))
    print(f"wrote {len(results)} scene(s) to {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
