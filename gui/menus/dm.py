"""The DM's authoring menus — the ones no player may ever answer.

Nine builders, and one rule that makes them a module: every one of them ends in
`_ask_dm`, which pins `owner` to `DM_PRINCIPAL_ID` rather than deriving it from whoever
holds the token (Step 0.2). Seating a player on a creature must never hand them the
scene-authoring tools, and that is a property of the SITE, not of the widget — so the
sites that have it live together.

They go on the bus all the same, because the bus is what `authorize()` reads and because
a scripted test drives an authoring menu exactly as it drives a combat prompt
(`test_prompts.test_dm_menu_submenu_chain_carries_parent`).

Not here: the right-click map menus (the agent's DM menu, the On Deck recall, fog of
war), which are `board.py`'s. They end in `_ask_dm` too, but they are what a click on
the board opens, not a panel button.
"""

import rpg_battle_map as rpg
import autosave
import playback
import run_control
import saves
import items_play
from constants import PC_FACTION
from helpers import door_touch_cells
from net.roster import DM_PRINCIPAL_ID
from scene_store import CampaignStore


# ─────────────────────────────────────────────────────────────────────
#  Grouped panel menus: the Agents… / Terrain… / Lighting… buttons each
#  pop a ContextMenu of that group's actions (replacing the old wall of
#  per-action buttons in the setup panel).
# ─────────────────────────────────────────────────────────────────────
def show_agents_menu(app):
    """Popup for the "Agents…" panel button: encounter save/load plus the ways
    to add individual agents (Create Mob/PC replace the old Select Mob/PC)."""
    items = [
        ("Load…",       app._open_load_agents_browser),
        ("Import DDB…", app._import_ddb_character),
        ("Save…",       app._open_save_agents_browser),
        ("Load PCs…",   app._open_load_pcs_browser),
        ("Save PC…",    lambda: show_save_pc_menu(app)),
        ("Create Mob…", lambda: app.mob_dialog.show(
                            lambda mob: app._on_mob_selected(mob))),
        # A bare method reference, not a call: it has to become a bound lambda here,
        # because the function it names is now this module's and takes `app`.
        ("Create PC…",  lambda: show_pc_class_menu(app)),
        ("Automate NPCs…", lambda: show_npc_automation_dialog(app)),
        ("Clear",       app._clear_agents),
    ]
    app._ask_dm("action", "Agents", items,
                 anchor=(app.btn_agents.rect.x, app.btn_agents.rect.y))


def show_save_pc_menu(app):
    """Save PC…: pick one blue-team creature (no summons, nothing out of play) and save
    it on its own as pcs/<name>.json, so a single PC's sheet can be updated."""
    pcs = [i for i, pt in enumerate(app.bm.placed_agents)
           if pt.faction == PC_FACTION and pt.summoner_idx < 0 and not pt.removed_from_play]
    if not pcs:
        app._flash_status("No PCs on the map to save")
        return
    items = [(app.bm.placed_agents[i].name, lambda i=i: app._open_save_pc_browser(i))
             for i in pcs]
    app._ask_dm("action", "Save PC", items,
                 anchor=(app.btn_agents.rect.x, app.btn_agents.rect.y),
                 parent=app.prompts.answering)


# ─────────────────────────────────────────────────────────────────────
#  Automate NPCs (live play 2026-11-04): one slider sets every red
#  creature's NPC automation at once. 0 is Off; 1–5 is the difficulty.
# ─────────────────────────────────────────────────────────────────────
NPC_FACTION = 1          # constants.FACTION_NAMES: red


def _red_agents(app):
    """The red creatures still in play: not tombstoned, not dead."""
    return [i for i, pt in enumerate(app.bm.placed_agents)
            if app.bm.get_agent_faction(i) == NPC_FACTION
            and not pt.removed_from_play and not pt.conditions.dead]


def _default_npc_level(app):
    """The session's last slider value; else the most common difficulty among the
    automated reds; else 1."""
    last = getattr(app, "_npc_auto_level", None)
    if last is not None:
        return last
    levels = [app.bm.get_agent_npc_automation_difficulty(i) for i in _red_agents(app)
              if app.bm.is_agent_npc_automated(i)]
    levels = [lv for lv in levels if 1 <= lv <= 5]
    if not levels:
        return 1
    return max(sorted(set(levels)), key=levels.count)


