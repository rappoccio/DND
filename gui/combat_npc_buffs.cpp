// ─────────────────────────────────────────────────────────────────────────────
//  combat_npc_buffs.cpp  –  automated turns activate their buffs
//                           (NPC_LEARNING_PLAN.md Step 5b, S1-S5 + A1-A5)
// ─────────────────────────────────────────────────────────────────────────────
//
//  Level 4 never activated a buff, so behaviour cloning (Step 6) would never learn one. This TU is the
//  fixed rule that fires them, for both sides (S1): runNpcTurn calls runNpcBuffPhase on every fresh
//  automated turn after it has seeded the actor's movement (A5) and before the macro runs.
//
//  The phase (S2-S4):
//    · free buffs first, costing no bonus action and outside the one-buff limit (A3): Tides of Chaos;
//    · then at most ONE bonus-action buff, in the fixed order rage/form → weapon buff → target mark;
//    · each only when combat is imminent (S3), it isn't already running, its own use is available
//      (the phase never pays a fallback currency: no level-5 slot for a capstone, no Sorcery Points
//      for Innate Sorcery or Trance of Order), and a concentration buff only when not concentrating;
//    · the bonus action stays free when Level 4 means to spend it on a bonus-action heal (S4), or when
//      a Cunning Action Dash is what puts an enemy in reach this turn (S4; the buff waits a turn).
//
//  Sacred Weapon and Vow of Enmity are free too (A3) but ride on the Attack action, so they fire from
//  the weapon executor just before a swing (npcAttackActionBuffs), not here.
//  Dragon Wings and Revelation in Flesh are deferred until automated turns fly (A4).
//
//  The engine's activate* entry points charge their own bonus action (A2); the spell buffs (Shillelagh,
//  Hunter's Mark, Hex) are paid here before beginCast, as the conceal tail pays its bonus-action cast.
//
//  The Buff macro-action (S6, S7) lives here too: the buffs that cost the Action. Its candidates are the
//  self-aura spells the engine models (Crusader's Mantle, Holy Aura, Globe of Invulnerability; every
//  other Action-cost self buff with conditions is already a Support candidate) and the Action-cost
//  features (Corona of Light, Elemental Attunement, Psychic Veil). Level 4 takes one on a turn combat is
//  imminent with no enemy adjacent (npcLevel4BuffPick), then still closes in with its full move.
// ─────────────────────────────────────────────────────────────────────────────

#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "species.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <string>
#include <vector>

