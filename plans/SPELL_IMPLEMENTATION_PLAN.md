# Spell Implementation Plan (Reconciled)

_Reconciled 2026-07-24. Supersedes `Spells to wire.md` (hand list) and folds in a
full audit of `gui/spells.json` (405 spells)._

This is the single source of truth for spell wiring. It merges:
1. The hand-maintained `Spells to wire.md` completion log.
2. A programmatic audit of all 405 spells (payload flags + name-keyed code paths).
3. The engine's own authoritative out-of-scope list
   (`npc_classification_ignore_`, `gui/combat_turn.cpp:2616`).

## Functional-classification method

A spell is **functional** if *either*:
- **Payload-bearing** — JSON carries damage, a `conditions` list, or a special
  flag (`terrain_effect`, `teleportation_spell`, `dispels_magic`, `hp_pool`,
  `revives_dead`, `animates_dead`, `effects_on_begin_turn`, …); **or**
- **Name-keyed** — the spell name is a string literal in `gui/*.cpp|hpp|py`.

| Category | Count |
|---|---|
| Functional (JSON payload) | 202 |
| Functional (name-keyed only) | 91 |
| **Not wired (neither)** | **112** |
| Total | 405 |

> ⚠️ Name-keyed ≠ provably complete (a few could be partial stubs). The 112
> "not wired" spells are the real backlog and drive the tiers below.

---

## ✅ Completed (from `Spells to wire.md`, verified against code)

| Spell | Wiring evidence |
|---|---|
| Bless | name-keyed (`"Bless"`) |
| Haste | name-keyed |
| Aid | name-keyed |
| Dispel Magic | name-keyed + `dispels_magic` |
| Animate Dead | `animates_dead` flag |
| Power Word: Fortify | `hp_pool` + `pool_is_temp_hp` |
| Power Word: Stun | `condition_hp_threshold` |
| Power Word: Kill | `instant_kill_threshold` |
| Mass Heal | `hp_pool: 700` |

### ✅ Discrepancy — Animal Shapes (resolved 2026-12-09, SP5: wired onto `applyShapeForm`)

`Spells to wire.md` marks **Animal Shapes** done, but the audit finds **no
name-keyed path and no payload** for the spell. The underlying **WildShape
transform machinery does exist** (`activateWildShape`/`deactivateWildShape` in
`combat_resources.cpp`, driven by `beast_forms.json` for Druid Wild Shape), but
nothing routes the *spell* Animal Shapes into it. **Action:** either wire Animal
Shapes onto WildShape (see Tier 3/transform) or correct the checkbox. Treated as
**not done** below.

---

## Tier 1 — Quick wins (combat-relevant, reuse existing mechanics)  ✅ DONE (2026-07-24)

Mostly data + a small flag on machinery that already exists. All 12 implemented via new
`Agent::Stats` buff/debuff flags (round-tripped through agent_loader/main.py/rpg_bindings),
condition apply/clear branches keyed off the condition names below, and JSON payloads.

| Spell | Lvl | Effect | Implementation |
|---|---|---|---|
| False Life | 1 | 2d4+4 temp HP | data-only: `hp_pool:9` + `pool_is_temp_hp` (fixed avg, no dice) |
| Longstrider | 1 | +10 ft speed | `Longstriding` cond → `longstrider_bonus` on `speed_walk` |
| Expeditious Retreat | 1 | Dash as bonus action | `ExpeditiousRetreat` cond → grants `has_cunning_action` (Dash/Disengage/Hide bonus) |
| Blur | 2 | Attackers have disadvantage | `Blurred` cond → `attackers_disadvantage` (Blindsight/Truesight carve-out not modeled) |
| Barkskin | 2 | AC floor 17 | `Barkskinned` cond → raises `base_ac` to 17 (`barkskin_ac_bonus` delta) |
| Ray of Enfeeblement | 2 | CON save → disadv attacks + −1d8 dmg | `Enfeebled` cond → `enfeebled` (attack disadv + rollDamage −1d8); STR-test approx |
| Enlarge/Reduce | 2 | ±1d4 weapon dmg | `Reduced` cond (debuff) via `size_damage_dice`; `Enlarged` handler latent (needs mode selector) |
| Regenerate | 7 | Heal 4d8+15 + 1 HP/turn | `type:Heal` burst + `Regenerating` cond → `regeneration_amount` (turn-start heal) |
| Divine Word | 7 | CHA save, HP-threshold effects | bespoke name-keyed block (die / Blind+Deaf+Stun / Blind+Deaf / Deaf); banish out of scope |
| Dominate Monster | 8 | Charmed control | `Charmed` cond (Wis save, re-save on damage); also fixed Dominate Person/Beast stubs |
| Mind Blank | 8 | Immunity to Psychic + Charmed | `MindBlank` cond → `immune_charm` + Psychic mult 0 |
| Foresight | 9 | Advantage on all + attackers disadvantage | `Foresight` cond → `has_foresight` (attack+save adv) + `attackers_disadvantage` |

## Tier 2 — Control / terrain / ward (reuse existing chokepoints, more work)

Leverage wall `terrain_effect`, Magic Circle movement-ward, petrify snapshots,
and Banishment.

