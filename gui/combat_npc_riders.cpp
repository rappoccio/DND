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
//  and (5c.3) around the turn:
//    · npcTurnStartFeatures, on a fresh turn before the decision: Steps of the Fey, Moon Wild Shape,
//      Invoke Duplicity, Mantle of Inspiration (Bonus Actions), then a Call Lightning bolt (5c.5),
//      Preserve Life or Bastion of Law, which take the Action and end the turn;
//    · npcSpareBonusAction, when the turn leaves its Bonus Action unspent: Healing Light, War Priest,
//      the second Psychic Blade, Bardic Inspiration, Mantle of Majesty's Command, moving the duplicate;
//    · npcTryWarMagic, on the Attack action's first swing: an Eldritch Knight's cantrip in its place.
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
#include <optional>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <utility>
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

// Can `idx` act at all (not Incapacitated or worse)?
bool canActR(const BattleMap& bm, int idx)
{
    const Agent::Conditions c = bm.getAgentConditions(idx);
    return !(c.incapacitated || c.paralyzed || c.stunned || c.petrified || c.unconscious || c.dead);
}

// On the board and not dead: a downed (0 HP) creature counts, for heals.
bool onBoardR(const BattleMap& bm, int i)
{
    const auto& agents = bm.placedAgents();
    if (i < 0 || i >= static_cast<int>(agents.size())) return false;
    const PlacedAgent& p = agents[static_cast<std::size_t>(i)];
    return !p.removed_from_play && !p.on_deck && !bm.getAgentConditions(i).dead;
}

// Can an illusion be spawned on `cell`? As BattleMap::spawnAgent: no living creature's footprint
// there (a corpse or a tombstone doesn't block; a downed body does).
bool spawnCellFree(const BattleMap& bm, Cell cell)
{
    for (const PlacedAgent& p : bm.placedAgents()) {
        if (p.removed_from_play || p.agent->getConditions().dead) continue;
        const int ps = p.agent->getSize();
        if (cell.col >= p.origin.col && cell.col < p.origin.col + ps &&
            cell.row >= p.origin.row && cell.row < p.origin.row + ps) return false;
    }
    return true;
}

int chaModR(const Agent::Stats& s)
{
    return s.cha >= 10 ? (s.cha - 10) / 2 : -((11 - s.cha) / 2);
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

// ── Haste's extra action (5c.3: the engine owns it; the GUI button calls this) ─
bool CombatEngine::useHasteAction(BattleMap& bm, int idx) noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (idx < 0 || idx >= n) return false;
    Agent::Stats s = bm.getAgentStats(idx);
    if (!s.haste_action_available) return false;
    s.haste_action_available = false;
    bm.setAgentStats(idx, s);
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.action_used = false;
    bm.setAgentConditions(idx, c);
    log_("{}: Haste action (one weapon attack, Dash, Disengage, Hide or Utilize)", agentName(bm, idx));
    return true;
}

// ── War Priest (C13: the engine owns the rule; the GUI button asks canWarPriest) ─
bool CombatEngine::canWarPriest(const BattleMap& bm, int idx) const noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (idx < 0 || idx >= n) return false;
    const Agent::Stats s = bm.getAgentStats(idx);
    return s.hasClass(CharacterClass::Cleric) && s.cleric_subclass == WarDomain &&
           s.classLevel(CharacterClass::Cleric) >= 3 && resourceLeftR(s, "War Priest") > 0 &&
           hasBonusAction(bm, idx);
}

AttackResult CombatEngine::useWarPriest(BattleMap& bm, int idx, int target_idx, int weapon_idx)
{
    if (!canWarPriest(bm, idx)) return AttackResult{};
    Attack a(idx, target_idx, weapon_idx);
    a.attack_slot = "bonus";
    log_("{}: War Priest — a bonus weapon attack against {}", agentName(bm, idx), agentName(bm, target_idx));
    AttackResult r = executeAction(bm, a);
    if (r.valid) {
        (void)spendBonusAction(bm, idx);
        (void)spendResource(bm, idx, "War Priest", 1);
    }
    return r;
}

// ── The rider rules as pure deciders (WIN_PROB_PLAN W3a, T4) ─────────────────
// Each reads the state (and this swing's result) and says what the rule spends; npcBeforeSwing /
// npcAfterSwing below apply the choice, in the order listed. The forecast reads the same deciders.

NpcRecklessChoice CombatEngine::npcDecideReckless(const BattleMap& bm, int idx, int weapon_idx) const
{
    NpcRecklessChoice ch;
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Barbarian) || s.classLevel(CharacterClass::Barbarian) < 2) return ch;
    const auto weapons = bm.getAgentWeapons(idx);
    if (weapon_idx < 0 || weapon_idx >= static_cast<int>(weapons.size())) return ch;
    const Weapon& w = weapons[static_cast<std::size_t>(weapon_idx)];
    if (w.type != WeaponType::Melee && !w.thrown) return ch;   // Reckless needs a Strength attack
    ch.applies = true;
    // C3 (amended 2026-12-15): from level 9, Brutal Strike on the first Reckless attack of the turn,
    // giving up its Advantage (the engine spends the declaration on that roll; a roll with
    // Disadvantage keeps it for the next swing).
    ch.declare_brutal = s.classLevel(CharacterClass::Barbarian) >= 9 &&
                        !bm.getAgentConditions(idx).brutal_strike_used_this_turn;
    return ch;
}

NpcSwingSnapshot CombatEngine::npcSwingSnapshot(const BattleMap& bm, int idx, int t) const
{
    NpcSwingSnapshot sn;
    sn.c0            = bm.getAgentConditions(idx);
    sn.s0            = bm.getAgentStats(idx);
    sn.target_up     = aliveInPlay(bm, t);
    sn.turn_state    = npc_.turnActiveFor(idx);
    sn.maneuver_done = sn.turn_state && npc_.turn().maneuver_used;
    sn.dice_left     = resourceLeftR(sn.s0, "Superiority Dice") > 0;
    return sn;
}

// C4: a miss offers Precision Attack, taken when the die can still close the gap.
bool CombatEngine::npcDecidePrecision(const NpcSwingSnapshot& sn, const AttackResult& r) noexcept
{
    return sn.c0.maneuver_precision_available && !sn.maneuver_done && sn.dice_left && !r.hit && !r.fumble &&
           r.target_ac - r.total_roll <= sn.s0.superiority_die_size;
}

// C4: a hit offers the on-hit set, one picked at random among those that do something to this target.
std::vector<int> CombatEngine::npcManeuverOptions(const BattleMap& bm, int idx, int t,
                                                  const NpcSwingSnapshot& sn) const
{
    std::vector<int> opts;
    if (!(sn.c0.maneuver_available && !sn.maneuver_done && sn.dice_left && sn.target_up)) return opts;
    const Agent::Conditions tc = bm.getAgentConditions(t);
    const auto tw = bm.getAgentWeapons(t);
    const bool armed = std::any_of(tw.begin(), tw.end(), [](const Weapon& w) {
        return !w.name.empty() && !w.is_shield; });
    if (!tc.prone)                  opts.push_back(0);   // Trip
    if (!tc.frightened)             opts.push_back(1);   // Menacing
    if (bm.placedAgents()[static_cast<std::size_t>(t)].agent->getSize() <= 2)
        opts.push_back(2);                               // Pushing (Large or smaller)
    if (tc.goaded_by != idx)        opts.push_back(3);   // Goading
    if (tc.distracted_by != idx)    opts.push_back(4);   // Distracting
    if (armed && !tc.disarmed)      opts.push_back(5);   // Disarming
    return opts;
}

// 5c.3: a held Bardic Inspiration die on a miss it can still turn.
bool CombatEngine::npcDecideBardicOnMiss(const Agent::Stats& s, const AttackResult& r) noexcept
{
    const int die = s.bardic_inspiration_die;
    return die > 0 && !r.hit && !r.fumble && r.target_ac - r.total_roll <= die;
}

