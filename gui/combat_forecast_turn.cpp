// ─────────────────────────────────────────────────────────────────────────────
//  Layer 2: one creature's weapon turn (WIN_PROB_PLAN.md W3b2, decisions T5-T7, T11).
//
//  An exact DP over the swings of runWeaponTurn. A node is a copy of the board (BattleMap::clone,
//  T12) with the turn's events so far written on it, the executor's state (target, weapon, swings
//  left, segments), and the distribution of the damage D the current target has taken this turn,
//  split by whether its concentration still holds. Each swing is Layer 1 (forecastAttack) on the
//  node's board; the choice riders are the engine's own deciders (npcDecide*) read in npcAfterSwing's
//  order, with their dice from the W3b1 builders. An event that changes a later swing (the target
//  drops, a rider is spent, the creature moves) is written onto the child's copy by a small applier
//  (T11): a hand copy of the bookkeeping, never of dice. Children with the same events and executor
//  state are merged, so the node count stays small.
//
//  Not here (T8, `unmodelled`): the conditions the riders apply (W3b3), the one-spell turn (W3b3),
//  reactions and the move's Opportunity Attacks (T2, W4), and the turn steps listed below.
// ─────────────────────────────────────────────────────────────────────────────

#include "combat.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <vector>

namespace rpg {

namespace {

constexpr double kEps = 1e-15;

// The current target's damage this turn: held[D] / broken[D] = P(node, D taken, concentration
// holds / has ended). Unnormalized: the total is the node's probability.
struct TgtDist {
    std::vector<double> held{0.0};
    std::vector<double> broken{0.0};

