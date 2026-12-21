#!/usr/bin/env python3
"""Automated (Level 4) use of the Pact of the Blade features, plans/WARLOCK_BLADE_NPC_HANDOFF.md B5.

Policies signed off by the user 2026-12-18:
  P1 Eldritch Smite on a pact-weapon hit with the Bonus Action free, when the hit is a critical, when
     the smite's average would drop the target, or when more than one pact slot is left.
  P2 Clairvoyant Combatant with a spare Bonus Action: the free use only (never a Pact slot), no live
     bond, at the creature it attacked; skipped when that creature passes the WIS save 75%+ of the time.
  P3 Hurl Through Hell on a hit: the free use only, at a target with 25+ HP, a CHA save chance of 60% or
     less, and no living enemy with more current HP.
  P4 Create Thrall: tests/test_action_menu.py, test_automated_create_thrall.
  P5 Eldritch Hex: an automated cast keeps the weakest-save default.
"""

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_buffs import Board
from test_cantrip_scaling import _load_spell

W = rpg.WarlockSubclass
SA = rpg.SaveAbility


def _pact_blade():
    w = rpg.Weapon()
    w.name = "Pact Blade"
    w.type = rpg.WeaponType.Melee
    w.reach_ft = w.range_short_feet = w.range_long_feet = 5
    w.proficient = True
    w.pact_weapon = True
    w.bonus_hit = 50
    pr = rpg.PhysicalDamageRoll()
    pr.type = rpg.PhysicalDamage.Slashing
    pr.num_dice, pr.die_size = 1, 8
    w.physical_damage_types = [pr]
    return w


def _blade(level, subclass, invocations=(), spells=(), foe_hp=500, others=(), wl_cha=20, **foe):
    """An automated warlock at (5,5) with a Pact Blade (1d8 + CHA damage, never misses but on a 1), a
    foe at (6,5) with AC 1 and every ability 10 unless `foe` says otherwise, and `others`: extra
    (name, col, row, faction, hp). Everyone is added before any stats are set (an add rebuilds the
    roster). The board leaves PB at 2: the warlock's DC is 10 + its CHA modifier."""
    b = Board()
    me = b.add("Lock", 5, 5, 1, hp=100)
    t = b.add("Ogre", 6, 5, 2, hp=foe_hp)
    extra = [b.add(n, c, r, f, hp=hp) for n, c, r, f, hp in others]
    s = b.stats(me)
    s.set_class_level(rpg.CharacterClass.Warlock, level)
    s.warlock_subclass = subclass
    s.cha = wl_cha
    s.str = 10
    s.speed_walk = 30
    s.eldritch_invocations = list(invocations)
    s.can_cast_spell = True
    s.spellcasting_ability = 5   # CHA
    s.initialize_class_resources(rpg.CharacterClass.Warlock, level)
    s.spell_slots_remaining = list(s.spell_slots_max)
    b.eng.set_agent_stats(b.bm, me, s)
    b.eng.set_agent_weapons(b.bm, me, [_pact_blade(), rpg.Weapon(), rpg.Weapon()])
    if spells:
        b.eng.set_agent_spells(b.bm, me, [_load_spell(n) for n in spells])
    fields = dict(str=10, dex=10, con=10, intel=10, wis=10, cha=10, base_ac=1)
    fields.update(foe)
    b.edit(t, **fields)
    b.automate(me)
    return b, me, t, extra


def _pact(b, idx):
    s = b.stats(idx)
    return s.spell_slots_remaining[s.pact_slot_level() - 1]


def _set_pact(b, idx, n):
    s = b.stats(idx)
    slots = list(s.spell_slots_remaining)
    slots[s.pact_slot_level() - 1] = n
    s.spell_slots_remaining = slots
    b.eng.set_agent_stats(b.bm, idx, s)


def _res(b, idx, name):
    r = b.stats(idx).get_resource(name)
    return r.current if r else 0


def _set_res(b, idx, name, n):
    s = b.stats(idx)
    r = s.get_resource(name)
    r.current = n
    s.resources[name] = r
    b.eng.set_agent_stats(b.bm, idx, s)


def _logged_turn(b, me):
    log = rpg.MessageLogger(); b.eng.set_logger(log)
    b.turn(me)
    return log.flush()


def _hit(b, t, hp0):
    assert b.stats(t).hp_cur < hp0, "the swing must land for the check to mean anything"


# ── P1: Eldritch Smite ───────────────────────────────────────────────────────

def test_smites_with_a_spare_pact_slot():
    b, me, t, _ = _blade(5, W.Fiend, invocations=(13, 15))
    assert _pact(b, me) == 2
    lines = _logged_turn(b, me)
    _hit(b, t, 500)
    assert any("Eldritch Smite" in ln for ln in lines), lines
    assert _pact(b, me) == 1, "two slots left: it smites"
    assert not b.eng.get_agent_conditions(b.bm, me).eldritch_smite_available, "the offer lapses"
    print("✅ test_smites_with_a_spare_pact_slot passed")


