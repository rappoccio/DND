#!/usr/bin/env python3
"""
Layer 2 turn forecast (WIN_PROB_PLAN.md W3c: T10, with W3b3's U11 cases).

(a) Hand-worked cases. Each composes Layer 1 pieces (forecast_attack, forecast_save,
    forecast_fixed_save, forecast_rider_dice) by hand, the way the turn's rules say they chain,
    and compares the result with forecast_turn:
      * two swings on 5-HP foes: the retarget after a drop (exact HP PMFs);
      * Extra Attack + Divine Smite on the first hit: the lowest slot, the highest on a crit (exact PMF);
      * Sneak Attack once a turn over two swings (exact PMF);
      * Precision Attack on a near miss (miss margin <= the die), and no maneuver after it;
      * Stunning Strike's branch (Stunned / saved), and the Advantage either branch gives the next swing;
      * a Trip's Prone giving the next swing Advantage (exact PMF; the same turn without it differs);
      * Legendary Resistance spent on a Shield Bash (and the Prone it prevents);
      * Flurry of Blows with Open Hand's Topple, else Push on a Prone target;
      * a Fireball on two creatures: one shared damage roll, independent saves (P(both drop) exact).
(b) Drift guard: every scene of tools/forecast_drift.py, the real turn run 20k times on seeded copies
    of the board. Per touched creature the HP-after PMF must sit within total variation 0.02 of the
    forecast (two scenes whose PMFs span 100+ values sit at the 20k noise floor; their means and
    probabilities are still guarded), and P(drop), P(concentration ends), each condition and the
    mean HP lost within 4 standard errors.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "gui"))

import forecast_drift as fd  # noqa: E402

rpg = fd._engine()

EPS = 1e-9
N_DRIFT = 20000
SEED = 424242
TV_MAX = 0.02
PULL_MAX = 4.0
# PMFs over 100+ HP values: at 20k turns their sampling noise alone puts TV near 0.02.
WIDE_PMF = {"warlock", "mercy"}


# ── PMF helpers ──────────────────────────────────────────────────────────────

def conv(a, b):
    out = [0.0] * (len(a) + len(b) - 1)
    for i, x in enumerate(a):
        if x:
            for j, y in enumerate(b):
                out[i + j] += x * y
    return out


def mix(parts):
    """Σ w·pmf over (w, pmf) pairs."""
    n = max(len(p) for _, p in parts)
    out = [0.0] * n
    for w, p in parts:
        for i, x in enumerate(p):
            out[i] += w * x
    return out


def mean(p):
    return sum(i * x for i, x in enumerate(p))


def mass(p):
    return sum(p)


def same_pmf(got, want, msg, tol=1e-9):
    n = max(len(got), len(want))
    g = list(got) + [0.0] * (n - len(got))
    w = list(want) + [0.0] * (n - len(want))
    bad = max(abs(x - y) for x, y in zip(g, w))
    assert bad < tol, f"{msg}: PMFs differ by {bad:.3g} (mean {mean(g):.4f} vs {mean(w):.4f})"


def close(a, b, msg, tol=1e-9):
    assert abs(a - b) < tol, f"{msg}: {a!r} vs {b!r}"


def dice(n, d):
    p = [1.0]
    for _ in range(n):
        p = conv(p, [0.0] + [1.0 / d] * d)
    return p


ZERO = [1.0]


# ── Scene helpers ────────────────────────────────────────────────────────────

def ready(b, me):
    """The turn's start as forecast_drift.run_scene makes it: begin_turn, movement seeded."""
    b.eng.begin_turn(b.bm, me)
    s = b.stats(me)
    b.bm.placed_agents[me].init_movement(s.speed_walk, s.speed_fly, s.speed_swim, 0)


def no_action_surge(b, me):
    s = b.stats(me)
    r = s.get_resource("Action Surge")
    if r is not None:
        r.current = 0
        s.resources["Action Surge"] = r
        b.eng.set_agent_stats(b.bm, me, s)


