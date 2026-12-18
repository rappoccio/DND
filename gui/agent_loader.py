"""
Shared agent loading utilities for main.py and replay.py

Provides functions to load agent configurations, stats, weapons, etc. from JSON
without code duplication between the main GUI and the combat replay system.
"""

import os
import sys
import json

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

try:
    import rpg_battle_map as rpg
except ImportError:
    print("ERROR: rpg_battle_map module not found. Run cmake to build it first.")
    sys.exit(1)

from helpers import _dict_to_weapon, _dict_to_armor, _weapons_from_list


def dict_to_stats(stats_dict):
    """Convert a dictionary to rpg.Stats object."""
    stats = rpg.Stats()
    stats.str = int(stats_dict.get("str", 10))
    stats.dex = int(stats_dict.get("dex", 10))
    stats.con = int(stats_dict.get("con", 10))
    stats.intel = int(stats_dict.get("intel", 10))
    stats.wis = int(stats_dict.get("wis", 10))
    stats.cha = int(stats_dict.get("cha", 10))
    stats.hp_max = int(stats_dict.get("hp_max", 10))
    stats.hp_cur = int(stats_dict.get("hp_cur", stats.hp_max))
    stats.base_ac = int(stats_dict.get("ac", 10))
    stats.speed_walk = int(stats_dict.get("speed_walk", 30))
    stats.speed_fly = int(stats_dict.get("speed_fly", 0))
    stats.speed_swim = int(stats_dict.get("speed_swim", 0))
    stats.speed_burrow = int(stats_dict.get("speed_burrow", 0))
    stats.prof_bonus = int(stats_dict.get("prof_bonus", 2))
    stats.num_attacks = int(stats_dict.get("num_attacks", 1))
    # NPC segmented multiattack recipe: assign whole list (pybind copies on read).
    stats.multiattack = [(int(a), int(b)) for a, b in stats_dict.get("multiattack", [])]
    stats.weapon_mastery = int(stats_dict.get("weapon_mastery", 0))
    stats.is_npc = bool(stats_dict.get("is_npc", False))
    stats.is_undead = bool(stats_dict.get("is_undead", False))
    stats.is_fiend = bool(stats_dict.get("is_fiend", False))
    # Remaining Magic Circle / Hallow creature types (guarded so an older compiled module still loads).
    for _ct in ("is_celestial", "is_elemental", "is_fey", "is_aberration"):
        if hasattr(stats, _ct):
            setattr(stats, _ct, bool(stats_dict.get(_ct, False)))
    stats.is_vampire = bool(stats_dict.get("is_vampire", False))
    stats.is_construct = bool(stats_dict.get("is_construct", False))
    stats.is_humanoid = bool(stats_dict.get("is_humanoid", True))
    stats.magic_resistance = bool(stats_dict.get("magic_resistance", False))
    stats.pack_tactics = bool(stats_dict.get("pack_tactics", False))
    stats.death_burst_spell = str(stats_dict.get("death_burst_spell", ""))
    stats.regeneration_amount = int(stats_dict.get("regeneration_amount", 0))
    # Assign a whole list (pybind returns a copy on read, so in-place append wouldn't stick).
    stats.regen_interrupt_damage_types = [int(t) for t in stats_dict.get("regen_interrupt_damage_types", [])]
    # Stat-block Condition Immunities (canonical names); the engine refuses to apply these.
    stats.condition_immunities = [str(c) for c in stats_dict.get("condition_immunities", [])]
    stats.has_cunning_action = bool(stats_dict.get("has_cunning_action", False))
    stats.has_sentinel = bool(stats_dict.get("has_sentinel", False))
    stats.has_branches_of_the_tree = bool(stats_dict.get("has_branches_of_the_tree", False))
    stats.reads_any_scroll = bool(stats_dict.get("reads_any_scroll", False))
    stats.save_prof_str = bool(stats_dict.get("save_prof_str", False))
    stats.save_prof_dex = bool(stats_dict.get("save_prof_dex", False))
    stats.save_prof_con = bool(stats_dict.get("save_prof_con", False))
    stats.save_prof_intel = bool(stats_dict.get("save_prof_intel", False))
    stats.save_prof_wis = bool(stats_dict.get("save_prof_wis", False))
    stats.save_prof_cha = bool(stats_dict.get("save_prof_cha", False))
    stats.save_advantage_mask = int(stats_dict.get("save_advantage_mask", 0))
    stats.blessed = bool(stats_dict.get("blessed", False))
    stats.baned = bool(stats_dict.get("baned", False))
    stats.synaptic_static = bool(stats_dict.get("synaptic_static", False))
    stats.hasted = bool(stats_dict.get("hasted", False))
    stats.haste_speed_bonus = int(stats_dict.get("haste_speed_bonus", 0))
    stats.haste_action_available = bool(stats_dict.get("haste_action_available", False))
    stats.aid_hp_bonus = int(stats_dict.get("aid_hp_bonus", 0))
    # Tier 1 spell buffs / debuffs (SPELL_IMPLEMENTATION_PLAN.md) — round-trip so a saved
    # mid-combat buff/debuff is not silently dropped on reload.
    stats.longstrider_bonus = int(stats_dict.get("longstrider_bonus", 0))
    stats.expeditious_retreat = bool(stats_dict.get("expeditious_retreat", False))
    stats.attackers_disadvantage = bool(stats_dict.get("attackers_disadvantage", False))
    stats.blade_warded = bool(stats_dict.get("blade_warded", False))
    stats.has_foresight = bool(stats_dict.get("has_foresight", False))
    stats.barkskin_ac_bonus = int(stats_dict.get("barkskin_ac_bonus", 0))
    stats.enfeebled = bool(stats_dict.get("enfeebled", False))
    stats.size_damage_dice = int(stats_dict.get("size_damage_dice", 0))
    stats.immune_charm = bool(stats_dict.get("immune_charm", False))
    stats.mind_blank_psychic_saved = float(stats_dict.get("mind_blank_psychic_saved", 1.0))
    stats.regenerate_saved = int(stats_dict.get("regenerate_saved", -1))
    # T7.4 Investitures (restore values + Investiture of Wind's ranged Disadvantage).
    stats.investiture_fire_saved = float(stats_dict.get("investiture_fire_saved", -1.0))
    stats.investiture_cold_saved = float(stats_dict.get("investiture_cold_saved", -1.0))
    stats.investiture_fly_saved = int(stats_dict.get("investiture_fly_saved", -1))
    stats.ranged_attackers_disadvantage = bool(stats_dict.get("ranged_attackers_disadvantage", False))
    stats.divine_intervention_lock = int(stats_dict.get("divine_intervention_lock", 0))
    stats.sleight_of_hand_prof = bool(stats_dict.get("sleight_of_hand_prof", False))
    stats.sleight_of_hand_expertise = bool(stats_dict.get("sleight_of_hand_expertise", False))
    stats.athletics_prof = bool(stats_dict.get("athletics_prof", False))
    stats.athletics_expertise = bool(stats_dict.get("athletics_expertise", False))
    stats.initiative_bonus = int(stats_dict.get("initiative_bonus", 0))
    stats.attack_bonus       = int(stats_dict.get("attack_bonus", 0))
    stats.spell_attack_bonus = int(stats_dict.get("spell_attack_bonus", 0))
    stats.spell_dc_bonus     = int(stats_dict.get("spell_dc_bonus", 0))
    if "spellcasting_ability" in stats_dict:
        ability_val = stats_dict["spellcasting_ability"]
        if isinstance(ability_val, str):
            ability_map = {"str": 0, "dex": 1, "con": 2, "intel": 3, "wis": 4, "cha": 5}
            stats.spellcasting_ability = ability_map.get(ability_val, 5)
        else:
            stats.spellcasting_ability = int(ability_val) if ability_val else 5
    stats.temp_hp = int(stats_dict.get("temp_hp", 0))
    stats.available_hit_points = int(stats_dict.get("available_hit_points", 0))
    # Feats: set the list directly (do NOT call add_feat on load — hp_max/luck_points are
    # already persisted with the feat bonuses folded in).
    stats.feats = list(stats_dict.get("feats", []))
    # Spell Thief (Arcane Trickster L17): spells this caster currently can't recast (cleared on a
    # long rest). Persisted so an in-progress steal survives save/reload.
    stats.stolen_spell_names = list(stats_dict.get("stolen_spell_names", []))
    stats.elemental_adept_types = [int(t) for t in stats_dict.get("elemental_adept_types", [])]
    # Boon of Irresistible Offense: which ability the boon boosted (0=STR, 1=DEX) for Overwhelming Strike.
    stats.irresistible_offense_ability = int(stats_dict.get("irresistible_offense_ability", 0))
    # Sorcerer Metamagic: learned options (list of MetamagicOption enum values).
    stats.metamagic_options = [rpg.MetamagicOption(int(v)) for v in stats_dict.get("metamagic_options", [])]
    # Arcane Archer: known Arcane Shot options (list of ArcaneShotOption enum values).
    stats.arcane_shot_options = [rpg.ArcaneShotOption(int(v)) for v in stats_dict.get("arcane_shot_options", [])]
    # Sorcerer subclass feature state (round-trip so flags survive save/reload)
    stats.draconic_hp_applied = bool(stats_dict.get("draconic_hp_applied", False))
    stats.draconic_affinity_type = int(stats_dict.get("draconic_affinity_type", -1))
    stats.draconic_affinity_used_this_turn = bool(stats_dict.get("draconic_affinity_used_this_turn", False))
    stats.draconic_affinity_resist_turns = int(stats_dict.get("draconic_affinity_resist_turns", 0))
    stats.dragon_wings_active = bool(stats_dict.get("dragon_wings_active", False))
    stats.trance_of_order_turns = int(stats_dict.get("trance_of_order_turns", 0))
    stats.bastion_ward = int(stats_dict.get("bastion_ward", 0))
    stats.revelation_in_flesh_turns = int(stats_dict.get("revelation_in_flesh_turns", 0))
    stats.revelation_prior_fly = int(stats_dict.get("revelation_prior_fly", 0))
    stats.revelation_prior_swim = int(stats_dict.get("revelation_prior_swim", 0))
    stats.revelation_prior_truesight = int(stats_dict.get("revelation_prior_truesight", 0))
    stats.luck_points = int(stats_dict.get("luck_points", 0))
    stats.luck_points_max = int(stats_dict.get("luck_points_max", 0))
    stats.boon_of_fate_used = bool(stats_dict.get("boon_of_fate_used", False))
    stats.guarded_mind_used = bool(stats_dict.get("guarded_mind_used", False))
    # Species: NOT set_species — speed/resistance are already saved with the species' traits
    # folded in, like the feats above. restore_species re-derives Darkvision (not in the saved
    # dict) and rebuilds species_applied; a save that carries the record then overrides it.
    # The option goes in too: it decides Drow Darkvision and the Draconic/Fiendish resistance.
    stats.restore_species(str(stats_dict.get("species", "")), str(stats_dict.get("species_option", "")))
    applied = stats_dict.get("species_applied")
    if isinstance(applied, dict) and stats.species:
        a = rpg.SpeciesApplied()
        for key in ("speed_from", "speed_to", "darkvision_from", "darkvision_to",
                    "magic_resist_mask", "save_advantage_bits", "hp_bonus"):
            setattr(a, key, int(applied.get(key, getattr(a, key))))
        a.perception_prof = bool(applied.get("perception_prof", a.perception_prof))
        # MORE_SPECIES_PLAN.md MS1: a save from before these keys keeps what restore_species
        # derived from the folded-in is_fey and speed_fly.
        derived = stats.species_applied
        a.fey = bool(applied.get("fey", derived.fey))
        a.fly_from = int(applied.get("fly_from", derived.fly_from))
        a.fly_to = int(applied.get("fly_to", derived.fly_to))
        stats.species_applied = a
    stats.condition_save_adv = [str(c) for c in stats_dict.get("condition_save_adv", [])]
    # Sub-choices (D2); a save from before SP1 carries none and gets the species' defaults.
    stats.species_size = str(stats_dict.get("species_size", ""))
    stats.species_spell_ability = int(stats_dict.get("species_spell_ability", 3))
    stats.normalize_species_choices(str(stats_dict.get("species_option", "")))
    # Granted spells (D3): rebuild the species' entries now the spell ability is loaded, then
    # put back the saved free casts spent and keep any other source's saved entries.
    stats.sync_species_spells()
    saved_grants = [g for g in stats_dict.get("granted_spells", []) if isinstance(g, dict)]
    used = {str(g.get("name", "")): int(g.get("free_used", 0))
            for g in saved_grants if g.get("source") == "species"}
    grants = list(stats.granted_spells)
    for g in grants:
        if g.source == "species" and g.name in used:
            g.free_used = used[g.name]
    for d in saved_grants:
        if d.get("source") == "species":
            continue
        g = rpg.GrantedSpell()
        g.name, g.source = str(d.get("name", "")), str(d.get("source", ""))
        g.unlock_level, g.uses = int(d.get("unlock_level", 1)), int(d.get("uses", 0))
        g.free_used, g.ability = int(d.get("free_used", 0)), int(d.get("ability", -1))
        g.unlock_class = int(d.get("unlock_class", -1))    # T7.6 Mystic Arcanum: Warlock level
        grants.append(g)
    stats.granted_spells = grants
    stats.vampiric_bite_used = int(stats_dict.get("vampiric_bite_used", 0))
    # SP4: Skillful pick, Orc pools, Heroic Inspiration (absent in older saves → defaults)
    stats.set_species_skill(str(stats_dict.get("species_skill", "")))
    stats.adrenaline_rush_used = int(stats_dict.get("adrenaline_rush_used", 0))
    stats.relentless_endurance_used = bool(stats_dict.get("relentless_endurance_used", False))
    stats.heroic_inspiration = bool(stats_dict.get("heroic_inspiration", False))
    # SP5: Dragonborn Breath Weapon uses, Draconic Flight (absent in older saves → defaults)
    stats.breath_weapon_used = int(stats_dict.get("breath_weapon_used", 0))
    stats.draconic_flight_used = bool(stats_dict.get("draconic_flight_used", False))
    stats.draconic_flight_rounds = int(stats_dict.get("draconic_flight_rounds", 0))
    stats.draconic_flight_fly_from = int(stats_dict.get("draconic_flight_fly_from", 0))
    # SP6: Goliath Giant Ancestry uses, Large Form (absent in older saves → defaults)
    stats.giant_ancestry_used = int(stats_dict.get("giant_ancestry_used", 0))
    stats.large_form_used = bool(stats_dict.get("large_form_used", False))
    stats.large_form_rounds = int(stats_dict.get("large_form_rounds", 0))
    stats.large_form_speed_added = int(stats_dict.get("large_form_speed_added", 0))
    stats.past_life_used = int(stats_dict.get("past_life_used", 0))   # MS3: Reborn
    stats.howl_used = int(stats_dict.get("howl_used", 0))             # MS4: Lupin
    # MS5: Aasimar Healing Hands and Celestial Revelation
    stats.healing_hands_used = bool(stats_dict.get("healing_hands_used", False))
    stats.celestial_revelation_used = bool(stats_dict.get("celestial_revelation_used", False))
    stats.celestial_revelation_rounds = int(stats_dict.get("celestial_revelation_rounds", 0))
    stats.celestial_revelation_form = int(stats_dict.get("celestial_revelation_form", 0))
    stats.celestial_revelation_fly_from = int(stats_dict.get("celestial_revelation_fly_from", 0))
    stats.vampiric_strengthen_bonus = int(stats_dict.get("vampiric_strengthen_bonus", 0))
    stats.vampiric_strengthen_turns = int(stats_dict.get("vampiric_strengthen_turns", 0))
    # Barbarian L20 Primal Champion and L11 Relentless Rage
    stats.primal_champion_applied = bool(stats_dict.get("primal_champion_applied", False))
    stats.relentless_rage_dc = int(stats_dict.get("relentless_rage_dc", 10))

    # Legendary Actions & Resistance (from bestiary meta.legendary)
    legendary_data = stats_dict.get("legendary", {})
    if isinstance(legendary_data, dict):
        is_in_lair = legendary_data.get("has_lair", False)
        # Use lair values if in_lair and they exist; otherwise use base values
        stat_max = legendary_data.get("actions_in_lair") if is_in_lair else legendary_data.get("actions")
        stats.legendary_actions_max = int(stat_max) if stat_max is not None else 0
        # Start the encounter with a full round of legendary actions (they refill at the creature's
        # own turn start in C++ beginTurn, but should be available before its first turn too).
        stats.legendary_actions_current = stats.legendary_actions_max
        res_max = legendary_data.get("resistance_in_lair") if is_in_lair else legendary_data.get("resistance")
        stats.legendary_resistance_max = int(res_max) if res_max is not None else 0
        stats.legendary_resistance_current = stats.legendary_resistance_max  # reset to max on load
        stats.is_in_lair = bool(is_in_lair)
        stats.has_legendary_actions = stats.legendary_actions_max > 0
        # Legendary action names from the legendary block
        stats.legendary_action_names = list(legendary_data.get("action_names", []))
        # Per-action cost (absent = 1) and the spell an action casts (e.g. Zariel's Teleport).
        stats.legendary_action_costs = {str(k): int(v) for k, v in
                                        (legendary_data.get("action_costs") or {}).items()}
        stats.legendary_action_spells = {str(k): str(v) for k, v in
                                         (legendary_data.get("action_spells") or {}).items()}
        stats.lair_action_names = [str(n) for n in (legendary_data.get("lair_actions") or [])]
    else:
        # Also check for legendary_action_names at top level (for saved agents)
        stats.legendary_action_names = list(stats_dict.get("legendary_action_names", []))

    return stats


