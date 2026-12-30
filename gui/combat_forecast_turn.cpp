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
//  W3b3a: the conditions the riders apply branch on their saves (U1-U5): Prone, Stunned, Frightened,
//  pushed, banished; Goading, Distracting, Disarming and Brutal Strike's debuffs are written on the
//  copy but not valued (T8).
//
//  W3b3b: after the Attack action and Horde Breaker, the Monk's Bonus Action (U6: Flurry of Blows,
//  Hand of Healing, Martial Arts, through npcDecideMonkBonusAction), then the spare Bonus Action (U7:
//  Healing Light, Clairvoyant Combatant, War Priest, the second Psychic Blade, through
//  npcDecideSpareBonusAction). Their strikes are swings with the riders the executor spends on them.
//  The one-spell turn (W3b3c) is combat_forecast_spell.cpp; its weapon fallback comes back here.
//  Not here (`unmodelled`): reactions and the move's Opportunity Attacks
//  (T2, W4), and the turn steps listed below.
// ─────────────────────────────────────────────────────────────────────────────

#include "combat.hpp"
#include "combat_internal.hpp"
#include "rules.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <tuple>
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

// The condition events (W3b3a, U3): `<name>:<idx>`, per creature in T7's outputs.
bool isConditionLabel(const std::string& head)
{
    for (const char* c : {"prone", "stunned", "stun_saved", "frightened", "pushed", "banished", "goaded",
                          "distracted", "disarmed", "hamstrung", "staggered", "sundered", "legendary_resistance"})
        if (head == c) return true;
    return false;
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
        // W3b3b: the Bonus Action after the loop. ba_stage 0: the Monk's not yet decided; 1: its
        // strikes running (ba_kind, ba_strikes left); 2: the spare Bonus Action next; 3: done.
        int  ba_stage = 0, ba_kind = 0, ba_strikes = 0;
        int  ba_target   = -1;          // the executor's st.target_idx when the loop ended
        bool ba_attacked = false;       // the Attack action swung (Martial Arts needs it)
        int  last_attacked = -1;        // the creature last attacked (Clairvoyant Combatant's pick)
    };
    enum class SwingMode { Action, HordeBreaker, Flurry, MartialArts, BonusAttack };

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
                        (n.ex.cur_live ? "1" : "0") + "," + std::to_string(n.ex.ba_stage) + "," +
                        std::to_string(n.ex.ba_kind) + "," + std::to_string(n.ex.ba_strikes) + "," +
                        std::to_string(n.ex.ba_target) + (n.ex.ba_attacked ? "1" : "0") + "," +
                        std::to_string(n.ex.last_attacked) + "|";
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
        c.hurl_through_hell_available = o.hurl_through_hell;
        b.setAgentConditions(a_, c);
    }
    void clearOffers(BattleMap& b) const {
        Agent::Conditions c = b.getAgentConditions(a_);
        c.brutal_strike_available = c.cunning_strike_available = c.psionic_strike_available = false;
        c.stunning_strike_available = c.hand_of_harm_available = c.divine_smite_available = false;
        c.eldritch_smite_available = c.lifedrinker_available = c.maneuver_available = false;
        c.hurl_through_hell_available = false;
        b.setAgentConditions(a_, c);
    }

    // ── W3b3a: the conditions the riders apply (U3), each a hand copy of its applier's bookkeeping ──
    Path fork(const Path& q, double k) const {
        Path p;
        p.bm = cloneOf(*q.bm);
        p.labels = q.labels;
        p.dist = q.dist.scaled(k);
        p.maneuver_used = q.maneuver_used;
        p.dropped = q.dropped;
        return p;
    }
    static std::string on(const char* what, int t) { return std::string(what) + ":" + std::to_string(t); }
    // The event ends the target's concentration (Incapacitated): its held mass moves to broken.
    void endConcentration(Path& p, int t) {
        if (!pool(t).concentrating) return;
        for (std::size_t D = 0; D < p.dist.size(); ++D) { p.dist.broken[D] += p.dist.held[D]; p.dist.held[D] = 0.0; }
    }
    // setProne: not when immune, in gaseous form, or already down.
    static bool evProne(BattleMap& b, int t) {
        Agent::Conditions c = b.getAgentConditions(t);
        if (b.getAgentStats(t).immuneToCondition("Prone") || c.gaseous_form || c.prone) return false;
        c.prone = true;
        b.setAgentConditions(t, c);
        return true;
    }
    // applyIncapacitated's board side: no speed left, concentration gone (the grapples it holds are
    // not released on the copy).
    static void evIncapacitated(BattleMap& b, int t) {
        Agent::Conditions c = b.getAgentConditions(t);
        c.incapacitated = true; c.concentrating = false;
        b.setAgentConditions(t, c);
        Agent::Stats s = b.getAgentStats(t);
        s.speed_walk_remaining = s.speed_fly_remaining = s.speed_swim_remaining = s.speed_burrow_remaining = 0;
        b.setAgentStats(t, s);
    }
    void evStunned(Path& p, int t) {
        evIncapacitated(*p.bm, t);
        Agent::Conditions c = p.bm->getAgentConditions(t);
        c.stunned = true;
        p.bm->setAgentConditions(t, c);
        endConcentration(p, t);
        p.labels.push_back(on("stunned", t));
    }
    void evBanished(Path& p, int t) {
        evIncapacitated(*p.bm, t);
        Agent::Conditions c = p.bm->getAgentConditions(t);
        c.untouchable = true;
        p.bm->setAgentConditions(t, c);
        endConcentration(p, t);
        p.labels.push_back(on("banished", t));
    }
    void evPushed(Path& p, int t, int feet) {
        const Cell from = p.bm->placedAgents()[static_cast<std::size_t>(a_)].origin;
        if (p.bm->forceMoveAgent(t, from, feet) > 0) p.labels.push_back(on("pushed", t));
    }
    // A fixed-DC save on `q` (U1, U2): the saved and failed parts, each on its own copy, handed to
    // on_save / on_fail. A failure with a Legendary Resistance left becomes a success that spends it.
    template <class OnFail, class OnSave>
    void saveBranch(const Path& q, int saver, const FixedSaveSpec& sp, OnFail&& on_fail, OnSave&& on_save) {
        const double pf = sp.valid ? forecast::pFixedSaveFails(sp) : 0.0;
        if (pf < 1.0 - kEps) on_save(fork(q, 1.0 - pf));
        if (pf <= kEps) return;
        Path f = fork(q, pf);
        if (sp.legendary) {
            Agent::Stats st = f.bm->getAgentStats(saver);
            st.legendary_resistance_current -= 1;
            f.bm->setAgentStats(saver, st);
            f.labels.push_back(on("legendary_resistance", saver));
            on_save(std::move(f));
        } else {
            on_fail(std::move(f));
        }
    }
    // The maneuver's effect (applyManeuverEffect, after its die): pushes into `out`.
    void maneuverEffect(Path&& q, int t, int kind, std::vector<Path>& out);
    void brutalEffects(Path& q, int t, const std::vector<int>& effects);

    // Stunning Strike's CON save (applyStunningStrike, after its Focus Point): Stunned, else slowed
    // and exposed. Hand of Harm's dice and bookkeeping on `q` (empty: it doesn't fire).
    void stunningSave(Path&& x, int t, std::vector<Path>& next);
    DamagePmf handOfHarm(Path& q, int t, bool crit);

    // ── One swing ────────────────────────────────────────────────────────────
    void swing(const Node& n, int t, int w, std::vector<Path>& out, SwingMode mode);
    // W3b3b: a Flurry or Martial Arts hit's riders, as executeFlurryOfBlows / npcMonkBonusAction spend them.
    void bonusHitRiders(Path p, int t, bool crit, const AttackOfferSpec& offers, SwingMode mode,
                        std::vector<Path>& out);
    void hitPipeline(Path p, int t, bool crit, const AttackOfferSpec& offers, bool sneak, const Weapon& w,
                     std::vector<Path>& out);
    void afterChunk(Path& p, const DamagePmf& chunk, int t, int damager, std::vector<Path>& out);

    // ── The executor ─────────────────────────────────────────────────────────
    void step(Node n, std::map<std::string, Node>& next);
    // A swing's (or a rider step's) outcomes as `n`'s children at `t`.
    void spawn(const Node& n, std::vector<Path>& outs, int t, std::map<std::string, Node>& next);
    Node forkNode(const Node& n, const TgtDist& cur) const;
    void focusOn(Node& n, int t, const std::string& label);
    void monkBonus(Node n, std::map<std::string, Node>& next);
    void monkBonusEnd(Node n, std::map<std::string, Node>& next);
    void spareBonus(Node n, std::map<std::string, Node>& next);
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

