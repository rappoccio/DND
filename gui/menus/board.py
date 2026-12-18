"""The right-click menus on the board — what the DM gets by right-clicking the map.

Five builders, one per thing a right-click can land on:

  · **a placed agent, out of combat** — the DM menu: edit the token's name, sprite,
    stats, gear and spells, its teams and On Deck state, the Evoker and Fiend extras,
    and three submenus (NPC automation, who controls the token, and its conditions).
  · **an On Deck reserve, in combat** — recall just that one mob.
  · **a creature in the fight, in combat** — toggle its conditions (Prone, Invisible, …).
  · **a downed mob, in combat** — clear it off the board so a PC can take its square.
  · **an empty cell, with fog on** — reveal all fog, or reset it.

The panel's FOG button menu (on/off, DM-screen opacity, reset) lives here too.

A dropped item is the sixth target, and its menu is `dm.show_item_context_menu`.

All five end in `_ask_dm`, for the same reason `dm.py`'s builders do: the owner is
pinned to the DM, never derived from whoever holds the token, so seating a player on a
creature cannot hand them its authoring menu.

`App._handle_events` keeps the part that is about the event: which button, whether the
click is on the map, whether combat is running, and which cell it hit. What a menu offers
once that is settled lives here.
"""

import os

import rpg_battle_map as rpg

from helpers import (_dict_to_armor, _dict_to_item, _dict_to_weapon, attuned_count, is_item_spell,
                     is_scroll)
from net.roster import DM_PRINCIPAL_ID, Role


