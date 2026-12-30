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


// W3b3a (U1): the fixed-DC saves the condition riders force, each rolled as its roller does today.
//   Fixed    — rollFixedDcSave: auto-fail when Stunned / Paralyzed on STR / DEX, save Advantage
//              (scoped, or vs the condition), Curse of Weakness, Halfling Luck, an armed Portent,
//              Indomitable Might, and a Legendary Resistance on a failure (Shield Bash, Hurl
//              Through Hell).
//   Plain    — roll(20, saveModFor), Indomitable Might (Trip, Disarming, Goading, Stunning Strike).
//   Menacing — Plain, with Advantage vs Frightened (conditionSaveAdvantage).
enum class FixedSaveRoller { Fixed, Plain, Menacing };
struct FixedSaveSpec {
    bool          valid = false;
    SpellSaveSpec save;               // ability, dc, auto_fail, the folded d20, mod, min_total
    bool          legendary = false;  // a failure spends a Legendary Resistance and succeeds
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

// ─────────────────────────────────────────────────────────────────────────────
//  W2b: the automatic on-hit riders, the concentration save, and the forecast results.
// ─────────────────────────────────────────────────────────────────────────────

// One on-hit rider's dice. A normal hit rolls num_dice, a critical hit crit_dice; `flat` adds to the
// roll, a negative sum is raised to 0 when `floor0`, and the sum is scaled by `mult` (truncated) when
// `scaled`, else added as is. The automatic riders are in OnHitRiderSpec::dice; the choice riders
// (W3b1, T13) have one builder each, and their appliers roll through CombatEngine::rollRiderDice.
struct RiderDice {
    const char* label     = "";
    int         num_dice  = 0;
    int         crit_dice = 0;
    int         die_size  = 0;
    int         flat      = 0;
    bool        scaled    = false;
    float       mult      = 1.0f;
    bool        floor0    = false;
};

// What a hit or a miss with this attack offers its attacker (W3b1, T13): the gates applyAttackResult
// tests before it sets each choice rider's *_available flag, read before the roll. The roller sets the
// flags from this; Layer 2 reads it to know which riders a swing can spend. Only the offers Layer 2
// reads are here; the rest (Arcane Shot, Psychic Blades, Shield Bash, …) stay inline.
struct AttackOfferSpec {
    // On a hit.
    bool brutal_strike   = false;   // the Brutal Strike declared for this roll
    bool sneak_attack    = false;   // a Rogue's Finesse / Ranged attack, Sneak Attack unused; it also
                                    // needs no Disadvantage, and Advantage or sneak_ally
    int  sneak_ally      = -1;      // the first ally of the Rogue within 5 ft of the target (-1: none)
    bool stunning_strike = false;
    bool open_hand_rider = false;
    bool quivering_palm  = false;
    bool hand_of_harm    = false;
    bool elemental_attunement_move = false;
    bool maneuver        = false;
    bool psionic_strike  = false;
    bool divine_smite    = false;
    bool eldritch_smite  = false;
    bool hurl_through_hell = false; // and the hit leaves the target up
    bool dreadful_strike = false;   // Gloom Stalker
    bool lifedrinker     = false;
    // W3b3a: Shield Bash (Shield Master; the hit must also not be thrown) and Ram (Wild Heart L14;
    // the hit must also leave the target up and not Prone).
    bool shield_bash     = false;
    bool ram_prone       = false;
    // On a miss that isn't a natural 1.
    bool precision       = false;
    // Hit or miss.
    bool horde_breaker   = false;
};

// The damage a weapon hit adds without a choice (L2): what resolveAttack and applyAttackResult
// gate on, read before the roll. Each roller site tests the same flag, so the two cannot drift.
// Riders that need a choice (Smite, Sneak Attack, maneuvers) are Layer 2; the rare automatic ones
// the forecast leaves out are listed in memory/known_limitations.md (Layer 1 forecast).
struct OnHitRiderSpec {
    int  rage         = 0;      // resolveAttack's Rage bonus (unscaled)
    int  inspiration  = 0;      // Combat Inspiration's pending damage bonus (unscaled)
    bool savage       = false;  // Savage Attacker: the weapon roll is the better of two
    int  gwm          = 0;      // Great Weapon Master's +PB
    int  dueling      = 0;      // +2
    int  thrown_style = 0;      // Thrown Weapon Fighting +2
    int  ham          = 0;      // the target's Heavy Armor Master: -PB off a hit that dealt B/P/S
    bool divine_fury = false, frenzy = false, mark = false;
    bool weapon_rider = false, absorb = false, aura = false;
    bool colossus = false, dreadful = false;
    std::vector<RiderDice> dice;  // the dice riders, in the order applyAttackResult rolls them
    int  graze = 0;               // Graze mastery: a miss deals this
    std::vector<std::string> unmodelled;   // automatic riders present that the forecast leaves out
};

// checkConcentrationOnDamage's spec: the CON save a damaged concentrator makes.
struct ConcentrationSpec {
    bool    applies = false;    // concentrating, and not Relentless Hunter on Hunter's Mark
    int     con_mod = 0;        // CON modifier + proficiency (no Bless or aura: today's rule)
    bool    war_caster = false; // War Caster or Eldritch Mind: Advantage
    bool    mage_slayer = false;// the damager's Mage Slayer: Disadvantage
    D20Spec d20;                // armed Portent and Luck (d20TestFor)
};

// A damage distribution: pmf[v] = P(damage == v), v >= 0.
using DamagePmf = std::vector<double>;

// Layer 1 results (L4). Probabilities are exact; the PMFs are after resistances, before temp HP.
struct AttackForecast {
    bool      valid     = false;
    double    p_proceed = 1.0;   // the attack happens (a Sanctuary ward's save passed)
    double    p_hit     = 0.0;   // crit included; given it proceeds
    double    p_crit    = 0.0;   // the hit deals crit damage (an automatic crit counts)
    bool      advantage    = false;   // the roll's folded state (the held one-shot grant included)
    bool      disadvantage = false;
    DamagePmf hit_pmf;           // on a normal hit
    DamagePmf crit_pmf;          // on a critical hit
    DamagePmf miss_pmf;          // on a miss (Graze, Potent Cantrip); {1.0} when nothing
    // W3b2 (weapon attacks only): how a miss misses, for the riders that turn one (Precision Attack,
    // a held Bardic die). p_fumble = P(natural 1); miss_margin[m] = P(not a natural 1, and the total
    // falls m short of the AC), m >= 1. landed_pmf: the damage landMissedAttack deals (rollDamage only).
    double              p_fumble = 0.0;
    std::vector<double> miss_margin;
    DamagePmf           landed_pmf;
    std::vector<std::string> unmodelled;
};

struct SaveForecast {
    bool      valid          = false;
    double    p_auto_fail    = 0.0;
    double    p_auto_success = 0.0;
    double    p_fail         = 0.0;   // automatic failure included
    DamagePmf fail_pmf;
    DamagePmf success_pmf;
};

// ─────────────────────────────────────────────────────────────────────────────
//  W3b2: Layer 2, one creature's weapon turn (WIN_PROB_PLAN T5-T7, T11).
// ─────────────────────────────────────────────────────────────────────────────

// One creature the turn touched. `damage` is what it took this turn (after resistances, before temp
// HP), counted until it dropped; `hp` its hp_cur after the turn. P(drops) is P(hp_cur == 0).
struct TurnCreatureForecast {
    int       idx = -1;
    DamagePmf damage;
    DamagePmf hp;
    double    p_drop = 0.0;
    double    p_concentration_break = 0.0;   // a failed save on a damage chunk, a drop, or Incapacitated
    std::vector<std::pair<std::string, double>> conditions;   // W3b3a: P(the turn applies it), by name
};

// One way the turn can end (T7's branch list, W4 reads it): its probability, the events that made it
// (in order: drops, riders and resources spent, moves), and each touched creature's HP PMF given it.
struct TurnBranch {
    double p = 0.0;
    std::vector<std::string> events;
    std::vector<std::pair<int, DamagePmf>> hp;
};

struct TurnForecast {
    bool        valid = false;
    std::string kind;        // "weapon", "spell", "spell_no_cast", "no_target", "no_reach", "conceal_cast",
                             // "not_weapon_turn" (no-op / macro), "cannot_act"
    std::string strategy;    // the strategy the turn was forecast under
    std::vector<TurnCreatureForecast> creatures;              // by agent index
    std::vector<std::pair<std::string, double>> resources;    // P(the turn spends it), by name
    std::vector<TurnBranch>  branches;                        // most likely first
    double      expected_swings = 0.0;
    std::vector<std::string> unmodelled;   // steps and riders present that the forecast leaves out (T8)
};

namespace forecast {
// Summed uniform dice; pmf[0] = 1 when count == 0.
[[nodiscard]] DamagePmf pmfDice(int count, int size);
// One rider's damage as CombatEngine::rollRiderDice rolls it (W3b1, T13).
[[nodiscard]] DamagePmf pmfRiderDice(const RiderDice& rd, bool crit);
// int(value * mult), C truncation, exactly as the rollers scale.
[[nodiscard]] DamagePmf pmfScale(const DamagePmf& p, float mult);
[[nodiscard]] DamagePmf pmfConvolve(const DamagePmf& a, const DamagePmf& b);
// P(the HP pool is gone): damage >= hp_cur + temp_hp (replaces p_drop_given_hit, L4).
[[nodiscard]] double pDrop(const DamagePmf& p, int hp_cur, int temp_hp) noexcept;
// P(a fixed-DC save fails), before any Legendary Resistance (the caller branches on that).
[[nodiscard]] double pFixedSaveFails(const FixedSaveSpec& s);
// P(the CON save fails | one damage total d), DC max(10, d/2), for d >= 1.
[[nodiscard]] double pConcentrationFails(const ConcentrationSpec& c, int damage);
// P(concentration ends | damage PMF): a save fails, or (hp_cur >= 0) the pool is gone first.
[[nodiscard]] double pConcentrationBreaks(const ConcentrationSpec& c, const DamagePmf& p,
                                          int hp_cur = -1, int temp_hp = 0);
// The kept d20 after Luck, advantage, an armed or pending Portent and Trance of Order:
// out[k] = P(kept == k), k = 1..20 (out[0] unused). `adv` / `dis` are the folded flags.
[[nodiscard]] std::vector<double> d20Faces(const D20Spec& d, bool adv, bool dis);
}  // namespace forecast

}  // namespace rpg