def set_conds(eng, bm, idx, **kw):
    c = eng.get_agent_conditions(bm, idx)
    for k, v in kw.items():
        setattr(c, k, v)
    eng.set_agent_conditions(bm, idx, c)


def swing(eng, bm, me, t, slot="action", **kw):
    """Layer 1 of one swing: (forecast dict, its unconditional damage PMF)."""
    f = eng.forecast_attack(bm, me, t, 0, attack_slot=slot, **kw)
    assert f["valid"] and abs(f["p_proceed"] - 1.0) < EPS, f
    ph, pc = f["p_hit"], f["p_crit"]
    return f, mix([(1 - ph, f["miss_pmf"]), (ph - pc, f["hit_pmf"]), (pc, f["crit_pmf"])])


def on_clone(b, idx, **conds):
    """A copy of the board with idx's conditions changed (the state a branch leaves behind)."""
    bm = b.bm.clone()
    set_conds(b.eng, bm, idx, **conds)
    return bm


def creature(f, idx):
    return f["creatures"][idx]


def cond(f, idx, name):
    return dict(creature(f, idx)["conditions"]).get(name, 0.0)


# ── (a) Hand-worked cases ────────────────────────────────────────────────────

def test_retarget_after_a_drop():
    """Two swings (1d6 + 3) at two adjacent 6-HP foes: a drop on the first sends the second at the other."""
    hp = 6
    b, me, (f1, f2) = fd._duel(rpg, 1, None, foe_hp=(hp, hp), num_attacks=2)
    w = b.eng.get_agent_weapons(b.bm, me)
    roll = rpg.PhysicalDamageRoll()
    roll.type, roll.num_dice, roll.die_size = rpg.PhysicalDamage.Slashing, 1, 6
    w[0].physical_damage_types = [roll]
    b.eng.set_agent_weapons(b.bm, me, w)
    ready(b, me)
    f = b.eng.forecast_turn(b.bm, me)
    assert f["kind"] == "weapon", f["kind"]
    _, D = swing(b.eng, b.bm, me, f1)
    _, D2 = swing(b.eng, b.bm, me, f2)
    assert 0.1 < sum(D[hp:]) < 0.9, "one swing can drop a foe, and can fail to"
    hp1 = [0.0] * (hp + 1)
    hp2 = [0.0] * (hp + 1)
    for d1, p1 in enumerate(D):
        if d1 >= hp:                      # dropped: the second swing goes at foe 2
            hp1[0] += p1
            for d2, p2 in enumerate(D2):
                hp2[max(0, hp - d2)] += p1 * p2
        else:
            hp2[hp] += p1
            for d2, p2 in enumerate(D):
                hp1[max(0, hp - d1 - d2)] += p1 * p2
    same_pmf(creature(f, f1)["hp"], hp1, "foe 1 HP")
    same_pmf(creature(f, f2)["hp"], hp2, "foe 2 HP")
    p_first = sum(D[hp:])
    retarget = sum(br["p"] for br in f["branches"] if f"target:{f2}" in br["events"])
    close(retarget, p_first, "P(retarget) = P(the first swing drops foe 1)")
    close(f["expected_swings"], 2.0, "both swings are taken")
    print(f"✅ test_retarget_after_a_drop passed (P(drop 1) {creature(f, f1)['p_drop']:.4f}, retarget {retarget:.4f})")


