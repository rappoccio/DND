"""Edit Stats refill fix, and the Wild Heart choices (WILD_HEART_PICKER_HANDOFF.md).

Refill: Edit Stats OK refills resources and spell slots only when the build changes (class
levels or a subclass). A plain edit keeps what has been spent; a level-up refills.

Choices: Rage of the Wilds (L3), Aspect of the Wilds (L6) and Power of the Wilds (L14) are
picked in Edit Stats, survive save/load, are locked while raging, and are cleared when the
barbarian stops being Wild Heart.
"""

import json
import os
import sys
import tempfile

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg


def _app():
    from main import App
    from test_combat_panel import MAP_PATH, SEED, _build_scene, _idx
    app = App(MAP_PATH, seed=SEED)
    app.autosave_enabled = False
    _build_scene(app)
    return app, _idx(app, "Aria")


def _make(app, idx, cls, level, **fields):
    """Re-class `idx` as a single-class `cls` at `level`, everything full."""
    s = app.combat.get_agent_stats(app.bm, idx)
    for k, v in fields.items():
        setattr(s, k, v)
    s.set_class_level(getattr(rpg.CharacterClass, cls), level)
    s.initialize_multiclass_resources()
    s.spell_slots_remaining = list(s.spell_slots_max)
    app.combat.set_agent_stats(app.bm, idx, s)


def _spend(app, idx, name, n=1):
    s = app.combat.get_agent_stats(app.bm, idx)
    r = s.get_resource(name)
    r.current -= n
    s.resources[name] = r
    app.combat.set_agent_stats(app.bm, idx, s)
    return r.current


def _edit(app, idx, cls, level, before_ok=None):
    """Open Edit Stats on `idx`, let `before_ok(dlg)` change something, click OK."""
    dlg = app.stats_dialog
    st = app.combat.get_agent_stats(app.bm, idx)
    dlg.open(app.screen, idx, "Aria", st, cls, level, app._on_stats_ok)
    if before_ok:
        before_ok(dlg)
    dlg._confirm()
    return app.combat.get_agent_stats(app.bm, idx)


def test_barbarian_rage_not_refilled():
    app, i = _app()
    _make(app, i, "Barbarian", 6, barbarian_subclass=rpg.BarbianSubclass.WildHeart)
    left = _spend(app, i, "Rage")
    def bump_str(dlg):
        dlg.steppers["str"].value += 1
    s = _edit(app, i, "Barbarian", 6, bump_str)
    assert s.get_resource("Rage").current == left, s.get_resource("Rage").current
    print("✅ test_barbarian_rage_not_refilled passed")


def test_caster_slot_not_refilled():
    app, i = _app()
    _make(app, i, "Wizard", 5)
    s = app.combat.get_agent_stats(app.bm, i)
    slots = list(s.spell_slots_remaining)
    lvl = next(k for k, v in enumerate(slots) if v > 0)
    slots[lvl] -= 1
    s.spell_slots_remaining = slots
    app.combat.set_agent_stats(app.bm, i, s)
    def bump_int(dlg):
        dlg.steppers["intel"].value += 1
    s = _edit(app, i, "Wizard", 5, bump_int)
    assert list(s.spell_slots_remaining) == slots, (list(s.spell_slots_remaining), slots)
    print("✅ test_caster_slot_not_refilled passed")


def test_level_up_refills():
    app, i = _app()
    _make(app, i, "Wizard", 5)
    s = app.combat.get_agent_stats(app.bm, i)
    s.spell_slots_remaining = [0] * len(s.spell_slots_remaining)
    app.combat.set_agent_stats(app.bm, i, s)
    def level_up(dlg):
        if dlg._char_level_stepper:
            dlg._char_level_stepper.value = 6
        dlg._char_level = 6
    s = _edit(app, i, "Wizard", 5, level_up)
    assert s.class_level(rpg.CharacterClass.Wizard) == 6
    assert list(s.spell_slots_remaining) == list(s.spell_slots_max)
    assert sum(s.spell_slots_max) > 0
    print("✅ test_level_up_refills passed")


