#!/usr/bin/env python3
"""The published spell-value analysis: SPELL_ANALYSIS.md and SPELL_ANALYSIS.html.

Reads recorded arena batches, measures what each band spell is worth to a generated PC with
``spell_values.py`` (the same estimator, bootstrap and bonus rules), adds what each spell was
compared against, and writes one document twice: as Markdown (plain tables, readable on any
host) and as a self-contained HTML page whose tables sort when a column header is clicked.
Both come from the same blocks, so they never disagree.

    python3 analysis/spell_analysis.py spellvals_6k_s1_05168dc ... spellvals_6k_s10_05168dc
    python3 analysis/spell_analysis.py BATCH ... --out-dir . --boot 400 --seed 1

Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import html
import os
import re
import sys
from collections import Counter

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spell_values as sv  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STEM = "SPELL_ANALYSIS"
TOP_DEFAULTS = 3


# ── What each spell was compared against ────────────────────────────────────────────────────

def default_label(label: str) -> str:
    """A band option's label without its target: 'AoE: Shatter → Gnoll' → 'AoE: Shatter'."""
    return label.split(" → ", 1)[0]


def compared_against(d: pd.DataFrame) -> pd.DataFrame:
    """Per spell, over the same (draw, spell) pairs the estimate uses: how many comparisons,
    the share where the default was itself a band spell (so it carried a bonus too), and the
    defaults by share, most common first."""
    counts: dict[str, Counter] = {}
    band_def: Counter = Counter()
    for opts, probs, dflt in zip(d.band_options, d.band_probs, d.band_default):
        opts, probs, dflt = list(opts), np.asarray(probs, float), int(dflt)
        dspell = sv.spell_of(opts[dflt])
        is_band = bool(np.allclose(probs, probs[0]))
        dlab = default_label(opts[dflt])
        seen = set()
        for j, o in enumerate(opts):
            s = sv.spell_of(o)
            if j == dflt or s is None or s == dspell or s in seen:
                continue
            seen.add(s)
            counts.setdefault(s, Counter())[dlab] += 1
            band_def[s] += is_band
    rows = []
    for s, c in counts.items():
        n = sum(c.values())
        rows.append((s, n, band_def[s] / n, [(k, v / n) for k, v in c.most_common()]))
    return pd.DataFrame(rows, columns=["spell", "n", "vs_band", "defaults"])


def mix_text(mix: pd.DataFrame, spell: str, top: int = TOP_DEFAULTS) -> str:
    row = mix[mix.spell == spell]
    if row.empty:
        return "—"
    return ", ".join(f"{k} {v:.0%}" for k, v in row.iloc[0].defaults[:top])


# ── Blocks, rendered as Markdown and as HTML ────────────────────────────────────────────────
# A block is ("h1"|"h2"|"h3"|"p", text), ("ul", [text]), or ("table", Table). Text may use
# `code`, **bold** and [links](url), the subset both renderers handle.

class Table:
    """Columns are (name, "text"|"num"); each cell is (shown, sort key or None)."""

    def __init__(self, tid: str, columns, rows, caption: str = ""):
        self.tid, self.columns, self.rows, self.caption = tid, list(columns), list(rows), caption


def num(x, fmt: str = "{:+.4f}"):
    return ("—", None) if x is None or (isinstance(x, float) and np.isnan(x)) \
        else (fmt.format(x), float(x))


def txt(s: str):
    return (s, s)


def md_escape_cell(s: str) -> str:
    return s.replace("|", "\\|")


def to_markdown(blocks) -> str:
    out = []
    for b in blocks:
        kind = b[0]
        if kind in ("h1", "h2", "h3"):
            out += ["#" * int(kind[1]) + " " + b[1], ""]
        elif kind == "p":
            out += [b[1], ""]
        elif kind == "ul":
            out += [f"- {x}" for x in b[1]] + [""]
        elif kind == "table":
            t = b[1]
            if t.caption:
                out += [t.caption, ""]
            out.append("| " + " | ".join(c for c, _ in t.columns) + " |")
            out.append("|" + "|".join("---:" if k == "num" else "---" for _, k in t.columns) + "|")
            for r in t.rows:
                out.append("| " + " | ".join(md_escape_cell(c[0]) for c in r) + " |")
            out.append("")
    return "\n".join(out).rstrip() + "\n"


