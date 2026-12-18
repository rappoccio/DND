#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include "agent.hpp"
#include "condition.hpp"
#include "damage.hpp"

namespace rpg {
    // Forward declare TerrainDifficulty to avoid circular includes
    enum class TerrainDifficulty;

    struct Spell {
      enum Geometry_t   { Single=0, Line, Cone, Sphere, Square, Rectangle, Multiple, NumGeometry_t };
      // Help = beneficial buff/protection spells that neither heal nor damage; they apply
      //        conditions (e.g. Sanctuary's ward) and target allies like Heal spells do.
      enum SpellType_t  { Harm=0, Heal, Transport, Help, NumSpellType_t };
      enum SpellAttack_t{ AttackRoll=0, Save, Automatic, NumSpellAttack_t };
      enum SpellSchool_t{ SchoolNone=0, Abjuration, Conjuration, Divination, Enchantment, Evocation, Illusion, Necromancy, Transmutation, NumSpellSchool_t };
      enum CastingTime_t{ Action=0, BonusAction, Reaction, NumCastingTime_t };

      // String -> enum maps for JSON input (e.g., "Multiple" -> Multiple, "evocation" -> Evocation)
      static const std::unordered_map<std::string, Geometry_t> geometryNameMap;
      static const std::unordered_map<std::string, SpellSchool_t> schoolNameMap;

      std::string    name{"Unnamed Spell"};
      SpellType_t    type{Harm};
      Geometry_t     geometry{Single};
      SpellAttack_t  attack_type{AttackRoll};
      SaveAbility_t  save_ability{SaveDex};
      SpellSchool_t  school{SchoolNone};
      CastingTime_t  casting_time{Action};  // Action, BonusAction, or Reaction

      int range{30};    // range in feet to the target or area origin
      int radius{10};   // radius in feet (Cone, Sphere)
      int width{5};     // width in feet (Line)
      int length{30};   // length in feet (Line)
      int duration{1};  // turns the effect persists (1 = instantaneous)

      // For Multiple geometry: number of independent targets/projectiles
      int  num_targets{1};              // base number of targets at spell level
      int  targets_per_upcast_level{0}; // +1 target per upcast level (0 if doesn't scale)

      std::vector<MagicDamageRoll>    magic_damage_rolls;
      std::vector<PhysicalDamageRoll> physical_damage_rolls;
      HealingRoll                     healing_type{};  // Healing dice (for Heal spells)

      // Terrain effect created by this spell (e.g., Grease, Web, Spike Growth)
      // If terrain_difficulty is Normal (0), no terrain effect is created.
      // The terrain effect duration is the same as the spell's duration (in rounds).
      TerrainDifficulty terrain_difficulty{static_cast<TerrainDifficulty>(0)};  // Normal
      int slip_save_dc{10};       // Slipping terrain: DEX save DC
      int slip_distance_feet{5};  // Slipping terrain: feet moved before a save is required

      // Light effect created by this spell (e.g., Daylight, Light, Darkness)
      // If light_level is -1, no light effect is created.
      // The light effect duration is the same as the spell's duration (in rounds).
      int light_level{-1};  // VisibilityLevel enum value (-1 = none)

      bool requires_concentration{false};  // Caster must maintain concentration; breaks on damage
      // Sphere whose center follows the caster (D&D 2024 "Emanation"). The persistent
      // effect re-centers on the caster each turn / whenever the caster moves.
      bool moves_with_caster{false};
      // NOTE: neither flag is what makes a spell respect walls. Every area of effect is blocked by
      // Total Cover unconditionally — the engine refuses to place an aimed area behind a wall, and
      // prunes each area to the cells its point of origin can actually reach (BattleMap::areaOrigin
      // / pruneBlockedCells). These two flags are inferred from spell text and are false for most of
      // spells.json, so nothing load-bearing may depend on them.
      bool requires_los{false};            // Spell text explicitly demands a visible target ("one creature you can see")
      bool check_los_on_center{true};      // Legacy/no-op: wall pruning is now per-cell and unconditional
      bool requires_sight{false};          // Spell requires target to be visible (not blocked/heavily obscured)
      // "Creatures of your choosing" — a Harm AoE that intrinsically spares chosen creatures
      // (e.g. Radiance of the Dawn). When true, the caster's allies (same faction + claimed
      // neutrals) are auto-excluded from this spell's area without any Evoker/Careful feature.
      // Heal spells already restrict to allies via faction, so this flag is meaningful on Harm.
      bool selective_targeting{false};
      // The caster is never caught in its own area ("each creature (other than you)", e.g. Entangle).
      // Narrower than selective_targeting: allies in the area are still affected.
      bool excludes_caster{false};

