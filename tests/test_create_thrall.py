#!/usr/bin/env python3
"""Create Thrall (Great Old One Warlock L14), plans/WARLOCK_BLADE_FEATURES_HANDOFF.md B3.

"When you cast Summon Aberration, you can modify it so that it doesn't require Concentration. If
you do so, the spell's duration becomes 1 minute for that casting, and when summoned, the
Aberration has a number of Temporary Hit Points equal to your Warlock level plus your Charisma
modifier. In addition, the first time each turn the Aberration hits a creature under the effect of
your Hex, the Aberration deals extra Psychic damage to the target equal to the bonus damage of
that spell."

Engine (the Psychic rider):
  - fires on a hit on the summoner's Hexed creature, once per turn (any turn);
  - not on another creature, not once Hex is down, not for a GOO 13.
GUI (the cast):
  - a GOO 14 is asked about Concentration; without it the Aberration lasts 10 rounds, takes no
    Concentration, and arrives with Warlock level + CHA mod Temporary HP;
  - a GOO 13 is not asked.
"""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle


# ── Engine: the Psychic rider ────────────────────────────────────────────────

def _weapon():
    w = rpg.Weapon()
    w.name = "Claw"
    w.type = rpg.WeaponType.Melee
    w.reach_ft = w.range_short_feet = w.range_long_feet = 5
    w.proficient = True
    w.bonus_hit = 50
    pr = rpg.PhysicalDamageRoll()
    pr.type = rpg.PhysicalDamage.Slashing
    pr.num_dice, pr.die_size = 1, 6
    w.physical_damage_types = [pr]
    return w


def _scene(level=14, hex_up=True):
    """Warlock (5,5), its Aberration (6,5), the Hexed foe (7,5), another foe (6,6)."""
    bm = setup_battle_map()
    engine = setup_combat_engine()
    wl = add_agent_to_battle(engine, bm, create_test_agent("Warlock", 5, 5))
    foe = add_agent_to_battle(engine, bm, create_test_agent("Foe", 7, 5))
    other = add_agent_to_battle(engine, bm, create_test_agent("Other", 6, 6))
    cfg = rpg.AgentConfig()
    cfg.name, cfg.size = "Aberrant Spirit", 1
    cfg.start_col, cfg.start_row = 6, 5
    ab = bm.spawn_agent(cfg)
    assert ab >= 0
    bm.set_agent_summoner_idx(ab, wl)
    bm.set_agent_summon_spell(ab, "Summon Aberration")
    bm.set_agent_summon_rounds_left(ab, 10)
    for i, f in ((wl, 1), (ab, 1), (foe, 2), (other, 2)):
        bm.set_agent_faction(i, f)
    for i in (foe, other):
        s = engine.get_agent_stats(bm, i)
        s.hp_max = s.hp_cur = 500
        s.base_ac = 10
        engine.set_agent_stats(bm, i, s)
    s = engine.get_agent_stats(bm, ab)
    s.hp_max = s.hp_cur = 40
    s.str = 16
    engine.set_agent_stats(bm, ab, s)
    engine.set_agent_weapons(bm, ab, [_weapon(), rpg.Weapon(), rpg.Weapon()])

    s = rpg.Stats()
    s.set_class_level(rpg.CharacterClass.Warlock, level)
    s.warlock_subclass = rpg.WarlockSubclass.GreatOldOne
    s.cha = 18
    s.hp_max = s.hp_cur = 80
    s.initialize_class_resources(rpg.CharacterClass.Warlock, level)
    s.hunters_mark_target = foe if hex_up else -1
    s.hunters_mark_dice, s.hunters_mark_die_size = 1, 6
    s.hunters_mark_damage_type = int(rpg.MagicDamage.Necrotic)
    engine.set_agent_stats(bm, wl, s)
    if hex_up:
        c = engine.get_agent_conditions(bm, wl)
        c.concentrating, c.concentrating_on = True, "Hex"
        engine.set_agent_conditions(bm, wl, c)
    return bm, engine, wl, ab, foe, other


def _land(engine, bm, a, t, tries=40):
    for _ in range(tries):
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        if r.hit:
            return r
    raise AssertionError("attack never landed")


def _thrall(r):
    return [amt for name, amt in r.damage_breakdown if name == "create thrall"]


