# Win-probability forecast and the Level 7 planner

**Status: Step 0 FROZEN 2026-12-23.** Drafted 2026-12-22, and the open decisions were
answered 2026-12-23 (see *Resolved 2026-12-23* at the end). The user reviewed
`NPC_RULES.md` against play and adjusted it. W8 (F1–F4) is done (2daf3e2, 7952c02,
9bb2a1e), and the learned-tree batch was re-recorded after it (NPC_LEARNING_PLAN, "As built:
6b.5 bonuses + N10"). W1's decisions S1–S8 were frozen 2026-12-25; W1 is implemented (2026-12-26, 360/0,
live-checked): `tools/scenario.py` fork / spec, Playback's Fork here. W2's decisions L1–L9
were frozen 2026-12-28; W2a committed d686be2; L10–L12 added 2026-12-28 (user); W2a2 committed
17d5e94; W2b committed 45e42dc (361/0, golden unchanged); W2c committed 9695e5e (361/0, golden
re-bootstrapped: only the Analysis lines moved); W2d implemented 2026-12-28 (362/0), GUI check
pending (user). W3: T1–T10 frozen, W3a committed dec2a4d; W3b1 002833d, W3b2 381c852; U1–U11
frozen 2026-12-29; W3b3a 55a7789, W3b3b c5a2f25, W3b3c (the one-spell turn, U8–U10) committed
2026-12-30 (364/0, golden unchanged); W3c tests (`tests/test_forecast_l2.py`) done 2026-12-30 (365/0). W3
complete. Next: W4.

## Why

`SPELL_ANALYSIS.md` measures spells by the change in φ (PC HP share minus NPC HP share)
two rounds after the spell. That undervalues control spells such as *Command*, *Hold
Person* and *Banishment*, for two reasons:

1. **Correlation.** A held enemy deals 0 damage, and every ally's attack on it is an
   auto-crit within 5 ft. Both depend on the same failed save. Averaging over the save
   *before* rolling up the damage loses that.
2. **Horizon.** HP lost two rounds later doesn't see a fight-ending effect that pays off
   later, a Legendary Resistance spent, or how dangerous the controlled enemy was.

Reading the code (2026-12-22) also turned up behavior that makes control spells weak in
the recorded fights, whatever the metric:

- **F1. Command always says "Halt".** `SpellAction.command_word` defaults to −1, and
  `applyCommandEffect` (`gui/combat_conditions.cpp:1164`) treats −1 as Halt. Only the
  GUI's word picker chooses another word. Drop never happens in automated play, though a
  dropped weapon stays on the ground for good (automated creatures never pick items up).
- **F2. Band spells are never upcast.** `_band_candidate` (`gui/arena.py`) prefers the
  candidate at the spell's own level. Across the 60k-fight batch, 80% of Command casts
  were at 1st level and 75% hit a single target, although two-thirds came from PCs of
  level 9 or higher.
- **F3. Slot level is all or nothing.** The macro upcast copy (`upcastSlot`,
  `gui/combat_turn.cpp` ~4905) spends the **highest** open slot; everything else uses the
  **lowest**. No middle slot is ever chosen.
- **F4. Band save spells go at the boss.** A band-drawn single-target spell targets the
  enemy with the most HP left: usually the boss, which has the best saves and Legendary
  Resistance.
- **F5. The arena doesn't model legendary actions** (`gui/arena.py` docstring). Bosses
  are weaker there than at the table.

`NPC_RULES.md` (top level, for users) documents the decision rules this plan has to
predict.

## Step 0 — decisions (DRAFT)

| # | Decision |
|---|---|
| D1 | **Name.** The planner is **Level 7** (user, 2026-12-22); it may be renamed later. Levels 5/6 stay the learned trees (NPC_LEARNING_PLAN D11). |
| D2 | **Objective** (user, 2026-12-22; revised 2026-12-22 and 2026-12-23). An **additive, per-creature** score: each creature's value mixes its HP fraction lost and a **fractional "out" gate**: 1 minus the probability that it can act on its turn in round $M+1$. That gate makes a held, banished or downed creature count as out, in proportion. The weights are each creature's expected **HP swing per round**: damage dealt, plus healing done, plus damage denied by control. They are normalized within each side. Enemies count plus, allies minus λ. α (the HP vs out mix) and λ are **set per difficulty**: Easy and Normal keep the placeholders below, and W7 tunes Hard. **M = 3** rounds. The weight floor is $w_{\min} = 1$ HP/round, only as a guard against dividing by zero. The full definition is under *Scoring* below. |
| D3 | **Fight-win probability** is reported next to the score, as a diagnostic and for calibration (D8). It isn't the objective. |
| D4 | **Four layers.** (1) one attack or save, one pair: exact p_hit, p_crit, p_fail-save, and damage distribution, with advantage, cover, resistances and conditions. (2) one turn: reachability (movement, range, line of sight), attacks per turn, riders, and P(target dies \| its HP distribution). (3) one round, in initiative order, each creature acting by its real rule (D6). (4) M rounds. Outputs: P(≥N enemies down by M), P(each ally alive), the score. |
| D5 | **Partially joint** (user, 2026-12-22). Branch on the discrete events that tie outcomes together: a save made or failed (held / not held, commanded / not), a creature reaching 0 HP, a Legendary Resistance spent, concentration broken. Each branch carries its probability. Within a branch, each creature's HP is an independent distribution. Keep the most probable branches up to 99% of the mass (or K branches) and fold the rest into a residual. K and the mass cutoff are set in W5 from the D8 checks. |
| D6 | **Real targeting rules** (user, 2026-12-22). Other creatures act by the rule they actually follow: NPCs by Level 4 (`npcHeuristicMacroAction`), arena PCs by script + Level 4 + band draw. The forecast does not invent its own targeting model. **Implementation (user, 2026-12-23): (a)**, the real decision functions run on a copied `BattleMap` per branch at each decision point, copying only at branch points. A forecast-side copy of the rules, (b), was rejected because it can drift. |
| D7 | **Where it lives.** C++, in a new `combat_forecast.cpp` with its own bindings, so the arena, the GUI and the tests share one implementation. Layer 1 reuses `npcAnalyzeAttack`, `npcSaveChance` and `npcSpellHitChance`; they become exact distributions rather than means. |
| D8 | **Validation** (user, 2026-12-22). (a) Unit tests per layer against hand-worked cases. (b) **Monte Carlo:** copy the engine state, play M rounds K times with the real policies, and compare the forecast's probabilities with the observed frequencies. (c) **Calibration:** on recorded fights, the predicted win probability vs the actual result (a reliability plot by decile). |
| D9 | **Scenario files** (user, 2026-12-22). A tool that writes a scene the DM console loads like any save: map, `_agents.json`, terrain, initiative order, HP, conditions and slots used. Two sources: (a) **a recorded fight at a turn**: re-run the encounter from its seed up to that turn, then save through the GUI's normal save path; (b) **a hand-written spec** (who, where, stats, conditions), for testing new features. It is how Claude hands the user something to check: "Load `xyz.json`". **Playback gets a "Fork here" button** (user, 2026-12-23), in W1. It writes (a) for the turn on screen as **one top-level snapshot**: map, agents, HP, conditions, slots used and initiative at that turn. It writes no event log and none of the steps that led there. |
| D10 | **Level 7 turn.** Expand the actor's candidates (`availableMacroActions`, plus D11), score each with the forecast, and take the best. If the forecast fails or runs over its time budget, fall back to Level 4. **Choice rule** (user, 2026-12-23): the deterministic best on **Hard**; a **softmax** over the scores on Easy and Normal, with a temperature per difficulty set in W7. Time budget **≤ 50 ms** per decision. |
| D11 | **Candidate expansion for Level 7:** every legal slot level for a spell that improves when upcast, every Command word, and, for single-target save spells, every legal target. This covers F1–F4 inside Level 7. |
| D12 | **Fixing F1–F4 in Level 4 and the band draw: now, before W1** (user, 2026-12-23), as small separate steps: a word rule for Command, a "lowest slot that covers the targets" rule, and target choice by save odds. Level 7 models the other creatures with Level 4 (D6), so a better Level 4 makes the forecast realistic. It changes Level 4 play, so the learned trees' training data needs re-recording afterwards (NPC_LEARNING_PLAN). |
| D13 | **Spell re-measure.** Re-run `analysis/spell_analysis.py` with δ taken from the forecast (the spell's score minus the default's, computed directly for each recorded draw) in place of the 2-round φ change. The φ numbers stay in the report for comparison. |

## Scoring (D2)

The score is computed from the point of view of the acting creature's side. $\mathcal{A}$
is its side (the actor included) and $\mathcal{E}$ the opposing side, both counting only
the creatures in the fight at the decision. The forecast looks $M$ rounds ahead.

### Per-creature quantities at round $M$

For a creature $c$ with maximum HP $H_c^{\max}$, current HP $H_c(M)$ and temporary HP
$T_c(M)$ at round $M$:

