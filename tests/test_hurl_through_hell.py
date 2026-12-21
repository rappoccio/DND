#!/usr/bin/env python3
"""Hurl Through Hell (Fiend Warlock L14), plans/WARLOCK_BLADE_FEATURES_HANDOFF.md B4.

"Once per turn when you hit a creature with an attack roll, you can try to instantly transport the
target through the Lower Planes. The target must succeed on a Charisma saving throw against your
spell save DC, or the target disappears and hurtles through a nightmare landscape. The target takes
8d10 Psychic damage if it isn't a Fiend, and it has the Incapacitated condition until the end of
your next turn, when it returns to the space it previously occupied or the nearest unoccupied
space. Once you use this feature, you can't use it again until you finish a Long Rest unless you
expend a Pact Magic spell slot (no action required) to restore your use of it."

  - the use is granted at Fiend 14 only;
  - a failed save: 8d10 Psychic, Banished, the use spent; back after the warlock's next turn ends;
  - a Fiend target takes no damage but is still hurled;
  - a passed save does nothing and spends nothing (user, 2026-12-18);
  - with the use gone a Pact slot pays; with neither it isn't offered;
  - once per turn.
"""

import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg
from test_helpers import setup_battle_map, setup_combat_engine, create_test_agent, add_agent_to_battle

USE = "Hurl Through Hell"


def _weapon():
    w = rpg.Weapon()
    w.name = "Pact Blade"
    w.type = rpg.WeaponType.Melee
    w.reach_ft = w.range_short_feet = w.range_long_feet = 5
    w.proficient = True
    w.bonus_hit = 50
    pr = rpg.PhysicalDamageRoll()
    pr.type = rpg.PhysicalDamage.Slashing
    pr.num_dice, pr.die_size = 1, 4
    w.physical_damage_types = [pr]
    return w


def _warlock_stats(level, subclass=rpg.WarlockSubclass.Fiend):
    s = rpg.Stats()
    s.set_class_level(rpg.CharacterClass.Warlock, level)
    s.warlock_subclass = subclass
    s.cha = 30          # +10: DC 20 on a bare Stats (PB 2)
    s.hp_max = s.hp_cur = 100
    s.initialize_class_resources(rpg.CharacterClass.Warlock, level)
    s.spell_slots_remaining = list(s.spell_slots_max)
    return s


def _scene(level=14, foe_cha=1, fiend=False):
    """Warlock (5,5) and a foe (6,5) with 500 HP. A CHA 1 foe (-5) always fails vs DC 20."""
    bm = setup_battle_map()
    engine = setup_combat_engine()
    wl = add_agent_to_battle(engine, bm, create_test_agent("Warlock", 5, 5))
    foe = add_agent_to_battle(engine, bm, create_test_agent("Foe", 6, 5))
    bm.set_agent_faction(wl, 1)
    bm.set_agent_faction(foe, 2)
    engine.set_agent_stats(bm, wl, _warlock_stats(level))
    engine.set_agent_weapons(bm, wl, [_weapon(), rpg.Weapon(), rpg.Weapon()])
    fs = engine.get_agent_stats(bm, foe)
    fs.hp_max = fs.hp_cur = 500
    fs.base_ac = 10
    fs.cha = foe_cha
    fs.is_fiend = fiend
    engine.set_agent_stats(bm, foe, fs)
    engine.begin_turn(bm, wl)
    return bm, engine, wl, foe


def _hit(engine, bm, a, t, tries=40):
    for _ in range(tries):
        r = engine.execute_action(bm, rpg.Attack(a, t, 0))
        if r.hit:
            return r
    raise AssertionError("attack never landed")


def _banished(engine, foe):
    return any(c.condition_name == "Banished" and c.agent_idx == foe for c in engine.active_agent_conditions)


def _uses(engine, bm, wl):
    r = engine.get_agent_stats(bm, wl).get_resource(USE)
    return None if r is None else r.current


