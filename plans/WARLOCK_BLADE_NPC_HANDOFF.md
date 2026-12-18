# Handoff: B5, NPC (Level 4) use of the Pact of the Blade features

Written 2026-12-18 at HEAD 2b62016. Follows `plans/WARLOCK_BLADE_FEATURES_HANDOFF.md`, where
B1–B4 are done and committed:

| Step | Commit | Feature | Engine entry point |
|---|---|---|---|
| B1 | 5b4516c | Clairvoyant Combatant lasts the bond (10 × level rounds), one bond at a time | `activateClairvoyantCombatant` |
| B2 | 8cddebc | Eldritch Hex: the Hexed creature has save Disadvantage on Hex's ability | `Stats::hex_ability`, `curseSaveDisadvantage` |
| B3 | c589ca6 | Create Thrall: no-Concentration Summon Aberration, temp HP, Psychic rider | GUI `spawn_summon(no_conc)`, rider in `applyAttackResult` |
| B4 | 2b62016 | Hurl Through Hell, once per turn on a hit, CHA save | `canHurlThroughHell`, `applyHurlThroughHell` |

Suite at B4: 351/0. The policies below are **proposals**. Per the original handoff, the user signs
them off before any code, because they move the Step 6 parity numbers.

## Where an NPC's turn makes these choices today

- **On-hit riders:** `combat_npc_riders.cpp`, `npcAfterSwing` (line 209; the riders ~280–340).
  Divine Smite C7 (~296) is the model. At the end of that block the "lapse" list clears whatever the
  swing offered and the rules passed over.
- **Turn-start buff phase:** `combat_npc_buffs.cpp` ~300–330. This casts Hunter's Mark / Hex on the
  creature the turn will fight, unless the NPC already holds Concentration.
- **Spare Bonus Action:** `npcSpareBonusAction`, `combat_npc_riders.cpp:1047`
  (Healing Light, War Priest, Soulknife blade, …). It runs only when the turn left the Bonus Action unspent.
- **Summons:** the engine's NpcDriver casts no summon spells. The Fey Wanderer's Summon Fey is cast from
  Python at the top of the turn by `app_summons.auto_summon_fey`, from both the GUI's automated driver
  (`main.py:3684`) and the arena (`arena.py:921`).

## Bonus Action budget (shared by four features)

A Blade warlock's Bonus Action is wanted by Hex (cast or move), Eldritch Smite, Clairvoyant
Combatant, and, with Thirsting Blade, nothing else. They come in turn order: the buff phase (Hex) →
swings (Smite) → spare Bonus Action (Clairvoyant). So whatever runs earlier wins. **Proposed: keep
that order.** Hex is cast once and lasts the fight, so it costs one turn's Bonus Action. After that,
Smite and Clairvoyant share it.

## Pact slot budget

Pact slots (2 at L5–10, 3 at L11–16, 4 at L17+, all of the highest level) pay for Hex, the leveled
spells (Hold Monster, Forcecage, Summon Aberration, Power Word …), Eldritch Smite, and the restore
for Clairvoyant / Hurl Through Hell. The Level 4 script spends its spells through the turn scripts
(`pc_templates.json` `scripts`, 5c), so the riders below should not starve them.

## Proposals

### P1. Eldritch Smite (L5+, Blade + invocation 15), on a pact-weapon hit

Modelled on Divine Smite C7. The slot level is fixed (pact slots), so the only question is *when*.

- **Proposed:** smite when the Bonus Action is free and **any** of these holds:
  - the hit is a critical (doubled dice);
  - the smite's average, `(psl + 1) × 4.5` Force, would drop the target (≥ its current HP) and the
    target isn't immune to Force;
  - the warlock has **more than one** pact slot left (it always keeps one back for its scripted spell).
- Not when a leveled spell was already cast this turn (the engine refuses it anyway).
- *Alternative:* C7 as is (the first hit each turn, whenever a slot is left). It's simpler, but it
  burns both of a level-5 warlock's slots in the first two rounds.
- Prone comes free with the smite. No separate rule for it.

### P2. Clairvoyant Combatant (GOO L6), in `npcSpareBonusAction`

- **Proposed:** when the Bonus Action is spare, the free use is left (**never** a Pact slot), and the
  warlock has no live bond (no `ClairvoyantCombatant` condition it cast on a living creature in play).
