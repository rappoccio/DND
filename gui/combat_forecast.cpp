// ─────────────────────────────────────────────────────────────────────────────
//  Layer 1 forecasts (WIN_PROB_PLAN.md W2b, decisions L2-L5).
//
//  Every number here is read from the same spec the live roller rolls (combat_forecast.hpp, L1):
//  buildToHitSpec / buildDamageSpec / buildAttackAdvSpec / buildOnHitRiderSpec for a weapon attack,
//  buildSpellAttackSpec / buildSpellSaveSpec / buildSpellDamageSpec for a spell, and
//  buildConcentrationSpec for the save a damaged concentrator makes. The dice are folded in as
//  exact distributions, with the rollers' own integer arithmetic (float multiply, truncate), so a
//  forecast matches the roller's long-run frequencies exactly; tests/test_forecast_l1.py checks it.
//
//  Not here (L3, L5): reactions spent now (Shield, Uncanny Dodge, Silvery Barbs, ...) and Legendary
//  Resistance are decisions, branched in W4. Riders that need a choice are Layer 2.
// ─────────────────────────────────────────────────────────────────────────────

#include "combat.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <functional>
#include <map>

namespace rpg {

namespace {

// A distribution over signed integers: p[i] = P(value == lo + i).
struct Dist {
    int                 lo = 0;
    std::vector<double> p{1.0};

