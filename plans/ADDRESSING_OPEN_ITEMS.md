# Addressing open items

Plans for working through `plans/OPEN_ITEMS.md`, one header per group. Each step leaves
`./test.sh` green and gets a regression test in `tests/` (registered in
`tests/run_all_tests.py`). C++ steps need `./build.sh`; pure Python steps don't.

---

## Dungeon levels open items

Drafted 2026-12-09 from the *Found along the way* list of the closed
`DUNGEON_LEVELS_PLAN.md`, re-checked against the code the same day.

**Step 0 FROZEN 2026-12-09** (user): D1, D2, D3 agreed; DL4 includes `d20ReactorBase`;
DL5 uses the full `canSee` check.

**Status 2026-12-09: COMPLETE.** DL1–DL6 committed (`bbc9224` … `dcb2ade`), live check
confirmed by the user.

### Step 0: decisions (frozen 2026-12-09)

- **D1. One sight rule.** "A creature you can see" means: in line of sight
  (`BattleMap::hasLineOfSight`, which already honours wall cells and edge walls) **and**
  perceivable (`canPerceiveTarget`: not Blinded, target not Invisible, …). One engine
  helper, `canSee(bm, viewer, target)` = both, used everywhere below. **Agreed.**
- **D2. Protection fighting style** is new feature work, not a sight fix: out of this plan.
  **Agreed**; recorded in `memory/known_limitations.md` (Fighter — Deferred Features), to
  use D1's helper when built.
- **D3. Zones from the real route.** **Agreed.** Zones and opportunity attacks read
  `bm.lastMovePath()` (the Dijkstra route `moveAgent` took) instead of the straight line.
  Fly, jump, teleport and forced moves keep their own paths (straight line or none), since
  they really are straight.

### DL1 — Grapple and shove use footprint distance

- `combat_contested.cpp` ~L69 (grapple) and ~L658 (shove): replace the origin-to-origin
  Chebyshev with `footprintDistance(attacker.origin, attackerSize, target.origin, targetSize)`.
- **Test:** a Large attacker grapples and shoves a Medium target that touches its far side
  (origin distance 2, footprint distance 1) — accepted; a target one cell beyond — refused.

### DL2 — Jump preview matches the engine

- Factor the line trace out of `BattleMap::jumpAgent` (`battle_map.cpp` ~L849–866) into a
  const query, `canJumpTo(idx, newOrigin) const`, which `jumpAgent` then calls. Bind it as
  `can_jump_to`.
- `main.py` `_update_jump_reachable`: replace the landing-cell `is_blocked` test with
  `bm.can_jump_to(idx, cell)`, so cells behind a wall or an edge wall are no longer offered.
- **Test:** a wall cell and an edge wall between the jumper and an open landing cell —
  `can_jump_to` false, `jump_agent` refuses; an open line — both true.

### DL3 — Zones along a move follow the route taken

- `combat_movement.cpp`: at the walk call sites (~L205, ~L504) use `bm.lastMovePath()`
  instead of `getCellsAlongPath(oldOrigin, newOrigin)`. Check what ~L287 (jump) is, and keep
  the straight line there per D3.
- Opportunity attacks (~L616, marked "interim; plan §11"): same change, if the caller has the
  route; otherwise pass the route in.
- **Test:** a creature walks round a wall; a zone sits on the straight line through the wall
  but off the route — no damage; a zone on the route — damage once.

### DL4 — The sight helper, and the rules that need it

- Add `canSee` (D1) beside `canPerceiveTarget` in `combat_visibility.cpp`.
- **Beguiling Magic:** engine `combat_bard.cpp` ~L294 adds `canSee`; the GUI picker
  (`menus/features.py` ~L604) refuses an unseen target with a log line, like the range check.
- **Interception** (`canIntercept`, `combat_attack.cpp` ~L1659): `canPerceiveTarget` →
  `canSee`.
- **`d20ReactorBase`**: switch to `canSee` too, so the reactions also respect Blinded /
  Invisible (today it checks LoS only). **Agreed 2026-12-09.**
- Sweep: grep comments and `spells.json` / feature text for "you can see" / "can see within"
  and list any other distance-only check found; fix in this step or add to `OPEN_ITEMS.md`.
- **Test:** for Beguiling Magic and Interception, a target in range behind a wall → refused;
  in range and in sight → allowed; Blinded reactor → refused.

### DL5 — Item use at range needs line of sight

- `combat_resources.cpp` ~L136–140: after the distance check, require
  `canSee(user, target)` — the full D1 check (**decided 2026-12-09**).
- **Test:** healing potion at range to an ally behind a wall → invalid; a Blinded user or an
  Invisible ally → invalid; same ally in the open → valid; self-use unaffected.

### DL6 — Close-out

- Tick the items in `OPEN_ITEMS.md`; `memory/known_limitations.md` entries for any of these
  removed; one live check on `./run.sh` (jump preview round a wall, Large grapple).
  **Done 2026-12-09** — docs updated, live check confirmed by the user.

Already done, no step: generated-dungeon region units (fixed `7d46c9d`).

---

## Spells open items

