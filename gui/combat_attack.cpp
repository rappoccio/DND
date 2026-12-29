// ─────────────────────────────────────────────────────────────────────────────
//  combat_attack.cpp  –  CombatEngine weapon-attack pipeline
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  The full weapon-attack pipeline: reach/threat checks, the to-hit roll, damage
//  rolling, attack resolution, and the high-level executeAction that wires in
//  every class on-hit/on-miss rider, weapon mastery, and post-damage bookkeeping.
//  Sections:
//    · Reach & threat — canAttack, hasDisadvantage, isThreatened, threateningAgents
//    · Attack roll    — rollToHit
//    · Damage         — rollDamage, damageAgent, processDamageTaken
//    · Resolution     — resolveAttack, executeAction
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace rpg {

namespace {
    // Damage-type names for the damage-roll log line (mirrors the GUI's
    // _get_damage_type_names so logs read the same way on every attack path).
    const char* physicalDamageName(PhysicalDamage_t t) noexcept {
        switch (t) {
            case Bludgeoning: return "Bludgeoning";
            case Piercing:    return "Piercing";
            case Slashing:    return "Slashing";
            default:          return "Physical";
        }
    }
    const char* magicDamageName(MagicDamage_t t) noexcept {
        switch (t) {
            case Acid:      return "Acid";
            case Cold:      return "Cold";
            case Fire:      return "Fire";
            case Force:     return "Force";
            case Lightning: return "Lightning";
            case Necrotic:  return "Necrotic";
            case Poison:    return "Poison";
            case Psychic:   return "Psychic";
            case Radiant:   return "Radiant";
            case Thunder:   return "Thunder";
            default:        return "Magic";
        }
    }
}  // namespace

// ─────────────────────────────────────────────────────────────────────────────
//  Dark One's Blessing (Fiend Warlock L3)
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::grantDarkOnesBlessing(BattleMap& bm, int victim_idx, int killer_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (victim_idx < 0 || victim_idx >= static_cast<int>(agents.size())) return;

    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        Agent::Stats ws = bm.getAgentStats(i);
        if (ws.lacksClass(CharacterClass::Warlock)) continue;
        if (ws.warlock_subclass != FiendPath) continue;
        if (ws.classLevel(CharacterClass::Warlock) < 3) continue;
        if (ws.hp_cur <= 0) continue;                 // a downed warlock gains nothing
        if (areAllies(bm, i, victim_idx)) continue;   // the fallen creature must be an enemy

        const bool is_self = (i == killer_idx);
        if (!is_self) {
            // An ally must have made the kill, and the warlock must be within 10 ft of the corpse.
            if (killer_idx < 0 || !areAllies(bm, i, killer_idx)) continue;
            const int dist_ft = footprintDistance(agents[i].origin, agents[i].agent->getSize(),
                                                  agents[victim_idx].origin,
                                                  agents[victim_idx].agent->getSize()) * 5;
            if (dist_ft > 10) continue;
        }

        int chaMod = (ws.cha - 10) / 2;
        if (ws.cha < 10 && (ws.cha - 10) % 2 != 0) --chaMod;
        const int bonus = std::max(1, chaMod + ws.classLevel(CharacterClass::Warlock));
        grantTempHp(ws, bonus);                       // non-rage source: max() semantics
        bm.setAgentStats(i, ws);
        log_("{}: Dark One's Blessing grants {} temp HP", agentName(bm, i), bonus);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Reach & threat
// ─────────────────────────────────────────────────────────────────────────────

bool CombatEngine::canAttack(const Weapon& w,
                               const BattleMap& bm,
                               Cell atk_origin, int atk_size,
                               Cell tgt_origin, int tgt_size,
                               bool as_throw) noexcept
{
    // A THROWN weapon that is actually being hurled reaches long_range_ft even if it is a Melee
    // weapon (a hurled javelin is a ranged attack). std::max so a reach weapon with the Thrown
    // property never has its reach shortened by being thrown.
    const bool throwing = as_throw && w.thrown;
    const int range_ft    = (w.type == WeaponType::Melee)
                              ? (throwing ? std::max(w.reach_ft, w.long_range_ft) : w.reach_ft)
                              : w.long_range_ft;
    const int range_cells = range_ft / 5;

    // Check every cell of the target's footprint: if any is within range
    // AND has LoS from the attacker, the attack is possible.
    for (int tr = tgt_origin.row; tr < tgt_origin.row + tgt_size; ++tr) {
        for (int tc = tgt_origin.col; tc < tgt_origin.col + tgt_size; ++tc) {
            int dist = chebyshevToFootprint(tc, tr, atk_origin, atk_size);
            if (dist <= range_cells
                    && bm.hasLineOfSight(atk_origin, atk_size, {tc, tr}, 1))
                return true;
        }
    }
    return false;
}

bool CombatEngine::hasDisadvantage(const Weapon& w,
                                    const BattleMap& /*bm*/,
                                    Cell atk_origin, int atk_size,
                                    Cell tgt_origin, int tgt_size,
                                    bool as_throw) noexcept
{
    // Long range ⇒ Disadvantage, for every attack made at range: a ranged weapon, or a Thrown
    // weapon actually being hurled (as_throw). A thrown weapon used as a melee swing is not an
    // attack at range, so it takes no long-range penalty.
    const bool at_range = (w.type == WeaponType::Ranged) || (as_throw && w.thrown);
    if (at_range && w.normal_range_ft > 0) {
        int min_dist_cells = std::numeric_limits<int>::max();
        for (int tr = tgt_origin.row; tr < tgt_origin.row + tgt_size; ++tr) {
            for (int tc = tgt_origin.col; tc < tgt_origin.col + tgt_size; ++tc) {
                int d = chebyshevToFootprint(tc, tr, atk_origin, atk_size);
                min_dist_cells = std::min(min_dist_cells, d);
            }
        }
        if (min_dist_cells * 5 > w.normal_range_ft)
            return true;
    }
    // Future: disadvantage when ranged while adjacent to a threatening enemy,
    //         or other situational modifiers.
    return false;
}

bool CombatEngine::isThreatened(const BattleMap& bm, int attacker_idx) const noexcept
{
    auto agents = bm.placedAgents();
    if (attacker_idx < 0 || attacker_idx >= static_cast<int>(agents.size()))
        return false;

    // Ranged Attacks in Close Combat: the attacker stands within an enemy's melee reach, and that
    // enemy is not Incapacitated. Reach is the enemy's longest melee weapon (5 ft at least, an
    // unarmed strike), measured footprint to footprint, and a wall between the two blocks it.
    // Allies, the downed, and creatures off the map (on deck, tombstoned) don't count.
    const PlacedAgent& atk = agents[static_cast<std::size_t>(attacker_idx)];
    const int atk_sz = atk.agent->getSize();

    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        if (i == attacker_idx || rules::alliedFactions(bm, attacker_idx, i)) continue;
        const PlacedAgent& other = agents[static_cast<std::size_t>(i)];
        if (other.removed_from_play || other.on_deck) continue;
        if (rules::untouchableApart(bm, attacker_idx, i)) continue;   // Untouchable: out of reach
        if (other.agent->getConditions().incapacitated) continue;
        if (other.agent->getStats().hp_cur <= 0) continue;
        int reach_ft = 5;
        for (const Weapon& w : bm.getAgentWeapons(i))
            if (!w.name.empty() && w.type == WeaponType::Melee)
                reach_ft = std::max(reach_ft, w.reach_ft);
        const int other_sz = other.agent->getSize();
        if (footprintDistance(atk.origin, atk_sz, other.origin, other_sz) * 5 > reach_ft) continue;
        if (!bm.hasLineOfSight(other.origin, other_sz, atk.origin, atk_sz)) continue;
        return true;
    }
    return false;
}

std::vector<int> CombatEngine::threateningAgents(const BattleMap& bm, int target_idx, int reach_cells) const {
    auto agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size()))
        return {};

    const PlacedAgent& tgt = agents[static_cast<std::size_t>(target_idx)];
    std::vector<int> result;

    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        if (i == target_idx) continue;
        const PlacedAgent& other = agents[static_cast<std::size_t>(i)];
        if (other.agent->getConditions().incapacitated) continue;
        if (other.agent->getStats().hp_cur <= 0) continue;

        // Chebyshev distance from target's footprint to other's origin
        // Footprint to footprint: a Large/Huge creature is adjacent from every side.
        int dist = footprintDistance(tgt.origin, tgt.agent->getSize(),
                                     other.origin, other.agent->getSize());

        if (dist <= reach_cells)
            result.push_back(i);
    }
    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Attack roll
// ─────────────────────────────────────────────────────────────────────────────

// The named pieces of a weapon attack's modifier (E4), summing to `attack_mod`: what rules::attackModifier
// folds together, unfolded. The ability piece is the remainder, so the list always reconciles.
static void recordAttackModifiers(RecRollScope& rs, const Weapon& w, const Agent::Stats& a, int attack_mod)
{
    if (!rs.get()) return;
    const int prof   = w.proficient ? a.prof_bonus : 0;
    const int archery = (w.type == WeaponType::Ranged && !w.thrown && a.hasFeat("Archery")) ? 2 : 0;
    const int sacred = (a.hasClass(CharacterClass::Paladin) && a.sacred_weapon_turns > 0) ? a.sacred_weapon_bonus : 0;
    const int ability = attack_mod - prof - archery - a.attack_bonus - w.bonus_hit - sacred;
    rs.modifier("ability", ability);
    rs.modifier("proficiency", prof);
    rs.modifier("Archery", archery);
    rs.modifier("attack bonus", a.attack_bonus);
    rs.modifier("weapon", w.bonus_hit);
    rs.modifier("Sacred Weapon", sacred);
}

ToHitSpec CombatEngine::buildToHitSpec(const Weapon& w,
                                       const Agent::Stats& attacker,
                                       int target_ac,
                                       bool advantage,
                                       bool disadvantage,
                                       int exhaustion_level,
                                       bool target_blade_warded) const noexcept
{
    ToHitSpec s;
    s.attack_mod = attackModifier(w, attacker) + w.bonus_hit;
    // Paladin Oath of Devotion — Sacred Weapon: while active, add the stored CHA bonus to weapon attack rolls.
    if (attacker.hasClass(CharacterClass::Paladin) && attacker.sacred_weapon_turns > 0)
        s.attack_mod += attacker.sacred_weapon_bonus;
    // Bless (+1d4), Bane (-1d4), Synaptic Static (T7.1, -1d6), and the TARGET's Blade Ward (-1d4):
    // each a fresh die on every attack roll, its own piece on the to-hit line.
    if (attacker.blessed)         s.bonus_dice.push_back({+1, 4, "Bless", "bless"});
    if (attacker.baned)           s.bonus_dice.push_back({-1, 4, "Bane", "bane"});
    if (attacker.synaptic_static) s.bonus_dice.push_back({-1, 6, "Synaptic Static", "synaptic static"});
    if (target_blade_warded)      s.bonus_dice.push_back({-1, 4, "Blade Ward", "blade ward", true});
    s.exhaustion_pen     = 2 * exhaustion_level;
    s.crit_threshold     = attacker.crit_threshold;
    s.target_ac          = target_ac;
    s.d20.advantage      = advantage;
    s.d20.disadvantage   = disadvantage;
    s.d20.held           = ctx_.peekPendingAdvantage();   // the anonymous one-shot (rollToHit knows no idx)
    s.d20.pending_portent = ctx_.pending_portent_die_;
    s.d20.roll_bonus     = ctx_.pending_roll_bonus_;
    s.d20.luck           = attacker.hasLuck();
    s.d20.trance         = attacker.applyTranceFloor(1) != 1;
    return s;
}

AttackResult CombatEngine::rollToHit(const Weapon& w,
                                      const Agent::Stats& attacker,
                                      int target_ac,
                                      bool advantage,
                                      bool disadvantage,
                                      int exhaustion_level,
                                      bool target_blade_warded)
{
    // Encounter record (Step 5d): the attack roll. Roller and target come from the enclosing act.
    RecRollScope rec_roll(*ctx_.rec_, "attack", -1, -1, w.name);
    const ToHitSpec spec = buildToHitSpec(w, attacker, target_ac, advantage, disadvantage,
                                          exhaustion_level, target_blade_warded);
    AttackResult r;
    r.attack_mod   = spec.attack_mod;
    // A pending Portent die replaces the d20 (applied after advantage/disadvantage), and Bardic
    // Inspiration adds to the total (never the die, so it never makes a crit). Both are taken before
    // any die is rolled, so roll() can't hand them to a Bless d4 instead (L12).
    int pending_portent = ctx_.pending_portent_die_;
    if (pending_portent >= 0) {
        ctx_.pending_portent_die_ = -1;  // Consume it now
    }
    int roll_bonus = consumePendingRollBonus();

    // The bonus dice, rolled fresh before the d20. Folded into total_roll (not attack_mod) so each
    // shows as its own piece on the to-hit line.
    std::vector<int> bonus_rolls;
    bonus_rolls.reserve(spec.bonus_dice.size());
    for (const BonusDie& b : spec.bonus_dice) bonus_rolls.push_back(b.sign * roll(b.sides));
    r.target_ac    = spec.target_ac;

    // Fold in any one-shot pending advantage/disadvantage (Tides of Chaos, etc.). Consumed
    // here so the inner roll(20) calls don't re-trigger it.
    const int pa = consumePendingAdvantage();
    advantage    = spec.d20.advantage    || pa > 0;
    disadvantage = spec.d20.disadvantage || pa < 0;
    // Reflect a folded-in one-shot grant (Lucky, Tides of Chaos, …) in the reported flags.
    r.advantage    = advantage;
    r.disadvantage = disadvantage;

    // Roll the d20, capturing the adv/dis dice so they fold into the single To-hit line
    // below (instead of a separate line) — the kept natural roll plus the dice it came from.
    std::string d20_detail;
    // Halfling Luck (D10): each d20 that shows a natural 1 is rerolled once; the new roll stands.
    auto die = [&] {
        int d = roll(20);
        if (d == 1 && spec.d20.luck) {
            d = roll(20);
            d20_detail += std::format(" (Luck: 1→{})", d);
            ctx_.rec_->replaced(1, d, "Halfling Luck");
        }
        return d;
    };
    // d20_primary captures the FIRST die rolled (the "natural" d20 before the adv/dis die). It lets
    // Clockwork Restore Balance cancel advantage/disadvantage by reverting r.d20 to this value: with
    // advantage r.d20=max(d1,d2) so reverting to d1 lowers it (a lowering reaction); with disadvantage
    // r.d20=min(d1,d2) so reverting to d1 raises it. With no adv/dis it equals r.d20 (a no-op revert).
    if (advantage && disadvantage) {
        // Both advantage and disadvantage: they cancel out (roll normally)
        int d1 = die(), d2 = die();
        r.d20 = d1; r.d20_primary = d1;
        d20_detail = std::format(" (adv+dis cancel: {},{})", d1, d2);
    } else if (advantage) {
        int d1 = die(), d2 = die();
        r.d20 = std::max(d1, d2); r.d20_primary = d1;
        d20_detail = std::format(" (adv: {},{})", d1, d2);
    } else if (disadvantage) {
        int d1 = die(), d2 = die();
        r.d20 = std::min(d1, d2); r.d20_primary = d1;
        d20_detail = std::format(" (dis: {},{})", d1, d2);
    } else {
        r.d20 = die(); r.d20_primary = r.d20;
    }

    // Apply portent die if one was pending (after advantage/disadvantage selection). Portent fixes the
    // die outright, so d20_primary follows it too (Restore Balance must not undo a Portent substitution).
    if (pending_portent >= 0) {
        ctx_.rec_->replaced(r.d20, pending_portent, "Portent");
        d20_detail += std::format(" (portent {}→{})", r.d20, pending_portent);
        r.d20 = pending_portent; r.d20_primary = pending_portent;
    }

    // Clockwork L14 Trance of Order: while active, treat the kept d20 of 9 or lower as a 10 on the
    // sorcerer's own attack rolls. Applied to r.d20 BEFORE crit/fumble eval so a floored nat-1 stops
    // being a fumble (and a nat-20 is never touched — the floor is only 10).
    if (spec.d20.trance && r.d20 < 10) {
        ctx_.rec_->replaced(r.d20, 10, "Trance of Order");
        d20_detail += std::format(" (trance {}->{})", r.d20, 10);
        r.d20 = 10;
    }

    int bonus_sum = 0;
    for (int b : bonus_rolls) bonus_sum += b;
    r.critical   = (r.d20 >= spec.crit_threshold);
    r.fumble     = (r.d20 == 1);
    r.total_roll = r.d20 + r.attack_mod - spec.exhaustion_pen + roll_bonus + bonus_sum;
    r.hit        = r.critical || (!r.fumble && r.total_roll >= spec.target_ac);

    // Always surface the full to-hit math on one line: the natural d20 (with the adv/dis dice
    // it was chosen from), the weapon's +hit modifier, plus any roll bonus / exhaustion that
    // also fold into the total — so total_roll always reconciles with the pieces shown.
    std::string extra;
    if (roll_bonus)       extra += std::format(" {:+}(bonus)", roll_bonus);
    for (std::size_t i = 0; i < bonus_rolls.size(); ++i)
        extra += std::format(" {:+}({})", bonus_rolls[i], spec.bonus_dice[i].tag);
    if (spec.exhaustion_pen) extra += std::format(" {:+}(exhaustion)", -spec.exhaustion_pen);
    const char* outcome = r.critical ? "CRITICAL HIT"
                        : r.fumble    ? "MISS (nat 1)"
                        : r.hit       ? "HIT" : "MISS";
    if (RecRoll* rr = rec_roll.get()) {
        rr->kept = r.d20;
        rr->adv  = (advantage == disadvantage) ? 0 : (advantage ? 1 : -1);
        if (pa > 0) rr->adv_sources.emplace_back("held");
        if (pa < 0) rr->dis_sources.emplace_back("held");
        rec_roll.d20(r.total_roll, spec.target_ac, r.hit ? "hit" : "miss", r.critical, r.fumble);
        recordAttackModifiers(rec_roll, w, attacker, r.attack_mod);
        rec_roll.modifier("Bardic Inspiration", roll_bonus);
        for (std::size_t i = 0; i < bonus_rolls.size(); ++i)
            rec_roll.modifier(spec.bonus_dice[i].rec, bonus_rolls[i]);
        rec_roll.modifier("Exhaustion", -spec.exhaustion_pen);
    }
    log_("To-hit: d20 {}{} {:+}(hit){} = {} vs AC {} → {}",
         r.d20, d20_detail, r.attack_mod, extra, r.total_roll, spec.target_ac, outcome);

    return r;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Damage
// ─────────────────────────────────────────────────────────────────────────────

DamageSpec CombatEngine::buildDamageSpec(const Weapon& w_in,
                                         const Agent::Stats& attacker,
                                         const Agent::Stats& target,
                                         bool critical,
                                         bool suppress_positive_mod,
                                         const BattleMap* bm,
                                         int target_idx) const
{
    // Every caller gets the same Unarmed Strike (Martial Arts die / 1 + STR); idempotent.
    Weapon w = w_in;
    rules::resolveUnarmedStrike(w, attacker);
    DamageSpec s;
    s.critical = critical;
    bool primary_taken = false;
    auto push = [&](DamageGroup g, bool primary) {
        g.primary = primary && !primary_taken;
        primary_taken = primary_taken || g.primary;
        s.groups.push_back(g);
    };

    // Great Weapon Fighting style: with a two-handed melee weapon, treat any 1 or 2 on a
    // weapon damage die as a 3. Applies only to the weapon's own physical dice (below).
    const bool gwf = w.type == WeaponType::Melee && w.two_handed
                     && attacker.hasFeat("Great Weapon Fighting");

    // Physical damage types and the target's multipliers. An entry limited to some creature types
    // (RAVENLOFT M2: the Thighbone's +2d6 Radiant vs Fiends and Undead) is skipped against anyone else.
    const uint32_t target_types = target.creatureTypeMask();
    // Lupin Feral Pounce (MORE_SPECIES_PLAN.md D9): an Unarmed Strike deals Slashing instead of
    // Bludgeoning. An active Monk magic-type override (use_override below) still wins.
    const bool feral_slash = attacker.hasFeralPounce() && (w.name == "Unarmed" || w.name == "MonkUnarmed");
    auto unarmedType = [feral_slash](PhysicalDamage_t t) {
        return (feral_slash && t == Bludgeoning) ? Slashing : t;
    };
    // Shillelagh (SP2, D4): the imbued weapon's primary die becomes the spell's, and its damage may
    // be Force instead of the weapon's type. The caster picks; the engine takes Force when the target
    // takes more from it than from the weapon's own type.
    const bool shill = rules::shillelaghOn(w, attacker);
    const bool shill_force = shill && !w.physicalDamageRolls.empty() &&
        effectiveMagicDamageMult(attacker, target, Force, false, bm, target_idx) >
        effectivePhysicalDamageMult(attacker, target, unarmedType(w.physicalDamageRolls.front().type), bm, target_idx);
    // Unarmed damage-type override: Monk L6 Empowered Strikes (Force) or Warrior of the Elements
    // L3 Elemental Attunement (chosen Acid/Cold/Fire/Lightning/Thunder). One Stats field holds the
    // active override (-1 = none); the engine treats the overridden physical roll as magic damage.
    const bool use_override = (w.name == "MonkUnarmed" && attacker.hasClass(CharacterClass::Monk) &&
                               attacker.unarmed_damage_override >= 0 &&
                               attacker.unarmed_damage_override < NumMagicDamage_t);
    for (const auto& dmg_roll : w.physicalDamageRolls) {
        if (!damageAppliesTo(dmg_roll.vs_creature_mask, target_types)) continue;
        const bool front = &dmg_roll == &w.physicalDamageRolls.front();
        const bool shill_primary = shill && front;
        const int base_dice = shill_primary ? rules::shillelaghDie(attacker).first  : dmg_roll.num_dice;
        DamageGroup g;
        g.die_size = shill_primary ? rules::shillelaghDie(attacker).second : dmg_roll.die_size;
        g.num_dice = critical ? base_dice * 2 : base_dice;
        g.gwf      = gwf;
        if (use_override || (shill_primary && shill_force)) {
            const auto mt = use_override ? static_cast<MagicDamage_t>(attacker.unarmed_damage_override)
                                         : Force;
            g.magic     = true;
            g.type      = mt;
            g.mult      = use_override ? target.magic_damage_multipliers[mt]
                                       : effectiveMagicDamageMult(attacker, target, mt, false, bm, target_idx);
            g.type_name = magicDamageName(mt);
        } else {
            const PhysicalDamage_t pt = unarmedType(dmg_roll.type);
            g.type      = pt;
            g.mult      = effectivePhysicalDamageMult(attacker, target, pt, bm, target_idx);
            g.type_name = physicalDamageName(pt);
        }
        push(g, front);
    }

    // Magic damage types. Poisoner (Potent Poison) lets a weapon's Poison damage ignore the target's
    // Poison Resistance (from_spell=false → no Elemental Adept, which is spells-only). When the caller
    // supplied bm/target_idx, Aura of Warding and the Boon of the Night Spirit's Shadowy Form also fold in.
    for (const auto& dmg_roll : w.magicDamageRolls) {
        if (!damageAppliesTo(dmg_roll.vs_creature_mask, target_types)) continue;
        DamageGroup g;
        g.num_dice  = critical ? dmg_roll.num_dice * 2 : dmg_roll.num_dice;
        g.die_size  = dmg_roll.die_size;
        g.magic     = true;
        g.type      = dmg_roll.type;
        g.mult      = effectiveMagicDamageMult(attacker, target, dmg_roll.type, false, bm, target_idx);
        g.type_name = magicDamageName(dmg_roll.type);
        push(g, w.physicalDamageRolls.empty() && &dmg_roll == &w.magicDamageRolls.front());
    }

    const bool no_dice = w.physicalDamageRolls.empty() && w.magicDamageRolls.empty();
    // Tavern Brawler (Origin feat) — Enhanced Unarmed Strike: a bare Unarmed Strike deals
    // 1d4 + STR Bludgeoning (vs the default 1 + STR). Damage Rerolls: reroll a 1 on the
    // die (once, keep the new roll). Scoped to the default "Unarmed" weapon — the Monk's
    // "MonkUnarmed" die supersedes this and is left untouched.
    // Unarmed Fighting style: a bare Unarmed Strike deals 1d6 Bludgeoning (vs the default
    // flat STR-only), superseding Tavern Brawler's 1d4. Scoped to the default "Unarmed" weapon.
    // DEFERRED: the 1d8-when-empty-handed upgrade (no weapon-array access here) and the
    // start-of-turn 1d4 to a creature you have Grappled.
    const bool tavern  = w.name == "Unarmed" && attacker.hasFeat("Tavern Brawler")
                         && !attacker.hasFeat("Unarmed Fighting");
    const bool unarmed_fs = w.name == "Unarmed" && attacker.hasFeat("Unarmed Fighting");
    if (tavern || unarmed_fs) {
        DamageGroup g;
        g.num_dice    = critical ? 2 : 1;
        g.die_size    = tavern ? 4 : 6;
        g.reroll_ones = tavern;
        g.type        = unarmedType(Bludgeoning);
        g.mult        = effectivePhysicalDamageMult(attacker, target, unarmedType(Bludgeoning), bm, target_idx);
        g.type_name   = physicalDamageName(unarmedType(Bludgeoning));
        push(g, no_dice);
    }

    s.ability_mod = damageAbilityMod(w, attacker);
    // An off-hand (Two-Weapon Fighting) attack adds no ability modifier to its damage unless that
    // modifier is negative. The Two-Weapon Fighting style lifts the restriction entirely. The
    // off-hand weapon's `off_hand` flag is the per-attack signal (the main-hand weapon is never
    // flagged off_hand, so a dual-wielder's first attack keeps its mod).
    const bool offhand_no_mod = w.off_hand && !attacker.hasFeat("Two-Weapon Fighting");
    if ((suppress_positive_mod || offhand_no_mod) && s.ability_mod > 0) s.ability_mod = 0;  // Cleave / off-hand: keep only a negative mod
    s.weapon_flat = w.bonus_damage + rules::unarmedFlatOne(w, attacker);   // "1 + STR" unarmed
    s.damage_mod  = s.ability_mod + s.weapon_flat;

    // The flat damage bonus (ability modifier + weapon bonus) is the same damage type as the
    // weapon's primary damage roll, so the target's resistance/vulnerability/immunity must scale
    // it exactly as it scales the dice. Without this, a raging Barbarian (BPS 0.5x) would only
    // halve the rolled dice and take the STR mod + magic-weapon bonus at full — resistance must
    // apply to ALL damage of the type, not just the dice. The multiplier matches the type the
    // dice used above (Monk unarmed elemental/Force override, else the primary physical roll,
    // else a pure-magic weapon's primary magic roll).
    if (use_override) {
        s.mod_mult = target.magic_damage_multipliers[
            static_cast<std::size_t>(attacker.unarmed_damage_override)];
    } else if (shill_force) {
        s.mod_mult = effectiveMagicDamageMult(attacker, target, Force, false, bm, target_idx);
    } else if (!w.physicalDamageRolls.empty()) {
        s.mod_mult = effectivePhysicalDamageMult(attacker, target, unarmedType(w.physicalDamageRolls.front().type),
                                                 bm, target_idx);
    } else if (!w.magicDamageRolls.empty()) {
        s.mod_mult = effectiveMagicDamageMult(attacker, target,
                                              w.magicDamageRolls.front().type, false, bm, target_idx);
    } else {
        // No damage dice (default Unarmed / improvised strike = STR-mod-only Bludgeoning).
        s.mod_mult = effectivePhysicalDamageMult(attacker, target, unarmedType(PhysicalDamage_t::Bludgeoning),
                                                 bm, target_idx);
    }
    // Enlarge/Reduce (size_damage_dice) and Ray of Enfeeblement (enfeebled) adjust a weapon or
    // Unarmed Strike's damage roll by a flat, unscaled amount. Enlarge adds 1d4, Reduce subtracts
    // 1d4, and enfeeblement subtracts 1d8. These ride the physical hit only (spell damage never
    // routes through rollDamage), and can lower the total but never take it below 0.
    s.size_die  = (attacker.size_damage_dice > 0) - (attacker.size_damage_dice < 0);
    s.enfeebled = attacker.enfeebled;
    return s;
}

void CombatEngine::rollDamage(const Weapon& w_in,
                               const Agent::Stats& attacker,
                               const Agent::Stats& target,
                               AttackResult& result,
                               bool suppress_positive_mod,
                               const BattleMap* bm,
                               int target_idx)
{
    // Every caller gets the same Unarmed Strike (Martial Arts die / 1 + STR); idempotent.
    Weapon w_resolved = w_in;
    rules::resolveUnarmedStrike(w_resolved, attacker);
    const Weapon& w = w_resolved;
    // Encounter record (Step 5d): the weapon's damage roll, under the attack roll it follows.
    RecRollScope rec_dmg(*ctx_.rec_, "damage", -1, target_idx, w.name);
    if (RecRoll* rr = rec_dmg.get()) {
        rr->parent = ctx_.rec_->lastAttackRoll();
        rr->crit = result.critical;
    }
    const DamageSpec spec = buildDamageSpec(w, attacker, target, result.critical, suppress_positive_mod,
                                            bm, target_idx);
    result.dice_results.clear();
    int raw = 0;

    // Build a per-type dice breakdown string for the log (mirrors the To-hit line so
    // every attack path — GUI/OA/reroll/RL — shows the dice that produced the damage).
    std::vector<std::string> log_parts;
    std::vector<std::string> log_plain;   // the same parts without the " xM=N" scaling
    // The primary damage roll (the one whose type the flat damage bonus shares). Resistance
    // and vulnerability apply to the TOTAL of that type, rounded once: (1 + 9) x0.5 = 5, not
    // 1x0.5 + 9x0.5 = 0 + 4. The dice's scaled share is recorded here and folded back in with
    // the flat bonus below, once mod_mult is known.
    bool        primary_set      = false;
    int         primary_unscaled = 0;
    int         primary_scaled   = 0;
    std::size_t primary_log      = 0;

    for (const DamageGroup& g : spec.groups) {
        int type_damage = 0;
        std::vector<int> type_dice;
        for (int i = 0; i < g.num_dice; ++i) {
            int d = roll(g.die_size);
            if (g.reroll_ones && d == 1) d = roll(g.die_size);   // Damage Rerolls: must use the new roll
            if (g.gwf && d < 3) {        // Great Weapon Fighting: 1 or 2 → 3
                ctx_.rec_->modifier("Great Weapon Fighting", 3 - d);   // E20 (the die's face stays as rolled)
                d = 3;
            }
            result.dice_results.push_back(d);
            type_dice.push_back(d);
            type_damage += d;
        }
        const int scaled = static_cast<int>(static_cast<float>(type_damage) * g.mult);
        raw += scaled;
        if (g.magic) {
            result.magic_damage_dealt[static_cast<std::size_t>(g.type)] += scaled;
            result.magic_damage_types.push_back(static_cast<MagicDamage_t>(g.type));
        } else {
            result.physical_damage_types.push_back(static_cast<PhysicalDamage_t>(g.type));
        }
        std::string dice_str;
        for (std::size_t i = 0; i < type_dice.size(); ++i) {
            if (i) dice_str += "+";
            dice_str += std::to_string(type_dice[i]);
        }
        std::string part = std::format("{}d{} [{}]={} {}", g.num_dice, g.die_size,
                                       dice_str, type_damage, g.type_name);
        log_plain.push_back(part);
        if (RecRoll* rr = rec_dmg.get())
            rr->addDamageType(g.type_name, scaled, g.mult);
        if (g.mult != 1.0f)
            part += std::format(" x{:g}={}", g.mult, scaled);
        log_parts.push_back(std::move(part));
        if (g.primary && !primary_set) {
            primary_set      = true;
            primary_unscaled = type_damage;
            primary_scaled   = scaled;
            primary_log      = log_parts.size() - 1;
        }
    }

    result.damage_mod   = spec.damage_mod;
    const float mod_mult = spec.mod_mult;
    int size_enfeeble_mod = 0;
    std::string size_enfeeble_note;
    if (spec.size_die > 0) {
        int d = roll(4);
        size_enfeeble_mod += d;
        size_enfeeble_note = std::format(" +{}(enlarge)", d);
    } else if (spec.size_die < 0) {
        int d = roll(4);
        size_enfeeble_mod -= d;
        size_enfeeble_note = std::format(" -{}(reduce)", d);
    }
    if (spec.enfeebled) {
        int d = roll(8);
        size_enfeeble_mod -= d;
        size_enfeeble_note += std::format(" -{}(enfeebled)", d);
    }

    // Scale the primary dice and the flat bonus together and round once; modified_mod is what
    // the flat bonus adds on top of the dice's own scaled share (already in `raw`).
    const int combined_scaled = static_cast<int>(
        static_cast<float>(primary_unscaled + result.damage_mod) * mod_mult);
    const int modified_mod = combined_scaled - primary_scaled;
    result.total_damage = std::max(0, raw + modified_mod + size_enfeeble_mod);
    if (RecRoll* rr = rec_dmg.get()) {
        rr->total = result.total_damage;
        rr->totaled = true;
        rec_dmg.modifier("ability", spec.ability_mod);
        rec_dmg.modifier("weapon", spec.weapon_flat);
        rec_dmg.modifier("scaled flat", modified_mod - result.damage_mod);   // resistance's share of the flat bonus
        rec_dmg.modifier(attacker.size_damage_dice > 0 ? "Enlarge" : "Reduce/Enfeeble", size_enfeeble_mod);
    }
    result.damage_breakdown.clear();
    result.damage_breakdown.push_back({"weapon", result.total_damage});

    // Log: "Damage: 1d8 [6]=6 Slashing +4(dmg) = 10" — the per-type dice (with each die shown),
    // then the damage modifier (ability mod + weapon bonus). When resistance/vulnerability scales
    // the mod, show the scaled value. Crit doubles the dice count shown.
    // A scaled hit shows the primary roll unscaled and the combined scaling after the bonus:
    // "1d6 [1]=1 Piercing +9(dmg) → (1+9) x0.5=5 = 5".
    const bool scaled_mod = mod_mult != 1.0f;
    std::string dmg_line;
    for (std::size_t i = 0; i < log_parts.size(); ++i) {
        if (i) dmg_line += " + ";
        dmg_line += (scaled_mod && primary_set && i == primary_log) ? log_plain[i] : log_parts[i];
    }
    if (dmg_line.empty()) dmg_line = "—";
    log_("Damage: {} {:+}(dmg){}{} = {}{}", dmg_line, result.damage_mod,
         scaled_mod ? std::format(" → ({}{:+}) x{:g}={}", primary_unscaled, result.damage_mod,
                                  mod_mult, combined_scaled) : std::string{},
         size_enfeeble_note,
         result.total_damage, result.critical ? " (CRIT)" : "");
}

MarkRiderSpec CombatEngine::buildMarkRiderSpec(const Agent::Stats& attacker, const Agent::Stats& target,
                                               int target_idx, bool critical) const noexcept
{
    MarkRiderSpec m;
    if (attacker.hunters_mark_target != target_idx || attacker.hunters_mark_dice <= 0) return m;
    m.applies  = true;
    m.type     = std::clamp(attacker.hunters_mark_damage_type, 0,
                            static_cast<int>(MagicDamage_t::NumMagicDamage_t) - 1);
    // Doubled on a Critical Hit: the rider is part of the attack's damage. (Superior Hunter's
    // Prey hits a different creature, so its fresh roll is not doubled.)
    m.num_dice = critical ? attacker.hunters_mark_dice * 2 : attacker.hunters_mark_dice;
    m.die_size = attacker.hunters_mark_die_size;
    m.mult     = target.magic_damage_multipliers[static_cast<std::size_t>(m.type)];
    return m;
}

int CombatEngine::rageDamageBonusFor(const Weapon& w, const Agent::Stats& s, const Agent::Conditions& c) noexcept
{
    // Barbarian Rage damage bonus: STR-based attacks only (melee and thrown weapons).
    if (!c.raging || !s.hasClass(CharacterClass::Barbarian) || !(w.type == WeaponType::Melee || w.thrown))
        return 0;
    return getRageDamageBonus(s.classLevel(CharacterClass::Barbarian));
}

OnHitRiderSpec CombatEngine::buildOnHitRiderSpec(const BattleMap& bm, const Attack& action, const Weapon& w) const
{
    OnHitRiderSpec s;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (action.attacker_idx < 0 || action.attacker_idx >= n || action.target_idx < 0 || action.target_idx >= n)
        return s;
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(action.attacker_idx)];
    const PlacedAgent& tgt_pt = agents[static_cast<std::size_t>(action.target_idx)];
    const Agent::Stats& as = atk_pt.agent->getStats();
    const Agent::Stats& ts = tgt_pt.agent->getStats();
    const Agent::Conditions& ac = atk_pt.agent->getConditions();
    const bool str_weapon    = w.type == WeaponType::Melee || w.thrown;
    const bool is_weapon_atk = w.type == WeaponType::Melee || w.type == WeaponType::Ranged || w.thrown;
    auto magicMult = [&](int type) {
        return ts.magic_damage_multipliers[static_cast<std::size_t>(
            std::clamp(type, 0, static_cast<int>(MagicDamage_t::NumMagicDamage_t) - 1))];
    };

    // resolveAttack's two flat pieces.
    s.rage        = rageDamageBonusFor(w, as, ac);
    s.inspiration = std::max(0, ctx_.pending_damage_bonus_);
    // The general feats and fighting styles.
    s.savage = as.hasFeat("Savage Attacker") && !ac.savage_attacker_used_this_turn;
    if (as.hasFeat("Great Weapon Master") && w.heavy && str_weapon && action.attack_slot != "bonus")
        s.gwm = as.prof_bonus;
    // Dueling: a one-handed melee weapon and no other weapon (a Shield or an empty slot doesn't count).
    if (as.hasFeat("Dueling") && w.type == WeaponType::Melee && !w.two_handed) {
        bool another_weapon = false;
        for (int i = 0; i < static_cast<int>(atk_pt.weapons.size()); ++i) {
            if (i == action.weapon_idx) continue;
            const Weapon& other = atk_pt.weapons[static_cast<std::size_t>(i)];
            if (other.is_shield || other.name.find("Shield") != std::string::npos) continue;
            if (!other.physicalDamageRolls.empty() || !other.magicDamageRolls.empty()) {
                another_weapon = true;
                break;
            }
        }
        if (!another_weapon) s.dueling = 2;
    }
    if (as.hasFeat("Thrown Weapon Fighting") && w.thrown) s.thrown_style = 2;
    // Heavy Armor Master on the target: Heavy armor is an equipped piece with a 0 DEX cap.
    if (ts.hasFeat("Heavy Armor Master"))
        for (const auto& piece : tgt_pt.armor)
            if (!piece.name.empty() && piece.dex_mod_cap == 0) { s.ham = ts.prof_bonus; break; }

    // The dice riders, in applyAttackResult's order.
    const int barb = as.classLevel(CharacterClass::Barbarian);
    s.divine_fury = as.hasClass(CharacterClass::Barbarian) && as.barbarian_subclass == ZealotPath &&
                    ac.raging && !ac.zealot_divine_fury_used && str_weapon;
    if (s.divine_fury) s.dice.push_back({"Divine Fury", 1, 2, 6, barb / 2, false, 1.0f});
    // Frenzy (2024): only on a turn the Berserker used Reckless Attack while raging. reckless_attack
    // is set when it is used and cleared at the start of the Barbarian's own turn.
    s.frenzy = as.hasClass(CharacterClass::Barbarian) && as.barbarian_subclass == BerserkerPath &&
               ac.raging && ac.reckless_attack && !ac.berserker_frenzy_used && str_weapon;
    if (s.frenzy) {
        const int nd = getRageDamageBonus(barb);
        s.dice.push_back({"Frenzy", nd, 2 * nd, 6, 0, false, 1.0f});
    }
    if (const MarkRiderSpec hm = buildMarkRiderSpec(as, ts, action.target_idx, false); hm.applies) {
        s.mark = true;
        s.dice.push_back({"Hunter's Mark", hm.num_dice, 2 * hm.num_dice, hm.die_size, 0, true, hm.mult});
    }
    s.weapon_rider = as.weapon_rider_turns > 0 && as.weapon_rider_dice > 0 && w.droppable() && !w.is_shield;
    if (s.weapon_rider)
        s.dice.push_back({"weapon rider", as.weapon_rider_dice, 2 * as.weapon_rider_dice, as.weapon_rider_die_size,
                          0, true, magicMult(as.weapon_rider_damage_type)});
    s.absorb = w.type == WeaponType::Melee && !action.thrown && !w.is_shield && ac.absorb_rider_armed &&
               ac.absorb_rider_dice > 0 && ac.absorb_rider_type >= 0;
    if (s.absorb)
        s.dice.push_back({"absorb elements", ac.absorb_rider_dice, 2 * ac.absorb_rider_dice, 6, 0, true,
                          magicMult(ac.absorb_rider_type)});
    if (!w.is_shield) {
        const MagicDamageRoll aura = rules::weaponRiderAura(bm, action.attacker_idx);
        s.aura = aura.num_dice > 0;
        if (s.aura)
            s.dice.push_back({"aura rider", aura.num_dice, 2 * aura.num_dice, aura.die_size, 0, true,
                              magicMult(static_cast<int>(aura.type))});
    }
    s.colossus = is_weapon_atk && as.hasClass(CharacterClass::Ranger) && as.ranger_subclass == HunterPath &&
                 as.classLevel(CharacterClass::Ranger) >= 3 && as.hunter_prey == HunterPrey::ColossusSlayer &&
                 !ac.colossus_slayer_used && ts.hp_cur < ts.hp_max;
    if (s.colossus) s.dice.push_back({"Colossus Slayer", 1, 2, 8, 0, false, 1.0f});
    s.dreadful = is_weapon_atk && as.fey_dreadful_strikes && !ac.fey_dreadful_strikes_used;
    if (s.dreadful)
        s.dice.push_back({"Dreadful Strikes", 1, 2, as.fey_dreadful_strikes_die_size, 0, true,
                          magicMult(static_cast<int>(MagicDamage_t::Psychic))});

    if (as.weapon_mastery > 0 && w.proficient && w.mastery == WeaponMastery::Graze)
        s.graze = std::max(0, damageAbilityMod(w, as));

    // Automatic riders the forecast leaves out (memory/known_limitations.md, Layer 1 forecast).
    if (as.hasFeat("Piercer")) s.unmodelled.emplace_back("Piercer");
    if (as.hasFeat("Boon of Irresistible Offense")) s.unmodelled.emplace_back("Overwhelming Strike");
    return s;
}

