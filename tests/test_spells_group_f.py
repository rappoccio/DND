#!/usr/bin/env python3
"""
Spells Group F — ADDRESSING_OPEN_ITEMS.md SP2.

* Shillelagh (D4): Bonus Action; for 1 minute the held Club / Quarterstaff attacks and deals
  damage with the spellcasting ability, its die becomes d8 (d10 at 5, d12 at 11, 2d6 at 17),
  and its damage may be Force (the engine picks Force when the target takes more from it).
* Absorb Elements (D5): reaction to an attack hit that deals Acid/Cold/Fire/Lightning/Thunder:
  Resistance to that type, the triggering hit included, until the start of the caster's next
  turn; its first melee hit on that turn adds 1d6 of the type per slot level.
* Antipathy/Sympathy: WIS save; a failure is Frightened (Antipathy) or Charmed (Sympathy,
  SpellAction.curse_choice == 1).
* Light: the touched creature sheds Bright Light 20 ft and Dim Light 20 ft beyond, carried with
  it; a recast ends the caster's earlier Light.

Spells come straight from gui/spells.json via the real helpers._dict_to_spell.
"""

import sys
import os

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_cantrip_scaling import _spell_dicts, _load_spell, _place, _caster, _cast
from test_helpers import setup_battle_map, setup_combat_engine
from test_weapon_mastery import _mk_weapon, _three, _NO_MASTERY


def _blunt(name, die=6):
    w = _mk_weapon(name, _NO_MASTERY, die=die)
    w.physical_damage_types[0].type = rpg.PhysicalDamage.Bludgeoning
    w.physical_damage_types = list(w.physical_damage_types)
    return w


def _fire_touch(n=10):
    """A melee weapon dealing exactly n Fire (n d1) and nothing else."""
    w = rpg.Weapon()
    w.name = "Burning Touch"
    w.type = rpg.WeaponType.Melee
    w.reach_ft = 5
    w.proficient = True
    m = rpg.MagicDamageRoll()
    m.type = rpg.MagicDamage.Fire
    m.num_dice = n
    m.die_size = 1
    w.magic_damage_types = [m]
    return w


def _fresh_action(engine, bm, idx):
    c = engine.get_agent_conditions(bm, idx)
    c.action_used = False
    c.reaction_used = False
    engine.set_agent_conditions(bm, idx, c)


def _hit(engine, bm, a, t, tries=60):
    for _ in range(tries):
        _fresh_action(engine, bm, a)
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        if r.hit:
            return r
    raise AssertionError("never hit")


# ── Shillelagh ───────────────────────────────────────────────────────────────

def _druid(weapon_name="Quarterstaff", level=1):
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Druid", 5, 5, 1)
    foe = _place(engine, bm, "Orc", 6, 5, 2)
    _caster(engine, bm, me, {rpg.CharacterClass.Druid: level})   # INT 30 (+10), PB 30
    engine.set_agent_weapons(bm, me, _three([_blunt(weapon_name)]))
    return bm, engine, me, foe


def test_shillelagh_json():
    d = next(x for x in _spell_dicts() if x["name"] == "Shillelagh")
    assert d["casting_time"] == "BonusAction" and d["type"] == "Help"
    print("✅ test_shillelagh_json passed")


def test_shillelagh_uses_spell_ability_and_d8():
    bm, engine, me, foe = _druid()
    w = engine.get_agent_weapons(bm, me)[0]
    before = rpg.CombatEngine.attack_modifier(w, engine.get_agent_stats(bm, me))
    _cast(engine, bm, me, _load_spell("Shillelagh"), [me])
    s = engine.get_agent_stats(bm, me)
    assert s.shillelagh_turns == 10 and s.shillelagh_weapon == "Quarterstaff"
    after = rpg.CombatEngine.attack_modifier(w, s)
    assert after == before + 10, f"STR +0 -> INT +10 ({before} -> {after})"
    dice = []
    for _ in range(80):
        r = _hit(engine, bm, me, foe)
        dice.append(r.dice_results[0])
    assert max(dice) <= 8 and max(dice) > 6, f"the die is a d8 now (saw max {max(dice)})"
    assert engine.get_agent_weapons(bm, me)[0].physical_damage_types[0].die_size == 6, \
        "the stored weapon is not altered"
    print("✅ test_shillelagh_uses_spell_ability_and_d8 passed")


def test_shillelagh_die_scales():
    bm, engine, me, foe = _druid(level=11)
    _cast(engine, bm, me, _load_spell("Shillelagh"), [me])
    dice = [_hit(engine, bm, me, foe).dice_results[0] for _ in range(80)]
    assert max(dice) <= 12 and max(dice) > 10, f"level 11 → d12 (saw max {max(dice)})"
    print("✅ test_shillelagh_die_scales passed")


