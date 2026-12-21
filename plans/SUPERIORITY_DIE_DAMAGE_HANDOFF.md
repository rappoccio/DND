# Handoff: on-hit maneuvers never add their Superiority Die to damage (bug)

Found during BT1 (`plans/WARLOCK_BLADE_CRIT_AND_TABLE_HANDOFF.md`, the crit-riders audit). Written
2026-12-21 at `0242bbc`.

**DONE 2026-12-21, committed `22cfea5` (353/0, golden unchanged).** All six on-hit maneuvers add the
die per D1–D4. The die takes the attack's first damage type, read from the `AttackResult` (no weapon
index needed). A target the die drops goes Unconscious and gets no save or effect. Tests are in
`tests/test_fighter.py`. The GUI live check is done, and Pushing's size limit is fixed (below).

## The bug

In the 2024 rules, each of these Battle Master maneuvers adds the expended Superiority Die to the
attack's damage roll, then applies its effect: Trip, Menacing, Pushing, Goading, Distracting Strike
and Disarming. The engine spends the die and applies the effect, but it never rolls the die for
damage. The audit named only Trip, Menacing and Pushing, but **all six on-hit maneuvers have the
same gap.** They share one function.

Already correct (leave them alone): Precision Attack (the die goes on the roll), Sweeping Attack
(the die damages the second target), Riposte, Feinting Attack and Quick Toss (the die is added to
damage and doubles on a crit), Rally, Evasive Footwork and Parry.

## Where

- `gui/combat_fighter.cpp:146` has `CombatEngine::applyManeuverEffect(bm, attacker, target,
  maneuver_type)`. It takes no `AttackResult`, so it can't tell whether the hit was a crit and
  can't fold damage into the attack. Types: 0 Trip, 1 Menacing, 2 Pushing, 3 Goading,
  4 Distracting, 5 Disarming.
- It is called from two places:
  - NPC: `gui/combat_npc_riders.cpp:247`. The `AttackResult r` is in scope there.
  - GUI: `gui/menus/riders.py` `offer_maneuver`, at three call sites (~1081, ~1096, ~1116). The
    attack `result` is in scope there (the closure arg).
- Eligibility: `combat_attack.cpp:3894` sets `maneuver_available` on any hit by a Battle Master
  that has dice left.
- Bindings: `bind_combat_fighter.cpp:91` (`apply_maneuver_effect`); `ManeuverResult` is at
  `bind_types.cpp:2676`. `ManeuverResult` already has `extra_damage` / `extra_target_down`, which
  Sweeping uses.

## Models to copy

- **Damage folded into the attack, crit doubling:** `applyPsionicStrikeEffect`
  (`combat_fighter.cpp:95`). It rolls the die, rolls it again on `critical && !crit_canceled`,
  pushes onto `result.damage_breakdown`, bumps `result.total_damage`, applies temp HP and then HP,
  and calls `checkConcentrationOnDamage` + `processDamageTaken`. It opens a Step 5d
  `RecRollScope(..., "damage", ...)`.
- **The die as the weapon's damage type (resistances):** `applySweepingAttack`
  (`combat_fighter.cpp:~321`) uses the wielded weapon's first physical or magic damage type through
  `effectivePhysicalDamageMult` / `effectiveMagicDamageMult`.
- **Crit rule:** BT1 made every on-hit extra die double on a critical hit (`tests/test_crit_riders.py`).
  These six should join that rule.

## Fix (per Step 0 below)

1. Give `applyManeuverEffect` an `AttackResult& result` (and the weapon index, or the `Attack`, for
   the damage type). Before the effect branch, roll the die (×2 on a crit), scale it by the target's
   multiplier for the weapon's type, fold it into `result`, apply HP, and record it in
   `ManeuverResult.extra_damage` / `extra_target_down`.
2. **Order:** damage first, then the effect. If the die drops the target to 0 HP, skip the save
   and the effect.
3. Update both callers. NPC: pass `r`, then refresh `last_attack_result_`. GUI: pass `result`, log
   "+N superiority die damage", and handle `target_down` (the closures already check
   `result.target_down`, so it must be updated in place before that check).
4. Binding (D4): `apply_maneuver_effect` takes the `AttackResult` as its fifth argument, and the
   function folds the damage into that result in place, so Python sees the new totals.
   `tests/test_fighter.py` (~127, 156, 184, 660, 671, 687) builds a hit result to pass in. Check
   that pybind passes it by reference: `AttackResult` is a bound class, so the `&` parameter
   modifies the Python object.

## Step 0: FROZEN 2026-12-21 (user accepted every recommendation)

- **D1:** Fix all six on-hit maneuvers: Trip, Menacing, Pushing, Goading, Distracting, Disarming.
- **D2:** The die deals the weapon's damage type, so resistance, immunity and vulnerability apply
  (as in Sweeping).
- **D3:** Damage comes first. If the die drops the target to 0 HP, skip the save and the effect;
  the die is still spent.
- **D4:** Change the Python call to `apply_maneuver_effect(bm, attacker, target, type, result)`, and
  drop the old 4-argument form. Update the three GUI calls in `gui/menus/riders.py` and the six in
  `tests/test_fighter.py`.

## Tests

- New cases, in `tests/test_crit_riders.py` or `tests/test_fighter.py`: for each of the six types,
  HP drops by the die (1..size) on a hit, by 2..2×size on a crit, and by 0 when immune to the
  weapon's type. Add D3: a target dropped by the die gets no save and no condition. Check that one die is still spent per maneuver.
- Run the full suite with `./test.sh` (353/0 now). The determinism golden may change if a
  golden fight has a Battle Master hit with a maneuver. If it does, regenerate it on purpose and say
  so in the commit.
- Arena numbers (NPC win rate) will move slightly, since Battle Master PCs and NPCs both gain
  damage. No re-measure is needed unless the user asks.

## Found along the way (not in scope)

- **DONE 2026-12-21 (353/0):** Pushing Attack only moves a Large or smaller target. The engine has
  no size category for monsters, only the footprint, so the check is `getSize() <= 2` (1 cell is
  Tiny/Small/Medium), as the Push mastery does. A bigger target still takes the die and the die is
  spent; `push_distance` stays 0 and `ManeuverResult.too_large` is set. NPCs skip Pushing against
  it; the GUI button reads "too large to push" and the log says why. Test:
  `test_pushing_huge_target_not_moved` in `tests/test_fighter.py`.
