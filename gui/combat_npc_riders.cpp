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

#include <algorithm>
#include <format>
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

}   // namespace rpg