**Status: 11 / 15 DONE + tested** (`tests/test_spells_tier2.py`, all green 2026-07-29).
The 4 remaining are the plan's "new-mechanic" items (see build order step 4).

| Spell | Lvl | Effect | Reuse | Status |
|---|---|---|---|---|
| Antilife Shell | 5 | 10-ft keep-out emanation | Magic Circle `movementWardBlocks` (`ward_all_living`) | ✅ done |
| Wall of Stone | 5 | Solid wall | terrain effect `sets_wall` → `TerrainType::Wall` | ✅ done |
| Flesh to Stone | 6 | CON save → Restrained → petrified | CON save → Restrained + re-saves (petrify simplified out) | ✅ done |
| Eyebite | 6 | WIS save → Asleep / Panicked / Sickened | WIS save → Frightened | ✅ done |
| Irresistible Dance | 6 | WIS save → Charmed + waste movement | WIS save → Incapacitated + re-save | ✅ done |
| Resilient Sphere | 4 | DEX save → enclosed, can't act/be targeted | DEX save → Incapacitated | ✅ done |
| Forcecage | 7 | Trap target in cage | `Forcecaged` cond (+ Box seal, teleport-out CHA gate) | ✅ done |
| Reverse Gravity | 7 | DEX save AoE, fall upward | Sphere: 6d6 bludgeoning + Prone (save-for-half) | ✅ done |
| Symbol | 7 | Harmful glyph AoE | Sphere: 10d10 Necrotic (Death rune, save-for-half) | ✅ done |
| Maze | 8 | Banish to demiplane | INT save → Incapacitated + INT re-save | ✅ done |
| Imprisonment | 9 | WIS save → removed from play | WIS save → Incapacitated (no escape) | ✅ done |
| Holy Aura | 8 | Team emanation: adv saves / disadv attacks vs allies | Paladin / `grants_advantage_aura` framework | ✅ done (SP6) |
| Globe of Invulnerability | 6 | Blocks spells ≤ L5 in emanation | anti-spell bubble (emanation prune exists) | ✅ done (SP6) |
| Antimagic Field | 8 | Suppress magic in emanation | **new** — largest item in tier | ⬜ deferred (not planned this pass, `known_limitations.md`) |
| Time Stop | 9 | 1d4+1 extra turns | Haste extra-action / turn-injection | ✅ done (SP7) |

## Tier 3 — Summon / conjure / transform subsystem

Two frameworks unlock a big cluster at once.

**Summon framework** — ✅ **DONE (data-side, 2026-07-29).** The scaling-spirit
framework (`compute_summon_loadout` + `SUMMON_SPELL_TO_SPIRIT`, auto-loaded from
`gui/summons.json` — renamed from `summon_spirits.json`) is keyed by spell name, so
every spell below is now castable via the existing GUI form-picker / placement /
concentration-dismissal flow with **zero code change** — each is one or more JSON
records in `summons.json`. Tests: `tests/test_summoning.py`.
- ✅ Summon Beast (2), Summon Fey (3), Summon Undead (3), Summon Elemental (4),
  Summon Dragon (5), Summon Shadowspawn (5), Summon Fiend (6) _(already present)_
- ✅ Summon Aberration/Celestial/Construct _(already present)_
- ✅ Conjure Elemental (5), Conjure Celestial (7) _(SP8c: SRD bestiary Elementals / Couatl + Engulf)_
- ✅ Giant Insect (4), Arcane Hand / Bigby's (5), Create Undead (6),
  Planar Ally (6), Gate (9) _(added; SP8b: Giant Insect / Arcane Hand to the SRD block, Create
  Undead as bestiary groups; Planar Ally and Gate have no SRD block and stay approximations)_
- **Animate Objects (5)** — _explicitly deferred in `Spells to wire.md`; keep deferred._

> **Caveats on the newly-added blocks.** The seven conjure/named summons carry
> `"verified": false` — they are combat-sim approximations, **not** transcribed PHB
> cards, and should be rechecked against the book. In 2024 RAW several of them
> (Conjure Elemental, Conjure Celestial) are AoE/utility effects, not summons; they
> are modeled here as scaling summon-spirits per this tier's design. `Gate` is
> 9th-level-only, so its stat block cannot upcast (HP does not grow). No ally-side
> turn *driver* was added — summoned spirits use the existing NPC/ally automation.

**Transform framework** — ✅ **DONE (SP5, 2026-12-09)** via `applyShapeForm`:
- Animal Shapes (8) _(resolves the discrepancy above)_, Shapechange (9)
  _(Shapechange is also tracked in Tier 5 Group E — same spell, wire once)_

**Companions (lower combat priority):** ✅ Find Familiar (1), Find Steed (2) _(SP8a, 2026-12-10)_.
_Phantom Steed is out of scope — see below (needs mounts)._

## Tier 4 — Borderline (decide case-by-case before building)

| Spell | Lvl | Note |
|---|---|---|
| Resurrection (7), True Resurrection (9), Reincarnate (5) | — | Revive framework exists (Raise Dead/Revivify wired); variants |
| True Seeing (6), Darkvision (2) | — | Truesight exists (epic boon); quick sense-buffs |
| Pass without Trace | 2 | Stealth +10 — relevant if PreferHide is expanded |
| Goodberry | 1 | 1 HP heal — trivial, marginal value |

