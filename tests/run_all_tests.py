#!/usr/bin/env python3
"""
Master test runner for all Python test suites.
Runs all test scripts and reports overall results.
"""

import subprocess
import sys
import os

test_scripts = [
    # Combat refactor oracle (COMBAT_REFACTOR_PLAN.md R0) — keep first so a
    # determinism regression fails fast, before the rest of the suite runs.
    "test_determinism.py",

    # Direct unit tests for rules.hpp's free functions (COMBAT_REFACTOR_PLAN.md R3
    # success criterion) — a C++ binary, since rules:: has no pybind11 surface.
    # Kept next to the determinism oracle: both guard the refactor itself.
    "test_rules.py",

    # Engine snapshot/restore round-trip (COMBAT_REFACTOR_PLAN.md R5) — the third
    # refactor guard: proves a restored engine is indistinguishable from the one the
    # snapshot came from (RNG stream, conditions, and parked reaction windows).
    "test_snapshot.py",

    # GUI regression oracle for the combat panel (MULTIPLAYER_PLAN.md Step 0.6) — the
    # fourth guard, and the only suite that covers main.py's rendering at all. Stands
    # App up headlessly and compares a structural capture (section / widget / label /
    # rect / drawn?) of _draw_combat_panel against a golden, so the M2 panel extraction
    # can be proven structurally identical. Kept with the other oracles for the same
    # reason: a layout regression should fail before the rules suites run.
    "test_combat_panel.py",
    # App-refactor oracles (APP_REFACTOR_PLAN.md A0): structural goldens of the board
    # renderer (every draw call of run()'s map layer, per checkpoint) and of the dungeon
    # open / page / floor / staircase flow. Each A1 cut must leave both byte-identical.
    # The draw-call recorder they share is tests/draw_capture.py.
    "test_board_render.py",
    "test_dungeon_pages.py",

    # The legal-action model (MULTIPLAYER_PLAN.md M2, seam S3) — the other half of the
    # panel split: test_combat_panel.py proves the pixels did not move, this proves the
    # availability rules that produced them, with no screen involved. Kept beside it
    # because the pair is only meaningful together.
    "test_action_menu.py",
    "test_barbarian_l14_gui.py",
    "test_command_flee_gui.py",
    "test_rider_chain_gui.py",
    # `App.perform` (M5b, D-M5-1): the action bodies behind the panel's buttons, run by
    # id with no pygame event. Beside the menu suite because it is the menu's other
    # half — what an offered id DOES — and because a remote submit reaches the game
    # through nothing else.
    "test_perform.py",
    # The action offer (M5b, D-M5-2): a player's own turn as one prompt, derived each
    # frame from the menu `perform` checks. Beside it because it is `perform`'s caller
    # for every remote action.
    "test_offer.py",
    # The reaction deadline (M5b, D-M5-7): a player's unanswered reaction is skipped on
    # the frame tick, and only a reaction ever is.
    "test_deadline.py",
    # Movement from the browser (M5c, D-M5-4): the offer's Move row, its cell prompt, and
    # the DM's drag, all through `commit_move`.
    "test_move.py",
    "test_picks.py",

    # Rendered-geometry invariants for the same panel (MULTIPLAYER_PLAN.md M2) — the
    # third leg. The golden proves the structure did not CHANGE and the action menu
    # proves the rules; this one asks what only pixels can answer: does the label fit
    # the button, do two widgets overlap, is a run stacked or laid out side by side,
    # did the panel actually paint. It found F12, which had been wrong since before
    # M2a and which a structural golden can never see.
    "test_gui_headless_smoke.py",

    # Map scale on Set Grid… ("1 square = X ft"): drives the real GridSpanDialog and
    # App._on_grid_span, and checks a 10/15/20-ft square is split into 5-ft cells.
    "test_grid_scale.py",

    # Session roster + token ownership (MULTIPLAYER_PLAN.md M0) — principals, the
    # single authorize() chokepoint, and the `controller` round-trip through a save
    # that renumbers the agent list. Kept with the oracles because it guards a
    # PERSISTED file format: a regression here silently mis-assigns creatures.
    "test_session_roster.py",

    # The prompt bus (MULTIPLAYER_PLAN.md M1) — the first suite that drives a GUI flow
    # with no pygame events: it parks the engine on a real opportunity attack through a
    # real App and answers the window through the bus. Kept with the oracles because it
    # is now the only coverage of main.py's reaction path.
    "test_prompts.py",

    # The relocated prompt builders (MULTIPLAYER_PLAN_OWED.md item 7) — `gui/menus/`.
    # Kept with the oracles because it is the only thing in the suite that BUILDS a
    # top-bar DM menu or a per-feature menu: the relocation shipped a bare method
    # reference that all three of its oracles were green through, and a DM found it in
    # one click.
    "test_menus.py",

    # The lighting editor's base-light button (MULTIPLAYER_PLAN_OWED.md item 10) — the
    # first coverage the editor has ever had. Kept with the oracles because what it
    # guards is not a button but the path from that button to the battle map: the DM
    # who found this had a map he could not light, and a base level that reaches only
    # the file looks identical to one that works until the encounter is reloaded.
    "test_lighting_editor.py",
    "test_editor_zoom_pan.py",
    "test_editor_fit_scale.py",
    "test_generate_named_dungeon.py",
    # Set Grid… left creatures on cells the new, smaller grid didn't have.
    "test_off_grid_agents.py",
    "test_dm_zoom_pan.py",
    "test_ladder_pairing.py",
    "test_floor_align.py",
    # Edge walls block movement, sight and reach (DUNGEON_LEVELS_PLAN.md Phase 2A).
    "test_edge_walls.py",
    # Restore a saved wall set without re-detecting (WALL_CACHE_PLAN.md WC1).
    "test_wall_cache.py",
    "test_wall_cache_save.py",
    "test_wall_cache_load.py",
    "test_wall_cache_redetect.py",
    "test_wall_cache_roundtrip.py",
    "test_jump_preview.py",
    # One sight rule, can_see (ADDRESSING_OPEN_ITEMS.md DL4).
    "test_can_see.py",
    "test_route_zones.py",
    # Wall detection for drawn maps: dark fraction, edges, outside flood, Floor (Phase 2B).
    "test_drawn_wall_detection.py",
    # A new floor starts from the nearest edited floor's edges; disagreements are yellow.
    "test_floor_edge_carry.py",
    # tools/rescale_to_grid.py: page images re-rendered so drawn squares are whole px.
    "test_rescale_to_grid.py",

    # The GameView projection (MULTIPLAYER_PLAN.md M3, seam S1) — the per-viewer read
    # filter, and the only thing a remote client is ever sent. Kept with the oracles
    # because its acceptance criterion is a BYTE-level assertion: a regression here does
    # not break a feature, it quietly hands a player the enemy they cannot see.
    "test_gameview.py",

    # The event projection (MULTIPLAYER_PLAN.md M4b.1, seam S3) — the same filter applied
    # to what HAPPENED rather than to where things are, with the same byte-level checks:
    # an event about a creature in the fog is a hidden token arriving by another route.
    "test_events.py",
    # ...and its delivery (M4b.2, B-3): the sent cursor, `events` frames and
    # `GET /events?since=`. A dropped send must re-send, never leave a gap.
    "test_event_delivery.py",
    "test_playback.py",
    # Human moves slide on the DM screen and reach the stream (M4b.4, B-6 / B-7).
    "test_move_slides.py",
    # The token look and `GET /sprite/<basename>` (M4b.5, B-8).
    "test_sprites.py",
    # The player board's zoom and pan (QOL Q1).
    "test_viewport.py",
    # The phone prompt sheet over the board (live play 2026-11-04).
    "test_prompt_sheet.py",
    # Doors, ladders and staircases on the player board.
    "test_terrain_glyphs.py",
    # The combined initiative/health table and the turn highlight (QOL Q3).
    "test_roster.py",
    # Drag to move on the player board (QOL Q5).
    "test_drag.py",
    # The restore oracle (M6.0): save at the turn boundary, restore into a fresh App, and
    # compare. A ratchet: KNOWN_GAPS shrinks slice by slice and is empty when M6 is done.
    "test_restore_oracle.py",
    "test_board_snapshot.py",
    "test_autosave.py",
    "test_autosave_restore.py",
    "test_autosave_design.py",
    # Reconnect and restart: the client re-claims its seat by principal_id (M6.5).
    "test_reclaim.py",
    # M7, hardening: the roster lock, the limits, the session log, the DM's Table menu.
    "test_hardening.py",
    # Initiative tracker mode (plans/archive/INITIATIVE_TRACKER_PLAN.md T1): the flag and the gate.
    "test_tracker_mode.py",
    # T2: the typed-in turn order (gui/tracker.py), pure Python.
    "test_tracker.py",

    # The masked page image (MULTIPLAYER_PLAN.md M4, D-M4-1) — `GET /map.png`. Kept with
    # the oracles for the same reason as the view: it is the one place the map crosses the
    # wire as ART, so a regression here undoes D-M3-5's filtering in a form no field-level
    # check can see. These read pixels.
    "test_mapimg.py",

    # The route that serves it (MULTIPLAYER_PLAN.md M4, D-M4-1 / D-M4-6) — a real aiohttp
    # server on a real port, driven with stdlib urllib. Kept with the oracles because the
    # render being correct is worth nothing if the middleware hands it to the wrong
    # caller: this is where authentication, the Origin check and the two cache entries are
    # the difference between a masked page and the whole floor plan.
    "test_mapserver.py",

    # The join and the view over the wire (MULTIPLAYER_PLAN.md M4c, D-M4-4 / D-M4c-1..5) —
    # `POST /join` and `GET /state`. Kept with the oracles because `/join` is the ONLY
    # route reachable without proving anything, so its matching order is what decides
    # whose seat a stranger lands in; and because `/state` is the one place a view
    # crosses a thread boundary, where a regression is not a broken feature but
    # `build_view` quietly reading the BattleMap off the pygame thread.
    "test_join.py",
    "test_state.py",

    # The blocking-modal fix (MULTIPLAYER_PLAN.md M4d, D-M4-3 / D-M4d-1..4) — the six
    # nested event loops that used to stall the command queue for as long as a DM read a
    # dialog. Kept with the oracles because the failure it prevents is invisible from the
    # DM's own screen: the app looks fine, and every player's request times out.
    "test_modal_pump.py",
    "test_paste_and_mob_groups.py",
    "test_mob_picker.py",
    "test_mob_groups.py",

    # The push socket and the client it serves (MULTIPLAYER_PLAN.md M4e, D-M4e-1..4) —
    # `WS /live`, `GET /` and the two files beside it, over a real socket with a hand-rolled
    # WebSocket client. Kept with the oracles because this is the route that authenticates
    # ITSELF: the middleware cannot 401 a browser's handshake (A3), so a regression in the
    # first-frame check hands the whole session to anyone who can reach the port — and
    # because it is the first place the frame tick sends a view nobody asked for, where a
    # projection built on the wrong thread is a silent NN1 violation four times a second.
    "test_live.py",
    # The submit path (M5a): the first frame a player sends that changes the game. Kept
    # with the oracles because a gap here is a player answering a prompt that is not theirs.
    "test_submit.py",

    # Atomic encounter saves (MULTIPLAYER_PLAN.md standalone item S1) — the two writes a
    # crash could tear. Kept with the oracles because NN7's autosave ring is built on the
    # assumption these are atomic, and the only way to see the fix is to force the write
    # to fail and find the previous save still whole.
    "test_atomic_saves.py",

    # Core mechanics
    "test_conditions.py",
    "test_combat.py",
    "test_helpers.py",
    "test_spells.py",
    "test_total_cover.py",
    "test_chromatic_orb.py",
    "test_items.py",
    "test_thrown_weapons.py",
    "test_movement.py",
    "test_teleportation.py",
    "test_floors.py",
    "test_staircases.py",
    "test_save_layout.py",
    "test_floor_crops.py",
    "test_link_floor_crops.py",
    "test_dungeon_layout.py",
    "test_run_state.py",
    "test_campaign_import.py",
    "test_campaign_open.py",
    "test_pc_sheets.py",
    "test_new_dungeon_dialog.py",
    "test_load_pcs_multi.py",
    "test_staging_arrivals.py",
    "test_releases.py",
    "test_dungeon_reset.py",
    "test_saves.py",
    "test_staircase_use.py",
    "test_dungeon_frame.py",
    "test_load_encounter_dungeon.py",
    "test_staircase_editor.py",
    "test_ladders_to_staircases.py",
    "test_room_labels.py",
    "test_dungeon_menu.py",
    "test_dungeon_wizard.py",
    "test_wizard_floors.py",
    "test_floor_place.py",
    "test_floor_checklist.py",
    "test_visibility.py",
    "test_light_effects.py",
    "test_heavily_obscured.py",
    "test_fog_cloud.py",
    "test_frightened.py",
    "test_unconscious.py",
    "test_deafened.py",
    "test_poisoned.py",
    "test_petrified.py",
    "test_condition_saves.py",
    "test_hold_person_endturn.py",
    "test_hold_person_held.py",
    "test_incapacitated_movement_restore.py",
    "test_grapple.py",
    "test_death_saves.py",
    "test_heal_revives_downed.py",
    "test_exhaustion.py",
    "test_forced_movement_oa.py",
    "test_reactions.py",
    "test_reckless.py",
    "test_shield.py",
    "test_counterspell.py",
    "test_shield_vs_attack.py",
    "test_shield_vs_spell_attack.py",
    "test_riposte.py",
    "test_d20seen.py",
    "test_savefail.py",
    "test_guarded_mind.py",
    "test_war_caster_reactive_spell.py",
    "test_shield_master.py",
    "test_charger.py",
    "test_polearm_master.py",
    "test_legendary.py",
    "test_turn_start.py",
    "test_npc_automation.py",
    # Agents… → Automate NPCs…: one slider for every red creature (live play 2026-11-04).
    "test_npc_automation_slider.py",
    "test_npc_analysis.py",
    "test_forecast_l1.py",          # WIN_PROB_PLAN W2b: Layer 1 forecast, exact cases + drift guard
    "test_forecast_probe.py",       # WIN_PROB_PLAN W2d: forecast probe + spec bindings (L9)
    "test_rider_dice.py",           # WIN_PROB_PLAN W3b1: BattleMap.clone + rider dice / offer specs
    "test_fixed_save.py",           # WIN_PROB_PLAN W3b3a: fixed-DC save spec vs the rider save rollers (U1, U2)
    "test_forecast_l2.py",          # WIN_PROB_PLAN W3c: Layer 2 turn forecast, hand-worked cases + drift guard (T10, U11)
    "test_npc_visual_events.py",
    # NPC_LEARNING_PLAN.md Step 1: the per-fight simulation trace (gui/sim_trace.py).
    "test_sim_trace.py",
    # NPC_LEARNING_PLAN.md Step 2: GUI Playback of a trace (gui/playback.py).
    "test_sim_playback.py",
    # NPC_LEARNING_PLAN.md Step 3: the headless arena (gui/arena.py).
    "test_arena.py",
    # WIN_PROB_PLAN.md W1: scenario files (tools/scenario.py) and Playback's Fork here.
    "test_scenario.py",
    # Step 5d.1: the encounter record's C++ recorder (every die on the record, E12/E13).
    "test_encounter_record.py",
    # Step 5d.2: the Parquet batch writer, manifest and reader (gui/encounter_store.py).
    "test_encounter_store.py",
    # Step 5d.3: GUI fights recorded into the run (gui/gui_record.py).
    "test_gui_record.py",
    # Step 5d.4: the encounter printer (tools/print_encounter.py, E16).
    "test_print_encounter.py",
    # PC_STATS_VIEWER_PLAN.md V1: the per-PC stat catalogue and bins (analysis/metrics.py).
    "test_analysis_metrics.py",
    # PC_STATS_VIEWER_PLAN.md V2: filter-and-group and the renderer (analysis/viewer).
    "test_pc_stats_viewer.py",
    # NPC_LEARNING_PLAN.md 6b.5: measured band-spell values and bonuses (analysis/spell_values.py).
    "test_spell_values.py",
    # The published spell-value analysis (analysis/spell_analysis.py → SPELL_ANALYSIS.md/.html).
    "test_spell_analysis.py",
    # Step 3b: generated parties (gui/party_gen.py, gui/pc_templates.json).
    "test_party_gen.py",
    # NPC_LEARNING_PLAN.md Step 4: archetypes + the Level 5/6 fallback chain.
    "test_npc_archetypes.py",
    "test_npc_macro_actions.py",
    "test_npc_buffs.py",              # NPC_LEARNING_PLAN.md Step 5b: buff phase + engine-charged bonus actions
    "test_npc_riders.py",             # NPC_LEARNING_PLAN.md Step 5c: automated class riders
    "test_npc_metamagic.py",          # NPC_LEARNING_PLAN.md Step 5c.6: Metamagic (C6) + allies out of areas (C16)
    "test_command_word.py",           # WIN_PROB_PLAN W8a: the automated Command word (F1)
    "test_slot_cover.py",             # WIN_PROB_PLAN W8b: lowest slot that covers the targets (F2, F3)
    "test_control_target.py",         # WIN_PROB_PLAN W8c: control target by P(fail) x damage per round (F4)
    # Step 6: behaviour cloning of Level 4 (gui/ml/).
    "test_ml_bc.py",
    # Step 7: PPO machinery (gui/ml/ppo.py); tiny runs only.
    "test_ml_ppo.py",
    "test_vitality.py",
    "test_resource.py",
    "test_bonus_actions.py",
    "test_terrain_concentration.py",
    "test_summoning.py",
    "test_npc_spells.py",
    "test_npc_flag_roundtrip.py",
    "test_origins.py",
    "test_feats.py",
    "test_dhampir.py",
    "test_species.py",
    "test_species_traits.py",
    "test_species_spells.py",
    "test_species_dragonborn.py",
    "test_species_goliath.py",
    "test_species_sp4.py",
    "test_species_import.py",
    "test_more_species.py",
    "test_more_species_spells.py",
    "test_more_species_actives.py",
    "test_more_species_lupin.py",
    "test_more_species_aasimar.py",
    "test_teleport_slot.py",
    "test_stats_initiative.py",
    "test_attack_bonuses.py",
    "test_wild_heart.py",
    "test_xp_split.py",
    "test_general_feats.py",
    "test_general_feats_g4.py",
    "test_general_feats_g5.py",
    "test_general_feats_g5b.py",
    "test_epic_boons_e1.py",
    "test_epic_boons_e2.py",
    "test_epic_boons_e3.py",
    "test_epic_boons_e4.py",
    "test_element_spells.py",
    "test_fighting_styles.py",
    "test_dual_wield.py",
    "test_reaction_feats.py",
    "test_save_load_weapons.py",
    "test_pact_weapon_drop.py",
    "test_weapon_list.py",
    "test_multiattack_recipes.py",
    "test_evoker_safe_targets.py",
    "test_factions.py",
    "test_emanation.py",
    "test_class_features.py",
    "test_on_damage.py",
    "test_cleric.py",
    "test_grave_domain.py",
    "test_grave_domain_gui.py",
    "test_replay_roundtrip.py",

    # Barbarian features
    "test_barbarian_l1_3.py",
    "test_barbarian_l5.py",
    "test_barbarian_l6.py",
    "test_barbarian_l9_17.py",
    "test_barbarian_l14.py",

    # Wizard features
    "test_wizard_l1_3.py",
    "test_wizard_l3_portent.py",
    "test_wizard_l3_arcaneward.py",
    "test_wizard_l5.py",
    "test_wizard_l6_diviner.py",
    "test_evoker.py",

    # Warlock features
    "test_warlock_l1_5.py",
    "test_warlock_phase2.py",
    "test_warlock_phase3.py",
    "test_archfey.py",

    # Rogue features
    "test_rogue_l1_18.py",
    "test_rogue_cunning_actions.py",
    "test_rogue_phase2.py",
    "test_rogue_thief.py",
    "test_rogue_soulknife.py",
    "test_rogue_assassin.py",
    "test_rogue_arcane_trickster.py",

    # Monk features
    "test_monk.py",
    "test_sleep_2024.py",

    # Fighter features
    "test_weapon_mastery.py",
    "test_fighter.py",

    # Druid features
    "test_druid.py",

    # Paladin features
    "test_paladin.py",
    "test_crit_riders.py",
    "test_paladin_auras.py",

    # Sorcerer features
    "test_sorcerer.py",
    # Tides of Chaos spent for Advantage on Initiative, asked at Begin Combat.
    "test_tides_initiative.py",

    # Bard features
    "test_bard.py",

    # Ranger features
    "test_ranger.py",
    "test_ranger_subclasses.py",   # RANGER_SUBCLASSES_PLAN.md R1–R4
    "test_ranger_arena.py",        # RANGER_SUBCLASSES_PLAN.md R5 (arena, D11)

    # Vampire support (available_hit_points + reduceHPMax bite rider)
    "test_vampire.py",

    # Monster on-hit riders (Roper Reel = data-driven "Pull" forced move)
    "test_roper.py",

    # Regeneration (turn-start HP regain + damage-type / Sunlight interrupt)
    "test_regeneration.py",

    # Vistani Curse "kickback" (caster takes psychic damage when its curse ends)
    "test_vistani.py",

    # Vampire Misty Escape (Gaseous Form self-buff: physical immunity, fly-only, attack/cast lockout)
    "test_misty_escape.py",

    # Bless (SPELLS_TO_WIRE Phase 1: +1d4 to attacks & saves, dies with concentration)
    "test_bless.py",

    # Bane (mirror of Bless: −1d4 to attacks & saves on a failed CHA save, dies with concentration)
    "test_bane.py",

    # Blade Ward (attackers −1d4, concentration) and Booming Blade (weapon attack + Thunder on move)
    "test_blade_ward_booming_blade.py",

    # Haste (SPELLS_TO_WIRE Phase 2: +2 AC, Adv DEX saves, doubled speed, extra action, end-lethargy)
    "test_haste.py",

    # Aid (SPELLS_TO_WIRE Phase 3: +5 current & max HP per target, +5/upcast level, revives downed)
    "test_aid.py",

    # LIVE_PLAY_BUGFIX_PLAN Phase 4 — L42 DEX layers into AC for PCs (is_npc=False) but not NPCs
    # (published final AC), and reaches the weapon to-hit roll; L40 spell-slot state round-trips.
    "test_ac_dex.py",

    # SPELL_IMPLEMENTATION_PLAN Tier 1 — False Life, Longstrider, Expeditious Retreat, Blur,
    # Barkskin, Ray of Enfeeblement, Enlarge/Reduce, Regenerate, Divine Word, Dominate Monster,
    # Mind Blank, Foresight (buff/debuff Stats flags + condition apply/clear + mechanic hooks)
    "test_spells_tier1.py",

    # Cantrip damage scaling by character level (5/11/17): opt-in cantrip_dice_per_tier,
    # monster level-0 pseudo-spells don't scale, True Strike's Radiant rider
    "test_cantrip_scaling.py",
    "test_vicious_mockery.py",
    "test_spells_group_f.py",
    "test_spells_sp3.py",
    "test_spells_sp4.py",
    "test_spells_sp5.py",
    "test_spells_sp6.py",
    "test_spells_sp7.py",
    "test_spells_sp8a.py",
    "test_spells_sp8b.py",
    "test_spells_sp8c.py",

    # Sorcerous Burst's bonus d8 on an 8, capped at the spellcasting ability modifier
    "test_sorcerous_burst.py",

    # Toll the Dead: d12s on a wounded target, nothing on a successful WIS save
    "test_toll_the_dead.py",

    # Divine Intervention D0 (Cleric L10 free-cast resource; L20 Greater-DI 2d4 Wish lock)
    "test_divine_intervention.py",

    # Dead-vs-Unconscious occupancy split (DI SPEC §10, prereq for D2/D3): corpse frees its
    # square, unconscious body still blocks; engine agent_occupancy + helpers.can_place_agent
    "test_dead_unconscious_occupancy.py",

    # Divine Intervention D2 (Raise Dead / Revivify): revives_dead heal clears conditions.dead
    # and restores a corpse; the flag also drives the GUI corpse-pick mode (SPEC §7 D2, §10.5)
    "test_raise_dead.py",

    # Divine Intervention D3 (Animate Dead / Planar Binding): animates_dead routes the corpse-pick
    # to raise an undead servant; binds_creature routes a Cha-save single-target to a control
    # transfer. Both resolve GUI-side; flag round-trips + JSON wiring here (SPEC §7 D3)
    "test_animate_dead.py",

    # Divine Intervention D4 (Magic Circle): a creature-type movement ward (an emanation the chosen
    # species — Fiend, Fey, … — can't cross), in keep-out and reverse trap-inside modes (SPEC §7 D4)
    "test_magic_circle.py",

    # SPELL_IMPLEMENTATION_PLAN Tier 2 (control / terrain / ward): Eyebite, Irresistible Dance,
    # Reverse Gravity, Symbol, Flesh to Stone, Maze, Imprisonment, Resilient Sphere, Forcecage
    # (save-gated conditions, both fail + save paths), Antilife Shell (ward_all_living), and Wall
    # of Stone (sets_wall solid terrain).
    "test_spells_tier2.py",
    "test_spell_wall_of_force.py",
    # Spell Tiers 6–7 T7.1: Synaptic Static, Psychic Scream, Wail of the Banshee, Detonate,
    # Power Word Pain (Pained: Charmed, Speed 10, Disadvantage bar CON saves, CON save to cast).
    "test_spells_t7_1.py",
    # Spell Tiers 6–7 T7.2: Hail of Thorns (direct-cast 5-ft DEX burst), Steel Wind Strike (five
    # melee spell attacks, then a teleport next to a target).
    "test_spells_t7_2.py",
    "test_spells_t7_3.py",
    "test_spells_t7_4.py",
    "test_spells_t7_5.py",
    "test_spells_t7_6.py",   # Mystic Arcanum (T7.6)

    # Dispel Magic (SPELLS_TO_WIRE Phase 4: auto-end level<=slot, else DC 10+level check; clears concentration)
    "test_dispel_magic.py",

    # Wish (duplicate a spell ≤ 8: spend_spell_slot charges the 9th slot, duplicate is a free cast)
    "test_wish.py",

    # --- Previously unregistered suites (added during the tests/ reorg) ---
    "test_advantage_aura.py",
    "test_pack_tactics.py",
    "test_aoe_shared_roll.py",
    "test_balor_attacks.py",
    "test_pit_fiend.py",
    "test_alhoon.py",
    "test_condition_immunities.py",
    "test_legendary_spells.py",
    "test_strahd_lair.py",
    "test_untouchable.py",
    "test_banishment.py",
    "test_arcane_archer.py",
    "test_arcane_shot.py",
    "test_arcane_shot_noroll.py",
    "test_curving_shot.py",
    "test_arcane_archer_high.py",
    "test_arcane_archer_direct.py",
    "test_unnamed_bindings.py",
    "test_send_to_floor.py",
    "test_border_doors.py",
    "test_load_blocked_alignment.py",
    "test_death_burst.py",
    "test_deny_reactions.py",
    "test_doors.py",
    "test_chests.py",
    "test_placed_items.py",
    "test_enspelled_items.py",
    "test_enspelled_cost.py",
    "test_enspelled_lifecycle.py",
    "test_enspelled_gui.py",
    "test_enspelled_npc.py",
    "test_spell_scrolls.py",
    "test_spell_scrolls_gui.py",
    "test_spell_scrolls_play.py",
    "test_ravenloft_items.py",
    "test_ravenloft_bonuses.py",
    "test_ravenloft_damage.py",
    "test_ravenloft_helm.py",
    "test_ravenloft_spells.py",
    "test_ravenloft_rest.py",
    "test_ravenloft_npc.py",
    "test_green_slaad.py",
    "test_npc_multiattack.py",
    "test_permanently_armed.py",
    "test_recharge.py",
    "test_remove_curse.py",
    "test_sanctuary.py",
    "test_short_rest_heal.py",
    "test_warlock_patrons.py",
    "test_eldritch_hex.py",
    "test_create_thrall.py",
    "test_hurl_through_hell.py",
    "test_npc_warlock_blade.py",      # WARLOCK_BLADE_NPC_HANDOFF.md B5: automated Blade features
    "test_weapon_mastery_roundtrip.py",

    # Power Word Kill / Stun HP gates + Mass Heal / Power Word Fortify HP pool
    "test_power_words.py",

    # Multiclassing Phase 2 — per-class level gates (classLevel(cls) >= N, not char_level)
    "test_multiclass_gates.py",

    # Multiclassing Phase 3 — combined-caster-level spell slots (compute_multiclass_slots)
    "test_multiclass_slots.py",

    # Multiclassing Phase 4 — resource-init merge (initialize_multiclass_resources)
    "test_multiclass_resources.py",

    # Multiclassing Phase 5 — GUI save/load round-trip (class_levels + subclasses + merge)
    "test_multiclass_gui_roundtrip.py",

    # Caret, arrows and cut/copy/paste in every typed field (widgets.edit_line)
    "test_text_editing.py",

    # Confirm before saves / big operations overwrite an existing file
    "test_confirm_overwrite.py",

    # Secret doors, and Walls: ON / HIDDEN / OFF
    "test_secret_doors.py",
    "test_fog_menu.py",

    # General feats open items (ADDRESSING_OPEN_ITEMS.md): Fey / Shadow Touched (GF1)
    "test_feat_touched.py",
]