// C3: Brutal Strike's effects at random among those known (L9 Forceful / Hamstring, L13 adds
// Staggering / Sundering, L17 two different ones).
NpcBrutalStrikeChoice CombatEngine::npcDecideBrutalStrike(const BattleMap& bm, int idx, int t) const
{
    NpcBrutalStrikeChoice ch;
    if (!bm.getAgentConditions(idx).brutal_strike_available || !aliveInPlay(bm, t)) return ch;
    const int lvl = bm.getAgentStats(idx).classLevel(CharacterClass::Barbarian);
    ch.take  = true;
    ch.known = {0, 1};
    if (lvl >= 13) { ch.known.push_back(2); ch.known.push_back(3); }
    ch.want  = lvl >= 17 ? 2 : 1;
    return ch;
}

// W3.0 (T1): Sneak Attack's dice on the first qualifying hit of the turn; a hit that already dropped
// its target keeps nothing (the offer lapses either way).
NpcSneakChoice CombatEngine::npcDecideSneakAttack(const BattleMap& bm, int idx, int t,
                                                  const AttackResult& r) const
{
    if (!bm.getAgentConditions(idx).cunning_strike_available) return NpcSneakChoice::None;
    return (r.hit && aliveInPlay(bm, t)) ? NpcSneakChoice::Apply : NpcSneakChoice::Lapse;
}

// Psionic Strike: every hit that offers it, while Psionic Energy lasts (once a turn).
bool CombatEngine::npcDecidePsionicStrike(const BattleMap& bm, int idx, int t) const
{
    return bm.getAgentConditions(idx).psionic_strike_available && aliveInPlay(bm, t);
}

// 5c.2 Stunning Strike: the first hit each turn while Focus lasts, for the subclasses whose script
// uses it (Open Hand, Shadow) and a Monk with none; Mercy and Elements keep their Focus for Hand of
// Harm and Flurry / Elemental Burst. Not on a creature already Stunned or immune to it.
bool CombatEngine::npcDecideStunningStrike(const BattleMap& bm, int idx, int t) const
{
    const MonkSubclass sub = bm.getAgentStats(idx).monk_subclass;
    return bm.getAgentConditions(idx).stunning_strike_available && aliveInPlay(bm, t) &&
           (sub == MonkSubclassNone || sub == WarriorOfTheOpenHandPath || sub == WarriorOfShadowPath) &&
           !bm.getAgentConditions(t).stunned && !conditionImmune(bm, t, "Stunned");
}

// 5c.2 Hand of Harm (Mercy): on a hit while it is offered (once a turn below L11, for a Focus Point).
bool CombatEngine::npcDecideHandOfHarm(const BattleMap& bm, int idx, int t) const
{
    return bm.getAgentConditions(idx).hand_of_harm_available && aliveInPlay(bm, t);
}

// C7: Divine Smite on the first hit while the bonus action is free. The lowest slot, the highest on a
// critical hit.
int CombatEngine::npcDecideDivineSmiteSlot(const BattleMap& bm, int idx, int t, const AttackResult& r) const
{
    if (!bm.getAgentConditions(idx).divine_smite_available || !aliveInPlay(bm, t) || !hasBonusAction(bm, idx))
        return 0;
    const Agent::Stats s = bm.getAgentStats(idx);
    int slot = 0;
    if (r.critical && !r.crit_canceled) {
        for (int l = 9; l >= 1 && slot == 0; --l)
            if (s.spell_slots_remaining[static_cast<std::size_t>(l - 1)] > 0) slot = l;
    } else {
        for (int l = 1; l <= 9 && slot == 0; ++l)
            if (s.spell_slots_remaining[static_cast<std::size_t>(l - 1)] > 0) slot = l;
    }
    return slot;
}

// Glory's Inspiring Smite follows the smite, to the most-wounded ally (or self) within 30 ft.
int CombatEngine::npcInspiringSmiteTarget(const BattleMap& bm, int idx) const
{
    if (bm.getAgentStats(idx).paladin_oath != OathOfGloryPath) return -1;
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
    return best;
}

// B5 P1: Eldritch Smite on a pact-weapon hit while the Bonus Action is free, when the hit is a
// critical, when the smite's average ((slot + 1) × 4.5 Force) would drop the target, or when more
// than one pact slot is left (the last one is kept for the turn script's spell).
int CombatEngine::npcDecideEldritchSmiteSlot(const BattleMap& bm, int idx, int t, const AttackResult& r) const
{
    if (!bm.getAgentConditions(idx).eldritch_smite_available || !r.hit || !aliveInPlay(bm, t) ||
        !hasBonusAction(bm, idx)) return 0;
    const Agent::Stats s = bm.getAgentStats(idx);
    const int psl = s.pact_slot_level();
    const int left = psl >= 1 ? s.spell_slots_remaining[static_cast<std::size_t>(psl - 1)] : 0;
    const Agent::Stats ts = bm.getAgentStats(t);
    const float mult = ts.magic_damage_multipliers[MagicDamage_t::Force];
    const bool drops = mult > 0.0f &&
        static_cast<float>(psl + 1) * 4.5f * mult >= static_cast<float>(ts.hp_cur + ts.temp_hp);
    const bool crit = r.critical && !r.crit_canceled;
    return (left > 0 && (crit || drops || left > 1)) ? psl : 0;
}

// BT2 Lifedrinker: it costs nothing, so take it whenever it's offered and the target is still in
// play. Always Necrotic; heal when hurt (D5 L9).
NpcLifedrinkerChoice CombatEngine::npcDecideLifedrinker(const BattleMap& bm, int idx, int t,
                                                        const AttackResult& r) const
{
    NpcLifedrinkerChoice ch;
    if (!bm.getAgentConditions(idx).lifedrinker_available || !r.hit || !aliveInPlay(bm, t)) return ch;
    const Agent::Stats s = bm.getAgentStats(idx);
    ch.take = true;
    ch.heal = s.hp_cur < s.hp_max;
    return ch;
}

// B5 P3: Hurl Through Hell with the free use only (never a Pact slot to restore it), at a target that
// still has 25+ HP, passes the CHA save at most 60% of the time, and is the enemy with the most
// current HP (the engine's stand-in for "most dangerous").
bool CombatEngine::npcDecideHurlThroughHell(const BattleMap& bm, int idx, int t, const AttackResult& r) const
{
    if (!bm.getAgentConditions(idx).hurl_through_hell_available || !r.hit || !aliveInPlay(bm, t) ||
        resourceLeftR(bm.getAgentStats(idx), "Hurl Through Hell") <= 0 || !canHurlThroughHell(bm, idx, t))
        return false;
    const int thp = bm.getAgentStats(t).hp_cur;
    bool biggest = thp >= 25;
    for (int j = 0; biggest && j < static_cast<int>(bm.placedAgents().size()); ++j)
        if (j != idx && j != t && !areAllies(bm, idx, j) && aliveInPlay(bm, j) &&
            bm.getAgentStats(j).hp_cur > thp)
            biggest = false;
    if (!biggest) return false;
    Spell probe{};
    probe.save_ability  = SaveCha;
    probe.fixed_save_dc = rules::spellSaveDcFromAbility(bm.getAgentStats(idx), SaveCha);
    return npcSaveChance(bm, idx, t, probe) <= 0.60;
}

// ── Before a swing: Reckless Attack (C3) ─────────────────────────────────────
void CombatEngine::npcBeforeSwing(BattleMap& bm, int idx, int weapon_idx)
{
    const NpcRecklessChoice ch = npcDecideReckless(bm, idx, weapon_idx);
    if (!ch.applies) return;
    Agent::Conditions c = bm.getAgentConditions(idx);
    if (!c.reckless_attack) {
        c.reckless_attack = true;
        log_("{} attacks recklessly (Advantage on Strength attacks; attacks against them have Advantage)",
             agentName(bm, idx));
    }
    if (ch.declare_brutal) c.brutal_strike_declared = true;
    bm.setAgentConditions(idx, c);
}