def apply_npc_automation(app, level):
    """Set every red creature to ``level``: 1–5 automates it at that difficulty, 0 puts
    it back to manual with its difficulty reset. Returns the number of creatures set."""
    level = max(0, min(5, int(level)))
    reds = _red_agents(app)
    for i in reds:
        app.bm.set_agent_npc_automated(i, level > 0)
        app.bm.set_agent_npc_automation_difficulty(i, level)
    app._npc_auto_level = level
    n = len(reds)
    noun = f"{n} red creature{'s' if n != 1 else ''}"
    app._combat_log_add(f"NPC automation: {noun} at difficulty {level}." if level
                        else f"NPC automation off: {noun} back to manual.")
    # The creature on turn: hand it to the driver now, or take it back, rather than
    # waiting a full round for the turn-start hook.
    cur = app._current_agent_idx()
    if cur in reds:
        if level and not app.bm.is_agent_on_deck(cur):
            app._npc_drive_idx = cur
        elif not level and app._npc_drive_idx == cur:
            app._npc_drive_idx = -1
    return n


def show_npc_automation_dialog(app):
    def on_close(level):
        if level is not None:
            apply_npc_automation(app, level)
    app._npc_auto_dialog.show(_default_npc_level(app), len(_red_agents(app)), on_close,
                              app._panel_rect())


def show_restore_autosave_menu(app, anchor=None, parent=None):
    """The active encounter's autosave ring, newest first: round, actor and time per slot
    (D-M6-5). Picking one restores it; an empty ring opens nothing and says so.

    ``anchor`` and ``parent`` are the Table menu's (D-M7-5), which opens this mid-fight,
    when the setup panel's button is not drawn."""
    slots = autosave.list_slots(app)
    if not slots:
        app._flash_status("No autosaves for this encounter yet")
        return
    options = [(autosave.slot_label(m), lambda k=m["slot"]: autosave.restore(app, k))
               for m in slots]
    if anchor is None:
        anchor = (app.btn_restore_autosave.rect.x, app.btn_restore_autosave.rect.y)
    app._ask_dm("action", "Restore autosave", options, anchor=anchor, parent=parent)


def show_load_save_menu(app, anchor=None, parent=None):
    """Load Save File (plans/archive/DUNGEON_RELEASES_PLAN.md D9): the saves kept by hand, then each
    fight, newest first, as fight ▸ round ▸ turn. Picking a row loads it."""
    if not isinstance(app.store, CampaignStore):
        app._flash_status("Only a campaign dungeon has save files.")
        return
    kept, fights = saves.group(saves.list_saves(
        app.store.layout.saves_dir(app.store.run_name)))
    if not kept and not fights:
        app._flash_status("No saves yet.")
        return

    def _open(title, options):
        app._ask_dm("action", title, options, anchor=anchor, parent=app.prompts.answering)

    def _load_row(text, meta):
        return (text, lambda m=meta: saves.load(app, m["seq"]))

    def _round_row(rnd, turns):
        rows = [_load_row(saves.turn_label(m), m) for m in turns]
        return (f"Round {rnd + 1} ▸", lambda: _open(f"Round {rnd + 1}", rows))

    def _fight_row(fight, rounds):
        turns = [m for _, ms in rounds for m in ms]
        title = saves.fight_label(fight, turns)
        rows = [_round_row(rnd, ms) for rnd, ms in rounds]
        return (f"{title} ▸", lambda: _open(title, rows))

    options = []
    if kept:
        rows = [_load_row(saves.label(m), m) for m in kept]
        options.append((f"Saved games ({len(kept)}) ▸", lambda: _open("Saved games", rows)))
    options += [_fight_row(fight, rounds) for fight, rounds in fights]
    if anchor is None:
        anchor = (app.btn_load_save.rect.x, app.btn_load_save.rect.y)
    app._ask_dm("action", "Load Save File", options, anchor=anchor, parent=parent)


