"""W3b3a (WIN_PROB_PLAN U1, U2): the fixed-DC save spec against the rider rollers that read it.

Each roller keeps the way it rolls today (FixedSaveRoller):
  plain     — roll(20, saveModFor) + Indomitable Might: Trip, Disarming, Goading, Stunning Strike
  menacing  — plain, with Advantage vs Frightened
  fixed     — rollFixedDcSave: auto-fail, save Advantage, Luck, Legendary Resistance
forecast_fixed_save(bm, saver, ability, dc, roller, condition) gives P(fail) before any Legendary
Resistance, and whether a failure would spend one. A drift guard per roller: the real roller,
20k times, within 0.015 of the spec.
"""

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
from test_npc_buffs import Board

C = rpg.CharacterClass
SA = rpg.SaveAbility
N = 20000
TOL = 0.015


def _pair(target_hp=100000, **foe):
    b = Board()
    me = b.add("Hero", 5, 5, faction=1, hp=80)
    t = b.add("Foe", 6, 5, faction=2, hp=target_hp)
    fields = dict(str=10, dex=10, con=10, intel=10, wis=10, cha=10)
    fields.update(foe)
    b.edit(t, **fields)
    return b, me, t


def _battle_master(b, me):
    s = b.stats(me)
    s.character_class = C.Fighter
    s.char_level = 5
    s.fighter_subclass = rpg.FighterSubclass.BattleMaster
    s.initialize_class_resources(C.Fighter, 5)
    s.str = 18
    b.eng.set_agent_stats(b.bm, me, s)
    b.arm_melee(me)


def _refill(b, me, flag, resource, n=4):
    s = b.stats(me)
    s.get_resource(resource).current = n   # a reference into this copy of the stats
    b.eng.set_agent_stats(b.bm, me, s)
    c = b.eng.get_agent_conditions(b.bm, me)
    setattr(c, flag, True)
    b.eng.set_agent_conditions(b.bm, me, c)


def _maneuver_rate(b, me, t, kind, landed):
    hits = 0
    hp = b.stats(t).hp_max
    for _ in range(N):
        _refill(b, me, "maneuver_available", "Superiority Dice")
        b.edit(t, hp_cur=hp)   # the die must never drop it (a downed target takes no effect)
        r = rpg.AttackResult()
        b.eng.apply_maneuver_effect(b.bm, me, t, kind, r)
        c = b.eng.get_agent_conditions(b.bm, t)
        if landed(c):
            hits += 1
        c.prone = False; c.frightened = False; c.goaded_by = -1; c.disarmed = False; c.disarmed_by = -1
        b.eng.set_agent_conditions(b.bm, t, c)
    return hits / N


def _check(name, observed, expected):
    assert abs(observed - expected) <= TOL, f"{name}: roller {observed:.4f} vs spec {expected:.4f}"
    print(f"   {name}: roller {observed:.4f} spec {expected:.4f}")


def test_trip_and_disarming_plain_with_indomitable_might():
    b, me, t = _pair(str=14)
    _battle_master(b, me)
    dc = b.eng.maneuver_save_dc(b.stats(me))
    f = b.eng.forecast_fixed_save(b.bm, t, SA.Strength, dc, "plain")
    assert not f["legendary"]
    _check("Trip", _maneuver_rate(b, me, t, 0, lambda c: c.prone), f["p_fail"])
    _check("Disarming", _maneuver_rate(b, me, t, 5, lambda c: c.disarmed), f["p_fail"])
    # Indomitable Might: a Barbarian 18 with STR 20 never totals below 20 on a STR save.
    s = b.stats(t)
    s.set_class_level(C.Barbarian, 18)
    s.str = 20
    b.eng.set_agent_stats(b.bm, t, s)
    assert dc <= 20
    assert b.eng.forecast_fixed_save(b.bm, t, SA.Strength, dc, "plain")["p_fail"] == 0.0, \
        "the floor of 20 meets the DC"
    print("✅ test_trip_and_disarming_plain_with_indomitable_might passed")