      // Advantage emanation (data-driven). While this spell's persistent area is active, the
      // caster and its same-faction allies within `radius` ft of the caster have Advantage on
      // attack rolls and saving throws — a continuous, caster-following emanation. Evaluated at
      // roll time (CombatEngine::hasAdvantageAura) from the anchored ActiveSpellEffect, so it
      // follows the caster and ends automatically when that effect is removed (concentration
      // drop / duration expiry). Put it on a Sphere + moves_with_caster + duration>1 spell.
      bool grants_advantage_aura{false};

      int level{0};              // 0 = cantrip (unlimited); 1-9 = slot level required
      int upcast_dice_bonus{0};  // extra dice per slot level above spell.level
      int cantrip_dice_per_tier{0};  // cantrips only: extra dice per tier (character level 5/11/17)

      // N/day usage tracking (for NPCs)
      // uses_max = 0 means unlimited (use slot system); uses_max > 0 means N/day
      int uses_max{0};           // maximum uses per day (0 = use slot system)
      int uses_remaining{0};     // current remaining uses

      // Recharge (Monster-Manual breath weapons): recharge_min == 0 ⇒ no recharge;
      // recharge_min > 0 ⇒ once cast the spell is `expended` until, at the owner's turn
      // start, a d6 ≥ recharge_min restores it. Independent of N/day uses (a pure-recharge
      // breath weapon uses uses_max = 1 + recharge_min = 5 or 6).
      int recharge_min{0};       // 0 = no recharge; 5 ⇒ (Recharge 5–6); 6 ⇒ (Recharge 6)
      bool expended{false};      // spent and waiting on a recharge roll

      // Class-feature casting: if non-empty, casting this "spell" spends the named
      // resource (e.g. "Channel Divinity") instead of a spell slot / N/day use.
      // Used by classfeatures.json entries (Divine Spark, Radiance of the Dawn, …).
      std::string resource_name{};
      int resource_cost{1};

      // Enspelled items (ENSPELLED_ITEMS_PLAN.md E2): a spell granted by a carried item. Its cost
      // is that item's ItemSpells state, taken ahead of resource_name / NPC uses / slots, so PCs
      // and NPCs pay the same way. No slot, no one-leveled-spell-per-turn mark (D2), cast at the
      // spell's base level (D6). Python sets the tag when it grants the spell (E3).
      enum ItemSource_t { NoItem=0, FromItem, FromWeapon, FromArmor, NumItemSource_t };
      ItemSource_t item_source{NoItem};
      int          item_slot{-1};       // index into items / weapons, or the armor slot (D9)
      std::string  item_name{};         // the item's name, checked against that slot at cast time
      int          item_charge_cost{0}; // > 0 ⇒ a charge_spells entry costing this; 0 ⇒ N/day group

      // Granted spells (SPECIES_PLAN.md D3): Python sets this on a list entry it added for a
      // Stats::granted_spells grant, so a species swap can drop it. The engine pays for a
      // granted spell by name (Stats::grantedSpell), so a same-named class spell pays the
      // same way; the tag only marks which entry the grant put there.
      bool granted{false};