# ─────────────────────────────────────────────────────────────────────
#  The Table menu (MULTIPLAYER_PLAN.md D-M7-5): the join code and URL,
#  the seats, a new code, locking the table, a rewind, the session log.
#  Reached from the setup panel's Table… and the combat panel's `table`
#  tool, so it works mid-fight.
# ─────────────────────────────────────────────────────────────────────
SESSION_LOG_ROWS = 20


def show_table_menu(app, anchor=None):
    if anchor is None:
        anchor = (app.btn_table.rect.x, app.btn_table.rect.y)
    roster = app.roster
    net = getattr(app, "_net", None)
    where = f" · {net.url}" if net is not None else " · no player server"
    players = roster.players()
    items = [
        # A header row. It is a row only because a context menu has no other kind; picking
        # it does nothing.
        (f"Join code {roster.join_code}{where}", lambda: None),
        (f"Players ({len(players)}) ▸", lambda: _players_menu(app, anchor)),
        ("New join code", lambda: new_join_code(app)),
        ("Lock the table (new code, everyone rejoins)", lambda: lock_table(app)),
        ("Restore autosave…", lambda: show_restore_autosave_menu(
            app, anchor=anchor, parent=app.prompts.answering)),
        ("Save Game", lambda: saves.save_game(app)),
        ("Load Save File…", lambda: show_load_save_menu(
            app, anchor=anchor, parent=app.prompts.answering)),
        ("Reset Dungeon", lambda: run_control.ask_reset(
            app, anchor=anchor, parent=app.prompts.answering)),
        ("Undo Reset", lambda: run_control.ask_undo_reset(
            app, anchor=anchor, parent=app.prompts.answering)),
        (f"Save limit: {roster.save_limit} ▸", lambda: _save_limit_menu(app, anchor)),
        ("Session log…", lambda: _session_log_menu(app, anchor)),
        ("Load Playback…", lambda: playback.open_browser(app)),
        (f"Tracker mode: {'ON' if app.tracker_mode else 'OFF'}",
         lambda: set_tracker_mode(app, not app.tracker_mode)),
        (f"Players see: {'map only' if app.players_map_only else 'everything'}",
         lambda: set_players_map_only(app, not app.players_map_only)),
    ]
    app._ask_dm("action", "Table", items, anchor=anchor)


def set_tracker_mode(app, on: bool) -> bool:
    """Switch initiative tracker mode (plans/archive/INITIATIVE_TRACKER_PLAN.md D2, T1). Refused
    mid-combat. Returns True when the mode is now ``on``.

    The table rolls real dice and the DM enters everything, but the player server stays
    up: its screens are how the board is broadcast to the table. Every prompt goes to the
    DM (``App._prompt_owner``), so no player is offered a turn or a reaction."""
    on = bool(on)
    if app.tracker_mode == on:
        return True
    if app.combat_active:
        app._flash_status("End combat before switching tracker mode")
        return False
    app.tracker_mode = on
    run = getattr(app.store, "run", None)          # a campaign run keeps the mode (D2, T6)
    if isinstance(run, dict) and bool(run.get("tracker_mode", False)) != on:
        run["tracker_mode"] = on
        app.store.save_run()
    app.session_log.add(f"Tracker mode {'on' if on else 'off'}.")
    app._flash_status("Tracker mode ON: the table rolls, the DM answers every prompt" if on
                      else "Tracker mode OFF")
    return True


def set_players_map_only(app, on: bool) -> None:
    """Player screens show the page, the fog and the terrain, and nothing else: no tokens,
    no initiative, no spell areas, no logs, no prompts. For a table playing with physical
    miniatures. Every prompt a player would have answered goes to the DM instead
    (``App._prompt_owner``): ``net.offer.ensure`` withdraws a player's live turn offer on
    the next frame, and the DM runs the turn. A campaign run keeps the setting, as it
    keeps tracker mode."""
    on = bool(on)
    if app.players_map_only == on:
        return
    app.players_map_only = on
    run = getattr(app.store, "run", None)
    if isinstance(run, dict) and bool(run.get("players_map_only", False)) != on:
        run["players_map_only"] = on
        app.store.save_run()
    app.session_log.add("Player screens: map only." if on else "Player screens: everything.")
    app._flash_status("Players see the map only" if on else "Players see everything")