    static Dist point(int v) { Dist d; d.lo = v; return d; }
    [[nodiscard]] int hi() const noexcept { return lo + static_cast<int>(p.size()) - 1; }
    [[nodiscard]] double at(int v) const noexcept {
        return (v < lo || v > hi()) ? 0.0 : p[static_cast<std::size_t>(v - lo)];
    }
};

Dist convolve(const Dist& a, const Dist& b)
{
    Dist q;
    q.lo = a.lo + b.lo;
    q.p.assign(a.p.size() + b.p.size() - 1, 0.0);
    for (std::size_t i = 0; i < a.p.size(); ++i) {
        if (a.p[i] == 0.0) continue;
        for (std::size_t j = 0; j < b.p.size(); ++j) q.p[i + j] += a.p[i] * b.p[j];
    }
    return q;
}

// The distribution of f(X).
Dist mapDist(const Dist& a, const std::function<int(int)>& f)
{
    std::map<int, double> m;
    for (std::size_t i = 0; i < a.p.size(); ++i)
        if (a.p[i] != 0.0) m[f(a.lo + static_cast<int>(i))] += a.p[i];
    Dist q;
    if (m.empty()) return q;
    q.lo = m.begin()->first;
    q.p.assign(static_cast<std::size_t>(m.rbegin()->first - q.lo + 1), 0.0);
    for (const auto& [v, pr] : m) q.p[static_cast<std::size_t>(v - q.lo)] += pr;
    return q;
}

Dist shift(Dist a, int k) { a.lo += k; return a; }

// int(v * mult) as the rollers compute it: a float product, truncated.
int scaleInt(int v, float mult) { return static_cast<int>(static_cast<float>(v) * mult); }

// One die's faces: uniform, with a 1 rerolled once (Tavern Brawler), then 1s and 2s as 3 (GWF),
// then a 1 as a 2 (Elemental Adept).
Dist dieFaces(int size, bool reroll_ones = false, bool gwf = false, bool adept = false)
{
    Dist d;
    d.lo = 1;
    d.p.assign(static_cast<std::size_t>(std::max(1, size)), 1.0 / std::max(1, size));
    if (size < 1) { d.lo = 0; return d; }
    if (reroll_ones) {
        const double s = static_cast<double>(size);
        for (int f = 1; f <= size; ++f) d.p[static_cast<std::size_t>(f - 1)] = (f == 1 ? 0.0 : 1.0 / s) + 1.0 / (s * s);
    }
    if (gwf) d = mapDist(d, [](int v) { return v < 3 ? 3 : v; });
    if (adept) d = mapDist(d, [](int v) { return v == 1 ? 2 : v; });
    return d;
}

Dist sumOf(const Dist& one, int count)
{
    Dist acc = Dist::point(0);
    for (int i = 0; i < count; ++i) acc = convolve(acc, one);
    return acc;
}

Dist maxOf(const Dist& a, const Dist& b)
{
    const int lo = std::min(a.lo, b.lo), hi = std::max(a.hi(), b.hi());
    Dist q;
    q.lo = lo;
    q.p.assign(static_cast<std::size_t>(hi - lo + 1), 0.0);
    double fa = 0.0, fb = 0.0, prev = 0.0;
    for (int v = lo; v <= hi; ++v) {
        fa += a.at(v);
        fb += b.at(v);
        const double cur = fa * fb;
        q.p[static_cast<std::size_t>(v - lo)] = cur - prev;
        prev = cur;
    }
    return q;
}

DamagePmf toPmf(const Dist& d)
{
    DamagePmf out(static_cast<std::size_t>(std::max(0, d.hi()) + 1), 0.0);
    for (std::size_t i = 0; i < d.p.size(); ++i) {
        const int v = std::max(0, d.lo + static_cast<int>(i));
        out[static_cast<std::size_t>(v)] += d.p[i];
    }
    return out;
}

// The signed bonus dice of a d20 Test (Bless, Bane, Synaptic Static, Blade Ward).
Dist bonusDiceDist(const std::vector<BonusDie>& dice)
{
    Dist acc = Dist::point(0);
    for (const BonusDie& b : dice) {
        Dist one = dieFaces(b.sides);
        if (b.sign < 0) one = mapDist(one, [](int v) { return -v; });
        acc = convolve(acc, one);
    }
    return acc;
}

// P(hit), P(crit) of an attack roll: kept face k, bonus dice B, flat `mod`. A crit is k >= the
// threshold; a natural 1 always misses. `reroll` (Seeking Spell) re-rolls a miss once with the same
// bonus dice and the faces `faces2`.
std::pair<double, double> hitCrit(const std::vector<double>& faces, const Dist& bonus, int mod,
                                  int crit_threshold, int ac, const std::vector<double>* faces2 = nullptr)
{
    auto one = [&](const std::vector<double>& f, int b) {
        double h = 0.0, c = 0.0;
        for (int k = 1; k <= 20; ++k) {
            const double pk = f[static_cast<std::size_t>(k)];
            if (pk == 0.0) continue;
            const bool crit = k >= crit_threshold;
            if (crit) c += pk;
            if (crit || (k != 1 && k + mod + b >= ac)) h += pk;
        }
        return std::pair{h, c};
    };
    double ph = 0.0, pc = 0.0;
    for (std::size_t i = 0; i < bonus.p.size(); ++i) {
        const double pb = bonus.p[i];
        if (pb == 0.0) continue;
        const int b = bonus.lo + static_cast<int>(i);
        auto [h, c] = one(faces, b);
        if (faces2) {
            auto [h2, c2] = one(*faces2, b);
            c += (1.0 - h) * c2;
            h += (1.0 - h) * h2;
        }
        ph += pb * h;
        pc += pb * c;
    }
    return {ph, pc};
}

// rollDamage's total, before the max(0, ...) clamp is applied by the caller.
Dist weaponDamage(const DamageSpec& s)
{
    Dist rest = Dist::point(0);
    Dist primary = Dist::point(0);
    bool primary_set = false;
    for (const DamageGroup& g : s.groups) {
        const Dist t = sumOf(dieFaces(g.die_size, g.reroll_ones, g.gwf), g.num_dice);
        if (g.primary && !primary_set) { primary = t; primary_set = true; continue; }
        const float m = g.mult;
        rest = convolve(rest, mapDist(t, [m](int v) { return scaleInt(v, m); }));
    }
    // The primary dice and the flat bonus scale together, rounded once.
    const int mod = s.damage_mod;
    const float mm = s.mod_mult;
    Dist total = convolve(rest, mapDist(primary, [mod, mm](int v) { return scaleInt(v + mod, mm); }));
    if (s.size_die != 0) {
        Dist d4 = dieFaces(4);
        if (s.size_die < 0) d4 = mapDist(d4, [](int v) { return -v; });
        total = convolve(total, d4);
    }
    if (s.enfeebled) total = convolve(total, mapDist(dieFaces(8), [](int v) { return -v; }));
    return mapDist(total, [](int v) { return std::max(0, v); });
}

// One rider's dice, as CombatEngine::rollRiderDice rolls them.
Dist riderDist(const RiderDice& rd, bool crit)
{
    Dist t = shift(sumOf(dieFaces(rd.die_size), crit ? rd.crit_dice : rd.num_dice), rd.flat);
    if (rd.floor0) t = mapDist(t, [](int v) { return std::max(0, v); });
    if (rd.scaled) {
        const float m = rd.mult;
        t = mapDist(t, [m](int v) { return scaleInt(v, m); });
    }
    return t;
}

// A weapon hit's whole damage: the weapon roll (the better of two under Savage Attacker), the flat
// riders, Heavy Armor Master, then the dice riders.
Dist weaponHitDamage(const DamageSpec& s, const DamageSpec& savage_alt, const OnHitRiderSpec& r, bool crit)
{
    Dist w = weaponDamage(s);
    if (r.savage) w = maxOf(w, weaponDamage(savage_alt));
    w = shift(w, r.inspiration + r.rage + r.gwm + r.dueling + r.thrown_style);
    bool physical = false;
    for (const DamageGroup& g : s.groups) physical = physical || !g.magic;
    if (r.ham > 0 && physical) {
        const int pb = r.ham;
        w = mapDist(w, [pb](int v) { return v > 0 ? v - std::min(pb, v) : v; });
    }
    for (const RiderDice& rd : r.dice) w = convolve(w, riderDist(rd, crit));
    return w;
}

// Sorcerous Burst on `count` d8s: each 8 adds a d8 (a new 8 another), at most `cap` extra dice.
Dist burstDice(int count, bool adept, int cap)
{
    const Dist die = dieFaces(8, false, false, adept);
    // Joint over (sum, number of 8s) of the base dice.
    std::map<std::pair<int, int>, double> joint{{{0, 0}, 1.0}};
    for (int i = 0; i < count; ++i) {
        std::map<std::pair<int, int>, double> nx;
        for (const auto& [k, pr] : joint)
            for (std::size_t f = 0; f < die.p.size(); ++f) {
                if (die.p[f] == 0.0) continue;
                const int v = die.lo + static_cast<int>(f);
                nx[{k.first + v, k.second + (v == 8 ? 1 : 0)}] += pr * die.p[f];
            }
        joint = std::move(nx);
    }
    // The extra dice: pending 8s and the budget left.
    std::map<std::pair<int, int>, Dist> memo;
    std::function<Dist(int, int)> extra = [&](int pending, int budget) -> Dist {
        if (pending <= 0 || budget <= 0) return Dist::point(0);
        if (auto it = memo.find({pending, budget}); it != memo.end()) return it->second;
        Dist acc;
        acc.p.clear();
        std::map<int, double> m;
        for (std::size_t f = 0; f < die.p.size(); ++f) {
            if (die.p[f] == 0.0) continue;
            const int v = die.lo + static_cast<int>(f);
            const Dist rest = extra(v == 8 ? pending : pending - 1, budget - 1);
            for (std::size_t j = 0; j < rest.p.size(); ++j)
                m[v + rest.lo + static_cast<int>(j)] += die.p[f] * rest.p[j];
        }
        acc.lo = m.begin()->first;
        acc.p.assign(static_cast<std::size_t>(m.rbegin()->first - acc.lo + 1), 0.0);
        for (const auto& [v, pr] : m) acc.p[static_cast<std::size_t>(v - acc.lo)] += pr;
        memo[{pending, budget}] = acc;
        return acc;
    };
    std::map<int, double> out;
    for (const auto& [k, pr] : joint) {
        const Dist e = extra(k.second, cap);
        for (std::size_t j = 0; j < e.p.size(); ++j) out[k.first + e.lo + static_cast<int>(j)] += pr * e.p[j];
    }
    Dist d;
    d.lo = out.begin()->first;
    d.p.assign(static_cast<std::size_t>(out.rbegin()->first - d.lo + 1), 0.0);
    for (const auto& [v, pr] : out) d.p[static_cast<std::size_t>(v - d.lo)] += pr;
    return d;
}

// One spell damage group's scaled damage (executeSpell's per-group arithmetic). `saved_half`:
// a made save halves it after the multiplier.
Dist spellGroup(const SpellDamageGroup& g, int burst_cap, bool saved_half)
{
    Dist t = g.burst ? burstDice(g.num_dice, g.adept, burst_cap)
                     : sumOf(dieFaces(g.die_size, false, false, g.magic && g.adept), g.num_dice);
    int flat = g.bonus;
    if (g.magic && g.affinity) flat += g.affinity_bonus;
    if (g.magic && g.evocation) flat += g.evocation_bonus;
    const float m = g.mult;
    return mapDist(t, [flat, m, saved_half](int v) {
        int d = scaleInt(v + flat, m);
        if (saved_half) d /= 2;
        return d;
    });
}

// A spell attack's damage on a hit (or a Potent Cantrip miss), max(0, ...) applied.
Dist spellAttackDamage(const SpellDamageSpec& ds)
{
    if (!ds.harm) return Dist::point(0);
    Dist total = Dist::point(ds.flat_unscaled);
    for (const SpellDamageGroup& g : ds.groups) total = convolve(total, spellGroup(g, ds.burst_cap, false));
    const bool half = ds.halve_total;
    return mapDist(total, [half](int v) { return std::max(0, half ? v / 2 : v); });
}

// A save spell's damage on a fail (saved = false) or a success.
Dist spellSaveDamage(const SpellDamageSpec& ds, bool saved)
{
    if (!ds.harm) return Dist::point(0);
    Dist total = Dist::point(0);
    for (const SpellDamageGroup& g : ds.groups)
        total = convolve(total, spellGroup(g, ds.burst_cap, saved && ds.halve_on_save));
    return mapDist(total, [&ds, saved](int v) {
        if (ds.dex_save) {
            if (ds.evasion)                            v = saved ? 0 : v / 2;
            else if (saved && ds.interpose && v > 0)   v = 0;
        }
        if (saved && ds.zero_on_save) v = 0;
        return std::max(0, v);
    });
}

// P(hit), P(crit) of a spell attack spec (its held grant folded in).
std::pair<double, double> spellHitCrit(const SpellAttackSpec& spec)
{
    const bool a = spec.d20.advantage || spec.d20.held > 0, d = spec.d20.disadvantage || spec.d20.held < 0;
    const std::vector<double> faces = forecast::d20Faces(spec.d20, a, d);
    return hitCrit(faces, bonusDiceDist(spec.bonus_dice), spec.attack_mod + spec.d20.roll_bonus,
                   spec.crit_threshold, spec.target_ac);
}

// P(the save fails) of a save spec, an automatic failure included.
double saveFailChance(const SpellSaveSpec& spec)
{
    if (spec.auto_fail) return 1.0;
    if (spec.auto_success) return 0.0;
    const bool a = spec.d20.advantage || spec.d20.held > 0, d = spec.d20.disadvantage || spec.d20.held < 0;
    const std::vector<double> faces = forecast::d20Faces(spec.d20, a, d);
    std::vector<BonusDie> dice;
    if (spec.mod.blessed) dice.push_back({+1, 4});
    if (spec.mod.baned)   dice.push_back({-1, 4});
    const Dist b = bonusDiceDist(dice);
    const int flat = spec.mod.flat() + spec.d20.roll_bonus;
    double fail = 0.0;
    for (int k = 1; k <= 20; ++k)
        for (std::size_t i = 0; i < b.p.size(); ++i) {
            const int total = std::max(k + flat + b.lo + static_cast<int>(i), spec.min_total);
            if (total < spec.dc) fail += faces[static_cast<std::size_t>(k)] * b.p[i];
        }
    return fail;
}

SpellAction probeAction(int caster_idx, int target_idx)
{
    SpellAction act;
    act.caster_idx = caster_idx;
    act.spell_idx  = -1;
    act.target_indices = {target_idx};
    return act;
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────────
//  Exported PMF helpers
// ─────────────────────────────────────────────────────────────────────────────

namespace forecast {

// The PMF arithmetic Level 4's estimators used before W2c, kept for the callers that build
// PMFs by hand.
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

DamagePmf pmfRiderDice(const RiderDice& rd, bool crit) { return toPmf(riderDist(rd, crit)); }

double pFixedSaveFails(const FixedSaveSpec& s) { return s.valid ? saveFailChance(s.save) : 0.0; }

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

DamagePmf pmfConvolve(const DamagePmf& a, const DamagePmf& b)
{
    DamagePmf q(a.size() + b.size() - 1, 0.0);
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] == 0.0) continue;
        for (std::size_t j = 0; j < b.size(); ++j) q[i + j] += a[i] * b[j];
    }
    return q;
}

double pDrop(const DamagePmf& p, int hp_cur, int temp_hp) noexcept
{
    const int pool = std::max(0, hp_cur) + std::max(0, temp_hp);
    double s = 0.0;
    for (std::size_t v = 0; v < p.size(); ++v)
        if (static_cast<int>(v) >= pool) s += p[v];
    return s;
}

std::vector<double> d20Faces(const D20Spec& d, bool adv, bool dis)
{
    std::vector<double> out(21, 0.0);
    if (d.armed_portent >= 0) {
        out[static_cast<std::size_t>(std::clamp(d.armed_portent, 1, 20))] = 1.0;
    } else {
        std::vector<double> f(21, 0.0);
        for (int k = 1; k <= 20; ++k) f[static_cast<std::size_t>(k)] = d.luck ? (k == 1 ? 1.0 / 400.0 : 21.0 / 400.0) : 0.05;
        if (adv == dis) {
            out = f;
        } else {
            double F = 0.0;
            for (int k = 1; k <= 20; ++k) {
                const double prevF = F;
                F += f[static_cast<std::size_t>(k)];
                out[static_cast<std::size_t>(k)] = adv ? F * F - prevF * prevF
                                                       : (1.0 - prevF) * (1.0 - prevF) - (1.0 - F) * (1.0 - F);
            }
        }
    }
    if (d.pending_portent >= 0) {
        std::fill(out.begin(), out.end(), 0.0);
        out[static_cast<std::size_t>(std::clamp(d.pending_portent, 1, 20))] = 1.0;
    }
    if (d.trance) {
        double low = 0.0;
        for (int k = 1; k < 10; ++k) { low += out[static_cast<std::size_t>(k)]; out[static_cast<std::size_t>(k)] = 0.0; }
        out[10] += low;
    }
    return out;
}

double pConcentrationFails(const ConcentrationSpec& c, int damage)
{
    if (!c.applies) return 0.0;
    const int dc = std::max(10, damage / 2);
    const std::vector<double> faces = d20Faces(c.d20, c.war_caster, c.mage_slayer);
    double fail = 0.0;
    for (int k = 1; k <= 20; ++k)
        if (k + c.con_mod < dc) fail += faces[static_cast<std::size_t>(k)];
    return fail;
}

double pConcentrationBreaks(const ConcentrationSpec& c, const DamagePmf& p, int hp_cur, int temp_hp)
{
    double s = 0.0;
    for (std::size_t v = 1; v < p.size(); ++v) {
        if (p[v] == 0.0) continue;
        const int d = static_cast<int>(v);
        if (hp_cur >= 0 && d >= std::max(0, hp_cur) + std::max(0, temp_hp)) { s += p[v]; continue; }
        s += p[v] * pConcentrationFails(c, d);
    }
    return s;
}

}  // namespace forecast

