import os, sys, tempfile
sys.path.insert(0, "/home/user/Claude/DND/tests"); sys.path.insert(0, "/home/user/Claude/DND/gui")
import gui_driver  # noqa
import arena, sim_trace
sc = arena.generate_scenario(3)
print(sc.meta["mobs"], sc.meta["mob_role"], sc.meta["group"])
with tempfile.TemporaryDirectory() as td:
    path = os.path.join(td, "ep.jsonl")
    a = arena.run_episode(sc, 3, "l4-macro", trace_path=path)
    tr = sim_trace.load_trace(path)
for t in tr.turns:
    d = t.decision
    if d and d["level"] == 5 and d["strategy"] != "Policy" and d["rung"] != "Simple":
        print(t.actor if hasattr(t,'actor') else '', d)
print("MOBS", sc.meta["mobs"], sc.meta["mob_role"], sc.meta["group"])
# Ask the engine at a decision point: rebuild and step until agent 8 acts.
import rpg_battle_map as rpg
ar = arena.arena()
seen = []
def factory(eng, bm, seed):
    def rank(idx, archetype, actions):
        want = eng.npc_heuristic_macro_action(bm, idx)
        pick = [i for i, a in enumerate(actions) if arena.same_macro(a, want)][:1]
        if (not pick or not actions[pick[0]].legal) and len(seen) < 4:
            seen.append(1)
            me = bm.placed_agents[idx]
            print("MISS", len(pick), any(a.legal for a in actions), me.name, "want", want.kind, want.target_agent, want.spell_idx,
                  (want.target_cell.col, want.target_cell.row), want.slot_level, want.legal)
            for a in actions:
                if a.kind == want.kind:
                    print("   cand", a.kind, a.target_agent, a.spell_idx,
                          (a.target_cell.col, a.target_cell.row), a.slot_level, a.legal)
            if 0 <= want.spell_idx < len(me.spells): print("   spell", me.spells[want.spell_idx].name)
        return pick
    return rank
arena.run_episode(sc, 3, "l4-macro", policy_factory=factory)
