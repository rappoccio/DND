// ─────────────────────────────────────────────────────────────────────────────
//  combat_movement.cpp  –  CombatEngine movement, teleport, terrain slip
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  Sections:
//    · Move budgets   — get*/spend* Walk/Fly/Swim/Burrow, clearMovement
//    · Movement       — canAgentMove, moveAgent (with spell-effect checking)
//    · Jump & teleport— jumpAgent, teleportAgent, isValidTeleportDestination,
//                       placeTeleportedAgents
//    · Terrain        — checkSlippingTerrain
//    · Stand up       — standup
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rpg {

// ─────────────────────────────────────────────────────────────────────────────
//  Move budgets
// ─────────────────────────────────────────────────────────────────────────────

// The budget bookkeeping itself moved to MovementController (movement_controller.hpp,
// COMBAT_REFACTOR_PLAN.md R4b); these are forwarders so the pybind11 bindings, main.py
// and every internal call site stay exactly as they were.

int CombatEngine::getWalkRemaining(int agent_idx) const noexcept
{
    return mv_.getWalkRemaining(agent_idx);
}

int CombatEngine::getFlyRemaining(int agent_idx) const noexcept
{
    return mv_.getFlyRemaining(agent_idx);
}

int CombatEngine::getSwimRemaining(int agent_idx) const noexcept
{
    return mv_.getSwimRemaining(agent_idx);
}

int CombatEngine::getBurrowRemaining(int agent_idx) const noexcept
{
    return mv_.getBurrowRemaining(agent_idx);
}

int CombatEngine::spendWalk(int agent_idx, int feet) noexcept
{
    return mv_.spendWalk(agent_idx, feet);
}

int CombatEngine::spendFly(int agent_idx, int feet) noexcept
{
    return mv_.spendFly(agent_idx, feet);
}

int CombatEngine::spendSwim(int agent_idx, int feet) noexcept
{
    return mv_.spendSwim(agent_idx, feet);
}

int CombatEngine::spendBurrow(int agent_idx, int feet) noexcept
{
    return mv_.spendBurrow(agent_idx, feet);
}

void CombatEngine::clearMovement() noexcept
{
    mv_.clearMovement();
}

// ─────────────────────────────────────────────────────────────────────────────
//  Movement (with spell effect checking)
// ─────────────────────────────────────────────────────────────────────────────

bool CombatEngine::canAgentMove(const BattleMap& bm, int idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size()))
        return false;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    // Check for any condition that reduces speed to 0
    if (cond.incapacitated || cond.unconscious || cond.paralyzed
            || cond.restrained                 // Restrained (e.g. Nature's Wrath): Speed 0
            || cond.branches_speed_zeroed       // World Tree Branches of the Tree: Speed 0 this turn
            || cond.speed_zeroed                // SpeedZero rider (Web Bolt): Speed 0 until the source's next turn
            || cond.forcecaged) {               // Forcecage: trapped — can't walk out (teleport-out needs a CHA save)
        return false;
    }
    // A grapple only pins the creature while its grappler can still maintain it (alive, conscious,
    // not incapacitated). A grapple whose grappler is gone no longer zeroes Speed.
    if (cond.grappled && grapplerActive(bm, idx))
        return false;
    return true;
}