SAVE_LIMIT_CHOICES = (10, 25, 50, 100, 500, 1000)


def _save_limit_menu(app, anchor):
    """How many turn saves a run keeps (plans/archive/DUNGEON_RELEASES_PLAN.md D8). A lower limit
    prunes on the next write."""
    def _set(n):
        app.roster.save_limit = n
        app._save_session()
        app._flash_status(f"Keeping the last {n} turn saves")

    items = [(f"{n} (current)" if n == app.roster.save_limit else str(n),
              lambda n=n: _set(n)) for n in SAVE_LIMIT_CHOICES]
    app._ask_dm("action", "Turn saves to keep", items, anchor=anchor,
                parent=app.prompts.answering)


def _players_menu(app, anchor):
    players = app.roster.players()
    if not players:
        app._flash_status("Nobody is seated yet")
        return
    items = [(f"{p.display_name} ▸", lambda pid=p.id: _player_menu(app, pid, anchor))
             for p in players]
    app._ask_dm("action", "Players", items, anchor=anchor, parent=app.prompts.answering)


def _player_menu(app, principal_id, anchor):
    name = app.roster.display_name(principal_id)
    owned = len(app.roster.controlled_by(principal_id))
    items = [
        (f"Remove {name} from the table", lambda: remove_player(app, principal_id)),
        ("Rename…", lambda: _rename_player(app, principal_id)),
    ]
    app._ask_dm("action", f"{name} · {owned} token{'s' if owned != 1 else ''}", items,
                 anchor=anchor, parent=app.prompts.answering)


def _session_log_menu(app, anchor):
    lines = app.session_log.tail(include_dm=True, limit=SESSION_LOG_ROWS)
    if not lines:
        app._flash_status("The session log is empty")
        return
    items = [(f"{e['at']}  {'[DM] ' if e.get('dm') else ''}{e['text']}", lambda: None)
             for e in lines]
    app._ask_dm("action", "Session log", items, anchor=anchor,
                 parent=app.prompts.answering)


def remove_player(app, principal_id) -> None:
    """Unseat a player (D-M7-5). Their tokens go back to the DM, their seat goes, and
    their screens close with 4403, so the client can say the DM removed them.

    With the join code unchanged they can join again, as a new seat with no tokens. The
    controller fields are rewritten rather than left orphaned: A1 would fold an unknown
    controller to the DM anyway, but the save should say so plainly."""
    if principal_id == DM_PRINCIPAL_ID or app.roster.get(principal_id) is None:
        return
    name = app.roster.display_name(principal_id)
    app._sync_roster_tokens()
    for idx in app.roster.controlled_by(principal_id):
        app.bm.set_agent_controller(idx, DM_PRINCIPAL_ID)
    app.roster.remove_principal(principal_id)
    app._sync_roster_tokens()
    app._save_session()
    if getattr(app, "_net", None) is not None:
        app._net.close_principal(principal_id)
    app.session_log.add(f"The DM removed {name} from the table.", principal=principal_id)
    app._flash_status(f"Removed {name}. Their tokens are the DM's.")


def _rename_player(app, principal_id) -> None:
    old = app.roster.display_name(principal_id)

    def _commit(name):
        name = (name or "").strip()
        if not name or name == old or app.roster.get(principal_id) is None:
            return
        app.roster.rename_principal(principal_id, name)
        app._save_session()
        app.session_log.add(f"The DM renamed {old} to {name}.", principal=principal_id)
    app.name_prompt.show(old, _commit, title="Rename player")


def new_join_code(app) -> None:
    """A fresh code. Everyone already seated keeps their seat and their screen: a code is
    an invite, and this only stops the old one inviting anybody new."""
    code = app.roster.rotate_join_code()
    app._save_session()
    app.session_log.add("The DM changed the join code.")
    print(f"[net] join code: {code}")
    app._flash_status(f"New join code: {code}")


def lock_table(app) -> None:
    """A new code, and every credential revoked at once (A5's panic button). Each seat is
    kept, so a player who joins again with the new code takes back their own seat and
    tokens; anyone who only had the old code is out."""
    code = app.roster.rotate_join_code()
    app.roster.revoke_all()
    app._save_session()
    app.session_log.add("The DM locked the table. Everyone joins again with the new code.")
    print(f"[net] join code: {code}")
    app._flash_status(f"Table locked. New join code: {code}")