Drafted 2026-12-09 from the *Spells* list in `OPEN_ITEMS.md` and the open tiers of
`SPELL_IMPLEMENTATION_PLAN.md`. Re-checked against the code the same day: none of the
spells below has a payload in `spells.json` or a name-keyed path (Absorb Elements is not in
`spells.json` at all). Rules text is the 2024 PHB / `SRD_CC_v5.2.pdf` unless noted.

**Step 0 FROZEN 2026-12-09** (user). D1, D2, D6, D12 decided by the user; D3–D5, D7–D11 as
drafted. Changes need a dated amendment with a reason. Engulf (D12) applies to Conjure
Celestial too (Radiant) as drafted. SP1–SP5 done 2026-12-09; SP6, SP7, SP8a, SP8b, SP8c done 2026-12-10; SP9 done 2026-12-11. **Spells section COMPLETE.**

### Step 0: decisions

- **D1. Scope of this pass — decided 2026-12-09 (user).** Out of this pass and recorded in
  `memory/known_limitations.md` (*Spell mechanics → Spells left unwired*): Group B illusion
  lures (Minor Illusion, Project Image, Simulacrum), Mage Hand utility uses, Animate Objects,
  Antimagic Field.
- **D2. Tier 4 — decided 2026-12-09 (user): all out**, no combat utility. Resurrection, True
  Resurrection, Reincarnate, True Seeing, Darkvision, Pass without Trace, Goodberry recorded in
  `memory/known_limitations.md` beside D1's list.
- **D3. Vicious Mockery** (2024): WIS save, 1d6 psychic (scaling as now), and on a failed save
  Disadvantage on the target's next attack roll before the end of its next turn — a new
  one-shot condition, `Mocked`.
- **D4. Shillelagh** (2024): bonus action, club or quarterstaff held; for 1 minute its attack
  and damage use the spellcasting ability, its die becomes d8 (d10 at L5, d12 at L11, 2d6 at
  L17), and damage may be Force. Needs a spell-ability override on the weapon attack.
- **D5. Absorb Elements** (XGE; not in the 2024 PHB): added to `spells.json` as a L1 reaction
  on taking acid/cold/fire/lightning/thunder damage: Resistance to that damage (the
  triggering hit included) until the start of the caster's next turn, and the first melee hit
  on its next turn adds 1d6 of that type (+1d6 per slot level). Druid, Ranger, Sorcerer,
  Wizard. Offered through the existing reaction prompt.
