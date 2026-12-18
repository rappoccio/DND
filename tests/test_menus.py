#!/usr/bin/env python3
"""`gui/menus/` — the relocated prompt builders (MULTIPLAYER_PLAN_OWED.md item 7).

This file exists because of a bug the relocation shipped: `show_agents_menu` listed its
Create PC row as `app._show_pc_class_menu`, a bound-method REFERENCE rather than a call,
so the mechanical rewrite of the call sites never touched it and clicking Agents raised
`AttributeError` while the menu was being built. All three of the relocation's oracles
were green — the panel golden, the prompt bus and the action menu — because none of them
builds a top-bar DM menu or a per-feature menu at all. A DM found it in one click.

Two checks, and between them they cover the whole class:

  · **static** — every `app._name` a `menus` module mentions must still exist on `App`.
    That catches a reference the rewrite missed, and it catches the mirror error too: a
    builder left behind calling a method that has since moved out from under it.
  · **runtime** — every builder that needs nothing but the app gets called on a real
    `App`, and its prompt must come up with every row carrying a callable. A reference
    to a missing attribute cannot survive being built.

The builders that need a resolved attack (the riders, the defender reactions) are not
callable from here; they are `test_prompts.py`'s, which drives two of them end to end.
The board's right-click menus need a token and a click position rather than a resolved
attack, so they get a test of their own below, which opens every submenu as well.

`panel.py` is drawing, not prompts, and the combat panel's golden is its oracle. The one
thing the golden cannot see is where the On Deck rows are clickable, so that gets a real
click below.
"""

import ast
import os
import sys

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pygame
import rpg_battle_map as rpg

from main import App
from constants import COL_TEXT, PANEL_W
from gui_driver import post_click
from test_combat_panel import (FOE_TEAM, _build_scene, _goto, _idx, _preserve_cwd_logs,
                               _restore_cwd_logs)
from menus import board, dm, features, panel, reactions, riders

MAP_PATH = os.path.join(_ROOT, "maps", "TestGrid12x12.png")
SEED = 20260924
MODULES = {"riders": riders, "reactions": reactions, "dm": dm, "features": features,
           "board": board, "panel": panel}


def _app():
    app = App(MAP_PATH, seed=SEED)
    cfg = rpg.AgentConfig()
    cfg.name, cfg.start_col, cfg.start_row, cfg.size, cfg.sprite_path = "Menu Probe", 5, 5, 1, ""
    app.combat.add_agent_config(app.bm, cfg)
    app.pending_configs.append(cfg)
    app.combat.apply_agent_configs(app.bm)
    app._sync_roster_tokens()
    return app


def _module_path(mod):
    return os.path.join(_ROOT, "gui", "menus", os.path.basename(mod.__file__))


def test_every_app_attribute_a_menu_names_exists():
    """The static half. `app._foo` in a menus module must name something on `App` —
    whether it is called, passed as a callback, or read as a value."""
    probe = _app()                     # an instance: `App` the class has no `bm`, `combat`, …
    missing = []
    for name, mod in MODULES.items():
        tree = ast.parse(open(_module_path(mod)).read())
        for node in ast.walk(tree):
            if (isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name)
                    and node.value.id == "app" and not hasattr(probe, node.attr)):
                missing.append(f"{name}.py:{node.lineno}  app.{node.attr}")
    assert not missing, (
        "a menus module names an App attribute that does not exist "
        "(a reference the relocation did not rewrite, or a method that moved out from "
        "under it):\n  " + "\n  ".join(sorted(set(missing))))
    print(f"✅ test_every_app_attribute_a_menu_names_exists passed "
          f"({len(MODULES)} modules)")


def _solo_builders(mod):
    """The builders whose only required argument is `app`."""
    tree = ast.parse(open(_module_path(mod)).read())
    out = []
    for n in tree.body:
        if isinstance(n, ast.FunctionDef) and not n.name.startswith("_"):
            required = len(n.args.args) - len(n.args.defaults)
            if required == 1 and n.args.args[0].arg == "app":
                out.append(getattr(mod, n.name))
    return out