def test_menacing_advantage_vs_frightened():
    b, me, t = _pair(wis=12)
    _battle_master(b, me)
    dc = b.eng.maneuver_save_dc(b.stats(me))
    plain = b.eng.forecast_fixed_save(b.bm, t, SA.Wisdom, dc, "menacing")["p_fail"]
    _check("Menacing", _maneuver_rate(b, me, t, 1, lambda c: c.frightened), plain)
    s = b.stats(t)
    s.condition_save_adv = ["Frightened"]
    b.eng.set_agent_stats(b.bm, t, s)
    adv = b.eng.forecast_fixed_save(b.bm, t, SA.Wisdom, dc, "menacing")["p_fail"]
    assert abs(adv - plain * plain) < 1e-9, "Advantage: both d20s must fail"
    _check("Menacing (Advantage vs Frightened)", _maneuver_rate(b, me, t, 1, lambda c: c.frightened), adv)
    # Goading is the plain roller: no Advantage from the Frightened entry.
    goad = b.eng.forecast_fixed_save(b.bm, t, SA.Wisdom, dc, "plain")["p_fail"]
    assert abs(goad - plain) < 1e-9
    _check("Goading", _maneuver_rate(b, me, t, 3, lambda c: c.goaded_by == me), goad)
    print("✅ test_menacing_advantage_vs_frightened passed")


def test_stunning_strike_plain_con():
    b, me, t = _pair(con=14)
    s = b.stats(me)
    s.character_class = C.Monk
    s.char_level = 5
    s.wis = 16
    s.initialize_class_resources(C.Monk, 5)
    b.eng.set_agent_stats(b.bm, me, s)
    _refill(b, me, "stunning_strike_available", "Focus Points")
    dc = b.eng.apply_stunning_strike(b.bm, me, t).save_dc   # the Focus DC, 8 + WIS + PB
    f = b.eng.forecast_fixed_save(b.bm, t, SA.Constitution, dc, "plain")
    stunned = 0
    for _ in range(N):
        _refill(b, me, "stunning_strike_available", "Focus Points")
        res = b.eng.apply_stunning_strike(b.bm, me, t)
        if res.stunned:
            stunned += 1
    _check("Stunning Strike", stunned / N, f["p_fail"])
    print("✅ test_stunning_strike_plain_con passed")


def test_fixed_roller_luck_bless_autofail_legendary():
    b, me, t = _pair(str=12)
    s = b.stats(t)
    s.set_species("Halfling")
    s.blessed = True
    b.eng.set_agent_stats(b.bm, t, s)
    assert b.stats(t).has_luck()
    f = b.eng.forecast_fixed_save(b.bm, t, SA.Strength, 15, "fixed")
    fails = sum(0 if b.eng.roll_fixed_dc_save(b.bm, t, SA.Strength, 15, "probe") else 1 for _ in range(N))
    _check("rollFixedDcSave (Luck, Bless)", fails / N, f["p_fail"])
    # The plain roller has no Luck: it fails more.
    assert b.eng.forecast_fixed_save(b.bm, t, SA.Strength, 15, "plain")["p_fail"] > f["p_fail"]

    # Legendary Resistance turns a rolled failure, once.
    b.edit(t, legendary_resistance_current=1, legendary_resistance_max=1)
    f = b.eng.forecast_fixed_save(b.bm, t, SA.Strength, 30, "fixed")
    assert f["legendary"] and f["p_fail"] > 1.0 - 1e-9
    assert b.eng.roll_fixed_dc_save(b.bm, t, SA.Strength, 30, "probe"), "Legendary Resistance turns it"
    assert b.stats(t).legendary_resistance_current == 0
    assert not b.eng.forecast_fixed_save(b.bm, t, SA.Strength, 30, "fixed")["legendary"]

    # Stunned: an automatic failure on STR / DEX (fixed only). The roller returns before its
    # Legendary Resistance check, so none is spent (today's rule), and the spec says so.
    b.edit(t, legendary_resistance_current=1)
    c = b.eng.get_agent_conditions(b.bm, t); c.stunned = True; b.eng.set_agent_conditions(b.bm, t, c)
    f = b.eng.forecast_fixed_save(b.bm, t, SA.Strength, 15, "fixed")
    assert f["auto_fail"] and f["p_fail"] > 1.0 - 1e-9 and not f["legendary"]
    assert b.eng.forecast_fixed_save(b.bm, t, SA.Strength, 15, "plain")["p_fail"] < 1.0
    assert not b.eng.roll_fixed_dc_save(b.bm, t, SA.Strength, 15, "probe")
    assert b.stats(t).legendary_resistance_current == 1
    print("✅ test_fixed_roller_luck_bless_autofail_legendary passed")


if __name__ == "__main__":
    test_trip_and_disarming_plain_with_indomitable_might()
    test_menacing_advantage_vs_frightened()
    test_stunning_strike_plain_con()
    test_fixed_roller_luck_bless_autofail_legendary()
    print("All fixed-save tests passed.")
