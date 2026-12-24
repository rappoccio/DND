# How automated creatures decide what to do

This page explains, in plain terms, how the program plays a creature when the DM lets it
act on its own. It covers monsters and NPCs, and the generated player characters the
headless arena uses for its fights. It is written from the engine's source code, so it
describes what the program does, not what an ideal player would do. Where the behavior is
a known weakness, the page says so.

> **Status: draft (2026-12-22).** Written for the win-probability plan
> (`plans/WIN_PROB_PLAN.md`), which predicts creatures' choices from these rules. Check it
> against play and correct it where it is wrong.

## 1. Difficulty levels

Each automated creature has a **difficulty level**, set by the DM:

| Level | What runs |
|---|---|
| 0 | **Manual.** The strategy the DM picked for that creature in its configuration. |
| 1 | Everyone fights **Simple**: walk to the nearest enemy and attack it. |
| 2 | Ranged creatures keep their distance and shoot. Casters do the same. |
| 3 | As 2, and casters cast an area damage spell whenever one would catch an enemy. |
| 4 | The full rule set below: healing, control, support, buffs, cantrips, hiding. |
| 5, 6 | Reserved for the learned policies. Until they are trained, these run Level 4 and the log says so once. |
| 7 | *Planned:* the win-probability planner (section 8, `plans/WIN_PROB_PLAN.md`). |

Melee creatures play Simple at every level.

## 2. What kind of creature is it?

The program sorts every creature into a **role**, and casters further into an
**archetype**:

- **Caster:** it knows at least one combat spell. Utility spells such as *Detect Magic*
  and *Mage Hand* don't count; the list is `classification_ignore_spells` in
  `gui/npc_automation_config.json`.
- **Ranged:** not a caster, and it has a ranged weapon.
- **Melee:** everything else.

A caster's archetype comes from counting its known spells:

- **Blaster:** area damage spells.
- **Controller:** spells on the control list (section 6).
- **Healer/Support:** healing spells, and buffs that give a named condition (*Bless*, *Aid*).

The largest count wins. A tie goes to the higher total spell level, then to the order
Blaster, Controller, Healer/Support. The archetype uses the spells the creature *knows*,
not the ones it has slots left for, so it doesn't change as slots run out.

## 3. Whom does it attack?

**"Attackable"** means an enemy that is in play, above 0 HP, not unconscious, and not
hidden from the creature by darkness it can't see through. Untouchable creatures (for
example Strahd while phased) are excluded.

| Situation | Target |
|---|---|
| A plain attack (Simple, melee) | The **nearest** attackable enemy; a tie goes to the one with the **lowest HP**. |
| The nearest enemy can't be reached (walled off, boxed in) | The nearest enemy it *can* reach this turn, so it doesn't waste the turn dashing at a target it can't get to. |
| A ranged creature (kiting) | The attackable enemy with the **lowest HP**, ties to the nearest. Focus fire. |
| A single-target control spell | The enemy in range and line of sight where it **denies the most**: the chance it fails (1 − its save chance; the hit chance for an attack spell) × its **damage per round**, ties to the lowest HP, then the nearest. An enemy with Legendary Resistance left counts as a certain save. |
| *Hold Person* and other spells limited to some creature types | Only enemies of those types. |
| *Wall of Force* as a dome | The enemy with the **most HP left**, then the larger maximum HP, then the nearer. |
| An area spell | The aim point that catches the most enemies after subtracting allies caught (unless the spell spares allies). A tie goes to the higher-damage spell. |
| A heal | Allies at 0 HP first, then the ally missing the most HP. |
| A buff | Allies who don't have it yet, preferring allies already in melee. |

**Damage per round** (for control targets): what the enemy is expected to deal with its
Action this round, averaged over the creatures it fights. It is the better of its weapon
turn (its multiattack, or its attacks with its best weapon; each swing is the hit chance ×
the average damage plus the crit chance × the dice again) and its best damage spell times
the chance it lands. An enemy that can't act (Incapacitated, Paralyzed, Stunned,
Unconscious) scores 0, so control isn't spent on it.

## 4. How does it move?

- **Melee:** to the reachable cell, within its movement this turn, that lets it attack
  with the fewest steps. That keeps opportunity attacks to a minimum. If no attack cell is
  in reach, it moves as close as it can, and may Dash.
- **Kiting (ranged):** to the in-range cell that is **farthest from the nearest enemy**,
  ties to the fewest steps.
- **Hiding (ranged with stealth tools, Level 4):** the least movement that gets range and
  line of sight. After attacking it goes back to cover and Hides, or turns invisible again
  if it has the spell.