def show_agent_menu(app, hit, pos):
    """The DM menu for placed agent `hit`, anchored at the click `pos`. The event loop
    only opens it out of combat."""
    pt = app.bm.placed_agents[hit]
    # Capture hit by value for the lambdas.
    def _open_stats(h=hit):
        pt2   = app.bm.placed_agents[h]
        stats = app.combat.get_agent_stats(app.bm, h)
        class_name = stats.character_class.name
        char_level = stats.char_level
        is_npc = stats.is_npc
        npc_spell_groups = app._agent_meta.get(h, {}).get("npc_spell_groups", {})
        armor = app.combat.get_agent_armor(app.bm, h)
        # Get subclass name from stats based on class
        subclass_name = "NONE"
        if class_name == "Barbarian":
            subclass_name = stats.barbarian_subclass.name
        elif class_name == "Wizard":
            subclass_name = stats.wizard_subclass.name
        elif class_name == "Fighter":
            subclass_name = stats.fighter_subclass.name
        elif class_name == "Druid":
            subclass_name = stats.druid_circle.name
        elif class_name == "Monk":
            subclass_name = stats.monk_subclass.name
        elif class_name == "Paladin":
            subclass_name = stats.paladin_oath.name
        elif class_name == "Warlock":
            subclass_name = stats.warlock_subclass.name
        elif class_name == "Rogue":
            subclass_name = stats.rogue_subclass.name
        elif class_name == "Cleric":
            subclass_name = stats.cleric_subclass.name
        elif class_name == "Bard":
            subclass_name = stats.bard_subclass.name
        elif class_name == "Sorcerer":
            subclass_name = stats.sorcerer_subclass.name
        elif class_name == "Ranger":
            subclass_name = stats.ranger_subclass.name
        # Load the specialized sub-choices by class MEMBERSHIP (not just the
        # primary) so a multiclass build surfaces them for the focused class.
        blessed_strike_name = stats.blessed_strike.name if stats.has_class(rpg.CharacterClass.Cleric) else "NONE"
        is_hunter = (stats.has_class(rpg.CharacterClass.Ranger) and stats.ranger_subclass.name == "Hunter")
        hunter_prey_name = stats.hunter_prey.name if is_hunter else "NONE"
        defensive_tactics_name = stats.defensive_tactics.name if is_hunter else "NONE"
        is_wild_heart = (stats.has_class(rpg.CharacterClass.Barbarian)
                         and stats.barbarian_subclass.name == "WildHeart")
        wh_rage = stats.wild_heart_rage_choice.name if is_wild_heart else "NONE"
        wh_aspect = stats.wild_heart_aspect.name if is_wild_heart else "NONE"
        wh_power = stats.wild_heart_power.name if is_wild_heart else "NONE"
        wh_locked = is_wild_heart and app.combat.get_agent_conditions(app.bm, h).raging
        app.stats_dialog.open(
            app.screen, h, pt2.name, stats,
            class_name, char_level,
            app._on_stats_ok,
            is_npc=is_npc,
            npc_spell_groups=npc_spell_groups,
            armor_list=armor,
            subclass_name=subclass_name,
            blessed_strike_name=blessed_strike_name,
            hunter_prey_name=hunter_prey_name,
            defensive_tactics_name=defensive_tactics_name,
            weapon=next((w for w in app.combat.get_agent_weapons(app.bm, h) if w.name), None),
            item_bonuses=app.combat.carried_item_bonuses(app.bm, h),
            wild_heart_rage_name=wh_rage, wild_heart_aspect_name=wh_aspect,
            wild_heart_power_name=wh_power, wild_heart_locked=wh_locked)
    def _open_weapons(h=hit):
        pt2 = app.bm.placed_agents[h]
        weapon_array = app.combat.get_agent_weapons(app.bm, h)
        def _on_weapons_done():
            # Collect the variable-length "Attack N" list from the dialog and save
            # back to the combat engine (C++ pads to >=3). Trailing empty rows are
            # kept as blank weapons; interior empties preserve later indices.
            cpp_weapons = []
            for weapon_dict in app.weapons_dialog.current_weapons:
                if weapon_dict.get("name"):
                    cpp_weapons.append(_dict_to_weapon(weapon_dict))
                else:
                    cpp_weapons.append(rpg.Weapon())
            app.combat.set_agent_weapons(app.bm, h, cpp_weapons)
            app._sync_item_spells(h)
            # Keep has_offhand_attack in sync with the off-hand toggles.
            stats = app.combat.get_agent_stats(app.bm, h)
            stats.has_offhand_attack = any(
                d.get("off_hand", False) for d in app.weapons_dialog.current_weapons)
            app.combat.set_agent_stats(app.bm, h, stats)
        app.weapons_dialog.open(app.screen, h, pt2.name, weapon_array,
                                app.weapon_selection_dialog, _on_weapons_done,
                                app.combat, app.bm,
                                other_attuned=attuned_count(app.combat, app.bm, h, ("items", "armor")))
    def _open_spells(h=hit):
        pt2 = app.bm.placed_agents[h]
        # Own spells only: item-granted entries are derived from the inventory (E3).
        spell_dicts = [app._spell_to_dict(h, j, s)
                       for j, s in enumerate(app.combat.get_agent_spells(app.bm, h))
                       if not is_item_spell(s)]
        def _open_spell_selector():
            app.spell_selection_dialog.show(app.spell_dialog._on_spell_selected)
        app.spell_dialog.open(
            app.screen, h, pt2.name,
            spell_dicts,
            app._on_spell_done,
            add_spell_callback=_open_spell_selector)
    def _open_armor(h=hit):
        pt2 = app.bm.placed_agents[h]
        armor_array = app.combat.get_agent_armor(app.bm, h)
        def _on_armor_done():
            # Collect armor from dialog and save back to combat engine
            cpp_armor = []
            for armor_dict in app.armor_dialog.current_armor:
                if armor_dict.get("name"):
                    cpp_armor.append(_dict_to_armor(armor_dict))
                else:
                    cpp_armor.append(rpg.Armor())
            app.combat.set_agent_armor(app.bm, h, cpp_armor)
            app._sync_item_spells(h)
        app.armor_dialog.open(app.screen, h, pt2.name, armor_array,
                              app.armor_selection_dialog, _on_armor_done,
                              other_attuned=attuned_count(app.combat, app.bm, h, ("items", "weapons")))
    def _open_items(h=hit):
        pt2 = app.bm.placed_agents[h]
        item_array = app.combat.get_agent_items(app.bm, h)
        def _on_items_done():
            app.combat.set_agent_items(
                app.bm, h,
                [_dict_to_item(d) for d in app.items_dialog.current_items
                 if d.get("name")])
            app._sync_item_spells(h)
        app.items_dialog.open(app.screen, h, pt2.name, item_array,
                               app.item_selection_dialog, _on_items_done,
                               other_attuned=attuned_count(app.combat, app.bm, h, ("weapons", "armor")))
    def _edit_safe_targets(h=hit):
        app.safe_target_edit_idx = h
        app._combat_log_add(
            f"Editing safe targets for {app.bm.placed_agents[h].name}: "
            f"click allies to toggle them safe from this Evoker's AoEs "
            f"(Esc or click empty space to finish).")
    def _edit_name(h=hit):
        old = app.bm.placed_agents[h].name
        def _commit(new_name, hh=h, prev=old):
            app.bm.set_agent_name(hh, new_name)
            app._combat_log_add(f"Renamed '{prev}' → '{new_name}'.")
        app.name_prompt.show(old, _commit,
                              title=f"Rename '{old}'")
    def _edit_sprite(h=hit):
        def _commit(path, hh=h):
            app.bm.set_agent_sprite(hh, path)
            app._combat_log_add(
                f"{app.bm.placed_agents[hh].name}: sprite set to "
                f"{os.path.basename(path)}.")
        start = app.sprites_dir if os.path.isdir(app.sprites_dir) else "."
        app.file_browser.open(start, _commit,
                               title="Select Sprite")
    def _toggle_on_deck(h=hit):
        now_reserve = not app.bm.is_agent_on_deck(h)
        app.bm.set_agent_on_deck(h, now_reserve)
        nm = app.bm.placed_agents[h].name
        app._combat_log_add(
            f"{nm}: {'moved to On Deck (reserve)' if now_reserve else 'recalled to the battle'}.")
    _on_deck_label = ("Recall from On Deck" if app.bm.is_agent_on_deck(hit)
                      else "Send to On Deck")
    _menu_opts = [("Edit Name…",   _edit_name),
                  ("Edit Sprite…", _edit_sprite),
                  ("Edit Stats",   _open_stats),
                  ("Edit Weapons", _open_weapons),
                  ("Edit Armor",   _open_armor),
                  ("Edit Spells",  _open_spells),
                  ("Edit Items",   _open_items),
                  ("Set Teams…",   app._open_team_picker),
                  (_on_deck_label, _toggle_on_deck)]
    _hs = app.combat.get_agent_stats(app.bm, hit)
    # Spell scrolls (SPELL_SCROLLS S5): the DM's "reads any scroll" tick, offered once the creature
    # carries a scroll (or already has the tick).
    if _hs.reads_any_scroll or any(is_scroll(it) for it in app.combat.get_agent_items(app.bm, hit)):
        def _toggle_reads_scrolls(h=hit):
            s = app.combat.get_agent_stats(app.bm, h)
            s.reads_any_scroll = not s.reads_any_scroll
            app.combat.set_agent_stats(app.bm, h, s)
            app._sync_item_spells(h)
            app._combat_log_add(f"{app._agent_name(h)} "
                                f"{'can now read any' if s.reads_any_scroll else 'reads only own-class'}"
                                f" spell scrolls.")
        _menu_opts.append((("✓ " if _hs.reads_any_scroll else "") + "Reads any scroll",
                           _toggle_reads_scrolls))
    # Spell slots: DM sets each level's remaining count (0..max) by hand.
    if any(_hs.spell_slots_max):
        def _spell_slots_menu(h=hit, pos=pos):
            st = app.combat.get_agent_stats(app.bm, h)
            smax, scur = list(st.spell_slots_max), list(st.spell_slots_remaining)
            def _arcana(s):
                # Mystic Arcanum (T7.6): the unlocked arcanum grants, each one use per Long Rest.
                return [g for g in s.granted_spells
                        if g.source == "arcanum" and s.is_arcanum_spell(g.name)]
            def _set_all(full, hh=h):
                s = app.combat.get_agent_stats(app.bm, hh)
                s.spell_slots_remaining = (list(s.spell_slots_max) if full
                                           else [0] * len(s.spell_slots_max))
                grants = list(s.granted_spells)    # a bound vector copies: assign it back whole
                for g in grants:
                    if g.source == "arcanum" and s.is_arcanum_spell(g.name):
                        g.free_used = 0 if full else max(1, g.uses)
                s.granted_spells = grants
                app.combat.set_agent_stats(app.bm, hh, s)
                app._combat_log_add(f"{app._agent_name(hh)}: all spell slots "
                                    f"{'restored' if full else 'expended'}"
                                    f"{' (Mystic Arcanum too)' if _arcana(s) else ''}.")
            def _toggle_arcanum(name, hh=h):
                s = app.combat.get_agent_stats(app.bm, hh)
                grants = list(s.granted_spells)
                for g in grants:
                    if g.source == "arcanum" and g.name == name:
                        g.free_used = 0 if g.free_used >= max(1, g.uses) else max(1, g.uses)
                        state = "restored" if g.free_used == 0 else "expended"
                s.granted_spells = grants
                app.combat.set_agent_stats(app.bm, hh, s)
                app._sync_item_spells(hh)
                app._combat_log_add(f"{app._agent_name(hh)}: Mystic Arcanum {name} {state}.")
            def _level_menu(lvl, hh=h, p=pos, parent=None):
                def _set(n, h2=hh):
                    s = app.combat.get_agent_stats(app.bm, h2)
                    slots = list(s.spell_slots_remaining)
                    slots[lvl - 1] = n
                    s.spell_slots_remaining = slots
                    app.combat.set_agent_stats(app.bm, h2, s)
                    app._combat_log_add(f"{app._agent_name(h2)}: level {lvl} spell slots "
                                        f"set to {n}/{s.spell_slots_max[lvl - 1]}.")
                cur = scur[lvl - 1]
                opts = [(("✓ " if n == cur else "") + str(n), (lambda nn=n: _set(nn)))
                        for n in range(smax[lvl - 1] + 1)]
                app._ask_dm("action", f"{app._agent_name(hh)}: level {lvl} slots",
                            opts, anchor=p, actor_idx=hh, parent=parent)
            opts = [(f"Level {lvl}: {scur[lvl - 1]}/{smax[lvl - 1]} ▸",
                     (lambda lv=lvl: _level_menu(lv, parent=app.prompts.answering)))
                    for lvl in range(1, len(smax) + 1) if smax[lvl - 1] > 0]
            for g in _arcana(st):
                lvl = (app.all_spells[app.spell_name_to_idx[g.name]].get("level", "?")
                       if g.name in app.spell_name_to_idx else "?")
                spent = g.free_used >= max(1, g.uses)
                opts.append((f"Arcanum {lvl}: {g.name} {'○ — restore' if spent else '● — expend'}",
                             (lambda n=g.name: _toggle_arcanum(n))))
            opts += [("Restore all", lambda: _set_all(True)),
                     ("Expend all",  lambda: _set_all(False))]
            app._ask_dm("action", f"{app._agent_name(h)}: spell slots", opts,
                        anchor=pos, actor_idx=h, parent=app.prompts.answering)
        _menu_opts.append(("Spell Slots…", _spell_slots_menu))
    # Evoker Wizards only: manage the set of creatures safe from their AoEs.
    if (_hs.character_class == rpg.CharacterClass.Wizard and
            _hs.wizard_subclass == rpg.WizardSubclass.Evoker):
        _menu_opts.append(("Edit Safe Targets", _edit_safe_targets))
        # Overchannel (L14): arm/disarm maximum-damage casting.
        if _hs.char_level >= 14:
            def _toggle_overchannel(h=hit):
                app.overchannel_armed = not app.overchannel_armed
                app._combat_log_add(
                    f"Overchannel {'ARMED' if app.overchannel_armed else 'disarmed'} — "
                    f"{app.bm.placed_agents[h].name}'s next damaging spell (level 1-5) "
                    f"{'deals maximum damage (first use free, then escalating Necrotic self-damage).' if app.overchannel_armed else 'rolls damage normally.'}")
            _menu_opts.append(
                ("Overchannel: " + ("Disarm" if app.overchannel_armed else "Arm"),
                 _toggle_overchannel))
    # Grave Domain Cleric L17: arm/disarm Enhanced Necromancy (a second target for a Channel Divinity use).
    if (_hs.has_class(rpg.CharacterClass.Cleric) and
            _hs.cleric_subclass == rpg.ClericSubclass.GraveDomain and
            _hs.class_level(rpg.CharacterClass.Cleric) >= 17):
        def _toggle_enhanced_necromancy(h=hit):
            app.enhanced_necromancy_armed = not app.enhanced_necromancy_armed
            app._combat_log_add(
                f"Enhanced Necromancy {'ARMED' if app.enhanced_necromancy_armed else 'disarmed'} — "
                f"{app.bm.placed_agents[h].name}'s single-target Necromancy (level 5 or lower) and Grave "
                f"Domain spells "
                f"{'take a second target for a Channel Divinity use.' if app.enhanced_necromancy_armed else 'target one creature.'}")
        _menu_opts.append(
            ("Enhanced Necromancy: " + ("Disarm" if app.enhanced_necromancy_armed else "Arm"),
             _toggle_enhanced_necromancy))
    # Fiend Warlock L10+: choose the Fiendish Resilience damage resistance.
    if (_hs.character_class == rpg.CharacterClass.Warlock and
            _hs.warlock_subclass == rpg.WarlockSubclass.Fiend and
            _hs.char_level >= 10):
        def _choose_fiendish_resilience(h=hit, pos=pos):
            # Force (index 3) is excluded by the feature.
            _types = [("Acid", 0), ("Cold", 1), ("Fire", 2), ("Lightning", 4),
                      ("Necrotic", 5), ("Poison", 6), ("Psychic", 7),
                      ("Radiant", 8), ("Thunder", 9)]
            _opts = [(nm, (lambda hh=h, ii=ix: app._set_fiendish_resilience(hh, ii)))
                     for nm, ix in _types]
            # A genuine submenu: `answering` is the agent menu whose row
            # was just clicked, which is the parent D-M1-2 wants named.
            app._ask_dm("action",
                         f"{app._agent_name(h)}: Fiendish Resilience",
                         _opts, anchor=pos, actor_idx=h,
                         parent=app.prompts.answering)
        _menu_opts.append(("Fiendish Resilience", _choose_fiendish_resilience))
    # NPC automation: hand this agent's turn to the engine (NPC_AUTOMATION_PLAN Step 2).
    # Nested submenu, mirroring the Fiendish Resilience pattern above.
    def _npc_automation_menu(h=hit, pos=pos):
        nm = app.bm.placed_agents[h].name
        def _toggle_automated(hh=h):
            now_auto = not app.bm.is_agent_npc_automated(hh)
            app.bm.set_agent_npc_automated(hh, now_auto)
            app._combat_log_add(
                f"{app.bm.placed_agents[hh].name}: NPC automation "
                f"{'ENABLED' if now_auto else 'disabled'}.")
        def _difficulty_menu(hh=h, p=pos):
            def _set_diff(level, h2=hh):
                app.bm.set_agent_npc_automation_difficulty(h2, level)
                app._combat_log_add(
                    f"{app.bm.placed_agents[h2].name}: automation difficulty = "
                    f"{'manual' if level == 0 else level}.")
            _cur_d = app.bm.get_agent_npc_automation_difficulty(hh)
            _diff_opts = [
                (("✓ " if i == _cur_d else "") +
                 ("0 (manual)" if i == 0 else f"Level {i}"),
                 (lambda lv=i: _set_diff(lv)))
                for i in range(7)]
            app._ask_dm("action",
                         f"{app._agent_name(hh)}: automation difficulty",
                         _diff_opts, anchor=p, actor_idx=hh,
                         parent=app.prompts.answering)
        def _strategy_menu(hh=h, p=pos):
            _strats = [
                ("Simple",              rpg.NpcAutomationStrategy.Simple),
                ("Prefer Target Caster", rpg.NpcAutomationStrategy.PreferTargetCaster),
                ("Prefer AOE",          rpg.NpcAutomationStrategy.PreferAOE),
                ("Prefer Range",        rpg.NpcAutomationStrategy.PreferRange),
                ("Prefer Hide",         rpg.NpcAutomationStrategy.PreferHide),
                ("Prefer Control",      rpg.NpcAutomationStrategy.PreferControl),
                ("Prefer Heal",         rpg.NpcAutomationStrategy.PreferHeal),
                ("Prefer Support",      rpg.NpcAutomationStrategy.PreferSupport),
                ("No-op (Cower)",       rpg.NpcAutomationStrategy.NoOp)]
            def _set_strat(strat, h2=hh):
                app.bm.set_agent_npc_automation_strategy(h2, strat)
                app._combat_log_add(
                    f"{app.bm.placed_agents[h2].name}: automation strategy = {strat}.")
            _cur_s = app.bm.get_agent_npc_automation_strategy(hh)
            _strat_opts = [
                (("✓ " if s == _cur_s else "") + label,
                 (lambda st=s: _set_strat(st)))
                for label, s in _strats]
            app._ask_dm("action",
                         f"{app._agent_name(hh)}: automation strategy",
                         _strat_opts, anchor=p, actor_idx=hh,
                         parent=app.prompts.answering)
        _auto_label = ("Automated: ON" if app.bm.is_agent_npc_automated(h)
                       else "Automated: off")
        _sub_opts = [(_auto_label, _toggle_automated),
                     ("Difficulty ▸", _difficulty_menu),
                     ("Strategy ▸",   _strategy_menu)]
        app._ask_dm("action", f"{nm}: NPC automation", _sub_opts,
                     anchor=pos, actor_idx=h,
                     parent=app.prompts.answering)
    _menu_opts.append(("NPC Automation ▸", _npc_automation_menu))
    # Ownership (MULTIPLAYER_PLAN.md M0): hand this token to a player.
    # One submenu on the existing agent menu, never a new dialog — the
    # target user procedure pins that down. Reuses the name prompt for
    # seating someone new, exactly as Edit Name… does.
    def _controller_menu(h=hit, pos=pos):
        app._sync_roster_tokens()   # ✓ marks must reflect the live records
        _cur = app.roster.controller_of(h)

        def _assign(pid, hh=h):
            app.bm.set_agent_controller(hh, pid)
            app._sync_roster_tokens()
            app._save_session()
            app._combat_log_add(
                f"{app.bm.placed_agents[hh].name}: controlled by "
                f"{app.roster.display_name(pid)}.")

        def _seat_new(hh=h):
            def _commit(name, h2=hh):
                name = (name or "").strip()
                if not name:
                    return
                p = app.roster.add_principal(name, role=Role.PLAYER)
                _assign(p.id, h2)
            app.name_prompt.show("", _commit, title="Seat a new player")

        _opts = [(("✓ " if _cur == DM_PRINCIPAL_ID else "") + "DM",
                  (lambda: _assign(DM_PRINCIPAL_ID)))]
        for _p in app.roster.players():
            _opts.append((("✓ " if _cur == _p.id else "") + _p.display_name,
                          (lambda pid=_p.id: _assign(pid))))
        _opts.append(("Seat a new player…", _seat_new))
        app._ask_dm("action",
                     f"{app._agent_name(h)}: who controls this token?",
                     _opts, anchor=pos, actor_idx=h,
                     parent=app.prompts.answering)
    _menu_opts.append(("Controller ▸", _controller_menu))
    _menu_opts.append(("Conditions ▸",
                       lambda h=hit, p=pos: show_conditions_menu(
                           app, h, p, parent=app.prompts.answering)))
    if app._mob_clearable(hit):   # a mob at 0 HP that isn't a corpse yet
        _menu_opts.append((f"Remove '{pt.name}'", lambda h=hit: app._remove_downed_mob(h)))
    if app._send_pages():
        _menu_opts.append(("Send to floor ▸", lambda h=hit, p=pos: show_send_to_floor_menu(
            app, h, p, parent=app.prompts.answering)))
    app._ask_dm("action", f"{app._agent_name(hit)} — DM menu",
                 _menu_opts, anchor=pos, actor_idx=hit)


