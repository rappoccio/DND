# Handoff: 6b.3, missing monster features (data)

*Written 2026-12-21 at 92772c4 (354/0). **Done 2026-12-21**: see "As built: 6b.3" in the plan and `plans/NPC_6B3_DEFERRED.md`. Plan: `NPC_LEARNING_PLAN.md` Step 6b, decisions K1–K10
(frozen; K8 amended 2026-12-21). Previous steps: 6b.2 wiring and 6b.1 are committed in 92772c4.*

## What 6b.3 is

34 monsters at CR ≥ 10 have no `spell_indices`, so in the arena they only make weapon attacks: no
breath, no eye rays, no spell-like actions. 6b.2's groups now field any of them as a boss, so this
matters more than it did. **K8:** all 34, **data only**, through `spell_indices` /
`npc_spell_groups` / `npc_spell_recharge` in `gui/DND2024_MonsterStats.json` (plus catalog spells
in `gui/spells.json` where a new one is needed). A feature that needs new engine code is **listed
and deferred**, not built. K10: implement → suite → user check → commit on request. Never push.

## The 34 (CR, name, what the action notes say)

Read from `meta.action_notes` (first clause shown). "→" is a first guess at the route; confirm
each one against the existing catalog before writing anything.

**Breath / cone / area saves: the `Breath*` route (should be pure data)**
| CR | Monster | Notes | Route |
|---|---|---|---|
| 11 | Adult Deep Dragon | 30ft cone, 38 psychic + frightened | Breath psychic cone; frightened rider: check the catalog |
| 13 | Adult White Dragon | Cold Breath 60ft cone 54 cold | `BreathColdCone…` (High tier) |
| 18 | Ancient Deep Dragon | 90ft cone, 44 psychic + frightened | as Adult Deep; 90ft is off-grid → override `inline` |
| 20 | Ancient White Dragon | Cold Breath 90ft cone 63 cold | off-grid size → `inline` |
| 14 | Rusted Wyrm | Stream Breath 60ft cone 45 fire + burning | `BreathFireCone…`; burning: check |
| 10 | Performer Legend | Majestic Song 20ft sphere, 22 psychic + charmed or frightened | inline save sphere |
| 10 | Spy Master | Smoke Bomb 20ft sphere, 28 poison + blinded | inline save sphere |
| 22 | Elemental Cataclysm | Cataclysmic Event (recharge 4–6), three area options | currently override `skip`; split into catalog spells if the riders exist |
| 15 | Salamander Inferno Master | Inferno Blast (recharge 5–6) 30ft sphere, 35 + burning + exhaustion | currently `skip`; damage part is data, exhaustion probably isn't |

**Why the dragons were missed:** `tools/derive_breath_weapons.py` only parses clauses containing
"recharge". These notes don't say it ("Cold Breath 60ft coone 54 cold damage"). Either add
`catalog` / `inline` entries for them in `tools/monster_breath_overrides.json`, with the recharge
value from the stat block (dragons: 5–6), or teach the deriver the named-breath form. The deriver's
dry run (`python3 tools/derive_breath_weapons.py`, in the container) currently reports 0 unparsed,
so nothing flags them.

**Ranged save / single-target actions: probably a spell-like catalog entry**
| CR | Monster | Notes |
|---|---|---|
| 12 | Erinyes | Entangling Rope, 120ft, 14 force + restrained |
| 11 | Horned Devil | within 10ft, 10 necrotic + 10 every round (Infernal Wound) |
| 23 | Kraken | Lightning Strike, 120ft, 33 lightning (Fling and Swallow: see below) |
| 16 | Gulthias Blight | Life-Drain 30ft, 14 necrotic + grappled/restrained, drains max HP |
| 23 | Blob of Annihilation | Restraining Globe 600ft, 18 acid + pulled + restrained (Engulf: see below) |

**Eye rays: several spells chosen at random each use**
| 13 | Beholder | charm / paralyze / fear / slow / enervation / telekinesis / sleep / petrify / disintegrate / death |
| 14 | Death Tyrant | the same set |

Many rays map onto spells that already exist (Hold Monster, Fear, Slow, Sleep, Disintegrate,
Finger of Death, Flesh to Stone, Charm). Check whether `npc_spell_groups` can stand in for "N
random rays per turn". If it can't, that part is engine work: list it and defer it.

