#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <concepts>
#include <deque>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <map>
#include <vector>
#include <nlohmann/json.hpp>
#include "character_class.hpp"
#include "species.hpp"
#include "damage.hpp"
#include "weapon.hpp"
#include "resource.hpp"

namespace rpg {


  typedef std::map<std::string,MagicDamage_t> MagicDamageMap;
  typedef std::map<std::string,PhysicalDamage_t> PhysicalDamageMap;


  static MagicDamageMap const magicDamageMap = {
    {"Acid",     MagicDamage_t::Acid},
    {"Cold",     MagicDamage_t::Cold},
    {"Fire",     MagicDamage_t::Fire},
    {"Force",    MagicDamage_t::Force},
    {"Lightning",MagicDamage_t::Lightning},
    {"Necrotic", MagicDamage_t::Necrotic},
    {"Poison",   MagicDamage_t::Poison},
    {"Psychic",  MagicDamage_t::Psychic},
    {"Radiant",  MagicDamage_t::Radiant},
    {"Thunder",  MagicDamage_t::Thunder}
  };

  static PhysicalDamageMap const physicalDamageMap = {
    {"Bludgeoning", PhysicalDamage_t::Bludgeoning},
    {"Piercing",    PhysicalDamage_t::Piercing},
    {"Slashing",    PhysicalDamage_t::Slashing}	
  };

  // ── Size constraint: agents are NxN where N ∈ [1, 6] ──────────────────────
  template <int N>
  concept ValidAgentSize = (N >= 1 && N <= 6);

  // ── The core concept: anything that satisfies AgentLike can be used as an agent
  template <typename T>
  concept AgentLike = requires(T t, int x, int y, int z) {
    { t.getX() }            -> std::same_as<int>;
    { t.getY() }            -> std::same_as<int>;
    { t.getZ() }            -> std::same_as<int>;
    { t.setPosition(x,y,z) }-> std::same_as<void>;
    { t.getSize() }         -> std::convertible_to<int>;
    { t.getSprite() }       -> std::convertible_to<std::filesystem::path>;
    { t.takeTurn() }        -> std::same_as<void>;
    { t.action() }          -> std::same_as<void>;
    { t.attack() }          -> std::same_as<void>;
    { t.dash() }            -> std::same_as<void>;
    { t.disengage() }       -> std::same_as<void>;
    { t.dodge() }           -> std::same_as<void>;
    { t.hide() }            -> std::same_as<void>;
    { t.bonusAction() }     -> std::same_as<void>;
    { t.walk() }            -> std::same_as<void>;
    { t.fly() }             -> std::same_as<void>;
    { t.reaction() }        -> std::same_as<void>;
  };

  // Creature-type bitmask (Magic Circle / Hallow warded types, SRD 5.2). One bit per type;
  // Agent::Stats::creatureTypeMask() ORs the is_<type> flags into this. A ward stores the set of
  // types it forbids as the same mask, so BattleMap::movementWardBlocks tests membership with a
  // single AND. Typeless creatures (Humanoid, Beast, …) have mask 0 and are never warded.
  enum CreatureTypeBit : uint32_t {
    CT_Aberration = 1u << 0,
    CT_Celestial  = 1u << 1,
    CT_Elemental  = 1u << 2,
    CT_Fey        = 1u << 3,
    CT_Fiend      = 1u << 4,
    CT_Undead     = 1u << 5,
    // Not a creature type but a kind (vampires and vampire spawn): lets a spell or weapon entry
    // single them out (the Holy Symbol of Ravenkind's Hold Vampires). No ward uses it.
    CT_Vampire    = 1u << 6,
    // Humanoid (NPC_LEARNING_PLAN.md C18): set from Stats::is_humanoid, unless the creature is Fey (a
    // Fairy PC). Lets a spell keep to Humanoids (Hold Person). No ward uses it.
    CT_Humanoid   = 1u << 7,
  };

  // ── Abstract base class implementing the AgentLike contract ───────────────
  class Agent {
  public:
    // ── D&D 5.5e character stats (nested so Agent owns the concept) ────────
    struct Stats {
      // Ability scores (1–30; default 10 = no modifier)
      int str{10}, dex{10}, con{10};
      int intel{10}, wis{10}, cha{10};  // 'int' is a keyword; use 'intel'

      // Combat
      int hp_max{10}, hp_cur{10};
      int base_ac{10};  // Base AC before armor/shield (10 = unarmored, modified by class)
      int ac_temporary_modifications{0};  // Temporary AC changes (acid damage, etc.)
      int speed_walk{30};  // total walking speed in feet
      int speed_swim{0};   // total swimming speed in feet (0 = cannot swim)
      int speed_fly{0};    // total flying speed in feet   (0 = cannot fly)
      int speed_climb{0};  // total climbing speed in feet (0 = cannot climb; Wild Heart L6 Panther aspect)
      int speed_burrow{0}; // total burrowing speed in feet (0 = cannot burrow)
      int speed_walk_remaining{30}; // remaining walking speed in feet
      int speed_swim_remaining{0};  // remaining swimming speed in feet
      int speed_fly_remaining{0};   // remaining flying speed in feet
      int speed_climb_remaining{0}; // remaining climbing speed in feet
      int speed_burrow_remaining{0};// remaining burrowing speed in feet      
      int prof_bonus{2};   // proficiency bonus (+2 at level 1–4)

      // ── Saving throw proficiency flags (set per class) ────────────────
      // When true, prof_bonus is added to that ability's Spell Save DC.
      bool save_prof_str{false};
      bool save_prof_dex{false};
      bool save_prof_con{false};
      bool save_prof_intel{false};
      bool save_prof_wis{false};
      bool save_prof_cha{false};

      // ── Scoped saving-throw Advantage (Phase 0.3) ─────────────────────
      // Bitmask over SaveAbility_t ordinals: bit (1<<ab) set ⇒ Advantage on
      // that ability's saving throws. Data-driven so any "Advantage on X
      // saves" effect (Haste's DEX, future buffs) sets/clears a bit and is
      // read uniformly by CombatEngine::saveAdvantageFor. Kept a plain int
      // here because agent.hpp does not include condition.hpp (SaveAbility_t).
      int save_advantage_mask{0};

      // ── Bless (Phase 1) ───────────────────────────────────────────────
      // While set, the creature adds 1d4 to every attack roll and saving
      // throw (rolled fresh per roll). Lives on Stats (not Conditions) so it
      // reaches rollToHit/rollSpellAttack (which take const Agent::Stats&) and
      // saveModFor (the single source of truth for save modifiers). Set in
      // addAgentCondition("Blessed"), cleared in clearSpellConditionEffect.
      bool blessed{false};
      // Bane — the mirror of Bless: a baned creature subtracts a fresh 1d4 from every attack
      // roll and saving throw. Reaches rollToHit/rollSpellAttack (const Agent::Stats&) and
      // saveModFor. Set in addAgentCondition("Baned"), cleared in clearSpellConditionEffect.
      bool baned{false};
      // Synaptic Static (T7.1) — a creature that failed the save subtracts a fresh 1d6 from its
      // attack rolls, ability checks and Constitution saves to maintain concentration. Lives on
      // Stats beside Bane so it reaches rollToHit/rollSpellAttack. Set in
      // addAgentCondition("SynapticStatic"), cleared in clearSpellConditionEffect.
      bool synaptic_static{false};
      // Blade Ward — while set, any creature making an attack roll against this one subtracts a
      // fresh 1d4 from it (weapon and spell attacks alike). Set in addAgentCondition("BladeWarded"),
      // cleared in clearSpellConditionEffect.
      bool blade_warded{false};

      // ── Haste (Phase 2) ───────────────────────────────────────────────
      // While set, the creature has +2 AC (folded into ac_temporary_modifications),
      // Advantage on DEX saves (a save_advantage_mask bit), doubled walk Speed, and
      // one extra limited action per turn. Set in addAgentCondition("Hasted");
      // reversed in clearSpellConditionEffect, which then inflicts the end-of-spell
      // lethargy (a "HasteLethargy" condition: Incapacitated + Speed 0 for one turn).
      //  · haste_speed_bonus     — walk speed Haste added, stored so the restore is
      //    exact. Reused by the lethargy to hold the speed to give back when Speed 0 ends.
      //  · haste_action_available — the extra action for this turn; refilled each
      //    beginTurn while hasted, spent by the GUI (resets action_used).
      bool hasted{false};
      int  haste_speed_bonus{0};
      bool haste_action_available{false};

      // ── Aid (Phase 3) ─────────────────────────────────────────────────
      // Aid raises both the current and maximum HP by 5 (+5 per slot level above
      // 2). aid_hp_bonus records the exact amount granted so the teardown gives
      // back precisely what it added, no matter what the caster's max HP is now.
      // Set in addAgentCondition("Aided"), reversed in clearSpellConditionEffect.
      int  aid_hp_bonus{0};

      // ── Tier 1 spell buffs / debuffs (SPELL_IMPLEMENTATION_PLAN.md) ────
      // Each is a self/target flag set in addAgentCondition(<name>) and reversed in
      // clearSpellConditionEffect on EVERY end path (duration expiry, Dispel, death,
      // concentration drop). The paired *_saved / *_bonus fields record the exact
      // amount granted so the teardown restores precisely what was changed.
      int   longstrider_bonus{0};        // Longstrider: walk-speed bonus granted (+10), for exact restore
      bool  expeditious_retreat{false};  // Expeditious Retreat: THIS spell granted has_cunning_action (restore on end)
      bool  attackers_disadvantage{false}; // Blur / Foresight: attack rolls against this creature have Disadvantage
      bool  has_foresight{false};        // Foresight: this creature has Advantage on attack rolls and ALL saving throws
      int   barkskin_ac_bonus{0};        // Barkskin: amount added to base_ac to reach the AC-17 floor (for exact restore)
      bool  enfeebled{false};            // Ray of Enfeeblement: Disadvantage on this creature's weapon attacks; −1d8 to its damage rolls
      int   size_damage_dice{0};         // Enlarge/Reduce: +1 (Enlarge) or −1 (Reduce) → ±1d4 to this creature's weapon damage rolls
      bool  immune_charm{false};         // Mind Blank: immune to the Charmed condition
      float mind_blank_psychic_saved{1.0f}; // Mind Blank: saved Psychic damage multiplier, restored when the spell ends
      int   regenerate_saved{-1};        // Regenerate: prior regeneration_amount to restore on end (-1 = inactive)
      // T7.4 Investitures. Each *_saved holds the value the spell replaced, restored when it ends
      // (-1 = the spell changed nothing there / is inactive).
      float investiture_fire_saved{-1.0f};   // Investiture of Flame: prior Fire multiplier (now Immunity)
      float investiture_cold_saved{-1.0f};   // Investiture of Flame: prior Cold multiplier (now Resistance)
      int   investiture_fly_saved{-1};       // Investiture of Wind: prior Fly Speed (now at least 60 ft)
      bool  ranged_attackers_disadvantage{false}; // Investiture of Wind: ranged weapon attacks against it have Disadvantage

      // ── Skill proficiency flags ────────────────────────────────────────
      bool stealth_prof{false};     // proficiency in Stealth (DEX-based)
      bool perception_prof{false};  // proficiency in Perception (WIS-based)
      bool sleight_of_hand_prof{false};      // proficiency in Sleight of Hand (DEX-based; picks locks)
      bool sleight_of_hand_expertise{false}; // expertise: prof_bonus counted twice
      bool athletics_prof{false};            // proficiency in Athletics (STR-based; forces doors)
      bool athletics_expertise{false};       // expertise: prof_bonus counted twice

      // ── Spellcasting ──────────────────────────────────────────────────
      // 0=STR 1=DEX 2=CON 3=INT 4=WIS 5=CHA — drives spell attack rolls and
      // save DCs.  Matches SaveAbility_t ordinal values.
      int spellcasting_ability{5};   // default CHA

      // ── Class-feature capability flags ───────────────────────────────
      // Controls which action/bonus-action buttons are shown in the GUI.
      int  num_attacks{1};             // weapon attacks per Action (Extra Attack feature)
      // NPC multiattack recipe: ordered (weapon_slot 0..2, count) segments.
      // Empty ⇒ legacy behavior (num_attacks swings with one auto-selected slot). NPC auto-turn only.
      std::vector<std::pair<int,int>> multiattack;
      int  bonus_attacks_remaining{0}; // bonus-action attacks queued (Flurry, Martial Arts, etc.)
      // Bonus-action budget (general action economy). Distinct from bonus_attacks_remaining,
      // which sequences multiple attacks WITHIN a single bonus action. A turn grants
      // bonus_actions_max bonus actions (base 1; feats may raise it); the engine refills
      // bonus_actions_remaining to max at the start of each turn and decrements on each use
      // (off-hand attack, Cunning Action, Rage, Healing Word, Divine Smite, etc.).
      int  bonus_actions_max{1};       // bonus actions granted per turn (feats can raise)
      int  bonus_actions_remaining{1}; // refilled to max each turn; spent on each bonus action
      bool has_cunning_action{false};  // Rogue: Dash/Disengage/Hide as bonus action
      bool has_offhand_attack{false};  // TWF / light weapon: off-hand bonus attack
      bool can_cast_spell{false};      // spellcaster: Cast Spell action/bonus action
      // OnTurnStartNearby reactions: a creature starting its turn within
      // this reactor's 5 ft reach may be reacted to. has_sentinel → a melee weapon strike (v1
      // turn-start approximation of the Sentinel feat); has_branches_of_the_tree → a STR-save-or-Grappled.
      bool has_sentinel{false};
      bool has_branches_of_the_tree{false};
      // Spell scrolls (SPELL_SCROLLS_PLAN.md S5): a scroll's spell must be on one of this
      // creature's class lists; this DM tick lets it read any scroll (a classless monster).
      bool reads_any_scroll{false};

      // ── Initiative ────────────────────────────────────────────────────
      // When true, prof_bonus is also added to the initiative roll
      // (e.g. the Rogue's "Expertise in Initiative" or similar features).
      bool initiative_prof{false};
      // Flat adjustment on top of everything else, set from Edit Stats so a stat
      // block's printed Initiative (e.g. Strahd +14) can be matched exactly.
      int initiative_bonus{0};

      // ── Flat DM-set bonuses (Edit Stats) ──────────────────────────────
      // attack_bonus: every attack roll the creature makes, weapon and spell alike (a weapon's
      // own bonus_hit stacks on top for that weapon). spell_attack_bonus: spell attack rolls
      // only (stacks with attack_bonus). spell_dc_bonus: the creature's spell save DC.
      int attack_bonus{0};
      int spell_attack_bonus{0};
      int spell_dc_bonus{0};

      // ── Character Class & Spell Slots ─────────────────────────────────
      // Multiclassing data model (see MULTICLASSING_PLAN.md Phase 0).
      // class_levels is the source of truth: one level (0–20) per CharacterClass,
      // indexed by the enum. A single-class agent has exactly one nonzero entry.
      // The two fields below are DERIVED, transition-only mirrors so the ~247
      // existing single-class reads keep compiling until Phases 1–2 convert them:
      //   character_class — the "primary" class (first class assigned). Prefer
      //                     hasClass()/classLevel() over reading this directly.
      //   char_level      — read-only mirror of totalLevel().
      // Both are recomputed by set_class_level()/add_class_level(); if you build
      // class_levels by hand, call recompute_class_mirrors() afterward.
      std::array<uint8_t, NumCharacterClass> class_levels{};
      CharacterClass character_class{CharClassNone};
      int char_level{1};  // Character level 1-20 (derived mirror of totalLevel())
      std::array<int,9> spell_slots_max{};       // max slots per level (1-9)
      std::array<int,9> spell_slots_remaining{}; // current remaining slots

      // ── Vision ─────────────────────────────────────────────────────────
      int darkvision_range{0};   // feet; 0 = no darkvision. See normally in Darkness within range.
      int truesight_range{0};    // feet; 0 = no truesight. See normally in all light including magical darkness.
      int devilssight_range{0};  // feet; 0 = no devil's sight. See in Darkness and MagicalDarkness within range.
      int blindsight_range{0};   // feet; 0 = no blindsight. Perceive without sight (pierces the Invisible condition) within range.

      // ── NPC Spell System ────────────────────────────────────────────────
      // When true: use N/day system (Spell::uses_remaining); when false: use spell slots
      bool is_npc{false};

      // ── D&D 5e Turn-Based Spell Limits ─────────────────────────────────
      // D&D 5e rule: only one leveled spell (level >= 1) can be cast per turn
      // (cantrips and action-economy actions don't count).
      bool leveled_spell_cast_this_turn{false};  // reset at start of agent's turn

      // ── Temporary Hit Points & Damage Multipliers ──────────────────────
      int temp_hp{0};  // absorbs damage before hp_cur
      // Provenance for rage-sourced temp HP (World Tree "Vitality of the Tree" turn-start grant):
      // the index of the Barbarian whose Rage granted the current temp_hp, or -1 if it came from
      // any other source. endRage clears temp_hp on creatures tagged with the ending Barbarian's
      // index. 5e temp HP never stacks, so temp_hp has exactly one source at a time.
      int rage_thp_source_idx{-1};
      // The mirror image of temp_hp: a non-negative reduction to the creature's hit point maximum
      // (e.g. a vampire's Bite life-drain). effectiveMaxHp() = max(0, hp_max - available_hit_points),
      // and hp_cur can never exceed it. Unlike temp_hp this never absorbs damage — it just lowers the
      // ceiling. Cleared on a long rest (see CombatEngine::applyLongRest).
      int available_hit_points{0};

