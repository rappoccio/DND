#!/usr/bin/env python3
"""The Staircase editor: step 3 of plans/archive/STAIRCASES_PLAN.md.

A headless App on a three-floor dungeon (B at z=-1, M at z=0, U at z=+1):

  · the terrain editor's Staircase tool places end A; Floor + / Floor - in the sidebar
    moves the editor to the other floor, a click there places end B, and the view comes
    back to end A's floor. Esc, Enter or undo gives up end B and comes back too (that Esc
    doesn't close the editor), and a right-click there does nothing;
  · the editor opened later on the floor above or below offers to finish a staircase left
    unfinished (two-phase, D6); end B on any other floor is refused;
  · selecting an end and pressing Delete removes the staircase with both its ends;
  · move, rename, relabel and delete are each undone by Ctrl+Z; a deleted or undone number
    is the next one handed out, and renaming to a number changes the number on the map;
  · the sidebar works while the editor is open: a button saves and closes the editor, then
    acts; the directions are large, wrap to the map view, and [Tab] hides them;
  · Shift+click places a second staircase on a landing that already has one (D2), and a
    plain click there cycles the selection between them;
  · the editor's close writes the manifest; the rename prompt sits above the editor;
  · the Staircases… list shows every staircase, and goes to, renames, relabels and
    deletes them, writing the manifest each time.
"""

