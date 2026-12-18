#!/usr/bin/env python3
"""
Spell Tiers 6–7, step T7.4 (plans/SPELL_IMPLEMENTATION_PLAN.md): self-buffs with a repeatable action.

Call Lightning's re-bolt (SpellAction.rebolt) is generalized: a spell with a `sub_action` offers that
Magic action while the caster concentrates on it, resolved as the sub_action Spell: no slot, no
Counterspell window, concentration kept (S7).

  - Lightning Ring       : the T7.3 aura, plus a 60-ft x 5-ft Line, DEX save, 6d6 Lightning, half on
                           a success.
  - Investiture of Flame : Immunity to Fire, Resistance to Cold (self_conditions "InvestitureFlame",
                           restored when it ends); 1d10 Fire, no save, to a creature that moves within
                           5 ft or ends its turn there, once per turn; a 15-ft x 5-ft Line, DEX save,
                           4d8 Fire.
  - Investiture of Wind  : Fly Speed 60 ft and Disadvantage on ranged weapon attacks against the
                           caster ("InvestitureWind"); a 15-ft Cube within 60 ft, CON save, 2d10
                           Bludgeoning, and a Large or smaller creature that fails is pushed 10 ft from
                           the Cube's centre.

Every spell is loaded from spells.json through helpers._dict_to_spell, so the new fields' JSON
parsing (the nested sub_action included) is checked too.
"""

import sys
import os
import json

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
GUI_DIR = os.path.join(os.path.dirname(TESTS_DIR), "gui")
sys.path.insert(0, GUI_DIR)
sys.path.insert(0, TESTS_DIR)

import rpg_battle_map as rpg
from helpers import _dict_to_spell, _spell_to_dict
from test_helpers import (setup_battle_map, setup_combat_engine, create_test_agent,
                          add_agent_to_battle, create_melee_weapon, create_ranged_weapon)

TEAM = 1
ENEMY = 2

with open(os.path.join(GUI_DIR, "spells.json")) as _f:
    ALL_SPELLS = {s["name"]: s for s in json.load(_f)}


def _spell(name):
    return _dict_to_spell(ALL_SPELLS[name])


_FACTIONS = {}


def _place(engine, bm, name, col, row, faction=TEAM, hp=200, size=1, **abilities):
    """Add an agent. Adding one rebuilds every agent, so every faction is set again."""
    if not bm.placed_agents:
        _FACTIONS.clear()
    cfg = create_test_agent(name, col, row)
    cfg.size = size
    idx = add_agent_to_battle(engine, bm, cfg, hp=hp, **abilities)
    _FACTIONS[idx] = faction
    for i, f in _FACTIONS.items():
        bm.set_agent_faction(i, f)
    return idx


