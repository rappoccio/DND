// ─────────────────────────────────────────────────────────────────────────────
//  combat_turn.cpp  –  CombatEngine turn flow & initiative
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  The turn-flow half of the action economy: initiative, per-turn start/end
//  bookkeeping (death saves, condition saves, movement-budget seeding, begin/end
//  spell effects), round execution, and standalone death saves.
//  Sections:
//    · Initiative      — rollInitiative
//    · Turn start/end  — beginTurn, endTurn
//    · Round execution — runRound
//    · Death saves     — rollDeathSave
//
#include "combat.hpp"
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace rpg {

// Gloom Stalker Ambusher's Leap: the +10 ft walk an NPC driver's own movement seed adds on the first
// turn of combat (beginTurn sets the flag; the engine and GUI budgets add it themselves).
static int ambushersLeapFt(const BattleMap& bm, int agent_idx)
{
    return bm.getAgentConditions(agent_idx).ambushers_leap ? 10 : 0;
}


namespace {
    // File-local damage-type name for DoT log lines (combat_attack.cpp's magicDamageName
    // lives in its own anonymous namespace and is not visible in this TU).
    const char* dotDamageName(MagicDamage_t t) noexcept {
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
}

// ─────────────────────────────────────────────────────────────────────────────
//  Initiative
// ─────────────────────────────────────────────────────────────────────────────

int CombatEngine::rollInitiativeD20(const BattleMap& bm, int agent_idx, const Agent::Stats& s)
{
    auto& armed = ctx_.tides_on_initiative_;
    const auto it = std::find(armed.begin(), armed.end(), agent_idx);
    const bool tides = it != armed.end();
    if (tides) {
        armed.erase(it);
        log_("{} uses Tides of Chaos on Initiative", agentName(bm, agent_idx));
    }
    // Roll Initiative at Advantage: Feral Instinct (Barbarian L7), Assassinate (Assassin Rogue
    // L3+) or Tides of Chaos. Advantage does not stack, so any of them is one extra d20.
    const bool feral = s.hasClass(CharacterClass::Barbarian) && s.classLevel(CharacterClass::Barbarian) >= 7;
    const bool assassin = s.hasClass(CharacterClass::Rogue) &&
                          s.rogue_subclass == AssassinPath && s.classLevel(CharacterClass::Rogue) >= 3;
    // The encounter record (Step 5d): the Initiative roll, with its named pieces.
    RecRollScope rec_roll(*ctx_.rec_, "initiative", agent_idx, -1, "Initiative");
    if (rec_roll.get()) {
        if (tides)    ctx_.rec_->advSource(+1, "Tides of Chaos");
        if (feral)    ctx_.rec_->advSource(+1, "Feral Instinct");
        if (assassin) ctx_.rec_->advSource(+1, "Assassinate");
    }
    const int d20 = d20Test(s.hasLuck(), tides || feral || assassin, false, agentName(bm, agent_idx));   // Halfling Luck (D10)
    if (rec_roll.get()) {
        const int items = rules::carriedItemBonuses(bm.placedAgents()[static_cast<std::size_t>(agent_idx)]).initiative;
        rec_roll.modifier("initiative", s.initiativeModifier());
        rec_roll.modifier("items", items);
        rec_roll.d20(d20 + s.initiativeModifier() + items, 0, "");
    }
    return d20;
}

std::vector<InitiativeEntry> CombatEngine::rollInitiative(const BattleMap& bm)
{
    auto agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());

    std::vector<InitiativeEntry> entries;
    entries.reserve(static_cast<std::size_t>(n));

    for (int i = 0; i < n; ++i) {
        if (agents[static_cast<std::size_t>(i)].on_deck) continue;  // reserve: deployed later by the DM
        const Agent::Stats& s = bm.getAgentStats(i);
        if (s.hp_cur <= 0) continue;   // dead / incapacitated before combat starts

        InitiativeEntry e;
        e.agent_idx = i;
        e.d20 = rollInitiativeD20(bm, i, s);
        e.modifier  = s.initiativeModifier()
                    + rules::carriedItemBonuses(agents[static_cast<std::size_t>(i)]).initiative;  // M1
        e.total     = e.d20 + e.modifier;
        entries.push_back(e);
    }

    // Sort descending: total first, then modifier (higher DEX breaks ties),
    // then agent_idx ascending (stable, deterministic final tiebreaker).
    std::sort(entries.begin(), entries.end(), [](const InitiativeEntry& a,
                                                  const InitiativeEntry& b) {
        if (a.total    != b.total)    return a.total    > b.total;
        if (a.modifier != b.modifier) return a.modifier > b.modifier;
        return a.agent_idx < b.agent_idx;
    });

    return entries;
}

// Roll a single Initiative entry for one agent. Used when the DM deploys an on-deck
// reinforcement group mid-combat: every member of a spawn shares one roll (the
// "same type → same initiative" rule), so the GUI rolls once via this and copies the
// total onto each member. Mirrors the per-agent logic in rollInitiative (Feral
// Instinct advantage, Diviner-aware roll()).
InitiativeEntry CombatEngine::rollInitiativeFor(const BattleMap& bm, int agent_idx)
{
    InitiativeEntry e;
    e.agent_idx = agent_idx;
    const auto agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return e;
    Agent::Stats s = bm.getAgentStats(agent_idx);
    e.d20 = rollInitiativeD20(bm, agent_idx, s);
    e.modifier = s.initiativeModifier()
               + rules::carriedItemBonuses(agents[static_cast<std::size_t>(agent_idx)]).initiative;  // M1
    e.total    = e.d20 + e.modifier;

    // ── Boon of Fate (epic boon): refresh the once-per-combat use at initiative ─
    // ("reset at initiative", independent of the short/long-rest recharge).
    if (s.hasFeat("Boon of Fate") && s.boon_of_fate_used) {
      s.boon_of_fate_used = false;
      const_cast<BattleMap&>(bm).setAgentStats(agent_idx, s);
    }

    // ── Monk L15 Perfect Focus: regain focus on initiative if below max ────────
    if (s.hasClass(CharacterClass::Monk) && s.classLevel(CharacterClass::Monk) >= 15) {
      auto fp_res = s.resources.find("Focus Points");
      if (fp_res != s.resources.end() && fp_res->second.current < fp_res->second.max) {
        int regain = 1;  // Regain 1 Focus Point
        fp_res->second.current = std::min(fp_res->second.max, fp_res->second.current + regain);
        s.resources["Focus Points"] = fp_res->second;
        const_cast<BattleMap&>(bm).setAgentStats(agent_idx, s);
        log_("{} regains 1 Focus Point (Perfect Focus)", agentName(bm, agent_idx));
      }
    }

    return e;
}

// Alert (Origin feat) — Initiative Swap: exchange the Initiative totals of two agents
// (e.g. the Alert character and a willing ally) and re-sort the order. No-op if either
// agent_idx is missing from `order` or the two indices are equal.
std::vector<InitiativeEntry> CombatEngine::swapInitiative(std::vector<InitiativeEntry> order,
                                                          int agent_a, int agent_b) const
{
    if (agent_a == agent_b) return order;
    InitiativeEntry* ea = nullptr;
    InitiativeEntry* eb = nullptr;
    for (auto& e : order) {
        if (e.agent_idx == agent_a) ea = &e;
        if (e.agent_idx == agent_b) eb = &e;
    }
    if (!ea || !eb) return order;
    // Swap the rolled Initiative (total + its d20 component) so the two agents trade
    // turn-order slots. The DEX modifier stays with each agent (used only as a tiebreaker).
    std::swap(ea->total, eb->total);
    std::swap(ea->d20,   eb->d20);
    std::sort(order.begin(), order.end(), [](const InitiativeEntry& a,
                                             const InitiativeEntry& b) {
        if (a.total    != b.total)    return a.total    > b.total;
        if (a.modifier != b.modifier) return a.modifier > b.modifier;
        return a.agent_idx < b.agent_idx;
    });
    return order;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Turn start / end
// ─────────────────────────────────────────────────────────────────────────────

TurnStartResult CombatEngine::beginTurn(BattleMap& bm, int agent_idx) noexcept
{
    TurnStartResult result;

    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return result;
    // Mental Prison (T7.5): a backstop for a prisoner moved out of its cell by a path no hook saw.
    checkMentalPrisons(bm);

    // New turn: advance the counter used for persistent-zone "once per turn" dedup.
    ++ctx_.turnCounter_;
    ctx_.turn_agent_idx_ = agent_idx;
    // Encounter record (Step 5d): a new turn, and its start-of-turn upkeep as one Free segment.
    ctx_.rec_->beginTurn(agent_idx);
    ctx_.rec_->beginSegment("Free", agent_idx, "Start of turn");

    // A spell's weapon damage rider (RAVENLOFT M5) counts down at its holder's turn start.
    if (Agent::Stats rs = bm.getAgentStats(agent_idx); rs.weapon_rider_turns > 0) {
        if (--rs.weapon_rider_turns == 0) {
            rs.weapon_rider_dice = 0;
            log_("{}'s weapon rider ends", agentName(bm, agent_idx));
        }
        bm.setAgentStats(agent_idx, rs);
    }

    // Shillelagh (SP2, D4): 1 minute, counted down at its holder's turn start.
    if (Agent::Stats ss = bm.getAgentStats(agent_idx); ss.shillelagh_turns > 0) {
        if (--ss.shillelagh_turns == 0) {
            log_("{}'s Shillelagh ends", agentName(bm, agent_idx));
            ss.shillelagh_weapon.clear();
        }
        bm.setAgentStats(agent_idx, ss);
    }

    // Absorb Elements (SP2, D5): the Resistance lasts until the start of this turn, and the stored
    // melee rider becomes usable for this turn only.
    if (Agent::Conditions ae = bm.getAgentConditions(agent_idx);
        ae.absorb_resist_type >= 0 || (ae.absorb_rider_dice > 0 && !ae.absorb_rider_armed)) {
        ae.absorb_resist_type = -1;
        if (ae.absorb_rider_dice > 0) ae.absorb_rider_armed = true;
        bm.setAgentConditions(agent_idx, ae);
    }

    // Dragonborn Draconic Flight (SP5, D8): counts down one per round at its owner's turn start,
    // and lapses on Incapacitated.
    if (Agent::Stats fs = bm.getAgentStats(agent_idx); fs.draconic_flight_rounds > 0) {
        const bool incap = bm.getAgentConditions(agent_idx).incapacitated;
        if (incap || fs.draconic_flight_rounds == 1) {
            fs.endDraconicFlight();
            log_("{}'s Draconic Flight ends{}", agentName(bm, agent_idx), incap ? " (Incapacitated)" : "");
        } else {
            --fs.draconic_flight_rounds;
        }
        bm.setAgentStats(agent_idx, fs);
    }

    // Goliath Large Form (SP6, D6): counts down one per round at its owner's turn start.
    if (const Agent::Stats ls = bm.getAgentStats(agent_idx); ls.large_form_rounds > 0) {
        if (ls.large_form_rounds == 1) {
            endLargeForm(bm, agent_idx, ": 10 minutes are up");
        } else {
            Agent::Stats dec = ls;
            --dec.large_form_rounds;
            bm.setAgentStats(agent_idx, dec);
        }
    }

    // Aasimar Celestial Revelation (MS5, D6): counts down one per round at its owner's turn start.
    // Incapacitated does not end it (RAW).
    if (const Agent::Stats cs = bm.getAgentStats(agent_idx); cs.celestial_revelation_rounds > 0) {
        if (cs.celestial_revelation_rounds == 1) {
            endCelestialRevelation(bm, agent_idx, ": 1 minute is up");
        } else {
            Agent::Stats dec = cs;
            --dec.celestial_revelation_rounds;
            bm.setAgentStats(agent_idx, dec);
        }
    }

    // Self-heal any grapple whose grappler can no longer maintain it (died/downed/incapacitated,
    // possibly on another creature's turn, or via a kill path that missed the down chokepoint, or
    // a stale grappler_idx). This frees a creature grappled by a now-dead captor at the start of its
    // own turn even if the release was never explicitly propagated.
    reconcileGrapples(bm);

    auto agent_name = agentName(bm, agent_idx);
    // Reset slip distance counter and slipped flag for the new turn
    mv_.resetSlipDistance(agent_idx);
    agents[static_cast<std::size_t>(agent_idx)].agent->setSlippedThisTurn(false);
    mv_.clearLastWalk(agent_idx);   // Charger (D9): a charge never carries over from a past turn

    // General feats — expire enhanced-crit marks that this agent set on a victim "until the start
    // of your next turn" (Crusher: attackers Advantage vs victim; Slasher: victim's attacks at
    // Disadvantage). The mark lives on the victim with *_marked_by == this agent, so clear it here.
    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        Agent::Conditions c = bm.getAgentConditions(i);
        bool dirty = false;
        if (c.crusher_marked && c.crusher_marked_by == agent_idx) {
            c.crusher_marked = false; c.crusher_marked_by = -1; dirty = true;
        }
        if (c.slasher_marked && c.slasher_marked_by == agent_idx) {
            c.slasher_marked = false; c.slasher_marked_by = -1; dirty = true;
        }
        // Battle Master maneuvers that last "until the end of your next turn" — the mark lives on
        // the victim tagged with the maneuvering Fighter's index, so expire it as that Fighter's
        // turn begins (Goading Attack, Distracting Strike, Disarming Attack).
        if (c.goaded_by == agent_idx)     { c.goaded_by = -1;                       dirty = true; }
        // Grave Domain Path to the Grave: the curse lasts until the start of the cleric's next turn.
        if (c.grave_cursed_by == agent_idx) { c.grave_cursed_by = -1;               dirty = true; }
        // Lupin Howl (D8): Howled lasts until the start of the Lupin's next turn.
        if (c.howled_by == agent_idx)     { c.howled_by = -1;                       dirty = true; }
        if (c.distracted_by == agent_idx) { c.distracted_by = -1;                   dirty = true; }
        if (c.disarmed && c.disarmed_by == agent_idx) {
            c.disarmed = false; c.disarmed_by = -1;                                 dirty = true;
        }
        // Zealot Zealous Presence — the Advantage buff lasts "until the start of the granting
        // Zealot's next turn", so expire it as that Zealot's turn begins (tagged on each ally).
        if (c.zealous_blessing && c.zealous_blessing_by == agent_idx) {
            c.zealous_blessing = false; c.zealous_blessing_by = -1;                 dirty = true;
        }
        // Superior Hunter's Defense: the Resistance lasts "until the end of the current turn", and
        // the current turn ended when this one began — whoever's turn it was.
        if (c.shd_resist_magic_mask || c.shd_resist_physical_mask) {
            c.shd_resist_magic_mask = 0; c.shd_resist_physical_mask = 0;           dirty = true;
        }
        if (dirty) bm.setAgentConditions(i, c);
    }

    // Beast Master: a Primal Companion vanishes when its Ranger dies (any death path — the death-save
    // ones never reach onCreatureDied, so sweep at every turn start too).
    vanishOrphanedCompanions(bm);
    // The companion's turn follows the Ranger's. What the Ranger did with it sets this turn's
    // loadout: Exceptional Training (L7) gives the Bonus Action Dash/Disengage/Hide only on a
    // commanded turn, and Bestial Fury (L11) the second strike only when commanded.
    if (const int owner = companionRanger(bm, agent_idx); owner >= 0) {
        const bool commanded = bm.getAgentConditions(owner).companion_commanded;
        const int  rl = bm.getAgentStats(owner).classLevel(CharacterClass::Ranger);
        Agent::Stats cs = bm.getAgentStats(agent_idx);
        cs.has_cunning_action = commanded && rl >= 7;
        cs.num_attacks        = (commanded && rl >= 11) ? 2 : 1;
        bm.setAgentStats(agent_idx, cs);
        if (companionRestricted(bm, agent_idx))
            log_("{} was not commanded — its only action this turn is Dodge", agent_name);
    }

    const auto& agent = agents[static_cast<std::size_t>(agent_idx)];
    auto stats = agent.agent->getStats();

    // Mark that this agent has now taken a turn in the current combat. Drives the Assassin's
    // Assassinate Advantage (vs creatures that haven't acted yet). Per-combat marker reset at
    // combat start (GUI _start_combat); never cleared in Agent::turn().
    // Gloom Stalker Ambusher's Leap: "at the start of your first turn of each combat, your Speed
    // increases by 10 feet until the end of that turn". Flagged here for every movement seed (this
    // one below, the GUI's _reset_movement, the NPC drivers' via ambushersLeapFt) and cleared on any
    // later turn.
    {
        Agent::Conditions tc = bm.getAgentConditions(agent_idx);
        const bool first_turn = !tc.has_taken_turn_this_combat;
        const bool leap = first_turn && stats.hasClass(CharacterClass::Ranger) &&
                          stats.ranger_subclass == GloomStalkerPath &&
                          stats.classLevel(CharacterClass::Ranger) >= 3;
        if (first_turn || tc.ambushers_leap != leap) {
            tc.has_taken_turn_this_combat = true;
            tc.ambushers_leap = leap;
            bm.setAgentConditions(agent_idx, tc);
        }
        if (leap) log_("{}: Ambusher's Leap (+10 ft Speed this turn)", agent_name);
    }

    // Fixed-duration summons (summon_rounds_left > 0, e.g. Fey Reinforcements' 1-minute Summon Fey)
    // count down on their summoner's turns and are dismissed (tombstoned) when the count runs out.
    for (int i = 0; i < static_cast<int>(agents.size()); ++i) {
        const PlacedAgent& sp = agents[static_cast<std::size_t>(i)];
        if (sp.summoner_idx != agent_idx || sp.removed_from_play || sp.summon_rounds_left <= 0) continue;
        const int left = sp.summon_rounds_left - 1;
        bm.setAgentSummonRoundsLeft(i, left);
        if (left == 0) {
            bm.setAgentRemovedFromPlay(i, true);
            log_("{}'s {} fades ({} ends)", agent_name, agentName(bm, i), sp.summon_spell);
        }
    }

    // Paladin Oath of Vengeance — Avenging Angel: Frightful Aura. When this creature starts its turn
    // inside an enemy Avenging Angel paladin's Aura of Protection, it must succeed on a WIS save or be
    // Frightened for 1 minute (or until it takes any damage). Modeled as a Turn-Undead-style tracked
    // Frightened condition (fear source = the paladin; ends on damage). One save per turn.
    if (!bm.getAgentConditions(agent_idx).frightened) {
        for (int p = 0; p < static_cast<int>(agents.size()); ++p) {
            if (p == agent_idx) continue;
            const Agent::Stats ps = bm.getAgentStats(p);
            if (ps.avenging_angel_turns <= 0) continue;
            if (ps.hp_cur <= 0) continue;
            const Agent::Conditions pc = bm.getAgentConditions(p);
            if (pc.unconscious || pc.incapacitated) continue;
            if (areAllies(bm, p, agent_idx)) continue;
            const int radius_ft = (ps.classLevel(CharacterClass::Paladin) >= 18) ? 30 : 10;
            const PlacedAgent& pal_pa = agents[static_cast<std::size_t>(p)];
            const PlacedAgent& vic_pa = agents[static_cast<std::size_t>(agent_idx)];
            const int d = footprintDistance(pal_pa.origin, pal_pa.agent->getSize(),
                                            vic_pa.origin, vic_pa.agent->getSize());
            if (d * 5 > radius_ft) continue;
            // The aura is an Emanation — blocked by Total Cover (matches rules::bestPaladinAura).
            if (!bm.hasLineOfSight(pal_pa.origin, pal_pa.agent->getSize(),
                                   vic_pa.origin, vic_pa.agent->getSize()))
                continue;
            const int save_dc  = rules::spellSaveDcFromAbility(ps, SaveCha);
            RecRollScope rec_fa(*ctx_.rec_, "save", agent_idx, p, "Frightful Aura");   // Step 5d
            const int save_mod = saveModFor(bm, agent_idx, SaveWis);
            const int save_d20 = d20TestFor(bm, agent_idx,
                                            conditionSaveAdvantage(bm, agent_idx, "Frightened"));
            const int save_total = save_d20 + save_mod;
            rec_fa.d20(save_total, save_dc, save_total < save_dc ? "fail" : "success", false, save_d20 == 1);
            log_("{} makes a WIS save vs Frightful Aura (DC {}): {} + {} = {} ({})",
                 agent_name, save_dc, save_d20, save_mod, save_total,
                 (save_total < save_dc) ? "FAILED" : "PASSED");
            if (save_total < save_dc) {
                ActiveAgentCondition cond;
                cond.agent_idx        = agent_idx;
                cond.caster_idx       = p;              // fear source (Frightened LOS/movement rule)
                cond.condition_name   = "Frightened";
                cond.save_ability     = SaveWis;
                cond.save_dc          = save_dc;
                cond.save_repeat_turns = -1;            // no per-turn save; ends on damage / after 1 min
                cond.turns_remaining  = 10;             // 1 minute
                cond.on_damage        = OnDamage_t::End;
                cond.next_save_turn   = 0;
                (void)addAgentCondition(bm, cond);
            } else {
                charmFearSaveSucceeded(bm, agent_idx);   // Beguiling Twist's trigger
            }
            break;   // one Frightful Aura save per turn
        }
    }

    // Paladin Oath of Devotion — Sacred Weapon: tick down its 1-minute (10-round) duration.
    // Persisted immediately so the rest of this turn (and the GUI) sees the updated count.
    if (stats.sacred_weapon_turns > 0) {
        --stats.sacred_weapon_turns;
        if (stats.sacred_weapon_turns == 0) stats.sacred_weapon_bonus = 0;
        bm.setAgentStats(agent_idx, stats);
    }

    // Paladin Oath of Vengeance — Vow of Enmity: tick down its 1-minute (10-round) duration.
    // When it lapses, drop the sworn target so the Advantage stops applying.
    if (stats.vow_of_enmity_turns > 0) {
        --stats.vow_of_enmity_turns;
        if (stats.vow_of_enmity_turns == 0) stats.vow_of_enmity_target = -1;
        bm.setAgentStats(agent_idx, stats);
    }

    // Paladin Oath of Vengeance — Avenging Angel: tick down its 10-minute (100-round) duration.
    // On expiry, revert the granted Fly speed to the pre-activation snapshot.
    if (stats.avenging_angel_turns > 0) {
        --stats.avenging_angel_turns;
        if (stats.avenging_angel_turns == 0)
            stats.speed_fly = stats.avenging_angel_prior_fly;
        bm.setAgentStats(agent_idx, stats);
    }

    // Paladin Oath of the Ancients — Elder Champion: regain 10 HP at the start of each of your turns,
    // then tick down its 1-minute (10-round) duration.
    if (stats.elder_champion_turns > 0) {
        if (!stats.cant_heal) stats.hp_cur = std::min(stats.hp_max, stats.hp_cur + 10);
        --stats.elder_champion_turns;
        bm.setAgentStats(agent_idx, stats);
        log_("{} regains 10 HP (Elder Champion) — now at {} HP", agent_name, stats.hp_cur);
    }

    // Paladin Oath of Glory — Living Legend: tick down its 10-minute (100-round) duration.
    if (stats.living_legend_turns > 0) {
        --stats.living_legend_turns;
        bm.setAgentStats(agent_idx, stats);
    }

    // Cleric Light Domain — Corona of Light: tick down its 1-minute (10-round) duration.
    if (stats.corona_of_light_turns > 0) {
        --stats.corona_of_light_turns;
        bm.setAgentStats(agent_idx, stats);
    }

    // Bard College of Glamour — Mantle of Majesty: tick down the 1-minute (10-round) "unearthly
    // appearance" window. When it expires, also drop the Concentration that holds it.
    if (stats.mantle_majesty_turns > 0) {
        --stats.mantle_majesty_turns;
        bm.setAgentStats(agent_idx, stats);
        if (stats.mantle_majesty_turns == 0) {
            Agent::Conditions mc = bm.getAgentConditions(agent_idx);
            if (mc.concentrating && mc.concentrating_on == "Mantle of Majesty") {
                mc.concentrating    = false;
                mc.concentrating_on = {};
                bm.setAgentConditions(agent_idx, mc);
            }
            log_("{}'s unearthly appearance fades (Mantle of Majesty ends)", agent_name);
        }
    }

    // Bard College of Glamour — Unbreakable Majesty: tick down the 1-minute (10-round) "majestic
    // presence" window. Reset the per-turn gate. When it expires, also drop the Concentration.
    if (stats.majestic_presence_turns > 0) {
        --stats.majestic_presence_turns;
        stats.majesty_checked_this_turn = false;  // reset gate for the new turn
        bm.setAgentStats(agent_idx, stats);
        if (stats.majestic_presence_turns == 0) {
            Agent::Conditions mc = bm.getAgentConditions(agent_idx);
            if (mc.concentrating && mc.concentrating_on == "Unbreakable Majesty") {
                mc.concentrating    = false;
                mc.concentrating_on = {};
                bm.setAgentConditions(agent_idx, mc);
            }
            log_("{}'s majestic presence fades (Unbreakable Majesty ends)", agent_name);
        }
    }

    // Draconic Sorcerer Elemental Affinity: reset the per-turn CHA-bonus flag.
    if (stats.draconic_affinity_used_this_turn) {
        stats.draconic_affinity_used_this_turn = false;
        bm.setAgentStats(agent_idx, stats);
    }

    // Draconic Sorcerer Elemental Affinity — resistance: tick down the 1-hour (600-round) window.
    // On expiry, restore the chosen type's multiplier to 1.0.
    if (stats.draconic_affinity_resist_turns > 0) {
        --stats.draconic_affinity_resist_turns;
        if (stats.draconic_affinity_resist_turns == 0 &&
            stats.draconic_affinity_type >= 0) {
            auto t = static_cast<std::size_t>(stats.draconic_affinity_type);
            stats.magic_damage_multipliers[t] = 1.0f;
            log_("{}'s Draconic Resistance expires", agent_name);
        }
        bm.setAgentStats(agent_idx, stats);
    }

    // Dhampir Vampiric Bite — Strengthen: an unspent bonus lapses after 1 minute (10 rounds).
    if (stats.vampiric_strengthen_turns > 0) {
        if (--stats.vampiric_strengthen_turns == 0 && stats.vampiric_strengthen_bonus > 0) {
            stats.vampiric_strengthen_bonus = 0;
            log_("{}'s Vampiric Bite Strengthen fades unused", agent_name);
        }
        bm.setAgentStats(agent_idx, stats);
    }

    // Sorcerer Innate Sorcery: tick down its 1-minute (10-round) duration.
    if (stats.innate_sorcery_turns > 0) {
        --stats.innate_sorcery_turns;
        bm.setAgentStats(agent_idx, stats);
    }

    // Wild Magic Surge — spectral shield (band 2): tick down; remove the +2 AC on expiry.
    if (stats.wild_magic_shield_turns > 0) {
        --stats.wild_magic_shield_turns;
        if (stats.wild_magic_shield_turns == 0) stats.ac_temporary_modifications -= 2;
        bm.setAgentStats(agent_idx, stats);
    }

    // Haste (Phase 2): grant one fresh extra action at the start of each of the hasted creature's
    // turns. The GUI's "⚡ Haste Action" button spends it (resets action_used).
    if (stats.hasted) {
        stats.haste_action_available = true;
        bm.setAgentStats(agent_idx, stats);
    }

    // Shield spell: the +5 AC lasts "until the start of your next turn" — remove it here.
    if (stats.shield_active) {
        stats.shield_active = false;
        stats.ac_temporary_modifications -= 5;
        bm.setAgentStats(agent_idx, stats);
    }

    // Wild Magic Surge — vitality (band 3): regain 5 HP at the start of each of your turns.
    if (stats.wild_magic_regen_turns > 0 && stats.hp_cur > 0) {
        if (!stats.cant_heal) stats.hp_cur = std::min(stats.hp_max, stats.hp_cur + 5);
        --stats.wild_magic_regen_turns;
        bm.setAgentStats(agent_idx, stats);
        log_("{} regains 5 HP (Wild Magic vitality) → {}/{}", agent_name, stats.hp_cur, stats.hp_max);
    }

    // Wild Magic Surge — bonus-action casting (band 6) and teleport-as-bonus (band 10):
    // tick down their 1-minute (10-round) windows (the GUI enforces the actual benefit).
    if (stats.wild_magic_bonus_cast_turns > 0) {
        --stats.wild_magic_bonus_cast_turns;
        bm.setAgentStats(agent_idx, stats);
    }
    if (stats.wild_magic_teleport_bonus_turns > 0) {
        --stats.wild_magic_teleport_bonus_turns;
        bm.setAgentStats(agent_idx, stats);
    }

    // Clockwork L14 Trance of Order: tick down the 1-minute (10-round) window. While >0, attacks
    // against this sorcerer lose Advantage and the sorcerer floors its own d20s to 10 (applyTranceFloor).
    if (stats.trance_of_order_turns > 0) {
        --stats.trance_of_order_turns;
        bm.setAgentStats(agent_idx, stats);
        if (stats.trance_of_order_turns == 0)
            log_("{}'s Trance of Order ends", agent_name);
    }

    // Aberrant L14 Revelation in Flesh: tick the 10-minute (100-round) window. On expiry, restore the
    // fly/swim/truesight values snapshotted at activation.
    if (stats.revelation_in_flesh_turns > 0) {
        --stats.revelation_in_flesh_turns;
        if (stats.revelation_in_flesh_turns == 0) {
            stats.speed_fly       = stats.revelation_prior_fly;
            stats.speed_swim      = stats.revelation_prior_swim;
            stats.truesight_range = stats.revelation_prior_truesight;
            log_("{}'s Revelation in Flesh ends", agent_name);
        }
        bm.setAgentStats(agent_idx, stats);
    }

    // Fiendish Vigor invocation (code 6): the Warlock keeps False Life up (free, no
    // slot) and auto-maxes the dice (2d4 + 4 = 12 temp HP). Granted once, the first
    // time this Warlock begins a turn in the combat (the pre-buff is "already up").
    if (stats.hasClass(CharacterClass::Warlock) && stats.hasInvocation(6) &&
        !stats.fiendish_vigor_applied) {
        stats.fiendish_vigor_applied = true;
        if (stats.temp_hp < 12) stats.temp_hp = 12;
        bm.setAgentStats(agent_idx, stats);
        log_("{} gains 12 temporary HP (Fiendish Vigor — max False Life)", agent_name);
    }

    // Death from Exhaustion: agent dies at exhaustion level 6
    Agent::Conditions cond = bm.getAgentConditions(agent_idx);

    // Reset per-turn Barbarian flags at start of each turn
    cond.reckless_attack = false;
    cond.reckless_reroll_available = false;
    cond.heroic_reroll_available = false;   // Heroic Inspiration: a stale miss offer
    cond.retaliation_available = false;   // Berserker L10 Retaliation: stale reaction offer (resets with the reaction)
    cond.retaliation_target_idx = -1;

    // Monk Open Hand L11 Fleet Step: the free Step of the Wind refreshes at the start of each turn.
    // (Reset here — the runRound batch path also clears it, but the GUI drives turns via beginTurn.)
    cond.fleet_step_used = false;

    if (cond.exhaustion_level >= 6 && stats.hp_cur > 0) {
        stats.hp_cur = 0;
        bm.setAgentStats(agent_idx, stats);
        // Route through the single down/death chokepoint so ALL of this creature's influence
        // (grapples, concentration, imposed conditions, reverse-reference marks) is released at once.
        // applyUnconscious sets dead for NPCs; force it for PCs too — Exhaustion 6 kills outright.
        applyUnconscious(bm, agent_idx);
        cond = bm.getAgentConditions(agent_idx);
        cond.dead = true;
        bm.setAgentConditions(agent_idx, cond);
        log_("{} dies from Exhaustion Level 6", agent_name);
        result.save_roll_message = "DEATH: Exhaustion Level 6";
        return result;
    }

    // Vampire Sunlight Vulnerability: vampires take 20 radiant damage at the start
    // of their turn if they're in Sunlight (VisibilityLevel::Sunlight).
    // They also receive disadvantage on all attack rolls. 
    if (stats.is_vampire && stats.hp_cur > 0) {
        int cell_index = agent.origin.row * bm.gridCols() + agent.origin.col;
        const auto& light_effects = bm.activeLightEffects();
        for (const auto& effect : light_effects) {
            if (effect.light_level == VisibilityLevel::Sunlight) {
                // Check if this agent's origin cell is in the Sunlight effect
                if (std::find(effect.cell_indices.begin(), effect.cell_indices.end(),
                              cell_index) != effect.cell_indices.end()) {
                    // Deal 20 radiant damage
                    stats.hp_cur = std::max(0, stats.hp_cur - 20);
		    cond.has_disadvantage = true;
                    // The Radiant exposure also shuts off Regeneration for this turn (consumed by the
                    // regen block below). No separate "in sunlight" field needed — sunlight IS Radiant.
                    if (stats.regeneration_amount > 0) stats.regen_suppressed = true;
                    bm.setAgentStats(agent_idx, stats);
		    bm.setAgentConditions(agent_idx, cond);
                    log_("{} takes 20 radiant damage from Sunlight exposure → {}/{}", agent_name,
                         stats.hp_cur, stats.hp_max);
                    if (stats.hp_cur == 0) {
                        // Route through the single down/death chokepoint (releases grapples,
                        // concentration, imposed conditions, and reverse-reference marks at once).
                        // A dead grappler (e.g. a vampire that grapple-bit a victim) frees its victims
                        // here. applyUnconscious sets dead for NPCs; force it in case this ever runs
                        // on a non-NPC sunlight-vulnerable creature.
                        applyUnconscious(bm, agent_idx);
                        cond = bm.getAgentConditions(agent_idx);
                        cond.dead = true;
                        bm.setAgentConditions(agent_idx, cond);
                        log_("{} dies from Sunlight exposure", agent_name);
                        result.save_roll_message = "Sunlight Exposure: Death";
                        return result;
                    }
                    break;  // Only take damage once per turn
                }
		// If the vampire didn't start in sunlight, clear the disadvantage flag. 
		else {
		  cond.has_disadvantage = false;     // This should NOT clear "sap" disadvantage. 
		  bm.setAgentConditions(agent_idx, cond); 
		}
            }
        }
    }

    // Burning [Hazard] (Alchemist's Fire): "A burning creature or object takes 1d4 Fire damage at
    // the start of each of its turns." Runs BEFORE Regeneration on purpose: the Fire damage goes
    // through processDamageTaken, so a creature whose regeneration is interrupted by fire (a Troll)
    // has regen_suppressed set in time for the regen block below to consume it this same turn.
    if (bm.getAgentConditions(agent_idx).burning && stats.hp_cur > 0) {
        const int raw = roll(4);
        // No "caster" — the flames are on their own now, so no one's resistance-bypass feats apply.
        const Agent::Stats no_source{};
        const float mult = effectiveMagicDamageMult(no_source, stats, MagicDamage_t::Fire, false,
                                                    &bm, agent_idx);
        const int dmg = static_cast<int>(static_cast<float>(raw) * mult);
        damageAgent(bm, agent_idx, dmg);
        processDamageTaken(bm, agent_idx, dmg, 1u << static_cast<unsigned>(MagicDamage_t::Fire));
        checkConcentrationOnDamage(bm, agent_idx, dmg);
        // damageAgent wrote the new HP; re-sync the local copy or the blocks below (which write
        // `stats` back wholesale) would restore the pre-burn HP.
        stats = bm.getAgentStats(agent_idx);
        log_("{} is Burning: takes {} Fire damage → {}/{}", agent_name, dmg,
             stats.hp_cur, stats.effectiveMaxHp());
        if (stats.hp_cur <= 0) {
            const Agent::Conditions bc = bm.getAgentConditions(agent_idx);
            if (!bc.unconscious && !bc.dead) applyUnconscious(bm, agent_idx);
            result.save_roll_message = "Burning: burned to death";
            return result;   // the creature is down — nothing else happens on its turn
        }
    }

    // Damage-over-time conditions (generic; Pit Fiend poison and any future recurring DoT):
    // any active condition carrying a DoT rider (dot_dice > 0) deals its damage at the start
    // of the creature's turn, resistances applying. Runs BEFORE Regeneration (like Burning)
    // so a DoT that interrupts a regenerator is accounted for this same turn. Snapshot the
    // specs first — processDamageTaken can end conditions (on_damage), which would invalidate
    // a live iterator over conditions_.all().
    if (stats.hp_cur > 0) {
        struct DotTick { int dice; int die; int flat; MagicDamage_t type; std::string name; };
        std::vector<DotTick> ticks;
        for (const auto& ac : conditions_.all())
            if (ac.agent_idx == agent_idx && ac.dot_dice > 0 && !ac.dot_on_failed_save)
                ticks.push_back({ac.dot_dice, ac.dot_die_size, ac.dot_flat_bonus,
                                 ac.dot_damage_type, ac.condition_name});
        for (const auto& t : ticks) {
            if (stats.hp_cur <= 0) break;
            int raw = t.flat;
            RecRollScope rec_dot(*ctx_.rec_, "damage", -1, agent_idx, t.name);   // Step 5d: ongoing damage
            for (int i = 0; i < t.dice; ++i) raw += roll(t.die);
            const Agent::Stats no_source{};  // ongoing effect has no active source
            const float mult = effectiveMagicDamageMult(no_source, stats, t.type, false,
                                                        &bm, agent_idx);
            const int dmg = static_cast<int>(static_cast<float>(raw) * mult);
            if (dmg <= 0) continue;
            damageAgent(bm, agent_idx, dmg);
            processDamageTaken(bm, agent_idx, dmg, 1u << static_cast<unsigned>(t.type));
            checkConcentrationOnDamage(bm, agent_idx, dmg);
            stats = bm.getAgentStats(agent_idx);  // re-sync: the blocks below write `stats` back wholesale
            log_("{} suffers {} damage ({}) from {} → {}/{}", agent_name, dmg,
                 dotDamageName(t.type), t.name, stats.hp_cur, stats.effectiveMaxHp());
            if (stats.hp_cur <= 0) {
                const Agent::Conditions dc = bm.getAgentConditions(agent_idx);
                if (!dc.unconscious && !dc.dead) applyUnconscious(bm, agent_idx);
                result.save_roll_message = t.name + ": succumbed";
                return result;   // the creature is down — nothing else happens on its turn
            }
        }
    }

    // Regeneration (Troll, Vampire, Hydra, …): regain regeneration_amount HP at the start of the
    // turn, capped at effectiveMaxHp(), provided the creature still has ≥1 HP. Regeneration is
    // suppressed for this one check if regen_suppressed is set — either by an interrupting damage
    // type taken since the last turn (processDamageTaken) or, for vampires, by the Radiant damage the
    // Sunlight block above just dealt this turn. The flag is consumed here so only the one turn is hit.
    // It is also blocked outright while a prevents_healing condition (Pit Fiend poison) is active.
    if (stats.regeneration_amount > 0 && stats.hp_cur > 0) {
        if (stats.cant_heal) {
            log_("{}'s Regeneration is blocked (can't regain HP)", agent_name);
        } else if (stats.regen_suppressed) {
            stats.regen_suppressed = false;  // consume
            log_("{}'s Regeneration is suppressed this turn", agent_name);
        } else {
            int before = stats.hp_cur;
            stats.hp_cur = std::min(stats.effectiveMaxHp(), stats.hp_cur + stats.regeneration_amount);
            if (stats.hp_cur > before)
                log_("{} regenerates {} HP → {}/{}", agent_name,
                     stats.hp_cur - before, stats.hp_cur, stats.effectiveMaxHp());
        }
        bm.setAgentStats(agent_idx, stats);
    }

    // ── Recharge (Monster-Manual breath weapons / limited actions) ──────────────
    // For each of this agent's weapons and innate spells that is currently `expended`
    // (recharge_min > 0 and spent), roll a d6: on a roll ≥ recharge_min the action
    // recharges — clear `expended` and refill its N/day uses. recharge_min == 0 means
    // the action has no recharge mechanic and is skipped.
    {
        auto rch_weapons = bm.getAgentWeapons(agent_idx);
        bool weapons_dirty = false;
        for (auto& w : rch_weapons) {
            if (w.recharge_min > 0 && w.expended) {
                RecRollScope rec_rc(*ctx_.rec_, "other", agent_idx, -1, "Recharge " + w.name);   // Step 5d
                int d6 = roll(6);
                if (d6 >= w.recharge_min) {
                    w.expended = false;
                    if (w.uses_max > 0) w.uses_remaining = std::max(w.uses_remaining, w.uses_max);
                    weapons_dirty = true;
                    log_("{} recharges {} (rolled {} ≥ {})", agent_name, w.name, d6, w.recharge_min);
                }
            }
        }
        if (weapons_dirty) bm.setAgentWeapons(agent_idx, rch_weapons);

        auto rch_spells = bm.getAgentSpells(agent_idx);
        bool spells_dirty = false;
        for (auto& sp : rch_spells) {
            if (sp.recharge_min > 0 && sp.expended) {
                RecRollScope rec_rc(*ctx_.rec_, "other", agent_idx, -1, "Recharge " + sp.name);   // Step 5d
                int d6 = roll(6);
                if (d6 >= sp.recharge_min) {
                    sp.expended = false;
                    if (sp.uses_max > 0) sp.uses_remaining = std::max(sp.uses_remaining, sp.uses_max);
                    spells_dirty = true;
                    log_("{} recharges {} (rolled {} ≥ {})", agent_name, sp.name, d6, sp.recharge_min);
                }
            }
        }
        if (spells_dirty) bm.setAgentSpells(agent_idx, rch_spells);
    }

    // ── Monk Phase 0: Turn-start features ───────────────────────────────────────
    // L2 Uncanny Metabolism: restore all Focus Points + heal once per combat
    if (stats.hasClass(CharacterClass::Monk) && stats.classLevel(CharacterClass::Monk) >= 2 &&
        !cond.uncanny_metabolism_used_this_combat) {
      auto fp_res = stats.resources.find("Focus Points");
      if (fp_res != stats.resources.end()) {
        int max_fp = fp_res->second.max;
        fp_res->second.current = max_fp;
        stats.resources["Focus Points"] = fp_res->second;
        cond.uncanny_metabolism_used_this_combat = true;
        bm.setAgentStats(agent_idx, stats);
        log_("{} restores all Focus Points (Uncanny Metabolism)", agent_name);
      }
    }

    // L10 Self-Restoration: remove Charmed/Frightened/Poisoned at turn start
    if (stats.hasClass(CharacterClass::Monk) && stats.classLevel(CharacterClass::Monk) >= 10) {
      bool restored = false;
      if (cond.charmed) {
        cond.charmed = false;
        cond.charmed_by = -1;
        log_("{} ends the Charmed condition (Self-Restoration)", agent_name);
        restored = true;
      }
      if (cond.frightened) {
        cond.frightened = false;
        log_("{} ends the Frightened condition (Self-Restoration)", agent_name);
        restored = true;
      }
      if (cond.poisoned) {
        cond.poisoned = false;
        log_("{} ends the Poisoned condition (Self-Restoration)", agent_name);
        restored = true;
      }
      if (restored) {
        bm.setAgentConditions(agent_idx, cond);
      }
    }

    // Searing Vengeance (Celestial Warlock L14): instead of rolling a death save at the start of its
    // turn, the warlock may spring back to its feet in a radiant burst (once per long rest). The &&
    // chain short-circuits for everyone else, and triggerSearingVengeance also returns false when the
    // resource is spent — so a non-qualifying creature falls through to the normal death save below.
    if (cond.unconscious && stats.hp_cur <= 0 && !cond.stabilized && !cond.dead &&
        stats.hasClass(CharacterClass::Warlock) &&
        stats.warlock_subclass == CelestialPath && stats.classLevel(CharacterClass::Warlock) >= 14 &&
        triggerSearingVengeance(bm, agent_idx)) {
        cond  = bm.getAgentConditions(agent_idx);   // refresh: now conscious and standing
        stats = bm.getAgentStats(agent_idx);
    }
    // Death saves: roll CON save DC 10 if unconscious at 0 HP
    else if (cond.unconscious && stats.hp_cur <= 0 && !cond.stabilized && !cond.dead) {
        int con_mod = (stats.con - 10) / 2;
        if (stats.con < 10 && (stats.con - 10) % 2 != 0) --con_mod;
        // Durable (general feat) Defy Death and Reborn Deathless Nature: Advantage on Death Saving Throws.
        // Halfling Luck rerolls a natural 1 (D10).
        // The encounter record (Step 5d): the death save.
        RecRollScope rec_death(*ctx_.rec_, "death_save", agent_idx, -1, "Death Save");
        if (stats.hasDeathSaveAdvantage()) ctx_.rec_->advSource(+1, "Death Save Advantage");
        int death_d20 = d20Test(stats.hasLuck(), stats.hasDeathSaveAdvantage(), false, agentName(bm, agent_idx));
        int death_total = death_d20 + con_mod;
        rec_death.modifier("CON", con_mod);
        rec_death.d20(death_total, 10, (death_d20 == 20 || (death_d20 != 1 && death_total >= 10)) ? "success" : "fail",
                      death_d20 == 20, death_d20 == 1);

        if (death_d20 == 20) {
            // Natural 20: auto-stabilize
            cond.stabilized = true;
            cond.death_save_successes = 3;  // Mark as stabilized
            bm.setAgentConditions(agent_idx, cond);
            log_("Death save: NATURAL 20! Character automatically stabilizes");
            result.save_roll_message = "Death Save: Natural 20! Automatically stabilized!";
        } else if (death_d20 == 1) {
            // Natural 1: 2 failures
            cond.death_save_failures += 2;
            if (cond.death_save_failures >= 3) {
                cond.dead = true;
                log_("Death save: NATURAL 1! Character dies");
                result.save_roll_message = "Death Save: Natural 1! Character dies!";
            } else {
                log_("Death save: Natural 1 (2 failures) — {} failures total", cond.death_save_failures);
                result.save_roll_message = std::format("Death Save: Natural 1 (2 failures) — {}/3 failures", cond.death_save_failures);
            }
            bm.setAgentConditions(agent_idx, cond);
        } else if (death_total >= 10) {
            // Success
            cond.death_save_successes++;
            if (cond.death_save_successes >= 3) {
                cond.stabilized = true;
                log_("Death save: SUCCESS (stabilized) — {}/3 successes", cond.death_save_successes);
                result.save_roll_message = std::format("Death Save: Success! Stabilized ({}/3 successes)", cond.death_save_successes);
            } else {
                log_("Death save: SUCCESS — {}/3 successes", cond.death_save_successes);
                result.save_roll_message = std::format("Death Save: Success ({}/3 successes)", cond.death_save_successes);
            }
            bm.setAgentConditions(agent_idx, cond);
        } else {
            // Failure
            cond.death_save_failures++;
            if (cond.death_save_failures >= 3) {
                cond.dead = true;
                log_("Death save: FAILED — Character dies ({}/3 failures)", cond.death_save_failures);
                result.save_roll_message = std::format("Death Save: Failed! Character dies ({}/3 failures)", cond.death_save_failures);
            } else {
                log_("Death save: FAILED — {}/3 failures", cond.death_save_failures);
                result.save_roll_message = std::format("Death Save: Failed ({}/3 failures)", cond.death_save_failures);
            }
            bm.setAgentConditions(agent_idx, cond);
        }
    }

    // If unconscious but not stabilized/dead, skip turn (death save was rolled above)
    if (cond.unconscious && !cond.stabilized && !cond.dead) {
        result.turn_skipped = true;
        result.skip_reason = "Unconscious";
        log_("{} cannot act, skipping turn", agent_name);
        return result;
    }

    // Wild Magic Surge (band 7): the surge skips this agent's next turn (once).
    if (stats.wild_magic_skip_next_turn) {
        stats.wild_magic_skip_next_turn = false;
        bm.setAgentStats(agent_idx, stats);
        result.turn_skipped = true;
        result.skip_reason = "Wild Magic Surge";
        log_("{} skips their turn (Wild Magic Surge)", agent_name);
        return result;
    }

    // Check if concentration spell has any living targets left
    if (cond.concentrating && !cond.concentrating_on.empty()) {
        bool has_living_targets = false;
        for (const auto& active_cond : conditions_.all()) {
            // Check if any agents have conditions applied by this caster's spells
            if (active_cond.caster_idx == agent_idx &&
                active_cond.agent_idx >= 0 &&
                active_cond.agent_idx < static_cast<int>(agents.size())) {
                const auto& target_stats = agents[static_cast<std::size_t>(active_cond.agent_idx)].agent->getStats();
                const auto& target_cond = agents[static_cast<std::size_t>(active_cond.agent_idx)].agent->getConditions();
                // Target is alive if not dead and not unconscious (unconscious targets can't be affected by control spells)
                if (target_stats.hp_cur > 0 && !target_cond.dead && !target_cond.unconscious) {
                    has_living_targets = true;
                    break;
                }
            }
        }
        // A persistent zone (Spirit Guardians, Cloudkill, etc.) keeps concentration alive
        // on its own — the area is the ongoing effect even with no condition-targets.
        if (!has_living_targets) {
            for (const auto& fx : bm.activeSpellEffects())
                if (fx.caster_idx == agent_idx) { has_living_targets = true; break; }
        }
        // Area-control terrain (Web, Grease, Spike Growth, Fog Cloud, etc.) is the ongoing
        // effect itself — it has no condition-targets, so it must not be dropped for lack of them.
        if (!has_living_targets) {
            for (const auto& te : bm.activeTerrainEffects())
                if (te.source_agent_idx == agent_idx) { has_living_targets = true; break; }
        }
        // Light/visibility effects (Darkness, Fog Cloud's heavy obscurement, etc.) likewise are
        // the spell's effect; they affect cells, not creatures, so living-target count is irrelevant.
        if (!has_living_targets) {
            for (const auto& le : bm.activeLightEffects())
                if (le.source_agent_idx == agent_idx) { has_living_targets = true; break; }
        }
        // Hunter's Mark / Hex keep their mark on the caster's own stats (hunters_mark_target), not as a
        // condition, and outlive the marked creature: the caster may move the mark with a Bonus Action
        // (moveHuntersMark). So the spell itself is the ongoing effect. Without this, concentration on
        // either dropped at the caster's next turn start (found by NPC_LEARNING_PLAN.md Step 5b).
        if (!has_living_targets &&
            (cond.concentrating_on == "Hunter's Mark" || cond.concentrating_on == "Hex"))
            has_living_targets = true;
        // Mantle of Majesty / Unbreakable Majesty are the Bard's own appearance (mantle_majesty_turns /
        // majestic_presence_turns end them above), never a condition on another creature (5c.3).
        if (!has_living_targets &&
            (cond.concentrating_on == "Mantle of Majesty" || cond.concentrating_on == "Unbreakable Majesty"))
            has_living_targets = true;
        // Call Lightning's storm is the spell, whoever the last bolt hit (5c.5).
        if (!has_living_targets && cond.concentrating_on == "Call Lightning" && cond.call_lightning_slot > 0)
            has_living_targets = true;
        if (!has_living_targets) {
            log_("Concentration on {} dropped: no living targets remaining", cond.concentrating_on);
            cond.concentrating = false;
            cond.concentrating_on = "";
            bm.setAgentConditions(agent_idx, cond);
        }
    }

    // Check for incapacitating conditions first (Paralyzed, Incapacitated, Stunned)
    // These always cause a turn skip unless the agent succeeds on a save
    for (auto& active_cond : conditions_.mutableAll()) {
        if (active_cond.agent_idx != agent_idx) continue;
        if (active_cond.condition_name != "Paralyzed" &&
            active_cond.condition_name != "Incapacitated" &&
            active_cond.condition_name != "Stunned" &&
            active_cond.condition_name != "HasteLethargy") continue;  // Haste's end-of-spell lethargy skips the turn

        // Hold Person / Hold Monster: the shrug-off save is rolled at the END of this turn
        // (endTurn), not now. Don't roll it here — just leave the condition in place. The creature
        // still can't act (the incapacitated fallback below skips the turn); a success at end of
        // turn only frees it starting on its NEXT turn.
        if (active_cond.save_at_end_of_turn) continue;

        // If save_repeat_turns == -1, skip turn without attempt
        if (active_cond.save_repeat_turns == -1) {
            result.turn_skipped = true;
            result.skip_reason = active_cond.condition_name;
            log_("{} cannot act, skipping turn", agent_name);
            return result;
        }

        // Check if it's time for a save; count down the repeat timer if not
        if (active_cond.next_save_turn > 0) { --active_cond.next_save_turn; break; }

        // Save modifier (ability + proficiency + Aura of Protection).
        RecRollScope rec_cs(*ctx_.rec_, "save", agent_idx, active_cond.caster_idx, active_cond.condition_name);   // Step 5d
        int save_mod = saveModFor(bm, agent_idx, active_cond.save_ability);
        // Advantage (scoped save buff, Phase 0.3) / Disadvantage (Vistani Curse of Weakness) on
        // saves tied to this ability; they cancel when both apply.
        bool save_adv = saveAdvantageFor(bm, agent_idx, active_cond.save_ability) ||
                        conditionSaveAdvantage(bm, agent_idx, active_cond.condition_name);
        bool save_dis = curseSaveDisadvantage(bm, agent_idx, active_cond.save_ability);
        int save_d20 = d20TestFor(bm, agent_idx, save_adv, save_dis);   // Halfling Luck
        int save_total = save_d20 + save_mod;
        save_total = applyIndomitableMight(bm, agent_idx, active_cond.save_ability, save_total);
        rec_cs.d20(save_total, active_cond.save_dc, save_total >= active_cond.save_dc ? "success" : "fail", false, save_d20 == 1);
        int save_dc = active_cond.save_dc;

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

        if (save_total >= save_dc) {
            // Copy the fields we still need — removeAgentCondition erases active_cond from the list
            // (and its onConditionEnded teardown may cascade), so its reference must not be read after.
            ActiveAgentCondition ended = active_cond;
            // Save succeeded — end the condition. onConditionEnded clears the base flags
            // (paralyzed/stunned/incapacitated/…) through the single chokepoint, so no by-hand cleanup.
            removeAgentCondition(bm, ended.condition_id);

            // Drop the caster's concentration ONLY if this was the last affected target from that spell
            dropCasterConcentrationIfLastTarget(bm, ended);

            result.save_roll_message = ability_name(ended.save_ability) + " save vs " + ended.condition_name +
                                      " — SAVED! (" + ended.condition_name + " broken)";
            log_("{} save vs {} — rolled {} + {} = {} vs DC {} — SAVED!",
                 ability_name(ended.save_ability), ended.condition_name,
                 save_d20, save_mod, save_total, save_dc);
        } else {
            // Save failed, skip this turn (only for incapacitating conditions)
            if (active_cond.condition_name == "Paralyzed" || active_cond.condition_name == "Incapacitated" || active_cond.condition_name == "Stunned") {
                result.turn_skipped = true;
                result.skip_reason = active_cond.condition_name + " (save failed)";
                result.save_roll_message = ability_name(active_cond.save_ability) + " save vs " + active_cond.condition_name +
                                          " — FAILED (turn skipped)";
                log_("{} save vs {} — rolled {} + {} = {} vs DC {} — FAILED", ability_name(active_cond.save_ability), active_cond.condition_name, save_d20, save_mod, save_total, save_dc);
                log_("{} cannot act, skipping turn", agent_name);
                // Reset countdown so the next save fires after save_repeat_turns more turns.
                // save_repeat_turns-1 because the countdown is pre-decremented in the > 0 branch.
                active_cond.next_save_turn = std::max(0, active_cond.save_repeat_turns - 1);
                return result;
            } else {
                // Non-incapacitating condition failed save, reset next save time
                active_cond.next_save_turn = std::max(0, active_cond.save_repeat_turns - 1);
                log_("{} save vs {} — rolled {} + {} = {} vs DC {} — FAILED",
                     ability_name(active_cond.save_ability), active_cond.condition_name,
                     save_d20, save_mod, save_total, save_dc);
            }
        }
        break;  // Only check one condition per turn
    }

    // Fallback: if still incapacitated after the condition loop (next_save_turn was >0 and got
    // decremented, or incapacitated was set without an active condition), skip this turn.
    // This ensures incapacitated agents never act even between periodic save windows.
    {
        cond = bm.getAgentConditions(agent_idx);
        if (!result.turn_skipped && cond.incapacitated) {
            result.turn_skipped = true;
            result.skip_reason = "Incapacitated";
            log_("{} cannot act (incapacitated), skipping turn", agent_name);
            return result;
        }
    }

    // Check for non-incapacitating conditions that allow save repeats. A failed save on a
    // dot_on_failed_save condition (Engulf, D12) deals its damage once the loop is done: the
    // damage can end conditions, which would invalidate the loop's reference.
    struct FailedSaveTick { int dice; int die; int flat; MagicDamage_t type; std::string name; };
    std::vector<FailedSaveTick> failed_save_ticks;
    for (auto& active_cond : conditions_.mutableAll()) {
        if (active_cond.agent_idx != agent_idx) continue;
        if (active_cond.condition_name == "Paralyzed" ||
            active_cond.condition_name == "Incapacitated" ||
            active_cond.condition_name == "Stunned" ||
            active_cond.condition_name == "HasteLethargy") continue;  // Skip incapacitating conditions

        if (active_cond.save_repeat_turns == -1) continue;  // Never allows saves
        if (active_cond.save_at_end_of_turn) continue;      // save rolled in endTurn, not here
        if (active_cond.next_save_turn > 0) { --active_cond.next_save_turn; continue; }  // Count down repeat timer

        // Frightened: save only if no LOS to fear source
        if (active_cond.condition_name == "Frightened" && active_cond.caster_idx >= 0) {
            Cell src = bm.placedAgents()[active_cond.caster_idx].origin;
            Cell vic = bm.placedAgents()[active_cond.agent_idx].origin;
            if (bm.hasClearSight(vic, 1, src, 1)) continue;  // still sees source, no save
        }

        // Unconscious: auto-fail STR/DEX saves
        Agent::Conditions agent_cond = bm.getAgentConditions(active_cond.agent_idx);
        if (agent_cond.unconscious && (active_cond.save_ability == SaveStr || active_cond.save_ability == SaveDex)) {
            auto ability_name = [](SaveAbility_t ab) -> std::string {
                return (ab == SaveStr) ? "STR" : "DEX";
            };
            log_("{} save vs {} — AUTOMATICALLY FAILED (Unconscious auto-fails STR/DEX saves)",
                 ability_name(active_cond.save_ability), active_cond.condition_name);
            active_cond.next_save_turn = active_cond.save_repeat_turns;
            continue;
        }

        // Save modifier (ability + proficiency + Aura of Protection).
        RecRollScope rec_cs(*ctx_.rec_, "save", agent_idx, active_cond.caster_idx, active_cond.condition_name);   // Step 5d
        int save_mod = saveModFor(bm, agent_idx, active_cond.save_ability);
        // Advantage (scoped save buff, Phase 0.3; Beguiling Twist vs Charmed/Frightened) /
        // Disadvantage (Vistani Curse of Weakness) on saves tied to this ability; they cancel.
        bool save_adv = saveAdvantageFor(bm, agent_idx, active_cond.save_ability) ||
                        conditionSaveAdvantage(bm, agent_idx, active_cond.condition_name);
        bool save_dis = curseSaveDisadvantage(bm, agent_idx, active_cond.save_ability);
        int save_d20 = d20TestFor(bm, agent_idx, save_adv, save_dis);   // Halfling Luck
        int save_total = save_d20 + save_mod - (2 * agent_cond.exhaustion_level);
        save_total = applyIndomitableMight(bm, agent_idx, active_cond.save_ability, save_total);
        rec_cs.d20(save_total, active_cond.save_dc, save_total >= active_cond.save_dc ? "success" : "fail", false, save_d20 == 1);
        int save_dc = active_cond.save_dc;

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

        if (save_total >= save_dc) {
            // Save succeeded — end the condition through the chokepoint (onConditionEnded now clears
            // the base flag too; the old code here removed the tracker but left the flag set). Copy the
            // fields first: removeAgentCondition erases active_cond and its teardown may cascade.
            ActiveAgentCondition ended = active_cond;
            removeAgentCondition(bm, ended.condition_id);
            log_("{} save vs {} — rolled {} + {} = {} vs DC {} — SAVED!",
                 ability_name(ended.save_ability), ended.condition_name,
                 save_d20, save_mod, save_total, save_dc);
            if (ended.condition_name == "Charmed" || ended.condition_name == "Frightened")
                charmFearSaveSucceeded(bm, agent_idx);   // Beguiling Twist's trigger
        } else {
            // Save failed, reset next save time (use save_repeat_turns-1 so first decrement
            // in the > 0 branch still yields the correct inter-save interval).
            active_cond.next_save_turn = std::max(0, active_cond.save_repeat_turns - 1);
            log_("{} save vs {} — rolled {} + {} = {} vs DC {} — FAILED",
                 ability_name(active_cond.save_ability), active_cond.condition_name,
                 save_d20, save_mod, save_total, save_dc);
            if (active_cond.dot_on_failed_save && active_cond.dot_dice > 0)
                failed_save_ticks.push_back({active_cond.dot_dice, active_cond.dot_die_size,
                                             active_cond.dot_flat_bonus, active_cond.dot_damage_type,
                                             active_cond.condition_name});
        }
        break;  // Only check one condition per turn
    }
    for (const auto& t : failed_save_ticks) {
        stats = bm.getAgentStats(agent_idx);
        if (stats.hp_cur <= 0) break;
        int raw = t.flat;
        for (int i = 0; i < t.dice; ++i) raw += roll(t.die);
        const Agent::Stats no_source{};
        const float mult = effectiveMagicDamageMult(no_source, stats, t.type, false, &bm, agent_idx);
        const int dmg = static_cast<int>(static_cast<float>(raw) * mult);
        if (dmg <= 0) continue;
        damageAgent(bm, agent_idx, dmg);
        processDamageTaken(bm, agent_idx, dmg, 1u << static_cast<unsigned>(t.type));
        checkConcentrationOnDamage(bm, agent_idx, dmg);
        stats = bm.getAgentStats(agent_idx);
        log_("{} suffers {} damage ({}) from {} (failed save) → {}/{}", agent_name, dmg,
             dotDamageName(t.type), t.name, stats.hp_cur, stats.effectiveMaxHp());
        if (stats.hp_cur <= 0) {
            const Agent::Conditions dc = bm.getAgentConditions(agent_idx);
            if (!dc.unconscious && !dc.dead) applyUnconscious(bm, agent_idx);
            result.save_roll_message = t.name + ": succumbed";
            return result;
        }
    }

    // Seed movement budgets from current stats, applying exhaustion penalty (5 ft per level)
    cond = bm.getAgentConditions(agent_idx);
    int exhaustion_penalty = 5 * cond.exhaustion_level;
    // Movement debuffs: Brutal Strike's Hamstring Blow (-15) and the Slow weapon
    // mastery (-10). These are consumed (cleared) in Agent::turn(), which runs
    // just after this seeding — so they reduce Speed for exactly this one turn.
    int move_penalty = exhaustion_penalty
                     + (cond.hamstrung ? 15 : 0)
                     + (cond.slowed    ? 10 : 0);
    // Speedy (general feat) — your Speed increases by 10 feet. Applied as a budget bonus (not a
    // stat mutation, so it's idempotent across turns/reloads); affects the walking budget only.
    int speed_bonus = stats.hasFeat("Speedy") ? 10 : 0;
    // Aura of Alacrity (Paladin Oath of Glory L7): +10 ft Speed while in a Glory paladin's aura (the
    // paladin itself always qualifies). A budget bonus for this turn — no stat mutation.
    if (hasAuraOfAlacrity(bm, agent_idx)) speed_bonus += 10;
    if (cond.ambushers_leap) speed_bonus += 10;   // Gloom Stalker Ambusher's Leap (first turn of combat)
    // Stunning Strike, saved: Speed halved this turn (Agent::initMovement halves the agent's own budget).
    const int speed_div = cond.stunning_strike_slowed ? 2 : 1;
    // Power Word Pain (T7.1): Speed at most 10 ft.
    const bool pained_now = bm.getAgentConditions(agent_idx).pained;
    const auto pain_cap = [pained_now](int ft) { return pained_now ? std::min(ft, 10) : ft; };
    // seedMoveBudgets clamps each to >= 0, exactly as the four std::max calls here did.
    mv_.seedMoveBudgets(agent_idx,
                        pain_cap((stats.speed_walk + speed_bonus) / speed_div) - move_penalty,
                        pain_cap(stats.speed_fly    / speed_div) - move_penalty,
                        pain_cap(stats.speed_swim   / speed_div) - move_penalty,
                        pain_cap(stats.speed_burrow / speed_div) - move_penalty);

    // Warrior of Shadow L17 Cloak of Shadows: Invisibility expires if agent moves to bright light
    if (cond.cloak_of_shadows_active) {
        VisibilityLevel light = bm.getLightLevel(agent.origin);
        if (light == VisibilityLevel::Clear || light == VisibilityLevel::Sunlight) {
            cond.invisible = false;
            cond.cloak_of_shadows_active = false;
            bm.setAgentConditions(agent_idx, cond);
            log_("{}'s Cloak of Shadows fades (moved to bright light)", agent_name);
        }
    }

    // Reset per-turn conditions
    agent.agent->turn();

    // Reset leveled spell cast flag. Re-read: `stats` predates the condition saves above, and a
    // save that ends Blessed clears `blessed` on the map — writing the old copy back revived it.
    auto new_stats = bm.getAgentStats(agent_idx);
    new_stats.resetLeveledSpellCastFlag();
    // Legendary Actions: a creature regains all of its legendary actions at the start of its turn.
    if (new_stats.has_legendary_actions)
        new_stats.legendary_actions_current = new_stats.legendary_actions_max;
    bm.setAgentStats(agent_idx, new_stats);

    // Refill the bonus-action budget for the new turn (general action economy).
    resetBonusActions(bm, agent_idx);

    // Keep any Emanation anchored to this agent centered on them (e.g. after a forced move).
    recomputeAnchoredEffects(bm, agent_idx);

    // Apply begin-of-turn spell effects
    for (const auto& effect : bm.activeSpellEffects()) {
        if (!effect.spell.effects_on_begin_turn) continue;
        if (zoneSparesTarget(bm, effect, agent_idx)) continue;  // self + allies (faction rules)

        // Check if agent occupies any cell in the effect (only apply once per effect)
        bool in_effect = false;
        for (int c = agent.origin.col; c < agent.origin.col + agent.agent->getSize() && !in_effect; ++c) {
            for (int r = agent.origin.row; r < agent.origin.row + agent.agent->getSize() && !in_effect; ++r) {
                auto it = std::find(effect.cells.begin(), effect.cells.end(), Cell{c, r});
                if (it != effect.cells.end()) {
                    applyZoneIfNewThisTurn(bm, effect, agent_idx);
                    in_effect = true;
                }
            }
        }
    }

    return result;
}

void CombatEngine::endTurn(BattleMap& bm, int agent_idx) noexcept
{
    // Apply end-of-turn spell effects
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return;
    checkMentalPrisons(bm);   // Mental Prison (T7.5) backstop, as in beginTurn
    // Encounter record (Step 5d): end-of-turn upkeep is one Free segment, and the turn closes.
    RecTurnCloser rec_close{*ctx_.rec_};
    ctx_.rec_->beginSegment("Free", agent_idx, "End of turn");

    const auto& agent = agents[static_cast<std::size_t>(agent_idx)];
    for (const auto& effect : bm.activeSpellEffects()) {
        if (!effect.spell.effects_on_end_turn) continue;
        if (zoneSparesTarget(bm, effect, agent_idx)) continue;  // self + allies (faction rules)

        // Check if agent occupies any cell in the effect (only apply once per effect)
        bool in_effect = false;
        for (int c = agent.origin.col; c < agent.origin.col + agent.agent->getSize() && !in_effect; ++c) {
            for (int r = agent.origin.row; r < agent.origin.row + agent.agent->getSize() && !in_effect; ++r) {
                auto it = std::find(effect.cells.begin(), effect.cells.end(), Cell{c, r});
                if (it != effect.cells.end()) {
                    // T7.3: "once per creature per turn" shares the enter trigger's bookkeeping.
                    if (effect.spell.zone_once_per_turn) applyZoneIfNewThisTurn(bm, effect, agent_idx);
                    else                                 applySpellEffect(bm, effect, agent_idx);
                    in_effect = true;
                }
            }
        }
    }

    // Vicious Mockery: an unused Mocked lapses at the end of the creature's own turn.
    {
        Agent::Conditions mc = bm.getAgentConditions(agent_idx);
        if (mc.mocked) {
            mc.mocked = false;
            bm.setAgentConditions(agent_idx, mc);
            log_("{} is no longer Mocked (turn ends)", agentName(bm, agent_idx));
        }
    }

    // Time Stop (SP7): one of the caster's extra turns is used up — or, the last one over (or the
    // caster down), time resumes. The GUI asked takesTimeStopTurn before this to keep the turn.
    if (Agent::Conditions tc = bm.getAgentConditions(agent_idx); tc.time_stop) {
        if (tc.time_stop_turns > 0 && bm.getAgentStats(agent_idx).hp_cur > 0) {
            --tc.time_stop_turns;
            bm.setAgentConditions(agent_idx, tc);
            log_("Time Stop: {} takes another turn ({} more after it)", agentName(bm, agent_idx), tc.time_stop_turns);
        } else {
            endTimeStop(bm, agent_idx, std::format("{}'s last turn ends", agentName(bm, agent_idx)));
        }
    }

    // Absorb Elements: a stored melee rider not spent on this turn is gone.
    if (Agent::Conditions ae = bm.getAgentConditions(agent_idx); ae.absorb_rider_armed) {
        ae.absorb_rider_armed = false;
        ae.absorb_rider_dice  = 0;
        ae.absorb_rider_type  = -1;
        bm.setAgentConditions(agent_idx, ae);
        log_("{}'s Absorb Elements charge fades unused", agentName(bm, agent_idx));
    }

    // ── Aasimar Celestial Revelation (MS5, D6) ───────────────────────────────────
    // Inner Radiance sears each non-ally within 10 ft as the Aasimar's turn ends.
    (void)innerRadianceTick(bm, agent_idx);
    // Necrotic Shroud's Frightened lasts until the end of the Aasimar's next turn: by now its
    // duration has ticked once at this turn's start (2 → 1), so this is that next turn ending.
    for (std::size_t i = 0; i < conditions_.mutableAll().size();) {
        const ActiveAgentCondition& ac = conditions_.mutableAll()[i];
        if (ac.caster_idx == agent_idx && ac.ends_at_caster_turn_end && ac.turns_remaining <= 1) {
            const ActiveAgentCondition ended = ac;   // copy: removal erases the slot
            removeAgentCondition(bm, ended.condition_id);
            log_("{} is no longer {} ({}'s turn ends)", agentName(bm, ended.agent_idx),
                 ended.condition_name, agentName(bm, agent_idx));
            continue;   // the same index now holds the next condition
        }
        ++i;
    }

    // ── Hold Person / Hold Monster: end-of-turn "shrug off" save ─────────────────
    // Conditions flagged save_at_end_of_turn repeat their save at the END of the affected
    // creature's turn (RAW), not the start — beginTurn deliberately skips them. A success ends the
    // condition now, so the creature can act again starting on its NEXT turn. Iterate by index
    // (removeAgentCondition mutates conditions_.all()) and stop after the first: a creature
    // makes at most one such save per turn.
    for (std::size_t i = 0; i < conditions_.mutableAll().size(); ++i) {
        ActiveAgentCondition& active_cond = conditions_.mutableAll()[i];
        if (active_cond.agent_idx != agent_idx) continue;
        if (!active_cond.save_at_end_of_turn) continue;
        if (active_cond.save_repeat_turns == -1) continue;                            // never saves
        if (active_cond.next_save_turn > 0) { --active_cond.next_save_turn; break; }  // not yet

        // Save modifier + advantage/disadvantage, mirroring the beginTurn save loops.
        RecRollScope rec_cs(*ctx_.rec_, "save", agent_idx, active_cond.caster_idx, active_cond.condition_name);   // Step 5d
        int  save_mod = saveModFor(bm, agent_idx, active_cond.save_ability);
        bool save_adv = saveAdvantageFor(bm, agent_idx, active_cond.save_ability) ||
                        conditionSaveAdvantage(bm, agent_idx, active_cond.condition_name);
        bool save_dis = curseSaveDisadvantage(bm, agent_idx, active_cond.save_ability);
        int  save_d20 = d20TestFor(bm, agent_idx, save_adv, save_dis);   // Halfling Luck
        int  save_total = save_d20 + save_mod;
        save_total = applyIndomitableMight(bm, agent_idx, active_cond.save_ability, save_total);
        rec_cs.d20(save_total, active_cond.save_dc, save_total >= active_cond.save_dc ? "success" : "fail", false, save_d20 == 1);
        const int save_dc = active_cond.save_dc;

        auto ability_name = [](SaveAbility_t ab) -> std::string {
            switch (ab) {
                case SaveStr: return "STR"; case SaveDex: return "DEX"; case SaveCon: return "CON";
                case SaveInt: return "INT"; case SaveWis: return "WIS"; default: return "CHA";
            }
        };

        if (save_total >= save_dc) {
            // Copy first — removeAgentCondition erases the slot and its teardown may cascade.
            ActiveAgentCondition ended = active_cond;
            removeAgentCondition(bm, ended.condition_id);
            dropCasterConcentrationIfLastTarget(bm, ended);
            log_("{} save vs {} (end of turn) — rolled {} + {} = {} vs DC {} — SAVED! ({} ends)",
                 ability_name(ended.save_ability), ended.condition_name,
                 save_d20, save_mod, save_total, save_dc, ended.condition_name);
            if (ended.condition_name == "Charmed" || ended.condition_name == "Frightened")
                charmFearSaveSucceeded(bm, agent_idx);   // Beguiling Twist's trigger
        } else if (!active_cond.fail_into.empty()) {
            // Escalation (Sleep): the failed save swaps this condition for `fail_into` for the rest
            // of the duration — same caster, spell, DC and on-damage rule, and no further saves.
            // Copy first: removeAgentCondition erases the slot. The old one ends before the new one
            // lands, so the record reads "<old> off, <new> on".
            ActiveAgentCondition next = active_cond;
            log_("{} save vs {} (end of turn) — rolled {} + {} = {} vs DC {} — FAILED → {}",
                 ability_name(next.save_ability), next.condition_name,
                 save_d20, save_mod, save_total, save_dc, next.fail_into);
            removeAgentCondition(bm, next.condition_id);
            next.condition_name      = next.fail_into;
            next.fail_into.clear();
            next.condition_id        = -1;
            next.save_repeat_turns   = -1;
            next.next_save_turn      = -1;
            next.save_at_end_of_turn = false;
            (void)addAgentCondition(bm, next);
        } else {
            active_cond.next_save_turn = std::max(0, active_cond.save_repeat_turns - 1);
            log_("{} save vs {} (end of turn) — rolled {} + {} = {} vs DC {} — FAILED",
                 ability_name(active_cond.save_ability), active_cond.condition_name,
                 save_d20, save_mod, save_total, save_dc);
        }
        break;  // one save per turn
    }
}

// After a spell-applied condition ends (the target saved out of it), drop the caster's
// concentration IFF this was the last remaining target still affected by that same spell.
// `ended` must already be removed from conditions_.all(). Shared by beginTurn's start-of-turn
// save loop and endTurn's end-of-turn (Hold Person) save loop.
void CombatEngine::dropCasterConcentrationIfLastTarget(BattleMap& bm, const ActiveAgentCondition& ended) noexcept
{
    const auto& agents = bm.placedAgents();
    if (ended.caster_idx < 0 || ended.caster_idx >= static_cast<int>(agents.size())) return;
    Agent::Conditions caster_cond = bm.getAgentConditions(ended.caster_idx);
    if (!caster_cond.concentrating) return;

    // Any other tracked condition from the same spell (same caster + spell) keeps concentration up.
    for (const auto& other_cond : conditions_.all()) {
        if (other_cond.caster_idx == ended.caster_idx &&
            other_cond.spell_idx  == ended.spell_idx  &&
            other_cond.condition_id != ended.condition_id) {
            log_("{} maintains concentration on spell (still has other affected targets)",
                 agentName(bm, ended.caster_idx));
            return;
        }
    }
    caster_cond.concentrating    = false;
    caster_cond.concentrating_on = "";
    bm.setAgentConditions(ended.caster_idx, caster_cond);
    log_("{} drops concentration on spell (no more affected targets)", agentName(bm, ended.caster_idx));
}

// ─────────────────────────────────────────────────────────────────────────────
//  Round execution
// ─────────────────────────────────────────────────────────────────────────────

std::vector<AttackResult> CombatEngine::runRound(
    BattleMap& bm, const std::vector<TurnActions>& turns)
{
    std::vector<AttackResult> results;
    const int n = static_cast<int>(bm.placedAgents().size());

    // Reset per-turn flags at the start of the round
    for (int i = 0; i < n; ++i) {
        bm.placedAgents()[static_cast<std::size_t>(i)].agent->setReactionUsed(false);

        // Refill the bonus-action budget (RL/headless path; beginTurn covers the GUI path).
        resetBonusActions(bm, i);

        // Reset per-round Barbarian flags (per-turn flags reset in beginTurn)
        Agent::Conditions cond = bm.getAgentConditions(i);
        cond.berserker_frenzy_used = false;
        cond.zealot_divine_fury_used = false;
        cond.brutal_strike_available = false;
        cond.brutal_strike_used_this_turn = false;
        cond.brutal_strike_declared = false;
        cond.stunning_strike_available = false;
        cond.stunning_strike_used = false;
        cond.psionic_strike_available = false;
        cond.psionic_strike_used = false;
        cond.psychic_blades_available = false;
        cond.psychic_blades_used = false;
        cond.hand_of_harm_available = false;
        cond.hand_of_harm_used = false;
        cond.hand_of_harm_last_target = -1;
        cond.divine_smite_available = false;
        cond.divine_smite_used = false;
        cond.eldritch_smite_available = false;
        cond.eldritch_smite_used = false;
        cond.hurl_through_hell_available = false;
        cond.lifedrinker_available = false;
        cond.lifedrinker_used = false;
        cond.war_magic_used = false;
        cond.open_hand_rider_available = false;
        cond.open_hand_rider_used = false;
        cond.quivering_palm_available = false;
        cond.fleet_step_used = false;
        cond.hamstrung = false;
        cond.sundering_target_idx = -1;
        cond.staggered_next_save = false;
        // Weapon Mastery fallback resets (also consumed on-use / in Agent::turn()).
        cond.sapped = false;
        cond.sap_used_this_turn = false;
        cond.slowed = false;
        cond.slow_used_this_turn = false;
        cond.vex_target_idx = -1;
        cond.vex_used_this_turn = false;
        cond.push_available = false;
        cond.push_used_this_turn = false;
        cond.poison_used_this_turn = false;
        cond.topple_available = false;
        cond.topple_used_this_turn = false;
        cond.cleave_available = false;
        cond.cleave_used_this_turn = false;
        bm.setAgentConditions(i, cond);
    }

    for (const TurnActions& t : turns) {
        if (t.agent_idx < 0 || t.agent_idx >= n) continue;

        // Incapacitated agents (0 hp) skip their turn entirely.
        if (bm.getAgentStats(t.agent_idx).hp_cur <= 0) continue;

        // Retrieve the acting agent's shared_ptr through the span.
        auto& actor = bm.placedAgents()[static_cast<std::size_t>(t.agent_idx)];

        // ── Action ────────────────────────────────────────────────────────
        actor.agent->action();
        for (const Attack& atk : t.attacks) {
            AttackResult r = executeAction(bm, atk);
            if (r.valid) {
                int tgt = atk.target_idx;
                if (tgt >= 0 && tgt < n) {
                    auto& tgt_agent = bm.placedAgents()[static_cast<std::size_t>(tgt)];
                    if (!tgt_agent.agent->hasUsedReaction()) {
                        tgt_agent.agent->reaction();
                        tgt_agent.agent->setReactionUsed(true);
                    }
                }
            }
            results.push_back(std::move(r));
        }
        for (const SpellAction& sa : t.spell_actions) {
            (void)executeSpell(bm, sa);
        }

        // ── Bonus action ──────────────────────────────────────────────────
        actor.agent->bonusAction();
        // Keep the bonus-action budget honest in the batch path. A bonus_attacks list is
        // ONE bonus action's worth of strikes (e.g. an off-hand attack, or a Flurry's two
        // hits), so spend once for the whole block; likewise one per bonus spell. Execution
        // is not blocked here — availableAttacks() is responsible for action-space legality.
        if (!t.bonus_attacks.empty()) (void)spendBonusAction(bm, t.agent_idx);
        for (const Attack& atk : t.bonus_attacks) {
            AttackResult r = executeAction(bm, atk);
            if (r.valid) {
                int tgt = atk.target_idx;
                if (tgt >= 0 && tgt < n) {
                    auto& tgt_agent = bm.placedAgents()[static_cast<std::size_t>(tgt)];
                    if (!tgt_agent.agent->hasUsedReaction()) {
                        tgt_agent.agent->reaction();
                        tgt_agent.agent->setReactionUsed(true);
                    }
                }
            }
            results.push_back(std::move(r));
        }
        for (const SpellAction& sa : t.bonus_spells) {
            (void)spendBonusAction(bm, t.agent_idx);
            (void)executeSpell(bm, sa);
        }

        // ── Movement ──────────────────────────────────────────────────────
        actor.agent->walk();
        actor.agent->fly();
    }

    return results;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Death saves
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::rollDeathSave(BattleMap& bm, int idx) noexcept
{
    auto agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    const auto& agent = agents[static_cast<std::size_t>(idx)];
    const auto& stats = agent.agent->getStats();

    Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!cond.unconscious || cond.dead || cond.stabilized) {
        log_("[DEATH SAVE SKIP] {} - unconscious={}, dead={}, stabilized={}",
             agentName(bm, idx), cond.unconscious, cond.dead, cond.stabilized);
        return;
    }
    log_("[DEATH SAVE ROLL] {} rolling death save (current: {}/3 successes, {}/3 failures)",
         agentName(bm, idx), cond.death_save_successes, cond.death_save_failures);

    int con_mod = (stats.con - 10) / 2;
    if (stats.con < 10 && (stats.con - 10) % 2 != 0) --con_mod;
    // Durable (general feat) Defy Death and Reborn Deathless Nature: Advantage on Death Saving Throws.
    // Halfling Luck rerolls a natural 1 (D10).
    // The encounter record (Step 5d): the death save.
    RecRollScope rec_death(*ctx_.rec_, "death_save", idx, -1, "Death Save");
    if (stats.hasDeathSaveAdvantage()) ctx_.rec_->advSource(+1, "Death Save Advantage");
    int death_d20 = d20Test(stats.hasLuck(), stats.hasDeathSaveAdvantage(), false, agentName(bm, idx));
    int death_total = death_d20 + con_mod;
    rec_death.modifier("CON", con_mod);
    rec_death.d20(death_total, 10, (death_d20 == 20 || (death_d20 != 1 && death_total >= 10)) ? "success" : "fail",
                  death_d20 == 20, death_d20 == 1);

    if (death_d20 == 20) {
        cond.stabilized = true;
        cond.death_save_successes = 3;
        bm.setAgentConditions(idx, cond);
        log_("Death save (on damage): NATURAL 20! Character automatically stabilizes");
    } else if (death_d20 == 1) {
        cond.death_save_failures += 2;
        if (cond.death_save_failures >= 3) {
            cond.dead = true;
            log_("Death save (on damage): NATURAL 1! Character dies");
        } else {
            log_("Death save (on damage): Natural 1 (2 failures) — {}/3 failures", cond.death_save_failures);
        }
        bm.setAgentConditions(idx, cond);
    } else if (death_total >= 10) {
        cond.death_save_successes++;
        if (cond.death_save_successes >= 3) {
            cond.stabilized = true;
            log_("Death save (on damage): SUCCESS (stabilized) — {}/3 successes", cond.death_save_successes);
        } else {
            log_("Death save (on damage): SUCCESS — {}/3 successes", cond.death_save_successes);
        }
        bm.setAgentConditions(idx, cond);
    } else {
        cond.death_save_failures++;
        if (cond.death_save_failures >= 3) {
            cond.dead = true;
            log_("Death save (on damage): FAILED — Character dies");
        } else {
            log_("Death save (on damage): FAILED — {}/3 failures", cond.death_save_failures);
        }
        bm.setAgentConditions(idx, cond);
    }
}

// ── NPC automation turn driver (NPC_AUTOMATION_PLAN.md Step 2) ────────────────
// Lowercase a spell name for classification_ignore_spells membership tests, so hand-authored stat-block
// capitalization ("Animal Friendship" vs "Animal friendship") can never miss the ignore list.
static std::string npcLowerName(std::string s) noexcept
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

NpcAutomationStrategy CombatEngine::resolveStrategy(const BattleMap& bm, int agent_idx) const noexcept
{
    return npcDecide(bm, agent_idx).strategy;
}

NpcDecision CombatEngine::npcDecide(const BattleMap& bm, int agent_idx) const noexcept
{
    // The difficulty-level → role → strategy override (NPC_AUTOMATION_PLAN.md "Difficulty is an
    // OVERRIDE"). Level 0 = manual: the per-agent strategy field rules. Levels 1+ IGNORE the field and
    // resolve a strategy from npcClassifyRole + the level, leaving the executors untouched.
    NpcDecision d;
    npc_.setPolicyError(nullptr);   // only this decision's policy error is reported
    d.agent_idx = agent_idx;
    d.level     = bm.getAgentNpcAutomationDifficulty(agent_idx);
    d.archetype = npcClassifyArchetype(bm, agent_idx);
    if (d.level <= 0) {
        d.strategy = bm.getAgentNpcAutomationStrategy(agent_idx);
        // The manual Policy strategy asks the installed policy; with none (or no legal pick) it fights Simple.
        if (d.strategy == NpcAutomationStrategy::Policy && !npcPolicyPick(bm, agent_idx, d))
            d.strategy = NpcAutomationStrategy::Simple;
        return d;
    }
    // Level 4's Buff rule (Step 5b S7): the turn becomes a Buff macro-action, run by runNpcTurn.
    const auto level4Buff = [&] {
        if (NpcMacroAction buff; npcLevel4BuffPick(bm, agent_idx, d.strategy, buff)) {
            d.has_macro  = true;
            d.macro      = buff;
            d.macro_text = describeMacroAction(bm, agent_idx, buff);
        }
    };
    if (d.level <= 4) {
        d.strategy = resolveHeuristicStrategy(bm, agent_idx, d.level);
        if (d.level == 4) level4Buff();
        return d;
    }

    // Levels 5/6 are the learned policies. With no model loaded, clamp to the best heuristic level and
    // say so ONCE per engine so a DM who dialed 5 knows what is actually running.
    if (!npcModelsLoaded()) {
        if (!npc_.nnLevelWarned()) {
            npc_.markNnLevelWarned();
            log_("NPC automation: difficulty Level {} policy is not yet trained — using Level 4 heuristics.",
                 d.level);
        }
        d.strategy = resolveHeuristicStrategy(bm, agent_idx, 4);
        level4Buff();
        return d;
    }

    // The fallback chain (NPC_LEARNING_PLAN.md Step 4). Every rung applies the same actionability test.
    const auto ok = [&](NpcAutomationStrategy s) { return npcStrategyActionable(bm, agent_idx, s); };
    // Rungs 1-2: an installed policy ranks the macro-actions (Step 5); it replaces the stand-in models.
    if (npc_.policy()) {
        if (npcPolicyPick(bm, agent_idx, d)) return d;
    } else {
        // Rungs 1-2 (Step 4 stand-in): the archetype's model, top choice first, then down its ranking.
        const auto& ranked = npc_.model(d.archetype);
        for (std::size_t i = 0; i < ranked.size(); ++i) {
            if (!ok(ranked[i])) continue;
            d.rung     = i == 0 ? NpcFallbackRung::TreeTop : NpcFallbackRung::TreeRanked;
            d.strategy = ranked[i];
            return d;
        }
    }
    // Rung 3: the archetype's own strategies, then its secondary archetypes'.
    for (NpcArchetype a : npcArchetypeChain(d.archetype))
        for (NpcAutomationStrategy s : npcArchetypeStrategies(a))
            if (ok(s)) {
                d.rung     = NpcFallbackRung::Archetype;
                d.strategy = s;
                return d;
            }
    // Rung 4: the Level 4 resolver, when what it picks has work to do. Rung 5: Simple.
    const NpcAutomationStrategy l4 = resolveHeuristicStrategy(bm, agent_idx, 4);
    if (ok(l4)) {
        d.rung     = NpcFallbackRung::Level4;
        d.strategy = l4;
        return d;
    }
    d.rung     = NpcFallbackRung::Simple;
    d.strategy = NpcAutomationStrategy::Simple;
    return d;
}

NpcAutomationStrategy CombatEngine::resolveHeuristicStrategy(const BattleMap& bm, int agent_idx,
                                                             int eff) const noexcept
{
    const NpcRole role = npcClassifyRole(bm, agent_idx);
    if (eff <= 1 || role == NpcRole::Melee)     // L1: everyone Simple; melee stays Simple at every level
        return NpcAutomationStrategy::Simple;

    if (role == NpcRole::Ranged) {
        // L4 upgrades a ranged agent that owns stealth tools to the ambusher; otherwise kite at range.
        if (eff >= 4 && npcHasStealthTools(bm, agent_idx)) return NpcAutomationStrategy::PreferHide;
        return NpcAutomationStrategy::PreferRange;
    }

    // Caster.
    if (eff >= 4) {
        // L4 resolves DYNAMICALLY: probe the LIVE planners in priority order Heal → Control → Support and
        // pick the first with an actionable plan (castable right now, or worth approaching for). Probing
        // the planners themselves — not a parallel capability heuristic — guarantees the resolved executor
        // actually finds work, and a healer whose allies are all healthy flows on to Control/Support
        // instead of dead-ending in the weapon fallback. State-dependent, so runNpcTurn stamps this
        // resolution onto the parked turn and a resume reuses it (NpcTurnState::resolved_strategy) —
        // a mid-park state change can never re-route the resume into the wrong executor.
        const auto actionable = [](const NpcCastPlan& p) noexcept {
            return p.spell_idx >= 0 || p.approach_target >= 0;
        };
        if (actionable(npcPlanHealCast(bm, agent_idx)))    return NpcAutomationStrategy::PreferHeal;
        if (actionable(npcPlanControlCast(bm, agent_idx))) return NpcAutomationStrategy::PreferControl;
        if (actionable(npcPlanSupportCast(bm, agent_idx))) return NpcAutomationStrategy::PreferSupport;
        // Nothing to heal/control/support → fall through to the L3 rule (blast, else kite).
    }
    if (eff >= 3 && npcHasCastableAoeSpell(bm, agent_idx))   // L3+: blast when an AoE is castable now
        return NpcAutomationStrategy::PreferAOE;
    // C17 (Step 5c.7a): L4 casts a damage spell that spends no slot (a cantrip) in place of a weapon.
    if (eff >= 4) {
        const NpcCastPlan b = npcPlanBlastCast(bm, agent_idx);
        if (b.spell_idx >= 0 || b.approach_target >= 0) return NpcAutomationStrategy::PreferBlast;
    }
    return NpcAutomationStrategy::PreferRange;               // L2 baseline caster behaviour
}

int CombatEngine::npcCommandFleeSource(int agent_idx) const noexcept
{
    for (const auto& ac : conditions_.all())
        if (ac.agent_idx == agent_idx && ac.condition_name == "CommandFlee" && ac.caster_idx >= 0)
            return ac.caster_idx;
    return -1;
}

int CombatEngine::commandMoveSource(int agent_idx) const noexcept
{
    for (const auto& ac : conditions_.all())
        if (ac.agent_idx == agent_idx && ac.caster_idx >= 0
            && (ac.condition_name == "CommandFlee" || ac.condition_name == "CommandApproach"))
            return ac.caster_idx;
    return -1;
}

FlowStatus CombatEngine::runCompanionDodgeTurn(BattleMap& bm, int agent_idx)
{
    NpcTurnState& st = npc_.turn();
    if (st.active && st.agent_idx == agent_idx && st.companion_dodge_done) {   // resume after an OA
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }
    st = NpcTurnState{};
    st.active    = true;
    st.agent_idx = agent_idx;
    st.companion_dodge_done = true;   // BEFORE the move: a park→resume just ends the turn
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    bm.placedAgents()[static_cast<std::size_t>(agent_idx)].agent->initMovement(
        s.speed_walk, s.speed_fly, s.speed_swim, s.speed_burrow);

    Agent::Conditions c = bm.getAgentConditions(agent_idx);
    c.dodging = true;
    bm.setAgentConditions(agent_idx, c);
    log_("{} takes the Dodge action (not commanded)", agentName(bm, agent_idx));
    recordNpcAnnounce(agent_idx, -1, std::format("{} dodges!", agentName(bm, agent_idx)));

    // Close to striking distance of the nearest enemy (its natural weapon, slot 0), fewest steps; if no
    // striking cell is reachable, the reachable cell nearest it.
    const int t = npcSelectTarget(bm, agent_idx, false, NpcTargetPriority::Nearest);
    if (t >= 0) {
        const auto& pa = bm.placedAgents();
        const MovementType mt = npcMovementType(bm, agent_idx);
        const Agent* a  = pa[static_cast<std::size_t>(agent_idx)].agent.get();
        const int budget = mt == MovementType::Fly  ? a->getFlyRemaining()
                         : mt == MovementType::Swim ? a->getSwimRemaining() : a->getWalkRemaining();
        const Cell me = pa[static_cast<std::size_t>(agent_idx)].origin;
        const int  ms = a->getSize();
        const Cell tg = pa[static_cast<std::size_t>(t)].origin;
        const int  ts = pa[static_cast<std::size_t>(t)].agent->getSize();
        const Weapon w = bm.getAgentWeapons(agent_idx).front();
        Cell dest = me;
        int  bestDist = footprintDistance(me, ms, tg, ts), bestSteps = 0;
        bool striking = canAttack(w, bm, me, ms, tg, ts, false);
        if (!striking) {
            for (const Cell& cc : bm.reachableCells(me, ms, budget, mt, agent_idx)) {
                const int  d     = footprintDistance(cc, ms, tg, ts);
                const int  steps = std::max(std::abs(cc.col - me.col), std::abs(cc.row - me.row));
                const bool hit   = d >= 1 && canAttack(w, bm, cc, ms, tg, ts, false);
                if ((hit && !striking) || (hit == striking && (d < bestDist || (d == bestDist && steps < bestSteps)))) {
                    striking = hit; bestDist = d; bestSteps = steps; dest = cc;
                }
            }
        }
        if (dest != me && beginMove(bm, agent_idx, dest, mt) == FlowStatus::AwaitingDecision)
            return FlowStatus::AwaitingDecision;
    }
    st = NpcTurnState{};
    return FlowStatus::Completed;
}

FlowStatus CombatEngine::runFleeTurn(BattleMap& bm, int agent_idx, int fear_idx)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n || fear_idx < 0 || fear_idx >= n)
        return FlowStatus::Completed;

    NpcTurnState& st = npc_.turn();
    // Resume after a parked OA on the way out: the flee move already resolved during advanceMove, so just
    // end the turn (Command Flee grants no action). Guarded on flee_move_launched (mirrors cast_moving).
    if (st.active && st.agent_idx == agent_idx && st.flee_move_launched) {
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }

    // Fresh flee turn: seed the agent's OWN movement budget (the one moveAgent/reachableCells read), exactly
    // as runWeaponTurn does — beginTurn only seeds the parallel engine budget, and headless RL has no GUI
    // _reset_movement to seed this one.
    st = NpcTurnState{};
    st.active    = true;
    st.agent_idx = agent_idx;
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    bm.placedAgents()[static_cast<std::size_t>(agent_idx)].agent->initMovement(
        s.speed_walk + ambushersLeapFt(bm, agent_idx), s.speed_fly, s.speed_swim, s.speed_burrow);

    const auto& pa  = bm.placedAgents();
    const Cell  me  = pa[static_cast<std::size_t>(agent_idx)].origin;
    const int   ms  = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
    const Cell  src = pa[static_cast<std::size_t>(fear_idx)].origin;
    const int   ss  = pa[static_cast<std::size_t>(fear_idx)].agent->getSize();
    const int   budget = pa[static_cast<std::size_t>(agent_idx)].agent->getWalkRemaining();

    // Among all reachable cells, pick the one that MAXIMISES footprint distance from the fear source
    // (running away by the fastest available route). reachableCells only ever returns passable, unobstructed
    // cells, so the winner is by construction a clear cell — satisfying the "flee to a clear area" fallback
    // when a straight line away is blocked. Ties → the farthest-travelled cell (commit to the getaway).
    Cell dest = me;
    int  bestAway = footprintDistance(me, ms, src, ss);
    int  bestSteps = 0;
    for (const Cell& c : bm.reachableCells(me, ms, budget, MovementType::Walk, agent_idx)) {
        const int away  = footprintDistance(c, ms, src, ss);
        const int steps = std::max(std::abs(c.col - me.col), std::abs(c.row - me.row));
        if (away > bestAway || (away == bestAway && steps > bestSteps)) {
            bestAway = away; bestSteps = steps; dest = c;
        }
    }

    if (dest == me) {   // boxed in — nowhere farther to run; the turn is spent (no action either way)
        log_("Command (Flee): {} is cornered and cannot get farther from {}",
             agentName(bm, agent_idx), agentName(bm, fear_idx));
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }

    log_("Command (Flee): {} flees from {}", agentName(bm, agent_idx), agentName(bm, fear_idx));
    recordNpcAnnounce(agent_idx, fear_idx,
        std::format("{} flees from {}!", agentName(bm, agent_idx), agentName(bm, fear_idx)));
    st.flee_move_launched = true;   // set BEFORE beginMove so a park→resume ends the turn (no re-flee)
    if (beginMove(bm, agent_idx, dest, MovementType::Walk) == FlowStatus::AwaitingDecision)
        return FlowStatus::AwaitingDecision;

    st = NpcTurnState{};            // move resolved inline → flee complete, no action taken
    return FlowStatus::Completed;
}

