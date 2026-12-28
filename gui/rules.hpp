#pragma once

// ─────────────────────────────────────────────────────────────────────────────
//  rules.hpp – pure D&D 5e rules primitives, free of CombatEngine
// ─────────────────────────────────────────────────────────────────────────────
//
//  R3 of COMBAT_REFACTOR_PLAN.md. combat_core.cpp's dice/modifier/AC/save/aura
//  primitives, lifted out as free functions in namespace rpg::rules. This is
//  the "950-in / 7-out sink" the plan's call-graph measurement found: nearly
//  every combat_*.cpp TU calls into these, and they call almost nothing back.
//  Header-only + `inline`, matching combat_internal.hpp's existing convention
//  for helpers shared across the combat_*.cpp translation units — no dedicated
//  .cpp, no CMakeLists.txt change.
//
//  Every function here takes `(const BattleMap&, ...)` and, only where a die is
//  actually rolled, a `CombatContext&` for rng_/logger_/the pending-roll state.
//  That's what makes them unit-testable with no CombatEngine and no map image.
//
//  Sequencing (per the plan): this header lands additively. CombatEngine's
//  methods in combat_core.cpp become one-line forwarders to these; nothing
//  else changes behavior. Migrating the ~950 call sites to call rules::
//  directly, and deleting the forwarders, is later, incremental, TU-by-TU
//  work — never a single sweep.
//
//  alliedFactions below is the single definition of the same-team-or-self test.
//  R3 landed it here as a 2-line duplicate of CombatEngine::areAllies (which
//  needed a live engine instance for no real reason — it only reads
//  bm.getAgentFaction); R4's VisibilityService::areAllies now forwards to it,
//  so there is one implementation again.
// ─────────────────────────────────────────────────────────────────────────────

#include "battle_map.hpp"
#include "combat_context.hpp"
#include "combat_forecast.hpp"    // SaveModSpec (WIN_PROB_PLAN L1)
#include "combat_internal.hpp"   // dndMod

#include <algorithm>
#include <cassert>
#include <cctype>
#include <format>
#include <random>
#include <source_location>
#include <string>
#include <utility>

