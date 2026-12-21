import sys, collections
sys.path.insert(0, "/home/user/Claude/DND/tools"); sys.path.insert(0, "/home/user/Claude/DND/gui")
import encounter_store as es
ds = es.open_batches(es.batch_dir_for(sys.argv[1]))
dec = ds["decisions"].to_table().to_pylist()
draws = [r for r in dec if r["band_options"] is not None]
print("decisions", len(dec), "with a draw", len(draws))
bp = [r for r in draws if r["band_pick"] != r["band_default"]]
print(f"band option picked {len(bp)} = {len(bp)/max(1,len(draws)):.3f}")
print("default already a band option:", sum(1 for r in draws if r["band_options"][r["band_default"]].split(':')[0] != 'Defer' and r['band_probs'][r['band_default']] == max(r['band_probs']) and len(set(r['band_probs']))==1))
print(collections.Counter(len(r["band_options"]) for r in draws))
c = collections.Counter(r["band_options"][r["band_pick"]] for r in bp)
print(c.most_common(30))
