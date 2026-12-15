#!/usr/bin/env python3
"""Automated Metamagic and area spells that spare allies (NPC_LEARNING_PLAN.md Step 5c.6, C6 + C16).

C6: an automated Sorcerer's cast takes one Metamagic when it has the point: Careful Spell when its
area would catch an ally; otherwise, on a leveled spell, Empowered (not concentration) or Extended
(concentration). A human Sorcerer's cast is left alone, and so is an option it doesn't know.

C16: an automated area cast never includes a living ally (the caster too) unless the caster can
protect it: the planners' net-enemy count is 0 (a veto) for such an aim, unless Careful covers it.
"""

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_buffs import Board
from test_npc_riders import _caster, _res, _fireball_at, _cell

C = rpg.CharacterClass
M = rpg.MetamagicOption


def _sorcerer_board(ally=True, automated=True, options=(M.Careful, M.Empowered, M.Extended),
                    spells=("Fireball",), cha=16):
    """A level-5 Sorcerer at (1,5), an ally at (6,5) if asked, an Ogre at (7,5)."""
    b = Board()
    me = b.add("Sorcerer", 1, 5, faction=1, hp=60)
    pal = b.add("Squire", 6, 5, faction=1, hp=60) if ally else None
    foe = b.add("Ogre", 7, 5, faction=2, hp=500)
    s = b.stats(me)
    s.character_class = C.Sorcerer
    s.char_level = 5
    s.cha = cha
    s.initialize_class_resources(C.Sorcerer, 5)
    s.metamagic_options = list(options)
    b.eng.set_agent_stats(b.bm, me, s)
    _caster(b, me, 5, list(spells))
    if automated:
        b.automate(me)
    return b, me, pal, foe


def test_careful_spell_spares_the_ally_in_the_fireball():
    b, me, pal, foe = _sorcerer_board()
    sp0, hp0, foe0 = _res(b, me, "Sorcery Points"), b.stats(pal).hp_cur, b.stats(foe).hp_cur
    r, lines = _fireball_at(b, me, 7, 5)
    assert r.valid
    assert any("Careful Spell" in ln for ln in lines), lines
    assert b.stats(pal).hp_cur == hp0, "the Careful ally is unaffected"
    assert b.stats(foe).hp_cur < foe0
    assert _res(b, me, "Sorcery Points") == sp0 - 1
    print("✅ test_careful_spell_spares_the_ally_in_the_fireball passed")


def test_empowered_fireball_with_no_ally_inside():
    b, me, pal, foe = _sorcerer_board(ally=False)
    sp0 = _res(b, me, "Sorcery Points")
    r, lines = _fireball_at(b, me, 7, 5)
    assert r.valid
    assert any("Empowered Spell" in ln for ln in lines), lines
    assert not any("Careful Spell" in ln for ln in lines)
    assert _res(b, me, "Sorcery Points") == sp0 - 1
    print("✅ test_empowered_fireball_with_no_ally_inside passed")


def test_extended_on_a_concentration_spell():
    b, me, pal, foe = _sorcerer_board(ally=False, spells=("Hypnotic Pattern",))
    sp0 = _res(b, me, "Sorcery Points")
    r, lines = _fireball_at(b, me, 7, 5)
    assert r.valid
    assert any("Extended Spell" in ln for ln in lines), lines
    assert _res(b, me, "Sorcery Points") == sp0 - 1
    print("✅ test_extended_on_a_concentration_spell passed")


def test_no_metamagic_for_a_human_or_without_the_option():
    b, me, pal, foe = _sorcerer_board(automated=False)
    sp0, hp0 = _res(b, me, "Sorcery Points"), b.stats(pal).hp_cur
    r, lines = _fireball_at(b, me, 7, 5)
    assert not any("Metamagic:" in ln for ln in lines), "a human chooses its own Metamagic"
    assert _res(b, me, "Sorcery Points") == sp0 and b.stats(pal).hp_cur < hp0
    # Careful not known and an ally inside: no option at all, never Empowered on a friend.
    b, me, pal, foe = _sorcerer_board(options=(M.Empowered, M.Extended))
    sp0 = _res(b, me, "Sorcery Points")
    r, lines = _fireball_at(b, me, 7, 5)
    assert not any("Metamagic:" in ln for ln in lines), lines
    assert _res(b, me, "Sorcery Points") == sp0
    # No Sorcery Points left: nothing.
    b, me, pal, foe = _sorcerer_board(ally=False)
    s = b.stats(me); s.get_resource("Sorcery Points").current = 0; b.eng.set_agent_stats(b.bm, me, s)
    r, lines = _fireball_at(b, me, 7, 5)
    assert not any("Metamagic:" in ln for ln in lines), lines
    print("✅ test_no_metamagic_for_a_human_or_without_the_option passed")


def test_area_with_an_ally_is_vetoed_unless_careful_covers_it():
    b, me, pal, foe = _sorcerer_board()
    fireball = b.eng.get_agent_spells(b.bm, me)[0]
    assert b.eng.npc_area_net_enemies(b.bm, fireball, me, _cell(7, 5)) == 1, "Careful covers the Squire"
    b, me, pal, foe = _sorcerer_board(options=(M.Empowered,))
    assert b.eng.npc_area_net_enemies(b.bm, fireball, me, _cell(7, 5)) == 0, "an exposed ally is a veto"
    b, me, pal, foe = _sorcerer_board(ally=False, options=())
    assert b.eng.npc_area_net_enemies(b.bm, fireball, me, _cell(7, 5)) == 1
    assert b.eng.npc_area_net_enemies(b.bm, fireball, me, _cell(2, 5)) == 0, "never on itself"
    print("✅ test_area_with_an_ally_is_vetoed_unless_careful_covers_it passed")


def test_automated_caster_holds_its_fireball_off_an_ally():
    b, me, pal, foe = _sorcerer_board(options=())
    b.automate(me, rpg.NpcAutomationStrategy.PreferAOE)
    foe0, hp0 = b.stats(foe).hp_cur, b.stats(pal).hp_cur
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    lines = log.flush()
    assert not any("casts Fireball" in ln for ln in lines), lines
    assert b.stats(pal).hp_cur == hp0
    # With Careful known it blasts, sparing the Squire.
    b, me, pal, foe = _sorcerer_board()
    b.automate(me, rpg.NpcAutomationStrategy.PreferAOE)
    foe0, hp0 = b.stats(foe).hp_cur, b.stats(pal).hp_cur
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    lines = log.flush()
    assert any("Careful Spell" in ln for ln in lines), lines
    assert b.stats(pal).hp_cur == hp0 and b.stats(foe).hp_cur < foe0
    print("✅ test_automated_caster_holds_its_fireball_off_an_ally passed")


if __name__ == "__main__":
    test_careful_spell_spares_the_ally_in_the_fireball()
    test_empowered_fireball_with_no_ally_inside()
    test_extended_on_a_concentration_spell()
    test_no_metamagic_for_a_human_or_without_the_option()
    test_area_with_an_ally_is_vetoed_unless_careful_covers_it()
    test_automated_caster_holds_its_fireball_off_an_ally()
    print("All Metamagic automation tests passed.")