// W3b3a: one maneuver's effect, as applyManeuverEffect makes it after the die (the target is up).
void TurnForecaster::maneuverEffect(Path&& q, int t, int kind, std::vector<Path>& out)
{
    static constexpr const char* kName[] = {"trip", "menacing", "pushing", "goading", "distracting", "disarming"};
    q.labels.push_back(std::string("maneuver:") + kName[kind]);
    const int dc = CombatEngine::maneuverSaveDc(q.bm->getAgentStats(a_));
    auto keep = [&](Path&& x) { out.push_back(std::move(x)); };
    switch (kind) {
    case 0:   // Trip: STR save or Prone
    case 5:   // Disarming: STR save or disarmed
        saveBranch(q, t, e_.buildFixedSaveSpec(*q.bm, t, SaveStr, dc, FixedSaveRoller::Plain),
                   [&](Path&& f) {
                       if (kind == 0) {
                           if (evProne(*f.bm, t)) f.labels.push_back(on("prone", t));
                       } else {
                           Agent::Conditions c = f.bm->getAgentConditions(t);
                           c.disarmed = true; c.disarmed_by = a_;
                           f.bm->setAgentConditions(t, c);
                           f.labels.push_back(on("disarmed", t));
                           unmodelled_.insert("Disarming: applied, not valued");
                       }
                       out.push_back(std::move(f));
                   }, keep);
        return;
    case 1:   // Menacing: WIS save (Advantage vs Frightened) or Frightened
        saveBranch(q, t, e_.buildFixedSaveSpec(*q.bm, t, SaveWis, dc, FixedSaveRoller::Menacing),
                   [&](Path&& f) {
                       if (!e_.hasAuraOfCourage(*f.bm, t) && !f.bm->getAgentStats(t).immuneToCondition("Frightened")) {
                           Agent::Conditions c = f.bm->getAgentConditions(t);
                           c.frightened = true;
                           f.bm->setAgentConditions(t, c);
                           f.labels.push_back(on("frightened", t));
                           unmodelled_.insert("Frightened's dropped weapons");
                       }
                       out.push_back(std::move(f));
                   }, keep);
        return;
    case 2:   // Pushing: 15 ft, Large or smaller (the options already require it)
        evPushed(q, t, 15);
        out.push_back(std::move(q));
        return;
    case 3:   // Goading: WIS save or Disadvantage attacking anyone else
        saveBranch(q, t, e_.buildFixedSaveSpec(*q.bm, t, SaveWis, dc, FixedSaveRoller::Plain),
                   [&](Path&& f) {
                       Agent::Conditions c = f.bm->getAgentConditions(t);
                       c.goaded_by = a_;
                       f.bm->setAgentConditions(t, c);
                       f.labels.push_back(on("goaded", t));
                       unmodelled_.insert("Goading: applied, not valued");
                       out.push_back(std::move(f));
                   }, keep);
        return;
    default: {   // Distracting: no save
        Agent::Conditions c = q.bm->getAgentConditions(t);
        c.distracted_by = a_;
        q.bm->setAgentConditions(t, c);
        q.labels.push_back(on("distracted", t));
        unmodelled_.insert("Distracting Strike: applied, not valued");
        out.push_back(std::move(q));
        return;
    }
    }
}