int CombatEngine::rollRiderDice(const RiderDice& rd, bool crit) noexcept
{
    const int dice = crit ? rd.crit_dice : rd.num_dice;
    int raw = 0;
    for (int i = 0; i < dice; ++i) raw += roll(rd.die_size);
    raw += rd.flat;
    if (rd.floor0) raw = std::max(0, raw);
    return rd.scaled ? static_cast<int>(static_cast<float>(raw) * rd.mult) : raw;
}

AttackOfferSpec CombatEngine::buildAttackOfferSpec(const BattleMap& bm, const Attack& action, const Weapon& w,
                                                   bool brutal_strike) const
{
    AttackOfferSpec o;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (action.attacker_idx < 0 || action.attacker_idx >= n || action.target_idx < 0 || action.target_idx >= n)
        return o;
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(action.attacker_idx)];
    const PlacedAgent& tgt_pt = agents[static_cast<std::size_t>(action.target_idx)];
    const Agent::Stats& as = atk_pt.agent->getStats();
    const Agent::Conditions& ac = atk_pt.agent->getConditions();
    const bool unarmed = w.name == "MonkUnarmed" || w.name == "Unarmed";
    const bool is_weapon_atk = w.type == WeaponType::Melee || w.type == WeaponType::Ranged || w.thrown;
    const bool own_turn = ctx_.turn_agent_idx_ < 0 || ctx_.turn_agent_idx_ == action.attacker_idx;
    const int monk = as.classLevel(CharacterClass::Monk);

    o.brutal_strike = brutal_strike;

    // Sneak Attack: once per turn, a Finesse or Ranged weapon. The roll's Advantage, or an ally of the
    // Rogue (an enemy of the target) within 5 ft of the target that isn't Incapacitated, qualifies it.
    if (as.hasClass(CharacterClass::Rogue) && (w.finesse || w.type == WeaponType::Ranged) && !ac.sneak_attack_used) {
        o.sneak_attack = true;
        const int tgt_sz = tgt_pt.agent->getSize();
        for (int i = 0; i < n; ++i) {
            if (i == action.attacker_idx || i == action.target_idx) continue;
            const PlacedAgent& ally = agents[static_cast<std::size_t>(i)];
            if (ally.removed_from_play) continue;
            if (!areAllies(bm, action.attacker_idx, i)) continue;   // must be the rogue's ally
            const Agent::Conditions& c = ally.agent->getConditions();
            if (c.dead || c.unconscious || c.incapacitated) continue;   // can't threaten
            if (footprintDistance(ally.origin, ally.agent->getSize(), tgt_pt.origin, tgt_sz) <= 1) {
                o.sneak_ally = i;
                break;
            }
        }
    }

    // Stunning Strike (L5): a Monk weapon or an Unarmed Strike. The engine has no Simple/Martial
    // category, so a Monk weapon is a melee weapon that is neither Heavy nor two-handed.
    const bool monk_weapon_or_unarmed =
        unarmed || (w.type == WeaponType::Melee && !w.heavy && !w.two_handed && !w.is_shield && !action.thrown);
    o.stunning_strike = as.hasClass(CharacterClass::Monk) && monk >= 5 && monk_weapon_or_unarmed &&
                        !ac.stunning_strike_used;
    // Warrior of the Open Hand: a rider on a Flurry (bonus-slot) unarmed hit; Quivering Palm at L17.
    const bool open_hand = as.hasClass(CharacterClass::Monk) && as.monk_subclass == WarriorOfTheOpenHandPath &&
                           unarmed;
    o.open_hand_rider = open_hand && action.attack_slot == "bonus";
    o.quivering_palm  = open_hand && monk >= 17;
    // Warrior of Mercy Hand of Harm (L3): once per turn below L11.
    o.hand_of_harm = as.hasClass(CharacterClass::Monk) && as.monk_subclass == WarriorOfMercyPath && unarmed &&
                     monk >= 3 && (monk >= 11 || !ac.hand_of_harm_used);
    o.elemental_attunement_move = as.hasClass(CharacterClass::Monk) &&
                                  as.monk_subclass == WarriorOfFourElementsPath && w.name == "MonkUnarmed" &&
                                  ac.elemental_attunement_active;

    // Battle Master: a maneuver on a hit, Precision Attack on a miss, while a Superiority Die is left.
    if (as.hasClass(CharacterClass::Fighter) && as.fighter_subclass == BattleMasterPath) {
        const Resource* sd = as.getResource("Superiority Dice");
        o.maneuver = o.precision = sd && sd->current > 0;
    }
    // Psi Warrior Psionic Strike (L3): once per turn, a Psionic Energy die left.
    if (as.hasClass(CharacterClass::Fighter) && as.fighter_subclass == PsiWarriorPath &&
        as.classLevel(CharacterClass::Fighter) >= 3 && !ac.psionic_strike_used) {
        const Resource* ped = as.getResource("Psionic Energy");
        o.psionic_strike = ped && ped->current > 0;
    }

    // Divine Smite: a melee or unarmed hit, the Bonus Action free, no leveled spell this turn, a slot.
    if (as.hasClass(CharacterClass::Paladin) &&
        (w.type == WeaponType::Melee || unarmed) &&
        !ac.divine_smite_used && !as.leveled_spell_cast_this_turn &&
        hasBonusAction(bm, action.attacker_idx)) {
        for (int lvl = 1; lvl <= 9 && !o.divine_smite; ++lvl)
            if (as.spell_slots_remaining[static_cast<std::size_t>(lvl - 1)] > 0) o.divine_smite = true;
    }
    // Eldritch Smite (L5, Pact of the Blade + the invocation): a pact-weapon hit, as Divine Smite, a pact slot.
    if (as.hasClass(CharacterClass::Warlock) && as.classLevel(CharacterClass::Warlock) >= 5 && w.pact_weapon &&
        as.hasInvocation(13) && as.hasInvocation(15) &&
        !ac.eldritch_smite_used && !as.leveled_spell_cast_this_turn &&
        hasBonusAction(bm, action.attacker_idx)) {
        const int psl = as.pact_slot_level();
        o.eldritch_smite = psl >= 1 && as.spell_slots_remaining[static_cast<std::size_t>(psl - 1)] > 0;
    }
    o.hurl_through_hell = canHurlThroughHell(bm, action.attacker_idx, action.target_idx);

    // Horde Breaker (Hunter L3): any weapon attack on the Ranger's own turn, until it is taken.
    o.horde_breaker = is_weapon_atk && !action.opportunity && as.hasClass(CharacterClass::Ranger) &&
                      as.ranger_subclass == HunterPath && as.classLevel(CharacterClass::Ranger) >= 3 &&
                      as.hunter_prey == HunterPrey::HordeBreaker && !ac.horde_breaker_used && own_turn;
    // Gloom Stalker Dreadful Strike (L3): a weapon hit, once per turn, a Dread Ambusher use left.
    if (is_weapon_atk && as.hasClass(CharacterClass::Ranger) && as.ranger_subclass == GloomStalkerPath &&
        as.classLevel(CharacterClass::Ranger) >= 3 && !ac.dreadful_strike_used) {
        const Resource* da = as.getResource("Dread Ambusher");
        o.dreadful_strike = da && da->current > 0;
    }
    // Lifedrinker (L9, Pact of the Blade + the invocation): a pact-weapon hit, once per turn.
    o.lifedrinker = as.hasClass(CharacterClass::Warlock) && as.classLevel(CharacterClass::Warlock) >= 9 &&
                    w.pact_weapon && as.hasInvocation(13) && as.hasInvocation(16) && !ac.lifedrinker_used;
    // Shield Master Shield Bash: a Melee weapon (not an Unarmed Strike) on a creature within 5 ft, the
    // Attack action on the holder's own turn, a Shield held, once per turn.
    o.shield_bash = as.hasFeat("Shield Master") && w.type == WeaponType::Melee && !unarmed &&
                    footprintDistance(atk_pt.origin, atk_pt.agent->getSize(), tgt_pt.origin,
                                      tgt_pt.agent->getSize()) <= 1 &&
                    !action.opportunity && action.attack_slot != "bonus" && !ac.shield_bash_used && own_turn &&
                    rules::isHoldingShield(bm, action.attacker_idx);
    // Wild Heart L14 Ram: raging with the Ram power, a melee hit on a Large-or-smaller creature.
    o.ram_prone = w.type == WeaponType::Melee && as.hasClass(CharacterClass::Barbarian) &&
                  as.barbarian_subclass == WildHeartPath && as.classLevel(CharacterClass::Barbarian) >= 14 &&
                  as.wild_heart_power == RamPower && ac.raging && tgt_pt.agent->getSize() <= 2;
    return o;
}

int CombatEngine::damageAgent(BattleMap& bm, int idx, int amount) noexcept
{
    Agent::Stats s = bm.getAgentStats(idx);
    if (s.hp_max == 0 && s.hp_cur == 0) return 0;   // default-constructed → invalid idx
    // Bastion of Law ward (if any) soaks damage first, then temp HP, then hp_cur.
    amount = applyBastionWard(bm, idx, s, amount);
    // Temporary HP absorbs damage first, then overflow damages hp_cur
    int overflow = std::max(0, amount - s.temp_hp);
    s.temp_hp = std::max(0, s.temp_hp - amount);
    s.hp_cur = std::max(0, s.hp_cur - overflow);
    bm.setAgentStats(idx, s);

    // Barbarian L11 Relentless Rage: while raging, when damage would reduce you to 0 HP
    // (not an outright kill), make a CON save DC 10 (or higher if already used). Success = drop to 1 HP instead.
    // This runs BEFORE the concentration-drop check so a saved Barbarian keeps concentration.
    if (s.hp_cur <= 0) {
        Agent::Conditions cond = bm.getAgentConditions(idx);
        if (cond.raging &&
            s.hasClass(CharacterClass::Barbarian) &&
            s.classLevel(CharacterClass::Barbarian) >= 11) {
            // Make a CON save vs Relentless Rage DC
            int save_roll = 0;
            {   // the encounter record (Step 5d): the save, in its own roll
                RecRollScope rec_sv(*ctx_.rec_, "save", idx, -1, "Relentless Rage");
                rec_sv.ability(rules::saveAbbrev(SaveCon));
                save_roll = roll(20, saveModFor(bm, idx, SaveCon));
                if (RecRoll* rr = rec_sv.get()) { rr->total = save_roll; rr->totaled = true; }
            }
            if (save_roll >= s.relentless_rage_dc) {
                // Success: drop to 1 HP instead of 0, and increase DC for next use
                s.hp_cur = 1;
                s.relentless_rage_dc += 5;
                bm.setAgentStats(idx, s);
                log_("{} makes a Relentless Rage save (DC {}, rolled {}) and drops to 1 HP! "
                     "Next use: DC {}",
                     agentName(bm, idx), s.relentless_rage_dc - 5, save_roll, s.relentless_rage_dc);
                return s.hp_cur;
            }
        }
    }

    // Orc Relentless Endurance (SPECIES_PLAN.md SP4): reduced to 0 HP but not killed outright, drop
    // to 1 HP instead, once per Long Rest. Auto-fires (a life-save), after the Barbarian's own
    // Relentless Rage save so a raging Orc keeps this for later.
    if (s.hp_cur <= 0 && s.hasSpeciesFlag(kSpeciesRelentless) && !s.relentless_endurance_used) {
        s.relentless_endurance_used = true;
        s.hp_cur = 1;
        bm.setAgentStats(idx, s);
        log_("{} refuses to fall (Relentless Endurance): drops to 1 HP instead", agentName(bm, idx));
        return s.hp_cur;
    }

    // Paladin Oath of the Ancients L15 Undying Sentinel: when reduced to 0 HP and not killed outright,
    // drop to 1 HP instead and regain 3× Paladin level HP. Once per long rest. The paladin's own
    // life-save, so it runs before an ally's Rage of the Gods rescue below.
    if (s.hp_cur <= 0) {
        if (s.hasClass(CharacterClass::Paladin) &&
            s.paladin_oath == OathOfAncientsPath &&
            s.classLevel(CharacterClass::Paladin) >= 15 && !s.undying_sentinel_used) {
            s.undying_sentinel_used = true;
            s.hp_cur = std::min(s.hp_max, 1 + 3 * s.classLevel(CharacterClass::Paladin));
            bm.setAgentStats(idx, s);
            log_("{} refuses to fall (Undying Sentinel): drops to 1 HP and regains {} — now at {} HP",
                 agentName(bm, idx), 3 * s.classLevel(CharacterClass::Paladin), s.hp_cur);
            return s.hp_cur;
        }
    }

    // Zealot L14 Rage of the Gods — Revivification: when a creature within 30 ft of a Zealot in the
    // divine-warrior form would drop to 0 HP, that Zealot may spend their reaction + one Rage use to
    // instead set the creature's HP to the Zealot's Barbarian level. Auto-fires (it's a life-save). The
    // Zealot itself qualifies ("a creature within 30 feet of you" includes self). Runs after Relentless
    // Rage so a Barbarian's own save takes priority.
    if (s.hp_cur <= 0) {
        const auto& agents = bm.placedAgents();
        for (std::size_t z = 0; z < agents.size(); ++z) {
            const PlacedAgent& zp = agents[z];
            const Agent::Conditions& zc = zp.agent->getConditions();
            if (!zc.rage_of_gods_active || !canTakeReaction(zc) || zc.dead) continue;
            const Agent::Stats& zs = zp.agent->getStats();
            auto rage_it = zs.resources.find("Rage");
            if (rage_it == zs.resources.end() || rage_it->second.current <= 0) continue;
            // Within 30 ft (Euclidean cell distance × 5 ft).
            const PlacedAgent& tp = agents[static_cast<std::size_t>(idx)];
            const float dx = static_cast<float>(zp.origin.col - tp.origin.col);
            const float dy = static_cast<float>(zp.origin.row - tp.origin.row);
            if (std::sqrt(dx * dx + dy * dy) * 5.0f > 30.0f) continue;

            // Revive: set HP to the Zealot's Barbarian level; spend the Zealot's reaction + a Rage use.
            s.hp_cur = std::max(1, zs.classLevel(CharacterClass::Barbarian));
            bm.setAgentStats(idx, s);
            Agent::Stats zs_mut = bm.getAgentStats(static_cast<int>(z));
            zs_mut.resources.at("Rage").current -= 1;
            bm.setAgentStats(static_cast<int>(z), zs_mut);
            Agent::Conditions zc_mut = bm.getAgentConditions(static_cast<int>(z));
            zc_mut.reaction_used = true;
            bm.setAgentConditions(static_cast<int>(z), zc_mut);
            log_("{} uses Revivification on {}: HP set to {} (reaction + 1 Rage)",
                 agentName(bm, static_cast<int>(z)), agentName(bm, idx), s.hp_cur);
            return s.hp_cur;
        }
    }

    // If agent is now dead, drop concentration
    if (s.hp_cur <= 0) {
        const auto& agents = bm.placedAgents();
        if (idx >= 0 && static_cast<std::size_t>(idx) < agents.size()) {
            Agent::Conditions cond = bm.getAgentConditions(idx);
            if (cond.concentrating) {
                std::string spell_name = cond.concentrating_on;
                cond.concentrating = false;
                cond.concentrating_on = "";
                bm.setAgentConditions(idx, cond);
                // Remove spell effects from this agent's concentration spell
                const auto& effects = bm.activeSpellEffects();
                std::vector<int> to_remove;
                for (const auto& effect : effects) {
                    if (effect.caster_idx == idx && effect.spell.name == spell_name) {
                        to_remove.push_back(effect.effect_id);
                    }
                }
                for (int effect_id : to_remove) {
                    bm.removeSpellEffect(effect_id);
                }
            }
        }
    }

    return s.hp_cur;
}

void CombatEngine::processDamageTaken(BattleMap& bm, int idx, int amount, unsigned magic_type_mask) noexcept
{
    if (amount <= 0) return;  // taking 0 damage is not "taking damage"
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    // Regeneration interrupt (Troll acid/fire, Vampire radiant, …): if this creature regenerates and
    // just took a damage type that shuts off its regeneration, flag its next regen check as suppressed.
    if (magic_type_mask != 0u) {
        Agent::Stats rs = bm.getAgentStats(idx);
        if (rs.regeneration_amount > 0 && !rs.regen_suppressed &&
            !rs.regen_interrupt_damage_types.empty()) {
            for (int t : rs.regen_interrupt_damage_types) {
                if (t >= 0 && (magic_type_mask & (1u << static_cast<unsigned>(t))) != 0u) {
                    rs.regen_suppressed = true;
                    bm.setAgentStats(idx, rs);
                    log_("{}'s Regeneration will be suppressed next turn ({} damage taken)",
                         agentName(bm, idx),
                         magicDamageName(static_cast<MagicDamage_t>(t)));
                    break;
                }
            }
        }
    }

    std::vector<int> to_remove;
    for (const auto& cond : conditions_.all()) {
        if (cond.agent_idx != idx) continue;

        if (cond.on_damage == OnDamage_t::End) {
            to_remove.push_back(cond.condition_id);
            log_("{} takes damage — {} ends.", agentName(bm, idx), cond.condition_name);
        } else if (cond.on_damage == OnDamage_t::RepeatSave) {
            // Damage-triggered save is made at Advantage (Tasha's Hideous Laughter).
            RecRollScope rec_sv(*ctx_.rec_, "save", idx, cond.caster_idx, cond.condition_name);   // Step 5d
            rec_sv.ability(rules::saveAbbrev(cond.save_ability));
            int total = rollAdvantage(20, saveModFor(bm, idx, cond.save_ability));
            total = applyIndomitableMight(bm, idx, cond.save_ability, total);
            rec_sv.d20(total, cond.save_dc, total >= cond.save_dc ? "success" : "fail");
            if (total >= cond.save_dc) {
                to_remove.push_back(cond.condition_id);
                log_("{} shakes off {} after taking damage ({} vs DC {}).",
                     agentName(bm, idx), cond.condition_name, total, cond.save_dc);
            } else {
                log_("{} fails the on-damage save vs {} ({} vs DC {}).",
                     agentName(bm, idx), cond.condition_name, total, cond.save_dc);
            }
        }
    }
    for (int cid : to_remove) removeAgentCondition(bm, cid);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Resolution
// ─────────────────────────────────────────────────────────────────────────────

AttackResult CombatEngine::resolveAttack(const Weapon& w,
                                          const Agent& attacker,
                                          const Agent& target,
                                          bool advantage,
                                          bool disadvantage,
                                          bool suppress_positive_mod,
                                          const BattleMap* bm,
                                          int target_idx)
{
    // Forcecage Box (10-ft solid): a two-way wall — an attack never crosses between a sealed occupant
    // and anyone outside. Exactly one of the pair being sealed means they are on opposite sides of it.
    // (availableAttacks already omits these targets; this guards direct callers / summoned attacks too.)
    // Untouchable is the same two-way seal (rules::sealedApart).
    if (rules::sealedApart(attacker.getConditions(), target.getConditions())) {
        AttackResult blocked;
        blocked.valid     = true;
        blocked.hit       = false;
        blocked.hp_before = target.getStats().hp_cur;
        blocked.hp_after  = target.getStats().hp_cur;
        return blocked;
    }

    // Effective AC: DEX modifier, armor, shield, and defensive feats are folded in by
    // calculateAC (for NPCs base_ac is already the final published value; see calculateAC).
    // The direct resolve_attack convenience binding passes no map/index — fall back to the
    // raw base_ac there (no DEX layering available without the placed-agent context).
    int target_ac = (bm && target_idx >= 0)
                        ? calculateAC(*bm, target_idx)
                        : target.getStats().base_ac;
    // A held one-shot Advantage the attacker owns (Tides of Chaos, Lucky). rollToHit only sees
    // stats, so it can take an anonymous grant but not tell whose an owned one is.
    int attacker_idx = -1;
    if (bm) {
        const auto agents = bm->placedAgents();
        for (std::size_t i = 0; i < agents.size(); ++i)
            if (agents[i].agent.get() == &attacker) {
                attacker_idx = static_cast<int>(i);
                foldHeldAdvantage(*bm, attacker_idx, advantage, disadvantage);
                break;
            }
    }
    RecActScope rec_act(*ctx_.rec_, attacker_idx, target_idx);   // the encounter record (Step 5d)
    AttackResult r = rollToHit(w, attacker.getStats(), target_ac, advantage, disadvantage,
                               attacker.getConditions().exhaustion_level,
                               target.getStats().blade_warded);
    r.hp_before = target.getStats().hp_cur;
    if (ctx_.rec_->on()) r.rec_attack_roll = ctx_.rec_->lastAttackRoll();   // E20

    if (r.hit) {
        rollDamage(w, attacker.getStats(), target.getStats(), r, suppress_positive_mod, bm, target_idx);
        if (ctx_.rec_->on()) r.rec_damage_roll = ctx_.rec_->lastClosedRoll();   // E20: the hit's weapon roll

        // Combat Inspiration damage mode (Valor Bard L3+): consume pending die bonus to this damage roll
        int inspiration_bonus = consumePendingDamageBonus();
        if (inspiration_bonus > 0) {
            r.total_damage += inspiration_bonus;
            r.damage_breakdown.push_back({"combat inspiration", inspiration_bonus});
            ctx_.rec_->addToRoll(ctx_.rec_->lastClosedRoll(), "Combat Inspiration", inspiration_bonus);
        }

        // Barbarian Rage damage bonus (STR-based attacks only)
        // Applies to melee and thrown weapons (where STR is the primary damage ability)
        if (const int rage_bonus = rageDamageBonusFor(w, attacker.getStats(), attacker.getConditions());
            rage_bonus > 0) {
            r.total_damage += rage_bonus;
            r.damage_breakdown.push_back({"rage", rage_bonus});
            ctx_.rec_->addToRoll(ctx_.rec_->lastClosedRoll(), "Rage", rage_bonus);
        }

        // Compute resulting HP without mutating the target — the caller applies
        // the damage to its working stats copy and persists it once. (Temp HP
        // absorbs first, then overflow reduces hp_cur.)
        int overflow = std::max(0, r.total_damage - target.getStats().temp_hp);
        r.hp_after = std::clamp(target.getStats().hp_cur - overflow, 0, target.getStats().hp_max);
    } else {
        r.hp_after = target.getStats().hp_cur;
    }

    r.target_down = (r.hp_after <= 0);
    r.valid       = true;
    return r;
}

// Shield only matters on a non-critical hit whose +5 AC could actually flip the outcome to a miss,
// and only if the target can cast Shield right now. Shared gate so the inline (auto/RL) and
// suspendable (GUI) paths offer the reaction under identical conditions.
bool CombatEngine::shouldOfferDefenderShield(const BattleMap& bm, const Attack& action,
                                             const AttackResult& r) const
{
    if (!r.hit || r.critical) return false;
    if (r.total_roll >= r.target_ac + 5) return false;
    return canCastShield(bm, action.target_idx);
}

// Rogue Uncanny Dodge (L5+): the target may spend its reaction to halve an attack's damage. Pure
// damage-reduction OnHit reaction (no resource beyond the reaction), so it only matters on a hit that
// actually dealt damage.
bool CombatEngine::canUncannyDodge(const BattleMap& bm, int target_idx) const
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(target_idx)) return false;       // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(target_idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(target_idx);
    if (s.hp_cur <= 0) return false;
    return s.hasClass(CharacterClass::Rogue) && s.classLevel(CharacterClass::Rogue) >= 5;
}

bool CombatEngine::applyUncannyDodge(BattleMap& bm, int reactor_idx, AttackResult& r)
{
    if (!canUncannyDodge(bm, reactor_idx)) return false;
    if (!r.hit || r.total_damage <= 0) return false;
    const int before = r.total_damage;
    r.total_damage   = before / 2;
    Agent::Conditions cond = bm.getAgentConditions(reactor_idx);
    cond.reaction_used = true;
    bm.setAgentConditions(reactor_idx, cond);
    r.damage_breakdown.push_back({"uncanny dodge", r.total_damage - before});  // negative: reduction
    ctx_.rec_->addToRoll(r.rec_damage_roll, "Uncanny Dodge", r.total_damage - before);   // E20
    log_("Uncanny Dodge: {} halves the attack ({} -> {})",
         agentName(bm, reactor_idx), before, r.total_damage);
    return true;
}

// Grave Domain Cleric (L6+) Sentinel at Death's Door. The protected creature is the cleric itself or
// a Bloodied (HP <= half max, judged before this hit lands) ally the cleric can see within 60 ft.
bool CombatEngine::canSentinelAtDeathsDoor(const BattleMap& bm, int cleric_idx, int target_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (cleric_idx < 0 || cleric_idx >= n || target_idx < 0 || target_idx >= n) return false;
    if (bm.isAgentOnDeck(cleric_idx)) return false;
    const Agent::Stats cs = bm.getAgentStats(cleric_idx);
    if (cs.lacksClass(CharacterClass::Cleric) || cs.cleric_subclass != GraveDomain ||
        cs.classLevel(CharacterClass::Cleric) < 6 || cs.hp_cur <= 0) return false;
    const Resource* uses = cs.getResource("Sentinel at Death's Door");
    if (!uses || uses->current <= 0) return false;
    if (!canTakeReaction(bm.getAgentConditions(cleric_idx))) return false;
    if (cleric_idx == target_idx) return true;
    if (!areAllies(bm, cleric_idx, target_idx)) return false;
    const Agent::Stats ts = bm.getAgentStats(target_idx);
    if (bm.getAgentConditions(target_idx).dead || ts.hp_cur * 2 > ts.hp_max) return false;  // Bloodied
    if (!canSee(bm, cleric_idx, target_idx)) return false;
    const PlacedAgent& cp = agents[static_cast<std::size_t>(cleric_idx)];
    const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
    return footprintDistance(cp.origin, cp.agent->getSize(), tp.origin, tp.agent->getSize()) * 5 <= 60;
}

bool CombatEngine::applySentinelAtDeathsDoor(BattleMap& bm, int cleric_idx, const Attack& action,
                                             const Weapon& w, AttackResult& r)
{
    if (!r.hit || r.total_damage <= 0) return false;
    if (!canSentinelAtDeathsDoor(bm, cleric_idx, action.target_idx)) return false;
    (void)spendResource(bm, cleric_idx, "Sentinel at Death's Door", 1);
    Agent::Conditions cc = bm.getAgentConditions(cleric_idx);
    cc.reaction_used = true;
    bm.setAgentConditions(cleric_idx, cc);

    if (r.critical) {
        // Cancel the crit: re-roll the weapon's own damage as a normal hit, keeping the flat extras
        // resolveAttack added after it (Rage, Combat Inspiration).
        std::vector<std::pair<std::string, int>> extras;
        int extra_sum = 0;
        for (const auto& kv : r.damage_breakdown)
            if (kv.first != "weapon") { extras.push_back(kv); extra_sum += kv.second; }
        r.critical      = false;
        r.magic_damage_types.clear();
        r.physical_damage_types.clear();
        r.magic_damage_dealt.fill(0);
        log_("Sentinel at Death's Door: {}'s Critical Hit becomes a normal hit",
             agentName(bm, action.attacker_idx));
        rollDamage(w, bm.getAgentStats(action.attacker_idx), bm.getAgentStats(action.target_idx), r,
                   action.no_ability_damage, &bm, action.target_idx);
        r.rec_damage_roll = ctx_.rec_->replaceDamageRoll(r.rec_damage_roll, ctx_.rec_->lastClosedRoll());   // E20
        ctx_.rec_->addToRoll(r.rec_damage_roll, "carried over", extra_sum);
        r.total_damage += extra_sum;
        for (auto& kv : extras) r.damage_breakdown.push_back(std::move(kv));
    }
    r.crit_canceled  = true;   // also blocks a later auto-crit (melee vs Paralyzed/Unconscious)
    const int before = r.total_damage;
    r.total_damage   = before / 2;
    r.damage_breakdown.push_back({"sentinel at death's door", r.total_damage - before});  // negative
    ctx_.rec_->addToRoll(r.rec_damage_roll, "Sentinel at Death's Door", r.total_damage - before);   // E20
    log_("Sentinel at Death's Door: {} halves the damage to {} ({} -> {})", agentName(bm, cleric_idx),
         agentName(bm, action.target_idx), before, r.total_damage);
    return true;
}

std::vector<int> CombatEngine::sentinelAtDeathsDoorReactors(const BattleMap& bm, const Attack& action,
                                                            const AttackResult& r) const
{
    std::vector<int> out;
    if (!r.hit || r.total_damage <= 0) return out;
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int i = 0; i < n; ++i)
        if (i != action.attacker_idx && canSentinelAtDeathsDoor(bm, i, action.target_idx)) out.push_back(i);
    return out;
}

bool CombatEngine::maybeSentinelAtDeathsDoorInline(BattleMap& bm, const Attack& action, const Weapon& w,
                                                   AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the suspendable window in advanceAttack.
    if (!decider_) return false;
    for (int cleric : sentinelAtDeathsDoorReactors(bm, action, r)) {
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnHit;
        ctx.reactor_idx = cleric;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Sentinel at Death's Door (halve the damage)", "SentinelAtDeathsDoor"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "SentinelAtDeathsDoor") continue;
        if (applySentinelAtDeathsDoor(bm, cleric, action, w, r)) return true;   // once per hit
    }
    return false;
}

bool CombatEngine::canBeguilingDefenses(const BattleMap& bm, int target_idx) const
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(target_idx)) return false;       // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(target_idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(target_idx);
    if (s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Warlock) ||
        s.warlock_subclass != ArchfeyPath || s.classLevel(CharacterClass::Warlock) < 10) return false;
    // Needs either an unspent use or a Pact Magic slot to restore it (spent as part of the reaction).
    const Resource* bd = s.getResource("Beguiling Defenses");
    const bool has_use = bd && bd->current > 0;
    const int  psl = s.pact_slot_level();
    const bool can_spend_slot =
        psl >= 1 && s.spell_slots_remaining[static_cast<std::size_t>(psl - 1)] > 0;
    return has_use || can_spend_slot;
}

bool CombatEngine::applyBeguilingDefenses(BattleMap& bm, int reactor_idx, const Attack& action, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "save", action.attacker_idx, reactor_idx, "Beguiling Defenses");   // Step 5d
    if (!canBeguilingDefenses(bm, reactor_idx)) return false;
    if (!r.hit || r.total_damage <= 0) return false;

    // Spend the cost: one use first, else a Pact Magic slot restores it (the use is then consumed).
    Agent::Stats s = bm.getAgentStats(reactor_idx);
    Resource* bd = s.getResource("Beguiling Defenses");
    const bool has_use = bd && bd->current > 0;
    if (has_use) {
        bd->spend(1);
        s.resources["Beguiling Defenses"] = *bd;
    } else {
        const int psl = s.pact_slot_level();
        s.spell_slots_remaining[static_cast<std::size_t>(psl - 1)] -= 1;
        log_("{} spends a Pact Magic slot to reuse Beguiling Defenses", agentName(bm, reactor_idx));
    }
    bm.setAgentStats(reactor_idx, s);

    // Halve the incoming damage (round down) and spend the reaction.
    const int before = r.total_damage;
    r.total_damage   = before / 2;
    Agent::Conditions cond = bm.getAgentConditions(reactor_idx);
    cond.reaction_used = true;
    bm.setAgentConditions(reactor_idx, cond);
    r.damage_breakdown.push_back({"beguiling defenses", r.total_damage - before});  // negative: reduction
    ctx_.rec_->addToRoll(r.rec_damage_roll, "Beguiling Defenses", r.total_damage - before);   // E20
    log_("Beguiling Defenses: {} halves the attack ({} -> {})",
         agentName(bm, reactor_idx), before, r.total_damage);

    // Force the attacker to make a WIS save vs the warlock's CHA spell save DC; on a failure the
    // attacker takes Psychic damage equal to the (halved) damage the warlock takes.
    const int attacker = action.attacker_idx;
    const auto& agents = bm.placedAgents();
    if (attacker < 0 || attacker >= static_cast<int>(agents.size())) return true;
    Agent::Stats atk = bm.getAgentStats(attacker);
    if (atk.hp_cur <= 0) return true;

    const int save_dc  = rules::spellSaveDcFromAbility(s, SaveCha);
    const int save_mod = saveModFor(bm, attacker, SaveWis);
    const int save_d20 = roll(20);
    const int save_total = save_d20 + save_mod;
    const bool failed = save_total < save_dc;
    rec_roll.ability("WIS");
    rec_roll.d20(save_total, save_dc, failed ? "fail" : "success", false, save_d20 == 1);
    log_("{} makes a WIS save vs Beguiling Defenses (DC {}): {} + {} = {} ({})",
         agentName(bm, attacker), save_dc, save_d20, save_mod, save_total,
         failed ? "FAILED" : "PASSED");
    if (failed && r.total_damage > 0) {
        int dmg = std::max(0, static_cast<int>(std::lround(
                      static_cast<double>(r.total_damage) *
                      atk.get_magic_damage_multiplier(7 /* Psychic */))));
        if (dmg > 0) {
            damageAgent(bm, attacker, dmg);
            checkConcentrationOnDamage(bm, attacker, dmg, reactor_idx);
            log_("Beguiling Defenses: {} takes {} psychic damage", agentName(bm, attacker), dmg);
        }
    }
    return true;
}

// Superior Hunter's Defense (Hunter Ranger L15): when you take damage, you may spend your reaction to
// gain Resistance to that damage's type until the end of the turn. Modeled as a damage-reduction OnHit
// reaction (halve the triggering damage instance), mirroring Uncanny Dodge — the dominant combat effect.
// (v1: the triggering hit is resisted; the "rest of the turn, same type" persistence is not tracked —
// see known_limitations.md. A single-type hit makes halving the instance equivalent to type Resistance.)
bool CombatEngine::canSuperiorHunterDefense(const BattleMap& bm, int target_idx) const
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(target_idx)) return false;       // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(target_idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(target_idx);
    if (s.hp_cur <= 0) return false;
    return s.hasClass(CharacterClass::Ranger) &&
           s.ranger_subclass == HunterPath && s.classLevel(CharacterClass::Ranger) >= 15;
}

