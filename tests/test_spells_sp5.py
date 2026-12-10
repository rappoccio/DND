#!/usr/bin/env python3
"""
Animal Shapes and Shapechange — ADDRESSING_OPEN_ITEMS.md SP5 (D9).

Both spells ride the Wild Shape machinery through `apply_shape_form`: the form's STR/DEX/CON,
AC, speeds, attacks and damage multipliers replace the creature's; it keeps its own HP and
INT/WIS/CHA, and gains Temporary HP equal to the first form's HP, which vanish when the spell
ends (2024 text, SRD 5.2). The spell's tracked condition ("AnimalShapes" / "Shapechange")
reverts the form when it ends.

* Animal Shapes: Multiple willing creatures within 30 ft, 24 hours, no concentration; a Beast
  form can't cast spells; the target ends it as a Bonus Action (`end_shape_form`).
* Shapechange: self, concentration; Spellcasting is kept; dropping concentration reverts.
* app_transforms: the form lists (beast_forms.json CR ≤ 4; bestiary CR ≤ level, no Construct /
  Undead) and the beast_forms.json fallback when a beast has no bestiary record.
"""

import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
import app_transforms
from test_cantrip_scaling import _spell_dicts, _load_spell, _place, _caster
from test_helpers import setup_battle_map, setup_combat_engine

FIRE = int(rpg.MagicDamage.Fire)


def _cast(engine, bm, caster, name, targets, slot):
    engine.set_agent_spells(bm, caster, [_load_spell(name)])
    a = rpg.SpellAction()
    a.caster_idx = caster
    a.spell_idx = 0
    a.slot_level = slot
    a.target_indices = list(targets)
    return engine.execute_spell(bm, a)


def _party():
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Druid", 5, 5, 1)
    ally = _place(engine, bm, "Fighter", 6, 5, 1)
    foe = _place(engine, bm, "Orc", 5, 8, 2)
    _caster(engine, bm, me, {rpg.CharacterClass.Druid: 17})
    return bm, engine, me, ally, foe


def _form(str_=19, dex=10, con=16, ac=11, hp=34, walk=40, fly=0, attacks=2):
    s = rpg.Stats()
    s.str, s.dex, s.con = str_, dex, con
    s.base_ac = ac
    s.hp_max = s.hp_cur = hp
    s.speed_walk, s.speed_fly, s.speed_swim, s.speed_burrow = walk, fly, 0, 0
    s.num_attacks = attacks
    return s


def _claw():
    w = rpg.Weapon()
    w.name = "Claw"
    return [w, rpg.Weapon(), rpg.Weapon()]


def _snapshot(engine, bm, idx):
    s = engine.get_agent_stats(bm, idx)
    return dict(str=s.str, dex=s.dex, con=s.con, intel=s.intel, wis=s.wis, cha=s.cha,
                hp=s.hp_cur, ac=engine.calculate_ac(bm, idx),
                speeds=(s.speed_walk, s.speed_fly, s.speed_swim, s.speed_burrow),
                attacks=s.num_attacks, fire=s.magic_damage_multipliers[FIRE],
                weapon=engine.get_agent_weapons(bm, idx)[0].name)


def _has_condition(engine, idx, name):
    return any(c.agent_idx == idx and c.condition_name == name
               for c in engine.active_agent_conditions)


# ── spells.json ─────────────────────────────────────────────────────────────

def test_json():
    d = next(x for x in _spell_dicts() if x["name"] == "Animal Shapes")
    assert d["type"] == "Help" and d["geometry"] == "Multiple" and d["range"] == 30
    assert not d["requires_concentration"] and d["duration"] == 14400
    assert d["conditions"][0]["condition_name"] == "AnimalShapes"
    d = next(x for x in _spell_dicts() if x["name"] == "Shapechange")
    assert d["type"] == "Help" and d["range"] == 0 and d["requires_concentration"]
    assert d["conditions"][0]["condition_name"] == "Shapechange"
    print("✅ test_json passed")


# ── Animal Shapes ───────────────────────────────────────────────────────────

def test_animal_shapes_form_and_revert():
    bm, engine, me, ally, foe = _party()
    before = _snapshot(engine, bm, ally)
    r = _cast(engine, bm, me, "Animal Shapes", [me, ally], 8)
    assert r.valid
    assert _has_condition(engine, ally, "AnimalShapes")

    assert engine.apply_shape_form(bm, ally, "Animal Shapes", "Brown Bear", _form(), _claw())
    s = engine.get_agent_stats(bm, ally)
    assert s.wild_shape_active and s.wild_shape_form_name == "Brown Bear"
    assert s.transform_spell == "Animal Shapes"
    now = _snapshot(engine, bm, ally)
    assert (now["str"], now["dex"], now["con"]) == (19, 10, 16)
    assert (now["intel"], now["wis"], now["cha"]) == (before["intel"], before["wis"], before["cha"])
    assert now["hp"] == before["hp"], "keeps its own Hit Points"
    assert now["ac"] == 11, now["ac"]
    assert now["speeds"] == (40, 0, 0, 0) and now["attacks"] == 2 and now["weapon"] == "Claw"
    assert s.temp_hp == 34 and s.transform_thp == 34, "THP = the form's HP"

    # A Beast form can't cast spells.
    engine.set_agent_spells(bm, ally, [_load_spell("Fire Bolt")])
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level, a.target_indices = ally, 0, 0, [foe]
    assert not engine.execute_spell(bm, a).valid

    # The target ends it as a Bonus Action: everything comes back, the THP vanish.
    assert engine.end_shape_form(bm, ally)
    s = engine.get_agent_stats(bm, ally)
    assert not s.wild_shape_active and s.transform_spell == "" and s.temp_hp == 0
    assert _snapshot(engine, bm, ally) == before
    assert not _has_condition(engine, ally, "AnimalShapes")
    print("✅ test_animal_shapes_form_and_revert passed")


