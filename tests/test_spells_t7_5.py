#!/usr/bin/env python3
"""
Spell Tiers 6–7, step T7.5 (plans/SPELL_IMPLEMENTATION_PLAN.md): Mental Prison.

  - INT save; 5d10 Psychic on a success OR a failure (full_damage_on_save); a creature that
    can't be Charmed succeeds automatically (charm_immune_auto_saves).
  - Failure (S5): Restrained, Blinded and Deafened for the duration (concentration, 1 minute),
    with a "MentalPrison" marker that remembers the target's cell.
  - Moved out of the cell (forced movement, teleport), or a melee attack: 10d10 Psychic and the
    spell ends (CombatEngine::mentalPrisonBreakout).
"""

import sys
import os
import json

GUI_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui")
sys.path.insert(0, GUI_DIR)

import rpg_battle_map as rpg
from helpers import _dict_to_spell, _spell_to_dict
from test_helpers import (setup_battle_map, setup_combat_engine, create_test_agent,
                          add_agent_to_battle, create_melee_weapon)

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
    """A CHA caster with DC 20 at CHA 30: an INT 1 target can't make it."""
    s = engine.get_agent_stats(bm, idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 5  # CHA
    s.cha = cha
    s.prof_bonus = 2
    engine.set_agent_stats(bm, idx, s)


def _cast(engine, bm, caster, target):
    engine.set_agent_spells(bm, caster, [_spell("Mental Prison")])
    action = rpg.SpellAction()
    action.caster_idx = caster
    action.spell_idx = 0
    action.slot_level = 6
    action.target_indices = [target]
    return engine.execute_spell(bm, action)


def _hp(engine, bm, idx):
    return engine.get_agent_stats(bm, idx).hp_cur


def _conds(engine, idx):
    return {c.condition_name for c in engine.active_agent_conditions if c.agent_idx == idx}


def _imprison(hp=200, with_foe=False):
    """A caster and an INT 1 victim (fails DC 20) caught in a Mental Prison. with_foe adds a TEAM
    creature beside the victim first (placing agents rebuilds them, so it can't come later)."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Warlock", 5, 5, hp=60)
    victim = _place(engine, bm, "Ogre", 9, 5, faction=ENEMY, hp=hp, intel=1)
    foe = _place(engine, bm, "Squire", 10, 5, hp=200) if with_foe else -1
    _make_caster(engine, bm, caster)
    r = _cast(engine, bm, caster, victim)
    assert r.valid
    return (bm, engine, caster, victim, foe) if with_foe else (bm, engine, caster, victim)


def _assert_ended(engine, bm, caster, victim):
    assert not (_conds(engine, victim) & {"MentalPrison", "Restrained", "Blinded", "Deafened"}), \
        f"the spell ends: {_conds(engine, victim)}"
    c = engine.get_agent_conditions(bm, victim)
    assert not c.restrained and not c.blinded and not c.deafened, "the flags go with it"
    assert not engine.get_agent_conditions(bm, caster).concentrating, "concentration ends too"


# ── Data ─────────────────────────────────────────────────────────────────────

def test_data_round_trip():
    """The T7.5 Spell fields survive spells.json → Spell → dict → Spell."""
    s = _spell("Mental Prison")
    assert s.full_damage_on_save and s.charm_immune_auto_saves
    assert s.requires_concentration and s.level == 6 and s.range == 60
    back = _dict_to_spell(_spell_to_dict(s))
    assert back.full_damage_on_save and back.charm_immune_auto_saves, "lost in the round-trip"
    assert [c.condition_name for c in s.conditions] == \
        ["MentalPrison", "Restrained", "Blinded", "Deafened"]
    print("✅ test_data_round_trip passed")


# ── The cast ─────────────────────────────────────────────────────────────────

def test_failed_save_imprisons():
    """A failed INT save: 5d10 Psychic, Restrained + Blinded + Deafened, the cell remembered."""
    bm, engine, caster, victim = _imprison()
    assert 200 - 50 <= _hp(engine, bm, victim) <= 200 - 5, f"5d10 expected, hp {_hp(engine, bm, victim)}"
    c = engine.get_agent_conditions(bm, victim)
    assert c.restrained and c.blinded and c.deafened, "Restrained, Blinded and Deafened"
    marker = [m for m in engine.active_agent_conditions
              if m.agent_idx == victim and m.condition_name == "MentalPrison"]
    assert len(marker) == 1 and (marker[0].prison_col, marker[0].prison_row) == (9, 5)
    cc = engine.get_agent_conditions(bm, caster)
    assert cc.concentrating and cc.concentrating_on == "Mental Prison"
    print("✅ test_failed_save_imprisons passed")


def test_successful_save_takes_full_damage():
    """A success still takes the full 5d10 (not half), and nothing else lands."""
    for _ in range(20):
        bm, engine = setup_battle_map(), setup_combat_engine()
        caster = _place(engine, bm, "Warlock", 5, 5, hp=60)
        sage = _place(engine, bm, "Sage", 9, 5, faction=ENEMY, hp=200, intel=30)  # +10 vs DC 10
        _make_caster(engine, bm, caster, cha=10)
        r = _cast(engine, bm, caster, sage)
        tr = r.target_results[0]
        if not tr.saved:
            continue   # a natural 1 isn't an automatic failure on a save; just retry on a miss
        assert tr.total_damage >= 5, f"a success takes the full 5d10, got {tr.total_damage}"
        assert not (_conds(engine, sage) & {"MentalPrison", "Restrained"}), "no prison on a success"
        print("✅ test_successful_save_takes_full_damage passed")
        return
    raise AssertionError("never saw a successful save")


def test_full_damage_on_save_not_halved():
    """Over many saved casts, some damage exceeds 25: half of 5d10 never could."""
    best = 0
    for _ in range(60):
        bm, engine = setup_battle_map(), setup_combat_engine()
        caster = _place(engine, bm, "Warlock", 5, 5, hp=60)
        sage = _place(engine, bm, "Sage", 9, 5, faction=ENEMY, hp=200, intel=30)
        _make_caster(engine, bm, caster, cha=10)
        tr = _cast(engine, bm, caster, sage).target_results[0]
        if tr.saved:
            best = max(best, tr.total_damage)
    assert best > 25, f"saved damage never above 25 ({best}): it is being halved"
    print("✅ test_full_damage_on_save_not_halved passed")


def test_charm_immune_succeeds_automatically():
    """A creature that can't be Charmed succeeds on the save: the damage, no prison."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Warlock", 5, 5, hp=60)
    blank = _place(engine, bm, "Blank", 9, 5, faction=ENEMY, hp=200, intel=1)
    _make_caster(engine, bm, caster)
    s = engine.get_agent_stats(bm, blank)
    s.immune_charm = True   # Mind Blank
    engine.set_agent_stats(bm, blank, s)
    tr = _cast(engine, bm, caster, blank).target_results[0]
    assert tr.saved, "a charm-immune INT 1 target still succeeds"
    assert tr.total_damage >= 5 and _hp(engine, bm, blank) <= 195, "the full damage still lands"
    assert "MentalPrison" not in _conds(engine, blank)
    print("✅ test_charm_immune_succeeds_automatically passed")


# ── Breaking out ─────────────────────────────────────────────────────────────

def test_forced_movement_out_breaks_the_prison():
    """Pushed out of its cell: 10d10 Psychic at the next check, and the spell ends."""
    bm, engine, caster, victim = _imprison(hp=300)
    hp0 = _hp(engine, bm, victim)
    assert bm.force_move_agent(victim, rpg.Cell(5, 5), 10) > 0
    engine.check_mental_prisons(bm)
    lost = hp0 - _hp(engine, bm, victim)
    assert 10 <= lost <= 100, f"10d10 expected, lost {lost}"
    _assert_ended(engine, bm, caster, victim)
    print("✅ test_forced_movement_out_breaks_the_prison passed")


def test_teleport_out_breaks_the_prison():
    """Teleporting out of the cell breaks out at once."""
    bm, engine, caster, victim = _imprison(hp=300)
    hp0 = _hp(engine, bm, victim)
    assert engine.teleport_agent(bm, victim, 7, 5)
    assert 10 <= hp0 - _hp(engine, bm, victim) <= 100
    _assert_ended(engine, bm, caster, victim)
    print("✅ test_teleport_out_breaks_the_prison passed")


def test_melee_attack_breaks_the_prison():
    """A melee attack from inside: 10d10 Psychic and the spell ends."""
    bm, engine, caster, victim, foe = _imprison(hp=300, with_foe=True)
    engine.set_agent_weapons(bm, victim, [create_melee_weapon(), rpg.Weapon(), rpg.Weapon()])
    hp0 = _hp(engine, bm, victim)
    r = engine.execute_action(bm, rpg.Attack(victim, foe, 0))
    assert r.valid, "Restrained and Blinded don't forbid the swing"
    assert 10 <= hp0 - _hp(engine, bm, victim) <= 100
    _assert_ended(engine, bm, caster, victim)
    print("✅ test_melee_attack_breaks_the_prison passed")


def test_staying_put_is_safe_and_concentration_ends_it():
    """A turn in the cell costs nothing; dropping concentration frees it with no damage."""
    bm, engine, caster, victim = _imprison(hp=300)
    hp0 = _hp(engine, bm, victim)
    engine.begin_turn(bm, victim)
    engine.end_turn(bm, victim)
    assert _hp(engine, bm, victim) == hp0, "no break-out while it stays put"
    assert "MentalPrison" in _conds(engine, victim)
    engine.drop_concentration(bm, caster)
    assert _hp(engine, bm, victim) == hp0
    _assert_ended(engine, bm, caster, victim)
    print("✅ test_staying_put_is_safe_and_concentration_ends_it passed")


if __name__ == "__main__":
    test_data_round_trip()
    test_failed_save_imprisons()
    test_successful_save_takes_full_damage()
    test_full_damage_on_save_not_halved()
    test_charm_immune_succeeds_automatically()
    test_forced_movement_out_breaks_the_prison()
    test_teleport_out_breaks_the_prison()
    test_melee_attack_breaks_the_prison()
    test_staying_put_is_safe_and_concentration_ends_it()
    print("\nAll T7.5 tests passed")
