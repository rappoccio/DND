#!/usr/bin/env python3
"""Print the Layer 1 forecast of one attack or spell, piece by piece (WIN_PROB_PLAN.md W2d, L9).

    python3 tools/forecast_probe.py <scenario> <attacker> <target>[,<target>...] [weapon|spell] [--slot L]
    python3 tools/forecast_probe.py <scenario> <creature> --turn [--strategy NAME]

``<scenario>`` is a scenario folder (``tools/scenario.py spec`` / ``fork``) or its
``_agents.json``. It is loaded the way the DM console loads it (a headless ``App``, then
**Agents… → Load…**), so the probe reads the same state the GUI shows after the load. The
fourth argument is a weapon (its slot number or name; default the first weapon) or a spell
name. Several targets, comma-separated, get one forecast each (an area spell).

For each target it prints the spec's pieces (advantage / disadvantage sources, the flat
modifier, the bonus dice, the dice per damage type, the multipliers, the riders) and the
summary numbers. Make the same attack in the GUI and check that the combat log's to-hit
and damage lines show the same pieces.

``--turn`` (W3b2) forecasts the creature's whole weapon turn instead (Layer 2,
``forecast_turn``): on a copy of the board with its turn begun and its movement seeded, the
chance each creature it touches drops, its damage and HP after, the resources the turn spends,
and the most likely ways the turn ends. ``--strategy`` names the NPC strategy (default: the one
the engine would pick).
"""

from __future__ import annotations

import argparse
import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_TOOLS = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.dirname(_TOOLS)
_GUI = os.path.join(_REPO, "gui")
if _GUI not in sys.path:
    sys.path.insert(0, _GUI)


class ProbeError(Exception):
    pass


# ── Loading ──────────────────────────────────────────────────────────────────

def agents_file(path: str) -> str:
    path = os.path.abspath(path)
    if os.path.isdir(path):
        name = os.path.basename(path.rstrip(os.sep))
        path = os.path.join(path, name + "_agents.json")
    if not os.path.exists(path):
        raise ProbeError(f"no agents file {path}")
    return path


def load_scene(path: str):
    """A headless DM console with the scenario loaded (Agents… → Load…)."""
    agents = agents_file(path)
    base = os.path.dirname(agents)
    png = os.path.join(base, os.path.basename(agents)[:-len("_agents.json")] + ".png")
    cwd = os.getcwd()
    os.chdir(_GUI)                       # the engine's data JSONs are cwd-relative
    try:
        import app_persist
        from main import App
        app = App(png, seed=0)
        app.autosave_enabled = False
        app_persist.on_load_path_chosen(app, agents)
    finally:
        os.chdir(cwd)
    return app


def agent_index(bm, name: str) -> int:
    names = [pt.name for pt in bm.placed_agents]
    if name in names:
        return names.index(name)
    low = [n.lower() for n in names]
    hits = [i for i, n in enumerate(low) if n.startswith(name.lower())]
    if len(hits) == 1:
        return hits[0]
    raise ProbeError(f"no creature {name!r} (have: {', '.join(names)})")


# ── Formatting ───────────────────────────────────────────────────────────────

def _signed(v: int) -> str:
    return f"+{v}" if v >= 0 else f"−{-v}"


def _mult(m: float) -> str:
    if abs(m - 1.0) < 1e-6:
        return ""
    if m == 0:
        return " ×0 (immune)"
    if m < 1:
        return f" ×{m:g} (resistant)"
    return f" ×{m:g} (vulnerable)"


def pmf_summary(pmf) -> str:
    if not pmf or sum(pmf) <= 0:
        return "none"
    vals = [v for v, p in enumerate(pmf) if p > 1e-12]
    mean = sum(v * p for v, p in enumerate(pmf))
    if len(vals) == 1:
        return f"{vals[0]} (always)"
    return f"mean {mean:.2f}, range {vals[0]}–{vals[-1]}"


def _sources(sources, out):
    shown = False
    seen = []
    for s in sources:
        if not s["log"] and not s["rec"]:
            continue
        text = (s["log"] or s["rec"]).lower()
        if s["sign"] == 0 and any(x in text for x in seen):
            continue                 # the log line of a source already listed by its record name
        seen.append((s["rec"] or s["log"]).lower())
        mark = {1: "+adv", -1: "−dis", 0: "note"}.get(s["sign"], "?")
        out.append(f"    [{mark}] {s['log'] or s['rec']}")
        shown = True
    if not shown:
        out.append("    (none)")