---

## Out of scope (utility / exploration / social / illusion / flavor)

Not planned, per the Combat-Sim-Only rule. **Bolded** entries are confirmed by
the engine's own `npc_classification_ignore_` list, several with documented
reasons:

- **Mage Armor** — AC pre-baked into stat blocks.
- **Phantom Steed** — needs a mount system.
- **Feather Fall, Levitate** — need a vertical axis.
- **Creation, Disguise Self,
  Dancing Lights, Elementalism, Druidcraft, Guidance, Thaumaturgy, Mending,
  Detect Magic/Thoughts/Evil and Good, Speak with Animals,
  Animal Messenger, Animal Friendship, Commune, Scrying, Arcane Eye, Locate
  Object, Legend Lore, Tongues, Nondetection, Pass without Trace, Hallucinatory
  Terrain, Unseen Servant, Create or Destroy Water, Control Weather** — flavor /
  out-of-combat utility (engine ignore list).

  > **Promoted out of this list by user (now Tier 5):** Shapechange, Wind Walk,
  > Major Image, Minor Illusion, Light, Mage Hand. When these are built, the
  > engine's `npc_classification_ignore_` list must drop them too. _Done 2026-12-11
  > (SP9): Light, Major Image, Shapechange, Wind Walk dropped; Minor Illusion and Mage
  > Hand stay (not built, `known_limitations.md`)._

Other clearly out-of-scope utility not in the ignore list: Comprehend Languages,
Identify, Illusory Script, Silent Image, Alter Self, Arcanist's Magic Aura,
Enthrall, Locate Animals or Plants, Magic Mouth, Rope Trick, Spider Climb, Tiny
Hut, Water Breathing, Private Sanctum, Secret Chest, Awaken, Commune
with Nature, Telepathic Bond, Teleportation Circle, Tree Stride,
Contingency, Find the Path, Guards and Wards, Magic Jar, Programmed
Illusion, Transport via Plants, Word of Recall, Instant Summons,
Magnificent Mansion, Sequester, Clone, Demiplane, Glibness, Astral Projection,
Floating Disk, Message, Prestidigitation.

> **Promoted out of this list by user (now Tier 5):** Fabricate, Passwall, Move
> Earth, Etherealness, Project Image, Simulacrum, Antipathy/Sympathy, Shillelagh.

## Tier 5 — User-promoted (combat relevance confirmed by user)

The user reviewed the out-of-scope list and confirmed the spells below have real
combat relevance. They have been **removed from the out-of-scope lists above** and
are tracked here. Grouped by the mechanic each reuses; the user's original
rationale is preserved as _Why_.

**Group A — Terrain modification** ✅ done 2026-12-09 (SP4). — reuse the wall carve + terrain-paint
machinery from Wall of Stone / `terrain_effect` (create *and* destroy cells
mid-combat):

| Spell | Lvl | Effect | Reuse / notes |
|---|---|---|---|
| Move Earth | 6 | Relocate a ~40 ft wall segment | terrain carve + repaint (move cells) |
| Passwall | 5 | Remove one wall square mid-combat | terrain carve (inverse of Wall of Stone) |
| Fabricate | 4 | Create a bridge over water/chasm | terrain paint floor over Water/Chasm cells |
| Major Image | 3 | CREATE (not destroy) terrain mid-combat | terrain paint, create-only |

_Why (user):_ Move Earth moves 40 ft of wall; Passwall removes one wall square;
Fabricate bridges water/chasms; Major Image can at least create terrain.

**Group B — Illusion lures** ⬜ not planned this pass (D1, `known_limitations.md`). — needs a new NPC "investigate the illusion"
behavior: enemies that cannot see the caster (Hiding/Invisible) path toward the
illusion; used to group enemies for AoE (BG-style) or distract:

| Spell | Lvl | Effect | Reuse / notes |
|---|---|---|---|
| Minor Illusion | cantrip | Lure unseeing enemies to a point; Study check to disbelieve | **new** lure/investigate AI |
| Project Image | 7 | Like Minor Illusion, but the lured agent takes the Attack action against it | lure + attack |
| Simulacrum | 7 | Pre-combat self-copy that fights like a summons | summon framework (Tier 3) + halved-stat caster clone |

_Why (user):_ Minor Illusion groups enemies via a Study check; Project Image
draws an Attack action; Simulacrum is a pre-combat self-summons.

**Group C — Mage Hand utility:** ⬜ not planned this pass (D1).

| Spell | Lvl | Effect | Reuse / notes |
|---|---|---|---|
| Mage Hand | cantrip | Grant advantage (Rogue Legerdemain), push agents, open doors | shove/push + door-open + advantage grant |

**Group D — Movement / targetability:** ✅ done 2026-12-09 (SP3).

| Spell | Lvl | Effect | Reuse / notes |
|---|---|---|---|
| Wind Walk | 6 | Fly speed (cross chasms/water) | fly movement (`npcMovementType` fly) |
| Etherealness | 7 | Move up to speed, untargetable until leaving the plane | removed-from-play/untargetable + free move (Blink/Forcecage family) |