namespace rpg {

namespace {

// The longest melee reach among the actor's weapons, in feet (5 when it has none: an unarmed strike).
int npcMeleeReachFt(const BattleMap& bm, int idx)
{
    int ft = 5;
    for (const Weapon& w : bm.getAgentWeapons(idx))
        if (!w.is_shield && !w.name.empty() && w.type == WeaponType::Melee) ft = std::max(ft, w.reach_ft);
    return ft;
}

// The longest ranged-weapon normal range, in feet (0 when it has none).
int npcRangedWeaponFt(const BattleMap& bm, int idx)
{
    int ft = 0;
    for (const Weapon& w : bm.getAgentWeapons(idx))
        if (!w.is_shield && !w.name.empty() && w.type != WeaponType::Melee) ft = std::max(ft, w.normal_range_ft);
    return ft;
}

// True when the actor holds a Club or Quarterstaff (the weapon Shillelagh imbues; the same test the
// spell's effect applies in executeSpell).
bool npcHoldsShillelaghWeapon(const BattleMap& bm, int idx)
{
    for (const Weapon& w : bm.getAgentWeapons(idx)) {
        if (w.type != WeaponType::Melee) continue;
        std::string n = w.name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
        const bool club = n == "club" || (n.find("club") != std::string::npos && n.find("greatclub") == std::string::npos);
        if (club || n.find("quarterstaff") != std::string::npos) return true;
    }
    return false;
}

int resourceLeft(const Agent::Stats& s, const char* name)
{
    const Resource* r = s.getResource(name);
    return r ? r->current : 0;
}

// The Action-cost self-aura spells a Buff candidate can cast (S6): the ones the engine gives an effect.
constexpr const char* kNpcSelfBuffSpells[] = {"Crusader's Mantle", "Holy Aura", "Globe of Invulnerability"};

bool npcIsSelfBuffSpell(const Spell& sp) noexcept
{
    if (sp.casting_time != Spell::Action) return false;
    for (const char* name : kNpcSelfBuffSpells)
        if (sp.name == name) return true;
    return false;
}

const char* npcBuffFeatureName(int f) noexcept
{
    switch (static_cast<NpcBuffFeature>(f)) {
        case NpcBuffFeature::CoronaOfLight:       return "Corona of Light";
        case NpcBuffFeature::ElementalAttunement: return "Elemental Attunement";
        case NpcBuffFeature::PsychicVeil:         return "Psychic Veil";
    }
    return "?";
}

// The longest reach the actor can bring to bear from where it stands without moving: its ranged
// weapons' normal range and its castable spells' range (0 when it has neither).
int npcLongestRangeFt(const CombatEngine& eng, const BattleMap& bm, int idx)
{
    int ft = npcRangedWeaponFt(bm, idx);
    const auto spells = bm.getAgentSpells(idx);
    for (int si : eng.availableCastableSpells(bm, idx))
        ft = std::max(ft, eng.effectiveSpellRange(bm, idx, spells[static_cast<std::size_t>(si)]));
    return ft;
}

} // namespace

bool CombatEngine::npcMeleeImminent(const BattleMap& bm, int agent_idx, int extra_move_ft) const
{
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const Agent* a = me.agent.get();
    const MovementType mt = npcMovementType(bm, agent_idx);
    const int moveFt = (mt == MovementType::Fly  ? a->getFlyRemaining()
                      : mt == MovementType::Swim ? a->getSwimRemaining()
                                                 : a->getWalkRemaining()) + extra_move_ft;
    const int reachCells = std::max(1, npcMeleeReachFt(bm, agent_idx) / 5) + std::max(0, moveFt) / 5;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        if (footprintDistance(me.origin, a->getSize(), e.origin, e.agent->getSize()) <= reachCells) return true;
    }
    return false;
}

bool CombatEngine::npcRangedImminent(const BattleMap& bm, int agent_idx, int range_ft) const
{
    if (range_ft <= 0) return false;
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const int ms = me.agent->getSize();
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        const int es = e.agent->getSize();
        if (footprintDistance(me.origin, ms, e.origin, es) * 5 > range_ft) continue;
        if (bm.hasLineOfSight(me.origin, ms, e.origin, es)) return true;
    }
    return false;
}

