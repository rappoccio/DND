#!/usr/bin/env python3
"""
Spell Tiers 6–7, step T7.2 (plans/SPELL_IMPLEMENTATION_PLAN.md): the strikes.

  - Hail of Thorns    : cast directly on a target like the engine's other smite spells (user,
                        2026-12-17). The target and every creature within 5 ft of it make a DEX
                        save, 1d10 Piercing (+1d10 per slot above 1st), half on a success. Reuses
                        Detonate's burst, now with physical damage and without the drop Disadvantage.
  - Steel Wind Strike : up to five creatures within 30 ft, a melee spell attack each (no
                        Disadvantage from a nearby enemy), 6d10 Force on a hit; then the caster
                        teleports to a free space it can see within 5 ft of one of the targets:
                        SpellAction.teleport_col/row when legal, else the engine's nearest pick.

Every spell is loaded straight from spells.json through helpers._dict_to_spell, so this also
checks the new fields' JSON parsing and bindings.
"""

import sys
import os
import json

GUI_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
sys.path.insert(0, GUI_DIR)

import rpg_battle_map as rpg
from helpers import _dict_to_spell, _spell_to_dict
from test_helpers import (setup_battle_map, setup_combat_engine, create_test_agent,
                          add_agent_to_battle)

TEAM = 1
ENEMY = 2

with open(os.path.join(GUI_DIR, "spells.json")) as _f:
    ALL_SPELLS = {s["name"]: s for s in json.load(_f)}


def _spell(name):
    return _dict_to_spell(ALL_SPELLS[name])


def _place(engine, bm, name, col, row, faction=TEAM, hp=10, **abilities):
    idx = add_agent_to_battle(engine, bm, create_test_agent(name, col, row), hp=hp, **abilities)
    bm.set_agent_faction(idx, faction)
    return idx


