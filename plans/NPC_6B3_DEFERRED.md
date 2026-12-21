# 6b.3 deferred: monster features that need engine code

*Written 2026-12-21 with 6b.3 (`NPC_LEARNING_PLAN.md` Step 6b, K8: data only). Each item below
was left out of the data because the engine can't express it. The "Rules" lines paraphrase the
bestiary's `meta.action_notes` (and the stat block where noted); check them against the book
before building anything. What each monster did get is in the plan's "As built: 6b.3".*

## Conditions and riders the spell schema can't carry

1. **Burning from a save action.** Rusted Wyrm *Stream Breath*, Elemental Cataclysm *Clinging
   Flame*. Rules: on a failed save the target takes the damage and is Burning. The engine's
   Burning hazard (`applyBurning`: 1d4 fire each turn until put out) is only reached from items
   (`combat_resources.cpp`); a spell condition named "Burning" would be a different, unlinked
   condition. Needs: a spell-condition route into `applyBurning`.
2. **Salamander Inferno Master, Inferno Blast.** Rules: 30 ft sphere, on a failed save 35 damage,
   then 5 fire damage every turn and 1 Exhaustion level. The 35 fire is in the data; the
   per-turn fire (what ends it?) and the Exhaustion level are not.
3. **Infernal Wound** (Horned Devil, Infernal Tail). Rules: the wound deals 10 damage every round
   until it is treated. Modelled as a CON save at the end of each turn; "ends on magical healing
   or a Medicine check" needs an end-on-heal hook.
4. **Gulthias Blight, Life-Drain.** Rules: 30 ft, 14 necrotic, grappled and restrained, 14 damage
   every round, the target's HP maximum drops by 14 and the blight gains 14. In the data: the
   damage, Restrained and the per-turn 14 necrotic. Missing: the max-HP drain, the blight's gain,
   Grappled.

## Grapple-linked effects

5. **Restrained while grappled.** Purple Worm (Bite), Remorhaz (Bite), Roc (Talons), Marilith
   (Constrict), Gulthias Blight. Rules: the target is grappled *and* restrained, and the restraint
   ends with the grapple. The weapons now grapple (book escape DCs); nothing links a Restrained
   condition to the grapple. Marilith's Constrict is modelled as Restrained with a STR save at
   the end of each turn instead.
6. **Chuul, Paralyzing Tentacles.** Rules: a creature grappled by the chuul is Poisoned; on a
   second failed save it is Paralyzed. Needs a per-turn effect gated on "grappled by me".
7. **Aboleth, Consume Memories.** Rules: a creature within 30 ft that is charmed or grappled by
   the aboleth takes 10 psychic. Needs a target gate on "charmed or grappled by the caster".
8. **Swallow / Engulf / Consume.** Remorhaz (Swallow), Purple Worm (Swallow), Kraken (Swallow),
   Blob of Annihilation (Engulf), Spore of Moander (Consume). Rules: the target is inside the
   creature: blinded and/or restrained, total cover, ongoing acid (or force) damage each round.
   The Engulf spell's hold (`engulfs`, SP8c) is the nearest existing mechanism.
9. **Kraken, Fling.** Rules: throws a grappled creature 60 ft; it and each creature where it
   lands take 18 bludgeoning on a failed save.

## Multi-option and random actions

10. **Eye rays.** Beholder, Death Tyrant. Rules: the Eye Rays action shoots three *different*
    random rays (charm, paralysis, fear, slowing, enervation, telekinesis, sleep, petrification,
    disintegration, death). Modelled as ten single-target actions, one per turn, each recharge
    5–6, and Level 4 picks rather than rolls (the control rays first, through `control_priority`).
    Also missing: the telekinetic ray's 30 ft move, "turned to dust" at 0 HP (Disintegration) and
    "dies" at 0 HP (Death Ray). The Death Tyrant's Fear (10) and Enervation (16) averages differ a
    little from the Beholder's; it shares the Beholder's rays.
11. **Elemental Cataclysm, Cataclysmic Event** (recharge 4–6, one of four). Modelled as three
    separate recharge-6 actions (about 42% a turn against the book's 50%). *Swallowing Earth*
    (90 ft cube, 36 bludgeoning and acid, prone, buried, restrained, total cover, suffocating) is
    left out.
12. **Blob of Annihilation, Restraining Globe.** The 60 ft pull toward the globe is missing (the
    18 acid and Restrained are in the data). Weapon `Pull` exists; a spell pull does not.

## Spells and actions with no effect

13. **Slow** has no effect anywhere in the engine: `spells.json` carries no conditions for it and
    no code keys on its name. That blocks the Stone Golem's *Slow* action (2024 MM, recharge 5–6),
    and any PC who prepares Slow casts nothing. It is also missing from `control_priority`.
14. **Warrior Commander, Maneuver.** Rules: on a hit, an ally can move half its speed without
    provoking opportunity attacks. (Sap and Slow are in, as weapon masteries.)
15. **Nalfeshnee, Horror Nimbus.** The notes only list Teleport; the nimbus is modelled as a 15 ft
    Frightened emanation, recharge 5–6, no damage. Check the stat block for damage.

## Data gaps, not engine work

16. **Haunting Revenant** has no weapons at all (all three slots empty) and no action notes, so
    it can't attack. Needs its stat block.
17. **Bandit Crime Lord, Beast of Malar, Baba Lysaga's Creeping Hut**: nothing in the notes beyond
    their weapons, so nothing was added. The Hut is a Curse of Strahd creature `mob_groups` never
    draws.
18. **Vampire**: already had its grapple and Bite drain; nothing added.

## Found along the way

- **[fixed] Grapples aren't recorded.** A weapon rider's grapple goes through `resolveGrapple`, which
  writes no `condition_on` effect row, so the encounter record never shows who was grappled
  (Poisoned, Prone and spell conditions do show). Fixed 2026-12-21: `BattleMap::setAgentConditions`
  records Grappled on/off where the flag changes (`test_grapple_is_recorded`).
- **Wish lists monster features.** Wish's duplicate list is every catalog entry of level 8 or
  lower, which includes the level-0 monster features (`Breath…`, `EyeRay…`). `test_picks.py`'s
  count went 414 → 444 with the 30 new ones.