    static TgtDist point(double mass) { TgtDist d; d.held[0] = mass; return d; }
    [[nodiscard]] std::size_t size() const noexcept { return held.size(); }
    [[nodiscard]] double mass() const noexcept {
        return std::accumulate(held.begin(), held.end(), 0.0) + std::accumulate(broken.begin(), broken.end(), 0.0);
    }
    void resize(std::size_t n) { if (n > held.size()) { held.resize(n, 0.0); broken.resize(n, 0.0); } }
    void scale(double k) { for (double& v : held) v *= k; for (double& v : broken) v *= k; }
    void add(const TgtDist& o) {
        resize(o.size());
        for (std::size_t i = 0; i < o.size(); ++i) { held[i] += o.held[i]; broken[i] += o.broken[i]; }
    }
    [[nodiscard]] TgtDist scaled(double k) const { TgtDist d = *this; d.scale(k); return d; }
};

// The board-side record of one creature's state at the start of the turn.
struct Pool {
    int  hp = 0, temp = 0, hp_max = 0;
    bool concentrating = false;
    [[nodiscard]] int total() const noexcept { return std::max(0, hp) + std::max(0, temp); }
    [[nodiscard]] int hpAfter(int d) const noexcept { return std::max(0, hp - std::max(0, d - temp)); }
    [[nodiscard]] int tempAfter(int d) const noexcept { return std::max(0, temp - d); }
};

// One damage chunk, as the engine applies it: D += x, then (x > 0) the concentration save the
// chunk forces, unless the chunk drops the target (that ends concentration too).
TgtDist applyChunk(const TgtDist& d, const DamagePmf& chunk, const ConcentrationSpec& cs, const Pool& pool,
                   bool check_concentration)
{
    TgtDist out;
    out.held.assign(d.size() + chunk.size(), 0.0);
    out.broken.assign(d.size() + chunk.size(), 0.0);
    std::vector<double> fail(chunk.size(), 0.0);
    if (check_concentration && cs.applies)
        for (std::size_t x = 1; x < chunk.size(); ++x)
            if (chunk[x] > 0.0) fail[x] = forecast::pConcentrationFails(cs, static_cast<int>(x));
    const int total = pool.total();
    for (std::size_t D = 0; D < d.size(); ++D) {
        const double h = d.held[D], b = d.broken[D];
        if (h == 0.0 && b == 0.0) continue;
        for (std::size_t x = 0; x < chunk.size(); ++x) {
            const double px = chunk[x];
            if (px == 0.0) continue;
            const std::size_t D2 = D + x;
            if (static_cast<int>(D2) >= total && pool.concentrating) {   // the drop ends it
                out.broken[D2] += (h + b) * px;
                continue;
            }
            out.held[D2]   += h * px * (1.0 - fail[x]);
            out.broken[D2] += b * px + h * px * fail[x];
        }
    }
    return out;
}

// Split by whether the target still stands.
void splitAlive(const TgtDist& d, const Pool& pool, TgtDist& alive, TgtDist& dropped)
{
    const int total = pool.total();
    alive.held.assign(d.size(), 0.0);  alive.broken.assign(d.size(), 0.0);
    dropped.held.assign(d.size(), 0.0); dropped.broken.assign(d.size(), 0.0);
    for (std::size_t D = 0; D < d.size(); ++D) {
        TgtDist& to = static_cast<int>(D) < total ? alive : dropped;
        to.held[D] = d.held[D]; to.broken[D] = d.broken[D];
    }
}

// A sub-distribution: the mass at the D values `keep` selects.
template <class F> TgtDist mask(const TgtDist& d, F keep)
{
    TgtDist o;
    o.held.assign(d.size(), 0.0); o.broken.assign(d.size(), 0.0);
    for (std::size_t D = 0; D < d.size(); ++D)
        if (keep(static_cast<int>(D))) { o.held[D] = d.held[D]; o.broken[D] = d.broken[D]; }
    return o;
}

std::string joinLabels(const std::vector<std::string>& v)
{
    std::string s;
    for (const auto& l : v) { s += l; s += ';'; }
    return s;
}

int resourceLeftF(const Agent::Stats& s, const char* name)
{
    const Resource* r = s.getResource(name);
    return r ? r->current : 0;
}

void spendResourceF(BattleMap& b, int idx, const char* name, int n = 1)
{
    Agent::Stats s = b.getAgentStats(idx);
    if (Resource* r = s.getResource(name); r && r->current >= n) r->spend(n);
    b.setAgentStats(idx, s);
}

void spendBonusActionF(BattleMap& b, int idx)
{
    Agent::Stats s = b.getAgentStats(idx);
    if (s.bonus_actions_remaining > 0) --s.bonus_actions_remaining;
    b.setAgentStats(idx, s);
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────────
//  The DP
// ─────────────────────────────────────────────────────────────────────────────

class TurnForecaster {
public:
    TurnForecaster(const CombatEngine& e, const BattleMap& root, int actor, const NpcStrategyPolicy& policy)
        : e_(e), root_(root), a_(actor), policy_(policy) {}

    TurnForecast run(TurnForecast f);

private:
    // The executor's state (runWeaponTurn's NpcTurnState, the parts a swing reads).
    struct Exec {
        int  target = -1, weapon = -1, attacks = 0, swings = 0;
        std::vector<std::pair<int, int>> segs;
        bool one_shots_spent = false;   // the engine-side one-shots went with the first roll
        bool maneuver_used   = false;   // npc_.turn().maneuver_used
        bool loop_done       = false;   // the Attack action is over: Horde Breaker, then the end
        bool hb_done         = false;
        bool cur_live        = false;   // `cur` is `target`'s D (else the bare mass: dropped, or none yet)
    };

    struct Node {
        std::unique_ptr<BattleMap> bm;
        Exec ex;
        std::vector<std::string> labels;   // every event written on bm, in order (the merge key)
        TgtDist cur;                       // the current target's D (or the bare mass, no target)
        std::map<int, TgtDist> settled;    // creatures the turn moved off (dropped, or switched from)
        [[nodiscard]] double mass() const { return cur.mass(); }
    };

    // One way a swing can end so far: its board (the node's copy plus the swing's events), its
    // events, and the target's D.
    struct Path {
        std::unique_ptr<BattleMap> bm;
        std::vector<std::string> labels;
        TgtDist dist;
        bool maneuver_used = false;
        bool dropped = false;
    };

    const CombatEngine&      e_;
    const BattleMap&         root_;
    const int                a_;
    const NpcStrategyPolicy  policy_;
    MovementType             mt_{};
    bool                     kite_ = false;
    std::map<int, Pool>      pools_;            // each creature's state at the turn's start
    std::set<std::string>    unmodelled_;
    std::vector<Node>        leaves_;
    double                   swing_mass_ = 0.0; // Σ P(swing made), for expected_swings

    const Pool& pool(int idx) {
        auto it = pools_.find(idx);
        if (it != pools_.end()) return it->second;
        Pool p;
        const Agent::Stats s = root_.getAgentStats(idx);
        p.hp = s.hp_cur; p.temp = s.temp_hp; p.hp_max = s.hp_max;
        p.concentrating = root_.getAgentConditions(idx).concentrating;
        return pools_.emplace(idx, p).first->second;
    }

    static std::unique_ptr<BattleMap> cloneOf(const BattleMap& b) {
        return std::make_unique<BattleMap>(b.clone());
    }

    std::string key(const Node& n) const {
        std::string k = std::to_string(n.ex.target) + "," + std::to_string(n.ex.weapon) + "," +
                        std::to_string(n.ex.attacks) + "," + std::to_string(n.ex.swings) + "," +
                        (n.ex.one_shots_spent ? "1" : "0") + (n.ex.maneuver_used ? "1" : "0") +
                        (n.ex.loop_done ? "1" : "0") + (n.ex.hb_done ? "1" : "0") +
                        (n.ex.cur_live ? "1" : "0") + "|";
        for (const auto& [s, c] : n.ex.segs) k += std::to_string(s) + "x" + std::to_string(c) + ",";
        return k + "|" + joinLabels(n.labels);
    }

    // ── Event appliers (T11): each writes one event's bookkeeping onto a copy ──
    void evMove(Node& n, Cell dest, const char* why) {
        if (n.bm->placedAgents()[static_cast<std::size_t>(a_)].origin == dest) return;
        (void)n.bm->moveAgent(a_, dest, mt_);
        n.labels.push_back(std::string(why) + ":" + std::to_string(dest.col) + "," + std::to_string(dest.row));
    }
    // The target dropped: what npcAttackable, Horde Breaker and the retarget rule read.
    static void evDropped(BattleMap& b, int t) {
        Agent::Stats s = b.getAgentStats(t);
        s.hp_cur = 0; s.temp_hp = 0;
        b.setAgentStats(t, s);
        Agent::Conditions c = b.getAgentConditions(t);
        c.unconscious = true; c.incapacitated = true; c.prone = true; c.concentrating = false;
        b.setAgentConditions(t, c);
    }

    // The bookkeeping of an attack that was made (determineAdvantage's spending, applyAttackResult's
    // every-attack lines), hit or miss.
    void evAttackMade(Path& p, int t, int w, const AttackAdvSpec& adv, bool hb_offer) {
        BattleMap& b = *p.bm;
        Agent::Conditions c = b.getAgentConditions(a_);
        std::string tag;
        if (adv.consume_vex && c.vex_target_idx != -1) { c.vex_target_idx = -1; tag += "v"; }
        if (adv.consume_sap && c.sapped)                { c.sapped = false; tag += "s"; }
        if (adv.consume_mocked && c.mocked)             { c.mocked = false; tag += "m"; }
        if (adv.brutal_strike) { c.brutal_strike_declared = false; c.brutal_strike_used_this_turn = true; tag += "b"; }
        if (adv.attacker_was_hidden && c.hidden)        { c.hidden = false; tag += "h"; }
        if (c.invisible && !c.invisible_persists_on_action) {
            c.invisible = false; c.attacked_while_invisible = true; tag += "i";
        }
        if (c.sanctuary_active) { c.sanctuary_active = false; c.sanctuary_dc = 0; tag += "S"; }
        if (std::find(c.attacked_this_turn.begin(), c.attacked_this_turn.end(), t) == c.attacked_this_turn.end()) {
            c.attacked_this_turn.push_back(t); tag += "a" + std::to_string(t);
        }
        if (hb_offer && !(c.horde_breaker_available && c.horde_breaker_origin == t && c.horde_breaker_weapon == w)) {
            c.horde_breaker_available = true; c.horde_breaker_origin = t; c.horde_breaker_weapon = w;
            tag += "H" + std::to_string(t) + "." + std::to_string(w);
        }
        b.setAgentConditions(a_, c);
        Agent::Conditions tc = b.getAgentConditions(t);
        bool tdirty = false;
        if (adv.consume_distracted && tc.distracted_by != -1) { tc.distracted_by = -1; tdirty = true; tag += "d"; }
        if (adv.consume_strike_exposed && tc.stunning_strike_exposed) {
            tc.stunning_strike_exposed = false; tdirty = true; tag += "x";
        }
        if (tdirty) b.setAgentConditions(t, tc);
        if (!tag.empty()) p.labels.push_back("_made:" + tag);
    }

    // A hit's once-a-turn automatic riders, Vex and Multiattack Defense (applyAttackResult on a hit).
    void evHit(Path& p, int t, const Weapon& w, const OnHitRiderSpec& r) {
        BattleMap& b = *p.bm;
        Agent::Conditions c = b.getAgentConditions(a_);
        const Agent::Stats as = b.getAgentStats(a_);
        std::string tag;
        if (r.savage && !c.savage_attacker_used_this_turn) { c.savage_attacker_used_this_turn = true; tag += "S"; }
        if (r.divine_fury) { c.zealot_divine_fury_used = true; tag += "z"; }
        if (r.frenzy)      { c.berserker_frenzy_used = true; tag += "f"; }
        if (r.absorb)      { c.absorb_rider_armed = false; c.absorb_rider_dice = 0; c.absorb_rider_type = -1; tag += "a"; }
        if (r.colossus)    { c.colossus_slayer_used = true; tag += "c"; }
        if (r.dreadful)    { c.fey_dreadful_strikes_used = true; tag += "d"; }
        if (as.weapon_mastery > 0 && w.proficient && w.mastery == WeaponMastery::Vex && !c.vex_used_this_turn) {
            c.vex_target_idx = t; c.vex_used_this_turn = true; tag += "v" + std::to_string(t);
        }
        b.setAgentConditions(a_, c);
        const Agent::Stats ts = b.getAgentStats(t);
        if (ts.hasClass(CharacterClass::Ranger) && ts.ranger_subclass == HunterPath &&
            ts.classLevel(CharacterClass::Ranger) >= 7 &&
            ts.defensive_tactics == DefensiveTactics::MultiattackDefense) {
            Agent::Conditions tc = b.getAgentConditions(t);
            if (std::find(tc.multiattack_def_hit_by.begin(), tc.multiattack_def_hit_by.end(), a_) ==
                tc.multiattack_def_hit_by.end()) {
                tc.multiattack_def_hit_by.push_back(a_);
                b.setAgentConditions(t, tc);
                tag += "M";
            }
        }
        if (!tag.empty()) p.labels.push_back("_hit:" + tag);
    }

    // The offers applyAttackResult sets on a hit, so the real deciders can read them; cleared again
    // when the swing's riders are done (npcAfterSwing's lapse), so they leave no trace on the copy.
    void setOffers(BattleMap& b, const AttackOfferSpec& o, bool sneak) const {
        Agent::Conditions c = b.getAgentConditions(a_);
        c.brutal_strike_available   = o.brutal_strike;
        c.cunning_strike_available  = sneak;
        c.psionic_strike_available  = o.psionic_strike;
        c.stunning_strike_available = o.stunning_strike;
        c.hand_of_harm_available    = o.hand_of_harm;
        c.divine_smite_available    = o.divine_smite;
        c.eldritch_smite_available  = o.eldritch_smite;
        c.lifedrinker_available     = o.lifedrinker;
        c.maneuver_available        = o.maneuver;
        b.setAgentConditions(a_, c);
    }
    void clearOffers(BattleMap& b) const {
        Agent::Conditions c = b.getAgentConditions(a_);
        c.brutal_strike_available = c.cunning_strike_available = c.psionic_strike_available = false;
        c.stunning_strike_available = c.hand_of_harm_available = c.divine_smite_available = false;
        c.eldritch_smite_available = c.lifedrinker_available = c.maneuver_available = false;
        b.setAgentConditions(a_, c);
    }

    // ── One swing ────────────────────────────────────────────────────────────
    void swing(const Node& n, int t, int w, std::vector<Path>& out, bool riders);
    void hitPipeline(Path p, int t, bool crit, const AttackOfferSpec& offers, bool sneak, const Weapon& w,
                     std::vector<Path>& out);
    void afterChunk(Path& p, const DamagePmf& chunk, int t, int damager, std::vector<Path>& out);

    // ── The executor ─────────────────────────────────────────────────────────
    void step(Node n, std::map<std::string, Node>& next);
    void insert(Node n, std::map<std::string, Node>& into);
    void finish(Node n);
    void settle(Node& n, int t, const TgtDist& d);
};

void TurnForecaster::insert(Node n, std::map<std::string, Node>& into)
{
    if (n.mass() <= kEps) return;
    const std::string k = key(n);
    auto it = into.find(k);
    if (it == into.end()) { into.emplace(k, std::move(n)); return; }
    Node& m = it->second;
    // Merge: same board, same executor state; the distributions add (a missing creature is untouched).
    const double mm = m.mass(), nm = n.mass();
    std::set<int> keys;
    for (const auto& [i, d] : m.settled) keys.insert(i);
    for (const auto& [i, d] : n.settled) keys.insert(i);
    for (int i : keys) {
        TgtDist a = m.settled.count(i) ? m.settled[i] : TgtDist::point(mm);
        const TgtDist b = n.settled.count(i) ? n.settled[i] : TgtDist::point(nm);
        a.add(b);
        m.settled[i] = a;
    }
    m.cur.add(n.cur);
}

void TurnForecaster::settle(Node& n, int t, const TgtDist& d)
{
    auto it = n.settled.find(t);
    if (it == n.settled.end()) { n.settled.emplace(t, d); return; }
    // Attacked again after the turn moved off it: the first stretch's damage is added as if
    // independent (the board kept its starting HP). Rare (a grapple bite on another creature).
    unmodelled_.insert("re-attack after a target switch");
    // Both stretches carry the node's mass m: P(i, j) = P1(i) P2(j) / m.
    const double m = std::max(it->second.mass(), kEps);
    TgtDist sum;
    sum.held.assign(it->second.size() + d.size(), 0.0);
    sum.broken.assign(it->second.size() + d.size(), 0.0);
    for (std::size_t i = 0; i < it->second.size(); ++i)
        for (std::size_t j = 0; j < d.size(); ++j) {
            const double all  = (it->second.held[i] + it->second.broken[i]) * (d.held[j] + d.broken[j]) / m;
            const double held = it->second.held[i] * d.held[j] / m;
            sum.held[i + j]   += held;
            sum.broken[i + j] += all - held;
        }
    it->second = sum;
}

void TurnForecaster::finish(Node n)
{
    if (n.ex.cur_live && n.ex.target >= 0) settle(n, n.ex.target, n.cur);
    n.cur = TgtDist::point(n.mass());
    leaves_.push_back(std::move(n));
}

// After a damage chunk: the mass it dropped leaves as its own outcome (no rider reads a downed
// target); the rest stays on the path.
void TurnForecaster::afterChunk(Path& p, const DamagePmf& chunk, int t, int damager, std::vector<Path>& out)
{
    const Pool& pl = pool(t);
    const ConcentrationSpec cs = e_.buildConcentrationSpec(*p.bm, t, damager);
    const TgtDist d = applyChunk(p.dist, chunk, cs, pl, true);
    TgtDist alive, dropped;
    splitAlive(d, pl, alive, dropped);
    if (dropped.mass() > kEps) {
        Path q;
        q.bm = cloneOf(*p.bm);
        clearOffers(*q.bm);
        q.labels = p.labels;
        q.dist = std::move(dropped);
        q.maneuver_used = p.maneuver_used;
        q.dropped = true;
        out.push_back(std::move(q));
    }
    p.dist = std::move(alive);
}

// npcAfterSwing on a hit, in its order: maneuver, Brutal Strike, Sneak Attack, Psionic Strike,
// Stunning Strike, Hand of Harm, Divine Smite, Eldritch Smite, Lifedrinker (Hurl Through Hell: W3b3).
void TurnForecaster::hitPipeline(Path p, int t, bool crit, const AttackOfferSpec& offers, bool sneak,
                                 const Weapon& w, std::vector<Path>& out)
{
    setOffers(*p.bm, offers, sneak);
    AttackResult r;
    r.hit = true;
    r.critical = crit;
    std::vector<Path> live;
    live.push_back(std::move(p));

    // Run one stage over every live path. `stage` returns the chunk to deal (empty: none) and spends
    // what it spends on the path's board.
    auto run = [&](auto&& stage) {
        std::vector<Path> next;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            int damager = -1;
            const DamagePmf chunk = stage(q, damager);
            if (!chunk.empty()) afterChunk(q, chunk, t, damager, out);
            if (q.dist.mass() > kEps) next.push_back(std::move(q));
        }
        live = std::move(next);
    };

    // C4: an on-hit maneuver (its effect is W3b3). The snapshot is the board before any rider.
    run([&](Path& q, int& damager) -> DamagePmf {
        const Agent::Stats s = q.bm->getAgentStats(a_);
        NpcSwingSnapshot sn;
        sn.c0 = q.bm->getAgentConditions(a_);
        sn.s0 = s;
        sn.target_up = true;
        sn.turn_state = true;
        sn.maneuver_done = q.maneuver_used;
        sn.dice_left = resourceLeftF(s, "Superiority Dice") > 0;
        if (e_.npcManeuverOptions(*q.bm, a_, t, sn).empty()) return {};
        bool magic = false;
        int first = -1;
        if (!w.physicalDamageRolls.empty()) first = static_cast<int>(w.physicalDamageRolls.front().type);
        else if (!w.magicDamageRolls.empty()) { magic = true; first = static_cast<int>(w.magicDamageRolls.front().type); }
        const DamagePmf c = forecast::pmfRiderDice(e_.buildManeuverDice(*q.bm, a_, t, magic, first), crit);
        spendResourceF(*q.bm, a_, "Superiority Dice");
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.maneuver_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.maneuver_used = true;
        q.labels.push_back("maneuver");
        unmodelled_.insert("maneuver effects (W3b3)");
        damager = a_;
        return c;
    });
    // C3: Brutal Strike's dice (its effects are W3b3).
    run([&](Path& q, int&) -> DamagePmf {
        if (!e_.npcDecideBrutalStrike(*q.bm, a_, t).take) return {};
        q.labels.push_back("brutal_strike");
        unmodelled_.insert("Brutal Strike effects (W3b3)");
        return forecast::pmfRiderDice(e_.buildBrutalStrikeDice(*q.bm, a_), crit);
    });
    // W3.0: Sneak Attack, the dice only; no concentration check (applyCunningStrikeEffect makes none).
    run([&](Path& q, int&) -> DamagePmf {
        if (e_.npcDecideSneakAttack(*q.bm, a_, t, r) != NpcSneakChoice::Apply) return {};
        const RiderDice rd = e_.buildSneakAttackDice(*q.bm, a_, 0);
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.sneak_attack_used = true;
        ac.cunning_strike_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back("sneak_attack");
        const Pool& pl = pool(t);
        q.dist = applyChunk(q.dist, forecast::pmfRiderDice(rd, crit), ConcentrationSpec{}, pl, false);
        TgtDist alive, dropped;
        splitAlive(q.dist, pl, alive, dropped);
        if (dropped.mass() > kEps) {
            Path d;
            d.bm = cloneOf(*q.bm); clearOffers(*d.bm);
            d.labels = q.labels; d.dist = std::move(dropped); d.maneuver_used = q.maneuver_used; d.dropped = true;
            out.push_back(std::move(d));
        }
        q.dist = std::move(alive);
        return {};
    });
    // Psionic Strike.
    run([&](Path& q, int&) -> DamagePmf {
        if (!e_.npcDecidePsionicStrike(*q.bm, a_, t)) return {};
        const Agent::Conditions ac0 = q.bm->getAgentConditions(a_);
        if (ac0.psionic_strike_used || resourceLeftF(q.bm->getAgentStats(a_), "Psionic Energy") <= 0) return {};
        const DamagePmf c = forecast::pmfRiderDice(e_.buildPsionicStrikeDice(*q.bm, a_, t), crit);
        spendResourceF(*q.bm, a_, "Psionic Energy");
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.psionic_strike_used = true; ac.psionic_strike_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back("psionic_strike");
        return c;
    });
    // Stunning Strike: the Focus Point (the save and the Stunned branch are W3b3).
    run([&](Path& q, int&) -> DamagePmf {
        if (!e_.npcDecideStunningStrike(*q.bm, a_, t)) return {};
        if (resourceLeftF(q.bm->getAgentStats(a_), "Focus Points") <= 0) return {};
        spendResourceF(*q.bm, a_, "Focus Points");
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.stunning_strike_used = true; ac.stunning_strike_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back("stunning_strike");
        unmodelled_.insert("Stunning Strike's save (W3b3)");
        return {};
    });
    // Hand of Harm.
    run([&](Path& q, int&) -> DamagePmf {
        if (!e_.npcDecideHandOfHarm(*q.bm, a_, t)) return {};
        const Agent::Stats s = q.bm->getAgentStats(a_);
        if (s.lacksClass(CharacterClass::Monk) || s.monk_subclass != WarriorOfMercyPath ||
            s.classLevel(CharacterClass::Monk) < 3) return {};
        const bool free = s.classLevel(CharacterClass::Monk) >= 11;
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        if (free && ac.hand_of_harm_last_target == t) return {};
        if (!free && resourceLeftF(s, "Focus Points") <= 0) return {};
        const DamagePmf c = forecast::pmfRiderDice(e_.buildHandOfHarmDice(*q.bm, a_, t), crit);
        if (!free) spendResourceF(*q.bm, a_, "Focus Points");
        ac = q.bm->getAgentConditions(a_);
        ac.hand_of_harm_used = true; ac.hand_of_harm_available = false; ac.hand_of_harm_last_target = t;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back("hand_of_harm");
        return c;
    });
    // C7: Divine Smite (lowest slot; highest on a crit), then Glory's Inspiring Smite.
    run([&](Path& q, int&) -> DamagePmf {
        const int slot = e_.npcDecideDivineSmiteSlot(*q.bm, a_, t, r);
        if (slot <= 0) return {};
        Agent::Stats s = q.bm->getAgentStats(a_);
        const Agent::Conditions ac0 = q.bm->getAgentConditions(a_);
        const auto si = static_cast<std::size_t>(slot - 1);
        if (!ac0.divine_smite_available || ac0.divine_smite_used || s.bonus_actions_remaining <= 0 ||
            s.leveled_spell_cast_this_turn || s.spell_slots_remaining[si] <= 0) return {};
        const DamagePmf c = forecast::pmfRiderDice(e_.buildDivineSmiteDice(*q.bm, a_, t, slot), crit);
        s.spell_slots_remaining[si] -= 1;
        s.leveled_spell_cast_this_turn = true;
        if (s.bonus_actions_remaining > 0) --s.bonus_actions_remaining;
        q.bm->setAgentStats(a_, s);
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.divine_smite_used = true; ac.divine_smite_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back("divine_smite:L" + std::to_string(slot));
        if (e_.npcInspiringSmiteTarget(*q.bm, a_) >= 0) q.labels.push_back("inspiring_smite");
        return c;
    });
    // B5 P1: Eldritch Smite. The rule reads the target's HP (would the average drop it?), so the
    // path splits by D.
    {
        std::vector<Path> next;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            const Pool& pl = pool(t);
            std::vector<int> slotOf(q.dist.size(), 0);
            bool any = false, all = true;
            const Agent::Stats ts0 = q.bm->getAgentStats(t);
            for (std::size_t D = 0; D < q.dist.size(); ++D) {
                if (q.dist.held[D] + q.dist.broken[D] <= 0.0) continue;
                Agent::Stats ts = ts0;
                ts.hp_cur = pl.hpAfter(static_cast<int>(D)); ts.temp_hp = pl.tempAfter(static_cast<int>(D));
                q.bm->setAgentStats(t, ts);
                slotOf[D] = e_.npcDecideEldritchSmiteSlot(*q.bm, a_, t, r);
                any = any || slotOf[D] > 0;
                all = all && slotOf[D] > 0;
            }
            q.bm->setAgentStats(t, ts0);
            if (!any) { next.push_back(std::move(q)); continue; }
            const int psl = *std::max_element(slotOf.begin(), slotOf.end());
            const Agent::Stats s0 = q.bm->getAgentStats(a_);
            const Agent::Conditions ac0 = q.bm->getAgentConditions(a_);
            const auto si = static_cast<std::size_t>(psl - 1);
            if (!ac0.eldritch_smite_available || ac0.eldritch_smite_used || s0.bonus_actions_remaining <= 0 ||
                s0.leveled_spell_cast_this_turn || s0.spell_slots_remaining[si] <= 0) {
                next.push_back(std::move(q));
                continue;
            }
            Path take;
            if (!all) {   // the part that keeps its slot stays as it is
                Path keep;
                keep.bm = cloneOf(*q.bm);
                keep.labels = q.labels;
                keep.dist = mask(q.dist, [&](int D) { return slotOf[static_cast<std::size_t>(D)] == 0; });
                keep.maneuver_used = q.maneuver_used;
                next.push_back(std::move(keep));
                take.dist = mask(q.dist, [&](int D) { return slotOf[static_cast<std::size_t>(D)] > 0; });
            } else {
                take.dist = std::move(q.dist);
            }
            take.bm = std::move(q.bm);
            take.labels = std::move(q.labels);
            take.maneuver_used = q.maneuver_used;
            const DamagePmf c = forecast::pmfRiderDice(e_.buildEldritchSmiteDice(*take.bm, a_, t, psl), crit);
            Agent::Stats s = s0;
            s.spell_slots_remaining[si] -= 1;
            s.leveled_spell_cast_this_turn = true;
            if (s.bonus_actions_remaining > 0) --s.bonus_actions_remaining;
            take.bm->setAgentStats(a_, s);
            Agent::Conditions ac = take.bm->getAgentConditions(a_);
            ac.eldritch_smite_used = true; ac.eldritch_smite_available = false;
            take.bm->setAgentConditions(a_, ac);
            take.labels.push_back("eldritch_smite:L" + std::to_string(psl));
            unmodelled_.insert("Eldritch Smite's Prone (W3b3)");
            afterChunk(take, c, t, -1, out);
            if (take.dist.mass() > kEps) next.push_back(std::move(take));
        }
        live = std::move(next);
    }
    // BT2 Lifedrinker (the heal is the attacker's; it changes no later swing).
    run([&](Path& q, int&) -> DamagePmf {
        const NpcLifedrinkerChoice ld = e_.npcDecideLifedrinker(*q.bm, a_, t, r);
        if (!ld.take || q.bm->getAgentConditions(a_).lifedrinker_used) return {};
        const DamagePmf c = forecast::pmfRiderDice(
            e_.buildLifedrinkerDice(*q.bm, a_, t, static_cast<int>(MagicDamage_t::Necrotic)), crit);
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.lifedrinker_used = true; ac.lifedrinker_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back(ld.heal ? "lifedrinker+heal" : "lifedrinker");
        return c;
    });
    // B5 P3: Hurl Through Hell banishes the target (W3b3).
    for (Path& q : live)
        if (q.dist.mass() > kEps && e_.npcDecideHurlThroughHell(*q.bm, a_, t, r))
            unmodelled_.insert("Hurl Through Hell (W3b3)");