def test_reclass_subclass_refills():
    app, i = _app()
    _make(app, i, "Barbarian", 6, barbarian_subclass=rpg.BarbianSubclass.WildHeart)
    _spend(app, i, "Rage")
    def to_zealot(dlg):
        dlg._subclass_name = "Zealot"
    s = _edit(app, i, "Barbarian", 6, to_zealot)
    assert s.barbarian_subclass == rpg.BarbianSubclass.Zealot
    r = s.get_resource("Rage")
    assert r.current == r.max, (r.current, r.max)
    print("✅ test_reclass_subclass_refills passed")


def test_keep_spent_clamps():
    from app_char_setup import keep_spent_resources
    s = rpg.Stats()
    s.set_class_level(rpg.CharacterClass.Barbarian, 3)
    s.initialize_multiclass_resources()
    rmax = s.get_resource("Rage").max
    keep_spent_resources(s, {"Rage": (rmax + 5, 0), "Gone": (2, 0)}, [9] * 9)
    assert s.get_resource("Rage").current == rmax
    assert list(s.spell_slots_remaining) == list(s.spell_slots_max)
    print("✅ test_keep_spent_clamps passed")


WH = rpg.BarbianSubclass.WildHeart


def _wh(s):
    return (s.wild_heart_rage_choice.name, s.wild_heart_aspect.name, s.wild_heart_power.name)


def _open_wh(app, i, level, locked=False):
    """Open Edit Stats the way the board menu does for a Wild Heart barbarian, and draw it."""
    import pygame
    s = app.combat.get_agent_stats(app.bm, i)
    dlg = app.stats_dialog
    dlg.open(app.screen, i, "Aria", s, "Barbarian", level, app._on_stats_ok,
             subclass_name="WildHeart",
             wild_heart_rage_name=s.wild_heart_rage_choice.name,
             wild_heart_aspect_name=s.wild_heart_aspect.name,
             wild_heart_power_name=s.wild_heart_power.name,
             wild_heart_locked=locked)
    dlg._draw_body(pygame.Surface((dlg.DLG_W, dlg.DLG_H)))
    return dlg


def _click(app, dlg, local):
    """Click the dialog at a point in its own coordinates."""
    import pygame
    sc, dest = dlg._placement(app.screen)
    pos = (dest.x + int((local[0] + 0.5) * sc), dest.y + int((local[1] + 0.5) * sc))
    dlg.handle(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1, pos=pos), app.screen)


def test_picker_rows_by_level():
    app, i = _app()
    for level, rows in ((3, (1, 0, 0)), (6, (1, 1, 0)), (14, (1, 1, 1))):
        _make(app, i, "Barbarian", level, barbarian_subclass=WH)
        dlg = _open_wh(app, i, level)
        got = tuple(int(bool(r)) for r in (dlg._wild_heart_rage_rects,
                                           dlg._wild_heart_aspect_rects,
                                           dlg._wild_heart_power_rects))
        assert got == rows, (level, got)
        dlg.active = False
    # Another class draws none of them (no stale rects left to steal clicks).
    _make(app, i, "Fighter", 14)
    dlg = app.stats_dialog
    import pygame
    dlg.open(app.screen, i, "Aria", app.combat.get_agent_stats(app.bm, i), "Fighter", 14,
             app._on_stats_ok)
    dlg._draw_body(pygame.Surface((dlg.DLG_W, dlg.DLG_H)))
    assert not (dlg._wild_heart_rage_rects or dlg._wild_heart_aspect_rects
                or dlg._wild_heart_power_rects)
    print("✅ test_picker_rows_by_level passed")


def test_picker_sets_choices_without_refill():
    app, i = _app()
    _make(app, i, "Barbarian", 14, barbarian_subclass=WH)
    left = _spend(app, i, "Rage")
    dlg = _open_wh(app, i, 14)
    _click(app, dlg, dlg._wild_heart_rage_rects["right"].center)     # None → Bear
    _click(app, dlg, dlg._wild_heart_rage_rects["right"].center)     # Bear → Eagle
    _click(app, dlg, dlg._wild_heart_aspect_rects["left"].center)    # None → Salmon
    _click(app, dlg, dlg._wild_heart_power_rects["right"].center)    # None → Falcon
    assert (dlg._wild_heart_rage_name, dlg._wild_heart_aspect_name,
            dlg._wild_heart_power_name) == ("Eagle", "Salmon", "Falcon")
    dlg._confirm()
    s = app.combat.get_agent_stats(app.bm, i)
    assert _wh(s) == ("Eagle", "Salmon", "Falcon"), _wh(s)
    assert s.get_resource("Rage").current == left
    print("✅ test_picker_sets_choices_without_refill passed")