      // The creature's current usable HP maximum after any max-HP reduction (vampiric drain, etc.).
      [[nodiscard]] int effectiveMaxHp() const noexcept {
        return std::max(0, hp_max - available_hit_points);
      }
      // 0.0=immune, 0.5=resist, 1.0=normal, 2.0=vuln; initialized in constructor
      std::array<float, NumMagicDamage_t> magic_damage_multipliers;
      std::array<float, NumPhysicalDamage_t> physical_damage_multipliers;

      // Initiative modifier: DEX mod [+ prof_bonus if initiative_prof].
      // CombatEngine::rollInitiative() adds a d20 on top of this.
      [[nodiscard]] int initiativeModifier() const noexcept {
	return _mod(dex) + (initiative_prof ? prof_bonus : 0)
	     + (dread_ambusher ? _mod(wis) : 0)    // Gloom Stalker Dread Ambusher: Initiative Bonus
	     + initiative_bonus;
      }

      // ── Spell Save DCs (computed, read-only) ─────────────────────────
      // Proficient:     8 + prof_bonus + floor((score - 10) / 2)
      // Not proficient: 8              + floor((score - 10) / 2)
      [[nodiscard]] int spellSaveDcStr()   const noexcept { return _dc(str,   save_prof_str);   }
      [[nodiscard]] int spellSaveDcDex()   const noexcept { return _dc(dex,   save_prof_dex);   }
      [[nodiscard]] int spellSaveDcCon()   const noexcept { return _dc(con,   save_prof_con);   }
      [[nodiscard]] int spellSaveDcIntel() const noexcept { return _dc(intel, save_prof_intel); }
      [[nodiscard]] int spellSaveDcWis()   const noexcept { return _dc(wis,   save_prof_wis);   }
      [[nodiscard]] int spellSaveDcCha()   const noexcept { return _dc(cha,   save_prof_cha);   }

      // ── Arcane Archer (ARCANE_ARCHER_PLAN.md) ────────────────────────
      // Arcane Shot save DC = 8 + INT mod + proficiency bonus (always proficient).
      [[nodiscard]] int arcaneShotDC() const noexcept { return 8 + prof_bonus + _mod(intel); }
      // Options known at a given Fighter level: 2/3/4/5/6 at L3/7/10/15/18 (0 below L3).
      [[nodiscard]] static int arcaneShotKnownCount(int fighter_level) noexcept {
        return fighter_level >= 18 ? 6 : fighter_level >= 15 ? 5 : fighter_level >= 10 ? 4
             : fighter_level >= 7 ? 3 : fighter_level >= 3 ? 2 : 0;
      }
      // Arcane Shot die size at a given Fighter level: d6, d8 @ L10, d10 @ L15, d12 @ L18.
      [[nodiscard]] static int arcaneShotDieSize(int fighter_level) noexcept {
        return fighter_level >= 18 ? 12 : fighter_level >= 15 ? 10 : fighter_level >= 10 ? 8 : 6;
      }
      [[nodiscard]] bool knowsArcaneShot(ArcaneShotOption opt) const noexcept {
        return fighter_subclass == ArcaneArcherPath && classLevel(CharacterClass::Fighter) >= 3
            && std::find(arcane_shot_options.begin(), arcane_shot_options.end(), opt)
               != arcane_shot_options.end();
      }

      // ── Skill bonuses (computed, read-only) ──────────────────────────
      // Skillful (Human, SPECIES_PLAN.md D12) adds species_skill's proficiency, read live.
      [[nodiscard]] bool skillfulIn(std::string_view skill) const noexcept {
        return !species_skill.empty() && species_skill == skill && hasSpeciesFlag(kSpeciesSkillful);
      }
      [[nodiscard]] bool hasPerceptionProf() const noexcept {
        return perception_prof || skillfulIn("Perception");
      }
      [[nodiscard]] int stealthBonus() const noexcept {
        return _mod(dex) + ((stealth_prof || skillfulIn("Stealth")
                             || hasSpeciesFlag(kSpeciesStealthProf)) ? prof_bonus : 0);
      }
      [[nodiscard]] int passivePerception() const noexcept {
        return 10 + _mod(wis) + (hasPerceptionProf() ? prof_bonus : 0);
      }
      [[nodiscard]] int sleightOfHand() const noexcept {
        int p = (sleight_of_hand_prof || skillfulIn("Sleight of Hand")) ? prof_bonus : 0;
        if (sleight_of_hand_expertise) p += prof_bonus;  // expertise doubles the bonus
        return _mod(dex) + p;
      }
      [[nodiscard]] int athletics() const noexcept {
        int p = (athletics_prof || skillfulIn("Athletics")) ? prof_bonus : 0;
        if (athletics_expertise) p += prof_bonus;        // expertise doubles the bonus
        return _mod(str) + p;
      }

      // Default constructor (initializes damage multiplier arrays to 1.0)
      Stats() {
        magic_damage_multipliers.fill(1.0f);
        physical_damage_multipliers.fill(1.0f);
      }

      // Factory: create Stats from a JSON string
      [[nodiscard]] static Agent::Stats fromJsonString(const std::string& json_str) {
        return Agent::Stats(nlohmann::json::parse(json_str));
      }

