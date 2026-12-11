"""War Caster, Reactive Spell — the opportunity-attack spell gate (ADDRESSING_OPEN_ITEMS.md,
General feats D6, step GF3).

Covered: a reactor without War Caster is offered melee weapons only, even with single-target
spells; with the feat, a single-target spell cast as an Action that it can pay for is offered
and resolves at the mover, spending a slot; a Bonus Action spell, an area spell and a leveled
spell with no slot left are not offered; the one-slot-per-turn flag from the reactor's own turn
does not block it (the rule governs the caster's own turn only).
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg
from test_helpers import (setup_battle_map, setup_combat_engine,
                          create_test_agent, add_agent_to_battle)
from test_reactions import ScriptedDecider, equip_oa_weapon, ready_mover, pick_weapon


def _spell(name, level=1, geometry=rpg.SpellGeometry.Single,
           casting_time=rpg.CastingTime.Action):
    sp = rpg.Spell()
    sp.name = name
    sp.level = level
    sp.geometry = geometry
    sp.casting_time = casting_time
    sp.range = 60
    sp.attack_type = rpg.SpellAttack.Automatic
    d = rpg.MagicDamageRoll(); d.type = rpg.MagicDamage.Force
    d.num_dice = 1; d.die_size = 4; d.bonus = 5
    sp.magic_damage_rolls = [d]
    return sp


def _spells():
    return [_spell("Zap"),                                                    # offered
            _spell("Quick Zap", casting_time=rpg.CastingTime.BonusAction),    # Bonus Action
            _spell("Zap Burst", geometry=rpg.SpellGeometry.Sphere),          # area
            _spell("Big Zap", level=3)]                                       # no L3+ slot


def _setup(war_caster, *, slots=(2, 0, 0, 0, 0, 0, 0, 0, 0), cast_this_turn=False):
    bm = setup_battle_map(); engine = setup_combat_engine()
    m = add_agent_to_battle(engine, bm, create_test_agent("Mover", 5, 5))
    r = add_agent_to_battle(engine, bm, create_test_agent("Caster", 4, 5))
    # Stats/spells after all adds (apply_agent_configs recreates earlier agents).
    ms = engine.get_agent_stats(bm, m); ms.hp_max = 60; ms.hp_cur = 60
    engine.set_agent_stats(bm, m, ms)
    equip_oa_weapon(engine, bm, r)
    engine.set_agent_spells(bm, r, _spells())
    s = engine.get_agent_stats(bm, r)
    s.is_npc = False
    s.spell_slots_remaining = list(slots)
    s.spell_slots_max = [2, 0, 0, 0, 0, 0, 0, 0, 0]
    if war_caster:
        s.add_feat("War Caster")
    s.leveled_spell_cast_this_turn = cast_this_turn
    engine.set_agent_stats(bm, r, s)
    ready_mover(engine, bm, m)
    return bm, engine, m, r


def _offered(bm, engine, m):
    status = engine.begin_move(bm, m, rpg.Cell(8, 5), rpg.MovementType.Walk)
    assert status == rpg.FlowStatus.AwaitingDecision, status
    ctx = engine.pending_decision().ctx
    return ctx, [(o.kind, o.label) for o in ctx.options]


def test_no_feat_weapons_only():
    bm, engine, m, r = _setup(war_caster=False)
    ctx, opts = _offered(bm, engine, m)
    kinds = [k for k, _ in opts]
    assert rpg.ReactionOptionKind.Spell not in kinds, opts
    assert rpg.ReactionOptionKind.Weapon in kinds, opts
    print("✅ test_no_feat_weapons_only passed")


def test_war_caster_offers_only_single_action_affordable():
    bm, engine, m, r = _setup(war_caster=True)
    ctx, opts = _offered(bm, engine, m)
    spells = [lbl for k, lbl in opts if k == rpg.ReactionOptionKind.Spell]
    assert spells == ["[Spell] Zap"], opts
    assert rpg.ReactionOptionKind.Weapon in [k for k, _ in opts], "the weapon OA stays on offer"
    print("✅ test_war_caster_offers_only_single_action_affordable passed")


def test_no_slot_no_spell():
    bm, engine, m, r = _setup(war_caster=True, slots=(0,) * 9)
    ctx, opts = _offered(bm, engine, m)
    assert rpg.ReactionOptionKind.Spell not in [k for k, _ in opts], opts
    print("✅ test_no_slot_no_spell passed")


def test_own_turn_slot_flag_does_not_block():
    bm, engine, m, r = _setup(war_caster=True, cast_this_turn=True)
    ctx, opts = _offered(bm, engine, m)
    assert [lbl for k, lbl in opts if k == rpg.ReactionOptionKind.Spell] == ["[Spell] Zap"], opts
    print("✅ test_own_turn_slot_flag_does_not_block passed")


def test_reactive_spell_resolves_at_mover():
    bm, engine, m, r = _setup(war_caster=True)
    hp0 = engine.get_agent_stats(bm, m).hp_cur

    def pick_zap(ctx):
        return next(i for i, o in enumerate(ctx.options)
                    if o.kind == rpg.ReactionOptionKind.Spell and o.label == "[Spell] Zap")

    engine.set_decider(ScriptedDecider(pick_zap))
    engine.resolve_move(bm, m, rpg.Cell(8, 5), rpg.MovementType.Walk)
    assert engine.get_agent_stats(bm, m).hp_cur < hp0, "Zap should damage the mover"
    rs = engine.get_agent_stats(bm, r)
    assert rs.spell_slots_remaining[0] == 1, list(rs.spell_slots_remaining)
    assert engine.get_agent_conditions(bm, r).reaction_used
    pa = bm.placed_agents[m]
    assert (pa.origin.col, pa.origin.row) == (8, 5), "the move completes"
    print("✅ test_reactive_spell_resolves_at_mover passed")


def test_weapon_oa_unchanged_with_feat():
    bm, engine, m, r = _setup(war_caster=True)
    engine.set_decider(ScriptedDecider(pick_weapon))
    engine.resolve_move(bm, m, rpg.Cell(8, 5), rpg.MovementType.Walk)
    assert engine.get_agent_stats(bm, r).spell_slots_remaining[0] == 2, "a weapon OA spends no slot"
    assert engine.get_agent_conditions(bm, r).reaction_used
    print("✅ test_weapon_oa_unchanged_with_feat passed")


if __name__ == "__main__":
    test_no_feat_weapons_only()
    test_war_caster_offers_only_single_action_affordable()
    test_no_slot_no_spell()
    test_own_turn_slot_flag_does_not_block()
    test_reactive_spell_resolves_at_mover()
    test_weapon_oa_unchanged_with_feat()
    print("\nAll War Caster Reactive Spell tests passed.")
