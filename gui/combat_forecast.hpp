#pragma once
// ─────────────────────────────────────────────────────────────────────────────
//  Layer 1 specs (WIN_PROB_PLAN.md W2, decision L1): one description, two consumers.
//
//  A spec is everything a resolver's dice depend on, read from the engine with no RNG, no logging
//  and no state change. The live roller (rollToHit, rollDamage, rollSpellAttack, rollSpellSave)
//  builds the spec and rolls what it says; the forecast (W2b) reads the same spec and convolves it.
//  So the two cannot drift.
//
//  One-shot state the roll will spend (a pending Portent die, Bardic Inspiration, a held
//  advantage, the Eldritch Strike tag, Vicious Mockery) is READ into the spec and CONSUMED only
//  by the roller, at the point it always was.
// ─────────────────────────────────────────────────────────────────────────────

#include "agent.hpp"
#include "combat_types.hpp"
#include "weapon.hpp"

#include <climits>
#include <string>
#include <vector>

namespace rpg {

// A signed die added to a d20 Test's total: Bless (+d4), Bane (-d4), Synaptic Static (-d6), the
// target's Blade Ward (-d4). `rec` names it in the encounter record, `tag` on the to-hit log line.
struct BonusDie {
    int         sign  = +1;
    int         sides = 4;
    const char* rec   = "";
    const char* tag   = "";
    bool        target_side = false;   // the target's effect (Blade Ward), not the roller's
};

// An advantage / disadvantage source, in the order the resolver checks it. sign +1 / -1, or 0 for a
// log-only line (Spell Sniper's "no Disadvantage"). `rec` (may be null) goes to the encounter record;
// `log` (may be empty) to the combat log, already formatted.
struct AdvSource {
    int         sign = 0;
    const char* rec  = nullptr;
    std::string log;
};

// The d20 Test common to an attack roll and a save.
struct D20Spec {
    bool advantage    = false;  // after every source above, before the held one-shot grant
    bool disadvantage = false;
    int  held         = 0;      // the held one-shot grant the roll will spend: +1 adv, -1 dis, 0 none
    int  armed_portent = -1;    // a Diviner's armed Portent for this roller (d20TestFor), -1 none
    int  pending_portent = -1;  // ctx pending_portent_die_ (the next roll() takes it), -1 none
    int  roll_bonus   = 0;      // ctx pending Bardic Inspiration (added to the d20 Test total)
    bool luck         = false;  // Halfling Luck: a natural 1 is rerolled once
    bool trance       = false;  // Clockwork Trance of Order: a kept d20 of 9 or lower counts as 10
};

// rollToHit's spec: a weapon attack roll.
struct ToHitSpec {
    D20Spec               d20;
    int                   attack_mod     = 0;   // ability + prof + Archery + item + weapon + Sacred Weapon
    int                   exhaustion_pen = 0;   // 2 × exhaustion level, subtracted
    std::vector<BonusDie> bonus_dice;           // rolled before the d20, in this order
    int                   crit_threshold = 20;
    int                   target_ac      = 0;
};

// One group of damage dice of one type (rollDamage).
struct DamageGroup {
    int         num_dice    = 0;      // crit doubling already applied
    int         die_size    = 0;
    bool        gwf         = false;  // Great Weapon Fighting: a 1 or 2 counts as 3
    bool        reroll_ones = false;  // Tavern Brawler: a 1 is rerolled once
    bool        magic       = false;  // the type is a MagicDamage_t, else a PhysicalDamage_t
    int         type        = 0;
    float       mult        = 1.0f;   // the target's multiplier for that type
    bool        primary     = false;  // the flat bonus shares this group's type (scaled together)
    const char* type_name   = "";
};

// rollDamage's spec: a weapon hit's damage.
struct DamageSpec {
    bool                     critical    = false;
    std::vector<DamageGroup> groups;               // rolled in this order
    int                      ability_mod = 0;
    int                      weapon_flat = 0;
    int                      damage_mod  = 0;      // ability_mod + weapon_flat
    float                    mod_mult    = 1.0f;   // the primary type's multiplier; flat + primary dice round once
    int                      size_die    = 0;      // Enlarge +1d4 / Reduce -1d4, unscaled
    bool                     enfeebled   = false;  // Ray of Enfeeblement: -1d8, unscaled
};

// A marked-target rider on a weapon hit (Hunter's Mark / Hex), resolveAttack's automatic dice.
struct MarkRiderSpec {
    bool  applies  = false;
    int   num_dice = 0;     // crit doubling already applied
    int   die_size = 0;
    int   type     = 0;     // MagicDamage_t
    float mult     = 1.0f;
};

// rules::saveModFor's spec: the flat modifier and the dice the save adds after the d20.
struct SaveModSpec {
    int ability = 0, proficiency = 0, aura = 0, items = 0;
    bool blessed = false;   // +1d4, rolled first
    bool baned   = false;   // -1d4
    [[nodiscard]] int flat() const noexcept { return ability + proficiency + aura + items; }
};

// rollSpellAttack's spec.
struct SpellAttackSpec {
    bool                   valid = false;
    std::vector<AdvSource> sources;          // replayed by the roller, in order
    bool                   consume_mocked = false;          // Vicious Mockery is spent
    bool                   consume_strike_exposed = false;  // Stunning Strike's exposure is spent
    D20Spec                d20;
    int                    attack_mod = 0;   // rules::spellAttackModFor
    std::vector<BonusDie>  bonus_dice;       // rolled after the d20, in this order
    int                    crit_threshold = 20;
    int                    target_ac = 0;
    bool                   seeking = false;  // Seeking Spell: a miss is rerolled once
};

// rollSpellSave's spec.
struct SpellSaveSpec {
    bool                   valid = false;
    SaveAbility_t          ability = SaveStr;
    int                    dc = 0;
    std::vector<AdvSource> sources;
    bool                   consume_eldritch_strike = false;
    bool                   auto_fail = false;
    bool                   majesty_auto_fail = false;    // Mantle of Majesty (the log line differs)
    bool                   auto_success = false;
    bool                   charm_auto_success = false;   // Mental Prison (else Sleep)
    D20Spec                d20;                          // advantage folds only when no auto result
    SaveModSpec            mod;
    int                    min_total = INT_MIN;          // Indomitable Might: the total is at least this
};


// determineAdvantage's spec (L10): a weapon attack's validation past the Sanctuary save, its
// advantage / disadvantage, the resolved weapon, and the one-shot state the roll spends.
struct AttackAdvSpec {
    bool  pre_blocked  = false;     // charmed by the target / slipped / gaseous (forecast only)
    int   sanctuary_dc = -1;        // the target's Sanctuary ward: a WIS save or the attack is lost (forecast only)
    std::vector<AdvSource> events;  // record + log lines, in order (replayed by determineAdvantage)
    bool  blocked       = false;    // the attack is illegal (range, LoS, uses, darkness, …)
    bool  throw_decided = false;    // was_thrown was worked out (the roller copies it only then)
    bool  was_thrown    = false;
    Weapon w{};                     // the weapon as rolled (Pole Strike, Disarmed, reach, companion Force)
    bool  adv = false, dis = false; // after Brutal Strike / Elusive / Trance of Order
    bool  is_ranged = false;
    bool  auto_hit  = false;        // a miss is forced to a hit (a vampire's Bite vs a Grappled target)
    bool  brutal_strike   = false;  // the declared Brutal Strike is taken on this roll
    bool  elusive_negates = false;  // log lines only
    bool  trance_negates  = false;
    bool  tgt_incapacitated_at_attack = false, tgt_unconscious_at_attack = false;
    bool  consume_vex = false, consume_sap = false, consume_mocked = false, consume_distracted = false;
    bool  consume_strike_exposed = false;
    bool  attacker_was_hidden = false;
    int   atk_sz = 1, tgt_sz = 1;
};

// executeSpell's damage, per target (L11). Which branch is rolling: a hit with a spell attack, a
// Potent Cantrip miss (half), or a save (fail and success both come from the same dice).
enum class SpellDamageMode { AttackHit, AttackMiss, Save };

struct SpellDamageGroup {
    bool  magic     = true;    // a MagicDamage_t roll, else a PhysicalDamage_t one
    int   type      = 0;
    int   num_dice  = 0;       // upcast / cantrip scaling, Toll the Dead and crit doubling applied
    int   die_size  = 0;
    int   bonus     = 0;       // the roll's flat bonus (the attack-hit branch adds none: today's rule)
    bool  adept     = false;   // Elemental Adept: a 1 counts as a 2
    bool  burst     = false;   // Sorcerous Burst: each 8 adds a d8 (a new 8 another), up to burst_cap
    bool  affinity  = false;   // Draconic Elemental Affinity lands here (+affinity_bonus)
    int   affinity_bonus = 0;
    bool  evocation = false;   // Empowered Evocation lands here (+evocation_bonus)
    int   evocation_bonus = 0;
    float mult      = 1.0f;    // the target's multiplier (1 with no target: the shared area roll)
};

struct SpellDamageSpec {
    bool  harm = false;                    // a damaging spell (else no damage)
    std::vector<SpellDamageGroup> groups;  // magic rolls first, then physical, in roll order
    int   burst_cap     = 0;               // Sorcerous Burst's extra d8s per roll (spellcasting mod)
    int   flat_unscaled = 0;               // Agonizing Blast's CHA on a hit
    bool  halve_total   = false;           // a Potent Cantrip miss: the sum is halved
    bool  toll_wounded  = false;           // Toll the Dead rolled d12s (log line)
    // A save's success side.
    bool  halve_on_save   = false;         // each group is halved (after its multiplier) on a made save
    bool  zero_on_save    = false;         // a save cantrip (bar Potent Cantrip), or all-or-nothing
    bool  dex_save        = false;
    bool  evasion         = false;         // the target's Evasion: none on a made DEX save, half on a failed one
    bool  interpose       = false;         // Interpose Shield ready: none on a made DEX save that dealt any
};

}  // namespace rpg