**Group E — Transform:** ✅ done 2026-12-09 (SP5).

| Spell | Lvl | Effect | Reuse / notes |
|---|---|---|---|
| Shapechange | 9 | Nearly identical to Wild Shape | `activateWildShape` — **dedup with Tier 3 transform (same spell)** |

**Group F — Buffs / debuffs (near-Tier-1 data):** ✅ done 2026-12-09 (SP1–SP2).

| Spell | Lvl | Effect | Reuse / notes |
|---|---|---|---|
| Light | cantrip | Torch-equivalent light source | existing lighting system |
| Antipathy/Sympathy | 8 | Inflict Frightened (antipathy) or Charmed-lure (sympathy) | Frightened + Charmed conditions |
| Shillelagh | cantrip | Bonus-action True-Strike-like buff for bludgeoning weapons; **melee attack + damage use the spellcasting ability, not STR/DEX** | True Strike buff + new spell-ability-override flag on Weapon/Stats |
| Absorb Elements | 1 | Reaction: halve incoming (elemental) damage | damage-halving (resistance) as a reaction |

_Why (user):_ Light = torch in the existing light system; Antipathy/Sympathy
inflicts Frightened/Charmed; Shillelagh ≈ True Strike (bludgeoning, bonus action,
spellcasting-ability melee stat); Absorb Elements should halve damage.

## Tier 6 — Wall of Force (user-promoted 2026-12-16) ✅ DONE (WF1–WF2, 2026-12-17)

_Why (user):_ very strong, so very popular, and only 5th level. Found during NPC learning
Step 6b.1: the spell sits in the Wizard build pools (`pc_templates.json`) but has no effect.
Its `spells.json` entry is `Harm`/`Single` with no damage and no condition, so casting it
spends the action and does nothing.

| Spell | Lvl | Effect (SRD 5.2) | Reuse / notes |
|---|---|---|---|
| Wall of Force | 5 | Invisible wall within 120 ft, concentration, up to 10 min. Either a flat wall of ten contiguous 10×10-ft panels, or a hemispherical dome / globe of radius up to 10 ft. Nothing physically passes through it. It is immune to all damage, Dispel Magic can't remove it, and Disintegrate destroys it at once. A creature in the wall's space is pushed to a side of the caster's choice, with no save. | Wall of Stone's `sets_wall` cell creation, plus concentration end-of-effect cleanup (as other concentration terrain). A dome around one enemy works like Forcecage without the CHA teleport gate. |

Points to settle before building:
- **Sight vs. passage.** The wall is invisible: it blocks movement, attacks and spells
  through it, but not sight. Find out whether the engine separates line of sight from line
  of effect. Wall of Stone's terrain blocks both. If they aren't separate, Wall of Force
  needs a new terrain flag (e.g. a `force_wall` cell that `canSee` passes and movement and
  targeting refuse).
- **Shapes to support.** The minimum is a straight line of panels and a 10-ft-radius dome
  around a chosen point. Arbitrary panel layouts are out.
- **Interactions.** Disintegrate removes it (targeting the wall). Dispel Magic ignores it.
  Etherealness and teleports: teleport crosses it, the Ethereal Plane does not.
- **Automation (Level 4 / NPC learning 6b.1).** Two uses for the planner: (a) dome the
  strongest enemy (isolate it, as with Forcecage), and (b) a line that splits the enemy group
  or seals a corridor between the party and the melee. (a) is enough for the first pass. Once
  it's wired, Wall of Force goes into the Wizard preferred-spell bands at level 9.
- **GUI.** Placement on the DM console, like Wall of Stone's. Cells drawn translucent,
  since the wall is invisible to the creatures but the DM must see it.
- **Tests.** A new `tests/test_spell_wall_of_force.py`: blocks movement and attacks through
  the wall, doesn't block sight, ends with concentration, Disintegrate removes it, Dispel
  Magic doesn't.

## Tier 7 — NPC learning 6b.1 preferred spells + Mystic Arcanum (user-promoted 2026-12-17) ✅ DONE (T7.1–T7.7, 2026-12-18)

_Why (user):_ the 6b.1 preferred-spell tables (`plans/NPC_LEARNING_PLAN.md`) name spells the
engine lacks, plus Warlock Mystic Arcanum for the 11–17 bands. NPC learning 6b is paused
until this tier is done. Spell text is SRD 5.2 / PHB 2024 / Xanathar's, except the three
marked *other source*, whose text the user supplied. Every row below was checked against
the source text by the user (2026-12-17); Mental Prison, Power Word Pain and Conjure Minor
Elementals were corrected from the user's pasted text.

**A. Missing from `spells.json`:**

