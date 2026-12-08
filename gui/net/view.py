"""``GameView`` — the per-viewer read projection (MULTIPLAYER_PLAN.md M3, seam S1).

One pure function, ``build_view(app, viewer, seq=0) -> dict``: everything a single
viewer is allowed to know about the session right now, and nothing else. It is the only
thing a remote client is ever sent, so it is also the whole security model of a spectator
client — which is why ``tests/test_gameview.py`` asserts against the *serialized bytes*
rather than against fields.

**Two filters, kept apart.** The Identity section is emphatic that entitlement and
visibility are different questions and that smearing them together is the most likely way
this module leaks state:

  · **entitlement** — may this principal know a thing *if* they could perceive it at all?
    Answered by ``SessionRoster.authorize()`` and nowhere else (NN6). This module never
    reads ``Role``, never compares a principal id to ``"dm"``, and never re-derives
    ownership; it asks.
  · **visibility** — can they perceive it? That is game state, it changes every turn, and
    it is read from the same predicates the DM's own screen draws with.

Both must pass. Neither substitutes for the other: a player is entitled to a party
member's vitals and still learns nothing about an ally standing in an unexplored room.

**Omit, never send-and-hide** (wire ground rule 3). A field the viewer may not see is
absent from the dict. There is no ``"visible": false``, because a client that reads its
own network traffic must learn nothing that its screen does not already show.

**Live indices** (wire ground rule 5). Agent indices here are live ``BattleMap`` indices
and are meaningful only at the ``seq`` that carried them. D-M3-4: this is why the
projection is written out rather than lifted from ``App._save_agents`` — the save drops
summons and tombstoned agents and renumbers the survivors, so its numbering addresses a
different creature than the map does the moment a summon is out.

**Why this module imports the extension when ``roster.py`` refuses to.** The roster is
pure policy and stays importable with no pygame and no C++ so the net thread and the M0
tests can hold it. A projection of a live ``App`` has no such option: its subject *is* the
``BattleMap``. Like every other reader of the map it must run on the pygame thread (NN1).
"""

from __future__ import annotations

import os

import rpg_battle_map as rpg

from helpers import (door_touch_cells, edge_key, item_spells_summary, is_scroll, scroll_line,
                     can_read_scroll)

from net import events as net_events, mapimg
from net.roster import (Action, PC_FACTION, PROTOCOL_VERSION, Principal,
                        PromptTarget, TokenTarget)

# D-M4-2's frozen cadence: at most one push per viewer per 250 ms, always one at a turn
# boundary. It lives here rather than with the transport because it is a property of what
# a `view` COSTS — a full snapshot carries the party's mask — and it therefore binds even
# a transport that has not been written yet. `mapimg.IMAGE_LAG_S` is the other half: the
# view goes out at this rate, and the picture it names re-keys at that one.
PUSH_INTERVAL_MS = 250

# ── What counts as a "condition" on the wire ────────────────────────────────
# `Agent::Conditions` carries ~180 fields, most of them per-turn bookkeeping for one
# class feature ("horde_breaker_used", "piercer_reroll_used_this_turn"). A client renders
# *statuses*, so this is the curated set: the SRD conditions plus the handful of states a
# token visibly is in. Anything not named here stays off the wire — a shorter list is a
# smaller leak, and a flag nobody draws is a flag nobody needs.
_WIRE_CONDITIONS = (
    "blinded", "charmed", "deafened", "frightened", "grappled", "incapacitated",
    "invisible", "paralyzed", "petrified", "poisoned", "prone", "restrained",
    "stunned", "unconscious", "dead", "stabilized", "hidden", "burning", "netted",
    "forcecaged", "gaseous_form", "raging", "concentrating", "dashing", "dodging",
    "disengaging",
)