bool CombatEngine::moveAgent(BattleMap& bm, int idx, Cell newOrigin, MovementType type) noexcept
{
    // Get old position before moving
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size()))
        return false;

    // Check if agent is incapacitated or unconscious - cannot move
    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (cond.incapacitated || cond.unconscious) {
        log_("Movement blocked: agent is incapacitated or unconscious");
        return false;
    }

    // Forcecage traps the creature in place: it can act but can't walk out (only a CHA-saved
    // teleport frees it — see teleportAgent). Hard-block here too so no movement path (NPC driver,
    // drag, RL) can slide it out of the cage, matching the grappled guard below.
    if (cond.forcecaged) {
        log_("Movement blocked: {} is trapped in a Forcecage (Speed 0)", agentName(bm, idx));
        return false;
    }

    // Check if agent is grappled - cannot move (Speed = 0).
    // A grapple is released the instant the grappler becomes Incapacitated/Unconscious/dies
    // (see dropGrapplesBy in applyIncapacitated/applyUnconscious). Distance alone does NOT break a
    // grapple — the grappler can drag this creature along (at 2x cost); it ends only via drop/escape.
    if (cond.grappled) {
        if (grapplerActive(bm, idx)) {
            log_("Movement blocked: grappled creature cannot move (Speed = 0)");
            return false;
        }
        // Grappler is gone/downed/incapacitated (or the reference is stale): the grapple has silently
        // ended. Self-heal the flag so this creature regains its Speed instead of staying pinned.
        cond.grappled = false;
        cond.grappler_idx = -1;
        bm.setAgentConditions(idx, cond);
        log_("{}'s grapple has ended (grappler can no longer maintain it); movement allowed",
             agentName(bm, idx));
    }

    Cell oldOrigin = agents[static_cast<std::size_t>(idx)].origin;

    // Grappling a creature doubles the cost of every foot of movement (you drag it along). That
    // surcharge is charged inside BattleMap::moveAgent against the agent's own movement budget — the
    // same one a Dash, exhaustion, and every speed modifier flow through — so it scales with them.
    // (It used to be charged here against the engine's separate per-turn walk budget — now
    // MovementController's — which never received a Dash bonus and so capped a grappler at base
    // speed even after Dashing.)

    // Check if agent is Frightened and would move toward fear source
    for (const auto& ac : conditions_.all()) {
        if (ac.agent_idx == idx && ac.condition_name == "Frightened" && ac.caster_idx >= 0) {
            Cell src  = bm.placedAgents()[ac.caster_idx].origin;
            int cur_d = std::max(std::abs(oldOrigin.col - src.col), std::abs(oldOrigin.row - src.row));
            int new_d = std::max(std::abs(newOrigin.col - src.col), std::abs(newOrigin.row - src.row));
            if (new_d < cur_d) {
                log_("Movement blocked: Frightened cannot move closer to fear source");
                return false;
            }
            break;
        }
    }

    // Command (Flee/Approach): the Bard's Command forces a one-turn movement direction relative to
    // the bard. Flee = the target must move away (cannot decrease the distance); Approach = the
    // target must move toward (cannot increase the distance). Both expire as the bard's next turn
    // begins (1-turn duration keyed to the bard).
    for (const auto& ac : conditions_.all()) {
        if (ac.agent_idx != idx || ac.caster_idx < 0) continue;
        const bool flee     = (ac.condition_name == "CommandFlee");
        const bool approach = (ac.condition_name == "CommandApproach");
        if (!flee && !approach) continue;
        Cell src  = bm.placedAgents()[ac.caster_idx].origin;
        int cur_d = std::max(std::abs(oldOrigin.col - src.col), std::abs(oldOrigin.row - src.row));
        int new_d = std::max(std::abs(newOrigin.col - src.col), std::abs(newOrigin.row - src.row));
        if (flee && new_d < cur_d) {
            log_("Movement blocked: Command (Flee) — cannot move closer to {}",
                 agentName(bm, ac.caster_idx));
            return false;
        }
        if (approach && new_d > cur_d) {
            log_("Movement blocked: Command (Approach) — cannot move away from {}",
                 agentName(bm, ac.caster_idx));
            return false;
        }
        break;
    }

    // The encounter record (Step 5d): a Move segment, its path, mode and cost (E5).
    const bool rec_on = ctx_.rec_->on();
    auto rec_budget = [&] {
        const Agent& a = *bm.placedAgents()[static_cast<std::size_t>(idx)].agent;
        return a.getWalkRemaining() + a.getFlyRemaining() + a.getSwimRemaining() + a.getBurrowRemaining();
    };
    const int rec_before = rec_on ? rec_budget() : 0;
    if (rec_on) ctx_.rec_->beginSegment("Move", idx);

    // Delegate to BattleMap for pathfinding and movement budget logic
    if (!bm.moveAgent(idx, newOrigin, type))
        return false;

    // The cells this move passed through (plan D3): the route walked, or the straight line for
    // flight. Copied now, before anything else can move a creature and replace lastMovePath().
    const std::vector<Cell> pathCells = movedThrough(bm.lastMovePath(), oldOrigin, newOrigin, type);
    if (rec_on) {
        std::vector<RecCell> rp{RecCell{oldOrigin.col, oldOrigin.row}};
        for (const Cell& c : pathCells) rp.push_back(RecCell{c.col, c.row});
        rp.push_back(RecCell{newOrigin.col, newOrigin.row});
        const char* mode = type == MovementType::Fly ? "fly" : type == MovementType::Swim ? "swim"
                         : type == MovementType::Burrow ? "burrow" : "walk";
        ctx_.rec_->addMove(rp, mode, std::max(0, rec_before - rec_budget()));
    }

    // Charger (D9): remember a walk's route for a Charge Attack; any other kind of move clears it.
    if (type == MovementType::Walk) mv_.setLastWalk(idx, pathCells);
    else                            mv_.clearLastWalk(idx);

    if (newOrigin != oldOrigin) detonateBoomingBlade(bm, idx);
    (void)mentalPrisonBreakout(bm, idx);   // T7.5: left the Mental Prison's cell

    // NPC turn playback: record the route actually taken (no-op unless an automated turn is
    // recording) so the GUI can slide the token along it instead of teleporting.
    recordNpcMove(idx, bm.lastMovePath());

    // Check for spell effects along the route from old to new position. A creature that
    // enters a zone is affected at most once per turn (see applyZoneIfNewThisTurn).
    for (const auto& pathCell : pathCells) {
        for (const auto& effect : bm.activeSpellEffects()) {
            if (!effect.spell.effects_on_enter) continue;     // cast-time-only area (Entangle)
            if (zoneSparesTarget(bm, effect, idx)) continue;  // self + allies (faction rules)
            if (std::find(effect.cells.begin(), effect.cells.end(), pathCell) != effect.cells.end())
                applyZoneIfNewThisTurn(bm, effect, idx);
        }
    }

    // A moving Sphere (Emanation) anchored to this agent follows them as they move.
    followAnchoredEffects(bm, idx);

    // Check for slipping terrain (ice/grease) along the path
    checkSlippingTerrain(bm, idx, oldOrigin, newOrigin, pathCells);

    // Update darkness-based blinding after movement
    updateDarknessBlinding(bm, idx);

    // If grappling someone, drag them along maintaining relative position
    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        if (i == idx) continue;
        Agent::Conditions grappled_cond = bm.getAgentConditions(i);
        if (grappled_cond.grappled && grappled_cond.grappler_idx == idx) {
            // Calculate relative offset of grappled creature from grappler
            int offset_col = agents[i].origin.col - oldOrigin.col;
            int offset_row = agents[i].origin.row - oldOrigin.row;

            // Try to maintain the same relative position
            Cell preferred = Cell(newOrigin.col + offset_col, newOrigin.row + offset_row);
            Cell drag_dest = preferred;

            // Check if preferred position is valid
            bool position_valid = bm.setAgentPosition(i, preferred);

            // If preferred position blocked, find adjacent unoccupied cell
            if (!position_valid) {
                bool found = false;
                // Try all 8 adjacent cells
                const int deltas[][2] = {{0,1}, {0,-1}, {1,0}, {-1,0}, {1,1}, {-1,-1}, {1,-1}, {-1,1}};
                for (const auto& delta : deltas) {
                    Cell candidate = Cell(newOrigin.col + delta[0], newOrigin.row + delta[1]);
                    if (bm.setAgentPosition(i, candidate)) {
                        drag_dest = candidate;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    // No valid position found, leave creature at current position
                    continue;
                }
            } else {
                drag_dest = preferred;
            }

            log_("Grappled creature dragged");
        }
    }

    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Jump & teleport