def test_shillelagh_force_vs_resistance():
    bm, engine, me, foe = _druid()
    s = engine.get_agent_stats(bm, foe)
    mults = list(s.physical_damage_multipliers)
    mults[int(rpg.PhysicalDamage.Bludgeoning)] = 0.5
    s.physical_damage_multipliers = mults
    engine.set_agent_stats(bm, foe, s)
    _cast(engine, bm, me, _load_spell("Shillelagh"), [me])
    r = _hit(engine, bm, me, foe)
    assert rpg.MagicDamage.Force in list(r.magic_damage_types), "Force beats a Bludgeoning resister"
    assert rpg.PhysicalDamage.Bludgeoning not in list(r.physical_damage_types)
    print("✅ test_shillelagh_force_vs_resistance passed")


def test_shillelagh_needs_club_or_staff_and_expires():
    bm, engine, me, _ = _druid(weapon_name="Greatclub")
    _cast(engine, bm, me, _load_spell("Shillelagh"), [me])
    assert engine.get_agent_stats(bm, me).shillelagh_turns == 0, "a Greatclub is not a Club"

    bm, engine, me, _ = _druid(weapon_name="Club")
    _cast(engine, bm, me, _load_spell("Shillelagh"), [me])
    assert engine.get_agent_stats(bm, me).shillelagh_weapon == "Club"
    for _ in range(10):
        engine.begin_turn(bm, me)
        engine.end_turn(bm, me)
    s = engine.get_agent_stats(bm, me)
    assert s.shillelagh_turns == 0 and s.shillelagh_weapon == "", "1 minute = 10 rounds"
    print("✅ test_shillelagh_needs_club_or_staff_and_expires passed")


# ── Absorb Elements ──────────────────────────────────────────────────────────

class _Take(rpg.CombatDecider):
    def __init__(self, want):
        super().__init__()
        self.want = want
        self.seen = []

    def choose_reaction(self, ctx):
        resp = rpg.ReactionResponse()
        resp.option = -1
        for i, o in enumerate(ctx.options):
            self.seen.append(o.feature)
            if o.kind == rpg.ReactionOptionKind.Feature and o.feature == self.want:
                resp.option = i
        return resp


def _absorber():
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Wizard", 5, 5, 1)
    foe = _place(engine, bm, "Imp", 6, 5, 2)
    _caster(engine, bm, me, {rpg.CharacterClass.Wizard: 3})
    s = engine.get_agent_stats(bm, me)
    s.spell_slots_remaining = [4, 2, 0, 0, 0, 0, 0, 0, 0]
    engine.set_agent_stats(bm, me, s)
    engine.set_agent_spells(bm, me, [_load_spell("Absorb Elements")])
    engine.set_agent_weapons(bm, foe, _three([_fire_touch(10)]))
    engine.set_agent_weapons(bm, me, _three([_blunt("Quarterstaff")]))
    return bm, engine, me, foe


def test_absorb_elements_json():
    d = next(x for x in _spell_dicts() if x["name"] == "Absorb Elements")
    assert d["casting_time"] == "Reaction" and d["level"] == 1
    print("✅ test_absorb_elements_json passed")


def test_absorb_elements_resists_trigger_and_later_hits():
    bm, engine, me, foe = _absorber()
    slots = list(engine.get_agent_stats(bm, me).spell_slots_remaining)
    dec = _Take("AbsorbElements")
    engine.set_decider(dec)
    try:
        r = _hit(engine, bm, foe, me)
    finally:
        engine.set_decider(None)
    assert "AbsorbElements" in dec.seen
    assert r.total_damage == 5, f"10 Fire halved on the triggering hit (got {r.total_damage})"
    c = engine.get_agent_conditions(bm, me)
    assert c.absorb_resist_type == int(rpg.MagicDamage.Fire) and c.reaction_used
    assert c.absorb_rider_dice == 1 and not c.absorb_rider_armed
    after = list(engine.get_agent_stats(bm, me).spell_slots_remaining)
    assert after[0] == slots[0] - 1, "a 1st-level slot is spent"

    r2 = _hit(engine, bm, foe, me)                 # no reaction left; Resistance still holds
    assert r2.total_damage == 5, f"later Fire is resisted too (got {r2.total_damage})"
    print("✅ test_absorb_elements_resists_trigger_and_later_hits passed")