def build_view(app, viewer: Principal, seq: int = 0) -> dict:
    """Project the live session as ``viewer`` is entitled and able to see it.

    ``seq`` is supplied by the caller and defaults to 0 (D-M3-1). ``EventStream`` is seam
    S3 and does not exist yet; when it lands, M4 passes its cursor through. M3 inventing a
    counter here would have created a one-field ``EventStream`` that S3 then had to
    dislodge, and ``Prompt.to_wire(seq=0)`` had already set the precedent.

    Raises ``PermissionError`` if ``viewer`` may not receive a view at all. That is a bug
    rather than a flow: the transport's middleware authorizes before it ever calls here,
    and a seated player who owns no tokens is a spectator, who passes.
    """
    roster = app.roster
    if not roster.authorize(viewer, Action.VIEW_SESSION):
        raise PermissionError("viewer is not seated")

    # The DM channel *is* the "see everything" entitlement, so it is asked for through the
    # chokepoint instead of read off `viewer.role` — A8: `Role` is read inside authorize()
    # and nowhere else, this module included.
    is_dm = roster.authorize(viewer, Action.VIEW_DM_CHANNEL)

    if not is_dm and players_held(app):
        return _hold_view(app, viewer, seq)

    bm = app.bm
    # The PARTY's gate, not the DM screen's (D-M7-1). `_fog_active()` also drops while a
    # terrain or lighting editor is open, so the DM can see the map they are editing, and
    # a view built on it carried the whole map to every player for as long as the editor
    # stayed open. With fog switched off the DM's screen draws everything, and so may this.
    fog_on = bool(app._party_fog_active())
    hide_map = fog_on and not is_dm
    explored = {(c.col, c.row) for c in bm.explored_cells()}

    agents, shown = _agents(app, roster, viewer, is_dm)
    # The DM's "Players see: map only" switch, for a table playing with miniatures: a
    # player's screen is the page, the fog and the terrain, and nothing that moves.
    bare = map_only(app, is_dm)

    view = {
        "v":       PROTOCOL_VERSION,
        "t":       "view",
        "seq":     int(seq),
        "you":     _you(app, roster, viewer, shown, bare),
        "map":     _map(app, _published_page(app, explored, fog_on), is_dm),
        "fog":     {"active": fog_on,
                    "explored_runs": explored_runs(explored)},
        "combat":  _combat(app, shown),
        "agents":  agents,
        "terrain": _terrain(app, is_dm, hide_map, explored),
        "lighting": _lighting(app, is_dm, hide_map, explored),
        "effects": _effects(app, is_dm, hide_map, explored, bare),
        "log":     [] if bare else list(app.combat_log_wire),
        # D-M7-4: the table's log, the same for every seat but the DM's lines, which are
        # omitted for anyone without the DM channel rather than sent and hidden.
        "session": [] if bare else _session(app, is_dm),
    }
    if bare:
        view["map_only"] = True
    return view


# DUNGEON_WIZARD_PLAN.md D6: while the DM builds a dungeon, a player sees this and no map.
HOLD_TEXT = "The DM is preparing the dungeon…"


def players_held(app) -> bool:
    """True while the New Dungeon wizard is open: the scene behind it is the DM's
    workbench (a sheet being cropped, a floor being aligned), not the table's map."""
    wizard = getattr(app, "dungeon_wizard", None)
    return bool(wizard is not None and wizard.visible)


def _hold_view(app, viewer: Principal, seq: int) -> dict:
    """A player's view while ``players_held``: the usual envelope with nothing in it, and
    ``hold`` for the client to say why. Built through the same fog-on, nothing-explored
    cuts as any view, so its shape is a view's; no image is named, and ``GET /map.png``
    refuses a player meanwhile (``MapImageCache.hold_players``)."""
    nothing: set = set()
    return {
        "v":       PROTOCOL_VERSION,
        "t":       "view",
        "seq":     int(seq),
        "you":     {"principal_id": viewer.id, "controls": [], "prompt_id": None},
        "map":     {"page": "", "cell_px": 1, "cols": 0, "rows": 0},
        "fog":     {"active": True, "explored_runs": []},
        "combat":  _combat(app, nothing),
        "agents":  [],
        "terrain": _terrain(app, False, True, nothing),
        "lighting": _lighting(app, False, True, nothing),
        "effects": _effects(app, False, True, nothing, True),
        "log":     [],
        "session": [],
        "hold":    HOLD_TEXT,
    }


def map_only(app, is_dm: bool) -> bool:
    """True when this viewer gets the bare map: the DM's switch is on and they are not the
    DM. Tokens, initiative, spell areas, logs and prompts are omitted, never sent and hidden."""
    return not is_dm and bool(getattr(app, "players_map_only", False))


def _session(app, is_dm: bool) -> list[dict]:
    log = getattr(app, "session_log", None)
    return log.tail(include_dm=is_dm) if log is not None else []


# ── Agents ──────────────────────────────────────────────────────────────────

