# Handoff: Wild Heart choice pickers in character setup

Last open Barbarian item (`plans/OPEN_ITEMS.md` → Barbarian, `plans/CLASS_STATUSES.md`).
Written 2026-12-09, at HEAD 7504aca. The engine is finished. The work is GUI and persistence.

## The three choices

| Stats field (bound in `gui/bind_types.cpp:619-623`) | Enum (`bind_types.cpp:1821-1840`) | Level | Engine reads it at |
|---|---|---|---|
| `wild_heart_rage_choice` | `WildHeartRageChoice`: NONE, Bear, Eagle, Wolf | L3 Rage of the Wilds | `combat_barbarian.cpp:302,427`; Wolf ally advantage `combat_attack.cpp:2947` |
| `wild_heart_aspect` | `WildHeartAspect`: NONE, Owl, Panther, Salmon | L6 Aspect of the Wilds | `combat_barbarian.cpp:330-333,438-441` |
| `wild_heart_power` | `WildHeartPower`: NONE, Falcon, Lion, Ram | L14 Power of the Wilds | `combat_barbarian.cpp:349-359,447`; Ram `combat_attack.cpp:3587` |

All three apply only when `barbarian_subclass == BarbianSubclass.WildHeart`.

## Finding: two of the three are not saved

The 2026-12-09 note said all three choices were "JSON/import only". That is true only of
`wild_heart_power`:

- `gui/app_persist.py:563` saves only `agent_wild_heart_power`.
- `gui/agent_loader.py:324-326` loads only `agent_wild_heart_power`.
- `wild_heart_rage_choice` and `wild_heart_aspect` appear in no Python file. Only the C++
  serialization X-macro has them (`gui/battle_map_serialization.cpp:112`). A save and reload
  therefore drops them back to NONE.

Fix this first, then build the picker on top.

## Plan

0. **Refill fix first** (see *Decided* §2 below), as its own commit.
1. **Persistence.** Add `agent_wild_heart_rage_choice` and `agent_wild_heart_aspect` next to
   the power key:
   - save in `app_persist.py:563`;
   - load in `agent_loader.py:324` (same `getattr(rpg_module.<Enum>, name)` pattern; a missing
     key defaults to `"NONE"`, so old saves still load).
   - All three are build choices, not play state, so they do NOT go in `pc_sheets.PLAY_KEYS`.
2. **Picker in the stats dialog** (`gui/dialogs.py`). Copy the Hunter Ranger picker, which is
   the same shape (left/right cycle rows):
   - state: `_hunter_prey_name` / `_hunter_prey_rects` at `dialogs.py:2167-2170`;
   - `open()` params at `dialogs.py:2219`, stored at `:2233`;
   - draw: the `elif self._class_name == "Ranger" and self._subclass_name == "Hunter"` branch
     at `dialogs.py:~3240-3267` (the local `_picker` helper);
   - click: the `for rects, attr in (...)` loop at `dialogs.py:2678`;
   - add the new `*_rects = {}` resets in every other branch at `dialogs.py:3280-3301`. A stale
     rect left there takes clicks for a picker that is no longer drawn;
   - OK callback at `dialogs.py:2853`.
   - New branch: `self._class_name == "Barbarian" and self._subclass_name == "WildHeart"`.
     Rage row at lvl ≥ 3, Aspect at ≥ 6, Power at ≥ 14. Move `npc_checkbox_y` down one row per
     row shown. **Use the Barbarian class level, not the total level**: check what `lvl` means
     in that block before reusing it (multiclass leak; see MC1 in OPEN_ITEMS).
3. **Plumbing.** Thread three new kwargs (`wild_heart_rage_name`, `wild_heart_aspect_name`,
   `wild_heart_power_name`, default `"NONE"`) through:
   - the opener `gui/menus/board.py:~78-90`: read from stats when
     `has_class(Barbarian) and barbarian_subclass.name == "WildHeart"`, like `is_hunter`;
   - `main.py:2918` `_on_stats_ok`, which forwards positionally to
     `app_char_setup.on_stats_ok`, so **add them as keyword args at the end** of both
     signatures, after `versatile_feat`, to avoid shifting the positional list;
   - `app_char_setup.py:~236`: set the three fields when `"Barbarian" in cl_map` and the
     subclass is WildHeart, next to `has_branches_of_the_tree`. Mirror the Hunter
     "explicit choice wins, else keep the existing value" logic. Clear them to NONE when the
     subclass is not WildHeart, so a re-classed barbarian doesn't keep stale choices.