FlowStatus CombatEngine::runNpcBuffPhase(BattleMap& bm, int agent_idx)
{
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;

    {
        const auto c = bm.getAgentConditions(agent_idx);
        if (c.incapacitated || c.paralyzed || c.stunned || c.petrified || c.unconscious || c.dead)
            return FlowStatus::Completed;
    }
    NpcDecision& d = npc_.lastDecision();
    const std::string me = agentName(bm, agent_idx);
    const auto record = [&](const std::string& name, int target, const std::string& line) {
        d.buffs.push_back(NpcBuffRecord{name, target});
        log_("NPC {}", line);
        recordNpcAnnounce(agent_idx, target, line);
    };

    // What "imminent" means for a buff that isn't melee-only or a mark: an enemy within move + melee
    // reach, or within range and sight of the actor's longest ranged weapon or castable spell.
    const int longRangeFt = npcLongestRangeFt(*this, bm, agent_idx);
    const bool meleeSoon = npcMeleeImminent(bm, agent_idx);
    const bool fightSoon = meleeSoon || npcRangedImminent(bm, agent_idx, longRangeFt);
    if (!fightSoon) return FlowStatus::Completed;   // nothing is imminent for any buff (marks need range too)

    // ── Free buffs (A3): no bonus action, outside the one-buff limit ──
    {
        const Agent::Stats s = bm.getAgentStats(agent_idx);
        if (s.hasClass(CharacterClass::Sorcerer) && s.sorcerer_subclass == SorcererSubclass::WildMagicPath &&
            s.classLevel(CharacterClass::Sorcerer) >= 3 && resourceLeft(s, "Tides of Chaos") > 0 &&
            activateTidesOfChaos(bm, agent_idx))
            record("Tides of Chaos", -1, std::format("{} calls on the Tides of Chaos!", me));
    }

    // ── The one bonus-action buff ──
    if (!hasBonusAction(bm, agent_idx)) return FlowStatus::Completed;

    // S4: Level 4 spends the bonus action on a bonus-action heal → the buff waits.
    const bool healTurn = d.strategy == NpcAutomationStrategy::PreferHeal ||
                          (d.has_macro && d.macro.kind == NpcMacroKind::Heal);
    if (healTurn) {
        const NpcCastPlan hp = d.has_macro ? npcForcedCastPlan(bm, agent_idx, d.macro) : npcPlanHealCast(bm, agent_idx);
        const auto& spells = agents[static_cast<std::size_t>(agent_idx)].spells;
        if (hp.spell_idx >= 0 && spells[static_cast<std::size_t>(hp.spell_idx)].casting_time == Spell::BonusAction)
            return FlowStatus::Completed;
    }
    // S4: a Cunning Action Dash that is what brings an enemy into reach this turn keeps the bonus action.
    if (bm.getAgentStats(agent_idx).has_cunning_action && !meleeSoon) {
        const Agent::Stats s = bm.getAgentStats(agent_idx);
        const MovementType mt = npcMovementType(bm, agent_idx);
        const int dashFt = mt == MovementType::Fly ? s.speed_fly : mt == MovementType::Swim ? s.speed_swim : s.speed_walk;
        const bool rangedTurn = d.strategy == NpcAutomationStrategy::PreferRange ||
                                d.strategy == NpcAutomationStrategy::PreferHide ||
                                (d.has_macro && (d.macro.kind == NpcMacroKind::Kite || d.macro.kind == NpcMacroKind::Hide));
        const bool inReachNow = rangedTurn && npcRangedImminent(bm, agent_idx, npcRangedWeaponFt(bm, agent_idx));
        if (!inReachNow && npcMeleeImminent(bm, agent_idx, dashFt)) return FlowStatus::Completed;
    }

    const Agent::Stats s = bm.getAgentStats(agent_idx);
    const auto cond = bm.getAgentConditions(agent_idx);

    // 1) Class rage / form / transformation (S4's first rung). Each activate* charges its own bonus
    //    action (A2) and returns false without spending anything when it can't run.
    if (meleeSoon && !cond.raging && resourceLeft(s, "Rage") > 0 && activateRage(bm, agent_idx)) {
        record("Rage", -1, std::format("{} rages!", me));
        if (activateRageOfTheGods(bm, agent_idx))   // Zealot L14: rides on Rage, no cost of its own
            record("Rage of the Gods", -1, std::format("{} takes the form of a divine warrior!", me));
        return FlowStatus::Completed;
    }
    if (s.hasClass(CharacterClass::Druid) && s.druid_circle == CircleOfStars &&
        s.classLevel(CharacterClass::Druid) >= 3 && !s.starry_form_active && resourceLeft(s, "Wild Shape") > 0 &&
        activateStarryForm(bm, agent_idx, 3)) {   // Dragon: a concentration-save floor (Archer/Chalice need bonus actions it won't take)
        record("Starry Form", -1, std::format("{} takes on a Starry Form (Dragon)!", me));
        return FlowStatus::Completed;
    }
    if (s.hasClass(CharacterClass::Druid) && s.druid_circle == CircleOfSea &&
        s.classLevel(CharacterClass::Druid) >= 3 && !s.wrath_of_sea_active && resourceLeft(s, "Wild Shape") > 0 &&
        activateWrathOfSea(bm, agent_idx)) {
        record("Wrath of the Sea", -1, std::format("{} calls up the Wrath of the Sea!", me));
        return FlowStatus::Completed;
    }
    if (canCelestialRevelation(bm, agent_idx) &&
        startCelestialRevelation(bm, agent_idx, kCelestialFormInnerRadiance)) {   // no flight (A4)
        record("Celestial Revelation", -1, std::format("{} reveals its celestial nature!", me));
        return FlowStatus::Completed;
    }
    const int paladinLvl = s.classLevel(CharacterClass::Paladin);
    if (paladinLvl >= 20 && s.paladin_oath == OathOfVengeancePath && s.avenging_angel_turns <= 0 &&
        resourceLeft(s, "Avenging Angel") > 0 && activateAvengingAngel(bm, agent_idx)) {
        record("Avenging Angel", -1, std::format("{} becomes an Avenging Angel!", me));
        return FlowStatus::Completed;
    }
    if (paladinLvl >= 20 && s.paladin_oath == OathOfAncientsPath && s.elder_champion_turns <= 0 &&
        resourceLeft(s, "Elder Champion") > 0 && activateElderChampion(bm, agent_idx)) {
        record("Elder Champion", -1, std::format("{} becomes an Elder Champion!", me));
        return FlowStatus::Completed;
    }
    if (paladinLvl >= 20 && s.paladin_oath == OathOfGloryPath && s.living_legend_turns <= 0 &&
        resourceLeft(s, "Living Legend") > 0 && activateLivingLegend(bm, agent_idx)) {
        record("Living Legend", -1, std::format("{} becomes a Living Legend!", me));
        return FlowStatus::Completed;
    }
    const int sorcLvl = s.classLevel(CharacterClass::Sorcerer);
    if (sorcLvl >= 14 && s.sorcerer_subclass == SorcererSubclass::ClockworkPath && s.trance_of_order_turns <= 0 &&
        resourceLeft(s, "Trance of Order") > 0 && activateTranceOfOrder(bm, agent_idx)) {
        record("Trance of Order", -1, std::format("{} enters a Trance of Order!", me));
        return FlowStatus::Completed;
    }
    if (sorcLvl >= 1 && s.innate_sorcery_turns <= 0 && resourceLeft(s, "Innate Sorcery") > 0 &&
        activateInnateSorcery(bm, agent_idx)) {
        record("Innate Sorcery", -1, std::format("{} unleashes Innate Sorcery!", me));
        return FlowStatus::Completed;
    }

    // 2) and 3) The bonus-action spell buffs: weapon buff (Shillelagh), then target mark (Hunter's Mark,
    //    Hex). Found among the castable spells by name, with a Bonus Action casting time (A1: Hex).
    const auto& spells   = agents[static_cast<std::size_t>(agent_idx)].spells;
    const auto  castable = npcCastableSpells(bm, agent_idx);
    const auto  findSpell = [&](const char* name) {
        for (int si : castable) {
            const Spell& sp = spells[static_cast<std::size_t>(si)];
            if (sp.name == name && sp.casting_time == Spell::BonusAction) return si;
        }
        return -1;
    };
    const auto castBuff = [&](int si, int target, const std::string& line) -> FlowStatus {
        (void)spendBonusAction(bm, agent_idx);   // paid before beginCast, so a parked cast never repays
        record(spells[static_cast<std::size_t>(si)].name, target, line);
        SpellAction cast;
        cast.caster_idx     = agent_idx;
        cast.spell_idx      = si;
        cast.slot_level     = npcCastSlotLevel(bm, agent_idx, si);
        cast.target_indices = {target >= 0 ? target : agent_idx};
        const Cell aim      = agents[static_cast<std::size_t>(cast.target_indices.front())].origin;
        cast.aoe_col        = aim.col;
        cast.aoe_row        = aim.row;
        return beginCast(bm, cast);   // AwaitingDecision → runNpcTurn parks the turn on it
    };

    if (meleeSoon && s.shillelagh_turns <= 0 && npcHoldsShillelaghWeapon(bm, agent_idx)) {
        if (const int si = findSpell("Shillelagh"); si >= 0)
            return castBuff(si, -1, std::format("{} casts Shillelagh!", me));
    }

    // A macro-action spell that needs concentration (a Buff, or BT4's scripted Hold Monster / Darkness) ends
    // any mark cast now: skip the mark.
    const bool buffMacroConcentrates = d.has_macro && d.macro.spell_idx >= 0 &&
        (d.strategy == NpcAutomationStrategy::Policy || d.macro.kind == NpcMacroKind::Buff) &&
        static_cast<std::size_t>(d.macro.spell_idx) < spells.size() &&
        spells[static_cast<std::size_t>(d.macro.spell_idx)].requires_concentration;
    if (!npcHoldsConcentration(bm, agent_idx) && !buffMacroConcentrates) {
        // The mark goes on the creature the turn is about to fight: the macro's target when the policy
        // named one, else the target the decided strategy's own priority would pick.
        int target = -1;
        if (d.has_macro && d.macro.target_agent >= 0 && npcAttackable(bm, agent_idx, d.macro.target_agent))
            target = d.macro.target_agent;
        if (target < 0) {
            const bool caster  = d.strategy == NpcAutomationStrategy::PreferTargetCaster;
            const bool lowest  = d.strategy == NpcAutomationStrategy::PreferRange ||
                                 d.strategy == NpcAutomationStrategy::PreferHide;
            target = npcSelectTarget(bm, agent_idx, caster,
                                     lowest ? NpcTargetPriority::LowestHp : NpcTargetPriority::Nearest);
        }
        if (target >= 0) {
            const PlacedAgent& pa = agents[static_cast<std::size_t>(agent_idx)];
            const PlacedAgent& tp = agents[static_cast<std::size_t>(target)];
            for (const char* name : {"Hunter's Mark", "Hex"}) {
                const int si = findSpell(name);
                if (si < 0) continue;
                const int rangeFt = effectiveSpellRange(bm, agent_idx, spells[static_cast<std::size_t>(si)]);
                if (footprintDistance(pa.origin, pa.agent->getSize(), tp.origin, tp.agent->getSize()) * 5 > rangeFt)
                    continue;
                if (!bm.hasLineOfSight(pa.origin, pa.agent->getSize(), tp.origin, tp.agent->getSize())) continue;
                return castBuff(si, target, std::format("{} casts {} on {}!", me, name, agentName(bm, target)));
            }
        }
    }
    return FlowStatus::Completed;
}