def _make_caster(engine, bm, idx, cha=30):
    """A CHA caster: DC 20 and +12 to hit at CHA 30."""
    s = engine.get_agent_stats(bm, idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 5  # CHA
    s.cha = cha
    s.prof_bonus = 2
    engine.set_agent_stats(bm, idx, s)


def _set_ac(engine, bm, idx, ac):
    s = engine.get_agent_stats(bm, idx)
    s.base_ac = ac
    engine.set_agent_stats(bm, idx, s)


def _cast(engine, bm, caster, spell, targets=(), slot=None, landing=None):
    engine.set_agent_spells(bm, caster, [spell])
    action = rpg.SpellAction()
    action.caster_idx = caster
    action.spell_idx = 0
    action.slot_level = spell.level if slot is None else slot
    action.target_indices = list(targets)
    if landing is not None:
        action.teleport_col, action.teleport_row = landing
    return engine.execute_spell(bm, action)


def _hp(engine, bm, idx):
    return engine.get_agent_stats(bm, idx).hp_cur


def _pos(bm, idx):
    o = bm.placed_agents[idx].origin
    return (o.col, o.row)


def _cheb(a, b):
    return max(abs(a[0] - b[0]), abs(a[1] - b[1]))


# ── Data round-trip ──────────────────────────────────────────────────────────

def test_new_fields_round_trip():
    """The T7.2 fields survive spells.json → Spell → dict → Spell."""
    h = _spell("Hail of Thorns")
    assert h.burst_radius_ft == 5 and h.burst_save_ability == rpg.SaveAbility.SaveDex
    assert not h.burst_drop_disadvantage, "Hail of Thorns' burst has no drop Disadvantage"
    assert h.casting_time == rpg.CastingTime.BonusAction
    assert len(h.physical_damage_rolls) == 1 and h.physical_damage_rolls[0].die_size == 10
    assert _spell("Detonate").burst_drop_disadvantage, "Detonate keeps its drop Disadvantage"
    s = _spell("Steel Wind Strike")
    assert s.melee_spell_attack and s.strike_teleport_ft == 5 and s.num_targets == 5
    for spell, field in [(s, "melee_spell_attack"), (s, "strike_teleport_ft"),
                         (_spell("Detonate"), "burst_drop_disadvantage")]:
        back = _dict_to_spell(_spell_to_dict(spell))
        assert getattr(back, field) == getattr(spell, field), f"{spell.name}.{field} lost in the round-trip"
    print("✅ test_new_fields_round_trip passed")


# ── Hail of Thorns ───────────────────────────────────────────────────────────

def test_hail_of_thorns_burst():
    """The target and each creature within 5 ft take 1d10 Piercing (half on a save); 10 ft is out."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Ranger", 2, 5, hp=100)
    target = _place(engine, bm, "Goblin", 8, 5, faction=ENEMY, hp=100, dex=1)
    near   = _place(engine, bm, "Orc", 9, 5, faction=ENEMY, hp=100, dex=1)
    far    = _place(engine, bm, "Wolf", 10, 5, faction=ENEMY, hp=100, dex=1)
    _make_caster(engine, bm, caster)

    r = _cast(engine, bm, caster, _spell("Hail of Thorns"), targets=[target])

    assert r.valid
    assert 90 <= _hp(engine, bm, target) <= 99, f"1d10 on the target, hp {_hp(engine, bm, target)}"
    assert 90 <= _hp(engine, bm, near) <= 99, f"1d10 on the creature 5 ft away, hp {_hp(engine, bm, near)}"
    assert _hp(engine, bm, far) == 100, "a creature 10 ft from the target is outside the burst"
    assert _hp(engine, bm, caster) == 100, "the caster is far from the target"
    print("✅ test_hail_of_thorns_burst passed")


def test_hail_of_thorns_upcast_and_resistance():
    """A 3rd-level slot rolls 3d10, in the burst too; Piercing resistance halves the burst."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Ranger", 2, 5, hp=100)
    target = _place(engine, bm, "Goblin", 8, 5, faction=ENEMY, hp=100, dex=1)
    near   = _place(engine, bm, "Orc", 8, 6, faction=ENEMY, hp=100, dex=1)
    resist = _place(engine, bm, "Golem", 9, 4, faction=ENEMY, hp=100, dex=1)
    s = engine.get_agent_stats(bm, resist)
    mults = list(s.physical_damage_multipliers)
    mults[int(rpg.PhysicalDamage.Piercing)] = 0.0
    s.physical_damage_multipliers = mults
    engine.set_agent_stats(bm, resist, s)
    _make_caster(engine, bm, caster)

    _cast(engine, bm, caster, _spell("Hail of Thorns"), targets=[target], slot=3)

    for idx in (target, near):
        assert 70 <= _hp(engine, bm, idx) <= 97, f"3d10 at slot 3, hp {_hp(engine, bm, idx)}"
    assert _hp(engine, bm, resist) == 100, "Piercing immunity applies to the burst"
    print("✅ test_hail_of_thorns_upcast_and_resistance passed")


# ── Steel Wind Strike ────────────────────────────────────────────────────────

def _sws_board():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Ranger", 5, 5, hp=200)
    # The test map is 11x11 cells.
    spots = [(7, 5), (9, 5), (5, 8), (8, 8), (2, 2), (9, 1)]
    foes = [_place(engine, bm, f"Foe{i}", c, r, faction=ENEMY, hp=1000) for i, (c, r) in enumerate(spots)]
    _make_caster(engine, bm, caster)
    return bm, engine, caster, foes


