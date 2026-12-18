#!/usr/bin/env python3
"""Eldritch Hex (Great Old One Warlock L10), plans/WARLOCK_BLADE_FEATURES_HANDOFF.md B2.

"When you cast Hex and choose an ability, the target also has Disadvantage on saving throws of the
chosen ability for the duration of the spell."

  - Hex records its chosen ability (Stats.hex_ability) from SpellAction.curse_choice; unspecified,
    the engine picks the target's weakest save (ability mod + proficiency).
  - A GOO 10+ caster's Hexed target has Disadvantage on saves of that ability, nowhere else.
  - Not for a GOO 9 or a non-GOO caster; not after Hex ends (concentration drop).
  - Moving Hex to a new creature moves the ability with it.
  - Real save rolls feel it (roll_fixed_dc_save fails more often).
"""

import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle
from test_cantrip_scaling import _load_spell

SA = rpg.SaveAbility


def _board(level=10, subclass=rpg.WarlockSubclass.GreatOldOne, seed=None):
    """A Warlock at (5,5) with Hex, a foe at (6,5) and a second foe at (5,6)."""
    bm = setup_battle_map()
    engine = setup_combat_engine() if seed is None else rpg.CombatEngine(seed)
    wl = add_agent_to_battle(engine, bm, create_test_agent("Warlock", 5, 5))
    foe = add_agent_to_battle(engine, bm, create_test_agent("Foe", 6, 5))
    foe2 = add_agent_to_battle(engine, bm, create_test_agent("Foe2", 5, 6))
    s = rpg.Stats()
    s.set_class_level(rpg.CharacterClass.Warlock, level)
    s.warlock_subclass = subclass
    s.cha = 18
    s.hp_max = s.hp_cur = 60
    s.can_cast_spell = True
    s.spellcasting_ability = 5   # CHA
    s.initialize_class_resources(rpg.CharacterClass.Warlock, level)
    s.spell_slots_remaining = list(s.spell_slots_max)
    engine.set_agent_stats(bm, wl, s)
    engine.set_agent_spells(bm, wl, [_load_spell("Hex")])
    for f in (foe, foe2):   # flat 10s: every save +0 unless a test changes it
        fs = engine.get_agent_stats(bm, f)
        fs.str = fs.dex = fs.con = fs.intel = fs.wis = fs.cha = 10
        fs.hp_max = fs.hp_cur = 200
        engine.set_agent_stats(bm, f, fs)
    return bm, engine, wl, foe, foe2


def _cast_hex(engine, bm, wl, target, choice=-1):
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level = wl, 0, 0
    a.target_indices = [target]
    a.curse_choice = choice
    engine.begin_turn(bm, wl)
    engine.execute_spell(bm, a)
    assert engine.get_agent_conditions(bm, wl).concentrating_on == "Hex", "Hex should be up"


def _dis(engine, bm, idx):
    """The abilities on which `idx` has save Disadvantage."""
    abilities = [SA.SaveStr, SA.SaveDex, SA.SaveCon, SA.SaveInt, SA.SaveWis, SA.SaveCha]
    return [ab for ab in abilities if engine.curse_save_disadvantage(bm, idx, ab)]


def test_goo10_hex_on_wis_gives_wis_save_disadvantage():
    bm, engine, wl, foe, _ = _board()
    _cast_hex(engine, bm, wl, foe, choice=int(SA.SaveWis))
    assert engine.get_agent_stats(bm, wl).hex_ability == int(SA.SaveWis)
    assert _dis(engine, bm, foe) == [SA.SaveWis], _dis(engine, bm, foe)
    print("✅ test_goo10_hex_on_wis_gives_wis_save_disadvantage passed")


def test_unspecified_choice_picks_weakest_save():
    bm, engine, wl, foe, _ = _board()
    fs = engine.get_agent_stats(bm, foe)
    fs.intel = 6          # -2: the weakest save
    fs.con = 6            # -2 too, but proficient → +2 net
    fs.save_prof_con = True
    fs.prof_bonus = 4
    engine.set_agent_stats(bm, foe, fs)
    _cast_hex(engine, bm, wl, foe)
    assert engine.get_agent_stats(bm, wl).hex_ability == int(SA.SaveInt)
    assert _dis(engine, bm, foe) == [SA.SaveInt], _dis(engine, bm, foe)
    print("✅ test_unspecified_choice_picks_weakest_save passed")


def test_no_disadvantage_below_l10_or_other_patron():
    for level, sub in ((9, rpg.WarlockSubclass.GreatOldOne), (10, rpg.WarlockSubclass.Fiend)):
        bm, engine, wl, foe, _ = _board(level=level, subclass=sub)
        _cast_hex(engine, bm, wl, foe, choice=int(SA.SaveWis))
        assert _dis(engine, bm, foe) == [], (level, sub, _dis(engine, bm, foe))
    print("✅ test_no_disadvantage_below_l10_or_other_patron passed")


def test_ends_with_hex():
    bm, engine, wl, foe, _ = _board()
    _cast_hex(engine, bm, wl, foe, choice=int(SA.SaveWis))
    engine.drop_concentration(bm, wl)
    assert engine.get_agent_stats(bm, wl).hex_ability == -1, "the chosen ability clears with Hex"
    assert _dis(engine, bm, foe) == [], "no Disadvantage once Hex ends"
    print("✅ test_ends_with_hex passed")


def test_moving_hex_moves_the_ability():
    bm, engine, wl, foe, foe2 = _board()
    _cast_hex(engine, bm, wl, foe, choice=int(SA.SaveCon))
    fs = engine.get_agent_stats(bm, foe)
    fs.hp_cur = 0                      # the Hexed creature drops: Hex may move
    engine.set_agent_stats(bm, foe, fs)
    engine.begin_turn(bm, wl)
    assert engine.move_hunters_mark(bm, wl, foe2), "Hex should move to the second foe"
    assert _dis(engine, bm, foe2) == [SA.SaveCon], _dis(engine, bm, foe2)
    assert _dis(engine, bm, foe) == []
    print("✅ test_moving_hex_moves_the_ability passed")


def test_real_saves_fail_more_often():
    """roll_fixed_dc_save at DC 11 with a +0 save: ~50% pass plain, ~25% with Disadvantage."""
    def pass_rate(hexed):
        bm, engine, wl, foe, _ = _board(seed=1234)
        if hexed:
            _cast_hex(engine, bm, wl, foe, choice=int(SA.SaveWis))
        n = 400
        return sum(engine.roll_fixed_dc_save(bm, foe, SA.SaveWis, 11, "test") for _ in range(n)) / n
    plain, hexed = pass_rate(False), pass_rate(True)
    assert 0.40 < plain < 0.60, plain
    assert 0.17 < hexed < 0.33, hexed
    print(f"✅ test_real_saves_fail_more_often passed (plain {plain:.2f}, hexed {hexed:.2f})")


if __name__ == "__main__":
    test_goo10_hex_on_wis_gives_wis_save_disadvantage()
    test_unspecified_choice_picks_weakest_save()
    test_no_disadvantage_below_l10_or_other_patron()
    test_ends_with_hex()
    test_moving_hex_moves_the_ability()
    test_real_saves_fail_more_often()
    print("\n✅ All Eldritch Hex tests passed!")