import os
import sys
import tempfile

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(_ROOT, "gui"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pygame
import rpg_battle_map as rpg

from main import App
from dungeon import Dungeon, MapPage
from menus import dm

CELL = 30
COLS, ROWS = 10, 8
GRID = {"cell_px": CELL, "anchor": [0, 0], "square_ft": 5}
PAGES = (("B", -1), ("M", 0), ("U", 1))


def _png(tmp, name):
    surf = pygame.Surface((COLS * CELL, ROWS * CELL))
    surf.fill((200, 195, 185))
    for x in range(0, COLS * CELL + 1, CELL):                # grid lines for analyze_grid
        pygame.draw.line(surf, (60, 60, 60), (x, 0), (x, ROWS * CELL), 1)
    for y in range(0, ROWS * CELL + 1, CELL):
        pygame.draw.line(surf, (60, 60, 60), (0, y), (COLS * CELL, y), 1)
    path = os.path.join(tmp, name)
    pygame.image.save(surf, path)
    return path


def _dungeon(tmp):
    """An app on page M, with B below and U above, and the manifest on disk."""
    pages = []
    for pid, z in PAGES:
        png = _png(tmp, f"{pid}.png")
        with open(os.path.join(tmp, f"{pid}_terrain.json"), "w") as f:
            f.write('{"regions": [], "walls_enabled": false, "manual_grid": %s}'
                    % str(GRID).replace("'", '"'))
        pages.append(MapPage(pid, png, f"{pid}_agents.json", [0, 0, z], COLS, ROWS))
    app = App(pages[1].png, seed=1)
    app._dungeon_manifest_path = os.path.join(tmp, "keep.dungeon.json")
    app.dungeon = Dungeon(pages=pages, entry_page_id="M")
    app.dungeon.save(app._dungeon_manifest_path)
    app.dungeon_page = None
    assert app._switch_to_page(pages[1], force=True)
    return app


def _go(app, pid):
    assert app._switch_to_page(app.dungeon.page_by_id(pid))


def _editor(app):
    """Open the terrain editor with the Staircase tool picked."""
    app._open_terrain_editor()
    ed = app.terrain_editor
    assert ed.active
    _key(app, pygame.K_9)
    assert ed.selected_type == "Staircase"
    return ed


def _key(app, key, mod=0, unicode=""):
    """One keypress through the app's own event loop, so routing is part of the test."""
    pygame.event.post(pygame.event.Event(pygame.KEYDOWN, key=key, mod=mod,
                                         unicode=unicode, scancode=0))
    assert app._handle_events() is not False


def _type(app, text):
    for ch in text:
        _key(app, 0, unicode=ch)


def _on_disk(app):
    return Dungeon.load(app._dungeon_manifest_path)


def _ends(st):
    return [(e.page, tuple(e.cell)) for e in st.ends]


def test_two_phase_placement():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        ed = _editor(app)
        assert ed.stair_finish_id is None                   # nothing to finish yet
        ed._stair_click(rpg.Cell(2, 2))
        _key(app, pygame.K_ESCAPE)                          # leaves it unfinished…
        assert ed.active and ed.stair_b_pending is None
        _key(app, pygame.K_ESCAPE)                          # …close: the manifest is written
        assert not ed.active
        st = _on_disk(app).staircase_by_id(1)
        assert st is not None and not st.finished and _ends(st) == [("M", (2, 2))]

        _go(app, "U")
        ed = _editor(app)
        assert ed.stair_finish_id == 1                      # the editor offers to finish it
        ed._stair_click(rpg.Cell(6, 5))
        assert ed.stair_finish_id is None
        _key(app, pygame.K_ESCAPE)
        st = _on_disk(app).staircase_by_id(1)
        assert st.finished and _ends(st) == [("M", (2, 2)), ("U", (6, 5))]
    print("  ✅ end A on one floor, end B from the floor above, written on close")


def test_finish_refused_off_adjacent_floor():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        st = app.dungeon.new_staircase("B", (1, 1))         # end A on floor -1
        _go(app, "U")                                       # floor +1: two floors away
        ed = _editor(app)
        assert ed.stair_finish_id is None                   # not offered by default…
        _key(app, pygame.K_f)                               # …but [F] can still pick it
        assert ed.stair_finish_id == st.id
        ed._stair_click(rpg.Cell(3, 3))
        assert not st.finished and ed.stair_message.startswith("Refused")
        assert ed._stair_undo == []                         # a refusal leaves no undo step
        _key(app, pygame.K_f)                               # back to "new staircase"
        assert ed.stair_finish_id is None
    print("  ✅ end B two floors away is refused")


def test_delete_removes_both_ends():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        st = app.dungeon.new_staircase("M", (2, 2))
        app.dungeon.finish_staircase(st.id, "U", (6, 5))
        app._dungeon_save_manifest()
        _go(app, "U")
        ed = _editor(app)
        ed._stair_click(rpg.Cell(6, 5))                     # a click on an end selects it
        assert ed.stair_selected == (st.id, 1)
        _key(app, pygame.K_DELETE)
        assert app.dungeon.staircase_by_id(st.id) is None
        _key(app, pygame.K_ESCAPE)
        on_disk = _on_disk(app)
        assert on_disk.staircases == []
        assert app.dungeon.new_staircase("M", (0, 0)).id == st.id       # its number is free
    print("  ✅ deleting from one end removes the whole staircase")


def test_edit_and_undo():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        ed = _editor(app)
        d = app.dungeon

        ed._stair_click(rpg.Cell(2, 2))                     # place: Staircase 1
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)
        assert d.staircases == []
        ed._stair_click(rpg.Cell(2, 2))                     # the undone number comes back
        assert [st.id for st in d.staircases] == [1]

        _key(app, pygame.K_m)                               # move the selected end
        assert ed.stair_moving
        ed._stair_click(rpg.Cell(4, 3))
        assert _ends(d.staircase_by_id(1)) == [("M", (4, 3))] and not ed.stair_moving

        ed._stair_click(rpg.Cell(4, 3))                     # select it again, then rename:
        _key(app, pygame.K_n)                               # the prompt sits above the editor
        assert app.name_prompt.visible
        for _ in range(len("Staircase 1")):
            _key(app, pygame.K_BACKSPACE)
        _type(app, "Grand Stair")
        _key(app, pygame.K_RETURN)
        assert not app.name_prompt.visible and ed.active
        assert d.staircase_by_id(1).name == "Grand Stair"

        _key(app, pygame.K_l)                               # relabel; Esc cancels the prompt
        assert app.name_prompt.visible                      # and leaves the editor open
        _type(app, "K21")
        _key(app, pygame.K_ESCAPE)
        assert ed.active and d.staircase_by_id(1).label == ""
        _key(app, pygame.K_l)
        _type(app, "K21")
        _key(app, pygame.K_RETURN)
        assert d.staircase_by_id(1).label == "K21"

        _key(app, pygame.K_DELETE)
        assert d.staircases == []
        for want in ([("label", "K21")], [("label", "")], [("name", "Staircase 1")]):
            _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)
            st = d.staircase_by_id(1)
            assert st is not None and st.name in ("Grand Stair", "Staircase 1")
            for field, value in want:
                assert getattr(st, field) == value, (field, getattr(st, field), value)
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # the move
        assert _ends(d.staircase_by_id(1)) == [("M", (2, 2))]
        assert d.next_staircase_id == 2
    print("  ✅ place, move, rename, relabel and delete each undo")


