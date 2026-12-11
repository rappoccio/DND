#!/usr/bin/env python3
"""SP8c (plans/ADDRESSING_OPEN_ITEMS.md, D12 as amended 2026-12-10): Conjure Elemental and
Conjure Celestial spawn the SRD bestiary Air/Earth/Fire/Water Elemental and Couatl (unscaled)
instead of invented summons.json blocks, and the summon gains Engulf:

- one creature within 5 ft makes a DEX save against the summoner's spell save DC; on a failure
  it takes 8d8 of the spirit's type and is Restrained (Air Lightning, Earth Thunder, Fire Fire,
  Water Cold; Celestial Radiant), +1d8 per slot level above the spell's base;
- at the start of each of its turns it repeats the save: a failure deals 4d8 (+1d8 per level
  above base), a success ends it;
- one creature at a time, and the hold ends when the summon is dismissed.
"""

import json
import os
import sys
import types

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

import rpg_battle_map as rpg
import app_summons
import pending
from helpers import _dict_to_spell
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle
from test_spells_sp8b import GUI, _app, _bestiary, _caster, _live


def _restrained_by(engine, holder):
    return [c for c in engine.active_agent_conditions
            if c.caster_idx == holder and c.condition_name == "Restrained"]


def _engulfer(engine, bm, dc, damage_type="Fire", slot=5, base=5):
    """A stand-in summon at (5,5) holding only Engulf, a tough target beside it and another a
    step further. Returns (summon, target, other)."""
    s = add_agent_to_battle(engine, bm, create_test_agent("Elemental", 5, 5))
    out = []
    for col, row in ((6, 5), (5, 6)):
        t = add_agent_to_battle(engine, bm, create_test_agent("Target", col, row))
        st = engine.get_agent_stats(bm, t)
        st.hp_max = st.hp_cur = 500
        st.dex = 10
        engine.set_agent_stats(bm, t, st)
        bm.set_agent_faction(t, 2)
        out.append(t)
    # After the targets: adding an agent rebuilds the board's agents and their spell lists.
    engine.set_agent_spells(bm, s, [_dict_to_spell(
        app_summons.engulf_spell_dict(damage_type, slot, base, dc))])
    return s, out[0], out[1]


def _engulf(engine, bm, summon, target):
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level = summon, 0, 0
    a.target_indices = [target]
    o = bm.placed_agents[target].origin
    a.aoe_col, a.aoe_row = o.col, o.row
    engine.begin_turn(bm, summon)
    return engine.execute_spell(bm, a)


def test_registry_uses_bestiary_blocks():
    forms = app_summons.SUMMON_SPELL_TO_BESTIARY_FORMS
    assert forms["Conjure Elemental"] == ["Air Elemental", "Earth Elemental",
                                          "Fire Elemental", "Water Elemental"]
    assert forms["Conjure Celestial"] == ["Couatl"]
    mobs = _bestiary()
    for spell in ("Conjure Elemental", "Conjure Celestial"):
        for m in forms[spell]:
            assert m in mobs, m
        assert spell not in app_summons.SUMMON_SPELL_TO_SPIRIT, "no invented blocks left"
    types_ = {m: t for _b, tbl in app_summons.ENGULF_SUMMONS.values() for m, t in tbl.items()}
    assert types_ == {"Air Elemental": "Lightning", "Earth Elemental": "Thunder",
                      "Fire Elemental": "Fire", "Water Elemental": "Cold", "Couatl": "Radiant"}
    assert app_summons.ENGULF_SUMMONS["Conjure Elemental"][0] == 5
    assert app_summons.ENGULF_SUMMONS["Conjure Celestial"][0] == 7
    print("✅ test_registry_uses_bestiary_blocks passed")


