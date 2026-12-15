// ─────────────────────────────────────────────────────────────────────────────
//  combat_npc_riders.cpp  –  automated turns spend their class riders
//                            (NPC_LEARNING_PLAN.md Step 5c, C1, C3–C5, C7, C13, C14)
// ─────────────────────────────────────────────────────────────────────────────
//
//  The on-hit and around-the-swing riders the GUI offers as buttons, spent by a fixed rule for
//  every automated creature that has the feature, NPC or PC (C1). The weapon executor
//  (runWeaponTurn) calls in at three points:
//    · npcBeforeSwing, just before each Attack-action swing: Reckless Attack, and from level 9 the
//      Brutal Strike declaration that gives up its Advantage (C3);
//    · npcAfterSwing, after each swing resolves and before the next: Brutal Strike (C3), a Battle
//      Master maneuver (C4), Psionic Strike, Divine Smite (C7) and Inspiring Smite after it;
//    · npcTryActionSurge, when the Attack action runs out: a Fighter's Action Surge (C5).
//  and for Monks (5c.2), the turn's other steps:
//    · npcTryElementalBurst, first thing on a fresh turn: Warrior of the Elements' Burst as the Action
//      when two or more enemies fit in it;
//    · npcTryShadowStep, once the target is picked: Warrior of Shadow teleports beside it;
//    · npcMonkBonusAction, after the Attack action: Flurry of Blows (Open Hand Technique, Mercy's
//      Hand of Healing in place of a strike), else a standalone Hand of Healing, else Martial Arts.
//  npcAfterSwing also spends Stunning Strike and Hand of Harm.
//
//  Each reads the flags the attack's resolution left on the attacker (`*_available`), so it only
//  ever spends what the engine offered for that swing, then clears whatever it passed over: an
//  offer is for the swing that made it, never for a later one at a different target.
//
//  Random choices (Brutal Strike's effect, the maneuver) roll the engine's own dice, so a seeded
//  fight replays exactly.
// ─────────────────────────────────────────────────────────────────────────────

#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <limits>
#include <string>
#include <vector>

namespace rpg {

namespace {

int resourceLeftR(const Agent::Stats& s, const char* name)
{
    const Resource* r = s.getResource(name);
    return r ? r->current : 0;
}

bool aliveInPlay(const BattleMap& bm, int i)
{
    const auto& agents = bm.placedAgents();
    if (i < 0 || i >= static_cast<int>(agents.size())) return false;
    const PlacedAgent& p = agents[static_cast<std::size_t>(i)];
    return !p.removed_from_play && !p.on_deck && bm.getAgentStats(i).hp_cur > 0;
}

bool isMonk(const Agent::Stats& s, MonkSubclass sub = MonkSubclassNone)
{
    return s.hasClass(CharacterClass::Monk) && (sub == MonkSubclassNone || s.monk_subclass == sub);
}

// Is `cell` free for a creature of footprint `size` (ignoring `self`)? Living, in-play creatures only.
bool footprintFree(const BattleMap& bm, int self, Cell cell, int size)
{
    const auto& agents = bm.placedAgents();
    for (int j = 0; j < static_cast<int>(agents.size()); ++j) {
        if (j == self || !aliveInPlay(bm, j)) continue;
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        const int js = p.agent->getSize();
        if (cell.col < p.origin.col + js && p.origin.col < cell.col + size &&
            cell.row < p.origin.row + js && p.origin.row < cell.row + size) return false;
    }
    return true;
}

}   // namespace

// ── Action Surge (C13: the engine owns it now; the GUI button calls this) ────
bool CombatEngine::useActionSurge(BattleMap& bm, int idx) noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (idx < 0 || idx >= n) return false;
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Fighter) || resourceLeftR(s, "Action Surge") <= 0) return false;
    if (!spendResource(bm, idx, "Action Surge", 1)) return false;
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.action_used                   = false;   // one more Action this turn
    c.action_surge_used_this_combat = true;
    bm.setAgentConditions(idx, c);
    log_("{}: Action Surge! One more Action this turn.", agentName(bm, idx));
    return true;
}