namespace rpg::rules {

// ─────────────────────────────────────────────────────────────────────────────
//  Dice & RNG
// ─────────────────────────────────────────────────────────────────────────────

inline int roll(CombatContext& ctx, int sides, int modifier = 0,
                const std::source_location where = std::source_location::current())
{
    assert(sides >= 2 && "Die must have at least 2 sides");
    // One-shot advantage/disadvantage applies only to d20 Tests (damage dice ignore it).
    const int adv = (sides == 20) ? ctx.consumePendingAdvantage() : 0;

    // Portent Dice: if pending, return it instead of rolling (and clear).
    if (ctx.pending_portent_die_ >= 0) {
        int result = ctx.pending_portent_die_;
        ctx.pending_portent_die_ = -1;
        if (ctx.rec_->on()) {
            ctx.rec_->replaced(0, result, "Portent");
            if (RecRoll* r = ctx.rec_->currentRoll(); r && sides == 20) r->kept = result;
        }
        return result + modifier + ctx.consumePendingRollBonus();
    }

    std::uniform_int_distribution<int> d{1, sides};
    int die;
    if (adv != 0) {
        const int a = d(ctx.rng_), b = d(ctx.rng_);
        die = adv > 0 ? std::max(a, b) : std::min(a, b);   // pending advantage / disadvantage
        if (ctx.rec_->on()) {
            ctx.rec_->die(sides, a, where);
            ctx.rec_->die(sides, b, where);
            if (RecRoll* r = ctx.rec_->currentRoll()) {
                (adv > 0 ? r->adv_sources : r->dis_sources).emplace_back("held");
                r->adv = adv > 0 ? 1 : -1;
                r->kept = die;
            }
        }
    } else {
        die = d(ctx.rng_);
        if (ctx.rec_->on()) {
            ctx.rec_->die(sides, die, where);
            if (RecRoll* r = ctx.rec_->currentRoll(); r && sides == 20) r->kept = die;
        }
    }
    const int bonus = ctx.consumePendingRollBonus();
    if (bonus != 0 && ctx.rec_->on()) ctx.rec_->modifier("Bardic Inspiration", bonus);
    return die + modifier + bonus;
}

inline int rollAdvantage(CombatContext& ctx, int sides, int modifier = 0,
                             const std::source_location where = std::source_location::current())
{
    // Check if portent die is pending (need to apply after advantage logic).
    int pending_portent = ctx.pending_portent_die_;
    if (pending_portent >= 0) {
        ctx.pending_portent_die_ = -1;  // Consume it now
    }
    // Capture the Bardic bonus before the inner rolls so they don't consume it
    // mid-selection; it is added once after max().
    int roll_bonus = ctx.consumePendingRollBonus();
    // Consume any pending one-shot advantage/disadvantage up front so the inner roll()s don't
    // re-trigger it. A pending disadvantage cancels this explicit advantage (roll straight).
    const int pa = (sides == 20) ? ctx.consumePendingAdvantage() : 0;

    int result = (pa < 0) ? roll(ctx, sides, 0, where)
                           : std::max(roll(ctx, sides, 0, where), roll(ctx, sides, 0, where));

    if (ctx.rec_->on()) {
        if (pending_portent >= 0) ctx.rec_->replaced(result, pending_portent, "Portent");
        if (roll_bonus != 0) ctx.rec_->modifier("Bardic Inspiration", roll_bonus);
        if (RecRoll* r = ctx.rec_->currentRoll(); r && sides == 20) {
            r->adv  = (pa < 0) ? 0 : +1;
            r->kept = pending_portent >= 0 ? pending_portent : result;
        }
    }
    // Apply portent die if one was pending (after advantage selection).
    if (pending_portent >= 0) {
        if (ctx.logger_)
            ctx.logger_->log(std::format("Portent Die: replacing roll {} with {}", result, pending_portent));
        result = pending_portent;
    }

    // Flat modifier + Bardic bonus added once, after die selection / portent replacement.
    return result + modifier + roll_bonus;
}

inline int rollDisadvantage(CombatContext& ctx, int sides, int modifier = 0,
                                const std::source_location where = std::source_location::current())
{
    // Check if portent die is pending (need to apply after disadvantage logic).
    int pending_portent = ctx.pending_portent_die_;
    if (pending_portent >= 0) {
        ctx.pending_portent_die_ = -1;  // Consume it now
    }
    // Capture the Bardic bonus before the inner rolls so they don't consume it
    // mid-selection; it is added once after min().
    int roll_bonus = ctx.consumePendingRollBonus();
    // Consume any pending one-shot advantage/disadvantage up front. A pending advantage
    // cancels this explicit disadvantage (roll straight).
    const int pa = (sides == 20) ? ctx.consumePendingAdvantage() : 0;

    int result = (pa > 0) ? roll(ctx, sides, 0, where)
                           : std::min(roll(ctx, sides, 0, where), roll(ctx, sides, 0, where));

    if (ctx.rec_->on()) {
        if (pending_portent >= 0) ctx.rec_->replaced(result, pending_portent, "Portent");
        if (roll_bonus != 0) ctx.rec_->modifier("Bardic Inspiration", roll_bonus);
        if (RecRoll* r = ctx.rec_->currentRoll(); r && sides == 20) {
            r->adv  = (pa > 0) ? 0 : -1;
            r->kept = pending_portent >= 0 ? pending_portent : result;
        }
    }
    // Apply portent die if one was pending (after disadvantage selection).
    if (pending_portent >= 0) {
        if (ctx.logger_)
            ctx.logger_->log(std::format("Portent Die: replacing roll {} with {}", result, pending_portent));
        result = pending_portent;
    }

    // Flat modifier + Bardic bonus added once, after die selection / portent replacement.
    return result + modifier + roll_bonus;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Modifiers
// ─────────────────────────────────────────────────────────────────────────────

inline int spellcastingAbilityMod(const Agent::Stats& s) noexcept;

// Shillelagh (SP2, D4): is this the weapon the holder's active Shillelagh imbues? A melee
// attack with the named Club / Quarterstaff while shillelagh_turns > 0.
// Wild Shape (2024): a Druid in a beast form can't cast spells, until Beast Spells at Druid level 18.
// Only Wild Shape proper (no transform_spell): Shapechange keeps Spellcasting, and the shape spells'
// own rules are checked where they're cast.
inline bool wildShapeBarsSpells(const Agent::Stats& s) noexcept
{
    return s.wild_shape_active && s.transform_spell.empty() && s.classLevel(CharacterClass::Druid) < 18;
}

inline bool shillelaghOn(const Weapon& w, const Agent::Stats& s) noexcept
{
    return s.shillelagh_turns > 0 && !s.shillelagh_weapon.empty() &&
           w.type == WeaponType::Melee && w.name == s.shillelagh_weapon;
}

// Shillelagh's damage die by character level: 1d8, 1d10 at 5, 1d12 at 11, 2d6 at 17.
// Returns {num_dice, die_size}.
inline std::pair<int, int> shillelaghDie(const Agent::Stats& s) noexcept
{
    const int lvl = s.totalLevel();
    if (lvl >= 17) return {2, 6};
    if (lvl >= 11) return {1, 12};
    if (lvl >= 5)  return {1, 10};
    return {1, 8};
}

// Polearm Master — Pole Strike (GF5, D7): the weapons that have an opposite end to strike with —
// a Quarterstaff, a Spear, or a Heavy melee weapon with Reach. Matched by name like Shillelagh,
// so "Quarterstaff +1" and "Spear of Backbiting" qualify.
inline bool poleStrikeWeapon(const Weapon& w)
{
    if (w.type != WeaponType::Melee) return false;
    if (w.heavy && w.reach_ft >= 10) return true;
    std::string n = w.name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return n.find("quarterstaff") != std::string::npos || n.find("spear") != std::string::npos;
}

// Monk Martial Arts die size by Monk level (SRD 5.2): d6 (1–4), d8 (5–10), d10 (11–16), d12 (17+).
inline int martialArtsDieSize(int monk_level) noexcept
{
    if (monk_level >= 17) return 12;
    if (monk_level >= 11) return 10;
    if (monk_level >= 5)  return 8;
    return 6;
}

// Is this weapon slot an Unarmed Strike? The default Weapon ("Unarmed", no dice) and the GUI's
// "MonkUnarmed". Monster stat-block attacks named "Unarmed Strike" carry their own dice and are not
// touched.
inline bool isUnarmedStrike(const Weapon& w) noexcept
{
    return w.name == "Unarmed" || w.name == "MonkUnarmed";
}

// Unarmed Strike damage comes from the striker, not from whatever the weapon slot holds:
//  · a Monk strikes with the Martial Arts die (scaled by Monk level) + STR or DEX, proficient. The
//    Martial Arts Bonus Action strike adds its ability modifier, so the off-hand flag is cleared.
//  · anyone else deals 1 + STR Bludgeoning, proficient. rollDamage adds the 1 (unarmedFlatOne) unless
//    Tavern Brawler or Unarmed Fighting replaces it with a die.
// Idempotent: resolving a resolved weapon changes nothing.
inline void resolveUnarmedStrike(Weapon& w, const Agent::Stats& s)
{
    if (!isUnarmedStrike(w)) return;
    w.type       = WeaponType::Melee;
    w.proficient = true;
    const int monk = s.classLevel(CharacterClass::Monk);
    if (monk > 0) {
        const PhysicalDamage_t t = w.physicalDamageRolls.empty() ? Bludgeoning
                                                                 : w.physicalDamageRolls.front().type;
        w.name     = "MonkUnarmed";
        w.finesse  = true;
        w.off_hand = false;
        PhysicalDamageRoll die{};
        die.type     = t;
        die.num_dice = 1;
        die.die_size = martialArtsDieSize(monk);
        w.physicalDamageRolls = {die};
    }
}

// The "1" of a non-Monk's "1 + Strength modifier" Unarmed Strike: a dice-less "Unarmed" whose
// striker has neither Tavern Brawler nor Unarmed Fighting (each of those rolls a die instead).
inline int unarmedFlatOne(const Weapon& w, const Agent::Stats& s)
{
    return (w.name == "Unarmed" && w.physicalDamageRolls.empty() && w.magicDamageRolls.empty() &&
            !s.hasFeat("Tavern Brawler") && !s.hasFeat("Unarmed Fighting")) ? 1 : 0;
}

// Sleep (SRD 5.2): the spell whose targets fall asleep. Matched by name like Command / Shillelagh.
inline bool isSleepSpell(const Spell& sp) noexcept { return sp.name == "Sleep"; }

// "Creatures that don't sleep, such as elves, or that have Immunity to the Exhaustion condition
// automatically succeed on saves against [Sleep]." The Elf's Trance is a species flag.
inline bool sleepImmune(const Agent::Stats& s)
{
    return s.hasSpeciesFlag(kSpeciesTrance) || s.immuneToCondition("Exhaustion");
}

inline int attackModifier(const Weapon& w, const Agent::Stats& s) noexcept
{
    int base;
    if (w.finesse)
        base = std::max(abilityMod(s.str), abilityMod(s.dex));
    else if (w.thrown || w.type == WeaponType::Melee)
        base = abilityMod(s.str);
    else
        base = abilityMod(s.dex);

    // Pact of the Blade: the Warlock may use Charisma instead of STR/DEX for the
    // pact weapon's attack rolls (modeled as "whichever is best" — never worse).
    if (w.pact_weapon)
        base = std::max(base, abilityMod(s.cha));
    // Shillelagh: the spellcasting ability instead of Strength (never worse).
    if (shillelaghOn(w, s))
        base = std::max(base, spellcastingAbilityMod(s));

    // Archery fighting style: +2 to attack rolls with Ranged weapons (not thrown
    // melee weapons, which are Melee-type with the Thrown property).
    if (w.type == WeaponType::Ranged && !w.thrown && s.hasFeat("Archery"))
        base += 2;

    // attack_bonus: the DM's flat +hit to every attack roll (Edit Stats).
    return base + (w.proficient ? s.prof_bonus : 0) + s.attack_bonus;
}

inline int damageAbilityMod(const Weapon& w, const Agent::Stats& s) noexcept
{
    // Dhampir Vampiric Bite: 1d4 + Constitution modifier, in place of an Unarmed Strike's damage.
    if (w.name == "Vampiric Bite")
        return abilityMod(s.con);

    int base;
    if (w.finesse)
        base = std::max(abilityMod(s.str), abilityMod(s.dex));
    else if (w.thrown || w.type == WeaponType::Melee)
        base = abilityMod(s.str);
    else
        base = abilityMod(s.dex);

    // Pact of the Blade: CHA option for the pact weapon's damage rolls (never worse).
    if (w.pact_weapon)
        base = std::max(base, abilityMod(s.cha));
    if (shillelaghOn(w, s))
        base = std::max(base, spellcastingAbilityMod(s));

    return base;
}

// Cantrip damage tier by character level (total across classes): 0 below 5, then one more at
// 5, 11 and 17. A class-less stat block (totalLevel() == 0) stays at tier 0.
inline int cantripTier(const Agent::Stats& s) noexcept
{
    const int lvl = s.totalLevel();
    return lvl >= 17 ? 3 : lvl >= 11 ? 2 : lvl >= 5 ? 1 : 0;
}

// Modifier of the caster's spellcasting ability (no proficiency).
inline int spellcastingAbilityMod(const Agent::Stats& s) noexcept
{
    auto abilityScore = [&]() -> int {
        switch (s.spellcasting_ability) {
            case 0: return s.str;
            case 1: return s.dex;
            case 2: return s.con;
            case 3: return s.intel;
            case 4: return s.wis;
            default: return s.cha;
        }
    }();
    int m = (abilityScore - 10) / 2;
    if (abilityScore < 10 && (abilityScore - 10) % 2 != 0) --m;
    return m;
}

// attack_bonus (every attack roll) and spell_attack_bonus are the DM's flat Edit Stats bonuses.
inline int spellAttackMod(const Agent::Stats& s) noexcept
{
    return s.prof_bonus + spellcastingAbilityMod(s) + s.attack_bonus + s.spell_attack_bonus;
}

inline int spellSaveDc(const Agent::Stats& s) noexcept
{
    // Sorcerer Innate Sorcery: +1 to spell save DC while active.
    int innate = (s.innate_sorcery_turns > 0) ? 1 : 0;
    // Not 8 + spellAttackMod: the attack bonuses must not leak into the DC.
    return 8 + s.prof_bonus + spellcastingAbilityMod(s) + innate + s.spell_dc_bonus;
}

inline int spellSaveDcFromAbility(const Agent::Stats& s, SaveAbility_t ability) noexcept
{
    auto abilityScore = [&]() -> int {
        switch (ability) {
            case SaveStr:  return s.str;
            case SaveDex:  return s.dex;
            case SaveCon:  return s.con;
            case SaveInt:  return s.intel;
            case SaveWis:  return s.wis;
            default:              return s.cha;
        }
    }();
    int m = (abilityScore - 10) / 2;
    if (abilityScore < 10 && (abilityScore - 10) % 2 != 0) --m;
    // Sorcerer Innate Sorcery: +1 to spell save DC while active.
    int innate = (s.innate_sorcery_turns > 0) ? 1 : 0;
    return 8 + s.prof_bonus + m + innate;
}

// ── Enspelled items (ENSPELLED_ITEMS_PLAN.md E2) ────────────────────────────
// The ItemSpells a tagged spell is cast from: the items row / weapons row / armor slot the tag
// names, provided the item there still carries that name. nullptr for an ordinary spell, and for
// a stale tag (the item moved or left), which then can't be cast until E3 rebuilds the list.
inline const ItemSpells* itemSpellsFor(const PlacedAgent& pa, const Spell& sp) noexcept
{
    const auto i = static_cast<std::size_t>(sp.item_slot);
    if (sp.item_slot < 0) return nullptr;
    switch (sp.item_source) {
        case Spell::FromItem:
            if (i < pa.items.size() && pa.items[i].name == sp.item_name) return &pa.items[i].item_spells;
            break;
        case Spell::FromWeapon:
            if (i < pa.weapons.size() && pa.weapons[i].name == sp.item_name) return &pa.weapons[i].item_spells;
            break;
        case Spell::FromArmor:
            if (i < pa.armor.size() && pa.armor[i].name == sp.item_name) return &pa.armor[i].item_spells;
            break;
        default: break;
    }
    return nullptr;
}

inline ItemSpells* itemSpellsFor(PlacedAgent& pa, const Spell& sp) noexcept
{
    return const_cast<ItemSpells*>(itemSpellsFor(std::as_const(pa), sp));
}

// Can the item pay for this cast right now: present, active (attuned if it must be, D5), and
// holding the use or charges (D3/D4)?
inline bool itemSpellCastable(const PlacedAgent& pa, const Spell& sp) noexcept
{
    const ItemSpells* is = itemSpellsFor(pa, sp);
    return is && is->active() && is->canCast(sp.name, sp.item_charge_cost);
}

// ── Passive item bonuses (RAVENLOFT_ITEMS_PLAN.md M1) ───────────────────────
// The sum of the bonuses of every item the creature carries (D9: items rows, weapons rows,
// worn armor) that is switched on (attuned, or needing no attunement: D5). A spell_class
// bonus counts only for a holder with that class; `with_class_bonuses` false leaves those
// out (an item-cast spell is the item's, not "your Warlock spell").
inline ItemBonuses carriedItemBonuses(const PlacedAgent& pa, bool with_class_bonuses = true) noexcept
{
    ItemBonuses total{};
    const Agent::Stats& s = pa.agent->getStats();
    auto add = [&](const std::string& name, const ItemSpells& is) {
        if (name.empty() || !is.attunedOrFree() || !is.bonuses.any()) return;
        const ItemBonuses& b = is.bonuses;
        total.ac         += b.ac;
        total.initiative += b.initiative;
        total.saves      += b.saves;
        const bool class_ok = b.spell_class <= 0 ||
            (with_class_bonuses && s.hasClass(static_cast<CharacterClass>(b.spell_class)));
        if (class_ok) {
            total.spell_attack += b.spell_attack;
            total.spell_dc     += b.spell_dc;
        }
    };
    for (const Item& it : pa.items)     add(it.name, it.item_spells);
    for (const Weapon& w : pa.weapons)  add(w.name, w.item_spells);
    for (const Armor& a : pa.armor)     add(a.name, a.item_spells);
    return total;
}

// The holder's own spell save DC / spell attack bonus, items included (Counterspell, and every
// spell that does not use an item's authored value).
inline int holderSpellSaveDc(const PlacedAgent& pa) noexcept
{
    return spellSaveDc(pa.agent->getStats()) + carriedItemBonuses(pa).spell_dc;
}

inline int holderSpellAttackMod(const PlacedAgent& pa) noexcept
{
    return spellAttackMod(pa.agent->getStats()) + carriedItemBonuses(pa).spell_attack;
}

// D1: the item's authored save DC / spell attack bonus when it has one, else the holder's own
// with their item bonuses (M1). A spell cast from an item that uses the holder's DC (the Staff
// of Power's) takes the general bonuses but not a class-restricted one (the Rod's).
inline int spellSaveDcFor(const PlacedAgent& pa, const Spell& sp) noexcept
{
    if (sp.fixed_save_dc > 0) return sp.fixed_save_dc;   // a summon's Engulf: its summoner's DC
    const ItemSpells* is = itemSpellsFor(pa, sp);
    if (is && is->spell_dc > 0) return is->spell_dc;
    return spellSaveDc(pa.agent->getStats()) + carriedItemBonuses(pa, is == nullptr).spell_dc;
}

inline int spellAttackModFor(const PlacedAgent& pa, const Spell& sp) noexcept
{
    const ItemSpells* is = itemSpellsFor(pa, sp);
    // The item's fixed bonus, plus the holder's flat attack_bonus (it applies to every attack roll).
    if (is && is->spell_attack > 0) return is->spell_attack + pa.agent->getStats().attack_bonus;
    return spellAttackMod(pa.agent->getStats()) + carriedItemBonuses(pa, is == nullptr).spell_attack;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Armor Class
// ─────────────────────────────────────────────────────────────────────────────

inline int calculateACBeforeItemBonuses(const BattleMap& bm, int agent_idx) noexcept;

// AC, plus the passive AC bonus of carried magic items (M1: the Staff of Power's +2). Applies to
// NPCs too: an NPC's published AC does not include an item the DM handed it.
inline int calculateAC(const BattleMap& bm, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return 10;  // default AC
    return calculateACBeforeItemBonuses(bm, agent_idx) +
           carriedItemBonuses(agents[static_cast<std::size_t>(agent_idx)]).ac;
}

inline int calculateACBeforeItemBonuses(const BattleMap& bm, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return 10;  // default AC

    const PlacedAgent& pa = agents[static_cast<std::size_t>(agent_idx)];

    // Check if any armor is equipped.
    bool has_armor = false;
    for (const auto& piece : pa.armor) {
        if (!piece.name.empty()) {
            has_armor = true;
            break;
        }
    }

    // Barbarian Unarmored Defense: AC = 10 + DEX + CON (no armor worn).
    if (pa.agent->getStats().hasClass(CharacterClass::Barbarian) && !has_armor) {
        int dex_mod = (pa.agent->getStats().dex - 10) / 2;
        int con_mod = (pa.agent->getStats().con - 10) / 2;
        int ac = 10 + dex_mod + con_mod;

        for (const Weapon& shield : pa.weapons) {
            if (shield.is_shield || shield.name.find("Shield") != std::string::npos || shield.off_hand) {
                ac += shield.ac_bonus;
                break;
            }
        }
        ac += pa.agent->getStats().ac_temporary_modifications;
        return ac;
    }

    // Monk Unarmored Defense: AC = 10 + DEX + WIS (no armor worn).
    if (pa.agent->getStats().hasClass(CharacterClass::Monk) && !has_armor) {
        int dex_mod = (pa.agent->getStats().dex - 10) / 2;
        int wis_mod = (pa.agent->getStats().wis - 10) / 2;
        int ac = 10 + dex_mod + wis_mod;

        for (const Weapon& shield : pa.weapons) {
            if (shield.is_shield || shield.name.find("Shield") != std::string::npos || shield.off_hand) {
                ac += shield.ac_bonus;
                break;
            }
        }
        ac += pa.agent->getStats().ac_temporary_modifications;
        return ac;
    }

    // College of Dance Bard (L3+) Unarmored Defense: AC = 10 + DEX + CHA (no armor worn).
    if (pa.agent->getStats().hasClass(CharacterClass::Bard) &&
        pa.agent->getStats().bard_subclass == BardCollege::DancePath &&
        pa.agent->getStats().classLevel(CharacterClass::Bard) >= 3 && !has_armor) {
        int dex_mod = (pa.agent->getStats().dex - 10) / 2;
        int cha_mod = (pa.agent->getStats().cha - 10) / 2;
        int ac = 10 + dex_mod + cha_mod;

        for (const Weapon& shield : pa.weapons) {
            if (shield.is_shield || shield.name.find("Shield") != std::string::npos || shield.off_hand) {
                ac += shield.ac_bonus;
                break;
            }
        }
        ac += pa.agent->getStats().ac_temporary_modifications;
        return ac;
    }

    // Draconic Sorcerer (L3+) Draconic Resilience: AC = 10 + DEX + CHA (no armor worn).
    if (pa.agent->getStats().hasClass(CharacterClass::Sorcerer) &&
        pa.agent->getStats().sorcerer_subclass == SorcererSubclass::DraconicPath &&
        pa.agent->getStats().classLevel(CharacterClass::Sorcerer) >= 3 && !has_armor) {
        int dex_mod = (pa.agent->getStats().dex - 10) / 2;
        int cha_mod = (pa.agent->getStats().cha - 10) / 2;
        int ac = 10 + dex_mod + cha_mod;

        for (const Weapon& shield : pa.weapons) {
            if (shield.is_shield || shield.name.find("Shield") != std::string::npos || shield.off_hand) {
                ac += shield.ac_bonus;
                break;
            }
        }
        ac += pa.agent->getStats().ac_temporary_modifications;
        return ac;
    }

    // Armor of Shadows invocation (code 5): the Warlock keeps Mage Armor up at all
    // times (free, no slot), so model it as unarmored defense AC = 13 + DEX when no
    // armor is worn. Mage Armor does not cap DEX.
    if (pa.agent->getStats().hasClass(CharacterClass::Warlock) &&
        pa.agent->getStats().hasInvocation(5) && !has_armor) {
        int dex_mod = (pa.agent->getStats().dex - 10) / 2;
        int ac = 13 + dex_mod;

        for (const Weapon& shield : pa.weapons) {
            if (shield.is_shield || shield.name.find("Shield") != std::string::npos || shield.off_hand) {
                ac += shield.ac_bonus;
                break;
            }
        }
        ac += pa.agent->getStats().ac_temporary_modifications;
        return ac;
    }

    // Standard AC calculation (non-Barbarian/Monk or wearing armor).
    int ac = pa.agent->getStats().base_ac;

    // base_ac carries two conventions depending on origin:
    //   · PCs (is_npc == false): base_ac is the PRE-DEX armor base entered in the GUI
    //     stat dialog (e.g. 11 for leather). DEX, armor-piece bonuses, shield, and the
    //     defensive fighting styles/feats are layered on here.
    //   · NPCs / monsters (is_npc == true): base_ac is the FINAL published AC from the
    //     stat block, with DEX/armor/shield already folded in. Re-adding any of them
    //     would double-count, so the whole layering block is skipped for NPCs — only
    //     transient ac_temporary_modifications (Shield spell, acid, etc.) apply below.
    if (!pa.agent->getStats().is_npc) {
        int dex_mod = (pa.agent->getStats().dex - 10) / 2;
        int dex_mod_cap = 30;  // Default: no cap (light armor/unarmored)

        for (const auto& piece : pa.armor) {
            if (!piece.name.empty()) {
                dex_mod_cap = std::min(dex_mod_cap, piece.dex_mod_cap);
            }
        }

        // Medium Armor Master (general feat) — while wearing Medium armor, the DEX bonus to AC may be
        // as high as +3 instead of the usual +2. Medium armor is the equipped set whose most restrictive
        // cap is 2 (heavy armor's cap is 0 and is left unchanged).
        if (dex_mod_cap == 2 && pa.agent->getStats().hasFeat("Medium Armor Master"))
            dex_mod_cap = 3;

        int capped_dex_mod = std::min(dex_mod, dex_mod_cap);
        ac += capped_dex_mod;

        for (const auto& piece : pa.armor) {
            if (!piece.name.empty()) {
                ac += piece.ac_bonus;
            }
        }

        for (const Weapon& shield : pa.weapons) {
            if (shield.is_shield || shield.name.find("Shield") != std::string::npos || shield.off_hand) {
                ac += shield.ac_bonus;
                break;
            }
        }

        // Defense fighting style: +1 AC while wearing armor (the unarmored Barbarian/Monk
        // branches above return early, so this correctly applies only with armor on).
        if (has_armor && pa.agent->getStats().hasFeat("Defense"))
            ac += 1;

        // Dual Wielder (general feat) — Enhanced Dual Wielding grants +1 AC while wielding a melee
        // weapon in each hand (the main-hand and off-hand slots both hold a real, non-Shield melee
        // weapon). The off-hand bonus attack itself is already modeled via the off_hand weapon flag.
        if (pa.agent->getStats().hasFeat("Dual Wielder")) {
            auto is_melee_weapon = [](const Weapon& w) {
                return w.type == WeaponType::Melee && !w.is_shield &&
                       w.name.find("Shield") == std::string::npos &&
                       (!w.physicalDamageRolls.empty() || !w.magicDamageRolls.empty());
            };
            const auto& ws = pa.weapons;
            if (ws.size() >= 2 && is_melee_weapon(ws[0]) && is_melee_weapon(ws[1]))
                ac += 1;
        }
    }

    // Add temporary modifications (apply to PCs and NPCs alike — Shield spell, acid, etc.)
    ac += pa.agent->getStats().ac_temporary_modifications;

    return ac;
}

inline bool isHoldingShield(const BattleMap& bm, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return false;
    for (const Weapon& w : agents[static_cast<std::size_t>(agent_idx)].weapons) {
        if (w.is_shield || (!w.name.empty() && w.name.find("Shield") != std::string::npos))
            return true;
    }
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
//  DEX save for half damage — Rogue Evasion and Shield Master Interpose Shield
//  (ADDRESSING_OPEN_ITEMS.md D4). The one place either feature changes the damage of a
//  DEX save against an effect that deals half on a success.
// ─────────────────────────────────────────────────────────────────────────────

enum class DexHalfOutcome { Normal, Evasion, Interpose };

struct DexHalfResult {
    int            damage = 0;                        // the damage the target takes
    DexHalfOutcome how    = DexHalfOutcome::Normal;   // which feature, if any, changed it
};

// `damage` is the damage after the ordinary rule (already halved when `saved`). Evasion (Rogue
// L7+, not Incapacitated): a success takes none, a failure half. Otherwise Interpose Shield
// (Shield Master, Shield held, reaction available): a success takes none and spends the
// reaction; a failure is unchanged. Evasion wins when both apply, since it costs nothing.
// Callers decide that the save is a DEX save. `half_on_success` false (a save cantrip, an
// all-or-nothing effect) keeps Interpose out: the success already costs nothing. Evasion still
// runs there, as it did before this helper existed.
// The pure half (WIN_PROB_PLAN L11): which of the two the target has right now. `interpose` is only
// the readiness (feat, Shield held, reaction free); the save's result and the damage decide the rest.
struct DexHalfFeatures {
    bool evasion   = false;
    bool interpose = false;
};

inline DexHalfFeatures dexHalfFeatures(const BattleMap& bm, int target_idx) noexcept
{
    DexHalfFeatures f;
    if (target_idx < 0 || static_cast<std::size_t>(target_idx) >= bm.placedAgents().size()) return f;
    const Agent::Stats s = bm.getAgentStats(target_idx);
    const Agent::Conditions c = bm.getAgentConditions(target_idx);
    f.evasion   = s.hasClass(CharacterClass::Rogue) && s.classLevel(CharacterClass::Rogue) >= 7 && !c.incapacitated;
    f.interpose = s.hasFeat("Shield Master") && isHoldingShield(bm, target_idx) && canTakeReaction(c);
    return f;
}

inline DexHalfResult dexSaveForHalf(BattleMap& bm, int target_idx, bool saved, int damage,
                                    bool half_on_success = true) noexcept
{
    DexHalfResult res{damage, DexHalfOutcome::Normal};
    if (target_idx < 0 || static_cast<std::size_t>(target_idx) >= bm.placedAgents().size()) return res;
    const DexHalfFeatures f = dexHalfFeatures(bm, target_idx);
    if (f.evasion) {
        res.damage = saved ? 0 : damage / 2;
        res.how    = DexHalfOutcome::Evasion;
        return res;
    }
    if (saved && half_on_success && damage > 0 && f.interpose) {
        Agent::Conditions c = bm.getAgentConditions(target_idx);
        c.reaction_used = true;
        bm.setAgentConditions(target_idx, c);
        res.damage = 0;
        res.how    = DexHalfOutcome::Interpose;
    }
    return res;
}

inline bool canEquipArmor(const BattleMap& bm, int agent_idx, const Armor& armor) noexcept
{
    // If armor has no STR requirement, it can always be equipped.
    if (!armor.requires_strength)
        return true;

    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size())
        return false;

    const PlacedAgent& pa = agents[static_cast<std::size_t>(agent_idx)];
    return pa.agent->getStats().str >= armor.str_requirement;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Two-way seals: Forcecage Box and Untouchable
// ─────────────────────────────────────────────────────────────────────────────

// True when a two-way seal separates two creatures, so NO attack, spell, effect, reaction or
// perception passes between them. Forcecage Box: exactly one is sealed inside a box (opposite sides
// of its wall). Untouchable (DM-set: Etherealness, Strahd phased into a wall or floor): exactly one
// is untouchable — two untouchable creatures share the same "side" and interact normally.
inline bool sealedApart(const Agent::Conditions& a, const Agent::Conditions& b) noexcept
{
    return a.forcecage_sealed != b.forcecage_sealed || a.untouchable != b.untouchable;
}

// Untouchable alone: exactly one of the two placed agents is untouchable. Used where the Forcecage
// seal deliberately does NOT apply (threat, opportunity attacks, NPC planning, occupancy).
inline bool untouchableApart(const BattleMap& bm, int a_idx, int b_idx) noexcept
{
    return bm.getAgentConditions(a_idx).untouchable != bm.getAgentConditions(b_idx).untouchable;
}

// Log wording for why sealedApart(a, b) held (Untouchable wins when both apply).
inline const char* sealReason(const Agent::Conditions& a, const Agent::Conditions& b) noexcept
{
    return a.untouchable != b.untouchable ? "Untouchable: out of reach" : "a Forcecage wall blocks it";
}

// ─────────────────────────────────────────────────────────────────────────────
//  Paladin / advantage auras (team-scoped emanations)
// ─────────────────────────────────────────────────────────────────────────────

// Same-team-or-self check. Canonical definition: VisibilityService::areAllies (and hence
// CombatEngine::areAllies) forwards here — see the file header note.
inline bool alliedFactions(const BattleMap& bm, int a_idx, int b_idx) noexcept
{
    if (a_idx == b_idx) return true;
    int fa = bm.getAgentFaction(a_idx);
    int fb = bm.getAgentFaction(b_idx);
    return fa != 0 && fa == fb;
}

inline int bestPaladinAura(const BattleMap& bm, int agent_idx, int min_level,
                            PaladinOath require_oath = PaladinOathNone) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size()) return 0;
    const PlacedAgent& self_pa = agents[static_cast<std::size_t>(agent_idx)];
    const int self_size = self_pa.agent->getSize();

    int best = 0;
    for (int p = 0; p < static_cast<int>(agents.size()); ++p) {
        const PlacedAgent& ppa = agents[static_cast<std::size_t>(p)];
        const Agent::Stats& ps = ppa.agent->getStats();
        if (ps.lacksClass(CharacterClass::Paladin) || ps.classLevel(CharacterClass::Paladin) < min_level) continue;
        // Oath-specific auras (e.g. Aura of Warding) emanate only from a Paladin of that oath.
        if (require_oath != PaladinOathNone && ps.paladin_oath != require_oath) continue;
        // The aura emanates only from a conscious Paladin.
        if (ps.hp_cur <= 0) continue;
        const Agent::Conditions& pc = ppa.agent->getConditions();
        if (pc.unconscious || pc.incapacitated) continue;
        // The Paladin always benefits from its own aura; others must be same-team allies.
        if (p != agent_idx && !alliedFactions(bm, agent_idx, p)) continue;
        const int radius_ft = (ps.classLevel(CharacterClass::Paladin) >= 18) ? 30 : 10;
        const int d = footprintDistance(self_pa.origin, self_size,
                                        ppa.origin, ppa.agent->getSize());
        if (d * 5 > radius_ft) continue;
        // An aura is an Emanation, and an Emanation is blocked by Total Cover: standing on the
        // far side of a wall from the Paladin puts you outside the aura even when you're close.
        if (p != agent_idx &&
            !bm.hasLineOfSight(ppa.origin, ppa.agent->getSize(), self_pa.origin, self_size))
            continue;
        best = std::max(best, std::max(1, dndMod(ps.cha)));
    }
    return best;
}

inline int auraSaveBonus(const BattleMap& bm, int agent_idx) noexcept
{
    return bestPaladinAura(bm, agent_idx, 6);   // Aura of Protection (L6+)
}

inline bool hasAuraOfCourage(const BattleMap& bm, int agent_idx) noexcept
{
    return bestPaladinAura(bm, agent_idx, 10) > 0;   // Aura of Courage (L10+)
}

inline bool hasAuraOfWarding(const BattleMap& bm, int agent_idx) noexcept
{
    // Oath of the Ancients L7+ Aura of Warding: Resistance to Necrotic/Psychic/Radiant in the aura.
    return bestPaladinAura(bm, agent_idx, 7, OathOfAncientsPath) > 0;
}

inline bool hasAuraOfAlacrity(const BattleMap& bm, int agent_idx) noexcept
{
    // Oath of Glory L7+ Aura of Alacrity: +10 ft Speed while in the aura (self always qualifies).
    return bestPaladinAura(bm, agent_idx, 7, OathOfGloryPath) > 0;
}

// True when the caster-following Emanation `eff` reaches agent_idx: the caster is conscious, and
// agent_idx is the caster or a same-faction ally within eff.spell.radius ft (Euclidean, from the
// caster's live origin) with no Total Cover between them. Shared by every spell aura below.
inline bool auraEffectReaches(const BattleMap& bm, const ActiveSpellEffect& eff, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size()) return false;
    const int src = eff.caster_idx;
    if (src < 0 || static_cast<std::size_t>(src) >= agents.size()) return false;
    const PlacedAgent& self_pa = agents[static_cast<std::size_t>(agent_idx)];
    const PlacedAgent& src_pa  = agents[static_cast<std::size_t>(src)];
    if (src_pa.agent->getStats().hp_cur <= 0) return false;
    const Agent::Conditions& sc = src_pa.agent->getConditions();
    if (sc.unconscious || sc.incapacitated) return false;
    if (agent_idx != src && !alliedFactions(bm, agent_idx, src)) return false;
    const int dx = self_pa.origin.col - src_pa.origin.col;
    const int dy = self_pa.origin.row - src_pa.origin.row;
    if ((dx * dx + dy * dy) * 25 > eff.spell.radius * eff.spell.radius) return false;
    return agent_idx == src ||
           bm.hasLineOfSight(src_pa.origin, src_pa.agent->getSize(),
                             self_pa.origin, self_pa.agent->getSize());
}

// Holy Aura (SP6, D10): the live Holy Aura effect whose 30-ft Emanation covers agent_idx, or
// nullptr. "Creatures of your choice" is modeled as the caster and its allies (as Crusader's
// Mantle). An affected creature has Advantage on all saves (saveAdvantageFor), attack rolls
// against it have Disadvantage, and a Fiend or Undead that hits it in melee saves (CON) or is Blinded.
inline constexpr const char* kHolyAura = "Holy Aura";
inline const ActiveSpellEffect* holyAuraOver(const BattleMap& bm, int agent_idx) noexcept
{
    for (const ActiveSpellEffect& eff : bm.activeSpellEffects())
        if (eff.spell.name == kHolyAura && auraEffectReaches(bm, eff, agent_idx)) return &eff;
    return nullptr;
}

// Globe of Invulnerability (SP6, D10): true when a spell of `spell_level` cast by caster_idx can't
// affect target_idx — the target stands in a Globe's (immobile) barrier, the caster stands outside
// it, and the spell's level is at most 5 (+1 per slot level of the Globe above 6). A footprint
// counts as inside when any of its cells is in the barrier's cells.
inline constexpr const char* kGlobeOfInvulnerability = "Globe of Invulnerability";
inline bool globeShields(const BattleMap& bm, int caster_idx, int target_idx, int spell_level) noexcept
{
    const auto& agents = bm.placedAgents();
    if (target_idx < 0 || static_cast<std::size_t>(target_idx) >= agents.size()) return false;
    auto inside = [&](const ActiveSpellEffect& eff, int idx) {
        if (idx < 0 || static_cast<std::size_t>(idx) >= agents.size()) return false;
        const PlacedAgent& pa = agents[static_cast<std::size_t>(idx)];
        const int sz = pa.agent->getSize();
        for (const Cell& c : eff.cells)
            if (c.col >= pa.origin.col && c.col < pa.origin.col + sz &&
                c.row >= pa.origin.row && c.row < pa.origin.row + sz)
                return true;
        return false;
    };
    for (const ActiveSpellEffect& eff : bm.activeSpellEffects()) {
        if (eff.spell.name != kGlobeOfInvulnerability) continue;
        const int cap = 5 + std::max(0, eff.cast_level - 6);
        if (spell_level > cap) continue;
        if (inside(eff, target_idx) && !inside(eff, caster_idx)) return true;
    }
    return false;
}

inline bool hasAdvantageAura(const BattleMap& bm, int agent_idx) noexcept
{
    // The caster and same-team allies within the radius, the caster conscious, no Total Cover
    // (auraEffectReaches). Reads the caster's live origin, so the aura follows them.
    for (const ActiveSpellEffect& eff : bm.activeSpellEffects())
        if (eff.spell.grants_advantage_aura && auraEffectReaches(bm, eff, agent_idx)) return true;
    return false;
}

// Weapon damage rider from an ally's aura (RAVENLOFT M8: Crusader's Mantle — "you and your allies
// each deal an extra 1d4 Radiant damage when hitting with a weapon or an Unarmed Strike" while in
// the 30-ft Emanation). The rider of the first live anchored effect whose spell carries a
// weapon_rider and reaches agent_idx; num_dice 0 when none. Same reach rules as hasAdvantageAura.
inline MagicDamageRoll weaponRiderAura(const BattleMap& bm, int agent_idx) noexcept
{
    const auto& agents = bm.placedAgents();
    MagicDamageRoll none{MagicDamage_t::Radiant, 0, 4, 0};
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size()) return none;
    const PlacedAgent& self_pa = agents[static_cast<std::size_t>(agent_idx)];
    for (const ActiveSpellEffect& eff : bm.activeSpellEffects()) {
        if (eff.spell.weapon_rider.num_dice <= 0 || !eff.spell.moves_with_caster) continue;
        const int src = eff.caster_idx;
        if (src < 0 || static_cast<std::size_t>(src) >= agents.size()) continue;
        const PlacedAgent& src_pa = agents[static_cast<std::size_t>(src)];
        if (src_pa.agent->getStats().hp_cur <= 0) continue;
        const Agent::Conditions& sc = src_pa.agent->getConditions();
        if (sc.unconscious || sc.incapacitated) continue;
        if (agent_idx != src && !alliedFactions(bm, agent_idx, src)) continue;
        const int dx = self_pa.origin.col - src_pa.origin.col;
        const int dy = self_pa.origin.row - src_pa.origin.row;
        if ((dx * dx + dy * dy) * 25 > eff.spell.radius * eff.spell.radius) continue;
        if (agent_idx != src &&
            !bm.hasLineOfSight(src_pa.origin, src_pa.agent->getSize(),
                               self_pa.origin, self_pa.agent->getSize()))
            continue;
        return eff.spell.weapon_rider;
    }
    return none;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Saving throws
// ─────────────────────────────────────────────────────────────────────────────

// Canonical saving-throw modifier for agent_idx vs ability `ab`: ability modifier + proficiency
// (if proficient) + aura bonuses. Not const-safe by nature: rolls Bless's 1d4 (mutates ctx.rng_)
// when the saver is blessed.
// "STR" … "CHA": a save's ability as the encounter record names it (Step 5d).
inline const char* saveAbbrev(SaveAbility_t ab) noexcept
{
    switch (ab) {
        case SaveStr: return "STR";
        case SaveDex: return "DEX";
        case SaveCon: return "CON";
        case SaveInt: return "INT";
        case SaveWis: return "WIS";
        default:      return "CHA";
    }
}

// The pure half of saveModFor (WIN_PROB_PLAN L1): its flat pieces and the dice it will roll.
inline SaveModSpec saveModSpec(const BattleMap& bm, int agent_idx, SaveAbility_t ab) noexcept
{
    SaveModSpec m;
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size()) return m;
    const Agent::Stats& s = agents[static_cast<std::size_t>(agent_idx)].agent->getStats();
    int score = 0; bool prof = false;
    switch (ab) {
        case SaveStr: score = s.str;   prof = s.save_prof_str;   break;
        case SaveDex: score = s.dex;   prof = s.save_prof_dex;   break;
        case SaveCon: score = s.con;   prof = s.save_prof_con;   break;
        case SaveInt: score = s.intel; prof = s.save_prof_intel; break;
        case SaveWis: score = s.wis;   prof = s.save_prof_wis;   break;
        default:      score = s.cha;   prof = s.save_prof_cha;   break;
    }
    m.ability     = dndMod(score);
    m.proficiency = prof ? s.prof_bonus : 0;
    m.aura        = auraSaveBonus(bm, agent_idx);
    m.items       = carriedItemBonuses(agents[static_cast<std::size_t>(agent_idx)]).saves;   // M1
    m.blessed     = s.blessed;
    m.baned       = s.baned;
    return m;
}

