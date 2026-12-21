# Handoff: BT2, Lifedrinker to SRD 5.2

Written 2026-12-21, after BT1 (a81348e, 353/0, determinism golden unchanged). Parent plan:
`plans/WARLOCK_BLADE_CRIT_AND_TABLE_HANDOFF.md` (Step 0 D1–D12 frozen; this step is D8). Build, run
the suite, commit and live-check as usual. Commit only when the user asks, and never push.

## Rules (SRD 5.2)

Lifedrinker (prerequisite: Warlock 9, Pact of the Blade): "Once per turn when you hit a creature
with your pact weapon, you can deal an extra 1d6 Necrotic, Psychic, or Radiant damage (your choice)
to the creature, and you can expend one of your Hit Point Dice to roll it and regain a number of Hit
Points equal to the roll plus your Constitution modifier (minimum of 1 Hit Point)."

It is optional ("you can"), the damage type is the player's choice, and the 1d6 is part of the hit,
so a Critical Hit doubles it to 2d6 (the BT1 rule).

**D8 (frozen).** The project doesn't track Hit Point Dice, so the heal is a fixed **5 (the average of
the Warlock's d8) + CON modifier, minimum 1**. It is limited only by once per turn. The temp-HP
version goes.

**D8 assumptions, confirmed by the user 2026-12-21:**
- NPCs always pick Necrotic.
- A PC gets a GUI offer: the damage type, then heal yes or no.
- An NPC heals whenever it is below max HP (D5 level 9).

## Today

`gui/combat_attack.cpp` ~4937, inside the attack resolution, runs automatically on every pact-weapon
hit once per turn. It deals `max(1, CHA mod)` Necrotic with no dice, grants that many temp HP, and
sets `lifedrinker_used`. Gate: Warlock 9+, `w.pact_weapon`, invocations 13 and 16, not used this turn.

Other references:
- `agent.hpp:1715` `lifedrinker_used`, reset at `:1921`. Bound in `bind_types.cpp:1288` and
  serialized in `battle_map_serialization.cpp:203`.
- `dialogs.py:485`, the invocation picker label: "+necrotic & temp HP — needs Pact of the Blade".
- `memory/known_limitations.md:1032` describes the old automatic version.
- `tests/test_warlock_phase3.py:646` `test_lifedrinker` asserts the old numbers (11 damage, 5 temp HP).

## BT2.0: auto-crits wipe the in-attack riders (pre-existing bug, found while writing this)

**Done 2026-12-21 (353/0, golden unchanged, uncommitted).** The auto-crit is now decided at the start of
`applyAttackResult`, right after the inline Reckless re-roll and before any rider. A plain hit is
promoted there: the weapon damage is re-rolled once as a crit, the resolveAttack extras (Rage, Combat
Inspiration) are carried over, and the record's hit roll is replaced. The late re-roll block and the
Crusher / Slasher patch-up are gone. The death-save cost stays where it was, keyed on the pre-attack
Unconscious snapshot. Test: `test_auto_crit_keeps_riders` in `tests/test_crit_riders.py`.

