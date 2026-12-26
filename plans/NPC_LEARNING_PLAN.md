# NPC Learning — Implementation Plan

Goal: NPCs that **beat Level 4 by a measured margin**. A transformer *teacher* is trained on
headless simulations, then distilled into one decision tree per archetype. Those trees are
the *students* that run in the engine as difficulty Levels 5/6. Every simulation can be
watched in a GUI **Playback** mode.

This plan supersedes Steps 11–13 of `NPC_AUTOMATION_PLAN.md` (hit-/kill-probability models,
NN training). Levels 1–4 and the "clamp to Level 4 until trained" behaviour stay as they are.

Status: **Step 0 decisions D1–D13 FROZEN 2026-11-09**, including the user-checked role table.
Step 0 Dockerfile edit made; it awaits the user's image rebuild + verification.
Step 1 (trace recorder) committed 4fcba0b; Step 2 (Playback) committed a386c7a (227/0),
live-checked by the user 2026-11-09; Step 3 (arena) committed 2026-11-09 (228/0), with the
party makeup in arena traces and on the Playback HUD. Open: the draw rate and the
generated-party source (Step 3b). Step 4 (archetypes + fallback chain) committed cdac471
(229/0). Step 5 (macro-actions, policy seam, entity observation) implemented 2026-11-09
(230/0), committed 5d42944, awaiting the user's check of the choices flagged in its as-built notes.
Step 6 code committed 16a0b6b (untrained). Step 7 machinery implemented 2026-11-09 (232/0),
untrained. **No training until Step 3b's generated parties exist** (user, 2026-11-09): order is
3b → **Ranger subclasses (user, 2026-11-10: code them up before any training)** → Step 6
training/gate → Step 7 training. Step 3b implemented 2026-11-10 (233/0).
**Ranger PIN lifted 2026-11-24**: `RANGER_SUBCLASSES_PLAN.md` R1–R5 are done (287/0), so the
next step is Step 6 training/gate.
**Step 5b added 2026-12-14 (user):** Level 4 never activates buffs (Rage, Shillelagh, Vow of
Enmity, …), so behaviour cloning would never learn them. Two parts are agreed: a buff phase at
turn start, and a `Buff` macro-action. They go in **before any training**, so the order is now
**5b → Step 6 training/gate → Step 7 training**. 5b's details S1–S10 were **FROZEN 2026-12-14**.
**Step 5b complete 2026-12-14** (5b.1–5b.4; 331/0). **Step 5c added 2026-12-14** (turn scripts;
C1–C12 **FROZEN 2026-12-14**). Order now **5c → Step 6 training/gate → Step 7**.
**Step 5c complete 2026-12-15** (5c.1–5c.8; 333/0); Step 5 and its 5b/5c additions are closed.
**Step 5d added 2026-12-15 (user):** encounter records — a structured, per-roll record of every
combat, stored as Parquet, from which statistics are computed and Step 6's targets are read. E1–E19
agreed in a grilling session 2026-12-15; **FROZEN 2026-12-15** after the user's review. Order
now **5d → Step 6 training/gate → Step 7**. Analysis (a matplotlib reader GUI) is a separate plan.
**Step 5d complete 2026-12-15** (37ac05c, E20 682efcc). **Step 6 trained and gated 2026-12-15:
PASS** (top-1 94.2%, win rate −1.5 pts vs Level 4); **Re-recorded 2026-12-16 at b7c17d6** (Sleep per SRD 5.2, Prone recorded, real Monk unarmed
strikes): `experiments/bc_l4macro_6k_b7c/`. **Decided (user, 2026-12-16): Step 6 is retrained and
re-gated on that batch before Step 7**, and PPO starts from the retrained weights, not from
`bc_l4macro_6k.pt`. Before that, the separate human-readable analysis work (E19) comes first.

---

## Step 0 — decisions (FROZEN 2026-11-09)

| #  | Decision |
| --- | -------- |
| D1 | **Teacher/student.** One shared transformer, conditioned on an archetype token, is trained offline in PyTorch (Python, in the container). Shipped NPCs run **decision trees**, one per archetype, evaluated in C++, with no ML runtime dependency. The transformer never runs at the table. |
| D2 | **Archetypes:** `Melee`, `Ranged`, `Blaster`, `Controller`, `HealerSupport`. Each has a defined **fallback chain** (Step 4). An agent never goes without a decision. |
| D3 | **Action space = Level 4 macro-actions**, each paired with a target (agent or cell). The policy picks *what*; the existing executors (`runWeaponTurn`, `runAoeTurn`, the caster executor, hide, flee, teleport-to-reach) do *how*. No per-cell movement policy in this plan. |
| D4 | **Observation = entity tokens:** one token per visible creature, plus a few map-summary tokens. It is built in C++ and bound to Python. The existing flat `getBattleObservation` is left untouched for compatibility. |
| D5 | **PC driver modes, switchable per run:** `Heuristic` (Level 4 drives the PCs) and `SelfPlay` (a learned policy drives them). `Human` is live play only, and its games are logged for later offline fine-tuning (Step 10). No online learning during a live session. |
| D6 | **Success metric:** the win rate of the Level 5 trees vs Level 4, on a **held-out** scenario set with **paired seeds** (same scenario and seed, swap only the NPC policy). Gate: beat Level 4 by **30 percentage points** (user, 2026-11-09). |
| D7 | **Playback first.** A trace format and a GUI Playback mode land before any training work, so every later step can be watched. Playback replays **recorded visual events + snapshots**; it does **not** re-execute the engine. The checked replay doesn't cover `run_npc_turn`'s internals. |
| D8 | **Determinism.** Simulations are seeded. Tree inference is pure and deterministic, so `test_determinism.py` and the golden stay byte-identical with Levels 5/6 off. Training itself need not be bit-reproducible. |
| D9 | **Brutality is a feature.** No "mercy" term in the reward. The DM picks Level 4 for a gentler table. |
| D10 | **Docker image** gains CPU-only `torch`, `numpy`, `scikit-learn`. The user builds the image; no project script builds it. CPU-only, because Docker on macOS has no GPU path. |
| D11 | **Levels 5/6 split:** Level 5 = trees from the teacher trained against `Heuristic` PCs. Level 6 = trees from the `SelfPlay`-hardened teacher. |
| D12 | **Parties come from saved party files *and* generated PCs.** Generated parties follow the role table below (the five party roles), so the sample set is large and balanced. |
| D13 | **Trace retention:** arena episodes keep a trace for a seeded 1-in-10 sample. Outcomes and summary stats are kept for every episode. GUI combats always write a trace. |

### PC party roles — class/subclass guess (Claude guesses, user checks)

These five **party roles** describe the *PC* side and drive the party generator. They are
separate from the five NPC archetypes in D2.

- **DEF**: defender / meat shield
- **ST**: single-target damage
- **MT**: multiple-target damage
- **CC**: crowd control
- **SUP**: support / healer

Each subclass gets a primary role and an optional secondary one. The generator builds the
**primary** about 75% of the time and the **secondary** about 25%. Each role has its own
build template (spell list, weapons, feats), so a Light Cleric built as CC really carries
control spells. Wizard Illusionist isn't implemented, so it's excluded (removed from the engine's
enums 2026-11-09, along with Druid Spores / Wildfire and Paladin Mounted Warrior / Redemption).

| Class | Subclass | Primary | Secondary | Why (guess) | User check | Signature sequence (spells in order · *features*) | Turn script |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Barbarian | Berserker | ST | DEF | Frenzy damage; rage resistances | y | *Frenzy, Rage* | Rage → Reckless Attack → Melee Attacks (Frenzy on the first hit; Brutal Strike if available, random choice) |
| Barbarian | Wild Heart | DEF | ST | Bear rage resists nearly everything | y | *Rage of the Wilds (Bear), Rage* | Rage (Bear) → Reckless Attack → Melee Attacks (Brutal Strike if available, random choice) |
| Barbarian | World Tree | DEF | SUP | Vitality of the Tree temp HP to allies; Branches pull | y | *Vitality of the Tree, Branches of the Tree* | Rage (Vitality of the Tree temp HP to an ally) → Reckless Attack → Melee Attacks (Brutal Strike if available, random choice); Branches of the Tree pull as a reaction |
| Barbarian | Zealot | ST | DEF | Divine Fury; very hard to kill | y | *Divine Fury, Warrior of the Gods* | Rage → Reckless Attack → Melee Attacks (Divine Fury on the first hit; Brutal Strike if available, random choice) |
| Bard | Dance | ST | SUP | Unarmored melee skirmisher | y | Blade Ward · *Dazzling Footwork, Bardic Inspiration, Inspiring Movement* | Melee Attacks → Bardic Inspiration to an ally as a bonus action (Agile Strikes: an extra unarmed strike) |
| Bard | Glamour | SUP | CC | Mantle of Inspiration; Mantle of Majesty (Command) | y | Command → Healing Word · *Mantle of Inspiration, Mantle of Majesty* | Turn 1: Mantle of Inspiration → Command; later turns Healing Word on an ally below half HP, else Command, else a cantrip |
| Bard | Lore | CC | SUP | Cutting Words + extra Magical Secrets | y | Hypnotic Pattern → Hold Person → Dissonant Whispers · *Cutting Words* | Hold Person upcast to the highest slot, on as many humanoids as it holds; no humanoid targets → Hypnotic Pattern; while concentrating → Dissonant Whispers at the highest slot on one target; Bardic Inspiration to an ally as a bonus action; Cutting Words as a reaction |
| Bard | Valor | ST | CC | Combat Inspiration; Extra Attack | y (ST/CC, user 2026-12-14, matching the generator) | Blade Ward · *Combat Inspiration, Extra Attack* | Melee Attacks → Bardic Inspiration to an ally as a bonus action |
| Cleric | Life | SUP | DEF | Disciple of Life; heavy armor | y | Healing Word → Mass Healing Word → Spirit Guardians · *Disciple of Life, Preserve Life* | Healing Word on an ally below half HP; Preserve Life when two or more allies are below half HP; Spirit Guardians if not concentrating; else Sacred Flame |
| Cleric | Light | MT | CC | Radiance of the Dawn, Fireball; Warding Flare |y | Radiance of the Dawn → Fireball → Spirit Guardians · *Warding Flare* | Radiance of the Dawn when two or more enemies are within 30 ft → Fireball when two or more enemies fit its area → Spirit Guardians if not concentrating; Warding Flare as a reaction |
| Cleric | Trickery | CC | SUP | Hypnotic Pattern / Confusion domain spells | y | Hypnotic Pattern → Hold Person → Bane · *Invoke Duplicity* | Turn 1: Invoke Duplicity → Hold Person upcast to the highest slot on as many humanoids as it holds; no humanoid targets → Hypnotic Pattern; while concentrating → Sacred Flame |
| Cleric | War | ST | DEF | Guided Strike, War Priest; heavy armor | y | Spiritual Weapon → Spirit Guardians · *War Priest, Guided Strike* | Turn 1: Spirit Guardians (preferred over Spiritual Weapon) → close to melee; later turns Melee Attacks → War Priest bonus-action attack (Guided Strike +10 on a miss) |
| Cleric | Grave | SUP | ST | Circle of Mortality healing; Path to the Grave | y | Healing Word → Spirit Guardians → Inflict Wounds · *Circle of Mortality, Path to the Grave* | Healing Word on an ally below half HP (Circle of Mortality maximises it on a downed ally) → Spirit Guardians if not concentrating → Inflict Wounds; Path to the Grave on the toughest enemy |
| Druid | Moon | DEF | CC | Wild Shape HP sponge | y | Moonbeam → Healing Word · *Wild Shape, Circle Forms* | Wild Shape (Circle Forms) → Melee Attacks in beast form; Wild Shape again when the form drops; out of form with no uses: Moonbeam if not concentrating, else Healing Word on an ally below half HP |
| Druid | Land | CC | MT | Entangle / Sleet Storm; circle spells add blasts | y | Entangle → Spike Growth → Sleet Storm · *Natural Recovery* | The best of Sleet Storm → Spike Growth → Entangle on the most enemies (one concentration spell); while concentrating → a damage cantrip |
| Druid | Sea | MT | CC | Wrath of the Sea aura damage + push | y | Call Lightning → Thunderwave → Ice Knife · *Wrath of the Sea* | Turn 1: Wrath of the Sea → Call Lightning; later turns a Call Lightning bolt each turn; Thunderwave or Ice Knife when two or more enemies are close together and Call Lightning is down |
| Druid | Stars | SUP | ST | Chalice form healing; Archer form | y | Healing Word → Guiding Bolt · *Starry Form (Chalice / Archer)* | Starry Form (Dragon) → Healing Word on an ally below half HP → else Guiding Bolt |
| Fighter | Champion | ST | DEF | Crit range; durable | y | *Improved Critical, Action Surge* | Melee Attacks → Action Surge on turn 1 → Melee Attacks again (Improved Critical is passive) |
| Fighter | Battle Master | ST | CC | Trip / Menacing / Pushing maneuvers | y | *Disarming Attack, Trip Attack, Menacing Attack, Action Surge* | Melee Attacks (a maneuver every turn, random choice) → Action Surge on turn 1 → Melee Attacks again |
| Fighter | Psi Warrior | DEF | ST | Protective Field |y | *Protective Field, Psionic Strike* | Melee Attacks (Psionic Strike on a hit) → Action Surge on turn 1 → Melee Attacks again; Protective Field as a reaction for an ally |
| Fighter | Eldritch Knight | DEF | ST | Shield + heavy armor | y | Shield → Haste · *War Magic* | Turn 1: Haste on self → Melee Attacks (Haste's extra action) → Action Surge → Melee Attacks; later turns Melee Attacks (War Magic swaps one attack for a cantrip); Shield as a reaction |
| Monk | Open Hand | CC | ST | Topple / push riders; Stunning Strike | y | *Open Hand Technique (Topple / Push), Stunning Strike, Flurry of Blows* | Melee Attacks (Stunning Strike on the first hit when Focus is available) → Flurry of Blows (Open Hand Technique: Topple, else Push) |
| Monk | Mercy | SUP | ST | Hand of Healing | y | *Hand of Healing, Hand of Harm* | Melee Attacks (Hand of Harm on a hit) → Flurry of Blows; Hand of Healing replaces a Flurry strike when an ally is below half HP |
| Monk | Shadow | ST | CC | Shadow Step burst; Darkness | y | *Shadow Step, Stunning Strike* | Shadow Step to an enemy (advantage on the next melee attack) → Melee Attacks (Stunning Strike) |
| Monk | Elements | MT | CC | Elemental Burst; elemental pushes | y | *Elemental Burst, Elemental Strikes* | Elemental Burst when two or more enemies fit in its area, else Melee Attacks (Elemental Strikes, +10 ft reach) → Flurry of Blows |
| Paladin | Devotion | DEF | SUP | Aura of Protection; Sacred Weapon | y | Shield of Faith → Bless · *Sacred Weapon, Aura of Protection* | Turn 1: Shield of Faith on self → Melee Attacks (Sacred Weapon); later turns Melee Attacks (Sacred Weapon), Divine Smite on the first hit while slots last |
| Paladin | Glory | ST | SUP | Inspiring Smite temp HP | y | Divine Smite → Heroism · *Inspiring Smite, Peerless Athlete* | Melee Attacks → Divine Smite on the first hit (Inspiring Smite temp HP to allies after it) |
| Paladin | Ancients | DEF | SUP | Aura of Warding | y | Ensnaring Strike → Moonbeam · *Aura of Warding, Nature's Wrath* | Turn 1: Ensnaring Strike → Melee Attacks; later turns Melee Attacks, Divine Smite on the first hit; Aura of Warding passive |
| Paladin | Vengeance | ST | DEF | Vow of Enmity | y | Hunter's Mark → Divine Smite → Hold Person · *Vow of Enmity* | Turn 1: Hunter's Mark → Melee Attacks (Vow of Enmity on the target); later turns Melee Attacks, Divine Smite on the first hit |
| Ranger | Beast Master | ST | DEF | Primal Companion as a second body | y | Hunter's Mark · *Primal Companion* | Turn 1: Hunter's Mark → Ranged Attacks; later turns Ranged Attacks → bonus action commands the Primal Companion to attack |
| Ranger | Fey Wanderer | CC | ST | Beguiling Twist charm/frighten | y | Hunter's Mark → Charm Person → Summon Fey · *Dreadful Strikes, Beguiling Twist* | Turn 1: Hunter's Mark → Ranged Attacks (Dreadful Strikes on hits); Beguiling Twist as a reaction |
| Ranger | Gloom Stalker | ST | CC | Dread Ambusher alpha strike | y | Hunter's Mark · *Dread Ambusher, Umbral Sight* | Hunter's Mark → Ranged Attack with Dread Ambusher (Dreadful Strike) → Ranged Attacks |
| Ranger | Hunter | ST | MT | Colossus Slayer, or Horde Breaker / Volley | y | Hunter's Mark · *Hunter's Prey* | Hunter's Mark → Ranged Attacks (Colossus Slayer on a wounded target) |
| Rogue | Thief | ST | SUP | Sneak Attack; Fast Hands items | y | *Sneak Attack, Fast Hands* | Ranged Attack (Sneak Attack) → Cunning Action Hide behind cover; no cover reachable → Disengage and move away |
| Rogue | Arcane Trickster | CC | ST | Enchantment/Illusion spells + Sneak Attack | y | Sleep → Hold Person → Hypnotic Pattern · *Sneak Attack* | Hold Person upcast to the highest slot on as many humanoids as it holds; no humanoid targets → Sleep; while concentrating → the Thief script (Ranged Attack with Sneak Attack → Cunning Action Hide) |
| Rogue | Assassin | ST | — | Assassinate alpha strike | y | *Assassinate, Sneak Attack* | Turn 1: Hide → Ranged Attack (Assassinate) → Cunning Action Hide; later turns as Thief |
| Rogue | Soulknife | ST | — | Psychic Blades | y | *Psychic Blades, Sneak Attack* | Psychic Blades Ranged Attack → Cunning Action Hide; no cover reachable → Disengage and move away |
| Sorcerer | Draconic | MT | ST | Blasts; Elemental Affinity on single-target spells (Draconic Resilience is only near-free Mage Armor, not DEF) | y (corrected by user) | Fireball → Scorching Ray → Burning Hands · *Elemental Affinity (Fire)* | Turn 1: Innate Sorcery → Fireball when two or more enemies fit its area → else Scorching Ray on one target → Burning Hands at close range (Elemental Affinity on fire) (Metamagic rule) |
| Sorcerer | Wild Magic | MT | CC | Blasts + Tides of Chaos | y | Fireball → Shatter · *Tides of Chaos* | Tides of Chaos (free) → Fireball when two or more enemies fit → else Shatter → else a cantrip; Innate Sorcery on turn 1 (Metamagic rule) |
| Sorcerer | Aberrant | CC | MT | Psionic spells | y | Hunger of Hadar → Dissonant Whispers → Arms of Hadar · *Psionic Sorcery* | Hunger of Hadar on the most enemies → while concentrating Dissonant Whispers at the highest slot; Arms of Hadar when two or more enemies are adjacent (Metamagic rule) |
| Sorcerer | Clockwork | SUP | CC | Restore Balance, Bastion of Law | y | Haste → Aid · *Restore Balance, Bastion of Law* | Turn 1: Haste on the strongest melee ally → Aid when two or more allies are hurt → else a cantrip; Bastion of Law on an ally; Restore Balance as a reaction (Metamagic rule) |
| Warlock | Fiend | MT | ST | Fireball list; Dark One's Blessing | y | Fireball → Scorching Ray → Burning Hands · *Dark One's Blessing* | Fireball whenever two or more enemies fit its area (keeps trying each turn); else Eldritch Blast (Agonizing Blast); no Scorching Ray; Dark One's Blessing passive |
| Warlock | Archfey | CC | SUP | Steps of the Fey; charm/frighten | y | Hypnotic Pattern → Faerie Fire → Misty Step · *Steps of the Fey* | Hypnotic Pattern on the most enemies (Faerie Fire before Hypnotic Pattern is available); while concentrating Eldritch Blast; Misty Step (Steps of the Fey) away when an enemy is adjacent |
| Warlock | Great Old One | CC | ST | Psychic Spells; Awakened Mind | y | Hideous Laughter → Dissonant Whispers → Hunger of Hadar · *Awakened Mind* | Hunger of Hadar when two or more enemies fit its area, else Hideous Laughter on the toughest enemy; while concentrating Dissonant Whispers, else Eldritch Blast |
| Warlock | Celestial | SUP | MT | Healing Light; Radiant Soul | y | Cure Wounds → Guiding Bolt · *Healing Light, Radiant Soul* | Healing Light (bonus action) on an ally below half HP; Cure Wounds on a downed ally; else Guiding Bolt → Eldritch Blast (Radiant Soul) |
| Wizard | Abjurer | DEF | CC | Arcane Ward / Projected Ward | y | Blade Ward → Shield → Counterspell · *Arcane Ward, Projected Ward* | Blade Ward (Action) → move into combat with its full speed; once Blade Ward is up and no enemy is in reach, Dash into combat; in melee, a damage cantrip; reactions Shield on self, Counterspell, Projected Ward on an ally |
| Wizard | Diviner | CC | SUP | Portent forces failed saves | y | Hypnotic Pattern → Hold Person → Web · *Portent* | Hypnotic Pattern when two or more enemies fit its area, else Hold Person upcast on humanoids, else Web; while concentrating a damage cantrip; Portent forces a low roll on an enemy's save against its control spell |
| Wizard | Evoker | MT | ST | Sculpt Spells, Potent Cantrip | y | Fireball → Scorching Ray → Burning Hands · *Sculpt Spells, Potent Cantrip* | Fireball when two or more enemies fit its area (Sculpt Spells protects allies), else Scorching Ray, else Burning Hands at close range; Potent Cantrip |

**Signature sequence** (B9a, from `gui/pc_templates.json`). This is what
generated PCs play in the arena and so in Step 6's dataset; the tracked party has none.
- **Spells, in order** (superseded by 5c.7b's Turn scripts, `arena.script_policy`). Each turn, `arena.signature_policy` casts the first spell in the list that
  has a legal macro candidate now (nearest enemy; a heal only on an ally below half HP; a
  concentration spell skipped while concentrating). If none is legal, the PC plays Level 4.
  A spell is listed only if the build has it prepared at that level, so low-level PCs run a
  shorter sequence.
- **Spells no macro offers** (Hunter's Mark and Hex as bonus-action buffs; reactions such as Shield
  and Counterspell; smite riders) are never matched by the policy. Since 5b the buff phase fires
  Hunter's Mark; the rest are cast only where the engine's own hooks cast them.
- **Features** (italics) aren't sequenced. They are on the sheet with matching choices, and fire
  where the executors or the 5b buff phase use them (Rage, Vow of Enmity, Sacred Weapon, Tides of
  Chaos, Starry Form, Wrath of the Sea…).

**Turn script** (all 48 drafted with the user 2026-12-14; 5c frozen 2026-12-14). Each subclass's explicit turn, naming
the Attack action (Melee or Ranged) and the subsidiary actions around it. `A → B` = A, then B;
`(…)` = a rider or choice inside the step; "Melee/Ranged Attacks" = the full Attack action with
Extra Attack. Decided so far:
- **Barbarians always declare Reckless Attack** (user: a defining class feature).
- **Battle Master always uses a maneuver.** **Every Fighter takes Action Surge on turn 1** (user: for simplicity).
- **Eldritch Knight, turn 1:** Haste → Attacks → Action Surge → Attacks (Haste's extra action comes before the surge). 5c checks the engine grants Haste's extra action on the casting turn.
- **Valor Bard is ST/CC** (user 2026-12-14), as `pc_templates.json` already has it.
- **Bonus-action buff first** (user 2026-12-14): Divine Smite, Hunter's Mark, Shield of Faith and Ensnaring Strike all take the bonus action, so turn 1 goes to the buff and smiting starts on later turns.
- **One concentration spell at a time** (user 2026-12-14): don't chain two concentration control spells. Lore Bard upcasts Hold Person to its highest slot to hold more humanoids, falls back to Hypnotic Pattern when no humanoid is a valid target, and then casts Dissonant Whispers at its highest slot on one target. 5c checks that upcast Hold Person takes the extra targets. Trickery Cleric and Arcane Trickster follow the same pattern (user 2026-12-14).
- **Heals go to an ally below half HP** (user 2026-12-14), Level 4's existing threshold.
- **War Cleric prefers Spirit Guardians** over Spiritual Weapon (both concentrate in 2024).
- **Stars Druid uses the Dragon form** (user 2026-12-14), as the 5b buff phase already does.
- **Metamagic rule, every Sorcerer** (user 2026-12-14): each leveled spell tries a Metamagic. **Careful Spell** when an ally is inside the spell's area; otherwise **Empowered Spell** on a non-concentration spell, **Extended Spell** on a concentration spell. Automated turns use no Metamagic today (5c gap), and the generated builds' `metamagic_options` order puts Quickened / Twinned / Heightened first, so the lists need Careful, Empowered and Extended among the options known early (5c).
- **Fiend Warlock** skips Scorching Ray: Eldritch Blast, retrying Fireball whenever it fits (user 2026-12-14).
- **Abjurer** casts Blade Ward, then heads into combat (user 2026-12-14). Blade Ward and Dash both take the Action, so it casts and moves its full speed on one turn and Dashes on a later turn if it's still out of reach.
- Brutal Strike, Reckless Attack, maneuvers and Action Surge are **not used by automated turns
  today**; Frenzy, Divine Fury, Dreadful Strike and Ambusher's Leap already fire on their own, and
  Rage / Hunter's Mark come from the 5b buff phase. The gaps become a new step (5c), frozen like 5b
  once the table is complete, before Step 6. Drafted as Step 5c below.

**Party templates**, drawn in these proportions:
- 50%: balanced 4, picking primary or secondary as ( DEF | ST, ST | MT, MT | CC | SUP, SUP).
- 30%: random 4 out of primary DEF, ST, MT, CC, SUP, no duplicates
- 20%: skewed, e.g. two DEF, no SUP, or a double caster. This guards against the policy overfitting to textbook parties.

Levels are drawn across all four tiers. A party's level and the mob CR budget come from
the 2024 encounter-difficulty table.

---

## Steps

### Step 0 — Dockerfile + plan freeze
- Add one `pip install` layer to the `Dockerfile`, pinned, CPU wheel index for torch:
  ```dockerfile
  RUN pip install --no-cache-dir --index-url https://download.pytorch.org/whl/cpu torch==2.5.1 \
   && pip install --no-cache-dir numpy==2.1.3 scikit-learn==1.5.2
  ```
  Kept as a separate layer after the apt/pip layer, so the base layers stay cached.
  Expect roughly +700 MB of image size.
- **The user rebuilds `rpg_map`.** Verification, in the container:
  `docker run --rm rpg_map -c "python3 -c 'import torch, sklearn, numpy; print(torch.__version__, sklearn.__version__)'"`,
  then `./test.sh`. The suite must be unchanged; no code has changed yet.
- D1–D13 and the role table frozen 2026-11-09. The 75/25 primary/secondary split was
  accepted as proposed; the party-template proportions are the user's revision above.

### Step 1 — Simulation trace format + recorder
- New `gui/sim_trace.py`: a JSONL trace. The header holds the map path, the agents JSON
  (inline), the seed, the policy per side, and the PC mode. Then one record per turn: actor,
  round, the display snapshot taken before the turn (the same data `_npc_anim_snapshot`
  takes), the serialized `take_npc_visual_events()` list, and the combat-log lines. A
  footer holds the outcome.
- Visual events need a JSON round-trip, `to_dict` / `from_dict`. This may be done in Python
  or as a binding, whichever is smaller.
- The GUI writes a trace for every combat, next to `replay_log.txt` (and likewise
  untracked). Human turns record as snapshot + log only.
- Test: record → load → identical event stream (`tests/test_sim_trace.py`).
- **Implemented 2026-11-09 (226/0).** As built: the event round-trip is in
  Python (`event_to_dict` / `event_from_dict`, every field, kinds as strings pinned to
  `NpcVisualEvent.Kind`); loaded events are `TraceEvent`s with the engine's attribute
  names, so `_npc_anim_start` takes them unchanged. The GUI writes `gui/sim_trace.jsonl`
  (gitignored). Three additions to the format above:
  - `spawned` on a turn record: the agent records of summons/reinforcements placed since
    the last record. Header + all `spawned`, in order, is the raw agent list.
  - A prelude record (`actor: -1`) holds log lines written before the first turn.
  - Human turns also carry their move events (the `record_moves` slides), since Playback
    would otherwise teleport those tokens.
  A fight restored from a save opens a fresh trace lazily, with `resumed: true`.

### Step 2 — GUI Playback mode
- **Load Playback…** from the menu → a read-only board. The controls are play/pause,
  step one turn, step back one turn, a speed slider (½×–8×), and a round/turn scrubber.
- Each turn is fed through the existing `_npc_anim_start(events, snapshot, on_done)`. Step
  back = re-seed from that turn's snapshot. No engine calls, no autosave, nothing writes to
  the save, and nothing reaches the player server.
- A HUD line shows the round, the actor, the actor's archetype + chosen macro-action (once
  Step 5 records it), and the policy per side.
- Verified headlessly through `tests/gui_driver.py` (load a trace, step, PNG).
- **Implemented 2026-11-09 (227/0).** As built, in `gui/playback.py` + small hooks in `main.py`:
  - **Table menu → Load Playback…** opens a `.jsonl` trace. Refused mid-combat or while an
    animation plays; an unreadable trace, a missing map image or a roster that won't place
    is refused with a flash and leaves the scene untouched.
  - **The DM's scene is set aside, not reloaded.** Entering stashes `bm`, `combat`, the map
    surfaces, the index-keyed metadata and the view flags by reference and builds the
    trace's board in fresh objects (a bare `CombatEngine`, so the checked replay log is not
    touched). Exit puts the same objects back. The test checks identity, the board, the
    window size, the roster's ownership and that no file in the scene folder changed.
  - While Playback is up, `run()` skips net submits, the NPC drive, the fog reveal, the
    net pump and push; `_handle_events` hands Playback every event but a resize (Quit
    leaves Playback first, so its prompt and terrain save are the DM's scene's).
  - Controls: Back / Play-Pause / Step, a 5-stop speed slider (½× 1× 2× 4× 8×, scales the
    animation clock via `App._npc_anim_speed`), a scrubber with round ticks, the turn's
    log lines, Exit. Keys: Space, ←/→, +/−, Esc. HUD line on the map: round, actor,
    driver, policy per side; a gold ring marks the actor.
  - After the last turn the board shows that turn's events folded over its snapshot.
  - **Format addition:** the header now records `manual_grid`; an older trace falls back
    to grid auto-detection.
  - **Not drawn:** the trace has no terrain, so doors, painted walls, lights and spell
    effects don't show; it's the map image, its grid and the tokens. A later format
    version can add the terrain doc to the header if wanted.

### Step 3 — Headless arena
- New `gui/arena.py` (CLI + importable). `run_episode(scenario, seed, npc_policy,
  pc_mode)` → outcome + optional trace.
- **Scenario generator:** a party (from saved PC files) vs a mob mix drawn from
  `DND2024_MonsterStats.json` by CR budget and archetype mix, on a map from `maps/`. Train
  and held-out sets are split by a scenario-hash, not by seed.
- **Reaction windows auto-resolve headless.** This was flagged as FUTURE WORK in
  `NPC_AUTOMATION_PLAN.md`. A parked decision is answered by the side's policy (Level 4
  rules for now), so episodes never block.