// ── After a swing: the on-hit / on-miss riders ───────────────────────────────
void CombatEngine::npcAfterSwing(BattleMap& bm, int idx)
{
    const Attack action = rx_.attack().action;
    if (action.attacker_idx != idx) return;          // the last attack wasn't this creature's
    const int t = action.target_idx;
    AttackResult r = last_attack_result_;
    const NpcSwingSnapshot sn = npcSwingSnapshot(bm, idx, t);

    // C4: Battle Master, one maneuver a turn while dice last.
    if (npcDecidePrecision(sn, r)) {
        applyPrecisionAttackEffect(bm, action, r);
        last_attack_result_ = r;
        if (sn.turn_state) npc_.turn().maneuver_used = true;
    }
    if (const std::vector<int> opts = npcManeuverOptions(bm, idx, t, sn); !opts.empty()) {
        std::optional<RecRollScope> rec_ch;   // the encounter record (Step 5d): a random pick
        rec_ch.emplace(*ctx_.rec_, "choice", idx, t, "Maneuver pick");
        const int pick = opts[static_cast<std::size_t>(roll(static_cast<int>(opts.size())) - 1)];
        rec_ch.reset();
        const ManeuverResult mr = applyManeuverEffect(bm, idx, t, pick, r);
        if (mr.valid) last_attack_result_ = r;
        if (mr.valid && sn.turn_state) npc_.turn().maneuver_used = true;
    }

    // 5c.3: a held Bardic Inspiration die on a miss it can still turn.
    if (!r.hit && !r.fumble && sn.target_up && npcSpendBardicDieOnMiss(bm, action, r))
        last_attack_result_ = r;

    // C3: Brutal Strike's damage and effect on the declared roll's hit.
    if (NpcBrutalStrikeChoice bs = npcDecideBrutalStrike(bm, idx, t); bs.take) {
        std::vector<int> effects;
        {
            RecRollScope rec_ch2(*ctx_.rec_, "choice", idx, -1, "Brutal Strike pick");   // Step 5d: random picks
            for (int k = 0; k < bs.want && !bs.known.empty(); ++k) {
                const auto at = static_cast<std::size_t>(roll(static_cast<int>(bs.known.size())) - 1);
                effects.push_back(bs.known[at]);
                bs.known.erase(bs.known.begin() + static_cast<std::ptrdiff_t>(at));
            }
        }
        applyBrutalStrikeEffect(bm, idx, t, effects, r);
        last_attack_result_ = r;
    }

    // W3.0 (T1): Sneak Attack, the dice only. No round counter here (round_num −1), so the Assassin's
    // round-1 features stay off.
    if (const NpcSneakChoice sa = npcDecideSneakAttack(bm, idx, t, r); sa != NpcSneakChoice::None) {
        if (sa == NpcSneakChoice::Apply) {
            applyCunningStrikeEffect(bm, idx, t, {}, r);
            last_attack_result_ = r;
        }
        Agent::Conditions c = bm.getAgentConditions(idx);
        c.cunning_strike_available = false;
        bm.setAgentConditions(idx, c);
    }

    if (npcDecidePsionicStrike(bm, idx, t)) {
        applyPsionicStrikeEffect(bm, idx, t, r);
        last_attack_result_ = r;
    }

    if (npcDecideStunningStrike(bm, idx, t))
        (void)applyStunningStrike(bm, idx, t);

    if (npcDecideHandOfHarm(bm, idx, t)) {
        applyHandOfHarmEffect(bm, idx, t, r);
        last_attack_result_ = r;
    }

    // C7: Divine Smite, then Glory's Inspiring Smite.
    if (const int slot = npcDecideDivineSmiteSlot(bm, idx, t, r);
        slot > 0 && applyDivineSmiteEffect(bm, idx, t, slot, r) >= 0) {
        last_attack_result_ = r;
        if (const int best = npcInspiringSmiteTarget(bm, idx); best >= 0)
            (void)activateInspiringSmite(bm, idx, best);
    }

    // B5 P1: Eldritch Smite.
    if (const int psl = npcDecideEldritchSmiteSlot(bm, idx, t, r);
        psl > 0 && applyEldritchSmiteEffect(bm, idx, t, psl, r) >= 0)
        last_attack_result_ = r;

    // BT2 Lifedrinker, after Eldritch Smite and before Hurl Through Hell.
    if (const NpcLifedrinkerChoice ld = npcDecideLifedrinker(bm, idx, t, r);
        ld.take && applyLifedrinkerEffect(bm, idx, t, MagicDamage_t::Necrotic, ld.heal, r) >= 0)
        last_attack_result_ = r;

    // B5 P3: Hurl Through Hell, after any smite on the same hit.
    if (npcDecideHurlThroughHell(bm, idx, t, r) && applyHurlThroughHell(bm, idx, t, r) != -1)
        last_attack_result_ = r;

    // Whatever this swing offered and the rules above passed over lapses with it.
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.maneuver_available           = false;
    c.maneuver_precision_available = false;
    c.brutal_strike_available      = false;
    c.psionic_strike_available     = false;
    c.divine_smite_available       = false;
    c.eldritch_smite_available     = false;
    c.lifedrinker_available        = false;
    c.hurl_through_hell_available  = false;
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
    int reach_ft = 5;   // an Unarmed Strike (the Flurry / Martial Arts strikes), whatever slot 0 holds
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
        if (!bm.hasClearSight(me.origin, ms, c, ms)) continue;           // a space it can see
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
// W3b3b (U6): the rule is the pure decider; npcMonkBonusAction takes what it chose.
NpcMonkBonusChoice CombatEngine::npcDecideMonkBonusAction(const BattleMap& bm, int idx, int target_idx,
                                                          bool attacked) const
{
    NpcMonkBonusChoice ch;
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!isMonk(s) || !hasBonusAction(bm, idx) || !aliveInPlay(bm, idx)) return ch;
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

    ch.target = tgt;
    ch.heal   = heal;
    if (tgt >= 0 && resourceLeftR(s, "Focus Points") > 0) {
        ch.kind  = NpcMonkBonusKind::Flurry;
        ch.rider = s.monk_subclass == WarriorOfTheOpenHandPath ? OpenHandToppleElsePush : -1;
    } else if (heal >= 0 && tgt < 0) {
        ch.kind = NpcMonkBonusKind::HandOfHealing;
    } else if (tgt >= 0 && attacked) {
        ch.kind = NpcMonkBonusKind::MartialArts;
    }
    return ch;
}

