#pragma once

// ─────────────────────────────────────────────────────────────────────────────
//  combat_types.hpp  –  Result/action/state structs for the combat engine
//
//  Extracted from combat.hpp (R2 of COMBAT_REFACTOR_PLAN.md): these are pure data
//  types with no CombatEngine dependency, so they can be included by TUs (bindings,
//  future rules code) that only need to read/build these structs without pulling in
//  the ~3,400-line CombatEngine class declaration.
// ─────────────────────────────────────────────────────────────────────────────

#include "weapon.hpp"
#include "spell.hpp"
#include "agent.hpp"
#include "cell.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rpg {

// Forward declarations (avoid pulling in the whole BattleMap header here).
enum class MovementType;  // defined in battle_map.hpp
enum class NpcAutomationStrategy;  // defined in battle_map.hpp

struct HideResult {
    bool valid{false};           // agent exists and is out of LOS of all enemies
    int  stealth_d20{0};         // raw d20 roll for stealth check
    int  stealth_total{0};       // stealth roll + modifier
    bool hidden{false};          // successfully hidden after contest
    std::string log_message;     // diagnostic/contest details
};

// ─────────────────────────────────────────────────────────────────────────────
//  Attack result
// ─────────────────────────────────────────────────────────────────────────────
struct AttackResult {
    // ── Validity ──────────────────────────────────────────────────────────
    bool valid        = false;  // false → action was illegal (out of range, bad index…)

    // ── Attack roll ───────────────────────────────────────────────────────
    int  d20          = 0;      // raw die (1–20); natural 20 = crit, 1 = fumble
    int  d20_primary  = 0;      // the FIRST die rolled (== d20 when no adv/dis); the natural roll
                                // before the advantage/disadvantage die. Clockwork Restore Balance
                                // reverts r.d20 to this to cancel advantage/disadvantage.
    int  attack_mod   = 0;      // total modifier added to the roll
    int  total_roll   = 0;      // d20 + attack_mod
    int  target_ac    = 0;      // defender's AC we rolled against
    bool critical     = false;  // natural 20 → double damage dice
    bool fumble       = false;  // natural 1  → automatic miss
    bool disadvantage = false;  // roll was made at disadvantage (long range etc.)
    bool advantage    = false;  // roll was made at advantage (reckless, hidden, invisible, etc.)
    bool hit          = false;
    bool crit_canceled = false; // Sentinel at Death's Door was used on this hit: crit effects are void.
                                // A Critical Hit's damage was re-rolled as a normal hit, and no later
                                // crit-triggered effect applies (the melee auto-crit vs a Paralyzed or
                                // Unconscious target, crit riders)

    // ── Damage (only meaningful when hit == true) ─────────────────────────
    std::vector<int> dice_results;  // individual die values (doubled on crit)
    int  damage_mod   = 0;          // ability-score modifier added to damage
    int  total_damage = 0;          // max(0, sum(dice) + damage_mod)
    std::vector<MagicDamage_t>    magic_damage_types;
    std::vector<PhysicalDamage_t> physical_damage_types;
    // Per-source damage breakdown, e.g. [("weapon",4),("rage",3)]. Sums to total_damage.
    std::vector<std::pair<std::string,int>> damage_breakdown;
    // Per-magic-type damage actually dealt (after the target's resistance/immunity multiplier),
    // indexed by MagicDamage_t. Read by on-hit riders that key off a specific type — e.g. the
    // vampiric "reduceHPMax" rider drains the HP maximum by the Necrotic damage dealt.
    std::array<int, NumMagicDamage_t> magic_damage_dealt{};
    // Encounter record (Step 5d, E20): the attack roll and the weapon damage roll of this hit;
    // -1 when not recording. Not serialized (a restored fight starts a fresh record).
    int  rec_attack_roll = -1;
    int  rec_damage_roll = -1;

    // ── Target outcome ────────────────────────────────────────────────────
    int  hp_before    = 0;
    int  hp_after     = 0;
    bool target_down  = false;  // hp_after <= 0

    // ── Forced movement (push/knockback) ──────────────────────────────────
    int  push_ft_applied = 0;   // feet the target was actually pushed