def _d20_extras(d) -> list[str]:
    x = []
    if d["held"] > 0:
        x.append("a held one-shot Advantage")
    if d["held"] < 0:
        x.append("a held one-shot Disadvantage")
    if d["armed_portent"] >= 0:
        x.append(f"armed Portent {d['armed_portent']}")
    if d["pending_portent"] >= 0:
        x.append(f"pending Portent {d['pending_portent']} (replaces the d20)")
    if d["roll_bonus"]:
        x.append(f"Bardic Inspiration {_signed(d['roll_bonus'])} to the total")
    if d["luck"]:
        x.append("Halfling Luck (a 1 is rerolled)")
    if d["trance"]:
        x.append("Trance of Order (a 9 or lower counts as 10)")
    return x


def _mode(adv: bool, dis: bool) -> str:
    if adv and dis:
        return "straight (advantage and disadvantage cancel)"
    return "advantage" if adv else "disadvantage" if dis else "straight"


def _bonus_dice(dice) -> str:
    return "".join(f" {'+' if b['sign'] > 0 else '−'} 1d{b['sides']} {b['rec'] or b['tag']}".rstrip()
                   + (" (target's)" if b["target_side"] else "") for b in dice)


def _weapon_damage(spec, riders) -> list[str]:
    out = []
    parts = []
    for g in spec["groups"]:
        tag = []
        if g["gwf"]:
            tag.append("GWF: 1–2 count as 3")
        if g["reroll_ones"]:
            tag.append("reroll 1s once")
        if g["primary"]:
            tag.append("primary type: the flat mod is scaled with it, rounded once")
        parts.append(f"{g['num_dice']}d{g['die_size']} {g['type']}{_mult(g['mult'])}"
                     + (f"  [{'; '.join(tag)}]" if tag else ""))
    for p in parts:
        out.append(f"    dice: {p}")
    out.append(f"    flat: {_signed(spec['damage_mod'])} (ability {_signed(spec['ability_mod'])}, "
               f"weapon {_signed(spec['weapon_flat'])})"
               + (f", scaled ×{spec['mod_mult']:g}" if abs(spec['mod_mult'] - 1) > 1e-6 else ""))
    if spec["size_die"]:
        out.append(f"    size: {'+' if spec['size_die'] > 0 else '−'}1d4 (Enlarge / Reduce)")
    if spec["enfeebled"]:
        out.append("    Ray of Enfeeblement: −1d8")
    flats = [(k, riders[k]) for k in ("rage", "inspiration", "gwm", "dueling", "thrown_style") if riders[k]]
    for k, v in flats:
        label = {"rage": "Rage", "inspiration": "Combat Inspiration", "gwm": "Great Weapon Master",
                 "dueling": "Dueling", "thrown_style": "Thrown Weapon Fighting"}[k]
        out.append(f"    rider: {label} {_signed(v)}")
    if riders["savage"]:
        out.append("    rider: Savage Attacker (the weapon dice rolled twice, the better kept)")
    if riders["ham"]:
        out.append(f"    target: Heavy Armor Master −{riders['ham']} off B/P/S")
    for r in riders["dice"]:
        crit = r["crit_dice"] if spec["critical"] else r["num_dice"]
        out.append(f"    rider: {r['label']} {crit}d{r['die_size']}"
                   + (f" {_signed(r['flat'])}" if r["flat"] else "")
                   + (_mult(r["mult"]) if r["scaled"] else ""))
    return out


def _spell_damage(ds) -> list[str]:
    out = []
    for g in ds["groups"]:
        tag = []
        if g["adept"]:
            tag.append("Elemental Adept: a 1 counts as 2")
        if g["burst"]:
            tag.append(f"Sorcerous Burst: 8s explode (up to {ds['burst_cap']})")
        if g["affinity_bonus"]:
            tag.append(f"Elemental Affinity {_signed(g['affinity_bonus'])}")
        if g["evocation_bonus"]:
            tag.append(f"Empowered Evocation {_signed(g['evocation_bonus'])}")
        out.append(f"    dice: {g['num_dice']}d{g['die_size']}"
                   + (f" {_signed(g['bonus'])}" if g["bonus"] else "")
                   + f" {g['type']}{_mult(g['mult'])}" + (f"  [{'; '.join(tag)}]" if tag else ""))
    if ds["flat_unscaled"]:
        out.append(f"    flat: {_signed(ds['flat_unscaled'])} (Agonizing Blast)")
    return out


# ── The probes ───────────────────────────────────────────────────────────────

