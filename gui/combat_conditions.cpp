// ─────────────────────────────────────────────────────────────────────────────
//  combat_conditions.cpp  –  CombatEngine status-effect application + lifecycle
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  Sections:
//    · ConditionTracker      — the container itself (condition_tracker.hpp, R4c)
//                              plus ActiveAgentCondition's JSON mapping
//    · Condition application — apply* status setters (Paralyzed, Blinded, …),
//                              updateDarknessBlinding, dropAgentWeapons
//    · Condition lifecycle   — addAgentCondition, removeAgentCondition,
//                              activeAgentConditions, tickAgentConditions,
//                              tickAgentConditionsForCaster
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "condition_tracker.hpp"
#include "rules.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace rpg {

// ─────────────────────────────────────────────────────────────────────────────
//  ConditionTracker  (COMBAT_REFACTOR_PLAN.md R4c)
//
//  The container half of what used to be CombatEngine's conditions_.all() /
//  nextConditionId_ / petrifySnapshots_ / gaseousSnapshots_. The effect logic that
//  drives it stays below, on CombatEngine — see condition_tracker.hpp for where the
//  line is drawn and why.
// ─────────────────────────────────────────────────────────────────────────────

void ConditionTracker::append(const ActiveAgentCondition& cond)
{
    active_.push_back(cond);
}

bool ConditionTracker::take(int condition_id, ActiveAgentCondition& out)
{
    auto it = std::find_if(active_.begin(), active_.end(),
                           [condition_id](const ActiveAgentCondition& c) { return c.condition_id == condition_id; });
    if (it == active_.end())
        return false;
    out = *it;
    active_.erase(it);
    return true;
}

void ConditionTracker::dropByIds(const std::vector<int>& ids)
{
    std::vector<ActiveAgentCondition> remaining;
    for (const auto& cond : active_) {
        if (std::find(ids.begin(), ids.end(), cond.condition_id) == ids.end())
            remaining.push_back(cond);
    }
    active_ = remaining;
}

// ── ActiveAgentCondition ↔ JSON ──────────────────────────────────────────────
// Free functions rather than members so battle_map.hpp (included by nearly every TU)
// gains no nlohmann dependency. Enums round-trip through their underlying int.
namespace {

nlohmann::json conditionToJson(const ActiveAgentCondition& c)
{
    return nlohmann::json{
        {"agent_idx", c.agent_idx},
        {"caster_idx", c.caster_idx},
        {"spell_idx", c.spell_idx},
        {"condition_name", c.condition_name},
        {"turns_remaining", c.turns_remaining},
        {"next_save_turn", c.next_save_turn},
        {"save_ability", static_cast<int>(c.save_ability)},
        {"save_dc", c.save_dc},
        {"save_repeat_turns", c.save_repeat_turns},
        {"save_at_end_of_turn", c.save_at_end_of_turn},
        {"condition_id", c.condition_id},
        {"cast_level", c.cast_level},
        {"on_damage", static_cast<int>(c.on_damage)},
        {"fail_into", c.fail_into},
        {"ends_at_caster_turn_end", c.ends_at_caster_turn_end},
        {"dot_dice", c.dot_dice},
        {"dot_die_size", c.dot_die_size},
        {"dot_flat_bonus", c.dot_flat_bonus},
        {"dot_damage_type", static_cast<int>(c.dot_damage_type)},
        {"prevents_healing", c.prevents_healing},
        {"dot_on_failed_save", c.dot_on_failed_save},
        {"delayed_trigger", c.delayed_trigger},
        {"delay_dice", c.delay_dice},
        {"delay_die_size", c.delay_die_size},
        {"delay_flat_bonus", c.delay_flat_bonus},
        {"delay_damage_type", static_cast<int>(c.delay_damage_type)},
        {"delay_requires_save", c.delay_requires_save},
        {"delay_half_on_save", c.delay_half_on_save},
        {"delay_drop_to_zero", c.delay_drop_to_zero},
        {"delay_auto_on_expire", c.delay_auto_on_expire},
        {"delay_label", c.delay_label},
        {"kickback_dice", c.kickback_dice},
        {"kickback_die_size", c.kickback_die_size},
        {"kickback_damage_type", static_cast<int>(c.kickback_damage_type)},
        {"curse_disadv_ability", c.curse_disadv_ability},
        {"curse_vuln_type_code", c.curse_vuln_type_code},
        {"curse_vuln_prev_mult", c.curse_vuln_prev_mult},
        {"banish_sends_home", c.banish_sends_home},
        {"banish_prev_untouchable", c.banish_prev_untouchable},
        {"arcane_shot", c.arcane_shot},
        {"prison_col", c.prison_col},
        {"prison_row", c.prison_row},
        {"prison_z", c.prison_z},
    };
}

ActiveAgentCondition conditionFromJson(const nlohmann::json& j)
{
    ActiveAgentCondition c;   // defaults carry any field a forward-compatible payload omits
    c.agent_idx            = j.value("agent_idx", c.agent_idx);
    c.caster_idx           = j.value("caster_idx", c.caster_idx);
    c.spell_idx            = j.value("spell_idx", c.spell_idx);
    c.condition_name       = j.value("condition_name", c.condition_name);
    c.turns_remaining      = j.value("turns_remaining", c.turns_remaining);
    c.next_save_turn       = j.value("next_save_turn", c.next_save_turn);
    c.save_ability         = static_cast<SaveAbility_t>(j.value("save_ability", static_cast<int>(c.save_ability)));
    c.save_dc              = j.value("save_dc", c.save_dc);
    c.save_repeat_turns    = j.value("save_repeat_turns", c.save_repeat_turns);
    c.save_at_end_of_turn  = j.value("save_at_end_of_turn", c.save_at_end_of_turn);
    c.condition_id         = j.value("condition_id", c.condition_id);
    c.cast_level           = j.value("cast_level", c.cast_level);
    c.on_damage            = static_cast<OnDamage_t>(j.value("on_damage", static_cast<int>(c.on_damage)));
    c.fail_into            = j.value("fail_into", c.fail_into);
    c.ends_at_caster_turn_end = j.value("ends_at_caster_turn_end", c.ends_at_caster_turn_end);
    c.dot_dice             = j.value("dot_dice", c.dot_dice);
    c.dot_die_size         = j.value("dot_die_size", c.dot_die_size);
    c.dot_flat_bonus       = j.value("dot_flat_bonus", c.dot_flat_bonus);
    c.dot_damage_type      = static_cast<MagicDamage_t>(j.value("dot_damage_type", static_cast<int>(c.dot_damage_type)));
    c.prevents_healing     = j.value("prevents_healing", c.prevents_healing);
    c.dot_on_failed_save   = j.value("dot_on_failed_save", c.dot_on_failed_save);
    c.delayed_trigger      = j.value("delayed_trigger", c.delayed_trigger);
    c.delay_dice           = j.value("delay_dice", c.delay_dice);
    c.delay_die_size       = j.value("delay_die_size", c.delay_die_size);
    c.delay_flat_bonus     = j.value("delay_flat_bonus", c.delay_flat_bonus);
    c.delay_damage_type    = static_cast<MagicDamage_t>(j.value("delay_damage_type", static_cast<int>(c.delay_damage_type)));
    c.delay_requires_save  = j.value("delay_requires_save", c.delay_requires_save);
    c.delay_half_on_save   = j.value("delay_half_on_save", c.delay_half_on_save);
    c.delay_drop_to_zero   = j.value("delay_drop_to_zero", c.delay_drop_to_zero);
    c.delay_auto_on_expire = j.value("delay_auto_on_expire", c.delay_auto_on_expire);
    c.delay_label          = j.value("delay_label", c.delay_label);
    c.kickback_dice        = j.value("kickback_dice", c.kickback_dice);
    c.kickback_die_size    = j.value("kickback_die_size", c.kickback_die_size);
    c.kickback_damage_type = static_cast<MagicDamage_t>(j.value("kickback_damage_type", static_cast<int>(c.kickback_damage_type)));
    c.curse_disadv_ability = j.value("curse_disadv_ability", c.curse_disadv_ability);
    c.curse_vuln_type_code = j.value("curse_vuln_type_code", c.curse_vuln_type_code);
    c.curse_vuln_prev_mult = j.value("curse_vuln_prev_mult", c.curse_vuln_prev_mult);
    c.banish_sends_home       = j.value("banish_sends_home", c.banish_sends_home);
    c.banish_prev_untouchable = j.value("banish_prev_untouchable", c.banish_prev_untouchable);
    c.arcane_shot             = j.value("arcane_shot", c.arcane_shot);
    c.prison_col              = j.value("prison_col", c.prison_col);
    c.prison_row              = j.value("prison_row", c.prison_row);
    c.prison_z                = j.value("prison_z", c.prison_z);
    return c;
}

template <typename Snapshot, typename Emit>
nlohmann::json snapshotsToJson(const std::unordered_map<int, Snapshot>& m, Emit emit)
{
    nlohmann::json out = nlohmann::json::array();
    for (const auto& [agent_idx, snap] : m) {
        nlohmann::json entry = emit(snap);
        entry["agent"] = agent_idx;
        out.push_back(entry);
    }
    return out;
}

nlohmann::json speedsToJson(int walk, int fly, int swim, int burrow)
{
    return nlohmann::json{{"speed_walk", walk}, {"speed_fly", fly},
                          {"speed_swim", swim}, {"speed_burrow", burrow}};
}

} // namespace

nlohmann::json ConditionTracker::to_json() const
{
    nlohmann::json conditions = nlohmann::json::array();
    for (const auto& c : active_)
        conditions.push_back(conditionToJson(c));

    return nlohmann::json{
        {"active_conditions", conditions},
        {"next_condition_id", nextConditionId_},
        {"petrify_snapshots", snapshotsToJson(petrify_, [](const PetrifySnapshot& s) {
            nlohmann::json e = speedsToJson(s.speed_walk, s.speed_fly, s.speed_swim, s.speed_burrow);
            e["magic_mult"] = s.magic_mult;
            e["phys_mult"]  = s.phys_mult;
            return e;
        })},
        {"gaseous_snapshots", snapshotsToJson(gaseous_, [](const GaseousSnapshot& s) {
            nlohmann::json e = speedsToJson(s.speed_walk, s.speed_fly, s.speed_swim, s.speed_burrow);
            e["phys_mult"] = s.phys_mult;
            return e;
        })},
    };
}