bool CombatEngine::applySuperiorHunterDefense(BattleMap& bm, int reactor_idx, AttackResult& r)
{
    if (!canSuperiorHunterDefense(bm, reactor_idx)) return false;
    if (!r.hit || r.total_damage <= 0) return false;
    const int before = r.total_damage;
    r.total_damage   = before / 2;
    Agent::Conditions cond = bm.getAgentConditions(reactor_idx);
    cond.reaction_used = true;
    // "...Resistance to that damage and any other damage of the same type until the end of the
    // current turn": remember the hit's types; effective*DamageMult reads them, beginTurn clears them.
    for (PhysicalDamage_t t : r.physical_damage_types)
        cond.shd_resist_physical_mask |= (1 << static_cast<int>(t));
    for (MagicDamage_t t : r.magic_damage_types)
        cond.shd_resist_magic_mask |= (1 << static_cast<int>(t));
    bm.setAgentConditions(reactor_idx, cond);
    r.damage_breakdown.push_back({"superior hunter's defense", r.total_damage - before});  // negative
    ctx_.rec_->addToRoll(r.rec_damage_roll, "Superior Hunter's Defense", r.total_damage - before);   // E20
    log_("Superior Hunter's Defense: {} resists the damage ({} -> {}) for the rest of the turn",
         agentName(bm, reactor_idx), before, r.total_damage);
    return true;
}

std::vector<int> CombatEngine::hordeBreakerTargets(const BattleMap& bm, int attacker_idx) const
{
    std::vector<int> out;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (attacker_idx < 0 || attacker_idx >= n) return out;
    const Agent::Conditions c = bm.getAgentConditions(attacker_idx);
    if (!c.horde_breaker_available || c.horde_breaker_used) return out;
    const int origin = c.horde_breaker_origin;
    const auto weapons = bm.getAgentWeapons(attacker_idx);
    if (origin < 0 || origin >= n || c.horde_breaker_weapon < 0 ||
        c.horde_breaker_weapon >= static_cast<int>(weapons.size())) return out;
    const Weapon& w = weapons[static_cast<std::size_t>(c.horde_breaker_weapon)];
    if (w.name.empty()) return out;
    const PlacedAgent& me = agents[static_cast<std::size_t>(attacker_idx)];
    const PlacedAgent& og = agents[static_cast<std::size_t>(origin)];
    for (int j = 0; j < n; ++j) {
        if (j == attacker_idx || j == origin) continue;
        const PlacedAgent& pt = agents[static_cast<std::size_t>(j)];
        if (pt.removed_from_play || bm.isAgentOnDeck(j)) continue;
        if (pt.agent->getConditions().dead || pt.agent->getStats().hp_cur <= 0) continue;
        if (rules::alliedFactions(bm, attacker_idx, j)) continue;
        if (std::find(c.attacked_this_turn.begin(), c.attacked_this_turn.end(), j) != c.attacked_this_turn.end())
            continue;
        if (footprintDistance(og.origin, og.agent->getSize(), pt.origin, pt.agent->getSize()) > 1) continue;
        if (!canAttack(w, bm, me.origin, me.agent->getSize(), pt.origin, pt.agent->getSize(), false)) continue;
        out.push_back(j);
    }
    return out;
}

// A teleport destination within range_cells (5 ft each) of idx's footprint: not its own space, every
// cell of the footprint a legal teleport cell, unoccupied, and a space it can see. Shared by Shadowy
// Dodge (30 ft) and Indomitable Teleport (60 ft).
bool CombatEngine::isSeenTeleportSpace(const BattleMap& bm, int idx, Cell dest, int range_cells) const
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int sz = me.agent->getSize();
    if (dest.col == me.origin.col && dest.row == me.origin.row) return false;
    if (footprintDistance(me.origin, sz, Cell{dest.col, dest.row}, sz) > range_cells) return false;
    for (int r = 0; r < sz; ++r)
        for (int c = 0; c < sz; ++c)
            if (!isValidTeleportDestination(bm, dest.col + c, dest.row + r)) return false;
    if (bm.agentOccupancy(Cell{dest.col, dest.row}, sz, idx) != 0) return false;           // unoccupied
    return bm.hasClearSight(me.origin, sz, Cell{dest.col, dest.row}, sz);                  // a space you can see
}

bool CombatEngine::canParry(const BattleMap& bm, int defender_idx) const
{
    const auto& agents = bm.placedAgents();
    if (defender_idx < 0 || defender_idx >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(defender_idx)) return false;     // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(defender_idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(defender_idx);
    if (s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Fighter) || s.fighter_subclass != BattleMasterPath) return false;
    const Resource* sd = s.getResource("Superiority Dice");
    return sd && sd->current > 0;
}

bool CombatEngine::applyParry(BattleMap& bm, int reactor_idx, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor_idx, -1, "Parry");   // Step 5d (damage reduction)
    if (!canParry(bm, reactor_idx)) return false;
    if (!r.hit || r.total_damage <= 0) return false;
    Agent::Stats s = bm.getAgentStats(reactor_idx);
    const int reduction = roll(s.superiority_die_size) + dndMod(s.dex);
    const int before = r.total_damage;
    r.total_damage = std::max(0, before - reduction);
    Agent::Conditions cond = bm.getAgentConditions(reactor_idx);
    cond.reaction_used = true;
    bm.setAgentConditions(reactor_idx, cond);
    spendResource(bm, reactor_idx, "Superiority Dice", 1);
    r.damage_breakdown.push_back({"parry", r.total_damage - before});  // negative: reduction
    ctx_.rec_->addToRoll(r.rec_damage_roll, "Parry", r.total_damage - before);   // E20
    log_("Parry: {} reduces the attack by {} ({} -> {})",
         agentName(bm, reactor_idx), before - r.total_damage, before, r.total_damage);
    return true;
}

// Paladin Oath of Glory — Glorious Defense (L15). OnHit reaction: when you OR a creature you can see
// within 10 ft is hit by an attack roll, add +CHA (min +1) to that creature's AC vs the attack,
// potentially flipping the hit to a miss; on a resulting miss you may make one weapon attack against
// the attacker if it is within range. pal_idx is the reacting paladin (may be the hit creature itself
// or a bystander within 10 ft of it). Only offered when the +CHA boost would actually flip the hit.
bool CombatEngine::canGloriousDefense(const BattleMap& bm, const Attack& action,
                                      const AttackResult& r, int pal_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const int tgt = action.target_idx;
    if (pal_idx < 0 || pal_idx >= n || tgt < 0 || tgt >= n) return false;
    if (!r.hit || r.critical) return false;                // a natural-20 crit auto-hits; can't be flipped
    if (bm.isAgentOnDeck(pal_idx)) return false;
    const Agent::Stats ps = bm.getAgentStats(pal_idx);
    if (ps.lacksClass(CharacterClass::Paladin) || ps.paladin_oath != OathOfGloryPath ||
        ps.classLevel(CharacterClass::Paladin) < 15 || ps.hp_cur <= 0) return false;
    const Agent::Conditions pc = bm.getAgentConditions(pal_idx);
    if (!canTakeReaction(pc)) return false;
    const Resource* gd = ps.getResource("Glorious Defense");
    if (!gd || gd->current <= 0) return false;
    // The +CHA (min 1) AC boost must actually turn this hit into a miss to be worth offering.
    const int cha_mod = std::max(1, dndMod(ps.cha));
    if (r.total_roll >= r.target_ac + cha_mod) return false;
    // The protected creature must be the paladin itself, or a creature it can see within 10 ft (2 cells).
    if (pal_idx != tgt) {
        const PlacedAgent& pp = agents[static_cast<std::size_t>(pal_idx)];
        const PlacedAgent& tp = agents[static_cast<std::size_t>(tgt)];
        if (footprintDistance(pp.origin, pp.agent->getSize(), tp.origin, tp.agent->getSize()) * 5 > 10)
            return false;
        if (!canSee(bm, pal_idx, tgt)) return false;
    }
    return true;
}

bool CombatEngine::applyGloriousDefense(BattleMap& bm, int pal_idx, const Attack& action, AttackResult& r)
{
    if (!canGloriousDefense(bm, action, r, pal_idx)) return false;
    const Agent::Stats ps = bm.getAgentStats(pal_idx);
    const int cha_mod = std::max(1, dndMod(ps.cha));

    // Spend a Glorious Defense use and the reaction.
    spendResource(bm, pal_idx, "Glorious Defense", 1);
    Agent::Conditions pc = bm.getAgentConditions(pal_idx);
    pc.reaction_used = true;
    bm.setAgentConditions(pal_idx, pc);

    // +CHA AC flips the hit to a miss (canGloriousDefense already verified total_roll < AC + cha_mod).
    r.hit = false;
    log_("Glorious Defense: {} grants +{} AC to {} — the attack misses!",
         agentName(bm, pal_idx), cha_mod, agentName(bm, action.target_idx));

    // On the resulting miss, the paladin may make one weapon attack against the attacker if in range.
    const int widx = riposteWeaponIdx(bm, pal_idx);
    if (widx >= 0 && !ctx_.resolving_sentinel_guard_) {
        const auto threats = threateningAgents(bm, pal_idx, 1);
        if (std::find(threats.begin(), threats.end(), action.attacker_idx) != threats.end()) {
            log_("Glorious Defense: {} counter-attacks {}",
                 agentName(bm, pal_idx), agentName(bm, action.attacker_idx));
            ctx_.resolving_sentinel_guard_ = true;
            AttackResult cr = executeAction(bm, Attack{pal_idx, action.attacker_idx, widx});
            ctx_.resolving_sentinel_guard_ = false;
            (void)cr;
        }
    }
    return true;
}

// Auto/RL Glorious Defense bystander scan: a Glory L15+ paladin OTHER than the hit creature may spend
// its reaction to protect it. The self-protection case flows through defenderOnHitOptions instead.
bool CombatEngine::maybeGloriousDefenseInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    if (!decider_) return false;
    if (!r.hit || r.critical) return false;
    if (ctx_.resolving_sentinel_guard_) return false;
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int pal = 0; pal < n; ++pal) {
        if (pal == action.target_idx) continue;           // self case handled via the defender window
        if (!canGloriousDefense(bm, action, r, pal)) continue;
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnHit;
        ctx.reactor_idx = pal;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Glorious Defense (+CHA AC to the ally — the attack misses, then counter)", "GloriousDefense"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "GloriousDefense") continue;
        return applyGloriousDefense(bm, pal, action, r);
    }
    return false;
}

// Monk Deflect Attacks (L3+) — OnHit defender reaction. When hit by an attack that deals Bludgeoning,
// Piercing, or Slashing damage, the Monk may spend its reaction to reduce that damage by
// 1d10 + DEX modifier + Monk level. At L13 (Deflect Energy) the reaction applies to an attack of ANY
// damage type. No Focus cost for the reduction; the redirect-as-a-ranged-attack clause (spend 1 Focus
// when the damage drops to 0) is deferred — see known_limitations.md. canDeflectAttacks gates
// class/level/reaction/alive; the damage-type gate (and L13 widening) is enforced in apply and at the
// offer site (it needs the AttackResult).
bool CombatEngine::canDeflectAttacks(const BattleMap& bm, int defender_idx) const
{
    const auto& agents = bm.placedAgents();
    if (defender_idx < 0 || defender_idx >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(defender_idx)) return false;     // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(defender_idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(defender_idx);
    if (s.hp_cur <= 0) return false;
    return s.hasClass(CharacterClass::Monk) && s.classLevel(CharacterClass::Monk) >= 3;
}

bool CombatEngine::applyDeflectAttacks(BattleMap& bm, int reactor_idx, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor_idx, -1, "Deflect Attacks");   // Step 5d (damage reduction)
    if (!canDeflectAttacks(bm, reactor_idx)) return false;
    if (!r.hit || r.total_damage <= 0) return false;
    const Agent::Stats s = bm.getAgentStats(reactor_idx);
    // L3–12: only an attack that dealt Bludgeoning/Piercing/Slashing. L13 Deflect Energy: any type.
    if (s.classLevel(CharacterClass::Monk) < 13 && r.physical_damage_types.empty()) return false;
    const int reduction = roll(10) + dndMod(s.dex) + s.classLevel(CharacterClass::Monk);
    const int before = r.total_damage;
    r.total_damage = std::max(0, before - reduction);
    Agent::Conditions cond = bm.getAgentConditions(reactor_idx);
    cond.reaction_used = true;
    bm.setAgentConditions(reactor_idx, cond);
    const char* label = s.classLevel(CharacterClass::Monk) >= 13 ? "Deflect Energy" : "Deflect Attacks";
    r.damage_breakdown.push_back({s.classLevel(CharacterClass::Monk) >= 13 ? "deflect energy" : "deflect attacks",
                                  r.total_damage - before});  // negative: reduction
    ctx_.rec_->addToRoll(r.rec_damage_roll, label, r.total_damage - before);   // E20
    log_("{}: {} reduces the attack by {} ({} -> {})", label,
         agentName(bm, reactor_idx), before - r.total_damage, before, r.total_damage);
    return true;
}

// Defensive Duelist (feat): on a non-crit MELEE hit, a wielder of a Finesse melee weapon may add its
// Proficiency Bonus to AC against the attack (reaction), flipping the hit to a miss when +PB clears the
// roll. Offered only when the +PB would actually flip the outcome and the reaction is free.
bool CombatEngine::canDefensiveDuelist(const BattleMap& bm, const Attack& action, const AttackResult& r) const
{
    if (!r.hit || r.critical) return false;
    const int tgt = action.target_idx;
    const auto& agents = bm.placedAgents();
    if (tgt < 0 || tgt >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(tgt)) return false;              // On Deck reserves take no reactions until deployed
    const Agent::Stats ts = bm.getAgentStats(tgt);
    if (!ts.hasFeat("Defensive Duelist")) return false;
    if (ts.hp_cur <= 0) return false;
    const Agent::Conditions tc = bm.getAgentConditions(tgt);
    if (!canTakeReaction(tc)) return false;
    // Adding PB to AC must actually flip the hit to a miss (else the reaction is wasted).
    if (r.total_roll >= r.target_ac + ts.prof_bonus) return false;
    // RAW: the triggering attack must be a MELEE attack, and the defender must wield a Finesse melee weapon.
    const int atk = action.attacker_idx;
    if (atk >= 0 && atk < static_cast<int>(agents.size())) {
        const auto aw = bm.getAgentWeapons(atk);
        if (action.weapon_idx >= 0 && action.weapon_idx < static_cast<int>(aw.size()) &&
            aw[static_cast<std::size_t>(action.weapon_idx)].type != WeaponType::Melee)
            return false;
    }
    const auto tw = bm.getAgentWeapons(tgt);
    for (const Weapon& w : tw)
        if (w.finesse && w.type == WeaponType::Melee) return true;
    return false;
}

bool CombatEngine::applyDefensiveDuelist(BattleMap& bm, int reactor_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (reactor_idx < 0 || reactor_idx >= static_cast<int>(agents.size())) return false;
    Agent::Conditions c = bm.getAgentConditions(reactor_idx);
    if (!canTakeReaction(c)) return false;
    c.reaction_used = true;
    bm.setAgentConditions(reactor_idx, c);
    log_("{} uses Defensive Duelist (+{} AC) — the attack misses!",
         agentName(bm, reactor_idx), bm.getAgentStats(reactor_idx).prof_bonus);
    return true;
}

bool CombatEngine::canCombatInspirationAC(const BattleMap& bm, const Attack& action, const AttackResult& r) const
{
    if (!r.hit || r.critical) return false;
    const int tgt = action.target_idx;
    const auto& agents = bm.placedAgents();
    if (tgt < 0 || tgt >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(tgt)) return false;              // On Deck reserves take no reactions until deployed
    const Agent::Stats ts = bm.getAgentStats(tgt);
    if (ts.bardic_inspiration_die <= 0) return false;  // must hold a Bardic Inspiration die
    if (ts.hp_cur <= 0) return false;
    const Agent::Conditions tc = bm.getAgentConditions(tgt);
    if (!canTakeReaction(tc)) return false;
    // Check if rolling the die + adding it to AC would flip the hit to a miss. The die value
    // is uncertain, so we optimistically check if the die's MAXIMUM could flip the hit.
    if (r.total_roll >= r.target_ac + ts.bardic_inspiration_die) return false;
    return true;
}

// Returns the rolled die value on success, or -1 on failure. Always spends the reaction + die.
int CombatEngine::applyCombatInspirationAC(BattleMap& bm, int reactor_idx) noexcept
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor_idx, -1, "Combat Inspiration");   // Step 5d
    if (RecRoll* rr = rec_roll.get()) rr->parent = ctx_.rec_->lastAttackRoll();
    const auto& agents = bm.placedAgents();
    if (reactor_idx < 0 || reactor_idx >= static_cast<int>(agents.size())) return -1;
    Agent::Stats ts = bm.getAgentStats(reactor_idx);
    int d = ts.bardic_inspiration_die;
    if (d <= 0) return -1;

    Agent::Conditions c = bm.getAgentConditions(reactor_idx);
    if (!canTakeReaction(c)) return -1;

    int rolled_value = roll(d);
    // Consume the die
    ts.bardic_inspiration_die = 0;
    bm.setAgentStats(reactor_idx, ts);

    // Mark the reaction as spent
    c.reaction_used = true;
    bm.setAgentConditions(reactor_idx, c);

    log_("{} uses Combat Inspiration d{}: rolled {} to AC (reaction spent)",
         agentName(bm, reactor_idx), d, rolled_value);
    return rolled_value;
}

// The defender's OnHit options against a just-resolved attack: Shield (negate) and/or Uncanny Dodge
// (halve). Both cost the one reaction, so the menu lists every legal one and the chosen reaction
// spends the reaction (foreclosing the others). Always appended with Skip when non-empty.
std::vector<ReactionOption> CombatEngine::defenderOnHitOptions(const BattleMap& bm, const Attack& action,
                                                               const AttackResult& r) const
{
    std::vector<ReactionOption> opts;
    if (shouldOfferDefenderShield(bm, action, r))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Cast Shield (+5 AC — the attack misses)", "Shield"});
    if (r.hit && r.total_damage > 0 && canUncannyDodge(bm, action.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Uncanny Dodge (halve the damage)", "UncannyDodge"});
    if (r.hit && r.total_damage > 0 && canSuperiorHunterDefense(bm, action.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Superior Hunter's Defense (resist the damage)", "SuperiorHuntersDefense"});
    if (r.hit && r.total_damage > 0 && canBeguilingDefenses(bm, action.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Beguiling Defenses (halve the damage, reflect psychic)", "BeguilingDefenses"});
    // Monk Deflect Attacks (L3+) / Deflect Energy (L13+): reduce B/P/S (any type at L13) by 1d10+DEX+level.
    if (r.hit && r.total_damage > 0 && canDeflectAttacks(bm, action.target_idx)) {
        const Agent::Stats ds = bm.getAgentStats(action.target_idx);
        if (ds.classLevel(CharacterClass::Monk) >= 13 || !r.physical_damage_types.empty())
            opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                ds.classLevel(CharacterClass::Monk) >= 13 ? "Deflect Energy (reduce the damage by 1d10 + DEX + level)"
                                    : "Deflect Attacks (reduce the damage by 1d10 + DEX + level)",
                "DeflectAttacks"});
    }
    if (canDefensiveDuelist(bm, action, r))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Defensive Duelist (+PB AC — the attack misses)", "DefensiveDuelist"});
    // Glorious Defense (Oath of Glory L15): self-protection case (the hit creature is the paladin).
    // The protect-an-ally (bystander) case is handled by the auto/RL scan maybeGloriousDefenseInline.
    if (canGloriousDefense(bm, action, r, action.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Glorious Defense (+CHA AC — the attack misses, then counter)", "GloriousDefense"});
    if (canCombatInspirationAC(bm, action, r))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Combat Inspiration (add die to AC — attack may miss)", "CombatInspirationAC"});
    // Battle Master Parry: only vs a melee weapon attack that dealt damage.
    if (r.hit && r.total_damage > 0 && canParry(bm, action.target_idx)) {
        const auto aw = bm.getAgentWeapons(action.attacker_idx);
        const bool melee = action.weapon_idx >= 0 && action.weapon_idx < static_cast<int>(aw.size()) &&
                           aw[static_cast<std::size_t>(action.weapon_idx)].type == WeaponType::Melee;
        if (melee)
            opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                          "Parry (reduce the damage by 1 die + DEX)", "Parry"});
    }
    // Goliath Stone's Endurance / Storm's Thunder and Hellish Rebuke (SP6): reactions to taking
    // the damage. Offered before it lands, like Parry; a creature that would drop still gets them.
    if (r.hit && r.total_damage > 0) {
        if (canStonesEndurance(bm, action.target_idx))
            opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                          "Stone's Endurance (reduce the damage by 1d12 + CON)", "StonesEndurance"});
        if (canStormsThunder(bm, action.target_idx, action.attacker_idx))
            opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                          "Storm's Thunder (1d8 Thunder to the attacker)", "StormsThunder"});
        if (canHellishRebuke(bm, action.target_idx, action.attacker_idx))
            opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                          "Hellish Rebuke (2d10 Fire, DEX save for half)", "HellishRebuke"});
        if (canAbsorbElements(bm, action.target_idx, r))
            opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                          "Absorb Elements (resist the elemental damage)", "AbsorbElements"});
    }
    if (!opts.empty())
        opts.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
    return opts;
}

bool CombatEngine::maybeDefenderOnHitInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the suspendable window via beginAttack in step 3b.
    if (!decider_) return false;
    auto opts = defenderOnHitOptions(bm, action, r);
    if (opts.size() <= 1) return false;                  // only Skip (or nothing) → no reaction

    ReactionCtx ctx;
    ctx.window      = ReactionWindow::OnHit;
    ctx.reactor_idx = action.target_idx;
    ctx.source_idx  = action.attacker_idx;
    ctx.options     = std::move(opts);

    const ReactionResponse resp = decider_->chooseReaction(ctx);
    if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return false;
    const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
    if (opt.kind != ReactionOption::Feature) return false;

    if (opt.feature == "Shield") {
        if (applyShield(bm, action.target_idx)) {
            r.hit = false;                  // DM ruling: a Shield-negated hit is a genuine miss.
            log_("{} casts Shield (+5 AC) — the attack misses!", agentName(bm, action.target_idx));
            return true;
        }
        return false;
    }
    if (opt.feature == "UncannyDodge")
        return applyUncannyDodge(bm, action.target_idx, r);
    if (opt.feature == "SuperiorHuntersDefense")
        return applySuperiorHunterDefense(bm, action.target_idx, r);
    if (opt.feature == "BeguilingDefenses")
        return applyBeguilingDefenses(bm, action.target_idx, action, r);
    if (opt.feature == "DeflectAttacks")
        return applyDeflectAttacks(bm, action.target_idx, r);
    if (opt.feature == "Parry")
        return applyParry(bm, action.target_idx, r);
    if (opt.feature == "StonesEndurance")
        return applyStonesEndurance(bm, action.target_idx, r);
    if (opt.feature == "StormsThunder")
        return applyStormsThunder(bm, action.target_idx, action.attacker_idx);
    if (opt.feature == "HellishRebuke")
        return applyHellishRebuke(bm, action.target_idx, action.attacker_idx);
    if (opt.feature == "AbsorbElements")
        return applyAbsorbElements(bm, action.target_idx, r);
    if (opt.feature == "DefensiveDuelist") {
        if (applyDefensiveDuelist(bm, action.target_idx)) {
            r.hit = false;                  // DM ruling: a Defensive-Duelist-negated hit is a genuine miss.
            return true;
        }
        return false;
    }
    if (opt.feature == "GloriousDefense")
        return applyGloriousDefense(bm, action.target_idx, action, r);
    if (opt.feature == "CombatInspirationAC") {
        int die_val = applyCombatInspirationAC(bm, action.target_idx);
        if (die_val >= 0) {
            if (r.total_roll < r.target_ac + die_val) {
                r.hit = false;              // DM ruling: a Combat-Inspiration-negated hit is a genuine miss.
                log_("{} Combat Inspiration +{} reduced the attack to a miss!", agentName(bm, action.target_idx), die_val);
            } else {
                log_("{} Combat Inspiration +{} didn't negate the hit (still hit)", agentName(bm, action.target_idx), die_val);
            }
            return true;
        }
        return false;
    }
    return false;
}

int CombatEngine::riposteWeaponIdx(const BattleMap& bm, int idx) const
{
    const auto weapons = bm.getAgentWeapons(idx);
    for (int i = 0; i < static_cast<int>(weapons.size()); ++i)
        if (weapons[static_cast<std::size_t>(i)].type == WeaponType::Melee) return i;
    return -1;
}

bool CombatEngine::canRiposte(const BattleMap& bm, int defender_idx, int attacker_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (defender_idx < 0 || defender_idx >= n || attacker_idx < 0 || attacker_idx >= n) return false;
    if (defender_idx == attacker_idx) return false;
    if (bm.isAgentOnDeck(defender_idx)) return false;     // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(defender_idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(defender_idx);
    if (s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Fighter) || s.fighter_subclass != BattleMasterPath) return false;
    const Resource* sd = s.getResource("Superiority Dice");
    if (!sd || sd->current <= 0) return false;
    if (riposteWeaponIdx(bm, defender_idx) < 0) return false;          // needs a melee weapon to strike back
    // The attacker must be within the defender's melee reach (1 cell = 5 ft; reach weapons deferred).
    const auto threats = threateningAgents(bm, defender_idx, 1);
    return std::find(threats.begin(), threats.end(), attacker_idx) != threats.end();
}

bool CombatEngine::maybeRiposteInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the deferred-flag prompt via riposte_available.
    if (!decider_) return false;
    if (r.hit) return false;
    const int defender = action.target_idx;       // the one who was missed → may riposte
    const int attacker = action.attacker_idx;
    Agent::Conditions dcond = bm.getAgentConditions(defender);
    if (!dcond.riposte_available) return false;    // set by applyAttackResult on an eligible melee miss
    const int widx = riposteWeaponIdx(bm, defender);
    if (widx < 0) { dcond.riposte_available = false; bm.setAgentConditions(defender, dcond); return false; }

    ReactionCtx ctx;
    ctx.window      = ReactionWindow::OnMiss;
    ctx.reactor_idx = defender;
    ctx.source_idx  = attacker;
    ctx.options.push_back(ReactionOption{ReactionOption::Feature, widx,
                                         "Riposte (reaction + 1 Superiority Die)", "Riposte"});
    ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});

    const ReactionResponse resp = decider_->chooseReaction(ctx);
    const bool accepted = resp.option >= 0 && resp.option < static_cast<int>(ctx.options.size()) &&
                          ctx.options[static_cast<std::size_t>(resp.option)].kind == ReactionOption::Feature &&
                          ctx.options[static_cast<std::size_t>(resp.option)].feature == "Riposte";
    if (!accepted) {
        dcond.riposte_available = false;           // declined: drop the stale flag (resets at turn start anyway)
        bm.setAgentConditions(defender, dcond);
        return false;
    }
    (void)applyRiposte(bm, defender, attacker, widx);
    return true;
}

// ── Sentinel feat — Guardian (OnAllyAttacked bystander reaction) ─────────────
// RAW 2024: when a creature within 5 ft of you makes an attack against a target other than you (and
// that target doesn't have the Sentinel feat), you may use your reaction to make a melee attack
// against the attacking creature. Fires on a hit OR a miss (it keys on the attack being made, not the
// outcome) and never alters the original attack — it's a pure counter-strike.
bool CombatEngine::canSentinelGuard(const BattleMap& bm, const Attack& action, int sentinel_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const int atk = action.attacker_idx;
    const int tgt = action.target_idx;
    if (sentinel_idx < 0 || sentinel_idx >= n || atk < 0 || atk >= n) return false;
    if (sentinel_idx == atk || sentinel_idx == tgt) return false;   // the attack must be against someone OTHER than the Sentinel
    if (bm.isAgentOnDeck(sentinel_idx)) return false;     // On Deck reserves take no reactions until deployed
    const Agent::Stats ss = bm.getAgentStats(sentinel_idx);
    if (!ss.has_sentinel || ss.hp_cur <= 0) return false;
    const Agent::Conditions sc = bm.getAgentConditions(sentinel_idx);
    if (!canTakeReaction(sc)) return false;
    if (tgt >= 0 && tgt < n && bm.getAgentStats(tgt).has_sentinel) return false;  // RAW: target must not have the feat
    if (riposteWeaponIdx(bm, sentinel_idx) < 0) return false;       // needs a melee weapon to strike back
    // The attacking creature must be within the Sentinel's 5 ft reach (1 cell; reach weapons deferred).
    const auto threats = threateningAgents(bm, sentinel_idx, 1);
    return std::find(threats.begin(), threats.end(), atk) != threats.end();
}

// ── Interception fighting style — eligibility for one bystander vs a hit on someone else ─────
bool CombatEngine::canIntercept(const BattleMap& bm, const Attack& action,
                                int interceptor_idx, int damage_taken) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const int atk = action.attacker_idx;
    const int tgt = action.target_idx;
    if (interceptor_idx < 0 || interceptor_idx >= n || atk < 0 || atk >= n || tgt < 0 || tgt >= n)
        return false;
    if (interceptor_idx == atk || interceptor_idx == tgt) return false;  // protect a creature OTHER than yourself
    if (bm.isAgentOnDeck(interceptor_idx)) return false;  // On Deck reserves take no reactions until deployed
    if (damage_taken <= 0) return false;

    const Agent::Stats is = bm.getAgentStats(interceptor_idx);
    if (!is.hasFeat("Interception") || is.hp_cur <= 0) return false;
    const Agent::Conditions ic = bm.getAgentConditions(interceptor_idx);
    if (!canTakeReaction(ic)) return false;

    // v1 heal-back model: cannot rescue a target already dropped to 0 by the hit (see known_limitations).
    if (bm.getAgentStats(tgt).hp_cur <= 0) return false;

    // Must be holding a Shield or a Simple/Martial weapon (≈ any real weapon with damage dice).
    bool armed = isHoldingShield(bm, interceptor_idx);
    if (!armed) {
        for (const Weapon& w : agents[static_cast<std::size_t>(interceptor_idx)].weapons)
            if (!w.physicalDamageRolls.empty() || !w.magicDamageRolls.empty()) { armed = true; break; }
    }
    if (!armed) return false;

    // "A creature you can see hits…": the interceptor must be able to perceive the attacker.
    if (!canSee(bm, interceptor_idx, atk)) return false;

    // Within 5 ft (1 cell) of the TARGET being hit. Footprint Chebyshev (mirrors threateningAgents).
    const PlacedAgent& tp = agents[static_cast<std::size_t>(tgt)];
    const PlacedAgent& ip = agents[static_cast<std::size_t>(interceptor_idx)];
    const int dc = std::max({tp.origin.col - ip.origin.col,
                             ip.origin.col - (tp.origin.col + tp.agent->getSize() - 1), 0});
    const int dr = std::max({tp.origin.row - ip.origin.row,
                             ip.origin.row - (tp.origin.row + tp.agent->getSize() - 1), 0});
    return std::max(dc, dr) <= 1;
}

bool CombatEngine::maybeSentinelGuardInline(BattleMap& bm, const Attack& action, AttackResult& /*r*/)
{
    // Auto/RL only: the GUI (no decider) gets the deferred-flag prompt via sentinel_guard_available.
    if (!decider_) return false;
    if (ctx_.resolving_sentinel_guard_) return false;          // a guard counter-attack doesn't provoke its own guard
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int sentinel = 0; sentinel < n; ++sentinel) {
        if (!canSentinelGuard(bm, action, sentinel)) continue;
        const int widx = riposteWeaponIdx(bm, sentinel);
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnAllyAttacked;
        ctx.reactor_idx = sentinel;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, widx,
                                             "Sentinel Guardian (melee attack vs the attacker)", "SentinelGuard"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "SentinelGuard") continue;
        (void)applySentinelGuard(bm, sentinel, action.attacker_idx, widx);
        return true;                                      // one guard per attack (reaction-economy bounds the chain)
    }
    return false;
}

// ── Paladin Oath of Vengeance — Soul of Vengeance (L15) ─────────────────────
// RAW 2024: immediately after a creature under the effect of your Vow of Enmity hits OR misses with
// an attack roll, you may use your Reaction to make a melee attack against that creature if it's in
// range. Keys on the attack being made (like Sentinel Guardian), not its outcome. The attacker (the
// sworn foe) may even be striking the paladin itself — the paladin still gets the counter.
bool CombatEngine::canSoulOfVengeance(const BattleMap& bm, const Attack& action, int pal_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const int atk = action.attacker_idx;
    if (pal_idx < 0 || pal_idx >= n || atk < 0 || atk >= n) return false;
    if (pal_idx == atk) return false;                     // a creature is never its own vow target
    if (bm.isAgentOnDeck(pal_idx)) return false;          // On Deck reserves take no reactions until deployed
    const Agent::Stats ps = bm.getAgentStats(pal_idx);
    if (ps.lacksClass(CharacterClass::Paladin) || ps.paladin_oath != OathOfVengeancePath ||
        ps.classLevel(CharacterClass::Paladin) < 15 || ps.hp_cur <= 0) return false;
    // The attacker must be this paladin's currently-sworn foe.
    if (ps.vow_of_enmity_turns <= 0 || ps.vow_of_enmity_target != atk) return false;
    const Agent::Conditions pc = bm.getAgentConditions(pal_idx);
    if (!canTakeReaction(pc)) return false;
    if (riposteWeaponIdx(bm, pal_idx) < 0) return false;  // needs a melee weapon to strike back
    // "if it's within range": the sworn foe must be within the paladin's 5 ft melee reach (1 cell).
    const auto threats = threateningAgents(bm, pal_idx, 1);
    return std::find(threats.begin(), threats.end(), atk) != threats.end();
}

bool CombatEngine::maybeSoulOfVengeanceInline(BattleMap& bm, const Attack& action, AttackResult& /*r*/)
{
    // Auto/RL only: the GUI (no decider) gets the deferred-flag prompt via soul_of_vengeance_available.
    if (!decider_) return false;
    if (ctx_.resolving_sentinel_guard_) return false;          // a reaction counter-strike doesn't provoke another
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int pal = 0; pal < n; ++pal) {
        if (!canSoulOfVengeance(bm, action, pal)) continue;
        const int widx = riposteWeaponIdx(bm, pal);
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnAllyAttacked;
        ctx.reactor_idx = pal;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, widx,
                                             "Soul of Vengeance (melee attack vs the sworn foe)", "SoulOfVengeance"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "SoulOfVengeance") continue;
        (void)applySoulOfVengeance(bm, pal, action.attacker_idx, widx);
        return true;                                      // one counter per attack (reaction economy bounds the chain)
    }
    return false;
}

bool CombatEngine::maybeInterceptionInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) scans via can_intercept + _offer_interception.
    if (!decider_) return false;
    if (!r.hit || r.total_damage <= 0) return false;
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int i = 0; i < n; ++i) {
        if (!canIntercept(bm, action, i, r.total_damage)) continue;
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnAllyAttacked;
        ctx.reactor_idx = i;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Interception (reduce the damage by 1d10 + PB)", "Interception"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "Interception") continue;
        (void)applyInterception(bm, i, action.target_idx, r.total_damage);
        return true;                                      // one interception per attack
    }
    return false;
}

// War Domain Guided Strike eligibility for one cleric vs a just-missed attack (shared by the GUI flag
// in applyAttackResult and the auto/RL OnMiss window). The attacker itself may guide its own miss
// (no reaction cost — Channel Divinity only); an ally cleric within 30 ft pays its reaction too.
bool CombatEngine::canGuidedStrike(const BattleMap& bm, const Attack& action, int cleric_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const int atk = action.attacker_idx;
    if (cleric_idx < 0 || cleric_idx >= n || atk < 0 || atk >= n) return false;
    if (bm.isAgentOnDeck(cleric_idx)) return false;       // On Deck reserves take no reactions until deployed
    const Agent::Stats cs = bm.getAgentStats(cleric_idx);
    if (cs.lacksClass(CharacterClass::Cleric) ||
        cs.cleric_subclass != WarDomain || cs.classLevel(CharacterClass::Cleric) < 3) return false;
    const Resource* cd = cs.getResource("Channel Divinity");
    if (!cd || cd->current <= 0) return false;
    if (cleric_idx == atk) return true;                       // self-guide: no reaction needed
    if (!canTakeReaction(bm.getAgentConditions(cleric_idx))) return false;
    const Cell co = agents[static_cast<std::size_t>(cleric_idx)].origin;
    const Cell ao = agents[static_cast<std::size_t>(atk)].origin;
    const double dx = co.col - ao.col, dy = co.row - ao.row;
    const double reach = (cs.classLevel(CharacterClass::Cleric) >= 6) ? 60.0 : 30.0;  // War God's Blessing extends Guided Strike's reach at L6
    return std::sqrt(dx * dx + dy * dy) * 5.0 <= reach;
}

bool CombatEngine::maybeGuidedStrikeInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the deferred-flag prompt via guided_strike_available.
    if (!decider_) return false;
    if (r.hit || r.fumble) return false;                      // only a non-fumble miss can be guided
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int cleric = 0; cleric < n; ++cleric) {
        if (!canGuidedStrike(bm, action, cleric)) continue;
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnMiss;
        ctx.reactor_idx = cleric;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Guided Strike (+10, 1 Channel Divinity)", "GuidedStrike"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "GuidedStrike") continue;
        applyGuidedStrike(bm, action, cleric, r);             // +10; may turn the miss into a hit
        return true;                                          // one guide per attack (the +10 is spent)
    }
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
//  OnD20Seen reactions (attack rolls only)
//  Nearby creatures may LOWER a just-rolled attack roll (Bend Luck penalty / Cutting Words /
//  Silvery Barbs reroll). v1 is lowering-only: the sole outcome change is hit → miss, so the apply
//  path mirrors Shield (set r.hit=false; no post-hoc damage roll). The invariant total_roll =
//  d20 + attack_mod is maintained, so a later Silvery Barbs reroll carries any earlier penalty.
// ─────────────────────────────────────────────────────────────────────────────