// ─────────────────────────────────────────────────────────────────────────────
//  Engine entry points
// ─────────────────────────────────────────────────────────────────────────────

Spell CombatEngine::resolvedCastSpell(const BattleMap& bm, int caster_idx, int spell_idx, int slot_level) const
{
    const auto& spells = bm.getAgentSpells(caster_idx);
    Spell sp = spells[static_cast<std::size_t>(spell_idx)];
    if (sp.item_source != Spell::NoItem) slot_level = sp.level;   // an item casts at the base level
    const Agent::Stats cs = bm.getAgentStats(caster_idx);
    if (const int extra = upcastExtraDice(sp, slot_level); extra > 0) addPrimaryDice(sp, extra, true);
    if (const int extra = cantripExtraDice(sp, cs); extra > 0) addPrimaryDice(sp, extra, false);
    return sp;
}

AttackForecast CombatEngine::forecastAttack(const BattleMap& bm, const Attack& action, bool ignore_reach,
                                            bool one_shots_spent) const
{
    AttackForecast f;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (action.attacker_idx < 0 || action.attacker_idx >= n || action.target_idx < 0 ||
        action.target_idx >= n || action.attacker_idx == action.target_idx)
        return f;
    const AttackAdvSpec adv = buildAttackAdvSpec(bm, action, false, ignore_reach);
    if (adv.pre_blocked || adv.blocked) return f;
    if (rules::sealedApart(bm.getAgentConditions(action.attacker_idx), bm.getAgentConditions(action.target_idx)))
        return f;
    f.valid = true;
    const PlacedAgent& atk_pt = agents[static_cast<std::size_t>(action.attacker_idx)];
    const PlacedAgent& tgt_pt = agents[static_cast<std::size_t>(action.target_idx)];
    const Agent::Stats& as = atk_pt.agent->getStats();
    const Agent::Stats& ts = tgt_pt.agent->getStats();

    // A Sanctuary ward: the attacker's plain-d20 WIS save (Bless / Bane dice from saveModFor).
    if (adv.sanctuary_dc >= 0) {
        const SaveModSpec m = rules::saveModSpec(bm, action.attacker_idx, SaveWis);
        std::vector<BonusDie> dice;
        if (m.blessed) dice.push_back({+1, 4});
        if (m.baned)   dice.push_back({-1, 4});
        const Dist b = bonusDiceDist(dice);
        double pass = 0.0;
        for (int k = 1; k <= 20; ++k)
            for (std::size_t i = 0; i < b.p.size(); ++i)
                if (k + m.flat() + b.lo + static_cast<int>(i) >= adv.sanctuary_dc) pass += 0.05 * b.p[i];
        f.p_proceed = pass;
    }

    // The attack roll (resolveAttack → rollToHit): the attacker's held grant folds in first.
    ToHitSpec th = buildToHitSpec(adv.w, as, calculateAC(bm, action.target_idx), adv.adv, adv.dis,
                                  atk_pt.agent->getConditions().exhaustion_level, ts.blade_warded);
    // W3b2: a later swing of the same turn finds the engine-side one-shots spent by the first roll.
    if (one_shots_spent) {
        th.d20.held = 0;
        th.d20.pending_portent = -1;
        th.d20.armed_portent   = -1;
        th.d20.roll_bonus      = 0;
    }
    const int held = one_shots_spent ? 0 : ctx_.peekPendingAdvantageFor(action.attacker_idx);
    const bool a = th.d20.advantage || held > 0, d = th.d20.disadvantage || held < 0;
    f.advantage = a; f.disadvantage = d;
    const int roll_bonus = th.d20.roll_bonus + std::max(0, as.vampiric_strengthen_bonus);   // Strengthen
    const std::vector<double> faces = forecast::d20Faces(th.d20, a, d);
    auto [ph, pc] = hitCrit(faces, bonusDiceDist(th.bonus_dice), th.attack_mod - th.exhaustion_pen + roll_bonus,
                            th.crit_threshold, th.target_ac);
    if (adv.auto_hit) {
        if (adv.w.save_for_damage) f.unmodelled.emplace_back("save-delivered bite");
        else                       ph = 1.0;
    }
    // A hit on a Paralyzed / Unconscious target within 5 ft is a crit.
    const bool auto_crit = adv.tgt_incapacitated_at_attack &&
                           footprintDistance(atk_pt.origin, atk_pt.agent->getSize(),
                                             tgt_pt.origin, tgt_pt.agent->getSize()) <= 1;
    if (auto_crit) pc = ph;
    f.p_hit  = ph;
    f.p_crit = pc;
    // How a miss misses (W3b2): a natural 1, or the total m short of the AC.
    if (!adv.auto_hit) {
        const Dist b = bonusDiceDist(th.bonus_dice);
        const int mod = th.attack_mod - th.exhaustion_pen + roll_bonus;
        f.p_fumble = faces[1];
        for (int k = 2; k < std::min(20, th.crit_threshold); ++k) {
            const double pk = faces[static_cast<std::size_t>(k)];
            if (pk == 0.0) continue;
            for (std::size_t i = 0; i < b.p.size(); ++i) {
                if (b.p[i] == 0.0) continue;
                const int m = th.target_ac - (k + mod + b.lo + static_cast<int>(i));
                if (m < 1) continue;
                if (f.miss_margin.size() <= static_cast<std::size_t>(m)) f.miss_margin.resize(static_cast<std::size_t>(m) + 1, 0.0);
                f.miss_margin[static_cast<std::size_t>(m)] += pk * b.p[i];
            }
        }
    }

    // The damage: rollDamage, the flat pieces, the riders.
    OnHitRiderSpec riders = buildOnHitRiderSpec(bm, action, adv.w);
    if (one_shots_spent) riders.inspiration = 0;
    auto hitPmf = [&](bool crit) {
        const DamageSpec s   = buildDamageSpec(adv.w, as, ts, crit, action.no_ability_damage, &bm, action.target_idx);
        const DamageSpec alt = buildDamageSpec(adv.w, as, ts, crit, action.no_ability_damage);   // Savage's reroll
        return toPmf(weaponHitDamage(s, alt, riders, crit));
    };
    f.crit_pmf = hitPmf(true);
    f.hit_pmf  = auto_crit ? f.crit_pmf : hitPmf(false);
    f.miss_pmf = toPmf(Dist::point(riders.graze));
    // landMissedAttack: the raw weapon slot, rollDamage alone (no bm, so no Shadowy Form), never a crit.
    {
        const auto ws = bm.getAgentWeapons(action.attacker_idx);
        if (!ws.empty()) {
            const Weapon& raw = ws[static_cast<std::size_t>(std::clamp(action.weapon_idx, 0, static_cast<int>(ws.size()) - 1))];
            f.landed_pmf = toPmf(weaponDamage(buildDamageSpec(raw, as, ts, false, false)));
        }
    }
    for (const auto& u : riders.unmodelled) f.unmodelled.push_back(u);
    return f;
}