def _make_caster(engine, bm, idx, cha=30):
    """A CHA caster (DC 20 at CHA 30) with a few high slots."""
    s = engine.get_agent_stats(bm, idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 5  # CHA
    s.cha = cha
    s.prof_bonus = 2
    s.spell_slots_remaining = [4, 3, 3, 3, 3, 2, 2, 2, 1]
    engine.set_agent_stats(bm, idx, s)


def _cast(engine, bm, caster, spell_idx, aim=None, targets=()):
    spells = engine.get_agent_spells(bm, caster)
    action = rpg.SpellAction()
    action.caster_idx = caster
    action.spell_idx = spell_idx
    action.slot_level = spells[spell_idx].level
    action.target_indices = list(targets)
    if aim is not None:
        action.aoe_col, action.aoe_row = aim
    return engine.execute_spell(bm, action)


def _hp(engine, bm, idx):
    return engine.get_agent_stats(bm, idx).hp_cur


def _pos(bm, idx):
    o = bm.placed_agents[idx].origin
    return (o.col, o.row)


def _slots(engine, bm, idx):
    return list(engine.get_agent_stats(bm, idx).spell_slots_remaining)


def _mult(engine, bm, idx, name):
    return engine.get_agent_stats(bm, idx).magic_damage_multipliers[int(getattr(rpg.MagicDamage, name))]


def _set_mults(engine, bm, idx, **by_type):
    s = engine.get_agent_stats(bm, idx)
    m = list(s.magic_damage_multipliers)
    for name, v in by_type.items():
        m[int(getattr(rpg.MagicDamage, name))] = v
    s.magic_damage_multipliers = m
    engine.set_agent_stats(bm, idx, s)


# ── Data round-trip ──────────────────────────────────────────────────────────

def test_new_fields_round_trip():
    """sub_action (a nested spell), self_conditions and push_from_area_center survive
    spells.json → Spell → dict → Spell."""
    ring = _spell("Lightning Ring")
    assert len(ring.sub_action) == 1
    line = ring.sub_action[0]
    assert line.geometry == rpg.SpellGeometry.Line and (line.length, line.width) == (60, 5)
    assert line.save_ability == rpg.SaveAbility.SaveDex and line.magic_damage_rolls[0].num_dice == 6
    flame = _spell("Investiture of Flame")
    assert list(flame.self_conditions) == ["InvestitureFlame"] and flame.excludes_caster
    assert flame.square_area and _dict_to_spell(_spell_to_dict(flame)).square_area
    assert flame.sub_action[0].length == 15 and flame.requires_concentration
    wind = _spell("Investiture of Wind")
    cube = wind.sub_action[0]
    assert cube.geometry == rpg.SpellGeometry.Square and cube.range == 60 and cube.push_from_area_center
    for spell in (ring, flame, wind):
        back = _dict_to_spell(_spell_to_dict(spell))
        assert list(back.self_conditions) == list(spell.self_conditions)
        assert len(back.sub_action) == 1
        b, s = back.sub_action[0], spell.sub_action[0]
        for f in ("name", "geometry", "length", "width", "range", "save_ability", "push_from_area_center"):
            assert getattr(b, f) == getattr(s, f), f"{spell.name}.sub_action.{f} lost in the round-trip"
    print("✅ test_new_fields_round_trip passed")


# ── Lightning Ring's line ────────────────────────────────────────────────────

def test_lightning_ring_line():
    """Offered only while the caster concentrates on the ring. The 60-ft Line hits the enemy in it
    (DEX save, 6d6), not the ally behind the caster; no slot, concentration kept."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Sorcerer", 3, 5)
    far = _place(engine, bm, "Ogre", 14, 5, faction=ENEMY, dex=1)     # 55 ft east, in the Line
    beyond = _place(engine, bm, "Wolf", 16, 5, faction=ENEMY, dex=1)  # 65 ft: past the Line's end
    behind = _place(engine, bm, "Fighter", 1, 5, dex=1)               # west of the caster
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Lightning Ring")])

    assert engine.repeat_action_spell_idx(bm, caster) == -1
    assert not engine.repeat_action_cast(bm, caster, 14, 5).valid, "no ring, no line"
    assert _cast(engine, bm, caster, 0).valid
    assert engine.repeat_action_spell_idx(bm, caster) == 0
    slots = _slots(engine, bm, caster)

    r = engine.repeat_action_cast(bm, caster, 14, 5)
    assert r.valid
    lost = 200 - _hp(engine, bm, far)
    assert 6 <= lost <= 36, f"6d6 Lightning, lost {lost}"
    assert _hp(engine, bm, beyond) == 200 and _hp(engine, bm, behind) == 200
    assert _slots(engine, bm, caster) == slots, "the line spends no slot"
    c = engine.get_agent_conditions(bm, caster)
    assert c.concentrating and c.concentrating_on == "Lightning Ring", "the ring holds"

    engine.drop_concentration(bm, caster)
    assert engine.repeat_action_spell_idx(bm, caster) == -1
    assert not engine.repeat_action_cast(bm, caster, 14, 5).valid
    print("✅ test_lightning_ring_line passed")


def test_line_uses_its_own_save():
    """The line rolls a DEX save (the ring's is CON): a DEX 30 target saves for half."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Sorcerer", 3, 5)
    nimble = _place(engine, bm, "Rogue", 8, 5, faction=ENEMY, dex=30, con=1)
    _make_caster(engine, bm, caster, cha=10)    # DC 10: DEX 30 always saves, CON 1 always fails
    engine.set_agent_spells(bm, caster, [_spell("Lightning Ring")])
    assert _cast(engine, bm, caster, 0).valid
    r = engine.repeat_action_cast(bm, caster, 8, 5)
    assert r.valid
    rows = [t for t in r.target_results if t.target_idx == nimble]
    assert rows and rows[0].saved, "a DEX save, which DEX 30 makes"
    print("✅ test_line_uses_its_own_save passed")


# ── Investiture of Flame ─────────────────────────────────────────────────────

def test_flame_resistances_and_restore():
    """Fire Immunity and Cold Resistance while it lasts; what they replaced comes back when
    concentration ends (a natural Fire Resistance stays a Resistance)."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Druid", 3, 5)
    _make_caster(engine, bm, caster)
    _set_mults(engine, bm, caster, Fire=0.5, Cold=1.0)
    engine.set_agent_spells(bm, caster, [_spell("Investiture of Flame")])
    assert _cast(engine, bm, caster, 0).valid
    assert engine.get_agent_conditions(bm, caster).concentrating_on == "Investiture of Flame"
    assert _mult(engine, bm, caster, "Fire") == 0.0 and _mult(engine, bm, caster, "Cold") == 0.5
    engine.drop_concentration(bm, caster)
    assert _mult(engine, bm, caster, "Fire") == 0.5 and _mult(engine, bm, caster, "Cold") == 1.0
    s = engine.get_agent_stats(bm, caster)
    assert s.investiture_fire_saved < 0 and s.investiture_cold_saved < 0
    print("✅ test_flame_resistances_and_restore passed")


def test_flame_aura():
    """Nothing at cast; 1d10 Fire, no save, to a creature ending its turn within 5 ft; nothing to one
    10 ft away; a creature walking up takes it, then not again that turn."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Druid", 3, 5)
    near = _place(engine, bm, "Ogre", 4, 5, faction=ENEMY)
    far = _place(engine, bm, "Wolf", 5, 7, faction=ENEMY)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Investiture of Flame")])
    assert _cast(engine, bm, caster, 0).valid
    assert _hp(engine, bm, near) == 200 and _hp(engine, bm, caster) == 200, "nothing at cast"

    engine.begin_turn(bm, near)
    engine.end_turn(bm, near)
    assert 1 <= 200 - _hp(engine, bm, near) <= 10, "1d10 Fire at the end of its turn"

    engine.begin_turn(bm, far)
    engine.end_turn(bm, far)
    assert _hp(engine, bm, far) == 200, "10 ft away: outside"

    engine.begin_turn(bm, far)
    bm.placed_agents[far].init_movement(60)
    # (4,6): diagonal to the caster. The aura is the 3x3 block around it (square_area).
    engine.move_agent(bm, far, rpg.Cell(4, 6), rpg.MovementType.Walk)
    after_walk = _hp(engine, bm, far)
    assert 190 <= after_walk <= 199, f"moving within 5 ft burns, hp {after_walk}"
    engine.end_turn(bm, far)
    assert _hp(engine, bm, far) == after_walk, "once per turn"
    cells = {(c.col, c.row) for e in bm.active_spell_effects if e.spell.name == "Investiture of Flame"
             for c in e.cells}
    assert cells == {(c, r) for c in (2, 3, 4) for r in (4, 5, 6)}, f"the 3x3 around (3,5): {cells}"
    print("✅ test_flame_aura passed")


def test_flame_line():
    """The 15-ft Line: DEX save, 4d8 Fire to the enemy 15 ft away, nothing to the one 20 ft away."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Druid", 3, 5)
    in_line = _place(engine, bm, "Ogre", 6, 5, faction=ENEMY, dex=1)
    past = _place(engine, bm, "Wolf", 7, 5, faction=ENEMY, dex=1)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Investiture of Flame")])
    assert _cast(engine, bm, caster, 0).valid
    slots = _slots(engine, bm, caster)
    assert engine.repeat_action_cast(bm, caster, 7, 5).valid
    lost = 200 - _hp(engine, bm, in_line)
    assert 4 <= lost <= 32, f"4d8 Fire, lost {lost}"
    assert _hp(engine, bm, past) == 200, "20 ft: beyond the Line"
    assert _slots(engine, bm, caster) == slots
    assert engine.get_agent_conditions(bm, caster).concentrating_on == "Investiture of Flame"
    print("✅ test_flame_line passed")


# ── Investiture of Wind ──────────────────────────────────────────────────────

def _wind_board():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 3, 5)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Investiture of Wind")])
    return bm, engine, caster


def test_wind_fly_and_restore():
    bm, engine, caster = _wind_board()
    assert engine.get_agent_stats(bm, caster).speed_fly == 0
    assert _cast(engine, bm, caster, 0, targets=[caster]).valid
    assert engine.get_agent_conditions(bm, caster).concentrating_on == "Investiture of Wind"
    s = engine.get_agent_stats(bm, caster)
    assert s.speed_fly == 60 and s.ranged_attackers_disadvantage
    engine.drop_concentration(bm, caster)
    s = engine.get_agent_stats(bm, caster)
    assert s.speed_fly == 0 and not s.ranged_attackers_disadvantage and s.investiture_fly_saved < 0
    print("✅ test_wind_fly_and_restore passed")


def test_wind_ranged_disadvantage_only():
    """Ranged weapon attacks against the caster have Disadvantage; melee attacks don't."""
    bm, engine, caster = _wind_board()
    archer = _place(engine, bm, "Archer", 9, 5, faction=ENEMY)
    brute = _place(engine, bm, "Brute", 4, 5, faction=ENEMY)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Investiture of Wind")])
    bow = create_ranged_weapon(); bow.type = rpg.WeaponType.Ranged
    engine.set_agent_weapons(bm, archer, [bow, rpg.Weapon(), rpg.Weapon()])
    engine.set_agent_weapons(bm, brute, [create_melee_weapon(), rpg.Weapon(), rpg.Weapon()])
    assert _cast(engine, bm, caster, 0, targets=[caster]).valid

    engine.begin_turn(bm, archer)
    assert engine.execute_action(bm, rpg.Attack(archer, caster, 0)).disadvantage
    engine.begin_turn(bm, brute)
    assert not engine.execute_action(bm, rpg.Attack(brute, caster, 0)).disadvantage
    print("✅ test_wind_ranged_disadvantage_only passed")


def test_wind_cube_damage_and_push():
    """The 15-ft Cube within 60 ft: CON save, 2d10 Bludgeoning, and a failed save pushes a Large or
    smaller creature 10 ft from the Cube's centre; a Huge one stays put. Beyond 60 ft: refused."""
    bm, engine, caster = _wind_board()
    medium = _place(engine, bm, "Ogre", 10, 5, faction=ENEMY, con=1)
    huge = _place(engine, bm, "Giant", 9, 7, faction=ENEMY, size=3, con=1)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Investiture of Wind")])
    assert _cast(engine, bm, caster, 0, targets=[caster]).valid
    slots = _slots(engine, bm, caster)

    assert not engine.repeat_action_cast(bm, caster, 16, 5).valid, "65 ft: beyond the Cube's range"
    r = engine.repeat_action_cast(bm, caster, 9, 6)       # centre (9,6): the Ogre at (10,5) is in
    assert r.valid
    lost = 200 - _hp(engine, bm, medium)
    assert 2 <= lost <= 20, f"2d10 Bludgeoning, lost {lost}"
    col, row = _pos(bm, medium)
    assert (col, row) != (10, 5) and col >= 10 and row <= 5, f"pushed away from (9,6), now at {(col, row)}"
    assert max(abs(col - 10), abs(row - 5)) == 2, "10 ft"
    assert 200 - _hp(engine, bm, huge) >= 2, "the Huge creature is hit"
    assert _pos(bm, huge) == (9, 7), "but too big to push"
    assert _slots(engine, bm, caster) == slots
    print("✅ test_wind_cube_damage_and_push passed")


# ── Automated casters ────────────────────────────────────────────────────────

def test_npc_takes_the_line_and_not_the_ring_again():
    """An automated caster concentrating on Lightning Ring spends its Action on the line, aimed at
    the enemy it catches, and doesn't recast the ring."""
    from test_npc_buffs import Board
    b = Board()
    me = b.add("Sorcerer", 3, 5, faction=1, hp=200)
    foe = b.add("Ogre", 12, 5, faction=2, hp=500)
    s = b.stats(me)
    s.can_cast_spell = True
    s.spellcasting_ability = 5
    s.cha = 20
    s.spell_slots_remaining = [4, 3, 3, 3, 3, 2, 2, 2, 1]
    b.eng.set_agent_stats(b.bm, me, s)
    b.eng.set_agent_spells(b.bm, me, [_spell("Lightning Ring")])
    b.eng.begin_turn(b.bm, me)
    assert _cast(b.eng, b.bm, me, 0).valid
    slots = list(b.stats(me).spell_slots_remaining)
    b.automate(me)
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    hp0 = b.stats(foe).hp_cur
    b.turn(me)
    lines = log.flush()
    assert any("Lightning Ring Line" in ln for ln in lines), lines
    assert b.stats(foe).hp_cur < hp0
    assert list(b.stats(me).spell_slots_remaining) == slots, "no slot, no recast"
    assert b.eng.get_agent_conditions(b.bm, me).concentrating_on == "Lightning Ring"
    print("✅ test_npc_takes_the_line_and_not_the_ring_again passed")


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    failed = 0
    for t in tests:
        try:
            t()
        except Exception as e:  # noqa: BLE001
            failed += 1
            import traceback
            traceback.print_exc()
            print(f"❌ {t.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)