def show_on_deck_recall_menu(app, hit, pos):
    """In combat, the per-mob counterpart to the On Deck section's group Deploy rows:
    recall reserve `hit` alone. Reserves sit outside initiative, so this never disturbs
    the current actor's turn."""
    nm = app.bm.placed_agents[hit].name
    def _recall_one(h=hit, label=nm):
        app._deploy_on_deck_idxs([h], label)
    app._ask_dm("action", f"{nm}: On Deck reserve",
                 [(f"Recall '{nm}' from On Deck", _recall_one)],
                 anchor=pos, actor_idx=hit)


# The 5e conditions the DM can toggle by hand, as (label, Conditions flag). Exhaustion is
# a level, not a flag, and gets its own submenu.
DM_CONDITIONS = [("Blinded", "blinded"), ("Charmed", "charmed"), ("Deafened", "deafened"),
                 ("Frightened", "frightened"), ("Grappled", "grappled"),
                 ("Incapacitated", "incapacitated"), ("Invisible", "invisible"),
                 ("Paralyzed", "paralyzed"), ("Petrified", "petrified"),
                 ("Poisoned", "poisoned"), ("Prone", "prone"), ("Restrained", "restrained"),
                 ("Stunned", "stunned"), ("Unconscious", "unconscious"),
                 # Not a 5e condition: the DM's two-way seal for a creature still in the fight
                 # but out of everyone's reach (Etherealness, Strahd phased into a wall/floor).
                 ("Untouchable", "untouchable")]

