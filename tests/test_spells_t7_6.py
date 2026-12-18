#!/usr/bin/env python3
"""
Spell Tiers 6–7, step T7.6 (plans/SPELL_IMPLEMENTATION_PLAN.md, decision S6): Mystic Arcanum.

  - A GrantedSpell with source "arcanum", uses 1, unlocked by Warlock *class* level
    (unlock_class) 11/13/15/17, not by character level.
  - Cast once per Long Rest at its own level, no slot; a short rest and Magical Cunning don't
    refill it; an upcast is refused, and so is a slot cast when the caster has that slot.
  - party_gen: one spell per 6b.1 band, picked by a seeded stream; the DDB importer turns a
    Warlock's 6th–9th-level spells into arcana; the grants survive the agent-JSON loader.
"""

import os
import random
import sys

GUI_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
TOOLS_DIR = os.path.join(os.path.dirname(GUI_DIR), "tools")
sys.path.insert(0, GUI_DIR)
sys.path.insert(0, TOOLS_DIR)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg
import helpers
import party_gen
from agent_loader import dict_to_stats
from test_helpers import setup_battle_map, create_test_agent, add_agent_to_battle

CATALOG = dict(party_gen.data().spells)
WARLOCK = int(rpg.CharacterClass.Warlock)


def _arcanum(name, unlock):
    g = rpg.GrantedSpell()
    g.name, g.source, g.unlock_level, g.uses = name, "arcanum", unlock, 1
    g.unlock_class = WARLOCK
    return g


def _scene(warlock_level=11, slots=None):
    """A Warlock caster with the 6th-level arcanum Mental Prison (and a 7th, Finger of Death,
    unlocked at 13) against a tough target."""
    bm = setup_battle_map()
    engine = rpg.CombatEngine(7)
    c = add_agent_to_battle(engine, bm, create_test_agent("Lock", 4, 5), hp=80, cha=20)
    t = add_agent_to_battle(engine, bm, create_test_agent("Tgt", 6, 5), hp=500, intel=1)
    bm.set_agent_faction(t, 1)
    s = engine.get_agent_stats(bm, c)
    s.set_class_level(rpg.CharacterClass.Warlock, warlock_level)
    s.is_npc, s.can_cast_spell, s.spellcasting_ability = False, True, 5
    if slots is not None:
        s.spell_slots_max = list(slots)
    s.spell_slots_remaining = list(s.spell_slots_max)
    s.granted_spells = [_arcanum("Mental Prison", 11), _arcanum("Finger of Death", 13)]
    engine.set_agent_stats(bm, c, s)
    engine.set_agent_spells(bm, c, [])
    helpers.sync_item_spells(engine, bm, c, CATALOG)
    return bm, engine, c, t


def _idx(engine, bm, c, name):
    return next(i for i, sp in enumerate(engine.get_agent_spells(bm, c)) if sp.name == name)


def _cast(engine, bm, c, t, slot_level=0, use_grant=False):
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level = c, _idx(engine, bm, c, "Mental Prison"), slot_level
    a.target_indices = [t]
    a.use_grant = use_grant
    engine.begin_turn(bm, c)
    return engine.execute_spell(bm, a)


def _castable(engine, bm, c):
    spells = engine.get_agent_spells(bm, c)
    return {spells[i].name for i in engine.available_castable_spells(bm, c)}


def test_unlocks_by_warlock_level():
    s = rpg.Stats()
    s.set_class_level(rpg.CharacterClass.Warlock, 12)
    s.add_class_level(rpg.CharacterClass.Fighter, 3)
    s.granted_spells = [_arcanum("Mental Prison", 11), _arcanum("Finger of Death", 13)]
    assert s.char_level == 15
    assert s.unlocked_granted_spell_names() == ["Mental Prison"], \
        "Warlock 12 unlocks the 6th-level arcanum only, whatever the character level"
    assert s.is_arcanum_spell("Mental Prison") and not s.is_arcanum_spell("Finger of Death")
    assert s.granted_free_left("Mental Prison") == 1
    print("✅ test_unlocks_by_warlock_level passed")