def probe_weapon(eng, bm, a: int, t: int, w: int) -> list[str]:
    spec = eng.forecast_attack_spec(bm, a, t, w)
    f = eng.forecast_attack(bm, a, t, w)
    out = []
    adv = spec.get("adv") or {}
    out.append(f"Weapon attack: {bm.placed_agents[a].name} ({adv.get('weapon', '?')}) → "
               f"{bm.placed_agents[t].name}")
    if not spec["valid"]:
        out.append("  the attack cannot be made"
                   + (" (blocked: range, line of sight, uses, …)" if adv.get("blocked") else ""))
        _sources(adv.get("events", []), out)
        return out
    out.append("  advantage / disadvantage sources:")
    _sources(adv["events"], out)
    if adv["sanctuary_dc"] >= 0:
        out.append(f"  Sanctuary: the attacker's WIS save vs DC {adv['sanctuary_dc']} first "
                   f"(P(proceed) {f['p_proceed']:.4f})")
    th = spec["to_hit"]
    out.append(f"  d20: {_mode(f['advantage'], f['disadvantage'])}"
               + "".join(f"; {x}" for x in _d20_extras(th["d20"])))
    mod = th["attack_mod"] - th["exhaustion_pen"] + th["strengthen"]
    line = f"  to hit: d20 {_signed(mod)}"
    if th["exhaustion_pen"]:
        line += f" (incl. exhaustion −{th['exhaustion_pen']})"
    if th["strengthen"]:
        line += f" (incl. Strengthen +{th['strengthen']})"
    line += _bonus_dice(th["bonus_dice"])
    line += f"  vs AC {th['target_ac']}; crit on {th['crit_threshold']}" + ("–20" if th["crit_threshold"] < 20 else "")
    out.append(line)
    if adv["auto_hit"]:
        out.append("  a miss becomes a hit (auto-hit)")
    if adv["target_incapacitated"]:
        out.append("  target Paralyzed / Unconscious: a hit within 5 ft is a crit")
    out.append(f"  P(hit) {f['p_hit']:.4f} (crit included)   P(crit) {f['p_crit']:.4f}")
    out.append("  damage on a hit:")
    out.extend(_weapon_damage(spec["damage"], spec["riders"]))
    out.append(f"    → {pmf_summary(f['hit_pmf'])}")
    out.append("  damage on a crit:")
    out.extend(_weapon_damage(spec["damage_crit"], spec["riders"]))
    out.append(f"    → {pmf_summary(f['crit_pmf'])}")
    if spec["riders"]["graze"]:
        out.append(f"  on a miss: Graze {spec['riders']['graze']}")
    return out + _tail(eng, bm, a, t, f, attack=True)


def _tail(eng, bm, a, t, f, *, attack: bool) -> list[str]:
    out = []
    st = eng.get_agent_stats(bm, t)
    if attack:
        p_norm = max(0.0, f["p_hit"] - f["p_crit"])
        mean = (p_norm * sum(v * p for v, p in enumerate(f["hit_pmf"])) +
                f["p_crit"] * sum(v * p for v, p in enumerate(f["crit_pmf"])))
        drop = (p_norm * eng.forecast_p_drop(f["hit_pmf"], st.hp_cur, st.temp_hp) +
                f["p_crit"] * eng.forecast_p_drop(f["crit_pmf"], st.hp_cur, st.temp_hp))
        out.append(f"  expected damage {f['p_proceed'] * mean:.2f}; P(target drops) "
                   f"{f['p_proceed'] * drop:.4f} (HP {st.hp_cur}"
                   + (f" + {st.temp_hp} temp" if st.temp_hp else "") + ")")
    if f.get("unmodelled"):
        out.append(f"  NOT modelled: {', '.join(f['unmodelled'])}")
    return out