def test_resource_grant():
    assert _warlock_stats(14).get_resource(USE) is not None, "Fiend 14 has the use"
    assert _warlock_stats(13).get_resource(USE) is None, "it is a level-14 feature"
    assert _warlock_stats(14, rpg.WarlockSubclass.GreatOldOne).get_resource(USE) is None, "Fiend only"
    print("✅ test_resource_grant passed")


def test_failed_save_hurls_and_returns_after_the_warlocks_next_turn():
    bm, engine, wl, foe = _scene()
    r = _hit(engine, bm, wl, foe)
    assert engine.get_agent_conditions(bm, wl).hurl_through_hell_available, "a hit offers it"
    hp_before = engine.get_agent_stats(bm, foe).hp_cur
    dmg = engine.apply_hurl_through_hell(bm, wl, foe, r)
    assert 8 <= dmg <= 80, dmg
    assert engine.get_agent_stats(bm, foe).hp_cur == hp_before - dmg
    assert ("hurl through hell", dmg) in list(r.damage_breakdown)
    assert _uses(engine, bm, wl) == 0, "the failed save spends the use"
    assert _banished(engine, foe)
    assert engine.get_agent_conditions(bm, foe).incapacitated

    engine.end_turn(bm, wl)
    assert _banished(engine, foe), "still gone after the turn it was hurled"
    engine.begin_turn(bm, foe)
    engine.end_turn(bm, foe)
    assert _banished(engine, foe), "still gone through its own turn"
    engine.tick_agent_conditions_for_caster(bm, wl)
    engine.begin_turn(bm, wl)
    assert _banished(engine, foe), "still gone during the warlock's next turn"
    engine.end_turn(bm, wl)
    assert not _banished(engine, foe), "back as the warlock's next turn ends"
    assert not engine.get_agent_conditions(bm, foe).incapacitated
    o = bm.placed_agents[foe].origin
    assert (o.col, o.row) == (6, 5), "returns to the space it left"
    print("✅ test_failed_save_hurls_and_returns_after_the_warlocks_next_turn passed")


def test_fiend_takes_no_damage():
    bm, engine, wl, foe = _scene(fiend=True)
    r = _hit(engine, bm, wl, foe)
    hp_before = engine.get_agent_stats(bm, foe).hp_cur
    assert engine.apply_hurl_through_hell(bm, wl, foe, r) == 0
    assert engine.get_agent_stats(bm, foe).hp_cur == hp_before
    assert _banished(engine, foe), "a Fiend is still hurled"
    print("✅ test_fiend_takes_no_damage passed")


def test_passed_save_spends_nothing():
    bm, engine, wl, foe = _scene(foe_cha=60)        # +25: passes even on a 1
    r = _hit(engine, bm, wl, foe)
    slots = list(engine.get_agent_stats(bm, wl).spell_slots_remaining)
    hp_before = engine.get_agent_stats(bm, foe).hp_cur
    assert engine.apply_hurl_through_hell(bm, wl, foe, r) == -2
    assert _uses(engine, bm, wl) == 1, "the use is not spent"
    assert list(engine.get_agent_stats(bm, wl).spell_slots_remaining) == slots, "nor a slot"
    assert engine.get_agent_stats(bm, foe).hp_cur == hp_before and not _banished(engine, foe)
    print("✅ test_passed_save_spends_nothing passed")


def test_once_per_turn():
    bm, engine, wl, foe = _scene(foe_cha=60)
    r = _hit(engine, bm, wl, foe)
    assert engine.apply_hurl_through_hell(bm, wl, foe, r) == -2
    r = _hit(engine, bm, wl, foe)
    assert not engine.get_agent_conditions(bm, wl).hurl_through_hell_available, "tried this turn"
    assert engine.apply_hurl_through_hell(bm, wl, foe, r) == -1
    engine.begin_turn(bm, foe)                       # a new turn
    r = _hit(engine, bm, wl, foe)
    assert engine.get_agent_conditions(bm, wl).hurl_through_hell_available, "a new turn, a new try"
    print("✅ test_once_per_turn passed")