def test_engulf_spell_upcast():
    d = app_summons.engulf_spell_dict("Cold", 7, 5, 15)
    sp = _dict_to_spell(d)
    assert sp.name == "Engulf" and sp.level == 0 and sp.range == 5
    assert sp.attack_type == rpg.SpellAttack.Save and sp.save_ability == rpg.SaveAbility.SaveDex
    assert sp.fixed_save_dc == 15 and sp.engulfs
    roll = sp.magic_damage_rolls[0]
    assert (roll.type, roll.num_dice, roll.die_size) == (rpg.MagicDamage.Cold, 10, 8), "8d8 + 2d8"
    c = sp.conditions[0]
    assert c.condition_name == "Restrained" and c.requires_save
    assert (c.dot_dice, c.dot_die_size, c.dot_damage_type) == (6, 8, rpg.MagicDamage.Cold), "4d8 + 2d8"
    assert c.dot_on_failed_save
    print("✅ test_engulf_spell_upcast passed")


def test_conjure_elemental_spawns_fire_elemental_with_engulf():
    bm, engine = setup_battle_map(), setup_combat_engine()
    c = _caster(engine, bm)
    dc = engine.spell_save_dc(bm, c)
    assert dc == 8 + 3 + 3, dc
    rec = next(s for s in json.load(open(os.path.join(GUI, "spells.json")))
               if s["name"] == "Conjure Elemental")
    sp = types.SimpleNamespace(name="Conjure Elemental", requires_concentration=True,
                               range=rec["range"])
    app = _app(engine, bm, c)
    app.combat = types.SimpleNamespace(**{k: getattr(engine, k) for k in dir(engine)
                                          if not k.startswith("__")})
    app.combat.get_agent_spells = lambda _bm, _i: [sp]
    app.pending = pending.Summon("action", 0, 6)
    app_summons.choose_summon_monster(app, "Conjure Elemental", "Fire Elemental")
    app_summons.resolve_summon(app, rpg.Cell(7, 5))
    live = _live(bm, c, "Conjure Elemental")
    assert len(live) == 1 and bm.placed_agents[live[0]].name == "Fire Elemental", live
    e = live[0]
    mob = _bestiary()["Fire Elemental"]
    assert engine.get_agent_stats(bm, e).hp_max == engine.get_agent_stats(bm, e).hp_cur
    assert mob, "the bestiary block exists"
    engulf = [s for s in engine.get_agent_spells(bm, e) if s.name == "Engulf"]
    assert len(engulf) == 1
    g = engulf[0]
    assert g.fixed_save_dc == dc and g.engulfs
    assert (g.magic_damage_rolls[0].type, g.magic_damage_rolls[0].num_dice) == (rpg.MagicDamage.Fire, 9)
    assert g.conditions[0].dot_dice == 5
    cond = engine.get_agent_conditions(bm, c)
    assert cond.concentrating and cond.concentrating_on == "Conjure Elemental"
    assert engine.get_agent_stats(bm, c).spell_slots_remaining[5] == 0, "the level-6 slot is spent"
    print("✅ test_conjure_elemental_spawns_fire_elemental_with_engulf passed")


def test_engulf_fail_restrains_and_damages():
    bm, engine = setup_battle_map(), setup_combat_engine()
    s, t, other = _engulfer(engine, bm, dc=40)
    r = _engulf(engine, bm, s, t)
    assert r.valid
    assert engine.get_agent_stats(bm, t).hp_cur < 500, "8d8 on the failed save"
    assert engine.get_agent_conditions(bm, t).restrained
    held = _restrained_by(engine, s)
    assert len(held) == 1 and held[0].save_dc == 40 and held[0].dot_on_failed_save
    # One creature at a time.
    hp_other = engine.get_agent_stats(bm, other).hp_cur
    r2 = _engulf(engine, bm, s, other)
    assert not r2.valid, "already holding a creature"
    assert not engine.get_agent_conditions(bm, other).restrained
    assert engine.get_agent_stats(bm, other).hp_cur == hp_other
    # The target's turn: it fails the repeat save (DC 40) and takes the 4d8.
    hp = engine.get_agent_stats(bm, t).hp_cur
    engine.begin_turn(bm, t)
    assert engine.get_agent_stats(bm, t).hp_cur < hp, "4d8 on the failed repeat save"
    assert engine.get_agent_conditions(bm, t).restrained
    print("✅ test_engulf_fail_restrains_and_damages passed")


