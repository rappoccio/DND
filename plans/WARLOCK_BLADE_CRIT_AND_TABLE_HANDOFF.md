# Handoff: smite crits, then the Blade warlock builds in the party generator

Written 2026-12-18, right after B5 (`plans/WARLOCK_BLADE_NPC_HANDOFF.md`) was committed. Suite at
B5: 352/0, determinism golden unchanged. Two tasks, in this order. The user asked for both.

## Task 1: smite dice don't double on a critical hit (bug)

**Rules (SRD 5.2).** A Critical Hit means "roll the attack's damage dice twice". Divine Smite: "The
target takes an extra 2d8 Radiant damage **from the attack**." Eldritch Smite: once per turn on a
pact-weapon hit, "expend a Pact Magic spell slot to deal an extra 1d8 Force damage to the target,
plus another 1d8 per level of the spell slot". Both are part of the hit, so a crit doubles their dice.

**Where.** Both are applied out of band after the hit, and neither looks at `result.critical`:
- `gui/combat_paladin.cpp`, `applyDivineSmiteEffect`: `int dice = 1 + std::min(slot_level, 5);`
  then +1 for Undead / Fiend.
- `gui/combat_warlock.cpp`, `applyEldritchSmiteEffect`: `const int dice = slot_level + 1;`.

**Fix.** Double the dice count when `result.critical && !result.crit_canceled`. Sentinel at Death's
Door sets `crit_canceled` to void crit effects (`combat_types.hpp:57`). In-engine doubling elsewhere
looks like `result.critical ? n * 2 : n` (`combat_attack.cpp` ~455, ~502, ~4657). Check whether
those sites also honour `crit_canceled`, and match them.

**Callers.** These paths all pass the hit's `AttackResult`, so nothing else changes:
- GUI: `menus/riders.py` ~670 and ~710.
- NPC: `combat_npc_riders.cpp`, C7 and B5 P1.
- Python bindings: `apply_divine_smite_effect` / `apply_eldritch_smite_effect`.

**Tests.**
- Add a crit case for each smite: a Paralyzed target within 5 ft auto-crits, and the dice count
  doubles. Assert the dice count from the log or from bounds, not a seeded total.
- Check that the existing damage-range tests still hold: `tests/test_paladin.py`
  (`test_divine_smite_*`) and the Eldritch Smite tests in `tests/test_warlock_phase3.py`.
- More dice draw more from the RNG, so the determinism golden may move. Regenerate it only on
  purpose, and say so in the commit.

**Audit only, no fix without asking.** Other on-hit extra dice applied out of band may share the
gap: Psionic Strike, Brutal Strike, Hand of Harm, Lifedrinker, the Create Thrall Psychic rider,
Hurl Through Hell (not attack damage, probably correct as is), and the Searing / Shining smite
spells. List which ones don't double, with the rules text, and ask the user which to fix.

**Why it matters for B5.** P1's "smite on a crit" clause assumed doubled dice. After this fix it
does what the policy meant.

## Task 2: wire the Blade table into `party_gen` / `pc_templates.json`

**Goal.** Generated parties should field Pact of the Blade warlocks built from the user's tables in
`plans/NPC_LEARNING_PLAN.md`, under *Pact of the Blade melee fighters* (~line 1562): an invocation
row, and a spell / feature row per patron. Then run the 5c.8 re-measure for B5, which is still
open.

**State today.**
- Builds are per (class, role): `Warlock.MT/ST/CC/SUP` in `pc_templates.json` ~338–372. All four
  are Eldritch Blast casters with a Dagger and a Light Crossbow, and invocations `[5, 0, 1, 2, 4]`.
- Each patron entry (`Warlock.Fiend` etc., ~557) gives a `primary` and a `secondary` role,
  `signatures` and `arcanum`.
