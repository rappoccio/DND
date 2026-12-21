#!/usr/bin/env python3
"""Behaviour cloning of Level 4 (NPC_LEARNING_PLAN.md Step 6, gui/ml/).

A recorded l4-macro batch (5d.5, E18) carries Level 4's labels with arrays that point at the
right creatures; the reader gives back what was decided; recording the labels leaves the fight
unchanged; the model masks illegal candidates and doesn't care how a batch is padded; a small
model can fit its data; Defer hands the turn to the fallback chain; and a checkpoint runs as the
arena's ``bc`` policy, reproducibly.
"""

import os
import shutil
import tempfile

import gui_driver   # noqa: F401 — sets the dummy SDL drivers and gui/ on sys.path first

import numpy as np
import torch

import rpg_battle_map as rpg
import arena
from ml import dataset as D
from ml import features as F
from ml import model as Mdl
from ml import policy as P
from ml import train as T

_TMP = tempfile.mkdtemp(prefix="ml_bc_")
_DATA = os.path.join(_TMP, "data")
_CKPT = os.path.join(_TMP, "tiny.pt")


def _capture(k0=0, k1=3) -> list[dict]:
    """Episodes k0..k1-1 (the recorder's scenarios and seeds) run unrecorded, with every
    decision featurized and labelled in memory: what the batch must hold."""
    out = []
    for k in range(k0, k1):
        sc = arena.scenario_for_split(1, k, "any")
        rows = []

        def factory(eng, bm, seed, rows=rows):
            return arena.l4_label_policy(eng, bm, rows)
        arena.run_episode(sc, 7919 + k, "l4-macro", policy_factory=factory)
        out += [dict(r, heldout=sc.split == "heldout", episode=k) for r in rows]
    return out


def _data() -> D.Decisions:
    if not os.path.isdir(_DATA):
        D.record(_DATA, 4, quiet=True)
    return D.Decisions(_DATA)


def _tiny_model() -> str:
    if not os.path.exists(_CKPT):
        torch.manual_seed(0)
        T.train(_data(), _CKPT, epochs=1, batch=64, d=32, layers=1, heads=2, ff=64,
                log=lambda *_: None)
    return _CKPT


# ── Features ─────────────────────────────────────────────────────────────────
def test_featurize_points_at_the_right_creatures():
    """Each candidate's target row is that creature's token, the label is a legal candidate,
    and the shapes match the field lists."""
    seen = []

    def factory(eng, bm, seed):
        def rank(idx, archetype, actions):
            s = F.featurize(eng, bm, idx, archetype, actions)
            obs = eng.get_entity_observation(bm, idx)
            seen.append((s, [a.target_agent for a in actions], list(obs.agent_indices),
                         [int(a.kind) for a in actions], [a.spell_idx for a in actions]))
            return []
        return rank
    sc = arena.scenario_for_split(1, 0, "any")
    arena.run_episode(sc, 11, "l4-macro", policy_factory=factory)
    assert seen, "the policy was never asked"
    for s, targets, rows, kinds, spells in seen:
        assert s["tokens"].shape == (len(rows), F.TOKEN_DIM)
        assert s["map"].shape == (F.MAP_DIM,)
        assert s["cand"].shape == (len(targets), F.CAND_DIM)
        assert s["tokens"][0][F.ENTITY_FIELDS.index("is_self")] == 1.0
        for m, t in enumerate(targets):
            r = s["cand_target"][m]
            assert (r < 0) == (t < 0 or t not in rows)
            if r >= 0:
                assert rows[r] == t
            assert s["cand"][m][kinds[m]] == 1.0 and s["cand"][m][:F.KIND_COUNT].sum() == 1.0
            assert s["cand"][m][F.CAND_FIELDS.index("has_spell")] == float(spells[m] >= 0)
            if spells[m] < 0:
                assert s["cand"][m][F.CAND_FIELDS.index("kills_target")] == 0.0
                assert s["cand"][m][F.CAND_FIELDS.index("gate_holds")] == 0.0
    print("✅ test_featurize_points_at_the_right_creatures passed")


def test_spell_features_tell_effects_apart():
    """6b.4: a spell's condition flags (fail_into included) and its kill threshold."""
    import json
    from helpers import _dict_to_spell
    with open("spells.json") as f:
        raw = json.load(f)
    cat = {d["name"]: d for d in (raw if isinstance(raw, list) else raw["spells"])}

    def feats(name):
        return dict(zip(F.SPELL_FIELDS, F.spell_features(_dict_to_spell(cat[name]))))

    def conds(name):
        return {c for c in F.SPELL_CONDITIONS if feats(name)[f"cond_{c}"]}
    assert conds("Hold Person") == {"Paralyzed"}
    assert conds("Banishment") == {"Banished"}
    assert "Incapacitated" in conds("Sleep")
    assert conds("Fire Bolt") == set() and feats("Fire Bolt")["kill_threshold"] == 0.0
    assert feats("Power Word Kill")["kill_threshold"] == 1.0
    assert feats("Power Word Kill")["condition_gate"] == 0.0
    assert "Stunned" in conds("Power Word Stun")
    assert feats("Power Word Stun")["condition_gate"] == 1.5
    assert feats("Power Word Stun")["kill_threshold"] == 0.0 and feats("Hold Person")["condition_gate"] == 0.0
    print("✅ test_spell_features_tell_effects_apart passed")


