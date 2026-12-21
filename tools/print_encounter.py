#!/usr/bin/env python3
"""Print one recorded encounter (NPC_LEARNING_PLAN.md Step 5d.4, E16).

Reads a batch's Parquet tables (``gui/encounter_store.py``) and prints one encounter as one
line per turn, or as nested JSON::

    python3 tools/print_encounter.py experiments/mybatch              # its first encounter
    python3 tools/print_encounter.py mybatch -e 3                     # index 3 (or a full id)
    python3 tools/print_encounter.py mybatch --list                   # the batch's encounters
    python3 tools/print_encounter.py mybatch -e 3 --verbose           # name every modifier
    python3 tools/print_encounter.py mybatch -e 3 --json              # nested JSON

A bare batch name is looked up under ``experiments/``; a GUI fight's batch is a path
(``…/runs/<run>/records/<batch>``). Shorthand (E16)::

    Karlach: Move (3,4)→(5,6); Action: Greataxe on Zombie [d20(14)+7 = 21 vs AC 8 → hit;
             1d12(6)+3+2 = 11 slashing] Zombie 22→11
    adv(14*,7)+5 = 19      dis(14,7*)+5 = 12      d20(4→17 Portent)
    Zombie DEX save d20(9)+1 = 10 vs DC 14 → fail
    --verbose:  +5[STR 3, prof 2] +1d4(3)[Bless]

A generated PC's band draw (6b.1, K5) ends its turn's line with each option's probability:
``«band draw: Attack 0.25 · Control: Hold Monster 0.75 → Control: Hold Monster»``.

Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "gui"))

import pyarrow.dataset as pads     # noqa: E402

import encounter_store as es       # noqa: E402

D20 = 20
DICE_MODS = ("Bless", "Bane", "Bardic Inspiration", "Bardic", "Guidance", "Resistance")


# ── Loading ─────────────────────────────────────────────────────────────────

def _rows(ds, table: str, eid: str) -> list[dict]:
    return ds[table].to_table(filter=pads.field("encounter_id") == eid).to_pylist()


def resolve_encounter(ds, which: str | None) -> str:
    """``which``: None (the first), an index, or a full ``encounter_id``."""
    ids = [r["encounter_id"] for r in
           ds["encounters"].to_table(columns=["encounter_id", "index"]).sort_by("index").to_pylist()]
    if not ids:
        raise SystemExit("the batch holds no encounters")
    if which is None:
        return ids[0]
    if which in ids:
        return which
    if which.lstrip("-").isdigit():
        hits = [i for i in ids if i.rsplit(":", 1)[-1] == which]
        if hits:
            return hits[0]
    raise SystemExit(f"no encounter {which!r} in the batch (try --list)")


def load(ds, eid: str) -> dict:
    """Every table's rows for one encounter, ``encounter_id`` dropped."""
    out = {}
    for t in es.TABLES:
        if t == "features":             # model tensors: nothing to print
            continue
        rows = _rows(ds, t, eid)
        if t != "encounters":
            for r in rows:
                r.pop("encounter_id", None)
        out[t] = rows
    return out


# ── The model: rolls nested under segments, segments under turns ────────────

class Encounter:
    def __init__(self, data: dict):
        self.d = data
        self.enc = data["encounters"][0] if data["encounters"] else {}
        self.names = {c["agent"]: c["name"] for c in data["creatures"]}
        self.mods = defaultdict(list)
        for m in data["modifiers"]:
            self.mods[m["roll"]].append((m["name"], m["value"]))
        self.repl = defaultdict(list)
        for r in data["replacements"]:
            self.repl[r["roll"]].append(r)
        self.rolls = sorted(data["rolls"], key=lambda r: r["roll"])
        self.children = defaultdict(list)
        for r in self.rolls:
            if r["parent"] >= 0:
                self.children[r["parent"]].append(r)
        roll_ids = {r["roll"] for r in self.rolls}
        self.hp_by_roll = defaultdict(list)
        self.hp_loose = defaultdict(list)      # segment → damage rows no roll claims
        for dmg in data["damage"]:
            if dmg["roll"] in roll_ids:
                self.hp_by_roll[dmg["roll"]].append(dmg)
            else:
                self.hp_loose[dmg["segment"]].append(dmg)
        self.effects = defaultdict(list)
        self.loose_effects = defaultdict(list)  # turn → effects in no segment (-1: before turns)
        seg_ids = {s["segment"] for s in data["segments"]}
        for e in data["effects"]:
            if e["segment"] in seg_ids:
                self.effects[e["segment"]].append(e)
            else:
                self.loose_effects[e["turn"] if e["turn"] >= 0 else -1].append(e)
        self.seg_rolls = defaultdict(list)     # segment → its top-level rolls
        for r in self.rolls:
            if r["parent"] < 0 or r["parent"] not in roll_ids:
                self.seg_rolls[r["segment"]].append(r)
        segs = sorted(data["segments"], key=lambda s: s["segment"])
        self.reactions = defaultdict(list)     # parent segment → its nested segments
        self.turn_segs = defaultdict(list)
        for s in segs:
            if s["parent"] >= 0:
                self.reactions[s["parent"]].append(s)
            else:
                self.turn_segs[s["turn"]].append(s)
        self.decisions = {d["turn"]: d for d in data["decisions"]}
        self.turns = sorted(data["turns"], key=lambda t: t["turn"])

    def name(self, i) -> str:
        if i is None or i < 0:
            return "?"
        return self.names.get(i, f"#{i}")