      // Conjure Elemental / Conjure Celestial Engulf (ADDRESSING_OPEN_ITEMS.md D12, SP8c).
      // fixed_save_dc > 0: the spell's save DC (the save and every condition it applies),
      // in place of the caster's own: a summon's Engulf uses its summoner's DC, set at spawn.
      // engulfs: the caster holds one creature at a time with this spell, so a cast is refused
      // while a condition it applied is still on someone.
      int  fixed_save_dc{0};
      bool engulfs{false};

      // Door interaction (Knock): opens/unlocks a door at the target cell. Detected
      // by this flag, not by spell name. Suppresses Arcane Lock for a few turns.
      bool opens_doors{false};

      // Dispel Magic: ends ongoing spells/conditions/effects on the target. Detected by
      // this flag, not by spell name (mirrors opens_doors). Dispatched to
      // CombatEngine::dispelMagic from executeSpell.
      bool dispels_magic{false};

      // Power Word Kill: a creature whose current Hit Points are <= this threshold
      // dies outright when the spell resolves (no damage roll, no death saves). Above
      // the threshold the spell falls through to its normal damage (12d12 Psychic).
      // 0 = disabled (no instant-kill gate).
      int instant_kill_threshold{0};

      // Power Word Stun: the spell's conditions take hold only if the target's current
      // Hit Points are <= this threshold. 0 = no gate (conditions always apply).
      int condition_hp_threshold{0};

      // Power Word Fortify / Mass Heal: a shared pool of Hit Points distributed among
      // every affected creature instead of rolling per-target healing dice. Mass Heal
      // fills each creature toward its HP maximum; Power Word Fortify hands out an even
      // share as Temporary HP. 0 = disabled (roll healing_type per target as usual).
      int hp_pool{0};
      // When true the pool grants Temporary HP (Power Word Fortify) rather than
      // restoring current HP (Mass Heal).
      bool pool_is_temp_hp{false};

      // Power Word Heal: the target regains all its Hit Points (healed to its HP
      // maximum) instead of rolling healing_type dice. false = roll dice as usual.
      bool heal_to_full{false};

      // Raise Dead / Revivify: this heal can restore a true-dead corpse (conditions.dead).
      // When true, applying the heal clears the target's `dead` condition before reviving,
      // so a corpse returns to life at the healed HP (RAW 1 HP). It also drives the GUI's
      // corpse-pick targeting mode (a dead body is not clickable via the normal path).
      bool revives_dead{false};

      // Divine Intervention D3 — Animate Dead: this spell targets a CORPSE (conditions.dead)
      // and raises an undead servant (Skeleton/Zombie) from it, rather than reviving the
      // original creature. The engine does nothing with this flag; it only drives the GUI's
      // corpse-pick targeting mode (shared with revives_dead) and the spawn-an-undead resolve.
      bool animates_dead{false};

      // Divine Intervention D4 — Magic Circle / Hallow: places a creature-type movement ward
      // (a timed emanation the chosen creature types can't cross). The types warded and the
      // direction (keep-out vs trap-inside) are chosen per cast and ride on the SpellAction
      // (ward_creature_mask / ward_traps); this flag only tells executeSpell to place the ward
      // zone (a Normal-difficulty terrain effect carrying the ward mask) at the aimed center.
      // Radius comes from `radius`; treat as a timed zone (non-concentration).
      bool creates_movement_ward{false};

      // Antilife Shell — a 10-ft emanation the caster carries that no living creature can cross
      // (only Undead and Constructs may pass). Reuses the movement-ward chokepoint, but instead of
      // a creature-type mask it wards by "is this creature alive?": the placed terrain effect gets
      // ward_all_living = true, and BattleMap::movementWardBlocks blocks any mover that is not
      // Undead (Construct is not modeled as a distinct type, so only Undead are exempt). The zone
      // is anchored to the caster (anchor_agent_idx) so it follows them like any emanation.
      bool ward_blocks_living{false};

