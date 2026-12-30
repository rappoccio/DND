// ─────────────────────────────────────────────────────────────────────────────
//  combat_spells.cpp  –  CombatEngine spellcasting, zones, concentration, slots
// ─────────────────────────────────────────────────────────────────────────────
//
//  Part of the split-out CombatEngine implementation (see combat_internal.hpp).
//  The spellcasting core: cast resolution (attack/save/automatic), Metamagic,
//  persistent zone/effect application & ticking, and concentration management.
//  Font of Magic, Wild Magic and metamagicSpCost live in combat_sorcerer.cpp; Arcane Ward
//  slots in combat_wizard.cpp; Boon of Fate and Vampiric Bite in combat_feats.cpp (R6c).
//  Sections:
//    · Casting             — executeSpell, availableCastableSpells,
//                            getNumTargetsForSpell
//    · Spell effects & zones— applySpellEffect, applyZoneIfNewThisTurn,
//                            recomputeAnchoredEffects, tickEffects, activeEffects,
//                            clearEffects
//    · Concentration       — concentrationSave, checkConcentrationOnDamage,
//                            dropConcentration, clearAllConcentration,
//                            clearSpellConditionEffect
//
#include "combat.hpp"
#include <optional>
#include "battle_map.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <string>
#include <vector>

namespace rpg {

// ─────────────────────────────────────────────────────────────────────────────
//  G5b feats — caster resistance-ignore / treat-1-as-2 (Elemental Adept + Poisoner)
// ─────────────────────────────────────────────────────────────────────────────

// Boon of the Night Spirit — Shadowy Form: while the boon-holder stands in an area of Dim Light or
// Darkness, it has Resistance to all damage except Psychic and Radiant. Evaluated at damage time on
// the DEFENDER's current cell light (the light level, not the obscuration-effect layer), so it turns
// on and off as the creature moves in and out of shadow. Callers gate the Psychic/Radiant exclusion.
bool CombatEngine::shadowyFormActive(const BattleMap& bm, int idx) const noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    if (!bm.getAgentStats(idx).hasFeat("Boon of the Night Spirit")) return false;
    const VisibilityLevel light = bm.getLightLevel(agents[static_cast<std::size_t>(idx)].origin);
    return light == VisibilityLevel::Dim || light == VisibilityLevel::Dark ||
           light == VisibilityLevel::MagicalDark;
}

float CombatEngine::effectiveMagicDamageMult(const Agent::Stats& caster, const Agent::Stats& target,
                                             MagicDamage_t type, bool from_spell,
                                             const BattleMap* bm, int target_idx) const noexcept
{
    float m = target.magic_damage_multipliers[type];
    // Aura of Warding (Oath of the Ancients L7): a creature in the aura gains Resistance to Necrotic,
    // Psychic, and Radiant. Folded in first so the caster-side bypasses below can still lift it.
    if (bm && target_idx >= 0 && (type == Necrotic || type == Psychic || type == Radiant) &&
        m > 0.5f && m != 2.0f && hasAuraOfWarding(*bm, target_idx)) {
        m = 0.5f;
    }
    // Boon of the Night Spirit — Shadowy Form: Resistance to all damage except Psychic and Radiant
    // while in Dim/Dark. Added before the caster-side bypasses so Elemental Adept can still lift it.
    // Vulnerability (2.0) is left intact (resistance+vulnerability cancelling isn't modeled), matching
    // Aura of Warding above.
    if (bm && target_idx >= 0 && type != Psychic && type != Radiant &&
        m > 0.5f && m != 2.0f && shadowyFormActive(*bm, target_idx)) {
        m = 0.5f;
    }
    // Superior Hunter's Defense (Hunter L15): Resistance to a type that already hit this turn.
    if (bm && target_idx >= 0 && m > 0.5f && m != 2.0f &&
        (bm->getAgentConditions(target_idx).shd_resist_magic_mask & (1 << static_cast<int>(type)))) {
        m = 0.5f;
    }
    // Absorb Elements (SP2, D5): Resistance to the absorbed type until the start of its next turn.
    if (bm && target_idx >= 0 && m > 0.5f && m != 2.0f &&
        bm->getAgentConditions(target_idx).absorb_resist_type == static_cast<int>(type)) {
        m = 0.5f;
    }
    if (m > 0.0f && m < 1.0f) {  // Resistance only — leave Immunity (0.0) and Vulnerability untouched
        if (type == Poison && caster.hasFeat("Poisoner")) return 1.0f;            // Potent Poison (any source)
        if (from_spell && caster.hasElementalAdeptType(type)) return 1.0f;        // Elemental Adept (spells)
    }
    return m;
}

float CombatEngine::effectivePhysicalDamageMult(const Agent::Stats& attacker, const Agent::Stats& target,
                                                PhysicalDamage_t type,
                                                const BattleMap* bm, int target_idx) const noexcept
{
    float m = target.physical_damage_multipliers[type];
    // Boon of the Night Spirit — Shadowy Form: Resistance to B/P/S while the target stands in Dim/Dark.
    // Added first so a Boon of Irresistible Offense attacker (Overcome Defenses) can still lift it below.
    // Vulnerability (2.0) is left intact (the resistance+vulnerability cancel isn't modeled).
    if (bm && target_idx >= 0 && m > 0.5f && m != 2.0f && shadowyFormActive(*bm, target_idx))
        m = 0.5f;
    // Superior Hunter's Defense (Hunter L15): Resistance to a type that already hit this turn.
    if (bm && target_idx >= 0 && m > 0.5f && m != 2.0f &&
        (bm->getAgentConditions(target_idx).shd_resist_physical_mask & (1 << static_cast<int>(type))))
        m = 0.5f;
    // Boon of Irresistible Offense — Overcome Defenses: B/P/S damage ignores Resistance (0 < m < 1 → 1.0).
    // Immunity (0.0) and Vulnerability (2.0) stand — the boon lifts Resistance only.
    if (m > 0.0f && m < 1.0f && attacker.hasFeat("Boon of Irresistible Offense"))
        return 1.0f;
    return m;
}

// The encounter record (Step 5d): a cast is its caster's Action, Bonus Action or Reaction by the
// spell's casting time. A Reaction cast outside an open Reaction segment (one the GUI or an NPC fires
// directly) nests under what is open; the next top-level segment closes it.
std::unique_ptr<RecSegmentScope> CombatEngine::recCastSegment(const SpellAction& a, const Spell& sp)
{
    EncounterRecorder& rec = *ctx_.rec_;
    if (!rec.on()) return nullptr;
    std::unique_ptr<RecSegmentScope> opened;
    int id;
    if (sp.casting_time == Spell::Reaction) {
        const RecSegment* cur = rec.segment(rec.currentSegment());
        if (cur && cur->kind == "Reaction" && cur->actor == a.caster_idx) {
            id = cur->segment;
        } else {
            opened = std::make_unique<RecSegmentScope>(rec, "Reaction", a.caster_idx, "Cast");
            id = opened->id();
        }
    } else {
        id = rec.beginSegment(sp.casting_time == Spell::BonusAction ? "Bonus Action" : "Action",
                              a.caster_idx, "Cast");
    }
    if (RecSegment* sg = rec.segment(id)) {
        if (sg->spell.empty()) {
            sg->spell = sp.name;
            sg->slot_level = std::max(a.slot_level, sp.level);
        }
        for (int t : a.target_indices) rec.addSegmentTarget(t);
    }
    return opened;
}

// The damage type's name in the encounter record (Step 5d); combat_attack.cpp's own namer is file-local.
static const char* recMagicName(MagicDamage_t t) noexcept
{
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

int CombatEngine::rollDamageDice(int num_dice, int die_size, std::vector<int>& out_dice,
                                 bool boost1to2, int* empower_budget) noexcept
{
    if (num_dice <= 0 || die_size <= 0) return 0;
    // The encounter record (Step 5d): inside an act (a spell, a feature) with no damage roll open,
    // these dice are that act's damage roll.
    std::optional<RecRollScope> rec_dmg;
    if (ctx_.rec_->inAct()) {
        const RecRoll* cur = ctx_.rec_->currentRoll();
        if (!cur || cur->kind != "damage") rec_dmg.emplace(*ctx_.rec_, "damage", -1, -1);
    }
    std::vector<int> rolled;
    rolled.reserve(static_cast<std::size_t>(num_dice));
    for (int i = 0; i < num_dice; ++i) {
        // Overchannel (Evoker L14): every die lands on its maximum face.
        int d = ctx_.force_max_damage_ ? die_size : roll(die_size);
        if (boost1to2 && d == 1) d = 2;
        rolled.push_back(d);
    }

    // Empowered Spell metamagic: reroll the lowest below-average dice, up to the remaining budget.
    // Rerolling only dice strictly below the die's expected value ((size+1)/2), lowest-first, is the
    // greedy-optimal use of a limited reroll budget — it never lowers expected damage. The new roll
    // is always kept ("you must use the new rolls"), even if it lands lower than the original.
    if (empower_budget && *empower_budget > 0 && num_dice > 0) {
        const double avg = (die_size + 1) / 2.0;
        std::vector<int> idx(rolled.size());
        std::iota(idx.begin(), idx.end(), 0);
        std::sort(idx.begin(), idx.end(),
                  [&](int a, int b){ return rolled[static_cast<std::size_t>(a)] < rolled[static_cast<std::size_t>(b)]; });
        for (int k = 0; k < static_cast<int>(idx.size()) && *empower_budget > 0; ++k) {
            int i = idx[static_cast<std::size_t>(k)];
            if (rolled[static_cast<std::size_t>(i)] >= avg) break;  // ascending order — nothing left below average
            int nd = roll(die_size);
            if (boost1to2 && nd == 1) nd = 2;
            rolled[static_cast<std::size_t>(i)] = nd;
            --*empower_budget;
        }
    }

    int sum = 0;
    for (int d : rolled) { out_dice.push_back(d); sum += d; }
    if (RecRoll* rr = ctx_.rec_->currentRoll(); rr && rr->kind == "damage") { rr->total += sum; rr->totaled = true; }   // Step 5d
    return sum;
}

int CombatEngine::rollSpellTypeDamage(const Agent::Stats& caster, MagicDamage_t type,
                                      int num_dice, int die_size, std::vector<int>& out_dice,
                                      bool from_spell, int* empower_budget) noexcept
{
    const bool boost = from_spell && caster.hasElementalAdeptType(type);  // treat a 1 as a 2
    std::optional<RecRollScope> rec_dmg;   // the encounter record (Step 5d), as in rollDamageDice
    if (ctx_.rec_->inAct()) {
        const RecRoll* cur = ctx_.rec_->currentRoll();
        if (!cur || cur->kind != "damage") rec_dmg.emplace(*ctx_.rec_, "damage", -1, -1);
    }
    const int sum = rollDamageDice(num_dice, die_size, out_dice, boost, empower_budget);
    if (RecRoll* rr = ctx_.rec_->currentRoll(); rr && rr->kind == "damage")
        rr->addDamageType(recMagicName(type), sum, 1.0f);   // before the target's multiplier
    return sum;
}

int CombatEngine::sorcerousBurstBonusDice(const Agent::Stats& caster, MagicDamage_t type,
                                        std::vector<int>& out_dice, std::size_t first) noexcept
{
    int budget = std::max(0, rules::spellcastingAbilityMod(caster));
    int pending = 0;
    for (std::size_t i = first; i < out_dice.size(); ++i)
        if (out_dice[i] == 8) ++pending;
    int sum = 0, added = 0;
    while (pending > 0 && budget > 0) {
        --pending; --budget;
        std::vector<int> extra;
        const int d = rollSpellTypeDamage(caster, type, 1, 8, extra, true, nullptr);
        out_dice.push_back(d);
        sum += d;
        ++added;
        if (d == 8) ++pending;   // an 8 on a bonus d8 adds another, still within the cap
    }
    if (added > 0)
        log_("Sorcerous Burst: {} extra d8 (+{} damage)", added, sum);
    return sum;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Casting
// ─────────────────────────────────────────────────────────────────────────────

// ── Spell damage spec (WIN_PROB_PLAN L11) ──────────────────────────────────────────────────────

int CombatEngine::upcastExtraDice(const Spell& sp, int slot_level) noexcept
{
    // slot_level 0 = NPC / base-level cast → never scales.
    if (slot_level <= sp.level || sp.upcast_dice_bonus <= 0) return 0;
    return sp.upcast_dice_bonus * (slot_level - sp.level);
}

int CombatEngine::cantripExtraDice(const Spell& sp, const Agent::Stats& caster) noexcept
{
    // Opt-in per spell: monster pseudo-spells (breath weapons, auras) are level 0 too and don't scale.
    if (sp.level != 0 || sp.cantrip_dice_per_tier <= 0) return 0;
    return sp.cantrip_dice_per_tier * rules::cantripTier(caster);
}

void CombatEngine::addPrimaryDice(Spell& sp, int extra, bool heal) noexcept
{
    if (extra <= 0) return;
    if (!sp.magic_damage_rolls.empty())
        for (auto& r : sp.magic_damage_rolls) r.num_dice += extra;
    else if (!sp.physical_damage_rolls.empty())
        for (auto& r : sp.physical_damage_rolls) r.num_dice += extra;
    else if (heal && sp.type == Spell::Heal)
        sp.healing_type.num_dice += extra;
}

bool CombatEngine::freshAffinityAvailable(const Agent::Stats& c) noexcept
{
    return c.sorcerer_subclass == SorcererSubclass::DraconicPath &&
           c.classLevel(CharacterClass::Sorcerer) >= 6 &&
           c.draconic_affinity_type >= 0 &&
           !c.draconic_affinity_used_this_turn;
}

bool CombatEngine::freshEvocationAvailable(const Agent::Stats& c, const Spell& sp) noexcept
{
    return c.hasClass(Wizard) && c.wizard_subclass == EvokerPath &&
           c.classLevel(CharacterClass::Wizard) >= 10 && sp.school == Spell::Evocation &&
           abilityMod(c.intel) != 0;
}

bool CombatEngine::potentCantrip(const Agent::Stats& c, const Spell& sp) noexcept
{
    return c.hasClass(Wizard) && c.wizard_subclass == EvokerPath &&
           c.classLevel(CharacterClass::Wizard) >= 3 && sp.level == 0;
}

bool CombatEngine::saveZeroesDamage(const Agent::Stats& c, const Spell& sp) noexcept
{
    // A save cantrip deals no damage on a successful save (bar Potent Cantrip's half).
    // cantrip_dice_per_tier marks a real cantrip: monster level-0 breath weapons and auras leave it
    // at 0 and keep half; so does a level-0 feature paid from a resource (Breath Weapon).
    const bool cantrip = sp.level == 0 && sp.cantrip_dice_per_tier > 0 && sp.type == Spell::Harm &&
                         sp.resource_name.empty() && !potentCantrip(c, sp);
    return cantrip || sp.no_damage_on_save;
}

int CombatEngine::spendAffinity(BattleMap& bm, int caster_idx, const SpellDamageGroup& g, bool& available)
{
    if (!g.affinity || !available) return 0;
    available = false;
    Agent::Stats mc = bm.getAgentStats(caster_idx);
    mc.draconic_affinity_used_this_turn = true;
    bm.setAgentStats(caster_idx, mc);
    log_("Elemental Affinity: +{} {} damage (CHA mod)", g.affinity_bonus, g.type);
    return g.affinity_bonus;
}

SpellDamageSpec CombatEngine::buildSpellDamageSpec(const BattleMap& bm, const Spell& sp,
                                                   const Agent::Stats& caster, const Agent::Stats* target,
                                                   int tgt_idx, SpellDamageMode mode, bool critical,
                                                   bool affinity_avail, bool evocation_avail) const
{
    SpellDamageSpec d;
    d.harm = sp.type == Spell::Harm;
    if (!d.harm) return d;
    const bool hit  = mode == SpellDamageMode::AttackHit;
    const bool save = mode == SpellDamageMode::Save;
    const bool dbl  = hit && critical;
    d.toll_wounded  = save && target && sp.name == "Toll the Dead" && target->hp_cur < target->hp_max;
    d.burst_cap     = std::max(0, rules::spellcastingAbilityMod(caster));
    for (const auto& r : sp.magic_damage_rolls) {
        SpellDamageGroup g;
        g.magic    = true;
        g.type     = static_cast<int>(r.type);
        g.die_size = (d.toll_wounded && r.die_size == 8) ? 12 : r.die_size;
        g.num_dice = dbl ? r.num_dice * 2 : r.num_dice;
        g.bonus    = hit ? 0 : r.bonus;
        g.adept    = caster.hasElementalAdeptType(g.type);
        g.burst    = !save && sp.name == "Sorcerous Burst" && r.die_size == 8;
        // Draconic Elemental Affinity (L6): the first matching-type roll this turn (not a Potent miss).
        if (affinity_avail && mode != SpellDamageMode::AttackMiss && g.type == caster.draconic_affinity_type) {
            g.affinity       = true;
            g.affinity_bonus = abilityMod(caster.cha);
            affinity_avail   = false;
        }
        // Empowered Evocation (L10): +INT to the first magic roll of the cast.
        if (evocation_avail) {
            g.evocation       = true;
            g.evocation_bonus = abilityMod(caster.intel);
            evocation_avail   = false;
        }
        // Elemental Adept / Poisoner lift the caster-relevant Resistance to 1.0.
        g.mult = target ? effectiveMagicDamageMult(caster, *target, r.type, true, &bm, tgt_idx) : 1.0f;
        d.groups.push_back(g);
    }
    for (const auto& r : sp.physical_damage_rolls) {
        SpellDamageGroup g;
        g.magic    = false;
        g.type     = static_cast<int>(r.type);
        g.die_size = r.die_size;
        g.num_dice = dbl ? r.num_dice * 2 : r.num_dice;
        g.bonus    = hit ? 0 : r.bonus;
        g.mult     = target ? target->physical_damage_multipliers[static_cast<std::size_t>(r.type)] : 1.0f;
        d.groups.push_back(g);
    }
    // Agonizing Blast: CHA on each Eldritch Blast beam that hits.
    if (hit && sp.name == "Eldritch Blast" && caster.hasClass(CharacterClass::Warlock) && caster.hasInvocation(0))
        d.flat_unscaled = std::max(0, abilityMod(caster.cha));
    d.halve_total = mode == SpellDamageMode::AttackMiss;
    if (save) {
        d.halve_on_save = !sp.full_damage_on_save;
        d.zero_on_save  = saveZeroesDamage(caster, sp);
        d.dex_save      = sp.save_ability == SaveDex;
        if (d.dex_save && tgt_idx >= 0) {
            const rules::DexHalfFeatures f = rules::dexHalfFeatures(bm, tgt_idx);
            d.evasion   = f.evasion;
            d.interpose = f.interpose && !d.zero_on_save;
        }
    }
    return d;
}

SpellAttackSpec CombatEngine::buildSpellAttackSpec(const BattleMap& bm, const SpellAction& action, int tgt_idx,
                                                   MetamagicOption applied_metamagic) const
{
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(bm.placedAgents().size())) return {};
    const auto& spells = bm.getAgentSpells(action.caster_idx);
    if (action.spell_idx < 0 || action.spell_idx >= static_cast<int>(spells.size())) return {};
    return buildSpellAttackSpec(bm, action, actionSpell(spells, action), tgt_idx, applied_metamagic);
}

SpellAttackSpec CombatEngine::buildSpellAttackSpec(const BattleMap& bm, const SpellAction& action, const Spell& sp,
                                                   int tgt_idx, MetamagicOption applied_metamagic) const
{
    SpellAttackSpec s{};
    const auto& agents = bm.placedAgents();
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(agents.size())) return s;
    if (tgt_idx < 0 || tgt_idx >= static_cast<int>(agents.size())) return s;
    const PlacedAgent& caster_pa     = agents[static_cast<std::size_t>(action.caster_idx)];
    const Agent::Stats& caster_stats = caster_pa.agent->getStats();
    const Agent::Conditions& cc      = caster_pa.agent->getConditions();
    const PlacedAgent& target_pa     = agents[static_cast<std::size_t>(tgt_idx)];
    const Agent::Conditions& tc      = target_pa.agent->getConditions();
    s.valid = true;

    bool adv = false, dis = false;
    auto source = [&](int sign, const char* rec, std::string log) {
        if (sign > 0) adv = true;
        if (sign < 0) dis = true;
        s.sources.push_back(AdvSource{sign, rec, std::move(log)});
    };
    // Advantage/disadvantage from caster conditions
    if (caster_pa.agent->hasAdvantage())    source(+1, "condition", {});
    if (caster_pa.agent->hasDisadvantage()) source(-1, "condition", {});

    // Blinded: caster's attacks have disadvantage
    if (cc.blinded) source(-1, "caster is blinded", "Disadvantage: caster is blinded");

    // Frightened: caster has disadvantage when fear source is in LOS
    if (cc.frightened) {
        for (const auto& ac : conditions_.all()) {
            if (ac.agent_idx == action.caster_idx && ac.condition_name == "Frightened" && ac.caster_idx >= 0) {
                if (bm.hasClearSight(caster_pa.origin, caster_pa.agent->getSize(),
                                      agents[static_cast<std::size_t>(ac.caster_idx)].origin, 1))
                    source(-1, "caster is frightened and fear source is in LOS",
                           "Disadvantage: caster is frightened and fear source is in LOS");
                break;
            }
        }
    }

    // Power Word Pain (T7.1): Disadvantage on every D20 Test bar CON saves.
    if (cc.pained)
        source(-1, "caster is in pain (Power Word Pain)", "Disadvantage: caster is in pain (Power Word Pain)");
    // Grave Domain Path to the Grave: a cursed caster has Disadvantage on attack rolls.
    if (cc.grave_cursed_by >= 0)
        source(-1, "caster is cursed", "Disadvantage: caster is cursed (Path to the Grave)");
    if (cc.howled_by >= 0)   // Lupin Howl (D8)
        source(-1, "caster is Howled", "Disadvantage: caster is Howled");
    // Vicious Mockery: a spell attack roll is an attack roll too — Disadvantage, and it is used up.
    if (cc.mocked) {
        source(-1, "caster was Mocked", "Disadvantage: caster was Mocked (Vicious Mockery)");
        s.consume_mocked = true;
    }
    // Grappled: caster has disadvantage on spell attacks except against the grappler
    if (cc.grappled && tgt_idx != cc.grappler_idx)
        source(-1, "caster is grappled", "Disadvantage: caster is grappled");

    // Engagement disadvantage for ranged spells. Spell Sniper (general feat) — Firing in Melee: a
    // nearby enemy imposes no Disadvantage on the caster's spell attack rolls. A melee spell attack
    // (Steel Wind Strike) is not a ranged attack: no Disadvantage here.
    if (sp.range > 0 && !sp.melee_spell_attack && isThreatened(bm, action.caster_idx)) {
        if (caster_stats.hasFeat("Spell Sniper"))
            source(0, nullptr, "Spell Sniper: no Disadvantage casting a spell in melee");
        else
            source(-1, "threatened", "Disadvantage: threatened (within an enemy's melee reach)");
    }
    if (caster_pa.agent->hasDisadvantage()) source(0, nullptr, "Disadvantage: condition");
    if (caster_pa.agent->hasAdvantage())    source(0, nullptr, "Advantage: condition");

    // Sorcerer Innate Sorcery: advantage on the caster's spell attack rolls while active.
    if (caster_stats.innate_sorcery_turns > 0) source(+1, "Innate Sorcery", "Advantage: Innate Sorcery");
    // Caster is invisible: spell attacks have advantage (Invisibility ends after casting).
    if (cc.invisible) source(+1, "caster is invisible", "Advantage: caster is invisible");
    // Target blinded / stunned: attacker has advantage
    if (tc.blinded) source(+1, "target is blinded", "Advantage: target is blinded");
    if (tc.stunned) source(+1, "target is stunned", "Advantage: target is stunned");
    // Faerie Fire: an Outlined target the caster can see grants Advantage.
    if (tc.outlined && canPerceiveTarget(bm, action.caster_idx, tgt_idx))
        source(+1, "target is outlined", "Advantage: target is outlined (Faerie Fire)");
    // Stunning Strike, saved: the next attack roll against the target has Advantage (spent by it).
    if (tc.stunning_strike_exposed) {
        source(+1, "target shook off a Stunning Strike",
               "Advantage: target shook off a Stunning Strike (next attack against it)");
        s.consume_strike_exposed = true;
    }
    // Holy Aura (SP6): attack rolls against a creature in the aura have Disadvantage.
    if (rules::holyAuraOver(bm, tgt_idx))
        source(-1, "target is inside a Holy Aura", "Disadvantage: target is inside a Holy Aura");

    s.d20              = d20SpecFor(bm, action.caster_idx);
    s.d20.advantage    = adv;
    s.d20.disadvantage = dis;
    s.d20.held         = ctx_.peekPendingAdvantageFor(action.caster_idx);   // Tides of Chaos, Lucky
    s.d20.trance       = caster_stats.applyTranceFloor(1) != 1;     // L12: the spell attack floors too
    s.attack_mod       = rules::spellAttackModFor(caster_pa, sp);   // an item's spell_attack (ENSPELLED D1)
    // Bless / Bane / Synaptic Static / the target's Blade Ward, rolled after the d20.
    if (caster_stats.blessed)         s.bonus_dice.push_back({+1, 4, "Bless", "bless"});
    if (caster_stats.baned)           s.bonus_dice.push_back({-1, 4, "Bane", "bane"});
    if (caster_stats.synaptic_static) s.bonus_dice.push_back({-1, 6, "Synaptic Static", "synaptic static"});
    if (target_pa.agent->getStats().blade_warded)
        s.bonus_dice.push_back({-1, 4, "Blade Ward", "blade ward", true});
    s.crit_threshold = caster_stats.crit_threshold;
    s.target_ac      = calculateAC(bm, tgt_idx);
    s.seeking        = applied_metamagic == MetamagicSeeking;
    return s;
}

// Spell-attack to-hit roller — extracted from executeSpell's AttackRoll branch so a single-target
// attack spell can roll the to-hit ahead of the OnHit Shield window and have executeSpell consume the
// same roll (the spell analog of resolveAttack). Rolls what buildSpellAttackSpec describes: the
// advantage/disadvantage sources, the d20, the bonus dice and the Seeking-Spell reroll.
SpellToHit CombatEngine::rollSpellAttack(BattleMap& bm, const SpellAction& action, int tgt_idx,
                                         MetamagicOption applied_metamagic)
{
    SpellToHit th{};
    const SpellAttackSpec spec = buildSpellAttackSpec(bm, action, tgt_idx, applied_metamagic);
    if (!spec.valid) return th;
    const auto& spells = bm.getAgentSpells(action.caster_idx);
    const Spell& sp = actionSpell(spells, action);

    ctx_.rec_->clearPendingSources();   // the encounter record (Step 5d): this roll's sources start here
    for (const AdvSource& src : spec.sources) {
        if (src.rec) ctx_.rec_->advSource(src.sign, src.rec);
        if (!src.log.empty()) log_("{}", src.log);
    }
    if (spec.consume_mocked) {
        Agent::Conditions mc = bm.getAgentConditions(action.caster_idx);
        mc.mocked = false;
        bm.setAgentConditions(action.caster_idx, mc);
    }
    if (spec.consume_strike_exposed) {
        Agent::Conditions tc = bm.getAgentConditions(tgt_idx);
        tc.stunning_strike_exposed = false;
        bm.setAgentConditions(tgt_idx, tc);
    }
    bool caster_adv = spec.d20.advantage, caster_dis = spec.d20.disadvantage;
    foldHeldAdvantage(bm, action.caster_idx, caster_adv, caster_dis);   // Tides of Chaos, Lucky

    RecRollScope rec_roll(*ctx_.rec_, "attack", action.caster_idx, tgt_idx, sp.name);   // Step 5d
    // A pending Portent die replaces the kept d20, and Bardic Inspiration adds to the total, not the
    // die (no crit from it): both taken before the d20 is rolled, as rollToHit does (L12).
    const int pending_portent = ctx_.pending_portent_die_;
    if (pending_portent >= 0) ctx_.pending_portent_die_ = -1;
    const int roll_bonus = consumePendingRollBonus();
    int d20_val = d20TestFor(bm, action.caster_idx, caster_adv, caster_dis);   // adv+dis cancel; Luck
    if (pending_portent >= 0) {
        ctx_.rec_->replaced(d20_val, pending_portent, "Portent");
        log_("Portent Die: replacing roll {} with {}", d20_val, pending_portent);
        d20_val = pending_portent;
    }
    // Clockwork L14 Trance of Order: a kept d20 of 9 or lower counts as a 10 (L12: spell attacks too).
    auto trance = [&](int d) {
        if (!spec.d20.trance || d >= 10) return d;
        ctx_.rec_->replaced(d, 10, "Trance of Order");
        return 10;
    };
    d20_val = trance(d20_val);
    int mod     = spec.attack_mod;
    rec_roll.modifier("spell attack", mod);
    if (roll_bonus) {
        mod += roll_bonus;
        rec_roll.modifier("Bardic Inspiration", roll_bonus);
        log_("Bardic Inspiration: {:+} to spell attack", roll_bonus);
    }
    // The bonus dice fold into the mod, so the Seeking-reroll total below carries them too.
    for (const BonusDie& b : spec.bonus_dice) {
        const int d = roll(b.sides);
        mod += b.sign * d;
        rec_roll.modifier(b.rec, b.sign * d);
        if (b.target_side)
            log_("{}: {}{} to spell attack against {}", b.rec, b.sign > 0 ? "+" : "-", d, agentName(bm, tgt_idx));
        else
            log_("{}: {}{} to spell attack", b.rec, b.sign > 0 ? "+" : "-", d);
    }
    int total   = d20_val + mod;
    th.d20        = d20_val;
    th.attack_mod = mod;
    th.total_roll = total;
    th.target_ac  = spec.target_ac;
    th.critical   = (d20_val >= spec.crit_threshold);
    th.hit        = th.critical || (d20_val != 1 && total >= th.target_ac);

    // Metamagic — Seeking Spell: reroll a missed spell attack once, keep the new roll.
    if (spec.seeking && !th.hit) {
        int reroll = trance(d20TestFor(bm, action.caster_idx, caster_adv, caster_dis));
        ctx_.rec_->replaced(d20_val, reroll, "Seeking Spell", action.caster_idx);
        log_("Metamagic Seeking: reroll {} (was {})", reroll, d20_val);
        d20_val       = reroll;
        total         = d20_val + mod;
        th.d20        = d20_val;
        th.total_roll = total;
        th.critical   = (d20_val >= spec.crit_threshold);
        th.hit        = th.critical || (d20_val != 1 && total >= th.target_ac);
    }
    if (RecRoll* rr = rec_roll.get()) rr->kept = th.d20;
    rec_roll.d20(th.total_roll, th.target_ac, th.hit ? "hit" : "miss", th.critical, th.d20 == 1);
    return th;
}

SpellSaveSpec CombatEngine::buildSpellSaveSpec(const BattleMap& bm, const SpellAction& action, int tgt_idx,
                                               MetamagicOption applied_metamagic) const
{
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(bm.placedAgents().size())) return {};
    const auto& spells = bm.getAgentSpells(action.caster_idx);
    if (action.spell_idx < 0 || action.spell_idx >= static_cast<int>(spells.size())) return {};
    return buildSpellSaveSpec(bm, action, actionSpell(spells, action), tgt_idx, applied_metamagic);
}

SpellSaveSpec CombatEngine::buildSpellSaveSpec(const BattleMap& bm, const SpellAction& action, const Spell& sp,
                                               int tgt_idx, MetamagicOption applied_metamagic) const
{
    SpellSaveSpec s{};
    const auto& agents = bm.placedAgents();
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(agents.size())) return s;
    if (tgt_idx < 0 || tgt_idx >= static_cast<int>(agents.size())) return s;
    const PlacedAgent& caster_pa     = agents[static_cast<std::size_t>(action.caster_idx)];
    const Agent::Stats& caster_stats = caster_pa.agent->getStats();

    const PlacedAgent& target_pa         = agents[static_cast<std::size_t>(tgt_idx)];
    const Agent::Stats& tgt_stats        = target_pa.agent->getStats();
    const Agent::Conditions& target_cond = target_pa.agent->getConditions();
    const std::string tname = agentName(bm, tgt_idx);

    s.valid   = true;
    s.ability = sp.save_ability;
    s.dc      = rules::spellSaveDcFor(caster_pa, sp);   // an item's spell_dc (ENSPELLED D1)

    bool adv = false, dis = false;
    auto source = [&](int sign, const char* rec, std::string log) {
        if (sign > 0) adv = true;
        if (sign < 0) dis = true;
        s.sources.push_back(AdvSource{sign, rec, std::move(log)});
    };
    if (target_pa.agent->hasAdvantage())    source(+1, "condition", {});
    if (target_pa.agent->hasDisadvantage()) source(-1, "condition", {});

    // Metamagic — Heightened Spell: one target has disadvantage on its save.
    if (applied_metamagic == MetamagicHeightened &&
        !action.target_indices.empty() && tgt_idx == action.target_indices.front())
        source(-1, "Metamagic Heightened",
               std::format("Metamagic Heightened: {} has disadvantage on the save", tname));

    // Vistani Curse of Weakness: Disadvantage on saving throws tied to the cursed ability.
    if (curseSaveDisadvantage(bm, tgt_idx, sp.save_ability))
        source(-1, "Curse of Weakness", std::format("Curse of Weakness: {} has Disadvantage on the save", tname));

    // Eldritch Knight L10 — Eldritch Strike: a creature the EK hit with a weapon has disadvantage on its
    // next save vs a spell the EK casts. One-shot: the roller consumes the tag.
    if (target_cond.eldritch_strike_by == action.caster_idx) {
        source(-1, "Eldritch Strike", std::format("Eldritch Strike: {} has disadvantage on the save", tname));
        s.consume_eldritch_strike = true;
    }

    // Arcane Trickster L9 — Magical Ambush: if the AT is Hidden/Invisible (unseen) when casting a
    // spell that forces a save, the target has Disadvantage on that save.
    if (caster_stats.hasClass(CharacterClass::Rogue) &&
        caster_stats.rogue_subclass == ArcaneTricksterPath && caster_stats.classLevel(CharacterClass::Rogue) >= 9) {
        const Agent::Conditions& cc = caster_pa.agent->getConditions();
        if (cc.hidden || cc.invisible)
            source(-1, "Magical Ambush", std::format("Magical Ambush: {} has Disadvantage on the save", tname));
    }

    // Cleric Light Domain L17 — Corona of Light: enemies within 60 ft of the caster have Disadvantage
    // on saves vs the caster's Fire/Radiant spells while the corona is active.
    if (caster_stats.corona_of_light_turns > 0 && action.caster_idx != tgt_idx &&
        !areAllies(bm, action.caster_idx, tgt_idx)) {
        bool fire_rad = false;
        for (const auto& d : sp.magic_damage_rolls)
            if (d.type == MagicDamage_t::Fire || d.type == MagicDamage_t::Radiant) { fire_rad = true; break; }
        if (fire_rad &&
            footprintDistance(caster_pa.origin, caster_pa.agent->getSize(),
                              target_pa.origin, target_pa.agent->getSize()) * 5 <= 60)
            source(-1, "Corona of Light", std::format("Corona of Light: {} has Disadvantage on the save", tname));
    }

    // Paladin Oath of the Ancients L20 — Elder Champion (Diminish Defiance): enemies inside the
    // paladin's Aura of Protection have Disadvantage on saves vs the paladin's spells and Channel
    // Oath options (both flow through this save path) while Elder Champion is active.
    if (caster_stats.elder_champion_turns > 0 && action.caster_idx != tgt_idx &&
        !areAllies(bm, action.caster_idx, tgt_idx)) {
        const int radius_ft = (caster_stats.classLevel(CharacterClass::Paladin) >= 18) ? 30 : 10;
        if (footprintDistance(caster_pa.origin, caster_pa.agent->getSize(),
                              target_pa.origin, target_pa.agent->getSize()) * 5 <= radius_ft)
            source(-1, "Elder Champion",
                   std::format("Elder Champion (Diminish Defiance): {} has Disadvantage on the save", tname));
    }

    // Mantle of Majesty (Bard College of Glamour, L6): during the bard's unearthly-appearance
    // window, a creature Charmed by THIS bard automatically fails its save vs the Command the bard
    // casts. Scoped to sp.name == "Command" so unrelated Commands / casters are unaffected.
    s.majesty_auto_fail = sp.name == "Command" && caster_stats.mantle_majesty_turns > 0 &&
                          target_cond.charmed_by == action.caster_idx;
    // Paralyzed, Stunned, and Unconscious targets automatically fail STR and DEX saves
    s.auto_fail = s.majesty_auto_fail ||
                  ((target_cond.paralyzed || target_cond.stunned || target_cond.unconscious) &&
                   (sp.save_ability == SaveStr || sp.save_ability == SaveDex));
    // Sleep (SRD 5.2): "Creatures that don't sleep, such as elves, or that have Immunity to the
    // Exhaustion condition automatically succeed on saves against this spell." The save is recorded
    // as a success with an "automatic success" note, the mirror of an automatic failure.
    const bool sleep_auto_success = !s.auto_fail && rules::isSleepSpell(sp) && rules::sleepImmune(tgt_stats);
    // Mental Prison (T7.5): a creature that can't be Charmed succeeds automatically. (charmImmune's
    // log line is replayed at this point by the roller.)
    if (!s.auto_fail && !sleep_auto_success && sp.charm_immune_auto_saves) {
        std::string note = charmImmuneNote(bm, tgt_idx);
        s.charm_auto_success = !note.empty();
        if (s.charm_auto_success) source(0, nullptr, std::move(note));
    }
    s.auto_success = sleep_auto_success || s.charm_auto_success;

    // Barbarian Danger Sense (L2+): Advantage on DEX saves unless Incapacitated
    if (sp.save_ability == SaveDex && !target_cond.incapacitated &&
        tgt_stats.hasClass(CharacterClass::Barbarian) && tgt_stats.classLevel(CharacterClass::Barbarian) >= 2)
        source(+1, "Danger Sense", "Danger Sense: target has Advantage on DEX save");

    // Fey Wanderer Beguiling Twist (L7): Advantage on a save vs a spell that applies Charmed/Frightened.
    for (const auto& c : sp.conditions)
        if (conditionSaveAdvantage(bm, tgt_idx, c.condition_name)) {
            source(+1, "Beguiling Twist",
                   std::format("Beguiling Twist: {} has Advantage on the save vs charm/fear", tname));
            break;
        }

    // Aberrant Mind Psychic Defenses (L6): Advantage on saves vs spells that apply Charmed/Frightened.
    if (!target_cond.incapacitated && tgt_stats.hasClass(CharacterClass::Sorcerer) &&
        tgt_stats.sorcerer_subclass == SorcererSubclass::AberrantPath && tgt_stats.classLevel(CharacterClass::Sorcerer) >= 6) {
        for (const auto& c : sp.conditions)
            if (c.condition_name == "Charmed" || c.condition_name == "Frightened") {
                source(+1, "Psychic Defenses",
                       std::format("Psychic Defenses: {} has Advantage on the save vs charm/fear", tname));
                break;
            }
    }

    // Zealot Zealous Presence (L10): target with zealous_blessing gets Advantage on saving throws
    if (target_cond.zealous_blessing)
        source(+1, "Zealous Presence", std::format("Zealous Presence: {} has Advantage on the save", tname));

    // Advantage emanation (Spell::grants_advantage_aura): a creature inside an allied advantage
    // aura has Advantage on saving throws. Continuous — re-checked on every save.
    if (hasAdvantageAura(bm, tgt_idx))
        source(+1, "is inside an advantage aura",
               std::format("Advantage on the save: {} is inside an advantage aura", tname));

    // Ability-scoped save Advantage (Phase 0.3): e.g. Haste grants Advantage on DEX saves.
    if (saveAdvantageFor(bm, tgt_idx, sp.save_ability))
        source(+1, "scoped save advantage",
               std::format("Advantage on the save: {} (scoped save advantage)", tname));

    // Magic Resistance trait (Pit Fiend, Balor, many fiends/elementals/etc.): Advantage on
    // saving throws against spells and other magical effects. Every save resolved through
    // rollSpellSave is a save vs a spell (or a spell-modeled magical ability), so the trait
    // grants Advantage here across the board.
    if (tgt_stats.magic_resistance)
        source(+1, "Magic Resistance",
               std::format("Magic Resistance: {} has Advantage on the save vs magic", tname));

    s.d20              = d20SpecFor(bm, tgt_idx);
    s.d20.advantage    = adv;
    s.d20.disadvantage = dis;
    const bool rolled  = !s.auto_fail && !s.auto_success;
    s.d20.held         = rolled ? ctx_.peekPendingAdvantageFor(tgt_idx) : 0;   // Tides, Lucky
    s.d20.trance       = rolled && tgt_stats.applyTranceFloor(1) != 1;   // never floors an automatic result
    s.mod              = rules::saveModSpec(bm, tgt_idx, sp.save_ability);
    s.min_total        = indomitableMightFloor(bm, tgt_idx, sp.save_ability);
    return s;
}

// Spell-save roller — extracted from executeSpell's Save branch so a Save-type spell can pre-roll every
// target's save ahead of the OnSaveFail window and have executeSpell consume the same (possibly
// rerolled) result. Rolls what buildSpellSaveSpec describes (target conditions + Heightened +
// Eldritch Strike + Danger Sense + …, and the STR/DEX auto-fail). Consumes the Eldritch Strike tag
// exactly once (the preroll REPLACES the inline roll, never both).
SpellSave CombatEngine::rollSpellSave(BattleMap& bm, const SpellAction& action, int tgt_idx,
                                      MetamagicOption applied_metamagic)
{
    SpellSave ss{};
    const SpellSaveSpec spec = buildSpellSaveSpec(bm, action, tgt_idx, applied_metamagic);
    if (!spec.valid) return ss;
    const auto& spells = bm.getAgentSpells(action.caster_idx);
    const Spell& sp = actionSpell(spells, action);

    ss.target_idx = tgt_idx;
    ss.ability    = spec.ability;
    ss.dc         = spec.dc;

    ctx_.rec_->clearPendingSources();   // the encounter record (Step 5d): this save's sources start here
    for (const AdvSource& src : spec.sources) {
        if (src.rec) ctx_.rec_->advSource(src.sign, src.rec);
        if (!src.log.empty()) log_("{}", src.log);
    }
    if (spec.consume_eldritch_strike) {
        Agent::Conditions clear_es = bm.getAgentConditions(tgt_idx);
        clear_es.eldritch_strike_by = -1;
        bm.setAgentConditions(tgt_idx, clear_es);
    }
    bool target_adv = spec.d20.advantage, target_dis = spec.d20.disadvantage;
    const bool auto_fail = spec.auto_fail, auto_success = spec.auto_success;
    if (!auto_fail && !auto_success) foldHeldAdvantage(bm, tgt_idx, target_adv, target_dis);   // Tides, Lucky

    RecRollScope rec_roll(*ctx_.rec_, "save", tgt_idx, action.caster_idx, sp.name);   // Step 5d
    rec_roll.ability(rules::saveAbbrev(spec.ability));
    int save_d20;
    int roll_bonus = 0;
    if (auto_fail) {
        save_d20 = 1;  // Automatic fail
        ctx_.rec_->replaced(0, 1, "automatic failure");
        if (spec.majesty_auto_fail) {
            log_("Mantle of Majesty: {} is Charmed by {} and automatically fails its save vs Command",
                 agentName(bm, tgt_idx), agentName(bm, action.caster_idx));
        } else {
            const Agent::Conditions& target_cond = bm.getAgentConditions(tgt_idx);
            std::string reason = target_cond.paralyzed ? "paralyzed" : (target_cond.stunned ? "stunned" : "unconscious");
            log_("Target is {}: automatically fails {} save",
                 reason, spec.ability == SaveStr ? "STR" : "DEX");
        }
    } else if (auto_success) {
        save_d20 = 20;
        ctx_.rec_->replaced(0, 20, "automatic success");
        if (spec.charm_auto_success)
            log_("{} can't be Charmed: automatically succeeds on the save vs {}", agentName(bm, tgt_idx), sp.name);
        else
            log_("{} doesn't sleep: automatically succeeds on the save vs {}", agentName(bm, tgt_idx), sp.name);
    } else {
        // A pending Portent die replaces the kept d20; Bardic Inspiration adds to the total, not the
        // die (so it can't dodge Luck or Trance of Order). Both taken before the d20 (L12).
        const int pending_portent = ctx_.pending_portent_die_;
        if (pending_portent >= 0) ctx_.pending_portent_die_ = -1;
        roll_bonus = consumePendingRollBonus();
        save_d20 = d20TestFor(bm, tgt_idx, target_adv, target_dis);   // adv+dis cancel; Luck
        if (pending_portent >= 0) {
            ctx_.rec_->replaced(save_d20, pending_portent, "Portent");
            log_("Portent Die: replacing roll {} with {}", save_d20, pending_portent);
            save_d20 = pending_portent;
        }
    }
    // Clockwork L14 Trance of Order: floor the saver's own d20 (9-or-lower → 10). Never on an
    // automatic result (the spec leaves trance off then).
    if (spec.d20.trance && save_d20 < 10) {
        ctx_.rec_->replaced(save_d20, 10, "Trance of Order");
        save_d20 = 10;
    }
    ss.d20       = save_d20;
    ss.save_mod  = saveModFor(bm, tgt_idx, spec.ability);
    ss.bonus     = roll_bonus;   // Bardic Inspiration (L12)
    if (roll_bonus) ctx_.rec_->modifier("Bardic Inspiration", roll_bonus);
    ss.auto_fail = auto_fail;
    ss.total     = save_d20 + ss.save_mod + ss.bonus;
    if (spec.min_total > ss.total) {   // Indomitable Might
        ctx_.rec_->modifier("Indomitable Might", spec.min_total - ss.total);   // the encounter record (Step 5d)
        ss.total = spec.min_total;
    }
    ss.saved     = auto_fail ? false : (auto_success || ss.total >= ss.dc);
    if (RecRoll* rr = rec_roll.get()) rr->kept = save_d20;
    rec_roll.d20(ss.total, ss.dc, ss.saved ? "success" : "fail", false, save_d20 == 1);
    // NPC turn playback: flash the save outcome above the target. No HP sync from this event —
    // a failed save's damage applies later in the cast pipeline; the bar catches up at playback end.
    recordNpcOutcome(bm, tgt_idx, ss.saved ? "Saved" : "Failed", /*good=*/ss.saved, /*sync_hp=*/false);
    // Beguiling Twist's trigger: a save that avoided Charmed/Frightened.
    if (ss.saved)
        for (const auto& c : sp.conditions)
            if (c.condition_name == "Charmed" || c.condition_name == "Frightened") {
                charmFearSaveSucceeded(bm, tgt_idx);
                break;
            }
    return ss;
}

// Display name for a Metamagic option (combat-log messages only).
// Terrain group (SP4, D6): spells that reshape the map through BattleMap::placeTerrainShape rather
// than lay a damage zone. Name-keyed, like Etherealness.
static bool isTerrainShapingSpell(const std::string& name) noexcept
{
    return name == "Passwall" || name == "Fabricate" || name == "Major Image" || name == "Move Earth";
}

static const char* metamagicName(MetamagicOption opt) noexcept
{
    switch (opt) {
        case MetamagicCareful:    return "Careful Spell";
        case MetamagicDistant:    return "Distant Spell";
        case MetamagicEmpowered:  return "Empowered Spell";
        case MetamagicExtended:   return "Extended Spell";
        case MetamagicHeightened: return "Heightened Spell";
        case MetamagicQuickened:  return "Quickened Spell";
        case MetamagicSeeking:    return "Seeking Spell";
        case MetamagicSubtle:     return "Subtle Spell";
        case MetamagicTransmuted: return "Transmuted Spell";
        case MetamagicTwinned:    return "Twinned Spell";
        default:                  return "Metamagic";
    }
}

namespace {

// Wall of Force push (Step 0 S3, no save): move every creature whose footprint overlaps the new wall
// to the nearest free spot on its side. A line: the side away from the caster. A dome: the caster's
// enemies inward, everyone else (the caster and its allies) outward. Searched outward ring by ring
// (Chebyshev), up to 20 cells; a creature with nowhere to go stays put.
void pushOffForceWall(const CombatEngine& eng, BattleMap& bm, int caster_idx,
                      const std::vector<Cell>& wall, const std::vector<Cell>& inside, bool dome,
                      Cell line_a, Cell line_b)
{
    auto contains = [](const std::vector<Cell>& v, Cell c) {
        for (const Cell& x : v) if (x.col == c.col && x.row == c.row) return true;
        return false;
    };
    auto overlaps = [&](const std::vector<Cell>& v, Cell o, int sz) {
        for (int dc = 0; dc < sz; ++dc)
            for (int dr = 0; dr < sz; ++dr)
                if (contains(v, Cell{o.col + dc, o.row + dr})) return true;
        return false;
    };
    auto allIn = [&](const std::vector<Cell>& v, Cell o, int sz) {
        for (int dc = 0; dc < sz; ++dc)
            for (int dr = 0; dr < sz; ++dr)
                if (!contains(v, Cell{o.col + dc, o.row + dr})) return false;
        return true;
    };
    const auto& agents0 = bm.placedAgents();
    const int n = static_cast<int>(agents0.size());
    // Line side: the sign of the cross product (b - a) × (p - a) at a footprint's centre.
    const double ax = line_a.col + 0.5, ay = line_a.row + 0.5;
    const double bx = line_b.col + 0.5, by = line_b.row + 0.5;
    auto side = [&](Cell o, int sz) {
        const double px = o.col + sz / 2.0, py = o.row + sz / 2.0;
        const double cr = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
        return (cr > 1e-9) - (cr < -1e-9);
    };
    int caster_side = 0;
    if (!dome && caster_idx >= 0 && caster_idx < n) {
        const PlacedAgent& cp = agents0[static_cast<std::size_t>(caster_idx)];
        caster_side = side(cp.origin, cp.agent->getSize());
    }
    std::vector<Cell> sphere = wall;   // dome: ring + inside, for "outside the dome"
    sphere.insert(sphere.end(), inside.begin(), inside.end());

    for (int i = 0; i < n; ++i) {
        const PlacedAgent& pa = bm.placedAgents()[static_cast<std::size_t>(i)];
        const int sz = pa.agent->getSize();
        if (!overlaps(wall, pa.origin, sz)) continue;
        const bool inward = dome && i != caster_idx && !eng.areAllies(bm, caster_idx, i);
        auto ok = [&](Cell o) {
            if (o.col < 0 || o.row < 0 || o.col + sz > bm.gridCols() || o.row + sz > bm.gridRows())
                return false;
            if (overlaps(wall, o, sz) || bm.isBlocked(o, sz) || bm.agentOccupancy(o, sz, i) != 0)
                return false;
            if (dome) return inward ? allIn(inside, o, sz) : !overlaps(sphere, o, sz);
            if (caster_side == 0) return true;
            return side(o, sz) == -caster_side;
        };
        bool moved = false;
        for (int d = 1; d <= 20 && !moved; ++d) {
            Cell best{-1, -1};
            double best_e = 1e18;
            for (int dc = -d; dc <= d; ++dc)
                for (int dr = -d; dr <= d; ++dr) {
                    if (std::max(std::abs(dc), std::abs(dr)) != d) continue;
                    const Cell o{pa.origin.col + dc, pa.origin.row + dr};
                    if (!ok(o)) continue;
                    const double e = dc * dc + dr * dr;
                    if (e < best_e) { best_e = e; best = o; }
                }
            if (best.col >= 0) moved = bm.setAgentPosition(i, best);
        }
    }
}

}  // namespace

// Wall of Force dome (Step 0 S2): a ring of force cells around `center` that seals in whatever
// stands inside. `inside` is the disc one cell smaller than the radius (the centre cell alone at
// 5 ft); `ring` is every other cell 8-way adjacent to it, so no step (diagonals included) and no
// line leaves the inside without crossing the ring.
void CombatEngine::forceDomeCells(Cell center, int radius_ft, std::vector<Cell>& ring,
                                  std::vector<Cell>& inside)
{
    ring.clear();
    inside = sphereCellsAround(center.col, center.row, std::max(0, radius_ft - 5));
    auto has = [](const std::vector<Cell>& v, int c, int r) {
        for (const Cell& x : v) if (x.col == c && x.row == r) return true;
        return false;
    };
    for (const Cell& x : inside)
        for (int dc = -1; dc <= 1; ++dc)
            for (int dr = -1; dr <= 1; ++dr) {
                const int c = x.col + dc, r = x.row + dr;
                if (!has(inside, c, r) && !has(ring, c, r)) ring.push_back(Cell{c, r});
            }
}

void CombatEngine::forceSquareCells(Cell corner, std::vector<Cell>& ring, std::vector<Cell>& inside)
{
    ring.clear();
    inside.clear();
    for (int dc = -1; dc <= 2; ++dc)
        for (int dr = -1; dr <= 2; ++dr) {
            const Cell c{corner.col + dc, corner.row + dr};
            const bool in = dc >= 0 && dc <= 1 && dr >= 0 && dr <= 1;
            (in ? inside : ring).push_back(c);
        }
}

// The creatures a cast reaches, as executeSpellBody resolves them (W3b3c: the spell-turn forecast reads
// the same list). castBaseTargets: the explicit targets of a Single / Multiple spell, else the area's
// catchment (an Emanation centred on the caster), less any creature of a type the spell can't affect.
std::vector<int> CombatEngine::castBaseTargets(const BattleMap& bm, const SpellAction& action, const Spell& sp) const
{
    const auto agents = bm.placedAgents();
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(agents.size())) return {};
    const PlacedAgent& caster_pa = agents[static_cast<std::size_t>(action.caster_idx)];
    const bool moving_sphere = sp.geometry == Spell::Sphere && sp.moves_with_caster;
    const int center_col = moving_sphere ? caster_pa.origin.col : action.aoe_col;
    const int center_row = moving_sphere ? caster_pa.origin.row : action.aoe_row;
    std::vector<int> targets =
        (sp.geometry == Spell::Single || sp.geometry == Spell::Multiple)
        ? action.target_indices
        : resolveAoeTargets(bm, sp, action.caster_idx, center_col, center_row,
                            action.aoe_col2, action.aoe_row2);
    // A spell limited to some creature types (RAVENLOFT M4/M8) drops a direct target of any other
    // type; resolveAoeTargets already skipped them in an area.
    if (sp.affects_creature_mask) {
        std::erase_if(targets, [&](int t) {
            return t < 0 || t >= static_cast<int>(agents.size()) ||
                   !(agents[static_cast<std::size_t>(t)].agent->getStats().creatureTypeMask() &
                     sp.affects_creature_mask);
        });
    }
    return targets;
}

// castFinalTargets: the rest of the list. `twinned` is the cap's +1 (Twinned Spell applied, or Enhanced
// Necromancy paid); `careful_set` the creatures Careful Spell shields, `careful` whether it was applied.
// `notes` (may be null) gets what executeSpellBody logs: the Share Spells companion, the Sculpt picks.
std::vector<int> CombatEngine::castFinalTargets(const BattleMap& bm, const SpellAction& action, const Spell& sp,
                                                std::vector<int> targets, bool twinned,
                                                const std::vector<int>& careful_set, bool careful,
                                                CastTargetNotes* notes) const
{
    const auto agents = bm.placedAgents();
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(agents.size())) return {};
    const PlacedAgent& caster_pa = agents[static_cast<std::size_t>(action.caster_idx)];
    const Agent::Stats& caster_stats = caster_pa.agent->getStats();

    // Single- and Multiple-geometry directly-targeted spells are authoritatively capped to the
    // engine's target budget — num_targets + (slot_level - level) * targets_per_upcast_level,
    // plus +1 when Twinned Spell was actually applied. Single geometry normally caps to 1;
    // an applied Twinned raises it to 2. The GUI hands over the creatures the player clicked; the
    // engine trims to the allowed count so the target-count rule lives in exactly one place
    // (getNumTargetsForSpell) and the per-target effect loop applies to each kept target
    // identically. If Twinned couldn't be paid for (SP short), it never lands in applied_mm and the
    // extra clicked target is dropped here — so a failed Twinned costs nothing and hits only one.
    if (sp.geometry == Spell::Single || sp.geometry == Spell::Multiple) {
        int allowed = getNumTargetsForSpell(sp, action.slot_level, caster_stats.char_level, twinned);
        if (allowed >= 0 && static_cast<int>(targets.size()) > allowed)
            targets.resize(static_cast<std::size_t>(allowed));
        // Each creature is affected once. Only darts, rays and beams may land on one creature
        // more than once; any other repeated target (a doubled click, a stale pick) is dropped
        // so it can't roll the save and apply the condition twice.
        if (!repeatTargetSpell(sp)) {
            std::vector<int> unique;
            for (int t : targets)
                if (std::find(unique.begin(), unique.end(), t) == unique.end()) unique.push_back(t);
            targets.swap(unique);
        }
    }

    // Beast Master L15 Share Spells: "When you cast a spell targeting yourself, you can also affect your
    // Primal Companion beast with the spell if the beast is within 30 feet of you." Only true Self buffs
    // (Single geometry, range 0, cast on the caster) — added as a second target of the same cast, so it
    // costs no extra slot and shares the one Concentration.
    if (sp.geometry == Spell::Single && sp.range == 0 &&
        targets.size() == 1 && targets.front() == action.caster_idx &&
        caster_stats.hasClass(CharacterClass::Ranger) && caster_stats.ranger_subclass == BeastMasterPath &&
        caster_stats.classLevel(CharacterClass::Ranger) >= 15) {
        const int comp = primalCompanionOf(bm, action.caster_idx);
        if (comp >= 0) {
            const PlacedAgent& cp = agents[static_cast<std::size_t>(comp)];
            if (footprintDistance(caster_pa.origin, caster_pa.agent->getSize(),
                                  cp.origin, cp.agent->getSize()) * 5 <= 30) {
                targets.push_back(comp);
                if (notes) notes->share_companion = comp;
            }
        }
    }

    // Faction rule 3 — beneficial (Heal) area/multi-target spells only affect the caster's
    // allies (same faction, incl. the caster). Enemies are never healed/buffed by a
    // "creatures of your choosing" heal. Single-target heals are left alone: the caster
    // deliberately chose that one creature (allowing a cross-faction heal if intended).
    // Only applies when the caster is on a real team — a neutral (faction 0) caster has no
    // allies, so it keeps the legacy "affect everyone in the area" behavior (no regression
    // for un-teamed encounters / old saves).
    const int caster_faction = bm.getAgentFaction(action.caster_idx);
    if (sp.type == Spell::Heal && sp.geometry != Spell::Single && caster_faction != 0) {
        std::erase_if(targets, [&](int t) {
            return !areAllies(bm, action.caster_idx, t);
        });
    }

    // Evoker safe targets fully exclude the caster's protected allies from AoE spells
    // (no save, no damage, no conditions). Metamagic Careful protects the chosen
    // creatures the same way for this one cast. Single/Multiple are directly targeted,
    // so they are untouched.
    if (sp.geometry != Spell::Single && sp.geometry != Spell::Multiple) {
        std::vector<int> safe = effects_.getSafeTargets(action.caster_idx);
        safe.insert(safe.end(), careful_set.begin(), careful_set.end());
        // Sculpt Spells (Evoker L6, 5c.5): the visible allies in an Evocation area join the safe set,
        // up to 1 + the spell's level. Safe means unaffected, which is RAW's "automatically succeed and
        // take no damage on a success" for the creature.
        {
            const std::vector<int> sculpted = sculptSpellsPicks(bm, action.caster_idx, sp,
                                                                std::max(action.slot_level, sp.level),
                                                                targets, safe);
            if (!sculpted.empty()) {
                if (notes) notes->sculpted = sculpted;
                safe.insert(safe.end(), sculpted.begin(), sculpted.end());
            }
        }
        // Careful Spell always spares the caster from their OWN area (a Careful caster never
        // catches themselves in the blast). This is separate from the CHA-mod-capped set of
        // chosen allies (careful_set) — protecting yourself doesn't consume one of those slots.
        if (careful)
            safe.push_back(action.caster_idx);
        // Faction rule 2 — "creatures of your choosing" harmful spells (e.g. Radiance of the
        // Dawn) intrinsically spare the caster's allies (same faction + claimed neutrals).
        // Ordinary AoEs (Fireball) leave selective_targeting false → friendly fire stays ON.
        if (sp.type == Spell::Harm && sp.selective_targeting && caster_faction != 0) {
            for (int t : targets)
                if (areAllies(bm, action.caster_idx, t)) safe.push_back(t);
        }
        if (!safe.empty()) {
            std::erase_if(targets, [&safe](int t) {
                return std::find(safe.begin(), safe.end(), t) != safe.end();
            });
        }
    }

    // Emanation ignores the caster's own space — the caster is never a target. So does an area
    // that affects "each creature (other than you)" (Entangle).
    if ((sp.geometry == Spell::Sphere && sp.moves_with_caster) || sp.excludes_caster)
        std::erase(targets, action.caster_idx);
    // T7.3: a zone that hits nobody when cast (Cloud of Daggers, Yolande's Regal Presence,
    // Lightning Ring, Conjure Minor Elementals); its triggers do the work from here on.
    if (sp.zone_skips_cast)
        targets.clear();
    return targets;
}

SpellResult CombatEngine::executeSpell(BattleMap& bm, const SpellAction& action)
{
    SpellResult r = executeSpellBody(bm, action);
    // Time Stop (SP7): a spell of the caster's that reaches another creature ends it — a chosen target
    // (a heal or buff lands there without a target_results row) or one an area rolled against.
    // A spell lost to Power Word Pain reaches no one.
    if (r.valid && !r.wasted_by_pain) {
        for (int t : action.target_indices) noteTimeStopTouch(bm, action.caster_idx, t);
        for (const auto& tr : r.target_results) noteTimeStopTouch(bm, action.caster_idx, tr.target_idx);
    }
    // Mental Prison (T7.5): a melee spell attack from inside breaks out; and any prisoner the spell
    // pushed, pulled or teleported out of its cell does too.
    if (r.valid && !r.wasted_by_pain) {
        const auto& spells = bm.getAgentSpells(action.caster_idx);
        if (action.spell_idx >= 0 && action.spell_idx < static_cast<int>(spells.size())) {
            const Spell& sp = actionSpell(spells, action);
            if (sp.type == Spell::Harm && sp.attack_type == Spell::AttackRoll &&
                (sp.melee_spell_attack || sp.range <= 5))
                (void)mentalPrisonBreakout(bm, action.caster_idx, /*melee_attack=*/true);
        }
    }
    checkMentalPrisons(bm);
    return r;
}

SpellResult CombatEngine::executeSpellBody(BattleMap& bm, const SpellAction& action_in)
{
    SpellResult result;
    // Local copy: an item cast is pinned to its spell's base level below (ENSPELLED D6).
    SpellAction action = action_in;
    auto agents = bm.placedAgents();

    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(agents.size()))
        return result;
    const PlacedAgent& caster_pa = agents[static_cast<std::size_t>(action.caster_idx)];
    if (caster_pa.agent->getConditions().incapacitated) return result;
    if (caster_pa.agent->hasSlippedThisTurn()) return result;
    // A creature in gaseous form (Gaseous Form / vampire Misty Escape) can't cast spells. The flag is
    // only raised once this cast's own condition lands, so the Misty Escape cast itself is unaffected.
    if (caster_pa.agent->getConditions().gaseous_form) {
        log_("{} is in gaseous form and can't cast spells", agentName(bm, action.caster_idx));
        return result;
    }
    // Animal Shapes (SP5, D9): a Beast form can't cast spells. (Shapechange keeps Spellcasting.)
    if (caster_pa.agent->getStats().wild_shape_active &&
        caster_pa.agent->getStats().transform_spell == "Animal Shapes") {
        log_("{} is in Beast form (Animal Shapes) and can't cast spells", agentName(bm, action.caster_idx));
        return result;
    }

    const auto& spells = bm.getAgentSpells(action.caster_idx);
    if (action.spell_idx < 0 || action.spell_idx >= static_cast<int>(spells.size()))
        return result;
    // Mutable copy: some Metamagic options modify the spell for this cast only
    // (Distant doubles range, Extended doubles duration, Transmuted changes the
    // damage type, Quickened changes the casting time). The agent's stored spell
    // is untouched, and persistent effects copy this (already-modified) sp below.
    Spell sp = spells[static_cast<std::size_t>(action.spell_idx)];
    RecActScope rec_act(*ctx_.rec_, action.caster_idx, -1, sp.name);   // the encounter record (Step 5d)
    const auto rec_cast = recCastSegment(action, sp);

    // Enspelled items (ENSPELLED_ITEMS_PLAN.md E2): the item pays, so it must be carried, active and
    // holding the use or charges. Refused before any effect or cost, like the gates below. The item
    // casts at the spell's base level (D6) and never spends a slot, whatever slot the caller named.
    if (sp.item_source != Spell::NoItem) {
        if (!rules::itemSpellCastable(caster_pa, sp)) {
            log_("{} can't cast {} from {} — no uses left, not attuned, or not carried",
                 agentName(bm, action.caster_idx), sp.name, sp.item_name);
            return result;
        }
        action.slot_level = sp.level;
        action.free_cast  = false;
    }

    // A species pool (Breath Weapon, SP5) refuses the cast when it is empty, before any effect.
    if (!sp.resource_name.empty()) {
        const int pool = caster_pa.agent->getStats().speciesPoolLeft(sp.resource_name);
        if (pool >= 0 && pool < std::max(1, sp.resource_cost)) {
            log_("{} can't use {} — no uses left", agentName(bm, action.caster_idx), sp.name);
            return result;
        }
    }

    // Granted spells (SPECIES_PLAN.md D3). A free cast is refused when none is left; it casts at
    // the spell's base level and takes no slot. A PC with no slot for a leveled granted spell
    // (an automated PC passes slot 0, the GUI never offers it) falls back to a free cast, so
    // the slot decrement below can't turn into a free cast of its own.
    const Agent::Stats& caster_stats0 = caster_pa.agent->getStats();
    const GrantedSpell* sp_grant = sp.item_source == Spell::NoItem ? caster_stats0.grantedSpell(sp.name)
                                                                : nullptr;
    // T7.6 Mystic Arcanum (S6): cast only through its once-per-Long-Rest use, at its own level.
    // An upcast is refused, and so is a slot cast when the caster has a slot of that level (a
    // multiclass caster); with no slot the request becomes the arcanum use.
    if (sp_grant && sp_grant->source == "arcanum" && sp.level > 0 && !action.use_grant &&
        !action.free_cast && !action.rebolt) {
        if (action.slot_level > 0 && action.slot_level != sp.level) {
            log_("{} can't upcast {} — a Mystic Arcanum is cast at its own level",
                 agentName(bm, action.caster_idx), sp.name);
            return result;
        }
        if (action.slot_level == sp.level &&
            caster_stats0.spell_slots_remaining[static_cast<std::size_t>(sp.level - 1)] > 0) {
            log_("{} can't cast {} with a slot — a Mystic Arcanum is cast without one",
                 agentName(bm, action.caster_idx), sp.name);
            return result;
        }
        action.use_grant = true;
    }
    if (sp_grant && sp.level > 0 && !caster_stats0.is_npc && !action.use_grant && !action.free_cast) {
        const int want = action.slot_level > 0 ? action.slot_level : sp.level;
        const bool has_slot = want >= 1 && want <= 9 &&
            caster_stats0.spell_slots_remaining[static_cast<std::size_t>(want - 1)] > 0;
        if (!has_slot && caster_stats0.grantedFreeLeft(sp.name) > 0) action.use_grant = true;
    }
    if (action.use_grant) {
        if (!sp_grant || sp.level <= 0 || caster_stats0.grantedFreeLeft(sp.name) <= 0) {
            log_("{} can't cast {} for free — no free cast left",
                 agentName(bm, action.caster_idx), sp.name);
            return result;
        }
        action.slot_level = sp.level;
        action.free_cast  = true;    // skips the slot decrement; the grant is spent below
    }
    // Call Lightning re-bolt (5c.5): not a new cast. Only from the storm the caster concentrates on,
    // within 60 ft of its cloud, at the storm's own slot level; no slot, no Metamagic, no grant.
    // T7.4: a spell with a sub_action (Lightning Ring's line, the Investitures' line / cube) takes that
    // Magic action instead, resolved as the sub_action Spell at the spell's own level, on the same terms.
    if (action.rebolt && !sp.sub_action.empty()) {
        const Agent::Conditions& cc = caster_pa.agent->getConditions();
        if (!cc.concentrating || cc.concentrating_on != sp.name) {
            log_("{} isn't concentrating on {}", agentName(bm, action.caster_idx), sp.name);
            return result;
        }
        // Cloud of Daggers: the Magic action teleports the Cube; nothing is cast.
        if (sp.sub_action.front().moves_zone) {
            const Spell mover = sp.sub_action.front();
            if (!moveSpellZone(bm, action.caster_idx, action.spell_idx, mover, action.aoe_col, action.aoe_row))
                return result;
            result.valid       = true;
            result.spell_name  = mover.name;
            result.attack_type = mover.attack_type;
            return result;
        }
        const std::string parent = sp.name;
        const int lvl = sp.level;
        sp = Spell(sp.sub_action.front());
        sp.level = lvl;
        sp.requires_concentration = false;
        // A placed area (Investiture of Wind's cube) must be centred within the action's range.
        if (sp.range > 0 && sp.geometry != Spell::Line && sp.geometry != Spell::Cone &&
            sp.geometry != Spell::Single && sp.geometry != Spell::Multiple &&
            std::max(std::abs(action.aoe_col - caster_pa.origin.col),
                     std::abs(action.aoe_row - caster_pa.origin.row)) * 5 > sp.range) {
            log_("{} can't use {} there: beyond {} ft", agentName(bm, action.caster_idx), sp.name, sp.range);
            return result;
        }
        action.slot_level = lvl;
        action.free_cast  = true;
        action.use_grant  = false;
        action.metamagic  = MetamagicNone;
        action.metamagic2 = MetamagicNone;
        action.overchannel = false;
        log_("{} uses {} ({})", agentName(bm, action.caster_idx), sp.name, parent);
    } else if (action.rebolt) {
        const Agent::Conditions& cc = caster_pa.agent->getConditions();
        if (sp.name != "Call Lightning" || !cc.concentrating || cc.concentrating_on != sp.name ||
            cc.call_lightning_slot <= 0) {
            log_("{} has no storm to call a bolt from", agentName(bm, action.caster_idx));
            return result;
        }
        const int d = std::max(std::abs(action.aoe_col - cc.call_lightning_col),
                               std::abs(action.aoe_row - cc.call_lightning_row));
        if (d * 5 > kCallLightningCloudFt) {
            log_("{} can't call a bolt there: {} ft from the storm cloud (60 ft at most)",
                 agentName(bm, action.caster_idx), d * 5);
            return result;
        }
        action.slot_level = cc.call_lightning_slot;
        action.free_cast  = true;
        action.use_grant  = false;
        action.metamagic  = MetamagicNone;
        action.metamagic2 = MetamagicNone;
        action.overchannel = false;
        log_("{} calls down another bolt of Call Lightning", agentName(bm, action.caster_idx));
    }

    // A granted spell uses its own casting ability for the whole cast (free or with a slot),
    // put back when executeSpell returns. By caster index: a summon may grow the agent list.
    struct GrantAbilityGuard {
        BattleMap* bm{nullptr};
        int idx{-1};
        int saved{0};
        ~GrantAbilityGuard() {
            if (bm && idx >= 0 && idx < static_cast<int>(bm->placedAgents().size()))
                bm->placedAgentMut(idx).agent->getStats().spellcasting_ability = saved;
        }
    } grant_ability_guard;
    if (sp_grant && sp_grant->ability >= 0) {
        const int ability = sp_grant->ability;
        Agent::Stats& live = bm.placedAgentMut(action.caster_idx).agent->getStats();
        grant_ability_guard.saved = live.spellcasting_ability;
        grant_ability_guard.idx   = action.caster_idx;
        grant_ability_guard.bm    = &bm;
        live.spellcasting_ability = ability;
    }

    // Engulf (D12): the summon holds one creature at a time. Refused while a condition this spell
    // applied is still on someone (a success on the repeat save, or the summon leaving, frees it).
    if (sp.engulfs) {
        for (const auto& ac : conditions_.all()) {
            if (ac.caster_idx == action.caster_idx && ac.spell_idx == action.spell_idx) {
                log_("{} can't use {} — it is already holding {}", agentName(bm, action.caster_idx),
                     sp.name, agentName(bm, ac.agent_idx));
                return result;
            }
        }
    }

    // Spell Thief (Arcane Trickster L17): a caster whose spell was stolen can't cast that spell
    // until its next long rest (the lock clears in applyLongRest). Refuse before any effect/slot.
    if (caster_pa.agent->getStats().spellIsStolen(sp.name)) {
        log_("{} can't cast {} — the spell was stolen (Spell Thief)",
             agentName(bm, action.caster_idx), sp.name);
        return result;   // valid == false → no effect
    }

    // Forcecage Box (10-ft solid): a sealed occupant can't cast a spell at anything outside the box.
    // The only spell that leaves is a teleport/planar-travel escape, which is CHA-gated in
    // teleportAgent — so allow teleportation spells and refuse all others before any cost. (This is
    // the deliberate simplification: even self-only buffs are refused while boxed — see known limits.)
    if (caster_pa.agent->getConditions().forcecage_sealed && !sp.teleportation_spell) {
        log_("{} is sealed in a Forcecage box and can't cast {} — only a teleport can leave the box.",
             agentName(bm, action.caster_idx), sp.name);
        return result;   // valid == false → nothing spent
    }

    // An area of effect needs a clear path to its point of origin: you can't drop a Fireball's
    // center in the next room, because Total Cover blocks the path to the point you chose. Only
    // a *placed* area is at risk — a Cone/Line/Emanation originates on the caster's own footprint
    // (areaOrigin returns size > 1 for those) and always passes. Checked here, before Metamagic
    // spends Sorcery Points and before the slot is deducted, so a blocked cast costs nothing.
    // This is deliberately not gated on spell.requires_los: that flag is inferred from the spell's
    // text ("a point you can see") and is false for most of spells.json, but NO area of effect
    // reaches through a wall regardless of what its description says.
    // An Emanation ignores the aim point entirely (it re-centers on the caster below), so a stale
    // or unset action.aoe_col/row must never block it — hence the moves_with_caster exclusion.
    const bool emanation = (sp.geometry == Spell::Sphere && sp.moves_with_caster);
    const bool aimed_area = sp.geometry != Spell::Single && sp.geometry != Spell::Multiple && !emanation;
    if (aimed_area &&
        action.aoe_col >= 0 && action.aoe_col < bm.gridCols() &&
        action.aoe_row >= 0 && action.aoe_row < bm.gridRows()) {
        const Cell center{action.aoe_col, action.aoe_row};
        const int  caster_sz = caster_pa.agent->getSize();
        const AreaOrigin ao = BattleMap::areaOrigin(sp, caster_pa.origin, caster_sz, center);
        // ao.size > 1 ⇒ the area originates on the caster's own footprint (Cone/Line): nothing to check.
        if (ao.size == 1 && !bm.hasLineOfSight(caster_pa.origin, caster_sz, center, 1)) {
            log_("{} can't cast {} there — the point is behind total cover",
                 agentName(bm, action.caster_idx), sp.name);
            return result;   // valid == false → nothing spent
        }
    }

    // The same rule for a directly-targeted spell: "to target something you must have a clear path
    // to it, so it can't be behind Total Cover" — Fire Bolt, Hold Person, a cross-room heal, all of
    // it. The GUI already refuses to aim through a wall, but NPC casts and scripted actions come
    // straight here, so the engine has to be the one that says no. Refused before any cost, same as
    // the area gate above. (Targeting yourself is always fine: LOS to your own footprint is trivial.)
    if (!aimed_area && !emanation) {
        for (int t : action.target_indices) {
            if (t < 0 || t >= static_cast<int>(agents.size()) || t == action.caster_idx) continue;
            const PlacedAgent& tpa = agents[static_cast<std::size_t>(t)];
            if (!bm.hasLineOfSight(caster_pa.origin, caster_pa.agent->getSize(),
                                   tpa.origin, tpa.agent->getSize())) {
                log_("{} can't target {} with {} — behind total cover",
                     agentName(bm, action.caster_idx), agentName(bm, t), sp.name);
                return result;   // valid == false → nothing spent
            }
            if (darknessConceals(bm, action.caster_idx, caster_pa.origin, t)) {
                log_("{} can't target {} with {} — hidden by magical darkness",
                     agentName(bm, action.caster_idx), agentName(bm, t), sp.name);
                return result;   // valid == false → nothing spent
            }
        }
    }

    // Cast-time element choice (Chromatic Orb, Sorcerous Burst): the caster picks the
    // damage type per cast. Rewrite every magic-damage roll's type on this local copy
    // only — the stored spell keeps its placeholder type. Applied before Metamagic so
    // Transmuted (elemental-only) can still further convert if both are used.
    if (action.damage_type_override >= 0 && action.damage_type_override < NumMagicDamage_t) {
        auto chosen = static_cast<MagicDamage_t>(action.damage_type_override);
        for (auto& r : sp.magic_damage_rolls) r.type = chosen;
    }
    // Enlarge/Reduce mode (MORE_SPECIES_PLAN.md MS2): the stored spell is Reduce. Enlarge swaps
    // the condition to Enlarged; on the caster or an ally (a willing target) it needs no save.
    if (sp.name == "Enlarge/Reduce" && action.enlarge) {
        for (auto& c : sp.conditions)
            if (c.condition_name == "Reduced") c.condition_name = "Enlarged";
        if (enlargeIsWilling(bm, action)) {
            sp.attack_type = Spell::Automatic;
            for (auto& c : sp.conditions) c.requires_save = false;
        }
    }
    // Antipathy/Sympathy (SP2): the stored spell is Antipathy (Frightened on a failed WIS save);
    // the cast-time choice 1 is Sympathy (Charmed). Rides on SpellAction.curse_choice.
    if (sp.name == "Antipathy/Sympathy" && action.curse_choice == 1) {
        for (auto& c : sp.conditions)
            if (c.condition_name == "Frightened") c.condition_name = "Charmed";
    }
    // Breath Weapon (SPECIES_PLAN.md D7): the type is the caster's Draconic Ancestry's.
    if (sp.resource_name == kBreathWeaponPool) {
        const int t = draconicDamageType(caster_pa.agent->getStats().species_option);
        if (t >= 0)
            for (auto& r : sp.magic_damage_rolls) r.type = static_cast<MagicDamage_t>(t);
    }

    result.valid       = true;
    result.spell_idx   = action.spell_idx;
    result.spell_name  = sp.name;
    result.attack_type = sp.attack_type;

    // Power Word Pain (T7.1, S4): a Pained caster makes a CON save before the spell takes shape.
    // On a failure the spell and the action are wasted (valid, so the caller charges the action),
    // the slot or use is not. Not for a Call Lightning re-bolt, which is no new cast.
    if (caster_pa.agent->getConditions().pained && !action.rebolt) {
        int pain_dc = 10;
        for (const auto& ac : conditions_.all())
            if (ac.agent_idx == action.caster_idx && ac.condition_name == "Pained")
                pain_dc = std::max(pain_dc, ac.save_dc);
        RecRollScope rec_pain(*ctx_.rec_, "save", action.caster_idx, -1, "Power Word Pain");   // Step 5d
        rec_pain.ability("CON");
        const bool adv = saveAdvantageFor(bm, action.caster_idx, SaveCon);
        const bool dis = curseSaveDisadvantage(bm, action.caster_idx, SaveCon);
        int d20 = d20TestFor(bm, action.caster_idx, adv, dis);
        d20 = caster_pa.agent->getStats().applyTranceFloor(d20);
        const int total = d20 + saveModFor(bm, action.caster_idx, SaveCon);
        const bool ok = total >= pain_dc;
        if (RecRoll* rr = rec_pain.get()) rr->kept = d20;
        rec_pain.d20(total, pain_dc, ok ? "success" : "fail", false, d20 == 1);
        log_("{} fights through the pain to cast {}: CON save {} vs DC {} — {}",
             agentName(bm, action.caster_idx), sp.name, total, pain_dc, ok ? "SAVED" : "FAILED");
        if (!ok) {
            result.wasted_by_pain = true;
            log_("{}'s {} is lost to the pain (the action is spent, the slot is not)",
                 agentName(bm, action.caster_idx), sp.name);
            return result;
        }
    }

    const Agent::Stats& caster_stats = caster_pa.agent->getStats();

    // Casting a spell ends the caster's (non-Greater) Invisibility (RAW). Done before any new
    // grant below, so casting Invisibility/Greater Invisibility still leaves the caster invisible.
    {
        Agent::Conditions cc = bm.getAgentConditions(action.caster_idx);
        if (cc.invisible && !cc.invisible_persists_on_action) {
            cc.invisible = false;
            bm.setAgentConditions(action.caster_idx, cc);
            log_("{}'s invisibility ends (cast a spell)", agentName(bm, action.caster_idx));
        }
    }

    // Casting a spell ends the caster's own Sanctuary ward (RAW). Done before any new grant so a
    // creature re-warding itself nets out warded.
    {
        Agent::Conditions cc = bm.getAgentConditions(action.caster_idx);
        if (cc.sanctuary_active) {
            cc.sanctuary_active = false;
            cc.sanctuary_dc     = 0;
            bm.setAgentConditions(action.caster_idx, cc);
            log_("{}'s Sanctuary ends (cast a spell)", agentName(bm, action.caster_idx));
        }
    }


    // Door interaction (Knock): a flagged spell opens/unlocks the door at the target cell.
    // The door is the "target", so no agent is involved — the aim point is action.aoe_col/row
    // (the GUI casts Knock at the door cell). A mundane lock is removed; an Arcane Lock is
    // suppressed (not removed); then the door opens. Reported via result.log/messages.
    if (sp.opens_doors) {
        const Cell at{action.aoe_col, action.aoe_row};
        int didx = bm.doorAt(at);
        // An edge door (drawn maps) is aimed at from a cell beside it: the first edge
        // door on the cell's east, south, west or north side, in that order.
        const Edge sides[] = {{at, EdgeSide::East}, {at, EdgeSide::South},
                              {Cell{at.col - 1, at.row}, EdgeSide::East},
                              {Cell{at.col, at.row - 1}, EdgeSide::South}};
        // A secret door nobody has found is wall: Knock doesn't see it.
        const auto hidden = [&](int i) {
            return i >= 0 && bm.doors()[static_cast<std::size_t>(i)].hidden;
        };
        if (hidden(didx)) didx = -1;
        for (const Edge& e : sides) {
            if (didx >= 0) break;
            didx = bm.doorAtEdge(e);
            if (hidden(didx)) didx = -1;
        }
        if (didx >= 0) {
            const Door& d = bm.doors()[static_cast<std::size_t>(didx)];
            bool was_arcane = d.arcane_lock;
            int door_id = d.id;
            if (d.lair_lock) {
                log_("{} casts {} — Strahd's magic holds the door shut; nothing happens",
                     agentName(bm, action.caster_idx), sp.name);
            } else if (bm.knockDoor(door_id)) {
                if (was_arcane)
                    log_("{} casts {} — the Arcane Lock is suppressed and the door swings open",
                         agentName(bm, action.caster_idx), sp.name);
                else
                    log_("{} casts {} — the lock springs and the door swings open",
                         agentName(bm, action.caster_idx), sp.name);
            }
        } else if (const int ci = bm.chestAt(at); ci >= 0) {
            // A chest (plans/archive/ITEMS_AND_CHESTS_PLAN.md): Knock unlocks it (an Arcane Lock is
            // suppressed) but doesn't open it — opening it is what sets off a trap, and that
            // is for whoever lifts the lid.
            const Chest& c = bm.chests()[static_cast<std::size_t>(ci)];
            const bool was_arcane = c.arcane_lock;
            const int chest_id = c.id;
            Chest k = c;
            if (k.arcane_lock) k.arcane_suppressed_turns = 100;
            k.locked = false;
            bm.setChest(k);
            log_("{} casts {} — {} on {}", agentName(bm, action.caster_idx), sp.name,
                 was_arcane ? "the Arcane Lock is suppressed" : "the lock springs open",
                 bm.chests()[static_cast<std::size_t>(bm.chestIndex(chest_id))].name);
        } else {
            log_("{} casts {} — but there is no door there",
                 agentName(bm, action.caster_idx), sp.name);
        }
    }

    // Dispel Magic (Phase 4): a flagged spell ends ongoing magic on the aimed target. Detected by
    // sp.dispels_magic, not by name (the opens_doors precedent). Does its work here and then falls
    // through to the normal Help flow so the slot is spent once; the Help path applies no damage and
    // no conditions (Dispel carries none), so nothing else lands.
    if (sp.dispels_magic) {
        const int slot_level = std::max(action.slot_level, sp.level);
        const bool has_selection = !action.dispel_condition_ids.empty()
                                 || !action.dispel_spell_effect_ids.empty()
                                 || !action.dispel_terrain_ids.empty();
        if (has_selection)
            // The GUI's dispel picker chose specific effects (a buff on an ally vs a debuff on an
            // enemy, one of several overlapping AoEs) — end only those.
            dispelSelected(bm, action.caster_idx, action.dispel_condition_ids,
                           action.dispel_spell_effect_ids, action.dispel_terrain_ids, slot_level);
        else if (!action.target_indices.empty())
            dispelMagic(bm, action.caster_idx, action.target_indices.front(), slot_level);
        else
            // Cell-aimed cast: end ongoing area magic (Hunger of Hadar, Web, …) at the aim point.
            dispelMagicAtCell(bm, action.caster_idx, action.aoe_col, action.aoe_row, slot_level);
    }

    // Disintegrate aimed at a Wall of Force (no creature target) destroys that wall at once.
    if (sp.destroys_force_wall && action.target_indices.empty() &&
        action.aoe_col >= 0 && action.aoe_row >= 0) {
        const int wid = bm.forceWallAt(Cell{action.aoe_col, action.aoe_row});
        if (wid >= 0) {
            bm.removeTerrainEffect(wid);
            log_("{}'s {} destroys the Wall of Force.", agentName(bm, action.caster_idx), sp.name);
        }
    }

    // Eldritch Spear invocation: extend the cantrip's range before any range-dependent
    // logic (and before Distant Spell, so Distant doubles the already-extended range).
    sp.range = effectiveSpellRange(bm, action.caster_idx, sp);

    // ── Sorcerer Metamagic ────────────────────────────────────────────────────
    // Validate applicability, then deduct Sorcery Points up front and apply the
    // option by temporarily mutating the local `sp` copy (Distant/Extended/Quickened/
    // Transmuted) or, for Careful, building a per-cast safe-target set used in the AoE
    // exclusion below. Heightened/Seeking/Empowered are resolved per target in the
    // AttackRoll/Save/damage branches via mmApplied(). Subtle is flavor only — it logs
    // and spends no SP. See known_limitations.md.
    //
    // A cast carries up to TWO options (action.metamagic + action.metamagic2). The second is only
    // honored when either of the pair is Seeking (the option that stacks with another, SRD p.66) or
    // the caster has Sorcery Incarnate (Sorcerer L7 with Innate Sorcery active); otherwise it is
    // dropped with a log and costs nothing. Each option is gated and paid for independently, so a
    // second option that doesn't fit the spell (or that the caster can't afford) wastes no SP.
    std::vector<MetamagicOption> applied_mm;   // options actually paid for and applied to this cast
    auto mmApplied = [&applied_mm](MetamagicOption opt) noexcept {
        return std::find(applied_mm.begin(), applied_mm.end(), opt) != applied_mm.end();
    };
    std::vector<int> careful_set;          // Careful: allies excluded from this spell's area (capped at CHA mod)
    const int cha_mod = abilityMod(caster_stats.cha);

    auto isElemental = [](MagicDamage_t t) {
        return t == Acid || t == Cold || t == Fire || t == Lightning || t == Poison || t == Thunder;
    };

    auto applyMetamagicOption = [&](MetamagicOption opt) {
        if (opt == MetamagicSubtle) {
            log_("Metamagic not applied: Subtle Spell has no effect in the combat engine");
            return;
        }
        // Decide whether the option is applicable to THIS spell before spending SP.
        bool applicable = true;
        std::string why;
        switch (opt) {
            case MetamagicEmpowered:
                if (sp.magic_damage_rolls.empty() && sp.physical_damage_rolls.empty()) {
                    applicable = false; why = "Empowered needs a spell that rolls damage dice";
                }
                break;
            case MetamagicTransmuted: {
                bool valid_type = action.transmuted_damage_type >= 0 &&
                                  action.transmuted_damage_type < NumMagicDamage_t &&
                                  isElemental(static_cast<MagicDamage_t>(action.transmuted_damage_type));
                bool has_elem = std::any_of(sp.magic_damage_rolls.begin(), sp.magic_damage_rolls.end(),
                                            [&](const MagicDamageRoll& r){ return isElemental(r.type); });
                if (!valid_type)    { applicable = false; why = "no valid replacement damage type"; }
                else if (!has_elem) { applicable = false; why = "spell deals no Acid/Cold/Fire/Lightning/Poison/Thunder damage"; }
                break;
            }
            case MetamagicCareful:
                if (sp.attack_type != Spell::Save) { applicable = false; why = "Careful only affects saving-throw spells"; }
                break;
            case MetamagicExtended:
                if (sp.duration < 2) { applicable = false; why = "Extended needs a lasting (non-instantaneous) spell"; }
                break;
            case MetamagicQuickened:
                // Checked against the (possibly already-mutated) local copy, so a second Quickened
                // on a spell an earlier option already made a Bonus Action is correctly rejected.
                if (sp.casting_time != Spell::Action) { applicable = false; why = "Quickened needs an Action-cast spell"; }
                break;
            case MetamagicTwinned:
                // Twinned (SRD 5.2) raises the effective level by 1 for a spell that targets an
                // additional creature per upcast level (Charm Person, Hold Person, Hold Monster),
                // and also augments a plain single-target spell (Single geometry). Area spells, and
                // darts/rays/beams that add projectiles rather than creatures, can't be twinned —
                // reject before spending any SP.
                if (!twinnableSpell(sp)) {
                    applicable = false;
                    why = "Twinned only affects a spell that can target an additional creature";
                }
                break;
            default: break;  // Distant / Heightened / Seeking always apply
        }

        if (!applicable) {
            log_("Metamagic not applied: {}", why);
            return;
        }
        if (!spendResource(bm, action.caster_idx, "Sorcery Points", metamagicSpCost(opt))) {
            log_("Metamagic not applied: not enough Sorcery Points");
            return;
        }
        const int cost = metamagicSpCost(opt);
        applied_mm.push_back(opt);
        switch (opt) {
            case MetamagicCareful:
                // Same effect as the Evoker's safe targets: chosen allies are excluded from the area.
                for (int t : action.careful_targets) {
                    if (static_cast<int>(careful_set.size()) >= std::max(1, cha_mod)) break;
                    careful_set.push_back(t);
                }
                log_("Metamagic: Careful Spell ({} SP) — {} creature(s) shielded from the area", cost, careful_set.size());
                break;
            case MetamagicDistant:
                sp.range = (sp.range >= 5) ? sp.range * 2 : 30;
                log_("Metamagic: Distant Spell ({} SP) — range now {} ft", cost, sp.range);
                break;
            case MetamagicExtended:
                sp.duration *= 2;
                log_("Metamagic: Extended Spell ({} SP) — duration now {} rounds", cost, sp.duration);
                break;
            case MetamagicEmpowered:
                log_("Metamagic: Empowered Spell ({} SP) — reroll up to {} damage die(s) this cast",
                     cost, std::max(1, cha_mod));
                break;
            case MetamagicHeightened:
                log_("Metamagic: Heightened Spell ({} SP)", cost);
                break;
            case MetamagicQuickened:
                sp.casting_time = Spell::BonusAction;
                result.cast_as_bonus_action = true;
                log_("Metamagic: Quickened Spell ({} SP) — cast as a Bonus Action", cost);
                break;
            case MetamagicSeeking:
                log_("Metamagic: Seeking Spell ({} SP)", cost);
                break;
            case MetamagicTransmuted: {
                auto new_type = static_cast<MagicDamage_t>(action.transmuted_damage_type);
                for (auto& r : sp.magic_damage_rolls)
                    if (isElemental(r.type)) r.type = new_type;
                log_("Metamagic: Transmuted Spell ({} SP) — elemental damage changed type", cost);
                break;
            }
            case MetamagicTwinned:
                // The extra target is granted at target-resolution time via
                // getNumTargetsForSpell(..., twinned=true) — which trims/expands the target
                // list for BOTH Single (→2) and Multiple (+1) geometry. Nothing to mutate on
                // the spell here; mmApplied(MetamagicTwinned) drives the cap below.
                log_("Metamagic: Twinned Spell ({} SP) — one additional target this cast", cost);
                break;
            default: break;
        }
    };

    {
        // The options this cast asks for. A metamagic2 that repeats metamagic is dropped so the
        // same option is never gated (or paid for) twice.
        std::vector<MetamagicOption> requested;
        if (action.metamagic  != MetamagicNone) requested.push_back(action.metamagic);
        if (action.metamagic2 != MetamagicNone && action.metamagic2 != action.metamagic)
            requested.push_back(action.metamagic2);

        // Sorcery Incarnate (L7 + Innate Sorcery active) is what licenses two options on one spell;
        // Seeking is the standing exception that stacks with one other option without it.
        if (requested.size() == 2 &&
            requested[0] != MetamagicSeeking && requested[1] != MetamagicSeeking &&
            !sorceryIncarnateActive(caster_stats)) {
            log_("Metamagic: only one option per spell — {} ignored (two options need Sorcery "
                 "Incarnate: a level-7 Sorcerer with Innate Sorcery active)",
                 metamagicName(requested[1]));
            requested.pop_back();
        }

        for (MetamagicOption opt : requested) applyMetamagicOption(opt);
    }

    // Upcast damage/healing scaling: a spell cast from a slot above its base level rolls extra dice
    // (upcast_dice_bonus dice per level above base). Applied here to the local `sp` copy so every
    // resolution branch — and Chromatic Orb's leap-match check — sees the larger dice pool. The
    // extra dice are added to the spell's primary rolls: magic rolls, physical rolls, or healing
    // rolls. slot_level 0 = NPC / base-level cast → never scales.
    if (const int extra = upcastExtraDice(sp, action.slot_level); extra > 0) {
        addPrimaryDice(sp, extra, /*heal=*/true);   // the spell's primary rolls (magic, physical, or healing)
        log_("Upcast: {} cast at level {} (+{} dice)",
             sp.name, action.slot_level, extra);
    }

    // Cantrip scaling by character level: cantrip_dice_per_tier more dice at levels 5, 11 and 17,
    // on the same primary rolls the upcast block grows. Opt-in per spell, because monster
    // pseudo-spells (breath weapons, auras) are stored as level 0 too and must not scale.
    if (const int extra = cantripExtraDice(sp, caster_stats); extra > 0) {
        addPrimaryDice(sp, extra, /*heal=*/false);
        log_("Cantrip scaling: {} at character level {} (+{} dice)",
             sp.name, caster_stats.totalLevel(), extra);
    }

    // Concentration management: check if casting a concentration spell (a Call Lightning re-bolt is
    // the same spell's ongoing effect, not a new cast: concentration is kept).
    if (sp.requires_concentration && !action.rebolt) {
        Agent::Conditions cond = bm.getAgentConditions(action.caster_idx);
        if (cond.concentrating) {
            // Drop previous concentration
            result.concentration_replaced    = true;
            result.prev_concentration_spell  = cond.concentrating_on;
            cond.concentrating    = false;
            cond.concentrating_on = {};
            bm.setAgentConditions(action.caster_idx, cond);
            // Remove old spell's terrain when dropping concentration — its concentration terrain
            // only: a Passwall or a Fabricate bridge from the same caster is not tied to it.
            std::vector<int> conc_ids;
            for (const auto& eff : bm.activeTerrainEffects())
                if (eff.source_agent_idx == action.caster_idx && eff.requires_concentration)
                    conc_ids.push_back(eff.id);
            for (int tid : conc_ids) bm.removeTerrainEffect(tid);
        }
    }

    // Moving Sphere (Emanation): the area is centered on the caster, not an aimed point.
    const bool moving_sphere = emanation;
    int center_col = action.aoe_col;
    int center_row = action.aoe_row;
    if (moving_sphere) {
        center_col = caster_pa.origin.col;
        center_row = caster_pa.origin.row;
    }

    // The creatures the cast reaches (castBaseTargets / castFinalTargets, W3b3c: the forecast reads the
    // same list). Enhanced Necromancy (Grave Domain L17): one Channel Divinity use buys the same +1
    // target as Twinned. Paid only when it is eligible, not already covered by Twinned, and a second
    // target was actually supplied — so an unpaid request just drops the extra target.
    std::vector<int> targets = castBaseTargets(bm, action, sp);
    bool twinned = mmApplied(MetamagicTwinned);
    if ((sp.geometry == Spell::Single || sp.geometry == Spell::Multiple) &&
        action.enhanced_necromancy && !twinned && targets.size() > 1 &&
        canEnhancedNecromancy(caster_stats, sp, action.slot_level) &&
        spendResource(bm, action.caster_idx, "Channel Divinity", 1)) {
        twinned = true;
        log_("{}: Enhanced Necromancy — {} gains a second target (Channel Divinity)",
             agentName(bm, action.caster_idx), sp.name);
    }
    {
        CastTargetNotes notes;
        targets = castFinalTargets(bm, action, sp, std::move(targets), twinned, careful_set,
                                   mmApplied(MetamagicCareful), &notes);
        if (notes.share_companion >= 0)
            log_("Share Spells: {} also affects {}", sp.name, agentName(bm, notes.share_companion));
        if (!notes.sculpted.empty()) {
            std::string names;
            for (int t : notes.sculpted) names += (names.empty() ? "" : ", ") + agentName(bm, t);
            log_("Sculpt Spells: {} shapes {} around {}", agentName(bm, action.caster_idx), sp.name, names);
        }
    }

    // Check if caster is charmed and any target is the charmer
    if (caster_pa.agent->getConditions().charmed) {
        int charmer_idx = -1;
        for (const auto& cond : conditions_.all()) {
            if (cond.agent_idx == action.caster_idx &&
                cond.condition_name == "Charmed") {
                charmer_idx = cond.caster_idx;
                break;
            }
        }

        if (charmer_idx >= 0) {
            // Check if charmer is in the target list
            for (int tgt_idx : targets) {
                if (tgt_idx == charmer_idx) {
                    log_("Spell blocked: caster is charmed and cannot target the charmer with a damaging spell");
                    return result;  // Invalid (valid = false)
                }
            }
        }
    }

    // Beguiling Shot (D6): a Harm spell from the archer — damage or a forced save — ends the charm
    // its Beguiling Shot put on any creature it targets.
    if (sp.type == Spell::Harm)
        for (int tgt_idx : targets) endBeguilingCharm(bm, action.caster_idx, tgt_idx);

    bool any_conditions_applied = false;

    // Power Word Fortify / Mass Heal HP pool. `pool_remaining` is drawn down as each
    // affected creature takes its share across the per-target loop below; `pool_targets`
    // is the ally count used for the even Temporary-HP split (Fortify). Both are inert
    // (pool 0) for every ordinary Heal spell.
    int pool_remaining = sp.hp_pool;
    const int pool_targets = static_cast<int>(targets.size());

    // Life Domain rider context (Disciple of Life / Blessed Healer / Supreme Healing). The effective
    // slot level drives the bonus; a base-level cast (slot_level 0 / NPC) falls back to the spell level.
    const int  heal_slot          = action.slot_level > 0 ? action.slot_level : sp.level;
    const bool life_supreme_heal  = lifeSupremeHealing(caster_stats);
    const int  life_disciple_heal = discipleOfLifeBonus(caster_stats, heal_slot);
    bool       life_healed_other  = false;  // a creature other than the caster was healed → Blessed Healer

    // Chromatic Orb leap counter. When two or more of the orb's damage d8s show the same
    // number on a hit, the orb leaps to a new creature within 30 ft (a fresh attack + damage
    // roll). The leap target is appended to `targets` below, so the normal loop resolves it.
    // At base level the orb may leap only once; cast with a level-2+ slot it can keep leaping.
    int chromatic_leaps_done = 0;

    // TASK D: Radiant Soul (Celestial L6): does this spell deal Radiant(8) or Fire(2) damage?
    // Computed once per cast; the +CHA bonus below applies to the first damaged target this turn.
    bool spell_radiant_or_fire = false;
    for (const auto& rinfo : sp.magic_damage_rolls)
        if (rinfo.type == 8 || rinfo.type == 2) { spell_radiant_or_fire = true; break; }
    if (!spell_radiant_or_fire)
        for (const auto& rinfo : sp.physical_damage_rolls)
            if (rinfo.type == 8 || rinfo.type == 2) { spell_radiant_or_fire = true; break; }

    // ── Evoker (Wizard) subclass features ─────────────────────────────────────
    const bool is_evoker = caster_stats.hasClass(Wizard) &&
                           caster_stats.wizard_subclass == EvokerPath;
    const int int_mod = abilityMod(caster_stats.intel);
    // Empowered Evocation (L10): add INT mod to ONE damage roll of a Wizard Evocation spell you
    // cast. A fresh executeSpell call is a fresh cast, so this local flag gives exactly-once-per-cast
    // semantics; empowerEvocation() consumes it on the first magic damage roll (works for AoE shared
    // rolls, single/save targets, and multi-beam spells alike).
    bool empowered_evoc_available = freshEvocationAvailable(caster_stats, sp);
    auto empowerEvocation = [&](int base) -> int {
        if (!empowered_evoc_available) return base;
        empowered_evoc_available = false;
        log_("Empowered Evocation: +{} damage (INT mod)", int_mod);
        return base + int_mod;
    };
    // Potent Cantrip (L3): a creature that succeeds on the save — or that the attack roll misses —
    // still takes half the cantrip's damage. The Save branch already halves on a success; the extra
    // work is dealing half on a *missed* attack cantrip (handled in the AttackRoll branch below).
    const bool potent_cantrip = potentCantrip(caster_stats, sp);
    // Does a successful save still take half? Not for a save cantrip (bar Potent Cantrip) or an
    // all-or-nothing spell, which zero the damage on a success below. Gates Interpose Shield (D4).
    const bool dex_half_on_success = !saveZeroesDamage(caster_stats, sp);
    // Overchannel (L14): deal maximum damage with a damaging Wizard spell of effective level 1–5.
    // First use per Long Rest is free; later uses inflict escalating Necrotic self-damage (applied
    // after the spell resolves, below). Honored only for a genuine Evoker L14+ damaging spell.
    const int overchannel_level = std::max(sp.level, action.slot_level);
    const bool overchannel_active = action.overchannel && is_evoker &&
                                    caster_stats.classLevel(CharacterClass::Wizard) >= 14 && sp.type == Spell::Harm &&
                                    overchannel_level >= 1 && overchannel_level <= 5;
    ctx_.force_max_damage_ = overchannel_active;

    // Draconic Elemental Affinity (L6): +CHA mod to first damage roll of matching type this turn.
    // Local flag prevents double-application across multiple targets of the same AoE.
    // The per-turn gate (draconic_affinity_used_this_turn) is read once and persisted on first apply.
    bool draconic_affinity_available = freshAffinityAvailable(caster_stats);

    // AoE damage spells (Fireball, etc.) make ONE damage roll for the whole area; every
    // creature in the area takes that same rolled total — full on a failed save, half on a
    // success. RAW the caster does NOT re-roll the damage separately for each target. Pre-roll
    // the shared dice once here and reuse the per-type base damage for every target below; only
    // the target's own resistance multiplier and the half-on-save reduction differ per target.
    // Single-target and multi-beam spells (Magic Missile, Eldritch Blast, Scorching Ray) are not
    // area spells and keep their own per-target/per-beam rolls.
    const bool aoe_geometry = (sp.geometry != Spell::Single && sp.geometry != Spell::Multiple);
    const bool shared_damage_roll =
        aoe_geometry && sp.type == Spell::Harm &&
        (sp.attack_type == Spell::Save || sp.attack_type == Spell::Automatic);
    std::vector<int> shared_dice;        // dice faces (reused for every target's display)
    std::vector<int> shared_magic_base;  // base damage per magic_damage_rolls entry (pre-mult/halving)
    std::vector<int> shared_phys_base;   // base damage per physical_damage_rolls entry
    if (shared_damage_roll) {
        // The encounter record (Step 5d): the area's one damage roll, for every target it reaches.
        RecRollScope rec_shared(*ctx_.rec_, "damage", action.caster_idx, -1, sp.name);
        int empower_budget = mmApplied(MetamagicEmpowered) ? std::max(1, cha_mod) : 0;
        // The area's dice (L11): no target, so no multiplier yet.
        const SpellDamageSpec ds = buildSpellDamageSpec(bm, sp, caster_stats, nullptr, -1, SpellDamageMode::Save,
                                                        false, draconic_affinity_available,
                                                        empowered_evoc_available);
        for (const SpellDamageGroup& g : ds.groups) {
            if (!g.magic) {
                int type_damage = rollDamageDice(g.num_dice, g.die_size, shared_dice, false, &empower_budget);
                type_damage += g.bonus;
                shared_phys_base.push_back(type_damage);
                continue;
            }
            int type_damage = rollSpellTypeDamage(caster_stats, static_cast<MagicDamage_t>(g.type), g.num_dice,
                                                  g.die_size, shared_dice, true, &empower_budget);
            type_damage += g.bonus;
            type_damage += spendAffinity(bm, action.caster_idx, g, draconic_affinity_available);
            if (g.evocation) type_damage = empowerEvocation(type_damage);  // Empowered Evocation: +INT to one roll
            shared_magic_base.push_back(type_damage);
        }
    }

    // Index-based: the loop may append leap targets (Chromatic Orb) to `targets`, and
    // re-reading targets.size() each iteration lets those new targets be resolved too.
    for (std::size_t ti = 0; ti < targets.size(); ++ti) {
        int tgt_idx = targets[ti];
        if (tgt_idx < 0 || tgt_idx >= static_cast<int>(agents.size())) continue;
        RecActScope rec_tact(*ctx_.rec_, action.caster_idx, tgt_idx);   // Step 5d: this target

        // Two-way seal (Forcecage Box, or Untouchable): nothing crosses between the two sides — a
        // spell or its area has no effect on a target on the other side. Covers both directions and
        // every geometry (single, multi, AoE) at the point effects are applied.
        if (sealedApart(bm, action.caster_idx, tgt_idx)) {
            log_("{} is unaffected by {} — {}.", agentName(bm, tgt_idx), sp.name,
                 rules::sealReason(bm.getAgentConditions(action.caster_idx), bm.getAgentConditions(tgt_idx)));
            continue;
        }
        // Globe of Invulnerability (SP6): a spell of level ≤ 5 (+ upcast) cast from outside the
        // barrier has no effect on anything inside it.
        if (rules::globeShields(bm, action.caster_idx, tgt_idx, std::max(action.slot_level, sp.level))) {
            log_("{} is unaffected by {} — Globe of Invulnerability.", agentName(bm, tgt_idx), sp.name);
            continue;
        }
        // T7.1 target gates: Psychic Scream spares a creature of INT 2 or lower, Wail of the
        // Banshee one that can't hear.
        if (sp.min_target_int > 0 &&
            bm.getAgentStats(tgt_idx).intel < sp.min_target_int) {
            log_("{} is unaffected by {} — Intelligence {} is too low.", agentName(bm, tgt_idx),
                 sp.name, bm.getAgentStats(tgt_idx).intel);
            continue;
        }
        if (sp.requires_hearing && bm.getAgentConditions(tgt_idx).deafened) {
            log_("{} is unaffected by {} — it can't hear.", agentName(bm, tgt_idx), sp.name);
            continue;
        }

        Agent::Stats tgt_stats = bm.getAgentStats(tgt_idx);
        SpellTargetResult tr;
        tr.target_idx = tgt_idx;
        tr.hp_before  = tgt_stats.hp_cur;
        // Power Word Kill: set when this target is reduced to 0 outright by the HP-threshold
        // instant-kill below, so the post-switch knockout handler grants true death (no death saves).
        bool instakilled = false;

        // Immunity to Magic Missile: the Shield spell, or Wild Magic band 2 (spectral shield).
        if (sp.name == "Magic Missile" && (tgt_stats.shield_active || tgt_stats.wild_magic_shield_turns > 0)) {
            tr.hp_after = tgt_stats.hp_cur;
            tr.log_message = agentName(bm, tgt_idx) + " is immune to Magic Missile ("
                           + (tgt_stats.shield_active ? "Shield" : "spectral shield") + ")";
            log_("{}", tr.log_message);
            result.target_results.push_back(tr);
            continue;
        }

        // Booming Blade: a melee weapon attack against a creature within 5 ft, run through the full
        // weapon-attack pipeline (executeAction: advantage, Sneak Attack, riders, defender reactions,
        // and the damage itself), so the "target suffers the weapon attack's normal effects". On a hit
        // the target also takes the cantrip's scaling Thunder dice (L5+), then is sheathed until the
        // start of the caster's next turn: a delayed-effect condition that moveAgent/jumpAgent detonate
        // for (tier+1)d8 Thunder when it willingly moves. Self-contained — it skips the post-switch
        // damage handling, which executeAction has already done for the weapon damage.
        if (sp.name == "Booming Blade") {
            const PlacedAgent& tgt_pa = agents[static_cast<std::size_t>(tgt_idx)];
            const int csz = caster_pa.agent->getSize(), tsz = tgt_pa.agent->getSize();
            const int gap = std::max(
                std::max({caster_pa.origin.col - (tgt_pa.origin.col + tsz - 1),
                          tgt_pa.origin.col - (caster_pa.origin.col + csz - 1), 0}),
                std::max({caster_pa.origin.row - (tgt_pa.origin.row + tsz - 1),
                          tgt_pa.origin.row - (caster_pa.origin.row + csz - 1), 0}));
            int widx = -1;
            for (std::size_t wi = 0; wi < caster_pa.weapons.size(); ++wi) {
                const Weapon& w = caster_pa.weapons[wi];
                if (w.type == WeaponType::Melee &&
                    (!w.physicalDamageRolls.empty() || w.damage_dice_count > 0)) {
                    widx = static_cast<int>(wi);
                    break;
                }
            }
            tr.hp_after = tgt_stats.hp_cur;
            if (gap > 1) {
                tr.log_message = agentName(bm, tgt_idx) + " is not within 5 ft — Booming Blade fails";
            } else if (widx < 0) {
                tr.log_message = agentName(bm, action.caster_idx) + " has no melee weapon — Booming Blade fails";
            } else {
                Attack atk;
                atk.attacker_idx = action.caster_idx;
                atk.target_idx   = tgt_idx;
                atk.weapon_idx   = widx;
                const AttackResult ar = executeAction(bm, atk);
                tgt_stats      = bm.getAgentStats(tgt_idx);   // executeAction applied the weapon damage
                tr.d20         = ar.d20;
                tr.attack_mod  = ar.attack_mod;
                tr.total_roll  = ar.total_roll;
                tr.target_ac   = ar.target_ac;
                tr.critical    = ar.critical;
                tr.hit         = ar.valid && ar.hit;
                tr.total_damage = ar.valid && ar.hit ? ar.total_damage : 0;

                // Cantrip scaling by character level: +1d8 Thunder on hit at 5, 2d8 at 11, 3d8 at 17;
                // the movement detonation is one die more (1d8 → 2d8 → 3d8 → 4d8).
                const int tier = rules::cantripTier(caster_stats);
                int thunder = 0;
                if (tr.hit && tier > 0 && tgt_stats.hp_cur > 0) {
                    RecRollScope rec_bb(*ctx_.rec_, "damage", action.caster_idx, tgt_idx, "Booming Blade");   // Step 5d
                    const int ndice = tr.critical ? tier * 2 : tier;
                    int rolled = 0;
                    for (int i = 0; i < ndice; ++i) {
                        const int d = roll(8);
                        tr.dice_results.push_back(d);
                        rolled += d;
                    }
                    thunder = static_cast<int>(static_cast<float>(rolled) *
                        effectiveMagicDamageMult(caster_stats, tgt_stats, Thunder, true, &bm, tgt_idx));
                    thunder = spellDamageWards(bm, action.caster_idx, tgt_idx, tgt_stats, std::max(0, thunder));
                    const int overflow = std::max(0, thunder - tgt_stats.temp_hp);
                    tgt_stats.temp_hp  = std::max(0, tgt_stats.temp_hp - thunder);
                    tgt_stats.hp_cur   = std::max(0, tgt_stats.hp_cur - overflow);
                    bm.setAgentStats(tgt_idx, tgt_stats);
                    tr.total_damage += thunder;
                    log_("Booming Blade: +{}d8 Thunder on the hit = {} dmg", ndice, thunder);
                    if (thunder > 0) {
                        if (checkConcentrationOnDamage(bm, tgt_idx, thunder, action.caster_idx)) {
                            tr.concentration_checked = true;
                            tr.concentration_lost    = true;
                        }
                        processDamageTaken(bm, tgt_idx, thunder, magicTypeBit(Thunder));
                        if (tgt_stats.hp_cur <= 0) {
                            Agent::Conditions tc = bm.getAgentConditions(tgt_idx);
                            if (!tc.unconscious && !tc.dead) {
                                applyUnconscious(bm, tgt_idx);
                                grantDarkOnesBlessing(bm, tgt_idx, action.caster_idx);
                            }
                        }
                    }
                }

                // Sheathe a target that is still standing. Replaces any earlier sheath from this
                // caster (a re-cast refreshes it rather than stacking two detonations).
                if (tr.hit && tgt_stats.hp_cur > 0) {
                    std::vector<int> stale;
                    for (const auto& ac : conditions_.all())
                        if (ac.agent_idx == tgt_idx && ac.caster_idx == action.caster_idx &&
                            ac.condition_name == "BoomingBlade")
                            stale.push_back(ac.condition_id);
                    for (int cid : stale) removeAgentCondition(bm, cid);

                    ActiveAgentCondition c;
                    c.agent_idx           = tgt_idx;
                    c.caster_idx          = action.caster_idx;
                    c.spell_idx           = action.spell_idx;
                    c.condition_name      = "BoomingBlade";
                    c.turns_remaining     = 1;    // ticked off as the caster's next turn begins
                    c.save_repeat_turns   = -1;   // no repeated save
                    c.delayed_trigger     = true;
                    c.delay_dice          = tier + 1;
                    c.delay_die_size      = 8;
                    c.delay_damage_type   = Thunder;
                    c.delay_requires_save = false;
                    c.delay_label         = "Booming Blade";
                    (void)addAgentCondition(bm, c);
                    log_("Booming Blade: {} is sheathed in booming energy ({}d8 Thunder if it moves)",
                         agentName(bm, tgt_idx), tier + 1);
                }

                tgt_stats      = bm.getAgentStats(tgt_idx);
                tr.hp_after    = tgt_stats.hp_cur;
                tr.target_down = (tgt_stats.hp_cur <= 0);
                if (!ar.valid)
                    tr.log_message = "the attack could not be made";
                else if (!tr.hit)
                    tr.log_message = std::format("miss (roll {} {:+} = {} vs AC {})",
                                                 tr.d20, tr.total_roll - tr.d20, tr.total_roll, tr.target_ac);
                else
                    tr.log_message = std::format("HIT (roll {} {:+} = {} vs AC {}){} {} dmg{}{}",
                                                 tr.d20, tr.total_roll - tr.d20, tr.total_roll, tr.target_ac,
                                                 tr.critical ? " CRIT!" : "", tr.total_damage,
                                                 thunder > 0 ? std::format(" (incl. {} Thunder)", thunder) : "",
                                                 tr.target_down ? " — DOWN" : " — sheathed");
            }
            log_("Booming Blade: {}", tr.log_message);
            result.target_results.push_back(tr);
            continue;
        }

        // Sanctuary ward: a damaging (Harm) spell aimed at a warded enemy forces the caster to
        // make a WIS save or lose the spell against that target (RAW: areas of effect are NOT
        // blocked — only directly-targeted Single/Multiple Harm spells gate here).
        if (sp.type == Spell::Harm &&
            (sp.geometry == Spell::Single || sp.geometry == Spell::Multiple) &&
            !areAllies(bm, action.caster_idx, tgt_idx)) {
            Agent::Conditions wcond = bm.getAgentConditions(tgt_idx);
            if (wcond.sanctuary_active) {
                RecRollScope rec_sv(*ctx_.rec_, "save", action.caster_idx, tgt_idx, "Sanctuary");   // Step 5d
                rec_sv.ability("WIS");
                int d20   = roll(20);
                int wmod  = saveModFor(bm, action.caster_idx, SaveWis);
                int total = d20 + wmod;
                rec_sv.d20(total, wcond.sanctuary_dc, total >= wcond.sanctuary_dc ? "success" : "fail", false, d20 == 1);
                if (total < wcond.sanctuary_dc) {
                    tr.hp_after    = tgt_stats.hp_cur;
                    tr.log_message = agentName(bm, action.caster_idx) + " fails the Sanctuary WIS save ("
                                   + std::to_string(d20) + "+" + std::to_string(wmod) + "="
                                   + std::to_string(total) + " vs DC " + std::to_string(wcond.sanctuary_dc)
                                   + ") — the spell can't target " + agentName(bm, tgt_idx);
                    log_("{}", tr.log_message);
                    result.target_results.push_back(tr);
                    continue;
                }
                log_("{} succeeds the Sanctuary WIS save ({}+{}={} vs DC {}) — may target {}",
                     agentName(bm, action.caster_idx), d20, wmod, total, wcond.sanctuary_dc,
                     agentName(bm, tgt_idx));
            }
        }

        // Power Word Kill / Wail of the Banshee: a creature at or below the HP threshold dies
        // outright — no save, no damage roll. Above it the spell resolves normally (PWK's 12d12,
        // Wail's CON save). Reduce it to 0 here and let the post-switch knockout handler take it
        // down; `instakilled` upgrades that to true death (no death saves) and skips the riders.
        const bool instakill_now = sp.type == Spell::Harm && sp.instant_kill_threshold > 0 &&
                                   tr.hp_before > 0 && tr.hp_before <= sp.instant_kill_threshold;
        if (instakill_now) {
            instakilled       = true;
            tr.hit            = true;
            tr.total_damage   = tr.hp_before;
            tgt_stats.temp_hp = 0;
            tgt_stats.hp_cur  = 0;
            log_("{}: {} has {} HP (<= {}) — dies instantly", sp.name,
                 agentName(bm, tgt_idx), tr.hp_before, sp.instant_kill_threshold);
        } else
        // Help spells (e.g. Sanctuary) neither heal nor damage — they only apply their
        // conditions (handled after this switch). Mark a "hit" so condition application proceeds.
        if (sp.type == Spell::Help) {
            tr.hit = true;
        } else
        switch (sp.attack_type) {

        case Spell::AttackRoll: {
            // Roll the to-hit. A GUI single-target attack spell pre-rolled it in advanceCast and may
            // have opened an OnHit Shield window already (the +5 AC / negation is baked into the stored
            // SpellToHit) — consume that same roll so the player's outcome is what lands. Otherwise roll
            // now and offer the inline defender Shield (auto/RL via decider_, or auto-take for GUI
            // multi-beam attack spells, which have no per-beam decision cursor yet).
            SpellToHit th;
            if (castActive() && topCast().has_preroll &&
                tgt_idx == topCast().preroll_target) {
                th = topCast().preroll;
            } else {
                // rollSpellAttack only reads Seeking, so hand it the applied Seeking (if any) —
                // with two options in play, Seeking can sit in either slot.
                th = rollSpellAttack(bm, action, tgt_idx,
                                     mmApplied(MetamagicSeeking) ? MetamagicSeeking : MetamagicNone);
                if (maybeDefenderShieldInlineSpell(bm, action, tgt_idx, th))
                    tgt_stats = bm.getAgentStats(tgt_idx);   // Shield mutated the target's slot/AC
            }
            tr.d20        = th.d20;
            tr.attack_mod = th.attack_mod;
            tr.total_roll = th.total_roll;
            tr.target_ac  = th.target_ac;
            tr.critical   = th.critical;
            tr.hit        = th.hit;

            if (tr.hit) {
                std::vector<int> dice;
                int dmg = 0;
                // Empowered Spell: per-target reroll budget of CHA mod damage dice (0 = inactive).
                int empower_budget = mmApplied(MetamagicEmpowered) ? std::max(1, cha_mod) : 0;

                if (sp.type == Spell::Heal) {
                    // Healing spell: roll healing_type dice + add spellcasting ability modifier
                    int n_dice = sp.healing_type.num_dice;
                    int die_size = sp.healing_type.die_size;
                    RecRollScope rec_heal(*ctx_.rec_, "healing", action.caster_idx, tgt_idx, sp.name);   // Step 5d
                    for (int i = 0; i < n_dice; ++i) {
                        int d = (life_supreme_heal || graveCircleOfMortality(caster_stats, tgt_stats)) ? die_size : roll(die_size);
                        dice.push_back(d);
                        dmg += d;
                    }
                    dmg += sp.healing_type.bonus;
                    // Add spellcasting ability modifier
                    int ability_score = 10;  // default
                    if (caster_stats.spellcasting_ability == 0) ability_score = caster_stats.str;
                    else if (caster_stats.spellcasting_ability == 1) ability_score = caster_stats.dex;
                    else if (caster_stats.spellcasting_ability == 2) ability_score = caster_stats.con;
                    else if (caster_stats.spellcasting_ability == 3) ability_score = caster_stats.intel;
                    else if (caster_stats.spellcasting_ability == 4) ability_score = caster_stats.wis;
                    else if (caster_stats.spellcasting_ability == 5) ability_score = caster_stats.cha;
                    int ability_mod = abilityMod(ability_score);
                    dmg += ability_mod;
                    if (life_disciple_heal > 0) {
                        dmg += life_disciple_heal;  // Disciple of Life
                        log_("Disciple of Life: +{} HP", life_disciple_heal);
                    }
                    log_("[HEAL] Rolled {}d{} = {} + bonus {} + ability mod {} = total {}",
                         n_dice, die_size, std::accumulate(dice.begin(), dice.end(), 0),
                         sp.healing_type.bonus, ability_mod, dmg);
                } else if ( sp.type == Spell::Harm ) {
                    // Damage spell: roll per-damage-type damage and apply target's multipliers. The
                    // dice, bonus and multipliers are the spec's (L11).
                    const SpellDamageSpec ds = buildSpellDamageSpec(bm, sp, caster_stats, &tgt_stats, tgt_idx,
                                                                    SpellDamageMode::AttackHit, tr.critical,
                                                                    draconic_affinity_available,
                                                                    empowered_evoc_available);
                    for (const SpellDamageGroup& g : ds.groups) {
                        if (!g.magic) {
                            int type_damage = rollDamageDice(g.num_dice, g.die_size, dice, false, &empower_budget);
                            type_damage += g.bonus;
                            dmg += static_cast<int>(static_cast<float>(type_damage) * g.mult);
                            continue;
                        }
                        // Elemental Adept: treat a 1 as a 2 on the caster's chosen elements (spells).
                        const std::size_t first_die = dice.size();
                        int type_damage = rollSpellTypeDamage(caster_stats, static_cast<MagicDamage_t>(g.type), g.num_dice,
                                                              g.die_size, dice, true, &empower_budget);
                        if (g.burst)
                            type_damage += sorcerousBurstBonusDice(caster_stats, static_cast<MagicDamage_t>(g.type), dice, first_die);
                        type_damage += g.bonus;
                        type_damage += spendAffinity(bm, action.caster_idx, g, draconic_affinity_available);
                        if (g.evocation) type_damage = empowerEvocation(type_damage);  // Empowered Evocation: +INT to one roll
                        // Resistance/vuln/immunity multiplier — Elemental Adept / Poisoner lift the
                        // caster-relevant Resistance to 1.0.
                        const int modified_damage = static_cast<int>(static_cast<float>(type_damage) * g.mult);
                        log_("[DAMAGE] Spell attack: type={} base={} mult={} result={}", g.type, type_damage, g.mult, modified_damage);
                        dmg += modified_damage;
                    }

                    // Agonizing Blast: add CHA modifier to each Eldritch Blast beam's damage.
                    if (ds.flat_unscaled > 0) {
                        dmg += ds.flat_unscaled;
                        log_("Agonizing Blast: +{} damage", ds.flat_unscaled);
                    }
                }

                tr.dice_results = dice;

                if (sp.type == Spell::Heal) {
                    tr.total_healing = tgt_stats.cant_heal ? 0 : std::max(0, dmg);   // Chill Touch, …
                    tgt_stats.hp_cur = std::min(tgt_stats.hp_max,
                                                tgt_stats.hp_cur + tr.total_healing);
                } else if  (sp.type == Spell::Harm) {
                    tr.total_damage  = std::max(0, dmg);
                    // Bastion of Law ward (Clockwork L6) soaks damage before temp HP.
                    tr.total_damage  = spellDamageWards(bm, action.caster_idx, tgt_idx, tgt_stats, tr.total_damage);
                    // Temporary HP absorbs damage first, then overflow damages hp_cur
                    int overflow = std::max(0, tr.total_damage - tgt_stats.temp_hp);
                    tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - tr.total_damage);
                    tgt_stats.hp_cur = std::max(0, tgt_stats.hp_cur - overflow);
                }

                // Chromatic Orb: if two or more of the damage d8s show the same number, the orb
                // leaps to a different creature within 30 ft of this target, with its own attack
                // roll and damage roll. Appending the chosen creature to `targets` lets the loop
                // resolve the leap exactly like a normal target (fresh to-hit + damage). At base
                // level the orb leaps at most once; a level-2+ slot lets it keep leaping (a fresh
                // match each hop). The next target is auto-picked: the nearest not-yet-targeted
                // enemy within 30 ft (the "different creature of your choice" — a sane caster aims
                // at a foe). Match is checked on `dice` (the d8 results just rolled for this hit).
                if (sp.name == "Chromatic Orb") {
                    const bool upcast   = action.slot_level >= 2;
                    const bool may_leap = (chromatic_leaps_done == 0) || upcast;
                    bool matched = false;
                    for (std::size_t a = 0; a < dice.size() && !matched; ++a)
                        for (std::size_t b = a + 1; b < dice.size(); ++b)
                            if (dice[a] == dice[b]) { matched = true; break; }
                    // Debug: surface the exact d8 faces rolled and whether they produced a
                    // leap-triggering match (the orb leaps only on two-or-more matching dice).
                    std::string face_str;
                    for (std::size_t k = 0; k < dice.size(); ++k)
                        face_str += (k ? "," : "") + std::to_string(dice[k]);
                    log_("[CHROMATIC ORB] d8s rolled: [{}] ({} dice) — match={}, may_leap={} (slot_level={})",
                         face_str, dice.size(), matched ? "YES" : "no",
                         may_leap ? "yes" : "no", action.slot_level);
                    if (may_leap && matched && chromatic_leaps_done < 20) {
                        const PlacedAgent& from_pa = agents[static_cast<std::size_t>(tgt_idx)];
                        // A creature is a legal leap target if it's a living non-ally that hasn't
                        // already been hit and sits within 30 ft of the creature we're leaping from.
                        auto eligible = [&](int cand) -> int {  // returns hop distance in cells, or -1
                            if (cand < 0 || cand >= static_cast<int>(agents.size())) return -1;
                            if (cand == action.caster_idx) return -1;
                            if (std::find(targets.begin(), targets.end(), cand) != targets.end()) return -1;
                            if (areAllies(bm, action.caster_idx, cand)) return -1;
                            if (bm.getAgentStats(cand).hp_cur <= 0) return -1;
                            const PlacedAgent& cpa = agents[static_cast<std::size_t>(cand)];
                            int d = footprintDistance(from_pa.origin, from_pa.agent->getSize(),
                                                      cpa.origin, cpa.agent->getSize());
                            return (d * 5 <= 30) ? d : -1;
                        };
                        int leap_to = -1, best = 999;
                        // Player's chosen chain takes priority: the pick earmarked for this hop, if legal.
                        if (chromatic_leaps_done < static_cast<int>(action.chromatic_leap_targets.size())) {
                            int pick = action.chromatic_leap_targets[static_cast<std::size_t>(chromatic_leaps_done)];
                            int d = eligible(pick);
                            if (d >= 0) { leap_to = pick; best = d; }
                        }
                        // Otherwise (no/invalid pick) auto-select the nearest eligible enemy.
                        if (leap_to < 0) {
                            for (int cand = 0; cand < static_cast<int>(agents.size()); ++cand) {
                                int d = eligible(cand);
                                if (d >= 0 && d < best) { best = d; leap_to = cand; }
                            }
                        }
                        if (leap_to >= 0) {
                            targets.push_back(leap_to);
                            ++chromatic_leaps_done;
                            log_("Chromatic Orb leaps to {} ({} ft away — matching d8s)",
                                 agentName(bm, leap_to), best * 5);
                        } else {
                            log_("Chromatic Orb's d8s match but no creature is within 30 ft to leap to");
                        }
                    }
                }
            } else if (potent_cantrip && sp.type == Spell::Harm) {
                // Potent Cantrip (Evoker L3): a missed attack-roll cantrip still deals HALF its
                // damage (no crit, and no additional effect — conditions ride only on a hit). Roll
                // the cantrip's damage, halve it, and apply it just like a hit.
                std::vector<int> dice;
                int dmg = 0;
                const SpellDamageSpec ds = buildSpellDamageSpec(bm, sp, caster_stats, &tgt_stats, tgt_idx,
                                                                SpellDamageMode::AttackMiss, false,
                                                                false, empowered_evoc_available);
                for (const SpellDamageGroup& g : ds.groups) {
                    if (!g.magic) {
                        int type_damage = rollDamageDice(g.num_dice, g.die_size, dice, false, nullptr);
                        type_damage += g.bonus;
                        dmg += static_cast<int>(static_cast<float>(type_damage) * g.mult);
                        continue;
                    }
                    const std::size_t first_die = dice.size();
                    int type_damage = rollSpellTypeDamage(caster_stats, static_cast<MagicDamage_t>(g.type), g.num_dice,
                                                          g.die_size, dice, true, nullptr);
                    if (g.burst)
                        type_damage += sorcerousBurstBonusDice(caster_stats, static_cast<MagicDamage_t>(g.type), dice, first_die);
                    type_damage += g.bonus;
                    if (g.evocation) type_damage = empowerEvocation(type_damage);  // Empowered Evocation still applies
                    dmg += static_cast<int>(static_cast<float>(type_damage) * g.mult);
                }
                dmg /= 2;  // half on a miss
                tr.dice_results = dice;
                tr.total_damage = std::max(0, dmg);
                tr.total_damage = spellDamageWards(bm, action.caster_idx, tgt_idx, tgt_stats, tr.total_damage);
                int overflow = std::max(0, tr.total_damage - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - tr.total_damage);
                tgt_stats.hp_cur = std::max(0, tgt_stats.hp_cur - overflow);
                log_("Potent Cantrip: {} still takes {} damage despite the miss",
                     agentName(bm, tgt_idx), tr.total_damage);
            }

            // Generate log message
            std::string crit_str = tr.critical ? " CRIT!" : "";
            std::string result_str = tr.total_healing ? "HEAL" : (tr.total_damage > 0 ? "HIT" : "HIT");
            std::string damage_str = std::to_string(tr.total_healing ? tr.total_healing : tr.total_damage);
            std::string down_str = tr.target_down ? " — DOWN" : "";

            if (tr.hit) {
                tr.log_message = "HIT (roll " + std::to_string(tr.d20) + " + " + std::to_string(tr.attack_mod)
                    + " = " + std::to_string(tr.total_roll) + " vs AC " + std::to_string(tr.target_ac) + ")"
                    + crit_str + " " + damage_str + down_str;
            } else {
                tr.log_message = "miss (roll " + std::to_string(tr.d20) + " + " + std::to_string(tr.attack_mod)
                    + " = " + std::to_string(tr.total_roll) + " vs AC " + std::to_string(tr.target_ac) + ")";
            }
            break;
        }

        case Spell::Save: {
            // Consume a pre-rolled save when one exists: the OnSaveFail window (advanceCast)
            // pre-rolls every target's save for a directly-targeted Save spell and may
            // have rerolled it (Countercharm / Indomitable). Otherwise roll it now via rollSpellSave, which
            // reproduces the same adv/dis + auto-fail logic AND consumes the Eldritch Strike tag exactly
            // once (the preroll REPLACES this roll, never both). Direct executeSpell callers (zones/NPC)
            // have no in-flight cast → has_save_preroll is false → they roll inline as before.
            SpellSave ss;
            if (castActive() && topCast().has_save_preroll) {
                for (const auto& p : topCast().save_prerolls)
                    if (p.target_idx == tgt_idx) { ss = p; break; }
            }
            // rollSpellSave only reads Heightened, so hand it the applied Heightened (if any) —
            // with two options in play, Heightened can sit in either slot.
            if (ss.target_idx < 0)
                ss = rollSpellSave(bm, action, tgt_idx,
                                   mmApplied(MetamagicHeightened) ? MetamagicHeightened : MetamagicNone);
            tr.save_d20 = ss.d20;
            tr.save_mod = ss.save_mod + ss.bonus;   // ability + prof + auras (+ any reaction bonus)
            tr.save_dc  = ss.dc;
            tr.saved    = ss.saved;

            std::vector<int> dice;
            int dmg = 0;
            // Empowered Spell: per-target reroll budget of CHA mod damage dice (0 = inactive).
            int empower_budget = mmApplied(MetamagicEmpowered) ? std::max(1, cha_mod) : 0;

            if (sp.type == Spell::Heal) {
                // Healing spell: roll healing_type dice + add spellcasting ability modifier
                int n_dice = sp.healing_type.num_dice;
                int die_size = sp.healing_type.die_size;
                RecRollScope rec_heal(*ctx_.rec_, "healing", action.caster_idx, tgt_idx, sp.name);   // Step 5d
                for (int i = 0; i < n_dice; ++i) {
                    int d = (life_supreme_heal || graveCircleOfMortality(caster_stats, tgt_stats)) ? die_size : roll(die_size);
                    dice.push_back(d);
                    dmg += d;
                }
                dmg += sp.healing_type.bonus;
                // Add spellcasting ability modifier
                int ability_score = 10;  // default
                if (caster_stats.spellcasting_ability == 0) ability_score = caster_stats.str;
                else if (caster_stats.spellcasting_ability == 1) ability_score = caster_stats.dex;
                else if (caster_stats.spellcasting_ability == 2) ability_score = caster_stats.con;
                else if (caster_stats.spellcasting_ability == 3) ability_score = caster_stats.intel;
                else if (caster_stats.spellcasting_ability == 4) ability_score = caster_stats.wis;
                else if (caster_stats.spellcasting_ability == 5) ability_score = caster_stats.cha;
                int ability_mod = abilityMod(ability_score);
                dmg += ability_mod;
                if (life_disciple_heal > 0) {
                    dmg += life_disciple_heal;  // Disciple of Life
                    log_("Disciple of Life: +{} HP", life_disciple_heal);
                }
                log_("[HEAL] Rolled {}d{} = {} + bonus {} + ability mod {} = total {}",
                     n_dice, die_size, std::accumulate(dice.begin(), dice.end(), 0),
                     sp.healing_type.bonus, ability_mod, dmg);
            } else if (shared_damage_roll) {
                // AoE: reuse the single area-wide roll made before the loop. Only the target's
                // own resistance multiplier and the half-on-save reduction vary per target.
                dice = shared_dice;
                const SpellDamageSpec ds = buildSpellDamageSpec(bm, sp, caster_stats, &tgt_stats, tgt_idx,
                                                                SpellDamageMode::Save, false, false, false);
                std::size_t mi = 0, pi = 0;
                for (const SpellDamageGroup& g : ds.groups) {
                    const int base = g.magic ? shared_magic_base[mi++] : shared_phys_base[pi++];
                    int modified_damage = static_cast<int>(static_cast<float>(base) * g.mult);
                    if (tr.saved && ds.halve_on_save) modified_damage /= 2;
                    dmg += modified_damage;
                }

                // Rogue Evasion / Shield Master Interpose Shield on a DEX save (D4).
                if (sp.save_ability == SaveDex)
                    dmg = applyDexSaveForHalf(bm, tgt_idx, tr.saved, dmg, dex_half_on_success);
            } else {
                // Damage spell: roll per-damage-type damage and apply target's multipliers. The dice
                // (Toll the Dead's d12s included), bonus and multipliers are the spec's (L11).
                const SpellDamageSpec ds = buildSpellDamageSpec(bm, sp, caster_stats, &tgt_stats, tgt_idx,
                                                                SpellDamageMode::Save, false,
                                                                draconic_affinity_available,
                                                                empowered_evoc_available);
                // Toll the Dead: d12s instead of d8s when the target is missing any Hit Points.
                if (ds.toll_wounded)
                    log_("Toll the Dead: {} is wounded, d12s instead of d8s", agentName(bm, tgt_idx));
                for (const SpellDamageGroup& g : ds.groups) {
                    int type_damage = 0;
                    if (g.magic) {
                        // Elemental Adept: treat a 1 as a 2 on the caster's chosen elements (spells).
                        type_damage = rollSpellTypeDamage(caster_stats, static_cast<MagicDamage_t>(g.type), g.num_dice,
                                                          g.die_size, dice, true, &empower_budget);
                        type_damage += g.bonus;
                        type_damage += spendAffinity(bm, action.caster_idx, g, draconic_affinity_available);
                        if (g.evocation) type_damage = empowerEvocation(type_damage);  // Empowered Evocation: +INT to one roll
                    } else {
                        type_damage = rollDamageDice(g.num_dice, g.die_size, dice, false, &empower_budget);
                        type_damage += g.bonus;
                    }
                    // Resistance/vuln/immunity multiplier first, then half on a successful save.
                    int modified_damage = static_cast<int>(static_cast<float>(type_damage) * g.mult);
                    if (tr.saved && ds.halve_on_save) modified_damage /= 2;
                    dmg += modified_damage;
                }

                // Rogue Evasion / Shield Master Interpose Shield on a DEX save (D4). A successful
                // save already halved per-roll above; the helper takes it from there.
                if (sp.save_ability == SaveDex)
                    dmg = applyDexSaveForHalf(bm, tgt_idx, tr.saved, dmg, dex_half_on_success);
            }

            // A save cantrip deals no damage on a successful save (bar Potent Cantrip's half).
            // cantrip_dice_per_tier marks a real cantrip: monster level-0 breath weapons and
            // auras leave it at 0 and keep half on a save.
            // A level-0 feature paid from a resource (Breath Weapon) scales like a cantrip but
            // is not one: it keeps half on a save.
            // All or nothing (RAVENLOFT M8: Disruption) too. (saveZeroesDamage, shared with the spec.)
            if (sp.type == Spell::Harm && tr.saved && saveZeroesDamage(caster_stats, sp))
                dmg = 0;

            tr.dice_results = dice;

            if (sp.type == Spell::Heal) {
                tr.total_healing = tgt_stats.cant_heal ? 0 : std::max(0, dmg);   // Chill Touch, …
                tgt_stats.hp_cur = std::min(tgt_stats.hp_max,
                                            tgt_stats.hp_cur + tr.total_healing);
            } else {
                tr.total_damage  = std::max(0, dmg);
                // Bastion of Law ward (Clockwork L6) soaks damage before temp HP.
                tr.total_damage  = spellDamageWards(bm, action.caster_idx, tgt_idx, tgt_stats, tr.total_damage);
                // Temporary HP absorbs damage first, then overflow damages hp_cur
                int overflow = std::max(0, tr.total_damage - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - tr.total_damage);
                tgt_stats.hp_cur = std::max(0, tgt_stats.hp_cur - overflow);
            }
            break;
        }

        case Spell::Automatic:
        default: {
            // True Strike: make a weapon attack using spellcasting ability for attack and damage.
            if (sp.name == "True Strike") {
                tr.hp_before = tgt_stats.hp_cur;

                // Roll attack using spellcasting ability mod, not normal attack bonus
                std::optional<RecRollScope> rec_ts;   // the encounter record (Step 5d): the attack roll
                rec_ts.emplace(*ctx_.rec_, "attack", action.caster_idx, tgt_idx, "True Strike");
                int d20_val = roll(20);
                int mod = rules::spellAttackModFor(caster_pa, sp);   // item bonuses (RAVENLOFT M1)
                if (tgt_stats.blade_warded) {   // Blade Ward: -1d4 to attacks against the target
                    int ward_d4 = roll(4);
                    mod -= ward_d4;
                    log_("Blade Ward: -{} to True Strike against {}", ward_d4, agentName(bm, tgt_idx));
                }
                int total_roll = d20_val + mod;
                int target_ac = calculateAC(bm, tgt_idx);
                bool is_critical = (d20_val >= caster_stats.crit_threshold);
                tr.d20 = d20_val;
                tr.attack_mod = mod;
                tr.total_roll = total_roll;
                tr.target_ac = target_ac;
                tr.critical = is_critical;
                tr.hit = is_critical || (d20_val != 1 && total_roll >= target_ac);
                rec_ts->modifier("spell attack", mod);
                rec_ts->d20(total_roll, target_ac, tr.hit ? "hit" : "miss", is_critical, d20_val == 1);
                rec_ts.reset();
                RecRollScope rec_tsd(*ctx_.rec_, "damage", action.caster_idx, tgt_idx, "True Strike");

                if (tr.hit) {
                    // Get the caster's primary weapon for damage rolling
                    auto caster_weapons = bm.getAgentWeapons(action.caster_idx);
                    if (!caster_weapons.empty()) {
                        const Weapon& weapon = caster_weapons[0];

                        // Roll damage using weapon damage dice + spellcasting ability mod
                        int damage = 0;

                        // Use weapon's physical damage rolls if available, otherwise fall back to convenience fields
                        if (!weapon.physicalDamageRolls.empty()) {
                            const auto& dmg_roll = weapon.physicalDamageRolls[0];  // Primary damage type
                            const int num_dice = tr.critical ? dmg_roll.num_dice * 2 : dmg_roll.num_dice;
                            for (int i = 0; i < num_dice; ++i) {
                                int d = roll(dmg_roll.die_size);
                                tr.dice_results.push_back(d);
                                damage += d;
                            }

                            // Add spellcasting ability modifier (not weapon ability modifier)
                            int ability_score = 10;
                            if (caster_stats.spellcasting_ability == 0) ability_score = caster_stats.str;
                            else if (caster_stats.spellcasting_ability == 1) ability_score = caster_stats.dex;
                            else if (caster_stats.spellcasting_ability == 2) ability_score = caster_stats.con;
                            else if (caster_stats.spellcasting_ability == 3) ability_score = caster_stats.intel;
                            else if (caster_stats.spellcasting_ability == 4) ability_score = caster_stats.wis;
                            else if (caster_stats.spellcasting_ability == 5) ability_score = caster_stats.cha;
                            int ability_mod = abilityMod(ability_score);
                            damage += ability_mod;

                            // Apply the weapon's damage type multiplier
                            float multiplier = tgt_stats.physical_damage_multipliers[dmg_roll.type];
                            int modified_damage = static_cast<int>(static_cast<float>(damage) * multiplier);

                            tr.total_damage = std::max(0, modified_damage);
                        } else {
                            // Fallback: use convenience fields (damage_dice, damage_dice_count)
                            const int num_dice = tr.critical ? weapon.damage_dice_count * 2 : weapon.damage_dice_count;
                            for (int i = 0; i < num_dice; ++i) {
                                int d = roll(weapon.damage_dice);
                                tr.dice_results.push_back(d);
                                damage += d;
                            }

                            // Add spellcasting ability modifier (not weapon ability modifier)
                            int ability_score = 10;
                            if (caster_stats.spellcasting_ability == 0) ability_score = caster_stats.str;
                            else if (caster_stats.spellcasting_ability == 1) ability_score = caster_stats.dex;
                            else if (caster_stats.spellcasting_ability == 2) ability_score = caster_stats.con;
                            else if (caster_stats.spellcasting_ability == 3) ability_score = caster_stats.intel;
                            else if (caster_stats.spellcasting_ability == 4) ability_score = caster_stats.wis;
                            else if (caster_stats.spellcasting_ability == 5) ability_score = caster_stats.cha;
                            int ability_mod = abilityMod(ability_score);
                            damage += ability_mod;

                            // Default to Bludgeoning multiplier for convenience-field weapons
                            float multiplier = tgt_stats.physical_damage_multipliers[Bludgeoning];
                            int modified_damage = static_cast<int>(static_cast<float>(damage) * multiplier);

                            tr.total_damage = std::max(0, modified_damage);
                        }

                        // Cantrip scaling: +1d6 Radiant on the hit at character level 5, 2d6 at 11,
                        // 3d6 at 17 (doubled on a crit, like the weapon dice).
                        int radiant = 0;
                        const int ts_tier = rules::cantripTier(caster_stats);
                        if (ts_tier > 0) {
                            const int ndice = tr.critical ? ts_tier * 2 : ts_tier;
                            int rolled = 0;
                            for (int i = 0; i < ndice; ++i) {
                                const int d = roll(6);
                                tr.dice_results.push_back(d);
                                rolled += d;
                            }
                            radiant = std::max(0, static_cast<int>(static_cast<float>(rolled) *
                                effectiveMagicDamageMult(caster_stats, tgt_stats, Radiant, true, &bm, tgt_idx)));
                            tr.total_damage += radiant;
                            log_("True Strike: +{}d6 Radiant on the hit = {} dmg", ndice, radiant);
                        }

                        int overflow = std::max(0, tr.total_damage - tgt_stats.temp_hp);
                        tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - tr.total_damage);
                        tgt_stats.hp_cur = std::max(0, tgt_stats.hp_cur - overflow);

                        // Check if target is down
                        tr.target_down = (tgt_stats.hp_cur <= 0);

                        // Get spellcasting ability modifier for logging
                        int ability_score = 10;
                        if (caster_stats.spellcasting_ability == 0) ability_score = caster_stats.str;
                        else if (caster_stats.spellcasting_ability == 1) ability_score = caster_stats.dex;
                        else if (caster_stats.spellcasting_ability == 2) ability_score = caster_stats.con;
                        else if (caster_stats.spellcasting_ability == 3) ability_score = caster_stats.intel;
                        else if (caster_stats.spellcasting_ability == 4) ability_score = caster_stats.wis;
                        else if (caster_stats.spellcasting_ability == 5) ability_score = caster_stats.cha;
                        int ability_mod = abilityMod(ability_score);

                        // Build damage notation string (e.g., "1d8 + 3") for engine log
                        std::string damage_notation;
                        if (!weapon.physicalDamageRolls.empty()) {
                            const auto& dmg_roll = weapon.physicalDamageRolls[0];
                            damage_notation = std::to_string(tr.critical ? dmg_roll.num_dice * 2 : dmg_roll.num_dice) +
                                             "d" + std::to_string(dmg_roll.die_size);
                        } else {
                            damage_notation = std::to_string(tr.critical ? weapon.damage_dice_count * 2 : weapon.damage_dice_count) +
                                             "d" + std::to_string(weapon.damage_dice);
                        }

                        if (ability_mod >= 0) {
                            damage_notation += " + " + std::to_string(ability_mod);
                        } else {
                            damage_notation += " - " + std::to_string(-ability_mod);
                        }
                        if (ts_tier > 0)
                            damage_notation += " + " + std::to_string(tr.critical ? ts_tier * 2 : ts_tier) +
                                               "d6 Radiant (" + std::to_string(radiant) + ")";

                        // Build log message in the standard AttackRoll format (for GUI display)
                        std::string crit_str = tr.critical ? " CRIT!" : "";
                        std::string down_str = tr.target_down ? " — DOWN" : "";
                        tr.log_message = "HIT (roll " + std::to_string(d20_val) + " + " + std::to_string(mod)
                            + " = " + std::to_string(total_roll) + " vs AC " + std::to_string(target_ac) + ")"
                            + crit_str + " " + std::to_string(tr.total_damage) + down_str;

                        // Log detailed breakdown to engine log
                        log_("True Strike: {} attack roll ({} + {}) = {} vs AC {} — HIT",
                             agentName(bm, action.caster_idx), d20_val, mod, total_roll, target_ac);
                        log_("Damage: {} = {} dmg", damage_notation, tr.total_damage);
                    } else {
                        // No weapon equipped, treat as a miss
                        tr.hit = false;
                        log_("True Strike: {} has no equipped weapon", agentName(bm, action.caster_idx));
                    }
                } else {
                    tr.log_message = "miss (roll " + std::to_string(d20_val) + " + " +
                        std::to_string(mod) + " = " + std::to_string(total_roll) + " vs AC " +
                        std::to_string(target_ac) + ")";
                    log_("True Strike: {} {}", agentName(bm, action.caster_idx), tr.log_message);
                }

                // Store result - will be processed by post-switch code
                tr.hp_after = tgt_stats.hp_cur;
                bm.setAgentStats(tgt_idx, tgt_stats);
                break;  // Exit the attack-type switch, not the target loop
            }

            std::vector<int> dice;
            int total = 0;
            // Empowered Spell: per-target reroll budget of CHA mod damage dice (0 = inactive).
            int empower_budget = mmApplied(MetamagicEmpowered) ? std::max(1, cha_mod) : 0;

            if (sp.type == Spell::Heal && sp.heal_to_full) {
                // Power Word Heal: the target regains all its Hit Points.
                total = std::max(0, tgt_stats.hp_max - tgt_stats.hp_cur);
                log_("[POWER WORD HEAL] {} regains all HP (+{} to {})",
                     agentName(bm, tgt_idx), total, tgt_stats.hp_max);
            } else if (sp.type == Spell::Heal && sp.hp_pool > 0) {
                // Power Word Fortify / Mass Heal: draw this creature's share from the shared
                // HP pool instead of rolling healing dice. Mass Heal (pool_is_temp_hp=false)
                // fills each creature toward its HP maximum; Power Word Fortify grants an even
                // share of the pool as Temporary HP (5e max() semantics — never stacks).
                if (sp.pool_is_temp_hp) {
                    int share = pool_targets > 0 ? sp.hp_pool / pool_targets : sp.hp_pool;
                    int grant = std::min(share, pool_remaining);
                    if (grant > tgt_stats.temp_hp) {
                        grantTempHp(tgt_stats, grant);
                        pool_remaining -= grant;
                        log_("[FORTIFY] {} gains {} temporary HP (pool {} left)",
                             agentName(bm, tgt_idx), grant, pool_remaining);
                    } else {
                        log_("[FORTIFY] {} keeps its higher {} temporary HP",
                             agentName(bm, tgt_idx), tgt_stats.temp_hp);
                    }
                    total = 0;  // temp HP handled here; the hp_cur add below is a no-op
                } else {
                    int missing = std::max(0, tgt_stats.hp_max - tgt_stats.hp_cur);
                    total = std::min(missing, pool_remaining);
                    pool_remaining -= total;
                    log_("[MASS HEAL] {} restored {} HP (pool {} left)",
                         agentName(bm, tgt_idx), total, pool_remaining);
                }
            } else if (sp.type == Spell::Heal) {
                // Healing spell: roll healing_type dice + add spellcasting ability modifier
                int n_dice = sp.healing_type.num_dice;
                int die_size = sp.healing_type.die_size;
                RecRollScope rec_heal(*ctx_.rec_, "healing", action.caster_idx, tgt_idx, sp.name);   // Step 5d
                for (int i = 0; i < n_dice; ++i) {
                    int d = (life_supreme_heal || graveCircleOfMortality(caster_stats, tgt_stats)) ? die_size : roll(die_size);
                    dice.push_back(d);
                    total += d;
                }
                total += sp.healing_type.bonus;
                // Add spellcasting ability modifier
                int ability_score = 10;  // default
                if (caster_stats.spellcasting_ability == 0) ability_score = caster_stats.str;
                else if (caster_stats.spellcasting_ability == 1) ability_score = caster_stats.dex;
                else if (caster_stats.spellcasting_ability == 2) ability_score = caster_stats.con;
                else if (caster_stats.spellcasting_ability == 3) ability_score = caster_stats.intel;
                else if (caster_stats.spellcasting_ability == 4) ability_score = caster_stats.wis;
                else if (caster_stats.spellcasting_ability == 5) ability_score = caster_stats.cha;
                int ability_mod = abilityMod(ability_score);
                total += ability_mod;
                if (life_disciple_heal > 0) {
                    total += life_disciple_heal;  // Disciple of Life
                    log_("Disciple of Life: +{} HP", life_disciple_heal);
                }
                log_("[HEAL] Rolled {}d{} = {} + bonus {} + ability mod {} = total {}",
                     n_dice, die_size, std::accumulate(dice.begin(), dice.end(), 0),
                     sp.healing_type.bonus, ability_mod, total);
            } else if (shared_damage_roll) {
                // AoE: reuse the single area-wide roll made before the loop (no save here, so
                // only the target's own resistance multiplier varies per target).
                dice = shared_dice;
                for (std::size_t r = 0; r < sp.magic_damage_rolls.size(); ++r) {
                    const auto& roll_info = sp.magic_damage_rolls[r];
                    float multiplier = effectiveMagicDamageMult(caster_stats, tgt_stats, roll_info.type, true, &bm, tgt_idx);
                    total += static_cast<int>(static_cast<float>(shared_magic_base[r]) * multiplier);
                }
                for (std::size_t r = 0; r < sp.physical_damage_rolls.size(); ++r) {
                    const auto& roll_info = sp.physical_damage_rolls[r];
                    float multiplier = tgt_stats.physical_damage_multipliers[roll_info.type];
                    total += static_cast<int>(static_cast<float>(shared_phys_base[r]) * multiplier);
                }
            } else {
                // Damage spell: roll per-damage-type damage and apply target's multipliers
                for (const auto& roll_info : sp.magic_damage_rolls) {
                    // Elemental Adept: treat a 1 as a 2 on the caster's chosen elements (spells).
                    int type_damage = rollSpellTypeDamage(caster_stats, roll_info.type, roll_info.num_dice,
                                                          roll_info.die_size, dice, true, &empower_budget);
                    type_damage += roll_info.bonus;
                    type_damage = empowerEvocation(type_damage);  // Empowered Evocation: +INT to one roll
                    // Resistance/vuln/immunity multiplier (Elemental Adept / Poisoner lift the
                    // caster-relevant Resistance to 1.0).
                    float multiplier = effectiveMagicDamageMult(caster_stats, tgt_stats, roll_info.type, true, &bm, tgt_idx);
                    int modified_damage = static_cast<int>(static_cast<float>(type_damage) * multiplier);
                    total += modified_damage;
                }
                for (const auto& roll_info : sp.physical_damage_rolls) {
                    int type_damage = rollDamageDice(roll_info.num_dice, roll_info.die_size, dice, false, &empower_budget);
                    type_damage += roll_info.bonus;
                    // Apply target's resistance/vulnerability/immunity multiplier
                    float multiplier = tgt_stats.physical_damage_multipliers[roll_info.type];
                    int modified_damage = static_cast<int>(static_cast<float>(type_damage) * multiplier);
                    total += modified_damage;
                }
            }

            tr.dice_results = dice;
            tr.hit = true;

            if (sp.type == Spell::Heal) {
                // A creature that can't regain HP (Chill Touch, Pit Fiend poison) gains none.
                tr.total_healing = tgt_stats.cant_heal ? 0 : std::max(0, total);
                if (tgt_stats.cant_heal)
                    log_("{} can't regain Hit Points — the healing has no effect", agentName(bm, tgt_idx));
                tgt_stats.hp_cur = std::min(tgt_stats.hp_max,
                                            tgt_stats.hp_cur + tr.total_healing);
            } else {
                tr.total_damage  = std::max(0, total);
                // Bastion of Law ward (Clockwork L6) soaks damage before temp HP.
                tr.total_damage  = spellDamageWards(bm, action.caster_idx, tgt_idx, tgt_stats, tr.total_damage);
                // Temporary HP absorbs damage first, then overflow damages hp_cur
                int overflow = std::max(0, tr.total_damage - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - tr.total_damage);
                tgt_stats.hp_cur = std::max(0, tgt_stats.hp_cur - overflow);
            }
            break;
        }

        } // switch

        // Life Domain — Blessed Healer (L6): track whether any creature other than the caster was
        // healed this cast; if so the cleric heals itself once after the spell resolves (below).
        if (sp.type == Spell::Heal && tr.total_healing > 0 && tgt_idx != action.caster_idx)
            life_healed_other = true;

        // TASK D: Radiant Soul (Celestial L6+): once per turn, add CHA mod to one damaging
        // Radiant/Fire spell. Applies across all attack types (AttackRoll/Save/Automatic).
        if (tr.total_damage > 0 && sp.type != Spell::Heal && spell_radiant_or_fire &&
            caster_stats.hasClass(CharacterClass::Warlock) &&
            caster_stats.warlock_subclass == CelestialPath && caster_stats.classLevel(CharacterClass::Warlock) >= 6) {
            Agent::Conditions caster_cond = bm.getAgentConditions(action.caster_idx);
            if (!caster_cond.radiant_soul_used) {
                int chaMod = (caster_stats.cha - 10) / 2;
                if (caster_stats.cha < 10 && (caster_stats.cha - 10) % 2 != 0) --chaMod;
                if (chaMod > 0) {
                    int overflow = std::max(0, chaMod - tgt_stats.temp_hp);
                    tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - chaMod);
                    tgt_stats.hp_cur  = std::max(0, tgt_stats.hp_cur - overflow);
                    tr.total_damage += chaMod;
                    log_("{}: Radiant Soul adds {} damage to {} spell", agentName(bm, action.caster_idx), chaMod, sp.name);
                }
                caster_cond.radiant_soul_used = true;
                bm.setAgentConditions(action.caster_idx, caster_cond);
            }
        }

        // Aasimar Celestial Revelation (MORE_SPECIES_PLAN.md D6): once on each of the Aasimar's
        // turns, the first damaging spell adds PB Radiant (Necrotic for the Shroud) to that target.
        if (tr.total_damage > 0 && sp.type != Spell::Heal) {
            MagicDamage_t crt = Radiant;
            const int cr = celestialRevelationDamage(bm, action.caster_idx, tgt_idx, crt);
            if (cr > 0) {
                int overflow = std::max(0, cr - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - cr);
                tgt_stats.hp_cur  = std::max(0, tgt_stats.hp_cur - overflow);
                tr.total_damage += cr;
            }
        }

        // Cleric Blessed Strikes — Potent Spellcasting (L7+): add WIS mod to Cleric cantrip damage.
        if (tr.total_damage > 0 && sp.type != Spell::Heal && sp.level == 0 &&
            caster_stats.hasClass(CharacterClass::Cleric) &&
            caster_stats.classLevel(CharacterClass::Cleric) >= 7 &&
            caster_stats.blessed_strike == BlessedStrikePotentSpellcasting) {
            int wisMod = (caster_stats.wis - 10) / 2;
            if (caster_stats.wis < 10 && (caster_stats.wis - 10) % 2 != 0) --wisMod;
            if (wisMod > 0) {
                int overflow = std::max(0, wisMod - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - wisMod);
                tgt_stats.hp_cur  = std::max(0, tgt_stats.hp_cur - overflow);
                tr.total_damage += wisMod;
                log_("{}: Potent Spellcasting adds {} damage to {}", agentName(bm, action.caster_idx), wisMod, sp.name);
            }
        }

        // Grave Domain — Pull of Death (L3): once per turn, +1d4 (1d6 at L11) Necrotic to the first
        // damaged target that was already missing HP before this spell.
        if (tr.total_damage > 0 && sp.type != Spell::Heal) {
            const int pod = pullOfDeathDamage(bm, action.caster_idx, tgt_stats, tr.hp_before);
            if (pod > 0) {
                int overflow = std::max(0, pod - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - pod);
                tgt_stats.hp_cur  = std::max(0, tgt_stats.hp_cur - overflow);
                tr.total_damage += pod;
            }
        }

        // T7.3 Conjure Minor Elementals: a spell-attack hit on a creature in the caster's Emanation.
        if (sp.attack_type == Spell::AttackRoll && tr.hit && sp.type == Spell::Harm) {
            MagicDamage_t et = MagicDamage_t::Acid;
            const int ed = emanationHitDamage(bm, action.caster_idx, tgt_idx, tr.critical, et);
            if (ed > 0) {
                int overflow = std::max(0, ed - tgt_stats.temp_hp);
                tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - ed);
                tgt_stats.hp_cur  = std::max(0, tgt_stats.hp_cur - overflow);
                tr.total_damage += ed;
            }
        }

        // Bugbear Surprise Attack (MORE_SPECIES_PLAN.md D13): a spell-attack hit on a creature yet to
        // act adds 2d6 of the spell's (first) damage type, once per combat.
        if (sp.attack_type == Spell::AttackRoll && tr.hit && sp.type == Spell::Harm && tr.total_damage > 0) {
            Agent::Conditions cc = bm.getAgentConditions(action.caster_idx);
            if (!cc.surprise_attack_used) {
                float mult = 1.0f;
                if (!sp.magic_damage_rolls.empty())
                    mult = effectiveMagicDamageMult(caster_stats, tgt_stats, sp.magic_damage_rolls.front().type,
                                                    true, &bm, tgt_idx);
                else if (!sp.physical_damage_rolls.empty())
                    mult = tgt_stats.physical_damage_multipliers[sp.physical_damage_rolls.front().type];
                const int sa = surpriseAttackDamage(bm, action.caster_idx, tgt_idx, mult, tr.critical);
                if (sa >= 0) {
                    cc.surprise_attack_used = true;
                    bm.setAgentConditions(action.caster_idx, cc);
                    int overflow = std::max(0, sa - tgt_stats.temp_hp);
                    tgt_stats.temp_hp = std::max(0, tgt_stats.temp_hp - sa);
                    tgt_stats.hp_cur  = std::max(0, tgt_stats.hp_cur - overflow);
                    tr.total_damage += sa;
                }
            }
        }

        // Grave Domain Path to the Grave: a spell-attack hit on a cursed creature ends the curse for
        // +cleric-level Radiant/Necrotic damage. Taken automatically (both GUI and auto) — the spell
        // flow has no post-hit rider prompt. The knock-down logic below handles a 0-HP result.
        if (sp.attack_type == Spell::AttackRoll && tr.hit && sp.type == Spell::Harm) {
            const int pc = pathToTheGraveCleric(bm, action.caster_idx, tgt_idx);
            if (pc >= 0) {
                bm.setAgentStats(tgt_idx, tgt_stats);   // commit the spell's damage first
                const int pd = detonatePathToTheGrave(bm, pc, action.caster_idx, tgt_idx,
                                                      pathToTheGraveAutoRadiant(tgt_stats), nullptr, false);
                if (pd > 0) tr.total_damage += pd;
                tgt_stats = bm.getAgentStats(tgt_idx);
            }
        }

        tr.hp_after    = tgt_stats.hp_cur;
        tr.target_down = (tgt_stats.hp_cur <= 0);
        bm.setAgentStats(tgt_idx, tgt_stats);

        // Repelling Blast: each Eldritch Blast beam that hits pushes the target 10 ft away.
        if (tr.hit && sp.name == "Eldritch Blast" &&
            caster_stats.hasClass(CharacterClass::Warlock) &&
            caster_stats.hasInvocation(1)) {
            int moved = bm.forceMoveAgent(tgt_idx, caster_pa.origin, 10);
            if (moved > 0)
                log_("Repelling Blast: {} pushed {} ft", agentName(bm, tgt_idx), moved * 5);
        }

        // Auto-trigger Unconscious if HP drops to 0 or below
        if (tgt_stats.hp_cur <= 0) {
            Agent::Conditions tgt_cond_before = bm.getAgentConditions(tgt_idx);
            bool spell_just_knocked_unconscious = (!tgt_cond_before.unconscious && !tgt_cond_before.dead);
            if (spell_just_knocked_unconscious) {
                log_("[SPELL KNOCKDOWN] {} going unconscious from spell damage ({})", agentName(bm, tgt_idx), sp.name);
                applyUnconscious(bm, tgt_idx);
                // Power Word Kill: the target "dies" — upgrade the knockout to true death so a PC
                // doesn't linger on death saves (NPCs already die outright in applyUnconscious).
                if (instakilled) {
                    Agent::Conditions dc = bm.getAgentConditions(tgt_idx);
                    if (!dc.dead) {
                        dc.dead = true;
                        bm.setAgentConditions(tgt_idx, dc);
                        log_("{} dies outright (Power Word Kill — no death saves)", agentName(bm, tgt_idx));
                    }
                }
                // Don't roll death save yet - they'll roll on their next turn or if they take more damage
                // Dark One's Blessing (Fiend L3): temp HP to the caster and allied Fiend warlocks
                // within 10 ft of each enemy this spell felled.
                grantDarkOnesBlessing(bm, tgt_idx, action.caster_idx);
            } else if (tgt_cond_before.unconscious && !tgt_cond_before.dead && tr.total_damage > 0) {
                log_("[SPELL DEATH SAVE] {} already unconscious, rolling death save from spell damage", agentName(bm, tgt_idx));
                // Death save on damage for agents already unconscious
                rollDeathSave(bm, tgt_idx);
            }
        } else {
            // HP is positive. A revives_dead heal (Raise Dead / Revivify) first lifts true
            // death — clear the `dead` condition so the corpse returns to life — otherwise
            // reviveOnHeal would bail on a dead target. Then restore consciousness so the
            // creature rejoins initiative (a plain heal on a downed ally is the no-op case).
            if (sp.revives_dead) {
                Agent::Conditions rc = bm.getAgentConditions(tgt_idx);
                if (rc.dead) {
                    rc.dead = false;
                    bm.setAgentConditions(tgt_idx, rc);
                    log_("{} is restored to life by {} (revived at {} HP)",
                         agentName(bm, tgt_idx), sp.name, tgt_stats.hp_cur);
                }
            }
            reviveOnHeal(bm, tgt_idx);
        }

        // Check concentration saves: once per damage instance (e.g., once per Magic Missile)
        if (tr.total_damage > 0 && !tr.dice_results.empty()) {
            // For spells with multiple damage instances (dice rolls), check concentration for each
            int num_instances = std::max(1, static_cast<int>(tr.dice_results.size()));
            int damage_per_instance = tr.total_damage / num_instances;
            if (damage_per_instance == 0 && tr.total_damage > 0) {
                damage_per_instance = 1;  // Ensure at least 1 damage per instance
            }
            for (int i = 0; i < num_instances && !tr.concentration_lost; ++i) {
                if (checkConcentrationOnDamage(bm, tgt_idx, damage_per_instance)) {
                    tr.concentration_checked = true;
                    tr.concentration_lost = true;
                }
            }
            if (damage_per_instance > 0) {
                tr.concentration_checked = true;
            }
        }

        // On-damage condition behavior (Sleep/Hypnotic Pattern end; Tasha's re-saves) for
        // any pre-existing condition on this target. Runs before this spell's own conditions
        // are applied, so a damaging spell can't instantly cancel the condition it just set.
        processDamageTaken(bm, tgt_idx, tr.total_damage, magicTypeMaskFromSpell(sp));

        // Apply spell-based conditions (e.g., Hold Person applies Paralyzed)
        if (!sp.conditions.empty()) {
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

            for (const auto& spell_cond : sp.conditions) {
                // Determine if this specific condition applies to the target
                log_("[COND] Processing condition '{}' for {}, requires_save={}, push_ft={}",
                     spell_cond.condition_name, agentName(bm, tgt_idx), spell_cond.requires_save, spell_cond.push_ft);
                bool condition_applies = false;
                bool target_failed_save = false;

                // Determine if condition applies based on spell type and whether it requires a save
                if (spell_cond.requires_save) {
                    // Condition requires a save
                    if (sp.attack_type == Spell::Save) {
                        // For Save spells, reuse the existing save result
                        target_failed_save = !tr.saved;
                        // Disruption (RAVENLOFT M8): this condition is the price of resisting.
                        condition_applies = spell_cond.applies_on_save_success ? tr.saved
                                                                               : target_failed_save;
                        log_("[COND SAVE] {} vs {}: tr.saved={}, target_failed_save={}, condition_applies={}",
                             spell_cond.condition_name, agentName(bm, tgt_idx), tr.saved, target_failed_save, condition_applies);
                    } else {
                        // For other spell types, roll a new save for this condition
                        int save_dc = rules::spellSaveDcFor(caster_pa, sp);

                        // Fey Wanderer Beguiling Twist (L7): Advantage on a save vs Charmed/Frightened.
                        const bool fey_twist =
                            conditionSaveAdvantage(bm, tgt_idx, spell_cond.condition_name);
                        // Aberrant Mind Psychic Defenses (L6): same advantage vs Charmed/Frightened.
                        const bool aberrant_defense =
                            tgt_stats.hasClass(CharacterClass::Sorcerer) &&
                            tgt_stats.sorcerer_subclass == SorcererSubclass::AberrantPath &&
                            tgt_stats.classLevel(CharacterClass::Sorcerer) >= 6 &&
                            (spell_cond.condition_name == "Charmed" ||
                             spell_cond.condition_name == "Frightened");
                        // Vistani Curse of Weakness: Disadvantage on saves tied to the cursed
                        // ability (cancels the Fey/Aberrant Advantage when both apply).
                        const bool cond_adv = (fey_twist || aberrant_defense) ||
                                              saveAdvantageFor(bm, tgt_idx, spell_cond.save_ability);
                        const bool cond_dis = curseSaveDisadvantage(bm, tgt_idx, spell_cond.save_ability);
                        RecRollScope rec_cv(*ctx_.rec_, "save", tgt_idx, action.caster_idx,
                                            spell_cond.condition_name);   // the encounter record (Step 5d)
                        rec_cv.ability(rules::saveAbbrev(spell_cond.save_ability));
                        int save_d20 = d20TestFor(bm, tgt_idx, cond_adv, cond_dis);
                        // Clockwork L14 Trance of Order: floor the saver's own d20 (9-or-lower → 10).
                        if (const int floored = tgt_stats.applyTranceFloor(save_d20); floored != save_d20) {
                            ctx_.rec_->replaced(save_d20, floored, "Trance of Order");
                            save_d20 = floored;
                        }
                        if (RecRoll* rr = rec_cv.get()) rr->kept = save_d20;
                        int cond_save_mod = saveModFor(bm, tgt_idx, spell_cond.save_ability);
                        int cond_save_total = save_d20 + cond_save_mod;
                        cond_save_total = applyIndomitableMight(bm, tgt_idx, spell_cond.save_ability, cond_save_total);

                        bool save_succeeded = (cond_save_total >= save_dc);
                        rec_cv.d20(cond_save_total, save_dc, save_succeeded ? "success" : "fail", false, save_d20 == 1);
                        target_failed_save = !save_succeeded;
                        condition_applies = target_failed_save;
                        if (save_succeeded && (spell_cond.condition_name == "Charmed" ||
                                               spell_cond.condition_name == "Frightened"))
                            charmFearSaveSucceeded(bm, tgt_idx);   // Beguiling Twist's trigger

                        log_("{} save vs {} condition: rolled {} + {} = {} vs DC {} — {}",
                             ability_name(spell_cond.save_ability),
                             spell_cond.condition_name,
                             save_d20, cond_save_mod,
                             cond_save_total,
                             save_dc,
                             save_succeeded ? "SAVED" : "FAILED");
                    }
                } else {
                    // Condition doesn't require a save, apply based on spell attack type
                    if (sp.attack_type == Spell::AttackRoll) {
                        condition_applies = tr.hit;
                    } else {
                        condition_applies = true;
                    }
                }

                // Power Word Stun / Power Word Pain: the condition takes hold only if the target's
                // Hit Points were at or below the threshold when the spell struck, before its own
                // damage (Pain's 6d8). Above it, no condition lands (RAW Stun: Speed 0 for a round
                // instead — a marginal rider not modeled here).
                if (condition_applies && sp.condition_hp_threshold > 0 &&
                    tr.hp_before > sp.condition_hp_threshold) {
                    condition_applies = false;
                    log_("{} had {} HP (> {}) — {} does not take hold",
                         agentName(bm, tgt_idx), tr.hp_before,
                         sp.condition_hp_threshold, spell_cond.condition_name);
                }
                // Stat-block Condition Immunity: the save/damage still resolve; the condition doesn't land.
                if (condition_applies && conditionImmune(bm, tgt_idx, spell_cond.condition_name))
                    condition_applies = false;
                // Power Word Pain (S4): the pain rides on Charmed, so whatever stops Charmed stops it.
                // The damage has landed already.
                if (condition_applies && spell_cond.condition_name == "Pained" && charmImmune(bm, tgt_idx))
                    condition_applies = false;
                // A creature the spell killed outright (Wail of the Banshee) takes no rider.
                if (instakilled) condition_applies = false;

                if (condition_applies) {
                    log_("[APPLY] Applying condition '{}' to {}, requires_save={}, push_ft={}",
                         spell_cond.condition_name, agentName(bm, tgt_idx), spell_cond.requires_save, spell_cond.push_ft);

                    ActiveAgentCondition cond;
                    cond.agent_idx   = tgt_idx;
                    cond.caster_idx  = action.caster_idx;
                    cond.spell_idx   = action.spell_idx;
                    cond.cast_level  = std::max(action.slot_level, sp.level);
                    cond.condition_name = spell_cond.condition_name;
                    cond.save_ability = spell_cond.save_ability;
                    cond.on_damage = spell_cond.on_damage;
                    // The Banishment spell's "doesn't return after 1 minute" clause (an extraplanar
                    // target that stays banished for the full duration goes home). Banishing Shot
                    // calls CombatEngine::banish directly and never sets it.
                    cond.banish_sends_home = (spell_cond.condition_name == "Banished");

                    // Condition duration: if condition_duration is 0, use spell duration
                    cond.turns_remaining = (spell_cond.condition_duration > 0) ? spell_cond.condition_duration : sp.duration;
                    // Save DC: use caster's spellcasting ability if SaveSpellcasterMod, else use specified ability
                    // An item's authored spell_dc wins over both (ENSPELLED D1).
                    const ItemSpells* cond_item = rules::itemSpellsFor(caster_pa, sp);
                    if (cond_item && cond_item->spell_dc > 0) {
                        cond.save_dc = cond_item->spell_dc;
                    } else if (spell_cond.save_dc_ability == SaveSpellcasterMod) {
                        cond.save_dc = rules::spellSaveDcFor(caster_pa, sp);   // item bonuses (M1)
                    } else {
                        cond.save_dc = rules::spellSaveDcFromAbility(caster_stats, spell_cond.save_dc_ability)
                                     + caster_stats.spell_dc_bonus;   // a spell's DC: the DM's flat bonus
                    }
                    // How often to repeat save checks
                    cond.save_repeat_turns = spell_cond.save_repeat_turns;
                    // Hold Person / Hold Monster: roll the periodic save at the END of the target's
                    // turn (endTurn) rather than the start — the creature can't act on the intervening
                    // turn and only shrugs the effect off starting on its NEXT turn.
                    cond.save_at_end_of_turn = spell_cond.save_at_end_of_turn;
                    cond.fail_into = spell_cond.fail_into;   // Sleep: Incapacitated → Unconscious
                    // Target can save at the start of their next turn (next_save_turn == 0 means "save now")
                    cond.next_save_turn = 0;

                    // ── Vistani Curse ──────────────────────────────────────────────
                    // Copy the caster kickback so onConditionEnded rebounds psychic damage
                    // onto the Vistana when this curse ends, then install the chosen effect.
                    cond.kickback_dice        = spell_cond.kickback_dice;
                    cond.kickback_die_size    = spell_cond.kickback_die_size;
                    cond.kickback_damage_type = spell_cond.kickback_damage_type;

                    // Damage-over-time / no-heal rider (generic; e.g. a spell-delivered poison).
                    cond.dot_dice         = spell_cond.dot_dice;
                    cond.dot_die_size     = spell_cond.dot_die_size;
                    cond.dot_flat_bonus   = spell_cond.dot_flat_bonus;
                    cond.dot_damage_type  = spell_cond.dot_damage_type;
                    cond.prevents_healing = spell_cond.prevents_healing;
                    cond.dot_on_failed_save = spell_cond.dot_on_failed_save;

                    // A Vistani curse "lasts until it ends" (Remove Curse / duration expiry) — it
                    // never grants the cursed creature a per-turn save to shrug it off. Override the
                    // default repeat-save cadence (AttackCondition::save_repeat_turns = 1) so the
                    // curse can't break on the target's very next turn (which also fired the caster
                    // kickback a round early). curse_kind covers vuln/weakness/affliction; the
                    // kickback_dice check catches any future kickback-bearing curse.
                    if (spell_cond.curse_kind > 0 || spell_cond.kickback_dice > 0) {
                        cond.save_repeat_turns = -1;
                        cond.next_save_turn    = -1;
                    }
                    // A Help spell's condition is a buff (Blessed, Aided, …): nobody saves to throw it
                    // off. The default cadence gave each target a per-turn save that ended Bless one
                    // creature at a time and then dropped the caster's concentration (live play
                    // 2026-11-13).
                    if (sp.type == Spell::Help) {
                        cond.save_repeat_turns = -1;
                        cond.next_save_turn    = -1;
                    }

                    if (spell_cond.curse_kind == 3) {
                        // Curse of Affliction: Blinded (choice 0/default), Deafened (1), or Both (2).
                        // Reuse the base Blinded/Deafened conditions; the kickback rides only the
                        // first one applied so "both" still rebounds once.
                        const int choice = action.curse_choice;
                        const bool do_blind = (choice == 0 || choice == 2 || choice < 0);
                        const bool do_deaf  = (choice == 1 || choice == 2);
                        bool first = true;
                        auto add_affliction = [&](const char* name) {
                            ActiveAgentCondition ac = cond;
                            ac.condition_name = name;
                            if (!first) { ac.kickback_dice = 0; ac.kickback_die_size = 0; }
                            first = false;
                            (void)addAgentCondition(bm, ac);
                        };
                        if (do_blind) add_affliction("Blinded");
                        if (do_deaf)  add_affliction("Deafened");
                        any_conditions_applied = true;
                        continue;   // custom application done; skip the generic add below
                    } else if (spell_cond.curse_kind == 1) {
                        // Curse of Vulnerability: target gains 2.0× vulnerability to the chosen
                        // damage type. Remember the prior multiplier so onConditionEnded restores it.
                        Agent::Stats ts = bm.getAgentStats(tgt_idx);
                        const int code = action.curse_choice;   // 0..9 magic, 100+i physical
                        if (code >= 100) {
                            const int pi = code - 100;
                            if (pi >= 0 && pi < NumPhysicalDamage_t) {
                                cond.curse_vuln_type_code = code;
                                cond.curse_vuln_prev_mult = ts.physical_damage_multipliers[static_cast<std::size_t>(pi)];
                                ts.physical_damage_multipliers[static_cast<std::size_t>(pi)] = 2.0f;
                                bm.setAgentStats(tgt_idx, ts);
                            }
                        } else if (code >= 0 && code < NumMagicDamage_t) {
                            cond.curse_vuln_type_code = code;
                            cond.curse_vuln_prev_mult = ts.magic_damage_multipliers[static_cast<std::size_t>(code)];
                            ts.magic_damage_multipliers[static_cast<std::size_t>(code)] = 2.0f;
                            bm.setAgentStats(tgt_idx, ts);
                        }
                    } else if (spell_cond.curse_kind == 2) {
                        // Curse of Weakness: Disadvantage on saving throws tied to the chosen ability.
                        cond.curse_disadv_ability = action.curse_choice;
                    }

                    [[maybe_unused]] int cond_id = addAgentCondition(bm, cond);
                    any_conditions_applied = true;

                    // Apply spell push on failed save
                    if (spell_cond.condition_name == "Push" && spell_cond.push_ft > 0) {
                        log_("[PUSH] Attempting to push {} {} feet by spell '{}'", agentName(bm, tgt_idx), spell_cond.push_ft, sp.name);
                        auto spell_agents = bm.placedAgents();
                        if (action.caster_idx >= 0 && action.caster_idx < static_cast<int>(spell_agents.size())) {
                            const auto& caster = spell_agents[action.caster_idx];
                            log_("[PUSH] Caster at ({},{}), target at ({},{})", caster.origin.col, caster.origin.row, spell_agents[tgt_idx].origin.col, spell_agents[tgt_idx].origin.row);
                            // Investiture of Wind (T7.4): away from the cube's centre, Large or smaller only.
                            const bool from_center = sp.push_from_area_center;
                            const bool too_big = from_center && spell_agents[tgt_idx].agent->getSize() > 2;
                            // A creature on the centre itself has no "away": push it away from the caster.
                            const Cell centre{center_col, center_row, spell_agents[tgt_idx].origin.z};
                            const Cell push_from = from_center && !(centre == spell_agents[tgt_idx].origin)
                                                   ? centre : caster.origin;
                            int cells_moved = too_big ? 0 : bm.forceMoveAgent(tgt_idx, push_from, spell_cond.push_ft);
                            log_("[PUSH] forceMoveAgent returned {} cells moved", cells_moved);
                            tr.push_ft_applied = cells_moved * 5;
                            if (cells_moved > 0) {
                                log_("Target pushed {} feet by {}", tr.push_ft_applied, sp.name);
                                log_("[PUSH] Target now at ({},{})", spell_agents[tgt_idx].origin.col, spell_agents[tgt_idx].origin.row);
                            } else {
                                log_("[PUSH] No movement occurred (blocked or out of range)");
                            }
                        } else {
                            log_("[PUSH] Invalid caster index: {}", action.caster_idx);
                        }
                    }
                }
            }
        }

        // Command: a target that fails its save obeys the chosen one-word command on its next turn.
        // The word maps onto an existing mechanic via applyCommandEffect (Drop/Flee/Grovel/Halt/
        // Approach). Command carries no sp.conditions, so this is its only mechanical effect.
        if (sp.name == "Command" && !tr.saved && tgt_idx >= 0 &&
            tgt_idx < static_cast<int>(agents.size())) {
            applyCommandEffect(bm, action.caster_idx, tgt_idx, action.command_word);
        }

        // Vicious Mockery (2024): on a failed WIS save the target is Mocked — Disadvantage on the
        // next attack roll it makes before the end of its next turn (consumed by that roll, or
        // cleared in endTurn when that turn ends).
        if (sp.name == "Vicious Mockery" && sp.attack_type == Spell::Save && !tr.saved &&
            tgt_idx >= 0 && tgt_idx < static_cast<int>(agents.size())) {
            Agent::Conditions vc = bm.getAgentConditions(tgt_idx);
            if (!vc.dead) {
                vc.mocked = true;
                bm.setAgentConditions(tgt_idx, vc);
                log_("{} is Mocked (Disadvantage on its next attack roll)", agentName(bm, tgt_idx));
            }
        }

        // Forcecage: the Box form (action.forcecage_sealed) upgrades the just-applied Forcecaged
        // condition to a two-way seal. The Forcecaged condition (with its forcecaged flag + escape DC)
        // was already installed by the generic conditions loop above; here we only flip on the
        // solid-box seal so the occupant can neither act out nor be targeted from outside.
        if (sp.name == "Forcecage" && action.forcecage_sealed && tgt_idx >= 0 &&
            tgt_idx < static_cast<int>(agents.size())) {
            Agent::Conditions fc = bm.getAgentConditions(tgt_idx);
            fc.forcecage_sealed = true;
            bm.setAgentConditions(tgt_idx, fc);
            log_("{} is sealed inside a solid Forcecage box — nothing passes in or out except a "
                 "teleport escape.", agentName(bm, tgt_idx));
        }

        // Divine Word: on a failed CHA save, a target's fate depends on its current HP (the
        // Power-Word HP-threshold model, but tiered). The four-tier table can't be expressed with
        // the single condition_hp_threshold field, so it is resolved here (keyed by name, like
        // Command). A Celestial, Elemental, Fey, or Fiend that fails is also forced back to its
        // home plane regardless of HP: it leaves the fight (tombstoned off-map like a dismissed
        // summon, its concentration dropped). A 0-20 HP one simply dies instead.
        if (sp.name == "Divine Word" && !tr.saved && tgt_idx >= 0 &&
            tgt_idx < static_cast<int>(agents.size())) {
            const int hp = tgt_stats.hp_cur;
            constexpr uint32_t kExtraplanar = CT_Celestial | CT_Elemental |
                                              CT_Fey | CT_Fiend;
            const bool extraplanar = (tgt_stats.creatureTypeMask() & kExtraplanar) != 0;
            auto add_cond = [&](const std::string& name, int turns) {
                if (conditionImmune(bm, tgt_idx, name)) return;   // logs the immunity
                ActiveAgentCondition c;
                c.agent_idx        = tgt_idx;
                c.caster_idx       = action.caster_idx;
                c.spell_idx        = action.spell_idx;
                c.condition_name   = name;
                c.turns_remaining  = turns;
                c.save_repeat_turns = -1;   // fixed-duration afflictions — no repeated save
                c.next_save_turn    = -1;
                (void)addAgentCondition(bm, c);
            };
            if (hp <= 20) {
                // The target dies outright (no death saves), mirroring Power Word Kill.
                Agent::Conditions dc = bm.getAgentConditions(tgt_idx);
                if (!dc.dead) {
                    tgt_stats.temp_hp = 0;
                    tgt_stats.hp_cur  = 0;
                    bm.setAgentStats(tgt_idx, tgt_stats);
                    if (!dc.unconscious) applyUnconscious(bm, tgt_idx);
                    Agent::Conditions dc2 = bm.getAgentConditions(tgt_idx);
                    dc2.dead = true;
                    bm.setAgentConditions(tgt_idx, dc2);
                    log_("Divine Word: {} has {} HP (<= 20) — dies", agentName(bm, tgt_idx), hp);
                }
            } else if (extraplanar) {
                (void)dropConcentration(bm, tgt_idx);
                bm.setAgentRemovedFromPlay(tgt_idx, true);
                log_("Divine Word: {} is forced back to its plane of origin and can't return "
                     "for 24 hours", agentName(bm, tgt_idx));
            } else if (hp <= 30) {
                add_cond("Blinded", 600); add_cond("Deafened", 600); add_cond("Stunned", 600);  // 1 hour
                log_("Divine Word: {} ({} HP) is Blinded, Deafened, and Stunned", agentName(bm, tgt_idx), hp);
            } else if (hp <= 40) {
                add_cond("Blinded", 100); add_cond("Deafened", 100);  // 10 minutes
                log_("Divine Word: {} ({} HP) is Blinded and Deafened", agentName(bm, tgt_idx), hp);
            } else if (hp <= 50) {
                add_cond("Deafened", 10);  // 1 minute
                log_("Divine Word: {} ({} HP) is Deafened", agentName(bm, tgt_idx), hp);
            } else {
                log_("Divine Word: {} ({} HP) is above 50 HP — no effect", agentName(bm, tgt_idx), hp);
            }
        }

        // Remove Curse / Greater Restoration: restorative spells whose only mechanical effect is
        // to strip debilitating conditions from the (allied) target rather than deal damage. Keyed
        // by name like Command; both carry no sp.conditions of their own.
        if (tgt_idx >= 0 && tgt_idx < static_cast<int>(agents.size())) {
            if (sp.name == "Remove Curse") {
                cureCurses(bm, tgt_idx);
            } else if (sp.name == "Greater Restoration") {
                greaterRestoration(bm, tgt_idx);
            } else if (sp.name == "Spare the Dying") {
                // A creature at 0 HP that isn't dead becomes Stable: no more death saves until it
                // takes damage (which clears `stabilized`) or is healed.
                Agent::Conditions sc = bm.getAgentConditions(tgt_idx);
                if (bm.getAgentStats(tgt_idx).hp_cur <= 0 && !sc.dead && !sc.stabilized) {
                    sc.stabilized           = true;
                    sc.death_save_failures  = 0;
                    sc.death_save_successes = 0;
                    bm.setAgentConditions(tgt_idx, sc);
                    log_("Spare the Dying: {} is Stable", agentName(bm, tgt_idx));
                } else {
                    log_("Spare the Dying: {} isn't dying — no effect", agentName(bm, tgt_idx));
                }
            }
        }

        // Restorative Heal (data-driven, e.g. Power Word Heal): end each listed condition on
        // the target. Removed via removeAgentCondition so the normal onConditionEnded teardown
        // runs (clears the live flag + any curse/kickback bookkeeping).
        if (!sp.ends_conditions.empty() && tgt_idx >= 0 && tgt_idx < static_cast<int>(agents.size())) {
            std::vector<int> to_end;
            for (const auto& ac : conditions_.all()) {
                if (ac.agent_idx != tgt_idx) continue;
                if (std::find(sp.ends_conditions.begin(), sp.ends_conditions.end(),
                              ac.condition_name) != sp.ends_conditions.end())
                    to_end.push_back(ac.condition_id);
            }
            for (int cid : to_end) removeAgentCondition(bm, cid);
            if (!to_end.empty())
                log_("{} ends {} condition(s) on {}", sp.name, to_end.size(), agentName(bm, tgt_idx));
        }

        result.target_results.push_back(tr);
    }

    // ── Detonate (T7.1): the burst around the target ─────────────────────────
    // Every OTHER creature within burst_radius_ft of the spell's one target makes a save against
    // the spell's damage, rolled once for the whole burst; half on a success, and Disadvantage on
    // the save when the spell dropped the target to 0 HP. Total Cover (and a Wall of Force) from
    // the target blocks it, like any area.
    if (sp.burst_radius_ft > 0 && sp.type == Spell::Harm && !result.target_results.empty()) {
        const SpellTargetResult primary = result.target_results.front();
        const int ptgt = primary.target_idx;
        const auto& live = bm.placedAgents();
        if (ptgt >= 0 && ptgt < static_cast<int>(live.size())) {
            const bool dropped = sp.burst_drop_disadvantage &&
                                 primary.hp_before > 0 && primary.hp_after <= 0;
            const Cell porigin = live[static_cast<std::size_t>(ptgt)].origin;
            const int  psize   = live[static_cast<std::size_t>(ptgt)].agent->getSize();
            const int  burst_dc = rules::spellSaveDcFor(caster_pa, sp);
            const SaveAbility_t bab = sp.burst_save_ability;
            log_("{}: the burst around {} ({} ft){}", sp.name, agentName(bm, ptgt), sp.burst_radius_ft,
                 dropped ? " — the target fell, so saves are at Disadvantage" : "");

            std::vector<int>  burst_dice;
            std::vector<int>  burst_base;
            {
                RecRollScope rec_bd(*ctx_.rec_, "damage", action.caster_idx, -1, sp.name);   // Step 5d
                for (const auto& ri : sp.magic_damage_rolls)
                    burst_base.push_back(rollSpellTypeDamage(caster_stats, ri.type, ri.num_dice,
                                                             ri.die_size, burst_dice, true) + ri.bonus);
                // Hail of Thorns (T7.2): Piercing. Entries after the magic ones, in the same vector.
                for (const auto& ri : sp.physical_damage_rolls)
                    burst_base.push_back(rollDamageDice(ri.num_dice, ri.die_size, burst_dice, false, nullptr) + ri.bonus);
            }
            for (int i = 0; i < static_cast<int>(live.size()); ++i) {
                if (i == ptgt) continue;
                const PlacedAgent& opa = live[static_cast<std::size_t>(i)];
                if (bm.isAgentRemovedFromPlay(i) || opa.agent->getConditions().dead) continue;
                if (footprintDistance(porigin, psize, opa.origin, opa.agent->getSize()) * 5 > sp.burst_radius_ft)
                    continue;
                if (!bm.hasLineOfSight(porigin, psize, opa.origin, opa.agent->getSize())) continue;
                if (sealedApart(bm, ptgt, i) ||
                    rules::globeShields(bm, action.caster_idx, i, std::max(action.slot_level, sp.level)))
                    continue;
                RecActScope rec_bt(*ctx_.rec_, action.caster_idx, i);   // Step 5d: this creature

                Agent::Stats os = bm.getAgentStats(i);
                const Agent::Conditions oc = bm.getAgentConditions(i);
                SpellTargetResult btr;
                btr.target_idx = i;
                btr.hp_before  = os.hp_cur;

                const bool auto_fail = (oc.paralyzed || oc.stunned || oc.unconscious) &&
                                       (bab == SaveStr || bab == SaveDex);
                bool adv = opa.agent->hasAdvantage() || saveAdvantageFor(bm, i, bab);
                bool dis = opa.agent->hasDisadvantage() || curseSaveDisadvantage(bm, i, bab) || dropped;
                if (bab == SaveDex && oc.restrained) dis = true;
                if (bab == SaveDex && !oc.incapacitated && os.hasClass(CharacterClass::Barbarian) &&
                    os.classLevel(CharacterClass::Barbarian) >= 2)
                    adv = true;   // Danger Sense
                RecRollScope rec_bs(*ctx_.rec_, "save", i, action.caster_idx, sp.name);
                rec_bs.ability(rules::saveAbbrev(bab));
                int d20 = auto_fail ? 1 : d20TestFor(bm, i, adv, dis);
                if (!auto_fail) {
                    const int floored = os.applyTranceFloor(d20);
                    if (floored != d20) ctx_.rec_->replaced(d20, floored, "Trance of Order");
                    d20 = floored;
                } else {
                    ctx_.rec_->replaced(0, 1, "automatic failure");
                }
                const int smod = auto_fail ? 0 : saveModFor(bm, i, bab);
                btr.saved    = !auto_fail && d20 + smod >= burst_dc;
                btr.save_d20 = d20;
                btr.save_mod = smod;
                btr.save_dc  = burst_dc;
                if (RecRoll* rr = rec_bs.get()) rr->kept = d20;
                rec_bs.d20(d20 + smod, burst_dc, btr.saved ? "success" : "fail", false, d20 == 1);

                int dmg = 0;
                for (std::size_t r = 0; r < sp.magic_damage_rolls.size(); ++r) {
                    const float mult = effectiveMagicDamageMult(caster_stats, os, sp.magic_damage_rolls[r].type,
                                                                true, &bm, i);
                    int part = static_cast<int>(static_cast<float>(burst_base[r]) * mult);
                    if (btr.saved) part /= 2;
                    dmg += part;
                }
                for (std::size_t r = 0; r < sp.physical_damage_rolls.size(); ++r) {
                    const float mult = os.physical_damage_multipliers[sp.physical_damage_rolls[r].type];
                    int part = static_cast<int>(static_cast<float>(
                        burst_base[sp.magic_damage_rolls.size() + r]) * mult);
                    if (btr.saved) part /= 2;
                    dmg += part;
                }
                if (bab == SaveDex) dmg = applyDexSaveForHalf(bm, i, btr.saved, dmg, true);   // Evasion
                dmg = spellDamageWards(bm, action.caster_idx, i, os, std::max(0, dmg));
                bm.setAgentStats(i, os);   // a ward may have spent itself
                btr.hit          = true;
                btr.dice_results = burst_dice;
                btr.total_damage = dmg;
                log_("{} {} {} damage from the {} burst ({} save {} vs DC {})", agentName(bm, i),
                     btr.saved ? "takes half," : "takes", dmg, sp.name, rules::saveAbbrev(bab),
                     d20 + smod, burst_dc);
                if (dmg > 0) {
                    (void)damageAgent(bm, i, dmg);
                    if (checkConcentrationOnDamage(bm, i, dmg, action.caster_idx)) {
                        btr.concentration_checked = true;
                        btr.concentration_lost    = true;
                    }
                    processDamageTaken(bm, i, dmg, magicTypeMaskFromSpell(sp));
                    const Agent::Conditions after = bm.getAgentConditions(i);
                    if (bm.getAgentStats(i).hp_cur <= 0) {
                        if (!after.unconscious && !after.dead) {
                            applyUnconscious(bm, i);
                            grantDarkOnesBlessing(bm, i, action.caster_idx);
                        } else if (after.unconscious && !after.dead) {
                            rollDeathSave(bm, i);
                        }
                    }
                }
                btr.hp_after    = bm.getAgentStats(i).hp_cur;
                btr.target_down = btr.hp_after <= 0;
                result.target_results.push_back(btr);
            }
        }
    }

    // ── Steel Wind Strike (T7.2): the closing teleport ───────────────────────
    // "You then teleport to an unoccupied space you can see within 5 feet of one of the targets you
    // hit or missed." The caller's cell when it is a legal landing, else the one nearest the caster.
    if (sp.strike_teleport_ft > 0 && !targets.empty() &&
        bm.getAgentStats(action.caster_idx).hp_cur > 0) {
        Cell dest{action.teleport_col, action.teleport_row};
        if (dest.col >= 0 &&
            !isStrikeLandingCell(bm, action.caster_idx, targets, dest, sp.strike_teleport_ft)) {
            log_("{}: ({}, {}) is not a legal landing — picking one", sp.name, dest.col, dest.row);
            dest = Cell{-1, -1};
        }
        if (dest.col < 0) dest = strikeLandingCell(bm, action.caster_idx, targets, sp.strike_teleport_ft);
        if (dest.col >= 0 && teleportAgent(bm, action.caster_idx, dest.col, dest.row)) {
            result.teleport_col = dest.col;
            result.teleport_row = dest.row;
            log_("{} teleports to ({}, {})", agentName(bm, action.caster_idx), dest.col, dest.row);
        } else {
            log_("{}: no free space to land in — {} stays put", sp.name, agentName(bm, action.caster_idx));
        }
    }

    // ── Overchannel (Evoker L14): resolve after all damage lands ──────────────
    // Clear the max-damage flag first (before any further rolls below), then charge the escalating
    // Necrotic self-damage. The first use since a Long Rest is free; the 2nd costs 2d12 Necrotic per
    // spell level, and each further use before a rest adds +1d12 per level. This damage ignores
    // Resistance and Immunity, so it is applied straight to the caster.
    ctx_.force_max_damage_ = false;
    if (overchannel_active) {
        const int prior = bm.getAgentStats(action.caster_idx).overchannel_uses;
        if (prior == 0) {
            log_("Overchannel: {} unleashes maximum damage (first use since a Long Rest — no cost)",
                 agentName(bm, action.caster_idx));
        } else {
            const int n_dice = (prior + 1) * overchannel_level;   // 2d12/level, +1d12/level each reuse
            int self_dmg = 0;
            RecRollScope rec_oc(*ctx_.rec_, "damage", action.caster_idx, action.caster_idx, "Overchannel");   // Step 5d
            for (int i = 0; i < n_dice; ++i) self_dmg += roll(12);
            Agent::Stats cs = bm.getAgentStats(action.caster_idx);
            const int overflow = std::max(0, self_dmg - cs.temp_hp);
            cs.temp_hp = std::max(0, cs.temp_hp - self_dmg);
            cs.hp_cur  = std::max(0, cs.hp_cur - overflow);
            bm.setAgentStats(action.caster_idx, cs);
            log_("Overchannel: {} takes {} Necrotic self-damage ({}d12, ignoring resistance)",
                 agentName(bm, action.caster_idx), self_dmg, n_dice);
            processDamageTaken(bm, action.caster_idx, self_dmg, 0);
            if (bm.getAgentStats(action.caster_idx).hp_cur <= 0) {
                Agent::Conditions cc = bm.getAgentConditions(action.caster_idx);
                if (!cc.unconscious && !cc.dead) applyUnconscious(bm, action.caster_idx);
            }
        }
        Agent::Stats cs2 = bm.getAgentStats(action.caster_idx);
        cs2.overchannel_uses = prior + 1;
        bm.setAgentStats(action.caster_idx, cs2);
    }

    // Life Domain — Blessed Healer (L6): when a slot-level-1+ heal restores HP to another creature,
    // the cleric regains 2 + slot level HP as well.
    if (life_healed_other && heal_slot >= 1 &&
        caster_stats.hasClass(CharacterClass::Cleric) &&
        caster_stats.cleric_subclass == LifeDomain && caster_stats.classLevel(CharacterClass::Cleric) >= 6) {
        Agent::Stats cs = bm.getAgentStats(action.caster_idx);
        if (cs.hp_cur > 0 && !cs.cant_heal) {
            const int self_heal = 2 + heal_slot;
            cs.hp_cur = std::min(cs.hp_max, cs.hp_cur + self_heal);
            bm.setAgentStats(action.caster_idx, cs);
            log_("{}: Blessed Healer restores {} HP to the caster", agentName(bm, action.caster_idx), self_heal);
        }
    }

    // Register persistent effects (duration > 1 means per-tick damage/heal on
    // subsequent turns; we already applied the first application above). Help spells
    // (e.g. Sanctuary) have no per-tick effect — their persistence is the applied
    // condition, which lives on its own timer — so they never register here.
    if (sp.duration > 1 && sp.type != Spell::Help) {
        for (int tgt_idx : targets) {
            if (tgt_idx < 0 || tgt_idx >= static_cast<int>(agents.size())) continue;
            ActiveEffect fx;
            fx.caster_idx      = action.caster_idx;
            fx.target_idx      = tgt_idx;
            fx.spell           = sp;
            fx.turns_remaining = sp.duration - 1;
            effects_.addActiveEffect(fx);
        }
    }

    // Set concentration after successful spell cast (if required and if spell affected targets)
    // For condition-based spells, only set concentration if a condition was actually applied
    // For damage/heal spells or AoE terrain spells, set concentration if any targets were affected
    bool should_concentrate = false;
    if (sp.requires_concentration && result.valid) {
        const bool is_aoe = (sp.geometry != Spell::Single && sp.geometry != Spell::Multiple);
        if (is_aoe) {
            // AoE spells create a persistent area (terrain/zone); concentration holds
            // even with no current targets in the area.
            should_concentrate = true;
        } else if (!sp.conditions.empty()) {
            // Targeted (Single/Multiple) condition spell: only concentrate if a
            // condition actually landed (e.g. Hold Person fizzles if every target saved).
            should_concentrate = any_conditions_applied;
        } else {
            should_concentrate = true;
        }
    }

    if (should_concentrate) {
        Agent::Conditions cond = bm.getAgentConditions(action.caster_idx);
        cond.concentrating    = true;
        cond.concentrating_on = sp.name;
        // Call Lightning (5c.5): the storm's slot level and its cloud, centred on the first bolt's
        // point, for the re-bolts. A re-bolt keeps the storm it came from.
        if (sp.name == "Call Lightning" && !action.rebolt) {
            cond.call_lightning_slot = std::max(action.slot_level, sp.level);
            cond.call_lightning_col  = center_col;
            cond.call_lightning_row  = center_row;
        }
        bm.setAgentConditions(action.caster_idx, cond);
    }

    // T7.4 self_conditions (Investiture of Flame): put on the caster, tied to this spell so they end
    // with its concentration (dropConcentration) or its duration. Not for a sub-action.
    if (result.valid && !action.rebolt && !sp.self_conditions.empty() &&
        (!sp.requires_concentration || should_concentrate)) {
        for (const std::string& name : sp.self_conditions) {
            ActiveAgentCondition c;
            c.agent_idx         = action.caster_idx;
            c.caster_idx        = action.caster_idx;
            c.spell_idx         = action.spell_idx;
            c.condition_name    = name;
            c.turns_remaining   = std::max(1, sp.duration);
            c.save_repeat_turns = -1;
            c.next_save_turn    = -1;
            (void)addAgentCondition(bm, c);
        }
    }

    // Shillelagh (SP2, D4): imbue the caster's Club or Quarterstaff for 1 minute (a recast restarts
    // it). rules::shillelaghOn applies the spellcasting ability, the die and the Force option.
    if (result.valid && sp.name == "Shillelagh") {
        Agent::Stats cs = bm.getAgentStats(action.caster_idx);
        std::string held;
        for (const Weapon& w : bm.getAgentWeapons(action.caster_idx)) {
            if (w.type != WeaponType::Melee) continue;
            std::string n = w.name;
            std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
            const bool club = n == "club" || (n.find("club") != std::string::npos && n.find("greatclub") == std::string::npos);
            if (club || n.find("quarterstaff") != std::string::npos) { held = w.name; break; }
        }
        if (held.empty()) {
            log_("Shillelagh: {} holds no Club or Quarterstaff — the spell has nothing to imbue",
                 agentName(bm, action.caster_idx));
        } else {
            cs.shillelagh_turns  = 10;   // 1 minute
            cs.shillelagh_weapon = held;
            bm.setAgentStats(action.caster_idx, cs);
            const auto [nd, ds] = rules::shillelaghDie(cs);
            log_("Shillelagh: {}'s {} uses the spellcasting ability and deals {}d{} (Force or its own type) for 1 minute",
                 agentName(bm, action.caster_idx), held, nd, ds);
        }
    }

    // Time Stop (SP7, D10): the caster takes 1d4+1 turns in a row after this one.
    if (result.valid && sp.name == "Time Stop") startTimeStop(bm, action.caster_idx);

    // Etherealness (SP3, D8): the caster steps into the Border Ethereal — the DM's Untouchable
    // two-way seal. It ends by the same toggle (the DM's condition menu), not by a timer.
    if (result.valid && sp.name == "Etherealness") {
        Agent::Conditions ec = bm.getAgentConditions(action.caster_idx);
        ec.untouchable = true;
        bm.setAgentConditions(action.caster_idx, ec);
        log_("Etherealness: {} steps into the Border Ethereal (Untouchable)", agentName(bm, action.caster_idx));
    }

    // Light (SP2): the touched creature sheds Bright Light 20 ft and Dim Light 20 ft more, carried
    // with it (anchored light). Casting it again ends the caster's earlier Light.
    if (result.valid && sp.name == "Light" && !action.target_indices.empty()) {
        const int t = action.target_indices[0];
        if (t >= 0 && t < static_cast<int>(bm.placedAgents().size())) {
            std::vector<int> old_ids;
            for (const auto& le : bm.activeLightEffects())
                if (le.source_agent_idx == action.caster_idx &&
                    (le.name == "Light" || le.name == "Light (dim)"))
                    old_ids.push_back(le.id);
            for (int id : old_ids) bm.removeLightEffect(id);
            const PlacedAgent& tp = bm.placedAgents()[static_cast<std::size_t>(t)];
            const AreaOrigin ao{tp.origin, tp.agent->getSize()};
            const int dim_id = bm.placeLightEffect(
                "Light (dim)", bm.pruneBlockedCells(ao, sphereCellsAround(tp.origin.col, tp.origin.row, 40)),
                VisibilityLevel::Dim, -1, action.caster_idx, -1, t, 40);
            const int bright_id = bm.placeLightEffect(
                "Light", bm.pruneBlockedCells(ao, sphereCellsAround(tp.origin.col, tp.origin.row, 20)),
                VisibilityLevel::Clear, -1, action.caster_idx, -1, t, 20);
            if (dim_id >= 0)    result.light_effect_ids.push_back(dim_id);
            if (bright_id >= 0) result.light_effect_ids.push_back(bright_id);
            log_("Light: {} sheds Bright Light 20 ft and Dim Light 20 ft beyond", agentName(bm, t));
        }
    }

    // Weapon damage rider (RAVENLOFT M5: the Helm of Brilliance's flaming weapon): every weapon hit
    // the caster lands for the spell's duration deals the rider's extra dice.
    // An Emanation carrying a rider (Crusader's Mantle) is an aura instead: weaponRiderAura.
    if (result.valid && sp.weapon_rider.num_dice > 0 && !sp.moves_with_caster) {
        Agent::Stats cs = bm.getAgentStats(action.caster_idx);
        cs.weapon_rider_dice        = sp.weapon_rider.num_dice;
        cs.weapon_rider_die_size    = sp.weapon_rider.die_size;
        cs.weapon_rider_damage_type = static_cast<int>(sp.weapon_rider.type);
        cs.weapon_rider_turns       = std::max(1, sp.duration);
        bm.setAgentStats(action.caster_idx, cs);
        log_("{}: weapon hits deal +{}d{} extra damage ({})", agentName(bm, action.caster_idx),
             cs.weapon_rider_dice, cs.weapon_rider_die_size, sp.name);
    }

    // Hunter's Mark / Hex: set the caster's marked-target rider state (cleared on concentration
    // drop). The +Xd6 on-hit damage is applied generically in applyAttackResult. Keys on the
    // single designated target (targets[0]); Foe Slayer (Ranger L20) upgrades the die to a d10.
    if (should_concentrate && !targets.empty() &&
        (sp.name == "Hunter's Mark" || sp.name == "Hex")) {
        Agent::Stats cs = bm.getAgentStats(action.caster_idx);
        cs.hunters_mark_target    = targets[0];
        cs.hunters_mark_dice      = 1;
        cs.hex_ability            = -1;
        if (sp.name == "Hex") {
            cs.hunters_mark_die_size    = 6;
            cs.hunters_mark_damage_type = MagicDamage_t::Necrotic;  // 5
            // Hex's chosen ability rides on SpellAction::curse_choice (the GUI picker, as for
            // Antipathy/Sympathy). Unspecified (NPCs, RL, tests) → the target's weakest save:
            // ability mod + proficiency, ties to the lower ability index. Deterministic, no roll.
            if (action.curse_choice >= SaveStr && action.curse_choice <= SaveCha) {
                cs.hex_ability = action.curse_choice;
            } else {
                const Agent::Stats ts = bm.getAgentStats(targets[0]);
                const std::array<std::pair<int, bool>, 6> sv{{
                    {ts.str, ts.save_prof_str}, {ts.dex, ts.save_prof_dex}, {ts.con, ts.save_prof_con},
                    {ts.intel, ts.save_prof_intel}, {ts.wis, ts.save_prof_wis}, {ts.cha, ts.save_prof_cha}}};
                int best = 0, best_mod = 1000;
                for (int a = 0; a < 6; ++a) {
                    const auto& [score, prof] = sv[static_cast<std::size_t>(a)];
                    const int m = dndMod(score) + (prof ? ts.prof_bonus : 0);
                    if (m < best_mod) { best_mod = m; best = a; }
                }
                cs.hex_ability = best;
            }
            if (cs.hasClass(CharacterClass::Warlock) && cs.warlock_subclass == GreatOldOnePath &&
                cs.classLevel(CharacterClass::Warlock) >= 10)
                log_("Eldritch Hex: {} has Disadvantage on {} saving throws while Hexed",
                     agentName(bm, targets[0]), rules::saveAbbrev(static_cast<SaveAbility_t>(cs.hex_ability)));
        } else {  // Hunter's Mark
            cs.hunters_mark_die_size    = (cs.hasClass(CharacterClass::Ranger) &&
                                           cs.classLevel(CharacterClass::Ranger) >= 20) ? 10 : 6;  // Foe Slayer
            cs.hunters_mark_damage_type = MagicDamage_t::Force;            // 3
        }
        bm.setAgentStats(action.caster_idx, cs);
        // Hunter's Lore (Hunter L3): while a creature is marked, you know its Immunities,
        // Resistances and Vulnerabilities. Information only — written to the combat log.
        if (sp.name == "Hunter's Mark" && cs.hasClass(CharacterClass::Ranger) &&
            cs.ranger_subclass == HunterPath && cs.classLevel(CharacterClass::Ranger) >= 3) {
            const Agent::Stats ts = bm.getAgentStats(targets[0]);
            std::string imm, res, vul;
            auto add = [](std::string& out, const std::string& name) {
                out += out.empty() ? name : ", " + name;
            };
            auto sort_into = [&](const std::string& name, float m) {
                if (m == 0.0f)      add(imm, name);
                else if (m < 1.0f)  add(res, name);
                else if (m > 1.0f)  add(vul, name);
            };
            for (const auto& [name, t] : physicalDamageMap)
                sort_into(name, ts.physical_damage_multipliers[static_cast<std::size_t>(t)]);
            for (const auto& [name, t] : magicDamageMap)
                sort_into(name, ts.magic_damage_multipliers[static_cast<std::size_t>(t)]);
            log_("Hunter's Lore — {}: Immunities: {}; Resistances: {}; Vulnerabilities: {}",
                 agentName(bm, targets[0]), imm.empty() ? "none" : imm,
                 res.empty() ? "none" : res, vul.empty() ? "none" : vul);
        }
    }

    // Create persistent spell effect if spell has AoE geometry and duration > 1. A movement-ward
    // spell (Magic Circle / Hallow, Antilife Shell) is skipped here: it deals no damage, so a zone
    // effect would only spam "took 0" each turn — its behavior and rendered footprint both ride on
    // the terrain ward placed further below.
    if (result.valid && sp.duration > 1 && sp.geometry != Spell::Single &&
        !sp.creates_movement_ward && !sp.ward_blocks_living && !sp.creates_wall_terrain &&
        !sp.creates_force_wall &&
        !isTerrainShapingSpell(sp.name)) {
        std::vector<Cell> effect_cells;

        // Calculate cells based on spell geometry
        if (sp.geometry == Spell::Sphere) {
            // For a moving Sphere, center_col/center_row are the caster's origin.
            effect_cells = sphereCellsAround(center_col, center_row, sp.radius, sp.square_area);
        } else if (sp.geometry == Spell::Rectangle) {
            // Oriented wall from the aim point toward the endpoint, clamped to
            // spell.length (falls back to a centered box when unaimed).
            effect_cells = bm.wallCells(Cell{action.aoe_col, action.aoe_row},
                                        Cell{action.aoe_col2, action.aoe_row2},
                                        sp.width, sp.length);
        } else if (sp.geometry == Spell::Square) {
            double w_cells = sp.width / 5.0;
            double l_cells = sp.length / 5.0;
            int cols = bm.gridCols();
            int rows = bm.gridRows();
            // Center the square on the clicked point
            for (int c = 0; c < cols; ++c) {
                for (int r = 0; r < rows; ++r) {
                    double dx = std::abs(c - action.aoe_col);
                    double dy = std::abs(r - action.aoe_row);
                    if (dx <= w_cells / 2.0 && dy <= l_cells / 2.0) {
                        effect_cells.push_back(Cell{c, r});
                    }
                }
            }
        } else if (sp.geometry == Spell::Line) {
            int length_cells = (sp.length + 4) / 5;
            // Assume horizontal for now (can be enhanced)
            for (int c = action.aoe_col; c < action.aoe_col + length_cells; ++c) {
                effect_cells.push_back(Cell{c, action.aoe_row});
            }
        } else if (sp.geometry == Spell::Cone) {
            int length_cells = (sp.length + 4) / 5;
            // Simple cone approximation (would need direction in real implementation)
            for (int dist = 0; dist < length_cells; ++dist) {
                for (int width = -dist; width <= dist; ++width) {
                    effect_cells.push_back(Cell{action.aoe_col + dist, action.aoe_row + width});
                }
            }
        }

        // The zone is blocked by Total Cover: keep only the cells its point of origin can
        // actually reach, so a persistent area (Spirit Guardians, Cloudkill, Wall of Fire)
        // stops at a wall instead of leaking through it. Every membership test downstream —
        // begin/end of turn, entering the zone mid-move, an Emanation sweeping onto someone,
        // and the GUI overlay — reads effect.cells, so pruning here fixes all of them at once.
        effect_cells = bm.pruneBlockedCells(
            BattleMap::areaOrigin(sp, caster_pa.origin, caster_pa.agent->getSize(),
                                  Cell{center_col, center_row}),
            effect_cells);

        // Create ActiveSpellEffect if we have cells
        if (!effect_cells.empty()) {
            ActiveSpellEffect effect;
            effect.caster_idx = action.caster_idx;
            effect.spell_idx = action.spell_idx;
            effect.cast_level = std::max(action.slot_level, sp.level);
            effect.spell = sp;
            effect.cells = effect_cells;
            effect.turns_remaining = sp.duration;
            effect.effect_id = -1;  // Will be assigned by addSpellEffect
            effect.anchor_agent_idx = moving_sphere ? action.caster_idx : -1;
            [[maybe_unused]] int effect_id = bm.addSpellEffect(effect);
        }
    }

    // Terrain placement: if spell creates difficult terrain
    if (result.valid && sp.terrain_difficulty != TerrainDifficulty::Normal) {
        Cell center = Cell{action.aoe_col, action.aoe_row};
        Cell caster_origin = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].origin;
        int caster_size = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].agent->getSize();

        // A moving Sphere (Emanation, e.g. Spirit Guardians) centers its difficult terrain on
        // the caster and follows them (anchored). Other shapes place static terrain at the aim.
        std::vector<Cell> terrain_cells;
        int anchor_idx = -1, anchor_radius = 0;
        if (moving_sphere) {
            // Blocked by Total Cover like any area (filterSpellCells does this for the aimed
            // shapes below; an Emanation prunes against the caster's own footprint).
            terrain_cells = bm.pruneBlockedCells(
                AreaOrigin{caster_origin, caster_size},
                sphereCellsAround(caster_origin.col, caster_origin.row, sp.radius));
            anchor_idx    = action.caster_idx;
            anchor_radius = sp.radius;
        } else {
            Cell endpoint = Cell{action.aoe_col2, action.aoe_row2};  // for oriented walls
            auto raw_cells = bm.aoeCells(center, sp, caster_origin, endpoint, caster_size);
            terrain_cells = bm.filterSpellCells(raw_cells, caster_origin, caster_size, sp, center);
        }

        if (!terrain_cells.empty()) {
            int terrain_id = bm.placeTerrainEffect(
                sp.name, terrain_cells, sp.terrain_difficulty,
                sp.duration, action.caster_idx,
                sp.slip_save_dc, sp.slip_distance_feet,
                action.spell_idx, std::max(action.slot_level, sp.level),
                sp.requires_concentration,
                anchor_idx, anchor_radius, sp.selective_targeting);

            if (terrain_id >= 0) {
                result.terrain_effect_ids.push_back(terrain_id);

                // Slipping terrain: immediate DEX save for agents in the AoE
                if (sp.terrain_difficulty == TerrainDifficulty::Slipping) {
                    for (int i = 0; i < static_cast<int>(bm.placedAgents().size()); ++i) {
                        if (i == action.caster_idx) continue;
                        Cell agent_cell = bm.placedAgents()[static_cast<std::size_t>(i)].origin;
                        bool in_aoe = std::any_of(terrain_cells.begin(), terrain_cells.end(),
                            [&agent_cell](const Cell& c) { return c.col == agent_cell.col && c.row == agent_cell.row; });
                        if (!in_aoe) continue;
                        auto stats = getAgentStats(bm, i);
                        int dex_mod = (stats.dex - 10) / 2;
                        if (stats.dex < 10 && (stats.dex - 10) % 2 != 0) --dex_mod;  // floor for odd negative scores
                        if (stats.save_prof_dex) dex_mod += stats.prof_bonus;        // DEX save proficiency
                        RecRollScope rec_slip(*ctx_.rec_, "save", i, action.caster_idx, "Slipping terrain");   // Step 5d
                        rec_slip.ability("DEX");
                        int d20 = roll(20);
                        rec_slip.modifier("DEX save", dex_mod);
                        rec_slip.d20(d20 + dex_mod, sp.slip_save_dc, d20 + dex_mod < sp.slip_save_dc ? "fail" : "success", false, d20 == 1);
                        if (d20 + dex_mod < sp.slip_save_dc && !conditionImmune(bm, i, "Prone")) {
                            applyProne(bm, i, action.caster_idx);   // records condition_on
                            log_("Slipping terrain: {} fails DEX save (d20={}) — prone.",
                                 bm.placedAgents()[i].agent->name(), d20);
                        }
                    }
                }
            }
        }
    }

    // Movement-ward zone (Magic Circle / Hallow, D4): a timed emanation the chosen creature types
    // can't cross. Reuses the terrain-effect system (duration ticking, Dispel Magic, GUI overlay)
    // with Normal difficulty — the ward behavior rides on ward_creature_mask / ward_traps, not the
    // speed multiplier. Static Sphere centered on the aim point, Total-Cover pruned like any area.
    if (result.valid && sp.creates_movement_ward && action.ward_creature_mask != 0) {
        Cell caster_origin = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].origin;
        int  caster_size   = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].agent->getSize();
        std::vector<Cell> ward_cells = bm.pruneBlockedCells(
            BattleMap::areaOrigin(sp, caster_origin, caster_size, Cell{center_col, center_row}),
            sphereCellsAround(center_col, center_row, sp.radius));
        if (!ward_cells.empty()) {
            int ward_id = bm.placeTerrainEffect(
                sp.name, ward_cells, TerrainDifficulty::Normal,
                sp.duration, action.caster_idx,
                sp.slip_save_dc, sp.slip_distance_feet,
                action.spell_idx, std::max(action.slot_level, sp.level),
                sp.requires_concentration,
                -1, 0, false,
                action.ward_creature_mask, action.ward_traps);
            if (ward_id >= 0) {
                result.terrain_effect_ids.push_back(ward_id);
                log_("{} casts {} — a warding circle {} the chosen creature types.",
                     agentName(bm, action.caster_idx), sp.name,
                     action.ward_traps ? "traps" : "repels");
            }
        }
    }

    // Antilife Shell: a caster-anchored emanation no living creature can cross. Reuses the
    // movement-ward chokepoint (a Normal-difficulty terrain effect carrying the ward flag), but
    // wards by "alive?" (ward_all_living) instead of a creature-type mask. Anchored to the caster
    // so recomputeAnchoredEffects re-centers it as they move, like any Emanation.
    if (result.valid && sp.ward_blocks_living) {
        Cell caster_origin = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].origin;
        int  caster_size   = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].agent->getSize();
        std::vector<Cell> ward_cells = bm.pruneBlockedCells(
            AreaOrigin{caster_origin, caster_size},
            sphereCellsAround(caster_origin.col, caster_origin.row, sp.radius));
        if (!ward_cells.empty()) {
            int ward_id = bm.placeTerrainEffect(
                sp.name, ward_cells, TerrainDifficulty::Normal,
                sp.duration, action.caster_idx,
                sp.slip_save_dc, sp.slip_distance_feet,
                action.spell_idx, std::max(action.slot_level, sp.level),
                sp.requires_concentration,
                action.caster_idx, sp.radius, false,   // anchor to caster (moving emanation)
                0, false, true);                       // ward_creature_mask=0, ward_traps=false, ward_all_living=true
            if (ward_id >= 0) {
                result.terrain_effect_ids.push_back(ward_id);
                log_("{} casts {} — a shell that no living creature can cross.",
                     agentName(bm, action.caster_idx), sp.name);
            }
        }
    }

    // Wall of Stone: an oriented wall (Rectangle geometry, aimed with a second point like Wall of
    // Fire) whose cells become solid Wall terrain for the duration. Reuses the terrain-effect
    // lifecycle (duration ticking, Dispel Magic, concentration teardown, GUI overlay) with the
    // sets_wall flag — placeTerrainEffect swaps each cell to TerrainType::Wall and restores it on
    // removal, so movement/LOS/cover all block the wall with no extra plumbing. Static (unanchored).
    if (result.valid && sp.creates_wall_terrain) {
        std::vector<Cell> wall_cells = bm.wallCells(
            Cell{action.aoe_col, action.aoe_row},
            Cell{action.aoe_col2, action.aoe_row2},
            sp.width, sp.length);
        if (!wall_cells.empty()) {
            int wall_id = bm.placeTerrainEffect(
                sp.name, wall_cells, TerrainDifficulty::Normal,
                sp.duration, action.caster_idx,
                sp.slip_save_dc, sp.slip_distance_feet,
                action.spell_idx, std::max(action.slot_level, sp.level),
                sp.requires_concentration,
                -1, 0, false,
                0, false, false,
                true);                                 // sets_wall = true
            if (wall_id >= 0) {
                result.terrain_effect_ids.push_back(wall_id);
                log_("{} casts {} — a solid wall of stone rises.",
                     agentName(bm, action.caster_idx), sp.name);
            }
        }
    }

    // Wall of Force (Tier 6, Step 0 S1–S3): an invisible force wall — a line aimed with a second
    // point (Wall of Stone's wallCells), or with action.force_dome a ring of the spell's radius around
    // the aim point. Creatures in the wall's cells are pushed off first (no save), then the wall is
    // placed as a force_wall terrain effect: it ends with concentration like other terrain.
    if (result.valid && sp.creates_force_wall &&
        action.aoe_col >= 0 && action.aoe_row >= 0) {
        const Cell a{action.aoe_col, action.aoe_row};
        const Cell b{action.aoe_col2, action.aoe_row2};
        std::vector<Cell> wall, inside;
        const bool enclosed = action.force_square || action.force_dome;   // pushes in/out like a dome
        if (action.force_square)
            CombatEngine::forceSquareCells(a, wall, inside);
        else if (action.force_dome)
            CombatEngine::forceDomeCells(a, sp.radius, wall, inside);
        else
            wall = bm.wallCells(a, b.col >= 0 ? b : a, sp.width, sp.length);
        if (!wall.empty()) {
            pushOffForceWall(*this, bm, action.caster_idx, wall, inside, enclosed, a,
                             b.col >= 0 ? b : a);
            const int wall_id = bm.placeForceWall(
                sp.name, wall, sp.duration, action.caster_idx, action.spell_idx,
                std::max(action.slot_level, sp.level), sp.requires_concentration);
            if (wall_id >= 0) {
                result.terrain_effect_ids.push_back(wall_id);
                log_("{} casts {} — an invisible {} of force.", agentName(bm, action.caster_idx),
                     sp.name, action.force_square ? "box" : action.force_dome ? "dome" : "wall");
            }
        }
    }

    // Terrain group (SP4, D6): DM-click placements that reshape the map through terrain effects
    // (BattleMap::placeTerrainShape), each restored when the effect ends.
    if (result.valid && isTerrainShapingSpell(sp.name)) {
        const Cell aim{action.aoe_col, action.aoe_row};
        const Cell aim2{action.aoe_col2, action.aoe_row2};
        const auto& shaper_pa = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)];
        const int cast_lvl = std::max(action.slot_level, sp.level);
        const auto wall_i  = static_cast<int>(TerrainType::Wall);
        const auto floor_i = static_cast<int>(TerrainType::Standard);
        const std::string who = agentName(bm, action.caster_idx);
        int eff_id = -1;
        if (sp.name == "Passwall") {
            // A passage up to 5 ft wide and 20 ft deep, from the clicked wall cell toward the
            // second click: every wall cell in that strip opens for the hour (no concentration).
            // spells.json gives length 15: wallCells counts both ends, so 15 ft is 4 cells, 20 ft.
            std::vector<Cell> cells;
            std::vector<int>  paint;
            for (const Cell& c : bm.wallCells(aim, aim2, sp.width, sp.length))
                if (bm.isWallCell(c) && bm.doorAt(c) < 0) { cells.push_back(c); paint.push_back(floor_i); }
            if (!cells.empty())
                eff_id = bm.placeTerrainShape(sp.name, cells, paint, false, sp.duration,
                                              action.caster_idx, action.spell_idx, cast_lvl, false);
            if (eff_id >= 0) log_("{} casts Passwall — a passage opens through {} wall cell{}.",
                                  who, cells.size(), cells.size() == 1 ? "" : "s");
            else             log_("{} casts Passwall — there is no wall there to open.", who);
        } else if (sp.name == "Fabricate") {
            // Floor over the Water / Chasm cells in the clicked area: a bridge or a causeway. It
            // is permanent (turns -1) and not concentration.
            std::vector<Cell> cells;
            std::vector<int>  paint;
            for (const Cell& c : bm.aoeCells(aim, sp, shaper_pa.origin, aim2, shaper_pa.agent->getSize())) {
                const TerrainType t = bm.getTerrainType(c);
                if (t == TerrainType::Water || t == TerrainType::Chasm) { cells.push_back(c); paint.push_back(floor_i); }
            }
            if (!cells.empty())
                eff_id = bm.placeTerrainShape(sp.name, cells, paint, false, -1,
                                              action.caster_idx, action.spell_idx, cast_lvl, false);
            if (eff_id >= 0) log_("{} casts Fabricate — {} cell{} of water or chasm become solid floor.",
                                  who, cells.size(), cells.size() == 1 ? "" : "s");
            else             log_("{} casts Fabricate — no water or chasm there to cover.", who);
        } else if (sp.name == "Major Image") {
            // An illusory wall: blocks sight over its cube, not movement. Concentration.
            const auto cells = bm.aoeCells(aim, sp, shaper_pa.origin, aim2, shaper_pa.agent->getSize());
            if (!cells.empty())
                eff_id = bm.placeTerrainShape(sp.name, cells, {}, true, sp.duration,
                                              action.caster_idx, action.spell_idx, cast_lvl,
                                              sp.requires_concentration);
            if (eff_id >= 0) log_("{} casts Major Image — an illusory wall rises; it blocks sight but not movement.", who);
        } else if (sp.name == "Move Earth") {
            // Two clicks: the source area (first) and where it goes (second). The wall cells in the
            // source open, and the same pattern of walls rises at the destination, skipping
            // occupied and off-grid cells. Concentration; one move per cast.
            if (aim2.col < 0 || aim2.row < 0) {
                log_("{} casts Move Earth — no destination chosen.", who);
            } else {
                const int dc = aim2.col - aim.col, dr = aim2.row - aim.row;
                auto occupied = [&](Cell c) {
                    for (const auto& pa : bm.placedAgents()) {
                        if (pa.removed_from_play || !pa.agent) continue;
                        const int sz = pa.agent->getSize();
                        if (c.col >= pa.origin.col && c.col < pa.origin.col + sz &&
                            c.row >= pa.origin.row && c.row < pa.origin.row + sz) return true;
                    }
                    return false;
                };
                std::vector<Cell> cells;
                std::vector<int>  paint;
                auto put = [&](Cell c, int t) {
                    for (std::size_t k = 0; k < cells.size(); ++k)
                        if (cells[k].col == c.col && cells[k].row == c.row) { paint[k] = t; return; }
                    cells.push_back(c); paint.push_back(t);
                };
                std::vector<Cell> moved;
                for (const Cell& c : bm.aoeCells(aim, sp, shaper_pa.origin, aim2, shaper_pa.agent->getSize()))
                    if (bm.isWallCell(c) && bm.doorAt(c) < 0) { put(c, floor_i); moved.push_back(c); }
                int raised = 0;
                for (const Cell& c : moved) {
                    const Cell d{c.col + dc, c.row + dr};
                    if (d.col < 0 || d.row < 0 || d.col >= bm.gridCols() || d.row >= bm.gridRows()) continue;
                    if (occupied(d) || bm.doorAt(d) >= 0) continue;
                    put(d, wall_i);
                    ++raised;
                }
                if (!moved.empty())
                    eff_id = bm.placeTerrainShape(sp.name, cells, paint, false, sp.duration,
                                                  action.caster_idx, action.spell_idx, cast_lvl,
                                                  sp.requires_concentration);
                if (eff_id >= 0) log_("{} casts Move Earth — {} wall cell{} shift; {} rise at the destination.",
                                      who, moved.size(), moved.size() == 1 ? "" : "s", raised);
                else             log_("{} casts Move Earth — no walls in that area to move.", who);
            }
        }
        if (eff_id >= 0) result.terrain_effect_ids.push_back(eff_id);
    }

    // Light effect placement: if spell creates a light effect (e.g., Daylight, Light, Darkness)
    if (result.valid && sp.light_level >= 0) {
        Cell center = Cell{action.aoe_col, action.aoe_row};
        Cell caster_origin = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].origin;
        int caster_size = bm.placedAgents()[static_cast<std::size_t>(action.caster_idx)].agent->getSize();

        // Light effects follow the same emanation rules as terrain: moving Sphere centers on caster,
        // other shapes place static light at the aim.
        std::vector<Cell> light_cells;
        if (moving_sphere) {
            light_cells = bm.pruneBlockedCells(
                AreaOrigin{caster_origin, caster_size},
                sphereCellsAround(caster_origin.col, caster_origin.row, sp.radius));
        } else {
            Cell endpoint = Cell{action.aoe_col2, action.aoe_row2};
            auto raw_cells = bm.aoeCells(center, sp, caster_origin, endpoint, caster_size);
            light_cells = bm.filterSpellCells(raw_cells, caster_origin, caster_size, sp, center);
        }

        if (!light_cells.empty()) {
            // Light effects from spells persist for their full duration, which for
            // these spells (Darkness 10 min, Fog Cloud/Daylight 1 hr) far exceeds any
            // combat. Concentration light spells (Darkness, Fog Cloud) are removed when
            // concentration drops (dropConcentration -> removeLightEffectsBySource), so
            // they are placed as permanent (-1) here. Non-concentration light spells
            // (Daylight) also outlast combat, so they persist for the encounter.
            // spells.json carries a placeholder `duration` of 1 round for most spells;
            // a value > 1 is treated as an explicit rounds-based lifetime, otherwise the
            // effect is permanent-for-encounter rather than expiring after one round.
            int light_turns = (sp.duration > 1) ? sp.duration : -1;
            // A moving Sphere (Emanation) anchors its light to the caster so it follows them
            // (recomputeAnchoredEffects re-centers it on every move / turn start).
            int light_anchor_idx    = moving_sphere ? action.caster_idx : -1;
            int light_anchor_radius = moving_sphere ? sp.radius : 0;
            int light_id = bm.placeLightEffect(
                sp.name, light_cells,
                static_cast<VisibilityLevel>(sp.light_level),
                light_turns, action.caster_idx,
                /*see_through_agent_idx=*/-1,
                light_anchor_idx, light_anchor_radius);

            if (light_id >= 0) {
                result.light_effect_ids.push_back(light_id);
            }
        }
    }

    // If caster was hidden and cast a spell, reveal them
    if (result.valid && action.caster_idx >= 0 && action.caster_idx < static_cast<int>(agents.size())) {
        const Agent::Conditions& caster_cond = agents[static_cast<std::size_t>(action.caster_idx)].agent->getConditions();
        if (caster_cond.hidden) {
            Agent::Conditions cond = bm.getAgentConditions(action.caster_idx);
            cond.hidden = false;
            bm.setAgentConditions(action.caster_idx, cond);
            log_("{} is no longer hidden", agents[static_cast<std::size_t>(action.caster_idx)].agent->name());
        }
    }

    // Decrement resources (uses or spell slots) after successful cast. A Call Lightning re-bolt is no
    // cast: it spends nothing and doesn't count as the turn's leveled spell.
    if (result.valid && !action.rebolt) {
        PlacedAgent& pa = bm.placedAgentMut(action.caster_idx);
        Spell& spell_mut = pa.spells[static_cast<std::size_t>(action.spell_idx)];
        Agent::Stats& stats = pa.agent->getStats();

        const bool from_item = spell_mut.item_source != Spell::NoItem;

        // Mark leveled spell cast (once per turn, even if upcasted). An item cast expends no slot,
        // so the one-slot-per-turn rule doesn't see it (ENSPELLED D2); a granted free cast neither.
        if (sp.level > 0 && !from_item && !action.use_grant) {
            stats.markLeveledSpellCast(sp.level);
        }

        if (action.use_grant) {
            // Granted spell (D3): one of its free casts per Long Rest, no slot.
            const bool arcanum = stats.isArcanumSpell(spell_mut.name);
            stats.spendGrantedFree(spell_mut.name);
            if (arcanum)
                log_("{} casts {} as a Mystic Arcanum (no slot; back on a Long Rest)",
                     agentName(bm, action.caster_idx), spell_mut.name);
            else
                log_("{} casts {} without a slot ({} free left)", agentName(bm, action.caster_idx),
                     spell_mut.name, stats.grantedFreeLeft(spell_mut.name));
        } else if (from_item) {
            // Enspelled item: spend the item's use or charges (E2). The state lives on the item, so
            // it travels with it (D0).
            if (ItemSpells* is = rules::itemSpellsFor(pa, spell_mut)) {
                is->spend(spell_mut.name, spell_mut.item_charge_cost);
                if (spell_mut.item_charge_cost > 0)
                    log_("{} spends {} charge(s) of {} ({}/{} left)", agentName(bm, action.caster_idx),
                         spell_mut.item_charge_cost, spell_mut.item_name, is->charges, is->charges_max);
                else
                    log_("{} casts {} from {}", agentName(bm, action.caster_idx), spell_mut.name,
                         spell_mut.item_name);
            }
        } else if (!spell_mut.resource_name.empty()) {
            // Class feature: spend its named resource (e.g. Channel Divinity) instead of a slot.
            // A species pool (Breath Weapon, SP5) is a Stats counter, not a Resource.
            int cost = std::max(1, spell_mut.resource_cost);
            if (stats.speciesPoolLeft(spell_mut.resource_name) >= 0) {
                stats.spendSpeciesPool(spell_mut.resource_name, cost);
                log_("{} spends {} {} ({} left)", agentName(bm, action.caster_idx), cost,
                     spell_mut.resource_name, stats.speciesPoolLeft(spell_mut.resource_name));
            } else {
                Resource* res = stats.getResource(spell_mut.resource_name);
                if (res) res->spend(cost);
                log_("{} spends {} {}", agentName(bm, action.caster_idx), cost, spell_mut.resource_name);
            }
        } else if (stats.is_npc) {
            // NPC: decrement N/day uses
            if (spell_mut.uses_max > 0) {
                spell_mut.uses_remaining = std::max(0, spell_mut.uses_remaining - 1);
            }
            // Recharge breath weapon: once cast it's expended until a d6 ≥ recharge_min at the
            // caster's turn start restores it (beginTurn). Independent of the N/day cap above.
            if (spell_mut.recharge_min > 0) {
                spell_mut.expended = true;
            }
        } else {
            // Player: decrement spell slot (if not a cantrip). A free cast (e.g. Mantle of Majesty's
            // Command) skips the slot decrement entirely — the caller still charges the action economy.
            int slot_level = action.slot_level > 0 ? action.slot_level : sp.level;
            if (!action.free_cast && slot_level > 0 && slot_level <= 9) {
                auto& slots = stats.spell_slots_remaining;
                slots[static_cast<std::size_t>(slot_level - 1)] =
                    std::max(0, slots[static_cast<std::size_t>(slot_level - 1)] - 1);

                // Wizard Diviner L6: Expert Divination
                // Cast Divination spell with L2+ slot → regain highest-level lower-level slot (max L5)
                if (stats.hasClass(Wizard) && stats.wizard_subclass == DivinierPath &&
                    spell_mut.school == Spell::Divination && slot_level >= 2) {
                    log_("[EXPERT DIVINATION] Restoring spell slot for spell: {}", spell_mut.name);
                    // Find highest expended lower-level slot (capped at L5)
                    int restore_level = -1;
                    for (int lvl = std::min(5, slot_level - 1); lvl >= 1; --lvl) {
                        if (slots[static_cast<std::size_t>(lvl - 1)] <
                            stats.spell_slots_max[static_cast<std::size_t>(lvl - 1)]) {
                            restore_level = lvl;
                            break;
                        }
                    }
                    if (restore_level > 0) {
                        slots[static_cast<std::size_t>(restore_level - 1)]++;
                        log_("{} Expert Divination: restored 1 level {} spell slot", agentName(bm, action.caster_idx), restore_level);
                    }
                }

                // Wizard Abjurer L3+: Arcane Ward auto-charging
                // Cast abjuration spell → Ward gains 2 × spell slot level (capped at max)
                if (stats.hasClass(Wizard) && stats.wizard_subclass == AbjurerPath &&
                    stats.classLevel(CharacterClass::Wizard) >= 3 && spell_mut.school == Spell::Abjuration) {
                    int max_ward = 2 * stats.classLevel(CharacterClass::Wizard) + (stats.intel - 10) / 2;
                    int ward_gain = 2 * slot_level;
                    stats.temp_hp = std::min(stats.temp_hp + ward_gain, max_ward);
                    log_("{} Arcane Ward charged: +{} HP ({}/{})", agentName(bm, action.caster_idx), ward_gain, stats.temp_hp, max_ward);
                }
            }
        }

        // Persist stats back to battle map after modifications
        bm.setAgentStats(action.caster_idx, stats);
    }

    // Battle Magic (Valor Bard L14+): casting a Bard spell via the Magic action sets a flag
    // enabling a bonus-action weapon attack. Gate on Valor L14+ (no class-feature check; we
    // assume this is called only for Bard spells; the GUI enforces that).
    if (result.valid && !action.rebolt && caster_pa.agent->getStats().hasClass(CharacterClass::Bard) &&
        caster_pa.agent->getStats().bard_subclass == ValorPath &&
        caster_pa.agent->getStats().classLevel(CharacterClass::Bard) >= 14) {
        Agent::Conditions c = bm.getAgentConditions(action.caster_idx);
        c.battle_magic_available = true;
        bm.setAgentConditions(action.caster_idx, c);
        log_("{} casts a Bard spell (Battle Magic available for bonus-action weapon attack)",
             agentName(bm, action.caster_idx));
    }

    return result;
}

std::vector<int> CombatEngine::availableCastableSpells(
        const BattleMap& bm, int agent_idx) const
{
    return castableSpellIndices(bm, agent_idx, /*own_turn=*/true);
}

std::vector<int> CombatEngine::reactionCastableSpells(
        const BattleMap& bm, int agent_idx) const
{
    return castableSpellIndices(bm, agent_idx, /*own_turn=*/false);
}

std::vector<int> CombatEngine::castableSpellIndices(
        const BattleMap& bm, int agent_idx, bool own_turn) const
{
    std::vector<int> result;
    const auto& agents = bm.placedAgents();

    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size()))
        return result;

    const PlacedAgent& pa = agents[static_cast<std::size_t>(agent_idx)];
    const Agent::Stats& stats = pa.agent->getStats();
    const auto& spells = pa.spells;
    if (rules::wildShapeBarsSpells(stats)) return result;

    for (size_t i = 0; i < spells.size(); ++i) {
        const Spell& spell = spells[i];

        // Death-burst spells (e.g. Balor Death Throes) live in the creature's own spell list so
        // resolveDeathBurst can find and detonate them on 0 HP — but they are NEVER voluntarily
        // cast. They ship as level-0 catalog entries (casting_time "Special", which the enum can't
        // represent, so it degrades to Action), which would otherwise slot them in here as at-will
        // cantrip AoEs and let the NPC automation blast them every turn. Gate them out by name.
        if (!stats.death_burst_spell.empty() && spell.name == stats.death_burst_spell)
            continue;

        // Enspelled item: castable iff the item can pay (E2). Ahead of every other branch, and
        // exempt from the one-leveled-spell-per-turn rule (D2).
        if (spell.item_source != Spell::NoItem) {
            if (rules::itemSpellCastable(pa, spell))
                result.push_back(static_cast<int>(i));
            continue;
        }

        // Class feature: castable iff its named resource has enough charges.
        if (!spell.resource_name.empty()) {
            const int cost = std::max(1, spell.resource_cost);
            const int pool = stats.speciesPoolLeft(spell.resource_name);   // SP5 species pool
            const Resource* res = pool >= 0 ? nullptr : stats.getResource(spell.resource_name);
            if (pool >= 0 ? pool >= cost : (res && res->current >= cost))
                result.push_back(static_cast<int>(i));
            continue;
        }

        // Cantrips (level 0) are always available — EXCEPT limited-use / recharge NPC actions.
        // Breath weapons ship as level-0 catalog spells that carry uses_max / recharge_min (see
        // NPC_USES_RECHARGE_PLAN.md); those are NOT at-will, so they must fall through to the NPC
        // uses/expended gate below rather than being offered unconditionally. Without this an
        // expended breath keeps showing as castable and the automation re-casts it every turn.
        if (spell.level == 0 &&
            !(stats.is_npc && (spell.uses_max > 0 || spell.recharge_min > 0))) {
            result.push_back(static_cast<int>(i));
            continue;
        }

        // Granted spell (SPECIES_PLAN.md D3): a free cast left makes it castable, and it takes no
        // slot, so the one-slot-per-turn rule below doesn't see it.
        if (!stats.is_npc && stats.grantedFreeLeft(spell.name) > 0) {
            result.push_back(static_cast<int>(i));
            continue;
        }
        // T7.6: a spent Mystic Arcanum waits for a Long Rest; a slot never casts it.
        if (stats.isArcanumSpell(spell.name)) continue;

        // Check leveled spell per-turn rule (the caster's own turn only)
        if (own_turn && !stats.canCastLeveledSpell()) {
            continue;  // Already cast a leveled spell this turn
        }

        if (stats.is_npc) {
            // NPC: need remaining uses and not waiting on a recharge (breath weapons).
            if (spell.uses_max > 0 && spell.uses_remaining > 0 && !spell.expended) {
                result.push_back(static_cast<int>(i));
            }
        } else {
            // Player: need a spell slot at spell.level or higher
            bool hasSlot = false;
            for (int lvl = spell.level; lvl <= 9; ++lvl) {
                if (stats.spell_slots_remaining[static_cast<size_t>(lvl - 1)] > 0) {
                    hasSlot = true;
                    break;
                }
            }
            if (hasSlot) {
                result.push_back(static_cast<int>(i));
            }
        }
    }

    return result;
}

bool CombatEngine::repeatTargetSpell(const Spell& sp) noexcept
{
    // Darts, rays and beams: each one is aimed separately and may hit the same creature.
    return sp.name == "Magic Missile" || sp.name == "Scorching Ray" || sp.name == "Eldritch Blast";
}

bool CombatEngine::twinnableSpell(const Spell& sp) noexcept
{
    if (sp.geometry == Spell::Single) return true;
    return sp.geometry == Spell::Multiple && sp.targets_per_upcast_level > 0 && !repeatTargetSpell(sp);
}

int CombatEngine::getNumTargetsForSpell(const Spell& sp, int slot_level,
                                        int caster_level, bool twinned) const noexcept
{
    // Eldritch Blast beams scale with CHARACTER level (cantrip), not slot level.
    if (sp.name == "Eldritch Blast" && caster_level >= 0) {
        int beams = 1;
        if (caster_level >= 5)  ++beams;
        if (caster_level >= 11) ++beams;
        if (caster_level >= 17) ++beams;
        return beams;
    }

    // For Multiple geometry spells, calculate targets based on upcast level
    if (sp.geometry != Spell::Multiple) {
        // Single geometry normally targets exactly one creature. Twinned Spell (Sorcerer
        // Metamagic, SRD p.66) grants one ADDITIONAL target for a spell that can otherwise
        // hit only one creature — the classic case (Charm Person, Haste, Ray of Frost). The
        // bump is scoped to target COUNT only; it does NOT raise the slot's upcast damage.
        if (sp.geometry == Spell::Single)
            return twinned ? 2 : 1;
        return 0;  // AoE geometries are never "single-target" and can't be twinned.
    }

    // Multiple geometry: num_targets + (slot_level - spell.level) * targets_per_upcast_level
    int num_targets = sp.num_targets;
    if (slot_level > 0 && slot_level > sp.level) {
        num_targets += (slot_level - sp.level) * sp.targets_per_upcast_level;
    }
    if (twinned) num_targets += 1;  // Twinned Spell: one extra creature this cast.
    return std::max(1, num_targets);  // Always at least 1 target
}

int CombatEngine::effectiveSpellRange(const BattleMap& bm, int caster_idx, const Spell& sp) const noexcept
{
    const auto& agents = bm.placedAgents();
    if (caster_idx < 0 || static_cast<std::size_t>(caster_idx) >= agents.size())
        return sp.range;
    const Agent::Stats& cs = agents[static_cast<std::size_t>(caster_idx)].agent->getStats();

    // Eldritch Spear (code 2): the chosen damage cantrip's range increases by 30 ft
    // per Warlock level (RAW requires a 10+ ft ranged cantrip — Eldritch Blast qualifies).
    if (sp.name == "Eldritch Blast" && cs.hasClass(CharacterClass::Warlock) &&
        cs.hasInvocation(2) && sp.range >= 10) {
        return sp.range + 30 * cs.classLevel(CharacterClass::Warlock);
    }

    // Spell Sniper (general feat): a spell that requires an attack roll gains +60 ft of range
    // (only when it already has a meaningful ranged distance, excluding Touch/Self spells).
    if (sp.attack_type == Spell::AttackRoll && sp.range >= 10 && cs.hasFeat("Spell Sniper")) {
        return sp.range + 60;
    }
    return sp.range;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Spell effects & zones
// ─────────────────────────────────────────────────────────────────────────────

void CombatEngine::applySpellEffect(BattleMap& bm, const ActiveSpellEffect& effect, int target_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || static_cast<std::size_t>(target_idx) >= agents.size())
        return;

    Agent::Stats target_stats = bm.getAgentStats(target_idx);
    const Spell& sp = effect.spell;
    RecActScope rec_act(*ctx_.rec_, effect.caster_idx, target_idx, sp.name);   // Step 5d

    // Save-for-half: a damaging zone with a Save attack type lets the target make a
    // saving throw each time the effect is applied (half damage on success).
    const bool do_save = (sp.attack_type == Spell::Save && sp.type != Spell::Heal);
    bool saved = false;
    if (do_save) {
        const Agent& tgt = *agents[static_cast<std::size_t>(target_idx)].agent;
        const Agent::Conditions& tc = tgt.getConditions();

        // Auto-fail STR/DEX saves while paralyzed/stunned/unconscious.
        const bool auto_fail = (tc.paralyzed || tc.stunned || tc.unconscious) &&
                               (sp.save_ability == SaveStr || sp.save_ability == SaveDex);

        bool adv = tgt.hasAdvantage();
        bool dis = tgt.hasDisadvantage();
        // Restrained: Disadvantage on DEX saving throws.
        if (sp.save_ability == SaveDex && tc.restrained)
            dis = true;
        // Barbarian Danger Sense (L2+): advantage on DEX saves unless incapacitated.
        if (sp.save_ability == SaveDex && !tc.incapacitated &&
            target_stats.hasClass(CharacterClass::Barbarian) && target_stats.classLevel(CharacterClass::Barbarian) >= 2)
            adv = true;
        // Fey Wanderer Beguiling Twist (L7): Advantage on a save vs a spell that applies
        // Charmed or Frightened (this is the Save-for-half site; the condition reuses tr.saved).
        bool charm_fear = false;
        for (const auto& c : sp.conditions)
            if (c.condition_name == "Charmed" || c.condition_name == "Frightened") {
                charm_fear = true;
                if (conditionSaveAdvantage(bm, target_idx, c.condition_name)) adv = true;
            }
        // Vistani Curse of Weakness: Disadvantage on saves tied to the cursed ability.
        if (curseSaveDisadvantage(bm, target_idx, sp.save_ability)) dis = true;

        RecRollScope rec_save(*ctx_.rec_, "save", target_idx, effect.caster_idx, sp.name);   // Step 5d
        rec_save.ability(rules::saveAbbrev(sp.save_ability));
        int save_d20;
        if (auto_fail)       save_d20 = 1;
        else                 save_d20 = d20TestFor(bm, target_idx, adv, dis);
        // Clockwork L14 Trance of Order: floor the saver's own d20 (9-or-lower → 10), but never an
        // automatic failure.
        if (!auto_fail) {
            const int floored = target_stats.applyTranceFloor(save_d20);
            if (floored != save_d20) ctx_.rec_->replaced(save_d20, floored, "Trance of Order");
            save_d20 = floored;
        }
        if (auto_fail) ctx_.rec_->replaced(0, 1, "automatic failure");

        int dc = 0;
        if (effect.caster_idx >= 0 && static_cast<std::size_t>(effect.caster_idx) < agents.size()) {
            // The cast's own DC: an item's spell_dc (ENSPELLED D1), else 8 + PB + the caster's
            // spellcasting modifier + bonuses. (It used the caster's score in the SAVE's ability.)
            dc = rules::spellSaveDcFor(agents[static_cast<std::size_t>(effect.caster_idx)], sp);
        }
        const int smod = auto_fail ? 0 : saveModFor(bm, target_idx, sp.save_ability);
        saved = !auto_fail && (save_d20 + smod >= dc);
        if (RecRoll* rr = rec_save.get()) rr->kept = save_d20;
        rec_save.d20(save_d20 + smod, dc, saved ? "success" : "fail", false, save_d20 == 1);
        if (saved && charm_fear) charmFearSaveSucceeded(bm, target_idx);   // Beguiling Twist's trigger
    }
    RecRollScope rec_zdmg(*ctx_.rec_, "damage", effect.caster_idx, target_idx, sp.name);   // Step 5d

    // Calculate total by rolling all damage types and applying multipliers (then halving on a save).
    // The caster's Elemental Adept / Poisoner can ignore the target's Resistance on a damaging zone.
    const Agent::Stats zone_caster =
        (effect.caster_idx >= 0 && static_cast<std::size_t>(effect.caster_idx) < agents.size())
            ? bm.getAgentStats(effect.caster_idx) : Agent::Stats{};
    int total = 0;
    for (const auto& roll_info : sp.magic_damage_rolls) {
        std::vector<int> zdice;  // per-type dice (discarded; rollSpellTypeDamage applies treat-1-as-2)
        int type_damage = rollSpellTypeDamage(zone_caster, roll_info.type, roll_info.num_dice,
                                              roll_info.die_size, zdice, true);
        type_damage += roll_info.bonus;
        float multiplier = effectiveMagicDamageMult(zone_caster, target_stats, roll_info.type, true, &bm, target_idx);
        int modified = static_cast<int>(static_cast<float>(type_damage) * multiplier);
        if (saved) modified /= 2;
        total += modified;
    }
    for (const auto& roll_info : sp.physical_damage_rolls) {
        int type_damage = 0;
        for (int i = 0; i < roll_info.num_dice; ++i) type_damage += roll(roll_info.die_size);
        type_damage += roll_info.bonus;
        float multiplier = target_stats.physical_damage_multipliers[roll_info.type];
        int modified = static_cast<int>(static_cast<float>(type_damage) * multiplier);
        if (saved) modified /= 2;
        total += modified;
    }

    // Rogue Evasion / Shield Master Interpose Shield on a DEX save (D4).
    if (do_save && sp.save_ability == SaveDex)
        total = applyDexSaveForHalf(bm, target_idx, saved, total, !sp.no_damage_on_save);

    // Log the effect
    const char* verb = (sp.type == Spell::Heal) ? "healed" : "took";
    if (do_save)
        log_("{} {} {} from {} ({} save)", agents[static_cast<std::size_t>(target_idx)].agent->name(),
             verb, total, sp.name, saved ? "made" : "failed");
    else
        log_("{} {} {} from {}", agents[static_cast<std::size_t>(target_idx)].agent->name(), verb, total, sp.name);

    // Apply damage or healing
    if (sp.type == Spell::Heal) {
        healAgent(bm, target_idx, total);
    } else {
        damageAgent(bm, target_idx, total);
        processDamageTaken(bm, target_idx, total, magicTypeMaskFromSpell(sp));  // zone damage ends/triggers on-damage conditions + regen interrupts
        // damageAgent only drops concentration at 0 HP; marking unconscious/dead is the caller's
        // job. Unlike an attack, a zone tick (Spirit Guardians, Cloudkill, …) has no post-hit
        // resolution step, so do it here — otherwise a creature killed purely by zone damage is
        // never marked dead and its corpse lingers on the map (NPCs die outright in applyUnconscious).
        if (bm.getAgentStats(target_idx).hp_cur <= 0) {
            Agent::Conditions tc = bm.getAgentConditions(target_idx);
            if (!tc.unconscious && !tc.dead) applyUnconscious(bm, target_idx);
        }
    }

    // T7.3: a failed save against the tick applies the spell's conditions (Yolande's Prone and
    // 10-ft push, Lightning Ring's Deafened). Older zones keep theirs to the cast.
    if (sp.zone_conditions && do_save && !saved && sp.type == Spell::Harm &&
        bm.getAgentStats(target_idx).hp_cur > 0)
        applyZoneConditions(bm, effect, target_idx);
}

void CombatEngine::applyZoneConditions(BattleMap& bm, const ActiveSpellEffect& effect, int target_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    const Spell& sp = effect.spell;
    const bool caster_ok = effect.caster_idx >= 0 &&
                           static_cast<std::size_t>(effect.caster_idx) < agents.size();
    for (const AttackCondition& c : sp.conditions) {
        if (!c.requires_save) continue;
        if (c.condition_name == "Push") {
            if (!caster_ok || c.push_ft <= 0) continue;
            const PlacedAgent& cpa = agents[static_cast<std::size_t>(effect.caster_idx)];
            const int moved = bm.forceMoveAgent(target_idx, cpa.origin, c.push_ft, false,
                                                cpa.agent->getSize());
            if (moved > 0)
                log_("{} is pushed {} ft by {}", agentName(bm, target_idx), moved * 5, sp.name);
            continue;
        }
        if (conditionImmune(bm, target_idx, c.condition_name)) continue;
        if (c.condition_name == "Prone") {
            if (!bm.getAgentConditions(target_idx).prone) {
                applyProne(bm, target_idx, effect.caster_idx);
                log_("{} is knocked Prone by {}", agentName(bm, target_idx), sp.name);
            }
            continue;
        }
        ActiveAgentCondition cond;
        cond.agent_idx         = target_idx;
        cond.caster_idx        = effect.caster_idx;
        cond.spell_idx         = effect.spell_idx;
        cond.cast_level        = effect.cast_level;
        cond.condition_name    = c.condition_name;
        cond.save_ability      = c.save_ability;
        cond.on_damage         = c.on_damage;
        cond.turns_remaining   = c.condition_duration > 0 ? c.condition_duration : sp.duration;
        cond.save_dc           = caster_ok ? rules::spellSaveDcFor(agents[static_cast<std::size_t>(effect.caster_idx)], sp) : 10;
        cond.save_repeat_turns = c.save_repeat_turns;
        cond.save_at_end_of_turn = c.save_at_end_of_turn;
        cond.next_save_turn    = c.save_repeat_turns < 0 ? -1 : 0;
        (void)addAgentCondition(bm, cond);
        log_("{} is {} by {}", agentName(bm, target_idx), c.condition_name, sp.name);
    }
}

int CombatEngine::emanationHitDamage(BattleMap& bm, int attacker, int target, bool critical,
                                     MagicDamage_t& type_out) noexcept
{
    const auto& agents = bm.placedAgents();
    const auto n = static_cast<int>(agents.size());
    if (attacker < 0 || attacker >= n || target < 0 || target >= n || attacker == target) return 0;
    const PlacedAgent& tpa = agents[static_cast<std::size_t>(target)];
    for (const ActiveSpellEffect& eff : bm.activeSpellEffects()) {
        const Spell& sp = eff.spell;
        if (sp.emanation_hit_dice <= 0 || eff.caster_idx != attacker ||
            eff.anchor_agent_idx != attacker || !footprintOverlapsCells(tpa, eff.cells))
            continue;
        const Agent::Stats as = bm.getAgentStats(attacker);
        const Agent::Stats ts = bm.getAgentStats(target);
        // The element the target takes the most from (user, 2026-12-17: no per-attack prompt).
        MagicDamage_t best = MagicDamage_t::Acid;
        float best_mult = -1.0f;
        for (MagicDamage_t t : {MagicDamage_t::Acid, MagicDamage_t::Cold, MagicDamage_t::Fire,
                                MagicDamage_t::Lightning}) {
            const float m = effectiveMagicDamageMult(as, ts, t, true, &bm, target);
            if (m > best_mult) { best_mult = m; best = t; }
        }
        int dice = sp.emanation_hit_dice +
                   std::max(0, eff.cast_level - sp.level) * sp.upcast_dice_bonus;
        if (critical) dice *= 2;
        RecRollScope rec(*ctx_.rec_, "damage", attacker, target, sp.name);   // Step 5d
        std::vector<int> rolled;
        const int raw = rollSpellTypeDamage(as, best, dice, sp.emanation_hit_die, rolled, true);
        const int dmg = static_cast<int>(static_cast<float>(raw) * best_mult);
        rec.total(dmg);
        type_out = best;
        const char* tname = best == MagicDamage_t::Acid ? "Acid" : best == MagicDamage_t::Cold ? "Cold"
                          : best == MagicDamage_t::Fire ? "Fire" : "Lightning";
        log_("{}: +{} {} ({}d{}) to {} in the Emanation", sp.name, dmg, tname,
             dice, sp.emanation_hit_die, agentName(bm, target));
        return dmg;
    }
    return 0;
}

bool CombatEngine::zoneSparesTarget(const BattleMap& bm, const ActiveSpellEffect& effect,
                                    int target_idx) const noexcept
{
    // A creature is never caught in its own Emanation/zone.
    if (target_idx == effect.caster_idx) return true;

    // A zone limited to some creature types (the Helm of Brilliance's Undead-only aura) spares
    // everyone else.
    if (effect.spell.affects_creature_mask &&
        !(bm.getAgentStats(target_idx).creatureTypeMask() & effect.spell.affects_creature_mask))
        return true;

    // Forcecage Box (10-ft solid): a persistent zone can't reach across the wall either — spare a
    // sealed occupant from a zone cast by someone outside (and vice versa). Same two-way seal as
    // direct spells/attacks.
    if (sealedApart(bm, effect.caster_idx, target_idx)) return true;
    // Globe of Invulnerability (SP6): the barrier's area is excluded from a lower-level spell's
    // area cast from outside it.
    if (rules::globeShields(bm, effect.caster_idx, target_idx, effect.cast_level)) return true;

    const Spell& sp = effect.spell;
    // A neutral (faction 0) caster has no allies, so it keeps the legacy "affect everyone in
    // the area" behavior — no regression for un-teamed encounters / old saves.
    const int caster_faction = bm.getAgentFaction(effect.caster_idx);

    // Faction rule 3 — beneficial (Heal) zones only affect the caster's allies (incl. self).
    if (sp.type == Spell::Heal && caster_faction != 0 &&
        !areAllies(bm, effect.caster_idx, target_idx))
        return true;

    // Faction rule 2 — "creatures of your choice" harmful zones (selective_targeting, e.g.
    // Spirit Guardians) intrinsically spare the caster's allies. Ordinary zones (Wall of Fire)
    // leave selective_targeting false → friendly fire stays ON.
    if (sp.type == Spell::Harm && sp.selective_targeting && caster_faction != 0 &&
        areAllies(bm, effect.caster_idx, target_idx))
        return true;

    // "Each creature (other than you)" (Entangle): the caster is never caught in its own zone.
    if (sp.excludes_caster && target_idx == effect.caster_idx)
        return true;

    // Evoker safe targets are fully excluded from this caster's AoE/zone effects.
    if (effects_.isSafeTarget(effect.caster_idx, target_idx))
        return true;

    return false;
}

bool CombatEngine::applyZoneIfNewThisTurn(BattleMap& bm, const ActiveSpellEffect& effect, int target_idx) noexcept
{
    const int64_t key = SpellEffectStore::zoneKey(effect.effect_id, target_idx);
    if (effects_.zoneAppliedOnTurn(key, ctx_.turnCounter_))
        return false;  // already applied to this target by this effect this turn
    applySpellEffect(bm, effect, target_idx);
    effects_.markZoneApplied(key, ctx_.turnCounter_);
    return true;
}

// Re-center any persistent Sphere effects anchored to this agent on their current
// position. Called when the agent moves and at the start of their turn so an
// Emanation (e.g. Spirit Guardians) tracks the caster.
void CombatEngine::recomputeAnchoredEffects(BattleMap& bm, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size())) return;
    const Cell origin = agents[static_cast<std::size_t>(agent_idx)].origin;
    const int  size   = agents[static_cast<std::size_t>(agent_idx)].agent->getSize();

    // An Emanation is re-traced from wherever the caster now stands, so its Total-Cover
    // pruning has to be redone too: walking behind a pillar shrinks the zone, stepping back
    // out restores it. Same origin for the spell, terrain and light footprints below.
    const AreaOrigin area_origin{origin, size};
    auto emanationCells = [&](int radius_ft, bool square = false) {
        return bm.pruneBlockedCells(area_origin,
                                    sphereCellsAround(origin.col, origin.row, radius_ft, square));
    };

    struct EmanationUpdate { int id; int radius_ft; bool square; };
    std::vector<EmanationUpdate> to_update;
    for (const auto& eff : bm.activeSpellEffects())
        if (eff.anchor_agent_idx == agent_idx)
            to_update.push_back({eff.effect_id, eff.spell.radius, eff.spell.square_area});

    for (const auto& u : to_update)
        bm.setSpellEffectCells(u.id, emanationCells(u.radius_ft, u.square));

    // The Emanation's difficult-terrain footprint (e.g. Spirit Guardians' halved Speed) is a
    // separate anchored terrain effect — re-center it on the caster too.
    std::vector<std::pair<int, int>> terrain_to_update;  // (terrain_effect_id, radius_ft)
    for (const auto& te : bm.activeTerrainEffects())
        if (te.anchor_agent_idx == agent_idx)
            terrain_to_update.emplace_back(te.id, te.anchor_radius_ft);

    for (const auto& [id, radius] : terrain_to_update)
        bm.setTerrainEffectCells(id, emanationCells(radius));

    // A light-emitting Emanation (e.g. DaylightEmanation's Sunlight) anchored to this agent
    // follows them the same way — re-center its footprint on the caster.
    std::vector<std::pair<int, int>> light_to_update;  // (light_effect_id, radius_ft)
    for (const auto& le : bm.activeLightEffects())
        if (le.anchor_agent_idx == agent_idx)
            light_to_update.emplace_back(le.id, le.anchor_radius_ft);

    for (const auto& [id, radius] : light_to_update)
        bm.setLightEffectCells(id, emanationCells(radius));
}

void CombatEngine::tickEffects(BattleMap& bm)
{
    auto agents = bm.placedAgents();
    for (auto& fx : effects_.mutableActiveEffects()) {
        if (fx.turns_remaining <= 0) continue;
        --fx.turns_remaining;

        if (fx.target_idx < 0 || fx.target_idx >= static_cast<int>(agents.size())) continue;
        Agent::Stats s = bm.getAgentStats(fx.target_idx);

        RecRollScope rec_roll(*ctx_.rec_, fx.spell.type == Spell::Heal ? "healing" : "damage", fx.caster_idx, fx.target_idx, fx.spell.name);   // Step 5d
        std::vector<int> dice;
        int total = 0;

        // Roll per-damage-type damage
        // Roll per-damage-type damage and apply target's multipliers. The caster's Elemental Adept /
        // Poisoner can ignore the target's Resistance on this ticking effect.
        const Agent::Stats tick_caster =
            (fx.caster_idx >= 0 && static_cast<std::size_t>(fx.caster_idx) < agents.size())
                ? bm.getAgentStats(fx.caster_idx) : Agent::Stats{};
        for (const auto& roll_info : fx.spell.magic_damage_rolls) {
            int type_damage = rollSpellTypeDamage(tick_caster, roll_info.type, roll_info.num_dice,
                                                  roll_info.die_size, dice, true);
            float multiplier = effectiveMagicDamageMult(tick_caster, s, roll_info.type, true, &bm, fx.target_idx);
            int modified_damage = static_cast<int>(static_cast<float>(type_damage) * multiplier);
            total += modified_damage;
        }
        for (const auto& roll_info : fx.spell.physical_damage_rolls) {
            int type_damage = 0;
            for (int i = 0; i < roll_info.num_dice; ++i) {
                int d = roll(roll_info.die_size);
                dice.push_back(d);
                type_damage += d;
            }
            // Apply target's resistance/vulnerability/immunity multiplier
            float multiplier = s.physical_damage_multipliers[roll_info.type];
            int modified_damage = static_cast<int>(static_cast<float>(type_damage) * multiplier);
            total += modified_damage;
        }

        if (fx.spell.type == Spell::Heal) {
            if (!s.cant_heal) s.hp_cur = std::min(s.hp_max, s.hp_cur + std::max(0, total));
        }
        else {
            int damage = std::max(0, total);
            // Temporary HP absorbs damage first, then overflow damages hp_cur
            int overflow = std::max(0, damage - s.temp_hp);
            s.temp_hp = std::max(0, s.temp_hp - damage);
            s.hp_cur = std::max(0, s.hp_cur - overflow);
        }

        bm.setAgentStats(fx.target_idx, s);
        if (fx.spell.type != Spell::Heal)
            processDamageTaken(bm, fx.target_idx, std::max(0, total), magicTypeMaskFromSpell(fx.spell));
        else
            reviveOnHeal(bm, fx.target_idx);   // delayed/area heal can revive a downed target
    }

    effects_.eraseExpiredEffects();
}

const std::vector<ActiveEffect>& CombatEngine::activeEffects() const noexcept
{
    return effects_.activeEffects();
}

void CombatEngine::clearEffects() noexcept
{
    effects_.clearEffectsAndZones();
    ctx_.turnCounter_ = 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Concentration
// ─────────────────────────────────────────────────────────────────────────────

ConcentrationSaveResult CombatEngine::concentrationSave(
        BattleMap& bm, int agent_idx, int damage_taken)
{
    ConcentrationSaveResult r;
    Agent::Conditions cond = bm.getAgentConditions(agent_idx);
    if (!cond.concentrating) return r;

    r.checked    = true;
    r.spell_name = cond.concentrating_on;
    r.save_dc    = std::max(10, damage_taken / 2);

    // Apply advantage/disadvantage from agent conditions
    bool has_adv = cond.has_advantage;
    {
        Agent::Stats cs = bm.getAgentStats(agent_idx);
        if (cs.hasClass(CharacterClass::Warlock) && cs.hasInvocation(3))
            has_adv = true;  // Eldritch Mind
        if (cs.hasFeat("War Caster"))
            has_adv = true;  // War Caster: Advantage on concentration saves
    }
    bool has_dis = cond.has_disadvantage;
    foldHeldAdvantage(bm, agent_idx, has_adv, has_dis);   // Tides of Chaos, Lucky
    RecRollScope rec_roll(*ctx_.rec_, "concentration", agent_idx, -1, r.spell_name);   // Step 5d
    rec_roll.ability("CON");
    if (has_adv) ctx_.rec_->advSource(+1, "Advantage");
    if (has_dis) ctx_.rec_->advSource(-1, "Disadvantage");
    int save_d20 = d20TestFor(bm, agent_idx, has_adv, has_dis);   // adv+dis cancel; Luck
    // Clockwork L14 Trance of Order: floor the sorcerer's own d20 (9-or-lower → 10) on this
    // concentration save (a D20 Test). No auto-fail path here.
    if (const int floored = bm.getAgentStats(agent_idx).applyTranceFloor(save_d20); floored != save_d20) {
        ctx_.rec_->replaced(save_d20, floored, "Trance of Order");
        save_d20 = floored;
    }
    r.save_d20   = save_d20;

    Agent::Stats s = bm.getAgentStats(agent_idx);
    int con_mod = (s.con - 10) / 2;
    if (s.con < 10 && (s.con - 10) % 2 != 0) --con_mod;
    con_mod += s.save_prof_con ? s.prof_bonus : 0;
    // Synaptic Static (T7.1): a fresh 1d6 off the save to keep concentration.
    if (s.synaptic_static) {
        const int static_d6 = roll(6);
        con_mod -= static_d6;
        if (rec_roll.get()) rec_roll.modifier("Synaptic Static", -static_d6);
        log_("Synaptic Static: -{} to {}'s concentration save", static_d6, agentName(bm, agent_idx));
    }
    r.con_mod = con_mod;
    r.passed  = (r.save_d20 + con_mod >= r.save_dc);
    if (rec_roll.get()) {
        rec_roll.modifier("CON save", con_mod);
        if (RecRoll* rr = rec_roll.get()) rr->kept = save_d20;
        rec_roll.d20(save_d20 + con_mod, r.save_dc, r.passed ? "success" : "fail", false, save_d20 == 1);
    }

    if (!r.passed) {
        r.concentration_lost = true;
        // Route through the full cascade (terrain + spell effects + spell-applied conditions +
        // summon dismissal), not a bare flag-clear — otherwise a failed save here would leak
        // a caster's zones/summons. Mirrors checkConcentrationOnDamage.
        (void)dropConcentration(bm, agent_idx);
    }
    return r;
}

ConcentrationSpec CombatEngine::buildConcentrationSpec(const BattleMap& bm, int target_idx,
                                                       int damager_idx) const noexcept
{
    ConcentrationSpec c;
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || static_cast<std::size_t>(target_idx) >= agents.size()) return c;
    const PlacedAgent& pa = agents[static_cast<std::size_t>(target_idx)];
    const Agent::Conditions& cond = pa.agent->getConditions();
    if (!cond.concentrating) return c;   // not concentrating, no save needed
    const Agent::Stats& cs = pa.agent->getStats();
    // Relentless Hunter (Ranger L13+): taking damage can't break your concentration on Hunter's Mark.
    if (cs.hasClass(CharacterClass::Ranger) && cs.classLevel(CharacterClass::Ranger) >= 13 &&
        cond.concentrating_on == "Hunter's Mark")
        return c;
    c.applies = true;
    c.con_mod = (cs.con - 10) / 2;
    if (cs.con < 10 && (cs.con - 10) % 2 != 0) --c.con_mod;   // floor for odd negative scores
    if (cs.save_prof_con) c.con_mod += cs.prof_bonus;         // CON save proficiency
    // War Caster (feat) or the Eldritch Mind invocation → Advantage; Mage Slayer (feat) on the
    // damager → Disadvantage (Concentration Breaker). They cancel if both apply.
    c.war_caster  = cs.hasFeat("War Caster") || (cs.hasClass(CharacterClass::Warlock) && cs.hasInvocation(3));
    c.mage_slayer = damager_idx >= 0 && static_cast<std::size_t>(damager_idx) < agents.size() &&
                    bm.getAgentStats(damager_idx).hasFeat("Mage Slayer");
    c.d20 = d20SpecFor(bm, target_idx);
    // A reaction's pending Portent / Bardic bonus would reach this roll through roll(20) on the
    // first die only; the forecast leaves those transient one-shots out (known_limitations).
    c.d20.pending_portent = -1;
    c.d20.roll_bonus      = 0;
    return c;
}

bool CombatEngine::checkConcentrationOnDamage(BattleMap& bm, int target_idx, int damage, int damager_idx) noexcept
{
    const ConcentrationSpec spec = buildConcentrationSpec(bm, target_idx, damager_idx);
    if (!spec.applies) return false;
    const PlacedAgent& pa = bm.placedAgents()[static_cast<std::size_t>(target_idx)];
    const Agent::Conditions& cond = pa.agent->getConditions();
    const Agent::Stats& cstats = pa.agent->getStats();

    // DC is 10 or half damage, whichever is higher
    int dc = std::max(10, damage / 2);
    const int con_mod = spec.con_mod;
    const bool adv = spec.war_caster, dis = spec.mage_slayer;
    // The encounter record (Step 5d): the Concentration save, caused by the damager.
    RecRollScope rec_roll(*ctx_.rec_, "concentration", target_idx, damager_idx, cond.concentrating_on);
    rec_roll.ability("CON");
    if (adv) ctx_.rec_->advSource(+1, cstats.hasFeat("War Caster") ? "War Caster" : "Eldritch Mind");
    if (dis) ctx_.rec_->advSource(-1, "Mage Slayer");
    int save_roll = d20TestFor(bm, target_idx, adv, dis);   // adv+dis cancel; Luck
    int save_total = save_roll + con_mod;
    rec_roll.modifier("CON save", con_mod);
    rec_roll.d20(save_total, dc, save_total >= dc ? "success" : "fail", false, save_roll == 1);

    if (save_total >= dc) {
        log_("Concentration save: {} rolled {} + {} = {} vs DC {} — HELD",
             pa.agent->name(), save_roll, con_mod, save_total, dc);
        return false;  // Save succeeded
    }

    log_("Concentration save: {} rolled {} + {} = {} vs DC {} — BROKEN",
         pa.agent->name(), save_roll, con_mod, save_total, dc);

    // Concentration lost — fully drop it (terrain + spell effects + spell-applied conditions + flags).
    (void)dropConcentration(bm, target_idx);
    return true;  // Concentration was lost
}

DropConcentrationResult CombatEngine::dropConcentration(BattleMap& bm, int agent_idx)
{
    auto agents = bm.placedAgents();
    if (agent_idx < 0 || agent_idx >= static_cast<int>(agents.size()))
        return {};
    Agent::Conditions cond = bm.getAgentConditions(agent_idx);
    if (!cond.concentrating)
        return {};

    DropConcentrationResult result;
    result.dropped    = true;
    result.spell_name = cond.concentrating_on;
    ctx_.rec_->effect("concentration_end", agent_idx, agent_idx, result.spell_name);   // Step 5d

    // 1. Remove this caster's concentration terrain only (leave non-concentration
    //    timed terrain, e.g. Grease, which is not a concentration spell in 5e).
    for (const auto& eff : bm.activeTerrainEffects()) {
        if (eff.source_agent_idx == agent_idx && eff.requires_concentration)
            result.removed_terrain_ids.push_back(eff.id);
    }
    for (int tid : result.removed_terrain_ids)
        bm.removeTerrainEffect(tid);

    // 2. Remove this caster's concentration spell-effects only
    for (const auto& eff : bm.activeSpellEffects()) {
        if (eff.caster_idx == agent_idx && eff.spell.requires_concentration)
            result.removed_spell_effect_ids.push_back(eff.effect_id);
    }
    for (int eid : result.removed_spell_effect_ids)
        bm.removeSpellEffect(eid);

    // 2a. Remove this caster's concentration light effects (Darkness, Fog Cloud, etc.)
    [[maybe_unused]] auto removed_light_ids = bm.removeLightEffectsBySource(agent_idx);

    // 3. Remove conditions applied by this agent's concentration spells. removeAgentCondition fires
    //    onConditionEnded, the single teardown chokepoint, which REVERSES the condition's effect on
    //    the target (clears incapacitated/charmed/etc. flags so speed/actions are restored) — without
    //    it, e.g. Hypnotic Pattern targets would stay Incapacitated with speed 0 after concentration
    //    drops. Collect first, then remove, so the list isn't mutated mid-iteration.
    const auto& spells = bm.getAgentSpells(agent_idx);
    for (const auto& ac : conditions_.all()) {
        if (ac.caster_idx == agent_idx &&
            ac.spell_idx >= 0 && ac.spell_idx < static_cast<int>(spells.size()) &&
            spells[static_cast<std::size_t>(ac.spell_idx)].requires_concentration) {
            result.removed_condition_ids.push_back(ac.condition_id);
        }
    }
    for (int cid : result.removed_condition_ids)
        removeAgentCondition(bm, cid);

    // 4. Clear C++ concentration state
    const bool was_mantle_majesty       = (cond.concentrating_on == "Mantle of Majesty");
    const bool was_unbreakable_majesty  = (cond.concentrating_on == "Unbreakable Majesty");
    cond.concentrating    = false;
    cond.concentrating_on = {};
    bm.setAgentConditions(agent_idx, cond);

    // 4a. Mantle of Majesty's "unearthly appearance" window IS the concentration — end it when
    //     concentration drops (a later concentration spell, or a damage-broken save).
    if (was_mantle_majesty) {
        Agent::Stats ms = bm.getAgentStats(agent_idx);
        if (ms.mantle_majesty_turns > 0) {
            ms.mantle_majesty_turns = 0;
            bm.setAgentStats(agent_idx, ms);
            log_("{}'s unearthly appearance fades (Mantle of Majesty ends)", agentName(bm, agent_idx));
        }
    }

    // 4a'. Unbreakable Majesty's "majestic presence" window IS the concentration — end it the
    //      same way (mirrors Mantle of Majesty above).
    if (was_unbreakable_majesty) {
        Agent::Stats ms = bm.getAgentStats(agent_idx);
        if (ms.majestic_presence_turns > 0) {
            ms.majestic_presence_turns = 0;
            bm.setAgentStats(agent_idx, ms);
            log_("{}'s majestic presence fades (Unbreakable Majesty ends)", agentName(bm, agent_idx));
        }
    }

    // 4b. Clear the Hunter's Mark / Hex marked-target rider. The mark is only ever set by those
    //     concentration spells, and a creature concentrates on one spell at a time, so dropping
    //     concentration always ends the mark.
    if (Agent::Stats cs = bm.getAgentStats(agent_idx); cs.hunters_mark_target >= 0 || cs.hex_ability >= 0) {
        cs.hunters_mark_target = -1;
        cs.hex_ability         = -1;   // Eldritch Hex ends with the spell
        bm.setAgentStats(agent_idx, cs);
    }

    // 5. Dismiss this caster's summoned creatures. They are TOMBSTONED
    //    (removed_from_play = true), not erased from placedAgents_, so every
    //    index reference (caster_idx / agent_idx / initiative) stays valid.
    //    The GUI skips removed_from_play agents in turns and rendering.
    //    EXCEPTION: the Trickery Cleric's Invoke Duplicity illusion is NOT a concentration effect
    //    (Channel Divinity, 1-minute fixed duration), so losing concentration must not dismiss it.
    //    Nor is any fixed-duration summon (summon_rounds_left > 0 — Fey Reinforcements' 1-minute
    //    Summon Fey); its own timer ends it (beginTurn).
    //    Only the summons of the DROPPED spell go (summon_spell == result.spell_name): a Primal
    //    Companion, Pact familiar, Find Steed or Find Familiar is no concentration effect and
    //    survives the caster dropping Bless (SP8a; before, every summon of the caster went).
    {
        auto summons = bm.placedAgents();
        for (int i = 0; i < static_cast<int>(summons.size()); ++i) {
            const auto& s = summons[static_cast<std::size_t>(i)];
            if (s.summoner_idx == agent_idx && !s.removed_from_play &&
                s.summon_spell == result.spell_name &&
                s.summon_spell != "Invoke Duplicity" && s.summon_rounds_left <= 0) {
                bm.setAgentRemovedFromPlay(i, true);
                result.dismissed_summons.push_back(i);
            }
        }
        // A dismissed summon's hold on others ends with it (an Engulfed creature is no longer
        // Restrained once the elemental is gone, D12).
        for (int i : result.dismissed_summons)
            releaseAgentInfluence(bm, i);
    }

    return result;
}

namespace {
// One dispellable structure before grouping — a creature condition, a persistent spell zone, or a
// terrain footprint. Structures with the same (owner, spell_idx) collapse into one DispelCandidate.
struct DispelRef {
    enum Kind { Condition = 0, SpellEffect = 1, Terrain = 2 };
    Kind        kind;
    int         id;          // condition_id / effect_id / terrain id
    int         owner;       // source caster (-1 = unknown / DM)
    int         spell_idx;   // grouping key (-1 = ungroupable → its own candidate)
    int         level;       // effective level for the dispel check
    std::string label;       // display name
};

// Group refs into candidates, preserving first-seen order. Refs sharing (owner, spell_idx>=0)
// merge; a ref with spell_idx<0 always becomes its own candidate. A group's level is the highest
// among its refs (the hardest check gates the whole spell).
std::vector<DispelCandidate> groupDispelRefs(
    const CombatEngine& eng, const BattleMap& bm, int dispel_caster,
    const std::vector<DispelRef>& refs)
{
    std::vector<DispelCandidate>    out;
    std::vector<std::pair<int,int>> keys;   // parallel to out
    int synthetic = -1;                     // unique key generator for ungroupable refs
    for (const auto& r : refs) {
        const std::pair<int,int> key = (r.spell_idx >= 0)
            ? std::make_pair(r.owner, r.spell_idx)
            : std::make_pair(r.owner, synthetic--);
        int found = -1;
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == key) { found = static_cast<int>(i); break; }
        if (found < 0) {
            DispelCandidate c;
            c.label         = r.label;
            c.owner_idx     = r.owner;
            c.level         = r.level;
            c.spell_key     = r.spell_idx;
            c.owner_is_ally = (r.owner >= 0 && dispel_caster >= 0
                               && eng.areAllies(bm, dispel_caster, r.owner));
            keys.push_back(key);
            out.push_back(std::move(c));
            found = static_cast<int>(out.size()) - 1;
        } else if (r.level > out[static_cast<std::size_t>(found)].level) {
            out[static_cast<std::size_t>(found)].level = r.level;
        }
        DispelCandidate& c = out[static_cast<std::size_t>(found)];
        if      (r.kind == DispelRef::Condition)   c.condition_ids.push_back(r.id);
        else if (r.kind == DispelRef::SpellEffect) c.spell_effect_ids.push_back(r.id);
        else                                       c.terrain_ids.push_back(r.id);
    }
    return out;
}
}  // namespace

// Effective level of an effect for Dispel: its recorded cast_level ([[cast_level_tracking]]), else
// the source caster's stored level for that spell (a base-level cast records cast_level 0).
static int dispelEffectLevel(const BattleMap& bm, int src_caster, int src_spell, int recorded)
{
    if (recorded > 0) return recorded;
    if (src_caster >= 0 && src_caster < static_cast<int>(bm.placedAgents().size()) && src_spell >= 0) {
        const auto& sp_list = bm.getAgentSpells(src_caster);
        if (src_spell < static_cast<int>(sp_list.size()))
            return sp_list[static_cast<std::size_t>(src_spell)].level;
    }
    return 1;   // conservative floor when the source can't be resolved
}

std::vector<DispelCandidate>
CombatEngine::dispelCandidatesOnAgent(BattleMap& bm, int caster_idx, int target_idx) noexcept
{
    std::vector<DispelRef> refs;
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return {};

    // Spell-applied conditions on the target (caster_idx>=0 → spell-applied, not innate).
    for (const auto& ac : conditions_.all()) {
        if (ac.agent_idx != target_idx || ac.caster_idx < 0) continue;
        refs.push_back({DispelRef::Condition, ac.condition_id, ac.caster_idx, ac.spell_idx,
                        dispelEffectLevel(bm, ac.caster_idx, ac.spell_idx, ac.cast_level),
                        ac.condition_name});
    }
    // Persistent spell effects anchored to (moving with) the target — a buff Sphere on it.
    for (const auto& eff : bm.activeSpellEffects()) {
        if (eff.anchor_agent_idx != target_idx) continue;
        refs.push_back({DispelRef::SpellEffect, eff.effect_id, eff.caster_idx, eff.spell_idx,
                        eff.cast_level > 0 ? eff.cast_level : eff.spell.level, eff.spell.name});
    }
    return groupDispelRefs(*this, bm, caster_idx, refs);
}

std::vector<DispelCandidate>
CombatEngine::dispelCandidatesAtCell(BattleMap& bm, int caster_idx, int col, int row) noexcept
{
    std::vector<DispelRef> refs;
    const int flat = row * bm.gridCols() + col;

    // Persistent AoE zones (Hunger of Hadar damage, Cloudkill, …) covering the cell.
    for (const auto& eff : bm.activeSpellEffects()) {
        if (eff.anchor_agent_idx >= 0) continue;   // a buff Sphere on a creature — dispel via the creature
        bool over = false;
        for (const auto& c : eff.cells) if (c.col == col && c.row == row) { over = true; break; }
        if (!over) continue;
        refs.push_back({DispelRef::SpellEffect, eff.effect_id, eff.caster_idx, eff.spell_idx,
                        eff.cast_level > 0 ? eff.cast_level : eff.spell.level, eff.spell.name});
    }
    // Spell-sourced difficult terrain (Web, Grease, Spike Growth, the HoH sphere) over the cell.
    for (const auto& te : bm.activeTerrainEffects()) {
        if (te.source_agent_idx < 0 && te.spell_idx < 0) continue;  // DM-painted / mundane: not magic
        if (te.anchor_agent_idx >= 0) continue;                     // moving emanation — dispel via its creature
        if (te.force_wall) continue;                                // Wall of Force: Dispel Magic can't end it
        if (std::find(te.cell_indices.begin(), te.cell_indices.end(), flat) == te.cell_indices.end())
            continue;
        refs.push_back({DispelRef::Terrain, te.id, te.source_agent_idx, te.spell_idx,
                        dispelEffectLevel(bm, te.source_agent_idx, te.spell_idx, te.cast_level),
                        te.name});
    }
    return groupDispelRefs(*this, bm, caster_idx, refs);
}

bool CombatEngine::applyDispelCandidate(BattleMap& bm, int caster_idx,
                                        const DispelCandidate& c, int slot_level) noexcept
{
    RecRollScope rec_roll(*ctx_.rec_, "check", caster_idx, -1, "Dispel Magic");   // Step 5d
    const auto& agents = bm.placedAgents();
    if (caster_idx < 0 || caster_idx >= static_cast<int>(agents.size())) return false;

    // Auto-end at level <= slot; else d20 + spellcasting ability mod vs DC 10 + level.
    bool ok;
    if (c.level <= slot_level) {
        log_("{} dispels {} (level {} <= slot {})",
             agentName(bm, caster_idx), c.label, c.level, slot_level);
        ok = true;
    } else {
        const Agent::Stats& cs = bm.getAgentStats(caster_idx);
        int abil_score = 10;
        switch (cs.spellcasting_ability) {
            case 0: abil_score = cs.str;   break;
            case 1: abil_score = cs.dex;   break;
            case 2: abil_score = cs.con;   break;
            case 3: abil_score = cs.intel; break;
            case 4: abil_score = cs.wis;   break;
            case 5: abil_score = cs.cha;   break;
            default: break;
        }
        const int abil_mod = abilityMod(abil_score);
        const int dc    = 10 + c.level;
        const int d     = roll(20);
        const int total = d + abil_mod;
        ok = total >= dc;
        log_("{} attempts to dispel {}: d20({}) + mod({}) = {} vs DC {} — {}",
             agentName(bm, caster_idx), c.label, d, abil_mod, total, dc, ok ? "success" : "failure");
    }
    if (!ok) return false;

    // Snapshot-then-remove: removeAgentCondition mutates conditions_.all() (a Haste teardown
    // even ADDS the lethargy condition), so the id list must be captured before we start erasing.
    for (int id : c.condition_ids)    removeAgentCondition(bm, id);   // routes onConditionEnded teardown
    for (int id : c.spell_effect_ids) bm.removeSpellEffect(id);
    for (int id : c.terrain_ids)      bm.removeTerrainEffect(id);

    // Clear a now-empty concentration for the spell we just ended (guards spell_key<0 internally).
    endDispelledConcentration(bm, {{c.owner_idx, c.spell_key}});
    return true;
}

void CombatEngine::dispelSelected(BattleMap& bm, int caster_idx,
                                  const std::vector<int>& condition_ids,
                                  const std::vector<int>& spell_effect_ids,
                                  const std::vector<int>& terrain_ids, int slot_level) noexcept
{
    // Resolve the chosen ids back to refs (dropping any that no longer exist), group by spell, roll.
    std::vector<DispelRef> refs;
    for (int id : condition_ids)
        for (const auto& ac : conditions_.all())
            if (ac.condition_id == id && ac.caster_idx >= 0) {
                refs.push_back({DispelRef::Condition, ac.condition_id, ac.caster_idx, ac.spell_idx,
                                dispelEffectLevel(bm, ac.caster_idx, ac.spell_idx, ac.cast_level),
                                ac.condition_name});
                break;
            }
    for (int id : spell_effect_ids)
        for (const auto& eff : bm.activeSpellEffects())
            if (eff.effect_id == id) {
                refs.push_back({DispelRef::SpellEffect, eff.effect_id, eff.caster_idx, eff.spell_idx,
                                eff.cast_level > 0 ? eff.cast_level : eff.spell.level, eff.spell.name});
                break;
            }
    for (int id : terrain_ids)
        for (const auto& te : bm.activeTerrainEffects())
            if (te.id == id && !te.force_wall) {   // Wall of Force: Dispel Magic can't end it
                refs.push_back({DispelRef::Terrain, te.id, te.source_agent_idx, te.spell_idx,
                                dispelEffectLevel(bm, te.source_agent_idx, te.spell_idx, te.cast_level),
                                te.name});
                break;
            }

    auto candidates = groupDispelRefs(*this, bm, caster_idx, refs);
    if (candidates.empty()) {
        log_("{} finds no magic to dispel", agentName(bm, caster_idx));
        return;
    }
    for (const auto& c : candidates)
        applyDispelCandidate(bm, caster_idx, c, slot_level);
}

void CombatEngine::dispelMagic(BattleMap& bm, int caster_idx, int target_idx, int slot_level) noexcept
{
    const auto& agents = bm.placedAgents();
    if (caster_idx < 0 || caster_idx >= static_cast<int>(agents.size())) return;
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return;

    const auto candidates = dispelCandidatesOnAgent(bm, caster_idx, target_idx);
    if (candidates.empty()) {
        log_("{} finds no magic to dispel on {}",
             agentName(bm, caster_idx), agentName(bm, target_idx));
        return;
    }
    for (const auto& c : candidates)
        applyDispelCandidate(bm, caster_idx, c, slot_level);
}

void CombatEngine::endDispelledConcentration(
    BattleMap& bm, const std::vector<std::pair<int,int>>& ended_owner_spell) noexcept
{
    // For each original caster whose concentration spell we ended, drop the flag only if NOTHING
    // owned by (caster, spell_idx) remains anywhere on the map — a partial dispel (one of several
    // Bless targets, or one cell of a larger zone) must leave that caster still concentrating.
    const auto& agents = bm.placedAgents();
    for (const auto& [owner, spell_idx] : ended_owner_spell) {
        if (owner < 0 || owner >= static_cast<int>(agents.size()) || spell_idx < 0) continue;
        const auto& sp_list = bm.getAgentSpells(owner);
        if (spell_idx >= static_cast<int>(sp_list.size())) continue;
        if (!sp_list[static_cast<std::size_t>(spell_idx)].requires_concentration) continue;

        Agent::Conditions oc = bm.getAgentConditions(owner);
        if (!oc.concentrating) continue;

        bool remains = false;
        for (const auto& ac : conditions_.all())
            if (ac.caster_idx == owner && ac.spell_idx == spell_idx) { remains = true; break; }
        if (!remains)
            for (const auto& eff : bm.activeSpellEffects())
                if (eff.caster_idx == owner && eff.spell_idx == spell_idx) { remains = true; break; }
        if (!remains)
            for (const auto& te : bm.activeTerrainEffects())
                if (te.source_agent_idx == owner && te.spell_idx == spell_idx) { remains = true; break; }

        if (!remains) {
            log_("{}'s concentration on {} ends (dispelled)",
                 agentName(bm, owner), oc.concentrating_on);
            oc.concentrating    = false;
            oc.concentrating_on = {};
            bm.setAgentConditions(owner, oc);
        }
    }
}

void CombatEngine::dispelMagicAtCell(BattleMap& bm, int caster_idx, int col, int row, int slot_level) noexcept
{
    const auto& agents = bm.placedAgents();
    if (caster_idx < 0 || caster_idx >= static_cast<int>(agents.size())) return;

    const auto candidates = dispelCandidatesAtCell(bm, caster_idx, col, row);
    if (candidates.empty()) {
        log_("{} finds no magic to dispel at ({}, {})", agentName(bm, caster_idx), col, row);
        return;
    }
    for (const auto& c : candidates)
        applyDispelCandidate(bm, caster_idx, c, slot_level);
}

bool CombatEngine::canMoveHuntersMark(const BattleMap& bm, int caster_idx) const
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (caster_idx < 0 || caster_idx >= n) return false;
    const Agent::Stats cs = bm.getAgentStats(caster_idx);
    const int mark = cs.hunters_mark_target;
    if (mark < 0 || mark >= n || cs.hp_cur <= 0) return false;
    const Agent::Conditions cc = bm.getAgentConditions(caster_idx);
    if (!cc.concentrating ||
        (cc.concentrating_on != "Hunter's Mark" && cc.concentrating_on != "Hex")) return false;
    if (cc.incapacitated || cc.unconscious || cc.dead) return false;
    if (!hasBonusAction(bm, caster_idx)) return false;
    // The mark moves only once its creature has dropped to 0 HP (or left play).
    return agents[static_cast<std::size_t>(mark)].removed_from_play ||
           bm.getAgentStats(mark).hp_cur <= 0;
}

bool CombatEngine::canMoveHuntersMarkTo(const BattleMap& bm, int caster_idx, int target_idx) const
{
    if (!canMoveHuntersMark(bm, caster_idx)) return false;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (target_idx < 0 || target_idx >= n || target_idx == caster_idx) return false;
    const PlacedAgent& tp = agents[static_cast<std::size_t>(target_idx)];
    if (tp.removed_from_play || bm.getAgentStats(target_idx).hp_cur <= 0) return false;
    if (!canPerceiveTarget(bm, caster_idx, target_idx)) return false;
    const PlacedAgent& cp = agents[static_cast<std::size_t>(caster_idx)];
    return footprintDistance(cp.origin, cp.agent->getSize(), tp.origin, tp.agent->getSize()) * 5 <= 90;
}

bool CombatEngine::moveHuntersMark(BattleMap& bm, int caster_idx, int target_idx)
{
    if (!canMoveHuntersMarkTo(bm, caster_idx, target_idx)) return false;
    (void)spendBonusAction(bm, caster_idx);
    Agent::Stats cs = bm.getAgentStats(caster_idx);
    cs.hunters_mark_target = target_idx;
    bm.setAgentStats(caster_idx, cs);
    log_("{} moves {} to {}", agentName(bm, caster_idx),
         bm.getAgentConditions(caster_idx).concentrating_on, agentName(bm, target_idx));
    return true;
}

void CombatEngine::clearAllConcentration(BattleMap& bm)
{
    for (int i = 0; i < static_cast<int>(bm.placedAgents().size()); ++i) {
        if (bm.getAgentConditions(i).concentrating)
            (void)dropConcentration(bm, i);  // cascades: terrain + spell effects + conditions + flag
    }
}

void CombatEngine::clearSpellConditionEffect(BattleMap& bm, const ActiveAgentCondition& cond) noexcept
{
    const auto& agents = bm.placedAgents();
    if (cond.agent_idx < 0 || cond.agent_idx >= static_cast<int>(agents.size())) return;
    const std::string& n = cond.condition_name;
    // Incapacitated is one flag shared by every condition that implies it. When one of them ends,
    // another may still hold the creature (Command's 1-turn Incapacitated expiring under Hold
    // Person's Paralyzed): the flag, and the zero Speed, stay until the last one ends.
    auto still_incapacitated = [&](const Agent::Conditions& ac) {
        if (ac.paralyzed || ac.stunned || ac.unconscious || ac.petrified) return true;
        for (const auto& o : conditions_.all()) {
            if (o.agent_idx != cond.agent_idx || o.condition_id == cond.condition_id) continue;
            const std::string& on = o.condition_name;
            if (on == "Paralyzed" || on == "Stunned" || on == "Incapacitated" ||
                on == "Unconscious" || on == "Banished" || on == "HasteLethargy" ||
                on == "Petrified") return true;
        }
        return false;
    };
    // Bless (Phase 1) — buff flag lives on Stats, not Conditions. Clear it on every end path
    // (concentration drop, duration expiry, Dispel Magic, death) so the +1d4 never lingers.
    if (n == "Blessed") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.blessed = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    // Bane — mirror of Blessed. Clear the -1d4 flag on every end path (concentration drop,
    // duration expiry, Dispel Magic, death) so the penalty never lingers.
    if (n == "Baned") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.baned = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    // Synaptic Static (T7.1) — clear the -1d6 on every end path.
    if (n == "SynapticStatic") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.synaptic_static = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    // Power Word Pain (T7.1) — the pain ends, and the Charmed it brought with it unless another
    // Charmed condition still holds the creature.
    if (n == "Pained") {
        Agent::Conditions pc = bm.getAgentConditions(cond.agent_idx);
        pc.pained = false;
        bool other_charm = false;
        for (const auto& o : conditions_.all())
            if (o.agent_idx == cond.agent_idx && o.condition_id != cond.condition_id &&
                o.condition_name == "Charmed") other_charm = true;
        if (!other_charm) { pc.charmed = false; pc.charmed_by = -1; }
        bm.setAgentConditions(cond.agent_idx, pc);
        return;
    }
    // Blade Ward — clear the attackers' -1d4 on every end path (concentration drop, expiry, Dispel).
    // Banished — restore the Untouchable flag and lift the incapacitation, then bring the creature
    // back. The Banishment spell's planar clause: an extraplanar creature whose banishment EXPIRED
    // (turns_remaining ran out, i.e. the full duration — every early end path such as a dropped
    // concentration or Dispel Magic removes it with turns left) is sent home instead.
    if (n == "Banished") {
        Agent::Conditions ac = bm.getAgentConditions(cond.agent_idx);
        ac.untouchable   = cond.banish_prev_untouchable;
        ac.incapacitated = still_incapacitated(ac);
        bm.setAgentConditions(cond.agent_idx, ac);
        constexpr uint32_t kHomeTypes = CT_Aberration | CT_Celestial | CT_Elemental |
                                        CT_Fey | CT_Fiend;
        const bool extraplanar =
            (bm.getAgentStats(cond.agent_idx).creatureTypeMask() & kHomeTypes) != 0;
        if (cond.banish_sends_home && cond.turns_remaining <= 0 && extraplanar) {
            (void)dropConcentration(bm, cond.agent_idx);
            bm.setAgentRemovedFromPlay(cond.agent_idx, true);
            log_("Banishment: {} stayed banished for the full minute and doesn't return — it is "
                 "sent to a plane associated with its creature type", agentName(bm, cond.agent_idx));
            return;
        }
        if (!ac.incapacitated) restoreMovementAfterIncapacitation(bm, cond.agent_idx);
        returnFromBanishment(bm, cond.agent_idx);
        return;
    }
    if (n == "BladeWarded") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.blade_warded = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    // Forcecage — release the creature: clear the trap flag (canAgentMove is free again) and the
    // stored escape DC. Runs on every end path (duration expiry, Dispel Magic, death, or a successful
    // teleport escape which removes the condition via teleportAgent).
    if (n == "Forcecaged") {
        Agent::Conditions cc = bm.getAgentConditions(cond.agent_idx);
        cc.forcecaged       = false;
        cc.forcecage_dc     = 0;
        cc.forcecage_sealed = false;
        bm.setAgentConditions(cond.agent_idx, cc);
        return;
    }
    // Haste (Phase 2) teardown — reverse every buff exactly, then inflict the end-of-spell lethargy
    // on EVERY end path (concentration drop, duration expiry, Dispel Magic, death). Adding a
    // condition here is safe: onConditionEnded (this method's only caller) always runs deferred,
    // after conditions_.all() has been rebuilt. Suppress the lethargy when the target is
    // already dead — the Vistani-kickback gate is the precedent.
    if (n == "Hasted") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.hasted) {
            st.ac_temporary_modifications -= 2;
            st.speed_walk       -= st.haste_speed_bonus;
            st.haste_speed_bonus = 0;
            st.save_advantage_mask &= ~(1 << SaveDex);
            st.hasted = false;
            st.haste_action_available = false;
            bm.setAgentStats(cond.agent_idx, st);

            Agent::Conditions cc = bm.getAgentConditions(cond.agent_idx);
            if (!cc.dead && st.hp_cur > 0) {
                ActiveAgentCondition leth;
                leth.agent_idx        = cond.agent_idx;
                leth.caster_idx       = cond.agent_idx;  // self-inflicted → ticks on the target's turn
                leth.condition_name   = "HasteLethargy";
                leth.turns_remaining  = 1;               // "until the end of its next turn"
                leth.save_repeat_turns = -1;             // no save; don't let beginTurn strip it early
                leth.next_save_turn    = -1;
                (void)addAgentCondition(bm, leth);
            }
        }
        return;
    }
    // Aid (Phase 3) teardown — give back EXACTLY the HP maximum Aid granted (stored in aid_hp_bonus,
    // not recomputed), on every end path (duration expiry, Dispel Magic, death). Current HP is only
    // clamped down if it now exceeds the lowered maximum; a target that spent the bonus HP simply keeps
    // its lower current total.
    if (n == "Aided") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.aid_hp_bonus != 0) {
            st.hp_max      -= st.aid_hp_bonus;
            st.aid_hp_bonus = 0;
            st.hp_cur       = std::min(st.hp_cur, st.effectiveMaxHp());
            bm.setAgentStats(cond.agent_idx, st);
        }
        return;
    }
    // ── Tier 1 spell buff/debuff teardowns (SPELL_IMPLEMENTATION_PLAN.md) ──────
    // Each reverses exactly what addAgentCondition set, on EVERY end path (duration expiry,
    // Dispel Magic, concentration drop, death cleanup).
    if (n == "Longstriding") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.speed_walk       -= st.longstrider_bonus;
        st.longstrider_bonus = 0;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "ExpeditiousRetreat") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.expeditious_retreat) {   // only strip Cunning Action if THIS spell granted it
            st.has_cunning_action  = false;
            st.expeditious_retreat = false;
            bm.setAgentStats(cond.agent_idx, st);
        }
        return;
    }
    if (n == "InvestitureFlame") {   // T7.4: put back what the spell replaced
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.investiture_fire_saved >= 0.0f) st.magic_damage_multipliers[Fire] = st.investiture_fire_saved;
        if (st.investiture_cold_saved >= 0.0f) st.magic_damage_multipliers[Cold] = st.investiture_cold_saved;
        st.investiture_fire_saved = -1.0f;
        st.investiture_cold_saved = -1.0f;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "InvestitureWind") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.ranged_attackers_disadvantage = false;
        if (st.investiture_fly_saved >= 0) {
            st.speed_fly           = st.investiture_fly_saved;
            st.speed_fly_remaining = std::min(st.speed_fly_remaining, st.speed_fly);
        }
        st.investiture_fly_saved = -1;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "Blurred") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.attackers_disadvantage = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "Foresight") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.has_foresight          = false;
        st.attackers_disadvantage = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "Barkskinned") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.base_ac          -= st.barkskin_ac_bonus;
        st.barkskin_ac_bonus = 0;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "Enfeebled") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.enfeebled = false;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "Enlarged" || n == "Reduced") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.size_damage_dice = 0;
        if (n == "Enlarged") st.save_advantage_mask &= ~(1 << SaveStr);
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "MindBlank") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.immune_charm = false;
        st.magic_damage_multipliers[Psychic] = st.mind_blank_psychic_saved;
        st.mind_blank_psychic_saved = 1.0f;
        bm.setAgentStats(cond.agent_idx, st);
        return;
    }
    if (n == "Regenerating") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.regenerate_saved >= 0) {
            st.regeneration_amount = st.regenerate_saved;
            st.regenerate_saved    = -1;
            bm.setAgentStats(cond.agent_idx, st);
        }
        return;
    }
    // Haste's lethargy end — restore the walk Speed Haste's teardown stashed and clear Incapacitated.
    if (n == "HasteLethargy") {
        Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        st.speed_walk = st.haste_speed_bonus;
        st.haste_speed_bonus = 0;
        bm.setAgentStats(cond.agent_idx, st);
        Agent::Conditions ac = bm.getAgentConditions(cond.agent_idx);
        ac.incapacitated = still_incapacitated(ac);
        bm.setAgentConditions(cond.agent_idx, ac);
        return;
    }
    // Paralyzed/Stunned/Incapacitated route through applyIncapacitated, which sets Speed→0. When any
    // of them ends we must give that Speed back (restoreMovementAfterIncapacitation) so the creature can
    // move again on the same or next turn — otherwise its budget stays 0 until something else reseeds it.
    Agent::Conditions ac = bm.getAgentConditions(cond.agent_idx);
    bool restore_movement = false;
    if      (n == "Paralyzed")     { ac.paralyzed = false; ac.incapacitated = false; restore_movement = true; }
    else if (n == "Blinded")       { ac.blinded = false; }
    else if (n == "Incapacitated") { ac.incapacitated = false; restore_movement = true; }
    else if (n == "Stunned")       { ac.stunned = false; ac.incapacitated = false; restore_movement = true; }
    else if (n == "Charmed")       { ac.charmed = false; ac.charmed_by = -1; }
    else if (n == "Frightened")    { ac.frightened = false; }
    else if (n == "Restrained")    { if (!ac.netted) ac.restrained = false; }  // a Net lasts "until it escapes" — see escapeNet
    else if (n == "StunningStrikeSaved") { ac.stunning_strike_slowed = false; ac.stunning_strike_exposed = false; }
    else if (n == "DenyReactions") { ac.reactions_denied = false; }  // Balor Lightning Blade lock lifts at the source's next turn (or on death cleanup — so a revived creature isn't stuck reaction-locked)
    else if (n == "SpeedZero") {
        // Another SpeedZero still on this creature (a second source) keeps it pinned.
        bool other = false;
        for (const auto& o : conditions_.all())
            if (o.agent_idx == cond.agent_idx && o.condition_name == "SpeedZero"
                    && o.condition_id != cond.condition_id) other = true;
        if (!other) ac.speed_zeroed = false;
    }
    else if (n == "Deafened")      { ac.deafened = false; }
    else if (n == "Poisoned")      { ac.poisoned = false; }
    else if (n == "Unconscious")   { ac.unconscious = false; ac.incapacitated = false; }  // remain Prone per RAW
    else if (n == "Prone")         { ac.prone = false; }
    else if (n == "Outlined")      { ac.outlined = false; }   // Faerie Fire
    else if (n == "Invisible" || n == "GreaterInvisible") { ac.invisible = false; ac.invisible_persists_on_action = false; }
    else if (n == "Sanctuary")     { ac.sanctuary_active = false; ac.sanctuary_dc = 0; }
    else if (n == "Gaseous" || n == "WindWalk") { endGaseousForm(bm, cond.agent_idx); return; }  // restores speeds/multipliers + clears the flag(s)
    else if (n == "AnimalShapes" || n == "Shapechange") {   // SP5: the spell ends → the form reverts
        const Agent::Stats st = bm.getAgentStats(cond.agent_idx);
        if (st.wild_shape_active &&
            st.transform_spell == (n == "AnimalShapes" ? std::string("Animal Shapes") : n))
            deactivateWildShape(bm, cond.agent_idx);
        return;
    }
    if ((n == "Paralyzed" || n == "Incapacitated" || n == "Stunned" || n == "Unconscious") &&
        !ac.dead && still_incapacitated(ac)) {
        ac.incapacitated = true;    // another condition still holds it
        restore_movement = false;
    }
    bm.setAgentConditions(cond.agent_idx, ac);
    // Give back the Speed applyIncapacitated zeroed (Paralyzed/Stunned/Incapacitated only). Done after
    // the conditions are written so the creature is no longer flagged incapacitated when its budget is
    // reseeded. (Unconscious is excluded: it clears via a heal path that reseeds on the next turn, and
    // the creature remains Prone.)
    if (restore_movement)
        restoreMovementAfterIncapacitation(bm, cond.agent_idx);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Restoration spells (Remove Curse, Greater Restoration)
// ─────────────────────────────────────────────────────────────────────────────

int CombatEngine::cureCurses(BattleMap& bm, int target_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return 0;

    // Collect first: removeAgentCondition mutates conditions_.all() (and its onConditionEnded
    // kickback can cascade into dropConcentration), so we must not iterate-and-erase in place.
    std::vector<int> curse_ids;
    for (const auto& ac : conditions_.all()) {
        if (ac.agent_idx != target_idx) continue;
        // A curse-tracked condition is one named "Cursed" (Vistani Curse of Vulnerability/Weakness),
        // one that carries a curse effect marker, or any condition bearing a Vistani kickback (Curse
        // of Affliction rides Blinded/Deafened). Kickback is only ever a curse in this engine.
        const bool is_curse = ac.condition_name == "Cursed"
                           || ac.curse_vuln_type_code >= 0
                           || ac.curse_disadv_ability >= 0
                           || ac.kickback_dice > 0;
        if (!is_curse) continue;
        curse_ids.push_back(ac.condition_id);
    }
    // Ending each curse fires onConditionEnded: reverses any base flag the curse set (Blinded/Deafened),
    // restores the vulnerability multiplier, and rebounds the caster kickback (the Vistani curse
    // punishes its caster when the victim is freed).
    for (int cid : curse_ids)
        removeAgentCondition(bm, cid);

    if (!curse_ids.empty())
        log_("Remove Curse: cleared {} curse(s) from {}",
             curse_ids.size(), agentName(bm, target_idx));
    return static_cast<int>(curse_ids.size());
}

void CombatEngine::curePetrified(BattleMap& bm, int idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return;

    Agent::Conditions cond = bm.getAgentConditions(idx);
    cond.petrified     = false;
    cond.incapacitated = false;
    bm.setAgentConditions(idx, cond);

    // applyPetrified overwrites the creature's speeds (→0) and every damage multiplier (→0.5×),
    // discarding the originals, so restore from the snapshot taken at petrify time.
    Agent::Stats st = bm.getAgentStats(idx);
    if (const PetrifySnapshot* snap = conditions_.findPetrifySnapshot(idx)) {
        st.speed_walk   = snap->speed_walk;
        st.speed_fly    = snap->speed_fly;
        st.speed_swim   = snap->speed_swim;
        st.speed_burrow = snap->speed_burrow;
        st.magic_damage_multipliers    = snap->magic_mult;
        st.physical_damage_multipliers = snap->phys_mult;
        conditions_.erasePetrifySnapshot(idx);
    } else {
        // No snapshot (e.g. a save taken mid-Petrify, then reloaded): the originals are unrecoverable.
        // Restore the flat 0.5× resistances back to normal; speeds stay as-is (known limitation).
        for (auto& m : st.magic_damage_multipliers)    if (m == 0.5f) m = 1.0f;
        for (auto& m : st.physical_damage_multipliers) if (m == 0.5f) m = 1.0f;
    }
    st.speed_walk_remaining   = st.speed_walk;
    st.speed_fly_remaining    = st.speed_fly;
    st.speed_swim_remaining   = st.speed_swim;
    st.speed_burrow_remaining = st.speed_burrow;
    bm.setAgentStats(idx, st);
    log_("{} is no longer Petrified", agentName(bm, idx));
}

bool CombatEngine::greaterRestoration(BattleMap& bm, int target_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || target_idx >= static_cast<int>(agents.size())) return false;

    bool changed = (cureCurses(bm, target_idx) > 0);

    // End any tracked Charmed / Petrified condition entries (clear the live flag AND remove the
    // tracker, so a later tick doesn't re-clear a stale entry). Petrified needs curePetrified below
    // to restore speeds/multipliers, which the generic teardown does not do.
    std::vector<int> end_ids;
    for (const auto& ac : conditions_.all()) {
        if (ac.agent_idx != target_idx) continue;
        if (ac.condition_name == "Charmed" || ac.condition_name == "Petrified") {
            // removeAgentCondition → onConditionEnded clears the Charmed flag; Petrified needs
            // curePetrified below to restore speeds/multipliers, which the generic teardown skips.
            end_ids.push_back(ac.condition_id);
        }
    }
    for (int cid : end_ids) removeAgentCondition(bm, cid);
    if (!end_ids.empty()) changed = true;

    Agent::Conditions cond = bm.getAgentConditions(target_idx);
    // Petrified may also have been applied directly (basilisk gaze) with no tracked condition —
    // reverse it off the live flag either way.
    if (cond.petrified) {
        curePetrified(bm, target_idx);
        cond = bm.getAgentConditions(target_idx);
        changed = true;
    }
    if (cond.charmed) {
        cond.charmed = false; cond.charmed_by = -1;
        bm.setAgentConditions(target_idx, cond);
        changed = true;
    }
    // Reduce Exhaustion by one level.
    if (cond.exhaustion_level > 0) {
        cond.exhaustion_level -= 1;
        bm.setAgentConditions(target_idx, cond);
        changed = true;
    }
    // Restore any reduction to the HP maximum (e.g. a vampire's Bite life-drain).
    Agent::Stats st = bm.getAgentStats(target_idx);
    if (st.available_hit_points > 0) {
        st.available_hit_points = 0;
        bm.setAgentStats(target_idx, st);
        changed = true;
    }

    if (changed)
        log_("Greater Restoration restores {}", agentName(bm, target_idx));
    return changed;
}

// ─────────────────────────────────────────────────────────────────────────────
//  OnSaveFail window — reroll a just-failed spell save
//  Consumers: Countercharm (Bard L7 — reroll an ally's failed charm/frighten save WITH ADVANTAGE,
//  costs the bard's reaction) and Indomitable (Fighter L9 — reroll your OWN failed save + Fighter
//  level, costs an Indomitable use, not the reaction). "raising-only": a reroll can only turn a
//  failure into a success, so executeSpell consuming the corrected save needs no undo.
// ─────────────────────────────────────────────────────────────────────────────

// Does this spell apply Charmed or Frightened (the Countercharm trigger)?
static bool spellAppliesCharmOrFear(const Spell& sp)
{
    for (const auto& c : sp.conditions)
        if (c.condition_name == "Charmed" || c.condition_name == "Frightened") return true;
    return false;
}

// Shared alive/reaction/range/LoS gate for a save reactor. reactor==save_target (self) skips range/LoS.
// require_reaction=false lets Indomitable (RAW "no action") react even with its reaction already spent.
static bool saveReactorBase(const BattleMap& bm, int reactor, int save_target,
                            int range_ft, bool require_reaction)
{
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (reactor < 0 || reactor >= n || save_target < 0 || save_target >= n) return false;
    if (bm.isAgentOnDeck(reactor)) return false;          // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (cond.incapacitated) return false;
    if (cond.time_frozen) return false;                   // Time Stop: no time passes for it
    if (require_reaction && (cond.reaction_used || cond.reactions_denied)) return false;
    if (bm.getAgentStats(reactor).hp_cur <= 0) return false;
    if (reactor == save_target) return true;                      // self — no range/LoS needed
    const PlacedAgent& rpa = agents[static_cast<std::size_t>(reactor)];
    const PlacedAgent& tpa = agents[static_cast<std::size_t>(save_target)];
    if (footprintDistance(rpa.origin, rpa.agent->getSize(),
                          tpa.origin, tpa.agent->getSize()) * 5 > range_ft) return false;
    return bm.hasLineOfSight(rpa.origin, rpa.agent->getSize(), tpa.origin, tpa.agent->getSize());
}

bool CombatEngine::canCountercharm(const BattleMap& bm, int reactor, int save_target,
                                   const SpellAction& action) const
{
    if (reactor == action.caster_idx) return false;               // the caster won't aid its own target
    if (!saveReactorBase(bm, reactor, save_target, 30, /*require_reaction=*/true)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Bard) || s.classLevel(CharacterClass::Bard) < 7) return false;
    // Only vs a spell that would apply Charmed or Frightened.
    const auto& spells = bm.getAgentSpells(action.caster_idx);
    if (action.spell_idx < 0 || action.spell_idx >= static_cast<int>(spells.size())) return false;
    return spellAppliesCharmOrFear(spells[static_cast<std::size_t>(action.spell_idx)]);
}

bool CombatEngine::canIndomitable(const BattleMap& bm, int reactor, int save_target) const
{
    if (reactor != save_target) return false;                     // you reroll your OWN save
    if (!saveReactorBase(bm, reactor, save_target, 0, /*require_reaction=*/false)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Fighter) || s.classLevel(CharacterClass::Fighter) < 9) return false;
    const Resource* ind = s.getResource("Indomitable");
    return ind && ind->current >= 1;
}

bool CombatEngine::canDarkOnesOwnLuck(const BattleMap& bm, int reactor, int save_target) const
{
    if (reactor != save_target) return false;                     // you add the die to your OWN save
    if (!saveReactorBase(bm, reactor, save_target, 0, /*require_reaction=*/false)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Warlock) ||
        s.warlock_subclass != FiendPath || s.classLevel(CharacterClass::Warlock) < 6) return false;
    const Resource* luck = s.getResource("Dark One's Own Luck");
    return luck && luck->current >= 1;
}

bool CombatEngine::canLivingLegendReroll(const BattleMap& bm, int reactor, int save_target) const
{
    if (reactor != save_target) return false;                     // you reroll your OWN save
    if (!saveReactorBase(bm, reactor, save_target, 0, /*require_reaction=*/true)) return false;  // costs a Reaction
    const Agent::Stats s = bm.getAgentStats(reactor);
    return s.hasClass(CharacterClass::Paladin) && s.paladin_oath == OathOfGloryPath &&
           s.classLevel(CharacterClass::Paladin) >= 20 && s.living_legend_turns > 0;
}

void CombatEngine::reevaluateSave(SpellSave& ss) const noexcept
{
    ss.total = ss.d20 + ss.save_mod + ss.bonus;
    ss.saved = (ss.total >= ss.dc);
}

bool CombatEngine::applyCountercharmToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, ss.target_idx, "Countercharm");   // Step 5d
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Bard) || s.classLevel(CharacterClass::Bard) < 7) return false;

    cond.reaction_used = true;                                    // Countercharm costs the bard's reaction
    const int a = roll(20), b = roll(20);                         // reroll WITH ADVANTAGE
    ss.d20 = std::max(a, b);
    reevaluateSave(ss);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses Countercharm: {} rerolls the save with advantage ({}/{}) → {} vs DC {} → {}",
         agentName(bm, reactor), agentName(bm, ss.target_idx), a, b, ss.total, ss.dc,
         ss.saved ? "SAVES" : "still fails");
    return true;
}

bool CombatEngine::applyIndomitableToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, ss.target_idx, "Indomitable");   // Step 5d
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    if (s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Fighter) || s.classLevel(CharacterClass::Fighter) < 9) return false;
    Resource* ind = s.getResource("Indomitable");
    if (!ind || ind->current < 1) return false;

    ind->current -= 1;                                            // costs an Indomitable use, NOT the reaction
    const int old_d20 = ss.d20;
    ss.d20   = roll(20);                                          // reroll the save
    ss.bonus = s.classLevel(CharacterClass::Fighter);            // 2024: add the Fighter level to the new roll
    reevaluateSave(ss);
    bm.setAgentStats(reactor, s);
    log_("{} uses Indomitable: rerolls the save {}→{} +{} (level) = {} vs DC {} → {}",
         agentName(bm, reactor), old_d20, ss.d20, ss.bonus, ss.total, ss.dc,
         ss.saved ? "SAVES" : "still fails");
    return true;
}

bool CombatEngine::applyLivingLegendRerollToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, ss.target_idx, "Living Legend");   // Step 5d
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Paladin) || s.paladin_oath != OathOfGloryPath ||
        s.classLevel(CharacterClass::Paladin) < 20 || s.living_legend_turns <= 0) return false;
    Agent::Conditions c = bm.getAgentConditions(reactor);
    if (!canTakeReaction(c)) return false;
    c.reaction_used = true;                                       // Living Legend's reroll costs the Reaction
    bm.setAgentConditions(reactor, c);
    const int old_d20 = ss.d20;
    ss.d20 = roll(20);                                            // reroll — "you must use the new roll"
    reevaluateSave(ss);
    log_("{} uses Living Legend: rerolls the save {}→{} = {} vs DC {} → {}",
         agentName(bm, reactor), old_d20, ss.d20, ss.total, ss.dc, ss.saved ? "SAVES" : "still fails");
    return true;
}

bool CombatEngine::applyDarkOnesOwnLuckToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    RecRollScope rec_roll(*ctx_.rec_, "other", reactor, ss.target_idx, "Dark One's Own Luck");   // Step 5d
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    if (s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Warlock) ||
        s.warlock_subclass != FiendPath || s.classLevel(CharacterClass::Warlock) < 6) return false;
    Resource* luck = s.getResource("Dark One's Own Luck");
    if (!luck || luck->current < 1) return false;

    luck->current -= 1;                                          // costs a use, NOT the reaction
    const int d10 = roll(10);
    ss.bonus += d10;                                            // add the d10 to the failed save (post-roll)
    reevaluateSave(ss);
    bm.setAgentStats(reactor, s);
    log_("{} uses Dark One's Own Luck: +{} (d10) to the save → {} vs DC {} → {}",
         agentName(bm, reactor), d10, ss.total, ss.dc,
         ss.saved ? "SAVES" : "still fails");
    return true;
}

bool CombatEngine::canLegendaryResist(const BattleMap& bm, int reactor, int save_target) const
{
    if (reactor != save_target) return false;                     // creature uses it on its OWN save
    if (!saveReactorBase(bm, reactor, save_target, 0, /*require_reaction=*/false)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    return s.legendary_resistance_current >= 1;
}

bool CombatEngine::applyLegendaryResistanceToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    if (s.hp_cur <= 0) return false;
    if (s.legendary_resistance_current < 1) return false;

    s.legendary_resistance_current -= 1;                          // spend one legendary resistance use
    ss.bonus = 99;                                                // +99 ensures success on a failed save
    reevaluateSave(ss);
    bm.setAgentStats(reactor, s);
    log_("{} uses Legendary Resistance: the save {} vs DC {} → {}",
         agentName(bm, reactor), ss.total, ss.dc,
         ss.saved ? "SUCCEEDS" : "still fails");
    return true;
}

bool CombatEngine::canGuardedMind(const BattleMap& bm, int reactor, const SpellSave& ss) const
{
    if (reactor != ss.target_idx) return false;                   // your OWN failed save only
    if (ss.ability != SaveInt && ss.ability != SaveWis && ss.ability != SaveCha) return false;
    if (!saveReactorBase(bm, reactor, ss.target_idx, 0, /*require_reaction=*/false)) return false;
    const Agent::Stats s = bm.getAgentStats(reactor);
    return s.hasFeat("Mage Slayer") && !s.guarded_mind_used;
}

bool CombatEngine::applyGuardedMindToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    if (!canGuardedMind(bm, reactor, ss)) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    s.guarded_mind_used = true;                                   // 1/short-or-long rest
    ss.bonus = 99;                                                // succeed instead
    reevaluateSave(ss);
    bm.setAgentStats(reactor, s);
    log_("{} uses Guarded Mind (Mage Slayer): the failed save succeeds instead",
         agentName(bm, reactor));
    return true;
}

bool CombatEngine::canWarGodsBlessing(const BattleMap& bm, int reactor, int save_target) const
{
    // War Domain L6 Channel Divinity — grant +10 to a creature within 60 ft that just failed a save.
    // Costs the cleric's reaction even when aiding its own save (unlike Indomitable/Legendary Resistance),
    // so re-check reaction_used directly (saveReactorBase skips that test for reactor == save_target).
    if (!saveReactorBase(bm, reactor, save_target, 60, /*require_reaction=*/true)) return false;
    if (!canTakeReaction(bm.getAgentConditions(reactor))) return false;
    if (reactor != save_target && !areAllies(bm, reactor, save_target)) return false;   // only aid yourself/allies
    const Agent::Stats s = bm.getAgentStats(reactor);
    if (s.lacksClass(CharacterClass::Cleric) ||
        s.cleric_subclass != WarDomain || s.classLevel(CharacterClass::Cleric) < 6) return false;
    const Resource* cd = s.getResource("Channel Divinity");
    return cd && cd->current >= 1;
}

bool CombatEngine::applyWarGodsBlessingToSave(BattleMap& bm, int reactor, SpellSave& ss)
{
    const auto& agents = bm.placedAgents();
    if (reactor < 0 || reactor >= static_cast<int>(agents.size())) return false;
    Agent::Stats s = bm.getAgentStats(reactor);
    Agent::Conditions cond = bm.getAgentConditions(reactor);
    if (!canTakeReaction(cond) || s.hp_cur <= 0) return false;
    if (s.lacksClass(CharacterClass::Cleric) ||
        s.cleric_subclass != WarDomain || s.classLevel(CharacterClass::Cleric) < 6) return false;
    Resource* cd = s.getResource("Channel Divinity");
    if (!cd || cd->current < 1) return false;

    cd->current -= 1;                                            // spend one Channel Divinity use
    cond.reaction_used = true;                                   // War God's Blessing costs the reaction
    ss.bonus += 10;                                              // +10 to the failed save (after the roll)
    reevaluateSave(ss);
    bm.setAgentStats(reactor, s);
    bm.setAgentConditions(reactor, cond);
    log_("{} uses War God's Blessing: +10 to {}'s save → {} vs DC {} → {}",
         agentName(bm, reactor), agentName(bm, ss.target_idx), ss.total, ss.dc,
         ss.saved ? "SUCCEEDS" : "still fails");
    return true;
}

// Everyone eligible for ANY reroll-save reaction vs one FAILED save, in index order: the target itself
// (Indomitable / Legendary Resistance) + bards within 30 ft on a charm/frighten spell (Countercharm).
std::vector<int> CombatEngine::saveFailReactors(const BattleMap& bm, const SpellAction& action,
                                                const SpellSave& ss) const
{
    std::vector<int> out;
    if (ss.saved || ss.auto_fail) return out;                     // nothing to reroll
    const int n = static_cast<int>(bm.placedAgents().size());
    for (int i = 0; i < n; ++i)
        if (canIndomitable(bm, i, ss.target_idx) || canLegendaryResist(bm, i, ss.target_idx) ||
            canGuardedMind(bm, i, ss) ||
            canCountercharm(bm, i, ss.target_idx, action) || canWarGodsBlessing(bm, i, ss.target_idx) ||
            canDarkOnesOwnLuck(bm, i, ss.target_idx) ||
            canHeroicSaveReroll(bm, i, ss.target_idx))
            out.push_back(i);
    return out;
}

std::vector<ReactionOption> CombatEngine::saveFailOptions(const BattleMap& bm, int reactor,
                                                          const SpellAction& action,
                                                          const SpellSave& ss) const
{
    std::vector<ReactionOption> opts;
    if (ss.saved || ss.auto_fail) return opts;
    if (canIndomitable(bm, reactor, ss.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Indomitable (reroll your failed save)", "Indomitable"});
    if (canLegendaryResist(bm, reactor, ss.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Legendary Resistance (succeed on the failed save)", "LegendaryResistance"});
    if (canGuardedMind(bm, reactor, ss))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Guarded Mind (succeed on the failed save, 1/rest)", "GuardedMind"});
    if (canCountercharm(bm, reactor, ss.target_idx, action))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Countercharm (reroll the failed save with advantage)", "Countercharm"});
    if (canWarGodsBlessing(bm, reactor, ss.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use War God's Blessing (+10 to the failed save, 1 Channel Divinity)", "WarGodsBlessing"});
    if (canDarkOnesOwnLuck(bm, reactor, ss.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Dark One's Own Luck (+1d10 to the failed save)", "DarkOnesOwnLuck"});
    if (canLivingLegendReroll(bm, reactor, ss.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Living Legend (reroll your failed save)", "LivingLegend"});
    if (canHeroicSaveReroll(bm, reactor, ss.target_idx))
        opts.push_back(ReactionOption{ReactionOption::Feature, -1,
                                      "Use Heroic Inspiration (reroll your failed save)", "HeroicInspiration"});
    if (!opts.empty())
        opts.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
    return opts;
}

void CombatEngine::applySaveFailReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp)
{
    const auto rec_seg = recReactionSegment(ctx, resp);   // the encounter record (Step 5d)
    if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return;
    const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
    if (opt.kind != ReactionOption::Feature) return;              // Skip → no reaction
    // Find the pre-rolled save for the failed creature (carried in ctx.source_idx).
    SpellSave* ss = nullptr;
    for (auto& p : topCast().save_prerolls)
        if (p.target_idx == ctx.source_idx) { ss = &p; break; }
    if (!ss) return;
    if      (opt.feature == "Countercharm")         applyCountercharmToSave(bm, ctx.reactor_idx, *ss);
    else if (opt.feature == "Indomitable") {
        // Indomitable Teleport (Arcane Archer L15): a success owes the archer an AfterSave window.
        if (applyIndomitableToSave(bm, ctx.reactor_idx, *ss) && ss->saved &&
            canIndomitableTeleport(bm, ctx.reactor_idx))
            topCast().indomitable_teleport_reactor = ctx.reactor_idx;
    }
    else if (opt.feature == "LegendaryResistance")  applyLegendaryResistanceToSave(bm, ctx.reactor_idx, *ss);
    else if (opt.feature == "GuardedMind")          applyGuardedMindToSave(bm, ctx.reactor_idx, *ss);
    else if (opt.feature == "WarGodsBlessing")      applyWarGodsBlessingToSave(bm, ctx.reactor_idx, *ss);
    else if (opt.feature == "DarkOnesOwnLuck")       applyDarkOnesOwnLuckToSave(bm, ctx.reactor_idx, *ss);
    else if (opt.feature == "LivingLegend")          applyLivingLegendRerollToSave(bm, ctx.reactor_idx, *ss);
    else if (opt.feature == "HeroicInspiration")     applyHeroicRerollToSave(bm, ctx.reactor_idx, *ss);
}

// ─────────────────────────────────────────────────────────────────────────────
//  OnDeclareCast window — interruptible spell casting
//  beginCast wraps executeSpell with a pre-resolution reaction window. This pass: Shield vs
//  Magic Missile (a targeted creature reacts by casting Shield → Magic Missile immunity).
// ─────────────────────────────────────────────────────────────────────────────

bool CombatEngine::canCastShield(const BattleMap& bm, int idx) const
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    if (bm.isAgentOnDeck(idx)) return false;              // On Deck reserves take no reactions until deployed
    const Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(idx);
    if (s.hp_cur <= 0) return false;
    bool has_slot = false;
    for (int i = 0; i < 9; ++i)
        if (s.spell_slots_remaining[static_cast<std::size_t>(i)] > 0) { has_slot = true; break; }
    if (!has_slot) return false;
    for (const auto& sp : bm.getAgentSpells(idx))
        if (sp.name == "Shield") return true;
    return false;
}

bool CombatEngine::canCastCounterspell(const BattleMap& bm, int idx, int caster_idx) const
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    if (caster_idx < 0 || caster_idx >= static_cast<int>(agents.size())) return false;
    if (idx == caster_idx) return false;                          // can't counter your own spell
    if (bm.isAgentOnDeck(idx)) return false;                      // On Deck reserves take no reactions until deployed
    if (areAllies(bm, idx, caster_idx)) return false;             // never counter a teammate's spell
    const Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!canTakeReaction(cond)) return false;
    const Agent::Stats s = bm.getAgentStats(idx);
    if (s.hp_cur <= 0) return false;
    // Must know Counterspell and be able to pay for it. NPC innate casters pay an N/day use of the
    // spell itself (they have no spell slots); slot-based casters spend an L3+ spell slot.
    bool knows = false;
    int cs_uses_max = 0, cs_uses_remaining = 0;
    for (const auto& sp : bm.getAgentSpells(idx))
        if (sp.name == "Counterspell") {
            knows = true; cs_uses_max = sp.uses_max; cs_uses_remaining = sp.uses_remaining; break;
        }
    if (!knows) return false;
    if (s.is_npc) {
        if (cs_uses_max <= 0 || cs_uses_remaining <= 0) return false;
    } else {
        bool has_slot = false;                                    // Counterspell needs an L3+ slot
        for (int i = 2; i < 9; ++i)
            if (s.spell_slots_remaining[static_cast<std::size_t>(i)] > 0) { has_slot = true; break; }
        if (!has_slot) return false;
    }
    // "when you see a creature within 60 feet casting a spell": LOS + 60 ft to the caster.
    const PlacedAgent& rpa = agents[static_cast<std::size_t>(idx)];
    const PlacedAgent& cpa = agents[static_cast<std::size_t>(caster_idx)];
    if (footprintDistance(rpa.origin, rpa.agent->getSize(),
                          cpa.origin, cpa.agent->getSize()) * 5 > 60) return false;
    if (!bm.hasLineOfSight(rpa.origin, rpa.agent->getSize(),
                           cpa.origin, cpa.agent->getSize())) return false;
    return true;
}

bool CombatEngine::canSpellThief(const BattleMap& bm, int idx, int caster_idx) const
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    if (caster_idx < 0 || caster_idx >= static_cast<int>(agents.size())) return false;
    if (idx == caster_idx) return false;                          // can't steal your own spell
    if (bm.isAgentOnDeck(idx)) return false;                      // On Deck reserves take no reactions until deployed
    if (areAllies(bm, idx, caster_idx)) return false;            // never steal a teammate's spell
    const Agent::Stats s = bm.getAgentStats(idx);
    if (s.lacksClass(CharacterClass::Rogue) ||
        s.rogue_subclass != ArcaneTricksterPath || s.classLevel(CharacterClass::Rogue) < 17) return false;
    if (s.hp_cur <= 0) return false;
    const Agent::Conditions cond = bm.getAgentConditions(idx);
    if (!canTakeReaction(cond)) return false;
    // "when you see a creature within 60 feet casting a spell": LOS + 60 ft to the caster (mirrors
    // canCastCounterspell). Spell Thief is a class feature, so no slot/known-spell requirement.
    const PlacedAgent& rpa = agents[static_cast<std::size_t>(idx)];
    const PlacedAgent& cpa = agents[static_cast<std::size_t>(caster_idx)];
    if (footprintDistance(rpa.origin, rpa.agent->getSize(),
                          cpa.origin, cpa.agent->getSize()) * 5 > 60) return false;
    if (!bm.hasLineOfSight(rpa.origin, rpa.agent->getSize(),
                           cpa.origin, cpa.agent->getSize())) return false;
    return true;
}

std::vector<int>
CombatEngine::declareCastReactors(const BattleMap& bm, const SpellAction& action) const
{
    std::vector<int> reactors;
    const auto& agents = bm.placedAgents();
    if (action.caster_idx < 0 || action.caster_idx >= static_cast<int>(agents.size())) return reactors;
    if (action.rebolt) return reactors;   // a Call Lightning re-bolt is a Magic action, not a cast (5c.5)
    const auto& spells = bm.getAgentSpells(action.caster_idx);
    if (action.spell_idx < 0 || action.spell_idx >= static_cast<int>(spells.size())) return reactors;
    const std::string castName = spells[static_cast<std::size_t>(action.spell_idx)].name;

    // Counterspell reactors first — it interrupts the whole cast. Any creature (not the caster) that
    // can see the caster within 60 ft and can cast Counterspell. A Counterspell can ITSELF be
    // countered: a counter-counterspell is a nested cast on the stack, so
    // we enroll counterspellers even when castName == "Counterspell". canCastCounterspell excludes
    // i == caster, so a caster can't counter its own Counterspell.
    for (int i = 0; i < static_cast<int>(agents.size()); ++i)
        if (i != action.caster_idx && canCastCounterspell(bm, i, action.caster_idx))
            reactors.push_back(i);

    // Spell Thief (Arcane Trickster L17): an AT who sees the cast within 60 ft may try to steal it
    // (caster INT save vs the AT's DC). Enroll alongside counterspellers; dedup so an AT who also
    // knows Counterspell is offered both options in stepTopCast.
    for (int i = 0; i < static_cast<int>(agents.size()); ++i)
        if (i != action.caster_idx && canSpellThief(bm, i, action.caster_idx) &&
            std::find(reactors.begin(), reactors.end(), i) == reactors.end())
            reactors.push_back(i);

    // Then Shield: only Magic Missile opens a Shield reaction (for each distinct target that can
    // Shield). A reactor already enrolled as a counterspeller is offered both options in advanceCast.
    if (castName == "Magic Missile")
        for (int t : action.target_indices) {
            if (std::find(reactors.begin(), reactors.end(), t) != reactors.end()) continue;  // dedup
            if (canCastShield(bm, t)) reactors.push_back(t);
        }
    return reactors;
}

bool CombatEngine::applyShield(BattleMap& bm, int reactor_idx) noexcept
{
    if (!canCastShield(bm, reactor_idx)) return false;
    Agent::Stats s = bm.getAgentStats(reactor_idx);
    for (int i = 0; i < 9; ++i)                                   // spend the lowest available L1+ slot
        if (s.spell_slots_remaining[static_cast<std::size_t>(i)] > 0) {
            s.spell_slots_remaining[static_cast<std::size_t>(i)] -= 1; break;
        }
    if (!s.shield_active) { s.shield_active = true; s.ac_temporary_modifications += 5; }
    bm.setAgentStats(reactor_idx, s);
    Agent::Conditions c = bm.getAgentConditions(reactor_idx);
    c.reaction_used = true;
    bm.setAgentConditions(reactor_idx, c);
    log_("{} casts Shield (+5 AC until their next turn; immune to Magic Missile)",
         agentName(bm, reactor_idx));
    return true;
}

// Would casting Shield flip this spell-attack hit into a miss, and can the target do it right now?
// Value-based sibling of shouldOfferDefenderShield (the weapon version, which takes an AttackResult).
bool CombatEngine::shouldOfferSpellShield(const BattleMap& bm, int tgt_idx, const SpellToHit& th) const
{
    if (!th.hit || th.critical) return false;
    if (th.total_roll >= th.target_ac + 5) return false;
    return canCastShield(bm, tgt_idx);
}

// Inline defender Shield vs a spell attack (auto/RL path + GUI multi-beam). Mirrors the Shield branch
// of maybeDefenderOnHitInline (the weapon version). On a flippable hit: decide via decider_ when one is
// installed (RL/headless/tests); with no decider, AUTO-TAKE the Shield — the GUI has no per-beam
// decision cursor for multi-beam attack spells yet (known_limitations.md). On accept, applyShield then
// recompute th.hit against the new (+5) AC so the consumer sees the negated hit. The caller refetches
// the target's stats afterward (applyShield spent the target's slot + raised its AC).
bool CombatEngine::maybeDefenderShieldInlineSpell(BattleMap& bm, const SpellAction& action,
                                                  int tgt_idx, SpellToHit& th)
{
    if (!shouldOfferSpellShield(bm, tgt_idx, th)) return false;

    bool take_shield;
    if (decider_) {
        ReactionCtx ctx;
        ctx.window      = ReactionWindow::OnHit;
        ctx.reactor_idx = tgt_idx;
        ctx.source_idx  = action.caster_idx;
        ctx.options.push_back(ReactionOption{ReactionOption::Feature, -1,
                                             "Cast Shield (+5 AC — the spell attack misses)", "Shield"});
        ctx.options.push_back(ReactionOption{ReactionOption::Skip, -1, "Skip", ""});
        const ReactionResponse resp = decider_->chooseReaction(ctx);
        if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return false;
        const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
        take_shield = (opt.kind == ReactionOption::Feature && opt.feature == "Shield");
    } else if (castActive() && topCast().interactive) {
        take_shield = true;   // GUI multi-beam: no decider + no per-beam cursor → auto-take (documented)
    } else {
        return false;         // headless/RL with no decider: no reaction (matches maybeDefenderOnHitInline)
    }
    if (!take_shield) return false;

    if (applyShield(bm, tgt_idx)) {
        th.target_ac = calculateAC(bm, tgt_idx);   // +5 from Shield is now live
        th.hit = th.critical || (th.d20 != 1 && th.total_roll >= th.target_ac);
        log_("{} casts Shield (+5 AC) — the spell attack misses!", agentName(bm, tgt_idx));
        return true;
    }
    return false;
}

void CombatEngine::applyCastReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp)
{
    const auto rec_seg = recReactionSegment(ctx, resp);   // the encounter record (Step 5d)
    if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return;  // skip/invalid
    const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
    if (opt.kind != ReactionOption::Feature) return;
    // Counterspell is NOT handled here — it pushes a nested cast (see submitDecision / stepTopCast),
    // so a deeper Counterspell can negate it before it resolves.
    if (opt.feature == "SpellThief") {
        // Spell Thief (Arcane Trickster L17): the caster (ctx.source_idx) makes an INT save vs the
        // AT's spell save DC. The reaction is spent regardless of the outcome. On a failure the cast
        // is countered (fizzles, slot kept) AND the caster can't recast that spell until a long rest.
        if (!canSpellThief(bm, ctx.reactor_idx, ctx.source_idx)) return;
        Agent::Conditions rc = bm.getAgentConditions(ctx.reactor_idx);
        rc.reaction_used = true;
        bm.setAgentConditions(ctx.reactor_idx, rc);

        const Agent::Stats at_stats = bm.getAgentStats(ctx.reactor_idx);
        const int dc    = rules::spellSaveDc(at_stats);
        RecRollScope rec_sv(*ctx_.rec_, "save", ctx.source_idx, ctx.reactor_idx, opt.feature);   // Step 5d
        rec_sv.ability("INT");
        const int total = roll(20) + saveModFor(bm, ctx.source_idx, SaveInt);
        rec_sv.d20(total, dc, total >= dc ? "success" : "fail");
        // Resolve the spell name from the in-flight cast (ctx.spell_idx on the caster's list).
        std::string castName;
        const auto& spells = bm.getAgentSpells(ctx.source_idx);
        if (ctx.spell_idx >= 0 && ctx.spell_idx < static_cast<int>(spells.size()))
            castName = spells[static_cast<std::size_t>(ctx.spell_idx)].name;
        if (total >= dc) {
            log_("Spell Thief: {} succeeds on the INT save ({} vs DC {}) — the spell is not stolen",
                 agentName(bm, ctx.source_idx), total, dc);
        } else {
            if (castActive()) topCast().countered = true;       // fizzle the cast (slot kept), like Counterspell
            if (!castName.empty()) {
                Agent::Stats cs = bm.getAgentStats(ctx.source_idx);
                if (!cs.spellIsStolen(castName)) {
                    cs.stolen_spell_names.push_back(castName);
                    bm.setAgentStats(ctx.source_idx, cs);
                }
            }
            log_("Spell Thief: {} fails the INT save ({} vs DC {}) — {} steals {} (it can't be recast "
                 "until a long rest)", agentName(bm, ctx.source_idx), total, dc,
                 agentName(bm, ctx.reactor_idx), castName);
        }
        return;
    }
    if (opt.feature == "Shield") {
        if (applyShield(bm, ctx.reactor_idx) && ctx.window == ReactionWindow::OnHit &&
            topCast().has_preroll && topCast().preroll_target == ctx.reactor_idx) {
            // Spell-attack OnHit window: recompute the pre-rolled to-hit against the new (+5) AC so
            // executeSpell consumes the negated hit (the OnDeclareCast Magic-Missile Shield needs no
            // recompute — that immunity is handled by shield_active inside executeSpell).
            SpellToHit& p = topCast().preroll;
            p.target_ac = calculateAC(bm, ctx.reactor_idx);
            p.hit = p.critical || (p.d20 != 1 && p.total_roll >= p.target_ac);
            log_("{} casts Shield (+5 AC) — the spell attack misses!", agentName(bm, ctx.reactor_idx));
        }
    }
}

int CombatEngine::agentSpellIndex(const BattleMap& bm, int idx, const std::string& name) const
{
    const auto& spells = bm.getAgentSpells(idx);
    for (int i = 0; i < static_cast<int>(spells.size()); ++i)
        if (spells[static_cast<std::size_t>(i)].name == name) return i;
    return -1;
}

bool CombatEngine::isCounterspellChoice(const ReactionCtx& ctx, const ReactionResponse& resp) const
{
    if (resp.option < 0 || resp.option >= static_cast<int>(ctx.options.size())) return false;
    const ReactionOption& opt = ctx.options[static_cast<std::size_t>(resp.option)];
    return opt.kind == ReactionOption::Feature && opt.feature == "Counterspell";
}

// Spend the cost of casting Counterspell for this reactor and mark its reaction used. NPC innate
// casters pay an N/day use of their Counterspell spell (they hold no spell slots); slot-based casters
// spend their lowest L3+ slot. (Eligibility was validated by canCastCounterspell.)
void CombatEngine::spendCounterspellCost(BattleMap& bm, int reactor) noexcept
{
    PlacedAgent& pa = bm.placedAgentMut(reactor);
    Agent::Stats& s = pa.agent->getStats();
    if (s.is_npc) {
        for (auto& sp : pa.spells)
            if (sp.name == "Counterspell" && sp.uses_max > 0) {
                sp.uses_remaining = std::max(0, sp.uses_remaining - 1); break;
            }
    } else {
        for (int i = 2; i < 9; ++i)
            if (s.spell_slots_remaining[static_cast<std::size_t>(i)] > 0) {
                s.spell_slots_remaining[static_cast<std::size_t>(i)] -= 1; break;
            }
    }
    Agent::Conditions rc = bm.getAgentConditions(reactor);
    rc.reaction_used = true;
    bm.setAgentConditions(reactor, rc);
}

void CombatEngine::castCounterspell(BattleMap& bm, int reactor, int /*target_caster*/) noexcept
{
    // Declaration only: spend the counterspeller's payment + its reaction. The CON save is deferred to
    // resolveCounterspellEffect (pop time) so a deeper Counterspell can negate this one first.
    // (canCastCounterspell was already validated at enumeration/choice time.)
    spendCounterspellCost(bm, reactor);
    log_("{} casts Counterspell, interrupting the spell", agentName(bm, reactor));
}

// ─────────────────────────────────────────────────────────────────────────────
//  Call Lightning re-bolt (NPC_LEARNING_PLAN.md 5c.5, C15)
// ─────────────────────────────────────────────────────────────────────────────

const Spell& CombatEngine::actionSpell(const std::vector<Spell>& spells, const SpellAction& a) noexcept
{
    const Spell& sp = spells[static_cast<std::size_t>(a.spell_idx)];
    return a.rebolt && !sp.sub_action.empty() ? sp.sub_action.front() : sp;
}

int CombatEngine::repeatActionSpellIdx(const BattleMap& bm, int caster_idx) const
{
    if (const int cl = callLightningSpellIdx(bm, caster_idx); cl >= 0) return cl;
    if (caster_idx < 0 || caster_idx >= static_cast<int>(bm.placedAgents().size())) return -1;
    const Agent::Conditions c = bm.getAgentConditions(caster_idx);
    if (!c.concentrating || c.concentrating_on.empty()) return -1;
    const auto& spells = bm.getAgentSpells(caster_idx);
    for (int i = 0; i < static_cast<int>(spells.size()); ++i) {
        const Spell& sp = spells[static_cast<std::size_t>(i)];
        if (sp.name == c.concentrating_on && !sp.sub_action.empty()) return i;
    }
    return -1;
}

SpellResult CombatEngine::repeatActionCast(BattleMap& bm, int caster_idx, int col, int row)
{
    const int si = repeatActionSpellIdx(bm, caster_idx);
    if (si < 0) return SpellResult{};
    SpellAction a;
    a.caster_idx = caster_idx;
    a.spell_idx  = si;
    a.aoe_col    = col;
    a.aoe_row    = row;
    a.rebolt     = true;
    return resolveCast(bm, a);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Moving a placed zone (Cloud of Daggers' Magic action, moves_zone)
// ─────────────────────────────────────────────────────────────────────────────

namespace {
// The caster's static (unanchored) zone from spell_idx, or nullptr.
const ActiveSpellEffect* findStaticZone(const BattleMap& bm, int caster_idx, int spell_idx)
{
    for (const auto& e : bm.activeSpellEffects())
        if (e.caster_idx == caster_idx && e.spell_idx == spell_idx && e.anchor_agent_idx < 0 && !e.cells.empty())
            return &e;
    return nullptr;
}
}  // namespace

Cell CombatEngine::spellZoneCenter(const BattleMap& bm, int caster_idx, int spell_idx) const
{
    const ActiveSpellEffect* z = findStaticZone(bm, caster_idx, spell_idx);
    if (!z) return Cell{-1, -1};
    int c0 = z->cells.front().col, c1 = c0, r0 = z->cells.front().row, r1 = r0;
    for (const Cell& c : z->cells) {
        c0 = std::min(c0, c.col); c1 = std::max(c1, c.col);
        r0 = std::min(r0, c.row); r1 = std::max(r1, c.row);
    }
    return Cell{(c0 + c1) / 2, (r0 + r1) / 2};
}

bool CombatEngine::moveSpellZone(BattleMap& bm, int caster_idx, int spell_idx, const Spell& mover,
                                 int col, int row)
{
    const ActiveSpellEffect* z = findStaticZone(bm, caster_idx, spell_idx);
    if (!z) {
        log_("{} has no {} to move", agentName(bm, caster_idx), mover.name);
        return false;
    }
    if (col < 0 || row < 0 || col >= bm.gridCols() || row >= bm.gridRows()) return false;
    const Cell from = spellZoneCenter(bm, caster_idx, spell_idx);
    const int dist_ft = std::max(std::abs(col - from.col), std::abs(row - from.row)) * 5;
    if (dist_ft == 0) return false;
    if (dist_ft > mover.range) {
        log_("{} can't move {} there: {} ft away ({} ft at most)", agentName(bm, caster_idx),
             z->spell.name, dist_ft, mover.range);
        return false;
    }
    const Spell zsp = z->spell;
    const int effect_id = z->effect_id;
    const std::vector<Cell> old_cells = z->cells;
    // Re-trace the area at its new centre, as the cast does (Square: the cells within half its
    // width / length; Sphere: the radius).
    std::vector<Cell> cells;
    if (zsp.geometry == Spell::Square) {
        const double hw = zsp.width / 10.0, hl = zsp.length / 10.0;
        for (int c = 0; c < bm.gridCols(); ++c)
            for (int r = 0; r < bm.gridRows(); ++r)
                if (std::abs(c - col) <= hw && std::abs(r - row) <= hl) cells.push_back(Cell{c, r});
    } else {
        cells = sphereCellsAround(col, row, zsp.radius, zsp.square_area);
    }
    const PlacedAgent& caster = bm.placedAgents()[static_cast<std::size_t>(caster_idx)];
    cells = bm.pruneBlockedCells(
        BattleMap::areaOrigin(zsp, caster.origin, caster.agent->getSize(), Cell{col, row}), cells);
    if (cells.empty()) return false;
    bm.setSpellEffectCells(effect_id, cells);
    log_("{} teleports {} {} ft", agentName(bm, caster_idx), zsp.name, dist_ft);

    // "If the Cube moves into its space": each creature newly inside, once per turn.
    const ActiveSpellEffect* eff = nullptr;
    for (const auto& e : bm.activeSpellEffects())
        if (e.effect_id == effect_id) { eff = &e; break; }
    if (!eff || !eff->spell.effects_on_enter) return true;
    const ActiveSpellEffect moved = *eff;   // a copy: a hit may end the effect under us
    const auto& agents = bm.placedAgents();
    for (int j = 0; j < static_cast<int>(agents.size()); ++j) {
        if (zoneSparesTarget(bm, moved, j)) continue;
        const PlacedAgent& other = agents[static_cast<std::size_t>(j)];
        if (footprintOverlapsCells(other, moved.cells) && !footprintOverlapsCells(other, old_cells))
            applyZoneIfNewThisTurn(bm, moved, j);
    }
    return true;
}

int CombatEngine::callLightningSpellIdx(const BattleMap& bm, int caster_idx) const
{
    if (caster_idx < 0 || caster_idx >= static_cast<int>(bm.placedAgents().size())) return -1;
    const Agent::Conditions c = bm.getAgentConditions(caster_idx);
    if (!c.concentrating || c.concentrating_on != "Call Lightning" || c.call_lightning_slot <= 0) return -1;
    const auto& spells = bm.getAgentSpells(caster_idx);
    for (int i = 0; i < static_cast<int>(spells.size()); ++i)
        if (spells[static_cast<std::size_t>(i)].name == "Call Lightning") return i;
    return -1;
}

SpellResult CombatEngine::callLightningBolt(BattleMap& bm, int caster_idx, int col, int row)
{
    const int si = callLightningSpellIdx(bm, caster_idx);
    if (si < 0) return SpellResult{};
    SpellAction a;
    a.caster_idx = caster_idx;
    a.spell_idx  = si;
    a.aoe_col    = col;
    a.aoe_row    = row;
    a.rebolt     = true;
    return resolveCast(bm, a);
}

bool CombatEngine::isStrikeLandingCell(const BattleMap& bm, int idx, const std::vector<int>& targets,
                                       Cell dest, int within_ft) const
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return false;
    const int sz = agents[static_cast<std::size_t>(idx)].agent->getSize();
    bool near = false;
    for (int t : targets) {
        if (t < 0 || t >= static_cast<int>(agents.size()) || t == idx || bm.isAgentRemovedFromPlay(t)) continue;
        const PlacedAgent& tp = agents[static_cast<std::size_t>(t)];
        if (footprintDistance(dest, sz, tp.origin, tp.agent->getSize()) * 5 <= within_ft) { near = true; break; }
    }
    return near && isSeenTeleportSpace(bm, idx, dest, bm.gridCols() + bm.gridRows());
}

Cell CombatEngine::strikeLandingCell(const BattleMap& bm, int idx, const std::vector<int>& targets,
                                     int within_ft) const
{
    const auto& agents = bm.placedAgents();
    if (idx < 0 || idx >= static_cast<int>(agents.size())) return Cell{-1, -1};
    const PlacedAgent& me = agents[static_cast<std::size_t>(idx)];
    const int sz    = me.agent->getSize();
    const int reach = within_ft / 5;
    Cell best{-1, -1};
    int  best_d = 1 << 30;
    for (int t : targets) {
        if (t < 0 || t >= static_cast<int>(agents.size()) || t == idx) continue;
        const PlacedAgent& tp = agents[static_cast<std::size_t>(t)];
        const int tsz = tp.agent->getSize();
        for (int r = tp.origin.row - reach - sz + 1; r <= tp.origin.row + tsz - 1 + reach; ++r)
            for (int c = tp.origin.col - reach - sz + 1; c <= tp.origin.col + tsz - 1 + reach; ++c) {
                const Cell d{c, r};
                const int dist = footprintDistance(me.origin, sz, d, sz);
                if (dist >= best_d) continue;
                if (!isStrikeLandingCell(bm, idx, targets, d, within_ft)) continue;
                best = d;
                best_d = dist;
            }
    }
    return best;
}

} // namespace rpg