4. **Tests** (container only):
   - a save/load round-trip for all three keys (model: `tests/test_attack_bonuses.py:84`
     `test_stats_dialog_and_save_load`);
   - `on_stats_ok` sets, keeps and clears the fields as above;
   - register any new suite in `tests/run_all_tests.py`;
   - expect a `tests/test_combat_panel.golden.txt` churn only if a `btn_cbt_*` is added (none
     should be).
5. **Docs:** close the item in `plans/OPEN_ITEMS.md` and `plans/CLASS_STATUSES.md`.
6. **Live check (user):** in Edit Stats, set each choice on a Wild Heart barbarian at 3, 6 and
   14. Rage and confirm the log line (Bear resistances / Falcon fly / Lion aura). End Rage, change
   the choice in Edit Stats, Rage again, and confirm the new one applies and the old one is gone.
   Confirm the rows are locked while raging. Save, reload, and confirm the choices survive.

## Decided (user, 2026-12-09): adjust in Edit Stats, no per-Rage popup

RAW (2024 PHB) has Rage of the Wilds and Power of the Wilds chosen each time you Rage, and
Aspect of the Wilds re-chosen on each Long Rest. The user's call is that the table adjusts all
three in **Edit Stats** (board right-click → "Edit Stats", `menus/board.py:190` →
`_open_stats` → `app.stats_dialog`), whenever they want, mid-session included. There is no
Rage-time popup.

Because the choices will be changed during play, two mid-play hazards are part of this item:

1. **Don't change a choice while raging.** The engine applies the choice when Rage starts
   (`combat_barbarian.cpp:302-360`), and `endRage` undoes whatever the choice is when Rage
   *ends* (`:426-450`). Switching Bear → Wolf mid-Rage leaves the Bear resistances stuck at
   0.5×, and switching away from Falcon leaves the fly speed in place. While
   `conditions.raging` is set, draw the three rows read-only (label "(locked while raging)")
   and ignore clicks on them. Test this.
2. **Edit Stats OK refills resources: fix it (decided, user 2026-12-09).**
   `app_char_setup.on_stats_ok` calls `stats.initialize_multiclass_resources()`
   (`app_char_setup.py:266`) and resets `spell_slots_remaining` to max (`:267`), so every
   Edit Stats OK today refills Rage uses, every other resource, and every spell slot. That's
   existing behavior for all classes. It's in scope here because Wild Heart choices will be
   edited mid-day.

   Fix, in `on_stats_ok`:
   - Before applying the dialog, snapshot the **build key**: per-class levels
     (`class_level(cls)` for every `CharacterClass`) plus every subclass field in
     `subclass_fields` (`app_char_setup.py:203`). Also snapshot `{name: r.current}` from
     `stats.resources`, and `list(stats.spell_slots_remaining)`.
   - After `initialize_multiclass_resources()` and the slot reset, recompute the build key.
     **If it's unchanged**, restore each snapshotted resource's `current` as
     `min(old_current, new max)`, and each slot level as `min(old, new max)`. Write resources
     back through `s.resources[name] = r` (the bindings hand back views; see
     `tests/test_combat_panel.py:446` `_set_res`).
   - **If the build changed** (level-up, re-class, new subclass, or a first-time setup where
     there was no prior build), keep today's behavior: everything full.
   - Wild Heart choices, ability scores, feats, HP and so on are **not** part of the build key.
     Editing them must not refill anything.
   - A refill stays available through Long Rest. Nothing else should depend on Edit Stats
     refilling; grep the tests for any that does.

   Tests (one new suite, or add to the Wild Heart one), in the container:
   - Barbarian: spend 1 Rage → Edit Stats OK with only a Wild Heart change → Rage still spent.
   - A caster (e.g. Wizard): spend a slot → Edit Stats OK with only an ability change → slot
     still spent.
   - A level-up through Edit Stats → resources and slots full (old behavior kept).
   - A resource above the new max can't happen for an unchanged build, but cover the clamp
     anyway with a direct unit call.
   - Commit it as its own commit, before the picker, so it can be reverted alone.

## Rules (from CLAUDE.md)

Build and test only in the `rpg_map` container (`./test.sh`). Stage files by name, commit only
when asked, never push. Baseline before starting: 310/0.