def test_divine_smite_lowest_slot_highest_on_crit():
    """Paladin 5, two swings: Divine Smite on the first hit, a 1st-level slot, the 2nd-level one on a crit."""
    b, me, (t, _) = fd._duel(rpg, 5, rpg.CharacterClass.Paladin, foe_hp=(400, 400))
    b.edit(me, spell_slots_remaining=[2, 1] + [0] * 7)
    ready(b, me)
    f = b.eng.forecast_turn(b.bm, me)
    a, D = swing(b.eng, b.bm, me, t)
    ph, pc = a["p_hit"], a["p_crit"]
    s1 = b.eng.forecast_rider_dice(b.bm, "divine_smite", me, t, slot_level=1)
    s2 = b.eng.forecast_rider_dice(b.bm, "divine_smite", me, t, slot_level=2)
    hit_s = conv(a["hit_pmf"], s1["pmf"])          # a hit smites with the lowest slot
    crit_s = conv(a["crit_pmf"], s2["crit_pmf"])   # a crit with the highest, its dice doubled
    want = mix([
        (ph - pc, conv(hit_s, D)), (pc, conv(crit_s, D)),                       # the first swing hits
        ((1 - ph) * (ph - pc), conv(a["miss_pmf"], hit_s)),                     # only the second does
        ((1 - ph) * pc, conv(a["miss_pmf"], crit_s)),
        ((1 - ph) ** 2, conv(a["miss_pmf"], a["miss_pmf"])),
    ])
    same_pmf(creature(f, t)["damage"], want, "smite turn damage")
    r = dict(f["resources"])
    close(r.get("divine_smite:L1", 0.0), (ph - pc) * (2 - ph), "P(L1 smite)")
    close(r.get("divine_smite:L2", 0.0), pc * (2 - ph), "P(L2 smite)")
    print(f"✅ test_divine_smite_lowest_slot_highest_on_crit passed (L1 {r['divine_smite:L1']:.4f}, "
          f"L2 {r['divine_smite:L2']:.4f})")


def test_sneak_attack_once_a_turn():
    """Rogue 5 with two swings and an ally beside the target: Sneak Attack's dice on the first hit only."""
    b, me, (t, _) = fd._duel(rpg, 5, rpg.CharacterClass.Rogue, foe_hp=(400, 400), ally=True, num_attacks=2)
    w = b.eng.get_agent_weapons(b.bm, me)
    w[0].finesse = True
    b.eng.set_agent_weapons(b.bm, me, w)
    ready(b, me)
    f = b.eng.forecast_turn(b.bm, me)
    a, D = swing(b.eng, b.bm, me, t)
    ph, pc = a["p_hit"], a["p_crit"]
    sa = b.eng.forecast_rider_dice(b.bm, "sneak_attack", me, t)
    hit_s = conv(a["hit_pmf"], sa["pmf"])
    crit_s = conv(a["crit_pmf"], sa["crit_pmf"])
    want = mix([
        (ph - pc, conv(hit_s, D)), (pc, conv(crit_s, D)),
        ((1 - ph) * (ph - pc), conv(a["miss_pmf"], hit_s)),
        ((1 - ph) * pc, conv(a["miss_pmf"], crit_s)),
        ((1 - ph) ** 2, conv(a["miss_pmf"], a["miss_pmf"])),
    ])
    same_pmf(creature(f, t)["damage"], want, "two swings, one Sneak Attack")
    close(dict(f["resources"]).get("sneak_attack", 0.0), 1 - (1 - ph) ** 2, "P(Sneak Attack spent)")
    print(f"✅ test_sneak_attack_once_a_turn passed (mean {mean(want):.3f})")


