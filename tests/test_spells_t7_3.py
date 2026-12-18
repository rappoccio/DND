#!/usr/bin/env python3
"""
Spell Tiers 6–7, step T7.3 (plans/SPELL_IMPLEMENTATION_PLAN.md): emanations and zones.

  - Cloud of Daggers         : a 5-ft Cube within 60 ft, 4d4 Slashing (+2d4 per slot above 2nd),
                               no save, to each creature in it at cast, and when a creature enters
                               it or ends its turn there; once per creature per turn (2024 rules,
                               user 2026-12-17).
  - Yolande's Regal Presence : a 10-ft Emanation sparing the caster's allies; a creature entering
                               it, ending its turn in it, or swept by it makes a WIS save: 4d6
                               Psychic, Prone and pushed 10 ft on a failure, half damage only on a
                               success. Once per creature per turn.
  - Lightning Ring           : the same 10-ft Emanation (allies spared, user 2026-12-17), CON save,
                               3d6 Lightning + 3d6 Thunder and Deafened for 1 minute on a failure.
                               The Line action comes in T7.4.
  - Conjure Minor Elementals : a 15-ft Emanation; the caster's weapon and spell attack hits on a
                               creature inside it deal +2d8 (+1d8 per slot above 4th) of Acid,
                               Cold, Fire or Lightning, the one the target takes the most from;
                               Difficult Terrain for the caster's enemies.

Only Cloud of Daggers hits anyone at cast (user, 2026-12-17: RAW 2024). Every spell is loaded from
spells.json through helpers._dict_to_spell, so the new fields' JSON parsing is checked too.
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


_FACTIONS = {}


def _place(engine, bm, name, col, row, faction=TEAM, hp=100, size=1, **abilities):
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
    """A CHA caster: DC 20 and +12 to hit at CHA 30."""
    s = engine.get_agent_stats(bm, idx)
    s.can_cast_spell = True
    s.spellcasting_ability = 5  # CHA
    s.cha = cha
    s.str = 30
    s.prof_bonus = 2
    engine.set_agent_stats(bm, idx, s)


def _cast(engine, bm, caster, spell_idx, slot=None, aim=None, targets=()):
    spells = engine.get_agent_spells(bm, caster)
    action = rpg.SpellAction()
    action.caster_idx = caster
    action.spell_idx = spell_idx
    action.slot_level = spells[spell_idx].level if slot is None else slot
    action.target_indices = list(targets)
    if aim is not None:
        action.aoe_col, action.aoe_row = aim
    return engine.execute_spell(bm, action)


def _hp(engine, bm, idx):
    return engine.get_agent_stats(bm, idx).hp_cur


def _pos(bm, idx):
    o = bm.placed_agents[idx].origin
    return (o.col, o.row)


def _walk(engine, bm, idx, col, row):
    bm.placed_agents[idx].init_movement(60)
    return engine.move_agent(bm, idx, rpg.Cell(col, row), rpg.MovementType.Walk)


def _set_mults(engine, bm, idx, **by_type):
    s = engine.get_agent_stats(bm, idx)
    m = list(s.magic_damage_multipliers)
    for name, v in by_type.items():
        m[int(getattr(rpg.MagicDamage, name))] = v
    s.magic_damage_multipliers = m
    engine.set_agent_stats(bm, idx, s)


# ── Data round-trip ──────────────────────────────────────────────────────────

def test_new_fields_round_trip():
    """The T7.3 fields survive spells.json → Spell → dict → Spell."""
    y = _spell("Yolande's Regal Presence")
    assert y.zone_skips_cast and y.zone_conditions and y.zone_once_per_turn
    assert y.moves_with_caster and y.selective_targeting and y.radius == 10
    assert not y.effects_on_begin_turn and y.effects_on_end_turn and y.effects_on_enter
    r = _spell("Lightning Ring")
    assert r.casting_time == rpg.CastingTime.BonusAction and r.requires_concentration
    assert len(r.magic_damage_rolls) == 2
    c = _spell("Conjure Minor Elementals")
    assert (c.emanation_hit_dice, c.emanation_hit_die) == (2, 8) and c.radius == 15
    assert c.geometry == rpg.SpellGeometry.Sphere and c.moves_with_caster
    d = _spell("Cloud of Daggers")
    assert not d.zone_skips_cast and d.zone_once_per_turn and d.upcast_dice_bonus == 2 and d.range == 60
    assert not d.effects_on_begin_turn and d.effects_on_end_turn and d.effects_on_enter
    for spell in (y, c):
        back = _dict_to_spell(_spell_to_dict(spell))
        for f in ("zone_skips_cast", "zone_conditions", "zone_once_per_turn",
                  "emanation_hit_dice", "emanation_hit_die"):
            assert getattr(back, f) == getattr(spell, f), f"{spell.name}.{f} lost in the round-trip"
    print("✅ test_new_fields_round_trip passed")


# ── Cloud of Daggers ─────────────────────────────────────────────────────────

def test_cloud_of_daggers_triggers():
    """4d4 at cast to a creature in the Cube, not again on the same turn; 4d4 at the end of its
    turn; a creature walking in takes it; a cell beside the Cube is outside it."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 2, 5)
    inside = _place(engine, bm, "Goblin", 6, 5, faction=ENEMY)
    walker = _place(engine, bm, "Orc", 9, 5, faction=ENEMY)
    beside = _place(engine, bm, "Wolf", 6, 6, faction=ENEMY)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Cloud of Daggers")])

    r = _cast(engine, bm, caster, 0, aim=(6, 5))
    assert r.valid
    lost = 100 - _hp(engine, bm, inside)
    assert 4 <= lost <= 16, f"4d4 at cast, lost {lost}"
    assert _hp(engine, bm, beside) == 100, "the cell beside the Cube is outside it"
    effects = bm.active_spell_effects
    assert len(effects) == 1 and [(c.col, c.row) for c in effects[0].cells] == [(6, 5)], \
        "the zone is the one 5-ft cell"

    engine.begin_turn(bm, inside)
    hp = _hp(engine, bm, inside)
    assert hp == 100 - lost, "no start-of-turn damage"
    assert _walk(engine, bm, inside, 6, 4) and _walk(engine, bm, inside, 6, 5)
    lost = hp - _hp(engine, bm, inside)
    assert 4 <= lost <= 16, f"4d4 on re-entering on its own turn, lost {lost}"
    hp = _hp(engine, bm, inside)
    engine.end_turn(bm, inside)
    assert _hp(engine, bm, inside) == hp, "once per turn: ending the turn there does nothing more"

    engine.begin_turn(bm, beside)
    engine.end_turn(bm, beside)
    assert _hp(engine, bm, beside) == 100, "ending a turn beside the Cube does nothing"

    engine.begin_turn(bm, walker)
    bm.set_agent_position(inside, rpg.Cell(8, 8))      # clear the Cube for the walker
    assert _walk(engine, bm, walker, 6, 5)
    lost = 100 - _hp(engine, bm, walker)
    assert 4 <= lost <= 16, f"4d4 on entering, lost {lost}"
    print("✅ test_cloud_of_daggers_triggers passed")