// ─────────────────────────────────────────────────────────────────────────────

bool CombatEngine::jumpAgent(BattleMap& bm, int idx, Cell newOrigin, bool is_running) noexcept
{
    // Get old position before jumping
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size()))
        return false;
    Cell oldOrigin = agents[static_cast<std::size_t>(idx)].origin;

    // Delegate to BattleMap for jump logic
    const bool rec_on = ctx_.rec_->on();   // the encounter record (Step 5d): a jump is a Move
    const int rec_before = rec_on ? bm.placedAgents()[static_cast<std::size_t>(idx)].agent->getWalkRemaining() : 0;
    if (rec_on) ctx_.rec_->beginSegment("Move", idx);
    if (!bm.jumpAgent(idx, newOrigin, is_running))
        return false;
    mv_.clearLastWalk(idx);   // Charger (D9): a jump is not a walk

    if (newOrigin != oldOrigin) detonateBoomingBlade(bm, idx);
    (void)mentalPrisonBreakout(bm, idx);   // T7.5: left the Mental Prison's cell

    // Check for spell effects along the jump path
    std::vector<Cell> pathCells = getCellsAlongPath(oldOrigin, newOrigin);
    if (rec_on) {
        std::vector<RecCell> rp{RecCell{oldOrigin.col, oldOrigin.row}};
        for (const Cell& c : pathCells) rp.push_back(RecCell{c.col, c.row});
        rp.push_back(RecCell{newOrigin.col, newOrigin.row});
        ctx_.rec_->addMove(rp, "jump",
            std::max(0, rec_before - bm.placedAgents()[static_cast<std::size_t>(idx)].agent->getWalkRemaining()));
    }

    // Track which effects we've already applied
    std::unordered_set<int> appliedEffects;

    for (const auto& pathCell : pathCells) {
        for (const auto& effect : bm.activeSpellEffects()) {
            if (appliedEffects.count(effect.effect_id)) continue;
            if (zoneSparesTarget(bm, effect, idx)) continue;  // self + allies (faction rules)

            auto it = std::find(effect.cells.begin(), effect.cells.end(), pathCell);
            if (it != effect.cells.end()) {
                applySpellEffect(bm, effect, idx);
                appliedEffects.insert(effect.effect_id);
            }
        }
    }

    // Update darkness-based blinding after jump
    updateDarknessBlinding(bm, idx);

    return true;
}

void CombatEngine::detonateBoomingBlade(BattleMap& bm, int idx) noexcept
{
    // Collect first: triggerDelayedEffect removes the condition (and may drop the mover unconscious).
    std::vector<int> ids;
    for (const auto& c : conditions_.all())
        if (c.agent_idx == idx && c.delayed_trigger && c.condition_name == "BoomingBlade")
            ids.push_back(c.condition_id);
    for (int id : ids)
        (void)triggerDelayedEffect(bm, id);
}