void ConditionTracker::from_json(const nlohmann::json& j)
{
    active_.clear();
    if (auto it = j.find("active_conditions"); it != j.end())
        for (const auto& entry : *it)
            active_.push_back(conditionFromJson(entry));

    nextConditionId_ = j.value("next_condition_id", 0);

    petrify_.clear();
    if (auto it = j.find("petrify_snapshots"); it != j.end()) {
        for (const auto& entry : *it) {
            PetrifySnapshot s;
            s.speed_walk   = entry.value("speed_walk", 0);
            s.speed_fly    = entry.value("speed_fly", 0);
            s.speed_swim   = entry.value("speed_swim", 0);
            s.speed_burrow = entry.value("speed_burrow", 0);
            s.magic_mult   = entry.value("magic_mult", s.magic_mult);
            s.phys_mult    = entry.value("phys_mult", s.phys_mult);
            petrify_[entry.value("agent", 0)] = s;
        }
    }

    gaseous_.clear();
    if (auto it = j.find("gaseous_snapshots"); it != j.end()) {
        for (const auto& entry : *it) {
            GaseousSnapshot s;
            s.speed_walk   = entry.value("speed_walk", 0);
            s.speed_fly    = entry.value("speed_fly", 0);
            s.speed_swim   = entry.value("speed_swim", 0);
            s.speed_burrow = entry.value("speed_burrow", 0);
            s.phys_mult    = entry.value("phys_mult", s.phys_mult);
            gaseous_[entry.value("agent", 0)] = s;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Condition application
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::applyParalyzed(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (conditionImmune(bm, idx, "Paralyzed")) return;

    // Paralyzed IS Incapacitated: route the shared side-effects (movement→0, grapples released,
    // and — critically — concentration broken) through applyIncapacitated so a paralyzed caster
    // (e.g. Hold Person) drops its concentration spell like Spirit Guardians. Then layer on the
    // Paralyzed-specific flag.
    applyIncapacitated(bm, idx);

    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.paralyzed = true;
    bm.setAgentConditions(idx, cond);

    log_("Agent paralyzed: movement speed set to 0, incapacitated");
}

void CombatEngine::applyBlinded(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (conditionImmune(bm, idx, "Blinded")) return;

    // Set blinded condition
    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.blinded = true;
    bm.setAgentConditions(idx, cond);

    log_("Agent blinded: attack rolls have disadvantage, attacks against have advantage");
}

void CombatEngine::updateDarknessBlinding(BattleMap& bm, int agent_idx) noexcept
{
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return;

    const PlacedAgent& pa = agents[static_cast<std::size_t>(agent_idx)];
    const Agent::Stats& stats = pa.agent->getStats();
    // Single source of truth: the live light-effect layer, as perceived by THIS agent. A Shadow Arts:
    // Darkness caster sees through their own Darkness (getLightLevelFor reports a non-dark level for
    // them), so it never blinds them. The dead obscuration layer is no longer consulted — fog/cloud
    // spells now write light_level into this same layer (DARKNESS_MERGE_HANDOFF.md Phase 1).
    const VisibilityLevel light = bm.getLightLevelFor(pa.origin, agent_idx);

    Agent::Conditions cond = bm.getAgentConditions(agent_idx);
    bool should_be_blinded = false;

    // Magical darkness is the most restrictive, so it takes priority.
    if (light == VisibilityLevel::MagicalDark) {
        // Magically Dark (Impenetrable): blinded unless have devil's sight
        should_be_blinded = (stats.devilssight_range == 0);
    } else if (light == VisibilityLevel::HeavilyObscured) {
        // Fog/smoke (non-magical heavy obscurement): blinded unless Truesight/Blindsight. Neither
        // darkvision nor devil's sight pierces a physical cloud.
        should_be_blinded = (stats.effectiveTruesightRange() == 0 && stats.blindsight_range == 0);
    } else if (light == VisibilityLevel::Dark) {
        // Heavily Obscured by Darkness: blinded unless have darkvision
        should_be_blinded = (stats.darkvision_range == 0);
    }
    // BrightLight: full visibility, never blinded
    // DimLight: lightly obscured but visible, never blinded
    // PartiallyObscured: not fully blinded (disadvantage on perception, but not Blinded condition)

    // Apply or remove blinded condition as needed
    if (should_be_blinded && !cond.blinded) {
        cond.blinded = true;
	cond.has_disadvantage = true; 
        bm.setAgentConditions(agent_idx, cond);
        log_("{} is blinded by darkness", pa.agent->name());
    } else if (!should_be_blinded && cond.blinded) {
        // Only remove blinded if it was from darkness (not from a spell like Blindness/Deafness)
        // For now, we'll remove it - in future we could track the source
        cond.blinded = false;
	cond.has_disadvantage = false; 
        bm.setAgentConditions(agent_idx, cond);
        log_("{} can see again", pa.agent->name());
    }
}

void CombatEngine::applyIncapacitated(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    // Set incapacitated condition
    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.incapacitated = true;
    bm.setAgentConditions(idx, cond);

    // A grapple ends the moment the grappler is Incapacitated (RAW). Release every
    // creature this agent was holding so they regain their Speed immediately.
    dropGrapplesBy(bm, idx);

    // Break concentration if the agent is concentrating.
    // dropConcentration cascades removal of terrain + spell-effects + conditions.
    if (cond.concentrating) {
        [[maybe_unused]] auto dropped = dropConcentration(bm, idx);
        log_("Agent incapacitated: concentration broken");
    }

    // Set all movement speeds to 0
    Agent::Stats stats = bm.getAgentStats(idx);
    // Dragonborn Draconic Flight ends on Incapacitated (SP5, D8).
    if (stats.draconic_flight_rounds > 0) {
        stats.endDraconicFlight();
        log_("{}'s Draconic Flight ends (Incapacitated)", agentName(bm, idx));
    }
    stats.speed_walk_remaining = 0;
    stats.speed_fly_remaining = 0;
    stats.speed_swim_remaining = 0;
    stats.speed_burrow_remaining = 0;
    bm.setAgentStats(idx, stats);

    log_("Agent incapacitated: cannot act, movement speed set to 0");
}

void CombatEngine::restoreMovementAfterIncapacitation(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    // Reverse the Speed→0 that applyIncapacitated imposed. Restore the Stats remaining-speed fields
    // to the (still-intact) base speeds, and re-seed the Agent's OWN budget — the value getWalkRemaining
    // reports and moveAgent/reachableCells spend — so the creature can move again immediately, not only
    // after its next turn start reseeds it. Exhaustion is applied on read (getWalkRemaining), so seeding
    // the raw base here is correct.
    Agent::Stats stats = bm.getAgentStats(idx);
    stats.speed_walk_remaining   = stats.speed_walk;
    stats.speed_fly_remaining    = stats.speed_fly;
    stats.speed_swim_remaining   = stats.speed_swim;
    stats.speed_burrow_remaining = stats.speed_burrow;
    bm.setAgentStats(idx, stats);

    agents[static_cast<std::size_t>(idx)].agent->initMovement(
        stats.speed_walk, stats.speed_fly, stats.speed_swim, stats.speed_burrow);
}

void CombatEngine::applyStunned(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (conditionImmune(bm, idx, "Stunned")) return;

    // Stunned IS Incapacitated: route the shared side-effects (movement→0, grapples released,
    // concentration broken) through applyIncapacitated so a stunned caster drops its concentration
    // spell. Then layer on the Stunned-specific flag.
    applyIncapacitated(bm, idx);

    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.stunned = true;
    bm.setAgentConditions(idx, cond);

    log_("Agent stunned: cannot act, auto-fails STR/DEX saves, attacks have advantage");
}

std::string CombatEngine::charmImmuneNote(const BattleMap& bm, int idx) const
{
    if (idx < 0 || idx >= static_cast<int>(bm.placedAgents().size())) return {};
    const Agent::Stats& s = bm.getAgentStats(idx);
    if (s.immuneToCondition("Charmed"))
        return std::format("{} is immune to the {} condition", agentName(bm, idx), "Charmed");
    // Beguiling Defenses (Archfey Warlock L10+): immune to the Charmed condition.
    if (s.hasClass(CharacterClass::Warlock) &&
        s.warlock_subclass == ArchfeyPath && s.classLevel(CharacterClass::Warlock) >= 10)
        return std::format("{} can't be Charmed (Beguiling Defenses)", agentName(bm, idx));
    // Mind Blank: immune to the Charmed condition for the duration.
    if (s.immune_charm)
        return std::format("{} can't be Charmed (Mind Blank)", agentName(bm, idx));
    return {};
}

bool CombatEngine::charmImmune(const BattleMap& bm, int idx) const noexcept
{
    const std::string note = charmImmuneNote(bm, idx);
    if (note.empty()) return false;
    log_("{}", note);
    return true;
}

bool CombatEngine::checkDisadvantage(const BattleMap& bm, int idx) const noexcept
{
    if (idx < 0 || idx >= static_cast<int>(bm.placedAgents().size())) return false;
    if (!bm.getAgentConditions(idx).pained) return false;
    log_("Power Word Pain: {} has Disadvantage on the check", agentName(bm, idx));
    return true;
}

int CombatEngine::checkRoll(const BattleMap& bm, int idx, bool adv)
{
    if (checkDisadvantage(bm, idx)) return d20TestFor(bm, idx, adv, true);
    return adv ? d20TestFor(bm, idx, true) : roll(20);
}

void CombatEngine::applyCharmed(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (charmImmune(bm, idx)) return;

    // Set charmed condition
    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.charmed = true;
    bm.setAgentConditions(idx, cond);

    log_("Agent charmed: cannot attack the charmer or target with damaging abilities/effects");
}

void CombatEngine::dropAgentWeapons(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    // Get mutable reference and drop every held weapon (natural/innate attacks stay: droppable())
    PlacedAgent& pa = const_cast<PlacedAgent&>(agents[idx]);
    for (auto& w : pa.weapons) {
        if (w.droppable()) {
	    log_("{} dropped weapon {}", agentName(bm, idx), w.name);
            (void)bm.placeItem(pa.origin, w, "");
            w = Weapon{};
        }
    }
}

void CombatEngine::applyFrightened(BattleMap& bm, int idx) noexcept
{
    if (conditionImmune(bm, idx, "Frightened")) return;
    // Aura of Courage (allied Paladin L10+ in range): immune to the Frightened condition.
    if (hasAuraOfCourage(bm, idx)) {
        log_("{} can't be Frightened (Aura of Courage)", agentName(bm, idx));
        return;
    }
    dropAgentWeapons(bm, idx);
    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.frightened = true;
    bm.setAgentConditions(idx, cond);
    log_("Agent is Frightened: dropped weapons, disadvantage on attacks/checks when fear source in LOS, cannot approach");
}

bool CombatEngine::setProne(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    if (conditionImmune(bm, idx, "Prone")) return false;

    // Set prone condition (movement restricted to crawling, disadvantage on attacks)
    Agent::Conditions cond = bm.getAgentConditions(idx);
    // A creature in gaseous form (Gaseous Form / vampire Misty Escape) is immune to the Prone condition.
    if (cond.gaseous_form) {
        log_("{} is in gaseous form and is immune to Prone", agentName(bm, idx));
        return false;
    }
    if (cond.prone) return false;   // already down
    cond.prone = true;
    bm.setAgentConditions(idx, cond);
    return true;
}

void CombatEngine::applyProne(BattleMap& bm, int idx, int source_idx) noexcept
{
    if (!setProne(bm, idx)) return;
    ctx_.rec_->effect("condition_on", source_idx, idx, "Prone");   // Step 5d
    log_("Agent is now prone: movement costs doubled (triple in difficult terrain), disadvantage on attack rolls");
}

void CombatEngine::endProne(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    std::vector<int> tracked;
    for (const auto& ac : conditions_.all())
        if (ac.agent_idx == idx && ac.condition_name == "Prone") tracked.push_back(ac.condition_id);
    for (int id : tracked) removeAgentCondition(bm, id);   // records condition_off, clears the flag

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!cond.prone) return;
    cond.prone = false;
    bm.setAgentConditions(idx, cond);
    if (tracked.empty()) ctx_.rec_->effect("condition_off", idx, idx, "Prone");   // Step 5d
}

// ─────────────────────────────────────────────────────────────────────────────
//  Burning [Hazard] and the Net — the two conditions carried by thrown items
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::applyBurning(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (cond.burning) return;   // already alight — a second flask does not stack a second fire
    cond.burning = true;
    bm.setAgentConditions(idx, cond);
    log_("{} is Burning: 1d4 Fire damage at the start of each of its turns until the fire is put out",
         agentName(bm, idx));
}

bool CombatEngine::extinguishBurning(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!cond.burning) return false;

    // "As an action, you can extinguish fire on yourself by giving yourself the Prone condition and
    // rolling on the ground." Note applyProne re-reads the conditions, so clear the flame afterwards
    // rather than in one write — and go through applyProne so the Prone rules (gaseous-form immunity)
    // stay in one place.
    applyProne(bm, idx, idx);
    cond = bm.getAgentConditions(idx);
    cond.burning = false;
    bm.setAgentConditions(idx, cond);
    log_("{} drops and rolls, putting out the flames (no longer Burning)", agentName(bm, idx));
    return true;
}

EscapeNetResult CombatEngine::escapeNet(BattleMap& bm, int actor_idx, int target_idx) noexcept
{
    EscapeNetResult res;
    const auto& agents = bm.placedAgents();
    if (actor_idx  < 0 || actor_idx  >= static_cast<int>(agents.size())) return res;
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return res;

    Agent::Conditions tc = bm.getAgentConditions(target_idx);
    if (!tc.netted) return res;

    // The actor has to be able to act, and be the netted creature or a creature within 5 ft of it.
    const Agent::Conditions ac = bm.getAgentConditions(actor_idx);
    if (ac.dead || ac.unconscious || ac.incapacitated) return res;
    if (actor_idx != target_idx) {
        const PlacedAgent& apa = agents[static_cast<std::size_t>(actor_idx)];
        const PlacedAgent& tpa = agents[static_cast<std::size_t>(target_idx)];
        if (footprintDistance(apa.origin, apa.agent->getSize(),
                              tpa.origin, tpa.agent->getSize()) * 5 > 5) return res;
        // ...and able to reach it: an edge wall can stand between two adjacent creatures.
        if (!bm.hasLineOfSight(apa.origin, apa.agent->getSize(),
                               tpa.origin, tpa.agent->getSize())) return res;
    }

    // DC 10 Strength (Athletics) check. Skill proficiency is not modeled, so this is d20 + STR mod —
    // the same shape as the grapple-escape check.
    const Agent::Stats as = bm.getAgentStats(actor_idx);
    int str_mod = (as.str - 10) / 2;
    if (as.str < 10 && (as.str - 10) % 2 != 0) --str_mod;

    res.valid = true;
    res.dc    = tc.net_escape_dc;
    beginCheck(actor_idx);   // recorded for Past Life (D10)
    res.d20   = checkD20(checkRoll(bm, actor_idx));
    res.total = res.d20 + str_mod + checkBonus(bm, actor_idx);
    res.freed = (res.total >= res.dc);
    endCheck(res.freed);

    if (res.freed) {
        tc.netted     = false;
        tc.restrained = false;
        bm.setAgentConditions(target_idx, tc);
    }
    log_("{} makes a DC {} STR check to free {} from the Net: {} + {} = {} ({})",
         agentName(bm, actor_idx), res.dc,
         (actor_idx == target_idx) ? "itself" : agentName(bm, target_idx),
         res.d20, str_mod, res.total, res.freed ? "FREED" : "FAILED");
    return res;
}

int CombatEngine::applyPush(BattleMap& bm, int attacker_idx, int target_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (attacker_idx < 0 || attacker_idx >= static_cast<int>(agents.size()) ||
        target_idx   < 0 || target_idx   >= static_cast<int>(agents.size())) return 0;

    Agent::Conditions ac = bm.getAgentConditions(attacker_idx);
    if (!ac.push_available) return 0;          // only after a qualifying Push hit
    ac.push_available = false;
    ac.push_used_this_turn = true;             // mark as used (once per turn)
    bm.setAgentConditions(attacker_idx, ac);

    const Cell origin = agents[static_cast<std::size_t>(attacker_idx)].origin;
    int feet = bm.forceMoveAgent(target_idx, origin, 10) * 5;
    if (feet > 0)
        log_("{} pushes {} {} ft (Push mastery)",
             agentName(bm, attacker_idx), agentName(bm, target_idx), feet);
    return feet;
}

void CombatEngine::applyHidden(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.hidden = true;
    bm.setAgentConditions(idx, cond);

    log_("{} is now hidden", agents[static_cast<std::size_t>(idx)].agent->name());
}

void CombatEngine::applyUnconscious(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    dropAgentWeapons(bm, idx);

    // ── Single down/death chokepoint: release EVERY effect this creature sustains on the battle ──
    // Dropping to 0 HP makes the agent Incapacitated, which ends any grapple it was
    // maintaining — free its victims so they aren't stuck at Speed 0 by a dead grappler.
    dropGrapplesBy(bm, idx);

    // Break concentration (cascades removal of this caster's concentration terrain, spell-effects,
    // light effects, and the conditions those sustained). Mirrors applyIncapacitated, which
    // applyUnconscious does NOT route through (it sets the incapacitated flag directly below).
    if (bm.getAgentConditions(idx).concentrating) {
        [[maybe_unused]] auto dropped = dropConcentration(bm, idx);
        log_("Agent falls unconscious: concentration broken");
    }

    // Release all remaining influence: non-concentration conditions this agent imposed on others,
    // plus every reverse-reference mark (charmed_by, *_marked_by, goaded_by, …) pointing back at it.
    releaseAgentInfluence(bm, idx);

    // Unconscious is Incapacitated: Dragonborn Draconic Flight ends (SP5, D8).
    if (Agent::Stats fs = bm.getAgentStats(idx); fs.draconic_flight_rounds > 0) {
        fs.endDraconicFlight();
        bm.setAgentStats(idx, fs);
        log_("{}'s Draconic Flight ends (Unconscious)", agentName(bm, idx));
    }

    // applyUnconscious is dual-purpose: it is the 0-HP down/death chokepoint AND the setter for the
    // Unconscious *condition* (Sleep), which leaves HP intact. The rules below that key off dropping
    // to 0 HP (vow transfer, Gaseous Form ending, NPC true death) must not fire for a sleeper — a
    // slept NPC flagged dead frees its square and becomes unclickable.
    const bool at_zero_hp = bm.getAgentStats(idx).hp_cur <= 0;

    // Paladin Oath of Vengeance — Vow of Enmity transfer: if this creature was a paladin's sworn
    // foe, the vow moves (no action) to a different creature within 30 ft of that paladin; if none
    // is in range, the vow simply lapses. Runs before the NPC early-return so corpses hand it off.
    for (int p = 0; at_zero_hp && p < static_cast<int>(agents.size()); ++p) {
        Agent::Stats ps = bm.getAgentStats(p);
        if (ps.vow_of_enmity_turns <= 0 || ps.vow_of_enmity_target != idx) continue;
        const PlacedAgent& pp = agents[static_cast<std::size_t>(p)];
        int best = -1, best_d = 7;   // 30 ft = 6 cells; keep the nearest strictly within range
        for (int e = 0; e < static_cast<int>(agents.size()); ++e) {
            if (e == p || e == idx) continue;
            if (areAllies(bm, p, e)) continue;
            const PlacedAgent& ep = agents[static_cast<std::size_t>(e)];
            if (bm.getAgentStats(e).hp_cur <= 0 || bm.getAgentConditions(e).dead) continue;
            const int d = footprintDistance(pp.origin, pp.agent->getSize(),
                                            ep.origin, ep.agent->getSize());
            if (d * 5 > 30) continue;
            if (!bm.hasLineOfSight(pp.origin, pp.agent->getSize(), ep.origin, ep.agent->getSize())) continue;
            if (d < best_d) { best_d = d; best = e; }
        }
        ps.vow_of_enmity_target = best;
        if (best < 0) ps.vow_of_enmity_turns = 0;
        bm.setAgentStats(p, ps);
        if (best >= 0)
            log_("Vow of Enmity transfers from {} to {}",
                 agentName(bm, idx), agentName(bm, best));
    }

    // Gaseous Form / vampire Misty Escape ends when the creature drops to 0 HP (RAW). It is a SELF
    // condition, which releaseAgentInfluence deliberately skips, so end it here: restore the snapshot,
    // clear the flag, and drop the tracked "Gaseous" condition so nothing lingers past death/revival.
    if (at_zero_hp && bm.getAgentConditions(idx).gaseous_form) {
        endGaseousForm(bm, idx);
        std::vector<int> gaseous_ids;
        for (const auto& ac : conditions_.all())
            if (ac.agent_idx == idx && (ac.condition_name == "Gaseous" || ac.condition_name == "WindWalk"))
                gaseous_ids.push_back(ac.condition_id);
        for (int gid : gaseous_ids) removeAgentCondition(bm, gid);
    }

    Agent::Conditions cond = bm.getAgentConditions(idx);
    const bool was_prone = cond.prone;
    cond.unconscious = true;
    cond.incapacitated = true;
    cond.prone = true;
    // Clear any "reactions denied" lock on death cleanup so a later revived/aided creature isn't stuck
    // reaction-locked (the DenyReactions tracker keyed to the SOURCE still expires normally at the
    // source's next turn; this is the defensive belt-and-suspenders the Balor plan calls for).
    cond.reactions_denied = false;

    // NPCs do not make death saves: they die outright at 0 HP. Only player
    // characters fall unconscious and roll death saves on their turns.
    if (at_zero_hp && bm.getAgentStats(idx).is_npc) {
        cond.dead = true;
        bm.setAgentConditions(idx, cond);
        log_("{} drops to 0 HP and dies (NPC — no death saves)", agents[static_cast<std::size_t>(idx)].agent->name());
        resolveDeathBurst(bm, idx);   // detonate on-death AoE after the death is announced (Balor Death Throes)
        onCreatureDied(bm, idx);      // Keeper of Souls (Grave Domain L17)
        return;
    }

    bm.setAgentConditions(idx, cond);
    // A creature that falls Unconscious falls Prone too; waking or standing records it ending.
    if (!was_prone) ctx_.rec_->effect("condition_on", -1, idx, "Prone");   // Step 5d

    log_("Agent is Unconscious: incapacitated, prone, speed 0, attacks have advantage, auto-fail STR/DEX saves, auto-crit within 5ft");
    resolveDeathBurst(bm, idx);   // a PC "explodes on death" creature would burst here too (empty spell = no-op)
}

void CombatEngine::resolveDeathBurst(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || static_cast<std::size_t>(idx) >= agents.size()) return;

    // Only a REAL death (0 HP) detonates. applyUnconscious is dual-purpose — it is also the setter
    // for the *Unconscious condition* (Sleep, the "Unconscious" tick branch), which leaves the
    // creature's HP intact. Without this gate a slept balor would immediately explode.
    if (bm.getAgentStats(idx).hp_cur > 0) return;

    const std::string burst_name = bm.getAgentStats(idx).death_burst_spell;
    if (burst_name.empty()) return;

    // Fire each creature's burst at most once. This is what makes a "burst kills another burster"
    // chain terminate: every link runs through applyUnconscious → resolveDeathBurst exactly once.
    if (!deathBurstFired_.insert(idx).second) return;

    // The burst spell lives in the dying creature's OWN spell list (authored on its stat block).
    const std::vector<Spell> spells = bm.getAgentSpells(idx);
    const Spell* burst = nullptr;
    for (const Spell& s : spells)
        if (s.name == burst_name) { burst = &s; break; }
    if (!burst) {
        log_("{} has no '{}' spell for its death burst", agentName(bm, idx), burst_name);
        return;
    }

    // Center the blast on the dying creature and let the shared AoE resolver pick the targets — it
    // prunes cells hidden by Total Cover, so a wall between blocks the blast (the same path every
    // Sphere uses). A one-shot ActiveSpellEffect carries the spell + source for applySpellEffect,
    // which rolls the per-target save (half on success, using the standard spell save DC), applies
    // resistances/immunities (a Fire-immune demon takes only the Force half), and downs anyone
    // reduced to 0 (recursing here for their own burst, if any). The burst is indiscriminate:
    // resolveAoeTargets returns allies AND enemies, and we spare only the dead source itself.
    const Cell origin = agents[static_cast<std::size_t>(idx)].origin;
    const std::vector<int> targets = resolveAoeTargets(bm, *burst, idx, origin.col, origin.row);

    ActiveSpellEffect burst_fx;
    burst_fx.caster_idx = idx;
    burst_fx.spell      = *burst;

    log_("{} erupts in death throes ({})!", agentName(bm, idx), burst->name);
    for (int t : targets) {
        if (t == idx) continue;   // the dead source is never caught in its own blast
        applySpellEffect(bm, burst_fx, t);
    }
}

