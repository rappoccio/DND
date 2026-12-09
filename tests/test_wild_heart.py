"""Edit Stats refill fix, and the Wild Heart choices (WILD_HEART_PICKER_HANDOFF.md).

Refill: Edit Stats OK refills resources and spell slots only when the build changes (class
levels or a subclass). A plain edit keeps what has been spent; a level-up refills.
"""

import os
import sys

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


if __name__ == "__main__":
    test_barbarian_rage_not_refilled()
    test_caster_slot_not_refilled()
    test_level_up_refills()
    test_reclass_subclass_refills()
    test_keep_spent_clamps()
    print("All Wild Heart tests passed")