void CombatEngine::npcMonkBonusAction(BattleMap& bm, int idx, int target_idx, bool attacked)
{
    const NpcMonkBonusChoice ch = npcDecideMonkBonusAction(bm, idx, target_idx, attacked);
    if (ch.kind == NpcMonkBonusKind::None) return;
    const Agent::Stats s = bm.getAgentStats(idx);
    const int tgt = ch.target, heal = ch.heal;

    if (ch.kind == NpcMonkBonusKind::Flurry) {
        const int rider = ch.rider;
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
        return;
    }
    if (ch.kind == NpcMonkBonusKind::HandOfHealing) {
        (void)handOfHealing(bm, idx, heal);
        return;
    }
    if (ch.kind == NpcMonkBonusKind::MartialArts) {
        // Martial Arts: one Unarmed Strike as a Bonus Action after the Attack action.
        (void)spendBonusAction(bm, idx);
        Attack a(idx, tgt, 0);
        a.unarmed_strike = true;   // fists, whatever slot 0 holds
        a.attack_slot = "bonus";
        log_("{}: Martial Arts — a bonus Unarmed Strike against {}", agentName(bm, idx), agentName(bm, tgt));
        renderAttack(idx, tgt);
        AttackResult r = executeAction(bm, a);
        // Its riders, as npcAfterSwing spends them for an Attack-action swing.
        if (r.hit && npcDecideStunningStrike(bm, idx, tgt))
            (void)applyStunningStrike(bm, idx, tgt);
        if (r.hit && npcDecideHandOfHarm(bm, idx, tgt))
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

// ── 5c.3: the turn's start and end ───────────────────────────────────────────

bool CombatEngine::npcSpendBardicDieOnMiss(BattleMap& bm, const Attack& action, AttackResult& r)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", action.attacker_idx, action.target_idx, "Bardic Inspiration");   // Step 5d
    if (RecRoll* rr = rec_roll.get()) rr->parent = ctx_.rec_->lastAttackRoll();
    const int idx = action.attacker_idx;
    Agent::Stats s = bm.getAgentStats(idx);
    const int die = s.bardic_inspiration_die;
    if (!npcDecideBardicOnMiss(s, r)) return false;
    const int v = roll(die);
    s.bardic_inspiration_die = 0;
    bm.setAgentStats(idx, s);
    r.total_roll += v;
    log_("{} spends Bardic Inspiration d{}: +{} -> {} vs AC {}", agentName(bm, idx), die, v, r.total_roll,
         r.target_ac);
    if (r.total_roll >= r.target_ac) landMissedAttack(bm, action, r, "Bardic Inspiration");
    return true;
}

// Archfey Warlock, Steps of the Fey (Turn script: "Misty Step away when an enemy is adjacent"): with
// the Bonus Action, to the cell within 30 ft it can see that lies farthest from the nearest enemy
// (ties: the shorter step), at least 10 ft from every enemy. Rider (script silent): Refreshing Step
// below level 6, Dreadful Step from 6 (the adjacent enemies are left at the departure square).
bool CombatEngine::npcTryStepsOfTheFey(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Warlock) || s.warlock_subclass != ArchfeyPath ||
        s.classLevel(CharacterClass::Warlock) < 3 || resourceLeftR(s, "Steps of the Fey") <= 0 ||
        !hasBonusAction(bm, idx)) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int ms = me.agent->getSize();
    std::vector<int> enemies;
    bool adjacent = false;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, idx, j)) continue;
        enemies.push_back(j);
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        if (footprintDistance(me.origin, ms, e.origin, e.agent->getSize()) <= 1) adjacent = true;
    }
    if (!adjacent) return false;

    constexpr int kRangeCells = 30 / 5;
    bool found = false;
    Cell best{};
    int bestNear = 1, bestSteps = 0;   // at least 2 cells (10 ft) from every enemy
    for (int dc = -kRangeCells; dc <= kRangeCells; ++dc)
    for (int dr = -kRangeCells; dr <= kRangeCells; ++dr) {
        if (dc == 0 && dr == 0) continue;
        const Cell c{me.origin.col + dc, me.origin.row + dr};
        if (!isValidTeleportDestination(bm, c.col, c.row) || !footprintFree(bm, idx, c, ms)) continue;
        if (!bm.hasClearSight(me.origin, ms, c, ms)) continue;
        int near = std::numeric_limits<int>::max();
        for (int j : enemies) {
            const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
            near = std::min(near, footprintDistance(c, ms, e.origin, e.agent->getSize()));
        }
        const int steps = std::max(std::abs(dc), std::abs(dr));
        if (near > bestNear || (near == bestNear && found && steps < bestSteps)) {
            if (near <= 1) continue;
            best = c; bestNear = near; bestSteps = steps; found = true;
        }
    }
    if (!found) return false;
    const int effect = s.classLevel(CharacterClass::Warlock) >= 6 ? 4 : 1;
    if (!stepsOfTheFey(bm, idx, best.col, best.row, effect)) return false;
    recordNpcAnnounce(idx, -1, std::format("{} steps away through the Feywild!", agentName(bm, idx)));
    return true;
}


// Moon Druid, Wild Shape (Turn script: "Wild Shape (Circle Forms) → Melee Attacks in beast form; Wild
// Shape again when the form drops"): a Bonus Action, when an enemy is in play. The form: the beast in
// beast_forms.json with the most HP (then AC) within Circle Forms' CR (druid level ÷ 3, rounded down)
// and, below level 8, without a fly speed. Its first attack becomes the form's weapon (as the GUI's
// menu). In a form, it shapes again only once the form's Temporary HP are gone.
bool CombatEngine::npcTryWildShape(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Druid) || s.druid_circle != CircleOfMoon ||
        s.classLevel(CharacterClass::Druid) < 3 || resourceLeftR(s, "Wild Shape") <= 0 ||
        !hasBonusAction(bm, idx)) return false;
    if (s.wild_shape_active && (!s.transform_spell.empty() || s.temp_hp > 0)) return false;
    const int n = static_cast<int>(bm.placedAgents().size());
    bool foe = false;
    for (int j = 0; j < n && !foe; ++j) foe = npcAttackable(bm, idx, j);
    if (!foe) return false;

    nlohmann::json beasts;
    for (const char* path : {"beast_forms.json", "./beast_forms.json", "../gui/beast_forms.json"}) {
        try {
            std::ifstream f(path);
            if (f.is_open()) { f >> beasts; break; }
        } catch (...) {}
    }
    if (!beasts.is_array()) return false;
    const int lvl = s.classLevel(CharacterClass::Druid);
    const double cap = static_cast<double>(lvl / 3);
    const nlohmann::json* best = nullptr;
    for (const auto& b : beasts) {
        if (b.value("cr", 99.0) > cap + 1e-9) continue;
        if (lvl < 8 && b.value("fly_speed", false)) continue;
        if (!b.contains("attacks") || !b["attacks"].is_array() || b["attacks"].empty()) continue;
        if (!best || b.value("hp", 0) > best->value("hp", 0) ||
            (b.value("hp", 0) == best->value("hp", 0) && b.value("ac", 0) > best->value("ac", 0)))
            best = &b;
    }
    if (!best) return false;
    const nlohmann::json& atk = (*best)["attacks"][0];
    Weapon w;
    w.name       = atk.value("name", std::string("Bite"));
    w.type       = WeaponType::Melee;
    w.reach_ft   = 5;
    w.proficient = true;
    const std::string dtype = atk.value("damage_type", std::string("Piercing"));
    if (const auto it = physicalDamageMap.find(dtype); it != physicalDamageMap.end()) {
        PhysicalDamageRoll r;
        r.type = it->second;
        r.num_dice = atk.value("num_dice", 1);
        r.die_size = atk.value("die_size", 6);
        w.physicalDamageRolls.push_back(r);
    } else if (const auto mt = magicDamageMap.find(dtype); mt != magicDamageMap.end()) {
        MagicDamageRoll r;
        r.type = mt->second;
        r.num_dice = atk.value("num_dice", 1);
        r.die_size = atk.value("die_size", 6);
        w.magicDamageRolls.push_back(r);
    }
    if (atk.contains("condition_rider") && atk["condition_rider"].is_string())
        w.condition_rider = atk["condition_rider"].get<std::string>();

    const std::string form = best->value("name", std::string());
    if (s.wild_shape_active) deactivateWildShape(bm, idx);   // using Wild Shape again ends the old form
    if (!activateWildShape(bm, idx, form, {w, Weapon{}, Weapon{}})) return false;
    (void)spendBonusAction(bm, idx);
    log_("{}: Wild Shape — becomes a {}", agentName(bm, idx), form);
    recordNpcAnnounce(idx, -1, std::format("{} becomes a {}!", agentName(bm, idx), form));
    return true;
}

// Trickery Domain, Invoke Duplicity (Turn script: "Turn 1: Invoke Duplicity → Hold Person …"): a Bonus
// Action when the cleric has no illusion standing. Script silent on where: beside the enemy nearest the
// cleric (Improved Duplicity, level 17: one beside each of the four nearest), on the free cell within
// 30 ft in sight nearest the cleric.
bool CombatEngine::npcTryInvokeDuplicity(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Cleric) || s.cleric_subclass != TrickeryDomain ||
        s.classLevel(CharacterClass::Cleric) < 3 || resourceLeftR(s, "Channel Divinity") <= 0 ||
        !hasBonusAction(bm, idx)) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    for (int j = 0; j < n; ++j) {
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        if (p.summoner_idx == idx && !p.removed_from_play && p.summon_spell == "Invoke Duplicity") return false;
    }
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int ms = me.agent->getSize();
    std::vector<std::pair<int, int>> foes;   // (distance, index)
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, idx, j)) continue;
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        foes.emplace_back(footprintDistance(me.origin, ms, e.origin, e.agent->getSize()), j);
    }
    std::sort(foes.begin(), foes.end());
    const std::size_t cap = s.classLevel(CharacterClass::Cleric) >= 17 ? 4 : 1;
    std::vector<Cell> cells;
    for (const auto& [dist, j] : foes) {
        if (cells.size() >= cap) break;
        (void)dist;
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        const int es = e.agent->getSize();
        bool found = false;
        Cell pick{};
        double pickD = 0.0;
        for (int c = e.origin.col - 1; c <= e.origin.col + es; ++c)
        for (int r = e.origin.row - 1; r <= e.origin.row + es; ++r) {
            const Cell cell{c, r, e.origin.z};
            if (footprintDistance(cell, 1, e.origin, es) != 1) continue;
            if (std::find(cells.begin(), cells.end(), cell) != cells.end()) continue;
            const double dx = c - me.origin.col, dy = r - me.origin.row;
            const double d = std::sqrt(dx * dx + dy * dy);
            if (d * 5.0 > 30.0 + 1e-6) continue;
            if (!isValidTeleportDestination(bm, c, r) || !spawnCellFree(bm, cell)) continue;
            if (!bm.hasClearSight(me.origin, ms, cell, 1)) continue;
            if (!found || d < pickD) { pick = cell; pickD = d; found = true; }
        }
        if (found) cells.push_back(pick);
    }
    if (cells.empty()) return false;
    const int placed = invokeDuplicity(bm, idx, cells);
    if (placed <= 0) return false;
    recordNpcAnnounce(idx, -1, std::format("{} conjures an illusory duplicate!", agentName(bm, idx)));
    return true;
}

