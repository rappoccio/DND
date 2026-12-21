#!/usr/bin/env python3
"""The encounter record's C++ recorder (NPC_LEARNING_PLAN.md Step 5d.1; E2-E5, E12, E13).

Every die the engine rolls while a fight is recorded lands on a typed roll record (E12): the
recorder counts any that don't ("orphans", by call site) and this suite holds that count at zero
across a spread of arena encounters, so a new feature can't roll dice off the record. Recording
never draws from the RNG, so a recorded fight is the same fight as an unrecorded one (E13). The
record itself is checked for consistency: every die appears once, d20 totals are the kept die plus
the named modifiers, damage rows reconcile with the HP they took, and every row points at a turn,
segment and roll that exist.
"""

import collections

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import rpg_battle_map as rpg
import arena
from test_determinism import _build_scene

N_SPREAD = 60          # arena encounters in the completeness spread (~5 s)
SEED0 = 3000           # disjoint from test_arena.py's seeds
_TIMING = ("load_s", "fight_s", "wall_s", "trace")
D20_KINDS = {"attack", "save", "check", "death_save", "initiative", "concentration"}


def _episode(seed, record):
    """One arena episode; returns (outcome, engine). With record, the engine records it."""
    a = arena.arena()
    orig = a.load_board
    held = {}

    def load_board(*args, **kw):
        bm, eng = orig(*args, **kw)
        if record:
            eng.record_start(bm)
        held["eng"] = eng
        return bm, eng

    a.load_board = load_board
    try:
        out = arena.run_episode(arena.generate_scenario(seed), seed)
    finally:
        del a.load_board          # the instance attribute shadowed the method
    return out, held["eng"]


def _stable(outcome):
    return {k: v for k, v in outcome.items() if k not in _TIMING}


def _check_record(eng, where):
    """The record's internal consistency. Returns the number of rolls checked."""
    rec = eng.encounter_record()
    comp = eng.record_completeness()
    T, S, R = rec["turns"], rec["segments"], rec["rolls"]
    M, P, D, E = rec["modifiers"], rec["replacements"], rec["damage"], rec["effects"]
    n_turns, n_segs, n_rolls = len(T["turn"]), len(S["segment"]), len(R["roll"])

    assert T["turn"] == list(range(n_turns)), where
    assert S["segment"] == list(range(n_segs)), where
    assert R["roll"] == list(range(n_rolls)), where
    assert all(d in ("npc", "human") for d in T["driver"]), where
    for i in range(n_segs):
        assert -1 <= S["turn"][i] < n_turns, (where, "segment turn", i)
        assert S["kind"][i] in ("Move", "Action", "Bonus Action", "Reaction", "Free", "Legendary"), \
            (where, S["kind"][i])
        assert S["parent"][i] < i, (where, "segment parent", i)
        if S["kind"][i] == "Move" and S["path"][i]:
            assert S["mode"][i] and S["feet"][i] >= 0, (where, "move", i)

    # E12 again, from the record's side: every die rolled is in exactly one roll.
    assert sum(len(f) for f in R["dice_faces"]) == comp["dice"] - comp["orphans"], where
    mods = collections.defaultdict(int)
    for r, v in zip(M["roll"], M["value"]):
        assert 0 <= r < n_rolls, (where, "modifier roll", r)
        mods[r] += v
    replaced = set(P["roll"])
    for r in replaced:
        assert 0 <= r < n_rolls, (where, "replacement roll", r)
    for i in range(n_rolls):
        kind = R["kind"][i]
        assert len(R["dice_sides"][i]) == len(R["dice_faces"][i]), (where, i)
        assert all(1 <= f <= s for s, f in zip(R["dice_sides"][i], R["dice_faces"][i])), (where, i)
        assert -1 <= R["turn"][i] < n_turns and -1 <= R["segment"][i] < n_segs, (where, i)
        assert R["parent"][i] < i, (where, "roll parent", i)
        if kind in D20_KINDS and R["dice_faces"][i] and i not in replaced:
            faces20 = [f for s, f in zip(R["dice_sides"][i], R["dice_faces"][i]) if s == 20]
            assert R["kept"][i] in faces20, (where, "kept d20", i, R["label"][i])
            if kind != "check":    # a check's total is its caller's (5d.1 records the d20 only)
                assert R["total"][i] == R["kept"][i] + mods[i], \
                    (where, "d20 total", kind, R["label"][i], R["kept"][i], mods[i], R["total"][i])
        if kind == "attack" and R["result"][i]:
            assert R["result"][i] in ("hit", "miss") and R["roller"][i] >= 0, (where, i)
        if kind in ("save", "concentration", "death_save") and R["result"][i]:
            assert R["result"][i] in ("success", "fail"), (where, i)
    for k in range(len(D["amount"])):
        assert D["amount"][k] == (D["hp_before"][k] - D["hp_after"][k]) + D["temp_absorbed"][k], (where, k)
        if D["roll"][k] >= 0:
            assert R["kind"][D["roll"][k]] == "damage", (where, "damage row's roll", k)
    for k in range(len(E["kind"])):
        assert -1 <= E["segment"][k] < n_segs, (where, k)
    return n_rolls


