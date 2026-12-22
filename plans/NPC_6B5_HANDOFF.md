# 6b.5 handoff: measured spell values, retuned band bonuses

*Written 2026-12-21 at 05168dc (354/0). Plan: `NPC_LEARNING_PLAN.md` Step 6b, the 6b.5 entry and
K1. Previous step: "As built: 6b.4". Decisions N1–N10 below are **FROZEN 2026-12-21** (user: N3 changed to a
2-round swing, 3-round as the check; questions 2–4 accepted).*

## Where things stand

- **6b.1's draw** (`arena.band_draw`, generated PCs only) picks between the PC's default choice
  (Level 4's, scored 0) and each castable current-band spell (scored `bonus`). The pick is a softmax
  at `temperature` (`npc_automation_config.json` `pc_band_draw`: bonus 1.1, temperature 1.0,
  heal_below 0.5). Every band spell gets the same bonus. 6b.5 replaces that one number with one
  bonus per spell, set from measured values.
- **Propensities are recorded** (K5): the `decisions` table has `band_options` ("Kind: Spell", or
  the default's kind), `band_probs`, `band_pick` and `band_default`, null when no draw was made.
- **What `bc_l4macro_6k_4de` holds** (6000 episodes; the probe is `tools/debug/_6b5_draws.py`,
  untracked):
  - 321,916 decisions, of which **22,948 have a band draw**. 18,932 draws have 2 options, 3,932
    have 3 and 84 have 4.
  - 115 band spells were offered: 57 of them at least 200 times, 98 at least 50 times.
  - The smallest draw probability is **0.0999**, so an inverse weight is at most about 10.
  - Most offered: Healing Word 3002, Fireball 2158, Guiding Bolt 1934, Command 1933, Hold Person
    1550, Power Word Kill 1469, Chromatic Orb 1365, Radiance of the Dawn 1273, Steel Wind Strike
    1267, Scorching Ray 1092.
- **The 4de batch's features are stale** (version 4; HEAD builds version 5). The `decisions`,
  `damage` and `creatures` tables don't depend on the feature version, so 6b.5's analysis can
  read the batch. Only `Decisions` / train / gate refuse it.
- **HP over time can be rebuilt** from `damage` (`hp_before` / `hp_after`) and `creatures` (max
  HP, side). The first task checks that heals and temp HP are recorded too (see N3).

## Decisions (N1–N10, FROZEN 2026-12-21)

| # | Decision |
|---|---|
| N1 | **Data.** A dedicated measurement batch at HEAD: **30,000 episodes, `--split train`, seed 1**, l4-macro, round cap 20. That's about 6 min on 16 jobs and about 115k draws, so most of the 57 common spells get 1000+ offers. The held-out split is kept back to check the new bonuses (N9). 4de is used for a first pass while the tool is being written. **Size check:** read the per-spell CI widths from the 4de pass and scale the episode count by (current width / needed width)²; 30,000 unless that pass shows it is too few, in which case 60,000. |
| N2 | **The quantity measured.** For each band spell *s*: the value of picking *s* minus the value of picking the default, **on the draws where both were offered**. Estimated by self-normalised inverse-propensity weighting (IPW) with the recorded `band_probs`, and a bootstrap 95% CI that resamples **encounters**, not draws, since draws in one fight are correlated. |
| N3 | **Reward, primary: 2-round HP swing.** φ = own side's HP share − the other side's (as in `arena.side_hp_frac`, Step 7's shaping term). The reward of a draw is the change in φ from the decision to the start of the same PC's **second** next turn, or to the end of the fight if that comes first. A one-round swing was rejected (user): it undervalues concentration and other lasting effects, which are enormously useful. **Check: the 3-round swing** (to the start of the PC's third next turn, or fight end), computed the same way and reported beside it. **Also reported, not used:** the fight's end result (+1 / 0 / −1); its signal is diluted over about 7 later draws per PC. First task: confirm `damage` covers heals and temp HP, or that `effects` carries them. If not, φ uses damage only and says so. |
| N4 | **Context bins, report only.** Values are tabulated by PC level band (1–4, 5–8, 9–12, 13–16, 17–20), the slot level used, the target's HP against the spell's gate (`kills_target` / `gate_holds`, where there is one), and enemies caught (1, 2–3, 4+, area spells only). Bins with under 100 offers are merged into their row's total. Example row: "17–20, 9th slot, target ≤ 100 HP: Power Word Kill vs default". |
| N5 | **Bonuses are per spell, not per context.** The engine reads one bonus per spell name. Context-dependent choice is Step 7's job: PPO sees the features. 6b.5 only gives it sensible starting priors. Gated spells (Power Word Kill / Stun / Pain) are already offered only where the engine can cast them, and their bins in the report show whether the gate matters. |
| N6 | **From value to bonus.** Shrink each spell's difference δ̂ toward 0 by its CI (empirical Bayes, normal–normal), then **bonus_s = clip(1.1 + δ̃_s / σ, 0, 2.5)**, where σ is chosen so that the middle half of the spells spans ±0.5 around 1.1. A spell with under 200 offers, whose CI covers 0, or whose 2-round and 3-round estimates disagree in sign, keeps 1.1. Temperature stays 1.0. Done **once** (K1). |
| N7 | **Where the bonuses live.** `npc_automation_config.json` `pc_band_draw.spell_bonus`: `{spell name: bonus}`, with `bonus` (1.1) as the default for spells not listed. `arena.band_draw` reads it. The table is produced by a new `analysis/spell_values.py`, which writes the Markdown report and the JSON snippet. The config edit itself is made by hand and reviewed. |
| N8 | **Off-policy check before re-recording.** From the same data, IPW-estimate the mean 2-round reward of the new draw policy against the current one. If the new one isn't at least as good inside its CI, look at the outliers before going on. |
| N9 | **Validation after the change.** A 1000-episode held-out batch, before and after. Report: share of draws going to a band spell (also split by 2 / 3 / 4 options, since several high bonuses on one draw squeeze the default), NPC win rate (6b.4: 25.6%), the slot-level table (`analysis/slot_table.py`), the realised 2-round and 3-round reward per draw, parity (300 each), and `audit_sample.py`. The determinism golden uses no generated PCs and should not change. |
| N10 | **Then re-record and retrain, once.** Re-record `bc_l4macro_6k_<commit>` with the 6b.4 command at the 6b.5 commit (feature version 5), retrain and re-gate Step 6 on it. That one retrain covers the v5 feature change too: the 4de checkpoint no longer loads. Step 7 starts from those weights. Each piece is tested and committed on its own (K10). |

**Not in scope.** The 34 band spells that are never offered (summons, buffs no kind proposes;
"As built: 6b.1" → *Open*): with no offers they get no measurement, and they keep 1.1. NPC
casters keep the argmax (K4). Engine forking to try each option isn't available (6b.5 entry).

## Questions for the user (answered 2026-12-21)

1. Is the reward right: one-round HP swing as primary, with the fight result reported only (N3)?
   **No: 2-round swing primary, 3-round as the check.**
2. Should bonuses be per spell, or per spell and PC level band (N5)? Per band would give 5× the
   bonuses and need about 5× the data. **Per spell.**
3. Are N6's limits right: bonus range 0–2.5, middle half of the spells ±0.5? At 2.5 a band spell
   against a lone default is picked 92% of the time; at 0, 50%. **Yes.**
4. Is the size right: 30,000 measurement episodes (N1)? **Yes, sized from the 4de pass.**

## Steps once frozen

1. `analysis/spell_values.py`: read a batch, rebuild φ per turn and the 2- and 3-round swings (N3), join the draws, IPW +
   encounter bootstrap (N2), bins (N4), shrinkage + bonus map (N6). Write the report and the
   bonus JSON. Test: `tests/test_spell_values.py`, on a hand-built record where the answer is
   known. Register it in `tests/run_all_tests.py`.
2. A first pass on `bc_l4macro_6k_4de`. Then record the N1 batch and run the tool on it.
3. `arena.band_draw` reads `spell_bonus` (N7). Test: a listed spell's probability follows its
   bonus; an unlisted spell gets the default.
4. N8, then the config edit, then N9.
5. "As built: 6b.5" in the plan. Then N10.

All runs happen in the container (`./test.sh`; `docker run … rpg_map -c "cd /home/user/Claude/DND
&& …"`).