# ── Text ────────────────────────────────────────────────────────────────────

def _cell(c) -> str:
    return f"({c['col']},{c['row']})" if c and c.get("col", -1) >= 0 else "?"


def _signed(v: int) -> str:
    return f"+{v}" if v >= 0 else f"{v}"


def _dice_groups(sides: list[int], faces: list[int]) -> list[tuple[int, list[int]]]:
    """Consecutive dice of one size, as (sides, faces)."""
    out: list[tuple[int, list[int]]] = []
    for s, f in zip(sides, faces):
        if out and out[-1][0] == s:
            out[-1][1].append(f)
        else:
            out.append((s, [f]))
    return out


def _dice_text(groups) -> str:
    return "+".join(f"{len(fs)}d{s}({','.join(map(str, fs))})" for s, fs in groups)


class Text:
    def __init__(self, enc: Encounter, verbose: bool):
        self.e = enc
        self.verbose = verbose

    # Modifiers: d20 rolls sum them (named under --verbose); damage lists each value.
    def _mod_text(self, roll: dict, extra: list[tuple[int, int]], *, listed: bool) -> str:
        mods = list(self.e.mods.get(roll["roll"], []))
        if not mods:
            return ""
        if self.verbose:
            plain = [(n, v) for n, v in mods if not self._dice_mod(n, v, extra, peek=True)]
            dice = [(n, v) for n, v in mods if (n, v) not in plain]
            out = ""
            if plain:
                tot = sum(v for _, v in plain)
                out += f"{_signed(tot)}[" + ", ".join(f"{n} {v}" for n, v in plain) + "]"
            for n, v in dice:
                s = self._dice_mod(n, v, extra)
                out += f" {'+' if v >= 0 else '-'}1d{s}({abs(v)})[{n}]"
            return out
        if listed:
            return "".join(_signed(v) for _, v in mods)
        return _signed(sum(v for _, v in mods))

    @staticmethod
    def _dice_mod(name, value, extra, peek=False):
        """A modifier rolled on one of the roll's extra dice (Bless's d4): that die's size."""
        if not any(name.startswith(p) for p in DICE_MODS):
            return None
        for k, (s, f) in enumerate(extra):
            if f == abs(value):
                if not peek:
                    extra.pop(k)
                return s
        return None

    def _d20_text(self, r: dict) -> str:
        d20s = [f for s, f in zip(r["dice_sides"], r["dice_faces"]) if s == D20]
        extra = [(s, f) for s, f in zip(r["dice_sides"], r["dice_faces"]) if s != D20]
        repl = self.e.repl.get(r["roll"], [])
        adv = r["adv"]
        if adv and len(d20s) >= 2:
            a, b = d20s[0], d20s[1]
            star_a = (a == r["kept"]) if adv > 0 else (a == r["kept"])
            if a == b:
                star_a = True
            fa, fb = (f"{a}*", str(b)) if star_a else (str(a), f"{b}*")
            base = f"{'adv' if adv > 0 else 'dis'}({fa},{fb})"
            rest = d20s[2:]
        elif d20s:
            base, rest = f"d20({d20s[0]})", d20s[1:]
        else:
            base, rest = "d20(?)", []
        for rp in repl:
            by = f" by {self.e.name(rp['by'])}" if rp.get("by", -1) >= 0 and rp["by"] != r["roller"] else ""
            inner = base[:-1] + f"→{rp['to']} {rp['source']}{by})"
            base = inner
        if rest and not repl:
            base += "[+" + ",".join(map(str, rest)) + "]"
        out = base + self._mod_text(r, extra, listed=False)
        return out + f" = {r['total']}"

    def _outcome(self, r: dict) -> str:
        res = r["result"] or ""
        if r["crit"] and res == "hit":
            res = "crit"
        elif r["nat1"] and res in ("miss", "fail", ""):
            res = (res + " (nat 1)").strip()
        return res

    def _damage_text(self, r: dict) -> str:
        groups = _dice_groups(r["dice_sides"], r["dice_faces"])
        extra: list = []
        text = ("crit " if r["crit"] else "") + _dice_text(groups)
        mods = self._mod_text(r, extra, listed=True)
        named = sum(v for _, v in self.e.mods.get(r["roll"], []))
        pre = sum(r["dice_faces"]) + named
        tags = []
        for t, m in zip(r["damage_types"] or [], r["damage_mults"] or []):
            if m is not None and abs(m - 1.0) > 1e-6:
                tags.append("immune" if m == 0 else "resist" if m < 1 else "vuln")
        resid = 0 if tags else r["total"] - pre    # a multiplier explains the difference
        text += mods + (_signed(resid) if resid else "")
        if not groups:
            text = text.lstrip("+") or "0"
        text += f" = {pre + resid}"
        if tags and pre != r["total"]:
            text += f" → {r['total']} ({'/'.join(dict.fromkeys(tags))})"
        elif tags:
            text += f" ({'/'.join(dict.fromkeys(tags))})"
        types = [t.lower() for t in (r["damage_types"] or []) if t]
        if r["kind"] == "healing":
            text += " healing"
        elif types:
            text += " " + "/".join(dict.fromkeys(types))
        if r["result"] in ("void", "kept", "not kept"):   # E20: an undone hit, a Savage Attacker reroll
            text += f" ({r['result']})"
        return text

    def _hp_text(self, rows: list[dict]) -> str:
        parts = []
        for d in rows:
            s = f"{self.e.name(d['target'])} {d['hp_before']}→{d['hp_after']}"
            if d["temp_absorbed"]:
                s += f" ({d['temp_absorbed']} temp)"
            parts.append(s)
        return " (" + ", ".join(parts) + ")" if parts else ""

    def roll(self, r: dict, *, with_label: bool = True, ctx: str = "") -> str:
        k, e = r["kind"], self.e
        lab = r["label"]
        if ctx and lab == ctx:
            with_label = False
        if k == "attack":
            tn = f" vs AC {r['target_number']}" if r["target_number"] else ""
            res = self._outcome(r)
            inner = [self._d20_text(r) + tn + (f" → {res}" if res else "")]
            for c in e.children.get(r["roll"], []):
                inner.append(self.roll(c, with_label=c["label"] != lab))
            on = f"on {e.name(r['target'])} " if r["target"] >= 0 else ""
            head = f"{lab} {on}" if with_label else on
            return f"{head}[" + "; ".join(inner) + "]" + self._hp_text(e.hp_by_roll[r["roll"]])
        if k in ("save", "concentration", "check", "death_save"):
            who = e.name(r["roller"])
            what = {"save": f"{r['ability']} save", "concentration": "concentration",
                    "check": f"{r['ability']} check".strip(), "death_save": "death save"}[k]
            tn = f" vs DC {r['target_number']}" if r["target_number"] else ""
            res = self._outcome(r)
            src = f" ({lab})" if with_label and lab and k != "death_save" else ""
            s = f"{who} {what}{src} {self._d20_text(r)}{tn}" + (f" → {res}" if res else "")
            return s + self._children(r) + self._hp_text(e.hp_by_roll[r["roll"]])
        if k in ("damage", "healing"):
            s = (f"{lab} " if with_label and lab else "") + self._damage_text(r)
            return s + self._children(r) + self._hp_text(e.hp_by_roll[r["roll"]])
        if k == "initiative":
            return f"{e.name(r['roller'])} {self._d20_text(r)}"
        # other / choice: the dice and their total
        dice = _dice_text(_dice_groups(r["dice_sides"], r["dice_faces"]))
        s = f"{lab} {dice}" if lab else dice
        if r["total"] != sum(r["dice_faces"]) or len(r["dice_faces"]) > 1:
            s += f" = {r['total']}"
        return s + self._children(r) + self._hp_text(e.hp_by_roll[r["roll"]])

    def _children(self, r: dict) -> str:
        kids = self.e.children.get(r["roll"], [])
        if not kids:
            return ""
        return " [" + "; ".join(self.roll(c, with_label=c["label"] != r["label"]) for c in kids) + "]"

    def effect(self, ef: dict) -> str:
        e, k = self.e, ef["kind"]
        who = e.name(ef["target"])
        if k == "down":
            return f"{who} down"
        if k == "death":
            return f"{who} dies"
        if k == "healing":
            return f"{who} +{ef['amount']} HP"
        if k == "temp_hp":
            return f"{who} {ef['amount']} temp HP"
        if k == "condition_on":
            return f"{who} {ef['name']}"
        if k == "condition_off":
            return f"{who} no longer {ef['name']}"
        if k == "concentration_end":
            return f"{who} loses concentration ({ef['name']})" if ef["name"] else f"{who} loses concentration"
        if k == "teleport":
            return f"{who} teleports {_cell(ef['from'])}→{_cell(ef['to'])}"
        return f"{k} {who}" + (f" {ef['name']}" if ef["name"] else "")

    def segment(self, s: dict, *, nested: bool = False) -> str | None:
        e = self.e
        sid = s["segment"]
        act = s["action"] or ""
        if act.startswith("[Weapon] "):
            act = act[len("[Weapon] "):]
        ctx = s["spell"] or ""          # a weapon's rolls keep their name; a spell's need not
        body = [self.roll(r, ctx=ctx) for r in e.seg_rolls.get(sid, [])]
        loose = e.hp_loose.get(sid, [])
        if loose:
            body.append(self._hp_text(loose).strip()[1:-1])
        body += [self.effect(f) for f in e.effects.get(sid, [])]
        for sub in e.reactions.get(sid, []):
            t = self.segment(sub, nested=True)
            if t:
                body.append(t)
        k = s["kind"]
        if k == "Move":
            path = s["path"] or []
            head = "Move"
            if path:
                head += f" {_cell(path[0])}→{_cell(path[-1])}"
            if s["mode"] and s["mode"] != "walk":
                head += f" ({s['mode']})"
            if self.verbose and s["feet"]:
                head += f" {s['feet']} ft"
            return head + (" [" + "; ".join(body) + "]" if body else "")
        if k == "Free" and not body:
            return None                      # an empty start / end of turn says nothing
        # A weapon attack's rolls carry the weapon's name, so "Attack" / "[Weapon] X" add
        # nothing; a spell names itself once, with its slot and targets.
        weapon = not s["spell"] and (act == "Attack" or act != (s["action"] or ""))
        what = "" if weapon else (s["spell"] or act)
        if s["spell"] and s["slot_level"] and s["slot_level"] > 0:
            what += f" (L{s['slot_level']})"
        tg = ""
        if s["targets"] and s["spell"] and not any(r["kind"] == "attack"
                                                    for r in e.seg_rolls.get(sid, [])):
            tg = " on " + ", ".join(e.name(t) for t in s["targets"])
        label = k if k != "Free" else (s["action"] or "Free")
        if k == "Free":
            what = ""
        if nested or k == "Reaction":
            label = f"{label} by {e.name(s['actor'])}"
        head = f"{label}: {what}{tg}" if what else f"{label}:"
        if not body:
            return head
        return f"{head} — " + "; ".join(body) if what else f"{head} " + "; ".join(body)

    def turn(self, t: dict) -> str:
        e = self.e
        parts = [x for x in (self.segment(s) for s in e.turn_segs.get(t["turn"], [])) if x]
        parts += [self.effect(f) for f in e.loose_effects.get(t["turn"], [])]
        line = f"{e.name(t['actor'])}: " + ("; ".join(parts) if parts else "(nothing)")
        d = e.decisions.get(t["turn"])
        if self.verbose and d:
            why = d["macro_text"] or d["strategy"]
            line += f"   «L{d['level']} {d['archetype']}/{d['rung']}: {why}»"
        if d and d.get("band_options") is not None:     # 6b.1 K5: a generated PC's band draw
            opts = d["band_options"]
            line += ("   «band draw: " + " · ".join(f"{o} {p:.2f}" for o, p in
                                                    zip(opts, d["band_probs"]))
                     + f" → {opts[d['band_pick']]}»")
        if t["driver"] == "human":
            line += "   (human)"
        return line

    def render(self) -> str:
        e = self.e
        x = e.enc
        out = [f"{x.get('encounter_id', '')}  map {x.get('map')}  arm {x.get('arm')}  "
               f"seed {x.get('seed')}  winner {x.get('winner')} ({x.get('reason')}, "
               f"{x.get('rounds')} rounds)"]
        roster = []
        for c in sorted(e.d["creatures"], key=lambda c: c["agent"]):
            what = c["class_text"] or (f"CR {c['cr']}" if c["cr"] else "")
            roster.append(f"  [{c['agent']}] {c['name']} ({c['side']}"
                          + (f", {what}" if what else "") + f", HP {c['max_hp']}, AC {c['ac']})")
        out += roster
        pre = [r for r in e.rolls if r["turn"] < 0 and r["parent"] < 0]
        init = [r for r in pre if r["kind"] == "initiative"]
        if init:
            init.sort(key=lambda r: -r["total"])
            out.append("Initiative: " + ", ".join(self.roll(r) for r in init))
        others = [self.roll(r) for r in pre if r["kind"] != "initiative"]
        others += [self.effect(f) for f in e.loose_effects.get(-1, [])]
        if others:
            out.append("Before the fight: " + "; ".join(others))
        cur = None
        for t in e.turns:
            if t["round"] != cur:
                cur = t["round"]
                out.append(f"── Round {cur + 1}")
            out.append(self.turn(t))
        return "\n".join(out)


