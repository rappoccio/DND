# Open items across `plans/`

Swept 2026-12-07. Each item was checked against the code (grep of `gui/`, `spells.json`,
`DND2024_MonsterStats.json`), not just the plan's own status line. Plans that are closed and
verified complete are listed at the bottom so they need no re-check.

Legend: **[code]** = work to do · **[live]** = only a DM live check (`./run.sh`) is owed ·
**[decide]** = needs a user decision before any code · **[stale doc]** = the work is done, the
plan text just wasn't updated.

---

## 1. Real work (code not written)

### Paladin — Oath of Devotion (`plans/CLASS_STATUSES.md`, `plans/archive/OATH_OF_DEVOTION_PLAN.md`)
Only the L3 Sacred Weapon attack bonus exists. Verified absent in the engine:
- [code] L3 Sacred Weapon — weapon damage becomes Radiant while active (Slice 1)
- [code] L7 Aura of Devotion — allies in aura immune to Charmed (Slice 2)
- [code] L15 Smite of Protection — Half Cover after Divine Smite (Slice 3)
- [code] L20 Holy Nimbus — bonus-action aura: radiant damage, advantage vs Fiend/Undead saves, sunlight (Slice 4)
- [code] Oath spells always prepared (Slice 5)
- [stale doc] `CLASS_STATUSES.md` "Remaining work" item 1 is struck through, but the slices are not done.