void CombatEngine::reviveOnHeal(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    if (bm.getAgentStats(idx).hp_cur <= 0) return;   // still at 0 HP — nothing to recover from

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (cond.dead) return;                     // true death needs revival magic, not healing
    // Only act when the creature was actually downed; a heal on a conscious creature is a no-op here.
    if (!cond.unconscious && !cond.stabilized &&
        cond.death_save_successes == 0 && cond.death_save_failures == 0)
        return;

    // Regaining any HP from 0 returns the creature to consciousness and clears death saves
    // (D&D 5e), so begin_turn no longer skips them. Prone is left in place — they stand on
    // their turn, per RAW. Static (no `this`), so the heal log lives at the calling sites.
    cond.unconscious          = false;
    cond.incapacitated        = false;
    cond.stabilized           = false;
    cond.death_save_successes  = 0;
    cond.death_save_failures   = 0;
    bm.setAgentConditions(idx, cond);
}

void CombatEngine::applyPoisoned(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (conditionImmune(bm, idx, "Poisoned")) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    // Petrified agents are immune to poison
    if (cond.petrified) {
        log_("Agent is immune to poison (petrified)");
        return;
    }

    cond.poisoned = true;
    bm.setAgentConditions(idx, cond);

    log_("Agent is Poisoned: disadvantage on attack rolls and ability checks");
}