def test_every_solo_builder_builds_its_prompt():
    """The runtime half, and the one that fails on the Agents bug.

    A builder may legitimately decline to open anything — Wild Shape with no uses left
    logs and returns — so an empty result is allowed. What is NOT allowed is raising, or
    opening a prompt whose rows are not callable.
    """
    built, declined = 0, 0
    for name, mod in MODULES.items():
        for fn in _solo_builders(mod):
            app = _app()
            fn(app)                       # must not raise
            p = app.prompts.live
            if p is None:
                declined += 1             # declined, with a log line — legitimate
                continue
            assert p.options, f"{name}.{fn.__name__} opened an empty prompt"
            for opt in p.options:
                assert isinstance(opt.label, str) and opt.label, \
                    f"{name}.{fn.__name__} has a row with no label"
                assert opt.on_choose is None or callable(opt.on_choose), \
                    f"{name}.{fn.__name__}: row {opt.label!r} is not callable"
            built += 1
    assert built >= 5, f"only {built} builders opened a prompt — the sweep is too thin"
    print(f"✅ test_every_solo_builder_builds_its_prompt passed "
          f"({built} prompts built, {declined} declined)")


def _assert_rows(where, p):
    assert p is not None, f"{where} opened no prompt"
    assert p.options, f"{where} opened an empty prompt"
    for opt in p.options:
        assert isinstance(opt.label, str) and opt.label, f"{where} has a row with no label"
        assert opt.on_choose is None or callable(opt.on_choose), \
            f"{where}: row {opt.label!r} is not callable"


def test_board_menus_build_with_every_submenu():
    """The right-click map menus (`board.py`), which the solo sweep cannot reach: they
    take the token and the click position. The agent menu's submenus are closures that
    capture `app` and open their own `_ask_dm`, so each one is opened too, from a
    freshly built root, which is the exact path the Agents bug would have taken.

    The probe is made a level-10 Fiend Warlock so Fiendish Resilience, the one
    conditional submenu, is on the menu. It is given spell slots so Spell Slots… is too."""
    app = _app()
    stats = app.combat.get_agent_stats(app.bm, 0)
    stats.character_class = rpg.CharacterClass.Warlock
    stats.warlock_subclass = rpg.WarlockSubclass.Fiend
    stats.char_level = 10
    stats.spell_slots_max = [0, 0, 0, 0, 2, 0, 0, 0, 0]
    stats.spell_slots_remaining = [0, 0, 0, 0, 2, 0, 0, 0, 0]
    app.combat.set_agent_stats(app.bm, 0, stats)
    pos = (100, 100)

    board.show_agent_menu(app, 0, pos)
    root = app.prompts.live
    _assert_rows("board.show_agent_menu", root)
    subs = [o.label for o in root.options if o.label.endswith("▸")
            or o.label in ("Fiendish Resilience", "Spell Slots…")]
    assert "Fiendish Resilience" in subs, "the Fiend probe did not reach its submenu"
    assert "Spell Slots…" in subs, "the caster probe did not reach Spell Slots…"
    assert len(subs) == 5, f"expected five submenus, found {subs}"
    app.prompts.cancel()

    for label in subs:
        board.show_agent_menu(app, 0, pos)
        parent = app.prompts.live
        assert app.prompts.choose_label(label).ok, f"could not choose {label!r}"
        child = app.prompts.live
        _assert_rows(f"agent menu › {label}", child)
        assert child.parent_id == parent.id, f"{label!r} did not name its parent"
        app.prompts.cancel()

    board.show_fog_menu(app, pos)
    _assert_rows("board.show_fog_menu", app.prompts.live)
    app.prompts.cancel()

    app.bm.set_agent_on_deck(0, True)
    board.show_on_deck_recall_menu(app, 0, pos)
    _assert_rows("board.show_on_deck_recall_menu", app.prompts.live)
    app.prompts.cancel()
    print(f"✅ test_board_menus_build_with_every_submenu passed ({len(subs)} submenus)")


