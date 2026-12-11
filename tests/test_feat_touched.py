"""Fey Touched and Shadow Touched as feat-granted spells (ADDRESSING_OPEN_ITEMS.md, General
feats D2, step GF1).

Covered: the pick lists are the level-1 spells of the feat's schools, minus monster-only and
"… Bonus" entries; ticking the feat adds its fixed spell and the chosen one as
"feat:<name>" grants with the chosen ability, a re-sync keeps free casts spent, unticking
removes them, a species grant on the same PC is untouched; in play each gets one free cast,
then a slot cast, a Long Rest refills it and the cast uses the feat's ability; a High Elf
with Fey Touched has two free Misty Steps; the Stats dialog's Feat picker opens the spell
and ability pickers on tick, hands the picks to OK, and the grants reach the spell list and
survive the agent-JSON save and load.
"""

import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import rpg_battle_map as rpg
import helpers
import feat_grants
from test_helpers import setup_battle_map, create_test_agent, add_agent_to_battle

INT, WIS, CHA = 3, 4, 5
SPELLS = json.load(open(os.path.join(os.path.dirname(rpg.__file__), "spells.json")))
CATALOG = {d["name"]: d for d in SPELLS}


def _grants(s):
    return [(g.name, g.source, g.uses, g.ability) for g in s.granted_spells]


def test_pick_lists():
    fey = feat_grants.touched_spell_options("Fey Touched", SPELLS)
    shadow = feat_grants.touched_spell_options("Shadow Touched", SPELLS)
    assert fey == sorted([
        "Comprehend Languages", "Detect Evil and Good", "Detect Magic",
        "Detect Poison and Disease", "Hunter's Mark", "Identify", "Speak with Animals",
        "Animal Friendship", "Bane", "Bless", "Charm Person", "Command", "Dissonant Whispers",
        "Heroism", "Hex", "Hideous Laughter", "Silvery Barbs", "Sleep"]), fey
    assert shadow == sorted([
        "Color Spray", "Disguise Self", "Illusory Script", "Silent Image",
        "False Life", "Inflict Wounds", "Ray of Sickness"]), shadow
    print("✅ test_pick_lists passed")


def test_sync_adds_keeps_and_removes():
    s = rpg.Stats()
    s.char_level, s.prof_bonus = 5, 3
    s.set_species("Tiefling", "Chthonic")
    species = [x for x in _grants(s)]
    s.add_feat("Fey Touched")
    feat_grants.sync_feat_spells(s, {"Fey Touched": ("Bless", WIS)})
    assert _grants(s) == species + [("Misty Step", "feat:Fey Touched", 1, WIS),
                                    ("Bless", "feat:Fey Touched", 1, WIS)], _grants(s)
    assert feat_grants.touched_picks(s) == {"Fey Touched": ("Bless", WIS)}
    # A re-sync (the dialog's OK again) keeps the free cast spent.
    assert s.spend_granted_free("Bless")
    s.add_feat("Shadow Touched")
    feat_grants.sync_feat_spells(s, {"Fey Touched": ("Bless", WIS),
                                     "Shadow Touched": ("False Life", INT)})
    assert s.granted_free_left("Bless") == 0
    assert ("False Life", "feat:Shadow Touched", 1, INT) in _grants(s)
    # Chthonic's own False Life (unlock 3) and Shadow Touched's are two free casts.
    assert s.granted_free_left("False Life") == 2
    # Changing the pick swaps the spell; unticking removes the feat's entries.
    feat_grants.sync_feat_spells(s, {"Fey Touched": ("Command", WIS),
                                     "Shadow Touched": ("False Life", INT)})
    assert "Bless" not in [g.name for g in s.granted_spells]
    s.feats = [f for f in s.feats if f != "Fey Touched"]
    feat_grants.sync_feat_spells(s, {"Fey Touched": ("Command", WIS)})
    assert not [g for g in s.granted_spells if g.source == "feat:Fey Touched"]
    s.feats = [f for f in s.feats if f != "Shadow Touched"]
    feat_grants.sync_feat_spells(s, {})
    assert _grants(s) == species, "the species grants are untouched"
    # A species swap keeps the feat's entries (another source).
    s.add_feat("Fey Touched")
    feat_grants.sync_feat_spells(s, {"Fey Touched": ("Bless", CHA)})
    s.set_species("Orc")
    assert [g.name for g in s.granted_spells] == ["Misty Step", "Bless"]
    print("✅ test_sync_adds_keeps_and_removes passed")