def test_keeps_its_last_pact_slot():
    b, me, t, _ = _blade(5, W.Fiend, invocations=(13, 15))
    _set_pact(b, me, 1)
    b.turn(me)
    _hit(b, t, 500)
    assert _pact(b, me) == 1, "one slot left, no crit, no kill: kept for the scripted spell"
    assert not b.eng.get_agent_conditions(b.bm, me).eldritch_smite_available, "the offer lapses"
    print("✅ test_keeps_its_last_pact_slot passed")


def test_spends_its_last_slot_to_drop_the_target():
    # The blade deals 1d8 + 5 (6-13): 20 → 7-14, and 4d8 averages 18.
    b, me, t, _ = _blade(5, W.Fiend, invocations=(13, 15), foe_hp=20)
    _set_pact(b, me, 1)
    b.turn(me)
    assert _pact(b, me) == 0, "the smite's average drops it"
    print("✅ test_spends_its_last_slot_to_drop_the_target passed")


def test_spends_its_last_slot_on_a_crit():
    b, me, t, _ = _blade(5, W.Fiend, invocations=(13, 15))
    c = b.eng.get_agent_conditions(b.bm, t); c.paralyzed = True   # a melee hit within 5 ft crits
    b.eng.set_agent_conditions(b.bm, t, c)
    _set_pact(b, me, 1)
    b.turn(me)
    _hit(b, t, 500)
    assert _pact(b, me) == 0, "a critical hit takes the last slot"
    print("✅ test_spends_its_last_slot_on_a_crit passed")


# ── P2: Clairvoyant Combatant ────────────────────────────────────────────────

def _bond(b, me, t):
    return any(c.condition_name == "ClairvoyantCombatant" and c.caster_idx == me and c.agent_idx == t
               for c in b.eng.active_agent_conditions)


def test_bonds_the_creature_it_attacked():
    # DC 20 (CHA 30) against WIS 1 (-5): it never passes.
    b, me, t, _ = _blade(6, W.GreatOldOne, wl_cha=30, wis=1)
    slots0 = _pact(b, me)
    b.turn(me)
    _hit(b, t, 500)
    assert _res(b, me, "Clairvoyant Combatant") == 0, "the free use is spent"
    assert _pact(b, me) == slots0
    assert _bond(b, me, t)
    assert not b.eng.has_bonus_action(b.bm, me)
    print("✅ test_bonds_the_creature_it_attacked passed")


def test_no_clairvoyance_against_a_strong_wis_save():
    # WIS 30 (+10) passes DC 15 on a 5+: 80%.
    b, me, t, _ = _blade(6, W.GreatOldOne, wis=30)
    b.turn(me)
    assert _res(b, me, "Clairvoyant Combatant") == 1
    print("✅ test_no_clairvoyance_against_a_strong_wis_save passed")


def test_no_second_bond_while_one_lives():
    b, me, t, _ = _blade(6, W.GreatOldOne, wl_cha=30, wis=1)
    b.turn(me)
    assert _bond(b, me, t)
    _set_res(b, me, "Clairvoyant Combatant", 1)
    b.turn(me)
    assert _res(b, me, "Clairvoyant Combatant") == 1, "the bond is still live"
    print("✅ test_no_second_bond_while_one_lives passed")


def test_no_pact_slot_for_clairvoyance():
    b, me, t, _ = _blade(6, W.GreatOldOne, wl_cha=30, wis=1)
    _set_res(b, me, "Clairvoyant Combatant", 0)
    slots0 = _pact(b, me)
    b.turn(me)
    assert _pact(b, me) == slots0 and not _bond(b, me, t)
    print("✅ test_no_pact_slot_for_clairvoyance passed")


# ── BT2: Lifedrinker (always Necrotic, heal when hurt) ──────────────────────