      // Constructor from JSON (e.g., from DND2024_MonsterStats.json)
      explicit Stats(const nlohmann::json& j) {
        // Helper: convert modifier to ability score (score = 10 + 2*mod)
        auto modToScore = [&j](const std::string& key) -> int {
          std::string s = j.value(key, "0");
          return s.empty() ? 10 : 10 + 2 * std::stoi(s);
        };

        // HP
        hp_max = hp_cur = std::stoi(j["HP"].get<std::string>());

        // AC
        base_ac = std::stoi(j["AC"].get<std::string>());

        // Proficiency bonus
        prof_bonus = std::stoi(j["PB"].get<std::string>());

        // Movement speeds
        speed_walk = std::stoi(j["Walk"].get<std::string>());
        {
          std::string fly = j.value("Fly", "");
          speed_fly = fly.empty() ? 0 : std::stoi(fly);
        }
        {
          std::string swim = j.value("Swim", "");
          speed_swim = swim.empty() ? 0 : std::stoi(swim);
        }
        {
          std::string burrow = j.value("Burrow", "");
          speed_burrow = burrow.empty() ? 0 : std::stoi(burrow);
        }

        // Ability scores from modifiers
        str   = modToScore("STR Mod");
        dex   = modToScore("DEX Mod");
        con   = modToScore("CON Mod");
        intel = modToScore("INT Mod");
        wis   = modToScore("WIS Mod");
        cha   = modToScore("CHA Mod");

        // Initialize multiplier arrays to 1.0 (normal damage)
        magic_damage_multipliers.fill(1.0f);
        physical_damage_multipliers.fill(1.0f);

        // Helper: normalize type name to title case (e.g., "FIRE" -> "Fire")
        auto normalize_type = [](std::string s) -> std::string {
          if (s.empty()) return s;
          s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
          for (size_t i = 1; i < s.length(); ++i)
            s[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
          return s;
        };

        // Load damage multipliers from JSON if present (case-insensitive)
        if (j.contains("magic_resistances")) {
          for (const auto& res : j["magic_resistances"]) {
            std::string type_name = normalize_type(res.get<std::string>());
            if (magicDamageMap.count(type_name)) {
              magic_damage_multipliers[magicDamageMap.at(type_name)] = 0.5f;
            }
          }
        }
        if (j.contains("magic_immunities")) {
          for (const auto& imm : j["magic_immunities"]) {
            std::string type_name = normalize_type(imm.get<std::string>());
            if (magicDamageMap.count(type_name)) {
              int type_idx = magicDamageMap.at(type_name);
              magic_damage_multipliers[type_idx] = 0.0f;
            }
          }
        }
        if (j.contains("magic_vulnerabilities")) {
          for (const auto& vuln : j["magic_vulnerabilities"]) {
            std::string type_name = normalize_type(vuln.get<std::string>());
            if (magicDamageMap.count(type_name)) {
              magic_damage_multipliers[magicDamageMap.at(type_name)] = 2.0f;
            }
          }
        }
        if (j.contains("physical_resistances")) {
          for (const auto& res : j["physical_resistances"]) {
            std::string type_name = normalize_type(res.get<std::string>());
            if (physicalDamageMap.count(type_name)) {
              physical_damage_multipliers[physicalDamageMap.at(type_name)] = 0.5f;
            }
          }
        }
        if (j.contains("physical_immunities")) {
          for (const auto& imm : j["physical_immunities"]) {
            std::string type_name = normalize_type(imm.get<std::string>());
            if (physicalDamageMap.count(type_name)) {
              physical_damage_multipliers[physicalDamageMap.at(type_name)] = 0.0f;
            }
          }
        }
        if (j.contains("physical_vulnerabilities")) {
          for (const auto& vuln : j["physical_vulnerabilities"]) {
            std::string type_name = normalize_type(vuln.get<std::string>());
            if (physicalDamageMap.count(type_name)) {
              physical_damage_multipliers[physicalDamageMap.at(type_name)] = 2.0f;
            }
          }
        }
      }

      // ── Multiclassing accessors ───────────────────────────────────────
      // classLevel(c): this creature's level in class c (0 if it lacks the class).
      // Phase 2 rewrites class-feature gates from `char_level >= N` to this.
      [[nodiscard]] int classLevel(CharacterClass c) const noexcept {
        if (c <= CharClassNone || c >= NumCharacterClass) return 0;
        return class_levels[static_cast<std::size_t>(c)];
      }
      // hasClass(c): true if the creature has any levels in class c.
      // Phase 1 rewrites the 217 `character_class == c` gates to this.
      [[nodiscard]] bool hasClass(CharacterClass c) const noexcept {
        return classLevel(c) > 0;
      }
      // lacksClass(c): the negation companion — true if the creature has NO levels
      // in class c. Phase 1 rewrites `character_class != c` gates to this so the
      // sweep is a pure object-independent suffix rewrite (.character_class != c →
      // .lacksClass(c)) with no `!`-placement to get wrong. Equivalent to !hasClass(c).
      [[nodiscard]] bool lacksClass(CharacterClass c) const noexcept {
        return !hasClass(c);
      }
      // totalLevel(): sum of all class levels — proficiency bonus, ASI/feat
      // cadence, HP-per-level. This is what char_level mirrors.
      [[nodiscard]] int totalLevel() const noexcept {
        int t = 0;
        for (std::size_t i = 1; i < class_levels.size(); ++i)
          t += class_levels[i];
        return t;
      }

      // Recompute the transition-only mirrors (character_class, char_level) from
      // class_levels. Call after building class_levels directly (e.g. loaders).
      // character_class = the lowest-enum nonzero class (stable "primary"); if the
      // array is empty it is left as-is so single-class None callers are unchanged.
      void recompute_class_mirrors() noexcept {
        const int total = totalLevel();
        if (total > 0) {
          char_level = total;
          for (int i = 1; i < NumCharacterClass; ++i) {
            if (class_levels[static_cast<std::size_t>(i)] > 0) {
              character_class = static_cast<CharacterClass>(i);
              break;
            }
          }
        }
      }

      // Multiclass spell slots (Phase 3). Compute the leveled-slot array for this
      // creature's FULL combination of spellcasting classes, per the PHB multiclass
      // spellcaster rule. NOT a sum of tables and NOT a single class level:
      //   * With exactly ONE spellcasting class, use that class's OWN table (a
      //     single-class Paladin/Ranger keeps kHalf; a single-class EK/AT keeps the
      //     third-caster table; a single full caster keeps kFull). The combined
      //     multiclass table only applies to a genuine multi-caster.
      //   * With TWO OR MORE spellcasting classes, form the combined caster level =
      //     (full-caster levels) + ⌊half-caster levels / 2⌋ + ⌊third-caster levels / 3⌋
      //     and read the full-caster table (kFull) at that level.
      // Warlock Pact Magic is a SEPARATE pool and never folds into the combined
      // level: a Warlock-only caster returns its pact table (kPact) unchanged, and a
      // Warlock's levels are ignored when other caster classes are present. (Storing
      // a parallel pact pool alongside the combined slots — needed for a Warlock +
      // other-caster multiclass — is deferred; only its non-Warlock slots are
      // returned here today.) Third-caster (EK/AT) contribution is subclass-gated, so
      // this reads correctly only once the subclass is set (see initializeClassResources).
      [[nodiscard]] std::array<int,9> computeMulticlassSlots() const {
        int fullLevels = 0, halfLevels = 0, thirdLevels = 0;
        int casterClasses = 0;                       // distinct non-Warlock caster classes
        CharacterClass loneFull = CharClassNone, loneHalf = CharClassNone;
        int loneThirdLevel = 0;

        for (CharacterClass c : {Bard, Cleric, Druid, Sorcerer, Wizard}) {
          const int L = classLevel(c);
          if (L > 0) { fullLevels += L; ++casterClasses; loneFull = c; }
        }
        for (CharacterClass c : {Paladin, Ranger}) {
          const int L = classLevel(c);
          if (L > 0) { halfLevels += L; ++casterClasses; loneHalf = c; }
        }
        if (fighter_subclass == EldritchKnightPath && classLevel(Fighter) > 0) {
          thirdLevels += classLevel(Fighter); ++casterClasses; loneThirdLevel = classLevel(Fighter);
        }
        if (rogue_subclass == ArcaneTricksterPath && classLevel(Rogue) > 0) {
          thirdLevels += classLevel(Rogue); ++casterClasses; loneThirdLevel = classLevel(Rogue);
        }

        const bool hasWarlock = classLevel(Warlock) > 0;

        if (casterClasses == 0)
          return hasWarlock ? compute_class_slots(Warlock, classLevel(Warlock))
                            : std::array<int,9>{};
        if (casterClasses == 1) {
          if (fullLevels > 0) return compute_class_slots(loneFull, fullLevels);
          if (halfLevels > 0) return compute_class_slots(loneHalf, halfLevels);
          return compute_third_caster_slots(loneThirdLevel);   // single-class EK/AT
        }
        // Two or more spellcasting classes → combined multiclass caster level → kFull.
        const int combined = std::max(1, fullLevels + halfLevels / 2 + thirdLevels / 3);
        return compute_class_slots(Bard, combined);   // Bard = any full-caster row (kFull)
      }

      // Set character class and level (SINGLE-CLASS RESET): clears any existing
      // class levels first, then assigns this one. Existing single-class callers
      // keep their exact meaning. Computes spell_slots_max and the mirrors.
      void set_class_level(CharacterClass cls, int level) {
        level = std::max(1, std::min(20, level));
        class_levels.fill(0);
        if (cls > CharClassNone && cls < NumCharacterClass)
          class_levels[static_cast<std::size_t>(cls)] = static_cast<uint8_t>(level);
        character_class = cls;
        char_level = level;  // single-class: totalLevel() == this class's level
        spell_slots_max = computeMulticlassSlots();
        // Note: can_cast_spell is now derived from the actual spell list, not set here
      }

      // Add/overwrite one class's level ADDITIVELY (multiclass entry point). Unlike
      // set_class_level it does NOT clear the other classes. Recomputes the mirrors
      // and the combined multiclass spell slots (Phase 3).
      void add_class_level(CharacterClass cls, int level) {
        level = std::max(1, std::min(20, level));
        if (cls > CharClassNone && cls < NumCharacterClass)
          class_levels[static_cast<std::size_t>(cls)] = static_cast<uint8_t>(level);
        if (character_class == CharClassNone) character_class = cls;
        recompute_class_mirrors();
        spell_slots_max = computeMulticlassSlots();
      }

      // ── Mirror write-back (transition compat) ─────────────────────────────
      // The Python bindings expose character_class/char_level as read/WRITE for
      // back-compat: much existing code (and the whole test suite) sets them
      // directly, one at a time, as `stats.character_class = X; stats.char_level = N`.
      // Since Phase 1 made every class-feature gate read class_levels (via hasClass),
      // those scalar writes MUST keep class_levels in sync or the gates silently
      // read empty. Both setters below treat the write as a SINGLE-CLASS
      // description — the only thing two scalars can express — mirroring
      // set_class_level's reset semantics. Multiclass callers use
      // set_class_level()/add_class_level() instead.
      //
      // setPrimaryClassMirror(c): make c the sole class, preserving the current level.
      void setPrimaryClassMirror(CharacterClass c) {
        const int lvl = std::max(1, char_level);
        class_levels.fill(0);
        if (c > CharClassNone && c < NumCharacterClass)
          class_levels[static_cast<std::size_t>(c)] = static_cast<uint8_t>(std::min(20, lvl));
        character_class = c;
      }
      // setCharLevelMirror(n): set the (single) primary class's level to n.
      void setCharLevelMirror(int n) {
        char_level = n;
        if (character_class > CharClassNone && character_class < NumCharacterClass) {
          class_levels.fill(0);
          class_levels[static_cast<std::size_t>(character_class)] =
              static_cast<uint8_t>(std::max(1, std::min(20, n)));
        }
      }

      // Restore remaining spell slots to their maximum (Long Rest).
      void restore_spell_slots() {
        spell_slots_remaining = spell_slots_max;
      }

      // Pact Magic: the single slot level a Warlock's slots occupy (1-5), or 0 if none.
      // Warlock pact slots are all the same level (see kPact), so the spell-cast UI uses
      // this to cast at — and consume — the pact slot.
      [[nodiscard]] int pact_slot_level() const noexcept {
        for (int i = 0; i < static_cast<int>(spell_slots_max.size()); ++i)
          if (spell_slots_max[static_cast<std::size_t>(i)] > 0) return i + 1;
        return 0;
      }

      // D&D 5e rule: only one leveled spell (level >= 1) per turn.
      // Check if a leveled spell can be cast this turn.
      [[nodiscard]] bool canCastLeveledSpell() const noexcept {
        return !leveled_spell_cast_this_turn;
      }

      // Mark that a leveled spell has been cast this turn (if spell level >= 1).
      void markLeveledSpellCast(int spell_level) noexcept {
        if (spell_level >= 1) {
          leveled_spell_cast_this_turn = true;
        }
      }

      // Reset the leveled spell flag at the start of a new turn.
      void resetLeveledSpellCastFlag() noexcept {
        leveled_spell_cast_this_turn = false;
      }

      // Damage multiplier setters (for Python/pybind11 compatibility)
      void set_magic_damage_multiplier(int type_idx, float multiplier) noexcept {
        if (type_idx >= 0 && type_idx < static_cast<int>(magic_damage_multipliers.size())) {
          magic_damage_multipliers[type_idx] = multiplier;
        }
      }

      void set_physical_damage_multiplier(int type_idx, float multiplier) noexcept {
        if (type_idx >= 0 && type_idx < static_cast<int>(physical_damage_multipliers.size())) {
          physical_damage_multipliers[type_idx] = multiplier;
        }
      }

      float get_magic_damage_multiplier(int type_idx) const noexcept {
        if (type_idx >= 0 && type_idx < static_cast<int>(magic_damage_multipliers.size())) {
          return magic_damage_multipliers[type_idx];
        }
        return 1.0f;
      }

      float get_physical_damage_multiplier(int type_idx) const noexcept {
        if (type_idx >= 0 && type_idx < static_cast<int>(physical_damage_multipliers.size())) {
          return physical_damage_multipliers[type_idx];
        }
        return 1.0f;
      }

      // ── Class Resources (Rage, Focus Points, Sorcery Points, etc.) ───────
      std::map<std::string, Resource> resources{};

      // ── Character Identity & Background ──────────────────────────────────
      Background background{BackgroundNone};
      Alignment alignment{TrueNeutral};
      BarbianSubclass barbarian_subclass{BarbianSubclassNone};
      WildHeartRageChoice wild_heart_rage_choice{WildHeartNone};  // Which animal form for Rage of the Wilds
      WildHeartAspect wild_heart_aspect{AspectNone};             // Aspect choice for L6 (Owl/Panther/Salmon)
      WildHeartPower wild_heart_power{WildHeartPowerNone};        // Power of the Wilds choice (L14): Falcon/Lion/Ram, applied on Rage activation
      bool rage_of_gods_used{false};                             // Zealot L14 Rage of the Gods: once per long rest (true once the form has been assumed this rest)
      int brutal_strike_damage_dice{1};    // Brutal Strike damage: 1d10 (L9-16), 2d10 (L17+)
      FighterSubclass fighter_subclass{FighterSubclassNone};     // Fighter subclass choice
      DruidCircle druid_circle{DruidCircleNone};                 // Druid circle choice
      MonkSubclass monk_subclass{MonkSubclassNone};              // Monk subclass choice
      PaladinOath paladin_oath{PaladinOathNone};                 // Paladin oath choice
      WizardSubclass wizard_subclass{WizardSubclassNone};        // Wizard subclass choice
      SorcererSubclass sorcerer_subclass{SorcererSubclassNone};  // Sorcerer subclass choice
      BardCollege bard_subclass{BardCollegeNone};                // Bard college choice
      std::vector<MetamagicOption> metamagic_options;            // 2 @ L2, 4 @ L10, 6 @ L17
      WarlockSubclass warlock_subclass{WarlockSubclassNone};     // Warlock patron choice
      RogueSubclass rogue_subclass{RogueSubclassNone};           // Rogue subclass choice
      ClericSubclass cleric_subclass{ClericSubclassNone};        // Cleric divine domain choice
      BlessedStrike blessed_strike{BlessedStrikeNone};           // Cleric L7 Blessed Strikes choice
      // Divine Intervention (Cleric L10). Availability lives in the "Divine Intervention"
      // Resource (0/1). This counter is the Greater-DI (L20) recharge lock: while > 0, a
      // Long Rest decrements it INSTEAD of refilling the resource. 0 = normal (refills).
      uint8_t divine_intervention_lock{0};
      RangerSubclass ranger_subclass{RangerSubclassNone};        // Ranger subclass choice
      HunterPrey hunter_prey{HunterPreyNone};                    // Hunter L3 Hunter's Prey choice
      DefensiveTactics defensive_tactics{DefensiveTacticsNone};  // Hunter L7 Defensive Tactics choice
      PrimalCompanion primal_companion{PrimalCompanionNone};     // Beast Master L3 companion form (re-summon memory)

      // ── Ranger: Hunter's Mark / marked-target rider (Phase 2) ───────────
      // Generic "marked target" on-hit bonus damage (powers Hunter's Mark and Warlock Hex).
      // Set when the mark spell resolves; cleared on concentration drop. hunters_mark_target
      // is a BattleMap agent index (-1 = none).
      int  hunters_mark_target{-1};                              // marked agent index (-1 = no active mark)
      int  hunters_mark_dice{1};                                 // # of rider dice (HM 1d6; Foe Slayer L20 keeps 1 die but d10)
      int  hunters_mark_die_size{6};                             // rider die size (6 = d6; 10 once Foe Slayer)
      int  hunters_mark_damage_type{3};                          // MagicDamage_t (3 = Force for HM; 7 = Psychic for Hex)
      // Hex's chosen ability (a SaveAbility_t, 0..5; -1 = none / Hunter's Mark). Eldritch Hex (Great Old
      // One Warlock L10): the Hexed creature (hunters_mark_target) has Disadvantage on saves of this
      // ability while the caster concentrates on Hex. Moves with the mark; cleared on concentration drop.
      int  hex_ability{-1};

      // ── Weapon damage rider from a spell (RAVENLOFT_ITEMS_PLAN.md M5) ────
      // Every weapon hit deals weapon_rider_dice × d(weapon_rider_die_size) extra damage of
      // weapon_rider_damage_type while weapon_rider_turns > 0 (the Helm of Brilliance's flaming
      // weapon). Set by a spell's weapon_rider; counts down at the holder's turn start; a long
      // rest clears it.
      int  weapon_rider_dice{0};
      int  weapon_rider_die_size{6};
      int  weapon_rider_damage_type{2};                          // MagicDamage_t (2 = Fire)
      int  weapon_rider_turns{0};

      // ── Shillelagh (SP2, D4) ─────────────────────────────────────────────
      // While shillelagh_turns > 0 the melee weapon named shillelagh_weapon (a Club or Quarterstaff)
      // attacks and deals damage with the spellcasting ability (if better), its primary damage die
      // becomes d8 / d10 (L5) / d12 (L11) / 2d6 (L17), and it may deal Force instead. The stored
      // weapon is never altered: rules::shillelaghOn reads these at use time. 1 minute = 10 rounds,
      // ticked at the holder's turn start; a long rest or a recast clears it.
      int  shillelagh_turns{0};
      std::string shillelagh_weapon;

      // ── Gloom Stalker (Ranger subclass) — Dread Ambusher ────────────────
      // Initiative Bonus (passive) + Dreadful Strike (an on-hit Psychic rider, "Dread Ambusher" uses).
      bool dread_ambusher{false};        // +WIS modifier to Initiative rolls (set at GloomStalker L3+)
      int  dreadful_strike_dice{2};      // Dreadful Strike rider: 2 dice (2d6 → 2d8 at L11 Stalker's Flurry)
      int  dreadful_strike_die_size{6};  // 6 = d6; becomes 8 at L11
      bool umbral_sight_dv{false};       // Umbral Sight's Darkvision (60, or +60) is already in darkvision_range

      // ── Fey Wanderer (Ranger subclass) — Dreadful Strikes (distinct from Gloom's) ──
      // L3: a weapon hit deals +1d4 Psychic (→1d6 at L11), once per turn, no resource.
      bool fey_dreadful_strikes{false};      // set at FeyWanderer L3+
      int  fey_dreadful_strikes_die_size{4}; // 4 = d4; becomes 6 at L11

      // ── Druid Features ────────────────────────────────────────────────
      // Wild Shape / Starry Form state
      bool wild_shape_active{false};
      std::string wild_shape_form_name{};                        // beast name, e.g. "Brown Bear"
      int wild_shape_saved_ac{0};
      int wild_shape_saved_str{0};
      int wild_shape_saved_dex{0};
      int wild_shape_saved_con{0};
      std::vector<Weapon> wild_shape_saved_weapons{};           // original weapons to restore on deactivate
      // Spell transforms on the Wild Shape machinery (ADDRESSING_OPEN_ITEMS.md SP5, D9): Animal
      // Shapes / Shapechange. Empty transform_spell = a plain Wild Shape. A spell form also
      // replaces speeds, attack count and damage multipliers, saved here and restored on revert;
      // transform_thp is the first form's HP, granted as Temporary HP that vanish when it ends.
      std::string transform_spell{};
      int transform_thp{0};
      int transform_saved_walk{0}, transform_saved_fly{0}, transform_saved_swim{0}, transform_saved_burrow{0};
      int transform_saved_num_attacks{0};
      std::array<float, NumMagicDamage_t> transform_saved_magic_mult{};
      std::array<float, NumPhysicalDamage_t> transform_saved_phys_mult{};

      bool starry_form_active{false};
      int starry_constellation{0};                               // 0=none, 1=Archer, 2=Chalice, 3=Dragon

      // Circle of the Land
      int land_type{0};                                          // 0=none, 1=Arid, 2=Polar, 3=Temperate, 4=Tropical

      // Wrath of the Sea (Circle of the Sea)
      bool wrath_of_sea_active{false};

      // Lunar Radiance (Moon L6): Wild Shape attacks can deal Radiant
      bool lunar_radiance_available{false};                      // set while wild_shape_active + Moon L6+

      // Improved Lunar Radiance (Moon L14): 2d10 Radiant rider once/turn
      bool improved_lunar_radiance_available{false};

      // Primal Strike (Druid L7 Elemental Fury choice)
      bool primal_strike_active{false};
      int primal_strike_damage_type{0};                          // element choice (Cold/Fire/Lightning/Thunder)

      bool is_undead{false};                                     // creature type Undead (Turn Undead target)
      bool is_fiend{false};                                      // creature type Fiend (Divine Smite +1d8 target)
      // Remaining Magic Circle / Hallow creature types (SRD 5.2). Together with is_undead / is_fiend
      // these six feed creatureTypeMask() → the Magic Circle / Hallow movement wards (D4). Populated
      // from the bestiary stat block's meta.type when a monster loads; serialized alongside the flags.
      bool is_celestial{false};                                  // creature type Celestial
      bool is_elemental{false};                                  // creature type Elemental
      bool is_fey{false};                                        // creature type Fey
      bool is_aberration{false};                                 // creature type Aberration
      bool is_vampire{false};                                    // creature type Vampire (Sunlight vulnerability)
      bool is_construct{false};                                  // creature type Construct (no ward bit; Dhampir Vampiric Bite can't empower off one)
      bool is_humanoid{true};                                    // creature type Humanoid (C18): PCs and old saves default to it;
                                                                 // a bestiary monster's loader clears it unless meta.type is Humanoid

      // OR of the six Magic Circle / Hallow creature-type flags into a CreatureTypeBit mask.
      // Used by BattleMap::movementWardBlocks to test a mover against a ward's warded-type set.
      [[nodiscard]] uint32_t creatureTypeMask() const noexcept {
          uint32_t m = 0;
          if (is_aberration) m |= CT_Aberration;
          if (is_celestial)  m |= CT_Celestial;
          if (is_elemental)  m |= CT_Elemental;
          if (is_fey)        m |= CT_Fey;
          if (is_fiend)      m |= CT_Fiend;
          if (is_undead)     m |= CT_Undead;
          if (is_vampire)    m |= CT_Vampire;
          if (is_humanoid && !is_fey) m |= CT_Humanoid;
          return m;
      }
      bool magic_resistance{false};                              // Magic Resistance trait: Advantage on saves vs spells & other magical effects (Pit Fiend, Balor, many fiends/elementals)
      bool pack_tactics{false};                                  // Pack Tactics trait (Wolf, Tough Boss, …): Advantage on attacks vs a creature with a non-Incapacitated ally of this one within 5 ft of it
      bool cant_heal{false};                                     // derived: ≥1 active condition with prevents_healing (Pit Fiend poison). Blocks healAgent + Regeneration. Set in addAgentCondition, recomputed in onConditionEnded — NOT authored/serialized.

      // ── Death Burst (Balor Death Throes, and any "explodes on death" monster) ──
      // Name of a spell in this creature's OWN spell list that detonates, centered on the creature,
      // when it drops to 0 HP (resolveDeathBurst, fired from the applyUnconscious death chokepoint).
      // Empty = no burst. The burst reuses the shared AoE resolver (walls block via Total Cover) and
      // hits allies AND enemies indiscriminately; the dying creature never damages itself.
      std::string death_burst_spell{};

      // ── Regeneration (Troll, Vampire, Hydra, …) ──────────────────────────────
      // The creature regains regeneration_amount HP at the start of each of its turns (capped at
      // effectiveMaxHp()), provided it still has at least 1 HP. Regeneration is suppressed for one
      // regen check when the creature takes a damage type in regen_interrupt_damage_types (MagicDamage_t
      // indices, e.g. Troll = {Acid, Fire}, Vampire = {Radiant}): processDamageTaken sets the transient
      // regen_suppressed flag, which beginTurn consumes. The Vampire "in sunlight" interrupt needs no
      // special field — the sunlight block already deals Radiant at turn start, so it sets the same flag.
      int  regeneration_amount{0};                               // HP regained at turn start (0 = no regeneration)
      std::vector<int> regen_interrupt_damage_types{};           // MagicDamage_t indices that suppress the next regen if taken
      bool regen_suppressed{false};                              // transient: set on interrupting damage, consumed at the next beginTurn regen check (NOT serialized)

      // ── Legendary Actions & Resistance ──────────────────────────────────
      int  legendary_resistance_max{0};                          // uses per day (resets on long rest)
      int  legendary_resistance_current{0};                      // remaining uses this day
      int  legendary_actions_max{0};                             // actions per round
      int  legendary_actions_current{0};                         // remaining actions this round (resets at start of creature's turn)
      bool has_legendary_actions{false};                         // gate for legendary action offer window
      bool is_in_lair{false};                                    // affects legendary_resistance/actions counts if different
      std::vector<std::string> legendary_action_names{};         // available actions: ["Bite", "Claw", "Dash", "DashHalf", ...]
      std::map<std::string, int> legendary_action_costs{};       // action name → legendary actions spent (absent = 1)
      std::map<std::string, std::string> legendary_action_spells{}; // action name → spell (in this creature's list) it casts
      // Lair actions offered on the initiative count-20 Lair turn (plans/archive/STRAHD_LAIR_PLAN.md):
      // named handlers in the GUI, e.g. ["Phase", "Doors", "Apparition", "Shadow Theft"].
      std::vector<std::string> lair_action_names{};

      // ── Condition Immunities (stat block) ───────────────────────────────
      // Canonical 5e condition names ("Charmed", "Poisoned", "Exhaustion", …). Enforced by
      // CombatEngine::conditionImmune at every engine path that applies a condition; the DM's
      // manual condition toggles (set_agent_conditions) bypass it on purpose.
      std::vector<std::string> condition_immunities{};
      [[nodiscard]] bool immuneToCondition(std::string_view name) const noexcept {
          return std::find(condition_immunities.begin(), condition_immunities.end(), name)
                 != condition_immunities.end();
      }

      int  weapon_mastery{0};                                    // # of Weapon Mastery properties known (>0 = feature active)
      int  crit_threshold{20};                                   // d20 roll >= this is a critical hit (default 20, Champion lowers it)
      int  superiority_die_size{8};                              // Battle Master: d8 at L3-9, d10 at L10+
      int  psionic_die_size{6};                                  // Psi Warrior: Psionic Energy die size (d6/d8/d10/d12 by level)
      int  arcane_shot_die_size{6};                              // Arcane Archer: Arcane Shot die (d6, d8 @ L10, d10 @ L15, d12 @ L18)
      std::vector<ArcaneShotOption> arcane_shot_options;         // Arcane Archer: known options (2/3/4/5/6 @ Fighter L3/7/10/15/18)
      int  bardic_inspiration_die{0};                            // Bard: SIZE of the held Bardic Inspiration die (0 = none; 6/8/10/12). One at a time; persists across turns until used or long rest.
      int  bardic_inspiration_die_size{6};                       // Bard: the die size this bard GRANTS (d6/d8/d10/d12 by level), set in initializeClassResources
      // ── Barbarian L20 Primal Champion ────────────────────────────────────────
      bool primal_champion_applied{false};                       // Primal Champion (L20): +4 STR/CON (capped at 25) applied; idempotent flag
      // ── Monk Phase 0 Features ────────────────────────────────────────────────
      bool monk_body_mind_applied{false};                        // Body and Mind (L20): +4 DEX/WIS (capped at 25) applied; idempotent flag
      int  unarmed_damage_override{-1};                          // Unarmed-strike damage-type override: -1 = none (Bludgeoning default), else a MagicDamage_t value. Set by Monk L6 Empowered Strikes (Force) and Elements L3 Elemental Attunement (chosen element). One field, last activation wins.
      // ── Barbarian L11 Relentless Rage ───────────────────────────────────────
      int  relentless_rage_dc{10};                               // Relentless Rage save DC (10 base, +5 per use in same Rage); reset on rage end
      int  sacred_weapon_bonus{0};                               // Paladin Oath of Devotion: Sacred Weapon attack bonus (0 = inactive)
      int  sacred_weapon_turns{0};                               // Sacred Weapon remaining duration in rounds (decrements at turn start)
      // ── Paladin Oath of Vengeance ───────────────────────────────────────────
      int  vow_of_enmity_target{-1};                             // L3 Vow of Enmity: target agent index (-1 = none). Grants Advantage on this paladin's attacks vs that creature while active.
      int  vow_of_enmity_turns{0};                               // Vow of Enmity remaining duration in rounds (decrements at turn start); 0 = inactive.
      int  avenging_angel_turns{0};                              // L20 Avenging Angel: rounds remaining (>0 = active: Fly 60 + hover; Frightful Aura in Aura of Protection). 10 min = 100 rounds; ticks at turn start.
      int  avenging_angel_prior_fly{0};                          // Avenging Angel: speed_fly snapshot before the grant, restored on expiry.
      // ── Paladin Oath of the Ancients ────────────────────────────────────────
      bool undying_sentinel_used{false};                         // L15 Undying Sentinel: the 1/long-rest drop-to-1-HP-and-heal has been used (reset on long rest).
      int  elder_champion_turns{0};                              // L20 Elder Champion: rounds remaining (>0 = active: regen 10/turn; enemies in aura have Disadvantage on saves vs your spells/CD). 1 min = 10 rounds; ticks at turn start.
      // ── Paladin Oath of Glory ───────────────────────────────────────────────
      int  living_legend_turns{0};                               // L20 Living Legend: rounds remaining (>0 = active: reaction save-reroll + once/turn Unerring Strike miss→hit). 10 min = 100 rounds; ticks at turn start.
      int  corona_of_light_turns{0};                             // Cleric Light Domain (L17): Corona of Light remaining duration in rounds (>0 = enemies in 60ft have Disadvantage on saves vs the caster's Fire/Radiant spells)
      int  innate_sorcery_turns{0};                              // Sorcerer Innate Sorcery: remaining duration in rounds (>0 = active: +1 spell DC, advantage on spell attacks)
      // ── Sorcerer Subclass Features ──────────────────────────────────────────
      bool draconic_hp_applied{false};                          // Draconic L3 Resilience HP bonus applied (idempotent flag); bonus = char_level (3 + (lvl-3))
      int  draconic_affinity_type{-1};                          // Draconic L6 Elemental Affinity: chosen MagicDamage_t index (0-9), -1 = none
      bool draconic_affinity_used_this_turn{false};             // Draconic L6 Elemental Affinity: CHA mod bonus already applied this turn; reset in beginTurn
      int  draconic_affinity_resist_turns{0};                  // Draconic L6 Elemental Affinity: resistance half — rounds remaining (>0 = chosen type has 0.5× multiplier). 1 hour → 600 rounds; ticks in beginTurn; on reaching 0 multiplier restores to 1.0.
      bool dragon_wings_active{false};                          // Draconic L14 Dragon Wings: fly speed granted (= walk speed); false until activated
      int  overchannel_uses{0};                                 // Evoker L14 Overchannel: times used since last Long Rest. 0 = the next use is free; each later use inflicts escalating Necrotic self-damage. Reset to 0 on Long Rest. (Transient per-rest state; not serialized.)
      int  trance_of_order_turns{0};                            // Clockwork L14 Trance of Order: rounds remaining (>0 = active: attacks vs you can't benefit from Advantage + you treat your own d20 of 9-or-lower as a 10 on D20 Tests). 1 min = 10 rounds; ticks in beginTurn.
      int  bastion_ward{0};                                     // Clockwork L6 Bastion of Law: pre-rolled d8 ward pool (= sum of (SP spent)d8). Absorbs damage BEFORE temp_hp at each damage site; decremented as it soaks. Persists until reused (overwrites) or a long rest (cleared in applyLongRest). 0 = no ward.
      int  revelation_in_flesh_turns{0};                        // Aberrant L14 Revelation in Flesh: rounds remaining (>0 = active: fly+hover, swim, truesight 60 ft / see invisible). 10 min = 100 rounds; ticks in beginTurn and reverts the granted speeds/truesight on expiry (and at long rest). 0 = inactive.
      int  revelation_prior_fly{0};                             // Revelation in Flesh: speed_fly snapshot before the grant, restored on expiry
      int  revelation_prior_swim{0};                            // Revelation in Flesh: speed_swim snapshot before the grant, restored on expiry
      int  revelation_prior_truesight{0};                       // Revelation in Flesh: truesight_range snapshot before the grant, restored on expiry
      int  mantle_majesty_turns{0};                              // Bard College of Glamour (L6) — Mantle of Majesty: "unearthly appearance" window in rounds (>0 = may re-cast Command as a Bonus Action with no slot; Command auto-fails for creatures Charmed by this bard). Tied to concentration on "Mantle of Majesty".
      int  majestic_presence_turns{0};                            // Bard College of Glamour (L14) — Unbreakable Majesty: "majestic presence" window in rounds (>0 = negates incoming attacks automatically like Shield, no reaction). Tied to concentration on "Unbreakable Majesty".
      bool majesty_checked_this_turn{false};                      // Unbreakable Majesty: per-turn gate — only check/negate once per turn
      int  majesty_disadv_save_vs{-1};                            // Unbreakable Majesty: success-rider; spell index whose save gets Disadvantage (TODO: full rider impl); -1 = none
      // Wild Magic Surge persistent effects (set by applyWildMagicSurgeEffect, tick at turn start)
      bool shield_active{false};                                 // Shield spell: +5 AC (via ac_temporary_modifications) until start of next turn + Magic Missile immunity
      int  wild_magic_shield_turns{0};                           // Band 2 (spectral shield): +2 AC (via ac_temporary_modifications) + Magic Missile immunity, in rounds
      int  wild_magic_regen_turns{0};                            // Band 3: regain 5 HP at the start of each of your turns, in rounds
      bool wild_magic_skip_next_turn{false};                     // Band 7: skip this agent's next turn
      bool wild_magic_extra_action{false};                       // Band 8: GUI grants one extra action this turn
      int  wild_magic_bonus_cast_turns{0};                       // Band 6: action-cast spells may be cast as a Bonus Action (GUI-enforced), in rounds
      int  wild_magic_teleport_bonus_turns{0};                   // Band 10: may teleport 20 ft as a Bonus Action each turn (GUI-enforced), in rounds
      int fiendish_resilience_type{-1};                          // Fiend L10: chosen damage type (0-9, ≠3), -1 = none
      std::deque<int> portent_dice{};                            // Diviner: portent d20 values, refilled on long rest
      std::vector<int> eldritch_invocations{};                   // Warlock invocation codes (see HAIKU_WARLOCK_PHASE3)
      bool fiendish_vigor_applied{false};                        // Fiendish Vigor (code 6): max-False-Life temp HP granted this combat
      [[nodiscard]] bool hasInvocation(int code) const noexcept {
          return std::find(eldritch_invocations.begin(), eldritch_invocations.end(), code)
                 != eldritch_invocations.end();
      }

      // Clockwork L14 Trance of Order: while active, treat any d20 of 9 or lower as a 10 on the
      // owner's own D20 Tests (attacks/saves). Apply to the KEPT die at each roll site, BEFORE
      // crit/fumble evaluation and gated on !auto_fail (an automatic-fail save must not be floored).
      // A no-op for any creature not a L14+ Clockwork Sorcerer in an active trance.
      [[nodiscard]] int applyTranceFloor(int d20) const noexcept {
          return (hasClass(CharacterClass::Sorcerer) &&
                  sorcerer_subclass == SorcererSubclass::ClockworkPath &&
                  classLevel(CharacterClass::Sorcerer) >= 14 && trance_of_order_turns > 0 && d20 < 10) ? 10 : d20;
      }

      // ── Feats ───────────────────────────────────────────────────────────
      // Canonical feat names a character has taken (e.g. "Tough", "Savage Attacker",
      // "Tavern Brawler", "Alert", "Lucky"). Mirrors the eldritch_invocations pattern.
      // Combat hooks query hasFeat(); one-time stat effects (Tough HP, Alert initiative
      // proficiency, Lucky points) are applied by addFeat() when a feat is first granted.
      std::vector<std::string> feats{};
      [[nodiscard]] bool hasFeat(const std::string& f) const noexcept {
          return std::find(feats.begin(), feats.end(), f) != feats.end();
      }

      // Truesight range in feet, folding in the Boon of Truesight epic boon (60 ft).
      // Queried at every read site instead of writing truesight_range so the boon
      // round-trips through save/load, which serializes feats but not raw sense
      // ranges (mirrors how Skulker/Blind Fighting are queried, not materialized).
      [[nodiscard]] int effectiveTruesightRange() const noexcept {
          return std::max(truesight_range, hasFeat("Boon of Truesight") ? 60 : 0);
      }

      // ── Spell Thief (Arcane Trickster Rogue L17) ────────────────────────
      // Spell names this caster currently CANNOT cast because an Arcane Trickster stole them with
      // Spell Thief (the caster failed the INT save). Checked at the top of executeSpell; cleared on
      // a long rest (RAW: the lock lasts 8 hours). The "the AT may now cast the stolen spell once"
      // half is deferred (flavor — needs spell-list mutation the GUI doesn't expose).
      std::vector<std::string> stolen_spell_names{};
      [[nodiscard]] bool spellIsStolen(const std::string& n) const noexcept {
          return std::find(stolen_spell_names.begin(), stolen_spell_names.end(), n)
                 != stolen_spell_names.end();
      }

      // ── Elemental Adept (general feat) ──────────────────────────────────
      // MagicDamage_t indices whose Resistance this caster's spells ignore (and whose damage dice
      // treat a 1 as a 2). The feat may be taken once per element (acid/cold/fire/lightning/thunder),
      // so this is a list. Chosen via the GUI element picker; serialized in the save's `feats` block.
      std::vector<int> elemental_adept_types{};
      [[nodiscard]] bool hasElementalAdeptType(int t) const noexcept {
          return hasFeat("Elemental Adept") &&
                 std::find(elemental_adept_types.begin(), elemental_adept_types.end(), t)
                     != elemental_adept_types.end();
      }

      // ── Boon of Irresistible Offense (epic boon) ────────────────────────
      // Which ability score the boon boosted (0 = STR, 1 = DEX). Overwhelming Strike
      // reads the LIVE score of this ability for the natural-20 bonus damage, so it
      // stores the choice (not the modifier). Only consulted when the actor
      // hasFeat("Boon of Irresistible Offense").
      int irresistible_offense_ability{0};

      // ── Lucky (Origin feat) ─────────────────────────────────────────────
      // Luck Points = proficiency bonus, regained on a Long Rest. Spent to grant
      // Advantage on a d20 Test (CombatEngine::spendLuckForAdvantage).
      int luck_points{0};
      int luck_points_max{0};

      // ── Boon of Fate (epic boon) ────────────────────────────────────────
      // Improve Fate: 1/short-or-long rest, roll 2d4 and apply ± to a D20 Test
      // (attack roll or saving throw) via the pending_roll_bonus_ path. Tracks
      // whether the single use has been spent since the last rest / combat start.
      // Available == hasFeat("Boon of Fate") && !boon_of_fate_used.
      bool boon_of_fate_used{false};

      // ── Mage Slayer (feat) — Guarded Mind ───────────────────────────────
      // On a failed INT/WIS/CHA save, succeed instead. 1/short-or-long rest, no reaction.
      // Offered in the OnSaveFail window (spell saves only). Available ==
      // hasFeat("Mage Slayer") && !guarded_mind_used.
      bool guarded_mind_used{false};

      // ── Species (2024 PHB / Ravenloft; SPECIES_PLAN.md D1) ──────────────
      // "" = none. The traits come from the kSpeciesTable entry (species.hpp). setSpecies()
      // folds them in and records what it changed in species_applied; a swap undoes that
      // record. A save restores `species` and `species_applied` directly, with the traits
      // already folded in; restoreSpecies() rebuilds the record for a save that predates it.
      std::string species{};
      SpeciesApplied species_applied{};
      // Sub-choices (D2), kept valid for the species by setSpecies() and the two setters:
      // the option ("" when the species has none), the size ("Small"/"Medium"; "" with no
      // species) and the ability its granted spells use (a SaveAbility_t ordinal, INT/WIS/CHA).
      std::string species_option{};
      std::string species_size{};
      int species_spell_ability{kSpeciesAbilityInt};
      // Granted spells (D3): always prepared, each with its own ability and its free casts
      // per Long Rest. The species' entries (source "species") are rebuilt by
      // syncSpeciesSpells(); other sources may add their own.
      std::vector<GrantedSpell> granted_spells{};

      // A grant is unlocked at its character level, or at its class level for a grant with
      // unlock_class (T7.6 Mystic Arcanum: Warlock level 11/13/15/17).
      [[nodiscard]] bool grantUnlocked(const GrantedSpell& g) const noexcept {
          return g.unlock_class >= 0
              ? classLevel(static_cast<CharacterClass>(g.unlock_class)) >= g.unlock_level
              : char_level >= g.unlock_level;
      }
      // The unlocked grant for `spell` (see grantUnlocked), else nullptr.
      [[nodiscard]] const GrantedSpell* grantedSpell(std::string_view spell) const noexcept {
          for (const auto& g : granted_spells)
              if (g.name == spell && grantUnlocked(g)) return &g;
          return nullptr;
      }
      // T7.6: `spell` is an unlocked Mystic Arcanum (cast once per Long Rest, never with a slot).
      [[nodiscard]] bool isArcanumSpell(std::string_view spell) const noexcept {
          for (const auto& g : granted_spells)
              if (g.name == spell && g.source == "arcanum" && grantUnlocked(g)) return true;
          return false;
      }
      [[nodiscard]] int grantedFreeMax(const GrantedSpell& g) const noexcept {
          return g.uses < 0 ? std::max(1, prof_bonus) : g.uses;
      }
      // Free casts left for `spell` (0 when it has none, or for a cantrip grant), summed over
      // every unlocked grant of it: two sources of one spell (a High Elf's Misty Step and Fey
      // Touched's) each give their own free cast.
      [[nodiscard]] int grantedFreeLeft(std::string_view spell) const noexcept {
          int left = 0;
          for (const auto& g : granted_spells)
              if (g.name == spell && grantUnlocked(g))
                  left += std::max(0, grantedFreeMax(g) - g.free_used);
          return left;
      }
      // Spend one free cast of `spell` from the first grant with one left; false (nothing
      // spent) when none is left.
      bool spendGrantedFree(std::string_view spell) noexcept {
          for (auto& g : granted_spells)
              if (g.name == spell && grantUnlocked(g)
                  && g.free_used < grantedFreeMax(g)) { ++g.free_used; return true; }
          return false;
      }
      void refillGrantedSpells() noexcept {
          for (auto& g : granted_spells) g.free_used = 0;
      }
      // Names of the unlocked granted spells, in list order (what the spell list should hold).
      [[nodiscard]] std::vector<std::string> unlockedGrantedSpellNames() const {
          std::vector<std::string> out;
          for (const auto& g : granted_spells)
              if (grantUnlocked(g)) out.push_back(g.name);
          return out;
      }
      // Rebuild the species' entries from kSpeciesSpellTable for the current species and
      // option, keeping free_used for a spell that stays. The ability is the species' pick
      // (INT/WIS/CHA). Entries from other sources are left alone.
      void syncSpeciesSpells() {
          std::vector<GrantedSpell> kept;
          std::vector<GrantedSpell> old_species;
          for (auto& g : granted_spells)
              (g.source == "species" ? old_species : kept).push_back(g);
          const SpeciesDef* d = speciesDef();
          if (d) {
              const int pick = (d->flags & kSpeciesSpellAbility) ? species_spell_ability : -1;
              for (const auto& e : kSpeciesSpellTable) {
                  if (e.species != d->name || (!e.option.empty() && e.option != species_option))
                      continue;
                  const int ab = e.ability >= 0 ? e.ability : pick;
                  GrantedSpell g{std::string(e.spell), "species", e.unlock_level, e.uses, 0, ab};
                  for (const auto& o : old_species)
                      if (o.name == g.name) g.free_used = o.free_used;
                  kept.push_back(std::move(g));
              }
          }
          granted_spells = std::move(kept);
      }
      [[nodiscard]] const SpeciesDef* speciesDef() const noexcept { return findSpecies(species); }
      // The species' traits with its option folded in (all zero with no species).
      [[nodiscard]] SpeciesTraits speciesTraitsNow() const noexcept {
          const SpeciesDef* d = speciesDef();
          return d ? speciesTraits(*d, species_option) : SpeciesTraits{};
      }
      [[nodiscard]] bool hasSpeciesFlag(std::uint32_t f) const noexcept {
          const SpeciesDef* d = speciesDef();
          return d && (d->flags & f);
      }
      // Condition-save Advantage (D5): condition names this creature has Advantage on saves
      // to avoid or end. Any source may add to the list; the species' own (Brave, Fey
      // Ancestry, Dwarven Resilience) are read from its flags and never stored here.
      std::vector<std::string> condition_save_adv{};
      [[nodiscard]] bool hasConditionSaveAdv(std::string_view cond) const noexcept {
          if (cond.empty()) return false;
          const SpeciesDef* d = speciesDef();
          if (d && speciesFlagCoversCondition(d->flags, cond)) return true;
          return std::find(condition_save_adv.begin(), condition_save_adv.end(), cond)
                 != condition_save_adv.end();
      }
      // Goliath Powerful Build: Advantage on the check to end the Grappled condition.
      [[nodiscard]] bool hasPowerfulBuild() const noexcept { return hasSpeciesFlag(kSpeciesPowerfulBuild); }
      [[nodiscard]] bool isDhampir() const noexcept { return hasSpeciesFlag(kSpeciesVampiricBite); }

      // ── SP4: Halfling, Orc, Human ──
      // Skillful (D12): one of kSpeciesSkills ("" = none picked). Read live by the skill
      // helpers above, so nothing is folded into the *_prof flags.
      std::string species_skill{};
      bool setSpeciesSkill(const std::string& skill) {
          if (skill.empty()) { species_skill.clear(); return true; }
          const SpeciesDef* d = speciesDef();
          for (auto k : d ? d->skillOptions() : std::span<const std::string_view>(kSpeciesSkills))
              if (k == skill) { species_skill = skill; return true; }
          return false;
      }
      // Orc Adrenaline Rush: uses spent since the last Short or Long Rest (PB uses).
      int adrenaline_rush_used{0};
      [[nodiscard]] int adrenalineRushRemaining() const noexcept {
          return hasSpeciesFlag(kSpeciesAdrenaline) ? std::max(0, prof_bonus - adrenaline_rush_used) : 0;
      }
      // Dragonborn Breath Weapon (D7): uses spent since the last Long Rest (PB uses), shared
      // by the Cone and Line spells through their resource_name.
      int breath_weapon_used{0};
      [[nodiscard]] int breathWeaponRemaining() const noexcept {
          return hasSpeciesFlag(kSpeciesBreathWeapon) ? std::max(0, prof_bonus - breath_weapon_used) : 0;
      }
      // Species pools a spell's resource_name may name: the uses left, or -1 when `name`
      // is not one (the caller then reads Stats::resources).
      [[nodiscard]] int speciesPoolLeft(std::string_view name) const noexcept {
          return name == kBreathWeaponPool ? breathWeaponRemaining() : -1;
      }
      bool spendSpeciesPool(std::string_view name, int cost) noexcept {
          if (name != kBreathWeaponPool || breathWeaponRemaining() < cost) return false;
          breath_weapon_used += cost;
          return true;
      }
      // Dragonborn Draconic Flight (D8, level 5): once per Long Rest; while rounds > 0 the
      // creature has a fly Speed equal to its Speed. fly_from is the fly Speed it had before,
      // put back when the flight ends (unless something else has changed it since).
      bool draconic_flight_used{false};
      int draconic_flight_rounds{0};
      int draconic_flight_fly_from{0};
      [[nodiscard]] bool canStartDraconicFlight() const noexcept {
          return hasSpeciesFlag(kSpeciesDraconicFlight) && char_level >= kDraconicFlightLevel
              && !draconic_flight_used && draconic_flight_rounds <= 0;
      }
      void startDraconicFlight() noexcept {
          draconic_flight_used     = true;
          draconic_flight_rounds   = kDraconicFlightRounds;
          draconic_flight_fly_from = speed_fly;
          speed_fly                = std::max(speed_fly, speed_walk);
      }
      // End it: the fly Speed goes back unless something has changed it since.
      void endDraconicFlight() noexcept {
          if (draconic_flight_rounds <= 0) return;
          draconic_flight_rounds = 0;
          if (speed_fly == std::max(draconic_flight_fly_from, speed_walk))
              speed_fly = draconic_flight_fly_from;
      }
      // Goliath Giant Ancestry (D9): uses spent since the last Long Rest (PB uses), shared
      // by every benefit of the one ancestry.
      int giant_ancestry_used{0};
      [[nodiscard]] GiantAncestry giantAncestry() const noexcept {
          return hasSpeciesFlag(kSpeciesGiantAncestry) ? giantAncestryOf(species_option)
                                                       : GiantAncestry::None;
      }
      [[nodiscard]] int giantAncestryRemaining() const noexcept {
          return giantAncestry() != GiantAncestry::None ? std::max(0, prof_bonus - giant_ancestry_used) : 0;
      }
      // Goliath Large Form (D6, level 5): once per Long Rest; while rounds > 0 the creature is
      // Large (a 2×2 footprint, set by CombatEngine) with +10 ft Speed and Advantage on Strength
      // checks. speed_added is the Speed it added, taken back when it ends.
      bool large_form_used{false};
      int large_form_rounds{0};
      int large_form_speed_added{0};
      [[nodiscard]] bool canStartLargeForm() const noexcept {
          return hasSpeciesFlag(kSpeciesLargeForm) && char_level >= kLargeFormLevel
              && !large_form_used && large_form_rounds <= 0;
      }
      [[nodiscard]] bool inLargeForm() const noexcept { return large_form_rounds > 0; }
      // Orc Relentless Endurance: spent since the last Long Rest.
      bool relentless_endurance_used{false};
      // Heroic Inspiration (D11): held or not; a PC holds at most one. A Human regains it
      // on each Long Rest; the DM may award it to anyone.
      bool heroic_inspiration{false};
      [[nodiscard]] bool hasLuck() const noexcept { return hasSpeciesFlag(kSpeciesLuck); }
      // Reborn Deathless Nature: Advantage on Death Saving Throws (with Durable, at both roll sites).
      [[nodiscard]] bool hasDeathSaveAdvantage() const noexcept {
          return hasFeat("Durable") || hasSpeciesFlag(kSpeciesDeathSaveAdv);
      }
      // Reborn Knowledge from a Past Life (MORE_SPECIES_PLAN.md D10): uses spent since the
      // last Long Rest (PB uses). Each adds 1d6 to an ability check that failed.
      int past_life_used{0};
      [[nodiscard]] int pastLifeRemaining() const noexcept {
          return hasSpeciesFlag(kSpeciesPastLife) ? std::max(0, prof_bonus - past_life_used) : 0;
      }
      // Bugbear Long-Limbed (D12) and Surprise Attack (D13).
      [[nodiscard]] bool hasLongLimbed() const noexcept { return hasSpeciesFlag(kSpeciesLongLimbed); }
      [[nodiscard]] bool hasSurpriseAttack() const noexcept { return hasSpeciesFlag(kSpeciesSurpriseAttack); }
      // Lupin Howl (D8): uses spent since the last Long Rest (PB uses).
      int howl_used{0};
      [[nodiscard]] int howlRemaining() const noexcept {
          return hasSpeciesFlag(kSpeciesHowl) ? std::max(0, prof_bonus - howl_used) : 0;
      }
      // Lupin Feral Pounce (D9): Unarmed Strikes deal Slashing, and a hit can also Shove.
      [[nodiscard]] bool hasFeralPounce() const noexcept { return hasSpeciesFlag(kSpeciesFeralPounce); }
      // Aasimar Healing Hands (MORE_SPECIES_PLAN.md D5): spent since the last Long Rest.
      bool healing_hands_used{false};
      [[nodiscard]] bool healingHandsAvailable() const noexcept {
          return hasSpeciesFlag(kSpeciesHealingHands) && !healing_hands_used;
      }
      // Aasimar Celestial Revelation (D6, level 3): once per Long Rest; while rounds > 0 the
      // form (kCelestialForm*) is active. fly_from is the fly Speed before Heavenly Wings, put
      // back when it ends unless something else has changed it since (as Draconic Flight).
      bool celestial_revelation_used{false};
      int celestial_revelation_rounds{0};
      int celestial_revelation_form{kCelestialFormNone};
      int celestial_revelation_fly_from{0};
      [[nodiscard]] bool canStartCelestialRevelation() const noexcept {
          return hasSpeciesFlag(kSpeciesCelestialRev) && char_level >= kCelestialRevelationLevel
              && !celestial_revelation_used && celestial_revelation_rounds <= 0;
      }
      [[nodiscard]] bool inCelestialRevelation() const noexcept { return celestial_revelation_rounds > 0; }
      [[nodiscard]] int celestialForm() const noexcept {
          return inCelestialRevelation() ? celestial_revelation_form : kCelestialFormNone;
      }

      // Fairy Flight (MORE_SPECIES_PLAN.md D11): fly Speed = walk Speed, except in Medium or
      // Heavy armor. armor_medium_heavy is kept by BattleMap::setAgentArmor (the minimum
      // dex_mod_cap over the worn pieces is 2 or less).
      bool armor_medium_heavy{false};
      // Re-derive the Fairy's fly Speed from walk Speed and armor. Leaves it alone when it no
      // longer holds what Fairy Flight last set (something else changed it since).
      void syncSpeciesFlight() noexcept {
          if (!hasSpeciesFlag(kSpeciesFairyFlight)) return;
          SpeciesApplied& a = species_applied;
          if (speed_fly != a.fly_to) return;
          speed_fly = armor_medium_heavy ? a.fly_from : std::max(a.fly_from, speed_walk);
          a.fly_to = speed_fly;
      }

      // Dhampir Vampiric Bite: empowerments (Drain / Strengthen) spent since the last Long
      // Rest; the pool is the Proficiency Bonus.
      int vampiric_bite_used{0};
      [[nodiscard]] int vampiricBiteRemaining() const noexcept {
          return isDhampir() ? std::max(0, prof_bonus - vampiric_bite_used) : 0;
      }
      // Strengthen: + this bonus to the next attack roll or ability check, for 10 rounds.
      int vampiric_strengthen_bonus{0};
      int vampiric_strengthen_turns{0};

      // Multiplier the species grants for `type` with nothing else in play (Trace of Undeath:
      // Necrotic 0.5). Effects that grant and later drop a resistance restore to this, not 1.0.
      [[nodiscard]] float speciesMagicMult(MagicDamage_t type) const noexcept {
          return speciesTraitsNow().resists(type) ? 0.5f : 1.0f;
      }

      // Swap species and/or option. `option` "" keeps the current option when it is valid
      // for the species, else takes the species' first; an unknown option does the same.
      // Re-sending the current species and option is a no-op (a hand edit survives).
      void setSpecies(const std::string& name, const std::string& option = "") {
          if (name == species && (option.empty() || option == species_option)) return;
          std::string next_option = option.empty() && name == species ? species_option : option;
          // Strip the old species: put back each field that still holds what it set.
          const SpeciesApplied& a = species_applied;
          if (a.speed_to != a.speed_from && speed_walk == a.speed_to) speed_walk = a.speed_from;
          if (a.darkvision_to != a.darkvision_from && darkvision_range == a.darkvision_to)
              darkvision_range = a.darkvision_from;
          for (std::size_t t = 0; t < magic_damage_multipliers.size(); ++t)
              if (((a.magic_resist_mask >> t) & 1u) && magic_damage_multipliers[t] == 0.5f)
                  magic_damage_multipliers[t] = 1.0f;
          save_advantage_mask &= ~a.save_advantage_bits;
          if (a.hp_bonus != 0) {
              hp_max = std::max(1, hp_max - a.hp_bonus);
              hp_cur = std::max(1, std::min(hp_max, hp_cur - a.hp_bonus));
          }
          if (a.perception_prof) perception_prof = false;
          if (a.fey) is_fey = false;
          if (a.fly_to != a.fly_from && speed_fly == a.fly_to) speed_fly = a.fly_from;
          species_applied = {};
          vampiric_bite_used = 0;
          vampiric_strengthen_bonus = 0;
          vampiric_strengthen_turns = 0;

          species = name;
          const SpeciesDef* d = speciesDef();
          normalizeSpeciesChoices(next_option);
          syncSpeciesSpells();
          if (!d) return;
          const SpeciesTraits tr = speciesTraits(*d, species_option);
          SpeciesApplied& n = species_applied;
          n.speed_from = speed_walk;
          speed_walk = std::max(speed_walk, tr.speed_walk);
          n.speed_to = speed_walk;
          n.darkvision_from = darkvision_range;
          darkvision_range = std::max(darkvision_range, tr.darkvision);
          n.darkvision_to = darkvision_range;
          for (std::size_t t = 0; t < magic_damage_multipliers.size(); ++t)
              if (tr.resists(static_cast<MagicDamage_t>(t)) && magic_damage_multipliers[t] > 0.5f) {
                  magic_damage_multipliers[t] = 0.5f;
                  n.magic_resist_mask |= 1u << t;
              }
          n.save_advantage_bits = tr.save_advantage_bits & ~save_advantage_mask;
          save_advantage_mask |= tr.save_advantage_bits;
          if ((tr.flags & kSpeciesKeenSenses) && !perception_prof) {
              perception_prof = true;
              n.perception_prof = true;
          }
          if (d->creature_type == SpeciesCreatureType::Fey && !is_fey) {
              is_fey = true;
              n.fey = true;
          }
          n.fly_from = n.fly_to = speed_fly;
          syncSpeciesFlight();
          syncSpeciesHp();
          if (tr.flags & kSpeciesHeroic) heroic_inspiration = true;   // a new Human starts with it
      }

      // Dwarven Toughness: keep the folded-in HP bonus equal to the character level. The
      // Stats dialog calls this after a level change; setSpecies() calls it on apply.
      // hp_max (and hp_cur) move by the difference, so re-running it is a no-op.
      void syncSpeciesHp() {
          const int want = hasSpeciesFlag(kSpeciesToughness) ? std::max(0, char_level) : 0;
          const int delta = want - species_applied.hp_bonus;
          if (delta == 0) return;
          hp_max = std::max(1, hp_max + delta);
          hp_cur = std::max(1, std::min(hp_max, hp_cur + delta));
          species_applied.hp_bonus = want;
      }

      // Bring option, size and spell ability in line with the species (D2): keep each that is
      // valid, else take the default. `option` is the requested pick ("" = the default).
      void normalizeSpeciesChoices(const std::string& option) {
          const SpeciesDef* d = speciesDef();
          if (!d) { species_option.clear(); species_size.clear(); return; }
          if (d->options.empty())        species_option.clear();
          else if (d->hasOption(option)) species_option = option;
          else                           species_option = std::string(d->options.front());
          if (!d->allowsSize(speciesSizeBit(species_size)))
              species_size = std::string(speciesSizeName(d->defaultSize()));
          if (species_spell_ability < kSpeciesAbilityInt || species_spell_ability > kSpeciesAbilityCha)
              species_spell_ability = kSpeciesAbilityInt;
      }
      // Pick a size the species allows ("Small"/"Medium"); false (unchanged) otherwise.
      bool setSpeciesSize(const std::string& size) {
          const SpeciesDef* d = speciesDef();
          if (!d || !d->allowsSize(speciesSizeBit(size))) return false;
          species_size = size;
          return true;
      }
      // Pick the granted-spell ability (INT 3 / WIS 4 / CHA 5); false (unchanged) otherwise,
      // including for a species without the choice.
      bool setSpeciesSpellAbility(int ability) {
          const SpeciesDef* d = speciesDef();
          if (!d || !(d->flags & kSpeciesSpellAbility)) return false;
          if (ability < kSpeciesAbilityInt || ability > kSpeciesAbilityCha) return false;
          species_spell_ability = ability;
          for (auto& g : granted_spells)
              if (g.source == "species") g.ability = ability;
          return true;
      }

      // Load a save that names `species` but carries no species_applied (written before D1).
      // The traits are already folded in, except Darkvision, which the agent JSON does not
      // save; re-derive it, and rebuild the record as the species applied to a plain stat
      // block (Speed 30, no Darkvision, no resistance) so a later swap can strip it.
      // `option` is the saved pick (it decides Drow Darkvision and the Draconic / Fiendish
      // resistance). Dwarven Toughness HP is in the saved hp_max; a save without the record
      // predates Dwarves, so none is recorded. Keen Senses' perception_prof is not in the
      // agent JSON either and is re-derived here, like Darkvision.
      void restoreSpecies(const std::string& name, const std::string& option = "") {
          species = name;
          species_applied = {};
          const SpeciesDef* d = speciesDef();
          normalizeSpeciesChoices(option);
          syncSpeciesSpells();
          if (!d) return;
          const SpeciesTraits tr = speciesTraits(*d, species_option);
          SpeciesApplied& n = species_applied;
          darkvision_range = std::max(darkvision_range, tr.darkvision);
          n.speed_from = n.speed_to = speed_walk;
          if (tr.speed_walk > 30 && speed_walk == tr.speed_walk) n.speed_from = 30;
          n.darkvision_from = n.darkvision_to = darkvision_range;
          if (darkvision_range == tr.darkvision) n.darkvision_from = 0;
          for (std::size_t t = 0; t < magic_damage_multipliers.size(); ++t)
              if (tr.resists(static_cast<MagicDamage_t>(t))) {
                  if (magic_damage_multipliers[t] > 0.5f) magic_damage_multipliers[t] = 0.5f;
                  if (magic_damage_multipliers[t] == 0.5f) n.magic_resist_mask |= 1u << t;
              }
          n.save_advantage_bits = tr.save_advantage_bits & ~save_advantage_mask;
          save_advantage_mask |= tr.save_advantage_bits;
          if ((tr.flags & kSpeciesKeenSenses) && !perception_prof) {
              perception_prof = true;
              n.perception_prof = true;
          }
          // Fey type and Fairy Flight are saved folded in (is_fey, speed_fly): record them as
          // this species' doing. A Fairy's saved fly Speed equal to its walk Speed is Flight's.
          if (d->creature_type == SpeciesCreatureType::Fey) {
              is_fey = true;
              n.fey = true;
          }
          n.fly_from = n.fly_to = speed_fly;
          if ((tr.flags & kSpeciesFairyFlight) && speed_fly == speed_walk) n.fly_from = 0;
      }

      // Grant a feat and apply its one-time stat-derived effects. Call AFTER ability
      // scores, level, and prof_bonus are set (the GUI assigns feats at the end of
      // configuration). Restoring from a save sets the `feats` list directly instead —
      // hp_max/luck_points are persisted with the bonus already folded in, so re-applying
      // here would double-count. No-op if the feat is already present.
      void addFeat(const std::string& name) {
          if (hasFeat(name)) return;
          feats.push_back(name);
          if (name == "Tough") {
              const int bonus = 2 * char_level;   // +2 HP per character level
              hp_max += bonus;
              hp_cur += bonus;
          } else if (name == "Alert") {
              initiative_prof = true;             // add prof_bonus to initiative rolls
          } else if (name == "Lucky") {
              luck_points_max = prof_bonus;
              luck_points     = prof_bonus;
          }
      }

      // Helper: get resource by name (returns nullptr if not found)
      [[nodiscard]] Resource* getResource(const std::string& name) noexcept {
        auto it = resources.find(name);
        return (it != resources.end()) ? &it->second : nullptr;
      }

      // Helper: const version
      [[nodiscard]] const Resource* getResource(const std::string& name) const noexcept {
        auto it = resources.find(name);
        return (it != resources.end()) ? &it->second : nullptr;
      }

      // Apply ONE class's resources without clearing the resource map first. This is
      // the multiclass-safe body: it accumulates into whatever is already present.
      // (Implemented in class_resources.cpp.) Single-class callers use initializeClassResources.
      void applyClassResources(CharacterClass cls, int level);

      // Initialize class resources for a SINGLE class: clears the map, then applies
      // that class's body. Unchanged behavior/signature from before Phase 4.
      void initializeClassResources(CharacterClass cls, int level);

      // Initialize class resources for ALL classes in class_levels (multiclass merge,
      // MULTICLASSING_PLAN.md Phase 4). Clears once, then applies each populated
      // class's body so resources ACCUMULATE (Rage + Second Wind + …). Extra Attack
      // does not stack: num_attacks is the max any one class grants, never a sum.
      void initializeMulticlassResources();

      // Long rest: restore spell slots + all resources
      void restore_resources_long_rest() {
        restore_spell_slots();
        for (auto& [name, res] : resources) {
          res.restore_long_rest();
        }
        luck_points = luck_points_max;   // Lucky feat: Luck Points regained on a Long Rest
        boon_of_fate_used = false;        // Boon of Fate: the once-per-rest use refreshes
        guarded_mind_used = false;        // Mage Slayer Guarded Mind
        vampiric_bite_used = 0;           // Dhampir Vampiric Bite: all uses regained on a Long Rest
        adrenaline_rush_used = 0;         // Orc Adrenaline Rush
        relentless_endurance_used = false; // Orc Relentless Endurance
        breath_weapon_used = 0;           // Dragonborn Breath Weapon
        draconic_flight_used = false;     // Dragonborn Draconic Flight
        giant_ancestry_used = 0;          // Goliath Giant Ancestry
        large_form_used = false;          // Goliath Large Form
        past_life_used = 0;               // Reborn Knowledge from a Past Life
        howl_used = 0;                    // Lupin Howl
        healing_hands_used = false;       // Aasimar Healing Hands
        celestial_revelation_used = false; // Aasimar Celestial Revelation
        if (hasSpeciesFlag(kSpeciesHeroic)) heroic_inspiration = true;   // Human Resourceful
      }

      // Short rest: restore some resources (e.g., Focus Points for Monk)
      void restore_resources_short_rest() {
        // Warlock Pact Magic slots recharge on a short rest as well as a long rest.
        if (get_caster_type(character_class) == CasterPact)
          restore_spell_slots();
        for (auto& [name, res] : resources) {
          res.restore_short_rest();
        }
        boon_of_fate_used = false;        // Boon of Fate: recharges on a short rest too
        guarded_mind_used = false;        // Mage Slayer Guarded Mind: short or long rest
        adrenaline_rush_used = 0;         // Orc Adrenaline Rush: regained on a Short Rest too
      }

      // Called at end of turn to tick down duration-based resources
      void tick_resource_durations() {
        for (auto& [name, res] : resources) {
          res.tick_duration();
        }
      }

    private:
      // Ability modifier: floor((score - 10) / 2), matching D&D integer rules.
      [[nodiscard]] static int _mod(int score) noexcept {
        int m = (score - 10) / 2;
        if (score < 10 && (score - 10) % 2 != 0) --m; // round toward -∞
        return m;
      }

      [[nodiscard]] int _dc(int score, bool proficient) const noexcept {
        return 8 + (proficient ? prof_bonus : 0) + _mod(score);
      }
    };