void CombatEngine::applyDeafened(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (conditionImmune(bm, idx, "Deafened")) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.deafened = true;
    bm.setAgentConditions(idx, cond);

    log_("Agent is Deafened: cannot hear; auto-fail ability checks requiring hearing");
}

void CombatEngine::applyPetrified(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    if (conditionImmune(bm, idx, "Petrified")) return;

    // Set condition flags
    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.petrified = true;
    cond.incapacitated = true;
    bm.setAgentConditions(idx, cond);

    // Snapshot the real speeds and damage multipliers BEFORE overwriting them, so curePetrified
    // (Greater Restoration) can restore them. Guard against a double-apply clobbering a good snapshot
    // with the already-petrified 0-speed / 0.5× values.
    Agent::Stats stats = bm.getAgentStats(idx);
    if (!conditions_.hasPetrifySnapshot(idx)) {
        PetrifySnapshot snap;
        snap.speed_walk   = stats.speed_walk;
        snap.speed_fly    = stats.speed_fly;
        snap.speed_swim   = stats.speed_swim;
        snap.speed_burrow = stats.speed_burrow;
        snap.magic_mult   = stats.magic_damage_multipliers;
        snap.phys_mult    = stats.physical_damage_multipliers;
        conditions_.storePetrifySnapshot(idx, snap);
    }

    // Set all movement speeds to 0
    stats.speed_walk = 0;
    stats.speed_fly = 0;
    stats.speed_swim = 0;
    stats.speed_burrow = 0;
    stats.speed_walk_remaining = 0;
    stats.speed_fly_remaining = 0;
    stats.speed_swim_remaining = 0;
    stats.speed_burrow_remaining = 0;

    // Set all damage multipliers to 0.5 (resistance to all damage)
    for (std::size_t i = 0; i < stats.magic_damage_multipliers.size(); ++i) {
        stats.magic_damage_multipliers[i] = 0.5f;
    }
    for (std::size_t i = 0; i < stats.physical_damage_multipliers.size(); ++i) {
        stats.physical_damage_multipliers[i] = 0.5f;
    }

    bm.setAgentStats(idx, stats);
    log_("Agent is Petrified: incapacitated, speed 0, resistance to all damage (0.5x), immune to poisoned, auto-fail STR/DEX saves, attacks have advantage");
}

void CombatEngine::applyGaseousForm(BattleMap& bm, int idx, bool physical_immune, int fly_speed) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (cond.gaseous_form) return;   // already gaseous — don't re-snapshot the mist-form values
    cond.gaseous_form = true;
    bm.setAgentConditions(idx, cond);

    // Snapshot the real speeds and physical multipliers BEFORE overwriting them so endGaseousForm
    // can restore them. Guard against a double-apply clobbering a good snapshot.
    Agent::Stats stats = bm.getAgentStats(idx);
    if (!conditions_.hasGaseousSnapshot(idx)) {
        GaseousSnapshot snap;
        snap.speed_walk   = stats.speed_walk;
        snap.speed_fly    = stats.speed_fly;
        snap.speed_swim   = stats.speed_swim;
        snap.speed_burrow = stats.speed_burrow;
        snap.phys_mult    = stats.physical_damage_multipliers;
        conditions_.storeGaseousSnapshot(idx, snap);
    }

    // Fly-only movement: Fly Speed 20 ft (300 for Wind Walk), all other speeds 0. Also zero this
    // turn's remaining walk budget and seed the fly budget so the change takes effect immediately
    // (mirrors applyPetrified).
    stats.speed_walk = 0;
    stats.speed_fly = fly_speed;
    stats.speed_swim = 0;
    stats.speed_burrow = 0;
    stats.speed_walk_remaining = 0;
    stats.speed_fly_remaining = fly_speed;
    stats.speed_swim_remaining = 0;
    stats.speed_burrow_remaining = 0;

    // Resistance to Bludgeoning/Piercing/Slashing — Immunity (0x) for a vampire's Misty Escape.
    const float mult = physical_immune ? 0.0f : 0.5f;
    for (auto t : {PhysicalDamage_t::Bludgeoning, PhysicalDamage_t::Piercing, PhysicalDamage_t::Slashing})
        stats.physical_damage_multipliers[static_cast<std::size_t>(t)] = mult;

    bm.setAgentStats(idx, stats);
    log_("{} assumes gaseous form: Fly {} ft, can't attack or cast, {} to Bludgeoning/Piercing/Slashing, immune to Prone",
         agentName(bm, idx), fly_speed, physical_immune ? "Immunity" : "Resistance");
}

bool CombatEngine::endWindWalk(BattleMap& bm, int idx) noexcept
{
    if (idx < 0 || idx >= static_cast<int>(bm.placedAgents().size())) return false;
    std::vector<int> ids;
    for (const auto& ac : conditions_.all())
        if (ac.agent_idx == idx && ac.condition_name == "WindWalk") ids.push_back(ac.condition_id);
    const bool was = bm.getAgentConditions(idx).wind_walk;
    for (int id : ids) removeAgentCondition(bm, id);   // teardown → endGaseousForm
    if (bm.getAgentConditions(idx).wind_walk) endGaseousForm(bm, idx);   // untracked (loaded mid-form)
    if (was || !ids.empty()) log_("{} reverts from Wind Walk's cloud form", agentName(bm, idx));
    return was || !ids.empty();
}

void CombatEngine::startTimeStop(BattleMap& bm, int caster) noexcept
{
    RecRollScope rec_roll(*ctx_.rec_, "other", caster, -1, "Time Stop");   // Step 5d
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster < 0 || caster >= n) return;
    Agent::Conditions cc = bm.getAgentConditions(caster);
    cc.time_stop       = true;
    cc.time_stop_turns = roll(4) + 1;
    bm.setAgentConditions(caster, cc);
    for (int i = 0; i < n; ++i) {
        if (i == caster || bm.isAgentRemovedFromPlay(i)) continue;
        Agent::Conditions c = bm.getAgentConditions(i);
        c.time_frozen = true;
        bm.setAgentConditions(i, c);
    }
    log_("Time Stop: time stops for everyone but {}, who takes {} turns in a row after this one",
         agentName(bm, caster), cc.time_stop_turns);
}

void CombatEngine::endTimeStop(BattleMap& bm, int caster, const std::string& why) noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster >= 0 && caster < n) {
        Agent::Conditions cc = bm.getAgentConditions(caster);
        if (!cc.time_stop) return;
        cc.time_stop       = false;
        cc.time_stop_turns = 0;
        bm.setAgentConditions(caster, cc);
    }
    for (int i = 0; i < n; ++i) {
        Agent::Conditions c = bm.getAgentConditions(i);
        if (!c.time_frozen) continue;
        c.time_frozen = false;
        bm.setAgentConditions(i, c);
    }
    log_("Time Stop ends ({}): time resumes", why);
}

bool CombatEngine::takesTimeStopTurn(const BattleMap& bm, int idx) const noexcept
{
    if (idx < 0 || idx >= static_cast<int>(bm.placedAgents().size())) return false;
    const Agent::Conditions c = bm.getAgentConditions(idx);
    return c.time_stop && c.time_stop_turns > 0 && bm.getAgentStats(idx).hp_cur > 0;
}

void CombatEngine::noteTimeStopTouch(BattleMap& bm, int actor, int target) noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (actor < 0 || actor >= n || target < 0 || target >= n || target == actor) return;
    if (!bm.getAgentConditions(actor).time_stop) return;
    endTimeStop(bm, actor, std::format("{} affected {}", agentName(bm, actor), agentName(bm, target)));
}