- **D6. Terrain (Group A) — agreed 2026-12-09 (user)**, all DM-click placements through the terrain-paint machinery:
  - Passwall — removes wall cells along a line from the clicked wall cell, up to 20 ft deep;
    the cells come back when the spell ends (1 hour = the rest of the encounter).
  - Fabricate — paints floor over Water/Chasm cells in the clicked area (permanent).
  - Major Image — paints an illusory wall (blocks sight, not movement) in a 20 ft cube;
    concentration; gone when it ends.
  - Move Earth — two clicks: a 40 ft-square source area, then a destination; wall cells in
    the source move to the destination. Concentration; one move per cast (the "action to
    move again" each turn is not modeled).
- **D7. Wind Walk:** caster + up to 10 willing creatures within 30 ft gain Fly 300 ft + hover
  and immunity to Prone; while in cloud form they can take only Dash/Disengage. Reverting is a
  click (the 1-minute revert is not modeled).
  *Amended 2026-12-09 (SP3):* the cloud form also has Resistance to Bludgeoning/Piercing/Slashing,
  per the 2024 text; D7 left it out by oversight, and it comes free with the Gaseous Form machinery.
- **D8. Etherealness:** self-cast applies the existing DM `Untouchable` condition; ends by the
  same toggle.
- **D9. Transforms on `activateWildShape`:** Animal Shapes — up to N willing creatures within
  30 ft, each picks a Beast of CR ≤ 4 from `beast_forms.json`. Shapechange — self, any
  creature of CR ≤ caster level from the bestiary (`DND2024_MonsterStats.json`), so
  `activateWildShape` learns a second form source. HP handling follows the 2024 text,
  checked against the SRD in SP5.
- **D10. Tier 2:** Holy Aura (30 ft emanation: allies get Advantage on saves, attackers have
  Disadvantage; a Fiend/Undead that hits one in melee makes a CON save or is Blinded),
  Globe of Invulnerability (10 ft emanation; spells of level ≤ 5, +1 per slot above 6,
  cast from outside cannot affect anything inside), Time Stop (caster takes 1d4+1 turns in a
  row; ends early if an action or effect touches another creature).
- **D11. Companions via `summons.json`:** Find Steed (2024 Otherworldly Steed block, scales
  with slot; fights as an ally — no mounting), Find Familiar (form picker over the existing
  familiar list in `menus/features.py`; can't attack, Help/deliver-touch not modeled).
- **D12. Conjure summons check — agreed 2026-12-09 (user), amended.** The seven
  `"verified": false` blocks are checked against `SRD_CC_v5.2.pdf` and corrected where the SRD
  has them. Conjure Elemental / Conjure Celestial stay summons, and are brought closer to 2024
  by a new action on the summon, **Engulf** (a grapple-like spell action): one creature within
  reach makes a DEX save vs the caster's spell DC; on a fail it takes 8d8 damage of the
  spirit's type and is Restrained. It repeats the save each turn: a success ends it, a fail
  deals another 4d8. Spirit types: Air → Lightning, Earth → Thunder, Fire → Fire,
  Water → Cold (2024); Celestial → Radiant.
- **D11/D12 amended 2026-12-10 (user), after checking `SRD_CC_v5.2.pdf`:**
  - Find Familiar uses the SRD's CR 0 list (Bat, Cat, Frog, Hawk, Lizard, Octopus, Owl, Rat,
    Raven, Spider, Weasel), not the Pact of the Chain list D11 named. Pact of the Chain keeps its
    own six forms.
  - Conjure Elemental / Conjure Celestial have no SRD stat block (the 2024 spirit is
    intangible). They spawn the SRD bestiary Air/Earth/Fire/Water Elemental and Couatl
    (unscaled) instead of the invented `summons.json` blocks. Engulf deals the 2024 damage type
    and adds +1d8 per slot level above the spell's base.
  - Create Undead follows the SRD: bestiary Ghouls / Ghasts / Wights / Mummies, with the
    count and kind set by the slot (6: 3 Ghouls; 7: 4; 8: 5 Ghouls or 2 Ghasts/Wights;
    9: 6 Ghouls, 3 Ghasts/Wights or 2 Mummies), placed one click each, and no concentration.
  - SP8 splits into three steps: SP8a, SP8b, SP8c.

### Steps (proposed; each leaves `./test.sh` green with a regression test)

- **SP1** Vicious Mockery (D3). **Done 2026-12-09** (313/0): `spells.json` → WIS save; one-shot
  `Agent::Conditions::mocked` set on a failed save, consumed by the next weapon or spell attack
  roll, cleared at the end of the target's turn; `tests/test_vicious_mockery.py`.
- **SP2** Group F: Shillelagh (D4), Absorb Elements (D5), Antipathy/Sympathy (WIS save →
  Frightened / Charmed), Light (cast → a torch light source on the target via
  `app_lighting.py`). **Done 2026-12-09** (314/0), `tests/test_spells_group_f.py`:
  - Shillelagh: Bonus Action; `Stats::shillelagh_turns/_weapon` (10 rounds, ticked at turn start,
    cleared by a long rest); `rules::shillelaghOn` gives the imbued Club/Quarterstaff the spell
    ability (if better) and the scaled die at use time — the stored weapon is never altered.
    Force vs the weapon's type is picked automatically (Force when the target takes more from it).
  - Absorb Elements: new `spells.json` entry (Druid/Ranger/Sorcerer/Wizard via
    `helpers._EXTRA_SPELL_CLASSES`), offered in the defender OnHit window like Hellish Rebuke.
    Like Hellish Rebuke it triggers on **weapon attack hits only** — spell damage (Fireball) opens
    no reaction window yet.
  - Antipathy/Sympathy: Frightened on a failed WIS save; the cast-time picker (the curse-choice
    flow, `curse_choice == 1`) swaps it to Charmed. The creature-kind and 120 ft trigger are not
    modeled — the save happens at cast.
  - Light: placed by the engine, not `app_lighting.py` — two light effects anchored to the
    touched creature (Bright 20 ft, Dim 40 ft) so the light moves with it and saves with the map;
    a recast ends the caster's earlier Light.
- **SP3** Etherealness + Wind Walk (D7, D8). **Done 2026-12-09** (315/0), `tests/test_spells_sp3.py`:
  - Etherealness: self-cast (L7, `Help`, range 0) sets the caster's `untouchable`, by name in
    `executeSpell`; no timer, the DM's Untouchable toggle ends it.
  - Wind Walk: `Help`/`Multiple`, 11 targets within 30 ft, a tracked `WindWalk` condition (4800
    rounds, not concentration) → `applyGaseousForm(…, fly_speed = 300)` plus the new
    `Conditions::wind_walk` flag (saved, bound). Fly 300 only, Prone immunity, B/P/S Resistance, no
    attacks or casts. The bonus menu offers a free **☁ End Wind Walk** (`wind_walk_end` →
    `CombatEngine::endWindWalk`), which restores that creature's own speeds; 0 HP ends it too.
    Hover is not modeled separately (no hover flag in the engine), and like Gaseous Form only attacks
    and casts are blocked, not every action other than Dash/Disengage.
- **SP4** Terrain group (D6). **Done 2026-12-09** (316/0), live-checked, `tests/test_spells_sp4.py`:
  - One engine path, `BattleMap::placeTerrainShape` (`place_terrain_shape`): a terrain effect with a
    per-cell `set_terrain` paint (parallel to `cell_indices`) and/or `blocks_sight`, painted and
    restored by the Wall of Stone override pair. A cell painted to anything but Wall also opens an
    auto-detected wall (`openedWall_`; `is_wall_cell`), so Passwall and Move Earth work on image
    walls too. `blocks_sight` cells block `hasLineOfSight` (so combat sight and fog reveal), not
    movement. Both fields are saved; `run_state.keep_current_design` re-paints `set_terrain`.
    Cast branches are name-keyed (`isTerrainShapingSpell`), like Etherealness.
  - Passwall: Rectangle aim (wall cell, then direction), 5 ft × 20 ft (`length` 15 in
    `spells.json`, since `wallCells` counts both ends); wall cells only, doors skipped; 600 rounds,
    not concentration. Creatures still inside when it ends are not ejected.
  - Fabricate: Square 10 ft at the click (3×3 cells: odd squares only); Water/Chasm → floor;
    permanent (`turns -1`), not concentration. It lives in the run, not the dungeon design.
  - Major Image: Square 20 ft (5×5 cells), concentration, 100 rounds. It also blocks spell-area
    pruning through it (the illusion is believed); Investigation to see through is not modeled.
  - Move Earth: two clicks (area, destination) through the wall anchor flow; Square 40 ft (9×9
    cells); wall cells in the area open and rise at the same offset, skipping occupied, door and
    off-grid cells; concentration, 1200 rounds.
  - Fix on the way: a new concentration cast removed **all** the caster's terrain effects
    (`removeTerrainEffectsBySource`); it now removes only concentration ones, as `dropConcentration` does.
- **SP5** Transforms (D9). **Done 2026-12-09** (317/0), live-checked, `tests/test_spells_sp5.py`; HP rule checked
  against the 2024 text (SRD 5.2): the target keeps its own HP, INT/WIS/CHA and creature type, and gains
  Temporary HP equal to the first form's HP, which vanish when the spell ends.
  - Engine: `CombatEngine::applyShapeForm` (`apply_shape_form`) puts a creature into a form on the Wild
    Shape machinery without spending a use: STR/DEX/CON, final AC, speeds, attack count, damage
    multipliers and weapons come from the form; the originals are saved (`Stats::transform_*`, saved) and
    restored by `deactivateWildShape`. Re-shaping keeps the first form's THP. The tracked conditions
    `AnimalShapes` (14400 rounds, not concentration) and `Shapechange` (concentration) revert the form
    when they end; `endShapeForm` (`end_shape_form`) is the Bonus Action end, on the Wild Shape button
    (any class shows "🐾 End <spell>" while in a spell form). A Beast form from Animal Shapes can't cast;
    Shapechange keeps Spellcasting.
  - GUI (`app_transforms.py`): Animal Shapes — Help/Multiple, 12 targets within 30 ft (Enter casts on
    fewer); after the cast the caster picks a Beast per target from `beast_forms.json` (CR ≤ 4), built
    from the bestiary record of the same name (all six have one). Shapechange — the form is picked
    before the cast in the searchable spell browser (render `form_browser`): bestiary, CR ≤ caster
    level (an NPC's own CR), no Construct/Undead; then the caster clicks itself.
  - Not modeled: "must have seen the creature", the form's anatomy limits on actions, Shapechange's
    equipment choice, the form's condition immunities and traits. `beast_forms.json` holds six beasts, so
    Animal Shapes offers six (D9 named that file; the bestiary has 91 Beasts if it should widen).
- **SP6** Holy Aura, Globe of Invulnerability (D10). **Done 2026-12-10** (318/0), live-checked, `tests/test_spells_sp6.py`:
  - Both are `Help` Spheres with an anchored `ActiveSpellEffect`; their rules are name-keyed in
    `rules.hpp` (`holyAuraOver`, `globeShields`), next to the shared reach test `auraEffectReaches`
    (now also behind `hasAdvantageAura`).
  - Holy Aura: a 30-ft Emanation that follows the caster; "creatures of your choice" = the caster and
    its allies (as Crusader's Mantle). Advantage on all saves (`saveAdvantageFor`, so every save
    site), Disadvantage on weapon and spell attack rolls against them, and a Fiend/Undead that hits
    one with a melee (not thrown) attack makes a CON save vs the caster's spell DC or is Blinded until
    the end of its next turn (`ends_at_caster_turn_end`). Death saves are not given Advantage.
  - Globe: immobile, on the caster's cell at cast (10 ft, wall-pruned). A spell of level ≤ 5 (+1 per
    slot above 6) cast by a creature outside has no effect on a creature inside: the executeSpell
    target loop (direct targets and areas) and `zoneSparesTarget` (persistent zones). Name-keyed spell
    paths that bypass the target loop are not covered. The GUI casts a range-0 `Help` Sphere on the
    caster's cell without a click (`_centered_on_caster`).
- **SP7** Time Stop (D10). **Done 2026-12-10** (319/0), `tests/test_spells_sp7.py`, live-checked:
  - `Help`, range 0, self (as Etherealness); name-keyed in `executeSpell` → `CombatEngine::startTimeStop`:
    rolls 1d4+1 extra turns **after** the casting turn (`Conditions::time_stop`, `time_stop_turns` on the
    caster) and sets `time_frozen` on everyone else, which `canTakeReaction` / `saveReactorBase` refuse —
    no OAs, Shield, Counterspell etc. while time is stopped. All three fields saved and bound.
  - Turns: `advance_turn` (and `arena.py`) asks `takes_time_stop_turn` before ending a turn; True ends it
    and begins the caster's next one at the same `turn_idx` (no round tick, no DM-effect tick, no
    legendary phase). `endTurn` counts the turn down; after the last one (or with the caster at 0 HP)
    `endTimeStop` clears the caster and every frozen creature.
  - Ending early: `noteTimeStopTouch` — an attack roll on another creature (`rollInFlightAttack`, hit or
    miss), a shove or grapple, or a spell whose chosen targets or rolled-against targets include
    another creature (`executeSpell`, now a wrapper over `executeSpellBody`). The spell ends at once;
    the current turn plays out and the remaining extra turns are lost.
  - Not modeled: the 1,000 ft limit; objects carried by others; effects created during it that hit
    someone later (zones only tick on others' turns, which don't happen while time is stopped);
    name-keyed spell paths that bypass the target loop.
