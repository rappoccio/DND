# Spell values for generated PCs

This document measures, from recorded fights, how much each spell is worth to a generated player character in the headless arena, and turns that measurement into a per-spell draw weight. An interactive copy with sortable, filterable tables is in [`SPELL_ANALYSIS.html`](SPELL_ANALYSIS.html); it is the same content.

## Background: the band draw

When a generated PC takes its turn, it first works out a **default** action: whatever its script, or the Level 4 policy, would do. If it can also cast one or more spells from its level band (its **band spells**), it makes a weighted random choice, the **band draw**, between the default and each band spell. The choice is a softmax: a band spell scores its weight, a default that is not a band spell scores 0. Until now every band spell had the same weight, 1.1, which makes a band spell about three times as likely as a weapon-attack default. The draw is there so that recorded fights show PCs casting a realistic variety of spells. This analysis replaces the flat weight with a measured one per spell.

## Data

60,000 fights from 10 batches (`spellvals_6k_s1_05168dc` … `spellvals_6k_s10_05168dc`), recorded at commit `05168dc` with `gui/arena.py run --record` on the training scenarios (each batch's `manifest.json` notes that the working tree had uncommitted changes). They contain 228,376 band draws. 97 spells were offered at least 200 times, which is the minimum for a measured weight.

## Method

- **Reward.** φ is the PC side's remaining HP share minus the NPC side's, counting the creatures that started the fight (summons are excluded from both sides). The reward of a draw is the change in φ from the start of the PC's turn to the same point in the initiative order two rounds later, or to the end of the fight if that comes first. The 3-round change is computed as a check; the fight's result (+1 PC win, −1 NPC win, 0 draw) is reported but never used.
- **Contrast.** For each spell, δ is the average reward of picking it minus the average reward of picking the default, over the draws that offered both. Each average uses inverse-propensity weights from the recorded draw probabilities, so the comparison is not biased by which situations offer which spells.
- **Uncertainty.** 95% intervals come from a bootstrap that resamples whole fights.
- **Weight.** Each δ is shrunk toward 0 (normal–normal empirical Bayes) and mapped to weight = clip(1.1 + δ̃/σ, 0.0, 2.5), where σ is the inter-quartile range of the shrunk δ (here τ² = 0.00154 and σ = 0.0439).
- **Kept at 1.1.** A spell keeps the flat weight if it had fewer than 200 offers, if its 2-round interval includes 0, or if its 2-round and 3-round δ disagree in sign.
- **Check.** The new weights are scored off-policy: the same recorded draws, reweighted to the probabilities the new weights would give, estimate the mean 2-round reward of the new draw policy.

## Results

- **54 of 97 measured spells move off 1.1.** 23 go up and 31 go down; 43 stay because their interval includes 0, and 2 stay for too few offers.
- **The new weights do better.** Mean 2-round reward per draw: recorded +0.1460, new +0.1525, a gain of +0.0065 (95% interval +0.0061 … +0.0068; effective sample 200,044 of 228,376 draws). The gain is small but clearly above 0.
- **Largest increases:** Earthquake (2.50), Wail of the Banshee (2.50), Ice Storm (2.40), Healing Word (2.40), Shatter (2.34), Weird (2.32).
- **Largest decreases:** 12 spells drop to 0.00: Command, Divine Word, Dominate Person, Entangle, Eyebite, Fear, Finger of Death, Haste, Hideous Laughter, Inflict Wounds, Scorching Ray, Wall of Force. The next lowest are Guiding Bolt (0.02), Harm (0.05), Flesh to Stone (0.09), Shining Smite (0.16), Ensnaring Strike (0.20), Charm Person (0.21).
- **Status.** The weights in `SPELL_ANALYSIS.md` are proposed. They take effect when they are copied into `pc_band_draw.spell_bonus` in `gui/npc_automation_config.json`.

**Table 1. Every band spell.** δ is the 2-round reward of picking the spell minus that of picking the default, on draws that offered both; the 95% interval is for the 2-round δ. Weight is the proposed draw weight (1.10 = unchanged).

| Spell | Offers | Picks | δ 2 rounds | CI low | CI high | δ 3 rounds | δ fight result | Weight | Kept at 1.1 because | Default was a band spell | Most common default |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|---:|---|
| Chromatic Orb | 14302 | 8030 | +0.0322 | +0.0229 | +0.0415 | +0.0262 | +0.0368 | 1.82 |  | 37% | Blast: Scorching Ray 36% |
| Power Word Kill | 14263 | 9242 | +0.0088 | -0.0011 | +0.0182 | -0.0018 | +0.0021 | 1.10 | CI covers 0 | 0% | AoE: Fireball 24% |
| Steel Wind Strike | 12460 | 9220 | +0.0139 | +0.0049 | +0.0235 | +0.0103 | +0.0071 | 1.41 |  | 0% | Kite 95% |
| Guiding Bolt | 11354 | 6900 | -0.0486 | -0.0603 | -0.0385 | -0.0500 | -0.0413 | 0.02 |  | 25% | Attack 32% |
| Command | 10243 | 4980 | -0.0533 | -0.0641 | -0.0395 | -0.0540 | -0.0799 | 0.00 |  | 19% | Blast: Scorching Ray 29% |
| Dissonant Whispers | 8844 | 5294 | +0.0167 | +0.0040 | +0.0293 | +0.0141 | +0.0123 | 1.47 |  | 15% | Attack 38% |
| Hold Monster | 8375 | 5412 | -0.0264 | -0.0393 | -0.0136 | -0.0266 | -0.0461 | 0.52 |  | 0% | Attack 34% |
| Sunburst | 8360 | 5863 | +0.0068 | -0.0042 | +0.0184 | +0.0060 | +0.0318 | 1.10 | CI covers 0 | 0% | AoE: Radiance of the Dawn 61% |
| Ice Storm | 7821 | 5643 | +0.0583 | +0.0475 | +0.0705 | +0.0485 | +0.0415 | 2.40 |  | 0% | Attack 75% |
| Storm of Vengeance | 7040 | 5264 | -0.0180 | -0.0306 | -0.0070 | -0.0176 | +0.0235 | 0.70 |  | 0% | AoE: Call Lightning 26% |
| Charm Person | 6765 | 2963 | -0.0402 | -0.0533 | -0.0266 | -0.0369 | -0.0637 | 0.21 |  | 71% | Control: Command 47% |
| Meteor Swarm | 6680 | 4257 | +0.0326 | +0.0175 | +0.0492 | +0.0255 | +0.0146 | 1.81 |  | 0% | AoE: Fireball 96% |
| Spike Growth | 5060 | 3793 | -0.0272 | -0.0442 | -0.0091 | -0.0303 | -0.0841 | 0.51 |  | 0% | Kite 100% |
| Power Word Heal | 4861 | 2509 | -0.0063 | -0.0250 | +0.0107 | -0.0179 | +0.0197 | 1.10 | CI covers 0 | 0% | Heal: Healing Word 89% |
| Mass Heal | 4708 | 2537 | +0.0339 | +0.0165 | +0.0508 | +0.0215 | +0.0438 | 1.83 |  | 0% | Heal: Healing Word 67% |
| Banishment | 4507 | 3251 | -0.0192 | -0.0355 | -0.0035 | -0.0109 | +0.0245 | 0.68 |  | 0% | Attack 89% |
| Scorching Ray | 4343 | 1972 | -0.1406 | -0.1584 | -0.1225 | -0.1348 | -0.1079 | 0.00 |  | 37% | AoE: Radiance of the Dawn 56% |
| Power Word Stun | 4086 | 2714 | -0.0211 | -0.0381 | -0.0029 | -0.0197 | -0.0627 | 0.64 |  | 0% | Attack 23% |
| Fire Storm | 4058 | 2805 | +0.0399 | +0.0223 | +0.0568 | +0.0416 | +0.0469 | 1.96 |  | 0% | AoE: Spirit Guardians 27% |
| Flame Strike | 3887 | 2941 | -0.0210 | -0.0366 | -0.0040 | -0.0191 | -0.0057 | 0.64 |  | 0% | Attack 72% |
| Forcecage | 3867 | 2677 | -0.0195 | -0.0345 | -0.0010 | -0.0198 | -0.0324 | 0.68 |  | 0% | Attack 30% |
| Cure Wounds | 3609 | 1540 | +0.0188 | +0.0019 | +0.0361 | +0.0204 | +0.0414 | 1.51 |  | 100% | Heal: Healing Word 89% |
| Conjure Animals | 3300 | 2444 | -0.0219 | -0.0394 | -0.0033 | -0.0218 | -0.0631 | 0.63 |  | 0% | Kite 100% |
| Aid | 2934 | 1807 | +0.0022 | -0.0215 | +0.0215 | -0.0038 | -0.0371 | 1.10 | CI covers 0 | 0% | Attack 59% |
| Hold Person | 2818 | 1829 | -0.0167 | -0.0387 | +0.0059 | -0.0019 | +0.0410 | 1.10 | CI covers 0 | 0% | Attack 69% |
| Haste | 2813 | 2096 | -0.0554 | -0.0783 | -0.0357 | -0.0391 | -0.0628 | 0.00 |  | 0% | Attack 97% |
| Blight | 2677 | 1834 | -0.0263 | -0.0505 | -0.0051 | -0.0309 | -0.0750 | 0.55 |  | 0% | Heal: Healing Word 35% |
| Mass Cure Wounds | 2614 | 1849 | +0.0034 | -0.0146 | +0.0196 | +0.0036 | +0.0052 | 1.10 | CI covers 0 | 0% | Heal: Healing Word 86% |
| Eyebite | 2546 | 1620 | -0.0539 | -0.0789 | -0.0315 | -0.0598 | -0.0827 | 0.00 |  | 0% | Control: Command 18% |
| Weird | 2536 | 1218 | +0.0601 | +0.0342 | +0.0883 | +0.0494 | +0.0427 | 2.32 |  | 0% | Support: Blade Ward 42% |
| Inflict Wounds | 2516 | 1263 | -0.0771 | -0.0946 | -0.0589 | -0.0853 | -0.1064 | 0.00 |  | 100% | Heal: Healing Word 100% |
| Hypnotic Pattern | 2465 | 1626 | -0.0094 | -0.0323 | +0.0150 | -0.0119 | -0.0243 | 1.10 | CI covers 0 | 0% | Control: Hold Person 32% |
| Bless | 2435 | 1374 | -0.0116 | -0.0360 | +0.0134 | -0.0127 | +0.0244 | 1.10 | CI covers 0 | 45% | Blast: Sacred Flame 55% |
| Incendiary Cloud | 2413 | 1462 | +0.0505 | +0.0251 | +0.0776 | +0.0579 | +0.1621 | 2.13 |  | 0% | AoE: Fireball 75% |
| Power Word Fortify | 2364 | 1532 | +0.0329 | +0.0134 | +0.0545 | +0.0303 | +0.0523 | 1.80 |  | 0% | Heal: Healing Word 88% |
| Ensnaring Strike | 2359 | 1776 | -0.0433 | -0.0650 | -0.0201 | -0.0366 | -0.0267 | 0.20 |  | 0% | Attack 100% |
| Fireball | 2250 | 1430 | +0.0282 | +0.0014 | +0.0565 | +0.0272 | +0.0202 | 1.67 |  | 2% | AoE: Radiance of the Dawn 47% |
| Wall of Fire | 2100 | 1393 | +0.0344 | +0.0052 | +0.0690 | +0.0222 | +0.0775 | 1.77 |  | 0% | AoE: Fireball 44% |
| Cloud of Daggers | 2058 | 1307 | +0.0195 | -0.0084 | +0.0465 | +0.0115 | -0.0097 | 1.10 | CI covers 0 | 0% | Control: Hold Person 60% |
| Hideous Laughter | 2049 | 971 | -0.0670 | -0.0958 | -0.0381 | -0.0709 | -0.1041 | 0.00 |  | 0% | Control: Hold Person 74% |
| Yolande's Regal Presence | 2048 | 1504 | -0.0028 | -0.0269 | +0.0173 | +0.0038 | +0.0766 | 1.10 | CI covers 0 | 0% | Attack 100% |
| Moonbeam | 2027 | 1511 | -0.0291 | -0.0506 | -0.0061 | -0.0206 | +0.0064 | 0.49 |  | 0% | Attack 100% |
| Invisibility | 2006 | 1472 | -0.0208 | -0.0427 | +0.0015 | -0.0281 | -0.0918 | 1.10 | CI covers 0 | 0% | Attack 100% |
| Mass Healing Word | 2003 | 1196 | +0.0201 | -0.0081 | +0.0462 | +0.0137 | +0.0425 | 1.10 | CI covers 0 | 0% | Heal: Healing Word 77% |
| Shatter | 1913 | 936 | +0.0608 | +0.0345 | +0.0866 | +0.0538 | +0.0502 | 2.34 |  | 72% | AoE: Thunderwave 72% |
| Shining Smite | 1894 | 1446 | -0.0455 | -0.0695 | -0.0210 | -0.0372 | -0.0171 | 0.16 |  | 0% | Attack 100% |
| Delayed Blast Fireball | 1798 | 963 | +0.0292 | -0.0009 | +0.0592 | +0.0234 | +0.0557 | 1.10 | CI covers 0 | 0% | AoE: Fireball 98% |
| Reverse Gravity | 1783 | 1095 | +0.0193 | -0.0106 | +0.0478 | +0.0139 | -0.0889 | 1.10 | CI covers 0 | 0% | Support: Haste 25% |
| Contagion | 1761 | 1332 | -0.0276 | -0.0515 | -0.0028 | -0.0266 | -0.0310 | 0.52 |  | 0% | Heal: Healing Word 57% |
| Chain Lightning | 1757 | 650 | -0.0345 | -0.0777 | +0.0113 | -0.0367 | -0.1327 | 1.10 | CI covers 0 | 0% | AoE: Fireball 97% |
| Healing Word | 1721 | 705 | +0.0676 | +0.0355 | +0.1015 | +0.0786 | +0.0772 | 2.40 |  | 0% | Attack 100% |
| Beacon of Hope | 1713 | 1293 | -0.0097 | -0.0306 | +0.0096 | -0.0043 | -0.0104 | 1.10 | CI covers 0 | 0% | Attack 100% |
| Cone of Cold | 1638 | 1005 | +0.0515 | +0.0179 | +0.0829 | +0.0517 | +0.1175 | 2.10 |  | 0% | AoE: Fireball 91% |
| Finger of Death | 1635 | 875 | -0.0694 | -0.1072 | -0.0314 | -0.0767 | -0.1118 | 0.00 |  | 0% | AoE: Fireball 68% |
| Harm | 1587 | 1002 | -0.0548 | -0.0866 | -0.0205 | -0.0777 | -0.1581 | 0.05 |  | 0% | AoE: Spirit Guardians 53% |
| Vitriolic Sphere | 1563 | 948 | -0.0084 | -0.0476 | +0.0222 | -0.0059 | +0.0566 | 1.10 | CI covers 0 | 0% | AoE: Fireball 87% |
| Thunderwave | 1560 | 887 | -0.0088 | -0.0348 | +0.0154 | -0.0116 | +0.0623 | 1.10 | CI covers 0 | 26% | Control: Entangle 43% |
| Wall of Force | 1556 | 693 | -0.0717 | -0.1092 | -0.0332 | -0.0747 | -0.0422 | 0.00 |  | 0% | AoE: Fireball 42% |
| Spirit Guardians | 1544 | 738 | +0.0465 | +0.0053 | +0.0869 | +0.0408 | +0.0190 | 1.92 |  | 15% | AoE: Radiance of the Dawn 52% |
| Detonate | 1523 | 1155 | +0.0069 | -0.0206 | +0.0364 | +0.0026 | +0.0443 | 1.10 | CI covers 0 | 0% | Blast: Guiding Bolt 88% |
| Greater Invisibility | 1462 | 1104 | -0.0365 | -0.0700 | -0.0096 | -0.0453 | +0.0356 | 0.38 |  | 0% | Control: Command 36% |
| Sunbeam | 1430 | 964 | -0.0166 | -0.0470 | +0.0164 | -0.0220 | +0.0373 | 1.10 | CI covers 0 | 0% | AoE: Call Lightning 48% |
| Fear | 1347 | 868 | -0.0659 | -0.0982 | -0.0381 | -0.0529 | -0.0424 | 0.00 |  | 34% | Kite 35% |
| Disintegrate | 1269 | 461 | -0.0498 | -0.1010 | +0.0012 | -0.0512 | -0.0604 | 1.10 | CI covers 0 | 0% | AoE: Fireball 97% |
| Sleet Storm | 1238 | 938 | -0.0310 | -0.0568 | -0.0012 | -0.0452 | -0.1082 | 0.48 |  | 0% | Control: Hold Person 100% |
| Divine Word | 1153 | 781 | -0.0621 | -0.0968 | -0.0218 | -0.0660 | -0.0669 | 0.00 |  | 0% | AoE: Spirit Guardians 35% |
| Conjure Woodland Beings | 1146 | 890 | -0.0159 | -0.0436 | +0.0134 | -0.0125 | -0.0086 | 1.10 | CI covers 0 | 0% | Kite 100% |
| Polymorph | 1118 | 823 | -0.0050 | -0.0401 | +0.0282 | -0.0148 | -0.1012 | 1.10 | CI covers 0 | 0% | Attack 61% |
| Irresistible Dance | 1030 | 782 | -0.0033 | -0.0353 | +0.0300 | +0.0035 | -0.0161 | 1.10 | CI covers 0 | 0% | Attack 100% |
| Heal | 1028 | 628 | +0.0575 | +0.0210 | +0.0970 | +0.0538 | +0.0652 | 2.15 |  | 0% | Heal: Healing Word 100% |
| Black Tentacles | 967 | 729 | +0.0315 | -0.0228 | +0.0922 | +0.0307 | +0.0586 | 1.10 | CI covers 0 | 0% | Support: Blade Ward 33% |
| Blade Barrier | 942 | 627 | -0.0099 | -0.0550 | +0.0417 | -0.0076 | +0.0314 | 1.10 | CI covers 0 | 0% | AoE: Radiance of the Dawn 64% |
| Mass Suggestion | 937 | 446 | +0.0018 | -0.0417 | +0.0450 | +0.0053 | +0.0706 | 1.10 | CI covers 0 | 0% | Control: Command 54% |
| Dominate Monster | 932 | 559 | -0.0059 | -0.0412 | +0.0292 | +0.0171 | +0.0121 | 1.10 | CI covers 0 | 0% | Control: Command 53% |
| Entangle | 913 | 433 | -0.0954 | -0.1278 | -0.0637 | -0.1001 | -0.0813 | 0.00 |  | 100% | AoE: Spike Growth 100% |
| Wail of the Banshee | 892 | 658 | +0.1170 | +0.0804 | +0.1553 | +0.0952 | +0.1034 | 2.50 |  | 0% | Control: Hypnotic Pattern 43% |
| Burning Hands | 889 | 426 | +0.0515 | +0.0023 | +0.1029 | +0.0671 | +0.0166 | 1.95 |  | 0% | Blast: Eldritch Blast 100% |
| Dominate Person | 857 | 520 | -0.0752 | -0.1135 | -0.0351 | -0.0875 | -0.1836 | 0.00 |  | 1% | Control: Hypnotic Pattern 62% |
| Earthquake | 838 | 634 | +0.0861 | +0.0490 | +0.1238 | +0.0970 | +0.0775 | 2.50 |  | 0% | Control: Sleet Storm 47% |
| Call Lightning | 742 | 463 | +0.0152 | -0.0300 | +0.0605 | -0.0106 | +0.0126 | 1.10 | CI covers 0 | 0% | Blast: Guiding Bolt 63% |
| Power Word Pain | 708 | 529 | -0.0261 | -0.0693 | +0.0175 | -0.0376 | -0.0456 | 1.10 | CI covers 0 | 0% | Blast: Guiding Bolt 29% |
| Mental Prison | 694 | 530 | +0.0421 | -0.0027 | +0.0889 | +0.0593 | +0.0693 | 1.10 | CI covers 0 | 0% | Blast: Guiding Bolt 55% |
| Fire Shield | 649 | 497 | -0.0215 | -0.0689 | +0.0294 | -0.0049 | +0.0117 | 1.10 | CI covers 0 | 0% | AoE: Spirit Guardians 76% |
| Freezing Sphere | 643 | 217 | -0.0261 | -0.1011 | +0.0626 | -0.0421 | -0.0783 | 1.10 | CI covers 0 | 0% | AoE: Fireball 97% |
| Sleep | 627 | 366 | +0.0022 | -0.0365 | +0.0421 | +0.0040 | +0.0460 | 1.10 | CI covers 0 | 77% | Control: Hold Person 77% |
| Vampiric Touch | 601 | 383 | -0.0428 | -0.0844 | +0.0049 | -0.0288 | -0.0877 | 1.10 | CI covers 0 | 24% | Heal: Healing Word 58% |
| Maze | 595 | 254 | +0.0040 | -0.0471 | +0.0632 | +0.0137 | -0.0488 | 1.10 | CI covers 0 | 0% | Support: Blade Ward 54% |
| Insect Plague | 556 | 415 | +0.0653 | +0.0204 | +0.1065 | +0.0599 | +0.0455 | 2.22 |  | 0% | Control: Sleet Storm 97% |
| Circle of Death | 488 | 210 | +0.0268 | -0.0510 | +0.0934 | +0.0328 | -0.0634 | 1.10 | CI covers 0 | 0% | AoE: Fireball 97% |
| Synaptic Static | 464 | 213 | +0.0424 | -0.0168 | +0.1104 | +0.0039 | -0.0548 | 1.10 | CI covers 0 | 0% | Control: Hold Person 89% |
| Flesh to Stone | 365 | 275 | -0.0735 | -0.1410 | -0.0113 | -0.0928 | -0.2188 | 0.09 |  | 0% | Support: Blade Ward 100% |
| Wall of Thorns | 359 | 263 | -0.0017 | -0.0677 | +0.0624 | -0.0008 | -0.0099 | 1.10 | CI covers 0 | 0% | Control: Sleet Storm 96% |
| Befuddlement | 316 | 248 | +0.0075 | -0.0387 | +0.0496 | +0.0167 | -0.0358 | 1.10 | CI covers 0 | 0% | Control: Hypnotic Pattern 42% |
| Psychic Scream | 313 | 229 | +0.0695 | +0.0173 | +0.1282 | +0.0740 | +0.0745 | 2.12 |  | 0% | AoE: Hunger of Hadar 61% |
| Lightning Ring | 276 | 201 | -0.0208 | -0.0694 | +0.0307 | -0.0161 | -0.0324 | 1.10 | CI covers 0 | 0% | AoE: Hunger of Hadar 62% |
| Prismatic Spray | 240 | 109 | -0.0420 | -0.1318 | +0.0435 | -0.0350 | +0.1715 | 1.10 | CI covers 0 | 0% | Attack 100% |
| Investiture of Flame | 218 | 158 | +0.0004 | -0.0703 | +0.0784 | +0.0080 | -0.0344 | 1.10 | CI covers 0 | 0% | AoE: Fireball 91% |
| Investiture of Wind | 160 | 120 | -0.2835 | -0.3895 | -0.1820 | -0.2692 | -0.2833 | 1.10 | few offers | 0% | AoE: Hunger of Hadar 88% |
| Hunger of Hadar | 4 | 2 | -0.4091 | -0.9529 | +0.1347 | -0.3547 | -1.0000 | 1.10 | few offers | 0% | Control: Hideous Laughter 100% |

## What the default was

The most important point for reading Table 1: **the default is often another spell or a class feature, not a weapon attack.** The default is whatever the script or the Level 4 policy would have done, and a caster's script often casts. When the default is itself a band spell, the draw scores it with its own weight too. A spell's δ therefore says how it did against what it was actually up against, and that differs from spell to spell. Table 2 lists the mix.

- Scorching Ray (δ -0.141) was compared against AoE: Radiance of the Dawn 56%, AoE: Shatter 37%, Control: Hold Person 4%. Both main defaults hit several enemies at once (Radiance of the Dawn is the Light cleric's Channel Divinity). Chromatic Orb (δ +0.032) was compared against Blast: Scorching Ray 36%, Blast: Sorcerous Burst 18%, Blast: Fire Bolt 9%. Its most common rival is Scorching Ray, and it comes out ahead, so the two results agree.
- Finger of Death (δ -0.069): AoE: Fireball 68%, Blast: Guiding Bolt 12%, AoE: Hunger of Hadar 4%. Harm (δ -0.055): AoE: Spirit Guardians 53%, Heal: Healing Word 15%, Control: Hold Person 11%. Divine Word (δ -0.062): AoE: Spirit Guardians 35%, Heal: Healing Word 27%, Control: Hold Person 16%. These strong spells lose to area damage, healing and control, not to weapon attacks.
- Inflict Wounds (δ -0.077): Heal: Healing Word 100%. A band heal is offered only while an ally is under half HP, so this δ says that healing the hurt ally was better.
- Haste (δ -0.055): Attack 97%, Support: Aid 2%, Blast: Sorcerous Burst 1%, and Healing Word (δ +0.068): Attack 100%. These are the clean comparisons against a plain attack.

**Table 2. What each spell was compared against.** The default is what the PC would have done without the draw, labelled by action kind and spell. "Attack" closes in for a weapon attack, "Kite" attacks with a ranged weapon while keeping its distance, and "Defer" is the fallback chain. The band-spell share is the part of the comparisons where the default carried a weight of its own.

| Spell | Comparisons | δ 2 rounds | Weight | Default was a band spell | Default #1 | Default #2 | Default #3 |
|---|---:|---:|---:|---:|---|---|---|
| Chromatic Orb | 14302 | +0.0322 | 1.82 | 37% | Blast: Scorching Ray (36%) | Blast: Sorcerous Burst (18%) | Blast: Fire Bolt (9%) |
| Power Word Kill | 14263 | +0.0088 | 1.10 | 0% | AoE: Fireball (24%) | Attack (20%) | Control: Hold Person (9%) |
| Steel Wind Strike | 12460 | +0.0139 | 1.41 | 0% | Kite (95%) | AoE: Spirit Guardians (4%) | Attack (1%) |
| Guiding Bolt | 11354 | -0.0486 | 0.02 | 25% | Attack (32%) | Heal: Healing Word (31%) | AoE: Radiance of the Dawn (24%) |
| Command | 10243 | -0.0533 | 0.00 | 19% | Blast: Scorching Ray (29%) | Heal: Healing Word (26%) | Blast: Eldritch Blast (14%) |
| Dissonant Whispers | 8844 | +0.0167 | 1.47 | 15% | Attack (38%) | AoE: Arms of Hadar (22%) | Control: Hold Person (19%) |
| Hold Monster | 8375 | -0.0264 | 0.52 | 0% | Attack (34%) | Control: Hypnotic Pattern (8%) | AoE: Hunger of Hadar (8%) |
| Sunburst | 8360 | +0.0068 | 1.10 | 0% | AoE: Radiance of the Dawn (61%) | AoE: Spirit Guardians (8%) | Heal: Healing Word (8%) |
| Ice Storm | 7821 | +0.0583 | 2.40 | 0% | Attack (75%) | AoE: Call Lightning (8%) | AoE: Fireball (8%) |
| Storm of Vengeance | 7040 | -0.0180 | 0.70 | 0% | AoE: Call Lightning (26%) | Blast: Guiding Bolt (24%) | Control: Sleet Storm (19%) |
| Charm Person | 6765 | -0.0402 | 0.21 | 71% | Control: Command (47%) | Heal: Healing Word (35%) | Control: Hold Person (16%) |
| Meteor Swarm | 6680 | +0.0326 | 1.81 | 0% | AoE: Fireball (96%) | Blast: Scorching Ray (3%) | AoE: Shatter (1%) |
| Spike Growth | 5060 | -0.0272 | 0.51 | 0% | Kite (100%) | — | — |
| Power Word Heal | 4861 | -0.0063 | 1.10 | 0% | Heal: Healing Word (89%) | Attack (8%) | Control: Command (3%) |
| Mass Heal | 4708 | +0.0339 | 1.83 | 0% | Heal: Healing Word (67%) | Attack (12%) | AoE: Spirit Guardians (10%) |
| Banishment | 4507 | -0.0192 | 0.68 | 0% | Attack (89%) | Support: Blade Ward (7%) | Control: Hypnotic Pattern (3%) |
| Scorching Ray | 4343 | -0.1406 | 0.00 | 37% | AoE: Radiance of the Dawn (56%) | AoE: Shatter (37%) | Control: Hold Person (4%) |
| Power Word Stun | 4086 | -0.0211 | 0.64 | 0% | Attack (23%) | Control: Command (13%) | Support: Haste (11%) |
| Fire Storm | 4058 | +0.0399 | 1.96 | 0% | AoE: Spirit Guardians (27%) | AoE: Radiance of the Dawn (15%) | AoE: Call Lightning (15%) |
| Flame Strike | 3887 | -0.0210 | 0.64 | 0% | Attack (72%) | AoE: Radiance of the Dawn (25%) | AoE: Spirit Guardians (1%) |
| Forcecage | 3867 | -0.0195 | 0.68 | 0% | Attack (30%) | Control: Command (15%) | Control: Hold Monster (13%) |
| Cure Wounds | 3609 | +0.0188 | 1.51 | 100% | Heal: Healing Word (89%) | Blast: Guiding Bolt (11%) | — |
| Conjure Animals | 3300 | -0.0219 | 0.63 | 0% | Kite (100%) | — | — |
| Aid | 2934 | +0.0022 | 1.10 | 0% | Attack (59%) | Blast: Sorcerous Burst (41%) | Heal: Cure Wounds (0%) |
| Hold Person | 2818 | -0.0167 | 1.10 | 0% | Attack (69%) | Support: Blade Ward (31%) | Control: Sleep (0%) |
| Haste | 2813 | -0.0554 | 0.00 | 0% | Attack (97%) | Support: Aid (2%) | Blast: Sorcerous Burst (1%) |
| Blight | 2677 | -0.0263 | 0.55 | 0% | Heal: Healing Word (35%) | Blast: Guiding Bolt (21%) | AoE: Spirit Guardians (19%) |
| Mass Cure Wounds | 2614 | +0.0034 | 1.10 | 0% | Heal: Healing Word (86%) | Attack (11%) | Control: Command (3%) |
| Eyebite | 2546 | -0.0539 | 0.00 | 0% | Control: Command (18%) | Support: Haste (16%) | Control: Hold Monster (15%) |
| Weird | 2536 | +0.0601 | 2.32 | 0% | Support: Blade Ward (42%) | Control: Hypnotic Pattern (39%) | AoE: Hunger of Hadar (11%) |
| Inflict Wounds | 2516 | -0.0771 | 0.00 | 100% | Heal: Healing Word (100%) | — | — |
| Hypnotic Pattern | 2465 | -0.0094 | 1.10 | 0% | Control: Hold Person (32%) | Attack (25%) | Control: Command (21%) |
| Bless | 2435 | -0.0116 | 1.10 | 45% | Blast: Sacred Flame (55%) | Heal: Healing Word (45%) | Support: Aid (0%) |
| Incendiary Cloud | 2413 | +0.0505 | 2.13 | 0% | AoE: Fireball (75%) | AoE: Call Lightning (23%) | Blast: Scorching Ray (2%) |
| Power Word Fortify | 2364 | +0.0329 | 1.80 | 0% | Heal: Healing Word (88%) | Attack (8%) | Control: Command (4%) |
| Ensnaring Strike | 2359 | -0.0433 | 0.20 | 0% | Attack (100%) | — | — |
| Fireball | 2250 | +0.0282 | 1.67 | 2% | AoE: Radiance of the Dawn (47%) | Blast: Guiding Bolt (22%) | Blast: Scorching Ray (12%) |
| Wall of Fire | 2100 | +0.0344 | 1.77 | 0% | AoE: Fireball (44%) | AoE: Radiance of the Dawn (33%) | Blast: Guiding Bolt (16%) |
| Cloud of Daggers | 2058 | +0.0195 | 1.10 | 0% | Control: Hold Person (60%) | Attack (40%) | — |
| Hideous Laughter | 2049 | -0.0670 | 0.00 | 0% | Control: Hold Person (74%) | Attack (14%) | Heal: Healing Word (9%) |
| Yolande's Regal Presence | 2048 | -0.0028 | 1.10 | 0% | Attack (100%) | — | — |
| Moonbeam | 2027 | -0.0291 | 0.49 | 0% | Attack (100%) | — | — |
| Invisibility | 2006 | -0.0208 | 1.10 | 0% | Attack (100%) | Heal: Second Wind (0%) | — |
| Mass Healing Word | 2003 | +0.0201 | 1.10 | 0% | Heal: Healing Word (77%) | Attack (23%) | — |
| Shatter | 1913 | +0.0608 | 2.34 | 72% | AoE: Thunderwave (72%) | Control: Entangle (20%) | Control: Hold Person (5%) |
| Shining Smite | 1894 | -0.0455 | 0.16 | 0% | Attack (100%) | — | — |
| Delayed Blast Fireball | 1798 | +0.0292 | 1.10 | 0% | AoE: Fireball (98%) | Blast: Scorching Ray (2%) | AoE: Shatter (1%) |
| Reverse Gravity | 1783 | +0.0193 | 1.10 | 0% | Support: Haste (25%) | AoE: Hunger of Hadar (20%) | Blast: Guiding Bolt (15%) |
| Contagion | 1761 | -0.0276 | 0.52 | 0% | Heal: Healing Word (57%) | AoE: Spirit Guardians (35%) | Blast: Inflict Wounds (7%) |
| Chain Lightning | 1757 | -0.0345 | 1.10 | 0% | AoE: Fireball (97%) | Blast: Scorching Ray (2%) | AoE: Shatter (1%) |
| Healing Word | 1721 | +0.0676 | 2.40 | 0% | Attack (100%) | — | — |
| Beacon of Hope | 1713 | -0.0097 | 1.10 | 0% | Attack (100%) | — | — |
| Cone of Cold | 1638 | +0.0515 | 2.10 | 0% | AoE: Fireball (91%) | Blast: Scorching Ray (6%) | AoE: Shatter (4%) |
| Finger of Death | 1635 | -0.0694 | 0.00 | 0% | AoE: Fireball (68%) | Blast: Guiding Bolt (12%) | AoE: Hunger of Hadar (4%) |
| Harm | 1587 | -0.0548 | 0.05 | 0% | AoE: Spirit Guardians (53%) | Heal: Healing Word (15%) | Control: Hold Person (11%) |
| Vitriolic Sphere | 1563 | -0.0084 | 1.10 | 0% | AoE: Fireball (87%) | Blast: Scorching Ray (13%) | — |
| Thunderwave | 1560 | -0.0088 | 1.10 | 26% | Control: Entangle (43%) | AoE: Shatter (26%) | Heal: Healing Word (20%) |
| Wall of Force | 1556 | -0.0717 | 0.00 | 0% | AoE: Fireball (42%) | Support: Blade Ward (25%) | Control: Hypnotic Pattern (25%) |
| Spirit Guardians | 1544 | +0.0465 | 1.92 | 15% | AoE: Radiance of the Dawn (52%) | Control: Hold Person (16%) | Heal: Healing Word (16%) |
| Detonate | 1523 | +0.0069 | 1.10 | 0% | Blast: Guiding Bolt (88%) | Blast: Eldritch Blast (7%) | Heal: Cure Wounds (4%) |
| Greater Invisibility | 1462 | -0.0365 | 0.38 | 0% | Control: Command (36%) | Attack (28%) | Control: Hold Person (26%) |
| Sunbeam | 1430 | -0.0166 | 1.10 | 0% | AoE: Call Lightning (48%) | Blast: Guiding Bolt (35%) | Heal: Healing Word (16%) |
| Fear | 1347 | -0.0659 | 0.00 | 34% | Kite (35%) | AoE: Fireball (34%) | Attack (28%) |
| Disintegrate | 1269 | -0.0498 | 1.10 | 0% | AoE: Fireball (97%) | Blast: Scorching Ray (3%) | — |
| Sleet Storm | 1238 | -0.0310 | 0.48 | 0% | Control: Hold Person (100%) | — | — |
| Divine Word | 1153 | -0.0621 | 0.00 | 0% | AoE: Spirit Guardians (35%) | Heal: Healing Word (27%) | Control: Hold Person (16%) |
| Conjure Woodland Beings | 1146 | -0.0159 | 1.10 | 0% | Kite (100%) | — | — |
| Polymorph | 1118 | -0.0050 | 1.10 | 0% | Attack (61%) | Control: Hold Person (39%) | — |
| Irresistible Dance | 1030 | -0.0033 | 1.10 | 0% | Attack (100%) | — | — |
| Heal | 1028 | +0.0575 | 2.15 | 0% | Heal: Healing Word (100%) | — | — |
| Black Tentacles | 967 | +0.0315 | 1.10 | 0% | Support: Blade Ward (33%) | AoE: Hunger of Hadar (32%) | Control: Hypnotic Pattern (30%) |
| Blade Barrier | 942 | -0.0099 | 1.10 | 0% | AoE: Radiance of the Dawn (64%) | Control: Hold Person (18%) | Control: Hypnotic Pattern (15%) |
| Mass Suggestion | 937 | +0.0018 | 1.10 | 0% | Control: Command (54%) | Control: Hold Person (34%) | Heal: Healing Word (12%) |
| Dominate Monster | 932 | -0.0059 | 1.10 | 0% | Control: Command (53%) | Blast: Guiding Bolt (36%) | Heal: Healing Word (6%) |
| Entangle | 913 | -0.0954 | 0.00 | 100% | AoE: Spike Growth (100%) | — | — |
| Wail of the Banshee | 892 | +0.1170 | 2.50 | 0% | Control: Hypnotic Pattern (43%) | Control: Banishment (30%) | Blast: Eldritch Blast (20%) |
| Burning Hands | 889 | +0.0515 | 1.95 | 0% | Blast: Eldritch Blast (100%) | — | — |
| Dominate Person | 857 | -0.0752 | 0.00 | 1% | Control: Hypnotic Pattern (62%) | Control: Hold Person (27%) | Control: Banishment (9%) |
| Earthquake | 838 | +0.0861 | 2.50 | 0% | Control: Sleet Storm (47%) | Control: Hold Person (26%) | Control: Hypnotic Pattern (26%) |
| Call Lightning | 742 | +0.0152 | 1.10 | 0% | Blast: Guiding Bolt (63%) | Heal: Healing Word (37%) | — |
| Power Word Pain | 708 | -0.0261 | 1.10 | 0% | Blast: Guiding Bolt (29%) | AoE: Fireball (26%) | Blast: Eldritch Blast (17%) |
| Mental Prison | 694 | +0.0421 | 1.10 | 0% | Blast: Guiding Bolt (55%) | Control: Hypnotic Pattern (24%) | Control: Banishment (11%) |
| Fire Shield | 649 | -0.0215 | 1.10 | 0% | AoE: Spirit Guardians (76%) | Attack (24%) | — |
| Freezing Sphere | 643 | -0.0261 | 1.10 | 0% | AoE: Fireball (97%) | Blast: Scorching Ray (3%) | — |
| Sleep | 627 | +0.0022 | 1.10 | 77% | Control: Hold Person (77%) | Control: Charm Person (21%) | Heal: Mending (1%) |
| Vampiric Touch | 601 | -0.0428 | 1.10 | 24% | Heal: Healing Word (58%) | Support: Haste (24%) | Attack (18%) |
| Maze | 595 | +0.0040 | 1.10 | 0% | Support: Blade Ward (54%) | Control: Hypnotic Pattern (42%) | Control: Hold Person (4%) |
| Insect Plague | 556 | +0.0653 | 2.22 | 0% | Control: Sleet Storm (97%) | AoE: Spike Growth (3%) | — |
| Circle of Death | 488 | +0.0268 | 1.10 | 0% | AoE: Fireball (97%) | AoE: Shatter (3%) | — |
| Synaptic Static | 464 | +0.0424 | 1.10 | 0% | Control: Hold Person (89%) | Blast: Dissonant Whispers (11%) | — |
| Flesh to Stone | 365 | -0.0735 | 0.09 | 0% | Support: Blade Ward (100%) | — | — |
| Wall of Thorns | 359 | -0.0017 | 1.10 | 0% | Control: Sleet Storm (96%) | AoE: Spike Growth (3%) | Heal: Heal (1%) |
| Befuddlement | 316 | +0.0075 | 1.10 | 0% | Control: Hypnotic Pattern (42%) | Control: Banishment (32%) | Blast: Eldritch Blast (19%) |
| Psychic Scream | 313 | +0.0695 | 2.12 | 0% | AoE: Hunger of Hadar (61%) | Control: Hideous Laughter (17%) | Blast: Eldritch Blast (15%) |
| Lightning Ring | 276 | -0.0208 | 1.10 | 0% | AoE: Hunger of Hadar (62%) | Control: Hideous Laughter (24%) | Blast: Eldritch Blast (15%) |
| Prismatic Spray | 240 | -0.0420 | 1.10 | 0% | Attack (100%) | — | — |
| Investiture of Flame | 218 | +0.0004 | 1.10 | 0% | AoE: Fireball (91%) | Blast: Eldritch Blast (9%) | — |
| Investiture of Wind | 160 | -0.2835 | 1.10 | 0% | AoE: Hunger of Hadar (88%) | Control: Hideous Laughter (11%) | Blast: Eldritch Blast (2%) |
| Hunger of Hadar | 4 | -0.4091 | 1.10 | 0% | Control: Hideous Laughter (100%) | — | — |

## By PC level

**Table 3. By PC level band.** Bins with at least 100 offers; no interval is computed per bin, so read small differences with care.

| Spell | PC levels | Offers | δ 2 rounds |
|---|---:|---:|---:|
| Chromatic Orb | 1–4 | 14302 | +0.0322 |
| Power Word Kill | 17–20 | 14263 | +0.0088 |
| Steel Wind Strike | 17–20 | 11894 | +0.0138 |
| Steel Wind Strike | 9–12 | 566 | +0.0112 |
| Guiding Bolt | 1–4 | 11354 | -0.0486 |
| Command | 1–4 | 9816 | -0.0550 |
| Command | 5–8 | 427 | -0.0125 |
| Dissonant Whispers | 1–4 | 8844 | +0.0167 |
| Hold Monster | 17–20 | 1676 | -0.0162 |
| Hold Monster | 9–12 | 6699 | -0.0292 |
| Sunburst | 13–16 | 3774 | +0.0364 |
| Sunburst | 17–20 | 4586 | -0.0158 |
| Ice Storm | 13–16 | 1576 | +0.0675 |
| Ice Storm | 17–20 | 4297 | +0.0459 |
| Ice Storm | 5–8 | 1948 | +0.0825 |
| Storm of Vengeance | 17–20 | 7040 | -0.0180 |
| Charm Person | 1–4 | 6765 | -0.0402 |
| Meteor Swarm | 17–20 | 6680 | +0.0326 |
| Spike Growth | 5–8 | 5060 | -0.0272 |
| Power Word Heal | 17–20 | 4861 | -0.0063 |
| Mass Heal | 17–20 | 4708 | +0.0339 |
| Banishment | 13–16 | 3991 | -0.0174 |
| Banishment | 5–8 | 516 | -0.0202 |
| Scorching Ray | 1–4 | 4343 | -0.1406 |
| Power Word Stun | 13–16 | 4086 | -0.0211 |
| Fire Storm | 13–16 | 4058 | +0.0399 |
| Flame Strike | 17–20 | 2813 | -0.0162 |
| Flame Strike | 9–12 | 1074 | -0.0325 |
| Forcecage | 13–16 | 3867 | -0.0195 |
| Cure Wounds | 1–4 | 3609 | +0.0188 |
| Conjure Animals | 9–12 | 3300 | -0.0219 |
| Aid | 1–4 | 1212 | +0.0363 |
| Aid | 5–8 | 1722 | -0.0208 |
| Hold Person | 1–4 | 1717 | +0.0006 |
| Hold Person | 5–8 | 1101 | -0.0384 |
| Haste | 9–12 | 2612 | -0.0585 |
| Blight | 5–8 | 2677 | -0.0263 |
| Mass Cure Wounds | 9–12 | 2614 | +0.0034 |
| Eyebite | 9–12 | 2546 | -0.0539 |
| Weird | 17–20 | 2536 | +0.0601 |
| Inflict Wounds | 1–4 | 2516 | -0.0771 |
| Hypnotic Pattern | 5–8 | 2465 | -0.0094 |
| Bless | 1–4 | 2435 | -0.0116 |
| Incendiary Cloud | 13–16 | 2413 | +0.0505 |
| Power Word Fortify | 13–16 | 2364 | +0.0329 |
| Ensnaring Strike | 1–4 | 2359 | -0.0433 |
| Fireball | 5–8 | 2250 | +0.0282 |
| Wall of Fire | 5–8 | 2100 | +0.0344 |
| Cloud of Daggers | 1–4 | 830 | +0.0742 |
| Cloud of Daggers | 5–8 | 296 | -0.0179 |
| Cloud of Daggers | 9–12 | 932 | -0.0218 |
| Hideous Laughter | 1–4 | 2049 | -0.0670 |
| Yolande's Regal Presence | 17–20 | 2048 | -0.0028 |
| Moonbeam | 5–8 | 2027 | -0.0291 |
| Invisibility | 5–8 | 625 | -0.0003 |
| Invisibility | 9–12 | 1381 | -0.0304 |
| Mass Healing Word | 5–8 | 2003 | +0.0201 |
| Shatter | 1–4 | 1913 | +0.0608 |
| Shining Smite | 5–8 | 1894 | -0.0455 |
| Delayed Blast Fireball | 13–16 | 1798 | +0.0292 |
| Reverse Gravity | 13–16 | 1783 | +0.0193 |
| Contagion | 9–12 | 1761 | -0.0276 |
| Chain Lightning | 9–12 | 1757 | -0.0345 |
| Healing Word | 1–4 | 1721 | +0.0676 |
| Beacon of Hope | 9–12 | 1713 | -0.0097 |
| Cone of Cold | 9–12 | 1638 | +0.0515 |
| Finger of Death | 13–16 | 1635 | -0.0694 |
| Harm | 9–12 | 1587 | -0.0548 |
| Vitriolic Sphere | 5–8 | 1563 | -0.0084 |
| Thunderwave | 1–4 | 1560 | -0.0088 |
| Wall of Force | 9–12 | 1556 | -0.0717 |
| Spirit Guardians | 5–8 | 1544 | +0.0465 |
| Detonate | 17–20 | 1523 | +0.0069 |
| Greater Invisibility | 17–20 | 378 | -0.0937 |
| Greater Invisibility | 5–8 | 1084 | -0.0166 |
| Sunbeam | 9–12 | 1430 | -0.0166 |
| Fear | 5–8 | 874 | -0.0691 |
| Fear | 9–12 | 473 | -0.0417 |
| Disintegrate | 9–12 | 1269 | -0.0498 |
| Sleet Storm | 13–16 | 681 | -0.0267 |
| Sleet Storm | 17–20 | 557 | -0.0349 |
| Divine Word | 13–16 | 1153 | -0.0621 |
| Conjure Woodland Beings | 13–16 | 1146 | -0.0159 |
| Polymorph | 5–8 | 1118 | -0.0050 |
| Irresistible Dance | 9–12 | 1030 | -0.0033 |
| Heal | 9–12 | 1028 | +0.0575 |
| Black Tentacles | 5–8 | 967 | +0.0315 |
| Blade Barrier | 9–12 | 942 | -0.0099 |
| Mass Suggestion | 9–12 | 937 | +0.0018 |
| Dominate Monster | 13–16 | 932 | -0.0059 |
| Entangle | 1–4 | 913 | -0.0954 |
| Wail of the Banshee | 17–20 | 892 | +0.1170 |
| Burning Hands | 1–4 | 889 | +0.0515 |
| Dominate Person | 9–12 | 857 | -0.0752 |
| Earthquake | 13–16 | 838 | +0.0861 |
| Call Lightning | 5–8 | 742 | +0.0152 |
| Power Word Pain | 13–16 | 708 | -0.0261 |
| Mental Prison | 9–12 | 694 | +0.0421 |
| Fire Shield | 5–8 | 649 | -0.0215 |
| Freezing Sphere | 9–12 | 643 | -0.0261 |
| Sleep | 1–4 | 627 | +0.0022 |
| Vampiric Touch | 13–16 | 145 | -0.0797 |
| Vampiric Touch | 17–20 | 109 | -0.1091 |
| Vampiric Touch | 5–8 | 347 | -0.0052 |
| Maze | 13–16 | 595 | +0.0040 |
| Insect Plague | 9–12 | 556 | +0.0653 |
| Circle of Death | 9–12 | 488 | +0.0268 |
| Synaptic Static | 9–12 | 464 | +0.0424 |
| Flesh to Stone | 9–12 | 365 | -0.0735 |
| Wall of Thorns | 9–12 | 359 | -0.0017 |
| Befuddlement | 13–16 | 316 | +0.0075 |
| Psychic Scream | 17–20 | 313 | +0.0695 |
| Lightning Ring | 13–16 | 276 | -0.0208 |
| Prismatic Spray | 13–16 | 240 | -0.0420 |
| Investiture of Flame | 9–12 | 218 | +0.0004 |

## Limits of the measurement

- **Control is priced in HP.** φ counts HP only. Holding, banishing or frightening an enemy is credited only through the damage the party deals or avoids within two or three rounds. Command, Hold Monster, Hideous Laughter, Fear, Dominate Person, Eyebite, Wall of Force, Forcecage, Banishment, Entangle and Charm Person all score low; part of that may be the horizon rather than the spell.
- **Buffs and summons pay off slowly.** A buff's value arrives over several rounds, and summoned creatures are outside φ by design: a summon is credited only through the HP it takes from enemies and saves for allies.
- **A weight of 0 is not a ban.** Against an attack default, weight 0 makes the spell an even pick, where 1.1 made it about 3:1. Against a band-spell default the two weights are simply compared.
- **The engine was checked for Scorching Ray.** Its data (three rays of 2d6, one more ray per upcast level), the turn planner (all rays at one target) and the resolution (each ray rolled separately) are all correct. Its low δ is explained by what it was compared against.
- **Few offers.** Investiture of Wind (160 offers, δ -0.283), Hunger of Hadar (4 offers, δ -0.409) keep 1.1 because they were offered fewer than 200 times. Investiture of Wind's large negative δ is worth a separate look at how the engine plays it.
- **One policy, one arena.** The values hold for the arena's generated parties, XP-budgeted mobs and the Level 4 NPC policy. They are a draw weight for making recorded fights realistic, not a ranking of spells for play at the table.

## Reproducing this analysis

Record the batches (one per seed; each takes about a minute on 16 jobs), then generate the documents. Every command runs in the `rpg_map` container.

`cd gui && python3 arena.py run --episodes 6000 --jobs 16 --seed S --split train --npc-policy l4-macro --round-cap 20 --record spellvals_6k_sS_<commit>` for S = 1 … 10, then `python3 analysis/spell_analysis.py spellvals_6k_s1_<commit> … spellvals_6k_s10_<commit>`. The same estimator writes a plain report and the `spell_bonus` snippet with `python3 analysis/spell_values.py` and the same batch names.