def show_pc_class_menu(app):
    pc_classes = ["Barbarian", "Bard", "Cleric", "Druid", "Fighter", "Monk",
                  "Paladin", "Ranger", "Rogue", "Sorcerer", "Warlock", "Wizard"]
    options = [(cls, lambda c=cls: app._on_pc_class_selected(c)) for cls in pc_classes]
    app._ask_dm("action", "Create PC — class", options,
                 anchor=(app._panel_x() + app._PANEL_PAD, 100))


def show_terrain_menu(app):
    """Popup for the "Terrain…" panel button."""
    items = [
        ("Edit…",     app._open_terrain_editor),
        ("Load…",     app._open_load_terrain_browser),
        ("Save…",     app._open_save_terrain_browser),
        ("Generate…", app._on_generate_terrain),
        ("Hide" if app.show_terrain else "Show", app._toggle_show_terrain),
        ("Clear",     app._clear_terrain),
    ]
    if app._walls_enabled:
        items.insert(4, ("Wall Detection…", app._open_wall_detection))
    if app._manual_grid:
        # Re-render the map so its drawn squares are whole pixels (gui/grid_rescale.py).
        items.insert(-1, ("Rescale Image to Grid…", app._rescale_image_to_grid))
    app._ask_dm("action", "Terrain", items,
                 anchor=(app.btn_terrain.rect.x, app.btn_terrain.rect.y))


def show_lighting_menu(app):
    """Popup for the "Lighting…" panel button."""
    items = [
        ("Edit…", app._open_lighting_editor),
        ("Load…", app._open_load_lighting_browser),
        ("Hide" if app.show_lighting_overlay else "Show",
         app._toggle_lighting_overlay),
    ]
    app._ask_dm("action", "Lighting", items,
                 anchor=(app.btn_lighting.rect.x, app.btn_lighting.rect.y))


# ─────────────────────────────────────────────────────────────────────
#  Dungeon manifest management (Phase 6): New / Open / Save / Floors…,
#  plus the Pages overview that places pages on the global grid.
#  The manifest is placement-only; each page's scene lives in its own
#  encounter sidecars (agents/terrain/lighting/effects).
# ─────────────────────────────────────────────────────────────────────
def _dungeon_gen():
    # Lazy: app_dungeon_gen → app_dungeon_pages imports this module.
    import app_dungeon_gen
    return app_dungeon_gen


def _new_campaign(app):
    import app_dungeon_pages        # lazy, as above
    return app_dungeon_pages.new_campaign(app)


def _dungeon_anchor(app):
    return (app.btn_dungeon.rect.x, app.btn_dungeon.rect.y)


def show_dungeon_menu(app):
    """Popup for the "Dungeon…" panel button (plans/archive/DUNGEON_WIZARD_PLAN.md D1). The
    item set depends on whether a dungeon is open."""
    anchor = _dungeon_anchor(app)
    if app.dungeon is None:
        items = [
            ("New Dungeon…",           lambda: app.dungeon_wizard.start(app)),   # W4
            ("Open Dungeon…",          app._dungeon_open_browser),
            ("New Campaign…",          lambda: _new_campaign(app)),
            ("Open Campaign…",         app._open_campaign),
        ]
    else:
        items = [
            ("Floors…",           lambda: show_floors_menu(app)),
            ("Staircases…",       lambda: show_staircases_menu(app)),
            ("Populate Floor…",   lambda: _dungeon_gen().on_populate_floor(app)),
            ("Hide Room Labels" if app.show_room_labels else "Show Room Labels",
                                  app._toggle_room_labels),
            ("Save Dungeon",      app._dungeon_save_confirmed),
            ("Save Game",         lambda: saves.save_game(app)),
            ("Release",           lambda: run_control.make_release(app)),
            ("Releases…",         lambda: run_control.show_releases_menu(
                app, anchor=anchor, parent=app.prompts.answering)),
            ("Reset Dungeon",     lambda: run_control.ask_reset(
                app, anchor=anchor, parent=app.prompts.answering)),
            ("Undo Reset",        lambda: run_control.ask_undo_reset(
                app, anchor=anchor, parent=app.prompts.answering)),
            ("Open Dungeon…",     app._dungeon_open_browser),
            ("New Campaign…",     lambda: _new_campaign(app)),
            ("Open Campaign…",    app._open_campaign),
            ("Close Dungeon",     app._dungeon_close),
        ]
        if isinstance(app.store, CampaignStore):     # U4: another dungeon of this campaign
            items.insert(-4, ("New Dungeon…", lambda: app.dungeon_wizard.start(app)))
    app._ask_dm("action", "Dungeon", items, anchor=anchor)