The Paralyzed / Unconscious automatic crit (`combat_attack.cpp` ~4975) runs **after** the in-attack
riders. When it promotes a hit to a crit, it resets the target's HP to `r.hp_before` and calls
`rollDamage`, which overwrites `r.total_damage` and clears `r.damage_breakdown` (`combat_attack.cpp`
~643–653). On a melee hit against a Paralyzed or Unconscious target, every rider that ran earlier in
the same function therefore loses its damage, while its once-per-turn flag stays spent and its side
effects (temp HP, the Superior Hunter's Prey splash) stay applied. That covers Hunter's Mark / Hex,
Create Thrall, Bestial Fury, Divine Fury, Frenzy, Colossus Slayer, Fey Dreadful Strikes, Surprise
Attack, the Conjure Minor Elementals emanation, the item and aura riders, and Lifedrinker today.
The riders also miss BT1's doubling on that path, because `r.critical` is still false when they run.

The out-of-band riders (both smites, Brutal Strike, Psionic Strike, Hand of Harm, Divine Strike,
Giant Ancestry, Arcane Shot, Gloom Dreadful Strike) are applied after the attack returns, so they
are not affected. The BT1 tests force crits with `crit_threshold = 2`, so they don't exercise this path.

**Likely fix.** Decide the auto-crit when the hit is decided: `tgt_incapacitated_at_attack` and
`tgt_within_5ft_at_attack` are already computed before the attack roll (~3185). Then roll damage
once, as a crit, before any rider runs, and drop the re-roll block. The Crusher / Slasher
`auto_crit_promoted` patch-up below it goes too, since their own blocks would then see the crit.
Check the Sentinel at Death's Door interplay (`crit_canceled` blocks a later auto-crit) and the
5d recorder (`replaceHitDamage`). The determinism golden may move. Regenerate it only on purpose.

**Decided (user, 2026-12-21): fix it first, as BT2.0**, with its own suite run and commit, before
the Lifedrinker work. Add a test that a Paralyzed-target melee hit keeps its in-attack riders, with
doubled dice (for example, Hunter's Mark with die size 1 gives exactly 2).

## The change

**Done 2026-12-21 (353/0, golden unchanged), live-checked 2026-12-21.** Implemented as below. Also: `apply_lifedrinker_effect`
is in `replay_record.py`'s recorded set; the GUI offer clears `lifedrinker_available` on Skip / dismiss; a
PC's heal question appears only when hurt (below effective max, `cant_heal` off). Tests:
`test_lifedrinker` (phase3), `test_lifedrinker_crit`, two NPC tests in `test_npc_warlock_blade.py`, three GUI
tests in `test_hurl_through_hell.py` (chain, skip / full HP, `resolve_combat_attack` dispatch). Phone
routing (`_ask_actor`) is unchanged and left for the live check.

**Engine.**
1. Replace the automatic block with an eligibility flag, like Eldritch Smite (~4087): on a
   pact-weapon hit with the same gates, set `lifedrinker_available = true`. Add
   `lifedrinker_available` to `Agent::Conditions` next to `lifedrinker_used`, reset it in the same
   place, and add it to the binding and to the serialization `X()` list.
2. New `int CombatEngine::applyLifedrinkerEffect(BattleMap&, int attacker_idx, int target_idx,
   int damage_type, bool heal, AttackResult& result) noexcept` in `combat_warlock.cpp`, next to
   `applyEldritchSmiteEffect`, which it mirrors:
   - It refuses with `-1` unless the flag is offered and unused, and the type is Necrotic,
     Psychic or Radiant.
   - It rolls 1d6, or 2d6 when `result.critical && !result.crit_canceled`, applies the target's
     multiplier for the type, and adds the result to `damage_breakdown` ("lifedrinker"),
     `total_damage` and `magic_damage_types`.
   - It applies the damage through temp HP to HP, then runs `checkConcentrationOnDamage` and
     `processDamageTaken`.
   - With `heal`, it heals the warlock by `max(1, 5 + CON mod)`, capped at `hp_max`, through the
     usual healing path, so anything that blocks healing (Chill Touch) still applies.
   - It sets used, clears available, logs the dice count, the type and the heal, and returns the damage.
   - Use `RecRollScope(…, "damage", …, "Lifedrinker")`, and a "healing" scope for the heal (see
     Rally, `combat_fighter.cpp` ~361).
3. Bind it as `apply_lifedrinker_effect` in `bind_combat_*` next to `apply_eldritch_smite_effect`.

**NPC policy** (`combat_npc_riders.cpp`, `npcAfterSwing`). Add it after B5 P1 (Eldritch Smite) and
before P3 (Hurl Through Hell). When the flag is up and the target is still in play, always take it:
Necrotic, and heal if `hp_cur < hp_max`. It costs no resource, so there's nothing to save it for.
`last_attack_result_ = r` afterwards, as the others do. The automated-PC path (`gloomAfterHit` →
`npcAfterSwing`) picks it up too. If the user prefers "the type the target resists least" over
always Necrotic, record the pick as a `"choice"` roll scope (as the Maneuver pick does) for the 5d
records.

**GUI** (`menus/riders.py`, `app_attacks.py`).
- Add `offer_lifedrinker(app, atk_idx, target_idx, atk_name, tgt_name, result, atk_msg, on_done=None)`
  modelled on `offer_eldritch_smite` (~701). Offer Necrotic, Psychic, Radiant and Skip, each label
  showing 1d6 or 2d6 on a crit. Then, if the warlock is hurt, ask "Heal 5 + CON (N HP)?" yes or no.
  Dismissing means Skip, so the chained prompts still follow.
- The dispatch in `app_attacks.py` ~925–960 is an `elif` chain, so one hit gets one offer. A
  Blade warlock can have Eldritch Smite, Lifedrinker and Hurl Through Hell on the same hit. Chain
  Lifedrinker the way Hurl Through Hell is chained in `pending_mastery_offer` (~1105–1121): add an
  `include_lifedrinker` that runs after Eldritch Smite and before Hurl Through Hell. Smite, then
  Lifedrinker, then Hurl, then Shield Bash / Charge, then Mastery.
- `_ask_actor` routes the prompt to the player's phone when the PC is player-controlled. Check that
  it shows there (M4 player server).
- `dialogs.py:485`: change the label to "+1d6 Necrotic/Psychic/Radiant, heal — needs Pact of the
  Blade".

**Docs.** Update `memory/known_limitations.md:1032` (Lifedrinker: offered, 1d6 of a chosen type,
optional heal of 5 + CON, no Hit Dice pool).

## Tests

- **Replace `test_lifedrinker`** (`tests/test_warlock_phase3.py:646`):
  - A pact-weapon hit offers it, and nothing is added until it is taken.
  - Taken, the damage is exact with `_pact_blade()` (die size 1 for the weapon), and the 1d6 lies
    in [1, 6] of the chosen type.
  - It is once per turn, and it is not offered for a non-pact weapon or below Warlock 9.
  - With `heal`, a hurt warlock regains `5 + CON mod` (minimum 1, capped at max). Without it, no
    heal. No temp HP either way.
- **Crit:** force the crit with `crit_threshold = 2` (see `tests/test_crit_riders.py`). The rider
  then lies in [2, 12], and some trials exceed 6. Add it to `test_crit_riders.py`. A Paralyzed
  target works too once BT2.0 is in.
- **NPC:** an automated Blade warlock at 9 takes Lifedrinker on a hit, Necrotic, and heals only
  when hurt. See `tests/test_npc_warlock_blade.py` for the B5 harness.
- **GUI:** the offer appears on a pact-weapon hit and chains after Eldritch Smite and before Hurl
  Through Hell. See the existing rider-prompt tests (`test_prompts.py`, `test_action_menu.py`).
- The determinism golden should not move unless its scenario has a level 9 Blade warlock. If it
  does move, say why.

## After BT2

BT3 is the `Warlock.BLADE` build (D1–D4, D9, D10). The D5 level 9 script ("Lifedrinker when
available and the warlock has lost HP") is then just this NPC policy.

**Found along the way, not in scope.** The smite offer labels (`offer_divine_smite`,
`offer_eldritch_smite`) show the undoubled dice count on a crit, although the engine rolls the
doubled count since BT1. Trip, Menacing and Pushing Attack never add their superiority die to the
damage (noted in the parent plan).
