// ─────────────────────────────────────────────────────────────────────────────
//  serialization_mappings.hpp  –  JSON mappings shared by the two snapshot TUs
// ─────────────────────────────────────────────────────────────────────────────
//
//  PRIVATE to combat_serialization.cpp (the engine snapshot, R5) and
//  battle_map_serialization.cpp (the board snapshot, MULTIPLAYER_PLAN.md M6.2).
//  Both carry Cells, Weapons and Spells by value, so the mappings live here once
//  rather than twice. Nothing else includes this file: see combat_serialization.cpp
//  for why these mappings are kept out of the public headers.
//
#pragma once

#include "cell.hpp"
#include "condition.hpp"
#include "damage.hpp"
#include "spell.hpp"
#include "weapon.hpp"

#include <nlohmann/json.hpp>

namespace rpg {

// ─────────────────────────────────────────────────────────────────────────────
//  Type ↔ JSON mappings
//
//  NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT generates ADL to_json/from_json
//  for a type it does not have to be a member of, and — the "_WITH_DEFAULT" half —
//  fills any field a payload OMITS from a default-constructed instance rather than
//  zeroing it. That is exactly the forward-compatible contract R4c hand-wrote for
//  ActiveAgentCondition (`j.value(key, default)` per field); the macro is the same
//  semantics without ~1,500 lines of it. Enums round-trip through their underlying
//  integer, which is nlohmann's default enum handling and matches R4c's explicit
//  static_cast<int>.
//
//  Order matters: a struct's mapping must be declared before any struct that
//  embeds it, so these run leaf-first.
// ─────────────────────────────────────────────────────────────────────────────

// ── Leaves: geometry, dice, conditions ───────────────────────────────────────
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Cell, col, row, z)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MagicDamageRoll, type, num_dice, die_size, bonus,
                                               vs_creature_mask)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PhysicalDamageRoll, type, num_dice, die_size, bonus,
                                               vs_creature_mask)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(HealingRoll, num_dice, die_size, bonus)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
    AttackCondition,
    condition_name, condition_duration, push_ft, save_repeat_turns,
    save_ability, save_dc_ability, requires_save, save_at_end_of_turn, applies_on_save_success,
    on_damage, fail_into,
    dot_dice, dot_die_size, dot_flat_bonus, dot_damage_type, prevents_healing, dot_on_failed_save,
    contested, escape_dc,
    curse_kind, kickback_dice, kickback_die_size, kickback_damage_type)

// ── ItemSpells (carried by Weapon here, and by Item / Armor on the board) ──────
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
    ItemBonuses,
    ac, initiative, saves, spell_attack, spell_dc, spell_class)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
    ItemSpells,
    requires_attunement, spell_dc, spell_attack, spell_groups, charge_spells,
    charges_max, charges_regain, spell_overrides_json, bonuses, luck_max, slot_regain,
    attuned, uses_remaining, charges, luck, slot_regain_used)

// ── Weapon / Spell ───────────────────────────────────────────────────────────
// Both are carried BY VALUE inside engine state (InFlightAttack::w snapshots the
// resolved weapon mid-attack; ActiveEffect::spell is the cast-time copy a persistent
// effect ticks from, possibly already rewritten by upcasting or Transmuted metamagic).
// Neither can be recovered by name from weapons.json / spells.json after the fact, so
// both round-trip in full.
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
    Weapon,
    name, type, reach_ft, normal_range_ft, long_range_ft,
    finesse, thrown, quantity, returns_after_throw, pact_weapon, psychic_blade,
    proficient, off_hand, two_handed, heavy, light, is_shield, mastery,
    auto_hit_if_grappled, save_for_damage, save_for_damage_ability,
    auto_use_when_grappling, permanently_armed,
    uses_max, uses_remaining, recharge_min, expended,
    magicDamageRolls, physicalDamageRolls,
    damage_dice, damage_dice_count, damage_modifier, range_short_feet, range_long_feet,
    bonus_hit, bonus_damage, ac_bonus,
    conditions, condition_rider, sprite_path, item_spells)

// Spell outgrew the 63 members one NLOHMANN_DEFINE_TYPE_* macro can list, so its pair is
// spelled out: the same expansion the macro produces, over two member lists.
#define RPG_SPELL_FIELDS_A \
    name, type, geometry, attack_type, save_ability, school, casting_time, \
    range, radius, width, length, duration, \
    num_targets, targets_per_upcast_level, \
    magic_damage_rolls, physical_damage_rolls, healing_type, \
    terrain_difficulty, slip_save_dc, slip_distance_feet, light_level, \
    requires_concentration, moves_with_caster, requires_los, check_los_on_center, \
    requires_sight, selective_targeting, excludes_caster, grants_advantage_aura, \
    level, upcast_dice_bonus, cantrip_dice_per_tier, uses_max, uses_remaining, recharge_min, expended, \
    resource_name, resource_cost, item_source, item_slot, item_name, item_charge_cost, \
    opens_doors, dispels_magic, \
    instant_kill_threshold, condition_hp_threshold, \
    hp_pool, pool_is_temp_hp, heal_to_full, revives_dead, animates_dead, \
    creates_movement_ward, ward_blocks_living, creates_wall_terrain, binds_creature, \
    ends_conditions, \
    teleportation_spell, max_teleport_targets, teleport_range_ft, \
    effects_on_begin_turn, effects_on_end_turn, effects_on_enter, conditions
#define RPG_SPELL_FIELDS_B \
    affects_creature_mask, weapon_rider, no_damage_on_save, granted, fixed_save_dc, engulfs, \
    creates_force_wall, destroys_force_wall, \
    min_target_int, requires_hearing, burst_radius_ft, burst_save_ability, \
    burst_drop_disadvantage, melee_spell_attack, strike_teleport_ft, \
    zone_skips_cast, zone_conditions, zone_once_per_turn, emanation_hit_dice, emanation_hit_die, \
    self_conditions, sub_action, push_from_area_center, square_area, moves_zone, \
    full_damage_on_save, charm_immune_auto_saves

inline void to_json(nlohmann::json& nlohmann_json_j, const Spell& nlohmann_json_t) {
    NLOHMANN_JSON_EXPAND(NLOHMANN_JSON_PASTE(NLOHMANN_JSON_TO, RPG_SPELL_FIELDS_A))
    NLOHMANN_JSON_EXPAND(NLOHMANN_JSON_PASTE(NLOHMANN_JSON_TO, RPG_SPELL_FIELDS_B))
}
inline void from_json(const nlohmann::json& nlohmann_json_j, Spell& nlohmann_json_t) {
    const Spell nlohmann_json_default_obj{};
    NLOHMANN_JSON_EXPAND(NLOHMANN_JSON_PASTE(NLOHMANN_JSON_FROM_WITH_DEFAULT, RPG_SPELL_FIELDS_A))
    NLOHMANN_JSON_EXPAND(NLOHMANN_JSON_PASTE(NLOHMANN_JSON_FROM_WITH_DEFAULT, RPG_SPELL_FIELDS_B))
}
#undef RPG_SPELL_FIELDS_A
#undef RPG_SPELL_FIELDS_B

} // namespace rpg
