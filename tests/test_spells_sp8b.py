#!/usr/bin/env python3
"""SP8b (plans/ADDRESSING_OPEN_ITEMS.md, D12 as amended 2026-12-10): summon data check.

- Giant Insect: the SRD 5.2 block — AC 11 + level, HP 30 + 10 per level above 4, Speed 40 /
  Climb 40 (Fly 40 Wasp only), Poison Jab reach 10 for 1d6 + 3 + level Piercing + 1d4 Poison,
  half-level Multiattack; the Spider's Web Bolt (ranged 60, 1d10 + 3 + level Bludgeoning) pins
  the target at Speed 0 until the insect's next turn starts (the new SpeedZero rider).
- Arcane Hand: AC 20, HP = the caster's HP maximum, Clenched Fist 5d8 Force +2d8 per slot
  level above 5.
- Create Undead: bestiary Ghouls / Ghasts / Wights / Mummies, kind and count by slot, placed
  one click each; one slot and one action for the group; no concentration.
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
from helpers import compute_summon_loadout, compute_summon_weapons
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle

GUI = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")


def _bestiary():
    with open(os.path.join(GUI, "DND2024_MonsterStats.json")) as f:
        return json.load(f)


def _app(engine, bm, caster):
    """A bare App with only the state the summon path reads."""
    import main
    app = main.App.__new__(main.App)
    app.combat, app.bm = engine, bm
    app.mob_stats_json = _bestiary()
    app.sprites_dir = os.path.join(GUI, "..", "sprites")
    app.sprites = {}
    app.log = []
    app._combat_log_add = app.log.append
    app._sync_spell_effect_cache = lambda: None
    app._load_npc_spells_from_record = lambda *_a: None
    app.pending = None
    app.cast_setup = pending.CastSetup()
    app.combat_active = False
    app.initiative_order = []
    app.summon_hover_cell = None
    app._current_agent_idx = lambda: caster
    app.consumed = []
    app._consume_cast_slot = lambda slot, idx, spell=None: app.consumed.append((slot, idx))
    app._flush_combat_log = lambda: None
    return app


def _caster(engine, bm):
    idx = add_agent_to_battle(engine, bm, create_test_agent("Wizard", 5, 5))
    s = engine.get_agent_stats(bm, idx)
    s.prof_bonus = 3
    s.intel = 16
    s.spellcasting_ability = 3            # INT
    s.hp_max = s.hp_cur = 44
    s.is_npc = False
    s.spell_slots_remaining = [4, 3, 3, 3, 2, 1, 1, 1, 1]
    engine.set_agent_stats(bm, idx, s)
    return idx


def _live(bm, caster, spell):
    return [i for i, pt in enumerate(bm.placed_agents)
            if pt.summoner_idx == caster and pt.summon_spell == spell and not pt.removed_from_play]


def test_giant_insect_block():
    forms = app_summons.SUMMON_SPELL_TO_SPIRIT["Giant Insect"]
    assert set(forms) == {"Centipede", "Spider", "Wasp"}, forms
    for f, b in forms.items():
        assert b["verified"] and b["size"] == "Large", f
        s4, w4 = compute_summon_loadout(b, 4, 3, 3)
        assert (s4["base_ac"], s4["hp_max"], s4["speed_walk"], s4["speed_climb"]) == (15, 30, 40, 40), s4
        assert s4["speed_fly"] == (40 if f == "Wasp" else 0), (f, s4)
        assert s4["num_attacks"] == 2
        assert w4["name"] == "Poison Jab" and w4["reach_ft"] == 10
        assert w4["physical_damage_types"] == [{"type": "Piercing", "num_dice": 1, "die_size": 6}]
        assert w4["magic_damage_types"] == [{"type": "Poison", "num_dice": 1, "die_size": 4}]
        # 1d6 + 3 + level: the engine re-adds the STR mod (+3), bonus_damage carries the rest.
        assert 3 + w4["bonus_damage"] == 7, w4
        assert 3 + w4["bonus_hit"] == 3, "to-hit = the caster's spell attack modifier"
        s6, w6 = compute_summon_loadout(b, 6, 3, 3)
        assert (s6["base_ac"], s6["hp_max"], s6["num_attacks"]) == (17, 50, 3), s6
        assert 3 + w6["bonus_damage"] == 9
        n = len(compute_summon_weapons(b, 4, 3))
        assert n == (2 if f == "Spider" else 1), (f, n)
    web = compute_summon_weapons(forms["Spider"], 5, 3)[1]
    assert web["name"] == "Web Bolt" and web["type"] == "ranged"
    assert web["normal_range_ft"] == 60 and web["long_range_ft"] == 60
    # Ranged → DEX (+1) re-added by the engine: 1d10 + 3 + 5.
    assert 1 + web["bonus_damage"] == 8 and 1 + web["bonus_hit"] == 3, web
    assert web["conditions"][0]["condition_name"] == "SpeedZero"
    print("✅ test_giant_insect_block passed")


def test_arcane_hand_block():
    b = app_summons.SUMMON_SPELL_TO_SPIRIT["Arcane Hand"]["Clenched Fist"]
    s5, w5 = compute_summon_loadout(b, 5, 3, 3, caster_hp_max=44)
    assert (s5["base_ac"], s5["hp_max"]) == (20, 44), s5
    assert w5["magic_damage_types"] == [{"type": "Force", "num_dice": 5, "die_size": 8}], w5
    assert _total_flat(b, w5) == 0
    s7, w7 = compute_summon_loadout(b, 7, 3, 3, caster_hp_max=44)
    assert (s7["base_ac"], s7["hp_max"]) == (20, 44)
    assert w7["magic_damage_types"][0]["num_dice"] == 9, "+2d8 per slot level above 5"
    print("✅ test_arcane_hand_block passed")


def _total_flat(block, w):
    return (block["str"] - 10) // 2 + w["bonus_damage"]


def test_spawn_uses_caster_hp_and_both_spider_attacks():
    bm, engine = setup_battle_map(), setup_combat_engine()
    c = _caster(engine, bm)
    app = _app(engine, bm, c)
    hand = app_summons.SUMMON_SPELL_TO_SPIRIT["Arcane Hand"]["Clenched Fist"]
    sp = types.SimpleNamespace(name="Arcane Hand", requires_concentration=True)
    h = app_summons.spawn_summon(app, c, sp, hand["name"], hand, 5, rpg.Cell(8, 5))
    assert h >= 0
    st = engine.get_agent_stats(bm, h)
    assert st.hp_max == 44 and st.base_ac == 20, (st.hp_max, st.base_ac)
    spider = app_summons.SUMMON_SPELL_TO_SPIRIT["Giant Insect"]["Spider"]
    sp2 = types.SimpleNamespace(name="Giant Insect", requires_concentration=True)
    g = app_summons.spawn_summon(app, c, sp2, spider["name"], spider, 4, rpg.Cell(10, 8))
    assert g >= 0
    names = [w.name for w in engine.get_agent_weapons(bm, g)]
    assert names[:2] == ["Poison Jab", "Web Bolt"], names
    print("✅ test_spawn_uses_caster_hp_and_both_spider_attacks passed")


def _speed_zero(target, source):
    c = rpg.ActiveAgentCondition()
    c.agent_idx, c.caster_idx = target, source
    c.condition_name = "SpeedZero"
    c.turns_remaining = 1
    return c


def test_speed_zero_until_source_turn():
    bm, engine = setup_battle_map(), setup_combat_engine()
    a = add_agent_to_battle(engine, bm, create_test_agent("Insect", 5, 5))
    b = add_agent_to_battle(engine, bm, create_test_agent("Insect2", 9, 9))
    t = add_agent_to_battle(engine, bm, create_test_agent("Target", 7, 7))
    assert engine.can_agent_move(bm, t)
    engine.add_agent_condition(bm, _speed_zero(t, a))
    assert engine.get_agent_conditions(bm, t).speed_zeroed
    assert not engine.can_agent_move(bm, t), "Web Bolt: Speed 0"
    engine.tick_agent_conditions_for_caster(bm, a)        # the insect's next turn starts
    assert engine.can_agent_move(bm, t), "free again at the start of the insect's turn"
    # Two sources: the first ending leaves the second's hold.
    engine.add_agent_condition(bm, _speed_zero(t, a))
    second = _speed_zero(t, b)
    second.turns_remaining = 2
    engine.add_agent_condition(bm, second)
    engine.tick_agent_conditions_for_caster(bm, a)
    assert not engine.can_agent_move(bm, t), "the other insect's Web Bolt still holds"
    engine.tick_agent_conditions_for_caster(bm, b)
    engine.tick_agent_conditions_for_caster(bm, b)
    assert engine.can_agent_move(bm, t)
    print("✅ test_speed_zero_until_source_turn passed")


def test_create_undead_options():
    opts = app_summons.summon_group_options
    assert opts("Create Undead", 6) == [("Ghoul", 3)]
    assert opts("Create Undead", 7) == [("Ghoul", 4)]
    assert opts("Create Undead", 8) == [("Ghoul", 5), ("Ghast", 2), ("Wight", 2)]
    assert opts("Create Undead", 9) == [("Ghoul", 6), ("Ghast", 3), ("Wight", 3), ("Mummy", 2)]
    assert opts("Create Undead", 5) == [] and opts("Fireball", 9) == []
    mobs = _bestiary()
    for lv in (6, 7, 8, 9):
        for m, _n in opts("Create Undead", lv):
            assert m in mobs, m
    assert "Create Undead" not in app_summons.SUMMON_SPELL_TO_SPIRIT, "no invented blocks left"
    print("✅ test_create_undead_options passed")


def test_create_undead_places_group_for_one_slot():
    bm, engine = setup_battle_map(), setup_combat_engine()
    c = _caster(engine, bm)
    spells = json.load(open(os.path.join(GUI, "spells.json")))
    rec = next(s for s in spells if s["name"] == "Create Undead")
    assert not rec["requires_concentration"]
    sp = types.SimpleNamespace(name="Create Undead", requires_concentration=False, range=rec["range"])
    app = _app(engine, bm, c)
    app.combat = types.SimpleNamespace(**{k: getattr(engine, k) for k in dir(engine)
                                          if not k.startswith("__")})
    app.combat.get_agent_spells = lambda _bm, _i: [sp]
    app.pending = pending.Summon("action", 0, 8)
    app_summons.choose_summon_group(app, "Create Undead", "Wight", 2)
    app_summons.resolve_summon(app, rpg.Cell(6, 5))
    assert isinstance(app.pending, pending.Summon) and app.pending.paid, "armed for the next one"
    assert app.pending.remaining == 1 and app.pending.monster == "Wight"
    assert engine.get_agent_stats(bm, c).spell_slots_remaining[7] == 0, "the level-8 slot is spent"
    assert app.consumed == [("action", c)]
    app_summons.resolve_summon(app, rpg.Cell(5, 6))
    assert app.pending is None
    assert app.consumed == [("action", c)], "one action for the whole group"
    assert engine.get_agent_stats(bm, c).spell_slots_remaining[8] == 1, "no second slot"
    live = _live(bm, c, "Create Undead")
    assert len(live) == 2 and all(bm.placed_agents[i].name == "Wight" for i in live), live
    assert not engine.get_agent_conditions(bm, c).concentrating
    print("✅ test_create_undead_places_group_for_one_slot passed")


if __name__ == "__main__":
    test_giant_insect_block()
    test_arcane_hand_block()
    test_spawn_uses_caster_hp_and_both_spider_attacks()
    test_speed_zero_until_source_turn()
    test_create_undead_options()
    test_create_undead_places_group_for_one_slot()
    print("\nAll SP8b tests passed!")