def test_lifedrinker_heals_when_hurt():
    b, me, t, _ = _blade(9, W.Fiend, invocations=(13, 16))
    s = b.stats(me)
    s.hp_cur = 60
    b.eng.set_agent_stats(b.bm, me, s)
    heal = max(1, 5 + (s.con - 10) // 2)
    lines = _logged_turn(b, me)
    _hit(b, t, 500)
    ld = [ln for ln in lines if "Lifedrinker" in ln]
    assert ld and "Necrotic" in ld[0] and f"regains {heal} HP" in ld[0], lines
    assert b.stats(me).hp_cur == 60 + heal, b.stats(me).hp_cur
    assert b.stats(me).temp_hp == 0
    c = b.eng.get_agent_conditions(b.bm, me)
    assert c.lifedrinker_used and not c.lifedrinker_available, "taken, and the offer lapses"
    print("✅ test_lifedrinker_heals_when_hurt passed")


def test_lifedrinker_no_heal_at_full_hp():
    b, me, t, _ = _blade(9, W.Fiend, invocations=(13, 16))
    lines = _logged_turn(b, me)
    _hit(b, t, 500)
    ld = [ln for ln in lines if "Lifedrinker" in ln]
    assert ld and "Necrotic" in ld[0] and "regains" not in ld[0], lines
    assert b.stats(me).hp_cur == b.stats(me).hp_max
    print("✅ test_lifedrinker_no_heal_at_full_hp passed")


# ── P3: Hurl Through Hell ────────────────────────────────────────────────────

def _hurled(b, t):
    return any(c.condition_name == "Banished" and c.agent_idx == t for c in b.eng.active_agent_conditions)


def test_hurls_the_biggest_enemy():
    # DC 20 (CHA 30) against CHA 1 (-5): it never passes.
    b, me, t, _ = _blade(14, W.Fiend, wl_cha=30, cha=1)
    slots0 = _pact(b, me)
    b.turn(me)
    assert _hurled(b, t)
    assert _res(b, me, "Hurl Through Hell") == 0
    assert _pact(b, me) == slots0
    assert not b.eng.get_agent_conditions(b.bm, me).hurl_through_hell_available, "the offer lapses"
    print("✅ test_hurls_the_biggest_enemy passed")


def test_no_hurl_while_a_bigger_enemy_stands():
    b, me, t, _ = _blade(14, W.Fiend, wl_cha=30, cha=1, others=(("Troll", 9, 9, 2, 600),))
    b.turn(me)
    _hit(b, t, 500)
    assert not _hurled(b, t) and _res(b, me, "Hurl Through Hell") == 1
    print("✅ test_no_hurl_while_a_bigger_enemy_stands passed")


def test_an_ally_with_more_hp_does_not_count():
    b, me, t, _ = _blade(14, W.Fiend, wl_cha=30, cha=1, others=(("Squire", 4, 5, 1, 900),))
    b.turn(me)
    assert _hurled(b, t)
    print("✅ test_an_ally_with_more_hp_does_not_count passed")


def test_no_hurl_below_25_hp():
    b, me, t, _ = _blade(14, W.Fiend, wl_cha=30, cha=1, foe_hp=28)   # 28 - (11..18) = 10-17 after the hit
    b.turn(me)
    _hit(b, t, 28)
    assert not _hurled(b, t) and _res(b, me, "Hurl Through Hell") == 1
    print("✅ test_no_hurl_below_25_hp passed")


def test_no_hurl_against_a_strong_cha_save():
    b, me, t, _ = _blade(14, W.Fiend, cha=30)   # +10 passes DC 15 on a 5+: 80%
    b.turn(me)
    _hit(b, t, 500)
    assert not _hurled(b, t) and _res(b, me, "Hurl Through Hell") == 1
    print("✅ test_no_hurl_against_a_strong_cha_save passed")


def test_no_pact_slot_to_restore_hurl():
    b, me, t, _ = _blade(14, W.Fiend, wl_cha=30, cha=1)
    _set_res(b, me, "Hurl Through Hell", 0)
    slots0 = _pact(b, me)
    b.turn(me)
    _hit(b, t, 500)
    assert not _hurled(b, t) and _pact(b, me) == slots0
    print("✅ test_no_pact_slot_to_restore_hurl passed")


# ── P5: Eldritch Hex ─────────────────────────────────────────────────────────

def test_automated_hex_takes_the_weakest_save():
    b, me, t, _ = _blade(10, W.GreatOldOne, spells=("Hex",), intel=6)
    d = b.turn(me)
    assert b.buffs(d) == [("Hex", t)], b.buffs(d)
    assert b.stats(me).hex_ability == int(SA.SaveInt)
    assert b.eng.curse_save_disadvantage(b.bm, t, SA.SaveInt)
    print("✅ test_automated_hex_takes_the_weakest_save passed")


if __name__ == "__main__":
    test_smites_with_a_spare_pact_slot()
    test_keeps_its_last_pact_slot()
    test_spends_its_last_slot_to_drop_the_target()
    test_spends_its_last_slot_on_a_crit()
    test_bonds_the_creature_it_attacked()
    test_no_clairvoyance_against_a_strong_wis_save()
    test_no_second_bond_while_one_lives()
    test_no_pact_slot_for_clairvoyance()
    test_lifedrinker_heals_when_hurt()
    test_lifedrinker_no_heal_at_full_hp()
    test_hurls_the_biggest_enemy()
    test_no_hurl_while_a_bigger_enemy_stands()
    test_an_ally_with_more_hp_does_not_count()
    test_no_hurl_below_25_hp()
    test_no_hurl_against_a_strong_cha_save()
    test_no_pact_slot_to_restore_hurl()
    test_automated_hex_takes_the_weakest_save()
    print("\nAll NPC Warlock Blade tests passed!")