def _agents(app, roster, viewer, is_dm: bool) -> tuple[list[dict], set[int]]:
    """The visible tokens, and the set of live indices they cover.

    The index set is returned because two other blocks have to agree with it exactly.
    Initiative is the one that matters: an order listing a creature that no token in
    ``agents`` accounts for announces an ambusher by arithmetic, which is the same leak
    the fog gate just prevented, arriving through a list of integers.

    Three gates, in the draw pass's own order:

      1. ``removed_from_play`` — a tombstoned summon is not rendered and not selectable.
      2. ``App._agent_fogged`` — D-M3-2's single home for the fog reveal rule, shared with
         ``_draw_agents``, ``_draw_agent_hover_name`` and NPC playback.
      3. ``App._npc_concealed_from_party`` — D-M3-3. An automated enemy that is Hidden, or
         Invisible with nothing in the party piercing it, is not drawn on the DM's screen
         either. The M3 filter table named only the fog gate; a view that applied only fog
         would paint, on a player's canvas, an ambusher the DM's console is deliberately
         withholding.

    A DM viewer skips gates 2 and 3: the DM sees the board.
    """
    out: list[dict] = []
    shown: set[int] = set()
    for i, pt in enumerate(bm_agents(app)):
        if not _drawn(app, i, pt, is_dm):
            continue
        out.append(_agent(app, roster, viewer, i, pt, is_dm))
        shown.add(i)
    return out, shown


def _drawn(app, idx: int, pt, is_dm: bool) -> bool:
    """The three gates above, in one place, because ``sight`` must apply exactly these."""
    if pt.removed_from_play:
        return False
    if map_only(app, is_dm) or (not is_dm and players_held(app)):
        return False
    return is_dm or not (app._agent_fogged(idx, pt, party=True)
                      or app._npc_concealed_from_party(idx, pt))


def sight(app, viewer: Principal) -> net_events.Sight:
    """What ``viewer`` can see right now, as the event filter needs it (M4b B-4).

    The same entitlement checks and the same ``_drawn`` gates ``build_view`` applies, so an
    event can never name a creature this viewer's own ``view`` leaves out. It walks the
    board without building agent records: the push cycle calls it only when a principal
    has new events to filter.

    Raises ``PermissionError`` for an unseated viewer, as ``build_view`` does.
    """
    roster = app.roster
    if not roster.authorize(viewer, Action.VIEW_SESSION):
        raise PermissionError("viewer is not seated")
    is_dm = roster.authorize(viewer, Action.VIEW_DM_CHANNEL)
    hide_map = bool(app._party_fog_active()) and not is_dm

    shown, party, sizes = set(), set(), {}
    for i, pt in enumerate(bm_agents(app)):
        if not _drawn(app, i, pt, is_dm):
            continue
        shown.add(i)
        sizes[i] = int(pt.size)
        if pt.faction == PC_FACTION:
            party.add(i)
    vitals = {i for i in shown
              if roster.authorize(viewer, Action.VIEW_TOKEN_VITALS, TokenTarget(i))}
    hp_max = {i: int(app.combat.get_agent_stats(app.bm, i).hp_max) for i in shown - vitals}
    explored = (frozenset((c.col, c.row) for c in app.bm.explored_cells())
                if hide_map else frozenset())
    return net_events.Sight(shown=frozenset(shown), hide_map=hide_map, explored=explored,
                            party=frozenset(party), sizes=sizes,
                            vitals=frozenset(vitals), hp_max=hp_max)


def sprite_file(app, viewer: Principal, basename: str) -> str | None:
    """`GET /sprite?name=<basename>`'s lookup (M4b.5, B-8): the file behind a sprite this viewer's
    view carries right now, or None.

    The route may serve a name only when some agent in **this viewer's** view carries it,
    so the gates are ``_agents``' own, through ``_drawn``. Any other name is None and the
    route answers 404, so a player cannot list the bestiary by guessing, nor fetch the art
    of a creature still in the fog. The path returned is the agent's own ``sprite_path``,
    never one built from ``basename``, so the URL cannot name a file the map did not.

    Runs on the pygame thread (NN1), as every reader of the map does.
    """
    roster = app.roster
    if not roster.authorize(viewer, Action.VIEW_SESSION):
        raise PermissionError("viewer is not seated")
    is_dm = roster.authorize(viewer, Action.VIEW_DM_CHANNEL)
    if not basename:
        return None
    for i, pt in enumerate(bm_agents(app)):
        if (pt.sprite_path and os.path.basename(pt.sprite_path) == basename
                and _drawn(app, i, pt, is_dm) and os.path.isfile(pt.sprite_path)):
            return pt.sprite_path
    return None


def bm_agents(app):
    """``bm.placed_agents`` is a pybind11 accessor that *copies* the vector on each read.
    Bound once so a projection walking it does not rebuild it per helper."""
    return app.bm.placed_agents