# The conditions that carry Incapacitated with them (PHB 2024). Incapacitated is set with
# any of them and cleared only once none is left, unless the DM toggles it directly.
_INCAPACITATING = ("paralyzed", "petrified", "stunned", "unconscious")


def toggle_condition(app, idx, flag):
    """Flip one condition flag on `idx`, with the side effects the rules tie to it, and log
    it. Returns the new state."""
    c = app.combat.get_agent_conditions(app.bm, idx)
    on = not getattr(c, flag)
    setattr(c, flag, on)
    if flag in _INCAPACITATING:
        if on:
            c.incapacitated = True
        elif not any(getattr(c, f) for f in _INCAPACITATING):
            c.incapacitated = False
    if flag == "unconscious" and on:
        c.prone = True                  # falls Prone; waking up leaves it Prone
    if not on:
        # Clear the bookkeeping that hangs off a condition, so a stale source can't linger.
        if flag == "grappled":
            c.grappler_idx = -1
        elif flag == "charmed":
            c.charmed_by = -1
        elif flag == "restrained":
            c.netted = False
        elif flag == "invisible":
            c.invisible_persists_on_action = False
    app.combat.set_agent_conditions(app.bm, idx, c)
    label = next(lb for lb, f in DM_CONDITIONS if f == flag)
    app._combat_log_add(f"DM: {app._agent_name(idx)} is {'now' if on else 'no longer'} "
                        f"{label}.")
    return on