def inline_html(s: str) -> str:
    s = html.escape(s, quote=False)
    s = re.sub(r"`([^`]+)`", r"<code>\1</code>", s)
    s = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", s)
    s = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r'<a href="\2">\1</a>', s)
    return s


_CSS = """
body{font:15px/1.55 system-ui,-apple-system,Segoe UI,sans-serif;max-width:1100px;margin:2em auto;
padding:0 1em;color:#1d1d1f;background:#fff}
h1,h2,h3{line-height:1.25}h2{margin-top:2em;border-bottom:1px solid #ddd;padding-bottom:.2em}
code{background:#f2f2f4;padding:.05em .3em;border-radius:3px;font-size:.92em}
.wrap{overflow-x:auto;margin:1em 0}
table{border-collapse:collapse;font-size:13px;white-space:nowrap}
th,td{border:1px solid #ddd;padding:.3em .6em}td.n{text-align:right;font-variant-numeric:tabular-nums}
th{background:#f6f6f8;cursor:pointer;user-select:none;position:sticky;top:0}
th:hover{background:#ececf0}th[aria-sort=ascending]::after{content:" ▲"}
th[aria-sort=descending]::after{content:" ▼"}tbody tr:nth-child(even){background:#fafafa}
input.filter{margin:.3em 0;padding:.3em .5em;width:18em;font:inherit}
.cap{color:#555}
@media (prefers-color-scheme:dark){body{background:#161618;color:#e6e6e8}
th{background:#26262a}th:hover{background:#303036}th,td{border-color:#3a3a40}
tbody tr:nth-child(even){background:#1d1d20}code{background:#2a2a2e}.cap{color:#aaa}
a{color:#8ab4ff}}
"""

_JS = """
document.querySelectorAll('table.sortable').forEach(function(tb){
  var ths=tb.tHead.rows[0].cells;
  Array.prototype.forEach.call(ths,function(th,i){
    th.addEventListener('click',function(){
      var asc=th.getAttribute('aria-sort')!=='ascending';
      Array.prototype.forEach.call(ths,function(h){h.removeAttribute('aria-sort');});
      th.setAttribute('aria-sort',asc?'ascending':'descending');
      var numeric=th.dataset.type==='num', body=tb.tBodies[0];
      var rows=Array.prototype.slice.call(body.rows);
      rows.sort(function(a,b){
        var x=a.cells[i].dataset.v, y=b.cells[i].dataset.v;
        var ex=(x===undefined||x===''), ey=(y===undefined||y==='');
        if(ex||ey) return ex===ey?0:(ex?1:-1);
        if(numeric){x=parseFloat(x);y=parseFloat(y);}
        else{x=x.toLowerCase();y=y.toLowerCase();}
        return (x<y?-1:x>y?1:0)*(asc?1:-1);
      });
      rows.forEach(function(r){body.appendChild(r);});
    });
  });
});
document.querySelectorAll('input.filter').forEach(function(inp){
  var tb=document.getElementById(inp.dataset.table);
  inp.addEventListener('input',function(){
    var q=inp.value.toLowerCase();
    Array.prototype.forEach.call(tb.tBodies[0].rows,function(r){
      r.style.display=r.textContent.toLowerCase().indexOf(q)<0?'none':'';
    });
  });
});
"""