def test_precision_attack_on_a_near_miss():
    """Battle Master 5, one swing vs AC 17: Precision when the miss is within the die; it uses the turn's
    maneuver, so a Precision hit gets no on-hit maneuver; a natural hit gets one (with its die damage)."""
    b, me, (t, _) = fd._duel(rpg, 5, rpg.CharacterClass.Fighter, foe_hp=(400, 400), ac=17, num_attacks=1,
                             fighter_subclass=rpg.FighterSubclass.BattleMaster)
    no_action_surge(b, me)
    ready(b, me)
    f = b.eng.forecast_turn(b.bm, me)
    a, _ = swing(b.eng, b.bm, me, t)
    die = b.stats(me).superiority_die_size
    mm = list(a["miss_margin"])
    p_prec = sum(mm[m] for m in range(1, min(die, len(mm) - 1) + 1))
    p_prec_hit = sum(mm[m] * (die + 1 - m) / die for m in range(1, min(die, len(mm) - 1) + 1))
    r = dict(f["resources"])
    close(r.get("precision", 0.0), p_prec, "P(Precision)")
    close(r.get("maneuver", 0.0), a["p_hit"], "P(an on-hit maneuver) = P(a natural hit)")
    md = b.eng.forecast_rider_dice(b.bm, "maneuver", me, t)
    want_mean = ((a["p_hit"] - a["p_crit"]) * (mean(a["hit_pmf"]) + mean(md["pmf"]))
                 + a["p_crit"] * (mean(a["crit_pmf"]) + mean(md["crit_pmf"]))
                 + p_prec_hit * mean(a["landed_pmf"]))
    close(mean(creature(f, t)["damage"]), want_mean, "mean damage", 1e-7)
    print(f"✅ test_precision_attack_on_a_near_miss passed (P(Precision) {p_prec:.4f}, "
          f"turned into a hit {p_prec_hit:.4f})")


def test_stunning_strike_branch():
    """Open Hand Monk 5, two swings, Bonus Action blocked: Stunning Strike on the first hit (CON save vs
    8 + prof_bonus + WIS); either branch gives the second swing Advantage (Stunned, or the save's exposure)."""
    b, me, (t, _), hook = fd._scene_monk(rpg)
    ready(b, me)
    hook(b.eng, b.bm)
    f = b.eng.forecast_turn(b.bm, me)
    a, D = swing(b.eng, b.bm, me, t)
    p = a["p_hit"]
    s = b.stats(me)
    dc = 8 + s.prof_bonus + (s.wis - 10) // 2
    pf = b.eng.forecast_fixed_save(b.bm, t, rpg.SaveAbility.Constitution, dc, "plain")["p_fail"]
    p_try = 1 - (1 - p) ** 2
    close(dict(f["resources"]).get("stunning_strike", 0.0), p_try, "P(Stunning Strike spent)")
    close(cond(f, t, "stunned"), p_try * pf, "P(Stunned)")
    close(cond(f, t, "stun_saved"), p_try * (1 - pf), "P(saved: slowed and exposed)")
    stun = on_clone(b, t, stunned=True)
    expo = on_clone(b, t, stunning_strike_exposed=True, stunning_strike_slowed=True)
    _, Ds = swing(b.eng, stun, me, t)
    _, De = swing(b.eng, expo, me, t)
    assert mean(Ds) > mean(D) + 0.3 and mean(De) > mean(D) + 0.3, "both branches attack with Advantage"
    want = mean(D) + p * (pf * mean(Ds) + (1 - pf) * mean(De)) + (1 - p) * mean(D)
    close(mean(creature(f, t)["damage"]), want, "mean damage over the two branches", 1e-7)
    print(f"✅ test_stunning_strike_branch passed (Stunned {p_try * pf:.4f}, saved {p_try * (1 - pf):.4f})")


def _trip_only_board():
    """Battle Master 5, two swings, no Action Surge, vs a Huge foe (no Pushing). trip_only() then marks
    it Frightened, Disarmed, Goaded and Distracted by the Fighter, after begin_turn (which clears the
    marks the Fighter's own turn ends): Trip is the only on-hit maneuver left."""
    from test_npc_buffs import Board
    from test_helpers import create_test_agent, add_agent_to_battle
    C = rpg.CharacterClass
    b = Board()
    me = b.add("Hero", 5, 5, faction=1, hp=80)
    cfg = create_test_agent("Giant", 6, 4)
    cfg.size = 3
    t = add_agent_to_battle(b.eng, b.bm, cfg, hp=400)
    b.factions[t] = 2
    for i, fac in b.factions.items():
        b.bm.set_agent_faction(i, fac)
    b.edit(t, base_ac=14)
    s = b.stats(me)
    s.character_class = C.Fighter
    s.char_level = 5
    s.fighter_subclass = rpg.FighterSubclass.BattleMaster
    s.initialize_class_resources(C.Fighter, 5)
    s.str = 16
    s.dex = 16
    s.speed_walk = 30
    s.num_attacks = 2
    b.eng.set_agent_stats(b.bm, me, s)
    b.arm_melee(me)
    b.automate(me)
    no_action_surge(b, me)
    return b, me, t


