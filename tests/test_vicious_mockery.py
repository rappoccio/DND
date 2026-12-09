#!/usr/bin/env python3
"""
Vicious Mockery (2024 PHB / SRD 5.2) — ADDRESSING_OPEN_ITEMS.md SP1 (D3).

A WIS save, not a spell attack. On a failed save the target takes 1d6 Psychic and is Mocked:
Disadvantage on the next attack roll it makes before the end of its next turn. Mocked is a
one-shot flag (Agent::Conditions::mocked): consumed by the next weapon or spell attack roll,
or cleared when the mocked creature's own turn ends. A successful save: no damage, no Mocked.

The spell comes straight from gui/spells.json via the real helpers._dict_to_spell.
"""

import sys
import os

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_cantrip_scaling import _spell_dicts, _load_spell, _place, _caster, _cast
from test_helpers import setup_battle_map, setup_combat_engine
from test_weapon_mastery import _mk_weapon, _three, _NO_MASTERY


def _cond(engine, bm, idx):
    return engine.get_agent_conditions(bm, idx)


def _setup(foe_wis=1, weak_caster=False):
    """Bard-ish caster at (5,5), foe adjacent at (6,5), bystander at (7,5)."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Bard", 5, 5, 1)
    foe = _place(engine, bm, "Orc", 6, 5, 2)
    other = _place(engine, bm, "Bystander", 7, 5, 1)
    _caster(engine, bm, me, {rpg.CharacterClass.Bard: 1})   # save DC 48
    if weak_caster:
        s = engine.get_agent_stats(bm, me)
        s.intel = 1
        s.prof_bonus = 0                                     # save DC 3
        engine.set_agent_stats(bm, me, s)
    s = engine.get_agent_stats(bm, foe)
    s.wis = foe_wis
    engine.set_agent_stats(bm, foe, s)
    return bm, engine, me, foe, other


def _mock(bm, engine, me, foe):
    res = _cast(engine, bm, me, _load_spell("Vicious Mockery"), [foe])
    trs = [tr for tr in res.target_results if tr.target_idx == foe]
    assert trs, "the foe should be a target"
    return trs[0]


# ─────────────────────────────────────────────────────────────────────────────

def test_json_is_a_wis_save():
    vm = next(d for d in _spell_dicts() if d["name"] == "Vicious Mockery")
    assert vm["attack_type"] == "Save", "Vicious Mockery is a save, not a spell attack"
    assert vm["save_ability"] == "SaveWis"
    sp = _load_spell("Vicious Mockery")
    assert sp.attack_type == rpg.SpellAttack.Save
    print("✅ test_json_is_a_wis_save passed")


def test_failed_save_damages_and_mocks():
    bm, engine, me, foe, _ = _setup(foe_wis=1)
    assert not _cond(engine, bm, foe).mocked
    tr = _mock(bm, engine, me, foe)
    assert not tr.saved, "WIS 1 vs DC 48 must fail"
    assert tr.total_damage > 0, "a failed save takes the Psychic damage"
    assert _cond(engine, bm, foe).mocked, "a failed save leaves the target Mocked"
    print("✅ test_failed_save_damages_and_mocks passed")


def test_successful_save_no_damage_no_mock():
    bm, engine, me, foe, _ = _setup(foe_wis=30, weak_caster=True)
    tr = _mock(bm, engine, me, foe)
    assert tr.saved, "WIS 30 vs DC 3 must succeed"
    assert tr.total_damage == 0, "a save cantrip deals nothing on a success"
    assert not _cond(engine, bm, foe).mocked, "a successful save does not Mock"
    print("✅ test_successful_save_no_damage_no_mock passed")


def test_next_weapon_attack_has_disadvantage_and_consumes():
    bm, engine, me, foe, other = _setup()
    engine.set_agent_weapons(bm, foe, _three([_mk_weapon("Club", _NO_MASTERY)]))
    _mock(bm, engine, me, foe)
    assert _cond(engine, bm, foe).mocked

    r = engine.execute_action(bm, rpg.Attack(foe, other, 0))
    assert r.disadvantage, "the Mocked creature's next attack roll has Disadvantage"
    assert not _cond(engine, bm, foe).mocked, "Mocked is consumed by that attack"

    r2 = engine.execute_action(bm, rpg.Attack(foe, other, 0))
    assert not r2.disadvantage, "only the one attack suffers Disadvantage"
    print("✅ test_next_weapon_attack_has_disadvantage_and_consumes passed")


def test_spell_attack_consumes_mocked():
    bm, engine, me, foe, other = _setup()
    _mock(bm, engine, me, foe)
    assert _cond(engine, bm, foe).mocked
    _caster(engine, bm, foe, {rpg.CharacterClass.Wizard: 1})
    _cast(engine, bm, foe, _load_spell("Fire Bolt"), [other])
    assert not _cond(engine, bm, foe).mocked, "a spell attack roll uses up Mocked too"
    print("✅ test_spell_attack_consumes_mocked passed")


def test_lapses_at_end_of_targets_turn_only():
    bm, engine, me, foe, _ = _setup()
    _mock(bm, engine, me, foe)
    engine.end_turn(bm, me)                       # the caster's turn ending leaves it in place
    assert _cond(engine, bm, foe).mocked, "Mocked lasts into the target's next turn"
    engine.begin_turn(bm, foe)
    assert _cond(engine, bm, foe).mocked, "Mocked survives the start of the target's turn"
    engine.end_turn(bm, foe)
    assert not _cond(engine, bm, foe).mocked, "an unused Mocked lapses as the target's turn ends"
    print("✅ test_lapses_at_end_of_targets_turn_only passed")


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)
             and v.__module__ == __name__]
    failed = 0
    for t in tests:
        try:
            t()
        except Exception as e:  # noqa: BLE001
            failed += 1
            print(f"❌ {t.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)