// W3b3a: Brutal Strike's effects (applyBrutalStrikeEffect), no save.
void TurnForecaster::brutalEffects(Path& q, int t, const std::vector<int>& effects)
{
    for (int e : effects) {
        if (e == 0) { evPushed(q, t, 15); continue; }
        Agent::Conditions c = q.bm->getAgentConditions(t);
        if (e == 1) { c.hamstrung = true; q.labels.push_back(on("hamstrung", t)); }
        if (e == 2) { c.staggered_next_save = true; q.labels.push_back(on("staggered", t)); }
        if (e == 3) { c.sundering_target_idx = a_; q.labels.push_back(on("sundered", t)); }
        q.bm->setAgentConditions(t, c);
    }
    unmodelled_.insert("Brutal Strike's Hamstring / Staggering / Sundering: applied, not valued");
}

void TurnForecaster::stunningSave(Path&& x, int t, std::vector<Path>& next)
{
    const int dc = rules::spellSaveDcFromAbility(x.bm->getAgentStats(a_), SaveWis);
    saveBranch(x, t, e_.buildFixedSaveSpec(*x.bm, t, SaveCon, dc, FixedSaveRoller::Plain),
               [&](Path&& f) { evStunned(f, t); next.push_back(std::move(f)); },
               [&](Path&& sv) {
                   Agent::Conditions c = sv.bm->getAgentConditions(t);
                   c.stunning_strike_slowed = c.stunning_strike_exposed = true;
                   sv.bm->setAgentConditions(t, c);
                   sv.labels.push_back(on("stun_saved", t));
                   next.push_back(std::move(sv));
               });
}

// applyHandOfHarmEffect's gates (free from L11, once per target), its dice and bookkeeping.
DamagePmf TurnForecaster::handOfHarm(Path& q, int t, bool crit)
{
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
}