$$
h_c \;=\; 1 \;-\; \frac{\min\!\big(H_c(M) + T_c(M),\; H_c^{\max}\big)}{H_c^{\max}}
\qquad\in[0,1]
$$

is the **fraction of HP lost**. Healing lowers it, temporary HP counts up to the maximum,
and healing past the maximum counts for nothing.

$$
d_c \;=\; 1 \;-\; P\big(c \text{ can act on its turn in round } M+1 \;\big|\; b\big)
\qquad\in[0,1]
$$

is the **out gate** (user, 2026-12-23), taken in each branch $b$ from that branch's state
at round $M$:

- **At 0 HP or dead:** $d_c = 1$. Healing that might come in round $M+1$ is not forecast.
- **Under an effect that stops it acting:** Incapacitated, or a condition that includes it
  (Paralyzed, Stunned, Unconscious, Petrified), and removal effects (Banished,
  Forcecaged). Dominated counts too: the creature is out for **its own side**, and
  whatever it does for the other side is in the forecast. Then $d_c$ is the chance the
  effect is still in force at the start of $c$'s turn in round $M+1$:
  - an effect whose duration runs out before that turn gives 0;
  - an effect whose caster is down at round $M$ has ended, and gives 0;
  - a concentration effect is multiplied by the chance the caster's concentration holds
    until then. The forecast plays round $M+1$ on the branch's copy up to $c$'s turn and
    keeps **only** the concentration checks; everything else in that partial round is
    dropped.

  A save at the end of $c$'s round-$M$ turn has been rolled by round $M$, so it is a
  branch event (D5) and not part of $d_c$.
- **Otherwise:** $d_c = 0$. *Command* is gone by round $M+1$ (it lasts one turn), so it
  gives 0. It still counts inside the horizon, through the turn the creature loses.

Effects that only reduce a turn (*Slow*, Frightened) stay out of $d_c$ and act through the
simulated turns. If the toy experiments need them, $d_c$ can later become the expected
fraction of a normal turn.

The creature's **value** mixes the two, with $\alpha \in [0,1]$:

$$
v_c \;=\; \alpha\, h_c \;+\; (1-\alpha)\, d_c
$$

$\alpha = 0$ counts only being out. $\alpha = 1$ counts only HP. A creature that goes down
has $h_c = d_c = 1$, so $v_c = 1$, the most it can be. A held creature at full HP is worth
$1-\alpha$.

### Weights

$w_c$ is $c$'s expected **HP swing per round** (user, 2026-12-23): the damage it deals,
plus the healing it does, plus the damage it denies the other side by control. All three
are in HP per round, so a healer or a controller sits on the same scale as a fighter. The
same idea drives the 6b.5 reward.

It follows the **action economy.** For the action, and separately for the bonus action,
take the best of the three options, then add the two:

$$
w_c \;=\; \max\!\Big(w_{\min},\;
\sum_{s\,\in\,\{\text{action},\,\text{bonus}\}}
\max\big(D_{c,s},\; R_{c,s},\; C_{c,s}\big)\Big),
\qquad w_{\min} = 1 \text{ HP/round}.
$$

**Damage, $D$:** its usual turn (multiattack, or its best spell or cantrip), against the
mean AC and saves of the opposing side. Each attack contributes all three outcomes, miss,
hit and crit:

$$
\mathbb{E}[\text{dmg}] = (1-p)\,D_{\text{miss}} + (p-c)\,D + c\,D_{\text{crit}},
$$

with $p$ the chance to land, $c$ the crit chance (0.05, more with Improved Critical or
advantage), $D_{\text{crit}}$ the damage with the dice doubled, and $D_{\text{miss}}$ any
damage on a miss (Graze). A save spell contributes
$p_{\text{fail}}\,D + (1-p_{\text{fail}})\,D_{\text{save}}$, with $D_{\text{save}}$ half
damage or 0.

**Healing, $R$:** the expected healing of the heal its rule would cast, at the slot its
rule would pick, capped by what it has left:

$$
R_{c,s} \;=\; \min\!\Big(\mathbb{E}[\text{heal}_{c,s}],\; \frac{\text{healing left}_c}{M}\Big),
$$

where "healing left" is the expected total from its remaining slots and uses. A healer
with nothing left counts by its damage only.

**Control, $C$:** the damage it denies by its best control option, aimed at the target its
rule would pick:

$$
C_{c,s} \;=\; \min\!\Big(1,\; \frac{n_c}{M}\Big)\; p_{\text{fail}}\; D_t\; L,
\qquad L \;=\; \sum_{k=1}^{M} q^{\,k-1},
$$

with $D_t$ the target's damage per round (its $D$ term alone, so the definition doesn't
loop), $L$ the expected number of rounds the effect lasts within $M$ when the target
repeats the save at the end of each turn and fails it with probability $q$ ($L = 1$ for a
one-turn effect such as *Command*; $L = M$ when there is no repeat save), and $n_c$ the
casts it has left.

**Ongoing control.** A creature already concentrating on an effect that holds enemies adds
$\sum_t D_t\, L_t$ over the creatures it holds, $L_t$ counted as above from the current
round. This term sits outside the action economy, because keeping concentration costs no
action. Its upkeep risk within the horizon is in the forecast itself, through the gate.

The weight is computed **once, at the start of the decision**, and held fixed through the
forecast. It is then normalized within each side, so that the average weight on each side
is 1:

$$
\tilde w_c \;=\; \frac{w_c}{\tfrac{1}{|S(c)|}\sum_{c' \in S(c)} w_{c'}}
$$

where $S(c)$ is $c$'s side. The floor applies **before** the normalization.

Because each side is normalized separately, the weights compare creatures only **within**
a side: a side's weights always sum to its head count, and a lone boss has weight 1 however
dangerous it is. The exchange rate between the sides is $\lambda$ alone.

**Why the weights carry healing and control.** Within the horizon the forecast already sees
the heals and holds that happen, because every creature acts by its real rule (D6). What
it can't see is the turns after round $M$: dropping a healer ends all its later healing,
and dropping a controller ends its later holds. The weight is where that value lives.
Example 5 below is a case where it changes the decision.

### The score

$$
\boxed{\;
S \;=\; \sum_{e \in \mathcal{E}} \tilde w_e\, \mathbb{E}[v_e]
\;-\; \lambda \sum_{a \in \mathcal{A}} \tilde w_a\, \mathbb{E}[v_a]
\;}
$$

The expectation runs over the forecast's branches $b$ (D5), each with probability $P(b)$.
Inside a branch, each creature's HP is an independent distribution:

$$
\mathbb{E}[v_c] \;=\; \sum_b P(b)\; \mathbb{E}[v_c \mid b]
$$

The score is linear in the $v_c$, with fixed weights, so averaging the score over
branches and summing the per-creature $\mathbb{E}[v_c]$ give the same number. What must
happen **per branch** is the forecast itself: who acts, with what conditions, and the HP
distributions that result. $v_c$ is not linear in HP (the 0-HP step in $d_c$, the clip at
the maximum), so it has to be taken from each branch's HP distribution, never from an HP
averaged across branches; and each branch's later turns depend on that branch's state.
That is what keeps the correlations: in the "held" branch, the target deals no damage and
every ally's attack on it that lands is a crit, at the same time. Averaging the inputs
over the save first (a 50%-held captain, half-crits) loses that.

### Difficulty

$\alpha$ and $\lambda$ are set per difficulty. The values below are placeholders. W7 tunes
**Hard** to the $(\alpha, \lambda)$ with the best win rate on paired seeds, and sets the
lower difficulties deliberately off that optimum.

| Difficulty | $\alpha$ | $\lambda$ | Character |
|---|---:|---:|---|
| Easy | 0.6 | 0.5 | Spreads damage around, careless of its own side |
| Normal | 0.4 | 1.0 | Balanced |
| Hard | tuned in W7 | tuned in W7 | Best measured play |

### Why not a product of the two terms

$\mathbb{E}[\text{down}] \times \mathbb{E}[\text{HP fraction}]$ goes flat whenever a kill
is unlikely. Against a lone 200-HP boss with $P(\text{kill}) = 0.05$, 20 extra damage moves
it by about 0.005. It also multiplies two correlated expectations. The additive form gives
every point of damage and healing a steady gradient, and adds a bonus at the kill.

### Worked examples (become W4 unit tests)

The five examples in `NPC_RULES.md` §8 are hand-checkable, and their numbers become the
forecast's first tests (recomputed 2026-12-23 for the out gate and the swing weights):

