# ─────────────────────────────────────────────────────────────────────────────
#  dialogs.py  –  Self-contained modal dialogs
# ─────────────────────────────────────────────────────────────────────────────

import os
import pygame
import rpg_battle_map as rpg
from constants import *
from widgets import Button, TextInput, IntStepper, IntSlider, edit_line, caret_x
from helpers import _dnd_mod, _mod_str, _calculate_total_ac
from feat_grants import (TOUCHED_FEATS, TOUCHED_ABILITY_OPTIONS, touched_spell_options,
                         touched_picks, default_ability)

class FileBrowser:
    """
    A general-purpose in-pygame file browser modal.

    open(start_dir, callback, ...)  – show the dialog.

    Modes
    -----
    save_mode=False (default / load):
        Shows only files whose extension is in `extensions`.
        Clicking a file calls callback(path) and closes.

    save_mode=True:
        Shows folders and files matching `extensions`.
        Clicking a file copies its name into the filename input.
        A "Save" button confirms; callback(path) receives the full path.

    multi_select=True (load mode only):
        Clicking a file toggles a check mark instead of closing; the selection
        survives folder changes. A "Load (N)" button (or Enter) confirms, and
        callback receives the list of full paths in the order they were picked.
    """

    DLG_W   = 580
    ITEM_H  = 22
    HDR_H   = 36
    BTN_H   = 32
    FNAME_H = 30    # height of the filename-input row (save mode)
    PAD     = 10
    SB_W    = 10

    C_BG      = (24,  24,  36)
    C_BORDER  = (80,  80, 120)
    C_HDR     = (36,  36,  58)
    C_LIST    = (18,  18,  28)
    C_DIR     = (120, 170, 255)
    C_FILE    = (210, 210, 210)
    C_HOVER   = (55,  75, 120)
    C_SB_TR   = (35,  35,  50)
    C_SB_TH   = (90,  90, 120)
    C_PATH    = (140, 140, 175)
    C_CANCEL  = (90,  40,  40)
    C_CANCEL_H= (120, 55,  55)
    C_SAVE    = (40,  90,  50)
    C_SAVE_H  = (55, 120,  70)
    C_FN_BG   = (30,  30,  46)
    C_FN_ACT  = (45,  45,  70)

    def __init__(self, font_sm, font_md, font_lg):
        self.font_sm   = font_sm
        self.font_md   = font_md
        self.font_lg   = font_lg
        self.active    = False
        self.cwd       = "/"
        self.entries: list[str]             = []
        self._raw:    list[tuple[str,bool]] = []   # (real_name, is_dir)
        self.scroll    = 0
        self._hover    = -1
        self._cb       = None
        # mode state
        self.save_mode  = False
        self.extensions = IMAGE_EXTS
        self.name_pattern = ""
        self._title     = ""
        self._filename  = ""     # editable in save mode
        self._fn_active = False  # filename input focused
        self._fn_caret  = None   # caret index into _filename; None = end
        self.multi_select = False
        self._selected: list[str] = []   # full paths, pick order (multi_select)

    # ── public API ───────────────────────────────────────────────────────────
    def open(self, start_dir: str, callback, *,
             save_mode: bool = False,
             extensions=None,
             default_filename: str = "",
             name_pattern: str = "",
             title: str = "",
             multi_select: bool = False):
        """`title` names the job the browser is doing ("Load Terrain", "Select Sprite", …).
        The browser serves seven different callers, so leaving it blank — which falls back
        to the generic heading — makes the heading lie about what is being picked."""
        if not os.path.isdir(start_dir):
            start_dir = os.path.dirname(start_dir) or "/"
        self.cwd        = os.path.abspath(start_dir)
        self._cb        = callback
        self.active     = True
        self.save_mode  = save_mode
        self.extensions = extensions if extensions is not None else (
            JSON_EXTS if save_mode else IMAGE_EXTS)
        self.name_pattern = name_pattern
        self.multi_select = multi_select and not save_mode
        self._selected  = []
        self._title     = title or (
            "Save Layout As" if save_mode else "Open Layout / Select Sprite")
        self._filename  = default_filename
        self._fn_active = save_mode   # auto-focus filename in save mode
        self._fn_caret  = None
        self.scroll     = 0
        self._hover     = -1
        self._load()

    # ── internals ────────────────────────────────────────────────────────────
    def _load(self):
        entries, raw = [], []
        parent = os.path.dirname(self.cwd)
        if parent != self.cwd:
            entries.append(".. (up)")
            raw.append(("..", True))
        try:
            names = sorted(
                os.listdir(self.cwd),
                key=lambda n: (not os.path.isdir(os.path.join(self.cwd, n)),
                               n.lower())
            )
            for name in names:
                full = os.path.join(self.cwd, name)
                if os.path.isdir(full):
                    entries.append("[/] " + name)
                    raw.append((name, True))
                elif os.path.splitext(name)[1].lower() in self.extensions:
                    # If name_pattern is specified, only show files matching the pattern
                    if self.name_pattern and self.name_pattern not in name:
                        continue
                    entries.append("    " + name)
                    raw.append((name, False))
        except PermissionError:
            pass
        self.entries = entries
        self._raw    = raw
        self.scroll  = 0

    def _dlg_h(self) -> int:
        base = 460
        return base + (self.FNAME_H + self.PAD) if self.save_mode else base

    def _dlg(self, screen) -> pygame.Rect:
        sw, sh = screen.get_size()
        h = self._dlg_h()
        return pygame.Rect((sw - self.DLG_W) // 2, (sh - h) // 2,
                           self.DLG_W, h)

    def _list_rect(self, dlg: pygame.Rect) -> pygame.Rect:
        top = dlg.y + self.HDR_H + self.PAD + 20   # 20 = path label height
        # reserve space for: (optional filename row) + button row + padding
        reserve = self.BTN_H + self.PAD * 2
        if self.save_mode:
            reserve += self.FNAME_H + self.PAD
        bot = dlg.bottom - reserve
        return pygame.Rect(dlg.x + self.PAD, top,
                           self.DLG_W - self.PAD * 2 - self.SB_W - 2,
                           bot - top)

    def _fn_rect(self, dlg: pygame.Rect) -> pygame.Rect:
        """Filename input rect (save mode only)."""
        lrect = self._list_rect(dlg)
        return pygame.Rect(dlg.x + self.PAD,
                           lrect.bottom + self.PAD,
                           self.DLG_W - self.PAD * 2,
                           self.FNAME_H)

    def _cancel_rect(self, dlg) -> pygame.Rect:
        return pygame.Rect(dlg.x + self.PAD,
                           dlg.bottom - self.BTN_H - self.PAD,
                           100, self.BTN_H)

    def _save_rect(self, dlg) -> pygame.Rect:
        cr = self._cancel_rect(dlg)
        return pygame.Rect(cr.right + self.PAD,
                           cr.y, 100, self.BTN_H)

    def _visible(self, lrect) -> int:
        return max(1, lrect.height // self.ITEM_H)

    # ── event handling ───────────────────────────────────────────────────────
    def handle(self, event, screen) -> bool:
        if not self.active:
            return False

        dlg   = self._dlg(screen)
        lrect = self._list_rect(dlg)
        vis   = self._visible(lrect)
        max_s = max(0, len(self.entries) - vis)

        # ── Keyboard ─────────────────────────────────────────────────────
        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self.active = False
                return True
            if self._fn_active and self.save_mode:
                # Filename text editing
                if event.key == pygame.K_RETURN:
                    self._confirm_save()
                else:
                    self._filename, self._fn_caret, _ = edit_line(
                        self._filename, self._fn_caret, event)
            else:
                if event.key == pygame.K_RETURN and self.multi_select:
                    self._confirm_multi()
                elif event.key == pygame.K_UP:
                    self.scroll = max(0, self.scroll - 1)
                elif event.key == pygame.K_DOWN:
                    self.scroll = min(max_s, self.scroll + 1)
            return True

        # ── Mouse wheel (scroll list) ─────────────────────────────────────
        if event.type == pygame.MOUSEWHEEL:
            self.scroll = max(0, min(max_s, self.scroll - event.y))
            return True

        # ── Mouse motion (hover) ──────────────────────────────────────────
        if event.type == pygame.MOUSEMOTION:
            mx, my = event.pos
            self._hover = (
                (my - lrect.y) // self.ITEM_H + self.scroll
                if lrect.collidepoint(mx, my) else -1
            )
            return True

        # ── Mouse click ───────────────────────────────────────────────────
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            mx, my = event.pos

            # Cancel
            if self._cancel_rect(dlg).collidepoint(mx, my):
                self.active = False
                return True

            # Save button (save mode)
            if self.save_mode and self._save_rect(dlg).collidepoint(mx, my):
                self._confirm_save()
                return True

            # Load button (multi-select)
            if self.multi_select and self._save_rect(dlg).collidepoint(mx, my):
                self._confirm_multi()
                return True

            # Filename input focus (save mode)
            if self.save_mode:
                fn_r = self._fn_rect(dlg)
                self._fn_active = fn_r.collidepoint(mx, my)

            # List entries
            if lrect.collidepoint(mx, my):
                idx = (my - lrect.y) // self.ITEM_H + self.scroll
                if 0 <= idx < len(self._raw):
                    name, is_dir = self._raw[idx]
                    if is_dir:
                        self.cwd = os.path.normpath(
                            os.path.join(self.cwd, name))
                        self._load()
                    elif self.save_mode:
                        # Populate the filename box; don't close yet
                        self._filename  = name
                        self._fn_caret  = None
                        self._fn_active = True
                    elif self.multi_select:
                        full = os.path.join(self.cwd, name)
                        if full in self._selected:
                            self._selected.remove(full)
                        else:
                            self._selected.append(full)
                    else:
                        # Load mode: selecting a file is the final action
                        if self._cb:
                            self._cb(os.path.join(self.cwd, name))
                        self.active = False
            return True

        return False

    def _confirm_save(self):
        fn = self._filename.strip()
        if not fn:
            return
        # Ensure correct extension
        if self.extensions and not any(fn.lower().endswith(e) for e in self.extensions):
            fn += next(iter(self.extensions))   # append the first allowed ext
        if self._cb:
            self._cb(os.path.join(self.cwd, fn))
        self.active = False

    def _confirm_multi(self):
        if not self._selected:
            return
        if self._cb:
            self._cb(list(self._selected))
        self.active = False

    # ── drawing ──────────────────────────────────────────────────────────────
    def draw(self, screen):
        if not self.active:
            return

        # Dim veil
        veil = pygame.Surface(screen.get_size(), pygame.SRCALPHA)
        veil.fill((0, 0, 0, 160))
        screen.blit(veil, (0, 0))

        dlg   = self._dlg(screen)
        lrect = self._list_rect(dlg)
        vis   = self._visible(lrect)

        # Dialog box
        pygame.draw.rect(screen, self.C_BG,    dlg, border_radius=8)
        pygame.draw.rect(screen, self.C_BORDER, dlg, 2, border_radius=8)

        # Header
        hdr = pygame.Rect(dlg.x, dlg.y, dlg.w, self.HDR_H)
        pygame.draw.rect(screen, self.C_HDR, hdr,
                         border_top_left_radius=8, border_top_right_radius=8)
        t = self.font_lg.render(self._title, True, (220, 220, 235))
        screen.blit(t, t.get_rect(centery=hdr.centery, x=hdr.x + self.PAD))

        # Current path (right-clipped so the end is always visible)
        max_pw    = dlg.w - self.PAD * 2
        path_surf = self.font_sm.render(self.cwd, True, self.C_PATH)
        if path_surf.get_width() > max_pw:
            path_surf = path_surf.subsurface(
                path_surf.get_width() - max_pw, 0, max_pw, path_surf.get_height())
        screen.blit(path_surf, (dlg.x + self.PAD, dlg.y + self.HDR_H + self.PAD))

        # List area background
        pygame.draw.rect(screen, self.C_LIST,
                         pygame.Rect(lrect.x, lrect.y,
                                     lrect.w + self.SB_W + 2, lrect.h),
                         border_radius=4)

        # Entries (clipped)
        old_clip = screen.get_clip()
        screen.set_clip(lrect)
        for i in range(vis):
            idx = i + self.scroll
            if idx >= len(self.entries):
                break
            iy = lrect.y + i * self.ITEM_H
            _, is_dir = self._raw[idx]
            if idx == self._hover:
                pygame.draw.rect(screen, self.C_HOVER,
                                 pygame.Rect(lrect.x, iy, lrect.w, self.ITEM_H))
            col = self.C_DIR if is_dir else self.C_FILE
            label = self.entries[idx]
            if self.multi_select and not is_dir:
                picked = os.path.join(self.cwd, self._raw[idx][0]) in self._selected
                label = ("[x] " if picked else "[ ] ") + label.lstrip()
            t   = self.font_sm.render(label, True, col)
            screen.blit(t, (lrect.x + 4, iy + (self.ITEM_H - t.get_height()) // 2))
        screen.set_clip(old_clip)

        # Scrollbar
        total = len(self.entries)
        if total > vis:
            sb_x = lrect.right + 2
            sb_h = lrect.h
            th_h = max(16, sb_h * vis // total)
            th_y = lrect.y + (sb_h - th_h) * self.scroll // max(1, total - vis)
            pygame.draw.rect(screen, self.C_SB_TR,
                             pygame.Rect(sb_x, lrect.y, self.SB_W, sb_h),
                             border_radius=4)
            pygame.draw.rect(screen, self.C_SB_TH,
                             pygame.Rect(sb_x, th_y, self.SB_W, th_h),
                             border_radius=4)

        # ── Filename input (save mode) ────────────────────────────────────
        if self.save_mode:
            fn_r   = self._fn_rect(dlg)
            fn_bg  = self.C_FN_ACT if self._fn_active else self.C_FN_BG
            pygame.draw.rect(screen, fn_bg,     fn_r, border_radius=4)
            pygame.draw.rect(screen, self.C_BORDER, fn_r, 1, border_radius=4)

            # Label to the left of the box
            lbl = self.font_sm.render("Filename:", True, self.C_PATH)
            screen.blit(lbl, lbl.get_rect(
                midleft=(dlg.x + self.PAD, fn_r.centery)))

            # Text value
            fn_text  = self._filename or ("enter filename…" if not self._fn_active else "")
            fn_color = (210, 210, 210) if self._filename else (100, 100, 130)
            fn_surf  = self.font_md.render(fn_text, True, fn_color)
            lbl_w    = lbl.get_width() + 6
            text_x   = fn_r.x + lbl_w
            old_clip = screen.get_clip()
            screen.set_clip(pygame.Rect(text_x, fn_r.y,
                                        fn_r.right - text_x - 4, fn_r.h))
            screen.blit(fn_surf, (text_x + 4,
                                  fn_r.centery - fn_surf.get_height() // 2))
            screen.set_clip(old_clip)

            # Caret
            if self._fn_active:
                cx = caret_x(self.font_md, self._filename, self._fn_caret, text_x + 4)
                pygame.draw.line(screen, (200, 200, 200),
                                 (cx, fn_r.y + 4), (cx, fn_r.bottom - 4))

        # ── Buttons ───────────────────────────────────────────────────────
        mouse = pygame.mouse.get_pos()

        cancel = self._cancel_rect(dlg)
        hov = cancel.collidepoint(mouse)
        pygame.draw.rect(screen, self.C_CANCEL_H if hov else self.C_CANCEL,
                         cancel, border_radius=4)
        pygame.draw.rect(screen, self.C_BORDER, cancel, 1, border_radius=4)
        t = self.font_md.render("Cancel", True, (220, 220, 220))
        screen.blit(t, t.get_rect(center=cancel.center))

        if self.save_mode:
            save_r = self._save_rect(dlg)
            hov    = save_r.collidepoint(mouse)
            pygame.draw.rect(screen, self.C_SAVE_H if hov else self.C_SAVE,
                             save_r, border_radius=4)
            pygame.draw.rect(screen, self.C_BORDER, save_r, 1, border_radius=4)
            t = self.font_md.render("Save", True, (220, 220, 220))
            screen.blit(t, t.get_rect(center=save_r.center))

        if self.multi_select:
            load_r = self._save_rect(dlg)
            n      = len(self._selected)
            hov    = n and load_r.collidepoint(mouse)
            pygame.draw.rect(screen, self.C_SAVE_H if hov else self.C_SAVE,
                             load_r, border_radius=4)
            pygame.draw.rect(screen, self.C_BORDER, load_r, 1, border_radius=4)
            t = self.font_md.render(f"Load ({n})", True,
                                    (220, 220, 220) if n else (130, 130, 140))
            screen.blit(t, t.get_rect(center=load_r.center))


# ─────────────────────────────────────────────────────────────────────────────
#  D&D 5.5e Stats dialog
# ─────────────────────────────────────────────────────────────────────────────
def _dnd_mod(score: int) -> int:
    """Return the D&D ability modifier for a given score (floor((score-10)/2))."""
    return (score - 10) // 2

def _mod_str(score: int) -> str:
    m = _dnd_mod(score)
    return f"+{m}" if m >= 0 else str(m)


# ─────────────────────────────────────────────────────────────────────────────
#  Eldritch Invocation registry — shared by StatsDialog + InvocationDialog.
#
#  code        : stable integer persisted in Agent.Stats.eldritch_invocations.
#                DO NOT renumber existing codes (breaks save files).
#  name        : display name.
#  min_level   : minimum Warlock level (spec "Prerequisite: Level N+"; 1 = no level req).
#  implemented : True once the C++ engine has a real combat effect (checked via
#                hasInvocation(code)); False entries render greyed/non-selectable
#                in the picker so the GUI never offers a no-op selection.
#  note        : short status / prerequisite shown in the picker.
#
#  Flip `implemented` to True (and add the hasInvocation check in C++) as each
#  invocation's engine effect lands. See warlock_invocation_roadmap memory.
# ─────────────────────────────────────────────────────────────────────────────
INVOCATIONS = [
    # code, name,                          min_level, implemented, note
    (0,  "Agonizing Blast",                 2, True,  "EB: +CHA damage"),
    (1,  "Repelling Blast",                 2, True,  "EB: push 10 ft"),
    (3,  "Eldritch Mind",                   1, True,  "Adv. on concentration saves"),
    (2,  "Eldritch Spear",                  2, True,  "EB range +30 ft/level"),
    (4,  "Devil's Sight",                   2, True,  "See in dim light/darkness 120 ft"),
    (5,  "Armor of Shadows",                1, True,  "Free Mage Armor (AC)"),
    (6,  "Fiendish Vigor",                  2, True,  "Free max-roll False Life (temp HP)"),
    (8,  "One with Shadows",                5, True,  "Free Invisibility in dim/dark"),
    (7,  "Witch Sight",                    15, True,  "Truesight 30 ft"),
    (10, "Otherworldly Leap",               2, True,  "Free Jump (x3 distance)"),
    (11, "Gift of the Depths",              5, True,  "Swim speed = Speed"),
    (12, "Master of Myriad Forms",          5, True,  "Free Alter Self (natural weapons)"),
    (9,  "Gift of the Protectors",          9, False, "Death Ward (drop to 1 HP) — needs Death Ward"),
    (13, "Pact of the Blade",               1, True,  "Conjure pact weapon (CHA atk/dmg)"),
    (14, "Thirsting Blade",                 5, True,  "Extra Attack — needs Pact of the Blade"),
    (15, "Eldritch Smite",                  5, True,  "Slot: +force/prone — needs Pact of the Blade"),
    (16, "Lifedrinker",                     9, True,  "+1d6 Necrotic/Psychic/Radiant, heal — needs Pact of the Blade"),
    (17, "Devouring Blade",                12, True,  "2 extra attacks — needs Thirsting Blade"),
    (18, "Pact of the Chain",               1, True,  "Attacking familiar (6 forms)"),
    (19, "Investment of the Chain Master",  5, True,  "Familiar buffs — needs Pact of the Chain"),
    (20, "Pact of the Tome",                1, False, "Bonus cantrips/rituals"),
    (21, "Lessons of the First Ones",       2, False, "Origin feat — needs feats system"),
]

# Quick lookup: code -> (name, min_level, implemented, note)
INVOCATIONS_BY_CODE = {row[0]: row[1:] for row in INVOCATIONS}


class InvocationDialog:
    """Scrollable modal multi-select picker for Warlock Eldritch Invocations.

    Mirrors SpellSelectionDialog's overlay/scroll pattern but toggles a set of
    invocation codes (checkboxes). Unimplemented, level-locked, or feat-deferred
    rows render greyed and are not selectable. Commits the chosen codes to the
    callback when dismissed (Escape / Done / click-outside)."""
    ITEM_H = 30
    PAD    = 12
    HDR_H  = 36
    BTN_H  = 28

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self._selected = set()       # codes currently chosen
        self._eff_level = 1          # live Warlock level for gating
        self._callback = None        # called with sorted list of codes on dismiss
        self._done_rect = None
        self._frames_since_show = 0  # ignore the click that opened the dialog

    def show(self, callback, current_codes, eff_level):
        self.visible = True
        self._callback = callback
        self._selected = set(current_codes or [])
        self._eff_level = eff_level
        self.scroll_y = 0
        self._hover_idx = -1
        self._frames_since_show = 0
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w, dlg_h = 440, 540
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def _commit_and_dismiss(self):
        if self._callback:
            self._callback(sorted(self._selected))
        self.visible = False

    def _row_enabled(self, code, min_level, implemented):
        """A row can be toggled only if its effect exists and the level allows it.
        A code already selected can always be toggled OFF (so a now-locked pick
        is removable)."""
        return (implemented and self._eff_level >= min_level) or (code in self._selected)

    def _list_geom(self):
        list_y = self.rect.y + self.HDR_H
        list_h = self.rect.h - self.HDR_H - self.BTN_H - self.PAD * 2
        return list_y, list_h

    def _max_scroll(self, list_h):
        return max(0, len(INVOCATIONS) * self.ITEM_H - list_h)

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        # Ignore the very click that opened us (same frame as show()).
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True

        if event.type == pygame.KEYDOWN:
            if event.key in (pygame.K_ESCAPE, pygame.K_RETURN):
                self._commit_and_dismiss()
                return True

        elif event.type == pygame.MOUSEWHEEL and self.rect.collidepoint(*pygame.mouse.get_pos()):
            _list_y, list_h = self._list_geom()
            self.scroll_y = max(0, min(self.scroll_y - event.y * 30, self._max_scroll(list_h)))
            return True

        elif event.type == pygame.MOUSEMOTION:
            list_y, list_h = self._list_geom()
            self._hover_idx = -1
            for i in range(len(INVOCATIONS)):
                iy = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= iy < list_y + list_h:
                    r = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                    if r.collidepoint(*event.pos):
                        self._hover_idx = i
                        break

        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._done_rect and self._done_rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            if not self.rect.collidepoint(*event.pos):
                self._commit_and_dismiss()   # click outside = accept current
                return True
            list_y, list_h = self._list_geom()
            for i, (code, name, min_level, implemented, note) in enumerate(INVOCATIONS):
                iy = list_y + i * self.ITEM_H - self.scroll_y
                if not (list_y <= iy < list_y + list_h):
                    continue
                r = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                if r.collidepoint(*event.pos) and self._row_enabled(code, min_level, implemented):
                    if code in self._selected:
                        self._selected.discard(code)
                    else:
                        self._selected.add(code)
                    return True
            return True

        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1

        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))

        pygame.draw.rect(surf, (40, 40, 54), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)

        title = self.font_md.render(f"Eldritch Invocations  (Lv {self._eff_level})", True, (220, 220, 235))
        surf.blit(title, (self.rect.x + self.PAD, self.rect.y + 9))

        list_y, list_h = self._list_geom()
        list_rect = pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h)
        prev_clip = surf.get_clip()
        surf.set_clip(list_rect)
        cb = 14
        for i, (code, name, min_level, implemented, note) in enumerate(INVOCATIONS):
            iy = list_y + i * self.ITEM_H - self.scroll_y
            if iy + self.ITEM_H < list_y or iy > list_y + list_h:
                continue
            row = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
            level_ok = self._eff_level >= min_level
            enabled  = implemented and level_ok
            selected = code in self._selected
            if i == self._hover_idx and (enabled or selected):
                pygame.draw.rect(surf, (62, 62, 84), row)

            # Checkbox
            cb_r = pygame.Rect(row.x + 4, row.y + (self.ITEM_H - cb) // 2, cb, cb)
            box_col = (45, 110, 55) if selected else (50, 50, 66)
            bdr_col = (80, 200, 90) if selected else (90, 90, 120)
            if not enabled and not selected:
                box_col = (38, 38, 48)
            pygame.draw.rect(surf, box_col, cb_r, border_radius=2)
            pygame.draw.rect(surf, bdr_col, cb_r, 1, border_radius=2)
            if selected:
                pts = [(cb_r.x + 2, cb_r.centery), (cb_r.centerx - 1, cb_r.bottom - 2), (cb_r.right - 2, cb_r.y + 2)]
                pygame.draw.lines(surf, (120, 240, 120), False, pts, 2)

            name_col = (225, 225, 240) if enabled or selected else (120, 120, 140)
            nm = self.font_sm.render(name, True, name_col)
            surf.blit(nm, (cb_r.right + 8, row.y + 2))
            note_col = (140, 140, 165) if enabled or selected else (95, 95, 115)
            nt = self.font_sm.render(note, True, note_col)
            surf.blit(nt, (cb_r.right + 8, row.y + 15))

            # Right-side status tag
            if not level_ok:
                tag, tcol = f"Lv {min_level}", (210, 170, 70)
            elif not implemented:
                tag, tcol = "soon", (140, 130, 90)
            else:
                tag, tcol = "", (0, 0, 0)
            if tag:
                ts = self.font_sm.render(tag, True, tcol)
                surf.blit(ts, (row.right - ts.get_width() - 6, row.y + (self.ITEM_H - ts.get_height()) // 2))
        surf.set_clip(prev_clip)

        # Scrollbar
        max_scroll = self._max_scroll(list_h)
        if max_scroll > 0:
            track = pygame.Rect(list_rect.right - 6, list_y, 6, list_h)
            pygame.draw.rect(surf, (30, 30, 42), track)
            frac = list_h / (len(INVOCATIONS) * self.ITEM_H)
            th_h = max(20, int(list_h * frac))
            th_y = list_y + int((list_h - th_h) * (self.scroll_y / max_scroll))
            pygame.draw.rect(surf, (110, 110, 150), pygame.Rect(track.x, th_y, track.w, th_h))

        # Done button
        self._done_rect = pygame.Rect(self.rect.right - 90 - self.PAD,
                                      self.rect.bottom - self.BTN_H - self.PAD, 90, self.BTN_H)
        hov = self._done_rect.collidepoint(*pygame.mouse.get_pos())
        pygame.draw.rect(surf, (50, 125, 65) if hov else (35, 90, 45), self._done_rect, border_radius=4)
        pygame.draw.rect(surf, (90, 90, 120), self._done_rect, 1, border_radius=4)
        dt = self.font_md.render(f"Done ({len(self._selected)})", True, (220, 220, 220))
        surf.blit(dt, dt.get_rect(center=self._done_rect.center))


# ─────────────────────────────────────────────────────────────────────────────
#  Sorcerer Metamagic — the table and its availability gate now live in `actions.py`
#  (M2e): §7 needs both, and that module may not import pygame. Re-exported here so
#  the dialog below, and `test_sorcerer.py`, are unchanged.
# ─────────────────────────────────────────────────────────────────────────────
from actions import METAMAGIC_OPTIONS, metamagic_offered      # noqa: F401  (re-export)
from actions import ARCANE_SHOT_OPTIONS, arcane_shot_known_count


def metamagic_known_count(level: int) -> int:
    """How many Metamagic options a Sorcerer knows at a given level (SRD p.65):
    2 at L2, +2 at L10, +2 at L17 (max 6). Below L2 the class has none."""
    if level >= 17:
        return 6
    if level >= 10:
        return 4
    if level >= 2:
        return 2
    return 0


class MetamagicDialog:
    """Scrollable multi-select picker for Sorcerer Metamagic options. A Sorcerer
    knows a level-capped number of options (see metamagic_known_count); once the cap
    is reached, un-selected rows render greyed and can't be toggled on (an already-
    selected row can always be toggled OFF so a now-illegal pick is removable).
    Commits the chosen MetamagicOption int values to the callback on dismiss."""
    ITEM_H = 34
    PAD    = 12
    # Subclasses (ArcaneShotDialog) swap the table, the gate level and the labels.
    OPTIONS   = METAMAGIC_OPTIONS   # rows: (enum value, name, …, note)
    MIN_LEVEL = 2
    TITLE     = "Metamagic"
    HDR_H  = 36
    BTN_H  = 28

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self._selected = set()       # int enum values currently chosen
        self._eff_level = 1          # live Sorcerer level for the cap
        self._callback = None        # called with sorted list of int values on dismiss
        self._done_rect = None
        self._frames_since_show = 0

    def show(self, callback, current_values, eff_level):
        self.visible = True
        self._callback = callback
        self._selected = set(int(v) for v in (current_values or []))
        self._eff_level = eff_level
        self.scroll_y = 0
        self._hover_idx = -1
        self._frames_since_show = 0
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w, dlg_h = 460, 480
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    @property
    def _cap(self):
        return metamagic_known_count(self._eff_level)

    def _tag(self, row) -> str:
        """Right-side tag for a row (the Sorcery-Point cost)."""
        return f"{row[2]} SP"

    def _commit_and_dismiss(self):
        if self._callback:
            self._callback(sorted(self._selected))
        self.visible = False

    def _row_enabled(self, value):
        """A row can be toggled ON only at L2+ and while under the known-count cap.
        A selected row can always be toggled OFF."""
        v = int(value)
        if v in self._selected:
            return True
        return self._eff_level >= self.MIN_LEVEL and len(self._selected) < self._cap

    def _list_geom(self):
        list_y = self.rect.y + self.HDR_H
        list_h = self.rect.h - self.HDR_H - self.BTN_H - self.PAD * 2
        return list_y, list_h

    def _max_scroll(self, list_h):
        return max(0, len(self.OPTIONS) * self.ITEM_H - list_h)

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        # Ignore the very click that opened us (same frame as show()).
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True

        if event.type == pygame.KEYDOWN:
            if event.key in (pygame.K_ESCAPE, pygame.K_RETURN):
                self._commit_and_dismiss()
                return True

        elif event.type == pygame.MOUSEWHEEL and self.rect.collidepoint(*pygame.mouse.get_pos()):
            _list_y, list_h = self._list_geom()
            self.scroll_y = max(0, min(self.scroll_y - event.y * 30, self._max_scroll(list_h)))
            return True

        elif event.type == pygame.MOUSEMOTION:
            list_y, list_h = self._list_geom()
            self._hover_idx = -1
            for i in range(len(self.OPTIONS)):
                iy = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= iy < list_y + list_h:
                    r = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                    if r.collidepoint(*event.pos):
                        self._hover_idx = i
                        break

        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._done_rect and self._done_rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            if not self.rect.collidepoint(*event.pos):
                self._commit_and_dismiss()   # click outside = accept current
                return True
            list_y, list_h = self._list_geom()
            for i, row_ in enumerate(self.OPTIONS):
                value = row_[0]
                iy = list_y + i * self.ITEM_H - self.scroll_y
                if not (list_y <= iy < list_y + list_h):
                    continue
                r = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                if r.collidepoint(*event.pos) and self._row_enabled(value):
                    v = int(value)
                    if v in self._selected:
                        self._selected.discard(v)
                    else:
                        self._selected.add(v)
                    return True
            return True

        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1

        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))

        pygame.draw.rect(surf, (40, 40, 54), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)

        title = self.font_md.render(
            f"{self.TITLE}  (Lv {self._eff_level}  —  {len(self._selected)}/{self._cap} known)",
            True, (220, 220, 235))
        surf.blit(title, (self.rect.x + self.PAD, self.rect.y + 9))

        list_y, list_h = self._list_geom()
        list_rect = pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h)
        prev_clip = surf.get_clip()
        surf.set_clip(list_rect)
        cb = 14
        at_cap = len(self._selected) >= self._cap
        for i, row_ in enumerate(self.OPTIONS):
            value, name, note = row_[0], row_[1], row_[-1]
            iy = list_y + i * self.ITEM_H - self.scroll_y
            if iy + self.ITEM_H < list_y or iy > list_y + list_h:
                continue
            row = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
            selected = int(value) in self._selected
            enabled  = self._row_enabled(value)
            if i == self._hover_idx and enabled:
                pygame.draw.rect(surf, (62, 62, 84), row)

            # Checkbox
            cb_r = pygame.Rect(row.x + 4, row.y + (self.ITEM_H - cb) // 2, cb, cb)
            box_col = (45, 110, 55) if selected else (50, 50, 66)
            bdr_col = (80, 200, 90) if selected else (90, 90, 120)
            if not enabled and not selected:
                box_col = (38, 38, 48)
            pygame.draw.rect(surf, box_col, cb_r, border_radius=2)
            pygame.draw.rect(surf, bdr_col, cb_r, 1, border_radius=2)
            if selected:
                pts = [(cb_r.x + 2, cb_r.centery), (cb_r.centerx - 1, cb_r.bottom - 2), (cb_r.right - 2, cb_r.y + 2)]
                pygame.draw.lines(surf, (120, 240, 120), False, pts, 2)

            name_col = (225, 225, 240) if enabled or selected else (120, 120, 140)
            nm = self.font_sm.render(name, True, name_col)
            surf.blit(nm, (cb_r.right + 8, row.y + 3))
            note_col = (140, 140, 165) if enabled or selected else (95, 95, 115)
            nt = self.font_sm.render(note, True, note_col)
            surf.blit(nt, (cb_r.right + 8, row.y + 17))

            # Right-side tag (SP cost / die size)
            tag = self._tag(row_)
            tcol = (170, 200, 240) if enabled or selected else (95, 95, 115)
            ts = self.font_sm.render(tag, True, tcol)
            surf.blit(ts, (row.right - ts.get_width() - 6, row.y + (self.ITEM_H - ts.get_height()) // 2))
        surf.set_clip(prev_clip)

        # Scrollbar
        max_scroll = self._max_scroll(list_h)
        if max_scroll > 0:
            track = pygame.Rect(list_rect.right - 6, list_y, 6, list_h)
            pygame.draw.rect(surf, (30, 30, 42), track)
            frac = list_h / (len(self.OPTIONS) * self.ITEM_H)
            th_h = max(20, int(list_h * frac))
            th_y = list_y + int((list_h - th_h) * (self.scroll_y / max_scroll))
            pygame.draw.rect(surf, (110, 110, 150), pygame.Rect(track.x, th_y, track.w, th_h))

        # Done button
        self._done_rect = pygame.Rect(self.rect.right - 90 - self.PAD,
                                      self.rect.bottom - self.BTN_H - self.PAD, 90, self.BTN_H)
        hov = self._done_rect.collidepoint(*pygame.mouse.get_pos())
        pygame.draw.rect(surf, (50, 125, 65) if hov else (35, 90, 45), self._done_rect, border_radius=4)
        pygame.draw.rect(surf, (90, 90, 120), self._done_rect, 1, border_radius=4)
        dt = self.font_md.render(f"Done ({len(self._selected)})", True, (220, 220, 220))
        surf.blit(dt, dt.get_rect(center=self._done_rect.center))


class ArcaneShotDialog(MetamagicDialog):
    """Multi-select picker for an Arcane Archer's known Arcane Shot options
    (ARCANE_ARCHER_PLAN.md D2): 2/3/4/5/6 at Fighter L3/7/10/15/18. The level passed
    to show() is the FIGHTER level. Same cap/greying behaviour as MetamagicDialog."""
    OPTIONS   = ARCANE_SHOT_OPTIONS
    MIN_LEVEL = 3
    TITLE     = "Arcane Shot"

    @property
    def _cap(self):
        return arcane_shot_known_count(self._eff_level)

    def _tag(self, row) -> str:
        return f"d{rpg.Stats.arcane_shot_die_for_level(self._eff_level)}"


# ─────────────────────────────────────────────────────────────────────────────
#  General feats (2024 PHB). A PC may take several (unlike the single origin feat).
#  status: "in"   = combat effect wired into the engine now
#          "soon" = planned combat effect, not yet implemented
#          "note" = out-of-combat / no engine effect (selectable for record-keeping)
#  All rows are selectable; the tag just communicates whether it does anything in
#  combat yet. Names are the canonical strings stored in Agent.Stats.feats.
#  See GENERAL_FEATS_PLAN.md and known_limitations.md.
# ─────────────────────────────────────────────────────────────────────────────
GENERAL_FEATS = [
    # name,                    status, note
    ("Crusher",                "in",   "Bludgeoning hit: push 5 ft (crit-adv soon)"),
    ("Piercer",                "in",   "Piercing: reroll a die; +die on crit"),
    ("Slasher",                "in",   "Slashing hit: -10 ft Speed (crit-disadv soon)"),
    ("Great Weapon Master",    "in",   "Heavy hit: +PB damage; crit/kill: Hew bonus attack"),
    ("Grappler",               "in",   "Unarmed hit: also Grapple; adv vs grappled"),
    ("Sentinel",               "in",   "OA on Disengage; Halt speed 0; Guardian"),
    ("Defensive Duelist",      "in",   "Reaction: +PB AC vs melee (finesse)"),
    ("Shield Master",          "in",   "Melee hit: Shield Bash push/Prone; Interpose on DEX save"),
    ("Dual Wielder",           "in",   "+1 AC two melee weapons; extra bonus-action off-hand attack"),
    ("Polearm Master",         "in",   "Bonus d4 Pole Strike; Reactive Strike on entering reach"),
    ("Crossbow Expert",        "in",   "Crossbows: no melee disadvantage (firing in melee)"),
    ("Sharpshooter",           "in",   "No long-range / firing-in-melee disadvantage"),
    ("Spell Sniper",           "in",   "Spell attacks: no melee disadv; +60 ft range"),
    ("Heavy Armor Master",     "in",   "-PB to B/P/S in Heavy armor"),
    ("Elemental Adept",        "in",   "Spells ignore resistance to a chosen element; treat 1 as 2"),
    ("Mage Slayer",            "in",   "Conc-breaker: disadv on conc save; Guarded Mind 1/rest"),
    ("War Caster",             "in",   "Adv on concentration saves; Reactive Spell OA"),
    ("Durable",                "in",   "Advantage on Death Saves"),
    ("Resilient",              "note", "Set the save proficiency via the checkboxes"),
    ("Medium Armor Master",    "in",   "+3 (not +2) Dex to AC in Medium armor"),
    ("Speedy",                 "in",   "+10 ft Speed; OA disadvantage vs you"),
    ("Athlete",                "in",   "Stand from prone for 5 ft (climb/jump unmodelled)"),
    ("Skulker",                "in",   "Blindsight 10 ft"),
    ("Telekinetic",            "in",   "Bonus-action shove 5 ft (STR save, 30 ft)"),
    ("Weapon Master",          "in",   "Use one weapon's Mastery property (Nick)"),
    ("Poisoner",               "in",   "Poison damage ignores resistance (Potent Poison)"),
    ("Charger",                "in",   "+10 ft Dash; +1d8 or push after a 10-ft straight charge"),
    ("Fey Touched",            "in",   "Misty Step + 1 Div/Ench spell, 1 free cast each"),
    ("Shadow Touched",         "in",   "Invisibility + 1 Ill/Necro spell, 1 free cast each"),
    ("Mounted Combatant",      "note", "No mount system modelled"),
    ("Ability Score Improvement","note","Edit ability scores directly"),
    ("Actor",                  "note", "Cha checks / mimicry"),
    ("Chef",                   "note", "Rest food / treats (rest-based)"),
    ("Inspiring Leader",       "note", "Rest temp HP to allies"),
    ("Keen Mind",              "note", "Skill/Expertise; bonus-action Study"),
    ("Observant",              "note", "Skill/Expertise; bonus-action Search"),
    ("Skill Expert",           "note", "Skill prof + Expertise"),
    ("Ritual Caster",          "note", "Ritual spells (out of combat)"),
    ("Telepathic",             "note", "Detect Thoughts / telepathy"),
    ("Heavily Armored",        "note", "Heavy-armor training (not enforced)"),
    ("Lightly Armored",        "note", "Light-armor training (not enforced)"),
    ("Moderately Armored",     "note", "Medium-armor training (not enforced)"),
    ("Martial Weapon Training","note", "Weapon proficiency (not enforced)"),
    # ── Fighting Styles (granted by the Fighting Style feature; prereqs not enforced) ──
    ("Archery",                "in",   "Fighting Style: +2 to-hit with Ranged weapons"),
    ("Defense",                "in",   "Fighting Style: +1 AC while wearing armor"),
    ("Dueling",                "in",   "Fighting Style: +2 dmg, one-handed melee, no other weapon"),
    ("Great Weapon Fighting",  "in",   "Fighting Style: reroll 1/2 as 3 (two-handed melee)"),
    ("Thrown Weapon Fighting", "in",   "Fighting Style: +2 dmg with thrown weapons"),
    ("Unarmed Fighting",       "in",   "Fighting Style: Unarmed Strike deals 1d6"),
    ("Blind Fighting",         "in",   "Fighting Style: Blindsight 10 ft (see invisible)"),
    ("Two-Weapon Fighting",    "in",   "Fighting Style: add ability mod to off-hand attack damage"),
    ("Interception",           "in",   "Fighting Style: reaction, reduce ally damage 1d10+PB"),
    ("Protection",             "soon", "Fighting Style: reaction, impose Disadvantage"),
]


# ─────────────────────────────────────────────────────────────────────────────
#  Epic Boon feats (SRD 5.2 p.88). Prerequisite: Level 19+ (not enforced here).
#  A PC may take one (like any feat, stored in Agent.Stats.feats). Each raises a
#  score to max 30 — ASI stays MANUAL (edit the stepper), only the special benefit
#  is built. Combat mechanics are phased in E1–E4; see EPIC_BOONS_PLAN.md.
#  status tags mirror GENERAL_FEATS ("in"/"soon"/"note").
# ─────────────────────────────────────────────────────────────────────────────
EPIC_BOON_FEATS = [
    # name,                        status, note
    ("Boon of Combat Prowess",     "in",   "Peerless Aim: turn a miss into a hit, once/turn"),
    ("Boon of Irresistible Offense","in",   "B/P/S ignores Resistance; nat-20: +score damage"),
    ("Boon of Truesight",          "in",   "Truesight 60 ft"),
    ("Boon of Dimensional Travel", "in",   "Blink Steps: teleport 30 ft after your action"),
    ("Boon of Spell Recall",       "in",   "Free Casting: 1d4=slot lvl 1-4 → slot retained"),
    ("Boon of the Night Spirit",   "in",   "Merge with Shadows (invis) + Shadowy Form resist"),
    ("Boon of Fate",               "in",   "Improve Fate: 2d4 ± your own attack roll / saving throw, 1/rest"),
]


def _feat_dialog_rows():
    """Display rows for FeatDialog: general feats, then an Epic Boon section header,
    then the epic boon feats. Each row is either ('header', label) — a non-selectable
    section label — or ('feat', name, status, note)."""
    rows = [("feat",) + row for row in GENERAL_FEATS]
    rows.append(("header", "Epic Boon Feats — Level 19+"))
    rows += [("feat",) + row for row in EPIC_BOON_FEATS]
    return rows


# Combined, ordered rows the FeatDialog renders (built once at import).
FEAT_DIALOG_ROWS = _feat_dialog_rows()


class FeatDialog:
    """Scrollable modal multi-select picker for General feats (one PC may take several).

    Mirrors InvocationDialog's overlay/scroll/checkbox pattern but toggles a set of
    feat NAMES. Every row is selectable (feats are recorded in Agent.Stats.feats); the
    right-side tag shows whether the feat has a combat effect yet ('combat'), is planned
    ('soon'), or is out-of-combat ('note'). Commits chosen names on dismiss."""
    ITEM_H = 30
    PAD    = 12
    HDR_H  = 36
    BTN_H  = 28

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self._selected = set()       # feat names currently chosen
        self._callback = None        # called with sorted list of names on dismiss
        self._done_rect = None
        self._frames_since_show = 0
        # Feats with a sub-choice made in a picker over this dialog (Fey / Shadow Touched,
        # General feats D2): on_pick(name) opens it; pick_label(name) is the row's note.
        self._on_pick = None
        self._pick_label = None
        self._pick_rects = {}        # name -> the visible "Pick…" chip rect

    def show(self, callback, current_names, on_pick=None, pick_label=None):
        self.visible = True
        self._callback = callback
        self._on_pick = on_pick
        self._pick_label = pick_label
        self._pick_rects = {}
        self._selected = set(current_names or [])
        self.scroll_y = 0
        self._hover_idx = -1
        self._frames_since_show = 0
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w, dlg_h = 460, 560
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def _commit_and_dismiss(self):
        if self._callback:
            self._callback(sorted(self._selected))
        self.visible = False

    def _list_geom(self):
        list_y = self.rect.y + self.HDR_H
        list_h = self.rect.h - self.HDR_H - self.BTN_H - self.PAD * 2
        return list_y, list_h

    def _max_scroll(self, list_h):
        return max(0, len(FEAT_DIALOG_ROWS) * self.ITEM_H - list_h)

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        if event.type == pygame.KEYDOWN:
            if event.key in (pygame.K_ESCAPE, pygame.K_RETURN):
                self._commit_and_dismiss()
                return True
        elif event.type == pygame.MOUSEWHEEL and self.rect.collidepoint(*pygame.mouse.get_pos()):
            _list_y, list_h = self._list_geom()
            self.scroll_y = max(0, min(self.scroll_y - event.y * 30, self._max_scroll(list_h)))
            return True
        elif event.type == pygame.MOUSEMOTION:
            list_y, list_h = self._list_geom()
            self._hover_idx = -1
            for i, entry in enumerate(FEAT_DIALOG_ROWS):
                if entry[0] == "header":
                    continue
                iy = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= iy < list_y + list_h:
                    r = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                    if r.collidepoint(*event.pos):
                        self._hover_idx = i
                        break
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._done_rect and self._done_rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            if not self.rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            for name, chip in self._pick_rects.items():
                if chip.collidepoint(*event.pos) and name in self._selected and self._on_pick:
                    self._on_pick(name)
                    return True
            list_y, list_h = self._list_geom()
            for i, entry in enumerate(FEAT_DIALOG_ROWS):
                if entry[0] == "header":
                    continue
                name = entry[1]
                iy = list_y + i * self.ITEM_H - self.scroll_y
                if not (list_y <= iy < list_y + list_h):
                    continue
                r = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                if r.collidepoint(*event.pos):
                    if name in self._selected:
                        self._selected.discard(name)
                    else:
                        self._selected.add(name)
                        if name in TOUCHED_FEATS and self._on_pick:
                            self._on_pick(name)    # ticking it asks for the spell + ability
                    return True
            return True
        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))
        pygame.draw.rect(surf, (40, 40, 54), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)
        title = self.font_md.render("Feats & Epic Boons", True, (220, 220, 235))
        surf.blit(title, (self.rect.x + self.PAD, self.rect.y + 9))

        list_y, list_h = self._list_geom()
        list_rect = pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h)
        prev_clip = surf.get_clip()
        surf.set_clip(list_rect)
        cb = 14
        _TAGS = {"in": ("combat", (90, 200, 110)), "soon": ("soon", (210, 170, 70)),
                 "note": ("note", (130, 130, 150))}
        self._pick_rects = {}
        for i, entry in enumerate(FEAT_DIALOG_ROWS):
            iy = list_y + i * self.ITEM_H - self.scroll_y
            if iy + self.ITEM_H < list_y or iy > list_y + list_h:
                continue
            if entry[0] == "header":
                hr = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
                pygame.draw.rect(surf, (30, 30, 46), hr)
                hs = self.font_sm.render(entry[1], True, (180, 160, 220))
                surf.blit(hs, (hr.x + 6, hr.y + (self.ITEM_H - hs.get_height()) // 2))
                continue
            _, name, status, note = entry
            row = pygame.Rect(self.rect.x + self.PAD, iy, self.rect.w - self.PAD * 2, self.ITEM_H)
            selected = name in self._selected
            if i == self._hover_idx:
                pygame.draw.rect(surf, (62, 62, 84), row)
            cb_r = pygame.Rect(row.x + 4, row.y + (self.ITEM_H - cb) // 2, cb, cb)
            box_col = (45, 110, 55) if selected else (50, 50, 66)
            bdr_col = (80, 200, 90) if selected else (90, 90, 120)
            pygame.draw.rect(surf, box_col, cb_r, border_radius=2)
            pygame.draw.rect(surf, bdr_col, cb_r, 1, border_radius=2)
            if selected:
                pts = [(cb_r.x + 2, cb_r.centery), (cb_r.centerx - 1, cb_r.bottom - 2), (cb_r.right - 2, cb_r.y + 2)]
                pygame.draw.lines(surf, (120, 240, 120), False, pts, 2)
            nm = self.font_sm.render(name, True, (225, 225, 240))
            surf.blit(nm, (cb_r.right + 8, row.y + 2))
            pickable = selected and name in TOUCHED_FEATS and self._on_pick
            if pickable and self._pick_label:
                note = self._pick_label(name) or note
            nt = self.font_sm.render(note, True, (140, 140, 165))
            surf.blit(nt, (cb_r.right + 8, row.y + 15))
            tag, tcol = _TAGS.get(status, ("", (0, 0, 0)))
            tag_x = row.right - 6
            if tag:
                ts = self.font_sm.render(tag, True, tcol)
                tag_x -= ts.get_width()
                surf.blit(ts, (tag_x, row.y + (self.ITEM_H - ts.get_height()) // 2))
            if pickable:
                ps = self.font_sm.render("Pick…", True, (225, 225, 240))
                chip = pygame.Rect(0, 0, ps.get_width() + 12, self.ITEM_H - 8)
                chip.midright = (tag_x - 8, row.centery)
                pygame.draw.rect(surf, (60, 60, 110), chip, border_radius=4)
                pygame.draw.rect(surf, (120, 120, 190), chip, 1, border_radius=4)
                surf.blit(ps, ps.get_rect(center=chip.center))
                if list_y <= row.y and row.bottom <= list_y + list_h:
                    self._pick_rects[name] = chip
        surf.set_clip(prev_clip)

        max_scroll = self._max_scroll(list_h)
        if max_scroll > 0:
            track = pygame.Rect(list_rect.right - 6, list_y, 6, list_h)
            pygame.draw.rect(surf, (30, 30, 42), track)
            frac = list_h / (len(FEAT_DIALOG_ROWS) * self.ITEM_H)
            th_h = max(20, int(list_h * frac))
            th_y = list_y + int((list_h - th_h) * (self.scroll_y / max_scroll))
            pygame.draw.rect(surf, (110, 110, 150), pygame.Rect(track.x, th_y, track.w, th_h))

        self._done_rect = pygame.Rect(self.rect.right - 90 - self.PAD,
                                      self.rect.bottom - self.BTN_H - self.PAD, 90, self.BTN_H)
        hov = self._done_rect.collidepoint(*pygame.mouse.get_pos())
        pygame.draw.rect(surf, (50, 125, 65) if hov else (35, 90, 45), self._done_rect, border_radius=4)
        pygame.draw.rect(surf, (90, 90, 120), self._done_rect, 1, border_radius=4)
        dt = self.font_md.render(f"Done ({len(self._selected)})", True, (220, 220, 220))
        surf.blit(dt, dt.get_rect(center=self._done_rect.center))


# ─────────────────────────────────────────────────────────────────────────────
#  Reusable element picker (damage-type chooser). A small modal that lists a
#  caller-supplied set of damage types and returns the chosen value(s). Used now
#  by Elemental Adept (multi-select: one entry per element the feat was taken for)
#  and intended for cast-time element choices like Chromatic Orb / Sorcerous Burst
#  (single-select). Values are MagicDamage_t indices (Acid=0,Cold=1,Fire=2,
#  Lightning=4,Thunder=9, etc.). Modelled on FeatDialog's overlay/checkbox pattern.
# ─────────────────────────────────────────────────────────────────────────────

# The five elements Elemental Adept may choose (label, MagicDamage_t index).
ELEMENTAL_ADEPT_OPTIONS = [("Acid", 0), ("Cold", 1), ("Fire", 2), ("Lightning", 4), ("Thunder", 9)]

# Boon of Irresistible Offense — which ability the boon boosted (single-select). Overwhelming
# Strike deals its natural-20 bonus damage equal to the FULL value of this ability score.
IRRESISTIBLE_OFFENSE_ABILITY_OPTIONS = [("Strength", 0), ("Dexterity", 1)]

# Dragon ancestry types for Draconic Sorcerer L6 Elemental Affinity (single-select).
# Excludes Force, Necrotic, Radiant, Thunder — not standard dragon types.
DRACONIC_AFFINITY_OPTIONS = [("Acid", 0), ("Cold", 1), ("Fire", 2), ("Lightning", 4), ("Poison", 6)]

# Quick int-to-name lookup for displaying the current choice.
_DRACONIC_AFFINITY_NAMES = {v: lbl for lbl, v in DRACONIC_AFFINITY_OPTIONS}


class ElementPickerDialog:
    """Modal (multi- or single-select) damage-type picker. Commits chosen values on dismiss."""
    ITEM_H = 32
    PAD    = 12
    HDR_H  = 36
    BTN_H  = 28

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self._hover_idx = -1
        self._options = []          # list of (label, value)
        self._selected = set()      # chosen values
        self._multi = True
        self._title = "Choose Element"
        self._callback = None       # called with a sorted list of chosen values on dismiss
        self._done_rect = None
        self._frames_since_show = 0
        self._cols = 1
        self._rows = 0

    def show(self, callback, options, current_values=None, multi=True, title="Choose Element"):
        self.visible = True
        self._callback = callback
        self._options = list(options)
        self._selected = set(current_values or [])
        self._multi = multi
        self._title = title
        self._hover_idx = -1
        self._frames_since_show = 0
        screen_w, screen_h = pygame.display.get_surface().get_size()
        # A list too tall for the window wraps into columns (Fey Touched's spell pick).
        chrome = self.HDR_H + self.BTN_H + self.PAD * 3
        fit = max(1, (screen_h - 40 - chrome) // self.ITEM_H)
        self._cols = max(1, -(-len(self._options) // fit))
        self._rows = -(-len(self._options) // self._cols) if self._options else 0
        col_w = 296 if self._cols == 1 else 250
        dlg_w = self.PAD * 2 + col_w * self._cols
        dlg_h = chrome + self._rows * self.ITEM_H
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def _option_rect(self, i):
        """Row ``i``'s rect: filled down each column, then across."""
        col_w = (self.rect.w - self.PAD * 2) // self._cols
        c, r = divmod(i, max(1, self._rows))
        return pygame.Rect(self.rect.x + self.PAD + c * col_w, self._list_y() + r * self.ITEM_H,
                           col_w, self.ITEM_H)

    def _commit_and_dismiss(self):
        if self._callback:
            self._callback(sorted(self._selected))
        self.visible = False

    def dismiss(self):
        """Close WITHOUT committing. `_commit_and_dismiss` is the user-facing close (a
        pick, Done, Esc or a click outside all commit what is selected); this one exists
        for the prompt bus, which closes a prompt a later prompt superseded and must not
        fire a callback nobody asked for (MULTIPLAYER_PLAN.md, PromptState.SUPERSEDED)."""
        self._callback = None
        self.visible = False

    def _list_y(self):
        return self.rect.y + self.HDR_H + self.PAD

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        # Swallow the click that opened this dialog (one frame), like FeatDialog.
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        if event.type == pygame.KEYDOWN:
            if event.key in (pygame.K_ESCAPE, pygame.K_RETURN):
                self._commit_and_dismiss()
                return True
        elif event.type == pygame.MOUSEMOTION:
            self._hover_idx = -1
            for i in range(len(self._options)):
                if self._option_rect(i).collidepoint(*event.pos):
                    self._hover_idx = i
                    break
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._done_rect and self._done_rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            if not self.rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            for i, (_label, value) in enumerate(self._options):
                if self._option_rect(i).collidepoint(*event.pos):
                    if self._multi:
                        # Multi-select: toggle the value and keep the dialog open so the
                        # user can pick more; commit happens on the "Done" button.
                        if value in self._selected:
                            self._selected.discard(value)
                        else:
                            self._selected.add(value)
                    else:
                        # Single-select: picking an option IS the choice — commit and
                        # dismiss immediately so the very next click can target/place.
                        # (Otherwise the follow-up click lands outside the still-open
                        # dialog, gets swallowed dismissing it, and never reaches the map
                        # — the Chromatic Orb "can't target" bug.)
                        self._selected = {value}
                        self._commit_and_dismiss()
                    return True
            return True
        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))
        pygame.draw.rect(surf, (28, 28, 44), self.rect, border_radius=8)
        pygame.draw.rect(surf, (110, 90, 170), self.rect, width=2, border_radius=8)

        hdr = self.font_md.render(self._title, True, (220, 220, 235))
        surf.blit(hdr, (self.rect.x + self.PAD, self.rect.y + 9))

        for i, (label, value) in enumerate(self._options):
            r = self._option_rect(i)
            if i == self._hover_idx:
                pygame.draw.rect(surf, (44, 44, 66), r, border_radius=4)
            box = pygame.Rect(r.x + 4, r.y + (self.ITEM_H - 18) // 2, 18, 18)
            pygame.draw.rect(surf, (150, 150, 180), box, width=2, border_radius=3)
            if value in self._selected:
                inner = box.inflate(-6, -6)
                pygame.draw.rect(surf, (120, 200, 120), inner, border_radius=2)
            lbl = self.font_md.render(label, True, (220, 220, 235))
            surf.blit(lbl, (box.right + 10, r.y + (self.ITEM_H - lbl.get_height()) // 2))

        bw, bh = 110, self.BTN_H
        self._done_rect = pygame.Rect(self.rect.centerx - bw // 2,
                                      self.rect.bottom - self.PAD - bh, bw, bh)
        pygame.draw.rect(surf, (35, 90, 45), self._done_rect, border_radius=6)
        dt = self.font_md.render(f"Done ({len(self._selected)})", True, (220, 220, 220))
        surf.blit(dt, dt.get_rect(center=self._done_rect.center))


class GridSpanDialog:
    """Small modal asking how many cells the sampled box spanned (cols × rows).

    Lets the user drag any rectangle — a single tile or a wider patch — then divide
    the box by the spanned cell count to recover a precise per-cell size (a 5-cell
    drag cuts per-tile drag error 5×). Defaults to 1×1 (a single tile).

    Also asks the map's scale, "1 square = X ft". The engine's cell is always 5 ft, so a
    map drawn at 10 ft per square gets each drawn square split into 2×2 engine cells.
    Calls back with (cols, rows, square_ft) on OK, or None on cancel/escape.
    """
    SCALES = (5, 10, 15, 20)   # feet per drawn square; each must be a multiple of 5
    PAD   = 14
    HDR_H = 34
    ROW_H = 34
    BTN_H = 30

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self._callback = None
        self._cols = None
        self._rows = None
        self._ok_rect = None
        self._cancel_rect = None
        self._square_ft = 5
        self._scale_rects = []     # [(rect, feet)] for the scale chips, laid out in show()
        self._frames_since_show = 0

    def show(self, callback, square_ft=5):
        self.visible = True
        self._callback = callback
        self._frames_since_show = 0
        self._square_ft = square_ft if square_ft in self.SCALES else 5
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 320
        dlg_h = self.HDR_H + self.ROW_H * 3 + self.BTN_H + self.PAD * 4
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)
        fld_w = 130
        fx = self.rect.right - self.PAD - fld_w
        y0 = self.rect.y + self.HDR_H + self.PAD
        self._cols = IntStepper(pygame.Rect(fx, y0, fld_w, self.ROW_H - 6), 1, 1, 500, self.font_md)
        self._rows = IntStepper(pygame.Rect(fx, y0 + self.ROW_H, fld_w, self.ROW_H - 6), 1, 1, 500, self.font_md)
        chip_w, gap = 36, 4
        cx = self.rect.right - self.PAD - (chip_w * len(self.SCALES) + gap * (len(self.SCALES) - 1))
        self._scale_rects = [
            (pygame.Rect(cx + i * (chip_w + gap), y0 + self.ROW_H * 2, chip_w, self.ROW_H - 6), ft)
            for i, ft in enumerate(self.SCALES)]

    def _result(self):
        return (self._cols.value, self._rows.value, self._square_ft)

    def _dismiss(self, result):
        cb = self._callback
        self.visible = False
        self._callback = None
        if cb:
            cb(result)

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        # Swallow the click that opened this dialog (one frame), like the other modals.
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        self._cols.handle(event)
        self._rows.handle(event)
        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_RETURN:
                self._dismiss(self._result())
            elif event.key == pygame.K_ESCAPE:
                self._dismiss(None)
            return True
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            chip = next((ft for r, ft in self._scale_rects if r.collidepoint(*event.pos)), None)
            if chip is not None:
                self._square_ft = chip
            elif self._ok_rect and self._ok_rect.collidepoint(*event.pos):
                self._dismiss(self._result())
            elif self._cancel_rect and self._cancel_rect.collidepoint(*event.pos):
                self._dismiss(None)
            elif not self.rect.collidepoint(*event.pos):
                self._dismiss(None)
            return True
        return True

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))
        pygame.draw.rect(surf, (28, 28, 44), self.rect, border_radius=8)
        pygame.draw.rect(surf, (110, 90, 170), self.rect, width=2, border_radius=8)

        hdr = self.font_md.render("Squares in sampled box", True, (220, 220, 235))
        surf.blit(hdr, (self.rect.x + self.PAD, self.rect.y + 8))

        y0 = self.rect.y + self.HDR_H + self.PAD
        cl = self.font_md.render("Columns wide", True, (210, 210, 225))
        surf.blit(cl, (self.rect.x + self.PAD, y0 + 6))
        rl = self.font_md.render("Rows tall", True, (210, 210, 225))
        surf.blit(rl, (self.rect.x + self.PAD, y0 + self.ROW_H + 6))
        sl = self.font_md.render("1 square (ft)", True, (210, 210, 225))
        surf.blit(sl, (self.rect.x + self.PAD, y0 + self.ROW_H * 2 + 6))
        self._cols.draw(surf)
        self._rows.draw(surf)
        for r, ft in self._scale_rects:
            on = ft == self._square_ft
            pygame.draw.rect(surf, (70, 60, 130) if on else (45, 45, 62), r, border_radius=4)
            pygame.draw.rect(surf, (150, 130, 220) if on else (80, 80, 100), r, 1, border_radius=4)
            t = self.font_md.render(str(ft), True, (235, 235, 245) if on else (180, 180, 195))
            surf.blit(t, t.get_rect(center=r.center))

        bw, bh = 96, self.BTN_H
        by = self.rect.bottom - self.PAD - bh
        self._ok_rect     = pygame.Rect(self.rect.right - self.PAD - bw, by, bw, bh)
        self._cancel_rect = pygame.Rect(self.rect.x + self.PAD, by, bw, bh)
        pygame.draw.rect(surf, (35, 90, 45), self._ok_rect, border_radius=6)
        pygame.draw.rect(surf, (90, 45, 45), self._cancel_rect, border_radius=6)
        ot = self.font_md.render("OK", True, (225, 225, 225))
        ct = self.font_md.render("Cancel", True, (225, 225, 225))
        surf.blit(ot, ot.get_rect(center=self._ok_rect.center))
        surf.blit(ct, ct.get_rect(center=self._cancel_rect.center))


class WallDetectionDialog:
    """Wall-detection settings for the current page (DUNGEON_LEVELS_PLAN.md Phase 2B).

    Docks over the right panel so the map stays in view: every change calls
    ``on_change(settings)`` and the app re-detects and redraws at once. Place seed arms one
    map click: in drawn-map mode the next click calls ``on_map_click(pos)``, which toggles an
    outside seed there. A seed floods whole rooms if it lands inside the building, so an
    unarmed click never touches them. Wheel, pan and unarmed-click events go back to the app
    (``handle`` returns False).
    OK calls ``on_close(settings)``, Cancel / Esc ``on_close(None)``.

    ``settings`` is the terrain file's "detection" block: mode, dark_level,
    dark_fraction, edge_walls, edge_fraction, edge_halfwidth_px, outside_seeds.
    """
    DEFAULTS = {"mode": "dark_fraction", "dark_level": 100, "dark_fraction": 1.0,
                "edge_walls": True, "edge_fraction": 0.3, "edge_halfwidth_px": 4,
                "outside_seeds": []}
    PAD   = 12
    HDR_H = 30
    ROW_H = 32
    BTN_H = 30
    W     = 300

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.settings = None
        self._on_change = self._on_map_click = self._on_close = None
        self._steppers = {}
        self._chips = []          # [(rect, key, value)]
        self._ok_rect = self._cancel_rect = self._clear_rect = self._place_rect = None
        self._placing_seed = False
        self._frames_since_show = 0

    # Stepper rows: (key, label, lo, hi, scale). Fractions are shown as whole percents.
    STEPPERS = (("dark_level",        "Dark below (grey)", 0, 255, 1),
                ("dark_fraction",     "Wall cell at (%)",  1, 100, 100),
                ("edge_fraction",     "Wall edge at (%)",  1, 100, 100),
                ("edge_halfwidth_px", "Edge band (± px)",  0, 16,  1))

    def show(self, settings, on_change, on_map_click, on_close, panel_rect):
        """``settings`` is the page's current block, or None for today's detector."""
        self.visible = True
        self._frames_since_show = 0
        self._placing_seed = False
        self._on_change, self._on_map_click, self._on_close = on_change, on_map_click, on_close
        base = dict(self.DEFAULTS)
        if settings:
            base.update(settings)
        else:
            base["mode"] = "mean"
        base["outside_seeds"] = [list(c) for c in base.get("outside_seeds", [])]
        self.settings = base
        x = panel_rect.x + max(0, (panel_rect.w - self.W) // 2)
        rows = 2 + len(self.STEPPERS) + 2
        h = self.HDR_H + self.PAD * 3 + self.ROW_H * rows + self.BTN_H + 40
        self.rect = pygame.Rect(x, panel_rect.y + 40, self.W, h)
        fld_w = 120
        fx = self.rect.right - self.PAD - fld_w
        y = self.rect.y + self.HDR_H + self.PAD
        self._chips = []
        for key, opts in (("mode", (("mean", "Mean"), ("dark_fraction", "Drawn"))),
                          ("edge_walls", ((True, "On"), (False, "Off")))):
            cw = (fld_w - 4) // 2
            for i, (val, _lbl) in enumerate(opts):
                self._chips.append((pygame.Rect(fx + i * (cw + 4), y, cw, self.ROW_H - 6), key, val))
            y += self.ROW_H
        self._steppers = {}
        for key, _lbl, lo, hi, scale in self.STEPPERS:
            v = int(round(float(base[key]) * scale))
            self._steppers[key] = (IntStepper(pygame.Rect(fx, y, fld_w, self.ROW_H - 6), v, lo, hi,
                                              self.font_md), scale, y)
            y += self.ROW_H
        self._seed_y = y
        self._place_rect = pygame.Rect(fx, y, fld_w, self.ROW_H - 6)
        self._clear_rect = pygame.Rect(fx, y + self.ROW_H, fld_w, self.ROW_H - 6)

    def _chip_labels(self):
        return {("mode", "mean"): "Mean", ("mode", "dark_fraction"): "Drawn",
                ("edge_walls", True): "On", ("edge_walls", False): "Off"}

    def _read_steppers(self):
        changed = False
        for key, (st, scale, _y) in self._steppers.items():
            v = st.value / scale if scale != 1 else int(st.value)
            if v != self.settings[key]:
                self.settings[key] = v
                changed = True
        return changed

    def _changed(self):
        if self._on_change:
            self._on_change(dict(self.settings))

    def _dismiss(self, ok):
        cb = self._on_close
        self._read_steppers()
        self.visible = False
        self._on_close = self._on_change = self._on_map_click = None
        if cb:
            cb(dict(self.settings) if ok else None)

    def toggle_seed(self, col, row):
        """Add an outside seed at (col, row), or remove the one already there."""
        seeds = self.settings["outside_seeds"]
        if [col, row] in seeds:
            seeds.remove([col, row])
        else:
            seeds.append([col, row])
        self._changed()

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        if event.type == pygame.KEYDOWN:
            if any(st._active for st, _s, _y in self._steppers.values()):
                for st, _s, _y in self._steppers.values():
                    st.handle(event)
                if self._read_steppers():
                    self._changed()
                return True
            if event.key == pygame.K_RETURN:
                self._dismiss(True)
                return True
            if event.key == pygame.K_ESCAPE:
                if self._placing_seed:
                    self._placing_seed = False
                else:
                    self._dismiss(False)
                return True
            return False            # arrows / +/- reach the map's pan and zoom
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if not self.rect.collidepoint(*event.pos):
                if self._placing_seed and self.settings["mode"] == "dark_fraction" \
                        and self._on_map_click:
                    self._placing_seed = False
                    self._on_map_click(event.pos)
                    return True
                return False
            for st, _s, _y in self._steppers.values():
                st.handle(event)
            if self._read_steppers():
                self._changed()
                return True
            chip = next(((k, v) for r, k, v in self._chips if r.collidepoint(*event.pos)), None)
            if chip is not None:
                if self.settings[chip[0]] != chip[1]:
                    self.settings[chip[0]] = chip[1]
                    if self.settings["mode"] != "dark_fraction":
                        self._placing_seed = False
                    self._changed()
            elif self._place_rect and self._place_rect.collidepoint(*event.pos):
                if self.settings["mode"] == "dark_fraction":
                    self._placing_seed = not self._placing_seed
            elif self._clear_rect and self._clear_rect.collidepoint(*event.pos):
                if self.settings["outside_seeds"]:
                    self.settings["outside_seeds"] = []
                    self._changed()
            elif self._ok_rect and self._ok_rect.collidepoint(*event.pos):
                self._dismiss(True)
            elif self._cancel_rect and self._cancel_rect.collidepoint(*event.pos):
                self._dismiss(False)
            return True
        if event.type in (pygame.MOUSEBUTTONDOWN, pygame.MOUSEBUTTONUP) and \
                self.rect.collidepoint(*event.pos) and event.button in (1, 3):
            return True
        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        pygame.draw.rect(surf, (28, 28, 44), self.rect, border_radius=8)
        pygame.draw.rect(surf, (110, 90, 170), self.rect, width=2, border_radius=8)
        hdr = self.font_md.render("Wall Detection", True, (220, 220, 235))
        surf.blit(hdr, (self.rect.x + self.PAD, self.rect.y + 7))
        drawn = self.settings["mode"] == "dark_fraction"
        lab_on, lab_off = (210, 210, 225), (120, 120, 135)
        x = self.rect.x + self.PAD
        y = self.rect.y + self.HDR_H + self.PAD
        for i, text in enumerate(("Detector", "Edge walls")):
            col = lab_on if (i == 0 or drawn) else lab_off
            surf.blit(self.font_md.render(text, True, col), (x, y + i * self.ROW_H + 5))
        names = self._chip_labels()
        for r, key, val in self._chips:
            on = self.settings[key] == val
            live = key == "mode" or drawn
            pygame.draw.rect(surf, (70, 60, 130) if on and live else (45, 45, 62), r, border_radius=4)
            pygame.draw.rect(surf, (150, 130, 220) if on and live else (80, 80, 100), r, 1, border_radius=4)
            t = self.font_md.render(names[(key, val)], True,
                                    (235, 235, 245) if live else (120, 120, 135))
            surf.blit(t, t.get_rect(center=r.center))
        for key, lbl, *_ in self.STEPPERS:
            st, _scale, sy = self._steppers[key]
            surf.blit(self.font_md.render(lbl, True, lab_on if drawn else lab_off), (x, sy + 5))
            st.draw(surf)
        n = len(self.settings["outside_seeds"])
        surf.blit(self.font_md.render(f"Outside seeds: {n}", True, lab_on if drawn else lab_off),
                  (x, self._seed_y + 5))
        armed = self._placing_seed
        pygame.draw.rect(surf, (70, 60, 130) if armed else (45, 45, 62), self._place_rect, border_radius=4)
        pygame.draw.rect(surf, (150, 130, 220) if armed else (80, 80, 100), self._place_rect, 1, border_radius=4)
        pt = self.font_md.render("Click map…" if armed else "Place seed", True,
                                 (235, 235, 245) if drawn else (120, 120, 135))
        surf.blit(pt, pt.get_rect(center=self._place_rect.center))
        pygame.draw.rect(surf, (60, 50, 50), self._clear_rect, border_radius=4)
        ct = self.font_md.render("Clear seeds", True, (220, 210, 210))
        surf.blit(ct, ct.get_rect(center=self._clear_rect.center))
        hint = ("Mean: the original detector. Drawn: for maps drawn with thin walls." if not drawn
                else "Click outside the building to add a seed, or on a seed to remove it. Esc cancels."
                if armed else "Place seed arms one map click, to add or remove a seed.")
        hy = self._seed_y + 2 * self.ROW_H + 2
        for line in _wrap_words(hint, self.font_sm, self.rect.w - 2 * self.PAD):
            surf.blit(self.font_sm.render(line, True, (170, 170, 185)), (x, hy))
            hy += self.font_sm.get_linesize()
        bw, bh = 96, self.BTN_H
        by = self.rect.bottom - self.PAD - bh
        self._ok_rect     = pygame.Rect(self.rect.right - self.PAD - bw, by, bw, bh)
        self._cancel_rect = pygame.Rect(self.rect.x + self.PAD, by, bw, bh)
        pygame.draw.rect(surf, (35, 90, 45), self._ok_rect, border_radius=6)
        pygame.draw.rect(surf, (90, 45, 45), self._cancel_rect, border_radius=6)
        for r, t in ((self._ok_rect, "OK"), (self._cancel_rect, "Cancel")):
            ts = self.font_md.render(t, True, (225, 225, 225))
            surf.blit(ts, ts.get_rect(center=r.center))


def _wrap_words(text, font, width):
    lines, cur = [], ""
    for w in text.split():
        trial = (cur + " " + w).strip()
        if cur and font.size(trial)[0] > width:
            lines.append(cur)
            cur = w
        else:
            cur = trial
    if cur:
        lines.append(cur)
    return lines


class NpcAutomationDialog:
    """Automate every red creature at once (live play 2026-11-04), from Agents….

    One slider, 0–5: 0 is Off (every red creature back to manual), 1–5 the automation
    difficulty (NPC_AUTOMATION_PLAN.md; 5 is the NN policy, which plays as 4 until it is
    trained). Docks over the right panel like WallDetectionDialog. OK / Enter calls
    ``on_close(level)``, Cancel / Esc ``on_close(None)``.
    """
    PAD   = 12
    HDR_H = 30
    ROW_H = 34
    BTN_H = 30
    W     = 300
    LO, HI = 0, 5

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.slider = None
        self.red_count = 0
        self._on_close = None
        self._ok_rect = self._cancel_rect = None
        self._frames_since_show = 0

    @staticmethod
    def level_label(v: int) -> str:
        return "Off" if v == 0 else f"Level {v}"

    def show(self, level, red_count, on_close, panel_rect):
        self.visible = True
        self._frames_since_show = 0
        self._on_close = on_close
        self.red_count = red_count
        x = panel_rect.x + max(0, (panel_rect.w - self.W) // 2)
        h = self.HDR_H + self.PAD * 3 + self.ROW_H * 2 + 44 + self.BTN_H
        self.rect = pygame.Rect(x, panel_rect.y + 40, self.W, h)
        sy = self.rect.y + self.HDR_H + self.PAD + self.ROW_H
        self.slider = IntSlider(pygame.Rect(self.rect.x + self.PAD, sy,
                                            self.W - 2 * self.PAD, self.ROW_H - 6),
                                level, self.LO, self.HI, self.font_md, self.level_label)
        by = self.rect.bottom - self.PAD - self.BTN_H
        self._ok_rect     = pygame.Rect(self.rect.right - self.PAD - 96, by, 96, self.BTN_H)
        self._cancel_rect = pygame.Rect(self.rect.x + self.PAD, by, 96, self.BTN_H)

    @property
    def level(self) -> int:
        return self.slider.value if self.slider else 0

    def _dismiss(self, ok):
        cb = self._on_close
        self.visible = False
        self._on_close = None
        if cb:
            cb(self.level if ok else None)

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_RETURN:
                self._dismiss(True)
            elif event.key == pygame.K_ESCAPE:
                self._dismiss(False)
            else:
                self.slider.handle(event)
            return True
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._ok_rect.collidepoint(*event.pos):
                self._dismiss(True)
            elif self._cancel_rect.collidepoint(*event.pos):
                self._dismiss(False)
            else:
                self.slider.handle(event)
            return True
        if event.type in (pygame.MOUSEMOTION, pygame.MOUSEBUTTONUP):
            self.slider.handle(event)
            return True
        return True                     # modal: nothing reaches the map behind it

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        pygame.draw.rect(surf, (28, 28, 44), self.rect, border_radius=8)
        pygame.draw.rect(surf, (110, 90, 170), self.rect, width=2, border_radius=8)
        hdr = self.font_md.render("Automate NPCs", True, (220, 220, 235))
        surf.blit(hdr, (self.rect.x + self.PAD, self.rect.y + 7))
        x = self.rect.x + self.PAD
        y = self.rect.y + self.HDR_H + self.PAD
        n = self.red_count
        what = f"{n} red creature{'s' if n != 1 else ''}"
        surf.blit(self.font_md.render(what, True, (210, 210, 225)), (x, y + 5))
        self.slider.draw(surf)
        hint = ("Off returns every red creature to manual play."
                if self.level == 0 else
                "Level 5 is the NN policy; it plays as Level 4 until trained."
                if self.level == 5 else
                "Every red creature takes its turns automatically at this level.")
        hy = self.slider.rect.bottom + 6
        for line in _wrap_words(hint, self.font_sm, self.rect.w - 2 * self.PAD):
            surf.blit(self.font_sm.render(line, True, (170, 170, 185)), (x, hy))
            hy += self.font_sm.get_linesize()
        pygame.draw.rect(surf, (35, 90, 45), self._ok_rect, border_radius=6)
        pygame.draw.rect(surf, (90, 45, 45), self._cancel_rect, border_radius=6)
        for r, t in ((self._ok_rect, "OK"), (self._cancel_rect, "Cancel")):
            ts = self.font_md.render(t, True, (225, 225, 225))
            surf.blit(ts, ts.get_rect(center=r.center))


class TeamPickerDialog:
    """Modal team/faction assignment. Lists every placed agent with a coloured team
    chip; clicking a row cycles its team (neutral → red → blue → …). Commits the
    {agent_idx: faction} map on dismiss. Scrolls if there are many agents."""
    ITEM_H   = 30
    PAD      = 12
    HDR_H    = 40
    BTN_H    = 28
    MAX_ROWS = 16

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self._hover_idx = -1
        self._rows = []            # list of (agent_idx, name)
        self._assign = {}          # agent_idx -> faction
        self._callback = None
        self._done_rect = None
        self._scroll = 0
        self._frames_since_show = 0

    def show(self, callback, agents):
        """agents: iterable of (agent_idx, name, faction)."""
        self.visible = True
        self._callback = callback
        self._rows   = [(idx, name) for (idx, name, _f) in agents]
        self._assign = {idx: f for (idx, _n, f) in agents}
        self._hover_idx = -1
        self._scroll = 0
        self._frames_since_show = 0
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 360
        nrows = max(1, min(len(self._rows), self.MAX_ROWS))
        dlg_h = self.HDR_H + nrows * self.ITEM_H + self.BTN_H + self.PAD * 3
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def _commit_and_dismiss(self):
        if self._callback:
            self._callback(dict(self._assign))
        self.visible = False

    def _list_y(self):
        return self.rect.y + self.HDR_H + self.PAD

    def _visible_rows(self):
        return min(len(self._rows), self.MAX_ROWS)

    def _cycle(self, agent_idx):
        cur = self._assign.get(agent_idx, 0)
        i = FACTION_CHOICES.index(cur) if cur in FACTION_CHOICES else 0
        self._assign[agent_idx] = FACTION_CHOICES[(i + 1) % len(FACTION_CHOICES)]

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        # Swallow the click that opened this dialog (one frame), like ElementPickerDialog.
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        if event.type == pygame.KEYDOWN:
            if event.key in (pygame.K_ESCAPE, pygame.K_RETURN):
                self._commit_and_dismiss()
                return True
        elif event.type == pygame.MOUSEWHEEL:
            maxscroll = max(0, len(self._rows) - self.MAX_ROWS)
            self._scroll = max(0, min(maxscroll, self._scroll - event.y))
            return True
        elif event.type == pygame.MOUSEMOTION:
            list_y = self._list_y()
            self._hover_idx = -1
            for vi in range(self._visible_rows()):
                r = pygame.Rect(self.rect.x + self.PAD, list_y + vi * self.ITEM_H,
                                self.rect.w - self.PAD * 2, self.ITEM_H)
                if r.collidepoint(*event.pos):
                    self._hover_idx = vi + self._scroll
                    break
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._done_rect and self._done_rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            if not self.rect.collidepoint(*event.pos):
                self._commit_and_dismiss()
                return True
            list_y = self._list_y()
            for vi in range(self._visible_rows()):
                r = pygame.Rect(self.rect.x + self.PAD, list_y + vi * self.ITEM_H,
                                self.rect.w - self.PAD * 2, self.ITEM_H)
                if r.collidepoint(*event.pos):
                    self._cycle(self._rows[vi + self._scroll][0])
                    return True
            return True
        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))
        pygame.draw.rect(surf, (28, 28, 44), self.rect, border_radius=8)
        pygame.draw.rect(surf, (110, 90, 170), self.rect, width=2, border_radius=8)

        hdr = self.font_md.render("Assign Teams (click to cycle)", True, (220, 220, 235))
        surf.blit(hdr, (self.rect.x + self.PAD, self.rect.y + 11))

        list_y = self._list_y()
        for vi in range(self._visible_rows()):
            ridx = vi + self._scroll
            agent_idx, name = self._rows[ridx]
            fac = self._assign.get(agent_idx, 0)
            r = pygame.Rect(self.rect.x + self.PAD, list_y + vi * self.ITEM_H,
                            self.rect.w - self.PAD * 2, self.ITEM_H)
            if ridx == self._hover_idx:
                pygame.draw.rect(surf, (44, 44, 66), r, border_radius=4)
            chip = pygame.Rect(r.x + 4, r.y + (self.ITEM_H - 18) // 2, 56, 18)
            pygame.draw.rect(surf, faction_color(fac), chip, border_radius=4)
            ct = self.font_sm.render(faction_name(fac), True, (20, 20, 20))
            surf.blit(ct, ct.get_rect(center=chip.center))
            lbl = self.font_md.render(name, True, (220, 220, 235))
            surf.blit(lbl, (chip.right + 12, r.y + (self.ITEM_H - lbl.get_height()) // 2))

        bw, bh = 110, self.BTN_H
        self._done_rect = pygame.Rect(self.rect.centerx - bw // 2,
                                      self.rect.bottom - self.PAD - bh, bw, bh)
        pygame.draw.rect(surf, (35, 90, 45), self._done_rect, border_radius=6)
        dt = self.font_md.render("Done", True, (220, 220, 220))
        surf.blit(dt, dt.get_rect(center=self._done_rect.center))


class NamePromptDialog:
    """Tiny modal text prompt: a single editable line + OK/Cancel. Used by the
    agent right-click menu to rename a placed agent. Commits `callback(new_name)`
    on OK/Enter (only when non-empty, unless ``allow_empty``); Esc/Cancel/click-outside
    dismisses."""
    PAD   = 14
    BTN_H = 28
    INP_H = 30

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self._text = ""
        self._title = ""
        self._callback = None
        self._ok_rect = None
        self._cancel_rect = None
        self._frames_since_show = 0
        self._allow_empty = False

    def show(self, current_text, callback, title="Rename Agent", allow_empty=False):
        self.visible = True
        self._allow_empty = allow_empty
        self._text = current_text or ""
        self._caret = None
        self._title = title
        self._callback = callback
        self._frames_since_show = 0
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 380
        dlg_h = self.PAD * 4 + 22 + self.INP_H + self.BTN_H
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def _commit(self):
        new = self._text.strip()
        if (new or self._allow_empty) and self._callback:
            self._callback(new)
        self.visible = False

    def _dismiss(self):
        self.visible = False

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False
        # Swallow the click that opened this dialog (one frame), like TeamPickerDialog.
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True
        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self._dismiss()
            elif event.key == pygame.K_RETURN:
                self._commit()
            else:
                self._text, self._caret, _ = edit_line(self._text, self._caret, event)
            return True
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self._ok_rect and self._ok_rect.collidepoint(*event.pos):
                self._commit()
            elif self._cancel_rect and self._cancel_rect.collidepoint(*event.pos):
                self._dismiss()
            elif not self.rect.collidepoint(*event.pos):
                self._dismiss()
            return True
        return False

    def draw(self, surf):
        if not self.visible or not self.rect:
            return
        self._frames_since_show += 1
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 140))
        surf.blit(overlay, (0, 0))
        pygame.draw.rect(surf, (28, 28, 44), self.rect, border_radius=8)
        pygame.draw.rect(surf, (110, 90, 170), self.rect, width=2, border_radius=8)

        hdr = self.font_md.render(self._title, True, (220, 220, 235))
        surf.blit(hdr, (self.rect.x + self.PAD, self.rect.y + self.PAD))

        inp = pygame.Rect(self.rect.x + self.PAD, self.rect.y + self.PAD + 24,
                          self.rect.w - self.PAD * 2, self.INP_H)
        pygame.draw.rect(surf, (18, 18, 28), inp, border_radius=4)
        pygame.draw.rect(surf, (140, 140, 170), inp, width=1, border_radius=4)
        txt = self.font_md.render(self._text, True, (235, 235, 245))
        surf.blit(txt, (inp.x + 6, inp.centery - txt.get_height() // 2))
        cx = caret_x(self.font_md, self._text, self._caret, inp.x + 6)
        pygame.draw.line(surf, (235, 235, 245), (cx, inp.y + 4), (cx, inp.bottom - 4))

        bw, bh = 90, self.BTN_H
        by = self.rect.bottom - self.PAD - bh
        self._ok_rect = pygame.Rect(self.rect.right - self.PAD - bw, by, bw, bh)
        self._cancel_rect = pygame.Rect(self._ok_rect.x - self.PAD - bw, by, bw, bh)
        pygame.draw.rect(surf, (35, 90, 45), self._ok_rect, border_radius=6)
        pygame.draw.rect(surf, (90, 45, 45), self._cancel_rect, border_radius=6)
        ot = self.font_md.render("OK", True, (220, 220, 220))
        ct = self.font_md.render("Cancel", True, (220, 220, 220))
        surf.blit(ot, ot.get_rect(center=self._ok_rect.center))
        surf.blit(ct, ct.get_rect(center=self._cancel_rect.center))


# Set of general-feat names (for splitting feats vector between origin + general pickers).
GENERAL_FEAT_NAMES = {row[0] for row in GENERAL_FEATS}
# Set of epic-boon feat names. They ride the same stats.feats vector and are selected in
# the same FeatDialog as general feats, so they share the general-feat picker state.
EPIC_BOON_FEAT_NAMES = {row[0] for row in EPIC_BOON_FEATS}


class StatsDialog:
    """
    Modal dialog showing and editing D&D 5.5e stats for a placed agent.
    Right-click an agent on the map to open.
    Callback: callback(agent_idx, new_stats_obj) called on OK.
    """
    DLG_W = 610
    DLG_H = 980   # +52 for the +Hit / Spell Attack / Spell DC row, +48 for the species sub-choices
    HDR_H = 36
    BTN_H = 32
    PAD   = 14

    C_BG      = (22,  22,  34)
    C_BORDER  = (80,  80, 120)
    C_HDR     = (34,  34,  56)
    C_SECT    = (110, 110, 160)
    C_LABEL   = (160, 160, 200)
    C_MOD_POS = ( 90, 200,  90)
    C_MOD_NEG = (200,  80,  80)
    C_MOD_ZRO = (150, 150, 180)
    C_HP_GOOD = ( 60, 185,  60)
    C_HP_WARN = (220, 160,  30)
    C_HP_CRIT = (200,  50,  50)
    C_HP_BG   = ( 35,  35,  50)
    C_CANCEL  = ( 90,  40,  40)
    C_CANCEL_H= (120,  55,  55)
    C_OK      = ( 35,  90,  45)
    C_OK_H    = ( 50, 125,  65)

    # Origin feats (2024 PHB). One per PC; "NONE" = no feat. The combat-relevant feats
    # (Tough/Alert/Savage Attacker/Tavern Brawler/Lucky) are wired into the engine; the
    # rest are stored for completeness (effects out of combat — see known_limitations.md).
    ORIGIN_FEATS = ["NONE", "Alert", "Crafter", "Healer", "Lucky", "Magic Initiate",
                    "Musician", "Savage Attacker", "Skilled", "Tavern Brawler", "Tough"]

    # Species with engine effects: the engine's table (species.hpp). "NONE" = no species
    # (stats.species == "").
    SPECIES = ["NONE"] + list(rpg.species_names())
    # Granted-spell ability picks (D2): label -> SaveAbility ordinal.
    SPECIES_ABILITIES = [("INT", 3), ("WIS", 4), ("CHA", 5)]

    # Ordered ability-score fields
    ABILITIES = [
        ("STR", "str"),  ("DEX", "dex"), ("CON", "con"),
        ("INT", "intel"),("WIS", "wis"), ("CHA", "cha"),
    ]
    COMBAT = [
        ("Current HP",    "hp_cur",       0, 999),
        ("Max HP",        "hp_max",       1, 999),
        ("Temp HP",       "temp_hp",      0, 999),
        ("Armor Class",   "base_ac",      1,  30),
        # Total initiative modifier (stats.initiative_modifier). Not a stats field:
        # on OK, a changed value is stored as stats.initiative_bonus (on_stats_ok).
        ("Initiative",    "initiative", -10,  30),
        ("Prof. Bonus",   "prof_bonus",   2,   6),
        ("Walk (ft)",     "speed_walk",   0, 120),
        ("Swim (ft)",     "speed_swim",   0, 120),
        ("Fly (ft)",      "speed_fly",    0, 120),
        ("Burrow (ft)",   "speed_burrow", 0, 120),
        ("# Attacks",     "num_attacks",  1,  10),
        # Flat DM bonuses: +Hit to every attack roll (weapon and spell), then spell-only extras.
        ("+Hit (all attacks)", "attack_bonus",       -10, 20),
        ("+Spell Attack",      "spell_attack_bonus", -10, 20),
        ("+Spell Save DC",     "spell_dc_bonus",     -10, 20),
    ]

    def __init__(self, font_sm, font_md, font_lg, spells=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.font_lg = font_lg
        self.spells = spells or []
        self.active              = False
        self._agent_idx          = -1
        self._agent_name         = ""
        self._class_name         = "None"
        self._subclass_name      = "None"
        self._blessed_strike_name = "NONE"   # Cleric L7 Blessed Strikes choice
        self._blessed_strike_rects: dict = {}
        self._hunter_prey_name = "NONE"          # Hunter L3 Hunter's Prey choice
        self._hunter_prey_rects: dict = {}
        self._defensive_tactics_name = "NONE"    # Hunter L7 Defensive Tactics choice
        self._defensive_tactics_rects: dict = {}
        # Wild Heart Barbarian choices (L3 Rage of the Wilds, L6 Aspect, L14 Power). The table
        # adjusts them here; they're read-only while raging, since the engine applies the choice
        # at Rage start and undoes whatever is set at Rage end.
        self._wild_heart_rage_name = "NONE"
        self._wild_heart_rage_rects: dict = {}
        self._wild_heart_aspect_name = "NONE"
        self._wild_heart_aspect_rects: dict = {}
        self._wild_heart_power_name = "NONE"
        self._wild_heart_power_rects: dict = {}
        self._wild_heart_locked = False
        self._char_level         = 1
        # Multiclassing (MULTICLASSING_PLAN.md Phase 5): the class cycle + level
        # stepper + subclass picker edit ONE *focused* class at a time; these two
        # maps hold the whole build across focus switches. _class_name is the
        # currently-focused class, _char_level its level, _subclass_name its subclass.
        self._class_levels: dict = {}   # {class_enum_name: level>0}
        self._subclasses: dict   = {}   # {class_enum_name: subclass_enum_name}
        self._cb                 = None
        self.steppers: dict      = {}   # populated in open()
        self.prof_flags: dict    = {}   # save_prof_<ability> -> bool
        self._prof_rects: dict   = {}   # same keys -> pygame.Rect
        self._class_rects: dict  = {}   # class cycle button rects
        self._subclass_rects: dict = {}  # subclass cycle button rects
        self._char_level_stepper = None  # IntStepper for character level
        self._is_npc             = False
        self._npc_spell_groups   = {}    # {N: [spell_names]}
        self._npc_add_group_rect = None
        self._spell_selection_dialog = None
        self._eldritch_invocations = []  # Warlock eldritch invocations (list of int codes)
        self._invocation_rects = {}      # invocation code -> pygame.Rect for checkboxes
        self._invocation_dialog = None   # scrollable picker (Warlock only)
        self._invocation_btn_rect = None # "Invocations..." launch button
        self._origin_feat        = "NONE"  # one origin feat per PC (cycle picker)
        self._origin_feat_rects: dict = {}
        self._species            = "NONE"  # species (cycle picker, PCs only)
        self._species_rects: dict = {}
        self._species_option     = ""      # D2 sub-choices, kept valid for self._species
        self._species_size       = ""
        self._species_ability    = 3       # SaveAbility ordinal (INT)
        self._species_skill      = ""      # Skillful (Human, D12): "" = none
        self._versatile_feat     = "NONE"  # Versatile (Human, D13): the second origin feat
        self._species_sub_rects: dict = {} # attr -> {"left", "right", "available"}
        self._feat_dialog        = None    # General Feats multi-select picker (PCs)
        self._feat_btn_rect      = None    # "Feats..." launch button
        self._general_feats      = set()   # selected general feat names
        self._element_dialog     = None    # Elemental Adept element picker (opened from the feat picker)
        self._elemental_adept_types = []   # MagicDamage_t indices chosen for Elemental Adept
        self._touched_picks      = {}      # Fey / Shadow Touched: {feat: (spell, ability)} (D2)
        self._touched_default_ability = 5  # the ability a fresh pick starts on
        self._picker_queue       = []      # pickers to open, in turn, when the open one closes
        self._irresistible_offense_ability = 0  # Boon of Irresistible Offense: 0=STR, 1=DEX (Overwhelming Strike)
        self._draconic_affinity_type = -1  # Draconic L6: chosen ancestry element (-1 = not set)
        self._draconic_affinity_btn_rect = None  # "Dragon Ancestry" button rect in draw()
        self._metamagic_options    = []    # Sorcerer Metamagic (list of int MetamagicOption values)
        self._metamagic_dialog     = None  # scrollable picker (Sorcerer L2+)
        self._metamagic_btn_rect   = None  # "Metamagic..." launch button
        self._arcane_shot_options  = []    # Arcane Archer known options (int ArcaneShotOption values)
        self._arcane_shot_dialog   = None  # picker (Fighter L3+ Arcane Archer)
        self._arcane_shot_btn_rect = None  # "Arcane Shot..." launch button

    # ── public API ───────────────────────────────────────────────────────────
    def open(self, screen, agent_idx: int, agent_name: str, stats, class_name: str, char_level: int, callback, is_npc=False, npc_spell_groups=None, armor_list=None, subclass_name: str = "NONE", blessed_strike_name: str = "NONE", hunter_prey_name: str = "NONE", defensive_tactics_name: str = "NONE",
             weapon=None, item_bonuses=None, wild_heart_rage_name: str = "NONE",
             wild_heart_aspect_name: str = "NONE", wild_heart_power_name: str = "NONE",
             wild_heart_locked: bool = False):
        self.active             = True
        # Live totals in the +Hit / +Spell labels (like Armor Class): the stats object is
        # this dialog's own copy (on OK the app re-reads the engine's), so _bonus_totals
        # may write the stepper values onto it to ask the engine for the to-hit.
        self._preview_stats     = stats
        self._preview_weapon    = weapon if (weapon is not None and weapon.name) else None
        self._item_bonuses      = item_bonuses
        self._agent_idx         = agent_idx
        self._agent_name        = agent_name
        self._class_name        = class_name
        self._subclass_name     = subclass_name
        self._blessed_strike_name = blessed_strike_name
        self._hunter_prey_name  = hunter_prey_name
        self._defensive_tactics_name = defensive_tactics_name
        self._wild_heart_rage_name = wild_heart_rage_name
        self._wild_heart_aspect_name = wild_heart_aspect_name
        self._wild_heart_power_name = wild_heart_power_name
        self._wild_heart_locked = bool(wild_heart_locked)
        self._wild_heart_rage_rects = {}; self._wild_heart_aspect_rects = {}; self._wild_heart_power_rects = {}
        # Build the multiclass maps straight off the stats object (class_levels is a
        # list indexed by the CharacterClass enum). class_name/char_level passed in
        # are the PRIMARY class / TOTAL level; the focused stepper edits the focused
        # class's OWN level, so seed _char_level from the per-class map.
        self._class_levels = {}
        if hasattr(stats, "class_levels"):
            for i, lvl in enumerate(stats.class_levels):
                if lvl > 0:
                    self._class_levels[rpg.CharacterClass(i).name] = int(lvl)
        if not self._class_levels and class_name not in (None, "None"):
            self._class_levels[class_name] = char_level
        self._subclasses = self._read_subclasses(stats)
        # Focus the primary class; its own level + subclass drive the pickers.
        self._char_level        = self._class_levels.get(class_name, char_level)
        self._subclass_name     = self._subclasses.get(class_name, subclass_name)
        self._cb                = callback
        self._is_npc            = is_npc
        self._npc_spell_groups  = dict(npc_spell_groups) if npc_spell_groups else {}
        self._armor_list        = armor_list or []
        self._eldritch_invocations = list(stats.eldritch_invocations) if hasattr(stats, 'eldritch_invocations') else []
        self._metamagic_options = [int(m) for m in stats.metamagic_options] if hasattr(stats, 'metamagic_options') else []
        self._arcane_shot_options = [int(o) for o in getattr(stats, 'arcane_shot_options', [])]
        # Origin feat: show the one currently on the agent (first that's an origin feat), else NONE.
        cur_feats = list(stats.feats) if hasattr(stats, 'feats') else []
        _origins = [f for f in cur_feats if f in self.ORIGIN_FEATS]
        self._origin_feat = _origins[0] if _origins else "NONE"
        self._versatile_feat = _origins[1] if len(_origins) > 1 else "NONE"
        self._species_skill = getattr(stats, "species_skill", "") or ""
        self._species = getattr(stats, "species", "") or "NONE"
        self._species_option = getattr(stats, "species_option", "") or ""
        self._species_size = getattr(stats, "species_size", "") or ""
        self._species_ability = int(getattr(stats, "species_spell_ability", 3))
        self._normalize_species_choices()
        # Epic boons ride the same picker/set as general feats (both live in stats.feats).
        self._general_feats = {f for f in cur_feats
                               if f in GENERAL_FEAT_NAMES or f in EPIC_BOON_FEAT_NAMES}
        self._elemental_adept_types = list(stats.elemental_adept_types) if hasattr(stats, 'elemental_adept_types') else []
        self._touched_picks = touched_picks(stats)
        self._touched_default_ability = default_ability(stats)
        self._picker_queue = []
        self._irresistible_offense_ability = int(stats.irresistible_offense_ability) if hasattr(stats, 'irresistible_offense_ability') else 0
        self._draconic_affinity_type = int(stats.draconic_affinity_type) if hasattr(stats, 'draconic_affinity_type') else -1
        self._feat_dialog = FeatDialog(self.font_sm, self.font_md)
        self._element_dialog = ElementPickerDialog(self.font_sm, self.font_md)
        self._spell_selection_dialog = SpellSelectionDialog(self.spells, self.font_sm, self.font_md) if self.spells else None
        self._invocation_dialog = InvocationDialog(self.font_sm, self.font_md)
        self._metamagic_dialog = MetamagicDialog(self.font_sm, self.font_md)
        self._arcane_shot_dialog = ArcaneShotDialog(self.font_sm, self.font_md)
        self._build_steppers(self._dlg(screen), stats)

    # Per-class subclass stats field + enum type (name matches the class picker).
    SUBCLASS_FIELDS = {
        "Barbarian": ("barbarian_subclass", "BarbianSubclass"),
        "Fighter":   ("fighter_subclass",   "FighterSubclass"),
        "Druid":     ("druid_circle",       "DruidCircle"),
        "Monk":      ("monk_subclass",      "MonkSubclass"),
        "Paladin":   ("paladin_oath",       "PaladinOath"),
        "Wizard":    ("wizard_subclass",    "WizardSubclass"),
        "Warlock":   ("warlock_subclass",   "WarlockSubclass"),
        "Rogue":     ("rogue_subclass",     "RogueSubclass"),
        "Cleric":    ("cleric_subclass",    "ClericSubclass"),
        "Bard":      ("bard_subclass",      "BardCollege"),
        "Sorcerer":  ("sorcerer_subclass",  "SorcererSubclass"),
        "Ranger":    ("ranger_subclass",    "RangerSubclass"),
    }

    @staticmethod
    def _class_order() -> list[str]:
        """Class enum names in ordinal order (skips the None sentinel). The primary
        class is the lowest-ordinal member, matching C++ recompute_class_mirrors."""
        members = [(n, int(v)) for n, v in rpg.CharacterClass.__members__.items()]
        return [n for n, v in sorted(members, key=lambda kv: kv[1]) if v > 0]

    def _read_subclasses(self, stats) -> dict:
        """Read each membered class's subclass enum name off the stats object."""
        out = {}
        for cls in self._class_levels:
            field = self.SUBCLASS_FIELDS.get(cls)
            if field and hasattr(stats, field[0]):
                out[cls] = getattr(stats, field[0]).name
        return out

    def _get_available_subclasses(self, class_name: str) -> list[str]:
        """Return list of available subclasses for a given class (using enum names)."""
        subclasses = {
            "Barbarian": ["NONE", "Berserker", "WildHeart", "WorldTree", "Zealot"],
            "Fighter": ["NONE", "Champion", "BattleMaster", "PsiWarrior", "EldritchKnight", "ArcaneArcher"],
            "Druid": ["NONE", "CircleOfMoon", "CircleOfLand", "CircleOfSea", "CircleOfStars"],
            "Monk": ["NONE", "WarriorOfTheOpenHand", "WarriorOfMercy", "WarriorOfShadow", "WarriorOfFourElements"],
            "Paladin": ["NONE", "OathOfDevotion", "OathOfVengeance", "OathOfAncients", "OathOfGlory"],
            "Wizard": ["NONE", "Abjurer", "Diviner", "Evoker"],
            "Warlock": ["NONE", "Archfey", "Celestial", "Fiend", "GreatOldOne"],
            "Rogue": ["NONE", "ArcaneTrickster", "Assassin", "Soulknife", "Thief"],
            "Cleric": ["NONE", "LifeDomain", "LightDomain", "TrickeryDomain", "WarDomain", "GraveDomain"],
            "Bard": ["NONE", "Dance", "Glamour", "Lore", "Valor", "Whispers"],
            "Sorcerer": ["NONE", "Aberrant", "Clockwork", "Draconic", "WildMagic"],
            "Ranger": ["NONE", "Hunter", "BeastMaster", "FeyWanderer", "GloomStalker"],
        }
        return subclasses.get(class_name, ["NONE"])

    def _display_subclass_name(self, enum_name: str) -> str:
        """Convert enum name to display name for UI."""
        if enum_name == "NONE":
            return "None"
        return enum_name

    # ── geometry ─────────────────────────────────────────────────────────────
    # The dialog is laid out in its own DLG_W x DLG_H coordinates and drawn to an
    # offscreen surface, which is shrunk to fit a window shorter (or narrower) than
    # the dialog and centred on it. Its rows sit at fixed pixel positions and do not
    # scroll, so shrinking is how it fits a small window.
    FIT_MARGIN = 10
    MIN_SCALE  = 0.4

    def _dlg(self, screen=None) -> pygame.Rect:
        """The dialog's rect in its own (unscaled) coordinates."""
        return pygame.Rect(0, 0, self.DLG_W, self.DLG_H)

    def _placement(self, screen):
        """(scale, dest): how much the dialog is shrunk to fit ``screen``, and the
        screen rect it is drawn into."""
        sw, sh = screen.get_size()
        m = self.FIT_MARGIN
        s = min(1.0, (sw - 2 * m) / self.DLG_W, (sh - 2 * m) / self.DLG_H)
        s = max(s, self.MIN_SCALE)
        w, h = round(self.DLG_W * s), round(self.DLG_H * s)
        return s, pygame.Rect((sw - w) // 2, (sh - h) // 2, w, h)

    def _to_local(self, pos, screen):
        """A screen position in the dialog's own coordinates."""
        s, dest = self._placement(screen)
        return (int((pos[0] - dest.x) / s), int((pos[1] - dest.y) / s))

    def _local_event(self, event, screen):
        """``event`` with its mouse position moved into the dialog's coordinates."""
        if not hasattr(event, "pos"):
            return event
        d = dict(event.dict)
        d["pos"] = self._to_local(event.pos, screen)
        return pygame.event.Event(event.type, d)

    def _overlays(self):
        """The pickers opened from this dialog. They place themselves on the real
        screen, so they are drawn and fed events outside the dialog's scaling."""
        return [d for d in (self._invocation_dialog, self._metamagic_dialog,
                            self._arcane_shot_dialog,
                            self._feat_dialog, self._element_dialog,
                            self._spell_selection_dialog if self._is_npc else None) if d]

    def _cancel_rect(self, dlg) -> pygame.Rect:
        return pygame.Rect(dlg.right - 220,
                           dlg.bottom - self.BTN_H - self.PAD,
                           100, self.BTN_H)

    def _ok_rect(self, dlg) -> pygame.Rect:
        return pygame.Rect(dlg.right - 110,
                           dlg.bottom - self.BTN_H - self.PAD,
                           100, self.BTN_H)

    # ── stepper layout ───────────────────────────────────────────────────────
    def _build_steppers(self, dlg, stats):
        """Create / reset all IntStepper widgets from a Stats object."""
        from types import SimpleNamespace
        # import here to avoid circular; IntStepper is defined below this class
        # (they both exist in the same module, so this is fine at runtime)

        PAD, W = self.PAD, self.DLG_W
        y = dlg.y + self.HDR_H + PAD + 18 + 16  # after header + sect label + col labels

        # ── Ability scores (6 in a row) ───────────────────────────────────
        col_w  = (W - PAD * 2) // 6
        step_h = 28
        CB_H   = 16   # height (and width) of each proficiency checkbox
        for i, (lbl, key) in enumerate(self.ABILITIES):
            x = dlg.x + PAD + i * col_w
            val = getattr(stats, key, 10)
            r = pygame.Rect(x, y, col_w - 4, step_h)
            self.steppers[key] = IntStepper(r, val, 1, 30, self.font_md)

        # ── Saving throw proficiency checkboxes (one per ability column) ──
        # Sit below the modifier text and the SAVE PROF. label row:
        # step_h + 2 (mod gap) + 14 (mod h) + 4 (gap) + 16 (label row)
        cb_y = y + step_h + 2 + 14 + 4 + 16
        self._prof_rects = {}
        self.prof_flags  = {}
        for i, (lbl, key) in enumerate(self.ABILITIES):
            flag_key = f"save_prof_{key}"
            cx = dlg.x + PAD + i * col_w + (col_w - CB_H) // 2
            self._prof_rects[flag_key] = pygame.Rect(cx, cb_y, CB_H, CB_H)
            self.prof_flags[flag_key]  = getattr(stats, flag_key, False)

        # ── Skill proficiency row: Athletics (forces doors off their frame) and
        # Sleight of Hand (picks door locks). Its own row under the save boxes, after a
        # "SKILL PROF." label; each label is drawn to the left of its box.
        sk_y = cb_y + CB_H + 10
        _x = dlg.x + PAD + self.font_sm.size("SKILL PROF.")[0] + 24
        _x += self.font_sm.size("Athletics")[0] + 6
        self._athletics_rect = pygame.Rect(_x, sk_y, CB_H, CB_H)
        self.prof_flags["athletics_prof"] = getattr(stats, "athletics_prof", False)
        _x = self._athletics_rect.right + 24 + self.font_sm.size("Sleight of Hand")[0] + 6
        self._sleight_rect = pygame.Rect(_x, sk_y, CB_H, CB_H)
        self.prof_flags["sleight_of_hand_prof"] = getattr(stats, "sleight_of_hand_prof", False)

        # ── Combat stats (2 cols) ────────────────────────────────────────
        # Row starts below the skill row: sk_y + CB_H + gap + sect label + pad
        cy = sk_y + CB_H + 10 + 18 + 16
        half = (W - PAD * 3) // 2
        ROW = 52   # vertical stride per row
        # Build positions for 8 entries: pairs fill left/right, last row centred if odd
        positions = []
        for i, _ in enumerate(self.COMBAT):
            row_idx = i // 2
            col_idx = i  % 2
            cx  = dlg.x + PAD + col_idx * (half + PAD)
            ccy = cy + row_idx * ROW
            positions.append((cx, ccy))
        for (lbl, key, lo, hi), (cx, ccy) in zip(self.COMBAT, positions):
            r = pygame.Rect(cx, ccy, half, step_h)
            if key == "initiative":
                val = int(getattr(stats, "initiative_modifier", 0))
            else:
                val = getattr(stats, key, lo)
            self.steppers[key] = IntStepper(r, val, lo, hi, self.font_md)
        # The initiative shown at open: on OK an unchanged value keeps the stored bonus,
        # so editing DEX or prof still moves initiative the way it should.
        self.steppers["initiative"].start = self.steppers["initiative"].value

        # ── Character level stepper (Python-only, not in C++ stats) ────────
        # Below the combat stats and the HP bar (10 gap + 18 bar), with room for its label.
        last_row_idx = (len(self.COMBAT) - 1) // 2
        last_bottom = cy + last_row_idx * ROW + step_h
        char_level_y = last_bottom + 10 + 18 + 12 + 14
        char_level_rect = pygame.Rect(dlg.x + PAD, char_level_y, half, step_h)
        # lo=0 so a focused class can be dropped from the multiclass build (0 levels).
        self._char_level_stepper = IntStepper(char_level_rect, self._char_level, 0, 20, self.font_md)

    _CAST_KEYS = ("str", "dex", "con", "intel", "wis", "cha")
    _CAST_NAMES = ("STR", "DEX", "CON", "INT", "WIS", "CHA")

    def _bonus_totals(self) -> dict:
        """Label suffixes for the bonus steppers, from the live stepper values:
        +Hit → the first weapon's to-hit; +Spell Attack / DC → the spell totals, with the
        carried items' spell bonuses. {} before open."""
        s, sv = getattr(self, "_preview_stats", None), self.steppers
        if s is None or "attack_bonus" not in sv:
            return {}
        out = {}
        prof = sv["prof_bonus"].value
        ib = getattr(self, "_item_bonuses", None)
        w = getattr(self, "_preview_weapon", None)
        if w is not None:
            for k in self._CAST_KEYS:
                setattr(s, k, sv[k].value)
            s.prof_bonus = prof
            s.attack_bonus = sv["attack_bonus"].value
            hit = rpg.CombatEngine.attack_modifier(w, s) + w.bonus_hit
            out["attack_bonus"] = f"{w.name} {hit:+d}"
        ab = int(getattr(s, "spellcasting_ability", 5))
        ab = ab if 0 <= ab < 6 else 5
        mod = _dnd_mod(sv[self._CAST_KEYS[ab]].value)
        atk = (prof + mod + sv["attack_bonus"].value + sv["spell_attack_bonus"].value
               + (ib.spell_attack if ib is not None else 0))
        dc = 8 + prof + mod + sv["spell_dc_bonus"].value + (ib.spell_dc if ib is not None else 0)
        out["spell_attack_bonus"] = f"{self._CAST_NAMES[ab]} {atk:+d}"
        out["spell_dc_bonus"] = f"DC {dc}"
        return out

    # ── events ───────────────────────────────────────────────────────────────
    def handle(self, event, screen) -> bool:
        if not self.active:
            return False
        dlg = self._dlg(screen)

        # NPC spell picker (opened from a group's [+]) is modal-on-top, in screen coords.
        if (self._is_npc and self._spell_selection_dialog
                and self._spell_selection_dialog.visible):
            self._spell_selection_dialog.handle(event)
            return True

        # Invocation picker is modal-on-top: it consumes all events while open.
        if self._invocation_dialog and self._invocation_dialog.visible:
            self._invocation_dialog.handle(event)
            return True

        # Metamagic picker is modal-on-top too.
        if self._metamagic_dialog and self._metamagic_dialog.visible:
            self._metamagic_dialog.handle(event)
            return True

        # Arcane Shot picker is modal-on-top too.
        if self._arcane_shot_dialog and self._arcane_shot_dialog.visible:
            self._arcane_shot_dialog.handle(event)
            return True

        # Element picker (Elemental Adept, the Touched feats' picks) is modal-on-top, above
        # the feat picker it can be opened over. When it closes, the next queued picker opens.
        if self._element_dialog and self._element_dialog.visible:
            self._element_dialog.handle(event)
            if not self._element_dialog.visible and self._picker_queue:
                self._picker_queue.pop(0)()
            return True

        # General Feats picker is modal-on-top too.
        if self._feat_dialog and self._feat_dialog.visible:
            self._feat_dialog.handle(event)
            return True

        # Everything below works in the dialog's own coordinates (see _placement).
        event = self._local_event(event, screen)

        # Let steppers see every event first so a focused field can consume
        # Escape/Enter before the dialog itself acts on Escape.
        any_field_active = any(st._active for st in self.steppers.values())
        if self._char_level_stepper:
            any_field_active = any_field_active or self._char_level_stepper._active
        for st in self.steppers.values():
            st.handle(event)
        if self._char_level_stepper:
            self._char_level_stepper.handle(event)

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE and not any_field_active:
                self.active = False
                return True
            if event.key == pygame.K_RETURN and not any_field_active:
                self._confirm()
                return True

        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            # Invocations "Choose..." button → open the scrollable picker.
            if self._invocation_btn_rect and self._invocation_btn_rect.collidepoint(event.pos):
                if self._invocation_dialog:
                    eff_level = self._char_level_stepper.value if self._char_level_stepper else self._char_level
                    self._invocation_dialog.show(self._on_invocations_chosen,
                                                 self._eldritch_invocations, eff_level)
                return True

            # Metamagic "Choose..." button → open the scrollable picker (Sorcerer L2+).
            if self._metamagic_btn_rect and self._metamagic_btn_rect.collidepoint(event.pos):
                if self._metamagic_dialog:
                    eff_level = self._char_level_stepper.value if self._char_level_stepper else self._char_level
                    self._metamagic_dialog.show(self._on_metamagic_chosen,
                                                self._metamagic_options, eff_level)
                return True

            # Arcane Shot "Choose..." button → known-option picker (Arcane Archer L3+).
            if self._arcane_shot_btn_rect and self._arcane_shot_btn_rect.collidepoint(event.pos):
                if self._arcane_shot_dialog:
                    eff_level = self._char_level_stepper.value if self._char_level_stepper else self._char_level
                    self._arcane_shot_dialog.show(self._on_arcane_shots_chosen,
                                                  self._arcane_shot_options, eff_level)
                return True

            # General Feats "Choose..." button → open the multi-select picker.
            if self._feat_btn_rect and self._feat_btn_rect.collidepoint(event.pos):
                if self._feat_dialog:
                    self._feat_dialog.show(self._on_feats_chosen, self._general_feats,
                                           on_pick=self._open_touched_picker,
                                           pick_label=self._touched_label)
                return True

            # Dragon Ancestry picker (Draconic Sorcerer L6+): single-select element type.
            if self._draconic_affinity_btn_rect and self._draconic_affinity_btn_rect.collidepoint(event.pos):
                if self._element_dialog:
                    cur = [self._draconic_affinity_type] if self._draconic_affinity_type >= 0 else []
                    self._element_dialog.show(self._on_draconic_elem_chosen, DRACONIC_AFFINITY_OPTIONS,
                                              current_values=cur, multi=False,
                                              title="Dragon Ancestry — element")
                return True

            # NPC checkbox and spell group interactions
            if hasattr(self, '_npc_checkbox_rect') and self._npc_checkbox_rect:
                if self._npc_checkbox_rect.collidepoint(event.pos):
                    self._is_npc = not self._is_npc
                    if not self._is_npc:
                        self._npc_spell_groups = {}
                    return True

            # NPC spell add/remove buttons
            if self._is_npc and hasattr(self, '_npc_spell_rects'):
                for (group_n, spell_name), btn_rect in self._npc_spell_rects.get('remove', {}).items():
                    if btn_rect.collidepoint(event.pos):
                        if str(group_n) in self._npc_spell_groups:
                            self._npc_spell_groups[str(group_n)].remove(spell_name)
                        return True

                for group_n, btn_rect in self._npc_spell_rects.get('add', {}).items():
                    if btn_rect.collidepoint(event.pos):
                        if self._spell_selection_dialog:
                            self._spell_selection_dialog.show(lambda spell: self._add_npc_spell(group_n, spell))
                        return True

            # Add Group button
            if self._is_npc and self._npc_add_group_rect and self._npc_add_group_rect.collidepoint(event.pos):
                # For simplicity, just add perDay3 with next available N
                max_n = max([int(k) for k in self._npc_spell_groups.keys()], default=0)
                self._npc_spell_groups[str(max_n + 1)] = []
                return True

            # Class cycle buttons — cycling CHANGES which class is *focused* (edited by
            # the level stepper + subclass picker). Commit the focused class first so its
            # level/subclass survive the switch, then load the newly-focused class.
            if self._class_rects:
                available = self._class_rects.get("available", [])
                left_rect = self._class_rects.get("left")
                right_rect = self._class_rects.get("right")
                if available and left_rect and left_rect.collidepoint(event.pos):
                    self._commit_focused()
                    idx = available.index(self._class_name) if self._class_name in available else 0
                    self._class_name = available[(idx - 1) % len(available)]
                    self._load_focused()
                    return True
                if available and right_rect and right_rect.collidepoint(event.pos):
                    self._commit_focused()
                    idx = available.index(self._class_name) if self._class_name in available else 0
                    self._class_name = available[(idx + 1) % len(available)]
                    self._load_focused()
                    return True

            # Subclass cycle buttons (edit the focused class's subclass)
            if self._subclass_rects:
                available = self._subclass_rects.get("available", [])
                left_rect = self._subclass_rects.get("left")
                right_rect = self._subclass_rects.get("right")
                if available and left_rect and left_rect.collidepoint(event.pos):
                    idx = available.index(self._subclass_name) if self._subclass_name in available else 0
                    self._subclass_name = available[(idx - 1) % len(available)]
                    self._subclasses[self._class_name] = self._subclass_name
                    return True
                if available and right_rect and right_rect.collidepoint(event.pos):
                    idx = available.index(self._subclass_name) if self._subclass_name in available else 0
                    self._subclass_name = available[(idx + 1) % len(available)]
                    self._subclasses[self._class_name] = self._subclass_name
                    return True

            # Blessed Strikes cycle buttons (Cleric L7+)
            if self._blessed_strike_rects:
                available = self._blessed_strike_rects.get("available", [])
                left_rect = self._blessed_strike_rects.get("left")
                right_rect = self._blessed_strike_rects.get("right")
                if available and left_rect and left_rect.collidepoint(event.pos):
                    idx = available.index(self._blessed_strike_name) if self._blessed_strike_name in available else 0
                    self._blessed_strike_name = available[(idx - 1) % len(available)]
                    return True
                if available and right_rect and right_rect.collidepoint(event.pos):
                    idx = available.index(self._blessed_strike_name) if self._blessed_strike_name in available else 0
                    self._blessed_strike_name = available[(idx + 1) % len(available)]
                    return True

            # Hunter's Prey / Defensive Tactics cycle buttons (Hunter Ranger). Each picker stores its
            # current name in an attribute; cycle it left/right within the available list.
            for rects, attr in ((self._hunter_prey_rects, "_hunter_prey_name"),
                                (self._defensive_tactics_rects, "_defensive_tactics_name"),
                                (self._wild_heart_rage_rects, "_wild_heart_rage_name"),
                                (self._wild_heart_aspect_rects, "_wild_heart_aspect_name"),
                                (self._wild_heart_power_rects, "_wild_heart_power_name")):
                if not rects:
                    continue
                available = rects.get("available", [])
                left_rect = rects.get("left")
                right_rect = rects.get("right")
                cur = getattr(self, attr)
                if available and left_rect and left_rect.collidepoint(event.pos):
                    idx = available.index(cur) if cur in available else 0
                    setattr(self, attr, available[(idx - 1) % len(available)])
                    return True
                if available and right_rect and right_rect.collidepoint(event.pos):
                    # From a value not in the list (Wild Heart's "None"), > lands on the first.
                    idx = available.index(cur) if cur in available else -1
                    setattr(self, attr, available[(idx + 1) % len(available)])
                    return True

            # Species cycle buttons (PCs only)
            if self._species_rects:
                available = self._species_rects["available"]
                step = (-1 if self._species_rects["left"].collidepoint(event.pos) else
                        1 if self._species_rects["right"].collidepoint(event.pos) else 0)
                if step:
                    idx = available.index(self._species) if self._species in available else 0
                    self._species = available[(idx + step) % len(available)]
                    self._species_option = ""        # a new species starts on its defaults
                    self._normalize_species_choices()
                    return True
            # Species sub-choice cycle buttons (option / size / spell ability)
            for attr, rr in self._species_sub_rects.items():
                step = (-1 if rr["left"].collidepoint(event.pos) else
                        1 if rr["right"].collidepoint(event.pos) else 0)
                if step:
                    available = rr["available"]
                    cur = getattr(self, attr)
                    idx = available.index(cur) if cur in available else 0
                    setattr(self, attr, available[(idx + step) % len(available)])
                    return True

            # Origin feat cycle buttons (PCs only)
            if self._origin_feat_rects:
                available = self._origin_feat_rects.get("available", [])
                left_rect = self._origin_feat_rects.get("left")
                right_rect = self._origin_feat_rects.get("right")
                if available and left_rect and left_rect.collidepoint(event.pos):
                    idx = available.index(self._origin_feat) if self._origin_feat in available else 0
                    self._origin_feat = available[(idx - 1) % len(available)]
                    return True
                if available and right_rect and right_rect.collidepoint(event.pos):
                    idx = available.index(self._origin_feat) if self._origin_feat in available else 0
                    self._origin_feat = available[(idx + 1) % len(available)]
                    return True

            # Proficiency checkboxes
            for flag_key, rect in self._prof_rects.items():
                if rect.collidepoint(event.pos):
                    self.prof_flags[flag_key] = not self.prof_flags[flag_key]

            # Sleight of Hand skill checkbox
            if getattr(self, "_sleight_rect", None) and self._sleight_rect.collidepoint(event.pos):
                self.prof_flags["sleight_of_hand_prof"] = not self.prof_flags.get("sleight_of_hand_prof", False)

            # Athletics skill checkbox
            if getattr(self, "_athletics_rect", None) and self._athletics_rect.collidepoint(event.pos):
                self.prof_flags["athletics_prof"] = not self.prof_flags.get("athletics_prof", False)

            # Invocation checkboxes (Warlock only)
            for invocation_code, rect in self._invocation_rects.items():
                if rect.collidepoint(event.pos):
                    if invocation_code in self._eldritch_invocations:
                        self._eldritch_invocations.remove(invocation_code)
                    else:
                        self._eldritch_invocations.append(invocation_code)
                    return True

            if self._ok_rect(dlg).collidepoint(event.pos):
                # Update character level from stepper before confirming
                if self._char_level_stepper:
                    self._char_level = self._char_level_stepper.value
                self._confirm()
            elif self._cancel_rect(dlg).collidepoint(event.pos):
                self.active = False
            return True

        return event.type in (pygame.MOUSEMOTION, pygame.MOUSEWHEEL)

    def _on_invocations_chosen(self, codes):
        """Callback from InvocationDialog: store the chosen invocation codes."""
        self._eldritch_invocations = list(codes)

    def _on_metamagic_chosen(self, values):
        """Callback from MetamagicDialog: store the chosen MetamagicOption int values."""
        self._metamagic_options = list(values)

    def _on_arcane_shots_chosen(self, values):
        """Callback from ArcaneShotDialog: store the chosen ArcaneShotOption int values."""
        self._arcane_shot_options = list(values)

    def _on_feats_chosen(self, names):
        """Callback from FeatDialog: store the chosen general-feat names.

        If Elemental Adept is among them, immediately pop the reusable element picker so the player
        chooses which element(s) it applies to. Deselecting the feat clears the stored elements."""
        self._general_feats = set(names)
        if "Elemental Adept" in self._general_feats:
            if self._element_dialog:
                self._element_dialog.show(self._on_elements_chosen, ELEMENTAL_ADEPT_OPTIONS,
                                          current_values=self._elemental_adept_types, multi=True,
                                          title="Elemental Adept — element(s)")
        else:
            self._elemental_adept_types = []
        # Boon of Irresistible Offense: pick which score Overwhelming Strike reads (STR or DEX).
        # (Shares the single element picker; if both this boon and Elemental Adept are selected, the
        # Elemental Adept picker above takes precedence for this open — a rare level-19+ combination.)
        if "Boon of Irresistible Offense" in self._general_feats:
            if self._element_dialog and "Elemental Adept" not in self._general_feats:
                self._element_dialog.show(self._on_boon_ability_chosen,
                                          IRRESISTIBLE_OFFENSE_ABILITY_OPTIONS,
                                          current_values=[self._irresistible_offense_ability], multi=False,
                                          title="Irresistible Offense — ability score")

    def _touched_pick(self, feat):
        """The feat's (spell, ability): the stored pick, else the first spell on offer."""
        if feat in self._touched_picks:
            return self._touched_picks[feat]
        opts = touched_spell_options(feat, self.spells)
        return (opts[0] if opts else None, self._touched_default_ability)

    def _touched_label(self, feat):
        """The Feat dialog's note for a ticked Touched feat: 'Misty Step + Bless · CHA'."""
        spell, ability = self._touched_pick(feat)
        abbr = {3: "INT", 4: "WIS", 5: "CHA"}.get(ability, "?")
        return f"{TOUCHED_FEATS[feat][0]} + {spell or '?'} · {abbr}"

    def _open_touched_picker(self, feat):
        """Fey / Shadow Touched (D2): pick the level-1 spell, then the ability, in the element
        picker over the Feat dialog. Each pick is stored as it is made; a dismiss keeps the
        current one."""
        opts = touched_spell_options(feat, self.spells)
        if not self._element_dialog or not opts:
            return
        self._touched_picks[feat] = self._touched_pick(feat)

        def spell_chosen(values):
            if values:
                self._touched_picks[feat] = (values[0], self._touched_picks[feat][1])

        def ability_chosen(values):
            if values:
                self._touched_picks[feat] = (self._touched_picks[feat][0], int(values[0]))

        def show_ability():
            self._element_dialog.show(ability_chosen, TOUCHED_ABILITY_OPTIONS,
                                      current_values=[self._touched_picks[feat][1]], multi=False,
                                      title=f"{feat} — ability")

        self._picker_queue = [show_ability]
        self._element_dialog.show(spell_chosen, [(n, n) for n in opts],
                                  current_values=[self._touched_picks[feat][0]], multi=False,
                                  title=f"{feat} — level-1 spell")

    def _on_elements_chosen(self, values):
        """Callback from the element picker: store the chosen MagicDamage_t indices."""
        self._elemental_adept_types = list(values)

    def _on_boon_ability_chosen(self, values):
        """Callback from the ability picker: store which score Overwhelming Strike uses (0=STR, 1=DEX)."""
        self._irresistible_offense_ability = values[0] if values else 0

    def _on_draconic_elem_chosen(self, values):
        """Callback from the Dragon Ancestry element picker (single-select)."""
        self._draconic_affinity_type = values[0] if values else -1

    def _add_npc_spell(self, group_n, spell):
        """Add a spell to an NPC spell group."""
        spell_name = spell.get("name", "Unknown")
        if str(group_n) not in self._npc_spell_groups:
            self._npc_spell_groups[str(group_n)] = []
        if spell_name not in self._npc_spell_groups[str(group_n)]:
            self._npc_spell_groups[str(group_n)].append(spell_name)

    def _commit_focused(self):
        """Flush the focused class's stepper level + subclass into the multiclass maps.
        A level of 0 drops the class from the build."""
        if self._class_name in (None, "None"):
            return
        lvl = self._char_level_stepper.value if self._char_level_stepper else self._char_level
        if lvl > 0:
            self._class_levels[self._class_name] = lvl
        else:
            self._class_levels.pop(self._class_name, None)
        self._subclasses[self._class_name] = self._subclass_name

    def _load_focused(self):
        """Load the newly-focused class's stored level + subclass into the pickers."""
        lvl = self._class_levels.get(self._class_name, 0)
        self._char_level = lvl
        if self._char_level_stepper:
            self._char_level_stepper.value = lvl
        self._subclass_name = self._subclasses.get(self._class_name, "NONE")

    def _confirm(self):
        if self._cb and self._agent_idx >= 0:
            self._commit_focused()
            # Assemble the final build: drop level-0 classes. If nothing real remains,
            # keep the focused class name (which may be the "None" sentinel for a
            # classless monster — _on_stats_ok preserves it rather than inventing a class).
            class_levels = {c: l for c, l in self._class_levels.items()
                            if l > 0 and c not in (None, "None")}
            if not class_levels:
                class_levels = {self._class_name: max(0, self._char_level)}
            order = self._class_order()
            primary = min(class_levels, key=lambda c: order.index(c) if c in order else 99)
            total_level = sum(class_levels.values())
            npc_data = {"is_npc": self._is_npc, "npc_spell_groups": self._npc_spell_groups} if self._is_npc else None
            self._cb(self._agent_idx, self.steppers, self.prof_flags, primary, total_level, npc_data, self._subclasses.get(primary, "NONE"), self._eldritch_invocations, self._blessed_strike_name, self._origin_feat, sorted(self._general_feats), sorted(self._elemental_adept_types), self._hunter_prey_name, self._defensive_tactics_name, self._draconic_affinity_type, list(self._metamagic_options), self._irresistible_offense_ability, dict(class_levels), dict(self._subclasses), species=self._species,
                     arcane_shot_options=list(self._arcane_shot_options),
                     species_option=self._species_option, species_size=self._species_size,
                     species_spell_ability=self._species_ability,
                     species_skill=self._species_skill or "",
                     versatile_feat=self._versatile_feat,
                     wild_heart_rage_name=self._wild_heart_rage_name,
                     wild_heart_aspect_name=self._wild_heart_aspect_name,
                     wild_heart_power_name=self._wild_heart_power_name,
                     touched_picks=dict(self._touched_picks))
        self.active = False

    def _normalize_species_choices(self):
        """Keep the option / size / spell ability valid for self._species (mirrors
        Stats.normalize_species_choices): an invalid pick takes the species' default."""
        name = "" if self._species == "NONE" else self._species
        options = list(rpg.species_options(name))
        if not options:
            self._species_option = ""
        elif self._species_option not in options:
            self._species_option = options[0]
        sizes = list(rpg.species_sizes(name))
        if not sizes:
            self._species_size = ""
        elif self._species_size not in sizes:
            self._species_size = "Medium" if "Medium" in sizes else sizes[0]
        if self._species_ability not in (3, 4, 5):
            self._species_ability = 3
        if not (name and rpg.species_has_skillful(name)):
            self._species_skill = ""
        elif self._species_skill not in rpg.species_skill_options(name):
            self._species_skill = rpg.species_skill_options(name)[0]
        if not (name and rpg.species_has_versatile(name)):
            self._versatile_feat = "NONE"

    def _draw_species_sub_choices(self, screen, dlg, y):
        """The species' option row (Lineage / Ancestry / Legacy) and a Size + Spell Ability row,
        each only when the species has the choice. Returns the next free y."""
        self._species_sub_rects = {}
        name = "" if self._species == "NONE" else self._species
        if not name:
            return y

        def picker(attr, x0, x1, row_y, text, available):
            left_r  = pygame.Rect(x0, row_y, 20, 16)
            right_r = pygame.Rect(x1 - 20, row_y, 20, 16)
            txt_r   = pygame.Rect(left_r.right + 4, row_y, right_r.left - left_r.right - 8, 16)
            for _r in (left_r, txt_r, right_r):
                pygame.draw.rect(screen, (60, 55, 80), _r, border_radius=2)
                pygame.draw.rect(screen, (120, 100, 150), _r, 1, border_radius=2)
            for _r, _s in ((left_r, "<"), (txt_r, text), (right_r, ">")):
                _t = self.font_sm.render(_s, True, (220, 210, 240)); screen.blit(_t, _t.get_rect(center=_r.center))
            self._species_sub_rects[attr] = {"left": left_r, "right": right_r, "available": available}

        x_pick = dlg.x + self.PAD + 95
        x_lbl = dlg.x + self.PAD + 12
        options = list(rpg.species_options(name))
        if options:
            label = rpg.species_option_label(name) or "Option"
            screen.blit(self.font_sm.render(f"{label}:", True, self.C_LABEL), (x_lbl, y))
            picker("_species_option", x_pick, dlg.right - self.PAD, y, self._species_option, options)
            y += 24
        sizes = list(rpg.species_sizes(name))
        has_ability = rpg.species_has_spell_ability(name)
        # Skillful (D12) shares the Size row's right half; a species never has both it and
        # a spell ability.
        has_skill = rpg.species_has_skillful(name) and not has_ability
        if has_skill:
            mid = x_pick + (dlg.right - self.PAD - x_pick) // 2
            if len(sizes) > 1:
                screen.blit(self.font_sm.render("Size:", True, self.C_LABEL), (x_lbl, y))
                picker("_species_size", x_pick, mid - 6, y, self._species_size, sizes)
            lbl = self.font_sm.render("Skill:", True, self.C_LABEL)
            x0 = mid + 6 if len(sizes) > 1 else x_lbl
            screen.blit(lbl, (x0, y))
            x_sk = x0 + lbl.get_width() + 8 if len(sizes) > 1 else x_pick
            picker("_species_skill", x_sk, dlg.right - self.PAD, y, self._species_skill,
                   list(rpg.species_skill_options(name)))
            y += 24
        elif len(sizes) > 1 or has_ability:
            mid = x_pick + (dlg.right - self.PAD - x_pick) // 2
            if len(sizes) > 1:
                screen.blit(self.font_sm.render("Size:", True, self.C_LABEL), (x_lbl, y))
                picker("_species_size", x_pick, mid - 6, y, self._species_size, sizes)
            if has_ability:
                lbl = self.font_sm.render("Spell Ability:", True, self.C_LABEL)
                x0 = mid + 6 if len(sizes) > 1 else x_lbl
                screen.blit(lbl, (x0, y))
                names = dict((v, k) for k, v in self.SPECIES_ABILITIES)
                x_ab = x0 + lbl.get_width() + 8 if len(sizes) > 1 else x_pick
                # the picker cycles ordinals; its text shows the name
                picker("_species_ability", x_ab, dlg.right - self.PAD, y,
                       names.get(self._species_ability, "INT"), [v for _k, v in self.SPECIES_ABILITIES])
            y += 24
        # Versatile (D13): a second origin feat, never the one in the first slot.
        if rpg.species_has_versatile(name):
            screen.blit(self.font_sm.render("Versatile:", True, self.C_LABEL), (x_lbl, y))
            feats = [f for f in self.ORIGIN_FEATS if f == "NONE" or f != self._origin_feat]
            if self._versatile_feat not in feats:
                self._versatile_feat = "NONE"
            picker("_versatile_feat", x_pick, dlg.right - self.PAD, y,
                   "None" if self._versatile_feat == "NONE" else self._versatile_feat, feats)
            y += 24
        return y

    # ── drawing ──────────────────────────────────────────────────────────────
    def draw(self, screen):
        if not self.active:
            return
        # Veil
        veil = pygame.Surface(screen.get_size(), pygame.SRCALPHA)
        veil.fill((0, 0, 0, 160))
        screen.blit(veil, (0, 0))

        # The dialog, drawn in its own coordinates and shrunk to fit the window.
        s, dest = self._placement(screen)
        surf = pygame.Surface((self.DLG_W, self.DLG_H), pygame.SRCALPHA)
        real_get_pos = pygame.mouse.get_pos
        # Hover tests inside the body (and its IntSteppers) read the mouse directly.
        pygame.mouse.get_pos = lambda: self._to_local(real_get_pos(), screen)
        try:
            self._draw_body(surf)
        finally:
            pygame.mouse.get_pos = real_get_pos
        if s < 1.0:
            surf = pygame.transform.smoothscale(surf, dest.size)
        screen.blit(surf, dest.topleft)

        # The pickers draw last, on the real screen, over the whole dialog.
        for d in self._overlays():
            d.draw(screen)

    def _draw_body(self, screen):
        """Draw the dialog onto ``screen``, a DLG_W x DLG_H surface of its own."""
        dlg = self._dlg(screen)

        # Box
        pygame.draw.rect(screen, self.C_BG,     dlg, border_radius=8)
        pygame.draw.rect(screen, self.C_BORDER,  dlg, 2, border_radius=8)

        # Header
        hdr = pygame.Rect(dlg.x, dlg.y, dlg.w, self.HDR_H)
        pygame.draw.rect(screen, self.C_HDR, hdr,
                         border_top_left_radius=8, border_top_right_radius=8)
        title = self.font_lg.render(
            f"{self._agent_name}  —  Character Stats", True, (220, 220, 235))
        screen.blit(title, title.get_rect(centery=hdr.centery, x=hdr.x + self.PAD))

        PAD = self.PAD
        col_w = (self.DLG_W - PAD * 2) // 6
        step_h = 28

        # ── Ability Scores section ────────────────────────────────────────
        sect_y = dlg.y + self.HDR_H + PAD
        t = self.font_sm.render("ABILITY SCORES", True, self.C_SECT)
        screen.blit(t, (dlg.x + PAD, sect_y))

        lbl_y = sect_y + 18
        for i, (lbl, key) in enumerate(self.ABILITIES):
            cx = dlg.x + PAD + i * col_w + col_w // 2
            # Column header
            lt = self.font_sm.render(lbl, True, self.C_LABEL)
            screen.blit(lt, lt.get_rect(centerx=cx, y=lbl_y))
            # Stepper
            st = self.steppers.get(key)
            if st:
                st.draw(screen)
                # Modifier below stepper
                m   = _dnd_mod(st.value)
                col = (self.C_MOD_POS if m > 0
                       else self.C_MOD_NEG if m < 0
                       else self.C_MOD_ZRO)
                mt  = self.font_sm.render(_mod_str(st.value), True, col)
                screen.blit(mt, mt.get_rect(centerx=cx, y=st.rect.bottom + 2))

        # ── Saving throw proficiency checkboxes ──────────────────────────
        if self._prof_rects:
            first_r = next(iter(self._prof_rects.values()))
            t = self.font_sm.render("SAVE PROF.", True, self.C_SECT)
            screen.blit(t, (dlg.x + PAD, first_r.y - 16))
        for flag_key, rect in self._prof_rects.items():
            checked  = self.prof_flags.get(flag_key, False)
            box_col  = (45, 110, 55) if checked else self.C_HDR
            bdr_col  = (80, 200, 90) if checked else self.C_BORDER
            pygame.draw.rect(screen, box_col, rect, border_radius=3)
            pygame.draw.rect(screen, bdr_col,  rect, 1, border_radius=3)
            if checked:
                pts = [
                    (rect.x + 3,              rect.centery),
                    (rect.centerx - 1,         rect.bottom - 3),
                    (rect.right - 3,           rect.y + 3),
                ]
                pygame.draw.lines(screen, (110, 240, 110), False, pts, 2)

        # ── Skill proficiency row ────────────────────────────────────────
        if getattr(self, "_athletics_rect", None):
            t = self.font_sm.render("SKILL PROF.", True, self.C_SECT)
            screen.blit(t, (dlg.x + PAD, self._athletics_rect.centery - t.get_height() // 2))

        # ── Sleight of Hand skill checkbox ───────────────────────────────
        if getattr(self, "_sleight_rect", None):
            rect = self._sleight_rect
            checked = self.prof_flags.get("sleight_of_hand_prof", False)
            lbl = self.font_sm.render("Sleight of Hand", True, self.C_SECT)
            screen.blit(lbl, (rect.x - lbl.get_width() - 6, rect.centery - lbl.get_height() // 2))
            box_col = (45, 110, 55) if checked else self.C_HDR
            bdr_col = (80, 200, 90) if checked else self.C_BORDER
            pygame.draw.rect(screen, box_col, rect, border_radius=3)
            pygame.draw.rect(screen, bdr_col,  rect, 1, border_radius=3)
            if checked:
                pts = [
                    (rect.x + 3,       rect.centery),
                    (rect.centerx - 1, rect.bottom - 3),
                    (rect.right - 3,   rect.y + 3),
                ]
                pygame.draw.lines(screen, (110, 240, 110), False, pts, 2)

        # ── Athletics skill checkbox ─────────────────────────────────────
        if getattr(self, "_athletics_rect", None):
            rect = self._athletics_rect
            checked = self.prof_flags.get("athletics_prof", False)
            lbl = self.font_sm.render("Athletics", True, self.C_SECT)
            screen.blit(lbl, (rect.x - lbl.get_width() - 6, rect.centery - lbl.get_height() // 2))
            box_col = (45, 110, 55) if checked else self.C_HDR
            bdr_col = (80, 200, 90) if checked else self.C_BORDER
            pygame.draw.rect(screen, box_col, rect, border_radius=3)
            pygame.draw.rect(screen, bdr_col,  rect, 1, border_radius=3)
            if checked:
                pts = [
                    (rect.x + 3,       rect.centery),
                    (rect.centerx - 1, rect.bottom - 3),
                    (rect.right - 3,   rect.y + 3),
                ]
                pygame.draw.lines(screen, (110, 240, 110), False, pts, 2)

        # ── Combat Stats section ──────────────────────────────────────────
        half = (self.DLG_W - PAD * 3) // 2
        if "hp_cur" in self.steppers:
            cs_y = self.steppers["hp_cur"].rect.y - 18 - 16
            t = self.font_sm.render("COMBAT STATS", True, self.C_SECT)
            screen.blit(t, (dlg.x + PAD, cs_y))

        totals = self._bonus_totals()
        for lbl, key, _, _ in self.COMBAT:
            st = self.steppers.get(key)
            if st:
                # For AC, show total calculated AC including armor bonuses
                if key == "base_ac" and hasattr(self, '_armor_list'):
                    dex = self.steppers.get("dex", None)
                    dex_val = dex.value if dex else 10
                    total_ac = _calculate_total_ac(st.value, dex_val, self._armor_list)
                    display_lbl = f"{lbl} ({total_ac})"  # Show total AC in label
                    lt = self.font_sm.render(display_lbl, True, (100, 200, 100))
                elif key in totals:
                    display_lbl = _fit_text(self.font_sm, f"{lbl} ({totals[key]})", st.rect.w)
                    lt = self.font_sm.render(display_lbl, True, (100, 200, 100))
                else:
                    lt = self.font_sm.render(lbl, True, self.C_LABEL)
                screen.blit(lt, (st.rect.x, st.rect.y - 14))
                st.draw(screen)

        # ── HP bar ────────────────────────────────────────────────────────
        st_cur = self.steppers.get("hp_cur")
        st_max = self.steppers.get("hp_max")
        if st_cur and st_max:
            cur   = st_cur.value
            mx    = max(1, st_max.value)
            ratio = max(0.0, min(1.0, cur / mx))
            last_bottom = max(
                (self.steppers[key].rect.bottom for _, key, _, _ in self.COMBAT
                 if key in self.steppers),
                default=st_cur.rect.bottom)
            bar_y = last_bottom + 10
            bar_w = self.DLG_W - PAD * 2
            bar_r = pygame.Rect(dlg.x + PAD, bar_y, bar_w, 18)
            pygame.draw.rect(screen, self.C_HP_BG, bar_r, border_radius=4)
            if ratio > 0:
                hp_col = (self.C_HP_GOOD if ratio > 0.5
                          else self.C_HP_WARN if ratio > 0.25
                          else self.C_HP_CRIT)
                fill = pygame.Rect(bar_r.x, bar_r.y,
                                   max(4, int(bar_w * ratio)), 18)
                pygame.draw.rect(screen, hp_col, fill, border_radius=4)
            pygame.draw.rect(screen, self.C_BORDER, bar_r, 1, border_radius=4)
            st_tmp = self.steppers.get("temp_hp")
            tmp_sfx = f"  (+{st_tmp.value} temp)" if st_tmp and st_tmp.value > 0 else ""
            hp_txt = self.font_sm.render(f"HP  {cur} / {mx}{tmp_sfx}", True, (210, 210, 210))
            screen.blit(hp_txt, hp_txt.get_rect(center=bar_r.center))

        # ── Class Level and Class ─────────────────────────────────────────
        if self._char_level_stepper:
            cs_y_label = self._char_level_stepper.rect.y - 14
            t = self.font_sm.render("Class Level", True, self.C_LABEL)
            screen.blit(t, (self._char_level_stepper.rect.x, cs_y_label))
            self._char_level_stepper.draw(screen)

            # Multiclass build readout (right column of the stepper row): the whole
            # build with the live focused-class level folded in, plus total level.
            live = {c: l for c, l in self._class_levels.items() if l > 0}
            if self._class_name not in (None, "None"):
                fl = self._char_level_stepper.value
                if fl > 0:
                    live[self._class_name] = fl
                else:
                    live.pop(self._class_name, None)
            order = self._class_order()
            parts = [f"{c} {live[c]}" for c in sorted(live, key=lambda c: order.index(c) if c in order else 99)]
            build_txt = " / ".join(parts) if parts else "(none)"
            total = sum(live.values())
            rx = self._char_level_stepper.rect.right + PAD
            bt = self.font_sm.render(f"Build: {build_txt}", True, (200, 220, 200))
            screen.blit(bt, (rx, cs_y_label))
            tt = self.font_sm.render(f"Total level: {total}", True, self.C_LABEL)
            screen.blit(tt, (rx, cs_y_label + 16))

            # Class cycle buttons (compact, on same row)
            class_y = self._char_level_stepper.rect.bottom + 8
            available_classes = ["None", "Barbarian", "Bard", "Cleric", "Druid", "Fighter", "Monk", "Paladin", "Ranger", "Rogue", "Sorcerer", "Warlock", "Wizard"]
            class_lbl = self.font_sm.render("Class:", True, self.C_LABEL)
            screen.blit(class_lbl, (dlg.x + PAD, class_y))

            left_btn_r = pygame.Rect(dlg.x + PAD + 50, class_y, 20, 16)
            right_btn_r = pygame.Rect(dlg.right - PAD - 20, class_y, 20, 16)
            class_txt_r = pygame.Rect(left_btn_r.right + 4, class_y, right_btn_r.left - left_btn_r.right - 8, 16)

            pygame.draw.rect(screen, (60, 55, 80), left_btn_r, border_radius=2)
            pygame.draw.rect(screen, (120, 100, 150), left_btn_r, 1, border_radius=2)
            left_txt = self.font_sm.render("<", True, (220, 210, 240))
            screen.blit(left_txt, left_txt.get_rect(center=left_btn_r.center))

            pygame.draw.rect(screen, (60, 55, 80), class_txt_r, border_radius=2)
            pygame.draw.rect(screen, (120, 100, 150), class_txt_r, 1, border_radius=2)
            class_txt = self.font_sm.render(self._class_name, True, (220, 210, 240))
            screen.blit(class_txt, class_txt.get_rect(center=class_txt_r.center))

            pygame.draw.rect(screen, (60, 55, 80), right_btn_r, border_radius=2)
            pygame.draw.rect(screen, (120, 100, 150), right_btn_r, 1, border_radius=2)
            right_txt = self.font_sm.render(">", True, (220, 210, 240))
            screen.blit(right_txt, right_txt.get_rect(center=right_btn_r.center))

            self._class_rects = {"left": left_btn_r, "right": right_btn_r, "available": available_classes}

            # Subclass cycle buttons (below class, if class has subclasses)
            available_subclasses = self._get_available_subclasses(self._class_name)
            if len(available_subclasses) > 1:  # Only show if there are subclass options
                subclass_y = class_y + 24
                subclass_lbl = self.font_sm.render("Subclass:", True, self.C_LABEL)
                screen.blit(subclass_lbl, (dlg.x + PAD, subclass_y))

                left_sub_r = pygame.Rect(dlg.x + PAD + 95, subclass_y, 20, 16)
                right_sub_r = pygame.Rect(dlg.right - PAD - 20, subclass_y, 20, 16)
                subclass_txt_r = pygame.Rect(left_sub_r.right + 4, subclass_y, right_sub_r.left - left_sub_r.right - 8, 16)

                pygame.draw.rect(screen, (60, 55, 80), left_sub_r, border_radius=2)
                pygame.draw.rect(screen, (120, 100, 150), left_sub_r, 1, border_radius=2)
                left_sub_txt = self.font_sm.render("<", True, (220, 210, 240))
                screen.blit(left_sub_txt, left_sub_txt.get_rect(center=left_sub_r.center))

                pygame.draw.rect(screen, (60, 55, 80), subclass_txt_r, border_radius=2)
                pygame.draw.rect(screen, (120, 100, 150), subclass_txt_r, 1, border_radius=2)
                subclass_txt = self.font_sm.render(self._display_subclass_name(self._subclass_name), True, (220, 210, 240))
                screen.blit(subclass_txt, subclass_txt.get_rect(center=subclass_txt_r.center))

                pygame.draw.rect(screen, (60, 55, 80), right_sub_r, border_radius=2)
                pygame.draw.rect(screen, (120, 100, 150), right_sub_r, 1, border_radius=2)
                right_sub_txt = self.font_sm.render(">", True, (220, 210, 240))
                screen.blit(right_sub_txt, right_sub_txt.get_rect(center=right_sub_r.center))

                self._subclass_rects = {"left": left_sub_r, "right": right_sub_r, "available": available_subclasses}

                # Blessed Strikes picker (Cleric L7+): Divine Strike vs Potent Spellcasting
                lvl = self._char_level_stepper.value if self._char_level_stepper else self._char_level
                if self._class_name == "Cleric" and lvl >= 7:
                    bs_y = subclass_y + 24
                    screen.blit(self.font_sm.render("Blessed:", True, self.C_LABEL), (dlg.x + PAD, bs_y))
                    left_bs_r = pygame.Rect(dlg.x + PAD + 95, bs_y, 20, 16)
                    right_bs_r = pygame.Rect(dlg.right - PAD - 20, bs_y, 20, 16)
                    bs_txt_r = pygame.Rect(left_bs_r.right + 4, bs_y, right_bs_r.left - left_bs_r.right - 8, 16)
                    pygame.draw.rect(screen, (60, 55, 80), left_bs_r, border_radius=2)
                    pygame.draw.rect(screen, (120, 100, 150), left_bs_r, 1, border_radius=2)
                    _lt = self.font_sm.render("<", True, (220, 210, 240)); screen.blit(_lt, _lt.get_rect(center=left_bs_r.center))
                    pygame.draw.rect(screen, (60, 55, 80), bs_txt_r, border_radius=2)
                    pygame.draw.rect(screen, (120, 100, 150), bs_txt_r, 1, border_radius=2)
                    _bs_disp = "None" if self._blessed_strike_name == "NONE" else self._blessed_strike_name
                    _bt = self.font_sm.render(_bs_disp, True, (220, 210, 240)); screen.blit(_bt, _bt.get_rect(center=bs_txt_r.center))
                    pygame.draw.rect(screen, (60, 55, 80), right_bs_r, border_radius=2)
                    pygame.draw.rect(screen, (120, 100, 150), right_bs_r, 1, border_radius=2)
                    _rt = self.font_sm.render(">", True, (220, 210, 240)); screen.blit(_rt, _rt.get_rect(center=right_bs_r.center))
                    self._blessed_strike_rects = {"left": left_bs_r, "right": right_bs_r,
                                                  "available": ["NONE", "DivineStrike", "PotentSpellcasting"]}
                    self._wild_heart_rage_rects = {}; self._wild_heart_aspect_rects = {}; self._wild_heart_power_rects = {}
                    npc_checkbox_y = bs_y + 24
                # Hunter's Prey (L3) + Defensive Tactics (L7) pickers (Hunter Ranger only). Each is a
                # left/right cycle picker like Blessed Strikes; the chosen enum names round-trip to the
                # engine (which already honors hunter_prey / defensive_tactics).
                elif self._class_name == "Ranger" and self._subclass_name == "Hunter" and lvl >= 3:
                    def _picker(name, label, available, y):
                        screen.blit(self.font_sm.render(label, True, self.C_LABEL), (dlg.x + PAD, y))
                        l_r = pygame.Rect(dlg.x + PAD + 95, y, 20, 16)
                        r_r = pygame.Rect(dlg.right - PAD - 20, y, 20, 16)
                        t_r = pygame.Rect(l_r.right + 4, y, r_r.left - l_r.right - 8, 16)
                        for rr, txt in ((l_r, "<"), (t_r, "None" if name == "NONE" else name), (r_r, ">")):
                            pygame.draw.rect(screen, (60, 55, 80), rr, border_radius=2)
                            pygame.draw.rect(screen, (120, 100, 150), rr, 1, border_radius=2)
                            _s = self.font_sm.render(txt, True, (220, 210, 240))
                            screen.blit(_s, _s.get_rect(center=rr.center))
                        return {"left": l_r, "right": r_r, "available": available}
                    hp_y = subclass_y + 24
                    self._hunter_prey_rects = _picker(
                        self._hunter_prey_name, "Prey:",
                        ["NONE", "ColossusSlayer", "HordeBreaker"], hp_y)
                    if lvl >= 7:
                        dt_y = hp_y + 24
                        self._defensive_tactics_rects = _picker(
                            self._defensive_tactics_name, "Defense:",
                            ["NONE", "EscapeTheHorde", "MultiattackDefense"], dt_y)
                        npc_checkbox_y = dt_y + 24
                    else:
                        self._defensive_tactics_rects = {}
                        npc_checkbox_y = hp_y + 24
                    self._blessed_strike_rects = {}
                    self._wild_heart_rage_rects = {}; self._wild_heart_aspect_rects = {}; self._wild_heart_power_rects = {}
                # Wild Heart Barbarian: Rage of the Wilds (L3), Aspect of the Wilds (L6), Power of
                # the Wilds (L14). `lvl` is the focused class's own level, i.e. the Barbarian level.
                # Locked rows draw without arrows and keep no rects, so clicks don't reach them.
                elif self._class_name == "Barbarian" and self._subclass_name == "WildHeart" and lvl >= 3:
                    locked = self._wild_heart_locked
                    def _wh_row(name, label, available, y):
                        screen.blit(self.font_sm.render(label, True, self.C_LABEL), (dlg.x + PAD, y))
                        l_r = pygame.Rect(dlg.x + PAD + 95, y, 20, 16)
                        r_r = pygame.Rect(dlg.right - PAD - 20, y, 20, 16)
                        t_r = pygame.Rect(l_r.right + 4, y, r_r.left - l_r.right - 8, 16)
                        shown = "None" if name == "NONE" else name
                        if locked:
                            t_r = pygame.Rect(l_r.left, y, r_r.right - l_r.left, 16)
                            shown += " (locked while raging)"
                        cells = [(t_r, shown)] if locked else [(l_r, "<"), (t_r, shown), (r_r, ">")]
                        for rr, txt in cells:
                            pygame.draw.rect(screen, (60, 55, 80), rr, border_radius=2)
                            pygame.draw.rect(screen, (120, 100, 150), rr, 1, border_radius=2)
                            _s = self.font_sm.render(txt, True, (150, 145, 165) if locked else (220, 210, 240))
                            screen.blit(_s, _s.get_rect(center=rr.center))
                        return {} if locked else {"left": l_r, "right": r_r, "available": available}
                    row_y = subclass_y + 24
                    self._wild_heart_rage_rects = _wh_row(
                        self._wild_heart_rage_name, "Rage form:", ["Bear", "Eagle", "Wolf"], row_y)
                    self._wild_heart_aspect_rects = {}
                    self._wild_heart_power_rects = {}
                    if lvl >= 6:
                        row_y += 24
                        self._wild_heart_aspect_rects = _wh_row(
                            self._wild_heart_aspect_name, "Aspect:", ["Owl", "Panther", "Salmon"], row_y)
                    if lvl >= 14:
                        row_y += 24
                        self._wild_heart_power_rects = _wh_row(
                            self._wild_heart_power_name, "Power:", ["Falcon", "Lion", "Ram"], row_y)
                    npc_checkbox_y = row_y + 24
                    self._blessed_strike_rects = {}
                    self._hunter_prey_rects = {}
                    self._defensive_tactics_rects = {}
                elif self._class_name == "Sorcerer" and self._subclass_name == "Draconic" and lvl >= 6:
                    # Dragon Ancestry picker: single-select button showing current choice (or "None").
                    btn_y = subclass_y + 24
                    elem_name = _DRACONIC_AFFINITY_NAMES.get(self._draconic_affinity_type, "None")
                    btn_label = f"Dragon Ancestry: {elem_name}"
                    btn_r = pygame.Rect(dlg.x + PAD, btn_y, dlg.w - 2 * PAD, 22)
                    pygame.draw.rect(screen, (60, 40, 80), btn_r, border_radius=4)
                    pygame.draw.rect(screen, (140, 100, 180), btn_r, 1, border_radius=4)
                    _bt = self.font_sm.render(btn_label, True, (220, 210, 240))
                    screen.blit(_bt, _bt.get_rect(center=btn_r.center))
                    self._draconic_affinity_btn_rect = btn_r
                    self._blessed_strike_rects = {}
                    self._hunter_prey_rects = {}
                    self._defensive_tactics_rects = {}
                    self._wild_heart_rage_rects = {}
                    self._wild_heart_aspect_rects = {}
                    self._wild_heart_power_rects = {}
                    npc_checkbox_y = btn_y + 28
                else:
                    self._blessed_strike_rects = {}
                    self._hunter_prey_rects = {}
                    self._defensive_tactics_rects = {}
                    self._wild_heart_rage_rects = {}
                    self._wild_heart_aspect_rects = {}
                    self._wild_heart_power_rects = {}
                    self._draconic_affinity_btn_rect = None
                    npc_checkbox_y = subclass_y + 24
            else:
                self._subclass_rects = {}
                self._blessed_strike_rects = {}
                self._hunter_prey_rects = {}
                self._defensive_tactics_rects = {}
                self._wild_heart_rage_rects = {}
                self._wild_heart_aspect_rects = {}
                self._wild_heart_power_rects = {}
                npc_checkbox_y = class_y + 24
        else:
            self._class_rects = {}
            self._subclass_rects = {}
            self._blessed_strike_rects = {}
            self._hunter_prey_rects = {}
            self._defensive_tactics_rects = {}
            self._wild_heart_rage_rects = {}
            self._wild_heart_aspect_rects = {}
            self._wild_heart_power_rects = {}
            npc_checkbox_y = dlg.y + self.HDR_H + self.PAD + 300

        # ── Warlock Eldritch Invocations ──────────────────────────────────
        # The full list is large, so it lives in a scrollable popup (InvocationDialog)
        # launched by this button; selected codes round-trip through _eldritch_invocations.
        self._invocation_rects = {}
        self._invocation_btn_rect = None
        if self._class_name == "Warlock":
            inv_y = (subclass_y + 24 if 'subclass_y' in locals() else class_y + 24) if self._char_level_stepper else dlg.y + self.HDR_H + self.PAD + 300
            inv_lbl = self.font_sm.render("Invocations:", True, self.C_LABEL)
            screen.blit(inv_lbl, (dlg.x + self.PAD, inv_y))
            n_sel = len(self._eldritch_invocations)
            self._invocation_btn_rect = pygame.Rect(dlg.x + self.PAD + 95, inv_y - 2, 150, 18)
            hov = self._invocation_btn_rect.collidepoint(pygame.mouse.get_pos())
            pygame.draw.rect(screen, (70, 90, 130) if hov else (55, 60, 95), self._invocation_btn_rect, border_radius=3)
            pygame.draw.rect(screen, (120, 150, 180), self._invocation_btn_rect, 1, border_radius=3)
            btn_txt = self.font_sm.render(f"Choose... ({n_sel} selected)", True, (210, 220, 240))
            screen.blit(btn_txt, btn_txt.get_rect(center=self._invocation_btn_rect.center))
            npc_checkbox_y = inv_y + 24

        # ── Sorcerer Metamagic ────────────────────────────────────────────
        # Learned options round-trip through _metamagic_options; the actual arm/cast
        # happens on the combat sidebar. Gated on Sorcerer L2+ (SRD p.65). Flows at the
        # running npc_checkbox_y cursor so it sits below the subclass / Dragon Ancestry row.
        self._metamagic_btn_rect = None
        if self._class_name == "Sorcerer":
            eff_lvl = self._char_level_stepper.value if self._char_level_stepper else self._char_level
            if eff_lvl >= 2:
                mm_y = npc_checkbox_y
                mm_lbl = self.font_sm.render("Metamagic:", True, self.C_LABEL)
                screen.blit(mm_lbl, (dlg.x + self.PAD, mm_y))
                n_mm = len(self._metamagic_options)
                self._metamagic_btn_rect = pygame.Rect(dlg.x + self.PAD + 95, mm_y - 2, 150, 18)
                hov = self._metamagic_btn_rect.collidepoint(pygame.mouse.get_pos())
                pygame.draw.rect(screen, (70, 90, 130) if hov else (55, 60, 95), self._metamagic_btn_rect, border_radius=3)
                pygame.draw.rect(screen, (120, 150, 180), self._metamagic_btn_rect, 1, border_radius=3)
                mm_txt = self.font_sm.render(f"Choose... ({n_mm} selected)", True, (210, 220, 240))
                screen.blit(mm_txt, mm_txt.get_rect(center=self._metamagic_btn_rect.center))
                npc_checkbox_y = mm_y + 24

        # ── Arcane Archer: known Arcane Shot options (ARCANE_ARCHER_PLAN.md D2) ──
        # Shown while Fighter is the focused class, the subclass is Arcane Archer and the
        # Fighter level is 3+. The level fed to the picker is the Fighter level.
        self._arcane_shot_btn_rect = None
        if self._class_name == "Fighter" and self._subclass_name == "ArcaneArcher":
            eff_lvl = self._char_level_stepper.value if self._char_level_stepper else self._char_level
            if eff_lvl >= 3:
                as_y = npc_checkbox_y
                screen.blit(self.font_sm.render("Arcane Shot:", True, self.C_LABEL), (dlg.x + self.PAD, as_y))
                n_as = len(self._arcane_shot_options)
                cap = arcane_shot_known_count(eff_lvl)
                self._arcane_shot_btn_rect = pygame.Rect(dlg.x + self.PAD + 95, as_y - 2, 150, 18)
                hov = self._arcane_shot_btn_rect.collidepoint(pygame.mouse.get_pos())
                pygame.draw.rect(screen, (70, 90, 130) if hov else (55, 60, 95), self._arcane_shot_btn_rect, border_radius=3)
                pygame.draw.rect(screen, (120, 150, 180), self._arcane_shot_btn_rect, 1, border_radius=3)
                as_txt = self.font_sm.render(f"Choose... ({n_as}/{cap})", True, (210, 220, 240))
                screen.blit(as_txt, as_txt.get_rect(center=self._arcane_shot_btn_rect.center))
                npc_checkbox_y = as_y + 24

        # ── Origin Feat (PCs only): one origin feat per character ──────────
        self._origin_feat_rects = {}
        if self._char_level_stepper and not self._is_npc:
            feat_y = npc_checkbox_y
            screen.blit(self.font_sm.render("Origin Feat:", True, self.C_LABEL), (dlg.x + self.PAD, feat_y))
            left_f_r  = pygame.Rect(dlg.x + self.PAD + 95, feat_y, 20, 16)
            right_f_r = pygame.Rect(dlg.right - self.PAD - 20, feat_y, 20, 16)
            feat_txt_r = pygame.Rect(left_f_r.right + 4, feat_y, right_f_r.left - left_f_r.right - 8, 16)
            pygame.draw.rect(screen, (60, 55, 80), left_f_r, border_radius=2)
            pygame.draw.rect(screen, (120, 100, 150), left_f_r, 1, border_radius=2)
            _lt = self.font_sm.render("<", True, (220, 210, 240)); screen.blit(_lt, _lt.get_rect(center=left_f_r.center))
            pygame.draw.rect(screen, (60, 55, 80), feat_txt_r, border_radius=2)
            pygame.draw.rect(screen, (120, 100, 150), feat_txt_r, 1, border_radius=2)
            _disp = "None" if self._origin_feat == "NONE" else self._origin_feat
            _ft = self.font_sm.render(_disp, True, (220, 210, 240)); screen.blit(_ft, _ft.get_rect(center=feat_txt_r.center))
            pygame.draw.rect(screen, (60, 55, 80), right_f_r, border_radius=2)
            pygame.draw.rect(screen, (120, 100, 150), right_f_r, 1, border_radius=2)
            _rt = self.font_sm.render(">", True, (220, 210, 240)); screen.blit(_rt, _rt.get_rect(center=right_f_r.center))
            self._origin_feat_rects = {"left": left_f_r, "right": right_f_r, "available": self.ORIGIN_FEATS}
            npc_checkbox_y = feat_y + 24

        # ── Species (PCs only) ─────────────────────────────────────────────
        self._species_rects = {}
        if self._char_level_stepper and not self._is_npc:
            sp_y = npc_checkbox_y
            screen.blit(self.font_sm.render("Species:", True, self.C_LABEL), (dlg.x + self.PAD, sp_y))
            left_s_r  = pygame.Rect(dlg.x + self.PAD + 95, sp_y, 20, 16)
            right_s_r = pygame.Rect(dlg.right - self.PAD - 20, sp_y, 20, 16)
            sp_txt_r  = pygame.Rect(left_s_r.right + 4, sp_y, right_s_r.left - left_s_r.right - 8, 16)
            for _r in (left_s_r, sp_txt_r, right_s_r):
                pygame.draw.rect(screen, (60, 55, 80), _r, border_radius=2)
                pygame.draw.rect(screen, (120, 100, 150), _r, 1, border_radius=2)
            for _r, _s in ((left_s_r, "<"), (sp_txt_r, "None" if self._species == "NONE" else self._species),
                           (right_s_r, ">")):
                _t = self.font_sm.render(_s, True, (220, 210, 240)); screen.blit(_t, _t.get_rect(center=_r.center))
            self._species_rects = {"left": left_s_r, "right": right_s_r, "available": self.SPECIES}
            npc_checkbox_y = sp_y + 24
            npc_checkbox_y = self._draw_species_sub_choices(screen, dlg, npc_checkbox_y)

        # ── General Feats button (PCs only): launch the multi-select picker ──
        self._feat_btn_rect = None
        if self._char_level_stepper and not self._is_npc:
            gf_y = npc_checkbox_y
            screen.blit(self.font_sm.render("Feats:", True, self.C_LABEL), (dlg.x + self.PAD, gf_y))
            n_sel = len(self._general_feats)
            self._feat_btn_rect = pygame.Rect(dlg.x + self.PAD + 95, gf_y - 2, 150, 18)
            hov = self._feat_btn_rect.collidepoint(pygame.mouse.get_pos())
            pygame.draw.rect(screen, (70, 90, 130) if hov else (55, 60, 95), self._feat_btn_rect, border_radius=3)
            pygame.draw.rect(screen, (120, 150, 180), self._feat_btn_rect, 1, border_radius=3)
            btn_txt = self.font_sm.render(f"Choose... ({n_sel} selected)", True, (210, 220, 240))
            screen.blit(btn_txt, btn_txt.get_rect(center=self._feat_btn_rect.center))
            npc_checkbox_y = gf_y + 24

        # ── NPC Spells Section ────────────────────────────────────────────
        npc_checkbox_y = npc_checkbox_y if self._char_level_stepper else dlg.y + self.HDR_H + self.PAD + 300
        npc_checkbox_h = 16
        self._npc_checkbox_rect = pygame.Rect(dlg.x + self.PAD, npc_checkbox_y, npc_checkbox_h, npc_checkbox_h)

        # Draw NPC checkbox
        box_col = (45, 110, 55) if self._is_npc else (60, 60, 80)
        bdr_col = (80, 200, 90) if self._is_npc else self.C_BORDER
        pygame.draw.rect(screen, box_col, self._npc_checkbox_rect, border_radius=3)
        pygame.draw.rect(screen, bdr_col, self._npc_checkbox_rect, 1, border_radius=3)
        if self._is_npc:
            pts = [(self._npc_checkbox_rect.x + 3, self._npc_checkbox_rect.centery),
                   (self._npc_checkbox_rect.centerx - 1, self._npc_checkbox_rect.bottom - 3),
                   (self._npc_checkbox_rect.right - 3, self._npc_checkbox_rect.y + 3)]
            pygame.draw.lines(screen, (110, 240, 110), False, pts, 2)

        # NPC label
        npc_txt = self.font_sm.render("NPC (N/day spells)", True, self.C_LABEL)
        screen.blit(npc_txt, (self._npc_checkbox_rect.right + 8, npc_checkbox_y))

        # Draw NPC spell groups if enabled
        if self._is_npc:
            self._npc_spell_rects = {'remove': {}, 'add': {}}
            spell_y = npc_checkbox_y + 28
            half = (self.DLG_W - self.PAD * 3) // 2

            for group_n_str in sorted(self._npc_spell_groups.keys(), key=lambda x: int(x)):
                group_n = int(group_n_str)
                spells = self._npc_spell_groups[group_n_str]
                label = self.font_sm.render(f"{group_n}/day:", True, self.C_LABEL)
                screen.blit(label, (dlg.x + self.PAD, spell_y))

                spell_x0 = dlg.x + self.PAD + 80
                spell_x = spell_x0
                right_edge = dlg.right - self.PAD
                for spell_name in spells:
                    spell_txt = self.font_sm.render(spell_name, True, (200, 200, 220))
                    # Wrap to a new line rather than run off the dialog's right edge.
                    if spell_x > spell_x0 and spell_x + spell_txt.get_width() + 4 + 16 > right_edge:
                        spell_x = spell_x0
                        spell_y += 22
                    spell_txt_rect = spell_txt.get_rect()
                    spell_txt_rect.topleft = (spell_x, spell_y)
                    screen.blit(spell_txt, spell_txt_rect)

                    # Remove button
                    remove_btn_rect = pygame.Rect(spell_txt_rect.right + 4, spell_y, 16, 16)
                    pygame.draw.rect(screen, (130, 50, 50), remove_btn_rect, border_radius=2)
                    pygame.draw.rect(screen, (180, 100, 100), remove_btn_rect, 1, border_radius=2)
                    rm_txt = self.font_sm.render("−", True, (220, 100, 100))
                    screen.blit(rm_txt, rm_txt.get_rect(center=remove_btn_rect.center))
                    self._npc_spell_rects['remove'][(group_n, spell_name)] = remove_btn_rect
                    spell_x = remove_btn_rect.right + 8

                # Add button for this group
                if spell_x > spell_x0 and spell_x + 20 > right_edge:
                    spell_x = spell_x0
                    spell_y += 22
                add_btn_rect = pygame.Rect(spell_x, spell_y, 20, 16)
                pygame.draw.rect(screen, (60, 130, 80), add_btn_rect, border_radius=2)
                pygame.draw.rect(screen, (100, 180, 120), add_btn_rect, 1, border_radius=2)
                add_txt = self.font_sm.render("+", True, (150, 240, 150))
                screen.blit(add_txt, add_txt.get_rect(center=add_btn_rect.center))
                self._npc_spell_rects['add'][group_n] = add_btn_rect

                spell_y += 24

            # Add Group button
            self._npc_add_group_rect = pygame.Rect(dlg.x + self.PAD, spell_y + 4, 120, 20)
            pygame.draw.rect(screen, (70, 90, 130), self._npc_add_group_rect, border_radius=3)
            pygame.draw.rect(screen, (120, 150, 180), self._npc_add_group_rect, 1, border_radius=3)
            ag_txt = self.font_sm.render("[Add Group]", True, (200, 220, 240))
            screen.blit(ag_txt, ag_txt.get_rect(center=self._npc_add_group_rect.center))


        # ── Buttons ───────────────────────────────────────────────────────
        mouse = pygame.mouse.get_pos()
        for rect, label, cc, ch in [
            (self._cancel_rect(dlg), "Cancel", self.C_CANCEL,  self.C_CANCEL_H),
            (self._ok_rect(dlg),     "OK",     self.C_OK,      self.C_OK_H),
        ]:
            hov = rect.collidepoint(mouse)
            pygame.draw.rect(screen, ch if hov else cc, rect, border_radius=4)
            pygame.draw.rect(screen, self.C_BORDER, rect, 1, border_radius=4)
            t = self.font_md.render(label, True, (220, 220, 220))
            screen.blit(t, t.get_rect(center=rect.center))


def _draw_search_text(surf, font, box, text, caret):
    """The picker dialogs' "Search: …" line, with a caret at ``caret``."""
    surf.blit(font.render(f"Search: {text}", True, (200, 200, 200)), (box.x + 4, box.y + 4))
    cx = caret_x(font, text, caret, box.x + 4 + font.size("Search: ")[0])
    pygame.draw.line(surf, (200, 200, 200), (cx, box.y + 3), (cx, box.bottom - 3))


class MobSelectionDialog:
    """Modal dialog for selecting a mob from a scrollable list."""
    ITEM_H = 24
    PAD = 12
    SEARCH_H = 32

    def __init__(self, mobs: list[str], font_sm=None, font_md=None):
        self.all_mobs = mobs  # All available mobs
        self.filtered_mobs = mobs  # Filtered by search
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self.selected_callback = None
        self.search_text = ""
        self._search_caret = None
        self.search_active = False

    def show(self, callback):
        self.visible = True
        self.selected_callback = callback
        self.scroll_y = 0
        self._hover_idx = -1
        self.search_text = ""
        self._search_caret = None
        self.search_active = True
        self.filtered_mobs = self.all_mobs[:]
        # Center dialog on screen
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 400
        dlg_h = 500
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def dismiss(self):
        self.visible = False

    def _update_filtered_mobs(self):
        """Filter mobs based on search text."""
        search_lower = self.search_text.lower()
        self.filtered_mobs = [m for m in self.all_mobs if search_lower in m.lower()]
        self.scroll_y = 0
        self._hover_idx = -1

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self.dismiss()
                return True
            elif event.key == pygame.K_RETURN:
                # Select first filtered mob if only one matches
                if len(self.filtered_mobs) == 1:
                    if self.selected_callback:
                        self.selected_callback(self.filtered_mobs[0])
                    self.dismiss()
                    return True
            else:
                before = self.search_text
                self.search_text, self._search_caret, used = edit_line(
                    self.search_text, self._search_caret, event)
                if used:
                    if self.search_text != before:
                        self._update_filtered_mobs()
                    return True
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self.rect.collidepoint(*event.pos):
                # Check if click is in search box area
                search_y = self.rect.y + 35
                search_box_rect = pygame.Rect(self.rect.x + self.PAD, search_y,
                                             self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
                if search_box_rect.collidepoint(*event.pos):
                    self.search_active = True
                    return True

                list_y = search_y + self.SEARCH_H
                list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
                for i, mob in enumerate(self.filtered_mobs):
                    item_y = list_y + i * self.ITEM_H - self.scroll_y
                    if list_y <= item_y < list_y + list_h:
                        item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                              self.rect.w - self.PAD * 2, self.ITEM_H)
                        if item_rect.collidepoint(*event.pos):
                            if self.selected_callback:
                                self.selected_callback(mob)
                            self.dismiss()
                            return True
            else:
                self.dismiss()
            return True
        elif event.type == pygame.MOUSEMOTION and self.visible:
            search_y = self.rect.y + 35
            list_y = search_y + self.SEARCH_H
            list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
            self._hover_idx = -1
            for i, mob in enumerate(self.filtered_mobs):
                item_y = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= item_y < list_y + list_h:
                    item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                          self.rect.w - self.PAD * 2, self.ITEM_H)
                    if item_rect.collidepoint(*event.pos):
                        self._hover_idx = i
                        break
        elif event.type == pygame.MOUSEWHEEL and self.visible and self.rect.collidepoint(*pygame.mouse.get_pos()):
            self.scroll_y = max(0, self.scroll_y - event.y * 30)
            max_scroll = max(0, len(self.filtered_mobs) * self.ITEM_H - (self.rect.h - self.SEARCH_H - 20))
            self.scroll_y = min(self.scroll_y, max_scroll)
            return True

        return False

    def draw(self, surf: pygame.Surface):
        if not self.visible or not self.rect:
            return

        # Semi-transparent overlay
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 128))
        surf.blit(overlay, (0, 0))

        # Dialog background
        pygame.draw.rect(surf, COL_PANEL_BG, self.rect, border_radius=8)
        pygame.draw.rect(surf, COL_PANEL_BORDER, self.rect, 2, border_radius=8)

        # Title
        title = self.font_md.render("Select Mob", True, COL_TEXT)
        surf.blit(title, (self.rect.x + self.PAD, self.rect.y + self.PAD))

        # Search box (positioned below title with padding)
        search_y = self.rect.y + 35
        search_rect = pygame.Rect(self.rect.x + self.PAD, search_y,
                                 self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
        search_bg = (60, 60, 80) if self.search_active else (40, 40, 60)
        pygame.draw.rect(surf, search_bg, search_rect, border_radius=4)
        pygame.draw.rect(surf, COL_PANEL_BORDER, search_rect, 1, border_radius=4)
        search_txt = self.font_sm.render(self.search_text if self.search_text else "Search mobs...",
                                        True, COL_TEXT if self.search_text else (120, 120, 120))
        surf.blit(search_txt, (search_rect.x + 6, search_rect.centery - search_txt.get_height() // 2))
        cx = caret_x(self.font_sm, self.search_text, self._search_caret, search_rect.x + 6)
        pygame.draw.line(surf, COL_TEXT, (cx, search_rect.y + 4), (cx, search_rect.bottom - 4))

        # List area (below search box)
        list_y = search_y + self.SEARCH_H
        list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
        list_rect = pygame.Rect(self.rect.x + self.PAD, list_y,
                               self.rect.w - self.PAD * 2, list_h)
        pygame.draw.rect(surf, (30, 30, 40), list_rect)

        # Draw filtered mobs
        for i, mob in enumerate(self.filtered_mobs):
            item_y = list_y + i * self.ITEM_H - self.scroll_y
            if list_y <= item_y < list_y + list_h:
                item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                      self.rect.w - self.PAD * 2, self.ITEM_H)
                item_bg = (80, 80, 120) if i == self._hover_idx else (40, 40, 60)
                pygame.draw.rect(surf, item_bg, item_rect)
                txt = self.font_sm.render(mob, True, COL_TEXT)
                surf.blit(txt, (item_rect.x + 6, item_rect.centery - txt.get_height() // 2))


# ─────────────────────────────────────────────────────────────────────────────
#  Context menu (right-click popup)
# ─────────────────────────────────────────────────────────────────────────────
class ContextMenu:
    """Tiny right-click popup menu.  Items are (label, callback) pairs."""
    ITEM_H = 28
    PAD    = 6
    MIN_W  = 130

    def __init__(self):
        self.items:      list  = []
        self.rect:       pygame.Rect | None = None
        self._hover_idx: int   = -1
        self.visible:    bool  = False
        self._font:      pygame.font.Font | None = None
        self.header:     str | None = None

    def show(self, pos: tuple[int, int], items: list[tuple[str, object]],
             screen_size: tuple[int, int] = (9999, 9999), header: str | None = None):
        """``header`` is an optional question drawn above the items; it is not clickable."""
        self._font   = pygame.font.SysFont(None, 16)
        self.items   = list(items)
        self.header  = header
        self._hover_idx = -1
        self.visible = True
        w = max(self.MIN_W,
                max((len(t) * 7 + self.PAD * 2) for t, _ in items),
                len(header or "") * 7 + self.PAD * 2)
        h = self.ITEM_H * (len(items) + self._head_rows()) + self.PAD * 2
        # Flip left / up if the menu would go off-screen.
        x = min(pos[0], screen_size[0] - w - 2)
        y = min(pos[1], screen_size[1] - h - 2)
        self.rect = pygame.Rect(x, y, w, h)

    def _head_rows(self) -> int:
        return 1 if self.header else 0

    def _row_at(self, y: int) -> int:
        """The item index under screen row ``y``; the header row maps to -1."""
        return (y - self.rect.y - self.PAD) // self.ITEM_H - self._head_rows()

    def dismiss(self):
        self.visible = False
        self.items   = []
        self.rect    = None
        self.header  = None

    def handle(self, event) -> bool:
        """Returns True if the event was consumed (menu was visible)."""
        if not self.visible:
            return False
        # Esc dismisses the menu (same as clicking away) so a mis-opened popup — e.g. the
        # "Harm ally?" friendly-fire confirm that appears when a click during spell targeting
        # lands on a teammate — never traps the player mid-target-pick.
        if event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
            self.dismiss()
            return True
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self.rect and self.rect.collidepoint(*event.pos):
                idx = self._row_at(event.pos[1])
                if idx < 0:
                    return True   # the header: not an option, and not a click-away either
                if idx < len(self.items):
                    _, cb = self.items[idx]
                    self.dismiss()
                    cb()
                    return True
            self.dismiss()
            return True   # click outside = dismiss, still consumed
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 3:
            self.dismiss()
            return True
        if event.type == pygame.MOUSEMOTION and self.visible:
            if self.rect and self.rect.collidepoint(*event.pos):
                self._hover_idx = self._row_at(event.pos[1])
            else:
                self._hover_idx = -1
        return False      # don't block other events while just moving

    def draw(self, screen):
        if not self.visible or not self.rect:
            return
        pygame.draw.rect(screen, (48, 48, 62), self.rect, border_radius=4)
        pygame.draw.rect(screen, (110, 110, 150), self.rect, 1, border_radius=4)
        head = self._head_rows()
        if head:
            hr = pygame.Rect(self.rect.x + 2, self.rect.y + self.PAD,
                             self.rect.width - 4, self.ITEM_H)
            lbl = self._font.render(self.header, True, (240, 210, 120))
            screen.blit(lbl, (hr.x + self.PAD, hr.centery - lbl.get_height() // 2))
            pygame.draw.line(screen, (110, 110, 150),
                             (hr.x + 4, hr.bottom - 1), (hr.right - 4, hr.bottom - 1))
        for i, (text, _) in enumerate(self.items):
            ir = pygame.Rect(self.rect.x + 2,
                             self.rect.y + self.PAD + (i + head) * self.ITEM_H,
                             self.rect.width - 4, self.ITEM_H)
            if i == self._hover_idx:
                pygame.draw.rect(screen, (75, 100, 145), ir, border_radius=3)
            lbl = self._font.render(text, True, (225, 225, 225))
            screen.blit(lbl, (ir.x + self.PAD,
                               ir.centery - lbl.get_height() // 2))


class SpellGridMenu:
    """Multi-column grid of clickable buttons.  Items are (label, callback) pairs.

    Used for the in-combat spell list, which can hold dozens of spells — far more
    than the single-column ContextMenu can show without running off the bottom of
    the screen.  Buttons flow column-major (fill down a column, then start the next)
    so the list still reads top-to-bottom, and the whole grid is centred and sized
    to always fit inside the current screen.
    """
    BTN_H     = 30    # button height
    GAP       = 4     # gap between buttons
    PAD       = 12    # padding inside the popup frame
    TITLE_H   = 26    # header strip height
    MARGIN    = 24    # min gap between popup and screen edge
    MIN_COL_W = 150
    MAX_COL_W = 260

    def __init__(self, font=None):
        self._font   = font
        self.items:  list = []
        self.visible = False
        self.title   = ""
        self.rect:   pygame.Rect | None = None
        self._btn_rects: list = []   # (rect, item_index)
        self._hover_idx  = -1
        self._cols = 1
        self._rows = 1

    def show(self, items, screen_size=(9999, 9999), title="Cast a spell"):
        if self._font is None:
            self._font = pygame.font.SysFont(None, 18)
        self.items   = list(items)
        self.title   = title
        self.visible = True
        self._hover_idx = -1

        n = len(self.items)
        screen_w, screen_h = screen_size

        # Column width driven by the widest label (clamped to a sane range).
        widest = max((self._font.size(t)[0] for t, _ in self.items), default=0)
        col_w  = max(self.MIN_COL_W, min(self.MAX_COL_W, widest + 24))

        # How many rows fit vertically, and how many columns fit horizontally.
        avail_h  = screen_h - 2 * self.MARGIN - self.TITLE_H - 2 * self.PAD
        rows_max = max(1, (avail_h + self.GAP) // (self.BTN_H + self.GAP))
        avail_w  = screen_w - 2 * self.MARGIN - 2 * self.PAD
        cols_max = max(1, (avail_w + self.GAP) // (col_w + self.GAP))

        cols = min(cols_max, max(1, (n + rows_max - 1) // rows_max))
        rows = (n + cols - 1) // cols
        self._cols, self._rows = cols, rows

        grid_w = cols * col_w + (cols - 1) * self.GAP
        grid_h = rows * self.BTN_H + (rows - 1) * self.GAP
        w = grid_w + 2 * self.PAD
        h = grid_h + 2 * self.PAD + self.TITLE_H
        x = max(self.MARGIN, (screen_w - w) // 2)
        y = max(self.MARGIN, (screen_h - h) // 2)
        self.rect = pygame.Rect(x, y, w, h)

        # Pre-compute a rect for every button (column-major layout).
        self._btn_rects = []
        gx = x + self.PAD
        gy = y + self.PAD + self.TITLE_H
        for i in range(n):
            c = i // rows
            r = i % rows
            bx = gx + c * (col_w + self.GAP)
            by = gy + r * (self.BTN_H + self.GAP)
            self._btn_rects.append((pygame.Rect(bx, by, col_w, self.BTN_H), i))

    def dismiss(self):
        self.visible = False
        self.items   = []
        self.rect    = None
        self._btn_rects = []
        self._hover_idx = -1

    def handle(self, event) -> bool:
        """Returns True if the event was consumed (menu was visible)."""
        if not self.visible:
            return False
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            for rect, i in self._btn_rects:
                if rect.collidepoint(*event.pos):
                    _, cb = self.items[i]
                    self.dismiss()
                    cb()
                    return True
            self.dismiss()   # click outside any button = dismiss
            return True
        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 3:
            self.dismiss()
            return True
        if event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
            self.dismiss()
            return True
        if event.type == pygame.MOUSEMOTION:
            self._hover_idx = -1
            for rect, i in self._btn_rects:
                if rect.collidepoint(*event.pos):
                    self._hover_idx = i
                    break
        return False

    def draw(self, screen):
        if not self.visible or not self.rect:
            return
        pygame.draw.rect(screen, (40, 40, 54), self.rect, border_radius=6)
        pygame.draw.rect(screen, (120, 120, 165), self.rect, 1, border_radius=6)
        # Title strip.
        if self.title:
            tlbl = self._font.render(self.title, True, (235, 220, 140))
            screen.blit(tlbl, (self.rect.x + self.PAD,
                               self.rect.y + (self.TITLE_H - tlbl.get_height()) // 2 + 2))
        # Buttons.
        for rect, i in self._btn_rects:
            hovered = (i == self._hover_idx)
            bg = (78, 104, 150) if hovered else (58, 58, 74)
            pygame.draw.rect(screen, bg, rect, border_radius=4)
            pygame.draw.rect(screen, (100, 100, 135), rect, 1, border_radius=4)
            text = self.items[i][0]
            lbl  = self._font.render(text, True, (232, 232, 232))
            # Clip overly long labels to the button width.
            if lbl.get_width() > rect.width - 12:
                lbl = lbl.subsurface((0, 0, rect.width - 12, lbl.get_height()))
            screen.blit(lbl, (rect.x + 8, rect.centery - lbl.get_height() // 2))


class SpellSelectionDialog:
    """Modal dialog for selecting a spell from spells.json.

    Spells are organized into per-level tabs (All / Cantrip / 1st-9th) so the
    full 350+ spell list never overflows the box. A search box filters across
    *all* levels when non-empty (the active tab is ignored while searching).
    """
    ITEM_H = 24
    PAD = 12
    SEARCH_H = 32
    TAB_H = 26
    # Tab definitions: (label, level-key). level None == "All".
    TABS = [("All", None), ("C", 0), ("1", 1), ("2", 2), ("3", 3),
            ("4", 4), ("5", 5), ("6", 6), ("7", 7), ("8", 8), ("9", 9)]

    def __init__(self, spells: list, font_sm=None, font_md=None):
        self.all_spells = spells  # All available spells (dicts with "name")
        self.source_spells = spells  # what this showing lists (show(spells=…) narrows it)
        self.filtered_spells = spells  # Filtered by search + active tab
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self.selected_callback = None
        self.search_text = ""
        self._search_caret = None
        self.active_level = None  # None == "All" tab
        self._tab_rects = []      # cached (rect, level) for hit-testing
        self._frames_since_show = 0  # Prevent immediate dismissal on show click
        self.max_level = None     # None == no cap; else hide/filter spells above this level (Wish ≤ 8)
        self.allow_names = None   # None == no name filter; else keep only spells whose name is in this set
        self.title = "Select a Spell"

    def show(self, callback, max_level=None, title=None, allow_names=None, spells=None):
        """Open the picker. ``max_level`` (e.g. 8 for Wish) hides the higher-level
        tabs and filters those spells out of the list; ``allow_names`` (a set, e.g. the
        Divine Intervention Cleric list) restricts the list to those names; ``title``
        overrides the header. ``spells`` replaces the catalogue for this showing only:
        ``SpellBrowserRenderer`` passes a prompt's options through it."""
        self.source_spells = self.all_spells if spells is None else spells
        self.visible = True
        self.selected_callback = callback
        self.scroll_y = 0
        self._hover_idx = -1
        self.search_text = ""
        self._search_caret = None
        self.active_level = None
        self.max_level = max_level
        self.allow_names = allow_names
        self.title = title or "Select a Spell"
        self._frames_since_show = 0  # Reset counter to prevent immediate dismissal
        self._update_filtered_spells()
        # Center dialog on screen
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 460
        dlg_h = 520
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def dismiss(self):
        self.visible = False

    def _commit(self, spell):
        """Close, then call back. In that order because the callback may open the
        picker again (Greater Divine Intervention choosing Wish), and a dismiss after it
        would close the new showing."""
        callback = self.selected_callback
        self.dismiss()
        if callback:
            callback(spell)

    def _update_filtered_spells(self):
        """Filter spells based on search text and the active level tab.

        When a search is active it spans every level (tab is ignored) so the
        user can always find a spell by name. Otherwise the active tab decides.
        """
        search_lower = self.search_text.strip().lower()
        if search_lower:
            self.filtered_spells = [s for s in self.source_spells
                                    if search_lower in s.get("name", "").lower()]
        elif self.active_level is None:
            self.filtered_spells = self.source_spells[:]
        else:
            self.filtered_spells = [s for s in self.source_spells
                                    if s.get("level", 0) == self.active_level]
        # Level cap (e.g. Wish duplicates only spells of level ≤ 8): applies across
        # every branch — search, All, and a specific tab — so a capped spell can
        # never be reached by any route.
        if self.max_level is not None:
            self.filtered_spells = [s for s in self.filtered_spells
                                    if s.get("level", 0) <= self.max_level]
        # Name allow-list (e.g. Divine Intervention's Cleric-≤5 set): applies across every
        # branch so an out-of-list spell can never be reached by search or by any tab.
        if self.allow_names is not None:
            self.filtered_spells = [s for s in self.filtered_spells
                                    if s.get("name") in self.allow_names]
        self.scroll_y = 0
        self._hover_idx = -1

    def _layout(self):
        """Return (tabs_y, list_y, list_h) for the current rect."""
        tabs_y = self.rect.y + 32
        search_y = tabs_y + self.TAB_H + 4
        list_y = search_y + self.SEARCH_H
        list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
        return tabs_y, search_y, list_y, list_h

    def _max_scroll(self, list_h):
        return max(0, len(self.filtered_spells) * self.ITEM_H - list_h)

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        # Skip first click after show to prevent dismissal on the same click that showed the dialog
        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True

        _, search_y, list_y, list_h = self._layout()

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self.dismiss()
                return True
            elif event.key == pygame.K_RETURN:
                # Select first filtered spell if only one matches
                if len(self.filtered_spells) == 1:
                    self._commit(self.filtered_spells[0])
                    return True
            else:
                before = self.search_text
                self.search_text, self._search_caret, used = edit_line(
                    self.search_text, self._search_caret, event)
                if used:
                    if self.search_text != before:
                        self._update_filtered_spells()
                    return True
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self.rect.collidepoint(*event.pos):
                # Tab clicks
                for tab_rect, level in self._tab_rects:
                    if tab_rect.collidepoint(*event.pos):
                        self.active_level = level
                        self.search_text = ""  # tab switch clears search
                        self._search_caret = None
                        self._update_filtered_spells()
                        return True

                # Search box clicks are absorbed (typing handled via KEYDOWN)
                search_box_rect = pygame.Rect(self.rect.x + self.PAD, search_y,
                                             self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
                if search_box_rect.collidepoint(*event.pos):
                    return True

                for i, spell in enumerate(self.filtered_spells):
                    item_y = list_y + i * self.ITEM_H - self.scroll_y
                    if list_y <= item_y < list_y + list_h:
                        item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                              self.rect.w - self.PAD * 2, self.ITEM_H)
                        if item_rect.collidepoint(*event.pos):
                            self._commit(spell)
                            return True
            else:
                self.dismiss()
            return True
        elif event.type == pygame.MOUSEMOTION and self.visible:
            self._hover_idx = -1
            for i, spell in enumerate(self.filtered_spells):
                item_y = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= item_y < list_y + list_h:
                    item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                          self.rect.w - self.PAD * 2, self.ITEM_H)
                    if item_rect.collidepoint(*event.pos):
                        self._hover_idx = i
                        break
        elif event.type == pygame.MOUSEWHEEL and self.visible and self.rect.collidepoint(*pygame.mouse.get_pos()):
            self.scroll_y = max(0, self.scroll_y - event.y * 30)
            self.scroll_y = min(self.scroll_y, self._max_scroll(list_h))
            return True

        return False

    def draw(self, surf: pygame.Surface):
        if not self.visible or not self.rect:
            return

        # Increment frame counter (allows us to ignore first click after show)
        self._frames_since_show += 1

        # Semi-transparent overlay
        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 128))
        surf.blit(overlay, (0, 0))

        # Dialog box
        pygame.draw.rect(surf, (50, 50, 60), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)

        # Title
        title = self.font_md.render(self.title, True, (220, 220, 235))
        title_rect = title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 8)
        surf.blit(title, title_rect)

        tabs_y, search_y, list_y, list_h = self._layout()

        # Level tabs — a max_level cap (Wish ≤ 8) drops the higher-level tabs entirely.
        searching = bool(self.search_text.strip())
        visible_tabs = [t for t in self.TABS
                        if self.max_level is None or t[1] is None or t[1] <= self.max_level]
        tab_area_w = self.rect.w - self.PAD * 2
        tab_w = tab_area_w / len(visible_tabs)
        self._tab_rects = []
        for idx, (label, level) in enumerate(visible_tabs):
            tx = self.rect.x + self.PAD + int(idx * tab_w)
            tw = int((idx + 1) * tab_w) - int(idx * tab_w) - 2
            tab_rect = pygame.Rect(tx, tabs_y, tw, self.TAB_H)
            self._tab_rects.append((tab_rect, level))
            active = (not searching) and (level == self.active_level)
            bg = (90, 90, 130) if active else (40, 40, 52)
            pygame.draw.rect(surf, bg, tab_rect, border_radius=4)
            pygame.draw.rect(surf, (110, 110, 140), tab_rect, 1, border_radius=4)
            col = (235, 235, 245) if active else (170, 170, 190)
            lbl = self.font_sm.render(label, True, col)
            surf.blit(lbl, lbl.get_rect(center=tab_rect.center))

        # Search box
        search_box = pygame.Rect(self.rect.x + self.PAD, search_y, self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
        pygame.draw.rect(surf, (30, 30, 40), search_box)
        pygame.draw.rect(surf, (140, 140, 90) if searching else (100, 100, 120), search_box, 1)
        _draw_search_text(surf, self.font_sm, search_box, self.search_text,
                          self._search_caret)

        # Spell list background
        list_bg = pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h)
        pygame.draw.rect(surf, (30, 30, 40), list_bg)

        if not self.filtered_spells:
            empty = self.font_sm.render("(no spells)", True, (130, 130, 145))
            surf.blit(empty, (list_bg.x + 8, list_y + 6))

        for i, spell in enumerate(self.filtered_spells):
            item_y = list_y + i * self.ITEM_H - self.scroll_y
            if list_y <= item_y < list_y + list_h:
                item_rect = pygame.Rect(self.rect.x + self.PAD, item_y, self.rect.w - self.PAD * 2, self.ITEM_H)
                if i == self._hover_idx:
                    pygame.draw.rect(surf, (70, 70, 90), item_rect)
                spell_name = spell.get("name", "Unknown")
                text = self.font_sm.render(spell_name, True, (200, 200, 220))
                surf.blit(text, (item_rect.x + 4, item_rect.y + 2))
                # When searching across levels, show the spell level as a hint
                if searching:
                    lv = spell.get("level", 0)
                    lv_txt = "C" if lv == 0 else str(lv)
                    hint = self.font_sm.render(lv_txt, True, (140, 140, 170))
                    surf.blit(hint, (item_rect.right - 18, item_rect.y + 2))

        # Scrollbar (only when content overflows)
        max_scroll = self._max_scroll(list_h)
        if max_scroll > 0:
            track_x = list_bg.right - 5
            thumb_h = max(20, int(list_h * list_h / (len(self.filtered_spells) * self.ITEM_H)))
            thumb_y = list_y + int((list_h - thumb_h) * self.scroll_y / max_scroll)
            pygame.draw.rect(surf, (80, 80, 100), pygame.Rect(track_x, thumb_y, 4, thumb_h), border_radius=2)


class ArmorSelectionDialog:
    """Modal dialog for selecting armor pieces from armor.json."""
    ITEM_H = 24
    PAD = 12
    SEARCH_H = 32

    def __init__(self, armors: list, font_sm=None, font_md=None):
        self.all_armors = armors
        self.filtered_armors = armors
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self.selected_callback = None
        self.search_text = ""
        self._search_caret = None
        self._frames_since_show = 0

    def show(self, callback):
        self.visible = True
        self.selected_callback = callback
        self.scroll_y = 0
        self._hover_idx = -1
        self.search_text = ""
        self._search_caret = None
        self._frames_since_show = 0
        self.filtered_armors = self.all_armors[:]
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 400
        dlg_h = 500
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def dismiss(self):
        self.visible = False

    def _update_filtered_armors(self):
        search_lower = self.search_text.lower()
        self.filtered_armors = [a for a in self.all_armors if search_lower in a.get("name", "").lower()]
        self.scroll_y = 0
        self._hover_idx = -1

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self.dismiss()
                return True
            elif event.key == pygame.K_RETURN:
                if len(self.filtered_armors) == 1:
                    if self.selected_callback:
                        self.selected_callback(self.filtered_armors[0])
                    self.dismiss()
                    return True
            else:
                before = self.search_text
                self.search_text, self._search_caret, used = edit_line(
                    self.search_text, self._search_caret, event)
                if used:
                    if self.search_text != before:
                        self._update_filtered_armors()
                    return True
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self.rect.collidepoint(*event.pos):
                search_y = self.rect.y + 35
                search_box_rect = pygame.Rect(self.rect.x + self.PAD, search_y,
                                             self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
                if search_box_rect.collidepoint(*event.pos):
                    return True

                list_y = search_y + self.SEARCH_H
                list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
                for i, armor in enumerate(self.filtered_armors):
                    item_y = list_y + i * self.ITEM_H - self.scroll_y
                    if list_y <= item_y < list_y + list_h:
                        item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                              self.rect.w - self.PAD * 2, self.ITEM_H)
                        if item_rect.collidepoint(*event.pos):
                            if self.selected_callback:
                                self.selected_callback(armor)
                            self.dismiss()
                            return True
            else:
                self.dismiss()
            return True
        elif event.type == pygame.MOUSEMOTION and self.visible:
            search_y = self.rect.y + 35
            list_y = search_y + self.SEARCH_H
            list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
            self._hover_idx = -1
            for i, armor in enumerate(self.filtered_armors):
                item_y = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= item_y < list_y + list_h:
                    item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                          self.rect.w - self.PAD * 2, self.ITEM_H)
                    if item_rect.collidepoint(*event.pos):
                        self._hover_idx = i
                        break
        elif event.type == pygame.MOUSEWHEEL and self.visible and self.rect.collidepoint(*pygame.mouse.get_pos()):
            self.scroll_y = max(0, self.scroll_y - event.y * 30)
            max_scroll = max(0, len(self.filtered_armors) * self.ITEM_H - (self.rect.h - self.SEARCH_H - 20))
            self.scroll_y = min(self.scroll_y, max_scroll)
            return True

        return False

    def draw(self, surf: pygame.Surface):
        if not self.visible or not self.rect:
            return

        self._frames_since_show += 1

        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 128))
        surf.blit(overlay, (0, 0))

        pygame.draw.rect(surf, (50, 50, 60), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)

        title = self.font_md.render("Select Armor", True, (220, 220, 235))
        title_rect = title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 8)
        surf.blit(title, title_rect)

        search_y = self.rect.y + 35
        search_box = pygame.Rect(self.rect.x + self.PAD, search_y, self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
        pygame.draw.rect(surf, (30, 30, 40), search_box)
        pygame.draw.rect(surf, (100, 100, 120), search_box, 1)
        _draw_search_text(surf, self.font_sm, search_box, self.search_text,
                          self._search_caret)

        list_y = search_y + self.SEARCH_H
        list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
        pygame.draw.rect(surf, (30, 30, 40), pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h))

        for i, armor in enumerate(self.filtered_armors):
            item_y = list_y + i * self.ITEM_H - self.scroll_y
            if list_y <= item_y < list_y + list_h:
                item_rect = pygame.Rect(self.rect.x + self.PAD, item_y, self.rect.w - self.PAD * 2, self.ITEM_H)
                if i == self._hover_idx:
                    pygame.draw.rect(surf, (70, 70, 90), item_rect)
                armor_name = armor.get("name", "Unknown")
                text = self.font_sm.render(armor_name, True, (200, 200, 220))
                surf.blit(text, (item_rect.x + 4, item_rect.y + 2))


class WeaponSelectionDialog:
    """Modal dialog for selecting weapons from weapons.json."""
    ITEM_H = 24
    PAD = 12
    SEARCH_H = 32

    def __init__(self, weapons: list, font_sm=None, font_md=None):
        self.all_weapons = weapons
        self.filtered_weapons = weapons
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self.selected_callback = None
        self.search_text = ""
        self._search_caret = None
        self._frames_since_show = 0

    def show(self, callback):
        self.visible = True
        self.selected_callback = callback
        self.scroll_y = 0
        self._hover_idx = -1
        self.search_text = ""
        self._search_caret = None
        self._frames_since_show = 0
        self.filtered_weapons = self.all_weapons[:]
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 400
        dlg_h = 500
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def dismiss(self):
        self.visible = False

    def _update_filtered_weapons(self):
        search_lower = self.search_text.lower()
        self.filtered_weapons = [w for w in self.all_weapons if search_lower in w.get("name", "").lower()]
        self.scroll_y = 0
        self._hover_idx = -1

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self.dismiss()
                return True
            elif event.key == pygame.K_RETURN:
                if len(self.filtered_weapons) == 1:
                    if self.selected_callback:
                        self.selected_callback(self.filtered_weapons[0])
                    self.dismiss()
                    return True
            else:
                before = self.search_text
                self.search_text, self._search_caret, used = edit_line(
                    self.search_text, self._search_caret, event)
                if used:
                    if self.search_text != before:
                        self._update_filtered_weapons()
                    return True
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self.rect.collidepoint(*event.pos):
                search_y = self.rect.y + 35
                search_box_rect = pygame.Rect(self.rect.x + self.PAD, search_y,
                                             self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
                if search_box_rect.collidepoint(*event.pos):
                    return True

                list_y = search_y + self.SEARCH_H
                list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
                for i, weapon in enumerate(self.filtered_weapons):
                    item_y = list_y + i * self.ITEM_H - self.scroll_y
                    if list_y <= item_y < list_y + list_h:
                        item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                              self.rect.w - self.PAD * 2, self.ITEM_H)
                        if item_rect.collidepoint(*event.pos):
                            if self.selected_callback:
                                self.selected_callback(weapon)
                            self.dismiss()
                            return True
            else:
                self.dismiss()
            return True
        elif event.type == pygame.MOUSEMOTION and self.visible:
            search_y = self.rect.y + 35
            list_y = search_y + self.SEARCH_H
            list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
            self._hover_idx = -1
            for i, weapon in enumerate(self.filtered_weapons):
                item_y = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= item_y < list_y + list_h:
                    item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                          self.rect.w - self.PAD * 2, self.ITEM_H)
                    if item_rect.collidepoint(*event.pos):
                        self._hover_idx = i
                        break
        elif event.type == pygame.MOUSEWHEEL and self.visible and self.rect.collidepoint(*pygame.mouse.get_pos()):
            self.scroll_y = max(0, self.scroll_y - event.y * 30)
            max_scroll = max(0, len(self.filtered_weapons) * self.ITEM_H - (self.rect.h - self.SEARCH_H - 20))
            self.scroll_y = min(self.scroll_y, max_scroll)
            return True

        return False

    def draw(self, surf: pygame.Surface):
        if not self.visible or not self.rect:
            return

        self._frames_since_show += 1

        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 128))
        surf.blit(overlay, (0, 0))

        pygame.draw.rect(surf, (50, 50, 60), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)

        title = self.font_md.render("Select Weapon", True, (220, 220, 235))
        title_rect = title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 8)
        surf.blit(title, title_rect)

        search_y = self.rect.y + 35
        search_box = pygame.Rect(self.rect.x + self.PAD, search_y, self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
        pygame.draw.rect(surf, (30, 30, 40), search_box)
        pygame.draw.rect(surf, (100, 100, 120), search_box, 1)
        _draw_search_text(surf, self.font_sm, search_box, self.search_text,
                          self._search_caret)

        list_y = search_y + self.SEARCH_H
        list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
        pygame.draw.rect(surf, (30, 30, 40), pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h))

        for i, weapon in enumerate(self.filtered_weapons):
            item_y = list_y + i * self.ITEM_H - self.scroll_y
            if list_y <= item_y < list_y + list_h:
                item_rect = pygame.Rect(self.rect.x + self.PAD, item_y, self.rect.w - self.PAD * 2, self.ITEM_H)
                if i == self._hover_idx:
                    pygame.draw.rect(surf, (70, 70, 90), item_rect)
                weapon_name = weapon.get("name", "Unknown")
                text = self.font_sm.render(weapon_name, True, (200, 200, 220))
                surf.blit(text, (item_rect.x + 4, item_rect.y + 2))


# ── Enspelled items E4: the Attuned toggle shared by the Armor / Weapons / Items dialogs ──
# (plans/archive/ENSPELLED_ITEMS_PLAN.md D5). A row's dict is the helpers' *_to_dict shape, so the
# toggle just flips its "attuned" key and the caller's _dict_to_* carries it onto the item.

def _is_enspelled(d: dict) -> bool:
    """Spells, a charge pool, passive bonuses (RAVENLOFT M1) or attunement: a magic item whose
    state is its own, so it never stacks and its row shows its summary."""
    return bool(d.get("item_spell_groups") or d.get("charge_spells") or d.get("item_bonuses")
                or d.get("charges") or d.get("requires_attunement"))


def _needs_attunement(d: dict) -> bool:
    return bool(d.get("name")) and bool(d.get("requires_attunement"))


def _attune_rect(row_rect: pygame.Rect, right_inset: int = 4) -> pygame.Rect:
    """The toggle, tucked into the right end of a row's name area."""
    return pygame.Rect(row_rect.right - right_inset - 84, row_rect.y + 4, 84, row_rect.h - 8)


def _draw_attune_toggle(surf, font, rect: pygame.Rect, on: bool):
    pygame.draw.rect(surf, (60, 90, 110) if on else (50, 50, 65), rect, border_radius=4)
    pygame.draw.rect(surf, (80, 80, 120), rect, 1, border_radius=4)
    t = font.render("attuned ✓" if on else "attune", True,
                    (200, 225, 240) if on else (150, 150, 170))
    surf.blit(t, t.get_rect(center=rect.center))


def _attune_warning(rows: list, other_attuned: int) -> str:
    """D5's > 3 warning over this dialog's rows plus what the creature has attuned elsewhere."""
    from helpers import attunement_warning
    return attunement_warning(other_attuned + sum(
        1 for d in rows if _needs_attunement(d) and d.get("attuned")))


def _fit_text(font, text: str, width: int) -> str:
    """``text`` cut with '…' to fit ``width`` pixels."""
    if font.size(text)[0] <= width:
        return text
    while text and font.size(text + "…")[0] > width:
        text = text[:-1]
    return text + "…"


class ArmorDialog:
    """Dialog for managing armor equipment across all 6 slots."""
    DLG_W = 500
    DLG_H = 450
    PAD = 15
    ITEM_H = 32
    BTN_W = 100
    BTN_H = 28

    C_BG = (35, 35, 50)
    C_BORDER = (120, 120, 160)
    C_LABEL = (180, 180, 200)
    C_SLOT_BG = (25, 25, 40)
    C_SLOT_BORDER = (80, 80, 120)
    C_BUTTON = (70, 70, 100)
    C_BUTTON_H = (90, 90, 130)

    SLOT_NAMES = ["Helmet", "Chest", "Leggings", "Boots", "Gloves", "Cloak"]

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.active = False
        self.rect = None
        self.agent_idx = -1
        self.agent_name = ""
        self.current_armor = [{"name": ""} for _ in range(6)]
        self.callback = None
        self._hover_slot = -1
        self.armor_selection_dialog = None
        self.other_attuned = 0       # E4: attuned elsewhere on the creature (D5 warning)

    def open(self, screen, agent_idx: int, agent_name: str, armor_array, armor_selection_dialog, callback,
             other_attuned: int = 0):
        from helpers import _armor_to_dict
        self.active = True
        self.agent_idx = agent_idx
        self.agent_name = agent_name
        self.callback = callback
        self.armor_selection_dialog = armor_selection_dialog
        # Full dicts, so the caller's _dict_to_armor gets back what it gave: AC bonus, multipliers,
        # and an enspelled piece's uses and attunement (E4). Name + description alone rebuilt
        # every worn piece with ac_bonus 0.
        self.current_armor = [_armor_to_dict(a) if a.name else {"name": "", "description": ""}
                              for a in armor_array]
        self.other_attuned = other_attuned   # attuned items/weapons, for the D5 warning
        sw, sh = screen.get_size()
        self.rect = pygame.Rect((sw - self.DLG_W) // 2, (sh - self.DLG_H) // 2, self.DLG_W, self.DLG_H)

    def dismiss(self):
        self.active = False
        if self.callback:
            self.callback()

    def _slot_rect(self, slot_idx: int) -> pygame.Rect:
        y = self.rect.y + 45 + slot_idx * (self.ITEM_H + 5)
        return pygame.Rect(self.rect.x + self.PAD, y, self.DLG_W - self.PAD * 2, self.ITEM_H)

    def handle(self, event, screen) -> bool:
        if not self.active or not self.rect:
            return False

        if event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
            self.dismiss()
            return True

        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            # If armor selection dialog is open, let it handle the event
            if self.armor_selection_dialog.visible:
                return False

            if self.rect.collidepoint(*event.pos):
                # Check close button
                close_rect = pygame.Rect(self.rect.right - 30, self.rect.y + 10, 20, 20)
                if close_rect.collidepoint(*event.pos):
                    self.dismiss()
                    return True

                # Check slot clicks
                for i in range(6):
                    slot_rect = self._slot_rect(i)
                    # The Attuned toggle sits inside the slot, so it is checked first (E4).
                    if (_needs_attunement(self.current_armor[i])
                            and _attune_rect(slot_rect).collidepoint(*event.pos)):
                        d = self.current_armor[i]
                        d["attuned"] = not d.get("attuned", False)
                        return True
                    if slot_rect.collidepoint(*event.pos):
                        def _on_armor_selected(armor_dict, slot_idx=i):
                            self.current_armor[slot_idx] = armor_dict
                        self.armor_selection_dialog.show(_on_armor_selected)
                        return True
            else:
                self.dismiss()
            return True

        if event.type == pygame.MOUSEMOTION and self.active:
            self._hover_slot = -1
            for i in range(6):
                if self._slot_rect(i).collidepoint(*event.pos):
                    self._hover_slot = i
                    break

        return False

    def draw(self, surf: pygame.Surface):
        if not self.active or not self.rect:
            return

        pygame.draw.rect(surf, self.C_BG, self.rect, border_radius=8)
        pygame.draw.rect(surf, self.C_BORDER, self.rect, 2, border_radius=8)

        # Title
        title = self.font_md.render(f"Armor - {self.agent_name}", True, self.C_LABEL)
        title_rect = title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 10)
        surf.blit(title, title_rect)

        # Close button
        close_rect = pygame.Rect(self.rect.right - 30, self.rect.y + 10, 20, 20)
        pygame.draw.rect(surf, self.C_BUTTON, close_rect)
        close_text = self.font_sm.render("✕", True, (220, 220, 220))
        surf.blit(close_text, close_text.get_rect(center=close_rect.center))

        # Slots
        for i, slot_name in enumerate(self.SLOT_NAMES):
            slot_rect = self._slot_rect(i)
            color = self.C_BUTTON_H if i == self._hover_slot else self.C_SLOT_BG
            pygame.draw.rect(surf, color, slot_rect, border_radius=4)
            pygame.draw.rect(surf, self.C_SLOT_BORDER, slot_rect, 1, border_radius=4)

            # Slot label
            label = self.font_sm.render(f"{slot_name}:", True, self.C_LABEL)
            surf.blit(label, (slot_rect.x + 8, slot_rect.y + 4))

            # Current armor name
            armor_name = self.current_armor[i].get("name", "—")
            armor_text = self.font_sm.render(armor_name if armor_name else "—", True, (200, 200, 220))
            surf.blit(armor_text, (slot_rect.x + 120, slot_rect.y + 4))
            if _needs_attunement(self.current_armor[i]):
                _draw_attune_toggle(surf, self.font_sm, _attune_rect(slot_rect),
                                    bool(self.current_armor[i].get("attuned")))

        warn = _attune_warning(self.current_armor, self.other_attuned)
        if warn:
            w = self.font_sm.render(warn, True, (230, 170, 90))
            surf.blit(w, (self.rect.x + self.PAD, self._slot_rect(5).bottom + 10))


class WeaponsDialog:
    """Dialog for managing a variable-length weapon / "Attack N" list.

    By convention index 0 = Main Hand, 1 = Off Hand, 2 = Ranged (labelled as hints on
    the first three rows for PC clarity); rows 4+ are extra attacks a monster's
    multiattack recipe can reference. Rows can be added (＋ Add Attack) and removed (✕).
    On save the caller drops trailing empties and the engine pads back to >=3."""
    DLG_W = 560
    PAD = 15
    ITEM_H = 32
    ROW_GAP = 5
    BTN_H = 28

    C_BG = (35, 35, 50)
    C_BORDER = (120, 120, 160)
    C_LABEL = (180, 180, 200)
    C_SLOT_BG = (25, 25, 40)
    C_SLOT_BORDER = (80, 80, 120)
    C_BUTTON = (70, 70, 100)
    C_BUTTON_H = (90, 90, 130)
    C_REMOVE = (150, 70, 70)
    C_REMOVE_H = (190, 90, 90)
    C_ADD = (70, 120, 90)
    C_ADD_H = (90, 150, 110)

    # First three rows carry the PC main/off/ranged convention as a hint.
    SLOT_HINTS = ["Main Hand", "Off Hand", "Ranged"]

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.active = False
        self.rect = None
        self.agent_idx = -1
        self.agent_name = ""
        self.current_weapons = [{"name": ""}, {"name": ""}, {"name": ""}]  # >=3 slots
        self.callback = None
        self._hover_slot = -1
        self.weapon_selection_dialog = None
        self.other_attuned = 0       # E4: attuned elsewhere on the creature (D5 warning)

    def _row_label(self, i: int) -> str:
        base = f"Attack {i + 1}"
        if i < len(self.SLOT_HINTS):
            return f"{base} ({self.SLOT_HINTS[i]})"
        return base

    def _recompute_rect(self, screen):
        # Height grows with the row count + header + add button.
        n = len(self.current_weapons)
        body = 45 + n * (self.ITEM_H + self.ROW_GAP) + self.BTN_H + self.PAD * 2
        h = max(body, 160)
        sw, sh = screen.get_size()
        self.rect = pygame.Rect((sw - self.DLG_W) // 2, max(20, (sh - h) // 2), self.DLG_W, h)

    def open(self, screen, agent_idx: int, agent_name: str, weapon_array, weapon_selection_dialog, callback, combat_engine=None, battle_map=None,
             other_attuned: int = 0):
        self.other_attuned = other_attuned   # attuned items/armor, for the D5 warning (E4)
        self.active = True
        self.agent_idx = agent_idx
        self.agent_name = agent_name
        self.callback = callback
        self.weapon_selection_dialog = weapon_selection_dialog
        # Store full weapon dicts (including mastery, bonus_hit, conditions, etc.)
        # so that weapon properties survive the dialog round-trip.
        from helpers import _weapon_to_dict
        self.current_weapons = [_weapon_to_dict(w) for w in weapon_array]
        while len(self.current_weapons) < 3:
            self.current_weapons.append({"name": ""})
        self._recompute_rect(screen)

    def dismiss(self):
        self.active = False
        if self.callback:
            self.callback()

    def _slot_rect(self, slot_idx: int) -> pygame.Rect:
        # Name area: leaves room on the right for the [off] toggle + [✕] remove button.
        y = self.rect.y + 45 + slot_idx * (self.ITEM_H + self.ROW_GAP)
        return pygame.Rect(self.rect.x + self.PAD, y, self.DLG_W - self.PAD * 2 - 120, self.ITEM_H)

    def _offhand_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(sr.right + 6, sr.y, 78, self.ITEM_H)

    def _remove_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(self.rect.right - self.PAD - 28, sr.y, 28, self.ITEM_H)

    def _is_thrown(self, slot_idx: int) -> bool:
        """Only a Thrown weapon is carried as a bundle — each throw spends one and leaves it lying
        on the ground — so only it needs a count (5 javelins, 20 darts)."""
        return bool(self.current_weapons[slot_idx].get("thrown", False))

    def _qty(self, slot_idx: int) -> int:
        # weapons.json authors no quantity, and a weapon in hand is one weapon: never 0.
        return max(1, int(self.current_weapons[slot_idx].get("quantity", 1) or 1))

    def _qty_rects(self, slot_idx: int):
        """(minus, plus) steppers, tucked into the right end of the name area."""
        sr = self._slot_rect(slot_idx)
        y = sr.y + 4
        h = self.ITEM_H - 8
        return (pygame.Rect(sr.right - 82, y, 20, h),
                pygame.Rect(sr.right - 28, y, 20, h))

    def _attune_rect(self, slot_idx: int) -> pygame.Rect:
        # Left of the quantity steppers when a thrown weapon has both.
        return _attune_rect(self._slot_rect(slot_idx), 90 if self._is_thrown(slot_idx) else 4)

    def _add_rect(self) -> pygame.Rect:
        n = len(self.current_weapons)
        y = self.rect.y + 45 + n * (self.ITEM_H + self.ROW_GAP)
        return pygame.Rect(self.rect.x + self.PAD, y, 140, self.BTN_H)

    def handle(self, event, screen) -> bool:
        if not self.active or not self.rect:
            return False

        if event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
            self.dismiss()
            return True

        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            # If weapon selection dialog is open, let it handle the event
            if self.weapon_selection_dialog.visible:
                return False

            if self.rect.collidepoint(*event.pos):
                # Check close button
                close_rect = pygame.Rect(self.rect.right - 30, self.rect.y + 10, 20, 20)
                if close_rect.collidepoint(*event.pos):
                    self.dismiss()
                    return True

                # Add-attack button
                if self._add_rect().collidepoint(*event.pos):
                    self.current_weapons.append({"name": ""})
                    self._recompute_rect(screen)
                    return True

                # Per-row controls
                for i in range(len(self.current_weapons)):
                    # Remove button
                    if self._remove_rect(i).collidepoint(*event.pos):
                        del self.current_weapons[i]
                        while len(self.current_weapons) < 3:
                            self.current_weapons.append({"name": ""})
                        self._recompute_rect(screen)
                        return True
                    # Off-hand toggle (not meaningful for the ranged hint row, but allowed)
                    if self._offhand_rect(i).collidepoint(*event.pos):
                        cur = bool(self.current_weapons[i].get("off_hand", False))
                        self.current_weapons[i]["off_hand"] = not cur
                        return True
                    # Attuned toggle (E4), inside the name area like the steppers below.
                    if (_needs_attunement(self.current_weapons[i])
                            and self._attune_rect(i).collidepoint(*event.pos)):
                        d = self.current_weapons[i]
                        d["attuned"] = not d.get("attuned", False)
                        return True
                    # Quantity steppers for a thrown weapon (a bundle of javelins/darts). Checked
                    # BEFORE the name area they sit inside, or the click would open the picker.
                    if self._is_thrown(i):
                        minus_r, plus_r = self._qty_rects(i)
                        if minus_r.collidepoint(*event.pos):
                            self.current_weapons[i]["quantity"] = max(1, self._qty(i) - 1)
                            return True
                        if plus_r.collidepoint(*event.pos):
                            self.current_weapons[i]["quantity"] = min(99, self._qty(i) + 1)
                            return True
                    # Name area → weapon selection
                    if self._slot_rect(i).collidepoint(*event.pos):
                        if i == 1 and self.current_weapons[0].get("two_handed", False):
                            # Off-hand disabled when main hand is two-handed
                            return True

                        def _on_weapon_selected(weapon_dict, slot_idx=i):
                            self.current_weapons[slot_idx] = weapon_dict

                        self.weapon_selection_dialog.show(_on_weapon_selected)
                        return True
            else:
                self.dismiss()
            return True

        if event.type == pygame.MOUSEMOTION and self.active:
            self._hover_slot = -1
            for i in range(len(self.current_weapons)):
                if self._slot_rect(i).collidepoint(*event.pos):
                    if i == 1 and self.current_weapons[0].get("two_handed", False):
                        continue
                    self._hover_slot = i
                    break

        return False

    def draw(self, surf: pygame.Surface):
        if not self.active or not self.rect:
            return

        pygame.draw.rect(surf, self.C_BG, self.rect, border_radius=8)
        pygame.draw.rect(surf, self.C_BORDER, self.rect, 2, border_radius=8)

        # Title
        title = self.font_md.render(f"Weapons - {self.agent_name}", True, self.C_LABEL)
        title_rect = title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 10)
        surf.blit(title, title_rect)

        # Close button
        close_rect = pygame.Rect(self.rect.right - 30, self.rect.y + 10, 20, 20)
        pygame.draw.rect(surf, self.C_BUTTON, close_rect)
        close_text = self.font_sm.render("✕", True, (220, 220, 220))
        surf.blit(close_text, close_text.get_rect(center=close_rect.center))

        # Rows
        for i in range(len(self.current_weapons)):
            slot_rect = self._slot_rect(i)

            # If this is the off-hand row and main hand is two-handed, disable it
            disabled = (i == 1 and self.current_weapons[0].get("two_handed", False))

            if disabled:
                color = (45, 45, 60)  # Dimmed
                border_color = (60, 60, 80)
            else:
                color = self.C_BUTTON_H if i == self._hover_slot else self.C_SLOT_BG
                border_color = self.C_SLOT_BORDER

            pygame.draw.rect(surf, color, slot_rect, border_radius=4)
            pygame.draw.rect(surf, border_color, slot_rect, 1, border_radius=4)

            # Row label
            label = self.font_sm.render(f"{self._row_label(i)}:", True, self.C_LABEL)
            surf.blit(label, (slot_rect.x + 8, slot_rect.y + 4))

            # Current weapon name
            weapon_name = self.current_weapons[i].get("name", "")
            weapon_text = self.font_sm.render(weapon_name if weapon_name else "—", True, (200, 200, 220))
            surf.blit(weapon_text, (slot_rect.x + 160, slot_rect.y + 4))

            # Quantity stepper — thrown weapons only (how many javelins are in the bundle).
            if self._is_thrown(i) and not disabled:
                minus_r, plus_r = self._qty_rects(i)
                for r, glyph in ((minus_r, "−"), (plus_r, "+")):
                    pygame.draw.rect(surf, self.C_BUTTON, r, border_radius=3)
                    pygame.draw.rect(surf, self.C_SLOT_BORDER, r, 1, border_radius=3)
                    g = self.font_sm.render(glyph, True, (220, 220, 235))
                    surf.blit(g, g.get_rect(center=r.center))
                qty = self.font_sm.render(f"x{self._qty(i)}", True, (230, 210, 150))
                surf.blit(qty, qty.get_rect(center=((minus_r.right + plus_r.x) // 2,
                                                    minus_r.centery)))

            if _needs_attunement(self.current_weapons[i]) and not disabled:
                _draw_attune_toggle(surf, self.font_sm, self._attune_rect(i),
                                    bool(self.current_weapons[i].get("attuned")))

            # Off-hand toggle
            off_rect = self._offhand_rect(i)
            is_off = bool(self.current_weapons[i].get("off_hand", False))
            pygame.draw.rect(surf, (60, 90, 60) if is_off else (50, 50, 65), off_rect, border_radius=4)
            pygame.draw.rect(surf, self.C_SLOT_BORDER, off_rect, 1, border_radius=4)
            off_txt = self.font_sm.render("off ✓" if is_off else "off", True,
                                          (200, 220, 200) if is_off else (150, 150, 170))
            surf.blit(off_txt, off_txt.get_rect(center=off_rect.center))

            # Remove button
            rm_rect = self._remove_rect(i)
            pygame.draw.rect(surf, self.C_REMOVE, rm_rect, border_radius=4)
            rm_txt = self.font_sm.render("✕", True, (230, 220, 220))
            surf.blit(rm_txt, rm_txt.get_rect(center=rm_rect.center))

        # Add-attack button
        add_rect = self._add_rect()
        pygame.draw.rect(surf, self.C_ADD, add_rect, border_radius=4)
        add_txt = self.font_sm.render("＋ Add Attack", True, (220, 240, 220))
        surf.blit(add_txt, add_txt.get_rect(center=add_rect.center))

        warn = _attune_warning(self.current_weapons, self.other_attuned)
        if warn:
            w = self.font_sm.render(warn, True, (230, 170, 90))
            surf.blit(w, w.get_rect(x=add_rect.right + 12, centery=add_rect.centery))


class ItemSelectionDialog:
    """Modal dialog for selecting a consumable from items.json."""
    ITEM_H = 24
    PAD = 12
    SEARCH_H = 32

    def __init__(self, items: list, font_sm=None, font_md=None):
        self.all_items = items
        self.filtered_items = items
        self.font_sm = font_sm
        self.font_md = font_md
        self.visible = False
        self.rect = None
        self.scroll_y = 0
        self._hover_idx = -1
        self.selected_callback = None
        self.search_text = ""
        self._search_caret = None
        self._frames_since_show = 0
        # finish(record, done): a chance to complete a pick before it is delivered — a blank
        # Spell Scroll asks for its spell and DC (SPELL_SCROLLS_PLAN.md SS2). None ⇒ deliver as is.
        self.finish = None

    def _deliver(self, item):
        if not self.selected_callback:
            return
        if self.finish is not None:
            self.finish(item, self.selected_callback)
        else:
            self.selected_callback(item)

    def show(self, callback):
        self.visible = True
        self.selected_callback = callback
        self.scroll_y = 0
        self._hover_idx = -1
        self.search_text = ""
        self._search_caret = None
        self._frames_since_show = 0
        self.filtered_items = self.all_items[:]
        screen_w, screen_h = pygame.display.get_surface().get_size()
        dlg_w = 460
        dlg_h = 500
        self.rect = pygame.Rect((screen_w - dlg_w) // 2, (screen_h - dlg_h) // 2, dlg_w, dlg_h)

    def dismiss(self):
        self.visible = False

    def _update_filtered_items(self):
        search_lower = self.search_text.lower()
        self.filtered_items = [i for i in self.all_items if search_lower in i.get("name", "").lower()]
        self.scroll_y = 0
        self._hover_idx = -1

    @staticmethod
    def _row_text(item: dict) -> str:
        """'Potion of Healing  (2d4+2)', 'Acid  (2d6 Acid)', 'Net  (Restrained)' — whatever the
        DM is actually picking the item by."""
        name = item.get("name", "Unknown")
        if _is_enspelled(item):
            from helpers import item_dict_summary
            att = " · attunement" if item.get("requires_attunement") else ""
            return f"{name}   ({'; '.join(item_dict_summary(item))}){att}"
        if item.get("type") == "Thrown":
            dmg = item.get("damage_type") or {}
            n, d = dmg.get("num_dice", 0), dmg.get("die_size", 0)
            bits = [f"{n}d{d} {dmg.get('type', '')}".strip()] if n else []
            if item.get("condition_applied"):
                bits.append(item["condition_applied"])
            return f"{name}   ({', '.join(bits)})" if bits else name
        h = item.get("healing_type") or {}
        n, d, b = h.get("num_dice", 0), h.get("die_size", 0), h.get("bonus", 0)
        dice = f"{n}d{d}+{b}" if n else ""
        return f"{name}   ({dice})" if dice else name

    def handle(self, event) -> bool:
        if not self.visible or not self.rect:
            return False

        if event.type == pygame.MOUSEBUTTONDOWN and self._frames_since_show == 0:
            self._frames_since_show += 1
            return True

        if event.type == pygame.KEYDOWN:
            if event.key == pygame.K_ESCAPE:
                self.dismiss()
                return True
            elif event.key == pygame.K_RETURN:
                if len(self.filtered_items) == 1:
                    self._deliver(self.filtered_items[0])
                    self.dismiss()
                    return True
            else:
                before = self.search_text
                self.search_text, self._search_caret, used = edit_line(
                    self.search_text, self._search_caret, event)
                if used:
                    if self.search_text != before:
                        self._update_filtered_items()
                    return True
        elif event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            if self.rect.collidepoint(*event.pos):
                search_y = self.rect.y + 35
                search_box_rect = pygame.Rect(self.rect.x + self.PAD, search_y,
                                              self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
                if search_box_rect.collidepoint(*event.pos):
                    return True

                list_y = search_y + self.SEARCH_H
                list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
                for i, item in enumerate(self.filtered_items):
                    item_y = list_y + i * self.ITEM_H - self.scroll_y
                    if list_y <= item_y < list_y + list_h:
                        item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                                self.rect.w - self.PAD * 2, self.ITEM_H)
                        if item_rect.collidepoint(*event.pos):
                            self._deliver(item)
                            self.dismiss()
                            return True
            else:
                self.dismiss()
            return True
        elif event.type == pygame.MOUSEMOTION and self.visible:
            search_y = self.rect.y + 35
            list_y = search_y + self.SEARCH_H
            list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
            self._hover_idx = -1
            for i, item in enumerate(self.filtered_items):
                item_y = list_y + i * self.ITEM_H - self.scroll_y
                if list_y <= item_y < list_y + list_h:
                    item_rect = pygame.Rect(self.rect.x + self.PAD, item_y,
                                            self.rect.w - self.PAD * 2, self.ITEM_H)
                    if item_rect.collidepoint(*event.pos):
                        self._hover_idx = i
                        break
        elif event.type == pygame.MOUSEWHEEL and self.visible and self.rect.collidepoint(*pygame.mouse.get_pos()):
            self.scroll_y = max(0, self.scroll_y - event.y * 30)
            max_scroll = max(0, len(self.filtered_items) * self.ITEM_H - (self.rect.h - self.SEARCH_H - 20))
            self.scroll_y = min(self.scroll_y, max_scroll)
            return True

        return False

    def draw(self, surf: pygame.Surface):
        if not self.visible or not self.rect:
            return

        self._frames_since_show += 1

        overlay = pygame.Surface(surf.get_size(), pygame.SRCALPHA)
        overlay.fill((0, 0, 0, 128))
        surf.blit(overlay, (0, 0))

        pygame.draw.rect(surf, (50, 50, 60), self.rect, border_radius=8)
        pygame.draw.rect(surf, (150, 150, 200), self.rect, 2, border_radius=8)

        title = self.font_md.render("Select Item", True, (220, 220, 235))
        surf.blit(title, title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 8))

        search_y = self.rect.y + 35
        search_box = pygame.Rect(self.rect.x + self.PAD, search_y, self.rect.w - self.PAD * 2, self.SEARCH_H - 8)
        pygame.draw.rect(surf, (30, 30, 40), search_box)
        pygame.draw.rect(surf, (100, 100, 120), search_box, 1)
        _draw_search_text(surf, self.font_sm, search_box, self.search_text,
                          self._search_caret)

        list_y = search_y + self.SEARCH_H
        list_h = self.rect.h - (list_y - self.rect.y) - self.PAD
        pygame.draw.rect(surf, (30, 30, 40),
                         pygame.Rect(self.rect.x + self.PAD, list_y, self.rect.w - self.PAD * 2, list_h))

        for i, item in enumerate(self.filtered_items):
            item_y = list_y + i * self.ITEM_H - self.scroll_y
            if list_y <= item_y < list_y + list_h:
                item_rect = pygame.Rect(self.rect.x + self.PAD, item_y, self.rect.w - self.PAD * 2, self.ITEM_H)
                if i == self._hover_idx:
                    pygame.draw.rect(surf, (70, 70, 90), item_rect)
                text = self.font_sm.render(_fit_text(self.font_sm, self._row_text(item), item_rect.w - 8),
                                           True, (200, 200, 220))
                surf.blit(text, (item_rect.x + 4, item_rect.y + 2))


class ItemsDialog:
    """Dialog for managing an agent's inventory of carried consumables.

    One row per item stack: name, quantity with [−]/[+], and [✕] to drop the stack.
    ＋ Add Item opens the ItemSelectionDialog (items.json catalog). Adding an item the
    agent already carries bumps that stack's quantity rather than adding a second row —
    matching BattleMap::addItemToAgent. A row's [Bonus] opens an editor under the list for
    the item's passive spell attack / spell save DC bonuses (item_bonuses, RAVENLOFT M1)."""
    DLG_W = 616
    EDITOR_H = 74
    PAD = 15
    ITEM_H = 32
    ROW_GAP = 5
    BTN_H = 28

    C_BG = (35, 35, 50)
    C_BORDER = (120, 120, 160)
    C_LABEL = (180, 180, 200)
    C_SLOT_BG = (25, 25, 40)
    C_SLOT_BORDER = (80, 80, 120)
    C_BUTTON = (70, 70, 100)
    C_BUTTON_H = (90, 90, 130)
    C_REMOVE = (150, 70, 70)
    C_ADD = (70, 120, 90)

    def __init__(self, font_sm=None, font_md=None):
        self.font_sm = font_sm
        self.font_md = font_md
        self.active = False
        self.rect = None
        self.agent_idx = -1
        self.agent_name = ""
        self.current_items = []   # list of item dicts (items.json shape + quantity)
        self.callback = None
        self._hover_slot = -1
        self.item_selection_dialog = None
        self.other_attuned = 0       # E4: attuned elsewhere on the creature (D5 warning)
        self._bonus_row = -1         # row whose bonus editor is open; -1 = none
        self._bonus_steppers = {}    # item_bonuses key → IntStepper

    def _recompute_rect(self, screen):
        n = max(1, len(self.current_items))
        body = 45 + n * (self.ITEM_H + self.ROW_GAP) + self.BTN_H + self.PAD * 2
        if self._bonus_row >= 0:
            body += self.EDITOR_H
        h = max(body, 160)
        sw, sh = screen.get_size()
        self.rect = pygame.Rect((sw - self.DLG_W) // 2, max(20, (sh - h) // 2), self.DLG_W, h)

    def open(self, screen, agent_idx: int, agent_name: str, item_array, item_selection_dialog, callback,
             other_attuned: int = 0):
        from helpers import _item_to_dict
        self.other_attuned = other_attuned   # attuned weapons/armor, for the D5 warning (E4)
        self.active = True
        self.agent_idx = agent_idx
        self.agent_name = agent_name
        self.callback = callback
        self.item_selection_dialog = item_selection_dialog
        self.current_items = [_item_to_dict(i) for i in item_array]
        self._hover_slot = -1
        self._bonus_row = -1
        self._bonus_steppers = {}
        self._recompute_rect(screen)

    def dismiss(self):
        self.active = False
        self._bonus_row = -1
        if self.callback:
            self.callback()

    def _slot_rect(self, slot_idx: int) -> pygame.Rect:
        y = self.rect.y + 45 + slot_idx * (self.ITEM_H + self.ROW_GAP)
        return pygame.Rect(self.rect.x + self.PAD, y, self.DLG_W - self.PAD * 2 - 206, self.ITEM_H)

    def _bonus_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(sr.right + 6, sr.y, 50, self.ITEM_H)

    def _minus_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(sr.right + 62, sr.y, 28, self.ITEM_H)

    def _plus_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(sr.right + 132, sr.y, 28, self.ITEM_H)

    def _qty_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(sr.right + 92, sr.y, 38, self.ITEM_H)

    # ── Bonus editor (spell attack / spell save DC) ──────────────────────────
    _BONUS_FIELDS = (("spell_attack", "+Spell Atk"), ("spell_dc", "+Spell DC"))

    def _editor_rect(self) -> pygame.Rect:
        a = self._add_rect()
        return pygame.Rect(self.rect.x + self.PAD, a.bottom + 10,
                           self.DLG_W - self.PAD * 2, self.EDITOR_H - 14)

    def _editor_done_rect(self) -> pygame.Rect:
        er = self._editor_rect()
        return pygame.Rect(er.right - 70, er.bottom - 34, 60, 26)

    def _open_bonus_editor(self, row: int, screen):
        self._bonus_row = row
        self._recompute_rect(screen)
        er = self._editor_rect()
        ib = self.current_items[row].get("item_bonuses") or {}
        self._bonus_steppers = {}
        x = er.x + 8
        for key, label in self._BONUS_FIELDS:
            x += self.font_sm.size(label)[0] + 8
            self._bonus_steppers[key] = IntStepper(pygame.Rect(x, er.bottom - 34, 110, 26),
                                                   int(ib.get(key, 0) or 0), 0, 10, self.font_md)
            x += 110 + 24

    def _close_bonus_editor(self, screen):
        self._bonus_row = -1
        self._bonus_steppers = {}
        self._recompute_rect(screen)

    def _sync_bonuses(self):
        """Write the editor's steppers into the open row's item_bonuses (zeros dropped)."""
        if not (0 <= self._bonus_row < len(self.current_items)):
            return
        row = self.current_items[self._bonus_row]
        ib = dict(row.get("item_bonuses") or {})
        for key, st in self._bonus_steppers.items():
            if st.value:
                ib[key] = st.value
            else:
                ib.pop(key, None)
        if ib:
            row["item_bonuses"] = ib
        else:
            row.pop("item_bonuses", None)

    def _remove_rect(self, slot_idx: int) -> pygame.Rect:
        sr = self._slot_rect(slot_idx)
        return pygame.Rect(self.rect.right - self.PAD - 28, sr.y, 28, self.ITEM_H)

    def _add_rect(self) -> pygame.Rect:
        n = max(1, len(self.current_items))
        y = self.rect.y + 45 + n * (self.ITEM_H + self.ROW_GAP)
        return pygame.Rect(self.rect.x + self.PAD, y, 140, self.BTN_H)

    def handle(self, event, screen) -> bool:
        if not self.active or not self.rect:
            return False

        # The bonus editor's steppers take typing and their own clicks first.
        if self._bonus_row >= 0 and event.type in (pygame.KEYDOWN, pygame.MOUSEBUTTONDOWN):
            typing = any(st._active for st in self._bonus_steppers.values())
            for st in self._bonus_steppers.values():
                st.handle(event)
            self._sync_bonuses()
            if event.type == pygame.KEYDOWN and typing:
                return True

        if event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
            self.dismiss()
            return True

        if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
            # The catalog picker is modal on top of us — let it have the click.
            if self.item_selection_dialog and self.item_selection_dialog.visible:
                return False

            if self.rect.collidepoint(*event.pos):
                close_rect = pygame.Rect(self.rect.right - 30, self.rect.y + 10, 20, 20)
                if close_rect.collidepoint(*event.pos):
                    self.dismiss()
                    return True

                if self._bonus_row >= 0:
                    if self._editor_done_rect().collidepoint(*event.pos):
                        self._close_bonus_editor(screen)
                        return True
                    if any(st.rect.collidepoint(*event.pos) for st in self._bonus_steppers.values()):
                        return True

                if self._add_rect().collidepoint(*event.pos):
                    def _on_item_selected(item_dict):
                        # An enspelled item never stacks: its uses and attunement are its own (D0).
                        for row in ([] if _is_enspelled(item_dict) else self.current_items):
                            if row.get("name") == item_dict.get("name"):
                                row["quantity"] = int(row.get("quantity", 1)) + 1
                                return
                        new_row = dict(item_dict)
                        new_row["quantity"] = int(new_row.get("quantity", 1))
                        self.current_items.append(new_row)
                        self._recompute_rect(screen)
                    self.item_selection_dialog.show(_on_item_selected)
                    return True

                for i in range(len(self.current_items)):
                    if (_needs_attunement(self.current_items[i])
                            and _attune_rect(self._slot_rect(i)).collidepoint(*event.pos)):
                        d = self.current_items[i]
                        d["attuned"] = not d.get("attuned", False)
                        return True
                    if self._bonus_rect(i).collidepoint(*event.pos):
                        if self._bonus_row == i:
                            self._close_bonus_editor(screen)
                        else:
                            self._open_bonus_editor(i, screen)
                        return True
                    if self._remove_rect(i).collidepoint(*event.pos):
                        del self.current_items[i]
                        self._bonus_row = -1
                        self._bonus_steppers = {}
                        self._recompute_rect(screen)
                        return True
                    if self._minus_rect(i).collidepoint(*event.pos):
                        q = int(self.current_items[i].get("quantity", 1)) - 1
                        if q <= 0:
                            del self.current_items[i]
                            self._bonus_row = -1
                            self._bonus_steppers = {}
                            self._recompute_rect(screen)
                        else:
                            self.current_items[i]["quantity"] = q
                        return True
                    if self._plus_rect(i).collidepoint(*event.pos):
                        self.current_items[i]["quantity"] = int(self.current_items[i].get("quantity", 1)) + 1
                        return True
            else:
                self.dismiss()
            return True

        if event.type == pygame.MOUSEMOTION and self.active:
            self._hover_slot = -1
            for i in range(len(self.current_items)):
                if self._slot_rect(i).collidepoint(*event.pos):
                    self._hover_slot = i
                    break

        return False

    def draw(self, surf: pygame.Surface):
        if not self.active or not self.rect:
            return

        pygame.draw.rect(surf, self.C_BG, self.rect, border_radius=8)
        pygame.draw.rect(surf, self.C_BORDER, self.rect, 2, border_radius=8)

        title = self.font_md.render(f"Items - {self.agent_name}", True, self.C_LABEL)
        surf.blit(title, title.get_rect(x=self.rect.x + self.PAD, y=self.rect.y + 10))

        close_rect = pygame.Rect(self.rect.right - 30, self.rect.y + 10, 20, 20)
        pygame.draw.rect(surf, self.C_BUTTON, close_rect)
        close_text = self.font_sm.render("✕", True, (220, 220, 220))
        surf.blit(close_text, close_text.get_rect(center=close_rect.center))

        if not self.current_items:
            empty_rect = self._slot_rect(0)
            pygame.draw.rect(surf, self.C_SLOT_BG, empty_rect, border_radius=4)
            pygame.draw.rect(surf, self.C_SLOT_BORDER, empty_rect, 1, border_radius=4)
            txt = self.font_sm.render("(no items carried)", True, (140, 140, 160))
            surf.blit(txt, (empty_rect.x + 8, empty_rect.y + 6))

        for i, item in enumerate(self.current_items):
            slot_rect = self._slot_rect(i)
            color = self.C_BUTTON_H if i == self._hover_slot else self.C_SLOT_BG
            pygame.draw.rect(surf, color, slot_rect, border_radius=4)
            pygame.draw.rect(surf, self.C_SLOT_BORDER, slot_rect, 1, border_radius=4)

            text_w = slot_rect.w - 16
            if _is_enspelled(item):
                # Item info shows its spells and what is left of them (E4).
                from helpers import item_dict_summary
                label = f"{item.get('name', '—')} · " + "; ".join(item_dict_summary(item))
                if _needs_attunement(item):
                    text_w -= 90
                    _draw_attune_toggle(surf, self.font_sm, _attune_rect(slot_rect),
                                        bool(item.get("attuned")))
            else:
                h = item.get("healing_type") or {}
                dice = f"{h.get('num_dice', 0)}d{h.get('die_size', 0)}+{h.get('bonus', 0)}"
                label = f"{item.get('name', '—')}   ({dice})"
            surf.blit(self.font_sm.render(_fit_text(self.font_sm, label, text_w), True, (200, 200, 220)),
                      (slot_rect.x + 8, slot_rect.y + 6))

            br = self._bonus_rect(i)
            has_b = bool(item.get("item_bonuses")) or i == self._bonus_row
            pygame.draw.rect(surf, (90, 110, 150) if has_b else self.C_BUTTON, br, border_radius=4)
            g = self.font_sm.render("Bonus", True, (230, 230, 230))
            surf.blit(g, g.get_rect(center=br.center))

            for rect, glyph, col in ((self._minus_rect(i), "−", self.C_BUTTON),
                                     (self._plus_rect(i),  "＋", self.C_BUTTON),
                                     (self._remove_rect(i), "✕", self.C_REMOVE)):
                pygame.draw.rect(surf, col, rect, border_radius=4)
                g = self.font_sm.render(glyph, True, (230, 230, 230))
                surf.blit(g, g.get_rect(center=rect.center))

            qty_rect = self._qty_rect(i)
            q = self.font_md.render(f"x{int(item.get('quantity', 1))}", True, (230, 230, 240))
            surf.blit(q, q.get_rect(center=qty_rect.center))

        add_rect = self._add_rect()
        pygame.draw.rect(surf, self.C_ADD, add_rect, border_radius=4)
        add_txt = self.font_sm.render("＋ Add Item", True, (220, 240, 220))
        surf.blit(add_txt, add_txt.get_rect(center=add_rect.center))

        if 0 <= self._bonus_row < len(self.current_items):
            er = self._editor_rect()
            pygame.draw.rect(surf, self.C_SLOT_BG, er, border_radius=4)
            pygame.draw.rect(surf, self.C_SLOT_BORDER, er, 1, border_radius=4)
            name = self.current_items[self._bonus_row].get("name", "—")
            hdr = f"{name}: bonuses while carried (and attuned, if it needs it)"
            surf.blit(self.font_sm.render(_fit_text(self.font_sm, hdr, er.w - 16), True, self.C_LABEL),
                      (er.x + 8, er.y + 4))
            for key, label in self._BONUS_FIELDS:
                st = self._bonus_steppers[key]
                lt = self.font_sm.render(label, True, self.C_LABEL)
                surf.blit(lt, lt.get_rect(right=st.rect.x - 6, centery=st.rect.centery))
                st.draw(surf)
            dr = self._editor_done_rect()
            pygame.draw.rect(surf, self.C_ADD, dr, border_radius=4)
            dt = self.font_sm.render("Done", True, (220, 240, 220))
            surf.blit(dt, dt.get_rect(center=dr.center))

        warn = _attune_warning(self.current_items, self.other_attuned)
        if warn:
            w = self.font_sm.render(warn, True, (230, 170, 90))
            surf.blit(w, w.get_rect(x=add_rect.right + 12, centery=add_rect.centery))

        # Hovering an enspelled row lists all its spells — the row itself is cut to fit (E4).
        if 0 <= self._hover_slot < len(self.current_items) and _is_enspelled(
                self.current_items[self._hover_slot]):
            from helpers import item_dict_summary
            lines = item_dict_summary(self.current_items[self._hover_slot])
            sr = self._slot_rect(self._hover_slot)
            line_h = self.font_sm.get_linesize()
            box = pygame.Rect(sr.x + 20, sr.bottom + 2,
                              max(self.font_sm.size(l)[0] for l in lines) + 16,
                              len(lines) * line_h + 10)
            pygame.draw.rect(surf, (20, 20, 30), box, border_radius=4)
            pygame.draw.rect(surf, self.C_BORDER, box, 1, border_radius=4)
            for k, line in enumerate(lines):
                surf.blit(self.font_sm.render(line, True, (210, 210, 230)),
                          (box.x + 8, box.y + 5 + k * line_h))