    struct Conditions {


      // Conditions:
      bool dashing{false};       // double movement speed
      bool dodging{false};       // attacks against have disadvantage, advantage on DEX saves
      bool disengaging{false};   // does not provoke opportunity attacks
      bool action_used{false};   // the Action already spent this turn (the GUI's economy flag; the engine stores it, it doesn't enforce it)
      bool reaction_used{false}; // reaction already used this turn
      bool reactions_denied{false}; // cannot take ANY reaction (incl. opportunity attacks) until the source's next turn (Balor Lightning Blade). Session-only; keyed to the source via a caster-ticked condition. Distinct from reaction_used so the target's own beginTurn reset can't restore reactions early.
      bool hidden{false};        // enemies cannot detect; attacks from hiding have advantage
      bool invisible{false};     // enemies cannot see this agent (pierced by Truesight/Blindsight)
      bool invisible_persists_on_action{false}; // Greater Invisibility: does NOT end on attack/cast (else Invisibility ends after the actor attacks/deals damage/casts)
      bool attacked_while_invisible{false}; // set when an attack ends this agent's Invisibility (per-turn); gates Thief Supreme Sneak (Stealth Attack)
      bool incapacitated{false}; // cannot act, movement speed 0
      bool sanctuary_active{false}; // warded by the Sanctuary spell: any creature targeting this one with an attack or damaging spell must make a WIS save or lose the attack/spell. Ends when the warded creature attacks, casts a spell, or deals damage.
      int  sanctuary_dc{0};         // WIS save DC an attacker must beat to target the Sanctuary-warded creature (the caster's spell save DC)
      bool concentrating{false}; // concentrating on a spell; breaks on damage CON save failure
      std::string concentrating_on{}; // name of the spell being concentrated on
      // Call Lightning (5c.5): while concentrating on it, the stored storm. call_lightning_slot is the
      // level the spell was cast at (0 = no storm); col/row the cloud's centre (the first bolt's point).
      // A later Action may call another bolt within 60 ft of it (SpellAction::rebolt).
      int  call_lightning_slot{0};
      int  call_lightning_col{-1};
      int  call_lightning_row{-1};
      bool has_advantage{false};   // advantage on attack rolls, ability checks, saving throws
      bool has_disadvantage{false}; // disadvantage on attack rolls, ability checks, saving throws
      bool paralyzed{false};     // cannot move, speed 0, auto-fail STR/DEX saves, attacks have advantage and auto-crit within 5ft
      bool blinded{false};       // cannot see; attack rolls against have advantage, own attacks have disadvantage
      bool deafened{false};      // cannot hear; auto-fail ability checks requiring hearing
      bool stunned{false};       // cannot act, auto-fail STR/DEX saves, attacks have advantage
      bool prone{false};         // crawling only, disadvantage on attacks; advantage for attackers within 5ft
      bool charmed{false};       // cannot attack the charmer or target with damaging abilities
      int  charmed_by{-1};       // index of the creature that Charmed this one (-1 = none / unknown source). Set when a spell applies Charmed; used by Mantle of Majesty (Command auto-fails for a creature Charmed by the casting bard).
      // Power Word Pain (T7.1): Charmed (charmed is set too), Speed at most 10 ft, Disadvantage on
      // D20 Tests other than CON saves, and a CON save before casting a spell (a failure wastes the
      // spell and the action, not the slot). Set by the "Pained" condition, cleared with it.
      bool pained{false};
      bool frightened{false};    // disadvantage on attacks/checks when source in LOS; cannot move closer to source
      bool slipped_this_turn{false}; // slipped on ice/grease this turn; cannot use action/bonus action
      bool restrained{false};     // speed drops to 0, attacks have disadvantage, attacks against have advantage
      bool netted{false};         // Restrained by a thrown Net: no duration — it lasts "until it escapes" (CombatEngine::escapeNet, a DC net_escape_dc STR check by the target or a creature within 5 ft). Kept alongside `restrained` so an unrelated Restrained effect expiring cannot free a netted creature.
      int  net_escape_dc{10};     // DC of the STR (Athletics) check to cut/wriggle free of the Net
      bool speed_zeroed{false};   // SpeedZero weapon rider (Giant Insect Web Bolt): Speed 0 until the source's next turn starts. Set/cleared by the tracked "SpeedZero" condition (caster-ticked), so NOT reset in turn().
      bool forcecaged{false};     // Forcecage: trapped in place (Speed 0 → canAgentMove false) but NOT Incapacitated — the creature can still act, attack, and cast. Persists for the spell's duration (NOT a per-turn transient, so it is NOT reset in turn()); cleared in clearSpellConditionEffect on any end path, or immediately when the creature teleports free (teleportAgent). A caged creature may teleport out only by first succeeding on a CHA save vs forcecage_dc.
      int  forcecage_dc{0};       // Forcecage: CHA save DC (caster's spell save DC) to teleport out of the cage.
      bool forcecage_sealed{false}; // Forcecage BOX form (10-ft solid cube) rather than the Cage (20-ft barred): a two-way seal. The occupant can't attack or cast at anything outside (only a CHA-saved teleport escapes — non-teleport actions are blocked), AND nothing outside can attack, target, or affect the occupant (attacks/harmful spells/AoEs between inside and outside are blocked, like a wall). Set alongside forcecaged for the Box form only; cleared with it.
      bool untouchable{false};    // DM-set "Untouchable" (Etherealness, Strahd phased into a wall/floor): a two-way seal like
                                  // forcecage_sealed, against EVERYONE not also untouchable. It can't attack, target, perceive or
                                  // affect anyone across the seal, nor they it; it makes and provokes no opportunity attacks and
                                  // blocks no one's movement. It keeps its initiative turn and Legendary Action offers. Set and
                                  // cleared only by the DM (right-click → Conditions); NOT reset in turn().
      bool burning{false};        // Burning [Hazard] (Alchemist's Fire): 1d4 Fire at the start of each of its turns until extinguished (CombatEngine::extinguishBurning — an action: drop Prone and roll on the ground)
      bool poisoned{false};      // disadvantage on attack rolls and ability checks
      bool petrified{false};     // incapacitated, speed 0, resistance to all damage (0.5x), immune to poisoned, auto-fail STR/DEX saves, advantage on attacks
      bool time_stop{false};     // Time Stop (SP7, D10): this creature is the caster; time is stopped for everyone else.
      int  time_stop_turns{0};   //   extra turns still to come (endTurn counts them down; CombatEngine::endTimeStop clears both)
      bool time_frozen{false};   // Time Stop: no time passes for this creature, so it takes no reactions (canTakeReaction)
      bool wind_walk{false};     // Wind Walk (SP3, D7): this gaseous form is the spell's cloud form (Fly 300); gaseous_form is set too.
                                 // Ended by a free click (CombatEngine::endWindWalk) or the spell's 8 hours; cleared with gaseous_form.
      bool gaseous_form{false};  // Gaseous Form / vampire Misty Escape: fly-only (Speed 20), can't attack or cast, Resistance to Bludgeoning/Piercing/Slashing (Immunity if is_vampire), immune to Prone. Session-only transient; endGaseousForm restores the pre-cast speeds + physical multipliers snapshotted by ConditionTracker (condition_tracker.hpp).
      bool unconscious{false};   // incapacitated, prone, speed 0, attacks have advantage, auto-fail STR/DEX saves, auto-crit within 5ft
      bool dead{false};          // character is dead (permanent until revived by magic)
      int death_save_successes{0}; // successful death saves (0-3); at 3, character stabilizes
      int death_save_failures{0};  // failed death saves (0-3); at 3, character dies
      bool stabilized{false};    // no longer rolling death saves
      bool grappled{false};                 // creature is currently grappled
      int grappler_idx{-1};                 // index of creature doing the grappling (-1 = none)
      int grapple_escape_dc{10};            // DC to escape grapple
      int grapple_range_ft{5};              // range at which grapple is broken if exceeded
      int exhaustion_level{0};              // exhaustion level (0-6; 6 = death)
      bool raging{false};                   // Barbarian is currently in Rage
      bool lion_aura_active{false};         // Wild Heart L14 Lion power: while raging, enemies within 5 ft have Disadvantage attacking anyone but this barbarian (or another lion-active barbarian). Set on Rage activation, cleared on Rage end.
      bool rage_of_gods_active{false};      // Zealot L14 Rage of the Gods: divine-warrior form active (fly+hover, resist Necrotic/Psychic/Radiant, Revivification reaction). Set by activateRageOfTheGods, cleared on Rage end / 0 HP.
      bool world_tree_long_teleport_used{false}; // World Tree L14 Travel along the Tree: the 150-ft (vs 60-ft) teleport upgrade is once per Rage. Reset on Rage activation, cleared on Rage end.
      bool retaliation_available{false};    // Berserker L10 Retaliation: an enemy within 5 ft damaged this barbarian; may spend a reaction to make one melee attack back (set on the DEFENDER).
      int  retaliation_target_idx{-1};      // Berserker L10 Retaliation: index of the creature that damaged this barbarian (the legal Retaliation target).
      bool reckless_attack{false};          // Barbarian declared Reckless Attack this turn
      bool reckless_reroll_available{false}; // Barbarian missed; GUI may offer a post-hoc reckless reroll
      bool heroic_reroll_available{false};   // missed with Heroic Inspiration held; GUI may offer the reroll (D11)
      bool riposte_available{false};        // Battle Master was missed by a melee attack; may Riposte (set on the DEFENDER)
      bool sentinel_guard_available{false}; // Sentinel feat (Guardian): an adjacent enemy attacked an ally; a nearby Sentinel may guard (set on the ATTACKER)
      bool soul_of_vengeance_available{false}; // Paladin Oath of Vengeance L15 Soul of Vengeance: a creature under a paladin's Vow of Enmity just attacked; that paladin may react-strike it (set on the ATTACKER)
      bool inspiring_smite_used{false};     // Paladin Oath of Glory L3 Inspiring Smite: already distributed temp HP this turn (once per Divine Smite); reset at turn start
      bool unerring_strike_used{false};     // Paladin Oath of Glory L20 Living Legend: the once-per-turn Unerring Strike (weapon miss→hit) has fired this turn; reset at turn start
      bool peerless_aim_used{false};        // Boon of Combat Prowess (Peerless Aim): the once-per-turn miss→hit has fired; reset at turn start ("until the start of your next turn")
      bool peerless_aim_available{false};   // Boon of Combat Prowess: this missed attack can be turned into a hit (deferred flag; GUI-offered for PCs, auto for NPCs)
      bool blink_steps_available{false};    // Boon of Dimensional Travel (Blink Steps): armed right after the Attack/Magic action; the actor may teleport ≤30 ft to a visible empty cell (consumed on teleport; reset at turn start)
      bool colossus_slayer_used{false};     // Hunter L3 Colossus Slayer: +1d8 already applied this turn (once/turn)
      bool horde_breaker_available{false};  // Hunter L3 Horde Breaker: a weapon hit can grant an extra attack vs an adjacent creature (GUI prompt)
      bool horde_breaker_used{false};       // Hunter L3 Horde Breaker already used this turn (once/turn)
      int  horde_breaker_origin{-1};        // Horde Breaker: the original target of the attack that armed it (the extra attack hits a creature within 5 ft of it)
      int  horde_breaker_weapon{-1};        // Horde Breaker: the weapon slot of that attack ("the same weapon")
      std::vector<int> attacked_this_turn{}; // creatures this agent has made an attack against this turn (Horde Breaker: "that you haven't attacked this turn")
      int  shd_resist_magic_mask{0};        // Hunter L15 Superior Hunter's Defense: bit t = Resistance to MagicDamage_t t until the end of the current turn
      int  shd_resist_physical_mask{0};     // ... and bit t = Resistance to PhysicalDamage_t t (both cleared as the next turn begins)
      bool superior_prey_used{false};       // Hunter L11 Superior Hunter's Prey: HM-damage splash already applied this turn (once/turn)
      bool bestial_fury_used{false};        // Beast Master L11 Bestial Fury: companion's HM-marked Force splash already applied this turn (once/turn)
      bool companion_commanded{false};      // Beast Master: this Ranger spent a Bonus Action commanding its Primal Companion this turn (its next turn may take any action); cleared as the Ranger's next turn begins
      int  beast_strikes_left{0};           // Beast Master: Beast's Strikes still owed by the attack the Ranger gave up this turn (1, or 2 with Bestial Fury)
      bool fey_dreadful_strikes_used{false}; // Fey Wanderer L3 Dreadful Strikes Psychic rider already applied this turn (once/turn)
      std::vector<int> multiattack_def_hit_by{}; // Hunter L7 Multiattack Defense: indices of creatures that hit me this turn (their other attacks vs me get Disadvantage)
      bool dreadful_strike_available{false}; // Gloom Stalker: this weapon hit may take Dreadful Strike (GUI prompt / NpcDriver)
      bool dreadful_strike_used{false};     // Gloom Stalker: Dreadful Strike already used this turn (once/turn)
      int  dreadful_strike_target{-1};      // the creature the offered (or just-landed) Dreadful Strike hit
      int  dreadful_strike_weapon{-1};      // that hit's weapon slot (Sudden Strike uses "the same weapon")
      bool stalkers_flurry_pending{false};  // Gloom Stalker L11: Dreadful Strike just landed — Sudden Strike / Mass Fear / neither
      bool sudden_strike_available{false};  // Gloom Stalker L11 Stalker's Flurry: Sudden Strike chosen — one free extra attack is armed
      bool berserker_frenzy_used{false};    // Berserker Frenzy bonus already applied this turn
      bool vitality_used_this_turn{false};  // World Tree Vitality of the Tree turn-start grant used this turn
      bool branches_speed_zeroed{false};    // World Tree Branches of the Tree: target's Speed is 0 until the end of THIS turn (set on a failed save, cleared in turn())
      bool brutal_strike_used_this_turn{false}; // Brutal Strike effect already used this turn
      bool brutal_strike_declared{false};   // Brutal Strike declared for the next eligible attack roll: it forgoes Reckless Advantage (2024 RAW)
      bool zealot_divine_fury_used{false};  // Zealot Divine Fury bonus already applied this turn
      bool keeper_of_souls_pending{false};  // Grave Domain Keeper of Souls: an enemy died within 60 ft and the GUI owes this cleric the heal prompt
      bool celestial_revelation_dmg_used{false}; // Aasimar Celestial Revelation (D6): the once-per-turn extra damage already dealt this turn
      int  howled_by{-1};                   // Lupin Howl (D8): index of the howling Lupin (-1 = none). Disadvantage on attack rolls and saves; ends at the start of that Lupin's next turn (mirrors grave_cursed_by)
      int  grave_cursed_by{-1};             // Grave Domain Path to the Grave: index of the cursing cleric (-1 = not cursed). Disadvantage on attack rolls and saves; ends at the start of that cleric's next turn
      int  pull_of_death_turn{-1};          // Grave Domain Pull of Death: ctx_.turnCounter_ of the turn it was last used (once per turn, any turn)
      int  thrall_psychic_turn{-1};         // Create Thrall (GOO Warlock L14): ctx_.turnCounter_ of the turn this Aberration last dealt its Hex Psychic rider (once per turn, any turn)
      bool fanatical_focus_used{false};     // Zealot Fanatical Focus reroll already used this Rage
      bool brutal_strike_available{false};  // Brutal Strike can be used this attack
      bool hamstrung{false};                // Hamstring Blow effect: speed -15ft (expires start of next turn)
      int sundering_target_idx{-1};         // Sundering Blow: +5 to hit vs this target (expires start of next turn)
      bool staggered_next_save{false};      // Staggering Blow: disadvantage on next save
      bool radiant_soul_used{false};        // Celestial L6: Radiant Soul bonus damage already used this turn
      bool sneak_attack_used{false};        // Rogue: Sneak Attack already applied this turn (once per turn)
      bool cunning_strike_available{false}; // Rogue: a qualifying hit can apply Sneak Attack / Cunning Strike this attack
      bool steady_aim{false};               // Rogue L3: Steady Aim grants advantage on the next attack this turn
      bool stunning_strike_available{false}; // Monk: a qualifying unarmed hit can apply Stunning Strike this attack
      bool stunning_strike_used{false};     // Monk: Stunning Strike already applied this turn (once per turn)
      bool stunning_strike_slowed{false};   // Stunning Strike, saved: Speed halved until the start of the Monk's next turn (caster-ticked "StunningStrikeSaved"; initMovement halves the budget)
      bool stunning_strike_exposed{false};  // Stunning Strike, saved: the next attack roll against this creature has Advantage (consumed by that roll; lapses at the Monk's next turn)
      bool addled{false};                   // Open Hand Technique, Addle: can't make Opportunity Attacks until the start of its next turn (cleared in Agent::turn)
      bool open_hand_rider_available{false}; // Monk Open Hand: a Flurry hit can apply Open Hand Technique (Addle / Push / Topple)
      bool open_hand_rider_used{false};     // Monk Open Hand: rider already applied this turn (once per turn)
      bool quivering_palm_available{false}; // Monk Open Hand L17: an unarmed hit can plant Quivering Palm vibrations this attack
      bool fleet_step_used{false};          // Monk Open Hand L11 Fleet Step: the free Step of the Wind (no Focus / no Bonus Action) has been used this turn
      bool divine_strike_available{false};  // Cleric L7: a weapon hit can apply Divine Strike this attack
      bool divine_strike_used{false};       // Cleric L7: Divine Strike already applied this turn (once per turn)
      bool psionic_strike_available{false}; // Psi Warrior L3: a hit can apply Psionic Strike this attack
      bool psionic_strike_used{false};      // Psi Warrior L3: Psionic Strike already applied this turn (once per turn)
      bool arcane_shot_available{false};    // Arcane Archer L3: a ranged weapon hit can apply an on-hit Arcane Shot option this attack
      bool arcane_shot_used{false};         // Arcane Archer L3: an Arcane Shot was already used this turn (once per turn)
      bool psychic_blades_available{false}; // College of Whispers L3: this weapon hit (on the bard's turn) may take Psychic Blades
      bool psychic_blades_used{false};      // College of Whispers L3: Psychic Blades already used this turn (once per round, on its turn)
      bool curving_shot_available{false};   // Arcane Archer L7: this ranged miss can be rerolled at another creature (Curving Shot)
      bool hand_of_harm_available{false};   // Warrior of Mercy L3: a qualifying unarmed hit can apply Hand of Harm this attack
      bool elemental_attunement_move_available{false}; // Warrior of the Elements L3: an unarmed hit while Elemental Attunement is active can push/pull the target 10 ft (per-turn eligibility; the push/pull direction is a player choice)
      bool hand_of_harm_used{false};        // Warrior of Mercy L3: Hand of Harm already used this turn (once; L11 lifts the limit to once per target)
      int  hand_of_harm_last_target{-1};    // Warrior of Mercy L11: index of the last creature struck by Hand of Harm this turn (can't reuse on the same target)
      bool grappler_punch_grab_available{false}; // Grappler feat: an Unarmed-Strike hit (Attack action) can also Grapple this attack
      bool grappler_punch_grab_used{false};      // Grappler feat: Punch-and-Grab already used this turn (once per turn)
      bool feral_pounce_available{false};        // Lupin Feral Pounce (D9): an Unarmed-Strike hit (Attack action, own turn) can also Shove
      bool feral_pounce_used{false};             // Lupin Feral Pounce: already used this turn (once per turn)
      bool shield_bash_available{false};         // Shield Master (2024): this melee-weapon hit (Attack action, own turn, target within 5 ft, Shield held) may Shield Bash
      bool shield_bash_used{false};              // Shield Master: Shield Bash already used this turn (once per turn)
      int  shield_bash_target{-1};               // Shield Master: the creature the qualifying hit struck
      bool charge_attack_available{false};       // Charger (2024): this melee hit (Attack action, own turn) ended a straight 10-ft+ approach to the target
      bool charge_attack_used{false};            // Charger: Charge Attack already used this turn (once per turn)
      int  charge_attack_target{-1};             // Charger: the creature the qualifying hit struck
      bool charge_attack_crit{false};            // Charger: the qualifying hit was a Critical Hit (the +1d8 doubles)
      int  charge_attack_phys{-1};               // Charger: the hit's first physical damage type (PhysicalDamage_t), -1 if none
      bool divine_smite_available{false};   // Paladin: a melee/unarmed hit can apply Divine Smite this attack
      bool divine_smite_used{false};        // Paladin: Divine Smite already used this turn (bonus action, once per turn)
      bool eldritch_smite_available{false}; // Warlock (Eldritch Smite, inv 15): a pact-weapon hit can expend a pact slot this attack
      bool eldritch_smite_used{false};      // Warlock: Eldritch Smite already used this turn (once per turn)
      bool hurl_through_hell_available{false}; // Fiend Warlock L14: this attack-roll hit may Hurl Through Hell (applyHurlThroughHell)
      int  hurl_through_hell_turn{-1};      // Hurl Through Hell: ctx_.turnCounter_ of the turn it was last tried (once per turn, any turn)
      bool lifedrinker_available{false};    // Warlock (Lifedrinker, inv 16): this pact-weapon hit may take Lifedrinker (applyLifedrinkerEffect)
      bool lifedrinker_used{false};         // Warlock (Lifedrinker, inv 16): already taken this turn (once per turn)
      bool war_magic_used{false};           // Eldritch Knight: War Magic substitution already used this Attack action (once per Attack action; reset when a fresh action-attack sequence seeds — Action Surge permits another)
      int  eldritch_strike_by{-1};          // Eldritch Knight L10: this creature (the target of an EK weapon hit) has disadvantage on its next save vs a spell cast by agent index eldritch_strike_by; -1 = none. One-shot: consumed at the save site (RAW window simplified — see known_limitations)
      bool guided_strike_available{false};  // War Cleric: this missed attack can be nudged to a hit (+10)
      bool restore_balance_miss_available{false}; // Clockwork Sorcerer ally: this disadvantaged miss can have its Disadvantage cancelled (raise d20 → d20_primary)
      bool maneuver_available{false};           // Battle Master: a qualifying hit can apply a Maneuver this attack
      bool maneuver_precision_available{false}; // Battle Master: this missed attack can apply Precision Attack
      // ── Battle Master maneuvers (2024) beyond Trip/Menacing/Pushing/Precision/Riposte ──
      int  goaded_by{-1};        // Goading Attack: this creature's attacks vs anyone other than goaded_by have
                                 //   Disadvantage; cleared at the start of goaded_by's next turn.
      int  distracted_by{-1};    // Distracting Strike: the next attack vs this creature by an attacker other than
                                 //   distracted_by has Advantage (consumed); cleared at start of distracted_by's next turn.
      bool disarmed{false};      // Disarming Attack: this creature dropped its weapon — its weapon attacks resolve as
      int  disarmed_by{-1};      //   improvised Unarmed Strikes until the start of disarmed_by's next turn.
      int  feint_target_idx{-1}; // Feinting Attack: Advantage on your next attack vs this target this turn, and that
                                 //   hit adds a superiority die to damage. Consumed on that attack (reset each turn).
      bool quick_toss_die_pending{false}; // Quick Toss: the next thrown-weapon attack this turn adds a superiority
                                 //   die to its damage (consumed on that attack).
      // (Parry needs no flag — like Uncanny Dodge it is offered live in the OnHit defender window via canParry.)
      // ── Weapon Mastery (2024) ──────────────────────────────────────────────
      bool sapped{false};                   // Sap: disadvantage on this creature's next attack roll
      bool sap_used_this_turn{false};       // Sap: once per turn
      bool mocked{false};                   // Vicious Mockery (failed WIS save): Disadvantage on this creature's
                                            //   next attack roll; consumed by it, or cleared at the end of its turn
      // Absorb Elements (SP2, D5): Resistance to absorb_resist_type (MagicDamage_t; -1 none) until the
      // start of this creature's next turn; absorb_rider_dice d6 of absorb_rider_type on its first melee
      // hit on that next turn. absorb_rider_armed turns on as that turn begins and the rider lapses
      // when it ends.
      int  absorb_resist_type{-1};
      int  absorb_rider_type{-1};
      int  absorb_rider_dice{0};
      bool absorb_rider_armed{false};
      bool outlined{false};                 // Faerie Fire: attacks against it have Advantage; it can't benefit from Invisible
      bool giant_ancestry_available{false}; // Goliath Fire/Frost/Hill: this hit may take the Giant Ancestry rider (GUI prompt / auto)
      int  giant_ancestry_target{-1};       // the creature that hit struck
      bool slowed{false};                   // Slow: speed -10 ft (consumed at this creature's next turn)
      bool slow_used_this_turn{false};      // Slow: once per turn
      int  vex_target_idx{-1};              // Vex: advantage on this attacker's next attack vs this target
      bool vex_used_this_turn{false};       // Vex: once per turn
      bool push_available{false};           // Push: a hit this attack can push the target 10 ft (GUI prompt)
      bool push_used_this_turn{false};      // Push: once per turn
      bool poison_used_this_turn{false};    // Poison mastery: once per turn
      bool topple_available{false};         // Topple: a hit this attack can force a Prone save (GUI prompt)
      bool topple_used_this_turn{false};    // Topple: once per turn
      // ── Origin feats (per-turn) ─────────────────────────────────────────────
      bool savage_attacker_used_this_turn{false};    // Savage Attacker: damage reroll once per turn
      bool tavern_brawler_push_used_this_turn{false};// Tavern Brawler: Unarmed-Strike push once per turn
      // ── General feats (per-turn) ────────────────────────────────────────────
      bool crusher_push_used_this_turn{false};       // Crusher: Bludgeoning-hit push once per turn
      bool piercer_reroll_used_this_turn{false};     // Piercer: Puncture damage-die reroll once per turn
      bool slasher_slow_used_this_turn{false};       // Slasher: Hamstring −10 ft Speed once per turn
      bool gwm_hew_available{false};   // Great Weapon Master Hew: a melee crit/kill offers a bonus attack (GUI prompt)
      bool battle_magic_available{false};  // Battle Magic (Valor Bard L14+): a Magic action casting a Bard spell offers a bonus weapon attack (GUI prompt)
      // ── General feats — enhanced-crit marks (cross-turn; NOT reset in turn()) ────────
      // Set on the VICTIM by a critical hit; expire at the start of the feat-user's next turn
      // (cleared in CombatEngine::beginTurn for the agent whose index matches *_marked_by).
      bool crusher_marked{false};   // Crusher crit: attack rolls AGAINST this creature have Advantage
      int  crusher_marked_by{-1};   // feat-user index whose next turn clears the mark
      bool slasher_marked{false};   // Slasher crit: THIS creature's attack rolls have Disadvantage
      int  slasher_marked_by{-1};   // feat-user index whose next turn clears the mark
      bool cleave_available{false};         // Cleave: a hit this attack can grant an extra attack (GUI prompt)
      bool cleave_used_this_turn{false};    // Cleave: once per turn
      // ── Two-Weapon Fighting (per-turn) ──────────────────────────────────────
      // The single Light-property off-hand extra attack is one resource per turn. It lands in
      // the Bonus Action by default, or — with the Nick mastery on the off-hand weapon (and the
      // Weapon Mastery feature) — in the Attack action, freeing the Bonus Action. Dual Wielder
      // grants an ADDITIONAL bonus-action off-hand attack (only useful once Nick frees the bonus).
      bool offhand_attack_used{false};      // the per-turn off-hand extra attack has been spent
      // ── Barbarian L10 subclass features ─────────────────────────────────────
      bool zealous_blessing{false};         // Zealot Zealous Presence: grants Advantage on attack rolls and saves until the granter's next turn
      int  zealous_blessing_by{-1};         // index of the Zealot who granted zealous_blessing; cleared in CombatEngine::beginTurn as that Zealot's turn begins (mirrors goaded_by)
      // ── Per-COMBAT marker (NOT reset in turn()) ─────────────────────────────
      bool ambushers_leap{false};           // Gloom Stalker Ambusher's Leap: +10 ft walk this turn (set by beginTurn on the first turn of combat)
      bool action_surge_used_this_combat{false}; // Fighter: automated turns surge once a combat (Step 5c C5); reset with has_taken_turn_this_combat
      bool mantle_inspiration_used_this_combat{false}; // Glamour Bard: automated turns weave Mantle of Inspiration once a combat (Step 5c.3); reset with has_taken_turn_this_combat
      bool surprise_attack_used{false};     // Bugbear Surprise Attack (D13): spent this combat; reset with has_taken_turn_this_combat
      bool has_taken_turn_this_combat{false}; // set true at the start of this agent's first turn (CombatEngine::beginTurn); drives Assassin "Assassinate" Advantage vs creatures that haven't acted yet. Reset to false at combat start (GUI _start_combat).
      // ── Monk Phase 0 Features ────────────────────────────────────────────────
      bool uncanny_metabolism_used_this_combat{false}; // L2: restore Focus + heal on initiative roll (once per combat)
      bool superior_defense_active{false};  // L18: currently under Superior Defense resistance (set by action, expires end of turn)
      // ── Warrior of Shadow (Phase 1) ──────────────────────────────────────
      bool shadow_step_advantage{false};    // L6 Shadow Step: next attack this turn has Advantage (consumed on attack)
      bool bonus_reach_available{false};    // L11 Improved Shadow Step: +5 ft reach on next attack (consumed on attack)
      bool cloak_of_shadows_active{false};  // L17 Cloak of Shadows: currently Invisible (set by action, expires on light level change or turn end)
      // ── Warrior of the Elements (Phase 3) ────────────────────────────────
      bool elemental_attunement_active{false}; // L3 Elemental Attunement: active until a short/long rest (the sim doesn't track the 10-min duration). While set: +10 ft unarmed reach and each unarmed hit can push/pull 10 ft. The chosen element lives in Stats.unarmed_damage_override. NOT reset per turn — only at combat start and on rest.
    };