def test_pact_slot_restores_the_use():
    bm, engine, wl, foe = _scene()
    s = engine.get_agent_stats(bm, wl)
    s.get_resource(USE).current = 0
    engine.set_agent_stats(bm, wl, s)
    psl = s.pact_slot_level()
    before = s.spell_slots_remaining[psl - 1]
    r = _hit(engine, bm, wl, foe)
    assert engine.apply_hurl_through_hell(bm, wl, foe, r) >= 0
    assert engine.get_agent_stats(bm, wl).spell_slots_remaining[psl - 1] == before - 1, "a Pact slot pays"
    assert _banished(engine, foe)
    print("✅ test_pact_slot_restores_the_use passed")


def test_not_offered_without_use_or_slot_or_below_14():
    bm, engine, wl, foe = _scene()
    s = engine.get_agent_stats(bm, wl)
    s.get_resource(USE).current = 0
    s.spell_slots_remaining = [0] * 9
    engine.set_agent_stats(bm, wl, s)
    r = _hit(engine, bm, wl, foe)
    assert not engine.get_agent_conditions(bm, wl).hurl_through_hell_available
    assert engine.apply_hurl_through_hell(bm, wl, foe, r) == -1

    bm, engine, wl, foe = _scene(level=13)
    _hit(engine, bm, wl, foe)
    assert not engine.get_agent_conditions(bm, wl).hurl_through_hell_available, "Fiend 13"
    print("✅ test_not_offered_without_use_or_slot_or_below_14 passed")


# ── GUI: the offer, alone and chained after Eldritch Smite ───────────────────

def _gui(smite=False, lifedrinker=False, hit=True):
    """The panel scene: Aria re-classed as a Fiend Warlock 14 (Blade + Eldritch Smite when `smite`)
    next to Skarn, who can't make the CHA save. Returns (app, aria, skarn, result of a hit)."""
    from test_combat_panel import App, MAP_PATH, SEED, _build_scene, _snapshot_baseline, _reclass, _idx
    app = App(MAP_PATH, seed=SEED)
    _build_scene(app)
    app._start_combat()
    app.combat.stop_recording()
    _snapshot_baseline(app)
    aria = _reclass(app, "Aria", rpg.CharacterClass.Warlock, 14,
                    warlock_subclass=rpg.WarlockSubclass.Fiend, cha=30,
                    eldritch_invocations=([13, 15] if smite else []) + ([13, 16] if lifedrinker else []))
    s = app.combat.get_agent_stats(app.bm, aria)
    s.spell_slots_remaining = list(s.spell_slots_max)
    app.combat.set_agent_stats(app.bm, aria, s)
    w = _weapon()
    w.pact_weapon = smite or lifedrinker
    app.combat.set_agent_weapons(app.bm, aria, [w, rpg.Weapon(), rpg.Weapon()])
    skarn = _idx(app, "Skarn")
    o = app.bm.placed_agents[aria].origin
    assert app.combat.teleport_agent(app.bm, skarn, o.col + 1, o.row)
    ks = app.combat.get_agent_stats(app.bm, skarn)
    ks.cha, ks.hp_max, ks.hp_cur, ks.base_ac = 1, 500, 500, 10
    ks.legendary_resistance_current = 0
    app.combat.set_agent_stats(app.bm, skarn, ks)
    app.combat.begin_turn(app.bm, aria)
    return app, aria, skarn, (_hit(app.combat, app.bm, aria, skarn) if hit else None)


