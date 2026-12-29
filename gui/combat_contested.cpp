// ─────────────────────────────────────────────────────────────────────────────
//  combat_contested.cpp  –  CombatEngine contested physical actions
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//
//  Shove, Grapple, Grapple Escape, Pick Lock and Break Door: actions resolved by
//  one creature's check against another creature's check or against a fixed object
//  DC. COMBAT_REFACTOR_PLAN.md's R4 section flags these as one of two mis-groupings
//  in combat_riders.cpp — they are neither on-hit riders nor reactions, and this TU
//  is the "own ContestedActions module" that section calls for.
//
//  Sections:
//    · Shove          — executeShove
//    · Objects        — attemptPickLock, attemptBreakDoor
//    · Grapple        — resolveGrapple (shared core), executeGrapple,
//                       executeGrappleEscape
//
//  Deliberately NOT a sub-engine class, unlike VisibilityService / MovementController /
//  ConditionTracker: these six functions own no state at all. R4b's rule — a sub-engine
//  takes a CombatContext& when it needs one, not on principle — applies a level up here:
//  a module becomes a class when it owns state. Wrapping six stateless functions would
//  buy nothing a translation unit does not already give, while forcing the same
//  applyProne/applyGrappled seam R4a had to hand-verify for checkHide/applyHidden.
//  So this is a pure TU move: every body below is byte-identical to the one that was
//  in combat_riders.cpp, and every call site (C++, pybind11, main.py) is untouched.
//
//  applyTelekineticShove stays in combat_riders.cpp on purpose. It is spelled "shove"
//  but it is a saving throw against a feat's DC, not a contested check, and it is a
//  Telekinetic-feat activation — a rider, which is what that file is for.
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace rpg {

// ─────────────────────────────────────────────────────────────────────────────
//  Shove
// ─────────────────────────────────────────────────────────────────────────────

ShoveResult CombatEngine::executeShove(BattleMap& bm, const ShoveAction& action)
{
    ShoveResult result;
    auto agents = bm.placedAgents();

    // Validate indices
    if (action.attacker_idx < 0 || action.attacker_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid attacker index.";
        return result;
    }
    if (action.target_idx < 0 || action.target_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid target index.";
        return result;
    }
    if (action.attacker_idx == action.target_idx) {
        result.log_message = "Cannot shove yourself.";
        return result;
    }

    auto& attacker = agents[action.attacker_idx];
    auto& target = agents[action.target_idx];

    // Check adjacency (within 5ft), measured between the two footprints so a
    // Large or bigger creature reaches from every edge, not just its origin cell.
    if (footprintDistance(attacker.origin, attacker.agent->getSize(),
                          target.origin, target.agent->getSize()) > 1) {
        result.log_message = "Target is not adjacent (within 5 feet).";
        return result;
    }
    // Adjacent is not enough on a drawn map: an edge wall can stand between the two.
    if (!bm.hasLineOfSight(attacker.origin, attacker.agent->getSize(),
                           target.origin, target.agent->getSize())) {
        result.log_message = "A wall is in the way.";
        return result;
    }

    // Roll attacker Athletics: d20 + STR mod + proficiency (assume all shoves are proficient)
    int attacker_str_mod = (attacker.agent->getStats().str - 10) / 2;
    auto attacker_stats = getAgentStats(bm, action.attacker_idx);
    int attacker_prof = attacker_stats.prof_bonus;
    // Halfling Luck; Goliath Large Form: Advantage on Strength checks.
    // The check is recorded so a Reborn can re-evaluate it with Past Life (D10).
    beginCheck(action.attacker_idx);
    int attacker_d20 = checkD20(d20TestFor(bm, action.attacker_idx, attacker_stats.inLargeForm(),
                                                 checkDisadvantage(bm, action.attacker_idx)));
    int attacker_total = attacker_d20 + attacker_str_mod + attacker_prof
                       + checkBonus(bm, action.attacker_idx);

    // Roll defender: max(Athletics, Acrobatics) = max(STR, DEX) + d20
    int target_str_mod = (target.agent->getStats().str - 10) / 2;
    int target_dex_mod = (target.agent->getStats().dex - 10) / 2;
    int target_d20 = checkContestD20(action.target_idx,
                                     d20TestFor(bm, action.target_idx, false, checkDisadvantage(bm, action.target_idx)));
    int target_athletic = target_d20 + target_str_mod;
    int target_acrobatic = target_d20 + target_dex_mod;
    int defender_total = std::max(target_athletic, target_acrobatic);

    noteTimeStopTouch(bm, action.attacker_idx, action.target_idx);   // Time Stop (SP7)
    result.valid = true;
    result.attacker_roll = attacker_total;
    result.defender_roll = defender_total;
    result.success = (attacker_total > defender_total);  // ties go to defender
    endCheck(result.success);

    if (result.success) {
        if (action.knock_prone) {
            applyProne(bm, action.target_idx, action.attacker_idx);
            result.knocked_prone = bm.getAgentConditions(action.target_idx).prone;   // immune: no
            result.log_message = "\"" + std::string(attacker.agent->name()) + "\" knocked \"" + std::string(target.agent->name()) + "\" prone.";
        } else {
            // Push 5ft away
            int cells_moved = bm.forceMoveAgent(action.target_idx, attacker.origin, 5);
            result.push_ft_applied = cells_moved * 5;
            if (result.push_ft_applied > 0) {
                result.log_message = "\"" + std::string(attacker.agent->name()) + "\" pushed \"" + std::string(target.agent->name()) + "\" " + std::to_string(result.push_ft_applied) + " feet.";
            } else {
                result.log_message = "\"" + std::string(attacker.agent->name()) + "\" tried to push \"" + std::string(target.agent->name()) + "\" but they didn't move.";
            }
        }
    } else {
        result.log_message = "\"" + std::string(target.agent->name()) + "\" resisted the shove from \"" + std::string(attacker.agent->name()) + "\".";
    }

    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Objects — locked and barred doors
// ─────────────────────────────────────────────────────────────────────────────

PickLockResult CombatEngine::attemptPickLock(BattleMap& bm, int agent_idx, int door_id)
{
    PickLockResult result;
    auto agents = bm.placedAgents();

    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid agent index.";
        return result;
    }

    // Locate the door by id.
    const Door* door = nullptr;
    for (const Door& d : bm.doors()) {
        if (d.id == door_id) { door = &d; break; }
    }
    if (door == nullptr || door->hidden) {     // a secret door nobody has found is wall
        result.log_message = "No such door.";
        return result;
    }

    const auto& picker = agents[agent_idx];
    const std::string name = std::string(picker.agent->name());

    if (door->lair_lock) {
        result.valid = true;
        result.dc = 20;
        result.log_message = "\"" + name + "\" cannot pick a lock held by Strahd's magic.";
        return result;
    }
    if (!door->locked) {
        result.valid = true;
        result.dc = door->lock_dc;
        result.log_message = "\"" + name + "\" — that door isn't locked.";
        return result;
    }
    if (door->arcane_lock && door->arcane_suppressed_turns <= 0) {
        result.valid = true;
        result.dc = door->lock_dc;
        result.log_message = "\"" + name + "\" cannot pick an Arcane Lock.";
        return result;
    }

    const Agent::Stats st = getAgentStats(bm, agent_idx);
    int bonus = st.sleightOfHand();
    beginCheck(agent_idx);
    int d20 = checkD20(checkRoll(bm, agent_idx));

    result.valid   = true;
    result.roll    = d20;
    result.total   = d20 + bonus + checkBonus(bm, agent_idx);
    result.dc      = door->lock_dc;
    result.success = result.total >= result.dc;
    endCheck(result.success);

    if (result.success) {
        bm.unlockDoor(door_id);
        result.log_message = "\"" + name + "\" picks the lock (Sleight of Hand " +
                             std::to_string(result.total) + " vs DC " +
                             std::to_string(result.dc) + ").";
    } else {
        result.log_message = "\"" + name + "\" fails to pick the lock (Sleight of Hand " +
                             std::to_string(result.total) + " vs DC " +
                             std::to_string(result.dc) + ").";
    }
    log_("{}", result.log_message);
    return result;
}

BreakDoorResult CombatEngine::attemptBreakDoor(BattleMap& bm, int agent_idx, int door_id)
{
    BreakDoorResult result;
    auto agents = bm.placedAgents();

    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid agent index.";
        return result;
    }

    // Locate the door by id.
    const Door* door = nullptr;
    for (const Door& d : bm.doors()) {
        if (d.id == door_id) { door = &d; break; }
    }
    if (door == nullptr || door->hidden) {     // a secret door nobody has found is wall
        result.log_message = "No such door.";
        return result;
    }

    const auto& breaker = agents[agent_idx];
    const std::string name = std::string(breaker.agent->name());

    if (door->broken) {
        result.valid = true;
        result.log_message = "\"" + name + "\" — that door is already smashed off its frame.";
        return result;
    }
    if (door->open) {
        result.valid = true;
        result.log_message = "\"" + name + "\" — that door is already open.";
        return result;
    }

    // Effective DC: an active Arcane Lock stiffens the door by +10 (RAW). A suppressed
    // Arcane Lock (Knock) imposes no penalty.
    int dc = door->break_dc;
    if (door->arcane_lock && door->arcane_suppressed_turns <= 0) dc += 10;
    // Strahd's lair lock: a DC 20 Strength check forces the door OPEN (not off its frame).
    const bool lair_locked = door->lair_lock;
    if (lair_locked) dc = std::max(dc, 20);

    const Agent::Stats st = getAgentStats(bm, agent_idx);
    int bonus = st.athletics();
    beginCheck(agent_idx);
    int d20 = checkD20(checkRoll(bm, agent_idx, st.inLargeForm()));   // Large Form: Advantage

    result.valid   = true;
    result.roll    = d20;
    result.total   = d20 + bonus + checkBonus(bm, agent_idx);
    result.dc      = dc;
    result.success = result.total >= result.dc;
    endCheck(result.success);

    if (result.success && lair_locked) {
        bm.setDoorLairLock(door_id, false);
        bm.unlockDoor(door_id);
        bm.openDoor(door_id);
        result.log_message = "\"" + name + "\" forces open the door Strahd's magic held shut (Athletics " +
                             std::to_string(result.total) + " vs DC " +
                             std::to_string(result.dc) + ").";
    } else if (result.success) {
        bm.breakDoor(door_id);
        result.log_message = "\"" + name + "\" breaks the door down (Athletics " +
                             std::to_string(result.total) + " vs DC " +
                             std::to_string(result.dc) + ").";
    } else {
        result.log_message = "\"" + name + "\" fails to force the door (Athletics " +
                             std::to_string(result.total) + " vs DC " +
                             std::to_string(result.dc) + ").";
    }
    log_("{}", result.log_message);
    return result;
}