def test_spell_slots_menu_sets_remaining():
    """Spell Slots… › Level N › count writes that level's remaining slots; Restore all
    and Expend all set every level at once. A non-caster gets no Spell Slots… row."""
    app = _app()
    pos = (100, 100)
    board.show_agent_menu(app, 0, pos)
    assert "Spell Slots…" not in [o.label for o in app.prompts.live.options], \
        "a slotless agent offered Spell Slots…"
    app.prompts.cancel()

    stats = app.combat.get_agent_stats(app.bm, 0)
    stats.spell_slots_max = [4, 3, 2, 0, 0, 0, 0, 0, 0]
    stats.spell_slots_remaining = [4, 3, 2, 0, 0, 0, 0, 0, 0]
    app.combat.set_agent_stats(app.bm, 0, stats)
    remaining = lambda: list(app.combat.get_agent_stats(app.bm, 0).spell_slots_remaining)

    def _open_slots():
        board.show_agent_menu(app, 0, pos)
        assert app.prompts.choose_label("Spell Slots…").ok
        return app.prompts.live

    slots = _open_slots()
    _assert_rows("Spell Slots…", slots)
    labels = [o.label for o in slots.options]
    assert labels == ["Level 1: 4/4 ▸", "Level 2: 3/3 ▸", "Level 3: 2/2 ▸",
                      "Restore all", "Expend all"], labels
    assert app.prompts.choose_label("Level 2: 3/3 ▸").ok
    lvl = app.prompts.live
    assert lvl.parent_id == slots.id, "the level submenu did not name its parent"
    assert [o.label for o in lvl.options] == ["0", "1", "2", "✓ 3"]
    assert app.prompts.choose_label("1").ok
    assert remaining()[:3] == [4, 1, 2], remaining()

    _open_slots()
    assert app.prompts.choose_label("Expend all").ok
    assert remaining() == [0] * 9, remaining()
    _open_slots()
    assert app.prompts.choose_label("Restore all").ok
    assert remaining()[:3] == [4, 3, 2], remaining()
    print("✅ test_spell_slots_menu_sets_remaining passed")


def test_spell_slots_menu_restores_mystic_arcanum():
    """T7.6 live check: a Warlock's Spell Slots… lists each unlocked Mystic Arcanum; its row
    toggles the one use, and Restore all / Expend all cover the arcana too."""
    app = _app()
    pos = (100, 100)
    s = app.combat.get_agent_stats(app.bm, 0)
    s.set_class_level(rpg.CharacterClass.Warlock, 13)
    grants = []
    for name, unlock in (("Mental Prison", 11), ("Finger of Death", 13), ("Befuddlement", 15)):
        g = rpg.GrantedSpell()
        g.name, g.source, g.unlock_level, g.uses = name, "arcanum", unlock, 1
        g.unlock_class = int(rpg.CharacterClass.Warlock)
        grants.append(g)
    grants[0].free_used = 1                                    # Mental Prison already cast
    s.granted_spells = grants
    s.spell_slots_remaining = list(s.spell_slots_max)
    app.combat.set_agent_stats(app.bm, 0, s)
    left = lambda n: app.combat.get_agent_stats(app.bm, 0).granted_free_left(n)

    def _open_slots():
        board.show_agent_menu(app, 0, pos)
        assert app.prompts.choose_label("Spell Slots…").ok
        return [o.label for o in app.prompts.live.options]

    labels = _open_slots()
    arc = [l for l in labels if l.startswith("Arcanum")]
    assert arc == ["Arcanum 6: Mental Prison ○ — restore",
                   "Arcanum 7: Finger of Death ● — expend"], labels   # 8th not unlocked at 13
    assert app.prompts.choose_label("Arcanum 6: Mental Prison ○ — restore").ok
    assert left("Mental Prison") == 1
    _open_slots()
    assert app.prompts.choose_label("Expend all").ok
    assert (left("Mental Prison"), left("Finger of Death")) == (0, 0)
    assert not any(app.combat.get_agent_stats(app.bm, 0).spell_slots_remaining)
    _open_slots()
    assert app.prompts.choose_label("Restore all").ok
    assert (left("Mental Prison"), left("Finger of Death")) == (1, 1)
    print("✅ test_spell_slots_menu_restores_mystic_arcanum passed")


def _as(app, cls, level, **fields):
    """Re-class the probe in place: class, level, subclass fields, then a full resource table."""
    s = app.combat.get_agent_stats(app.bm, 0)
    s.set_class_level(cls, level)
    for k, v in fields.items():
        setattr(s, k, v)
    s.initialize_class_resources(cls, level)
    app.combat.set_agent_stats(app.bm, 0, s)