// Shared "within 60 ft + can see the roller (canSee: LoS + perception + not Blinded), reaction free,
// alive, not the roller" gate. Feature-specific requirements layer on top.
static bool d20ReactorBase(const CombatEngine& eng, const BattleMap& bm, int reactor, int roller)
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (reactor < 0 || reactor >= n || roller < 0 || roller >= n || reactor == roller) return false;
    if (bm.isAgentOnDeck(reactor)) return false;          // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond)) return false;
    if (bm.getAgentStats(reactor).hp_cur <= 0) return false;
    const PlacedAgent& rpa = agents[static_cast<std::size_t>(reactor)];
    const PlacedAgent& opa = agents[static_cast<std::size_t>(roller)];
    if (footprintDistance(rpa.origin, rpa.agent->getSize(),
                          opa.origin, opa.agent->getSize()) * 5 > 60) return false;
    return eng.canSee(bm, reactor, roller);
}

bool CombatEngine::canBendLuck(const BattleMap& bm, int reactor, int roller) const
{
    if (!d20ReactorBase(*this, bm, reactor, roller)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Sorcerer) ||
        s.sorcerer_subclass != SorcererSubclass::WildMagicPath || s.classLevel(CharacterClass::Sorcerer) < 6) return false;
    const Resource* sp = s.getResource("Sorcery Points");
    return sp && sp->current >= 1;
}

bool CombatEngine::canCuttingWords(const BattleMap& bm, int reactor, int roller) const
{
    if (!d20ReactorBase(*this, bm, reactor, roller)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Bard) ||
        s.bard_subclass != BardCollege::LorePath || s.classLevel(CharacterClass::Bard) < 3) return false;
    const Resource* bi = s.getResource("Bardic Inspiration");
    return bi && bi->current >= 1;
}

bool CombatEngine::canSilveryBarbs(const BattleMap& bm, int reactor, int roller) const
{
    if (!d20ReactorBase(*this, bm, reactor, roller)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    bool has_slot = false;                                  // Silvery Barbs is a 1st-level spell
    for (int i = 0; i < 9; ++i)
        if (s.spell_slots_remaining[static_cast<std::size_t>(i)] > 0) { has_slot = true; break; }
    if (!has_slot) return false;
    for (const auto& sp : bm.getAgentSpells(reactor))
        if (sp.name == "Silvery Barbs") return true;
    return false;
}

// Light Domain Cleric (L3+) Warding Flare: impose Disadvantage on an attack roll by a creature within
// 30 ft it can see. Reuses d20ReactorBase (60 ft + can see + reaction free + alive) then tightens to 30 ft.
// Team-gated: only fires to protect the reactor itself or one of its allies (the attack's target must
// be on the reactor's team); it never aids an enemy of the reactor.
bool CombatEngine::canWardingFlare(const BattleMap& bm, int reactor, int roller, int target) const
{
    if (!d20ReactorBase(*this, bm, reactor, roller)) return false;
    if (target != reactor && !areAllies(bm, reactor, target)) return false;  // only shield the reactor's team
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Cleric) ||
        s.cleric_subclass != LightDomain || s.classLevel(CharacterClass::Cleric) < 3) return false;
    const auto& agents = bm.placedAgents();
    const PlacedAgent& rpa = agents[static_cast<std::size_t>(reactor)];
    const PlacedAgent& opa = agents[static_cast<std::size_t>(roller)];
    if (footprintDistance(rpa.origin, rpa.agent->getSize(),
                          opa.origin, opa.agent->getSize()) * 5 > 30) return false;  // 30 ft (not 60)
    const Resource* wf = s.getResource("Warding Flare");
    return wf && wf->current >= 1;
}

// Clockwork Soul Sorcerer (L3+) Restore Balance: cancel advantage/disadvantage on a d20 Test by a
// creature within 60 ft it can see. PB uses / long rest, no Sorcery Point cost. In this attack-roll
// window it is offered only when the roll was made AT ADVANTAGE (and not also disadvantage): reverting
// r.d20 to r.d20_primary then lowers max(d1,d2) → d1, fitting the lowering-only window (it can flip a
// hit to a miss but never a miss to a hit). Reuses d20ReactorBase (60 ft + can see + reaction free + alive).
bool CombatEngine::canRestoreBalance(const BattleMap& bm, int reactor, int roller, const AttackResult& r) const
{
    if (!r.advantage || r.disadvantage) return false;     // only an advantaged roll is a lowering revert
    if (!d20ReactorBase(*this, bm, reactor, roller)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Sorcerer) ||
        s.sorcerer_subclass != SorcererSubclass::ClockworkPath || s.classLevel(CharacterClass::Sorcerer) < 3) return false;
    const Resource* rb = s.getResource("Restore Balance");
    return rb && rb->current >= 1;
}

// "Auto-use-when-grappling" intent: for attacker `atk`, return the {weapon_slot, victim_idx} of a
// weapon flagged auto_use_when_grappling (a Vampire's Bite) fired at a creature `atk` is currently
// Grappling (or has Charmed — a willing victim), or a non-ally Grappled by any other creature — or
// {-1,-1} if there is no such weapon or no legal victim. A legal victim must be grappled or Charmed, alive, not tombstoned, and within the weapon's reach. This governs
// INITIATION only (prompting/automation); resolution stays with forceAutoHit / save_for_damage.
std::pair<int,int> CombatEngine::pendingAutoGrappleStrike(const BattleMap& bm, int atk) const
{
    auto agents = bm.placedAgents();
    if (atk < 0 || atk >= static_cast<int>(agents.size())) return {-1, -1};
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(atk)];
    if (!atk_pt.agent || atk_pt.removed_from_play) return {-1, -1};
    if (atk_pt.agent->getStats().hp_cur <= 0) return {-1, -1};

    for (int slot = 0; slot < static_cast<int>(atk_pt.weapons.size()); ++slot) {
        const Weapon& w = atk_pt.weapons[static_cast<std::size_t>(slot)];
        if (!w.auto_use_when_grappling) continue;

        // Find a creature this attacker is currently grappling.
        for (int v = 0; v < static_cast<int>(agents.size()); ++v) {
            if (v == atk) continue;
            const PlacedAgent& vp = agents[static_cast<std::size_t>(v)];
            if (!vp.agent || vp.removed_from_play) continue;
            const Agent::Conditions& vc = vp.agent->getConditions();
            // Held by this attacker, or by anyone else as long as the victim is not its ally.
            const bool held    = vc.grappled &&
                                 (vc.grappler_idx == atk || !areAllies(bm, atk, v));
            const bool charmed = vc.charmed && vc.charmed_by == atk;   // a willing victim
            if (!held && !charmed) continue;
            if (vp.agent->getStats().hp_cur <= 0) continue;         // not a legal target if downed
            if (!canAttack(w, bm, atk_pt.origin, atk_pt.agent->getSize(),
                           vp.origin, vp.agent->getSize()))
                continue;                                            // out of reach / no LoS
            return {slot, v};
        }
    }
    return {-1, -1};
}

// Force an auto-hit (e.g. a vampire's Bite vs a creature it has Grappled) after the roll: a missed
// roll is promoted to a hit. The roll itself stands (a natural 20 still crits; a nat 1 that was
// going to fumble is rescued), and this runs BEFORE the OnD20Seen/Shield windows so a defender can
// still react. No-op when s.auto_hit is false or the attack already hit.
void CombatEngine::forceAutoHit(BattleMap& bm, InFlightAttack& s)
{
    if (!s.auto_hit) return;                 // gate (target Grappled by this attacker) computed in Phase A
    const Weapon& w = s.w;

    // Save-delivered bite (e.g. a Vampire's Bite): the Grappled target makes a saving throw INSTEAD of the
    // attacker rolling to hit. DC = 8 + attacker PB + attacker's save-ability modifier (CON ⇒ DC 14 for a
    // CR-5 Vampire Spawn). On a FAILURE the bite lands (full damage + on-hit riders); on a SUCCESS it deals
    // nothing. This replaces the attack-roll outcome entirely.
    if (w.save_for_damage) {
        auto ability_name = [](SaveAbility_t ab) -> std::string {
            switch (ab) { case SaveStr: return "STR"; case SaveDex: return "DEX"; case SaveCon: return "CON";
                          case SaveInt: return "INT"; case SaveWis: return "WIS"; default: return "CHA"; }
        };
        Agent::Stats atk_stats = bm.getAgentStats(s.action.attacker_idx);
        const int  dc    = rules::spellSaveDcFromAbility(atk_stats, w.save_for_damage_ability);
        RecRollScope rec_fs(*ctx_.rec_, "save", s.action.target_idx, s.action.attacker_idx, w.name);   // Step 5d
        rec_fs.ability(rules::saveAbbrev(w.save_for_damage_ability));
        int        total = roll(20) + saveModFor(bm, s.action.target_idx, w.save_for_damage_ability);
        total = applyIndomitableMight(bm, s.action.target_idx, w.save_for_damage_ability, total);
        rec_fs.d20(total, dc, total >= dc ? "success" : "fail");
        if (total >= dc) {                   // saved → the bite has no effect
            s.r.hit = false; s.r.critical = false; s.r.fumble = false; s.r.total_damage = 0;
            log_("{} succeeds on its {} save (DC {}, rolled {}) vs {}'s {} — no effect",
                 agentName(bm, s.action.target_idx), ability_name(w.save_for_damage_ability), dc, total,
                 agentName(bm, s.action.attacker_idx), w.name);
            return;
        }
        // Failed save → the bite lands. resolveAttack only rolled damage on a natural hit, so roll it now
        // if the underlying attack roll had missed.
        if (!s.r.hit) {
            Agent::Stats tgt_stats = bm.getAgentStats(s.action.target_idx);
            rollDamage(w, atk_stats, tgt_stats, s.r, s.action.no_ability_damage, &bm, s.action.target_idx);
            if (ctx_.rec_->on()) s.r.rec_damage_roll = ctx_.rec_->lastClosedRoll();   // E20
        }
        s.r.hit = true; s.r.fumble = false;
        log_("{} fails its {} save (DC {}, rolled {}) vs {}'s {} — bitten",
             agentName(bm, s.action.target_idx), ability_name(w.save_for_damage_ability), dc, total,
             agentName(bm, s.action.attacker_idx), w.name);
        return;
    }

    // Plain auto-hit (no save): a missed roll is promoted to a hit. Because resolveAttack skips the damage
    // roll on a miss, roll it here so the promoted hit actually deals damage (otherwise the auto-hit landed
    // for zero).
    if (s.r.hit) return;
    if (s.r.total_damage <= 0) {
        Agent::Stats atk_stats = bm.getAgentStats(s.action.attacker_idx);
        Agent::Stats tgt_stats = bm.getAgentStats(s.action.target_idx);
        rollDamage(w, atk_stats, tgt_stats, s.r, s.action.no_ability_damage, &bm, s.action.target_idx);
        if (ctx_.rec_->on()) s.r.rec_damage_roll = ctx_.rec_->lastClosedRoll();   // E20
    }
    s.r.hit    = true;
    s.r.fumble = false;
    log_("{} automatically hits the Grappled {} ({})",
         agentName(bm, s.action.attacker_idx), agentName(bm, s.action.target_idx), w.name);
}

// Paladin Oath of Glory L20 Living Legend — Unerring Strike: once on each of your turns, when you make
// a weapon attack roll and miss, cause that attack to hit instead. Auto-fires on the first miss of the
// turn while Living Legend is active (strictly beneficial; the "save it for later" choice is not modeled
// — see known_limitations). Runs right after the roll so the promoted hit still opens the defender's
// OnHit window (Shield, etc.). Mirrors forceAutoHit's damage-roll-on-promotion.
void CombatEngine::maybeUnerringStrike(BattleMap& bm, InFlightAttack& s)
{
    if (s.r.hit || !s.r.valid) return;                   // only a resolved miss can be promoted
    const Agent::Stats as = bm.getAgentStats(s.action.attacker_idx);
    if (as.lacksClass(CharacterClass::Paladin) || as.paladin_oath != OathOfGloryPath ||
        as.classLevel(CharacterClass::Paladin) < 20 || as.living_legend_turns <= 0) return;
    if (bm.getAgentConditions(s.action.attacker_idx).unerring_strike_used) return;  // once per turn
    // Record intent; the once-per-turn flag is committed as the LAST attacker-conditions write in
    // applyAttackResult (setting it here would be clobbered by that finalize's updated_atk_cond write).
    s.unerring_fired = true;
    // resolveAttack skips the damage roll on a miss, so roll it now for the promoted hit.
    if (s.r.total_damage <= 0) {
        Agent::Stats atk_stats = bm.getAgentStats(s.action.attacker_idx);
        Agent::Stats tgt_stats = bm.getAgentStats(s.action.target_idx);
        rollDamage(s.w, atk_stats, tgt_stats, s.r, s.action.no_ability_damage, &bm, s.action.target_idx);
        if (ctx_.rec_->on()) s.r.rec_damage_roll = ctx_.rec_->lastClosedRoll();   // E20
    }
    s.r.hit    = true;
    s.r.fumble = false;
    log_("{} refuses to miss (Unerring Strike): the attack hits instead", agentName(bm, s.action.attacker_idx));
}

// Boon of Combat Prowess — Peerless Aim (SRD 5.2 p.88): immediately after a missed attack roll, turn
// that miss into a hit, once until the start of your next turn. NPCs auto-fire on their first missed
// weapon attack of the turn (mirrors maybeUnerringStrike's damage-roll-on-promotion). PCs are offered
// the choice instead — applyAttackResult flags peerless_aim_available and the GUI calls applyPeerlessAim.
void CombatEngine::maybePeerlessAim(BattleMap& bm, InFlightAttack& s)
{
    if (s.r.hit || !s.r.valid) return;                   // only a resolved miss can be promoted
    const Agent::Stats as = bm.getAgentStats(s.action.attacker_idx);
    if (!as.is_npc) return;                              // PCs choose via the deferred peerless_aim_available prompt
    if (!canPeerlessAim(bm, s.action.attacker_idx)) return;
    // Record intent; peerless_aim_used is committed as a late attacker-conditions write in
    // applyAttackResult (setting it here would be clobbered by that finalize's updated_atk_cond write).
    s.peerless_fired = true;
    // resolveAttack skips the damage roll on a miss, so roll it now for the promoted hit.
    if (s.r.total_damage <= 0) {
        Agent::Stats atk_stats = bm.getAgentStats(s.action.attacker_idx);
        Agent::Stats tgt_stats = bm.getAgentStats(s.action.target_idx);
        rollDamage(s.w, atk_stats, tgt_stats, s.r, s.action.no_ability_damage, &bm, s.action.target_idx);
        if (ctx_.rec_->on()) s.r.rec_damage_roll = ctx_.rec_->lastClosedRoll();   // E20
    }
    s.r.hit    = true;
    s.r.fumble = false;
    log_("{} takes Peerless Aim: the miss becomes a hit instead", agentName(bm, s.action.attacker_idx));
}

void CombatEngine::reevaluateAttackHit(AttackResult& r) const noexcept
{
    r.fumble = (r.d20 == 1);
    if      (r.d20 == 20) { r.critical = true;  r.hit = true;  }   // nat 20 always hits/crits
    else if (r.d20 == 1)  { r.critical = false; r.hit = false; }   // nat 1 always misses
    else                  { r.critical = false; r.hit = (r.total_roll >= r.target_ac); }
}

bool CombatEngine::applyBendLuckToAttack(BattleMap& bm, int reactor, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, -1, "Bend Luck");   // Step 5d
    if (RecRoll* rr = rec_roll.get()) rr->parent = ctx_.rec_->lastAttackRoll();
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Sorcerer) ||
        s.sorcerer_subclass != SorcererSubclass::WildMagicPath || s.classLevel(CharacterClass::Sorcerer) < 6) return false;
    Resource* sp = s.getResource("Sorcery Points");
    if (!sp || sp->current < 1) return false;

    sp->current -= 1;
    cond.reaction_used = true;
    const int v = roll(4);                                 // 1d4 PENALTY (lowering-only v1)
    r.attack_mod -= v;                                     // keep total_roll = d20 + attack_mod
    r.total_roll  = r.d20 + r.attack_mod;
    reevaluateAttackHit(r);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses Bend Luck: -{} (now {} vs AC {}) → {}", agentName(bm, reactor), v,
         r.total_roll, r.target_ac, r.hit ? "still hits" : "the attack MISSES");
    return true;
}

bool CombatEngine::applyCuttingWordsToAttack(BattleMap& bm, int reactor, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, -1, "Cutting Words");   // Step 5d
    if (RecRoll* rr = rec_roll.get()) rr->parent = ctx_.rec_->lastAttackRoll();
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Bard) ||
        s.bard_subclass != BardCollege::LorePath || s.classLevel(CharacterClass::Bard) < 3) return false;
    Resource* bi = s.getResource("Bardic Inspiration");
    if (!bi || bi->current < 1) return false;

    bi->current -= 1;
    cond.reaction_used = true;
    const int v = roll(s.bardic_inspiration_die_size);     // subtract the Bardic Inspiration die
    r.attack_mod -= v;
    r.total_roll  = r.d20 + r.attack_mod;
    reevaluateAttackHit(r);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses Cutting Words: -{} (now {} vs AC {}) → {}", agentName(bm, reactor), v,
         r.total_roll, r.target_ac, r.hit ? "still hits" : "the attack MISSES");
    return true;
}

bool CombatEngine::applySilveryBarbsToAttack(BattleMap& bm, int reactor, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, -1, "Silvery Barbs");   // Step 5d (the attacker's reroll)
    if (RecRoll* rr = rec_roll.get()) rr->parent = ctx_.rec_->lastAttackRoll();
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    int slot = -1;                                         // spend the lowest available L1+ slot
    for (int i = 0; i < 9; ++i)
        if (s.spell_slots_remaining[static_cast<std::size_t>(i)] > 0) { slot = i; break; }
    if (slot < 0) return false;
    bool knows = false;
    for (const auto& sp : bm.getAgentSpells(reactor))
        if (sp.name == "Silvery Barbs") { knows = true; break; }
    if (!knows) return false;

    s.spell_slots_remaining[static_cast<std::size_t>(slot)] -= 1;
    cond.reaction_used = true;
    const int old_d20 = r.d20;
    r.d20        = roll(20);                               // force a reroll; attacker uses the new die
    r.total_roll = r.d20 + r.attack_mod;                   // carries any earlier penalty (invariant)
    reevaluateAttackHit(r);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} casts Silvery Barbs: rerolls the d20 {}→{} (now {} vs AC {}) → {}", agentName(bm, reactor),
         old_d20, r.d20, r.total_roll, r.target_ac, r.hit ? "still hits" : "the attack MISSES");
    return true;
}

bool CombatEngine::applyWardingFlareToAttack(BattleMap& bm, int reactor, int target, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, target, "Warding Flare");   // Step 5d
    if (RecRoll* rr = rec_roll.get()) rr->parent = ctx_.rec_->lastAttackRoll();
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Cleric) ||
        s.cleric_subclass != LightDomain || s.classLevel(CharacterClass::Cleric) < 3) return false;
    Resource* wf = s.getResource("Warding Flare");
    if (!wf || wf->current < 1) return false;

    wf->current -= 1;
    cond.reaction_used = true;
    // Disadvantage stacks with what the roll already had: plain → roll a second d20 and take the lower;
    // Advantage → the two cancel, so the roll is a straight one (revert to the first die, as Restore
    // Balance does); already at Disadvantage (or adv+dis) → no change to the roll.
    const int old_d20 = r.d20;
    std::string how;
    if (r.disadvantage) {
        how = std::format("roll already at Disadvantage, d20 stays {}", old_d20);
    } else if (r.advantage) {
        r.d20 = r.d20_primary;
        how = std::format("cancels Advantage, d20 {}→{}", old_d20, r.d20);
    } else {
        const int rr = roll(20);
        r.d20 = std::min(old_d20, rr);
        how = std::format("Disadvantage, d20 {}/{}→{}", old_d20, rr, r.d20);
    }
    r.disadvantage = true;
    r.total_roll = r.d20 + r.attack_mod;                   // carries any earlier penalty (invariant)
    reevaluateAttackHit(r);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses Warding Flare: {} (now {} vs AC {}) → {}", agentName(bm, reactor),
         how, r.total_roll, r.target_ac, r.hit ? "still hits" : "the attack MISSES");

    // Improved Warding Flare (Light Domain L6+): whenever you use Warding Flare, the target of the
    // triggering attack gains 2d6 + WIS-mod temporary HP — granted regardless of the reroll's outcome.
    if (s.classLevel(CharacterClass::Cleric) >= 6 &&
        target >= 0 && target < static_cast<int>(agents.size())) {
        const int thp = std::max(0, roll(6) + roll(6) + dndMod(s.wis));
        Agent::Stats ts = bm.getAgentStats(target);
        grantTempHp(ts, thp);                              // max() semantics: temp HP doesn't stack
        bm.setAgentStats(target, ts);
        log_("{} grants {} {} temporary HP (Improved Warding Flare)",
             agentName(bm, reactor), agentName(bm, target), thp);
    }
    return true;
}

// Clockwork Restore Balance: cancel the advantage on this attack roll by reverting the kept die to the
// first (primary) die — max(d1,d2) → d1, a lowering that can flip the hit to a miss. Spends one Restore
// Balance use + the reactor's reaction (no Sorcery Point). Mirrors the other lowering applies: rebuild
// total_roll from d20 + attack_mod (invariant) and reevaluate. r.advantage is cleared to reflect the cancel.
bool CombatEngine::applyRestoreBalanceToAttack(BattleMap& bm, int reactor, AttackResult& r)
{
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Sorcerer) ||
        s.sorcerer_subclass != SorcererSubclass::ClockworkPath || s.classLevel(CharacterClass::Sorcerer) < 3) return false;
    Resource* rb = s.getResource("Restore Balance");
    if (!rb || rb->current < 1) return false;

    rb->current -= 1;
    cond.reaction_used = true;
    const int old_d20 = r.d20;
    r.d20         = r.d20_primary;                         // cancel advantage → keep the first die
    r.advantage   = false;
    r.total_roll  = r.d20 + r.attack_mod;                  // carries any earlier penalty (invariant)
    reevaluateAttackHit(r);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses Restore Balance: cancels Advantage, d20 {}→{} (now {} vs AC {}) → {}", agentName(bm, reactor),
         old_d20, r.d20, r.total_roll, r.target_ac, r.hit ? "still hits" : "the attack MISSES");
    return true;
}

// Restore Balance — OnMiss (raising) direction. The roller attacked AT DISADVANTAGE and missed; a
// Clockwork ally cancels the Disadvantage by reverting the kept die to the first (primary) die. Only
// eligible when r.d20_primary > r.d20 (the first die was the higher one disadvantage threw away), so it
// can flip a miss → hit but is never a no-op. Reuses d20ReactorBase (60 ft + can see + reaction free) and
// team-gates: the reactor only helps itself's allies (the roller must be an ally of the reactor).
bool CombatEngine::canRestoreBalanceMiss(const BattleMap& bm, int reactor, int roller,
                                         const AttackResult& r) const
{
    if (!r.disadvantage || r.advantage) return false;     // only a disadvantaged roll is a raising revert
    if (r.hit) return false;                              // only a miss can be raised to a hit
    if (r.d20_primary <= r.d20) return false;             // reverting wouldn't change anything
    if (!d20ReactorBase(*this, bm, reactor, roller)) return false;
    if (!areAllies(bm, reactor, roller)) return false;    // cancel Disadvantage only to help your team
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Sorcerer) ||
        s.sorcerer_subclass != SorcererSubclass::ClockworkPath || s.classLevel(CharacterClass::Sorcerer) < 3) return false;
    const Resource* rb = s.getResource("Restore Balance");
    return rb && rb->current >= 1;
}

bool CombatEngine::applyRestoreBalanceMissToAttack(BattleMap& bm, const Attack& action, int reactor, AttackResult& r)
{
    auto agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (reactor < 0 || reactor >= n) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Sorcerer) ||
        s.sorcerer_subclass != SorcererSubclass::ClockworkPath || s.classLevel(CharacterClass::Sorcerer) < 3) return false;
    if (!r.disadvantage) return false;                    // safety: only cancels Disadvantage
    Resource* rb = s.getResource("Restore Balance");
    if (!rb || rb->current < 1) return false;

    rb->current -= 1;
    cond.reaction_used = true;
    const int old_d20 = r.d20;
    const bool was_hit = r.hit;
    r.d20         = r.d20_primary;                        // cancel disadvantage → keep the first die (raise)
    r.disadvantage = false;
    r.total_roll  = r.d20 + r.attack_mod;                 // carries any earlier modifier (invariant)
    reevaluateAttackHit(r);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses Restore Balance: cancels Disadvantage, d20 {}→{} (now {} vs AC {}) → {}", agentName(bm, reactor),
         old_d20, r.d20, r.total_roll, r.target_ac, r.hit ? "the attack HITS" : "still misses");

    // If the cancel turned the miss into a hit, roll + apply weapon damage (mirrors applyGuidedStrike).
    const int atk = action.attacker_idx, tgt = action.target_idx;
    if (!was_hit && r.hit && atk >= 0 && atk < n && tgt >= 0 && tgt < n) {
        Agent::Stats atk_stats = bm.getAgentStats(atk);
        Agent::Stats tgt_stats = bm.getAgentStats(tgt);
        auto weapons = bm.getAgentWeapons(atk);
        const int wi_gs = std::clamp(action.weapon_idx, 0, static_cast<int>(weapons.size()) - 1);
        const Weapon& w = weapons[static_cast<std::size_t>(wi_gs)];
        rollDamage(w, atk_stats, tgt_stats, r);           // the miss was not a crit → normal damage
        r.hp_before = tgt_stats.hp_cur;
        const int dmg = r.total_damage;
        const int overflow = std::max(0, dmg - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - dmg);
        tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after = tgt_stats.hp_cur;
        r.target_down = (tgt_stats.hp_cur <= 0);
        bm.setAgentStats(tgt, tgt_stats);
        log_("Restore Balance turns a miss into a hit: {} damage to {}", dmg, agentName(bm, tgt));
        if (dmg > 0) {
            checkConcentrationOnDamage(bm, tgt, dmg);
            processDamageTaken(bm, tgt, dmg, magicTypeMask(r.magic_damage_dealt));
        }
    }
    return true;
}

bool CombatEngine::maybeRestoreBalanceMissInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the deferred-flag prompt via restore_balance_miss_available.
    if (!decider_) return false;
    if (r.hit) return false;                              // only a miss can be raised
    const int roller = action.attacker_idx;
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int i = 0; i < n; ++i) {
        if (!canRestoreBalanceMiss(bm, i, roller, r)) continue;
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnMiss;
        ctx.reactor_idx = i;
        ctx.source_idx  = roller;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Restore Balance (cancel Disadvantage)", "RestoreBalanceMiss"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "RestoreBalanceMiss") continue;
        if (applyRestoreBalanceMissToAttack(bm, action, i, r)) return true;  // one cancel per attack
    }
    return false;
}

// Which creatures may lower this attack roll, in index order. Only on a hit (a miss/fumble can't be
// lowered further). Additive reactions (Bend Luck/Cutting Words) can't change a natural 20, so they
// only count off a nat-20; Silvery Barbs' reroll can change anything (including a crit).
std::vector<int> CombatEngine::d20SeenReactors(const BattleMap& bm, const Attack& action,
                                               const AttackResult& r) const
{
    std::vector<int> out;
    if (!r.hit) return out;                                // nothing to lower
    const int roller = action.attacker_idx;
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int i = 0; i < n; ++i) {
        if (i == roller) continue;
        const bool additive = (r.d20 != 20) && (canBendLuck(bm, i, roller) || canCuttingWords(bm, i, roller));
        const bool reroll   = canSilveryBarbs(bm, i, roller) || canWardingFlare(bm, i, roller, action.target_idx)
                            || canRestoreBalance(bm, i, roller, r);   // canceling advantage can drop a nat-20
        if (additive || reroll) out.push_back(i);
    }
    return out;
}

std::vector<ReactionOption> CombatEngine::d20SeenOptions(const BattleMap& bm, int reactor,
                                                         const Attack& action, const AttackResult& r) const
{
    std::vector<ReactionOption> opts;
    const int roller = action.attacker_idx;
    if (r.d20 != 20 && canBendLuck(bm, reactor, roller))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1, "Bend Luck (-1d4, 1 Sorcery Point)", "BendLuck"});
    if (r.d20 != 20 && canCuttingWords(bm, reactor, roller))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1, "Cutting Words (-1 Bardic die)", "CuttingWords"});
    if (canSilveryBarbs(bm, reactor, roller))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1, "Silvery Barbs (force a reroll)", "SilveryBarbs"});
    if (canWardingFlare(bm, reactor, roller, action.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1, "Warding Flare (impose Disadvantage)", "WardingFlare"});
    if (canRestoreBalance(bm, reactor, roller, r))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1, "Restore Balance (cancel Advantage)", "RestoreBalance"});
    if (!opts.empty())
        opts.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
    return opts;
}

void CombatEngine::applyD20SeenReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp)
{
    if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return;  // skip/invalid
    const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
    if (opt.kind != ReactionOption::Feature) return;
    AttackResult& r = rx_.attack().r;
    if      (opt.feature == "BendLuck")     applyBendLuckToAttack(bm, ctx.reactor_idx, r);
    else if (opt.feature == "CuttingWords") applyCuttingWordsToAttack(bm, ctx.reactor_idx, r);
    else if (opt.feature == "SilveryBarbs") applySilveryBarbsToAttack(bm, ctx.reactor_idx, r);
    else if (opt.feature == "WardingFlare") applyWardingFlareToAttack(bm, ctx.reactor_idx, rx_.attack().action.target_idx, r);
    else if (opt.feature == "RestoreBalance") applyRestoreBalanceToAttack(bm, ctx.reactor_idx, r);
}

bool CombatEngine::maybeD20SeenInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the suspendable window via advanceAttack.
    if (!decider_) return false;
    bool changed = false;
    for (int reactor : d20SeenReactors(bm, action, r)) {
        if (!r.hit) break;                                 // already lowered to a miss → stop
        auto opts = d20SeenOptions(bm, reactor, action, r);
        if (opts.size() <= 1) continue;                    // only Skip (reactor no longer qualifies)
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnD20Seen;
        ctx.reactor_idx = reactor;
        ctx.source_idx  = action.attacker_idx;
        ctx.options     = opts;
        ctx.d20_value   = r.total_roll;
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(opts.size())) continue;
        const ReactionOption& o = opts[static_cast<std::size_t>(resp.option)];
        if (o.kind != ReactionOption::Feature) continue;
        if      (o.feature == "BendLuck")     changed |= applyBendLuckToAttack(bm, reactor, r);
        else if (o.feature == "CuttingWords") changed |= applyCuttingWordsToAttack(bm, reactor, r);
        else if (o.feature == "SilveryBarbs") changed |= applySilveryBarbsToAttack(bm, reactor, r);
        else if (o.feature == "WardingFlare") changed |= applyWardingFlareToAttack(bm, reactor, action.target_idx, r);
        else if (o.feature == "RestoreBalance") changed |= applyRestoreBalanceToAttack(bm, reactor, r);
    }
    return changed;
}

// Apply the chosen OnHit defender reaction to the in-flight attack: Shield (negate) or Uncanny Dodge
// (halve damage). Mirrors applyCastReaction: on accept, spend the resource+reaction and mutate
// in_flight_attack_.r so advanceAttack's applyAttackResult sees the result. A Shield negation rolls no
// damage / fires no concentration save (per DM ruling a genuine miss, so the attacker's miss-branch
// features still fire later); Uncanny Dodge leaves the hit but reduces the damage applied.
void CombatEngine::applyAttackReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp)
{
    const auto rec_seg = recReactionSegment(ctx, resp);   // the encounter record (Step 5d)
    if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return;  // skip/invalid
    const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
    if (opt.kind != ReactionOption::Feature) return;
    if (opt.feature == "Shield") {
        if (applyShield(bm, ctx.reactor_idx)) {
            rx_.attack().r.hit = false;
            log_("{} casts Shield (+5 AC) — the attack misses!", agentName(bm, ctx.reactor_idx));
        }
    } else if (opt.feature == "UncannyDodge") {
        applyUncannyDodge(bm, ctx.reactor_idx, rx_.attack().r);
    } else if (opt.feature == "SuperiorHuntersDefense") {
        applySuperiorHunterDefense(bm, ctx.reactor_idx, rx_.attack().r);
    } else if (opt.feature == "BeguilingDefenses") {
        applyBeguilingDefenses(bm, ctx.reactor_idx, rx_.attack().action, rx_.attack().r);
    } else if (opt.feature == "DeflectAttacks") {
        applyDeflectAttacks(bm, ctx.reactor_idx, rx_.attack().r);
    } else if (opt.feature == "Parry") {
        applyParry(bm, ctx.reactor_idx, rx_.attack().r);
    } else if (opt.feature == "StonesEndurance") {
        applyStonesEndurance(bm, ctx.reactor_idx, rx_.attack().r);
    } else if (opt.feature == "StormsThunder") {
        applyStormsThunder(bm, ctx.reactor_idx, rx_.attack().action.attacker_idx);
    } else if (opt.feature == "HellishRebuke") {
        applyHellishRebuke(bm, ctx.reactor_idx, rx_.attack().action.attacker_idx);
    } else if (opt.feature == "AbsorbElements") {
        applyAbsorbElements(bm, ctx.reactor_idx, rx_.attack().r);
    } else if (opt.feature == "DefensiveDuelist") {
        if (applyDefensiveDuelist(bm, ctx.reactor_idx))
            rx_.attack().r.hit = false;
    } else if (opt.feature == "GloriousDefense") {
        applyGloriousDefense(bm, ctx.reactor_idx, rx_.attack().action, rx_.attack().r);
    }
}

// The roll itself: d20 + damage into s.r, then the post-roll promotions. Shared by the inline and
// suspendable paths so a pre-roll window (Shadowy Dodge) sits in front of the same sequence.
void CombatEngine::rollInFlightAttack(BattleMap& bm, InFlightAttack& s)
{
    auto agents = bm.placedAgents();
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(s.action.attacker_idx)];
    const PlacedAgent& tgt_pt = agents[static_cast<std::size_t>(s.action.target_idx)];
    noteTimeStopTouch(bm, s.action.attacker_idx, s.action.target_idx);   // Time Stop (SP7): an attack on another ends it
    // Vampiric Bite Strengthen: the held bonus rides the shared one-shot d20 bonus into this roll.
    ctx_.pending_roll_bonus_ += consumeStrengthenBonus(bm, s.action.attacker_idx);
    s.r = resolveAttack(s.w, *atk_pt.agent, *tgt_pt.agent, s.adv, s.dis, s.action.no_ability_damage,
                        &bm, s.action.target_idx);
    forceAutoHit(bm, s);   // vampire Bite vs a creature it has Grappled: a missed roll still hits
    maybeUnerringStrike(bm, s);  // Oath of Glory L20 Living Legend: promote the first weapon miss to a hit
    maybePeerlessAim(bm, s);     // Boon of Combat Prowess: NPC boon-holders auto-promote their first miss
    s.rolled = true;
}

// The pure half of determineAdvantage (WIN_PROB_PLAN L10): validate the attack past the Sanctuary
// save and work out advantage / disadvantage, the resolved weapon and the one-shot state the roll will
// spend. No RNG and no state change: every record and log line it would emit is an event, replayed
// in order by determineAdvantage; the forecast reads the result. `pre_blocked` and `sanctuary_dc` are
// for the forecast only (determineAdvantage checks those gates itself, with their own lines, first).
AttackAdvSpec CombatEngine::buildAttackAdvSpec(const BattleMap& bm, const Attack& action, bool with_log,
                                              bool ignore_reach) const
{
    AttackAdvSpec spec;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (action.attacker_idx < 0 || action.attacker_idx >= n || action.target_idx < 0 ||
        action.target_idx >= n || action.attacker_idx == action.target_idx) {
        spec.blocked = true;
        return spec;
    }
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(action.attacker_idx)];
    const PlacedAgent& tgt_pt = agents[static_cast<std::size_t>(action.target_idx)];

    // The gates determineAdvantage passes before it calls this (forecast only).
    if (atk_pt.agent->getConditions().charmed)
        for (const auto& cond : conditions_.all())
            if (cond.agent_idx == action.attacker_idx && cond.condition_name == "Charmed" &&
                cond.caster_idx == action.target_idx)
                spec.pre_blocked = true;
    if (atk_pt.agent->hasSlippedThisTurn() || atk_pt.agent->getConditions().gaseous_form)
        spec.pre_blocked = true;
    if (const Agent::Conditions& tw = tgt_pt.agent->getConditions();
        tw.sanctuary_active && !areAllies(bm, action.attacker_idx, action.target_idx))
        spec.sanctuary_dc = tw.sanctuary_dc;