void CombatEngine::endGaseousForm(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!cond.gaseous_form) return;
    cond.gaseous_form = false;
    cond.wind_walk    = false;   // Wind Walk's cloud form is this gaseous form
    bm.setAgentConditions(idx, cond);

    // Restore the pre-form speeds + physical multipliers from the snapshot (fall back to a plain
    // reset if the snapshot was lost to a save taken mid-form).
    Agent::Stats stats = bm.getAgentStats(idx);
    if (const GaseousSnapshot* snap = conditions_.findGaseousSnapshot(idx)) {
        stats.speed_walk   = snap->speed_walk;
        stats.speed_fly    = snap->speed_fly;
        stats.speed_swim   = snap->speed_swim;
        stats.speed_burrow = snap->speed_burrow;
        stats.physical_damage_multipliers = snap->phys_mult;
        conditions_.eraseGaseousSnapshot(idx);
    } else {
        stats.speed_walk = std::max(stats.speed_walk, 0);
        for (auto t : {PhysicalDamage_t::Bludgeoning, PhysicalDamage_t::Piercing, PhysicalDamage_t::Slashing})
            stats.physical_damage_multipliers[static_cast<std::size_t>(t)] = 1.0f;
    }

    bm.setAgentStats(idx, stats);
    log_("{} reverts from gaseous form", agentName(bm, idx));
}

void CombatEngine::applyGrappled(BattleMap& bm, int target_idx, int grappler_idx, int escape_dc) noexcept
{
    Agent::Conditions cond = getAgentConditions(bm, target_idx);
    cond.grappled = true;
    cond.grappler_idx = grappler_idx;
    cond.grapple_escape_dc = escape_dc;
    cond.grapple_range_ft = 5;
    setAgentConditions(bm, target_idx, cond);
}

void CombatEngine::dropGrapplesBy(BattleMap& bm, int agent_idx) noexcept
{
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return;

    for (size_t i = 0; i < agents.size(); ++i) {
        Agent::Conditions cond = getAgentConditions(bm, static_cast<int>(i));
        if (cond.grappler_idx == agent_idx && cond.grappled) {
            cond.grappled = false;
            cond.grappler_idx = -1;
            setAgentConditions(bm, static_cast<int>(i), cond);
        }
    }
}

void CombatEngine::releaseAgentInfluence(BattleMap& bm, int agent_idx) noexcept
{
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return;

    // 1. End every ActiveAgentCondition this agent imposed on others. Concentration-sustained ones
    //    were already cleared by dropConcentration (called first in applyUnconscious); this catches
    //    the rest (innate/monster-ability conditions, non-concentration spell riders). Collect the ids
    //    first — removeAgentCondition mutates conditions_.all() (and its onConditionEnded kickback
    //    can cascade into dropConcentration), so we must not iterate-and-erase in place.
    std::vector<int> imposed_ids;
    for (const auto& ac : conditions_.all()) {
        if (ac.caster_idx != agent_idx) continue;
        if (ac.agent_idx == agent_idx) continue;   // a self-condition is not "influence over others"
        imposed_ids.push_back(ac.condition_id);
    }
    // removeAgentCondition → onConditionEnded reverses each imposed flag (restores speed/actions).
    for (int cid : imposed_ids)
        removeAgentCondition(bm, cid);

    // 2. Clear every reverse-reference mark that other creatures hold pointing back at this agent.
    //    These are cross-turn fields normally cleared "at the start of <agent_idx>'s next turn" — a
    //    turn that never comes once it is down — so they must be released here or they dangle forever.
    for (std::size_t i = 0; i < agents.size(); ++i) {
        if (static_cast<int>(i) == agent_idx) continue;
        Agent::Conditions c = getAgentConditions(bm, static_cast<int>(i));
        bool dirty = false;

        auto clear_ref = [&](int& field) {
            if (field == agent_idx) { field = -1; dirty = true; }
        };
        // Paired mark+source fields: clear the source AND the effect flag it gated.
        auto clear_marked = [&](int& src, bool& flag) {
            if (src == agent_idx) { src = -1; flag = false; dirty = true; }
        };

        clear_ref(c.charmed_by);
        clear_ref(c.retaliation_target_idx);
        clear_ref(c.eldritch_strike_by);
        clear_ref(c.goaded_by);
        clear_ref(c.distracted_by);
        clear_ref(c.feint_target_idx);
        clear_ref(c.vex_target_idx);
        clear_ref(c.sundering_target_idx);
        clear_ref(c.grave_cursed_by);
        clear_ref(c.howled_by);
        clear_marked(c.disarmed_by,        c.disarmed);
        clear_marked(c.crusher_marked_by,  c.crusher_marked);
        clear_marked(c.slasher_marked_by,  c.slasher_marked);
        clear_marked(c.zealous_blessing_by, c.zealous_blessing);

        // Hunter Multiattack Defense tracks a list of attackers — drop this agent from it.
        auto& hit_by = c.multiattack_def_hit_by;
        if (!hit_by.empty()) {
            auto it = std::remove(hit_by.begin(), hit_by.end(), agent_idx);
            if (it != hit_by.end()) { hit_by.erase(it, hit_by.end()); dirty = true; }
        }

        if (dirty) setAgentConditions(bm, static_cast<int>(i), c);
    }
}

bool CombatEngine::grapplerActive(const BattleMap& bm, int victim_idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    if (victim_idx < 0 || victim_idx >= static_cast<int>(agents.size())) return false;
    Agent::Conditions vc = bm.getAgentConditions(victim_idx);
    if (!vc.grappled) return false;
    const int g = vc.grappler_idx;
    if (g < 0 || g >= static_cast<int>(agents.size())) return false;   // stale / out-of-bounds
    Agent::Conditions gc = bm.getAgentConditions(g);
    const Agent::Stats& gs = bm.getAgentStats(g);
    // A grapple ends the instant the grappler is Incapacitated/Unconscious/dead (RAW).
    if (gc.dead || gc.unconscious || gc.incapacitated || gs.hp_cur <= 0) return false;
    return true;
}

void CombatEngine::reconcileGrapples(BattleMap& bm) noexcept
{
    auto agents = bm.placedAgents();
    for (std::size_t i = 0; i < agents.size(); ++i) {
        Agent::Conditions vc = getAgentConditions(bm, static_cast<int>(i));
        if (!vc.grappled) continue;
        if (grapplerActive(bm, static_cast<int>(i))) continue;   // grapple still legitimately held
        vc.grappled = false;
        vc.grappler_idx = -1;
        setAgentConditions(bm, static_cast<int>(i), vc);
        log_("{}'s grapple ends: the grappler can no longer maintain it",
             agentName(bm, static_cast<int>(i)));
    }
}