def test_panel_feature_menus_build_choose_and_cancel():
    """The six prompts the combat panel's action buttons open (slice 6). They take the
    actor index and, for the popups, the click position, so the solo sweep cannot reach
    five of them. Each is built on a probe that really has the feature, and then answered
    both ways: its first row is chosen (the closures behind the rows are where the moved
    tables are read — `_DAMAGE_TYPE_NAMES` only ever inside one), and for the three
    pickers a second copy is cancelled, which runs `on_cancel`.

    Bastion of Law is also asked with no Sorcery Points left, and must open nothing."""
    pos = (100, 100)
    elements = dict(monk_subclass=rpg.MonkSubclass.WarriorOfFourElements)
    cases = [
        ("show_elemental_attunement_menu", rpg.CharacterClass.Monk, 3, elements, False, True),
        ("show_elemental_burst_menu",      rpg.CharacterClass.Monk, 3, elements, False, True),
        ("show_bend_luck_menu",    rpg.CharacterClass.Sorcerer, 6,
         dict(sorcerer_subclass=rpg.SorcererSubclass.WildMagic), True, False),
        ("show_boon_of_fate_menu", rpg.CharacterClass.Sorcerer, 20, {}, True, False),
        ("show_bastion_of_law_menu", rpg.CharacterClass.Sorcerer, 6,
         dict(sorcerer_subclass=rpg.SorcererSubclass.Clockwork), True, False),
        ("show_metamagic_transmute_menu", rpg.CharacterClass.Sorcerer, 3, {}, None, True),
    ]
    for name, cls, level, fields, takes_pos, picker in cases:
        fn = getattr(features, name)
        args = () if takes_pos is None else ((0, pos) if takes_pos else (0,))
        for answer in (("choose", "cancel") if picker else ("choose",)):
            app = _app()
            _as(app, cls, level, **fields)
            if name == "show_boon_of_fate_menu":
                s = app.combat.get_agent_stats(app.bm, 0)
                s.add_feat("Boon of Fate")
                app.combat.set_agent_stats(app.bm, 0, s)
            if takes_pos is None:
                app._current_agent_idx = lambda: 0
            fn(app, *args)
            p = app.prompts.live
            _assert_rows(f"features.{name}", p)
            if answer == "choose":
                assert app.prompts.choose_label(p.options[0].label).ok, \
                    f"features.{name}: could not choose {p.options[0].label!r}"
            else:
                assert p.on_cancel is not None, f"features.{name} is a picker with no on_cancel"
                assert app.prompts.cancel(), f"features.{name}: cancel did nothing"
                assert app.prompts.live is None

    app = _app()
    _as(app, rpg.CharacterClass.Sorcerer, 6, sorcerer_subclass=rpg.SorcererSubclass.Clockwork)
    s = app.combat.get_agent_stats(app.bm, 0)
    r = s.get_resource("Sorcery Points")
    r.current = 0
    s.resources["Sorcery Points"] = r
    app.combat.set_agent_stats(app.bm, 0, s)
    features.show_bastion_of_law_menu(app, 0, pos)
    assert app.prompts.live is None, "Bastion of Law opened a menu with no Sorcery Points"
    print(f"✅ test_panel_feature_menus_build_choose_and_cancel passed ({len(cases)} builders)")