# ── E12: every die is on the record ──────────────────────────────────────────
def test_every_die_is_recorded():
    dice = rolls = 0
    sites = collections.Counter()
    unsegmented = 0
    unrecorded = collections.Counter()
    for s in range(SEED0, SEED0 + N_SPREAD):
        _, eng = _episode(s, record=True)
        comp = eng.record_completeness()
        dice += comp["dice"]
        sites.update(comp["orphan_sites"])
        unrecorded.update(comp["unrecorded_sites"])
        unsegmented += comp["unsegmented"]
        rolls += _check_record(eng, f"seed {s}")
    assert dice > 5000, dice   # the spread really rolls (a broken feed would pass vacuously)
    assert not sites, "dice rolled off the record:\n" + "\n".join(
        f"{v:5d}  {k}" for k, v in sites.most_common())
    assert unsegmented == 0, unsegmented
    # E20: every weapon hit's damage is accounted for by its rolls and named pieces.
    assert not unrecorded, "hit damage off the record (by attack):\n" + "\n".join(
        f"{v:5d}  {k}" for k, v in unrecorded.most_common())
    print(f"✅ test_every_die_is_recorded passed ({N_SPREAD} encounters, {dice} dice, {rolls} rolls)")


# ── E13: recording rolls nothing ─────────────────────────────────────────────
def test_recording_changes_no_roll():
    for s in range(SEED0, SEED0 + 6):
        off, _ = _episode(s, record=False)
        on, _ = _episode(s, record=True)
        assert _stable(off) == _stable(on), (s, _stable(off), _stable(on))
    print("✅ test_recording_changes_no_roll passed")


def test_off_records_nothing():
    _, eng = _episode(SEED0, record=False)
    comp = eng.record_completeness()
    assert not eng.recording and comp["dice"] == 0 and comp["orphans"] == 0
    assert all(not col for table in eng.encounter_record().values() for col in table.values())
    print("✅ test_off_records_nothing passed")