// ── Before a swing: Reckless Attack (C3) ─────────────────────────────────────
void CombatEngine::npcBeforeSwing(BattleMap& bm, int idx, int weapon_idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Barbarian) || s.classLevel(CharacterClass::Barbarian) < 2) return;
    Agent::Conditions c = bm.getAgentConditions(idx);
    const auto weapons = bm.getAgentWeapons(idx);
    if (weapon_idx < 0 || weapon_idx >= static_cast<int>(weapons.size())) return;
    const Weapon& w = weapons[static_cast<std::size_t>(weapon_idx)];
    if (w.type != WeaponType::Melee && !w.thrown) return;   // Reckless needs a Strength attack
    if (!c.reckless_attack) {
        c.reckless_attack = true;
        log_("{} attacks recklessly (Advantage on Strength attacks; attacks against them have Advantage)",
             agentName(bm, idx));
    }
    // C3 (amended 2026-12-15): from level 9, Brutal Strike on the first Reckless attack of the turn,
    // giving up its Advantage (the engine spends the declaration on that roll; a roll with
    // Disadvantage keeps it for the next swing).
    if (s.classLevel(CharacterClass::Barbarian) >= 9 && !c.brutal_strike_used_this_turn)
        c.brutal_strike_declared = true;
    bm.setAgentConditions(idx, c);
}

