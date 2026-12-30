// ─────────────────────────────────────────────────────────────────────────────
//  Layer 2: one creature's one-spell turn (WIN_PROB_PLAN.md W3b3c, decisions U8-U10).
//
//  runAoeTurn / runCasterTurn on a copy: the plan from npcPlanAoeCast / npcPlanCasterCast, the
//  approach move and the re-plan, then the one cast, or the weapon turn they fall back to (the W3b2
//  DP). The cast is read as executeSpellBody resolves it: npcPickMetamagic's option, the target
//  list from castBaseTargets / castFinalTargets, the per-target gates, then per target Layer 1 (the
//  save spec, the spell attack, the damage spec) and the spell's conditions on the save or the hit.
//
//  U9: an area spell's damage is ONE roll for every creature in it (executeSpellBody's shared roll).
//  The forecast conditions on that roll R, so given R and a creature's save its damage is fixed, and
//  the saves are independent per creature: the joint branches (whose events are each creature's save
//  and drop) are exact. Past kMaxJoint creatures it keeps per-creature marginals only.
//
//  The concentration save a damaged creature makes is executeSpellBody's: one per die rolled, each
//  on the damage divided by the dice (DC max(10, that / 2)), stopping at the first failure.
//
//  Not here (`unmodelled`, U10 / T8): the spell's later turns (repeat saves, durations, zones),
//  concentration taken by the caster, healing amounts, summons and terrain, reactions (Counterspell,
//  Shield, Silvery Barbs: W4), and the per-cast riders listed in riderNotes().
// ─────────────────────────────────────────────────────────────────────────────

#include "combat.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"
#include "species.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace rpg {

