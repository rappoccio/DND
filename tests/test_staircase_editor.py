#!/usr/bin/env python3
"""The Staircase editor: step 3 of plans/archive/STAIRCASES_PLAN.md.

A headless App on a three-floor dungeon (B at z=-1, M at z=0, U at z=+1):

  · the terrain editor's Staircase tool places end A on one floor, and the editor opened
    on the floor above or below offers to finish it there (two-phase, D6); end B on any
    other floor is refused;
  · selecting an end and pressing Delete removes the staircase with both its ends;
  · move, rename, relabel and delete are each undone by Ctrl+Z, and an id handed out and
    undone is not handed out again;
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


def _editor(app, faded=False):
    """Open the terrain editor with the Staircase tool picked. The other floor is faded
    in by default (DUNGEON_WIZARD D23); unless ``faded``, [Tab] turns it off, so a click
    places one end per visit as these tests were written for."""
    app._open_terrain_editor()
    ed = app.terrain_editor
    assert ed.active
    _key(app, pygame.K_9)
    assert ed.selected_type == "Staircase"
    if not faded:
        for _ in range(3):
            if ed._ghost_init and ed.stair_ghost_dir is None:
                break
            _key(app, pygame.K_TAB)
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
        _key(app, pygame.K_ESCAPE)                          # close: the manifest is written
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
        assert on_disk.staircases == [] and on_disk.next_staircase_id == st.id + 1
        assert app.dungeon.new_staircase("M", (0, 0)).id == st.id + 1   # never reused
    print("  ✅ deleting from one end removes the whole staircase")


def test_edit_and_undo():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        ed = _editor(app)
        d = app.dungeon

        ed._stair_click(rpg.Cell(2, 2))                     # place: Staircase 1
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)
        assert d.staircases == []
        ed._stair_click(rpg.Cell(2, 2))                     # the undone id is not reused
        assert [st.id for st in d.staircases] == [2]

        _key(app, pygame.K_m)                               # move the selected end
        assert ed.stair_moving
        ed._stair_click(rpg.Cell(4, 3))
        assert _ends(d.staircase_by_id(2)) == [("M", (4, 3))] and not ed.stair_moving

        ed._stair_click(rpg.Cell(4, 3))                     # select it again, then rename:
        _key(app, pygame.K_n)                               # the prompt sits above the editor
        assert app.name_prompt.visible
        for _ in range(len("Staircase 2")):
            _key(app, pygame.K_BACKSPACE)
        _type(app, "Grand Stair")
        _key(app, pygame.K_RETURN)
        assert not app.name_prompt.visible and ed.active
        assert d.staircase_by_id(2).name == "Grand Stair"

        _key(app, pygame.K_l)                               # relabel; Esc cancels the prompt
        assert app.name_prompt.visible                      # and leaves the editor open
        _type(app, "K21")
        _key(app, pygame.K_ESCAPE)
        assert ed.active and d.staircase_by_id(2).label == ""
        _key(app, pygame.K_l)
        _type(app, "K21")
        _key(app, pygame.K_RETURN)
        assert d.staircase_by_id(2).label == "K21"

        _key(app, pygame.K_DELETE)
        assert d.staircases == []
        for want in ([("label", "K21")], [("label", "")], [("name", "Staircase 2")]):
            _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)
            st = d.staircase_by_id(2)
            assert st is not None and st.name in ("Grand Stair", "Staircase 2")
            for field, value in want:
                assert getattr(st, field) == value, (field, getattr(st, field), value)
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # the move
        assert _ends(d.staircase_by_id(2)) == [("M", (2, 2))]
        assert d.next_staircase_id == 3
    print("  ✅ place, move, rename, relabel and delete each undo; ids are not reused")


def test_shared_landing():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        ed = _editor(app)
        d = app.dungeon
        ed._stair_click(rpg.Cell(4, 4))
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
        assert rows == ["Go to linked end (floor 1 (6, 5))",
                        "Unlink from floor 1 (6, 5)"], rows
        assert app.prompts.choose_label("Unlink from floor 1 (6, 5)").ok
        assert _ends(mine) == [("M", (2, 2))]
        split = d.staircase_by_id(5)
        assert _ends(split) == [("U", (6, 5))]
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # undo the unlink…
        assert _ends(d.staircase_by_id(4)) == [("M", (2, 2)), ("U", (6, 5))]
        assert d.staircase_by_id(5) is None

        _right_click(ed, (5, 5))                            # an empty cell: just deselects
        assert ed.stair_selected is None and app.prompts.live is None

        _right_click(ed, (2, 2))                            # go to: the editor reopens on U
        assert app.prompts.choose_label("Go to linked end (floor 1 (6, 5))").ok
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


def test_both_ends_in_one_visit():
    """W9 (D23): the other floor faded in; end A here, end B on the faded floor."""
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d = app.dungeon
        d.page_by_id("U").origin = [2, 1, 1]                # U sits 2 east, 1 south of M
        ed = _editor(app, faded=True)
        ed.draw(app.screen)
        assert ed.stair_ghost_dir == -1                     # the floor below, by default
        assert [g.page_id for g in ed.stair_ghosts] == ["B"]
        _key(app, pygame.K_TAB)                             # Tab: the floor above
        assert ed.stair_ghost_dir == 1
        assert [g.page_id for g in ed.stair_ghosts] == ["U"]

        _click(app, ed, (5, 4))                             # end A on M arms end B
        st = d.staircase_by_id(1)
        assert _ends(st) == [("M", (5, 4))] and ed.stair_b_pending == 1
        _click(app, ed, (1, 5))                             # off U's map: refused, still armed
        assert not st.finished and ed.stair_b_pending == 1
        assert ed.stair_message.startswith("No map of floor 1"), ed.stair_message
        _click(app, ed, (5, 4))                             # U's own cell (3, 3)
        assert _ends(st) == [("M", (5, 4)), ("U", (3, 3))] and ed.stair_b_pending is None
        ed.draw(app.screen)                                 # the faded floor's end draws

        _click(app, ed, (1, 6))                             # another; right-click drops B
        assert ed.stair_b_pending == 2
        _click(app, ed, (1, 6), button=3)
        assert ed.stair_b_pending is None and not d.staircase_by_id(2).finished
        _click(app, ed, (1, 6))                             # select it, [B] arms end B again
        assert ed.stair_selected == (2, 0)
        _key(app, pygame.K_b)
        assert ed.stair_b_pending == 2
        _click(app, ed, (9, 7))
        assert _ends(d.staircase_by_id(2)) == [("M", (1, 6)), ("U", (7, 6))]
        _key(app, pygame.K_z, mod=pygame.KMOD_CTRL)         # undo takes end B back off
        assert _ends(d.staircase_by_id(2)) == [("M", (1, 6))]

        _key(app, pygame.K_TAB)                             # off: a click places one end only
        assert ed.stair_ghost_dir is None and ed.stair_ghosts == []
        _click(app, ed, (8, 1))
        assert ed.stair_b_pending is None and not d.staircase_by_id(3).finished

        _key(app, pygame.K_ESCAPE)                          # close writes the manifest
        on_disk = _on_disk(app)
        assert _ends(on_disk.staircase_by_id(1)) == [("M", (5, 4)), ("U", (3, 3))]
    print("  ✅ the other floor faded in: both ends placed in one editor visit")


def test_faded_floor_follows_the_offered_finish():
    with tempfile.TemporaryDirectory() as tmp:
        app = _dungeon(tmp)
        d = app.dungeon
        st = d.new_staircase("U", (6, 5))                   # end A one floor up
        ed = _editor(app, faded=True)
        ed.draw(app.screen)
        assert ed.stair_finish_id == st.id and ed.stair_ghost_dir == 1
        _click(app, ed, (2, 2))                             # finishing here, as before
        assert _ends(st) == [("U", (6, 5)), ("M", (2, 2))] and ed.stair_b_pending is None
        _key(app, pygame.K_ESCAPE)

        _go(app, "U")                                       # top floor: only below to show
        ed = _editor(app, faded=True)
        ed.draw(app.screen)
        assert ed.stair_ghost_dir == -1
        _key(app, pygame.K_TAB)                             # above doesn't exist: off
        assert ed.stair_ghost_dir is None
        _key(app, pygame.K_TAB)
        assert ed.stair_ghost_dir == -1
        _key(app, pygame.K_ESCAPE)
    print("  ✅ the faded floor defaults to the offered staircase's floor; Tab skips gaps")


def main():
    pygame.init()
    tests = [test_two_phase_placement, test_finish_refused_off_adjacent_floor,
             test_delete_removes_both_ends, test_edit_and_undo, test_shared_landing,
             test_staircases_list, test_without_a_dungeon, test_drag_moves_an_end,
             test_right_click_link_unlink_goto, test_both_ends_in_one_visit,
             test_faded_floor_follows_the_offered_finish]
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