# ── JSON ────────────────────────────────────────────────────────────────────

def to_json(enc: Encounter) -> dict:
    e = enc

    def roll(r):
        o = dict(r)
        o["modifiers"] = [{"name": n, "value": v} for n, v in e.mods.get(r["roll"], [])]
        if e.repl.get(r["roll"]):
            o["replacements"] = [{k: v for k, v in x.items() if k != "roll"}
                                 for x in e.repl[r["roll"]]]
        hp = e.hp_by_roll.get(r["roll"])
        if hp:
            o["hp"] = hp
        kids = e.children.get(r["roll"])
        if kids:
            o["rolls"] = [roll(c) for c in kids]
        return o

    def seg(s):
        o = dict(s)
        o["rolls"] = [roll(r) for r in e.seg_rolls.get(s["segment"], [])]
        if e.hp_loose.get(s["segment"]):
            o["hp"] = e.hp_loose[s["segment"]]
        o["effects"] = e.effects.get(s["segment"], [])
        o["reactions"] = [seg(x) for x in e.reactions.get(s["segment"], [])]
        return o

    rounds: dict[int, list] = {}
    for t in e.turns:
        o = dict(t)
        o["actor_name"] = e.name(t["actor"])
        if t["turn"] in e.decisions:
            o["decision"] = e.decisions[t["turn"]]
        o["segments"] = [seg(s) for s in e.turn_segs.get(t["turn"], [])]
        o["effects"] = e.loose_effects.get(t["turn"], [])      # effects in no segment
        rounds.setdefault(t["round"], []).append(o)
    pre = [roll(r) for r in e.rolls if r["turn"] < 0 and r["parent"] < 0]
    return {"encounter": e.enc, "creatures": e.d["creatures"], "before_turns": pre,
            "before_effects": e.loose_effects.get(-1, []),
            "rounds": [{"round": k, "turns": v} for k, v in sorted(rounds.items())]}