int CombatEngine::mentalPrisonBreakout(BattleMap& bm, int idx, bool melee_attack) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return 0;
    const ActiveAgentCondition* found = nullptr;
    for (const auto& c : conditions_.all())
        if (c.agent_idx == idx && c.condition_name == "MentalPrison") { found = &c; break; }
    if (!found) return 0;
    const ActiveAgentCondition prison = *found;   // a copy: ending the spell erases the original
    const Cell at = agents[static_cast<std::size_t>(idx)].origin;
    const bool moved = at.col != prison.prison_col || at.row != prison.prison_row || at.z != prison.prison_z;
    if (!moved && !melee_attack) return 0;
    log_("{} {} the Mental Prison", agentName(bm, idx), moved ? "is moved out of" : "attacks through");

    // The spell ends: the caster's concentration on it, then whatever of it is left on the prisoner
    // (Restrained, Blinded, Deafened, the marker), so it ends even without concentration.
    const int caster = prison.caster_idx;
    if (caster >= 0 && caster < static_cast<int>(agents.size())) {
        const auto& spells = bm.getAgentSpells(caster);
        const bool known = prison.spell_idx >= 0 && prison.spell_idx < static_cast<int>(spells.size());
        const std::string name = known ? spells[static_cast<std::size_t>(prison.spell_idx)].name
                                       : std::string("Mental Prison");
        const Agent::Conditions cc = bm.getAgentConditions(caster);
        if (cc.concentrating && cc.concentrating_on == name) (void)dropConcentration(bm, caster);
    }
    std::vector<int> ids;
    for (const auto& c : conditions_.all())
        if (c.agent_idx == idx && c.caster_idx == prison.caster_idx && c.spell_idx == prison.spell_idx)
            ids.push_back(c.condition_id);
    for (int id : ids) removeAgentCondition(bm, id);

    // 10d10 Psychic, no save, through the stored-damage resolver.
    ActiveAgentCondition burst = prison;
    burst.delay_dice          = 10;
    burst.delay_die_size      = 10;
    burst.delay_flat_bonus    = 0;
    burst.delay_damage_type   = MagicDamage_t::Psychic;
    burst.delay_requires_save = false;
    burst.delay_drop_to_zero  = false;
    burst.delay_label         = "Mental Prison";
    return resolveDelayedEffect(bm, burst);
}

void CombatEngine::checkMentalPrisons(BattleMap& bm) noexcept
{
    std::vector<int> prisoners;
    for (const auto& c : conditions_.all())
        if (c.condition_name == "MentalPrison") prisoners.push_back(c.agent_idx);
    for (int p : prisoners) (void)mentalPrisonBreakout(bm, p);
}

bool CombatEngine::teleportAgent(BattleMap& bm, int idx, int target_col, int target_row) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size()))
        return false;

    Cell targetCell{target_col, target_row};

    // Check if target cell is blocked by terrain (walls, chasms, etc.)
    const CellSet& disallowed = bm.disallowedCells();
    if (disallowed.count(targetCell))
        return false;

    // Check bounds
    if (target_col < 0 || target_row < 0 || target_col >= bm.gridCols() || target_row >= bm.gridRows())
        return false;

    // Forcecage: a trapped creature can leave the cage by teleporting, but must FIRST succeed on a
    // Charisma saving throw vs the caster's spell save DC (RAW). This is the single chokepoint every
    // teleport funnels through (Misty Step, Dimension Door, Teleport, Shadow Step, Steps of the Fey,
    // Misty Escape, Psychic Teleportation, Arcane Charge, …), so gating here covers them all. A failed
    // attempt is wasted (the teleport is blocked); a success frees the creature — the cage condition
    // ends — and the teleport proceeds. Non-caged movers (forcecaged == false) pass straight through.
    {
        Agent::Conditions mcond = bm.getAgentConditions(idx);
        if (mcond.forcecaged) {
            RecRollScope rec_sv(*ctx_.rec_, "save", idx, -1, "Forcecage");   // Step 5d
            rec_sv.ability("CHA");
            int d20   = roll(20);
            int total = d20 + saveModFor(bm, idx, SaveCha);
            rec_sv.d20(total, mcond.forcecage_dc, total >= mcond.forcecage_dc ? "success" : "fail", false, d20 == 1);
            if (total < mcond.forcecage_dc) {
                log_("{} tries to teleport out of the Forcecage but fails the Charisma save "
                     "({} vs DC {}) — the teleport is blocked.",
                     agentName(bm, idx), total, mcond.forcecage_dc);
                return false;
            }
            log_("{} succeeds the Charisma save ({} vs DC {}) and teleports free of the Forcecage!",
                 agentName(bm, idx), total, mcond.forcecage_dc);
            // Escaped: end the underlying Forcecaged condition (which clears the flag via
            // clearSpellConditionEffect) so it no longer traps the creature at its new location.
            int cage_id = -1;
            for (const auto& c : conditions_.all())
                if (c.agent_idx == idx && c.condition_name == "Forcecaged") { cage_id = c.condition_id; break; }
            if (cage_id >= 0) removeAgentCondition(bm, cage_id);
        }
    }

    // Set the new position
    const Cell rec_from = agents[static_cast<std::size_t>(idx)].origin;
    if (!bm.setAgentPosition(idx, targetCell))
        return false;
    ctx_.rec_->effect("teleport", -1, idx, {}, 0, RecCell{rec_from.col, rec_from.row},
                      RecCell{targetCell.col, targetCell.row});   // the encounter record (Step 5d)
    (void)mentalPrisonBreakout(bm, idx);   // T7.5: teleported out of a Mental Prison

    // Check for spell effects at the destination
    for (const auto& effect : bm.activeSpellEffects()) {
        if (zoneSparesTarget(bm, effect, idx)) continue;  // self + allies (faction rules)
        auto it = std::find(effect.cells.begin(), effect.cells.end(), targetCell);
        if (it != effect.cells.end()) {
            applySpellEffect(bm, effect, idx);
        }
    }

    // An Emanation anchored to the teleporter (Spirit Guardians) goes with them.
    followAnchoredEffects(bm, idx);

    // Update darkness-based blinding after teleport
    updateDarknessBlinding(bm, idx);

    return true;
}