def trip_only(b, me, t):
    set_conds(b.eng, b.bm, t, frightened=True, disarmed=True, goaded_by=me, distracted_by=me)


def test_trip_prone_gives_next_swing_advantage():
    b, me, t = _trip_only_board()
    ready(b, me)
    trip_only(b, me, t)
    f = b.eng.forecast_turn(b.bm, me)
    assert f["kind"] == "weapon", f["kind"]
    picks = {e for br in f["branches"] for e in br["events"] if e.startswith("maneuver:")}
    assert picks == {"maneuver:trip"}, picks
    a, D = swing(b.eng, b.bm, me, t)
    _, Dp = swing(b.eng, on_clone(b, t, prone=True), me, t)
    assert mean(Dp) > mean(D) + 0.3, "a Prone target is attacked with Advantage in melee"
    die = b.stats(me).superiority_die_size
    dc = rpg.CombatEngine.maneuver_save_dc(b.stats(me))
    pf = b.eng.forecast_fixed_save(b.bm, t, rpg.SaveAbility.Strength, dc, "plain")["p_fail"]
    md = b.eng.forecast_rider_dice(b.bm, "maneuver", me, t)
    ph, pc = a["p_hit"], a["p_crit"]
    mm = list(a["miss_margin"])
    prec = [(mm[m], (die + 1 - m) / die) for m in range(1, min(die, len(mm) - 1) + 1)]
    p_prec = sum(w for w, _ in prec)
    p_plain_miss = 1 - ph - p_prec
    hit_t = conv(a["hit_pmf"], md["pmf"])        # a natural hit Trips, adding the die
    crit_t = conv(a["crit_pmf"], md["crit_pmf"])
    prec_d = mix([(w * q, a["landed_pmf"]) for w, q in prec] + [(w * (1 - q), a["miss_pmf"]) for w, q in prec])

    def turn(second_if_prone):
        # Swing 2 after a swing-1 Trip: Advantage if it knocked the target Prone, no maneuver left.
        tripped = mix([(pf, second_if_prone), (1 - pf, D)])
        # Swing 2 when swing 1 missed outright: its own Trip or Precision (the Prone lands after it).
        fresh = mix([(ph - pc, hit_t), (pc, crit_t), (1.0, prec_d), (p_plain_miss, a["miss_pmf"])])
        return mix([
            (ph - pc, conv(hit_t, tripped)), (pc, conv(crit_t, tripped)),
            (1.0, conv(prec_d, D)),                       # Precision spent the turn's maneuver
            (p_plain_miss, conv(a["miss_pmf"], fresh)),
        ])
    want = turn(Dp)
    same_pmf(creature(f, t)["damage"], want, "Trip then an advantaged swing")
    assert abs(mean(turn(D)) - mean(want)) > 0.05, "the test can tell the Advantage apart"
    close(cond(f, t, "prone"), ph * pf + p_plain_miss * ph * pf, "P(Prone)")
    print(f"✅ test_trip_prone_gives_next_swing_advantage passed (P(Prone) {cond(f, t, 'prone'):.4f}, "
          f"mean {mean(want):.3f} vs {mean(turn(D)):.3f} without the Advantage)")