- A creature that can only fly or swim moves that way.

## 5. What does it do on its turn? (Level 4)

Turn by turn, in this order:

1. **Can't act.** Down, dead, or a creature like an Invoke Duplicity illusion: the turn
   ends.
2. **Commanded to Flee:** it spends the whole turn running from the caster.
3. **Caught in a Forcecage:** it tries to teleport out if it can; otherwise the turn is
   lost.
4. **Turn-start class features**, when the creature has them: Steps of the Fey, Wild
   Shape, Invoke Duplicity, Mantle of Inspiration, Preserve Life, Bastion of Law. The last
   two use the Action, and the turn ends after them.
5. **Buff first.** If no enemy is adjacent yet but the fight is one full move (or one shot)
   away, it casts its best self-buff: the highest-level spell first, class features after.
   Healers skip this step.
6. **Recharge breath.** A monster whose breath weapon (or another recharge area attack)
   is ready uses it whenever it would catch an enemy.
7. **Pick a strategy.** Melee creatures fight Simple. Ranged creatures Hide if they have
   stealth tools; otherwise they kite. Casters go down this list and take the **first item
   that has something to do**:
   1. **Heal**, if an ally is at 0 HP or below half its HP (`heal_threshold_fraction`).
   2. **Control**, the first spell on the control list (section 6) that it can cast and
      that has a target. It never drops a concentration spell to cast another.
   3. **Support**, a buff an ally doesn't yet have.
   4. **Area damage**, if a spell would catch an enemy.
   5. **Cantrip**, a damage spell that spends no slot, in place of a weapon.
   6. **Weapon attack**, otherwise.

   If its spell has no target in range, a caster moves toward one, then casts.
8. **Spare Bonus Action.** If the turn left it unused: Healing Light, War Priest, a
   Soulknife's second blade, Bardic Inspiration, or commanding a Beast Master's companion.

**Reactions:** the creature takes the first reaction the engine offers (an opportunity
attack, *Shield*, and so on).

**Slot level:** an automated cast (Level 4, a script, the band) picks its slot this way:
- **A spell that gains targets when upcast** (*Command*, *Hold Person*, *Banishment*): the
  **lowest slot that covers every valid enemy in range**. A Wizard 9 facing three Humanoids
  casts *Hold Person* from a 4th-level slot and holds all three; facing one, it uses a 2nd.
  If no slot left covers them all, it uses the highest slot left. Level 4 holds the target
  it picked plus the other valid enemies by the same value (then lowest HP, then nearest),
  up to the slot's count.
- **Anything else**, including a spell that gains dice when upcast: the **lowest slot** it
  can use.

The learned policy also gets an "upcast" option for each such spell at the **highest** slot
left, and a script step with `"upcast": "max"` takes it.

**Command:** an automated cast (Level 4, a script, the band, Mantle of Majesty) picks the
word for each target, first match wins:
1. **Drop**, if the target's best attack is a held weapon. Natural attacks (a bite, a
   claw) can't be dropped. The weapon stays on the ground: automated creatures never pick
   items up.
2. **Grovel** (Prone), if the target is in melee reach of one of the caster's allies, so
   their melee attacks get advantage. Skipped if it is already Prone.
3. **Flee**, if the target is in the caster's own melee reach.
4. Otherwise **Approach** or **Halt**, a coin flip.

When the DM casts it, the DM picks the word.

## 6. The control list

The Control step casts the **first** spell on this list that the creature can cast and
that has a target. The list is `control_priority` in `gui/npc_automation_config.json`:

Power Word Stun, Imprisonment, Symbol, Divine Word, Wall of Force, Forcecage, Maze,
Banishment, Dominate Monster, Dominate Person, (Aboleth) Dominate Mind, Flesh to Stone,
Irresistible Dance, Polymorph, Hideous Laughter, Staggering Smite, Eyebite, Hold Vampires,
Hold Person, Hold Monster, the Beholder eye rays (Paralyzing, Petrification, Sleep,
Telekinetic), Command, Ensnaring Strike, Hypnotic Pattern, Mass Suggestion, Fear,
(Nalfeshnee) Horror Nimbus, Charm Person, Sleep, Black Tentacles, Grasping Vine, Sleet
Storm, Hunger of Hadar, Disruption, Thunderous Smite, Entangle, Web, Grease.

## 7. Generated player characters (arena only)

In the headless arena the PCs are automated too:

1. **Turn script.** Each generated PC follows its subclass's script
   (`pc_templates.json` → `scripts`). The first step whose conditions hold, and that has
   a legal action, is taken.