def test_shared_landing():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        ed = _editor(app)
        d = app.dungeon
        ed._stair_click(rpg.Cell(4, 4))
        ed._stair_click(rpg.Cell(4, 4), place=True)         # waiting for end B: nothing new
        assert len(d.staircases) == 1 and "still needs its other floor" in ed.stair_message
        ed._cancel_end_b()
        ed._stair_click(rpg.Cell(4, 4), place=True)         # Shift+click: a second staircase
        assert [_ends(st) for st in d.staircases] == [[("M", (4, 4))]] * 2
        ed._stair_click(rpg.Cell(4, 4))                     # a plain click cycles the two
        first = ed.stair_selected
        ed._stair_click(rpg.Cell(4, 4))
        assert {first, ed.stair_selected} == {(1, 0), (2, 0)}
        ed.draw(app.screen)                                 # the HUD and the shared glyph draw
    print("  ✅ Shift+click shares a landing; a click cycles its staircases")


def test_staircases_list():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d = app.dungeon
        a = d.new_staircase("M", (2, 2), label="K21")
        d.finish_staircase(a.id, "U", (6, 5))
        b = d.new_staircase("B", (1, 1))

        dm.show_staircases_menu(app)
        rows = [o.label for o in app.prompts.live.options]
        assert rows == ["Staircase 1 (K21): M (2, 2) floor 0 ↔ U (6, 5) floor 1 ▸",
                        "Staircase 2: B (1, 1) floor -1, unfinished ▸"], rows
        app.prompts.cancel()

        assert app._staircase_goto(a.id, 1)                 # jump to end B: page U
        assert app.dungeon_page.id == "U"
        assert app._staircase_set_text(b.id, "label", "K83")
        assert app._staircase_set_text(a.id, "name", "  ")  # blank: back to the default
        assert app._staircase_set_text(a.id, "name", "Staircase 2")     # taken: they swap
        assert (a.id, a.name, b.id, b.name) == (2, "Staircase 2", 1, "Staircase 1")
        assert app._staircase_delete(a.id)
        on_disk = _on_disk(app)
        assert [st.id for st in on_disk.staircases] == [b.id]
        assert on_disk.staircase_by_id(b.id).label == "K83"

        app.combat_active = True                            # a page change is refused (D3)
        assert not app._staircase_goto(b.id, 0)
        assert app.dungeon_page.id == "U"
    print("  ✅ the Staircases… list shows, goes to, relabels and deletes, and saves")


def test_without_a_dungeon():
    with tempfile.TemporaryDirectory() as tmp:
        app = App(_png(tmp, "solo.png"), seed=1)
        ed = _editor(app)
        ed._stair_click(rpg.Cell(1, 1))
        assert "need a dungeon" in ed.stair_message
        ed.draw(app.screen)
        _key(app, pygame.K_ESCAPE)
        assert not ed.active
    print("  ✅ without a dungeon the tool says so and places nothing")