def test_rider_once_per_turn_on_the_hexed_target():
    bm, engine, wl, ab, foe, _ = _scene()
    engine.begin_turn(bm, ab)
    first = _thrall(_land(engine, bm, ab, foe))
    assert len(first) == 1 and 1 <= first[0] <= 6, first
    assert _thrall(_land(engine, bm, ab, foe)) == [], "only the first hit each turn"
    engine.begin_turn(bm, foe)                       # a new turn (anyone's): the rider is back
    assert len(_thrall(_land(engine, bm, ab, foe))) == 1, "first hit of the next turn"
    print("✅ test_rider_once_per_turn_on_the_hexed_target passed")


def test_rider_only_on_the_hexed_target():
    bm, engine, wl, ab, foe, other = _scene()
    engine.begin_turn(bm, ab)
    assert _thrall(_land(engine, bm, ab, other)) == [], "not on a creature Hex isn't on"
    assert len(_thrall(_land(engine, bm, ab, foe))) == 1, "a miss on another doesn't use it up"
    print("✅ test_rider_only_on_the_hexed_target passed")


def test_rider_needs_hex_up_and_goo_14():
    bm, engine, wl, ab, foe, _ = _scene(hex_up=False)
    engine.begin_turn(bm, ab)
    assert _thrall(_land(engine, bm, ab, foe)) == [], "no Hex, no rider"

    bm, engine, wl, ab, foe, _ = _scene()
    engine.drop_concentration(bm, wl)                # Hex ends
    engine.begin_turn(bm, ab)
    assert not bm.is_agent_removed_from_play(ab), "a 1-minute Aberration outlives Concentration"
    assert _thrall(_land(engine, bm, ab, foe)) == [], "Hex is down"

    bm, engine, wl, ab, foe, _ = _scene(level=13)
    engine.begin_turn(bm, ab)
    assert _thrall(_land(engine, bm, ab, foe)) == [], "Create Thrall is GOO 14"
    print("✅ test_rider_needs_hex_up_and_goo_14 passed")


def test_rider_takes_psychic_resistance():
    bm, engine, wl, ab, foe, _ = _scene()
    s = engine.get_agent_stats(bm, foe)
    m = list(s.magic_damage_multipliers)
    m[int(rpg.MagicDamage.Psychic)] = 0.0
    s.magic_damage_multipliers = m
    engine.set_agent_stats(bm, foe, s)
    engine.begin_turn(bm, ab)
    assert _thrall(_land(engine, bm, ab, foe)) == [0], "Psychic immunity zeroes it"
    print("✅ test_rider_takes_psychic_resistance passed")


# ── GUI: the cast ────────────────────────────────────────────────────────────

def _app():
    from test_combat_panel import App, MAP_PATH, SEED, _build_scene, _snapshot_baseline
    app = App(MAP_PATH, seed=SEED)
    _build_scene(app)
    app._start_combat()
    app.combat.stop_recording()
    _snapshot_baseline(app)
    return app


def _goo(app, name, level):
    from test_combat_panel import _reclass, _spell
    idx = _reclass(app, name, rpg.CharacterClass.Warlock, level,
                   warlock_subclass=rpg.WarlockSubclass.GreatOldOne, cha=18,
                   can_cast_spell=True, spellcasting_ability=5)
    s = app.combat.get_agent_stats(app.bm, idx)
    s.spell_slots_remaining = list(s.spell_slots_max)
    app.combat.set_agent_stats(app.bm, idx, s)
    app.combat.set_agent_spells(app.bm, idx, [_spell(app, "Summon Aberration")])
    return idx


def _cast(app, idx):
    s = app.combat.get_agent_stats(app.bm, idx)
    spells = app.combat.get_agent_spells(app.bm, idx)
    app._activate_spell("action", 0, s.pact_slot_level(), idx, spells, s)


def test_goo14_casts_without_concentration():
    import pending
    app = _app()
    wl = _goo(app, "Aria", 14)
    n = len(app.bm.placed_agents)
    _cast(app, wl)
    assert app.prompts.live is not None and "Concentration" in app.prompts.live.title
    app.prompts.choose_label("No Concentration (1 minute)")
    form = next(o.label for o in app.prompts.live.options if "Slaad" in o.label)
    app.prompts.choose_label(form)
    assert app._armed_slot(pending.Summon) and app.pending.no_conc
    app._resolve_summon(rpg.Cell(3, 4))
    assert len(app.bm.placed_agents) == n + 1, "the Aberration is on the map"
    ab = app.bm.placed_agents[n]
    assert ab.summon_spell == "Summon Aberration" and ab.summoner_idx == wl
    assert ab.summon_rounds_left == 10, "1 minute"
    assert not app.combat.get_agent_conditions(app.bm, wl).concentrating, "no Concentration"
    assert app.combat.get_agent_stats(app.bm, n).temp_hp == 14 + 4, "Warlock level + CHA mod"
    print("✅ test_goo14_casts_without_concentration passed")