void CombatEngine::npcSeedTurnMovement(BattleMap& bm, int agent_idx)
{
    if (npc_.movementSeededFor() == agent_idx) return;   // seeded ahead of the buff phase (Step 5b A5)
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    Agent& a = *bm.placedAgents()[static_cast<std::size_t>(agent_idx)].agent;
    // Power Word Pain (T7.1): Speed at most 10 ft.
    const bool pained_now = bm.getAgentConditions(agent_idx).pained;
    const auto pain_cap = [pained_now](int ft) { return pained_now ? std::min(ft, 10) : ft; };
    a.initMovement(pain_cap(s.speed_walk + ambushersLeapFt(bm, agent_idx)), pain_cap(s.speed_fly),
                   pain_cap(s.speed_swim), pain_cap(s.speed_burrow));

    // A Prone NPC stands up first (SRD 5.2: half its Speed; Athlete 5 ft). Nothing else ever ends Prone
    // for an automated creature. Speed 0, or too little movement left, and it stays down.
    Agent::Conditions c = bm.getAgentConditions(agent_idx);
    if (c.prone && !c.unconscious && !c.dead) {
        const int speed = c.stunning_strike_slowed ? s.speed_walk / 2 : s.speed_walk;
        const int cost  = s.hasFeat("Athlete") ? 5 : speed / 2;
        if (speed > 0 && a.getWalkRemaining() >= cost) {
            const auto raw = a.rawMovement();
            a.addMovement(-std::min(cost, raw[0]), -std::min(cost, raw[1]),
                          -std::min(cost, raw[2]), -std::min(cost, raw[3]));
            (void)spendWalk(agent_idx, cost);
            endProne(bm, agent_idx);   // records condition_off
            log_("{} stands up, spending {} feet of movement", agentName(bm, agent_idx), cost);
        }
    }
}