namespace {

constexpr double kEps      = 1e-15;
constexpr int    kMaxJoint = 8;        // U9: past this many creatures, marginals only
constexpr double kMaxComps = 3.0e6;    // Empowered Spell: the most dice compositions enumerated

using IntPmf = std::map<int, double>;

// One die's faces as rollDamageDice rolls it: uniform, a 1 counting as a 2 under Elemental Adept.
std::vector<double> dieFaces(int size, bool adept)
{
    std::vector<double> q(static_cast<std::size_t>(std::max(1, size)) + 1, 0.0);
    for (int f = 1; f <= size; ++f) q[static_cast<std::size_t>(adept && f == 1 ? 2 : f)] += 1.0 / size;
    return q;
}

IntPmf sumDice(int count, int size, bool adept)
{
    IntPmf acc{{0, 1.0}};
    if (count <= 0 || size <= 0) return acc;
    const std::vector<double> q = dieFaces(size, adept);
    for (int i = 0; i < count; ++i) {
        IntPmf nx;
        for (const auto& [v, p] : acc)
            for (int f = 1; f <= size; ++f)
                if (q[static_cast<std::size_t>(f)] > 0.0) nx[v + f] += p * q[static_cast<std::size_t>(f)];
        acc = std::move(nx);
    }
    return acc;
}

double binom(int n, int k)
{
    double r = 1.0;
    for (int i = 1; i <= k; ++i) r = r * (n - k + i) / i;
    return r;
}

// One group's dice under Empowered Spell (rollDamageDice): the dice below the die's average are
// rerolled, lowest first, up to `budget` of them, and the new rolls kept. By the number rerolled:
// the sum's PMF. With no budget, the plain sum.
std::map<int, IntPmf> empoweredGroup(int n, int size, bool adept, int budget, bool& too_big)
{
    std::map<int, IntPmf> out;
    if (budget <= 0 || n <= 0 || size <= 0) { out[0] = sumDice(n, size, adept); return out; }
    if (binom(n + size - 1, size - 1) > kMaxComps) { too_big = true; out[0] = sumDice(n, size, adept); return out; }
    const std::vector<double> q = dieFaces(size, adept);
    const double avg = (size + 1) / 2.0;
    std::vector<IntPmf> fresh(static_cast<std::size_t>(budget) + 1);
    for (int r = 0; r <= budget; ++r) fresh[static_cast<std::size_t>(r)] = sumDice(r, size, adept);
    std::vector<double> lf(static_cast<std::size_t>(n) + 1, 0.0);   // log factorials
    for (int i = 1; i <= n; ++i) lf[static_cast<std::size_t>(i)] = lf[static_cast<std::size_t>(i) - 1] + std::log(i);
    std::vector<int> c(static_cast<std::size_t>(size) + 1, 0);
    // Every composition c[1..size] of n dice, its multinomial probability.
    const auto visit = [&]() {
        double lp = lf[static_cast<std::size_t>(n)];
        for (int f = 1; f <= size; ++f) {
            const int k = c[static_cast<std::size_t>(f)];
            if (k == 0) continue;
            if (q[static_cast<std::size_t>(f)] <= 0.0) return;
            lp += k * std::log(q[static_cast<std::size_t>(f)]) - lf[static_cast<std::size_t>(k)];
        }
        const double p = std::exp(lp);
        int total = 0, below = 0;
        for (int f = 1; f <= size; ++f) {
            total += f * c[static_cast<std::size_t>(f)];
            if (f < avg) below += c[static_cast<std::size_t>(f)];
        }
        const int r = std::min(budget, below);
        int removed = 0, left = r;
        for (int f = 1; f <= size && left > 0; ++f) {
            const int take = std::min(left, c[static_cast<std::size_t>(f)]);
            removed += take * f;
            left -= take;
        }
        IntPmf& dst = out[r];
        for (const auto& [v, pf] : fresh[static_cast<std::size_t>(r)]) dst[total - removed + v] += p * pf;
    };
    // Recursive fill of c[f..size] with `rem` dice.
    const auto rec = [&](auto&& self, int f, int rem) -> void {
        if (f == size) { c[static_cast<std::size_t>(f)] = rem; visit(); return; }
        for (int k = 0; k <= rem; ++k) {
            c[static_cast<std::size_t>(f)] = k;
            self(self, f + 1, rem - k);
        }
    };
    rec(rec, 1, n);
    return out;
}

// One outcome of a cast's damage roll: each group's base (dice + the roll's flat pieces, before the
// target's multiplier), and its probability.
struct RollAtom {
    double           p = 1.0;
    std::vector<int> base;
};

// The groups rolled in order with an Empowered budget shared across them (one cast's, or one
// target's, damage roll).
std::vector<RollAtom> rollAtoms(const std::vector<SpellDamageGroup>& gs, int budget, bool& too_big)
{
    std::map<std::pair<std::vector<int>, int>, double> st{{{{}, budget}, 1.0}};
    for (const SpellDamageGroup& g : gs) {
        const int flat = g.bonus + (g.magic && g.affinity ? g.affinity_bonus : 0) +
                         (g.magic && g.evocation ? g.evocation_bonus : 0);
        std::map<std::pair<std::vector<int>, int>, double> nx;
        std::map<int, std::map<int, IntPmf>> memo;
        for (const auto& [k, p] : st) {
            auto it = memo.find(k.second);
            if (it == memo.end())
                it = memo.emplace(k.second, empoweredGroup(g.num_dice, g.die_size, g.magic && g.adept, k.second,
                                                           too_big)).first;
            for (const auto& [used, pmf] : it->second)
                for (const auto& [v, pv] : pmf) {
                    std::vector<int> b = k.first;
                    b.push_back(v + flat);
                    nx[{std::move(b), k.second - used}] += p * pv;
                }
        }
        st = std::move(nx);
    }
    std::map<std::vector<int>, double> m;
    for (const auto& [k, p] : st) m[k.first] += p;
    std::vector<RollAtom> out;
    out.reserve(m.size());
    for (const auto& [b, p] : m) out.push_back(RollAtom{p, b});
    return out;
}

int diceCount(const std::vector<SpellDamageGroup>& gs)
{
    int k = 0;
    for (const SpellDamageGroup& g : gs) k += std::max(0, g.num_dice);
    return k;
}

// executeSpellBody's damage to one target from the bases: each group scaled by the target's
// multiplier (and halved on a made save), then Evasion / Interpose Shield, a save cantrip's zero.
int saveDamage(const SpellDamageSpec& ds, const std::vector<int>& base, bool saved)
{
    if (!ds.harm) return 0;
    int v = 0;
    for (std::size_t g = 0; g < ds.groups.size() && g < base.size(); ++g) {
        int d = static_cast<int>(static_cast<float>(base[g]) * ds.groups[g].mult);
        if (saved && ds.halve_on_save) d /= 2;
        v += d;
    }
    if (ds.dex_save) {
        if (ds.evasion)                          v = saved ? 0 : v / 2;
        else if (saved && ds.interpose && v > 0) v = 0;
    }
    if (saved && ds.zero_on_save) v = 0;
    return std::max(0, v);
}

int attackDamage(const SpellDamageSpec& ds, const std::vector<int>& base)
{
    if (!ds.harm) return 0;
    int v = ds.flat_unscaled;
    for (std::size_t g = 0; g < ds.groups.size() && g < base.size(); ++g)
        v += static_cast<int>(static_cast<float>(base[g]) * ds.groups[g].mult);
    if (ds.halve_total) v /= 2;
    return std::max(0, v);
}

// One damage instance's chunk: a damage value with the number of dice behind it.
struct Chunk {
    double p = 0.0;
    int    dmg = 0;
    int    dice = 0;
};

// A creature's damage this turn, split by whether its concentration still holds.
struct DDist {
    std::vector<double> held{1.0};
    std::vector<double> broken{0.0};
    void resize(std::size_t n) { if (n > held.size()) { held.resize(n, 0.0); broken.resize(n, 0.0); } }
    [[nodiscard]] double mass() const {
        double m = 0.0;
        for (std::size_t i = 0; i < held.size(); ++i) m += held[i] + broken[i];
        return m;
    }
    void scale(double k) { for (double& v : held) v *= k; for (double& v : broken) v *= k; }
    void add(const DDist& o, double k = 1.0) {
        resize(o.held.size());
        for (std::size_t i = 0; i < o.held.size(); ++i) { held[i] += k * o.held[i]; broken[i] += k * o.broken[i]; }
    }
    static DDist zero() { DDist d; d.held[0] = 0.0; return d; }
    void breakAll() { for (std::size_t i = 0; i < held.size(); ++i) { broken[i] += held[i]; held[i] = 0.0; } }
};

std::string lowerName(std::string s)
{
    for (char& ch : s) ch = ch == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool incapacitates(const std::string& cond)
{
    for (const char* c : {"Paralyzed", "Stunned", "Incapacitated", "Banished", "Petrified", "Unconscious",
                          "HasteLethargy"})
        if (cond == c) return true;
    return false;
}

std::string join(const std::vector<std::string>& v)
{
    std::string s;
    for (const auto& x : v) { s += x; s += ';'; }
    return s;
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────────

namespace {

// One creature the cast reaches, and what one roll of the cast does to it.
struct SpellTarget {
    int  idx = -1;
    int  hp = 0, temp = 0;
    bool concentrating = false;
    ConcentrationSpec conc;
    std::vector<std::string> on_fail, on_save, on_hit, always;   // condition labels by outcome
    bool incap_fail = false, incap_save = false, incap_hit = false, incap_always = false;
    // Save spells.
    double          p_fail = 1.0;
    bool            has_save = false;
    SpellDamageSpec ds;          // this target's multipliers (and flags)
    // Attack spells: one entry per beam / ray that lands on it.
    int beams = 0;
    [[nodiscard]] int total() const { return std::max(0, hp) + std::max(0, temp); }
};

// Apply one chunk (a damage value, its dice) to a creature's D: executeSpellBody's knockout, then
// one concentration save per die on the damage divided by the dice, stopping at the first failure.
void applyChunk(const DDist& d, const SpellTarget& t, int dmg, int dice, double weight, DDist& out)
{
    out.resize(d.held.size() + static_cast<std::size_t>(std::max(0, dmg)) + 1);
    double hold = 1.0;
    if (dmg > 0 && dice > 0 && t.conc.applies) {
        const int per = std::max(1, dmg / dice);
        hold = std::pow(1.0 - forecast::pConcentrationFails(t.conc, per), dice);
    }
    for (std::size_t D = 0; D < d.held.size(); ++D) {
        const double h = d.held[D] * weight, b = d.broken[D] * weight;
        if (h == 0.0 && b == 0.0) continue;
        const std::size_t D2 = D + static_cast<std::size_t>(std::max(0, dmg));
        if (static_cast<int>(D2) >= t.total() && t.concentrating) { out.broken[D2] += h + b; continue; }
        out.held[D2]   += h * hold;
        out.broken[D2] += b + h * (1.0 - hold);
    }
}

}  // namespace

TurnForecast CombatEngine::forecastSpellTurn(const BattleMap& bm, int a, NpcAutomationStrategy strategy, bool aoe,
                                             TurnForecast f, int forced_target) const
{
    std::set<std::string> unmodelled;
    NpcStrategyPolicy fallback;
    fallback.forced_target = forced_target;
    const CasterIntent intent = strategy == NpcAutomationStrategy::PreferControl ? CasterIntent::Control
                              : strategy == NpcAutomationStrategy::PreferHeal    ? CasterIntent::Heal
                              : strategy == NpcAutomationStrategy::PreferSupport ? CasterIntent::Support
                                                                                  : CasterIntent::Blast;
    BattleMap board = bm.clone();
    struct Plan { int spell = -1; Cell aim{0, 0}; std::vector<int> targets; int approach = -1; };
    const auto planNow = [&]() {
        Plan p;
        if (aoe) {
            const NpcAoePlan ap = npcPlanAoeCast(board, a);
            p.spell = ap.spell_idx;
            p.aim   = ap.aim;
        } else {
            const NpcCastPlan cp = npcPlanCasterCast(board, a, intent);
            p.spell    = cp.spell_idx;
            p.aim      = cp.aim;
            p.targets  = cp.target_indices;
            p.approach = cp.approach_target;
        }
        return p;
    };
    const auto withEvents = [](TurnForecast w, const std::vector<std::string>& pre) {
        for (TurnBranch& br : w.branches) br.events.insert(br.events.begin(), pre.begin(), pre.end());
        return w;
    };

    std::vector<std::string> pre;   // the caster's events before the cast
    Plan plan = planNow();
    if (plan.spell < 0) {
        // runAoeTurn / runCasterTurn: no spell worth casting from here.
        const bool holds = aoe ? npcHasCastableAoeSpell(board, a) : plan.approach >= 0;
        if (!holds) return forecastWeaponTurn(bm, a, fallback, std::move(f));
        const int toward = aoe ? npcSelectTarget(board, a) : plan.approach;
        Cell dest{};
        if (npcFindApproachCell(board, a, toward, dest) && dest != board.placedAgents()[static_cast<std::size_t>(a)].origin) {
            (void)board.moveAgent(a, dest, npcMovementType(board, a));
            pre.push_back("move:" + std::to_string(dest.col) + "," + std::to_string(dest.row));
        }
        plan = planNow();
        if (plan.spell < 0) {
            if (!aoe)   // runCasterTurn: the Action fights instead, the movement spent kept
                return withEvents(forecastWeaponTurn(board, a, fallback, std::move(f)), pre);
            f.valid = true;
            f.kind  = "spell_no_cast";   // PreferAOE never melees while it holds an area spell
            f.branches.push_back(TurnBranch{1.0, pre, {}});
            return f;
        }
    }

    // ── The cast (beginCast → npcPickMetamagic → executeSpellBody) ──
    const auto& spells = board.getAgentSpells(a);
    SpellAction act;
    act.caster_idx     = a;
    act.spell_idx      = plan.spell;
    act.slot_level     = npcMacroCastSlot(board, a, plan.spell);
    act.aoe_col        = plan.aim.col;
    act.aoe_row        = plan.aim.row;
    act.target_indices = aoe ? std::vector<int>{} : plan.targets;
    act.force_dome     = spells[static_cast<std::size_t>(plan.spell)].creates_force_wall;
    npcPickMetamagic(board, act);
    Spell sp = resolvedCastSpell(board, a, plan.spell, act.slot_level);
    const Agent::Stats cs = board.getAgentStats(a);
    if (sp.resource_name == kBreathWeaponPool)
        if (const int t = draconicDamageType(cs.species_option); t >= 0)
            for (auto& r : sp.magic_damage_rolls) r.type = static_cast<MagicDamage_t>(t);
    const int cha_mod = abilityMod(cs.cha);
    std::vector<int> careful_set;
    if (act.metamagic == MetamagicCareful)
        for (int t : act.careful_targets) {
            if (static_cast<int>(careful_set.size()) >= std::max(1, cha_mod)) break;
            careful_set.push_back(t);
        }
    const bool empowered = act.metamagic == MetamagicEmpowered;
    const int  budget    = empowered ? std::max(1, cha_mod) : 0;
    const std::vector<int> targets = castFinalTargets(board, act, sp, castBaseTargets(board, act, sp), false,
                                                      careful_set, act.metamagic == MetamagicCareful);

    f.valid = true;
    f.kind  = "spell";
    pre.push_back("cast:" + sp.name);
    std::vector<std::pair<std::string, double>> resources{{"cast:" + sp.name, 1.0}};
    if (sp.level > 0 && act.slot_level > 0 && !cs.is_npc && sp.item_source == Spell::NoItem)
        resources.emplace_back("slot L" + std::to_string(act.slot_level), 1.0);
    if (sp.item_source == Spell::NoItem && cs.is_npc && sp.uses_max > 0)
        resources.emplace_back("uses:" + sp.name, 1.0);
    if (sp.recharge_min > 0) resources.emplace_back("recharge:" + sp.name, 1.0);
    if (act.metamagic != MetamagicNone) {
        static const char* kMm[] = {"none", "careful", "distant", "empowered", "extended", "heightened",
                                    "quickened", "seeking", "subtle", "transmuted", "twinned"};
        const int mi = static_cast<int>(act.metamagic);
        pre.push_back(std::string("metamagic:") + ((mi >= 0 && mi <= 10) ? kMm[mi] : "?"));
        resources.emplace_back("Sorcery Points", 1.0);
    }

    // ── What the forecast leaves out of this cast (T8, U10) ──
    if (sp.requires_concentration) unmodelled.insert("concentration taken by the caster");
    if (sp.duration >= 2 || !sp.conditions.empty()) unmodelled.insert("the spell's later turns (repeat saves, durations)");
    if (sp.type == Spell::Heal) unmodelled.insert("healing amounts");
    if (sp.creates_force_wall) unmodelled.insert("Wall of Force");
    if (sp.name == "Booming Blade" || sp.name == "Green-Flame Blade" || sp.name == "True Strike")
        unmodelled.insert("a weapon cantrip's attack");
    if (sp.name == "Chromatic Orb") unmodelled.insert("Chromatic Orb's leap");
    if (sp.name == "Eldritch Blast" && cs.hasClass(CharacterClass::Warlock) && cs.hasInvocation(1))
        unmodelled.insert("Repelling Blast");
    if (cs.hasClass(CharacterClass::Warlock) && cs.warlock_subclass == CelestialPath &&
        cs.classLevel(CharacterClass::Warlock) >= 6)
        unmodelled.insert("Radiant Soul");
    if (cs.hasClass(CharacterClass::Cleric) && cs.classLevel(CharacterClass::Cleric) >= 7 &&
        cs.blessed_strike == BlessedStrikePotentSpellcasting && sp.level == 0)
        unmodelled.insert("Potent Spellcasting");
    if (cs.hasClass(CharacterClass::Cleric) && cs.cleric_subclass == GraveDomain)
        unmodelled.insert("Pull of Death / Path to the Grave");
    if (cs.lacksClass(Wizard) == false && cs.wizard_subclass == DivinierPath && cs.classLevel(CharacterClass::Wizard) >= 3)
        unmodelled.insert("an armed Portent");
    if (!sp.conditions.empty() && sp.attack_type != Spell::Save)
        for (const auto& c : sp.conditions)
            if (c.requires_save) { unmodelled.insert("a condition's own save after a non-save spell"); break; }
    for (const auto& c : sp.conditions)
        if (c.condition_name == "Push" && c.push_ft > 0) { unmodelled.insert("the spell's push"); break; }
    for (const auto& c : sp.conditions)
        if (c.curse_kind > 0) { unmodelled.insert("a curse's choice"); break; }
    if (sp.name == "Enlarge/Reduce" || sp.name == "Antipathy/Sympathy") unmodelled.insert("the spell's cast-time choice");
    {
        NpcSpareBonusChoice ch = npcDecideSpareBonusAction(board, a, -1);
        if (ch.kind != NpcSpareBonusKind::None) unmodelled.insert("the spare Bonus Action after a spell");
    }

    // ── The targets, past executeSpellBody's gates (sealed apart, the Globe, INT, hearing, Shield) ──
    const bool shared = sp.geometry != Spell::Single && sp.geometry != Spell::Multiple && sp.type == Spell::Harm &&
                        (sp.attack_type == Spell::Save || sp.attack_type == Spell::Automatic);
    bool aff = freshAffinityAvailable(cs), evo = freshEvocationAvailable(cs, sp);
    const int cast_level = std::max(act.slot_level, sp.level);
    std::vector<SpellTarget> tg;
    std::map<int, std::size_t> at;   // creature → its SpellTarget
    std::vector<int> order;          // the cast's targets in order (repeats for darts / beams)
    const int n = static_cast<int>(board.placedAgents().size());
    std::vector<std::string> helped;   // Help / Heal events (no damage)
    for (int t : targets) {
        if (t < 0 || t >= n) continue;
        if (sealedApart(board, a, t)) continue;
        if (rules::globeShields(board, a, t, cast_level)) continue;
        if (sp.min_target_int > 0 && board.getAgentStats(t).intel < sp.min_target_int) continue;
        if (sp.requires_hearing && board.getAgentConditions(t).deafened) continue;
        const Agent::Stats ts = board.getAgentStats(t);
        if (sp.name == "Magic Missile" && (ts.shield_active || ts.wild_magic_shield_turns > 0)) continue;
        if (ts.hp_cur <= 0) { unmodelled.insert("damage to a creature already down"); continue; }
        if (sp.type == Spell::Heal) { helped.push_back("heal:" + std::to_string(t)); continue; }
        order.push_back(t);
        if (at.count(t)) { ++tg[at[t]].beams; continue; }
        SpellTarget s;
        s.idx = t;
        s.hp = ts.hp_cur; s.temp = ts.temp_hp;
        s.concentrating = board.getAgentConditions(t).concentrating;
        s.conc = buildConcentrationSpec(board, t, a);
        s.beams = 1;
        if (sp.attack_type == Spell::Save && sp.type != Spell::Help) {
            s.has_save = true;
            s.p_fail = forecast::pFixedSaveFails(FixedSaveSpec{true, buildSpellSaveSpec(board, act, t, MetamagicNone), false});
        }
        // The spell's conditions (executeSpellBody after the damage): on the save, the hit, or always.
        for (const auto& c : sp.conditions) {
            if (ts.immuneToCondition(c.condition_name)) continue;
            if (c.condition_name == "Pained" && charmImmune(board, t)) continue;
            if (c.condition_name == "Push") continue;
            if (sp.condition_hp_threshold > 0 && ts.hp_cur > sp.condition_hp_threshold) continue;
            const std::string lab = lowerName(c.condition_name) + ":" + std::to_string(t);
            const bool inc = incapacitates(c.condition_name);
            if (sp.type == Spell::Help) { s.always.push_back(lab); s.incap_always |= inc; continue; }
            if (c.requires_save) {
                if (sp.attack_type != Spell::Save) continue;   // its own save: unmodelled above
                if (c.applies_on_save_success) { s.on_save.push_back(lab); s.incap_save |= inc; }
                else                           { s.on_fail.push_back(lab); s.incap_fail |= inc; }
            } else if (sp.attack_type == Spell::AttackRoll) {
                s.on_hit.push_back(lab); s.incap_hit |= inc;
            } else {
                s.always.push_back(lab); s.incap_always |= inc;
            }
        }
        at[t] = tg.size();
        tg.push_back(std::move(s));
    }
    for (SpellTarget& s : tg) {
        const Agent::Stats ts = board.getAgentStats(s.idx);
        s.ds = buildSpellDamageSpec(board, sp, cs, &ts, s.idx, SpellDamageMode::Save, false, false, false);
    }

    // Per creature, its outcomes: (p, labels, D). `atoms[i]` for tg[i].
    struct Atom { double p; std::vector<std::string> labels; DDist d; };
    const auto splitDrop = [](const SpellTarget& s, const DDist& d, std::vector<std::string> labels,
                              std::vector<Atom>& out) {
        DDist alive = DDist::zero(), down = DDist::zero();
        alive.resize(d.held.size()); down.resize(d.held.size());
        for (std::size_t D = 0; D < d.held.size(); ++D) {
            DDist& to = static_cast<int>(D) >= s.total() ? down : alive;
            to.held[D] = d.held[D]; to.broken[D] = d.broken[D];
        }
        const double ma = alive.mass(), md = down.mass();
        if (ma > kEps) { alive.scale(1.0 / ma); out.push_back(Atom{ma, labels, std::move(alive)}); }
        if (md > kEps) {
            labels.push_back("drop:" + std::to_string(s.idx));
            down.scale(1.0 / md);
            out.push_back(Atom{md, std::move(labels), std::move(down)});
        }
    };
    const auto conditionLabels = [](const SpellTarget& s, int outcome, std::vector<std::string>& labels,
                                    DDist& d) {
        // outcome: 0 fail, 1 save, 2 hit, 3 miss, 4 automatic
        // A later beam that lands the condition again adds no new event.
        const auto add = [&](const std::vector<std::string>& v, bool inc) {
            for (const std::string& l : v)
                if (std::find(labels.begin(), labels.end(), l) == labels.end()) labels.push_back(l);
            if (inc && s.concentrating && !v.empty()) d.breakAll();
        };
        if (outcome == 0) add(s.on_fail, s.incap_fail);
        if (outcome == 1) add(s.on_save, s.incap_save);
        if (outcome == 2) add(s.on_hit, s.incap_hit);
        add(s.always, s.incap_always);
    };

    bool too_big = false;
    std::vector<double> rProb;
    std::vector<std::vector<std::vector<Atom>>> perR;   // perR[r][i]: creature i's atoms given R

    // Instakill (Power Word Kill, Wail of the Banshee): a creature at or below the threshold drops.
    const auto instakill = [&](const SpellTarget& s) {
        return sp.type == Spell::Harm && sp.instant_kill_threshold > 0 && s.hp > 0 && s.hp <= sp.instant_kill_threshold;
    };
    const auto killed = [](const SpellTarget& s) {   // all its HP, as executeSpellBody deals it
        DDist d = DDist::zero();
        d.resize(static_cast<std::size_t>(s.total()) + 1);
        (s.concentrating ? d.broken : d.held)[static_cast<std::size_t>(s.total())] = 1.0;
        return d;
    };

    if (shared) {
        // U9: the area's one roll, no target's multiplier; then each creature's save.
        const SpellDamageSpec base = buildSpellDamageSpec(board, sp, cs, nullptr, -1, SpellDamageMode::Save, false,
                                                          aff, evo);
        const int dice = diceCount(base.groups);
        for (const RollAtom& r : rollAtoms(base.groups, budget, too_big)) {
            std::vector<std::vector<Atom>> per;
            for (const SpellTarget& s : tg) {
                std::vector<Atom> out;
                if (instakill(s)) {
                    splitDrop(s, killed(s), {}, out);
                    per.push_back(std::move(out));
                    continue;
                }
                const bool save = sp.attack_type == Spell::Save;
                for (int o = 0; o < (save ? 2 : 1); ++o) {
                    const bool saved = save && o == 1;
                    const double po = save ? (saved ? 1.0 - s.p_fail : s.p_fail) : 1.0;
                    if (po <= kEps) continue;
                    DDist d0, d = DDist::zero();
                    const int dmg = saveDamage(s.ds, r.base, saved);
                    applyChunk(d0, s, dmg, dmg > 0 ? dice : 0, 1.0, d);
                    std::vector<std::string> labels;
                    if (save) labels.push_back((saved ? "save:" : "fail:") + std::to_string(s.idx));
                    conditionLabels(s, save ? (saved ? 1 : 0) : 4, labels, d);
                    std::vector<Atom> tmp;
                    splitDrop(s, d, labels, tmp);
                    for (Atom& x : tmp) { x.p *= po; out.push_back(std::move(x)); }
                }
                per.push_back(std::move(out));
            }
            perR.push_back(std::move(per));
            rProb.push_back(r.p);
        }
    } else {
        // Each target's own rolls, independent: a save spell's one roll, or a beam / dart each.
        std::vector<std::vector<Atom>> per(tg.size());
        // Atoms grow beam by beam, in the cast's order (Affinity / Evocation go to the first roll).
        std::vector<std::vector<Atom>> cur(tg.size());
        for (std::size_t i = 0; i < tg.size(); ++i) cur[i].push_back(Atom{1.0, {}, DDist{}});
        bool first_roll = true;
        std::map<int, int> beam_no;
        for (int t : order) {
            SpellTarget& s = tg[at[t]];
            std::vector<Atom>& atoms = cur[at[t]];
            const int bn = beam_no[t]++;
            if (instakill(s)) {
                if (bn > 0) continue;
                for (Atom& x : atoms) x.d = killed(s);
                continue;
            }
            const Agent::Stats ts = board.getAgentStats(t);
            std::vector<Atom> next;
            // The outcomes of this roll: (p, outcome code, damage chunks).
            struct Out { double p; int code; std::vector<Chunk> chunks; };
            std::vector<Out> outs;
            if (sp.type == Spell::Help) {
                outs.push_back(Out{1.0, 4, {}});
            } else if (sp.attack_type == Spell::AttackRoll) {
                const AttackForecast af = forecastSpellAttack(board, a, t, plan.spell, act.slot_level);
                if (!af.valid) continue;
                bool burst = false;
                for (const auto& g : buildSpellDamageSpec(board, sp, cs, &ts, t, SpellDamageMode::AttackHit, false,
                                                          false, false).groups)
                    burst = burst || g.burst;
                const auto chunksOf = [&](bool crit) {
                    std::vector<Chunk> ch;
                    const SpellDamageSpec ds = buildSpellDamageSpec(board, sp, cs, &ts, t, SpellDamageMode::AttackHit,
                                                                    crit, first_roll && aff, first_roll && evo);
                    const int dice = diceCount(ds.groups);
                    if (!burst || budget > 0) {
                        for (const RollAtom& r : rollAtoms(ds.groups, budget, too_big))
                            ch.push_back(Chunk{r.p, attackDamage(ds, r.base), dice});
                    } else {
                        const DamagePmf& pm = crit ? af.crit_pmf : af.hit_pmf;
                        for (std::size_t v = 0; v < pm.size(); ++v)
                            if (pm[v] > 0.0) ch.push_back(Chunk{pm[v], static_cast<int>(v), dice});
                        unmodelled.insert("Sorcerous Burst's extra dice in the concentration saves");
                    }
                    return ch;
                };
                const double pc = af.p_crit, pn = std::max(0.0, af.p_hit - af.p_crit), pm = 1.0 - af.p_hit;
                if (pc > kEps) outs.push_back(Out{pc, 2, chunksOf(true)});
                if (pn > kEps) outs.push_back(Out{pn, 2, chunksOf(false)});
                if (pm > kEps) {
                    std::vector<Chunk> ch;
                    if (potentCantrip(cs, sp) && sp.type == Spell::Harm) {
                        const SpellDamageSpec ds = buildSpellDamageSpec(board, sp, cs, &ts, t, SpellDamageMode::AttackMiss,
                                                                        false, false, first_roll && evo);
                        for (std::size_t v = 0; v < af.miss_pmf.size(); ++v)
                            if (af.miss_pmf[v] > 0.0) ch.push_back(Chunk{af.miss_pmf[v], static_cast<int>(v), diceCount(ds.groups)});
                    }
                    outs.push_back(Out{pm, 3, ch});
                }
                if (first_roll && (aff || evo) && order.size() > 1) unmodelled.insert("Elemental Affinity / Empowered Evocation on a later beam");
                if (af.p_hit > kEps) first_roll = false;   // the first hit takes them (approximately: the first beam)
            } else {
                // Save, or Automatic: the damage spec's dice, this target's multipliers.
                const SpellDamageSpec ds = buildSpellDamageSpec(board, sp, cs, &ts, t, SpellDamageMode::Save, false,
                                                                sp.attack_type == Spell::Save && first_roll && aff,
                                                                first_roll && evo);
                const int dice = diceCount(ds.groups);
                const std::vector<RollAtom> rolls = ds.harm ? rollAtoms(ds.groups, budget, too_big)
                                                            : std::vector<RollAtom>{RollAtom{1.0, {}}};
                first_roll = false;
                const bool save = sp.attack_type == Spell::Save;
                for (int o = 0; o < (save ? 2 : 1); ++o) {
                    const bool saved = save && o == 1;
                    const double po = save ? (saved ? 1.0 - s.p_fail : s.p_fail) : 1.0;
                    if (po <= kEps) continue;
                    std::vector<Chunk> ch;
                    for (const RollAtom& r : rolls) {
                        const int dmg = ds.harm ? saveDamage(ds, r.base, saved) : 0;
                        ch.push_back(Chunk{r.p, dmg, ds.harm && !ds.groups.empty() ? dice : 0});
                    }
                    outs.push_back(Out{po, save ? (saved ? 1 : 0) : 4, std::move(ch)});
                }
            }
            for (const Atom& x : atoms) {
                for (const Out& o : outs) {
                    DDist d = DDist::zero();
                    if (o.chunks.empty()) d = x.d;
                    for (const Chunk& c : o.chunks) applyChunk(x.d, s, c.dmg, c.dmg > 0 ? c.dice : 0, c.p, d);
                    std::vector<std::string> labels = x.labels;
                    if (o.code == 0 || o.code == 1) labels.push_back((o.code == 1 ? "save:" : "fail:") + std::to_string(t));
                    conditionLabels(s, o.code, labels, d);
                    next.push_back(Atom{x.p * o.p, std::move(labels), std::move(d)});
                }
            }
            // Merge atoms with the same labels.
            std::map<std::string, std::size_t> idx;
            std::vector<Atom> merged;
            for (Atom& x : next) {
                const std::string k = join(x.labels);
                auto it = idx.find(k);
                if (it == idx.end()) { idx.emplace(k, merged.size()); merged.push_back(std::move(x)); continue; }
                Atom& m = merged[it->second];
                const double tot = m.p + x.p;
                DDist d = DDist::zero();
                d.add(m.d, m.p / std::max(tot, kEps));
                d.add(x.d, x.p / std::max(tot, kEps));
                m.d = std::move(d);
                m.p = tot;
            }
            // Normalize each atom's D to its own mass (the chunk weights summed to 1 within an outcome).
            atoms = std::move(merged);
        }
        // Each atom split by the drop (splitDrop's probabilities are within the atom).
        for (std::size_t i = 0; i < tg.size(); ++i) {
            std::vector<Atom> w;
            for (const Atom& x : cur[i]) {
                std::vector<Atom> tmp;
                splitDrop(tg[i], x.d, x.labels, tmp);
                for (Atom& y : tmp) { y.p *= x.p; w.push_back(std::move(y)); }
            }
            per[i] = std::move(w);
        }
        perR.push_back(std::move(per));
        rProb.push_back(1.0);
    }
    if (too_big) unmodelled.insert("Empowered Spell's rerolls (too many dice)");

    // ── The branches: the product of every creature's atoms, per roll ──
    struct Leaf { double p = 0.0; std::vector<std::string> events; std::map<int, DDist> d; };
    std::map<std::string, Leaf> leaves;
    std::vector<DDist> marg(tg.size(), DDist::zero());
    double comb = 1.0;
    for (const auto& per : perR) {
        double c = 1.0;
        for (const auto& v : per) c *= static_cast<double>(std::max<std::size_t>(1, v.size()));
        comb = std::max(comb, c);
    }
    const bool joint = static_cast<int>(tg.size()) <= kMaxJoint && comb <= 4096.0;
    if (!joint) unmodelled.insert("the joint outcome past " + std::to_string(kMaxJoint) + " creatures (marginals only)");
    for (std::size_t r = 0; r < perR.size(); ++r) {
        const auto& per = perR[r];
        for (std::size_t i = 0; i < per.size(); ++i)
            for (const Atom& x : per[i]) marg[i].add(x.d, rProb[r] * x.p);
        if (!joint) continue;
        std::vector<std::size_t> pick(per.size(), 0);
        while (true) {
            double p = rProb[r];
            std::vector<std::string> ev = pre;
            for (std::size_t i = 0; i < per.size(); ++i) {
                if (per[i].empty()) continue;
                const Atom& x = per[i][pick[i]];
                p *= x.p;
                ev.insert(ev.end(), x.labels.begin(), x.labels.end());
            }
            ev.insert(ev.end(), helped.begin(), helped.end());
            if (p > kEps) {
                Leaf& l = leaves[join(ev)];
                if (l.events.empty()) l.events = ev;
                l.p += p;
                for (std::size_t i = 0; i < per.size(); ++i) {
                    if (per[i].empty()) continue;
                    auto it = l.d.find(tg[i].idx);
                    if (it == l.d.end()) it = l.d.emplace(tg[i].idx, DDist::zero()).first;
                    it->second.add(per[i][pick[i]].d, p);
                }
            }
            std::size_t k = 0;
            for (; k < per.size(); ++k) {
                if (per[k].empty()) continue;
                if (++pick[k] < per[k].size()) break;
                pick[k] = 0;
            }
            if (k == per.size()) break;
        }
    }

    // ── Outputs (T7) ──
    const auto hpOf = [&](const SpellTarget& s, const DDist& d) {
        DamagePmf hp(static_cast<std::size_t>(std::max(0, s.hp)) + 1, 0.0);
        const double m = std::max(d.mass(), kEps);
        for (std::size_t D = 0; D < d.held.size(); ++D) {
            const int dmg = static_cast<int>(D);
            const int after = std::max(0, s.hp - std::max(0, dmg - s.temp));
            hp[static_cast<std::size_t>(after)] += (d.held[D] + d.broken[D]) / m;
        }
        return hp;
    };
    std::map<int, std::map<std::string, double>> cond;
    if (joint) {
        for (auto& [k, l] : leaves) {
            TurnBranch br;
            br.p = l.p;
            br.events = l.events;
            for (const SpellTarget& s : tg)
                if (auto it = l.d.find(s.idx); it != l.d.end()) br.hp.emplace_back(s.idx, hpOf(s, it->second));
            std::set<std::string> seen;
            for (const std::string& e : l.events) {
                const std::size_t colon = e.find(':');
                if (colon == std::string::npos) continue;
                const std::string head = e.substr(0, colon);
                if (head == "cast" || head == "move" || head == "metamagic" || head == "drop" || head == "save" ||
                    head == "fail" || head == "heal")
                    continue;
                if (seen.insert(e).second) cond[std::stoi(e.substr(colon + 1))][head] += l.p;
            }
            f.branches.push_back(std::move(br));
        }
        std::sort(f.branches.begin(), f.branches.end(), [](const TurnBranch& x, const TurnBranch& y) { return x.p > y.p; });
    } else {
        TurnBranch br;
        br.p = 1.0;
        br.events = pre;
        br.events.insert(br.events.end(), helped.begin(), helped.end());
        for (std::size_t i = 0; i < tg.size(); ++i) br.hp.emplace_back(tg[i].idx, hpOf(tg[i], marg[i]));
        f.branches.push_back(std::move(br));
        // Each creature's conditions, from its own atoms (independent of the rest).
        for (std::size_t r = 0; r < perR.size(); ++r)
            for (std::size_t i = 0; i < perR[r].size(); ++i)
                for (const Atom& x : perR[r][i]) {
                    std::set<std::string> seen;
                    for (const std::string& e : x.labels) {
                        const std::size_t colon = e.find(':');
                        const std::string head = e.substr(0, colon);
                        if (head == "drop" || head == "save" || head == "fail") continue;
                        if (seen.insert(e).second) cond[tg[i].idx][head] += rProb[r] * x.p;
                    }
                }
    }
    for (std::size_t i = 0; i < tg.size(); ++i) {
        const SpellTarget& s = tg[i];
        TurnCreatureForecast c;
        c.idx = s.idx;
        const DDist& d = marg[i];
        c.damage.assign(d.held.size(), 0.0);
        c.hp.assign(static_cast<std::size_t>(std::max(0, s.hp)) + 1, 0.0);
        for (std::size_t D = 0; D < d.held.size(); ++D) {
            const double p = d.held[D] + d.broken[D];
            c.damage[D] += p;
            c.hp[static_cast<std::size_t>(std::max(0, s.hp - std::max(0, static_cast<int>(D) - s.temp)))] += p;
            if (s.concentrating) c.p_concentration_break += d.broken[D];
            if (static_cast<int>(D) >= s.total()) c.p_drop += p;
        }
        while (c.damage.size() > 1 && c.damage.back() <= 1e-18) c.damage.pop_back();
        for (const auto& [name, p] : cond[s.idx]) c.conditions.emplace_back(name, p);
        f.creatures.push_back(std::move(c));
    }
    std::sort(f.creatures.begin(), f.creatures.end(),
              [](const TurnCreatureForecast& x, const TurnCreatureForecast& y) { return x.idx < y.idx; });
    f.resources = resources;
    f.unmodelled.assign(unmodelled.begin(), unmodelled.end());
    return f;
}

}  // namespace rpg
