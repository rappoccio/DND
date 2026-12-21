import sys, time, signal, traceback, collections
sys.path.insert(0, "/home/user/Claude/DND/tests")
import gui_driver  # noqa
import arena
calls = collections.Counter()
orig = arena.band_draw
def spy(eng, bm, idx, actions, default, band, direct, cfg=None):
    calls[idx] += 1
    r = orig(eng, bm, idx, actions, default, band, direct, cfg)
    if calls[idx] % 200 == 0:
        a = actions[r[0]] if r[0] >= 0 else None
        print("LOOP?", idx, bm.placed_agents[idx].name, calls[idx], r[1],
              a.kind if a else None, a.legal if a else None, flush=True)
        if calls[idx] >= 600:
            traceback.print_stack(limit=8); sys.exit(1)
    return r
arena.band_draw = spy
for s in range(11, 11 + int(sys.argv[1])):
    sc = arena.scenario_for_split(11, s - 11, "train")
    t = time.time(); calls.clear()
    o = arena.run_episode(sc, s)
    print("ep", s, o["winner"], o["rounds"], f"{time.time()-t:.1f}s", flush=True)
