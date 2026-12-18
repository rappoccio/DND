# Handoff: Warlock features for the Pact of the Blade NPC builds

Written 2026-12-18, at HEAD cfe2dc9. Source: `plans/NPC_LEARNING_PLAN.md`, 6b.1 tables,
*Pact of the Blade melee fighters* → "Engine gaps". The rules text below is the user's
(2024 PHB), pasted 2026-12-18. These features gate the Blade rows of the 6b.1 table.

Per-step loop as usual: implement → test in the container → fix → commit on request → next.
Each item is a separate commit and adds or extends a test in `tests/` (registered in
`tests/run_all_tests.py`).

## B1. Clairvoyant Combatant duration (Great Old One 6), a bug fix

> When you form a telepathic bond with a creature using your Awakened Mind, you can force
> that creature to make a Wisdom saving throw against your spell save DC. On a failed save,
> the creature has Disadvantage on attack rolls against you, and you have Advantage on attack
> rolls against that creature for the duration of the bond.

- `gui/combat_warlock.cpp`, `activateClairvoyantCombatant` (~line 380) sets
  `aac.turns_remaining = 1`, so the mark ends at the start of the warlock's next turn. Wrong.
- The bond lasts minutes equal to the Warlock level: `10 × warlock level` rounds, ticked on the
  warlock's turns as now. In practice it lasts the whole fight.
- Fix the log line ("until its next turn") and the comments in `combat.hpp:2677-2684` and
  `bind_combat_warlock.cpp:48`.