- **SP8** Find Steed, Find Familiar (D11); conjure summons check + Engulf (D12). Split
  2026-12-10:
  - **SP8a** Find Steed (Otherworldly Steed as three `summons.json` forms, Celestial / Fey /
    Fiend; Fly 60 from a level-4 slot; not concentration; a recast replaces the earlier
    steed) and Find Familiar (SRD CR 0 forms from the bestiary; no attacks; one familiar, so
    a recast replaces it). Not modeled: mounting, Life Bond, and the steed's Bonus Actions
    (Fell Glare, Fey Step, Healing Touch).
    **Done 2026-12-10** (320/0), live-checked, `tests/test_spells_sp8a.py`: steed forms in `summons.json`
    (`fly_from_level` in `compute_summon_loadout`); `SUMMON_SPELL_TO_BESTIARY_FORMS` (a
    cast-time picker over fixed bestiary records, `choose_summon_monster`),
    `ONE_PER_CASTER_SUMMONS`, `NO_ATTACK_SUMMONS` in `app_summons.py`. Fix on the way:
    `dropConcentration` dismissed **every** untimed summon of the caster (a Primal Companion or
    Pact familiar vanished when its owner dropped Bless). It now dismisses only the dropped
    spell's summons (`summon_spell == spell_name`). The steed doesn't vanish when its caster
    dies (not modeled); riding is in `memory/known_limitations.md`. Live check found a crash: the summon preview drew before a form was chosen (`app_board_render.py`, fixed).
  - **SP8b** Data check: Giant Insect to the SRD block (reach 10, +1d4 Poison, spider Web
    Bolt; Venomous Spew and Climb not modeled); Arcane Hand to AC 20, HP = the caster's HP
    max, Clenched Fist 5d8 Force +2d8 per slot level above 5 (the other three hands not
    modeled); Create Undead per the D12 amendment. Planar Ally and Gate have no SRD stat
    block (both are bargaining or portal spells), so they stay labeled approximations.
    **Done 2026-12-10** (321/0), `tests/test_spells_sp8b.py`, live-checked:
    - `summons.json`: Giant Insect's three forms are the SRD block (Large, AC 11 + level, HP 30
      + 10/level above 4, Speed 40, Climb 40, Wasp Fly 40; Poison Jab reach 10, 1d6 + 3 + level
      Piercing + 1d4 Poison); the Spider adds Web Bolt (ranged 60, 1d10 + 3 + level). Arcane Hand:
      `ac_fixed` 20, `hp_from_caster` (the caster's HP max), Clenched Fist 5d8 Force with
      `dice_per_level` 2. Both `verified: true`. The hand's ability scores stay placeholders (an
      object has none). `compute_summon_weapons` builds `attack` + `extra_attacks`; attacks may
      carry `extra_damage`, `ranged`/`range_ft` (DEX) and on-hit `conditions`.
    - Engine: a new weapon rider `SpeedZero` (`Conditions::speed_zeroed`, saved, bound), caster-
      ticked, so `condition_duration` 1 ends it when the insect's next turn starts;
      `canAgentMove` and the GUI budget honor it; a second source's hold survives the first ending.
    - Create Undead: the invented blocks are gone; `SUMMON_SPELL_TO_BESTIARY_GROUPS` offers the
      slot's options (6: 3 Ghouls … 9: 6 Ghouls / 3 Ghasts / 3 Wights / 2 Mummies) from the
      bestiary; `pending.Summon.remaining`/`paid` place them one click each for one slot and one
      action. Esc mid-way forfeits the rest. No concentration, no timer (24-hour control and
      the night / corpse requirements not modeled).
  - **SP8c** Conjure Elemental / Celestial on bestiary blocks + the Engulf action (D12).
    **Done 2026-12-10** (322/0), `tests/test_spells_sp8c.py`, live-checked:
    - The invented `summons.json` blocks are gone. `SUMMON_SPELL_TO_BESTIARY_FORMS` offers the
      SRD Air / Earth / Fire / Water Elemental and the Couatl, unscaled, with their own attacks.
    - Engulf is a spell added to the summon at spawn (`ENGULF_SUMMONS`, `engulf_spell_dict` in
      `app_summons.py`): range 5, DEX save at the summoner's spell save DC (new
      `Spell::fixed_save_dc`, read through `combat.spell_save_dc`), 8d8 of the spirit's type and
      Restrained on a failure; the repeat save at the start of the target's turn deals 4d8 on a
      failure (new `AttackCondition`/`ActiveAgentCondition::dot_on_failed_save`, which the
      ordinary start-of-turn DoT skips) and ends it on a success. Both rolls add 1d8 per slot
      level above 5 (Elemental) / 7 (Celestial). `Spell::engulfs` refuses a second Engulf while
      the first creature is held. A dismissed summon now releases what it holds
      (`dropConcentration` calls `releaseAgentInfluence` on each one); a summon that drops to 0 HP
      already did.
    - Not modeled: the 2024 trigger (a creature entering the spirit's space or starting its turn
      within 5 ft), so Engulf is an action the DM uses on the summon's turn; the intangible spirit
      (the bestiary creature can be hit and killed).