| Spell | Lvl | Effect (summary) | Reuse / notes |
|---|---|---|---|
| Hail of Thorns | 1 | Bonus action, self, conc 1 min. The next ranged weapon hit before it ends: the target and each creature within 5 ft of it make a DEX save, 1d10 piercing, half on success. +1d10/slot. | Ensnaring Strike / smite rider. |
| Cloud of Daggers | 2 | Action, conc 1 min. 5-ft cube within 60 ft; 4d4 slashing (no save) to each creature in it at cast, and when a creature enters it or ends its turn there, once per turn (2024). Magic action: teleport the Cube up to 30 ft (built 2026-12-18, `moves_zone`). +2d4/slot. | Damage-zone terrain (Spike Growth / Moonbeam). |
| Steel Wind Strike | 5 | Up to 5 creatures within 30 ft: melee spell attack each, 6d10 force; then teleport next to one target. | Multi-target attack + Misty Step teleport. `main.py` already lists it in a pool. |
| Synaptic Static | 5 | 20-ft sphere within 120 ft, INT save, 8d6 psychic, half on success. On a fail, −1d6 to attack rolls, ability checks and concentration saves for 1 min, INT save at end of each turn ends it. | Fireball geometry + a Bane-like penalty condition with repeat save. |
| Yolande's Regal Presence | 5 | Conc 1 min, 10-ft emanation; chosen creatures entering or ending their turn there: WIS save, 4d6 psychic, Prone and pushed 10 ft; half damage only on success. Also when the emanation moves into a creature's space. Once per creature per turn. | Spirit Guardians emanation + push/prone. |
| Investiture of Flame | 6 | Conc 10 min, self. Fire immunity, cold resistance; a creature that first moves within 5 ft on a turn, or ends its turn there, takes 1d10 fire. Action: 15-ft × 5-ft line, DEX save, 4d8 fire. | Self-buff (Fire Shield) + repeatable line action (Lightning Ring's line shares the code). |
| Investiture of Wind | 6 | Conc 10 min, self. Fly 60 ft; ranged weapon attacks against you have Disadvantage. Action: 15-ft cube within 60 ft, CON save, 2d10 bludgeoning and pushed 10 ft on a fail. | Fly buff + repeatable area action. |
| Mental Prison | 6 | Conc 1 min, 60 ft, one creature, INT save (auto-success if immune to Charmed). Success: 5d10 psychic, spell ends. Fail: 5d10 psychic; the target is Restrained and can't see or hear anything beyond the illusion. If it is moved out, makes a melee attack through it, or reaches through it: 10d10 psychic and the spell ends. | Restrained + a blinded-beyond-own-cell effect + a break-out damage hook (forced movement out also triggers it). |
| Power Word Pain | 7 | One creature in sight: 6d8 force, always. If it has ≤100 HP it is also Charmed for the duration. While Charmed: Speed ≤10 ft, Disadvantage on D20 Tests except CON saves, and casting a spell needs a CON save first (on a fail the spell and its action are wasted, the slot is not). CON save at the end of each of its turns ends it. | Power Word Stun's HP gate + Charmed with a pain rider; Charm immunity blocks the rider, not the damage. Range 60 ft. Duration not in the text: lasts until the CON save succeeds. |
| Lightning Ring (*other source*) | 8 | Bonus action, 10 min. 10-ft emanation from the caster. When it enters a creature's space, or a creature enters it or ends its turn there: CON save, 3d6 lightning + 3d6 thunder, Deafened 1 min; half damage only on success. Magic action while active: 60-ft × 5-ft line, DEX save, 6d6 lightning, half on success. | Spirit Guardians emanation + repeatable line action. Concentration (user, 2026-12-17). |
| Detonate (*other source*) | 9 | One creature in sight: CON save, 10d10 fire, half on success. Then every other creature in a 60-ft emanation around the target (not the target): DEX save, 10d10 fire, half on success, with Disadvantage if the spell dropped the target to 0 HP. | Single-target save + centered area; the area's Disadvantage keys off the first part. Target range: the text says only "within range"; use 60 ft. Unattended nonmagical objects in the area take the damage too (out of scope). |
| Wail of the Banshee (*other source*) | 9 | Up to 10 creatures within 60 ft that can hear. ≤50 HP: dies. >50 HP: CON save, 12d10 psychic and Deafened 1 hour, half damage only on success. | Power Word Kill's HP gate across a multi-target pick (Psychic Scream's targeting). |
| Psychic Scream | 9 | Up to 10 creatures within 90 ft (INT ≥ 3): INT save, 14d6 psychic and Stunned, half damage only on success. Stunned target repeats the save at the end of each turn. | Multi-target save + Stunned with repeat save. |