#define AA_LOG(...) do { if (with_log) spec.events.push_back(AdvSource{0, nullptr, std::format(__VA_ARGS__)}); } while (0)
#define AA_REC(sg, r) spec.events.push_back(AdvSource{(sg), (r), {}})
    if (!action.unarmed_strike && (action.weapon_idx < 0 ||
            action.weapon_idx >= static_cast<int>(atk_pt.weapons.size())))
        { spec.blocked = true; return spec; }

    Weapon w = action.unarmed_strike ? Weapon{} : atk_pt.weapons[static_cast<std::size_t>(action.weapon_idx)];

    // Limited-use / Recharge gate (NPC breath-weapon-as-attack, N/day attacks). uses_max == 0 ⇒
    // unlimited. A recharge weapon that has been spent (expended) can't be used until it recharges
    // at the owner's turn start (beginTurn). The use itself is consumed in applyAttackResult once
    // the attack commits. Block here so no use/economy is spent on an unavailable action.
    if (w.expended) {
        AA_LOG("{} can't use {} — it must recharge first", agentName(bm, action.attacker_idx), w.name);
        { spec.blocked = true; return spec; }
    }
    if (w.uses_max > 0 && w.uses_remaining <= 0) {
        AA_LOG("{} has no uses of {} remaining", agentName(bm, action.attacker_idx), w.name);
        { spec.blocked = true; return spec; }
    }
    // Throwing it (Attack::thrown). Only a weapon with the Thrown property can be hurled, and only
    // while a copy is still in hand — every javelin in the bundle may be thrown, but no more than
    // that. The copy is spent in applyAttackResult once the attack commits.
    if (action.thrown) {
        if (!w.thrown) {
            AA_LOG("{} can't throw {} — it has no Thrown property",
                 agentName(bm, action.attacker_idx), w.name);
            { spec.blocked = true; return spec; }
        }
        if (w.quantity <= 0) {
            AA_LOG("{} has no {} left to throw", agentName(bm, action.attacker_idx), w.name);
            { spec.blocked = true; return spec; }
        }
    }
    // Polearm Master — Pole Strike (GF5, D7): a use-time override on this copy of the weapon, like
    // Shillelagh — the stored weapon is never changed. The primary die becomes 1d4 Bludgeoning.
    if (action.pole_strike) {
        if (!atk_pt.agent->getStats().hasFeat("Polearm Master") || !rules::poleStrikeWeapon(w)) {
            AA_LOG("{} can't Pole Strike with {} — it takes Polearm Master and a Quarterstaff, a Spear, "
                 "or a Heavy Reach weapon", agentName(bm, action.attacker_idx), w.name);
            { spec.blocked = true; return spec; }
        }
        if (w.physicalDamageRolls.empty()) w.physicalDamageRolls.emplace_back();
        auto& primary    = w.physicalDamageRolls.front();
        primary.num_dice = 1;
        primary.die_size = 4;
        primary.type     = Bludgeoning;
        AA_LOG("{} makes a Pole Strike with the butt of the {} (1d4 Bludgeoning)",
             agentName(bm, action.attacker_idx), w.name);
    }

    // Note: an off-hand (Two-Weapon Fighting) attack uses the same attack roll as any other —
    // proficiency to-hit DOES apply (RAW). The only off-hand penalty is on damage (no positive
    // ability mod unless the Two-Weapon Fighting style), handled in rollDamage via w.off_hand.

    // Battle Master Disarming Attack: a disarmed creature dropped its weapon, so any real weapon
    // attack resolves as an improvised Unarmed Strike (melee, 5 ft, proficient, ability-mod only)
    // until the disarmer's next turn. Leave weapons with "Unarmed" in their name untouched, and also
    // leave permanently_armed weapons untouched (they're part of the creature's nature, not equipped).
    if (atk_pt.agent->getConditions().disarmed &&
        w.name.find("Unarmed") == std::string::npos && !w.permanently_armed) {
        Weapon improvised;            // default-constructed: melee "Unarmed", no damage dice → STR-mod only
        improvised.proficient = true;
        w = improvised;
        AA_LOG("{} is Disarmed — attacking with an improvised Unarmed Strike", agentName(bm, action.attacker_idx));
    }
    // An Unarmed Strike's damage comes from the striker (Martial Arts die / 1 + STR), not the slot.
    rules::resolveUnarmedStrike(w, atk_pt.agent->getStats());

    int atk_sz = atk_pt.agent->getSize();
    int tgt_sz = tgt_pt.agent->getSize();

    // Warrior of Shadow L11 Improved Shadow Step: +5 ft reach on next attack after Shadow Step
    if (w.type == WeaponType::Melee && atk_pt.agent->getConditions().bonus_reach_available) {
        w.reach_ft += 5;
    }

    // Bugbear Long-Limbed (MORE_SPECIES_PLAN.md D12): +5 ft melee reach on its own turn only, so an
    // Opportunity Attack (or any off-turn swing) keeps the weapon's reach. The OA/threat scans
    // read reach_ft directly and are untouched.
    if (w.type == WeaponType::Melee && atk_pt.agent->getStats().hasLongLimbed() && !action.opportunity &&
        ctx_.turn_agent_idx_ == action.attacker_idx) {
        w.reach_ft += 5;
    }

    // Warrior of the Elements L3 Elemental Attunement: +10 ft reach on unarmed strikes while active.
    // Non-consuming — persists for every unarmed strike until a short/long rest ends the attunement.
    if (w.name == "MonkUnarmed" && atk_pt.agent->getConditions().elemental_attunement_active) {
        w.reach_ft += 10;
    }

    // Is this a real throw? Only now, AFTER the Disarmed substitution above: a Disarmed attacker
    // swings an improvised Unarmed Strike (thrown == false), so it hurls nothing even if the DM
    // declared a throw. applyAttackResult reads this to spend the copy and drop it on the ground.
    spec.was_thrown = action.thrown && w.thrown;
    spec.throw_decided = true;

    // ignore_reach (W2c, the old estimators): the roll as it would be made if the target were reachable.
    if (!ignore_reach && !canAttack(w, bm, atk_pt.origin, atk_sz, tgt_pt.origin, tgt_sz, spec.was_thrown))
        { spec.blocked = true; return spec; }

    if (!ignore_reach && darknessConceals(bm, action.attacker_idx, atk_pt.origin, action.target_idx)) {
        AA_LOG("{} can't see {} — hidden by magical darkness",
             agentName(bm, action.attacker_idx), agentName(bm, action.target_idx));
        { spec.blocked = true; return spec; }
    }


    // end of checking if it's mechanically possible to attack this round


    // beginning of determination of advantage / disadvantage

    bool disadv = hasDisadvantage(w, bm,
                                   atk_pt.origin, atk_sz,
                                   tgt_pt.origin, tgt_sz, spec.was_thrown);

    // Sharpshooter (general feat) — Long Range: attacking at long range imposes no
    // Disadvantage. hasDisadvantage returns only the long-range penalty here, so clearing
    // disadv before the engagement check below removes exactly that benefit.
    if (disadv && atk_pt.agent->getStats().hasFeat("Sharpshooter")) {
        disadv = false;
        AA_LOG("Sharpshooter: no Disadvantage at long range");
    }

    // Apply engagement disadvantage: ranged attacks suffer disadvantage if engaged. Hurling a
    // Thrown weapon IS a ranged attack, so a thrown javelin is just as awkward with an enemy in
    // your face as a fired bow.
    bool is_ranged = (w.type == WeaponType::Ranged) || spec.was_thrown;
    if (is_ranged && isThreatened(bm, action.attacker_idx)) {
        // Firing in Melee — Sharpshooter (any ranged weapon) and Crossbow Expert (Crossbows
        // only) negate the within-5-ft Disadvantage from a nearby enemy.
        const Agent::Stats& fs = atk_pt.agent->getStats();
        bool firing_in_melee_ok =
            fs.hasFeat("Sharpshooter") ||
            (fs.hasFeat("Crossbow Expert") && w.name.find("Crossbow") != std::string::npos);
        if (firing_in_melee_ok)
            AA_LOG("{}: no Disadvantage firing in melee (feat)",
                 agentName(bm, action.attacker_idx));
        else
            { disadv = true; AA_REC(-1, "ranged attack in melee"); }
    }

    // Check agent conditions for advantage/disadvantage
    bool adv = atk_pt.agent->hasAdvantage();
    bool dis = disadv || atk_pt.agent->hasDisadvantage();

    // Precise Hunter (Ranger L17+): Advantage on attack rolls against your Hunter's Mark target.
    {
        const Agent::Stats& as = atk_pt.agent->getStats();
        if (as.hasClass(CharacterClass::Ranger) && as.classLevel(CharacterClass::Ranger) >= 17 &&
            as.hunters_mark_target == action.target_idx) {
            adv = true;
            AA_REC(+1, "Precise Hunter");
            AA_LOG("Precise Hunter: Advantage vs the marked target");
        }
    }

    // Assassinate (Assassin Rogue L3+): Advantage on attack rolls against any creature that
    // hasn't taken a turn in the current combat yet (flag set in beginTurn, reset at combat start).
    {
        const Agent::Stats& as = atk_pt.agent->getStats();
        if (as.hasClass(CharacterClass::Rogue) && as.rogue_subclass == AssassinPath &&
            as.classLevel(CharacterClass::Rogue) >= 3 && !tgt_pt.agent->getConditions().has_taken_turn_this_combat) {
            adv = true;
            AA_REC(+1, "Assassinate");
            AA_LOG("Assassinate: Advantage vs a creature that hasn't acted yet");
        }
    }

    // Versatile Trickster (Arcane Trickster Rogue L13+): if a creature is within 5 ft of the AT's
    // Mage Hand summon, the AT has Advantage on attack rolls against it (which in turn drives Sneak
    // Attack and enables the Trip Cunning Strike via that hit). The hand gives us a real position to
    // measure from because Mage Hand Legerdemain is modeled as a summon.
    {
        const Agent::Stats& as = atk_pt.agent->getStats();
        if (as.hasClass(CharacterClass::Rogue) && as.rogue_subclass == ArcaneTricksterPath &&
            as.classLevel(CharacterClass::Rogue) >= 13) {
            for (int i = 0; i < n; ++i) {
                const PlacedAgent& h = agents[static_cast<std::size_t>(i)];
                if (h.removed_from_play || h.summoner_idx != action.attacker_idx ||
                    h.summon_spell != "Mage Hand")
                    continue;
                if (footprintDistance(h.origin, h.agent->getSize(),
                                      tgt_pt.origin, tgt_pt.agent->getSize()) <= 1) {
                    adv = true;
                    AA_REC(+1, "Versatile Trickster");
                    AA_LOG("Versatile Trickster: Advantage — target is next to your Mage Hand");
                    break;
                }
            }
        }
    }

    // Invoke Duplicity (Trickery Cleric L3+): the illusory duplicate is so distracting that when BOTH
    // the cleric AND one of their duplicates are within 5 ft of the target, the cleric has Advantage on
    // attack rolls against it (RAW: requires both, not just the duplicate). The duplicate is a
    // positioned summon (summon_spell == "Invoke Duplicity"); L17 Improved Duplicity allows up to four,
    // any of which satisfies the rule — the loop matches the first adjacent one.
    {
        const Agent::Stats& as = atk_pt.agent->getStats();
        if (as.hasClass(CharacterClass::Cleric) && as.cleric_subclass == TrickeryDomain &&
            as.classLevel(CharacterClass::Cleric) >= 3 &&
            footprintDistance(atk_pt.origin, atk_sz, tgt_pt.origin, tgt_sz) <= 1) {
            for (int i = 0; i < n; ++i) {
                const PlacedAgent& d = agents[static_cast<std::size_t>(i)];
                if (d.removed_from_play || d.summoner_idx != action.attacker_idx ||
                    d.summon_spell != "Invoke Duplicity")
                    continue;
                if (footprintDistance(d.origin, d.agent->getSize(),
                                      tgt_pt.origin, tgt_pt.agent->getSize()) <= 1) {
                    adv = true;
                    AA_REC(+1, "Invoke Duplicity");
                    AA_LOG("Invoke Duplicity: Advantage — you and your duplicate flank the target");
                    break;
                }
            }
        }
    }

    // Clairvoyant Combatant (Great Old One Warlock L6): a directed mark from the warlock's bonus-action
    // telepathic strike. While it persists (the bond, 10 × Warlock level rounds): the warlock
    // (caster_idx) has Advantage attacking the marked creature (agent_idx); the marked creature has
    // Disadvantage attacking the warlock.
    for (const auto& ac : conditions_.all()) {
        if (ac.condition_name != "ClairvoyantCombatant") continue;
        if (ac.caster_idx == action.attacker_idx && ac.agent_idx == action.target_idx) {
            adv = true;
            AA_REC(+1, "Clairvoyant Combatant");
            AA_LOG("Clairvoyant Combatant: Advantage vs the marked creature");
        } else if (ac.agent_idx == action.attacker_idx && ac.caster_idx == action.target_idx) {
            dis = true;
            AA_REC(-1, "Clairvoyant Combatant");
            AA_LOG("Clairvoyant Combatant: Disadvantage attacking the warlock");
        }
    }

    // Taunting Step (Archfey Warlock L3, Steps of the Fey): a directed "FeyTaunt" mark on a creature
    // caught near the warlock's departure square. Until it expires (start of the warlock's next turn),
    // that creature attacks anyone OTHER than the warlock (caster_idx) with Disadvantage.
    for (const auto& ac : conditions_.all()) {
        if (ac.condition_name != "FeyTaunt") continue;
        if (ac.agent_idx == action.attacker_idx && ac.caster_idx != action.target_idx) {
            dis = true;
            AA_REC(-1, "Taunting Step");
            AA_LOG("Taunting Step: {} has Disadvantage attacking anyone but the Archfey warlock",
                 agentName(bm, action.attacker_idx));
        }
    }

    // Hunter L7 Defensive Tactics (defender = the target of this attack):
    //   Escape the Horde — Opportunity Attacks against the Hunter have Disadvantage.
    //   Multiattack Defense — a creature that already hit the Hunter this turn has Disadvantage
    //   on its other attacks vs the Hunter.
    {
        const Agent::Stats& ds = tgt_pt.agent->getStats();
        if (ds.hasClass(CharacterClass::Ranger) && ds.ranger_subclass == HunterPath &&
            ds.classLevel(CharacterClass::Ranger) >= 7) {
            if (ds.defensive_tactics == DefensiveTactics::EscapeTheHorde && action.opportunity) {
                dis = true;
                AA_REC(-1, "Escape the Horde");
                AA_LOG("Escape the Horde: Opportunity Attack vs the Hunter has Disadvantage");
            } else if (ds.defensive_tactics == DefensiveTactics::MultiattackDefense) {
                const auto& hb = tgt_pt.agent->getConditions().multiattack_def_hit_by;
                if (std::find(hb.begin(), hb.end(), action.attacker_idx) != hb.end()) {
                    dis = true;
                    AA_REC(-1, "Multiattack Defense");
                    AA_LOG("Multiattack Defense: this attacker already hit the Hunter — Disadvantage");
                }
            }
        }
    }

    // Attacker conditions
    const Agent::Conditions& atk_cond = atk_pt.agent->getConditions();

    // Barbarian Reckless Attack: give attacker advantage on STR-based melee attacks
    if (atk_cond.reckless_attack && w.type != WeaponType::Ranged &&
        (w.type == WeaponType::Melee || w.thrown)) {
        adv = true;
        AA_REC(+1, "Barbarian Reckless Attack");
    }

    // Zealot Zealous Presence (L10): creature with zealous_blessing gets Advantage on attacks
    if (atk_cond.zealous_blessing) {
        adv = true;
        AA_REC(+1, "Zealous Presence");
        AA_LOG("Advantage: Zealous Presence");
    }

    // Advantage emanation (Spell::grants_advantage_aura): a creature inside an allied advantage
    // aura has Advantage on attack rolls. Continuous — re-checked on every attack.
    if (hasAdvantageAura(bm, action.attacker_idx)) {
        adv = true;
        AA_REC(+1, "inside an advantage aura");
        AA_LOG("Advantage: inside an advantage aura");
    }

    // Paladin Oath of Vengeance — Vow of Enmity (L3): the paladin has Advantage on attacks
    // against the sworn creature while the vow is active.
    {
        const Agent::Stats& asv = atk_pt.agent->getStats();
        if (asv.vow_of_enmity_turns > 0 && asv.vow_of_enmity_target == action.target_idx) {
            adv = true;
            AA_REC(+1, "Vow of Enmity");
            AA_LOG("Advantage: Vow of Enmity");
        }
    }

    // Pack Tactics (Wolf, Tough Boss, …): Advantage on an attack roll against a creature if at
    // least one of the attacker's allies is within 5 ft of that creature and isn't Incapacitated.
    // Allies are the attacker's faction (rules::alliedFactions); the downed and creatures off the
    // map don't count, nor does the target itself.
    if (atk_pt.agent->getStats().pack_tactics) {
        for (int i = 0; i < n; ++i) {
            if (i == action.attacker_idx || i == action.target_idx) continue;
            if (!rules::alliedFactions(bm, action.attacker_idx, i)) continue;
            const PlacedAgent& al = agents[static_cast<std::size_t>(i)];
            if (al.removed_from_play || al.on_deck) continue;
            const Agent::Conditions& alc = al.agent->getConditions();
            if (alc.incapacitated || alc.unconscious || alc.dead || alc.petrified ||
                alc.stunned || alc.paralyzed) continue;
            if (al.agent->getStats().hp_cur <= 0) continue;
            if (footprintDistance(al.origin, al.agent->getSize(), tgt_pt.origin, tgt_sz) > 1) continue;
            adv = true;
            AA_REC(+1, "Pack Tactics");
            AA_LOG("Pack Tactics: Advantage — {} is next to the target", agentName(bm, i));
            break;
        }
    }

    // Attacker blinded: attacks have disadvantage
    if (atk_cond.blinded) {
        dis = true;
        AA_REC(-1, "attacker is blinded");
        AA_LOG("Disadvantage: attacker is blinded");
    }

    // Attacker poisoned: attacks have disadvantage
    if (atk_cond.poisoned) {
        dis = true;
        AA_REC(-1, "attacker is poisoned");
        AA_LOG("Disadvantage: attacker is poisoned");
    }

    // Power Word Pain (T7.1): Disadvantage on every D20 Test bar CON saves.
    if (atk_cond.pained) {
        dis = true;
        AA_REC(-1, "attacker is in pain (Power Word Pain)");
        AA_LOG("Disadvantage: attacker is in pain (Power Word Pain)");
    }

    // Wild Heart L14 Lion — Disadvantage aura. An enemy within 5 ft of a Lion-raging Barbarian has
    // Disadvantage attacking anyone other than that Barbarian (or another Lion-active Barbarian). Scan
    // for such a Lion adjacent to THIS attacker; if the current target isn't a protected Lion, impose it.
    if (!dis) {
        for (int i = 0; i < n; ++i) {
            if (i == action.attacker_idx || i == action.target_idx) continue;
            const PlacedAgent& lion = agents[static_cast<std::size_t>(i)];
            if (!lion.agent->getConditions().lion_aura_active) continue;     // must be a Lion-active barbarian
            if (areAllies(bm, i, action.attacker_idx)) continue;            // only the Lion's enemies are hampered
            if (footprintDistance(lion.origin, lion.agent->getSize(),
                                  atk_pt.origin, atk_sz) > 1) continue;      // attacker must be within 5 ft of the Lion
            // The target is protected only if it IS this Lion or another Lion-active barbarian.
            if (action.target_idx == i || tgt_pt.agent->getConditions().lion_aura_active) break;
            dis = true;
            AA_REC(-1, "Lion");
            AA_LOG("Disadvantage: Lion (within 5 ft of {}, attacking someone else)", agentName(bm, i));
            break;
        }
    }

    // Speedy (general feat) — Opportunity Attacks made against you are made with Disadvantage.
    // The OA path flags the attack via Attack::opportunity.
    if (action.opportunity && tgt_pt.agent->getStats().hasFeat("Speedy")) {
        dis = true;
        AA_REC(-1, "has Speedy");
        AA_LOG("Disadvantage: {} has Speedy (Opportunity Attack against them)",
             agentName(bm, action.target_idx));
    }

    // Slasher (general feat) — Enhanced Critical: a creature crit by Slashing has Disadvantage on
    // its own attack rolls until the feat-user's next turn (mark cleared in beginTurn).
    if (atk_cond.slasher_marked) {
        dis = true;
        AA_REC(-1, "attacker was crit by Slasher");
        AA_LOG("Disadvantage: attacker was crit by Slasher");
    }

    // Grave Domain Path to the Grave: a cursed creature has Disadvantage on attack rolls.
    if (atk_cond.grave_cursed_by >= 0) {
        dis = true;
        AA_REC(-1, "attacker is cursed");
        AA_LOG("Disadvantage: attacker is cursed (Path to the Grave)");
    }
    if (atk_cond.howled_by >= 0) {   // Lupin Howl (D8)
        dis = true;
        AA_REC(-1, "attacker is Howled");
        AA_LOG("Disadvantage: attacker is Howled");
    }

    // Attacker frightened: disadvantage on attacks when fear source is in LOS
    if (atk_cond.frightened) {
        for (const auto& ac : conditions_.all()) {
            if (ac.agent_idx == action.attacker_idx && ac.condition_name == "Frightened" && ac.caster_idx >= 0) {
                if (bm.hasLineOfSight(atk_pt.origin, atk_sz, bm.placedAgents()[ac.caster_idx].origin, 1)) {
                    dis = true;
                    AA_REC(-1, "attacker is frightened and fear source is in LOS");
                    AA_LOG("Disadvantage: attacker is frightened and fear source is in LOS");
                }
                break;
            }
        }
    }

    // Attacker grappled: disadvantage on attacks except against the grappler
    if (atk_cond.grappled) {
        if (action.target_idx != atk_cond.grappler_idx) {
            dis = true;
            AA_REC(-1, "attacker is grappled");
            AA_LOG("Disadvantage: attacker is grappled");
        }
    }

    // Attacker restrained: disadvantage on its attacks
    if (atk_cond.restrained) {
        dis = true;
        AA_REC(-1, "attacker is restrained");
        AA_LOG("Disadvantage: attacker is restrained");
    }

    // Ray of Enfeeblement: the enfeebled creature has Disadvantage on its weapon attack rolls
    // (a STR-based-test approximation; the −1d8 damage rider is applied in rollDamage).
    if (atk_pt.agent->getStats().enfeebled) {
        dis = true;
        AA_REC(-1, "attacker is enfeebled");
        AA_LOG("Disadvantage: attacker is enfeebled (Ray of Enfeeblement)");
    }

    // Foresight: the seer has Advantage on its own attack rolls (and all saves — see saveAdvantageFor).
    if (atk_pt.agent->getStats().has_foresight) {
        adv = true;
        AA_REC(+1, "attacker has Foresight");
        AA_LOG("Advantage: attacker has Foresight");
    }

    // Attacker is hidden: attacks have advantage (will be revealed after attack)
    bool attacker_was_hidden = atk_cond.hidden;
    if (attacker_was_hidden) {
        adv = true;
        AA_REC(+1, "attacker is hidden");
        AA_LOG("Advantage: attacker is hidden");
    }

    // Attacker is invisible: attacks have advantage (Invisibility ends after attacking) —
    // UNLESS the target can still perceive the attacker (Truesight/Blindsight in range, or
    // the Blind Fighting style's Blindsight 10 ft). canPerceiveTarget(viewer, perceived).
    if (atk_cond.invisible &&
        !canPerceiveTarget(bm, action.target_idx, action.attacker_idx)) {
        adv = true;
        AA_REC(+1, "attacker is invisible");
        AA_LOG("Advantage: attacker is invisible");
    }

    // Gloom Stalker Umbral Sight: a Ranger entirely in Darkness is Invisible to a creature that relies
    // on Darkvision to see it — Advantage on the Ranger's attacks against that creature, Disadvantage on
    // that creature's attacks against the Ranger.
    if (umbralSightHides(bm, action.target_idx, action.attacker_idx)) {
        adv = true;
        AA_REC(+1, "Umbral Sight");
        AA_LOG("Advantage: Umbral Sight (unseen in Darkness by a creature relying on Darkvision)");
    }
    if (umbralSightHides(bm, action.attacker_idx, action.target_idx)) {
        dis = true;
        AA_REC(-1, "Umbral Sight");
        AA_LOG("Disadvantage: Umbral Sight (the target is unseen in Darkness to the attacker's Darkvision)");
    }

    // Rogue Steady Aim: the bonus action grants advantage on this attack (consumed below).
    if (atk_cond.steady_aim) {
        adv = true;
        AA_REC(+1, "Steady Aim");
        AA_LOG("Advantage: Steady Aim");
    }

    // Warrior of Shadow Shadow Step (L6+): next attack after Shadow Step has Advantage
    if (atk_cond.shadow_step_advantage) {
        adv = true;
        AA_REC(+1, "Shadow Step");
        AA_LOG("Advantage: Shadow Step");
    }

    // Wild Heart Wolf Form: allies within 5ft of the Barbarian get advantage on attacks
    // Check if there's a Wolf-form Wild Heart Barbarian within 5ft of the attacker
    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        if (i == action.attacker_idx) continue;  // Skip self
        const PlacedAgent& ally_pa = agents[static_cast<std::size_t>(i)];
        const Agent::Stats& ally_stats = ally_pa.agent->getStats();
        const Agent::Conditions& ally_cond = ally_pa.agent->getConditions();

        // Check if ally is a Wolf-form Wild Heart Barbarian in Rage
        if (ally_stats.barbarian_subclass == WildHeartPath &&
            ally_stats.wild_heart_rage_choice == WolfForm &&
            ally_cond.raging) {
            // Check distance: within 5ft (1 cell on 5ft/cell grid = Chebyshev distance <= 1)
            // Footprint to footprint: a Large/Huge creature is adjacent from every side.
            int dist = footprintDistance(atk_pt.origin, atk_pt.agent->getSize(),
                                         ally_pa.origin, ally_pa.agent->getSize());

            if (dist <= 1) {
                adv = true;
                AA_REC(+1, "Wild Heart Wolf Form ally within 5 feet");
                AA_LOG("Advantage: Wild Heart Wolf Form ally within 5 feet");
                break;
            }
        }
    }

    // Target is paralyzed: attacker gets advantage
    const Agent::Conditions& tgt_cond = tgt_pt.agent->getConditions();
    // Snapshot incapacitation BEFORE this attack's own effects can change it. tgt_cond is a
    // live reference, so a rider applied mid-resolution (e.g. Cunning Strike Knock Out) would
    // otherwise leak into the post-resolution blocks below (auto-crit-on-unconscious and
    // auto-wake) and act on the very hit that caused the condition.
    const bool tgt_unconscious_at_attack   = tgt_cond.unconscious;
    const bool tgt_incapacitated_at_attack = tgt_cond.paralyzed || tgt_unconscious_at_attack;
    if (tgt_cond.paralyzed) {
        adv = true;
        AA_REC(+1, "target is paralyzed");
        AA_LOG("Advantage: target is paralyzed");
    }

    // Faerie Fire: attacks against an Outlined creature have Advantage if the attacker can see it.
    if (tgt_cond.outlined && canPerceiveTarget(bm, action.attacker_idx, action.target_idx)) {
        adv = true;
        AA_REC(+1, "target is outlined");
        AA_LOG("Advantage: target is outlined (Faerie Fire)");
    }

    // Stunning Strike, saved: the next attack roll against the target has Advantage (spent by it).
    if (tgt_cond.stunning_strike_exposed) {
        adv = true;
        AA_REC(+1, "target shook off a Stunning Strike");
        spec.consume_strike_exposed = true;
        AA_LOG("Advantage: target shook off a Stunning Strike (next attack against it)");
    }

    // Target is blinded: attacker gets advantage
    if (tgt_cond.blinded) {
        adv = true;
        AA_REC(+1, "target is blinded");
        AA_LOG("Advantage: target is blinded");
    }

    // Target is stunned: attacker gets advantage
    if (tgt_cond.stunned) {
        adv = true;
        AA_REC(+1, "target is stunned");
        AA_LOG("Advantage: target is stunned");
    }

    // Target is unconscious: attacker gets advantage
    if (tgt_cond.unconscious) {
        adv = true;
        AA_REC(+1, "target is unconscious");
        AA_LOG("Advantage: target is unconscious");
    }

    // Target is restrained: attacker gets advantage
    if (tgt_cond.restrained) {
        adv = true;
        AA_REC(+1, "target is restrained");
        AA_LOG("Advantage: target is restrained");
    }

    // Target has Reckless Attack active (Barbarian): attacker gets advantage
    if (tgt_cond.reckless_attack) {
        adv = true;
        AA_REC(+1, "target has Reckless Attack active");
        AA_LOG("Advantage: target has Reckless Attack active");
    }

    // Blur / Foresight: attack rolls against this creature have Disadvantage. (RAW Blur is
    // negated by Blindsight/Truesight; that carve-out is not modeled — the flag applies flatly.)
    if (tgt_pt.agent->getStats().attackers_disadvantage) {
        dis = true;
        AA_REC(-1, "target is blurred / has Foresight");
        AA_LOG("Disadvantage: target is blurred / has Foresight");
    }

    // Investiture of Wind (T7.4): ranged weapon attacks against this creature have Disadvantage.
    if (is_ranged && tgt_pt.agent->getStats().ranged_attackers_disadvantage) {
        dis = true;
        AA_REC(-1, "Investiture of Wind");
        AA_LOG("Disadvantage: target is wrapped in Investiture of Wind");
    }

    // Holy Aura (SP6): attack rolls against a creature in the aura have Disadvantage.
    if (rules::holyAuraOver(bm, action.target_idx)) {
        dis = true;
        AA_REC(-1, "target is inside a Holy Aura");
        AA_LOG("Disadvantage: target is inside a Holy Aura");
    }

    // Crusher (general feat) — Enhanced Critical: attack rolls against a creature crit by
    // Bludgeoning have Advantage until the feat-user's next turn (mark cleared in beginTurn).
    if (tgt_cond.crusher_marked) {
        adv = true;
        AA_REC(+1, "target was crit by Crusher");
        AA_LOG("Advantage: target was crit by Crusher");
    }

    // Grappler feat — Advantage on attack rolls against a creature you are grappling.
    if (tgt_cond.grappled && tgt_cond.grappler_idx == action.attacker_idx &&
        atk_pt.agent->getStats().hasFeat("Grappler")) {
        adv = true;
        AA_REC(+1, "Grappler attacking a creature it has grappled");
        AA_LOG("Advantage: Grappler attacking a creature it has grappled");
    }

    // Auto-hit weapons (e.g. a vampire's Bite) automatically hit a Grappled creature — held by
    // ANY creature, not only this attacker — the roll is still made (a natural 20 still crits /
    // OnD20 + Shield windows still open) but a miss is forced to a hit after the roll. Recorded
    // here; applied in the caller. A creature it has Charmed is a willing victim and counts the same.
    bool auto_hit = (w.auto_hit_if_grappled &&
                     (tgt_cond.grappled ||
                      (tgt_cond.charmed  && tgt_cond.charmed_by   == action.attacker_idx)));

    // Target is prone: advantage for melee attacks within 5 feet, disadvantage for ranged
    if (tgt_cond.prone) {
        // Footprint to footprint: a Large/Huge creature is adjacent from every side.
        int dist = footprintDistance(atk_pt.origin, atk_pt.agent->getSize(),
                                     tgt_pt.origin, tgt_pt.agent->getSize());

        // Within 5 feet (1 cell on 5ft/cell grid): attacker gets advantage (melee)
        if (dist <= 1) {
            adv = true;
            AA_REC(+1, "target is prone and within 5 feet");
            AA_LOG("Advantage: target is prone and within 5 feet");
        } else if (is_ranged) {
            // Beyond 5 feet with ranged attack: attacker gets disadvantage
            dis = true;
            AA_REC(-1, "target is prone and attacker is beyond 5 feet");
            AA_LOG("Disadvantage: target is prone and attacker is beyond 5 feet");
        }
    }

    // Log reasons for disadvantage
    if (is_ranged && isThreatened(bm, action.attacker_idx))
        AA_LOG("Disadvantage: threatened (within an enemy's melee reach)");
    else if (disadv)  // long-range disadvantage
        AA_LOG("Disadvantage: long range");
    if (atk_pt.agent->hasDisadvantage())
        AA_LOG("Disadvantage: condition");
    if (atk_pt.agent->hasAdvantage())
        AA_LOG("Advantage: condition");

    // ── Weapon Mastery: Vex (advantage) / Sap (disadvantage) carried from a prior hit ──
    // These were set on a previous attack and are consumed here (cleared after the roll
    // via updated_atk_cond), independent of the weapon used for this attack.
    bool consume_vex = false, consume_sap = false;
    if (atk_cond.vex_target_idx == action.target_idx) {
        adv = true; consume_vex = true;
        AA_LOG("Advantage: Vex (your last hit on this target)");
    }
    if (atk_cond.sapped) {
        dis = true; consume_sap = true;
        AA_LOG("Disadvantage: attacker was Sapped");
    }
    // Vicious Mockery: the next attack roll this creature makes has Disadvantage (one-shot).
    const bool consume_mocked = atk_cond.mocked;
    if (consume_mocked) {
        dis = true;
        AA_REC(-1, "attacker was Mocked");
        AA_LOG("Disadvantage: attacker was Mocked (Vicious Mockery)");
    }

    // ── Battle Master maneuvers carried from a prior hit ──
    // Goading Attack: the attacker is Goaded and is striking someone other than the goader → Disadvantage.
    if (atk_cond.goaded_by >= 0 && atk_cond.goaded_by != action.target_idx) {
        dis = true;
        AA_REC(-1, "Goaded");
        AA_LOG("Disadvantage: Goaded (must attack {} or suffer Disadvantage)", agentName(bm, atk_cond.goaded_by));
    }
    // Distracting Strike: the target was Distracted by someone else — any other attacker gets Advantage (consumed).
    bool consume_distracted = false;
    if (tgt_cond.distracted_by >= 0 && tgt_cond.distracted_by != action.attacker_idx) {
        adv = true; consume_distracted = true;
        AA_LOG("Advantage: target was Distracted (Distracting Strike)");
    }
    // Feinting Attack: the attacker feinted this target as a Bonus Action — Advantage on this attack
    // (consumed, and a superiority die added to damage on a hit, in applyAttackResult).
    if (atk_cond.feint_target_idx == action.target_idx) {
        adv = true;
        AA_REC(+1, "Feinting Attack");
        AA_LOG("Advantage: Feinting Attack (you feinted this target)");
    }

#undef AA_LOG
#undef AA_REC

    const Agent::Stats& atk_stats = atk_pt.agent->getStats();
    const Agent::Stats& tgt_stats = tgt_pt.agent->getStats();
    // Brutal Strike (Barbarian L9+, 2024 RAW): having used Reckless Attack, the Barbarian may forgo any
    // Advantage on one Strength attack roll a turn that has no Disadvantage; if that roll hits, the
    // Brutal Strike damage and effect apply (brutal_strike_available → applyBrutalStrikeEffect). It is
    // declared before the roll (conditions.brutal_strike_declared, by the GUI's action or automation)
    // and spent on the roll it is taken on, hit or miss (the roller spends it). A declaration waits
    // while the roll would have Disadvantage.
    if (atk_cond.brutal_strike_declared && !dis &&
        atk_stats.hasClass(CharacterClass::Barbarian) &&
        atk_stats.classLevel(CharacterClass::Barbarian) >= 9 &&
        atk_cond.reckless_attack &&
        !atk_cond.brutal_strike_used_this_turn &&
        (w.type == WeaponType::Melee || w.thrown)) {
        spec.brutal_strike = true;
        adv = false;
    }

    // Rogue Elusive (L18+): no attack roll can have advantage against you unless Incapacitated.
    if (adv && tgt_stats.hasClass(CharacterClass::Rogue) && tgt_stats.classLevel(CharacterClass::Rogue) >= 18 &&
        !tgt_cond.incapacitated) {
        adv = false;
        spec.elusive_negates = true;
    }

    // Clockwork L14 Trance of Order: while active, attack rolls against the sorcerer can't benefit
    // from Advantage (defender-side, mirrors Elusive). Composes harmlessly with Restore Balance.
    if (adv && tgt_stats.hasClass(CharacterClass::Sorcerer) &&
        tgt_stats.sorcerer_subclass == SorcererSubclass::ClockworkPath &&
        tgt_stats.classLevel(CharacterClass::Sorcerer) >= 14 && tgt_stats.trance_of_order_turns > 0) {
        adv = false;
        spec.trance_negates = true;
    }

    // Beast Master L7 Exceptional Training: the Primal Companion's strikes may deal Force instead of
    // their normal type (D9: Force unless the target takes less from Force than from the natural type).
    if (const int owner = companionRanger(bm, action.attacker_idx);
        owner >= 0 && bm.getAgentStats(owner).classLevel(CharacterClass::Ranger) >= 7 &&
        !w.physicalDamageRolls.empty()) {
        std::vector<PhysicalDamageRoll> keep;
        for (const PhysicalDamageRoll& pr : w.physicalDamageRolls) {
            const float natural = effectivePhysicalDamageMult(atk_stats, tgt_stats, pr.type, &bm, action.target_idx);
            const float force   = effectiveMagicDamageMult(atk_stats, tgt_stats, Force, false, &bm, action.target_idx);
            if (force >= natural)
                w.magicDamageRolls.push_back(MagicDamageRoll{Force, pr.num_dice, pr.die_size, pr.bonus});
            else
                keep.push_back(pr);
        }
        w.physicalDamageRolls = std::move(keep);
    }

    spec.w   = std::move(w);
    spec.adv = adv;
    spec.dis = dis;
    spec.is_ranged                   = is_ranged;
    spec.auto_hit                    = auto_hit;
    spec.tgt_incapacitated_at_attack = tgt_incapacitated_at_attack;
    spec.tgt_unconscious_at_attack   = tgt_unconscious_at_attack;
    spec.consume_vex = consume_vex; spec.consume_sap = consume_sap; spec.consume_mocked = consume_mocked;
    spec.consume_distracted  = consume_distracted;
    spec.attacker_was_hidden = attacker_was_hidden;
    spec.atk_sz = atk_sz; spec.tgt_sz = tgt_sz;
    return spec;
}