def _agent(app, roster, viewer, idx: int, pt, is_dm: bool) -> dict:
    """One token, cut to what this viewer is entitled to know about it.

    Three tiers, and the roster decides which applies — not this module:

      · **sheet** (``VIEW_TOKEN_SHEET``) — owned, or the DM. AC, speeds, slots, resources.
      · **vitals** (``VIEW_TOKEN_VITALS``) — owned, any ``PC_FACTION`` token, or the DM.
        Party hit points are table information; that rule lives in ``authorize()``.
      · **neither** — an enemy the party can currently see. Position, name and a *band*.
        Never a number, never a stat block. A band is what a character at the table can
        actually tell by looking, and it is the whole reason this tier exists rather than
        simply omitting the token.

    The name rides at every tier. It has to: a token with no label cannot be drawn, and the
    DM's own screen gives it up on hover (``_draw_agent_hover_name``) under exactly the two
    gates ``_agents`` just applied.
    """
    stats = app.combat.get_agent_stats(app.bm, idx)
    sheet  = roster.authorize(viewer, Action.VIEW_TOKEN_SHEET,  TokenTarget(idx))
    vitals = roster.authorize(viewer, Action.VIEW_TOKEN_VITALS, TokenTarget(idx))

    rec = {
        "agent":   idx,
        "name":    pt.name,
        "col":     pt.origin.col,
        "row":     pt.origin.row,
        "size":    pt.size,
        "faction": pt.faction,
        "sprite":  os.path.basename(pt.sprite_path) if pt.sprite_path else "",
    }
    if roster.owns(viewer.id, idx):
        rec["yours"] = True
    if is_dm:
        # Who drives a token is DM-channel information: on an enemy it would say which
        # creatures are automated, and the party is not entitled to that.
        rec["controller"] = roster.controller_of(idx)
        rec["npc_automated"] = bool(app.bm.is_agent_npc_automated(idx))

    if vitals:
        rec["hp"] = {"cur": int(stats.hp_cur), "max": int(stats.hp_max)}
        rec["conditions"] = _conditions(pt.conditions)
    else:
        rec["hp"] = {"band": _band(stats, pt.conditions)}
        rec["conditions"] = _conditions(pt.conditions, visible_only=True)

    if sheet:
        rec["sheet"] = {
            "ac":        int(stats.base_ac),
            "speed":     {"walk":   int(stats.speed_walk),
                          "swim":   int(stats.speed_swim),
                          "fly":    int(stats.speed_fly),
                          "burrow": int(stats.speed_burrow)},
            "slots":     {"max":       [int(n) for n in stats.spell_slots_max],
                          "remaining": [int(n) for n in stats.spell_slots_remaining]},
            # `stats.resources` is the C++ `std::map<std::string, Resource>`, so it
            # arrives as a DICT keyed by name — iterating it bare yields the keys, and
            # `"Rage".name` is an AttributeError that takes the whole push tick with it.
            # Found by the first manual pass with a seated player (the suite's fixtures
            # never called `initialize_class_resources`, so every sheet it built was of a
            # creature with no resources at all).
            "resources": [{"name": r.name, "current": int(r.current), "max": int(r.max)}
                          for r in stats.resources.values()],
            "item_spells": _item_spells(app, idx),
        }
    return rec


def _item_spells(app, idx: int) -> list[dict]:
    """Enspelled items E4: each carried item with spells (D9), whether it is attuned, and the
    same per-group lines the DM's side panel shows — 'Fear 2/2', 'charges 5/7: …'. Sheet tier
    only: what an enemy's mace can still do is its holder's business."""
    rows = (list(app.combat.get_agent_items(app.bm, idx))
            + list(app.combat.get_agent_weapons(app.bm, idx))
            + list(app.combat.get_agent_armor(app.bm, idx)))
    stats = app.combat.get_agent_stats(app.bm, idx)

    def _row(r):
        if is_scroll(r):   # SPELL_SCROLLS SS3: one line, and whether its holder can read it (S5)
            return {"item": r.name, "attuned": None, "spells": [scroll_line(r.item_spells)],
                    "readable": all(can_read_scroll(stats, n) for n in r.item_spells.spell_names())}
        return {"item":    r.name,
                "attuned": bool(r.item_spells.attuned) if r.item_spells.requires_attunement else None,
                "spells":  item_spells_summary(r.item_spells) if r.item_spells.attuned_or_free() else []}
    # RAVENLOFT M1: an item with passive bonuses only lists them as its one line.
    return [_row(r) for r in rows
            if r.name and (not r.item_spells.empty() or r.item_spells.bonuses.any())]