// ── After a swing: the on-hit / on-miss riders ───────────────────────────────
void CombatEngine::npcAfterSwing(BattleMap& bm, int idx)
{
    const Attack action = rx_.attack().action;
    if (action.attacker_idx != idx) return;          // the last attack wasn't this creature's
    const int t = action.target_idx;
    AttackResult r = last_attack_result_;
    const Agent::Conditions c0 = bm.getAgentConditions(idx);
    const bool targetUp = aliveInPlay(bm, t);
    const bool turnState = npc_.turnActiveFor(idx);

    // C4: Battle Master, one maneuver a turn while dice last. A miss offers Precision Attack, taken
    // when the die can still close the gap; a hit offers the on-hit set, one picked at random among
    // those that do something to this target.
    const bool maneuverDone = turnState && npc_.turn().maneuver_used;
    const Agent::Stats s0 = bm.getAgentStats(idx);
    const bool diceLeft = resourceLeftR(s0, "Superiority Dice") > 0;
    if (c0.maneuver_precision_available && !maneuverDone && diceLeft && !r.hit && !r.fumble &&
        r.target_ac - r.total_roll <= s0.superiority_die_size) {
        applyPrecisionAttackEffect(bm, action, r);
        last_attack_result_ = r;
        if (turnState) npc_.turn().maneuver_used = true;
    }
    if (c0.maneuver_available && !maneuverDone && diceLeft && targetUp) {
        const Agent::Conditions tc = bm.getAgentConditions(t);
        const auto tw = bm.getAgentWeapons(t);
        const bool armed = std::any_of(tw.begin(), tw.end(), [](const Weapon& w) {
            return !w.name.empty() && !w.is_shield; });
        std::vector<int> opts;
        if (!tc.prone)                  opts.push_back(0);   // Trip
        if (!tc.frightened)             opts.push_back(1);   // Menacing
        opts.push_back(2);                                   // Pushing
        if (tc.goaded_by != idx)        opts.push_back(3);   // Goading
        if (tc.distracted_by != idx)    opts.push_back(4);   // Distracting
        if (armed && !tc.disarmed)      opts.push_back(5);   // Disarming
        const int pick = opts[static_cast<std::size_t>(roll(static_cast<int>(opts.size())) - 1)];
        const ManeuverResult mr = applyManeuverEffect(bm, idx, t, pick);
        if (mr.valid && turnState) npc_.turn().maneuver_used = true;
    }

    // C3: Brutal Strike's damage and effect on the declared roll's hit, effects at random among those known
    // (L9 Forceful / Hamstring, L13 adds Staggering / Sundering, L17 two different ones).
    if (bm.getAgentConditions(idx).brutal_strike_available && aliveInPlay(bm, t)) {
        const int lvl = s0.classLevel(CharacterClass::Barbarian);
        std::vector<int> known = {0, 1};
        if (lvl >= 13) { known.push_back(2); known.push_back(3); }
        std::vector<int> effects;
        const int want = lvl >= 17 ? 2 : 1;
        for (int k = 0; k < want && !known.empty(); ++k) {
            const auto at = static_cast<std::size_t>(roll(static_cast<int>(known.size())) - 1);
            effects.push_back(known[at]);
            known.erase(known.begin() + static_cast<std::ptrdiff_t>(at));
        }
        applyBrutalStrikeEffect(bm, idx, t, effects, r);
        last_attack_result_ = r;
    }

    // Psionic Strike: every hit that offers it, while Psionic Energy lasts (once a turn).
    if (bm.getAgentConditions(idx).psionic_strike_available && aliveInPlay(bm, t)) {
        applyPsionicStrikeEffect(bm, idx, t, r);
        last_attack_result_ = r;
    }

    // 5c.2 Stunning Strike: the first hit each turn while Focus lasts, for the subclasses whose script
    // uses it (Open Hand, Shadow) and a Monk with none; Mercy and Elements keep their Focus for Hand of
    // Harm and Flurry / Elemental Burst. Not on a creature already Stunned or immune to it.
    if (bm.getAgentConditions(idx).stunning_strike_available && aliveInPlay(bm, t) &&
        (s0.monk_subclass == MonkSubclassNone || s0.monk_subclass == WarriorOfTheOpenHandPath ||
         s0.monk_subclass == WarriorOfShadowPath) &&
        !bm.getAgentConditions(t).stunned && !conditionImmune(bm, t, "Stunned"))
        (void)applyStunningStrike(bm, idx, t);

    // 5c.2 Hand of Harm (Mercy): on a hit while it is offered (once a turn below L11, for a Focus Point).
    if (bm.getAgentConditions(idx).hand_of_harm_available && aliveInPlay(bm, t)) {
        applyHandOfHarmEffect(bm, idx, t, r);
        last_attack_result_ = r;
    }

    // C7: Divine Smite on the first hit while the bonus action is free. The lowest slot, the highest
    // on a critical hit. Glory's Inspiring Smite follows it, to the most-wounded ally within 30 ft.
    if (bm.getAgentConditions(idx).divine_smite_available && aliveInPlay(bm, t) && hasBonusAction(bm, idx)) {
        const Agent::Stats s = bm.getAgentStats(idx);
        int slot = 0;
        if (r.critical && !r.crit_canceled) {
            for (int l = 9; l >= 1 && slot == 0; --l)
                if (s.spell_slots_remaining[static_cast<std::size_t>(l - 1)] > 0) slot = l;
        } else {
            for (int l = 1; l <= 9 && slot == 0; ++l)
                if (s.spell_slots_remaining[static_cast<std::size_t>(l - 1)] > 0) slot = l;
        }
        if (slot > 0 && applyDivineSmiteEffect(bm, idx, t, slot, r) >= 0) {
            last_attack_result_ = r;
            const auto& agents = bm.placedAgents();
            const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
            int best = -1, bestMissing = -1;
            for (int j = 0; j < static_cast<int>(agents.size()); ++j) {
                if (j != idx && !areAllies(bm, idx, j)) continue;
                if (!aliveInPlay(bm, j)) continue;
                const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
                if (footprintDistance(me.origin, me.agent->getSize(), p.origin, p.agent->getSize()) * 5 > 30)
                    continue;
                const Agent::Stats js = bm.getAgentStats(j);
                const int missing = js.hp_max - js.hp_cur;
                if (missing > bestMissing) { best = j; bestMissing = missing; }
            }
            if (best >= 0 && s.paladin_oath == OathOfGloryPath)
                (void)activateInspiringSmite(bm, idx, best);
        }
    }

    // Whatever this swing offered and the rules above passed over lapses with it.
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.maneuver_available           = false;
    c.maneuver_precision_available = false;
    c.brutal_strike_available      = false;
    c.psionic_strike_available     = false;
    c.divine_smite_available       = false;
    c.stunning_strike_available    = false;
    c.hand_of_harm_available       = false;
    c.open_hand_rider_available    = false;
    c.quivering_palm_available     = false;
    c.elemental_attunement_move_available = false;
    bm.setAgentConditions(idx, c);
}

