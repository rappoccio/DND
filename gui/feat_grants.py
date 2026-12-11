"""Feat-granted spells: Fey Touched and Shadow Touched (ADDRESSING_OPEN_ITEMS.md, General
feats D2, step GF1).

Each feat adds two ``Stats.granted_spells`` entries with source ``"feat:<name>"``: its fixed
spell (Misty Step / Invisibility) and one level-1 spell of two schools, chosen in the Feat
dialog. Both cast with the ability the feat raised (INT, WIS or CHA, also chosen there), get
one free cast per Long Rest, and can be cast with a slot. Pure Python over the bound
``Stats``; the engine pays for them like any other grant.
"""

import rpg_battle_map as rpg

# feat -> (fixed spell, schools the chosen level-1 spell may come from)
TOUCHED_FEATS = {
    "Fey Touched":    ("Misty Step",   ("divination", "enchantment")),
    "Shadow Touched": ("Invisibility", ("illusion", "necromancy")),
}

# spells.json entries the pick list never offers: monster-only actions (D2). The "… Bonus"
# variants (a Bonus Action copy of a spell) are dropped by name.
_NOT_PICKABLE = {"YetiChillingGaze", "ZarielHorridTouch"}

# The abilities the feat may raise, as SaveAbility_t ordinals (label, value).
TOUCHED_ABILITY_OPTIONS = [("Intelligence", 3), ("Wisdom", 4), ("Charisma", 5)]
_ABILITIES = {v for _l, v in TOUCHED_ABILITY_OPTIONS}


def feat_source(feat: str) -> str:
    return f"feat:{feat}"


def touched_spell_options(feat: str, spells) -> list:
    """The level-1 spell names ``feat`` may pick from ``spells`` (spells.json dicts), sorted."""
    _fixed, schools = TOUCHED_FEATS[feat]
    return sorted(d["name"] for d in spells
                  if d.get("level") == 1
                  and str(d.get("school", "")).lower() in schools
                  and d["name"] not in _NOT_PICKABLE
                  and not d["name"].endswith(" Bonus"))


def default_ability(stats) -> int:
    """The caster's own ability when it is INT/WIS/CHA, else its best of the three."""
    own = int(getattr(stats, "spellcasting_ability", -1))
    if own in _ABILITIES:
        return own
    scores = {3: stats.intel, 4: stats.wis, 5: stats.cha}
    return max(scores, key=lambda k: (scores[k], k))


def touched_picks(stats) -> dict:
    """{feat: (chosen spell, ability)} read back from the agent's feat grants."""
    out = {}
    for feat, (fixed, _schools) in TOUCHED_FEATS.items():
        src = feat_source(feat)
        for g in stats.granted_spells:
            if g.source == src and g.name != fixed:
                out[feat] = (g.name, int(g.ability))
    return out


def sync_feat_spells(stats, picks: dict) -> None:
    """Rebuild the Touched feats' grants on ``stats`` from the feats it holds now and
    ``picks`` ({feat: (spell, ability)}). A held feat with no pick keeps its fixed spell
    only. Free casts spent are kept for a spell that stays; a dropped feat loses its
    entries; every other source's entries (species, …) are left alone, in order."""
    picks = picks or {}
    old = {(g.source, g.name): int(g.free_used) for g in stats.granted_spells}
    feat_srcs = {feat_source(f) for f in TOUCHED_FEATS}
    grants = [g for g in stats.granted_spells if g.source not in feat_srcs]
    for feat, (fixed, _schools) in TOUCHED_FEATS.items():
        if not stats.has_feat(feat):
            continue
        spell, ability = picks.get(feat, (None, default_ability(stats)))
        ability = int(ability) if int(ability) in _ABILITIES else default_ability(stats)
        src = feat_source(feat)
        for name in (fixed, spell):
            if not name:
                continue
            g = rpg.GrantedSpell()
            g.name, g.source = name, src
            g.unlock_level, g.uses = 1, 1
            g.free_used, g.ability = old.get((src, name), 0), ability
            grants.append(g)
    stats.granted_spells = grants