def _drag(ed, a, b):
    """Press on cell ``a``, move to and release on cell ``b`` (an editor at zoom 1)."""
    v, h = ed.bm.v_line_positions, ed.bm.h_line_positions
    pa = (v[a[0]] + CELL // 2, h[a[1]] + CELL // 2)
    pb = (v[b[0]] + CELL // 2, h[b[1]] + CELL // 2)
    pygame.key.set_mods(pygame.KMOD_CTRL)      # Ctrl+drag authors; a plain drag pans
    try:
        ed.handle(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1, pos=pa))
        ed.handle(pygame.event.Event(pygame.MOUSEMOTION, pos=pb, rel=(0, 0), buttons=(1, 0, 0)))
        ed.handle(pygame.event.Event(pygame.MOUSEBUTTONUP, button=1, pos=pb))
    finally:
        pygame.key.set_mods(0)


def test_drag_moves_an_end():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d = app.dungeon
        st = d.new_staircase("M", (2, 2))
        d.finish_staircase(st.id, "U", (6, 5))
        ed = _editor(app)
        _drag(ed, (2, 2), (5, 4))
        assert _ends(st) == [("M", (5, 4)), ("U", (6, 5))]
        assert ed.stair_selected == (st.id, 0) and ed.portal_drag is None
        _drag(ed, (5, 4), (5, 4))                           # a release in place is a click:
        assert _ends(st) == [("M", (5, 4)), ("U", (6, 5))]  # it selects, moves nothing
        _drag(ed, (7, 7), (1, 1))                           # a drag from an empty cell places
        assert len(d.staircases) == 2 and _ends(d.staircases[1]) == [("M", (7, 7))]
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # undo the placement…
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # …then the drag
        assert _ends(d.staircase_by_id(st.id)) == [("M", (2, 2)), ("U", (6, 5))]
        _drag(ed, (2, 2), (3, 3))
        _key(app, pygame.K_ESCAPE)
        assert _ends(_on_disk(app).staircase_by_id(st.id)) == [("M", (3, 3)), ("U", (6, 5))]
    print("  ✅ dragging an end moves it, undoes, and is written on close")


def _right_click(ed, cell):
    v, h = ed.bm.v_line_positions, ed.bm.h_line_positions
    pos = (v[cell[0]] + CELL // 2, h[cell[1]] + CELL // 2)
    ed.handle(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=3, pos=pos))


def test_right_click_link_unlink_goto():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d = app.dungeon
        below = d.new_staircase("B", (1, 1), label="K20")
        above = d.new_staircase("U", (6, 5))
        far = d.new_staircase("M", (8, 1))                  # same floor: never offered
        ed = _editor(app)
        ed.stair_finish_id = None                           # [F] to "new", not finish 2
        ed._stair_click(rpg.Cell(2, 2))                     # end A of Staircase 4 on M
        mine = d.staircase_by_id(4)

        _right_click(ed, (2, 2))                            # the menu: floor below first
        rows = [o.label for o in app.prompts.live.options]
        assert rows == ["Link to Staircase 1, floor -1 (1, 1) — K20",
                        "Link to Staircase 2, floor 1 (6, 5)"], rows
        assert ed.stair_selected == (4, 0)
        assert app.prompts.choose_label("Link to Staircase 2, floor 1 (6, 5)").ok
        assert _ends(mine) == [("M", (2, 2)), ("U", (6, 5))]
        assert d.staircase_by_id(above.id) is None and d.staircase_by_id(far.id)

        _right_click(ed, (2, 2))                            # now finished: go to / unlink
        rows = [o.label for o in app.prompts.live.options]
        assert rows == ["Go to its other floor (floor 1 (6, 5))",
                        "Unlink from floor 1 (6, 5)"], rows
        assert app.prompts.choose_label("Unlink from floor 1 (6, 5)").ok
        assert _ends(mine) == [("M", (2, 2))]
        split = d.staircase_by_id(2)                        # the merged-away number again
        assert _ends(split) == [("U", (6, 5))]
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # undo the unlink…
        assert _ends(d.staircase_by_id(4)) == [("M", (2, 2)), ("U", (6, 5))]
        assert d.staircase_by_id(2) is None

        _right_click(ed, (5, 5))                            # an empty cell: just deselects
        assert ed.stair_selected is None and app.prompts.live is None

        _right_click(ed, (2, 2))                            # go to: the editor reopens on U
        assert app.prompts.choose_label("Go to its other floor (floor 1 (6, 5))").ok
        assert app.dungeon_page.id == "U"
        ed = app.terrain_editor
        assert ed.active and ed.selected_type == "Staircase"
        assert ed.stair_selected == (4, 1)
        _key(app, pygame.K_ESCAPE)
        on_disk = _on_disk(app)
        assert _ends(on_disk.staircase_by_id(4)) == [("M", (2, 2)), ("U", (6, 5))]
        assert on_disk.staircase_by_id(2) is None and on_disk.staircase_by_id(below.id)
    print("  ✅ right-click an end: link up / down, unlink, undo, go to the other end")


def _click(app, ed, cell, button=1):
    """A click on ``cell`` through the app's event loop (an editor at zoom 1)."""
    ed.draw(app.screen)                                     # sets the viewport
    v, h = ed.bm.v_line_positions, ed.bm.h_line_positions
    pos = (v[cell[0]] + CELL // 2, h[cell[1]] + CELL // 2)
    pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=button, pos=pos))
    pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONUP, button=button, pos=pos))
    assert app._handle_events() is not False