- **PC modes** `Heuristic` / `SelfPlay` (D5); `SelfPlay` stubs to `Heuristic` until Step 7.
- **Benchmark:** turns/sec and episodes/hour on one core, plus `--jobs N` process
  parallelism. That throughput sizes Steps 6–7.
- A round cap ends the episode as a draw.
- Test: a fixed scenario + seed gives an identical outcome twice.
- **Implemented 2026-11-09 (228/0).** As built, in `gui/arena.py` + `tests/test_arena.py`:
  - **Board loading.** A headless `App` is used **only as the loader** (`_load_map_png`,
    `_load_terrain`, `_load_agents`, so spells, class features, armor and NPC spell groups
    load exactly as in the GUI). It is built on a temp copy of a tiny map, so nothing is
    written beside `maps/`. Each episode gets a bare `CombatEngine(seed)`.
  - **Fight loop.** The fight is an engine-only loop that mirrors the GUI's turn chain.
    Both sides run through `run_npc_turn`: NPCs at the policy's level, PCs at Level 4.
    Reactions are answered by `auto_reaction`, which takes the first option the engine
    offers; Vitality of the Tree targets the most-wounded ally within 10 ft.
  - **Not modelled** (human-driven in the GUI today): legendary actions, Keeper of Souls,
    Tides of Chaos on initiative, and Thief's Reflexes.
  - **Scenarios.** A party is drawn from a saved party source: an agents file, a single-PC
    file, or a campaign `pcs/` directory. The default is the tracked
    `maps/TestDNDMap_agents.json` party. Mobs are drawn from the bestiary by the SRD 5.2 XP
    budget (party level × Low/Moderate/High × party size) in a melee/ranged/caster mix.
    The groups are placed 6–12 cells' walk apart in the map's largest open region.
  - **Split.** Held out = sha256 of (map, terrain, each creature's name/side/cell) mod 5 == 0.
  - **Outcome.** Each episode reports the winner (`pc`/`npc`/None) and the reason
    (`victory`/`round_cap`, plus `stuck`/`no_initiative` as guards), along with rounds,
    turns, reactions, creatures standing, HP fraction per side, and timings.
  - **Round cap and traces.** The round cap defaults to 20. Traces are kept for a seeded
    1-in-10 sample (`--trace-dir`), or for every episode with `--trace-all`, and an arena
    trace opens in Playback.
  - **CLI.** `python3 gui/arena.py run|bench --episodes N --jobs N --split train|heldout
    --npc-policy levelK --pc-mode Heuristic|SelfPlay --out x.jsonl --trace-dir d/`.
  - **Benchmark** (container, 18 cores): one core runs ~0.04 s/episode, about 86k
    episodes/hour and ~12,900 turns/s inside fights. `--jobs 4` runs ~122k episodes/hour.
    About 80% of an episode is board loading (map analysis), the obvious thing to cache if
    Step 7 needs more.
  - **Engine fix found by the arena.** An automated *PC* cast leveled spells with
    `slot_level = 0`, which charged the spell's own level. With no slot at that level, the
    cast was free: a Warlock with only 5th-level pact slots cast Command 18 times in one
    fight. Fixed in `combat_turn.cpp` (`npcCastSlotLevel`): an automated PC now pays the
    lowest slot at or above the spell's level, and the teleport-to-reach path pays it too.
    NPCs are unchanged, so the determinism golden is unchanged.
  - **Open, for the user:** about 35% of episodes are draws at the 20-round cap. They are
    slow grinds, not stalemates: in 54 of 55 sampled draws the mobs had lost more than 10%
    of their HP. Ranged (kiting) mixes are over-represented, and the one tracked party is
    weak (its Rogue is at −2 to hit). Raise the cap, add parties, or score draws by HP
    before Step 9's win-rate gate.
  - **Not yet built:** D12's *generated* parties (the role-table generator: build templates
    per class/subclass/role across four tiers). It plugs in as another party source; it
    is proposed as Step 3b.

### Step 3b — Generated parties (decisions B1–B13 FROZEN 2026-11-09, with the user's B5 / B9a changes)
D12's second party source: PCs built from the role table, so training sees a large, balanced
spread of party setups. **Training (Steps 6 and 7) waits for this.**

Prerequisite done 2026-11-09 (uncommitted): the five enum-only subclasses (Druid Spores /
Wildfire, Paladin Mounted Warrior / Redemption, Wizard Illusionist) were removed from the engine
enums, the bindings and the GUI lists. The remaining Paladin values are pinned, since snapshots
store the oath as an int. The D&D Beyond importer now knows Paladin Ancients / Glory and the four
Ranger subclasses. 232/0.

| #   | Proposed decision |
| --- | ----------------- |
| B1  | **Code + data.** `gui/party_gen.py` (a pure function of a seed) + `gui/pc_templates.json` (hand-authored build data). It emits the same save-format agent record the importer builds, so every loader path is unchanged. The arena takes it as a party source named `generated`. |
| B2  | **Scope.** Exactly the 48 subclasses in the role table, each built as its primary or its secondary role (94 builds; Assassin and Soulknife have no secondary). |
| B3  | **Level.** A tier is drawn uniformly (1–4, 5–10, 11–16, 17–20), then a level uniformly within it. All four PCs share the level. The mob budget follows from it, as today. |
| B4  | **Composition.** The plan's templates (50% balanced / 30% four distinct primaries / 20% skewed). A role slot draws a subclass with weight 3 where that role is its primary and 1 where it is its secondary, which gives the 75/25 split. The skewed 20% picks one of: two DEF and no SUP; no DEF; two casters + two ST; three ST + SUP. |
| B5  | **Ability scores** (user, 2026-11-09): min-maxed point buy, final scores **17 / 16 / 14 / 10 / 8 / 8** (15/15/14/10/8/8 bought + background +2/+1), placed by the build's ability priority (main ability 17, second 16, CON or the third 14). ASIs at 4/8/12/16 take the main ability to 20 first; the build's feat (if it has one) takes the first ASI. Level 19's Epic Boon is ignored. |
| B6  | **HP.** Max hit die at level 1, then the fixed average, plus CON mod per level (+ Tough / Durable as the engine applies them). |
| B7  | **AC.** A per-class armor kit: heavy = Chain Mail, then Plate from level 9; medium = 15 + DEX (max 2); light = 12 + DEX; Barbarian / Monk unarmored (the engine's Unarmored Defense); shield where the build has one. Encoded through `stats.ac` as the importer does, since the armor catalog is small. |
| B8  | **Magic items.** Weapon +1 from level 5, +2 from 11, +3 from 17. No AC items. |
| B9  | **Spells.** Each (class, role) build has a ranked list per spell level, using spells from `spells.json` only. The generator takes cantrips, then fills the class's 2024 prepared count from the highest castable level down. Always-prepared subclass spells (domain / oath / circle) come on top, from the same tables the GUI uses. |
| B9a | **Build-defining abilities** (user, 2026-11-09): each build names 2–4 signature abilities (e.g. Light Cleric: Radiance of the Dawn, Fireball; Evoker: Fireball, Sculpt Spells; Battle Master: Trip / Menacing maneuvers; Gloom Stalker: Dread Ambusher). Spells among them are always prepared first, ahead of the ranked list, and feature choices are set to match. **In fights** (user, 2026-11-09): an automated PC with signature spells tries one first whenever a legal candidate casts it, before Level 4's own choice; otherwise it plays Level 4. Per agent, arena only: PCs without signatures (the tracked party, every NPC) run plain Level 4, so the determinism golden is untouched. A signature concentration spell is skipped while the PC is already concentrating. Signature *features* (Dread Ambusher, maneuvers, …) are on the sheet and fire as the executors already use them. |
| B10 | **Sub-choices per build:** fighting style (as a feat), Hunter's Prey, Primal Companion (Land), Warlock invocations, Metamagic, Land type, Blessed Strikes, and so on, fixed per build. |
| B11 | **Names**, e.g. `Cleric (Light·MT) 7`; deterministic, unique within the party. |
| B12 | **Tests.** Every build at levels 1, 5, 11 and 17 loads in the engine with every spell / weapon resolved and sane HP / AC / slots; the same seed gives the same party; over many draws the composition proportions hold; an arena episode on a generated party runs. |
| B13 | **Source mix.** In the arena's default pool, `generated` is drawn 80% of the time and the tracked party file 20%. |

Review aid: `tools/print_party.py` renders a build (or a seed's party) as a short character sheet.

- **Implemented 2026-11-10 (233/0).** As built, in `gui/party_gen.py`,
  `gui/pc_templates.json` (signature moves adjusted by the user), `gui/arena.py`,
  `tools/print_party.py` and `tests/test_party_gen.py`:
  - **Records** are the importer's save format plus `signature_spells`, `signature_features` and
    `pc_build` (ignored by the loaders). The GUI's loader grants subclass / oath / patron spells and
    class features, as for any saved PC. The engine adds Draconic Resilience HP itself.
  - **Spells.** Signatures first (cantrips too: Blade Ward), then the ranked lists round-robin from
    the highest castable level down, so a high-level caster keeps low-level staples. Highest level:
    2024 progression per caster type; Eldritch Knight / Arcane Trickster use a third-caster table
    for what they prepare, and the engine supplies their slots. A short list can leave a build
    under its prepared count (a level-11 Ranger prepares 8 of 10).
  - **AC.** No armor pieces; `stats.ac` is back-solved so base + DEX is the kit's AC; a shield is a
    real off-hand Shield (+2); Defense (+1) is folded into the base. Barbarian / Monk / Dance Bard /
    Draconic Sorcerer / Armor of Shadows get the engine's own formulas.
  - **Arena.** The default party pool is `generated` + the tracked file, drawn 80 / 20; a pool
    without `generated` draws uniformly, as before. Scenario meta gains `generated_party` (seed,
    template, roles, level, builds). PCs with signature spells run at Level 5 through
    `signature_policy`: the first signature with a legal candidate is cast (nearest enemy target; a
    heal only on an ally below half HP; a concentration signature skipped while concentrating),
    else Level 4's choice through the macro path (`l4-macro`'s parity, ~8% of decisions Defer to
    the chain). The outcome records `pc_policy: level4+signatures`.
  - **Also fixed:** `sim_trace.class_text` now shows Druid circles and Paladin oaths.
  - **First look** (400 train episodes, Level 4 mobs): generated parties win 68%, NPCs 17%, draws
    15% (tracked party: 47 / 26 / 27). By difficulty, NPCs win 5% at Low, 16% at Moderate, 29% at
    High. For the user: NPC wins are the training signal, so Steps 6–7 may want harder budgets.

### Step 4 — Archetypes + fallbacks
- `enum class NpcArchetype { Melee, Ranged, Blaster, Controller, HealerSupport }`, plus
  `npcClassifyArchetype`. It refines the existing `NpcRole`: Caster splits on which Level 4
  planner the kit can feed (AoE → Blaster, control spells → Controller, heals/buffs →
  HealerSupport). Ties go by spell-slot weight. A per-agent DM override is optional.
- **Fallback chain**, applied at turn time and recorded in the trace:
  1. The tree's top macro-action, if it is legal and actionable now.
  2. The next-ranked actionable macro-action from the same tree (the leaves store a ranked
     list, not a single choice).
  3. The archetype's secondary role, e.g. Blaster with no slots → Ranged, Controller →
     Blaster → Ranged, HealerSupport → Controller → Ranged, Ranged with no ammo/LOS →
     Melee.
  4. The Level 4 resolver.
  5. `Simple`.
- No model file present → Level 4 for the whole run, with the existing one-time log line.
- Tests: classification fixtures per archetype; each fallback rung is forced and observed.
- **Implemented 2026-11-09 (229/0, uncommitted).** As built, in `combat_turn.cpp` +
  `tests/test_npc_archetypes.py`:
  - **Classifier.** `npcClassifyArchetype`: Melee/Ranged carry over from `NpcRole`. A Caster
    tallies its *known* combat-relevant spells (not just castable ones, so the archetype
    doesn't flicker as slots drain) with the planners' own predicates: AoE blast →
    Blaster, `control_priority` → Controller, HP heal or Help buff → HealerSupport. The
    largest tally wins, ties go by summed spell level, then Blaster → Controller →
    HealerSupport. A caster feeding none of the three (single-target damage only) is
    **Ranged**, which is what Level 4 already runs it as.
  - **Chain.** `npcDecide` returns an `NpcDecision` (archetype, rung, strategy);
    `resolveStrategy` is now `npcDecide(...).strategy`, and Levels 1–4 are the old code
    moved unchanged into `resolveHeuristicStrategy`. Every rung uses one test,
    `npcStrategyActionable`, which probes the executors' own planners. Ranged needs a ranged
    weapon and LOS to an enemy (the engine tracks no ammo). Rung 3 walks the archetype's
    strategies, then its secondaries': Melee {Simple}, Ranged {Hide (only with stealth
    tools), Range}, Blaster {AoE}, Controller {Control}, HealerSupport {Heal, Support}.
    Every chain ends Ranged → Melee. Rung 4 is taken only when Level 4's pick is
    actionable; rung 5 is unconditional Simple.
  - **Stand-in model.** Until Step 8 there are no trees, so a model is a ranked strategy
    list per archetype (`set_npc_archetype_model`), what a tree leaf will hold. Strategies
    stand in for Step 5's macro-actions. No model at all → Level 4 exactly, rung
    `Heuristic`. Some models, but none for this archetype → the chain starts at rung 3.
    Models live in memory only (no file format yet), and are not in a snapshot.
  - **Recorded.** `runNpcTurn` keeps the fresh turn's decision (`last_npc_decision`; reset
    at every fresh turn, so a corpse/Flee/Forcecage turn reports none). The GUI and the
    arena write it on the turn record as `decision: {level, archetype, rung, strategy}`;
    the Playback HUD shows `· Blaster: PreferAOE (rung 3 archetype)`.
  - **Not built:** the optional per-agent DM archetype override (it needs an agent-file
    field and a panel widget). Postponed by the user 2026-11-09. Determinism golden unchanged.
  - **User-checked 2026-11-09:** the stand-in model, "an archetype without a model starts
    at rung 3", and "owning a ranged weapon is the ammo test" are all accepted.

### Step 5 — Macro-action space + entity observation (C++)
- `availableMacroActions(bm, idx)` returns a list of `{kind, target_agent, target_cell,
  spell_idx}` built from the Level 4 planners: Attack, Kite, AoE, Control, Heal, Support,
  Hide, Dash, Disengage, Dodge, Flee, plus a legality mask.
- `executeMacroAction(bm, idx, action)` routes into the existing executors and keeps the
  park/resume contract (`NpcTurnState`).
- `getEntityObservation(bm, idx)` returns one fixed-width token per creature (self
  first). Each token holds: side, archetype, HP fraction, temp HP, AC, a speed/reach/range
  summary, a condition bitset, concentration, spell slots by tier, key resources, position
  relative to the actor, LOS, cover, whether it threatens the actor, and whether the actor
  threatens it. Map tokens summarize the local cover/chokepoint density.
- A new `NpcAutomationStrategy::Policy` dispatches through a pluggable C++ policy interface;
  trees implement it in Step 8, and Python can drive it from the arena.