void CombatEngine::followAnchoredEffects(BattleMap& bm, int idx) noexcept
{
    // Snapshot each anchored zone's footprint, re-center it, then affect creatures the
    // zone newly swept onto — "whenever the Emanation enters a creature's space" (once/turn).
    const auto& agents = bm.placedAgents();
    std::vector<std::pair<int, std::vector<Cell>>> oldAnchoredCells;  // (effect_id, cells before move)
    for (const auto& effect : bm.activeSpellEffects())
        if (effect.anchor_agent_idx == idx)
            oldAnchoredCells.emplace_back(effect.effect_id, effect.cells);

    recomputeAnchoredEffects(bm, idx);

    for (const auto& [eff_id, oldCells] : oldAnchoredCells) {
        const ActiveSpellEffect* eff = nullptr;
        for (const auto& e : bm.activeSpellEffects())
            if (e.effect_id == eff_id) { eff = &e; break; }
        if (!eff) continue;
        // An Emanation that only hurts creatures starting their turn in it (the Helm of
        // Brilliance's Diamond Light: effects_on_enter false) does nothing as it sweeps on.
        if (!eff->spell.effects_on_enter) continue;
        for (int j = 0; j < static_cast<int>(agents.size()); ++j) {
            if (zoneSparesTarget(bm, *eff, j)) continue;  // anchor + allies (faction rules)
            const PlacedAgent& other = agents[static_cast<std::size_t>(j)];
            if (footprintOverlapsCells(other, eff->cells) && !footprintOverlapsCells(other, oldCells))
                applyZoneIfNewThisTurn(bm, *eff, j);
        }
    }
}

bool CombatEngine::isValidTeleportDestination(const BattleMap& bm, int col, int row) const noexcept
{
    // Check bounds
    if (col < 0 || row < 0 || col >= bm.gridCols() || row >= bm.gridRows())
        return false;

    // Check if blocked by terrain
    Cell destination{col, row};
    const CellSet& disallowed = bm.disallowedCells();
    if (disallowed.count(destination))
        return false;
    // Wall of Force: a teleport crosses it but can't end inside it.
    if (bm.isForceWall(destination))
        return false;

    return true;
}