    // ── Construction ───────────────────────────────────────────────────────
    Agent(int x, int y, int z, int size, std::filesystem::path sprite)
      : x_{x}, y_{y}, z_{z}, size_{size}, sprite_{std::move(sprite)}
    {
      if (size_ < 1 || size_ > 6)
	throw std::out_of_range{"Agent size must be between 1 and 6"};
    }

    virtual ~Agent() = default;

    // Non-copyable, movable
    Agent(const Agent&)            = delete;
    Agent& operator=(const Agent&) = delete;
    Agent(Agent&&)                 = default;
    Agent& operator=(Agent&&)      = default;

    // ── Position ───────────────────────────────────────────────────────────
    [[nodiscard]] int  getX() const noexcept { return x_; }
    [[nodiscard]] int  getY() const noexcept { return y_; }
    [[nodiscard]] int  getZ() const noexcept { return z_; }

    void setPosition(int x, int y, int z=0) noexcept { x_ = x; y_ = y; z_=z; }

    // ── Size (grid cells: 1–6) ─────────────────────────────────────────────
    [[nodiscard]] int  getSize()   const noexcept { return size_; }
    // Goliath Large Form grows and shrinks a token in play; the caller checks for room.
    void setSize(int size) {
      if (size < 1 || size > 6)
        throw std::out_of_range{"Agent size must be between 1 and 6"};
      size_ = size;
    }