def show_floors_menu(app, anchor=None):
    """Dungeon → Floors… (D2, D21): the per-floor checklist, which also holds the
    overview (place pages, set the entry, remove) and Add. Each item jumps to its floor
    with its tool open; Align Floor is the "aligned" item."""
    app.floor_checklist.open(app)


def show_staircases_menu(app, anchor=None):
    """Every staircase in the dungeon, with both ends and whether it is unfinished. Each
    row opens its own menu: go to either end, rename, relabel, delete."""
    if anchor is None:
        anchor = _dungeon_anchor(app)
    stairs = sorted(app.dungeon.staircases, key=lambda st: st.id) if app.dungeon else []
    if not stairs:
        app._flash_status("No staircases yet: place one with the terrain editor's "
                          "Staircase tool [9].")
        return
    items = [(f"{app._staircase_summary(st)} ▸",
              lambda sid=st.id: _staircase_menu(app, sid, anchor)) for st in stairs]
    app._ask_dm("action", "Staircases", items, anchor=anchor,
                parent=app.prompts.answering)


def _staircase_menu(app, sid, anchor):
    st = app.dungeon.staircase_by_id(sid)
    if st is None:
        return
    items = []
    for i, e in enumerate(st.ends):
        p = app.dungeon.page_by_id(e.page)
        floor = f"floor {p.z}, " if p is not None else ""
        items.append((f"Go to {floor}{e.page} {tuple(e.cell)}",
                      lambda i=i: app._staircase_goto(sid, i)))
    items += [
        ("Rename…", lambda: app._staircase_prompt(sid, "name")),
        ("Relabel…", lambda: app._staircase_prompt(sid, "label")),
        (f"Delete {st.name} (both ends)", lambda: app._staircase_delete(sid)),
    ]
    app._ask_dm("action", app._staircase_summary(st), items, anchor=anchor,
                parent=app.prompts.answering)


def door_is_near(app, actor, door) -> bool:
    """True if creature ``actor`` can reach ``door``: adjacent to any of a cell door's
    cells (a wide door is reachable from any of them), or standing in a cell either side
    of an edge door."""
    agent = app.bm.placed_agents[actor]
    if door.edges:
        o, n = agent.origin, agent.size
        return any(o.col <= c.col < o.col + n and o.row <= c.row < o.row + n
                   for c in door_touch_cells(door))
    return any(app._cell_adjacent_to_agent(agent, c) for c in door.cells)


def doors_near(app, actor) -> list:
    """The doors creature ``actor`` stands next to, in ``bm.doors`` order. A hidden
    secret door is wall to every creature, so it is never one of them."""
    if not 0 <= actor < len(app.bm.placed_agents):
        return []
    return [d for d in app.bm.doors if not d.hidden and door_is_near(app, actor, d)]


