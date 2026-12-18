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

**Questions for the user (Step 0; no code until answered, per the freeze-the-plan rule):**
1. Is Blade a new role build (e.g. `Warlock.BLADE`, melee), or does it replace one of the
   existing four? How often should a generated warlock be Blade rather than a caster?
2. Does each patron's Blade row replace its pact-caster row, or do both coexist, chosen by the
   role?
3. Spells by band: put every band at or below the level on the sheet, as `party_gen` does today,
   or wait for the 6b.1 band-map design?
4. Kit: which weapon (the table names none), what armor, and what ability order? Thirsting Blade's
   second swing comes from `class_resources` once 13 and 14 are known.
5. Turn script for a Blade warlock: Hex, then melee? The current scripts are caster-oriented.

**After the build lands.**
- Add a `party_gen` test that a Blade warlock of each patron gets the invocations, a bonded pact
  weapon and the band spells. GOO 7+ should know Summon Aberration, so Create Thrall can fire
  at 14.
- Run the re-measure as in 5c.8: arena, seed 1, train split, 16 jobs, default pool. Report parity
  (`level4` vs `l4-macro`, 300 episodes) and the first-look win rates (400 episodes). Record them
  under the Blade section of `NPC_LEARNING_PLAN.md`.
- Regenerate the determinism golden only on purpose.