def test_one_cast_per_long_rest_no_slot():
    bm, engine, c, t = _scene()
    names = [sp.name for sp in engine.get_agent_spells(bm, c) if sp.granted]
    assert names == ["Mental Prison"], names
    slots0 = list(engine.get_agent_stats(bm, c).spell_slots_remaining)
    assert "Mental Prison" in _castable(engine, bm, c)
    r = _cast(engine, bm, c, t)                    # slot 0: the arcanum use, as automation passes
    assert r.valid
    s = engine.get_agent_stats(bm, c)
    assert list(s.spell_slots_remaining) == slots0, "no pact slot spent"
    assert s.granted_free_left("Mental Prison") == 0
    assert "Mental Prison" not in _castable(engine, bm, c), "spent until a Long Rest"
    assert not _cast(engine, bm, c, t, use_grant=True).valid
    assert not _cast(engine, bm, c, t, slot_level=6).valid, "no slot casts it"
    engine.apply_short_rest(bm)
    engine.use_magical_cunning(bm, c)
    assert engine.get_agent_stats(bm, c).granted_free_left("Mental Prison") == 0, \
        "a short rest and Magical Cunning don't touch it"
    engine.apply_long_rest(bm)
    assert engine.get_agent_stats(bm, c).granted_free_left("Mental Prison") == 1
    assert "Mental Prison" in _castable(engine, bm, c)
    print("✅ test_one_cast_per_long_rest_no_slot passed")


def test_no_upcast_and_no_slot_cast():
    # A caster that does hold 6th and 7th slots (a multiclass caster) still can't use them.
    bm, engine, c, t = _scene(slots=[4, 3, 3, 3, 2, 1, 1, 0, 0])
    assert not _cast(engine, bm, c, t, slot_level=7).valid, "no upcasting"
    assert not _cast(engine, bm, c, t, slot_level=6).valid, "a slot cast is refused"
    assert engine.get_agent_stats(bm, c).granted_free_left("Mental Prison") == 1, "nothing spent"
    r = _cast(engine, bm, c, t, use_grant=True)
    assert r.valid
    s = engine.get_agent_stats(bm, c)
    assert list(s.spell_slots_remaining) == [4, 3, 3, 3, 2, 1, 1, 0, 0], "the slots stay"
    assert "Mental Prison" not in _castable(engine, bm, c), "the 6th slot doesn't make it castable"
    print("✅ test_no_upcast_and_no_slot_cast passed")


def test_party_gen_picks_from_the_bands():
    rec = party_gen.build_pc("Warlock.Fiend", "MT", 17)
    grants = rec["stats"]["granted_spells"]
    bands = party_gen.subclasses()["Warlock.Fiend"]["arcanum"]
    assert [g["unlock_level"] for g in grants] == [11, 13, 15, 17]
    for g, lvl in zip(grants, (6, 7, 8, 9)):
        assert g["name"] in bands[str(lvl)] and CATALOG[g["name"]]["level"] == lvl, g
        assert (g["source"], g["uses"], g["unlock_class"]) == ("arcanum", 1, WARLOCK)
    assert party_gen.build_pc("Warlock.Fiend", "MT", 17) == rec, "deterministic"
    assert len(party_gen.build_pc("Warlock.Fiend", "MT", 12)["stats"]["granted_spells"]) == 1
    assert "granted_spells" not in party_gen.build_pc("Warlock.Fiend", "MT", 10)["stats"]
    # Both spells of a two-spell band come up across seeds; the pick doesn't depend on level.
    picks = {party_gen.arcanum_grants("Warlock.Fiend", 11, random.Random(i))[0]["name"]
             for i in range(40)}
    assert picks == {"Investiture of Flame", "Summon Fiend"}, picks
    for i in range(10):
        lo = party_gen.arcanum_grants("Warlock.Fiend", 11, random.Random(i))
        hi = party_gen.arcanum_grants("Warlock.Fiend", 17, random.Random(i))
        assert lo[0] == hi[0]
    # Every band spell is in spells.json at its band's level.
    for key, sc in party_gen.subclasses().items():
        for lvl, band in (sc.get("arcanum") or {}).items():
            for n in band:
                assert CATALOG[n]["level"] == int(lvl), (key, n)
    # generate_party is still a pure function of the seed.
    assert party_gen.generate_party(5, level=17) == party_gen.generate_party(5, level=17)
    print(f"✅ test_party_gen_picks_from_the_bands passed {[g['name'] for g in grants]}")