    // ── Thrown weapon (Attack::thrown) ────────────────────────────────────
    // This attack was resolved as a THROW. Set on a hit AND a miss — a thrown weapon leaves the
    // hand either way. thrown_item_id is the MapItem the weapon became where it landed; it stays
    // -1 for a weapon that comes back (Weapon::returns_after_throw — a Psychic Blade), which is
    // also the one case where no copy is spent.
    bool weapon_thrown  = false;
    int  thrown_item_id = -1;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Discrete weapon attack (attacker / target / weapon triple)
//  One concrete element of the RL action space; SpellAction is the other.
// ─────────────────────────────────────────────────────────────────────────────
struct Attack {
    int  attacker_idx = -1;    // index into BattleMap::placedAgents()
    int  target_idx   = -1;
    int  weapon_idx   =  0;    // index into attacker's weapons list
    bool is_offhand   = false; // off-hand attack: proficiency bonus not added to hit
    bool no_ability_damage = false; // Cleave: do not add a positive ability modifier to damage
    std::string attack_slot = "";   // "action" or "bonus" — set by Python to indicate attack type
    bool opportunity = false;       // this attack is an Opportunity Attack (set on the OA path) —
                                    // a Speedy target imposes Disadvantage on it
    // THROW this weapon instead of swinging it (requires Weapon::thrown). The attack reaches
    // long_range_ft rather than reach_ft, and the weapon LEAVES THE THROWER'S HAND: one copy is
    // spent and lands on the ground as a MapItem at the target's cell (applyAttackResult), where
    // anyone may pick it up. Set by the GUI when the DM targets beyond the weapon's melee reach —
    // an attack that would otherwise be illegal, so a normal melee swing is never turned into a
    // throw by accident. NPC automation leaves this false, so no monster throws its weapon away.
    bool thrown = false;
    // Dhampir Vampiric Bite: how a bite that deals damage empowers the biter — 0 = not at all,
    // 1 = Drain (regain HP = the Piercing dealt), 2 = Strengthen (that much on the next attack
    // roll or ability check). Read only when the weapon is the "Vampiric Bite"; spends one use.
    int bite_empower = 0;
    // Polearm Master Pole Strike (GF5, D7): strike with the weapon's opposite end — its primary
    // damage die becomes 1d4 Bludgeoning for this attack only (ability mod and magic bonus stay).
    // Refused unless the attacker has the feat and the weapon is a Quarterstaff, a Spear, or a
    // Heavy Reach weapon (rules::poleStrikeWeapon). The GUI gates the Bonus Action timing.
    bool pole_strike = false;
    // Strike with an Unarmed Strike instead of the weapon in weapon_idx (Flurry of Blows). The
    // engine builds the strike itself (rules::resolveUnarmedStrike); weapon_idx is not read for it.
    bool unarmed_strike = false;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Spell action — used in TurnActions and as the RL spell action space
// ─────────────────────────────────────────────────────────────────────────────
struct SpellAction {
    int  caster_idx  = -1;   // index into BattleMap::placedAgents()
    int  spell_idx   =  0;   // index into caster's spells list
    int  slot_level  =  0;   // for player upcasting: slot level (1-9); 0 = base level / NPC mode
    // For Single geometry, only target_indices[0] is used.
    // For Line/Cone/Sphere, target_indices lists all cells/agents in the area.
    std::vector<int> target_indices;
    // Explicit target cell for area-of-effect origin (Line/Cone/Sphere).
    // Ignored for Single geometry.
    int  aoe_col = 0;
    int  aoe_row = 0;
    // Second aim point for oriented Rectangle "wall" spells (e.g. Wall of Fire):
    // the wall runs from (aoe_col,aoe_row) toward this endpoint, clamped to the
    // spell's length. -1 = unset → engine falls back to a centered box.
    int  aoe_col2 = -1;
    int  aoe_row2 = -1;
    // Sorcerer Metamagic applied to this cast (MetamagicNone = none). The SP cost is
    // deducted in executeSpell. Implemented: Careful, Distant, Empowered, Extended, Heightened,
    // Quickened, Seeking, Transmuted, Twinned. Subtle = flavor only.
    MetamagicOption metamagic = MetamagicNone;
    // Second Metamagic option on the same cast. Only honored when the caster may use two options:
    // either one of the pair is Seeking (the option that stacks with another, SRD p.66) or the
    // caster has Sorcery Incarnate (Sorcerer L7 with Innate Sorcery active — see
    // sorceryIncarnateActive). Otherwise executeSpell logs and ignores it (no SP spent). A duplicate
    // of `metamagic` is ignored too, so an option is never paid for twice.
    MetamagicOption metamagic2 = MetamagicNone;
    // Metamagic parameter data — only read for the matching option:
    std::vector<int> careful_targets;     // Careful: allies excluded from this spell's area, Sculpt-style
                                          // (honored up to the caster's CHA modifier).
    int transmuted_damage_type = -1;      // Transmuted: MagicDamage_t to convert the spell's elemental
                                          // damage into (Acid/Cold/Fire/Lightning/Poison/Thunder); -1 = none.
    // Cast-time element choice for spells whose damage type is chosen on each cast
    // (Chromatic Orb, Sorcerous Burst). When >= 0, executeSpell rewrites every
    // magic_damage_roll's type to this MagicDamage_t for this cast only (no persistent
    // mutation). Independent of Transmuted metamagic. -1 = use the spell's stored type.
    int damage_type_override = -1;
    // Chromatic Orb leap chain (GUI picker): ordered creatures the player wants the orb to
    // leap to, consumed one per leap as matching d8s occur. Each pick is still validated at
    // its hop (within 30 ft of the previous target, a living non-ally, not already hit). When
    // the list is empty/exhausted or a pick is invalid, the engine auto-selects the nearest
    // eligible enemy — so NPC, RL and headless casts (which have no picker) still leap.
    std::vector<int> chromatic_leap_targets;
    // Free cast (no spell slot expended). Set by features that grant a slot-free cast
    // (Bard College of Glamour — Mantle of Majesty casts Command without a slot). When true,
    // executeSpell skips the player slot decrement. The action economy (action/bonus) is still
    // charged by the caller.
    bool free_cast = false;
    // Call Lightning re-bolt (5c.5): "until the spell ends, you can take a Magic action to call down
    // lightning in that way again". Not a new cast: no slot, no Counterspell window, concentration kept;
    // the bolt uses the storm's stored slot level and must land within 60 ft of its cloud. Refused unless
    // the caster is concentrating on this Call Lightning. The caller charges the Action.
    bool rebolt = false;
    // Granted spell (SPECIES_PLAN.md D3): pay with one of the spell's free casts per Long
    // Rest instead of a slot. Refused when none is left. No slot, so the one-slot-per-turn
    // rule doesn't see it, and the spell is cast at its base level.
    bool use_grant = false;
    // Command spell word choice (only read when the cast is the Command spell): 0=Drop, 1=Flee,
    // 2=Grovel, 3=Halt, 4=Approach. -1 = caller did not specify → engine defaults to Halt. Applied
    // to each target that fails the save (see applyCommandEffect).
    int  command_word = -1;
    // Vistani Curse sub-choice (only read when the cast is a curse spell, curse_kind>0).
    // Meaning depends on the spell's curse_kind: vulnerability → encoded damage type
    // (0..NumMagicDamage_t-1 = magic, 100+i = physical); weakness → SaveAbility_t;
    // affliction → 0=Blinded, 1=Deafened, 2=Both. -1 = caller did not specify.
    // Also Hex's chosen ability (SaveAbility_t 0..5; -1 → the target's weakest save), which
    // Eldritch Hex (GOO Warlock L10) turns into save Disadvantage; and Antipathy/Sympathy's form.
    int  curse_choice = -1;
    // Overchannel (Evoker Wizard L14): when true, request maximum damage on this cast. The engine
    // honors it only for an Evoker L14+ casting a damaging spell of effective level 1–5; otherwise
    // it is ignored. The first use per Long Rest is free; each later use inflicts escalating
    // Necrotic damage on the caster (see executeSpell / Agent::Stats::overchannel_uses).
    bool overchannel = false;
    // Enhanced Necromancy (Grave Domain Cleric L17): request a second target for a single-target
    // Necromancy spell of level 5 or lower, or a Grave Domain spell, for one Channel Divinity use.
    // Honored (and paid) only when eligible and a second target was actually supplied.
    bool enhanced_necromancy = false;
    // Dispel Magic selection (the GUI's dispel picker): when a dispels_magic cast should end only
    // SPECIFIC ongoing effects the DM chose — rather than everything on the aimed creature/cell —
    // these carry the chosen structure ids (ActiveAgentCondition::condition_id / ActiveSpellEffect::
    // effect_id / ActiveTerrainEffect::id). All three empty = "dispel everything at the target" (the
    // pre-picker behavior, still used by NPCs, RL and tests). See CombatEngine::dispelSelected.
    std::vector<int> dispel_condition_ids;
    std::vector<int> dispel_spell_effect_ids;
    std::vector<int> dispel_terrain_ids;
    // Magic Circle / Hallow (only read when the cast's spell has creates_movement_ward). The
    // creature types this cast wards (an OR of Agent::CreatureTypeBit values, chosen in the GUI)
    // and the direction: ward_traps == false keeps the warded types OUT of the zone, true keeps
    // them IN (reverse Magic Circle). mask 0 = no ward placed (defensive; the GUI supplies a mask).
    uint32_t ward_creature_mask = 0;
    bool     ward_traps = false;
    // Forcecage (only read when casting Forcecage). false = the Cage form (20-ft barred cube): the
    // occupant is trapped but attacks/spells still pass through the bars both ways. true = the Box
    // form (10-ft solid cube): a two-way seal — the occupant can't attack or cast at anything outside
    // (only a CHA-saved teleport escapes), and nothing outside can attack, target, or reach into the
    // box either. Rides onto the applied Forcecaged condition's forcecage_sealed flag.
    bool     forcecage_sealed = false;
    // Wall of Force (only read when casting it): false = a line, true = a dome ring (Step 0 S2).
    bool     force_dome = false;
    // Wall of Force square box (user, 2026-12-17): a 20x20-ft ring of force cells round a 10x10-ft inside whose
    // top-left cell is (aoe_col, aoe_row). Takes precedence over force_dome.
    bool     force_square = false;
    // T7.2 Steel Wind Strike (Spell::strike_teleport_ft): where the caster lands after the strikes.
    // -1 = let the engine pick; an invalid cell falls back to the engine's pick too.
    int      teleport_col = -1;
    int      teleport_row = -1;
    // Enlarge/Reduce mode (MORE_SPECIES_PLAN.md MS2): false = Reduce (the stored spell, CON save),
    // true = Enlarge (applies Enlarged; no save when the target is the caster or an ally).
    bool     enlarge = false;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Dispel Magic: one dispellable ongoing spell aimed at a creature or cell
// ─────────────────────────────────────────────────────────────────────────────
// Structures created by the same cast group into one candidate (Hunger of Hadar's damage zone +
// its difficult terrain = one entry, one roll). The GUI enumerates these for its dispel picker so
// the DM ends exactly the right effect (a buff on an ally vs a debuff on an enemy, or one of several
// overlapping AoEs on a cell), then casts back the candidate's structure ids in SpellAction.
struct DispelCandidate {
    std::string      label;                 // spell/condition name shown in the picker
    int              owner_idx     = -1;    // caster who created the effect (-1 = unknown)
    int              level         = 1;     // effective level (auto-end if <= slot, else DC 10+level)
    bool             owner_is_ally = false; // owner is an ally of the dispel caster (buff-on-ally hint)
    int              spell_key     = -1;    // grouping spell_idx (for concentration cleanup); -1 = none
    std::vector<int> condition_ids;         // ActiveAgentCondition ids this candidate covers
    std::vector<int> spell_effect_ids;      // ActiveSpellEffect ids
    std::vector<int> terrain_ids;           // ActiveTerrainEffect ids
};

// ─────────────────────────────────────────────────────────────────────────────
//  Per-target outcome for a single spell application
// ─────────────────────────────────────────────────────────────────────────────
struct SpellTargetResult {
    int  target_idx   = -1;
    bool saved        = false;  // true → target passed saving throw (half damage)
    bool hit          = false;  // for AttackRoll spells: whether the roll succeeded
    int  d20          = 0;
    int  attack_mod   = 0;
    int  total_roll   = 0;
    int  target_ac    = 0;
    bool critical     = false;
    std::vector<int> dice_results;
    int  damage_mod   = 0;
    int  total_damage = 0;    // 0 for heals (see healing field)
    int  total_healing = 0;   // 0 for harm spells
    int  hp_before    = 0;
    int  hp_after     = 0;
    bool target_down  = false;
    int  save_d20     = 0;   // d20 rolled on a Save
    int  save_mod     = 0;   // total save modifier used (ability + prof + auras)
    int  save_dc      = 0;   // spell save DC the target rolled against
    std::string log_message;   // formatted log message for this target
    bool concentration_checked = false;  // whether concentration save was checked
    bool concentration_lost = false;     // whether target lost concentration
    int  push_ft_applied = 0;            // feet the target was actually pushed
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of dropping concentration
// ─────────────────────────────────────────────────────────────────────────────
struct DropConcentrationResult {
    bool dropped = false;
    std::string spell_name;
    std::vector<int> removed_terrain_ids;
    std::vector<int> removed_spell_effect_ids;
    std::vector<int> removed_condition_ids;
    std::vector<int> dismissed_summons;      // indices of summons tombstoned (removed_from_play) by this drop
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of Cleric Turn Undead (Channel Divinity)
// ─────────────────────────────────────────────────────────────────────────────
struct TurnUndeadResult {
    bool valid = false;            // caster was a Cleric L2+ with Channel Divinity available
    int  save_dc = 0;              // WIS save DC the undead rolled against
    int  sear_damage = 0;          // Radiant dealt to each failed undead (Sear Undead, L5+; 0 otherwise)
    std::vector<int> turned;       // undead that failed → Frightened + Incapacitated (ends on damage)
    std::vector<int> resisted;     // undead that made the save
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of Life Domain Preserve Life (Channel Divinity, L3+)
// ─────────────────────────────────────────────────────────────────────────────
struct PreserveLifeResult {
    bool valid = false;            // caster was a Life Cleric L3+ with Channel Divinity available
    int  pool  = 0;                // total HP to distribute (5 × cleric level)
    int  spent = 0;                // HP actually restored across all targets
    std::vector<int> healed;       // agent indices that received healing (parallel to amounts)
    std::vector<int> amounts;      // HP restored to each healed index
};

// Result of the Topple weapon-mastery prone save.
struct ToppleResult {
    bool valid = false;   // topple_available was set on the attacker (a qualifying hit had occurred)
    int  save_dc = 0;     // CON save DC = 8 + attacker's attack ability mod + prof bonus
    int  save_roll = 0;   // target's d20 + CON save mod
    bool toppled = false; // target failed the save and is now Prone
};

// Result of Charger's Charge Attack (2024): +1d8 damage or a push of up to 10 ft.
struct ChargeAttackResult {
    bool valid = false;          // charge_attack_available was set on the attacker (a qualifying hit)
    int  bonus_damage = 0;       // +1d8 chosen: damage dealt after the target's resistances
    int  pushed_ft = 0;          // push chosen: feet the target moved (0 if blocked)
    bool too_large = false;      // push chosen, but the target is more than one size larger (no push)
    int  hp_after = 0;           // the target's HP after the bonus damage
};

// Result of Shield Master's Shield Bash (2024): STR save, then push 5 ft or Prone on a failure.
struct ShieldBashResult {
    bool valid = false;          // shield_bash_available was set on the attacker (a qualifying hit)
    int  save_dc = 0;            // STR save DC = 8 + attacker's STR mod + prof bonus
    bool saved = false;          // the target made the STR save (no effect)
    int  pushed_ft = 0;          // feet pushed (push chosen, save failed; 0 if blocked)
    bool knocked_prone = false;  // Prone chosen, save failed, and the target is now Prone
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of Monk Stunning Strike: CON save or Stunned
// ─────────────────────────────────────────────────────────────────────────────
struct StunningStrikeResult {
    bool valid = false;     // stunning_strike_available was set and a Focus Point was spent
    int  save_dc = 0;       // CON save DC = the Focus save DC, 8 + WIS mod + prof bonus (SRD 5.2)
    int  save_roll = 0;     // target's d20 + CON save mod
    bool stunned = false;   // target failed the save and is now Stunned
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of Monk Warrior of the Open Hand — Open Hand Technique (SRD 5.2: Topple, Push or Addle)
// ─────────────────────────────────────────────────────────────────────────────
// Option codes for applyOpenHandRider / executeFlurryOfBlows. OpenHandToppleElsePush is the automated
// choice (the turn script): Topple, or Push a target that is already Prone.
inline constexpr int OpenHandTopple         = 0;
inline constexpr int OpenHandPush           = 1;
inline constexpr int OpenHandAddle          = 2;
inline constexpr int OpenHandToppleElsePush = 3;

struct OpenHandRiderResult {
    bool valid = false;        // open_hand_rider_available was set on the attacker
    int  option = -1;          // the option applied: 0=Topple, 1=Push, 2=Addle
    // Topple fields (DEX save or Prone)
    int  knockdown_save_dc = 0;   // the Focus save DC (8 + WIS + PB)
    int  knockdown_save_roll = 0; // target's d20 + DEX save mod
    bool target_knocked_prone = false;
    // Push fields (STR save or pushed up to 15 ft)
    int  push_save_dc = 0;
    int  push_save_roll = 0;      // target's d20 + STR save mod
    int  push_distance = 0;       // feet actually pushed (0 on a save or when blocked)
    // Addle field
    bool target_addled = false;   // the target can't make Opportunity Attacks until its next turn
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of Monk Warrior of Mercy — Hand of Healing (a Bonus Action heal)
// ─────────────────────────────────────────────────────────────────────────────
struct HandOfHealingResult {
    bool valid = false;                 // gate passed (Mercy Monk L3+, Focus Point, Bonus Action)
    int  amount_healed = 0;             // HP actually restored to the target
    bool condition_cleared = false;     // L6 Physician's Touch: a condition was also ended
    std::string cleared_condition = {}; // name of the condition ended (empty if none)
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of using a carried Item (potion, thrown flask, Net) — CombatEngine::useItem
// ─────────────────────────────────────────────────────────────────────────────
struct UseItemResult {
    bool valid = false;         // gate passed (item in the pack, target in range, action available)
    int  amount_healed = 0;     // HP actually restored (Heal items)
    std::string item_name = {}; // what was used (the row may be gone by the time we return)
    bool consumed = false;      // the last charge went — the item left the inventory