def _band(stats, cond) -> str:
    """The only hit-point information an unentitled viewer gets.

    Three values, because three is what a character can read off a body across a room:
    ``"Down"`` (dead, unconscious, or at 0), ``"Bloodied"`` (at or below half) and
    ``"Healthy"``. Deliberately coarse — a four-band scale would let a client binary-search
    a creature's maximum over a few rounds of damage, which is the stat block arriving
    slowly.
    """
    return net_events.band(int(stats.hp_cur), int(stats.hp_max),
                           down=bool(cond.dead or cond.unconscious))


def _conditions(cond, visible_only: bool = False) -> list[str]:
    """The curated condition set, as a sorted list of the ones that are set.

    ``visible_only`` is the unentitled tier: a condition you could see by looking. What it
    withholds is ``concentrating`` — knowing an enemy is holding a spell together is the
    difference between guessing and knowing where to aim, and it is not something a
    creature wears on its face.
    """
    hidden_from_strangers = {"concentrating"}
    names = [n for n in _WIRE_CONDITIONS
             if getattr(cond, n, False)
             and not (visible_only and n in hidden_from_strangers)]
    if getattr(cond, "exhaustion_level", 0):
        names.append(f"exhaustion_{int(cond.exhaustion_level)}")
    return sorted(names)


# ── You, map, combat ────────────────────────────────────────────────────────

def _you(app, roster, viewer, shown: set[int], bare: bool = False) -> dict:
    """The viewer's own handle on the session.

    ``controls`` is intersected with the tokens actually in this view: a player whose
    character is standing in fog gets an empty list rather than an index the ``agents``
    block does not explain. The roster is still the source of ownership — this only
    declines to mention what the view does not carry.

    ``prompt_id`` is gated by ``ANSWER_PROMPT`` (D-M3-6), which is strictly stronger than
    the renderer blocklist M2 expected M3 to owe: it is scoped to the prompt's *owner*
    rather than to the widget drawing it, and it runs through the NN6 chokepoint. The
    prompt's body never rides in this envelope — only its id — so M4 owes the same gate
    again on the ``prompt`` envelope, where the body actually crosses.
    """
    live = app.prompts.live
    prompt_id = None
    if live is not None and not bare and roster.authorize(viewer, Action.ANSWER_PROMPT,
                                             PromptTarget(live.id)):
        prompt_id = live.id
    you = {"principal_id": viewer.id,
           "controls": sorted(i for i in roster.controlled_by(viewer.id) if i in shown),
           "prompt_id": prompt_id}
    # Envelope 2's `reachable` overlay (D-M5-4): the live prompt's own `cells`, read and
    # never recomputed, so it is exactly the set the bus will accept. It rides only with
    # the prompt id it belongs to, so a viewer who may not answer never sees it. It was cut
    # to the explored mask when it was built (`net/move.reachable_cells`, fix A).
    if prompt_id is not None and live.cells is not None:
        you["reachable"] = sorted([c, r] for c, r in live.cells)
    # Envelope 2's `aoe` overlay (M5e E-8): the template a remote caster is asked to
    # confirm, read off the prompt like `reachable` and under the same gate. It was cut to
    # the explored mask when it was built (`net/picks.post`).
    if prompt_id is not None and live.aoe is not None:
        you["aoe"] = sorted([c, r] for c, r in live.aoe)
    return you


def page_image(app, explored=None, fog_on=None) -> mapimg.PageImage | None:
    """Snapshot the page art and the mask that hides it, for ``GET /map.png``.

    The one place the pygame thread reads what the net thread needs (D-M4-1): the page
    file, the grid lines **as raw image px**, and the party's explored mask. Everything
    downstream of here is plain data, so the mask-and-encode happens off the frame thread
    and is stale only in the safe direction.

    ``explored`` and ``fog_on`` are accepted because ``build_view`` has already paid for
    both and a second ``explored_cells()`` per viewer is a C++ round trip for nothing.
    Returns ``None`` when there is no page file to serve, which is how ``_map`` decides to
    omit the field rather than name an image that 404s.
    """
    path = getattr(app, "_map_path", "") or ""
    if not path or not os.path.isfile(path):
        return None
    bm = app.bm
    if fog_on is None:
        fog_on = bool(app._party_fog_active())
    if explored is None:
        explored = {(c.col, c.row) for c in bm.explored_cells()}
    return mapimg.PageImage(
        path=path,
        cols=int(bm.grid_cols),
        rows=int(bm.grid_rows),
        v_lines=tuple(int(x) for x in bm.v_line_positions),
        h_lines=tuple(int(y) for y in bm.h_line_positions),
        explored=frozenset(explored),
        fog_on=bool(fog_on),
    )


