// ─────────────────────────────────────────────────────────────────────────────
//  bind_combat_forecast.cpp  –  pybind11 bindings for the Layer 1 forecast (combat_forecast.cpp)
// ─────────────────────────────────────────────────────────────────────────────
//
//  WIN_PROB_PLAN.md W2b (L7). Each forecast returns a dict: the probabilities, and the damage
//  PMFs as lists (pmf[v] = P(damage == v), after resistances, before temp HP).
//
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "battle_map.hpp"
#include "combat.hpp"
#include "bindings_internal.hpp"

#include <algorithm>
#include <climits>

namespace py = pybind11;
using namespace rpg;

namespace {

py::dict attackDict(const AttackForecast& f)
{
    py::dict d;
    d["valid"]      = f.valid;
    d["p_proceed"]  = f.p_proceed;
    d["p_hit"]      = f.p_hit;
    d["p_crit"]     = f.p_crit;
    d["advantage"]    = f.advantage;
    d["disadvantage"] = f.disadvantage;
    d["hit_pmf"]    = f.hit_pmf;
    d["crit_pmf"]   = f.crit_pmf;
    d["miss_pmf"]   = f.miss_pmf;
    d["p_fumble"]    = f.p_fumble;
    d["miss_margin"] = f.miss_margin;
    d["landed_pmf"]  = f.landed_pmf;
    d["unmodelled"] = f.unmodelled;
    return d;
}

py::dict turnDict(const TurnForecast& f)
{
    py::dict d;
    d["valid"]    = f.valid;
    d["kind"]     = f.kind;
    d["strategy"] = f.strategy;
    py::dict cr;
    for (const TurnCreatureForecast& c : f.creatures) {
        py::dict x;
        x["damage"] = c.damage;
        x["hp"]     = c.hp;
        x["p_drop"] = c.p_drop;
        x["p_concentration_break"] = c.p_concentration_break;
        py::dict cd;
        for (const auto& [name, p] : c.conditions) cd[py::str(name)] = p;
        x["conditions"] = cd;
        cr[py::int_(c.idx)] = x;
    }
    d["creatures"] = cr;
    py::dict res;
    for (const auto& [name, p] : f.resources) res[py::str(name)] = p;
    d["resources"] = res;
    py::list br;
    for (const TurnBranch& b : f.branches) {
        py::dict x;
        x["p"] = b.p;
        x["events"] = b.events;
        py::dict hp;
        for (const auto& [i, pmf] : b.hp) hp[py::int_(i)] = pmf;
        x["hp"] = hp;
        br.append(x);
    }
    d["branches"] = br;
    d["expected_swings"] = f.expected_swings;
    d["unmodelled"] = f.unmodelled;
    return d;
}

// ── The specs as dicts (W2d, L9: tools/forecast_probe.py prints the pieces) ──

const char* magicName(int t)
{
    static const char* n[] = {"Acid", "Cold", "Fire", "Force", "Lightning", "Necrotic", "Poison",
                              "Psychic", "Radiant", "Thunder"};
    return (t >= 0 && t < NumMagicDamage_t) ? n[t] : "?";
}

const char* physicalName(int t)
{
    static const char* n[] = {"Bludgeoning", "Piercing", "Slashing"};
    return (t >= 0 && t < NumPhysicalDamage_t) ? n[t] : "?";
}

const char* saveName(SaveAbility_t a)
{
    static const char* n[] = {"STR", "DEX", "CON", "INT", "WIS", "CHA", "spellcasting"};
    const int i = static_cast<int>(a);
    return (i >= 0 && i < NumSaveAbility_t) ? n[i] : "?";
}

py::list sourcesList(const std::vector<AdvSource>& v)
{
    py::list out;
    for (const auto& s : v) {
        py::dict d;
        d["sign"] = s.sign;
        d["rec"]  = s.rec ? std::string(s.rec) : std::string();
        d["log"]  = s.log;
        out.append(d);
    }
    return out;
}

py::list bonusDiceList(const std::vector<BonusDie>& v)
{
    py::list out;
    for (const auto& b : v) {
        py::dict d;
        d["sign"] = b.sign;
        d["sides"] = b.sides;
        d["rec"] = std::string(b.rec ? b.rec : "");
        d["tag"] = std::string(b.tag ? b.tag : "");
        d["target_side"] = b.target_side;
        out.append(d);
    }
    return out;
}

py::dict d20Dict(const D20Spec& s)
{
    py::dict d;
    d["advantage"] = s.advantage;
    d["disadvantage"] = s.disadvantage;
    d["held"] = s.held;
    d["armed_portent"] = s.armed_portent;
    d["pending_portent"] = s.pending_portent;
    d["roll_bonus"] = s.roll_bonus;
    d["luck"] = s.luck;
    d["trance"] = s.trance;
    return d;
}

py::dict damageDict(const DamageSpec& s)
{
    py::list groups;
    for (const auto& g : s.groups) {
        py::dict d;
        d["num_dice"] = g.num_dice;
        d["die_size"] = g.die_size;
        d["gwf"] = g.gwf;
        d["reroll_ones"] = g.reroll_ones;
        d["type"] = std::string(g.magic ? magicName(g.type) : physicalName(g.type));
        d["mult"] = g.mult;
        d["primary"] = g.primary;
        groups.append(d);
    }
    py::dict d;
    d["critical"] = s.critical;
    d["groups"] = groups;
    d["ability_mod"] = s.ability_mod;
    d["weapon_flat"] = s.weapon_flat;
    d["damage_mod"] = s.damage_mod;
    d["mod_mult"] = s.mod_mult;
    d["size_die"] = s.size_die;
    d["enfeebled"] = s.enfeebled;
    return d;
}

py::dict ridersDict(const OnHitRiderSpec& r)
{
    py::list dice;
    for (const auto& x : r.dice) {
        py::dict d;
        d["label"] = std::string(x.label ? x.label : "");
        d["num_dice"] = x.num_dice;
        d["crit_dice"] = x.crit_dice;
        d["die_size"] = x.die_size;
        d["flat"] = x.flat;
        d["scaled"] = x.scaled;
        d["mult"] = x.mult;
        dice.append(d);
    }
    py::dict d;
    d["rage"] = r.rage;
    d["inspiration"] = r.inspiration;
    d["savage"] = r.savage;
    d["gwm"] = r.gwm;
    d["dueling"] = r.dueling;
    d["thrown_style"] = r.thrown_style;
    d["ham"] = r.ham;
    d["dice"] = dice;
    d["graze"] = r.graze;
    d["unmodelled"] = r.unmodelled;
    return d;
}

py::dict riderDiceDict(const RiderDice& x)
{
    py::dict d;
    d["label"] = std::string(x.label ? x.label : "");
    d["num_dice"] = x.num_dice;
    d["crit_dice"] = x.crit_dice;
    d["die_size"] = x.die_size;
    d["flat"] = x.flat;
    d["scaled"] = x.scaled;
    d["mult"] = x.mult;
    d["floor0"] = x.floor0;
    d["pmf"] = forecast::pmfRiderDice(x, false);
    d["crit_pmf"] = forecast::pmfRiderDice(x, true);
    return d;
}

py::dict offersDict(const AttackOfferSpec& o)
{
    py::dict d;
    d["brutal_strike"] = o.brutal_strike;
    d["sneak_attack"] = o.sneak_attack;
    d["sneak_ally"] = o.sneak_ally;
    d["stunning_strike"] = o.stunning_strike;
    d["open_hand_rider"] = o.open_hand_rider;
    d["quivering_palm"] = o.quivering_palm;
    d["hand_of_harm"] = o.hand_of_harm;
    d["elemental_attunement_move"] = o.elemental_attunement_move;
    d["maneuver"] = o.maneuver;
    d["psionic_strike"] = o.psionic_strike;
    d["divine_smite"] = o.divine_smite;
    d["eldritch_smite"] = o.eldritch_smite;
    d["hurl_through_hell"] = o.hurl_through_hell;
    d["dreadful_strike"] = o.dreadful_strike;
    d["lifedrinker"] = o.lifedrinker;
    d["precision"] = o.precision;
    d["horde_breaker"] = o.horde_breaker;
    return d;
}

py::dict spellDamageDict(const SpellDamageSpec& s)
{
    py::list groups;
    for (const auto& g : s.groups) {
        py::dict d;
        d["type"] = std::string(g.magic ? magicName(g.type) : physicalName(g.type));
        d["num_dice"] = g.num_dice;
        d["die_size"] = g.die_size;
        d["bonus"] = g.bonus;
        d["adept"] = g.adept;
        d["burst"] = g.burst;
        d["affinity_bonus"] = g.affinity ? g.affinity_bonus : 0;
        d["evocation_bonus"] = g.evocation ? g.evocation_bonus : 0;
        d["mult"] = g.mult;
        groups.append(d);
    }
    py::dict d;
    d["harm"] = s.harm;
    d["groups"] = groups;
    d["burst_cap"] = s.burst_cap;
    d["flat_unscaled"] = s.flat_unscaled;
    d["halve_total"] = s.halve_total;
    d["toll_wounded"] = s.toll_wounded;
    d["halve_on_save"] = s.halve_on_save;
    d["zero_on_save"] = s.zero_on_save;
    d["dex_save"] = s.dex_save;
    d["evasion"] = s.evasion;
    d["interpose"] = s.interpose;
    return d;
}

// A weapon attack's specs, built as forecastAttack builds them (same arguments, same order).
py::dict attackSpecDict(const CombatEngine& e, const BattleMap& bm, const Attack& a)
{
    py::dict out;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    out["valid"] = false;
    if (a.attacker_idx < 0 || a.attacker_idx >= n || a.target_idx < 0 || a.target_idx >= n ||
        a.attacker_idx == a.target_idx)
        return out;
    const AttackAdvSpec adv = e.buildAttackAdvSpec(bm, a, true, false);
    py::dict ad;
    ad["events"] = sourcesList(adv.events);
    ad["adv"] = adv.adv;
    ad["dis"] = adv.dis;
    ad["pre_blocked"] = adv.pre_blocked;
    ad["blocked"] = adv.blocked;
    ad["sanctuary_dc"] = adv.sanctuary_dc;
    ad["auto_hit"] = adv.auto_hit;
    ad["is_ranged"] = adv.is_ranged;
    ad["weapon"] = adv.w.name;
    ad["target_incapacitated"] = adv.tgt_incapacitated_at_attack;
    out["adv"] = ad;
    if (adv.pre_blocked || adv.blocked) return out;
    out["valid"] = true;
    const Agent::Stats& as = agents[static_cast<std::size_t>(a.attacker_idx)].agent->getStats();
    const Agent::Stats& ts = agents[static_cast<std::size_t>(a.target_idx)].agent->getStats();
    const ToHitSpec th = e.buildToHitSpec(adv.w, as, e.calculateAC(bm, a.target_idx), adv.adv, adv.dis,
                                          agents[static_cast<std::size_t>(a.attacker_idx)]
                                              .agent->getConditions().exhaustion_level,
                                          ts.blade_warded);
    py::dict hd;
    hd["d20"] = d20Dict(th.d20);
    hd["attack_mod"] = th.attack_mod;
    hd["exhaustion_pen"] = th.exhaustion_pen;
    hd["strengthen"] = std::max(0, as.vampiric_strengthen_bonus);
    hd["bonus_dice"] = bonusDiceList(th.bonus_dice);
    hd["crit_threshold"] = th.crit_threshold;
    hd["target_ac"] = th.target_ac;
    out["to_hit"] = hd;
    out["damage"] = damageDict(e.buildDamageSpec(adv.w, as, ts, false, a.no_ability_damage, &bm, a.target_idx));
    out["damage_crit"] = damageDict(e.buildDamageSpec(adv.w, as, ts, true, a.no_ability_damage, &bm, a.target_idx));
    out["riders"] = ridersDict(e.buildOnHitRiderSpec(bm, a, adv.w));
    out["offers"] = offersDict(e.buildAttackOfferSpec(bm, a, adv.w, adv.brutal_strike));
    return out;
}

// A spell's specs against one target, built as forecastSpellAttack / forecastSave build them.
py::dict spellSpecDict(const CombatEngine& e, const BattleMap& bm, int caster_idx, int target_idx,
                       int spell_idx, int slot_level)
{
    py::dict out;
    out["valid"] = false;
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster_idx < 0 || caster_idx >= n || target_idx < 0 || target_idx >= n) return out;
    const auto& spells = bm.getAgentSpells(caster_idx);
    if (spell_idx < 0 || spell_idx >= static_cast<int>(spells.size())) return out;
    const Spell& base = spells[static_cast<std::size_t>(spell_idx)];
    SpellAction act;
    act.caster_idx = caster_idx;
    act.spell_idx  = spell_idx;
    act.slot_level = slot_level;
    act.target_indices = {target_idx};
    const Spell sp = e.resolvedCastSpell(bm, caster_idx, spell_idx, slot_level);
    const Agent::Stats cs = bm.getAgentStats(caster_idx);
    const Agent::Stats ts = bm.getAgentStats(target_idx);
    const bool aff = CombatEngine::freshAffinityAvailable(cs), evo = CombatEngine::freshEvocationAvailable(cs, sp);
    out["spell"] = sp.name;
    out["level"] = sp.level;
    if (base.attack_type == Spell::AttackRoll) {
        const SpellAttackSpec s = e.buildSpellAttackSpec(bm, act, target_idx, MetamagicNone);
        out["kind"] = "attack";
        out["valid"] = s.valid;
        out["sources"] = sourcesList(s.sources);
        out["d20"] = d20Dict(s.d20);
        out["attack_mod"] = s.attack_mod;
        out["bonus_dice"] = bonusDiceList(s.bonus_dice);
        out["crit_threshold"] = s.crit_threshold;
        out["target_ac"] = s.target_ac;
        out["seeking"] = s.seeking;
        out["damage"] = spellDamageDict(e.buildSpellDamageSpec(bm, sp, cs, &ts, target_idx,
                                                               SpellDamageMode::AttackHit, false, aff, evo));
        out["damage_crit"] = spellDamageDict(e.buildSpellDamageSpec(bm, sp, cs, &ts, target_idx,
                                                                    SpellDamageMode::AttackHit, true, aff, evo));
    } else if (base.attack_type == Spell::Save) {
        const SpellSaveSpec s = e.buildSpellSaveSpec(bm, act, target_idx, MetamagicNone);
        out["kind"] = "save";
        out["valid"] = s.valid;
        out["ability"] = std::string(saveName(s.ability));
        out["dc"] = s.dc;
        out["sources"] = sourcesList(s.sources);
        out["auto_fail"] = s.auto_fail;
        out["auto_success"] = s.auto_success;
        out["d20"] = d20Dict(s.d20);
        py::dict m;
        m["ability"] = s.mod.ability;
        m["proficiency"] = s.mod.proficiency;
        m["aura"] = s.mod.aura;
        m["items"] = s.mod.items;
        m["blessed"] = s.mod.blessed;
        m["baned"] = s.mod.baned;
        out["mod"] = m;
        out["min_total"] = s.min_total == INT_MIN ? py::object(py::none()) : py::object(py::int_(s.min_total));
        out["damage"] = spellDamageDict(e.buildSpellDamageSpec(bm, sp, cs, &ts, target_idx,
                                                               SpellDamageMode::Save, false, aff, evo));
    } else {
        out["kind"] = "other";
    }
    return out;
}

}  // namespace