def test_cloud_of_daggers_large_creature():
    """The Cube on any cell of a Large creature's space hits it at cast and at the end of its turn."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 2, 5)
    ogre = _place(engine, bm, "Ogre", 6, 5, faction=ENEMY, size=2)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Cloud of Daggers")])
    assert _cast(engine, bm, caster, 0, aim=(7, 6)).valid      # the far corner of its 2x2
    lost = 100 - _hp(engine, bm, ogre)
    assert 4 <= lost <= 16, f"4d4 at cast, lost {lost}"
    engine.begin_turn(bm, ogre)
    hp = _hp(engine, bm, ogre)
    engine.end_turn(bm, ogre)
    lost = hp - _hp(engine, bm, ogre)
    assert 4 <= lost <= 16, f"4d4 at the end of its turn, lost {lost}"
    print("✅ test_cloud_of_daggers_large_creature passed")


def test_cloud_of_daggers_upcast():
    """A 4th-level slot stores 8d4 on the zone."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 2, 5)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Cloud of Daggers")])
    assert _cast(engine, bm, caster, 0, slot=4, aim=(6, 5)).valid
    rolls = bm.active_spell_effects[0].spell.physical_damage_rolls
    assert rolls[0].num_dice == 8 and rolls[0].die_size == 4
    print("✅ test_cloud_of_daggers_upcast passed")