// ── determineAdvantage: phase A — validate the attack and compute advantage/disadvantage + the
// pre-roll snapshots applyAttackResult will need, into `s`. Returns false for an illegal/blocked
// attack (s.r stays valid==false). STOPS before the roll: the caller does s.r = resolveAttack(...).
bool CombatEngine::determineAdvantage(BattleMap& bm, InFlightAttack& s)
{
    const Attack& action = s.action;
    ctx_.rec_->clearPendingSources();   // the encounter record: this attack's sources start here

    auto agents = bm.placedAgents();
    int  n      = static_cast<int>(agents.size());

    if (action.attacker_idx < 0 || action.attacker_idx >= n) return false;
    if (action.target_idx   < 0 || action.target_idx   >= n) return false;
    if (action.attacker_idx == action.target_idx)             return false;

    const PlacedAgent& atk_pt = agents[action.attacker_idx];
    const PlacedAgent& tgt_pt = agents[action.target_idx];


    // beginning of checking if it's mechanically possible to attack this round

    // Check if attacker is charmed and target is the charmer
    if (atk_pt.agent->getConditions().charmed) {
        for (const auto& cond : conditions_.all()) {
            if (cond.agent_idx == action.attacker_idx &&
                cond.condition_name == "Charmed" &&
                cond.caster_idx == action.target_idx) {
                log_("Attack blocked: attacker is charmed and cannot attack the charmer");
                return false;
            }
        }
    }

    // Check if attacker slipped this turn
    if (atk_pt.agent->hasSlippedThisTurn()) {
        log_("Attack blocked: attacker slipped and cannot act this turn");
        return false;
    }

    // A creature in gaseous form (Gaseous Form / vampire Misty Escape) can't attack.
    if (atk_pt.agent->getConditions().gaseous_form) {
        log_("Attack blocked: {} is in gaseous form and cannot attack", atk_pt.agent->name());
        return false;
    }

    // Sanctuary ward: attacking a warded creature forces the attacker to make a WIS save or
    // lose the attack (RAW). Allies are exempt so a deliberate ally-targeted attack isn't blocked.
    {
        Agent::Conditions tcond = tgt_pt.agent->getConditions();
        if (tcond.sanctuary_active && !areAllies(bm, action.attacker_idx, action.target_idx)) {
            RecRollScope rec_sv(*ctx_.rec_, "save", action.attacker_idx, action.target_idx, "Sanctuary");   // Step 5d
            rec_sv.ability("WIS");
            int d20   = roll(20);
            int wmod  = saveModFor(bm, action.attacker_idx, SaveWis);
            int total = d20 + wmod;
            rec_sv.d20(total, tcond.sanctuary_dc, total < tcond.sanctuary_dc ? "fail" : "success", false, d20 == 1);
            if (total < tcond.sanctuary_dc) {
                log_("Sanctuary: {} fails the WIS save ({}+{}={} vs DC {}) — the attack is lost",
                     atk_pt.agent->name(), d20, wmod, total, tcond.sanctuary_dc);
                return false;
            }
            log_("Sanctuary: {} succeeds the WIS save ({}+{}={} vs DC {}) — may attack the warded creature",
                 atk_pt.agent->name(), d20, wmod, total, tcond.sanctuary_dc);
        }
    }

    // Everything below the Sanctuary save is the pure builder's (WIN_PROB_PLAN L10): replay its
    // record and log lines in order, then spend what it says this roll spends.
    const AttackAdvSpec spec = buildAttackAdvSpec(bm, action);
    for (const AdvSource& e : spec.events) {
        if (e.rec) ctx_.rec_->advSource(e.sign, e.rec);
        if (!e.log.empty()) log_("{}", e.log);
    }
    if (spec.throw_decided) s.was_thrown = spec.was_thrown;
    if (spec.blocked) return false;
    if (spec.consume_strike_exposed) {   // Stunning Strike's exposure is spent by this attack
        Agent::Conditions tc = bm.getAgentConditions(action.target_idx);
        tc.stunning_strike_exposed = false;
        bm.setAgentConditions(action.target_idx, tc);
    }

    const Agent::Stats tgt_stats = bm.getAgentStats(action.target_idx);
    log_("[ATTACK START] {} - unconscious={}, hp={}", agentName(bm, action.target_idx),
         tgt_pt.agent->getConditions().unconscious, tgt_stats.hp_cur);

    if (spec.brutal_strike) {   // Brutal Strike: the declaration is spent on this roll
        Agent::Conditions bc = bm.getAgentConditions(action.attacker_idx);
        bc.brutal_strike_declared       = false;
        bc.brutal_strike_used_this_turn = true;
        bm.setAgentConditions(action.attacker_idx, bc);
        log_("Brutal Strike: {} forgoes Advantage on this attack", agentName(bm, action.attacker_idx));
    }
    if (spec.elusive_negates) log_("Elusive: target is a L18+ Rogue — advantage negated");
    if (spec.trance_negates)  log_("Trance of Order: target's perfect order negates Advantage on the attack");

    // Phase A done — carry the pre-roll state across the (possible) defender reaction window. The
    // caller rolls the attack (resolveAttack) and may open the Shield window before applyAttackResult.
    s.w = spec.w; s.adv = spec.adv; s.dis = spec.dis;
    s.auto_hit                    = spec.auto_hit;
    s.can_use_brutal_strike       = spec.brutal_strike;
    s.tgt_incapacitated_at_attack = spec.tgt_incapacitated_at_attack;
    s.tgt_unconscious_at_attack   = spec.tgt_unconscious_at_attack;
    s.consume_vex = spec.consume_vex; s.consume_sap = spec.consume_sap; s.consume_mocked = spec.consume_mocked;
    s.consume_distracted = spec.consume_distracted;
    s.attacker_was_hidden = spec.attacker_was_hidden;
    s.atk_sz = spec.atk_sz; s.tgt_sz = spec.tgt_sz;
    return true;
}

// Atomic attack entry used by internal callers (OA, multiattack, riposte) and the auto/RL path:
// validate + advantage (determineAdvantage) → roll (resolveAttack) → inline defender Shield window →
// apply (applyAttackResult). The GUI suspends at the Shield window via beginAttack (step 3b) instead.
// The encounter record (Step 5d): an attack is its attacker's Action (or Bonus Action, for an off-hand
// or bonus-slot attack); consecutive attacks share one segment. An Opportunity Attack is resolved inside
// the reactor's Reaction segment (applyReactionResponse), which this leaves alone.
void CombatEngine::recAttackSegment(const BattleMap& bm, const Attack& a)
{
    if (!ctx_.rec_->on()) return;
    const char* kind = (a.attack_slot == "bonus" || a.is_offhand) ? "Bonus Action" : "Action";
    ctx_.rec_->beginSegment(kind, a.attacker_idx, "Attack");
    ctx_.rec_->addSegmentTarget(a.target_idx);
    (void)bm;
}

AttackResult CombatEngine::executeAction(BattleMap& bm, const Attack& action)
{
    recAttackSegment(bm, action);
    InFlightAttack s;
    s.action = action;
    if (!determineAdvantage(bm, s)) { ctx_.rec_->clearPendingSources(); return s.r; }   // illegal/blocked attack (valid == false)
    // Auto/RL Shadowy Dodge (inline via the decider): the target's pre-roll Disadvantage reaction.
    if (decider_ && canShadowyDodge(bm, action.target_idx, action.attacker_idx)) {
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnAttackDeclared;
        ctx.reactor_idx = action.target_idx;
        ctx.source_idx  = action.attacker_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Shadowy Dodge (Disadvantage, then teleport)", "ShadowyDodge"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option == 0) takeShadowyDodge(bm, s);
    }
    rollInFlightAttack(bm, s);
    // Auto/RL OnD20Seen window (inline): nearby creatures may LOWER the roll (Bend Luck / Cutting
    // Words / Silvery Barbs) before it commits — runs BEFORE Shield so a lowered-to-miss attack opens
    // no Shield window (shouldOfferDefenderShield is gated on r.hit).
    maybeD20SeenInline(bm, action, s.r);
    // Auto/RL defender OnHit window (inline via the decider): Shield (negate) or Uncanny Dodge (halve).
    // applyAttackResult re-fetches the target's stats, so a Shield slot-spend/AC or the halved damage are
    // reflected (no stale-snapshot clobber).
    maybeDefenderOnHitInline(bm, action, s.r);
    // Auto/RL Glorious Defense bystander window (Oath of Glory L15): a nearby Glory paladin may add
    // +CHA AC to a hit ally within 10 ft, flipping the hit to a miss (and counter-attacking). Runs in
    // the same pre-damage window; no-ops if the self case above already negated the hit (r.hit false).
    maybeGloriousDefenseInline(bm, action, s.r);
    // Auto/RL Grave Domain Sentinel at Death's Door: a Grave cleric may halve a hit on itself or a
    // Bloodied ally (canceling a crit first). Same pre-damage window as Uncanny Dodge.
    maybeSentinelAtDeathsDoorInline(bm, action, s.w, s.r);
    // Auto/RL Psi Warrior Protective Field: reduce the hit on itself or an ally within 30 ft (5c.4).
    maybeProtectiveFieldInline(bm, action, s.r);
    // Auto/RL Abjurer Projected Ward: an ally's hit is soaked by the Abjurer's Arcane Ward (5c.5).
    maybeProjectedWardInline(bm, action, s.r);
    AttackResult r = applyAttackResult(bm, s);
    // Auto/RL Grave Domain Path to the Grave: a hit on a cursed creature (by the cleric or an ally it
    // can see) ends the curse for +cleric-level Radiant/Necrotic damage. Always taken in auto mode;
    // the GUI (no decider) prompts the cleric instead.
    if (decider_ && r.hit) {
        const int pc = pathToTheGraveCleric(bm, action.attacker_idx, action.target_idx);
        if (pc >= 0)
            (void)detonatePathToTheGrave(bm, pc, action.attacker_idx, action.target_idx,
                                         pathToTheGraveAutoRadiant(bm.getAgentStats(action.target_idx)), &r);
    }
    // Auto/RL Interception (OnAllyAttacked): a nearby ally with the Interception fighting style may
    // spend its reaction to reduce the damage this hit dealt (post-hit heal-back). On-hit only.
    maybeInterceptionInline(bm, action, r);
    // Auto/RL War Domain Guided Strike (OnMiss): a War Cleric may add +10 to turn the miss into a hit.
    // Runs BEFORE Riposte so a guided hit forecloses the defender's miss-reaction.
    maybeGuidedStrikeInline(bm, action, r);
    // Auto/RL Clockwork Restore Balance (OnMiss): a Clockwork ally may cancel Disadvantage on the
    // roller's missed attack (raise d20 → d20_primary), possibly turning the miss into a hit.
    maybeRestoreBalanceMissInline(bm, action, r);
    // Auto/RL Battle Master Riposte (OnMiss defender reaction). Runs AFTER the attack fully resolves,
    // so the riposte is a fresh top-level attack (no nesting). The reaction economy caps the chain:
    // a riposte-of-a-riposte is possible once each (both reactors spend their one reaction), then stops.
    maybeRiposteInline(bm, action, r);
    // Auto/RL Sentinel Guardian (OnAllyAttacked): a Sentinel adjacent to the attacker may counter-attack
    // it after it struck an ally. Runs last — it's a bystander's reaction and never alters this attack.
    maybeSentinelGuardInline(bm, action, r);
    // Auto/RL Soul of Vengeance (Oath of Vengeance L15): if the attacker is under a paladin's Vow of
    // Enmity, that paladin may make a melee counter-strike. Also a pure reaction; never alters this attack.
    maybeSoulOfVengeanceInline(bm, action, r);
    // Auto/RL Shadowy Dodge, second half: hit or miss, the Ranger may teleport up to 30 ft.
    if (decider_ && s.shadowy_dodge && bm.getAgentStats(action.target_idx).hp_cur > 0 &&
        !bm.getAgentConditions(action.target_idx).incapacitated) {
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::AfterAttack;
        ctx.reactor_idx = action.target_idx;
        ctx.source_idx  = action.attacker_idx;
        ctx.options     = shadowyDodgeTeleportOptions();
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option == 0 || resp.option == 1)
            shadowyDodgeFollowUp(bm, action.target_idx, resp.cell_col, resp.cell_row);
    }
    // Auto/RL Masterful Shots (Arcane Archer L18): a missed archer may move away and shoot back.
    if (decider_ && r.valid && !r.hit && canMasterfulShots(bm, action.target_idx, action.attacker_idx)) {
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::AfterAttack;
        ctx.reactor_idx = action.target_idx;
        ctx.source_idx  = action.attacker_idx;
        ctx.options     = masterfulShotsOptions();
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option >= 0 && resp.option < static_cast<int>(ctx.options.size()) &&
            ctx.options[static_cast<std::size_t>(resp.option)].kind == ReactionOption::Feature)
            (void)applyMasterfulShots(bm, action.target_idx, action.attacker_idx, resp.cell_col, resp.cell_row);
    }
    return r;
}