def test_locked_while_raging():
    app, i = _app()
    _make(app, i, "Barbarian", 14, barbarian_subclass=WH,
          wild_heart_rage_choice=rpg.WildHeartRageChoice.Bear,
          wild_heart_aspect=rpg.WildHeartAspect.Owl,
          wild_heart_power=rpg.WildHeartPower.Lion)
    dlg = _open_wh(app, i, 14, locked=True)
    assert not (dlg._wild_heart_rage_rects or dlg._wild_heart_aspect_rects
                or dlg._wild_heart_power_rects)
    # Where the arrows would be, a click changes nothing.
    dlg._wild_heart_locked = False
    import pygame
    dlg._draw_body(pygame.Surface((dlg.DLG_W, dlg.DLG_H)))
    arrows = [r["right"].center for r in (dlg._wild_heart_rage_rects,
                                          dlg._wild_heart_aspect_rects,
                                          dlg._wild_heart_power_rects)]
    dlg._wild_heart_locked = True
    dlg._draw_body(pygame.Surface((dlg.DLG_W, dlg.DLG_H)))
    for pt in arrows:
        _click(app, dlg, pt)
    dlg._confirm()
    assert _wh(app.combat.get_agent_stats(app.bm, i)) == ("Bear", "Owl", "Lion")
    print("✅ test_locked_while_raging passed")


def test_on_stats_ok_keeps_and_clears():
    app, i = _app()
    _make(app, i, "Barbarian", 14, barbarian_subclass=WH,
          wild_heart_rage_choice=rpg.WildHeartRageChoice.Wolf,
          wild_heart_aspect=rpg.WildHeartAspect.Panther,
          wild_heart_power=rpg.WildHeartPower.Ram)
    # No explicit choice (legacy caller): existing values kept.
    s = _edit(app, i, "Barbarian", 14)
    assert _wh(s) == ("Wolf", "Panther", "Ram"), _wh(s)
    # Re-subclassed away from Wild Heart: all cleared.
    def to_berserker(dlg):
        dlg._subclass_name = "Berserker"
    s = _edit(app, i, "Barbarian", 14, to_berserker)
    assert s.barbarian_subclass == rpg.BarbianSubclass.Berserker
    assert _wh(s) == ("NONE", "NONE", "NONE"), _wh(s)
    print("✅ test_on_stats_ok_keeps_and_clears passed")


def test_save_load_round_trip():
    from agent_loader import restore_class_resources
    app, i = _app()
    _make(app, i, "Barbarian", 14, barbarian_subclass=WH,
          wild_heart_rage_choice=rpg.WildHeartRageChoice.Eagle,
          wild_heart_aspect=rpg.WildHeartAspect.Salmon,
          wild_heart_power=rpg.WildHeartPower.Falcon)
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "agents.json")
        app._save_agents(path)
        data = json.load(open(path))
    rows = data if isinstance(data, list) else data.get("agents", [])
    row = next(r for r in rows if r.get("name") == "Aria")
    assert row["agent_wild_heart_rage_choice"] == "Eagle"
    assert row["agent_wild_heart_aspect"] == "Salmon"
    back = rpg.Stats()
    restore_class_resources(back, row, rpg)
    assert _wh(back) == ("Eagle", "Salmon", "Falcon"), _wh(back)
    # An old save without the two new keys loads them as NONE.
    old = {k: v for k, v in row.items()
           if k not in ("agent_wild_heart_rage_choice", "agent_wild_heart_aspect")}
    back = rpg.Stats()
    restore_class_resources(back, old, rpg)
    assert _wh(back) == ("NONE", "NONE", "Falcon"), _wh(back)
    print("✅ test_save_load_round_trip passed")


if __name__ == "__main__":
    test_barbarian_rage_not_refilled()
    test_caster_slot_not_refilled()
    test_level_up_refills()
    test_reclass_subclass_refills()
    test_keep_spent_clamps()
    test_picker_rows_by_level()
    test_picker_sets_choices_without_refill()
    test_locked_while_raging()
    test_on_stats_ok_keeps_and_clears()
    test_save_load_round_trip()
    print("All Wild Heart tests passed")