**Weapon riders on hit ("Atk 1 on hit …"): check whether weapon data already covers them**
Aboleth (grapple; psychic to charmed/grappled), Chuul (grapple, poisoned, then paralyzed), Goristro
(push 20ft, prone), Marilith (constrict: grappled + restrained), Pirate Admiral (charmed or
poisoned), Purple Worm (grapple + restrained), Queen Forfallen (poisoned), Remorhaz (grapple;
Swallow), Roc (grapple + restrained), Spore of Moander (Consume), Vampire (grapple, then Bite
drain), Warrior Commander (Sap, Maneuver). These are weapon effects, not spells. If the weapon
schema has the riders (see `tools/monster_weapon_overrides.json` and the bestiary's `weapons`),
fill them. Swallow/Engulf/Consume (total cover inside the creature) almost certainly need engine
code → defer.

**Nothing in the notes: read the stat block**
Bandit Crime Lord, Beast of Malar, Haunting Revenant, Stone Golem (Slow spell-like action in the
2024 MM), Baba Lysaga's Creeping Hut, Nalfeshnee (Teleport only; its Horror Nimbus is a fear
emanation). Baba Lysaga's Creeping Hut is a Curse of Strahd creature, which `mob_groups` never
draws; ask the user whether it is in scope.

## How the existing pattern works

- **Catalog spells.** Generic `Breath<Element><Shape><Tier>` entries in `gui/spells.json` (save
  AoE, d6 dice). Tiers: Low ≤25, Medium 26–50, High 51–75, Enormous ≥76 average damage, sizes fixed
  per tier. An off-grid size or damage needs an `inline` override that mints its own catalog entry.
- **On the monster.** The name is appended to `spell_indices`; the recharge threshold goes in
  `npc_spell_recharge` (`{name: recharge_min}`). Innate X/day spells go in `npc_spell_groups`
  (`tools/add_npc_spells.py`, from `DND2024_MonsterStats.csv`).
- **Overrides.** `tools/monster_breath_overrides.json`: `catalog` (force a generic spell), `inline`
  (a full spell dict), `skip` (deferred). `derive_breath_weapons.py --write` applies them.
- **Readable names.** `analysis/audit_sample.py` turns `BreathColdConeMedium` into "Breath Weapon
  (Cold Cone)". A new non-breath feature needs a label there if its name is CamelCase.
- **Roles.** `tools/mob_groups.py` counts a creature as a caster only with ≥2 *real* spells;
  CamelCase feature names don't count. So giving a monster a breath doesn't move it to the back rank.

## Things to watch

- **Level 4 behaviour changes** for every monster you touch. Rerun the determinism golden
  (`tests/test_determinism.py`); it uses its own fixed creatures, so it probably won't change, but
  regenerate it on purpose if it does (K6 precedent).
- `tests/test_mob_groups.py` checks roles; a monster whose role changes may shift a group test.
- `spells.json` entries need the fields `_dict_to_spell` reads; copy an existing Breath entry.
- Data-only edits don't need the full suite by the project's rule, but this one changes play:
  run `./test.sh` before asking to commit.

## Measures (K9 for 6b.3)

On the same recipe as 6b.2 and 6b.1 (arena, seed 1, train split, 16 jobs, in the container):
- `python3 gui/arena.py run --episodes 1000 --jobs 16 --seed 1 --split train --record 6b3_after --out ml_runs/6b3/after.jsonl`
- `python3 analysis/audit_sample.py 6b3_after -n 20`: the bosses should now breathe and cast.
- NPC win rate per group type (6b.2 baseline, 400 episodes: Dragon 33%, Aberration 23%, Fiend 21%,
  Undead 10%, overall 29.2%), from the outcome JSONL's `scenario.group.group_type`.
- Parity: `level4` vs `l4-macro`, 300 each (6b.1 baseline: 26.0% / 23.7%, 264/300 the same).
- A count of how many of the 34 cast anything at all in the batch (segments with a `spell` whose
  actor is that monster).

## Deliverables

1. The data edits, with a list in the plan of what each of the 34 got.
2. A **deferred list**: each feature that needs engine code, with the rules text, as the BT
   handoffs did (`plans/WARLOCK_BLADE_FEATURES_HANDOFF.md` is a model).
3. "As built: 6b.3" in `NPC_LEARNING_PLAN.md` with the measures above.
4. Then K1: 6b.4 (re-record the 6000-episode batch, `spell_features` flags, retrain and re-gate
   Step 6).

## Loose ends from 6b.1/6b.2 (not 6b.3's job, for the user)

- 6b.1 band spells still never offered: the summons, Aura of Life, Death Ward, Heroism, Shield of
  Faith, Jump, Confusion, Plant Growth (the last two have no effect anywhere).
- Parity agreement is 264/300, down from 286, because of the Defer gap: Level 4's "approach, then
  AoE" has no legal macro candidate.
- The monster habitat CSV (`tools/monster_habitats.csv`) is still waiting on the user.