def test_engulf_repeat_save_success_ends_without_damage():
    bm, engine = setup_battle_map(), setup_combat_engine()
    s, t, other = _engulfer(engine, bm, dc=40)
    assert _engulf(engine, bm, s, t).valid
    held = _restrained_by(engine, s)[0]
    # Swap the hold for one at DC 1, which the repeat save always beats.
    engine.remove_agent_condition(bm, held.condition_id)
    easy = rpg.ActiveAgentCondition()
    for f in ("agent_idx", "caster_idx", "spell_idx", "condition_name", "turns_remaining",
              "save_ability", "save_repeat_turns", "dot_dice", "dot_die_size",
              "dot_damage_type", "dot_on_failed_save"):
        setattr(easy, f, getattr(held, f))
    easy.save_dc = 1
    engine.add_agent_condition(bm, easy)
    cs = engine.get_agent_conditions(bm, t)
    cs.restrained = True
    engine.set_agent_conditions(bm, t, cs)
    hp = engine.get_agent_stats(bm, t).hp_cur
    engine.begin_turn(bm, t)
    assert engine.get_agent_stats(bm, t).hp_cur == hp, "no damage on a success"
    assert not _restrained_by(engine, s)
    assert not engine.get_agent_conditions(bm, t).restrained
    # Free again: the summon may engulf the other creature.
    assert _engulf(engine, bm, s, other).valid
    print("✅ test_engulf_repeat_save_success_ends_without_damage passed")


def test_dot_on_failed_save_does_not_tick_every_turn():
    """The ordinary start-of-turn DoT skips an Engulf hold (it lands only on a failed save)."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    s, t, _o = _engulfer(engine, bm, dc=40)
    assert _engulf(engine, bm, s, t).valid
    held = _restrained_by(engine, s)[0]
    # A hold whose repeat save is off: no save → no damage at all.
    engine.remove_agent_condition(bm, held.condition_id)
    quiet = rpg.ActiveAgentCondition()
    for f in ("agent_idx", "caster_idx", "spell_idx", "condition_name", "turns_remaining",
              "save_ability", "save_dc", "dot_dice", "dot_die_size", "dot_damage_type",
              "dot_on_failed_save"):
        setattr(quiet, f, getattr(held, f))
    quiet.save_repeat_turns = -1
    engine.add_agent_condition(bm, quiet)
    hp = engine.get_agent_stats(bm, t).hp_cur
    engine.begin_turn(bm, t)
    assert engine.get_agent_stats(bm, t).hp_cur == hp
    print("✅ test_dot_on_failed_save_does_not_tick_every_turn passed")


def test_dismissing_the_summon_frees_the_target():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = add_agent_to_battle(engine, bm, create_test_agent("Druid", 3, 5))
    s, t, _o = _engulfer(engine, bm, dc=40)
    bm.set_agent_summoner_idx(s, caster)
    bm.set_agent_summon_spell(s, "Conjure Elemental")
    cc = engine.get_agent_conditions(bm, caster)
    cc.concentrating, cc.concentrating_on = True, "Conjure Elemental"
    engine.set_agent_conditions(bm, caster, cc)
    assert _engulf(engine, bm, s, t).valid
    assert engine.get_agent_conditions(bm, t).restrained
    res = engine.drop_concentration(bm, caster)
    assert s in list(res.dismissed_summons)
    assert bm.placed_agents[s].removed_from_play
    assert not _restrained_by(engine, s)
    assert not engine.get_agent_conditions(bm, t).restrained
    print("✅ test_dismissing_the_summon_frees_the_target passed")


if __name__ == "__main__":
    test_registry_uses_bestiary_blocks()
    test_engulf_spell_upcast()
    test_conjure_elemental_spawns_fire_elemental_with_engulf()
    test_engulf_fail_restrains_and_damages()
    test_engulf_repeat_save_success_ends_without_damage()
    test_dot_on_failed_save_does_not_tick_every_turn()
    test_dismissing_the_summon_frees_the_target()
    print("\nAll SP8c tests passed!")