- **SP9** Close-out: `npc_classification_ignore_` list drops the spells built here;
  `SPELL_IMPLEMENTATION_PLAN.md` and `OPEN_ITEMS.md` ticked; one live check on `./run.sh`.
  **Code + docs done 2026-12-11**: Light, Major Image, Shapechange, Wind Walk leave the ignore
  list (baked-in default in `combat_turn.cpp` and `npc_automation_config.json`), so an NPC that
  knows one now classifies as a Caster; Minor Illusion and Mage Hand stay (not built, D1).
  `tests/test_npc_automation.py` pins it (322/0). Live-checked 2026-12-11. **Spells section complete.**

---

## General feats open items

Drafted 2026-12-11 from the *General feats* list in `OPEN_ITEMS.md` and the deferred rows of
`GENERAL_FEATS_PLAN.md`, re-checked against the code the same day. Scope (user): Fey Touched,
Shadow Touched, Polearm Master, War Caster, Charger, Mage Slayer, Shield Master. Out of this
pass: Telepathic (note-only), Poisoner Brew, Mounted Combatant, Chef / Inspiring Leader.

**Step 0 FROZEN 2026-12-11** (user): D3, D4, D6, D9, D10 agreed as drafted; D8 includes the
reach-weapon OA fix; D1, D2, D5, D7 as drafted. Changes need a dated amendment with a reason.
GF1 committed 2026-12-11 (323/0). GF2 committed c370305 (324/0). GF3 committed 0215cb4 (325/0). GF4 committed cce3e31 (326/0). GF5 committed 122acfa (327/0). GF6 committed f5691d0 (327/0). GF7 committed 4ba6399 (328/0). Along the way: two grants
of one spell (High Elf + Fey Touched Misty Step) now each give their free cast
(`grantedFreeLeft` sums, `spendGrantedFree` takes the first with one left).