def test_on_deck_row_deploys_its_group_on_click():
    """`panel.draw_on_deck_section` leaves one clickable rect per group of reserves, and
    `_handle_events` deploys the group whose row is clicked. The golden records what the
    section says and how tall it is, and never where its rows are, so this test clicks one.
    Two Goblins and an Ogre are held back; clicking the Goblin row must bring both Goblins
    into the order, leave the Ogre On Deck, and not take the turn away from Aria.

    Clicking the rect's own centre proves only that the rect and the click handler agree.
    A rect drawn 2,000px below its row passed that, so each rect must also sit on its label:
    inside the panel, stacked one row after another, and covering pixels in the label's
    colour on the screen."""
    app = App(MAP_PATH, seed=SEED)
    _build_scene(app, reserves=(("Goblin", 0, 11), ("Goblin", 1, 11), ("Ogre", 11, 0)))
    app._start_combat()
    app.combat.stop_recording()
    aria = _goto(app, "Aria")
    goblins = [i for i, pt in enumerate(app.bm.placed_agents) if pt.name == "Goblin"]
    ogre = _idx(app, "Ogre")
    in_order = lambda i: any(e.agent_idx == i for e in app.initiative_order)
    assert len(goblins) == 2 and not any(in_order(i) for i in goblins + [ogre]), \
        "the reserves should start outside the initiative order"

    app._draw_combat_panel()
    rows = [name for _r, name in app.on_deck_item_rects]
    assert rows == ["Goblin", "Ogre"], f"On Deck rows are {rows}"
    px, screen = app._panel_x(), app.screen
    rects = [r for r, _name in app.on_deck_item_rects]
    for r, nxt in zip(rects, rects[1:]):
        assert nxt.top == r.bottom, f"On Deck rows do not stack: {r} then {nxt}"
    for r, name in app.on_deck_item_rects:
        assert px <= r.left and r.right <= px + PANEL_W and screen.get_rect().contains(r), \
            f"the {name} row's rect {r} is not inside the panel"
        inked = sum(1 for x in range(r.left, r.right) for y in range(r.top, r.bottom)
                    if tuple(screen.get_at((x, y)))[:3] == COL_TEXT)
        assert inked, f"the {name} row's rect {r} covers none of its label's pixels"
    post_click(app, app.on_deck_item_rects[0][0].center)

    assert all(not app.bm.is_agent_on_deck(i) and in_order(i) for i in goblins), \
        "clicking the Goblin row did not deploy both Goblins"
    assert app.bm.is_agent_on_deck(ogre) and not in_order(ogre), \
        "clicking the Goblin row deployed the Ogre too"
    assert app._current_agent_idx() == aria, "deploying took the turn away from Aria"
    app._draw_combat_panel()
    rows = [name for _r, name in app.on_deck_item_rects]
    assert rows == ["Ogre"], f"after the deploy, On Deck rows are {rows}"
    print("✅ test_on_deck_row_deploys_its_group_on_click passed")


def test_clear_mob_frees_a_downed_foes_square():
    """In combat, right-clicking a downed foe offers Clear mob, and clearing it tombstones
    the body so a PC can take its square. Skarn (a foe next to Aria) is dropped to 0 HP but
    left dying, the case that still blocks. A downed PC gets no such menu, and clearing
    a creature off its turn leaves the current actor's turn alone."""
    from helpers import can_place_agent
    app = App(MAP_PATH, seed=SEED)
    _build_scene(app)
    app._start_combat()
    app.combat.stop_recording()
    aria = _goto(app, "Aria")
    skarn, brannor = _idx(app, "Skarn"), _idx(app, "Brannor")
    for i in (skarn, brannor):
        s = app.combat.get_agent_stats(app.bm, i)
        s.hp_cur = 0
        app.combat.set_agent_stats(app.bm, i, s)
    cell = rpg.Cell(4, 3)
    assert not can_place_agent(app.bm, cell, 1), "a dying Skarn should still block his square"

    def _right_click(idx):
        app.prompts.cancel()
        pt = app.bm.placed_agents[idx]
        sx, sy = app._cell_to_screen(pt.origin.col, pt.origin.row)
        half = int(app.bm.cell_pixel_size * app.map_scale) // 2
        post_click(app, (sx + half, sy + half), button=3)
        return app.prompts.live

    p = _right_click(brannor)
    assert p is None or not any(o.label.startswith("Clear mob") for o in p.options), \
        "a downed PC was offered Clear mob"
    p = _right_click(skarn)
    assert p is not None, "right-clicking the downed Skarn opened no menu"
    _assert_rows("board.show_clear_mob_menu", p)
    assert app.prompts.choose_label("Clear mob 'Skarn'").ok, "could not choose Clear mob"
    assert app.bm.is_agent_removed_from_play(skarn), "Clear mob did not tombstone Skarn"
    assert can_place_agent(app.bm, cell, 1), "Skarn's square is still blocked after the clear"
    assert app._current_agent_idx() == aria, "clearing Skarn took the turn away from Aria"
    print("✅ test_clear_mob_frees_a_downed_foes_square passed")