2. **Level 4.** With no matching step, it does what Level 4 would do (section 5).
3. **The band draw.** If the PC can cast spells from its current level band, it makes a
   weighted random choice between the action from 1–2 and each of those spells. The
   weights are `pc_band_draw` in `gui/npc_automation_config.json`. When a band spell wins:
   - **Area spell:** the aim that catches the most enemies.
   - **Heal:** the ally with the lowest share of HP left, but only one below half HP.
   - **Buff:** the ally with the most attacks, then the most HP, other than itself.
   - **A single-target save spell** (*Command*, *Hold Person*, *Banishment*): the enemy
     where it denies the most, as for Level 4 control (section 3): P(fail) × its damage per
     round, ties to the lowest HP. Legendary Resistance left counts as a certain save.
   - **Anything else:** the enemy with the **most HP left**.
   - **Slot level:** the rule above. A band *Hold Person* is upcast to cover every
     valid enemy in range.

**Not modelled in the arena:** legendary actions, Keeper of Souls, Tides of Chaos on
initiative, and the extra first-round turn from Thief's Reflexes. In the live game the DM
runs legendary actions from the initiative menu.

## 8. Level 7 (planned): scoring a turn

> Planned, not built. The design is in `plans/WIN_PROB_PLAN.md`.

At Level 7, a creature lists everything it could do this turn: every action, target, slot
level and Command word. For each choice it **forecasts the next $M$ rounds**, with every
other creature acting by the rules in sections 3–7. It then takes the choice with the
highest **score**.

### What the score counts

For each creature $c$, two things at round $M$:

- $h_c$, the **fraction of its HP lost**:
  $h_c = 1 - \dfrac{\min(H_c + T_c,\; H_c^{\max})}{H_c^{\max}}$,
  where $H_c$ is its HP, $T_c$ its temporary HP and $H_c^{\max}$ its maximum. Healing
  lowers $h_c$. Healing past the maximum does nothing.
- $d_c$, whether it is **out**: one minus the chance that it can act on its turn in the
  next round ($M+1$).
  - At 0 HP or dead: 1.
  - Held, Paralyzed, Stunned, Unconscious, Petrified, Banished, Forcecaged, or Dominated
    (out for its own side): the chance the effect is still on when its next turn comes.
    That is 0 if the effect runs out first or its caster is down. For a concentration
    spell, it is the chance the caster keeps concentration until then.
  - Otherwise 0. *Command* lasts one turn, so it is over by then. It still counts,
    through the turn the creature lost inside the forecast.

Its **value** mixes the two:

$$
v_c = \alpha\, h_c + (1-\alpha)\, d_c
$$

A held creature at full HP is worth $1-\alpha$; a creature at 0 HP is worth 1.

Each creature is **weighted** by how much it swings the fight each round: $w_c$ is the HP
it is expected to **remove** from the other side (damage), **restore** to its own
(healing), or **deny** the other side (control: the chance a target fails the save, times
the target's damage per round, times the rounds the effect is expected to last within
$M$). Its action and its bonus action each count their best option, and the two are
added. Healing and control are capped by the slots it has left. A creature concentrating
on a hold adds the damage of the creatures it holds. The weight is divided by the average
for its side, so the average weight on each side is 1. A creature with none of the three
gets a minimum of 1 HP per round.

Within the forecast, the heals and holds that happen are already counted, because every
creature acts by its real rule. The weight is what counts the rounds **after** the
horizon. Dropping a healer ends all its later healing, and dropping a controller ends its
later holds.

The **score** counts the other side's losses and subtracts its own, scaled by $\lambda$:

$$
S \;=\; \sum_{\text{enemies } e} \tilde w_e\, \mathbb{E}[v_e]
\;-\; \lambda \sum_{\text{allies } a} \tilde w_a\, \mathbb{E}[v_a]
$$

The expectation $\mathbb{E}$ averages over the ways the dice can fall. The forecast keeps
the outcomes of saving throws (and of creatures dropping) **as separate branches**, scores
each branch, and then averages. A held enemy is then held *and* takes crits *and* deals no
damage, all together.

The difficulty setting sets $\alpha$ and $\lambda$:

| Difficulty | $\alpha$ | $\lambda$ | Plays like |
|---|---:|---:|---|
| Easy | 0.6 | 0.5 | Spreads damage around, careless of its own side |
| Normal | 0.4 | 1.0 | Balanced |
| Hard | measured | measured | The best values found in testing |

(The Easy and Normal values are placeholders until testing.)

### The party and monsters used in the examples