// ── When the Attack action runs out: Action Surge (C5) ───────────────────────
// Once a combat, on the first turn the Fighter has made an Attack action, while a use remains.
bool CombatEngine::npcTryActionSurge(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Fighter)) return false;
    if (bm.getAgentConditions(idx).action_surge_used_this_combat) return false;
    return useActionSurge(bm, idx);
}

// ── Monk (5c.2) ──────────────────────────────────────────────────────────────

// Can Monk `idx` reach `t` with an Unarmed Strike from where it stands (weapon slot 0, plus Elemental
// Attunement's +10 ft)? Line of sight and magical darkness gate it as they gate the swing itself.
bool CombatEngine::npcMonkCanStrike(const BattleMap& bm, int idx, int t) const
{
    if (!npcAttackable(bm, idx, t)) return false;
    const auto weapons = bm.getAgentWeapons(idx);
    if (weapons.empty()) return false;
    int reach_ft = std::max(5, weapons.front().reach_ft);
    if (bm.getAgentConditions(idx).elemental_attunement_active) reach_ft += 10;
    const auto& agents = bm.placedAgents();
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const PlacedAgent& tp = agents[static_cast<std::size_t>(t)];
    const int d = footprintDistance(me.origin, me.agent->getSize(), tp.origin, tp.agent->getSize());
    if (d < 1 || d > reach_ft / 5) return false;
    if (!bm.hasLineOfSight(me.origin, me.agent->getSize(), tp.origin, tp.agent->getSize())) return false;
    return !darknessConceals(bm, idx, me.origin, t);
}

// Warrior of the Elements, Elemental Burst (Turn script: "when two or more enemies fit in its area"):
// the Action and 2 Focus Points, aimed at the enemy cell within 120 ft whose 20-ft Sphere holds the
// most enemies (ties: the nearer aim). The element is the one the creatures caught resist least.
// The engine's burst spares the caster's allies, so no ally test is needed (C16). True if cast.
bool CombatEngine::npcTryElementalBurst(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!isMonk(s, WarriorOfFourElementsPath) || s.classLevel(CharacterClass::Monk) < 6) return false;
    if (resourceLeftR(s, "Focus Points") < 2 || bm.getAgentConditions(idx).action_used) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];

    int bestCount = 1, bestDist = 0;    // two or more enemies, or no burst
    Cell aim{};
    std::vector<int> bestHit;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, idx, j)) continue;
        const Cell c = agents[static_cast<std::size_t>(j)].origin;
        const int dist = footprintDistance(me.origin, me.agent->getSize(), c, 1);
        if (dist * 5 > 120) continue;
        const std::vector<Cell> cells =
            bm.pruneBlockedCells(AreaOrigin{c, 1}, sphereCellsAround(c.col, c.row, 20));
        std::vector<int> hit;
        for (int k = 0; k < n; ++k) {
            if (!npcAttackable(bm, idx, k)) continue;
            if (std::find(cells.begin(), cells.end(), agents[static_cast<std::size_t>(k)].origin) != cells.end())
                hit.push_back(k);
        }
        const int cnt = static_cast<int>(hit.size());
        if (cnt > bestCount || (cnt == bestCount && cnt > 1 && dist < bestDist)) {
            bestCount = cnt; bestDist = dist; aim = c; bestHit = hit;
        }
    }
    if (bestHit.size() < 2) return false;

    int element = Thunder;
    float bestMult = -1.0f;
    for (int e : {Thunder, Fire, Cold, Lightning, Acid}) {
        float sum = 0.0f;
        for (int k : bestHit) sum += bm.getAgentStats(k).magic_damage_multipliers[static_cast<std::size_t>(e)];
        if (sum > bestMult) { bestMult = sum; element = e; }
    }
    if (!elementalBurst(bm, idx, aim.col, aim.row, element)) return false;
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.action_used = true;
    bm.setAgentConditions(idx, c);
    recordNpcAnnounce(idx, -1, std::format("{} unleashes an Elemental Burst!", agentName(bm, idx)));
    return true;
}