- **Range stays 60 ft (user, 2026-12-18).** Bonus Action stays (it stands in for Awakened
  Mind's bond). Awakened Mind (GOO 3) needs no other combat code.
- **One bond at a time (user, 2026-12-18).** A second use moves the mark: remove the
  warlock's earlier `ClairvoyantCombatant` condition before adding the new one. Test it.
- Test: the mark survives several warlock turns and expires after `10 × level` rounds.

## B2. Eldritch Hex (Great Old One 10)

> You always have the Hex spell prepared. When you cast Hex and choose an ability, the target
> also has Disadvantage on saving throws of the chosen ability for the duration of the spell.

- The engine's Hex has **no chosen ability** today. `combat_spells.cpp:3654-3664` only sets the
  marked-target rider (`hunters_mark_target`, die size 6, Necrotic). Add a field for the
  chosen ability (e.g. `hex_ability`, a save index, -1 = none) next to the
  `hunters_mark_*` fields in `agent.hpp`. Bind it in `bind_types.cpp` and add it to the
  serialization X-macro (`battle_map_serialization.cpp`).
- Choosing the ability: GUI cast path asks (or defaults); NPC path picks the target's weakest
  save. Keep it seeded/deterministic.
- Effect: in the saving-throw roll path, Disadvantage when the saver is the caster's
  `hunters_mark_target`, the caster is a GOO Warlock 10+ with Hex active, and the save's ability
  matches. Clear it wherever the Hex rider is cleared (`combat_spells.cpp:4989`, 5308;
  `combat_turn.cpp:988`). When Hex moves to a new target, the ability moves with it.
- "Always prepared": `party_gen` / character setup adds Hex to a GOO 10+ sheet.
- The plain 2024 Hex also gives Disadvantage on ability checks of that ability. That's out of
  scope unless the engine has a check that matters (grapple/shove contests). Note it, don't
  build it.
- Test: GOO 10 Hex on WIS → target's WIS save rolls with Disadvantage. Not for other abilities,
  not for a non-GOO caster, and not after Hex ends.

## B3. Create Thrall (Great Old One 14)

> When you cast Summon Aberration, you can modify it so that it doesn't require Concentration.
> If you do so, the spell's duration becomes 1 minute for that casting, and when summoned, the
> Aberration has a number of Temporary Hit Points equal to your Warlock level plus your
> Charisma modifier.
>
> In addition, the first time each turn the Aberration hits a creature under the effect of
> your Hex, the Aberration deals extra Psychic damage to the target equal to the bonus damage
> of that spell.

- **Precedent: Archfey Fey Reinforcements** already does a no-Concentration, 1-minute summon:
  `app_summons.py:331` (`no_conc`), `:415` (10 rounds), and `summon_rounds_left` ticking in
  `combat_turn.cpp:372-377`. A concentration drop already spares fixed-duration summons
  (`combat_spells.cpp:5003-5014`). Reuse that path for Summon Aberration when the caster is a
  GOO Warlock 14+.
- The GUI offers the choice (with or without Concentration); the NPC path always takes it.
- Temp HP on arrival: Warlock level + CHA mod (minimum 1 total).
- Psychic rider: on the Aberration's first hit each turn against the summoner's
  `hunters_mark_target` while the summoner's Hex is active, add Psychic damage equal to Hex's
  bonus damage (roll `hunters_mark_dice`d`hunters_mark_die_size`). Hook it in the attack-result
  path next to the Hex rider (`combat_attack.cpp:4507`). It needs a per-turn flag on the
  summon.
- Replace the plan's older note ("At 14th level, the Great Old One's Summon Aberration does not
  cost Concentration", NPC_LEARNING_PLAN.md ~line 1557) with a pointer to this feature.
- Tests: no concentration taken; the summon lasts 10 rounds, then goes; temp HP is right; the
  Psychic rider fires once per turn, only on the Hexed target, and only while Hex is up.

## B4. Hurl Through Hell (Fiend 14)

> Once per turn when you hit a creature with an attack roll, you can try to instantly transport
> the target through the Lower Planes. The target must succeed on a Charisma saving throw
> against your spell save DC, or the target disappears and hurtles through a nightmare
> landscape. The target takes 8d10 Psychic damage if it isn't a Fiend, and it has the
> Incapacitated condition until the end of your next turn, when it returns to the space it
> previously occupied or the nearest unoccupied space.
>
> Once you use this feature, you can't use it again until you finish a Long Rest unless you
> expend a Pact Magic spell slot (no action required) to restore your use of it.

- **Precedent: Arcane Archer Banishing Shot**, which is "banished until the end of its next
  turn": `combat_fighter.cpp:806` calls `banish(bm, target, source, turns)`.
  `combat.hpp:1028-1039` and `combat_conditions.cpp:1228+` (Untouchable + Incapacitated,
  `returnFromBanishment` puts it back in its space or the nearest free one). Hurl Through Hell
  ends at the end of the **warlock's** next turn, not the target's. Check which side's turn
  `banish` ticks on, and add a variant if needed.
- Resource "Hurl Through Hell", 1 use, Long Rest refill (`class_resources.cpp`, next to
  Clairvoyant Combatant at ~line 610). When it's spent, a Pact slot restores it, as in
  `activateClairvoyantCombatant`.
- Trigger: any attack-roll hit, once per turn. Offer it like Eldritch Smite
  (`combat_attack.cpp:4086-4090` eligibility flag, `menus/riders.py:705` GUI offer) and bind it
  in `bind_combat_warlock.cpp`. Add `replay_record.py` coverage as for
  `apply_eldritch_smite_effect`.
- **A passed save does not spend the use (user, 2026-12-18).** Spend the use (or the Pact slot)
  only on a failed save.
- Damage: 8d10 Psychic, none if the target's creature type is Fiend. Record it under Step 5d
  (`RecRollScope`, CHA save + damage).
- Tests: a failed save banishes, deals the damage, and the target returns after the warlock's
  next turn; a Fiend takes no damage; a passed save does nothing and leaves the use unspent; the
  Pact-slot restore works; once per turn.

## B5. NPC (Level 4) use of the Blade features

The Blade NPC is only meaningful if the scripted policy uses these. Today
`combat_npc_riders.cpp` has no Eldritch Smite or Clairvoyant Combatant (only the GUI calls
them: `menus/riders.py:705`, `main.py:5234`). Add:

- **Eldritch Smite** on a pact-weapon hit, modelled on Divine Smite C7
  (`combat_npc_riders.cpp:296-334`). Policy for which slot and when: propose to the user.
- **Clairvoyant Combatant** as a spare-Bonus-Action option (`npcSpareBonusAction`, near Healing
  Light ~line 1075), on the melee target, once the bond lasts the fight (after B1).
- **Hurl Through Hell** on a hit (after B4), against the most dangerous target hit.
- **Create Thrall**: the NPC always casts Summon Aberration without Concentration (after B3).
- **Eldritch Hex**: the NPC picks the ability (after B2).

Propose the policies before coding; they shift the Step 6 parity numbers, so re-measure as
in 5c.8.

## Order and checks

B1 → B2 → B3 (needs B2's Hex state) → B4 → B5. Run `./test.sh` in the container after each
step. Don't run anything on the host. The determinism golden may move in B5; regenerate it
only on purpose, as in S10.

The Mask of Many Faces / Misty Visions / … invocations the engine doesn't list are out of
scope. So are the open invocation slots in the Blade table (1–3 per band), which the user
will decide.