AttackForecast CombatEngine::forecastSpellAttack(const BattleMap& bm, int caster_idx, int target_idx,
                                                 int spell_idx, int slot_level) const
{
    AttackForecast f;
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster_idx < 0 || caster_idx >= n || target_idx < 0 || target_idx >= n) return f;
    const auto& spells = bm.getAgentSpells(caster_idx);
    if (spell_idx < 0 || spell_idx >= static_cast<int>(spells.size())) return f;
    if (spells[static_cast<std::size_t>(spell_idx)].attack_type != Spell::AttackRoll) return f;
    SpellAction act;
    act.caster_idx = caster_idx;
    act.spell_idx  = spell_idx;
    act.slot_level = slot_level;
    act.target_indices = {target_idx};
    const SpellAttackSpec spec = buildSpellAttackSpec(bm, act, target_idx, MetamagicNone);
    if (!spec.valid) return f;
    f.valid = true;

    f.advantage    = spec.d20.advantage || spec.d20.held > 0;
    f.disadvantage = spec.d20.disadvantage || spec.d20.held < 0;
    auto [ph, pc] = spellHitCrit(spec);
    f.p_hit = ph;
    f.p_crit = pc;

    const Spell sp = resolvedCastSpell(bm, caster_idx, spell_idx, slot_level);
    const Agent::Stats cs = bm.getAgentStats(caster_idx);
    const Agent::Stats ts = bm.getAgentStats(target_idx);
    const bool aff = freshAffinityAvailable(cs), evo = freshEvocationAvailable(cs, sp);
    f.hit_pmf  = toPmf(spellAttackDamage(buildSpellDamageSpec(bm, sp, cs, &ts, target_idx,
                                                              SpellDamageMode::AttackHit, false, aff, evo)));
    f.crit_pmf = toPmf(spellAttackDamage(buildSpellDamageSpec(bm, sp, cs, &ts, target_idx,
                                                              SpellDamageMode::AttackHit, true, aff, evo)));
    f.miss_pmf = (potentCantrip(cs, sp) && sp.type == Spell::Harm)
                     ? toPmf(spellAttackDamage(buildSpellDamageSpec(bm, sp, cs, &ts, target_idx,
                                                                    SpellDamageMode::AttackMiss, false, false, evo)))
                     : DamagePmf{1.0};
    return f;
}