**Status 2026-12-14: COMPLETE.** GF1–GF8 committed (`8cb3223` … `e92b4b3`), live check confirmed
by the user. Shield Bash stays on the 2024 rule (on your own melee hit; the Reaction is Interpose
Shield). Command (Approach) gets Flee's Dash-only treatment (`commandMoveSource`). Free granted
casts (Misty Step) stay on the 2024 one-slot-per-turn rule (user, 2026-12-14).

### What the code has today

- **Fey / Shadow Touched:** tagged "soon" in `dialogs.py` (~L965). The species work left a
  generic grant, `GrantedSpell` (`species.hpp` ~L341: always prepared, own ability, N free
  casts per Long Rest, slot casting allowed), stored in `Stats::granted_spells` and saved
  (`app_persist.py` ~L462, `agent_loader.py` ~L164). Its comment already names Fey Touched
  as a future source. `syncSpeciesSpells` rebuilds only `source == "species"` entries.
- **Polearm Master:** nothing. `Weapon.heavy` and `reach_ft` exist (Glaive, Halberd, Lance,
  Pike are Heavy + reach 10; Quarterstaff, Spear reach 5).
- **War Caster:** Concentration Advantage done. Reactive Spell: the OA window
  (`buildReactionCheckpoint`, `combat_movement.cpp` ~L705) already offers **every**
  single-target spell to **every** reactor, with no feat gate.
- **Charger:** nothing. Dash is `BattleMap::applyDash` (adds the speeds once more).
- **Mage Slayer:** Concentration Breaker done. Guarded Mind not built.
- **Shield Master:** `canShieldBash` (`combat_core.cpp` ~L223) is the 2014 bonus-action shove
  gate; it is bound but **no GUI path calls it**, so the feat does nothing in play.
  Interpose Shield not built. Rogue Evasion is copied into four save-for-half sites
  (`combat_spells.cpp` ~L1888, ~L1939, ~L3785; `combat_monk.cpp` ~L646).
- **Opportunity attacks** use a fixed 5-ft reach (`detectProvokes`, `const int reach = 1`),
  so a reach weapon gives no 10-ft OA. This affects Polearm Master (D8).

### Step 0: decisions (frozen 2026-12-11)