- `party_gen.build_pc` (~389) slices `invocations` by the class's known-invocation count.
- Turn scripts: `"scripts"` ~655, caster-oriented for every patron.
- So no generated warlock has Pact of the Blade (13) or Eldritch Smite (15), and none knows Summon
  Aberration. In the arena, B5 only shows up through Clairvoyant Combatant and Eldritch Hex.
  Hurl Through Hell fires only on weapon hits, not on Eldritch Blast.
- Invocation codes, from `dialogs.py` ~470 and `class_resources.cpp`:

  | Code | Invocation |
  |---|---|
  | 4 | Devil's Sight |
  | 7 | Witch Sight |
  | 13 | Pact of the Blade |
  | 14 | Thirsting Blade |
  | 15 | Eldritch Smite |
  | 16 | Lifedrinker |
  | 17 | Devouring Blade |

  The table's order by band is then 13, 4 / 14, 15 / 16 / 17 / 7.
- A pact weapon needs `pact_weapon=True`. The GUI does this in `app_char_setup.bond_pact_weapon`
  (~626). Check that a generated record carries the flag through the importer, or set it in
  `build_pc`.
- The 6b.1 design (`signatures.spells` as a band map, a scored preference in Level 4) is still a
  draft. Don't build it here unless the user says to.

**Step 0 answers (user, 2026-12-18):**
- **D1 Role.** Blade is a new role build (`Warlock.BLADE`), not a replacement for MT/ST/CC/SUP.
- **D2 Coexist.** Each patron keeps its pact-caster row; the Blade row is added beside it and
  chosen through the role.
- **D3 Spells now.** Every band at or below the PC's level goes on the sheet, as `party_gen`
  does today. Don't wait for the 6b.1 band-map design.
- **D4 Kit.** Weapon: a Greataxe, bonded as the pact weapon (`pact_weapon=True`, CHA to hit and
  damage). Armor: Leather. Two-handed, so no shield.
- **D5 Turn script, by Warlock level** ("Attack" = the Attack action with the pact weapon; Thirsting
  Blade's second swing, Eldritch Smite, Clairvoyant Combatant and Hurl Through Hell follow the B5
  policies inside it):

  | Level | Script |
  |---|---|
  | 1 | 80%: Hex (Bonus Action), then Attack. 20%: one of the other spells on the table's list. |
  | 5 | 90%: Attack, with Eldritch Smite and Clairvoyant Combatant when appropriate (the B5 rules). 10%: one of the other spells from levels 1–4. |
  | 7 | As 5, but a Great Old One always casts Summon Aberration (when none of its own is out). |
  | 9 | 90%: as 5. Lifedrinker when available and the warlock has lost HP. Cast the 5th-level spells (Hold Monster) whenever possible. |
  | 11 | As 9. |
  | 13 | Fiend: always cast Summon Fiend first, then the level 9 script. Hurl Through Hell when available. |
  | 15 | Power Word Stun on the enemy with the highest HP, then the level 9 script. |
  | 17 | The level 9 script until an enemy is below 100 HP, then Power Word Kill on it. |

**What D5 needs that doesn't exist yet:**
- **Probabilistic steps.** The `scripts` schema (`pc_templates.json` `_scripts_doc`) takes the first
  step whose conditions hold; it has no "X% of the time". Add a seeded per-turn draw: a step field
  such as `"chance": 0.8`, or a weighted pair of branches. Record the draw as a random choice for
  the 5d encounter records (`RecRollScope "choice"`, as Maneuver pick does).
- **Per-level scripts.** Scripts are keyed by subclass today, with no level bands. D5 changes by
  level (1/5/7/9/11/13/15/17), so `Warlock.<Patron>.BLADE` needs level-banded steps, or one
  ordered list whose steps carry a `min_level` condition.
- **Highest-HP target.** `"target": "toughest"` may already mean this; check. "Below 100 HP" for
  PWK is a `target_hp_below_abs` style condition; today `target_hp_below` is a fraction.