def test_gui_offer_alone():
    from menus import riders
    app, aria, skarn, r = _gui()
    assert app.combat.get_agent_conditions(app.bm, aria).hurl_through_hell_available
    riders.offer_hurl_through_hell(app, aria, skarn, "Aria", "Skarn", r, "HIT")
    assert app.prompts.live is not None and "Hurl Through Hell" in app.prompts.live.title
    label = next(o.label for o in app.prompts.live.options if o.label.startswith("Hurl Through Hell"))
    app.prompts.choose_label(label)
    assert _banished(app.combat, skarn), "Skarn is hurled"
    assert _uses(app.combat, app.bm, aria) == 0
    print("✅ test_gui_offer_alone passed")


def test_gui_skip_spends_nothing():
    from menus import riders
    app, aria, skarn, r = _gui()
    riders.offer_hurl_through_hell(app, aria, skarn, "Aria", "Skarn", r, "HIT")
    app.prompts.choose_label("Skip Hurl Through Hell")
    assert not _banished(app.combat, skarn) and _uses(app.combat, app.bm, aria) == 1
    assert not app.combat.get_agent_conditions(app.bm, aria).hurl_through_hell_available
    print("✅ test_gui_skip_spends_nothing passed")


def test_gui_chained_after_eldritch_smite():
    from menus import riders
    import app_attacks
    app, aria, skarn, r = _gui(smite=True)
    c = app.combat.get_agent_conditions(app.bm, aria)
    assert c.eldritch_smite_available and c.hurl_through_hell_available, "both ride the one hit"
    then = app_attacks.pending_mastery_offer(app, aria, skarn, "Aria", "Skarn", r, "HIT", 0)
    assert then is not None, "Hurl Through Hell is pending after the smite"
    riders.offer_eldritch_smite(app, aria, skarn, "Aria", "Skarn", r, "HIT", on_done=then)
    smite = next(o.label for o in app.prompts.live.options if o.label.startswith("Eldritch Smite"))
    app.prompts.choose_label(smite)
    assert app.prompts.live is not None and "Hurl Through Hell" in app.prompts.live.title, \
        "the Hurl Through Hell prompt follows the smite"
    label = next(o.label for o in app.prompts.live.options if o.label.startswith("Hurl Through Hell"))
    app.prompts.choose_label(label)
    names = [n for n, _ in r.damage_breakdown]
    assert "eldritch smite" in names and "hurl through hell" in names, names
    assert _banished(app.combat, skarn)
    print("✅ test_gui_chained_after_eldritch_smite passed")


# ── GUI: Lifedrinker (BT2), chained after Eldritch Smite and before Hurl Through Hell ─