std::vector<int> CombatEngine::npcCastableSpells(const BattleMap& bm, int agent_idx) const
{
    std::vector<int> out = availableCastableSpells(bm, agent_idx);
    // While its storm lasts, Call Lightning is re-bolted (npcTryCallLightningBolt), never cast again.
    // Likewise a spell whose sub_action is on offer (T7.4, npcTryRepeatAction).
    if (const int cl = repeatActionSpellIdx(bm, agent_idx); cl >= 0) std::erase(out, cl);
    if (hasBonusAction(bm, agent_idx)) return out;
    const auto spells = bm.getAgentSpells(agent_idx);
    std::erase_if(out, [&](int si) {
        return spells[static_cast<std::size_t>(si)].casting_time == Spell::BonusAction;
    });
    return out;
}

FlowStatus CombatEngine::runNpcTurn(BattleMap& bm, int agent_idx)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;

    // A buff-phase cast that parked (Step 5b) resumes this same turn: not fresh, and it skips the phase.
    const bool buffResume = npc_.buffParkedFor(agent_idx);
    const bool freshTurn  = !npc_.turnActiveFor(agent_idx) && !buffResume;
    if (buffResume) npc_.setBuffParkedFor(-1);
    if (freshTurn)  npc_.setMovementSeededFor(-1);   // a stale seed from an abandoned turn never carries over

    // A fresh turn forgets the last decision, so a turn that never reaches the strategy resolver (a corpse,
    // Command Flee, a Forcecage escape) reports none rather than its predecessor's.
    if (freshTurn)
        npc_.lastDecision() = NpcDecision{};

    // A dead/downed/removed NPC must NOT act. Initiative can still hand a turn to a creature that was
    // killed earlier this round (or tombstoned/benched), and without this gate that corpse would run a
    // full strategy — Anastrasya, already dead, cast Hunger of Hadar. Mirror npcAttackable's in-play test
    // on the ACTOR: no HP, dead/unconscious condition, or out of play → end the turn immediately, taking
    // no action. Clear any parked turn state so a stale resume doesn't fire on the corpse next round.
    {
        const PlacedAgent& self = bm.placedAgents()[static_cast<std::size_t>(agent_idx)];
        const auto cond = bm.getAgentConditions(agent_idx);
        if (self.removed_from_play || self.on_deck ||
            bm.getAgentStats(agent_idx).hp_cur <= 0 || cond.dead || cond.unconscious) {
            if (npc_.turnActiveFor(agent_idx))
                npc_.turn() = NpcTurnState{};
            npc_.setMovementSeededFor(-1);
            ctx_.npc_recording_ = false;   // a parked turn's actor died mid-park — stop the event stream too
            return FlowStatus::Completed;
        }
        // An Invoke Duplicity illusion (5c.3) takes no turn of its own; it ends (RAW 2024) once its cleric
        // is Incapacitated or down.
        if (self.summon_spell == "Invoke Duplicity") {
            const int c = self.summoner_idx;
            const bool clericOk = c >= 0 && c < n && !bm.placedAgents()[static_cast<std::size_t>(c)].removed_from_play &&
                                  bm.getAgentStats(c).hp_cur > 0 && [&] {
                                      const auto cc = bm.getAgentConditions(c);
                                      return !(cc.dead || cc.unconscious || cc.incapacitated || cc.paralyzed ||
                                               cc.stunned || cc.petrified);
                                  }();
            if (!clericOk) {
                bm.setAgentRemovedFromPlay(agent_idx, true);
                log_("{} fades (its cleric can't keep it up)", agentName(bm, agent_idx));
            }
            return FlowStatus::Completed;
        }
    }

    // Visual event stream (NpcVisualEvent): record everything this turn does so the GUI can play it
    // back as an animation. A FRESH turn drops any undrained events (headless callers never drain, so
    // the buffer stays bounded to one turn). Recording stays ON across a park — the parked action
    // resolves inside submitDecision and must record its outcome — and is cleared on every Completed
    // return below. The GUI drains via take_npc_visual_events() after every run_npc_turn return.
    if (freshTurn)
        ctx_.npc_visual_events_.clear();
    ctx_.npc_recording_ = true;
    ctx_.rec_->setDriver("npc");   // the encounter record (Step 5d): an automated turn

    // Command (Flee) overrides all strategy: the creature spends its whole turn running away from the fear
    // source and takes no action (Command RAW). Intercept BEFORE the strategy dispatch so it applies to any
    // NPC regardless of role. On a park→resume the flee flag routes back here (the condition persists until
    // the caster's next turn), and runFleeTurn's flee_move_launched guard ends the turn without re-fleeing.
    const int fearIdx = npcCommandFleeSource(agent_idx);
    if (fearIdx >= 0) {
        const FlowStatus fs = runFleeTurn(bm, agent_idx, fearIdx);
        if (fs == FlowStatus::Completed) ctx_.npc_recording_ = false;
        return fs;
    }

    // Forcecage (NPC_AUTOMATION_PLAN.md Step 14): a trapped NPC — barred (can't walk out) or sealed in the
    // 10-ft box (can't even attack/cast out) — can do nothing this turn but attempt to teleport free. Try it
    // up front, on a FRESH turn only, BEFORE the normal strategy dispatch would waste the turn dashing into
    // the bars or casting a spell the box refuses. npcTeleportEscape spends the teleport and rolls the CHA
    // save inside teleportAgent; on a failure the attempt is still spent (RAW), so the turn ends either way.
    // With no teleport it falls through — the normal dispatch then finds it can't move/act and ends the turn.
    if (freshTurn) {
        const auto cond = bm.getAgentConditions(agent_idx);
        if ((cond.forcecaged || cond.forcecage_sealed) && npcTeleportEscape(bm, agent_idx)) {
            ctx_.npc_recording_ = false;
            return FlowStatus::Completed;
        }
    }

    // Beast Master (D9): an uncommanded Primal Companion's only action is Dodge. It still moves.
    if (companionRestricted(bm, agent_idx)) {
        const FlowStatus fs = runCompanionDodgeTurn(bm, agent_idx);
        if (fs == FlowStatus::Completed) ctx_.npc_recording_ = false;
        return fs;
    }

    // Load-or-resolve the strategy (NEVER the raw field — resolveStrategy is the single difficulty seam).
    // A parked turn REUSES the strategy that launched it: the dynamic Level-4 resolution probes live game
    // state, so re-resolving after that state changed mid-park (the heal landed, an enemy dropped) could
    // route the resume into the wrong executor. Fresh turns resolve normally.
    // A Policy turn carries its macro-action the same way (Step 5).
    NpcAutomationStrategy strategy;
    bool           hasMacro = false;
    NpcMacroAction macro{};
    if (npc_.turnActiveFor(agent_idx) && npc_.turn().resolved_strategy >= 0) {
        strategy = static_cast<NpcAutomationStrategy>(npc_.turn().resolved_strategy);
        hasMacro = npc_.turn().has_macro;
        macro    = npc_.turn().macro;
    } else if (buffResume) {
        // The buff phase parked on its cast and that cast has resolved: dispatch the turn it decided.
        strategy = npc_.lastDecision().strategy;
        hasMacro = npc_.lastDecision().has_macro;
        macro    = npc_.lastDecision().macro;
    } else {
        // Step 5c.3: the turn-start features (Steps of the Fey, Wild Shape, Invoke Duplicity, Mantle of
        // Inspiration), before the turn is decided, so the decision sees where and what the creature now
        // is. Preserve Life or Bastion of Law take the Action, and the turn ends there (its spare Bonus
        // Action still goes below). A bystander (configured No-op) does none of it.
        if (freshTurn && bm.placedAgents()[static_cast<std::size_t>(agent_idx)].npc_automation_strategy !=
                             NpcAutomationStrategy::NoOp) {
            const std::string spent = npcTurnStartFeatures(bm, agent_idx);
            if (!spent.empty()) {
                NpcDecision d{};
                d.agent_idx  = agent_idx;
                d.archetype  = npcClassifyArchetype(bm, agent_idx);
                d.macro_text = spent;   // the trace / Playback HUD show the feature
                npc_.lastDecision() = d;
                npc_.turn() = NpcTurnState{};
                npcSpareBonusAction(bm, agent_idx);
                if (canCommandCompanion(bm, agent_idx)) (void)commandCompanion(bm, agent_idx);
                ctx_.npc_recording_ = false;
                return FlowStatus::Completed;
            }
        }
        npc_.lastDecision() = npcDecide(bm, agent_idx);   // the trace / Playback HUD read it back
        if (const std::exception_ptr err = takeNpcPolicyError()) {   // the policy threw: surface it
            ctx_.npc_recording_ = false;
            std::rethrow_exception(err);
        }
        strategy = npc_.lastDecision().strategy;
        hasMacro = npc_.lastDecision().has_macro;
        macro    = npc_.lastDecision().macro;

        // Step 5b: seed the turn's movement FIRST (A5: a buff's extra movement, Instinctive Pounce, must
        // survive into the turn), then the buff phase (S2), then the macro. A cowering NoOp turn buffs
        // nothing. The executors see the seed and skip their own fresh-turn seeding.
        if (freshTurn && strategy != NpcAutomationStrategy::NoOp) {
            npcSeedTurnMovement(bm, agent_idx);
            npc_.setMovementSeededFor(agent_idx);
            if (runNpcBuffPhase(bm, agent_idx) == FlowStatus::AwaitingDecision) {
                npc_.setBuffParkedFor(agent_idx);   // the resume skips the phase and dispatches
                return FlowStatus::AwaitingDecision;
            }
        }
    }

    // A Policy turn runs its macro-action; so does Level 4's Buff turn (Step 5b S7).
    const bool runMacro = hasMacro && (strategy == NpcAutomationStrategy::Policy || macro.kind == NpcMacroKind::Buff);
    const FlowStatus fs = runMacro
                        ? executeMacroAction(bm, agent_idx, macro)
                        : dispatchNpcTurn(bm, agent_idx, strategy);
    npc_.setMovementSeededFor(-1);   // the executors have seeded (or skipped) by now

    // Stamp the resolution onto a PARKED turn (stamped after dispatch because the executors reset
    // npc_.turn() when a fresh turn starts, which would wipe a pre-stamp). A completed turn cleared
    // npc_.turn(), so nothing is stamped and the next turn re-resolves.
    if (npc_.turnActiveFor(agent_idx)) {
        npc_.turn().resolved_strategy = static_cast<int>(strategy);
        npc_.turn().has_macro         = hasMacro;
        npc_.turn().macro             = macro;
    }
    // Step 5c.3: a Bonus Action the turn left unspent goes to Healing Light, War Priest, the Soulknife's
    // second blade or Bardic Inspiration, when the creature has one of them and a use for it.
    if (fs == FlowStatus::Completed && strategy != NpcAutomationStrategy::NoOp)
        npcSpareBonusAction(bm, agent_idx);
    // Beast Master (D9): a Bonus Action the turn left unspent commands the Primal Companion (Hunter's
    // Mark, the only real competitor, was cast by the turn itself if it wanted it).
    if (fs == FlowStatus::Completed && canCommandCompanion(bm, agent_idx))
        (void)commandCompanion(bm, agent_idx);
    if (fs == FlowStatus::Completed) ctx_.npc_recording_ = false;   // turn over → stop the visual event stream
    return fs;
}

FlowStatus CombatEngine::dispatchNpcTurn(BattleMap& bm, int agent_idx, NpcAutomationStrategy strategy)
{
    // Resume routing (single-cast turns): if a parked NPC turn is mid-flight for this agent and it was
    // launched as a spell cast (or its approach move), it MUST re-enter the SAME executor that launched it.
    // The recharge feature / spell slot that triggered the cast is expended once it launches, so the
    // fresh-turn heuristic would mis-route the resume. Route by strategy: the three caster strategies
    // re-enter runCasterTurn; everything else (PreferAOE + any strategy that took the Bucket-D recharge
    // route) re-enters runAoeTurn. A weapon-turn resume leaves both cast flags clear and falls through —
    // runWeaponTurn/runCasterTurn detect it via npc_.turn().
    if (npc_.turnActiveFor(agent_idx) &&
        (npc_.turn().cast_launched || npc_.turn().cast_moving)) {
        switch (strategy) {
            case NpcAutomationStrategy::PreferControl: return runCasterTurn(bm, agent_idx, CasterIntent::Control);
            case NpcAutomationStrategy::PreferHeal:    return runCasterTurn(bm, agent_idx, CasterIntent::Heal);
            case NpcAutomationStrategy::PreferSupport: return runCasterTurn(bm, agent_idx, CasterIntent::Support);
            case NpcAutomationStrategy::PreferBlast:   return runCasterTurn(bm, agent_idx, CasterIntent::Blast);
            default:                                   return runAoeTurn(bm, agent_idx);
        }
    }

    // No-op (bystander): take no action and no movement — cower in place and end the turn. Intercept
    // BEFORE the Bucket D recharge route so a cowering monster never fires a breath either. Clear any
    // parked turn state defensively (a No-op turn never parks a decision window).
    if (strategy == NpcAutomationStrategy::NoOp) {
        log_("{} cowers in place and takes no action.", agentName(bm, agent_idx));
        if (npc_.turnActiveFor(agent_idx))
            npc_.turn() = NpcTurnState{};
        return FlowStatus::Completed;
    }

    // Bucket D — rechargeable features (dragon breath etc.): whatever the base strategy, a monster with a
    // currently-available recharge AoE action should spend it as often as it recharges. Route through the
    // AoE executor (it prioritises the area breath, respects friendly-fire/ally-sparing, and falls back to
    // a weapon turn when the breath can't catch an enemy this turn). An expended breath is not "available",
    // so a dragon on cooldown correctly bites instead. PreferAOE already routes to runAoeTurn below.
    if (strategy != NpcAutomationStrategy::PreferAOE &&
        strategy != NpcAutomationStrategy::PreferHide &&
        strategy != NpcAutomationStrategy::PreferControl &&
        strategy != NpcAutomationStrategy::PreferHeal &&
        strategy != NpcAutomationStrategy::PreferSupport &&
        npcHasAvailableRechargeAoe(bm, agent_idx))
        return runAoeTurn(bm, agent_idx);

    // Each strategy is just a policy fed to the one shared executor (runWeaponTurn). New strategies add a
    // case + a policy, not a new turn driver. Until a strategy has a policy it falls through to Simple.
    NpcStrategyPolicy policy;   // defaults == Simple (preferMelee): Nearest target, best melee weapon, no kite
    switch (strategy) {
        case NpcAutomationStrategy::PreferTargetCaster:
            // Step 4: same executor, but target selection prioritises enemy spellcasters.
            policy.prefer_caster = true;
            break;
        case NpcAutomationStrategy::PreferRange:
            // Step 5: best ranged weapon, focus-fire the lowest-HP enemy, and kite to keep distance.
            policy.prefer_ranged = true;
            policy.kite          = true;
            policy.priority      = NpcTargetPriority::LowestHp;
            break;
        case NpcAutomationStrategy::PreferHide:
            // Step 7: a ranged ambusher. Best ranged weapon, focus-fire the lowest-HP enemy, but spend the
            // MINIMUM movement to reach range+LoS (kite stays false — the saved movement funds the retreat),
            // then run the Conceal tail to re-hide / go invisible each round. Route D flips kite on internally.
            policy.prefer_ranged = true;
            policy.priority      = NpcTargetPriority::LowestHp;
            policy.conceal       = true;
            break;
        case NpcAutomationStrategy::PreferAOE:
            // Step 6: cast the available area spell that catches the most enemies; this is NOT a weapon
            // turn — it has its own executor (and falls back to a Simple weapon turn when nothing is worth
            // blasting). Dispatch straight to it and skip the shared runWeaponTurn below.
            return runAoeTurn(bm, agent_idx);
        case NpcAutomationStrategy::PreferControl:
            // Step 8: crowd-control enemies. Caster turn — plan a control spell, cast once, weapon fallback.
            return runCasterTurn(bm, agent_idx, CasterIntent::Control);
        case NpcAutomationStrategy::PreferHeal:
            // Step 9: heal the most-wounded ally (downed first). Caster turn with the Heal planner.
            return runCasterTurn(bm, agent_idx, CasterIntent::Heal);
        case NpcAutomationStrategy::PreferSupport:
            // Step 10: buff allies that don't already carry the buff. Caster turn with the Support planner.
            return runCasterTurn(bm, agent_idx, CasterIntent::Support);
        case NpcAutomationStrategy::PreferBlast:
            // C17 (Step 5c.7a): a damage spell at an enemy. Caster turn with the Blast planner, weapon fallback.
            return runCasterTurn(bm, agent_idx, CasterIntent::Blast);
        case NpcAutomationStrategy::Simple:
        default:
            break;   // Simple == "preferMelee" (NPC_AUTOMATION_PLAN.md Step 3)
    }
    return runWeaponTurn(bm, agent_idx, policy);
}