// Glamour, Mantle of Inspiration (Turn script: "Turn 1: Mantle of Inspiration → Command"): once a
// combat, a Bonus Action and a Bardic Inspiration use, on its first turn with an ally in range. Script
// silent on who: up to CHA modifier allies within 60 ft in sight, those beside an enemy first, then the
// nearest. The recipients' reaction move isn't taken.
bool CombatEngine::npcTryMantleOfInspiration(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Bard) || s.bard_subclass != GlamourPath ||
        s.classLevel(CharacterClass::Bard) < 3 || resourceLeftR(s, "Bardic Inspiration") <= 0 ||
        !hasBonusAction(bm, idx) || bm.getAgentConditions(idx).mantle_inspiration_used_this_combat) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int ms = me.agent->getSize();
    std::vector<std::pair<int, int>> ranked;   // (score, index)
    for (int j = 0; j < n; ++j) {
        if (j == idx || !areAllies(bm, idx, j) || !aliveInPlay(bm, j)) continue;
        const PlacedAgent& pj = agents[static_cast<std::size_t>(j)];
        if (pj.summon_spell == "Invoke Duplicity") continue;
        const int d = footprintDistance(me.origin, ms, pj.origin, pj.agent->getSize());
        if (d * 5 > 60 || !bm.hasLineOfSight(me.origin, ms, pj.origin, pj.agent->getSize())) continue;
        bool engaged = false;
        for (int k = 0; k < n && !engaged; ++k) {
            if (!npcAttackable(bm, idx, k)) continue;
            const PlacedAgent& pk = agents[static_cast<std::size_t>(k)];
            engaged = footprintDistance(pj.origin, pj.agent->getSize(), pk.origin, pk.agent->getSize()) <= 1;
        }
        ranked.emplace_back((engaged ? 0 : 1000) + d, j);
    }
    if (ranked.empty()) return false;
    std::sort(ranked.begin(), ranked.end());
    const std::size_t cap = static_cast<std::size_t>(std::max(1, dndMod(s.cha)));
    std::vector<int> targets;
    for (const auto& [score, j] : ranked) {
        (void)score;
        if (targets.size() >= cap) break;
        targets.push_back(j);
    }
    if (bardMantleOfInspiration(bm, idx, targets) <= 0) return false;
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.mantle_inspiration_used_this_combat = true;
    bm.setAgentConditions(idx, c);
    (void)spendBonusAction(bm, idx);
    recordNpcAnnounce(idx, -1, std::format("{} weaves a Mantle of Inspiration!", agentName(bm, idx)));
    return true;
}

// Call Lightning (5c.5, Sea Druid Turn script: "later turns a Call Lightning bolt each turn"; any other
// caster concentrating on it does the same): the Action, while its storm lasts, at the enemy cell within
// 60 ft of the cloud and in sight whose 5-ft burst catches the most enemies and no living ally, itself
// included. Ties keep the first enemy in board order. No legal point: no bolt, Level 4 plays the turn.
bool CombatEngine::npcTryCallLightningBolt(BattleMap& bm, int idx)
{
    const int si = callLightningSpellIdx(bm, idx);
    if (si < 0 || bm.getAgentConditions(idx).action_used) return false;
    const Agent::Conditions c = bm.getAgentConditions(idx);
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const Spell sp = bm.getAgentSpells(idx)[static_cast<std::size_t>(si)];
    Cell best{-1, -1};
    int bestEnemies = 0;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, idx, j)) continue;
        const Cell aim = agents[static_cast<std::size_t>(j)].origin;
        if (std::max(std::abs(aim.col - c.call_lightning_col), std::abs(aim.row - c.call_lightning_row)) * 5 >
            kCallLightningCloudFt) continue;
        if (!bm.hasLineOfSight(me.origin, me.agent->getSize(), aim, 1)) continue;
        int enemies = 0;
        bool ally = false;
        for (int t : resolveAoeTargets(bm, sp, idx, aim.col, aim.row)) {
            if (npcAttackable(bm, idx, t)) { ++enemies; continue; }
            if ((t == idx || areAllies(bm, idx, t)) && onBoardR(bm, t) && bm.getAgentStats(t).hp_cur > 0) ally = true;
        }
        if (ally || enemies <= bestEnemies) continue;
        best = aim;
        bestEnemies = enemies;
    }
    if (bestEnemies <= 0) return false;
    recordNpcAnnounce(idx, -1, std::format("{} calls down a bolt of lightning!", agentName(bm, idx)));
    const SpellResult r = callLightningBolt(bm, idx, best.col, best.row);
    if (!r.valid) return false;
    Agent::Conditions after = bm.getAgentConditions(idx);
    after.action_used = true;
    bm.setAgentConditions(idx, after);
    return true;
}

// T7.4 repeat actions (Lightning Ring's line, the Investitures' line / cube): the Action, while the
// caster concentrates on the spell, aimed at the enemy whose cell catches the most enemies and no living
// ally (itself included), within the action's range (a Line aims anywhere) and in sight. Ties keep the
// first enemy in board order. No such aim: no action, Level 4 plays the turn.
bool CombatEngine::npcTryRepeatAction(BattleMap& bm, int idx)
{
    const int si = repeatActionSpellIdx(bm, idx);
    if (si < 0 || bm.getAgentConditions(idx).action_used) return false;
    const Spell parent = bm.getAgentSpells(idx)[static_cast<std::size_t>(si)];
    if (parent.sub_action.empty()) return false;   // Call Lightning: npcTryCallLightningBolt
    if (parent.sub_action.front().moves_zone) return false;   // Cloud of Daggers' move: not automated
    const Spell sub = parent.sub_action.front();
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const bool placed = sub.geometry != Spell::Line && sub.geometry != Spell::Cone;
    Cell best{-1, -1};
    int bestEnemies = 0;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, idx, j)) continue;
        const Cell aim = agents[static_cast<std::size_t>(j)].origin;
        if (placed && sub.range > 0 &&
            std::max(std::abs(aim.col - me.origin.col), std::abs(aim.row - me.origin.row)) * 5 > sub.range)
            continue;
        if (!bm.hasLineOfSight(me.origin, me.agent->getSize(), aim, 1)) continue;
        int enemies = 0;
        bool ally = false;
        for (int t : resolveAoeTargets(bm, sub, idx, aim.col, aim.row)) {
            if (npcAttackable(bm, idx, t)) { ++enemies; continue; }
            if ((t == idx || areAllies(bm, idx, t)) && onBoardR(bm, t) && bm.getAgentStats(t).hp_cur > 0) ally = true;
        }
        if (ally || enemies <= bestEnemies) continue;
        best = aim;
        bestEnemies = enemies;
    }
    if (bestEnemies <= 0) return false;
    recordNpcAnnounce(idx, -1, std::format("{} uses {}!", agentName(bm, idx), sub.name));
    const SpellResult r = repeatActionCast(bm, idx, best.col, best.row);
    if (!r.valid) return false;
    Agent::Conditions after = bm.getAgentConditions(idx);
    after.action_used = true;
    bm.setAgentConditions(idx, after);
    return true;
}

