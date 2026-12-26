# Handoff: 6b.5 bonus review, and FEATURE_VERSION 5

*Written 2026-12-22 at 8339b93 (355/0). Parent: `plans/NPC_6B5_HANDOFF.md` (N1–N10, FROZEN).
Plan: `NPC_LEARNING_PLAN.md` 6b.5. Two items stand between here and the N9 check and N10 re-record.*

## Where things stand

- Steps 1–3 of the 6b.5 handoff are done and committed in 8339b93: `analysis/spell_values.py` and
  its test, and `arena.band_draw` reading `pc_band_draw.spell_bonus` (N7).
- **The measurement** (N1) is ten 6k batches, seeds 1–10, `experiments/spellvals_6k_s{1..10}_05168dc`,
  read as one: **60,000 encounters, 228,376 band draws**. It is split across ten batches because
  the single 60k run was OOM-killed. That leak is fixed in 8339b93 (`plans/ARENA_MEMORY_LEAK_HANDOFF.md`),
  so a single 60k run would now finish. There's no need to redo the measurement.
- **The output** is in `experiments/spellvals_6k_s1_05168dc/analysis/`:
  - `spell_values.md`: the report (per-spell δ, CIs, bonuses, N4 bins, N8 check)
  - `spell_bonus.json`: the proposed `spell_bonus` snippet
- Summary: 97 spells with ≥ 200 offers; **54 bonuses moved off 1.1**. Shrinkage τ² = 0.00154,
  σ = 0.0439. The rebuilt φ matches the recorded one (median error 0, 92.7% within 0.01).
- **N8 passed:** the new draw policy's 2-round reward is +0.1525 against the recorded +0.1460,
  a difference of +0.0065 (95% CI +0.0061 … +0.0068).
- `gui/npc_automation_config.json` is **not edited yet**. It still has only `bonus: 1.1`.

## Item 1: the user's review of the proposed bonuses (N7: "made by hand and reviewed")

The user reads the report and decides whether the JSON goes into the config as is, with edits, or
not yet. The new session should lay out the points below for them, not decide them.

**Large movers to look at** (2-round δ, then the bonus):

| Up (bonus → 2.0+) | Down (bonus → 0–0.2) |
|---|---|
| Wail of the Banshee +0.117 → 2.50 | Scorching Ray −0.141 → 0.00 |
| Earthquake +0.086 → 2.50 | Entangle −0.095 → 0.00 |
| Healing Word +0.068 → 2.40 | Inflict Wounds −0.077 → 0.00 |
| Ice Storm +0.058 → 2.40 | Dominate Person −0.075 → 0.00 |
| Shatter, Weird, Insect Plague, Heal, Incendiary Cloud, Psychic Scream, Cone of Cold | Wall of Force, Finger of Death, Hideous Laughter, Fear, Divine Word, Haste, Eyebite, Command, Guiding Bolt, Harm, Flesh to Stone, Shining Smite, Charm Person, Ensnaring Strike |

**Things that may be measurement artefacts, not true spell worth.** Each one is a question for
the user, and the 3-round check (r3) and the fight result agree in sign with r2 on most of them:

1. **Control spells score low as a group:** Command, Hold Monster, Hideous Laughter, Fear,
   Dominate Person, Eyebite, Wall of Force, Forcecage, Banishment, Entangle, Charm Person. φ is HP
   only. A held or banished enemy is worth something only through HP the party then deals or
   avoids within 2–3 rounds. Is that a fair price, or does φ undervalue control (the same worry
   that moved N3 from 1 round to 2)?
2. **Buffs and summons score low:** Haste 0.00, Greater Invisibility 0.38, Conjure Animals 0.63.
   Summons sit outside φ by design (see the tool's docstring), and buffs pay back slowly.
3. **Scorching Ray at −0.141** is the largest negative, from 4,343 offers. That's large enough to
   suggest a problem in how the engine plays it (targeting or ray split), not just a weak spell.
   That would be worth a look before it is set to 0.
4. **Finger of Death −0.069, Harm −0.055, Divine Word −0.062** are strong high-level spells
   scored as worse than the default. Possibly the same kind of issue, or the default at those
   levels (a level 17+ martial's attacks) is simply strong.
5. **The "mean targets" column reads 0.0 for every area spell** (Sunburst, Ice Storm, Meteor Swarm,
   Fireball…). So N4's "enemies caught" bin is effectively empty for area spells. It's a report
   bug, not a bonus bug: the bonus doesn't use it. Fix or note it.
6. **Kept at 1.1 because the CI covers 0:** Power Word Kill (+0.009), Sunburst, Power Word Heal, Aid,
   Hold Person, Mass Cure Wounds, Hypnotic Pattern, Bless, Cloud of Daggers, Invisibility,
   Yolande's Regal Presence. **Kept for few offers:** Investiture of Wind (160 offers, δ −0.28,
   probably broken in play), Hunger of Hadar (4 offers).

**When the user approves:** copy `spell_bonus` from `spell_bonus.json` into
`gui/npc_automation_config.json` `pc_band_draw`, with any edits they ask for, and add a line to
its `_doc`. This is a data edit, so the full suite isn't needed (`feedback_data_changes_no_suite`).
`tests/test_arena.py` covers the reader. Commit only when asked.

## Item 2: raise FEATURE_VERSION to 5

- `gui/ml/features.py` line 23 still says `FEATURE_VERSION = 4`, but its comment and commit 05168dc
  already added the v5 layout (`condition_gate`, `gate_holds`). The plan (amended 2026-12-21)
  says v5. The constant was never raised.
- Consequence: the ten `spellvals_6k_*_05168dc` batches have v5 features, but their manifests say
  `"feature_version": 4`. That doesn't matter for 6b.5, which never reads features. They must not
  be used for training, though, and after the bump they will be refused, which is correct.
- **Change:** `FEATURE_VERSION = 5`. `tests/test_ml_bc.py` uses `F.FEATURE_VERSION + 1` and needs
  no change. Run the full suite (`./test.sh`) and confirm 355/0 and the determinism golden. Note
  in the plan that the `spellvals_6k_*_05168dc` manifests say v4 but carry the v5 layout.
- It must land **before** N10's re-record, so the new batch says v5. It doesn't depend on Item 1
  and can be done first.

## After both

N9 (1000-episode held-out batch, before and after: band-draw share split by 2/3/4 options, NPC
win rate vs 25.6%, `slot_table.py`, realised r2/r3, parity 300 each, `audit_sample.py`), then
"As built: 6b.5" in the plan, then N10 (re-record `bc_l4macro_6k_<commit>` with the 6b.4 command,
retrain and re-gate Step 6), then Step 7. Each piece is tested and committed on its own (K10).

All runs happen in the container (`./test.sh`; `docker run --rm -v "$HOME":/home/user rpg_map -c
"cd /home/user/Claude/DND && …"`).