// ── Simple strategy (= "preferMelee") ────────────────────────────────────────
// Average damage of a weapon's roll set (dice expectation + flat bonuses), used only to RANK weapons.
// Falls back to the convenience damage_dice fields when the roll vectors are empty (test/simple weapons).
// Shields return -1 (they make no attack) so they never win the ranking.
static double npcWeaponAvgDamage(const Weapon& w) noexcept
{
    if (w.is_shield) return -1.0;
    double avg = 0.0;
    bool   hasRolls = false;
    for (const auto& pr : w.physicalDamageRolls) {
        avg += pr.num_dice * (pr.die_size + 1) / 2.0 + pr.bonus;
        hasRolls = true;
    }
    for (const auto& mr : w.magicDamageRolls) {
        avg += mr.num_dice * (mr.die_size + 1) / 2.0 + mr.bonus;
        hasRolls = true;
    }
    if (!hasRolls)
        avg = w.damage_dice_count * (w.damage_dice + 1) / 2.0 + w.damage_modifier;
    return avg + w.bonus_damage;
}

int CombatEngine::npcSelectWeapon(const BattleMap& bm, int agent_idx) const noexcept
{
    const std::vector<Weapon> weapons = bm.getAgentWeapons(agent_idx);
    int bestMelee = -1; double bestMeleeDmg = -1.0;
    int bestAny   = -1; double bestAnyDmg   = -1.0;
    for (int i = 0; i < static_cast<int>(weapons.size()); ++i) {
        const Weapon& w = weapons[static_cast<std::size_t>(i)];
        if (w.is_shield) continue;
        const double dmg = npcWeaponAvgDamage(w);
        if (dmg > bestAnyDmg) { bestAnyDmg = dmg; bestAny = i; }
        if (w.type == WeaponType::Melee && dmg > bestMeleeDmg) { bestMeleeDmg = dmg; bestMelee = i; }
    }
    if (bestMelee >= 0) return bestMelee;       // prefer melee (Simple == preferMelee)
    return bestAny >= 0 ? bestAny : 0;          // ranged-only creature still acts; default to slot 0
}

int CombatEngine::npcSelectRangedWeapon(const BattleMap& bm, int agent_idx) const noexcept
{
    const std::vector<Weapon> weapons = bm.getAgentWeapons(agent_idx);
    int bestRanged = -1; double bestRangedDmg = -1.0;
    for (int i = 0; i < static_cast<int>(weapons.size()); ++i) {
        const Weapon& w = weapons[static_cast<std::size_t>(i)];
        if (w.is_shield || w.type != WeaponType::Ranged) continue;
        const double dmg = npcWeaponAvgDamage(w);
        if (dmg > bestRangedDmg) { bestRangedDmg = dmg; bestRanged = i; }
    }
    if (bestRanged >= 0) return bestRanged;     // prefer ranged (PreferRange == kite at distance)
    return npcSelectWeapon(bm, agent_idx);      // no ranged weapon: a melee-only creature still acts
}

// The automated Command word (WIN_PROB_PLAN W8a, NPC_RULES.md §3), first match wins:
//   Drop   — the target's best attack (highest average damage) is a held weapon (Weapon::droppable);
//   Grovel — the target, not already Prone, stands in the melee reach of one of the caster's allies;
//   Flee   — the target stands in the caster's own melee reach;
//   else Approach or Halt, 50/50 on the engine's seeded RNG.
// Melee reach is the longest melee weapon (5 ft at least), footprint to footprint, with line of
// sight; the ally must be on the map, conscious and not Incapacitated.
int CombatEngine::npcCommandWord(const BattleMap& bm, int caster_idx, int target_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (target_idx < 0 || target_idx >= n || caster_idx < 0 || caster_idx >= n) return 3;

    // Drop: the best attack is a held weapon.
    const std::vector<Weapon> weapons = bm.getAgentWeapons(target_idx);
    const Weapon* best = nullptr;
    double bestDmg = -1.0;
    for (const Weapon& w : weapons) {
        if (w.name.empty() || w.is_shield) continue;
        const double d = npcWeaponAvgDamage(w);
        if (d > bestDmg) { bestDmg = d; best = &w; }
    }
    if (best && best->droppable()) return 0;

    const PlacedAgent& tgt = agents[static_cast<std::size_t>(target_idx)];
    const int tsz = tgt.agent->getSize();
    auto reaches = [&](int j) {
        const PlacedAgent& a = agents[static_cast<std::size_t>(j)];
        int ft = 5;
        for (const Weapon& w : bm.getAgentWeapons(j))
            if (!w.is_shield && !w.name.empty() && w.type == WeaponType::Melee) ft = std::max(ft, w.reach_ft);
        const int asz = a.agent->getSize();
        return footprintDistance(a.origin, asz, tgt.origin, tsz) * 5 <= ft &&
               bm.hasLineOfSight(a.origin, asz, tgt.origin, tsz);
    };

    // Grovel: an ally of the caster's has the target in melee reach.
    if (!tgt.agent->getConditions().prone) {
        for (int j = 0; j < n; ++j) {
            if (j == caster_idx || j == target_idx || !rules::alliedFactions(bm, caster_idx, j)) continue;
            const PlacedAgent& a = agents[static_cast<std::size_t>(j)];
            if (a.removed_from_play || a.on_deck) continue;
            if (a.agent->getStats().hp_cur <= 0 || a.agent->getConditions().incapacitated) continue;
            if (reaches(j)) return 2;
        }
    }

    // Flee: the target is in the caster's own reach.
    if (reaches(caster_idx)) return 1;

    // Approach or Halt, a coin flip (on the encounter record, like every die).
    RecRollScope rec_roll(*ctx_.rec_, "other", caster_idx, target_idx, "Command word");
    return roll(2) == 1 ? 4 : 3;
}

bool CombatEngine::npcAttackable(const BattleMap& bm, int agent_idx, int target_idx) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (target_idx < 0 || target_idx >= n || target_idx == agent_idx) return false;
    const PlacedAgent& t = agents[static_cast<std::size_t>(target_idx)];
    if (t.removed_from_play || t.on_deck)          return false;   // tombstoned / reserve: not in play
    if (t.summon_spell == "Invoke Duplicity")      return false;   // an intangible illusion (5c.3)
    // Untouchable: out of reach. (Not the Forcecage seal — a boxed NPC still wants its enemies, to
    // teleport toward them; its attacks are filtered by availableAttacks / resolveAttack.)
    if (rules::untouchableApart(bm, agent_idx, target_idx)) return false;
    if (areAllies(bm, agent_idx, target_idx))      return false;   // enemy == any non-ally
    if (bm.getAgentStats(target_idx).hp_cur <= 0)  return false;
    const auto cond = bm.getAgentConditions(target_idx);
    if (cond.dead || cond.unconscious)             return false;
    if (darknessConceals(bm, agent_idx, agents[static_cast<std::size_t>(agent_idx)].origin, target_idx))
        return false;                                              // can't see into the darkness
    return true;
}

bool CombatEngine::npcIsCaster(const BattleMap& bm, int idx) const noexcept
{
    // A spellcaster is any agent with a COMBAT-RELEVANT known spell. The classification_ignore_spells
    // config list filters flavor / out-of-combat utility (a Centaur Warden whose only spell is Speak with
    // Animals is NOT a caster — neither for the difficulty resolver's role classification nor as a
    // PreferTargetCaster priority target). Names compare lowercased so capitalization can't miss.
    // An item-granted spell counts only while its item can pay for it (ENSPELLED E5): a fighter whose
    // Mace of Terror is spent goes back to fighting like one, rather than kiting as a "caster".
    if (idx < 0 || idx >= static_cast<int>(bm.placedAgents().size())) return false;
    if (rules::wildShapeBarsSpells(bm.getAgentStats(idx))) return false;   // a beast form fights as one
    const std::set<std::string>& ignore = npcClassificationIgnore();
    const PlacedAgent& pa = bm.placedAgents()[static_cast<std::size_t>(idx)];
    for (const Spell& sp : bm.getAgentSpells(idx)) {
        if (ignore.contains(npcLowerName(sp.name))) continue;
        if (sp.item_source != Spell::NoItem && !rules::itemSpellCastable(pa, sp)) continue;
        return true;
    }
    return false;
}

NpcRole CombatEngine::npcClassifyRole(const BattleMap& bm, int agent_idx) const noexcept
{
    // Role drives the difficulty-level → strategy mapping (NPC_AUTOMATION_PLAN.md). Deliberately coarse
    // (refinement is a planned follow-up): any combat-relevant spell ⇒ Caster; else any usable ranged
    // weapon ⇒ Ranged; else Melee.
    if (npcIsCaster(bm, agent_idx)) return NpcRole::Caster;
    for (const Weapon& w : bm.getAgentWeapons(agent_idx))
        if (!w.is_shield && w.type == WeaponType::Ranged) return NpcRole::Ranged;
    return NpcRole::Melee;
}

bool CombatEngine::npcHasStealthTools(const BattleMap& bm, int agent_idx) const noexcept
{
    // The tools npcClassifyConceal routes A-C run on. Route B's cover-cell reachability is deliberately
    // NOT probed here: it reads the live walk budget, which is unseeded at resolve time (the executor
    // seeds it), and the conceal tail already copes with "no cover reachable" by ending the turn exposed.
    return npcFindSelfInvisSpell(bm, agent_idx, Spell::BonusAction) >= 0
        || npcFindSelfInvisSpell(bm, agent_idx, Spell::Action)      >= 0
        || bm.getAgentStats(agent_idx).has_cunning_action;
}

int CombatEngine::npcSelectTarget(const BattleMap& bm, int agent_idx, bool prefer_caster,
                                  NpcTargetPriority priority) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return -1;
    const Cell myOrigin = agents[static_cast<std::size_t>(agent_idx)].origin;
    const int  mySize   = agents[static_cast<std::size_t>(agent_idx)].agent->getSize();

    // Step 4: only restrict to spellcasters when at least one enemy caster is attackable; otherwise the
    // pool is the full enemy set and selection degrades to the base priority ("fall back when no caster").
    bool casterPool = false;
    if (prefer_caster) {
        for (int j = 0; j < n; ++j)
            if (npcAttackable(bm, agent_idx, j) && npcIsCaster(bm, j)) { casterPool = true; break; }
    }

    int best = -1;
    int bestDist = std::numeric_limits<int>::max();
    int bestHp   = std::numeric_limits<int>::max();
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        if (casterPool && !npcIsCaster(bm, j)) continue;   // caster pool active: skip non-casters
        const Cell tOrigin = agents[static_cast<std::size_t>(j)].origin;
        const int  tSize   = agents[static_cast<std::size_t>(j)].agent->getSize();
        const int  d  = footprintDistance(myOrigin, mySize, tOrigin, tSize);
        const int  hp = bm.getAgentStats(j).hp_cur;
        const bool better = (priority == NpcTargetPriority::LowestHp)
            ? (hp < bestHp || (hp == bestHp && d < bestDist))   // weakest first, ties → nearest
            : (d  < bestDist || (d == bestDist && hp < bestHp)); // nearest first, ties → weakest
        if (better) { best = j; bestDist = d; bestHp = hp; }
    }
    return best;
}

int CombatEngine::npcFindSelfInvisSpell(const BattleMap& bm, int agent_idx,
                                        Spell::CastingTime_t want) const noexcept
{
    const auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return -1;
    const auto& spells = agents[static_cast<std::size_t>(agent_idx)].spells;

    int fallback = -1;   // a plain Invisibility match (used unless a Greater one turns up)
    // availableCastableSpells applies the slot / N-day / per-turn gating, so a matched spell is
    // one the agent can actually cast right now with the requested casting time.
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = spells[static_cast<std::size_t>(si)];
        if (sp.type != Spell::Help)          continue;   // self-invis ships as a Help buff
        if (sp.casting_time != want)         continue;   // Action vs BonusAction gate
        bool greater = false, plain = false;
        for (const AttackCondition& c : sp.conditions) {
            if (c.condition_name == "GreaterInvisible") greater = true;   // persists through attacks
            else if (c.condition_name == "Invisible")   plain   = true;
        }
        if (greater) return si;              // prefer Greater Invisibility outright
        if (plain && fallback < 0) fallback = si;
    }
    return fallback;
}

bool CombatEngine::npcFindCoverCell(const BattleMap& bm, int agent_idx, Cell& out) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return false;
    const PlacedAgent& me_pa = agents[static_cast<std::size_t>(agent_idx)];
    const Cell me     = me_pa.origin;
    const int  ms     = me_pa.agent->getSize();
    const int  budget = me_pa.agent->getWalkRemaining();

    // A cell is "cover" when no living, non-incapacitated ENEMY has line of sight to the agent's
    // footprint placed there — the exact LoS/enemy filter checkHide uses to gate a Hide.
    auto noEnemyLos = [&](Cell c) -> bool {
        for (int i = 0; i < n; ++i) {
            if (i == agent_idx) continue;
            if (areAllies(bm, agent_idx, i)) continue;
            const PlacedAgent& obs = agents[static_cast<std::size_t>(i)];
            if (obs.agent->getConditions().incapacitated || obs.agent->getStats().hp_cur <= 0) continue;
            if (bm.hasClearSight(c, ms, obs.origin, obs.agent->getSize())) return false;
        }
        return true;
    };

    bool found = false; int bestSteps = std::numeric_limits<int>::max();
    // reachableCells is the single geometry source (respects the live walk budget + footprints) and
    // includes the current origin, so an agent already in cover legitimately "stays put" (0 steps).
    for (const Cell& c : bm.reachableCells(me, ms, budget, MovementType::Walk, agent_idx)) {
        if (!noEnemyLos(c)) continue;
        const int steps = std::max(std::abs(c.col - me.col), std::abs(c.row - me.row));
        if (steps < bestSteps) { bestSteps = steps; out = c; found = true; }
    }
    return found;
}

NpcConcealRoute CombatEngine::npcClassifyConceal(const BattleMap& bm, int agent_idx) const noexcept
{
    // Route A — a bonus-action self-Invisibility: full damage AND stealth every turn, no LoS
    // constraint, so it outranks the cover-Hide route.
    if (npcFindSelfInvisSpell(bm, agent_idx, Spell::BonusAction) >= 0) return NpcConcealRoute::RouteA;

    // Route B — cunning action + a reachable no-LoS cover cell to Hide into after attacking.
    if (bm.getAgentStats(agent_idx).has_cunning_action) {
        Cell cover{};
        if (npcFindCoverCell(bm, agent_idx, cover)) return NpcConcealRoute::RouteB;
    }

    // Route C — an action-cast self-Invisibility (alternates cast/attack across rounds).
    if (npcFindSelfInvisSpell(bm, agent_idx, Spell::Action) >= 0) return NpcConcealRoute::RouteC;

    // Route D — no stealth tools: plain PreferRange kite (handled by the caller flipping kite on).
    return NpcConcealRoute::RouteD;
}

FlowStatus CombatEngine::runWeaponTurn(BattleMap& bm, int agent_idx, const NpcStrategyPolicy& policy)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;

    NpcTurnState& st = npc_.turn();
    if (!(st.active && st.agent_idx == agent_idx)) {   // fresh turn (else: resuming after a parked window)
        st           = NpcTurnState{};
        st.active    = true;
        st.agent_idx = agent_idx;
        st.phase     = NpcTurnState::PickAndMove;
        // Seed the agent's OWN movement budget for this turn — the budget moveAgent/reachableCells read,
        // which starts at 0 on a fresh Agent. beginTurn only seeds the PARALLEL engine budget; in the GUI
        // _reset_movement seeds this one via init_movement, but headless RL has no GUI, so run_npc_turn must
        // seed it itself to be self-contained. Mirror _reset_movement: pass base speeds (getWalkRemaining
        // then applies the exhaustion penalty). Skip on a resume — we are mid-turn and must not refill.
        npcSeedTurnMovement(bm, agent_idx);   // skipped when runNpcTurn seeded it before the buff phase
        // Fey Wanderer L15 Misty Wanderer: a ranged Ranger caught in melee steps out first (Bonus
        // Action), taking an engaged ally along. A teleport, so nothing here can park.
        if (policy.prefer_ranged) (void)autoMistyWanderer(bm, agent_idx);
    }

    // Live kite flag: usually just policy.kite, but a PreferHide Route-D agent (no stealth tools) flips this
    // on below so it runs the plain PreferRange kiting path. Kept as a local (policy is const&) that the
    // positioning lambdas capture by reference and read at call time — after the Route-D override runs.
    bool kite = policy.kite;

    // Movement type for the whole turn (Step 14): a flying-only or aquatic monster (walk == 0) must fly/swim
    // to close, not sit still. Every positioning/approach step and beginMove below uses this type and its
    // matching remaining budget, so the driver moves by whatever means the creature actually has.
    const MovementType moveType = npcMovementType(bm, agent_idx);
    auto moveBudget = [&]() -> int {
        const Agent* a = bm.placedAgents()[static_cast<std::size_t>(agent_idx)].agent.get();
        switch (moveType) {
            case MovementType::Fly:  return a->getFlyRemaining();
            case MovementType::Swim: return a->getSwimRemaining();
            default:                 return a->getWalkRemaining();
        }
    };
    auto moveSpeed = [&]() -> int {
        const Agent::Stats s = bm.getAgentStats(agent_idx);
        switch (moveType) {
            case MovementType::Fly:  return s.speed_fly;
            case MovementType::Swim: return s.speed_swim;
            default:                 return s.speed_walk;
        }
    };

    // Reach of weapon slot `w`, in CELLS (footprintDistance units): melee uses reach_ft, ranged uses
    // normal_range_ft. reachableCells/footprintDistance are the single geometry source — never re-derived.
    auto reachCellsFor = [&](int w) -> int {
        const Weapon wp = bm.getAgentWeapons(agent_idx)[static_cast<std::size_t>(std::clamp(w, 0, 2))];
        const int rangeFt = (wp.type == WeaponType::Melee) ? wp.reach_ft : wp.normal_range_ft;
        return std::max(1, rangeFt / 5);
    };
    // Can the agent, standing at cell `from`, attack `t` with weapon slot `w` (in reach + LoS)?
    // Melee needs LoS too, as in canAttack: an edge wall can stand between two adjacent creatures.
    auto canAttackFrom = [&](Cell from, int t, int w) -> bool {
        const auto& pa = bm.placedAgents();
        const int  ms = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
        const Cell tg = pa[static_cast<std::size_t>(t)].origin;
        const int  ts = pa[static_cast<std::size_t>(t)].agent->getSize();
        const int  d  = footprintDistance(from, ms, tg, ts);
        if (d < 1 || d > reachCellsFor(w)) return false;
        if (!bm.hasLineOfSight(from, ms, tg, ts)) return false;
        if (darknessConceals(bm, agent_idx, from, t)) return false;   // stepping out of the darkness loses sight
        return true;
    };
    auto inReachOf = [&](int t, int w) -> bool {
        return canAttackFrom(bm.placedAgents()[static_cast<std::size_t>(agent_idx)].origin, t, w);
    };
    // Min footprint distance from `c` to ANY attackable enemy — the "safety" a kiter maximises (back away
    // from the nearest threat while staying in weapon range). Larger = safer.
    auto enemyMinDist = [&](Cell c) -> int {
        const auto& pa = bm.placedAgents();
        const int  ms  = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
        int mn = std::numeric_limits<int>::max();
        for (int j = 0; j < n; ++j) {
            if (!npcAttackable(bm, agent_idx, j)) continue;
            const Cell eo = pa[static_cast<std::size_t>(j)].origin;
            const int  es = pa[static_cast<std::size_t>(j)].agent->getSize();
            mn = std::min(mn, footprintDistance(c, ms, eo, es));
        }
        return mn;
    };
    // Reachable cell from which `t` can be attacked with weapon `w`. With kite=false: fewest steps moved
    // (close in, least OA exposure). With kite=true: MAXIMISE distance from the nearest enemy among in-range
    // cells (ties → fewest steps), so a ranged attacker establishes AND maintains range from one finder.
    // reachableCells includes the current origin, so when already in range this can legitimately "stay put".
    // budgetOverride >= 0 tests a HYPOTHETICAL budget (e.g. "what could I reach WITH a Dash?") without
    // mutating the agent; < 0 uses the agent's live remaining budget.
    auto findPositionCell = [&](int t, int w, Cell& out, int budgetOverride = -1) -> bool {
        const auto& pa = bm.placedAgents();
        const Cell me = pa[static_cast<std::size_t>(agent_idx)].origin;
        const int  ms = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
        const int  budget = budgetOverride >= 0 ? budgetOverride : moveBudget();
        bool found = false; int bestSteps = std::numeric_limits<int>::max();
        int  bestSafety = std::numeric_limits<int>::min();
        for (const Cell& c : bm.reachableCells(me, ms, budget, moveType, agent_idx)) {
            if (!canAttackFrom(c, t, w)) continue;
            const int steps = std::max(std::abs(c.col - me.col), std::abs(c.row - me.row));
            if (kite) {
                const int safety = enemyMinDist(c);
                if (safety > bestSafety || (safety == bestSafety && steps < bestSteps)) {
                    bestSafety = safety; bestSteps = steps; out = c; found = true;
                }
            } else if (steps < bestSteps) {
                bestSteps = steps; out = c; found = true;
            }
        }
        return found;
    };
    // Closest reachable approach toward `t` (minimise footprint distance) when no attack cell is reachable.
    auto findApproachCell = [&](int t, Cell& out, int budgetOverride = -1) -> bool {
        const auto& pa = bm.placedAgents();
        const Cell me = pa[static_cast<std::size_t>(agent_idx)].origin;
        const int  ms = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
        const Cell tg = pa[static_cast<std::size_t>(t)].origin;
        const int  ts = pa[static_cast<std::size_t>(t)].agent->getSize();
        const int  budget = budgetOverride >= 0 ? budgetOverride : moveBudget();
        bool found = false; int bestDist = footprintDistance(me, ms, tg, ts);
        for (const Cell& c : bm.reachableCells(me, ms, budget, moveType, agent_idx)) {
            if (c == me) continue;
            const int d = footprintDistance(c, ms, tg, ts);
            if (d >= 1 && d < bestDist) { bestDist = d; out = c; found = true; }
        }
        return found;
    };
    auto curOrigin = [&]() -> Cell {
        return bm.placedAgents()[static_cast<std::size_t>(agent_idx)].origin;
    };
    // A macro-action's forced target is the pick while it is attackable; once it drops, the policy's
    // priority re-acquires as usual.
    const auto selectTarget = [&]() {
        if (policy.forced_target >= 0 && npcAttackable(bm, agent_idx, policy.forced_target))
            return policy.forced_target;
        return npcSelectTarget(bm, agent_idx, policy.prefer_caster, policy.priority);
    };
    // Nearest attackable enemy for which weapon `w` has a reachable striking cell within `budget`
    // (findPositionCell semantics; budget<0 = live budget, >=0 = a hypothetical Dash budget). Used to
    // RETARGET when the nearest enemy is boxed in / walled off so a melee NPC bites whoever it can reach
    // rather than burning its turn dashing at an unreachable body. Returns -1 if nobody is reachable.
    auto nearestReachableTarget = [&](int w, int budget) -> int {
        const auto& pa = bm.placedAgents();
        const Cell  me = pa[static_cast<std::size_t>(agent_idx)].origin;
        const int   ms = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
        int best = -1; int bestDist = std::numeric_limits<int>::max();
        for (int j = 0; j < n; ++j) {
            if (!npcAttackable(bm, agent_idx, j)) continue;
            Cell d{};
            if (!findPositionCell(j, w, d, budget)) continue;
            const Cell tg = pa[static_cast<std::size_t>(j)].origin;
            const int  ts = pa[static_cast<std::size_t>(j)].agent->getSize();
            const int  dist = footprintDistance(me, ms, tg, ts);
            if (dist < bestDist) { bestDist = dist; best = j; }
        }
        return best;
    };
    // Seed the turn from an NPC multiattack recipe (ordered (slot,count) segments). Returns true if a
    // non-empty, deliverable recipe was applied — sets st.weapon_idx / attacks_remaining to the FIRST
    // valid segment and st.pending_segments to the rest. Skips leading segments whose slot is invalid or
    // whose weapon is empty (empty-slot ruling). Empty recipe (or nothing deliverable) → false ⇒ caller
    // falls back to legacy num_attacks with the already-selected weapon.
    auto seedFromRecipe = [&](NpcTurnState& s) -> bool {
        // getAgentStats returns by VALUE — copy the recipe vector out, never bind a reference into the
        // destroyed temporary (that dangles).
        const auto ma = bm.getAgentStats(agent_idx).multiattack;
        if (ma.empty()) return false;
        const auto weapons = bm.getAgentWeapons(agent_idx);
        s.pending_segments.assign(ma.begin(), ma.end());
        while (!s.pending_segments.empty()) {
            auto [slot, cnt] = s.pending_segments.front();
            s.pending_segments.erase(s.pending_segments.begin());
            // Recipe slot indexes the variable-length weapon list (may exceed the base 3 slots,
            // e.g. Pit Fiend's Fiery Mace at index 3), so bound against the actual list size.
            if (slot < 0 || slot >= static_cast<int>(weapons.size()) || cnt <= 0) continue;
            if (weapons[static_cast<std::size_t>(slot)].name.empty()) continue;
            s.weapon_idx = slot;
            s.attacks_remaining = cnt;
            return true;
        }
        return false;
    };

    // ── PreferHide (Step 7): up-front conceal-route classification + Route-C skip-attack ────────────
    // Classify the conceal route ONCE, up front, so it is stable across a park→resume AND known before the
    // attack loop. Route C (action-cast self-Invisibility) alternates cast/attack: on a round we are NOT yet
    // invisible, the Action goes to casting Invisibility (no attack) and we then retreat to cover; on a round
    // we START invisible we attack with advantage and retreat. On a cast round, jump straight to the Conceal
    // tail (skip the whole pick/move/attack path). Only runs on a fresh turn (phase == PickAndMove).
    if (policy.conceal && st.phase == NpcTurnState::PickAndMove) {
        st.conceal_route = static_cast<int>(npcClassifyConceal(bm, agent_idx));
        const auto& cond =
            bm.placedAgents()[static_cast<std::size_t>(agent_idx)].agent->getConditions();

        // No attackable target → pure ambush (CP5): if already Hidden/Invisible, hold; otherwise slip to the
        // nearest no-LoS cover and Hide as an ACTION (free — no attack was made, so no cunning action needed).
        // st.target_idx == -1 flags the ambush for the Conceal tail (which runs the cover-move + Hide). Takes
        // precedence over the Route-C cast: with nobody to hide from there is nothing to cast Invisibility for.
        if (selectTarget() < 0) {
            st.target_idx = -1;
            if (cond.hidden || cond.invisible) {       // already concealed — hold position and stay hidden
                log_("NPC {} has no target — holding in concealment", agentName(bm, agent_idx));
                st.active = false;
                return FlowStatus::Completed;
            }
            st.phase = NpcTurnState::Conceal;          // ambush: cover-move + action Hide run in the tail
        } else if (static_cast<NpcConcealRoute>(st.conceal_route) == NpcConcealRoute::RouteC
                   && !cond.invisible) {
            st.target_idx        = selectTarget();
            st.conceal_spell_idx = npcFindSelfInvisSpell(bm, agent_idx, Spell::Action);
            st.phase = NpcTurnState::Conceal;          // no attack this round — cast + retreat run in the tail
        }
    }
    // Route D (no stealth tools): behave as a plain PreferRange kiter for the whole turn. Guarded on
    // st.conceal_route (set on the fresh turn above) so a park→resume keeps kiting. Set BEFORE the PickAndMove
    // positioning path reads `kite` via findPositionCell.
    if (policy.conceal && static_cast<NpcConcealRoute>(st.conceal_route) == NpcConcealRoute::RouteD)
        kite = true;

    if (st.phase == NpcTurnState::PickAndMove) {
        // Step 5c.2: a Warrior of the Elements spends the Action on Elemental Burst when two or more
        // enemies fit in it, then still closes in for its Bonus Action (no Attack action follows).
        if (!policy.conceal && !st.elemental_burst_cast)
            st.elemental_burst_cast = npcTryElementalBurst(bm, agent_idx);
        st.target_idx = selectTarget();
        if (st.target_idx < 0) {                       // no enemies on the field
            log_("NPC {} has no target — passing", agentName(bm, agent_idx));
            st.active = false;
            return FlowStatus::Completed;
        }
        st.weapon_idx = policy.prefer_ranged ? npcSelectRangedWeapon(bm, agent_idx)
                                             : npcSelectWeapon(bm, agent_idx);

        // A non-empty multiattack recipe overrides prefer_ranged weapon selection (kite ignored when a
        // recipe is present) and sets st.weapon_idx to the first deliverable segment + queues the rest in
        // st.pending_segments BEFORE positioning runs below, so reachNow / findPositionCell already target
        // the recipe's first weapon. When hasRecipe, seedFromRecipe already set attacks_remaining.
        const bool hasRecipe = seedFromRecipe(st);
        // Auto-use-when-grappling (MONSTER_AUTO_EFFECTS_PLAN.md CP2): a vampire that is ALREADY
        // grappling a creature coming into its turn with NO multiattack recipe would otherwise never
        // bite (legacy selection picks a single weapon by proximity). Append one grapple-bite segment
        // so the Bite is attempted regardless of statblock recipe; the loop below forces its target to
        // the grappled victim. Skip when the legacy weapon IS the bite (avoid a double bite).
        if (!hasRecipe) {
            const auto [biteSlot, biteVictim] = pendingAutoGrappleStrike(bm, agent_idx);
            if (biteVictim >= 0 && biteSlot != st.weapon_idx)
                st.pending_segments.push_back({biteSlot, 1});
        }
        // Step 5c.2: a Warrior of Shadow Shadow Steps beside its target (Bonus Action) for the Advantage.
        if (!policy.prefer_ranged && !kite && !st.elemental_burst_cast)
            (void)npcTryShadowStep(bm, agent_idx, st.target_idx, st.weapon_idx);
        const bool reachNow = inReachOf(st.target_idx, st.weapon_idx);
        // Non-kiters already in reach swing where they stand. Kiters always look for a better-spaced cell
        // first (findPositionCell includes the current cell, so "stay put" remains an option).
        if (reachNow && !kite) {
            st.phase = NpcTurnState::Attacking;
            if (!hasRecipe) st.attacks_remaining = std::max(1, bm.getAgentStats(agent_idx).num_attacks);
        } else {
            Cell dest{};
            if (findPositionCell(st.target_idx, st.weapon_idx, dest)) {
                // Commit the phase BEFORE beginMove so that if the move provokes an OA and parks, the resume
                // re-enters in Attacking (the move is already in flight, not restarted).
                st.phase = NpcTurnState::Attacking;
                if (!hasRecipe) st.attacks_remaining = std::max(1, bm.getAgentStats(agent_idx).num_attacks);
                if (dest != curOrigin()) {             // a kiter may already be on the best cell → no move
                    if (beginMove(bm, agent_idx, dest, moveType) == FlowStatus::AwaitingDecision)
                        return FlowStatus::AwaitingDecision;
                }
                // move resolved inline → fall through to the attack loop
            } else if (reachNow) {
                // Kiter with no reachable cell at all (e.g. 0 movement budget) but already in range: swing.
                st.phase = NpcTurnState::Attacking;
                if (!hasRecipe) st.attacks_remaining = std::max(1, bm.getAgentStats(agent_idx).num_attacks);
            } else {
                // The nearest enemy (st.target_idx) is unreachable with a normal move — it may be boxed in
                // by other creatures or walled off. Before spending any Dash, RETARGET to the nearest OTHER
                // enemy we can reach a striking cell for this turn (a vampire ringed by commoners should just
                // bite whoever it can reach rather than starve over the one that looked at it funny).
                // A forced target (macro-action) is never swapped: close on it with a Dash instead.
                Cell altDest{};
                const int altTgt = policy.forced_target >= 0
                                 ? -1 : nearestReachableTarget(st.weapon_idx, /*budget=*/-1);
                if (altTgt >= 0 && findPositionCell(altTgt, st.weapon_idx, altDest)) {
                    log_("NPC {} can't reach {} — retargeting to reachable {}",
                         agentName(bm, agent_idx), agentName(bm, st.target_idx), agentName(bm, altTgt));
                    st.target_idx = altTgt;
                    st.phase = NpcTurnState::Attacking;
                    if (!hasRecipe) st.attacks_remaining = std::max(1, bm.getAgentStats(agent_idx).num_attacks);
                    if (altDest != curOrigin()) {
                        if (beginMove(bm, agent_idx, altDest, moveType) == FlowStatus::AwaitingDecision)
                            return FlowStatus::AwaitingDecision;
                    }
                    // reached a reachable target → fall through to the swing loop (Action + bonus intact)
                } else {
                    // Nobody is reachable with a normal move. Close the gap by Dashing — but only spend a
                    // Dash that actually BUYS something (a striking cell, or at least a cell closer to the
                    // target). Probe the hypothetical dashed budget first so we never burn an Action/bonus on
                    // a Dash that changes nothing (the old bug: a vampire boxed out of its target spent BOTH
                    // dashes and moved nowhere).
                    const int dashStep = moveSpeed();
                    const int walkNow  = moveBudget();
                    const int dashedBudget = walkNow + dashStep;
                    const bool bonusDashAvail =
                        bm.getAgentStats(agent_idx).has_cunning_action && hasBonusAction(bm, agent_idx);

                    // 1) BONUS-ACTION Dash — only if the doubled budget makes SOME target reachable, so the
                    //    Action stays free to swing this same turn.
                    const auto bonusReach = [&]() -> int {
                        if (policy.forced_target < 0) return nearestReachableTarget(st.weapon_idx, dashedBudget);
                        Cell probe{};
                        return findPositionCell(st.target_idx, st.weapon_idx, probe, dashedBudget)
                             ? st.target_idx : -1;
                    };
                    const int bonusReachTgt = bonusDashAvail ? bonusReach() : -1;
                    if (bonusReachTgt >= 0) {
                        bm.applyDash(agent_idx);
                        (void)spendBonusAction(bm, agent_idx);
                        st.target_idx = bonusReachTgt;
                        log_("NPC {} Dashes as a bonus action to close on {}",
                             agentName(bm, agent_idx), agentName(bm, st.target_idx));
                        Cell bonusDest{};
                        if (findPositionCell(st.target_idx, st.weapon_idx, bonusDest)) {
                            st.phase = NpcTurnState::Attacking;
                            if (!hasRecipe)
                                st.attacks_remaining = std::max(1, bm.getAgentStats(agent_idx).num_attacks);
                            if (bonusDest != curOrigin()) {
                                if (beginMove(bm, agent_idx, bonusDest, moveType) == FlowStatus::AwaitingDecision)
                                    return FlowStatus::AwaitingDecision;
                            }
                            // fall through to the swing loop (Action stays free)
                        }
                    } else {
                        // 2) No Dash reaches anyone → spend the ACTION to Dash and merely close on the nearest
                        //    target, but only if that actually gets us a cell closer (else don't waste the
                        //    Action either — just hold position).
                        // Step 5c.2: nobody is in reach this turn, so the Monk's Bonus Action (a Mercy
                        // Monk's Hand of Healing on a wounded ally beside it) goes first, before it moves
                        // away. No Attack action swings, so no Martial Arts.
                        if (!st.monk_bonus_done) {
                            st.monk_bonus_done = true;
                            npcMonkBonusAction(bm, agent_idx, st.target_idx, /*attacked=*/false);
                        }
                        // After an Elemental Burst the Action is gone: close in on the plain move only.
                        Cell adv{};
                        if (st.elemental_burst_cast) {
                            if (findApproachCell(st.target_idx, adv) &&
                                beginMove(bm, agent_idx, adv, moveType) == FlowStatus::AwaitingDecision)
                                return FlowStatus::AwaitingDecision;
                        } else if (findApproachCell(st.target_idx, adv, dashedBudget)) {
                            bm.applyDash(agent_idx);
                            log_("NPC {} dashes toward {}", agentName(bm, agent_idx), agentName(bm, st.target_idx));
                            if (beginMove(bm, agent_idx, adv, moveType) == FlowStatus::AwaitingDecision)
                                return FlowStatus::AwaitingDecision;
                        } else if (npcTeleportEscape(bm, agent_idx)) {
                            // Step 14 last resort: no movement type (walk/fly/swim, even with a Dash) closes
                            // on any enemy — walled off, too far, or Forcecaged. Teleport toward the nearest
                            // enemy if a teleportation spell is available (turn spent inside the helper).
                        } else {
                            log_("NPC {} can't reach or approach any enemy — holding position",
                                 agentName(bm, agent_idx));
                        }
                        st.phase  = NpcTurnState::Done;
                        st.active = false;
                        return FlowStatus::Completed;
                    }
                }
            }
        }
    }

    // Gloom Stalker (D3/D4): spend a pending Dreadful Strike on the hit that offered it, then take the
    // Sudden Strike it may have armed — between swings, so "immediately after" holds and a park→resume
    // re-enters here. Returns true iff the Sudden Strike parked.
    const auto gloomAfterHit = [&]() -> bool {
        npcAfterSwing(bm, agent_idx);        // Step 5c: Brutal Strike, maneuver, Psionic Strike, Smite
        autoGiantAncestry(bm, agent_idx);    // Goliath Fire / Frost / Hill on the hit (SP6)
        autoShieldBash(bm, agent_idx);       // Shield Master: Prone on the hit (GF4, D10)
        autoChargeAttack(bm, agent_idx);     // Charger: +1d8 on the hit (GF7, D10)
        autoDreadfulStrike(bm, agent_idx);
        if (st.sudden_strike_launched) return false;
        const std::vector<int> ss = suddenStrikeTargets(bm, agent_idx);
        if (ss.empty()) return false;
        int pick = ss.front();
        for (int j : ss)
            if (bm.getAgentStats(j).hp_cur < bm.getAgentStats(pick).hp_cur) pick = j;
        Agent::Conditions c = bm.getAgentConditions(agent_idx);
        const int w = c.dreadful_strike_weapon;
        c.sudden_strike_available = false;   // BEFORE the swing
        bm.setAgentConditions(agent_idx, c);
        st.sudden_strike_launched = true;
        Attack a;
        a.attacker_idx = agent_idx;
        a.target_idx   = pick;
        a.weapon_idx   = w;
        a.attack_slot  = "action";
        log_("{}: Sudden Strike — a free attack against {}", agentName(bm, agent_idx), agentName(bm, pick));
        renderAttack(agent_idx, pick);
        recordNpcAnnounce(agent_idx, pick,
            std::format("{} attacks {} with {} (Sudden Strike)!", agentName(bm, agent_idx),
                        agentName(bm, pick),
                        bm.getAgentWeapons(agent_idx)[static_cast<std::size_t>(w)].name));
        return beginAttack(bm, a) == FlowStatus::AwaitingDecision;
    };

    // Beast Master (D9): resolve the Beast's Strikes the traded attack owes — right away, inside the Attack
    // action. Each strike is spent before its roll, so a park→resume picks up where it stopped. Prefers the
    // Ranger's own target, else the weakest enemy the companion can reach. Returns true iff a strike parked.
    const auto beastStrikes = [&]() -> bool {
        while (bm.getAgentConditions(agent_idx).beast_strikes_left > 0) {
            const std::vector<int> bs = beastsStrikeTargets(bm, agent_idx);
            if (bs.empty()) {
                Agent::Conditions c = bm.getAgentConditions(agent_idx);
                c.beast_strikes_left = 0;
                bm.setAgentConditions(agent_idx, c);
                break;
            }
            int pick = bs.front();
            for (int j : bs)
                if (bm.getAgentStats(j).hp_cur < bm.getAgentStats(pick).hp_cur) pick = j;
            if (std::find(bs.begin(), bs.end(), st.target_idx) != bs.end()) pick = st.target_idx;
            if (beastsStrike(bm, agent_idx, pick) == FlowStatus::AwaitingDecision) return true;
        }
        return false;
    };
    // Trade the Ranger's last attack only when it has nothing better: no Extra Attack yet, or a ranged
    // Ranger whose companion is already in melee. Decided once a turn.
    const auto tradeLastAttack = [&]() -> bool {
        if (st.beast_strike_traded || st.attacks_remaining != 1 || !st.pending_segments.empty()) return false;
        if (beastsStrikeTargets(bm, agent_idx).empty()) return false;
        const auto ws = bm.getAgentWeapons(agent_idx);
        const bool ranged = st.weapon_idx >= 0 && st.weapon_idx < static_cast<int>(ws.size()) &&
                            ws[static_cast<std::size_t>(st.weapon_idx)].type == WeaponType::Ranged;
        if (bm.getAgentStats(agent_idx).num_attacks > 1 && !ranged) return false;
        st.beast_strike_traded = true;
        if (!armBeastsStrike(bm, agent_idx)) return false;
        --st.attacks_remaining;
        return true;
    };

    if (st.phase == NpcTurnState::Attacking) {
        while (true) {
            if (gloomAfterHit()) return FlowStatus::AwaitingDecision;
            if (beastStrikes()) return FlowStatus::AwaitingDecision;
            if (st.elemental_burst_cast) break;   // Step 5c.2: the Action went to Elemental Burst
            if (tradeLastAttack()) continue;
            if (st.attacks_remaining <= 0) {
                // Step 5c.3: Haste's extra action is one more weapon attack, before any Action Surge
                // (the Eldritch Knight's turn 1: Attacks → Haste's attack → Action Surge → Attacks).
                if (st.pending_segments.empty() && st.swings > 0 && useHasteAction(bm, agent_idx)) {
                    st.attacks_remaining = 1;
                    continue;
                }
                // Step 5c C5: a Fighter's once-a-combat Action Surge buys a second Attack action, after
                // an Attack action that swung. The target re-acquires below if this one dropped.
                if (st.pending_segments.empty() && st.swings > 0 && npcTryActionSurge(bm, agent_idx)) {
                    st.attacks_remaining = std::max(1, bm.getAgentStats(agent_idx).num_attacks);
                    continue;
                }
                if (st.pending_segments.empty()) break;   // recipe exhausted (or legacy single-weapon done)
                // Advance to the next recipe segment; skip invalid slots / empty weapons (empty-slot ruling).
                const auto weapons = bm.getAgentWeapons(agent_idx);
                bool advanced = false;
                while (!st.pending_segments.empty()) {
                    auto [slot, cnt] = st.pending_segments.front();
                    st.pending_segments.erase(st.pending_segments.begin());
                    // slot indexes the variable-length weapon list (extra attacks live at index 3+).
                    if (slot < 0 || slot >= static_cast<int>(weapons.size()) || cnt <= 0) continue;
                    if (weapons[static_cast<std::size_t>(slot)].name.empty()) continue;
                    st.weapon_idx = slot;
                    st.attacks_remaining = cnt;
                    advanced = true;
                    break;
                }
                if (!advanced) break;
                continue;   // re-evaluate reach for the NEW weapon
            }
            // Auto-use-when-grappling (MONSTER_AUTO_EFFECTS_PLAN.md CP2): if THIS segment's weapon is a
            // grapple-bite (auto_use_when_grappling) and this agent is currently grappling a legal victim,
            // force the segment onto that victim — the Bite lands on the thing being held, overriding the
            // proximity/lowest-HP pick. Resolution (CON save via save_for_damage / forceAutoHit) is
            // unchanged. Runs before re-acquire so the forced (valid) victim survives the drop-check below.
            // With nobody grappled or Charmed by this agent, the Bite has no legal victim and the
            // segment is skipped ("makes two attacks and uses Bite" — the Bite is not a free swing).
            {
                const auto [biteSlot, biteVictim] = pendingAutoGrappleStrike(bm, agent_idx);
                if (biteVictim >= 0 && biteSlot == st.weapon_idx) {
                    st.target_idx = biteVictim;
                } else if (const auto ws = bm.getAgentWeapons(agent_idx);
                           st.weapon_idx >= 0 && st.weapon_idx < static_cast<int>(ws.size()) &&
                           ws[static_cast<std::size_t>(st.weapon_idx)].auto_use_when_grappling) {
                    st.attacks_remaining = 0;
                    continue;
                }
            }
            // Re-acquire if the current target dropped (or became invalid) mid-multiattack — move to next.
            if (!npcAttackable(bm, agent_idx, st.target_idx)) {
                const int nt = selectTarget();
                if (nt < 0) break;                     // nobody left to hit
                st.target_idx = nt;
            }
            // Step in with leftover movement if out of reach for THIS segment's weapon.
            if (!inReachOf(st.target_idx, st.weapon_idx)) {
                Cell dest{};
                if (findPositionCell(st.target_idx, st.weapon_idx, dest)) {
                    if (dest != curOrigin()) {
                        if (beginMove(bm, agent_idx, dest, moveType) == FlowStatus::AwaitingDecision)
                            return FlowStatus::AwaitingDecision;
                    }
                }
                if (!inReachOf(st.target_idx, st.weapon_idx)) {
                    st.attacks_remaining = 0;   // SKIP this segment (skip-unreachable policy), try next
                    continue;
                }
            }
            // Step 5b A3: the free buffs that ride on the Attack action (Sacred Weapon, Vow of Enmity on
            // this target). Each checks it isn't already running, so a later swing or a resume adds nothing.
            npcAttackActionBuffs(bm, agent_idx, st.target_idx, st.weapon_idx);
            // Step 5c.3: an Eldritch Knight's War Magic turns the Attack action's first swing into a cantrip.
            if (st.swings == 0 && npcTryWarMagic(bm, agent_idx, st.target_idx)) {
                ++st.swings;
                --st.attacks_remaining;
                continue;
            }
            npcBeforeSwing(bm, agent_idx, st.weapon_idx);   // Step 5c C3: Reckless Attack
            ++st.swings;
            Attack a;
            a.attacker_idx = agent_idx;
            a.target_idx   = st.target_idx;
            a.weapon_idx   = st.weapon_idx;
            a.attack_slot  = "action";
            --st.attacks_remaining;     // BEFORE beginAttack: a park→resume must not repeat this swing
            renderAttack(agent_idx, st.target_idx);
            npcLogAttackAnalysis(bm, agent_idx, st.target_idx, st.weapon_idx);   // probability report
            recordNpcAnnounce(agent_idx, st.target_idx,
                std::format("{} attacks {} with {}!", agentName(bm, agent_idx),
                            agentName(bm, st.target_idx),
                            bm.getAgentWeapons(agent_idx)[static_cast<std::size_t>(st.weapon_idx)].name));
            if (beginAttack(bm, a) == FlowStatus::AwaitingDecision)
                return FlowStatus::AwaitingDecision;
            // attack resolved inline → next swing
        }

        if (gloomAfterHit()) return FlowStatus::AwaitingDecision;
        if (beastStrikes()) return FlowStatus::AwaitingDecision;
        // Horde Breaker (Hunter L3, D10): the attack loop armed it, hit or miss — always take it when a
        // valid target exists. Weakest valid creature first (finish it); ties keep index order.
        if (!st.horde_breaker_launched) {
            const std::vector<int> hb = hordeBreakerTargets(bm, agent_idx);
            if (!hb.empty()) {
                int pick = hb.front();
                for (int j : hb)
                    if (bm.getAgentStats(j).hp_cur < bm.getAgentStats(pick).hp_cur) pick = j;
                Agent::Conditions c = bm.getAgentConditions(agent_idx);
                const int w = c.horde_breaker_weapon;
                c.horde_breaker_used      = true;   // BEFORE the swing: it must not re-arm itself
                c.horde_breaker_available = false;
                bm.setAgentConditions(agent_idx, c);
                st.horde_breaker_launched = true;
                Attack a;
                a.attacker_idx = agent_idx;
                a.target_idx   = pick;
                a.weapon_idx   = w;
                a.attack_slot  = "action";
                log_("{}: Horde Breaker — an extra attack against {}", agentName(bm, agent_idx),
                     agentName(bm, pick));
                renderAttack(agent_idx, pick);
                recordNpcAnnounce(agent_idx, pick,
                    std::format("{} attacks {} with {} (Horde Breaker)!", agentName(bm, agent_idx),
                                agentName(bm, pick),
                                bm.getAgentWeapons(agent_idx)[static_cast<std::size_t>(w)].name));
                if (beginAttack(bm, a) == FlowStatus::AwaitingDecision)
                    return FlowStatus::AwaitingDecision;
            }
        }
        // Step 5c.2: the Monk's Bonus Action (Flurry of Blows, Hand of Healing, Martial Arts).
        if (!st.monk_bonus_done) {
            st.monk_bonus_done = true;
            npcMonkBonusAction(bm, agent_idx, st.target_idx, st.swings > 0 && !st.elemental_burst_cast);
        }
    }

    // ── Conceal tail (PreferHide — NPC_AUTOMATION_PLAN.md Step 7, PREFER_HIDE_PLAN.md) ─────────────
    // After the attack loop a hider re-conceals. The route (A/B/C/D) was classified ONCE up front and cached
    // in st.conceal_route (stable across a park→resume) — don't re-classify here. CP2 implements Route B
    // (cunning-action cover Hide); CP3 adds Route C (action-cast Invisibility); CP4 adds Route A (bonus-cast
    // Invisibility after a full-damage attack). Route D (plain kite, no stealth tools) falls through to Done.
    if (policy.conceal && st.phase == NpcTurnState::Attacking) {
        st.phase = NpcTurnState::Conceal;
    }

    if (st.phase == NpcTurnState::Conceal) {
        const NpcConcealRoute route = static_cast<NpcConcealRoute>(st.conceal_route);
        if (st.target_idx < 0) {
            // No-target ambush (CP5) — no attack was made this turn, so the ACTION is free for a Hide. Slip to
            // the nearest no-LoS cover (parkable: an OA may fire on the way), then Hide as an Action. checkHide
            // gates on enemy LoS itself, so an agent that reached no cover simply fails the hide and stays put.
            if (!st.conceal_move_launched) {
                st.conceal_move_launched = true;
                Cell cover{};
                if (npcFindCoverCell(bm, agent_idx, cover) && cover != curOrigin()) {
                    if (beginMove(bm, agent_idx, cover, MovementType::Walk) == FlowStatus::AwaitingDecision)
                        return FlowStatus::AwaitingDecision;
                }
            }
            if (!st.conceal_act_launched) {
                st.conceal_act_launched = true;
                const HideResult hr = checkHide(bm, agent_idx, /*in_combat=*/true);   // Action Hide; no bonus/cunning action
                if (hr.valid)
                    recordNpcAnnounce(agent_idx, -1, std::format("{} hides!", agentName(bm, agent_idx)));
            }
        } else if (route == NpcConcealRoute::RouteA) {
            // Route A (CP4) — best of both worlds: the attack already landed for full damage in the loop
            // above; now retreat to cover and BONUS-CAST a BonusAction self-Invisibility spell. Preferred
            // over B (classified first) because it delivers damage AND stealth every round with no LoS
            // constraint (invisibility beats line of sight — the cover move is a bonus, not required).
            // Phase 1 — retreat to nearest no-LoS cover (parkable: an OA may fire on the way).
            if (!st.conceal_move_launched) {
                st.conceal_move_launched = true;
                Cell cover{};
                if (npcFindCoverCell(bm, agent_idx, cover) && cover != curOrigin()) {
                    if (beginMove(bm, agent_idx, cover, MovementType::Walk) == FlowStatus::AwaitingDecision)
                        return FlowStatus::AwaitingDecision;
                }
            }
            // Phase 2 — bonus-action cast self-Invisibility. The finder was not resolved up front (Route A
            // runs the normal attack path), so look it up now. spendBonusAction BEFORE beginCast, and the
            // conceal_act_launched guard is set first, so a parked/resumed cast (Counterspell) never repeats.
            if (!st.conceal_act_launched) {
                st.conceal_act_launched = true;
                if (st.conceal_spell_idx < 0)
                    st.conceal_spell_idx = npcFindSelfInvisSpell(bm, agent_idx, Spell::BonusAction);
                if (st.conceal_spell_idx >= 0 && hasBonusAction(bm, agent_idx)) {
                    (void)spendBonusAction(bm, agent_idx);
                    SpellAction cast;
                    cast.caster_idx     = agent_idx;
                    cast.spell_idx      = st.conceal_spell_idx;
                    cast.slot_level     = npcCastSlotLevel(bm, agent_idx, st.conceal_spell_idx);
                    cast.target_indices = { agent_idx };   // self-buff: apply Invisible to the caster
                    log_("NPC {} bonus-casts {} to vanish", agentName(bm, agent_idx),
                         bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(st.conceal_spell_idx)].name);
                    recordNpcAnnounce(agent_idx, -1, std::format("{} casts {}!", agentName(bm, agent_idx),
                        bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(st.conceal_spell_idx)].name));
                    if (beginCast(bm, cast) == FlowStatus::AwaitingDecision)
                        return FlowStatus::AwaitingDecision;
                }
            }
        } else if (route == NpcConcealRoute::RouteC) {
            // Route C — action-cast self-Invisibility, alternating with attacks. On a cast round
            // (conceal_spell_idx was set in PickAndMove because we were not yet invisible) the Action goes to
            // the spell and NO attack was made; on an attack round (spell_idx == -1, we started invisible) we
            // already swung with advantage. Either way we now retreat to cover. No bonus-action Hide — the
            // Invisible condition IS the concealment.
            if (st.conceal_spell_idx >= 0 && !st.conceal_act_launched) {
                st.conceal_act_launched = true;   // set BEFORE beginCast so a parked/resumed cast never repeats
                SpellAction cast;
                cast.caster_idx     = agent_idx;
                cast.spell_idx      = st.conceal_spell_idx;
                cast.slot_level     = npcCastSlotLevel(bm, agent_idx, st.conceal_spell_idx);
                cast.target_indices = { agent_idx };   // self-buff: apply Invisible to the caster
                log_("NPC {} casts {} to vanish", agentName(bm, agent_idx),
                     bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(st.conceal_spell_idx)].name);
                recordNpcAnnounce(agent_idx, -1, std::format("{} casts {}!", agentName(bm, agent_idx),
                    bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(st.conceal_spell_idx)].name));
                if (beginCast(bm, cast) == FlowStatus::AwaitingDecision)
                    return FlowStatus::AwaitingDecision;   // parked (OnDeclareCast/Counterspell); resume re-enters
            }
            // Retreat to cover (move only — already invisible, so no Hide). Parkable OA window on the way.
            if (!st.conceal_move_launched) {
                st.conceal_move_launched = true;
                Cell cover{};
                if (npcFindCoverCell(bm, agent_idx, cover) && cover != curOrigin()) {
                    if (beginMove(bm, agent_idx, cover, MovementType::Walk) == FlowStatus::AwaitingDecision)
                        return FlowStatus::AwaitingDecision;
                }
            }
        } else if (route == NpcConcealRoute::RouteB) {
            // Phase 1 — retreat to the nearest no-LoS cover cell (parkable: an OA may fire on the way).
            // Commit conceal_move_launched BEFORE beginMove so a parked/resumed move skips this scan.
            if (!st.conceal_move_launched) {
                st.conceal_move_launched = true;
                Cell cover{};
                if (npcFindCoverCell(bm, agent_idx, cover) && cover != curOrigin()) {
                    if (beginMove(bm, agent_idx, cover, MovementType::Walk) == FlowStatus::AwaitingDecision)
                        return FlowStatus::AwaitingDecision;
                }
                // No reachable cover (or already on it) → fall through; the checkHide gate below leaves
                // the bonus action intact when an enemy still has line of sight (ends exposed, retries next round).
            }
            // Phase 2 — bonus-action Hide. checkHide's own LoS gate returns valid=false (no roll, no
            // condition applied) when any enemy can still see us, so an agent that reached no cover ends
            // exposed with its bonus action UNSPENT. Only pay the bonus action for a genuine hide attempt.
            if (!st.conceal_act_launched) {
                st.conceal_act_launched = true;
                if (hasBonusAction(bm, agent_idx)) {
                    const HideResult hr = checkHide(bm, agent_idx, /*in_combat=*/true);
                    if (hr.valid) {
                        (void)spendBonusAction(bm, agent_idx);
                        recordNpcAnnounce(agent_idx, -1, std::format("{} hides!", agentName(bm, agent_idx)));
                    }
                }
            }
        }
    }

    st.phase  = NpcTurnState::Done;
    st.active = false;
    return FlowStatus::Completed;
}

