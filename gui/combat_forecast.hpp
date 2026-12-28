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

}  // namespace rpg