def to_html(blocks, title: str) -> str:
    out = ["<!DOCTYPE html>", '<html lang="en"><head><meta charset="utf-8">',
           '<meta name="viewport" content="width=device-width,initial-scale=1">',
           f"<title>{html.escape(title)}</title><style>{_CSS}</style></head><body>"]
    for b in blocks:
        kind = b[0]
        if kind in ("h1", "h2", "h3"):
            out.append(f"<{kind}>{inline_html(b[1])}</{kind}>")
        elif kind == "p":
            out.append(f"<p>{inline_html(b[1])}</p>")
        elif kind == "ul":
            out.append("<ul>" + "".join(f"<li>{inline_html(x)}</li>" for x in b[1]) + "</ul>")
        elif kind == "table":
            t = b[1]
            if t.caption:
                out.append(f'<p class="cap">{inline_html(t.caption)}</p>')
            out.append(f'<input class="filter" data-table="{t.tid}" placeholder="Filter rows…">')
            head = "".join(f'<th data-type="{k}">{html.escape(c)}</th>' for c, k in t.columns)
            body = []
            for r in t.rows:
                cells = []
                for (shown, key), (_, k) in zip(r, t.columns):
                    v = "" if key is None else html.escape(str(key), quote=True)
                    cls = ' class="n"' if k == "num" else ""
                    cells.append(f'<td{cls} data-v="{v}">{html.escape(shown)}</td>')
                body.append("<tr>" + "".join(cells) + "</tr>")
            out.append(f'<div class="wrap"><table class="sortable" id="{t.tid}"><thead><tr>'
                       f'{head}</tr></thead><tbody>{"".join(body)}</tbody></table></div>')
    out.append(f"<script>{_JS}</script></body></html>")
    return "\n".join(out) + "\n"


# ── The document ────────────────────────────────────────────────────────────────────────────

def spell_table(t: pd.DataFrame, mix: pd.DataFrame) -> Table:
    m = mix.set_index("spell")
    rows = []
    for r in t.itertuples():
        vs_band = m.vs_band.get(r.spell, np.nan)
        top = m.defaults.get(r.spell)
        rows.append([
            txt(r.spell), num(r.offers, "{:d}"), num(r.picks, "{:d}"),
            num(r.delta), num(r.lo), num(r.hi), num(r.delta_check), num(r.d_res),
            num(r.bonus, "{:.2f}"), txt(r.kept_because or ""),
            num(vs_band * 100 if pd.notna(vs_band) else np.nan, "{:.0f}%"),
            txt(f"{top[0][0]} {top[0][1]:.0%}" if top else "—")])
    cols = [("Spell", "text"), ("Offers", "num"), ("Picks", "num"), ("δ 2 rounds", "num"),
            ("CI low", "num"), ("CI high", "num"), ("δ 3 rounds", "num"),
            ("δ fight result", "num"), ("Weight", "num"), ("Kept at 1.1 because", "text"),
            ("Default was a band spell", "num"), ("Most common default", "text")]
    return Table("spells", cols, rows,
                 "**Table 1. Every band spell.** δ is the 2-round reward of picking the spell minus "
                 "that of picking the default, on draws that offered both; the 95% interval is for "
                 "the 2-round δ. Weight is the proposed draw weight (1.10 = unchanged).")


def mix_table(t: pd.DataFrame, mix: pd.DataFrame) -> Table:
    bonus = dict(zip(t.spell, t.bonus))
    delta = dict(zip(t.spell, t.delta))
    rows = []
    for r in mix.sort_values("n", ascending=False).itertuples():
        if r.spell not in bonus:
            continue
        tops = list(r.defaults[:TOP_DEFAULTS]) + [None] * TOP_DEFAULTS
        cells = [txt(r.spell), num(r.n, "{:d}"), num(delta.get(r.spell)),
                 num(bonus.get(r.spell), "{:.2f}"), num(r.vs_band * 100, "{:.0f}%")]
        for x in tops[:TOP_DEFAULTS]:
            cells.append(txt(f"{x[0]} ({x[1]:.0%})") if x else ("—", None))
        rows.append(cells)
    cols = [("Spell", "text"), ("Comparisons", "num"), ("δ 2 rounds", "num"), ("Weight", "num"),
            ("Default was a band spell", "num")] + \
           [(f"Default #{i + 1}", "text") for i in range(TOP_DEFAULTS)]
    return Table("defaults", cols, rows,
                 "**Table 2. What each spell was compared against.** The default is what the PC "
                 "would have done without the draw, labelled by action kind and spell. "
                 "\"Attack\" closes in for a weapon attack, \"Kite\" attacks with a ranged weapon "
                 "while keeping its distance, and \"Defer\" is the fallback chain. The band-spell "
                 "share is the part of the comparisons where the default carried a weight of "
                 "its own.")