bool CombatEngine::conditionSaveAdvantage(const BattleMap& bm, int saver,
                                          std::string_view condition_name) const
{
    if (condition_name.empty()) return false;
    if (saver < 0 || saver >= static_cast<int>(bm.placedAgents().size())) return false;
    if (beguilingTwistAdvantage(bm, saver, condition_name)) return true;
    return bm.placedAgents()[static_cast<std::size_t>(saver)].agent->getStats()
               .hasConditionSaveAdv(condition_name);
}

FixedSaveSpec CombatEngine::buildFixedSaveSpec(const BattleMap& bm, int saver_idx, SaveAbility_t ab, int dc,
                                               FixedSaveRoller roller, std::string_view condition) const
{
    FixedSaveSpec f;
    if (saver_idx < 0 || saver_idx >= static_cast<int>(bm.placedAgents().size())) return f;
    f.valid = true;
    SpellSaveSpec& s = f.save;
    s.valid     = true;
    s.ability   = ab;
    s.dc        = dc;
    s.mod       = rules::saveModSpec(bm, saver_idx, ab);
    s.min_total = indomitableMightFloor(bm, saver_idx, ab);
    s.d20       = d20SpecFor(bm, saver_idx);
    s.d20.held  = ctx_.peekPendingAdvantage();   // roll() takes it on the d20
    if (roller == FixedSaveRoller::Fixed) {
        const Agent::Conditions c = bm.getAgentConditions(saver_idx);
        s.auto_fail = (c.paralyzed || c.stunned) && (ab == SaveStr || ab == SaveDex);
        s.d20.advantage    = saveAdvantageFor(bm, saver_idx, ab) || conditionSaveAdvantage(bm, saver_idx, condition);
        s.d20.disadvantage = curseSaveDisadvantage(bm, saver_idx, ab);
        const Agent::Stats st = bm.getAgentStats(saver_idx);
        // The roller returns on an automatic failure before its Legendary Resistance check (kept as
        // today's rule: RAW lets one turn any failed save).
        f.legendary = !s.auto_fail && st.hp_cur > 0 && st.legendary_resistance_current >= 1;
    } else {
        // A bare roll(20): no Halfling Luck, no armed Portent (only d20TestFor reads those).
        s.d20.luck          = false;
        s.d20.armed_portent = -1;
        s.d20.advantage     = roller == FixedSaveRoller::Menacing && conditionSaveAdvantage(bm, saver_idx, "Frightened");
    }
    return f;
}