# ── One scripted attack, end to end ──────────────────────────────────────────
def test_one_attack_is_recorded():
    """Aria's Longsword on Skarn (the determinism scene): an Action segment holding the attack roll
    (d20, named modifiers, AC, result), its damage roll under it, and the damage row it caused."""
    bm, eng, _logger, ag = _build_scene()
    assert bm.set_agent_position(ag["Skarn"], rpg.Cell(4, 3))   # next to Aria (3, 3)
    eng.record_start(bm)
    eng.record_round(0)
    aria, skarn = ag["Aria"], ag["Skarn"]
    hp0 = eng.get_agent_stats(bm, skarn).hp_cur
    eng.begin_turn(bm, aria)
    res = None
    for _ in range(20):          # swing until one lands (deterministic seed: the same swings each run)
        res = eng.execute_action(bm, rpg.Attack(aria, skarn, 0))
        if res.hit:
            break
    assert res is not None and res.hit
    eng.end_turn(bm, aria)
    eng.record_stop(bm)
    rec = eng.encounter_record()
    _check_record(eng, "scripted")
    T, S, R, M, D = rec["turns"], rec["segments"], rec["rolls"], rec["modifiers"], rec["damage"]

    assert T["actor"] == [aria] and T["round"] == [0] and T["driver"] == ["human"]
    assert S["kind"][:2] == ["Free", "Action"] and S["action"][:2] == ["Start of turn", "Attack"]
    act = S["segment"][1]
    assert S["targets"][act] == [skarn]
    attacks = [i for i in R["roll"] if R["kind"][i] == "attack"]
    assert attacks and all(R["segment"][i] == act for i in attacks)
    assert all(R["label"][i] == "Longsword" and R["roller"][i] == aria and R["target"][i] == skarn
               and R["target_number"][i] == res.target_ac for i in attacks)
    hit = attacks[-1]
    assert R["result"][hit] == "hit" and R["total"][hit] == res.total_roll and R["kept"][hit] == res.d20
    names = {n for r, n in zip(M["roll"], M["name"]) if r == hit}
    assert "ability" in names, names   # the scene's Longsword isn't proficient: no proficiency piece
    dmg = [i for i in R["roll"] if R["kind"][i] == "damage" and R["parent"][i] == hit]
    assert len(dmg) == 1, dmg
    d = dmg[0]
    assert R["dice_sides"][d] == [8] * len(R["dice_faces"][d]) and R["dice_faces"][d] == list(res.dice_results)
    assert R["total"][d] == res.total_damage and R["damage_types"][d] == ["Slashing"]
    assert D["roll"] == [d] and D["source"] == [aria] and D["target"] == [skarn]
    assert D["hp_before"] == [hp0] and D["hp_after"] == [hp0 - res.total_damage] and D["type"] == ["Slashing"]
    print("✅ test_one_attack_is_recorded passed")


# ── Conditions that expire are recorded ending ───────────────────────────────
def test_expired_condition_records_off():
    """A condition that runs out (the per-caster tick, the round tick) records condition_off,
    not only one removed by a save: before, Command's 1-turn Incapacitated never ended on the
    record. Exactly one row per ending: a save removal isn't recorded twice."""
    bm, eng, _logger, ag = _build_scene()
    eng.record_start(bm)
    eng.record_round(0)
    aria, skarn = ag["Aria"], ag["Skarn"]

    def cond(name, caster):
        c = rpg.ActiveAgentCondition()
        c.agent_idx, c.caster_idx, c.condition_name = skarn, caster, name
        c.turns_remaining, c.save_repeat_turns, c.next_save_turn = 1, -1, -1
        return eng.add_agent_condition(bm, c)

    cond("Incapacitated", aria)
    cond("Frightened", -1)
    cid = cond("Blinded", aria)
    eng.begin_turn(bm, aria)
    eng.remove_agent_condition(bm, cid)                 # removal path
    eng.tick_agent_conditions_for_caster(bm, aria)      # Incapacitated: caster-tick expiry
    eng.end_turn(bm, aria)
    eng.tick_agent_conditions(bm)                       # Frightened: round-tick expiry
    eng.record_stop(bm)
    E = eng.encounter_record()["effects"]
    off = sorted(n for k, n, t in zip(E["kind"], E["name"], E["target"])
                 if k == "condition_off" and t == skarn)
    assert off == ["Blinded", "Frightened", "Incapacitated"], off
    print("✅ test_expired_condition_records_off passed")


# ── Prone, which is a flag only, is recorded going on and coming off ─────────
def _prone_rows(eng, who):
    E = eng.encounter_record()["effects"]
    return [(k, src) for k, n, src, t in zip(E["kind"], E["name"], E["source"], E["target"])
            if n == "Prone" and t == who]