All five examples use level-5 characters (proficiency +3) and 2024 *Monster Manual* stat
blocks, except the **Adept** and the **Acolyte**, which are made up for Examples 4 and 5. "avg" is the average damage on a hit; "crit" is the average on a critical hit,
which rolls the damage dice twice and adds the modifier once. Damage within a hit or crit
is taken at its average.

| Creature | HP | AC | Attacks and saves |
|---|---:|---:|---|
| **Fighter 5** (Str 18, Con 14, Wis 10; chain mail, Defense style) | 44 | 17 | 2 × greatsword +7, $2d6+4$: avg = 11, crit = 18. **Graze** mastery: a miss still deals 4 (the Str modifier). Wisdom save +0. |
| **Wizard 5** (Int 18, Dex 14, Con 14) | 32 | 12 | *Chromatic Orb* (2nd-level slot), spell attack +7, $4d8$: avg = 18, crit = 36. *Hold Person* (2nd-level slot), save DC 15. |
| **Cleric 5** (Wis 18, Con 14; chain mail and shield) | 38 | 18 | *Guiding Bolt* (1st-level slot), spell attack +7, $4d6$: avg = 14, crit = 28. *Cure Wounds* (1st-level slot), $2d8+4$: avg = 13. |
| **Ogre** (CR 2) | 68 | 11 | Greatclub +6, $2d8+4$: avg = 13, crit = 22. |
| **Goblin Minion** (CR 1/8) | 7 | 12 | Dagger +4, $1d4+2$: avg = 4.5, crit = 7. |
| **Guard Captain** (CR 4, humanoid) | 75 | 16 | Multiattack: 2 × longsword +6, $2d10+4$: avg = 15, crit = 26. Wisdom save +2. |
| **Adept** (made up) | 22 | 12 | *Fire Bolt* +5, $1d10$: avg = 5.5, crit = 11. *Hold Person*, save DC 13, two 2nd-level slots left. |
| **Acolyte** (made up) | 11 | 13 | Mace +4, $1d6+2$: avg = 5.5, crit = 9. *Cure Wounds* $2d8+2$: avg = 11, two 1st-level slots left. |

**The attack roll.** Each attack has three outcomes: miss, hit, crit. An attack at $+b$
against AC $A$ lands (hit or crit) on a d20 roll of $A-b$ or more, so with probability
$p = (21 - A + b)/20$. The crit chance is $c = 0.05$ (a natural 20). One attack deals

$$
\mathbb{E}[\text{dmg}] = (1-p)\,D_{\text{miss}} + (p - c)\,D + c\,D_{\text{crit}},
$$

where $D_{\text{miss}}$ is 4 for the Fighter's Graze and 0 for everything else here. The
crit chance is the player's lever. A Champion's Improved Critical makes $c = 0.10$;
advantage makes $p \to 1-(1-p)^2$ and $c \to 1-(1-c)^2 = 0.0975$; a paralyzed target
turns every landed attack within 5 feet into a crit (Example 2). The forecast uses
whatever $p$ and $c$ the engine reports for that attack.

### Example 1: weights, crits, and taking out the trash

Take $\alpha = 0.4$. Assume, to keep it short, that both choices leave the party's side
the same, so only the enemy term differs.

**The sides.**

| Side | Creature | HP | AC | Expected damage per round | Weight |
|---|---|---:|---:|---:|---:|
| Party | Fighter | 44/44 | 17 | 20.6 vs the Ogre, 19.9 vs the Goblin | 1 (alone) |
| Enemy | Ogre | 68/68 | 11 | 6.95 | 1.57 |
| Enemy | Goblin Minion | 7/7 | 12 | 1.93 | 0.43 |

- **Enemies, against the Fighter's AC 17.** The Ogre lands with $p = 0.50$:
  $0.45 \times 13 + 0.05 \times 22 = 6.95$. The Goblin lands with $p = 0.40$:
  $0.35 \times 4.5 + 0.05 \times 7 = 1.93$. They average 4.44, which gives the weights.
- **The Fighter, against the Ogre's AC 11:** $p = 0.85$ (miss 0.15, hit 0.80, crit 0.05),
  $0.15 \times 4 + 0.80 \times 11 + 0.05 \times 18 = 10.3$ per attack. **Against the
  Goblin's AC 12:** $p = 0.80$ (miss 0.20, hit 0.75, crit 0.05). A hit or crit kills it.

**A: both attacks at the Ogre.** Expected damage $2 \times 10.3 = 20.6$, so
$h = 20.6/68 = 0.303$ and $v = 0.4 \times 0.303 = 0.121$. Score
$1.57 \times 0.121 = \mathbf{0.190}$.

**B: attack the Goblin; once it drops, the second attack goes to the Ogre.**