    // ── Sprite ─────────────────────────────────────────────────────────────
    [[nodiscard]] const std::filesystem::path& getSprite() const noexcept {
      return sprite_;
    }

    void setSprite(std::filesystem::path path) {
      sprite_ = std::move(path);
    }

    // ── Turn lifecycle ────────────────────────────────────────────────────────
    // Resets per-turn conditions then delegates to takeTurn() for input.
    void turn() {
      conditions_.dashing     = false;
      conditions_.dodging     = false;
      conditions_.disengaging = false;
      conditions_.action_used   = false;
      conditions_.reaction_used = false;
      // Per-turn Barbarian flags. Previously reset only in CombatEngine::runRound,
      // which the GUI never calls — left Brutal Strike/Divine Fury stuck after one use.
      // reckless_attack is a per-turn declaration (D&D 2024): it must be re-declared on each
      // turn, and its downside (enemies have advantage vs you until the start of your next turn)
      // ends here at the start of your turn. The GUI re-prompts to declare it each turn while
      // raging, and Brutal Strike then works on any turn it is declared.
      conditions_.reckless_attack              = false;
      conditions_.reckless_reroll_available    = false;
      conditions_.brutal_strike_used_this_turn = false;
      conditions_.brutal_strike_available      = false;
      conditions_.brutal_strike_declared       = false;
      conditions_.berserker_frenzy_used        = false;
      conditions_.colossus_slayer_used         = false;
      conditions_.horde_breaker_available      = false;
      conditions_.horde_breaker_used           = false;
      conditions_.horde_breaker_origin         = -1;
      conditions_.horde_breaker_weapon         = -1;
      conditions_.attacked_this_turn.clear();
      conditions_.superior_prey_used           = false;
      conditions_.bestial_fury_used            = false;
      conditions_.companion_commanded          = false;
      conditions_.beast_strikes_left           = 0;
      conditions_.fey_dreadful_strikes_used    = false;
      conditions_.multiattack_def_hit_by.clear();
      conditions_.dreadful_strike_available    = false;
      conditions_.dreadful_strike_used         = false;
      conditions_.dreadful_strike_target       = -1;
      conditions_.dreadful_strike_weapon       = -1;
      conditions_.stalkers_flurry_pending      = false;
      conditions_.sudden_strike_available      = false;
      conditions_.vitality_used_this_turn      = false;
      conditions_.branches_speed_zeroed        = false;
      conditions_.zealot_divine_fury_used      = false;
      conditions_.radiant_soul_used            = false;
      conditions_.celestial_revelation_dmg_used = false;
      conditions_.sneak_attack_used            = false;
      conditions_.cunning_strike_available     = false;
      conditions_.attacked_while_invisible     = false;
      conditions_.steady_aim                   = false;
      conditions_.divine_strike_available      = false;
      conditions_.divine_strike_used           = false;
      conditions_.psionic_strike_available     = false;
      conditions_.psionic_strike_used          = false;
      conditions_.arcane_shot_available        = false;
      conditions_.arcane_shot_used             = false;
      conditions_.curving_shot_available       = false;
      conditions_.hand_of_harm_available       = false;
      conditions_.hand_of_harm_used            = false;
      conditions_.hand_of_harm_last_target     = -1;
      conditions_.elemental_attunement_move_available = false;  // per-turn on-hit eligibility (the active attunement itself persists across turns)
      conditions_.grappler_punch_grab_available = false;
      conditions_.grappler_punch_grab_used      = false;
      conditions_.feral_pounce_available        = false;
      conditions_.feral_pounce_used             = false;
      conditions_.shield_bash_available         = false;
      conditions_.shield_bash_used              = false;
      conditions_.shield_bash_target            = -1;
      conditions_.charge_attack_available       = false;
      conditions_.charge_attack_used            = false;
      conditions_.charge_attack_target          = -1;
      conditions_.charge_attack_crit            = false;
      conditions_.charge_attack_phys            = -1;
      conditions_.psychic_blades_available      = false;
      conditions_.psychic_blades_used           = false;
      conditions_.divine_smite_available       = false;
      conditions_.divine_smite_used            = false;
      conditions_.eldritch_smite_available     = false;
      conditions_.hurl_through_hell_available  = false;
      conditions_.eldritch_smite_used          = false;
      conditions_.lifedrinker_available        = false;
      conditions_.lifedrinker_used             = false;
      conditions_.war_magic_used               = false;
      conditions_.guided_strike_available      = false;
      conditions_.restore_balance_miss_available = false;
      conditions_.maneuver_available           = false;
      conditions_.maneuver_precision_available = false;
      conditions_.riposte_available            = false;
      // Per-turn maneuver flags. goaded_by / distracted_by / disarmed[_by] are cross-turn
      // markers cleared in CombatEngine::beginTurn by the maneuvering Fighter's own turn (so
      // they last "until the end of your next turn"); they are NOT reset here.
      conditions_.feint_target_idx             = -1;
      conditions_.quick_toss_die_pending       = false;
      conditions_.sentinel_guard_available     = false;
      conditions_.soul_of_vengeance_available  = false;
      conditions_.inspiring_smite_used         = false;
      conditions_.addled                       = false;  // Open Hand Addle lasts until the start of its next turn
      conditions_.fleet_step_used              = false;  // Monk Open Hand L11: free Step of the Wind refreshes each turn
      conditions_.unerring_strike_used         = false;
      conditions_.peerless_aim_used            = false;  // Boon of Combat Prowess: resets "at the start of your next turn"
      conditions_.peerless_aim_available       = false;
      conditions_.blink_steps_available        = false;  // Boon of Dimensional Travel: re-armed each Attack/Magic action
      // Weapon Mastery per-turn flags. sapped/vex_target_idx are NOT reset here:
      // they are consumed on the next qualifying attack roll (and survive into this
      // turn so a sapped creature's attack still suffers disadvantage). slowed and
      // hamstrung are read by CombatEngine::beginTurn's movement seeding (which runs
      // before this) and cleared here so they apply for exactly one turn.
      conditions_.slowed                       = false;
      conditions_.giant_ancestry_available     = false;
      conditions_.giant_ancestry_target        = -1;
      conditions_.hamstrung                    = false;
      conditions_.push_available               = false;
      conditions_.topple_available             = false;
      conditions_.cleave_available             = false;
      conditions_.cleave_used_this_turn        = false;
      conditions_.offhand_attack_used          = false;
      // zealous_blessing is NOT reset here: it lasts "until the start of the GRANTING Zealot's
      // next turn", so it is cleared in CombatEngine::beginTurn (tagged via zealous_blessing_by),
      // mirroring goaded_by / distracted_by — not on the buffed creature's own turn.
      conditions_.savage_attacker_used_this_turn     = false;
      conditions_.tavern_brawler_push_used_this_turn = false;
      conditions_.crusher_push_used_this_turn        = false;
      conditions_.piercer_reroll_used_this_turn      = false;
      conditions_.slasher_slow_used_this_turn        = false;
      conditions_.gwm_hew_available                  = false;
      conditions_.battle_magic_available             = false;
      takeTurn();
    }