def run_tests():
    """Run all test scripts and collect results."""
    script_dir = os.path.dirname(os.path.abspath(__file__))
    # Tests live in tests/ but the compiled rpg_battle_map.so and the data JSONs
    # (spells.json, DND2024_MonsterStats.json, ...) live in gui/. Run each suite
    # with cwd=gui/ so the engine's cwd-relative JSON loads resolve as before.
    gui_dir = os.path.join(os.path.dirname(script_dir), "gui")
    # Silence the C++ map layer's "[BattleMap] …" stdout diagnostics for every suite (covers even
    # tests that don't import test_helpers). Honored by battleMapVerbose() in the engine.
    # …and keep the autosave ring (NN7) from writing slots beside the repo's maps on every
    # turn start of every suite's fight. test_autosave.py turns it on for its own Apps.
    # …and send the GUI's encounter records (Step 5d.3, gui_record.py) to a scratch folder
    # rather than experiments/from_gui/ or a campaign's run, one batch per fight of every suite.
    import tempfile
    record_root = tempfile.TemporaryDirectory(prefix="rpg_records_")
    child_env = os.environ | {"RPG_QUIET": "1", "RPG_AUTOSAVE": "0",
                              "RPG_RECORD_ROOT": record_root.name}
    total_passed = 0
    total_failed = 0
    failed_scripts = []

    print("\n" + "=" * 70)
    print("  RUNNING ALL TEST SUITES")
    print("=" * 70 + "\n")

    for script in test_scripts:
        script_path = os.path.join(script_dir, script)
        print(f"\n{'=' * 70}")
        print(f"Running: {script}")
        print(f"{'=' * 70}\n")

        result = subprocess.run([sys.executable, script_path], cwd=gui_dir, env=child_env)

        if result.returncode != 0:
            failed_scripts.append(script)
            total_failed += 1
        else:
            total_passed += 1

    print("\n" + "=" * 70)
    print("  OVERALL TEST RESULTS")
    print("=" * 70)
    print(f"Test suites passed: {total_passed}")
    print(f"Test suites failed: {total_failed}")

    if failed_scripts:
        print(f"\nFailed suites:")
        for script in failed_scripts:
            print(f"  - {script}")
    else:
        print("\n✓ All test suites passed!")

    print("=" * 70 + "\n")

    return 0 if total_failed == 0 else 1

if __name__ == "__main__":
    sys.exit(run_tests())