def test_labels_are_level4s_choice():
    """A stored label is a legal candidate (or Defer, when Level 4's choice is not legal); every
    stored decision has a legal candidate; a sample's split is its scenario's."""
    d = _data()
    assert len(d)
    for i in range(len(d)):
        s = d.sample(i)
        assert s["legal"].any()
        if s["label"] != D.DEFER:
            assert 0 <= s["label"] < len(s["cand"]) and s["legal"][s["label"]]
    splits = {k: arena.scenario_for_split(1, k, "any").split == "heldout" for k in range(4)}
    assert all(d.heldout[i] == splits[int(d.episode[i])] for i in range(len(d)))
    info = d.summary()
    assert info["deferred"] == int((d.label == D.DEFER).sum())
    assert sum(info["deferred_by"].values()) == info["deferred"]
    print(f"✅ test_labels_are_level4s_choice passed ({len(d)} decisions, "
          f"{info['deferred']} deferred)")


def test_batch_reads_back_what_was_decided():
    """The reader's decisions are, in order, the ones the same episodes make unrecorded."""
    d = _data()
    want = _capture(0, 4)
    assert len(d) == len(want)
    for i in range(len(d)):
        a, b = d.sample(i), want[i]
        for key in ("tokens", "map", "cand", "cand_target", "legal"):
            assert np.array_equal(a[key], b[key]), (i, key)
        assert a["label"] == b["label"] and a["arch"] == b["archetype"]
        assert d.heldout[i] == b["heldout"] and d.episode[i] == b["episode"]
        assert d.agent[i] == b["actor"]          # (turn ordinals: the recorded test below)
    print("✅ test_batch_reads_back_what_was_decided passed")


def test_recording_labels_leaves_the_fight_unchanged():
    """A recorded l4-macro episode (labels kept) is the same fight as an unrecorded one, and its
    features rows sit on turns the NPCs took."""
    # Scenario 3 (three monsters): scenario 1's lone Creeping Hut can spend the whole fight Stunned
    # and Command-Halted, which leaves no decision to keep.
    sc = arena.scenario_for_split(1, 3, "any")
    keep = ("winner", "reason", "rounds", "turns", "standing", "hp_frac")
    a = arena.run_episode(sc, 7920, "l4-macro")
    b = arena.run_episode(sc, 7920, "l4-macro", record=True)
    assert {k: a[k] for k in keep} == {k: b[k] for k in keep}
    rec = arena.arena().last_record
    assert rec["features"], "no decisions kept"
    turns = {t: actor for t, actor in zip(rec["record"]["turns"]["turn"],
                                          rec["record"]["turns"]["actor"])}
    for r in rec["features"]:
        assert turns.get(r["turn"]) == r["actor"], r["turn"]
    assert not rec["completeness"]["orphans"]
    print("✅ test_recording_labels_leaves_the_fight_unchanged passed")


def test_reader_refuses_another_feature_version():
    import json
    import encounter_store as es
    _data()
    bad = os.path.join(_TMP, "bad_batch")
    shutil.copytree(_DATA, bad)
    m = es.read_manifest(bad)
    m["feature_version"] = F.FEATURE_VERSION + 1
    with open(os.path.join(bad, "manifest.json"), "w") as f:
        json.dump(m, f)
    try:
        D.Decisions(bad)
    except ValueError as e:
        assert "feature version" in str(e)
    else:
        raise AssertionError("a batch from another feature version was read")
    print("✅ test_reader_refuses_another_feature_version passed")


# ── Model ────────────────────────────────────────────────────────────────────
def test_model_masks_illegal_and_ignores_padding():
    torch.manual_seed(0)
    net = Mdl.EntityPolicy(d=32, layers=2, heads=2, ff=64).eval()
    d = _data()
    small = min(range(len(d)), key=lambda i: (len(d.sample(i)["cand"]), len(d.sample(i)["tokens"])))
    big = max(range(len(d)), key=lambda i: (len(d.sample(i)["cand"]), len(d.sample(i)["tokens"])))
    s, b = d.sample(small), d.sample(big)
    assert len(b["cand"]) > len(s["cand"])
    with torch.no_grad():
        alone = net(Mdl.collate([s]))[0]
        padded = net(Mdl.collate([s, b]))[0]
    m = len(s["cand"])
    assert alone.shape[0] == m + 1 and padded.shape[0] == len(b["cand"]) + 1
    legal = torch.from_numpy(s["legal"])
    assert (alone[:m][~legal] <= Mdl.NEG / 2).all()
    assert torch.allclose(alone[:m][legal], padded[:m][legal], atol=1e-5)
    assert torch.allclose(alone[-1], padded[-1], atol=1e-5)          # Defer
    assert (padded[m:-1] <= Mdl.NEG / 2).all()                        # padding never wins
    print("✅ test_model_masks_illegal_and_ignores_padding passed")