MAGIC_DAMAGE_NAMES = ["Acid", "Cold", "Fire", "Force", "Lightning",
                      "Necrotic", "Poison", "Psychic", "Radiant", "Thunder"]
PHYSICAL_DAMAGE_NAMES = ["Bludgeoning", "Piercing", "Slashing"]


def apply_damage_multipliers(stats, stats_dict):
    """Apply resist/immune/vuln damage multipliers from a stats dict onto a
    Stats object. Resistance=0.5, immunity=0.0, vulnerability=2.0; everything
    else stays 1.0. Shared by JSON agent loading and monster auto-population."""
    for idx in range(len(MAGIC_DAMAGE_NAMES)):
        stats.set_magic_damage_multiplier(idx, 1.0)
    for idx in range(len(PHYSICAL_DAMAGE_NAMES)):
        stats.set_physical_damage_multiplier(idx, 1.0)

    for names, mult, key in (
        (MAGIC_DAMAGE_NAMES, 0.5, "magic_resistances"),
        (MAGIC_DAMAGE_NAMES, 0.0, "magic_immunities"),
        (MAGIC_DAMAGE_NAMES, 2.0, "magic_vulnerabilities"),
    ):
        for entry in stats_dict.get(key, []):
            if entry in names:
                stats.set_magic_damage_multiplier(names.index(entry), mult)
    for names, mult, key in (
        (PHYSICAL_DAMAGE_NAMES, 0.5, "physical_resistances"),
        (PHYSICAL_DAMAGE_NAMES, 0.0, "physical_immunities"),
        (PHYSICAL_DAMAGE_NAMES, 2.0, "physical_vulnerabilities"),
    ):
        for entry in stats_dict.get(key, []):
            if entry in names:
                stats.set_physical_damage_multiplier(names.index(entry), mult)
    # Species resistances (Dhampir Trace of Undeath), even if the file only names the species.
    for idx, name in enumerate(MAGIC_DAMAGE_NAMES):
        if (stats.species_magic_mult(getattr(rpg.MagicDamage, name)) == 0.5
                and stats.magic_damage_multipliers[idx] > 0.5):
            stats.set_magic_damage_multiplier(idx, 0.5)