// ── applyAttackResult: phase B — apply the rolled attack's consequences (on-hit/on-miss rider
// eligibility, damage, concentration, conditions, downstate). Split from executeAction so a defender
// reaction (Shield) can fire between the roll and damage. Working
// stats/conditions are re-fetched fresh here, so a Shield cast in the window is reflected. ──────────
AttackResult CombatEngine::applyAttackResult(BattleMap& bm, InFlightAttack& s)
{
    const Attack& action = s.action;
    auto agents = bm.placedAgents();
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(action.attacker_idx)];
    const PlacedAgent& tgt_pt = agents[static_cast<std::size_t>(action.target_idx)];
    // `agents` is a live view: a push rider below (Crusher, Tavern Brawler) moves tgt_pt.origin.
    // Snapshot adjacency now so the automatic-crit check judges the range the attack was made at.
    const bool tgt_within_5ft_at_attack =
        footprintDistance(atk_pt.origin, atk_pt.agent->getSize(),
                          tgt_pt.origin, tgt_pt.agent->getSize()) <= 1;
    // Charger (D9): judged before any rider moves the target. Any attack ends the charge, hit or miss.
    const bool charged_at_attack = isChargeOn(bm, action.attacker_idx, action.target_idx);
    mv_.clearLastWalk(action.attacker_idx);
    Weapon w = s.w;
    AttackResult r = s.r;
    // The automatic on-hit riders (W2b): every gate below reads this, as the forecast does.
    const OnHitRiderSpec riders = buildOnHitRiderSpec(bm, action, w);
    // The choice riders a hit or miss offers (W3b1, T13): every *_available gate below reads this.
    const AttackOfferSpec offers = buildAttackOfferSpec(bm, action, w, s.can_use_brutal_strike);
    // E20: rider damage rolls below belong to this hit's attack roll; flat pieces go on its weapon roll.
    RecHitScope rec_hit(*ctx_.rec_, r.rec_attack_roll, r.rec_damage_roll, action.target_idx);
    bool adv = s.adv, dis = s.dis;
    const bool tgt_incapacitated_at_attack = s.tgt_incapacitated_at_attack;
    const bool tgt_unconscious_at_attack   = s.tgt_unconscious_at_attack;
    bool consume_vex = s.consume_vex, consume_sap = s.consume_sap;
    const bool consume_mocked = s.consume_mocked;
    bool consume_distracted = s.consume_distracted;
    bool attacker_was_hidden = s.attacker_was_hidden;
    int atk_sz = s.atk_sz, tgt_sz = s.tgt_sz;
    Agent::Stats atk_stats = bm.getAgentStats(action.attacker_idx);
    Agent::Stats tgt_stats = bm.getAgentStats(action.target_idx);
    const Agent::Conditions& atk_cond = atk_pt.agent->getConditions();
    const Agent::Conditions& tgt_cond = tgt_pt.agent->getConditions();

    // Beguiling Shot (D6): the archer attacking the creature it charmed ends the charm.
    endBeguilingCharm(bm, action.attacker_idx, action.target_idx);

    // Holy Aura (SP6): a Fiend or Undead that hits an affected creature with a melee attack roll
    // saves (CON, the aura caster's spell DC) or is Blinded until the end of its next turn. The DC
    // is read now, before damage can end the caster's concentration (and the aura with it).
    int holy_aura_dc = 0;
    if (r.hit && w.type == WeaponType::Melee && !s.was_thrown &&
        (atk_pt.agent->getStats().creatureTypeMask() &
         (CT_Fiend | CT_Undead))) {
        if (const ActiveSpellEffect* ha = rules::holyAuraOver(bm, action.target_idx))
            holy_aura_dc = rules::spellSaveDcFor(agents[static_cast<std::size_t>(ha->caster_idx)], ha->spell);
    }

    // ── Spend a limited-use / Recharge weapon ────────────────────────────
    // The attack has committed by the time we reach applyAttackResult (determineAdvantage already
    // gated availability), so the use is consumed whether it hits or misses — a breath weapon is
    // expended even if every target saves. N/day weapons decrement uses_remaining; recharge weapons
    // are marked expended (cleared by a d6 ≥ recharge_min at the owner's turn start in beginTurn).
    {
        auto used_weapons = bm.getAgentWeapons(action.attacker_idx);
        if (action.weapon_idx >= 0 &&
            action.weapon_idx < static_cast<int>(used_weapons.size())) {
            Weapon& uw = used_weapons[static_cast<std::size_t>(action.weapon_idx)];
            bool changed = false;
            if (uw.uses_max > 0) {
                uw.uses_remaining = std::max(0, uw.uses_remaining - 1);
                changed = true;
            }
            if (uw.recharge_min > 0) { uw.expended = true; changed = true; }
            if (changed) bm.setAgentWeapons(action.attacker_idx, used_weapons);
        }
    }

    // ── Spend a THROWN weapon: it leaves the hand and lands on the ground ────────────────
    // Like the limited-use spend above, this is unconditional once the attack commits: a javelin
    // is out of your hand whether it hits or misses. Unlike a thrown Item (a flask), a thrown
    // WEAPON is not destroyed — it becomes a MapItem on the target's cell, and anyone standing
    // there can pick it up again (BattleMap::pickUpItem). One copy is spent; when the last copy
    // of a bundle is thrown the slot is emptied (the same blank-slot sentinel the GUI's manual
    // "drop weapon" uses), so no attack is offered with a weapon that is no longer held. The slot
    // itself is kept so weapon indices stay stable for the rest of the turn (multiattack, Nick).
    if (s.was_thrown) {
        r.weapon_thrown = true;
        auto thrower_weapons = bm.getAgentWeapons(action.attacker_idx);
        if (action.weapon_idx >= 0 &&
            action.weapon_idx < static_cast<int>(thrower_weapons.size())) {
            Weapon& tw = thrower_weapons[static_cast<std::size_t>(action.weapon_idx)];

            if (tw.returns_after_throw) {
                // A Psychic Blade / returning weapon is back in hand before the throw is over:
                // nothing is spent and nothing hits the floor.
                log_("{} throws {} — it returns to their hand",
                     agentName(bm, action.attacker_idx), tw.name);
            } else {
                Weapon landed = tw;   // the copy that left the hand: one weapon, not the bundle
                landed.quantity = 1;
                r.thrown_item_id = bm.placeItem(tgt_pt.origin, landed, tw.sprite_path);

                tw.quantity = std::max(0, tw.quantity - 1);
                if (tw.quantity <= 0) {
                    log_("{} throws {} — their last one, and it now lies at {}'s feet",
                         agentName(bm, action.attacker_idx), tw.name,
                         agentName(bm, action.target_idx));
                    // The off-hand attack (bonus action, Dual Wielder, Nick) needs a weapon IN the
                    // off hand; the GUI drops the "Bonus Atk" button once it is gone. Say why.
                    if (tw.off_hand)
                        log_("{} has no off-hand weapon left — no off-hand attack until one is "
                             "picked up", agentName(bm, action.attacker_idx));
                    tw = Weapon{};    // blank slot: nothing left to swing or throw
                } else {
                    log_("{} throws {} — it lands at {}'s feet ({} left)",
                         agentName(bm, action.attacker_idx), tw.name,
                         agentName(bm, action.target_idx), tw.quantity);
                }
                bm.setAgentWeapons(action.attacker_idx, thrower_weapons);
            }
        }
    }

    // ── Bard College of Glamour — Unbreakable Majesty (L14) ──────────────
    // When the bard has an active majestic presence (Concentration window), any melee attack
    // that hits the bard is automatically negated (the attack is wasted). Per-turn gate prevents
    // multiple negations in one turn. Like Shield, this runs automatically with no reaction cost.
    // On a successful save vs the bard's spell save DC, trigger the success-rider TODO (Disadvantage
    // on next save vs the bard's spells).
    if (r.hit && w.type == WeaponType::Melee &&
        tgt_stats.majestic_presence_turns > 0 && !tgt_stats.majesty_checked_this_turn) {
        tgt_stats.majesty_checked_this_turn = true;
        bm.setAgentStats(action.target_idx, tgt_stats);

        // Save vs bard's spell save DC (CHA, to override the rider)
        const int dc = rules::spellSaveDcFromAbility(tgt_stats, SaveCha);
        RecRollScope rec_mp(*ctx_.rec_, "save", action.attacker_idx, action.target_idx, "Majestic Presence");   // Step 5d
        rec_mp.ability("CHA");
        const int atk_save_mod = saveModFor(bm, action.attacker_idx, SaveCha);
        const int atk_save_d20 = roll(20);
        const int atk_save_total = atk_save_d20 + atk_save_mod;
        const bool atk_saved = atk_save_total >= dc;
    rec_mp.d20(atk_save_total, dc, atk_saved ? "success" : "fail", false, atk_save_d20 == 1);

        r.hit = false;  // negate the attack (like Shield)

        if (!atk_saved) {
            // Failed save: TODO set majesty_disadv_save_vs rider for next spell save vs this bard
            log_("{}'s majestic presence causes {} to waste a melee attack (CHA save DC {}: rolled {} → "
                 "failed)", agentName(bm, action.target_idx), agentName(bm, action.attacker_idx),
                 dc, atk_save_total);
        } else {
            log_("{}'s majestic presence is resisted by {} (CHA save DC {}: rolled {} → succeeded; "
                 "TODO: Disadvantage on next save vs {}'s spells)", agentName(bm, action.target_idx),
                 agentName(bm, action.attacker_idx), dc, atk_save_total, agentName(bm, action.target_idx));
        }
    }

    // Set Brutal Strike flag if eligible and attack hits
    Agent::Conditions updated_atk_cond = atk_cond;
    if (r.hit && offers.brutal_strike) {
        updated_atk_cond.brutal_strike_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }
    // Reckless Attack (Barbarian L2+): a missed melee/thrown attack MAY be re-rolled recklessly.
    // It's a CHOICE — accepting grants enemies advantage vs you until your next turn — offered two
    // ways: the auto/RL driver consults the decider inline here (and re-resolves with advantage);
    // the GUI (no decider) instead sets a deferred flag and prompts, then calls applyRecklessReroll.
    // (Pre-declaring Reckless before the attack is the other entry point — handled by the
    // reckless_attack advantage at the top of resolveAttack.)
    // NOTE: the *attacker* can still change this attack's state here even after the defender's
    // window — a Reckless reroll re-resolves the attack (mutating `r` and setting reckless_attack).
    // This is intentional: a Shield-negated hit is a genuine miss the attacker may reroll (DM ruling).
    else if (!r.hit &&
             atk_stats.hasClass(CharacterClass::Barbarian) &&
             atk_stats.classLevel(CharacterClass::Barbarian) >= 2 &&
             !atk_cond.reckless_attack &&
             (w.type == WeaponType::Melee || w.thrown)) {
        if (decider_ && decider_->chooseReckless(RecklessCtx{action.attacker_idx})) {
            updated_atk_cond.reckless_attack = true;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
            adv = true;
            r = resolveAttack(w, *atk_pt.agent, *tgt_pt.agent, adv, dis, action.no_ability_damage,
                              &bm, action.target_idx);
            log_("{} attacks recklessly (reroll with advantage; attacks against them gain advantage)",
                 agentName(bm, action.attacker_idx));
        } else if (!decider_) {
            // Interactive (GUI): defer — flag it; the GUI prompts and calls apply_reckless_reroll.
            updated_atk_cond.reckless_reroll_available = true;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // Automatic critical hit: a hit against a Paralyzed or Unconscious target by an attacker within
    // 5 ft is a Critical Hit. Decided here, after the last re-resolution of the roll (Reckless above)
    // and before any rider runs, so every rider below sees the crit and doubles its dice (BT1), and
    // nothing a rider adds is lost to a late damage re-roll (BT2.0). Uses the pre-attack snapshots,
    // so a rider this attack applies (Cunning Strike Knock Out) or a push (Crusher) can't change it.
    // A crit canceled by Sentinel at Death's Door can't be re-promoted (its crit effects are void).
    const bool auto_crit = tgt_incapacitated_at_attack && tgt_within_5ft_at_attack &&
                           r.hit && !r.crit_canceled;
    if (auto_crit) {
        log_("Automatic critical hit: target is {} and within 5 feet",
             tgt_unconscious_at_attack ? "unconscious" : "paralyzed");
        if (!r.critical) {
            // Re-roll the weapon's own damage as a crit, keeping the flat extras resolveAttack added
            // after it (Rage, Combat Inspiration). The target's HP is untouched so far.
            std::vector<std::pair<std::string, int>> extras;
            int extra_sum = 0;
            for (const auto& kv : r.damage_breakdown)
                if (kv.first != "weapon") { extras.push_back(kv); extra_sum += kv.second; }
            r.critical = true;
            r.magic_damage_types.clear();
            r.physical_damage_types.clear();
            r.magic_damage_dealt.fill(0);
            rollDamage(w, atk_stats, tgt_stats, r, action.no_ability_damage, &bm, action.target_idx);
            ctx_.rec_->replaceHitDamage(ctx_.rec_->lastClosedRoll());   // E20: the crit's roll replaces it
            if (ctx_.rec_->on()) r.rec_damage_roll = ctx_.rec_->hitDamageRoll();
            ctx_.rec_->hitFlat("carried over", extra_sum);
            r.total_damage += extra_sum;
            for (auto& kv : extras) r.damage_breakdown.push_back(std::move(kv));
            const int overflow = std::max(0, r.total_damage - tgt_stats.temp_hp);
            r.hp_after    = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.target_down = (r.hp_after <= 0);
        }
    }

    // Heroic Inspiration (D11): a miss with the ★ held offers a reroll. Interactive only; the GUI
    // prompts and calls applyHeroicReroll. Set alongside any other miss offer; the GUI picks one.
    if (!r.hit && !decider_ && atk_stats.heroic_inspiration) {
        updated_atk_cond.heroic_reroll_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // Consume Rogue Steady Aim: it grants advantage on a single attack this turn.
    if (atk_cond.steady_aim) {
        updated_atk_cond.steady_aim = false;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // Consume Warrior of Shadow Shadow Step advantage: granted on the attack following Shadow Step.
    if (atk_cond.shadow_step_advantage) {
        updated_atk_cond.shadow_step_advantage = false;
        // Also consume bonus_reach_available (L11 Improved Shadow Step) if set
        updated_atk_cond.bonus_reach_available = false;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Rogue Sneak Attack / Cunning Strike eligibility ───────────────────
    // Once per turn, a hit with a Finesse or Ranged weapon qualifies for Sneak Attack when the
    // rogue lacks Disadvantage AND either (a) has Advantage, or (b) RAW: an ally of the rogue (an
    // enemy of the target) is within 5 ft of the target and isn't Incapacitated. Trigger (b) grants
    // NO advantage on the roll — it is only an alternative Sneak Attack qualifier. Like Brutal
    // Strike, the dice and any Cunning Strike rider are applied out of band via
    // applyCunningStrikeEffect() AFTER this attack fully resolves — so a rider that sets a condition
    // (e.g. Knock Out) can never leak into this attack's own post-resolution logic. Here we only
    // flag availability. (areAllies now provides the faction check the original TODO lacked.)
    if (r.hit && offers.sneak_attack && !dis) {
        bool qualifies = adv;
        if (!qualifies && offers.sneak_ally >= 0) {
            qualifies = true;
            log_("Sneak Attack enabled: {} is within 5 ft of the target", agentName(bm, offers.sneak_ally));
        }
        if (qualifies) {
            updated_atk_cond.cunning_strike_available = true;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── Monk Stunning Strike eligibility ────────────────────────────────────
    // Once per turn, on a hit with a Monk weapon or an Unarmed Strike (SRD 5.2, L5), a Monk may spend
    // 1 Focus Point to force a CON save. Applied out of band via applyStunningStrike. The engine has no
    // Simple/Martial category, so a Monk weapon is approximated as a melee weapon that is neither Heavy
    // nor two-handed (a Monk's Quarterstaff, Spear, Shortsword, Scimitar…).
    if (r.hit && offers.stunning_strike) {
        updated_atk_cond.stunning_strike_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Monk Warrior of the Open Hand rider eligibility ──────────────────────
    // Monks with Warrior of the Open Hand subclass can apply one of three riders to a
    // bonus-action Flurry of Blows hit (only on bonus-action attacks, not action attacks).
    // Riders: Knockdown (STR save or Prone), Push (5 ft), or Deny Reaction (1 FP each).
    if (r.hit && offers.open_hand_rider) {
        updated_atk_cond.open_hand_rider_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Monk Warrior of the Open Hand — Quivering Palm eligibility (L17) ──────
    // After ANY Unarmed Strike hit (action or bonus), an Open Hand monk may spend Focus Points to
    // plant Quivering Palm vibrations on the target as a delayed-trigger condition. The actual plant
    // (focus spend + condition setup) is applied out of band via plantQuiveringPalm(); here we only
    // flag availability so the GUI can offer it. Not gated once-per-turn — only one creature may be
    // affected at a time, which plantQuiveringPalm enforces by replacing any prior vibrations.
    if (r.hit && offers.quivering_palm) {
        updated_atk_cond.quivering_palm_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Monk Warrior of Mercy — Hand of Harm eligibility ─────────────────────
    // After an unarmed hit, a Mercy Monk (L3+) may spend 1 Focus Point to add Necrotic damage. Like the
    // other on-hit riders, the dice (and the L6 Poisoned rider) are applied out of band via
    // applyHandOfHarmEffect() AFTER this attack resolves. Below L11 it's once per turn; at L11 (Flurry of
    // Healing and Harm) the once-per-turn gate lifts (the effect itself enforces once-per-target).
    if (r.hit && offers.hand_of_harm) {
        updated_atk_cond.hand_of_harm_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Monk Warrior of the Elements — Elemental Attunement push/pull eligibility ──────────────
    // While Elemental Attunement is active, an unarmed hit lets the Monk push or pull the target 10 ft
    // (no save). The direction is a player choice, so the GUI offers it; we only flag availability here.
    if (r.hit && offers.elemental_attunement_move) {
        updated_atk_cond.elemental_attunement_move_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Battle Master Maneuver eligibility (on-hit) ───────────────────────────
    // On any hit, a Battle Master with Superiority Dice remaining can spend one die
    // for a Maneuver rider (Trip/Menacing/Pushing). Flagged here; applied out-of-band.
    if (r.hit && offers.maneuver) {
        updated_atk_cond.maneuver_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Battle Master Precision Attack eligibility (on-miss) ─────────────────
    // On a non-fumble miss, a Battle Master with Superiority Dice can spend one die
    // to add 1d8/d10 to the roll and potentially convert the miss to a hit.
    if (!r.hit && !r.fumble && offers.precision) {
        updated_atk_cond.maneuver_precision_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Battle Master Riposte eligibility (on-miss, DEFENDER reaction) ────────
    // When a MELEE attack misses, a Battle Master TARGET with a Superiority Die and its reaction free
    // may spend the die + reaction to make a melee attack back. Flagged on the TARGET (the reactor),
    // not the attacker. The GUI prompts (deferred-flag path); the auto/RL inline window is
    // maybeRiposteInline, called from executeAction after this returns. canRiposte is the single
    // eligibility gate (BattleMaster + die + reaction + alive + melee weapon + attacker in reach).
    if (!r.hit && w.type == WeaponType::Melee && canRiposte(bm, action.target_idx, action.attacker_idx)) {
        Agent::Conditions tdef = bm.getAgentConditions(action.target_idx);
        tdef.riposte_available = true;
        bm.setAgentConditions(action.target_idx, tdef);
    }

    // ── Wild Heart L14 Ram — Prone on melee hit ───────────────────────────────
    // While raging with the Ram power, a melee hit knocks a Large-or-smaller creature Prone (no save).
    // getSize() footprint: Medium/Small=1, Large=2, Huge=3, Gargantuan=4 → Large-or-smaller is <= 2.
    if (r.hit && !r.target_down && offers.ram_prone) {
        if (!bm.getAgentConditions(action.target_idx).prone) {
            applyProne(bm, action.target_idx, action.attacker_idx);   // records condition_on
            if (bm.getAgentConditions(action.target_idx).prone)
                log_("{} is knocked Prone (Ram)", agentName(bm, action.target_idx));
        }
    }

    // ── Berserker L10 Retaliation eligibility (DEFENDER reaction) ─────────────
    // When a creature within 5 ft damages the Berserker, they may spend their reaction to make one
    // melee weapon attack back. Flagged on the TARGET (the reactor); the GUI prompts and calls
    // apply_retaliation. Gated: r.hit (damage dealt), attacker adjacent, reaction free, melee weapon free.
    if (r.hit && r.total_damage > 0 &&
        tgt_stats.hasClass(CharacterClass::Barbarian) &&
        tgt_stats.barbarian_subclass == BerserkerPath &&
        tgt_stats.classLevel(CharacterClass::Barbarian) >= 10 &&
        canTakeReaction(tgt_cond) && !tgt_cond.retaliation_available &&
        footprintDistance(atk_pt.origin, atk_sz, tgt_pt.origin, tgt_sz) <= 1 &&
        riposteWeaponIdx(bm, action.target_idx) >= 0) {
        Agent::Conditions tdef = bm.getAgentConditions(action.target_idx);
        tdef.retaliation_available  = true;
        tdef.retaliation_target_idx = action.attacker_idx;
        bm.setAgentConditions(action.target_idx, tdef);
    }

    // ── Cleric Blessed Strikes — Divine Strike eligibility ────────────────
    // L7+ Clerics who chose Divine Strike can, once per turn, add Necrotic/Radiant to a weapon
    // hit. Like Brutal/Cunning Strike, the extra die is applied out of band (applyDivineStrikeEffect).
    if (r.hit && atk_stats.hasClass(CharacterClass::Cleric) &&
        atk_stats.classLevel(CharacterClass::Cleric) >= 7 &&
        atk_stats.blessed_strike == BlessedStrikeDivineStrike &&
        !atk_cond.divine_strike_used) {
        updated_atk_cond.divine_strike_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Psi Warrior Psionic Strike eligibility (on-hit) ───────────────────
    // L3+ Psi Warriors can, once per turn, spend one Psionic Energy die to add Force damage to a
    // hit (die roll + INT mod). Applied out of band via applyPsionicStrikeEffect.
    if (r.hit && offers.psionic_strike) {
        updated_atk_cond.psionic_strike_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Arcane Archer Arcane Shot eligibility (on a ranged weapon hit) ────
    // D1: any ranged weapon attack qualifies (a thrown weapon included; no Ammunition model). Once
    // per turn, with a use left and at least one on-hit option known. Applied out of band via
    // applyArcaneShot after the GUI asks which option.
    // The flag is per attack: an attack that doesn't qualify clears a skipped earlier offer.
    if (atk_stats.fighter_subclass == ArcaneArcherPath) {
        bool qualifies = false;
        if (r.hit && ((w.type == WeaponType::Ranged) || s.was_thrown) &&
            atk_stats.classLevel(CharacterClass::Fighter) >= 3 && !atk_cond.arcane_shot_used) {
            const Resource* au = atk_stats.getResource("Arcane Shot");
            const bool knows_on_hit =
                atk_stats.knowsArcaneShot(ArcaneShotBanishing) || atk_stats.knowsArcaneShot(ArcaneShotBeguiling) ||
                atk_stats.knowsArcaneShot(ArcaneShotBursting)  || atk_stats.knowsArcaneShot(ArcaneShotGrasping) ||
                atk_stats.knowsArcaneShot(ArcaneShotShadow);
            qualifies = au && au->current > 0 && knows_on_hit;
        }
        if (qualifies != updated_atk_cond.arcane_shot_available) {
            updated_atk_cond.arcane_shot_available = qualifies;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── College of Whispers Psychic Blades eligibility (on a weapon hit) ──
    // L3+ Whispers Bards can spend one Bardic Inspiration use to add psychic dice to a weapon hit,
    // once per round and only on their own turn (so never on an Opportunity Attack). Unarmed Strikes
    // are not weapon attacks. Applied out of band via applyPsychicBlades after the GUI asks. Per
    // attack, like Arcane Shot: an attack that doesn't qualify clears a skipped earlier offer.
    if (atk_stats.bard_subclass == WhispersPath) {
        bool qualifies = false;
        if (r.hit && atk_stats.classLevel(CharacterClass::Bard) >= 3 && !atk_cond.psychic_blades_used &&
            w.name != "Unarmed" && w.name != "MonkUnarmed" && !action.opportunity &&
            (ctx_.turn_agent_idx_ < 0 || ctx_.turn_agent_idx_ == action.attacker_idx)) {
            const Resource* bi = atk_stats.getResource("Bardic Inspiration");
            qualifies = bi && bi->current > 0;
        }
        if (qualifies != updated_atk_cond.psychic_blades_available) {
            updated_atk_cond.psychic_blades_available = qualifies;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── Arcane Archer Curving Shot eligibility (on a ranged weapon miss, L7) ──
    // A miss with a Ranged weapon (not a thrown one: it already lies at the first target) lets the
    // archer spend the Bonus Action to reroll against another creature (applyCurvingShot). Per
    // attack, like Arcane Shot: an attack that doesn't qualify clears a skipped earlier offer.
    if (atk_stats.fighter_subclass == ArcaneArcherPath) {
        const bool qualifies = !r.hit && w.type == WeaponType::Ranged && !s.was_thrown &&
            atk_stats.classLevel(CharacterClass::Fighter) >= 7 && hasBonusAction(bm, action.attacker_idx) &&
            !curvingShotTargets(bm, action.attacker_idx, action.target_idx, action.weapon_idx).empty();
        if (qualifies != updated_atk_cond.curving_shot_available) {
            updated_atk_cond.curving_shot_available = qualifies;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── Grappler feat — Punch-and-Grab eligibility (on an Unarmed-Strike hit) ─
    // After hitting with an Unarmed Strike as part of the Attack action (not a bonus-action strike), a
    // Grappler may ALSO attempt a Grapple this attack (normally one or the other), once per turn. Flagged
    // for the GUI (which offers it and calls applyPunchAndGrab → resolveGrapple); the grapple itself runs
    // through the shared resolveGrapple core. attack_slot is set by Python ("action"/"bonus"); an empty
    // slot (internal callers / tests) is treated as the Attack action.
    if (r.hit && atk_stats.hasFeat("Grappler") &&
        (w.name == "Unarmed" || w.name == "MonkUnarmed") &&
        action.attack_slot != "bonus" && !atk_cond.grappler_punch_grab_used) {
        updated_atk_cond.grappler_punch_grab_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }
    // ── Lupin Feral Pounce (MORE_SPECIES_PLAN.md D9) — a Shove on an Unarmed-Strike hit ─
    // Same gates as Punch-and-Grab (the Attack action, once per turn), and on the Lupin's own turn.
    // The GUI offers it (riders.offer_feral_pounce → applyFeralPounce → executeShove).
    if (r.hit && atk_stats.hasFeralPounce() &&
        (w.name == "Unarmed" || w.name == "MonkUnarmed") && !action.opportunity &&
        action.attack_slot != "bonus" && !atk_cond.feral_pounce_used &&
        (ctx_.turn_agent_idx_ < 0 || ctx_.turn_agent_idx_ == action.attacker_idx)) {
        updated_atk_cond.feral_pounce_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }
    // ── Shield Master Shield Bash (ADDRESSING_OPEN_ITEMS.md D3) — on a melee-weapon hit ─
    // A hit with a Melee weapon (not thrown, not an Unarmed Strike) on a creature within 5 ft, as part
    // of the Attack action on the holder's own turn, with a Shield held; once per turn. The GUI offers
    // it (riders.offer_shield_bash → applyShieldBash); the NpcDriver takes it (autoShieldBash). Each
    // attack replaces the offer, so an unanswered one never rides a later swing.
    if (atk_stats.hasFeat("Shield Master")) {
        const bool qualifies = r.hit && offers.shield_bash && !s.was_thrown;
        if (qualifies || updated_atk_cond.shield_bash_available) {
            updated_atk_cond.shield_bash_available = qualifies;
            updated_atk_cond.shield_bash_target    = qualifies ? action.target_idx : -1;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── Charger Charge Attack (ADDRESSING_OPEN_ITEMS.md D9) — on a melee hit after a charge ─
    // A hit with a melee attack roll (a Melee weapon not thrown, or an Unarmed Strike) as part of the
    // Attack action on the charger's own turn, right after a straight 10-ft+ approach to this target;
    // once per turn. The GUI offers +1d8 / Push / Skip (riders.offer_charge_attack → applyChargeAttack);
    // the NpcDriver takes +1d8 (autoChargeAttack). Each attack replaces the offer.
    if (atk_stats.hasFeat("Charger")) {
        const bool qualifies = r.hit && charged_at_attack && !s.was_thrown &&
            (w.type == WeaponType::Melee || w.name == "Unarmed" || w.name == "MonkUnarmed") &&
            !action.opportunity && action.attack_slot != "bonus" && !atk_cond.charge_attack_used &&
            (ctx_.turn_agent_idx_ < 0 || ctx_.turn_agent_idx_ == action.attacker_idx);
        if (qualifies || updated_atk_cond.charge_attack_available) {
            updated_atk_cond.charge_attack_available = qualifies;
            updated_atk_cond.charge_attack_target    = qualifies ? action.target_idx : -1;
            updated_atk_cond.charge_attack_crit      = qualifies && r.critical;
            updated_atk_cond.charge_attack_phys      = qualifies && !r.physical_damage_types.empty()
                ? static_cast<int>(r.physical_damage_types.front()) : -1;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── Paladin Divine Smite eligibility (on a melee/unarmed hit) ─────────
    // After hitting with a melee weapon or Unarmed Strike, a Paladin may spend a spell slot as
    // a Bonus Action to add Radiant damage (applied out of band via applyDivineSmiteEffect; the
    // GUI offers a slot-level choice). Gated on: a free bonus action, no leveled spell already
    // cast this turn (the bonus-action-spell interlock), not already smited this turn, and at
    // least one spell slot available. (A L1 Paladin has no slots, so the slot check gates it.)
    if (r.hit && offers.divine_smite) {
        updated_atk_cond.divine_smite_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Warlock Eldritch Smite eligibility (on a pact-weapon hit) ─────────
    // L5+ Warlock with Pact of the Blade (13) + Eldritch Smite (15) may, once per turn, expend a
    // Pact Magic spell slot as a Bonus Action to add (slot+1)d8 Force + knock Prone. Like Divine
    // Smite: gated on a free bonus action, a pact slot, and no leveled spell already this turn.
    // Applied out of band via applyEldritchSmiteEffect (GUI offer / auto path).
    if (r.hit && offers.eldritch_smite) {
        updated_atk_cond.eldritch_smite_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Fiend Warlock L14 — Hurl Through Hell eligibility (on an attack-roll hit) ──
    // Once per turn (any turn) on a hit, if the use is left or a Pact slot can restore it, and the
    // target is still up and not already banished. Applied out of band via applyHurlThroughHell
    // (GUI offer, after Eldritch Smite on the same hit).
    updated_atk_cond.hurl_through_hell_available = offers.hurl_through_hell && r.hit && !r.target_down;
    bm.setAgentConditions(action.attacker_idx, updated_atk_cond);

    // ── Eldritch Knight — Eldritch Strike (on a weapon hit) ───────────────
    // L10+ EK: hitting a creature with a weapon gives it disadvantage on its next saving throw
    // against a spell the EK casts. Tag the target with the EK's index; the save site (executeSpell)
    // consumes it. RAW window ("before the end of your next turn") is simplified to one-shot.
    if (r.hit && atk_stats.hasClass(CharacterClass::Fighter) &&
        atk_stats.fighter_subclass == EldritchKnightPath && atk_stats.classLevel(CharacterClass::Fighter) >= 10) {
        Agent::Conditions tcond = bm.getAgentConditions(action.target_idx);
        tcond.eldritch_strike_by = action.attacker_idx;
        bm.setAgentConditions(action.target_idx, tcond);
    }

    // ── Boon of Combat Prowess — Peerless Aim eligibility (on a miss) ─────
    // A PC boon-holder who just missed can turn the miss into a hit (once/turn). Flag it for the GUI
    // (which offers the choice and calls applyPeerlessAim). NPCs don't use this flag — maybePeerlessAim
    // already auto-promoted their miss at roll time. Any miss qualifies (RAW has no natural-1 exception).
    if (!r.hit && !atk_stats.is_npc && canPeerlessAim(bm, action.attacker_idx)) {
        updated_atk_cond.peerless_aim_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── War Domain — Guided Strike eligibility (on a miss) ────────────────
    // A missed attack (not a natural 1) can be nudged to a hit by a War Cleric L3+ spending Channel
    // Divinity — the attacker themselves, or an ally within 30 ft (who pays a Reaction). Flag it for the
    // GUI (which offers the choice and calls applyGuidedStrike); the auto/RL path uses the OnMiss window
    // (maybeGuidedStrikeInline) with the same canGuidedStrike gate.
    if (!r.hit && !r.fumble) {
        for (int c = 0; c < static_cast<int>(agents.size()); ++c) {
            if (canGuidedStrike(bm, action, c)) {
                updated_atk_cond.guided_strike_available = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                break;
            }
        }
    }

    // ── Clockwork Restore Balance eligibility (disadvantaged miss) ────────
    // A miss that was rolled at Disadvantage (and where the first die was the higher one) can have its
    // Disadvantage cancelled by a Clockwork Sorcerer ally within 60 ft, raising d20 → d20_primary.
    // Flag it for the GUI (which offers it and calls applyRestoreBalanceMissToAttack); the auto/RL path
    // uses the OnMiss window (maybeRestoreBalanceMissInline) with the same canRestoreBalanceMiss gate.
    if (!r.hit) {
        for (int c = 0; c < static_cast<int>(agents.size()); ++c) {
            if (canRestoreBalanceMiss(bm, c, action.attacker_idx, r)) {
                updated_atk_cond.restore_balance_miss_available = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                break;
            }
        }
    }

    // ── Sentinel feat — Guardian eligibility (OnAllyAttacked) ─────────────
    // After ANY attack (hit or miss) against a creature other than themselves, a Sentinel adjacent to
    // the attacker may spend their reaction to make a melee attack back. Flagged on the ATTACKER for the
    // GUI (which scans for the eligible Sentinel and calls applySentinelGuard); the auto/RL path uses
    // the OnAllyAttacked window (maybeSentinelGuardInline) with the same canSentinelGuard gate. Skipped
    // while a guard counter-attack is itself resolving (a guard does not provoke its own guard).
    if (!ctx_.resolving_sentinel_guard_) {
        for (int g = 0; g < static_cast<int>(agents.size()); ++g) {
            if (canSentinelGuard(bm, action, g)) {
                updated_atk_cond.sentinel_guard_available = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                break;
            }
        }
    }

    // ── Paladin Oath of Vengeance — Soul of Vengeance eligibility (OnAllyAttacked-style) ──
    // After ANY attack (hit or miss) by a creature under a paladin's Vow of Enmity, that L15+
    // Vengeance paladin may spend its reaction for a melee counter-strike. Flagged on the ATTACKER
    // for the GUI (which scans via canSoulOfVengeance + applySoulOfVengeance); the auto/RL path uses
    // maybeSoulOfVengeanceInline. Skipped while a reaction counter-strike is itself resolving.
    if (!ctx_.resolving_sentinel_guard_) {
        for (int p = 0; p < static_cast<int>(agents.size()); ++p) {
            if (canSoulOfVengeance(bm, action, p)) {
                updated_atk_cond.soul_of_vengeance_available = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                break;
            }
        }
    }

    // (Rogue Uncanny Dodge — the target's damage-halving reaction — now fires in the OnHit defender
    // window before this finalize: applyUncannyDodge via maybeDefenderOnHitInline (auto/RL) or the
    // advanceAttack suspend (GUI), so r.total_damage already reflects it here.)

    // Savage Attacker (Origin feat): once per turn, reroll the weapon's damage dice and
    // keep the better roll. resolveAttack already rolled damage once (recorded as the
    // "weapon" entry in r.damage_breakdown); we reroll a fresh weapon-damage total and, if
    // higher, fold the delta into r.total_damage. Flat riders (Rage, etc.) are added equally
    // to both rolls, so comparing only the weapon portion picks the correct better roll.
    if (r.hit && riders.savage) {
        int orig_weapon = 0;
        for (const auto& kv : r.damage_breakdown)
            if (kv.first == "weapon") { orig_weapon = kv.second; break; }
        AttackResult alt;
        alt.critical = r.critical;   // preserve crit (doubles the dice in rollDamage)
        rollDamage(w, atk_stats, tgt_stats, alt, action.no_ability_damage);
        const bool savage_kept = alt.total_damage > orig_weapon;
        if (RecRoll* rr = ctx_.rec_->roll(ctx_.rec_->lastClosedRoll()); rr && rr->kind == "damage") {
            rr->label = "Savage Attacker";              // E20: the reroll, kept or not
            rr->result = savage_kept ? "kept" : "not kept";
        }
        if (savage_kept) {
            ctx_.rec_->hitFlat("Savage Attacker", alt.total_damage - orig_weapon);
            r.total_damage += (alt.total_damage - orig_weapon);
            for (auto& kv : r.damage_breakdown)
                if (kv.first == "weapon") { kv.second = alt.total_damage; break; }
            r.dice_results = alt.dice_results;
            log_("{}: Savage Attacker rerolls damage ({} → {})",
                 agentName(bm, action.attacker_idx), orig_weapon, alt.total_damage);
        } else {
            log_("{}: Savage Attacker reroll not better ({} vs {}) — keeps original",
                 agentName(bm, action.attacker_idx), alt.total_damage, orig_weapon);
        }
        updated_atk_cond.savage_attacker_used_this_turn = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── General feats — damage-affecting on-hit riders (folded into r.total_damage
    //    before the single base-damage application below). ────────────────────────
    {
        auto deals_phys = [&](PhysicalDamage_t t) {
            return std::find(r.physical_damage_types.begin(), r.physical_damage_types.end(), t)
                   != r.physical_damage_types.end();
        };
        auto weapon_phys_die = [&](PhysicalDamage_t t) -> int {
            for (const auto& pr : w.physicalDamageRolls) if (pr.type == t) return pr.die_size;
            return 0;
        };
        auto bump_weapon_breakdown = [&](int delta) {
            for (auto& kv : r.damage_breakdown)
                if (kv.first == "weapon") { kv.second = std::max(0, kv.second + delta); return; }
        };

        // Boon of Irresistible Offense — Overwhelming Strike: on a natural 20, deal extra damage
        // equal to the FULL ability score the boon boosted (STR or DEX, not the modifier), of the
        // attack's damage type. Gated on the natural die, not r.critical (an expanded crit range
        // must not qualify). Scaled by the target's effective multiplier for that type (the boon's
        // own Overcome Defenses already lifts B/P/S Resistance for this attacker).
        if (r.hit && r.d20 == 20 && atk_stats.hasFeat("Boon of Irresistible Offense")) {
            const int score = (atk_stats.irresistible_offense_ability == 1)
                                  ? atk_stats.dex : atk_stats.str;
            float mult = 1.0f;
            if (!r.physical_damage_types.empty())
                mult = effectivePhysicalDamageMult(atk_stats, tgt_stats, r.physical_damage_types.front());
            else if (!r.magic_damage_types.empty())
                mult = effectiveMagicDamageMult(atk_stats, tgt_stats, r.magic_damage_types.front(), false);
            const int extra = std::max(0, static_cast<int>(static_cast<float>(score) * mult));
            if (extra > 0) {
                r.total_damage += extra;
                r.damage_breakdown.push_back({"Overwhelming Strike", extra});
                ctx_.rec_->hitFlat("Overwhelming Strike", extra);
                log_("{}: Overwhelming Strike adds +{} damage (natural 20)",
                     agentName(bm, action.attacker_idx), extra);
            }
        }

        // Great Weapon Master — Heavy Weapon Mastery: a hit with a Heavy melee weapon as part of
        // the Attack action deals +PB extra damage (every qualifying hit, not once/turn).
        if (r.hit && riders.gwm > 0) {
            int pb = riders.gwm;
            r.total_damage += pb;
            r.damage_breakdown.push_back({"GWM", pb});
            ctx_.rec_->hitFlat("Great Weapon Master", pb);
            log_("{}: Great Weapon Master adds +{} damage (Heavy weapon)",
                 agentName(bm, action.attacker_idx), pb);
        }

        // Dueling fighting style: +2 damage when wielding a one-handed melee weapon and no
        // other weapon. A Shield does not count; empty slots (no damage dice) don't count.
        if (r.hit && riders.dueling > 0) {
            {
                r.total_damage += 2;
                r.damage_breakdown.push_back({"Dueling", 2});
                ctx_.rec_->hitFlat("Dueling", 2);
                log_("{}: Dueling adds +2 damage", agentName(bm, action.attacker_idx));
            }
        }

        // Thrown Weapon Fighting style: +2 damage on a hit with a thrown weapon.
        if (r.hit && riders.thrown_style > 0) {
            r.total_damage += 2;
            r.damage_breakdown.push_back({"Thrown Weapon Fighting", 2});
            ctx_.rec_->hitFlat("Thrown Weapon Fighting", 2);
            log_("{}: Thrown Weapon Fighting adds +2 damage",
                 agentName(bm, action.attacker_idx));
        }

        // Piercer — Puncture: once per turn, reroll one of the attack's damage dice and use the
        // new roll. A rational user rerolls the lowest die, so we reroll min(dice) using the
        // weapon's Piercing die size (target's Piercing multiplier applied to the delta).
        if (r.hit && atk_stats.hasFeat("Piercer") && !atk_cond.piercer_reroll_used_this_turn &&
            deals_phys(Piercing) && !r.dice_results.empty()) {
            int die = weapon_phys_die(Piercing);
            if (die > 0) {
                auto it = std::min_element(r.dice_results.begin(), r.dice_results.end());
                RecRollScope rec_pz(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Piercer");   // Step 5d (a reroll)
                int oldv = *it, newv = roll(die);
                float mult = effectivePhysicalDamageMult(atk_stats, tgt_stats, Piercing);
                int delta = static_cast<int>(static_cast<float>(newv - oldv) * mult);
                rec_pz.total(delta);                        // E20: the reroll counts as its change
                rec_pz.modifier("replaced die", -oldv);
                *it = newv;
                r.total_damage = std::max(0, r.total_damage + delta);
                bump_weapon_breakdown(delta);
                updated_atk_cond.piercer_reroll_used_this_turn = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                log_("{}: Piercer rerolls a Piercing die ({} → {})",
                     agentName(bm, action.attacker_idx), oldv, newv);
            }
        }

        // Piercer — Enhanced Critical: on a Piercing critical hit, roll one extra Piercing die.
        if (r.hit && r.critical && atk_stats.hasFeat("Piercer") && deals_phys(Piercing)) {
            int die = weapon_phys_die(Piercing);
            if (die > 0) {
                float mult = effectivePhysicalDamageMult(atk_stats, tgt_stats, Piercing);
                RecRollScope rec_pc(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Piercer");   // Step 5d
                int extra = static_cast<int>(static_cast<float>(roll(die)) * mult);
                r.total_damage += extra;
                bump_weapon_breakdown(extra);
                log_("{}: Piercer crit adds an extra Piercing die ({})",
                     agentName(bm, action.attacker_idx), extra);
            }
        }
    }

    // Heavy Armor Master (general feat) — while wearing Heavy armor, Bludgeoning, Piercing, and
    // Slashing damage taken from an attack is reduced by the wearer's Proficiency Bonus. Heavy armor
    // is detected by an equipped piece with a 0 DEX cap (Plate / Chain Mail / Mithral Plate).
    // Approximation: the −PB is taken off r.total_damage when the attack dealt any B/P/S type; on a
    // mixed physical+magical hit this can trim the magical part too. Weapon-attack path only (spell
    // attacks that deal B/P/S are not covered — see known_limitations.md).
    if (r.hit && r.total_damage > 0 && riders.ham > 0 && !r.physical_damage_types.empty()) {
        {
            int pb = riders.ham;
            int reduced = std::min(pb, r.total_damage);
            r.total_damage -= reduced;
            ctx_.rec_->hitFlat("Heavy Armor Master", -reduced);
            log_("{}: Heavy Armor Master reduces damage by {} (B/P/S in Heavy armor)",
                 agentName(bm, action.target_idx), reduced);
        }
    }

    // Apply base attack damage to the target's working stats. resolveAttack now
    // computes damage but does not mutate HP, so the single source of truth is
    // applied here (and persisted once via setAgentStats below). Subsequent
    // class effects (Divine Fury) adjust tgt_stats further.
    if (r.hit) {
        // Bastion of Law ward (Clockwork L6) soaks damage before temp HP / hp_cur.
        int dmg = applyBastionWard(bm, action.target_idx, tgt_stats, r.total_damage);
        int overflow = std::max(0, dmg - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - dmg);
        tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after    = tgt_stats.hp_cur;
        r.target_down = (r.hp_after <= 0);
    }

    // Tavern Brawler (Origin feat) — Push: on an Unarmed-Strike hit, shove the target 5 ft
    // straight away from you (once per turn). Reuses the forced-movement primitive shared
    // by Weapon Mastery Push and shove riders.
    if (r.hit && rules::isUnarmedStrike(w) && atk_stats.hasFeat("Tavern Brawler") &&
        !atk_cond.tavern_brawler_push_used_this_turn) {
        int cells = bm.forceMoveAgent(action.target_idx, atk_pt.origin, 5);
        if (cells > 0)
            log_("{}: Tavern Brawler pushes {} 5 ft", agentName(bm, action.attacker_idx),
                 agentName(bm, action.target_idx));
        updated_atk_cond.tavern_brawler_push_used_this_turn = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── General feats — non-damage on-hit riders (after damage is applied). ──────
    {
        auto deals_phys = [&](PhysicalDamage_t t) {
            return std::find(r.physical_damage_types.begin(), r.physical_damage_types.end(), t)
                   != r.physical_damage_types.end();
        };

        // Crusher — Push: once per turn, a Bludgeoning hit shoves the target 5 ft to an unoccupied
        // space if it is no more than one size larger than you. Enhanced Critical: a Bludgeoning
        // crit marks the target so attack rolls against it have Advantage until your next turn.
        if (r.hit && atk_stats.hasFeat("Crusher") && deals_phys(Bludgeoning)) {
            if (!atk_cond.crusher_push_used_this_turn && tgt_sz <= atk_sz + 1) {
                int cells = bm.forceMoveAgent(action.target_idx, atk_pt.origin, 5);
                if (cells > 0)
                    log_("{}: Crusher pushes {} 5 ft", agentName(bm, action.attacker_idx),
                         agentName(bm, action.target_idx));
                updated_atk_cond.crusher_push_used_this_turn = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
            }
            if (r.critical) {
                Agent::Conditions tc = bm.getAgentConditions(action.target_idx);
                tc.crusher_marked = true;
                tc.crusher_marked_by = action.attacker_idx;
                bm.setAgentConditions(action.target_idx, tc);
                log_("{}: Crusher crit — attacks against {} have Advantage until {}'s next turn",
                     agentName(bm, action.attacker_idx), agentName(bm, action.target_idx),
                     agentName(bm, action.attacker_idx));
            }
        }

        // Slasher — Hamstring: once per turn, a Slashing hit reduces the target's Speed by 10 ft
        // until the start of your next turn (reuses the Weapon Mastery `slowed` flag). Enhanced
        // Critical: a Slashing crit marks the target so ITS attack rolls have Disadvantage until
        // your next turn.
        if (r.hit && atk_stats.hasFeat("Slasher") && deals_phys(Slashing)) {
            Agent::Conditions tc = bm.getAgentConditions(action.target_idx);
            bool dirty = false;
            if (!atk_cond.slasher_slow_used_this_turn) {
                tc.slowed = true; dirty = true;
                updated_atk_cond.slasher_slow_used_this_turn = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                log_("{}: Slasher reduces {}'s Speed by 10 ft", agentName(bm, action.attacker_idx),
                     agentName(bm, action.target_idx));
            }
            if (r.critical) {
                tc.slasher_marked = true;
                tc.slasher_marked_by = action.attacker_idx;
                dirty = true;
                log_("{}: Slasher crit — {} has Disadvantage on attacks until {}'s next turn",
                     agentName(bm, action.attacker_idx), agentName(bm, action.target_idx),
                     agentName(bm, action.attacker_idx));
            }
            if (dirty) bm.setAgentConditions(action.target_idx, tc);
        }
    }

    // Zealot Divine Fury: add extra 1d6 + floor(level/2) Necrotic damage on first hit when Raging
    if (r.hit && riders.divine_fury) {

        // Roll 1d6 + floor(level/2)
        RecRollScope rec_df(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Divine Fury");   // Step 5d
        int divine_fury_bonus = roll(6) + (atk_stats.classLevel(CharacterClass::Barbarian) / 2);
        if (r.critical && !r.crit_canceled) divine_fury_bonus += roll(6);   // a crit doubles the die
        rec_df.modifier("half Barbarian level", atk_stats.classLevel(CharacterClass::Barbarian) / 2);
        rec_df.total(divine_fury_bonus);           // E20

        r.total_damage += divine_fury_bonus;
        r.damage_breakdown.push_back({"divine fury", divine_fury_bonus});
        // Update target HP with the additional damage
        int overflow = std::max(0, divine_fury_bonus - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - divine_fury_bonus);
        tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after = tgt_stats.hp_cur;
        r.target_down = (r.hp_after <= 0);

        // Mark Divine Fury as used this turn
        updated_atk_cond.zealot_divine_fury_used = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);

        //log_("Zealot Divine Fury: added 1d6 + {} = {} damage", atk_stats.classLevel(CharacterClass::Barbarian) / 2, divine_fury_bonus);
    }

    // Berserker Frenzy bonus: add extra Nd6, where N is the rage damage bonus
    if (r.hit && riders.frenzy) {

        // Roll 1d6 + floor(level/2)
        int berserker_frenzy_bonus = 0;
    RecRollScope rec_bf(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Frenzy");   // Step 5d

	const int frenzy_dice = getRageDamageBonus(atk_stats.classLevel(CharacterClass::Barbarian)) * ((r.critical && !r.crit_canceled) ? 2 : 1);   // crit doubles
	for ( int irage_bonus = 0; irage_bonus < frenzy_dice; ++irage_bonus ){
	  berserker_frenzy_bonus += roll(6);
	}

        r.total_damage += berserker_frenzy_bonus;
        r.damage_breakdown.push_back({"frenzy", berserker_frenzy_bonus});
        // Update target HP with the additional damage
        int overflow = std::max(0, berserker_frenzy_bonus - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - berserker_frenzy_bonus);
        tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after = tgt_stats.hp_cur;
        r.target_down = (r.hp_after <= 0);

        // Mark Divine Fury as used this turn
        updated_atk_cond.berserker_frenzy_used = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Hunter's Mark / Hex marked-target rider — AUTOMATIC ───────────────
    // Generic "marked target" on-hit bonus damage. When the attacker has an active mark
    // (hunters_mark_target, set when Hunter's Mark or Hex resolves) and this attack-roll hit
    // lands on that target, add the rider dice (Hunter's Mark = 1d6 Force; Foe Slayer L20 → d10;
    // Hex = 1d6 Necrotic on Warlocks via the same fields). Applies on EVERY hit with an attack
    // roll (no once-per-turn flag), matching RAW. Must run AFTER the base-damage application so
    // it adds to the already-decremented tgt_stats. Spell-attack marks are deferred (this site
    // covers weapon attack rolls, the Ranger's primary use).
    if (const MarkRiderSpec hm = (r.hit && riders.mark)
                                     ? buildMarkRiderSpec(atk_stats, tgt_stats, action.target_idx,
                                                          r.critical && !r.crit_canceled)
                                     : MarkRiderSpec{};
        hm.applies) {
        const int type = hm.type;
        int raw = 0;
        RecRollScope rec_hm(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Hunter's Mark");   // Step 5d
        for (int i = 0; i < hm.num_dice; ++i)
            raw += roll(hm.die_size);
        const int hm_damage = static_cast<int>(static_cast<float>(raw) * hm.mult);
        rec_hm.total(hm_damage);                   // E20: after the target's multiplier

        r.total_damage += hm_damage;
        r.damage_breakdown.push_back({"hunter's mark", hm_damage});
        r.magic_damage_types.push_back(static_cast<MagicDamage_t>(type));
        int overflow = std::max(0, hm_damage - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - hm_damage);
        tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after = tgt_stats.hp_cur;
        r.target_down = (r.hp_after <= 0);
        log_("{} marked-target rider: +{} damage (Hunter's Mark/Hex)",
             agentName(bm, action.attacker_idx), hm_damage);

        // ── Superior Hunter's Prey (Hunter Ranger L11) — AUTOMATIC ───────────
        // Once per turn, when you deal the Hunter's Mark extra damage to the mark, you also deal
        // that extra damage to a DIFFERENT creature within 30 ft of the mark (a fresh roll of the
        // same dice). Auto-targets the nearest eligible enemy (a living non-ally that isn't the
        // mark) — the "different creature of your choice" a sane Ranger would pick. Applies the
        // splash damage directly to that creature (it's not the attack's target, so it doesn't
        // touch r), then handles its own 0-HP transition. Once/turn via superior_prey_used.
        if (atk_stats.hasClass(CharacterClass::Ranger) &&
            atk_stats.ranger_subclass == HunterPath && atk_stats.classLevel(CharacterClass::Ranger) >= 11 &&
            !updated_atk_cond.superior_prey_used) {
            const PlacedAgent& mark_pa = agents[static_cast<std::size_t>(action.target_idx)];
            int splash_idx = -1, best = 999;
            for (int cand = 0; cand < static_cast<int>(agents.size()); ++cand) {
                if (cand == action.target_idx || cand == action.attacker_idx) continue;
                if (areAllies(bm, action.attacker_idx, cand)) continue;
                if (bm.getAgentStats(cand).hp_cur <= 0) continue;
                const PlacedAgent& cpa = agents[static_cast<std::size_t>(cand)];
                int d = footprintDistance(mark_pa.origin, mark_pa.agent->getSize(),
                                          cpa.origin, cpa.agent->getSize());
                if (d * 5 <= 30 && d < best) { best = d; splash_idx = cand; }
            }
            if (splash_idx >= 0) {
                Agent::Stats vs = bm.getAgentStats(splash_idx);
                Agent::Conditions vc = bm.getAgentConditions(splash_idx);
                int sraw = 0;
                RecRollScope rec_hs(*ctx_.rec_, "damage", action.attacker_idx, splash_idx, "Hunter's Mark");   // Step 5d
                for (int i = 0; i < atk_stats.hunters_mark_dice; ++i)
                    sraw += roll(atk_stats.hunters_mark_die_size);
                const float smult = vs.magic_damage_multipliers[static_cast<std::size_t>(type)];
                const int sp_dmg = static_cast<int>(static_cast<float>(sraw) * smult);
                rec_hs.total(sp_dmg);              // E20
                int soverflow = std::max(0, sp_dmg - vs.temp_hp);
                vs.temp_hp = std::max(0, vs.temp_hp - sp_dmg);
                vs.hp_cur  = std::clamp(vs.hp_cur - soverflow, 0, vs.hp_max);
                bm.setAgentStats(splash_idx, vs);
                checkConcentrationOnDamage(bm, splash_idx, sp_dmg, action.attacker_idx);
                processDamageTaken(bm, splash_idx, sp_dmg, magicTypeBit(type));
                if (vs.hp_cur <= 0 && !vc.unconscious && !vc.dead)
                    applyUnconscious(bm, splash_idx);
                updated_atk_cond.superior_prey_used = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                log_("Superior Hunter's Prey: +{} {} to {} (within 30 ft of the mark)",
                     sp_dmg, magicDamageName(static_cast<MagicDamage_t>(type)),
                     agentName(bm, splash_idx));
            }
        }
    }

    // ── Create Thrall (Great Old One Warlock L14) — AUTOMATIC ─────────────
    // "The first time each turn the Aberration hits a creature under the effect of your Hex, the
    // Aberration deals extra Psychic damage to the target equal to the bonus damage of that spell."
    // The attacker is a Summon Aberration spirit whose summoner is a GOO 14+ concentrating on Hex
    // with this target marked. Once per turn, any turn (thrall_psychic_turn vs the turn counter).
    if (r.hit && updated_atk_cond.thrall_psychic_turn != ctx_.turnCounter_) {
        const PlacedAgent& apa = agents[static_cast<std::size_t>(action.attacker_idx)];
        const int sum = apa.summoner_idx;
        if (apa.summon_spell == "Summon Aberration" && sum >= 0 &&
            sum < static_cast<int>(agents.size()) && !agents[static_cast<std::size_t>(sum)].removed_from_play) {
            const Agent::Stats ss = bm.getAgentStats(sum);
            const Agent::Conditions sc = bm.getAgentConditions(sum);
            if (ss.hasClass(CharacterClass::Warlock) && ss.warlock_subclass == GreatOldOnePath &&
                ss.classLevel(CharacterClass::Warlock) >= 14 &&
                sc.concentrating && sc.concentrating_on == "Hex" &&
                ss.hunters_mark_target == action.target_idx && ss.hunters_mark_dice > 0) {
                RecRollScope rec_ct(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Create Thrall");   // Step 5d
                int raw = 0;
                const int ct_dice = (r.critical && !r.crit_canceled) ? ss.hunters_mark_dice * 2
                                                                     : ss.hunters_mark_dice;   // crit doubles
                for (int i = 0; i < ct_dice; ++i) raw += roll(ss.hunters_mark_die_size);
                const float mult = tgt_stats.magic_damage_multipliers[static_cast<std::size_t>(Psychic)];
                const int ct = static_cast<int>(static_cast<float>(raw) * mult);
                rec_ct.total(ct);                  // E20: after the target's multiplier
                updated_atk_cond.thrall_psychic_turn = ctx_.turnCounter_;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                r.total_damage += ct;
                r.damage_breakdown.push_back({"create thrall", ct});
                r.magic_damage_types.push_back(Psychic);
                r.magic_damage_dealt[static_cast<std::size_t>(Psychic)] += ct;
                int overflow = std::max(0, ct - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - ct);
                tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
                r.hp_after    = tgt_stats.hp_cur;
                r.target_down = (r.hp_after <= 0);
                log_("Create Thrall: {} deals +{} Psychic to the Hexed {}",
                     agentName(bm, action.attacker_idx), ct, agentName(bm, action.target_idx));
            }
        }
    }

    // ── Conjure Minor Elementals (T7.3) — AUTOMATIC ───────────────────────
    // A hit on a creature inside the attacker's own Emanation: +2d8 of the element the target
    // takes the most from. Every attack, no once-per-turn limit.
    if (r.hit) {
        MagicDamage_t et = MagicDamage_t::Acid;
        const int ed = emanationHitDamage(bm, action.attacker_idx, action.target_idx, r.critical, et);
        if (ed > 0) {
            r.total_damage += ed;
            r.damage_breakdown.push_back({"conjure minor elementals", ed});
            r.magic_damage_types.push_back(et);
            int overflow = std::max(0, ed - tgt_stats.temp_hp);
            tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - ed);
            tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.hp_after = tgt_stats.hp_cur;
            r.target_down = (r.hp_after <= 0);
        }
    }

    // ── Weapon damage riders (RAVENLOFT M5 / M8) ──────────────────────────
    // The holder's own rider (the Helm of Brilliance's flaming weapon: held weapons only) and an
    // ally's aura rider (Crusader's Mantle: weapons and Unarmed Strikes). They stack. Each adds its
    // dice (doubled on a crit), scaled by the target's multiplier for that type.
    auto apply_rider = [&](int dice, int die_size, int dmg_type, const char* label) {
        const int type = std::clamp(dmg_type, 0, static_cast<int>(MagicDamage_t::NumMagicDamage_t) - 1);
        const int n = r.critical ? dice * 2 : dice;
        int raw = 0;
        RecRollScope rec_wr(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, label);   // Step 5d
        for (int i = 0; i < n; ++i) raw += roll(die_size);
        const float mult = tgt_stats.magic_damage_multipliers[static_cast<std::size_t>(type)];
        const int wr_damage = static_cast<int>(static_cast<float>(raw) * mult);
        rec_wr.total(wr_damage);                   // E20
        r.total_damage += wr_damage;
        r.damage_breakdown.push_back({label, wr_damage});
        r.magic_damage_types.push_back(static_cast<MagicDamage_t>(type));
        int overflow = std::max(0, wr_damage - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - wr_damage);
        tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after = tgt_stats.hp_cur;
        r.target_down = (r.hp_after <= 0);
        log_("{} {}: +{} {} damage", agentName(bm, action.attacker_idx), label, wr_damage,
             magicDamageName(static_cast<MagicDamage_t>(type)));
    };
    if (r.hit && riders.weapon_rider)
        apply_rider(atk_stats.weapon_rider_dice, atk_stats.weapon_rider_die_size,
                    atk_stats.weapon_rider_damage_type, "weapon rider");
    // Absorb Elements (SP2, D5): the first melee hit on the caster's next turn carries the stored
    // energy — 1d6 per slot level of the absorbed type — and the spell ends.
    if (r.hit && riders.absorb) {
        apply_rider(updated_atk_cond.absorb_rider_dice, 6, updated_atk_cond.absorb_rider_type,
                    "absorb elements");
        updated_atk_cond.absorb_rider_armed = false;
        updated_atk_cond.absorb_rider_dice  = 0;
        updated_atk_cond.absorb_rider_type  = -1;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }
    if (r.hit && riders.aura) {
        const MagicDamageRoll aura = rules::weaponRiderAura(bm, action.attacker_idx);
        if (aura.num_dice > 0)
            apply_rider(aura.num_dice, aura.die_size, static_cast<int>(aura.type), "aura rider");
    }

    // ── Bestial Fury (Beast Master Ranger L11) — companion Hunter's Mark splash ──
    // When the attacker is a Ranger's Primal Companion, the first time each turn it hits the
    // creature marked by the owning Ranger's Hunter's Mark, it deals extra damage equal to the
    // mark's bonus dice (read off the OWNER's HM fields, type = the mark's type — Force for HM).
    // Mirrors the marked-target rider's HP/temp-HP bookkeeping. Once/turn via bestial_fury_used.
    if (r.hit && !updated_atk_cond.bestial_fury_used &&
        bm.getAgentSummonSpell(action.attacker_idx) == "Primal Companion") {
        const int owner = bm.getAgentSummonerIdx(action.attacker_idx);
        if (owner >= 0 && owner < static_cast<int>(bm.placedAgents().size())) {
            const Agent::Stats os = bm.getAgentStats(owner);
            if (os.hasClass(CharacterClass::Ranger) &&
                os.ranger_subclass == BeastMasterPath && os.classLevel(CharacterClass::Ranger) >= 11 &&
                os.hunters_mark_target == action.target_idx && os.hunters_mark_dice > 0) {
                const int type = std::clamp(os.hunters_mark_damage_type, 0,
                                            static_cast<int>(MagicDamage_t::NumMagicDamage_t) - 1);
                int raw = 0;
                RecRollScope rec_hc(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Hunter's Mark");   // Step 5d
                const int bf_dice = (r.critical && !r.crit_canceled) ? os.hunters_mark_dice * 2
                                                                     : os.hunters_mark_dice;   // crit doubles
                for (int i = 0; i < bf_dice; ++i)
                    raw += roll(os.hunters_mark_die_size);
                const float mult = tgt_stats.magic_damage_multipliers[static_cast<std::size_t>(type)];
                const int bf_damage = static_cast<int>(static_cast<float>(raw) * mult);
                rec_hc.total(bf_damage);           // E20

                r.total_damage += bf_damage;
                r.damage_breakdown.push_back({"bestial fury", bf_damage});
                r.magic_damage_types.push_back(static_cast<MagicDamage_t>(type));
                int overflow = std::max(0, bf_damage - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - bf_damage);
                tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
                r.hp_after = tgt_stats.hp_cur;
                r.target_down = (r.hp_after <= 0);
                updated_atk_cond.bestial_fury_used = true;
                bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
                log_("Bestial Fury: {} deals +{} damage to the Ranger's marked target",
                     agentName(bm, action.attacker_idx), bf_damage);
            }
        }
    }

    // ── Grave Domain — Pull of Death (L3), AUTOMATIC ──────────────────────
    // Once per turn: an attack-roll hit on a creature already missing HP before this attack.
    if (r.hit && r.total_damage > 0) {
        const int pod = pullOfDeathDamage(bm, action.attacker_idx, tgt_stats, r.hp_before);
        if (pod > 0) {
            r.total_damage += pod;
            // Keep the local attacker-conditions copy in step: it is written back later in this
            // function and would otherwise clobber the once-per-turn mark.
            updated_atk_cond.pull_of_death_turn = bm.getAgentConditions(action.attacker_idx).pull_of_death_turn;
            r.damage_breakdown.push_back({"pull of death", pod});
            r.magic_damage_types.push_back(Necrotic);
            r.magic_damage_dealt[static_cast<std::size_t>(Necrotic)] += pod;
            int overflow = std::max(0, pod - tgt_stats.temp_hp);
            tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - pod);
            tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.hp_after    = tgt_stats.hp_cur;
            r.target_down = (r.hp_after <= 0);
        }
    }

    // ── Bugbear Surprise Attack (MORE_SPECIES_PLAN.md D13), AUTOMATIC ────
    // Once per combat: a hit on a creature that hasn't taken a turn yet adds 2d6 of the attack's
    // damage type. The flag goes on the local attacker-conditions copy, which is written back below.
    if (r.hit && r.total_damage > 0 && !updated_atk_cond.surprise_attack_used) {
        float mult = 1.0f;
        if (!r.physical_damage_types.empty())
            mult = effectivePhysicalDamageMult(atk_stats, tgt_stats, r.physical_damage_types.front());
        else if (!r.magic_damage_types.empty())
            mult = effectiveMagicDamageMult(atk_stats, tgt_stats, r.magic_damage_types.front(), false);
        const int sa = surpriseAttackDamage(bm, action.attacker_idx, action.target_idx, mult,
                                            r.critical && !r.crit_canceled);
        if (sa >= 0) {
            updated_atk_cond.surprise_attack_used = true;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
            r.total_damage += sa;
            r.damage_breakdown.push_back({"Surprise Attack", sa});
            int overflow = std::max(0, sa - tgt_stats.temp_hp);
            tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - sa);
            tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.hp_after    = tgt_stats.hp_cur;
            r.target_down = (r.hp_after <= 0);
        }
    }

    // ── Aasimar Celestial Revelation (MORE_SPECIES_PLAN.md D6), AUTOMATIC ──
    // Once on each of the Aasimar's turns, the first damaging hit adds PB Radiant (Necrotic for
    // the Shroud). celestialRevelationDamage marks the per-turn flag on the map, so the local
    // attacker-conditions copy picks it up before it is written back below.
    if (r.hit && r.total_damage > 0 && !updated_atk_cond.celestial_revelation_dmg_used) {
        MagicDamage_t crt = Radiant;
        const int cr = celestialRevelationDamage(bm, action.attacker_idx, action.target_idx, crt);
        if (cr >= 0) {
            updated_atk_cond.celestial_revelation_dmg_used = true;
            r.total_damage += cr;
            r.damage_breakdown.push_back({"Celestial Revelation", cr});
            ctx_.rec_->hitFlat("Celestial Revelation", cr);
            r.magic_damage_types.push_back(crt);
            r.magic_damage_dealt[static_cast<std::size_t>(crt)] += cr;
            int overflow = std::max(0, cr - tgt_stats.temp_hp);
            tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - cr);
            tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.hp_after    = tgt_stats.hp_cur;
            r.target_down = (r.hp_after <= 0);
        }
    }

    // ── Hunter (Ranger subclass) on-hit features ──────────────────────────
    const bool is_weapon_atk = (w.type == WeaponType::Melee || w.type == WeaponType::Ranged || w.thrown);
    if (r.hit && atk_stats.hasClass(CharacterClass::Ranger) &&
        atk_stats.ranger_subclass == HunterPath && is_weapon_atk) {

        // Colossus Slayer (L3 prey): +1d8 once/turn if the target was already missing HP
        // *before* this attack (RAW timing — a full-HP target's first hit doesn't qualify).
        if (riders.colossus) {
            RecRollScope rec_cs(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Colossus Slayer");   // Step 5d
            int cs = roll(8);
            if (r.critical && !r.crit_canceled) cs += roll(8);   // a crit doubles the die
            r.total_damage += cs;
            r.damage_breakdown.push_back({"colossus slayer", cs});
            int overflow = std::max(0, cs - tgt_stats.temp_hp);
            tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - cs);
            tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.hp_after = tgt_stats.hp_cur;
            r.target_down = (r.hp_after <= 0);
            updated_atk_cond.colossus_slayer_used = true;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
            log_("Colossus Slayer: +{} damage to the wounded target", cs);
        }
    }

    // Every attack, hit or miss: remember who this creature has attacked this turn (Horde Breaker's
    // "a creature you haven't attacked this turn"). Cleared in Agent::turn().
    if (std::find(updated_atk_cond.attacked_this_turn.begin(), updated_atk_cond.attacked_this_turn.end(),
                  action.target_idx) == updated_atk_cond.attacked_this_turn.end()) {
        updated_atk_cond.attacked_this_turn.push_back(action.target_idx);
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // Horde Breaker (Hunter L3 prey): "once on each of your turns when you make an attack with a
    // weapon" — hit OR miss — you may make another attack with the same weapon against a different
    // creature within 5 ft of the original target. Re-armed on each weapon attack until it is taken
    // (so the latest attack is the "original target"); never on another creature's turn. The GUI
    // offers it (riders.offer_horde_breaker) and the NpcDriver takes it after its attack loop; both
    // set horde_breaker_used before the extra attack resolves, so it cannot re-arm itself.
    if (offers.horde_breaker) {
        updated_atk_cond.horde_breaker_available = true;
        updated_atk_cond.horde_breaker_origin    = action.target_idx;
        updated_atk_cond.horde_breaker_weapon    = action.weapon_idx;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // Multiattack Defense (Hunter L7 Defensive Tactics): when a creature hits a Hunter who chose
    // this option, that creature has Disadvantage on its OTHER attacks vs the Hunter this turn.
    // Record the attacker on the defender; determineAdvantage consults the list.
    if (r.hit && tgt_stats.hasClass(CharacterClass::Ranger) &&
        tgt_stats.ranger_subclass == HunterPath && tgt_stats.classLevel(CharacterClass::Ranger) >= 7 &&
        tgt_stats.defensive_tactics == DefensiveTactics::MultiattackDefense) {
        Agent::Conditions tgt_upd = bm.getAgentConditions(action.target_idx);
        auto& hb = tgt_upd.multiattack_def_hit_by;
        if (std::find(hb.begin(), hb.end(), action.attacker_idx) == hb.end()) {
            hb.push_back(action.attacker_idx);
            bm.setAgentConditions(action.target_idx, tgt_upd);
        }
    }

    // ── Gloom Stalker (Ranger subclass) — Dreadful Strike — OFFERED on a weapon hit ─
    // "When you attack a creature and hit it with a weapon, you can deal an extra 2d6 Psychic damage"
    // (2d8 at L11), once per turn, WIS-mod uses ("Dread Ambusher") per Long Rest. The hit only offers
    // it: the GUI prompts (riders.offer_dreadful_strike → applyDreadfulStrikeEffect) and the NpcDriver
    // spends it (autoDreadfulStrike). The latest hit is the one on offer.
    if (r.hit && offers.dreadful_strike) {
        updated_atk_cond.dreadful_strike_available = true;
        updated_atk_cond.dreadful_strike_target    = action.target_idx;
        updated_atk_cond.dreadful_strike_weapon    = action.weapon_idx;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Goliath Giant Ancestry (SPECIES_PLAN.md D9) — OFFERED on a hit that deals damage ─
    // Fire's Burn, Frost's Chill and Hill's Tumble (Large or smaller targets) spend one of the
    // PB uses. The GUI prompts (riders.offer_giant_ancestry → applyGiantAncestryOnHit); the
    // automated path spends it (autoGiantAncestry). The latest hit is the one on offer.
    // Each attack replaces the offer, so an unanswered one never rides a later swing.
    if (atk_stats.giantAncestry() != GiantAncestry::None) {
        const GiantAncestry ga = atk_stats.giantAncestry();
        const bool kind_ok = ga == GiantAncestry::Fire || ga == GiantAncestry::Frost
                          || (ga == GiantAncestry::Hill && tgt_pt.agent->getSize() <= 2);
        const bool offer = kind_ok && r.hit && r.total_damage > 0 && !r.target_down
                        && atk_stats.giantAncestryRemaining() > 0;
        if (offer || updated_atk_cond.giant_ancestry_available) {
            updated_atk_cond.giant_ancestry_available = offer;
            updated_atk_cond.giant_ancestry_target    = offer ? action.target_idx : -1;
            bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        }
    }

    // ── Fey Wanderer (Ranger subclass) — Dreadful Strikes rider — AUTOMATIC ─
    // L3: the first weapon hit each turn deals +1d4 Psychic (→1d6 at L11). No resource;
    // once/turn via fey_dreadful_strikes_used. Distinct from the Gloom Stalker rider above
    // (which is offered, and spends a Dread Ambusher use); a creature only ever has one of the two.
    if (r.hit && riders.dreadful) {
        const int type = static_cast<int>(MagicDamage_t::Psychic);
        RecRollScope rec_ds(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Dreadful Strikes");   // Step 5d
        int raw = roll(atk_stats.fey_dreadful_strikes_die_size);
        if (r.critical && !r.crit_canceled) raw += roll(atk_stats.fey_dreadful_strikes_die_size);   // a crit doubles the die
        const float mult = tgt_stats.magic_damage_multipliers[static_cast<std::size_t>(type)];
        const int ds = static_cast<int>(static_cast<float>(raw) * mult);
        rec_ds.total(ds);                          // E20

        r.total_damage += ds;
        r.damage_breakdown.push_back({"dreadful strikes", ds});
        r.magic_damage_types.push_back(MagicDamage_t::Psychic);
        int overflow = std::max(0, ds - tgt_stats.temp_hp);
        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - ds);
        tgt_stats.hp_cur = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
        r.hp_after = tgt_stats.hp_cur;
        r.target_down = (r.hp_after <= 0);
        updated_atk_cond.fey_dreadful_strikes_used = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        log_("Dreadful Strikes: +{} Psychic (1d{})", ds, atk_stats.fey_dreadful_strikes_die_size);
    }

    // ── Warlock Lifedrinker eligibility (on a pact-weapon hit) ─────────────
    // L9+ Warlock with Pact of the Blade (13) + Lifedrinker (16): once per turn, a pact-weapon hit
    // may add 1d6 Necrotic, Psychic or Radiant (2d6 on a crit) and heal the warlock. Optional, so it
    // is applied out of band via applyLifedrinkerEffect (GUI offer / NPC policy), like Eldritch Smite.
    if (r.hit && offers.lifedrinker) {
        updated_atk_cond.lifedrinker_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // Automatic critical hit (decided above, before the riders): a melee hit on an Unconscious
    // target also costs it 2 death-save failures.
    if (auto_crit && tgt_unconscious_at_attack) {
        Agent::Conditions updated_cond = bm.getAgentConditions(action.target_idx);
        updated_cond.death_save_failures += 2;
        if (updated_cond.death_save_failures >= 3) {
            updated_cond.dead = true;
            log_("Melee hit on unconscious: 2 death save failures — character dies");
        } else {
            log_("Melee hit on unconscious: 2 death save failures ({}/3)", updated_cond.death_save_failures);
        }
        bm.setAgentConditions(action.target_idx, updated_cond);
    }

    // Great Weapon Master — Hew: scoring a Critical Hit, or reducing a creature to 0 HP, with a
    // Heavy melee weapon as part of the Attack action arms a single bonus-action attack with that
    // weapon. The bonus-action economy naturally limits it to once per turn (the GUI offers it via
    // gwm_hew_available and routes it through the shared extra-attack flow). Checked after the
    // automatic-crit block above, so promoted crits (melee vs Paralyzed/Unconscious) and kills from
    // later damage riders count too.
    if (r.hit && atk_stats.hasFeat("Great Weapon Master") && w.heavy &&
        (w.type == WeaponType::Melee || w.thrown) && action.attack_slot != "bonus" &&
        (r.critical || r.target_down)) {
        updated_atk_cond.gwm_hew_available = true;
        bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
        log_("{}: Great Weapon Master — Hew offers a bonus-action attack",
             agentName(bm, action.attacker_idx));
    }

    // ════ Weapon Mastery ════════════════════════════════════════════════════
    // Consume any Vex/Sap this attack used (set adv/dis above), then apply the
    // wielded weapon's mastery if the attacker has the Weapon Mastery feature.
    // Auto: Sap/Slow/Vex (on hit), Graze (on miss). Prompted (flag only — the GUI
    // offers the choice and calls the resolver): Push/Topple/Cleave.
    int graze_damage = 0;
    {
        bool dirty_atk = false;
        if (consume_vex) { updated_atk_cond.vex_target_idx = -1; dirty_atk = true; }
        if (consume_distracted) {        // Distracting Strike Advantage is one-shot — clear it on the target
            Agent::Conditions tdc = bm.getAgentConditions(action.target_idx);
            tdc.distracted_by = -1;
            bm.setAgentConditions(action.target_idx, tdc);
        }
        if (consume_sap) { updated_atk_cond.sapped = false;       dirty_atk = true; }
        if (consume_mocked) { updated_atk_cond.mocked = false;    dirty_atk = true; }

        if (atk_stats.weapon_mastery > 0 && w.proficient &&
            w.mastery != WeaponMastery::None) {
            if (r.hit) {
                switch (w.mastery) {
                case WeaponMastery::Sap: {
                    if (!atk_cond.sap_used_this_turn) {
                        Agent::Conditions tc = bm.getAgentConditions(action.target_idx);
                        tc.sapped = true;
                        bm.setAgentConditions(action.target_idx, tc);
                        updated_atk_cond.sap_used_this_turn = true; dirty_atk = true;
                        log_("{} is Sapped (disadvantage on its next attack)",
                             agentName(bm, action.target_idx));
                    }
                    break;
                }
                case WeaponMastery::Slow: {
                    if (!atk_cond.slow_used_this_turn && r.total_damage > 0) {
                        Agent::Conditions tc = bm.getAgentConditions(action.target_idx);
                        tc.slowed = true;
                        bm.setAgentConditions(action.target_idx, tc);
                        updated_atk_cond.slow_used_this_turn = true; dirty_atk = true;
                        log_("{} is Slowed (Speed -10 ft until your next turn)",
                             agentName(bm, action.target_idx));
                    }
                    break;
                }
                case WeaponMastery::Vex: {
                    if (!atk_cond.vex_used_this_turn && r.total_damage > 0) {
                        updated_atk_cond.vex_target_idx = action.target_idx;
                        updated_atk_cond.vex_used_this_turn = true; dirty_atk = true;
                        log_("{} gains Vex (advantage on next attack vs {})",
                             agentName(bm, action.attacker_idx),
                             agentName(bm, action.target_idx));
                    }
                    break;
                }
                case WeaponMastery::Push: {
                    if (!atk_cond.push_used_this_turn && tgt_sz <= 2) {
                        updated_atk_cond.push_available = true;
                        updated_atk_cond.push_used_this_turn = true; dirty_atk = true;
                    }
                    break;
                }
                case WeaponMastery::Topple: {
                    if (!atk_cond.topple_used_this_turn) {
                        updated_atk_cond.topple_available = true; dirty_atk = true;
                    }
                    break;
                }
                case WeaponMastery::Poison: {
                    if (!atk_cond.poison_used_this_turn &&
                        !conditionImmune(bm, action.target_idx, "Poisoned")) {
                        Agent::Conditions tc = bm.getAgentConditions(action.target_idx);
                        tc.poisoned = true;
                        bm.setAgentConditions(action.target_idx, tc);
                        updated_atk_cond.poison_used_this_turn = true; dirty_atk = true;
                        log_("{} is Poisoned (disadvantage on attacks and ability checks)",
                             agentName(bm, action.target_idx));
                    }
                    break;
                }
                case WeaponMastery::Cleave: {
                    if (!atk_cond.cleave_used_this_turn) {
                        updated_atk_cond.cleave_available = true; dirty_atk = true;
                    }
                    break;
                }
                default: break;  // Graze handled on miss; Nick is an action-economy property
                }
            } else if (w.mastery == WeaponMastery::Graze) {
                // A miss (including a natural 1) still deals the attack ability modifier.
                int graze = riders.graze;
                if (graze > 0) {
                    int overflow = std::max(0, graze - tgt_stats.temp_hp);
                    tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - graze);
                    tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
                    r.hp_after    = tgt_stats.hp_cur;
                    r.target_down = (r.hp_after <= 0);
                    r.total_damage += graze;
                    r.damage_breakdown.push_back({"graze", graze});
                    graze_damage = graze;
                    if (ctx_.rec_->on()) {      // E20: a miss's weapon roll (if any) is void; Graze is its own roll
                        ctx_.rec_->replaceHitDamage(-1);
                        RecRollScope rec_gz(*ctx_.rec_, "damage", action.attacker_idx, action.target_idx, "Graze");
                        rec_gz.modifier("ability", graze);
                        rec_gz.total(graze);
                        ctx_.rec_->setHitDamageRoll(rec_gz.id());
                    }
                    log_("Graze: {} takes {} damage despite the miss",
                         agentName(bm, action.target_idx), graze);
                }
            }
        }
        if (dirty_atk) bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // ── Battle Master bonus-action maneuver damage riders (Feinting Attack / Quick Toss) ──
    // Each adds one superiority die to a qualifying hit's damage, then is consumed. Feinting also
    // granted Advantage in determineAdvantage; it is "your next attack vs that target this turn".
    {
        const bool feint = (updated_atk_cond.feint_target_idx == action.target_idx);
        const bool quick = (updated_atk_cond.quick_toss_die_pending && w.thrown);
        bool dirty = false;
        if (feint) { updated_atk_cond.feint_target_idx = -1; dirty = true; }   // consumed whether hit or miss
        if (quick) { updated_atk_cond.quick_toss_die_pending = false; dirty = true; } // ditto (the thrown attack happened)
        if (r.hit && (feint || quick)) {
            int die = roll(atk_stats.superiority_die_size);
            if (r.critical && !r.crit_canceled) die += roll(atk_stats.superiority_die_size);   // a crit doubles the die
            const int overflow = std::max(0, die - tgt_stats.temp_hp);
            tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - die);
            tgt_stats.hp_cur  = std::clamp(tgt_stats.hp_cur - overflow, 0, tgt_stats.hp_max);
            r.hp_after     = tgt_stats.hp_cur;
            r.target_down  = (r.hp_after <= 0);
            r.total_damage += die;
            r.damage_breakdown.push_back({feint ? "feint" : "quick toss", die});
            log_("{}: +{} superiority die damage to {}", feint ? "Feinting Attack" : "Quick Toss",
                 die, agentName(bm, action.target_idx));
        }
        if (dirty) bm.setAgentConditions(action.attacker_idx, updated_atk_cond);
    }

    // E20: everything this hit dealt is on the record (a difference is booked as "unrecorded").
    ctx_.rec_->reconcileHit(r.hit || graze_damage > 0, r.hit ? r.total_damage : graze_damage, w.name);
    bm.setAgentStats(action.target_idx, tgt_stats);  // apply HP change

    if (r.total_damage > 0 && (r.hit || graze_damage > 0)) {
        // Taking weapon damage forces a concentration save on the target (DC = max(10, dmg/2)).
        // Pass the attacker so a Mage Slayer imposes Disadvantage (Concentration Breaker).
        checkConcentrationOnDamage(bm, action.target_idx, r.total_damage, action.attacker_idx);
        // ...and ends/triggers on-damage conditions (Sleep, Hypnotic Pattern, Tasha's) and
        // Regeneration interrupts (the magic types actually dealt this hit).
        processDamageTaken(bm, action.target_idx, r.total_damage,
                           magicTypeMask(r.magic_damage_dealt));
    }

    // Auto-trigger Unconscious if HP drops to 0 or below
    bool just_knocked_unconscious = (r.hp_after <= 0 && !tgt_cond.unconscious && !tgt_cond.dead);
    if (just_knocked_unconscious) {
        log_("[ATTACK KNOCKDOWN] {} going unconscious from attack damage", agentName(bm, action.target_idx));
        applyUnconscious(bm, action.target_idx);
        r.target_down = true;
        // Don't roll death save yet - they'll roll on their next turn or if they take more damage

        // Dark One's Blessing (Fiend L3): temp HP to the warlock attacker and any allied Fiend
        // warlock within 10 ft of the felled enemy.
        grantDarkOnesBlessing(bm, action.target_idx, action.attacker_idx);
    }

    // Death save on damage for agents already unconscious (unless melee hit within 5ft, which auto-fails 2)
    // Only roll if the agent was ALREADY unconscious BEFORE this attack (not if just knocked unconscious)
    if (r.hp_after <= 0 && tgt_cond.unconscious && !tgt_cond.dead && r.total_damage > 0 && !just_knocked_unconscious) {
        log_("[DEATH SAVE ON DAMAGE] {} was already unconscious, rolling death save (was unconscious before: {})",
             agentName(bm, action.target_idx), tgt_cond.unconscious);
        // Check if this is a melee hit within 5ft (those already auto-failed 2 above)
        bool is_melee_within_5ft = false;
        if (r.critical && action.weapon_idx < static_cast<int>(atk_pt.weapons.size())) {
            const Weapon& wpn = atk_pt.weapons[static_cast<std::size_t>(action.weapon_idx)];
            if (wpn.type == WeaponType::Melee) {  // melee weapon
                Cell src = agents[action.attacker_idx].origin;
                Cell tgt = agents[action.target_idx].origin;
                int dist = std::max(std::abs(src.col - tgt.col), std::abs(src.row - tgt.row));
                if (dist <= 1) {
                    is_melee_within_5ft = true;
                }
            }
        }
        // Only roll regular death save if NOT a melee within 5ft (which auto-fails 2 instead)
        if (!is_melee_within_5ft) {
            rollDeathSave(bm, action.target_idx);
        }
    }

    // Auto-wake if healed above 0 HP while unconscious
    // But only if not actively dying (death save failures already set by damage/auto-crit).
    // Uses the pre-attack snapshot: a rider this attack applied (Cunning Strike Knock Out) must
    // not be undone by the same hit just because the target still has positive HP.
    if (r.hp_after > 0 && tgt_unconscious_at_attack && !tgt_cond.dead && tgt_cond.death_save_failures == 0) {
        Agent::Conditions updated_tgt_cond = tgt_cond;
        updated_tgt_cond.unconscious = false;
        updated_tgt_cond.incapacitated = false;
        updated_tgt_cond.death_save_successes = 0;
        updated_tgt_cond.death_save_failures = 0;
        updated_tgt_cond.stabilized = false;
        bm.setAgentConditions(action.target_idx, updated_tgt_cond);
        endProne(bm, action.target_idx);   // waking up also clears prone (records condition_off)
        log_("Target healed above 0 HP and wakes up!");
    }

    // Apply weapon conditions on hit
    if (r.hit && !w.conditions.empty()) {
        auto ability_name = [](SaveAbility_t ab) -> std::string {
            switch (ab) {
                case SaveStr: return "STR";
                case SaveDex: return "DEX";
                case SaveCon: return "CON";
                case SaveInt: return "INT";
                case SaveWis: return "WIS";
                default: return "CHA";
            }
        };

        for (const auto& weapon_cond : w.conditions) {
            // Grappled routes through the shared Grapple Weapon Action core
            // (resolveGrapple → applyGrappled), reused by the standalone Grapple
            // action and the future Grappler feat — it sets the grappled flag +
            // escape DC, which the generic active-condition path does not. Range
            // is already satisfied (the attack hit), so no adjacency re-check.
            if (weapon_cond.condition_name == "Grappled") {
                GrappleResult gr = resolveGrapple(bm, action.attacker_idx, action.target_idx,
                                                  weapon_cond.contested, weapon_cond.escape_dc);
                if (weapon_cond.contested) {
                    // Contested on-hit grapple: surface the Athletics contest and its result.
                    log_("{} attempts to grapple {} (Athletics {} vs {}) — {}",
                         agentName(bm, action.attacker_idx), agentName(bm, action.target_idx),
                         gr.attacker_roll, gr.defender_roll,
                         gr.success ? "GRAPPLED (escape DC " + std::to_string(gr.escape_dc) + ")"
                                    : std::string("target resists"));
                } else if (gr.success) {
                    // Automatic on-hit grapple (no contest); still log the outcome + escape DC.
                    log_("{} grapples {} on the hit (escape DC {})",
                         agentName(bm, action.attacker_idx), agentName(bm, action.target_idx),
                         gr.escape_dc);
                }
                continue;
            }

            // Vampiric drain rider (e.g. a Vampire's Bite): this "condition" lowers the target's HP
            // maximum by the Necrotic damage dealt this hit (per-type total tracked in rollDamage) and
            // heals the attacker by the same amount. The target's HP was already persisted above, so
            // re-fetch before adjusting available_hit_points and re-clamping current HP.
            if (weapon_cond.condition_name == "reduceHPMax") {
                int drain = r.magic_damage_dealt[static_cast<std::size_t>(MagicDamage_t::Necrotic)];
                if (drain > 0) {
                    Agent::Stats vt = bm.getAgentStats(action.target_idx);
                    vt.available_hit_points += drain;
                    vt.hp_cur = std::clamp(vt.hp_cur, 0, vt.effectiveMaxHp());
                    bm.setAgentStats(action.target_idx, vt);
                    r.hp_after = vt.hp_cur;
                    r.target_down = (vt.hp_cur <= 0);
                    int healer_hp = healAgent(bm, action.attacker_idx, drain);
                    log_("{} drains {} from {}'s HP maximum and regains HP (now {})",
                         agentName(bm, action.attacker_idx), drain,
                         agentName(bm, action.target_idx), healer_hp);
                }
                continue;
            }

            // Shadow's Strength Drain rider: the target's Strength score drops by 1d4 (until the DM
            // restores it — a long rest, RAW). A creature whose Strength reaches 0 dies outright.
            if (weapon_cond.condition_name == "reduceStr1d4") {
                Agent::Stats vt = bm.getAgentStats(action.target_idx);
                RecRollScope rec_dr(*ctx_.rec_, "other", action.attacker_idx, action.target_idx, "Strength Drain");   // Step 5d
                int drain = roll(4);
                vt.str = std::max(0, vt.str - drain);
                if (vt.str == 0) vt.hp_cur = 0;
                bm.setAgentStats(action.target_idx, vt);
                log_("{} drains {} Strength from {} (Strength now {})",
                     agentName(bm, action.attacker_idx), drain,
                     agentName(bm, action.target_idx), vt.str);
                if (vt.str == 0) {
                    Agent::Conditions dc = bm.getAgentConditions(action.target_idx);
                    if (!dc.unconscious && !dc.dead) applyUnconscious(bm, action.target_idx);
                    dc = bm.getAgentConditions(action.target_idx);
                    dc.dead = true;
                    bm.setAgentConditions(action.target_idx, dc);
                    r.hp_after = 0;
                    r.target_down = true;
                    log_("{}'s Strength is reduced to 0 — it dies", agentName(bm, action.target_idx));
                }
                continue;
            }

            bool condition_applies = false;

            if (!weapon_cond.requires_save) {
                // Condition is automatic on hit
                condition_applies = true;
            } else {
                // Target makes a save to resist the condition
                int save_dc = rules::spellSaveDcFromAbility(atk_stats, weapon_cond.save_dc_ability);

                // Check for auto-fail conditions (paralyzed, stunned auto-fail STR/DEX)
                bool auto_fail = (tgt_cond.paralyzed || tgt_cond.stunned) &&
                                (weapon_cond.save_ability == SaveStr || weapon_cond.save_ability == SaveDex);

                // Advantage (scoped save buff, condition-save Advantage: Dwarven Resilience vs a
                // Poisoned rider) / curse Disadvantage; they cancel when both apply.
                const bool save_adv = saveAdvantageFor(bm, action.target_idx, weapon_cond.save_ability)
                    || conditionSaveAdvantage(bm, action.target_idx, weapon_cond.condition_name);
                const bool save_dis = curseSaveDisadvantage(bm, action.target_idx, weapon_cond.save_ability);
                RecRollScope rec_wc(*ctx_.rec_, "save", action.target_idx, action.attacker_idx, weapon_cond.condition_name);   // Step 5d
                rec_wc.ability(rules::saveAbbrev(weapon_cond.save_ability));
                int save_d20 = auto_fail ? 1
                             : d20TestFor(bm, action.target_idx, save_adv, save_dis);
                int save_mod = saveModFor(bm, action.target_idx, weapon_cond.save_ability);
                int save_total = save_d20 + save_mod;
                save_total = applyIndomitableMight(bm, action.target_idx, weapon_cond.save_ability, save_total);
                bool saved = auto_fail ? false : (save_total >= save_dc);
                if (auto_fail) ctx_.rec_->replaced(0, 1, "automatic failure");
                rec_wc.d20(save_total, save_dc, saved ? "success" : "fail", false, save_d20 == 1);

                condition_applies = !saved;

                if (!saved) {
                    log_("Target failed {} save vs weapon condition '{}' (save DC {})",
                         ability_name(weapon_cond.save_ability), weapon_cond.condition_name, save_dc);
                } else {
                    log_("Target resisted weapon condition '{}' (save DC {})",
                         weapon_cond.condition_name, save_dc);
                }
            }
            // Stat-block Condition Immunity: the hit still lands; the rider doesn't.
            if (condition_applies && conditionImmune(bm, action.target_idx, weapon_cond.condition_name))
                condition_applies = false;

            if (condition_applies) {
                // Apply condition
                int save_dc = rules::spellSaveDcFromAbility(atk_stats, weapon_cond.save_dc_ability);
                ActiveAgentCondition cond;
                cond.agent_idx = action.target_idx;
                cond.caster_idx = action.attacker_idx;
                cond.spell_idx = -1;  // weapon attack, not a spell
                cond.condition_name = weapon_cond.condition_name;
                cond.save_ability = weapon_cond.save_ability;
                cond.turns_remaining = weapon_cond.condition_duration > 0 ? weapon_cond.condition_duration : 10;  // default 10 turns
                cond.save_dc = save_dc;
                cond.save_repeat_turns = weapon_cond.save_repeat_turns;
                cond.next_save_turn = 0;
                // Carry any damage-over-time / no-heal rider (Pit Fiend poison) onto the tracked
                // condition so beginTurn ticks it and healAgent/Regeneration honor the block.
                cond.dot_dice         = weapon_cond.dot_dice;
                cond.dot_die_size     = weapon_cond.dot_die_size;
                cond.dot_flat_bonus   = weapon_cond.dot_flat_bonus;
                cond.dot_damage_type  = weapon_cond.dot_damage_type;
                cond.prevents_healing = weapon_cond.prevents_healing;
                cond.dot_on_failed_save = weapon_cond.dot_on_failed_save;

                [[maybe_unused]] int cond_id = addAgentCondition(bm, cond);
                log_("Weapon condition '{}' applied to target", weapon_cond.condition_name);
            }
        }
    }

    // Apply weapon forced movement on hit (push_ft > 0 and weapon is proficient).
    //   "Push" — shove the target push_ft feet AWAY from the attacker (forceMoveAgent default).
    //   "Pull" — reel the target push_ft feet TOWARD the attacker (forceMoveAgent pull=true).
    // "Pull" data-drives the Roper's Reel (tentacle grapples + reels a target 30 ft inward) and
    // reuses the same forced-move core as the Monk's Elemental Attunement pull.
    if (r.hit && w.proficient) {
        for (const auto& weapon_cond : w.conditions) {
            const bool is_push = (weapon_cond.condition_name == "Push");
            const bool is_pull = (weapon_cond.condition_name == "Pull");
            if ((is_push || is_pull) && weapon_cond.push_ft > 0) {
                if (action.attacker_idx >= 0 && action.attacker_idx < static_cast<int>(agents.size())) {
                    const auto& attacker = agents[action.attacker_idx];
                    // Pass the attacker's footprint so a pull stops adjacent to a Large puller
                    // (e.g. the Roper) rather than slipping onto/through its 2×2 body.
                    int cells_moved = bm.forceMoveAgent(action.target_idx, attacker.origin,
                                                        weapon_cond.push_ft, is_pull,
                                                        attacker.agent->getSize());
                    r.push_ft_applied = cells_moved * 5;
                    if (cells_moved > 0) {
                        log_("Target {} {} feet", is_pull ? "pulled" : "pushed", r.push_ft_applied);
                    }
                }
                break;  // only one forced-move condition per attack
            }
        }
    }

    // Dhampir Vampiric Bite — empowerment. The bite's own damage is the "weapon" piece of the
    // breakdown (1d4 + CON Piercing after the target's multiplier; riders are separate pieces).
    // Biting a Construct or Undead, dealing no damage, or having no use left: no empowerment.
    if (r.hit && action.bite_empower != 0 && w.name == "Vampiric Bite") {
        Agent::Stats bs = bm.getAgentStats(action.attacker_idx);
        const Agent::Stats ts = bm.getAgentStats(action.target_idx);
        int bite_dmg = 0;
        for (const auto& [src, amt] : r.damage_breakdown)
            if (src == "weapon") bite_dmg = amt;
        const std::string biter = agentName(bm, action.attacker_idx);
        if (!bs.isDhampir()) {
            // Not a Dhampir: the weapon is just a bite.
        } else if (ts.is_construct || ts.is_undead) {
            log_("{}'s Vampiric Bite can't empower off a Construct or Undead", biter);
        } else if (bite_dmg <= 0) {
            log_("{}'s Vampiric Bite dealt no damage — nothing to empower", biter);
        } else if (bs.vampiricBiteRemaining() <= 0) {
            log_("{} has no Vampiric Bite uses left (regained on a Long Rest)", biter);
        } else {
            ++bs.vampiric_bite_used;
            const int left = bs.vampiricBiteRemaining();
            if (action.bite_empower == 1) {
                bm.setAgentStats(action.attacker_idx, bs);
                const int before = bs.hp_cur;
                const int after  = healAgent(bm, action.attacker_idx, bite_dmg);
                log_("{} drains {} — regains {} HP (Vampiric Bite, {} use{} left)",
                     biter, agentName(bm, action.target_idx), std::max(0, after - before),
                     left, left == 1 ? "" : "s");
            } else {
                bs.vampiric_strengthen_bonus = bite_dmg;
                bs.vampiric_strengthen_turns = 10;       // within the next minute
                bm.setAgentStats(action.attacker_idx, bs);
                log_("{} is Strengthened: +{} to the next attack roll or ability check "
                     "(Vampiric Bite, {} use{} left)", biter, bite_dmg, left, left == 1 ? "" : "s");
            }
        }
    }

    // If attacker was hidden, reveal them (clear hidden condition)
    if (attacker_was_hidden && action.attacker_idx >= 0 && action.attacker_idx < static_cast<int>(agents.size())) {
        Agent::Conditions cond = bm.getAgentConditions(action.attacker_idx);
        cond.hidden = false;
        bm.setAgentConditions(action.attacker_idx, cond);
        log_("{} is no longer hidden", agents[action.attacker_idx].agent->name());
    }

    // Invisibility ends after the attacker makes an attack roll / deals damage (RAW),
    // unless it's Greater Invisibility (invisible_persists_on_action).
    if (action.attacker_idx >= 0 && action.attacker_idx < static_cast<int>(agents.size())) {
        Agent::Conditions cond = bm.getAgentConditions(action.attacker_idx);
        if (cond.invisible && !cond.invisible_persists_on_action) {
            cond.invisible = false;
            cond.attacked_while_invisible = true;  // Thief Supreme Sneak gate (cleared at turn start)
            bm.setAgentConditions(action.attacker_idx, cond);
            log_("{}'s invisibility ends (made an attack)", agents[action.attacker_idx].agent->name());
        }
    }

    // Sanctuary ends when the warded creature makes an attack roll / deals damage (RAW).
    if (action.attacker_idx >= 0 && action.attacker_idx < static_cast<int>(agents.size())) {
        Agent::Conditions cond = bm.getAgentConditions(action.attacker_idx);
        if (cond.sanctuary_active) {
            cond.sanctuary_active = false;
            cond.sanctuary_dc     = 0;
            bm.setAgentConditions(action.attacker_idx, cond);
            log_("{}'s Sanctuary ends (made an attack)", agents[action.attacker_idx].agent->name());
        }
    }

    // Oath of Glory L20 Unerring Strike: commit the once-per-turn flag as the LAST attacker-conditions
    // write, so it survives every finalize write above (which copy a pre-promotion updated_atk_cond).
    if (s.unerring_fired && action.attacker_idx >= 0 &&
        action.attacker_idx < static_cast<int>(agents.size())) {
        Agent::Conditions uc = bm.getAgentConditions(action.attacker_idx);
        uc.unerring_strike_used = true;
        bm.setAgentConditions(action.attacker_idx, uc);
    }

    // Boon of Combat Prowess Peerless Aim: commit the once-per-turn flag the same way (NPC auto-fire
    // path; PCs set it in applyPeerlessAim). Also clears any stale peerless_aim_available on the promoted
    // hit so the GUI won't re-offer it.
    if (s.peerless_fired && action.attacker_idx >= 0 &&
        action.attacker_idx < static_cast<int>(agents.size())) {
        Agent::Conditions pc = bm.getAgentConditions(action.attacker_idx);
        pc.peerless_aim_used      = true;
        pc.peerless_aim_available = false;
        bm.setAgentConditions(action.attacker_idx, pc);
    }

    // Holy Aura rider (DC captured above).
    if (holy_aura_dc > 0 && bm.getAgentStats(action.attacker_idx).hp_cur > 0 &&
        !rollFixedDcSave(bm, action.attacker_idx, SaveCon, holy_aura_dc, "Holy Aura", "Blinded") &&
        !conditionImmune(bm, action.attacker_idx, "Blinded")) {
        ActiveAgentCondition bc;
        bc.agent_idx               = action.attacker_idx;
        bc.caster_idx              = action.attacker_idx;  // ticks at the attacker's own turn starts
        bc.condition_name          = "Blinded";
        bc.save_repeat_turns       = -1;
        bc.next_save_turn          = -1;
        bc.turns_remaining         = 2;      // through its next turn …
        bc.ends_at_caster_turn_end = true;   // … and removed as that turn ends
        if (addAgentCondition(bm, bc) >= 0)
            log_("Holy Aura: {} is Blinded until the end of its next turn", agentName(bm, action.attacker_idx));
    }

    // Mental Prison (T7.5): a melee attack from inside breaks out (after the swing resolves); a push
    // or pull rider above may have moved a prisoner out of its cell.
    if (r.valid && s.w.type == WeaponType::Melee)
        (void)mentalPrisonBreakout(bm, action.attacker_idx, /*melee_attack=*/true);
    checkMentalPrisons(bm);

    // NPC turn playback: applyAttackResult is THE phase-B finalizer for every weapon swing (including
    // OAs fired mid-turn), so record the outcome here — a no-op unless an automated turn is recording.
    if (r.valid)
        recordNpcOutcome(bm, action.target_idx,
                         r.hit ? std::format("Hit ({})", r.total_damage) : "Miss",
                         /*good=*/r.hit);   // GUI convention: Hit/Saved → green, Miss/Failed → red

    return r;
}

} // namespace rpg