def _hurt(app, idx, by=30):
    s = app.combat.get_agent_stats(app.bm, idx)
    s.hp_cur = s.hp_max - by
    app.combat.set_agent_stats(app.bm, idx, s)
    return s.hp_cur, max(1, 5 + (s.con - 10) // 2)


def test_gui_lifedrinker_chain():
    """Smite, then Lifedrinker (type, then heal), then Hurl Through Hell, on the one hit."""
    from menus import riders
    import app_attacks
    app, aria, skarn, r = _gui(smite=True, lifedrinker=True)
    c = app.combat.get_agent_conditions(app.bm, aria)
    assert c.eldritch_smite_available and c.lifedrinker_available and c.hurl_through_hell_available
    hp0, heal = _hurt(app, aria)
    then = app_attacks.pending_mastery_offer(app, aria, skarn, "Aria", "Skarn", r, "HIT", 0)
    riders.offer_eldritch_smite(app, aria, skarn, "Aria", "Skarn", r, "HIT", on_done=then)
    app.prompts.choose_label(next(o.label for o in app.prompts.live.options
                                  if o.label.startswith("Eldritch Smite")))
    live = app.prompts.live
    assert live is not None and "Lifedrinker" in live.title, "Lifedrinker follows the smite"
    labels = [o.label for o in live.options]
    dice = "2d6" if r.critical else "1d6"
    for t in ("Necrotic", "Psychic", "Radiant"):
        assert f"Lifedrinker (+{dice} {t})" in labels, labels
    assert "Skip Lifedrinker" in labels
    app.prompts.choose_label(f"Lifedrinker (+{dice} Radiant)")
    live = app.prompts.live
    assert live is not None and "heal" in live.title.lower(), "a hurt warlock is asked about the heal"
    app.prompts.choose_label(next(o.label for o in live.options if o.label.startswith("Heal")))
    assert app.combat.get_agent_stats(app.bm, aria).hp_cur == hp0 + heal
    live = app.prompts.live
    assert live is not None and "Hurl Through Hell" in live.title, "Hurl Through Hell comes last"
    app.prompts.choose_label("Skip Hurl Through Hell")
    names = [n for n, _ in r.damage_breakdown]
    assert names.index("eldritch smite") < names.index("lifedrinker"), names
    assert rpg.MagicDamage.Radiant in list(r.magic_damage_types)
    print("✅ test_gui_lifedrinker_chain passed")


def test_gui_lifedrinker_skip_and_full_hp():
    """Skip (or dismiss) adds nothing and clears the offer; at full HP there's no heal question."""
    from menus import riders
    app, aria, skarn, r = _gui(lifedrinker=True)
    total = r.total_damage
    riders.offer_lifedrinker(app, aria, skarn, "Aria", "Skarn", r, "HIT")
    app.prompts.cancel()
    assert r.total_damage == total and app.prompts.live is None
    c = app.combat.get_agent_conditions(app.bm, aria)
    assert not c.lifedrinker_available and not c.lifedrinker_used, "dismissed = skipped"

    app, aria, skarn, r = _gui(lifedrinker=True)
    hp = app.combat.get_agent_stats(app.bm, aria).hp_cur
    riders.offer_lifedrinker(app, aria, skarn, "Aria", "Skarn", r, "HIT")
    label = next(o.label for o in app.prompts.live.options if o.label.endswith("Necrotic)"))
    app.prompts.choose_label(label)
    assert app.prompts.live is None, "full HP: no heal question"
    assert app.combat.get_agent_stats(app.bm, aria).hp_cur == hp
    assert "lifedrinker" in [n for n, _ in r.damage_breakdown]
    print("✅ test_gui_lifedrinker_skip_and_full_hp passed")


def test_gui_lifedrinker_dispatch():
    """A real pact-weapon hit through resolve_combat_attack offers Lifedrinker, then Hurl Through Hell."""
    import app_attacks
    import pending
    for _ in range(40):
        app, aria, skarn, _r = _gui(lifedrinker=True, hit=False)
        app.attack_seq.slot = "action"; app.attack_seq.remaining = 1; app.attack_seq.weapon_idx = 0
        app.pending = pending.Attack("action")
        app_attacks.resolve_combat_attack(app, skarn)
        if app.combat.last_attack_result().hit:
            break
    else:
        raise AssertionError("never hit")
    live = app.prompts.live
    assert live is not None and "Lifedrinker" in live.title, live and live.title
    app.prompts.choose_label("Skip Lifedrinker")
    live = app.prompts.live
    assert live is not None and "Hurl Through Hell" in live.title, live and live.title
    print("✅ test_gui_lifedrinker_dispatch passed")


if __name__ == "__main__":
    test_resource_grant()
    test_failed_save_hurls_and_returns_after_the_warlocks_next_turn()
    test_fiend_takes_no_damage()
    test_passed_save_spends_nothing()
    test_once_per_turn()
    test_pact_slot_restores_the_use()
    test_not_offered_without_use_or_slot_or_below_14()
    test_gui_offer_alone()
    test_gui_skip_spends_nothing()
    test_gui_chained_after_eldritch_smite()
    test_gui_lifedrinker_chain()
    test_gui_lifedrinker_skip_and_full_hp()
    test_gui_lifedrinker_dispatch()
    print("\n✅ All Hurl Through Hell tests passed!")
