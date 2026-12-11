#!/usr/bin/env python3
"""
GF2 (plans/ADDRESSING_OPEN_ITEMS.md D5): Mage Slayer — Guarded Mind.

On a failed INT, WIS or CHA spell save, the feat holder may succeed instead. Offered in the
OnSaveFail window beside Legendary Resistance; once per Short or Long Rest; not a reaction.
The targets here have WIS/DEX 1 against DC 19, so every save fails and no retry loop is needed.
"""

import sys, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import rpg_battle_map as rpg
from test_helpers import (setup_battle_map, setup_combat_engine,
                          create_test_agent, add_agent_to_battle)


def _save_spell(ability, name):
    sp = rpg.Spell(); sp.name = name; sp.level = 1
    sp.attack_type = rpg.SpellAttack.Save
    sp.save_ability = ability
    sp.geometry = rpg.SpellGeometry.Single
    c = rpg.AttackCondition()
    c.condition_name = "Frightened"; c.requires_save = True
    c.save_ability = ability; c.condition_duration = 10
    sp.conditions = [c]
    return sp


def _setup(feat=True):
    bm = setup_battle_map(); engine = setup_combat_engine()        # no decider: the GUI path
    caster = add_agent_to_battle(engine, bm, create_test_agent("Caster", 5, 5))
    tgt    = add_agent_to_battle(engine, bm, create_test_agent("Slayer", 6, 5))
    s = engine.get_agent_stats(bm, caster)
    s.cha = 20; s.prof_bonus = 6; s.spellcasting_ability = 5        # DC 8 + 6 + 5 = 19
    s.spell_slots_remaining = [9, 0, 0, 0, 0, 0, 0, 0, 0]
    s.hp_max = 40; s.hp_cur = 40
    engine.set_agent_stats(bm, caster, s)
    engine.set_agent_spells(bm, caster, [_save_spell(rpg.SaveAbility.SaveWis, "Wis Fear"),
                                         _save_spell(rpg.SaveAbility.SaveDex, "Dex Fear")])
    t = engine.get_agent_stats(bm, tgt)
    t.wis = 1; t.dex = 1; t.save_prof_wis = False; t.save_prof_dex = False; t.prof_bonus = 2
    t.hp_max = 60; t.hp_cur = 60
    if feat:
        t.add_feat("Mage Slayer")
    engine.set_agent_stats(bm, tgt, t)
    return bm, engine, caster, tgt


def _reset_target(engine, bm, tgt):
    c = engine.get_agent_conditions(bm, tgt)
    c.frightened = False; c.reaction_used = False
    engine.set_agent_conditions(bm, tgt, c)


def _cast(engine, bm, caster, tgt, spell_idx):
    a = rpg.SpellAction(); a.caster_idx = caster; a.spell_idx = spell_idx; a.target_indices = [tgt]
    return engine.begin_cast(bm, a)


def _opt(ctx, feature):
    return next((i for i, o in enumerate(ctx.options)
                 if o.kind == rpg.ReactionOptionKind.Feature and o.feature == feature), -1)


def _submit(engine, bm, option):
    resp = rpg.ReactionResponse(); resp.option = option
    return engine.submit_decision(bm, resp)


def test_failed_wis_save_offered_and_succeeds():
    """A failed WIS save parks OnSaveFail with Guarded Mind; taking it succeeds, marks the use
    spent and leaves the reaction free. A second failure the same rest is not offered."""
    bm, engine, caster, tgt = _setup()
    status = _cast(engine, bm, caster, tgt, 0)
    assert status == rpg.FlowStatus.AwaitingDecision, "a failed WIS save opens the window"
    pd = engine.pending_decision()
    assert pd.ctx.window == rpg.ReactionWindow.OnSaveFail and pd.ctx.reactor_idx == tgt
    i = _opt(pd.ctx, "GuardedMind")
    assert i >= 0, "Guarded Mind is offered"
    status = _submit(engine, bm, i)
    assert status == rpg.FlowStatus.Completed
    assert engine.last_cast_result().target_results[0].saved, "the save succeeds instead"
    assert not engine.get_agent_conditions(bm, tgt).frightened, "no condition on the success"
    assert engine.get_agent_stats(bm, tgt).guarded_mind_used, "the use is spent"
    assert not engine.get_agent_conditions(bm, tgt).reaction_used, "not a reaction"

    _reset_target(engine, bm, tgt)
    status = _cast(engine, bm, caster, tgt, 0)
    assert status == rpg.FlowStatus.Completed, "spent: a second failure is not offered"
    assert not engine.last_cast_result().target_results[0].saved
    print("✅ test_failed_wis_save_offered_and_succeeds passed")


def test_failed_dex_save_not_offered():
    bm, engine, caster, tgt = _setup()
    status = _cast(engine, bm, caster, tgt, 1)
    assert status == rpg.FlowStatus.Completed, "a DEX save is not INT/WIS/CHA"
    assert not engine.last_cast_result().target_results[0].saved
    assert not engine.get_agent_stats(bm, tgt).guarded_mind_used
    print("✅ test_failed_dex_save_not_offered passed")


def test_no_feat_not_offered():
    bm, engine, caster, tgt = _setup(feat=False)
    status = _cast(engine, bm, caster, tgt, 0)
    assert status == rpg.FlowStatus.Completed, "no Mage Slayer, nothing offered"
    print("✅ test_no_feat_not_offered passed")


def test_rests_refill():
    """Both a Short Rest and a Long Rest give the use back."""
    bm, engine, caster, tgt = _setup()
    for rest in ("restore_resources_short_rest", "restore_resources_long_rest"):
        t = engine.get_agent_stats(bm, tgt); t.guarded_mind_used = True
        getattr(t, rest)()
        assert not t.guarded_mind_used, f"{rest} refills Guarded Mind"
        engine.set_agent_stats(bm, tgt, t)
    _reset_target(engine, bm, tgt)
    status = _cast(engine, bm, caster, tgt, 0)
    assert status == rpg.FlowStatus.AwaitingDecision
    assert _opt(engine.pending_decision().ctx, "GuardedMind") >= 0, "offered again after a rest"
    print("✅ test_rests_refill passed")


if __name__ == "__main__":
    test_failed_wis_save_offered_and_succeeds()
    test_failed_dex_save_not_offered()
    test_no_feat_not_offered()
    test_rests_refill()
    print("All Guarded Mind tests passed.")