- **Create Thrall below 14.** `auto_summon_aberration` (B5 P4) runs at GOO 14+ only. D5 wants it
  from 7. Below 14 the cast takes Concentration and drops Hex.
- **Lifedrinker is not SRD 5.2 in the engine.** `combat_attack.cpp` ~4924 applies it
  automatically as +CHA-mod Necrotic plus that many temp HP. SRD 5.2: once per turn on a
  pact-weapon hit, an extra 1d6 Necrotic, Psychic or Radiant (your choice), and you **can**
  expend a Hit Point Die to heal (roll + CON mod, min 1). D5's "when the warlock has lost HP" is
  that Hit Die choice. So fix the feature to SRD 5.2 first, with a GUI offer and an NPC policy
  (spend a Hit Die when hurt), then script it.

**Follow-up answers (user, 2026-12-18). Step 0 is FROZEN with these:**
- **D6 Percentages.** Build the seeded per-turn draw with the 80/20 and 90/10 values as given.
  They are starting values, to be tuned in training.
- **D7 Summon Aberration from 7.** A Great Old One Blade warlock casts it from level 7. Below 14 it
  takes Concentration and ends Hex; from 14 it is Create Thrall (no Concentration), as B5 P4. Extend
  `auto_summon_aberration` (or the script step) to cover 7–13.
- **D8 Lifedrinker, fixed to SRD 5.2 within this task.** Once per turn on a pact-weapon hit: an
  extra 1d6 Necrotic, Psychic or Radiant. The project doesn't track Hit Point Dice, so instead of
  "expend a Hit Point Die" the warlock may heal the **average Warlock hit die (d8 → 5) + CON
  modifier, minimum 1**. The temp-HP version in `combat_attack.cpp` ~4924 goes.
  - *Assumed (confirm when you build it):* NPCs pick Necrotic. PCs get a GUI offer (damage type,
    heal yes/no), like the other on-hit offers. With no Hit Dice pool, the heal is limited only by
    once per turn. The NPC heals when it is below max HP (D5 level 9).
- **D9 Party slot and frequency.** A Blade warlock fills the **ST** slot. One generated warlock in
  three is Blade.
- **D10 Ability order.** CHA, DEX, CON, WIS, STR, INT.
- **D11 Concentration clashes.** Accepted: Summon Aberration below 14, Summon Fiend, Hold Monster
  and Darkness all end Hex when cast.
- **D12 The 20% / 10% draw.** Uniform among the spells it can cast right now, Hex excluded.

**Suggested steps.** Build, run the suite, commit and live-check one step at a time, as usual:
- **BT1:** Task 1 (smite crits). **DONE 2026-12-21.** Smites committed b7a118d (352/0). The audit
  found the same gap in 19 riders; the user said fix all. Brutal Strike, Hand of Harm, Psionic Strike,
  Create Thrall, Hunter's Mark / Hex, Bestial Fury, Colossus Slayer, both Dreadful Strikes, Divine
  Strike, Divine Fury, Frenzy, Giant Ancestry, Surprise Attack, Feinting Attack, Quick Toss, Riposte and
  Arcane Shot now double on a crit. Left undoubled on purpose: Superior Hunter's Prey, Bursting's
  splash, Grasping. New suite `tests/test_crit_riders.py` (353/0), golden unchanged. The gap it
  found (on-hit maneuvers never added their superiority die to damage) was fixed for all six in
  `22cfea5` (`plans/SUPERIORITY_DIE_DAMAGE_HANDOFF.md`).
- **BT2:** Lifedrinker to SRD 5.2 (D8): engine, GUI offer, NPC policy, tests.
  Handoff: `plans/WARLOCK_BLADE_BT2_LIFEDRINKER_HANDOFF.md`. It opens with a Step 0 question about
  auto-crits wiping the in-attack riders.