// Life Domain, Preserve Life (Turn script: "Preserve Life when two or more allies are below half HP"):
// the Action and a Channel Divinity use, when two or more allies (itself not counted) within its 30 ft
// are below half HP and can be healed. The pool goes to the lowest HP fraction first, itself included.
bool CombatEngine::npcTryPreserveLife(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Cleric) || s.cleric_subclass != LifeDomain ||
        s.classLevel(CharacterClass::Cleric) < 3 || resourceLeftR(s, "Channel Divinity") <= 0 ||
        bm.getAgentConditions(idx).action_used) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const Cell o = agents[static_cast<std::size_t>(idx)].origin;
    std::vector<std::pair<float, int>> hurt;
    int others = 0;
    for (int j = 0; j < n; ++j) {
        if (j != idx && !areAllies(bm, idx, j)) continue;
        if (!onBoardR(bm, j)) continue;
        if (agents[static_cast<std::size_t>(j)].summon_spell == "Invoke Duplicity") continue;
        const Cell p = agents[static_cast<std::size_t>(j)].origin;
        const double dx = p.col - o.col, dy = p.row - o.row;
        if (std::sqrt(dx * dx + dy * dy) * 5.0 > 30.0) continue;   // usePreserveLife's own reach
        const Agent::Stats js = bm.getAgentStats(j);
        if (js.is_undead || js.cant_heal || js.hp_max <= 0 || js.hp_cur >= js.hp_max / 2) continue;
        hurt.emplace_back(static_cast<float>(js.hp_cur) / static_cast<float>(js.hp_max), j);
        if (j != idx) ++others;
    }
    if (others < 2) return false;
    std::sort(hurt.begin(), hurt.end());
    std::vector<int> order;
    for (const auto& [frac, j] : hurt) { (void)frac; order.push_back(j); }
    const PreserveLifeResult r = usePreserveLife(bm, idx, order);
    if (!r.valid) return false;
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.action_used = true;
    bm.setAgentConditions(idx, c);
    recordNpcAnnounce(idx, -1, std::format("{} channels Preserve Life ({} HP)!", agentName(bm, idx), r.spent));
    return true;
}

// Clockwork Sorcerer, Bastion of Law (Turn script: "… else a cantrip; Bastion of Law on an ally"):
// script silent on when, so in place of the cantrip: the Action, while its concentration spell (Haste)
// runs and Aid isn't due (two or more allies hurt with Aid castable). An ally within 30 ft in sight,
// beside an enemy and with no ward, the lowest HP fraction first; as many Sorcery Points as it has, up
// to 5.
bool CombatEngine::npcTryBastionOfLaw(BattleMap& bm, int idx)
{
    const Agent::Stats s = bm.getAgentStats(idx);
    if (!s.hasClass(CharacterClass::Sorcerer) || s.sorcerer_subclass != SorcererSubclass::ClockworkPath ||
        s.classLevel(CharacterClass::Sorcerer) < 6 || resourceLeftR(s, "Sorcery Points") <= 0) return false;
    const Agent::Conditions mc = bm.getAgentConditions(idx);
    if (mc.action_used || !mc.concentrating) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int ms = me.agent->getSize();

    int hurtAllies = 0;
    bool aidCastable = false;
    {
        const auto spells = bm.getAgentSpells(idx);
        for (int si : npcCastableSpells(bm, idx))
            if (spells[static_cast<std::size_t>(si)].name == "Aid") aidCastable = true;
    }
    int pick = -1;
    float pickFrac = 2.0f;
    for (int j = 0; j < n; ++j) {
        if (j == idx || !areAllies(bm, idx, j) || !aliveInPlay(bm, j)) continue;
        const PlacedAgent& pj = agents[static_cast<std::size_t>(j)];
        if (pj.summon_spell == "Invoke Duplicity") continue;
        const Agent::Stats js = bm.getAgentStats(j);
        if (js.hp_cur < js.hp_max) ++hurtAllies;
        if (js.bastion_ward > 0) continue;
        const int pjs = pj.agent->getSize();
        if (footprintDistance(me.origin, ms, pj.origin, pjs) * 5 > 30) continue;
        if (!bm.hasLineOfSight(me.origin, ms, pj.origin, pjs)) continue;
        bool engaged = false;
        for (int k = 0; k < n && !engaged; ++k) {
            if (!npcAttackable(bm, idx, k)) continue;
            const PlacedAgent& pk = agents[static_cast<std::size_t>(k)];
            engaged = footprintDistance(pj.origin, pjs, pk.origin, pk.agent->getSize()) <= 1;
        }
        if (!engaged) continue;
        const float frac = js.hp_max > 0 ? static_cast<float>(js.hp_cur) / static_cast<float>(js.hp_max) : 1.0f;
        if (frac < pickFrac) { pickFrac = frac; pick = j; }
    }
    if (pick < 0 || (aidCastable && hurtAllies >= 2)) return false;
    const int sp = std::min(5, resourceLeftR(s, "Sorcery Points"));
    if (activateBastionOfLaw(bm, idx, pick, sp) < 0) return false;
    Agent::Conditions c = bm.getAgentConditions(idx);
    c.action_used = true;
    bm.setAgentConditions(idx, c);
    recordNpcAnnounce(idx, pick, std::format("{} wards {} with a Bastion of Law!", agentName(bm, idx),
                                             agentName(bm, pick)));
    return true;
}

// Eldritch Knight, War Magic (Turn script: "Melee Attacks (War Magic swaps one attack for a cantrip)"):
// the Attack action's first swing becomes a damage cantrip at the same target. Script silent on which:
// the most damage dice, skipping a ranged spell attack while an enemy is beside it (Disadvantage), so
// Shocking Grasp in melee and Fire Bolt at range.
bool CombatEngine::npcTryWarMagic(BattleMap& bm, int idx, int target_idx)
{
    if (!canUseWarMagic(bm, idx) || !npcAttackable(bm, idx, target_idx)) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
    const int ms = me.agent->getSize();
    const int dist = footprintDistance(me.origin, ms, tp.origin, tp.agent->getSize());
    bool engaged = false;
    for (int k = 0; k < n && !engaged; ++k) {
        if (!npcAttackable(bm, idx, k)) continue;
        const PlacedAgent& pk = agents[static_cast<std::size_t>(k)];
        engaged = footprintDistance(me.origin, ms, pk.origin, pk.agent->getSize()) <= 1;
    }
    const auto spells = bm.getAgentSpells(idx);
    int best = -1;
    int bestDice = 0;
    for (int si : availableWarMagicSpells(bm, idx)) {
        const Spell& sp = spells[static_cast<std::size_t>(si)];
        if (sp.level != 0 || sp.type != Spell::Harm || sp.geometry != Spell::Single) continue;
        int dice = 0;
        for (const auto& r : sp.magic_damage_rolls)    dice += r.num_dice * (r.die_size + 1);
        for (const auto& r : sp.physical_damage_rolls) dice += r.num_dice * (r.die_size + 1);
        if (dice <= 0 || dist * 5 > std::max(5, sp.range)) continue;
        if (engaged && sp.attack_type == Spell::AttackRoll && sp.range > 5) continue;
        if (!bm.hasLineOfSight(me.origin, ms, tp.origin, tp.agent->getSize())) continue;
        if (dice > bestDice) { bestDice = dice; best = si; }
    }
    if (best < 0) return false;
    markWarMagicUsed(bm, idx);
    SpellAction a;
    a.caster_idx     = idx;
    a.spell_idx      = best;
    a.slot_level     = 0;
    a.target_indices = {target_idx};
    a.aoe_col        = tp.origin.col;
    a.aoe_row        = tp.origin.row;
    const std::string name = spells[static_cast<std::size_t>(best)].name;
    log_("{}: War Magic — casts {} at {} in place of an attack", agentName(bm, idx), name, agentName(bm, target_idx));
    renderAttack(idx, target_idx);
    recordNpcAnnounce(idx, target_idx, std::format("{} casts {} at {} (War Magic)!", agentName(bm, idx), name,
                                                   agentName(bm, target_idx)));
    (void)resolveCast(bm, a);
    return true;
}

std::string CombatEngine::npcTurnStartFeatures(BattleMap& bm, int idx)
{
    if (!aliveInPlay(bm, idx) || !canActR(bm, idx)) return {};
    // The Bonus Action features: each needs the Bonus Action, so at most one fires.
    (void)(npcTryStepsOfTheFey(bm, idx) || npcTryWildShape(bm, idx) || npcTryInvokeDuplicity(bm, idx) ||
           npcTryMantleOfInspiration(bm, idx));
    // The Action features: the turn ends after one.
    if (npcTryCallLightningBolt(bm, idx)) return "Call Lightning bolt";
    if (npcTryRepeatAction(bm, idx)) return "repeat action";
    if (npcTryPreserveLife(bm, idx)) return "Preserve Life";
    if (npcTryBastionOfLaw(bm, idx)) return "Bastion of Law";
    return {};
}