- Every macro-action choice goes into the trace and the Playback HUD.
- Determinism golden unchanged.
- **Implemented 2026-11-09 (230/0), committed 5d42944.** As built, in `combat_turn.cpp` (+ types in
  `combat_types.hpp`, the interface in `combat.hpp`, bindings) and `tests/test_npc_macro_actions.py`:
  - **Kinds.** `NpcMacroKind` has 11 values: Attack, Kite, AoE, Control, Heal, Support, Hide, Dash,
    Disengage, Dodge, Flee. `NpcMacroAction` is `{kind, target_agent, target_cell, spell_idx, legal}`.
  - **Candidates.** `available_macro_actions` lists every candidate in a fixed order (kind, then
    spell, then target), each flagged `legal`; `macro_action_mask` gives one bool per kind. Attack,
    Kite and Dash get one candidate per enemy in play. AoE and Control get one per castable spell ×
    enemy (an area must net at least one enemy). Heal and Support get one per castable spell ×
    self/ally. Hide, Disengage, Dodge and Flee get one each. An actor that can't act has nothing legal.
  - **Execution.** `execute_macro_action` routes into the existing executors. Attack is the Simple
    turn and Kite the PreferRange turn, each with the target forced (`NpcStrategyPolicy::forced_target`).
    Hide is the PreferHide turn with its own targeting. AoE, Control, Heal and Support run
    `runAoeTurn` / `runCasterTurn` on a forced plan (`npcForcedAoePlan` / `npcForcedCastPlan`). Dash,
    Disengage, Dodge and Flee run a small new move-only executor. Park/resume is unchanged: a
    parked Policy turn stamps its macro on `NpcTurnState` (`has_macro`, `macro`, serialized), and
    the resume runs that macro again without asking the policy.
  - **Policy seam.** A C++ `NpcPolicy::rank(engine, bm, agent, archetype, actions) → indices` (Step 8's
    trees implement it). `set_npc_policy(callable)` wraps a Python callable. The new
    `NpcAutomationStrategy::Policy` (9) is used at Levels 5/6 once a policy is installed: the first
    legal index is rung 1 if it is the top one, rung 2 otherwise. Nothing legal → the Step 4 chain
    from rung 3. A policy replaces the Step 4 stand-in models. At Level 0 the Policy strategy field
    asks the policy too, and with none it fights Simple. An exception raised by the policy reaches
    the caller of `run_npc_turn` / `npc_decide`. `Policy` is not in the GUI's strategy menu.
  - **Recorded.** `NpcDecision` gains `has_macro`, `macro` and `macro_text`. The trace's `decision` gains
    `macro: {kind, target, cell, spell, text}`. The Playback HUD shows
    `· Melee: Attack → Goblin (rung 1 tree)`.
  - **Labels for Step 6.** `npc_heuristic_macro_action` gives Level 4's choice as the best-matching
    candidate.
  - **Observation.** `get_entity_observation` returns `agent_indices`, `creature_tokens` (55 floats each;
    names from `entity_observation_fields()`) and an 8-float `map_token` (`map_observation_fields()`).
  - **Arena.** `--npc-policy l4-macro` installs a Python policy that picks Level 4's own label, and
    `random-macro` installs a seeded random legal pick. Both run at Level 5.
  - **Parity check** (300 episodes each, same scenarios + seeds): `level4` NPCs win 26.0%, `l4-macro`
    25.7%, and 252/300 paired fights end the same. `random-macro` wins 7.3%. The macro path
    reproduces Level 4, and the choice of macro-action matters.
  - **For the user to check:**
    1. *A forced target is never swapped.* An Attack/Kite on an enemy it can't reach this turn Dashes
       toward it. Level 4 instead retargets to whoever it can reach. This is most of the 48 paired
       divergences above.
    2. *Casts are legal out of range.* The executor closes the distance first, as Level 4 does. Heal
       is legal on any ally below max HP; Level 4's 50% threshold is its own judgment, not a rule.
    3. *Tokens cover every creature in play, with a `perceived` flag.* The plan said "one token per
       visible creature". Dropping hidden/invisible enemies would leave Attack candidates with no
       token to point at, so they are flagged instead. The dead are left out.
    4. *"Cover" is `exposure`.* The engine has no half/¾-cover model, so a token carries the share of
       its creature's standing enemies that have line of sight to it.
    5. *One map token*, not several: wall density at radius 2 and 5, a corridor measure, the share of a
       full move's square that is reachable, and nearby/total enemy and ally counts.
    6. *Hide is one candidate* with PreferHide's own targeting, not one per enemy.
  - **Not built:** the Playback HUD shows a macro only for Policy turns; it shows no Level 4 label
    on heuristic turns. Step 6's dataset writer calls `npc_heuristic_macro_action` itself.

### Step 5b — Buffs: turn-start buff phase + `Buff` macro-action (added 2026-12-14)

**Why.** No NPC executor activates a buff. Nothing in `combat_turn.cpp` calls `activateRage`,
Shillelagh, Hunter's Mark, Hex, Vow of Enmity or any other `activate*` feature. The only
exceptions are the `Support` planner's ally Help spells (Bless and the like) and casting
invisibility on itself. Step 6 clones Level 4, so a buff Level 4 never uses is one the teacher
never sees. Step 7 can't find it either, because no macro-action offers it. The PCs are
automated too (Level 4 in `Heuristic` mode, a policy in `SelfPlay`), so they need the same fix.
Otherwise the NPC trees train against a party that never Rages.

**Agreed by the user 2026-12-14:** (1) add the buff phase, (2) add the `Buff` action.
**S1–S10 FROZEN 2026-12-14** (user):