      // Wall of Stone — an oriented wall (Rectangle geometry, aimed with a second point like Wall of
      // Fire) whose cells become solid Wall terrain for the duration, then restore. Reuses the
      // terrain-effect lifecycle: the placed effect gets sets_wall = true and BattleMap turns each
      // cell into TerrainType::Wall (impassable to all non-burrowers + LOS-blocking) via
      // applyWallOverride, restoring the original terrain when the effect ends / concentration drops.
      bool creates_wall_terrain{false};

      // Wall of Force (Tier 6) — an invisible force wall placed as a force_wall terrain effect
      // (BattleMap::placeForceWall): a line of up to `length` ft aimed with a second point, or (with
      // SpellAction.force_dome) a ring of radius `radius` around the aim point. Blocks movement and
      // line of effect, not sight. Dispel Magic ignores it.
      bool creates_force_wall{false};
      // Disintegrate: aimed at a Wall of Force cell (no creature target), it destroys that wall.
      bool destroys_force_wall{false};

      // Tier 7 (T7.1) target gates for a directly-targeted spell. A target that fails a gate is
      // skipped (logged), and the rest of the cast resolves as usual.
      // min_target_int > 0: a creature with an Intelligence score below this is unaffected
      // (Psychic Scream: "Intelligence of 2 or lower" → 3).
      int  min_target_int{0};
      // The target must be able to hear: a Deafened creature is unaffected (Wail of the Banshee).
      bool requires_hearing{false};

      // Detonate (T7.1): after the spell resolves on its one target, every OTHER creature within
      // burst_radius_ft of that target makes a burst_save_ability save against the spell's own
      // damage (rolled once for the burst), half on a success, with Disadvantage when the spell
      // dropped the target to 0 Hit Points. 0 = no burst. Total Cover from the target blocks it.
      int           burst_radius_ft{0};
      SaveAbility_t burst_save_ability{SaveDex};
      // Detonate only: the burst's saves are at Disadvantage when the spell dropped the target to
      // 0 HP. Hail of Thorns (T7.2) shares the burst without it.
      bool          burst_drop_disadvantage{false};

      // T7.2 Steel Wind Strike: the spell's attack rolls are melee spell attacks, so a nearby enemy
      // imposes no Disadvantage on them (the "threatened" rule is for ranged attacks).
      bool melee_spell_attack{false};
      // T7.2 Steel Wind Strike: after the spell resolves, the caster teleports to an unoccupied space
      // it can see within this many feet of one of the spell's targets (hit or missed). The cell is
      // SpellAction.teleport_col/row when that is valid, else the engine picks the one nearest the
      // caster. 0 = no teleport.
      int  strike_teleport_ft{0};

      // T7.3 zones (Yolande's Regal Presence, Lightning Ring, Cloud of Daggers, Conjure Minor
      // Elementals). zone_skips_cast: the area hits nobody when the spell is cast; only its
      // triggers (enter, start/end of turn, the Emanation moving onto someone) do.
      bool zone_skips_cast{false};
      // zone_conditions: a failed save against the zone's tick applies the spell's `conditions`
      // (Prone via applyProne, "Push" push_ft away from the caster, any other by name). Off for
      // older zones, whose conditions land only at cast.
      bool zone_conditions{false};
      // zone_once_per_turn: the end-of-turn trigger shares the once-per-turn rule with the enter
      // and start-of-turn triggers ("once per creature per turn").
      bool zone_once_per_turn{false};
      // Conjure Minor Elementals: while the caster's anchored Emanation of this spell is active,
      // the caster's weapon and spell attack hits on a creature inside it deal an extra
      // emanation_hit_dice d emanation_hit_die (+upcast_dice_bonus per slot above the spell's
      // level) of Acid, Cold, Fire or Lightning, the one the target takes the most damage from.
      int  emanation_hit_dice{0};
      int  emanation_hit_die{8};

