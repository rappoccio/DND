// ─────────────────────────────────────────────────────────────────────────────
//  combat_visibility.cpp  –  VisibilityService: vision & hiding
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  R4 of COMBAT_REFACTOR_PLAN.md moved the engine methods that lived here onto
//  VisibilityService (visibility_service.hpp), which owns visibilityMap_; the
//  CombatEngine methods at the bottom of this file are now one-line forwarders
//  so every existing call site is unchanged. See visibility_service.hpp for the
//  three places where this was more than a rename.
//
//  Sections:
//    · Visibility     — computeVisibility, getVisibility, canPerceiveTarget, …
//    · Hiding         — checkHide, checkHiddenAgentDetection
//    · Serialization  — to_json / from_json
//    · CombatEngine   — forwarders preserving the public API
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"
#include "visibility_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>

namespace rpg {

// True if a viewer with these stats can pierce the Invisible condition at `dist_ft`.
// Both Truesight and Blindsight defeat invisibility within their range (Devil's Sight
// and Darkvision do NOT). The Blind Fighting fighting style and the Skulker general feat
// each grant Blindsight 10 ft — queried from hasFeat (not blindsight_range) so they
// round-trip through save/load, which does not serialize the raw sense ranges.
static bool piercesInvisibility(const Agent::Stats& vs, int dist_ft) noexcept {
    return vs.effectiveTruesightRange() >= dist_ft || vs.blindsight_range >= dist_ft
        || (dist_ft <= 10 && (vs.hasFeat("Blind Fighting") || vs.hasFeat("Skulker")));
}

static int chebyshevFeet(const PlacedAgent& a, const PlacedAgent& b) noexcept {
    int dx = std::abs(a.origin.col - b.origin.col);
    int dy = std::abs(a.origin.row - b.origin.row);
    return std::max(dx, dy) * 5;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Visibility
// ─────────────────────────────────────────────────────────────────────────────

bool VisibilityService::canPerceiveTarget(const BattleMap& bm, int viewer_idx, int target_idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (viewer_idx < 0 || viewer_idx >= n || target_idx < 0 || target_idx >= n)
        return true;  // permissive on bad indices; callers handle geometry/range separately
    const PlacedAgent& target = agents[static_cast<std::size_t>(target_idx)];
    const PlacedAgent& viewer = agents[static_cast<std::size_t>(viewer_idx)];
    // Untouchable (Etherealness, phased into a wall/floor): nothing perceives across that seal.
    if (viewer.agent->getConditions().untouchable != target.agent->getConditions().untouchable)
        return false;
    if (darknessConceals(bm, viewer_idx, viewer.origin, target_idx))
        return false;
    // Faerie Fire: an Outlined creature can't benefit from the Invisible condition.
    if (!target.agent->getConditions().invisible || target.agent->getConditions().outlined)
        return true;  // not invisible → perceivable (geometric LoS handled elsewhere)
    if (areAllies(bm, viewer_idx, target_idx))
        return true;  // allies always know where their invisible friend is (RAW: you hide from enemies)
    return piercesInvisibility(viewer.agent->getStats(), chebyshevFeet(viewer, target));
}

bool VisibilityService::canSee(const BattleMap& bm, int viewer_idx, int target_idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (viewer_idx < 0 || viewer_idx >= n || target_idx < 0 || target_idx >= n) return false;
    if (viewer_idx == target_idx) return true;
    const PlacedAgent& viewer = agents[static_cast<std::size_t>(viewer_idx)];
    const PlacedAgent& target = agents[static_cast<std::size_t>(target_idx)];
    const int vsz = viewer.agent->getSize();
    const int tsz = target.agent->getSize();
    if (viewer.agent->getConditions().blinded) {
        // Blinded: only Blindsight (incl. Blind Fighting / Skulker's 10 ft) still perceives.
        const Agent::Stats& vs = viewer.agent->getStats();
        const int dist_ft = footprintDistance(viewer.origin, vsz, target.origin, tsz) * 5;
        const bool blindsight = vs.blindsight_range >= dist_ft
            || (dist_ft <= 10 && (vs.hasFeat("Blind Fighting") || vs.hasFeat("Skulker")));
        if (!blindsight) return false;
    }
    if (!bm.hasClearSight(viewer.origin, vsz, target.origin, tsz)) return false;   // a Wall of Force is invisible
    return canPerceiveTarget(bm, viewer_idx, target_idx);
}

bool VisibilityService::darknessConceals(const BattleMap& bm, int viewer_idx, Cell viewer_origin, int target_idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (viewer_idx < 0 || viewer_idx >= n || target_idx < 0 || target_idx >= n || viewer_idx == target_idx)
        return false;
    if (areAllies(bm, viewer_idx, target_idx))
        return false;

    // A target with any cell out of the darkness is still in plain view; attacks reach any cell of it.
    const PlacedAgent& target = agents[static_cast<std::size_t>(target_idx)];
    const int target_size = target.agent->getSize();
    for (int r = 0; r < target_size; ++r)
        for (int c = 0; c < target_size; ++c)
            if (bm.getLightLevelFor({target.origin.col + c, target.origin.row + r}, viewer_idx)
                    != VisibilityLevel::MagicalDark)
                return false;

    // A viewer in the darkness too isn't shut out by it: updateDarknessBlinding already blinds them,
    // so they fight on with the penalties of that.
    const PlacedAgent& viewer = agents[static_cast<std::size_t>(viewer_idx)];
    const int viewer_size = viewer.agent->getSize();
    for (int r = 0; r < viewer_size; ++r)
        for (int c = 0; c < viewer_size; ++c)
            if (bm.getLightLevelFor({viewer_origin.col + c, viewer_origin.row + r}, viewer_idx)
                    == VisibilityLevel::MagicalDark)
                return false;

    const Agent::Stats& vs = viewer.agent->getStats();
    const int dist_ft = footprintDistance(viewer_origin, viewer_size, target.origin, target_size) * 5;
    return !piercesInvisibility(vs, dist_ft) && vs.devilssight_range < dist_ft;
}

bool VisibilityService::sealedApart(const BattleMap& bm, int a_idx, int b_idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (a_idx < 0 || a_idx >= n || b_idx < 0 || b_idx >= n) return false;
    const auto& ac = agents[static_cast<std::size_t>(a_idx)].agent->getConditions();
    const auto& bc = agents[static_cast<std::size_t>(b_idx)].agent->getConditions();
    return rules::sealedApart(ac, bc);
}

bool VisibilityService::areAllies(const BattleMap& bm, int a_idx, int b_idx) const noexcept
{
    // Single definition lives in rules.hpp (R3 duplicated it there pending this cut).
    return rules::alliedFactions(bm, a_idx, b_idx);
}

void VisibilityService::computeVisibility(BattleMap& bm, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return;

    const PlacedAgent& viewer = agents[static_cast<std::size_t>(agent_idx)];
    const Agent::Stats& viewer_stats = viewer.agent->getStats();

    // Base perception range (in feet): half of base wisdom score, minimum 20 feet
    // This is a heuristic; D&D 5e uses specific rules per situation
    int base_perception = std::max(20, (viewer_stats.wis / 2) * 5);

    // Viewer's senses, forwarded to BattleMap::canSee so this perception cache agrees with the
    // geometric canSee query by construction (DARKNESS_MERGE_HANDOFF.md Phase 1). Both now read the
    // live light-effect layer instead of the dead obscuration layer.
    const int viewer_size = viewer.agent->getSize();
    const int dv = viewer_stats.darkvision_range;
    const int ts = viewer_stats.effectiveTruesightRange();
    const int ds = viewer_stats.devilssight_range;

    // Iterate through all other agents on the map
    for (std::size_t target_idx = 0; target_idx < agents.size(); ++target_idx) {
        if (static_cast<int>(target_idx) == agent_idx)
            continue;  // Don't check visibility to self

        const PlacedAgent& target = agents[target_idx];

        // Allies (same faction) always know where each other are — a hidden or invisible
        // teammate does not vanish from their own party's map (RAW: you hide from enemies).
        const bool ally = areAllies(bm, agent_idx, static_cast<int>(target_idx));

        // Check if target is hidden — if so, they're invisible (to enemies only).
        if (target.agent->getConditions().hidden && !ally) {
            int64_t key = (static_cast<int64_t>(agent_idx) << 32) | static_cast<uint32_t>(target_idx);
            visibilityMap_[key] = VisibilityLevel::Blocked;
            continue;
        }

        // Invisible condition: blocked unless the viewer has Truesight/Blindsight in range.
        if (!ally && target.agent->getConditions().invisible &&
            !target.agent->getConditions().outlined &&   // Faerie Fire cancels Invisible
            !piercesInvisibility(viewer_stats, chebyshevFeet(viewer, target))) {
            int64_t key = (static_cast<int64_t>(agent_idx) << 32) | static_cast<uint32_t>(target_idx);
            visibilityMap_[key] = VisibilityLevel::Blocked;
            continue;
        }

        // Calculate distance from viewer to target (Chebyshev distance = max of dx, dy)
        int dx = std::abs(viewer.origin.col - target.origin.col);
        int dy = std::abs(viewer.origin.row - target.origin.row);
        int chebyshev_distance = std::max(dx, dy);

        VisibilityLevel visibility = VisibilityLevel::Blocked;

        // Check if target is within perception range
        if (chebyshev_distance <= (base_perception / 5)) {  // convert feet to cells (5 ft per cell)
            // Defer LoS + lighting to BattleMap::canSee so this cache matches the geometric query
            // (handles darkvision vs Dark, devil's sight vs MagicalDark, truesight/blindsight, and
            // the live light-effect layer — Darkness/Daylight/fog). perceptionDisadvantage then
            // distinguishes a clear sighting from an obscured one (Dim/fog/darkvision-in-Dark).
            const int target_size = target.agent->getSize();
            if (!bm.canSee(viewer.origin, viewer_size, dv, ts, ds, target.origin, target_size)) {
                visibility = VisibilityLevel::Blocked;
            } else if (bm.perceptionDisadvantage(viewer.origin, viewer_size, dv, ts, ds,
                                                 target.origin, target_size)) {
                visibility = VisibilityLevel::LightlyObscured;
            } else {
                visibility = VisibilityLevel::Clear;
            }
        }

        // Store in visibility map using a combined key (source_idx * large_prime + target_idx)
        // This works for reasonable agent counts (< 1M agents per combat)
        int64_t key = (static_cast<int64_t>(agent_idx) << 32) | static_cast<uint32_t>(target_idx);
        visibilityMap_[key] = visibility;
    }
}

VisibilityLevel VisibilityService::getVisibility(int source_idx, int target_idx) const noexcept
{
    int64_t key = (static_cast<int64_t>(source_idx) << 32) | static_cast<uint32_t>(target_idx);
    auto it = visibilityMap_.find(key);
    if (it != visibilityMap_.end()) {
        return it->second;
    }
    // Default to Blocked if visibility hasn't been computed
    return VisibilityLevel::Blocked;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Hiding
// ─────────────────────────────────────────────────────────────────────────────

HideResult VisibilityService::checkHide(BattleMap& bm, int agent_idx, bool in_combat) noexcept
{
    HideResult result;
    auto agents = bm.placedAgents();

    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) {
        result.log_message = "Invalid agent";
        return result;
    }

    const PlacedAgent& hider_pa = agents[static_cast<std::size_t>(agent_idx)];
    const Agent::Stats& hider_stats = hider_pa.agent->getStats();
    Cell hider_origin = hider_pa.origin;
    int hider_size = hider_pa.agent->getSize();

    // Check if any ENEMY has LOS to the hider — if so, can't hide. Allies (same faction)
    // know where you are and do not prevent or spot a hide (RAW: you hide from creatures
    // that can see you, i.e. your enemies).
    for (std::size_t i = 0; i < agents.size(); ++i) {
        if (static_cast<int>(i) == agent_idx) continue;
        if (areAllies(bm, agent_idx, static_cast<int>(i))) continue;
        if (agents[i].agent->getConditions().incapacitated || agents[i].agent->getStats().hp_cur <= 0) continue;

        const PlacedAgent& observer_pa = agents[i];
        Cell observer_origin = observer_pa.origin;
        int observer_size = observer_pa.agent->getSize();

        // Check line of sight
        if (bm.hasClearSight(hider_origin, hider_size, observer_origin, observer_size)) {
            result.log_message = std::format(
                "{} cannot hide: {} can see them",
                hider_pa.agent->name(), observer_pa.agent->name()
            );
            return result;
        }
    }

    result.valid = true;

    // Roll Stealth check
    RecRollScope rec_st(*ctx_.rec_, "check", agent_idx, -1, "Stealth");   // the encounter record (Step 5d)
    result.stealth_d20 = rules::roll(ctx_, 20);
    int stealth_mod = hider_stats.stealthBonus();
    result.stealth_total = result.stealth_d20 + stealth_mod;
    rec_st.modifier("Stealth", stealth_mod);
    rec_st.d20(result.stealth_total, 0, "");

    ctx_.log("{} attempts to hide (Stealth check): d20={} + {} = {}",
             hider_pa.agent->name(), result.stealth_d20, stealth_mod, result.stealth_total);

    // Contest against enemies with LOS to the hider (allies are skipped — see above).
    bool spotted = false;
    std::string contest_log;

    for (std::size_t i = 0; i < agents.size(); ++i) {
        if (static_cast<int>(i) == agent_idx) continue;
        if (areAllies(bm, agent_idx, static_cast<int>(i))) continue;
        if (agents[i].agent->getConditions().incapacitated || agents[i].agent->getStats().hp_cur <= 0) continue;

        const PlacedAgent& observer_pa = agents[i];
        Cell observer_origin = observer_pa.origin;
        int observer_size = observer_pa.agent->getSize();

        // Only contest against agents who have LOS to the hider
        // (The first loop already confirmed no one has direct LOS, but checking again for clarity)
        if (!bm.hasClearSight(hider_origin, hider_size, observer_origin, observer_size)) {
            continue;  // Agent can't see hider, skip Perception contest
        }

        const Agent::Stats& observer_stats = observer_pa.agent->getStats();
        int observer_perception = 0;

        if (in_combat) {
            // Active Perception roll
            RecRollScope rec_pc(*ctx_.rec_, "check", static_cast<int>(i), agent_idx, "Perception");   // Step 5d
            int perc_d20 = rules::roll(ctx_, 20);
            int perc_mod = (observer_stats.wis - 10) / 2 + (observer_stats.hasPerceptionProf() ? observer_stats.prof_bonus : 0);
            observer_perception = perc_d20 + perc_mod;
            rec_pc.modifier("Perception", perc_mod);
            rec_pc.d20(observer_perception, result.stealth_total, observer_perception >= result.stealth_total ? "success" : "fail");
            contest_log += std::format(
                "\n  {}: Perception check d20={} + {} = {}",
                observer_pa.agent->name(), perc_d20, perc_mod, observer_perception
            );
        } else {
            // Passive Perception
            observer_perception = observer_stats.passivePerception();
            contest_log += std::format("\n  {}: Passive Perception {}", observer_pa.agent->name(), observer_perception);
        }

        if (observer_perception >= result.stealth_total) {
            spotted = true;
            contest_log += " — SPOTTED";
        } else {
            contest_log += " — doesn't notice";
        }
    }

    if (spotted) {
        result.log_message = std::format(
            "{} failed to hide (Stealth {}){}",
            hider_pa.agent->name(), result.stealth_total, contest_log
        );
    } else {
        // The Hidden condition itself is applied by the caller (CombatEngine::checkHide →
        // applyHidden, which lives in combat_conditions.cpp). Nothing below reads it back and
        // nothing is logged after this point, so the observable order is unchanged.
        result.hidden = true;
        result.log_message = std::format(
            "{} successfully hidden (Stealth {}){}",
            hider_pa.agent->name(), result.stealth_total, contest_log
        );
    }

    return result;
}

std::string VisibilityService::checkHiddenAgentDetection(BattleMap& bm, int agent_idx, bool in_combat) noexcept
{
    auto agents = bm.placedAgents();

    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) {
        return "";  // Invalid agent
    }

    const PlacedAgent& hider_pa = agents[static_cast<std::size_t>(agent_idx)];
    const Agent::Conditions& hider_cond = hider_pa.agent->getConditions();

    if (!hider_cond.hidden) {
        return "";  // Agent not hidden, no detection check needed
    }

    const Agent::Stats& hider_stats = hider_pa.agent->getStats();
    Cell hider_origin = hider_pa.origin;
    int hider_size = hider_pa.agent->getSize();
    int hider_stealth = hider_stats.stealthBonus();

    // Check each other agent for LOS
    std::string detection_log;
    bool spotted = false;

    for (std::size_t i = 0; i < agents.size(); ++i) {
        if (static_cast<int>(i) == agent_idx) continue;
        if (areAllies(bm, agent_idx, static_cast<int>(i))) continue;  // allies don't try to spot you
        if (agents[i].agent->getConditions().incapacitated || agents[i].agent->getStats().hp_cur <= 0) continue;

        const PlacedAgent& observer_pa = agents[i];
        Cell observer_origin = observer_pa.origin;
        int observer_size = observer_pa.agent->getSize();

        // Only check agents with LOS to the hidden agent
        if (!bm.hasClearSight(hider_origin, hider_size, observer_origin, observer_size)) {
            continue;
        }

        // Agent has LOS, roll Perception to detect
        const Agent::Stats& observer_stats = observer_pa.agent->getStats();
        int observer_perception = 0;
        int perc_d20 = 0;
        int perc_mod = 0;
        bool is_passive = false;

        if (in_combat) {
            // Active Perception roll
            RecRollScope rec_pc(*ctx_.rec_, "check", static_cast<int>(i), agent_idx, "Perception");   // Step 5d
            perc_d20 = rules::roll(ctx_, 20);
            perc_mod = (observer_stats.wis - 10) / 2 + (observer_stats.hasPerceptionProf() ? observer_stats.prof_bonus : 0);
            observer_perception = perc_d20 + perc_mod;
            rec_pc.modifier("Perception", perc_mod);
            rec_pc.d20(observer_perception, 0, "");
        } else {
            // Passive Perception
            is_passive = true;
            observer_perception = observer_stats.passivePerception();
            perc_mod = (observer_stats.wis - 10) / 2 + (observer_stats.hasPerceptionProf() ? observer_stats.prof_bonus : 0);
        }

        if (observer_perception >= hider_stealth) {
            spotted = true;
            if (is_passive) {
                detection_log += std::format(
                    "\n  {}: Passive Perception {} vs {} Stealth {} — SPOTTED",
                    observer_pa.agent->name(), observer_perception,
                    hider_pa.agent->name(), hider_stealth
                );
            } else {
                detection_log += std::format(
                    "\n  {}: Perception d20={} + {} = {} vs {} Stealth {} — SPOTTED",
                    observer_pa.agent->name(), perc_d20, perc_mod, observer_perception,
                    hider_pa.agent->name(), hider_stealth
                );
            }
        } else {
            if (is_passive) {
                detection_log += std::format(
                    "\n  {}: Passive Perception {} vs {} Stealth {} — doesn't notice",
                    observer_pa.agent->name(), observer_perception,
                    hider_pa.agent->name(), hider_stealth
                );
            } else {
                detection_log += std::format(
                    "\n  {}: Perception d20={} + {} = {} vs {} Stealth {} — doesn't notice",
                    observer_pa.agent->name(), perc_d20, perc_mod, observer_perception,
                    hider_pa.agent->name(), hider_stealth
                );
            }
        }
    }

    if (spotted) {
        // Reveal the hidden agent
        Agent::Conditions cond = bm.getAgentConditions(agent_idx);
        cond.hidden = false;
        bm.setAgentConditions(agent_idx, cond);

        return std::format("{} is no longer hidden{}", hider_pa.agent->name(), detection_log);
    }

    return "";  // Still hidden
}

// ─────────────────────────────────────────────────────────────────────────────
//  Serialization
// ─────────────────────────────────────────────────────────────────────────────

nlohmann::json VisibilityService::to_json() const
{
    nlohmann::json entries = nlohmann::json::array();
    for (const auto& [key, level] : visibilityMap_)
        entries.push_back({{"key", key}, {"level", static_cast<int>(level)}});
    return nlohmann::json{{"visibility_map", entries}};
}

void VisibilityService::from_json(const nlohmann::json& j)
{
    visibilityMap_.clear();
    if (auto it = j.find("visibility_map"); it != j.end()) {
        for (const auto& entry : *it)
            visibilityMap_[entry.value("key", static_cast<int64_t>(0))] =
                static_cast<VisibilityLevel>(entry.value("level", 0));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  CombatEngine forwarders
//
//  The Python API and the ~60 internal call sites across the combat_*.cpp TUs stay
//  exactly as they were (COMBAT_REFACTOR_PLAN.md: land the sub-engine additively,
//  migrate call sites to vis_ later, TU by TU).
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::computeVisibility(BattleMap& bm, int agent_idx) noexcept
{
    vis_.computeVisibility(bm, agent_idx);
}

VisibilityLevel CombatEngine::getVisibility(int source_idx, int target_idx) const noexcept
{
    return vis_.getVisibility(source_idx, target_idx);
}

bool CombatEngine::canPerceiveTarget(const BattleMap& bm, int viewer_idx, int target_idx) const noexcept
{
    return vis_.canPerceiveTarget(bm, viewer_idx, target_idx);
}

bool CombatEngine::canSee(const BattleMap& bm, int viewer_idx, int target_idx) const noexcept
{
    return vis_.canSee(bm, viewer_idx, target_idx);
}

bool CombatEngine::umbralSightHides(const BattleMap& bm, int viewer_idx, int ranger_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (viewer_idx < 0 || viewer_idx >= n || ranger_idx < 0 || ranger_idx >= n || viewer_idx == ranger_idx)
        return false;
    const PlacedAgent& rg = agents[static_cast<std::size_t>(ranger_idx)];
    const Agent::Stats& rs = rg.agent->getStats();
    if (!rs.hasClass(CharacterClass::Ranger) || rs.ranger_subclass != GloomStalkerPath ||
        rs.classLevel(CharacterClass::Ranger) < 3) return false;
    if (vis_.areAllies(bm, viewer_idx, ranger_idx)) return false;
    // "While entirely in Darkness": every cell of the Ranger, as this viewer perceives it. Magical
    // darkness is darknessConceals' business — Darkvision doesn't see through it in the first place.
    const int rsz = rg.agent->getSize();
    for (int r = 0; r < rsz; ++r)
        for (int c = 0; c < rsz; ++c)
            if (bm.getLightLevelFor({rg.origin.col + c, rg.origin.row + r}, viewer_idx) != VisibilityLevel::Dark)
                return false;
    // "A creature that relies on Darkvision to see you in that Darkness": Darkvision reaches the
    // Ranger and no other sense that works in the dark does.
    const PlacedAgent& vw = agents[static_cast<std::size_t>(viewer_idx)];
    const Agent::Stats& vs = vw.agent->getStats();
    const int dist_ft = footprintDistance(vw.origin, vw.agent->getSize(), rg.origin, rsz) * 5;
    if (vs.darkvision_range < dist_ft) return false;
    return !piercesInvisibility(vs, dist_ft) && vs.devilssight_range < dist_ft;
}

bool CombatEngine::darknessConceals(const BattleMap& bm, int viewer_idx, Cell viewer_origin, int target_idx) const noexcept
{
    return vis_.darknessConceals(bm, viewer_idx, viewer_origin, target_idx);
}

bool CombatEngine::sealedApart(const BattleMap& bm, int a_idx, int b_idx) const noexcept
{
    return vis_.sealedApart(bm, a_idx, b_idx);
}

bool CombatEngine::areAllies(const BattleMap& bm, int a_idx, int b_idx) const noexcept
{
    return vis_.areAllies(bm, a_idx, b_idx);
}

HideResult CombatEngine::checkHide(BattleMap& bm, int agent_idx, bool in_combat) noexcept
{
    HideResult result = vis_.checkHide(bm, agent_idx, in_combat);
    // applyHidden belongs to the condition layer (combat_conditions.cpp → the future
    // ConditionTracker), so the write stays on the engine rather than being duplicated into
    // VisibilityService. See visibility_service.hpp, seam 3, for why the order is unchanged.
    if (result.hidden) applyHidden(bm, agent_idx);
    return result;
}

std::string CombatEngine::checkHiddenAgentDetection(BattleMap& bm, int agent_idx, bool in_combat) noexcept
{
    return vis_.checkHiddenAgentDetection(bm, agent_idx, in_combat);
}

} // namespace rpg