def probe_spell(eng, bm, a: int, t: int, si: int, slot: int) -> list[str]:
    spec = eng.forecast_spell_spec(bm, a, t, si, slot)
    out = [f"Spell: {bm.placed_agents[a].name} casts {spec.get('spell', '?')}"
           + (f" (slot {slot})" if slot else "") + f" → {bm.placed_agents[t].name}"]
    if not spec["valid"]:
        out.append(f"  no {spec.get('kind', 'spell')} spec for this target")
        return out
    if spec["kind"] == "attack":
        f = eng.forecast_spell_attack(bm, a, t, si, slot)
        out.append("  advantage / disadvantage sources:")
        _sources(spec["sources"], out)
        out.append(f"  d20: {_mode(f['advantage'], f['disadvantage'])}"
                   + "".join(f"; {x}" for x in _d20_extras(spec["d20"])))
        out.append(f"  to hit: d20 {_signed(spec['attack_mod'])}{_bonus_dice(spec['bonus_dice'])}"
                   f"  vs AC {spec['target_ac']}; crit on {spec['crit_threshold']}"
                   + ("–20" if spec["crit_threshold"] < 20 else "")
                   + ("; Seeking Spell rerolls a miss" if spec["seeking"] else ""))
        out.append(f"  P(hit) {f['p_hit']:.4f} (crit included)   P(crit) {f['p_crit']:.4f}")
        out.append("  damage on a hit:")
        out.extend(_spell_damage(spec["damage"]))
        out.append(f"    → {pmf_summary(f['hit_pmf'])}")
        out.append("  damage on a crit:")
        out.extend(_spell_damage(spec["damage_crit"]))
        out.append(f"    → {pmf_summary(f['crit_pmf'])}")
        if len(f["miss_pmf"]) > 1:
            out.append(f"  on a miss (Potent Cantrip): {pmf_summary(f['miss_pmf'])}")
        return out + _tail(eng, bm, a, t, f, attack=True)
    if spec["kind"] != "save":
        out.append("  neither an attack roll nor a save: nothing to forecast")
        return out
    f = eng.forecast_save(bm, a, t, si, slot)
    m = spec["mod"]
    out.append(f"  {spec['ability']} save vs DC {spec['dc']}")
    out.append("  advantage / disadvantage sources:")
    _sources(spec["sources"], out)
    if spec["auto_fail"]:
        out.append("  AUTOMATIC FAILURE")
    elif spec["auto_success"]:
        out.append("  AUTOMATIC SUCCESS")
    else:
        d = spec["d20"]
        out.append(f"  d20: {_mode(d['advantage'] or d['held'] > 0, d['disadvantage'] or d['held'] < 0)}"
                   + "".join(f"; {x}" for x in _d20_extras(d)))
        flat = m["ability"] + m["proficiency"] + m["aura"] + m["items"]
        line = (f"  save: d20 {_signed(flat)} (ability {_signed(m['ability'])}, prof "
                f"{_signed(m['proficiency'])}, aura {_signed(m['aura'])}, items {_signed(m['items'])})")
        if m["blessed"]:
            line += " + 1d4 Bless"
        if m["baned"]:
            line += " − 1d4 Bane"
        out.append(line)
        if spec["min_total"] is not None:
            out.append(f"  Indomitable Might: the total is at least {spec['min_total']}")
    out.append(f"  P(fail) {f['p_fail']:.4f}   P(save) {1 - f['p_fail']:.4f}"
               "   (Legendary Resistance not spent)")
    ds = spec["damage"]
    if ds["harm"]:
        out.append("  damage (one roll; the multiplier per type, then the save's rule):")
        out.extend(_spell_damage(ds))
        rule = ("none on a save" if ds["zero_on_save"] else
                "half on a save (each type halved after its multiplier)" if ds["halve_on_save"] else
                "full on a save")
        out.append(f"    rule: {rule}")
        if ds["evasion"]:
            out.append("    target's Evasion: none on a made DEX save, half on a failed one")
        if ds["interpose"]:
            out.append("    target's Interpose Shield: none on a made DEX save")
        out.append(f"    → on a fail: {pmf_summary(f['fail_pmf'])}")
        out.append(f"    → on a save: {pmf_summary(f['success_pmf'])}")
        st = eng.get_agent_stats(bm, t)
        mean = (f["p_fail"] * sum(v * p for v, p in enumerate(f["fail_pmf"])) +
                (1 - f["p_fail"]) * sum(v * p for v, p in enumerate(f["success_pmf"])))
        drop = (f["p_fail"] * eng.forecast_p_drop(f["fail_pmf"], st.hp_cur, st.temp_hp) +
                (1 - f["p_fail"]) * eng.forecast_p_drop(f["success_pmf"], st.hp_cur, st.temp_hp))
        out.append(f"  expected damage {mean:.2f}; P(target drops) {drop:.4f} (HP {st.hp_cur})")
    return out


def resolve_action(eng, bm, a: int, what: str | None):
    """('weapon', idx) or ('spell', idx) for the attacker's fourth argument."""
    weapons = eng.get_agent_weapons(bm, a)
    if what is None:
        return "weapon", 0
    if what.isdigit():
        return "weapon", int(what)
    for i, w in enumerate(weapons):
        if w.name.lower() == what.lower():
            return "weapon", i
    spells = eng.get_agent_spells(bm, a)
    for i, sp in enumerate(spells):
        if sp.name.lower() == what.lower():
            return "spell", i
    raise ProbeError(f"{bm.placed_agents[a].name} has no weapon or spell {what!r} (weapons: "
                     f"{', '.join(w.name for w in weapons)}; spells: "
                     f"{', '.join(s.name for s in spells)})")