def test_high_elf_and_fey_touched_misty_step():
    s = rpg.Stats()
    s.char_level, s.prof_bonus = 5, 3
    s.set_species("Elf", "High Elf")
    s.add_feat("Fey Touched")
    feat_grants.sync_feat_spells(s, {"Fey Touched": ("Bless", CHA)})
    assert s.granted_free_left("Misty Step") == 2
    assert s.spend_granted_free("Misty Step") and s.spend_granted_free("Misty Step")
    assert not s.spend_granted_free("Misty Step")
    s.refill_granted_spells()
    assert s.granted_free_left("Misty Step") == 2
    print("✅ test_high_elf_and_fey_touched_misty_step passed")


def _scene(ability, slots=None, **scores):
    bm = setup_battle_map()
    engine = rpg.CombatEngine(11)
    c = add_agent_to_battle(engine, bm, create_test_agent("Caster", 4, 5), hp=40, **scores)
    t = add_agent_to_battle(engine, bm, create_test_agent("Tgt", 6, 5), hp=500)
    bm.set_agent_faction(t, 1)
    s = engine.get_agent_stats(bm, c)
    s.char_level, s.prof_bonus, s.is_npc = 5, 3, False
    s.spellcasting_ability = INT
    s.spell_slots_max = list(slots or [0] * 9)
    s.spell_slots_remaining = list(slots or [0] * 9)
    s.add_feat("Shadow Touched")
    feat_grants.sync_feat_spells(s, {"Shadow Touched": ("Ray of Sickness", ability)})
    engine.set_agent_stats(bm, c, s)
    engine.set_agent_spells(bm, c, [])
    assert helpers.sync_item_spells(engine, bm, c, CATALOG) is not None
    return bm, engine, c, t


def _idx(engine, bm, c, name):
    return next(i for i, sp in enumerate(engine.get_agent_spells(bm, c)) if sp.name == name)


def _cast(engine, bm, c, t, si, slot_level=0, use_grant=False):
    a = rpg.SpellAction()
    a.caster_idx, a.spell_idx, a.slot_level = c, si, slot_level
    a.target_indices = [t]
    a.use_grant = use_grant
    engine.begin_turn(bm, c)
    return engine.execute_spell(bm, a)


def test_free_cast_then_slot_then_rest():
    bm, engine, c, t = _scene(CHA, slots=[1, 0, 0, 0, 0, 0, 0, 0, 0])
    spells = engine.get_agent_spells(bm, c)
    assert [sp.name for sp in spells] == ["Invisibility", "Ray of Sickness"]
    assert all(sp.granted for sp in spells)
    si = _idx(engine, bm, c, "Ray of Sickness")
    assert _cast(engine, bm, c, t, si, slot_level=1, use_grant=True).valid
    s = engine.get_agent_stats(bm, c)
    assert (s.granted_free_left("Ray of Sickness"), s.spell_slots_remaining[0]) == (0, 1)
    assert not _cast(engine, bm, c, t, si, use_grant=True).valid, "the free cast is spent"
    assert _cast(engine, bm, c, t, si, slot_level=1).valid, "a slot still casts it"
    assert engine.get_agent_stats(bm, c).spell_slots_remaining[0] == 0
    engine.apply_long_rest(bm)
    assert engine.get_agent_stats(bm, c).granted_free_left("Ray of Sickness") == 1
    assert engine.get_agent_stats(bm, c).granted_free_left("Invisibility") == 1
    print("✅ test_free_cast_then_slot_then_rest passed")


def test_cast_uses_the_feat_ability():
    # INT 8 (−1), CHA 18 (+4): the attack modifier is 5 higher with CHA picked.
    mods = {}
    for ability in (CHA, INT):
        bm, engine, c, t = _scene(ability, intel=8, cha=18)
        r = _cast(engine, bm, c, t, _idx(engine, bm, c, "Ray of Sickness"), use_grant=True)
        assert r.valid and r.target_results
        mods[ability] = r.target_results[0].attack_mod
        assert engine.get_agent_stats(bm, c).spellcasting_ability == INT, "own ability restored"
    assert mods[CHA] - mods[INT] == 5, mods
    print(f"✅ test_cast_uses_the_feat_ability passed {mods}")


def _app():
    os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
    from main import App
    from test_combat_panel import MAP_PATH, SEED, _build_scene, _idx as _app_idx
    app = App(MAP_PATH, seed=SEED)
    app.autosave_enabled = False
    _build_scene(app)
    return app, _app_idx(app, "Aria")


def _press(dialog, rect):
    import pygame
    return dialog.handle(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1, pos=rect.center))