def test_steel_wind_strike_five_targets_then_teleport():
    """Five attack rolls, 6d10 Force on each hit, the sixth foe untouched; the caster lands next
    to a target."""
    bm, engine, caster, foes = _sws_board()
    for f in foes:
        _set_ac(engine, bm, f, 1)      # every roll but a natural 1 hits

    r = _cast(engine, bm, caster, _spell("Steel Wind Strike"), targets=foes[:5])

    assert r.valid
    rows = [t for t in r.target_results if t.target_idx in foes]
    assert len(rows) == 5, f"one attack per target, got {len(rows)}"
    for t in rows:
        lost = 1000 - _hp(engine, bm, t.target_idx)
        if t.hit:
            assert 6 <= lost <= 120, f"6d10 Force (doubled on a crit), lost {lost}"
        else:
            assert lost == 0
    assert _hp(engine, bm, foes[5]) == 1000, "the sixth creature isn't a target"
    assert r.teleport_col >= 0 and _pos(bm, caster) == (r.teleport_col, r.teleport_row)
    assert min(_cheb(_pos(bm, caster), _pos(bm, f)) for f in foes[:5]) == 1, \
        "the caster lands within 5 ft of a target"
    print("✅ test_steel_wind_strike_five_targets_then_teleport passed")


def test_steel_wind_strike_landing_choice():
    """A legal chosen cell is used; an illegal one (occupied, or far from every target) falls
    back to the engine's pick, the nearest legal cell to the caster."""
    bm, engine, caster, foes = _sws_board()
    want = (8, 9)    # below Foe3 at (8, 8)
    assert engine.is_strike_landing_cell(bm, caster, foes[:5], rpg.Cell(*want), 5)
    r = _cast(engine, bm, caster, _spell("Steel Wind Strike"), targets=foes[:5], landing=want)
    assert _pos(bm, caster) == want and (r.teleport_col, r.teleport_row) == want

    bm, engine, caster, foes = _sws_board()
    occupied = _pos(bm, foes[1])
    assert not engine.is_strike_landing_cell(bm, caster, foes[:2], rpg.Cell(*occupied), 5)
    assert not engine.is_strike_landing_cell(bm, caster, foes[:2], rpg.Cell(1, 9), 5), \
        "far from every target"
    auto = engine.strike_landing_cell(bm, caster, foes[:2], 5)
    _cast(engine, bm, caster, _spell("Steel Wind Strike"), targets=foes[:2], landing=occupied)
    assert _pos(bm, caster) == (auto.col, auto.row), "an occupied cell falls back to the engine's pick"
    assert _cheb(_pos(bm, caster), (5, 5)) == 1, "the pick nearest the caster's old space"
    print("✅ test_steel_wind_strike_landing_choice passed")


def test_steel_wind_strike_is_melee_no_threatened_disadvantage():
    """A melee spell attack takes no Disadvantage from an adjacent enemy; the same attack as a
    ranged spell attack does. Hit rates over many casts, AC set so +12 needs an 11."""
    def hit_rate(melee):
        bm, engine = setup_battle_map(), setup_combat_engine()
        caster = _place(engine, bm, "Ranger", 5, 5, hp=200)
        foe = _place(engine, bm, "Foe", 6, 5, faction=ENEMY, hp=1_000_000)
        _make_caster(engine, bm, caster)
        _set_ac(engine, bm, foe, 23)
        sp = _spell("Steel Wind Strike")
        sp.melee_spell_attack = melee
        sp.strike_teleport_ft = 0      # keep the board still
        hits = 0
        n = 300
        for _ in range(n):
            r = _cast(engine, bm, caster, sp, targets=[foe])
            hits += sum(1 for t in r.target_results if t.target_idx == foe and t.hit)
        return hits / n

    melee, ranged = hit_rate(True), hit_rate(False)
    assert 0.40 <= melee <= 0.62, f"a straight roll hits about half the time, got {melee:.2f}"
    assert ranged <= 0.36, f"Disadvantage hits about a quarter of the time, got {ranged:.2f}"
    print("✅ test_steel_wind_strike_is_melee_no_threatened_disadvantage passed")


if __name__ == "__main__":
    test_new_fields_round_trip()
    test_hail_of_thorns_burst()
    test_hail_of_thorns_upcast_and_resistance()
    test_steel_wind_strike_five_targets_then_teleport()
    test_steel_wind_strike_landing_choice()
    test_steel_wind_strike_is_melee_no_threatened_disadvantage()
    print("\nAll T7.2 spell tests passed.")