def test_collate_maps_defer_to_the_last_column():
    d = _data()
    i = next(i for i in range(len(d)) if d.label[i] != D.DEFER)
    s, t = d.sample(i), dict(d.sample(i), label=D.DEFER)
    b = Mdl.collate([s, t])
    assert int(b["label"][0]) == s["label"]
    assert int(b["label"][1]) == b["cand"].shape[1]
    print("✅ test_collate_maps_defer_to_the_last_column passed")


def test_a_small_model_fits_its_data():
    """Training lowers the loss: the pipeline learns (the gate itself is a long run)."""
    # The fixture is ~80 rows, one optimizer step an epoch, and the checkpoint is kept by held-out
    # top-1, which 30 held-out rows rarely move: comparing that checkpoint's loss with an untrained
    # model's was a coin flip on the data. The training loss across epochs is what training lowers.
    d = _data()
    hist = T.train(d, os.path.join(_TMP, "fit.pt"), epochs=4, batch=64, d=32, layers=1, heads=2,
                   ff=64, log=lambda *_: None)["history"]
    before, after = hist[0]["train_loss"], hist[-1]["train_loss"]
    assert after < before, [h["train_loss"] for h in hist]
    print(f"✅ test_a_small_model_fits_its_data passed (train loss {before} → {after})")


def test_checkpoint_refuses_another_feature_version():
    ck = torch.load(_tiny_model(), weights_only=False)
    ck["feature_version"] = F.FEATURE_VERSION + 1
    bad = os.path.join(_TMP, "bad.pt")
    torch.save(ck, bad)
    try:
        Mdl.load(bad)
    except ValueError as e:
        assert "feature version" in str(e)
    else:
        raise AssertionError("a checkpoint from another feature version loaded")
    print("✅ test_checkpoint_refuses_another_feature_version passed")


# ── Policy ───────────────────────────────────────────────────────────────────
def test_rank_defers_or_orders_legal_candidates():
    legal = np.array([True, False, True, True])
    assert P.rank_from_scores(np.array([0.1, 9.0, 0.5, 0.5, -1.0]), legal) == [2, 3, 0]
    assert P.rank_from_scores(np.array([0.1, 9.0, 0.5, 0.5, 2.0]), legal) == []
    assert P.rank_from_scores(np.array([0.1, 0.0]), np.array([False])) == []
    print("✅ test_rank_defers_or_orders_legal_candidates passed")


def test_bc_policy_runs_and_is_reproducible():
    """``npc_policy='bc'`` installs the checkpoint; NPC turns are Policy decisions; the same
    scenario and seed give the same outcome twice. No model → refused."""
    path = _tiny_model()
    sc = arena.scenario_for_split(5, 0, "heldout")
    calls = []
    base = P.factory(path)

    def counting(eng, bm, seed):
        rank = base(eng, bm, seed)

        def wrapped(idx, archetype, actions):
            out = rank(idx, archetype, actions)
            assert all(actions[i].legal for i in out)
            calls.append(len(out))
            return out
        return wrapped
    a = arena.run_episode(sc, 3, "bc", policy_factory=counting)
    b = arena.run_episode(sc, 3, "bc", model=path)
    c = arena.run_episode(sc, 3, "bc", model=path)
    keep = ("winner", "reason", "rounds", "turns", "standing", "hp_frac")
    assert calls, "the bc policy was never asked"
    assert {k: a[k] for k in keep} == {k: b[k] for k in keep} == {k: c[k] for k in keep}
    assert b["npc_policy"] == "bc"
    try:
        arena.run_episode(sc, 3, "bc")
    except ValueError as e:
        assert "model" in str(e)
    else:
        raise AssertionError("bc without a model ran")
    print("✅ test_bc_policy_runs_and_is_reproducible passed")


if __name__ == "__main__":
    try:
        test_featurize_points_at_the_right_creatures()
        test_spell_features_tell_effects_apart()
        test_labels_are_level4s_choice()
        test_batch_reads_back_what_was_decided()
        test_recording_labels_leaves_the_fight_unchanged()
        test_reader_refuses_another_feature_version()
        test_model_masks_illegal_and_ignores_padding()
        test_collate_maps_defer_to_the_last_column()
        test_a_small_model_fits_its_data()
        test_checkpoint_refuses_another_feature_version()
        test_rank_defers_or_orders_legal_candidates()
        test_bc_policy_runs_and_is_reproducible()
    finally:
        arena.arena().close()
        shutil.rmtree(_TMP, ignore_errors=True)
    print("\nAll ML behaviour-cloning tests passed! 🎉")