def test_dialog_picks_ok_and_save_round_trip():
    import pygame
    from dialogs import FEAT_DIALOG_ROWS
    from agent_loader import dict_to_stats
    app, aria = _app()
    dlg = app.stats_dialog
    st = app.combat.get_agent_stats(app.bm, aria)
    dlg.open(app.screen, aria, "Aria", st, "Fighter", 5, app._on_stats_ok)
    surf = pygame.Surface(app.screen.get_size(), pygame.SRCALPHA)

    # Open the Feat picker as its button does, scroll Fey Touched into view, tick it.
    fd, ed = dlg._feat_dialog, dlg._element_dialog
    fd.show(dlg._on_feats_chosen, dlg._general_feats,
            on_pick=dlg._open_touched_picker, pick_label=dlg._touched_label)
    fd.draw(surf)
    row = next(i for i, e in enumerate(FEAT_DIALOG_ROWS) if e[0] != "header" and e[1] == "Fey Touched")
    list_y, list_h = fd._list_geom()
    fd.scroll_y = min(row * fd.ITEM_H, fd._max_scroll(list_h))
    iy = list_y + row * fd.ITEM_H - fd.scroll_y
    _press(fd, pygame.Rect(fd.rect.x + fd.PAD + 30, iy, 10, fd.ITEM_H))
    assert "Fey Touched" in fd._selected
    assert ed.visible and ed._title == "Fey Touched — level-1 spell", "ticking opens the spell pick"
    assert ed.rect.h <= app.screen.get_height(), "the 18-spell list fits the window"

    # Pick Command, then the ability picker opens; pick Wisdom.
    ed.draw(surf)
    i = [v for _l, v in ed._options].index("Command")
    assert dlg.handle(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1,
                                         pos=ed._option_rect(i).center), app.screen)
    assert ed.visible and ed._title == "Fey Touched — ability"
    ed.draw(surf)
    i = [v for _l, v in ed._options].index(WIS)
    dlg.handle(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1,
                                  pos=ed._option_rect(i).center), app.screen)
    assert not ed.visible and fd.visible, "back on the Feat picker"
    assert dlg._touched_picks["Fey Touched"] == ("Command", WIS)
    fd.draw(surf)
    assert "Fey Touched" in fd._pick_rects, "a ticked Touched feat shows its Pick… chip"
    assert dlg._touched_label("Fey Touched") == "Misty Step + Command · WIS"
    fd._commit_and_dismiss()
    dlg._confirm()

    s = app.combat.get_agent_stats(app.bm, aria)
    assert s.has_feat("Fey Touched")
    assert [(n, a) for n, src, _u, a in _grants(s) if src == "feat:Fey Touched"] == \
        [("Misty Step", WIS), ("Command", WIS)]
    names = [sp.name for sp in app.combat.get_agent_spells(app.bm, aria) if sp.granted]
    assert "Misty Step" in names and "Command" in names, names

    # Re-opening reads the picks back; the agent JSON keeps them and the free casts spent.
    dlg.open(app.screen, aria, "Aria", s, "Fighter", 5, app._on_stats_ok)
    assert dlg._touched_picks == {"Fey Touched": ("Command", WIS)}
    assert s.spend_granted_free("Command")
    app.combat.set_agent_stats(app.bm, aria, s)
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "agents.json")
        app._save_agents(path)
        data = json.load(open(path))
    rows = data if isinstance(data, list) else data.get("agents", [])
    r = dict_to_stats(next(x for x in rows if x.get("name") == "Aria")["stats"])
    assert [(g.name, g.ability, g.free_used) for g in r.granted_spells
            if g.source == "feat:Fey Touched"] == [("Misty Step", WIS, 0), ("Command", WIS, 1)]

    # Unticking the feat in the dialog removes its grants and spell-list entries.
    dlg._general_feats.discard("Fey Touched")
    dlg._confirm()
    s = app.combat.get_agent_stats(app.bm, aria)
    assert not [g for g in s.granted_spells if g.source == "feat:Fey Touched"]
    names = [sp.name for sp in app.combat.get_agent_spells(app.bm, aria) if sp.granted]
    assert "Command" not in names and "Misty Step" not in names, names
    print("✅ test_dialog_picks_ok_and_save_round_trip passed")


def main():
    test_pick_lists()
    test_sync_adds_keeps_and_removes()
    test_high_elf_and_fey_touched_misty_step()
    test_free_cast_then_slot_then_rest()
    test_cast_uses_the_feat_ability()
    test_dialog_picks_ok_and_save_round_trip()
    print("All Fey/Shadow Touched tests passed.")


if __name__ == "__main__":
    main()