    /// Override to provide player input or AI decision-making.
    virtual void takeTurn() = 0;

    // ── The four D&D-style turn actions (pure virtual) ─────────────────────

    /// Standard action: attack, cast a spell, dash, etc.
    virtual void action()      = 0;

    /// Dash: double movement speed for 1 turn
    virtual void attack() = 0;
  
    /// Dash: double movement speed for 1 turn
    virtual void dash() = 0;

    /// Disengage: avoid opportunity attacks for 1 turn
    virtual void disengage() = 0;

    /// Dodge: impose disadvantage on attack rolls against this agent, and DEX saves with advantage
    virtual void dodge() = 0;

    /// Hide: attempt to become hidden (Cunning Action for Rogues)
    virtual void hide() = 0;

    /// Bonus action: off-hand attack, cunning action, etc.
    virtual void bonusAction() = 0;

    /// Ground movement: traverse passable cells up to speed_walk feet.
    /// BattleMap enforces wall/obstacle constraints for walk.
    virtual void walk() = 0;

    /// Aerial movement: move up to speed_fly feet, ignoring terrain obstacles.
    /// BattleMap enforces only map-boundary constraints for fly.
    virtual void fly()  = 0;

    /// Reaction: opportunity attack, shield spell, etc.
    virtual void reaction()    = 0;