def explored_runs(explored) -> list[list[int]]:
    """The party's mask as ``[row, col_start, col_end]`` inclusive spans (D-M4-2, amended
    2026-09-23).

    Cell pairs were measured at 8918 of them — 85 KB of JSON — on a fully-explored
    `wachterhaus`, on *every* push; the same mask is 91 runs. The field was renamed along
    with the reshape because a client written against pairs would misread runs in silence.

    Row-major, ``col_start`` ascending, so the encoding is canonical: the same mask always
    serializes to the same bytes, which is what makes a byte-level assertion over it mean
    anything.
    """
    by_row: dict[int, list[int]] = {}
    for col, row in explored:
        by_row.setdefault(row, []).append(col)
    runs: list[list[int]] = []
    for row in sorted(by_row):
        cols = sorted(by_row[row])
        start = prev = cols[0]
        for col in cols[1:]:
            if col == prev + 1:
                prev = col
                continue
            runs.append([row, start, prev])
            start = prev = col
        runs.append([row, start, prev])
    return runs


def _published_page(app, explored, fog_on) -> mapimg.PageImage | None:
    """The snapshot the route can actually serve right now.

    The ``?v=`` a view names must be a picture ``GET /map.png`` will hand over, or the client
    chases a key that does not exist yet. So this reads what the push cycle *published*
    rather than the live mask: the image key lags on purpose (D-M4-1 as amended), and the
    lag lives in the published snapshot.

    With no cache on the ``App`` — the M3 tests, anything headless — there is no transport to
    lag behind, and the live mask is the honest answer.
    """
    cache = getattr(app, "map_images", None)
    published = cache.page if cache is not None else None
    return published if published is not None else page_image(app, explored, fog_on)


def _map(app, page_img, is_dm: bool) -> dict:
    """Page identity, grid geometry, and the name of the image.

    The image is named, never inlined: ``GET /map.png`` serves it so it caches instead of
    riding every view. The ``?v=`` is **the mask hash for a player and the content hash
    for the DM** (D-M4-1) — a player's image changes every time the party earns a cell, so
    a content hash would pin them to the first mask their browser saw. The two viewers get
    two different keys for the same page, which is the point: they are two different
    pictures.
    """
    page = getattr(app, "dungeon_page", None)
    name = getattr(page, "id", None) or os.path.splitext(
        os.path.basename(getattr(app, "_map_path", "") or ""))[0]
    out = {"page":     name,
           "cell_px":  int(app.bm.cell_pixel_size),
           "cols":     int(app.bm.grid_cols),
           "rows":     int(app.bm.grid_rows)}
    if page_img is not None:
        out["image"] = f"/map.png?v={page_img.key(is_dm)}"
    return out


def _combat(app, shown: set[int]) -> dict:
    """Turn state, with initiative cut to the tokens this view explains.

    ``turn_idx`` is deliberately *not* remapped to the filtered list. It indexes
    ``app.initiative_order``, the same basis the engine and the DM console use, and a view
    that quietly renumbered it would hand the client a number that means something else
    everywhere else in the protocol. A client shows the whose-turn marker by matching the
    agent index, not by counting rows.

    ``turn_agent`` is that agent index (D-M5-5, Envelope 2 amended 2026-09-28), and it is
    ``None`` whenever this view does not carry the agent: out of combat, or on the turn of a
    creature the fog hides. A hidden creature's turn is otherwise the one signal that it
    exists, so the field says "someone's turn" by being null, not by naming an index that
    ``agents`` does not explain.
    """
    turn_agent = None
    if app.combat_active and 0 <= app.turn_idx < len(app.initiative_order):
        idx = app.initiative_order[app.turn_idx].agent_idx
        if idx in shown:
            turn_agent = int(idx)
    return {
        "active": bool(app.combat_active),
        "paused": bool(app.combat_paused),
        "round":  int(app.round_num),
        "turn_idx": int(app.turn_idx),
        "turn_agent": turn_agent,
        "initiative": [{"agent": e.agent_idx, "total": e.total}
                       for e in app.initiative_order if e.agent_idx in shown],
    }


# ── Map structure: terrain, lighting, effects ───────────────────────────────
#
# D-M3-5. The plan's shape said these ride "verbatim"; its filter table said unexplored
# cells are "omitted entirely". Both cannot hold. `_save_terrain` writes every region,
# every door with its lock DC and its cross-map staple target, and every ladder with the
# global coordinate it lands on — which, sent verbatim, is the floor plan of the wing the
# party has not entered. That is the same leak as sending the enemy token, arriving by a
# quieter route, so omission wins.
#
# Two independent cuts, and they are not the same cut:
#   · fog decides which CELLS a viewer hears about;
#   · the DM channel decides which FIELDS. A lock DC and a staple's destination are DM
#     information whether or not the door has been seen — the party discovers those by
#     picking the lock and by climbing the ladder.

