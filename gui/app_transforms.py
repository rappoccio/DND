"""Animal Shapes and Shapechange (ADDRESSING_OPEN_ITEMS.md SP5, D9).

Both spells ride the Wild Shape machinery: ``CombatEngine.apply_shape_form`` swaps in a form's
physical statistics and attacks, and the spell's tracked condition ("AnimalShapes" /
"Shapechange") reverts it when the spell ends. This module is the GUI half: which forms are
offered, how a form becomes the ``rpg.Stats`` + weapons the engine takes, and the pickers.

- Animal Shapes: after the cast, the caster picks a Beast for each target from
  ``beast_forms.json`` (CR 4 or lower, D9). The form's statistics come from the bestiary record
  of the same name when there is one (speeds, attacks), else from ``beast_forms.json`` itself.
- Shapechange: the caster picks the form before the cast, from the bestiary
  (``DND2024_MonsterStats.json``): CR no higher than the caster's level (an NPC's own CR), never a
  Construct or an Undead. "You must have seen the sort of creature" is the table's call.
"""
from __future__ import annotations

import copy
import json
import os

import rpg_battle_map as rpg

from agent_loader import _dict_to_weapon

ANIMAL_SHAPES = "Animal Shapes"
SHAPECHANGE   = "Shapechange"
ANIMAL_SHAPES_MAX_CR = 4.0

# The prompt render that draws a Shapechange form list as the searchable spell browser
# (main.py registers it over the catalogue below).
FORM_BROWSER_RENDER = "form_browser"

_GUI_DIR = os.path.dirname(os.path.abspath(__file__))


def parse_cr(cr) -> float:
    """A bestiary CR ("1/8", "5", 0.25) as a number; unparseable → 0."""
    if isinstance(cr, (int, float)):
        return float(cr)
    try:
        text = str(cr).strip()
        if "/" in text:
            num, den = text.split("/", 1)
            return float(num) / float(den)
        return float(text)
    except (TypeError, ValueError, ZeroDivisionError):
        return 0.0


def _fmt_cr(cr: float) -> str:
    return {0.125: "1/8", 0.25: "1/4", 0.5: "1/2"}.get(cr, f"{cr:g}")


def load_beast_forms() -> list[dict]:
    try:
        with open(os.path.join(_GUI_DIR, "beast_forms.json")) as f:
            return json.load(f)
    except (OSError, json.JSONDecodeError):
        return []


def animal_shape_forms() -> list[dict]:
    """Animal Shapes' Beasts: ``beast_forms.json`` entries of CR 4 or lower (D9)."""
    return [b for b in load_beast_forms() if float(b.get("cr", 0)) <= ANIMAL_SHAPES_MAX_CR]


def shapechange_cr_cap(app, caster_idx: int) -> float:
    """Shapechange's CR limit: the caster's level, or an NPC's own Challenge Rating."""
    stats = app.combat.get_agent_stats(app.bm, caster_idx)
    if stats.is_npc:
        rec = app.mob_stats_json.get(app.bm.placed_agents[caster_idx].name)
        if rec:
            return parse_cr(rec.get("meta", {}).get("cr", 0))
    return float(stats.char_level)


def shapechange_forms(app, caster_idx: int) -> list[tuple[str, str, float]]:
    """(label, bestiary key, CR) for every eligible Shapechange form, by CR then name."""
    cap = shapechange_cr_cap(app, caster_idx)
    out = []
    for key, rec in app.mob_stats_json.items():
        meta = rec.get("meta", {})
        kind = str(meta.get("type", "")).strip().lower()
        if kind.startswith("construct") or kind.startswith("undead"):
            continue
        cr = parse_cr(meta.get("cr", 0))
        if cr <= cap:
            out.append((f"{key} (CR {_fmt_cr(cr)})", key, cr))
    out.sort(key=lambda t: (t[2], t[1]))
    return out


def form_from_bestiary(app, key: str):
    """(rpg.Stats, weapons) for the bestiary record ``key``, or (None, None)."""
    rec = app.mob_stats_json.get(key)
    if not rec:
        return None, None
    rec = copy.deepcopy(rec)   # _mob_stats_to_d_d_stats writes into the record's stats dict
    stats = app._mob_stats_to_d_d_stats(rec)
    weapons = list(app._auto_weapons_from_mob_stats(rec))
    return stats, weapons