# ── CLI ─────────────────────────────────────────────────────────────────────

def list_text(ds) -> str:
    cols = ["encounter_id", "index", "arm", "seed", "winner", "reason", "rounds", "turns"]
    rows = ds["encounters"].to_table(columns=cols).sort_by("index").to_pylist()
    return "\n".join(f"{r['encounter_id']}  arm {r['arm']}  seed {r['seed']}  "
                     f"winner {r['winner']} ({r['reason']}, {r['rounds']} rounds, "
                     f"{r['turns']} turns)" for r in rows)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("batch", help="a batch directory, or a bare name under experiments/")
    ap.add_argument("-e", "--encounter", help="an index or a full encounter_id (default: first)")
    ap.add_argument("--list", action="store_true", help="list the batch's encounters")
    ap.add_argument("--json", action="store_true", help="nested JSON instead of text")
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="name every modifier, give Move feet and the NPC's decision")
    a = ap.parse_args(argv)
    ds = es.open_batches(es.batch_dir_for(a.batch))
    if a.list:
        print(list_text(ds))
        return 0
    eid = resolve_encounter(ds, a.encounter)
    enc = Encounter(load(ds, eid))
    if a.json:
        print(json.dumps(to_json(enc), indent=2, default=str))
    else:
        print(Text(enc, a.verbose).render())
    return 0


if __name__ == "__main__":
    sys.exit(main())