def show_conditions_menu(app, hit, pos, parent=None):
    """The DM's condition toggles for agent `hit`: one ✓ row per 5e condition, plus the
    exhaustion level. Toggling a row reopens the menu, so several can be set in a row;
    Esc or a click outside closes it."""
    c = app.combat.get_agent_conditions(app.bm, hit)

    def _toggle(flag, h=hit, p=pos):
        toggle_condition(app, h, flag)
        show_conditions_menu(app, h, p)

    def _exhaustion_menu(h=hit, p=pos):
        cur = app.combat.get_agent_conditions(app.bm, h).exhaustion_level

        def _set(n, hh=h):
            cc = app.combat.get_agent_conditions(app.bm, hh)
            cc.exhaustion_level = n
            app.combat.set_agent_conditions(app.bm, hh, cc)
            app._combat_log_add(f"DM: {app._agent_name(hh)} exhaustion set to {n}.")
            show_conditions_menu(app, hh, p)
        opts = [(("✓ " if n == cur else "") + str(n), (lambda nn=n: _set(nn)))
                for n in range(7)]
        app._ask_dm("action", f"{app._agent_name(h)}: exhaustion", opts,
                     anchor=p, actor_idx=h, parent=app.prompts.answering)

    opts = [(("✓ " if getattr(c, flag) else "") + label, (lambda f=flag: _toggle(f)))
            for label, flag in DM_CONDITIONS]
    opts.append((f"Exhaustion: {c.exhaustion_level} ▸", _exhaustion_menu))
    # In combat this is the creature's whole right-click menu, so it carries Send to floor too
    # (out of combat the DM menu that opened it has its own row).
    if app.combat_active and app._send_pages():
        opts.append(("Send to floor ▸", lambda h=hit, p=pos: show_send_to_floor_menu(
            app, h, p, parent=app.prompts.answering)))
    app._ask_dm("action", f"{app._agent_name(hit)}: conditions", opts,
                 anchor=pos, actor_idx=hit, parent=parent)