def test_loader_keeps_the_grants():
    rec = party_gen.build_pc("Warlock.Archfey", "CC", 13)
    s = dict_to_stats(rec["stats"])
    got = [(g.name, g.source, g.unlock_level, g.uses, g.unlock_class)
           for g in s.granted_spells if g.source == "arcanum"]
    assert got == [("Mental Prison", "arcanum", 11, 1, WARLOCK),
                   (got[1][0], "arcanum", 13, 1, WARLOCK)], got
    assert got[1][0] in ("Finger of Death", "Power Word Pain")
    print("✅ test_loader_keeps_the_grants passed")


def test_importer_turns_high_spells_into_arcana():
    import import_character as ic

    def sp(name, lvl):
        return {"definition": {"name": name, "level": lvl}}
    data = {"classSpells": [{"spells": [sp("Hex", 1), sp("Mental Prison", 6),
                                        sp("Finger of Death", 7), sp("Befuddlement", 8)]}]}
    grants, names = ic.collect_arcanum(data, set(CATALOG), 13)
    assert [(g["name"], g["unlock_level"], g["unlock_class"]) for g in grants] == \
        [("Mental Prison", 11, WARLOCK), ("Finger of Death", 13, WARLOCK)], grants
    assert names == {"Mental Prison", "Finger of Death"}
    assert ic.collect_arcanum(data, set(CATALOG), 10) == ([], set())
    print("✅ test_importer_turns_high_spells_into_arcana passed")


def test_summon_fiend_arcanum_spends_its_use():
    """Live check 2026-12-18: Wyll's Summon Fiend arcanum stayed on the cast menu. A summon
    resolves in app_summons, not execute_spell, and paid only slots; it now spends the grant."""
    os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
    import app_summons
    import pending
    from test_spells_sp8b import _app
    bm = setup_battle_map()
    engine = rpg.CombatEngine(7)
    c = add_agent_to_battle(engine, bm, create_test_agent("Wyll", 4, 5), hp=80, cha=20)
    s = engine.get_agent_stats(bm, c)
    s.set_class_level(rpg.CharacterClass.Warlock, 15)
    s.is_npc, s.can_cast_spell, s.spellcasting_ability = False, True, 5
    s.spell_slots_remaining = list(s.spell_slots_max)
    s.granted_spells = [_arcanum("Summon Fiend", 11)]
    engine.set_agent_stats(bm, c, s)
    engine.set_agent_spells(bm, c, [])
    helpers.sync_item_spells(engine, bm, c, CATALOG)
    si = _idx(engine, bm, c, "Summon Fiend")
    slots0 = list(engine.get_agent_stats(bm, c).spell_slots_remaining)
    spells = engine.get_agent_spells(bm, c)
    assert spells[si].name in {spells[i].name for i in engine.available_castable_spells(bm, c)}

    app = _app(engine, bm, c)
    app.cast_setup.use_grant = True                 # the menu's "Mystic Arcanum" row
    app.pending = pending.Summon("action", si, 6, use_grant=app.cast_setup.use_grant)
    block = app_summons.SUMMON_SPELL_TO_SPIRIT["Summon Fiend"]["Devil"]
    app_summons.choose_summon_form(app, "Summon Fiend", block)
    app_summons.resolve_summon(app, rpg.Cell(6, 5))
    assert any(pt.summon_spell == "Summon Fiend" for pt in bm.placed_agents), app.log
    st = engine.get_agent_stats(bm, c)
    assert st.granted_free_left("Summon Fiend") == 0, "the arcanum use is spent"
    assert list(st.spell_slots_remaining) == slots0, "no pact slot spent"
    spells = engine.get_agent_spells(bm, c)
    assert "Summon Fiend" not in {spells[i].name for i in engine.available_castable_spells(bm, c)}
    print("✅ test_summon_fiend_arcanum_spends_its_use passed")


def main():
    test_unlocks_by_warlock_level()
    test_one_cast_per_long_rest_no_slot()
    test_no_upcast_and_no_slot_cast()
    test_party_gen_picks_from_the_bands()
    test_loader_keeps_the_grants()
    test_importer_turns_high_spells_into_arcana()
    test_summon_fiend_arcanum_spends_its_use()
    print("All T7.6 Mystic Arcanum tests passed.")


if __name__ == "__main__":
    main()