def restore_class_resources(stats, agent_dict, rpg_module=None):
    """Restore character class, subclass, and resources from a saved agent dict."""
    if rpg_module is None:
        rpg_module = rpg
    # Multiclassing (MULTICLASSING_PLAN.md Phase 1): agent_class_levels
    # ({class_name: level}) is the source of truth when present. Fall back to the
    # legacy single-class scalars (agent_class + agent_char_level) for old saves.
    # class_name / char_level below mirror the PRIMARY class (lowest-enum) and the
    # TOTAL level so the existing single-class downstream logic keeps working; a
    # single-class agent round-trips identically. (Full multiclass resource init
    # is Phase 4.)
    class_levels_dict = agent_dict.get("agent_class_levels")
    cl_items = None
    if class_levels_dict:
        # Sort by enum ordinal so cl_items[0] is the primary (matches C++
        # recompute_class_mirrors, which picks the lowest-enum class with levels).
        cl_items = sorted(
            ((getattr(rpg_module.CharacterClass, k), int(v))
             for k, v in class_levels_dict.items()),
            key=lambda kv: int(kv[0]))
        class_name = cl_items[0][0].name
        char_level = sum(v for _, v in cl_items)
    else:
        class_name = agent_dict.get("agent_class", "None")
        char_level = int(agent_dict.get("agent_char_level", 1))
    # Set sorcerer subclass before set_class_level so initializeClassResources gates apply.
    sorc_pre = agent_dict.get("agent_sorcerer_subclass", "NONE")
    if class_name == "Sorcerer" and sorc_pre not in (None, "NONE"):
        try:
            stats.sorcerer_subclass = getattr(rpg_module.SorcererSubclass, sorc_pre)
        except AttributeError:
            pass
    if cl_items is not None:
        # set the primary (single-class reset), then add the remaining classes.
        stats.set_class_level(cl_items[0][0], cl_items[0][1])
        for cls, lvl in cl_items[1:]:
            stats.add_class_level(cls, lvl)
    else:
        stats.set_class_level(getattr(rpg_module.CharacterClass, class_name), char_level)
    barb = agent_dict.get("agent_barbarian_subclass", "NONE")
    if barb != "NONE":
        stats.barbarian_subclass = getattr(rpg_module.BarbianSubclass, barb)
    # Path of the World Tree L6 — Branches of the Tree. The C++ reaction is gated on this flag;
    # derive it here (mirroring the GUI editor) so a saved/loaded World Tree barbarian keeps the
    # feature even if the persisted stats predate the flag (it would otherwise load as False).
    # OR with the loaded value so an explicitly-saved True is never clobbered.
    stats.has_branches_of_the_tree = (
        stats.has_branches_of_the_tree or (barb == "WorldTree" and char_level >= 6))
    whr = agent_dict.get("agent_wild_heart_rage_choice", "NONE")
    if whr != "NONE":
        stats.wild_heart_rage_choice = getattr(rpg_module.WildHeartRageChoice, whr)
    wha = agent_dict.get("agent_wild_heart_aspect", "NONE")
    if wha != "NONE":
        stats.wild_heart_aspect = getattr(rpg_module.WildHeartAspect, wha)
    whp = agent_dict.get("agent_wild_heart_power", "NONE")
    if whp != "NONE":
        stats.wild_heart_power = getattr(rpg_module.WildHeartPower, whp)
    stats.rage_of_gods_used = bool(agent_dict.get("agent_rage_of_gods_used", False))
    wiz = agent_dict.get("agent_wizard_subclass", "NONE")
    if wiz != "NONE":
        stats.wizard_subclass = getattr(rpg_module.WizardSubclass, wiz)
    ftr = agent_dict.get("agent_fighter_subclass", "NONE")
    if ftr != "NONE":
        stats.fighter_subclass = getattr(rpg_module.FighterSubclass, ftr)
    drd = agent_dict.get("agent_druid_circle", "NONE")
    if drd != "NONE":
        stats.druid_circle = getattr(rpg_module.DruidCircle, drd)
    mnk = agent_dict.get("agent_monk_subclass", "NONE")
    if mnk != "NONE":
        stats.monk_subclass = getattr(rpg_module.MonkSubclass, mnk)
    pal = agent_dict.get("agent_paladin_oath", "NONE")
    if pal != "NONE":
        stats.paladin_oath = getattr(rpg_module.PaladinOath, pal)
    wlk = agent_dict.get("agent_warlock_subclass", "NONE")
    if wlk != "NONE":
        stats.warlock_subclass = getattr(rpg_module.WarlockSubclass, wlk)
    rog = agent_dict.get("agent_rogue_subclass", "NONE")
    if rog != "NONE":
        stats.rogue_subclass = getattr(rpg_module.RogueSubclass, rog)
    clr = agent_dict.get("agent_cleric_subclass", "NONE")
    if clr != "NONE":
        stats.cleric_subclass = getattr(rpg_module.ClericSubclass, clr)
    bstrike = agent_dict.get("agent_blessed_strike", "NONE")
    if bstrike != "NONE":
        stats.blessed_strike = getattr(rpg_module.BlessedStrike, bstrike)
    bard = agent_dict.get("agent_bard_subclass", "NONE")
    if bard != "NONE":
        stats.bard_subclass = getattr(rpg_module.BardCollege, bard)
    sorc = agent_dict.get("agent_sorcerer_subclass", "NONE")
    if sorc != "NONE":
        stats.sorcerer_subclass = getattr(rpg_module.SorcererSubclass, sorc)
    rngr = agent_dict.get("agent_ranger_subclass", "NONE")
    if rngr != "NONE":
        stats.ranger_subclass = getattr(rpg_module.RangerSubclass, rngr)
    hprey = agent_dict.get("agent_hunter_prey", "NONE")
    if hprey != "NONE":
        stats.hunter_prey = getattr(rpg_module.HunterPrey, hprey)
    dtac = agent_dict.get("agent_defensive_tactics", "NONE")
    if dtac != "NONE":
        stats.defensive_tactics = getattr(rpg_module.DefensiveTactics, dtac)
    pcomp = agent_dict.get("agent_primal_companion", "NONE")
    if pcomp != "NONE":
        stats.primal_companion = getattr(rpg_module.PrimalCompanion, pcomp)
    stats.eldritch_invocations = list(agent_dict.get("agent_eldritch_invocations", []))
    stats.fiendish_resilience_type = int(agent_dict.get("agent_fiendish_resilience_type", -1))
    # Multiclassing (Phase 4/5): merge resources across ALL classes in class_levels.
    # Single-class results are identical to the old initialize_class_resources(cls, lvl).
    stats.initialize_multiclass_resources()
    slots_cur = agent_dict.get("spell_slots_cur")
    if slots_cur:
        # Persisted mid-combat state (main.py's save block always writes this): restore verbatim.
        stats.spell_slots_remaining = list(slots_cur)
    else:
        # No persisted current-slot state (legacy save / hand-built dict). initialize_multiclass_
        # resources() does NOT seed spell_slots_remaining for full casters (only the AT/EK/Warlock
        # subclass branches do), so it would otherwise load as all-zero — a caster stuck with no
        # slots. Start full, mirroring main.py _on_stats_ok's post-config init.
        stats.spell_slots_remaining = list(stats.spell_slots_max)