def show_clear_mob_menu(app, hit, pos):
    """In combat, clear a downed mob off the board at the DM's discretion, freeing its
    square for a PC. `hit` has already passed `App._mob_clearable`."""
    nm = app.bm.placed_agents[hit].name
    app._ask_dm("action", f"{nm}: downed",
                 [(f"Clear mob '{nm}'", lambda h=hit: app._clear_mob(h))],
                 anchor=pos, actor_idx=hit)


def show_remove_mob_menu(app, hit, pos):
    """Out of combat, delete a downed mob's corpse from the board. `hit` has already passed
    `App._mob_clearable`."""
    nm = app.bm.placed_agents[hit].name
    app._ask_dm("action", f"{nm}: downed",
                 [(f"Remove '{nm}'", lambda h=hit: app._remove_downed_mob(h))],
                 anchor=pos, actor_idx=hit)


# D-M7-6: the most cells "this room" may be. A room is bounded by walls and doors, so this
# only bites on an open map, where the flood would otherwise run to the edges.
ROOM_CAP = 4000


def show_fog_menu(app, pos):
    """Manual overrides on the persistent explored mask: the room under the click
    (D-M7-6), everything, or back to fully fogged."""
    def _reveal_all_fog():
        app.bm.reveal_all_fog()
    items = []
    cell = app._screen_to_cell(*pos)
    if cell is not None:
        items += [("Reveal this room", lambda c=cell: set_room_fog(app, c, revealed=True)),
                  ("Fog this room", lambda c=cell: set_room_fog(app, c, revealed=False))]
    items += [("Reveal all fog", _reveal_all_fog),
              ("Reset fog", lambda: reset_fog(app))]
    app._ask_dm("action", "Fog of war", items, anchor=pos)