def _visible(explored: set[tuple[int, int]], hide_map: bool, col: int, row: int) -> bool:
    return (not hide_map) or (col, row) in explored


def _terrain(app, is_dm: bool, hide_map: bool, explored) -> dict:
    """Static map structure.

    A DM viewer gets the authoring shape — the region rectangles ``_save_terrain`` writes,
    unchanged, because that is what the DM's editors round-trip.

    Everyone else gets the same information rasterized per cell and clipped to what they
    have seen. A rectangle cannot be clipped to an arbitrary explored mask without either
    leaking its true extent or lying about it, and a cell list can. Only cells that differ
    from open floor are emitted, so an ordinary room costs nothing.
    """
    out: dict = {"walls_enabled": bool(app._walls_enabled)}

    if is_dm:
        out["regions"] = list(app._terrain_regions)
    else:
        cells = []
        for col, row in _cells(app, hide_map, explored):
            cell = rpg.Cell(col, row)
            ttype = app.bm.get_terrain_type(cell)
            mult  = float(app.bm.get_terrain_multiplier(cell))
            if ttype == rpg.TerrainType.Standard and abs(mult - 1.0) < 1e-9:
                continue
            cells.append([col, row, _name(ttype), round(mult, 3)])
        out["cells"] = cells

    doors = []
    for d in app.bm.doors:
        if d.hidden and not is_dm:
            continue        # a secret door nobody has found is wall to the players
        dc = [[c.col, c.row] for c in d.cells]
        # "Any cell seen" reveals the door: a doorway is one feature, and a party that has
        # stood in half of it has seen it. An edge door is seen from either side.
        seen = dc or [[c.col, c.row] for c in door_touch_cells(d)]
        if not any(_visible(explored, hide_map, c, r) for c, r in seen):
            continue
        rec = {"id": d.id, "cells": dc, "open": bool(d.open),
               "locked": bool(d.locked or d.lair_lock), "broken": bool(d.broken)}
        if d.edges:
            rec["edges"] = [list(edge_key(e)) for e in d.edges]
        if is_dm:
            rec.update(lock_dc=d.lock_dc, break_dc=d.break_dc,
                       arcane_lock=bool(d.arcane_lock),
                       secret=bool(d.secret), hidden=bool(d.hidden),
                       link_target=app._door_link_at(d))
        doors.append(rec)
    out["doors"] = doors

    ladders = []
    for lad in getattr(app, "_ladders", []):
        lc = [[int(c[0]), int(c[1])] for c in lad.get("cells", [])]
        if not any(_visible(explored, hide_map, c, r) for c, r in lc):
            continue
        rec = {"cells": lc}
        if is_dm:
            # Where it goes is not visible from the top of it.
            rec["target"] = [int(v) for v in lad.get("target", (0, 0, 0))]
        ladders.append(rec)
    out["ladders"] = ladders

    # Staircase ends on this page (plans/archive/STAIRCASES_PLAN.md), under the ladders' fog rule.
    # Which way a stair goes is visible from its foot; the book key and the page it lands
    # on are DM information, like a ladder's target.
    staircases = []
    for st, i in getattr(app, "_staircase_ends_here", list)():
        c, r = st.ends[i].cell
        if not _visible(explored, hide_map, c, r):
            continue
        rec = {"id": int(st.id), "name": st.name, "cell": [int(c), int(r)],
               "direction": app.dungeon.staircase_direction(st, i)}
        if is_dm:
            other = st.other_end(i)
            rec["label"] = st.label
            rec["target_page"] = other.page if other is not None else None
        staircases.append(rec)
    out["staircases"] = staircases

    # Chests and floor items (plans/archive/ITEMS_AND_CHESTS_PLAN.md I6), under the doors' fog
    # rule. Lock DCs and a trap nobody has found are DM information; what is inside is
    # seen once the lid is up.
    chests = []
    for ch in app.bm.chests:
        if not _visible(explored, hide_map, ch.cell.col, ch.cell.row):
            continue
        t = ch.trap
        live = bool(t.armed and not t.disarmed and not t.fired)
        rec = {"id": int(ch.id), "name": ch.name, "cell": [ch.cell.col, ch.cell.row],
               "open": bool(ch.open), "locked": bool(ch.locked), "broken": bool(ch.broken),
               "trap": "found" if (live and t.found) else None}
        if ch.open:
            rec["contents"] = [m.name for m in ch.contents]
        if is_dm:
            rec.update(lock_dc=ch.lock_dc, break_dc=ch.break_dc,
                       arcane_lock=bool(ch.arcane_lock),
                       trap="found" if (live and t.found) else ("hidden" if live else None),
                       contents=[m.name for m in ch.contents])
        chests.append(rec)
    out["chests"] = chests
    out["items"] = [{"cell": [m.cell.col, m.cell.row], "name": m.name}
                    for m in app.bm.get_all_items()
                    if _visible(explored, hide_map, m.cell.col, m.cell.row)]
    return out