    // ── Optional: display name for the agent ──────────────────────────────
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    // Rename a placed agent in-flight. The name lives in the concrete subclass,
    // so the base is a no-op and ConfiguredAgent overrides it.
    virtual void setName(std::string /*name*/) {}

    // ── Optional: source for the agent (like "Dungeon Master's Guide", "Curse of Strahd", etc)
    [[nodiscard]] virtual std::string_view source() const noexcept = 0;

    // ── Optional: display size for the agent as a string ──────────────────────────────
    [[nodiscard]] virtual std::string_view mob_size() const noexcept = 0;

    // ── Optional: display mob_type for the agent (like Elemental, Monstrosity, etc) 
    [[nodiscard]] virtual std::string_view mob_type() const noexcept = 0;

    // ── Optional: display moral_alignment for the agent (like Chaotic Evil, Lawful Good, etc )
    [[nodiscard]] virtual std::string_view moral_alignment() const noexcept = 0;

    // ── Optional: display habitat for the agent (Arctic, Underdark, etc)
    [[nodiscard]] virtual std::string_view habitat() const noexcept = 0;

    // ── Optional: display treasure for the agent
    [[nodiscard]] virtual std::string_view treasure() const noexcept = 0;

    // ── Optional: display languages for the agent
    [[nodiscard]] virtual std::string_view languages() const noexcept = 0;
    


    
    // -- Get stats and conditions
    [[nodiscard]] Stats& getStats() noexcept { return stats_; }
    [[nodiscard]] const Stats& getStats() const noexcept { return stats_; }
    [[nodiscard]] const Conditions& getConditions() const noexcept { return conditions_; }
    void setStats(const Stats& s) noexcept { stats_ = s; }
    void setConditions(const Conditions& c) noexcept { conditions_ = c; }

    // ── Reaction tracking (one reaction per round) ────────────────────────────
    [[nodiscard]] bool hasUsedReaction() const noexcept { return conditions_.reaction_used; }
    void setReactionUsed(bool used) noexcept { conditions_.reaction_used = used; }

    // ── Advantage / Disadvantage ──────────────────────────────────────────────
    [[nodiscard]] bool hasAdvantage() const noexcept { return conditions_.has_advantage; }
    void setAdvantage(bool adv) noexcept { conditions_.has_advantage = adv; }

    [[nodiscard]] bool hasDisadvantage() const noexcept { return conditions_.has_disadvantage; }
    void setDisadvantage(bool dis) noexcept { conditions_.has_disadvantage = dis; }

    // ── Slipped this turn (prevents action execution) ─────────────────────────
    [[nodiscard]] bool hasSlippedThisTurn() const noexcept { return conditions_.slipped_this_turn; }
    void setSlippedThisTurn(bool slipped) noexcept { conditions_.slipped_this_turn = slipped; }


    // ── Movement ──────────────────────────────────────────────────────────────
    // Seed remaining movement budgets from speed values (call at turn start).
    void initMovement(int walk_ft, int fly_ft = 0,
                      int swim_ft = 0, int burrow_ft = 0) noexcept {
      if (conditions_.stunning_strike_slowed) {   // Stunning Strike, saved: Speed halved for this turn
        walk_ft /= 2; fly_ft /= 2; swim_ft /= 2; burrow_ft /= 2;
      }
      speed_walk_remaining_   = walk_ft;
      speed_fly_remaining_    = fly_ft;
      speed_swim_remaining_   = swim_ft;
      speed_burrow_remaining_ = burrow_ft;
    }

    // Add feet to each remaining budget (used when a Dash grant is applied).
    void addMovement(int walk_ft, int fly_ft = 0,
                     int swim_ft = 0, int burrow_ft = 0) noexcept {
      speed_walk_remaining_   += walk_ft;
      speed_fly_remaining_    += fly_ft;
      speed_swim_remaining_   += swim_ft;
      speed_burrow_remaining_ += burrow_ft;
    }

    // The four budgets as stored (walk, fly, swim, burrow), BEFORE exhaustion is taken off.
    // The board snapshot (BattleMap::snapshot, M6.2) saves these and re-seeds them through
    // initMovement, so a restored agent reads back exactly what it read at the save.
    [[nodiscard]] std::array<int, 4> rawMovement() const noexcept {
      return {speed_walk_remaining_, speed_fly_remaining_,
              speed_swim_remaining_, speed_burrow_remaining_};
    }

    [[nodiscard]] int getWalkRemaining()   const noexcept {
        return std::max(0, speed_walk_remaining_ - (5 * conditions_.exhaustion_level));
    }
    [[nodiscard]] int getFlyRemaining()    const noexcept {
        return std::max(0, speed_fly_remaining_ - (5 * conditions_.exhaustion_level));
    }
    [[nodiscard]] int getSwimRemaining()   const noexcept {
        return std::max(0, speed_swim_remaining_ - (5 * conditions_.exhaustion_level));
    }
    [[nodiscard]] int getBurrowRemaining() const noexcept {
        return std::max(0, speed_burrow_remaining_ - (5 * conditions_.exhaustion_level));
    }

    // Move to grid cell (x, y, z). Distance is Euclidean in cells × 5 ft.
    // All movement types share a pool: spending any type deducts from all others.
    // Returns true and updates position if the move is legal; false otherwise.
    bool walkTo  (int x, int y, int z = 0) noexcept { return _moveTo(x, y, z, speed_walk_remaining_);   }
    bool flyTo   (int x, int y, int z = 0) noexcept { return _moveTo(x, y, z, speed_fly_remaining_);    }
    bool swimTo  (int x, int y, int z = 0) noexcept { return _moveTo(x, y, z, speed_swim_remaining_);   }
    bool burrowTo(int x, int y, int z = 0) noexcept { return _moveTo(x, y, z, speed_burrow_remaining_); }

  protected:
    Stats stats_;
    Conditions conditions_;

  private:
    int                   x_;
    int                   y_;
    int                   z_;
    int                   size_;       // grid footprint (NxN)
    std::filesystem::path sprite_;     // path to the sprite image

    int speed_walk_remaining_   {0};
    int speed_fly_remaining_    {0};
    int speed_swim_remaining_   {0};
    int speed_burrow_remaining_ {0};

    // Deduct ft from every movement type (shared pool), clamping each to 0.
    void _deductMovement(int ft) noexcept {
      auto deduct = [](int& rem, int cost) {
        rem = std::max(0, rem - cost);
      };
      deduct(speed_walk_remaining_,   ft);
      deduct(speed_fly_remaining_,    ft);
      deduct(speed_swim_remaining_,   ft);
      deduct(speed_burrow_remaining_, ft);
    }

    // Core move: check budget, deduct shared pool, update position.
    bool _moveTo(int x, int y, int z, int& type_remaining) noexcept {
      int dist_ft = (std::abs(x_ - x) + std::abs(y_ - y) + std::abs(z_ - z)) * 5;
      if (dist_ft > type_remaining)
        return false;
      _deductMovement(dist_ft);
      setPosition(x, y, z);
      return true;
    }

  };

  // ── Compile-time check that Agent satisfies its own concept ───────────────
  // (Checked against a concrete stub; real check happens on derived classes.)

} // namespace rpg