// W3b3b (U7): the spare Bonus Action's first four options, from option `from` on, as a pure decider:
// Healing Light, Clairvoyant Combatant, War Priest, the second Psychic Blade. Each is chosen only when
// it has a use; npcSpareBonusAction takes the choice, and asks again past it when the use fails.
NpcSpareBonusChoice CombatEngine::npcDecideSpareBonusAction(const BattleMap& bm, int idx, int last_target,
                                                            int from) const
{
    NpcSpareBonusChoice ch;
    if (!aliveInPlay(bm, idx) || !canActR(bm, idx) || !hasBonusAction(bm, idx)) return ch;
    const Agent::Stats s = bm.getAgentStats(idx);
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int ms = me.agent->getSize();
    const auto cells = [&](int j) {
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        return footprintDistance(me.origin, ms, p.origin, p.agent->getSize());
    };
    const auto sees = [&](int j) {
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        return bm.hasLineOfSight(me.origin, ms, p.origin, p.agent->getSize());
    };
    // The weakest attackable enemy within reach_ft (or thrown_ft > 0, for a thrown weapon) it can see.
    const auto weakestInReach = [&](int reach_ft, int thrown_ft) {
        int pick = -1;
        for (int j = 0; j < n; ++j) {
            if (!npcAttackable(bm, idx, j) || !sees(j) || darknessConceals(bm, idx, me.origin, j)) continue;
            const int d = cells(j);
            if (d < 1 || (d * 5 > reach_ft && d * 5 > thrown_ft)) continue;
            if (pick < 0 || bm.getAgentStats(j).hp_cur < bm.getAgentStats(pick).hp_cur) pick = j;
        }
        return pick;
    };

    // Celestial Warlock, Healing Light ("on an ally below half HP"): the most-wounded creature on its
    // side within 60 ft (itself included; a downed one counts), as many dice as one use allows.
    if (from <= 0 && s.hasClass(CharacterClass::Warlock) && s.warlock_subclass == CelestialPath &&
        s.classLevel(CharacterClass::Warlock) >= 3 && resourceLeftR(s, "Healing Light") > 0) {
        int heal = -1;
        float worst = 0.5f;
        for (int j = 0; j < n; ++j) {
            if (j != idx && !areAllies(bm, idx, j)) continue;
            if (!onBoardR(bm, j)) continue;
            if (j != idx && (cells(j) * 5 > 60 || !sees(j))) continue;
            const Agent::Stats js = bm.getAgentStats(j);
            if (js.hp_max <= 0 || js.cant_heal) continue;
            const float frac = static_cast<float>(js.hp_cur) / static_cast<float>(js.hp_max);
            if (frac < worst) { worst = frac; heal = j; }
        }
        if (heal >= 0) {
            ch.kind = NpcSpareBonusKind::HealingLight;
            ch.target = heal;
            ch.dice = std::max(1, chaModR(s));
            return ch;
        }
    }

    // B5 P2: Great Old One, Clairvoyant Combatant, with the free use only (never a Pact slot) and only
    // while the warlock holds no live bond. The target: the creature it last attacked, else the nearest
    // attackable enemy, within 60 ft in sight; skipped when that creature passes the WIS save 75%+ of
    // the time.
    if (from <= 1 && s.hasClass(CharacterClass::Warlock) && s.warlock_subclass == GreatOldOnePath &&
        s.classLevel(CharacterClass::Warlock) >= 6 && resourceLeftR(s, "Clairvoyant Combatant") > 0) {
        bool bonded = false;
        for (const auto& ac : activeAgentConditions())
            if (ac.condition_name == "ClairvoyantCombatant" && ac.caster_idx == idx && aliveInPlay(bm, ac.agent_idx))
                bonded = true;
        const auto inReach = [&](int j) {
            return j >= 0 && j < n && j != idx && npcAttackable(bm, idx, j) && cells(j) * 5 <= 60 && sees(j);
        };
        int tgt = -1;
        if (inReach(last_target)) tgt = last_target;
        if (tgt < 0) {
            int bestD = std::numeric_limits<int>::max();
            for (int j = 0; j < n; ++j)
                if (inReach(j) && cells(j) < bestD) { bestD = cells(j); tgt = j; }
        }
        if (!bonded && tgt >= 0) {
            Spell probe{};
            probe.save_ability  = SaveWis;
            probe.fixed_save_dc = rules::spellSaveDcFromAbility(s, SaveCha);
            if (npcSaveChance(bm, idx, tgt, probe) < 0.75) {
                ch.kind = NpcSpareBonusKind::Clairvoyant;
                ch.target = tgt;
                return ch;
            }
        }
    }

    // War Domain, War Priest ("Melee Attacks → War Priest bonus-action attack"): its best melee weapon,
    // at the weakest enemy in reach.
    if (from <= 2 && canWarPriest(bm, idx)) {
        const int w = npcSelectWeapon(bm, idx);
        const auto ws = bm.getAgentWeapons(idx);
        if (w >= 0 && w < static_cast<int>(ws.size()) && ws[static_cast<std::size_t>(w)].type == WeaponType::Melee) {
            const int t = weakestInReach(std::max(5, ws[static_cast<std::size_t>(w)].reach_ft), 0);
            if (t >= 0) {
                ch.kind = NpcSpareBonusKind::WarPriest;
                ch.target = t;
                ch.weapon = w;
                return ch;
            }
        }
    }

    // Soulknife, the second Psychic Blade (a Bonus Action attack): when the turn left the Bonus Action
    // unspent (no Cunning Action Hide or Disengage), at the weakest enemy in reach or within 60 ft.
    if (from <= 3 && s.hasClass(CharacterClass::Rogue) && s.rogue_subclass == SoulknifePath &&
        s.classLevel(CharacterClass::Rogue) >= 3 && !bm.getAgentConditions(idx).offhand_attack_used) {
        const auto ws = bm.getAgentWeapons(idx);
        int w = -1;
        for (int i = 0; i < static_cast<int>(ws.size()) && w < 0; ++i)
            if (ws[static_cast<std::size_t>(i)].psychic_blade && ws[static_cast<std::size_t>(i)].off_hand) w = i;
        if (w >= 0) {
            const Weapon& blade = ws[static_cast<std::size_t>(w)];
            const int t = weakestInReach(std::max(5, blade.reach_ft), blade.thrown ? blade.normal_range_ft : 0);
            if (t >= 0) {
                ch.kind = NpcSpareBonusKind::PsychicBlade;
                ch.target = t;
                ch.weapon = w;
                return ch;
            }
        }
    }
    return ch;
}