// Warrior of Shadow, Shadow Step (Turn script: "Shadow Step to an enemy (advantage on the next melee
// attack)"): with the Bonus Action, teleport to the nearest free cell within the engine's 30 ft from
// which `weapon_idx` reaches target_idx, even when already beside it, for the Advantage. The engine
// enforces the light gate (dim light or darkness below L11). True if the Monk teleported.
bool CombatEngine::npcTryShadowStep(BattleMap& bm, int idx, int target_idx, int weapon_idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!isMonk(s, WarriorOfShadowPath) || s.classLevel(CharacterClass::Monk) < 6) return false;
    if (!hasBonusAction(bm, idx) || !npcAttackable(bm, idx, target_idx)) return false;
    const auto weapons = bm.getAgentWeapons(idx);
    if (weapon_idx < 0 || weapon_idx >= static_cast<int>(weapons.size())) return false;
    const Weapon& w = weapons[static_cast<std::size_t>(weapon_idx)];
    if (w.type != WeaponType::Melee) return false;
    int reach_ft = std::max(5, w.reach_ft);
    if (w.name == "MonkUnarmed" && bm.getAgentConditions(idx).elemental_attunement_active) reach_ft += 10;

    const auto& agents = bm.placedAgents();
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
    const int ms = me.agent->getSize(), ts = tp.agent->getSize();
    constexpr int kRangeCells = 30 / 5;
    bool found = false;
    Cell best{};
    int bestSteps = std::numeric_limits<int>::max();
    for (int dc = -kRangeCells; dc <= kRangeCells; ++dc)
    for (int dr = -kRangeCells; dr <= kRangeCells; ++dr) {
        if (dc == 0 && dr == 0) continue;
        const Cell c{me.origin.col + dc, me.origin.row + dr};
        const int steps = std::max(std::abs(dc), std::abs(dr));
        if (steps >= bestSteps) continue;
        if (!isValidTeleportDestination(bm, c.col, c.row) || !footprintFree(bm, idx, c, ms)) continue;
        const int d = footprintDistance(c, ms, tp.origin, ts);
        if (d < 1 || d > reach_ft / 5) continue;
        if (!bm.hasLineOfSight(me.origin, ms, c, ms)) continue;          // a space it can see
        if (!bm.hasLineOfSight(c, ms, tp.origin, ts)) continue;
        if (darknessConceals(bm, idx, c, target_idx)) continue;
        best = c; bestSteps = steps; found = true;
    }
    if (!found || !shadowStepTeleport(bm, idx, best.col, best.row)) return false;
    (void)spendBonusAction(bm, idx);
    return true;
}