inline int saveModFor(const BattleMap& bm, CombatContext& ctx, int agent_idx, SaveAbility_t ab,
                      const std::source_location where = std::source_location::current()) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size()) return 0;
    const SaveModSpec sp = saveModSpec(bm, agent_idx, ab);
    int m = sp.ability + sp.proficiency;
    // Bless — add 1d4 to the saving throw (rolled fresh per save).
    if (sp.blessed) {
        int bless_d4 = roll(ctx, 4, 0, where);
        m += bless_d4;
        ctx.rec_->modifier("Bless", bless_d4);
        if (ctx.logger_)
            ctx.logger_->log(std::format("Bless: +{} to {} save", bless_d4,
                                          agents[static_cast<std::size_t>(agent_idx)].agent->name()));
    }
    // Bane — subtract 1d4 from the saving throw (rolled fresh per save). Stacks with Bless.
    if (sp.baned) {
        int bane_d4 = roll(ctx, 4, 0, where);
        m -= bane_d4;
        ctx.rec_->modifier("Bane", -bane_d4);
        if (ctx.logger_)
            ctx.logger_->log(std::format("Bane: -{} to {} save", bane_d4,
                                          agents[static_cast<std::size_t>(agent_idx)].agent->name()));
    }
    if (ctx.rec_->on() && ctx.rec_->currentRoll()) {   // the encounter record's named pieces (E4)
        ctx.rec_->modifier("ability", sp.ability);
        ctx.rec_->modifier("proficiency", sp.proficiency);
        ctx.rec_->modifier("aura", sp.aura);
        ctx.rec_->modifier("items", sp.items);
        if (RecRoll* r = ctx.rec_->currentRoll(); r && r->ability.empty()) r->ability = saveAbbrev(ab);
    }
    return m + sp.aura + sp.items;
}

// Ability-scoped save Advantage (Phase 0.3) — the symmetric counterpart to
// CombatEngine::curseSaveDisadvantage (which stays on the engine: it reads
// the ConditionTracker, not just the BattleMap). Data-driven off
// Stats::save_advantage_mask so any "Advantage on X saves" buff (Haste's DEX
// save, future effects) is honored at every save site without a per-feature branch.
inline bool saveAdvantageFor(const BattleMap& bm, int agent_idx, SaveAbility_t ab) noexcept
{
    const auto& agents = bm.placedAgents();
    if (agent_idx < 0 || static_cast<std::size_t>(agent_idx) >= agents.size()) return false;
    const Agent::Stats& s = agents[static_cast<std::size_t>(agent_idx)].agent->getStats();
    // Foresight grants Advantage on ALL saving throws (in addition to attack rolls), so it is
    // honored here for every ability without needing to flip each mask bit.
    if (s.has_foresight) return true;
    // Holy Aura: Advantage on all saving throws while in the aura.
    if (holyAuraOver(bm, agent_idx)) return true;
    return (s.save_advantage_mask & (1 << static_cast<int>(ab))) != 0;
}

} // namespace rpg::rules