def test_goo14_may_keep_concentration():
    app = _app()
    wl = _goo(app, "Aria", 14)
    n = len(app.bm.placed_agents)
    _cast(app, wl)
    app.prompts.choose_label("Concentration (1 hour)")
    form = next(o.label for o in app.prompts.live.options if "Slaad" in o.label)
    app.prompts.choose_label(form)
    app._resolve_summon(rpg.Cell(3, 4))
    assert app.bm.placed_agents[n].summon_rounds_left == 0
    c = app.combat.get_agent_conditions(app.bm, wl)
    assert c.concentrating and c.concentrating_on == "Summon Aberration"
    assert app.combat.get_agent_stats(app.bm, n).temp_hp == 0, "no Temporary HP"
    print("✅ test_goo14_may_keep_concentration passed")


def test_goo13_is_not_asked():
    app = _app()
    wl = _goo(app, "Aria", 13)
    _cast(app, wl)
    assert app.prompts.live is None or "Concentration" not in app.prompts.live.title
    print("✅ test_goo13_is_not_asked passed")


def test_automated_create_thrall():
    """B5 P4: the automated GOO 14 casts Summon Aberration as Create Thrall: a pact slot, no
    Concentration (Hex keeps it), the Slaad beside the Hexed creature, automated, next in order."""
    from test_combat_panel import _idx
    app = _app()
    wl = _goo(app, "Aria", 14)
    skarn = _idx(app, "Skarn")
    s = app.combat.get_agent_stats(app.bm, wl)
    s.hunters_mark_target = skarn
    app.combat.set_agent_stats(app.bm, wl, s)
    c = app.combat.get_agent_conditions(app.bm, wl)
    c.concentrating, c.concentrating_on = True, "Hex"
    app.combat.set_agent_conditions(app.bm, wl, c)
    psl = s.pact_slot_level()
    slots0 = s.spell_slots_remaining[psl - 1]
    n = len(app.bm.placed_agents)
    new = app._auto_summon_aberration(wl)
    assert new == n
    pt = app.bm.placed_agents[new]
    assert pt.name == "Aberrant Spirit (Slaad)" and pt.summon_spell == "Summon Aberration"
    assert pt.summon_rounds_left == 10, "1 minute"
    assert app.combat.get_agent_stats(app.bm, new).temp_hp == 14 + 4, "Warlock level + CHA mod"
    assert app.combat.get_agent_conditions(app.bm, wl).concentrating_on == "Hex", "Hex keeps it"
    assert app.combat.get_agent_stats(app.bm, wl).spell_slots_remaining[psl - 1] == slots0 - 1
    assert app.bm.is_agent_npc_automated(new)
    so, ao = app.bm.placed_agents[skarn].origin, pt.origin
    assert max(abs(so.col - ao.col), abs(so.row - ao.row)) == 1, "beside the Hexed creature"
    order = [e.agent_idx for e in app.initiative_order]
    assert order.index(new) == order.index(wl) + 1
    assert app._auto_summon_aberration(wl) == -1, "one Aberration at a time"
    app.bm.set_agent_removed_from_play(new, True)
    s = app.combat.get_agent_stats(app.bm, wl)
    slots = list(s.spell_slots_remaining); slots[psl - 1] = 0
    s.spell_slots_remaining = slots
    app.combat.set_agent_stats(app.bm, wl, s)
    assert app._auto_summon_aberration(wl) == -1, "no pact slot left"
    lvl13 = _goo(app, "Brannor", 13)
    assert app._auto_summon_aberration(lvl13) == -1, "Create Thrall is GOO 14"
    print("✅ test_automated_create_thrall passed")


if __name__ == "__main__":
    test_rider_once_per_turn_on_the_hexed_target()
    test_rider_only_on_the_hexed_target()
    test_rider_needs_hex_up_and_goo_14()
    test_rider_takes_psychic_resistance()
    test_goo14_casts_without_concentration()
    test_goo14_may_keep_concentration()
    test_goo13_is_not_asked()
    test_automated_create_thrall()
    print("\n✅ All Create Thrall tests passed!")