- **BT3:** `Warlock.BLADE` build and role wiring (D1–D4, D9, D10). This covers the invocations by
  band, the Greataxe pact weapon, Leather, every band's spells on the sheet, and a `party_gen` test.
  **DONE 2026-12-21 (353/0, uncommitted).** `pc_templates.json`: `builds["Warlock.BLADE"]`
  (CHA/DEX/CON…, light, Greataxe, Alert + War Caster, invocations as a band map; filler spell lists
  copied from `Warlock.ST`), a `blade.bands` row per patron (the table; 6th+ become the Mystic
  Arcanum, non-spells signature features; Eldritch Smite / Lifedrinker come from the invocations),
  and interim `Warlock.<Patron>.BLADE` scripts (`Attack` only) for BT4 to replace. `party_gen`:
  role `BLADE` in `builds()` (94 → 98), `blade_picks`, `blade_invocations`; the record's Greataxe
  carries `pact_weapon=True`. D9 as built: any generated Warlock, in whatever slot it was drawn
  for, is a Blade with p = 1/3 from its own stream (`blade:<seed>`), so seeds keep their slots,
  subclasses and level. Tests: `test_blade_warlock_builds`, `test_one_warlock_in_three_is_blade`.
- **BT4:** script schema: chance draws, level bands, the highest-HP and absolute-HP target
  conditions. Then the D5 scripts per patron, and D7.
  **DONE 2026-12-21 (uncommitted).** `arena._script_pick` takes `min_level` / `max_level`,
  `chance` (a d100 from the engine RNG, recorded as a "Script chance" choice, kept for the turn),
  `spells` + `pick: random` (D12, uniform among the castable names, recorded),
  `drop_concentration` (D11: a concentration spell over the named ones only) and
  `target_hp_below_abs`. `toughest` already meant the highest current HP. The four
  `Warlock.<Patron>.BLADE` scripts: PWK (17, under 100 HP) → PWS (15, toughest) → Hold Monster (9)
  → Attack 80% (1–4) / 90% (5+) → a random pick from the patron's band-1 spells minus Hex →
  Attack. Summons are Python-side: `app_summons.auto_summon` (fey / aberration / fiend) at the top of
  the turn. D7: `auto_summon_aberration` also fires for a GOO Blade (invocation 13) at 7–13, taking
  Concentration over Hex only. Fiend 13: new `auto_summon_fiend` (Demon form, the arcanum use,
  Concentration over Hex only). Engine: the NPC bonus-action mark (Hex) is now skipped when the
  turn's running macro is any concentration spell, not just a Buff (`combat_npc_buffs.cpp`), so a
  scripted Hold Monster no longer wastes a Hex. Tests: `test_script_bt4_conditions`,
  `test_blade_summons`. Found along the way: a re-cast scaling spirit took its predecessor's name
  (two "Fey Spirit (Fuming)" in one record, failing `test_encounter_store`); `spawn_summon` now
  names it "<name> 2". Suite 353/0, determinism golden unchanged.
- **BT5:** the re-measure below.
  **DONE 2026-12-21.** Parity: 286/300; NPC wins are 20.3% (`level4`) and 19.3% (`l4-macro`). First
  look: PCs 77.5%, NPCs 18.8%, draws 3.8%. The Blade warlocks leave the pool within a point.
  Full numbers are under the Blade section of `NPC_LEARNING_PLAN.md` ("As built: BT5").

**After the build lands.**
- Add a `party_gen` test that a Blade warlock of each patron gets the invocations, a bonded pact
  weapon and the band spells. GOO 7+ should know Summon Aberration, so Create Thrall can fire
  at 14.
- Run the re-measure as in 5c.8: arena, seed 1, train split, 16 jobs, default pool. Report parity
  (`level4` vs `l4-macro`, 300 episodes) and the first-look win rates (400 episodes). Record them
  under the Blade section of `NPC_LEARNING_PLAN.md`.
- Regenerate the determinism golden only on purpose.
