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
    d["unmodelled"] = f.unmodelled;
    return d;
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
        .def_static("forecast_p_drop",
             &forecast::pDrop,
             py::arg("pmf"), py::arg("hp_cur"), py::arg("temp_hp") = 0,
             "P(damage >= hp_cur + temp_hp) under a damage PMF: the HP pool is gone.");
}