def test_absorb_elements_rider_on_next_turn_melee():
    bm, engine, me, foe = _absorber()
    dec = _Take("AbsorbElements")
    engine.set_decider(dec)
    try:
        _hit(engine, bm, foe, me)
    finally:
        engine.set_decider(None)
    engine.begin_turn(bm, me)
    c = engine.get_agent_conditions(bm, me)
    assert c.absorb_resist_type == -1, "Resistance ends as the caster's turn starts"
    assert c.absorb_rider_armed
    r = _hit(engine, bm, me, foe)
    assert any(lbl == "absorb elements" for lbl, _ in r.damage_breakdown), "first melee hit gets the rider"
    assert rpg.MagicDamage.Fire in list(r.magic_damage_types)
    r2 = _hit(engine, bm, me, foe)
    assert not any(lbl == "absorb elements" for lbl, _ in r2.damage_breakdown), "only the first hit"
    print("✅ test_absorb_elements_rider_on_next_turn_melee passed")


def test_absorb_elements_rider_lapses_and_not_for_physical():
    bm, engine, me, foe = _absorber()
    dec = _Take("AbsorbElements")
    engine.set_decider(dec)
    try:
        _hit(engine, bm, foe, me)
    finally:
        engine.set_decider(None)
    engine.begin_turn(bm, me)
    engine.end_turn(bm, me)
    c = engine.get_agent_conditions(bm, me)
    assert not c.absorb_rider_armed and c.absorb_rider_dice == 0, "unused rider lapses with the turn"

    bm, engine, me, foe = _absorber()
    engine.set_agent_weapons(bm, foe, _three([_blunt("Club")]))
    dec = _Take("AbsorbElements")
    engine.set_decider(dec)
    try:
        _hit(engine, bm, foe, me)
    finally:
        engine.set_decider(None)
    assert "AbsorbElements" not in dec.seen, "not offered against Bludgeoning"
    print("✅ test_absorb_elements_rider_lapses_and_not_for_physical passed")


# ── Antipathy/Sympathy ───────────────────────────────────────────────────────

def _as_cast(choice, foe_wis=1):
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Wizard", 5, 5, 1)
    foe = _place(engine, bm, "Orc", 8, 5, 2)
    _caster(engine, bm, me, {rpg.CharacterClass.Wizard: 15})
    s = engine.get_agent_stats(bm, foe)
    s.wis = foe_wis
    engine.set_agent_stats(bm, foe, s)
    engine.set_agent_spells(bm, me, [_load_spell("Antipathy/Sympathy")])
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level = me, 0, 0
    a.target_indices = [foe]
    a.curse_choice = choice
    engine.execute_spell(bm, a)
    return engine.get_agent_conditions(bm, foe)


def test_antipathy_frightens_sympathy_charms():
    c = _as_cast(-1)
    assert c.frightened and not c.charmed, "Antipathy (default): Frightened on a failed WIS save"
    c = _as_cast(1)
    assert c.charmed and not c.frightened, "Sympathy: Charmed"
    print("✅ test_antipathy_frightens_sympathy_charms passed")


# ── Light ────────────────────────────────────────────────────────────────────

def test_light_follows_the_target():
    """The test map is 11x11; distances are measured along row 5."""
    bm, engine = setup_battle_map(), setup_combat_engine()
    me = _place(engine, bm, "Cleric", 5, 5, 1)
    ally = _place(engine, bm, "Fighter", 1, 5, 1)
    _caster(engine, bm, me, {rpg.CharacterClass.Cleric: 1})
    bm.apply_base_lighting(rpg.VisibilityLevel.Dark, [])
    lvl = lambda c, r: bm.get_light_level(rpg.Cell(c, r))
    assert lvl(1, 5) == rpg.VisibilityLevel.Dark

    _cast(engine, bm, me, _load_spell("Light"), [ally])
    assert lvl(1, 5) == rpg.VisibilityLevel.Clear
    assert lvl(5, 5) == rpg.VisibilityLevel.Clear, "20 ft bright"
    assert lvl(7, 5) == rpg.VisibilityLevel.Dim, "30 ft dim"
    assert lvl(10, 5) == rpg.VisibilityLevel.Dark, "45 ft dark"

    assert engine.teleport_agent(bm, ally, 9, 5)
    assert lvl(9, 5) == rpg.VisibilityLevel.Clear, "the light travels with its creature"
    assert lvl(0, 5) == rpg.VisibilityLevel.Dark

    _cast(engine, bm, me, _load_spell("Light"), [me])
    names = [e.name for e in bm.active_light_effects if e.name.startswith("Light")]
    assert sorted(names) == ["Light", "Light (dim)"], f"a recast ends the old Light ({names})"
    assert lvl(5, 5) == rpg.VisibilityLevel.Clear
    print("✅ test_light_follows_the_target passed")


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