| Branch | P | Goblin | Ogre |
|---|---:|---|---|
| 1st attack lands | 0.80 | down | 2nd attack: expected 10.3 |
| 1st misses (Graze 4, Goblin at 3/7) | 0.20 | 2nd attack: a hit kills it, and so does a miss's Graze: down | untouched |

The Goblin goes down in every branch: Graze makes the kill certain. Goblin: $v = 1$,
weighted $0.434$. Ogre: expected damage $0.80 \times 10.3 = 8.24$, $h = 0.121$,
$v = 0.048$, weighted $0.076$. Total $\mathbf{0.510}$.

Killing the Goblin wins, even though the Ogre deals more than three times its damage: a
certain kill removes a creature, and all its future actions, from the fight. That is the
ordinary right play, and it is why area spells such as *Fireball* are so strong against a
cluster of weak creatures: each one caught moves its own $h$ toward 1 and has a good
chance of $d = 1$.

**If the Ogre is at 22/68**, two hits kill it ($11 + 11$), and so does a crit plus a Graze
($18 + 4$), but a hit plus a Graze ($15$) does not:

- **A:** kills with $0.85^2 + 2 \times 0.05 \times 0.15 = 0.7375$, $v = 1$. Hit and miss,
  $2 \times 0.80 \times 0.15 = 0.24$: 7 HP left, $v = 0.359$. Two misses, $0.0225$: 14 HP
  left, $v = 0.318$. $\mathbb{E}[v] = 0.831$, weighted **1.301**.
- **B:** Goblin $0.434$. Ogre, second attack in the 0.80 branch: miss $0.15 \times 0.294$,
  hit $0.80 \times 0.335$, crit $0.05 \times 0.376$, together $0.331$; otherwise untouched,
  $0.271$. $\mathbb{E}[v] = 0.319$, weighted $0.500$. Total **0.934**.

Now A wins: a 74% chance of removing the Ogre's 6.95 damage a round outweighs a certain
kill of a Goblin that deals 1.93. Against a fresh Ogre the trash goes first; against a
nearly dead one, finish the Ogre. The Ogre's already-lost HP appears in both scores; only
the change matters. Damage that kills nobody still counts: 20.6 expected damage to the
full-HP Ogre scores 0.190, not 0.

### Example 2: *Hold Person*

One round ahead ($M = 1$), $\alpha = 0.4$, $\lambda = 1$. Turn order: Wizard, Fighter,
Guard Captain.

**The sides.**

| Side | Creature | HP | AC | Expected damage per round | Weight |
|---|---|---:|---:|---:|---:|
| Party | Wizard | 32/32 | 12 | 11.7 (*Chromatic Orb*; *Hold Person* would deny 9.7) | 0.81 |
| Party | Fighter | **15/44** | 17 | 17.1 | 1.19 |
| Enemy | Guard Captain | 75/75 | 16 | 16.1 | 1 (alone) |

- **Party, against the Captain's AC 16:** $p = 0.60$ (miss 0.40, hit 0.55, crit 0.05).
  Fighter $2 \times (0.40 \times 4 + 0.55 \times 11 + 0.05 \times 18) = 17.1$; Wizard
  $0.55 \times 18 + 0.05 \times 36 = 11.7$. They average 14.4, which gives the weights.
- **Captain, against the Fighter's AC 17:** each longsword lands with $p = 0.50$, and
  either one drops the Fighter at 15 HP. It drops with $1 - 0.5^2 = 0.75$; otherwise it
  stays at 15/44, $h = 0.659$, $v = 0.264$. So if the Captain acts, the Fighter's
  $\mathbb{E}[v] = 0.75 + 0.25 \times 0.264 = 0.816$. On its turn the Captain attacks the
  nearest creature, the Fighter.
- **The save:** Wisdom +2 against DC 15 fails on 1–12, probability 0.60.
- **The Wizard's weight** takes the better of its two options. *Hold Person* denies
  $0.60 \times 16.1 \times 1 = 9.7$ (one round within $M = 1$), less than the Orb's 11.7,
  so the weight is the Orb's. At $M = 3$ the hold would last
  $1 + 0.6 + 0.36 = 1.96$ rounds and deny 18.9, and the hold would set the weight.
- **Both Wizard spells use a 2nd-level slot**, so the choice costs the same either way.
  *Chromatic Orb*'s leap to a second target (when two of its d8s match) never applies
  here: the Captain is the only enemy. No combination of these attacks reaches 75 (the
  most is $36 + 18 + 18 = 72$), so the Captain stays up in every branch.

**A: *Chromatic Orb*.** Expected damage to the Captain $= 11.7 + 17.1 = 28.8$, so
$h = 0.384$ and $v = 0.154$. Then the Captain attacks the Fighter.