def test_legendary_resistance_on_shield_bash():
    """Shield Master Fighter 5, four swings: Shield Bash on the first hit (STR save, rollFixedDcSave);
    a Legendary Resistance turns every failure into a success, so no Prone."""
    for scene, lr in (("shield", False), ("legendary", True)):
        b, me, (t, _), _ = fd.SCENES[scene][1](rpg)
        ready(b, me)
        f = b.eng.forecast_turn(b.bm, me)
        a, _ = swing(b.eng, b.bm, me, t)
        p_bash = 1 - (1 - a["p_hit"]) ** 4
        dc = rpg.CombatEngine.shield_bash_save_dc(b.stats(me))
        sv = b.eng.forecast_fixed_save(b.bm, t, rpg.SaveAbility.Strength, dc, "fixed")
        assert sv["legendary"] == lr, sv
        close(dict(f["resources"]).get("shield_bash", 0.0), p_bash, f"{scene}: P(Shield Bash)")
        if lr:
            close(cond(f, t, "legendary_resistance"), p_bash * sv["p_fail"], "P(Legendary Resistance spent)")
            close(cond(f, t, "prone"), 0.0, "no Prone through a Legendary Resistance")
            lr_branch = sum(br["p"] for br in f["branches"] if f"legendary_resistance:{t}" in br["events"])
            close(lr_branch, p_bash * sv["p_fail"], "the legendary_resistance branch")
        else:
            close(cond(f, t, "prone"), p_bash * sv["p_fail"], "P(Prone)")
    print(f"✅ test_legendary_resistance_on_shield_bash passed (P(LR) {p_bash * sv['p_fail']:.4f})")


def test_flurry_open_hand_topple_then_push():
    """Open Hand Monk 5 vs Stunned foes (so no Stunning Strike): the Attack action, then Flurry's two
    strikes. Each Flurry hit: Topple (DEX save), or Push (STR save) once the target is Prone."""
    b, me, foes, _ = fd._monk_scene(5, lambda r: r.MonkSubclass.WarriorOfTheOpenHand)(rpg)
    for j in foes:
        set_conds(b.eng, b.bm, j, stunned=True)
    ready(b, me)
    f = b.eng.forecast_turn(b.bm, me)
    t = next(int(e.split(":")[1]) for br in f["branches"] for e in br["events"] if e.startswith("flurry:"))
    assert "stunning_strike" not in dict(f["resources"]), "no Stunning Strike on a Stunned target"
    close(dict(f["resources"]).get("flurry", 0.0), 1.0, "the Flurry is taken")
    fa = b.eng.forecast_attack(b.bm, me, t, 0, attack_slot="bonus", unarmed_strike=True)
    q = fa["p_hit"]
    dc = 8 + b.stats(me).prof_bonus + (b.stats(me).wis - 10) // 2
    pd = b.eng.forecast_fixed_save(b.bm, t, rpg.SaveAbility.Dexterity, dc, "plain")["p_fail"]
    ps = b.eng.forecast_fixed_save(on_clone(b, t, prone=True), t, rpg.SaveAbility.Strength, dc,
                                   "plain")["p_fail"]
    close(cond(f, t, "prone"), q * pd + (1 - q * pd) * q * pd, "P(Prone)")
    close(cond(f, t, "pushed"), q * pd * q * ps, "P(pushed): toppled by the first strike, pushed by the second")
    close(dict(f["resources"]).get("open_hand", 0.0), 1 - (1 - q) ** 2, "P(the Open Hand rider)")
    print(f"✅ test_flurry_open_hand_topple_then_push passed (Prone {cond(f, t, 'prone'):.4f}, "
          f"pushed {cond(f, t, 'pushed'):.4f})")