def reset_fog(app):
    """Re-fog the whole current floor, then re-reveal what the party can see right now
    (so tokens are not left standing in the dark). Shared by the right-click fog menu
    and the panel's Reset Fog button; the cleared mask is written out on the next save."""
    app.bm.clear_fog()
    app._mark_fog_dirty()
    app._flash_status("Fog reset")
    app.session_log.add("The DM reset the fog of war.")


FOG_OPACITIES = (100, 75, 50, 25)


def show_fog_button_menu(app, pos):
    """The panel's FOG button: turn fog on/off, set how opaque the DM's own screen draws
    it, or reset it. Opacity is the DM console's only — the players' fog stays opaque."""
    items = [("Fog: turn OFF" if app.show_fog else "Fog: turn ON",
              lambda: app._set_fog(not app.show_fog)),
             (f"Opacity: {app.fog_opacity}% ▸",
              lambda: _fog_opacity_menu(app, pos, parent=app.prompts.answering)),
             ("Reset fog…", lambda: confirm_reset_fog(app, pos))]
    app._ask_dm("action", "Fog of war", items, anchor=pos)


def _fog_opacity_menu(app, pos, parent=None):
    """Opacity choices for the DM's fog overlay. Below 100% the DM can see through the
    fog, so enemy tokens standing in it are drawn as well."""
    items = [(("✓ " if pct == app.fog_opacity else "") + f"{pct}%",
              lambda p=pct: app._set_fog_opacity(p)) for pct in FOG_OPACITIES]
    app._ask_dm("action", "Fog opacity (DM screen)", items, anchor=pos, parent=parent)