// ── PreferAOE strategy (NPC_AUTOMATION_PLAN.md Step 6) ────────────────────────
// Average damage of a spell's roll set (dice expectation + flat bonuses), used only to RANK candidate
// AoE spells when two of them catch the same number of enemies (mirror of npcWeaponAvgDamage).
static double npcSpellAvgDamage(const Spell& sp) noexcept
{
    double avg = 0.0;
    for (const auto& r : sp.magic_damage_rolls)
        avg += r.num_dice * (r.die_size + 1) / 2.0 + r.bonus;
    for (const auto& r : sp.physical_damage_rolls)
        avg += r.num_dice * (r.die_size + 1) / 2.0 + r.bonus;
    return avg;
}

// An AoE blast spell for PreferAOE purposes: a DAMAGING area. Every area geometry counts —
// Single/Multiple are directly targeted, so they are the only exclusions — but the spell must actually
// carry damage dice/bonuses: a Harm-typed area that only imposes conditions (Hypnotic Pattern) is a
// control spell (PreferControl's priority list), and "blasting" with it would waste the action on zero
// damage. Rectangle (Wall of Fire) is IN: an NPC cast aims it with the single-point form, which
// resolveAoeTargets evaluates as a width×length box centered on the aim — so the planner's catchment
// count and the actual cast agree exactly (oriented two-point wall placement is a future refinement).
// Single-sourced so the plan finder (npcPlanAoeCast) and the "does the agent even have an AoE?" gate
// (npcHasCastableAoeSpell) agree.
static bool isAoeBlastSpell(const Spell& sp) noexcept
{
    const bool isArea = sp.geometry != Spell::Single && sp.geometry != Spell::Multiple;
    return isArea && sp.type == Spell::Harm && npcSpellAvgDamage(sp) > 0.0;
}

std::vector<int> CombatEngine::npcAreaExposedAllies(const BattleMap& bm, const Spell& sp, int agent_idx,
                                                   const Cell& aim) const
{
    std::vector<int> out;
    if (sp.type != Spell::Harm || sp.selective_targeting) return out;   // allies spared by the spell itself
    const auto agents = bm.placedAgents();
    const std::vector<int> hit = resolveAoeTargets(bm, sp, agent_idx, aim.col, aim.row);
    // Spared: the caster's safe list, and the allies its Sculpt Spells would shield (5c.5).
    std::vector<int> spared = effects_.getSafeTargets(agent_idx);
    {
        const std::vector<int> sculpted = sculptSpellsPicks(bm, agent_idx, sp, sp.level, hit, spared);
        spared.insert(spared.end(), sculpted.begin(), sculpted.end());
    }
    const bool selfExcluded = sp.excludes_caster || (sp.geometry == Spell::Sphere && sp.moves_with_caster);
    for (int t : hit) {
        if (t == agent_idx ? selfExcluded
                           : std::find(spared.begin(), spared.end(), t) != spared.end()) continue;
        if (t != agent_idx && !areAllies(bm, agent_idx, t)) continue;
        const PlacedAgent& tp = agents[static_cast<std::size_t>(t)];
        if (tp.removed_from_play || tp.on_deck || bm.getAgentStats(t).hp_cur <= 0) continue;
        if (getAgentConditions(bm, t).dead) continue;
        out.push_back(t);
    }
    return out;
}

bool CombatEngine::npcCarefulCovers(const BattleMap& bm, int agent_idx, const Spell& sp,
                                    const std::vector<int>& exposed) const
{
    if (sp.attack_type != Spell::Save) return false;                 // Careful only works on saves
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    const auto& known = s.metamagic_options;
    if (std::find(known.begin(), known.end(), MetamagicCareful) == known.end()) return false;
    const Resource* pts = s.getResource("Sorcery Points");
    if (!pts || pts->current < metamagicSpCost(MetamagicCareful)) return false;
    // The caster is spared for free; the others take one of max(1, CHA mod) picks each.
    const int others = static_cast<int>(std::count_if(exposed.begin(), exposed.end(),
                                                      [agent_idx](int t) { return t != agent_idx; }));
    return others <= std::max(1, abilityMod(s.cha));
}

int CombatEngine::npcAreaNetEnemies(const BattleMap& bm, const Spell& sp, int agent_idx,
                                    const Cell& aim) const noexcept
{
    // Same resolver executeSpell uses, so a planner counts EXACTLY the creatures the cast would hit.
    const std::vector<int> hit = resolveAoeTargets(bm, sp, agent_idx, aim.col, aim.row);
    std::vector<int> spared = effects_.getSafeTargets(agent_idx);
    {
        const std::vector<int> sculpted = sculptSpellsPicks(bm, agent_idx, sp, sp.level, hit, spared);
        spared.insert(spared.end(), sculpted.begin(), sculpted.end());
    }
    int enemiesHit = 0;
    for (int t : hit) {
        if (t == agent_idx) continue;
        if (std::find(spared.begin(), spared.end(), t) != spared.end()) continue;
        if (npcAttackable(bm, agent_idx, t)) ++enemiesHit;              // living enemy in play
    }
    // C16 (5c.6): an exposed living ally is a veto, not a penalty, unless Careful Spell covers it.
    const std::vector<int> exposed = npcAreaExposedAllies(bm, sp, agent_idx, aim);
    if (!exposed.empty() && !npcCarefulCovers(bm, agent_idx, sp, exposed)) return 0;
    return enemiesHit;
}

NpcAoePlan CombatEngine::npcPlanAoeCast(const BattleMap& bm, int agent_idx) const noexcept
{
    NpcAoePlan plan;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return plan;

    const PlacedAgent& caster = agents[static_cast<std::size_t>(agent_idx)];
    const Cell casterOrigin = caster.origin;
    const int  casterSize   = caster.agent ? caster.agent->getSize() : 1;

    // Candidate aim points = each attackable enemy's cell (aim at / through a cluster). Cheap (few enemies)
    // and effectively maximizing for blast shapes, whose best catchment center sits on or beside an enemy.
    std::vector<int> enemies;
    for (int j = 0; j < n; ++j)
        if (npcAttackable(bm, agent_idx, j)) enemies.push_back(j);
    if (enemies.empty()) return plan;          // no enemies → no AoE

    double bestPower = -1.0;   // tie-break: among equal net-enemy counts, prefer the higher-damage spell
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = caster.spells[static_cast<std::size_t>(si)];
        // Only AoE BLAST geometries (Single/Multiple are directly targeted; Rectangle walls are control,
        // handled by other strategies). Catchment maximization is meaningful only for damaging Harm areas.
        if (!isAoeBlastSpell(sp)) continue;

        // Sphere/Square/Rectangle are PLACED at an aim point (range + LoS gated). Cone/Line emanate from
        // the caster, so the aim cell only sets direction — the geometry's own length bounds reach (LoS
        // still required).
        const bool   placedArea   = (sp.geometry == Spell::Sphere || sp.geometry == Spell::Square
                                     || sp.geometry == Spell::Rectangle);
        const int    rangeFt      = effectiveSpellRange(bm, agent_idx, sp);
        const double power        = npcSpellAvgDamage(sp);

        for (int ai : enemies) {
            const Cell aim = agents[static_cast<std::size_t>(ai)].origin;
            if (placedArea) {
                // D&D 5e uses grid (Chebyshev) distance — every cell, diagonals included, is 5 ft.
                // Match the engine's canonical range test (BattleMap range uses std::max(dc,dr)). A
                // Euclidean hypot here made a diagonally-adjacent aim read as ~7.07 ft and wrongly fail
                // the 5-ft gate, so an NPC that closed to a diagonal cell could never cast its short blast.
                const int dCells = std::max(std::abs(aim.col - casterOrigin.col),
                                            std::abs(aim.row - casterOrigin.row));
                if (dCells * 5 > rangeFt) continue;                   // aim beyond casting range
            }
            if (!bm.hasLineOfSight(casterOrigin, casterSize, aim, 1)) continue;

            // Count the catchment with the SAME resolver executeSpell uses — geometry is single-sourced
            // (npcAreaNetEnemies applies the selective_targeting friendly-fire rule).
            const int net = npcAreaNetEnemies(bm, sp, agent_idx, aim);
            if (net > plan.net_enemies || (net == plan.net_enemies && net > 0 && power > bestPower)) {
                plan.spell_idx   = si;
                plan.aim         = aim;
                plan.net_enemies = net;
                bestPower        = power;
            }
        }
    }
    return plan;
}

bool CombatEngine::npcHasCastableAoeSpell(const BattleMap& bm, int agent_idx) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return false;
    const auto& spells = agents[static_cast<std::size_t>(agent_idx)].spells;
    for (int si : npcCastableSpells(bm, agent_idx))
        if (isAoeBlastSpell(spells[static_cast<std::size_t>(si)])) return true;
    return false;
}

bool CombatEngine::npcHasAvailableRechargeAoe(const BattleMap& bm, int agent_idx) const noexcept
{
    // Bucket D gate: does the agent have a currently-castable recharge feature that runAoeTurn can fire?
    // "Recharge" == recharge_min > 0 (the (Recharge 5–6) mechanic); "castable" == returned by
    // availableCastableSpells (so it has a remaining use and is NOT expended); "AoE blast" so the AoE
    // executor actually casts it (single-target / control recharge actions are out of Bucket D's scope).
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return false;
    const auto& spells = agents[static_cast<std::size_t>(agent_idx)].spells;
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = spells[static_cast<std::size_t>(si)];
        if (sp.recharge_min > 0 && isAoeBlastSpell(sp)) return true;
    }
    return false;
}

MovementType CombatEngine::npcMovementType(const BattleMap& bm, int agent_idx) const noexcept
{
    const Agent::Stats s = bm.getAgentStats(agent_idx);
    if (s.speed_walk > 0) return MovementType::Walk;   // ground is the default and cheapest
    if (s.speed_fly  > 0) return MovementType::Fly;     // a flying-only monster (walk == 0) flies to close
    if (s.speed_swim > 0) return MovementType::Swim;    // an aquatic monster swims to close
    return MovementType::Walk;                          // no movement at all → the finders find no cell
}

bool CombatEngine::npcTeleportEscape(BattleMap& bm, int agent_idx) noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return false;

    // 1) A castable teleportation spell (Misty Step / Dimension Door / Teleport). The N/day and per-turn
    //    gating is already applied by availableCastableSpells, so a match here is castable right now. Prefer
    //    the longest-range teleport (more destinations to improve position). Abilities (Shadow Step, etc.)
    //    are folded in later — v1 handles teleportation_spell spells only (per the plan).
    const auto& spells = bm.placedAgents()[static_cast<std::size_t>(agent_idx)].spells;
    int spellIdx = -1, rangeCells = 0;
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = spells[static_cast<std::size_t>(si)];
        if (!sp.teleportation_spell) continue;
        const int rangeFt = sp.teleport_range_ft > 0 ? sp.teleport_range_ft
                                                      : effectiveSpellRange(bm, agent_idx, sp);
        const int rc = std::max(1, rangeFt / 5);
        if (rc > rangeCells) { rangeCells = rc; spellIdx = si; }
    }
    if (spellIdx < 0) return false;

    // 2) The nearest attackable enemy — the creature we want to land closer to (for a boxed NPC this
    //    naturally lands the destination outside the cage, toward the enemy's side).
    const int tgt = npcSelectTarget(bm, agent_idx);
    if (tgt < 0) return false;

    const auto& pa = bm.placedAgents();
    const Cell me = pa[static_cast<std::size_t>(agent_idx)].origin;
    const int  ms = pa[static_cast<std::size_t>(agent_idx)].agent->getSize();
    const Cell eo = pa[static_cast<std::size_t>(tgt)].origin;
    const int  es = pa[static_cast<std::size_t>(tgt)].agent->getSize();
    const int  curDist = footprintDistance(me, ms, eo, es);

    // A candidate cell is occupied if any OTHER in-play, non-dead agent's footprint overlaps it (downed
    // bodies still lie in their square; truly dead agents free it — matches the GUI _agent_at occupancy).
    auto occupied = [&](Cell at) -> bool {
        for (int j = 0; j < n; ++j) {
            if (j == agent_idx) continue;
            const PlacedAgent& o = pa[static_cast<std::size_t>(j)];
            if (o.removed_from_play || o.on_deck) continue;
            if (o.agent->getConditions().dead)    continue;
            if (rules::untouchableApart(bm, agent_idx, j)) continue;   // Untouchable: shares squares (as agentOccupancy)
            if (footprintDistance(at, ms, o.origin, o.agent->getSize()) == 0) return true;
        }
        return false;
    };

    // 3) Scan cells within teleport range: legal (isValidTeleportDestination), in bounds for the footprint,
    //    unoccupied, and STRICTLY reducing distance to the nearest enemy (never teleport sideways — avoids
    //    oscillation). Best = minimises distance to the enemy; ties keep the first (lowest row/col) found.
    Cell best{}; int bestDist = curDist; bool found = false;
    const int r0 = std::max(0, me.row - rangeCells), r1 = std::min(bm.gridRows() - 1, me.row + rangeCells);
    const int c0 = std::max(0, me.col - rangeCells), c1 = std::min(bm.gridCols() - 1, me.col + rangeCells);
    for (int r = r0; r <= r1; ++r) {
        for (int c = c0; c <= c1; ++c) {
            const Cell cand{c, r};
            if (cand == me) continue;
            if (footprintDistance(me, ms, cand, ms) > rangeCells) continue;   // within the teleport's range
            if (!isValidTeleportDestination(bm, c, r)) continue;              // bounds + terrain legality
            if (c + ms > bm.gridCols() || r + ms > bm.gridRows()) continue;   // footprint fits on the grid
            if (occupied(cand)) continue;
            const int d = footprintDistance(cand, ms, eo, es);
            if (d >= 1 && d < bestDist) { bestDist = d; best = cand; found = true; }
        }
    }
    if (!found) return false;

    // 4) Spend the spell's resource (mirrors executeSpell's is_npc branch — teleport spells are resolved by
    //    the mover path, not executeSpell, so charge the use here) and funnel through teleportAgent. For a
    //    Forcecaged/boxed NPC teleportAgent rolls the CHA save; on a failure the attempt is still spent
    //    (RAW) — we end the turn either way and never re-try other cells (mirrors placeTeleportedAgents).
    (void)payTeleportCast(bm, agent_idx, spellIdx,
                          npcCastSlotLevel(bm, agent_idx, spellIdx), false);   // an automated PC pays a slot
    log_("NPC {} teleports with {} to close on {}", agentName(bm, agent_idx),
         spells[static_cast<std::size_t>(spellIdx)].name, agentName(bm, tgt));
    recordNpcAnnounce(agent_idx, -1, std::format("{} casts {}!", agentName(bm, agent_idx),
        spells[static_cast<std::size_t>(spellIdx)].name));
    renderAttack(agent_idx, tgt);
    (void)teleportAgent(bm, agent_idx, best.col, best.row);   // rolls the Forcecage CHA save internally
    return true;
}

bool CombatEngine::payTeleportCast(BattleMap& bm, int idx, int spell_idx, int slot_level, bool use_grant)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (idx < 0 || idx >= n) return false;
    PlacedAgent& pam = bm.placedAgentMut(idx);
    if (spell_idx < 0 || spell_idx >= static_cast<int>(pam.spells.size())) return false;
    Spell& sm = pam.spells[static_cast<std::size_t>(spell_idx)];
    Agent::Stats& stats = pam.agent->getStats();
    if (sm.item_source != Spell::NoItem) {
        // Enspelled item: the item pays, no slot, and D2 doesn't see it (mirrors executeSpell).
        ItemSpells* is = rules::itemSpellsFor(pam, sm);
        if (is) is->spend(sm.name, sm.item_charge_cost);
        return is != nullptr;
    }
    if (!stats.is_npc && sm.level > 0 && (use_grant || slot_level == 0) &&
        stats.grantedFreeLeft(sm.name) > 0) {
        // Granted spell: the "free" pick, or no slot to pay (SPECIES D3; mirrors executeSpell).
        return stats.spendGrantedFree(sm.name);
    }
    bool paid = sm.level == 0 || stats.is_npc;
    if (slot_level > 0 && !stats.is_npc) {
        int& left = stats.spell_slots_remaining[static_cast<std::size_t>(std::min(slot_level, 9) - 1)];
        paid = left > 0;
        left = std::max(0, left - 1);
    }
    if (sm.level > 0) stats.markLeveledSpellCast(sm.level);
    if (sm.uses_max > 0) sm.uses_remaining = std::max(0, sm.uses_remaining - 1);
    if (sm.recharge_min > 0) sm.expended = true;
    return paid;
}

bool CombatEngine::npcFindApproachCell(const BattleMap& bm, int agent_idx, int approach_target,
                                       Cell& out) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return false;
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const Cell myOrigin = me.origin;
    const int  mySize   = me.agent ? me.agent->getSize() : 1;

    const int tgt = approach_target;                  // ally (Heal/Support) or enemy (AoE/Control) to close on
    if (tgt < 0 || tgt >= n) return false;
    const Cell tOrigin = agents[static_cast<std::size_t>(tgt)].origin;
    const int  tSize   = agents[static_cast<std::size_t>(tgt)].agent
                       ? agents[static_cast<std::size_t>(tgt)].agent->getSize() : 1;
    // Move by whatever means the caster actually has (Step 14): a flying-only caster (walk == 0) closes by
    // air, not stuck in place. The executor's beginMove below uses the same npcMovementType.
    const MovementType mtype = npcMovementType(bm, agent_idx);
    const int  budget = !me.agent ? 0
                      : mtype == MovementType::Fly  ? me.agent->getFlyRemaining()
                      : mtype == MovementType::Swim ? me.agent->getSwimRemaining()
                                                    : me.agent->getWalkRemaining();

    bool found = false;
    int  bestDist = footprintDistance(myOrigin, mySize, tOrigin, tSize);
    for (const Cell& c : bm.reachableCells(myOrigin, mySize, budget, mtype, agent_idx)) {
        if (c == myOrigin) continue;
        const int d = footprintDistance(c, mySize, tOrigin, tSize);
        if (d >= 1 && d < bestDist) { bestDist = d; out = c; found = true; }
    }
    return found;
}

