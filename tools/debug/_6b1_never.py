import sys, json, collections
sys.path.insert(0, "/home/user/Claude/DND/gui")
import encounter_store as es
ds = es.open_batches(es.batch_dir_for(sys.argv[1]))
seen = collections.Counter()
for r in ds["decisions"].to_table(columns=["band_options"]).to_pylist():
    for o in r["band_options"] or []:
        if ": " in o: seen[o.split(": ", 1)[1]] += 1
t = json.load(open("/home/user/Claude/DND/gui/pc_templates.json"))
names = set()
for v in t["subclasses"].values():
    for ns in ((v.get("signatures") or {}).get("spells") or {}).values(): names |= set(ns)
    for ns in (v.get("arcanum") or {}).values(): names |= set(ns)
cat = {s["name"]: s["level"] for s in json.load(open("/home/user/Claude/DND/gui/spells.json"))}
print("never an option:", sorted(n for n in names if n in cat and not seen[n]))