### Multiclass completion (`plans/MULTICLASS_COMPLETION_PLAN.md`)
Step 0 frozen 2026-11-16; **MC1–MC7 not started** (`tests/test_multiclass_pcs.py` doesn't exist).
- [code] MC1 guard + leaks (allowlist test, G2 `classLevel(Barbarian)`, half-caster round-up, best-of AC)
- [code] MC2/MC3 Python class-gate sweeps (`actions.py`, `menus/*`, `arena.py`, then `main.py`)
- [code] MC4 "Wizard 7 / Fighter 1" displays
- [code] MC5 per-class spellcasting ability
- [code] MC6 pact-slot pool
- [code] MC7 importer; re-import Ezmerelda and Keef against the oracles

### Hover tooltips (`plans/TOOLTIPS_IMPLEMENTATION_PLAN.md`)
- [code] Entire plan not started: no `TooltipManager`, no `gui/tooltips.json`; token hover still
  shows only the name (`_draw_agent_hover_name`). 23 unchecked boxes.

### Chasms and falling (`plans/CHASMS_AND_FALLING_PLAN.md`)
- [decide→code] Plan only (2026-10-22), "Steps (when approved)". Chasm terrain exists as
  impassable; no falling, no chasm death, no shaft bottoms. Ravenloft drops left unpainted.

### NPC learning (`plans/NPC_LEARNING_PLAN.md`)
- [code] Step 6 training + gate (beat Level 4 by 30 pts), then Step 7 training. Code and
  machinery are committed; nothing is trained. The Ranger PIN is lifted, so Step 6 is unblocked.
- (Supersedes `NPC_AUTOMATION_PLAN.md` Steps 11–13, which stay unbuilt by design.)

### Multiplayer (`plans/MULTIPLAYER_PLAN.md`)
- [code] **M8 — real authentication.** Plan says it gets its own document; none written yet.
  (M0–M7 done; `MULTIPLAYER_PLAN_OWED.md` items all landed.)

### General feats (`plans/GENERAL_FEATS_PLAN.md`)
- [done 2026-12-11, GF1–GF8] ~~Fey Touched, Shadow Touched, Polearm Master Pole Strike / Reactive
  Strike, Shield Master Bash + Interpose, Mage Slayer Guarded Mind, War Caster Reactive Spell,
  Charger~~ (`plans/ADDRESSING_OPEN_ITEMS.md`, *General feats open items*).
- Not planned: Telepathic (note-only), Poisoner Brew, Mounted Combatant, Chef / Inspiring Leader.

### Spells (`plans/SPELL_IMPLEMENTATION_PLAN.md`, `CANTRIP_SCALING_HANDOFF.md`)
None of these have a name-keyed path or a special payload in `spells.json`:
- [done 2026-12-09, SP1] ~~**Vicious Mockery bug**: still `attack_type: AttackRoll`, should be a WIS save.~~
- [done 2026-12-10, SP6–SP7] ~~Tier 2 deferred: Holy Aura, Globe of Invulnerability, Time Stop~~ (Antimagic Field not planned, below)
- [done 2026-12-09, SP5] ~~Tier 3 transform: Animal Shapes, Shapechange (wire onto `activateWildShape`)~~
- [done 2026-12-10, SP8a] ~~Tier 3 companions: Find Familiar, Find Steed~~; Animate Objects (kept deferred)
- ~~[decide] Tier 4: Resurrection, True Resurrection, Reincarnate, True Seeing, Darkvision,
  Pass without Trace, Goodberry~~ — decided 2026-12-09: not planned (no combat utility);
  in `memory/known_limitations.md`. Same for Group B lures, Mage Hand, Animate Objects,
  Antimagic Field (deferred to a later pass). Rest: `plans/ADDRESSING_OPEN_ITEMS.md` *Spells*.
- [done 2026-12-09, SP4] ~~Tier 5 A terrain: Move Earth, Passwall, Fabricate, Major Image~~
- [not planned, D1] Tier 5 B illusion lures: Minor Illusion, Project Image, Simulacrum (new NPC behavior)
- [not planned, D1] Tier 5 C: Mage Hand (utility uses)
- [done 2026-12-09, SP3] ~~Tier 5 D: Wind Walk, Etherealness (the DM-set Untouchable condition partly covers it)~~
- [done 2026-12-09, SP2] ~~Tier 5 F: Light (spell), Antipathy/Sympathy, Shillelagh, Absorb Elements (missing
  from `spells.json` entirely)~~
- [done 2026-12-10, SP8b–SP8c] ~~Verify: the 7 conjure summons in `summons.json` are `"verified": false` approximations.~~
  Planar Ally and Gate stay labeled approximations (no SRD block).
- [done 2026-12-11, SP9] ~~`npc_classification_ignore_` drops the spells built in this pass~~ (Light, Major Image, Shapechange, Wind Walk).

### Monsters (`plans/Monster Functionality Needed.md`) — COMPLETE 2026-12-09
- ~~[code] Revenant: regain 10 HP/turn unless it took fire/radiant~~ — already in the data
  (Revenant + Vladimir Horngaard: `regeneration_amount` 10, interrupted by Fire/Radiant, since
  90901b2); regression test added to `tests/test_regeneration.py` 2026-12-09 (c6e00ee). COMPLETE.
- ~~[code] Pack Tactics (wolves, Tough Boss)~~ — done 2026-12-09: `Stats.pack_tactics`, set on
  all 23 stat blocks with the trait; Advantage when a non-Incapacitated ally is within 5 ft of
  the target (`tests/test_pack_tactics.py`, 312/0), committed c6e00ee. Creatures saved before this keep no flag
  until re-added from the monster list.

### Barbarian (`plans/CLASS_STATUSES.md`)
- ~~[code] L14 subclass-capstone GUI buttons~~ — done 2026-12-09: Rage of the Gods, Travel along
  the Tree and Berserker Retaliation hooked up (`tests/test_barbarian_l14_gui.py`), committed
  7504aca, live-checked 2026-12-09. COMPLETE.
- ~~[code] Wild Heart rage/aspect/power choices have no character-setup picker~~ — done
  2026-12-09: Edit Stats rows (Rage form L3, Aspect L6, Power L14, locked while raging), all
  three saved/loaded, and Edit Stats OK no longer refills unless the build changes (d0d6104).
  `tests/test_wild_heart.py`. Live-checked 2026-12-09. COMPLETE.
- Scope-deferred: Bard Countercharm, Dance/Lore L14; Warlock Lessons invocations.

### QOL (`plans/QOL.md`, Open section)
- [x] [code] Wall detection re-runs on every floor load — done, `plans/archive/WALL_CACHE_PLAN.md`
  (WC1–WC5, 2026-12-09). Left over: the blank startup scene in `App.__init__` still detects
  once per launch before a dungeon opens (result discarded).
- [x] [code] Terrain editor zoom/pan matches the main map view — done in 152a62f
  (`terrain_dialogs.py` `_handle_view`, `main.py` `set_view`); confirmed 2026-12-09.
- [x] [live] Player "Attack needs 2–3 clicks" — closed unreproduced with `QOL_PLAN.md` Q0.

### App refactor (`plans/APP_REFACTOR_PLAN.md`)
- [decide] A9 (deferred by user): split `_perform_action` and `_handle_events` into dispatch tables.

### Save layout (`plans/archive/SAVE_LAYOUT_PLAN.md`) — CLOSED 2026-12-09
Steps 5c–10 checked against code: absorbed by Dungeon Releases, New Dungeon, Dungeon Wizard and
`pc_sheets.py` (details in the plan's status line).
- [x] Blocked-cell load bug — fixed `aaba9a6` (creature moved to nearest open cell, named in the
  log; `tests/test_load_blocked_alignment.py`). Swarm of Bats 9 / Pixie 18, lost earlier, not
  restored (user's call).
- [new work] Save run as / run picker: `DungeonLayout.list_runs()` exists, the app only uses `main`.
- [new work] Encounters added to the run with On Deck by encounter: `run_state.add_encounter` is
  never called; Load Encounter replaces a page's creatures instead.

### Dungeon levels — found along the way — COMPLETE 2026-12-09 (plan itself complete 2026-12-08)
`DUNGEON_LEVELS_PLAN.md` is closed: 0.2, Phase 2B step 5 and the Ravenloft acceptance walk
confirmed by the user; Phases 3–4 superseded (Dungeon Wizard, Staircases). Separate work left
from its *Found along the way* list (re-checked against code 2026-12-09). Fix plan:
`plans/ADDRESSING_OPEN_ITEMS.md`, *Dungeon levels open items* — DL1–DL6 done 2026-12-09, live check confirmed; section
complete (only Protection deferred, as new feature work).
- [x] Grapple/shove measure origin-to-origin, not `footprintDistance` — fixed DL1 `bbc9224`.
- [x] Jump preview checks only the landing cell — now uses the engine's line trace
  (`can_jump_to`), DL2 `0272f89`.
- [x] Zones along a move use a straight line — zones, slipping terrain and opportunity attacks
  follow the walked route (`walkRoute`), DL3 `512ac99`.
- [x] Item use at range: no line-of-sight check — now needs `canSee`, DL5 `d2ac083`.
- "Can see within X ft" rules, per rule:
  - [x] Warding Flare, Cutting Words, Bend Luck, Silvery Barbs, Restore Balance — `d20ReactorBase`
    now uses `canSee` (LoS + perception + Blinded), DL4 `482414d`.
  - [x] Beguiling Magic — `canSee` in engine and GUI picker, DL4 `482414d`.
  - [x] Interception — `canSee`, walls included, DL4 `482414d`.
  - [defer] Protection fighting style — not implemented (`dialogs.py:991` "soon"); out of the
    fix plan, recorded in `memory/known_limitations.md`.
- [x] Generated-dungeon regions in native vs fit-to-window pixels — fixed `7d46c9d`
  (`regions_from_grid` scales by `base_map_scale`, single- and multi-floor).

---

## 2. Live checks owed (code committed)

**All validated by the user 2026-12-08.** The plans whose only open item was a live check
are complete and moved to `plans/archive/`.

- [x] [live] Dungeon wizard — W10
- [x] [live] Initiative tracker — T7
- [x] [live] New Dungeon — step 5
- [x] [live] Spell scrolls — SS4
- [x] [live] More species — MS7
- [x] [live] College of Whispers — CW1
- [x] [live] Strahd lair actions — L1–L6b (headless check done)
- [x] [live] Enspelled items — E6 DM pass (headless done)
- [x] [live] Ravenloft items — DM pass
- [x] [live] Untouchable condition
- [x] [live] Secret doors (TestDNDMap party refilled)
- [x] [live] Blank-map generation — multi-floor
- [x] [live] Live-play Nov 4 — phone sheet on a real phone
- [x] [live] Staircases — labels (step 4 says labelled; confirm on screen)

---

## 3. Stale docs — done 2026-12-08

- [x] `BUGS_FROM_LIVE_PLAY.md` `self.hint` / `pending_*` entries struck (L35/L36 DONE); file archived.
- [x] `CLASS_STATUSES.md`: Devotion un-struck in "Remaining work" and marked still open; re-check date added.
- [x] `Spells to wire.md` and the empty `GENERAL_FEATURES_NEEDED.md` moved to `plans/archive/`.
- [ ] `plans/BUGS_FROM_LIVE_PLAY.md~`, `plans/ITEMS_TO_ADD_TO_RAVENLOFT.md~`: git-ignored editor
  backups, left for the user to delete.

---

## 4. Closed and complete — archived 2026-12-08

All moved to `plans/archive/` (`git mv`); every `plans/X.md` path reference in code, tests,
`memory/` and other plans was rewritten to `plans/archive/X.md`.

Arcane Archer · Combat refactor + class split (R0–R6) · Dungeon releases · Grave Domain ·
Items & chests · Join code · Live-play bugfix plan · Live-play Nov 4 · Known bugs & cleanup ·
Multiplayer owed items · NPC automation (Steps 11–13 unbuilt by design, superseded) · QOL plan
Q1–Q5 · Ranger subclasses · Ravenloft items · Species · Staircases · `ITEMS_TO_ADD_TO_RAVENLOFT.md`
· `BUGS_FROM_LIVE_PLAY.md` — and, with their live checks now validated: Dungeon wizard ·
Initiative tracker · New Dungeon · Spell scrolls · More species · College of Whispers · Strahd
lair · Enspelled items.

Not archived: App refactor (A9 still a [decide] item in section 1).

---

## 5. Outstanding bugs

Found along the way and not fixed. A fix to either is an NPC learning plan amendment (E20+),
since both touch the RNG stream and so the determinism golden.

- **[data] Haunting Revenant can't attack.** Its `gui/DND2024_MonsterStats.json` record has all
  three weapon slots empty and no action notes, so it never attacks. `mob_groups` draws it often
  (23 appearances in 1000 arena episodes at 6b.3). Needs its stat block. Found in NPC learning
  6b.3, 2026-12-21.
- **[code] Slow has no effect.** `spells.json` gives Slow no conditions and no engine code keys on
  its name, so casting it does nothing: a PC who prepares it wastes the slot, and the Stone
  Golem's Slow action (2024 MM, recharge 5–6) can't be given. It is also missing from
  `control_priority`. Needs the effect (Speed halved, −2 AC and DEX saves, no reactions, action
  or bonus action, one attack, WIS save at end of each turn). Found in NPC learning 6b.3,
  2026-12-21.
- **[code] Portent planner rolls from the game RNG.** The automated Diviner's planner
  (`npcArmPortent`, `gui/combat_wizard.cpp`) estimates targets' saves through `saveModFor`,
  which rolls a Bless/Bane d4 from the game RNG during planning. The plan's estimate consumes
  real dice; the encounter recorder logs it as an `other` roll, "Portent estimate". Found in
  NPC learning Step 5d.1, 2026-12-15.
- **[code] Death saves add the CON modifier.** `rollDeathSave` (`gui/combat_turn.cpp`) and the
  death save in `beginTurn` add CON, but a Death Saving Throw takes no ability modifier
  (SRD 5.2). Found in NPC learning Step 5d.1, 2026-12-15.
- **[code] The automatic crit loses a hit's riders.** A melee hit on a Paralyzed or Unconscious
  target re-rolls the whole damage as a crit (`applyAttackResult`, `gui/combat_attack.cpp`,
  `rollDamage(... r ...)` after "Re-roll damage with crit flag set") and resets HP to before the
  attack, so Rage, Great Weapon Master, Savage Attacker, Divine Fury, Frenzy, Hunter's Mark and
  the other riders folded in before it are dropped (their dice were rolled). Found in NPC
  learning E20, 2026-12-15.
- **[code] A crit doesn't double Sneak Attack's dice.** `applyCunningStrikeEffect`
  (`gui/combat_rogue.cpp`) rolls the same (sneak dice − Cunning Strike cost)d6 on a crit as on a
  hit, and `buildSneakAttackDice` keeps that (`crit_dice == num_dice`) so the forecast matches the
  roller. SRD 5.2 doubles every damage die of a crit, Sneak Attack's included; the other choice
  riders (Smites, Psionic Strike, Hand of Harm, Brutal Strike, Lifedrinker, the maneuver die)
  already double. The fix is `crit_dice = 2 * dice` in the builder; it changes Level 4 play, so it
  joins the deferred re-record (WIN_PROB_PLAN L6). Found in W3b1, 2026-12-29.
- **[code] Graze after an undone hit keeps the undone damage in `r.total_damage`.** When a
  reaction turns a hit into a miss (Cutting Words, Shield) and the weapon has Graze, the Graze
  amount is added to the voided hit's `total_damage`. HP loss is right (only the Graze amount),
  but the concentration save DC and `processDamageTaken` see the larger total. Found in NPC
  learning E20, 2026-12-15.
- **[code] Sphere spells carry a placeholder radius.** Most `Sphere` entries in `gui/spells.json`
  store `"radius": 15` whatever their text says, so the area drawn and hit is wrong. Text vs stored:
  Fireball 20/15, Delayed Blast Fireball 20/15, Cloudkill 20/15, Fog Cloud 20/15, Incendiary Cloud
  20/15, Insect Plague 20/15, Spike Growth 20/15, Stinking Cloud 20/15, Silence 20/15, Vitriolic
  Sphere 20/15, Calm Emotions 20/15, Hellfire 20/15, Weird 30/15, Mass Cure Wounds 30/15, Meteor
  Swarm 40/15, Circle of Death 60/15, Daylight 60/15, Freezing Sphere 60/15, Sunburst 60/15,
  Symbol 60/15, Earthquake 100/15, Plant Growth 100/10, Shatter 10/15, Confusion 10/15, Acid
  Splash 5/15, Purify Food and Drink 5/15, Teleportation Circle 5/15. Entries with no radius in
  the text (Web, Slow, the illusions, …) need checking against the spell text too. Ice Storm,
  Hunger of Hadar, Sleet Storm and Synaptic Static are right. Also check how the engine turns
  `radius` into cells, so a 20-ft Sphere covers what the rules say. Found in T7.1, 2026-12-17.
- **[code] A 5-ft Sphere or Emanation misses its diagonal neighbours.** `sphereCellsAround`
  (`gui/combat_internal.hpp`) and `BattleMap`'s Sphere template keep the cells within a Euclidean
  radius, so a 5-ft area is a plus of five cells. Investiture of Flame's "within 5 feet of you"
  aura doesn't reach a creature diagonally adjacent to the caster, though the engine counts that
  creature as within 5 ft for melee. 10-ft and wider areas do include the diagonals next to the
  centre. Emanations also ignore the caster's size (measured from its origin cell). Changing the
  shape changes every Sphere, so it needs a decision. Found in T7.4, 2026-12-17. Investiture of
  Flame now opts out with `square_area` (3x3, user 2026-12-18); every other Sphere is unchanged.
- [fixed 2026-12-18] ~~**Unseen carved rooms join initiative.**~~ The carver saves a door cell as floor of the room on one side, so a shut door seen from the other side counted as seeing that room and its On Deck mobs joined combat. `_agents_in_revealed_rooms` (`gui/main.py`) now skips door cells, as the drawn-map flood already did; test `test_carved_room_door_cell_does_not_wake_it`.
- [fixed 2026-12-18] ~~**[data] Lightning Bolt's Line is 30 ft; the rules say 100 ft.**~~
  `spells.json` `length` is now 100 (348/0, golden unchanged). Found at the T7.7 close-out.
- **[code] NPC choice of the T7 aura spells is unchecked.** Yolande's Regal Presence, Lightning
  Ring and Conjure Minor Elementals were live-checked by hand; whether the planners cast them
  well is open. Belongs with NPC learning 6b. Found in T7.3, 2026-12-17.
- [fixed 2026-12-18] ~~**[code] Cloud of Daggers' Cube can't be moved.**~~ A `sub_action`
  "Move Cloud of Daggers" with the new Spell field `moves_zone` (`CombatEngine::moveSpellZone`,
  `spellZoneCenter`): the Magic action teleports the Cube up to 30 ft from where it is, and a
  creature it lands on takes the 4d4, once per turn. On the action bar as "⚡ Move Cloud of
  Daggers"; the range ring is drawn from the Cube. NPCs don't move it (`npcTryRepeatAction`
  skips it), and "on your later turns" isn't enforced. Tests in `test_spells_t7_3.py` and
  `test_picks.py`. Live-checked 2026-12-18.
- **[code] Touch melee spell attacks take the "threatened" Disadvantage.** `executeSpell`
  (`gui/combat_spells.cpp`) imposes Disadvantage on a spell attack when the caster is next to
  an enemy and the spell's range is above 0. That rule is for ranged attacks, but Shocking Grasp
  and Inflict Wounds (range 5) are melee spell attacks, so they get it too. T7.2 added
  `Spell.melee_spell_attack`, which turns it off; it is set only on Steel Wind Strike so far.
  Setting it on the touch spells is the fix. It changes the RNG stream, so the determinism
  golden too. Found in T7.2, 2026-12-17.
- **[code] Counterspell's CON save rounds the wrong way for odd CON below 10.** `stepTopCast` and
  `resolveCounterspellEffect` (`gui/combat_reactions.cpp`) use `abilityMod(cs.con)`, which
  truncates toward zero, so CON 9 saves at +0 (should be −1) and CON 1 at −4 (should be −5). The
  fix is `dndMod` in both places, as `gui/combat_internal.hpp` says to use for saves. No dice
  change, but a save on the boundary can flip. It also skips the bonuses `saveModFor` adds (Bless,
  Bane, auras, items); check those at the same time. Read from the code after `test_alhoon.py`
  failed on a natural 20 from a CON 1 caster against DC 16. Found adding the Alhoon, 2026-12-31.
- **[code] Counterspell rolls a second, unused save.** `stepTopCast` pre-rolls the countered
  caster's CON save in its `is_counterspell` branch, then falls through to the general Save-spell
  pre-roll. That branch's comment says a Counterspell isn't a Save spell, but its `gui/spells.json`
  entry is (`attack_type` Save, `Single`), so `rollSpellSave` rolls again. The first save decides
  the counter; the second consumes a d20 (two with Advantage) and can add a misleading line to the
  log. If the first save failed, its reactors are also enrolled again, so a declined Legendary
  Resistance or Indomitable may be offered more than once. The fix is to skip the general pre-roll
  when `is_counterspell`; it changes the RNG stream, so possibly the determinism golden too.
  `test_counterspell.py` misses it because its hand-built Counterspell isn't a Save spell. Read
  from the code, not reproduced on its own. Found adding the Alhoon, 2026-12-31.