void CombatEngine::applyCommandEffect(BattleMap& bm, int bard_idx, int target_idx, int word) noexcept
{
    auto agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return;
    // An automated cast leaves the word unset (-1): the NPC rule picks it per target (W8a).
    if (word < 0) word = npcCommandWord(bm, bard_idx, target_idx);
    if (word > 4) word = 3;

    // The movement / incapacitation effects are keyed to the bard with a 1-turn duration, so they
    // expire when the bard's next turn begins (tickAgentConditionsForCaster) — i.e. they constrain
    // exactly the target's one intervening "next turn", matching Command's RAW timing.
    switch (word) {
        case 0: {  // Drop — drops what it's holding (reuse the Disarming Strike path)
            dropAgentWeapons(bm, target_idx);
            Agent::Conditions tc = bm.getAgentConditions(target_idx);
            tc.disarmed    = true;
            tc.disarmed_by = bard_idx;
            bm.setAgentConditions(target_idx, tc);
            log_("Command (Drop): {} drops what it is holding", agentName(bm, target_idx));
            break;
        }
        case 1: {  // Flee — moves away from the bard; modeled as a 1-turn "can't approach" restriction
            ActiveAgentCondition c;
            c.agent_idx       = target_idx;
            c.caster_idx      = bard_idx;
            c.condition_name  = "CommandFlee";
            c.turns_remaining = 1;
            c.save_repeat_turns = -1;  // Command grants NO repeated save (RAW). Without this the struct
                                       // default (repeat every turn, DC 0, SaveDex) auto-passes at the
                                       // victim's turn start and strips the command before it can flee.
            (void)addAgentCondition(bm, c);
            log_("Command (Flee): {} must move away from {} on its next turn",
                 agentName(bm, target_idx), agentName(bm, bard_idx));
            break;
        }
        case 2:    // Grovel — the target falls Prone and ends its turn
            applyProne(bm, target_idx, bard_idx);
            log_("Command (Grovel): {} falls Prone", agentName(bm, target_idx));
            break;
        case 3: {  // Halt — no move, no action, no Bonus Action next turn (Incapacitated for one turn)
            ActiveAgentCondition c;
            c.agent_idx        = target_idx;
            c.caster_idx       = bard_idx;
            c.condition_name   = "Incapacitated";
            c.turns_remaining  = 1;
            c.save_repeat_turns = -1;  // no save — the target simply skips its next turn
            (void)addAgentCondition(bm, c);
            log_("Command (Halt): {} won't move or act on its next turn", agentName(bm, target_idx));
            break;
        }
        case 4: {  // Approach — moves toward the bard; modeled as a 1-turn "can't retreat" restriction
            ActiveAgentCondition c;
            c.agent_idx       = target_idx;
            c.caster_idx      = bard_idx;
            c.condition_name  = "CommandApproach";
            c.turns_remaining = 1;
            c.save_repeat_turns = -1;  // no repeated save (RAW) — see the Flee case above
            (void)addAgentCondition(bm, c);
            log_("Command (Approach): {} must move toward {} on its next turn",
                 agentName(bm, target_idx), agentName(bm, bard_idx));
            break;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Banishment (shared by the Banishment spell and the Arcane Archer's Banishing Shot)
// ─────────────────────────────────────────────────────────────────────────────

int CombatEngine::banish(BattleMap& bm, int target_idx, int source_idx, int turns,
                         bool sends_home, int spell_idx) noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (target_idx < 0 || target_idx >= n || turns <= 0) return -1;
    ActiveAgentCondition c;
    c.agent_idx         = target_idx;
    c.caster_idx        = source_idx;   // the duration ticks at THIS agent's turn starts
    c.spell_idx         = spell_idx;
    c.condition_name    = "Banished";
    c.turns_remaining   = turns;
    c.save_repeat_turns = -1;           // no save to shrug it off
    c.next_save_turn    = -1;
    c.banish_sends_home = sends_home;
    return addAgentCondition(bm, c);
}

void CombatEngine::returnFromBanishment(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;
    const Cell home = agents[static_cast<std::size_t>(idx)].origin;
    const int  size = agents[static_cast<std::size_t>(idx)].agent->getSize();

    // Does an origin fit the creature's whole footprint clear of every other creature still in
    // play? (Others may have walked into its space while it was away — Untouchable blocks nothing.)
    auto clearOfOthers = [&](Cell o) -> bool {
        for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
            if (i == idx) continue;
            const PlacedAgent& pa = agents[static_cast<std::size_t>(i)];
            if (pa.removed_from_play || pa.agent->getStats().hp_cur <= 0) continue;
            if (pa.origin.z != o.z) continue;
            const Cell oo = pa.origin;
            const int  os = pa.agent->getSize();
            const bool overlap = !(o.col + size - 1 < oo.col || oo.col + os - 1 < o.col ||
                                   o.row + size - 1 < oo.row || oo.row + os - 1 < o.row);
            if (overlap) return false;
        }
        return true;
    };

    if (clearOfOthers(home)) {
        log_("{} returns from banishment to the space it left", agentName(bm, idx));
        return;
    }
    // Nearest unoccupied space: grow Chebyshev rings around the old origin.
    constexpr int kMaxRing = 30;
    for (int ring = 1; ring <= kMaxRing; ++ring) {
        for (int dc = -ring; dc <= ring; ++dc) {
            for (int dr = -ring; dr <= ring; ++dr) {
                if (std::max(std::abs(dc), std::abs(dr)) != ring) continue;
                Cell cand{home.col + dc, home.row + dr, home.z};
                bool passable = true;
                for (int fc = 0; fc < size && passable; ++fc)
                    for (int fr = 0; fr < size && passable; ++fr)
                        passable = isValidTeleportDestination(bm, cand.col + fc, cand.row + fr);
                if (!passable || !clearOfOthers(cand)) continue;
                if (bm.setAgentPosition(idx, cand)) {
                    log_("{} returns from banishment; its space is occupied, so it appears at "
                         "({}, {})", agentName(bm, idx), cand.col, cand.row);
                    updateDarknessBlinding(bm, idx);
                    return;
                }
            }
        }
    }
    log_("{} returns from banishment but finds no unoccupied space — it stays where it was",
         agentName(bm, idx));
}

// ─────────────────────────────────────────────────────────────────────────────
//  Condition lifecycle
// ─────────────────────────────────────────────────────────────────────────────

int CombatEngine::addAgentCondition(BattleMap& bm, ActiveAgentCondition cond) noexcept
{
    // Stat-block Condition Immunity: the condition never lands and is not tracked (-1 = no id).
    if (conditionImmune(bm, cond.agent_idx, cond.condition_name)) return -1;

    cond.condition_id = conditions_.nextId();
    ctx_.rec_->effect("condition_on", cond.caster_idx, cond.agent_idx, cond.condition_name);   // Step 5d

    // Apply the condition to the agent
    if (cond.agent_idx >= 0) {
        auto agents = bm.placedAgents();
        if (cond.agent_idx < static_cast<int>(agents.size())) {
            if (cond.condition_name == "Paralyzed") {
                applyParalyzed(bm, cond.agent_idx);
            } else if (cond.condition_name == "Blinded") {
                applyBlinded(bm, cond.agent_idx);
            } else if (cond.condition_name == "Incapacitated") {
                applyIncapacitated(bm, cond.agent_idx);
            } else if (cond.condition_name == "Banished") {
                // Banished (Banishment / Banishing Shot): gone to a harmless demiplane. Modelled as
                // Untouchable (nothing passes to or from it) + Incapacitated (no actions, Speed 0,
                // concentration broken). The DM's own Untouchable setting is stashed so the
                // teardown (clearSpellConditionEffect) restores it rather than clearing it.
                cond.banish_prev_untouchable = bm.getAgentConditions(cond.agent_idx).untouchable;
                applyIncapacitated(bm, cond.agent_idx);
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.untouchable = true;
                bm.setAgentConditions(cond.agent_idx, ac);
                log_("{} is banished to a harmless demiplane", agentName(bm, cond.agent_idx));
            } else if (cond.condition_name == "Stunned") {
                applyStunned(bm, cond.agent_idx);
            } else if (cond.condition_name == "Charmed") {
                applyCharmed(bm, cond.agent_idx);
                // Track the charm source so Mantle of Majesty can auto-fail Command for a creature
                // Charmed by the casting bard.
                auto cc = bm.getAgentConditions(cond.agent_idx);
                cc.charmed_by = cond.caster_idx;
                bm.setAgentConditions(cond.agent_idx, cc);
            } else if (cond.condition_name == "Frightened") {
                applyFrightened(bm, cond.agent_idx);
            } else if (cond.condition_name == "Restrained") {
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.restrained = true;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "SpeedZero") {
                // Speed 0 rider (Giant Insect Web Bolt): no movement until the SOURCE's next turn
                // starts — weapon riders are caster-ticked (tickAgentConditionsForCaster), so a
                // condition_duration of 1 ends it then. canAgentMove reads the flag.
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.speed_zeroed = true;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "StunningStrikeSaved") {
                // Stunning Strike, saved (SRD 5.2): Speed halved and the next attack roll against the
                // target has Advantage, until the start of the MONK's next turn — caster-ticked like
                // SpeedZero, so a condition_duration of 1 ends it then.
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.stunning_strike_slowed  = true;
                ac.stunning_strike_exposed = true;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "DenyReactions") {
                // Balor Lightning Blade — the target can't take ANY Reaction (opportunity attacks,
                // Shield, Uncanny Dodge, …) until the SOURCE's next turn. The flag is distinct from
                // reaction_used precisely so the target's own beginTurn reset can't restore it early;
                // the duration is keyed to the caster (see the DenyReactions rider setup) so it clears
                // via tickAgentConditionsForCaster at the start of the balor's next turn.
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.reactions_denied = true;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "Prone") {
                // Balor Flame Whip — automatic Prone on hit (no save). Distinct from the Topple/
                // knockdown mastery path, which forces a STR save first; here the generic weapon-
                // condition path applies Prone directly. Routes through applyProne so the Prone
                // rules (gaseous-form immunity) still apply and end-of-prone teardown is unchanged.
                // setProne, not applyProne: addAgentCondition has recorded condition_on already.
                if (setProne(bm, cond.agent_idx))
                    log_("Agent is now prone: movement costs doubled (triple in difficult terrain), disadvantage on attack rolls");
            } else if (cond.condition_name == "Unconscious") {
                applyUnconscious(bm, cond.agent_idx);
            } else if (cond.condition_name == "Poisoned") {
                applyPoisoned(bm, cond.agent_idx);
            } else if (cond.condition_name == "Deafened") {
                applyDeafened(bm, cond.agent_idx);
            } else if (cond.condition_name == "Petrified") {
                applyPetrified(bm, cond.agent_idx);
            } else if (cond.condition_name == "Invisible" || cond.condition_name == "GreaterInvisible") {
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.invisible = true;
                // Greater Invisibility does not end when the creature attacks or casts.
                ac.invisible_persists_on_action = (cond.condition_name == "GreaterInvisible");
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "Outlined") {
                // Faerie Fire: attacks against it have Advantage (determineAdvantage,
                // rollSpellAttack) and it can't benefit from Invisible (VisibilityService).
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.outlined = true;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "Sanctuary") {
                // Sanctuary ward: store the WIS save DC attackers must beat (the caster's spell save DC).
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.sanctuary_active = true;
                ac.sanctuary_dc     = cond.save_dc;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "Gaseous") {
                // Gaseous Form (self-buff). A vampire's Misty Escape grants Immunity to physical
                // damage instead of Resistance — driven by the target's is_vampire, so the exception
                // is intrinsic to being a vampire rather than keyed off the spell name.
                const bool physical_immune = bm.getAgentStats(cond.agent_idx).is_vampire;
                applyGaseousForm(bm, cond.agent_idx, physical_immune);
            } else if (cond.condition_name == "WindWalk") {
                // Wind Walk (SP3, D7): the cloud form is a gaseous form with Fly 300 ft — the same
                // attack/cast lockout (only Dash/Disengage-style actions remain), Prone immunity and
                // B/P/S Resistance (2024 text). Reverting is a free click: endWindWalk.
                applyGaseousForm(bm, cond.agent_idx, false, 300);
                auto ac = bm.getAgentConditions(cond.agent_idx);
                ac.wind_walk = ac.gaseous_form;
                bm.setAgentConditions(cond.agent_idx, ac);
            } else if (cond.condition_name == "Blessed") {
                // Bless (Phase 1) — flag lives on Stats so it reaches rollToHit/rollSpellAttack
                // (const Agent::Stats&) and saveModFor. Cleared via clearSpellConditionEffect.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.blessed = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Baned") {
                // Bane — mirror of Blessed. Flag lives on Stats so it reaches rollToHit/
                // rollSpellAttack and saveModFor (the -1d4). Cleared via clearSpellConditionEffect.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.baned = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "SynapticStatic") {
                // Synaptic Static (T7.1) — -1d6 to attack rolls, ability checks and concentration
                // saves. A Stats flag beside Bane's. Cleared via clearSpellConditionEffect.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.synaptic_static = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Pained") {
                // Power Word Pain (T7.1, S4): the target is also Charmed by the caster. The speed cap,
                // the Disadvantage and the casting save read `pained`.
                applyCharmed(bm, cond.agent_idx);
                auto pc = bm.getAgentConditions(cond.agent_idx);
                pc.pained     = true;
                pc.charmed_by = cond.caster_idx;
                bm.setAgentConditions(cond.agent_idx, pc);
                log_("{} is wracked by pain (Charmed; Speed 10 ft at most)", agentName(bm, cond.agent_idx));
            } else if (cond.condition_name == "MentalPrison") {
                // Mental Prison (T7.5, S5): the marker only remembers the cell; Restrained, Blinded and
                // Deafened ride beside it as their own conditions from the same spell.
                const Cell at = agents[static_cast<std::size_t>(cond.agent_idx)].origin;
                cond.prison_col = at.col;
                cond.prison_row = at.row;
                cond.prison_z   = at.z;
                log_("{} is trapped in a Mental Prison (moving out or a melee attack: 10d10 Psychic)",
                     agentName(bm, cond.agent_idx));
            } else if (cond.condition_name == "BladeWarded") {
                // Blade Ward — attack rolls against this creature take a fresh -1d4. Flag lives on
                // Stats so rollToHit/rollSpellAttack see it. Cleared via clearSpellConditionEffect.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.blade_warded = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Hasted") {
                // Haste (Phase 2) — +2 AC, Advantage on DEX saves, doubled walk Speed, and an
                // extra limited action each turn (refilled in beginTurn). Idempotent: never stack
                // the buff, so a re-cast can't double the AC/speed. The exact walk-speed bonus is
                // recorded so clearSpellConditionEffect restores Speed precisely.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (!st.hasted) {
                    st.ac_temporary_modifications += 2;
                    st.haste_speed_bonus = st.speed_walk;
                    st.speed_walk       += st.haste_speed_bonus;
                    st.save_advantage_mask |= (1 << SaveDex);
                    st.haste_action_available = true;
                    st.hasted = true;
                    bm.setAgentStats(cond.agent_idx, st);
                }
            } else if (cond.condition_name == "HasteLethargy") {
                // Haste's end-of-spell lethargy — Incapacitated + Speed 0 until the end of the
                // target's next turn. Route through applyIncapacitated for the shared side-effects
                // (movement→0, grapples released, concentration broken), then zero the walk Speed
                // itself so beginTurn's refill still yields 0. haste_speed_bonus (0 once Haste is
                // fully torn down) holds the speed to give back when this condition ends.
                applyIncapacitated(bm, cond.agent_idx);
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.haste_speed_bonus = st.speed_walk;
                st.speed_walk = 0;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Aided") {
                // Aid (Phase 3) — raise both maximum and current HP by 5, +5 per slot level above 2.
                // cast_level (Phase 0.2) carries the actual slot used. Idempotent: never stack the
                // bonus, so a re-cast can't permanently inflate hp_max. The granted amount is stashed
                // in aid_hp_bonus so clearSpellConditionEffect gives back exactly what it added.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (st.aid_hp_bonus == 0) {
                    const int bonus = 5 * (1 + std::max(0, cond.cast_level - 2));
                    st.hp_max      += bonus;
                    st.aid_hp_bonus = bonus;
                    bm.setAgentStats(cond.agent_idx, st);
                    // Route the current-HP gain through healAgent so a downed ally is revived and
                    // rejoins initiative (the short-rest heal sets this precedent). Caps at the
                    // freshly raised effectiveMaxHp.
                    healAgent(bm, cond.agent_idx, bonus);
                }
            } else if (cond.condition_name == "Longstriding") {
                // Longstrider — +10 ft walk Speed. Idempotent: store the exact bonus so the
                // teardown restores Speed precisely and a re-cast can't stack it.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (st.longstrider_bonus == 0) {
                    st.longstrider_bonus = 10;
                    st.speed_walk       += 10;
                    bm.setAgentStats(cond.agent_idx, st);
                }
            } else if (cond.condition_name == "ExpeditiousRetreat") {
                // Expeditious Retreat — Dash as a Bonus Action. Reuse the Cunning Action machinery
                // (bonus-action Dash for NPC auto-turns + the GUI's Dash bonus button). Only record
                // it as spell-granted if the creature didn't already have Cunning Action, so the
                // teardown never strips a Rogue's innate feature.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (!st.has_cunning_action) {
                    st.has_cunning_action  = true;
                    st.expeditious_retreat = true;
                    bm.setAgentStats(cond.agent_idx, st);
                }
            } else if (cond.condition_name == "InvestitureFlame") {
                // Investiture of Flame (T7.4): Immunity to Fire, Resistance to Cold. Keep what each
                // replaced (only when the spell improves it) so the teardown restores it exactly.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (st.investiture_fire_saved < 0.0f && st.magic_damage_multipliers[Fire] > 0.0f) {
                    st.investiture_fire_saved = st.magic_damage_multipliers[Fire];
                    st.magic_damage_multipliers[Fire] = 0.0f;
                }
                if (st.investiture_cold_saved < 0.0f && st.magic_damage_multipliers[Cold] > 0.5f) {
                    st.investiture_cold_saved = st.magic_damage_multipliers[Cold];
                    st.magic_damage_multipliers[Cold] = 0.5f;
                }
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "InvestitureWind") {
                // Investiture of Wind (T7.4): Fly Speed 60 ft, and ranged weapon attacks against the
                // creature have Disadvantage. The fly budget this turn grows by what the spell adds.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.ranged_attackers_disadvantage = true;
                if (st.investiture_fly_saved < 0 && st.speed_fly < 60) {
                    st.investiture_fly_saved = st.speed_fly;
                    st.speed_fly_remaining += 60 - st.speed_fly;
                    st.speed_fly = 60;
                }
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Blurred") {
                // Blur — attack rolls against the target have Disadvantage.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.attackers_disadvantage = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Foresight") {
                // Foresight — Advantage on the target's attack rolls and all saves, plus Disadvantage
                // on attack rolls against it.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.has_foresight          = true;
                st.attackers_disadvantage = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Barkskinned") {
                // Barkskin — the target's AC can't be lower than 17. Both weapon and spell attacks now
                // resolve against calculateAC (the effective AC with DEX/armor layered in), so apply the
                // floor to that TOTAL: bump base_ac by exactly the shortfall so calculateAC reports 17.
                // (For an NPC calculateAC == base_ac, so this reduces to the old base-17 behavior.) The
                // exact delta is stored in barkskin_ac_bonus for restore. Idempotent via that field.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                int effective_ac = calculateAC(bm, cond.agent_idx);
                if (st.barkskin_ac_bonus == 0 && effective_ac < 17) {
                    st.barkskin_ac_bonus = 17 - effective_ac;
                    st.base_ac          += st.barkskin_ac_bonus;
                    bm.setAgentStats(cond.agent_idx, st);
                }
            } else if (cond.condition_name == "Enfeebled") {
                // Ray of Enfeeblement — Disadvantage on the target's weapon attacks and −1d8 to its
                // damage rolls (both read the enfeebled flag in resolveAttack/rollDamage).
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.enfeebled = true;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Enlarged" || cond.condition_name == "Reduced") {
                // Enlarge/Reduce — ±1d4 to the target's weapon damage rolls (size_damage_dice read in
                // rollDamage). Enlarge additionally grants Advantage on STR saving throws.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (cond.condition_name == "Enlarged") {
                    st.size_damage_dice     = 1;
                    st.save_advantage_mask |= (1 << SaveStr);
                } else {
                    st.size_damage_dice = -1;
                }
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "MindBlank") {
                // Mind Blank — Immunity to Psychic damage and the Charmed condition. Store the prior
                // Psychic multiplier so the teardown restores it exactly.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                st.immune_charm             = true;
                st.mind_blank_psychic_saved = st.magic_damage_multipliers[Psychic];
                st.magic_damage_multipliers[Psychic] = 0.0f;
                bm.setAgentStats(cond.agent_idx, st);
            } else if (cond.condition_name == "Regenerating") {
                // Regenerate — the target regains 1 HP at the start of each of its turns (reuse the
                // beginTurn regeneration path). Store the prior amount so a Troll's stronger natural
                // regeneration is restored, not clobbered, when the spell ends.
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (st.regenerate_saved < 0) {
                    st.regenerate_saved     = st.regeneration_amount;
                    st.regeneration_amount  = std::max(st.regeneration_amount, 1);
                    bm.setAgentStats(cond.agent_idx, st);
                }
            } else if (cond.condition_name == "Forcecaged") {
                // Forcecage — trap the creature in place (canAgentMove returns false) WITHOUT
                // Incapacitating it: it can still act, attack, and cast. Store the caster's spell
                // save DC so teleportAgent can gate a teleport-out on a CHA save. Cleared in
                // clearSpellConditionEffect on any end path (or on a successful teleport escape).
                Agent::Conditions ac = bm.getAgentConditions(cond.agent_idx);
                ac.forcecaged   = true;
                ac.forcecage_dc = cond.save_dc;
                bm.setAgentConditions(cond.agent_idx, ac);
            }
            // Generic no-heal rider (Pit Fiend poison): while any active condition prevents
            // healing, the creature can't regain HP. Derived flag on Stats so the static
            // healAgent + the Regeneration block can honor it without scanning conditions.
            if (cond.prevents_healing) {
                Agent::Stats st = bm.getAgentStats(cond.agent_idx);
                if (!st.cant_heal) {
                    st.cant_heal = true;
                    bm.setAgentStats(cond.agent_idx, st);
                }
            }
            log_("Applied condition '{}' to {} for {} turns",
                 cond.condition_name, agentName(bm, cond.agent_idx), cond.turns_remaining);
        }
    }

    conditions_.append(cond);
    return cond.condition_id;
}