SaveForecast CombatEngine::forecastSave(const BattleMap& bm, int caster_idx, int target_idx,
                                        int spell_idx, int slot_level) const
{
    SaveForecast f;
    const int n = static_cast<int>(bm.placedAgents().size());
    if (caster_idx < 0 || caster_idx >= n || target_idx < 0 || target_idx >= n) return f;
    const auto& spells = bm.getAgentSpells(caster_idx);
    if (spell_idx < 0 || spell_idx >= static_cast<int>(spells.size())) return f;
    if (spells[static_cast<std::size_t>(spell_idx)].attack_type != Spell::Save) return f;
    SpellAction act;
    act.caster_idx = caster_idx;
    act.spell_idx  = spell_idx;
    act.slot_level = slot_level;
    act.target_indices = {target_idx};
    const SpellSaveSpec spec = buildSpellSaveSpec(bm, act, target_idx, MetamagicNone);
    if (!spec.valid) return f;
    f.valid = true;

    if (spec.auto_fail) f.p_auto_fail = 1.0;
    else if (spec.auto_success) f.p_auto_success = 1.0;
    f.p_fail = saveFailChance(spec);

    const Spell sp = resolvedCastSpell(bm, caster_idx, spell_idx, slot_level);
    const Agent::Stats cs = bm.getAgentStats(caster_idx);
    const Agent::Stats ts = bm.getAgentStats(target_idx);
    const SpellDamageSpec ds = buildSpellDamageSpec(bm, sp, cs, &ts, target_idx, SpellDamageMode::Save, false,
                                                    freshAffinityAvailable(cs), freshEvocationAvailable(cs, sp));
    f.fail_pmf    = toPmf(spellSaveDamage(ds, false));
    f.success_pmf = toPmf(spellSaveDamage(ds, true));
    return f;
}

