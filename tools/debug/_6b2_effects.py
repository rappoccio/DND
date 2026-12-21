import os, sys, tempfile, shutil, io, contextlib
sys.path.insert(0, "/home/user/Claude/DND/tests"); sys.path.insert(0, "/home/user/Claude/DND/tools")
import gui_driver  # noqa
import arena, print_encounter as pe
tmp = tempfile.mkdtemp(); d = os.path.join(tmp, "b")
with contextlib.redirect_stdout(io.StringIO()):
    arena.main(["run", "--episodes", "3", "--jobs", "1", "--seed", "11", "--record", d,
                "--out", os.path.join(tmp, "o.jsonl")])
ds = pe.es.open_batches(d)
eid = pe.resolve_encounter(ds, "1")
data = pe.load(ds, eid)
segs = {s["segment"]: s for s in data["segments"]}
for e in data["effects"]:
    if e["segment"] not in segs:
        print("ORPHAN", e)
shutil.rmtree(tmp)