// The Bonus Action a completed turn left unspent, in a fixed order; each takes it only when it has a
// use for it (Turn scripts; where a script is silent, see the plan's 5c.3 as-built notes). The first
// four come from npcDecideSpareBonusAction; a use that fails hands on to the options after it.
void CombatEngine::npcSpareBonusAction(BattleMap& bm, int idx)
{
    if (!aliveInPlay(bm, idx) || !canActR(bm, idx) || !hasBonusAction(bm, idx)) return;
    const Agent::Stats s = bm.getAgentStats(idx);
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int ms = me.agent->getSize();
    const auto cells = [&](int j) {
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        return footprintDistance(me.origin, ms, p.origin, p.agent->getSize());
    };
    const auto sees = [&](int j) {
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        return bm.hasLineOfSight(me.origin, ms, p.origin, p.agent->getSize());
    };

    const Attack last = rx_.attack().action;
    const int last_target = last.attacker_idx == idx ? last.target_idx : -1;
    for (int from = 0; from <= 3;) {
        const NpcSpareBonusChoice ch = npcDecideSpareBonusAction(bm, idx, last_target, from);
        const int t = ch.target;
        switch (ch.kind) {
        case NpcSpareBonusKind::None:
            from = 4;
            continue;
        case NpcSpareBonusKind::HealingLight: {
            const int before = resourceLeftR(s, "Healing Light");
            (void)useHealingLight(bm, idx, t, ch.dice);
            if (resourceLeftR(bm.getAgentStats(idx), "Healing Light") < before) {
                (void)spendBonusAction(bm, idx);
                recordNpcAnnounce(idx, t, std::format("{} sends Healing Light to {}!", agentName(bm, idx),
                                                      agentName(bm, t)));
                return;
            }
            from = 1;
            continue;
        }
        case NpcSpareBonusKind::Clairvoyant:
            if (activateClairvoyantCombatant(bm, idx, t)) {
                recordNpcAnnounce(idx, t, std::format("{} reaches into {}'s mind (Clairvoyant Combatant)!",
                                                      agentName(bm, idx), agentName(bm, t)));
                return;
            }
            from = 2;
            continue;
        case NpcSpareBonusKind::WarPriest:
            renderAttack(idx, t);
            recordNpcAnnounce(idx, t, std::format("{} strikes {} again (War Priest)!", agentName(bm, idx),
                                                  agentName(bm, t)));
            if (useWarPriest(bm, idx, t, ch.weapon).valid) return;
            from = 3;
            continue;
        case NpcSpareBonusKind::PsychicBlade: {
            Attack a(idx, t, ch.weapon);
            a.attack_slot = "bonus";
            log_("{}: the second Psychic Blade against {}", agentName(bm, idx), agentName(bm, t));
            renderAttack(idx, t);
            recordNpcAnnounce(idx, t, std::format("{} throws a second Psychic Blade at {}!",
                                                  agentName(bm, idx), agentName(bm, t)));
            const AttackResult r = executeAction(bm, a);
            if (r.valid) {
                (void)spendBonusAction(bm, idx);
                Agent::Conditions c = bm.getAgentConditions(idx);
                c.offhand_attack_used = true;
                bm.setAgentConditions(idx, c);
                return;
            }
            from = 4;
            continue;
        }
        }
    }

    // Bardic Inspiration ("to an ally as a bonus action"; Dance, Valor, Lore, and a Bard with no
    // College; Glamour keeps its uses for Mantle of Inspiration): an ally within 60 ft it can see,
    // holding no die. Script silent on who: an ally next to an enemy first, then the nearest.
    if (s.hasClass(CharacterClass::Bard) && s.bard_subclass != GlamourPath &&
        resourceLeftR(s, "Bardic Inspiration") > 0) {
        int pick = -1, pickScore = std::numeric_limits<int>::max();
        for (int j = 0; j < n; ++j) {
            if (j == idx || !areAllies(bm, idx, j) || !aliveInPlay(bm, j)) continue;
            if (cells(j) * 5 > 60 || !sees(j)) continue;
            if (bm.getAgentStats(j).bardic_inspiration_die > 0) continue;
            bool engaged = false;
            const PlacedAgent& pj = agents[static_cast<std::size_t>(j)];
            for (int k = 0; k < n && !engaged; ++k) {
                if (!npcAttackable(bm, idx, k)) continue;
                const PlacedAgent& pk = agents[static_cast<std::size_t>(k)];
                engaged = footprintDistance(pj.origin, pj.agent->getSize(), pk.origin, pk.agent->getSize()) <= 1;
            }
            const int score = (engaged ? 0 : 1000) + cells(j);
            if (score < pickScore) { pickScore = score; pick = j; }
        }
        if (pick >= 0 && spendResource(bm, idx, "Bardic Inspiration", 1)) {
            (void)grantBardicDie(bm, pick, s.bardic_inspiration_die_size);
            (void)spendBonusAction(bm, idx);
            recordNpcAnnounce(idx, pick, std::format("{} inspires {}!", agentName(bm, idx), agentName(bm, pick)));
            return;
        }
    }

    // Glamour, Mantle of Majesty ("later turns … else Command"): from level 6, after the turn-1 Mantle of
    // Inspiration. Opened when not concentrating (it is Concentration), then a free Command each turn as
    // the Bonus Action, while the turn left it unspent (Healing Word comes first). Script silent on the
    // target and word: the enemy with the most HP within 60 ft in sight that can still act; the word
    // by the W8a rule (npcCommandWord).
    if (s.hasClass(CharacterClass::Bard) && s.bard_subclass == GlamourPath && s.classLevel(CharacterClass::Bard) >= 6) {
        const Agent::Conditions mc = bm.getAgentConditions(idx);
        const bool open = s.mantle_majesty_turns > 0;
        const bool canOpen = !open && resourceLeftR(s, "Mantle of Majesty") > 0 &&
                             mc.mantle_inspiration_used_this_combat && !mc.concentrating;
        const auto spells = bm.getAgentSpells(idx);
        int command = -1;
        for (int i = 0; i < static_cast<int>(spells.size()) && command < 0; ++i)
            if (spells[static_cast<std::size_t>(i)].name == "Command") command = i;
        if ((open || canOpen) && command >= 0) {
            int t = -1;
            for (int j = 0; j < n; ++j) {
                if (!npcAttackable(bm, idx, j) || !sees(j) || cells(j) * 5 > 60) continue;
                if (!canActR(bm, j)) continue;
                if (t < 0 || bm.getAgentStats(j).hp_cur > bm.getAgentStats(t).hp_cur) t = j;
            }
            if (t >= 0 && (open || activateMantleOfMajesty(bm, idx))) {
                SpellAction a;
                a.caster_idx     = idx;
                a.spell_idx      = command;
                a.slot_level     = 1;
                a.free_cast      = true;
                a.command_word   = npcCommandWord(bm, idx, t);   // W8a word rule
                a.target_indices = {t};
                const Cell o     = agents[static_cast<std::size_t>(t)].origin;
                a.aoe_col        = o.col;
                a.aoe_row        = o.row;
                static constexpr const char* kWords[] = {"Drop", "Flee", "Grovel", "Halt", "Approach"};
                recordNpcAnnounce(idx, t, std::format("{} commands {}: {}! (Mantle of Majesty)", agentName(bm, idx),
                                                      agentName(bm, t),
                                                      kWords[static_cast<std::size_t>(a.command_word)]));
                (void)resolveCast(bm, a);
                (void)spendBonusAction(bm, idx);
                return;
            }
        }
    }

    // Trickery Domain, moving the Invoke Duplicity illusion (script silent): when the cleric stands beside
    // an enemy the illusion isn't beside, to the free cell beside that enemy within the illusion's 30 ft,
    // nearest the illusion, so the two flank it (Advantage). The weakest such enemy first.
    if (s.hasClass(CharacterClass::Cleric) && s.cleric_subclass == TrickeryDomain &&
        s.classLevel(CharacterClass::Cleric) >= 3) {
        int dup = -1;
        for (int j = 0; j < n && dup < 0; ++j) {
            const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
            if (p.summoner_idx == idx && !p.removed_from_play && p.summon_spell == "Invoke Duplicity") dup = j;
        }
        if (dup >= 0) {
            const PlacedAgent& d = agents[static_cast<std::size_t>(dup)];
            int foe = -1;
            for (int j = 0; j < n; ++j) {
                if (!npcAttackable(bm, idx, j) || cells(j) > 1) continue;
                const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
                if (footprintDistance(d.origin, 1, e.origin, e.agent->getSize()) <= 1) { foe = -1; break; }
                if (foe < 0 || bm.getAgentStats(j).hp_cur < bm.getAgentStats(foe).hp_cur) foe = j;
            }
            if (foe >= 0) {
                const PlacedAgent& e = agents[static_cast<std::size_t>(foe)];
                const int es = e.agent->getSize();
                bool found = false;
                Cell pick{};
                int pickD = 0;
                for (int c = e.origin.col - 1; c <= e.origin.col + es; ++c)
                for (int r = e.origin.row - 1; r <= e.origin.row + es; ++r) {
                    const Cell cell{c, r, e.origin.z};
                    if (footprintDistance(cell, 1, e.origin, es) != 1) continue;
                    const int dd = std::max(std::abs(c - d.origin.col), std::abs(r - d.origin.row));
                    if (dd * 5 > 30 || !isValidTeleportDestination(bm, c, r) || !spawnCellFree(bm, cell)) continue;
                    if (!found || dd < pickD) { pick = cell; pickD = dd; found = true; }
                }
                if (found && moveDuplicate(bm, idx, dup, pick.col, pick.row)) {
                    (void)spendBonusAction(bm, idx);
                    recordNpcAnnounce(idx, foe, std::format("{}'s duplicate flanks {}!", agentName(bm, idx),
                                                            agentName(bm, foe)));
                    return;
                }
            }
        }
    }
}

}   // namespace rpg