def test_remove_downed_mobs_out_of_combat():
    """Out of combat the DM can delete a downed mob. A corpse, which `_agent_at` skips, is
    reachable by right-click → Remove and by left-click + Delete, and a mob at 0 HP that
    isn't a corpse gets the same row on its agent menu. A PC's corpse is offered neither,
    and removing a mob leaves the agents after it intact."""
    app = App(MAP_PATH, seed=SEED)
    _build_scene(app)
    assert not app.combat_active

    def _down(name, dead=True):
        idx = _idx(app, name)
        s = app.combat.get_agent_stats(app.bm, idx)
        s.hp_cur = 0
        app.combat.set_agent_stats(app.bm, idx, s)
        c = app.combat.get_agent_conditions(app.bm, idx)
        c.dead = dead
        app.combat.set_agent_conditions(app.bm, idx, c)
        return idx

    def _click(idx, button):
        app.prompts.cancel()
        pt = app.bm.placed_agents[idx]
        sx, sy = app._cell_to_screen(pt.origin.col, pt.origin.row)
        half = int(app.bm.cell_pixel_size * app.map_scale) // 2
        post_click(app, (sx + half, sy + half), button=button)
        return app.prompts.live

    def _names():
        return [pt.name for pt in app.bm.placed_agents]

    # A corpse: right-click offers Remove, and the agents after it keep their identity.
    skarn = _down("Skarn")
    p = _click(skarn, 3)
    _assert_rows("board.show_remove_mob_menu", p)
    assert app.prompts.choose_label("Remove 'Skarn'").ok, "could not choose Remove"
    assert _names() == ["Aria", "Brannor", "Cyra"], _names()

    # A corpse: left-click selects it (without starting a drag), and Delete removes it.
    app.bm.set_agent_faction(_idx(app, "Cyra"), FOE_TEAM)
    cyra = _down("Cyra")
    _click(cyra, 1)
    assert app.selected_idx == cyra, "left-clicking the corpse did not select it"
    assert app.drag_idx == -1, "left-clicking the corpse started a drag"
    pygame.event.post(pygame.event.Event(pygame.KEYDOWN, key=pygame.K_DELETE, mod=0, unicode=""))
    app._handle_events()
    assert _names() == ["Aria", "Brannor"], _names()
    assert app.selected_idx == -1, "the selection outlived the deleted corpse"

    # A PC's corpse can't be selected or offered Remove.
    brannor = _down("Brannor")
    p = _click(brannor, 3)
    assert p is None or not any(o.label.startswith("Remove") for o in p.options), \
        "a PC's corpse was offered Remove"
    app.prompts.cancel()
    _click(brannor, 1)
    assert app.selected_idx == -1, "a PC's corpse was selected"

    # A mob at 0 HP that isn't a corpse: the row is on its agent menu.
    app.bm.set_agent_faction(_idx(app, "Aria"), FOE_TEAM)
    aria = _down("Aria", dead=False)
    p = _click(aria, 3)
    assert any(o.label == "Remove 'Aria'" for o in p.options), "no Remove row on the agent menu"
    assert app.prompts.choose_label("Remove 'Aria'").ok, "could not choose Remove"
    assert _names() == ["Brannor"], _names()
    print("✅ test_remove_downed_mobs_out_of_combat passed")