// The Monk's Bonus Action after its Attack action (or its Elemental Burst), in the order of the Turn
// scripts: Flurry of Blows on `target_idx` (else the weakest enemy in reach) while Focus lasts, an Open
// Hand Monk Toppling (Pushing a Prone target), a Mercy Monk replacing a strike with Hand of Healing on
// the most-wounded creature in reach below half HP; a Mercy Monk with no enemy in reach heals with a
// standalone Hand of Healing; otherwise one Martial Arts strike when the Attack action swung.
void CombatEngine::npcMonkBonusAction(BattleMap& bm, int idx, int target_idx, bool attacked)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!isMonk(s) || !hasBonusAction(bm, idx) || !aliveInPlay(bm, idx)) return;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());

    int tgt = npcMonkCanStrike(bm, idx, target_idx) ? target_idx : -1;
    for (int j = 0; j < n && tgt < 0; ++j) {
        if (!npcMonkCanStrike(bm, idx, j)) continue;
        int pick = j;
        for (int k = j + 1; k < n; ++k)
            if (npcMonkCanStrike(bm, idx, k) && bm.getAgentStats(k).hp_cur < bm.getAgentStats(pick).hp_cur)
                pick = k;
        tgt = pick;
    }

    // Mercy: the most-wounded creature on the Monk's side (itself included) within touch, below half HP.
    int heal = -1;
    if (s.monk_subclass == WarriorOfMercyPath && s.classLevel(CharacterClass::Monk) >= 3) {
        const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
        float worst = 0.5f;
        for (int j = 0; j < n; ++j) {
            if (j != idx && !areAllies(bm, idx, j)) continue;
            if (!aliveInPlay(bm, j)) continue;
            const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
            if (j != idx && footprintDistance(me.origin, me.agent->getSize(), p.origin, p.agent->getSize()) > 1)
                continue;
            const Agent::Stats js = bm.getAgentStats(j);
            if (js.hp_max <= 0) continue;
            const float frac = static_cast<float>(js.hp_cur) / static_cast<float>(js.hp_max);
            if (frac < worst) { worst = frac; heal = j; }
        }
    }

    if (tgt >= 0 && resourceLeftR(s, "Focus Points") > 0) {
        const int rider = s.monk_subclass == WarriorOfTheOpenHandPath ? OpenHandToppleElsePush : -1;
        log_("{}: Flurry of Blows on {}", agentName(bm, idx), agentName(bm, tgt));
        recordNpcAnnounce(idx, tgt, std::format("{} unleashes a Flurry of Blows on {}!",
                                                agentName(bm, idx), agentName(bm, tgt)));
        renderAttack(idx, tgt);
        const FlurryResult fr = executeFlurryOfBlows(bm, idx, tgt, rider, heal);
        // A Flurry hit can still carry the turn's Stunning Strike when the Attack action landed none.
        if (fr.valid && bm.getAgentConditions(idx).stunning_strike_available && aliveInPlay(bm, tgt) &&
            s.monk_subclass != WarriorOfMercyPath && s.monk_subclass != WarriorOfFourElementsPath &&
            !bm.getAgentConditions(tgt).stunned && !conditionImmune(bm, tgt, "Stunned"))
            (void)applyStunningStrike(bm, idx, tgt);
        Agent::Conditions c = bm.getAgentConditions(idx);
        c.stunning_strike_available = false;
        c.quivering_palm_available  = false;
        c.elemental_attunement_move_available = false;
        bm.setAgentConditions(idx, c);
        if (fr.valid) return;
    }
    if (heal >= 0 && tgt < 0) {
        if (handOfHealing(bm, idx, heal).valid) return;
    }
    if (tgt >= 0 && attacked) {
        // Martial Arts: one Unarmed Strike as a Bonus Action after the Attack action.
        (void)spendBonusAction(bm, idx);
        Attack a(idx, tgt, 0);
        a.attack_slot = "bonus";
        log_("{}: Martial Arts — a bonus Unarmed Strike against {}", agentName(bm, idx), agentName(bm, tgt));
        renderAttack(idx, tgt);
        AttackResult r = executeAction(bm, a);
        // Its riders, as npcAfterSwing spends them for an Attack-action swing.
        if (r.hit && aliveInPlay(bm, tgt) && bm.getAgentConditions(idx).stunning_strike_available &&
            s.monk_subclass != WarriorOfMercyPath && s.monk_subclass != WarriorOfFourElementsPath &&
            !bm.getAgentConditions(tgt).stunned && !conditionImmune(bm, tgt, "Stunned"))
            (void)applyStunningStrike(bm, idx, tgt);
        if (r.hit && aliveInPlay(bm, tgt) && bm.getAgentConditions(idx).hand_of_harm_available)
            applyHandOfHarmEffect(bm, idx, tgt, r);
        Agent::Conditions c = bm.getAgentConditions(idx);
        c.stunning_strike_available = false;
        c.hand_of_harm_available    = false;
        c.open_hand_rider_available = false;
        c.quivering_palm_available  = false;
        c.elemental_attunement_move_available = false;
        bm.setAgentConditions(idx, c);
    }
}

}   // namespace rpg