int CombatEngine::placeTeleportedAgents(BattleMap& bm, const std::vector<int>& agent_indices,
                                        int dest_col, int dest_row) noexcept
{
    if (agent_indices.empty())
        return 0;

    // Validate destination
    if (!isValidTeleportDestination(bm, dest_col, dest_row))
        return 0;

    int placed_count = 0;

    // Place the first agent at the destination
    if (!agent_indices.empty()) {
        // A Forcecaged agent's teleport is a single all-or-nothing CHA-save attempt (rolled inside
        // teleportAgent). If it fails, abort entirely — the ring search below must NOT re-attempt the
        // same caged agent at nearby cells, which would roll a fresh save each time until one passed.
        const bool first_caged = bm.getAgentConditions(agent_indices[0]).forcecaged;
        if (teleportAgent(bm, agent_indices[0], dest_col, dest_row))
            placed_count++;
        else if (first_caged)
            return 0;
    }

    // Place remaining agents in expanding circles around the destination
    // Check cells at Manhattan distance 1, 2, 3, ... until all agents are placed
    for (int radius = 1; radius <= 20 && placed_count < static_cast<int>(agent_indices.size()); ++radius) {
        // For each radius, check cells in a square ring around the destination
        for (int dy = -radius; dy <= radius; ++dy) {
            for (int dx = -radius; dx <= radius; ++dx) {
                // Only check cells at this radius (on the ring, not inside)
                if (std::abs(dy) != radius && std::abs(dx) != radius)
                    continue;

                int candidate_col = dest_col + dx;
                int candidate_row = dest_row + dy;

                // Check if this cell is valid
                if (isValidTeleportDestination(bm, candidate_col, candidate_row)) {
                    // Try to place the next agent
                    int agent_idx = agent_indices[placed_count];
                    if (teleportAgent(bm, agent_idx, candidate_col, candidate_row))
                        placed_count++;

                    // Stop if all agents are placed
                    if (placed_count >= static_cast<int>(agent_indices.size()))
                        return placed_count;
                }
            }
        }
    }

    return placed_count;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Terrain
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::checkSlippingTerrain(BattleMap& bm, int agent_idx, Cell oldOrigin, Cell newOrigin,
                                        const std::vector<Cell>& pathCells) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size()))
        return;

    // Check all terrain effects to see if any are slipping terrain
    for (const auto& terrain : bm.activeTerrainEffects()) {
        if (terrain.difficulty != TerrainDifficulty::Slipping)
            continue;

        // Check if the agent moved into a cell with this slipping terrain (along the route taken)
        bool on_slipping_terrain = false;
        for (const auto& cell : pathCells) {
            int cell_idx = cell.row * bm.gridCols() + cell.col;
            if (std::find(terrain.cell_indices.begin(), terrain.cell_indices.end(), cell_idx) != terrain.cell_indices.end()) {
                on_slipping_terrain = true;
                break;
            }
        }

        if (!on_slipping_terrain)
            continue;

        // Agent is on slipping terrain; add distance moved to slip counter
        int distance_moved = std::max({
            std::abs(newOrigin.col - oldOrigin.col),
            std::abs(newOrigin.row - oldOrigin.row)
        }) * 5;  // Each cell is 5 feet

        const int slip_counter = mv_.addSlipDistance(agent_idx, distance_moved);

        // Check if they've moved enough feet to trigger a save
        if (slip_counter >= terrain.slip_distance_feet) {
            // Roll DEX save
            Agent::Stats target_stats = bm.getAgentStats(agent_idx);
            RecRollScope rec_sl(*ctx_.rec_, "save", agent_idx, -1, terrain.name);   // Step 5d
            rec_sl.ability("DEX");
            int save_d20 = roll(20);
            int save_mod = (target_stats.dex - 10) / 2;
            if (target_stats.dex < 10 && (target_stats.dex - 10) % 2 != 0) --save_mod;  // floor for odd negative scores
            if (target_stats.save_prof_dex) save_mod += target_stats.prof_bonus;        // DEX save proficiency
            int total_save = save_d20 + save_mod;
    rec_sl.modifier("DEX save", save_mod);
    rec_sl.d20(total_save, terrain.slip_save_dc, total_save >= terrain.slip_save_dc ? "success" : "fail", false, save_d20 == 1);

            log_("{} attempts DEX save ({}) vs DC {} - d20={}, mod={}, total={}",
                 agents[static_cast<std::size_t>(agent_idx)].agent->name(),
                 terrain.name,
                 terrain.slip_save_dc,
                 save_d20, save_mod, total_save);

            if (total_save < terrain.slip_save_dc) {
                // Save failed — apply prone condition and skip turn
                log_("{} slipped on {} and fell prone", agents[static_cast<std::size_t>(agent_idx)].agent->name(), terrain.name);
                applyProne(bm, agent_idx);   // nobody's doing: source -1
                agents[static_cast<std::size_t>(agent_idx)].agent->setSlippedThisTurn(true);
            } else {
                // Save succeeded — stay upright
                log_("{} maintained footing on {}", agents[static_cast<std::size_t>(agent_idx)].agent->name(), terrain.name);
            }

            // Reset slip counter after save check
            mv_.resetSlipDistance(agent_idx);
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Stand up
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::standup(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    // Check if agent is prone
    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!cond.prone) {
        log_("Agent is not prone");
        return;
    }

    // Cost to stand up: half of walk speed. Athlete (general feat) lets you stand from Prone using
    // only 5 feet of movement. (Athlete's Climb Speed = Speed and the running-jump clauses are not
    // mechanically modelled — no climb-budget / jump system; see known_limitations.md.)
    int walk_speed = agents[idx].agent->getStats().speed_walk;
    int standup_cost = agents[idx].agent->getStats().hasFeat("Athlete") ? 5 : walk_speed / 2;

    // Check if agent has enough movement
    int remaining = mv_.getWalkRemaining(idx);
    if (remaining < standup_cost) {
        log_("Agent lacks sufficient movement to stand up (needs {}, has {})", standup_cost, remaining);
        return;
    }

    // Deduct cost and remove prone condition
    spendWalk(idx, standup_cost);
    endProne(bm, idx);   // records condition_off

    log_("{} stands up, spending {} feet of movement", agentName(bm, idx), standup_cost);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Reaction system — Opportunity Attacks via flow checkpoints
//  The OA rule used to live in main.py; it now lives
//  here. detectProvokes finds per-creature / per-step leavers along the path;
//  beginMove/submitDecision (GUI) and resolveMove (auto/RL), which drive the checkpoints, live in
//  combat_reactions.cpp (COMBAT_REFACTOR_PLAN.md R4h).
// ─────────────────────────────────────────────────────────────────────────────

std::vector<ProvokeEvent>
CombatEngine::detectProvokes(const BattleMap& bm, int mover_idx,
                             Cell origin, Cell dest, MovementType type) const
{
    std::vector<ProvokeEvent> events;
    const auto& agents = bm.placedAgents();
    if (mover_idx < 0 || mover_idx >= static_cast<int>(agents.size())) return events;

    // Disengage normally suppresses all opportunity attacks for this move — EXCEPT against a
    // Sentinel-ready threatener: the Sentinel feat (clause 2) makes a
    // creature provoke an OA from you even if it Disengages. So Disengage is checked per-reactor below.
    const bool disengaging = bm.getAgentConditions(mover_idx).disengaging;

    const int moverSize = agents[static_cast<std::size_t>(mover_idx)].agent->getSize();
    // The route the move will take (plan D3): the walk route moveAgent will follow, computed now
    // because the move hasn't happened yet; the straight line for flight or if no route is found.
    std::vector<Cell> path;
    if (type != MovementType::Fly && origin == agents[static_cast<std::size_t>(mover_idx)].origin)
        path = bm.walkRoute(mover_idx, dest, type);
    if (path.empty()) path = getCellsAlongPath(origin, dest);

    for (int r = 0; r < static_cast<int>(agents.size()); ++r) {
        if (r == mover_idx) continue;
        if (areAllies(bm, mover_idx, r)) continue;  // teammates don't provoke OAs from each other
        const PlacedAgent& ra = agents[static_cast<std::size_t>(r)];
        if (ra.on_deck) continue;                    // a reserve held On Deck makes no opportunity attacks
        if (rules::untouchableApart(bm, mover_idx, r)) continue; // Untouchable: out of reach
        if (ra.agent->getConditions().incapacitated) continue;
        if (ra.agent->getStats().hp_cur <= 0) continue;
        if (!canTakeReaction(bm.getAgentConditions(r))) continue;
        if (!canAgentMove(bm, r)) continue;  // Speed 0 cannot make an OA

        // Reach, in cells: the reactor's longest melee weapon (5 ft at least, an unarmed strike), as
        // isThreatened has it (GF6, D8). Polearm Master's Reactive Strike uses the longest qualifying
        // weapon (rules::poleStrikeWeapon); 0 = no Reactive Strike.
        int reach_ft = 5, strike_ft = 0;
        const bool polearm_master = ra.agent->getStats().hasFeat("Polearm Master");
        for (const Weapon& w : bm.getAgentWeapons(r)) {
            if (w.name.empty() || w.type != WeaponType::Melee) continue;
            reach_ft = std::max(reach_ft, w.reach_ft);
            if (polearm_master && rules::poleStrikeWeapon(w)) strike_ft = std::max(strike_ft, std::max(5, w.reach_ft));
        }
        const int reach  = reach_ft / 5;
        const int strike = strike_ft / 5;
        // Disengage suppresses the OA for an ordinary threatener, but a Sentinel-feated one still provokes.
        // It never stops Reactive Strike, which isn't an Opportunity Attack.
        // Open Hand Technique's Addle bars the reactor's Opportunity Attacks (not Reactive Strike).
        const bool oa_allowed = (!disengaging || ra.agent->getStats().has_sentinel) &&
                                !bm.getAgentConditions(r).addled;
        if (!oa_allowed && strike == 0) continue;

        const int rSize = ra.agent->getSize();
        // A reactor only threatens a cell it can both reach AND has an unobstructed line of effect to:
        // a wall between the reactor and the mover blocks the opportunity attack even when the two are
        // geometrically adjacent (e.g. on either side of a walled-off corner).
        //   • hasLineOfSight catches walls that fully separate larger footprints.
        //   • meleeReachClear adds the 5-ft corner rule hasLineOfSight cannot express: two diagonally
        //     adjacent creatures whose two shared orthogonal cells are BOTH walls (a sealed corner)
        //     cannot reach each other, so no OA fires. (hasLineOfSight can't see this because a pure
        //     distance-1 diagonal's corner is flanked by the two endpoint cells, which it always
        //     excludes — making its wall test a no-op at 5-ft reach.)
        auto isWallCell = [&](int wc, int wr) -> bool {
            if (wc < 0 || wr < 0 || wc >= bm.gridCols() || wr >= bm.gridRows()) return true;  // off-map = solid
            return bm.disallowedCells().contains(Cell{wc, wr}) ||
                   bm.getTerrainType(Cell{wc, wr}) == TerrainType::Wall;
        };
        const auto threatens = [&](Cell moverCell, int reach_cells) {
            const int dist = footprintDistance(ra.origin, rSize, moverCell, moverSize);
            if (dist > reach_cells) return false;
            if (!bm.hasLineOfSight(ra.origin, rSize, moverCell, moverSize)) return false;
            if (dist > 1) return true;   // beyond 5 ft only a reach weapon gets there; line of sight decides
            // Some cell of the reactor must be adjacent to some cell of the mover by an OPEN step —
            // orthogonal steps are always open; a diagonal step is blocked only when BOTH shared
            // orthogonal cells are walls. A footprint cell is never a wall, so it reads as open.
            for (int rc = ra.origin.col; rc < ra.origin.col + rSize; ++rc)
            for (int rr = ra.origin.row; rr < ra.origin.row + rSize; ++rr)
            for (int mc = moverCell.col; mc < moverCell.col + moverSize; ++mc)
            for (int mr = moverCell.row; mr < moverCell.row + moverSize; ++mr) {
                const int dc = std::abs(rc - mc), dr = std::abs(rr - mr);
                if (dc > 1 || dr > 1) continue;             // this cell-pair isn't adjacent
                if (dc == 0 && dr == 0) return true;        // overlapping (defensive) → reachable
                if (dc == 0 || dr == 0) return true;        // orthogonally adjacent → always reachable
                // Diagonal: open unless BOTH shared orthogonal cells — (rc,mr) and (mc,rr) — are walls.
                if (!isWallCell(rc, mr) || !isWallCell(mc, rr)) return true;
            }
            return false;                                    // every adjacency is a sealed corner
        };
        if (oa_allowed) {
            bool wasIn = threatens(path.front(), reach);
            for (std::size_t i = 1; i < path.size(); ++i) {
                const bool nowIn = threatens(path[i], reach);
                if (wasIn && !nowIn) {                   // left this reactor's reach on this step
                    events.push_back(ProvokeEvent{r, path[i - 1], static_cast<int>(i - 1)});
                    break;                                // one OA per reactor per move
                }
                wasIn = nowIn;
            }
        }
        // Polearm Master, Reactive Strike: the mover enters the qualifying weapon's reach. The strike
        // lands on the first cell inside it. Both events may be listed; the reaction is spent by the
        // first, so advanceMove skips the other.
        if (strike > 0) {
            bool wasIn = threatens(path.front(), strike);
            for (std::size_t i = 1; i < path.size(); ++i) {
                const bool nowIn = threatens(path[i], strike);
                if (!wasIn && nowIn) {
                    events.push_back(ProvokeEvent{r, path[i], static_cast<int>(i), true});
                    break;
                }
                wasIn = nowIn;
            }
        }
    }
    std::sort(events.begin(), events.end(),
              [](const ProvokeEvent& a, const ProvokeEvent& b){ return a.step < b.step; });
    return events;
}

ReactionCtx
CombatEngine::buildReactionCheckpoint(const BattleMap& bm, ReactionWindow window,
                                      int reactor_idx, int source_idx, Cell source_cell) const
{
    ReactionCtx ctx;
    ctx.window      = window;
    ctx.reactor_idx = reactor_idx;
    ctx.source_idx  = source_idx;
    ctx.source_cell = source_cell;

    const auto& agents = bm.placedAgents();
    if (reactor_idx >= 0 && reactor_idx < static_cast<int>(agents.size())) {
        const std::vector<Weapon> weapons = bm.getAgentWeapons(reactor_idx);
        const bool strike = (window == ReactionWindow::EnteredReach);   // Polearm Master Reactive Strike
        const bool have_src = source_idx >= 0 && source_idx < static_cast<int>(agents.size());
        const PlacedAgent& ra = agents[static_cast<std::size_t>(reactor_idx)];
        for (int wi = 0; wi < static_cast<int>(weapons.size()); ++wi) {
            const Weapon& w = weapons[static_cast<std::size_t>(wi)];
            if (w.name.empty() || w.type != WeaponType::Melee) continue;   // OA is a melee strike
            if (strike && !rules::poleStrikeWeapon(w)) continue;           // Reactive Strike: the polearm only
            // Only a weapon that reaches the mover where it stands (a Longsword gets no 10-ft OA).
            if (have_src && !canAttack(w, bm, ra.origin, ra.agent->getSize(), source_cell,
                                       agents[static_cast<std::size_t>(source_idx)].agent->getSize()))
                continue;
            ctx.options.push_back(ReactionOption{ReactionOption::Weapon, wi, "[Weapon] " + w.name, ""});
        }
        // War Caster, Reactive Spell (2024): instead of the weapon, cast a spell with a casting time of
        // one Action that targets only the mover, paid for as usual. Without the feat, weapons only.
        if (!strike && bm.getAgentStats(reactor_idx).hasFeat("War Caster")) {
            const std::vector<Spell> spells = bm.getAgentSpells(reactor_idx);
            for (const int si : reactionCastableSpells(bm, reactor_idx)) {
                const Spell& sp = spells[static_cast<std::size_t>(si)];
                if (sp.geometry != Spell::Single || sp.casting_time != Spell::Action) continue;
                ctx.options.push_back(ReactionOption{ReactionOption::Spell, si, "[Spell] " + sp.name, ""});
            }
        }
    }
    ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});  // always offer Skip
    return ctx;
}

} // namespace rpg