def test_fireball_shared_roll():
    """Wizard 5's Fireball on two 30-HP foes: one 8d6 roll for both, a DEX save each. Both drop only
    when both fail and the one roll reaches 30: P = pf² · P(8d6 ≥ 30), not pf² · P(8d6 ≥ 30)²."""
    b, me, (f1, f2), _ = fd._caster("Wizard", 5, ["Fireball"], "PreferAOE", conc=())(rpg)
    ready(b, me)
    f = b.eng.forecast_turn(b.bm, me, rpg.NpcAutomationStrategy.PreferAOE)
    assert f["kind"] == "spell", f["kind"]
    assert dict(f["resources"]).get("slot L3", 0.0) == 1.0, f["resources"]
    R = dice(8, 6)
    hp = 30
    p_kill = sum(R[hp:])
    pfs = []
    for j in (f1, f2):
        sv = b.eng.forecast_save(b.bm, me, j, 0, 3)
        pf = sv["p_fail"]
        pfs.append(pf)
        same_pmf(sv["fail_pmf"], R, "Layer 1's failed-save damage is 8d6")
        want = [0.0] * (hp + 1)
        for r, pr in enumerate(R):
            want[max(0, hp - r)] += pf * pr
            want[max(0, hp - r // 2)] += (1 - pf) * pr
        same_pmf(creature(f, j)["hp"], want, f"foe {j} HP")
        close(creature(f, j)["p_drop"], pf * p_kill, f"foe {j} P(drop)")
    both = sum(br["p"] for br in f["branches"] if f"drop:{f1}" in br["events"] and f"drop:{f2}" in br["events"])
    indep = pfs[0] * pfs[1] * p_kill ** 2
    close(both, pfs[0] * pfs[1] * p_kill, "P(both drop): one shared roll")
    assert abs(both - indep) > 0.05, "independent rolls would read differently"
    close(sum(br["p"] for br in f["branches"]), 1.0, "the branches cover the turn")
    print(f"✅ test_fireball_shared_roll passed (P(both drop) {both:.4f}; independent rolls "
          f"would give {indep:.4f})")


# ── (b) Drift guard ──────────────────────────────────────────────────────────

def test_drift_every_scene():
    """forecast_turn against N_DRIFT real turns on every tools/forecast_drift.py scene."""
    bad = []
    worst_tv = (0.0, "")
    worst_pull = (0.0, "")
    for name in fd.SCENES:
        res = fd.run_scene(rpg, name, N_DRIFT, SEED)
        for j, c in res["creatures"].items():
            tag = f"{name}:{j}"
            if not c["touched"]:
                for k, v in c["probabilities"].items():
                    bad.append(f"{tag} untouched by the forecast, yet {k} observed {v['observed']:.4f}")
                continue
            tv = c["hp_tv"]
            if tv > worst_tv[0] and name not in WIDE_PMF:
                worst_tv = (tv, tag)
            if tv > TV_MAX and name not in WIDE_PMF:
                bad.append(f"{tag} HP TV {tv:.4f} > {TV_MAX}")
            rows = dict(c["probabilities"])
            rows["mean HP lost"] = c["mean_hp_lost"]
            for k, v in rows.items():
                if abs(v["pull"]) > abs(worst_pull[0]):
                    worst_pull = (v["pull"], f"{tag} {k}")
                if abs(v["pull"]) > PULL_MAX:
                    bad.append(f"{tag} {k}: forecast {v['forecast']:.4f} vs observed {v['observed']:.4f} "
                               f"({v['pull']:+.1f}σ)")
    assert not bad, "drift:\n  " + "\n  ".join(bad)
    print(f"✅ test_drift_every_scene passed ({len(fd.SCENES)} scenes × {N_DRIFT} turns; "
          f"worst HP TV {worst_tv[0]:.4f} ({worst_tv[1]}), worst pull {worst_pull[0]:+.2f}σ ({worst_pull[1]}))")


if __name__ == "__main__":
    tests = [v for k, v in globals().items() if k.startswith("test_") and callable(v)]
    failed = 0
    for fn in tests:
        try:
            fn()
        except Exception as e:  # noqa: BLE001 — report every failure, then exit non-zero
            failed += 1
            import traceback
            traceback.print_exc()
            print(f"❌ {fn.__name__}: {e}")
    print(f"\n{len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)