def probe(scene: str, attacker: str, targets: str, what: str | None = None, slot: int = 0) -> str:
    app = load_scene(scene)
    bm, eng = app.bm, app.combat
    a = agent_index(bm, attacker)
    kind, idx = resolve_action(eng, bm, a, what)
    out = []
    for name in [x.strip() for x in targets.split(",") if x.strip()]:
        t = agent_index(bm, name)
        out.extend(probe_weapon(eng, bm, a, t, idx) if kind == "weapon"
                   else probe_spell(eng, bm, a, t, idx, slot))
        out.append("")
    return "\n".join(out)


def probe_turn(scene: str, actor: str, strategy: str | None = None, top: int = 8) -> str:
    import rpg_battle_map as rpg
    app = load_scene(scene)
    eng = app.combat
    bm = app.bm.clone()
    a = agent_index(bm, actor)
    eng.begin_turn(bm, a)
    st = eng.get_agent_stats(bm, a)
    bm.placed_agents[a].init_movement(st.speed_walk, st.speed_fly, st.speed_swim, st.speed_burrow)
    strat = None
    if strategy:
        try:
            strat = getattr(rpg.NpcAutomationStrategy, strategy)
        except AttributeError:
            raise ProbeError(f"no strategy {strategy!r}")
    cwd = os.getcwd()
    os.chdir(_GUI)
    try:
        f = eng.forecast_turn(bm, a, strat)
    finally:
        os.chdir(cwd)
    name = lambda i: bm.placed_agents[i].name
    out = [f"{name(a)}'s turn: {f['kind']} (strategy {f['strategy']}), expected swings "
           f"{f['expected_swings']:.2f}"]
    for i, c in sorted(f["creatures"].items()):
        s = eng.get_agent_stats(bm, i)
        hp_mean = sum(v * p for v, p in enumerate(c["hp"]))
        line = (f"  {name(i)} (HP {s.hp_cur}{'+' + str(s.temp_hp) if s.temp_hp else ''}): "
                f"P(drops) {c['p_drop']:.3f}, damage {pmf_summary(c['damage'])}, HP after mean {hp_mean:.2f}")
        if eng.get_agent_conditions(bm, i).concentrating:
            line += f", P(concentration ends) {c['p_concentration_break']:.3f}"
        out.append(line)
    if f["resources"]:
        out.append("  spends: " + ", ".join(f"{k} {v:.3f}" for k, v in sorted(f["resources"].items())))
    out.append(f"  branches ({len(f['branches'])}; the {min(top, len(f['branches']))} most likely):")
    for br in f["branches"][:top]:
        ev = []
        for e in br["events"]:
            head, _, arg = e.partition(":")
            if head in ("drop", "target", "retarget", "horde_breaker") and arg.isdigit():
                ev.append(f"{head} {name(int(arg))}")
            else:
                ev.append(e.replace(":", " "))
        out.append(f"    {br['p']:.4f}  {', '.join(ev) or '(no event)'}")
    if f["unmodelled"]:
        out.append("  not modelled: " + "; ".join(f["unmodelled"]))
    return "\n".join(out)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="forecast_probe.py", description=__doc__.split("\n\n")[0])
    ap.add_argument("scenario", help="a scenario folder or its _agents.json")
    ap.add_argument("attacker")
    ap.add_argument("targets", nargs="?", help="a target, or several comma-separated (not with --turn)")
    ap.add_argument("what", nargs="?", help="weapon slot / weapon name / spell name (default: weapon 0)")
    ap.add_argument("--slot", type=int, default=0, help="spell slot level (0 = the spell's own)")
    ap.add_argument("--turn", action="store_true", help="forecast the attacker's whole weapon turn (W3b2)")
    ap.add_argument("--strategy", help="with --turn: the NPC strategy (default: the engine's pick)")
    a = ap.parse_args(argv)
    try:
        if a.turn:
            print(probe_turn(a.scenario, a.attacker, a.strategy))
            return 0
        if not a.targets:
            raise ProbeError("a target is needed (or --turn)")
        print(probe(a.scenario, a.attacker, a.targets, a.what, a.slot))
    except ProbeError as e:
        print(f"probe: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
