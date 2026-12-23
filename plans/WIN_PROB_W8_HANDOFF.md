# Handoff: WIN_PROB_PLAN W8, the F1–F4 fixes in Level 4 and the band draw

**Status, 2026-12-23.** WIN_PROB_PLAN Step 0 is frozen and committed (`a33fed0`, with
`NPC_RULES.md`). D12 says F1–F4 are fixed **now, before W1**, as small separate steps,
each with its own test and commit. Last suite: 355/0 at `8339b93`.

Read first: `plans/WIN_PROB_PLAN.md` (*Why*, F1–F5, D12, W8) and `NPC_RULES.md` §3, §5,
§7 and *Known weaknesses*.

## Why it matters

Level 7 models every other creature with the real Level 4 / script / band rules (D6), so
the forecast is only as realistic as those rules. Today, automated control spells are
cast badly: Command is always Halt, band spells are never upcast, and band save spells go
at the boss. The changes alter Level 4 play, so the learned trees' recorded batch goes
stale afterwards (NPC_LEARNING_PLAN; re-record is a separate step, not part of W8).

## The steps

Each step: the rule, a test in `tests/` registered in `tests/run_all_tests.py`, the
full suite in the container, a `NPC_RULES.md` update (the rule and *Known weaknesses*),
and a commit on the user's ask.

### W8a. Command word rule (F1)

**Where.** `SpellAction::command_word` defaults to −1 (`gui/combat_types.hpp:192`);
`applyCommandEffect` (`gui/combat_conditions.cpp:1164`) maps −1 to Halt. Automated casts
never set it: Level 4 via `npcPlanControlCast` (`gui/combat_turn.cpp:3870`) and the
runCasterTurn executor, and the band draw in `gui/arena.py`. Mantle of Majesty hard-codes
Halt (`gui/combat_npc_riders.cpp:1285`). Words: 0 Drop, 1 Flee, 2 Grovel, 3 Halt,
4 Approach (`gui/pending.py:168`).

**Rule (confirmed by the user, 2026-12-23):**
1. **Drop**, if the target's best attack is a held weapon. The weapon stays on the
   ground: automated creatures never pick items up.
2. **Grovel** (Prone), else if the target is in melee reach of one of the caster's allies.
3. **Flee**, else if the target is in the caster's reach.
4. Otherwise **Approach** or **Halt**, 50/50, drawn from the engine's seeded RNG so
   seeded rollouts stay deterministic.

Mantle of Majesty uses the same rule.

Check that Drop leaves a creature with natural weapons alone (Ogre greatclub is held; a
wolf's bite is not) and that the 1-turn timing and the no-repeat-save behavior in
`applyCommandEffect` stay unchanged. The recorder should log the word.

### W8b. Slot level: "lowest slot that covers the targets" (F2, F3)

**Where.** `upcastSlot` (`gui/combat_turn.cpp:4907`) makes the macro upcast twin at the
**highest** open slot above the lowest; everything else uses `npcCastSlotLevel` (the
lowest). `npcMacroCastSlot` (`:3687`) honors a forced macro's slot. The band draw,
`_band_candidate` (`gui/arena.py:743`), prefers the own-level candidate
(`slot_level == 0`), so band spells are never upcast.

**Rule (confirmed):**
- **Target-scaling spells** (`targets_per_upcast_level > 0`: Command, Hold Person,
  Banishment): the lowest open slot whose target count covers every valid target in range,
  capped at the highest open slot. Level 4 and the band both use it.
- **Dice-scaling spells** (`upcast_dice_bonus > 0`): the lowest slot, as Level 4 does
  today (user, 2026-12-23).

Tests: a Wizard 9 with Hold Person and three humanoid enemies in range picks a 4th-level
slot, not 2nd or 5th; with one target it stays at 2nd.

### W8c. Band single-target save spells: target by save odds (F4)

**Where.** The last line of `_band_candidate` (`gui/arena.py`): `max(cands, key=hp_cur)`,
the enemy with the most HP left.

**Rule (confirmed):** the target maximizing P(fail save) × its expected damage per
round (the plan's control weight $C$), ties to the lowest HP. Count Legendary Resistance
as a certain save while charges remain. `npcSaveChance` gives the save odds.

**Level 4 too (user, 2026-12-23).** Level 4's single-target control target ("nearest
enemy in range", `NPC_RULES.md` §3) moves to the same rule, and comes off *Known
weaknesses*.

## Not in W8

- F5 (no legendary actions in the arena).
- Re-recording the batch and retraining (NPC_LEARNING_PLAN).
- Anything in W1 onward.

## Running

Opus may build and test unasked; everything runs in the `rpg_map` container:
`./test.sh`, or one suite with
`docker run --rm -v "$HOME":/home/user rpg_map -c "cd /home/user/Claude/DND && python3 tests/<suite>.py"`.
Commit only on request, staging files by name; never push.