def test_prone_is_recorded():
    """applyProne records condition_on once, with its source, only when the flag goes false -> true;
    standing up records condition_off once; an immune creature records nothing. Shove and Command's
    Grovel both go through it."""
    from test_bard import _glamour6, _charm, _cast_command
    from test_helpers import setup_battle_map, setup_combat_engine, add_agent_to_battle, create_test_agent

    # Shove (knock prone), then a second apply_prone on the prone target, then standing up.
    bm, eng, _logger, ag = _build_scene()
    aria, skarn = ag["Aria"], ag["Skarn"]
    assert bm.set_agent_position(skarn, rpg.Cell(4, 3))
    eng.record_start(bm)
    eng.record_round(0)
    eng.begin_turn(bm, aria)
    for _ in range(40):
        act = rpg.ShoveAction()
        act.attacker_idx, act.target_idx, act.knock_prone = aria, skarn, True
        if eng.execute_shove(bm, act).knocked_prone:
            break
    assert eng.get_agent_conditions(bm, skarn).prone
    eng.apply_prone(bm, skarn, aria)                       # already down: no second row
    eng.end_turn(bm, aria)
    eng.begin_turn(bm, skarn)
    if eng.get_agent_conditions(bm, skarn).prone:          # a PC-driven stand-up, if the seeding didn't
        eng.standup(bm, skarn)
    assert not eng.get_agent_conditions(bm, skarn).prone
    eng.record_stop(bm)
    assert _prone_rows(eng, skarn) == [("condition_on", aria), ("condition_off", skarn)], \
        _prone_rows(eng, skarn)

    # Immune: nothing lands, nothing is recorded.
    eng2 = rpg.CombatEngine(7)
    bm2 = setup_battle_map()
    t = add_agent_to_battle(eng2, bm2, create_test_agent("Stone", 5, 5))
    s = eng2.get_agent_stats(bm2, t)
    s.condition_immunities = ["Prone"]
    eng2.set_agent_stats(bm2, t, s)
    eng2.record_start(bm2)
    eng2.apply_prone(bm2, t)
    eng2.record_stop(bm2)
    assert not eng2.get_agent_conditions(bm2, t).prone and _prone_rows(eng2, t) == []

    # Command: Grovel.
    bm3 = setup_battle_map(); eng3 = setup_combat_engine()
    bard = add_agent_to_battle(eng3, bm3, create_test_agent("GlamourBard", 5, 5))
    foe = add_agent_to_battle(eng3, bm3, create_test_agent("Foe", 6, 5))
    _glamour6(eng3, bm3, bard)
    eng3.activate_mantle_of_majesty(bm3, bard)
    _charm(eng3, bm3, foe, bard)                           # the save auto-fails
    eng3.record_start(bm3)
    _cast_command(eng3, bm3, bard, foe, 2)
    eng3.record_stop(bm3)
    assert eng3.get_agent_conditions(bm3, foe).prone
    assert _prone_rows(eng3, foe) == [("condition_on", bard)], _prone_rows(eng3, foe)
    print("✅ test_prone_is_recorded passed")


# ── Grappled, a flag too, is recorded where the flag changes ─────────────────
def test_grapple_is_recorded():
    """A grapple is the grappled flag, not an active condition: every path that sets or clears it
    (weapon riders, the Grapple action, escapes, drop_grapples_by) goes through setAgentConditions,
    which records condition_on with the grappler as source and condition_off when it ends."""
    bm, eng, _logger, ag = _build_scene()
    aria, skarn = ag["Aria"], ag["Skarn"]
    eng.record_start(bm)
    eng.record_round(0)
    c = eng.get_agent_conditions(bm, skarn)
    c.grappled, c.grappler_idx, c.grapple_escape_dc = True, aria, 14
    eng.set_agent_conditions(bm, skarn, c)
    eng.set_agent_conditions(bm, skarn, eng.get_agent_conditions(bm, skarn))   # no change: no row
    eng.drop_grapples_by(bm, aria)
    eng.record_stop(bm)
    E = eng.encounter_record()["effects"]
    rows = [(k, src) for k, n, src, t in zip(E["kind"], E["name"], E["source"], E["target"])
            if n == "Grappled" and t == skarn]
    assert rows == [("condition_on", aria), ("condition_off", aria)], rows
    print("✅ test_grapple_is_recorded passed")


if __name__ == "__main__":
    test_grapple_is_recorded()
    test_prone_is_recorded()
    test_expired_condition_records_off()
    test_off_records_nothing()
    test_one_attack_is_recorded()
    test_recording_changes_no_roll()
    test_every_die_is_recorded()
    print("\nAll encounter-record tests passed.")