def _nav(app, key):
    """Click a Floor-block button in the sidebar, as drawn."""
    app._draw_panel()
    pos = app._dungeon_nav_rects[key].center
    pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1, pos=pos))
    pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONUP, button=1, pos=pos))
    assert app._handle_events() is not False


def test_end_b_through_the_floor_buttons():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d, ed = app.dungeon, _editor(app)
        ed.draw(app.screen)
        ed.zoom_by(1.5, center=(0, 0))
        view = (ed.view_zoom, list(ed.view_pan))
        ed._stair_click(rpg.Cell(5, 4))                     # end A on M
        assert ed.stair_b_pending == 1
        ed._stair_click(rpg.Cell(7, 7))                     # still on M: nothing placed
        assert len(d.staircases) == 1 and not d.staircases[0].finished

        _nav(app, "floor_up")                               # the editor comes along to U
        assert app.dungeon_page.id == "U" and ed.active and ed.page_id == "U"
        assert ed.selected_type == "Staircase" and ed.stair_b_pending == 1
        assert "click its square on this floor" in ed._stair_hud_lines()[0][0]
        assert not any("end A" in t or "end B" in t for t, _, _ in ed._stair_hud_lines())
        ed.reset_view()
        _click(app, ed, (3, 3))                             # end B, and back to M
        assert _ends(d.staircase_by_id(1)) == [("M", (5, 4)), ("U", (3, 3))]
        assert app.dungeon_page.id == "M" and ed.active and ed.page_id == "M"
        assert ed.stair_b_pending is None and ed.stair_selected == (1, 0)
        assert (ed.view_zoom, list(ed.view_pan)) == view    # the view it was left at
        assert _ends(_on_disk(app).staircase_by_id(1)) == [("M", (5, 4)), ("U", (3, 3))]

        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # undo still reaches end B
        assert _ends(d.staircase_by_id(1)) == [("M", (5, 4))]
        ed.draw(app.screen)
    print("  ✅ end A, Floor +, end B: one visit, and the view returns to end A's floor")


def test_giving_up_end_b():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d, ed = app.dungeon, _editor(app)
        ed._stair_click(rpg.Cell(2, 2))
        _nav(app, "floor_down")
        _click(app, ed, (4, 4), button=3)                   # a right-click does nothing
        assert app.dungeon_page.id == "B" and ed.stair_b_pending == 1
        for key in (pygame.K_ESCAPE, pygame.K_RETURN):      # either: unfinished, and back
            _key(app, key)
            assert app.dungeon_page.id == "M" and ed.active and ed.stair_b_pending is None
            assert not d.staircase_by_id(1).finished and ed.stair_selected == (1, 0)
            _key(app, pygame.K_b)                           # [B] takes it up again
            assert ed.stair_b_pending == 1
            _nav(app, "floor_down")
        _key(app, pygame.K_ESCAPE)
        _key(app, pygame.K_b)
        _nav(app, "floor_up")
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # undo end A: gone, and back
        assert app.dungeon_page.id == "M" and d.staircases == []

        _go(app, "B")                                       # from the bottom floor…
        ed = _editor(app)
        ed._stair_click(rpg.Cell(1, 1))
        _nav(app, "floor_up")
        _nav(app, "floor_up")                               # …two floors up is refused
        assert app.dungeon_page.id == "U"
        ed._stair_click(rpg.Cell(3, 3))
        assert ed.stair_message.startswith("Refused") and ed.stair_b_pending == 1
        _nav(app, "floor_down")
        ed._stair_click(rpg.Cell(3, 3))
        assert _ends(d.staircase_by_id(1)) == [("B", (1, 1)), ("M", (3, 3))]
        assert app.dungeon_page.id == "B"
    print("  ✅ Esc, Enter and undo give up end B and go back; a floor too far is refused")