def door_options(app, actor, door) -> list:
    """The (label, callback) rows of the door menu for ``door``, acted on by ``actor``:
    Open/Close (object interaction), Pick Lock and Break Down (actions), and passage
    through an open, linked door."""
    options = []
    door_id = door.id
    if door.broken:
        # Smashed off its frame — nothing left to open, close, or lock.
        options.append(("Door broken (smashed off its frame)",
                        lambda: app._combat_log_add(
                            "The door has been smashed off its frame; it can't be closed.")))
    elif door.open:
        options.append(("Close door", lambda d=door_id: app._door_close(d)))
    else:
        if door.lair_lock:
            options.append(("Held shut by Strahd's magic",
                            lambda: app._combat_log_add(
                                "Strahd's magic holds the door shut; only a DC 20 Strength check forces it.")))
        elif door.arcane_lock:
            options.append(("Locked (Arcane Lock — needs Knock/Dispel)",
                            lambda: app._combat_log_add(
                                "The door is held by an Arcane Lock; only Knock or Dispel Magic opens it.")))
        elif door.locked:
            if actor >= 0 and items_play.key_for(app, actor, items_play.door_ref(door)) is not None:
                options.append(("Unlock with key",
                                lambda a=actor, d=door_id: items_play.unlock_door_with_key(app, a, d)))
            options.append((f"Pick Lock (DC {door.lock_dc})",
                            lambda a=actor, d=door_id: app._door_pick_lock(a, d)))
        else:
            options.append(("Open door", lambda d=door_id: app._door_open(d)))

        # Force it (Strength/Athletics) — available on any closed door, even a locked
        # or arcane-locked one (you're smashing the door, not defeating the magic). An
        # active Arcane Lock stiffens the door by +10 to the break DC.
        break_dc = door.break_dc + (10 if (door.arcane_lock and
                                           door.arcane_suppressed_turns <= 0) else 0)
        if door.lair_lock:   # Strahd's lock: DC 20 forces it open (CombatEngine.attemptBreakDoor)
            break_dc = max(break_dc, 20)
        options.append((f"{'Force Open' if door.lair_lock else 'Break Down'} (DC {break_dc})",
                        lambda a=actor, d=door_id: app._door_break_down(a, d)))

    # Cross-map staple (Floors Phase 5): an open, linked door offers passage to the
    # abutting page. A locked/arcane-locked (thus closed) door blocks it — the option
    # only appears once the door is open. Explicit action, matching the ladder menu.
    link = app._door_link_at(door)
    if link is not None and door.open:
        options.append((f"Go through door (to floor {link[2]})",
                        lambda a=actor, d=door_id: app._use_door_link(d, a)))
        if not app.combat_active:                  # a page change is refused in combat anyway
            options.append((f"Party: Go through door (to floor {link[2]})",
                            lambda a=actor, d=door_id: app._use_door_link(d, a, party=True)))
    return options


def show_door_menu(app, cell, pos):
    """Context menu for a door cell: Open/Close (object interaction) and Pick Lock
    (an action). Knock is cast as a normal spell at the cell, not from here.

    During combat the acting creature must be adjacent; out of combat, and in tracker
    mode (the table plays the turns), the DM acts freely (pick-lock uses the currently
    selected agent)."""
    di = app._door_index_at(cell, pos)
    if di < 0:
        return
    door = app.bm.doors[di]
    if door.hidden:
        # A secret door nobody has found: only the DM knows it is there.
        app._ask_dm("action", "Secret door", secret_door_options(app, door), anchor=pos)
        return
    gated = app.combat_active and not app.tracker_mode
    actor = app._current_agent_idx() if gated else app.selected_idx

    if gated:
        if actor < 0:
            return
        if not door_is_near(app, actor, door):
            app._combat_log_add("Move adjacent to the door to interact with it.")
            return

    options = door_options(app, actor, door)
    # The secret-door rows are DM authoring: only on a menu the DM answers.
    if app.roster.controller_of(actor) == DM_PRINCIPAL_ID:
        options += secret_door_options(app, door)
    if options:
        # Out of combat `actor` is the selected token (or -1), and controller_of folds
        # an unknown index to the DM — which is the right owner for DM-side authoring.
        app._ask_actor(actor, "action", "Door", options, anchor=pos)


def secret_door_options(app, door) -> list:
    """The DM's secret-door rows for ``door``: reveal or re-hide a secret one, make a
    door secret or ordinary again. A broken door can't be made secret."""
    did = door.id
    if door.hidden:
        return [("Reveal secret door", lambda: app._door_set_hidden(did, False)),
                ("Make ordinary door", lambda: app._door_set_secret(did, False))]
    if door.secret:
        return [("Hide secret door again", lambda: app._door_set_hidden(did, True)),
                ("Make ordinary door", lambda: app._door_set_secret(did, False))]
    if door.broken:
        return []
    return [("Make secret door", lambda: app._door_set_secret(did, True))]