FlowStatus CombatEngine::runAoeTurn(BattleMap& bm, int agent_idx)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;

    auto curOrigin = [&]() -> Cell {
        return bm.placedAgents()[static_cast<std::size_t>(agent_idx)].origin;
    };

    NpcTurnState& st = npc_.turn();
    bool resuming_after_move = false;
    if (st.active && st.agent_idx == agent_idx) {        // resuming after a parked window
        if (st.cast_launched) {                          // the single AoE cast already resolved → turn over
            st = NpcTurnState{};
            return FlowStatus::Completed;
        }
        if (st.cast_moving) {
            // The approach move (bringing enemies into AoE range) resolved after parking on an OA. Re-plan
            // and cast from the new cell — do NOT re-seed movement or approach a second time.
            st.cast_moving = false;
            resuming_after_move = true;
        } else {
            // No AoE launched and not approaching → this turn fell back to a weapon turn. Resume it:
            // runWeaponTurn owns npc_.turn() and detects the resume via (active && agent_idx match).
            return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});
        }
    }

    // A macro-action (Step 5) forces the spell and the aim; otherwise the planner picks both.
    const std::optional<NpcMacroAction> forced = npc_.forcedMacro();
    const auto planNow = [&] {
        return forced ? npcForcedAoePlan(bm, agent_idx, *forced) : npcPlanAoeCast(bm, agent_idx);
    };
    const auto forcedCastable = [&] {
        const auto c = npcCastableSpells(bm, agent_idx);
        return std::find(c.begin(), c.end(), forced->spell_idx) != c.end();
    };

    // Plan from the CURRENT position (fresh turn, or the cell we ended the approach move on).
    NpcAoePlan plan = planNow();

    if (!resuming_after_move && plan.spell_idx < 0) {
        // Nothing catchable from here. Two very different situations:
        //   · The agent has NO castable AoE blast at all → it can never blast; act like a Simple melee
        //     attacker so an AoE-less "caster" is not idle (runWeaponTurn seeds npc_.turn() from scratch).
        //   · The agent HAS an AoE spell but no enemy is in range/LoS right now → PreferAOE must ALWAYS
        //     prioritise the AoE (never melee while holding one): move toward the enemies to bring them
        //     into range, then cast this turn if the approach closed enough distance.
        if (forced ? !forcedCastable() : !npcHasCastableAoeSpell(bm, agent_idx))
            return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});   // st still inactive → fresh weapon turn

        // Seed the agent's OWN movement budget (mirrors runWeaponTurn) so the approach can spend it.
        st           = NpcTurnState{};
        st.active    = true;
        st.agent_idx = agent_idx;
        st.phase     = NpcTurnState::Done;
        st.cast_moving = true;                           // resume-marker: re-plan + cast if the move parks
        npcSeedTurnMovement(bm, agent_idx);   // skipped when runNpcTurn seeded it before the buff phase

        Cell dest{};
        // The nearest attackable enemy (default priority), or the macro-action's aim creature.
        const int approach = forced ? forced->target_agent : npcSelectTarget(bm, agent_idx);
        if (npcFindApproachCell(bm, agent_idx, approach, dest) && dest != curOrigin()) {
            log_("NPC {} moves to bring enemies into AoE range", agentName(bm, agent_idx));
            if (beginMove(bm, agent_idx, dest, npcMovementType(bm, agent_idx)) == FlowStatus::AwaitingDecision)
                return FlowStatus::AwaitingDecision;     // parked on an OA; resume re-plans + casts
        }
        st.cast_moving = false;
        plan = planNow();                                // re-plan from the new position
    }

    if (plan.spell_idx < 0) {
        // Still nothing to blast even after approaching (short-range emanation we could not reach this turn).
        // PreferAOE never melees while it holds an AoE — end the turn having closed distance for next round.
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }

    // Commit the AoE turn state BEFORE beginCast so a parked OnDeclareCast window resumes without re-casting.
    st           = NpcTurnState{};
    st.active    = true;
    st.agent_idx = agent_idx;
    st.phase     = NpcTurnState::Done;       // an AoE turn is one action — no movement/attack phases
    st.cast_launched = true;                 // resume-guard: never re-cast (set BEFORE beginCast)

    SpellAction action;
    action.caster_idx     = agent_idx;
    action.spell_idx      = plan.spell_idx;
    action.slot_level     = npcMacroCastSlot(bm, agent_idx, plan.spell_idx);   // C19: a forced upcast
    action.aoe_col        = plan.aim.col;
    action.aoe_row        = plan.aim.row;
    action.target_indices = {};              // engine computes the area's targets (resolveAoeTargets)

    log_("NPC {} casts {} (AoE) catching {} enemies", agentName(bm, agent_idx),
         bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)].name, plan.net_enemies);
    // Probability report: per-creature save chances for the area's catchment (the SAME resolver
    // executeSpell uses, so the reported set matches the creatures the cast will actually roll).
    npcLogCastAnalysis(bm, agent_idx, plan.spell_idx,
        resolveAoeTargets(bm, bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)],
                          agent_idx, plan.aim.col, plan.aim.row));
    const int rt = npcSelectTarget(bm, agent_idx);           // visualize from the caster toward a hit enemy
    if (rt >= 0) renderAttack(agent_idx, rt);
    recordNpcAnnounce(agent_idx, -1,
        std::format("{} casts {}!", agentName(bm, agent_idx),
                    bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)].name));

    if (beginCast(bm, action) == FlowStatus::AwaitingDecision)
        return FlowStatus::AwaitingDecision;  // parked for a human reaction; resume re-enters runAoeTurn

    // Cast resolved inline (no reaction) → the turn is complete.
    st = NpcTurnState{};
    return FlowStatus::Completed;
}

// ── Caster turn (Steps 8-10 shared foundation) ───────────────────────────────
// The three caster strategies (PreferControl/Heal/Support) share one executor + one planner each, exactly
// as PreferAOE has runAoeTurn. runCasterTurn below is intent-agnostic; only npcPlanCasterCast differs.

bool CombatEngine::npcHoldsConcentration(const BattleMap& bm, int agent_idx) const noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return false;
    return getAgentConditions(bm, agent_idx).concentrating;
}

NpcCastPlan CombatEngine::npcPlanCasterCast(const BattleMap& bm, int agent_idx,
                                            CasterIntent intent) const noexcept
{
    switch (intent) {
        case CasterIntent::Control: return npcPlanControlCast(bm, agent_idx);
        case CasterIntent::Heal:    return npcPlanHealCast   (bm, agent_idx);
        case CasterIntent::Support: return npcPlanSupportCast(bm, agent_idx);
        case CasterIntent::Blast:   return npcPlanBlastCast  (bm, agent_idx);
    }
    return {};
}

// ── PreferBlast (C17, NPC_LEARNING_PLAN.md Step 5c.7a) ──────────────────────
bool CombatEngine::npcIsBlastSpell(const Spell& sp) const noexcept
{
    if (sp.geometry != Spell::Single && sp.geometry != Spell::Multiple) return false;
    if (sp.type != Spell::Harm || sp.casting_time != Spell::Action || sp.weapon_rider.num_dice > 0) return false;
    if (npcSpellAvgDamage(sp) <= 0.0) return false;
    const auto& control = npcControlPriority();
    return std::find(control.begin(), control.end(), sp.name) == control.end();
}

double CombatEngine::npcBlastAvgDamage(const BattleMap& bm, int agent_idx, const Spell& sp, int slot) const noexcept
{
    const Agent::Stats st = bm.getAgentStats(agent_idx);
    double avg = npcSpellAvgDamage(sp);
    // The extra dice (a cantrip's tier, an upcast's dice) are the first damage roll's die.
    int die = 0;
    if (!sp.magic_damage_rolls.empty())         die = sp.magic_damage_rolls.front().die_size;
    else if (!sp.physical_damage_rolls.empty()) die = sp.physical_damage_rolls.front().die_size;
    int extra = 0;
    if (sp.level == 0 && sp.cantrip_dice_per_tier > 0) extra += sp.cantrip_dice_per_tier * rules::cantripTier(st);
    const int at = std::max(slot, sp.level);
    if (sp.level > 0 && at > sp.level) extra += sp.upcast_dice_bonus * (at - sp.level);
    avg += extra * (die + 1) / 2.0;
    // Beams and rays all land; a Multiple spell's distinct targets are a bonus not counted here.
    if (repeatTargetSpell(sp)) avg *= std::max(1, getNumTargetsForSpell(sp, at, st.char_level, false));
    return avg;
}

int CombatEngine::npcMacroCastSlot(const BattleMap& bm, int agent_idx, int spell_idx) const noexcept
{
    const int lowest = npcCastSlotLevel(bm, agent_idx, spell_idx);
    const auto& f = npc_.forcedMacro();
    if (lowest > 0 && f && f->spell_idx == spell_idx && f->slot_level > lowest && f->slot_level <= 9 &&
        bm.getAgentStats(agent_idx).spell_slots_remaining[static_cast<std::size_t>(f->slot_level - 1)] > 0)
        return f->slot_level;
    return npcCoverCastSlot(bm, agent_idx, spell_idx);
}

int CombatEngine::npcCoverTargetCount(const BattleMap& bm, int agent_idx, const Spell& sp) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return 0;
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const int ms = me.agent ? me.agent->getSize() : 1;
    const int rangeFt = effectiveSpellRange(bm, agent_idx, sp);
    int count = 0;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        if (sp.affects_creature_mask && !(bm.getAgentStats(j).creatureTypeMask() & sp.affects_creature_mask))
            continue;
        const PlacedAgent& tp = agents[static_cast<std::size_t>(j)];
        const int js = tp.agent ? tp.agent->getSize() : 1;
        if (std::max(std::abs(tp.origin.col - me.origin.col), std::abs(tp.origin.row - me.origin.row)) * 5 > rangeFt)
            continue;
        if (!bm.hasLineOfSight(me.origin, ms, tp.origin, js)) continue;
        ++count;
    }
    return count;
}

int CombatEngine::npcCoverCastSlot(const BattleMap& bm, int agent_idx, int spell_idx) const noexcept
{
    const int lowest = npcCastSlotLevel(bm, agent_idx, spell_idx);
    if (lowest <= 0) return lowest;
    const auto spells = bm.getAgentSpells(agent_idx);
    const Spell& sp = spells[static_cast<std::size_t>(spell_idx)];
    if (sp.type != Spell::Harm || sp.geometry != Spell::Multiple || sp.targets_per_upcast_level <= 0 ||
        repeatTargetSpell(sp))
        return lowest;                                    // dice-scaling or fixed: the lowest slot (W8b)
    const Agent::Stats st = bm.getAgentStats(agent_idx);
    const int want = npcCoverTargetCount(bm, agent_idx, sp);
    int highest = lowest;
    for (int lvl = lowest; lvl <= 9; ++lvl) {
        if (st.spell_slots_remaining[static_cast<std::size_t>(lvl - 1)] <= 0) continue;
        if (getNumTargetsForSpell(sp, lvl, st.char_level, false) >= want) return lvl;
        highest = lvl;
    }
    return highest;                                       // nothing covers them all: the highest open slot
}

NpcCastPlan CombatEngine::npcPlanBlastCast(const BattleMap& bm, int agent_idx) const noexcept
{
    NpcCastPlan plan;
    const auto cheb = [](Cell a, Cell b) { return std::max(std::abs(a.col - b.col), std::abs(a.row - b.row)); };
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return plan;
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const int  ms   = me.agent ? me.agent->getSize() : 1;
    const bool conc = npcHoldsConcentration(bm, agent_idx);

    std::vector<int> blasts;
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = me.spells[static_cast<std::size_t>(si)];
        if (!npcIsBlastSpell(sp)) continue;
        if (npcCastSlotLevel(bm, agent_idx, si) != 0) continue;   // Level 4 spends no slot on a blast
        if (conc && sp.requires_concentration) continue;          // never drop a live effect
        blasts.push_back(si);
    }
    if (blasts.empty()) return plan;

    // The weakest enemy some blast reaches from here (ties → more damage, then nearer), its best blast.
    int bestT = -1, bestS = -1, bestHp = std::numeric_limits<int>::max(), bestDist = 0;
    double bestDmg = -1.0;
    for (int j = 0; j < n; ++j) {
        if (!npcAttackable(bm, agent_idx, j)) continue;
        const PlacedAgent& tp = agents[static_cast<std::size_t>(j)];
        const int js = tp.agent ? tp.agent->getSize() : 1;
        if (!bm.hasLineOfSight(me.origin, ms, tp.origin, js)) continue;
        const uint32_t mask = bm.getAgentStats(j).creatureTypeMask();
        int s = -1;
        double dmg = -1.0;
        for (int si : blasts) {
            const Spell& sp = me.spells[static_cast<std::size_t>(si)];
            if (sp.affects_creature_mask && !(mask & sp.affects_creature_mask)) continue;
            if (cheb(tp.origin, me.origin) * 5 > effectiveSpellRange(bm, agent_idx, sp)) continue;
            const double d = npcBlastAvgDamage(bm, agent_idx, sp, 0);
            if (d > dmg) { dmg = d; s = si; }
        }
        if (s < 0) continue;
        const int hp   = bm.getAgentStats(j).hp_cur;
        const int dist = cheb(tp.origin, me.origin);
        if (bestT < 0 || hp < bestHp || (hp == bestHp && (dmg > bestDmg || (dmg == bestDmg && dist < bestDist)))) {
            bestT = j; bestS = s; bestHp = hp; bestDmg = dmg; bestDist = dist;
        }
    }
    if (bestT < 0) {   // a blast is held but nobody is in reach: close on the nearest enemy
        plan.approach_target = npcSelectTarget(bm, agent_idx);
        return plan;
    }
    const Spell& sp = me.spells[static_cast<std::size_t>(bestS)];
    plan.spell_idx = bestS;
    plan.aim       = agents[static_cast<std::size_t>(bestT)].origin;
    plan.target_indices.assign(repeatTargetSpell(sp)
        ? static_cast<std::size_t>(std::max(1, getNumTargetsForSpell(sp, sp.level, bm.getAgentStats(agent_idx).char_level, false)))
        : 1u, bestT);
    plan.score = bestDmg;
    return plan;
}

// ── NPC-automation tuning config (gui/npc_automation_config.json) ─────────────
// Loaded ONCE (lazy, on first planner use) into the mutable caches. The file is optional: if it is absent
// or malformed, baked-in defaults keep the planners working. One home for all NPC-automation knobs so
// difficulty tuning has somewhere to grow (control_priority + heal_threshold_fraction +
// classification_ignore_spells).
void NpcState::loadConfig() const noexcept
{
    if (config_loaded_) return;
    config_loaded_ = true;

    // Baked-in default control priority (NPC_AUTOMATION_PLAN.md Step 8) — used if the JSON is missing.
    control_priority_ = {"Hold Monster", "Hold Person", "Hypnotic Pattern",
                             "Slow", "Command", "Tasha's Hideous Laughter"};
    heal_threshold_fraction_ = 0.5;
    // Baked-in classification ignore list (difficulty resolver): spells that do NOT make their owner a
    // "caster" — flavor / out-of-combat utility, plus combat spells automation can't use (Mage Armor is
    // pre-baked into stat-block AC; Phantom Steed needs mounts; Feather Fall needs a vertical axis).
    // Stored LOWERCASED; membership tests lowercase the probe so stat-block capitalization can't miss.
    classification_ignore_ = {
        "speak with animals", "elementalism", "detect thoughts", "mage hand",
        "create or destroy water", "thaumaturgy", "mending", "druidcraft", "control weather",
        "scrying", "mage armor", "locate object", "legend lore", "arcane eye",
        "detect magic", "tongues", "phantom steed", "minor illusion",
        "disguise self", "commune", "creation", "levitate",
        "dancing lights", "guidance", "animal messenger", "animal friendship",
        "pass without trace", "hallucinatory terrain", "unseen servant",
        "detect evil and good", "nondetection", "feather fall"};

    const char* paths[] = {"npc_automation_config.json", "./npc_automation_config.json",
                           "../gui/npc_automation_config.json", "gui/npc_automation_config.json"};
    for (const char* p : paths) {
        try {
            std::ifstream f(p);
            if (!f.is_open()) continue;
            nlohmann::json j; f >> j;
            if (j.contains("control_priority") && j["control_priority"].is_array()) {
                std::vector<std::string> cp;
                for (const auto& e : j["control_priority"])
                    if (e.is_string()) cp.push_back(e.get<std::string>());
                if (!cp.empty()) control_priority_ = std::move(cp);
            }
            if (j.contains("heal_threshold_fraction") && j["heal_threshold_fraction"].is_number())
                heal_threshold_fraction_ = j["heal_threshold_fraction"].get<double>();
            if (j.contains("classification_ignore_spells") && j["classification_ignore_spells"].is_array()) {
                std::set<std::string> ig;
                for (const auto& e : j["classification_ignore_spells"])
                    if (e.is_string()) ig.insert(npcLowerName(e.get<std::string>()));
                if (!ig.empty()) classification_ignore_ = std::move(ig);
            }
            break;   // first readable config wins
        } catch (...) { /* malformed → keep defaults */ }
    }
}

const std::vector<std::string>& CombatEngine::npcControlPriority() const noexcept
{
    return npc_.controlPriority();
}

double CombatEngine::npcHealThreshold() const noexcept
{
    return npc_.healThreshold();
}

const std::set<std::string>& CombatEngine::npcClassificationIgnore() const noexcept
{
    return npc_.classificationIgnore();
}

// Wall of Force planner use (a) (SPELL_IMPLEMENTATION_PLAN.md WF2): dome one enemy to take it out of the
// fight, as Forcecage does. See combat.hpp for the rules; range is the caller's.
bool CombatEngine::npcForceDomeOk(const BattleMap& bm, int agent_idx, const Spell& sp, int j) const
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (j < 0 || j >= n || !npcAttackable(bm, agent_idx, j)) return false;
    const PlacedAgent& t = agents[static_cast<std::size_t>(j)];
    if ((t.agent ? t.agent->getSize() : 1) > 1) return false;

    std::vector<Cell> ring, inside;
    forceDomeCells(t.origin, sp.radius, ring, inside);
    for (const Cell& c : ring)
        if (bm.isForceWall(c)) return false;                   // already walled in (or a wall in the way)
    const auto overlapsInside = [&](const PlacedAgent& pa) {
        const int sz = pa.agent ? pa.agent->getSize() : 1;
        for (const Cell& c : inside)
            if (c.col >= pa.origin.col && c.col < pa.origin.col + sz &&
                c.row >= pa.origin.row && c.row < pa.origin.row + sz) return true;
        return false;
    };
    bool otherEnemy = false;
    for (int k = 0; k < n; ++k) {
        if (k == j) continue;
        const PlacedAgent& pa = agents[static_cast<std::size_t>(k)];
        if (pa.removed_from_play || pa.on_deck) continue;
        if (k == agent_idx || areAllies(bm, agent_idx, k)) {
            if (!getAgentConditions(bm, k).dead && overlapsInside(pa)) return false;   // sealed in with it
        } else if (npcAttackable(bm, agent_idx, k)) {
            otherEnemy = true;
        }
    }
    return otherEnemy;
}

// PreferControl (Step 8): walk the DM-authored control_priority list IN ORDER and cast the FIRST entry that
// is castable right now with a valid enemy target/aim. Single-target control (Hold Person, Command) lands on
// the nearest attackable enemy (range + LoS gated); area control (Hypnotic Pattern, Slow) picks the aim that
// maximizes net enemies caught (reusing npcAreaNetEnemies, selective_targeting-aware). Priority is ABSOLUTE —
// the first list entry that yields a valid cast wins, so DM order dictates which control lands, not scoring.
// Concentration guard: never spend the action on a concentration control spell while already concentrating
// (don't drop a live effect for another). If a control spell is castable but no target is in range from the
// current cell, return approach_target (nearest enemy) so runCasterTurn closes distance and re-plans. With no
// castable control spell at all → empty plan → weapon-turn fallback.
NpcCastPlan CombatEngine::npcPlanControlCast(const BattleMap& bm, int agent_idx) const noexcept
{
    NpcCastPlan plan;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return plan;

    const PlacedAgent& caster = agents[static_cast<std::size_t>(agent_idx)];
    const Cell casterOrigin = caster.origin;
    const int  casterSize   = caster.agent ? caster.agent->getSize() : 1;
    const bool concentrating = npcHoldsConcentration(bm, agent_idx);

    const std::vector<int> castable = npcCastableSpells(bm, agent_idx);
    bool haveControlSpell = false;   // some control spell is castable (may just be out of range) → approach

    for (const std::string& wantName : npcControlPriority()) {
        // Find the castable spell instance matching this priority name (slot / N-day / expended gating
        // already applied by availableCastableSpells, so a match here is castable RIGHT NOW).
        int si = -1;
        for (int c : castable)
            if (caster.spells[static_cast<std::size_t>(c)].name == wantName) { si = c; break; }
        if (si < 0) continue;

        const Spell& sp = caster.spells[static_cast<std::size_t>(si)];
        // Never drop a live concentration control effect for another concentration spell.
        if (concentrating && sp.requires_concentration) continue;

        haveControlSpell = true;   // castable in principle — worth approaching for if out of range

        const bool isArea = sp.geometry != Spell::Single && sp.geometry != Spell::Multiple;
        const int  rangeFt = effectiveSpellRange(bm, agent_idx, sp);

        if (sp.creates_force_wall) {
            // Wall of Force (WF2, use (a)): dome the strongest enemy in range — most HP left, then the
            // larger maximum, then the nearer. The runCasterTurn executor casts it as a dome.
            int best = -1, bestHp = -1, bestMax = -1, bestDist = std::numeric_limits<int>::max();
            for (int j = 0; j < n; ++j) {
                if (!npcForceDomeOk(bm, agent_idx, sp, j)) continue;
                const Cell o = agents[static_cast<std::size_t>(j)].origin;
                const int dCells = std::max(std::abs(o.col - casterOrigin.col), std::abs(o.row - casterOrigin.row));
                if (dCells * 5 > rangeFt) continue;
                const Agent::Stats st = bm.getAgentStats(j);
                if (st.hp_cur > bestHp || (st.hp_cur == bestHp &&
                        (st.hp_max > bestMax || (st.hp_max == bestMax && dCells < bestDist)))) {
                    best = j; bestHp = st.hp_cur; bestMax = st.hp_max; bestDist = dCells;
                }
            }
            if (best >= 0) {
                plan.spell_idx      = si;
                plan.aim            = agents[static_cast<std::size_t>(best)].origin;
                plan.score          = 1;
                plan.target_indices = {};   // the dome is aimed at the cell; it rolls nothing
                return plan;
            }
            continue;
        }

        if (isArea) {
            // Area control: aim at the enemy cluster that catches the most net enemies (>0). Placed areas
            // (Sphere/Square/Rectangle — a Rectangle aims with the single-point form, a centered box) are
            // range-gated to the aim; self-origin Cone/Line need only LoS (mirrors AoE).
            const bool placedArea = (sp.geometry == Spell::Sphere || sp.geometry == Spell::Square
                                     || sp.geometry == Spell::Rectangle);
            int  bestNet = 0;
            Cell bestAim{};
            for (int ai = 0; ai < n; ++ai) {
                if (!npcAttackable(bm, agent_idx, ai)) continue;
                const Cell aim = agents[static_cast<std::size_t>(ai)].origin;
                if (placedArea) {
                    const int dCells = std::max(std::abs(aim.col - casterOrigin.col),
                                                std::abs(aim.row - casterOrigin.row));
                    if (dCells * 5 > rangeFt) continue;
                }
                if (!bm.hasLineOfSight(casterOrigin, casterSize, aim, 1)) continue;
                const int net = npcAreaNetEnemies(bm, sp, agent_idx, aim);
                if (net > bestNet) { bestNet = net; bestAim = aim; }
            }
            if (bestNet > 0) {
                plan.spell_idx      = si;
                plan.aim            = bestAim;
                plan.score          = bestNet;
                plan.target_indices = {};   // engine computes the area's targets (resolveAoeTargets)
                return plan;                // first priority entry with a valid cast wins
            }
        } else {
            // Single-target control (W8c): the attackable enemy within range + LoS whose control denies the
            // most, P(fail) × its damage per round (npcControlTargetValue); ties → lowest HP, then nearest.
            int best = -1, bestDist = std::numeric_limits<int>::max(), bestHp = std::numeric_limits<int>::max();
            double bestVal = -1.0;
            for (int j = 0; j < n; ++j) {
                if (!npcAttackable(bm, agent_idx, j)) continue;
                // A spell limited to some creature types (Disruption: Fiends and Undead) only plans
                // against those (RAVENLOFT_ITEMS_PLAN.md RI7); executeSpell would drop anyone else.
                if (sp.affects_creature_mask &&
                    !(bm.getAgentStats(j).creatureTypeMask() & sp.affects_creature_mask)) continue;
                const Cell tOrigin = agents[static_cast<std::size_t>(j)].origin;
                const int  tSize   = agents[static_cast<std::size_t>(j)].agent
                                   ? agents[static_cast<std::size_t>(j)].agent->getSize() : 1;
                const int dCells = std::max(std::abs(tOrigin.col - casterOrigin.col),
                                            std::abs(tOrigin.row - casterOrigin.row));
                if (dCells * 5 > rangeFt) continue;                            // beyond casting range
                if (!bm.hasLineOfSight(casterOrigin, casterSize, tOrigin, tSize)) continue;
                const int d  = footprintDistance(casterOrigin, casterSize, tOrigin, tSize);
                const int hp = bm.getAgentStats(j).hp_cur;
                const double v = npcControlTargetValue(bm, agent_idx, j, sp);
                if (v > bestVal + 1e-9 || (v > bestVal - 1e-9 &&
                        (hp < bestHp || (hp == bestHp && d < bestDist)))) {
                    best = j; bestVal = v; bestDist = d; bestHp = hp;
                }
            }
            if (best >= 0) {
                plan.spell_idx      = si;
                plan.aim            = agents[static_cast<std::size_t>(best)].origin;
                plan.score          = 1;
                plan.target_indices = {best};
                // W8b: a target-scaling spell (Hold Person, Command) takes every other valid enemy in range
                // its slot covers (npcCoverCastSlot, which runCasterTurn spends), by the same value (W8c),
                // then lowest HP, then nearest.
                if (sp.geometry == Spell::Multiple && !repeatTargetSpell(sp)) {
                    const int cap = getNumTargetsForSpell(sp, std::max(npcCoverCastSlot(bm, agent_idx, si), sp.level),
                                                          bm.getAgentStats(agent_idx).char_level, false);
                    struct Extra { double v; int hp, d, j; };
                    std::vector<Extra> extra;
                    for (int j = 0; j < n; ++j) {
                        if (j == best || !npcAttackable(bm, agent_idx, j)) continue;
                        if (sp.affects_creature_mask &&
                            !(bm.getAgentStats(j).creatureTypeMask() & sp.affects_creature_mask)) continue;
                        const PlacedAgent& tp = agents[static_cast<std::size_t>(j)];
                        const int tSize = tp.agent ? tp.agent->getSize() : 1;
                        if (std::max(std::abs(tp.origin.col - casterOrigin.col),
                                     std::abs(tp.origin.row - casterOrigin.row)) * 5 > rangeFt) continue;
                        if (!bm.hasLineOfSight(casterOrigin, casterSize, tp.origin, tSize)) continue;
                        extra.push_back({npcControlTargetValue(bm, agent_idx, j, sp), bm.getAgentStats(j).hp_cur,
                                         footprintDistance(casterOrigin, casterSize, tp.origin, tSize), j});
                    }
                    std::stable_sort(extra.begin(), extra.end(), [](const Extra& a, const Extra& b) {
                        if (std::abs(a.v - b.v) > 1e-9) return a.v > b.v;
                        if (a.hp != b.hp) return a.hp < b.hp;
                        return a.d < b.d;
                    });
                    for (const Extra& e : extra) {
                        if (static_cast<int>(plan.target_indices.size()) >= cap) break;
                        plan.target_indices.push_back(e.j);
                    }
                    plan.score = static_cast<double>(plan.target_indices.size());
                }
                return plan;                // first priority entry with a valid cast wins
            }
        }
    }

    // No control spell was castable-with-a-target from here. If the agent HOLDS a castable control spell but
    // no enemy is in range, close on the nearest enemy so runCasterTurn re-plans + casts after approaching.
    if (haveControlSpell) plan.approach_target = npcSelectTarget(bm, agent_idx);
    return plan;   // spell_idx stays -1 (approach_target set ⇒ move; -1 ⇒ weapon fallback)
}

// Average HP restored by a heal spell (dice expectation + flat bonus), ignoring the caster's ability mod
// (unknown here and constant across the caster's own spells). Ranks candidate heals when several can cover
// the same wounded allies — a big single heal beats a small one (mirror of npcSpellAvgDamage).
static double npcSpellAvgHealing(const Spell& sp) noexcept
{
    const HealingRoll& h = sp.healing_type;
    return h.num_dice * (h.die_size + 1) / 2.0 + h.bonus;
}

// A heal spell for PreferHeal purposes: type Heal that actually restores HP (has healing dice or a flat
// bonus). Filters out Heal-typed spells that don't heal in the engine (Beacon of Hope, Mending, the unwired
// mass/resurrection entries) so the planner never "casts a heal" that heals nobody.
static bool isHpHealSpell(const Spell& sp) noexcept
{
    return sp.type == Spell::Heal && (sp.healing_type.num_dice > 0 || sp.healing_type.bonus > 0);
}

// PreferHeal (Step 9): keep allies up. Scan the caster's castable HP-restoring Heal spells and target the
// most-wounded allies — DOWNED allies first (a heal revives them via reviveOnHeal and rejoins initiative),
// then living allies by missing HP. Single heals (Cure Wounds, Healing Word, Heal) land on the single top-
// priority needy ally; Multiple heals (Mass Healing Word) fill target_indices with the top-N needy allies up
// to num_targets. Threshold gate: only cast when an ally is DOWNED or below heal_threshold_fraction of max HP
// (config-tunable, default 0.5) — otherwise return an empty plan so runCasterTurn falls back to a weapon turn
// (a healer with nobody to heal still fights). Range + LoS gated to each ally like npcPlanControlCast; if a
// heal is castable but no needy ally is reachable from here, approach_target closes on the neediest ally so
// runCasterTurn moves + re-plans. HP heals never require concentration, so no concentration guard is needed.
NpcCastPlan CombatEngine::npcPlanHealCast(const BattleMap& bm, int agent_idx) const noexcept
{
    NpcCastPlan plan;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return plan;

    const PlacedAgent& caster = agents[static_cast<std::size_t>(agent_idx)];
    const Cell   casterOrigin = caster.origin;
    const int    casterSize   = caster.agent ? caster.agent->getSize() : 1;
    const double threshold    = npcHealThreshold();

    // Gather healable allies (self included) worth a heal: DOWNED-but-living, or below the HP threshold.
    // `missing` ranks them; downed allies sort ahead of every conscious-but-wounded ally (see comparator).
    struct Needy { int idx; bool downed; int missing; };
    std::vector<Needy> needy;
    for (int j = 0; j < n; ++j) {
        const PlacedAgent& a = agents[static_cast<std::size_t>(j)];
        if (a.removed_from_play || a.on_deck) continue;
        if (j != agent_idx && !areAllies(bm, agent_idx, j)) continue;   // self or an ally only
        if (rules::untouchableApart(bm, agent_idx, j)) continue;   // Untouchable: out of reach
        if (getAgentConditions(bm, j).dead) continue;                   // true-dead needs revival magic, not a heal
        const Agent::Stats s = bm.getAgentStats(j);
        if (s.hp_max <= 0) continue;
        const bool downed = s.hp_cur <= 0;
        if (!downed && s.hp_cur >= threshold * s.hp_max) continue;      // healthy enough → not worth a heal
        needy.push_back({j, downed, s.hp_max - std::max(0, s.hp_cur)});
    }
    if (needy.empty()) return plan;   // nobody worth healing → weapon-turn fallback (spell_idx stays -1)

    // Priority order: downed allies first, then most-missing HP; ties → lower index (stable, deterministic).
    std::sort(needy.begin(), needy.end(), [](const Needy& a, const Needy& b) {
        if (a.downed != b.downed) return a.downed;          // downed before conscious
        if (a.missing != b.missing) return a.missing > b.missing;
        return a.idx < b.idx;
    });

    // Choose the best castable heal FROM THE CURRENT CELL. Score = number of needy allies actually healed
    // (a Multiple heal beats a Single one when 2+ are hurt), tie-broken by higher average healing (a big
    // single heal like Heal/Cure Wounds beats Healing Word for one badly-hurt ally). Each target must be in
    // range + LoS of the caster.
    bool   haveHealSpell = false;    // some HP heal is castable (maybe only out of range) → approach if unfilled
    double bestScore = 0.0;
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = caster.spells[static_cast<std::size_t>(si)];
        if (!isHpHealSpell(sp)) continue;
        haveHealSpell = true;

        const int rangeFt = effectiveSpellRange(bm, agent_idx, sp);
        auto reachable = [&](int t) -> bool {
            const Cell tOrigin = agents[static_cast<std::size_t>(t)].origin;
            const int  tSize   = agents[static_cast<std::size_t>(t)].agent
                               ? agents[static_cast<std::size_t>(t)].agent->getSize() : 1;
            const int dCells = std::max(std::abs(tOrigin.col - casterOrigin.col),
                                        std::abs(tOrigin.row - casterOrigin.row));
            if (dCells * 5 > rangeFt) return false;                     // beyond casting range
            return bm.hasLineOfSight(casterOrigin, casterSize, tOrigin, tSize);
        };

        // How many creatures this spell can affect: Multiple heals hit up to num_targets, everything else one.
        const int cap = (sp.geometry == Spell::Multiple) ? std::max(1, sp.num_targets) : 1;
        std::vector<int> picks;
        for (const Needy& nd : needy) {
            if (static_cast<int>(picks.size()) >= cap) break;
            if (reachable(nd.idx)) picks.push_back(nd.idx);
        }
        if (picks.empty()) continue;

        const double score = static_cast<double>(picks.size()) * 1000.0 + npcSpellAvgHealing(sp);
        if (score > bestScore) {
            bestScore           = score;
            plan.spell_idx      = si;
            plan.target_indices = picks;
            plan.aim            = agents[static_cast<std::size_t>(picks.front())].origin;
            plan.score          = static_cast<double>(picks.size());
        }
    }

    if (plan.spell_idx >= 0) return plan;   // casting a heal on 1+ needy allies this turn

    // A heal is held but no needy ally is reachable from here → close on the neediest ally (front of the
    // sorted list) so runCasterTurn moves + re-plans. No heal at all → empty plan → weapon-turn fallback.
    if (haveHealSpell) plan.approach_target = needy.front().idx;
    return plan;
}

// A support buff for PreferSupport purposes: a Help spell that applies at least one NAMED condition (e.g.
// Bless → "Blessed", Aid → "Aided", Shield of Faith → the AC ward). The named condition is what lets the
// planner tell whether an ally already carries the buff; a Help spell with no condition to check would be
// re-cast every turn, so it is excluded here.
static bool isSupportBuffSpell(const Spell& sp) noexcept
{
    return sp.type == Spell::Help && !sp.conditions.empty();
}

// PreferSupport (Step 10): keep the team buffed. Scan the caster's castable Help buff spells and apply them
// to allies (self included) who do NOT already carry that buff — checked by name against the live
// activeAgentConditions list, so a Blessed ally is never re-Blessed. Single buffs land on one unbuffed ally;
// Multiple buffs (Bless) fill target_indices up to num_targets. Among candidate allies the planner PREFERS
// those engaged with an enemy (adjacent, footprintDistance <= 1) so offensive buffs land where the fighting
// is, filling any remaining slots with the rest. Score = number of allies actually buffed (a wider buff
// beats a narrower one) tie-broken by higher spell level (a stronger buff). Concentration guard: a caster
// already concentrating skips any requires_concentration buff (never drops a live effect to re-buff), but a
// non-concentration buff still casts. Range + LoS gated to each ally like the other planners; if a buff is
// castable but every unbuffed ally is out of range, approach_target closes on the nearest unbuffed ally so
// runCasterTurn moves + re-plans. Once every reachable ally already carries a buff → empty plan → weapon
// fallback (a support caster with nobody to buff still fights).
NpcCastPlan CombatEngine::npcPlanSupportCast(const BattleMap& bm, int agent_idx) const noexcept
{
    NpcCastPlan plan;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return plan;

    const PlacedAgent& caster = agents[static_cast<std::size_t>(agent_idx)];
    const Cell   casterOrigin = caster.origin;
    const int    casterSize   = caster.agent ? caster.agent->getSize() : 1;
    const bool   concentrating = npcHoldsConcentration(bm, agent_idx);

    // In-play allies (self included) that could receive a buff. Whether one NEEDS a given buff is decided
    // per-spell below (an ally already carrying that spell's condition is skipped).
    std::vector<int> allies;
    for (int j = 0; j < n; ++j) {
        const PlacedAgent& a = agents[static_cast<std::size_t>(j)];
        if (a.removed_from_play || a.on_deck) continue;
        if (j != agent_idx && !areAllies(bm, agent_idx, j)) continue;   // self or an ally only
        if (rules::untouchableApart(bm, agent_idx, j)) continue;   // Untouchable: out of reach
        const auto cond = bm.getAgentConditions(j);
        if (cond.dead || cond.unconscious) continue;                    // a downed ally wants a heal, not a buff
        if (bm.getAgentStats(j).hp_cur <= 0) continue;
        allies.push_back(j);
    }
    if (allies.empty()) return plan;   // nobody to buff → weapon-turn fallback

    // Engaged = an ally with an enemy adjacent (footprintDistance <= 1); offensive buffs (Bless) prefer these.
    auto engaged = [&](int ally) -> bool {
        const Cell aOrigin = agents[static_cast<std::size_t>(ally)].origin;
        const int  aSize   = agents[static_cast<std::size_t>(ally)].agent
                           ? agents[static_cast<std::size_t>(ally)].agent->getSize() : 1;
        for (int k = 0; k < n; ++k) {
            if (!npcAttackable(bm, agent_idx, k)) continue;             // living, in-play enemy of the caster
            const Cell kOrigin = agents[static_cast<std::size_t>(k)].origin;
            const int  kSize   = agents[static_cast<std::size_t>(k)].agent
                               ? agents[static_cast<std::size_t>(k)].agent->getSize() : 1;
            if (footprintDistance(aOrigin, aSize, kOrigin, kSize) <= 1) return true;
        }
        return false;
    };

    // An ally already carries this spell's buff if it holds any of the spell's named conditions.
    auto alreadyBuffed = [&](int ally, const Spell& sp) -> bool {
        for (const AttackCondition& ac : sp.conditions)
            for (const ActiveAgentCondition& aac : activeAgentConditions())
                if (aac.agent_idx == ally && aac.condition_name == ac.condition_name) return true;
        return false;
    };

    bool   haveBuffSpell = false;                                       // some buff is castable (maybe out of range)
    int    approachAlly  = -1, approachDist = std::numeric_limits<int>::max();
    double bestScore = 0.0;
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = caster.spells[static_cast<std::size_t>(si)];
        if (!isSupportBuffSpell(sp)) continue;
        if (concentrating && sp.requires_concentration) continue;      // never drop a live concentration effect
        haveBuffSpell = true;

        const int rangeFt = effectiveSpellRange(bm, agent_idx, sp);
        auto reachable = [&](int t) -> bool {
            const Cell tOrigin = agents[static_cast<std::size_t>(t)].origin;
            const int  tSize   = agents[static_cast<std::size_t>(t)].agent
                               ? agents[static_cast<std::size_t>(t)].agent->getSize() : 1;
            const int dCells = std::max(std::abs(tOrigin.col - casterOrigin.col),
                                        std::abs(tOrigin.row - casterOrigin.row));
            if (dCells * 5 > rangeFt) return false;                     // beyond casting range
            return bm.hasLineOfSight(casterOrigin, casterSize, tOrigin, tSize);
        };

        // Candidate allies that lack THIS buff. Track the nearest unbuffed ally (in or out of range) so an
        // out-of-range buff can drive an approach.
        std::vector<int> candidates;
        for (int a : allies) {
            if (alreadyBuffed(a, sp)) continue;
            const Cell aOrigin = agents[static_cast<std::size_t>(a)].origin;
            const int  aSize   = agents[static_cast<std::size_t>(a)].agent
                               ? agents[static_cast<std::size_t>(a)].agent->getSize() : 1;
            const int d = footprintDistance(casterOrigin, casterSize, aOrigin, aSize);
            if (d < approachDist) { approachDist = d; approachAlly = a; }
            if (reachable(a)) candidates.push_back(a);
        }
        if (candidates.empty()) continue;

        // Prefer allies engaged with an enemy; ties → lower index (stable, deterministic).
        std::sort(candidates.begin(), candidates.end(), [&](int a, int b) {
            const bool ea = engaged(a), eb = engaged(b);
            if (ea != eb) return ea;
            return a < b;
        });

        const int cap = (sp.geometry == Spell::Multiple) ? std::max(1, sp.num_targets) : 1;
        std::vector<int> picks(candidates.begin(),
                               candidates.begin() + std::min<std::size_t>(candidates.size(),
                                                                          static_cast<std::size_t>(cap)));

        const double score = static_cast<double>(picks.size()) * 1000.0 + sp.level;
        if (score > bestScore) {
            bestScore           = score;
            plan.spell_idx      = si;
            plan.target_indices = picks;
            plan.aim            = agents[static_cast<std::size_t>(picks.front())].origin;
            plan.score          = static_cast<double>(picks.size());
        }
    }

    if (plan.spell_idx >= 0) return plan;   // buffing 1+ allies this turn

    // A buff is held but no unbuffed ally is reachable from here → close on the nearest unbuffed ally so
    // runCasterTurn moves + re-plans. No buff at all (or every ally already buffed) → weapon-turn fallback.
    if (haveBuffSpell && approachAlly >= 0) plan.approach_target = approachAlly;
    return plan;
}