    // ── Thrown items (Acid, Alchemist's Fire, Holy Water, Net) ───────────────
    // The flask is spent whether it lands or not, so a thrown use with valid == true and
    // saved == true is a *successful throw that did nothing* — not a rejected action.
    int  save_dc     = 0;       // 8 + thrower's DEX modifier + Proficiency Bonus
    int  save_roll   = 0;       // target's DEX save total (0 when no save was rolled)
    bool saved       = false;   // target made the save (or auto-succeeded — a Huge+ creature vs a Net)
    int  damage_dealt = 0;      // damage after the target's Resistance/Immunity multiplier
    bool no_effect   = false;   // splashed harmlessly: Holy Water on anything but a Fiend/Undead
    std::string condition_applied = {};  // "Burning" / "Restrained", when the save failed
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of a Net escape attempt — see CombatEngine::escapeNet
// ─────────────────────────────────────────────────────────────────────────────
struct EscapeNetResult {
    bool valid   = false;   // gate passed (target is netted, actor is the target or within 5 ft)
    int  dc      = 0;       // DC 10 for a standard Net (Conditions::net_escape_dc)
    int  d20     = 0;       // raw die
    int  total   = 0;       // d20 + STR modifier
    bool freed   = false;   // check succeeded — the Net is cut away and Restrained ends
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of a Battle Master Maneuver (Trip, Menacing, Pushing)
// ─────────────────────────────────────────────────────────────────────────────
struct ManeuverResult {
    bool valid = false;             // maneuver_available was set on the attacker
    int  maneuver_type = -1;        // 0=Trip, 1=Menacing, 2=Pushing, 3=Goading, 4=Distracting, 5=Disarming, 6=Sweeping
    int  save_dc = 0;               // save DC for Trip/Menacing/Goading/Disarming
    int  save_roll = 0;             // target's d20 + save modifier
    bool condition_applied = false; // true if the effect landed (save failed / condition applied / sweep hit)
    int  push_distance = 0;         // feet pushed (Pushing maneuver only)
    bool too_large = false;         // Pushing: the target is Huge or bigger, so it is not moved
    int  extra_damage = 0;          // superiority-die damage dealt to the 2nd creature (Sweeping only)
    bool extra_target_down = false; // the 2nd creature dropped to 0 HP (Sweeping only)
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of an Arcane Archer on-hit Arcane Shot (ARCANE_ARCHER_PLAN.md AA2)
// ─────────────────────────────────────────────────────────────────────────────
struct ArcaneShotResult {
    bool valid = false;               // gate passed: a use was spent and the option resolved
    int  option = 0;                  // ArcaneShotOption
    int  die_total = 0;               // raw Arcane Shot dice rolled (before multipliers)
    int  damage = 0;                  // damage dealt to the hit target (after multipliers)
    int  save_dc = 0;                 // Arcane Shot DC (0 = no save: Bursting)
    int  save_roll = 0;               // the target's save total
    bool condition_applied = false;   // the save failed and the condition landed
    std::vector<int> splash_targets;  // Bursting: other creatures in the 10-ft emanation
    std::vector<int> splash_damage;   // Bursting: damage each of them took (parallel)
};

// Piercing / Seeking Shot (ARCANE_ARCHER_PLAN.md AA3): no attack roll, a DEX save per creature.
struct ArcaneShotSaveResult {
    bool valid = false;               // gate passed: a use was spent and the shot resolved
    int  option = 0;                  // ArcaneShotOption (Piercing or Seeking)
    int  die_total = 0;               // raw Arcane Shot dice rolled (2 dice, once for all targets)
    int  save_dc = 0;                 // Arcane Shot DC
    std::vector<int>  targets;        // each creature the shot reached
    std::vector<int>  save_rolls;     // its DEX save total (parallel)
    std::vector<bool> saved;          // it succeeded (parallel)
    std::vector<int>  damage;         // damage it took (parallel, after multipliers)
};

struct GraspingEscapeResult {
    bool valid = false;   // the target is held by a Grasping Shot and the actor can reach it
    int  dc    = 0;       // the archer's Arcane Shot DC
    int  d20   = 0;
    int  total = 0;       // d20 + STR modifier
    bool freed = false;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Flurry of Blows result (Monk: two bonus attacks with optional Open Hand rider)
// ─────────────────────────────────────────────────────────────────────────────
struct FlurryResult {
    AttackResult attack1;              // first unarmed strike
    AttackResult attack2;              // second unarmed strike
    AttackResult attack3;              // third unarmed strike (Monk L10 Heightened Focus)
    OpenHandRiderResult rider1;        // rider applied on first hit (if Way of Open Hand)
    OpenHandRiderResult rider2;        // rider applied on second hit (if Way of Open Hand)
    OpenHandRiderResult rider3;        // rider applied on third hit (if Way of Open Hand)
    HandOfHealingResult healing;       // Warrior of Mercy: the free Hand of Healing that replaced a strike
    bool valid = false;                // the Focus Point and Bonus Action were spent and the strikes ran
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of ticking an agent's terrain at the start of their turn
// ─────────────────────────────────────────────────────────────────────────────
struct TerrainTickResult {
    std::vector<int>        expired_terrain_ids;  // terrain effects that ran out this turn
    DropConcentrationResult concentration;        // populated if a concentration terrain expired
};

// ─────────────────────────────────────────────────────────────────────────────
//  Full result for a spell cast
// ─────────────────────────────────────────────────────────────────────────────
struct SpellResult {
    bool valid = false;
    int  spell_idx = -1;
    std::string spell_name;
    Spell::SpellAttack_t attack_type{Spell::AttackRoll};
    std::vector<SpellTargetResult> target_results;
    bool        concentration_replaced     = false;   // caster dropped previous concentration
    std::string prev_concentration_spell   = {};      // name of dropped spell
    std::vector<int> terrain_effect_ids    = {};      // ids of new terrain effects placed by this spell
    std::vector<int> light_effect_ids      = {};      // ids of new light effects placed by this spell
    bool cast_as_bonus_action              = false;   // Metamagic Quickened: cast as a Bonus Action this turn
    // Power Word Pain (T7.1, S4): the Pained caster failed its CON save, so the spell and the action
    // are wasted (valid stays true so the caller charges the action) but no slot or use is spent.
    bool wasted_by_pain                    = false;
    // T7.2 Steel Wind Strike: the cell the caster teleported to after the strikes (-1 = none).
    int  teleport_col                      = -1;
    int  teleport_row                      = -1;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Shove action — bonus action to push or knock prone a nearby target
// ─────────────────────────────────────────────────────────────────────────────
struct ShoveAction {
    int  attacker_idx = -1;    // index into BattleMap::placedAgents()
    int  target_idx   = -1;
    bool knock_prone  = false;  // true = knock prone; false = push 5ft
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of a shove attempt
// ─────────────────────────────────────────────────────────────────────────────
struct ShoveResult {
    bool valid        = false;
    bool success      = false;
    int  attacker_roll = 0;   // Athletics check total
    int  defender_roll = 0;   // Athletics or Acrobatics (whichever higher)
    int  push_ft_applied = 0; // feet actually pushed (0 if knocked prone)
    bool knocked_prone  = false;
    std::string log_message;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Pick-lock attempt — Sleight of Hand check vs a door's lock DC
// ─────────────────────────────────────────────────────────────────────────────
struct PickLockResult {
    bool valid   = false;   // false if the agent/door index was invalid
    bool success = false;   // true if the lock was opened
    int  roll    = 0;       // the raw d20
    int  total   = 0;       // d20 + Sleight of Hand bonus
    int  dc      = 0;       // the door's lock_dc
    std::string log_message;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Chests (plans/archive/ITEMS_AND_CHESTS_PLAN.md) — a trap going off, and the checks made
//  against a chest (Pick Lock, Break Open, Search for traps, Disarm).
// ─────────────────────────────────────────────────────────────────────────────
struct ChestTrapResult {
    bool fired     = false;   // the trap went off on this call
    int  save_roll = 0;       // d20 + save modifier
    int  save_dc   = 0;
    bool saved     = false;
    int  damage    = 0;       // after resistance / immunity
    bool poisoned  = false;   // the failed save left the creature Poisoned
    std::string log_message;
};

struct ChestCheckResult {
    bool valid   = false;     // false if the agent/chest was invalid or there was nothing to do
    bool success = false;
    int  roll    = 0;         // the raw d20 (0 = no roll was made)
    int  total   = 0;
    int  dc      = 0;
    ChestTrapResult trap{};   // set when the attempt set the trap off
    // Failed by 5 or more, but the trap waits: a Reborn may first add Knowledge from a Past Life
    // (MORE_SPECIES_PLAN.md D10). The caller re-runs the check, or calls triggerChestTrap.
    bool trap_deferred = false;
    std::string log_message;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Break-door attempt — Strength (Athletics) check vs a door's break DC
// ─────────────────────────────────────────────────────────────────────────────
struct BreakDoorResult {
    bool valid   = false;   // false if the agent/door index was invalid or nothing to break
    bool success = false;   // true if the door was smashed open
    int  roll    = 0;       // the raw d20
    int  total   = 0;       // d20 + Athletics (STR) bonus
    int  dc      = 0;       // effective break DC (door break_dc, +10 for an active Arcane Lock)
    std::string log_message;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Grapple action — initiate a grapple (contested Athletics check)
// ─────────────────────────────────────────────────────────────────────────────
struct GrappleAction {
    int  attacker_idx = -1;    // index into BattleMap::placedAgents()
    int  target_idx   = -1;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of a grapple attempt
// ─────────────────────────────────────────────────────────────────────────────
struct GrappleResult {
    bool valid        = false;
    bool success      = false;
    int  attacker_roll = 0;   // Athletics check total
    int  defender_roll = 0;   // Athletics or Acrobatics (whichever higher)
    int  escape_dc    = 0;    // DC for target to escape later (10 + attacker's Athletics)
    std::string log_message;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Result of a grapple escape attempt
// ─────────────────────────────────────────────────────────────────────────────
struct GrappleEscapeResult {
    bool valid        = false;
    bool success      = false;
    int  escape_roll  = 0;    // best of STR (Athletics) or DEX (Acrobatics) rolls
    int  escape_dc    = 0;    // DC attempted against
    std::string log_message;
};

// ─────────────────────────────────────────────────────────────────────────────
//  Concentration saving throw result (triggered when a concentrating agent takes damage)
// ─────────────────────────────────────────────────────────────────────────────
struct ConcentrationSaveResult {
    bool checked            = false;   // save was needed (agent was concentrating)
    int  save_d20           = 0;
    int  save_dc            = 0;
    int  con_mod            = 0;
    bool passed             = false;
    bool concentration_lost = false;
    std::string spell_name  = {};      // spell that was being concentrated on
};

// ─────────────────────────────────────────────────────────────────────────────
//  Active persistent effect (duration > 1 turn)
// ─────────────────────────────────────────────────────────────────────────────
struct ActiveEffect {
    int  caster_idx  = -1;
    int  target_idx  = -1;
    Spell spell;               // copy of the spell that created this effect
    int  turns_remaining = 0;  // decremented each time tickEffects() is called
};

// ─────────────────────────────────────────────────────────────────────────────
//  Initiative entry — one per agent, produced by CombatEngine::rollInitiative.
//
//  Sorted descending by total (highest acts first).  Ties broken by:
//    1. Higher initiative modifier (higher DEX acts first — passive tiebreaker).
//    2. Lower agent_idx (stable, deterministic).
// ─────────────────────────────────────────────────────────────────────────────
struct InitiativeEntry {
    int agent_idx = -1;
    int d20       =  0;   // raw die result (1–20)
    int modifier  =  0;   // DEX mod [+ prof_bonus if initiative_prof]
    int total     =  0;   // d20 + modifier
};

// ─────────────────────────────────────────────────────────────────────────────
//  One agent's choices for a single turn within a round.
//
//  Walk and fly are always triggered; the caller only specifies whether the
//  action and bonus action are weapon attacks (optional).  Non-attack uses
//  of the action or bonus action (e.g. dash, disengage) are represented by
//  leaving the corresponding field empty — the action/bonusAction hook on
//  the Agent still fires, signalling that the slot was consumed.
// ─────────────────────────────────────────────────────────────────────────────
struct TurnActions {
    int agent_idx = -1;