def test_cloud_of_daggers_move():
    """The Magic action teleports the Cube up to 30 ft from where it is: a creature it lands on takes
    4d4 (once per turn), the one it left takes nothing; 35 ft is refused; no slot, concentration
    kept; the sub_action's moves_zone survives the dict round-trip."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Wizard", 1, 5)
    first = _place(engine, bm, "Goblin", 3, 5, faction=ENEMY)
    second = _place(engine, bm, "Orc", 9, 5, faction=ENEMY)
    _make_caster(engine, bm, caster)
    cod = _spell("Cloud of Daggers")
    assert list(cod.sub_action) and cod.sub_action[0].moves_zone and cod.sub_action[0].range == 30
    assert _dict_to_spell(_spell_to_dict(cod)).sub_action[0].moves_zone, "moves_zone lost in round-trip"
    engine.set_agent_spells(bm, caster, [cod])
    assert _cast(engine, bm, caster, 0, aim=(3, 5)).valid
    hp_first = _hp(engine, bm, first)

    engine.end_turn(bm, caster)
    engine.begin_turn(bm, caster)
    assert engine.repeat_action_spell_idx(bm, caster) == 0
    zc = engine.spell_zone_center(bm, caster, 0)
    assert (zc.col, zc.row) == (3, 5)
    slots = list(engine.get_agent_stats(bm, caster).spell_slots_remaining)
    r = engine.repeat_action_cast(bm, caster, 9, 5)
    assert r.valid and r.spell_name == "Move Cloud of Daggers"
    assert [(c.col, c.row) for c in bm.active_spell_effects[0].cells] == [(9, 5)]
    lost = 100 - _hp(engine, bm, second)
    assert 4 <= lost <= 16, f"4d4 when the Cube moves into its space, lost {lost}"
    assert _hp(engine, bm, first) == hp_first, "the creature it left takes nothing"
    assert list(engine.get_agent_stats(bm, caster).spell_slots_remaining) == slots, "no slot"
    c = engine.get_agent_conditions(bm, caster)
    assert c.concentrating and c.concentrating_on == "Cloud of Daggers"

    # Once per turn: away and back again this turn does nothing more.
    hp_second = _hp(engine, bm, second)
    assert engine.repeat_action_cast(bm, caster, 10, 5).valid
    assert engine.repeat_action_cast(bm, caster, 9, 5).valid
    assert _hp(engine, bm, second) == hp_second, "once per turn"

    # 35 ft from the Cube is out of range, though 5 ft from the caster: refused.
    assert not engine.repeat_action_cast(bm, caster, 2, 5).valid
    assert [(c.col, c.row) for c in bm.active_spell_effects[0].cells] == [(9, 5)]

    # Concentration gone: no Cube, no move.
    engine.drop_concentration(bm, caster)
    assert engine.repeat_action_spell_idx(bm, caster) == -1
    assert not bm.active_spell_effects
    print("✅ test_cloud_of_daggers_move passed")


# ── Yolande's Regal Presence ─────────────────────────────────────────────────

def _yolande_board():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Bard", 3, 5, hp=200)
    enemy = _place(engine, bm, "Ogre", 4, 5, faction=ENEMY, hp=200, wis=1)
    ally = _place(engine, bm, "Fighter", 3, 6, hp=200, wis=1)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Yolande's Regal Presence")])
    return bm, engine, caster, enemy, ally


def test_yolande_end_of_turn_prone_and_push():
    """No hit at cast or at the start of a turn; ending its turn inside, an enemy that fails the
    WIS save takes 4d6 Psychic, falls Prone and is pushed 10 ft away. The ally is spared."""
    bm, engine, caster, enemy, ally = _yolande_board()
    assert _cast(engine, bm, caster, 0).valid
    assert _hp(engine, bm, enemy) == 200, "no damage at cast"

    engine.begin_turn(bm, enemy)
    assert _hp(engine, bm, enemy) == 200, "the start of a turn is not a trigger"
    engine.end_turn(bm, enemy)
    lost = 200 - _hp(engine, bm, enemy)
    assert 4 <= lost <= 24, f"4d6 Psychic, lost {lost}"
    assert engine.get_agent_conditions(bm, enemy).prone
    assert _pos(bm, enemy) == (6, 5), f"pushed 10 ft away from the caster, at {_pos(bm, enemy)}"

    engine.begin_turn(bm, ally)
    engine.end_turn(bm, ally)
    assert _hp(engine, bm, ally) == 200 and not engine.get_agent_conditions(bm, ally).prone, \
        "the caster's ally is spared"
    print("✅ test_yolande_end_of_turn_prone_and_push passed")


def test_yolande_once_per_turn():
    """An enemy that walks in on its turn is hit once; ending that same turn inside does nothing more."""
    bm, engine, caster, enemy, ally = _yolande_board()
    bm.set_agent_position(enemy, rpg.Cell(8, 5))
    assert _cast(engine, bm, caster, 0).valid
    engine.begin_turn(bm, enemy)
    assert _walk(engine, bm, enemy, 5, 5)
    hp = _hp(engine, bm, enemy)
    assert hp < 200, "entering the Emanation is a trigger"
    bm.set_agent_position(enemy, rpg.Cell(4, 4))  # the failed save pushed it out; put it back in
    engine.end_turn(bm, enemy)
    assert _hp(engine, bm, enemy) == hp, "once per turn: no second hit at the end of the same turn"
    print("✅ test_yolande_once_per_turn passed")


def test_yolande_sweeps_onto_a_creature():
    """The caster walking up to an enemy sweeps the Emanation onto it: a trigger."""
    bm, engine, caster, enemy, ally = _yolande_board()
    bm.set_agent_position(enemy, rpg.Cell(9, 5))
    assert _cast(engine, bm, caster, 0).valid
    engine.begin_turn(bm, caster)
    assert _walk(engine, bm, caster, 7, 5)
    assert _hp(engine, bm, enemy) < 200 and engine.get_agent_conditions(bm, enemy).prone
    print("✅ test_yolande_sweeps_onto_a_creature passed")


# ── Lightning Ring ───────────────────────────────────────────────────────────

def test_lightning_ring_deafens():
    """A Bonus Action; nothing at cast; an enemy ending its turn inside fails the CON save: 3d6
    Lightning + 3d6 Thunder, Deafened. The ally beside the caster is spared."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Sorcerer", 3, 5, hp=200)
    enemy = _place(engine, bm, "Ogre", 4, 5, faction=ENEMY, hp=200, con=1)
    ally = _place(engine, bm, "Fighter", 3, 6, hp=200, con=1)
    _make_caster(engine, bm, caster)
    engine.set_agent_spells(bm, caster, [_spell("Lightning Ring")])

    assert _cast(engine, bm, caster, 0).valid
    assert _hp(engine, bm, enemy) == 200, "no damage at cast"
    engine.begin_turn(bm, enemy)
    engine.end_turn(bm, enemy)
    lost = 200 - _hp(engine, bm, enemy)
    assert 6 <= lost <= 36, f"3d6 + 3d6, lost {lost}"
    assert engine.get_agent_conditions(bm, enemy).deafened, "Deafened on a failed save"

    engine.begin_turn(bm, ally)
    engine.end_turn(bm, ally)
    assert _hp(engine, bm, ally) == 200 and not engine.get_agent_conditions(bm, ally).deafened
    print("✅ test_lightning_ring_deafens passed")