$$
S_A = 0.154 - 1.19 \times 0.816 = \mathbf{-0.815}
$$

**B: *Hold Person*.** Branches on the save. A paralyzed target is attacked with
advantage, so each Fighter attack lands with $1 - 0.4^2 = 0.84$, and every one that lands
within 5 feet is a crit: $0.16 \times 4 + 0.84 \times 18 = 15.76$ per attack.

A held Captain repeats the save at the end of its own turn, still in round 1, and fails
again with 0.60. If it fails, is it out for round 2? Round 2 goes Wizard, Fighter,
Captain. No enemy acts before the Captain to break the Wizard's concentration, so the hold
is still on when the Captain's turn comes: $d = 1$, and $v = 0.4 \times 0.420 + 0.6 =
0.768$. If it saves, it acts in round 2: $d = 0$.

| Branch | P | Damage to the Captain | Captain $v$ | Fighter $v$ |
|---|---:|---|---:|---|
| Held, fails its end-of-turn save | 0.36 | $2 \times 15.76 = 31.5$, $h = 0.420$; still held, $d = 1$ | 0.768 | the Captain can't act: 0.264 |
| Held, makes its end-of-turn save | 0.24 | the same; free next round, $d = 0$ | 0.168 | 0.264 |
| Saved | 0.40 | $17.1$, $h = 0.228$ | 0.091 | attacked as in A: 0.816 |

Captain: $\mathbb{E}[v] = 0.36 \times 0.768 + 0.24 \times 0.168 + 0.40 \times 0.091 =
0.353$. Fighter: $\mathbb{E}[v] = 0.60 \times 0.264 + 0.40 \times 0.816 = 0.485$.

$$
S_B = 0.353 - 1.19 \times 0.485 = \mathbf{-0.222}
$$

*Hold Person* wins by 0.593. Three things carry it. The held branch turns every landed
attack into a crit, which nearly doubles the Fighter's damage (31.5 against 17.1), so the
lost *Chromatic Orb* damage is more than made back. The Captain loses its turn, so the
Fighter isn't dropped. And 36% of the time the Captain is still held going into round 2,
which the out gate counts: that is 0.216 of the margin. The 2-round HP measure in
`SPELL_ANALYSIS.md` sees the first and misses the other two.

### Example 3: heal or attack? ($\lambda$ decides)

One round ahead, $\alpha = 0.4$. Turn order: Cleric, Ogre, Fighter.

**The sides.**

| Side | Creature | HP | AC | Expected damage per round | Weight |
|---|---|---:|---:|---:|---:|
| Party | Cleric | 38/38 | 18 | 13 (*Cure Wounds*; *Guiding Bolt* deals 12.6) | 0.77 |
| Party | Fighter | **0/44, down** | 17 | 20.6 | 1.23 |
| Enemy | Ogre | **14/68** | 11 | 6.95 vs the Fighter, 6.3 vs the Cleric | 1 (alone) |

- **Party, against the Ogre's AC 11:** $p = 0.85$. *Guiding Bolt*:
  $0.80 \times 14 + 0.05 \times 28 = 12.6$, and either result kills the Ogre at 14. The
  Fighter: $2 \times 10.3 = 20.6$ (Example 1).
- **The Cleric's weight** takes the better of its action options: *Cure Wounds* restores
  13, more than *Guiding Bolt*'s 12.6, so it counts 13. The two weights average 16.8.
- **Out at round 2.** The Fighter at 0 HP counts as out ($d = 1$) even though the Cleric
  could heal it in round 2: healing after the horizon isn't forecast.
- **The Ogre** attacks the nearest attackable enemy, ties to the lowest HP (section 3). A
  downed Fighter isn't attackable, so it attacks the Cleric; a Fighter back on its feet at
  13 HP is the lower-HP target, so it attacks the Fighter. Against the Fighter's AC 17 it
  lands with 0.50, and either a hit (13) or a crit (22) drops the Fighter again. Against
  the Cleric's AC 18 it lands with 0.45: $0.40 \times 13 + 0.05 \times 22 = 6.3$, so
  $h = 6.3/38 = 0.166$.

**A: *Cure Wounds* on the Fighter.** The Fighter is back up at 13/44. The Ogre goes next:

| Branch | P | Fighter | Ogre |
|---|---:|---|---|
| Ogre lands | 0.50 | down again, $v = 1$ | untouched, 14/68, $v = 0.318$ |
| Ogre misses | 0.50 | 13/44, $v = 0.282$; attacks | down unless both attacks miss ($0.0225$: Graze $4+4$, 6/68, $v = 0.365$) |