| Example | Expected |
|---|---|
| 1. Fighter 5 vs Ogre + Goblin Minion: both attacks at the Ogre (A) or the Goblin first (B) | $S_A = 0.190$, $S_B = 0.510$. With the Ogre at 22/68: $S_A = 1.301$, $S_B = 0.934$. (Unchanged: nobody heals or controls.) |
| 2. Wizard 5: *Hold Person* vs *Chromatic Orb* (both 2nd level) on a Guard Captain, $M = 1$, $\alpha = 0.4$, $\lambda = 1$ | $S_{\text{orb}} = -0.815$, $S_{\text{hold}} = -0.222$ (was $-0.438$ before the gate: the Captain still held at round 2 now counts) |
| 3. Cleric 5: *Cure Wounds* on the downed Fighter vs *Guiding Bolt* at an Ogre at 14/68, $M = 1$, $\alpha = 0.4$ | $S_{\text{heal}} = 0.652 - 0.786\,\lambda$, $S_{\text{atk}} = 0.898 - 1.234\,\lambda$; they cross at $\lambda^\ast \approx 0.55$ (the Cleric's weight now counts its heal) |
| 4. Fighter 5 vs Ogre + an enemy **Adept** that casts *Hold Person*, $M = 1$, $\alpha = 0.4$, $\lambda = 1$: both attacks at the Ogre (A) or at the Adept (B) | $S_A = -0.388$, $S_B = 0.754$. With damage-only weights: $-0.302$, $0.221$ |
| 5. Fighter 5 vs an Ogre at 22/68 + an enemy **Acolyte** that heals, $M = 1$, $\alpha = 0.4$, $\lambda = 1$: both attacks at the Ogre (A) or the Acolyte first (B) | $S_A = 0.598$, $S_B = 1.350$. With damage-only weights: $1.181$, $0.889$ (the choice flips) |

The tests take the stat blocks from `NPC_RULES.md` §8 and use average damage within a hit
or a crit, as the examples do; the exact-distribution forecast (D4) will differ slightly,
and the tests should allow for that.

## Steps (draft order)

- **W0.** Freeze Step 0. The user reviews `NPC_RULES.md` against play. **Done 2026-12-23.**
- **W8 runs next, before W1 (D12).** It keeps its number so the references stay valid.
- **W1. Scenario files (D9).** The spec writer, the recorded-turn exporter, and the
  Playback "Fork here" button (one top-level snapshot). Before the forecast, because every
  later step is checked with them.
- **W2. Layer 1 (D4).** Exact one-attack and one-save distributions, with tests.
- **W3. Layer 2.** One-turn reachability and kill probability, with tests.
- **W4. Layers 3–4 with branching (D5, D6).** The forecast for M rounds.
- **W5. Validation (D8).** Monte Carlo agreement and calibration; this sets K and the
  cutoff in D5.
- **W6. Level 7 (D10, D11).** The policy, an arena flag, and the GUI difficulty dial.
- **W7. Measure.** Level 7 vs Level 4 win rates on paired seeds, then the spell
  re-measure (D13).
- **W8. The F1–F4 fixes** for Level 4 and the band draw (D12), as their own small steps,
  each with a test: W8a Command word rule (F1), W8b "lowest slot that covers the targets"
  (F2, F3), W8c band save-spell target by save odds (F4). Runs **before W1**. F5 (no
  legendary actions in the arena) is not in it.
- Close-out: `NPC_RULES.md` updated for Level 7.

## W1 — scenario files: decisions (FROZEN 2026-12-25)

What the code does today (read 2026-12-24):

- A loose map already carries a whole fight in four sidecars beside it:
  `<base>_agents.json`, `<base>_terrain.json`, `<base>_combat.json` (engine snapshot, board
  snapshot, initiative order, `turn_idx`, `round_num`; `app_persist.save_combat_state`), plus
  the lighting and effects files. **Agents… → Load…** on `<base>_agents.json` resumes the fight
  (`on_load_path_chosen` → `_load_combat_state`). Opening a map at startup **never** resumes a
  fight: only Load…, an autosave restore and Load Save File do.
- Campaign save files (`saves.py`) belong to a campaign run, and an arena fight has none.
- The arena's board is built by a real headless `App`, so `_save_agents(raw=True)`,
  `_save_terrain` and `_save_combat_state` work on it as they are, once the App is given the
  fight's `initiative_order` / `turn_idx` / `round_num`.
- An arena trace header holds the agents, map, seed, policies and scenario meta, but not the
  terrain path. A record holds `scenario_seed`, `seed`, map and terrain, so its scenario can
  be generated again. A GUI-recorded trace has human turns and cannot be re-run.

| # | Decision |
|---|---|
| S1 | **Form.** A scenario is a loose-encounter folder, `scenarios/<name>/`: a copy of the map PNG as `<name>.png`, and `<name>_agents.json`, `_terrain.json`, `_combat.json`. `scenarios/` is gitignored (Claude writes them there for checks). |
| S2 | **Opening one** (user, 2026-12-24: by hand). `./run.sh scenarios/<name>/<name>.png` opens the board, then Agents… → Load… on `<name>_agents.json` resumes the fight. No startup change. |
| S3 | **Where the snapshot is taken.** At the start of the recorded turn, before `begin_turn_flow`, i.e. the state the trace snapshot shows for that turn. The load then plays that turn from its start. |
| S4 | **Who drives after the load** (user, 2026-12-24). PCs come back DM-driven (not automated). NPCs stay automated, at Level 4 when the fight used a policy the GUI cannot run (`l4-macro`, `bc`, `ppo`). |
| S5 | **Recorded source (D9 a).** `tools/scenario.py fork` takes an arena trace and a turn number, or a batch and an encounter id (scenario regenerated from `scenario_seed`). It re-runs the fight with the same seed and policies up to that turn and writes the folder. **Divergence check:** the re-run's positions and HP at that turn must match the trace's snapshot (or the scenario hash, for a record), otherwise it refuses: the trace came from another commit. The arena trace header gains the terrain path. |
| S6 | **Hand-written source (D9 b).** `tools/scenario.py spec <file.json>`: map (+ terrain), and per creature a source (`monster: <name>`, `pc: <party file>#<name>`, or an inline record), name, side, cell, and optionally HP, conditions, slots used and initiative total. Plus `round` and whose turn it is. Built with the arena's loader, so monsters and PCs get the GUI's full stats. Specs Claude writes for checks sit next to the output in `scenarios/`. |
| S7 | **Fork here (Playback).** Shown for arena traces only; on a GUI trace it is disabled with the reason. It runs `tools/scenario.py fork` as a subprocess (the arena needs its own `App`) and flashes the folder it wrote, `scenarios/fork_<trace>_t<N>/`. |
| S8 | **Tests.** Spec → load → the engine shows the HP, conditions, slots and initiative asked for; fork of a seeded arena episode at turn N reproduces the trace snapshot; a changed seed is refused by the divergence check; the folder loads through `on_load_path_chosen` and the fight resumes on the right actor. |

As built (2026-12-26): `arena.run_episode(fork_at=N, on_fork=…)` stops before turn N's
`begin_turn_flow`; the trace header gains `terrain`, `round_cap`, `model`, `pc_model` (an
older trace's terrain is recovered by matching the scenario hash). The written
`_combat.json` carries `turn_start_pending`, and `load_combat_state` then runs
`_proceed_to_new_turn`, so the load starts that turn (S3). A record fork checks the scenario
hash and the turn's actor and round. Tests: `tests/test_scenario.py`.

## W2 — Layer 1: decisions (FROZEN 2026-12-28)

What the code does today (read 2026-12-28):

- `npcAnalyzeAttack`, `npcSaveChance` and `npcSpellHitChance` (`gui/combat_turn.cpp` ~4566–4790)
  are **hand-written copies** of the resolvers' modifier logic, and they have drifted. They miss,
  among others: Synaptic Static's d6, Halfling Luck, Trance of Order, pending Portent / Bardic
  Inspiration / one-shot advantage, Great Weapon Fighting, Shillelagh, Feral Pounce, the primary-type
  rounding of resistance (`rollDamage` rounds dice + flat once), and on the save side Heightened,
  Eldritch Strike, Magical Ambush, Corona of Light, Elder Champion, Danger Sense, Magic Resistance,
  Indomitable Might and the automatic successes (Sleep, Mental Prison). They return means and one
  drop probability, not distributions.
- The real pieces live in `rollToHit` / `rollDamage` (`combat_attack.cpp`), the attack-action
  resolver (Hunter's Mark / Hex dice, ~4551), `rollSpellAttack` / `rollSpellSave`
  (`combat_spells.cpp`), and the save-for-half paths (Evasion, Interpose Shield;
  `applyDexSaveForHalf`, called from four places).
- `DamagePmf`, `pmfDice`, `pmfConvolve`, `pmfScale`, `advFold` already exist (anonymous namespace,
  `combat_turn.cpp`).

| # | Decision |
|---|---|
| L1 | **Method: one description, two consumers.** Factor each resolver into a pure *spec builder* (no RNG, no logging, no state changes) and the roller that uses it. The spec lists the d20 mode (adv / dis / cancel), Luck reroll, Trance floor, crit threshold, the flat modifier, the signed bonus dice (Bless d4, Bane −d4, Synaptic Static −d6, Blade Ward −d4, Bardic die, …), the target number, and for damage the per-type dice, GWF, the multipliers and the primary-type rounding. The live roll and the forecast read the same spec, so the forecast is exact by construction and cannot drift (the reason D6 rejected copies). The one-shot consumptions (Eldritch Strike tag, pending Portent, Bardic, pending advantage) stay in the roller; the spec only reads them. The alternative, a better hand copy, was rejected for the same drift. |
| L2 | **Scope.** Three entry points: a **weapon attack** (the attack-action path: to-hit, damage, plus every damage piece it adds without a choice, e.g. Hunter's Mark / Hex dice, Rage, magic-weapon dice), a **spell attack** (`rollSpellAttack` + its damage), and a **one-target save** (`rollSpellSave` + the damage on a failed and on a made save: half, none, full, Evasion). Riders that are a choice (Smite, Sneak Attack, maneuvers, Stunning Strike, Metamagic other than one already declared) are Layer 2. Area spells are a save per target, so they use the same entry point per target. |
| L3 | **Reactions are not in Layer 1.** Shield, Uncanny Dodge, Parry, Silvery Barbs, Cutting Words, Lucky or Portent spent *now* are decisions; they become branches in W4. State already pending when the roll happens (a Portent die set, Bardic Inspiration held, a one-shot advantage) **is** read, as the real roll would consume it. |
| L4 | **Outputs.** Attack: p_crit, p_hit (crit included), and the exact damage PMF on a normal hit and on a crit, after resistances and before temp HP. Save: p_auto_fail, p_auto_success, p_fail, and the damage PMF on a fail and on a success. A helper P(HP pool ≤ 0 \| damage PMF, hp_cur, temp_hp) replaces `p_drop_given_hit`. A second helper, P(concentration breaks \| damage PMF) (DC max(10, ⌊d/2⌋), the target's real CON save spec, War Caster / Resilient included), because concentration is a D5 branch event. |
| L5 | **Legendary Resistance** is not applied in Layer 1: it reports the raw save. Spending LR is a decision and a D5 branch (W4). |
| L6 | **The old estimators.** `npcAnalyzeAttack`, `npcSaveChance` and `npcSpellHitChance` are re-implemented on Layer 1 (one implementation, D7), keeping their signatures. That makes Level 4's numbers exact, so **Level 4 play changes slightly** and the learned-tree batch goes stale again. The re-record is **deferred** until W6/W7 changes Level 4 anyway (frozen 2026-12-28). |
| L7 | **Where.** `gui/combat_forecast.cpp` (+ `combat_forecast.hpp` for the spec and PMF types, moved out of the `combat_turn.cpp` namespace) and `gui/bind_combat_forecast.cpp`. Python: `forecast_attack(bm, a, t, weapon_idx)`, `forecast_spell_attack(bm, a, t, spell_idx, slot)`, `forecast_save(bm, a, t, spell_idx, slot)`, each returning a dict with the probabilities and the PMFs as lists. |
| L8 | **Tests** (`tests/test_forecast_l1.py`, registered). (a) Hand-worked exact cases: plain d20 vs AC, advantage, adv+dis cancel, Bless, Luck, crit range 19, resistance with the primary-type rounding, GWF, half on save, Evasion, auto-fail when Paralyzed, Indomitable Might. (b) **Drift guard**: for each case, roll the real resolver 20k times on a seeded engine and require the observed distribution within total-variation 0.02 of the forecast. (c) The refactor gate: the golden replay and the whole suite unchanged at L1 before L6 is switched on. |
| L9 | **Check scenes for the user.** `tools/forecast_probe.py <scenario> <attacker> <target> [weapon\|spell]` prints the spec's pieces (adv/dis sources, flat mod, bonus dice, dice per type, multipliers) and the summary numbers. The user loads the same scene (`tools/scenario.py spec`), makes the attack in the GUI, and checks that the log's to-hit and damage lines show the same pieces. Three scenes: Blessed attacker with advantage vs a resistant target, a GWF Barbarian raging, a Fireball at an Evasion rogue and a Magic Resistance fiend. |

Order inside W2: **W2a** spec builders + rollers refactored (L1), suite and golden unchanged;
**W2b** the forecast functions, bindings and tests (L2–L5, L7, L8); **W2c** the old estimators
moved onto Layer 1 (L6); **W2d** the probe and check scenes (L9).

**W2a as built (2026-12-28, 360/0, `test_determinism` golden unchanged).** Spec types in
`gui/combat_forecast.hpp` (`D20Spec`, `BonusDie`, `AdvSource`, `ToHitSpec`, `DamageSpec` /
`DamageGroup`, `MarkRiderSpec`, `SaveModSpec`, `SpellAttackSpec`, `SpellSaveSpec`). Pure builders
on the engine: `buildToHitSpec`, `buildDamageSpec`, `buildMarkRiderSpec`, `buildSpellAttackSpec`,
`buildSpellSaveSpec`, `d20SpecFor`; plus `rules::saveModSpec`, `indomitableMightFloor`,
`charmImmuneNote` (charmImmune's log line, so Mental Prison's check is pure; the roller replays it in
place) and the context's `peekPendingAdvantage[For]`. Each roller builds its spec and rolls it in the
original RNG and log order; advantage sources are replayed from `spec.sources`.

Quirks W2a carried faithfully (**fixed 2026-12-28 under L12**, golden unchanged):
1. `rollToHit` rolls the Bless/Bane/Static/Ward dice *before* it takes the pending Portent and
   Bardic bonus, and `roll()` hands a pending Portent die / Bardic bonus to whatever die comes
   next, so a blessed attacker's Portent lands on the d4.
2. The spell paths go through `d20TestFor` → `roll(20)`, which adds a pending Bardic bonus to the
   *die value*: on a spell attack it counts toward the crit threshold.
3. `rollSpellAttack` has no Trance of Order floor (the weapon roll and the save do).

**Added 2026-12-28 (user, before W2b).** W2a left two resolvers without a spec, and the quirks
needed a ruling:

| # | Decision |
|---|---|
| L10 | **Weapon advantage gets a pure builder.** `determineAdvantage` is split into a pure `AttackAdvSpec` builder (its sources, in order, like the spell specs) and the mutating rest (the Sanctuary save, spending Stunning Strike's exposure, Steady Aim, …), which replays the sources. The weapon forecast reads the builder. Rejected: adv/dis passed in by the caller (drift), and running the real code on a snapshot copy (too slow for D10). |
| L11 | **Spell damage gets a pure builder.** `buildSpellDamageSpec` is pulled out of `executeSpell`'s attack and save damage branches (dice per type with upcast / cantrip scaling, Toll the Dead, Elemental Adept, Empowered Evocation, Elemental Affinity, the flat bonus, the target's multiplier, half / none on a save, Evasion). The roller reads it. A hand copy was rejected (L1). |
| L12 | **The three quirks are fixed, not modelled.** A pending Portent replaces the d20, not a Bless die; Bardic Inspiration adds to the total, never the die (no crit from it); Trance of Order floors a spell attack's d20 too. The forecast models the corrected rules. If the golden replay moves, that is reported before commit. |

Order: **W2a2** the two builders (L10, L11), suite and golden unchanged; then the quirk fixes
(L12); then W2b as above.

**W2b as built (2026-12-28, 361/0, `test_determinism` golden and replay round-trip unchanged).**
`gui/combat_forecast.cpp` + `gui/bind_combat_forecast.cpp`. Engine: `forecastAttack(bm, Attack)`,
`forecastSpellAttack`, `forecastSave`, `forecastConcentrationBreak`, `resolvedCastSpell` (upcast and
cantrip dice, as executeSpell resolves its copy); `forecast::pDrop`, `pConcentrationBreaks`,
`d20Faces`, and `pmfDice` / `pmfScale` / `pmfConvolve`, moved out of `combat_turn.cpp` bit for bit so
Level 4 can't move before W2c. Two new pure builders, read by their rollers: `buildOnHitRiderSpec`
(every automatic rider's gate in `resolveAttack` / `applyAttackResult` now tests its flag; Rage via
`rageDamageBonusFor`) and `buildConcentrationSpec` (`checkConcentrationOnDamage`). Python:
`forecast_attack(bm, a, t, weapon_idx, thrown=, attack_slot=, no_ability_damage=, unarmed_strike=,
pole_strike=)`, `forecast_spell_attack`, `forecast_save` (dicts: probabilities, PMFs as lists, and
`unmodelled` naming automatic riders present that the forecast leaves out),
`forecast_concentration_break`, and the static `forecast_p_drop`. Beyond L4: `p_proceed` (a
Sanctuary ward), `miss_pmf` (Graze; Potent Cantrip). `tests/test_forecast_l1.py`: 20 cases, each
with a 20k-roll drift guard (largest TV 0.018). The rare riders left out, the one-shots read only
partly, and a disagreement between the two concentration saves are in `known_limitations.md`
(*Layer 1 forecast*).

**W2c as built (2026-12-28, 361/0).** `npcAnalyzeAttack`, `npcSaveChance` and `npcSpellHitChance`
moved to `combat_forecast.cpp`, signatures kept; the hand copies and their helpers are gone from
`combat_turn.cpp`. The attack reads `forecastAttack(bm, a, ignore_reach = true)`: a new
`buildAttackAdvSpec` flag skips the reach / line-of-sight and darkness gates, because
`npcDamagePerRound` averages a creature's threat over every foe, reachable or not (as the old copy
did). Its `p_hit` is `p_proceed × p_hit` (a Sanctuary ward counts); an attack that can't be made at all
(charmed by the target, no uses left) is 0. The two spell estimators take a loose `Spell` (probes for
Hurl Through Hell and Clairvoyant Combatant), so `buildSpellAttackSpec` / `buildSpellSaveSpec` gained
overloads that take the spell directly; the index forms delegate. `AttackForecast` and the
`forecast_attack` dict gained `advantage` / `disadvantage`. `test_determinism`'s golden moved only in
its `Analysis:` lines (no dice or choices): the old copy rolled against `base_ac`, the real roll uses
`calculateAC` (Aria 35% → 25% vs AC 20). New test: `test_npc_analysis.test_estimators_are_layer1`
(Synaptic Static, Magic Resistance, each estimator equal to its forecast). The learned-tree re-record
stays deferred to W6/W7 (L6).

**W2d as built (2026-12-28, 362/0).** `tools/forecast_probe.py <scenario> <attacker>
<target>[,<target>…] [weapon|spell] [--slot L]` loads the folder through a headless App's Load…
(the state the GUI has after the load) and prints each spec's pieces and the forecast numbers.
New pure bindings: `forecast_attack_spec` (the adv sources, to-hit, damage groups normal / crit,
riders) and `forecast_spell_spec` (spell attack or save, the spell-damage spec), built with the
same calls as `forecastAttack` / `forecastSpellAttack` / `forecastSave`. `tools/scenario.py spec`
gained a `build` source (`party_gen.build_pc`) and a `stats` override (`blessed`, `feats`). Check
scenes (gitignored): `scenarios/w2d_bless_adv_resist.json`, `w2d_gwf_rage.json`,
`w2d_fireball.json`. Test: `tests/test_forecast_probe.py`. The probe found three pre-existing
bugs (not fixed in W2d): no weapon in `weapons.json` sets `two_handed`, so Great Weapon Fighting
never applies; 99 of the 101 bestiary monsters with the Magic Resistance trait lack the
`magic_resistance` stat flag; Berserker Frenzy applies without Reckless Attack.

**W2d fixes (2026-12-28, 362/0, no golden moved).** `two_handed` set on the 55 Two-Handed weapons
in `weapons.json` (base, +1–3, Vicious), and `_dict_to_weapon` also sets it by name, so saved
agents need no re-save. `magic_resistance` backfilled on the 99 bestiary entries, and
`_mob_stats_to_d_d_stats` sets it from `meta.traits` (Rakshasa's *Greater* Magic Resistance is a
different rule, left alone). Frenzy now needs `reckless_attack` this turn. Tests in
`test_forecast_probe.py`; the w2d probes show GWF and the Mezzoloth's save advantage.

## W3 — Layer 2: decisions (FROZEN 2026-12-28)

What the code does today (read 2026-12-28):

- `runWeaponTurn` (`combat_turn.cpp` ~2533) picks the target (`npcSelectTarget`, or a macro's
  forced target), the weapon, the multiattack recipe segments (else `num_attacks` swings), and the
  striking cell (`findPositionCell` over `reachableCells`: fewest steps, or the safest in-range cell
  when kiting). Between swings it re-acquires a target that dropped, steps in with leftover movement,
  skips a segment it can't reach, then Horde Breaker and the Monk's Bonus Action. None of those
  choices reads a die, but they are interleaved with the mutating loop.
- The choice riders are spent by fixed rules in `npcBeforeSwing` / `npcAfterSwing`
  (`combat_npc_riders.cpp`): Reckless (always), Brutal Strike (first Reckless swing, effects at
  random), Precision Attack (a miss the die can close), an on-hit maneuver (uniform among those that
  do something), Bardic die on a miss, Psionic Strike, Stunning Strike (first hit, some subclasses),
  Hand of Harm, Divine Smite (first hit with the Bonus Action free: lowest slot, highest on a crit),
  Eldritch Smite, Lifedrinker, Hurl Through Hell. Action Surge (once, after the first Attack action),
  War Magic, Metamagic (`npcPickMetamagic`: Careful, Extended, Empowered).
- **Found while reading: automated creatures never deal Sneak Attack.** The attack flags
  `cunning_strike_available`, and only the GUI's rider menu calls `applyCunningStrikeEffect`;
  `npcAfterSwing` never does. Every arena Rogue, and every Rogue in the recorded batches, has fought
  without it.

| # | Decision |
|---|---|
| T1 | **Sneak Attack fix first (W3.0)**, like W8: `npcAfterSwing` applies Sneak Attack on the first qualifying hit of the turn. *Proposed:* the dice only, no Cunning Strike effect (a rule for those can follow). It changes Level 4 play, so it joins the deferred re-record (L6). **Fix agreed (user, 2026-12-28): "it's literally the point of rogues".** **Dice only (user, 2026-12-28)**; Cunning Strike effects are not automated. Done in W3.0: golden unchanged (362/0); no round counter, so Assassinate / Death Strike stay off for automated Rogues; OAs and bonus attacks outside `npcAfterSwing` still skip it. |
| T2 | **Scope.** One creature's own turn: a weapon turn (the Attack action with Extra Attack or the recipe, Action Surge, Horde Breaker, the bonus attacks the engine takes: Monk, War Priest, Psychic Blade) and a one-spell turn (Layer 1 per target, with the Metamagic `npcPickMetamagic` chooses). Reactions by others (OAs on the move, Shield, …) stay W4 branches (L3). Legendary actions and lair actions are W4 (they happen on other turns). |
| T3 | **The turn's plan gets a pure builder** (the L1 argument again). `buildWeaponTurnPlan(bm, idx, policy)` returns what `runWeaponTurn` decides without dice: the target, weapon, segments, striking cell, and the retarget rule; `runWeaponTurn` reads it. Rejected: a hand copy (drift), and running the turn on a copy many times (that is W5's Monte Carlo check, not the forecast). |
| T4 | **The rider rules get pure deciders.** Each rule in `npcBeforeSwing` / `npcAfterSwing` becomes a pure function of (state, this swing's outcome) → what it spends; the roller applies the choice. Random picks (the maneuver, Brutal Strike's effects) are forecast as the uniform mixture they are. Precision Attack and the Bardic die on a miss are conditioned on the d20 total, which Layer 1 already has (`d20Faces`). |
| T5 | **Sequencing: an exact DP over the swings.** The state carries the current target's HP + temp HP left (an integer distribution), and what this turn has spent that changes a later swing (Smite / Bonus Action, Sneak Attack, maneuver, Stunning Strike, dice and slots left). A **discrete event** that changes later swings — the target drops (retarget by the plan's rule), a condition lands (Prone, Stunned, Frightened, pushed out of reach) — **branches**: a copy of the `BattleMap` with the event applied, and Layer 1 is rebuilt for the remaining swings on it (D6's copy-at-branch-points). |
| T6 | **Reachability.** From the same `reachableCells` / `findPositionCell` the plan uses. A target the plan can't reach this turn gets 0 from that segment, as the engine skips it. The move's OAs are not in Layer 2 (T2). |
| T7 | **Outputs.** Per creature touched: the damage PMF this turn, P(drops), P(each condition the turn applies), P(concentration breaks) (via L4's helper on the turn's total, per hit as the engine checks it). Per actor: the resources spent, as probabilities. And the **branch list** (events, probability, per-creature HP PMF) that W4 consumes. |
| T8 | **What stays out, listed in `unmodelled`** like W2b: riders whose effect is a later-turn rule (Goading, Distracting, Menacing's flight) are reported as the condition applied, not valued; Empowered Spell is modelled exactly when the dice are few enough to enumerate, else per die (listed). |
| T9 | **Bindings.** `forecast_turn(bm, idx)` → the dict of T7 (branches as a list). The probe (`tools/forecast_probe.py`) gains `--turn`. |
| T10 | **Tests** (`tests/test_forecast_l2.py`). Hand-worked: two swings on a 5-HP target (retarget after a drop), Extra Attack + Divine Smite on the first hit (lowest slot; highest on a crit), Sneak Attack once a turn, Precision Attack on a near miss, Stunning Strike's branch. **Drift guard:** run the real turn 20k times on seeded copies and compare per-target damage and drop rates, TV ≤ 0.02. Golden replay unchanged by T3/T4 (refactor only); T1 moves it, reported before commit. |

Order: **W3.0** Sneak Attack (T1); **W3a** the pure plan and rider deciders (T3, T4), golden unchanged;
**W3b** the DP, branches and bindings (T5–T9); **W3c** tests and a check scene (T10).

**W3a as built (2026-12-28, 362/0, golden unchanged, no new warnings).** T3: `runWeaponTurn`'s
positioning lambdas became const members (`npcFindStrikeCell`, `npcFindApproachCell`,
`npcNearestReachableTarget`, `npcCanAttackFrom`, `npcMoveBudget` / `npcMoveSpeed`), and its
decisions became staged pure builders the executor reads at the point it takes each one:
`npcPickWeaponTurn` (target, weapon, recipe, grapple bite), `npcPlanWeaponApproach` (swing in
place / move / retarget / Cunning-Action Dash / no reach), `npcPlanNoReach` (Action Dash, teleport
or hold), and between swings `npcSegmentTarget` (grapple victim, retarget rule `npcWeaponTurnTarget`)
and `npcNextSegment`. They are staged, not one plan, because Elemental Burst, Shadow Step, Misty
Wanderer, the Monk's Bonus Action and a Dash change the board between the stages.
`buildWeaponTurnPlan(bm, idx, policy)` (public) composes them on the board as it stands and names
those steps in `unmodelled`. After a Bonus-Action Dash the cell is re-found on the budget the Dash
really gave, because the probe uses `budget + speed`, which leaves out Charger and Power Word Pain.
T4: every rule in `npcBeforeSwing` / `npcAfterSwing` is a pure `npcDecide*` (plus
`npcManeuverOptions`, `npcInspiringSmiteTarget`, and `npcSwingSnapshot` for the values read once
before any rider is spent); the rollers apply them in the same order. Martial Arts's Stunning
Strike / Hand of Harm gates read the same deciders. One guard was added: an on-hit maneuver with no
option left (a prone, frightened, goaded, distracted, Huge, disarmed target) is skipped, where it
used to call `roll(0)`.

## W3b — split and implementation decisions (agreed 2026-12-29)

What the code does today (read 2026-12-29):

- **`BattleMap` can't be copied**: its copy constructor is deleted, and agents are `unique_ptr`s to the
  abstract `Agent`. T5's branch-on-a-copy needs a deep copy. Some state lives in the engine rather than on
  the board (the `ConditionTracker` store, `npc_.turn()`), and a copy of the board doesn't carry it.
- **The rider appliers can't run on a copy as they are.** `applyDivineSmiteEffect`,
  `applyCunningStrikeEffect` and the rest are non-const engine methods that roll the live RNG, log,
  record, and write HP.
- **The riders' dice and offers are inline.** Each applier rolls its own arithmetic: Sneak Attack's dice
  aren't doubled on a crit and aren't scaled; Smite's are doubled and scaled by the Radiant multiplier.
  The offer gates (`*_available = true`) are inline in `applyAttackResult` (`combat_attack.cpp`
  ~3890–4330, plus Horde Breaker, Dreadful Strike and Lifedrinker ~5040–5130).

| # | Decision |
|---|---|
| T11 | **Events on a copy go through small pure event appliers** (user, 2026-12-29). Each writes an event's state onto the copied board: the target dropped, Prone, Stunned, Frightened, pushed; `sneak_attack_used`, the slot and Bonus Action spent, `maneuver_used`, and so on. That is a hand copy of the bookkeeping, never of dice. Rejected: a scratch engine per branch so the real appliers run unchanged (too heavy). |
| T12 | **`BattleMap::clone()`**: a deep copy of the board, with each agent rebuilt as a `ConfiguredAgent` (same name, metadata, stats, conditions, weapons, spells, position). Engine-side state is not copied; the DP keeps what it needs from it (the turn's `maneuver_used`, …) in its own node state. |
| T13 | **The riders' dice and offers become specs (L1).** Pure `RiderDice` builders for Sneak Attack, Divine Smite, Eldritch Smite, Psionic Strike, Hand of Harm, Lifedrinker, Brutal Strike and the maneuver die; each applier rolls from its builder. And an offer spec: what a hit or a miss with this attack would set `*_available` for, read before the roll; `applyAttackResult` sets the flags from it. |

Order (user, 2026-12-29):
- **W3b1:** refactor only (T12, T13), golden unchanged: `BattleMap::clone()`, the offer spec, the rider
  dice builders read by their rollers. A test that a clone equals its source (board snapshot JSON) and
  that each builder's PMF matches its roller (a drift guard, as in `test_forecast_l1.py`).
- **W3b2:** the DP (T5–T7, T11). Damage riders; a branch when the target drops (retarget by the plan's
  rule); Action Surge, Haste and Horde Breaker; Precision and the Bardic die on a near miss (the d20
  total); concentration per damage chunk, as the engine checks it. `forecast_turn(bm, idx)` and the
  probe's `--turn` (T9).
- **W3b3:** the condition branches (Stunning Strike, the maneuvers, Brutal Strike's effects, Prone from
  Eldritch Smite / Ram / Shield Bash), the one-spell turn (T2), and T2's bonus attacks (the Monk's
  Bonus Action, War Priest, the second Psychic Blade; user, 2026-12-29), with `unmodelled` per T8.
- Then **W3c** (T10).

**W3b1 as built (2026-12-29).** T12: `BattleMap::clone()` (binding `clone`) copies the board
member-wise through a private copy constructor and rebuilds each agent as a `ConfiguredAgent`
(name, metadata, position, size, sprite, Stats, Conditions, the raw movement budgets, seeded before
the Conditions so Stunning Strike's slow isn't applied twice); the encounter recorder is dropped.
T13: `AttackOfferSpec` / `buildAttackOfferSpec(bm, action, w, brutal_strike)` holds the gates for the
offers Layer 2 reads (Brutal Strike, Sneak Attack with its 5-ft ally, Stunning Strike, Open Hand
rider, Quivering Palm, Hand of Harm, Elemental Attunement move, maneuver, Precision, Psionic Strike,
Divine Smite, Eldritch Smite, Hurl Through Hell, Dreadful Strike, Lifedrinker, Horde Breaker);
`applyAttackResult` builds it beside `buildOnHitRiderSpec` and each of those flags reads it. The
rest (Arcane Shot, Psychic Blades, Curving Shot, Shield Bash, Charger, Giant Ancestry, …) stay
inline. `forecast_attack_spec` returns it as `offers`. One `RiderDice` builder per choice rider,
beside its applier (`buildSneakAttackDice`, `buildDivineSmiteDice`, `buildEldritchSmiteDice`,
`buildPsionicStrikeDice`, `buildHandOfHarmDice`, `buildLifedrinkerDice`, `buildBrutalStrikeDice`,
`buildManeuverDice`); each applier rolls through `rollRiderDice`, the same draws in the same order.
`RiderDice` gained `floor0` (Psionic Strike and Hand of Harm floor die + modifier at 0);
`forecast::pmfRiderDice` and the binding `forecast_rider_dice` give the PMFs. Test:
`tests/test_rider_dice.py` (clone snapshot equality and independence, each builder by hand, a 30k-roll
drift guard per applier on a hit and a crit, largest TV 0.0125, and the offer spec against a real hit).
Found, kept as today's rule: Sneak Attack's dice are not doubled on a crit (RAW doubles them).

**W3b2 as built (2026-12-29, 363/0, golden unchanged).** `CombatEngine::forecastTurn(bm, idx,
strategy, forced_target)` in `gui/combat_forecast_turn.cpp` (binding `forecast_turn`; types
`TurnForecast` / `TurnCreatureForecast` / `TurnBranch` in `combat_forecast.hpp`). The strategy is
the given one or `npcDecide`'s, routed by `npcFreshTurnRoute`, a pure helper factored out of
`dispatchNpcTurn` (which now reads it); a spell, area, no-op or macro turn returns
`not_weapon_turn`. The plan is `buildWeaponTurnPlan`; the approach move, a Bonus-Action Dash and
every step-in are applied to the copy with `moveAgent`. A DP node holds a clone, the executor
state, and the current target's damage D split by concentration held / ended; a swing is
`forecastAttack` on the node's board (two classes, hurt or not, for Colossus Slayer), then the
choice riders through the engine's own `npcDecide*` in `npcAfterSwing`'s order, each a damage chunk
with its own concentration check as the engine makes it (none for Sneak Attack; Mage Slayer only on
the hit and the maneuver). Eldritch Smite's rule reads the target's HP, so that stage splits by D.
T11's appliers write the bookkeeping: what the attack spends (Vex, Sap, Mockery, Distracting, the
Brutal Strike declaration, hidden, Invisibility, Sanctuary), `attacked_this_turn`, the Horde
Breaker offer, a hit's once-a-turn riders and Vex, every rider's resource and flag, the drop. The
offers are set on the copy only while the deciders read them. Children with the same events and
executor state merge; leaves merge by their visible events into the branch list. Precision Attack
and a held Bardic die use the miss margin (`AttackForecast` gained `p_fumble`, `miss_margin`,
`landed_pmf`, and `forecastAttack` a `one_shots_spent` flag for the later swings). Haste's action,
Action Surge and Horde Breaker (no rider pass after it) follow the executor. Probe:
`forecast_probe.py <scene> <creature> --turn [--strategy NAME]`. Checked against the real turn on
11 scenes (`tools/debug/_w3b2_drift.py`, 20-40k seeded turns): drops, HP PMFs, means and resources
agree within noise; the Battle Master reads 2% low because the Trip's Prone is W3b3. Under 1 ms a
turn on the test scenes. Left out: `known_limitations.md`, *Layer 2 turn forecast*. The bonus
attacks T2 names (the Monk's, War Priest, Psychic Blade) have no W3b step yet; they go into W3b3 (user, 2026-12-29).

## W3b3 — decisions (FROZEN 2026-12-29)

What the code does today (read 2026-12-29):

- **The rider saves are rolled four different ways.** Trip and Goading roll `roll(20, saveModFor)`
  inline (Trip adds Indomitable Might); Menacing rolls its own advantage vs Frightened and checks Aura
  of Courage; Stunning Strike rolls plain `saveModFor`; Shield Bash and Hurl Through Hell go through
  `rollFixedDcSave` (auto-fail when Stunned / Paralyzed on STR / DEX, save advantage, Curse of
  Weakness, Halfling Luck, Indomitable Might, **Legendary Resistance**). So a Stunned target auto-fails
  a Shield Bash but not a Trip, and only the last two can spend a Legendary Resistance.
- **The condition riders** (`applyManeuverEffect`, `applyBrutalStrikeEffect`, `applyStunningStrike`,
  Eldritch Smite, Hurl Through Hell, `applyShieldBash`, Ram in `applyAttackResult` ~4188, the Open Hand
  rider in `executeFlurryOfBlows`) each roll and write in one go; none has a pure half.
- **The Monk's Bonus Action** (`npcMonkBonusAction`, called from `runWeaponTurn` after the loop):
  Flurry (two strikes, Open Hand topple-else-push, a carried-over Stunning Strike, Mercy's heal),
  else Hand of Healing, else a Martial Arts strike. **The spare Bonus Action** (`npcSpareBonusAction`,
  at the turn's end): Healing Light, Clairvoyant Combatant, War Priest, the second Psychic Blade, in
  that order. Both decide and roll inline.
- **The spell turn's plans are already pure**: `npcPlanCasterCast` (Blast / Control / Heal / Support)
  and `npcPlanAoeCast` return the spell, slot and target(s) or an approach target; `runCasterTurn` /
  `runAoeTurn` move, re-plan, cast once, or fall back to `runWeaponTurn`. An area spell's damage is
  **rolled once** for every creature in it (`combat_spells.cpp` ~1892, ~3417).

Proposed split: **W3b3a** the condition branches, **W3b3b** the bonus attacks, **W3b3c** the one-spell
turn. Each a commit, golden unchanged unless a row says otherwise.

| # | Decision (frozen 2026-12-29, user: "go") |
|---|---|
| U1 | **A fixed-DC save spec** (the T13 pattern): `buildFixedSaveSpec(bm, saver, ability, dc, condition)` beside `rollFixedDcSave`, and `forecast::pFixedSaveFails`. Each rider roller reads a spec built **the way it rolls today** (Trip's, Menacing's, Goading's, Stunning Strike's own variants as flags), so the golden doesn't move; drift guard per roller. Making all four go through `rollFixedDcSave` (auto-fail, Legendary Resistance) is a rule change, not taken here (a separate fix like W3.0 if wanted). |
| U2 | **Legendary Resistance** on a failed fixed-DC save: the engine spends it whenever it can, so the forecast does too — a branch `legendary_resistance` with the save turned into a success. |
| U3 | **Which events branch** (T5): Prone (Trip, Eldritch Smite, Ram, Shield Bash, Open Hand topple), Stunned and Stunning Strike's saved state, Frightened (Menacing), banished (Hurl Through Hell: the target leaves, the retarget rule runs, as for a drop), and forced moves (Pushing, Forceful Blow, Open Hand's push: `forceMoveAgent` on the copy, deterministic, so the only branch is the save). The rest are written on the copy as events but not valued (T8): Goading, Distracting, Disarming, Hamstring, Staggering, Sundering. |
| U4 | **Random picks are a uniform mixture** (T4): the maneuver over `npcManeuverOptions`, 1/k each; Brutal Strike over its known effects (L17: the ordered pairs of two different ones, as the roller draws them). |
| U5 | **Shield Bash** (`autoShieldBash`): always Prone, never the push; skipped on a downed or already-Prone target. The DP takes it after the swing's riders and branches on the save only. |
| U6 | **The Monk's Bonus Action gets a pure decider**, `npcDecideMonkBonusAction` → {Flurry, Hand of Healing, Martial Arts, none} + target, read by `npcMonkBonusAction` (refactor, golden unchanged). The DP takes it where the executor does (after the loop and Horde Breaker); its strikes are swings with the riders `npcMonkBonusAction` spends (Stunning Strike, Hand of Harm, the Open Hand rider), not the full `npcAfterSwing` pass. |
| U7 | **The spare Bonus Action gets a pure decider**, `npcDecideSpareBonusAction` → which of the four + target + weapon, read by `npcSpareBonusAction`. War Priest and the Psychic Blade are swings in the DP; Healing Light and Clairvoyant Combatant are events (`healing_light:<idx>`, `clairvoyant:<idx>`), their amounts listed in `unmodelled` (T7 tracks damage, not healing). |
| U8 | **The one-spell turn** (W3b3c): the plan from `npcPlanCasterCast` / `npcPlanAoeCast` on the copy (approach move, then re-plan, as the runners do); a fallback to the weapon turn runs the existing DP. Per target Layer 1 (`forecastSave` / `forecastSpellAttack`), with `npcPickMetamagic`'s choice. A save spell's condition (Hold Person, …) is a branch on the save like U3. |
| U9 | **An area spell's damage is shared**: the forecast conditions on the one damage roll, then the saves are independent per creature, so P(both drop) is exact. Branches are the joint save outcomes; past 8 creatures in the area, per-creature marginals only, listed in `unmodelled`. |
| U10 | **Out of W3b3** (T8): the spell's later-turn effects (repeat saves, durations, zones), concentration *taken* by the caster, healing amounts, summons. Breath weapons (the `Aoe` route's recharge actions) are in U8/U9 as an area save with shared damage. |
| U11 | **Tests** stay W3c (T10), with these added: a Trip's Prone giving the next swing advantage, a Stunning Strike branch, Legendary Resistance on a Shield Bash, Flurry with Open Hand topple, a Fireball on two creatures (shared roll). W3b2's drift script gains these scenes. |

**W3b3a as built (2026-12-29).** U1: `FixedSaveSpec` / `buildFixedSaveSpec(bm, saver, ability, dc,
roller, condition)` beside `rollFixedDcSave` (`combat_contested.cpp`), `forecast::pFixedSaveFails`,
binding `forecast_fixed_save`. `rollFixedDcSave` reads its auto-fail, Advantage / Disadvantage and
Legendary Resistance from the spec; Menacing reads its Advantage vs Frightened from it; the plain
rollers already roll what the spec says. `maneuverSaveDc` / `shieldBashSaveDc` are the one formula each
roller and the forecast read. Shield Bash and Ram moved into `AttackOfferSpec` (`shield_bash`,
`ram_prone`); `applyAttackResult` reads them. In the DP (`combat_forecast_turn.cpp`) a stage may hand
the part its chunk left standing to a `post` step: the maneuver is a uniform mixture over
`npcManeuverOptions` (Trip, Menacing, Pushing, Goading, Distracting, Disarming, each with its save);
Brutal Strike's effects over the known ones (L17: the unordered pairs); Stunning Strike's CON save
(Stunned, else slowed and exposed); Eldritch Smite's Prone; Hurl Through Hell (split by D, the CHA save
with Legendary Resistance, 8d10 Psychic, banished); Ram on the hit; Shield Bash after the riders. Stunned
and banished end the target's concentration. T7's creatures gain `conditions` (P(the turn applies it),
by name); condition events are `<name>:<idx>` in the branches. Tests: `tests/test_fixed_save.py` (each
roller 20k times against its spec, Luck, Bless, auto-fail, Legendary Resistance, Indomitable Might).
Checked on 7 scenes (`tools/debug/_w3b3_drift.py`: Battle Master, Open Hand Monk, Shield Master with
and without Legendary Resistance, Ram + Brutal Strike, Brutal Strike L17, Fiend Blade warlock), 8-30k
real turns each: every condition within noise. Found, kept as today's rule: `rollFixedDcSave` returns on an automatic failure before its Legendary Resistance check, so a Stunned creature can't spend one on a STR / DEX save (RAW it can); the spec matches. Found: consecutive engine seeds correlate (a Hurl
banish rate read 1% low over three runs); the drift scripts now spread their seeds (`7919 * k`). Rerunnable as `tools/forecast_drift.py` (tracked; the W3b2 and W3b3a scenes in one registry, `run [scenes] --n --seed`, JSON + HP-after histograms + a pull summary in `drift_out/`, gitignored): at N = 4000 all 66 quantities over 18 scenes sit within ±2σ.

**W3b3b as built (2026-12-29).** U6: `NpcMonkBonusChoice npcDecideMonkBonusAction(bm, idx, target,
attacked)` (Flurry + target + Mercy's heal + Open Hand rider, Hand of Healing, Martial Arts, none);
`npcMonkBonusAction` takes its choice. U7: `NpcSpareBonusChoice npcDecideSpareBonusAction(bm, idx,
last_target, from)` (Healing Light + dice, Clairvoyant Combatant, War Priest + weapon, the second
Psychic Blade + weapon), `from` the first option to consider; `npcSpareBonusAction` loops over it,
asking again past an option whose use fails, then runs the rest (Bardic Inspiration, …) as before.
`last_target` is `rx_.attack()`'s target when this creature made it. Golden unchanged (364/0). In
the DP, after the loop and Horde Breaker (whose children now carry on instead of ending), the Exec
gains a Bonus Action stage: the Monk's choice (Focus Point and Bonus Action spent on the copy), its
strikes one swing each (`SwingMode::Flurry` / `MartialArts`: an Unarmed Strike in the bonus slot;
a dropped target loses the strikes left), after a Flurry the turn's Stunning Strike when a Flurry hit
offered it, then the spare Bonus Action, split by the current target's D because War Priest and the
blade go at the weakest enemy in reach (`SwingMode::BonusAttack`, no rider pass). A Flurry hit: the
Open Hand rider (Topple, or Push a Prone target, a Plain save each), then from Mercy L11 a free Hand
of Harm; a Martial Arts hit: Stunning Strike, then Hand of Harm, by the Attack action's deciders.
Stunning Strike's save and Hand of Harm became members (`stunningSave`, `handOfHarm`) that the
Attack-action pipeline shares. Events: `flurry:<t>`, `martial_arts:<t>`, `open_hand:topple|push`,
`hand_of_healing:<i>`, `healing_light:<i>`, `clairvoyant:<i>`, `war_priest:<t>`, `psychic_blade:<t>`.
`tools/forecast_drift.py` gained `flurry`, `martial` (1 Focus Point: Stunning Strike, else Flurry,
then Martial Arts), `mercy` (L11, three strikes, a heal), `war_priest`, `soulknife`; at N = 10000 on
a fresh seed each sits within 1σ, and the full registry at N = 4000 has 2 of 78 quantities past 2σ
(both +2.2σ, the same one in `plain` and `stepin`). Left out: `known_limitations.md`, *The Bonus
Action after the loop*. Next: W3b3c (U8–U10), then the U11 tests in W3c.

**W3b3c as built (2026-12-29).** U8: `forecastTurn` routes an `Aoe` / `Caster` turn to
`CombatEngine::forecastSpellTurn` (`gui/combat_forecast_spell.cpp`), and the weapon DP is now
`forecastWeaponTurn`. On a copy: `npcPlanAoeCast` / `npcPlanCasterCast` (by the strategy's intent),
the approach move and the re-plan as `runAoeTurn` / `runCasterTurn` make them, then the one cast,
or their fallback (a fresh weapon turn; after a caster's approach, the weapon turn on the moved
board, its events led by the move; PreferAOE that still can't cast ends as `spell_no_cast`). The cast
is read as `executeSpellBody` resolves it: `npcMacroCastSlot`, `npcPickMetamagic`'s option (Careful's
spared set, Empowered's rerolls as an exact enumeration of the dice, Extended), Breath Weapon's type,
the target list from **`castBaseTargets` / `castFinalTargets`**, two pure helpers factored out of
`executeSpellBody` (the cap, Share Spells, the heal faction rule, the safe set with Careful and Sculpt
Spells, an Emanation's own square; logs unchanged, golden unchanged), and its gates (sealed apart, the
Globe, Psychic Scream's INT, Wail's hearing, Shield vs Magic Missile). Per target: the save from
`buildSpellSaveSpec`, a spell attack's hit and crit from `forecastSpellAttack`, the damage from
`buildSpellDamageSpec`'s groups, an instakill (Power Word Kill) as a drop, and `sp.conditions` on the
fail, the made save, the hit, or always (condition immunity, Pained vs charm immunity, the HP
threshold); an incapacitating condition ends the target's concentration. U9: an area's damage is one
roll R (the spec with no target, Affinity / Evocation on it as the engine spends them); given R and a
creature's save its damage is fixed, so the branches (each creature's `save:` / `fail:`, conditions,
`drop:`) are exact, and past 8 creatures (or 4096 combinations) only the marginals are kept. The
concentration saves are executeSpellBody's: one per die rolled, on the damage divided by the dice,
stopping at the first failure. Events: `cast:<spell>`, `metamagic:<option>`, `heal:<idx>`,
`<condition>:<idx>`; resources `cast:<spell>`, `slot L<n>`, `uses:` / `recharge:<spell>`, `Sorcery
Points`. U10's leave-outs are in `unmodelled` and `known_limitations.md`, *The one-spell turn*.
`tools/forecast_drift.py` gained `fireball` (two foes, one concentrating), `fireball_emp` (Empowered),
`burning` (Burning Hands after an approach move), `hold` (Hold Person upcast on two), `ray` and
`missile` (a monster's Scorching Ray and Magic Missile: PreferBlast casts only what costs no slot),
`eldritch` (Agonizing Blast, two beams); at N = 10000 on a fresh seed 22 of 26 quantities sit within
2σ; at N = 30000 on another seed Eldritch Blast and Scorching Ray sit within 1σ, and Burning Hands'
drop read +2.3σ (0.6 points low pooled over four runs), but a 30k-turn probe on a third seed
(`tools/debug/_w3b3c_probe.py`, the save and dice of each real cast) gives 0.2251 against 0.2250, with
P(fail) 0.597 and P(3d6 ≥ 12) 0.377: seed noise. The full registry at N = 4000: 6 of 104 quantities past 2σ, the largest 2.6σ.
Found, kept as today's rule: `executeSpellBody` makes one concentration save per die rolled (an 8d6
Fireball forces eight DC 10 saves; RAW is one save on the total). Committed 2026-12-30. Next: the
U11 tests in W3c.

**W3c as built (2026-12-30, 365/0).** `tests/test_forecast_l2.py` (T10 + U11), test-only, no engine change.
(a) Nine hand-worked cases, each composing Layer 1's pieces (`forecast_attack` with its `miss_margin`
/ `landed_pmf`, `forecast_save`, `forecast_fixed_save`, `forecast_rider_dice`) in Python the way the
turn's rules chain them, against `forecast_turn`: two swings (1d6 + 3) at two 6-HP foes, the retarget
after a drop (exact HP PMFs); Paladin 5's Divine Smite on the first hit, L1, L2 on a crit (exact
damage PMF); Sneak Attack once over two swings (exact PMF); Precision Attack on a miss within the die,
no maneuver after it (P and mean); Stunning Strike's two branches and the Advantage each gives the
next swing (P and mean); a Trip-only Battle Master (Huge foe, Frightened / Disarmed / Goaded /
Distracted set after `begin_turn`, which clears the last three) whose Prone gives the second swing
Advantage (exact PMF; the same turn without the Advantage differs by 0.26 HP); Legendary Resistance
on a Shield Bash (and Prone without it); Flurry's Topple, then Push on a Prone target, vs Stunned foes;
a Fireball on two 30-HP foes, P(both drop) = pf² · P(8d6 ≥ 30) (0.137, against 0.052 for independent
rolls). DCs read the engine's `prof_bonus` field. (b) Drift guard: every `tools/forecast_drift.py`
scene (30), 20k real turns each (seed 424242): HP-after TV ≤ 0.02 (worst 0.0138; `warlock` and
`mercy`, whose PMFs span 100+ values, sit at the 20k noise floor, 0.028 / 0.022, and are exempt from
the TV check only), every probability and the mean HP lost within 4σ (worst 2.3σ). 88 s in the
container. W3 complete. Next: W4.

## Resolved 2026-12-23

1. **D2.** α and λ: Easy and Normal keep the placeholders, and W7 tunes Hard. **M = 3.**
   "Down" became the fractional out gate $d_c = 1 - P(\text{acts in round } M+1)$, which
   covers held, Banished, Forcecaged and Dominated creatures. The weights became the HP
   swing per round (damage + healing + control); $w_{\min} = 1$ HP/round is only a
   divide-by-zero guard. The end-of-horizon "healing reserve" term was discussed and
   left out; add it only if W5/W7 show healers still undervalued.
2. **D5.** The branch limits come from W5.
3. **D6.** (a): the real rules run on copies.
4. **D9.** A "Fork here" button in W1, writing one top-level snapshot.
5. **D10.** Best on Hard, softmax on Easy and Normal; ≤ 50 ms.
6. **D12.** Fix F1–F4 now (W8, before W1).