# ── Conjure Minor Elementals ─────────────────────────────────────────────────

def _cme_board():
    bm, engine = setup_battle_map(), setup_combat_engine()
    caster = _place(engine, bm, "Druid", 3, 5, hp=200)
    near = _place(engine, bm, "Ogre", 4, 5, faction=ENEMY, hp=1000, ac=1)
    far = _place(engine, bm, "Wolf", 8, 5, faction=ENEMY, hp=1000, ac=1)
    _make_caster(engine, bm, caster)
    for i in (near, far):
        s = engine.get_agent_stats(bm, i)
        s.base_ac = 1
        engine.set_agent_stats(bm, i, s)
    engine.set_agent_spells(bm, caster, [_spell("Conjure Minor Elementals"), _spell("Fire Bolt")])
    return bm, engine, caster, near, far


def _weapon_hits(engine, bm, a, t, n=12):
    out = []
    for _ in range(n):
        engine.begin_turn(bm, a)
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        if r.hit:
            out.append(r)
    assert out
    return out


def _rider(r):
    return [d for name, d in r.damage_breakdown if name == "conjure minor elementals"]


def test_cme_weapon_rider_inside_only():
    """No damage at cast; every weapon hit on a creature inside the 15-ft Emanation adds 2d8 of
    the element the target takes the most from (Cold here); none before the cast."""
    bm, engine, caster, near, far = _cme_board()
    for r in _weapon_hits(engine, bm, caster, near, n=4):
        assert not _rider(r), "no rider before the spell"
    _set_mults(engine, bm, near, Acid=0.0, Fire=0.5, Lightning=0.0, Cold=2.0)

    hp = _hp(engine, bm, near)
    assert _cast(engine, bm, caster, 0).valid
    assert _hp(engine, bm, near) == hp, "no damage at cast"
    for r in _weapon_hits(engine, bm, caster, near):
        rider = _rider(r)
        assert rider, "every hit on a creature in the Emanation"
        assert 4 <= rider[0] <= (64 if r.critical else 32), f"2d8 Cold doubled by vulnerability: {rider}"
        assert rpg.MagicDamage.Cold in list(r.magic_damage_types)
    print("✅ test_cme_weapon_rider_inside_only passed")