void CombatEngine::npcAttackActionBuffs(BattleMap& bm, int agent_idx, int target_idx, int weapon_idx)
{
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n || target_idx < 0 || target_idx >= n) return;
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    if (s.lacksClass(CharacterClass::Paladin) || resourceLeft(s, "Channel Oath") <= 0) return;
    NpcDecision& d = npc_.lastDecision();
    const std::string me = agentName(bm, agent_idx);

    // Sacred Weapon (Devotion): imbue the melee weapon about to swing, unless it's already glowing.
    if (s.paladin_oath == OathOfDevotionPath && s.sacred_weapon_turns <= 0) {
        const auto ws = bm.getAgentWeapons(agent_idx);
        if (weapon_idx >= 0 && weapon_idx < static_cast<int>(ws.size()) &&
            ws[static_cast<std::size_t>(weapon_idx)].type == WeaponType::Melee &&
            activateSacredWeapon(bm, agent_idx) >= 0) {
            d.buffs.push_back(NpcBuffRecord{"Sacred Weapon", -1});
            recordNpcAnnounce(agent_idx, -1, std::format("{} raises a Sacred Weapon!", me));
        }
        return;
    }
    // Vow of Enmity (Vengeance): swear it on this target, unless a vow on a standing creature is running.
    if (s.paladin_oath == OathOfVengeancePath) {
        const int vowed = s.vow_of_enmity_target;
        const bool running = s.vow_of_enmity_turns > 0 && vowed >= 0 && vowed < n &&
                             !agents[static_cast<std::size_t>(vowed)].removed_from_play &&
                             bm.getAgentStats(vowed).hp_cur > 0;
        if (running) return;
        const PlacedAgent& pa = agents[static_cast<std::size_t>(agent_idx)];
        const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
        if (footprintDistance(pa.origin, pa.agent->getSize(), tp.origin, tp.agent->getSize()) * 5 > 30) return;
        if (activateVowOfEnmity(bm, agent_idx, target_idx)) {
            d.buffs.push_back(NpcBuffRecord{"Vow of Enmity", target_idx});
            recordNpcAnnounce(agent_idx, target_idx,
                              std::format("{} swears a Vow of Enmity against {}!", me, agentName(bm, target_idx)));
        }
    }
}