// npcAfterSwing on a hit, in its order: maneuver, Brutal Strike, Sneak Attack, Psionic Strike,
// Stunning Strike, Hand of Harm, Divine Smite, Eldritch Smite, Lifedrinker, Hurl Through Hell; then
// the after-hit steps the executor takes (Shield Bash).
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
    // what it spends on the path's board; `post`, if set, takes the part the chunk left standing and
    // hands on what follows (the rider's effect, which may branch).
    using Post = std::function<void(Path&&, std::vector<Path>&)>;
    auto run = [&](auto&& stage) {
        std::vector<Path> next;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            int damager = -1;
            Post post;
            const DamagePmf chunk = stage(q, damager, post);
            if (!chunk.empty()) afterChunk(q, chunk, t, damager, out);
            if (q.dist.mass() <= kEps) continue;
            if (post) post(std::move(q), next);
            else      next.push_back(std::move(q));
        }
        live = std::move(next);
    };

    // C4: an on-hit maneuver, picked uniformly among the options (U4). The snapshot is the board
    // before any rider; the die comes first, and the effect only on a target it left standing.
    run([&](Path& q, int& damager, Post& post) -> DamagePmf {
        const Agent::Stats s = q.bm->getAgentStats(a_);
        NpcSwingSnapshot sn;
        sn.c0 = q.bm->getAgentConditions(a_);
        sn.s0 = s;
        sn.target_up = true;
        sn.turn_state = true;
        sn.maneuver_done = q.maneuver_used;
        sn.dice_left = resourceLeftF(s, "Superiority Dice") > 0;
        const std::vector<int> opts = e_.npcManeuverOptions(*q.bm, a_, t, sn);
        if (opts.empty()) return {};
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
        damager = a_;
        post = [this, t, opts](Path&& x, std::vector<Path>& next) {
            const double k = 1.0 / static_cast<double>(opts.size());
            for (std::size_t i = 0; i < opts.size(); ++i) {
                Path y = (i + 1 == opts.size()) ? std::move(x) : fork(x, 1.0);
                y.dist.scale(k);
                maneuverEffect(std::move(y), t, opts[i], next);
            }
        };
        return c;
    });
    // C3: Brutal Strike's dice, then its effects at random (U4): one of those known, or at L17 two
    // different ones (each unordered pair 2 / (k (k - 1))). The effects land whatever the dice did.
    run([&](Path& q, int&, Post& post) -> DamagePmf {
        const NpcBrutalStrikeChoice bs = e_.npcDecideBrutalStrike(*q.bm, a_, t);
        if (!bs.take) return {};
        q.labels.push_back("brutal_strike");
        const DamagePmf c = forecast::pmfRiderDice(e_.buildBrutalStrikeDice(*q.bm, a_), crit);
        // The effects a downed target takes change no later swing; only the standing part gets them.
        post = [this, t, bs](Path&& x, std::vector<Path>& next) {
            std::vector<std::vector<int>> sets;
            const std::size_t k = bs.known.size();
            if (bs.want >= 2 && k >= 2) {
                for (std::size_t i = 0; i < k; ++i)
                    for (std::size_t j = i + 1; j < k; ++j) sets.push_back({bs.known[i], bs.known[j]});
            } else {
                for (int e : bs.known) sets.push_back({e});
            }
            if (sets.empty()) { next.push_back(std::move(x)); return; }
            const double wgt = 1.0 / static_cast<double>(sets.size());
            for (std::size_t i = 0; i < sets.size(); ++i) {
                Path y = (i + 1 == sets.size()) ? std::move(x) : fork(x, 1.0);
                y.dist.scale(wgt);
                brutalEffects(y, t, sets[i]);
                next.push_back(std::move(y));
            }
        };
        return c;
    });
    // W3.0: Sneak Attack, the dice only; no concentration check (applyCunningStrikeEffect makes none).
    run([&](Path& q, int&, Post&) -> DamagePmf {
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
    run([&](Path& q, int&, Post&) -> DamagePmf {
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
    // Stunning Strike: the Focus Point, then the CON save (applyStunningStrike): Stunned on a failure,
    // the slowed-and-exposed state on a success.
    run([&](Path& q, int&, Post& post) -> DamagePmf {
        if (!e_.npcDecideStunningStrike(*q.bm, a_, t)) return {};
        if (resourceLeftF(q.bm->getAgentStats(a_), "Focus Points") <= 0) return {};
        spendResourceF(*q.bm, a_, "Focus Points");
        Agent::Conditions ac = q.bm->getAgentConditions(a_);
        ac.stunning_strike_used = true; ac.stunning_strike_available = false;
        q.bm->setAgentConditions(a_, ac);
        q.labels.push_back("stunning_strike");
        post = [this, t](Path&& x, std::vector<Path>& next) { stunningSave(std::move(x), t, next); };
        return {};
    });
    // Hand of Harm.
    run([&](Path& q, int&, Post&) -> DamagePmf {
        if (!e_.npcDecideHandOfHarm(*q.bm, a_, t)) return {};
        return handOfHarm(q, t, crit);
    });
    // C7: Divine Smite (lowest slot; highest on a crit), then Glory's Inspiring Smite.
    run([&](Path& q, int&, Post&) -> DamagePmf {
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

    // A rule that reads the target's HP (would the average drop it? is it the biggest?) splits the
    // path by D: `decide` gives each D's choice (0: none) with the board set to that D's HP.
    auto splitByD = [&](Path& q, auto&& decide, std::vector<int>& choiceOf) {
        const Pool& pl = pool(t);
        choiceOf.assign(q.dist.size(), 0);
        const Agent::Stats ts0 = q.bm->getAgentStats(t);
        for (std::size_t D = 0; D < q.dist.size(); ++D) {
            if (q.dist.held[D] + q.dist.broken[D] <= 0.0) continue;
            Agent::Stats ts = ts0;
            ts.hp_cur = pl.hpAfter(static_cast<int>(D)); ts.temp_hp = pl.tempAfter(static_cast<int>(D));
            q.bm->setAgentStats(t, ts);
            choiceOf[D] = decide();
        }
        q.bm->setAgentStats(t, ts0);
    };

    // B5 P1: Eldritch Smite, then its Prone (Huge or smaller, no save) on a target it left up.
    {
        std::vector<Path> next;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            std::vector<int> slotOf;
            splitByD(q, [&] { return e_.npcDecideEldritchSmiteSlot(*q.bm, a_, t, r); }, slotOf);
            const bool any = std::any_of(slotOf.begin(), slotOf.end(), [](int v) { return v > 0; });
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
            Path take = fork(q, 1.0);
            take.dist = mask(q.dist, [&](int D) { return slotOf[static_cast<std::size_t>(D)] > 0; });
            q.dist    = mask(q.dist, [&](int D) { return slotOf[static_cast<std::size_t>(D)] == 0; });
            if (q.dist.mass() > kEps) next.push_back(std::move(q));   // the part that keeps its slot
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
            afterChunk(take, c, t, -1, out);
            if (take.dist.mass() <= kEps) continue;
            if (take.bm->placedAgents()[static_cast<std::size_t>(t)].agent->getSize() <= 3 && evProne(*take.bm, t))
                take.labels.push_back(on("prone", t));
            next.push_back(std::move(take));
        }
        live = std::move(next);
    }
    // BT2 Lifedrinker (the heal is the attacker's; it changes no later swing).
    run([&](Path& q, int&, Post&) -> DamagePmf {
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
    // B5 P3: Hurl Through Hell (the rule reads the target's HP: split by D). The try spends the turn's
    // chance; a failed CHA save spends the use (else a Pact slot), deals 8d10 Psychic (none to a
    // Fiend), and banishes a target it left up.
    {
        std::vector<Path> next;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            std::vector<int> tryOf;
            splitByD(q, [&] { return e_.npcDecideHurlThroughHell(*q.bm, a_, t, r) ? 1 : 0; }, tryOf);
            if (std::none_of(tryOf.begin(), tryOf.end(), [](int v) { return v > 0; })) {
                next.push_back(std::move(q));
                continue;
            }
            Path go = fork(q, 1.0);
            go.dist = mask(q.dist, [&](int D) { return tryOf[static_cast<std::size_t>(D)] > 0; });
            q.dist  = mask(q.dist, [&](int D) { return tryOf[static_cast<std::size_t>(D)] == 0; });
            if (q.dist.mass() > kEps) next.push_back(std::move(q));
            Agent::Conditions wc = go.bm->getAgentConditions(a_);
            wc.hurl_through_hell_available = false;
            wc.hurl_through_hell_turn = e_.ctx_.turnCounter_;
            go.bm->setAgentConditions(a_, wc);
            go.labels.push_back("hurl_through_hell");
            const int dc = rules::spellSaveDcFromAbility(go.bm->getAgentStats(a_), SaveCha);
            saveBranch(go, t, e_.buildFixedSaveSpec(*go.bm, t, SaveCha, dc, FixedSaveRoller::Fixed),
                       [&](Path&& f) {
                           Agent::Stats ws = f.bm->getAgentStats(a_);
                           if (Resource* use = ws.getResource("Hurl Through Hell"); use && use->current > 0) {
                               use->spend(1);
                           } else {
                               const int psl = ws.pact_slot_level();
                               ws.spell_slots_remaining[static_cast<std::size_t>(psl - 1)] -= 1;
                           }
                           f.bm->setAgentStats(a_, ws);
                           f.labels.push_back("hurl_through_hell:landed");
                           const Agent::Stats ts = f.bm->getAgentStats(t);
                           const DamagePmf dmg = ts.is_fiend ? DamagePmf{1.0}
                               : forecast::pmfScale(forecast::pmfDice(8, 10),
                                                    ts.magic_damage_multipliers[static_cast<std::size_t>(Psychic)]);
                           afterChunk(f, dmg, t, -1, out);
                           if (f.dist.mass() <= kEps) return;
                           evBanished(f, t);
                           next.push_back(std::move(f));
                       },
                       [&](Path&& sv) { next.push_back(std::move(sv)); });
        }
        live = std::move(next);
    }

    // The executor's after-hit steps (gloomAfterHit): Giant Ancestry (unmodelled), then Shield Bash
    // (U5): always Prone, a STR save, skipped on an already-Prone target; Charger (unmodelled).
    if (offers.shield_bash) {
        std::vector<Path> next;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            if (q.bm->getAgentConditions(a_).shield_bash_used || q.bm->getAgentConditions(t).prone) {
                next.push_back(std::move(q));
                continue;
            }
            Agent::Conditions ac = q.bm->getAgentConditions(a_);
            ac.shield_bash_used = true; ac.shield_bash_available = false; ac.shield_bash_target = -1;
            q.bm->setAgentConditions(a_, ac);
            q.labels.push_back("shield_bash");
            const int dc = CombatEngine::shieldBashSaveDc(q.bm->getAgentStats(a_));
            saveBranch(q, t, e_.buildFixedSaveSpec(*q.bm, t, SaveStr, dc, FixedSaveRoller::Fixed),
                       [&](Path&& f) {
                           if (evProne(*f.bm, t)) f.labels.push_back(on("prone", t));
                           next.push_back(std::move(f));
                       },
                       [&](Path&& sv) { next.push_back(std::move(sv)); });
        }
        live = std::move(next);
    }

    for (Path& q : live) {
        clearOffers(*q.bm);
        out.push_back(std::move(q));
    }
}

// W3b3b: a Flurry strike's hit (executeFlurryOfBlows): the turn's Stunning Strike offer stays for
// after the Flurry, then the Open Hand rider (Topple, or Push a Prone target, U3), then from Mercy L11
// a free Hand of Harm. A Martial Arts hit (npcMonkBonusAction): Stunning Strike, then Hand of Harm,
// by the same deciders as an Attack-action swing.
void TurnForecaster::bonusHitRiders(Path p, int t, bool crit, const AttackOfferSpec& offers, SwingMode mode,
                                    std::vector<Path>& out)
{
    const Agent::Stats s = p.bm->getAgentStats(a_);
    std::vector<Path> live;
    if (mode == SwingMode::Flurry) {
        if (offers.stunning_strike && !p.bm->getAgentConditions(a_).stunning_strike_available) {
            Agent::Conditions c = p.bm->getAgentConditions(a_);
            c.stunning_strike_available = true;
            p.bm->setAgentConditions(a_, c);
            p.labels.push_back("_ss_offer");
        }
        if (offers.open_hand_rider) {   // the decider's rider: Topple-else-Push for every Open Hand Monk
            Agent::Conditions c = p.bm->getAgentConditions(a_);
            c.open_hand_rider_used = true;
            p.bm->setAgentConditions(a_, c);
            const bool push = p.bm->getAgentConditions(t).prone;
            p.labels.push_back(push ? "open_hand:push" : "open_hand:topple");
            const int dc = rules::spellSaveDcFromAbility(s, SaveWis);
            saveBranch(p, t, e_.buildFixedSaveSpec(*p.bm, t, push ? SaveStr : SaveDex, dc, FixedSaveRoller::Plain),
                       [&](Path&& f) {
                           if (push) evPushed(f, t, 15);
                           else if (evProne(*f.bm, t)) f.labels.push_back(on("prone", t));
                           live.push_back(std::move(f));
                       },
                       [&](Path&& sv) { live.push_back(std::move(sv)); });
        } else {
            live.push_back(std::move(p));
        }
        const bool mercy11 = s.monk_subclass == WarriorOfMercyPath && s.classLevel(CharacterClass::Monk) >= 11;
        for (Path& q : live) {
            if (q.dist.mass() <= kEps) continue;
            if (mercy11 && offers.hand_of_harm) {
                const DamagePmf c = handOfHarm(q, t, crit);
                if (!c.empty()) afterChunk(q, c, t, -1, out);
                if (q.dist.mass() <= kEps) continue;
            }
            out.push_back(std::move(q));
        }
        return;
    }
    // Martial Arts.
    {
        Agent::Conditions c = p.bm->getAgentConditions(a_);
        c.stunning_strike_available = offers.stunning_strike;
        c.hand_of_harm_available    = offers.hand_of_harm;
        p.bm->setAgentConditions(a_, c);
    }
    if (e_.npcDecideStunningStrike(*p.bm, a_, t) && resourceLeftF(s, "Focus Points") > 0) {
        spendResourceF(*p.bm, a_, "Focus Points");
        Agent::Conditions ac = p.bm->getAgentConditions(a_);
        ac.stunning_strike_used = true; ac.stunning_strike_available = false;
        p.bm->setAgentConditions(a_, ac);
        p.labels.push_back("stunning_strike");
        stunningSave(std::move(p), t, live);
    } else {
        live.push_back(std::move(p));
    }
    for (Path& q : live) {
        if (q.dist.mass() <= kEps) continue;
        if (e_.npcDecideHandOfHarm(*q.bm, a_, t)) {
            const DamagePmf c = handOfHarm(q, t, crit);
            if (!c.empty()) afterChunk(q, c, t, -1, out);
            if (q.dist.mass() <= kEps) continue;
        }
        Agent::Conditions c = q.bm->getAgentConditions(a_);
        c.stunning_strike_available = c.hand_of_harm_available = false;
        q.bm->setAgentConditions(a_, c);
        out.push_back(std::move(q));
    }
}

// One swing of `n`'s creature at `t` with weapon slot `w`: the outcomes as paths (each with its own
// board). `mode`: an Attack-action swing, which npcAfterSwing follows; Horde Breaker (the executor
// takes it after the loop with no rider pass); a Flurry or Martial Arts Unarmed Strike (its own
// riders); a bare Bonus Action attack (War Priest, the second Psychic Blade).
void TurnForecaster::swing(const Node& n, int t, int w, std::vector<Path>& out, SwingMode mode)
{
    const BattleMap& B = *n.bm;
    const bool riders  = mode == SwingMode::Action;
    const bool unarmed = mode == SwingMode::Flurry || mode == SwingMode::MartialArts;
    Attack act;
    act.attacker_idx = a_;
    act.target_idx   = t;
    act.weapon_idx   = w;
    act.attack_slot  = (riders || mode == SwingMode::HordeBreaker) ? "action" : "bonus";
    act.unarmed_strike = unarmed;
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
    AttackOfferSpec offers = e_.buildAttackOfferSpec(B, act, adv.w, adv.brutal_strike);
    offers.shield_bash = offers.shield_bash && !adv.was_thrown;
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
            // W3b3a: Ram (Wild Heart L14), Prone on a melee hit that left the target up (no save).
            if (offers.ram_prone && evProne(*p.bm, t)) p.labels.push_back(on("prone", t));
            if (riders)       hitPipeline(std::move(p), t, crit == 1, offers, sneak, adv.w, out);
            else if (unarmed) bonusHitRiders(std::move(p), t, crit == 1, offers, mode, out);
            else              out.push_back(std::move(p));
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
        ex.last_attacked = ex.target;
        std::vector<Path> outs;
        swing(n, ex.target, ex.weapon, outs, SwingMode::Action);
        spawn(n, outs, ex.target, next);
        return;
    }

    // After the loop: Horde Breaker (Hunter L3), always taken when a valid target exists; the weakest
    // valid creature first. No rider pass follows it.
    if (!ex.hb_done) {
        ex.hb_done = true;
        ex.ba_target   = ex.target;
        ex.ba_attacked = ex.swings > 0;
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
            focusOn(n, pick, {});
            ++ex.swings;
            ex.last_attacked = pick;
            std::vector<Path> outs;
            swing(n, pick, w, outs, SwingMode::HordeBreaker);
            spawn(n, outs, pick, next);
            return;
        }
    }

    // W3b3b: the Monk's Bonus Action, its strikes one step each, then the spare Bonus Action.
    if (ex.ba_stage == 0) { monkBonus(std::move(n), next); return; }
    if (ex.ba_stage == 1) {
        if (ex.ba_strikes > 0 && ex.cur_live) {   // a dropped target loses the strikes left
            --ex.ba_strikes;
            ++ex.swings;
            ex.last_attacked = ex.target;
            std::vector<Path> outs;
            swing(n, ex.target, 0, outs,
                  ex.ba_kind == static_cast<int>(NpcMonkBonusKind::Flurry) ? SwingMode::Flurry : SwingMode::MartialArts);
            spawn(n, outs, ex.target, next);
            return;
        }
        monkBonusEnd(std::move(n), next);
        return;
    }
    if (ex.ba_stage == 2) { spareBonus(std::move(n), next); return; }
    finish(std::move(n));
}

void TurnForecaster::spawn(const Node& n, std::vector<Path>& outs, int t, std::map<std::string, Node>& next)
{
    for (Path& p : outs) {
        Node c;
        c.bm = std::move(p.bm);
        c.ex = n.ex;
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
}

TurnForecaster::Node TurnForecaster::forkNode(const Node& n, const TgtDist& cur) const
{
    Node m;
    m.bm = cloneOf(*n.bm);
    m.ex = n.ex;
    m.labels = n.labels;
    m.cur = cur;
    m.settled = n.settled;
    const double k = cur.mass() / std::max(n.mass(), kEps);
    for (auto& [i, d] : m.settled) d.scale(k);
    return m;
}

// The strikes that follow go at `t`: the current target's D is settled when it changes.
void TurnForecaster::focusOn(Node& n, int t, const std::string& label)
{
    if (!label.empty()) n.labels.push_back(label);
    if (n.ex.target == t && n.ex.cur_live) return;
    if (n.ex.cur_live && n.ex.target >= 0) settle(n, n.ex.target, n.cur);
    n.cur = TgtDist::point(n.mass());
    n.ex.target = t;
    n.ex.cur_live = true;
}

// U6: npcMonkBonusAction's choice, taken on the copy. Its target comes first when it can still be
// struck, so the D split the spare Bonus Action needs isn't needed here (T8: other creatures' HP on
// the copy is their HP at the turn's start).
void TurnForecaster::monkBonus(Node n, std::map<std::string, Node>& next)
{
    Exec& ex = n.ex;
    ex.ba_stage = 2;
    BattleMap& b = *n.bm;
    const NpcMonkBonusChoice ch = e_.npcDecideMonkBonusAction(b, a_, ex.ba_target, ex.ba_attacked);
    const Agent::Stats s = b.getAgentStats(a_);
    const std::string on_t = ":" + std::to_string(ch.target);
    switch (ch.kind) {
    case NpcMonkBonusKind::None:
        break;
    case NpcMonkBonusKind::HandOfHealing:
        spendResourceF(b, a_, "Focus Points");
        spendBonusActionF(b, a_);
        n.labels.push_back(on("hand_of_healing", ch.heal));
        unmodelled_.insert("Hand of Healing's amount");
        break;
    case NpcMonkBonusKind::Flurry: {
        spendResourceF(b, a_, "Focus Points");
        spendBonusActionF(b, a_);
        ex.ba_strikes = s.classLevel(CharacterClass::Monk) >= 10 ? 3 : 2;
        focusOn(n, ch.target, "flurry" + on_t);
        if (s.monk_subclass == WarriorOfMercyPath && s.classLevel(CharacterClass::Monk) >= 3 && ch.heal >= 0) {
            n.labels.push_back(on("hand_of_healing", ch.heal));
            unmodelled_.insert("Hand of Healing's amount");
            --ex.ba_strikes;
        }
        ex.ba_stage = 1;
        ex.ba_kind = static_cast<int>(ch.kind);
        break;
    }
    case NpcMonkBonusKind::MartialArts:
        spendBonusActionF(b, a_);
        focusOn(n, ch.target, "martial_arts" + on_t);
        ex.ba_strikes = 1;
        ex.ba_stage = 1;
        ex.ba_kind = static_cast<int>(ch.kind);
        break;
    }
    insert(std::move(n), next);
}

// The Monk's strikes are done: after a Flurry, the turn's Stunning Strike when a Flurry hit offered
// it (and the Attack action landed none); then the offers lapse.
void TurnForecaster::monkBonusEnd(Node n, std::map<std::string, Node>& next)
{
    Exec& ex = n.ex;
    ex.ba_stage = 2;
    const int t = ex.target;
    const bool flurry = ex.ba_kind == static_cast<int>(NpcMonkBonusKind::Flurry);
    auto lapse = [this](BattleMap& b) {
        Agent::Conditions c = b.getAgentConditions(a_);
        c.stunning_strike_available = c.quivering_palm_available = false;
        c.elemental_attunement_move_available = c.open_hand_rider_available = c.hand_of_harm_available = false;
        b.setAgentConditions(a_, c);
    };
    BattleMap& b = *n.bm;
    const Agent::Stats s = b.getAgentStats(a_);
    if (flurry && ex.cur_live && t >= 0 && b.getAgentConditions(a_).stunning_strike_available &&
        s.monk_subclass != WarriorOfMercyPath &&
        s.monk_subclass != WarriorOfFourElementsPath && !b.getAgentConditions(t).stunned &&
        !e_.conditionImmune(b, t, "Stunned") && resourceLeftF(s, "Focus Points") > 0) {
        Path p;
        p.bm = cloneOf(b);
        p.dist = n.cur;
        p.maneuver_used = ex.maneuver_used;
        spendResourceF(*p.bm, a_, "Focus Points");
        Agent::Conditions ac = p.bm->getAgentConditions(a_);
        ac.stunning_strike_used = true;
        p.bm->setAgentConditions(a_, ac);
        p.labels.push_back("stunning_strike");
        std::vector<Path> outs;
        stunningSave(std::move(p), t, outs);
        for (Path& q : outs) lapse(*q.bm);
        spawn(n, outs, t, next);
        return;
    }
    lapse(b);
    insert(std::move(n), next);
}

// U7: npcSpareBonusAction's first four options. The rule reads the enemies' HP (War Priest and the
// Psychic Blade go at the weakest in reach), so the node splits by the current target's D first.
void TurnForecaster::spareBonus(Node n, std::map<std::string, Node>& next)
{
    n.ex.ba_stage = 3;
    const int ct = n.ex.target;
    std::map<std::tuple<int, int, int>, TgtDist> groups;   // (kind, target, weapon) -> its part of cur
    auto decide = [&] { return e_.npcDecideSpareBonusAction(*n.bm, a_, n.ex.last_attacked, 0); };
    auto keyOf = [](const NpcSpareBonusChoice& c) { return std::make_tuple(static_cast<int>(c.kind), c.target, c.weapon); };
    std::map<std::tuple<int, int, int>, NpcSpareBonusChoice> choice;
    if (n.ex.cur_live && ct >= 0) {
        const Pool& pl = pool(ct);
        const Agent::Stats ts0 = n.bm->getAgentStats(ct);
        for (std::size_t D = 0; D < n.cur.size(); ++D) {
            if (n.cur.held[D] + n.cur.broken[D] <= 0.0) continue;
            Agent::Stats ts = ts0;
            ts.hp_cur = pl.hpAfter(static_cast<int>(D)); ts.temp_hp = pl.tempAfter(static_cast<int>(D));
            n.bm->setAgentStats(ct, ts);
            const NpcSpareBonusChoice c = decide();
            const auto k = keyOf(c);
            choice.emplace(k, c);
            TgtDist& g = groups[k];
            g.resize(n.cur.size());
            g.held[D] = n.cur.held[D]; g.broken[D] = n.cur.broken[D];
        }
        n.bm->setAgentStats(ct, ts0);
    } else {
        const NpcSpareBonusChoice c = decide();
        choice.emplace(keyOf(c), c);
        groups[keyOf(c)] = n.cur;
    }

    for (auto& [k, part] : groups) {
        const NpcSpareBonusChoice ch = choice.at(k);
        Node m = groups.size() == 1 ? std::move(n) : forkNode(n, part);
        BattleMap& b = *m.bm;
        const int t = ch.target;
        switch (ch.kind) {
        case NpcSpareBonusKind::None:
            insert(std::move(m), next);
            break;
        case NpcSpareBonusKind::HealingLight: {
            Agent::Stats s = b.getAgentStats(a_);
            if (Resource* hl = s.getResource("Healing Light"); hl && hl->current > 0)
                hl->spend(std::min(ch.dice, hl->current));
            b.setAgentStats(a_, s);
            spendBonusActionF(b, a_);
            m.labels.push_back(on("healing_light", t));
            unmodelled_.insert("Healing Light's amount");
            insert(std::move(m), next);
            break;
        }
        case NpcSpareBonusKind::Clairvoyant:
            spendResourceF(b, a_, "Clairvoyant Combatant");
            spendBonusActionF(b, a_);
            m.labels.push_back(on("clairvoyant", t));
            unmodelled_.insert("Clairvoyant Combatant's bond (its save and later turns)");
            insert(std::move(m), next);
            break;
        case NpcSpareBonusKind::WarPriest:
        case NpcSpareBonusKind::PsychicBlade: {
            const bool priest = ch.kind == NpcSpareBonusKind::WarPriest;
            spendBonusActionF(b, a_);
            if (priest) {
                spendResourceF(b, a_, "War Priest");
            } else {
                Agent::Conditions c = b.getAgentConditions(a_);
                c.offhand_attack_used = true;
                b.setAgentConditions(a_, c);
            }
            focusOn(m, t, on(priest ? "war_priest" : "psychic_blade", t));
            ++m.ex.swings;
            m.ex.last_attacked = t;
            std::vector<Path> outs;
            swing(m, t, ch.weapon, outs, SwingMode::BonusAttack);
            spawn(m, outs, t, next);
            break;
        }
        }
    }
}

TurnForecast TurnForecaster::run(TurnForecast f)
{
    const Agent::Stats s = root_.getAgentStats(a_);
    // The turn steps outside the swing loop that this DP doesn't take (T8).
    if (s.hasClass(CharacterClass::Ranger) && s.ranger_subclass == GloomStalkerPath && s.classLevel(CharacterClass::Ranger) >= 3)
        unmodelled_.insert("Dreadful Strike / Sudden Strike");
    if (e_.primalCompanionOf(root_, a_) >= 0) unmodelled_.insert("Beast Master strikes");
    if (s.giantAncestry() != GiantAncestry::None) unmodelled_.insert("Giant Ancestry");
    if (s.hasFeat("Charger")) unmodelled_.insert("Charger");
    // The conceal tail (Hide, Invisibility) can take the Bonus Action the spare one would use.
    if (policy_.conceal) unmodelled_.insert("the conceal tail");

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
        // The Bonus Action of a turn that never swings (Hand of Healing, Healing Light, …) isn't taken.
        if (s.hasClass(CharacterClass::Monk) || s.hasClass(CharacterClass::Warlock) || e_.canWarPriest(root_, a_) ||
            (s.hasClass(CharacterClass::Rogue) && s.rogue_subclass == SoulknifePath))
            unmodelled_.insert("the Bonus Action on a turn with no swing");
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
    ex.ba_target = ex.target;
    if (const Attack last = e_.rx_.attack().action; last.attacker_idx == a_) ex.last_attacked = last.target_idx;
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
        if (isConditionLabel(head)) return {};
        return (head == "divine_smite" || head == "eldritch_smite") ? lab : head;
    };
    std::map<std::string, double> res;
    std::map<int, std::map<std::string, double>> cond;   // P(the turn applies it), per creature
    for (const Node& l : leaves) {
        TurnBranch br;
        br.p = l.mass() / std::max(total, kEps);
        std::set<std::string> seen;
        for (const auto& lab : l.labels) {
            if (lab.empty() || lab[0] == '_') continue;
            br.events.push_back(lab);
            if (const std::string name = resourceName(lab); !name.empty() && seen.insert(name).second) res[name] += br.p;
            const std::size_t colon = lab.find(':');
            if (colon != std::string::npos && isConditionLabel(lab.substr(0, colon)) && seen.insert(lab).second)
                cond[std::stoi(lab.substr(colon + 1))][lab.substr(0, colon)] += br.p;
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
        for (const auto& [name, p] : cond[i]) c.conditions.emplace_back(name, p);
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
    const NpcTurnRoute route = macro ? NpcTurnRoute::NoOp : npcFreshTurnRoute(bm, agent_idx, *strategy, pol);
    if (route == NpcTurnRoute::Aoe || route == NpcTurnRoute::Caster)   // W3b3c: the one-spell turn
        return forecastSpellTurn(bm, agent_idx, *strategy, route == NpcTurnRoute::Aoe, std::move(f), forced_target);
    if (route != NpcTurnRoute::Weapon) {
        f.valid = true;
        f.kind = "not_weapon_turn";
        f.unmodelled.emplace_back(macro ? "a macro-action turn" : "a no-op turn");
        f.branches.push_back(TurnBranch{1.0, {}, {}});
        return f;
    }
    pol.forced_target = forced_target;
    return forecastWeaponTurn(bm, agent_idx, pol, std::move(f));
}

TurnForecast CombatEngine::forecastWeaponTurn(const BattleMap& bm, int agent_idx, const NpcStrategyPolicy& policy,
                                              TurnForecast f) const
{
    TurnForecaster dp(*this, bm, agent_idx, policy);
    return dp.run(std::move(f));
}

}  // namespace rpg