def show_ladder_menu(app, cell, pos):
    """Context menu for a ladder cell: "Ascend / Descend Ladder" carries the acting
    (or selected) creature to the target floor via the dungeon manifest; out of combat
    a "Party:" row carries every party token at once, as a staircase's does.

    Out-of-combat only for the MVP (see Floors plan Known Limitations); the actual
    page switch is gated by _switch_to_page's combat guard, which flashes if in combat."""
    li = app._ladder_at(cell)
    if li < 0:
        return
    lad = app._ladders[li]
    X, Y, Z = lad["target"]
    actor = app._current_agent_idx() if app.combat_active else app.selected_idx

    if app.combat_active:
        agent = app.bm.placed_agents[actor] if actor >= 0 else None
        if agent is not None and not any(
                app._cell_adjacent_to_agent(agent, rpg.Cell(c[0], c[1])) for c in lad["cells"]):
            app._combat_log_add("Move adjacent to the ladder to use it.")
            return

    label = f"{app._ladder_verb(Z)} Ladder to floor {Z}"
    options = [(label, lambda a=actor, l=li: app._use_ladder(l, a))]
    if not app.combat_active:                      # a page change is refused in combat anyway
        options.append((f"Party: {label}",
                        lambda a=actor, l=li: app._use_ladder(l, a, party=True)))
    app._ask_actor(actor, "action", f"Ladder to floor {Z}", options, anchor=pos)


def show_staircase_menu(app, cell, pos):
    """Context menu for a staircase end: Ascend / Descend for every staircase ending on
    ``cell`` (a shared landing offers both, D2). Same actor, adjacency and combat rules
    as show_ladder_menu; an unfinished staircase offers nothing. Out of combat each
    staircase also offers a "Party:" row that carries every party token at once."""
    ends = app._staircases_at(cell)
    if not ends:
        return
    actor = app._current_agent_idx() if app.combat_active else app.selected_idx

    if app.combat_active:
        agent = app.bm.placed_agents[actor] if actor >= 0 else None
        if agent is not None and not app._cell_adjacent_to_agent(agent, cell):
            app._combat_log_add("Move adjacent to the staircase to use it.")
            return

    options = []
    for st, i in ends:
        label = app._staircase_option_label(st, i)
        if label is not None:
            options.append((label, lambda a=actor, s=st.id, e=i: app._use_staircase(s, e, a)))
    if not app.combat_active:                      # a page change is refused in combat anyway
        for st, i in ends:
            label = app._staircase_option_label(st, i)
            if label is not None:
                options.append((f"Party: {label}",
                                lambda a=actor, s=st.id, e=i: app._use_staircase(s, e, a,
                                                                                 party=True)))
    if not options:
        app._flash_status(", ".join(st.name for st, _ in ends) + " is unfinished.")
        return
    app._ask_actor(actor, "action", "Staircase", options, anchor=pos)


# FLAG: Move to C++
def show_item_pickup_menu(app, cell, items, agent_idx, pos):
    """Show context menu to pick up one of the items at this cell."""
    menu_items = []
    for item in items:
        def _pickup(i=item, a=agent_idx):
            items_play.pick_up_floor_item(app, i, a, anchor=pos)
        menu_items.append((f"Pick up {item.name}", _pickup))
    if menu_items:
        app._ask_actor(agent_idx, "action",
                        f"{app._agent_name(agent_idx)}: pick up an item", menu_items,
                        anchor=pos)


# FLAG: Move to C++
def show_item_context_menu(app, cell, items, pos):
    """DM right-click menu for dropped weapons on a cell: remove each item.
    (Relocation is done by left-click dragging the item — see the drag handlers.)"""
    menu_items = []
    for item in items:
        nm = item.name or "item"
        menu_items.append((f"Delete {nm}", lambda i=item: app._delete_item(i)))
        if item.pid >= 0 and item.kind == rpg.MapItemKind.Consumable \
                and item.item.type == rpg.ItemType.Key:
            menu_items.append((f"{nm} opens…",
                               lambda p=item.pid: items_play.show_key_opens_menu(app, p, pos)))
    if menu_items:
        app._ask_dm("action", "Items on this cell", menu_items, anchor=pos)