- Ogre: $\mathbb{E}[v] = 0.5 \times 0.318 + 0.5 \times (0.9775 + 0.0225 \times 0.365) =
  0.652$.
- Fighter: $\mathbb{E}[v] = 0.5 + 0.5 \times 0.282 = 0.641$, weighted $0.786$. The Cleric
  isn't attacked.

$$
S_A = 0.652 - 0.786\,\lambda
$$

**B: *Guiding Bolt* at the Ogre.** It kills with 0.85 (its advantage rider goes unused:
nobody attacks after). The Fighter stays down, $v = 1$.

- Ogre: $\mathbb{E}[v] = 0.85 + 0.15 \times 0.318 = 0.898$.
- The Ogre survives with 0.15 and attacks the Cleric: $\mathbb{E}[v] = 0.4 \times 0.15
  \times 0.166 = 0.010$.
- Allies, weighted: $1.23 \times 1 + 0.77 \times 0.010 = 1.234$.

$$
S_B = 0.898 - 1.234\,\lambda
$$

The two are equal at $\lambda^\ast = 0.246 / 0.448 \approx 0.55$:

| $\lambda$ | $S_A$ (heal) | $S_B$ (attack) | Choice |
|---:|---:|---:|---|
| 0.2 | 0.495 | 0.651 | attack |
| 0.5 (Easy) | 0.259 | 0.281 | attack |
| 1.0 (Normal) | −0.134 | −0.336 | heal |

The heal is a gamble: the Ogre acts before the Fighter and drops it again half the time.
A creature that weighs its own side less than about half (Easy) takes the 85% kill; at
Normal it picks the Fighter up. A Fighter with a higher AC would tip it further toward the
heal.

### Example 4: an enemy that can hold you

The Fighter alone (weight 1) against an Ogre and an **Adept** that casts *Hold Person*.
One round ahead, $\alpha = 0.4$, $\lambda = 1$. Turn order: Fighter, Adept, Ogre. On its
turn the Adept casts *Hold Person* at the Fighter (section 3: control goes where it denies the
most, and the Fighter is the only enemy). Then the Ogre attacks the Fighter.

**The sides.**

| Side | Creature | HP | AC | Expected swing per round | Weight | Damage-only weight |
|---|---|---:|---:|---:|---:|---:|
| Party | Fighter | 44/44 | 17 | 20.6 vs the Ogre | 1 (alone) | 1 |
| Enemy | Ogre | 68/68 | 11 | 6.95 | 0.72 | 1.43 |
| Enemy | Adept | 22/22 | 12 | 12.4 (*Hold Person*) | 1.28 | 0.57 |

- **The Adept's weight.** *Fire Bolt* against AC 17 lands with 0.45:
  $0.40 \times 5.5 + 0.05 \times 11 = 2.75$. *Hold Person* against the Fighter's Wisdom +0
  fails on 1–12, 0.60, and denies the Fighter's 20.6 for one round:
  $0.60 \times 20.6 \times 1 = 12.4$. The better of the two is 12.4. Counting damage alone
  it would be 2.75.
- **The Fighter held.** The Ogre attacks with advantage, $1 - 0.5^2 = 0.75$, and every
  hit within 5 feet is a crit (22): expected 16.5, $h = 0.375$. The Fighter's next turn is
  the first of round 2, before its first end-of-turn save, so it is still held: $d = 1$,
  $v = 0.4 \times 0.375 + 0.6 = 0.750$.
- **The Fighter not held:** the Ogre's 6.95, $h = 0.158$, $v = 0.063$. Nothing here can
  drop the Fighter (22 at most).
- **The Fighter against the Adept's AC 12:** miss 0.20, hit 0.75, crit 0.05. Two attacks
  kill it (22 HP) when both land ($0.64$) or on a crit plus a Graze ($2 \times 0.05 \times
  0.20 = 0.02$): 0.66. A hit and a miss (0.30) leaves it at 7/22; two misses (0.04) at
  14/22. A wounded Adept still casts.

**A: both attacks at the Ogre.** The Ogre takes 20.6, $v = 0.121$. The Adept, untouched,
casts. Fighter: $\mathbb{E}[v] = 0.60 \times 0.750 + 0.40 \times 0.063 = 0.475$.

$$
S_A = 0.72 \times 0.121 - 0.475 = \mathbf{-0.388}
$$

**B: both attacks at the Adept.**

| Branch | P | Adept $v$ | Fighter $v$ |
|---|---:|---:|---|
| Adept dead | 0.66 | 1 | the Ogre's attack only: 0.063 |
| Adept at 7/22, casts | 0.30 | 0.273 | 0.475, as in A |
| Adept at 14/22, casts | 0.04 | 0.145 | 0.475 |

