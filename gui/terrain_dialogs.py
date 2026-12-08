# ─────────────────────────────────────────────────────────────────────────────
#  terrain_dialogs.py  –  Terrain editing dialogs
# ─────────────────────────────────────────────────────────────────────────────

import math
import pygame
import rpg_battle_map as rpg
from constants import *
from widgets import Button
from helpers import edge_key, edge_from_key, border_link_target, border_side
from dungeon import Staircase
from floor_overlay import GHOST_OUTLINE as GHOST_STAIR, draw_ghosts, ghost_cell_at


def door_link_key(cells):
    """Canonical, order-independent key for a door's cell footprint.

    A door lives in the C++ ``BattleMap`` and cannot itself hold the Python-only
    cross-map ``link_target`` (Floors Phase 5). We therefore key links by the door's
    cells, which are stable across save/reload (doors are re-added with the same
    cells). Accepts ``rpg.Cell`` objects or ``(col, row)`` tuples."""
    out = []
    for c in cells:
        if hasattr(c, "col"):
            out.append((int(c.col), int(c.row)))
        else:
            out.append((int(c[0]), int(c[1])))
    return tuple(sorted(out))


def edge_door_rect(door, cell_xy, size, grid=None):
    """(x, y, w, h) of an edge door's slab: a bar half a cell thick, centred on
    its grid line and as long as its edges. ``cell_xy(col, row)`` gives a cell's
    top-left in the target's px, ``size`` the cell size there. With ``grid`` (cols,
    rows), a door on the page's outer line sits just inside it, so the map's edge
    doesn't cut it in half."""
    keys = [edge_key(e) for e in door.edges]
    t = max(6, size // 2)
    c0, r0 = min(k[0] for k in keys), min(k[1] for k in keys)
    n = len(keys)
    side = border_side(keys[0], *grid) if grid else None
    shift = {"west": t // 2, "north": t // 2, "east": -(t - t // 2),
             "south": -(t - t // 2)}.get(side, 0)
    if keys[0][2] == "E":
        x, y = cell_xy(c0 + 1, r0)
        return x - t // 2 + shift, y, t, n * size
    x, y = cell_xy(c0, r0 + 1)
    return x, y - t // 2 + shift, n * size, t


def border_door_target(bm, door):
    """Global ``[X, Y, Z]`` that edge door ``door`` on ``bm``'s outer grid line leads to
    (the cell just past it, on the abutting page), else None. Derived from the door's
    edges and the page's origin, so nothing extra is saved: moving the page in the
    dungeon moves where its border doors lead."""
    if not door.edges or bm is None:
        return None
    return border_link_target(
        [edge_key(e) for e in door.edges],
        int(getattr(bm, "grid_cols", 0) or 0), int(getattr(bm, "grid_rows", 0) or 0),
        int(getattr(bm, "origin_col", 0) or 0), int(getattr(bm, "origin_row", 0) or 0),
        int(getattr(bm, "z_level", 0) or 0))


def draw_door_glyph(screen, x, y, size, door, font_sm=None, w=None, h=None, linked=False):
    """Draw a door over screen rect (x, y, w, h) — defaults to a single cell (size×size).

    `door` is an rpg.Door. Closed doors are a filled wooden slab; open doors are an
    ajar frame; a broken door (smashed off its frame) is a splintered red-brown frame.
    A locked door shows a gold padlock; an Arcane Lock shows a purple one.
    Used by both the in-game render loop (main.py) and the terrain editor below so the
    door looks identical wherever it is drawn. A wide (multi-cell) door is drawn as one
    elongated slab over its full bounding rect: pass w/h covering all of its cells.
    `linked` marks a cross-map door staple (leads to an abutting page) with a small
    teal corner chevron so a DM can tell a portal door from an ordinary one.
    A hidden secret door (only the DM sees one) is a dashed grey outline with an "S";
    once found, a secret door is drawn as any door, with a small "S" in its corner.
    """
    if w is None:
        w = size
    if h is None:
        h = size
    short = min(w, h)
    pad = max(2, short // 8)
    if getattr(door, "hidden", False):
        draw_secret_door_ghost(screen, pygame.Rect(x + pad, y + pad, w - 2 * pad, h - 2 * pad),
                               font_sm)
        return
    if getattr(door, "broken", False):
        # Broken: splintered red-brown frame with a couple of jagged shards — the door
        # has been smashed off its hinges (permanently open, no lock to draw).
        frame = pygame.Rect(x + pad, y + pad, w - 2 * pad, h - 2 * pad)
        pygame.draw.rect(screen, (150, 70, 45), frame, 2)
        shard = max(3, short // 4)
        pygame.draw.lines(screen, (120, 75, 40), False,
                          [(frame.x, frame.y),
                           (frame.x + shard, frame.centery - shard // 2),
                           (frame.x, frame.bottom)], 2)
        pygame.draw.lines(screen, (120, 75, 40), False,
                          [(frame.right, frame.y),
                           (frame.right - shard, frame.centery + shard // 2),
                           (frame.right, frame.bottom)], 2)
    elif door.open:
        # Open: faint green frame plus a thin ajar slab hinged on the left edge.
        frame = pygame.Rect(x + pad, y + pad, w - 2 * pad, h - 2 * pad)
        pygame.draw.rect(screen, (120, 200, 120), frame, 2)
        slab = pygame.Rect(x + pad, y + pad, max(3, short // 4), h - 2 * pad)
        s = pygame.Surface((slab.w, slab.h), pygame.SRCALPHA)
        s.fill((139, 90, 43, 130))
        screen.blit(s, (slab.x, slab.y))
    else:
        # Closed: solid wooden slab with a centre plank line and a knob.
        slab = pygame.Rect(x + pad, y + pad, w - 2 * pad, h - 2 * pad)
        pygame.draw.rect(screen, (110, 70, 35), slab)
        pygame.draw.rect(screen, (70, 45, 20), slab, 2)
        midx = slab.x + slab.w // 2
        pygame.draw.line(screen, (70, 45, 20), (midx, slab.y), (midx, slab.y + slab.h), 1)
        knob_r = max(2, short // 14)
        # A slab too narrow for an off-centre knob (an edge door's bar) centres it.
        kx = slab.x + slab.w - knob_r * 3 if slab.w >= knob_r * 6 else slab.centerx
        pygame.draw.circle(screen, (210, 180, 60), (kx, slab.y + slab.h // 2), knob_r)

    if door.locked or door.arcane_lock or door.lair_lock:
        lock_col = ((200, 30, 40) if door.lair_lock else
                    (180, 80, 220) if door.arcane_lock else (230, 200, 60))
        cx = x + w // 2
        cy = y + h // 2
        body_w = max(6, short // 4)
        body_h = max(5, short // 5)
        body = pygame.Rect(cx - body_w // 2, cy, body_w, body_h)
        pygame.draw.rect(screen, lock_col, body)
        pygame.draw.rect(screen, (30, 30, 30), body, 1)
        sh_r = body_w // 2
        pygame.draw.arc(screen, lock_col,
                        pygame.Rect(cx - sh_r, cy - sh_r, sh_r * 2, sh_r * 2),
                        0.0, math.pi, 2)

    if getattr(door, "secret", False) and font_sm is not None and short >= 14:
        # A found secret door: a small "S" in the top-left corner, for the DM.
        screen.blit(font_sm.render("S", True, (200, 200, 220)), (x + 2, y + 1))

    if linked:
        # Cross-map staple marker: a small teal chevron ">>" in the top-right corner.
        m = max(3, short // 6)
        tx, ty = x + w - m - 2, y + 3
        teal = (90, 210, 210)
        pygame.draw.lines(screen, teal, False,
                          [(tx, ty), (tx + m, ty + m // 2), (tx, ty + m)], 2)
        pygame.draw.lines(screen, teal, False,
                          [(tx + m // 2, ty), (tx + m + m // 2, ty + m // 2),
                           (tx + m // 2, ty + m)], 2)


def draw_secret_door_ghost(screen, rect, font_sm=None):
    """A hidden secret door: a dashed grey outline of ``rect`` and an "S" at its centre
    when it fits. The player screen never draws one (it is wall to them)."""
    col = (190, 190, 210)
    dash = max(3, min(rect.w, rect.h) // 3)
    for x0, y0, x1, y1 in ((rect.left, rect.top, rect.right, rect.top),
                           (rect.right, rect.top, rect.right, rect.bottom),
                           (rect.right, rect.bottom, rect.left, rect.bottom),
                           (rect.left, rect.bottom, rect.left, rect.top)):
        n = max(1, int(math.hypot(x1 - x0, y1 - y0)) // dash)
        for i in range(0, n, 2):
            a, b = i / n, min(1.0, (i + 1) / n)
            pygame.draw.line(screen, col, (x0 + (x1 - x0) * a, y0 + (y1 - y0) * a),
                             (x0 + (x1 - x0) * b, y0 + (y1 - y0) * b), 2)
    if font_sm is not None:
        label = font_sm.render("S", True, col)
        if label.get_width() <= rect.w + 4 and label.get_height() <= rect.h + 8:
            screen.blit(label, label.get_rect(center=rect.center))


def draw_ladder_glyph(screen, x, y, size, going_up=True, font_sm=None, w=None, h=None):
    """Draw a ladder (vertical portal to another floor) over screen rect (x, y, w, h).

    Two side rails with rungs, plus a small arrow showing travel direction: `going_up`
    ascends a floor (z+1), else descends (z-1). Used by both the in-game render loop
    (main.py) and the terrain editor so a ladder looks identical wherever it is drawn.
    Wide (multi-cell) ladders pass w/h covering all of their cells.
    """
    if w is None:
        w = size
    if h is None:
        h = size
    short = min(w, h)
    pad = max(2, short // 6)
    rail_col = (170, 130, 70)
    # Translucent backing so the ladder reads over any terrain colour.
    back = pygame.Surface((max(1, w - 2 * pad), max(1, h - 2 * pad)), pygame.SRCALPHA)
    back.fill((90, 60, 30, 90))
    screen.blit(back, (x + pad, y + pad))
    # Two side rails.
    rail_gap = max(4, (w - 2 * pad) // 3)
    lx = x + (w - rail_gap) // 2
    rx = x + (w + rail_gap) // 2
    top = y + pad
    bot = y + h - pad
    pygame.draw.line(screen, rail_col, (lx, top), (lx, bot), 2)
    pygame.draw.line(screen, rail_col, (rx, top), (rx, bot), 2)
    # Rungs.
    n_rungs = max(2, (h - 2 * pad) // max(4, short // 4))
    for i in range(n_rungs + 1):
        ry = top + (bot - top) * i // max(1, n_rungs)
        pygame.draw.line(screen, rail_col, (lx, ry), (rx, ry), 2)
    # Direction arrow (up = ascends, down = descends).
    cx = x + w // 2
    arr = max(3, short // 6)
    arr_col = (230, 220, 120)
    if going_up:
        pygame.draw.polygon(screen, arr_col,
                            [(cx, top - 1), (cx - arr, top + arr), (cx + arr, top + arr)])
    else:
        pygame.draw.polygon(screen, arr_col,
                            [(cx, bot + 1), (cx - arr, bot - arr), (cx + arr, bot - arr)])


def draw_stair_glyph(screen, x, y, size, directions=("up",), ids=(), font_sm=None):
    """Draw a staircase end (a manifest portal, not a ladder) over the cell at (x, y).

    Three stepped treads, the staircase id(s) in the corner, and one arrow per direction
    in ``directions`` ("up" / "down"); a shared landing (D2) shows both. An unfinished
    staircase passes no direction and draws greyed out. Used by the map render and the
    terrain editor so a staircase looks the same wherever it is drawn."""
    pad = max(2, size // 8)
    usable = bool(directions)
    tread = (150, 160, 190) if usable else (120, 120, 120)
    back = pygame.Surface((max(1, size - 2 * pad), max(1, size - 2 * pad)), pygame.SRCALPHA)
    back.fill((40, 50, 90, 110) if usable else (60, 60, 60, 90))
    screen.blit(back, (x + pad, y + pad))
    # Stepped profile, rising left to right.
    inner = size - 2 * pad
    step = max(2, inner // 3)
    for i in range(3):
        sx = x + pad + i * step
        sy = y + size - pad - (i + 1) * step
        pygame.draw.rect(screen, tread, pygame.Rect(sx, sy, step, (i + 1) * step), 1)
    arr = max(3, size // 7)
    arr_col = (120, 220, 255)
    cx = x + size - pad - arr - 1
    if "up" in directions:
        top = y + pad + 1
        pygame.draw.polygon(screen, arr_col,
                            [(cx, top), (cx - arr, top + arr), (cx + arr, top + arr)])
    if "down" in directions:
        bot = y + size - pad - 1
        pygame.draw.polygon(screen, arr_col,
                            [(cx, bot), (cx - arr, bot - arr), (cx + arr, bot - arr)])
    if font_sm is not None and ids and size >= 18:
        txt = font_sm.render("/".join(str(i) for i in ids), True, (235, 235, 245))
        screen.blit(txt, (x + pad + 1, y + pad))


class TemporaryTerrainPlacementDialog:
    """Modal dialog for placing temporary terrain effects during combat."""

    def __init__(self, font_sm, font_md):
        self.font_sm = font_sm
        self.font_md = font_md
        self.active = False
        self.selected_cells = set()  # set of (col, row) tuples
        self.map_surf = None
        self.bm = None
        self.app = None  # Reference to App for callbacks
        self.terrain_type = rpg.TerrainDifficulty.Halved
        self.effect_name = "Terrain Effect"
        self.duration_rounds = 5
        self.source_agent_idx = -1  # -1 = DM-placed

    def open(self, map_surf, bm, app):
        """Open the dialog for placing terrain effects."""
        self.active = True
        self.map_surf = map_surf
        self.bm = bm
        self.app = app
        self.selected_cells = set()
        self.terrain_type = rpg.TerrainDifficulty.Halved
        self.effect_name = "Terrain Effect"
        self.duration_rounds = 5
        self.source_agent_idx = -1

    def close(self):
        """Close the dialog."""
        self.active = False
        self.selected_cells = set()

    def handle(self, event):
        """Handle mouse/keyboard events."""
        if not self.active or not self.bm:
            return

        if event.type == pygame.MOUSEBUTTONDOWN:
            if event.button == 1:  # Left click on map
                col, row = self._screen_to_cell(event.pos)
                if 0 <= col < self.bm.grid_cols and 0 <= row < self.bm.grid_rows:
                    cell_tuple = (col, row)
                    if cell_tuple in self.selected_cells:
                        self.selected_cells.discard(cell_tuple)
                    else:
                        self.selected_cells.add(cell_tuple)

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_1:
                self.terrain_type = rpg.TerrainDifficulty.Halved
            elif event.key == pygame.K_2:
                self.terrain_type = rpg.TerrainDifficulty.Quartered
            elif event.key == pygame.K_RETURN:
                self._confirm()
            elif event.key == pygame.K_ESCAPE:
                self.close()

    def _screen_to_cell(self, screen_pos):
        """Convert screen coordinates to grid (col, row)."""
        if not self.app:
            return -1, -1
        sx, sy = screen_pos
        cell = self.app._screen_to_cell(sx, sy)
        if cell:
            return cell.col, cell.row
        return -1, -1

    def _confirm(self):
        """Apply the selected terrain effect and close."""
        if not self.selected_cells or not self.bm or not self.app:
            return

        cells = [rpg.Cell(col, row) for col, row in sorted(self.selected_cells)]
        effect_id = self.bm.place_terrain_effect(
            self.effect_name,
            cells,
            self.terrain_type,
            self.duration_rounds,
            self.source_agent_idx
        )

        if effect_id >= 0:
            # Store metadata for rendering
            if self.terrain_type == rpg.TerrainDifficulty.Halved:
                color = (80, 200, 80, 80)  # Green
            elif self.terrain_type == rpg.TerrainDifficulty.Quartered:
                color = (200, 60, 60, 80)  # Red
            else:
                color = (100, 180, 220, 80)  # Cyan

            self.app._effect_meta[effect_id] = {
                "name": self.effect_name,
                "color": color,
                "cells": list(self.selected_cells)
            }

        self.close()

    def draw(self, screen):
        """Draw the dialog UI."""
        if not self.active or not self.map_surf:
            return

        # Draw semi-transparent overlay
        overlay = pygame.Surface(screen.get_size())
        overlay.set_alpha(128)
        overlay.fill((0, 0, 0))
        screen.blit(overlay, (0, 0))

        # Draw map
        screen.blit(self.map_surf, (0, 0))

        # Draw selected cells with highlight
        if self.bm and self.selected_cells:
            s = self.app.map_scale if self.app else 1.0
            cpx = int(self.bm.cell_pixel_size * s)
            for col, row in self.selected_cells:
                sx, sy = self.app._cell_to_screen(col, row) if self.app else (0, 0)
                color = (200, 255, 100, 150) if self.terrain_type == rpg.TerrainDifficulty.Halved else (255, 100, 100, 150)
                pygame.draw.rect(screen, color, pygame.Rect(sx, sy, cpx, cpx), 3)

        # Draw right panel with options
        panel_x = screen.get_width() - 300
        panel_y = 20
        panel_w = 280
        panel_h = 300

        pygame.draw.rect(screen, (50, 50, 50), (panel_x, panel_y, panel_w, panel_h))
        pygame.draw.rect(screen, (200, 200, 200), (panel_x, panel_y, panel_w, panel_h), 2)

        # Draw panel content
        y = panel_y + 10
        txt = self.font_md.render("Place Terrain Effect", True, (255, 255, 255))
        screen.blit(txt, (panel_x + 10, y))
        y += 35

        # Terrain type selector
        txt = self.font_sm.render("Type (1=Halved, 2=Quartered):", True, (200, 200, 200))
        screen.blit(txt, (panel_x + 10, y))
        y += 25
        type_str = "Halved (0.5x)" if self.terrain_type == rpg.TerrainDifficulty.Halved else "Quartered (0.25x)"
        txt = self.font_sm.render(type_str, True, (150, 255, 150))
        screen.blit(txt, (panel_x + 10, y))
        y += 25

        # Effect name (static for now)
        txt = self.font_sm.render(f"Name: {self.effect_name}", True, (200, 200, 200))
        screen.blit(txt, (panel_x + 10, y))
        y += 25

        # Duration
        txt = self.font_sm.render(f"Duration: {self.duration_rounds} rounds", True, (200, 200, 200))
        screen.blit(txt, (panel_x + 10, y))
        y += 30

        # Instructions
        txt = self.font_sm.render("Click cells to select/deselect", True, (150, 200, 255))
        screen.blit(txt, (panel_x + 10, y))
        y += 20
        txt = self.font_sm.render("Press ENTER to confirm", True, (150, 200, 255))
        screen.blit(txt, (panel_x + 10, y))
        y += 20
        txt = self.font_sm.render("Press ESC to cancel", True, (150, 150, 150))
        screen.blit(txt, (panel_x + 10, y))


class TerrainEditorDialog:
    """Modal dialog for marking terrain on the map (walls, chasms, water, difficult terrain)."""

    def __init__(self, font_sm, font_md):
        self.font_sm = font_sm
        self.font_md = font_md
        self.active = False
        self.terrain_regions = []  # List of {type, col, row, width, height, multiplier}
        self.map_surf = None
        self.selection_start = None
        self.selection_rect = None
        self.selected_type = "Difficult Terrain"
        self.difficulty_mult = 0.5  # 0.5 for Halved, 0.25 for Quartered
        self.bm = None  # Reference to BattleMap for grid coordinate conversion
        self.selected_region_idx = -1  # Index of selected region for editing/deletion
        # Door-placement settings (applied to the next door clicked while "Door" is selected).
        # Doors live in BattleMap.doors (bm is the source of truth), not in terrain_regions.
        self.door_locked = False
        self.door_lock_dc = 15
        self.door_arcane = False
        self.door_secret = False  # [S]: the next door is secret (hidden until the DM reveals it)
        self.door_break_dc = 15   # STR (Athletics) DC to force the next placed door
        # Drag-to-span door placement: start/end cells while the mouse is held.
        self.door_drag_start = None
        self.door_drag_end = None
        # Cross-map door staples (Floors Phase 5). When ``door_link`` is on, a door
        # placed on a page edge is auto-targeted to the abutting page's matching global
        # cell. ``door_links`` is app-owned (key -> [X,Y,Z]); the editor mutates the
        # reference passed to open() in place, like ``ladders``.
        self.door_link = False
        self.door_links = {}
        # Ladder placement (vertical portals). Ladders are Python-only cell objects —
        # the app owns the list; the editor mutates the reference passed to open().
        # Each entry is {"cells": [(col,row),...], "target": [X, Y, Z]} in GLOBAL coords.
        self.ladders = []
        self.ladder_up = False  # direction the next placed ladder travels (True = z+1)
        # Mapping from terrain type names to rpg.TerrainType enum values
        self.terrain_type_map = {
            "Standard": rpg.TerrainType.Standard,
            "Water": rpg.TerrainType.Water,
            "Wall": rpg.TerrainType.Wall,
            "Chasm": rpg.TerrainType.Chasm,
        }
        # Editor view. Everything the editor stores (selection, regions) stays in
        # map-surface px; the view only changes where that surface lands on screen:
        # screen = map * view_zoom + view_pan. ``_viewport`` is the screen rect the map
        # may occupy (left of the config panel), refreshed every draw.
        self.view_zoom = 1.0
        self.view_pan = [0, 0]
        self._pan_drag = None   # last mouse pos while middle-button panning
        # A plain left press on the map, held until it either leaves the slop (a pan, as
        # on the main map) or is released (a click, replayed through _handle_edit). The
        # editor's own drags (regions, edges, door spans, moving portals) take Ctrl+drag.
        self._press = None
        # map-surface px per image px. The engine's grid lines are image px; map_surf is
        # the app's fit-scale copy, smaller than the image when the map is too big for
        # the window. Every grid position the editor uses goes through ``_grid``.
        self.grid_scale = 1.0
        self._viewport = None
        self._canvas = None     # map-space scratch surface the editor draws onto
        self.on_regions_changed = None
        # Edge tool (Dungeon levels 2B step 3). ``edge_overrides`` is the app's live
        # {"add": [[c, r, "E"|"S"], ...], "remove": [...]}, mutated in place like
        # ``ladders``; the engine only reads it in Drawn detection, so the tool is off
        # (``edges_enabled`` False) otherwise. ``edge_drag`` is (button, start, end) in
        # map px while a drag is held: left runs along a grid line, right box-erases.
        self.edge_overrides = {"add": [], "remove": []}
        self.edges_enabled = False
        self.on_edges_changed = None
        self.edge_drag = None
        self._edge_undo = []
        # Edges carried from another floor that this image's detection disagrees with
        # (the app's live list, mutated in place). Drawn blue until the DM edits them
        # or accepts the rest with [Y]. ``edge_review_source`` names the floor(s).
        self.edge_review = []
        self.edge_review_source = ""
        # Edge doors (2B step 4): with edges enabled, Door mode places doors on grid
        # lines. ``door_edge_drag`` is (start, end) in map px while the button is held.
        self.door_edge_drag = None
        # Staircase tool (plans/archive/STAIRCASES_PLAN.md step 3). ``dungeon`` is the app's live
        # manifest, edited in place like ``ladders``; ``page_id`` is the page this session
        # edits. Placement is two-phase (D6): a click places end A of a new staircase, or
        # end B of ``stair_finish_id`` when one is picked. ``stair_selected`` is the
        # (id, end_index) picked for editing; with ``stair_moving`` the next click moves
        # that end. ``ask_text(initial, commit, title, allow_empty)`` is the app's prompt.
        # A right-click on an end opens ``ask_menu(title, [(label, fn)], anchor)``, the
        # app's popup: link / unlink / go to the other end. ``on_stair_goto(id, end)``
        # leaves the editor for that end's floor and reopens it there.
        self.dungeon = None
        self.page_id = None
        self.ask_text = None
        self.ask_menu = None
        self.on_stair_goto = None
        self.stair_finish_id = None
        self.stair_selected = None
        self.stair_moving = False
        self.stair_message = ""
        self._stair_undo = []
        # The other floor faded in (DUNGEON_WIZARD_PLAN.md D23, reusing Align Floor's
        # ghosts). ``ghost_loader(z)`` is the app's ``load_floor_ghosts`` → (ghosts,
        # skipped) or None. ``stair_ghost_dir`` is -1 (floor below), +1 (above) or None
        # (off); [Tab] cycles. With a floor faded in, placing end A arms
        # ``stair_b_pending`` (a staircase id): the next click puts end B on the faded
        # floor's page under that cell, so both ends are placed in one editor visit.
        self.ghost_loader = None
        self.stair_ghost_dir = None
        self.stair_ghosts = []
        self.stair_ghost_skipped = []
        self.stair_b_pending = None
        self._ghost_cache = {}
        self._ghost_init = False
        # Drag-to-move for ladders and staircase ends: a press on one starts it, the
        # release on another cell moves it there, and a release where it started is the
        # ordinary click. {"kind": "ladder"|"stair", "key": ladder index | (id, end),
        # "start": (c, r), "cur": (c, r)} while the button is held, else None.
        self.portal_drag = None

    ZOOM_MIN = 0.5
    ZOOM_MAX = 10.0      # main.py App.ZOOM_MAX
    ZOOM_STEP = 1.15
    PAN_STEP = 30
    PAN_SLOP_PX = 6      # main.py App.PAN_SLOP_PX

    def open(self, map_surf, terrain_regions, bm=None, ladders=None, door_links=None,
             on_regions_changed=None, edge_overrides=None, edges_enabled=False,
             on_edges_changed=None, edge_review=None, edge_review_source="",
             dungeon=None, page_id=None, ask_text=None, ask_menu=None, on_stair_goto=None,
             grid_scale=1.0, ghost_loader=None):
        """Open the terrain editor with existing terrain data.

        ``ladders`` is the app's live ladder list (Python-only cell objects); the editor
        mutates it in place, so the caller sees placements/removals without a copy-back.
        ``door_links`` is the app's live door-link table (key -> [X,Y,Z]), mutated the
        same way for cross-map door staples. ``on_regions_changed(regions)`` is called after
        every edit to the region list, so the app can re-detect walls under Floor regions
        while the editor is open. ``edge_overrides`` is the app's live override dict
        for the Edge tool, edited in place; ``on_edges_changed()`` is called after each
        edit so the app can re-detect. ``edge_review`` is the app's live list of edges
        carried from another floor that still need a decision (drawn blue). ``dungeon``
        and ``page_id`` enable the Staircase tool: its edits go straight into
        ``dungeon.staircases``, and the app writes the manifest when the editor closes.
        ``grid_scale`` is map_surf's size over the image's (the app's fit scale).
        ``ghost_loader(z)`` loads floor z's pages for the Staircase tool's faded floor."""
        self.active = True
        self.grid_scale = grid_scale
        self.edge_review = edge_review if edge_review is not None else []
        self.edge_review_source = edge_review_source or ""
        self.on_regions_changed = on_regions_changed
        self.edge_overrides = edge_overrides if edge_overrides is not None else {"add": [], "remove": []}
        self.edges_enabled = edges_enabled
        self.on_edges_changed = on_edges_changed
        self.edge_drag = None
        self._edge_undo = []
        self.door_edge_drag = None
        self.map_surf = map_surf
        self.terrain_regions = [r.copy() for r in terrain_regions] if terrain_regions else []
        self.selection_start = None
        self.selection_rect = None
        self.bm = bm
        self.ladders = ladders if ladders is not None else []
        self.door_links = door_links if door_links is not None else {}
        self.dungeon = dungeon
        self.page_id = page_id
        self.ask_text = ask_text
        self.ask_menu = ask_menu
        self.on_stair_goto = on_stair_goto
        self.stair_selected = None
        self.stair_moving = False
        self.stair_message = ""
        self._stair_undo = []
        self.portal_drag = None
        self.ghost_loader = ghost_loader
        self.stair_ghost_dir = None
        self.stair_ghosts = []
        self.stair_ghost_skipped = []
        self.stair_b_pending = None
        self._ghost_cache = {}
        self._ghost_init = False
        self.stair_finish_id = self._default_finish_id() if self._stairs_ok() else None
        self.reset_view()

    # ── View (zoom / pan) ────────────────────────────────────────────────
    def reset_view(self):
        self.view_zoom = 1.0
        self.view_pan = [0, 0]
        self._pan_drag = None
        self._press = None

    def set_view(self, zoom, pan):
        """Open on the main map's view: its zoom multiplier and pan are this view's
        (both put the fit-scale map at screen = map * zoom + pan)."""
        self.view_zoom = max(self.ZOOM_MIN, min(self.ZOOM_MAX, zoom))
        self.view_pan = [int(pan[0]), int(pan[1])]

    def _pan_by(self, dx, dy):
        """Pan, keeping the viewport's centre over the map (main.py App._clamp_pan)."""
        self.view_pan[0] += int(dx)
        self.view_pan[1] += int(dy)
        if self.map_surf is None or self._viewport is None:
            return
        vx, vy = self._viewport.center
        w = self.map_surf.get_width() * self.view_zoom
        h = self.map_surf.get_height() * self.view_zoom
        self.view_pan[0] = int(max(vx - w, min(vx, self.view_pan[0])))
        self.view_pan[1] = int(max(vy - h, min(vy, self.view_pan[1])))

    def _to_map(self, pos):
        """Screen px -> map-surface px under the current view."""
        z = self.view_zoom
        return (int((pos[0] - self.view_pan[0]) / z),
                int((pos[1] - self.view_pan[1]) / z))

    def _to_screen(self, pos):
        """Map-surface px -> screen px under the current view."""
        z = self.view_zoom
        return (int(round(pos[0] * z + self.view_pan[0])),
                int(round(pos[1] * z + self.view_pan[1])))

    def zoom_by(self, factor, center=None):
        """Scale the view by ``factor``, keeping the map point under ``center``
        (screen px; default the viewport centre) fixed on screen."""
        new_zoom = max(self.ZOOM_MIN, min(self.ZOOM_MAX, self.view_zoom * factor))
        if abs(new_zoom - self.view_zoom) < 1e-9:
            return
        if center is None:
            center = self._viewport.center if self._viewport else (0, 0)
        f = new_zoom / self.view_zoom
        cx, cy = center
        self.view_pan[0] = int(round(cx - (cx - self.view_pan[0]) * f))
        self.view_pan[1] = int(round(cy - (cy - self.view_pan[1]) * f))
        self.view_zoom = new_zoom

    def _handle_view(self, event):
        """Zoom / pan input, the same gestures as the main map: the wheel (a trackpad
        pinch) zooms at the cursor, a left drag on the map pans (Ctrl+drag authors
        instead), middle-drag and the arrow keys pan, +/- zoom (keypad always; the main
        keys only outside Door mode, where they set the lock DC), 0 resets. Returns True
        when the event was consumed."""
        if event.type == pygame.MOUSEWHEEL:
            if event.y:
                f = self.ZOOM_STEP if event.y > 0 else 1.0 / self.ZOOM_STEP
                self.zoom_by(f, center=pygame.mouse.get_pos())
            return True
        if event.type == pygame.MOUSEBUTTONDOWN and event.button in (4, 5):
            return True   # legacy wheel buttons; MOUSEWHEEL above does the work
        if (event.type == pygame.MOUSEBUTTONDOWN and event.button == 1
                and not pygame.key.get_mods() & (pygame.KMOD_CTRL | pygame.KMOD_META)
                and (self._viewport is None or self._viewport.collidepoint(event.pos))):
            self._press = {"down": event, "last": event.pos, "moved": False}
            return True
        if self._press is not None:
            press = self._press
            if event.type == pygame.MOUSEMOTION:
                x0, y0 = press["down"].pos
                if not press["moved"] and math.hypot(event.pos[0] - x0,
                                                     event.pos[1] - y0) < self.PAN_SLOP_PX:
                    return True
                press["moved"] = True
                self._pan_by(event.pos[0] - press["last"][0], event.pos[1] - press["last"][1])
                press["last"] = event.pos
                return True
            if event.type == pygame.MOUSEBUTTONUP and event.button == 1:
                self._press = None
                if press["moved"]:
                    return True
                # A click: the press goes through now, the release falls through after it.
                self._handle_edit(press["down"])
                return False
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 2:
            self._pan_drag = event.pos
            return True
        if event.type == pygame.MOUSEBUTTONUP and event.button == 2:
            self._pan_drag = None
            return True
        if event.type == pygame.MOUSEMOTION and self._pan_drag is not None:
            self._pan_by(event.pos[0] - self._pan_drag[0], event.pos[1] - self._pan_drag[1])
            self._pan_drag = event.pos
            return True
        if event.type == pygame.KEYDOWN:
            k = event.key
            arrows = {pygame.K_UP: (0, 1), pygame.K_DOWN: (0, -1),
                      pygame.K_LEFT: (1, 0), pygame.K_RIGHT: (-1, 0)}
            if k in arrows:
                self._pan_by(arrows[k][0] * self.PAN_STEP, arrows[k][1] * self.PAN_STEP)
                return True
            door = self.selected_type == "Door"
            if k == pygame.K_KP_PLUS or (k in (pygame.K_PLUS, pygame.K_EQUALS) and not door):
                self.zoom_by(self.ZOOM_STEP)
                return True
            if k == pygame.K_KP_MINUS or (k == pygame.K_MINUS and not door):
                self.zoom_by(1.0 / self.ZOOM_STEP)
                return True
            if k in (pygame.K_0, pygame.K_KP0):
                self.reset_view()
                return True
        return False

    def close(self):
        """Close the terrain editor."""
        self.active = False

    def _regions_changed(self):
        if self.on_regions_changed:
            self.on_regions_changed(self.terrain_regions)

    def handle(self, event):
        """Handle mouse/keyboard events."""
        if not self.active:
            return
        if self._handle_view(event):
            return
        self._handle_edit(event)

    def _handle_edit(self, event):
        """The editor's own handling of an event the view did not take."""
        pos = None
        if event.type in (pygame.MOUSEBUTTONDOWN, pygame.MOUSEBUTTONUP, pygame.MOUSEMOTION):
            # A press over the config panel is not a press on the map, however the map
            # is zoomed or panned underneath it.
            if (event.type == pygame.MOUSEBUTTONDOWN and self._viewport is not None
                    and not self._viewport.collidepoint(event.pos)):
                return
            pos = self._to_map(event.pos)

        if event.type == pygame.MOUSEBUTTONDOWN:
            if self.selected_type == "Edge" and event.button in (1, 3):
                if self.edges_enabled and self.bm:
                    self.edge_drag = (event.button, pos, pos)
                return
            if self.selected_type == "Staircase" and event.button in (1, 3):
                if event.button == 3:
                    self.stair_moving = False
                    self.portal_drag = None
                    if self.stair_b_pending is not None:
                        self._cancel_end_b()
                        return
                    cell = self._pos_to_cell(pos)
                    if not (cell is not None and self._stair_menu(cell, event.pos)):
                        self.stair_selected = None
                    return
                cell = self._pos_to_cell(pos)
                if cell is not None:
                    shift = bool(pygame.key.get_mods() & pygame.KMOD_SHIFT)
                    if self.stair_b_pending is not None:      # end B: never a drag
                        self._stair_click(cell)
                    elif not (shift or self.stair_moving or self._start_stair_drag(cell)):
                        self._stair_click(cell, place=shift)
                return
            if event.button == 1 and self.selected_type == "Ladder":
                # A ladder is a single-cell portal: click places one (target auto-filled
                # to the same global X,Y one floor up/down); clicking an existing one
                # removes it (toggle, like a single-cell door); dragging one moves it.
                cell = self._pos_to_cell(pos)
                if cell is not None:
                    idx = self._ladder_index_at(cell.col, cell.row)
                    if idx >= 0:
                        c = (int(cell.col), int(cell.row))
                        self.portal_drag = {"kind": "ladder", "key": idx,
                                            "start": c, "cur": c}
                    else:
                        self._place_ladder(cell)
                return
            if event.button == 1 and self.selected_type == "Door" and self._edge_doors():
                self.door_edge_drag = (pos, pos)
                return
            if event.button == 1 and self.selected_type == "Door":
                # A door spans 1..4 cells: press starts the span, drag sizes it, release
                # places it. (A press-and-release on one cell is the single-cell toggle.)
                self.door_drag_start = self._pos_to_cell(pos)
                self.door_drag_end = self.door_drag_start
                self.selection_start = None
                self.selection_rect = None
                return
            if event.button == 1:  # Left click
                # Check if clicking on existing region
                clicked_idx = self._get_region_at_pos(pos)
                if clicked_idx >= 0:
                    self.selected_region_idx = clicked_idx
                    self.selection_start = None
                    self.selection_rect = None
                else:
                    # Start new terrain selection
                    self.selection_start = pos
                    self.selection_rect = None
            elif event.button == 3:  # Right click to deselect
                self.selected_region_idx = -1

        elif event.type == pygame.MOUSEMOTION:
            if self.portal_drag is not None:
                cell = self._pos_to_cell(pos)
                if cell is not None:
                    self.portal_drag["cur"] = (int(cell.col), int(cell.row))
            elif self.edge_drag is not None:
                self.edge_drag = (self.edge_drag[0], self.edge_drag[1], pos)
            elif self.door_edge_drag is not None:
                self.door_edge_drag = (self.door_edge_drag[0], pos)
            elif self.selected_type == "Door" and self.door_drag_start is not None:
                end = self._pos_to_cell(pos)
                if end is not None:
                    self.door_drag_end = end
            elif self.selection_start and self.selected_region_idx < 0:
                x0, y0 = self.selection_start
                x1, y1 = pos
                self.selection_rect = pygame.Rect(
                    min(x0, x1), min(y0, y1),
                    abs(x1 - x0), abs(y1 - y0)
                )

        elif event.type == pygame.MOUSEBUTTONUP:
            if event.button == 1 and self.portal_drag is not None:
                cell = self._pos_to_cell(pos)
                if cell is not None:
                    self.portal_drag["cur"] = (int(cell.col), int(cell.row))
                self._finish_portal_drag()
                return
            if self.edge_drag is not None and event.button == self.edge_drag[0]:
                self.edge_drag = (self.edge_drag[0], self.edge_drag[1], pos)
                self._finish_edge_drag()
                return
            if event.button == 1 and self.door_edge_drag is not None:
                self._place_edge_door(self.door_edge_drag[0], pos)
                self.door_edge_drag = None
                return
            if event.button == 1 and self.selected_type == "Door" and self.door_drag_start is not None:
                end = self._pos_to_cell(pos) or self.door_drag_end or self.door_drag_start
                self._place_door_span(self.door_drag_start, end)
                self.door_drag_start = None
                self.door_drag_end = None
                return
            if event.button == 1 and self.selection_rect and self.selection_rect.w > 0 and self.selection_rect.h > 0:
                self._apply_terrain_to_selection()
                self.selection_start = None
                self.selection_rect = None
                self._regions_changed()

        # Keyboard shortcuts
        if event.type == pygame.KEYDOWN:
            if self.selected_type == "Staircase" and self._stair_key(event):
                return
            if event.key == pygame.K_1:
                self.selected_type = "Wall"
            elif event.key == pygame.K_2:
                self.selected_type = "Chasm"
            elif event.key == pygame.K_3:
                self.selected_type = "Water"
            elif event.key == pygame.K_4:
                self.selected_type = "Difficult Terrain"
            elif event.key == pygame.K_5:
                self.selected_type = "Door"
            elif event.key == pygame.K_6:
                self.selected_type = "Ladder"
            elif event.key == pygame.K_7:
                self.selected_type = "Floor"
            elif event.key == pygame.K_8:
                self.selected_type = "Edge"
            elif event.key == pygame.K_9:
                self.selected_type = "Staircase"
            elif event.key == pygame.K_u and self.selected_type == "Ladder":
                self.ladder_up = not self.ladder_up
            elif event.key == pygame.K_l and self.selected_type == "Door":
                self.door_locked = not self.door_locked
            elif event.key == pygame.K_a and self.selected_type == "Door":
                self.door_arcane = not self.door_arcane
            elif event.key == pygame.K_s and self.selected_type == "Door":
                self.door_secret = not self.door_secret
            elif event.key == pygame.K_k and self.selected_type == "Door":
                self.door_link = not self.door_link
            elif event.key in (pygame.K_PLUS, pygame.K_EQUALS) and self.selected_type == "Door":
                self.door_lock_dc = min(30, self.door_lock_dc + 1)
            elif event.key == pygame.K_MINUS and self.selected_type == "Door":
                self.door_lock_dc = max(1, self.door_lock_dc - 1)
            elif event.key == pygame.K_RIGHTBRACKET and self.selected_type == "Door":
                self.door_break_dc = min(30, self.door_break_dc + 1)
            elif event.key == pygame.K_LEFTBRACKET and self.selected_type == "Door":
                self.door_break_dc = max(1, self.door_break_dc - 1)
            elif event.key == pygame.K_h:
                # Switch to Halved (0.5) difficulty
                self.difficulty_mult = 0.5
            elif event.key == pygame.K_q:
                # Switch to Quartered (0.25) difficulty
                self.difficulty_mult = 0.25
            elif event.key == pygame.K_DELETE or event.key == pygame.K_BACKSPACE:
                # Delete selected region
                if self.selected_region_idx >= 0:
                    self.terrain_regions.pop(self.selected_region_idx)
                    self.selected_region_idx = -1
                    self._regions_changed()
            elif event.key == pygame.K_c and self.selected_region_idx >= 0:
                # Change type of selected region to current selected_type
                self.terrain_regions[self.selected_region_idx]["type"] = self.selected_type
                if self.selected_type == "Difficult Terrain":
                    self.terrain_regions[self.selected_region_idx]["multiplier"] = self.difficulty_mult
                self._regions_changed()
            elif event.key == pygame.K_z and event.mod & pygame.KMOD_CTRL \
                    and self.selected_type == "Edge":
                self._undo_edges()
            elif event.key == pygame.K_y and self.selected_type == "Edge":
                self._accept_review()
            elif event.key == pygame.K_z and event.mod & pygame.KMOD_CTRL:
                # Undo last region
                if self.terrain_regions:
                    self.terrain_regions.pop()
                    self._regions_changed()
                self.selected_region_idx = -1

    def _get_region_at_pos(self, pos):
        """Return the index of the terrain region at the given position, or -1."""
        x, y = pos
        for i, region in enumerate(self.terrain_regions):
            if "x" not in region or "y" not in region:
                continue
            rect = pygame.Rect(region["x"], region["y"], region["width"], region["height"])
            if rect.collidepoint(x, y):
                return i
        return -1

    def _grid(self):
        """(v, h, size): the grid lines and cell size in map-surface px. The engine
        keeps them in image px, which only match map_surf at fit scale 1.0."""
        v, h = self.bm.v_line_positions, self.bm.h_line_positions
        s = self.grid_scale
        if s == 1.0:
            return v, h, self.bm.cell_pixel_size
        return ([int(x * s) for x in v], [int(y * s) for y in h],
                int(self.bm.cell_pixel_size * s))

    def _pos_to_cell(self, pos):
        """Convert an editor map position to a grid Cell (or None).

        ``pos`` is in map-surface px (``handle`` has already undone the view), and the
        BattleMap grid-line positions map directly onto those (same assumption the
        terrain selection snapping makes)."""
        import bisect
        if not self.bm or not self.bm.v_line_positions or not self.bm.h_line_positions:
            return None
        x, y = pos
        v, h, _ = self._grid()
        col = bisect.bisect_right(v, x) - 1
        row = bisect.bisect_right(h, y) - 1
        if 0 <= col < self.bm.grid_cols and 0 <= row < self.bm.grid_rows:
            return rpg.Cell(col, row)
        return None

    MAX_DOOR_WIDTH = 4

    def _door_span_cells(self, start_cell, end_cell):
        """Cells of a door dragged from start_cell to end_cell.

        The span follows the dominant axis (horizontal or vertical) and is clamped to
        MAX_DOOR_WIDTH cells, so a door is at most 4 squares across."""
        if start_cell is None:
            return []
        if end_cell is None:
            end_cell = start_cell
        dcol = end_cell.col - start_cell.col
        drow = end_cell.row - start_cell.row
        if abs(dcol) >= abs(drow):
            step = 1 if dcol >= 0 else -1
            cells = [rpg.Cell(c, start_cell.row)
                     for c in range(start_cell.col, end_cell.col + step, step)]
        else:
            step = 1 if drow >= 0 else -1
            cells = [rpg.Cell(start_cell.col, r)
                     for r in range(start_cell.row, end_cell.row + step, step)]
        return cells[:self.MAX_DOOR_WIDTH]

    def _place_door_span(self, start_cell, end_cell):
        """Place a (possibly wide) door from the current lock settings, or remove an
        existing single-cell door when the drag was just a click on it (toggle)."""
        if start_cell is None or not self.bm:
            return
        cells = self._door_span_cells(start_cell, end_cell)
        if not cells:
            return
        # A single-cell click on an existing door removes it (preserves toggle behaviour).
        if len(cells) == 1:
            di = self.bm.door_at(cells[0])
            if di >= 0:
                self.door_links.pop(door_link_key(self.bm.doors[di].cells), None)
                self.bm.remove_door(self.bm.doors[di].id)
                self._edges_changed()       # re-detect: the outside flood stops at doors
                return
        did = self.bm.add_door(cells, False, self.door_locked,
                               self.door_lock_dc, self.door_arcane, self.door_break_dc)
        if self.door_secret:
            self.bm.set_door_secret(did, True)
        self._edges_changed()
        # Cross-map staple: if link mode is on and this door sits on a page edge, target
        # the abutting page's matching global cell (resolved to a page at use time).
        key = door_link_key(cells)
        if self.door_link:
            tgt = self._door_link_target(cells)
            if tgt is not None:
                self.door_links[key] = tgt
            else:
                self.door_links.pop(key, None)
        else:
            self.door_links.pop(key, None)

    def _border_door_target(self, door):
        """Global ``[X, Y, Z]`` an edge door on the page's border leads to, else None."""
        return border_door_target(self.bm, door)

    def _door_link_target(self, cells):
        """Global ``[X, Y, Z]`` one cell beyond the page edge a door touches, for a
        cross-map staple. Returns None if the door isn't on a page edge (nothing to link
        to). Derived from the active map's origin/z_level (Phase 1 fields), so no manifest
        access is needed here — the target page is resolved at use time. A wide door uses
        its middle cell as the representative crossing point."""
        rep = cells[len(cells) // 2]
        c, r = int(rep.col), int(rep.row)
        ox = int(getattr(self.bm, "origin_col", 0) or 0)
        oy = int(getattr(self.bm, "origin_row", 0) or 0)
        z = int(getattr(self.bm, "z_level", 0) or 0)
        ncols = int(getattr(self.bm, "grid_cols", 0) or 0)
        nrows = int(getattr(self.bm, "grid_rows", 0) or 0)
        if c <= 0:
            return [ox + c - 1, oy + r, z]
        if ncols and c >= ncols - 1:
            return [ox + c + 1, oy + r, z]
        if r <= 0:
            return [ox + c, oy + r - 1, z]
        if nrows and r >= nrows - 1:
            return [ox + c, oy + r + 1, z]
        return None

    def _ladder_index_at(self, col, row):
        """Index of the ladder occupying cell (col, row), or -1."""
        for i, lad in enumerate(self.ladders):
            if any(int(c[0]) == col and int(c[1]) == row for c in lad.get("cells", [])):
                return i
        return -1

    def _finish_portal_drag(self):
        """Release of a ladder / staircase-end drag: move it to the cell under the
        pointer, or treat a release where it started as the ordinary click."""
        drag, self.portal_drag = self.portal_drag, None
        start, cur = drag["start"], drag["cur"]
        if drag["kind"] == "ladder":
            idx = drag["key"]
            if idx >= len(self.ladders):
                return
            if cur == start:
                self.ladders.pop(idx)       # a click on a ladder still removes it
            elif self._ladder_index_at(*cur) < 0:
                self._move_ladder(idx, cur)
            return
        if cur == start:
            self._stair_click(rpg.Cell(*start))
            return
        sid, i = drag["key"]
        st = self.dungeon.staircase_by_id(sid)
        if st is None:
            return
        self._stair_snapshot()
        st.ends[i].cell = cur
        self.stair_selected = (sid, i)
        self.stair_moving = False
        self.stair_message = f"Moved {st.name}'s end {'AB'[i]} to {cur}."

    def _start_stair_drag(self, cell):
        """Press on a staircase end: start dragging it (the selected end when the cell is
        a shared landing that holds it, else the first). False when the cell has none."""
        if not self._stairs_ok():
            return False
        c = (int(cell.col), int(cell.row))
        keys = [(st.id, i) for st, i in self.dungeon.staircase_ends_at(self.page_id, c)]
        if not keys:
            return False
        key = self.stair_selected if self.stair_selected in keys else keys[0]
        self.portal_drag = {"kind": "stair", "key": key, "start": c, "cur": c}
        return True

    def _ladder_target(self, col, row, dz):
        """Global (X, Y, Z) of the cell ``dz`` floors from local (col, row) here."""
        ox = int(getattr(self.bm, "origin_col", 0) or 0)
        oy = int(getattr(self.bm, "origin_row", 0) or 0)
        z = int(getattr(self.bm, "z_level", 0) or 0)
        return [ox + col, oy + row, z + dz]

    def _move_ladder(self, idx, cell):
        """Move ladder ``idx`` to local ``cell`` (col, row), keeping its direction: the
        target follows to the same global X,Y. The close pairs it like a remove + add, so
        the return ladder on the other floor moves with it."""
        lad = self.ladders[idx]
        z = int(getattr(self.bm, "z_level", 0) or 0)
        dz = int(lad.get("target", [0, 0, z + 1])[2]) - z
        col, row = int(cell[0]), int(cell[1])
        lad["cells"] = [(col, row)]
        lad["target"] = self._ladder_target(col, row, dz)

    def _place_ladder(self, cell):
        """Place a single-cell ladder at ``cell`` (or remove one already there).

        The target auto-fills to the same GLOBAL (X, Y) one floor up or down, derived
        from the active map's origin/z_level (Phase 1 fields). If the engine predates
        those bindings the global coords fall back to the local cell on z±1."""
        col, row = cell.col, cell.row
        existing = self._ladder_index_at(col, row)
        if existing >= 0:
            self.ladders.pop(existing)   # toggle: click an existing ladder to remove it
            return
        self.ladders.append({"cells": [(col, row)],
                             "target": self._ladder_target(col, row,
                                                           1 if self.ladder_up else -1)})

    # ── Staircase tool ───────────────────────────────────────────────────
    def _stairs_ok(self):
        return (self.dungeon is not None and self.page_id is not None
                and self.dungeon.page_by_id(self.page_id) is not None)

    def _finishable(self):
        """Unfinished staircases this page could take end B of: end A on another page,
        those one floor up or down first, newest first. One on a floor further away is
        still listed, so finishing it is refused with a reason rather than hidden."""
        z = self.dungeon.page_by_id(self.page_id).z

        def adjacent(st):
            p = self.dungeon.page_by_id(st.ends[0].page)
            return p is not None and abs(p.z - z) == 1
        out = [st for st in self.dungeon.staircases
               if not st.finished and st.ends[0].page != self.page_id]
        return sorted(out, key=lambda st: (not adjacent(st), -st.id))

    def _default_finish_id(self):
        """The staircase opening the editor offers to finish: the newest unfinished one
        whose end A is one floor up or down, else None (the next click starts a new one)."""
        for st in self._finishable():
            a = self.dungeon.page_by_id(st.ends[0].page)
            if abs(a.z - self.dungeon.page_by_id(self.page_id).z) == 1:
                return st.id
            break
        return None

    def _cycle_finish(self):
        ids = [None] + [st.id for st in self._finishable()]
        i = ids.index(self.stair_finish_id) if self.stair_finish_id in ids else 0
        self.stair_finish_id = ids[(i + 1) % len(ids)]

    def _stair_snapshot(self):
        self._stair_undo.append([st.to_dict() for st in self.dungeon.staircases])

    def _undo_stairs(self):
        """Put the staircases back as they were before the last edit. The id counter is
        left alone, so an id handed out and undone is still never handed out again."""
        if not self._stair_undo:
            return
        self.dungeon.staircases[:] = [Staircase.from_dict(d) for d in self._stair_undo.pop()]
        self.stair_selected = None
        self.stair_moving = False
        self.stair_b_pending = None
        if self.stair_finish_id is not None:
            st = self.dungeon.staircase_by_id(self.stair_finish_id)
            if st is None or st.finished:
                self.stair_finish_id = self._default_finish_id()
        self.stair_message = "Undid a staircase edit."

    def _selected_stair(self):
        if self.stair_selected is None:
            return None, -1
        st = self.dungeon.staircase_by_id(self.stair_selected[0])
        i = self.stair_selected[1]
        if st is None or i >= len(st.ends) or st.ends[i].page != self.page_id:
            self.stair_selected = None
            return None, -1
        return st, i

    def _stair_click(self, cell, place=False):
        """A left click with the Staircase tool on ``cell``: move the selected end there
        (after [M]), select the end already on the cell (cycling through a shared
        landing), or place an end. ``place`` (Shift+click) places even on a cell that
        already holds an end, so two staircases can share a landing (D2)."""
        if not self._stairs_ok():
            self.stair_message = ("Staircases need a dungeon: Dungeon → "
                                  "New Dungeon or Open Dungeon.")
            return
        self._ensure_stair_ghosts()
        c = (int(cell.col), int(cell.row))
        if self.stair_b_pending is not None:
            self._place_end_b(c)
            return
        if self.stair_moving:
            st, i = self._selected_stair()
            self.stair_moving = False
            if st is not None:
                self._stair_snapshot()
                st.ends[i].cell = c
                self.stair_message = f"Moved {st.name}'s end {'AB'[i]} to {c}."
            return
        here = self.dungeon.staircase_ends_at(self.page_id, c)
        if here and not place:
            keys = [(st.id, i) for st, i in here]
            k = keys.index(self.stair_selected) + 1 if self.stair_selected in keys else 0
            self.stair_selected = keys[k % len(keys)]
            self.stair_message = ""
            return
        self._stair_snapshot()
        if self.stair_finish_id is not None:
            try:
                st = self.dungeon.finish_staircase(self.stair_finish_id, self.page_id, c)
            except ValueError as e:
                self._stair_undo.pop()
                self.stair_message = f"Refused: {e}."
                return
            self.stair_selected = (st.id, 1)
            self.stair_finish_id = self._default_finish_id()
            self.stair_message = f"{st.name} finished: it joins {st.ends[0].page} and {self.page_id}."
        else:
            st = self.dungeon.new_staircase(self.page_id, c)
            self.stair_selected = (st.id, 0)
            z = self.dungeon.page_by_id(self.page_id).z
            if self.stair_ghost_dir is not None and self.stair_ghosts:
                self.stair_b_pending = st.id
                self.stair_message = (f"{st.name}: end A placed. Click end B on floor "
                                      f"{z + self.stair_ghost_dir} (faded); right-click "
                                      f"leaves it unfinished.")
            else:
                self.stair_message = (f"{st.name}: end A placed. Right-click it to link it "
                                      f"to an unfinished staircase on floor {z - 1} or "
                                      f"{z + 1}.")

    # ── The other floor, faded in (D23) ─────────────────────────────────
    def _ghost_floor(self, direction):
        """(ghosts, skipped) of floor z + ``direction``, loaded once per editor visit;
        None when there is no such floor (or no loader)."""
        if direction not in self._ghost_cache:
            z = self.dungeon.page_by_id(self.page_id).z + direction
            self._ghost_cache[direction] = (self.ghost_loader(z)
                                            if self.ghost_loader is not None else None)
        return self._ghost_cache[direction]

    def _set_stair_ghost(self, direction):
        loaded = self._ghost_floor(direction) if direction is not None else None
        if loaded is None:
            self.stair_ghost_dir, self.stair_ghosts, self.stair_ghost_skipped = None, [], []
        else:
            self.stair_ghost_dir = direction
            self.stair_ghosts, self.stair_ghost_skipped = loaded
        if self.stair_b_pending is not None:
            st = self.dungeon.staircase_by_id(self.stair_b_pending)
            if st is None or st.finished or not self.stair_ghosts:
                self.stair_b_pending = None

    def _ensure_stair_ghosts(self):
        """The first time the Staircase tool is used this visit, fade in a floor: the one
        holding end A of the staircase offered to finish, else the floor below, else the
        floor above."""
        if self._ghost_init or not self._stairs_ok() or self.ghost_loader is None:
            return
        self._ghost_init = True
        order = [-1, 1]
        if self.stair_finish_id is not None:
            st = self.dungeon.staircase_by_id(self.stair_finish_id)
            a = self.dungeon.page_by_id(st.ends[0].page) if st is not None else None
            z = self.dungeon.page_by_id(self.page_id).z
            if a is not None and a.z - z == 1:
                order = [1, -1]
        for d in order:
            if self._ghost_floor(d) is not None:
                self._set_stair_ghost(d)
                return

    def _cycle_stair_ghost(self):
        """[Tab]: floor below → floor above → off, skipping a floor that isn't there."""
        self._ensure_stair_ghosts()
        order = [-1, 1, None]
        i = order.index(self.stair_ghost_dir)
        for k in range(1, 4):
            d = order[(i + k) % 3]
            if d is None or self._ghost_floor(d) is not None:
                self._set_stair_ghost(d)
                break
        if self.stair_ghost_dir is None:
            self.stair_message = "Other floor hidden."
        else:
            z = self.dungeon.page_by_id(self.page_id).z + self.stair_ghost_dir
            self.stair_message = f"Showing floor {z} faded in."

    def _arm_end_b(self):
        """[B]: place end B of the selected unfinished staircase on the faded floor."""
        st, i = self._selected_stair()
        if st is None or st.finished:
            self.stair_message = "Select an unfinished staircase's end first."
            return
        self._ensure_stair_ghosts()
        if self.stair_ghost_dir is None or not self.stair_ghosts:
            self.stair_message = "No floor faded in: [Tab] shows the floor below / above."
            return
        self.stair_b_pending = st.id
        self.stair_moving = False
        z = self.dungeon.page_by_id(self.page_id).z + self.stair_ghost_dir
        self.stair_message = f"Click end B of {st.name} on floor {z} (faded)."

    def _cancel_end_b(self):
        st = self.dungeon.staircase_by_id(self.stair_b_pending)
        self.stair_b_pending = None
        if st is not None:
            self.stair_message = f"{st.name} left unfinished: end B not placed."

    def _place_end_b(self, c):
        """Put end B of ``stair_b_pending`` on the faded floor's page under cell ``c``."""
        sid = self.stair_b_pending
        st = self.dungeon.staircase_by_id(sid)
        if st is None or st.finished:
            self.stair_b_pending = None
            return
        here = self.dungeon.page_by_id(self.page_id)
        hit = ghost_cell_at(self.stair_ghosts, here.origin, c)
        z = here.z + (self.stair_ghost_dir or 0)
        if hit is None:
            self.stair_message = (f"No map of floor {z} under {c}: click inside a faded "
                                  f"page (right-click leaves {st.name} unfinished).")
            return
        page_id, cell = hit
        self._stair_snapshot()
        try:
            self.dungeon.finish_staircase(sid, page_id, cell)
        except ValueError as e:
            self._stair_undo.pop()
            self.stair_message = f"Refused: {e}."
            return
        self.stair_b_pending = None
        if self.stair_finish_id == sid:
            self.stair_finish_id = self._default_finish_id()
        self.stair_selected = (sid, 0) if st.ends[0].page == self.page_id else None
        self.stair_message = (f"{st.name} finished: end B on {page_id} {cell}, "
                              f"floor {z}.")

    def _draw_ghost_floor(self, canvas):
        """The faded floor under this page, cell for cell (Align Floor's renderer)."""
        if not self.stair_ghosts or self.bm is None:
            return
        here = self.dungeon.page_by_id(self.page_id)
        draw_ghosts(canvas, self.stair_ghosts,
                    (self.bm.v_line_positions, self.bm.h_line_positions), here.origin,
                    self.grid_scale, (0, 0), canvas.get_rect(), font=self.font_sm)

    def _draw_ghost_stairs(self, canvas, v, h, size):
        """The faded floor's staircase ends, faded, on this page's cells."""
        here = self.dungeon.page_by_id(self.page_id)
        for g in self.stair_ghosts:
            for st, i in self.dungeon.staircase_ends_on(g.page_id):
                c = int(g.origin[0]) + st.ends[i].cell[0] - here.gx
                r = int(g.origin[1]) + st.ends[i].cell[1] - here.gy
                if not (0 <= c < len(v) - 1 and 0 <= r < len(h) - 1):
                    continue
                d = self.dungeon.staircase_direction(st, i)
                glyph = pygame.Surface((size, size), pygame.SRCALPHA)
                draw_stair_glyph(glyph, 0, 0, size, directions=(d,) if d else (),
                                 ids=[st.id], font_sm=self.font_sm)
                glyph.set_alpha(150)
                canvas.blit(glyph, (v[c], h[r]))
                pygame.draw.rect(canvas, GHOST_STAIR, pygame.Rect(v[c], h[r], size, size), 2)

    def _link_candidates(self, st):
        """Unfinished staircases ``st`` (unfinished) could link to: end A one floor up
        or down from ``st``'s, nearest floor first (below before above), then by id."""
        here = self.dungeon.page_by_id(st.ends[0].page)
        out = []
        for other in self.dungeon.staircases:
            if other.id == st.id or other.finished:
                continue
            p = self.dungeon.page_by_id(other.ends[0].page)
            if p is not None and here is not None and abs(p.z - here.z) == 1:
                out.append((p.z, other.id, other, p))
        return [(o, p) for _, _, o, p in sorted(out, key=lambda t: (t[0], t[1]))]

    def _stair_menu(self, cell, anchor):
        """Right-click with the Staircase tool: select the end on ``cell`` and open the
        app's popup for it — Link to an unfinished staircase one floor up or down (an
        unfinished end), or Go to / Unlink (a finished one). False when ``cell`` holds
        no end, so the right-click deselects as before."""
        if not self._stairs_ok() or self.ask_menu is None:
            return False
        c = (int(cell.col), int(cell.row))
        here = self.dungeon.staircase_ends_at(self.page_id, c)
        if not here:
            return False
        keys = [(st.id, i) for st, i in here]
        if self.stair_selected not in keys:
            self.stair_selected = keys[0]
        named = len(here) > 1           # a shared landing: say which staircase each row is
        options = []
        for st, i in here:
            who = f"{st.name}: " if named else ""
            if st.finished:
                other = st.other_end(i)
                p = self.dungeon.page_by_id(other.page)
                where = f"floor {p.z} {tuple(other.cell)}" if p is not None else other.page
                if self.on_stair_goto is not None:
                    options.append((f"{who}Go to linked end ({where})",
                                    lambda s=st.id, e=1 - i: self.on_stair_goto(s, e)))
                options.append((f"{who}Unlink from {where}",
                                lambda s=st.id, e=i: self._unlink_stair(s, e)))
                continue
            for other, p in self._link_candidates(st):
                label = f" — {other.label}" if other.label else ""
                options.append((f"{who}Link to {other.name}, floor {p.z} "
                                f"{tuple(other.ends[0].cell)}{label}",
                                lambda s=st.id, o=other.id: self._link_stair(s, o)))
        if not options:
            z = self.dungeon.page_by_id(self.page_id).z
            self.stair_message = (f"No unfinished staircase on floor {z - 1} or {z + 1} "
                                  f"to link to: place one there first.")
            return True
        sel = self.dungeon.staircase_by_id(self.stair_selected[0])
        z = self.dungeon.page_by_id(self.page_id).z
        title = sel.name if not named else f"Staircases at {c}"
        self.ask_menu(f"{title} (floor {z})", options, anchor)
        return True

    def _link_stair(self, sid, other_sid):
        self._stair_snapshot()
        try:
            st = self.dungeon.link_staircases(sid, other_sid)
        except ValueError as e:
            self._stair_undo.pop()
            self.stair_message = f"Refused: {e}."
            return
        self.stair_selected = (st.id, 0)
        if self.stair_finish_id in (sid, other_sid):
            self.stair_finish_id = self._default_finish_id()
        b = st.ends[1]
        self.stair_message = (f"Linked: {st.name} now joins {st.ends[0].page} and "
                              f"{b.page} {tuple(b.cell)} (Staircase {other_sid} merged in).")

    def _unlink_stair(self, sid, keep_end):
        self._stair_snapshot()
        try:
            new = self.dungeon.unlink_staircase(sid, keep_end)
        except ValueError as e:
            self._stair_undo.pop()
            self.stair_message = f"Refused: {e}."
            return
        st = self.dungeon.staircase_by_id(sid)
        self.stair_selected = (sid, 0)
        self.stair_message = (f"Unlinked: {st.name} is unfinished here; the far end is now "
                              f"{new.name} on {new.ends[0].page}.")

    def _delete_selected_stair(self):
        st, _ = self._selected_stair()
        if st is None:
            return
        self._stair_snapshot()
        self.dungeon.remove_staircase(st.id)
        self.stair_selected = None
        self.stair_moving = False
        if self.stair_b_pending == st.id:
            self.stair_b_pending = None
        if self.stair_finish_id == st.id:
            self.stair_finish_id = self._default_finish_id()
        self.stair_message = f"Deleted {st.name} (both ends)."

    def _edit_selected_stair_text(self, field):
        """Rename (``field`` "name") or relabel (``field`` "label") the selected
        staircase through the app's prompt. An empty label clears it; a name can't be
        empty."""
        st, _ = self._selected_stair()
        if st is None or self.ask_text is None:
            return
        sid = st.id

        def commit(text):
            target = self.dungeon.staircase_by_id(sid)
            text = (text or "").strip()
            if target is None or getattr(target, field) == text:
                return
            self._stair_snapshot()
            setattr(target, field, text)
        title = f"Rename {st.name}" if field == "name" else f"Label for {st.name} (empty clears)"
        self.ask_text(getattr(st, field), commit, title, field == "label")

    def _stair_key(self, event):
        """Staircase-tool keys; True when ``event`` was one of them."""
        if not self._stairs_ok():
            return False
        k = event.key
        if k == pygame.K_z and event.mod & pygame.KMOD_CTRL:
            self._undo_stairs()
            return True
        if k == pygame.K_f:
            self.stair_moving = False
            self.stair_b_pending = None
            self._cycle_finish()
            return True
        if k == pygame.K_TAB:
            self._cycle_stair_ghost()
            return True
        if k == pygame.K_b:
            self._arm_end_b()
            return True
        has_sel = self._selected_stair()[0] is not None
        if k == pygame.K_m and has_sel:
            self.stair_moving = not self.stair_moving
            return True
        if k == pygame.K_n and has_sel:
            self._edit_selected_stair_text("name")
            return True
        if k == pygame.K_l and has_sel:
            self._edit_selected_stair_text("label")
            return True
        if k in (pygame.K_DELETE, pygame.K_BACKSPACE) and has_sel:
            self._delete_selected_stair()
            return True
        return False

    def _draw_staircases(self, canvas, v, h, size):
        by_cell = {}
        for st, i in self.dungeon.staircase_ends_on(self.page_id):
            by_cell.setdefault(st.ends[i].cell, []).append((st, i))
        for (c, r), ends in by_cell.items():
            if c >= len(v) or r >= len(h):
                continue
            dirs = [self.dungeon.staircase_direction(st, i) for st, i in ends]
            draw_stair_glyph(canvas, v[c], h[r], size,
                             directions=tuple(d for d in dirs if d is not None),
                             ids=[st.id for st, _ in ends], font_sm=self.font_sm)
        st, i = self._selected_stair()
        if st is not None:
            c, r = st.ends[i].cell
            if c < len(v) and r < len(h):
                colour = (255, 140, 60) if self.stair_moving else (90, 230, 255)
                pygame.draw.rect(canvas, colour, pygame.Rect(v[c], h[r], size, size), 3)

    def _stair_hud_lines(self):
        """(text, colour) lines under the tool list while the Staircase tool is on."""
        if not self._stairs_ok():
            return [("Staircase: needs a dungeon (Dungeon → New Dungeon "
                     "or Open Dungeon)", (230, 140, 140))]
        d = self.dungeon
        z = d.page_by_id(self.page_id).z
        st, i = self._selected_stair()
        pend = (d.staircase_by_id(self.stair_b_pending)
                if self.stair_b_pending is not None else None)
        if pend is not None:
            nxt = (f"Next click: end B of {pend.name} on floor "
                   f"{z + (self.stair_ghost_dir or 0)} (faded) — right-click: leave it "
                   f"unfinished")
        elif self.stair_moving and st is not None:
            nxt = f"Next click: move {st.name}'s end {'AB'[i]} here ([M] cancels)"
        elif self.stair_finish_id is not None:
            fin = d.staircase_by_id(self.stair_finish_id)
            a = d.page_by_id(fin.ends[0].page) if fin is not None else None
            where = f" (end A on {a.id}, floor {a.z})" if a is not None else ""
            nxt = f"Next click: finish {fin.name if fin else '?'}{where}"
        else:
            nxt = f"Next click: end A of a new staircase (Staircase {d.next_staircase_id})"
        lines = [(nxt, (220, 200, 120))]
        if self.stair_ghost_dir is not None:
            gz = z + self.stair_ghost_dir
            pages = ", ".join(g.page_id for g in self.stair_ghosts) or "no usable page"
            ghost = f"Faded in: floor {gz} ({pages})"
            if self.stair_ghost_skipped:
                ghost += f"; no grid: {', '.join(self.stair_ghost_skipped)}"
            lines.append((ghost + "   [Tab] below / above / off", GHOST_STAIR))
        elif self.ghost_loader is not None:
            lines.append(("No other floor faded in   [Tab] below / above", (170, 170, 170)))
        if st is not None:
            label = f" ({st.label})" if st.label else ""
            other = st.other_end(i)
            if other is None:
                to = "unfinished"
            else:
                p = d.page_by_id(other.page)
                to = (f"to {other.page} {tuple(other.cell)}, floor {p.z}"
                      if p is not None else "to a missing page")
            lines.append((f"Selected: {st.name}{label}, end {'AB'[i]} on floor {z}, {to}",
                          (90, 230, 255)))
        lines.append(("Click an end to select it (again: the next one on a shared cell); "
                      "Ctrl+drag an end to move it; Shift+click places on an end",
                      (170, 170, 170)))
        lines.append(("[F] new / finish  [B] end B on the faded floor  [M] move end  "
                      "[N] rename  [L] label  [Del] delete  [Ctrl+Z] undo",
                      (170, 170, 170)))
        lines.append(("[Right click] an end: link to floor above / below, unlink, go to "
                      "its other end; elsewhere: deselect", (170, 170, 170)))
        if self.stair_message:
            lines.append((self.stair_message, (255, 230, 140)))
        return lines

    # ── Edge tool ────────────────────────────────────────────────────────
    # An edge is keyed (c, r, "E"|"S"): the east or south side of cell (c, r), as in the
    # terrain file's edge_overrides. Edges on the map's border are never wall keys: the
    # map edge blocks already. A door may sit on the border (``border=True``): it is the
    # way through to the abutting page (see border_link_target).

    def _edge_ok(self, c, r, s, border=False):
        cols, rows = self.bm.grid_cols, self.bm.grid_rows
        lo = -1 if border else 0
        if s == "E":
            return lo <= c < cols - (0 if border else 1) and 0 <= r < rows
        return 0 <= c < cols and lo <= r < rows - (0 if border else 1)

    def _nearest_vertex(self, pos):
        """(i, j): the grid-line crossing nearest ``pos`` (map px)."""
        v, h, _ = self._grid()
        i = min(range(len(v)), key=lambda k: abs(v[k] - pos[0]))
        j = min(range(len(h)), key=lambda k: abs(h[k] - pos[1]))
        return i, j

    def _edge_run(self, start, end, border=False):
        """The edges along one grid line, from the crossing nearest ``start`` to the one
        nearest ``end``, ordered from the start. The line is the drag's dominant axis.
        ``border`` admits the page's outer lines (doors only)."""
        (i0, j0), (i1, j1) = self._nearest_vertex(start), self._nearest_vertex(end)
        if abs(i1 - i0) >= abs(j1 - j0):
            step = 1 if i1 >= i0 else -1
            keys = [(i if step > 0 else i - 1, j0 - 1, "S") for i in range(i0, i1, step)]
        else:
            step = 1 if j1 >= j0 else -1
            keys = [(i0 - 1, j if step > 0 else j - 1, "E") for j in range(j0, j1, step)]
        return [k for k in keys if self._edge_ok(*k, border=border)]

    def _nearest_edge(self, pos, border=False):
        """The edge of the cell under ``pos`` whose grid line is closest, or None.
        ``border`` admits the page's outer lines (doors only)."""
        cell = self._pos_to_cell(pos)
        if cell is None:
            return None
        v, h, _ = self._grid()
        c, r = cell.col, cell.row
        x, y = pos
        sides = [(x - v[c], (c - 1, r, "E")), (v[c + 1] - x, (c, r, "E")),
                 (y - h[r], (c, r - 1, "S")), (h[r + 1] - y, (c, r, "S"))]
        for _d, key in sorted(sides, key=lambda t: t[0]):
            if self._edge_ok(*key, border=border):
                return key
        return None

    def _edges_in_box(self, rect):
        """Every edge whose midpoint lies in ``rect`` (map px, edges inclusive)."""
        v, h, _ = self._grid()
        inside = lambda x, y: rect.left <= x <= rect.right and rect.top <= y <= rect.bottom
        keys = []
        for c in range(self.bm.grid_cols):
            for r in range(self.bm.grid_rows):
                if inside(v[c + 1], (h[r] + h[r + 1]) / 2) and self._edge_ok(c, r, "E"):
                    keys.append((c, r, "E"))
                if inside((v[c] + v[c + 1]) / 2, h[r + 1]) and self._edge_ok(c, r, "S"):
                    keys.append((c, r, "S"))
        return keys

    def _is_edge_wall(self, key):
        c, r, s = key
        side = rpg.EdgeSide.East if s == "E" else rpg.EdgeSide.South
        return self.bm.is_edge_wall(rpg.Cell(c, r), side)

    def _set_edges(self, keys, on):
        """Record ``keys`` as added (``on``) or removed in the overrides, keeping the two
        lists disjoint, and let the app re-detect. Removing first drops the keys from
        "add" and re-detects; only what is still a wall then goes into "remove", so
        un-drawing a hand-added edge, or a box over open floor, records nothing."""
        if not keys:
            return
        ov = self.edge_overrides
        add = [tuple(e) for e in ov.get("add", [])]
        rem = [tuple(e) for e in ov.get("remove", [])]
        keys = list(dict.fromkeys(keys))
        keyset = set(keys)
        snapshot = {"add": [list(e) for e in add], "remove": [list(e) for e in rem],
                    "review": [list(e) for e in self.edge_review]}
        if on:
            new_rem = [e for e in rem if e not in keyset]
            new_add = add + [k for k in keys if k not in set(add)]
        else:
            new_add = [e for e in add if e not in keyset]
            new_rem = rem
            if new_add != add:
                ov["add"] = [list(e) for e in new_add]
                self._edges_changed()
            new_rem = rem + [k for k in keys if k not in set(rem) and self._is_edge_wall(k)]
        if new_add == add and new_rem == rem:
            return
        self._edge_undo.append(snapshot)
        # An edited edge has been decided: it stops being blue.
        self.edge_review[:] = [e for e in self.edge_review if tuple(e) not in keyset]
        ov["add"] = [list(e) for e in new_add]
        ov["remove"] = [list(e) for e in new_rem]
        if new_rem != rem or on:
            self._edges_changed()

    def _edges_changed(self):
        if self.on_edges_changed:
            self.on_edges_changed()

    def _undo_edges(self):
        if not self._edge_undo:
            return
        prev = self._edge_undo.pop()
        self.edge_overrides["add"] = prev["add"]
        self.edge_overrides["remove"] = prev["remove"]
        if "review" in prev:
            self.edge_review[:] = prev["review"]
        self._edges_changed()

    def _accept_review(self):
        """[Y]: keep every remaining blue edge as it is now and stop flagging them."""
        if not self.edge_review:
            return
        ov = self.edge_overrides
        self._edge_undo.append({"add": [list(e) for e in ov.get("add", [])],
                                "remove": [list(e) for e in ov.get("remove", [])],
                                "review": [list(e) for e in self.edge_review]})
        self.edge_review[:] = []
        self._edges_changed()

    def _draw_edge_review(self, canvas):
        """Blue: edges where the carried floor and this image's detection disagree.
        Solid where the edge is a wall now (the other floor has it, detection missed it);
        dashed where it is open (detection found it, the other floor doesn't have it)."""
        if not self.edge_review or not self.bm or not self.bm.v_line_positions \
                or not self.bm.h_line_positions:
            return
        blue = (40, 140, 255)
        for e in self.edge_review:
            key = (int(e[0]), int(e[1]), e[2])
            if not self._edge_ok(*key):
                continue
            a, b = self._edge_segment(key)
            if self._is_edge_wall(key):
                pygame.draw.line(canvas, blue, a, b, 5)
                continue
            self._draw_dashed(canvas, blue, a, b, 4)

    @staticmethod
    def _draw_dashed(canvas, colour, a, b, width, n=4):
        """``n`` dashes from ``a`` to ``b`` (one grid edge)."""
        for k in range(n):
            t0, t1 = k / n, (k + 0.5) / n
            pygame.draw.line(canvas, colour,
                             (a[0] + (b[0] - a[0]) * t0, a[1] + (b[1] - a[1]) * t0),
                             (a[0] + (b[0] - a[0]) * t1, a[1] + (b[1] - a[1]) * t1), width)

    def _edge_drag_preview(self):
        """(keys, on) the held drag would write: a run, a single edge, or a box."""
        button, start, end = self.edge_drag
        if button == 3:
            box = self._edges_in_box(self._drag_rect(start, end))
            return [k for k in box if self._is_edge_wall(k)], False
        run = self._edge_run(start, end)
        if not run:
            e = self._nearest_edge(start)
            run = [e] if e else []
        return run, (not self._is_edge_wall(run[0])) if run else True

    @staticmethod
    def _drag_rect(a, b):
        return pygame.Rect(min(a[0], b[0]), min(a[1], b[1]), abs(b[0] - a[0]), abs(b[1] - a[1]))

    def _finish_edge_drag(self):
        """Release: a left drag adds the run, or removes it when its first edge is
        already a wall; a left click toggles the nearest edge; a right drag erases the
        box."""
        button, start, end = self.edge_drag
        keys, on = self._edge_drag_preview()
        self.edge_drag = None
        # A right-drag box also settles the blue edges in it: its walls are erased, and the
        # open (dashed) ones stay open, so nothing in the box needs a decision any more.
        inbox = set()
        if button == 3 and self.edge_review:
            inbox = set(self._edges_in_box(self._drag_rect(start, end)))
        flagged = [e for e in self.edge_review if (int(e[0]), int(e[1]), e[2]) in inbox]
        if keys:
            self._set_edges(keys, on)       # its undo snapshot holds the blue list too
        elif flagged:
            ov = self.edge_overrides
            self._edge_undo.append({"add": [list(e) for e in ov.get("add", [])],
                                    "remove": [list(e) for e in ov.get("remove", [])],
                                    "review": [list(e) for e in self.edge_review]})
        if flagged:
            self.edge_review[:] = [e for e in self.edge_review
                                   if (int(e[0]), int(e[1]), e[2]) not in inbox]

    def _edge_segment(self, key):
        v, h, _ = self._grid()
        c, r, s = key
        if s == "E":
            return (v[c + 1], h[r]), (v[c + 1], h[r + 1])
        return (v[c], h[r + 1]), (v[c + 1], h[r + 1])

    def _draw_edge_tool(self, canvas):
        """Hand-added edges in orange; the held drag's run (green to add, white to
        remove) or erase box."""
        if not self.bm or not self.bm.v_line_positions or not self.bm.h_line_positions:
            return
        for e in self.edge_overrides.get("add", []):
            key = (int(e[0]), int(e[1]), e[2])
            if self._edge_ok(*key) and self._is_edge_wall(key):
                pygame.draw.line(canvas, (255, 150, 40), *self._edge_segment(key), 3)
        if self.edge_drag is None:
            return
        keys, on = self._edge_drag_preview()
        if self.edge_drag[0] == 3:
            rect = self._drag_rect(self.edge_drag[1], self.edge_drag[2])
            s = pygame.Surface((max(1, rect.w), max(1, rect.h)), pygame.SRCALPHA)
            s.fill((230, 80, 80, 60))
            canvas.blit(s, rect.topleft)
            pygame.draw.rect(canvas, (230, 80, 80), rect, 2)
        colour = (90, 230, 120) if on else (245, 245, 245)   # blue is the review colour
        for key in keys:
            pygame.draw.line(canvas, colour, *self._edge_segment(key), 5)
        if self.edge_drag[0] == 3 and self.edge_review:
            # The open (dashed) blue edges the box will settle: white dashes over them.
            inbox = set(self._edges_in_box(rect))
            for e in self.edge_review:
                key = (int(e[0]), int(e[1]), e[2])
                if key in inbox and not self._is_edge_wall(key):
                    self._draw_dashed(canvas, (245, 245, 245), *self._edge_segment(key), 5)

    # ── Edge doors ───────────────────────────────────────────────────────
    def _edge_doors(self):
        """True when Door mode places doors on grid lines (the Edge tool's conditions)."""
        return bool(self.edges_enabled and self.bm and self.bm.v_line_positions
                    and self.bm.h_line_positions)

    def _door_edge_keys(self, start, end):
        """The edges a door dragged from ``start`` to ``end`` spans: the run along the
        grid line, or the nearest edge for a click, at most MAX_DOOR_WIDTH long. The
        page's outer line counts: a door there leads to the abutting page."""
        keys = self._edge_run(start, end, border=True)
        if not keys:
            e = self._nearest_edge(start, border=True)
            keys = [e] if e else []
        return keys[:self.MAX_DOOR_WIDTH]

    def _place_edge_door(self, start, end):
        """Place an edge door from the current lock settings. A click (or one-edge
        drag) on an existing edge door removes it; a click on a cell door removes that,
        so old cell doors can still be cleared on a drawn map."""
        keys = self._door_edge_keys(start, end)
        if not keys:
            return
        if len(keys) == 1:
            di = self.bm.door_at_edge(rpg.Cell(keys[0][0], keys[0][1]),
                                      rpg.EdgeSide.East if keys[0][2] == "E" else rpg.EdgeSide.South)
            if di < 0:
                cell = self._pos_to_cell(start)
                di = self.bm.door_at(cell) if cell is not None else -1
                if di >= 0:
                    self.door_links.pop(door_link_key(self.bm.doors[di].cells), None)
            if di >= 0:
                self.bm.remove_door(self.bm.doors[di].id)
                self._edges_changed()       # re-detect: the outside flood stops at doors
                return
        did = self.bm.add_edge_door([edge_from_key(k) for k in keys], False, self.door_locked,
                                    self.door_lock_dc, self.door_arcane, self.door_break_dc)
        if self.door_secret:
            self.bm.set_door_secret(did, True)
        self._edges_changed()

    def _apply_terrain_to_selection(self):
        """Convert screen rect to grid cells and add terrain region, snapped to grid."""
        if not self.selection_rect or not self.map_surf:
            return

        # Snap to grid if BattleMap is available
        x = self.selection_rect.x
        y = self.selection_rect.y
        w = self.selection_rect.w
        h = self.selection_rect.h

        if self.bm and self.bm.v_line_positions and self.bm.h_line_positions:
            # Snap to actual grid lines from BattleMap
            v_lines, h_lines, _ = self._grid()

            # Find snapped X: grid line at or before x, and after x+w
            snapped_x = 0
            for vline in v_lines:
                if vline <= x:
                    snapped_x = vline
                else:
                    break

            snapped_end_x = snapped_x
            for vline in v_lines:
                if vline >= x + w:
                    snapped_end_x = vline
                    break
                snapped_end_x = vline

            # Find snapped Y: grid line at or before y, and after y+h
            snapped_y = 0
            for hline in h_lines:
                if hline <= y:
                    snapped_y = hline
                else:
                    break

            snapped_end_y = snapped_y
            for hline in h_lines:
                if hline >= y + h:
                    snapped_end_y = hline
                    break
                snapped_end_y = hline

            x = snapped_x
            y = snapped_y
            w = snapped_end_x - snapped_x
            h = snapped_end_y - snapped_y

        # Apply terrain type to actual grid cells in BattleMap
        if self.bm and self.selected_type in self.terrain_type_map:
            terrain_type = self.terrain_type_map[self.selected_type]
            v_lines, h_lines, _ = self._grid()

            if v_lines and h_lines:
                # Find grid cells within the selection using binary search
                import bisect
                # Find starting column: grid line at or before x
                start_col = max(0, bisect.bisect_right(v_lines, x) - 1)
                # Find ending column: grid line at or after x+w
                end_col = min(self.bm.grid_cols, bisect.bisect_left(v_lines, x + w))

                # Find starting row: grid line at or before y
                start_row = max(0, bisect.bisect_right(h_lines, y) - 1)
                # Find ending row: grid line at or after y+h
                end_row = min(self.bm.grid_rows, bisect.bisect_left(h_lines, y + h))

                # Set terrain type for each cell
                print(f"[TerrainEditor] Setting {self.selected_type} terrain from ({start_col},{start_row}) to ({end_col-1},{end_row-1})")
                for col in range(start_col, end_col):
                    for row in range(start_row, end_row):
                        self.bm.set_terrain_type(rpg.Cell(col, row), terrain_type)
                        # Verify it was set
                        check_type = self.bm.get_terrain_type(rpg.Cell(col, row))
                        print(f"[TerrainEditor] Set terrain at ({col},{row}) to {self.selected_type} (verified: {check_type})")

        region = {
            "type": self.selected_type,
            "x": x,
            "y": y,
            "width": w,
            "height": h,
            "multiplier": self.difficulty_mult if self.selected_type == "Difficult Terrain" else 0.0
        }
        self.terrain_regions.append(region)

    def _draw_detected(self, canvas):
        """The detector's result, as on the main map: blocked cells shaded, edge walls red."""
        if not self.bm:
            return
        v, h, _ = self._grid()
        if not v or not h:
            return
        shade = pygame.Surface(canvas.get_size(), pygame.SRCALPHA)
        for cell in self.bm.disallowed_cells:
            c, r = cell.col, cell.row
            if c + 1 < len(v) and r + 1 < len(h):
                shade.fill(COL_BLOCKED, pygame.Rect(v[c], h[r], v[c + 1] - v[c], h[r + 1] - h[r]))
        canvas.blit(shade, (0, 0))
        red = (200, 60, 60)
        for e in self.bm.edge_walls:
            c, r = e.cell.col, e.cell.row
            if c + 1 >= len(v) or r + 1 >= len(h):
                continue
            if e.side == rpg.EdgeSide.East:
                pygame.draw.line(canvas, red, (v[c + 1], h[r]), (v[c + 1], h[r + 1]), 3)
            else:
                pygame.draw.line(canvas, red, (v[c], h[r + 1]), (v[c + 1], h[r + 1]), 3)

    def _blit_view(self, screen, canvas):
        """Blit the visible part of ``canvas`` into the viewport at the current zoom.

        Only the visible sub-rect is scaled, so the cost is bounded by the viewport
        size however far in the view is zoomed. The viewport is cleared first: the
        app's own map is drawn underneath at its own pan, and must not show through
        where the editor's map has been panned away."""
        vp = self._viewport
        screen.fill(COL_BG, vp)
        z = self.view_zoom
        px, py = self.view_pan
        cw, ch = canvas.get_size()
        x0 = max(0, math.floor((vp.left - px) / z))
        y0 = max(0, math.floor((vp.top - py) / z))
        x1 = min(cw, math.ceil((vp.right - px) / z))
        y1 = min(ch, math.ceil((vp.bottom - py) / z))
        if x1 <= x0 or y1 <= y0:
            return
        src = canvas.subsurface(pygame.Rect(x0, y0, x1 - x0, y1 - y0))
        dest = self._to_screen((x0, y0))
        if z != 1.0:
            end = self._to_screen((x1, y1))
            src = pygame.transform.smoothscale(src, (max(1, end[0] - dest[0]),
                                                     max(1, end[1] - dest[1])))
        prev_clip = screen.get_clip()
        screen.set_clip(vp)
        screen.blit(src, dest)
        screen.set_clip(prev_clip)

    HUD_BACK = (0, 0, 0, 200)   # behind every editor text line: legible on any map art

    def _hud_text(self, screen, text, colour, pos):
        """One line of editor HUD text on a near-opaque black backing, so light text
        stays readable over pale map art."""
        surf = self.font_sm.render(text, True, colour)
        pad = 3
        back = pygame.Surface((surf.get_width() + 2 * pad, surf.get_height() + 2), pygame.SRCALPHA)
        back.fill(self.HUD_BACK)
        screen.blit(back, (pos[0] - pad, pos[1] - 1))
        screen.blit(surf, pos)

    def draw(self, screen):
        """Draw the terrain editor UI."""
        if not self.active or not self.map_surf:
            return

        # The map and everything on it is drawn in map-surface px onto ``canvas``,
        # then the visible part is scaled into the viewport (_blit_view); the HUD
        # text below goes straight to the screen, unzoomed.
        self._viewport = pygame.Rect(0, 0, max(1, screen.get_width() - PANEL_W),
                                     screen.get_height())
        surf_size = self.map_surf.get_size()
        if self._canvas is None or self._canvas.get_size() != surf_size:
            self._canvas = pygame.Surface(surf_size, 0, 32)
        canvas = self._canvas
        canvas.blit(self.map_surf, (0, 0))
        if self.selected_type == "Staircase" and self._stairs_ok():
            self._ensure_stair_ghosts()
            self._draw_ghost_floor(canvas)
        self._draw_detected(canvas)
        self._draw_edge_review(canvas)
        if self.selected_type == "Edge":
            self._draw_edge_tool(canvas)

        # Draw terrain overlays
        for i, region in enumerate(self.terrain_regions):
            # Handle both old structure (x,y,width,height) and new structure (cells)
            if "cells" in region:
                # Concentration terrain - skip in editor (only show permanent terrain)
                continue

            # Old structure for permanent terrain
            if "x" not in region or "y" not in region:
                continue
            rect = pygame.Rect(region["x"], region["y"], region["width"], region["height"])
            if region["type"] == "Wall":
                color = (0, 0, 0, 255)           # opaque black
            elif region["type"] == "Chasm":
                color = (128, 128, 128, 255)     # opaque grey
            elif region["type"] == "Water":
                color = (50, 100, 230, 128)      # blue, 50% transparent
            elif region["type"] == "Floor":
                color = (60, 200, 110, 70)       # green wash: detected walls cleared here
            else:  # Difficult Terrain
                color = (139, 90, 43, 128)       # brown, 50% transparent
            s = pygame.Surface((rect.w, rect.h), pygame.SRCALPHA)
            s.fill(color)
            canvas.blit(s, (rect.x, rect.y))

            # Highlight selected region with border
            if region["type"] == "Floor":
                pygame.draw.rect(canvas, (60, 200, 110), rect, 2)
            if i == self.selected_region_idx:
                pygame.draw.rect(canvas, (255, 255, 0), rect, 3)

        # Draw doors (source of truth is BattleMap.doors; editor mutates bm directly)
        if self.bm:
            v, h, size = self._grid()
            for door in self.bm.doors:
                if door.edges and v and h:
                    x, y, w, hh = edge_door_rect(door, lambda c, r: (v[c], h[r]), size,
                                                 grid=(self.bm.grid_cols, self.bm.grid_rows))
                    draw_door_glyph(canvas, x, y, size, door, self.font_sm, w=w, h=hh,
                                    linked=self._border_door_target(door) is not None)
                    continue
                cols = [c.col for c in door.cells]
                rows = [c.row for c in door.cells]
                if not cols or not v or not h:
                    continue
                min_col, max_col = min(cols), max(cols)
                min_row, max_row = min(rows), max(rows)
                if min_col < len(v) and min_row < len(h):
                    linked = door_link_key(door.cells) in self.door_links
                    draw_door_glyph(canvas, v[min_col], h[min_row], size, door, self.font_sm,
                                    w=(max_col - min_col + 1) * size,
                                    h=(max_row - min_row + 1) * size, linked=linked)
            # Draw ladders (Python-only cell objects; editor mutates self.ladders).
            for lad in self.ladders:
                cells = lad.get("cells", [])
                if not cells or not v or not h:
                    continue
                c, r = int(cells[0][0]), int(cells[0][1])
                if c < len(v) and r < len(h):
                    tz = lad.get("target", [0, 0, 0])[2]
                    z_here = int(getattr(self.bm, "z_level", 0) or 0)
                    draw_ladder_glyph(canvas, v[c], h[r], size,
                                      going_up=(tz > z_here), font_sm=self.font_sm)
            if self._stairs_ok() and v and h:
                if self.selected_type == "Staircase" and self.stair_ghosts:
                    self._draw_ghost_stairs(canvas, v, h, size)
                self._draw_staircases(canvas, v, h, size)
            # Where a dragged ladder / staircase end will land.
            drag = self.portal_drag
            if drag is not None and drag["cur"] != drag["start"] and v and h:
                c, r = drag["cur"]
                if c < len(v) and r < len(h):
                    blocked = (drag["kind"] == "ladder"
                               and self._ladder_index_at(c, r) >= 0)
                    colour = (230, 80, 80) if blocked else (255, 140, 60)
                    ghost = pygame.Surface((size, size), pygame.SRCALPHA)
                    ghost.fill((*colour, 90))
                    canvas.blit(ghost, (v[c], h[r]))
                    pygame.draw.rect(canvas, colour, pygame.Rect(v[c], h[r], size, size), 3)
            # Preview the in-progress door span while dragging.
            if self.door_edge_drag is not None:
                for key in self._door_edge_keys(*self.door_edge_drag):
                    pygame.draw.line(canvas, (210, 180, 90), *self._edge_segment(key), 7)
            if self.door_drag_start is not None and self.door_drag_end is not None:
                for cell in self._door_span_cells(self.door_drag_start, self.door_drag_end):
                    c, r = cell.col, cell.row
                    if v and h and c < len(v) and r < len(h):
                        prev = pygame.Surface((size, size), pygame.SRCALPHA)
                        prev.fill((210, 180, 90, 110))
                        canvas.blit(prev, (v[c], h[r]))
                        pygame.draw.rect(canvas, (210, 180, 90),
                                         pygame.Rect(v[c], h[r], size, size), 2)

        # Draw current selection preview
        if self.selection_rect:
            s = pygame.Surface((self.selection_rect.w, self.selection_rect.h), pygame.SRCALPHA)
            s.fill((200, 200, 200, 80))
            canvas.blit(s, (self.selection_rect.x, self.selection_rect.y))
            pygame.draw.rect(canvas, (200, 200, 200), self.selection_rect, 2)

        self._blit_view(screen, canvas)

        # Draw type selector UI
        sel_texts = [
            f"[1] Wall (black)",
            f"[2] Chasm (grey)",
            f"[3] Water (blue)",
            f"[4] Difficult Terrain (brown)",
            "[5] Door (click a grid line)" if self._edge_doors() else "[5] Door (click a cell)",
            f"[6] Ladder (click a cell)",
            f"[7] Floor (clears detected walls)",
            f"[8] Edge (Ctrl+drag along a grid line)",
            f"[9] Staircase (click a cell)",
        ]
        y = 10
        for text in sel_texts:
            self._hud_text(screen, text, (255, 255, 255), (10, y))
            y += 18

        # Current type highlight
        current_idx = {"Wall": 0, "Chasm": 1, "Water": 2,
                       "Difficult Terrain": 3, "Door": 4, "Ladder": 5,
                       "Floor": 6, "Edge": 7, "Staircase": 8}.get(self.selected_type, 3)
        pygame.draw.rect(screen, (255, 255, 100), pygame.Rect(8, 8 + current_idx*18, 175, 16), 2)

        if self.selected_type == "Ladder":
            dir_str = "UP (z+1)" if self.ladder_up else "DOWN (z-1)"
            self._hud_text(screen, f"Ladder travels: {dir_str}", (220, 200, 120),
                           (10, y + 10))
            self._hud_text(screen, "[U] toggle up/down  (click places; click again removes; "
                           "Ctrl+drag one to move it)", (170, 170, 170), (10, y + 28))
        elif self.selected_type == "Door":
            # Door placement settings (toggled with keyboard while Door is selected).
            lock_str = "Locked" if self.door_locked else "Unlocked"
            arc_str = " + Arcane Lock" if self.door_arcane else ""
            link_str = "  + Link→neighbor" if self.door_link else ""
            arc_str += " + Secret" if self.door_secret else ""
            door_text = (f"Door: [{lock_str}{arc_str}]  lock DC {self.door_lock_dc}"
                         f"  break DC {self.door_break_dc}{link_str}")
            self._hud_text(screen, door_text, (220, 200, 120), (10, y + 10))
            if self._edge_doors():
                hint = ("[L] lock  [A] arcane  [S] secret  [+/-] lock DC  [ [ / ] ] break DC  "
                        "(click a grid line toggles; Ctrl+drag along it for a wide door, max 4; "
                        "a door on the map's outer line leads to the map beside it)")
            else:
                hint = ("[L] lock  [A] arcane  [S] secret  [K] link  [+/-] lock DC  [ [ / ] ] break DC  "
                        "(click toggles; Ctrl+drag for a wide door, max 4)")
            self._hud_text(screen, hint, (170, 170, 170), (10, y + 28))
        elif self.selected_type == "Staircase":
            for k, (text, colour) in enumerate(self._stair_hud_lines()):
                self._hud_text(screen, text, colour, (10, y + 10 + 18 * k))
        elif self.selected_type == "Floor":
            self._hud_text(screen, "Floor: Ctrl+drag a box to clear the detected wall cells "
                           "and edges inside it", (140, 220, 160), (10, y + 10))
        elif self.selected_type == "Edge":
            if self.edges_enabled:
                lines = [("Edge: Ctrl+drag along a grid line to add a run (or remove it, if it starts "
                          "on a wall); click toggles one edge", (255, 200, 120)),
                         ("Right-drag a box to erase every edge in it (and clear its blue)  |  "
                          "[Ctrl+Z] undo an edge edit",
                          (170, 170, 170))]
                if self.edge_review:
                    src = f" from {self.edge_review_source}" if self.edge_review_source else ""
                    lines.append((f"Blue: {len(self.edge_review)} edges carried{src} disagree "
                                  "with this image (solid = wall, dashed = open). Edit them, "
                                  "or [Y] keep the rest as they are", (90, 170, 255)))
            else:
                lines = [("Edge: needs Walls ON and the Drawn detector "
                          "(Terrain… → Wall Detection…)", (230, 140, 140))]
            for k, (text, colour) in enumerate(lines):
                self._hud_text(screen, text, colour, (10, y + 10 + 18 * k))
        else:
            # Difficulty multiplier indicator
            diff_text = f"Difficulty: {'[H]alved (0.5)' if self.difficulty_mult == 0.5 else '[Q]uartered (0.25)'}"
            self._hud_text(screen, diff_text, (200, 200, 200), (10, y + 10))

        # Instructions
        if self.selected_region_idx >= 0:
            inst_texts = [
                "[DEL] Delete | [C] Change Type | [Right Click] Deselect",
                "[ESC] Save & Close | [Ctrl+Z] Undo"
            ]
        else:
            inst_texts = [
                "Click terrain to select, [ESC] Save & Close, [Ctrl+Z] Undo",
            ]
        inst_texts.append(f"Zoom {self.view_zoom:.2f}x: wheel/pinch or +/-, [0] reset"
                          " | Pan: drag, arrows | Ctrl+drag draws")
        y_inst = screen.get_height() - 25 - len(inst_texts) * 20
        for text in inst_texts:
            self._hud_text(screen, text, (180, 180, 180), (10, y_inst))
            y_inst += 20


# ─────────────────────────────────────────────────────────────────────────────
#  Main application
# ─────────────────────────────────────────────────────────────────────────────


def draw_chest_glyph(screen, x, y, size, chest, trap_mark=None):
    """Draw a chest in the cell at (x, y) (plans/archive/ITEMS_AND_CHESTS_PLAN.md I5).

    `chest` is an rpg.Chest. Shut: a wooden box with a darker lid band and a brass
    clasp; open: the lid thrown back over a dark interior; broken: a red-brown outline
    with a split lid. A locked chest shows the door's gold padlock, an Arcane Lock the
    purple one. `trap_mark` is None (draw none), "hidden" (the DM's reminder of a live
    trap nobody has found: an amber ring) or "found" (a red "!", which players see too).
    """
    pad = max(2, size // 6)
    box = pygame.Rect(x + pad, y + pad + size // 8, size - 2 * pad, size - 2 * pad - size // 8)
    wood, dark, brass = (130, 85, 40), (75, 48, 22), (215, 180, 70)
    if getattr(chest, "broken", False):
        pygame.draw.rect(screen, (150, 70, 45), box, 2)
        pygame.draw.line(screen, (150, 70, 45), (box.x, box.y), (box.centerx, box.y + box.h // 3), 2)
        pygame.draw.line(screen, (150, 70, 45), (box.right, box.y), (box.centerx, box.y + box.h // 3), 2)
    elif chest.open:
        pygame.draw.rect(screen, wood, box)
        inner = box.inflate(-max(2, size // 8), -max(2, size // 8))
        pygame.draw.rect(screen, (35, 25, 15), inner)
        lid = pygame.Rect(box.x, box.y - box.h // 2, box.w, box.h // 2)
        pygame.draw.rect(screen, wood, lid)
        pygame.draw.rect(screen, dark, lid, 1)
        pygame.draw.rect(screen, dark, box, 2)
    else:
        pygame.draw.rect(screen, wood, box)
        band = pygame.Rect(box.x, box.y, box.w, max(3, box.h // 3))
        pygame.draw.rect(screen, dark, band)
        pygame.draw.rect(screen, dark, box, 2)
        clasp = max(2, size // 12)
        pygame.draw.rect(screen, brass, pygame.Rect(box.centerx - clasp, band.bottom - clasp,
                                                    clasp * 2, clasp * 2))
    if chest.locked or (chest.arcane_lock and chest.arcane_suppressed_turns <= 0):
        col = (180, 80, 220) if chest.arcane_lock and chest.arcane_suppressed_turns <= 0 \
            else (230, 200, 60)
        bw, bh = max(5, size // 5), max(4, size // 6)
        cx, cy = box.right - bw, box.bottom - bh - 1
        body = pygame.Rect(cx - bw // 2, cy, bw, bh)
        pygame.draw.rect(screen, col, body)
        pygame.draw.rect(screen, (30, 30, 30), body, 1)
        r = bw // 2
        pygame.draw.arc(screen, col, pygame.Rect(cx - r, cy - r, r * 2, r * 2), 0.0, math.pi, 2)
    if trap_mark == "hidden":
        pygame.draw.circle(screen, (240, 160, 40), (x + size - pad, y + pad), max(3, size // 9), 2)
    elif trap_mark == "found":
        rad = max(4, size // 7)
        c = (x + size - pad, y + pad + 1)
        pygame.draw.circle(screen, (200, 40, 40), c, rad)
        pygame.draw.line(screen, (255, 255, 255), (c[0], c[1] - rad // 2), (c[0], c[1] + rad // 4), 2)
        pygame.draw.circle(screen, (255, 255, 255), (c[0], c[1] + rad // 2 + 1), 1)