def form_from_beast(app, beast: dict):
    """(rpg.Stats, weapons) for a ``beast_forms.json`` entry: the bestiary record of the same
    name when there is one, else the entry's own STR/DEX/CON/AC/HP and first attack."""
    stats, weapons = form_from_bestiary(app, beast.get("name", ""))
    if stats is not None:
        return stats, weapons
    stats = rpg.Stats()
    stats.is_humanoid = False   # a Beast (C18)
    stats.str = int(beast.get("str", 10))
    stats.dex = int(beast.get("dex", 10))
    stats.con = int(beast.get("con", 10))
    stats.base_ac = int(beast.get("ac", 10))
    stats.hp_max = stats.hp_cur = int(beast.get("hp", 1))
    stats.speed_walk = 30
    stats.speed_fly = 60 if beast.get("fly_speed") else 0
    stats.num_attacks = 1
    weapons = [rpg.Weapon(), rpg.Weapon(), rpg.Weapon()]
    attacks = beast.get("attacks") or []
    if attacks:
        a = attacks[0]
        weapons[0] = _dict_to_weapon({
            "name": a.get("name", "Bite"), "type": "melee", "reach_ft": 5, "proficient": True,
            "bonus_damage": int(a.get("bonus", 0)),
            "physical_damage_types": [{"type": a.get("damage_type", "Piercing"),
                                       "num_dice": int(a.get("num_dice", 1)),
                                       "die_size": int(a.get("die_size", 4))}],
        })
        if a.get("condition_rider"):
            weapons[0].condition_rider = a["condition_rider"]
    return stats, weapons


def apply_form(app, idx: int, spell: str, form_name: str, stats, weapons) -> bool:
    ok = app.combat.apply_shape_form(app.bm, idx, spell, form_name, stats, weapons)
    app._flush_combat_log()
    who = app.bm.placed_agents[idx].name if 0 <= idx < len(app.bm.placed_agents) else "?"
    if ok:
        app._combat_log_add(f"{who} becomes a {form_name} ({spell}).")
        app._update_reach()
    else:
        app._combat_log_add(f"{spell}: {who} could not take the {form_name} form.")
    return ok


# ── Shapechange: the form is chosen before the cast ─────────────────────────────────────────

def ask_shapechange_form(app, caster_idx: int, on_pick, on_cancel=None) -> bool:
    """Open the searchable form browser for Shapechange; ``on_pick(key)``. False if no form."""
    forms = shapechange_forms(app, caster_idx)
    if not forms:
        app._combat_log_add("Shapechange: no eligible form in the bestiary.")
        return False
    # The browser draws spell-shaped dicts: the CR rides as the "level" tab (9 = CR 9+).
    app.shape_form_catalogue = [{"name": label, "level": min(9, int(cr))}
                                for label, _key, cr in forms]
    app._ask_actor(caster_idx, "action", f"{app._agent_name(caster_idx)}: Shapechange — choose a form",
                   [(label, (lambda k=key: on_pick(k))) for label, key, _cr in forms],
                   render=FORM_BROWSER_RENDER, on_cancel=on_cancel)
    return True


# ── After the cast ──────────────────────────────────────────────────────────────────────────

def after_cast(app, caster_idx: int, spell_name: str, result, shape_form: str = "") -> None:
    """Called by ``finish_cast`` for a valid cast: transform the caster (Shapechange) or ask a
    Beast for each target (Animal Shapes)."""
    if spell_name == SHAPECHANGE and shape_form:
        stats, weapons = form_from_bestiary(app, shape_form)
        if stats is not None:
            apply_form(app, caster_idx, SHAPECHANGE, shape_form, stats, weapons)
    elif spell_name == ANIMAL_SHAPES:
        targets = []
        for tr in result.target_results:
            if tr.target_idx not in targets:
                targets.append(tr.target_idx)
        ask_animal_shapes_chain(app, caster_idx, targets)


def ask_animal_shapes_chain(app, caster_idx: int, targets: list[int]) -> None:
    """Ask the caster for a Beast for each target in turn (a different form each is allowed)."""
    if not targets:
        return
    beasts = animal_shape_forms()
    if not beasts:
        app._combat_log_add("Animal Shapes: no Beast forms (beast_forms.json).")
        return
    tgt, rest = targets[0], targets[1:]

    def _pick(beast, tgt=tgt, rest=rest):
        stats, weapons = form_from_beast(app, beast)
        apply_form(app, tgt, ANIMAL_SHAPES, beast["name"], stats, weapons)
        ask_animal_shapes_chain(app, caster_idx, rest)

    def _skip(tgt=tgt, rest=rest):
        app._combat_log_add(f"Animal Shapes: {app._agent_name(tgt)} keeps its own shape.")
        ask_animal_shapes_chain(app, caster_idx, rest)

    items = [(f"🐾 {b['name']} (CR {_fmt_cr(float(b.get('cr', 0)))})", (lambda b=b: _pick(b)))
             for b in beasts]
    app._ask_actor(caster_idx, "action", f"Animal Shapes: a Beast for {app._agent_name(tgt)}",
                   items, render="titled", on_cancel=_skip)