def test_animal_shapes_ends_with_the_spell():
    bm, engine, me, ally, foe = _party()
    before = _snapshot(engine, bm, ally)
    assert _cast(engine, bm, me, "Animal Shapes", [ally], 8).valid
    engine.apply_shape_form(bm, ally, "Animal Shapes", "Wolf", _form(hp=11, walk=40), _claw())
    cid = next(c.condition_id for c in engine.active_agent_conditions
               if c.agent_idx == ally and c.condition_name == "AnimalShapes")
    engine.remove_agent_condition(bm, cid)
    assert not engine.get_agent_stats(bm, ally).wild_shape_active
    assert _snapshot(engine, bm, ally) == before
    print("✅ test_animal_shapes_ends_with_the_spell passed")


def test_reshape_keeps_first_thp():
    bm, engine, me, ally, foe = _party()
    assert _cast(engine, bm, me, "Animal Shapes", [ally], 8).valid
    engine.apply_shape_form(bm, ally, "Animal Shapes", "Brown Bear", _form(hp=34), _claw())
    s = engine.get_agent_stats(bm, ally)
    s.temp_hp = 20            # took 14 damage on the bear's THP
    engine.set_agent_stats(bm, ally, s)
    engine.apply_shape_form(bm, ally, "Animal Shapes", "Giant Eagle", _form(hp=26, fly=80), _claw())
    s = engine.get_agent_stats(bm, ally)
    assert s.wild_shape_form_name == "Giant Eagle" and s.speed_fly == 80
    assert s.transform_thp == 34 and s.temp_hp == 20, (s.transform_thp, s.temp_hp)
    print("✅ test_reshape_keeps_first_thp passed")


# ── Shapechange ─────────────────────────────────────────────────────────────

def test_shapechange_concentration():
    bm, engine, me, ally, foe = _party()
    before = _snapshot(engine, bm, me)
    # One spell list for the whole test: concentration is found by the spell's index.
    engine.set_agent_spells(bm, me, [_load_spell("Shapechange"), _load_spell("Fire Bolt")])
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level, a.target_indices = me, 0, 9, [me]
    assert engine.execute_spell(bm, a).valid
    assert _has_condition(engine, me, "Shapechange")
    dragon = _form(str_=23, dex=10, con=21, ac=19, hp=178, walk=40, fly=80, attacks=3)
    dragon.set_magic_damage_multiplier(rpg.MagicDamage.Fire, 0.0)
    assert engine.apply_shape_form(bm, me, "Shapechange", "Adult Red Dragon", dragon, _claw())
    now = _snapshot(engine, bm, me)
    assert now["ac"] == 19 and now["speeds"] == (40, 80, 0, 0) and now["attacks"] == 3
    assert now["fire"] == 0.0 and now["intel"] == before["intel"]

    # Spellcasting is kept.
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level, a.target_indices = me, 1, 0, [foe]
    assert engine.execute_spell(bm, a).valid

    # Dropping concentration ends the spell and the form.
    engine.drop_concentration(bm, me)
    s = engine.get_agent_stats(bm, me)
    assert not s.wild_shape_active and s.temp_hp == 0
    assert _snapshot(engine, bm, me) == before
    print("✅ test_shapechange_concentration passed")


# ── app_transforms ──────────────────────────────────────────────────────────

class _FakeApp:
    def __init__(self, engine, bm, mobs):
        self.combat, self.bm, self.mob_stats_json = engine, bm, mobs


def test_form_lists():
    assert app_transforms.parse_cr("1/8") == 0.125 and app_transforms.parse_cr("5") == 5.0
    beasts = app_transforms.animal_shape_forms()
    assert beasts and all(float(b["cr"]) <= 4 for b in beasts)

    bm, engine, me, ally, foe = _party()
    with open(os.path.join(os.path.dirname(app_transforms.__file__), "DND2024_MonsterStats.json")) as f:
        mobs = json.load(f)
    app = _FakeApp(engine, bm, mobs)
    s = engine.get_agent_stats(bm, me)
    s.char_level = 5
    engine.set_agent_stats(bm, me, s)
    forms = app_transforms.shapechange_forms(app, me)
    assert forms and all(cr <= 5 for _l, _k, cr in forms)
    kinds = {mobs[k]["meta"]["type"].split()[0].lower() for _l, k, _c in forms}
    assert "construct" not in kinds and "undead" not in kinds
    assert any(k == "Brown Bear" for _l, k, _c in forms)
    print("✅ test_form_lists passed")


def test_beast_fallback_form():
    bm, engine, me, ally, foe = _party()
    app = _FakeApp(engine, bm, {})       # no bestiary record → beast_forms.json's own numbers
    wolf = next(b for b in app_transforms.load_beast_forms() if b["name"] == "Wolf")
    st, weapons = app_transforms.form_from_beast(app, wolf)
    assert (st.str, st.dex, st.con, st.base_ac, st.hp_max) == (12, 15, 12, 13, 11)
    assert weapons[0].name == "Bite"
    print("✅ test_beast_fallback_form passed")


if __name__ == "__main__":
    test_json()
    test_animal_shapes_form_and_revert()
    test_animal_shapes_ends_with_the_spell()
    test_reshape_keeps_first_thp()
    test_shapechange_concentration()
    test_form_lists()
    test_beast_fallback_form()
    print("\nAll SP5 tests passed.")