def _lighting(app, is_dm: bool, hide_map: bool, explored) -> dict:
    """Per-cell light level, plus the active dynamic lights.

    Light is emitted only where it is not ``Clear``, and a client defaults the rest: a lit
    room is the common case and should cost nothing. ``turns_remaining`` is DM-channel —
    a player sees a torch burning, not the round it gutters out on.
    """
    cells = []
    for col, row in _cells(app, hide_map, explored):
        lvl = app.bm.get_light_level(rpg.Cell(col, row))
        if lvl == rpg.VisibilityLevel.Clear:
            continue
        cells.append([col, row, _name(lvl)])

    effects = []
    for eff in app.bm.active_light_effects:
        ec = _effect_cells(app, eff, hide_map, explored)
        if not ec:
            continue
        rec = {"id": eff.id, "name": eff.name, "cells": ec,
               "level": _name(eff.light_level)}
        if is_dm:
            rec["turns_remaining"] = eff.turns_remaining
            rec["source"] = eff.source_agent_idx
        effects.append(rec)

    return {"cells": cells, "effects": effects}


def _effects(app, is_dm: bool, hide_map: bool, explored, bare: bool = False) -> dict:
    """The temporary overlays: spell areas and terrain effects.

    Both are clipped to visible cells and dropped when nothing of them is visible. The
    spell's *name* rides, because a wall of fire looks like a wall of fire; its caster and
    its remaining duration do not, because those are read off the DM's screen and not off
    the map.
    """
    spells = []
    for eff in ([] if bare else app.bm.active_spell_effects):   # map only: terrain stays
        ec = [[c.col, c.row] for c in eff.cells
              if _visible(explored, hide_map, c.col, c.row)]
        if not ec:
            continue
        rec = {"id": eff.effect_id, "name": eff.spell.name, "cells": ec}
        if is_dm:
            rec.update(caster=eff.caster_idx, turns_remaining=eff.turns_remaining,
                       cast_level=eff.cast_level)
        spells.append(rec)

    terrain = []
    for eff in app.bm.active_terrain_effects:
        ec = _effect_cells(app, eff, hide_map, explored)
        if not ec:
            continue
        rec = {"id": eff.id, "name": eff.name, "cells": ec,
               "difficulty": _name(eff.difficulty)}
        if is_dm:
            rec.update(turns_remaining=eff.turns_remaining,
                       source=eff.source_agent_idx,
                       requires_concentration=bool(eff.requires_concentration))
        terrain.append(rec)

    return {"spells": spells, "terrain": terrain}


# ── Small shared pieces ─────────────────────────────────────────────────────

def _cells(app, hide_map: bool, explored):
    """The cells this viewer may hear about, as ``(col, row)`` pairs.

    With fog up that is exactly the explored mask. With fog down it is the grid, because
    the DM's own screen is then drawing all of it and M3's rule is that a client never
    sees *more* than the console — not that it always sees less.
    """
    if hide_map:
        return sorted(explored)
    return [(c, r) for r in range(app.bm.grid_rows) for c in range(app.bm.grid_cols)]


def _effect_cells(app, eff, hide_map: bool, explored) -> list[list[int]]:
    """Decode a ``cell_indices`` footprint to visible ``[col, row]`` pairs. The engine
    stores these flat, row-major over ``grid_cols`` — the same decode ``_draw_light_effects``
    does."""
    cols = app.bm.grid_cols
    out = []
    for idx in eff.cell_indices:
        col, row = idx % cols, idx // cols
        if _visible(explored, hide_map, col, row):
            out.append([col, row])
    return out


def _name(enum_value) -> str:
    """A pybind11 enum as the bare member name — ``"Water"``, not ``"TerrainType.Water"``.
    Ground rule 4: the client treats it as an opaque string and never parses it."""
    return getattr(enum_value, "name", str(enum_value))