Adept: $\mathbb{E}[v] = 0.748$. Fighter: $\mathbb{E}[v] = 0.66 \times 0.063 + 0.34 \times
0.475 = 0.203$. The Ogre is untouched.

$$
S_B = 1.28 \times 0.748 - 0.203 = \mathbf{0.754}
$$

Going for the Adept wins by 1.14. With damage-only weights it still wins, by 0.52
($-0.302$ against $0.221$), because the forecast sees the hold land inside the round. The
swing weight doubles the margin. It is what decides the cases the forecast can't see: a
hold that would come after the horizon, or an Adept already concentrating on a hold that
killing it would end.

### Example 5: an enemy that can heal

The Fighter alone (weight 1) against an Ogre at **22/68** and an **Acolyte** that heals.
One round ahead, $\alpha = 0.4$, $\lambda = 1$. Turn order: Fighter, Acolyte, Ogre. The
Acolyte heals an ally below half HP, the one missing the most HP (sections 3 and 5): the Ogre, by
11. If the Ogre is dead, it hits the Fighter with its mace instead.

**The sides.**

| Side | Creature | HP | AC | Expected swing per round | Weight | Damage-only weight |
|---|---|---:|---:|---:|---:|---:|
| Party | Fighter | 44/44 | 17 | 20.6 vs the Ogre | 1 (alone) | 1 |
| Enemy | Ogre | 22/68 | 11 | 6.95 | 0.77 | 1.49 |
| Enemy | Acolyte | 11/11 | 13 | 11 (*Cure Wounds*) | 1.23 | 0.51 |

- **The Acolyte's weight.** The mace against AC 17 lands with 0.40:
  $0.35 \times 5.5 + 0.05 \times 9 = 2.375$. *Cure Wounds* restores 11, and two slots
  cover the one round. The better of the two is 11.
- **The Fighter against the Acolyte's AC 13:** miss 0.25, hit 0.70, crit 0.05. Any attack
  that lands kills it (11 HP). A miss grazes it to 7/11, and then the second attack kills
  it if it lands; two misses leave it at 3/11. If the first attack kills it, the second
  goes to the Ogre.
- **Against the Ogre at 22/68:** as in Example 1, two attacks kill it with 0.7375, leave it
  at 7/68 with 0.24 and at 14/68 with 0.0225.

**A: both attacks at the Ogre.**

| Branch | P | Ogre | Fighter $v$ |
|---|---:|---|---|
| Ogre dead | 0.7375 | $v = 1$ | the Acolyte's mace: 0.022 |
| Ogre at 7/68 | 0.24 | healed to 18/68, $v = 0.294$ | the Ogre's attack: 0.063 |
| Ogre at 14/68 | 0.0225 | healed to 25/68, $v = 0.253$ | 0.063 |

The Ogre's $\mathbb{E}[v] = 0.814$. The Acolyte is untouched. Fighter: $\mathbb{E}[v] =
0.033$.

$$
S_A = 0.77 \times 0.814 - 0.033 = \mathbf{0.598}
$$

**B: the Acolyte first; once it drops, the second attack at the Ogre.**

| Branch | P | Acolyte | Ogre |
|---|---:|---|---|
| 1st attack lands | 0.75 | dead | 2nd attack: 18, 11 or 4 HP left, $\mathbb{E}[v] = 0.331$ |
| 1st misses, 2nd lands | 0.1875 | dead | untouched, $v = 0.271$ |
| Both miss | 0.0625 | 3/11, $v = 0.291$; heals the Ogre | healed to 33/68, $v = 0.206$ |

Acolyte: $\mathbb{E}[v] = 0.956$. Ogre: $\mathbb{E}[v] = 0.312$. The Ogre always survives
and attacks: Fighter $v = 0.063$.

$$
S_B = 0.77 \times 0.312 + 1.23 \times 0.956 - 0.063 = \mathbf{1.350}
$$

Killing the healer wins. With **damage-only** weights the choice flips: A scores 1.181 and
B 0.889, and the Fighter finishes the Ogre. At $M = 1$ the forecast sees only one heal,
and only in the 26% of branches where the Ogre lives. The 11 HP a round the Acolyte would
go on healing after that is in its weight, and nowhere else. A longer horizon ($M = 3$)
lets the forecast see more of it directly.

## Known weaknesses

These are in `plans/WIN_PROB_PLAN.md` as items to fix:

- **The arena runs no legendary actions** (F5), so bosses are weaker there than at the
  table.