| #  | Decision |
| --- | -------- |
| S1 | **Both sides.** The buff phase and the `Buff` kind live in the shared C++ turn code, so NPCs and automated PCs (Level 4 `Heuristic`, `level4+signatures`, `SelfPlay` policies) all get them. Nothing is NPC-only. |
| S2 | **Buff phase = buffs that cost a Bonus Action, or no action at all.** It runs at the start of an automated turn, before the main action, at every level that automates (1–6 and Policy). It is a fixed rule, not a learned choice: the bonus action is cheap, and a rule keeps the action space small. |
| S3 | **Buff phase trigger.** A buff fires when all of these hold: it isn't already active; its resource (uses, slot, Channel Divinity) is available; **combat is imminent**, meaning an enemy is within the actor's move + reach (melee buffs) or within range + LOS (ranged buffs) this turn; and, for a concentration buff, the actor isn't already concentrating. At most one buff per turn, since it spends the bonus action. |
| S4 | **Buff phase priority.** The bonus action goes to a buff *unless* Level 4 would spend it on healing a downed ally (Healing Word and the like). A buff beats an off-hand attack and Spiritual Weapon. **A buff never stops the actor moving** (user, 2026-12-14): it still walks its full speed and takes its action as usual. The only thing it can give up is a *bonus-action* Dash (Cunning Action and the like). Even then, the buff yields to that Dash only when the Dash is what puts an enemy in reach this turn and the buff can wait a turn. An Action Dash is untouched. Among several buffs, the fixed order is: class rage/form (Rage, Wild Shape forms, Starry Form, Wrath of the Sea, transformations), then weapon buffs (Shillelagh, Sacred Weapon), then target marks (Hunter's Mark, Hex, Vow of Enmity on the turn's target). |
| S5 | **Initial buff-phase list**, each checked against the engine's own entry point for its action cost when it is implemented: Rage (+ Rage of the Gods when Rage starts; the Wild Heart choice is Bear unless set), Shillelagh, Hunter's Mark, Hex, Vow of Enmity, Sacred Weapon, Innate Sorcery, Starry Form, Wrath of the Sea, Trance of Order, Revelation in Flesh, Dragon Wings, Celestial Revelation, Avenging Angel / Elder Champion / Living Legend, Tides of Chaos. Anything whose engine entry point turns out to cost an Action moves to S6. |
| S6 | **`Buff` macro-action = buffs that cost an Action.** A 12th `NpcMacroKind`, **appended** so the 11 existing kinds keep their numbers. Candidates: castable Action-cost buff spells on the actor itself that `Support` doesn't already offer (Support stays the ally-buff kind), plus Action-cost features (Corona of Light, Elemental Attunement, Psychic Veil, Intimidating Presence, …). It gets one candidate per spell/feature, with the target (the actor or its ally) as the feature requires. Legality: the same resource, not-active and concentration tests as S3. Execution casts and then moves the actor toward its nearest enemy with its remaining speed (or holds position for a ranged actor already in range), through the existing caster executor's approach. |
| S7 | **Level 4's rule for `Buff`**, so Step 6 has labels: on the first turn combat is imminent (S3), when no enemy is adjacent yet, Level 4 takes the best-ranked `Buff` candidate. **Buffing does not stop the advance** (user, 2026-12-14): a `Buff` turn casts and then still moves toward the fight with its full speed, the same as a Level 4 caster that closes in and casts. What it gives up is the Action, so it can't also Dash or attack. If no enemy is within one move but one is within a Dash, Level 4 Dashes instead and leaves the buff for the next turn. Otherwise it plays as today. `npc_heuristic_macro_action` labels it `Buff`. The rule is deliberately simple, because PPO (Step 7) is where "is the buff worth the turn" gets learned. |
| S8 | **Python signatures.** `arena.signature_policy` stays spells-only. A signature that is now a buff (Hunter's Mark, Hex, Shillelagh) is fired by the buff phase rather than as the turn's macro. A feature signature (Rage, Vow of Enmity, Starry Form…) is covered by S5, which is what the template's `features` list always assumed. |
| S9 | **Not in the engine, out of scope:** Abjure Foes (Paladin Channel Divinity) isn't implemented. Adding it is a separate engine item; once it exists, it joins S6 as a `Buff`/`Control` candidate. |
| S10 | **Determinism.** This **changes Level 4's play**, so the determinism golden and `test_determinism.py` expectations are regenerated on purpose (an accepted exception to D8, made once in this step). The Step 5 parity check (`level4` vs `l4-macro`) and the Step 3b "first look" win rates are re-measured and recorded here. A per-agent "no auto-buff" switch is **not** built. |

**Pre-coding amendments A1–A5 (user, 2026-12-14).** These came out of a read of the engine
before any 5b code was written. A3–A5 amend the frozen S2–S5 above.

| #  | Amendment |
| --- | --------- |
| A1 | **Hex is a bonus action.** `spells.json` gets `"casting_time": "BonusAction"` for Hex, as the rules say. This is a data fix that lands in the first 5b code step. |
| A2 | **Each `activate*` entry point spends its own cost.** Today the engine's buff functions disagree on whether they or their caller spend the bonus action. They're made consistent: the engine function charges the action, bonus action or resource. The buff phase only checks that the cost can be paid, then calls it. |
| A3 | **Free buffs (amends S3/S4).** Sacred Weapon, Vow of Enmity and Tides of Chaos cost no action in the engine. That matches the 2024 rules: Sacred Weapon and Vow trigger "when you take the Attack action", and Tides is free. The buff phase fires them **without spending the bonus action**, and they **don't count** toward S3's one-buff-per-turn limit. Sacred Weapon and Vow of Enmity fire only on a turn when the actor takes the Attack action. |
| A4 | **Flight buffs are deferred (amends S5).** Dragon Wings and Revelation in Flesh are taken off the S5 list. They grant a fly speed, but the turn code walks whenever it can, so the buff gives it nothing. Follow-up item: "automated turns fly when they have a fly speed". Once that's done, the two rejoin S5. |
| A5 | **Buff phase runs after the movement reset (amends S2).** Each turn resets movement after the point where the buff phase would run, which discards Rage's Instinctive Pounce (an extra half-speed move). The order becomes: reset the turn's movement, run the buff phase, then take the macro. A buff's extra movement then survives for that turn. |

- **Observation.** Entity tokens gain "buff active" bits (raging, a form/transformation active,
  a mark on this creature from the actor's side), so the policy can see buffs. The token
  width changes, which is fine because nothing is trained yet.
- **Trace / HUD.** The buff phase is recorded on the turn record as `buff: {name, target}` and
  shown in Playback before the macro (`· Rage → Melee: Attack → Goblin`). A `Buff` macro
  shows like any other.
- **Tests** (`tests/test_npc_buffs.py`): each S5 buff fires on the imminent-combat turn and
  never re-fires while active; concentration is respected; healing a downed ally beats a buff
  (S4); a buffing actor still moves its full speed on the same turn, both for a buff-phase buff and for a `Buff` macro (S4/S7); the `Buff` kind is legal or illegal per S6, Level 4 picks it per S7 and the label
  matches; and a PC-side agent in an arena episode Rages (S1).
- **Order.** 5b is done before Step 6 trains anything. Step 6's dataset is regenerated after it.

**Sub-steps (2026-12-14).** 5b.1 A1 + A2 · 5b.2 the buff phase (S2–S5, A3–A5, S8) ·
5b.3 the `Buff` kind (S6, S7) and the observation bits · 5b.4 S10's re-measures and close-out.

**As built: 5b.1 (331/0 with 5b.2, uncommitted).**
- A1: Hex has `"casting_time": "BonusAction"`.
- A2: Rage, Starry Form, Wrath of the Sea, Innate Sorcery, Dragon Wings (extending only; dismissing
  is free), Draconic Resistance, Revelation in Flesh and Celestial Revelation now check for and spend
  the bonus action themselves, like Avenging Angel, Elder Champion, Living Legend, Trance of Order and
  Intimidating Presence already did. `activateRage` now returns `bool` and refuses when the agent is
  already raging, has no bonus action, or has no Rage use left (it used to rage on 0 uses). Starry Form,
  Wrath of the Sea and Innate Sorcery also refuse when already active.
- GUI: `App.bonus_used = True` *spends* an engine bonus action, so every handler that set it after one
  of those calls was charging twice (a real double charge for a creature with two bonus actions). The
  handlers for Rage, Intimidating Presence, Innate Sorcery, Trance of Order, Revelation in Flesh,
  Celestial Revelation, Avenging Angel, Living Legend and Elder Champion no longer set it. The Rage
  button now logs a refusal instead of claiming a rage.
- A5 part 1: Instinctive Pounce used to grant its half speed only to the engine's parallel budget,
  which no mover reads, so it was lost in the GUI as well as under automation. It now adds to the
  agent's own budget too.
- Spell buffs (Shillelagh, Hunter's Mark, Hex) are not `activate*` entry points: executeSpell doesn't
  charge casting time. The buff phase pays their bonus action before `beginCast`, as the conceal tail
  already does for its bonus-action Invisibility.

**As built: 5b.2 (331/0, uncommitted).** `gui/combat_npc_buffs.cpp`, `tests/test_npc_buffs.py`.
- `runNpcTurn`, fresh turn: decide → seed the movement (A5) → `runNpcBuffPhase` → dispatch the macro.
  Each executor's fresh-turn seeding goes through `npcSeedTurnMovement`, which skips when
  `runNpcTurn` already seeded this agent's turn. A buff cast that parks (a Counterspell window) parks
  the turn; the resume skips the phase and dispatches the decided turn. A NoOp (cowering) turn buffs
  nothing.
- Order: Tides of Chaos (free), then one bonus-action buff: Rage (+ Rage of the Gods, free), Starry
  Form (Dragon constellation: the Archer and Chalice forms need bonus actions the automation never
  takes), Wrath of the Sea, Celestial Revelation (Inner Radiance: no flight, per A4), Avenging Angel,
  Elder Champion, Living Legend, Trance of Order, Innate Sorcery, then Shillelagh, then Hunter's Mark,
  then Hex.
- Imminence (S3): Rage and Shillelagh need an attackable enemy within the remaining move plus melee
  reach. A mark needs its target within the spell's range and line of sight. The rest need either,
  using the actor's longest ranged weapon or castable spell for the range. Distances are straight-line
  footprint distances; walls are not pathed around.
- **Own uses only.** The phase never pays a fallback currency: no level-5 slot for a capstone, no
  Sorcery Points for Innate Sorcery or Trance of Order. A DM can still pay those by hand.
- Mark target: the macro's target if the policy named one, else the target the decided strategy's
  own priority picks (lowest HP for PreferRange/PreferHide, casters first for PreferTargetCaster).
- S4 heal: when the turn is a heal turn (PreferHeal, or a `Heal` macro) and the planned heal is a
  bonus-action spell, the phase leaves the bonus action alone. That covers any target, not only a
  downed one, because the heal executor never checked the bonus action itself.
- S4 Dash: a Cunning Action actor with no enemy in reach this turn but one within a Dash keeps its
  bonus action, and the buff waits a turn.
- A3: Sacred Weapon and Vow of Enmity fire from `runWeaponTurn` just before a swing
  (`npcAttackActionBuffs`). Sacred Weapon only fires for a melee weapon. Vow of Enmity goes on that
  swing's target, within 30 ft, unless a vow on a standing creature is still running. Neither touches
  the bonus action.
- New gate: every NPC planner reads its castable list through `npcCastableSpells`, which drops
  bonus-action spells once the bonus action is spent. Without it, a caster that had just buffed could
  also plan Spiritual Weapon or Misty Step as its action.
- **Engine bug found and fixed:** `beginTurn` dropped any concentration that had no living
  condition-target, and Hunter's Mark and Hex keep their mark on the caster's stats, not as a
  condition. Both therefore lost concentration at the caster's next turn start, including a GUI
  player's Hunter's Mark. They now keep it, and the mark can still be moved when its creature drops.
- Trace and HUD: `NpcDecision.buffs` is a list of `{name, target}` (a list rather than the single
  `buff` written above, because Tides of Chaos and Rage of the Gods can fire alongside the
  bonus-action buff). It is traced as `decision.buffs`, and Playback shows
  ` · Rage → Melee: Simple`.
- S8 needed no code. Hunter's Mark and Hex are not offered by any macro kind, so
  `arena.signature_policy` never matched them as signatures. The buff phase now fires them.
- S10: the determinism golden is unchanged. Its automated NPCs have nothing to buff, so no
  regeneration was needed.

**As built: 5b.3 (331/0).** `gui/combat_npc_buffs.cpp` (the Buff half), `combat_turn.cpp`,
`tests/test_npc_buffs.py` (+8 tests).
- `NpcMacroKind::Buff` = 12 (appended). `NpcMacroAction` gains `feature` (an `NpcBuffFeature`, -1 for a
  spell). Bound as `NpcBuffFeature` / `NPC_BUFF_FEATURE_COUNT`, `feature=` on the constructor.
- **Candidates (S6), all on the actor itself.** Spells: Crusader's Mantle, Holy Aura, Globe of
  Invulnerability, which are the Action-cost self auras the engine gives an effect. Self buffs that carry
  conditions (Blur, Blade Ward, Haste…) are already `Support` candidates on self, so they stay there.
  Spells with no engine effect (Mage Armor, Mirror Image, Fire Shield, Divine Favor…) aren't offered.
  Features: Corona of Light, Elemental Attunement, Psychic Veil. **Intimidating Presence is left out**:
  the engine charges it a bonus action (S6 called it an Action), and it frightens enemies rather than
  buffing the actor. User 2026-12-14: leave it as is.
- Legality: castable / own resource (Psychic Veil's own use only, never a Psionic Energy die, as the buff
  phase), not already running, and a concentration aura only when not concentrating. Not imminence:
  that's Level 4's rule, not legality.
- **Level 4 (S7)**, `npcLevel4BuffPick`: an enemy within a *full* move + reach, or within range and sight
  (the decision is taken before the turn's movement is seeded); no enemy adjacent; not a PreferHeal turn;
  a legal candidate. Best = highest spell level, then the features in order. It runs at Level 4 and at
  Levels 5/6 clamped to Level 4, not at the 5/6 chain's Level 4 rung, nor Levels 1-3. Stateless: "the
  first imminent turn" in practice, because the buff is then running (or concentration blocks it). The
  decision carries the Buff as its macro, and `runNpcTurn` runs a macro for a Buff turn as for a Policy
  turn. `npc_heuristic_macro_action` returns the same candidate.
- Executor `runBuffMacroTurn`: the buff, then close on the nearest enemy with the remaining speed. A
  non-melee actor with an enemy already in range and sight holds. A buff no longer legal at execution
  (a parked window spent the slot) falls back to a weapon turn. Elemental Attunement picks the element
  the nearest enemy takes most from (Fire on a tie). Resumable: cast parked → move; move parked → done.
- The buff phase skips the target marks on a turn whose Buff concentrates (the aura would drop them).
- Observation: four bits appended to the entity token (55 → 59): `raging`, `form_active` (Starry Form,
  Wrath of the Sea, Celestial Revelation, Rage of the Gods, the L20 forms, Trance of Order, Innate
  Sorcery), `buff_active` (Shillelagh, Sacred Weapon, Corona, Elemental Attunement, a self aura), and
  `marked` (Hunter's Mark, Hex, or a running Vow of Enmity on it from the actor's side).
  `ml/features.py` adds a buff-feature one-hot to each candidate row; `FEATURE_VERSION` 2.
- Trace: `macro.feature` when set. The HUD shows `Buff: Crusader's Mantle` like any macro.
- `test_npc_macro_actions.py`: the kind count is 12. `test_arena_macro_policies` (seed 3) now ends with
  every PC down, so the last NPC turns have nothing legal and fall to the chain's Simple rung; the test
  allows that rung, and a Level 4 PC decision may carry its own Buff macro. Determinism golden unchanged.

**As built: 5b.4 — S10 re-measures (2026-12-14).** Arena, seed 1, train split, 16 jobs; outcome
JSONL in `ml_runs/5b4/` (gitignored). The party pool is now the default `generated` + tracked file
(80 / 20), so these runs aren't scenario-for-scenario the same as the Step 5 parity, which predates 3b.
- **Parity** (300 episodes each, same scenarios + seeds): `level4` NPCs win **32.3%** (PCs 55.3%,
  draws 12.3%), `l4-macro` **31.7%** (56.7 / 11.7), and **283/300** paired fights end the same (was
  252/300). `random-macro` wins 6.0%. The macro path still reproduces Level 4, now with the Buff kind,
  and agrees more closely than before.
- **First look** (400 episodes, Level 4 mobs, default pool): PCs **58.2%**, NPCs **30.8%**, draws
  **11.0%** (was 68 / 17 / 15). Generated parties alone: PCs 56.4%, NPCs 31.0%, draws 12.6%. By
  difficulty, NPCs win 10.7% at Low, 36.7% at Moderate and 40.6% at High (was 5 / 16 / 29).
- **Tracked party only** (400 episodes): PCs 70.2%, NPCs 28.0%, draws 1.8% (was 47 / 26 / 27). By
  difficulty, NPCs win 4.7% at Low, 27.6% at Moderate and 50.0% at High. The file was refilled with a
  random party on 2026-11-12, after the first look, so this row isn't a like-for-like comparison.
- **Reading.** Both sides buff now, and NPC wins nearly doubled on the default pool (17% → 31%), with
  fewer draws at the round cap. The Step 3b note that Steps 6–7 may want harder budgets matters less:
  NPC wins, the training signal, are now about a third of fights.
- The determinism golden needed no regeneration in 5b (its automated NPCs have nothing to buff).
  **Step 5b is complete.**

### Step 5c — Turn scripts: class riders + per-build scripts (C1–C12 FROZEN 2026-12-14)

**Why.** The role table's *Turn script* column (all 48 agreed with the user 2026-12-14) says
explicitly how each generated PC plays: which Attack action (Melee or Ranged), and the riders and
subsidiary actions around it. Much of it isn't done by automated turns today (Reckless Attack,
Brutal Strike, maneuvers, Action Surge, Metamagic), and the rest is only approximated by
`arena.signature_policy`'s "first legal signature spell". 5c makes the automation play the scripts,
before Step 6 trains anything.

**Decisions C1–C12, frozen by the user 2026-12-14:**

| #   | Decision |
| --- | ---------------- |
| C1  | **Two layers.** *Class riders* (C3–C7) are fixed rules in the shared C++ turn code, so every automated creature with the feature uses them, NPC or PC, as 5b's S1 (user 2026-12-14: yes, NPC monsters too). *Per-build scripts* (C8) are data on generated PCs, run by the arena's PC policy. |
| C2  | **Data.** `pc_templates.json` gains a `script` per subclass: an ordered list of steps, each a spell or action plus its conditions (turn 1 only; min enemies in the area; humanoid targets; not concentrating / while concentrating; an ally below half HP; an adjacent enemy) and an `upcast: max` flag. `signatures.spells` is rewritten to match the script (Fiend drops Scorching Ray). |
| C3  | **Reckless Attack.** A Barbarian always declares Reckless Attack before its first melee attack of the turn, every turn (user 2026-12-14). **Brutal Strike**, from level 9: on the first attack that has Reckless advantage, it gives up the advantage for a Brutal Strike, choosing at random among the options it knows (user 2026-12-14). |
| C4  | **Battle Master maneuvers.** One maneuver every turn while superiority dice last, chosen at random among those known and legal for the swing (attack-roll or on-hit) (user 2026-12-14). |
| C5  | **Action Surge.** Every Fighter spends Action Surge on its first turn in combat, for a second Attack action. Eldritch Knight, turn 1: Haste → Attacks (Haste's extra action) → Action Surge → Attacks. |
| C6  | **Metamagic.** Every Sorcerer applies one Metamagic to each leveled spell when it has the points: Careful Spell if an ally is in the area; otherwise Empowered Spell (not concentration) or Extended Spell (concentration). The generated builds' `metamagic_options` are reordered so Careful, Empowered and Extended are the first known. |
| C7  | **Divine Smite.** A Paladin smites on its first hit each turn when the bonus action is still free, i.e. after turn 1's bonus-action buff (Shield of Faith, Hunter's Mark, Ensnaring Strike). **Slot** (user 2026-12-14): the lowest available slot, except on a critical hit, which spends the highest available slot. |
| C8  | **Script executor.** The arena's PC policy walks the build's `script` in order each turn and takes the first step whose conditions hold and whose macro candidate is legal (choosing the upcast candidate when `upcast: max`). If none, Level 4 plays the turn, as today. It replaces `signature_policy`'s ordering. Bonus-action and reaction steps that aren't macros (Bardic Inspiration, Healing Light, War Priest, Flurry of Blows, Shield, Counterspell, Projected Ward…) are covered by C9. |
| C9  | **Audit first (5c.0).** Before any code, list each script step the engine's automation already does (Flurry of Blows, Stunning Strike, Open Hand Technique, Bardic Inspiration, War Priest, Healing Light, Wild Shape, Call Lightning re-bolts, the reaction hooks, Gloom Stalker picking its bow…) and each it doesn't. The gaps come back to the user to scope before 5c.1. |
| C10 | **Engine checks**, in the audit: Haste grants its extra action on the casting turn; upcast Hold Person takes its extra targets; Hypnotic Pattern / Spike Growth / Hunger of Hadar candidates prefer the most enemies with no ally inside. |
| C11 | **Determinism.** C3–C7 change Level 4's play for creatures with those features, so the determinism golden is regenerated if it changes (the S10 exception, once more). |
| C12 | **Re-measure.** As S10: `level4` vs `l4-macro` parity and the first-look win rates, recorded under 5c. Step 6's dataset is generated after 5c. |

**Sub-steps.** 5c.0 audit (C9, C10) → 5c.1 martial riders (C3–C5, C7) → 5c.2 Metamagic
(C6) → 5c.3 script data + executor (C2, C8) → 5c.4 re-measure + close-out (C11, C12).

All four open points settled by the user 2026-12-14 (C1 yes; C3 random, Reckless always;
C4 random; C7 lowest slot, highest on a crit). **5c.0 audit done 2026-12-14 (below); the gaps
go back to the user to scope before 5c.1.**

#### 5c.0 audit (C9, C10), 2026-12-14, read from source at bb56fb4

How automated turns reach a feature today: the **5b buff phase** (`combat_npc_buffs.cpp`), the
**weapon executor** (`runWeaponTurn`), the **caster planners** (`npcPlan*Cast`), **resolution**
(passive riders applied inside attack/spell resolution), and **reaction windows**, which the arena
answers with the first non-Skip option (`arena.auto_reaction`). On-hit riders that the GUI offers as
buttons are only flagged `*_available` on the attacker; no automated path spends them.

**Already done by automation** (no 5c work):
- Buff phase: Rage, Rage of the Wilds, Starry Form, Wrath of the Sea, Tides of Chaos, Innate
  Sorcery, Hunter's Mark, Hex; Sacred Weapon and Vow of Enmity on the Attack action.
- Resolution (passive): Frenzy, Divine Fury, Sneak Attack, Assassinate's advantage, Colossus Slayer,
  Elemental Affinity, Potent Cantrip, Radiant Soul, Agonizing Blast, Dreadful Strike / Dread
  Ambusher, Horde Breaker, Aura of Warding, Improved Critical.
- Reaction windows: Shield, Counterspell, Cutting Words, Warding Flare, Restore Balance, Branches
  of the Tree, Vitality of the Tree (arena picks the target), Guided Strike.
- Turn code: Primal Companion command (unspent bonus action), Misty Wanderer, Cunning Action Hide
  (PreferHide route B), Disengage / Dash macros, heals on an ally below half HP (Level 4's threshold).

**Engine has it, automation never uses it** (5c work):
- *Class riders, C3–C7 as frozen:* Reckless Attack and Brutal Strike (the `CombatDecider` hooks
  default to no, and the arena sets no decider); Battle Master maneuvers; Divine Smite (flagged
  available, never spent); **Action Surge exists only in the Python GUI** (`actions.py` /
  `app_attacks.py`), so C1's "shared C++ turn code" means porting it into the engine first;
  Metamagic (engine supports Careful / Empowered / Extended, no automated caller).
- *On-hit riders, not covered by C3–C7:* Stunning Strike, Open Hand Technique, Hand of Harm,
  Psionic Strike, Inspiring Smite.
- *Bonus actions:* Flurry of Blows, **War Priest (Python GUI only, like Action Surge)**, Bardic
  Inspiration, Healing Light, Hand of Healing, Shadow Step, Psychic Blades' bonus strike.
- *Actions / features:* Moon Wild Shape, Mantle of Inspiration, Mantle of Majesty, Preserve Life,
  Invoke Duplicity, Elemental Burst, Bastion of Law, Steps of the Fey Misty Step, War Magic.
- *Reactions not offered through a window* (so the arena can't take them): Protective Field,
  Beguiling Twist, Portent (`usePortentDie` exists, GUI-driven).

**Not in the engine at all:** Sculpt Spells (only Careful Spell's `careful_targets` exists),
Projected Ward, and Call Lightning's re-bolt (`spells.json` has it as a one-shot single-target
DEX save; RAW it is an area that re-bolts each turn as an action).

**C10 engine checks:**
- **Haste:** the engine grants the extra action on the casting turn (`haste_action_available` is
  set when the Hasted condition lands). Automation never spends it; only the GUI's Haste Action
  button does. So the EK turn-1 script needs a 5c executor step.
- **Upcast Hold Person:** the engine takes the extra targets
  (`num_targets + (slot − level) × targets_per_upcast_level`) when the caller passes them and the
  slot. Automation doesn't: `npcPlanControlCast` treats a Multiple control spell as single-target,
  `npcForcedCastPlan` fills extra targets only for heals and buffs, and `npcCastSlotLevel` always
  spends the lowest slot. Needs C2's `upcast: max` plus a multi-target control plan.
- **Area targeting (Hypnotic Pattern, Spike Growth, Hunger of Hadar):** the planners aim at each
  enemy's cell and maximise **enemies − allies** inside the area (`npcAreaNetEnemies`), so an ally
  inside is a penalty, not a veto. The script says "no ally inside"; whether to make it a hard veto
  is for the user.

#### Amendment 2026-12-15: the audit's gaps are all in scope (C13–C16, user)

| #   | Decision |
| --- | -------- |
| C13 | **Port Action Surge and War Priest** from the Python GUI into the engine, so the shared C++ turn code can use them (C1). The GUI buttons call the engine entry points afterwards. |
| C14 | **Every "engine has it, automation never uses it" item is automated in 5c:** the on-hit riders (Stunning Strike, Open Hand Technique, Hand of Harm, Psionic Strike, Inspiring Smite), the bonus actions (Flurry of Blows, War Priest, Bardic Inspiration, Healing Light, Hand of Healing, Shadow Step, Psychic Blades), the actions and features (Moon Wild Shape, Mantle of Inspiration, Mantle of Majesty, Preserve Life, Invoke Duplicity, Elemental Burst, Bastion of Law, Steps of the Fey, War Magic, Haste's extra action), and the GUI-only reactions become reaction windows (Protective Field, Beguiling Twist, Portent). Each follows its subclass's Turn script; where the script is silent, the as-built notes say what was chosen. |
| C15 | **Build the missing engine features:** Sculpt Spells, Projected Ward, and Call Lightning as RAW (area, re-bolt each later turn as an action while concentrating). |
| C16 | **Area spells and allies:** an automated area cast never includes a living ally, unless the caster can protect it: an Evoker's Sculpt Spells, or a Sorcerer's Careful Spell paid for this cast. Replaces "enemies − allies" in the area planners. |

**Sub-steps, amended 2026-12-15** (replacing the list above):
5c.1 martial riders: Reckless Attack, Brutal Strike, maneuvers, Action Surge (ported, C13), Divine
Smite, Inspiring Smite, Psionic Strike → 5c.2 Monk: Stunning Strike, Open Hand, Flurry of Blows,
Hand of Harm / Healing, Shadow Step, Elemental Burst → 5c.3 other bonus actions and features: War
Priest (ported), Bardic Inspiration, Healing Light, Psychic Blades, Wild Shape, the Mantles,
Preserve Life, Invoke Duplicity, Bastion of Law, Steps of the Fey, War Magic, Haste's extra action
→ 5c.4 reaction windows: Protective Field, Beguiling Twist, Portent → 5c.5 new engine features
(C15) → 5c.6 Metamagic (C6) + the ally rule (C16) → 5c.7 script data + executor, incl. upcast
multi-target Hold Person (C2, C8) → 5c.8 re-measure + close-out (C11, C12). Each sub-step: build,
suite green, commit on request.

**5c.1 as built (2026-12-15, 332/0).** New TU `gui/combat_npc_riders.cpp`; tests in
`tests/test_npc_riders.py` (11). The weapon executor calls `npcBeforeSwing` before each
Attack-action swing and `npcAfterSwing` after each swing resolves (inside the existing between-swing
hook), and `npcTryActionSurge` when the Attack action runs out. `npcAfterSwing` spends only what the
swing offered, then clears the offers it passed over, so an offer never carries to a later target.
- **Reckless Attack:** declared before the first melee or thrown swing every turn (C3).
- **Brutal Strike** (engine changed to 2024 RAW, user 2026-12-15): declared before the roll
  (`conditions.brutal_strike_declared`), it makes the next Strength attack with no Disadvantage
  forgo its Advantage, and is spent on that roll, hit or miss; on a hit the damage and effect
  apply. A roll with Disadvantage leaves the declaration for a later swing. Automation declares it
  on the first Reckless swing each turn, effect(s) at random: L9 Forceful / Hamstring, L13 adds
  Staggering / Sundering, L17 two different ones. The GUI gains a free "💥 Brutal Strike next
  attack (no Advantage)" action (offer class I for players); the post-hit effect menu is
  unchanged. Fixed along the way: Brutal Strike's damage now runs the concentration check and
  on-damage handling like Divine Smite's.
- **Maneuvers (C4):** one a turn. The engine stores no known-maneuver list (the GUI offers all), so
  the random pick is among the engine's on-hit set, skipping the ones that do nothing to this target
  (Trip on a Prone target, Menacing on a Frightened one, Disarming on an unarmed one, a repeat Goading
  or Distracting). Sweeping is left out (it needs a second target). On a miss, Precision Attack when
  the die can close the gap.
- **Action Surge (C5, C13):** `CombatEngine::useActionSurge`, bound as `use_action_surge`; the GUI
  button now calls it. Automation surges once a combat (`action_surge_used_this_combat`, reset at
  combat start with the other per-combat markers), right after the first Attack action that actually
  swung. A turn spent only closing in doesn't use it up.
- **Divine Smite (C7):** first hit while the bonus action is free; the lowest slot, the highest on a
  critical hit. **Inspiring Smite** follows it, to the living ally (or the Paladin) within 30 ft
  with the most HP missing.
- **Psionic Strike:** every hit that offers it (once a turn) while Psionic Energy lasts.
- The determinism golden did not change.

**5c.2 as built (2026-12-15, 332/0).** Monk automation in `gui/combat_npc_riders.cpp`; tests in
`tests/test_npc_riders.py` (+7). Engine rules fixed to SRD 5.2 first (user 2026-12-15, "fix all"):
- **Flurry of Blows** now spends its Focus Point and the Bonus Action in the engine (neither the
  engine nor the GUI charged the Focus Point before); returns `valid=False` without them, and stops
  if the target drops.
- **Stunning Strike:** DC is the Focus DC (8 + WIS + PB, was DEX); L5+; a Monk weapon or an Unarmed
  Strike (no Simple/Martial data, so a Monk weapon = melee, not Heavy, not two-handed). On a
  success, the caster-ticked `StunningStrikeSaved` condition halves Speed (`initMovement` and the
  engine budget) and gives Advantage to the next attack roll against the target, until the Monk's
  next turn.
- **Open Hand Technique:** free (was 1 Focus); Topple = DEX save or Prone, Push = STR save or up to
  15 ft, **Addle** (replaces Deny Reaction) = no Opportunity Attacks until its next turn
  (`conditions.addled`, read by `detectProvokes`); Focus DC. GUI menus relabelled.
- **Hand of Healing in place of a Flurry strike** is allowed from L3 (RAW; the engine had it at L11
  only): `executeFlurryOfBlows(…, heal_target)`.

Automation (C14; where the script is silent, as noted):
- **Stunning Strike** on the first hit while Focus lasts, for Open Hand, Shadow and subclass-less
  Monks; not on a Stunned or immune target. *Silent:* Mercy and Elements don't use it (their Focus
  goes to Hand of Harm and Flurry / Burst).
- **Hand of Harm** (Mercy) on a hit while offered.
- **Bonus Action after the attacks** (`npcMonkBonusAction`): Flurry of Blows on the target (else the
  weakest enemy in reach) while Focus lasts; Open Hand uses Topple, Push on a Prone target; Mercy
  replaces a strike with Hand of Healing on the most-wounded creature on its side within 5 ft
  (itself included) below half HP. With nobody in reach, a Mercy Monk heals with a standalone Hand
  of Healing before it moves. *Silent:* with no Focus, one **Martial Arts** strike when the Attack
  action swung.
- **Shadow Step** (L6+, Bonus Action): to the nearest free cell within the engine's 30 ft that
  reaches the target, even when already adjacent (for the Advantage); the engine's light gate
  applies. It takes the Bonus Action, so no Flurry that turn.
- **Elemental Burst** (L6+, Action, 2 Focus) when an aim within 120 ft catches two or more
  enemies; element = least resisted. The Monk then closes in (no Dash) and Flurries if in reach.
  Elemental Attunement stays in the 5b buff phase, which spends a turn, so the Burst comes on later
  turns. *Silent:* no Elemental Strikes push/pull.
- The determinism golden did not change.

Not checked against the 2024 PHB (not in the SRD), left as is: Shadow Step's 30 ft range and
unchecked destination light; Elemental Burst's damage (Martial Arts die count × d8) and its sparing
of allies; Elemental Attunement as a Magic action; a standalone Hand of Healing as a Bonus Action.
Found along the way: Hamstring Blow and the Slow mastery reduce only the engine's movement budget,
not the agent's own (`initMovement`), so automated creatures ignore them; the GUI's Martial Arts
bonus strike also offers Open Hand Technique (RAW: Flurry strikes only).

**5c.3, first half, as built (2026-12-15, 332/0).** In `gui/combat_npc_riders.cpp`; tests in
`tests/test_npc_riders.py` (+10). Two new hooks in `runNpcTurn`: `npcTurnStartFeatures` on a fresh
turn **before** `npcDecide` (so the decision sees where the creature landed; not for a configured
No-op), and `npcSpareBonusAction` when the turn completes with its Bonus Action unspent (before the
Primal Companion command).
- **Haste's extra action:** `CombatEngine::useHasteAction`, bound as `use_haste_action`; the GUI's
  Haste Action button now calls it. In the weapon executor, when the Attack action runs out: one more
  weapon attack, before Action Surge (the EK order). Any hasted automated creature takes it.
- **War Priest (C13):** `canWarPriest` / `useWarPriest` (bound `can_war_priest` / `use_war_priest`):
  one bonus weapon attack, spending the Bonus Action and a use only on a valid attack. Automation: the
  best melee weapon at the weakest enemy in reach. The GUI's own War Priest button flow is unchanged
  (its gate tracks the GUI's `bonus_used`, which the engine's Bonus Action flag doesn't mirror).
- **Healing Light:** the most-wounded creature on its side within 60 ft and in sight (itself
  included; a downed one counts) below half HP, with as many dice as one use allows (CHA mod, min 1).
- **Bardic Inspiration:** Dance, Valor, Lore and a Bard with no College; Glamour keeps its uses for
  Mantle of Inspiration. *Silent:* an ally within 60 ft in sight holding no die, one beside an enemy
  first, then the nearest. **The holder spends it:** the engine had no automated spender, so an
  automated holder now rolls its die on a missed attack roll the die can still turn (`npcAfterSwing`,
  after Precision Attack); a miss lifted to the AC becomes a hit (`landMissedAttack`, now shared with
  Precision Attack). Saves don't use it.
- **Psychic Blades (Soulknife):** the second blade (the off-hand d4 blade) as a Bonus Action attack,
  at the weakest enemy in reach or within 60 ft, only when the turn left the Bonus Action unspent (so
  Cunning Action Hide / Disengage, which the script puts first, still come first).
- **Steps of the Fey:** with an enemy adjacent, Misty Step to the cell within 30 ft it can see that
  lies farthest from the nearest enemy (at least 10 ft away; ties: the shorter step). *Silent:*
  Refreshing Step below level 6, Dreadful Step from 6.
- The determinism golden did not change.

**5c.3, second half, as built (2026-12-15, 332/0).** In `gui/combat_npc_riders.cpp`; tests in
`tests/test_npc_riders.py` (+9). `npcTurnStartFeatures` now runs the Bonus Action features in order
(Steps of the Fey, Wild Shape, Invoke Duplicity, Mantle of Inspiration; at most one, since each needs
the Bonus Action), then the Action features (Preserve Life, Bastion of Law). An Action feature ends the
turn there: the creature doesn't move, its spare Bonus Action still goes, and the decision carries the
feature's name as `macro_text` (trace / Playback HUD).
- **Moon Wild Shape:** a Bonus Action when an enemy is in play and it isn't in a form; again once the
  form's Temporary HP are gone (2024: using Wild Shape again ends the old form). *Silent:* the beast in
  `beast_forms.json` with the most HP, then AC, within Circle Forms' CR (druid level ÷ 3, rounded
  down; no fly speed below level 8); its first attack is the form's weapon. **RAW gate added:** a
  creature in Wild Shape proper (not Shapechange or another shape spell) can't cast spells until Druid
  level 18 (`rules::wildShapeBarsSpells`, in `castableSpellIndices` and `npcIsCaster`), so the form
  fights as a beast. This also empties a GUI player's castable list while shaped.
- **Invoke Duplicity (C13):** creation is now in the engine, `CombatEngine::invokeDuplicity`
  (bound `invoke_duplicity(bm, cleric, cells)`), mirroring the GUI's spawn: one illusion (four from
  level 17), free cells within 30 ft in sight, Channel Divinity + Bonus Action spent only when one lands,
  the cleric's old illusions end first; 10 rounds on the fixed-duration summon timer (RAW 1 minute).
  The GUI's own button flow is unchanged. Automation: turn start, no illusion standing, beside the enemy
  nearest the cleric on the free cell nearest the cleric. Spare Bonus Action (*silent*): when the cleric
  stands beside an enemy the illusion isn't beside, move it there to flank. **RAW gates added:** the
  illusion is intangible (`npcAttackable` skips it), takes no turn of its own, and fades on its turn
  once its cleric is down or Incapacitated; the arena doesn't count it as standing or in side HP.
- **Mantle of Inspiration:** once a combat (`conditions.mantle_inspiration_used_this_combat`, reset
  with the other per-combat markers), at the first turn with an ally in range. *Silent:* up to CHA mod
  allies within 60 ft in sight, those beside an enemy first, then the nearest. The recipients'
  reaction move isn't taken.
- **Mantle of Majesty:** from level 6, after the Mantle of Inspiration turn, opened when not
  concentrating, then a free Command (no slot) as the spare Bonus Action each turn, so Level 4's
  Healing Word comes first. *Silent:* Halt, at the enemy with the most HP within 60 ft in sight that
  can still act. Cast with `resolveCast` (reaction windows resolved inline).
- **Preserve Life:** the Action, when two or more allies (itself not counted) within its 30 ft are
  below half HP and can be healed; the pool goes to the lowest HP fraction first, itself included.
- **Bastion of Law** (*silent* on when): in place of the cantrip, i.e. while its concentration spell
  runs and Aid isn't due (two or more allies hurt with Aid castable). An ally within 30 ft in sight,
  beside an enemy, with no ward, the lowest HP fraction first; all its Sorcery Points up to 5 (5c.6's
  Metamagic will compete for them).
- **War Magic:** the Attack action's first swing becomes a cantrip at the same target (once a turn).
  *Silent:* the most damage dice, skipping a ranged spell attack while an enemy is adjacent, so
  Shocking Grasp in melee and Fire Bolt at range.
- **Engine bug fixed:** `beginTurn` dropped Mantle of Majesty's (and Unbreakable Majesty's)
  concentration at the Bard's next turn start for having no condition-target, as Hunter's Mark had.
- The determinism golden did not change.

Found along the way, not changed: the Duplicity illusion can still be caught in area spells and
targeted by a GUI player (only automated attackers skip it).

**5c.4 as built (2026-12-15, 332/0).** Tests in `tests/test_npc_riders.py` (+5).
- **Protective Field** (engine, 2024 RAW): a new OnHit window in the attack flow, after Sentinel at
  Death's Door and before the damage lands (`canProtectiveField` / `applyProtectiveFieldToHit`,
  `protectiveFieldReactors`; the suspendable cursor in `advanceAttack` and `maybeProtectiveFieldInline`
  for a decider). The Psi Warrior may shield itself or an ally it sees within 30 ft; never an enemy.
  Cut = one Psionic Energy die + INT mod, at least 1, taken off the hit before it lands, so it can
  now keep a creature up (the old heal-back couldn't). The GUI's post-hit prompt is gone (the engine
  window replaces it; `apply_protective_field`, the old heal-back, stays bound). Automation: the arena
  takes it whenever offered (Level 4's rule). Bound `can_protective_field`.
- **Beguiling Twist:** already automated before 5c (the audit missed it). `charmFearSaveSucceeded`
  applies it inline for an automated Fey Wanderer (Frightened, on its chosen enemy) and queues it for
  a human; covered by `test_ranger_subclasses.py`. No change.
- **Portent:** at the start of every cast (`beginCast` / `resolveCast`), an automated Diviner casting a
  save spell that imposes a condition on a failed save arms its lowest Portent die
  (`npcArmPortent`) on the enemy target it can see with the best save that the die still makes fail
  (Single/Multiple targets, or the area's catchment). Once a turn (`portent_turn_used_`). `d20TestFor`
  consumes it on that creature's next d20 Test; if the cast ends without one (countered, auto-fail),
  the die goes back (`portentDisarm`). The dice are rolled on first need, since nothing rolls them at
  combat start. *Silent:* no Portent on its own or allies' rolls, nor on enemies' attack rolls.
- The determinism golden did not change.

Found along the way, not changed: Protective Field covers weapon attacks only (not spell or other
damage); a pending GUI Portent (`use_portent_die`) is still consumed by the next die of any size.

**5c.5 as built (2026-12-15, 332/0).** C15's three features. Tests in `tests/test_npc_riders.py`.
- **Sculpt Spells** (user, 2026-12-15): the audit was wrong, the engine had it as the Evoker
  safe-target list (safe = unaffected, the same outcome as RAW's auto-success plus no damage on a
  success). The list stays the generic DM tool; `sculptSpellsPicks` adds, per cast, an Evoker L6+'s
  visible allies in an Evocation area's footprint (never itself), up to 1 + the spell's level, for
  human and automated Evokers. `npcAreaNetEnemies` counts safe-listed and sculpted creatures as spared.
  Bound `sculpt_spells_picks`.
- **Projected Ward** (spell damage included, user): `canProjectedWard` (Abjurer L6+, ward > 0, reaction,
  an ally it sees within 30 ft, never itself or an enemy). Weapon attacks: an OnHit window after
  Protective Field (`pw_*` cursor; GUI label "Projected Ward"; the arena's `auto_reaction` takes it).
  Spell damage: `spellDamageWards` at the five spell damage sites, after Bastion of Law: the decider if
  installed, else an automated Abjurer always; a human Abjurer is not asked mid-spell. Bound
  `can_projected_ward`.
- **Call Lightning** (GUI + automation, user): `spells.json` 5-ft Sphere. The storm's slot level and
  cloud (the first bolt's point) live on `Conditions::call_lightning_*`; `SpellAction.rebolt` calls a
  bolt within 60 ft of the cloud: no slot, no Counterspell window, not the turn's leveled spell,
  concentration kept (also across turn starts). Bound `call_lightning_spell_idx`, `call_lightning_bolt`.
  GUI: "Call Lightning — call a bolt (no slot)" in the Action's cast menu. Automation
  (`npcTryCallLightningBolt`, in `npcTurnStartFeatures` ahead of Preserve Life): the cell catching the
  most enemies and no living ally, itself included; the bolt is the turn's Action and ends the turn.
  `npcCastableSpells` drops Call Lightning while its storm lasts. *Silent:* any caster concentrating on
  it bolts, not only the Sea Druid.
- The determinism golden did not change.

Found along the way, not changed: a bolt ends the caster's turn without moving (the Preserve Life
pattern); the cloud's centre is a simplification (RAW: any point within 120 ft above the caster).

**5c.6 as built (2026-12-15, 333/0).** C6 + C16. Tests in `tests/test_npc_metamagic.py` (new suite, 6).
- **C16, the ally rule:** `npcAreaExposedAllies` lists the living allies, the caster included, that a
  Harm area would catch and nothing spares (safe list, Sculpt Spells, `selective_targeting`, "other than
  you", an emanation's own cell). `npcAreaNetEnemies` now returns the enemies caught, or **0 (a veto)**
  when anyone is exposed and `npcCarefulCovers` says no: Careful known, a save spell, the Sorcery Point,
  and the exposed others within max(1, CHA mod) (the caster is free). Every area planner (AoE, control,
  the macro candidates and forced plans) goes through it. Non-Harm areas are not vetoed. Bound
  `npc_area_net_enemies`.
- **C6, Metamagic:** `npcPickMetamagic`, called by `beginCast` / `resolveCast` for an automated caster
  whose action names no option (a re-bolt is skipped). An area with an exposed ally gets Careful Spell
  with those allies as `careful_targets`, or no option at all (never Empowered onto a friend). Otherwise,
  on a leveled spell: Extended on concentration (duration ≥ 2 rounds), Empowered on a spell that rolls
  damage, else nothing. Careful also applies to a cantrip area, since the planner counted on it.
  Reactions (Shield, Counterspell) don't go through `beginCast` and take none.
- **Generated builds:** `metamagic_options` lead with Careful, then Empowered for the blasters
  (Draconic, Wild Magic) or Extended for the concentration casters (Aberrant, Clockwork), so the two
  known at L2 are the two each build uses; the third of the trio comes at L10.
- `test_ml_bc.py`'s fit test compared an epoch-1 checkpoint (kept by held-out top-1 on ~30 rows, one
  warmup step) with an untrained model, a coin flip that this step's data shift flipped (2.4138 vs
  2.4144). It now checks that the training loss falls over 4 epochs.
- The determinism golden did not change.

*Silent:* Careful's spare SP competes with Bastion of Law's ward (whichever comes first in the turn).

#### Amendment 2026-12-15: three gaps found starting 5c.7 (C17–C19, user)

| #   | Decision |
| --- | -------- |
| C17 | **Blast macro, Level 4 too.** Automated turns never cast single-target damage spells (Eldritch Blast, Guiding Bolt, Scorching Ray, Dissonant Whispers, Inflict Wounds, Sacred Flame); only War Magic does. A 13th macro kind, `Blast`: a Single / Multiple Harm spell that rolls damage, cantrips included, aimed at one enemy. Level 4 also uses it: a caster with one casts its best damage spell instead of a weapon attack. The determinism golden is regenerated if it changes (C11). |
| C18 | **Humanoid, engine RAW.** `Stats::is_humanoid` from the bestiary's `meta.type` and, for PCs, the species (Fey species are not). Spells limited to Humanoids (Hold Person) refuse other targets for everyone, GUI included. |
| C19 | **Upcast on the candidate.** `NpcMacroAction.slot_level` (0 = the lowest slot, as today). A leveled spell that gains targets or dice from a higher slot gets one more candidate at the highest slot left. The forced plan fills a Control spell's extra targets with the nearest valid enemies in range. |

**Sub-steps, amended:** 5c.7a engine (C17–C19) → 5c.7b script data + executor (C2, C8) → 5c.8
re-measure + close-out (C11, C12).

**5c.7a as built (2026-12-15, 333/0).** Tests in `tests/test_npc_macro_actions.py` (3 new).
- **C18:** a `CreatureType.Humanoid` bit (`CT_Humanoid`), set by `Stats::is_humanoid` (default true: PCs and
  old saves) unless the creature is Fey, so a Fairy PC is not one. The bestiary loader sets it from
  `meta.type` ("Humanoid (Bandit)" counts); summoned spirits, Primal Companions and fallback beast forms
  clear it. Saved and restored. The limit reuses the existing `affects_creature_types` path (Ravenloft
  M4/M8): `spells.json` gives Hold Person, Charm Person (both), Dominate Person and Calm Emotions
  `["Humanoid"]`, so `executeSpell` drops other direct targets for everyone. Bound `is_humanoid` and
  `Stats.creature_type_mask()`.
- **C19:** `NpcMacroAction.slot_level` (bound; `same_macro` compares it). Every AoE, Control, Heal,
  Support and Blast candidate of a slot-paying caster whose spell gains targets or dice
  (`targets_per_upcast_level` / `upcast_dice_bonus`) is followed by a twin at the highest slot left, when
  that is above the lowest. The executors spend it (`npcMacroCastSlot`). The forced plan fills a Multiple
  Control or Blast's extra targets with the nearest wanted enemies in range and sight (type-limited
  spells skip the wrong types); beams and rays all go to the target. Candidate legality checks the type
  limit too. `ml/features.py` adds an `upcast` candidate field (FEATURE_VERSION 3).
- **C17:** `NpcMacroKind.Blast` (13th, appended) and `NpcAutomationStrategy.PreferBlast` (10). A Blast spell:
  Single / Multiple Harm, cast as an Action, rolls damage, no weapon rider, not on the control list.
  Level 4: a Caster with nothing to heal, control, support or AoE resolves `PreferBlast` when
  `npcPlanBlastCast` has a plan, before the `PreferRange` weapon fallback. *Silent:* Level 4 only blasts
  with spells that spend no slot (cantrips; an NPC's spells; resource and item spells), so a PC keeps its
  slots for the script and Level 4's other planners; the target is the weakest enemy a blast reaches, else
  it approaches the nearest. The archetype models (Levels 5/6) are unchanged.
- The determinism golden did not change.

**5c.7b as built (2026-12-15, 333/0).** Tests in `tests/test_party_gen.py` (3 replace the signature test).
- **C2, data:** `pc_templates.json` gains a top-level `scripts` block, one line per subclass (48), keyed like
  `subclasses`, documented in `_scripts_doc`. A step names a `spell` and/or a macro `kind` (Attack = melee,
  Kite = ranged, Hide = ranged + Cunning Action Hide, Blast = "a damage cantrip"), with conditions `turn1`,
  `concentrating`, `min_enemies`, `adjacent_enemy`, `target_hp_below`, `target_down`, `min_hurt_allies`, plus
  `upcast: max` and `target` (self / strongest_ally / toughest / nearest). Only the macro choice is scripted;
  riders, bonus actions, reactions and the Action features stay the engine's (5c.1–5c.6). Signatures: Fiend
  drops Scorching Ray; the rest are unchanged (they decide what is prepared). `party_gen` puts the script
  on the record as `pc_script`.
- **C8, executor:** `arena.script_policy` replaces `signature_policy` (removed). Each turn the first step with
  a legal matching candidate whose conditions hold is taken; none → Level 4 through the macro path. A
  concentration spell is never picked while concentrating. Target, when the step names none: an area the
  most enemies caught (`npc_area_net_enemies`), a heal the lowest HP fraction, else Level 4's own target when
  it matches, else the nearest. `turn1` reads the fight's round. Outcomes record `pc_policy: level4+script`;
  every generated PC now runs at Level 5 (martial scripts are a single Attack / Kite / Hide step).
- *Silent:* Aberrant puts Arms of Hadar (2+ enemies) before Dissonant Whispers, or it would never fire while
  concentrating. Lore / Trickery / Arcane Trickster need no humanoid condition: Hold Person's candidates are
  illegal on other types (C18), so the step falls through to Hypnotic Pattern / Sleep.
- **Dead steps** (no macro kind offers the spell; a probe of 60 episodes never saw a candidate): War
  Cleric's **Spiritual Weapon**, Archfey's **Faerie Fire**. Both fall through to the next step.
- The determinism golden did not change.
- **Dead steps skipped** (user, 2026-12-15): no action type is added for Spiritual Weapon or Faerie Fire;
  the steps stay in the data and fall through.

**As built: 5c.8 — C11 / C12 re-measures (2026-12-15).** Same recipe as 5b.4: arena, seed 1, train
split, 16 jobs, default pool (80 / 20); outcome JSONL in `ml_runs/5c8/` (gitignored). Draws are
outcomes with `winner: null`.
- **Parity** (300 episodes each, same scenarios + seeds): `level4` NPCs win **21.0%** (PCs 75.0%,
  draws 4.0%), `l4-macro` **18.3%** (78.0 / 3.7), and **285/300** paired fights end the same (was
  283/300). `random-macro` wins 2.3%. The macro path still reproduces Level 4 with C3–C7 and the Blast kind.
- **First look** (400 episodes, Level 4 mobs, default pool): PCs **75.8%**, NPCs **20.5%**, draws
  **3.8%** (5b.4: 58.2 / 30.8 / 11.0). Generated parties alone (scripted, `level4+script`): PCs 76.1%,
  NPCs 19.6%, draws 4.3%. By difficulty, NPCs win 9.8% at Low, 18.7% at Moderate, 31.2% at High (was
  10.7 / 36.7 / 40.6).
- **Tracked party only** (400 episodes, unscripted `level4`): PCs 74.5%, NPCs 24.0%, draws 1.5% (was
  70.2 / 28.0 / 1.8). By difficulty, NPCs win 6.2% at Low, 23.9% at Moderate, 40.6% at High.
- **Reading.** Turn scripts made generated PCs much stronger: NPC wins on the default pool fell from 31%
  to about 20%, and draws at the round cap nearly vanished (spells now end fights). The unscripted
  tracked party moved only a little (riders, Blast). NPC wins, Step 6/7's training signal, are now about
  a fifth of fights. If that proves too thin, the Step 3b lever (harder XP budgets) is the knob.
- **C11:** the determinism golden did not change in 5c; no regeneration. **Step 5c is complete.**

Next: Step 5d (encounter records), then Step 6 training / gate.

### Step 5d — Encounter records (E1–E19 FROZEN 2026-12-15)

Why: arena outcomes today are one JSONL line per episode (winner, reason, rounds, standing, HP
fraction), BC records its own npz shards in a separate loop, and dice exist only as combat-log
text. 5d gives every combat one structured record, rich enough to replay each turn as text with
its dice, from which statistics and Step 6's training targets are both read.

**Decisions (agreed with the user 2026-12-15; FROZEN 2026-12-15):**

- **E1 — Unit and batch.** The recorded unit is one **encounter** (one combat). A **batch** is
  many encounters run under one config (scenario generator settings, policies, seeds), plus a
  manifest. A batch may hold several **arms** (e.g. `level4` vs `bc`) on the same scenario seeds;
  `encounters.arm` makes a paired comparison a group-by inside one batch.
- **E2 — Source.** A C++ recorder inside the engine, fed at the dice chokepoints (`d20TestFor`,
  `d20Test`, `rollAdvantage`/`rollDisadvantage`, `rollToHit`, `rollSpellAttack`, `rollSpellSave`,
  `rollFixedDcSave`, `rollDamage`/`rollDamageDice`/`rollSpellTypeDamage`, `rollDeathSave`,
  initiative, …). The combat log is not parsed.
- **E3 — Hierarchy.** encounter → round → turn → **segment** (Move, Action, Bonus Action,
  Reaction, Free, Legendary) → **resolutions** (an attack roll, each target's save, damage,
  healing, a condition applied/ended). A reaction is a segment by the reactor, nested in the turn
  that triggered it.
- **E4 — Roll contents.** d20 tests: kind (attack / save / check / death save / initiative /
  concentration), roller, **every d20 face** (both under adv/dis), the named sources of advantage
  and disadvantage, the **named modifier list** (ability, proficiency, item, Bless/Bane, cover,
  Bardic Inspiration, …), total, target number (AC / DC), result incl. crit / natural 1, and any
  reroll or replacement (Lucky, Portent, Halfling Luck, Silvery Barbs) with who made it. Damage:
  dice expression, each face, flat bonuses, type, crit doubling, resistance / vulnerability /
  immunity applied, temp HP absorbed, HP before and after.
- **E5 — Movement.** A Move segment holds start cell, end cell, full path, mode (walk / fly /
  teleport), feet spent, and any opportunity attacks it provoked. Forced movement (Push, Topple,
  Thunderwave) is an **effect** on the target, not a segment.
- **E6 — Decisions.** For automated turns, the turn carries the decision context: macro chosen,
  the legal candidates, Level 4's pick (the BC label, incl. Defer). Feature tensors go in a
  separate table keyed by (encounter, turn), tagged with `FEATURE_VERSION`; a version change means
  re-recording, as today.
- **E7 — Storage.** **Parquet is canonical** (columnar, typed, compressed: several times smaller
  than JSON at arena volume, ~86k encounters/hour). Nothing human-readable is stored; text and
  nested JSON are rendered on demand (E16).
- **E8 — Tables.** `encounters` (config, seed, arm, split, map, winner, reason, rounds, HP left per
  side), `creatures` (per-encounter roster: name, side, class/subclass/level or CR, archetype,
  role, party template, start cell, max HP), `turns`, `segments` (kind, actor, action, spell, slot
  level, targets, path), `rolls`, `modifiers` (one row per named modifier), `damage`, `effects`
  (conditions, healing, forced movement, concentration, death), `decisions`, `features` (own table,
  so analysis never loads tensors). Keys: `encounter_id`, `turn`, `segment`, `roll`.
- **E9 — Layout.** `experiments/<batch>/manifest.json` + one folder per table, one
  `part-NNN.parquet` per worker, read back as one pyarrow dataset. `encounter_id` =
  `<batch>:<index>`. `experiments/` is gitignored.
- **E10 — Provenance.** The manifest holds git SHA + dirty flag, the `.so` hash, hashes of the
  data JSONs (spells, bestiary, `pc_templates.json`, …), `FEATURE_VERSION`, `RECORD_VERSION`, the
  full CLI args and seeds. Readers warn when mixing batches whose SHA or data hashes differ.
- **E11 — Schema version.** `RECORD_VERSION` in the manifest; readers refuse to merge batches
  with different versions (and different `FEATURE_VERSION`s, for `features`).
- **E12 — Completeness is enforced.** The dice helpers count every die rolled with no record
  attached during a recorded encounter; a test asserts the count is zero across a spread of arena
  encounters, so a new feature cannot roll dice off the record.
- **E13 — Zero cost when off.** Recording is opt-in in the arena (`--record`) and always on in the
  GUI. On or off, the RNG stream is identical: **the determinism golden does not change.** The
  arena slowdown with recording on is measured and reported (≈30% is acceptable).
- **E14 — GUI encounters.** A GUI fight writes a one-encounter batch into the current run's save
  directory, `encounter_id` = timestamp + dungeon + map, so a later tool can collect live
  encounters across runs (and Step 10 can use them).
- **E15 — Human turns.** Recorded by the same recorder, marked `driver: human`, with no decision
  context.
- **E16 — Printer.** `tools/print_encounter.py` reads the Parquet tables and prints one encounter
  as one line per turn, or as nested JSON (`--json`). Shorthand:
  - `Karlach: Move (3,4)→(5,6); Bonus Action: Rage; Action: Greataxe on Zombie [d20(14)+7 = 21 vs AC 8 → hit; 1d12(6)+3+2 = 11 slashing]`
  - adv / dis, kept face starred: `adv(14*,7)+5 = 19 vs AC 15 → hit`, `dis(14,7*)+5 = 12`
  - save: `Zombie DEX save d20(9)+1 = 10 vs DC 14 → fail`
  - damage: `2d6(3,5)+3 = 11 slashing`; crit `crit 4d6(3,5,1,6)+3 = 18`; `→ 9 (resist)`
  - a changed d20: `d20(4→17 Portent)`
  - `--verbose` names the modifiers: `+5[STR 3, prof 2] +1d4(3)[Bless]`
- **E17 — Playback traces stay separate.** `sim_trace` JSONL is unchanged (it carries display
  snapshots and visual events); each trace gains the `encounter_id` so the two can be joined.
  Merging them is a later, separate decision.
- **E18 — BC reads the encounter record.** `gui/ml/dataset.py`'s own npz recording loop is
  removed; Step 6 reads `decisions` + `features` from a batch recorded with the NPCs on `l4-macro`.
  The gate and PPO eval use the same reader. One writer, one reader; the model and gate are
  unchanged.
- **E19 — Analysis is out of scope.** Statistics and plots are a separate plan: a **matplotlib
  reader GUI** over these tables. (pandas 2.2.3, pyarrow 18.1.0 and matplotlib 3.9.2 were added to
  the Dockerfile's ML layer 2026-12-15; the user rebuilds the image.)

**Sub-steps** (each: test → commit on request → handoff):
- **5d.1** — C++ recorder: segment/resolution/roll/damage/effect structs, hooks at the dice
  chokepoints and the turn/segment boundaries, bindings to drain it; E12 completeness counter +
  test; golden unchanged.
- **5d.2** — Parquet writer + manifest (E8–E11), arena `--record` and arms (E1, E13), throughput
  measured.
- **5d.3** — GUI recording into the run directory (E14, E15); `encounter_id` in traces (E17).
- **5d.4** — `tools/print_encounter.py` (E16).
- **5d.5** — BC on the encounter record (E18): `dataset.py` becomes a reader, the npz loop goes,
  `tests/test_ml_bc.py` moves over.

Anything found during 5d.1–5d.5 comes back to the user as an amendment (E20+), not a silent change.

**5d.1 as built (2026-12-15, 334/0, uncommitted):**
- `gui/encounter_record.hpp`: `EncounterRecorder` (turns, segments, rolls, modifiers, replacements,
  damage, effects) held as a `shared_ptr` in `CombatContext::rec_`; off by default, not serialized
  (a snapshot restore keeps the live one). RAII `RecRollScope` / `RecSegmentScope` / `RecActScope`.
- **Dice feed:** `rules::roll` (the only RNG draw) reports every face; `std::source_location` is
  threaded through `roll` / `rollAdvantage` / `rollDisadvantage` / `d20Test(For)` / `saveModFor`
  so an orphan names its caller. A face lands on the innermost open roll; none open = orphan.
- **Typed rolls** at the chokepoints (`rollToHit`, `rollDamage`, `rollSpellAttack`, `rollSpellSave`,
  `rollFixedDcSave`, both concentration saves, initiative, death saves, `beginCheck`/`endCheck`,
  `rollDamageDice`/`rollSpellTypeDamage` under an act) and ~120 feature sites. Kinds: attack, save,
  check, death_save, initiative, concentration, damage, healing, other, choice (an NPC's random
  pick, e.g. a Brutal Strike effect). A scope that closes with nothing in it is dropped, so a
  feature's entry scope costs nothing when its guard returns early.
- **HP / death** are observed at `BattleMap::setAgentStats` / `setAgentConditions`
  (`setRecordObserver`): every HP or temp-HP change becomes a damage row (claimed by the damage roll
  that caused it, or an area's one shared roll) or a healing / temp_hp effect; `down`, `death`,
  `condition_on/off` (ConditionTracker), `concentration_end`, `teleport` are effects.
- **Segments:** top-level segments are sticky (open until the next begins or the turn ends, so a
  flow that parks and resumes stays inside): Free "Start of turn" / "End of turn", Move (path,
  mode, feet from the budget spent), Action / Bonus Action (attacks by slot, casts by casting time;
  consecutive ones of one actor merge, so a Multiattack is one Action). Reaction segments nest
  under what triggered them, opened by the five reaction-window appliers and reaction casts.
- **Named pieces (E4):** weapon attack (ability, proficiency, Archery, attack bonus, weapon, Sacred
  Weapon, Bless, Bane, Blade Ward, Exhaustion, Bardic), spell attack, every `saveModFor` save
  (ability, proficiency, Bless, Bane, aura, items), Indomitable Might, initiative; advantage /
  disadvantage sources named at weapon attacks (51), spell attacks (14), spell saves (13),
  initiative, death and concentration saves, plus "held" grants. Replacements: Portent (both),
  Halfling Luck, Trance of Order, Seeking Spell, Legendary Resistance, automatic failure.
- **Bindings:** `record_start(bm)`, `record_stop(bm)`, `recording`, `record_round(n)`,
  `encounter_record()` (`{table: {column: list}}`, ready for `pyarrow.Table.from_pydict`),
  `record_completeness()` (dice, orphans by site, unsegmented).
- **Test** `tests/test_encounter_record.py`: zero orphans and zero unsegmented over 60 arena
  encounters (~11.6k dice); a recorded episode's outcome equals the unrecorded one; recording off
  leaves nothing; one scripted attack end to end; record consistency (every die in exactly one roll,
  d20 total = kept + named modifiers, damage rows reconcile with HP, ids/parents valid). Off-suite
  sweep: 2,000 encounters, 471k dice, 0 orphans, 0 consistency failures. Recording overhead in
  memory ≈ 0% (Parquet cost is 5d.2's measurement). Determinism golden unchanged.
- **Partial, for later sub-steps:** ability checks record the d20(s), roller and result, not the
  total or modifiers (a contest's defender d20 sits in the same roll); 9 long-tail saves written
  `roll(20, saveModFor(…))` record total and modifiers but not the DC/result; named adv/dis sources
  are not given at the per-condition repeat saves and feature saves (net adv only); NPC reactions
  taken inline (`maybe…Inline`) sit in the triggering segment, not a Reaction segment of their own;
  Dash/Dodge/Disengage open no segment (no dice); decisions (E6) are not captured yet; Python-side
  rolls (`main.py`, `app_spells.py`) are not scoped (5d.3, GUI).
- **Found along the way (not changed; E20+ candidates):** (1) the automated Diviner's Portent planner
  (`npcArmPortent`) estimates saves through `saveModFor`, which rolls a target's Bless/Bane d4 from
  the game RNG during planning (recorded as `other` "Portent estimate"); (2) death saves add the CON
  modifier (`rollDeathSave` and `beginTurn`), but a Death Saving Throw has no ability modifier.
  Both are listed in `plans/OPEN_ITEMS.md` §5, Outstanding bugs.

**5d.2 as built (2026-12-15, 335/0, uncommitted):**
- `gui/encounter_store.py`: fixed pyarrow schemas for every table (`RECORD_VERSION = 1`);
  `encounter_tables()` turns one encounter into Arrow tables; `BatchWriter` writes
  `<batch>/<table>/part-NNN.parquet` (zstd, a row group every 64 encounters); `write_manifest`
  (E10: git SHA + dirty flag, the `.so` hash, the hash of every `gui/*.json`, `FEATURE_VERSION`,
  `RECORD_VERSION`, argv, config, arms, run summary); `open_batches()` reads one or more batches
  as pyarrow datasets, refuses mixed `RECORD_VERSION`s (and `FEATURE_VERSION`s with
  `features=True`), and warns when SHA, `.so` or data hashes differ or a tree was dirty (E11).
- **Tables written:** `encounters`, `creatures`, `turns`, `segments`, `rolls`, `modifiers`,
  `replacements`, `damage`, `effects`, `decisions`. `decisions` holds one row per automated
  turn (level, archetype, rung, strategy, the macro taken, buffs), from `last_npc_decision`.
  **Not yet written:** `features`, and the decision's legal candidates + Level 4 label (E6).
  Both go to 5d.5, where BC moves onto the record and `features.py` produces them.
- **Arena:** `run_episode(..., record=True)` starts the recorder after the agents load, sets the
  round (`record_round`) at the start and on each round tick, and leaves `{record, completeness,
  creatures, decisions}` on `Arena.last_record`. CLI: `--record BATCH` (a bare name goes under
  `experiments/`, now gitignored; it refuses a batch that already exists) and `--arm
  NAME[=POLICY[:MODEL]]` (repeatable). Every arm plays scenario k with combat seed k (E1), and
  `encounter_id` = `<batch>:<k·arms + arm>`. Workers build the Arrow tables, and the parent
  writes one part per worker. Scenario meta gains `mob_cr` / `mob_role` (not part of the
  scenario hash, so splits are unchanged).
- **Test** `tests/test_encounter_store.py`: a recorded episode is the same fight, with zero
  orphans; the recorder's turns equal the arena's turn ordinals (decision rows line up); a
  two-arm batch on 1 and on 2 workers gives identical records, paired arms, and every roll and
  turn on disk; the manifest carries its provenance; mixed record versions are refused and a
  different SHA warns. Determinism golden unchanged.
- **Throughput (E13)**, 3000 episodes × 16 jobs, two runs each: off 393k / 389k
  encounters/hour, on 362k / 364k (**≈ 8% slower**). One core, 300 episodes: fight loop ≈ 10%
  slower, end to end ≈ 1–2% (board loading is ~80% of an episode). Disk ≈ **4 KB per
  encounter** (12 MB for 3000), so ~1.5 GB for an hour at 16 jobs.

**5d.3 as built (2026-12-15, 336/0, uncommitted):**
- `gui/gui_record.py`: the GUI's recorder lifecycle. `start` runs in `begin_combat` **before**
  initiative is rolled (so initiative is on the record; `abandon` if nobody rolls), `on_round`
  at the round tick, `note_decision` after each automated step of an NPC turn (the decision row
  keyed by the recorder's open turn, new binding `record_turn`; a resume's re-report replaces
  it, as in the arena), `finish` in `end_combat` (reason `end`, or `discarded` for Reset).
- **Where (E14):** a campaign dungeon writes `runs/<run>/records/<batch>/` (the run's own
  folder, beside `saves/`, not inside it); a board outside a campaign writes
  `experiments/from_gui/<batch>/`. `<batch>` = `<YYYYmmdd-HHMMSS.mmm>_<dungeon>_<map>` (`board` when
  there is no dungeon) and `encounter_id` = `<batch>:0`, the arena's form. One-encounter
  batch: the same tables, manifest (provenance + outcome + completeness) and reader.
- **Restores:** loading a save into a running fight (`load_combat_state`), or any map reload
  (`load_map_png`), first writes the open record as `superseded`; the restored fight starts a
  fresh record marked `resumed` (its first turn may be part-played). A fight cut by quitting
  the app is not written; its relaunch records the rest as a resumed fight.
- **Tracker mode** is not recorded (the dice are at the table; the engine rolls nothing).
- **Schema:** `RECORD_VERSION` 2: `encounters` gains `source` (`arena` / `gui`), `dungeon`,
  `run`, `resumed`. Arena-only columns are null for GUI rows; `npc_policy` gui, `pc_mode` Human.
  `decision_row` / `creature_rows` / `side_hp_frac` moved into `encounter_store` (arena aliases).
- **E15:** human turns are the recorder's default driver; automated turns are `npc` with a
  decision row. **E17:** the GUI's `sim_trace.jsonl` header and the arena's trace header carry
  `encounter_id` (arena: when the episode is recorded).
- **Python-side dice:** Second Wind, Tireless and Planar Binding now open their own segment
  and roll record (bindings `record_segment`, `record_open_roll`, `record_close_roll`), so the
  three `combat.roll` sites outside the engine leave no orphans. The Green Slaad Chaos Staff
  rider's `random.randint(1, 4)` is not engine RNG and stays off the record (moving it to the
  engine RNG would change GUI replays).
- **Tests:** `tests/test_gui_record.py` (a real App fight: batch reads back, initiative on the
  record, zero orphans, npc vs human drivers + decision rows, roster, trace ↔ record id; Second
  Wind's roll in its Bonus Action segment; load → superseded + resumed; tracker mode off). The
  runner sets `RPG_RECORD_ROOT` to a scratch folder so suites' fights don't write batches.
  Determinism golden unchanged.

**5d.4 as built (2026-12-15, 337/0, uncommitted):**
- `tools/print_encounter.py BATCH [-e INDEX|ID] [--list] [--verbose] [--json]`: a bare batch
  name is looked up under `experiments/`, else a path (a GUI fight's `runs/<run>/records/<batch>`).
  Text: a header (id, map, arm, seed, winner), the roster, the initiative order, then `── Round n`
  and one line per turn, `Actor: Segment; Segment; …`. Empty start / end of turn segments are
  skipped. A Move shows its first→last cell (mode if not walk; feet under `--verbose`).
  Reactions sit in brackets inside the segment that triggered them, as `Reaction by X: …`.
- The E16 shorthand as written: attack `Greataxe on Zombie [d20(14)+7 = 21 vs AC 8 → hit;
  1d12(6)+3+2 = 11 slashing]`; `adv(14*,7)` / `dis(14,7*)`; `d20(4→17 Portent by X)`; saves
  `Zombie DEX save (Spell) d20(9)+1 = 10 vs DC 14 → fail`; `crit 4d6(…)+3 = 18`; resistance
  `2d6(3,5)+3 = 11 → 5 (resist) fire`; `--verbose` names modifiers, `+5[STR 3, prof 2]
  +1d4(3)[Bless]`, and appends the NPC's decision `«L5 Blaster/TreeTop: Blast: … »`.
- *Silent:* HP changes print after the roll that claimed them, as `(Zombie 22→11)`; ones no
  roll claims print in their segment. A segment's spell name is not repeated on its rolls;
  a weapon's name stays on each attack. Damage the named modifiers do not account for prints as
  an unnamed `+N`. Results: `crit` for a critical hit, `(nat 1)` on a natural 1.
- `--json`: `{encounter, creatures, before_turns, rounds: [{round, turns: [{…, actor_name,
  decision, segments: [{…, rolls: [{…, modifiers, replacements, hp, rolls}], hp, effects,
  reactions}]}]}]}`, where `before_turns` holds the initiative rolls.
- **Test** `tests/test_print_encounter.py`: a 3-encounter arena batch prints one line per turn
  under one header per round, each line starting with its actor; every HP change appears; the
  JSON holds every roll, damage row and effect exactly once. Hand-built rows check each E16 form.
- **What the printer shows of the record (not changed; E20+ candidates):** (1) a crit's damage
  sometimes comes as two damage rolls with the same label, the second with `target` −1, and a
  rider such as Divine Fury is a top-level roll rather than a child of the attack, so the HP change
  prints after the rider; (2) some long-tail saves have no DC or result (the 5d.1 partial list);
  (3) healing rolls carry no modifiers, so `Healing Word 2d4(4,4) = 8 healing` is followed by
  `+13 HP`.

**5d.5 as built (2026-12-15, 337/0, uncommitted):**
- **Writer:** a recorded arm on `l4-macro` runs `arena.l4_label_policy`: `l4_macro_policy` that also
  keeps each decision as a `features` row (`featurize`'s arrays flattened, `label` = Level 4's
  candidate or -1 Defer, `want_kind`, `actor`, `archetype`). The engine is asked exactly what
  `l4-macro` asks it, so the fight is unchanged (tested). A decision with no legal candidate is not
  kept, as before. Rows are keyed by (encounter_id, turn, **call**): a turn that parks and resumes
  could ask twice (0 of 5,338 decisions in a 300-episode check; the column stays).
- **Schema:** `RECORD_VERSION` 3, the `features` table (`encounter_store.SCHEMAS`), written for
  every encounter (empty for other arms and GUI fights). Candidates and the label live there, not
  on `decisions`; Parquet column projection reads `label` / `legal` without the tensors.
- **Reader:** `ml/dataset.py` is now `Decisions(batches)` (one or more batch dirs or bare names),
  the old `Shards` interface (same arrays + `encounter_id`, `turn`, `call`, `want_kind`,
  `summary()`), heldout from `encounters.split`; refuses a batch whose manifest `FEATURE_VERSION`
  isn't the current one. `dataset.record()` / the CLI run `arena.py run --split any --npc-policy
  l4-macro --record …`, the same scenarios and seeds the npz loop used. The npz loop is gone.
  `train.py --data` and `gate.py --data` take batches (repeatable). `print_encounter` skips
  `features`.
- **Not moved (E20 candidate):** the gate's paired win rate and PPO's held-out eval still compare
  arena outcomes in memory, not a recorded two-arm batch; E18 is met for the agreement check only.
- 300 episodes: 5,338 decisions, Defer 7.2% (AoE Blaster 174, Attack Melee 88, Kite Ranged 84, …).
- **Test** `tests/test_ml_bc.py` moved over: labels legal or Defer, splits per encounter; the
  batch reads back the decisions the same episodes make unrecorded; recording labels leaves the
  fight unchanged and rows sit on the NPC's turns; another `FEATURE_VERSION` is refused. Golden
  unchanged. **Step 5d is complete.**

**E20 — A weapon hit's damage is whole on the record (amendment, agreed 2026-12-15).** Found
checking a print-out: a Greataxe hit printed 13 while the Succubus lost 16. The engine's damage
was right; the record left out flat pieces folded into the hit (Great Weapon Master +PB, Divine
Fury's +½ Barbarian level, …), printed Savage Attacker's reroll as a second unlabelled weapon roll,
and gave the whole HP change to whichever rider rolled last, outside the attack's brackets. E20:
every piece of a hit's damage is a named modifier on its weapon damage roll or a rider roll under
its attack roll, and a test requires the record to account for every hit (as E12 does for dice).
Record-only: no die changes, golden unchanged.

**E20 as built (2026-12-15, 337/0):**
- `EncounterRecorder`: `RecHitScope` around `applyAttackResult` (the hit's attack roll, weapon
  damage roll, target); damage rolls opened inside it become children of the attack and default
  to its target. `hitFlat(name, v)` adds a flat piece to the weapon roll; `replaceHitDamage` voids
  what a full re-roll replaces; `reconcileHit` at the hit's one HP application books any
  difference as an `unrecorded` modifier and counts it (`record_completeness()` gains
  `unrecorded_damage` / `unrecorded_sites`). `AttackResult` carries `rec_attack_roll` /
  `rec_damage_roll` (not serialized).
- Named now: Savage Attacker (the reroll is labelled, `result` kept / not kept; a kept one's gain
  goes on the weapon roll), Great Weapon Master, Great Weapon Fighting (per die), Dueling, Thrown
  Weapon Fighting, Overwhelming Strike, Celestial Revelation, Heavy Armor Master, Piercer's reroll
  (its change), Divine Fury's flat part, and the reaction reductions (Uncanny Dodge, Parry,
  Deflect Attacks/Energy, Sentinel at Death's Door, Beguiling Defenses, Superior Hunter's Defense,
  Protective Field, Projected Ward, Stone's Endurance, Absorb Elements). Rider rolls that scale by
  the target's multiplier (Hunter's Mark incl. splash and Bestial Fury, weapon riders, Dreadful
  Strikes, Pull of Death, Surprise Attack) record the scaled total.
- A hit a reaction turns into a miss marks its weapon roll `void`; Graze is a roll of its own.
  Sentinel's and the auto-crit's re-rolls replace the weapon roll (old one `void`); a promoted
  miss (Unerring Strike, Peerless Aim, auto-hit, a failed bite save) points at its new roll.
- Printer: a damage roll's `(void)`, `(kept)`, `(not kept)`; riders now print inside the attack's
  brackets, the HP change after the last of them.
- Probe: 0 unrecorded hits over 1,600 arena encounters on three seeds (was ~2,000 per 400).
  `tests/test_encounter_record.py` asserts none over its 60-encounter spread.
- Found (not changed; `plans/OPEN_ITEMS.md` §5): the automatic crit on a Paralyzed/Unconscious
  target drops the riders already folded in; Graze after an undone hit leaves the undone damage
  in `r.total_damage` (concentration DC, damage-taken triggers).

### Step 6 — Imitation baseline (behavior cloning of Level 4)
- `gui/ml/` (new): the dataset writer, an entity transformer (about 4 layers, d=128,
  archetype token, masked softmax over macro-actions), and the training loop.
- Labels: the macro-action Level 4 chose, recorded through Step 5's mapping.
- **Gate:** ≥ 90% top-1 agreement on held-out data, **and** win rate vs Level 4 within ±3
  points. This proves the pipeline, not intelligence.
- **Code written 2026-11-09; not trained (user: "Don't train yet") and the suite not yet run.**
  As built, in `gui/ml/` + `tests/test_ml_bc.py`:
  - `dataset.py`: arena episodes with the NPCs on `l4-macro`; each decision is featurized
    (`features.py`) and labelled with Level 4's candidate → npz shards in `ml_runs/` (gitignored),
    tagged by scenario split. 6000 episodes → 235k decisions in 53 s on 16 jobs.
  - **Defer.** ~8.5% of decisions have Level 4 choosing a turn no legal candidate matches (e.g.
    Simple with no targetable enemy); `l4-macro` then hands the turn to the Step 4 chain. These
    get the label Defer, and the model has a Defer output that does the same (policy returns
    `[]`). Decisions with nothing legal at all aren't stored. *For the user to check.*
  - `model.py`: [archetype, map, creatures…] pre-norm encoder (4 layers, d=128); each candidate
    scored from its features + its target's token + self + archetype; masked softmax + Defer.
  - `train.py` (held-out top-1 per kind/archetype, best epoch kept), `policy.py` (arena
    `--npc-policy bc --model x.pt`, one-thread inference), `gate.py` (both gate numbers, paired
    held-out seeds, 95% CI on the win-rate difference).
- **Trained and gated 2026-12-15 — PASS** (training run after 5d/E20, 682efcc; 337/0).
  - Commands (container):
    `python3 gui/ml/dataset.py --episodes 6000 --jobs 16 --out bc_l4macro_6k`;
    `python3 gui/ml/train.py --data bc_l4macro_6k --out experiments/bc_l4macro_6k.pt`;
    `python3 gui/ml/gate.py --model experiments/bc_l4macro_6k.pt --data bc_l4macro_6k --episodes 2000 --jobs 16 --report experiments/bc_l4macro_6k.gate.json`.
  - **Data:** 6000 l4-macro episodes, both splits → 107,580 decisions, 21,607 held-out; Defer
    7,429 (6.9%, down from ~8.5% pre-5b/5c), mostly AoE Blaster 2603 / Attack Melee 2007 / Kite
    Ranged 1855. 59 s on 16 jobs. (The pre-5d npz run had 235k decisions from 6000 episodes;
    fights are shorter since 5b/5c.)
  - **Training:** `train.py` defaults (12 epochs, batch 256, lr 3e-4, d=128, 4 layers), 7.5 min
    on 18 cores. Train top-1 95.1%.
  - **Gate 1 — agreement: 94.2%** held-out top-1 (≥ 90% ✓), loss 0.15.
    By kind: Attack 98.0% (n=10295), Kite 94.8% (8542), Defer 87.1% (1235), Control 81.4% (361),
    Blast 78.9% (332), Heal 72.9% (144), AoE 62.4% (434), Support 61.0% (264).
    By archetype: Melee 98.0% (10597), Ranged 95.6% (7882), Controller 83.2% (815), Blaster 76.3%
    (1674), HealerSupport 73.4% (639).
  - **Gate 2 — win rate**, 2000 paired held-out seeds: Level 4 NPC wins 19.9%, BC 18.4%, diff
    **−1.5 pts** (95% CI −2.6…−0.4; inside ±3 ✓); same winner 92.2%; draws 82 / 84. The CI
    excludes 0, so BC is slightly but really weaker — the rare caster kinds (AoE, Support,
    Heal) are where it disagrees.
  - Artifacts (gitignored): `experiments/bc_l4macro_6k/` (batch), `experiments/bc_l4macro_6k.pt`,
    `experiments/bc_l4macro_6k.gate.json`. Wall time for the gate: 9.8 min.
  - ~~Next: Step 7 PPO from these weights.~~ Superseded 2026-12-16, see the next entry.
- **Retrain on the b7c17d6 batch (decided 2026-12-16, user; not yet run).** The batch above
  predates b7c17d6 (Sleep in two stages, Prone recorded, engine-built Unarmed Strike), so its
  labels no longer match the engine. Re-recorded with the same command and seed as
  `experiments/bc_l4macro_6k_b7c/` (6000 episodes; NPC wins 955 / PC 4834 / draws 211, vs
  1055 / 4702 / 243 before). Step 6 is retrained and re-gated on it (same `train.py` / `gate.py`
  commands with `bc_l4macro_6k_b7c`), and Step 7 starts from those weights. Order: human-readable
  analysis of the records first (E19's separate plan), then this retrain, then Step 7.
  **Amended 2026-12-16:** Step 6b now comes first. It changes what the scripts do, so the
  retrain uses the batch re-recorded after 6b, not `bc_l4macro_6k_b7c`.
  **Amended 2026-12-16 (user):** before the retrain, `spell_features` (`gui/ml/features.py`)
  gets what it needs to tell spells apart by effect:
  - flags for the main conditions a spell applies: Paralyzed, Stunned, Incapacitated,
    Restrained, Frightened, Prone, Charmed, Banished;
  - a "can kill this target outright" feature, comparing `instant_kill_threshold` with the
    target's current HP.
  Without them, Power Word Kill reads as a plain 12d12 single-target spell, and Hold Person as
  a no-damage concentration save. The feature width changes, so older checkpoints don't load.
  The retrain was going to happen anyway.

### Step 6b — Adjustment of scripted actions before Reinforcement learning (added 2026-12-16; draft, not frozen)
Why: an audit of 20 random fights from `bc_l4macro_6k_b7c` showed that the scripted behaviour,
which Step 6 imitates and Step 7 starts from, isn't yet sensible enough to learn from. Fix the
scripts first, then re-record, retrain Step 6 and go on to Step 7.

- **6b.0 Audit tool (done 2026-12-16).** `analysis/audit_sample.py [batch] [-n 20] [--seed S]
  [--ids …]` prints a Markdown table of sampled encounters: PC makeup (subclass, class and level),
  NPCs, rounds, winner and every spell cast, PC and NPC listed separately. Spell-like NPC features
  cast through the spell system (breath weapons, auras, gazes) count as spells and get readable
  names (`BreathColdConeMedium` → `Breath Weapon (Cold Cone)`). The default seed is fixed, so
  the same command gives the same sample. Use it to check each 6b step.
  What the first sample showed:
  - **PCs cast only low-level spells.** Level 13–20 parties mostly cast Hex, Mind Sliver, Blade
    Ward, Spirit Guardians and Fireball. Nothing above about level 3 was cast, even with
    6th–9th-level slots available. This isn't unexpected (the PC scripts were a first attempt),
    but it has to change.
  - **The NPC groupings make no sense.** Mobs are random mixes within an XP budget (Elk +
    Panther + Phaerimn + Magma Mephit; Beholder + Purple Worm + Marilith).
  - **Many high-CR monsters have no spell-like features.** 408 of 618 monsters have no
    `spell_indices`, including 34 at CR ≥ 10: Ancient White Dragon, Ancient Deep Dragon,
    Beholder, Death Tyrant, Marilith, Purple Worm, Kraken, Vampire, Aboleth, Erinyes and 13
    dragons in all. Those monsters never breathe, use eye rays or cast anything: they only make
    weapon attacks.
  - "Second Wind" is recorded in the `spell` column. That's harmless, but the column isn't
    spells only.
- **6b.1 PC automatic spellcasting.** Make the level-4 PC scripts use the whole spell list and
  the higher slots: pick the best available spell at the best slot level for the situation
  (AoE when enemies are clustered, control on the strongest enemy, upcast heals and damage, and
  high-level spells such as Wall of Force, Disintegrate, Heal, Mass Cure Wounds and Meteor Swarm
  at the levels that have them). *Measure:* a histogram of cast slot levels against PC level
  from `segments.slot_level`, before and after, plus a re-run of `audit_sample.py`.
- **6b.2 NPC groupings.** Replace the random mix with roughly sensible encounter groups: a
  leader plus minions that belong together (e.g. undead, devils, dragon + kobolds/cultists,
  giants, beasts of one terrain, humanoid warband), still within the difficulty XP budget.
  The NPCs should then act like a group: casters behind, melee in front, leader buffs.
  *Measure:* `audit_sample.py` rows read as plausible encounters; NPC win rate per group.
- **6b.3 Missing monster features (data).** Give the CR ≥ 10 monsters listed above their
  breath weapons, eye rays and spellcasting through `spell_indices` / `npc_spell_groups`, the
  same way the existing `Breath*` entries work. *Scope for the user to decide:* all 34, or
  only the ones 6b.2's groups use.
- **6b.4 Re-record and hand off.** Re-record the 6000-episode batch with the same command and
  seed, re-run the audit, then retrain and re-gate Step 6 on it and go on to Step 7.
- **6b.5 Data-driven spell values (added 2026-12-16, user).** Handoff and decisions
  N1–N10: `plans/NPC_6B5_HANDOFF.md` (FROZEN 2026-12-21; reward is the 2-round HP swing,
  3-round as the check). Estimate the worth of each spell
  or ability in context from the 6b.4 batch, re-tune the 6b.1 bonuses from those numbers once,
  then re-record. This replaces hand-written weights with measured ones.
  - Raw win rate per spell is confounded: Power Word Kill only exists at PC level 17+, and
    spells are cast more in some situations than others. The 6b.1 weighted draw makes each
    choice random with a known probability. Weighting each outcome by the inverse of that
    probability then gives an unbiased value per choice: the reward that follows each decision
    (the Step 7 reward: the end result plus the HP-share term), compared within the same
    decision context (PC level, slot level, target HP vs. kill threshold, enemies in reach).
  - Output: a table of value by spell × context bin, with confidence intervals, e.g. "a 9th-level
    slot vs. a target over 100 HP: Hold Person vs. Power Word Kill". Then the new bonuses.
  - The engine has no way to clone a fight's state, so forking a fight to try each choice
    isn't available without engine work. It isn't planned.
- **Decided 2026-12-16 (user):**
  - *6b.2 groups:* roughly 12–20 hand-written templates keyed on the existing `meta.type` and
    subtype (e.g. `Fiend (Devil)`, `Undead`, `Dragon`) and CR. Each template has a leader rule
    and a minion filter, and fills up to the XP budget. No new tags in
    `DND2024_MonsterStats.json`. The file has no terrain field, so "beasts of one terrain"
    becomes beasts by type.
  - *6b.3 scope:* all 13 dragons (they reuse the existing `Breath*` pattern) plus whichever
    CR ≥ 10 leaders the 6b.2 templates use. The rest of the 34 are deferred.
  - *6b.1 approach (2026-12-16, user):* level-banded preferred spells per subclass, applied as
    a **strong bonus, not an absolute priority**. We want some randomness.
- **6b.1 investigation (2026-12-16).** Measured on `bc_l4macro_6k_b7c`, real PCs only:

  | PC level | casts of 4th–5th-level spells | casts of 6th–9th-level spells | casts at a 6th+ slot |
  |---|---|---|---|
  | 13–16 | 6 | 90 | 386 |
  | 17–20 | 9 | 233 | 915 |

  High slots go mostly into upcasting low-level spells. The top casts at 17–20 are Healing
  Word, Eldritch Blast, Fireball, Call Lightning, Hex, Hold Person and Command. Causes:
  - The high-level spells **are** on the sheets (`party_gen` fills ranked lists from the top
    level down). A level-17 Draconic Sorcerer has Meteor Swarm, Disintegrate and Finger of Death.
  - The current signatures are all 1st–3rd level. The engine never reads `signature_spells`.
    Signatures only come first on the sheet, and the planners keep the first spell on a tie.
  - The Blast planner ranks by enemies caught, then damage, so Fireball (upcast or not) keeps
    winning. Nothing asks whether a spell is a good use of a high slot.
  - Some pool spells aren't wired at all, in `spells.json` or in code, and would do nothing if
    cast: Wall of Force, Confusion, Slow, Stinking Cloud, Compulsion, Guardian of Faith, Aura of
    Life, and Antimagic Field (deferred). They are left out of the table below. Wall of Force was
    implemented in `plans/SPELL_IMPLEMENTATION_PLAN.md` Tier 6 (WF1–WF2) and is now in the
    Wizard bands at 9 (T7.7, 2026-12-18). Holy Aura, Globe of Invulnerability, Time Stop and
    Arcane Hand are wired in code or as summons, and could still be added at review. `Radiance of the Dawn` (a Light Domain signature) is a Channel Divinity,
    not in `spells.json`, and stays a feature.
- **6b.1 design (draft for review).**
  - `pc_templates.json`: `signatures.spells` becomes a band map, e.g.
    `{"1": [...], "5": [...], "9": [...]}`. Cantrip signatures (Blade Ward, …) stay as they are.
    `party_gen` puts every band's spells at or below the PC's level on the sheet first, as now.
    The record keeps `signature_spells` (the current band) for the engine to read.
  - Engine, Level 4: the current band's spells get a strong score bonus. This bonus applies to
    choosing the kind (so a preferred control spell can beat a Blast turn) as well as to
    choosing the spell within it. The pick is a seeded weighted draw over the scored candidates
    instead of an argmax, so the preferred spell usually wins but not always. The bonus size
    and draw temperature are config values in `npc_automation_config.json`. Lower bands' spells
    are scored normally.
  - Each decision records every candidate's draw probability, as a new decisions/segments
    column, so 6b.5 can weight outcomes by it. The candidates are kept too, not only the pick.
  - The determinism golden is regenerated on purpose, as in S10.
  - *Measure:* the table above, before and after, plus `audit_sample.py`.
- **6b.1 preferred spells by level band (DRAFT, for the user to review).** Bands are class
  levels. A spell in a band is cast at its own level or upcast. "—" = no new pick, so the band
  above carries on.

  *Full casters* (bands unlock spell levels: 1→1st–2nd, 5→3rd, 7→4th, 9→5th, 11→6th, 13→7th,
  15→8th, 17→9th):

  | Subclass | 1 | 5 | 7 | 9 | 11 | 13 | 15 | 17 |
  |---|---|---|---|---|---|---|---|---|
  | Bard.Dance | Dissonant Whispers, Healing Word | Hypnotic Pattern, Mass Healing Word | Polymorph | Hold Monster, Mass Cure Wounds | Irresistible Dance | Forcecage, Power Word Fortify | Power Word Stun | Power Word Kill, Power Word Heal |
  | Bard.Glamour | Command, Healing Word, Charm Person | Mass Healing Word, Hypnotic Pattern | Greater Invisibility | Mass Cure Wounds, Hold Monster | Mass Suggestion, Eyebite | Power Word Fortify, Forcecage | Dominate Monster, Power Word Stun | Power Word Heal |
  | Bard.Lore | Dissonant Whispers, Hideous Laughter | Hypnotic Pattern | Polymorph | Hold Monster, Synaptic Static | Eyebite, Mass Suggestion | Forcecage | Power Word Stun | Power Word Kill |
  | Bard.Valor | Cloud of Daggers, Hold Person | Fear | Greater Invisibility | Hold Monster | Irresistible Dance | Forcecage, Prismatic Spray | Power Word Stun | Power Word Kill |
  | Cleric.LifeDomain | Healing Word, Bless, Cure Wounds | Mass Healing Word, Spirit Guardians | Aura of Life, Death Ward | Mass Cure Wounds | Heal | Power Word Fortify | Holy Aura | Mass Heal, Power Word Heal |
  | Cleric.LightDomain | Guiding Bolt, Scorching Ray | Fireball, Spirit Guardians | Wall of Fire | Flame Strike | Blade Barrier | Fire Storm | Sunburst | — |
  | Cleric.TrickeryDomain | Command, Charm Person | Hypnotic Pattern, Spirit Guardians | Confusion | Dominate Person | Harm, Blade Barrier | Divine Word | Earthquake | Mass Heal |
  | Cleric.WarDomain | Guiding Bolt, Spiritual Weapon | Spirit Guardians | Fire Shield | Hold Monster, Steel Wind Strike | Harm | Fire Storm | — | Mass Heal |
  | Cleric.GraveDomain | Healing Word, Inflict Wounds | Vampiric Touch | Blight | Contagion | Heal, Harm | Power Word Fortify, Divine Word | Sunburst | Mass Heal, Power Word Heal |
  | Druid.CircleOfMoon | Moonbeam, Healing Word | Call Lightning | Ice Storm | Insect Plague | Sunbeam, Heal | Fire Storm, Reverse Gravity | Earthquake | Storm of Vengeance |
  | Druid.CircleOfLand | Entangle, Spike Growth | Sleet Storm | Ice Storm, Blight | Insect Plague | Wall of Thorns | Reverse Gravity, Fire Storm | Earthquake | Storm of Vengeance |
  | Druid.CircleOfSea | Thunderwave, Shatter | Call Lightning | Ice Storm | Hold Monster, Conjure Elemental | Sunbeam | Fire Storm | Sunburst, Incendiary Cloud | Storm of Vengeance |
  | Druid.CircleOfStars | Healing Word, Guiding Bolt | Mass Healing Word, Call Lightning | Blight | Mass Cure Wounds | Heal, Sunbeam | Reverse Gravity, Fire Storm | Sunburst | Storm of Vengeance |
  | Sorcerer.Draconic | Chromatic Orb, Command | Fear, Fireball | Vitriolic Sphere, Wall of Fire | Summon Dragon | Chain Lightning, Disintegrate | Delayed Blast Fireball, Finger of Death | Incendiary Cloud | Meteor Swarm |
  | Sorcerer.WildMagic | Scorching Ray, Shatter | Fireball | Ice Storm | Cone of Cold | Chain Lightning, Circle of Death | Delayed Blast Fireball | Incendiary Cloud | Meteor Swarm |
  | Sorcerer.Aberrant | Dissonant Whispers, Mind Sliver | Hunger of Hadar | Black Tentacles, Summon Aberration | Hold Monster | Eyebite | Reverse Gravity | Power Word Stun | Power Word Kill |
  | Sorcerer.Clockwork | Aid, Chromatic Orb | Haste | Summon Construct | Hold Monster | Eyebite | Reverse Gravity | Power Word Stun | Power Word Kill |
  | Wizard.Abjurer | Shield, Hold Person (+ Counterspell at 5) | Hypnotic Pattern | Black Tentacles, Banishment | Hold Monster, Wall of Force | Flesh to Stone | Forcecage | Maze, Power Word Stun | Weird, Power Word Kill |
  | Wizard.Diviner | Hold Person, Chromatic Orb | Hypnotic Pattern | Black Tentacles | Hold Monster, Wall of Force | Eyebite | Forcecage | Power Word Stun, Maze | Weird, Power Word Kill |
  | Wizard.Evoker | Scorching Ray, Chromatic Orb | Fireball | Vitriolic Sphere | Cone of Cold, Wall of Force | Chain Lightning, Disintegrate, Freezing Sphere | Delayed Blast Fireball, Finger of Death | Incendiary Cloud, Sunburst | Meteor Swarm, Power Word Kill |



  *Pact casters* (1→1st–2nd, 5→3rd, 7→4th, 9→5th; 11→6th, 13→7th, 15→8th, 17→9th):
  
  *From level 11, the 6th–9th level picks are Mystic Arcanum: one free cast each per long rest. Where a band lists two spells, `party_gen` picks one at random (seeded) as that level's arcanum (user, 2026-12-17). Engine work: `SPELL_IMPLEMENTATION_PLAN.md` Tier 7.*

  | Subclass | 1 | 5 | 7 | 9 | 11 | 13 | 15 | 17 |
  |---|---|---|---|---|---|---|---|---|
  | Warlock.Fiend | Burning Hands, Hex, Command | Fireball | Wall of Fire | Hold Monster | Investiture of Flame, Summon Fiend | Forcecage, Power Word Pain | Power Word Stun | Power Word Kill |
  | Warlock.Archfey | Sleep, Hold Person | Plant Growth | Banishment | Hold Monster, Dominate Person | Mental Prison | Finger of Death, Power Word Pain | Befuddlement | Wail of the Banshee |
  | Warlock.GreatOldOne | Dissonant Whispers, Hideous Laughter | Hunger of Hadar | Summon Aberration | Hold Monster | Investiture of Wind | Finger of Death, Power Word Pain | Lightning Ring | Psychic Scream, Weird |
  | Warlock.Celestial | Cure Wounds, Guiding Bolt | Fireball | Wall of Fire | Summon Celestial | Mental Prison | Finger of Death, Power Word Pain | Dominate Monster | Detonate |

  At 14th level, Create Thrall lets the Great Old One cast Summon Aberration without Concentration
  (1 minute, temp HP, a Psychic rider on the Hexed target): see
  `plans/WARLOCK_BLADE_FEATURES_HANDOFF.md` B3.
  
  
  *Pact of the Blade melee fighters* (1→1st–2nd, 5→3rd, 7→4th, 9→5th; 11→6th, 13→7th, 15→8th, 17→9th):
  

  *Invocations (user, 2026-12-18): the Blade chain plus Devil's Sight and Witch Sight, the same
  for every patron. A number in brackets is the level the invocation is gained, where that
  falls inside a band.*

  | Band | 1 | 5 | 7 | 9 | 11 | 13 | 15 | 17 |
  |---|---|---|---|---|---|---|---|---|
  | Invocations | Pact of the Blade, Devil's Sight (2) | Thirsting Blade, Eldritch Smite | — | Lifedrinker | Devouring Blade (12) | — | Witch Sight | — |

  *Spells and subclass features by patron (user, 2026-12-18; columns checked against spell and feature levels):*

  | Subclass | 1 | 5 | 7 | 9 | 11 | 13 | 15 | 17 |
  |---|---|---|---|---|---|---|---|---|
  | Warlock.Fiend (Blade) | Hex, Blade Ward, Darkness, Command | Eldritch Smite | - | Lifedrinker, Hold Monster | Summon Fiend | Forcecage, Hurl Through Hell | Power Word Stun | Power Word Kill |
  | Warlock.Archfey (Blade) | Hex, Blade Ward, Darkness, Taunting Step | Eldritch Smite, Dreadful Step | - | Lifedrinker, Hold Monster | Eyebite | Forcecage | Power Word Stun | Power Word Kill |
  | Warlock.GreatOldOne (Blade) | Hex, Blade Ward, Darkness, Hideous Laughter | Eldritch Smite, Clairvoyant Combatant | Summon Aberration | Lifedrinker, Hold Monster | Eyebite | Forcecage, Create Thrall | Power Word Stun | Power Word Kill |
  | Warlock.Celestial (Blade) | Hex, Blade Ward, Darkness, Healing Light | Eldritch Smite | - | Lifedrinker, Hold Monster | Eyebite | Forcecage, Searing Vengeance | Power Word Stun | Power Word Kill |

  *Gaps:* the 2024 Warlock knows 3 invocations at 2, 5 at 5, 6 at 7, 7 at 9, 8 at 12, 9 at 15
  and 10 at 18. These picks fill 2, 4, 4, 5, 6, 7 and 7 of them, leaving 1–3 slots open at
  each band. Nothing new is gained at 7, 13 or 17.

  *Engine gaps (2026-12-18):* everything else in the table is in `spells.json` or in code.
  These are missing or wrong (rules text from the user, 2026-12-18):
  - **Hurl Through Hell (Fiend 14)**, not implemented. Once per turn, on a hit with an attack
    roll: CHA save vs spell DC. On a fail the target vanishes, takes 8d10 Psychic (none if it is
    a Fiend), and is Incapacitated until the end of the warlock's next turn. Then it returns to
    its space or the nearest unoccupied one. 1/Long Rest, or spend a Pact slot (no action) to
    restore the use.
  - **Create Thrall (Great Old One 14)**, not implemented. It replaces the note above ("does not
    cost Concentration"), which is only part of it. When casting Summon Aberration, the warlock
    may drop Concentration; the duration becomes 1 minute, and the Aberration gets temp HP equal
    to Warlock level + CHA mod. The first time each turn the Aberration hits a Hexed creature,
    it deals extra Psychic damage equal to Hex's bonus damage.
  - **Eldritch Hex (Great Old One 10)**, not implemented. Hex is always prepared; the Hexed
    target also has Disadvantage on saves of the Hex's chosen ability.
  - **Clairvoyant Combatant (Great Old One 6) duration is wrong.** The engine
    (`combat_warlock.cpp`, `activateClairvoyantCombatant`) ends the mark at the start of the
    warlock's next turn. The rules say it lasts for the Awakened Mind bond, which is minutes
    equal to the Warlock level, so in practice the whole fight. Awakened Mind (level 3) itself
    needs no combat code; the engine's Bonus Action stands in for forming the bond. Range
    stays 60 ft (user, 2026-12-18).
  - Work for all four, plus NPC use of the Blade features: `plans/WARLOCK_BLADE_FEATURES_HANDOFF.md`.
  Fiend, Archfey and Celestial have no pick at 7 (4th level), so the band-5 picks carry on.

  **As built: BT5, Blade re-measure (2026-12-21, at 3f43e17).** Same recipe as 5c.8: arena, seed 1,
  train split, 16 jobs, default pool. Outcome JSONL is in `ml_runs/bt5/` (gitignored).
  - **Parity** (300 episodes each): `level4` NPCs win **20.3%** (PCs 75.7%, draws 4.0%), `l4-macro`
    **19.3%** (77.7 / 3.0), and **286/300** paired fights end the same (5c.8: 283 → 285). `random-macro`
    wins 1.3%.
  - **First look** (400 episodes): PCs **77.5%**, NPCs **18.8%**, draws **3.8%** (5c.8: 75.8 / 20.5 /
    3.8). Generated parties alone (`level4+script`, 324 episodes): PCs 75.9%, NPCs 19.4%, draws 4.6%.
    By difficulty, NPCs win 5.6% at Low, 16.6% at Moderate and 31.2% at High (5c.8: 9.8 / 18.7 / 31.2).
    359 of the 400 scenarios match 5c.8's, and 355 outcomes match. Parties with a Warlock (107)
    see NPCs win 19.6%; parties without one see 18.4% (5c.8: 20.4 / 20.5).
  - **Tracked party only** (400 episodes, unscripted `level4`, no Warlock): PCs 83.0%, NPCs 16.5%,
    draws 0.5% (5c.8: 74.5 / 24.0 / 1.5). By difficulty, NPCs win 3.1% / 15.7% / 29.7%.
  - **Reading.** The Blade warlocks (about one Warlock in three) don't move the pool: with or without
    a Warlock, NPC win rates sit within a point of each other. The parity check still holds. The
    tracked party's shift (NPC wins 24 → 16.5%) can't come from the Blade work, since that party has
    no Warlock. It comes from engine changes made since 5c.8 (Tiers 6–7, BT1 crit dice, …).
  - **Open choices from BT4, unchanged:** Summon Fiend always uses the Demon form; Taunting Step
    and Healing Light stay out of the random-spell lists.
  - The determinism golden did not change.
  

  *Half casters* (1→1st, 5→2nd, 9→3rd, 13→4th, 17→5th):

  | Subclass | 1 | 5 | 9 | 13 | 17 |
  |---|---|---|---|---|---|
  | Paladin.OathOfDevotion | Shield of Faith, Divine Smite | Aid | Beacon of Hope | Banishment | Flame Strike |
  | Paladin.OathOfGlory | Divine Smite, Heroism | Shining Smite | Haste | Banishment | Yolande's Regal Presence |
  | Paladin.OathOfAncients | Divine Smite, Ensnaring Strike | Moonbeam | Plant Growth | Ice Storm | — |
  | Paladin.OathOfVengeance | Hunter's Mark, Divine Smite | Hold Person | Haste | Banishment | Hold Monster |
  | Ranger.BeastMaster | Hunter's Mark, Hail of Thorns | Spike Growth | Conjure Animals | Summon Elemental | Steel Wind Strike |
  | Ranger.FeyWanderer | Hunter's Mark, Hail of Thorns | Spike Growth | Summon Fey | Summon Elemental | Steel Wind Strike |
  | Ranger.GloomStalker | Hunter's Mark, Hail of Thorns | Spike Growth | Fear | Summon Elemental | Steel Wind Strike |
  | Ranger.Hunter | Hunter's Mark, Hail of Thorns | Spike Growth | Conjure Animals | Conjure Woodland Beings | Steel Wind Strike |

  *Third casters* (3→1st, 7→2nd, 13→3rd, 19→4th):

  | Subclass | 3 | 7 | 13 | 19 |
  |---|---|---|---|---|
  | Fighter.EldritchKnight | Booming Blade, Shield, Jump | Invisibility | Haste, Counterspell, Vampiric Touch | Conjure Minor Elementals |
  | Rogue.ArcaneTrickster | Booming Blade, Shield, Mind Sliver | Cloud of Daggers | Sleet Storm, Counterspell | Greater Invisibility |

  Check at review: Hex, Hunter's Mark, Shield, Counterspell and Summon Fey have no effect
  fields in `spells.json`, but they work through riders, reactions and summons, so they stay.
  Beacon of Hope, Plant Growth and Conjure Animals need a check that the planners use them.
- **6b.1 table review (2026-12-17, user).** Tables updated by the user. Off-list picks (e.g.
  Fireball for Celestial, Flame Strike for Devotion) stay: they are on the standard class lists
  and go on the sheet as signatures. Thirteen picks are missing from `spells.json`, Conjure
  Minor Elementals is a stub, and Mystic Arcanum has no engine support. All of that is
  `SPELL_IMPLEMENTATION_PLAN.md` Tier 7. ~~6b is paused until Tier 7 (and Tier 6, Wall of
  Force) is done.~~ Tiers 6 and 7 are done (T7.7, 2026-12-18); 6b can resume.
- **Open for the user (before freezing 6b):** review the 6b.1 tables and design above.
  The tables were reviewed 2026-12-17/18. The engine gaps are closed (Tiers 6–7, Warlock B1–B4).

#### 6b Step 0 — decisions K1–K10 (FROZEN 2026-12-21, user; K7 and K8 amended the same day)

Changes after freezing need a dated amendment with a reason. This step touches no source.

| # | Decision |
|---|---|
| K1 | **Order.** 6b.1 → 6b.2 → 6b.3 → 6b.4 (re-record, add `spell_features` condition/kill flags, retrain + re-gate Step 6) → 6b.5 (measured values, re-tune once, re-record) → Step 7. Each sub-step is tested and committed on its own. |
| K2 | **6b.1 source of truth.** The band tables above, as reviewed 2026-12-17/18, Blade rows included, are transcribed into `pc_templates.json` as band maps (`{"1": [...], "5": [...]}`). Cantrip signatures stay flat. Holy Aura, Globe of Invulnerability, Time Stop and Arcane Hand are **not** added. |
| K3 | **6b.1 scoring.** Spells in the current band get an additive bonus, both when choosing the macro kind and when choosing the spell within it. The pick is a seeded softmax draw over the scored candidates instead of an argmax. The bonus and temperature live in `npc_automation_config.json`. Starting values are tuned once so that a legal band spell is picked about 3 times in 4. |
| K4 | **6b.1 scope of the draw.** PCs only. NPC casters keep the argmax, so the NPC labels Step 6 imitates stay deterministic. |
| K5 | **Propensities.** Each PC decision records its candidates and their draw probabilities in new Parquet columns, with a schema version bump. `print_encounter` shows them. |
| K6 | **Golden.** The determinism golden is regenerated deliberately in 6b.1 and in 6b.2, as in S10. Parity (`level4` vs `l4-macro`) is re-measured after each. |
| K7 | ~~**6b.2 groups.** 12–20 hand-written templates …~~ **Amended 2026-12-21 (user, after a grilling session):** a rule-based generator, `tools/mob_groups.py`. See *K7 amendment* below. |
| K8 | **6b.3 scope.** Data only, through `spell_indices` / `npc_spell_groups`. **Amended 2026-12-21:** all 34 CR ≥ 10 monsters with no spell-like features, since without templates any of them can be a boss (was: the 13 dragons plus the template leaders). A feature that needs new engine code is listed and deferred, not built in 6b. |
| K9 | **Measures.** 6b.1: the slot-level table above, before and after, plus `audit_sample.py`. 6b.2/6b.3: `audit_sample.py` reads as plausible encounters, NPC win rate per template, parity. |
| K10 | **Pace.** One sub-step at a time: implement → suite → user check → commit on request → next. Nothing is pushed. |

**As built: 6b.1 (2026-12-21, after the 6b.2 wiring; both uncommitted).**
- **Data (K2).** `pc_templates.json` `signatures.spells` is a band map `{class level: names}` for
  all 34 caster subclasses, from the tables above. `signatures.cantrips` is the flat cantrip list
  (Blade Ward for Dance, Valor and Abjurer as before; Mind Sliver for Aberrant; Booming Blade for
  Eldritch Knight and Arcane Trickster, plus Mind Sliver for the latter). Abjurer's Counterspell is
  in band 5; Holy Aura is left out, so Life's band 13 carries on to 17. Radiance of the Dawn moved to
  Light's signature features. Warlock bands stop at 9: from 11 the Mystic Arcanum (unchanged) is
  the band. Blade rows were already band maps (BT3) and are unchanged.
- **`party_gen`.** Every band reached is prepared first, highest band first, after the cantrips.
  The record gains `band_spells`: the highest band reached, kept to what the PC can cast (on its
  sheet, or a granted arcanum; band 1 lists 2nd-level spells a level-1 PC can't cast, and a
  level-1 Warlock prepares 2 of its 3). From Warlock 11 it is the arcanum granted at the highest
  unlock reached. `signature_spells` now lists every band reached.
- **The draw (K3, K4), in `arena.band_draw`.** Generated PCs only, in the arena's PC policy
  (`script_policy`), which is what drives them; NPCs and the tracked party keep Level 4. The
  options are the PC's default (its script step, else Level 4's choice, or a Defer) and each band
  spell it can cast now, grouped by (macro kind, spell). Band options score `bonus`, the default 0
  (a default that is itself a band spell scores `bonus`); the pick is a softmax at `temperature`
  from one engine roll of 1–10000, recorded as a "choice" roll. A drawn band option plays the
  candidate with the most enemies caught (area), the most hurt ally (heal), the strongest ally
  (buff), else the toughest enemy, at the spell's own level where it can. A band heal needs an
  ally under `heal_below` of its HP; a concentration spell is skipped while concentrating. No
  roll is made when the default is the only option. Config: `npc_automation_config.json`
  `pc_band_draw` = bonus 1.1, temperature 1.0, heal_below 0.5.
- **Tuning (once).** Bonus 1.1 ≈ ln 3, so one band option against the default wins 3 in 4. Measured:
  the band option is drawn in **74.8%** of draws (300 episodes) and **73.8%** (1000), so it stands.
  Draws happen in about 7% of PC-and-NPC decisions (3510 of 51828); a PC often has no band spell
  legal (slots spent, nothing in reach, concentrating).
- **Propensities (K5).** `decisions` gains `band_options` (list, "Kind: Spell" or the default's
  kind), `band_probs`, `band_pick` and `band_default`, null when no draw was made;
  `RECORD_VERSION` 4. `print_encounter` ends the turn's line with `«band draw: … → …»`.
- **Golden (K6).** The determinism golden uses no generated PCs and did not change.
- **Measures** (arena, seed 1, train split, 16 jobs, 1000 recorded episodes each: `6b1_before` at
  the 6b.2 wiring, `6b1_after`; `analysis/slot_table.py`, new). Leveled casts by real PCs:

  | PC level | before: casts / 4th–5th / 6th–9th / slot 6+ | after |
  |---|---|---|
  | 1–4 | 940 / 0 / 0 / 0 | 1172 / 0 / 0 / 0 |
  | 5–8 | 2143 / 0 / 0 / 0 | 2227 / 103 / 0 / 0 |
  | 9–12 | 900 / 22 / 1 / 14 | 1011 / 157 / 102 / 102 |
  | 13–16 | 1154 / 23 / 24 / 75 | 1185 / 59 / 253 / 282 |
  | 17–20 | 1992 / 7 / 68 / 193 | 2219 / 180 / 469 / 587 |

  At 17–20 Power Word Kill is now the third most cast spell (146); Healing Word, Call Lightning,
  Hex and Fireball are still common. Most drawn band picks: Sunburst, Steel Wind Strike, Power Word
  Kill, Guiding Bolt, Dissonant Whispers, Chromatic Orb, Ice Storm, Storm of Vengeance.
  Outcomes barely move: NPCs win 26.5% → 25.5% (generated parties 25.8 → 24.5).
  Parity (300 each): `level4` NPCs 26.0%, `l4-macro` 23.7%, 264/300 paired fights the same.
  `audit_sample.py 6b1_before` / `6b1_after` are in `ml_runs/6b1/` (gitignored): the after rows
  show Eyebite, Heal, Hold Monster, Meteor Swarm, Power Word Kill, Storm of Vengeance, Detonate.
- **Open.** 34 band spells were never a draw option in `6b1_after`, so the bonus never reaches
  them. Most have no macro candidate at all: the summons (Summon Aberration / Celestial / Construct
  / Dragon / Elemental / Fey / Fiend, Conjure Elemental, Conjure Minor Elementals), control spells
  missing from `control_priority` (Banishment, Befuddlement, Confusion, Dominate Person / Monster,
  Flesh to Stone, Forcecage, Irresistible Dance, Mass Suggestion, Maze, Polymorph, Charm Person,
  Plant Growth), and buffs no kind offers (Aura of Life, Death Ward, Heroism, Shield of Faith,
  Jump). Reactions and riders (Counterspell, Shield, Divine Smite, Hail of Thorns) and the bonus
  action marks (Hex, Hunter's Mark, Spiritual Weapon) are cast outside the macro choice anyway.
  Not in K3's scope.
- **Control list (2026-12-21, user).** Forcecage, Maze, Banishment, Dominate Monster, Dominate
  Person, Flesh to Stone, Irresistible Dance and Polymorph were added to `control_priority` after
  Wall of Force, Mass Suggestion after Hypnotic Pattern, Charm Person after Fear. This changes Level
  4 for every creature that knows them, NPCs included. Befuddlement was typed `Heal` in
  `spells.json`; it is a damage spell, now `Harm`, so it is a Blast candidate. Confusion and Plant
  Growth stay out: neither has any effect in the data or the engine. Re-measured (`6b1_ctrl`, 1000
  episodes): all of them are now draw options; the band option wins 74.1% of draws; 6th–9th-level
  casts 113 / 293 / 462 at PC 9–12 / 13–16 / 17–20. Still never offered: the summons, Aura of Life,
  Death Ward, Heroism, Shield of Faith, Jump, Confusion, Plant Growth, and the reactions, riders and
  bonus-action marks.

**K7 amendment (2026-12-21, user).** The groups are built by `tools/mob_groups.py` (library + CLI),
which the arena, the dungeon generator and a "make me some fights" CLI can all call. Everything is
priced in XP against the SRD 5.2 budget (`xp.party_budget`); there is no target CR.
- **Mode:** half the groups are *melee-heavy*, half *mixed* (physical slots split in half between
  melee and ranged, an odd slot either way). A slot its type can't fill in the wanted role takes
  the other role.
- **Roles:** *caster* = at least 2 real `spells.json` spells (monster features such as
  `BreathFireConeHigh`, run-together CamelCase names, don't count), at least one Harm, Heal or Help.
  *Ranged* = not a caster, DEX ≥ STR and a ranged weapon. *Melee* = everything else.
- **Boss:** the most expensive creature of the type within a 40–50% share of the budget (drawn per
  group). A legendary costing 60–100% of the share wins. The boss can be any role.
- **Minions:** 3–5 physical slots plus 2 caster slots (1 if the boss is a caster), at most 8
  creatures in all. Each slot buys the most expensive creature fitting its share of what is left
  (at least 40% of it), always cheaper than the boss, so a big budget can be left partly unspent.
  Minions prefer the boss's subtype, then its base type. Devils and Demons may mix. Physical slots
  may repeat a creature; caster slots use distinct creatures where possible.
- **Borrowing:** Humanoid, Construct and Elemental creatures fill slots the type can't, so Beast,
  Plant and Ooze groups get Humanoid casters, and about 1 group in 5 borrows one physical slot on
  purpose. A caster slot that nobody can fill becomes a physical slot.
- **Type draw:** uniform over the types that can field a boss worth 40–100% of its share and one
  of their own physical minions at a fair price (40–100% of a slot's share).
- **Small budgets:** when no type can field a boss plus 3 minions, the group is a same-type pack
  with no boss and no borrowing: 3–6 creatures, shrunk until the type can fill it.
- **Excluded:** named campaign characters, by source (Curse of Strahd, Descent into Avernus,
  Ravenloft) plus `EXCLUDED_NAMES` for mislabelled ones (Izek Strazni).
- **Formation:** each member has a rank: front (melee), middle (the boss), back (ranged and
  casters). Placement puts lower ranks nearest the enemy. Turn behaviour doesn't change.
- **Scenario meta:** records the group's type, mode, pack flag, boss, borrowed members and roles.
  `mob_mix` stays, empty, so older batches still parse.
- **Built 2026-12-21:** `tools/mob_groups.py` + `tests/test_mob_groups.py`; `XP_BUDGET` /
  `DIFFICULTIES` moved to `gui/xp.py` (the arena re-exports them).

**As built: 6b.2 wiring (2026-12-21, on 2295b98).**
- **Arena.** `generate_scenario` draws its mobs with `build_group` + `group_agents`; `MobPool`,
  `MOB_MIXES` and `MOB_COUNTS` are gone. `_place_ranked` places the group in formation: it takes
  the cells nearest the mob anchor (twice the group's footprint, whole rings), then the front rank
  claims the cells nearest the party, the back rank the farthest, and the boss fills in near the
  anchor. Scenario meta gains `group` (`group.meta()`); `mob_mix` stays, empty. Agents keep
  `formation_rank`, and the boss carries `is_boss`. A budget nothing fits raises.
- **Dungeon generator.** `build_dungeon(..., mob_groups=True, party_size=4)` and
  `encounter_generator.py dungeon --mob-groups [--party-size N]`: one group per room, priced at
  level `--cr`, the budget ramping from the start difficulty to the end one (Easy/Medium/Hard read
  as Low/Moderate/High); the boss room gets the end budget, and only its boss keeps `is_boss`.
  `--type` limits the type draw; the mob picker's list, a named boss and `--languages` are refused
  with it. Off by default, so the GUI wizard is unchanged.
- **Found along the way.** (1) `print_encounter` dropped effects recorded outside any segment
  (a heal before the first turn); they now print on the turn's line or "Before the fight", and the
  JSON has `before_effects` and a turn-level `effects`. (2) `test_arena_macro_policies` assumed no
  Defer in scenario 3; with the new casters Level 4 wants "approach, then blast" AoE turns whose
  candidates are all out of reach, so the chain's rungs now count as allowed, with policy picks
  still the majority. This is the known ~8% Defer gap, not new.
- **Golden.** The determinism golden doesn't use arena scenarios and did not change.
- **Measures** (arena, seed 1, train split, 16 jobs; `ml_runs/6b2/`, gitignored):
  - Parity (300 each): `level4` NPCs win **26.3%** (PCs 69.0, draws 4.7), `l4-macro` **26.3%**
    (69.3 / 4.3), **264/300** paired fights end the same (BT5: 286). The drop is the Defer gap
    above: more groups now field AoE casters. `random-macro` wins 2.0%.
  - First look (400): PCs 65.8%, NPCs **29.2%**, draws 5.0% (BT5: 77.5 / 18.8 / 3.8). By
    difficulty, NPCs win 7.6% / 27.7% / 47.1% (BT5: 5.6 / 16.6 / 31.2). Groups average 6.7
    creatures and spend 85% of the budget. Melee-heavy groups win 23.9%, mixed 34.9%. By type
    (n 11–48): Plant 54%, Humanoid 40%, Giant 39%, Monstrosity 37%, Construct 35%, Dragon 33%,
    Beast 27%, Fey 25%, Aberration 23%, Fiend 21%, Celestial 14%, Elemental 14%, Undead 10%,
    Ooze 9%. Only 5 of 400 were boss-less packs.
  - `audit_sample.py 6b2_audit` (200 recorded, 20 shown): the rows read as encounters (ogres and
    an ettin with a stone giant; demons; a dragon flight; a beholder with spectators and ropers;
    oozes with a borrowed priest).

**As built: 6b.3 (2026-12-21, on 92772c4; handoff `plans/NPC_6B3_HANDOFF.md`).**
- **Route.** All data. `tools/derive_breath_weapons.py` gained two override keys, applied by
  `--write` whatever the action notes say: `features` (a spell dict filled from
  `FEATURE_DEFAULTS`, minted or refreshed in `spells.json`, put on `spell_indices`, with
  `recharge` → `npc_spell_recharge` or `per_day` → `npc_spell_groups`; no `spell` = reuse one
  minted elsewhere) and `weapon_riders` (conditions / mastery written onto a bestiary weapon
  slot; a mastery turns on `weapon_mastery`). The 34 entries are in
  `tools/monster_breath_overrides.json`, each with a `comment_6b3`. The tool now writes each JSON
  in its stored style (`spells.json` keeps `\u` escapes), so a run diffs only what it changes.
  New feature names are run-together CamelCase, so `mob_groups` roles don't move.
- **Rule of thumb.** An action that replaces part of a multiattack is a recharge 5–6 action, so
  Level 4 doesn't spend every turn on it instead of the multiattack.
- **What each got.**

  | Monster | Got |
  |---|---|
  | Adult / Ancient White Dragon | `BreathColdConeHigh` (60 ft, 15d6) / `BreathColdConeEnormous` (90 ft, 18d6), recharge 5 |
  | Adult / Ancient Deep Dragon | `DeepDragonNightmareBreath` (30 ft, 11d6) / `AncientDeepDragonNightmareBreath` (90 ft, 8d10) psychic cones, INT, Frightened 1 min, recharge 5 |
  | Rusted Wyrm | `RustedWyrmStreamBreath` 60 ft fire cone 13d6, recharge 5 (Burning deferred) |
  | Performer Legend | `PerformerLegendMajesticSong` 20 ft sphere, 4d10 psychic + Charmed to end of its next turn, recharge 5 (assumed) |
  | Spy Master | `SpyMasterSmokeBomb` 20 ft sphere, 8d6 poison + Blinded, 1/day (assumed) |
  | Elemental Cataclysm | `CataclysmClingingFlame`, `CataclysmRagingStorm` (60 ft emanations that spare it), `CataclysmFreezingWaves` (90 ft cone, Prone + Speed 0), each recharge 6 |
  | Salamander Inferno Master | `SalamanderInfernoBlast` 30 ft sphere 10d6 fire, recharge 5 |
  | Erinyes | `ErinyesEntanglingRope` 120 ft, 4d6 force + Restrained, recharge 4 |
  | Horned Devil | `HornedDevilInfernalTail` 10 ft, 3d6 necrotic + Infernal Wound (3d6 a turn, CON save ends), recharge 5 |
  | Kraken | `KrakenLightningStrike` 120 ft, 6d10 lightning, recharge 5 |
  | Gulthias Blight | `GulthiasBlightLifeDrain` 30 ft, 4d6 necrotic + Restrained taking 4d6 a turn, recharge 5 |
  | Blob of Annihilation | `BlobRestrainingGlobe` 600 ft, 4d8 acid + Restrained, recharge 5 |
  | Marilith | `MarilithConstrict` 5 ft, 2d10+4 + Restrained, recharge 5 |
  | Aboleth | `AbolethDominateMind` Charmed (new save when damaged), 2/day; Tentacle grapples (escape 14) |
  | Beholder, Death Tyrant | ten `EyeRay…` actions, 120 ft, each recharge 5: Charm, Paralyzing, Fear, Slowing, Enervation, Telekinetic, Sleep, Petrification (Restrained → Petrified), Disintegration 8d8, Death 10d10 |
  | Nalfeshnee | `NalfeshneeTeleport` (120 ft) and `NalfeshneeHorrorNimbus` (15 ft Frightened emanation, recharge 5) |
  | Chuul, Purple Worm, Remorhaz, Roc | weapon grapples on hit (escape 13 / 19 / 17 / 19) |
  | Goristro | first attack pushes 20 ft; Topple mastery for Prone (a CON save the book doesn't have) |
  | Pirate Admiral, Queen Forfallen | first attack Poisoned (Poisoned chosen over Charmed for the Admiral) |
  | Warrior Commander | Sap and Slow masteries |
  | Vampire | nothing new (grapple + Bite drain were there) |
  | Stone Golem | nothing: its Slow needs the Slow spell, which has no effect in the engine |
  | Spore of Moander | nothing: Consume is a swallow |
  | Bandit Crime Lord, Beast of Malar, Baba Lysaga's Creeping Hut | nothing in the notes to add |
  | Haunting Revenant | nothing: it has **no weapons at all** and no notes (data gap) |

- **`control_priority`.** `AbolethDominateMind` after Dominate Person; `EyeRayParalyzing`,
  `EyeRayPetrification`, `EyeRaySleep`, `EyeRayTelekinetic` after Hold Monster;
  `NalfeshneeHorrorNimbus` after Fear. Condition-only features are cast only from that list.
  Because Control comes before Blast in Level 4, the beholders fire their control rays first and
  the damage rays only when those are recharging.
- **Deferred.** `plans/NPC_6B3_DEFERRED.md`: burning and exhaustion riders, restrained-while-
  grappled, the Chuul's poison, swallow/engulf/consume, Fling, three random eye rays, the
  Cataclysm's choice of one event and Swallowing Earth, the Blob's pull, Slow (no effect for
  anyone), Maneuver; plus the Haunting Revenant data gap.
- **Tests.** `test_picks.py`: Wish's list counts every level ≤ 8 catalog entry, monster features
  included, 414 → 444. `test_multiattack_recipes` golden: one new line, the Purple Worm grapples.
  Determinism golden and `test_mob_groups` unchanged. Suite 354/0.
- **Grapples recorded.** Weapon grapples wrote no `condition_on` row (`resolveGrapple`). Now
  `BattleMap::setAgentConditions` records Grappled on (source: the grappler) and off wherever the
  flag changes; `test_grapple_is_recorded`.
- **Bugs filed** in `OPEN_ITEMS.md` §5: Haunting Revenant has no weapons; Slow has no effect.
- **Found along the way.** A smoke probe (`tools/debug/_6b3_probe.py`, untracked) puts each
  changed monster alone against a party: all 19 casters fire their features; weapon riders show
  in the combat log (grapples, pushes).
- **Measures** (arena, seed 1, train split, 16 jobs; `ml_runs/6b3/`, gitignored; before =
  `6b1_ctrl`, 1000 episodes at 92772c4):
  - 1000 episodes: PCs 70.0%, NPCs **25.4%**, draws 4.6% (before 70.6 / 25.3 / 4.1). By group
    type, NPC wins before → after: Dragon 41 → 45%, Aberration 17 → 19%, Undead 14 → 16%,
    Fiend 25 → 24%; the rest within 2 points.
  - Of the 34, 30 appeared in the batch, 16 of those with features; **14 cast them** (Beholder
    136 casts in 18 appearances, Death Tyrant 91 in 10, Erinyes 37, Aboleth 35, Nalfeshnee 19,
    Rusted Wyrm 16, Adult Deep Dragon 14, Performer Legend 12, Gulthias Blight 10 …). Salamander
    Inferno Master (4 appearances) and Spy Master (1) never found a target without allies in
    the area. Haunting Revenant appeared 23 times, unable to attack.
  - Parity (300 each): `level4` NPCs **26.0%**, `l4-macro` **25.3%**, **264/300** paired fights
    the same (6b.2: 26.3 / 26.3, 264).
  - `audit_sample.py 6b3_after -n 20` (`ml_runs/6b3/audit_after.md`): dragons breathe, a Death
    Tyrant fires Paralyzing, Petrification and Sleep rays.

**As built: 6b.4 (2026-12-21, on 4def11b + the features change; 354/0).**
- **Features** (`gui/ml/features.py`, `FEATURE_VERSION` 4; older batches and checkpoints are
  refused). `SPELL_FIELDS` gains `cond_<C>` for Paralyzed, Stunned, Incapacitated, Restrained,
  Frightened, Prone, Charmed, Banished (set by a condition the spell applies or its `fail_into`),
  and `kill_threshold` (Harm spells' `instant_kill_threshold` / 100). Each candidate gains
  `kills_target`: its target's current HP is > 0 and ≤ the threshold. Test:
  `test_spell_features_tell_effects_apart`.
- **Amended 2026-12-21 (user): `FEATURE_VERSION` 5**, after the gate. `condition_gate`
  (`condition_hp_threshold` / 100: Power Word Stun 150, Power Word Pain 100) and a candidate's
  `gate_holds` (target HP > 0 and ≤ the gate). The `bc_l4macro_6k_4de` batch and checkpoint are
  version 4 and no longer load; 6b.5's re-record and retrain pick up version 5.
  The layout landed in 05168dc, but the constant stayed at 4 until 2026-12-22. So the ten
  `spellvals_6k_s{1..10}_05168dc` batches carry the v5 layout while their manifests say
  `"feature_version": 4`. 6b.5 reads no features, so its measurement stands; never train on
  those batches.
- **Batch** `experiments/bc_l4macro_6k_4de/` (same command and seed as `bc_l4macro_6k_b7c`;
  recorded from the uncommitted features change, so the manifest says dirty): NPC wins
  **1536 (25.6%)** / PC 4191 / draws 273 (b7c: 955 / 4834 / 211). 70 s on 16 jobs. Audit:
  `ml_runs/6b4/audit.md` (gitignored).
- **Training** (`train.py` defaults): 140,926 train / 35,332 held-out decisions (b7c-era run:
  107,580 total); Defer 3,828 held out. ~12 min. Train top-1 95.6%.
- **Gate 1 — agreement: 94.1%** held-out (≥ 90% ✓), loss 0.147. By kind: Attack 98.8%
  (n=11030), Kite 96.8% (14951), Defer 92.3% (3828), Blast 87.1% (1076), Heal 84.7% (887),
  Control 83.5% (1336), AoE 71.4% (1225), Support 66.5% (999). By archetype: Melee 98.8%,
  Ranged 97.0%, Controller 88.8%, Blaster 85.7%, HealerSupport 80.2%.
- **Gate 2 — win rate**, 2000 paired held-out seeds: Level 4 NPC wins 25.3%, BC 25.1%, diff
  **−0.25 pts** (95% CI −1.8…+1.3; inside ±3 ✓, and unlike Step 6's first run the CI includes
  0); same winner 85.3%; draws 110 / 94. **PASS.**
- Artifacts (gitignored): `experiments/bc_l4macro_6k_4de.pt`, `.gate.json`; logs in
  `ml_runs/6b4/`. Next: 6b.5, then Step 7 from these weights.

**As built: 6b.5 bonuses + N10 (2026-12-25, on 9bb2a1e).**
- **Bonuses.** The user reviewed the 54 measured per-spell bonuses (`plans/NPC_6B5_REVIEW_HANDOFF.md`,
  `SPELL_ANALYSIS.md`) and accepted them as proposed. They are in
  `gui/npc_automation_config.json` `pc_band_draw.spell_bonus`; unlisted spells keep `bonus` 1.1.
  N9 (the 1000-episode before/after check) was skipped: the user went straight to the re-record.
- **Batch** `experiments/bc_l4macro_6k_9bb/` (6b.4 command and seed, after W8a–c and the
  bonuses; `FEATURE_VERSION` 5): NPC wins **1459 (24.3%)** / PC 4261 / draws 280 (4de: 1536 /
  4191 / 273). Wall 591 s, against 70 s for 4de, because the machine was busy with other work
  (user: ignore).
- **Training** (`train.py` defaults): 137,703 train / 34,102 held-out decisions; train top-1 94.5%.
- **Gate 1 — agreement: 92.9%** held-out (≥ 90% ✓), loss 0.179. By kind: Attack 98.6%,
  Kite 96.6%, Defer 90.7%, Blast 88.6%, Heal 84.2%, AoE 66.8%, Support 64.9%, **Control 62.6%**
  (4de 83.5%: W8 made Level 4's Command word, slot and target choices richer). By archetype:
  Melee 98.6%, Ranged 97.0%, Blaster 83.9%, Controller 80.4%, HealerSupport 78.4%.
- **Gate 2 — win rate**, 2000 paired held-out seeds: Level 4 NPC wins 23.8%, BC 22.3%, diff
  **−1.5 pts** (95% CI −3.0…−0.0); same winner 85.7%; draws 95 / 98. **PASS**, though BC is
  slightly weaker. User (2026-12-25): this makes sense, since PCs have more access to the spells
  that changed; individual encounters will likely need adjusting to raise the difficulty.
- Artifacts (gitignored): `experiments/bc_l4macro_6k_9bb.pt`, `.gate.json`; logs in
  `ml_runs/9bb/`. **Next: Step 7 from these weights.**

### Step 7 — Reinforcement learning (PPO)
- **Amended 2026-12-16 (user): an arms race.** This replaces "`pc_mode=Heuristic` first"
  below. Expect several rounds.
  - Round 0: both sides on Level 4, as tuned by 6b and 6b.5.
  - Round 1: train the **PCs** (PPO) against Level-4 NPCs until the paired eval levels off.
  - Round 2: train the **NPCs** against the frozen Round-1 PC policy (plus Level 4 in the pool,
    so they don't overfit to one opponent).
  - Then alternate, PCs then NPCs, each against the other side's latest policy and a pool of
    past snapshots. This is the existing SelfPlay machinery, with the PC side going first.
  - Stop when a round no longer moves the paired win-rate difference beyond its CI.
  - Every snapshot is kept, so any round's policies can be played or evaluated later.
  - To settle before Round 1: where the PC policy starts. Option one is BC on PC-side Level-4
    decisions, which needs the recorder to write PC-side features (today `decisions` /
    `features` hold the NPC side only). Option two is `--pc-init` from the NPC BC weights.
    Check which works.
  - PC spell choice (e.g. Power Word Kill vs. Hold Person) is learned in the PC rounds. Until
    then it is set by the 6b.1 / 6b.5 bonuses.
- Start from the Step 6 weights. Reward: +1 win / −1 loss / 0 draw, plus a small
  HP-weighted damage-dealt-minus-taken term per round. Team reward is shared across the
  NPC side.
- `pc_mode=Heuristic` first. `SelfPlay` then trains a PC-side policy against a pool of
  past NPC snapshots, so it doesn't overfit to one opponent.
- Checkpoints are evaluated on the held-out set each epoch, and Playback traces of
  sampled episodes are saved for watching.
- **Machinery implemented 2026-11-09 (232/0); nothing trained** (user: train only once Step 3b's
  generated parties give a reasonable spread of PC setups). As built, in `gui/ml/ppo.py` +
  `tests/test_ml_ppo.py`:
  - **Rollouts.** The learning side runs at Level 5 through a `Sampler` that draws from the masked
    softmax (Defer included), seeded per episode, and records features, choice, log-prob, the
    critic's value and the reward potential. All of a side's decisions form one team trajectory.
  - **Reward.** ±1 / 0 terminal, plus `shaping × Δφ` between consecutive team decisions, with φ =
    own HP share − other side's (`arena.side_hp_frac`). It telescopes to the plan's per-round
    dealt-minus-taken term; credit goes to the decision before each change. Default shaping 0.2.
  - **Update.** GAE (γ 0.99 per team decision, λ 0.95), clipped PPO, entropy bonus, KL early stop.
    `EntityPolicy` gained a value head (declared last, so BC init is unchanged; a Step 6 checkpoint
    loads with a fresh one). The first `value_warmup` iterations train the value head only.
  - **SelfPlay.** Sides alternate in blocks of `--block` iterations; at each block start the waiting
    side's weights join its pool (`pool.json`), which also holds `level4`. Each episode's opponent
    is drawn from the pool and run greedily. The arena now supports it: `pc_mode SelfPlay` needs a
    PC policy (`pc_model` / `pc_policy_factory`, `--pc-model`); PCs then run at Level 5 and one
    dispatcher hands each decision to its side's rank. SelfPlay with no PC policy is refused (it
    used to stub to Heuristic). New NPC policy name `ppo` (= `bc`: a checkpoint, greedy).
  - **Eval** every `--eval-every` iterations: greedy, held-out, paired seeds against the same fights
    with that side at Level 4 (cached once per run as `baseline_eval.json`). Each evaluated
    checkpoint is kept (`<side>_it<N>.pt`), the best by paired diff is `<side>_best.pt`, and the first
    `--eval-traces` fights are Playback traces in `traces/it<N>/`.
  - `policy.load`'s cache is keyed by mtime too, since `*_latest.pt` is rewritten each iteration.
  - **Not built:** resuming a run (optimizer state isn't saved).
  - CLI: `python3 gui/ml/ppo.py --init ml_runs/bc.pt --out ml_runs/ppo_h --iterations 200 --jobs 16`;
    SelfPlay adds `--pc-mode SelfPlay --pc-init …`.

### Step 8 — Distill to per-archetype trees
- For each archetype, fit a `DecisionTreeClassifier` (depth-capped, about 8–12) on
  (engineered features → teacher's ranked actions). Features come from the entity tokens,
  aggregated: nearest enemy by threat, lowest-HP ally, count of enemies in the AoE
  template, the concentrating enemy, and so on.
- Export to JSON (`gui/npc_models/<archetype>.json`); the C++ evaluator loads it. Trees
  are diff-able and DM-readable, and a `tools/print_tree.py` renders them as if/then text.
- Report the win-rate gap between tree and teacher per archetype.

### Step 9 — Levels 5/6 + evaluation tournament
- Level 5 = trees distilled from the `Heuristic`-PC teacher. Level 6 = trees distilled
  from the `SelfPlay`-hardened teacher.
- `tools/tournament.py`: paired-seed held-out evaluation → win rate per level pair, broken
  down by archetype mix and CR, with confidence intervals.
- **Gate (D6):** Level 5 beats Level 4 by ≥ X points.
- GUI: Levels 5/6 become selectable without clamping once model files exist.

### Step 10 — Learning from human play (later)
- Live sessions with a "log for training" toggle append `Human`-mode trajectories. An
  offline fine-tune → redistill → tournament gate cycle runs before any new trees ship.

---

## Open items for review
1. ~~X in D6~~ → 30 points (D6).
2. ~~Level 5/6 split~~ → keep it (D11).
3. ~~Scenario sources~~ → both (D12); the role table above is awaiting the user's check.
4. ~~Trace retention~~ → 1-in-10 sample (D13).
5. ~~Party template proportions and the 75/25 split~~ → 75/25 accepted; templates revised by the user.
6. ~~Step 5b, S1–S10~~ → frozen 2026-12-14 (S4/S7 amended: buffing never stops the advance).
7. ~~Step 5b pre-coding findings~~ → A1–A5 agreed 2026-12-14 (amend S2–S5).
   Step 5b complete 2026-12-14; S10 re-measures recorded under 5b.4.
8. **Follow-up (from A4):** automated turns should fly when they have a fly speed. Dragon
   Wings and Revelation in Flesh rejoin the buff phase once they do.
