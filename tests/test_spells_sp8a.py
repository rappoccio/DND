#!/usr/bin/env python3
"""SP8a (plans/ADDRESSING_OPEN_ITEMS.md, D11 as amended 2026-12-10): Find Steed and Find Familiar.

- Find Steed: three summons.json forms (Celestial / Fey / Fiend), the SRD 5.2 Otherworldly Steed
  scaled by the slot: AC 10 + level, HP 5 + 10 per level, 1d8 + level of the type's damage,
  Fly 60 only from a level-4 slot. Not concentration; a recast replaces the earlier steed.
- Find Familiar: the SRD CR 0 beasts from the bestiary; it can't attack; a recast replaces it.
- dropConcentration dismisses only the summons of the dropped spell, so a steed (or a Primal
  Companion, a Pact familiar) survives its caster dropping Bless.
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
from helpers import compute_summon_loadout
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle

GUI = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")


def _bestiary():
    with open(os.path.join(GUI, "DND2024_MonsterStats.json")) as f:
        return json.load(f)


def _app(engine, bm):
    """A bare App with only the state the summon path reads."""
    import main
    app = main.App.__new__(main.App)
    app.combat, app.bm = engine, bm
    app.mob_stats_json = _bestiary()
    app.sprites_dir = os.path.join(GUI, "..", "sprites")
    app.log = []
    app._combat_log_add = app.log.append
    app._sync_spell_effect_cache = lambda: None
    app._load_npc_spells_from_record = lambda *_a: None   # CR 0 beasts cast nothing
    return app


def _caster(engine, bm):
    idx = add_agent_to_battle(engine, bm, create_test_agent("Paladin", 5, 5))
    s = engine.get_agent_stats(bm, idx)
    s.prof_bonus = 3
    s.cha = 16
    engine.set_agent_stats(bm, idx, s)
    return idx


def _sp(name, conc=False):
    return types.SimpleNamespace(name=name, requires_concentration=conc)


def _live(bm, caster, spell):
    return [i for i, pt in enumerate(bm.placed_agents)
            if pt.summoner_idx == caster and pt.summon_spell == spell and not pt.removed_from_play]


def test_steed_data():
    forms = app_summons.SUMMON_SPELL_TO_SPIRIT["Find Steed"]
    assert set(forms) == {"Celestial", "Fey", "Fiend"}, forms
    types_ = {f: b["attack"]["damage_type"] for f, b in forms.items()}
    assert types_ == {"Celestial": "Radiant", "Fey": "Psychic", "Fiend": "Necrotic"}, types_
    b = forms["Celestial"]
    s2, w2 = compute_summon_loadout(b, 2, 3, 3)
    assert (s2["base_ac"], s2["hp_max"], s2["speed_walk"], s2["speed_fly"]) == (12, 25, 60, 0), s2
    assert s2["num_attacks"] == 1
    # 1d8 + spell level: the STR mod (+4) the engine adds is cancelled by bonus_damage.
    assert 4 + w2["bonus_damage"] == 2, w2
    assert w2["magic_damage_types"][0]["die_size"] == 8
    s4, w4 = compute_summon_loadout(b, 4, 3, 3)
    assert (s4["base_ac"], s4["hp_max"], s4["speed_fly"]) == (14, 45, 60), s4
    assert 4 + w4["bonus_damage"] == 4
    print("✅ test_steed_data passed")


def test_familiar_forms():
    mobs = _bestiary()
    forms = app_summons.SUMMON_SPELL_TO_BESTIARY_FORMS["Find Familiar"]
    assert len(forms) == 11
    for f in forms:
        assert f in mobs, f"{f} missing from the bestiary"
        assert str(mobs[f]["meta"].get("cr", "")) in ("0", "0.0"), (f, mobs[f]["meta"].get("cr"))
    print("✅ test_familiar_forms passed")


def test_steed_spawn_and_recast_replaces():
    bm, engine = setup_battle_map(), setup_combat_engine()
    c = _caster(engine, bm)
    app = _app(engine, bm)
    block = app_summons.SUMMON_SPELL_TO_SPIRIT["Find Steed"]["Fiend"]
    first = app_summons.spawn_summon(app, c, _sp("Find Steed"), block["name"], block, 2,
                                     rpg.Cell(8, 5))
    assert first >= 0
    st = engine.get_agent_stats(bm, first)
    assert st.base_ac == 12 and st.hp_max == 25 and st.speed_fly == 0
    assert not engine.get_agent_conditions(bm, c).concentrating, "Find Steed is not concentration"
    second = app_summons.spawn_summon(app, c, _sp("Find Steed"), block["name"], block, 4,
                                      rpg.Cell(8, 8))
    assert second >= 0 and bm.is_agent_removed_from_play(first), "a recast replaces the steed"
    assert _live(bm, c, "Find Steed") == [second]
    assert engine.get_agent_stats(bm, second).speed_fly == 60
    print("✅ test_steed_spawn_and_recast_replaces passed")


def test_familiar_cannot_attack_and_recast_replaces():
    bm, engine = setup_battle_map(), setup_combat_engine()
    c = _caster(engine, bm)
    app = _app(engine, bm)
    first = app_summons.spawn_summon(app, c, _sp("Find Familiar"), "Owl", None, 1, rpg.Cell(6, 6))
    assert first >= 0
    assert engine.get_agent_stats(bm, first).num_attacks == 0
    assert not app._has_real_weapons(engine.get_agent_weapons(bm, first)), "a familiar has no attack"
    second = app_summons.spawn_summon(app, c, _sp("Find Familiar"), "Cat", None, 1, rpg.Cell(7, 7))
    assert bm.is_agent_removed_from_play(first)
    assert _live(bm, c, "Find Familiar") == [second]
    print("✅ test_familiar_cannot_attack_and_recast_replaces passed")


def test_concentration_drop_spares_other_summons():
    bm, engine = setup_battle_map(), setup_combat_engine()
    c = _caster(engine, bm)
    app = _app(engine, bm)
    block = app_summons.SUMMON_SPELL_TO_SPIRIT["Find Steed"]["Celestial"]
    steed = app_summons.spawn_summon(app, c, _sp("Find Steed"), block["name"], block, 2,
                                     rpg.Cell(8, 5))
    dragon_block = app_summons.SUMMON_SPELL_TO_SPIRIT["Summon Dragon"]["Draconic"]
    dragon = app_summons.spawn_summon(app, c, _sp("Summon Dragon", conc=True), "Draconic Spirit",
                                      dragon_block, 5, rpg.Cell(5, 9))
    assert engine.get_agent_conditions(bm, c).concentrating_on == "Summon Dragon"
    # Bless replaces Summon Dragon: the dragon goes, the steed stays.
    app._drop_concentration_for_agent(c)
    assert bm.is_agent_removed_from_play(dragon)
    assert not bm.is_agent_removed_from_play(steed)
    cond = engine.get_agent_conditions(bm, c)
    cond.concentrating, cond.concentrating_on = True, "Bless"
    engine.set_agent_conditions(bm, c, cond)
    engine.drop_concentration(bm, c)
    assert not bm.is_agent_removed_from_play(steed), "dropping Bless leaves the steed"
    print("✅ test_concentration_drop_spares_other_summons passed")


if __name__ == "__main__":
    test_steed_data()
    test_familiar_forms()
    test_steed_spawn_and_recast_replaces()
    test_familiar_cannot_attack_and_recast_replaces()
    test_concentration_drop_spares_other_summons()
    print("\nAll SP8a tests passed!")