FlowStatus CombatEngine::runCasterTurn(BattleMap& bm, int agent_idx, CasterIntent intent)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;

    auto curOrigin = [&]() -> Cell {
        return bm.placedAgents()[static_cast<std::size_t>(agent_idx)].origin;
    };

    NpcTurnState& st = npc_.turn();
    bool resuming_after_move = false;
    if (st.active && st.agent_idx == agent_idx) {        // resuming after a parked window
        if (st.cast_launched) {                          // the single cast already resolved → turn over
            st = NpcTurnState{};
            return FlowStatus::Completed;
        }
        if (st.cast_moving) {
            // The approach move (bringing the spell into range) resolved after parking on an OA. Re-plan
            // and cast from the new cell — do NOT re-seed movement or approach a second time.
            st.cast_moving = false;
            resuming_after_move = true;
        } else {
            // No cast launched and not approaching → this turn fell back to a weapon turn. Resume it:
            // runWeaponTurn owns npc_.turn() and detects the resume via (active && agent_idx match).
            return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});
        }
    }

    // A macro-action (Step 5) forces the spell and the target; otherwise the intent's planner picks both.
    const std::optional<NpcMacroAction> forced = npc_.forcedMacro();
    const auto planNow = [&] {
        return forced ? npcForcedCastPlan(bm, agent_idx, *forced) : npcPlanCasterCast(bm, agent_idx, intent);
    };

    // Plan from the CURRENT position (fresh turn, or the cell we ended the approach move on).
    NpcCastPlan plan = planNow();

    if (!resuming_after_move && plan.spell_idx < 0) {
        // Nothing castable from here. Two very different situations (mirrors runAoeTurn):
        //   · No relevant spell at all (approach_target < 0) → act like a Simple weapon attacker so the
        //     caster is not idle (runWeaponTurn seeds npc_.turn() from scratch).
        //   · A worthwhile spell IS held but its target is out of range (approach_target >= 0) → close the
        //     distance to that ally/enemy, then re-plan and cast this turn if the approach reached range.
        if (plan.approach_target < 0)
            return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});   // st still inactive → fresh weapon turn

        // Seed the agent's OWN movement budget (mirrors runWeaponTurn) so the approach can spend it.
        st           = NpcTurnState{};
        st.active    = true;
        st.agent_idx = agent_idx;
        st.phase     = NpcTurnState::Done;
        st.cast_moving = true;                           // resume-marker: re-plan + cast if the move parks
        npcSeedTurnMovement(bm, agent_idx);   // skipped when runNpcTurn seeded it before the buff phase

        Cell dest{};
        if (npcFindApproachCell(bm, agent_idx, plan.approach_target, dest) && dest != curOrigin()) {
            log_("NPC {} moves to bring a spell into range", agentName(bm, agent_idx));
            if (beginMove(bm, agent_idx, dest, npcMovementType(bm, agent_idx)) == FlowStatus::AwaitingDecision)
                return FlowStatus::AwaitingDecision;     // parked on an OA; resume re-plans + casts
        }
        st.cast_moving = false;
        plan = planNow();                                // re-plan from the new position
    }

    if (plan.spell_idx < 0) {
        // Still nothing to cast even after approaching. The Action is unspent, so fight with it rather than
        // idle: an adjacent enemy can leave the planner with no move to make (an area spell centred on it
        // would also catch the caster) and the turn used to end silently with no attack. Hand off to the
        // weapon executor as a RESUMED turn (active, PickAndMove) so it keeps the movement already spent
        // instead of refilling it. A park inside it resumes through the non-cast branch above.
        st           = NpcTurnState{};
        st.active    = true;
        st.agent_idx = agent_idx;
        st.phase     = NpcTurnState::PickAndMove;
        return runWeaponTurn(bm, agent_idx, NpcStrategyPolicy{});
    }

    // Commit the cast turn state BEFORE beginCast so a parked OnDeclareCast window resumes without re-casting.
    st           = NpcTurnState{};
    st.active    = true;
    st.agent_idx = agent_idx;
    st.phase     = NpcTurnState::Done;       // a caster turn is one action — no movement/attack phases
    st.cast_launched = true;                 // resume-guard: never re-cast (set BEFORE beginCast)

    SpellAction action;
    action.caster_idx     = agent_idx;
    action.spell_idx      = plan.spell_idx;
    action.slot_level     = npcMacroCastSlot(bm, agent_idx, plan.spell_idx);   // C19: a forced upcast
    action.aoe_col        = plan.aim.col;
    action.aoe_row        = plan.aim.row;
    action.target_indices = plan.target_indices;   // explicit targets (Single/Multiple/Heal/Support)
    // Wall of Force: the planners only ever dome a creature (WF2, use (a)).
    action.force_dome     = bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)].creates_force_wall;

    log_("NPC {} casts {}", agentName(bm, agent_idx),
         bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)].name);
    // Probability report: save / spell-attack chance per explicit target (Heal/Support spells are
    // Automatic and produce no lines).
    npcLogCastAnalysis(bm, agent_idx, plan.spell_idx, plan.target_indices);
    const int rt = plan.target_indices.empty() ? -1 : plan.target_indices.front();
    if (rt >= 0) renderAttack(agent_idx, rt);        // visualize from the caster toward a representative target
    recordNpcAnnounce(agent_idx, rt,
        rt >= 0 ? std::format("{} casts {} on {}!", agentName(bm, agent_idx),
                      bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)].name,
                      agentName(bm, rt))
                : std::format("{} casts {}!", agentName(bm, agent_idx),
                      bm.getAgentSpells(agent_idx)[static_cast<std::size_t>(plan.spell_idx)].name));

    if (beginCast(bm, action) == FlowStatus::AwaitingDecision)
        return FlowStatus::AwaitingDecision;  // parked for a human reaction; resume re-enters runCasterTurn

    // Cast resolved inline (no reaction) → the turn is complete.
    st = NpcTurnState{};
    return FlowStatus::Completed;
}

// ─────────────────────────────────────────────────────────────────────────────
//  NPC attack analysis — pre-attack probability report (see NpcAttackAnalysis)
//
//  Pure probability math over the same pieces the resolution paths roll:
//  rollToHit / rollDamage for weapons, rollSpellSave / rollSpellAttack for
//  spells. No dice are rolled and nothing mutates — every input is read
//  deterministically and random pieces (the d20, Bless's d4, damage dice) are
//  folded in as exact distributions.
// ─────────────────────────────────────────────────────────────────────────────

namespace {

// Probability mass function over non-negative integer damage totals: pmf[v] = P(damage == v).
using DamagePmf = std::vector<double>;

// Distribution of `count` summed uniform dice with `size` faces (pmf[0] = 1 when count == 0).
DamagePmf pmfDice(int count, int size)
{
    DamagePmf p{1.0};
    if (size < 1) return p;
    for (int i = 0; i < count; ++i) {
        DamagePmf q(p.size() + static_cast<std::size_t>(size), 0.0);
        for (std::size_t v = 0; v < p.size(); ++v) {
            if (p[v] == 0.0) continue;
            for (int f = 1; f <= size; ++f)
                q[v + static_cast<std::size_t>(f)] += p[v] / static_cast<double>(size);
        }
        p = std::move(q);
    }
    return p;
}

// Map every value through a resist/vuln/immune multiplier exactly as rollDamage does:
// modified = int(value * mult) — C truncation, not rounding.
DamagePmf pmfScale(const DamagePmf& p, float mult)
{
    if (mult == 1.0f) return p;
    DamagePmf q(1, 0.0);   // grown as mass lands
    for (std::size_t v = 0; v < p.size(); ++v) {
        if (p[v] == 0.0) continue;
        const auto m = static_cast<std::size_t>(static_cast<float>(v) * mult);
        if (q.size() <= m) q.resize(m + 1, 0.0);
        q[m] += p[v];
    }
    return q;
}

// Distribution of the sum of two independent totals.
DamagePmf pmfConvolve(const DamagePmf& a, const DamagePmf& b)
{
    DamagePmf q(a.size() + b.size() - 1, 0.0);
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] == 0.0) continue;
        for (std::size_t j = 0; j < b.size(); ++j) q[i + j] += a[i] * b[j];
    }
    return q;
}

// P(max(0, total + flat_mod) >= threshold) — the std::max(0, …) mirrors rollDamage's clamp.
double pmfAtLeast(const DamagePmf& p, int flat_mod, int threshold)
{
    double s = 0.0;
    for (std::size_t v = 0; v < p.size(); ++v)
        if (std::max(0, static_cast<int>(v) + flat_mod) >= threshold) s += p[v];
    return s;
}

// Fold a per-die success probability through advantage/disadvantage. Valid because every
// success set on the kept d20 here is upward-closed (a higher die never turns a success
// into a failure), so max/min of two dice compose as 1-(1-p)² / p².
double advFold(double p, bool adv, bool dis)
{
    if (adv == dis) return p;
    return adv ? 1.0 - (1.0 - p) * (1.0 - p) : p * p;
}

} // namespace

NpcAttackAnalysis CombatEngine::npcAnalyzeAttack(const BattleMap& bm, int attacker_idx,
                                                 int target_idx, int weapon_idx) const noexcept
{
    NpcAttackAnalysis out;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (attacker_idx < 0 || attacker_idx >= n || target_idx < 0 || target_idx >= n) return out;
    const PlacedAgent& ap = agents[static_cast<std::size_t>(attacker_idx)];
    const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
    const Agent::Stats&      as = ap.agent->getStats();
    const Agent::Stats&      ts = tp.agent->getStats();
    const Agent::Conditions& ac = ap.agent->getConditions();
    const Agent::Conditions& tc = tp.agent->getConditions();
    const auto& weapons = bm.getAgentWeapons(attacker_idx);
    if (weapon_idx < 0 || weapon_idx >= static_cast<int>(weapons.size())) return out;
    Weapon w = weapons[static_cast<std::size_t>(weapon_idx)];
    rules::resolveUnarmedStrike(w, as);   // Martial Arts die / 1 + STR, as rollDamage resolves it

    // ── Advantage/disadvantage estimate: the dominant condition-driven sources of performAttack ──
    const int atk_sz = ap.agent->getSize(), tgt_sz = tp.agent->getSize();
    bool adv = ap.agent->hasAdvantage();
    bool dis = ap.agent->hasDisadvantage()
            || hasDisadvantage(w, bm, ap.origin, atk_sz, tp.origin, tgt_sz);   // long range
    const bool ranged = (w.type == WeaponType::Ranged);
    if (ranged && isThreatened(bm, attacker_idx)) dis = true;                  // firing in melee
    if (ac.blinded || ac.poisoned || ac.restrained) dis = true;
    if (ac.frightened) dis = true;                       // estimate: assume the fear source is visible
    if (ac.sapped || ac.mocked) dis = true;              // one-shot Disadvantage on the next attack
    if (ac.grappled && ac.grappler_idx != target_idx) dis = true;   // grappled: dis unless striking the grappler
    if (ac.hidden) adv = true;
    if (ac.invisible && !canPerceiveTarget(bm, target_idx, attacker_idx)) adv = true;
    if (ac.reckless_attack && w.type == WeaponType::Melee) adv = true;
    if (tc.paralyzed || tc.blinded || tc.stunned || tc.unconscious ||
        tc.restrained || tc.reckless_attack || tc.outlined || tc.stunning_strike_exposed) adv = true;
    const int dist = footprintDistance(ap.origin, atk_sz, tp.origin, tgt_sz);
    if (tc.prone) {
        if (dist <= 1) adv = true;
        else if (ranged) dis = true;
    }
    out.advantage = adv; out.disadvantage = dis;

    // ── To-hit (mirrors rollToHit): attack mod + Sacred Weapon + exhaustion vs the target's AC ──
    int attack_mod = attackModifier(w, as) + w.bonus_hit;
    if (as.hasClass(CharacterClass::Paladin) && as.sacred_weapon_turns > 0)
        attack_mod += as.sacred_weapon_bonus;
    const int flat      = attack_mod - 2 * ac.exhaustion_level;
    const int target_ac = ts.base_ac;   // resolveAttack rolls against base_ac

    // Chance the kept d20 hits: crit values auto-hit, a natural 1 auto-misses, else total vs AC.
    auto singleDieHit = [&](int bless) -> double {
        int hits = 0;
        for (int v = 1; v <= 20; ++v) {
            const bool crit = v >= as.crit_threshold;
            if (crit || (v != 1 && v + flat + bless >= target_ac)) ++hits;
        }
        return hits / 20.0;
    };
    double p_hit = 0.0;
    // Bless adds a fresh 1d4, Bane subtracts one, the target's Blade Ward subtracts another;
    // average over whichever dice are live. None active → a single net-0 term.
    {
        double wsum = 0.0;
        for (int b = as.blessed ? 1 : 0; b <= (as.blessed ? 4 : 0); ++b)
            for (int bn = as.baned ? 1 : 0; bn <= (as.baned ? 4 : 0); ++bn)
                for (int wd = ts.blade_warded ? 1 : 0; wd <= (ts.blade_warded ? 4 : 0); ++wd) {
                    p_hit += advFold(singleDieHit(b - bn - wd), adv, dis);
                    wsum  += 1.0;
                }
        p_hit /= wsum;
    }
    out.p_hit = p_hit;
    if (p_hit <= 0.0) return out;

    // ── Drop-if-hit: exact damage distribution vs hp_cur + temp_hp (temp HP absorbs first) ──
    // Mirrors rollDamage's composition: per-type dice × the target's resist/vuln/immune multiplier
    // (truncated), plus the flat mod (ability + weapon bonus) scaled by the primary type's
    // multiplier, plus an unscaled Rage bonus. Crit doubles the dice and is weighted by its share
    // of p_hit. Feat riders (GWF reroll, Tavern Brawler, …) are not modeled — this is an estimate.
    auto damagePmf = [&](bool crit) -> DamagePmf {
        DamagePmf total{1.0};
        for (const auto& dr : w.physicalDamageRolls) {
            if (!damageAppliesTo(dr.vs_creature_mask, ts.creatureTypeMask())) continue;   // M2
            const DamagePmf dice = pmfDice(crit ? dr.num_dice * 2 : dr.num_dice, dr.die_size);
            total = pmfConvolve(total,
                pmfScale(dice, effectivePhysicalDamageMult(as, ts, dr.type)));
        }
        for (const auto& dr : w.magicDamageRolls) {
            if (!damageAppliesTo(dr.vs_creature_mask, ts.creatureTypeMask())) continue;   // M2
            const DamagePmf dice = pmfDice(crit ? dr.num_dice * 2 : dr.num_dice, dr.die_size);
            total = pmfConvolve(total, pmfScale(dice, effectiveMagicDamageMult(as, ts, dr.type, false)));
        }
        return total;
    };
    int dmg_mod = damageAbilityMod(w, as);
    if (w.off_hand && !as.hasFeat("Two-Weapon Fighting") && dmg_mod > 0) dmg_mod = 0;
    dmg_mod += w.bonus_damage + rules::unarmedFlatOne(w, as);
    float mod_mult = 1.0f;   // the flat mod takes the primary damage type's multiplier (rollDamage)
    if (!w.physicalDamageRolls.empty())
        mod_mult = effectivePhysicalDamageMult(as, ts, w.physicalDamageRolls.front().type);
    else if (!w.magicDamageRolls.empty())
        mod_mult = effectiveMagicDamageMult(as, ts, w.magicDamageRolls.front().type, false);
    else
        mod_mult = effectivePhysicalDamageMult(as, ts, PhysicalDamage_t::Bludgeoning);
    int flat_dmg = static_cast<int>(static_cast<float>(dmg_mod) * mod_mult);
    if (ac.raging && as.hasClass(CharacterClass::Barbarian) &&
        (w.type == WeaponType::Melee || w.thrown))
        flat_dmg += getRageDamageBonus(as.char_level);    // added post-multiplier, like rollDamage

    const int threshold = std::max(1, ts.hp_cur + std::max(0, ts.temp_hp));
    const double p_crit  = advFold(std::clamp((21 - as.crit_threshold) / 20.0, 0.0, 1.0), adv, dis);
    const double p_drop_crit = pmfAtLeast(damagePmf(true),  flat_dmg, threshold);
    const double p_drop_norm = pmfAtLeast(damagePmf(false), flat_dmg, threshold);
    out.p_drop_given_hit = (p_crit * p_drop_crit + std::max(0.0, p_hit - p_crit) * p_drop_norm) / p_hit;
    return out;
}

double CombatEngine::npcSaveChance(const BattleMap& bm, int caster_idx, int target_idx,
                                   const Spell& sp) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (caster_idx < 0 || caster_idx >= n || target_idx < 0 || target_idx >= n) return 0.0;
    const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
    const Agent::Stats&      ts = tp.agent->getStats();
    const Agent::Conditions& tc = tp.agent->getConditions();

    // Paralyzed/Stunned/Unconscious auto-fail STR and DEX saves (mirrors rollSpellSave).
    if ((tc.paralyzed || tc.stunned || tc.unconscious) &&
        (sp.save_ability == SaveStr || sp.save_ability == SaveDex))
        return 0.0;

    const int dc = rules::spellSaveDcFor(agents[static_cast<std::size_t>(caster_idx)], sp);
    // Deterministic pieces of saveModFor (its Bless d4 is folded in by convolution below).
    int score = 0; bool prof = false;
    switch (sp.save_ability) {
        case SaveStr: score = ts.str;   prof = ts.save_prof_str;   break;
        case SaveDex: score = ts.dex;   prof = ts.save_prof_dex;   break;
        case SaveCon: score = ts.con;   prof = ts.save_prof_con;   break;
        case SaveInt: score = ts.intel; prof = ts.save_prof_intel; break;
        case SaveWis: score = ts.wis;   prof = ts.save_prof_wis;   break;
        default:      score = ts.cha;   prof = ts.save_prof_cha;   break;
    }
    const int mod = dndMod(score) + (prof ? ts.prof_bonus : 0) + auraSaveBonus(bm, target_idx)
                  + rules::carriedItemBonuses(tp).saves;   // RAVENLOFT M1

    const bool adv = tp.agent->hasAdvantage() || saveAdvantageFor(bm, target_idx, sp.save_ability);
    const bool dis = tp.agent->hasDisadvantage() || curseSaveDisadvantage(bm, target_idx, sp.save_ability);

    auto singleDieSave = [&](int bless) -> double {
        int ok = 0;
        for (int v = 1; v <= 20; ++v)
            if (v + mod + bless >= dc) ++ok;
        return ok / 20.0;
    };
    // Bless adds a fresh 1d4 to the save, Bane subtracts one; average over whichever dice are
    // live. Neither active → single net-0 term.
    double p = 0.0, wsum = 0.0;
    for (int b = ts.blessed ? 1 : 0; b <= (ts.blessed ? 4 : 0); ++b)
        for (int bn = ts.baned ? 1 : 0; bn <= (ts.baned ? 4 : 0); ++bn) {
            p    += advFold(singleDieSave(b - bn), adv, dis);
            wsum += 1.0;
        }
    return p / wsum;
}

double CombatEngine::npcSpellHitChance(const BattleMap& bm, int caster_idx, int target_idx,
                                       const Spell& sp) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (caster_idx < 0 || caster_idx >= n || target_idx < 0 || target_idx >= n) return 0.0;
    const PlacedAgent& cp = agents[static_cast<std::size_t>(caster_idx)];
    const Agent::Stats&      cs = cp.agent->getStats();
    const Agent::Conditions& cc = cp.agent->getConditions();
    const Agent::Conditions& tc = agents[static_cast<std::size_t>(target_idx)].agent->getConditions();

    // Mirrors rollSpellAttack's advantage/disadvantage sources.
    bool adv = cp.agent->hasAdvantage() || cs.innate_sorcery_turns > 0 || cc.invisible ||
               tc.blinded || tc.stunned;
    bool dis = cp.agent->hasDisadvantage() || cc.blinded;
    if (cc.frightened) dis = true;                       // estimate: assume the fear source is visible
    if (cc.grappled && cc.grappler_idx != target_idx) dis = true;
    if (sp.range > 0 && isThreatened(bm, caster_idx) && !cs.hasFeat("Spell Sniper")) dis = true;

    const int mod       = rules::spellAttackModFor(cp, sp);   // an item's spell_attack (ENSPELLED D1)
    const int target_ac = calculateAC(bm, target_idx);   // rollSpellAttack rolls against calculateAC

    auto singleDieHit = [&](int bless) -> double {
        int hits = 0;
        for (int v = 1; v <= 20; ++v) {
            const bool crit = v >= cs.crit_threshold;
            if (crit || (v != 1 && v + mod + bless >= target_ac)) ++hits;
        }
        return hits / 20.0;
    };
    // Bless adds a fresh 1d4 to the spell attack, Bane subtracts one, the target's Blade Ward
    // subtracts another; average over whichever dice are live. None active → single net-0 term.
    const bool warded = agents[static_cast<std::size_t>(target_idx)].agent->getStats().blade_warded;
    double p = 0.0, wsum = 0.0;
    for (int b = cs.blessed ? 1 : 0; b <= (cs.blessed ? 4 : 0); ++b)
        for (int bn = cs.baned ? 1 : 0; bn <= (cs.baned ? 4 : 0); ++bn)
            for (int wd = warded ? 1 : 0; wd <= (warded ? 4 : 0); ++wd) {
                p    += advFold(singleDieHit(b - bn - wd), adv, dis);
                wsum += 1.0;
            }
    return p / wsum;
}

// W8c (WIN_PROB_PLAN D_t, a first cut): the damage a creature is expected to deal with its Action this
// round, averaged over the enemies in play. The better of its weapon turn (the multiattack recipe, else
// num_attacks swings of its best weapon; each swing p_hit × average damage + p_crit × the dice again)
// and its best castable damage spell (npcBlastAvgDamage at the base slot, times the chance it lands:
// P(fail) + P(save) × the on-save share for a save spell, P(hit) for an attack spell). A creature that
// can't act (Incapacitated, Paralyzed, Stunned, Unconscious) scores 0.
double CombatEngine::npcDamagePerRound(const BattleMap& bm, int agent_idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return 0.0;
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    if (!me.agent) return 0.0;
    const Agent::Conditions& mc = me.agent->getConditions();
    if (mc.dead || mc.unconscious || mc.incapacitated || mc.paralyzed || mc.stunned) return 0.0;
    const Agent::Stats st = me.agent->getStats();

    std::vector<int> foes;
    for (int j = 0; j < n; ++j) {
        if (j == agent_idx || areAllies(bm, agent_idx, j)) continue;
        const PlacedAgent& p = agents[static_cast<std::size_t>(j)];
        if (!p.agent || p.removed_from_play || p.on_deck || p.summon_spell == "Invoke Duplicity") continue;
        if (p.agent->getStats().hp_cur <= 0 || p.agent->getConditions().dead) continue;
        foes.push_back(j);
    }
    if (foes.empty()) return 0.0;
    const double nf = static_cast<double>(foes.size());

    // One swing of weapon wi, averaged over the foes.
    const auto weapons = bm.getAgentWeapons(agent_idx);
    const double p_crit = std::clamp((21 - st.crit_threshold) / 20.0, 0.0, 1.0);
    auto swing = [&](int wi) -> double {
        if (wi < 0 || wi >= static_cast<int>(weapons.size())) return 0.0;
        Weapon w = weapons[static_cast<std::size_t>(wi)];
        if (w.name.empty() || w.is_shield) return 0.0;
        rules::resolveUnarmedStrike(w, st);
        double dice = 0.0;
        for (const auto& r : w.physicalDamageRolls) dice += r.num_dice * (r.die_size + 1) / 2.0;
        for (const auto& r : w.magicDamageRolls)    dice += r.num_dice * (r.die_size + 1) / 2.0;
        if (w.physicalDamageRolls.empty() && w.magicDamageRolls.empty())
            dice = w.damage_dice_count * (w.damage_dice + 1) / 2.0;
        const double hit_dmg = std::max(0.0, npcWeaponAvgDamage(w) + damageAbilityMod(w, st));
        double e = 0.0;
        for (int f : foes) {
            const double p = npcAnalyzeAttack(bm, agent_idx, f, wi).p_hit;
            e += p * hit_dmg + std::min(p, p_crit) * dice;
        }
        return e / nf;
    };

    double weapon_turn = 0.0;
    if (!st.multiattack.empty()) {
        for (const auto& [slot, cnt] : st.multiattack) weapon_turn += std::max(0, cnt) * swing(slot);
    }
    if (weapon_turn <= 0.0) {
        double best = 0.0;
        for (int wi = 0; wi < static_cast<int>(weapons.size()); ++wi) best = std::max(best, swing(wi));
        weapon_turn = std::max(1, st.num_attacks) * best;
    }

    double spell_turn = 0.0;
    const auto& spells = me.spells;
    for (int si : npcCastableSpells(bm, agent_idx)) {
        const Spell& sp = spells[static_cast<std::size_t>(si)];
        if (!npcIsBlastSpell(sp) || sp.casting_time != Spell::Action) continue;
        const double avg = npcBlastAvgDamage(bm, agent_idx, sp, 0);
        double land = 0.0;
        for (int f : foes) {
            if (sp.attack_type == Spell::Save) {
                const bool cantrip_zero = sp.level == 0 && sp.cantrip_dice_per_tier > 0 && sp.resource_name.empty();
                const double on_save = sp.full_damage_on_save ? 1.0
                                     : (sp.no_damage_on_save || cantrip_zero) ? 0.0 : 0.5;
                const double ps = npcSaveChance(bm, agent_idx, f, sp);
                land += (1.0 - ps) + ps * on_save;
            } else if (sp.attack_type == Spell::AttackRoll) {
                land += npcSpellHitChance(bm, agent_idx, f, sp);
            } else {
                land += 1.0;
            }
        }
        spell_turn = std::max(spell_turn, avg * land / nf);
    }
    return std::max(weapon_turn, spell_turn);
}

// W8c: the damage a single-target control cast denies by landing on target_idx this round:
// P(target fails) × npcDamagePerRound(target). P(fail) is 1 − npcSaveChance for a save spell, the hit
// chance for an attack spell, 1 otherwise; a target with Legendary Resistance left saves for certain.
double CombatEngine::npcControlTargetValue(const BattleMap& bm, int caster_idx, int target_idx,
                                           const Spell& sp) const noexcept
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster_idx < 0 || caster_idx >= n || target_idx < 0 || target_idx >= n) return 0.0;
    double p_fail = 1.0;
    if (sp.attack_type == Spell::Save) {
        if (bm.getAgentStats(target_idx).legendary_resistance_current >= 1) return 0.0;
        p_fail = 1.0 - npcSaveChance(bm, caster_idx, target_idx, sp);
    } else if (sp.attack_type == Spell::AttackRoll) {
        p_fail = npcSpellHitChance(bm, caster_idx, target_idx, sp);
    }
    return p_fail * npcDamagePerRound(bm, target_idx);
}

void CombatEngine::npcLogAttackAnalysis(const BattleMap& bm, int attacker_idx, int target_idx,
                                        int weapon_idx)
{
    const auto& weapons = bm.getAgentWeapons(attacker_idx);
    if (weapon_idx < 0 || weapon_idx >= static_cast<int>(weapons.size())) return;
    const NpcAttackAnalysis a = npcAnalyzeAttack(bm, attacker_idx, target_idx, weapon_idx);
    const char* roll_note = (a.advantage && !a.disadvantage)   ? " (Advantage)"
                          : (!a.advantage && a.disadvantage)   ? " (Disadvantage)" : "";
    log_("Analysis: {} → {} with {}: {:.0f}% to hit{}; if it hits, {:.0f}% to drop the target",
         agentName(bm, attacker_idx), agentName(bm, target_idx),
         weapons[static_cast<std::size_t>(weapon_idx)].name,
         a.p_hit * 100.0, roll_note, a.p_drop_given_hit * 100.0);
}

void CombatEngine::npcLogCastAnalysis(const BattleMap& bm, int caster_idx, int spell_idx,
                                      const std::vector<int>& target_indices)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster_idx < 0 || caster_idx >= n) return;
    const auto& spells = bm.getAgentSpells(caster_idx);
    if (spell_idx < 0 || spell_idx >= static_cast<int>(spells.size())) return;
    const Spell& sp = spells[static_cast<std::size_t>(spell_idx)];

    if (sp.attack_type == Spell::Save) {
        auto ability_name = [](SaveAbility_t ab) -> const char* {
            switch (ab) {
                case SaveStr: return "STR";
                case SaveDex: return "DEX";
                case SaveCon: return "CON";
                case SaveInt: return "INT";
                case SaveWis: return "WIS";
                default:      return "CHA";
            }
        };
        const int dc = rules::spellSaveDcFor(bm.placedAgents()[static_cast<std::size_t>(caster_idx)], sp);
        for (int t : target_indices) {
            if (t < 0 || t >= n || t == caster_idx) continue;
            log_("Analysis: {} vs {} — {:.0f}% to save ({} save, DC {})",
                 sp.name, agentName(bm, t), npcSaveChance(bm, caster_idx, t, sp) * 100.0,
                 ability_name(sp.save_ability), dc);
        }
    } else if (sp.attack_type == Spell::AttackRoll) {
        for (int t : target_indices) {
            if (t < 0 || t >= n || t == caster_idx) continue;
            log_("Analysis: {} vs {} — {:.0f}% to hit",
                 sp.name, agentName(bm, t), npcSpellHitChance(bm, caster_idx, t, sp) * 100.0);
        }
    }
}

// ── NPC archetypes + the Level 5/6 fallback chain (NPC_LEARNING_PLAN.md Step 4) ──────────────────────

NpcArchetype CombatEngine::npcClassifyArchetype(const BattleMap& bm, int agent_idx) const noexcept
{
    const NpcRole role = npcClassifyRole(bm, agent_idx);
    if (role == NpcRole::Melee)  return NpcArchetype::Melee;
    if (role == NpcRole::Ranged) return NpcArchetype::Ranged;

    // Caster: tally the KNOWN combat-relevant spells (not just the castable ones, so the archetype doesn't
    // flicker as slots drain) by the planner each would feed. The predicates are the planners' own, so a
    // spell counts here exactly when that planner would consider casting it. A spell may feed two.
    const std::set<std::string>&    ignore  = npcClassificationIgnore();
    const std::vector<std::string>& control = npcControlPriority();
    std::array<int, kNpcArchetypeCount> count{};
    std::array<int, kNpcArchetypeCount> weight{};   // spell-slot weight: the sum of spell levels
    const auto tally = [&](NpcArchetype a, const Spell& sp) {
        count [static_cast<std::size_t>(a)] += 1;
        weight[static_cast<std::size_t>(a)] += std::max(0, sp.level);
    };
    for (const Spell& sp : bm.getAgentSpells(agent_idx)) {
        if (ignore.contains(npcLowerName(sp.name))) continue;
        if (isAoeBlastSpell(sp)) tally(NpcArchetype::Blaster, sp);
        if (std::find(control.begin(), control.end(), sp.name) != control.end())
            tally(NpcArchetype::Controller, sp);
        if (isHpHealSpell(sp) || isSupportBuffSpell(sp)) tally(NpcArchetype::HealerSupport, sp);
    }

    // Largest tally wins; ties by slot weight, then Blaster → Controller → HealerSupport (strict > keeps
    // the earlier one). Nothing tallied → Ranged.
    NpcArchetype best = NpcArchetype::Ranged;
    int bestCount = 0, bestWeight = 0;
    for (NpcArchetype a : {NpcArchetype::Blaster, NpcArchetype::Controller, NpcArchetype::HealerSupport}) {
        const int c = count [static_cast<std::size_t>(a)];
        const int w = weight[static_cast<std::size_t>(a)];
        if (c > bestCount || (c == bestCount && c > 0 && w > bestWeight)) {
            best = a; bestCount = c; bestWeight = w;
        }
    }
    return best;
}

bool CombatEngine::npcStrategyActionable(const BattleMap& bm, int agent_idx,
                                         NpcAutomationStrategy s) const noexcept
{
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return false;

    const auto anyEnemy = [&](auto&& pred) {
        for (int j = 0; j < n; ++j)
            if (npcAttackable(bm, agent_idx, j) && pred(j)) return true;
        return false;
    };
    // Ranged needs a ranged weapon and an enemy it can see from here ("no LOS → Melee", Step 4). The
    // engine tracks no ammunition, so owning the weapon is the ammo test.
    const auto rangedOk = [&] {
        bool hasRanged = false;
        for (const Weapon& w : bm.getAgentWeapons(agent_idx))
            if (!w.is_shield && w.type == WeaponType::Ranged) { hasRanged = true; break; }
        if (!hasRanged) return false;
        const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
        const int mySize = me.agent ? me.agent->getSize() : 1;
        return anyEnemy([&](int j) {
            const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
            return bm.hasLineOfSight(me.origin, mySize, e.origin, e.agent ? e.agent->getSize() : 1);
        });
    };
    const auto castOk = [](const NpcCastPlan& p) { return p.spell_idx >= 0 || p.approach_target >= 0; };

    switch (s) {
        case NpcAutomationStrategy::Simple:             return anyEnemy([](int) { return true; });
        case NpcAutomationStrategy::PreferTargetCaster: return anyEnemy([&](int j) { return npcIsCaster(bm, j); });
        case NpcAutomationStrategy::PreferAOE:          return npcPlanAoeCast(bm, agent_idx).spell_idx >= 0;
        case NpcAutomationStrategy::PreferRange:        return rangedOk();
        case NpcAutomationStrategy::PreferHide:         return npcHasStealthTools(bm, agent_idx) && rangedOk();
        case NpcAutomationStrategy::NoOp:               return false;
        case NpcAutomationStrategy::PreferControl:      return castOk(npcPlanControlCast(bm, agent_idx));
        case NpcAutomationStrategy::PreferHeal:         return castOk(npcPlanHealCast(bm, agent_idx));
        case NpcAutomationStrategy::PreferSupport:      return castOk(npcPlanSupportCast(bm, agent_idx));
        case NpcAutomationStrategy::PreferBlast:        return castOk(npcPlanBlastCast(bm, agent_idx));
        case NpcAutomationStrategy::Policy:             return false;   // a policy is not a stand-in model entry
    }
    return false;
}

std::vector<NpcArchetype> CombatEngine::npcArchetypeChain(NpcArchetype a)
{
    using A = NpcArchetype;
    switch (a) {
        case A::Melee:         return {A::Melee};
        case A::Ranged:        return {A::Ranged, A::Melee};
        case A::Blaster:       return {A::Blaster, A::Ranged, A::Melee};
        case A::Controller:    return {A::Controller, A::Blaster, A::Ranged, A::Melee};
        case A::HealerSupport: return {A::HealerSupport, A::Controller, A::Ranged, A::Melee};
    }
    return {A::Melee};
}

std::vector<NpcAutomationStrategy> CombatEngine::npcArchetypeStrategies(NpcArchetype a)
{
    using S = NpcAutomationStrategy;
    switch (a) {
        case NpcArchetype::Melee:         return {S::Simple};
        case NpcArchetype::Ranged:        return {S::PreferHide, S::PreferRange};   // Hide only with stealth tools
        case NpcArchetype::Blaster:       return {S::PreferAOE};
        case NpcArchetype::Controller:    return {S::PreferControl};
        case NpcArchetype::HealerSupport: return {S::PreferHeal, S::PreferSupport};
    }
    return {S::Simple};
}

void CombatEngine::setNpcArchetypeModel(NpcArchetype a, std::vector<NpcAutomationStrategy> ranked)
{
    npc_.setModel(a, std::move(ranked));
}

bool CombatEngine::npcModelsLoaded() const noexcept
{
    if (npc_.policy()) return true;
    return npc_.anyModel();
}

// ── Macro-actions, the policy seam and the entity observation (NPC_LEARNING_PLAN.md Step 5) ─────────

namespace {

const char* npcMacroKindName(NpcMacroKind k) noexcept
{
    switch (k) {
        case NpcMacroKind::Attack:    return "Attack";
        case NpcMacroKind::Kite:      return "Kite";
        case NpcMacroKind::AoE:       return "AoE";
        case NpcMacroKind::Control:   return "Control";
        case NpcMacroKind::Heal:      return "Heal";
        case NpcMacroKind::Support:   return "Support";
        case NpcMacroKind::Hide:      return "Hide";
        case NpcMacroKind::Dash:      return "Dash";
        case NpcMacroKind::Disengage: return "Disengage";
        case NpcMacroKind::Dodge:     return "Dodge";
        case NpcMacroKind::Flee:      return "Flee";
        case NpcMacroKind::Buff:      return "Buff";
        case NpcMacroKind::Blast:     return "Blast";
    }
    return "?";
}

// An ally already carries this buff spell if it holds any of the spell's named conditions — the test
// npcPlanSupportCast applies.
bool npcHasBuff(const std::vector<ActiveAgentCondition>& active, int ally, const Spell& sp) noexcept
{
    for (const AttackCondition& ac : sp.conditions)
        for (const ActiveAgentCondition& aac : active)
            if (aac.agent_idx == ally && aac.condition_name == ac.condition_name) return true;
    return false;
}

bool npcIsAreaSpell(const Spell& sp) noexcept
{
    return sp.geometry != Spell::Single && sp.geometry != Spell::Multiple;
}

bool npcIsPlacedArea(const Spell& sp) noexcept
{
    return sp.geometry == Spell::Sphere || sp.geometry == Spell::Square || sp.geometry == Spell::Rectangle;
}

int chebyshevCells(Cell a, Cell b) noexcept
{
    return std::max(std::abs(a.col - b.col), std::abs(a.row - b.row));
}

} // namespace