- **Target:** the creature it attacked this turn (the last attack target, if alive and within 60 ft
  in sight). Otherwise it's the nearest attackable enemy within 60 ft.
- Skip a target whose WIS save chance is ≥ 75% (use `npcSaveChance`-style pieces, the deterministic
  part only). Since B1 the bond lasts the fight, so one good activation per rest is the point.
- Place: after Healing Light in that function. Celestial and GOO are exclusive, so the order doesn't matter.

### P3. Hurl Through Hell (Fiend L14), on a hit

- **Proposed:** on the first hit each turn when the **free use** is left, against a target that:
  - is the most dangerous enemy the warlock hit. With no threat metric in the engine, "dangerous" =
    the highest **current HP** among living enemies (ties → the attack target). In practice: hurl the
    current target only if no living enemy has more current HP than it;
  - has current HP ≥ 25 (don't waste it on something one more swing kills);
  - has a CHA save chance ≤ 60%.
- **Pact slot restore: never** for the NPC (slots are worth more as spells).
- Run it **after** P1's smite on the same swing, as the GUI chain does. The smite might drop the target,
  and `canHurlThroughHell` then refuses.
- Add `hurl_through_hell_available` to the lapse list at the end of the rider block (and
  `eldritch_smite_available`, which the list doesn't clear today. Check whether that matters before
  adding it).
- *Note:* a hurled creature is Untouchable until the end of the warlock's next turn, so the warlock
  loses that target for a round. That's why this is aimed at the biggest threat rather than the weakest.

### P4. Create Thrall (GOO L14): Summon Aberration without Concentration

- There is no NPC summon path for Summon Aberration. **Proposed:** an `auto_summon_aberration`
  next to `auto_summon_fey` (`app_summons.py:443`), with the same callers (GUI automated driver and
  arena) and the same shape:
  - cast when the GOO 14+ warlock has Summon Aberration, has no Aberration of its own out, a living
    enemy is on the board, and a pact slot is left;
  - always **without** Concentration (`no_conc=True`: 1 minute plus the temp HP), so Hex keeps the
    warlock's Concentration;
  - slot: the pact slot (Summon Aberration is 3rd level; a pact slot of 5th upcasts it);
  - form: the one with the best melee (Slaad's claws regenerate. **Proposed: Slaad**, the user to confirm);
  - placement: the free visible cell within range nearest the Hexed creature (else the nearest enemy);
  - the cast is the turn's Action, as for Summon Fey.
- Below L14 (GOO 7–13) the Level 4 NPC doesn't cast it automatically. Concentration would fight Hex.
  The turn script may still list it, as today.

### P5. Eldritch Hex (GOO L10): the chosen ability

- **Already done in B2:** an NPC cast leaves `SpellAction::curse_choice = -1`, and the engine picks the
  target's weakest save (ability mod + proficiency, ties → lower ability). **Proposed: keep it.** An
  alternative is to pick the ability of the save the warlock's scripted spells force (WIS for Hold
  Monster / Hideous Laughter, CHA for Banishment), but the weakest save is simpler and deterministic.
  This needs no code, only a test that an NPC's Hex ends up with `hex_ability` set.

## Checks once the user has signed off

- Each policy adds a test to `tests/` (e.g. `tests/test_npc_warlock_blade.py`, registered in
  `tests/run_all_tests.py`): it fires when its conditions hold and holds back otherwise. Run
  `./test.sh` in the container.
- **Re-measure as in 5c.8** (`plans/NPC_LEARNING_PLAN.md` ~line 1031): arena, seed 1, train split,
  16 jobs, default pool. Report parity (`level4` vs `l4-macro`, 300 episodes) and the first-look win
  rates (400 episodes), and record them under the Blade section of the plan.
- The determinism golden may move. Regenerate it only on purpose (as in S10), and say so in the commit.
- These features only show up in the arena if the generated parties include Blade warlocks of the
  right levels. Check `party_gen` / the 6b.1 Blade table rows before reading anything into the numbers.

## Questions for the user

1. P1: the three-way rule, or C7 as is?
2. P2: never spend a Pact slot on Clairvoyant Combatant, right?
3. P3: is "most current HP" fine as "most dangerous"? Never restore with a Pact slot?
4. P4: Slaad as the form? Only at GOO 14+?
5. P5: keep weakest save?