**B. Stub in `spells.json`:** Conjure Minor Elementals (4th, SRD 5.2) is `Harm`/`Single`
with no effect, so casting it does nothing. Text: action, self, V S, conc up to 10 min.
Spirits fill a 15-ft emanation around the caster. Until the spell ends, any attack the caster
makes deals an extra 2d8 damage when it hits a creature in the emanation, of acid, cold,
fire or lightning (caster's choice per attack). The ground in the emanation is Difficult
Terrain for the caster's enemies. +1d8 per slot level above 4. *Build:* the emanation and
terrain on Spirit Guardians' moving-emanation code; the damage as an on-hit rider
(Hunter's Mark / Divine Favor), gated on the target standing in the emanation. Not a save
aura.

**C. Warlock Mystic Arcanum** (no engine support today):
- At Warlock levels 11/13/15/17 the Warlock gains one 6th/7th/8th/9th-level arcanum spell.
  Each is cast once per long rest, at its own level, with no slot and no upcasting. It does
  not use or restore pact slots (Magical Cunning doesn't touch it).
- The arcanum spell comes from the subclass's 6b.1 band for that level. Where the band lists
  more than one spell, `party_gen` picks one at random (seeded) and that one is the arcanum
  (user, 2026-12-17).
- Engine: a per-long-rest use counter per arcanum level, like other per-rest features;
  `availableAttacks`/spell lists offer the arcanum cast while the use is unspent. Bindings,
  sheet display and the importer (DDB arcanum picks) follow.
- Tests: one cast per rest, no slot spent, can't upcast, refreshed by a long rest only.

## Tiers 6–7 Step 0 — FROZEN 2026-12-17

Agreed with the user 2026-12-17. Amend only by explicit user decision.

**Build order and steps.** One commit per step (on request), one test file per step with a
test per spell (`tests/test_spell_wall_of_force.py`, `tests/test_spells_t7_1.py`, …), each
registered in `tests/run_all_tests.py`; `./test.sh` green before each commit.

| Step | Contents | Status |
|---|---|---|
| WF1 | Wall of Force engine: force-wall cell flag + line-of-effect check (movement, attack and spell targeting, AoE pruning) that `canSee` ignores; line and dome shapes; ends with concentration; Disintegrate removes it, Dispel Magic ignores it; teleport crosses it, Etherealness doesn't | ✅ committed 4c7f1ab (342/0) |
| WF2 | Wall of Force GUI (DM placement like Wall of Stone, translucent cells) + planner use (a): dome the strongest enemy | ✅ live-checked (342/0). *As built:* Line/Dome/Square 4x4 picker at cast; dome aimed with one click, previewed via `CombatEngine.force_dome_cells`; Wall of Force on `control_priority` after Divine Word; the planner domes the enemy with the most HP in range, Medium or smaller, only if another enemy stays outside, with no ally or caster sealed in and no Wall of Force already on the ring |
| T7.1 | Save / HP-gate spells: Synaptic Static, Psychic Scream, Wail of the Banshee, Detonate, Power Word Pain | ✅ committed dbb922f (343/0). *As built:* new Spell fields `min_target_int` (Psychic Scream 3), `requires_hearing` (Wail skips Deafened), `burst_radius_ft`/`burst_save_ability` (Detonate: one burst roll, Disadvantage when the target dropped, Total Cover/Wall of Force from the target blocks); the HP instakill gate now runs before the attack-type switch, so Wail kills ≤50 HP with no save (no save pre-roll or reaction window either); `SynapticStatic` = Stats `synaptic_static` (−1d6 on weapon/spell attacks, `checkBonus` checks, concentration saves); `Pained` = Conditions `pained` + Charmed by the caster, refused whole by `charmImmune`; the HP gate is read before the 6d8 (user, 2026-12-17; Power Word Stun shares it); Speed cap at turn start and on Dash; save Disadvantage via `curseSaveDisadvantage` (not CON); check Disadvantage via `checkRoll`/`checkDisadvantage`; failed casting save → `SpellResult.wasted_by_pain`, valid, nothing spent |
| T7.2 | Strikes: Hail of Thorns, Steel Wind Strike | ✅ live-checked (344/0). *As built:* Hail of Thorns is cast directly on a target like the engine's other smite spells, which are not riders (user, 2026-12-17; no weapon hit needed): Bonus Action, 150 ft, no concentration; the target saves through the Single/Save path, then Detonate's burst (`burst_radius_ft` 5, DEX) catches every other creature within 5 ft, caster included. The burst now rolls `physical_damage_rolls` too, and its drop Disadvantage is the new flag `burst_drop_disadvantage` (Detonate only). Steel Wind Strike: Multiple/AttackRoll, 5 targets, 30 ft, 6d10 Force; new `melee_spell_attack` skips the threatened Disadvantage; new `strike_teleport_ft` 5 teleports the caster after the strikes to `SpellAction.teleport_col/row` when `isStrikeLandingCell` accepts it (a seen, free teleport space within 5 ft of any target, hit or missed), else to `strikeLandingCell`, the legal cell nearest the caster (user, 2026-12-17: click, auto fallback); `SpellResult.teleport_col/row` report it. GUI: after the targets, a `strike_landing` cell pick over the spell arm (Enter / Done = engine pick, Esc cancels, nothing spent until it resolves), wired to the player screen; on the DM console the legal cells are shaded green with a hover label and a panel hint. Tests `tests/test_spells_t7_2.py` (6) and `test_picks.py` `test_steel_wind_strike_lands_where_tapped` |
| T7.3 | Emanations / zones: Conjure Minor Elementals, Yolande's Regal Presence, Cloud of Daggers, Lightning Ring aura | ✅ committed 539453a (345/0), live-checked. *As built:* user, 2026-12-17: none of the four hits anyone at cast (RAW 2024); amended after the live check: Cloud of Daggers does hit at cast and ticks on enter / end of turn, once per turn (the 2024 text), and the log says "area placed" for the other three; Cloud of Daggers and CME live-checked, CME's element is auto-picked as the one the target takes the most from, CME applies to weapon and spell attack hits, Lightning Ring spares allies. New Spell fields `zone_skips_cast`, `zone_conditions` (a failed tick save applies the spell's conditions: Prone, Push away from the caster, else by name), `zone_once_per_turn` (the end-of-turn trigger shares the once-per-turn rule), `emanation_hit_dice`/`emanation_hit_die` (CME: +2d8 on the caster's hits on a creature in its anchored Emanation, +1d8 per slot above 4th, doubled on a crit). Yolande and Lightning Ring trigger on enter / end of turn / sweep; Cloud of Daggers is a one-cell Square. Found along the way: zone ticks took their save DC from the caster's score in the save's ability, not the spellcasting ability; they now use the cast's DC (`spellSaveDcFor`). Tests `tests/test_spells_t7_3.py` (11) |
| T7.4 | Self-buffs with a repeatable action: Investiture of Flame, Investiture of Wind, Lightning Ring line (Call Lightning's re-bolt generalized to a per-spell sub-action) | ✅ live-checked (346/0). *As built:* new Spell field `sub_action` (at most one nested Spell, parsed from a nested `sub_action` object in spells.json): with `SpellAction.rebolt` set on a spell the caster concentrates on, the cast resolves as the sub_action at the spell's level, on Call Lightning's terms (no slot, no Counterspell, no Metamagic, concentration kept); the save and attack pre-rolls read it through `CombatEngine::actionSpell`. `repeatActionSpellIdx` / `repeatActionCast` (bindings `repeat_action_spell_idx` / `repeat_action_cast`) cover Call Lightning too; the GUI's Action menu row is "<spell> — <sub_action> (no slot)", aimed and previewed as the sub_action. A placed sub_action area must be centred within its `range`. New field `self_conditions` (conditions put on the caster at cast, ended with concentration): `InvestitureFlame` = Fire Immunity + Cold Resistance, `InvestitureWind` (Blur-style `conditions` on the self-cast) = Fly 60 + `ranged_attackers_disadvantage`; each keeps what it replaced in Stats `investiture_*_saved` and restores it. Investiture of Flame's aura is a T7.3 zone: 5-ft Emanation, 1d10 Fire, no save, caster excluded, on enter / end of turn, once per turn; the light is not modeled. Investiture of Wind's Cube: new `push_from_area_center` (pushed from the Cube's centre, from the caster when it stands on the centre; Huge or larger isn't pushed). NPCs: `npcTryRepeatAction` takes the sub_action as the Action where it catches the most enemies and no ally, and a spell whose sub_action is on offer isn't recast. Found along the way: every Sphere, Emanations included, is a Euclidean circle of cells, so a 5-ft Emanation is a plus of five cells; user, 2026-12-18: the Investiture aura is a 3x3 square instead (new Spell field `square_area`, Chebyshev radius). The repeat action also has its own action-bar button, "⚡ <sub_action>", beside Cast Spell (id `repeat_action`, user 2026-12-18). Tests `tests/test_spells_t7_4.py` (10), `test_picks.py` `test_lightning_ring_line_on_the_action_bar` |
| T7.5 | Mental Prison | ✅ live-checked (347/0). *As built:* Single, INT save, 60 ft, conc 1 min; new Spell fields `full_damage_on_save` (5d10 Psychic on a success too) and `charm_immune_auto_saves` (`charmImmune` → automatic success). A failed save lays four conditions from the one save: a `MentalPrison` marker that records the target's cell (`ActiveAgentCondition.prison_col/row/z`) plus Restrained, Blinded and Deafened (S5), no repeat save. `CombatEngine::mentalPrisonBreakout` (binding `mental_prison_breakout`): out of the cell or a melee attack → the caster's concentration on it drops, the rest of the spell is removed, then 10d10 Psychic, no save (via `resolveDelayedEffect`). Forced movement has many call sites, so `checkMentalPrisons` sweeps after every weapon attack (`applyAttackResult`, which also fires the melee break-out), every `executeSpell` (a melee spell attack: AttackRoll with `melee_spell_attack` or range ≤ 5), and at `beginTurn`/`endTurn`; `moveAgent`/`jumpAgent`/`teleportAgent` check the mover directly. Found along the way: the GUI's `pending_spell()` returned the parent spell while a repeat action was armed (now the sub_action), and the result log labelled the Wind Cube's save with the parent's DEX (now CON). Tests `tests/test_spells_t7_5.py` (9) |
| T7.6 | Mystic Arcanum: engine, bindings, sheet, `party_gen` seeded pick, DDB importer | ✅ live-checked (348/0). *As built:* new `GrantedSpell.unlock_class` (a CharacterClass ordinal; `unlock_level` then counts that class's level, `Stats::grantUnlocked`); arcana are `source: "arcanum"`, `uses: 1`, unlock_class Warlock, unlock 11/13/15/17. `Stats::isArcanumSpell` (binding `is_arcanum_spell`). `executeSpell`: an arcanum always goes through its grant use; an upcast is refused, and so is a slot cast when the caster holds a slot of that level; with no slot the request becomes the arcanum use (what automation sends). A spent arcanum isn't castable even with a 6th+ slot; `npcCastSlotLevel` gives it 0. Long Rest refills it (`refillGrantedSpells`); short rests and Magical Cunning don't. GUI: the cast menu row is "Mystic Arcanum (1/Long Rest)" with no slot rows; the PC panel shows "Arcanum <lvl>: <spell> ●/○" under the slot pips; saves carry `unlock_class`. `pc_templates.json` Warlock subclasses gain an `arcanum` {level: band} map from the 6b.1 table; `party_gen.arcanum_grants` draws one spell per band from its own `arcanum:<seed>` stream (other draws unchanged). DDB importer: a Warlock's 6th–9th-level spells become arcana (`collect_arcanum`) and leave the ordinary list. Live check 2026-12-18: a summon arcanum (Summon Fiend) resolves in `app_summons`, which paid only slots; `pending.Summon.use_grant` now spends the grant there. The board's Spell Slots… menu lists each arcanum (toggle restore / expend), and Restore all / Expend all include them. Tests `tests/test_spells_t7_6.py` (7), `test_menus.py` `test_spell_slots_menu_restores_mystic_arcanum` |
| T7.7 | Close-out: new spells into the 6b.1 preferred bands (Wall of Force → Wizard L9), docs; user live check | ✅ live-checked 2026-12-18. *As built:* the Tier 7 spells were already in the 6b.1 tables (`plans/NPC_LEARNING_PLAN.md`); Wall of Force joins the Abjurer, Diviner and Evoker bands at 9, and 6b is unpaused. The tables are still plan text: the band map in `pc_templates.json` is 6b.1's own work. Leftovers went to `plans/OPEN_ITEMS.md` (Spells) |

**Decisions.**
- **S1 Wall of Force sight vs. passage.** The engine has one LOS ray blocked by Wall cells, and
  Major Image's `blocks_sight` is the inverse of what's needed. Wall of Force adds a force-wall
  cell kind that blocks movement, attacks and spells (line of effect) but not sight (`canSee`).
- **S2 Wall of Force shapes.** A straight line of up to ten 10-ft panels (aimed with two points
  like Wall of Stone), or a dome modelled as a ring of force cells at radius ≤ 10 ft, sealing in
  whoever is inside. *As built:* the inside is the disc one cell smaller than the radius (a
  plus of 5 cells at 10 ft) and the ring is every cell 8-way adjacent to it, so diagonal steps and
  rays can't slip out.
  *Amended (user, 2026-12-17):* the grid can't draw the RAW ¼-inch shell, so every ring is a
  full 5-ft cell thick. A third shape, **Square 4x4**: a 20×20-ft ring round a 10×10-ft inside
  (2×2 cells, room for a Large creature), aimed at the inside's top-left cell
  (`SpellAction.force_square`).
- **S3 Wall of Force push (no save).** A creature on a new force cell moves to the nearest free
  cell: for a line, on the side away from the caster; for a dome, enemies inward, allies outward.
- **S4 Power Word Pain.** A new "Pained" condition that also applies Charmed: Speed ≤ 10 ft,
  Disadvantage on D20 Tests except CON saves, CON save before casting (failure wastes the spell
  and the action, not the slot), CON save at the end of each of its turns ends it.
- **S5 Mental Prison.** On a failed save the target is Restrained, Blinded and Deafened (plainly,
  not "beyond the illusion" only — user, too complex for the gain). 10d10 break-out damage when
  it is moved out or makes a melee attack; the spell then ends.
- **S6 Mystic Arcanum.** One `GrantedSpell` per arcanum level (`source: "arcanum"`, `uses: 1`),
  recharged by a long rest only; unlocks at Warlock *class* level 11/13/15/17 (an addition to
  `GrantedSpell`, whose `unlock_level` is a character level today). Cast at its own level, no
  slot, no upcasting; short rests and Magical Cunning don't touch it; a slot cast of the arcanum
  spell is refused explicitly.
- **S7 Repeatable actions** (Investitures, Lightning Ring line) reuse Call Lightning's re-bolt
  path: no slot, no Counterspell window, costs the Action.

---

## Suggested build order

1. **Tier 1** — near-pure data, biggest count-per-effort.
2. **Tier 2 chokepoint reuses** — Wall of Stone, Flesh to Stone, Maze, Antilife
   Shell, Symbol, Dominate Monster.
3. **Tier 3 summon framework** — one design investment, ~14 spells; then wire
   Animal Shapes/Shapechange onto existing WildShape.
4. **Tier 2 new-mechanic items** — Antimagic Field, Time Stop, Holy Aura.
5. Revisit Tier 4 once transform/verticality/mount scope is decided.
6. **Tier 5 (user-promoted)** — cheapest first: Group F buffs (Light,
   Shillelagh, Absorb Elements, Antipathy/Sympathy) and Group A terrain reuse;
   then Group D fly/ethereal movement; defer Group B illusion-lure AI and
   Group C Mage Hand (both need new NPC behaviors), plus Simulacrum (rides the
   Tier 3 summon framework).
7. **Tier 6** — Wall of Force (user-promoted 2026-12-16; needed by NPC learning 6b.1).
8. **Tier 7** — 6b.1 missing spells, Conjure Minor Elementals, Mystic Arcanum
   (user-promoted 2026-12-17; NPC learning 6b is paused until it's done).