- **D1. Rules text.** The 2024 PHB. None of these feats is in `SRD_CC_v5.2.pdf`, so the text
  is the PHB's, as summarised in each decision below. Ability score increases stay unapplied
  (GENERAL_FEATS decision #1).
- **D2. Fey Touched / Shadow Touched.** Each feat adds two `GrantedSpell` entries with
  `source "feat:<name>"`, `uses 1` (one free cast per Long Rest), slot casting allowed:
  - Fey Touched: Misty Step + one level-1 Divination or Enchantment spell.
  - Shadow Touched: Invisibility + one level-1 Illusion or Necromancy spell.
  - The chosen spell and the casting ability (INT, WIS or CHA, the one the feat would raise)
    are picked in the Feat dialog, through a small picker next to the checkbox (like
    Elemental Adept's `ElementPickerDialog`). Stored in the grant entries; unticking the feat
    removes its entries. The pick list is the `spells.json` level-1 spells of those schools,
    minus monster-only entries (`YetiChillingGaze`, `ZarielHorridTouch`) and the
    `… Bonus` variants. Today that is: Divination — Comprehend Languages, Detect Evil and Good,
    Detect Magic, Detect Poison and Disease, Hunter's Mark, Identify, Speak with Animals;
    Enchantment — Animal Friendship, Bane, Bless, Charm Person, Command, Dissonant Whispers,
    Heroism, Hex, Hideous Laughter, Silvery Barbs, Sleep; Illusion — Color Spray, Disguise
    Self, Illusory Script, Silent Image; Necromancy — False Life, Inflict Wounds, Ray of
    Sickness.
- **D3. Shield Master — Shield Bash goes 2024.** Replaces the unused 2014 bonus-action gate.
  When the feat holder hits a creature within 5 ft with a melee weapon as part of the Attack
  action while holding a Shield, once per turn: the target makes a STR save (DC 8 + STR mod +
  PB) or is pushed 5 ft or knocked Prone, the attacker's choice. No action cost. GUI: an
  on-hit prompt (Push / Prone / Skip) beside the weapon-mastery riders. The push reuses
  `forceMoveAgent`; Prone the existing condition path.
- **D4. Shield Master — Interpose Shield, automatic.** When the holder succeeds on a DEX save
  against an effect that deals half on a success, is holding a Shield and has its reaction,
  it takes no damage and the reaction is spent. No prompt (it is only spent on a success,
  and the only cost is the reaction). Built as one helper, `rules::dexSaveForHalf(...)`,
  that also carries Rogue Evasion, replacing the four copies. With both Evasion and
  Interpose, Evasion wins (it costs nothing).
- **D5. Mage Slayer — Guarded Mind.** A new option in the `OnSaveFail` window
  (`saveFailOptions`), beside Legendary Resistance: on a failed INT, WIS or CHA save, succeed
  instead. Once per Short or Long Rest (a `Resource`, refilled by both rests). Not a reaction.
  That window covers spell saves only; saves made elsewhere (monster abilities, zone ticks)
  don't offer it — noted in `known_limitations.md`.
- **D6. War Caster — Reactive Spell, and the gate everyone else is missing.** The OA window
  offers spells only to a reactor with War Caster, and only spells with a casting time of one
  Action (`casting_time` empty or `Action`) that target one creature (`Single`), and that the
  reactor can pay for. Everyone else gets melee weapons only. **This takes spell OAs away
  from casters without the feat**, which is the 2024 rule.
- **D7. Polearm Master — Pole Strike.** After taking the Attack action with a Quarterstaff,
  Spear, or a Heavy + Reach weapon, a Bonus Action button "Pole Strike" makes one melee attack
  with the same weapon dealing 1d4 Bludgeoning (plus the ability modifier and the weapon's
  magic bonus). Done by a use-time override on `Attack` (`pole_strike` flag), like
  Shillelagh: the stored weapon is never changed. Runs through `_start_extra_attack`, and
  pauses/resumes the Attack action's remaining swings the way Hew does.
- **D8. Polearm Master — Reactive Strike, and reach-weapon OAs.** `detectProvokes` learns a
  second event: a creature **entering** the reach of a Polearm Master holding a qualifying
  weapon (reach from the weapon's `reach_ft`). It opens a new window, `EnteredReach`, with
  that weapon and Skip. It uses the reaction, isn't an Opportunity Attack (so Sentinel's halt
  doesn't apply and Disengage doesn't stop it), and the mover finishes its move unless the
  strike drops it. **Agreed 2026-12-11, same step:** ordinary OAs use the reactor's longest
  melee reach (as `isThreatened` already does) instead of the fixed 5 ft. Without it, a
  glaive wielder strikes at 10 ft but gets no OA when the same creature walks away.
- **D9. Charger.**
  - Improved Dash: the Dash action adds 10 ft more to the walk Speed (and to fly Speed if the
    creature has one), in `applyDash`.
  - Charge Attack: the engine records the agent's last walk this turn (start cell, route).
    It counts as a charge on a target when the route is at least 10 ft, is straight (the route
    equals the straight line between its ends), and every step brought the mover closer to
    the target. Any attack or other move in between clears it. On a melee hit as part of the
    Attack action, once per turn: +1d8 damage, or push the target up to 10 ft if it is no more
    than one size larger. GUI: an on-hit prompt (+1d8 / Push / Skip).
- **D10. NPC and auto paths** (decider, arena, NPC automation), where nobody is asked:
  Guarded Mind used on the first failed INT/WIS/CHA save; Shield Bash knocks Prone; Charge
  Attack takes +1d8; Reactive Strike always taken; Reactive Spell keeps whatever the decider
  picks among the now-gated options.

### Steps (each leaves `./test.sh` green with a regression test)

- **GF1** Fey Touched + Shadow Touched (D2). Feat dialog picker, grant sync on toggle,
  save/load round-trip, `dialogs.py` tags. Test: ticking the feat adds both grants with the
  chosen ability; one free cast each, then a slot; Long Rest refills; unticking removes them;
  a species grant on the same PC is untouched.
- **GF2** Mage Slayer Guarded Mind (D5). **Done 2026-12-11 (324/0).** Amendment (2026-12-11):
  the use is a `Stats::guarded_mind_used` bool cleared by both rests (the Boon of Fate pattern),
  not an entry in the `resources` map, because `initializeClassResources` clears that map. Test: failed WIS save → offered, success, resource
  spent; a second failure the same rest → not offered; a failed DEX save → not offered;
  Short Rest refills.
- **GF3** War Caster Reactive Spell gate (D6). **Done 2026-12-11 (325/0)**, `tests/test_war_caster_reactive_spell.py`. "Can pay" is `reactionCastableSpells` (the `availableCastableSpells` check without the one-slot-per-turn rule, which governs only the caster's own turn); the OA cast pays with a granted free cast first, else the lowest slot that fits. Test: a caster without the feat gets weapon
  options only; with it, a single-target Action spell is offered and resolves at the mover; a
  Bonus Action spell and an area spell are not offered.
- **GF4** Shield Master Bash + Interpose (D3, D4), with the Evasion helper. **Done 2026-12-11
  (326/0)**, `tests/test_shield_master.py`. The 2014 `canShieldBash` gate and its test are gone.
  The prompt chains with the Mastery riders (`pending_mastery_offer`: class rider → Shield Bash →
  Mastery). Interpose is skipped where a success already takes nothing (save cantrips,
  all-or-nothing effects). Elemental Burst's Evasion now honours Incapacitated, like the other
  three sites. Evasion still halves a *failed* save cantrip, as before (left unchanged). Test: hit within
  5 ft with a Shield → STR save, Push and Prone each; once per turn; no Shield → nothing;
  Interpose zeroes a successful DEX-for-half and spends the reaction, does nothing on a fail
  or without a reaction; Evasion results unchanged at all four sites.
- **GF5** Polearm Master Pole Strike (D7). Test: after an Attack-action swing with a Glaive,
  Pole Strike deals 1d4 Bludgeoning + mod; not offered with a Longsword or before the Attack
  action; spends the Bonus Action; the Glaive's stored damage is unchanged. **Done 2026-12-11 (327/0)**,
  `tests/test_polearm_master.py`. Engine: `Attack.pole_strike`, validated and applied to the local
  weapon copy in `determineAdvantage` (`rules::poleStrikeWeapon`, bound as
  `CombatEngine.pole_strike_weapon`). GUI: `app.pole_strike_weapon` records this turn's qualifying
  Attack-action swing; `start_pole_strike` reuses Hew's pause/resume stash. With Shillelagh active
  on a Quarterstaff, Shillelagh's die still wins over the d4 (left as is).
- **GF6** Polearm Master Reactive Strike + reach OAs (D8). Test: a creature walking into a
  Glaive's 10-ft reach → `EnteredReach` window, strike resolves, move completes; Disengage
  doesn't stop it; a plain Glaive wielder (no feat) gets an OA when a creature leaves 10 ft;
  a Longsword wielder still at 5 ft. **Done 2026-12-11 (327/0)**, in `tests/test_polearm_master.py`.
  `ProvokeEvent.entered` marks the strike; `ReactionWindow::EnteredReach` appended last (saved
  ints unchanged). Both windows now offer only the melee weapons that reach the mover's cell
  (`canAttack`), so a Glaive + Longsword wielder gets the Glaive alone at 10 ft. Reactive Strike
  skips the Sentinel / Relentless Avenger halt and Speedy's OA Disadvantage. `ReactionCtx.source_cell`
  is now bound. The arena's `auto_reaction` already takes the first option (D10).
- **GF7** Charger (D9). Test: Dash adds speed + 10; a 10-ft straight approach then a hit →
  prompt, +1d8 and Push each work; a bent route, a 5-ft approach, a move away, or an attack
  in between → no charge; once per turn; a target two sizes larger can't be pushed. **Done 2026-12-11 (328/0)**,
  `tests/test_charger.py`. The route lives in `MovementController::lastWalk` (set by every committed
  walk in `CombatEngine::moveAgent`; cleared by any other move type, a jump, any attack, and turn
  start); `isChargeOn` also requires the charger still to stand at the route's end. The charge is
  judged before any on-hit rider moves the target. +1d8 is of the hit's first physical type
  (Bludgeoning if none), 2d8 on a crit. The push uses Crusher's size test (footprint ≤ attacker + 1).
  Prompt order on one hit: Charge → Shield Bash → Mastery. NPCs take +1d8 (`autoChargeAttack`).
- **GF8** Close-out. `dialogs.py` status tags to "in"; `GENERAL_FEATS_PLAN.md`,
  `OPEN_ITEMS.md` and `memory/known_limitations.md` updated; one live check on `./run.sh`
  (Fey Touched cast, Shield Bash prompt, Reactive Strike, a charge).
  **Code + docs done 2026-12-11**: Polearm Master tagged "in", War Caster's note names Reactive
  Spell; the plan, `OPEN_ITEMS.md` and `known_limitations.md` updated. Live check done
  2026-12-14 (fixes in `e92b4b3`: oblique charges, dismissed rider = Skip, Command (Flee/Approach)
  Dash-only).