    for (Path& q : live) {
        clearOffers(*q.bm);
        out.push_back(std::move(q));
    }
}

// One swing of `n`'s creature at `t` with weapon slot `w`: the outcomes as paths (each with its own
// board). `riders`: npcAfterSwing follows (false for the Horde Breaker attack, which the executor
// takes after the loop with no rider pass).
void TurnForecaster::swing(const Node& n, int t, int w, std::vector<Path>& out, bool riders)
{
    const BattleMap& B = *n.bm;
    Attack act;
    act.attacker_idx = a_;
    act.target_idx   = t;
    act.weapon_idx   = w;
    act.attack_slot  = "action";
    const AttackAdvSpec adv = e_.buildAttackAdvSpec(B, act, false);
    const bool blocked = adv.pre_blocked || adv.blocked ||
                         rules::sealedApart(B.getAgentConditions(a_), B.getAgentConditions(t));
    auto unchanged = [&](double k) {
        Path p;
        p.bm = cloneOf(B);
        p.dist = n.cur.scaled(k);
        p.maneuver_used = n.ex.maneuver_used;
        out.push_back(std::move(p));
    };
    if (blocked) { unchanged(1.0); return; }

    const Pool& pl = pool(t);
    const AttackOfferSpec offers = e_.buildAttackOfferSpec(B, act, adv.w, adv.brutal_strike);
    const bool sneak = offers.sneak_attack && !adv.dis && (adv.adv || offers.sneak_ally >= 0);

    // Layer 1 reads the target's HP only through Colossus Slayer (hp_cur < hp_max): two classes.
    const auto hurt = [&](int D) { return pl.hpAfter(D) < pl.hp_max; };
    for (int cls = 0; cls < 2; ++cls) {
        const TgtDist sub = mask(n.cur, [&](int D) { return hurt(D) == (cls == 1); });
        const double sm = sub.mass();
        if (sm <= kEps) continue;
        std::unique_ptr<BattleMap> scratch = cloneOf(B);
        if (cls == 1 && pl.hp >= pl.hp_max) {   // a representative hurt state, for the builders
            Agent::Stats ts = scratch->getAgentStats(t);
            ts.hp_cur = std::max(1, pl.hp_max - 1); ts.temp_hp = 0;
            scratch->setAgentStats(t, ts);
        }
        const AttackForecast f = e_.forecastAttack(*scratch, act, false, n.ex.one_shots_spent);
        const OnHitRiderSpec rs = e_.buildOnHitRiderSpec(*scratch, act, adv.w);
        for (const auto& u : f.unmodelled) unmodelled_.insert(u);
        if (!f.valid) { Path p; p.bm = cloneOf(B); p.dist = sub; p.maneuver_used = n.ex.maneuver_used; out.push_back(std::move(p)); continue; }

        // A Sanctuary ward's save failed: the attack is lost, with no bookkeeping.
        if (f.p_proceed < 1.0) {
            Path p; p.bm = cloneOf(B); p.dist = sub.scaled(1.0 - f.p_proceed); p.maneuver_used = n.ex.maneuver_used;
            out.push_back(std::move(p));
        }
        const double go = f.p_proceed;
        if (go <= kEps) continue;
        swing_mass_ += sm * go;

        // The attack is made: its bookkeeping, on a board every outcome below starts from.
        Path made;
        made.bm = cloneOf(B);
        made.maneuver_used = n.ex.maneuver_used;
        evAttackMade(made, t, w, adv, offers.horde_breaker);

        // Hits: normal and critical.
        for (int crit = 0; crit < 2; ++crit) {
            const double ph = crit ? f.p_crit : std::max(0.0, f.p_hit - f.p_crit);
            if (ph <= kEps) continue;
            Path p;
            p.bm = cloneOf(*made.bm);
            p.labels = made.labels;
            p.maneuver_used = made.maneuver_used;
            p.dist = sub.scaled(go * ph);
            evHit(p, t, adv.w, rs);
            afterChunk(p, crit ? f.crit_pmf : f.hit_pmf, t, a_, out);
            if (p.dist.mass() <= kEps) continue;
            if (riders) hitPipeline(std::move(p), t, crit == 1, offers, sneak, adv.w, out);
            else        out.push_back(std::move(p));
        }

        // Misses: a natural 1, or m short. Graze first (a miss's own damage), then Precision Attack
        // and a held Bardic die on a miss they can turn (each turns it into a plain rollDamage hit).
        const double pmiss = std::max(0.0, 1.0 - f.p_hit);
        if (pmiss <= kEps) continue;
        Path miss;
        miss.bm = std::move(made.bm);
        miss.labels = std::move(made.labels);
        miss.maneuver_used = made.maneuver_used;
        miss.dist = sub.scaled(go * pmiss);
        {
            std::vector<Path> graze_drop;
            afterChunk(miss, f.miss_pmf, t, a_, graze_drop);
            for (Path& g : graze_drop) out.push_back(std::move(g));
        }
        if (miss.dist.mass() <= kEps) continue;
        const double pm_total = f.p_fumble + std::accumulate(f.miss_margin.begin(), f.miss_margin.end(), 0.0);
        if (!riders || pm_total <= kEps) { out.push_back(std::move(miss)); continue; }

        const Agent::Stats s = miss.bm->getAgentStats(a_);
        const int pdie = s.superiority_die_size;
        const bool prec = offers.precision && !miss.maneuver_used && resourceLeftF(s, "Superiority Dice") > 0 && pdie > 0;
        const int bdie = s.bardic_inspiration_die;
        // Weights (relative to the miss mass) of each way it ends: [precision spent][bardic spent][landed].
        double wgt[2][2][2] = {};
        auto bardic = [&](int pi, int m, double pr) {
            if (bdie > 0 && m <= bdie) {
                const double land = static_cast<double>(bdie - m + 1) / bdie;
                wgt[pi][1][1] += pr * land;
                wgt[pi][1][0] += pr * (1.0 - land);
            } else {
                wgt[pi][0][0] += pr;
            }
        };
        wgt[0][0][0] += f.p_fumble / pm_total;
        for (std::size_t mi = 1; mi < f.miss_margin.size(); ++mi) {
            const double pr = f.miss_margin[mi] / pm_total;
            if (pr <= 0.0) continue;
            const int m = static_cast<int>(mi);
            if (prec && m <= pdie) {
                wgt[1][0][1] += pr * static_cast<double>(pdie - m + 1) / pdie;
                for (int v = 1; v < m; ++v) bardic(1, m - v, pr / pdie);
            } else {
                bardic(0, m, pr);
            }
        }
        for (int pi = 0; pi < 2; ++pi)
            for (int bi = 0; bi < 2; ++bi)
                for (int li = 0; li < 2; ++li) {
                    const double k = wgt[pi][bi][li];
                    if (k <= kEps) continue;
                    Path q;
                    q.bm = cloneOf(*miss.bm);
                    q.labels = miss.labels;
                    q.maneuver_used = miss.maneuver_used;
                    q.dist = miss.dist.scaled(k);
                    if (pi) {
                        spendResourceF(*q.bm, a_, "Superiority Dice");
                        q.maneuver_used = true;
                        q.labels.push_back("precision");
                    }
                    if (bi) {
                        Agent::Stats qs = q.bm->getAgentStats(a_);
                        qs.bardic_inspiration_die = 0;
                        q.bm->setAgentStats(a_, qs);
                        q.labels.push_back("bardic_inspiration");
                    }
                    if (li) afterChunk(q, f.landed_pmf, t, -1, out);
                    if (q.dist.mass() > kEps) out.push_back(std::move(q));
                }
    }
}

// One step of runWeaponTurn's Attacking loop for node `n`: the deterministic steps up to the next
// swing (or the end), then the swing, whose outcomes become `n`'s children in `next`.
void TurnForecaster::step(Node n, std::map<std::string, Node>& next)
{
    BattleMap& b = *n.bm;
    Exec& ex = n.ex;
    const Agent::Stats s = b.getAgentStats(a_);

    while (!ex.loop_done) {
        if (ex.attacks <= 0) {
            // 5c.3: Haste's extra action is one more weapon attack, before any Action Surge.
            if (ex.segs.empty() && ex.swings > 0 && b.getAgentStats(a_).haste_action_available) {
                Agent::Stats hs = b.getAgentStats(a_);
                hs.haste_action_available = false;
                b.setAgentStats(a_, hs);
                Agent::Conditions hc = b.getAgentConditions(a_);
                hc.action_used = false;
                b.setAgentConditions(a_, hc);
                n.labels.push_back("haste_action");
                ex.attacks = 1;
                continue;
            }
            // C5: Action Surge, once a combat, after an Attack action that swung.
            if (ex.segs.empty() && ex.swings > 0 && s.hasClass(CharacterClass::Fighter) &&
                !b.getAgentConditions(a_).action_surge_used_this_combat &&
                resourceLeftF(b.getAgentStats(a_), "Action Surge") > 0) {
                spendResourceF(b, a_, "Action Surge");
                Agent::Conditions sc = b.getAgentConditions(a_);
                sc.action_used = false;
                sc.action_surge_used_this_combat = true;
                b.setAgentConditions(a_, sc);
                n.labels.push_back("action_surge");
                ex.attacks = std::max(1, b.getAgentStats(a_).num_attacks);
                continue;
            }
            int slot = 0, cnt = 0;
            if (!CombatEngine::npcNextSegment(b.getAgentWeapons(a_), ex.segs, slot, cnt)) { ex.loop_done = true; break; }
            ex.weapon = slot;
            ex.attacks = cnt;
            continue;
        }
        // W3a: this segment's target (a grapple bite's victim; a dropped target re-acquired).
        int tgt = ex.target;
        const WeaponSegmentStep st = e_.npcSegmentTarget(b, a_, policy_, ex.weapon, tgt);
        if (st == WeaponSegmentStep::SkipSegment) { ex.attacks = 0; continue; }
        if (st == WeaponSegmentStep::EndTurn) { ex.loop_done = true; break; }
        if (tgt != ex.target) {
            if (ex.cur_live && ex.target >= 0) {   // switched from a standing creature
                settle(n, ex.target, n.cur);
                n.cur = TgtDist::point(n.mass());
            }
            n.labels.push_back("target:" + std::to_string(tgt));
            ex.target = tgt;
            ex.cur_live = false;
        }
        // Step in with leftover movement if out of reach for this segment's weapon.
        if (!e_.npcInReachOf(b, a_, ex.target, ex.weapon)) {
            Cell dest{};
            if (e_.npcFindStrikeCell(b, a_, ex.target, ex.weapon, mt_, kite_, dest)) evMove(n, dest, "step_in");
            if (!e_.npcInReachOf(b, a_, ex.target, ex.weapon)) { ex.attacks = 0; continue; }
        }
        // Step 5b A3: the free buffs that ride on the Attack action.
        if (s.hasClass(CharacterClass::Paladin) && resourceLeftF(s, "Channel Oath") > 0 &&
            ((s.paladin_oath == OathOfDevotionPath && s.sacred_weapon_turns <= 0) ||
             s.paladin_oath == OathOfVengeancePath))
            unmodelled_.insert("Sacred Weapon / Vow of Enmity on the Attack action");
        // Step 5c.3: War Magic turns the first swing into a cantrip.
        if (ex.swings == 0 && e_.canUseWarMagic(b, a_)) unmodelled_.insert("War Magic");
        // C3: Reckless Attack, and Brutal Strike declared on the first Reckless swing.
        if (const NpcRecklessChoice rc = e_.npcDecideReckless(b, a_, ex.weapon); rc.applies) {
            Agent::Conditions c = b.getAgentConditions(a_);
            std::string tag;
            if (!c.reckless_attack) { c.reckless_attack = true; tag += "r"; }
            if (rc.declare_brutal && !c.brutal_strike_declared) { c.brutal_strike_declared = true; tag += "b"; }
            b.setAgentConditions(a_, c);
            if (!tag.empty()) n.labels.push_back("_reckless:" + tag);
        }
        // The swing.
        ++ex.swings;
        --ex.attacks;
        std::vector<Path> outs;
        swing(n, ex.target, ex.weapon, outs, true);
        const int t = ex.target;
        for (Path& p : outs) {
            Node c;
            c.bm = std::move(p.bm);
            c.ex = ex;
            c.ex.one_shots_spent = true;
            c.ex.maneuver_used = p.maneuver_used;
            c.ex.cur_live = !p.dropped;
            c.labels = n.labels;
            c.labels.insert(c.labels.end(), p.labels.begin(), p.labels.end());
            c.settled = n.settled;
            const double cm = p.dist.mass(), nm = n.mass();
            for (auto& [i, d] : c.settled) d.scale(cm / std::max(nm, kEps));
            if (p.dropped) {
                settle(c, t, p.dist);
                evDropped(*c.bm, t);
                c.labels.push_back("drop:" + std::to_string(t));
                c.cur = TgtDist::point(cm);
            } else {
                c.cur = std::move(p.dist);
            }
            insert(std::move(c), next);
        }
        return;
    }

    // After the loop: Horde Breaker (Hunter L3), always taken when a valid target exists; the weakest
    // valid creature first. No rider pass follows it.
    if (!ex.hb_done) {
        ex.hb_done = true;
        const std::vector<int> hb = e_.hordeBreakerTargets(b, a_);
        if (!hb.empty()) {
            int pick = hb.front();
            for (int j : hb)
                if (b.getAgentStats(j).hp_cur < b.getAgentStats(pick).hp_cur) pick = j;
            Agent::Conditions hc = b.getAgentConditions(a_);
            const int w = hc.horde_breaker_weapon;
            hc.horde_breaker_used = true;
            hc.horde_breaker_available = false;
            b.setAgentConditions(a_, hc);
            n.labels.push_back("horde_breaker:" + std::to_string(pick));
            if (ex.cur_live && ex.target >= 0) settle(n, ex.target, n.cur);
            n.cur = TgtDist::point(n.mass());
            ex.target = pick;
            ex.cur_live = true;
            ++ex.swings;
            std::vector<Path> outs;
            swing(n, pick, w, outs, false);
            for (Path& p : outs) {
                Node c;
                c.bm = std::move(p.bm);
                c.ex = ex;
                c.labels = n.labels;
                c.labels.insert(c.labels.end(), p.labels.begin(), p.labels.end());
                c.settled = n.settled;
                const double cm = p.dist.mass(), nm = n.mass();
                for (auto& [i, d] : c.settled) d.scale(cm / std::max(nm, kEps));
                if (p.dropped) c.labels.push_back("drop:" + std::to_string(pick));
                c.ex.cur_live = true;
                c.cur = std::move(p.dist);
                finish(std::move(c));
            }
            return;
        }
    }
    finish(std::move(n));
}

TurnForecast TurnForecaster::run(TurnForecast f)
{
    const Agent::Stats s = root_.getAgentStats(a_);
    // The turn steps outside the swing loop that this DP doesn't take (T8).
    if (s.hasClass(CharacterClass::Monk)) unmodelled_.insert("the Monk's Bonus Action (Flurry, Martial Arts)");
    if (s.hasClass(CharacterClass::Ranger) && s.ranger_subclass == GloomStalkerPath && s.classLevel(CharacterClass::Ranger) >= 3)
        unmodelled_.insert("Dreadful Strike / Sudden Strike");
    if (e_.primalCompanionOf(root_, a_) >= 0) unmodelled_.insert("Beast Master strikes");
    if (s.giantAncestry() != GiantAncestry::None) unmodelled_.insert("Giant Ancestry");
    if (s.hasFeat("Shield Master")) unmodelled_.insert("Shield Bash");
    if (s.hasFeat("Charger")) unmodelled_.insert("Charger");
    // npcSpareBonusAction's attacks and damage (Healing Light and Bardic Inspiration deal none).
    if (e_.canWarPriest(root_, a_)) unmodelled_.insert("War Priest (the spare Bonus Action)");
    if (s.hasClass(CharacterClass::Rogue) && s.rogue_subclass == SoulknifePath)
        unmodelled_.insert("the second Psychic Blade (the spare Bonus Action)");
    if (s.hasClass(CharacterClass::Warlock) && s.warlock_subclass == GreatOldOnePath)
        unmodelled_.insert("Clairvoyant Combatant (the spare Bonus Action)");

    const WeaponTurnPlan plan = e_.buildWeaponTurnPlan(root_, a_, policy_);
    for (const auto& u : plan.unmodelled) unmodelled_.insert(u);
    mt_   = plan.move_type;
    kite_ = plan.kite;
    if (plan.kind == WeaponTurnPlanKind::NoTarget)    { f.kind = "no_target"; f.valid = true; }
    if (plan.kind == WeaponTurnPlanKind::ConcealCast) { f.kind = "conceal_cast"; f.valid = true; }
    if (plan.kind == WeaponTurnPlanKind::Attack && plan.approach.kind == WeaponApproachKind::NoReach) {
        f.kind = "no_reach"; f.valid = true;
    }
    if (f.valid) {
        f.branches.push_back(TurnBranch{1.0, {}, {}});
        f.unmodelled.assign(unmodelled_.begin(), unmodelled_.end());
        return f;
    }
    f.kind = "weapon";
    f.valid = true;

    // The approach (npcPlanWeaponApproach): move, retarget, or a Bonus-Action Dash first.
    Node root;
    root.bm = cloneOf(root_);
    root.cur = TgtDist::point(1.0);
    Exec& ex = root.ex;
    ex.target = plan.pick.target_idx;
    ex.weapon = plan.pick.weapon_idx;
    ex.segs   = plan.pick.pending_segments;
    ex.attacks = plan.pick.attacks;
    const WeaponApproachPlan& ap = plan.approach;
    switch (ap.kind) {
    case WeaponApproachKind::SwingInPlace:
        break;
    case WeaponApproachKind::MoveThenSwing:
        if (ap.move) evMove(root, ap.dest, "move");
        break;
    case WeaponApproachKind::Retarget:
        ex.target = ap.target_idx;
        root.labels.push_back("retarget:" + std::to_string(ap.target_idx));
        if (ap.move) evMove(root, ap.dest, "move");
        break;
    case WeaponApproachKind::BonusDash: {
        root.bm->applyDash(a_);
        spendBonusActionF(*root.bm, a_);
        root.labels.push_back("bonus_dash");
        ex.target = ap.target_idx;
        Cell d{};
        if (e_.npcFindStrikeCell(*root.bm, a_, ex.target, ex.weapon, mt_, kite_, d)) evMove(root, d, "move");
        else ex.loop_done = ex.hb_done = true;   // the Dash bought nothing after all: no Attack action
        break;
    }
    case WeaponApproachKind::NoReach:
        break;
    }

    std::map<std::string, Node> frontier;
    insert(std::move(root), frontier);
    while (!frontier.empty()) {
        // The least-advanced node first, so every node that can merge with it already has.
        auto it = std::min_element(frontier.begin(), frontier.end(), [](const auto& x, const auto& y) {
            return x.second.ex.swings < y.second.ex.swings;
        });
        Node n = std::move(it->second);
        frontier.erase(it);
        step(std::move(n), frontier);
    }

    // ── Outputs (T7) ──
    std::map<std::string, std::size_t> leaf_at;
    std::vector<Node> leaves;
    for (Node& l : leaves_) {
        // A branch is what W4 can see: leaves that differ only in bookkeeping (a Vex mark, a
        // once-a-turn flag) are one branch.
        std::erase_if(l.labels, [](const std::string& lab) { return lab.empty() || lab[0] == '_'; });
        const std::string k = joinLabels(l.labels);
        auto it = leaf_at.find(k);
        if (it == leaf_at.end()) { leaf_at.emplace(k, leaves.size()); leaves.push_back(std::move(l)); continue; }
        Node& m = leaves[it->second];
        const double mm = m.mass(), nm = l.mass();
        std::set<int> keys;
        for (const auto& [i, d] : m.settled) keys.insert(i);
        for (const auto& [i, d] : l.settled) keys.insert(i);
        for (int i : keys) {
            TgtDist a = m.settled.count(i) ? m.settled[i] : TgtDist::point(mm);
            a.add(l.settled.count(i) ? l.settled[i] : TgtDist::point(nm));
            m.settled[i] = a;
        }
        m.cur.add(l.cur);
    }
    std::set<int> touched;
    for (const Node& l : leaves)
        for (const auto& [i, d] : l.settled) touched.insert(i);
    double total = 0.0;
    for (const Node& l : leaves) total += l.mass();
    // P(the turn spends it): every visible event but drops, moves and target changes; a smite keeps
    // its slot level in the name.
    auto resourceName = [](const std::string& lab) -> std::string {
        const std::string head = lab.substr(0, lab.find(':'));
        for (const char* skip : {"move", "step_in", "target", "retarget", "drop"})
            if (head == skip) return {};
        return (head == "divine_smite" || head == "eldritch_smite") ? lab : head;
    };
    std::map<std::string, double> res;
    for (const Node& l : leaves) {
        TurnBranch br;
        br.p = l.mass() / std::max(total, kEps);
        std::set<std::string> seen;
        for (const auto& lab : l.labels) {
            if (lab.empty() || lab[0] == '_') continue;
            br.events.push_back(lab);
            if (const std::string name = resourceName(lab); !name.empty() && seen.insert(name).second) res[name] += br.p;
        }
        for (const auto& [i, d] : l.settled) {
            const Pool& pl = pool(i);
            DamagePmf hp(static_cast<std::size_t>(std::max(0, pl.hp)) + 1, 0.0);
            const double m = std::max(d.mass(), kEps);
            for (std::size_t D = 0; D < d.size(); ++D)
                hp[static_cast<std::size_t>(pl.hpAfter(static_cast<int>(D)))] += (d.held[D] + d.broken[D]) / m;
            br.hp.emplace_back(i, std::move(hp));
        }
        f.branches.push_back(std::move(br));
    }
    std::sort(f.branches.begin(), f.branches.end(), [](const TurnBranch& x, const TurnBranch& y) { return x.p > y.p; });
    for (const auto& [name, p] : res) f.resources.emplace_back(name, p);

    for (int i : touched) {
        TurnCreatureForecast c;
        c.idx = i;
        const Pool& pl = pool(i);
        TgtDist sum;
        for (const Node& l : leaves) {
            auto it = l.settled.find(i);
            sum.add(it != l.settled.end() ? it->second : TgtDist::point(l.mass()));
        }
        sum.scale(1.0 / std::max(total, kEps));
        c.damage.assign(sum.size(), 0.0);
        c.hp.assign(static_cast<std::size_t>(std::max(0, pl.hp)) + 1, 0.0);
        for (std::size_t D = 0; D < sum.size(); ++D) {
            const double p = sum.held[D] + sum.broken[D];
            c.damage[D] += p;
            c.hp[static_cast<std::size_t>(pl.hpAfter(static_cast<int>(D)))] += p;
            c.p_concentration_break += sum.broken[D];
            if (static_cast<int>(D) >= pl.total()) c.p_drop += p;
        }
        while (c.damage.size() > 1 && c.damage.back() <= 1e-18) c.damage.pop_back();
        f.creatures.push_back(std::move(c));
    }
    f.expected_swings = swing_mass_;
    f.unmodelled.assign(unmodelled_.begin(), unmodelled_.end());
    return f;
}

TurnForecast CombatEngine::forecastTurn(const BattleMap& bm, int agent_idx,
                                        std::optional<NpcAutomationStrategy> strategy, int forced_target) const
{
    TurnForecast f;
    const auto& agents = bm.placedAgents();
    const int n = static_cast<int>(agents.size());
    if (agent_idx < 0 || agent_idx >= n) return f;
    const PlacedAgent& self = agents[static_cast<std::size_t>(agent_idx)];
    const Agent::Conditions cond = bm.getAgentConditions(agent_idx);
    if (self.removed_from_play || self.on_deck || bm.getAgentStats(agent_idx).hp_cur <= 0 || cond.dead ||
        cond.unconscious) {
        f.valid = true;
        f.kind = "cannot_act";
        f.branches.push_back(TurnBranch{1.0, {}, {}});
        return f;
    }
    bool macro = false;
    if (!strategy) {
        const NpcDecision d = npcDecide(bm, agent_idx);
        strategy = d.strategy;
        macro = d.has_macro && (d.strategy == NpcAutomationStrategy::Policy || d.macro.kind == NpcMacroKind::Buff);
    }
    static const char* kNames[] = {"Simple", "PreferTargetCaster", "PreferAOE", "PreferRange", "PreferHide",
                                   "NoOp", "PreferControl", "PreferHeal", "PreferSupport", "Policy",
                                   "PreferBlast"};
    const int si = static_cast<int>(*strategy);
    f.strategy = (si >= 0 && si <= 10) ? kNames[si] : std::to_string(si);
    NpcStrategyPolicy pol;
    if (macro || npcFreshTurnRoute(bm, agent_idx, *strategy, pol) != NpcTurnRoute::Weapon) {
        f.valid = true;
        f.kind = "not_weapon_turn";
        f.unmodelled.emplace_back(macro ? "a macro-action turn" : "a spell, area or no-op turn (W3b3)");
        f.branches.push_back(TurnBranch{1.0, {}, {}});
        return f;
    }
    pol.forced_target = forced_target;
    TurnForecaster dp(*this, bm, agent_idx, pol);
    return dp.run(std::move(f));
}

}  // namespace rpg