def load_agents_from_json(json_path, bm, combat, sprites_dir="sprites"):
    """
    Load all agent configurations from a JSON file into the battle map.

    Args:
        json_path: Path to the agents JSON file
        bm: BattleMap instance to populate
        combat: CombatEngine instance for setting stats/weapons
        sprites_dir: Directory for sprite paths (used by main.py, ignored by replay.py)

    Returns:
        True if successful, False if file not found or corrupted
    """
    if not os.path.exists(json_path):
        print(f"ERROR: Agents file not found: {json_path}")
        return False

    try:
        with open(json_path) as f:
            data = json.load(f)
    except json.JSONDecodeError as e:
        print(f"\n{'='*60}")
        print(f"ERROR: Agents file corrupted: {json_path}")
        print(f"Details: {e}")
        print(f"{'='*60}\n")
        return False

    bm.clear_agents()
    agent_data = data.get("agents", [])

    # Create agent configs
    for t in agent_data:
        cfg = rpg.AgentConfig()
        cfg.name = t["name"]
        sprite_filename = t.get("sprite_path", "")
        cfg.sprite_path = os.path.join(sprites_dir, sprite_filename) if sprite_filename else ""
        cfg.size = t["size"]
        cfg.start_col = t["col"]
        cfg.start_row = t["row"]
        combat.add_agent_config(bm, cfg)

    combat.apply_agent_configs(bm)

    # Restore stats for each placed agent
    for i, t in enumerate(agent_data):
        if i >= len(bm.placed_agents):
            break
        sd = t.get("stats")
        if not sd:
            continue
        s = dict_to_stats(sd)
        apply_damage_multipliers(s, sd)
        combat.set_agent_stats(bm, i, s)

    # Restore weapons
    for i, t in enumerate(agent_data):
        if i >= len(bm.placed_agents):
            break
        # Accepts BOTH the new flat "Attack N" list AND the legacy {main_hand,off_hand,ranged}
        # dict (back-compat for old encounter/PC saves); always padded to >=3 slots.
        cpp_weapons = _weapons_from_list(t.get("weapons", {}))

        combat.set_agent_weapons(bm, i, cpp_weapons)

    # Restore character class, level, and all subclasses
    for i, t in enumerate(agent_data):
        if i >= len(bm.placed_agents):
            break
        stats = combat.get_agent_stats(bm, i)
        restore_class_resources(stats, t)
        combat.set_agent_stats(bm, i, stats)

    return True