void bindCombatForecast(py::class_<CombatEngine>& engine)
{
    engine
        .def("forecast_attack",
             [](const CombatEngine& e, const BattleMap& bm, int attacker_idx, int target_idx, int weapon_idx,
                bool thrown, const std::string& attack_slot, bool no_ability_damage, bool unarmed_strike,
                bool pole_strike) {
                 Attack a;
                 a.attacker_idx = attacker_idx;
                 a.target_idx   = target_idx;
                 a.weapon_idx   = weapon_idx;
                 a.thrown       = thrown;
                 a.attack_slot  = attack_slot;
                 a.no_ability_damage = no_ability_damage;
                 a.unarmed_strike = unarmed_strike;
                 a.pole_strike  = pole_strike;
                 return attackDict(e.forecastAttack(bm, a));
             },
             py::arg("battle_map"), py::arg("attacker_idx"), py::arg("target_idx"), py::arg("weapon_idx"),
             py::arg("thrown") = false, py::arg("attack_slot") = "", py::arg("no_ability_damage") = false,
             py::arg("unarmed_strike") = false, py::arg("pole_strike") = false,
             "Layer 1 forecast of one weapon attack (WIN_PROB_PLAN L2/L4): p_proceed (a Sanctuary save),\n"
             "p_hit (crit included), p_crit, and the exact damage PMFs on a hit, a crit and a miss\n"
             "(Graze), with the automatic on-hit riders. 'unmodelled' names automatic riders present that\n"
             "the forecast leaves out. Reads the same specs the roller rolls; nothing mutates.")
        .def("forecast_turn",
             [](const CombatEngine& e, const BattleMap& bm, int agent_idx,
                std::optional<NpcAutomationStrategy> strategy, int forced_target) {
                 if (agent_idx < 0 || agent_idx >= static_cast<int>(bm.placedAgents().size()))
                     throw py::index_error("forecast_turn: agent index out of range");
                 return turnDict(e.forecastTurn(bm, agent_idx, strategy, forced_target));
             },
             py::arg("battle_map"), py::arg("agent_idx"), py::arg("strategy") = py::none(),
             py::arg("forced_target") = -1,
             "Layer 2 forecast of one creature's turn (WIN_PROB_PLAN W3b2, T5-T7): an exact DP over\n"
             "runWeaponTurn's swings on copies of the board, the choice riders by the engine's own rules;\n"
             "a spell or area turn (W3b3c, U8-U10) is the one cast, an area's damage one shared roll.\n"
             "Reads the board as it stands (turn-start features and buffs done, movement seeded). Returns\n"
             "kind ('weapon', 'spell', 'spell_no_cast', 'no_target', 'no_reach', 'conceal_cast',\n"
             "'not_weapon_turn', 'cannot_act'),\n"
             "strategy, creatures {idx: {damage, hp, p_drop, p_concentration_break, conditions}}, resources {name:\n"
             "P(spent)}, branches [{p, events, hp {idx: pmf}}] most likely first, expected_swings, and\n"
             "unmodelled (the steps and riders present that the forecast leaves out). Nothing mutates.")
        .def("forecast_spell_attack",
             [](const CombatEngine& e, const BattleMap& bm, int caster_idx, int target_idx, int spell_idx,
                int slot_level) {
                 return attackDict(e.forecastSpellAttack(bm, caster_idx, target_idx, spell_idx, slot_level));
             },
             py::arg("battle_map"), py::arg("caster_idx"), py::arg("target_idx"), py::arg("spell_idx"),
             py::arg("slot_level") = 0,
             "Layer 1 forecast of a spell attack roll against one target: p_hit, p_crit, the damage PMFs\n"
             "on a hit and a crit, and on a miss (Potent Cantrip; else [1.0]). No Metamagic.")
        .def("forecast_save",
             [](const CombatEngine& e, const BattleMap& bm, int caster_idx, int target_idx, int spell_idx,
                int slot_level) {
                 const SaveForecast f = e.forecastSave(bm, caster_idx, target_idx, spell_idx, slot_level);
                 py::dict d;
                 d["valid"]          = f.valid;
                 d["p_auto_fail"]    = f.p_auto_fail;
                 d["p_auto_success"] = f.p_auto_success;
                 d["p_fail"]         = f.p_fail;
                 d["fail_pmf"]       = f.fail_pmf;
                 d["success_pmf"]    = f.success_pmf;
                 return d;
             },
             py::arg("battle_map"), py::arg("caster_idx"), py::arg("target_idx"), py::arg("spell_idx"),
             py::arg("slot_level") = 0,
             "Layer 1 forecast of one target's save against a save spell: p_auto_fail, p_auto_success,\n"
             "p_fail (auto-fail included; Legendary Resistance not spent, L5), and the damage PMFs on a\n"
             "failed and a made save (half / none / Evasion / Interpose Shield applied).")
        .def("forecast_concentration_break",
             &CombatEngine::forecastConcentrationBreak,
             py::arg("battle_map"), py::arg("target_idx"), py::arg("pmf"), py::arg("damager_idx") = -1,
             py::arg("hp_cur") = -1, py::arg("temp_hp") = 0,
             "P(target_idx's concentration ends | a damage PMF): the CON save checkConcentrationOnDamage\n"
             "makes (DC max(10, d/2), War Caster / Eldritch Mind, the damager's Mage Slayer). With\n"
             "hp_cur >= 0 a drop to 0 HP counts as an end too.")
        .def("forecast_attack_spec",
             [](const CombatEngine& e, const BattleMap& bm, int attacker_idx, int target_idx, int weapon_idx,
                bool thrown, const std::string& attack_slot, bool no_ability_damage, bool unarmed_strike,
                bool pole_strike) {
                 Attack a;
                 a.attacker_idx = attacker_idx;
                 a.target_idx   = target_idx;
                 a.weapon_idx   = weapon_idx;
                 a.thrown       = thrown;
                 a.attack_slot  = attack_slot;
                 a.no_ability_damage = no_ability_damage;
                 a.unarmed_strike = unarmed_strike;
                 a.pole_strike  = pole_strike;
                 return attackSpecDict(e, bm, a);
             },
             py::arg("battle_map"), py::arg("attacker_idx"), py::arg("target_idx"), py::arg("weapon_idx"),
             py::arg("thrown") = false, py::arg("attack_slot") = "", py::arg("no_ability_damage") = false,
             py::arg("unarmed_strike") = false, py::arg("pole_strike") = false,
             "The specs forecast_attack reads, as dicts (W2d, L9): 'adv' (determineAdvantage's sources and\n"
             "result), 'to_hit', 'damage' / 'damage_crit' (rollDamage's groups), 'riders', and 'offers'\n"
             "(the choice riders a hit or a miss would offer, W3b1). Pure.")
        .def("forecast_spell_spec",
             [](const CombatEngine& e, const BattleMap& bm, int caster_idx, int target_idx, int spell_idx,
                int slot_level) { return spellSpecDict(e, bm, caster_idx, target_idx, spell_idx, slot_level); },
             py::arg("battle_map"), py::arg("caster_idx"), py::arg("target_idx"), py::arg("spell_idx"),
             py::arg("slot_level") = 0,
             "The specs forecast_spell_attack / forecast_save read for one target, as dicts (W2d, L9):\n"
             "kind 'attack' or 'save', the d20 pieces, and the spell-damage spec. Pure.")
        .def("forecast_fixed_save",
             [](const CombatEngine& e, const BattleMap& bm, int saver_idx, SaveAbility_t ab, int dc,
                const std::string& roller, const std::string& condition) {
                 if (saver_idx < 0 || saver_idx >= static_cast<int>(bm.placedAgents().size()))
                     throw py::index_error("forecast_fixed_save: agent index out of range");
                 FixedSaveRoller r = FixedSaveRoller::Fixed;
                 if      (roller == "plain")    r = FixedSaveRoller::Plain;
                 else if (roller == "menacing") r = FixedSaveRoller::Menacing;
                 else if (roller != "fixed")    throw py::value_error("forecast_fixed_save: roller is fixed, plain or menacing");
                 const FixedSaveSpec sp = e.buildFixedSaveSpec(bm, saver_idx, ab, dc, r, condition);
                 py::dict d;
                 d["p_fail"]    = forecast::pFixedSaveFails(sp);
                 d["legendary"] = sp.legendary;
                 d["auto_fail"] = sp.save.auto_fail;
                 return d;
             },
             py::arg("battle_map"), py::arg("saver_idx"), py::arg("ability"), py::arg("dc"),
             py::arg("roller") = "fixed", py::arg("condition") = "",
             "W3b3a (U1): a fixed-DC save as a rider roller makes it. roller: 'fixed' (rollFixedDcSave:\n"
             "auto-fail, save Advantage, Luck, Legendary Resistance), 'plain' (Trip, Disarming, Goading,\n"
             "Stunning Strike), 'menacing' (plain + Advantage vs Frightened). {p_fail (before any Legendary\n"
             "Resistance), legendary (a failure would spend one), auto_fail}.")
        .def_static("maneuver_save_dc", &CombatEngine::maneuverSaveDc, py::arg("stats"),
                    "A Battle Master's maneuver save DC: 8 + PB + the higher of STR / DEX.")
        .def_static("shield_bash_save_dc", &CombatEngine::shieldBashSaveDc, py::arg("stats"),
                    "Shield Master's Shield Bash DC: 8 + STR + PB.")
        .def("forecast_rider_dice",
             [](const CombatEngine& e, const BattleMap& bm, const std::string& rider, int attacker_idx,
                int target_idx, int slot_level, int damage_type, int cost, bool magic, int first_type) {
                 const int n = static_cast<int>(bm.placedAgents().size());
                 if (attacker_idx < 0 || attacker_idx >= n || target_idx < 0 || target_idx >= n)
                     throw py::index_error("forecast_rider_dice: agent index out of range");
                 RiderDice rd;
                 if      (rider == "sneak_attack")   rd = e.buildSneakAttackDice(bm, attacker_idx, cost);
                 else if (rider == "divine_smite")   rd = e.buildDivineSmiteDice(bm, attacker_idx, target_idx, slot_level);
                 else if (rider == "eldritch_smite") rd = e.buildEldritchSmiteDice(bm, attacker_idx, target_idx, slot_level);
                 else if (rider == "psionic_strike") rd = e.buildPsionicStrikeDice(bm, attacker_idx, target_idx);
                 else if (rider == "hand_of_harm")   rd = e.buildHandOfHarmDice(bm, attacker_idx, target_idx);
                 else if (rider == "lifedrinker")    rd = e.buildLifedrinkerDice(bm, attacker_idx, target_idx, damage_type);
                 else if (rider == "brutal_strike")  rd = e.buildBrutalStrikeDice(bm, attacker_idx);
                 else if (rider == "maneuver")       rd = e.buildManeuverDice(bm, attacker_idx, target_idx, magic, first_type);
                 else throw py::value_error("forecast_rider_dice: unknown rider '" + rider + "'");
                 return riderDiceDict(rd);
             },
             py::arg("battle_map"), py::arg("rider"), py::arg("attacker_idx"), py::arg("target_idx"),
             py::arg("slot_level") = 1, py::arg("damage_type") = static_cast<int>(MagicDamage_t::Necrotic),
             py::arg("cost") = 0, py::arg("magic") = false, py::arg("first_type") = -1,
             "A choice rider's dice spec (W3b1, T13), as its applier rolls it: rider is one of\n"
             "sneak_attack (cost: the Cunning Strike dice), divine_smite / eldritch_smite (slot_level),\n"
             "psionic_strike, hand_of_harm, lifedrinker (damage_type), brutal_strike, maneuver (the\n"
             "attack's first damage type: magic, first_type; -1 none). The dict carries num_dice,\n"
             "crit_dice, die_size, flat, scaled, mult, floor0, and the damage PMFs 'pmf' / 'crit_pmf'.")
        .def_static("forecast_p_drop",
             &forecast::pDrop,
             py::arg("pmf"), py::arg("hp_cur"), py::arg("temp_hp") = 0,
             "P(damage >= hp_cur + temp_hp) under a damage PMF: the HP pool is gone.");
}