def test_sidebar_while_editing():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        app.confirm_overwrites = True                       # as in the real app
        ed = _editor(app)
        _key(app, pygame.K_3)
        ed.terrain_regions.append({"type": "Water", "x": 0, "y": 0,
                                   "width": CELL, "height": CELL})
        _nav(app, "floor_up")                               # saved without asking
        assert app.prompts.live is None and app.dungeon_page.id == "U"
        assert ed.active and ed.selected_type == "Water" and ed.terrain_regions == []
        with open(os.path.join(tmp, "M_terrain.json")) as fh:
            assert '"Water"' in fh.read()

        app._draw_panel()
        empty = (app._panel_x() + 2, 2)                     # bare panel: nothing happens
        pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1, pos=empty))
        app._handle_events()
        assert ed.active
        pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1,
                                             pos=app.btn_dungeon.rect.center))
        app._handle_events()                                # a button: close, then its menu
        assert not ed.active and app.prompts.live is not None
        assert "Floors…" in [o.label for o in app.prompts.live.options]
    print("  ✅ the sidebar works while editing: floors keep the editor, buttons close it")


def test_rename_changes_the_number():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d = app.dungeon
        a, b = d.new_staircase("M", (2, 2)), d.new_staircase("M", (4, 4))
        ed = _editor(app)
        ed._stair_click(rpg.Cell(4, 4))
        _key(app, pygame.K_n)
        _key(app, pygame.K_BACKSPACE)
        _type(app, "1")                                     # "Staircase 2" → "Staircase 1"
        _key(app, pygame.K_RETURN)
        assert (b.id, b.name, a.id, a.name) == (1, "Staircase 1", 2, "Staircase 2")
        assert ed.stair_selected == (1, 0) and ed._selected_stair()[0] is b
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)
        assert _ends(d.staircase_by_id(1)) == [("M", (2, 2))]
    print("  ✅ renaming to a taken number swaps the two, and undoes")


def test_directions_are_large_and_wrap():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        ed = _editor(app)
        ed.draw(app.screen)
        assert ed.font_hud.get_height() > ed.font_sm.get_height()
        text = "[F] new / finish  [B] place on its other floor  [M] move  [N] rename / number"
        lines = ed._hud_wrap(text, 200)
        assert len(lines) > 1 and " ".join(lines) == text
        assert all(ed.font_hud.size(ln)[0] <= 200 for ln in lines)
        _key(app, pygame.K_TAB)
        assert not ed.show_help
        for k in (pygame.K_1, pygame.K_5, pygame.K_6, pygame.K_7, pygame.K_8, pygame.K_9):
            _key(app, k)
            ed.draw(app.screen)
        _key(app, pygame.K_TAB)
        assert ed.show_help
    print("  ✅ the directions are larger, wrap, and [Tab] hides them")


def main():
    pygame.init()
    tests = [test_two_phase_placement, test_finish_refused_off_adjacent_floor,
             test_delete_removes_both_ends, test_edit_and_undo, test_shared_landing,
             test_staircases_list, test_without_a_dungeon, test_drag_moves_an_end,
             test_right_click_link_unlink_goto, test_end_b_through_the_floor_buttons,
             test_giving_up_end_b, test_sidebar_while_editing,
             test_rename_changes_the_number, test_directions_are_large_and_wrap]
    failed = 0
    for t in tests:
        try:
            t()
        except Exception as e:                               # noqa: BLE001
            failed += 1
            import traceback
            traceback.print_exc()
            print(f"  ❌ {t.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
