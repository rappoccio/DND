// ─────────────────────────────────────────────────────────────────────────────
//  combat_wizard.cpp  –  CombatEngine Wizard features
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  Subclasses: Diviner, Abjurer, Evoker.
//  Contents: Portent dice, Arcane Ward charging, Projected Ward (5c.5), Sculpt Spells (5c.5).
//
//  Split out of combat_riders.cpp and combat_resources.cpp in COMBAT_REFACTOR_PLAN.md R6
//  (plans/archive/COMBAT_CLASS_SPLIT_PLAN.md).
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace rpg {

bool CombatEngine::usePortentDie(BattleMap& bm, int agent_idx, int die_index, int current_round) noexcept
{
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return false;

    Agent::Stats stats = bm.getAgentStats(agent_idx);

    // Check if Diviner wizard with Portent Dice resource
    if (stats.lacksClass(Wizard) || stats.wizard_subclass != DivinierPath) {
        log_("{} is not a Diviner Wizard", agentName(bm, agent_idx));
        return false;
    }

    auto* portent_res = stats.getResource("Portent Dice");
    if (!portent_res) {
        log_("{} has no Portent Dice resource", agentName(bm, agent_idx));
        return false;
    }

    // Check if this agent already used a portent this round
    auto it = ctx_.agent_portent_round_used_.find(agent_idx);
    if (it != ctx_.agent_portent_round_used_.end() && it->second == current_round) {
        log_("{} already used Portent Dice in round {}", agentName(bm, agent_idx), current_round);
        return false;
    }

    // Check if die_index is valid and portent_dice has that index
    if (die_index < 0 || die_index >= static_cast<int>(stats.portent_dice.size())) {
        log_("{} has no portent die at index {}", agentName(bm, agent_idx), die_index);
        return false;
    }

    // Get the die value and remove it from the deque
    int die_value = stats.portent_dice[static_cast<std::size_t>(die_index)];
    stats.portent_dice.erase(stats.portent_dice.begin() + die_index);

    // Decrement the resource
    portent_res = stats.getResource("Portent Dice");
    if (portent_res) {
        portent_res->current = std::max(0, portent_res->current - 1);
    }

    // Set pending portent for next roll
    ctx_.pending_portent_die_ = die_value;

    // Track that this agent used a portent in this round
    ctx_.agent_portent_round_used_[agent_idx] = current_round;

    // Save stats back
    bm.setAgentStats(agent_idx, stats);

    log_("{} using Portent Die: value={}, remaining={}/{}",
         agentName(bm, agent_idx), die_value, portent_res ? portent_res->current : 0,
         portent_res ? portent_res->max : 0);

    return true;
}

void CombatEngine::regeneratePortentDice(BattleMap& bm, int agent_idx) noexcept
{
    RecRollScope rec_roll(*ctx_.rec_, "other", agent_idx, -1, "Portent");   // Step 5d (the foretold d20s)
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return;

    Agent::Stats stats = bm.getAgentStats(agent_idx);

    // Check if Diviner wizard
    if (stats.lacksClass(Wizard) || stats.wizard_subclass != DivinierPath) {
        return;
    }

    auto* portent_res = stats.getResource("Portent Dice");
    if (!portent_res) {
        return;
    }

    // Clear old dice and roll new ones
    stats.portent_dice.clear();
    int count = portent_res->current;  // Use current after long rest restoration
    for (int i = 0; i < count; ++i) {
        stats.portent_dice.push_back(roll(20));
    }

    // Save stats back
    bm.setAgentStats(agent_idx, stats);

    log_("{} regenerated {} Portent Dice: [{}]",
         agentName(bm, agent_idx), count,
         [&]() {
             std::string vals;
             for (int i = 0; i < static_cast<int>(stats.portent_dice.size()); ++i) {
                 if (i > 0) vals += ", ";
                 vals += std::to_string(stats.portent_dice[static_cast<std::size_t>(i)]);
             }
             return vals;
         }());
}

// Portent automation (NPC_LEARNING_PLAN 5c.4). The Diviner's script: "Portent forces a low roll on an
// enemy's save against its control spell". 2024 RAW: replace a D20 Test of a creature you can see,
// chosen before the roll, once per turn. Called at the start of every cast; a no-op unless the caster
// is an automated Diviner casting a save spell that imposes a condition on a failed save.
void CombatEngine::npcArmPortent(BattleMap& bm, const SpellAction& action)
{
    portentDisarm(bm);                                     // never carry an arming into a new cast
    const auto& agents = bm.placedAgents();
    const int n  = static_cast<int>(agents.size());
    const int me = action.caster_idx;
    if (me < 0 || me >= n) return;
    const PlacedAgent& cp = agents[static_cast<std::size_t>(me)];
    if (!cp.is_npc_automated) return;
    {
        const Agent::Stats st = bm.getAgentStats(me);
        if (st.lacksClass(Wizard) || st.wizard_subclass != DivinierPath ||
            st.classLevel(CharacterClass::Wizard) < 3) return;
        const Resource* res = st.getResource("Portent Dice");
        if (!res || res->current <= 0) return;
        const auto it = portent_turn_used_.find(me);
        if (it != portent_turn_used_.end() && it->second == ctx_.turnCounter_) return;   // once per turn
    }
    const auto& spells = bm.getAgentSpells(me);
    if (action.spell_idx < 0 || action.spell_idx >= static_cast<int>(spells.size())) return;
    const Spell& sp = spells[static_cast<std::size_t>(action.spell_idx)];
    if (sp.attack_type != Spell::Save) return;
    bool control = false;
    for (const auto& c : sp.conditions)
        if (c.requires_save && !c.applies_on_save_success) { control = true; break; }
    if (!control) return;

    std::vector<int> targets;
    if (sp.geometry == Spell::Single || sp.geometry == Spell::Multiple)
        targets = action.target_indices;
    else if (!(sp.geometry == Spell::Sphere && sp.moves_with_caster))
        targets = resolveAoeTargets(bm, sp, me, action.aoe_col, action.aoe_row, action.aoe_col2, action.aoe_row2);
    if (targets.empty()) return;

    // The dice are rolled on first need (nothing rolls them at combat start; a long rest refills them).
    if (bm.getAgentStats(me).portent_dice.empty()) regeneratePortentDice(bm, me);
    Agent::Stats st = bm.getAgentStats(me);
    if (st.portent_dice.empty()) return;
    const auto lo = std::min_element(st.portent_dice.begin(), st.portent_dice.end());
    const int  v  = *lo;
    const int  dc = rules::spellSaveDcFor(cp, sp);

    // The enemy most likely to pass otherwise (the best save) among those the die makes fail.
    int best = -1, best_mod = 0;
    for (int t : targets) {
        if (t < 0 || t >= n || !npcAttackable(bm, me, t) || !canSee(bm, me, t)) continue;
        // The encounter record (Step 5d): this estimate rolls a target's Bless/Bane d4 for real.
        RecRollScope rec_est(*ctx_.rec_, "other", me, t, "Portent estimate");
        const int mod = saveModFor(bm, t, sp.save_ability);
        if (v + mod >= dc) continue;
        if (best < 0 || mod > best_mod) { best = t; best_mod = mod; }
    }
    if (best < 0) return;

    st.portent_dice.erase(lo);
    if (Resource* res = st.getResource("Portent Dice")) res->current = std::max(0, res->current - 1);
    bm.setAgentStats(me, st);
    portent_armed_target_ = best;
    portent_armed_value_  = v;
    portent_armed_owner_  = me;
    portent_turn_used_[me] = ctx_.turnCounter_;
    log_("{} uses Portent: {}'s save against {} will roll {}", agentName(bm, me), agentName(bm, best),
         sp.name, v);
    recordNpcAnnounce(me, best, agentName(bm, me) + " uses Portent!");
}

void CombatEngine::portentDisarm(BattleMap& bm)
{
    if (portent_armed_target_ < 0) return;
    const int owner = portent_armed_owner_;
    if (owner >= 0 && owner < static_cast<int>(bm.placedAgents().size())) {
        Agent::Stats st = bm.getAgentStats(owner);
        st.portent_dice.push_back(portent_armed_value_);
        if (Resource* res = st.getResource("Portent Dice")) res->current = std::min(res->max, res->current + 1);
        bm.setAgentStats(owner, st);
        portent_turn_used_.erase(owner);
        log_("{}'s Portent die ({}) goes unused", agentName(bm, owner), portent_armed_value_);
    }
    portent_armed_target_ = -1;
    portent_armed_owner_  = -1;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Moved from combat_spells.cpp (COMBAT_CLASS_SPLIT_PLAN.md R6c)
// ─────────────────────────────────────────────────────────────────────────────

bool CombatEngine::expendArcaneWardSlot(BattleMap& bm, int agent_idx, int slot_level) noexcept
{
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return false;

    Agent::Stats stats = bm.getAgentStats(agent_idx);

    // Validate: Abjurer L3+ with active ward
    if (stats.lacksClass(Wizard) || stats.wizard_subclass != AbjurerPath ||
        stats.classLevel(CharacterClass::Wizard) < 3 || stats.temp_hp <= 0) {
        return false;
    }

    // Validate: slot_level is valid (1-9)
    if (slot_level < 1 || slot_level > 9) return false;

    // Validate: agent has remaining spell slot at this level
    if (stats.spell_slots_remaining[static_cast<std::size_t>(slot_level - 1)] <= 0) {
        return false;
    }

    // Expend the slot
    stats.spell_slots_remaining[static_cast<std::size_t>(slot_level - 1)]--;

    // Charge the ward
    int max_ward = 2 * stats.classLevel(CharacterClass::Wizard) + (stats.intel - 10) / 2;
    int ward_gain = 2 * slot_level;
    stats.temp_hp = std::min(stats.temp_hp + ward_gain, max_ward);

    // Save stats back
    bm.setAgentStats(agent_idx, stats);

    log_("{} expends Level {} slot, Arcane Ward now {}/{}",
         agentName(bm, agent_idx), slot_level, stats.temp_hp, max_ward);

    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
//  Projected Ward (Abjurer L6) and Sculpt Spells (Evoker L6) — NPC_LEARNING_PLAN.md 5c.5
// ─────────────────────────────────────────────────────────────────────────────

bool CombatEngine::canProjectedWard(const BattleMap& bm, int reactor_idx, int protected_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (reactor_idx < 0 || reactor_idx >= n || protected_idx < 0 || protected_idx >= n) return false;
    if (reactor_idx == protected_idx) return false;        // its own ward already shields it
    if (bm.isAgentOnDeck(reactor_idx)) return false;
    const PlacedAgent& rp = agents[static_cast<std::size_t>(reactor_idx)];
    if (rp.removed_from_play) return false;
    const Agent::Stats s = bm.getAgentStats(reactor_idx);
    if (s.hp_cur <= 0 || s.lacksClass(Wizard) || s.wizard_subclass != AbjurerPath ||
        s.classLevel(CharacterClass::Wizard) < 6 || s.temp_hp <= 0) return false;
    if (!canTakeReaction(bm.getAgentConditions(reactor_idx))) return false;
    if (!areAllies(bm, reactor_idx, protected_idx)) return false;
    const PlacedAgent& pp = agents[static_cast<std::size_t>(protected_idx)];
    if (pp.removed_from_play || pp.on_deck || bm.getAgentStats(protected_idx).hp_cur <= 0) return false;
    if (rules::untouchableApart(bm, reactor_idx, protected_idx)) return false;
    if (!canSee(bm, reactor_idx, protected_idx)) return false;
    return footprintDistance(rp.origin, rp.agent->getSize(), pp.origin, pp.agent->getSize()) <= 6;
}

int CombatEngine::absorbProjectedWard(BattleMap& bm, int reactor_idx, int protected_idx, int damage)
{
    if (damage <= 0) return damage;
    Agent::Stats s = bm.getAgentStats(reactor_idx);
    const int soaked = std::min(s.temp_hp, damage);
    s.temp_hp -= soaked;
    bm.setAgentStats(reactor_idx, s);
    Agent::Conditions c = bm.getAgentConditions(reactor_idx);
    c.reaction_used = true;
    bm.setAgentConditions(reactor_idx, c);
    log_("{}: Projected Ward — the Arcane Ward absorbs {} damage meant for {} ({} ward left)",
         agentName(bm, reactor_idx), soaked, agentName(bm, protected_idx), s.temp_hp);
    recordNpcAnnounce(reactor_idx, protected_idx,
                      std::format("{} uses Projected Ward!", agentName(bm, reactor_idx)));
    return damage - soaked;
}

bool CombatEngine::applyProjectedWardToHit(BattleMap& bm, int reactor_idx, int protected_idx, AttackResult& r)
{
    if (!r.hit || r.total_damage <= 0) return false;
    if (!canProjectedWard(bm, reactor_idx, protected_idx)) return false;
    const int before = r.total_damage;
    r.total_damage = absorbProjectedWard(bm, reactor_idx, protected_idx, before);
    r.damage_breakdown.push_back({"projected ward", r.total_damage - before});   // negative: absorbed
    ctx_.rec_->addToRoll(r.rec_damage_roll, "Projected Ward", r.total_damage - before);   // E20
    return true;
}

std::vector<int> CombatEngine::projectedWardReactors(const BattleMap& bm, int source_idx, int protected_idx) const
{
    std::vector<int> out;
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int i = 0; i < n; ++i)
        if (i != source_idx && canProjectedWard(bm, i, protected_idx)) out.push_back(i);
    return out;
}

bool CombatEngine::maybeProjectedWardInline(BattleMap& bm, const Attack& action, AttackResult& r)
{
    // Auto/RL only: the GUI (no decider) gets the suspendable window in advanceAttack.
    if (!decider_ || !r.hit || r.total_damage <= 0) return false;
    bool any = false;
    for (int abj : projectedWardReactors(bm, action.attacker_idx, action.target_idx)) {
        if (!r.hit || r.total_damage <= 0) break;
        if (!canProjectedWard(bm, abj, action.target_idx)) continue;
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnHit;
        ctx.reactor_idx = abj;
        ctx.source_idx  = action.attacker_idx;
        ctx.damage      = r.total_damage;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
            std::format("Projected Ward (your Arcane Ward absorbs the damage to {})",
                        agentName(bm, action.target_idx)), "ProjectedWard"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) continue;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        if (opt.kind != ReactionOption::Feature || opt.feature != "ProjectedWard") continue;
        any |= applyProjectedWardToHit(bm, abj, action.target_idx, r);
    }
    return any;
}

int CombatEngine::spellDamageWards(BattleMap& bm, int caster_idx, int tgt_idx, Agent::Stats& tgt_stats, int damage)
{
    damage = applyBastionWard(bm, tgt_idx, tgt_stats, damage);
    if (damage <= 0) return damage;
    const auto& agents = bm.placedAgents();
    // Any Abjurer on the target's side, the caster included (an Evocation that catches its own ally).
    for (int abj : projectedWardReactors(bm, -1, tgt_idx)) {
        if (damage <= 0) break;
        if (!canProjectedWard(bm, abj, tgt_idx)) continue;
        bool take = false;
        if (decider_) {
            ReactionCtx ctx;
            ctx.window      = ReactionWindow::OnHit;
            ctx.reactor_idx = abj;
            ctx.source_idx  = caster_idx;
            ctx.damage      = damage;
            ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                std::format("Projected Ward (your Arcane Ward absorbs the damage to {})",
                            agentName(bm, tgt_idx)), "ProjectedWard"});
            ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
            const ReactionResponse resp = decider_->chooseReaction(ctx);
            take = resp.option >= 0 && resp.option < static_cast<int>(ctx.options.size()) &&
                   ctx.options[static_cast<std::size_t>(resp.option)].feature == "ProjectedWard";
        } else {
            take = agents[static_cast<std::size_t>(abj)].is_npc_automated;   // a human isn't asked mid-spell
        }
        if (take) damage = absorbProjectedWard(bm, abj, tgt_idx, damage);
    }
    return damage;
}

std::vector<int> CombatEngine::sculptSpellsPicks(const BattleMap& bm, int caster_idx, const Spell& sp,
                                                 int spell_level, const std::vector<int>& hit,
                                                 const std::vector<int>& already_safe) const
{
    std::vector<int> out;
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster_idx < 0 || caster_idx >= n) return out;
    if (sp.geometry == Spell::Single || sp.geometry == Spell::Multiple || sp.school != Spell::Evocation)
        return out;
    const Agent::Stats s = bm.getAgentStats(caster_idx);
    if (s.lacksClass(Wizard) || s.wizard_subclass != EvokerPath || s.classLevel(CharacterClass::Wizard) < 6)
        return out;
    const int cap = 1 + std::max(0, spell_level);
    for (int t : hit) {
        if (static_cast<int>(out.size()) >= cap) break;
        if (t == caster_idx || t < 0 || t >= n || !areAllies(bm, caster_idx, t)) continue;
        if (std::find(already_safe.begin(), already_safe.end(), t) != already_safe.end()) continue;
        if (std::find(out.begin(), out.end(), t) != out.end()) continue;
        if (!canSee(bm, caster_idx, t)) continue;
        out.push_back(t);
    }
    return out;
}

} // namespace rpg