def test_conditions_menu_toggles():
    """Conditions ▸ toggles a 5e condition with a ✓ and reopens itself; Stunned brings
    Incapacitated with it and takes it away again; Exhaustion sets a level. In combat a
    right-click on a creature in the fight opens the same menu directly."""
    app = _app()
    pos = (100, 100)
    cond = lambda: app.combat.get_agent_conditions(app.bm, 0)

    board.show_agent_menu(app, 0, pos)
    assert app.prompts.choose_label("Conditions ▸").ok, "no Conditions ▸ row"
    menu = app.prompts.live
    _assert_rows("Conditions ▸", menu)
    labels = [o.label for o in menu.options]
    assert labels[:len(board.DM_CONDITIONS)] == [lb for lb, _ in board.DM_CONDITIONS], labels
    assert labels[-1] == "Exhaustion: 0 ▸", labels

    assert app.prompts.choose_label("Prone").ok
    assert cond().prone, "Prone did not toggle on"
    assert "✓ Prone" in [o.label for o in app.prompts.live.options], "menu did not reopen ✓"
    assert app.prompts.choose_label("✓ Prone").ok
    assert not cond().prone, "Prone did not toggle off"

    assert app.prompts.choose_label("Stunned").ok
    assert cond().stunned and cond().incapacitated, "Stunned should bring Incapacitated"
    assert app.prompts.choose_label("✓ Stunned").ok
    assert not cond().stunned and not cond().incapacitated, "Incapacitated outlived Stunned"

    assert app.prompts.choose_label("Unconscious").ok
    assert cond().unconscious and cond().prone and cond().incapacitated
    assert app.prompts.choose_label("✓ Unconscious").ok
    assert cond().prone and not cond().incapacitated, "waking should leave it Prone only"

    assert app.prompts.choose_label("Exhaustion: 0 ▸").ok
    assert app.prompts.choose_label("2").ok
    assert cond().exhaustion_level == 2, cond().exhaustion_level
    assert "Exhaustion: 2 ▸" in [o.label for o in app.prompts.live.options]
    app.prompts.cancel()

    # In combat, a right-click on a live creature opens the conditions menu.
    app = App(MAP_PATH, seed=SEED)
    _build_scene(app)
    app._start_combat()
    app.combat.stop_recording()
    _goto(app, "Aria")
    skarn = _idx(app, "Skarn")
    app.prompts.cancel()
    pt = app.bm.placed_agents[skarn]
    sx, sy = app._cell_to_screen(pt.origin.col, pt.origin.row)
    half = int(app.bm.cell_pixel_size * app.map_scale) // 2
    post_click(app, (sx + half, sy + half), button=3)
    p = app.prompts.live
    assert p is not None and "Invisible" in [o.label for o in p.options], \
        "right-clicking Skarn in combat did not open the conditions menu"
    assert app.prompts.choose_label("Invisible").ok
    assert app.combat.get_agent_conditions(app.bm, skarn).invisible
    app.prompts.cancel()
    print("✅ test_conditions_menu_toggles passed")


def test_the_seam_did_not_move():
    """`_ask_actor` and `_ask_dm` stay on `App`: they hold the owner defaulting and the
    anchor, which is where authorization lives. Every relocated builder reaches them
    through `app`, and none of them re-implements one."""
    for meth in ("_ask_actor", "_ask_dm"):
        assert callable(getattr(App, meth, None)), f"App.{meth} has moved"
    for name, mod in MODULES.items():
        src = open(_module_path(mod)).read()
        tree = ast.parse(src)
        for n in ast.walk(tree):
            assert not (isinstance(n, ast.FunctionDef) and n.name in ("ask_actor", "ask_dm")), \
                f"{name}.py defines its own {n.name} — the seam must stay in main.py"
        assert "prompts.ask(" not in src, \
            f"{name}.py calls the bus directly instead of going through the seam"
    print("✅ test_the_seam_did_not_move passed")


def main():
    tests = [test_every_app_attribute_a_menu_names_exists,
             test_every_solo_builder_builds_its_prompt,
             test_board_menus_build_with_every_submenu,
             test_spell_slots_menu_sets_remaining,
             test_spell_slots_menu_restores_mystic_arcanum,
             test_conditions_menu_toggles,
             test_panel_feature_menus_build_choose_and_cancel,
             test_on_deck_row_deploys_its_group_on_click,
             test_clear_mob_frees_a_downed_foes_square,
             test_remove_downed_mobs_out_of_combat,
             test_the_seam_did_not_move]
    failed = 0
    for t in tests:
        try:
            t()
        except AssertionError as e:
            failed += 1
            print(f"❌ {t.__name__}: {e}")
    if failed:
        print(f"\n❌ test_menus: {failed}/{len(tests)} failed")
        return 1
    print(f"\n✅ test_menus: {len(tests)}/{len(tests)} passed")
    return 0


if __name__ == "__main__":
    # The On Deck test calls `_start_combat`, which truncates replay_log.txt and
    # combat_log.txt in the cwd (gui/, per the runner). Those are the live session's
    # logs, so they get the same courtesy test_combat_panel.py extends.
    _saved = _preserve_cwd_logs()
    try:
        rc = main()
    finally:
        _restore_cwd_logs(_saved)
    sys.exit(rc)