// ── The Buff macro-action (S6, S7) ───────────────────────────────────────────

bool CombatEngine::npcFightImminentFullMove(const BattleMap& bm, int agent_idx) const
{
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const int ms = me.agent->getSize();
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    const MovementType mt = npcMovementType(bm, agent_idx);
    const int moveFt = mt == MovementType::Fly ? s.speed_fly : mt == MovementType::Swim ? s.speed_swim : s.speed_walk;
    const int reachCells = std::max(1, npcMeleeReachFt(bm, agent_idx) / 5) + std::max(0, moveFt) / 5;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        if (footprintDistance(me.origin, ms, e.origin, e.agent->getSize()) <= reachCells) return true;
    }
    return npcRangedImminent(bm, agent_idx, npcLongestRangeFt(*this, bm, agent_idx));
}

void CombatEngine::npcAppendBuffCandidates(const BattleMap& bm, int agent_idx, std::vector<NpcMacroAction>& out) const
{
    const auto& agents = bm.placedAgents();
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const auto add = [&](int spell, int feature) {
        NpcMacroAction a;
        a.kind         = NpcMacroKind::Buff;
        a.target_agent = agent_idx;   // every Buff so far is on the actor itself
        a.target_cell  = me.origin;
        a.spell_idx    = spell;
        a.feature      = feature;
        a.legal        = npcBuffCandidateLegal(bm, agent_idx, a);
        out.push_back(a);
    };
    for (int si : npcCastableSpells(bm, agent_idx))
        if (npcIsSelfBuffSpell(me.spells[static_cast<std::size_t>(si)])) add(si, -1);

    // A feature candidate is listed when the actor has the feature at all; legality is its cost and state.
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    if (s.hasClass(CharacterClass::Cleric) && s.cleric_subclass == LightDomain &&
        s.classLevel(CharacterClass::Cleric) >= 17)
        add(-1, static_cast<int>(NpcBuffFeature::CoronaOfLight));
    if (s.hasClass(CharacterClass::Monk) && s.monk_subclass == WarriorOfFourElementsPath &&
        s.classLevel(CharacterClass::Monk) >= 3)
        add(-1, static_cast<int>(NpcBuffFeature::ElementalAttunement));
    if (s.hasClass(CharacterClass::Rogue) && s.rogue_subclass == SoulknifePath &&
        s.classLevel(CharacterClass::Rogue) >= 13)
        add(-1, static_cast<int>(NpcBuffFeature::PsychicVeil));
}