double CombatEngine::forecastConcentrationBreak(const BattleMap& bm, int target_idx, const DamagePmf& pmf,
                                                int damager_idx, int hp_cur, int temp_hp) const
{
    return forecast::pConcentrationBreaks(buildConcentrationSpec(bm, target_idx, damager_idx), pmf, hp_cur, temp_hp);
}

// ─────────────────────────────────────────────────────────────────────────────
//  The old estimators on Layer 1 (W2c, L6): Level 4's numbers, read from the same specs.
// ─────────────────────────────────────────────────────────────────────────────

// The weapon attack the NPC executors make (no throw), as if the target were in reach: the analysis
// averages over every foe, reachable or not (npcDamagePerRound). p_hit counts a Sanctuary ward's
// save; an attack that can't be made at all (charmed by the target, no uses left, …) is 0.
NpcAttackAnalysis CombatEngine::npcAnalyzeAttack(const BattleMap& bm, int attacker_idx,
                                                 int target_idx, int weapon_idx) const noexcept
{
    NpcAttackAnalysis out;
    Attack a;
    a.attacker_idx = attacker_idx;
    a.target_idx   = target_idx;
    a.weapon_idx   = weapon_idx;
    const AttackForecast f = forecastAttack(bm, a, true);
    if (!f.valid) return out;
    out.advantage    = f.advantage;
    out.disadvantage = f.disadvantage;
    out.p_hit = f.p_proceed * f.p_hit;
    if (f.p_hit <= 0.0) return out;
    const Agent::Stats& ts = bm.placedAgents()[static_cast<std::size_t>(target_idx)].agent->getStats();
    const double p_norm = std::max(0.0, f.p_hit - f.p_crit);
    out.p_drop_given_hit = (f.p_crit * forecast::pDrop(f.crit_pmf, ts.hp_cur, ts.temp_hp) +
                            p_norm   * forecast::pDrop(f.hit_pmf,  ts.hp_cur, ts.temp_hp)) / f.p_hit;
    return out;
}

double CombatEngine::npcSaveChance(const BattleMap& bm, int caster_idx, int target_idx,
                                   const Spell& sp) const noexcept
{
    const SpellSaveSpec spec = buildSpellSaveSpec(bm, probeAction(caster_idx, target_idx), sp, target_idx,
                                                  MetamagicNone);
    if (!spec.valid) return 0.0;
    return 1.0 - saveFailChance(spec);
}

double CombatEngine::npcSpellHitChance(const BattleMap& bm, int caster_idx, int target_idx,
                                       const Spell& sp) const noexcept
{
    const SpellAttackSpec spec = buildSpellAttackSpec(bm, probeAction(caster_idx, target_idx), sp, target_idx,
                                                      MetamagicNone);
    if (!spec.valid) return 0.0;
    return spellHitCrit(spec).first;
}

}  // namespace rpg