std::vector<NpcMacroAction> CombatEngine::availableMacroActions(const BattleMap& bm, int agent_idx) const
{
    std::vector<NpcMacroAction> out;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return out;
    using K = NpcMacroKind;
    const auto at = [&](int j) -> const PlacedAgent& { return agents[static_cast<std::size_t>(j)]; };

    // An agent that can't act has no legal macro-action; one that can't move has no legal Dash/Disengage/Flee.
    const auto self = bm.getAgentConditions(agent_idx);
    const bool canAct = !(self.incapacitated || self.paralyzed || self.stunned || self.petrified ||
                          self.unconscious || self.dead);
    const Agent::Stats selfStats = bm.getAgentStats(agent_idx);
    const bool canMove = canAct && canAgentMove(bm, agent_idx) &&
                         (selfStats.speed_walk > 0 || selfStats.speed_fly > 0 || selfStats.speed_swim > 0);
    const auto add = [&](K k, int tgt, Cell cell, int spell, bool legal) {
        out.push_back(NpcMacroAction{k, tgt, cell, spell, legal && canAct});
    };

    // Enemies and allies (self included) still in play and not dead, by index.
    std::vector<int> enemies, allies;
    std::vector<char> attackable(static_cast<std::size_t>(n), 0);
    bool anyAttackable = false;
    for (int j = 0; j < n; ++j) {
        if (at(j).removed_from_play || at(j).on_deck) continue;
        if (rules::untouchableApart(bm, agent_idx, j)) continue;   // Untouchable: out of reach
        if (getAgentConditions(bm, j).dead) continue;
        if (j == agent_idx || areAllies(bm, agent_idx, j)) { allies.push_back(j); continue; }
        enemies.push_back(j);
        if (npcAttackable(bm, agent_idx, j)) { attackable[static_cast<std::size_t>(j)] = 1; anyAttackable = true; }
    }
    const auto canHit = [&](int j) { return attackable[static_cast<std::size_t>(j)] != 0; };
    const Cell none{-1, -1};

    for (K k : {K::Attack, K::Kite})
        for (int j : enemies) add(k, j, at(j).origin, -1, canHit(j));

    const std::vector<int> castable = npcCastableSpells(bm, agent_idx);
    const bool concentrating = npcHoldsConcentration(bm, agent_idx);
    const auto& spells = at(agent_idx).spells;
    const auto spellAt = [&](int si) -> const Spell& { return spells[static_cast<std::size_t>(si)]; };

    // C19 (Step 5c.7a): the highest slot a spell can be upcast to, when a slot-paying caster has one above the
    // lowest and the spell gains targets or dice from it; 0 = no upcast candidate.
    const auto upcastSlot = [&](int si) {
        const Spell& sp = spellAt(si);
        const int lowest = npcCastSlotLevel(bm, agent_idx, si);
        if (lowest <= 0 || (sp.targets_per_upcast_level <= 0 && sp.upcast_dice_bonus <= 0)) return 0;
        for (int lvl = 9; lvl > lowest; --lvl)
            if (selfStats.spell_slots_remaining[static_cast<std::size_t>(lvl - 1)] > 0) return lvl;
        return 0;
    };
    // A spell candidate, then its upcast twin right after it.
    const auto addSpell = [&](K k, int tgt, Cell cell, int si, bool legal, int up) {
        add(k, tgt, cell, si, legal);
        if (up > 0) {
            out.push_back(out.back());
            out.back().slot_level = up;
        }
    };
    // C18: a spell kept to some creature types (Hold Person: Humanoids) has nothing to do to anyone else.
    const auto typeOk = [&](const Spell& sp, int j) {
        return !sp.affects_creature_mask || (bm.getAgentStats(j).creatureTypeMask() & sp.affects_creature_mask) != 0;
    };

    for (int si : castable) {
        const Spell& sp = spellAt(si);
        if (!isAoeBlastSpell(sp)) continue;
        const int up = upcastSlot(si);
        for (int j : enemies)
            addSpell(K::AoE, j, at(j).origin, si,
                     canHit(j) && npcAreaNetEnemies(bm, sp, agent_idx, at(j).origin) > 0, up);
    }
    const std::vector<std::string>& control = npcControlPriority();
    for (int si : castable) {
        const Spell& sp = spellAt(si);
        if (std::find(control.begin(), control.end(), sp.name) == control.end()) continue;
        const bool blocked = concentrating && sp.requires_concentration;   // never drop a live effect
        const int up = upcastSlot(si);
        for (int j : enemies)
            addSpell(K::Control, j, at(j).origin, si,
                     !blocked && canHit(j) &&
                     (sp.creates_force_wall ? npcForceDomeOk(bm, agent_idx, sp, j) :   // WF2: a dome on j
                      (npcIsAreaSpell(sp) || typeOk(sp, j)) &&
                      (!npcIsAreaSpell(sp) || npcAreaNetEnemies(bm, sp, agent_idx, at(j).origin) > 0)), up);
    }
    for (int si : castable) {
        if (!isHpHealSpell(spellAt(si))) continue;
        const int up = upcastSlot(si);
        for (int a : allies) {
            const Agent::Stats s = bm.getAgentStats(a);
            addSpell(K::Heal, a, at(a).origin, si, s.hp_max > 0 && s.hp_cur < s.hp_max, up);
        }
    }
    for (int si : castable) {
        const Spell& sp = spellAt(si);
        if (!isSupportBuffSpell(sp)) continue;
        const bool blocked = concentrating && sp.requires_concentration;
        const int up = upcastSlot(si);
        for (int a : allies) {
            const auto c = bm.getAgentConditions(a);
            const bool standing = !c.unconscious && bm.getAgentStats(a).hp_cur > 0;
            addSpell(K::Support, a, at(a).origin, si,
                     !blocked && standing && !npcHasBuff(activeAgentConditions(), a, sp), up);
        }
    }

    add(K::Hide, -1, none, -1, npcHasStealthTools(bm, agent_idx));
    for (int j : enemies) add(K::Dash, j, at(j).origin, -1, canHit(j) && canMove);
    add(K::Disengage, -1, none, -1, canMove && anyAttackable);
    add(K::Dodge,     -1, none, -1, true);
    add(K::Flee,      -1, none, -1, canMove && anyAttackable);

    // Buff (Step 5b S6): the Action-cost self buffs, spells by index then features.
    const std::size_t firstBuff = out.size();
    npcAppendBuffCandidates(bm, agent_idx, out);
    for (std::size_t i = firstBuff; i < out.size(); ++i) out[i].legal = out[i].legal && canAct;

    // Blast (C17, Step 5c.7a): a directly targeted damage spell at each enemy, cantrips included.
    for (int si : castable) {
        const Spell& sp = spellAt(si);
        if (!npcIsBlastSpell(sp)) continue;
        const bool blocked = concentrating && sp.requires_concentration;
        const int up = upcastSlot(si);
        for (int j : enemies)
            addSpell(K::Blast, j, at(j).origin, si, !blocked && canHit(j) && typeOk(sp, j), up);
    }
    return out;
}

std::vector<bool> CombatEngine::macroActionMask(const BattleMap& bm, int agent_idx) const
{
    std::vector<bool> mask(static_cast<std::size_t>(kNpcMacroKindCount), false);
    for (const NpcMacroAction& a : availableMacroActions(bm, agent_idx))
        if (a.legal) mask[static_cast<std::size_t>(a.kind)] = true;
    return mask;
}

bool CombatEngine::npcPolicyPick(const BattleMap& bm, int agent_idx, NpcDecision& d) const
{
    if (!npc_.policy()) return false;
    const std::vector<NpcMacroAction> actions = availableMacroActions(bm, agent_idx);
    std::vector<int> ranking;
    try {
        ranking = npc_.policy()->rank(*this, bm, agent_idx, d.archetype, actions);
    } catch (...) {
        npc_.setPolicyError(std::current_exception());   // rethrown by runNpcTurn; the chain carries on
        return false;
    }
    for (std::size_t i = 0; i < ranking.size(); ++i) {
        const int k = ranking[i];
        if (k < 0 || k >= static_cast<int>(actions.size())) continue;
        const NpcMacroAction& a = actions[static_cast<std::size_t>(k)];
        if (!a.legal) continue;
        d.rung       = i == 0 ? NpcFallbackRung::TreeTop : NpcFallbackRung::TreeRanked;
        d.strategy   = NpcAutomationStrategy::Policy;
        d.has_macro  = true;
        d.macro      = a;
        d.macro_text = describeMacroAction(bm, agent_idx, a);
        return true;
    }
    return false;
}

FlowStatus CombatEngine::executeMacroAction(BattleMap& bm, int agent_idx, const NpcMacroAction& action)
{
    const int n = static_cast<int>(bm.placedAgents().size());
    if (agent_idx < 0 || agent_idx >= n) return FlowStatus::Completed;

    // The AoE / caster executors plan the forced spell + target while this is set (and on their resume).
    npc_.forcedMacro() = action;
    struct Reset {
        std::optional<NpcMacroAction>& m;
        ~Reset() { m.reset(); }
    } reset{npc_.forcedMacro()};

    using K = NpcMacroKind;
    NpcStrategyPolicy policy;
    switch (action.kind) {
        case K::Attack:
            policy.forced_target = action.target_agent;
            return runWeaponTurn(bm, agent_idx, policy);
        case K::Kite:   // the PreferRange turn, target forced
            policy.prefer_ranged = true;
            policy.kite          = true;
            policy.priority      = NpcTargetPriority::LowestHp;
            policy.forced_target = action.target_agent;
            return runWeaponTurn(bm, agent_idx, policy);
        case K::Hide:   // the PreferHide turn, its own targeting
            policy.prefer_ranged = true;
            policy.priority      = NpcTargetPriority::LowestHp;
            policy.conceal       = true;
            return runWeaponTurn(bm, agent_idx, policy);
        case K::AoE:     return runAoeTurn(bm, agent_idx);
        case K::Control: return runCasterTurn(bm, agent_idx, CasterIntent::Control);
        case K::Heal:    return runCasterTurn(bm, agent_idx, CasterIntent::Heal);
        case K::Support: return runCasterTurn(bm, agent_idx, CasterIntent::Support);
        case K::Blast:   return runCasterTurn(bm, agent_idx, CasterIntent::Blast);
        case K::Dash:
        case K::Disengage:
        case K::Dodge:
        case K::Flee:    return runMoveMacroTurn(bm, agent_idx, action);
        case K::Buff:    return runBuffMacroTurn(bm, agent_idx, action);
    }
    return FlowStatus::Completed;
}

NpcAoePlan CombatEngine::npcForcedAoePlan(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const
{
    NpcAoePlan plan;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n || a.spell_idx < 0) return plan;
    const auto castable = npcCastableSpells(bm, agent_idx);
    if (std::find(castable.begin(), castable.end(), a.spell_idx) == castable.end()) return plan;

    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const Spell& sp = me.spells[static_cast<std::size_t>(a.spell_idx)];
    // Aim at the creature the candidate aimed at, where it stands now; the stored cell if it has none.
    const Cell aim = (a.target_agent >= 0 && a.target_agent < n)
                   ? agents[static_cast<std::size_t>(a.target_agent)].origin : a.target_cell;
    // The planner's own gates: a placed area is range-gated to its aim; every area needs LoS to it.
    if (npcIsPlacedArea(sp) && chebyshevCells(aim, me.origin) * 5 > effectiveSpellRange(bm, agent_idx, sp))
        return plan;
    if (!bm.hasLineOfSight(me.origin, me.agent ? me.agent->getSize() : 1, aim, 1)) return plan;
    const int net = npcAreaNetEnemies(bm, sp, agent_idx, aim);
    if (net <= 0) return plan;
    plan.spell_idx   = a.spell_idx;
    plan.aim         = aim;
    plan.net_enemies = net;
    return plan;
}

NpcCastPlan CombatEngine::npcForcedCastPlan(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const
{
    NpcCastPlan plan;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n || a.spell_idx < 0 || a.target_agent < 0 || a.target_agent >= n)
        return plan;
    // The spell went (a slot spent mid-park, a Counterspell): empty plan → the weapon fallback.
    const auto castable = npcCastableSpells(bm, agent_idx);
    if (std::find(castable.begin(), castable.end(), a.spell_idx) == castable.end()) return plan;

    using K = NpcMacroKind;
    const PlacedAgent& me = agents[static_cast<std::size_t>(agent_idx)];
    const Spell& sp  = me.spells[static_cast<std::size_t>(a.spell_idx)];
    const int    ms  = me.agent ? me.agent->getSize() : 1;
    const int    t   = a.target_agent;
    const auto   at  = [&](int j) -> const PlacedAgent& { return agents[static_cast<std::size_t>(j)]; };

    // Still a target this kind of cast wants: the candidate list's legality test, re-run now.
    const auto wanted = [&](int j) -> bool {
        if (at(j).removed_from_play || at(j).on_deck) return false;
        if (rules::untouchableApart(bm, agent_idx, j)) return false;   // Untouchable: out of reach
        const bool friendly = j == agent_idx || areAllies(bm, agent_idx, j);
        // C18: a spell kept to some creature types (Hold Person: Humanoids) skips anyone else.
        const bool typeOk = npcIsAreaSpell(sp) || !sp.affects_creature_mask ||
                            (bm.getAgentStats(j).creatureTypeMask() & sp.affects_creature_mask) != 0;
        switch (a.kind) {
            case K::Control:
            case K::Blast:   return npcAttackable(bm, agent_idx, j) && typeOk;
            case K::Heal: {
                if (!friendly || getAgentConditions(bm, j).dead) return false;
                const Agent::Stats s = bm.getAgentStats(j);
                return s.hp_max > 0 && s.hp_cur < s.hp_max;
            }
            case K::Support: {
                if (!friendly) return false;
                const auto c = bm.getAgentConditions(j);
                if (c.dead || c.unconscious || bm.getAgentStats(j).hp_cur <= 0) return false;
                return !npcHasBuff(activeAgentConditions(), j, sp);
            }
            default: return false;
        }
    };
    if (!wanted(t)) return plan;

    const int rangeFt = effectiveSpellRange(bm, agent_idx, sp);
    const auto inRange = [&](int j) {
        const int js = at(j).agent ? at(j).agent->getSize() : 1;
        return chebyshevCells(at(j).origin, me.origin) * 5 <= rangeFt &&
               bm.hasLineOfSight(me.origin, ms, at(j).origin, js);
    };

    if (sp.creates_force_wall) {   // Wall of Force (WF2): a dome on the target, as npcPlanControlCast domes
        if (!npcForceDomeOk(bm, agent_idx, sp, t)) return plan;
        if (chebyshevCells(at(t).origin, me.origin) * 5 > rangeFt) {
            plan.approach_target = t;
            return plan;
        }
        plan.spell_idx = a.spell_idx;
        plan.aim       = at(t).origin;
        plan.score     = 1;
        return plan;
    }
    if (npcIsAreaSpell(sp)) {   // area control: aimed at the target's cell, as npcPlanControlCast aims
        const Cell aim = at(t).origin;
        const bool reach = (!npcIsPlacedArea(sp) || chebyshevCells(aim, me.origin) * 5 <= rangeFt) &&
                           bm.hasLineOfSight(me.origin, ms, aim, 1);
        const int  net = reach ? npcAreaNetEnemies(bm, sp, agent_idx, aim) : 0;
        if (net > 0) {
            plan.spell_idx = a.spell_idx;
            plan.aim       = aim;
            plan.score     = net;
            return plan;
        }
        plan.approach_target = t;
        return plan;
    }
    if (!inRange(t)) {          // castable, but out of range or sight: close on the target first
        plan.approach_target = t;
        return plan;
    }
    plan.spell_idx      = a.spell_idx;
    plan.aim            = at(t).origin;
    plan.target_indices = {t};
    plan.score          = 1;
    // C17 / C19 (Step 5c.7a): the targets the cast's slot allows. Beams and rays (Eldritch Blast, Scorching Ray)
    // all go to the target; a Multiple control or damage spell (upcast Hold Person) fills its other targets with
    // the nearest wanted enemies in range and sight.
    if (a.kind == K::Control || a.kind == K::Blast) {
        const int slot = (a.slot_level > 0 &&
                          bm.getAgentStats(agent_idx).spell_slots_remaining[static_cast<std::size_t>(
                              std::min(a.slot_level, 9) - 1)] > 0)
                       ? a.slot_level : npcCoverCastSlot(bm, agent_idx, a.spell_idx);
        const int cap = std::max(1, getNumTargetsForSpell(sp, std::max(slot, sp.level),
                                                         bm.getAgentStats(agent_idx).char_level, false));
        if (repeatTargetSpell(sp)) {
            plan.target_indices.assign(static_cast<std::size_t>(cap), t);
        } else if (sp.geometry == Spell::Multiple && cap > 1) {
            std::vector<int> extra;
            for (int j = 0; j < n; ++j)
                if (j != t && wanted(j) && inRange(j)) extra.push_back(j);
            std::stable_sort(extra.begin(), extra.end(), [&](int x, int y) {
                return chebyshevCells(at(x).origin, me.origin) < chebyshevCells(at(y).origin, me.origin);
            });
            for (int j : extra) {
                if (static_cast<int>(plan.target_indices.size()) >= cap) break;
                plan.target_indices.push_back(j);
            }
        }
        plan.score = static_cast<double>(plan.target_indices.size());
    }
    // A Multiple heal or buff fills its other targets with wanted allies in range: heals downed first, then
    // by missing HP (npcPlanHealCast's order); buffs by index.
    if (sp.geometry == Spell::Multiple && (a.kind == K::Heal || a.kind == K::Support)) {
        std::vector<int> extra;
        for (int j = 0; j < n; ++j)
            if (j != t && wanted(j) && inRange(j)) extra.push_back(j);
        if (a.kind == K::Heal)
            std::stable_sort(extra.begin(), extra.end(), [&](int x, int y) {
                const Agent::Stats sx = bm.getAgentStats(x), sy = bm.getAgentStats(y);
                const bool dx = sx.hp_cur <= 0, dy = sy.hp_cur <= 0;
                if (dx != dy) return dx;
                return sx.hp_max - std::max(0, sx.hp_cur) > sy.hp_max - std::max(0, sy.hp_cur);
            });
        const std::size_t cap = static_cast<std::size_t>(std::max(1, sp.num_targets));
        for (int j : extra) {
            if (plan.target_indices.size() >= cap) break;
            plan.target_indices.push_back(j);
        }
        plan.score = static_cast<double>(plan.target_indices.size());
    }
    return plan;
}

FlowStatus CombatEngine::runMoveMacroTurn(BattleMap& bm, int agent_idx, const NpcMacroAction& a)
{
    NpcTurnState& st = npc_.turn();
    // Resume after a parked OA on the way: the move already resolved, and these turns end with it.
    if (st.active && st.agent_idx == agent_idx && st.flee_move_launched) {
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }
    // Fresh turn: seed the agent's own movement budget, as runWeaponTurn / runFleeTurn do.
    st = NpcTurnState{};
    st.active    = true;
    st.agent_idx = agent_idx;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    Agent& me = *agents[static_cast<std::size_t>(agent_idx)].agent;
    npcSeedTurnMovement(bm, agent_idx);   // skipped when runNpcTurn seeded it before the buff phase
    const std::string name = agentName(bm, agent_idx);
    using K = NpcMacroKind;

    if (a.kind == K::Dodge) {
        me.dodge();
        log_("NPC {} takes the Dodge action", name);
        recordNpcAnnounce(agent_idx, -1, std::format("{} dodges!", name));
        st = NpcTurnState{};
        return FlowStatus::Completed;
    }

    const MovementType mt = npcMovementType(bm, agent_idx);
    if (a.kind == K::Dash || a.kind == K::Flee) bm.applyDash(agent_idx);   // the action doubles the budget
    if (a.kind == K::Disengage) me.disengage();                            // no opportunity attacks this turn

    const Cell origin = agents[static_cast<std::size_t>(agent_idx)].origin;
    Cell dest = origin;
    if (a.kind == K::Dash) {
        if (a.target_agent >= 0 && a.target_agent < n) {
            (void)npcFindApproachCell(bm, agent_idx, a.target_agent, dest);
            log_("NPC {} dashes toward {}", name, agentName(bm, a.target_agent));
            recordNpcAnnounce(agent_idx, a.target_agent,
                std::format("{} dashes toward {}!", name, agentName(bm, a.target_agent)));
        }
    } else {
        // Disengage / Flee: the reachable cell farthest from the nearest attackable enemy, ties → fewest
        // steps (staying put wins a tie, so the agent only moves for a real gain).
        const int ms = me.getSize();
        const auto safety = [&](Cell c) {
            int mn = std::numeric_limits<int>::max();
            for (int j = 0; j < n; ++j) {
                if (!npcAttackable(bm, agent_idx, j)) continue;
                const PlacedAgent& e = agents[static_cast<std::size_t>(j)];
                mn = std::min(mn, footprintDistance(c, ms, e.origin, e.agent->getSize()));
            }
            return mn;
        };
        const int budget = mt == MovementType::Fly  ? me.getFlyRemaining()
                         : mt == MovementType::Swim ? me.getSwimRemaining()
                                                    : me.getWalkRemaining();
        int bestSafety = safety(origin), bestSteps = 0;
        for (const Cell& c : bm.reachableCells(origin, ms, budget, mt, agent_idx)) {
            const int sf = safety(c), steps = chebyshevCells(c, origin);
            if (sf > bestSafety || (sf == bestSafety && steps < bestSteps)) {
                bestSafety = sf; bestSteps = steps; dest = c;
            }
        }
        const bool flee = a.kind == K::Flee;
        log_("NPC {} {}", name, flee ? "dashes away from its enemies" : "disengages");
        recordNpcAnnounce(agent_idx, -1, std::format("{} {}!", name, flee ? "flees" : "disengages"));
    }

    if (dest != origin) {
        st.flee_move_launched = true;   // set BEFORE beginMove so a park→resume ends the turn (no re-move)
        if (beginMove(bm, agent_idx, dest, mt) == FlowStatus::AwaitingDecision)
            return FlowStatus::AwaitingDecision;
    }
    st = NpcTurnState{};
    return FlowStatus::Completed;
}

NpcMacroAction CombatEngine::npcHeuristicMacroAction(const BattleMap& bm, int agent_idx) const
{
    using K = NpcMacroKind;
    using S = NpcAutomationStrategy;
    NpcMacroAction want;   // what Level 4 does, in macro terms; legal stays false until a candidate matches
    const int nearest = npcSelectTarget(bm, agent_idx);
    want.target_agent = nearest;

    // Mirror dispatchNpcTurn: the Level 4 strategy, with Bucket D's recharge AoE taking over the plain ones.
    S s = resolveHeuristicStrategy(bm, agent_idx, 4);
    // Step 5b S7: Level 4 buffs first on a turn the fight is imminent and nobody is adjacent yet.
    if (NpcMacroAction buff; npcLevel4BuffPick(bm, agent_idx, s, buff)) return buff;
    if (s != S::PreferAOE && s != S::PreferHide && s != S::PreferControl && s != S::PreferHeal &&
        s != S::PreferSupport && npcHasAvailableRechargeAoe(bm, agent_idx))
        s = S::PreferAOE;

    // A caster turn: the planned cast, or the approach toward its target, or the weapon fallback.
    const auto cast = [&](K k, const NpcCastPlan& p) {
        if (p.spell_idx >= 0) {
            want.kind         = k;
            want.spell_idx    = p.spell_idx;
            want.target_cell  = p.aim;
            want.target_agent = p.target_indices.empty() ? -1 : p.target_indices.front();
        } else if (p.approach_target >= 0) {
            want.kind         = k;
            want.target_agent = p.approach_target;
        }
    };
    switch (s) {
        case S::PreferTargetCaster:
            want.target_agent = npcSelectTarget(bm, agent_idx, true);
            break;
        case S::PreferRange:
            want.kind         = K::Kite;
            want.target_agent = npcSelectTarget(bm, agent_idx, false, NpcTargetPriority::LowestHp);
            break;
        case S::PreferHide:
            want.kind         = K::Hide;
            want.target_agent = -1;
            break;
        case S::PreferAOE: {
            const NpcAoePlan p = npcPlanAoeCast(bm, agent_idx);
            if (p.spell_idx >= 0) {
                want.kind         = K::AoE;
                want.spell_idx    = p.spell_idx;
                want.target_cell  = p.aim;
                want.target_agent = -1;
            } else if (npcHasCastableAoeSpell(bm, agent_idx)) {
                want.kind = K::AoE;   // approach the nearest enemy, then blast
            }
            break;
        }
        case S::PreferControl: cast(K::Control, npcPlanControlCast(bm, agent_idx)); break;
        case S::PreferHeal:    cast(K::Heal,    npcPlanHealCast(bm, agent_idx));    break;
        case S::PreferSupport: cast(K::Support, npcPlanSupportCast(bm, agent_idx)); break;
        case S::PreferBlast:   cast(K::Blast,   npcPlanBlastCast(bm, agent_idx));   break;
        default: break;        // Simple: Attack the nearest
    }

    // The best-matching candidate of that kind: spell (4) + target or aim cell (2) + legal (1).
    const std::vector<NpcMacroAction> cands = availableMacroActions(bm, agent_idx);
    int best = -1, bestScore = -1;
    for (int i = 0; i < static_cast<int>(cands.size()); ++i) {
        const NpcMacroAction& c = cands[static_cast<std::size_t>(i)];
        if (c.kind != want.kind) continue;
        int score = c.legal ? 1 : 0;
        if (want.spell_idx >= 0 && c.spell_idx == want.spell_idx) score += 4;
        if ((want.target_agent >= 0 && c.target_agent == want.target_agent) ||
            (want.target_agent < 0 && want.target_cell.col >= 0 && c.target_cell == want.target_cell))
            score += 2;
        if (score > bestScore) { bestScore = score; best = i; }
    }
    if (best >= 0) return cands[static_cast<std::size_t>(best)];
    return want;
}

std::string CombatEngine::describeMacroAction(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const
{
    std::string out = npcMacroKindName(a.kind);
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (a.kind == NpcMacroKind::Buff && agent_idx >= 0 && agent_idx < n)   // on the actor: no "→ self"
        return out + ": " + npcBuffCandidateName(bm, agent_idx, a);
    if (agent_idx >= 0 && agent_idx < n && a.spell_idx >= 0) {
        const auto& spells = agents[static_cast<std::size_t>(agent_idx)].spells;
        if (static_cast<std::size_t>(a.spell_idx) < spells.size())
            out += ": " + spells[static_cast<std::size_t>(a.spell_idx)].name;
    }
    if (a.target_agent >= 0 && a.target_agent < n) out += " → " + agentName(bm, a.target_agent);
    return out;
}

// The entity-token fields, in order. Distances are in cells (5 ft), divided by the scale noted.
const std::vector<std::string>& CombatEngine::entityObservationFields()
{
    static const std::vector<std::string> f = {
        "is_self", "is_ally", "is_enemy", "perceived",
        "arch_melee", "arch_ranged", "arch_blaster", "arch_controller", "arch_healer_support",
        "hp_frac", "temp_hp_frac", "hp_max",                      // hp_max / 100
        "ac", "speed_walk", "speed_fly", "size",                  // AC / 30, speeds ft / 60, size / 4
        "melee_reach", "ranged_range", "spell_range", "attacks",  // reach ft / 30, ranges ft / 120, / 6
        "prone", "blinded", "charmed", "frightened", "grappled", "restrained", "incapacitated",
        "paralyzed", "stunned", "poisoned", "unconscious", "invisible", "hidden", "dodging", "down",
        "concentrating",
        "castable_cantrips", "castable_t1", "castable_t2", "castable_t3", "castable_t4",   // / 5
        "slots_t1", "slots_t2", "slots_t3", "slots_t4",           // slots left, levels 1-2/3-4/5-6/7-9, / 6
        "reaction_available", "recharge_ready", "is_caster",
        "dx", "dy", "distance",                                    // relative to the actor, cells / 20
        "los", "exposure", "threatens_actor", "actor_threatens",
        "raging", "form_active", "buff_active", "marked"};                // Step 5b buff bits
    return f;
}

const std::vector<std::string>& CombatEngine::mapObservationFields()
{
    static const std::vector<std::string> f = {
        "wall_frac_r2", "wall_frac_r5",   // blocked or off-map cells within 2 / 5 cells of the actor
        "narrow_frac_r3",                 // open cells within 3 with at most 2 open orthogonal neighbours
        "reach_frac",                     // cells the actor can reach on a full move / the move's square
        "enemies_within_6", "allies_within_6", "enemies_total", "allies_total"};   // counts / 8
    return f;
}

NpcEntityObservation CombatEngine::getEntityObservation(const BattleMap& bm, int agent_idx) const
{
    NpcEntityObservation obs;
    const auto agents = bm.placedAgents();
    const int  n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return obs;
    obs.actor_idx = agent_idx;
    const auto at   = [&](int j) -> const PlacedAgent& { return agents[static_cast<std::size_t>(j)]; };
    const auto size = [&](int j) { return at(j).agent ? at(j).agent->getSize() : 1; };
    const auto los  = [&](int a, int b) {
        return bm.hasLineOfSight(at(a).origin, size(a), at(b).origin, size(b));
    };
    const auto inPlay = [&](int j) {
        return !at(j).removed_from_play && !at(j).on_deck && !getAgentConditions(bm, j).dead;
    };
    const auto friendly = [&](int a, int b) { return a == b || areAllies(bm, a, b); };

    // Per-creature reach summary, shared by the token and the threat tests.
    struct Reach { int melee_ft = 0; int ranged_ft = 0; int spell_ft = 0; };
    std::vector<Reach> reach(static_cast<std::size_t>(n));
    std::vector<std::vector<int>> castable(static_cast<std::size_t>(n));
    for (int j = 0; j < n; ++j) {
        if (!inPlay(j)) continue;
        Reach& r = reach[static_cast<std::size_t>(j)];
        for (const Weapon& w : bm.getAgentWeapons(j)) {
            if (w.is_shield || w.name.empty()) continue;
            if (w.type == WeaponType::Melee) r.melee_ft  = std::max(r.melee_ft, w.reach_ft);
            else                             r.ranged_ft = std::max(r.ranged_ft, w.normal_range_ft);
        }
        castable[static_cast<std::size_t>(j)] = availableCastableSpells(bm, j);
        for (int si : castable[static_cast<std::size_t>(j)])
            r.spell_ft = std::max(r.spell_ft,
                                  effectiveSpellRange(bm, j, at(j).spells[static_cast<std::size_t>(si)]));
    }
    // Can `a` bring an attack to bear on `b` on its next turn: melee reach plus a full move, or a ranged
    // weapon / castable spell whose range covers the distance with line of sight.
    const auto threatens = [&](int a, int b) -> bool {
        const auto c = bm.getAgentConditions(a);
        if (c.incapacitated || c.paralyzed || c.stunned || c.unconscious || bm.getAgentStats(a).hp_cur <= 0)
            return false;
        const Reach& r = reach[static_cast<std::size_t>(a)];
        const Agent::Stats s = bm.getAgentStats(a);
        const int d = footprintDistance(at(a).origin, size(a), at(b).origin, size(b));
        if (r.melee_ft > 0 && d <= std::max(1, r.melee_ft / 5) + std::max(s.speed_walk, s.speed_fly) / 5)
            return true;
        const int rangedCells = std::max(r.ranged_ft, r.spell_ft) / 5;
        return rangedCells > 0 && d <= rangedCells && los(a, b);
    };

    const Cell myOrigin = at(agent_idx).origin;
    const auto token = [&](int j) {
        std::vector<float> t;
        t.reserve(entityObservationFields().size());
        const auto f  = [&](double v) { t.push_back(static_cast<float>(v)); };
        const auto fb = [&](bool v) { t.push_back(v ? 1.0f : 0.0f); };
        const Agent::Stats s = bm.getAgentStats(j);
        const auto c = bm.getAgentConditions(j);
        const bool ally = friendly(agent_idx, j);
        const bool perceived = ally || (!c.hidden && !c.invisible &&
                                        !darknessConceals(bm, agent_idx, myOrigin, j));
        fb(j == agent_idx); fb(ally); fb(!ally); fb(perceived);
        const NpcArchetype arch = npcClassifyArchetype(bm, j);
        for (int k = 0; k < kNpcArchetypeCount; ++k) fb(static_cast<int>(arch) == k);
        const double hpMax = std::max(1, s.hp_max);
        f(std::clamp(s.hp_cur / hpMax, 0.0, 1.0)); f(s.temp_hp / hpMax); f(s.hp_max / 100.0);
        f(calculateAC(bm, j) / 30.0); f(s.speed_walk / 60.0); f(s.speed_fly / 60.0); f(size(j) / 4.0);
        const Reach& r = reach[static_cast<std::size_t>(j)];
        int attacks = 0;
        for (const auto& seg : s.multiattack) attacks += std::max(0, seg.second);
        f(r.melee_ft / 30.0); f(r.ranged_ft / 120.0); f(r.spell_ft / 120.0);
        f(std::max(attacks, std::max(1, s.num_attacks)) / 6.0);
        fb(c.prone); fb(c.blinded); fb(c.charmed); fb(c.frightened); fb(c.grappled); fb(c.restrained);
        fb(c.incapacitated); fb(c.paralyzed); fb(c.stunned); fb(c.poisoned); fb(c.unconscious);
        fb(c.invisible); fb(c.hidden); fb(c.dodging); fb(s.hp_cur <= 0);
        fb(c.concentrating);
        std::array<int, 5> byTier{};   // cantrips, then levels 1-2 / 3-4 / 5-6 / 7-9
        for (int si : castable[static_cast<std::size_t>(j)]) {
            const int lvl = at(j).spells[static_cast<std::size_t>(si)].level;
            byTier[static_cast<std::size_t>(lvl <= 0 ? 0 : std::min(4, (lvl + 1) / 2))] += 1;
        }
        for (int k = 0; k < 5; ++k) f(byTier[static_cast<std::size_t>(k)] / 5.0);
        std::array<int, 4> slots{};
        for (int lvl = 1; lvl <= 9; ++lvl)
            slots[static_cast<std::size_t>(std::min(3, (lvl - 1) / 2))] +=
                s.spell_slots_remaining[static_cast<std::size_t>(lvl - 1)];
        for (int k = 0; k < 4; ++k) f(slots[static_cast<std::size_t>(k)] / 6.0);
        fb(!c.reaction_used && !c.reactions_denied);
        fb(npcHasAvailableRechargeAoe(bm, j));
        fb(npcIsCaster(bm, j));
        const Cell o = at(j).origin;
        f((o.col - myOrigin.col) / 20.0); f((o.row - myOrigin.row) / 20.0);
        f(footprintDistance(myOrigin, size(agent_idx), o, size(j)) / 20.0);
        fb(j == agent_idx || los(agent_idx, j));
        // Exposure: the share of j's standing enemies that can see it (1 = in the open, 0 = in full cover).
        int foes = 0, seeing = 0;
        for (int k = 0; k < n; ++k) {
            if (k == j || !inPlay(k) || friendly(j, k)) continue;
            const auto kc = bm.getAgentConditions(k);
            if (kc.incapacitated || kc.unconscious || bm.getAgentStats(k).hp_cur <= 0) continue;
            ++foes;
            if (los(k, j)) ++seeing;
        }
        f(foes > 0 ? static_cast<double>(seeing) / foes : 0.0);
        fb(j != agent_idx && !ally && threatens(j, agent_idx));
        fb(j != agent_idx && !ally && threatens(agent_idx, j));
        // Step 5b buff bits: raging; a class form / transformation running; a weapon, aura or feature buff
        // running; and a mark (Hunter's Mark, Hex, Vow of Enmity) on j from the actor's side.
        fb(c.raging);
        fb(s.starry_form_active || s.wrath_of_sea_active || s.inCelestialRevelation() || c.rage_of_gods_active ||
           s.avenging_angel_turns > 0 || s.elder_champion_turns > 0 || s.living_legend_turns > 0 ||
           s.trance_of_order_turns > 0 || s.innate_sorcery_turns > 0);
        fb(s.shillelagh_turns > 0 || s.sacred_weapon_turns > 0 || s.corona_of_light_turns > 0 ||
           c.elemental_attunement_active ||
           (c.concentrating && (c.concentrating_on == "Crusader's Mantle" || c.concentrating_on == "Holy Aura" ||
                                c.concentrating_on == "Globe of Invulnerability")));
        bool marked = false;
        for (int k = 0; k < n && !marked; ++k) {
            if (!inPlay(k) || !friendly(agent_idx, k)) continue;
            const Agent::Stats ks = bm.getAgentStats(k);
            marked = ks.hunters_mark_target == j || (ks.vow_of_enmity_turns > 0 && ks.vow_of_enmity_target == j);
        }
        fb(marked);
        return t;
    };

    obs.agent_indices.push_back(agent_idx);
    for (int j = 0; j < n; ++j)
        if (j != agent_idx && inPlay(j)) obs.agent_indices.push_back(j);
    for (int j : obs.agent_indices) obs.creature_tokens.push_back(token(j));

    // The map token: local wall density, corridors and room to move around the actor.
    const int  ms   = size(agent_idx);
    const auto open = [&](int col, int row) {
        if (col < 0 || row < 0 || col >= bm.gridCols() || row >= bm.gridRows()) return false;
        return !bm.isBlocked(Cell{col, row}, 1, MovementType::Walk);
    };
    const auto wallFrac = [&](int r) {
        int total = 0, walls = 0;
        for (int dr = -r; dr <= r; ++dr)
            for (int dc = -r; dc <= r; ++dc) {
                ++total;
                if (!open(myOrigin.col + dc, myOrigin.row + dr)) ++walls;
            }
        return static_cast<double>(walls) / total;
    };
    int openCells = 0, narrow = 0;
    for (int dr = -3; dr <= 3; ++dr)
        for (int dc = -3; dc <= 3; ++dc) {
            const int col = myOrigin.col + dc, row = myOrigin.row + dr;
            if (!open(col, row)) continue;
            ++openCells;
            const int nb = open(col + 1, row) + open(col - 1, row) + open(col, row + 1) + open(col, row - 1);
            if (nb <= 2) ++narrow;
        }
    const Agent::Stats me = bm.getAgentStats(agent_idx);
    const MovementType mt = npcMovementType(bm, agent_idx);
    const int speed = mt == MovementType::Fly ? me.speed_fly : mt == MovementType::Swim ? me.speed_swim
                                                                                       : me.speed_walk;
    const double square = std::pow(2.0 * (speed / 5) + 1.0, 2.0);
    const double reachable = speed > 0
        ? static_cast<double>(bm.reachableCells(myOrigin, ms, speed, mt, agent_idx).size()) : 1.0;
    int enemiesNear = 0, alliesNear = 0, enemies = 0, allies = 0;
    for (int j = 0; j < n; ++j) {
        if (j == agent_idx || !inPlay(j) || bm.getAgentStats(j).hp_cur <= 0) continue;
        const bool near = footprintDistance(myOrigin, ms, at(j).origin, size(j)) <= 6;
        if (friendly(agent_idx, j)) { ++allies;  alliesNear  += near; }
        else                        { ++enemies; enemiesNear += near; }
    }
    obs.map_token = {static_cast<float>(wallFrac(2)), static_cast<float>(wallFrac(5)),
                     static_cast<float>(openCells > 0 ? static_cast<double>(narrow) / openCells : 0.0),
                     static_cast<float>(std::min(1.0, reachable / square)),
                     static_cast<float>(enemiesNear / 8.0), static_cast<float>(alliesNear / 8.0),
                     static_cast<float>(enemies / 8.0), static_cast<float>(allies / 8.0)};
    return obs;
}

} // namespace rpg