def confirm_reset_fog(app, pos):
    """The panel's Reset Fog button: one confirm step, since a stray click would
    otherwise throw away everything the party has explored on this floor."""
    app._ask_dm("action", "Reset fog on this floor?",
                [("Reset fog", lambda: reset_fog(app)), ("Cancel", lambda: None)],
                anchor=pos)


def set_room_fog(app, cell, revealed: bool) -> int:
    """Reveal or re-fog the room around ``cell`` (`BattleMap.room_cells`). Returns how many
    cells it touched. Re-fogging then re-reveals what the party can see right now, as
    Reset fog does, so a room someone is standing in does not go dark around them."""
    cells = app.bm.room_cells(cell, ROOM_CAP)
    for c in cells:
        app.bm.set_explored(c, revealed)
    if not revealed:
        app._mark_fog_dirty()
    capped = " (capped: no walls closed it)" if len(cells) >= ROOM_CAP else ""
    app._flash_status(f"{'Revealed' if revealed else 'Fogged'} {len(cells)} cells{capped}")
    app.session_log.add("The DM revealed part of the map." if revealed
                        else "The DM fogged part of the map.")
    return len(cells)


def show_send_to_floor_menu(app, hit, pos, parent=None):
    """Move creature `hit` to another page of the dungeon (App._send_to_page), one row per
    page, by floor. The DM's view stays on this page."""
    pages = sorted(app._send_pages(), key=lambda p: (p.z, p.id))
    opts = [(f"Floor {p.z}: {p.id}", (lambda pg=p, h=hit: app._send_to_page(h, pg)))
            for p in pages]
    app._ask_dm("action", f"{app._agent_name(hit)}: send to floor", opts,
                 anchor=pos, actor_idx=hit, parent=parent)
