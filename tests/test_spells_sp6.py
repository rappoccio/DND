#!/usr/bin/env python3
"""
Holy Aura and Globe of Invulnerability — ADDRESSING_OPEN_ITEMS.md SP6 (D10).

* Holy Aura (L8, concentration): a 30-ft Emanation that follows the caster. The caster and its
  allies inside have Advantage on all saving throws, attack rolls against them (weapon and spell)
  have Disadvantage, and a Fiend or Undead that hits one with a melee attack roll makes a CON
  save against the caster's spell DC or is Blinded until the end of its next turn.
* Globe of Invulnerability (L6, concentration): an immobile 10-ft barrier around the caster's
  cell. A spell of level 5 or lower (+1 per slot above 6) cast from outside has no effect on a
  creature inside it — direct targets and areas alike, including a persistent zone.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_cantrip_scaling import _load_spell, _place, _caster
from test_helpers import setup_battle_map, setup_combat_engine, create_melee_weapon, create_ranged_weapon


def _cast(engine, bm, caster, name, targets=(), slot=0, aoe=None):
    engine.set_agent_spells(bm, caster, [_load_spell(name)])
    a = rpg.SpellAction()
    a.caster_idx = caster
    a.spell_idx = 0
    a.slot_level = slot
    a.target_indices = list(targets)
    p = aoe or bm.placed_agents[caster].origin
    a.aoe_col, a.aoe_row = p.col, p.row
    engine.begin_turn(bm, caster)
    return engine.execute_spell(bm, a)


def _arm(engine, bm, idx, weapon):
    engine.set_agent_weapons(bm, idx, [weapon, rpg.Weapon(), rpg.Weapon()])


def _set(engine, bm, idx, **kw):
    s = engine.get_agent_stats(bm, idx)
    for k, v in kw.items():
        setattr(s, k, v)
    engine.set_agent_stats(bm, idx, s)


# ── Holy Aura ─────────────────────────────────────────────────────────────────
def _holy_board():
    bm, engine = setup_battle_map(), setup_combat_engine()
    cleric = _place(engine, bm, "Cleric", 5, 5, 1)
    ally = _place(engine, bm, "Ally", 7, 5, 1)          # 10 ft: inside
    far = _place(engine, bm, "FarAlly", 5, 13, 1)       # 40 ft: outside
    foe = _place(engine, bm, "Foe", 8, 5, 2)            # adjacent to the ally
    for i, f in ((cleric, 1), (ally, 1), (far, 1), (foe, 2)):   # adding agents resets factions
        bm.set_agent_faction(i, f)
    _caster(engine, bm, cleric, {rpg.CharacterClass.Cleric: 15})
    res = _cast(engine, bm, cleric, "Holy Aura", slot=8)
    assert res.valid
    c = engine.get_agent_conditions(bm, cleric)
    assert c.concentrating and c.concentrating_on == "Holy Aura"
    return bm, engine, cleric, ally, far, foe


def test_holy_aura_save_advantage():
    bm, engine, cleric, ally, far, foe = _holy_board()
    for ab in (rpg.SaveAbility.SaveStr, rpg.SaveAbility.SaveWis, rpg.SaveAbility.SaveCha):
        assert engine.save_advantage_for(bm, cleric, ab), "the caster is in its own aura"
        assert engine.save_advantage_for(bm, ally, ab), "an ally inside"
        assert not engine.save_advantage_for(bm, far, ab), "an ally 40 ft away is outside"
        assert not engine.save_advantage_for(bm, foe, ab), "a foe is not chosen"
    print("✅ test_holy_aura_save_advantage")


def test_holy_aura_attackers_disadvantage():
    bm, engine, cleric, ally, far, foe = _holy_board()
    _arm(engine, bm, foe, create_melee_weapon())
    _arm(engine, bm, ally, create_melee_weapon())
    engine.begin_turn(bm, foe)
    r = engine.execute_action(bm, rpg.Attack(foe, ally, 0))
    assert r.valid and r.disadvantage, "attacking a creature in the aura"
    engine.begin_turn(bm, ally)
    r = engine.execute_action(bm, rpg.Attack(ally, foe, 0))
    assert r.valid and not r.disadvantage, "the foe is not protected"

    # A spell attack roll against a protected creature has Disadvantage too.
    log = rpg.MessageLogger()
    engine.set_logger(log)
    _caster(engine, bm, foe, {rpg.CharacterClass.Wizard: 5})
    _cast(engine, bm, foe, "Fire Bolt", [ally])
    assert any("Holy Aura" in m and "Disadvantage" in m for m in log.flush())
    print("✅ test_holy_aura_attackers_disadvantage")


def _hit_until(engine, bm, attacker, target, n=40):
    for _ in range(n):
        engine.begin_turn(bm, attacker)
        r = engine.execute_action(bm, rpg.Attack(attacker, target, 0))
        if r.hit:
            return r
    raise AssertionError("never hit")


def test_holy_aura_blinds_fiend_or_undead_melee():
    bm, engine, cleric, ally, far, foe = _holy_board()
    _set(engine, bm, foe, is_undead=True, con=1, str=30, prof_bonus=10)
    _set(engine, bm, ally, base_ac=1)
    _arm(engine, bm, foe, create_melee_weapon())
    _hit_until(engine, bm, foe, ally)
    assert engine.get_agent_conditions(bm, foe).blinded, "DC 48 CON save fails"
    tracked = [c for c in engine.active_agent_conditions
               if c.agent_idx == foe and c.condition_name == "Blinded"]
    assert len(tracked) == 1 and tracked[0].ends_at_caster_turn_end
    # It lasts through the undead's next turn, then ends.
    engine.end_turn(bm, foe)
    engine.begin_turn(bm, foe)
    engine.tick_agent_conditions_for_caster(bm, foe)    # the GUI's turn-start tick
    assert engine.get_agent_conditions(bm, foe).blinded, "still blind during its next turn"
    engine.end_turn(bm, foe)
    assert not engine.get_agent_conditions(bm, foe).blinded, "ends as that turn ends"
    print("✅ test_holy_aura_blinds_fiend_or_undead_melee")


def test_holy_aura_spares_living_and_ranged():
    bm, engine, cleric, ally, far, foe = _holy_board()
    _set(engine, bm, foe, con=1, str=30, dex=30, prof_bonus=10)
    _set(engine, bm, ally, base_ac=1)
    _arm(engine, bm, foe, create_melee_weapon())
    _hit_until(engine, bm, foe, ally)
    assert not engine.get_agent_conditions(bm, foe).blinded, "not a Fiend or Undead"

    _set(engine, bm, foe, is_fiend=True)
    bow = create_ranged_weapon()
    bow.type = rpg.WeaponType.Ranged
    _arm(engine, bm, foe, bow)
    _hit_until(engine, bm, foe, ally)
    assert not engine.get_agent_conditions(bm, foe).blinded, "a ranged attack doesn't trigger it"
    print("✅ test_holy_aura_spares_living_and_ranged")


def test_holy_aura_ends_with_concentration():
    bm, engine, cleric, ally, far, foe = _holy_board()
    engine.drop_concentration(bm, cleric)
    assert not engine.save_advantage_for(bm, ally, rpg.SaveAbility.SaveWis)
    print("✅ test_holy_aura_ends_with_concentration")


# ── Globe of Invulnerability ──────────────────────────────────────────────────
def _globe_board(slot=6):
    bm, engine = setup_battle_map(), setup_combat_engine()
    wiz = _place(engine, bm, "Wizard", 5, 5, 1)
    ally = _place(engine, bm, "Ally", 6, 5, 1)          # 5 ft: inside the barrier
    foe = _place(engine, bm, "Foe", 5, 14, 2)           # 45 ft away, outside
    for i, f in ((wiz, 1), (ally, 1), (foe, 2)):          # adding agents resets factions
        bm.set_agent_faction(i, f)
    _caster(engine, bm, wiz, {rpg.CharacterClass.Wizard: 17})
    _caster(engine, bm, foe, {rpg.CharacterClass.Wizard: 17})
    assert _cast(engine, bm, wiz, "Globe of Invulnerability", slot=slot).valid
    assert engine.get_agent_conditions(bm, wiz).concentrating_on == "Globe of Invulnerability"
    return bm, engine, wiz, ally, foe


def _hp(engine, bm, i):
    return engine.get_agent_stats(bm, i).hp_cur


def test_globe_blocks_low_level_spells_from_outside():
    bm, engine, wiz, ally, foe = _globe_board()
    before = _hp(engine, bm, ally)
    res = _cast(engine, bm, foe, "Fireball", slot=5, aoe=bm.placed_agents[ally].origin)
    assert res.valid
    assert _hp(engine, bm, ally) == before and _hp(engine, bm, wiz) == 500, "level 5 is stopped"
    assert not [t for t in res.target_results if t.target_idx in (wiz, ally)]
    print("✅ test_globe_blocks_low_level_spells_from_outside")


def test_globe_lets_higher_level_through():
    bm, engine, wiz, ally, foe = _globe_board(slot=6)
    _cast(engine, bm, foe, "Fireball", slot=6, aoe=bm.placed_agents[ally].origin)
    assert _hp(engine, bm, ally) < 500, "a 6th-level Fireball passes a 6th-level Globe"

    bm, engine, wiz, ally, foe = _globe_board(slot=7)
    _cast(engine, bm, foe, "Fireball", slot=6, aoe=bm.placed_agents[ally].origin)
    assert _hp(engine, bm, ally) == 500, "a 7th-level Globe stops spells up to 6th"
    print("✅ test_globe_lets_higher_level_through")


def test_globe_inside_caster_unaffected():
    bm, engine, wiz, ally, foe = _globe_board()
    # A spell cast from inside the barrier works on a creature inside it.
    res = _cast(engine, bm, ally, "Fire Bolt", [wiz])
    tr = [t for t in res.target_results if t.target_idx == wiz]
    assert tr and tr[0].hit, "cast from inside: no protection"
    # And on a creature outside it.
    res = _cast(engine, bm, wiz, "Fire Bolt", [foe])
    assert [t for t in res.target_results if t.target_idx == foe]
    print("✅ test_globe_inside_caster_unaffected")


def test_globe_is_immobile():
    bm, engine, wiz, ally, foe = _globe_board()
    cells = lambda: sorted((c.col, c.row) for e in bm.active_spell_effects
                           if e.spell.name == "Globe of Invulnerability" for c in e.cells)
    before = cells()
    assert (5, 5) in before
    bm.set_agent_position(wiz, rpg.Cell(5, 10))           # the caster walks out of its Globe
    assert cells() == before, "the barrier doesn't follow the caster"
    _cast(engine, bm, foe, "Fireball", slot=3, aoe=bm.placed_agents[ally].origin)
    assert _hp(engine, bm, ally) == 500, "the ally inside is still shielded"
    print("✅ test_globe_is_immobile")

def test_globe_excludes_persistent_zone():
    bm, engine, wiz, ally, foe = _globe_board()
    ctrl = _place(engine, bm, "Control", 9, 9, 1)        # in the zone, outside the Globe
    for i, f in ((wiz, 1), (ally, 1), (foe, 2), (ctrl, 1)):
        bm.set_agent_faction(i, f)
    _set(engine, bm, ctrl, hp_cur=500, hp_max=500)
    assert _cast(engine, bm, foe, "Hunger of Hadar", slot=3, aoe=rpg.Cell(7, 7)).valid
    for i in (ally, ctrl):
        engine.begin_turn(bm, i)
        engine.end_turn(bm, i)
    assert _hp(engine, bm, ally) == 500, "the barrier's area is excluded from the zone"
    assert _hp(engine, bm, ctrl) < 500, "control: the zone works outside the Globe"
    print("✅ test_globe_excludes_persistent_zone")


if __name__ == "__main__":
    test_holy_aura_save_advantage()
    test_holy_aura_attackers_disadvantage()
    test_holy_aura_blinds_fiend_or_undead_melee()
    test_holy_aura_spares_living_and_ranged()
    test_holy_aura_ends_with_concentration()
    test_globe_blocks_low_level_spells_from_outside()
    test_globe_lets_higher_level_through()
    test_globe_inside_caster_unaffected()
    test_globe_is_immobile()
    test_globe_excludes_persistent_zone()