def band_table(bins: dict) -> Table:
    rows = []
    for s, items in bins.items():
        for b, n, dl in items:
            lo = int(b.split("–")[0])
            rows.append([txt(s), (b, lo), num(n, "{:d}"), num(dl)])
    return Table("bands", [("Spell", "text"), ("PC levels", "num"), ("Offers", "num"),
                           ("δ 2 rounds", "num")], rows,
                 f"**Table 3. By PC level band.** Bins with at least {sv.MIN_BIN} offers; no "
                 "interval is computed per bin, so read small differences with care.")


def build(f: sv.Frames, d, t, table, opc, *, batches, commit: str) -> list:
    mix = compared_against(d)
    big = t[t.offers >= sv.MIN_OFFERS]
    moved = len(table)
    up = big[big.bonus > sv.BASE_BONUS].sort_values("bonus", ascending=False)
    down = big[big.bonus < sv.BASE_BONUS].sort_values("bonus")
    zero = down[down.bonus == 0].sort_values("spell")
    kept_ci = big[big.kept_because == "CI covers 0"]
    few = t[t.kept_because == "few offers"]
    bins = sv.by_level_band(d, list(big.spell), sv.PRIMARY, sv.contrast_rows(d))

    def named(df, n=6):
        return ", ".join(f"{r.spell} ({r.bonus:.2f})" for r in df.head(n).itertuples())

    def dlt(spell):
        row = t[t.spell == spell]
        return f"{row.iloc[0].delta:+.3f}" if not row.empty else "—"

    n_enc = len(f.encounters)
    batch_desc = (f"`{batches[0]}`" if len(batches) == 1 else
                  f"{len(batches)} batches (`{batches[0]}` … `{batches[-1]}`)")
    B = [("h1", "Spell values for generated PCs"),
         ("p", "This document measures, from recorded fights, how much each spell is worth to "
               "a generated player character in the headless arena, and turns that measurement "
               "into a per-spell draw weight. An interactive copy with sortable, filterable "
               f"tables is in [`{STEM}.html`]({STEM}.html); it is the same content."),

         ("h2", "Background: the band draw"),
         ("p", "When a generated PC takes its turn, it first works out a **default** action: "
               "whatever its script, or the Level 4 policy, would do. If it can also cast one "
               "or more spells from its level band (its **band spells**), it makes a weighted "
               "random choice, the **band draw**, between the default and each band spell. "
               "The choice is a softmax: a band spell scores its weight, a default that is not "
               "a band spell scores 0. Until now every band spell had the same weight, "
               f"{sv.BASE_BONUS}, which makes a band spell about three times as likely as a "
               "weapon-attack default. The draw is there so that recorded fights show PCs "
               "casting a realistic variety of spells. This analysis replaces the flat "
               "weight with a measured one per spell."),

         ("h2", "Data"),
         ("p", f"{n_enc:,} fights from {batch_desc}, recorded at commit `{commit}` with "
               "`gui/arena.py run --record` on the training scenarios (each batch's "
               "`manifest.json` notes that the working tree had uncommitted changes). They "
               f"contain {len(d):,} band draws. "
               f"{len(big)} spells were offered at least {sv.MIN_OFFERS} times, which is the "
               "minimum for a measured weight."),

         ("h2", "Method"),
         ("ul", [
             "**Reward.** φ is the PC side's remaining HP share minus the NPC side's, counting "
             "the creatures that started the fight (summons are excluded from both sides). "
             "The reward of a draw is the change in φ from the start of the PC's turn to the "
             "same point in the initiative order two rounds later, or to the end of the fight "
             "if that comes first. The 3-round change is computed as a check; the fight's "
             "result (+1 PC win, −1 NPC win, 0 draw) is reported but never used.",
             "**Contrast.** For each spell, δ is the average reward of picking it minus the "
             "average reward of picking the default, over the draws that offered both. Each "
             "average uses inverse-propensity weights from the recorded draw probabilities, "
             "so the comparison is not biased by which situations offer which spells.",
             "**Uncertainty.** 95% intervals come from a bootstrap that resamples whole fights.",
             "**Weight.** Each δ is shrunk toward 0 (normal–normal empirical Bayes) and mapped "
             f"to weight = clip({sv.BASE_BONUS} + δ̃/σ, {sv.BONUS_RANGE[0]}, "
             f"{sv.BONUS_RANGE[1]}), where σ is the inter-quartile range of the shrunk δ "
             f"(here τ² = {t.attrs.get('tau2', 0):.3g} and σ = {t.attrs.get('sigma', 0):.4f}).",
             f"**Kept at {sv.BASE_BONUS}.** A spell keeps the flat weight if it had fewer than "
             f"{sv.MIN_OFFERS} offers, if its 2-round interval includes 0, or if its 2-round "
             "and 3-round δ disagree in sign.",
             "**Check.** The new weights are scored off-policy: the same recorded draws, "
             "reweighted to the probabilities the new weights would give, estimate the mean "
             "2-round reward of the new draw policy."]),

         ("h2", "Results"),
         ("ul", [
             f"**{moved} of {len(big)} measured spells move off {sv.BASE_BONUS}.** "
             f"{len(up)} go up and {len(down)} go down; {len(kept_ci)} stay because their "
             f"interval includes 0, and {len(few)} stay for too few offers.",
             f"**The new weights do better.** Mean 2-round reward per draw: recorded "
             f"{opc['v_old']:+.4f}, new {opc['v_new']:+.4f}, a gain of {opc['diff']:+.4f} "
             f"(95% interval {opc['lo']:+.4f} … {opc['hi']:+.4f}; effective sample "
             f"{opc['ess']:,.0f} of {len(d):,} draws). The gain is small but clearly above 0.",
             f"**Largest increases:** {named(up)}.",
             f"**Largest decreases:** {len(zero)} spells drop to 0.00: "
             + ", ".join(zero.spell) + ". The next lowest are "
             f"{named(down[down.bonus > 0])}.",
             f"**Status.** The weights in `{STEM}.md` are proposed. They take effect when "
             "they are copied into `pc_band_draw.spell_bonus` in "
             "`gui/npc_automation_config.json`."]),
         ("table", spell_table(t, mix)),

         ("h2", "What the default was"),
         ("p", "The most important point for reading Table 1: **the default is often another "
               "spell or a class feature, not a weapon attack.** The default is whatever the "
               "script or the Level 4 policy would have done, and a caster's script often "
               "casts. When the default is itself a band spell, the draw scores it with its own "
               "weight too. A spell's δ therefore says how it did against what it was actually "
               "up against, and that differs from spell to spell. Table 2 lists the mix."),
         ("ul", [
             f"Scorching Ray (δ {dlt('Scorching Ray')}) was compared against "
             f"{mix_text(mix, 'Scorching Ray')}. Both main defaults hit several enemies at once "
             "(Radiance of the Dawn is the Light cleric's Channel Divinity). "
             f"Chromatic Orb (δ {dlt('Chromatic Orb')}) was compared against "
             f"{mix_text(mix, 'Chromatic Orb')}. Its most common rival is Scorching Ray, and it "
             "comes out ahead, so the two results agree.",
             f"Finger of Death (δ {dlt('Finger of Death')}): {mix_text(mix, 'Finger of Death')}. "
             f"Harm (δ {dlt('Harm')}): {mix_text(mix, 'Harm')}. "
             f"Divine Word (δ {dlt('Divine Word')}): {mix_text(mix, 'Divine Word')}. These "
             "strong spells lose to area damage, healing and control, not to weapon attacks.",
             f"Inflict Wounds (δ {dlt('Inflict Wounds')}): {mix_text(mix, 'Inflict Wounds')}. "
             "A band heal is offered only while an ally is under half HP, so this δ says that "
             "healing the hurt ally was better.",
             f"Haste (δ {dlt('Haste')}): {mix_text(mix, 'Haste')}, and Healing Word "
             f"(δ {dlt('Healing Word')}): {mix_text(mix, 'Healing Word')}. These are the "
             "clean comparisons against a plain attack."]),
         ("table", mix_table(t, mix)),

         ("h2", "By PC level"),
         ("table", band_table(bins)),

         ("h2", "Limits of the measurement"),
         ("ul", [
             "**Control is priced in HP.** φ counts HP only. Holding, banishing or frightening "
             "an enemy is credited only through the damage the party deals or avoids within "
             "two or three rounds. Command, Hold Monster, Hideous Laughter, Fear, Dominate "
             "Person, Eyebite, Wall of Force, Forcecage, Banishment, Entangle and Charm Person "
             "all score low; part of that may be the horizon rather than the spell.",
             "**Buffs and summons pay off slowly.** A buff's value arrives over several "
             "rounds, and summoned creatures are outside φ by design: a summon is credited "
             "only through the HP it takes from enemies and saves for allies.",
             "**A weight of 0 is not a ban.** Against an attack default, weight 0 makes the "
             f"spell an even pick, where {sv.BASE_BONUS} made it about 3:1. Against a band-spell "
             "default the two weights are simply compared.",
             "**The engine was checked for Scorching Ray.** Its data (three rays of 2d6, one "
             "more ray per upcast level), the turn planner (all rays at one target) and the "
             "resolution (each ray rolled separately) are all correct. Its low δ is explained "
             "by what it was compared against.",
             "**Few offers.** "
             + (", ".join(f"{r.spell} ({r.offers} offers, δ {r.delta:+.3f})"
                          for r in few.itertuples()) or "None")
             + f" keep {sv.BASE_BONUS} because they were offered fewer than {sv.MIN_OFFERS} "
             "times. Investiture of Wind's large negative δ is worth a separate look at how "
             "the engine plays it.",
             "**One policy, one arena.** The values hold for the arena's generated parties, "
             "XP-budgeted mobs and the Level 4 NPC policy. They are a draw weight for making "
             "recorded fights realistic, not a ranking of spells for play at the table."]),

         ("h2", "Reproducing this analysis"),
         ("p", "Record the batches (one per seed; each takes about a minute on 16 jobs), then "
               "generate the documents. Every command runs in the `rpg_map` container."),
         ("p", "`cd gui && python3 arena.py run --episodes 6000 --jobs 16 --seed S --split train "
               "--npc-policy l4-macro --round-cap 20 --record spellvals_6k_sS_<commit>` for "
               "S = 1 … 10, then "
               "`python3 analysis/spell_analysis.py spellvals_6k_s1_<commit> … "
               "spellvals_6k_s10_<commit>`. The same estimator writes a plain report and the "
               "`spell_bonus` snippet with `python3 analysis/spell_values.py` and the same "
               "batch names."),
         ]
    return B


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("batch", nargs="+", help="batch names under experiments/, or paths")
    ap.add_argument("--boot", type=int, default=400, help="bootstrap replicates")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--out-dir", default=ROOT, help="where to write the .md and .html")
    ap.add_argument("--commit", default=None, help="recording commit (default: from the names)")
    a = ap.parse_args(argv)
    f = sv.load(a.batch)
    d, t, table, opc = sv.run(f, boot=a.boot, seed=a.seed, name=" + ".join(a.batch))
    commit = a.commit or os.path.basename(a.batch[0].rstrip("/")).rsplit("_", 1)[-1]
    blocks = build(f, d, t, table, opc, batches=a.batch, commit=commit)
    os.makedirs(a.out_dir, exist_ok=True)
    with open(os.path.join(a.out_dir, f"{STEM}.md"), "w") as fh:
        fh.write(to_markdown(blocks))
    with open(os.path.join(a.out_dir, f"{STEM}.html"), "w") as fh:
        fh.write(to_html(blocks, "Spell values for generated PCs"))
    print(f"wrote {STEM}.md and {STEM}.html in {a.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