def test_cme_outside_and_spell_attack():
    """A creature 25 ft away is outside the Emanation; a Fire Bolt hit on one inside gets the rider
    too (the target is immune to Fire, so any damage is the rider's)."""
    bm, engine, caster, near, far = _cme_board()
    assert _cast(engine, bm, caster, 0).valid
    _set_mults(engine, bm, far, Fire=0.0)
    _set_mults(engine, bm, near, Fire=0.0, Acid=0.0, Lightning=0.0)
    far_hits = near_hits = 0
    for _ in range(10):
        engine.begin_turn(bm, caster)
        r = _cast(engine, bm, caster, 1, targets=[far])
        for t in r.target_results:
            if t.hit:
                far_hits += 1
                assert t.total_damage == 0, "Fire-immune and outside the Emanation: nothing"
        engine.begin_turn(bm, caster)
        r = _cast(engine, bm, caster, 1, targets=[near])
        for t in r.target_results:
            if t.hit:
                near_hits += 1
                assert 2 <= t.total_damage <= 32, f"the 2d8 Cold rider alone, got {t.total_damage}"
    assert far_hits and near_hits
    print("✅ test_cme_outside_and_spell_attack passed")


def test_cme_upcast_and_enemy_terrain():
    """A 6th-level slot rolls 4d8; the Emanation's Difficult Terrain spares the caster's allies."""
    bm, engine, caster, near, far = _cme_board()
    assert _cast(engine, bm, caster, 0, slot=6).valid
    best = max(d for r in _weapon_hits(engine, bm, caster, near, n=30) if not r.critical
               for d in _rider(r))
    assert best > 16, f"4d8 should beat 2d8's maximum over 30 hits, best {best}"
    terrains = [t for t in bm.active_terrain_effects if t.source_agent_idx == caster]
    assert terrains and terrains[0].spares_source_allies, "Difficult Terrain for enemies only"
    print("✅ test_cme_upcast_and_enemy_terrain passed")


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