bool CombatEngine::npcBuffCandidateLegal(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const
{
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    if (a.kind != NpcMacroKind::Buff || agent_idx < 0 || agent_idx >= n) return false;
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    if (a.spell_idx >= 0) {
        if (static_cast<std::size_t>(a.spell_idx) >= me.spells.size()) return false;
        const Spell& sp = me.spells[static_cast<std::size_t>(a.spell_idx)];
        if (!npcIsSelfBuffSpell(sp)) return false;
        const auto castable = npcCastableSpells(bm, agent_idx);
        if (std::find(castable.begin(), castable.end(), a.spell_idx) == castable.end()) return false;
        // Not active / concentration (S3): every listed aura concentrates, so holding any concentration
        // (this aura included) blocks it — the planners never drop a live effect.
        if (sp.requires_concentration && npcHoldsConcentration(bm, agent_idx)) return false;
        return true;
    }
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    const auto c = bm.getAgentConditions(agent_idx);
    switch (static_cast<NpcBuffFeature>(a.feature)) {
        case NpcBuffFeature::CoronaOfLight:
            return s.cleric_subclass == LightDomain && s.classLevel(CharacterClass::Cleric) >= 17 &&
                   s.corona_of_light_turns <= 0;
        case NpcBuffFeature::ElementalAttunement:
            return s.monk_subclass == WarriorOfFourElementsPath && s.classLevel(CharacterClass::Monk) >= 3 &&
                   !c.elemental_attunement_active && resourceLeft(s, "Focus Points") > 0;
        case NpcBuffFeature::PsychicVeil:   // its own use only, never a Psionic Energy die (as the buff phase)
            return s.rogue_subclass == SoulknifePath && s.classLevel(CharacterClass::Rogue) >= 13 &&
                   !c.invisible && resourceLeft(s, "Psychic Veil") > 0;
    }
    return false;
}

bool CombatEngine::npcLevel4BuffPick(const BattleMap& bm, int agent_idx, NpcAutomationStrategy strategy,
                                     NpcMacroAction& out) const
{
    const auto& agents = bm.placedAgents();
    const int   n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return false;
    if (strategy == NpcAutomationStrategy::PreferHeal || strategy == NpcAutomationStrategy::NoOp) return false;

    std::vector<NpcMacroAction> cands;
    npcAppendBuffCandidates(bm, agent_idx, cands);
    const auto& spells = agents[static_cast<std::size_t>(agent_idx)].spells;
    int best = -1, bestRank = -1;
    for (int i = 0; i < static_cast<int>(cands.size()); ++i) {
        const NpcMacroAction& c = cands[static_cast<std::size_t>(i)];
        if (!c.legal) continue;
        // Highest spell level first; the features rank below every spell, in their listed order.
        const int rank = c.spell_idx >= 0 ? 100 + spells[static_cast<std::size_t>(c.spell_idx)].level : 0;
        if (rank > bestRank) { bestRank = rank; best = i; }
    }
    if (best < 0) return false;

    // No enemy adjacent yet, and the fight is a full move (or a shot) away.
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
        if (footprintDistance(me.origin, me.agent->getSize(), e.origin, e.agent->getSize()) <= 1) return false;
    }
    if (!npcFightImminentFullMove(bm, agent_idx)) return false;

    // The same candidate availableMacroActions lists, legality and canAct included.
    for (const NpcMacroAction& a : availableMacroActions(bm, agent_idx))
        if (a.kind == NpcMacroKind::Buff && a.legal && a.spell_idx == cands[static_cast<std::size_t>(best)].spell_idx &&
            a.feature == cands[static_cast<std::size_t>(best)].feature) {
            out = a;
            return true;
        }
    return false;
}