bool CombatEngine::rollFixedDcSave(BattleMap& bm, int saver_idx, SaveAbility_t ab, int dc,
                                   const std::string& source, const std::string& condition_name)
{
    if (saver_idx < 0 || saver_idx >= static_cast<int>(bm.placedAgents().size())) return false;
    static constexpr const char* kNames[] = {"Str", "Dex", "Con", "Int", "Wis", "Cha"};
    const char* ab_name = (ab >= 0 && ab < 6) ? kNames[ab] : "?";
    const FixedSaveSpec spec = buildFixedSaveSpec(bm, saver_idx, ab, dc, FixedSaveRoller::Fixed, condition_name);
    if (spec.save.auto_fail) {
        log_("{}: {} automatically fails the {} save (DC {})", source,
             agentName(bm, saver_idx), ab_name, dc);
        return false;
    }
    const bool adv = spec.save.d20.advantage;
    const bool dis = spec.save.d20.disadvantage;
    // The encounter record (Step 5d): the save. Whoever is acting (the act) is its cause.
    RecRollScope rec_save(*ctx_.rec_, "save", saver_idx, -1, source);
    rec_save.ability(rules::saveAbbrev(ab));
    if (RecRoll* rr = rec_save.get(); rr && rr->target == saver_idx) rr->target = ctx_.rec_->actActor();
    if (adv) ctx_.rec_->advSource(+1, "save advantage");
    if (dis) ctx_.rec_->advSource(-1, "Curse of Weakness");
    int d20 = d20TestFor(bm, saver_idx, adv, dis);   // adv+dis cancel; Halfling Luck
    int total = d20 + saveModFor(bm, saver_idx, ab);
    total = applyIndomitableMight(bm, saver_idx, ab, total);
    bool saved = total >= dc;
    rec_save.d20(total, dc, saved ? "success" : "fail", false, d20 == 1);
    log_("{}: {} makes a {} save — {} vs DC {} → {}", source, agentName(bm, saver_idx),
         ab_name, total, dc, saved ? "SUCCEEDS" : "FAILS");
    if (!saved) {
        Agent::Stats s = bm.getAgentStats(saver_idx);
        if (spec.legendary) {
            s.legendary_resistance_current -= 1;
            bm.setAgentStats(saver_idx, s);
            log_("{} uses Legendary Resistance: the save succeeds", agentName(bm, saver_idx));
            saved = true;
            if (RecRoll* rr = rec_save.get()) rr->result = "success";
            ctx_.rec_->replaced(d20, d20, "Legendary Resistance", saver_idx);
        }
    }
    return saved;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Objects — chests (plans/archive/ITEMS_AND_CHESTS_PLAN.md)
// ─────────────────────────────────────────────────────────────────────────────

namespace {
bool chestTrapLive(const ChestTrap& t) noexcept { return t.armed && !t.disarmed && !t.fired; }
}

ChestTrapResult CombatEngine::triggerChestTrap(BattleMap& bm, int agent_idx, int chest_id)
{
    ChestTrapResult res;
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return res;
    const int ci = bm.chestIndex(chest_id);
    if (ci < 0) return res;
    ChestTrap trap = bm.chests()[static_cast<std::size_t>(ci)].trap;
    if (!chestTrapLive(trap)) return res;

    trap.fired = true;
    trap.found = true;   // everyone knows about it now
    bm.setChestTrap(chest_id, trap);
    res.fired   = true;
    res.save_dc = trap.save_dc;

    const std::string name = agentName(bm, agent_idx);
    const Agent::Conditions tc = bm.getAgentConditions(agent_idx);
    const bool auto_fail = (tc.paralyzed || tc.stunned || tc.unconscious) &&
                           (trap.save_ability == SaveStr || trap.save_ability == SaveDex);
    const Agent& tgt = *agents[static_cast<std::size_t>(agent_idx)].agent;
    bool adv = tgt.hasAdvantage();
    bool dis = tgt.hasDisadvantage();
    if (trap.save_ability == SaveDex && tc.restrained) dis = true;
    RecRollScope rec_sv(*ctx_.rec_, "save", agent_idx, -1, "Chest trap");   // Step 5d
    rec_sv.ability(rules::saveAbbrev(trap.save_ability));
    int d20;
    if (auto_fail)       d20 = 1;
    else                 d20 = d20TestFor(bm, agent_idx, adv, dis);
    const int mod = saveModFor(bm, agent_idx, trap.save_ability);
    res.save_roll = d20 + mod;
    res.saved     = !auto_fail && res.save_roll >= res.save_dc;
    rec_sv.d20(res.save_roll, res.save_dc, res.saved ? "success" : "fail", false, d20 == 1);

    int raw = trap.bonus;
    for (int i = 0; i < trap.num_dice; ++i) raw += roll(std::max(1, trap.die_size));
    raw = std::max(0, raw);
    if (res.saved) raw = trap.half_on_save ? raw / 2 : 0;

    const Agent::Stats none{};
    const Agent::Stats tstats = bm.getAgentStats(agent_idx);
    float mult = 1.0f;
    unsigned mask = 0u;
    if (trap.physical) {
        const int t = std::clamp(trap.damage_type, 0, static_cast<int>(NumPhysicalDamage_t) - 1);
        mult = effectivePhysicalDamageMult(none, tstats, static_cast<PhysicalDamage_t>(t), &bm, agent_idx);
    } else {
        const int t = std::clamp(trap.damage_type, 0, static_cast<int>(NumMagicDamage_t) - 1);
        mult = effectiveMagicDamageMult(none, tstats, static_cast<MagicDamage_t>(t), false, &bm, agent_idx);
        mask = 1u << static_cast<unsigned>(t);
    }
    res.damage = static_cast<int>(static_cast<float>(raw) * mult);

    res.log_message = "A trap goes off on \"" + name + "\"! Save " + std::to_string(res.save_roll)
                    + " vs DC " + std::to_string(res.save_dc)
                    + (auto_fail ? " (AUTO-FAIL)" : (res.saved ? " (saved)" : " (failed)"))
                    + ", " + std::to_string(res.damage) + " damage.";
    if (res.damage > 0) {
        damageAgent(bm, agent_idx, res.damage);
        processDamageTaken(bm, agent_idx, res.damage, mask);
        checkConcentrationOnDamage(bm, agent_idx, res.damage, -1);
    }
    if (bm.getAgentStats(agent_idx).hp_cur <= 0) {
        const Agent::Conditions dc = bm.getAgentConditions(agent_idx);
        if (!dc.unconscious && !dc.dead) applyUnconscious(bm, agent_idx);
    } else if (!res.saved && trap.poisons && !conditionImmune(bm, agent_idx, "Poisoned")) {
        Agent::Conditions nc = bm.getAgentConditions(agent_idx);
        nc.poisoned = true;
        bm.setAgentConditions(agent_idx, nc);
        res.poisoned = true;
        res.log_message += " \"" + name + "\" is Poisoned.";
    }
    log_("{}", res.log_message);
    return res;
}

namespace {
// Shared front matter of the chest checks: the agent and chest exist. Fills the
// failure message and returns nullptr when they don't.
const Chest* findChestFor(const BattleMap& bm, int agent_idx, int chest_id, ChestCheckResult& r)
{
    if (agent_idx < 0 || agent_idx >= static_cast<int>(bm.placedAgents().size())) {
        r.log_message = "Invalid agent index.";
        return nullptr;
    }
    const int ci = bm.chestIndex(chest_id);
    if (ci < 0) {
        r.log_message = "No such chest.";
        return nullptr;
    }
    return &bm.chests()[static_cast<std::size_t>(ci)];
}

std::string checkText(const char* skill, const ChestCheckResult& r)
{
    return std::string("(") + skill + " " + std::to_string(r.total) + " vs DC "
         + std::to_string(r.dc) + ")";
}
}  // namespace

// A pick or disarm that failed by 5 or more sets the trap off, unless the picker can still add
// Knowledge from a Past Life (D10): then it waits (trap_deferred) on the caller's offer.
void CombatEngine::failedChestCheckTrap(BattleMap& bm, int agent_idx, int chest_id, ChestCheckResult& r)
{
    if (canPastLife(bm, agent_idx)) { r.trap_deferred = true; return; }
    r.trap = triggerChestTrap(bm, agent_idx, chest_id);
}

ChestCheckResult CombatEngine::attemptPickChestLock(BattleMap& bm, int agent_idx, int chest_id)
{
    ChestCheckResult r;
    const Chest* c = findChestFor(bm, agent_idx, chest_id, r);
    if (c == nullptr) return r;
    const std::string name = agentName(bm, agent_idx);
    r.dc = c->lock_dc;
    if (!c->locked) {
        r.valid = true;
        r.log_message = "\"" + name + "\" — that chest isn't locked.";
        return r;
    }
    if (c->arcane_lock && c->arcane_suppressed_turns <= 0) {
        r.valid = true;
        r.log_message = "\"" + name + "\" cannot pick an Arcane Lock.";
        return r;
    }
    const Agent::Stats st = getAgentStats(bm, agent_idx);
    r.valid   = true;
    beginCheck(agent_idx);
    r.roll    = checkD20(checkRoll(bm, agent_idx));
    r.total   = r.roll + st.sleightOfHand() + checkBonus(bm, agent_idx);
    r.success = r.total >= r.dc;
    endCheck(r.success);
    if (r.success) {
        bm.unlockChest(chest_id);
        r.log_message = "\"" + name + "\" picks the chest's lock " + checkText("Sleight of Hand", r) + ".";
    } else {
        r.log_message = "\"" + name + "\" fails to pick the chest's lock " + checkText("Sleight of Hand", r) + ".";
    }
    log_("{}", r.log_message);
    if (!r.success && r.total <= r.dc - 5) failedChestCheckTrap(bm, agent_idx, chest_id, r);
    return r;
}

ChestCheckResult CombatEngine::attemptBreakChest(BattleMap& bm, int agent_idx, int chest_id)
{
    ChestCheckResult r;
    const Chest* c = findChestFor(bm, agent_idx, chest_id, r);
    if (c == nullptr) return r;
    const std::string name = agentName(bm, agent_idx);
    if (c->broken || c->open) {
        r.valid = true;
        r.log_message = "\"" + name + "\" — that chest is already open.";
        return r;
    }
    r.dc = c->break_dc + ((c->arcane_lock && c->arcane_suppressed_turns <= 0) ? 10 : 0);
    const Agent::Stats st = getAgentStats(bm, agent_idx);
    r.valid   = true;
    beginCheck(agent_idx);
    r.roll    = checkD20(checkRoll(bm, agent_idx, st.inLargeForm()));   // Large Form: Advantage
    r.total   = r.roll + st.athletics() + checkBonus(bm, agent_idx);
    r.success = r.total >= r.dc;
    endCheck(r.success);
    if (r.success) {
        bm.breakChest(chest_id);
        r.log_message = "\"" + name + "\" smashes the chest open " + checkText("Athletics", r) + ".";
    } else {
        r.log_message = "\"" + name + "\" fails to force the chest " + checkText("Athletics", r) + ".";
    }
    log_("{}", r.log_message);
    if (r.success) r.trap = triggerChestTrap(bm, agent_idx, chest_id);
    return r;
}

ChestCheckResult CombatEngine::attemptFindChestTrap(BattleMap& bm, int agent_idx, int chest_id)
{
    ChestCheckResult r;
    const Chest* c = findChestFor(bm, agent_idx, chest_id, r);
    if (c == nullptr) return r;
    const std::string name = agentName(bm, agent_idx);
    const ChestTrap trap = c->trap;
    const Agent::Stats st = getAgentStats(bm, agent_idx);
    const int perception    = st.passivePerception() - 10;
    int investigation = (st.intel - 10) / 2;   // no Investigation proficiency is modelled
    if (st.intel < 10 && (st.intel - 10) % 2 != 0) --investigation;
    r.valid = true;
    beginCheck(agent_idx);
    r.roll  = checkD20(checkRoll(bm, agent_idx));
    r.total = r.roll + std::max(perception, investigation) + checkBonus(bm, agent_idx);
    r.dc    = trap.detect_dc;
    // Only a live, unfound trap makes this a check that can fail (no trap: nothing to find).
    endCheck(!(chestTrapLive(trap) && !trap.found) || r.total >= r.dc);
    if (chestTrapLive(trap) && !trap.found && r.total >= r.dc) {
        ChestTrap t = trap;
        t.found = true;
        bm.setChestTrap(chest_id, t);
        r.success = true;
        r.log_message = "\"" + name + "\" finds a trap on the chest (search "
                      + std::to_string(r.total) + ").";
    } else if (chestTrapLive(trap) && trap.found) {
        r.success = true;
        r.log_message = "\"" + name + "\" — the trap on this chest is already found.";
    } else {
        r.log_message = "\"" + name + "\" searches the chest and finds no trap (search "
                      + std::to_string(r.total) + ").";
    }
    log_("{}", r.log_message);
    return r;
}

ChestCheckResult CombatEngine::attemptDisarmChestTrap(BattleMap& bm, int agent_idx, int chest_id)
{
    ChestCheckResult r;
    const Chest* c = findChestFor(bm, agent_idx, chest_id, r);
    if (c == nullptr) return r;
    const std::string name = agentName(bm, agent_idx);
    const ChestTrap trap = c->trap;
    if (!chestTrapLive(trap) || !trap.found) {
        r.valid = true;
        r.log_message = "\"" + name + "\" — there is no known trap on that chest to disarm.";
        return r;
    }
    const Agent::Stats st = getAgentStats(bm, agent_idx);
    r.valid   = true;
    beginCheck(agent_idx);
    r.roll    = checkD20(checkRoll(bm, agent_idx));
    r.total   = r.roll + st.sleightOfHand() + checkBonus(bm, agent_idx);
    r.dc      = trap.disarm_dc;
    r.success = r.total >= r.dc;
    endCheck(r.success);
    if (r.success) {
        ChestTrap t = trap;
        t.disarmed = true;
        bm.setChestTrap(chest_id, t);
        r.log_message = "\"" + name + "\" disarms the chest's trap " + checkText("Sleight of Hand", r) + ".";
    } else {
        r.log_message = "\"" + name + "\" fails to disarm the trap " + checkText("Sleight of Hand", r) + ".";
    }
    log_("{}", r.log_message);
    if (!r.success && r.total <= r.dc - 5) failedChestCheckTrap(bm, agent_idx, chest_id, r);
    return r;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Grapple
// ─────────────────────────────────────────────────────────────────────────────

GrappleResult CombatEngine::resolveGrapple(BattleMap& bm, int attacker_idx, int target_idx,
                                           bool contested, int escape_dc_override) noexcept
{
    GrappleResult result;
    auto agents = bm.placedAgents();
    if (attacker_idx < 0 || attacker_idx >= static_cast<int>(agents.size()) ||
        target_idx   < 0 || target_idx   >= static_cast<int>(agents.size()) ||
        attacker_idx == target_idx) {
        return result;
    }

    auto& attacker = agents[attacker_idx];
    auto& target   = agents[target_idx];

    // Condition Immunity (Grappled): the grapple simply fails — no contest is rolled.
    if (conditionImmune(bm, target_idx, "Grappled")) {
        result.valid = true;
        result.log_message = std::string("\"") + std::string(target.agent->name()) +
                             "\" is immune to being Grappled";
        return result;
    }

    // Attacker Athletics: d20 + STR mod + proficiency (grapple assumed proficient).
    int attacker_str_mod = (attacker.agent->getStats().str - 10) / 2;
    auto attacker_stats = getAgentStats(bm, attacker_idx);
    int attacker_prof = attacker_stats.prof_bonus;

    noteTimeStopTouch(bm, attacker_idx, target_idx);   // Time Stop (SP7)
    result.valid = true;
    if (contested) {
        // Halfling Luck; Goliath Large Form: Advantage on Strength checks.
        beginCheck(attacker_idx);   // recorded for Past Life (D10)
        int attacker_d20 = checkD20(d20TestFor(bm, attacker_idx, attacker_stats.inLargeForm(),
                                                     checkDisadvantage(bm, attacker_idx)));
        int attacker_total = attacker_d20 + attacker_str_mod + attacker_prof
                           + checkBonus(bm, attacker_idx);
        // Defender: max(Athletics, Acrobatics) = max(STR, DEX) + the same d20.
        int target_str_mod = (target.agent->getStats().str - 10) / 2;
        int target_dex_mod = (target.agent->getStats().dex - 10) / 2;
        int target_d20 = checkContestD20(target_idx,
                                         d20TestFor(bm, target_idx, false, checkDisadvantage(bm, target_idx)));
        int defender_total = std::max(target_d20 + target_str_mod, target_d20 + target_dex_mod);
        result.attacker_roll = attacker_total;
        result.defender_roll = defender_total;
        result.success = (attacker_total > defender_total);  // ties go to defender
        endCheck(result.success);
    } else {
        // Automatic on a qualifying hit (the attack already landed).
        result.success = true;
    }

    if (result.success) {
        // Fixed escape DC override, else the standard 10 + STR mod + proficiency.
        result.escape_dc = (escape_dc_override > 0) ? escape_dc_override
                                                    : (10 + attacker_str_mod + attacker_prof);
        applyGrappled(bm, target_idx, attacker_idx, result.escape_dc);
        result.log_message = std::string("\"") + std::string(attacker.agent->name()) + "\" grapples \"" +
                             std::string(target.agent->name()) + "\" (escape DC " +
                             std::to_string(result.escape_dc) + ")";
    } else {
        result.log_message = std::string("\"") + std::string(attacker.agent->name()) + "\" fails to grapple \"" +
                             std::string(target.agent->name()) + "\" (attacker " + std::to_string(result.attacker_roll) +
                             " vs defender " + std::to_string(result.defender_roll) + ")";
    }
    return result;
}

GrappleResult CombatEngine::executeGrapple(BattleMap& bm, const GrappleAction& action)
{
    GrappleResult result;
    auto agents = bm.placedAgents();

    // Validate indices
    if (action.attacker_idx < 0 || action.attacker_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid attacker index.";
        return result;
    }
    if (action.target_idx < 0 || action.target_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid target index.";
        return result;
    }
    if (action.attacker_idx == action.target_idx) {
        result.log_message = "Cannot grapple yourself.";
        return result;
    }

    auto& attacker = agents[action.attacker_idx];
    auto& target = agents[action.target_idx];

    // Check adjacency (within 5ft), measured between the two footprints so a
    // Large or bigger creature reaches from every edge, not just its origin cell.
    if (footprintDistance(attacker.origin, attacker.agent->getSize(),
                          target.origin, target.agent->getSize()) > 1) {
        result.log_message = "Target is not adjacent (within 5 feet).";
        return result;
    }
    // Adjacent is not enough on a drawn map: an edge wall can stand between the two.
    if (!bm.hasLineOfSight(attacker.origin, attacker.agent->getSize(),
                           target.origin, target.agent->getSize())) {
        result.log_message = "A wall is in the way.";
        return result;
    }

    // Standalone Grapple action: contested check, computed escape DC.
    return resolveGrapple(bm, action.attacker_idx, action.target_idx,
                          /*contested=*/true, /*escape_dc_override=*/0);
}

GrappleEscapeResult CombatEngine::executeGrappleEscape(BattleMap& bm, int agent_idx)
{
    GrappleEscapeResult result;
    auto agents = bm.placedAgents();

    // Validate index
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid agent index.";
        return result;
    }

    Agent::Conditions cond = getAgentConditions(bm, agent_idx);

    // Check if actually grappled
    if (!cond.grappled) {
        result.log_message = "Not grappled.";
        return result;
    }

    result.valid = true;
    result.escape_dc = cond.grapple_escape_dc;

    // Get agent stats
    auto stats = getAgentStats(bm, agent_idx);
    int str_mod = (stats.str - 10) / 2;
    int dex_mod = (stats.dex - 10) / 2;

    // Roll best of STR (Athletics) or DEX (Acrobatics). Goliath Powerful Build: Advantage
    // (Large Form's Advantage on Strength checks adds nothing more).
    const bool powerful = stats.hasPowerfulBuild();
    beginCheck(agent_idx);   // recorded for Past Life (D10)
    int str_d20 = checkD20(d20TestFor(bm, agent_idx, powerful || stats.inLargeForm(), checkDisadvantage(bm, agent_idx)));   // Halfling Luck
    int dex_d20 = checkD20(d20TestFor(bm, agent_idx, powerful, checkDisadvantage(bm, agent_idx)));
    int str_roll = str_d20 + str_mod;
    int dex_roll = dex_d20 + dex_mod;
    result.escape_roll = std::max(str_roll, dex_roll) + checkBonus(bm, agent_idx);
    endCheck(result.escape_roll >= result.escape_dc);

    // Check success
    if (result.escape_roll >= result.escape_dc) {
        result.success = true;
        cond.grappled = false;
        cond.grappler_idx = -1;
        setAgentConditions(bm, agent_idx, cond);
        result.log_message = std::string("\"") + std::string(agents[agent_idx].agent->name()) + "\" escapes grapple! (rolled " +
                            std::to_string(result.escape_roll) + " vs DC " + std::to_string(result.escape_dc) + ")";
    } else {
        result.log_message = std::string("\"") + std::string(agents[agent_idx].agent->name()) + "\" fails to escape grapple (rolled " +
                            std::to_string(result.escape_roll) + " vs DC " + std::to_string(result.escape_dc) + ")";
    }

    return result;
}

} // namespace rpg