// ── Sleep: shake a sleeper awake ──────────────────────────────────────────────
bool CombatEngine::isSleepCondition(const BattleMap& bm, const ActiveAgentCondition& c) const
{
    if (c.condition_name != "Incapacitated" && c.condition_name != "Unconscious") return false;
    const int n = static_cast<int>(bm.placedAgents().size());
    if (c.caster_idx < 0 || c.caster_idx >= n || c.spell_idx < 0) return false;
    const auto spells = bm.getAgentSpells(c.caster_idx);
    return c.spell_idx < static_cast<int>(spells.size()) &&
           rules::isSleepSpell(spells[static_cast<std::size_t>(c.spell_idx)]);
}

std::vector<int> CombatEngine::shakeAwakeTargets(const BattleMap& bm, int actor) const
{
    std::vector<int> out;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (actor < 0 || actor >= n) return out;
    const PlacedAgent& ap = agents[static_cast<std::size_t>(actor)];
    if (!ap.agent || ap.removed_from_play || bm.getAgentStats(actor).hp_cur <= 0) return out;
    if (bm.getAgentConditions(actor).incapacitated) return out;
    for (const auto& c : conditions_.all()) {
        const int t = c.agent_idx;
        if (t == actor || t < 0 || t >= n) continue;
        if (std::find(out.begin(), out.end(), t) != out.end()) continue;
        const PlacedAgent& tp = agents[static_cast<std::size_t>(t)];
        if (!tp.agent || tp.removed_from_play) continue;
        if (footprintDistance(ap.origin, ap.agent->getSize(), tp.origin, tp.agent->getSize()) > 1) continue;
        if (isSleepCondition(bm, c)) out.push_back(t);
    }
    return out;
}

bool CombatEngine::shakeAwake(BattleMap& bm, int actor, int target) noexcept
{
    const auto targets = shakeAwakeTargets(bm, actor);
    if (std::find(targets.begin(), targets.end(), target) == targets.end()) return false;
    std::vector<int> ids;
    for (const auto& c : conditions_.all())
        if (c.agent_idx == target && isSleepCondition(bm, c)) ids.push_back(c.condition_id);
    for (int id : ids) removeAgentCondition(bm, id);   // records condition_off; Unconscious leaves Prone
    log_("{} shakes {} awake", agentName(bm, actor), agentName(bm, target));
    return true;
}

void CombatEngine::removeAgentCondition(BattleMap& bm, int condition_id) noexcept
{
    // ConditionTracker::take copies the entry out and erases it before returning — the
    // caster "kickback" (Vistani Curse) must fire on that copy with the container already
    // stable, because onConditionEnded may apply damage that drops the caster and cascades
    // into dropConcentration → removeAgentCondition. No-op unless kickback_dice > 0.
    ActiveAgentCondition ended;
    if (conditions_.take(condition_id, ended))
        onConditionEnded(bm, ended);   // records condition_off
}

const std::vector<ActiveAgentCondition>& CombatEngine::activeAgentConditions() const noexcept
{
    return conditions_.all();
}

std::vector<int> CombatEngine::tickAgentConditions(BattleMap& bm) noexcept
{
    std::vector<int> removed_ids;
    // Delayed effects that auto-detonate on expiry (Delayed Blast Fireball) are resolved AFTER the
    // loop: resolveDelayedEffect can drop a creature unconscious → dropConcentration, which mutates
    // conditions_.all() and would invalidate the iterators below. Copy them out and fire later.
    std::vector<ActiveAgentCondition> auto_detonate;
    // Every ended condition is torn down AFTER the list is rebuilt, through the onConditionEnded
    // chokepoint (flags + curse teardown + kickback). Deferred because that teardown may ADD a new
    // condition (Haste lethargy) or cascade into dropConcentration (curse kickback) — either would
    // invalidate the iterators below if fired mid-loop.
    std::vector<ActiveAgentCondition> ended;

    for (auto& cond : conditions_.mutableAll()) {
        --cond.turns_remaining;
        if (cond.turns_remaining <= 0) {
            removed_ids.push_back(cond.condition_id);
            // Owner-triggered effects (Quivering Palm) leave delay_auto_on_expire false and simply
            // fade harmlessly when the duration runs out.
            if (cond.delayed_trigger && cond.delay_auto_on_expire)
                auto_detonate.push_back(cond);
            ended.push_back(cond);
            if (cond.agent_idx >= 0 && cond.agent_idx < static_cast<int>(bm.placedAgents().size()))
                log_("Condition '{}' expired for {}",
                     cond.condition_name, agentName(bm, cond.agent_idx));
        }
    }

    // Remove expired conditions (survivors keep their relative order)
    conditions_.dropByIds(removed_ids);

    // List is stable again — fire auto-detonations first (Delayed Blast Fireball), then run the
    // single-chokepoint teardown for every ended condition.
    for (const auto& cond : auto_detonate)
        (void)resolveDelayedEffect(bm, cond);
    for (const auto& cond : ended)
        onConditionEnded(bm, cond);

    return removed_ids;
}