    // One or more weapon attacks for the Action slot (Extra Attack fills this
    // with multiple entries).  Empty means the action slot is used for
    // something else (dash, disengage, etc.).
    std::vector<Attack> attacks;

    // Weapon attacks for the Bonus Action slot (typically at most one,
    // e.g. off-hand TWF attack).
    std::vector<Attack> bonus_attacks;

    // One or more spell casts for the Action slot.
    std::vector<SpellAction> spell_actions;

    // Spell casts for the Bonus Action slot.
    std::vector<SpellAction> bonus_spells;
};

// ─────────────────────────────────────────────────────────────────────────────
//  TurnStartResult — outcome of beginTurn (paralysis save, etc.)
// ─────────────────────────────────────────────────────────────────────────────
struct TurnStartResult {
    bool turn_skipped = false;          // true if agent's turn should be skipped (e.g., paralyzed save failed)
    std::string skip_reason;            // reason for skip (e.g., "Hold Person (save failed)")
    std::string save_roll_message;      // log message from save roll (if any)
};

// ─────────────────────────────────────────────────────────────────────────────
//  CombatDecider interface — decision points for GUI (Python callback) vs RL/headless (default policy)
// ─────────────────────────────────────────────────────────────────────────────
struct BrutalStrikeCtx { int attacker_idx; int target_idx; int level; };
struct RecklessCtx     { int attacker_idx; };

// ── Reaction system ────────────────────────────
// A "window" is WHEN in resolution a reaction may fire. This pass wires only
// LeftReach (Opportunity Attacks); the rest are reserved for future consumers.
enum class ReactionWindow {
    LeftReach,          // a creature moved out of this reactor's reach (Opportunity Attack)
    OnHit, OnMiss,      // an attack resolved (future)
    OnDeclareCast,      // a spell was declared, not yet resolved (future, Counterspell)
    OnD20Seen,          // a d20 Test is visible pre-commit (future)
    OnSaveFail,         // a saving throw just failed (future, Countercharm)
    OnTurnStartNearby,  // a creature started its turn within range (future)
    OnAllyAttacked,     // an adjacent enemy attacked someone other than the reactor (Sentinel Guardian)
    OnAttackDeclared,   // an attack roll is about to be made against the reactor, before the d20 (Shadowy Dodge)
    AfterAttack,        // the attack has fully resolved; a follow-up the reactor earned (Shadowy Dodge teleport,
                        // Masterful Shots)
    AfterSave,          // a failed save was just turned into a success; a follow-up the saver earned
                        // (Arcane Archer Indomitable Teleport)
    EnteredReach        // a creature moved INTO this reactor's reach (Polearm Master Reactive Strike).
                        // Not an Opportunity Attack: Disengage doesn't stop it, Sentinel's halt doesn't apply
};

// One legal thing the reactor may do, ENUMERATED BY THE ENGINE so it is guaranteed
// legal (in range, resource available, right weapon category). The decider picks one
// of these rather than inventing an action — cheap validation + a discrete RL space.
struct ReactionOption {
    enum Kind { Skip, Weapon, Spell, Feature } kind{Skip};
    int  index{-1};        // weapon_idx or spell_idx into the reactor's loadout (-1 = Skip/Feature)
    std::string label;     // human-facing menu text (e.g. "[Weapon] Longsword")
    std::string feature;   // for Feature kind: a named reaction the engine resolves via a dedicated
                           // apply method ("Shield", later "Counterspell"/"ProtectiveField"/"Riposte")
};

// "ctx" = the full CONTEXT of one pending reaction decision. The engine fills it and
// hands it to the decider (auto path) or exposes it via pendingDecision() (GUI path).
// Generalizes the old OA-only ctx; window-specific payload fields stay default when unused.
struct ReactionCtx {
    ReactionWindow window{ReactionWindow::LeftReach};
    int reactor_idx{-1};   // who is being asked to spend their reaction
    int source_idx{-1};    // who triggered the window (the mover for an OA; for OnTurnStartNearby, the
                           // creature whose turn just started; for OnSaveFail, the creature that failed)
    std::vector<ReactionOption> options;   // engine-vetted legal choices (always incl. Skip)
    Cell source_cell{};    // LeftReach: the cell the source is leaving (mover stands here for the OA)
    int  d20_value{-1};    // OnD20Seen payload (future)
    int  spell_idx{-1};    // OnDeclareCast payload (future)
    int  damage{0};        // OnHit payload (future)
};

// The decider's answer: an intent struct (not a bare index) so it can carry parameters
// (sub-target, slot level, die) as richer reactions arrive. For an OA it is just
// {option = picked index}. The engine re-validates before applying.
struct ReactionResponse {
    int option{-1};        // index into ctx.options; -1 (or the Skip option) = no reaction
    int target_idx{-1};    // sub-target when needed (OA: leave -1 → defaults to source_idx)
    int cell_col{-1};      // destination cell when needed (Shadowy Dodge teleport: -1 = the engine's own pick)
    int cell_row{-1};
};

struct CombatDecider {
    virtual ~CombatDecider() = default;
    virtual std::vector<int> chooseBrutalStrike(const BrutalStrikeCtx&) { return {}; }
    virtual bool             chooseReckless(const RecklessCtx&)          { return false; }
    // The general reaction decision. Default = no reaction (correct headless fallback
    // until a real policy is provided). Replaces the old chooseOAResponse/OACtx.
    virtual ReactionResponse chooseReaction(const ReactionCtx&)          { return {}; }
};

// Flow-checkpoint transport: interactive flows (e.g. a move
// that provokes OAs) suspend at a decision point instead of blocking. The GUI polls
// pendingDecision(), draws the menu async, and routes the click back via submitDecision().
enum class FlowStatus { Completed, AwaitingDecision };

// What the engine is currently parked on. active=false when not parked.
struct PendingDecision { bool active{false}; ReactionCtx ctx; };

// One detected OA trigger along a move: `reactor` provokes because the mover leaves its
// reach; `left_cell` is the last cell still within reach (the mover stands there for the OA);
// `step` is the path index of that cell (events resolve in path order for stop-on-down).
// `entered` marks the Polearm Master Reactive Strike event instead (GF6): the mover ENTERS the
// reactor's reach, and `left_cell` is then the first cell inside it (the mover stands there for the strike).
struct ProvokeEvent { int reactor{-1}; Cell left_cell{}; int step{0}; bool entered{false}; };

// The result of one spell attack roll (analog of the weapon AttackResult's to-hit fields). Produced
// by rollSpellAttack; consumed by executeSpell's AttackRoll branch and carried across the OnHit Shield
// window for a single-target attack spell so the same roll the player saw is the one that lands.
struct SpellToHit {
    int  d20{0};
    int  attack_mod{0};
    int  total_roll{0};
    int  target_ac{0};
    bool critical{false};
    bool hit{false};
};

// The result of one spell saving throw (analog of SpellToHit). Produced by rollSpellSave; consumed by
// executeSpell's Save branch and carried across the OnSaveFail window so the same
// (possibly rerolled) save the player saw is the one that lands. Pass/fail vs DC only — no nat-1/nat-20
// auto rule on saves. A reaction (Countercharm / Indomitable) can only RAISE a failure → success.
struct SpellSave {
    int           target_idx{-1};   // who rolled this save (-1 = no preroll present)
    int           d20{0};           // the natural d20 (may be re-rolled by a reaction)
    int           save_mod{0};      // ability mod + (prof ? prof_bonus : 0); fixed across a reroll
    int           bonus{0};         // post-roll additive (Indomitable adds the Fighter level here); 0 normally
    int           total{0};         // d20 + save_mod + bonus
    int           dc{0};            // the spell save DC this roll was compared against
    bool          saved{false};     // total >= dc
    bool          auto_fail{false}; // paralyzed/stunned/unconscious vs STR/DEX → can't be helped; skip window
    SaveAbility_t ability{SaveStr}; // which save (for the menu label)
};

// Resumable state for one in-flight spell cast that may be interrupted at the OnDeclareCast window
// beginCast wraps executeSpell with this pre-resolution window: reactors
// (this pass: Magic Missile targets that can cast Shield) react before the cast resolves. A
// single-target AttackRoll spell additionally opens an OnHit Shield window after the to-hit roll
// (the spell analog of beginAttack's OnHit window — see rollSpellAttack/maybeDefenderShieldInlineSpell).
struct InFlightCast {
    bool active{false};
    bool interactive{false};        // GUI suspends at checkpoints; auto driver resolves inline
    SpellAction action;             // the declared cast (resolved by executeSpell once the window closes)
    std::vector<int> reactors;      // eligible OnDeclareCast reactors, in order
    std::size_t cursor{0};
    bool countered{false};          // set by a successful Counterspell (step 2) → cast fizzles, slot kept
    SpellResult result;             // filled when the cast resolves
    // ── single-target spell-attack OnHit Shield window (GUI suspend) ──
    bool       has_preroll{false};      // the to-hit was rolled in advanceCast; executeSpell consumes it
    int        preroll_target{-1};      // the target the pre-rolled to-hit applies to
    SpellToHit preroll{};               // the pre-rolled to-hit (updated by applyCastReaction if Shielded)
    bool       attack_window_done{false}; // the OnHit Shield window was offered once (don't re-open on resume)
    // ── OnSaveFail window (nearby creatures may reroll a FAILED save → possible success) ──
    // A Save-type spell pre-rolls every target's save here so executeSpell's Save branch consumes the
    // (possibly Countercharm/Indomitable-rerolled) result instead of rolling fresh. Mutually exclusive
    // with the attack window above (a spell is either AttackRoll or Save), so the phases never interleave.
    bool                            has_save_preroll{false};  // save_prerolls populated; executeSpell consumes them
    std::vector<SpellSave>          save_prerolls;            // one per target of the Save-type spell (target_idx-keyed)
    bool                            save_window_built{false}; // failed-save reactor pairs computed once (after the rolls)
    std::vector<std::pair<int,int>> savefail_pairs;          // (failed-save target_idx, eligible reactor_idx), in order
    std::size_t                     savefail_cursor{0};       // next pair to offer
    int                             indomitable_teleport_reactor{-1}; // Arcane Archer L15 who just succeeded with
                                                              // Indomitable: the AfterSave teleport window is owed
    // ── Counterspell-as-cast: a nested cast whose effect is a deferred CON
    //    save against counter_target_caster, resolved at pop time so a deeper Counterspell can negate it. ──
    bool is_counterspell{false};     // this in-flight cast is a Counterspell reaction (no AttackRoll/Save phase)
    int  counter_target_caster{-1};  // the caster whose spell this Counterspell would counter (= parent's caster)
};

// Resumable state for one in-flight move that may provoke OAs.
struct InFlightMove {
    bool active{false};
    bool interactive{false};        // true = GUI (suspend at checkpoints); false = auto driver
    int  mover_idx{-1};
    Cell origin{};                  // where the mover started (restored before the real move)
    Cell dest{};
    MovementType type{};            // value-init (0 = Walk); set in beginMove/resolveMove. Enumerator
                                    // names aren't visible here (MovementType is only fwd-declared).
    std::vector<ProvokeEvent> provokes;
    std::size_t cursor{0};          // next provoke to resolve
    bool mover_down{false};         // an OA dropped the mover → stop where it fell
    bool mover_halted{false};       // a Sentinel OA hit → speed becomes 0; stop at halt_cell, no further move
    Cell halt_cell{};               // the cell the Sentinel OA stopped the mover at (the provoke cell)
    std::vector<AttackResult> results;
};

// Resumable state for one in-flight attack that may open a defender reaction window between the
// attack roll and damage. determineAdvantage fills the pre-roll state
// + snapshots; the caller rolls (resolveAttack) into r; applyAttackResult finalizes (riders/damage/
// concentration). beginAttack parks here at the OnHit Shield window and submitDecision resumes (3b).
struct InFlightAttack {
    bool active{false};
    bool interactive{false};        // GUI suspends at the OnHit window; auto/RL resolves inline
    Attack action{};                // the declared attack
    Weapon w{};                     // resolved weapon (off-hand proficiency already applied)
    AttackResult r{};               // the rolled result (filled by resolveAttack between the phases)
    bool adv{false};
    bool dis{false};
    bool auto_hit{false};           // this attack auto-hits (vampire Bite vs a creature it has Grappled);
                                    // forced after the roll, before the defender windows (a nat 20 still crits)
    bool unerring_fired{false};     // Oath of Glory L20 Unerring Strike promoted this attack's miss → hit;
                                    // the once-per-turn flag is committed as the LAST attacker-conditions
                                    // write in applyAttackResult (a mid-attack write would be clobbered)
    bool peerless_fired{false};     // Boon of Combat Prowess (Peerless Aim) promoted this NPC's miss → hit;
                                    // peerless_aim_used committed as a late attacker-conditions write (as above)
    bool onhit_offered{false};      // the OnHit defender window (Shield / Uncanny Dodge) has been opened once
    // ── Shadowy Dodge (Gloom Stalker L15): a defender reaction BEFORE the roll, then a teleport after ──
    bool preroll_offered{false};    // the OnAttackDeclared window has been opened (or found empty) once
    bool rolled{false};             // the d20 has been rolled into r (a pre-roll park comes back here first)
    bool shadowy_dodge{false};      // the target took Shadowy Dodge: Disadvantage on this roll, teleport after
    bool applied{false};            // applyAttackResult has run (a post-attack park must not re-apply it)
    bool after_offered{false};      // the AfterAttack (Shadowy Dodge teleport) window has been opened once
    bool masterful_offered{false};  // the AfterAttack Masterful Shots window (Arcane Archer L18) was checked once
    // ── OnD20Seen window (nearby creatures may LOWER this attack roll → possible miss) ──
    std::vector<int> d20_reactors;        // eligible OnD20Seen reactors (Bend Luck / Cutting Words / Silvery Barbs)
    std::size_t      d20_cursor{0};       // next reactor to offer
    bool             d20_window_built{false}; // reactor list computed once, after the roll (before Shield)
    // ── Sentinel at Death's Door window (Grave clerics may halve the hit; after the defender's OnHit) ──
    std::vector<int> sentinel_reactors;        // eligible Grave clerics, built once after the defender window
    std::size_t      sentinel_cursor{0};       // next cleric to offer
    bool             sentinel_window_built{false};
    bool             sentinel_parked{false};   // the parked decision belongs to this window
    // ── Protective Field window (Psi Warriors may reduce the hit; after Sentinel at Death's Door) ──
    std::vector<int> pf_reactors;              // eligible Psi Warriors (the target itself included)
    std::size_t      pf_cursor{0};
    bool             pf_window_built{false};
    bool             pf_parked{false};         // the parked decision belongs to this window
    // ── Projected Ward window (Abjurers L6+ may soak the hit with their Arcane Ward; after Protective Field) ──
    std::vector<int> pw_reactors;              // eligible Abjurers (never the target itself)
    std::size_t      pw_cursor{0};
    bool             pw_window_built{false};
    bool             pw_parked{false};         // the parked decision belongs to this window
    // Pre-roll snapshots applyAttackResult needs (taken before this attack's own effects mutate state):
    bool can_use_brutal_strike{false};
    bool tgt_incapacitated_at_attack{false};
    bool tgt_unconscious_at_attack{false};
    bool consume_vex{false};
    bool consume_sap{false};
    bool consume_mocked{false};     // Vicious Mockery: this attack used the attacker's Mocked Disadvantage
    bool consume_distracted{false}; // Distracting Strike: this attack used the target's distracted_by Advantage
    bool attacker_was_hidden{false};
    int  atk_sz{1};
    int  tgt_sz{1};
    // This attack is a THROW (Attack::thrown AND the resolved weapon really has the Thrown property —
    // a Disarmed attacker swinging an improvised Unarmed Strike throws nothing). Decided in
    // determineAdvantage; applyAttackResult spends the copy and lays it on the ground.
    bool was_thrown{false};
};

// Resumable state for one in-flight TURN START that may open the OnTurnStartNearby window
// beginTurnFlow runs the synchronous beginTurn body, stores its result,
// then offers nearby creatures a reaction (Sentinel melee strike / Branches of the Tree grapple)
// against the creature whose turn just started. Unlike the cast/attack windows there is no pre-roll to
// consume — the reaction is a post-effect interrupt that does not alter the TurnStartResult.
struct InFlightTurn {
    bool             active{false};
    bool             interactive{false};  // GUI suspends at each reactor; auto driver resolves inline
    int              agent_idx{-1};        // the creature whose turn started (the window's "source")
    TurnStartResult  result{};             // the beginTurn outcome (GUI reads it after the flow finishes)
    std::vector<int> reactors;             // eligible OnTurnStartNearby reactors, in order
    std::size_t      cursor{0};            // next reactor to offer
    bool             window_built{false};  // reactor list computed once
};

// Macro-action kinds (NPC_LEARNING_PLAN.md D3 / Step 5): the Level 4 behaviours as discrete choices a
// policy picks between. The policy picks WHAT (kind + target); the existing executors do HOW.
//   Attack    — close on target_agent and swing (the Simple weapon turn, target forced).
//   Kite      — best ranged weapon at target_agent, keeping distance (the PreferRange turn, target forced).
//   AoE       — cast area blast spell_idx aimed at target_cell (target_agent's cell); approach first if needed.
//   Control   — cast control spell_idx at target_agent (single) or aimed at its cell (area).
//   Heal      — cast HP-heal spell_idx on ally target_agent (a Multiple heal fills up with other wounded allies).
//   Support   — cast buff spell_idx on ally target_agent (a Multiple buff fills up with other unbuffed allies).
//   Hide      — the PreferHide ambusher turn (its own targeting).
//   Dash      — Dash as the action and close on target_agent; no attack.
//   Disengage — Disengage as the action and move as far from the enemies as a normal move allows.
//   Dodge     — Dodge as the action and hold position.
//   Flee      — Dash as the action and run as far from the enemies as possible (opportunity attacks apply).
//   Buff      — spend the Action on a buff for the actor itself (Step 5b S6): self-aura spell spell_idx, or
//               Action-cost feature `feature`; then close on the nearest enemy with the remaining speed (a
//               ranged actor with an enemy already in range holds). Appended, so the kinds above keep their numbers.
// Blast (C17, Step 5c.7a): a directly targeted damage spell (Eldritch Blast, Guiding Bolt, Scorching Ray), cantrips
// included. Appended last so the older kinds keep their values.
enum class NpcMacroKind { Attack = 0, Kite, AoE, Control, Heal, Support, Hide, Dash, Disengage, Dodge, Flee, Buff, Blast };
inline constexpr int kNpcMacroKindCount = 13;

// The Action-cost features a Buff macro-action can take (Step 5b S6). A Buff spell candidate has feature -1.
enum class NpcBuffFeature { CoronaOfLight = 0, ElementalAttunement, PsychicVeil };
inline constexpr int kNpcBuffFeatureCount = 3;

// One candidate macro-action. Fields a kind doesn't use stay -1. `legal`: the action has work to do for
// this agent right now (a policy's choice is only executed when legal; the list keeps illegal candidates
// so a fixed ranking can skip past them, which is fallback rung 2).
struct NpcMacroAction {
    NpcMacroKind kind{NpcMacroKind::Attack};
    int  target_agent{-1};
    Cell target_cell{-1, -1};
    int  spell_idx{-1};
    bool legal{false};
    int  feature{-1};   // Buff only: an NpcBuffFeature, or -1 for a spell buff (spell_idx)
    // The slot a spell candidate casts at (C19, Step 5c.7a): 0 = the lowest slot that casts it, as before; > 0 = this
    // slot. A leveled spell that gains targets or dice from a higher slot also gets a candidate at the highest slot left.
    int  slot_level{0};
};

// Resumable state for one in-flight NPC-automation turn (NPC_AUTOMATION_PLAN.md Step 3). runNpcTurn
// can park mid-turn whenever an action it attempts (a move that provokes an OA, an attack that opens a
// defender/OnD20 window) suspends for a human reaction. The GUI driver resolves the window via
// submitDecision and then re-calls run_npc_turn, which must RESUME this turn — not restart targeting.
// This struct is the saved resume point: which target/weapon, how many attacks are left, and which
// phase the turn is in. active+agent_idx gate a resume vs a fresh turn.
struct NpcTurnState {
    bool active{false};
    int  agent_idx{-1};
    int  target_idx{-1};
    int  weapon_idx{0};          // slot 0..2 into the agent's weapons
    int  attacks_remaining{0};   // swings left in the Attack action (decremented BEFORE beginAttack so a
                                 // park-then-resume never repeats the swing that already resolved)
    enum Phase { PickAndMove, Attacking, Conceal, Done } phase{PickAndMove};
    // Single-cast turns (PreferAOE Step 6 + PreferControl/Heal/Support Steps 8-10): set TRUE immediately
    // before the single beginCast so a park-then-resume of the OnDeclareCast window does NOT re-cast —
    // submitDecision resolves the parked cast, then re-calls run_npc_turn, which sees this flag and simply
    // ends the turn (the spell already resolved). Shared by runAoeTurn and runCasterTurn.
    bool cast_launched{false};
    // Cast-turn approach: TRUE while a caster is MOVING to bring its spell into range before casting (an
    // out-of-range cast must never fall back to melee while a worthwhile spell is held). If that approach
    // move parks on an OA, the resume re-enters the same executor, sees this flag, and re-plans + casts
    // from the new cell (no second move). Shared by runAoeTurn (enemy approach) and runCasterTurn.
    bool cast_moving{false};
    // Multiattack recipe segments pending AFTER the current (weapon_idx, attacks_remaining) one.
    // Each is (weapon_slot, count). Empty ⇒ legacy single-weapon multiattack.
    std::vector<std::pair<int,int>> pending_segments;
    // PreferHide (Step 7): the Conceal tail phase runs after the attack loop when policy.conceal is set.
    // These cache the chosen conceal route + spell and gate the parkable primitives on resume (mirrors
    // cast_launched / cast_moving) so a park→resume does not re-move or re-cast.
    int  conceal_route{0};                // cached A/B/C/D route (NpcConcealRoute) so a resume is stable
    int  conceal_spell_idx{-1};           // chosen invis spell (route A bonus / route C action); -1 = none
    bool conceal_move_launched{false};    // post-attack cover move started (resume: don't re-move)
    bool conceal_act_launched{false};     // Hide/cast started (resume after Counterspell: don't re-cast)
    // Command (Flee): a commanded creature spends its whole turn running away by the fastest route and
    // takes no action. Set TRUE the moment the flee move is launched so a park→resume (an OA fired on the
    // way out) simply ends the turn instead of re-fleeing. Mirrors cast_moving / conceal_move_launched.
    bool flee_move_launched{false};
    // Horde Breaker (Hunter L3): the free extra attack after the attack loop. Set TRUE before its
    // beginAttack so a park→resume (a Shield / OnD20 window on that swing) never swings twice.
    bool horde_breaker_launched{false};
    // Stalker's Flurry Sudden Strike (Gloom Stalker L11): the free extra attack, launched at most once a
    // turn and flagged before its beginAttack for the same park→resume reason.
    bool sudden_strike_launched{false};
    // Step 5c: a Battle Master maneuver was spent this turn (C4: one a turn), and the Attack-action swings
    // launched so far (Action Surge follows an Attack action that actually swung).
    bool maneuver_used{false};
    int  swings{0};
    // Step 5c.2: Elemental Burst took this turn's Action (no Attack action follows), and the Monk's
    // Bonus Action step after the attacks already ran (a park→resume must not repeat it).
    bool elemental_burst_cast{false};
    bool monk_bonus_done{false};
    // Beast Master: the Ranger's last attack was traded for Beast's Strike (decided once a turn), and an
    // uncommanded companion's Dodge turn already ran (a park on its move must not re-Dodge or re-move).
    bool beast_strike_traded{false};
    bool companion_dodge_done{false};
    // Difficulty resolver park-safety: the strategy resolveStrategy chose when THIS turn launched, stamped
    // by runNpcTurn whenever the turn parks. The dynamic Level-4 resolution is state-dependent (it probes
    // the live planners), so a park→resume must reuse the strategy that launched the turn — re-resolving
    // after the game state changed mid-park could route the resume into the wrong executor and re-cast.
    // -1 = not stamped (fresh turn → resolve normally). Holds a NpcAutomationStrategy as int.
    int resolved_strategy{-1};
    // The macro-action a Policy turn launched (NPC_LEARNING_PLAN.md Step 5), stamped with resolved_strategy
    // so a park→resume re-enters the same macro. has_macro false = not a Policy turn.
    bool           has_macro{false};
    NpcMacroAction macro{};
};

// One entry in the NPC-turn visual event stream. While runNpcTurn drives an automated turn the
// engine records what happens — moves with the actual route walked, action announcements, and
// attack/save outcomes — so the GUI can PLAY the turn BACK as an animation: the token slides
// along `path`, `text` typewriter-scrolls above the actor, and outcome flashes / HP-bar drops /
// corpse removal land in narrative order instead of teleport-and-done. Headless callers never
// drain the buffer (a fresh turn clears it, so it stays bounded). Drained — moved out and
// cleared — via CombatEngine::takeNpcVisualEvents().
struct NpcVisualEvent {
    enum Kind { Move = 0, Announce = 1, Outcome = 2 };
    int  kind{Move};
    int  agent_idx{-1};      // Move/Announce: the acting agent; Outcome: the AFFECTED target (flash anchor)
    int  target_idx{-1};     // Announce only: the action's target (-1 = none / area)
    std::vector<Cell> path;  // Move only: the route actually taken (origin → … → dest, inclusive)
    std::string text;        // Announce: "X attacks Y with Z!"; Outcome: "Hit (7)" / "Miss" / "Saved" / "Failed"
    bool good{false};        // Outcome only: green flash (Hit/Saved) vs red (Miss/Failed) — the GUI's
                             // established FLASH_GOOD/FLASH_BAD convention
    int  hp_after{-1};       // Outcome only: target's hp_cur AFTER the action applied (synced HP-bar update)
    bool died{false};        // Outcome only: target died/was removed by this action (corpse removal waits for this)
};

// How an NPC strategy ranks candidate targets (NPC_AUTOMATION_PLAN.md Steps 3-5).
enum class NpcTargetPriority {
    Nearest,    // closest by footprint distance, ties → lowest HP (Simple / PreferTargetCaster)
    LowestHp,   // lowest current HP, ties → closest (PreferRange focus-fires the weakest enemy)
};

// PreferHide (NPC_AUTOMATION_PLAN.md Step 7) conceal routes, in preference order (PREFER_HIDE_PLAN.md).
//   RouteA — bonus-action self-Invisibility: attack (action) → retreat → bonus-cast invis. Best.
//   RouteB — cunning-action Hide: attack (action) → move to no-LoS cover → bonus-action Hide.
//   RouteC — action self-Invisibility (alternates cast/attack across rounds).
//   RouteD — no stealth tools: plain PreferRange kite (never idle).
enum class NpcConcealRoute { RouteA=0, RouteB, RouteC, RouteD };

// Combat role an agent plays, derived from its weapons + spells (NPC_AUTOMATION_PLAN.md "Difficulty-level
// → strategy mapping"). The difficulty resolver maps role + level → strategy. Caster = knows at least one
// COMBAT-RELEVANT spell (the classification_ignore_spells config list filters out flavor/utility spells
// like Speak with Animals so a Centaur Warden doesn't classify as a caster); else Ranged = owns a ranged
// weapon; else Melee. Classification rules are deliberately coarse — refinement is a planned follow-up.
enum class NpcRole { Melee = 0, Ranged, Caster };

// NPC archetype (NPC_LEARNING_PLAN.md D2 / Step 4): NpcRole refined — Caster splits on which Level 4 planner
// the kit feeds (AoE blasts → Blaster, control_priority spells → Controller, heals/buffs → HealerSupport).
// Each Level 5/6 policy is per archetype, and each archetype has a fallback chain (npcArchetypeChain).
enum class NpcArchetype { Melee = 0, Ranged, Blaster, Controller, HealerSupport };
inline constexpr int kNpcArchetypeCount = 5;

// Which rung of the Level 5/6 fallback chain (NPC_LEARNING_PLAN.md Step 4) produced a turn's strategy.
//   Heuristic  — not a policy turn: Levels 0-4, or Level 5/6 with no model loaded (clamped to Level 4).
//   TreeTop    — rung 1: the model's top-ranked action, legal and actionable now.
//   TreeRanked — rung 2: a lower-ranked action from the same model.
//   Archetype  — rung 3: the archetype's own strategies, then its secondary archetypes'.
//   Level4     — rung 4: the Level 4 resolver.
//   Simple     — rung 5: Simple, unconditionally. An agent never goes without a decision.
enum class NpcFallbackRung { Heuristic = 0, TreeTop, TreeRanked, Archetype, Level4, Simple };

// The record of one strategy resolution: who, at which difficulty level, classified as what, which rung
// decided, and the strategy it decided. runNpcTurn keeps the latest (CombatEngine::lastNpcDecision) so the
// trace and the Playback HUD can show it. A Policy decision also carries the macro-action it chose.
// One buff an automated turn fired outside its macro-action (NPC_LEARNING_PLAN.md Step 5b): the
// turn-start buff phase (Rage, Hunter's Mark, Tides of Chaos, …) or a free buff taken with the Attack
// action (Sacred Weapon, Vow of Enmity). target is the creature it names (-1 = none / the actor itself).
struct NpcBuffRecord {
    std::string name;
    int         target{-1};
};

struct NpcDecision {
    int                   agent_idx{-1};
    int                   level{0};      // the agent's difficulty level as set (before any clamp)
    NpcArchetype          archetype{NpcArchetype::Melee};
    NpcFallbackRung       rung{NpcFallbackRung::Heuristic};
    NpcAutomationStrategy strategy{};    // value-initialised = Simple (0)
    bool                  has_macro{false};   // strategy == Policy: `macro` is the chosen macro-action
    NpcMacroAction        macro{};
    std::string           macro_text;         // "Control: Hold Person → Goblin" (trace / Playback HUD)
    std::vector<NpcBuffRecord> buffs;         // buffs the turn fired besides its macro (Step 5b), in order
};

// One entity observation (NPC_LEARNING_PLAN.md D4 / Step 5): a fixed-width float token per creature the
// actor can perceive (self first, then by agent index) plus one map-summary token. Field names and order:
// CombatEngine::entityObservationFields() / mapObservationFields().
struct NpcEntityObservation {
    int actor_idx{-1};
    std::vector<int>                agent_indices;     // creature_tokens[i] describes agent agent_indices[i]
    std::vector<std::vector<float>> creature_tokens;
    std::vector<float>              map_token;
};

// The behavioural knobs that distinguish one NPC strategy from another, fed to the single shared
// turn executor runWeaponTurn. Each runNpcTurn dispatch case builds one of these from a strategy enum
// value; the executor itself is strategy-agnostic. Defaults reproduce the Simple (preferMelee) strategy.
struct NpcStrategyPolicy {
    bool prefer_caster      = false;   // restrict targets to enemy spellcasters when any are attackable (Step 4)
    bool prefer_ranged      = false;   // pick the best RANGED weapon (else fall back to best melee) (Step 5)
    bool kite               = false;   // position to MAXIMISE distance from enemies among in-range cells (Step 5)
    bool conceal            = false;   // after attacking, run the Conceal tail phase: hide/go-invisible each turn (Step 7)
    NpcTargetPriority priority = NpcTargetPriority::Nearest;
    // A macro-action's chosen target (NPC_LEARNING_PLAN.md Step 5): the first pick is this agent, and an
    // unreachable target is closed on (Dash) rather than swapped for a reachable one. -1 = the policy above.
    int  forced_target      = -1;
};

// ── The weapon turn's plan (WIN_PROB_PLAN W3a, T3) ───────────────────────────
// What runWeaponTurn decides without a die, as pure builders it reads. Each stage is built at the
// moment the executor takes it, on the state it then has (Elemental Burst, Shadow Step, Misty
// Wanderer, a Dash and the Monk's Bonus Action may mutate the board between stages);
// buildWeaponTurnPlan composes them on the state as it stands, for the forecast.

// The pick: target, weapon, and the multiattack segments.
struct WeaponTurnPick {
    int  target_idx{-1};
    int  weapon_idx{-1};          // the first segment's weapon (recipe), else the selected weapon
    bool has_recipe{false};       // a deliverable multiattack recipe seeded the turn
    int  attacks{0};              // swings in the first segment: the recipe's count, else num_attacks ≥ 1
    std::vector<std::pair<int,int>> pending_segments;   // (slot, count) after the first; may hold the
                                                        // grapple-bite segment (no recipe)
};

// How the creature gets to a striking cell.
enum class WeaponApproachKind {
    SwingInPlace,    // in reach (or a kiter with no better cell): swing where it stands
    MoveThenSwing,   // move to `dest` (or stay, a kiter already on it) then swing at `target_idx`
    Retarget,        // the pick is unreachable: move to `dest` and swing at the reachable `target_idx`
    BonusDash,       // Cunning Action Dash, then swing at `target_idx` (dest re-found on the dashed budget)
    NoReach,         // nobody reachable even with a Bonus-Action Dash: see WeaponNoReachPlan
};
struct WeaponApproachPlan {
    WeaponApproachKind kind{WeaponApproachKind::SwingInPlace};
    int  target_idx{-1};
    Cell dest{0, 0};
    bool move{false};             // dest differs from where it stands
    int  dashed_budget{0};        // BonusDash / NoReach: the budget the Dash probe used
};

// No striking cell this turn: spend the Action on a Dash toward the target if it buys a closer cell,
// else a teleport spell, else hold. After Elemental Burst (the Action is gone) only a plain approach.
enum class WeaponNoReachKind { PlainApproach, ActionDash, TeleportOrHold, Hold };
struct WeaponNoReachPlan {
    WeaponNoReachKind kind{WeaponNoReachKind::Hold};
    Cell dest{0, 0};
};

enum class WeaponTurnPlanKind {
    NoTarget,        // nobody attackable: pass (or, concealing, ambush / hold hidden)
    ConcealCast,     // PreferHide Route C, not yet invisible: the Action casts Invisibility, no attack
    Attack,          // the pick + approach below
};
struct WeaponTurnPlan {
    WeaponTurnPlanKind kind{WeaponTurnPlanKind::NoTarget};
    bool               kite{false};          // policy.kite, or a PreferHide Route D creature
    MovementType       move_type{};             // value-init = Walk (only fwd-declared here)
    WeaponTurnPick     pick;
    WeaponApproachPlan approach;
    WeaponNoReachPlan  no_reach;             // approach.kind == NoReach
    // Turn steps that mutate the board before the approach is decided, and that this composition
    // does not apply (it reads the state as it stands): "Elemental Burst", "Shadow Step", "Misty Wanderer".
    std::vector<std::string> unmodelled;
};

// One segment's swing target, decided between swings (the retarget rule and the grapple bite).
enum class WeaponSegmentStep { Swing, SkipSegment, EndTurn };

// ── The rider rules (W3a, T4) ────────────────────────────────────────────────
// npcBeforeSwing / npcAfterSwing spend riders by fixed rules; each rule is a pure decider of (state,
// this swing's outcome) that the roller applies. Random picks are returned as the set drawn from
// uniformly.
struct NpcRecklessChoice {
    bool applies{false};          // a Barbarian 2+ with a Strength (melee or thrown) weapon: Reckless on
    bool declare_brutal{false};   // level 9+, Brutal Strike not yet used this turn
};
// What npcAfterSwing reads once, before any rider is spent.
struct NpcSwingSnapshot {
    Agent::Conditions c0;
    Agent::Stats      s0;
    bool target_up{false};        // the target is alive and in play
    bool turn_state{false};       // this creature's automated turn is running (tracks maneuver_used)
    bool maneuver_done{false};    // a maneuver was already spent this turn
    bool dice_left{false};        // Superiority Dice remain
};
struct NpcBrutalStrikeChoice {
    bool take{false};
    std::vector<int> known;       // effects drawn from, uniformly without replacement
    int  want{1};                 // how many (2 from level 17)
};
enum class NpcSneakChoice { None, Lapse, Apply };   // no offer / offer lapses unused / dice on this hit
struct NpcLifedrinkerChoice {
    bool take{false};
    bool heal{false};             // spend a Hit Die to heal (hurt)
};

// W3b3b (U6): the Monk's Bonus Action after its Attack action, as npcMonkBonusAction takes it.
enum class NpcMonkBonusKind { None, Flurry, HandOfHealing, MartialArts };
struct NpcMonkBonusChoice {
    NpcMonkBonusKind kind{NpcMonkBonusKind::None};
    int target{-1};               // the strikes' target (Flurry, Martial Arts)
    int heal{-1};                 // Mercy: who Hand of Healing heals (in a Flurry, in place of a strike)
    int rider{-1};                // the Flurry's Open Hand rider option (-1: none)
};

// W3b3b (U7): the spare Bonus Action's first four options, in npcSpareBonusAction's order. None: none
// of them; the executor then tries the rest (Bardic Inspiration, Mantle of Majesty, …) as before.
enum class NpcSpareBonusKind { None, HealingLight, Clairvoyant, WarPriest, PsychicBlade };
struct NpcSpareBonusChoice {
    NpcSpareBonusKind kind{NpcSpareBonusKind::None};
    int target{-1};               // who it heals, bonds, or attacks
    int weapon{-1};               // War Priest / the Psychic Blade: the weapon slot
    int dice{0};                  // Healing Light: the dice asked for
};

// The chosen AoE cast for a PreferAOE turn (NPC_AUTOMATION_PLAN.md Step 6): which spell to cast and the
// aim cell that maximizes the net enemies caught in its area. spell_idx == -1 means no AoE was worth
// casting (no available area spell catches at least one net enemy) → the turn falls back to weapons.
struct NpcAoePlan {
    int  spell_idx   = -1;   // index into the caster's spells list (== SpellAction.spell_idx)
    Cell aim{0, 0};          // aoe_col / aoe_row aim point
    int  net_enemies = 0;    // enemies caught minus allies caught (friendly-fire aware; 0 when spell_idx<0)
};

// Which family of caster turn is being driven (NPC_AUTOMATION_PLAN.md Steps 8-10). Selects the planner
// runCasterTurn calls; the executor itself (approach + single parkable cast + weapon fallback) is intent-
// agnostic, mirroring how NpcStrategyPolicy parameterizes the one shared runWeaponTurn.
enum class CasterIntent { Control, Heal, Support, Blast };

// Pre-attack probability analysis for one NPC-automation attack (reported to the combat log just
// before the swing). Read from the Layer 1 forecast (WIN_PROB_PLAN W2c): the same to-hit, advantage
// and damage specs the resolver rolls, with the automatic on-hit riders, as if the target were in
// reach. Not in it: reactions, Legendary Resistance, and riders that need a choice (Layer 2).
struct NpcAttackAnalysis {
    double p_hit{0.0};            // chance the attack hits (crit auto-hit and nat-1 auto-miss included)
    double p_drop_given_hit{0.0}; // chance a HIT drops the target to 0 HP
    bool   advantage{false};      // estimated roll state the probabilities were computed with
    bool   disadvantage{false};
};

// The chosen spell cast for a caster turn (PreferControl/Heal/Support), generalizing NpcAoePlan. A planner
// returns the best cast it can make FROM THE CURRENT CELL (range + LoS gated, like npcPlanAoeCast):
//   · spell_idx >= 0            → cast spell_idx at target_indices / aim this turn.
//   · spell_idx < 0, approach>=0 → nothing castable from here, but a worthwhile spell exists and could reach
//                                  agent[approach_target] by closing distance → runCasterTurn moves + re-plans.
//   · spell_idx < 0, approach<0  → no relevant spell at all → runCasterTurn falls back to a weapon turn.
struct NpcCastPlan {
    int  spell_idx = -1;              // index into the caster's spells list (== SpellAction.spell_idx)
    std::vector<int> target_indices; // chosen targets (Single: one; Multiple: up to num_targets)
    Cell aim{0, 0};                  // aoe_col / aoe_row aim point (area control spells; == target cell for Single)
    double score = 0.0;              // planner ranking score (net enemies / missing HP / buff count); 0 when spell_idx<0
    int  approach_target = -1;       // ally/enemy to close on when spell_idx<0 but a relevant spell is held; -1 = none
};

// What castFinalTargets settled that executeSpellBody logs (W3b3c): the Share Spells companion added
// (-1: none) and the allies Sculpt Spells shaped the area around.
struct CastTargetNotes {
    int              share_companion = -1;
    std::vector<int> sculpted;
};

// ── Wild Magic Surge (College of Wild Magic) ─────────────────────────────────
// The engine ROLLS d100 on the curated surge table and classifies the effect band
// (1-10); applying the effect is the caller's job (effects range from a simple heal
// to harder cases — see known_limitations.md). effect == 0 means no surge happened
// (the caller was not a L3+ Wild Magic Sorcerer).
struct WildMagicSurgeResult {
    int d100_roll = 0;   // 1-100 rolled (0 = no surge)
    int effect    = 0;   // 1-10 table band (0 = no surge)
    std::string description;
};

// Result of offering a Wild Magic Surge (the trigger + roll phase, BEFORE the effect is applied).
// Lets the GUI present a choice for Controlled Chaos (L14: two rolled bands) and Tamed Surge (L18:
// any band). For a plain L3-13 surge `options` holds one band; resolveWildMagicSurge() then applies.
struct WildMagicSurgeOffer {
    bool surged          = false;  // did a surge actually trigger this cast?
    std::vector<int> options;      // candidate bands 1-10 (1 normally; 2 with Controlled Chaos)
    bool can_choose_any  = false;  // Tamed Surge (L18): caller may pick ANY band 1-10
    bool tides_expended  = false;  // pass back to resolveWildMagicSurge so it recharges Tides
};

// Central reaction-eligibility predicate: true iff this creature may still spend its Reaction right
// now. Unifies the three blockers scattered across ~40 gate sites — the reaction is spent
// (reaction_used), the creature is Incapacitated, or its reactions have been denied outright (Balor
// Lightning Blade → reactions_denied, which unlike reaction_used survives the target's own turn
// reset). A namespace-scope free function so both CombatEngine members and the file-local reaction
// helpers (d20ReactorBase, …) can call it. New reaction windows must gate through this so
// DenyReactions blocks them too. Time Stop (SP7) freezes everyone but its caster (time_frozen).
[[nodiscard]] inline bool canTakeReaction(const Agent::Conditions& c) noexcept {
    return !c.reaction_used && !c.incapacitated && !c.reactions_denied && !c.time_frozen;
}


}  // namespace rpg