std::string CombatEngine::npcBuffCandidateName(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const
{
    if (a.spell_idx >= 0) {
        const auto spells = bm.getAgentSpells(agent_idx);
        if (static_cast<std::size_t>(a.spell_idx) < spells.size()) return spells[static_cast<std::size_t>(a.spell_idx)].name;
        return "?";
    }
    return npcBuffFeatureName(a.feature);
}

FlowStatus CombatEngine::runBuffMacroTurn(BattleMap& bm, int agent_idx, const NpcMacroAction& a)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;
    NpcTurnState& st = npc_.turn();
    const std::string me = agentName(bm, agent_idx);

    bool buffed = false;
    if (st.active && st.agent_idx == agent_idx) {
        if (st.flee_move_launched) {              // the closing move parked on an OA and has resolved
            st = NpcTurnState{};
            return FlowStatus::Completed;
        }
        if (!st.cast_launched)                    // the fallback weapon turn parked: resume it
            return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});
        buffed = true;                            // the buff's cast parked and has resolved: now move
    }

    if (!buffed) {
        st = NpcTurnState{};
        st.active    = true;
        st.agent_idx = agent_idx;
        npcSeedTurnMovement(bm, agent_idx);       // skipped when runNpcTurn seeded it before the buff phase

        if (!npcBuffCandidateLegal(bm, agent_idx, a)) {
            // The buff went (the buff phase took the concentration, a parked window spent the slot): fight
            // with the Action instead, keeping the movement already seeded (a resumed weapon turn).
            st.phase = NpcTurnState::PickAndMove;
            return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});
        }
        st.phase         = NpcTurnState::Done;
        st.cast_launched = true;                  // set BEFORE the cast: a park → resume moves, never re-buffs
        const std::string name = npcBuffCandidateName(bm, agent_idx, a);
        if (a.spell_idx >= 0) {
            log_("NPC {} casts {}", me, name);
            recordNpcAnnounce(agent_idx, -1, std::format("{} casts {}!", me, name));
            SpellAction cast;
            cast.caster_idx     = agent_idx;
            cast.spell_idx      = a.spell_idx;
            cast.slot_level     = npcCastSlotLevel(bm, agent_idx, a.spell_idx);
            cast.target_indices = {agent_idx};
            const Cell o        = bm.placedAgents()[static_cast<std::size_t>(agent_idx)].origin;
            cast.aoe_col        = o.col;
            cast.aoe_row        = o.row;
            if (beginCast(bm, cast) == FlowStatus::AwaitingDecision) return FlowStatus::AwaitingDecision;
        } else {
            bool ok = false;
            switch (static_cast<NpcBuffFeature>(a.feature)) {
                case NpcBuffFeature::CoronaOfLight:
                    ok = activateCoronaOfLight(bm, agent_idx);
                    break;
                case NpcBuffFeature::ElementalAttunement: {
                    // The element the nearest enemy takes the most from (Fire on a tie).
                    int element = Fire;
                    const int foe = npcSelectTarget(bm, agent_idx);
                    if (foe >= 0) {
                        const auto mult = bm.getAgentStats(foe).magic_damage_multipliers;
                        float bestMult = -1.0f;
                        for (int e : {Fire, Cold, Lightning, Acid, Thunder})
                            if (mult[static_cast<std::size_t>(e)] > bestMult) {
                                bestMult = mult[static_cast<std::size_t>(e)];
                                element  = e;
                            }
                    }
                    ok = activateElementalAttunement(bm, agent_idx, element);
                    break;
                }
                case NpcBuffFeature::PsychicVeil:
                    ok = activatePsychicVeil(bm, agent_idx);
                    break;
            }
            if (ok) {
                log_("NPC {} uses {}", me, name);
                recordNpcAnnounce(agent_idx, -1, std::format("{} uses {}!", me, name));
            }
        }
    }

    // Close in with the remaining speed (S6/S7: buffing never stops the advance). A ranged actor with an
    // enemy already in range and sight holds its ground.
    if (npcRangedImminent(bm, agent_idx, npcLongestRangeFt(*this, bm, agent_idx)) &&
        npcClassifyRole(bm, agent_idx) != NpcRole::Melee) {
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }
    const int foe = npcSelectTarget(bm, agent_idx);
    Cell dest{};
    const Cell origin = bm.placedAgents()[static_cast<std::size_t>(agent_idx)].origin;
    if (foe >= 0 && npcFindApproachCell(bm, agent_idx, foe, dest) && dest != origin) {
        st.flee_move_launched = true;             // set BEFORE beginMove: a park → resume ends the turn
        log_("NPC {} closes on {}", me, agentName(bm, foe));
        if (beginMove(bm, agent_idx, dest, npcMovementType(bm, agent_idx)) == FlowStatus::AwaitingDecision)
            return FlowStatus::AwaitingDecision;
    }
    st = NpcTurnState{};
    return FlowStatus::Completed;
}

} // namespace rpg