std::vector<int> CombatEngine::tickAgentConditionsForCaster(BattleMap& bm, int caster_idx) noexcept
{
    std::vector<int> removed_ids;
    // Every ended condition is torn down after the rebuild through the onConditionEnded chokepoint —
    // same iterator-stability rationale as tickAgentConditions (teardown may add a condition or
    // cascade into dropConcentration).
    std::vector<ActiveAgentCondition> ended;

    for (auto& cond : conditions_.mutableAll()) {
        // Only tick conditions cast by this caster
        if (cond.caster_idx != caster_idx) continue;

        --cond.turns_remaining;
        if (cond.turns_remaining <= 0) {
            removed_ids.push_back(cond.condition_id);
            ended.push_back(cond);
            if (cond.agent_idx >= 0 && cond.agent_idx < static_cast<int>(bm.placedAgents().size()))
                log_("Condition '{}' expired for {} (spell duration ended)",
                     cond.condition_name, agentName(bm, cond.agent_idx));
        }
    }

    // Remove expired conditions (survivors keep their relative order)
    conditions_.dropByIds(removed_ids);

    // Container is stable again — run the single-chokepoint teardown for every ended condition.
    for (const auto& cond : ended)
        onConditionEnded(bm, cond);

    return removed_ids;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Delayed / stored effects (general mechanism)
// ─────────────────────────────────────────────────────────────────────────────

namespace {
    // File-local damage-type name for delayed-effect log lines (combat_resources.cpp's elementName
    // lives in its own anonymous namespace and isn't visible here).
    const char* delayDamageName(MagicDamage_t t) noexcept {
        switch (t) {
            case Acid: return "Acid";   case Cold: return "Cold";   case Fire: return "Fire";
            case Force: return "Force"; case Lightning: return "Lightning"; case Necrotic: return "Necrotic";
            case Poison: return "Poison"; case Psychic: return "Psychic"; case Radiant: return "Radiant";
            case Thunder: return "Thunder"; default: return "damage";
        }
    }
}

int CombatEngine::resolveDelayedEffect(BattleMap& bm, const ActiveAgentCondition& cond) noexcept
{
    RecRollScope rec_roll(*ctx_.rec_, "other", cond.caster_idx, cond.agent_idx, cond.condition_name);   // Step 5d
    const auto& agents = bm.placedAgents();
    const int t = cond.agent_idx;
    if (t < 0 || t >= static_cast<int>(agents.size())) return 0;

    Agent::Stats ts = bm.getAgentStats(t);
    if (ts.hp_max == 0 && ts.hp_cur == 0) return 0;          // not a real combatant

    const std::string label = cond.delay_label.empty() ? cond.condition_name : cond.delay_label;

    // Roll the stored dice + flat bonus.
    int rolled = cond.delay_flat_bonus;
    for (int i = 0; i < cond.delay_dice; ++i)
        rolled += roll(cond.delay_die_size > 0 ? cond.delay_die_size : 1);

    // The owner's stats drive the multiplier (target-side resistance / vulnerability honored).
    Agent::Stats owner = (cond.caster_idx >= 0 && cond.caster_idx < static_cast<int>(agents.size()))
                       ? bm.getAgentStats(cond.caster_idx) : Agent::Stats{};
    float multiplier = effectiveMagicDamageMult(owner, ts, cond.delay_damage_type, true);
    int dmg = static_cast<int>(static_cast<float>(rolled) * multiplier);

    bool saved = false;
    if (cond.delay_requires_save) {
        int save_d20 = roll(20);
        int save_mod = saveModFor(bm, t, cond.save_ability);
        int save_tot = applyIndomitableMight(bm, t, cond.save_ability, save_d20 + save_mod);
        saved = (save_tot >= cond.save_dc);
        log_("{} {} {} ({} vs DC {})", agentName(bm, t),
             saved ? "saves vs" : "fails the save against", label, save_tot, cond.save_dc);
    }

    // Drop-to-zero variant (2014-style Quivering Palm): a failed save reduces the target to 0 HP
    // outright, ignoring the rolled dice. Otherwise a successful save halves (or negates) the damage.
    if (cond.delay_drop_to_zero && !saved) {
        dmg = ts.hp_cur + ts.temp_hp;
    } else if (saved) {
        dmg = cond.delay_half_on_save ? dmg / 2 : 0;
    }

    log_("{} detonates on {}: {} {} damage",
         label, agentName(bm, t), dmg, delayDamageName(cond.delay_damage_type));

    if (dmg > 0) {
        // Apply temp HP first, then real HP (mirrors elementalBurst / applyHandOfHarmEffect).
        int overflow = std::max(0, dmg - ts.temp_hp);
        ts.temp_hp = std::max(0, ts.temp_hp - dmg);
        ts.hp_cur  = std::clamp(ts.hp_cur - overflow, 0, ts.hp_max);
        bm.setAgentStats(t, ts);

        checkConcentrationOnDamage(bm, t, dmg);
        processDamageTaken(bm, t, dmg);
        if (ts.hp_cur <= 0) {
            Agent::Conditions tc = bm.getAgentConditions(t);
            if (!tc.unconscious && !tc.dead) applyUnconscious(bm, t);
        }
    }
    return dmg;
}

void CombatEngine::onConditionEnded(BattleMap& bm, const ActiveAgentCondition& cond) noexcept
{
    const auto& agents = bm.placedAgents();

    // Every end path (save, duration expiry, caster-tick expiry, concentration drop, cures) comes
    // through here, so the recorder's condition_off is written here and nowhere else (Step 5d).
    ctx_.rec_->effect("condition_off", cond.caster_idx, cond.agent_idx, cond.condition_name);

    // ── Base-flag teardown (THE single chokepoint) ──────────────────────────────
    // Reverse the condition's base-flag effect (paralyzed/charmed/invisible/gaseous/…) so speed,
    // actions, and visibility are restored on EVERY end path — save success, duration expiry,
    // concentration drop, Dispel Magic, and death cleanup all funnel through here. Buff-spell
    // teardowns (Bless/Haste/Aid) will hang off this call site too.
    clearSpellConditionEffect(bm, cond);

    // ── Generic no-heal rider teardown (Pit Fiend poison) ───────────────────────
    // If the ended condition prevented healing, recompute the derived cant_heal flag from the
    // agent's REMAINING active conditions — another prevents_healing condition may still be in
    // force. Exclude this condition's id: some end paths call onConditionEnded on a copy before
    // the entry is erased from conditions_.all() (removeAgentCondition-by-id).
    if (cond.prevents_healing && cond.agent_idx >= 0 &&
        cond.agent_idx < static_cast<int>(agents.size())) {
        bool still = false;
        for (const auto& ac : conditions_.all())
            if (ac.agent_idx == cond.agent_idx && ac.condition_id != cond.condition_id &&
                ac.prevents_healing) { still = true; break; }
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.cant_heal != still) {
            st.cant_heal = still;
            bm.setAgentStats(cond.agent_idx, st);
        }
    }

    // ── Vistani Curse of Vulnerability teardown ─────────────────────────────────
    // Restore the target's prior damage multiplier for the cursed type. Done on EVERY
    // end path (before the kickback gates below) so the vulnerability never lingers.
    if (cond.curse_vuln_type_code >= 0) {
        const int tv = cond.agent_idx;
        if (tv >= 0 && tv < static_cast<int>(agents.size())) {
            Agent::Stats ts = bm.getAgentStats(tv);
            const int code = cond.curse_vuln_type_code;
            if (code >= 100) {
                const int pi = code - 100;
                if (pi >= 0 && pi < NumPhysicalDamage_t)
                    ts.physical_damage_multipliers[static_cast<std::size_t>(pi)] = cond.curse_vuln_prev_mult;
            } else if (code < NumMagicDamage_t) {
                ts.magic_damage_multipliers[static_cast<std::size_t>(code)] = cond.curse_vuln_prev_mult;
            }
            bm.setAgentStats(tv, ts);
        }
    }

    // Only curse-style conditions carry a kickback; everything else ends silently here.
    if (cond.kickback_dice <= 0) return;

    // Decision (LOCKED, Vistani plan): no kickback when the cursed target has died — the Vistana
    // is not punished for killing its victim. The tracking entry may still reach an end-path
    // (e.g. duration expiry) while the target is dead, so gate here rather than at each call site.
    const int t = cond.agent_idx;
    if (t >= 0 && t < static_cast<int>(agents.size())) {
        Agent::Conditions tc = bm.getAgentConditions(t);
        if (tc.dead || bm.getAgentStats(t).hp_cur <= 0) return;
    }

    const int c = cond.caster_idx;
    if (c < 0 || c >= static_cast<int>(agents.size())) return;

    Agent::Stats cs = bm.getAgentStats(c);
    if (cs.hp_max == 0 && cs.hp_cur == 0) return;               // not a real combatant

    // Roll the kickback dice (automatic — no save).
    int rolled = 0;
    for (int i = 0; i < cond.kickback_dice; ++i)
        rolled += roll(cond.kickback_die_size > 0 ? cond.kickback_die_size : 1);

    // Honor the caster's own resistance / vulnerability to the kickback damage type.
    float multiplier = effectiveMagicDamageMult(cs, cs, cond.kickback_damage_type, true);
    int dmg = static_cast<int>(static_cast<float>(rolled) * multiplier);

    log_("Curse rebounds on {}: {} {} damage",
         agentName(bm, c), dmg, delayDamageName(cond.kickback_damage_type));

    if (dmg > 0) {
        // Apply temp HP first, then real HP (mirrors resolveDelayedEffect).
        int overflow = std::max(0, dmg - cs.temp_hp);
        cs.temp_hp = std::max(0, cs.temp_hp - dmg);
        cs.hp_cur  = std::clamp(cs.hp_cur - overflow, 0, cs.hp_max);
        bm.setAgentStats(c, cs);

        checkConcentrationOnDamage(bm, c, dmg);
        processDamageTaken(bm, c, dmg);
        if (cs.hp_cur <= 0) {
            Agent::Conditions cc = bm.getAgentConditions(c);
            if (!cc.unconscious && !cc.dead) applyUnconscious(bm, c);
        }
    }
}

int CombatEngine::triggerDelayedEffect(BattleMap& bm, int condition_id) noexcept
{
    const auto& active = conditions_.all();
    auto it = std::find_if(active.begin(), active.end(),
                           [condition_id](const ActiveAgentCondition& c) {
                               return c.condition_id == condition_id && c.delayed_trigger; });
    if (it == active.end()) {
        log_("triggerDelayedEffect: no delayed effect with id {}", condition_id);
        return -1;
    }
    // Resolve on a copy, then remove the planted condition (it is spent whether it hits or misses).
    ActiveAgentCondition cond = *it;
    int dmg = resolveDelayedEffect(bm, cond);
    removeAgentCondition(bm, condition_id);
    return dmg;
}

} // namespace rpg