      // T7.4 self-buffs with a repeatable action (Investiture of Flame / Wind, Lightning Ring).
      // self_conditions: tracked conditions put on the caster when the spell is cast, tied to the
      // spell (they end with its concentration). Investiture of Flame's "InvestitureFlame".
      std::vector<std::string> self_conditions;
      // sub_action: at most one entry, the Magic action the caster may take while it concentrates on
      // this spell (SpellAction::rebolt): Lightning Ring's 60-ft line, the Investitures' line / cube.
      // No slot, no Counterspell window, costs the Action; the entry is resolved in the spell's place.
      // Empty for every other spell (Call Lightning re-bolts the spell itself).
      std::vector<Spell> sub_action;
      // Investiture of Wind's cube (T7.4): a failed save's Push moves the creature away from the area's
      // centre, not from the caster, and only a Large or smaller one.
      bool push_from_area_center{false};
      // A Sphere / Emanation drawn as a square block of cells (Chebyshev radius) instead of a
      // Euclidean circle: Investiture of Flame's 5-ft aura is the 3x3 around the caster (user,
      // 2026-12-18).
      bool square_area{false};
      // Cloud of Daggers' Magic action: on a sub_action, it teleports the parent spell's zone (the
      // caster's ActiveSpellEffect) to the aimed cell instead of resolving as a cast. `range` is then
      // measured from the zone's current centre, not the caster. A creature the zone lands on takes
      // the zone's effect, once per turn (CombatEngine::moveSpellZone).
      bool moves_zone{false};
      // Mental Prison (T7.5): a successful save still takes the full damage (not half); the save only
      // decides whether the conditions land.
      bool full_damage_on_save{false};
      // Mental Prison (T7.5): a creature that can't be Charmed (charmImmune) succeeds on the save
      // automatically.
      bool charm_immune_auto_saves{false};

      // Divine Intervention D3 — Planar Binding: on a failed Charisma save the targeted
      // creature is bound to the caster's service (transferred to the caster's team). The
      // engine does nothing with this flag; it only routes the GUI's single-target click to
      // the control-transfer resolve instead of the ordinary damage/heal cast path.
      bool binds_creature{false};

      // Restorative Heal: condition names ended on each (healed) target when the spell
      // resolves — e.g. Power Word Heal ends Charmed / Frightened / Paralyzed / Poisoned
      // / Stunned. Empty for ordinary heals. Each ends via removeAgentCondition so the
      // normal onConditionEnded teardown runs.
      std::vector<std::string> ends_conditions;

      // Teleportation spell (Misty Step, Dimension Door, Teleport)
      bool teleportation_spell{false};     // spell enables teleporting agents
      int max_teleport_targets{0};         // max number of agents (incl. caster) that can teleport (0 = not a teleport spell)
      int teleport_range_ft{0};            // range in feet for teleportation destination

      // Persistent AoE spell effect timing
      // Apply effects to agents in this spell's area at the START of their turn
      bool effects_on_begin_turn{true};
      // Apply effects to agents in this spell's area at the END of their turn
      bool effects_on_end_turn{false};
      // Apply effects to agents that ENTER this spell's area during a move. False for areas that only
      // affect creatures present when the spell is cast (Entangle), which stay as terrain afterwards.
      bool effects_on_enter{true};

      // RAVENLOFT_ITEMS_PLAN.md M4/M8: only creatures of these types are affected (a CreatureTypeBit
      // mask: the Helm's Undead-only aura, Hold Vampires, Disruption vs Fiends and Undead). Others in
      // the area are skipped, and a direct target of another type is dropped. 0 = everyone.
      uint32_t affects_creature_mask{0};

      // M5: casting this gives the caster a weapon damage rider (num_dice > 0) for `duration`
      // rounds: the Helm of Brilliance's flaming weapon, +1d6 Fire on every weapon hit.
      MagicDamageRoll weapon_rider{MagicDamage_t::Fire, 0, 6, 0};

      // M8: a Save spell that deals no damage at all on a successful save (Disruption: 25 Radiant
      // on a failure, Frightened on a success) instead of the usual half.
      bool no_damage_on_save{false};

      // Condition application (e.g., Hold Person applies "Paralyzed")
      // Each condition can have its own duration and save rules
      std::vector<AttackCondition> conditions;  // Conditions applied to targets
    };
}
