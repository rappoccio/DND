#pragma once

// ─────────────────────────────────────────────────────────────────────────────
//  combat.hpp  –  Self-contained D&D 5e combat engine
//
//  Design goals:
//   • No rendering dependencies — safe to run headlessly for RL training.
//   • Seeded PRNG so simulations are fully reproducible.
//   • Flat observation vector  (getBattleObservation) suitable for NN input.
//   • Discrete action space    (availableAttacks)     suitable for RL agents.
//   • Static helpers           (attackModifier, canAttack …) are pure functions
//     that can be called without instantiating a CombatEngine.
//
//  Typical training-loop usage:
//      rpg::CombatEngine engine{42};   // fixed seed → deterministic rollouts
//
//      while (not done) {
//          auto obs     = engine.getBattleObservation(bm, agent_idx, enemies);
//          auto actions = engine.availableAttacks(bm, agent_idx);
//          int  choice  = agent.selectAction(obs, actions);   // your NN here
//          auto result  = engine.executeAction(bm, actions[choice]);
//          float reward = result.hit ? result.total_damage : 0.f;
//          if (result.target_down) reward += 100.f;
//          agent.update(obs, choice, reward, ...);
//      }
// ─────────────────────────────────────────────────────────────────────────────

#include "weapon.hpp"
#include "spell.hpp"
#include "armor.hpp"
#include "item.hpp"           // Item — carried consumables (useItem / getAgentItems)
#include "agent.hpp"
#include "cell.hpp"            // Cell — stored by value in the reaction-system structs below
#include "message_logger.hpp"
#include "combat_types.hpp"   // result/action/state structs (HideResult, AttackResult, InFlight*, …)
#include "combat_forecast.hpp" // Layer 1 specs (ToHitSpec, DamageSpec, …; WIN_PROB_PLAN L1)
#include "combat_context.hpp" // CombatContext — cross-cutting scratch state (RNG, logger, pending rolls)
#include "visibility_service.hpp"  // VisibilityService — vision/perception/hiding sub-engine (R4a)
#include "movement_controller.hpp" // MovementController — per-turn movement budgets (R4b)
#include "condition_tracker.hpp"   // ConditionTracker — active-condition store + stat snapshots (R4c)
#include "spell_effect_store.hpp"  // SpellEffectStore — ticking effects, safe targets, zone ledger (R4e)
#include "npc_state.hpp"           // NpcState — in-flight NPC turn, config cache, models, policy (R4f)
#include "reaction_arbiter.hpp"     // ReactionArbiter — parked decision, in-flight flows, cast stack (R4g)

#include <array>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rpg {

// Forward declarations (avoid pulling in the whole BattleMap header here).
class BattleMap;
struct Cell;
struct AgentConfig;
struct ActiveSpellEffect;
struct ActiveAgentCondition;
enum class MovementType;
enum class VisibilityLevel;        // defined in battle_map.hpp
enum class NpcAutomationStrategy;  // defined in battle_map.hpp (NPC automation turn driver)


// Result/action/state structs (HideResult, AttackResult, Attack, SpellAction, InFlight*,
// NpcTurnState, canTakeReaction(), …) moved to combat_types.hpp — R2 of
// COMBAT_REFACTOR_PLAN.md.

class CombatEngine;
class TurnForecaster;   // combat_forecast_turn.cpp (W3b2)

// A pluggable NPC policy (NPC_LEARNING_PLAN.md Step 5): given an agent's macro-action candidates, rank
// them. The engine executes the first LEGAL candidate in the ranking (rung 1 = the top entry, rung 2 = a
// later one); a ranking with no legal entry falls through to the Step 4 chain from rung 3. Step 8's trees
// implement this in C++; Python drives it through CallbackNpcPolicy. Must be deterministic for a given
// state (D8) — the engine calls it once per fresh turn, never on a resume.
class NpcPolicy {
public:
    virtual ~NpcPolicy() = default;
    // Indices into `actions`, best first. Out-of-range indices are skipped.
    [[nodiscard]] virtual std::vector<int> rank(const CombatEngine& engine, const BattleMap& bm, int agent_idx,
                                                NpcArchetype archetype,
                                                const std::vector<NpcMacroAction>& actions) = 0;
};

// An NpcPolicy backed by a callable: fn(agent_idx, archetype, actions) → ranked indices. The Python
// binding's set_npc_policy wraps a Python callable in one (the callable closes over its engine and map).
class CallbackNpcPolicy final : public NpcPolicy {
public:
    using Fn = std::function<std::vector<int>(int, NpcArchetype, const std::vector<NpcMacroAction>&)>;
    explicit CallbackNpcPolicy(Fn fn) : fn_(std::move(fn)) {}
    [[nodiscard]] std::vector<int> rank(const CombatEngine&, const BattleMap&, int agent_idx,
                                        NpcArchetype archetype,
                                        const std::vector<NpcMacroAction>& actions) override {
        return fn_ ? fn_(agent_idx, archetype, actions) : std::vector<int>{};
    }
private:
    Fn fn_;
};

// ─────────────────────────────────────────────────────────────────────────────
//  CombatEngine
//
//  Class and feat features are declared in per-class blocks (`══ <Class> (combat_<class>.cpp)`)
//  at the end of the public section, and private ones at the end of the class, each block
//  matching the combat_<class>.cpp that implements it (COMBAT_CLASS_SPLIT_PLAN.md R6b). A
//  class-flavoured declaration elsewhere is implemented in a shared TU (spells, attack, core, …).
// ─────────────────────────────────────────────────────────────────────────────
class CombatEngine {
    friend class TurnForecaster;   // Layer 2 (W3b2) reads the NPC deciders and builders
public:
    // Pass seed = 0 to use a non-deterministic seed from std::random_device.
    explicit CombatEngine(uint32_t seed = 0);

    // ── Static / deterministic helpers (no RNG) ───────────────────────────

    // Total attack-roll modifier for a weapon used by a given attacker.
    // Respects finesse, thrown, and proficiency rules.
    [[nodiscard]] static int attackModifier(const Weapon& w,
                                             const Agent::Stats& s) noexcept;

    // Ability modifier that applies to damage rolls for this weapon.
    [[nodiscard]] static int damageAbilityMod(const Weapon& w,
                                               const Agent::Stats& s) noexcept;

    // True iff the weapon can reach at least one cell of the target's footprint
    // AND that cell has line-of-sight from the attacker.
    //
    // as_throw (Attack::thrown) hurls a Thrown weapon instead of swinging it: a MELEE weapon with
    // the Thrown property then reaches long_range_ft instead of reach_ft. Ignored for a weapon
    // without Weapon::thrown (you can't throw a longsword), and it never SHORTENS a weapon's reach.
    [[nodiscard]] static bool canAttack(const Weapon& w,
                                         const BattleMap& bm,
                                         Cell atk_origin, int atk_size,
                                         Cell tgt_origin, int tgt_size,
                                         bool as_throw = false) noexcept;

    // True iff the attack should be made at disadvantage.
    // Currently: any attack made AT RANGE — a ranged weapon, or a thrown weapon hurled (as_throw) —
    // beyond normal_range_ft (i.e. at long range).
    [[nodiscard]] static bool hasDisadvantage(const Weapon& w,
                                               const BattleMap& bm,
                                               Cell atk_origin, int atk_size,
                                               Cell tgt_origin, int tgt_size,
                                               bool as_throw = false) noexcept;

    // HP modifiers — clamp hp_cur to [0, hp_max] and write back to the map.
    // Return the resulting hp_cur, or 0 for an out-of-range idx.
    // Non-static: the Relentless Rage (Barbarian L11) hook here needs the seeded roll(),
    // log_, saveModFor (auras), and agentName — all instance members.
    int damageAgent(BattleMap& bm, int idx, int amount) noexcept;
    static int healAgent  (BattleMap& bm, int idx, int amount) noexcept;

    // Calculate AC for an agent based on base AC, armor, shield, DEX, and conditions.
    [[nodiscard]] int calculateAC(const BattleMap& bm, int agent_idx) const noexcept;

    // True iff the agent is "holding a Shield" — a weapon slot contains a shield (Weapon::is_shield,
    // or the legacy convention of a weapon named "Shield"). Shared gate for Shield Master and the
    // shield-gated Fighting Styles (Interception, Protection, Unarmed Fighting).
    [[nodiscard]] bool isHoldingShield(const BattleMap& bm, int agent_idx) const noexcept;

    // Shield Master — Shield Bash (2024, ADDRESSING_OPEN_ITEMS.md D3). A melee-weapon hit on a creature
    // within 5 ft, as part of the Attack action on the holder's own turn, with a Shield held, sets
    // shield_bash_available (applyAttackResult). This resolves it: the target makes a STR save (DC 8 +
    // STR mod + PB) or is pushed 5 ft (knock_prone=false) or knocked Prone. Once per turn; no action
    // cost. Invalid result when the flag wasn't set. autoShieldBash is the NPC path (D10): Prone,
    // skipped (use kept) when the target is already Prone or down.
    ShieldBashResult applyShieldBash(BattleMap& bm, int attacker_idx, int target_idx, bool knock_prone);
    void autoShieldBash(BattleMap& bm, int attacker_idx);

    // Charger (2024, ADDRESSING_OPEN_ITEMS.md D9) — Charge Attack. isChargeOn: the attacker's last
    // walk this turn (MovementController::lastWalk) is a charge on `target_idx` — at least 10 ft,
    // straight (the route is the straight line between its ends), every step closer to the target,
    // and the attacker still stands at its end. A melee hit in the Attack action after one sets
    // charge_attack_available (applyAttackResult); applyChargeAttack resolves it: +1d8 damage
    // (doubled on a crit) of the hit's type, or a push of up to 10 ft (push=true) when the target is
    // no more than one size larger. Once per turn. autoChargeAttack is the NPC path (D10): +1d8.
    [[nodiscard]] bool isChargeOn(const BattleMap& bm, int attacker_idx, int target_idx) const;
    ChargeAttackResult applyChargeAttack(BattleMap& bm, int attacker_idx, bool push);
    void autoChargeAttack(BattleMap& bm, int attacker_idx);
    // DEX save for half (D4): rules::dexSaveForHalf (Rogue Evasion, then Shield Master Interpose
    // Shield, which spends the reaction) plus its log line. Returns the damage the target takes.
    int applyDexSaveForHalf(BattleMap& bm, int target_idx, bool saved, int damage, bool half_on_success = true);

    // Merge equipped armor damage multipliers into agent stats (most restrictive wins).
    // Call this once at combat start and whenever armor is equipped/removed mid-combat.
    void applyArmorMultipliers(BattleMap& bm, int agent_idx) noexcept;

    // ── Per-agent movement budget (current turn) ──────────────────────────
    //
    // Call beginTurn() when a combatant's turn starts to seed their movement
    // budget from their stats.  The Python GUI then calls spendWalk / spendFly
    // after each drag-and-drop move; getWalkRemaining / getFlyRemaining feed
    // back into BattleMap::reachable_cells() so the reach overlay shrinks
    // correctly as movement is consumed.
    //
    // Distances are always in feet (5 ft = 1 standard grid cell).

    // Remaining walk / fly / swim / burrow movement (feet) for the given agent this turn.
    [[nodiscard]] int getWalkRemaining(int agent_idx) const noexcept;
    [[nodiscard]] int getFlyRemaining (int agent_idx) const noexcept;
    [[nodiscard]] int getSwimRemaining(int agent_idx) const noexcept;
    [[nodiscard]] int getBurrowRemaining(int agent_idx) const noexcept;

    // Deduct feet from the movement budget.  Clamps to 0; never goes
    // negative.  Returns the amount actually spent (≤ feet if budget ran low).
    int spendWalk(int agent_idx, int feet) noexcept;
    int spendFly (int agent_idx, int feet) noexcept;
    int spendSwim(int agent_idx, int feet) noexcept;
    int spendBurrow(int agent_idx, int feet) noexcept;

    // Seed the engine-side movement budgets for an out-of-turn move (legendary Dash / DashHalf).
    // beginTurn normally seeds these; a legendary action grants movement outside the creature's
    // own turn, so the GUI seeds the budgets directly (feet, clamped to >= 0) before the move.
    void seedMoveBudgets(int agent_idx, int walk, int fly, int swim, int burrow) noexcept {
        mv_.seedMoveBudgets(agent_idx, walk, fly, swim, burrow);
    }

    // Clear all movement budgets (call at end of combat or start of new round).
    void clearMovement() noexcept;

    // ── Agent movement (checks spell effects on entry) ────────────────────────
    // Check if an agent can move (has Speed > 0, not grappled, etc.)
    // Used to determine if movement would trigger opportunity attacks.
    [[nodiscard]] bool canAgentMove(const BattleMap& bm, int idx) const noexcept;

    // Move an already-placed agent to a new grid origin using the specified movement type.
    // Returns false if the agent lacks sufficient budget or destination is blocked.
    // On successful move, checks for spell effects at destination and applies them.
    bool moveAgent(BattleMap& bm, int idx, Cell newOrigin, MovementType type) noexcept;

    // Jump an agent to a new location (ignores walls, deducts from walk budget).
    // is_running: true for running jump (full strength), false for standing jump (half strength).
    bool jumpAgent(BattleMap& bm, int idx, Cell newOrigin, bool is_running) noexcept;

    // Booming Blade: a sheathed creature that willingly moves (walk/fly/swim/jump — not forced
    // movement or teleportation) takes the stored Thunder damage and the spell ends. Called by
    // moveAgent/jumpAgent after a successful move.
    void detonateBoomingBlade(BattleMap& bm, int idx) noexcept;

    // Mental Prison (T7.5, S5): a prisoner no longer in its cell (walked, pushed, pulled, teleported),
    // or one that has just made a melee attack (`melee_attack`), takes 10d10 Psychic and the spell
    // ends. No-op for a creature not in a Mental Prison. Returns the damage dealt.
    int mentalPrisonBreakout(BattleMap& bm, int idx, bool melee_attack = false) noexcept;
    // Every prisoner out of its cell breaks out. Forced movement has many call sites, so this sweep
    // runs after each attack, spell, move and at turn boundaries instead.
    void checkMentalPrisons(BattleMap& bm) noexcept;

    // Teleport an agent to a new location (checks that destination is not blocked by terrain).
    // Returns true if successful, false if destination is blocked or out of bounds.
    bool teleportAgent(BattleMap& bm, int idx, int target_col, int target_row) noexcept;
    // Re-center every Emanation anchored to `idx` on where it stands now, affecting no one:
    // for a DM reposition (drag before combat, paused or in tracker mode), which is not a move.
    void recenterAnchoredEffects(BattleMap& bm, int idx) noexcept { recomputeAnchoredEffects(bm, idx); }

    // ── Reaction system / flow checkpoints ──────────
    // Start a (potentially) provoking move on the GUI/interactive path. Returns
    // Completed if no decision is needed, or AwaitingDecision if it parked at an OA
    // checkpoint — the GUI then polls pendingDecision() and resumes via submitDecision().
    FlowStatus beginMove(BattleMap& bm, int idx, Cell dest, MovementType type);
    // Resume a parked move with the chosen reaction (GUI routes a menu click here).
    FlowStatus submitDecision(BattleMap& bm, const ReactionResponse& resp);
    // Auto driver (RL/tests): run the whole move, resolving each checkpoint inline via the
    // installed CombatDecider (no decider → skip every reaction). Never suspends. Returns
    // the OA AttackResults produced along the way.
    std::vector<AttackResult> resolveMove(BattleMap& bm, int idx, Cell dest, MovementType type);
    // What the engine is parked on (active=false when not parked). GUI polls each frame.
    [[nodiscard]] const PendingDecision& pendingDecision() const noexcept { return rx_.pending(); }

    // Interruptible spell cast: opens the OnDeclareCast window before the
    // spell resolves, so reactions (this pass: Shield vs Magic Missile) can change/cancel it.
    // beginCast is the GUI/interactive entry (suspends at a checkpoint); resolveCast is the auto/RL
    // driver (resolves each checkpoint inline via the decider). submitDecision (above) resumes either
    // an in-flight move or an in-flight cast. Returns the SpellResult via lastCastResult()/resolveCast.
    FlowStatus beginCast(BattleMap& bm, const SpellAction& action);
    SpellResult resolveCast(BattleMap& bm, const SpellAction& action);
    [[nodiscard]] const SpellResult& lastCastResult() const noexcept { return last_cast_result_; }
    // True if the most recent begin_cast/resolve_cast was countered (spell fizzled, slot retained).
    [[nodiscard]] bool lastCastCountered() const noexcept { return last_cast_countered_; }

    // Interruptible weapon attack: rolls the attack, then opens the
    // OnHit window so the target may cast Shield (+5 AC) to negate the hit before any damage. beginAttack
    // is the GUI/interactive entry (suspends at the Shield checkpoint); the auto/RL path stays on
    // executeAction (inline defender reaction via maybeDefenderOnHitInline). submitDecision resumes a parked attack
    // just like a move/cast. The finished result is read via lastAttackResult().
    FlowStatus beginAttack(BattleMap& bm, const Attack& action);
    [[nodiscard]] const AttackResult& lastAttackResult() const noexcept { return last_attack_result_; }

    // Shield (reaction): the reactor casts Shield — spend the lowest L1+ slot + its reaction, gain
    // +5 AC until its next turn and Magic Missile immunity. Returns false if it can't (no slot/etc.).
    bool applyShield(BattleMap& bm, int reactor_idx) noexcept;

    // Check if a destination cell is valid for teleportation (in bounds, not blocked by terrain).
    // Returns true if the cell is valid, false if out of bounds or blocked.
    [[nodiscard]] bool isValidTeleportDestination(const BattleMap& bm, int col, int row) const noexcept;

    // Teleport multiple agents and place them in a circular pattern around the destination.
    // Places the first agent at dest_col, dest_row; subsequent agents are placed in expanding
    // circles around the destination (respecting terrain and bounds). Agents that can't fit
    // are skipped. Returns the number of agents successfully teleported.
    int placeTeleportedAgents(BattleMap& bm, const std::vector<int>& agent_indices,
                              int dest_col, int dest_row) noexcept;

    // ── Turn lifecycle (begin/execute/end) ─────────────────────────────────
    //
    // beginTurn() and endTurn() check which persistent spell effects an agent
    // is standing in, and apply appropriate damage/conditions based on the spell's
    // effects_on_begin_turn / effects_on_end_turn flags.

    // Initialize the agent's turn: seed movement budgets, reset conditions,
    // reset leveled spell cast flag, and apply persistent spell effects.
    // Returns TurnStartResult indicating if the turn should be skipped
    // (e.g., due to failed paralysis save).
    TurnStartResult beginTurn(BattleMap& bm, int agent_idx) noexcept;

    // Interruptible turn start: runs the beginTurn body, then opens the
    // OnTurnStartNearby window so nearby creatures may react (Sentinel strike / Branches of the Tree
    // grapple) to `agent_idx` starting its turn. `interactive=true` is the GUI entry (suspends at each
    // reactor — poll pending_decision(), resume via submit_decision()); `false` is the auto/RL driver
    // (resolves each reactor inline via the installed decider). Read the TurnStartResult via
    // lastTurnStartResult() once the flow Completes. The plain beginTurn() above stays the no-window path.
    FlowStatus beginTurnFlow(BattleMap& bm, int agent_idx, bool interactive);
    [[nodiscard]] const TurnStartResult& lastTurnStartResult() const noexcept { return rx_.turn().result; }

    // ── NPC automation turn driver (NPC_AUTOMATION_PLAN.md Step 2) ────────────
    // Drive one automated NPC's turn through the engine instead of requiring manual GUI control.
    // This is the dedicated turn-driver seam (NOT CombatDecider, which is a mid-flow oracle). It uses
    // the C++ resolution primitives (resolveAttack / executeSpell / movement budgets), never main.py's
    // interactive begin_attack / drag-to-move orchestration, so it is callable headless for RL rollouts.
    //
    // Returns FlowStatus: Completed (the NPC's turn fully resolved — the GUI then advances the turn), or
    // AwaitingDecision (parked at a human reaction/counter window — poll pending_decision(), resume via
    // submit_decision(), then call run_npc_turn again to continue). The driver always returns/yields and
    // never blocks in a loop.
    //
    // Gates actor liveness and Command (Flee), loads-or-resolves the strategy (resolveStrategy — a parked
    // turn reuses the strategy that launched it via NpcTurnState::resolved_strategy), then hands off to
    // dispatchNpcTurn (resume routing, NoOp, Bucket-D recharge, per-strategy executors).
    FlowStatus runNpcTurn(BattleMap& bm, int agent_idx);

    // Resolve which decision algorithm an automated agent uses THIS turn — the difficulty-level → role →
    // strategy override (NPC_AUTOMATION_PLAN.md "Difficulty is an OVERRIDE"). Level 0 (manual) returns the
    // per-agent npc_automation_strategy field unchanged. Levels 1+ resolve from npcClassifyRole + level:
    //   L1  everyone Simple.
    //   L2  Melee→Simple; Ranged/Caster→PreferRange.
    //   L3  L2, but a caster holding a castable AoE blast → PreferAOE.
    //   L4  L3 + the specialists: Ranged with stealth tools (self-invis spell or Cunning Action) →
    //       PreferHide; Casters resolve DYNAMICALLY by probing the live planners in priority order
    //       Heal → Control → Support (first actionable plan wins: it can cast now or approach to cast),
    //       then AoE, else the L3 result. Planner-probing guarantees the resolved executor finds work.
    //   L5/6 the learned policies (NPC_LEARNING_PLAN.md). With no archetype model loaded, clamp to L4 (one-
    //       time log line). With models loaded, walk the Step 4 fallback chain (npcDecide).
    // runNpcTurn must always go through this, never read the raw field, so the executors stay decoupled
    // from the resolver. State-dependent (L4), so runNpcTurn stamps the resolution on NpcTurnState when a
    // turn parks and reuses it on resume — never re-resolve mid-turn.
    [[nodiscard]] NpcAutomationStrategy resolveStrategy(const BattleMap& bm, int agent_idx) const noexcept;
    // resolveStrategy plus the record of how it decided: the archetype and the fallback rung
    // (NPC_LEARNING_PLAN.md Step 4). resolveStrategy == npcDecide(...).strategy.
    [[nodiscard]] NpcDecision npcDecide(const BattleMap& bm, int agent_idx) const noexcept;
    // The decision behind the latest FRESH runNpcTurn (a parked turn's resume keeps its launch decision).
    // agent_idx == -1 until an automated turn has run.
    [[nodiscard]] const NpcDecision& lastNpcDecision() const noexcept { return npc_.lastDecision(); }

    // NPC archetype (NPC_LEARNING_PLAN.md Step 4): npcClassifyRole refined. Melee/Ranged carry over; a Caster
    // tallies its combat-relevant known spells by the Level 4 planner each feeds — AoE blast → Blaster,
    // control_priority → Controller, HP heal / Help buff → HealerSupport — and takes the largest tally, ties
    // by spell-slot weight (sum of spell levels), then in that order. A caster feeding none of the three
    // (single-target damage only) is Ranged, which is what Level 4 already runs it as (PreferRange).
    [[nodiscard]] NpcArchetype npcClassifyArchetype(const BattleMap& bm, int agent_idx) const noexcept;
    // Whether `s` is legal and has work to do for this agent right now — the actionability test every rung
    // of the fallback chain applies. Probes the same planners the executors run. NoOp is never actionable.
    [[nodiscard]] bool npcStrategyActionable(const BattleMap& bm, int agent_idx,
                                             NpcAutomationStrategy s) const noexcept;
    // Rung 3's order: the archetype itself, then its secondaries (Blaster → Ranged → Melee, Controller →
    // Blaster → Ranged → Melee, HealerSupport → Controller → Ranged → Melee, Ranged → Melee).
    [[nodiscard]] static std::vector<NpcArchetype> npcArchetypeChain(NpcArchetype a);
    // The strategies one archetype contributes to rung 3, in preference order.
    [[nodiscard]] static std::vector<NpcAutomationStrategy> npcArchetypeStrategies(NpcArchetype a);

    // Wall of Force dome (Tier 6 Step 0 S2): the ring of force cells around `center` (`ring`) and the
    // cells it seals in (`inside`: the disc one cell smaller than the radius; the ring is every other cell
    // 8-way adjacent to it). Pure geometry, unclipped to the grid. Shared by the cast, the NPC planner and
    // the GUI's aim preview.
    static void forceDomeCells(Cell center, int radius_ft, std::vector<Cell>& ring, std::vector<Cell>& inside);
    // Wall of Force square box: `inside` is the 2x2 cells from `corner` (10x10 ft, room for a Large
    // creature), `ring` the 12 cells round it (20x20 ft outside). Unclipped to the grid.
    static void forceSquareCells(Cell corner, std::vector<Cell>& ring, std::vector<Cell>& inside);

    // Archetype models. STEP 4 STAND-IN: a model is a ranked strategy list — what a tree leaf will hold
    // (Step 8 replaces the list with a tree whose leaves store ranked macro-actions, loaded from
    // gui/npc_models/). An empty list clears that archetype. With no model for any archetype, Levels 5/6
    // run Level 4; with some, an archetype without one starts the chain at rung 3. Not in a snapshot.
    void setNpcArchetypeModel(NpcArchetype a, std::vector<NpcAutomationStrategy> ranked);
    // True when Levels 5/6 have anything to run: an archetype model or an installed policy.
    [[nodiscard]] bool npcModelsLoaded() const noexcept;

    // ── Macro-actions + entity observation (NPC_LEARNING_PLAN.md Step 5) ──────────────────────
    // Every macro-action candidate for agent_idx now, each flagged legal or not, in a fixed order: by kind
    // (NpcMacroKind order), then spell index, then target index. Per kind:
    //   Attack / Kite / Dash   one per enemy in play; legal when attackable (alive, visible, not an ally).
    //   AoE                    castable area blast × enemy aim cell; legal when the area nets ≥ 1 enemy.
    //   Control                castable control_priority spell × enemy (area: aim cell, nets ≥ 1).
    //   Heal                   castable HP heal × self/ally not dead and below max HP.
    //   Support                castable buff × self/ally standing and without that buff.
    //   Hide / Disengage / Dodge / Flee   one each, self.
    //   Buff                   (Step 5b S6) self-aura spell, then Action-cost feature; legal when its resource is
    //                          there, it isn't running, and (concentration buffs) the actor isn't concentrating.
    // Casts are legal regardless of range: the executor closes the distance first, as Level 4 does.
    [[nodiscard]] std::vector<NpcMacroAction> availableMacroActions(const BattleMap& bm, int agent_idx) const;
    // Per NpcMacroKind (kNpcMacroKindCount entries): whether any candidate of that kind is legal.
    [[nodiscard]] std::vector<bool> macroActionMask(const BattleMap& bm, int agent_idx) const;
    // Run one macro-action as agent_idx's turn through the existing executors (park/resume contract
    // unchanged: on AwaitingDecision resolve the window and call again with the same action). run_npc_turn
    // calls this for a Policy turn; calling it directly skips run_npc_turn's liveness / Command (Flee) /
    // Forcecage gates and the visual-event recording switch.
    FlowStatus executeMacroAction(BattleMap& bm, int agent_idx, const NpcMacroAction& action);
    // What Level 4 would do this turn, expressed as the matching candidate from availableMacroActions — the
    // behaviour-cloning label (Step 6). No candidate matches (rare) → the synthesized action, legal = false.
    [[nodiscard]] NpcMacroAction npcHeuristicMacroAction(const BattleMap& bm, int agent_idx) const;
    // "Control: Hold Person → Goblin" — for the trace and the Playback HUD.
    [[nodiscard]] std::string describeMacroAction(const BattleMap& bm, int agent_idx,
                                                  const NpcMacroAction& action) const;
    // The entity observation (D4): one token per creature agent_idx can perceive, self first, plus a
    // map-summary token. getBattleObservation is unchanged.
    [[nodiscard]] NpcEntityObservation getEntityObservation(const BattleMap& bm, int agent_idx) const;
    [[nodiscard]] static const std::vector<std::string>& entityObservationFields();
    [[nodiscard]] static const std::vector<std::string>& mapObservationFields();
    // The installed policy: consulted at Levels 5/6 (rungs 1-2) and by the Level 0 Policy strategy. Not in
    // a snapshot. With a policy installed, Levels 5/6 no longer clamp to Level 4.
    void setNpcPolicy(std::shared_ptr<NpcPolicy> policy) noexcept { npc_.setPolicy(std::move(policy)); }
    void clearNpcPolicy() noexcept { npc_.clearPolicy(); }
    [[nodiscard]] bool npcPolicyLoaded() const noexcept { return npc_.policy() != nullptr; }
    // An exception the policy threw while npcDecide consulted it (npcDecide is noexcept, so it is held here
    // and the chain carries on from rung 3). runNpcTurn rethrows it; npc_decide's binding does too.
    [[nodiscard]] std::exception_ptr takeNpcPolicyError() const noexcept { return npc_.takePolicyError(); }

    // Classify the combat role (Melee/Ranged/Caster) the difficulty resolver maps to a strategy. Caster =
    // knows any combat-relevant spell (npcClassificationIgnore filters flavor/utility spells); else Ranged
    // = owns any non-shield ranged weapon; else Melee. Public (bound) so tests / the GUI can inspect it.
    [[nodiscard]] NpcRole npcClassifyRole(const BattleMap& bm, int agent_idx) const noexcept;

    // ── PreferHide conceal helpers (Step 7, PREFER_HIDE_PLAN.md CP1) ───────────────────────────
    // Public so tests / the GUI can query them read-only (bound in rpg_bindings.cpp).
    // Index (into the agent's spell list) of a castable spell that grants the Invisible condition to
    // the caster with casting time `want` (Action / BonusAction); prefers Greater Invisibility (it
    // persists through attacks). -1 if none. Uses availableCastableSpells so slot/uses gating matches.
    [[nodiscard]] int npcFindSelfInvisSpell(const BattleMap& bm, int agent_idx,
                                            Spell::CastingTime_t want) const noexcept;
    // Nearest reachable cell (live walk budget) with NO enemy line of sight to the agent's footprint —
    // "move to cover". Mirrors checkHide's enemy-LoS loop over reachableCells; geometry single-sourced.
    // `out` = the chosen cell; returns false when every reachable cell is exposed. Nearest = fewest steps.
    [[nodiscard]] bool npcFindCoverCell(const BattleMap& bm, int agent_idx, Cell& out) const noexcept;
    // NPC-automation tuning knobs from gui/npc_automation_config.json (loaded ONCE, lazy). Public so tests /
    // the GUI can query the loaded config read-only. control_priority = the DM order PreferControl walks
    // (Step 8); heal_threshold = the missing-HP gate PreferHeal casts below (Step 9). Baked-in defaults back
    // both when the file is absent.
    [[nodiscard]] const std::vector<std::string>& npcControlPriority() const noexcept;  // Step 8 priority list
    [[nodiscard]] double npcHealThreshold() const noexcept;                // Step 9 missing-HP cast gate
    // Spell names (lowercased) that do NOT make their owner a "caster" for role classification — flavor /
    // out-of-combat utility spells (Speak with Animals, Thaumaturgy, …) plus combat spells the engine
    // can't use in automation (Mage Armor is pre-baked into stat-block AC; Phantom Steed needs mounts).
    // classification_ignore_spells in npc_automation_config.json; baked-in defaults when the file is absent.
    [[nodiscard]] const std::set<std::string>& npcClassificationIgnore() const noexcept;
    // Classify the conceal route (A/B/C/D per PREFER_HIDE_PLAN.md) for agent_idx from its current tools:
    // has_cunning_action, the two invis finders (bonus/action), and whether it is currently Invisible.
    [[nodiscard]] NpcConcealRoute npcClassifyConceal(const BattleMap& bm, int agent_idx) const noexcept;

    // ── NPC attack analysis (probability report, NPC automation) ──────────────────────────────
    // Pure probability queries — no dice are rolled and no state mutates. Public + bound so tests /
    // the GUI can verify the math. See NpcAttackAnalysis for what is (and is not) modeled.
    // P(hit) and P(drop | hit) for one weapon attack, exactly as the executors would swing it.
    [[nodiscard]] NpcAttackAnalysis npcAnalyzeAttack(const BattleMap& bm, int attacker_idx,
                                                     int target_idx, int weapon_idx) const noexcept;
    // The automated Command word for one target (WIN_PROB_PLAN W8a): Drop if its best attack is a
    // held weapon, else Grovel if an ally of the caster's has it in melee reach, else Flee if the
    // caster has it in reach, else Approach or Halt 50/50 (rolls the seeded RNG). 0..4 as
    // applyCommandEffect. Used whenever a cast leaves SpellAction::command_word at -1.
    [[nodiscard]] int  npcCommandWord(const BattleMap& bm, int caster_idx, int target_idx) noexcept;
    // The slot an automated cast of spell_idx spends when nothing forces one (WIN_PROB_PLAN W8b, F2/F3).
    // A target-scaling Harm spell (Multiple, targets_per_upcast_level > 0, not darts/rays: Command, Hold
    // Person, Banishment) takes the lowest open slot whose target count covers every valid target in
    // range (npcCoverTargetCount), capped at the highest open slot. Anything else: npcCastSlotLevel's lowest.
    [[nodiscard]] int  npcCoverCastSlot(const BattleMap& bm, int agent_idx, int spell_idx) const noexcept;
    // The enemies a Harm spell could target from here: attackable, of a creature type it affects, in
    // range and in line of sight. What npcCoverCastSlot covers.
    [[nodiscard]] int  npcCoverTargetCount(const BattleMap& bm, int agent_idx, const Spell& sp) const noexcept;
    // P(target SAVES) vs the caster's spell save DC for a Save-type spell: buildSpellSaveSpec's exact
    // result (W2c), automatic results included, no Metamagic, Legendary Resistance not spent.
    [[nodiscard]] double npcSaveChance(const BattleMap& bm, int caster_idx, int target_idx,
                                       const Spell& sp) const noexcept;
    // P(hit) for an attack-roll spell: buildSpellAttackSpec's exact result (W2c), no Metamagic.
    [[nodiscard]] double npcSpellHitChance(const BattleMap& bm, int caster_idx, int target_idx,
                                           const Spell& sp) const noexcept;
    // W8c: a creature's expected Action damage this round, averaged over the enemies in play: the better
    // of its weapon turn (multiattack recipe, else num_attacks × best weapon; hit + crit dice) and its best
    // castable damage spell times the chance it lands. 0 for a creature that can't act.
    [[nodiscard]] double npcDamagePerRound(const BattleMap& bm, int agent_idx) const noexcept;
    // W8c: P(target fails) × npcDamagePerRound(target) for a single-target control spell; a target with
    // Legendary Resistance left counts as a certain save (0). Level 4's and the band's control target.
    [[nodiscard]] double npcControlTargetValue(const BattleMap& bm, int caster_idx, int target_idx,
                                               const Spell& sp) const noexcept;
    // Log one "Analysis: …" line to the combat log for an imminent weapon attack / cast. Called by
    // the NPC-automation executors right before the announce so the report lands with the action.
    void npcLogAttackAnalysis(const BattleMap& bm, int attacker_idx, int target_idx, int weapon_idx);
    void npcLogCastAnalysis(const BattleMap& bm, int caster_idx, int spell_idx,
                            const std::vector<int>& target_indices);

    // Visualization seam (NPC_AUTOMATION_PLAN.md Step 2e). runNpcTurn calls renderAttack(...) when an NPC
    // action resolves so the GUI can later animate it (highlight attacker + target, ranged arrow, AoE
    // blink-then-resolve). SEAM ONLY — no animation now; headless leaves the hook unset (a no-op). The
    // GUI installs a Python callable via set_render_attack_hook.
    void setRenderAttackHook(std::function<void(int, int)> hook) noexcept { ctx_.render_attack_hook_ = std::move(hook); }

    // NPC turn playback: drain the visual event stream (move-out-and-clear). The GUI calls this after
    // EVERY run_npc_turn return (Completed or parked) and animates the events before advancing the
    // turn / opening the parked reaction menu. Draining twice yields an empty vector.
    [[nodiscard]] std::vector<NpcVisualEvent> takeNpcVisualEvents() noexcept {
        std::vector<NpcVisualEvent> out = std::move(ctx_.npc_visual_events_);
        ctx_.npc_visual_events_.clear();
        return out;
    }

    // M4b B-2: also record human-driven moves (see CombatContext::record_moves_). The GUI drains
    // them with takeNpcVisualEvents after begin_move / submit_decision / move_agent.
    [[nodiscard]] bool recordMoves() const noexcept { return ctx_.record_moves_; }
    void setRecordMoves(bool on) noexcept { ctx_.record_moves_ = on; }

    // Called when agent's turn ends: apply persistent spell effects marked
    // for end-of-turn (effects_on_end_turn == true).
    void endTurn(BattleMap& bm, int agent_idx) noexcept;

    // ── Agent stat and equipment management ────────────────────────────────
    //
    // These methods delegate to BattleMap but are logically owned by CombatEngine
    // since they concern agent combat configuration.

    void addAgentConfig(BattleMap& bm, AgentConfig cfg) noexcept;
    void applyAgentConfigs(BattleMap& bm) noexcept;

    [[nodiscard]] Agent::Stats getAgentStats(const BattleMap& bm, int idx) const noexcept;
    void setAgentStats(BattleMap& bm, int idx, Agent::Stats s) noexcept;

    [[nodiscard]] Agent::Conditions getAgentConditions(const BattleMap& bm, int idx) const noexcept;
    void setAgentConditions(BattleMap& bm, int idx, const Agent::Conditions& c) noexcept;

    // Apply paralyzed condition and its effects (incapacitated, speed 0).
    void applyParalyzed(BattleMap& bm, int idx) noexcept;
    void applyBlinded(BattleMap& bm, int idx) noexcept;
    void applyIncapacitated(BattleMap& bm, int idx) noexcept;
    // Reverse applyIncapacitated's Speed→0: re-seed BOTH the Stats remaining-speed fields and the
    // Agent's own movement budget (the one moveAgent/reachableCells read) from the base speeds, so a
    // creature regains its Speed the instant an incapacitating condition (Paralyzed/Stunned/
    // Incapacitated) ends — even when the end path is not the creature's own turn start (Dispel Magic,
    // concentration drop, an ally's action, duration expiry on another creature's turn). Called from
    // the onConditionEnded teardown. Safe against refunding a partial move: incapacitation always ends
    // at a turn boundary, never mid-move.
    void restoreMovementAfterIncapacitation(BattleMap& bm, int idx) noexcept;
    void applyStunned(BattleMap& bm, int idx) noexcept;
    void applyCharmed(BattleMap& bm, int idx) noexcept;
    // Can't be Charmed: a stat-block immunity, Beguiling Defenses (Archfey L10) or Mind Blank.
    // Logs the reason. Power Word Pain's rider (T7.1) is refused on this, not just the flag.
    [[nodiscard]] bool charmImmune(const BattleMap& bm, int idx) const noexcept;
    // The same, without logging: the line charmImmune would log, or "" when not immune.
    [[nodiscard]] std::string charmImmuneNote(const BattleMap& bm, int idx) const;
    // Power Word Pain (T7.1): Disadvantage on this creature's ability checks (a D20 Test).
    [[nodiscard]] bool checkDisadvantage(const BattleMap& bm, int idx) const noexcept;
    // An ability check's d20 for a site that rolled a plain d20 (or d20TestFor with Advantage when
    // `adv`): unchanged unless the creature is Pained, when it rolls with Disadvantage.
    int checkRoll(const BattleMap& bm, int idx, bool adv = false);
    void dropAgentWeapons(BattleMap& bm, int idx) noexcept;
    void applyFrightened(BattleMap& bm, int idx) noexcept;
    // Knock a creature Prone (flag only; Prone lasts until it stands). Records condition_on in the
    // encounter record only when the flag actually goes false -> true; immune / gaseous creatures
    // get nothing. source_idx: who knocked it down (-1 unknown), for the record.
    void applyProne(BattleMap& bm, int idx, int source_idx = -1) noexcept;
    // The flag half of applyProne, no record: returns true when the flag went false -> true. For the
    // tracked-"Prone" path in addAgentCondition, which records the condition itself.
    bool setProne(BattleMap& bm, int idx) noexcept;
    // Prone ends (standing up, waking, springing back): ends any tracked "Prone" condition, which
    // records condition_off through onConditionEnded, or else clears the flag and records it here.
    void endProne(BattleMap& bm, int idx) noexcept;
    void applyGrappled(BattleMap& bm, int target_idx, int grappler_idx, int escape_dc) noexcept;
    void applyHidden(BattleMap& bm, int idx) noexcept;  // set hidden condition
    void applyUnconscious(BattleMap& bm, int idx) noexcept;  // incapacitated, prone, speed 0, auto-fail STR/DEX saves
    // Death Burst: if the dying creature has Stats.death_burst_spell set, detonate that spell centered
    // on it (Balor Death Throes and any "explodes on death" monster). Reuses the shared AoE resolver
    // (walls block via Total Cover) + applySpellEffect (per-target save-for-half, resistances, downs the
    // killed). Hits allies AND enemies; never self-damages the source. Fires once per creature — a
    // burst that kills another burster chains through applyUnconscious and terminates naturally.
    void resolveDeathBurst(BattleMap& bm, int idx) noexcept;
    // Inverse of going down: a creature that regains HP from 0 returns to consciousness
    // and resets its death saves (D&D 5e). No-op unless the agent is currently downed and
    // not truly dead. Call after any healing so a healed creature isn't skipped in initiative.
    // Static (touches only bm) so the static heal utilities (healAgent/layOnHands) can call it.
    static void reviveOnHeal(BattleMap& bm, int idx) noexcept;
    void applyPoisoned(BattleMap& bm, int idx) noexcept;  // disadvantage on attacks and ability checks
    void applyDeafened(BattleMap& bm, int idx) noexcept;  // cannot hear; auto-fail ability checks requiring hearing
    void applyPetrified(BattleMap& bm, int idx) noexcept;  // incapacitated, speed 0, resistance to all damage, immune to poisoned
    void curePetrified(BattleMap& bm, int idx) noexcept;   // reverse Petrified: restore speeds + damage multipliers from the pre-petrify snapshot
    // Gaseous Form (and the vampire "Misty Escape" variant): snapshot the caster's speeds + physical
    // multipliers, then set fly-only Speed 20 and Resistance (physical_immune ⇒ Immunity) to B/P/S and
    // raise the gaseous_form flag (the attack/cast lockout). endGaseousForm restores the snapshot and
    // clears the flag. Driven by the "Gaseous" ActiveAgentCondition (apply on add, end on expiry).
    // fly_speed: 20 for Gaseous Form / Misty Escape, 300 for Wind Walk's cloud form (SP3, D7).
    void applyGaseousForm(BattleMap& bm, int idx, bool physical_immune, int fly_speed = 20) noexcept;
    void endGaseousForm(BattleMap& bm, int idx) noexcept;
    // Wind Walk (SP3, D7): revert idx from its cloud form — drops the tracked "WindWalk" condition
    // (which restores the pre-form speeds). The 1-minute revert is not modeled. False if not in it.
    bool endWindWalk(BattleMap& bm, int idx) noexcept;
    // Time Stop (SP7, D10): the caster takes 1d4+1 turns in a row after the casting turn. startTimeStop
    // rolls them and freezes everyone else (time_frozen: no reactions). takesTimeStopTurn is the GUI's
    // question before ending idx's turn — true means the next turn is idx's again (endTurn counts it
    // down). endTimeStop clears the caster and every frozen creature; noteTimeStopTouch ends it when an
    // action or effect of the caster's affects another creature (attacks, shoves, grapples, spells).
    void startTimeStop(BattleMap& bm, int caster) noexcept;
    void endTimeStop(BattleMap& bm, int caster, const std::string& why) noexcept;
    [[nodiscard]] bool takesTimeStopTurn(const BattleMap& bm, int idx) const noexcept;
    void noteTimeStopTouch(BattleMap& bm, int actor, int target) noexcept;
    void rollDeathSave(BattleMap& bm, int idx) noexcept;  // roll a death save for unconscious agent
    void standup(BattleMap& bm, int idx) noexcept;  // stand up from prone, costs half speed

    // ── Hide action (Stealth check vs Perception) ─────────────────────
    [[nodiscard]] HideResult checkHide(BattleMap& bm, int agent_idx, bool in_combat) noexcept;
    // Check if a hidden agent comes into LOS and gets detected by Perception.
    // Returns empty message if still hidden, or detection message if revealed.
    [[nodiscard]] std::string checkHiddenAgentDetection(BattleMap& bm, int agent_idx, bool in_combat) noexcept;

    // ── Darkness-based blinding ──────────────────────────────────────
    // Apply or remove Blinded condition based on agent's location obscuration.
    // Agents in Darkness without darkvision, or MagicalDarkness without devil's sight, become Blinded.
    void updateDarknessBlinding(BattleMap& bm, int agent_idx) noexcept;

    // ── Spell-Applied Agent Conditions ────────────────────────────────
    // Add an active spell-applied condition (e.g., Paralyzed from Hold Person).
    // Returns the condition ID for later removal.
    [[nodiscard]] int addAgentCondition(BattleMap& bm, ActiveAgentCondition cond) noexcept;
    // Get all active spell-applied conditions.
    [[nodiscard]] const std::vector<ActiveAgentCondition>& activeAgentConditions() const noexcept;
    // Decrement turns_remaining and handle condition expiration.
    // Returns list of removed condition ids.
    [[nodiscard]] std::vector<int> tickAgentConditions(BattleMap& bm) noexcept;
    // Decrement turns_remaining only for conditions cast by the given caster.
    // Duration is counted in the caster's turns, not absolute turns.
    // Returns list of removed condition ids.
    [[nodiscard]] std::vector<int> tickAgentConditionsForCaster(BattleMap& bm, int caster_idx) noexcept;
    // Remove a condition by id. Fires onConditionEnded (caster kickback) before erasing.
    void removeAgentCondition(BattleMap& bm, int condition_id) noexcept;

    // ── Sleep (SRD 5.2): shake a sleeper awake ──────────────────────────────────
    // "The spell ends on a target if … someone within 5 feet of it takes an action to shake it out of
    // the spell's effect." isSleepCondition: a tracked Incapacitated/Unconscious that the Sleep spell
    // put on a creature. shakeAwakeTargets: the creatures within 5 ft of `actor` under such a
    // condition. shakeAwake ends every Sleep condition on `target` (Unconscious leaves it Prone, RAW);
    // false when `actor` can't act, isn't within 5 ft, or `target` isn't asleep. The engine doesn't
    // spend the Action: the caller's economy does (the GUI's action_used).
    [[nodiscard]] bool isSleepCondition(const BattleMap& bm, const ActiveAgentCondition& c) const;
    [[nodiscard]] std::vector<int> shakeAwakeTargets(const BattleMap& bm, int actor) const;
    bool shakeAwake(BattleMap& bm, int actor, int target) noexcept;

    // After a spell-applied condition ends (a target saved out of it), drop the caster's
    // concentration IFF that was the last target still affected by the same spell. `ended` must
    // already be removed from the ConditionTracker. Shared by the start-of-turn save loop
    // (beginTurn) and the end-of-turn save loop (endTurn / Hold Person).
    void dropCasterConcentrationIfLastTarget(BattleMap& bm, const ActiveAgentCondition& ended) noexcept;

    // ── Restoration spells ────────────────────────────────────────────────
    // Remove Curse: strip every curse-tracked condition (Vistani Curse of Vulnerability/Weakness/
    // Affliction) from the target. Returns the number removed. Ending each curse fires its normal
    // teardown (restores the vulnerability multiplier and rebounds the caster kickback).
    int  cureCurses(BattleMap& bm, int target_idx) noexcept;
    // Greater Restoration: cureCurses + end Charmed + end Petrified + reduce Exhaustion by one level
    // + restore any HP-maximum reduction (vampiric drain). Returns true if anything changed.
    bool greaterRestoration(BattleMap& bm, int target_idx) noexcept;

    // ── Delayed / stored effects (general mechanism) ──────────────────────
    // Detonate a planted delayed-trigger condition by its id: rolls its damage, applies the optional
    // save (delay_requires_save), deals the result to the affected agent, then removes the condition.
    // Powers Quivering Palm and any future stored-effect ability (Delayed Blast Fireball, etc.).
    // Returns the damage dealt, or -1 if the id is not a valid delayed-trigger condition.
    int triggerDelayedEffect(BattleMap& bm, int condition_id) noexcept;

    [[nodiscard]] std::vector<Weapon> getAgentWeapons(const BattleMap& bm, int idx) const noexcept;
    void setAgentWeapons(BattleMap& bm, int idx, std::vector<Weapon> weapons) noexcept;

    [[nodiscard]] std::array<Armor, 6> getAgentArmor(const BattleMap& bm, int idx) const noexcept;
    void setAgentArmor(BattleMap& bm, int idx, std::array<Armor, 6> armor) noexcept;

    // Check if armor piece meets STR requirement for the agent.
    // Returns true if armor has no STR requirement or agent meets it.
    [[nodiscard]] bool canEquipArmor(const BattleMap& bm, int agent_idx, const Armor& armor) const noexcept;

    [[nodiscard]] std::vector<Spell> getAgentSpells(const BattleMap& bm, int idx) const noexcept;
    void setAgentSpells(BattleMap& bm, int idx, std::vector<Spell> spells) noexcept;
    void addSpellToAgent(BattleMap& bm, int idx, Spell s) noexcept;
    void removeSpellFromAgent(BattleMap& bm, int idx, int spell_idx) noexcept;
    // Spell scrolls (SPELL_SCROLLS_PLAN.md S3): erase agent[idx]'s spent scroll rows. A scroll whose
    // spell is still live (a condition, spell effect or terrain effect it made, or the holder's
    // concentration on it) is kept until that ends, so no stored spell index goes stale. Spell
    // tags pointing past an erased row are shifted down; the scroll's own entries are untagged
    // (item_slot -1, uncastable) for sync_item_spells to drop. Returns how many were erased.
    int discardSpentScrolls(BattleMap& bm, int idx) noexcept;
    // Expend one player spell slot of `level` (1-9) for agent[idx], clamped at 0.
    // Used by the GUI Wish flow to charge Wish's own 9th-level slot while the
    // duplicated spell is cast for free (SpellAction.free_cast). No-op for NPCs
    // (they use the N/day system) or out-of-range levels. Returns true if a slot
    // was actually decremented.
    bool spendSpellSlot(BattleMap& bm, int idx, int level) noexcept;

    // Pay for a teleportation spell, which resolves outside executeSpell (the NPC mover above and
    // the GUI's destination pick): an enspelled item pays itself; a granted spell's free cast when
    // `use_grant`, or for a PC with no slot (slot_level 0); otherwise the slot at slot_level, the
    // one-leveled-spell mark, N/day uses and the recharge. False when a PC had nothing to pay with.
    bool payTeleportCast(BattleMap& bm, int idx, int spell_idx, int slot_level, bool use_grant);


    [[nodiscard]] std::vector<Item> getAgentItems(const BattleMap& bm, int idx) const noexcept;
    void setAgentItems(BattleMap& bm, int idx, std::vector<Item> items) noexcept;
    void addItemToAgent(BattleMap& bm, int idx, Item it) noexcept;
    void removeItemFromAgent(BattleMap& bm, int idx, int item_idx) noexcept;

    // Use the carried item in inventory slot `item_slot` on `target_idx` (which may be the user
    // itself). Enforces the item's range (0 ⇒ self only), the user's ability to act, the item's
    // action-economy cost (a BonusAction item spends the Bonus Action; an AttackReplacement item
    // is paid for by the caller out of the Attack action's swing budget), rolls the effect, and
    // decrements/removes the consumed charge. A Heal item restores HP through healAgent, so a
    // potion poured into a downed ally revives it; a Thrown item makes the target roll a DEX save
    // vs 8 + the thrower's DEX modifier + PB and, on a failure, deals its damage and/or applies its
    // condition. Returns a UseItemResult (valid=false ⇒ nothing happened and nothing was spent).
    UseItemResult useItem(BattleMap& bm, int user_idx, int item_slot, int target_idx) noexcept;

    // Burning [Hazard] (Alchemist's Fire). applyBurning is the single entry point — the flame is
    // then ticked for 1d4 Fire at the start of each of the burning creature's turns (beginTurn).
    // extinguishBurning is the SRD's put-it-out action: "you can extinguish fire on yourself by
    // giving yourself the Prone condition and rolling on the ground" — so it drops the creature
    // Prone and clears the flame. Returns false if the creature was not burning.
    void applyBurning(BattleMap& bm, int idx) noexcept;
    bool extinguishBurning(BattleMap& bm, int idx) noexcept;

    // Net escape: "the target or a creature within 5 feet of it must take an action to make a DC 10
    // Strength (Athletics) check, freeing the Restrained creature on a success." `actor_idx` is who
    // makes the check (the netted creature itself, or a helper within 5 ft); `target_idx` is the
    // netted creature. The action cost is the caller's to charge.
    EscapeNetResult escapeNet(BattleMap& bm, int actor_idx, int target_idx) noexcept;

    // Return agent name for logging; "agent[idx]" if idx is out of range.
    [[nodiscard]] std::string agentName(const BattleMap& bm, int idx) const noexcept;

    // NPC spell initialization: set is_npc=true and init uses_max/uses_remaining from spell groups.
    void initNpcSpellGroups(BattleMap& bm, int agent_idx,
                           const std::map<int, std::vector<std::string>>& groups) noexcept;

    // Helper: Check concentration save when target takes damage from a spell.
    // Returns true if concentration was lost, false otherwise.
    // damager_idx (optional): who dealt the damage. When known, a damager with the Mage Slayer feat
    // imposes Disadvantage on the save (Concentration Breaker); the concentrator's own War Caster feat
    // grants Advantage. Pass -1 (default) when the source is environmental / unknown.
    bool checkConcentrationOnDamage(BattleMap& bm, int target_idx, int damage, int damager_idx = -1) noexcept;

    // ── Visibility and Line of Sight ───────────────────────────────────────
    // Compute visibility from one agent to all others on the map.
    // Respects perception range (based on stats + lighting modifiers),
    // line-of-sight, and obscuration effects.
    // Caches results in visibilityMap_ for use by spells/attacks.
    void computeVisibility(BattleMap& bm, int agent_idx) noexcept;

    // Get the cached visibility level between two agents (from last computeVisibility call).
    // Returns Blocked if visibility hasn't been computed for this pair.
    [[nodiscard]] VisibilityLevel getVisibility(int source_idx, int target_idx) const noexcept;

    // True if `viewer` can perceive `target` for targeting purposes: a target with the
    // Invisible condition can only be perceived by a viewer with Truesight or Blindsight
    // whose range reaches it, and an enemy concealed by magical darkness (darknessConceals)
    // not at all. Anything else is perceivable here (geometric line-of-sight is enforced
    // separately). Used by availableAttacks / getBattleObservation so the RL action space and
    // observation agree with the GUI.
    [[nodiscard]] bool canPerceiveTarget(const BattleMap& bm, int viewer_idx, int target_idx) const noexcept;

    // "A creature you can see" (D1): line of sight + canPerceiveTarget + not Blinded (unless
    // Blindsight reaches). The one sight rule for reactions and features. See VisibilityService.
    [[nodiscard]] bool canSee(const BattleMap& bm, int viewer_idx, int target_idx) const noexcept;

    // True if magical darkness hides `target` from `viewer` standing at `viewer_origin`: the target is
    // wholly inside darkness the viewer can't pierce, and the viewer is outside it. Such an enemy
    // can't be targeted by an attack or a single-target spell. See VisibilityService.
    [[nodiscard]] bool darknessConceals(const BattleMap& bm, int viewer_idx, Cell viewer_origin, int target_idx) const noexcept;

    // True when a two-way seal stands between the two agents (rules::sealedApart): a Forcecage BOX
    // (exactly one of them sealed inside — opposite sides of the wall) or Untouchable (exactly one of
    // them untouchable). NO attack, spell, or effect passes between them. Both on the same side → false.
    // The occupant's own teleport-escape is exempt — that is gated separately in teleportAgent.
    [[nodiscard]] bool sealedApart(const BattleMap& bm, int a_idx, int b_idx) const noexcept;

    // True if two placed agents are allies: same NON-zero faction. Faction 0 is
    // neutral/unassigned — every neutral is its own faction, allied with no one
    // (so neutral-vs-neutral is NOT allied). Drives hide-from-enemies, sparing
    // allies from selective AoEs, and restricting heals to allies.
    [[nodiscard]] bool areAllies(const BattleMap& bm, int a_idx, int b_idx) const noexcept;
    // Enlarge/Reduce in Enlarge mode on a willing target (the caster or an ally): no save (MS2).
    [[nodiscard]] bool enlargeIsWilling(const BattleMap& bm, const SpellAction& a) const noexcept {
        return !a.target_indices.empty() && areAllies(bm, a.caster_idx, a.target_indices.front());
    }

    // Stat-block Condition Immunity: true (and logged) if agent_idx is immune to the named
    // condition, in which case the caller must not apply it.
    [[nodiscard]] bool conditionImmune(const BattleMap& bm, int agent_idx,
                                       std::string_view condition_name) const noexcept;
    // Advantage emanation (data-driven, on Spell::grants_advantage_aura): true if agent_idx is
    // inside an active advantage-granting emanation it benefits from — i.e. it is the caster, or
    // a same-faction ally, within the spell's radius of a conscious caster whose persistent
    // emanation is active. Grants Advantage on attack rolls (determineAdvantage) and saving
    // throws (rollSpellSave). Continuous: re-evaluated at each roll, so it follows the caster
    // and ends when the effect is removed (concentration drop / expiry).
    [[nodiscard]] bool hasAdvantageAura(const BattleMap& bm, int agent_idx) const noexcept;
    // Canonical saving-throw modifier for agent_idx vs ability `ab`: ability modifier +
    // proficiency (if proficient) + aura bonuses. Single source of truth for every save site.
    // Not const: rolls Bless's 1d4 (mutates rng_) when the saver is blessed. See the definition.
    [[nodiscard]] int saveModFor(const BattleMap& bm, int agent_idx, SaveAbility_t ab,
                   std::source_location where = std::source_location::current()) noexcept;
    // Indomitable Might (Barbarian L18): a STR saving throw total can't be lower than the
    // Barbarian's STR score. Returns the (possibly raised) total.
    [[nodiscard]] int applyIndomitableMight(const BattleMap& bm, int saver_idx, SaveAbility_t ab, int total) const noexcept;
    // The floor Indomitable Might puts under the save total (INT_MIN when it doesn't apply).
    [[nodiscard]] int indomitableMightFloor(const BattleMap& bm, int saver_idx, SaveAbility_t ab) const noexcept;

    // Vistani Curse of Weakness: true when agent_idx is under a curse imposing Disadvantage on
    // saving throws tied to ability `ab`. Consulted at the combat-relevant save-roll sites. Also
    // Path to the Grave, Lupin Howl, Power Word Pain and Eldritch Hex (GOO Warlock L10: the Hexed
    // creature, on Hex's chosen ability, while its caster concentrates on Hex).
    [[nodiscard]] bool curseSaveDisadvantage(const BattleMap& bm, int agent_idx, SaveAbility_t ab) const noexcept;

    // Ability-scoped save Advantage (Phase 0.3): true when agent_idx has Advantage on saving throws
    // tied to ability `ab` (Stats::save_advantage_mask). Symmetric to curseSaveDisadvantage; consulted
    // at the same save-roll sites. Data-driven so future "Advantage on X saves" buffs reuse it.
    [[nodiscard]] bool saveAdvantageFor(const BattleMap& bm, int agent_idx, SaveAbility_t ab) const noexcept;

    // ── Message logging ────────────────────────────────────────────────────
    // Attach a MessageLogger to receive internal narrative messages (dice rolls,
    // reasons for conditions, etc.). Optional; null = silent.
    void setLogger(MessageLogger* logger) noexcept { ctx_.logger_ = logger; }

    // Set the CombatDecider for decision points (GUI=Python subclass, RL/headless=nullptr).
    void setDecider(CombatDecider* d) noexcept { decider_ = d; }

    // Evoker "safe targets": creatures fully excluded from this caster's AoE spells
    // (no save, no damage, no conditions). Manually selected in the GUI for Evokers now;
    // intended to be auto-populated from the player's party later.
    void setSafeTargets(int caster_idx, std::vector<int> targets) noexcept {
        effects_.setSafeTargets(caster_idx, std::move(targets));
    }
    [[nodiscard]] std::vector<int> getSafeTargets(int caster_idx) const {
        return effects_.getSafeTargets(caster_idx);
    }

    // ── Dice rollers ──────────────────────────────────────────────────────
    // `where` (defaulted at the call site) names the roller for the encounter record's orphan
    // report (Step 5d, E12); it never changes a roll.
    int roll(int sides, int modifier = 0,
             std::source_location where = std::source_location::current());             // 1dN + modifier
    int rollAdvantage(int sides, int modifier = 0,
                      std::source_location where = std::source_location::current());    // max(2dN) + modifier
    int rollDisadvantage(int sides, int modifier = 0,
                         std::source_location where = std::source_location::current()); // min(2dN) + modifier
    // The kept d20 of a D20 Test: adv and dis cancel. Halfling Luck (SPECIES_PLAN.md D10): when
    // `lucky`, each die that shows a natural 1 is rerolled once and the new roll stands (logged
    // under `who`). With lucky false it rolls exactly as roll / rollAdvantage / rollDisadvantage.
    int d20Test(bool lucky, bool adv = false, bool dis = false, std::string_view who = {},
                std::source_location where = std::source_location::current());
    // The same for the creature at idx, Luck read from its species.
    int d20TestFor(const BattleMap& bm, int idx, bool adv = false, bool dis = false,
                   std::source_location where = std::source_location::current());

    // Grant one-shot advantage (adv=true) or disadvantage (adv=false) on the NEXT D20 Test,
    // via pending_advantage_. With no `owner` any d20 takes it (roll(20)/rollToHit). With an
    // `owner` (Tides of Chaos, Lucky) only that creature's own attack roll, spell attack, save vs
    // a spell or Concentration save takes it; anyone else's roll leaves it waiting.
    void grantPendingAdvantage(bool adv = true, int owner = -1) noexcept {
        ctx_.pending_advantage_       = adv ? 1 : -1;
        ctx_.pending_advantage_owner_ = owner;
    }
    // Folds the owner's held grant into a roll's adv/dis flags and logs it. For the D20 Test
    // sites that know who is rolling.
    void foldHeldAdvantage(const BattleMap& bm, int idx, bool& adv, bool& dis) noexcept;

    // ── Core attack mechanics ─────────────────────────────────────────────

    // Check if an attacker is "threatened": it stands within an enemy's melee reach (longest melee
    // weapon, 5 ft minimum), footprint to footprint with line of sight, and that enemy is on the
    // map and not Incapacitated.
    // Returns true if the attacker should have disadvantage on ranged attacks.
    [[nodiscard]] bool isThreatened(const BattleMap& bm, int attacker_idx) const noexcept;

    // Returns indices of non-incapacitated agents within reach_cells of target's footprint.
    // Used for opportunity attack detection (reach_cells = 1 for 5-ft melee reach).
    [[nodiscard]] std::vector<int> threateningAgents(const BattleMap& bm, int target_idx, int reach_cells = 1) const;

    // Roll to hit: fills in the attack-roll fields of an AttackResult.
    // Does NOT roll or apply damage.
    [[nodiscard]] AttackResult rollToHit(const Weapon& w,
                                          const Agent::Stats& attacker,
                                          int target_ac,
                                          bool advantage = false,
                                          bool disadvantage = false,
                                          int exhaustion_level = 0,
                                          bool target_blade_warded = false);

    // Layer 1 specs (WIN_PROB_PLAN.md L1, combat_forecast.hpp): what the rollers below roll, read with
    // no RNG, logging or state change. Each roller builds its spec and rolls it, so a forecast reading
    // the same spec is exact by construction.
    [[nodiscard]] ToHitSpec buildToHitSpec(const Weapon& w, const Agent::Stats& attacker, int target_ac,
                                           bool advantage = false, bool disadvantage = false,
                                           int exhaustion_level = 0, bool target_blade_warded = false) const noexcept;
    [[nodiscard]] DamageSpec buildDamageSpec(const Weapon& w, const Agent::Stats& attacker,
                                             const Agent::Stats& target, bool critical,
                                             bool suppress_positive_mod = false,
                                             const BattleMap* bm = nullptr, int target_idx = -1) const;
    // The Hunter's Mark / Hex rider resolveAttack adds on a hit against the mark (applies = false otherwise).
    [[nodiscard]] MarkRiderSpec buildMarkRiderSpec(const Agent::Stats& attacker, const Agent::Stats& target,
                                                   int target_idx, bool critical) const noexcept;
    [[nodiscard]] SpellAttackSpec buildSpellAttackSpec(const BattleMap& bm, const SpellAction& action, int tgt_idx,
                                                       MetamagicOption applied_metamagic) const;
    [[nodiscard]] SpellSaveSpec buildSpellSaveSpec(const BattleMap& bm, const SpellAction& action, int tgt_idx,
                                                   MetamagicOption applied_metamagic) const;
    // The same, for a spell given directly rather than by action.spell_idx (W2c: the old estimators'
    // loose Spell, e.g. a probe for a save-forcing feature). The index forms delegate here.
    [[nodiscard]] SpellAttackSpec buildSpellAttackSpec(const BattleMap& bm, const SpellAction& action, const Spell& sp,
                                                       int tgt_idx, MetamagicOption applied_metamagic) const;
    [[nodiscard]] SpellSaveSpec buildSpellSaveSpec(const BattleMap& bm, const SpellAction& action, const Spell& sp,
                                                   int tgt_idx, MetamagicOption applied_metamagic) const;
    // The one-shots and species/subclass traits d20TestFor(bm, idx) will meet (held is left 0: the
    // caller decides whether the held grant folds in). trance is the caller's to set too.
    [[nodiscard]] D20Spec d20SpecFor(const BattleMap& bm, int idx) const noexcept;
    // executeSpell's damage spec (L11). `sp` is the cast's resolved copy; `target` null for the
    // area's shared roll (no multiplier). `affinity_avail` / `evocation_avail`: the cast's flags now.
    [[nodiscard]] SpellDamageSpec buildSpellDamageSpec(const BattleMap& bm, const Spell& sp,
                                                       const Agent::Stats& caster, const Agent::Stats* target,
                                                       int tgt_idx, SpellDamageMode mode, bool critical,
                                                       bool affinity_avail, bool evocation_avail) const;
    // The cast-time pieces shared by executeSpell and the forecast.
    [[nodiscard]] static int  upcastExtraDice(const Spell& sp, int slot_level) noexcept;
    [[nodiscard]] static int  cantripExtraDice(const Spell& sp, const Agent::Stats& caster) noexcept;
    static void addPrimaryDice(Spell& sp, int extra, bool heal) noexcept;
    [[nodiscard]] static bool freshAffinityAvailable(const Agent::Stats& caster) noexcept;
    [[nodiscard]] static bool freshEvocationAvailable(const Agent::Stats& caster, const Spell& sp) noexcept;
    [[nodiscard]] static bool potentCantrip(const Agent::Stats& caster, const Spell& sp) noexcept;
    [[nodiscard]] static bool saveZeroesDamage(const Agent::Stats& caster, const Spell& sp) noexcept;
    // Spend Draconic Elemental Affinity on group g if the spec put it there: the CHA bonus, the
    // per-turn flag persisted, the log line. Returns the bonus (0 when it doesn't land here).
    int spendAffinity(BattleMap& bm, int caster_idx, const SpellDamageGroup& g, bool& available);
    // ignore_reach skips the reach / line-of-sight and magical-darkness gates (forecast only).
    [[nodiscard]] AttackAdvSpec buildAttackAdvSpec(const BattleMap& bm, const Attack& action,
                                                   bool with_log = true, bool ignore_reach = false) const;
    // W2b. The automatic on-hit riders of a weapon hit with `w` (the weapon as rolled), read before
    // the roll; resolveAttack and applyAttackResult gate on the same flags.
    [[nodiscard]] OnHitRiderSpec buildOnHitRiderSpec(const BattleMap& bm, const Attack& action,
                                                     const Weapon& w) const;
    // W3b1 (T13). What a hit or a miss with `w` offers the attacker (see AttackOfferSpec), read
    // before the roll; applyAttackResult sets the *_available flags from it. `brutal_strike` is the
    // declared Brutal Strike this roll takes (AttackAdvSpec::brutal_strike).
    [[nodiscard]] AttackOfferSpec buildAttackOfferSpec(const BattleMap& bm, const Attack& action,
                                                       const Weapon& w, bool brutal_strike) const;
    // W3b1 (T13). The choice riders' dice, one builder each, defined beside their appliers; each
    // applier rolls from its builder through rollRiderDice. Sneak Attack's `cost` is the dice its
    // Cunning Strike effects spend. The maneuver die takes the attack's first damage type
    // (`first_type` < 0: none, so it is unscaled).
    [[nodiscard]] RiderDice buildSneakAttackDice(const BattleMap& bm, int attacker_idx, int cost = 0) const;
    [[nodiscard]] RiderDice buildDivineSmiteDice(const BattleMap& bm, int attacker_idx, int target_idx,
                                                 int slot_level) const;
    [[nodiscard]] RiderDice buildEldritchSmiteDice(const BattleMap& bm, int attacker_idx, int target_idx,
                                                   int slot_level) const;
    [[nodiscard]] RiderDice buildPsionicStrikeDice(const BattleMap& bm, int attacker_idx, int target_idx) const;
    [[nodiscard]] RiderDice buildHandOfHarmDice(const BattleMap& bm, int attacker_idx, int target_idx) const;
    [[nodiscard]] RiderDice buildLifedrinkerDice(const BattleMap& bm, int attacker_idx, int target_idx,
                                                 int damage_type) const;
    [[nodiscard]] RiderDice buildBrutalStrikeDice(const BattleMap& bm, int attacker_idx) const;
    [[nodiscard]] RiderDice buildManeuverDice(const BattleMap& bm, int attacker_idx, int target_idx,
                                              bool magic, int first_type) const;
    // Roll a RiderDice: crit_dice on a critical hit, else num_dice, then flat, floor0 and the scale.
    int rollRiderDice(const RiderDice& rd, bool crit) noexcept;
    // W3b3a (U1). A fixed-DC save as `roller` makes it (see FixedSaveRoller), read without rolling.
    // `condition` is the condition a failure brings (condition-save Advantage, Fixed only).
    [[nodiscard]] FixedSaveSpec buildFixedSaveSpec(const BattleMap& bm, int saver_idx, SaveAbility_t ab, int dc,
                                                   FixedSaveRoller roller,
                                                   std::string_view condition = {}) const;
    // The save DCs the condition riders roll against (one formula each, read by roller and forecast).
    [[nodiscard]] static int maneuverSaveDc(const Agent::Stats& s) noexcept;
    [[nodiscard]] static int shieldBashSaveDc(const Agent::Stats& s) noexcept;
    // Rage's damage bonus on this weapon hit (0 when it doesn't apply).
    [[nodiscard]] static int rageDamageBonusFor(const Weapon& w, const Agent::Stats& s,
                                                const Agent::Conditions& c) noexcept;
    // W3a (T3). runWeaponTurn's decisions on the board as it stands (fresh turn): the stages the
    // executor reads one at a time, composed. Mutating steps between them are named in `unmodelled`.
    [[nodiscard]] WeaponTurnPlan buildWeaponTurnPlan(const BattleMap& bm, int agent_idx,
                                                     const NpcStrategyPolicy& policy) const;
    // checkConcentrationOnDamage's save, read without rolling.
    [[nodiscard]] ConcentrationSpec buildConcentrationSpec(const BattleMap& bm, int target_idx,
                                                           int damager_idx = -1) const noexcept;

    // Layer 1 forecasts (WIN_PROB_PLAN W2b, L2-L5): exact distributions read from the specs above.
    // Reactions are not branched (L3); Legendary Resistance is not spent (L5); no Metamagic.
    // ignore_reach: the roll as it would be made if the target were reachable (the old estimators).
    // one_shots_spent (W3b2): a later swing of a turn, after the first roll spent the engine-side
    // one-shots (held advantage, a pending Portent / roll bonus, an armed Portent, Combat Inspiration).
    [[nodiscard]] AttackForecast forecastAttack(const BattleMap& bm, const Attack& action,
                                                bool ignore_reach = false, bool one_shots_spent = false) const;
    // Layer 2 (W3b2, T5-T7): one creature's weapon turn on the board as it stands (after its turn-start
    // features and buff phase, movement seeded), as an exact DP over the swings. The strategy is
    // `strategy`, else the one npcDecide picks, routed as dispatchNpcTurn routes a fresh turn;
    // `forced_target` is a macro-action's target (-1: none). combat_forecast_turn.cpp.
    [[nodiscard]] TurnForecast forecastTurn(const BattleMap& bm, int agent_idx,
                                            std::optional<NpcAutomationStrategy> strategy = std::nullopt,
                                            int forced_target = -1) const;
    // The two halves forecastTurn routes to. forecastWeaponTurn: the W3b2 DP under `policy`, on `bm`
    // as given. forecastSpellTurn (W3b3c, U8-U10; combat_forecast_spell.cpp): runAoeTurn (`aoe`) or
    // runCasterTurn under `strategy`'s intent, the approach, the one cast, or their weapon fallback.
    [[nodiscard]] TurnForecast forecastWeaponTurn(const BattleMap& bm, int agent_idx, const NpcStrategyPolicy& policy,
                                                  TurnForecast f) const;
    [[nodiscard]] TurnForecast forecastSpellTurn(const BattleMap& bm, int agent_idx, NpcAutomationStrategy strategy,
                                                 bool aoe, TurnForecast f, int forced_target = -1) const;
    [[nodiscard]] AttackForecast forecastSpellAttack(const BattleMap& bm, int caster_idx, int target_idx,
                                                     int spell_idx, int slot_level) const;
    [[nodiscard]] SaveForecast   forecastSave(const BattleMap& bm, int caster_idx, int target_idx,
                                              int spell_idx, int slot_level) const;
    // P(target_idx's concentration ends | a damage PMF dealt by damager_idx). hp_cur >= 0 counts a
    // drop to 0 HP as an end too.
    [[nodiscard]] double forecastConcentrationBreak(const BattleMap& bm, int target_idx, const DamagePmf& pmf,
                                                    int damager_idx = -1, int hp_cur = -1, int temp_hp = 0) const;
    // executeSpell's resolved copy of the spell for a cast at slot_level: upcast and cantrip dice.
    [[nodiscard]] Spell resolvedCastSpell(const BattleMap& bm, int caster_idx, int spell_idx, int slot_level) const;

    // ── G5b feats — caster resistance-ignore / treat-1-as-2 (Elemental Adept + Poisoner) ──
    // effectiveMagicDamageMult: the target's multiplier for `type`, but Resistance (0 < m < 1) is
    // lifted to 1.0 when the caster ignores it — Poisoner (Poison, from any source) or Elemental
    // Adept (its chosen elements, spells only). Immunity (0.0) and Vulnerability are untouched (the
    // feats ignore Resistance only, not Immunity). When bm is non-null and target_idx >= 0, the
    // Oath of the Ancients L7 Aura of Warding folds in Resistance to Necrotic/Psychic/Radiant for a
    // target standing in the aura (before the caster-side bypasses, so Elemental Adept can still lift it).
    [[nodiscard]] float effectiveMagicDamageMult(const Agent::Stats& caster, const Agent::Stats& target,
                                                 MagicDamage_t type, bool from_spell,
                                                 const BattleMap* bm = nullptr, int target_idx = -1) const noexcept;
    // effectivePhysicalDamageMult: the target's B/P/S multiplier for `type`, but Resistance (0 < m < 1)
    // is lifted to 1.0 when the attacker has the Boon of Irresistible Offense (Overcome Defenses: your
    // Bludgeoning/Piercing/Slashing damage ignores Resistance). Immunity (0.0) and Vulnerability (2.0)
    // are untouched. Symmetric to effectiveMagicDamageMult; route ALL physical B/P/S multiplier reads
    // on the weapon-damage path through it. When bm is non-null and target_idx >= 0, the Boon of the
    // Night Spirit's Shadowy Form folds in Resistance for a target standing in Dim Light/Darkness.
    [[nodiscard]] float effectivePhysicalDamageMult(const Agent::Stats& attacker, const Agent::Stats& target,
                                                    PhysicalDamage_t type,
                                                    const BattleMap* bm = nullptr, int target_idx = -1) const noexcept;
    // Boon of the Night Spirit — Shadowy Form: true when agent `idx` holds the boon and its current
    // cell is Dim Light/Darkness (grants Resistance to all but Psychic/Radiant, folded into the mults).
    [[nodiscard]] bool shadowyFormActive(const BattleMap& bm, int idx) const noexcept;
    // rollSpellTypeDamage: roll `num_dice` d`die_size`, applying Elemental Adept's "treat a 1 as a 2"
    // for the caster's chosen elements (spells only). Appends each die to `out_dice`; returns the sum.
    // empower_budget: when non-null and > 0, applies Empowered Spell metamagic (see rollDamageDice).
    int rollSpellTypeDamage(const Agent::Stats& caster, MagicDamage_t type,
                            int num_dice, int die_size, std::vector<int>& out_dice, bool from_spell,
                            int* empower_budget = nullptr) noexcept;
    // sorcerousBurstBonusDice: Sorcerous Burst's "roll an 8 on a d8, add another d8". Every 8 in
    // out_dice[first..] (and on each bonus die) adds a d8, up to the caster's spellcasting ability
    // modifier per cast. Appends the bonus dice to `out_dice`; returns their sum.
    int sorcerousBurstBonusDice(const Agent::Stats& caster, MagicDamage_t type,
                              std::vector<int>& out_dice, std::size_t first) noexcept;

    // rollDamageDice: roll `num_dice` d`die_size`, append each die to `out_dice`, return the sum.
    // boost1to2 treats a rolled 1 as a 2 (Elemental Adept), on both initial and rerolled dice.
    // empower_budget: Sorcerer Empowered Spell — when non-null and > 0, reroll the lowest
    // below-average dice (greedy-optimal for expected value), up to the remaining budget,
    // keeping each new roll and decrementing the budget per die rerolled.
    int rollDamageDice(int num_dice, int die_size, std::vector<int>& out_dice,
                       bool boost1to2, int* empower_budget) noexcept;

    // Roll damage dice and populate the damage fields of an existing result.
    // Applies target's damage multipliers (resistance/vulnerability/immunity).
    // Call only when result.hit == true.
    // suppress_positive_mod: drop a positive ability modifier from damage (Cleave mastery —
    // "don't add your ability modifier unless it is negative"). A negative mod still applies.
    void rollDamage(const Weapon& w,
                    const Agent::Stats& attacker,
                    const Agent::Stats& target,
                    AttackResult& result,
                    bool suppress_positive_mod = false,
                    const BattleMap* bm = nullptr,
                    int target_idx = -1);

    // Resolve a complete attack (roll to hit, roll damage, compute result).
    // Pure with respect to the target: computes total_damage / hp_after but does
    // NOT mutate the target's HP. The caller applies and persists the damage.
    // attacker_conditions: attacker's conditions (used for Rage bonus, etc.)
    // bm/target_idx (optional): when supplied, the damage roll can consult the defender's map cell —
    // used by the Boon of the Night Spirit's Shadowy Form (light-gated Resistance). Callers that have
    // the target's index (beginAttack et al.) pass them; the rest fall back to the raw multipliers.
    [[nodiscard]] AttackResult resolveAttack(const Weapon& w,
                                              const Agent& attacker,
                                              const Agent& target,
                                              bool advantage = false,
                                              bool disadvantage = false,
                                              bool suppress_positive_mod = false,
                                              const BattleMap* bm = nullptr,
                                              int target_idx = -1);

    // ── Class feature helpers ────────────────────────────────────────────

    // Get Barbarian Rage damage bonus based on level
    static int getRageDamageBonus(int level) noexcept {
        if (level >= 17) return 4;
        if (level >= 9)  return 3;
        return 2;
    }

    // Grant temporary HP with 5e max() semantics (temp HP never stacks — take the higher).
    // src_idx tags the granting Barbarian for rage-sourced THP (World Tree Vitality of the Tree)
    // so endRage can clear exactly it; pass -1 for any other source, which clears the provenance
    // when this grant wins. No-op if amount does not exceed current temp_hp.
    static void grantTempHp(Agent::Stats& s, int amount, int src_idx = -1) noexcept {
        if (amount > s.temp_hp) { s.temp_hp = amount; s.rage_thp_source_idx = src_idx; }
    }

    // Dark One's Blessing (Fiend Warlock L3): when an enemy drops to 0 HP, every conscious Fiend
    // warlock who either personally felled it (killer_idx == warlock) or is an ally of the killer
    // within 10 ft of the fallen enemy gains CHA-mod + Warlock-level temp HP (min 1). Call once
    // per enemy reduced to 0 HP, from any knockdown site (weapon, spell, etc.).
    void grantDarkOnesBlessing(BattleMap& bm, int victim_idx, int killer_idx) noexcept;

    // ── Warrior of the Elements (Phase 3) ───────────────────────────────────────────────────────

    // Boon of Dimensional Travel — Blink Steps has no dedicated engine entry: it reuses the existing
    // teleport primitives (teleportAgent / isValidTeleportDestination / hasLineOfSight) from the GUI,
    // gated on the blink_steps_available Conditions flag (armed after the Attack/Magic action).

    // Weapon Mastery — Push: a qualifying hit (push_available) shoves the target 10 ft straight
    // away from the attacker (Large or smaller). Clears the flag. Returns feet actually moved.
    int applyPush(BattleMap& bm, int attacker_idx, int target_idx) noexcept;

    // Bonus-action attack sequence management: decrements bonus_attacks_remaining for an agent.
    // Returns true if more attacks are queued, false if sequence is exhausted.
    // Used by Flurry of Blows, Martial Arts, and other bonus-action multi-attacks.
    bool consumeBonusAttack(BattleMap& bm, int agent_idx) noexcept;

    // ── Bonus-action budget (general action economy) ─────────────────────
    // Every feature with a Bonus Action cost goes through these. The budget refills to
    // bonus_actions_max at the start of each turn (beginTurn + runRound). A feat that
    // grants an extra bonus action simply raises bonus_actions_max.
    [[nodiscard]] bool hasBonusAction(const BattleMap& bm, int agent_idx) const noexcept;
    // Spend one bonus action if available; returns true if spent, false if none remained.
    bool spendBonusAction(BattleMap& bm, int agent_idx) noexcept;
    // Refill bonus_actions_remaining = bonus_actions_max for the agent (start of turn).
    void resetBonusActions(BattleMap& bm, int agent_idx) noexcept;

    // ── Bardic Inspiration ────────────────────────────────────────────────

    // Combat Inspiration AC mode (Valor Bard L3+, any held die): check if rolling the held
    // die + adding it to the target's AC would flip a hit to a miss. Actor must hold a die,
    // action must have hit, attack is not a crit. Returns true if the die WOULD flip the hit.
    bool canCombatInspirationAC(const BattleMap& bm, const Attack& action, const AttackResult& r) const;

    // Combat Inspiration AC mode apply: roll the held die, consume it, spend the reaction. Returns
    // the rolled value on success, or -1 on failure (no die, reaction already spent). The caller
    // compares the rolled value to the attack roll to determine if the hit is negated.
    int applyCombatInspirationAC(BattleMap& bm, int reactor_idx) noexcept;

    // Apply the chosen Command word to a target that failed its save vs the Command spell.
    // word: 0=Drop, 1=Flee, 2=Grovel, 3=Halt, 4=Approach; -1 (an automated cast, no word chosen)
    // picks one with npcCommandWord, anything else defaults to Halt. Reuses
    // existing mechanics: Drop = drop-weapons + Disarmed (until the bard's next turn); Flee/Approach
    // = a 1-turn movement restriction relative to the bard; Grovel = Prone; Halt = Incapacitated for
    // one turn. The movement/incapacitation conditions are keyed to bard_idx with a 1-turn duration so
    // they expire as the bard's next turn begins (tickAgentConditionsForCaster).
    void applyCommandEffect(BattleMap& bm, int bard_idx, int target_idx, int word) noexcept;

    // ── Banishment (Banishment spell; Arcane Archer Banishing Shot) ───────
    // Banish target_idx: a tracked "Banished" condition = Untouchable + Incapacitated (Speed 0,
    // concentration broken). `turns` ticks at source_idx's turn starts (tickAgentConditionsForCaster):
    // the spell passes the caster and its duration (concentration drop ends it early); Banishing
    // Shot passes the TARGET as source with turns = 2, i.e. "until the end of its next turn".
    // On any end path the creature reappears in its space, or the nearest unoccupied one. With
    // sends_home, an Aberration/Celestial/Elemental/Fey/Fiend whose banishment runs its full
    // duration is instead removed from play. Returns the condition id, or -1 if none was applied.
    int banish(BattleMap& bm, int target_idx, int source_idx, int turns,
               bool sends_home = false, int spell_idx = -1) noexcept;
    // Put a creature whose banishment ended back on the board (its space, else the nearest free one).
    void returnFromBanishment(BattleMap& bm, int idx) noexcept;

    // ── Rest and Recovery ────────────────────────────────────────────────
    // Apply long rest to all agents: restore spell slots, resources, Portent Dice, etc.
    void applyLongRest(BattleMap& bm) noexcept;

    // Apply short rest to all agents: restore short-rest resources (Warlock Pact Magic
    // slots, Monk Ki, etc.). Does not restore long-rest-only resources.
    void applyShortRest(BattleMap& bm) noexcept;

    // ── High-level BattleMap integration ─────────────────────────────────

    // Validate an Attack (range + LoS), then call resolveAttack and
    // write the updated target stats back into the BattleMap.
    // Returns an invalid AttackResult (valid==false) if the action is illegal.
    [[nodiscard]] AttackResult executeAction(BattleMap& bm,
                                              const Attack& action);

    // executeAction is split so a defender reaction (Shield) can fire between the roll and damage:
    //   determineAdvantage → validate the attack + compute advantage/disadvantage + pre-roll snapshots
    //     into `s` (returns false for an illegal/blocked attack; STOPS before the roll — the caller
    //     then does s.r = resolveAttack(...)).
    //   applyAttackResult → phase B: apply the rolled result's consequences (on-hit/on-miss riders,
    //     damage, concentration, conditions, downstate). Re-fetches working stats fresh, so a Shield
    //     cast in the window is reflected. Both are also the building blocks of beginAttack (3b).
    [[nodiscard]] bool determineAdvantage(BattleMap& bm, InFlightAttack& s);
    [[nodiscard]] AttackResult applyAttackResult(BattleMap& bm, InFlightAttack& s);
    //   rollInFlightAttack → the roll (resolveAttack) + post-roll promotions, between the two phases.
    void rollInFlightAttack(BattleMap& bm, InFlightAttack& s);
    // Shadowy Dodge plumbing shared by the inline and suspendable attack paths.
    void takeShadowyDodge(BattleMap& bm, InFlightAttack& s);
    void shadowyDodgeFollowUp(BattleMap& bm, int idx, int col, int row);
    [[nodiscard]] std::vector<ReactionOption> shadowyDodgeTeleportOptions() const;

    // The defender's OnHit reaction options against a just-resolved attack: Shield (negate, if its
    // +5 AC would flip the hit to a miss) and Uncanny Dodge (halve the damage). Both cost the
    // defender's one reaction, so the menu offers at most one effective choice. Shared by the inline
    // (auto/RL) and suspendable (advanceAttack/GUI) paths so they gate identically; always ends with
    // Skip when any real option exists (empty otherwise).
    [[nodiscard]] std::vector<ReactionOption> defenderOnHitOptions(const BattleMap& bm,
                                                                   const Attack& action,
                                                                   const AttackResult& r) const;

    // Defender OnHit reaction vs an attack (Uncanny Dodge folded in).
    // Called right after the attack roll resolves, BEFORE any damage/concentration. If the target can
    // cast Shield (its +5 AC turns the hit into a miss) or use Uncanny Dodge (halve the damage), offer
    // the reaction; on accept, spend the resource+reaction and either negate the hit (Shield → r.hit
    // false, no damage/concentration; per DM ruling a genuine miss) or halve r.total_damage (Uncanny
    // Dodge). Auto/RL path (inline via decider_); the GUI suspend path arrives with beginAttack (3b).
    // Returns true iff a reaction fired (the caller must then re-fetch the target's stats, since this
    // mutates the target's slot/AC/reaction and executeAction re-persists a pre-window snapshot).
    bool maybeDefenderOnHitInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Rogue Uncanny Dodge (L5+): can this target halve an attack's damage right now (reaction free,
    // not incapacitated, alive)? Eligibility gate for the OnHit defender window.
    [[nodiscard]] bool canUncannyDodge(const BattleMap& bm, int target_idx) const;

    // Apply Uncanny Dodge: halve r.total_damage (round down), spend the reactor's reaction, and record
    // the reduction in r.damage_breakdown (negative). Re-validates canUncannyDodge. Returns true on use.
    bool applyUncannyDodge(BattleMap& bm, int reactor_idx, AttackResult& r);

    // Superior Hunter's Defense (Hunter Ranger L15) — OnHit defender reaction. When the Hunter takes
    // damage it may spend its reaction to resist (halve) that damage. Eligibility + apply mirror
    // Uncanny Dodge; the "Resistance to that type until end of turn" persistence is v1-simplified to
    // the triggering instance (see known_limitations.md).
    [[nodiscard]] bool canSuperiorHunterDefense(const BattleMap& bm, int target_idx) const;
    bool applySuperiorHunterDefense(BattleMap& bm, int reactor_idx, AttackResult& r);
    // Horde Breaker (Hunter L3): the creatures the armed extra attack may strike — not the original
    // target, not an ally, alive and in play, within 5 ft of the original target, not yet attacked
    // this turn, and within reach + line of sight of the armed weapon. Empty when not armed.
    [[nodiscard]] std::vector<int> hordeBreakerTargets(const BattleMap& bm, int attacker_idx) const;

    // ── Beast Master (Ranger subclass) — Primal Companion action economy (D9) ───────────────
    // Umbral Sight (L3): `viewer` sees the Gloom Stalker `ranger_idx` only by Darkvision — every cell of
    // the Ranger in (non-magical) Darkness, the viewer an enemy with Darkvision reaching it and no
    // Truesight / Blindsight / Devil's Sight that would — so the Ranger is Invisible to it.
    [[nodiscard]] bool umbralSightHides(const BattleMap& bm, int viewer_idx, int ranger_idx) const;
    // Shadowy Dodge (L15): when a creature makes an attack roll against the Ranger, its Reaction imposes
    // Disadvantage on that roll (before the d20); afterwards, hit or miss, it may teleport up to 30 ft to
    // an unoccupied space it can see.
    [[nodiscard]] bool canShadowyDodge(const BattleMap& bm, int defender_idx, int attacker_idx) const;
    bool applyShadowyDodge(BattleMap& bm, int defender_idx);
    [[nodiscard]] bool isShadowyDodgeDestination(const BattleMap& bm, int idx, Cell dest) const;
    // The automated destination (D6): the nearest legal cell that, for every enemy, is out of its reach
    // or out of its line of sight. {-1,-1} when there is none, or when the Ranger already stands in one.
    [[nodiscard]] Cell shadowyDodgeDestination(const BattleMap& bm, int idx) const;
    bool shadowyDodgeTeleport(BattleMap& bm, int idx, Cell dest);
    // Shared teleport-space test: within range_cells of idx, unoccupied, legal, and seen (not its own).
    [[nodiscard]] bool isSeenTeleportSpace(const BattleMap& bm, int idx, Cell dest, int range_cells) const;
    // Steel Wind Strike (T7.2): a cell idx may land on after the strikes — a seen teleport space
    // (isSeenTeleportSpace, no range from idx) whose footprint is within within_ft of one of
    // `targets` (hit or missed, alive or not, but not removed from play).
    [[nodiscard]] bool isStrikeLandingCell(const BattleMap& bm, int idx, const std::vector<int>& targets,
                                           Cell dest, int within_ft) const;
    // The automated pick: the landing cell nearest idx's current space ({-1,-1} when none).
    [[nodiscard]] Cell strikeLandingCell(const BattleMap& bm, int idx, const std::vector<int>& targets,
                                         int within_ft) const;

    // Beguiling Defenses (Archfey Warlock L10) — OnHit defender reaction. After a creature the warlock
    // can see hits it, the warlock may reduce the damage by half AND force the attacker to make a WIS
    // save vs the warlock's CHA spell save DC; on a failure the attacker takes Psychic damage equal to
    // the (halved) damage the warlock takes. Costs the reaction plus one "Beguiling Defenses" use, or —
    // when that use is spent — a Pact Magic slot (no action) to restore it. canBeguilingDefenses gates
    // patron/level/reaction/alive + a use-or-slot; applyBeguilingDefenses halves r, spends the cost,
    // and applies the reflected Psychic. (The separate Charmed immunity lives in applyCharmed.)
    [[nodiscard]] bool canBeguilingDefenses(const BattleMap& bm, int target_idx) const;
    bool applyBeguilingDefenses(BattleMap& bm, int reactor_idx, const Attack& action, AttackResult& r);

    // Battle Master Parry — OnHit defender reaction. When a melee attack damages the Battle Master, it
    // may spend its reaction + 1 Superiority Die to reduce the damage by (die roll + DEX modifier).
    // canParry gates class/die/reaction/alive; the melee-attack check is applied at the call site.
    [[nodiscard]] bool canParry(const BattleMap& bm, int defender_idx) const;
    bool applyParry(BattleMap& bm, int reactor_idx, AttackResult& r);

    // Monk Deflect Attacks (L3+) — OnHit defender reaction. When hit by an attack that deals
    // Bludgeoning/Piercing/Slashing damage, spend the reaction to reduce that damage by
    // 1d10 + DEX modifier + Monk level. At L13 (Deflect Energy) it applies to an attack of ANY
    // damage type. canDeflectAttacks gates class/level/reaction/alive; the damage-type gate (and the
    // L13 widening) is enforced inside applyDeflectAttacks and at the offer site. No Focus cost for the
    // reduction; the redirect-as-a-ranged-attack clause is deferred (see known_limitations.md).
    [[nodiscard]] bool canDeflectAttacks(const BattleMap& bm, int defender_idx) const;
    bool applyDeflectAttacks(BattleMap& bm, int reactor_idx, AttackResult& r);

    // Defensive Duelist (feat) — OnHit defender reaction. When a creature HITS the target with a MELEE
    // attack and the target wields a Finesse melee weapon, it may add its Proficiency Bonus to AC against
    // that attack, possibly flipping the hit to a miss. Like Shield: offered only on a non-crit hit whose
    // +PB could actually flip the outcome, and only with the reaction free. On accept the caller sets
    // r.hit = false (a genuine miss, per the same DM ruling as Shield).
    [[nodiscard]] bool canDefensiveDuelist(const BattleMap& bm, const Attack& action, const AttackResult& r) const;

    // Apply Defensive Duelist: spend the reactor's reaction. Re-validates nothing (the caller gated via
    // canDefensiveDuelist) beyond the reaction; the caller flips r.hit. Returns true iff the reaction fired.
    bool applyDefensiveDuelist(BattleMap& bm, int reactor_idx) noexcept;

    // War Domain Guided Strike eligibility for one cleric vs a just-missed attack: WarDomain L3+ with a
    // Channel Divinity use, and either the attacker itself or an ally within 30 ft whose reaction is
    // free. The miss must not be a natural 1. Used to set guided_strike_available (GUI) and to enumerate
    // OnMiss reactors (maybeGuidedStrikeInline).
    [[nodiscard]] bool canGuidedStrike(const BattleMap& bm, const Attack& action, int cleric_idx) const;

    // War Domain Guided Strike — the OnMiss sibling of maybeGuidedStrikeInline's Riposte counterpart
    // (auto/RL only; the GUI gets the deferred-flag prompt via guided_strike_available). On a miss,
    // enumerates eligible War Clerics, builds a ReactionCtx{OnMiss} with a Feature("GuidedStrike")
    // option for each, asks decider_->chooseReaction, and on accept calls applyGuidedStrike (+10, may
    // turn the miss into a hit). Called from executeAction AFTER applyAttackResult and BEFORE
    // maybeRiposteInline (a guided hit forecloses the defender's riposte). Returns true iff it fired.
    bool maybeGuidedStrikeInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Battle Master Riposte — the OnMiss sibling of maybeDefenderOnHitInline (auto/RL only; the GUI,
    // with no decider, gets the deferred-flag prompt via riposte_available). Gated on the defender's
    // riposte_available flag (set by applyAttackResult on a melee miss); builds a ReactionCtx{OnMiss}
    // with a Feature("Riposte") option, asks decider_->chooseReaction, and on accept calls applyRiposte.
    // Called from executeAction AFTER applyAttackResult, so the riposte is a fresh top-level attack
    // (no nesting / decision stack). Returns true iff a riposte was made.
    bool maybeRiposteInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Sentinel feat (Guardian) eligibility for one bystander vs an attack just made against someone
    // else: the bystander has the Sentinel feat, its reaction is free, it's alive/not incapacitated,
    // it wields a melee weapon, the attacking creature is within its 5 ft reach, and neither the
    // attacker nor the attack's target is itself (RAW: the target must not have the Sentinel feat).
    // Used to set sentinel_guard_available (GUI) and to enumerate OnAllyAttacked reactors
    // (maybeSentinelGuardInline).
    [[nodiscard]] bool canSentinelGuard(const BattleMap& bm, const Attack& action, int sentinel_idx) const;

    // Sentinel Guardian (OnAllyAttacked) — the bystander sibling of maybeRiposteInline (auto/RL only;
    // the GUI gets the deferred-flag prompt via sentinel_guard_available). After an attack resolves,
    // enumerates eligible Sentinels adjacent to the attacker, builds a ReactionCtx{OnAllyAttacked} with
    // a Feature("SentinelGuard") option, asks decider_->chooseReaction, and on accept calls
    // applySentinelGuard (a melee attack back at the attacker). Called from executeAction AFTER the
    // attack fully resolves; resolving_sentinel_guard_ suppresses a guard-of-a-guard (the counter-attack
    // would otherwise re-open this window). Returns true iff a guard was made.
    bool maybeSentinelGuardInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Paladin Oath of Vengeance — Soul of Vengeance (L15). Eligibility: pal_idx is an L15+ Vengeance
    // paladin with an active Vow of Enmity on action.attacker_idx, a free reaction, and a melee weapon,
    // with the sworn foe within 5 ft. Fires on the sworn foe's hit OR miss (keys on the attack, not its
    // outcome). Sets soul_of_vengeance_available (GUI) and enumerates the auto/RL reactor.
    [[nodiscard]] bool canSoulOfVengeance(const BattleMap& bm, const Attack& action, int pal_idx) const;
    // Auto/RL sibling of maybeSentinelGuardInline for Soul of Vengeance; shares resolving_sentinel_guard_
    // as the reaction-nesting guard. Called from executeAction after the attack fully resolves.
    bool maybeSoulOfVengeanceInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Glorious Defense (Paladin Oath of Glory L15) — OnHit reaction. pal_idx (the reacting paladin,
    // possibly the hit creature itself or a bystander within 10 ft) adds +CHA (min 1) to the hit
    // creature's AC vs this attack; offered only when that boost flips the hit to a miss. On the miss,
    // the paladin counter-attacks the attacker if in range. Uses = CHA mod / long rest.
    [[nodiscard]] bool canGloriousDefense(const BattleMap& bm, const Attack& action,
                                          const AttackResult& r, int pal_idx) const;
    bool applyGloriousDefense(BattleMap& bm, int pal_idx, const Attack& action, AttackResult& r);
    // Auto/RL bystander scan for the protect-an-ally case (the self case flows through the defender
    // OnHit window). Called in executeAction's pre-damage OnHit window.
    bool maybeGloriousDefenseInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Interception fighting style (OnAllyAttacked bystander damage-reduction). RAW 2024: when a creature
    // you can see hits a target OTHER than you within 5 ft of you with an attack roll, you may use your
    // reaction to reduce that target's damage by 1d10 + PB (min 0); you must be holding a Shield or a
    // Simple/Martial weapon. canIntercept gates one bystander: has the Interception feat, reaction free,
    // alive/not incapacitated, holding a shield-or-weapon, within 5 ft of the (still-standing) target,
    // can perceive the attacker, and != attacker/target. Modeled as a post-hit heal-back (mirrors
    // applyProtectiveField), so v1 cannot save a target dropped to 0 by the hit (see known_limitations).
    [[nodiscard]] bool canIntercept(const BattleMap& bm, const Attack& action,
                                    int interceptor_idx, int damage_taken) const;

    // Interception (OnAllyAttacked) — the damage-reduction sibling of maybeSentinelGuardInline (auto/RL
    // only; the GUI scans via can_intercept + _offer_interception). After a hit resolves, enumerates
    // eligible interceptors within 5 ft of the target, offers a ReactionCtx{OnAllyAttacked}, and on accept
    // calls applyInterception. Called from executeAction AFTER the attack applies. Returns true iff used.
    bool maybeInterceptionInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Spell-attack analog of the weapon to-hit roller. Re-fetches caster/target/agents from `bm`,
    // applies the same advantage/disadvantage conditions executeSpell's AttackRoll branch used, rolls
    // the d20 (+ Seeking reroll if applied_metamagic), and returns the resolved to-hit. Pulled out of
    // executeSpell so a single-target attack spell can roll the to-hit ahead of the OnHit Shield window
    // (advanceCast) and have executeSpell consume the same roll (the spell analog of resolveAttack).
    SpellToHit rollSpellAttack(BattleMap& bm, const SpellAction& action, int tgt_idx,
                               MetamagicOption applied_metamagic);

    // Spell-save analog of rollSpellAttack. Re-fetches caster/target/agents,
    // reproduces executeSpell's Save-branch advantage/disadvantage (target conditions + Heightened +
    // Eldritch Strike [CONSUMES the tag, exactly once] + Danger Sense) and the paralyzed/stunned/
    // unconscious STR/DEX auto-fail, rolls the d20, and returns the resolved SpellSave. Does NOT roll
    // damage or apply conditions. Pulled out of executeSpell so a Save-type spell can pre-roll every
    // target's save ahead of the OnSaveFail window (advanceCast) and have executeSpell consume the same
    // (possibly rerolled) result.
    SpellSave rollSpellSave(BattleMap& bm, const SpellAction& action, int tgt_idx,
                            MetamagicOption applied_metamagic);

    // Would casting Shield flip this spell-attack hit to a miss, and can the target do it right now?
    // Value-based sibling of shouldOfferDefenderShield (which takes a weapon AttackResult).
    [[nodiscard]] bool shouldOfferSpellShield(const BattleMap& bm, int tgt_idx,
                                              const SpellToHit& th) const;

    // Inline defender Shield vs a spell attack (auto/RL path + GUI multi-beam). Mirrors
    // maybeDefenderOnHitInline: if shouldOfferSpellShield, decide via decider_ when one is installed
    // (RL/headless/tests), else AUTO-TAKE the Shield (GUI multi-beam attack spells have no per-beam
    // decision cursor yet — documented in known_limitations.md). On accept, applyShield + recompute
    // th.hit against the new (+5) AC. Returns true iff Shield was cast. NOT used for the single-target
    // GUI case — that suspends at the OnHit window in advanceCast instead.
    bool maybeDefenderShieldInlineSpell(BattleMap& bm, const SpellAction& action, int tgt_idx,
                                        SpellToHit& th);

    // ── Initiative ────────────────────────────────────────────────────────
    //
    // Roll initiative for every living agent in the BattleMap (hp_cur > 0).
    // Each roll is d20 + DEX modifier [+ prof_bonus if initiative_prof].
    // Returns entries sorted descending by total; ties broken by modifier
    // then by agent_idx.  Call once at combat start; reuse the order for
    // all subsequent runRound() calls.
    std::vector<InitiativeEntry> rollInitiative(const BattleMap& bm);

    // ── Ravenloft items (RAVENLOFT_ITEMS_PLAN.md M6 / M10) ─────────────────
    // An item regains one expended spell slot (the Rod of the Pact Keeper), once per long rest.
    // Returns the slot level regained, 0 if nothing could be.
    int regainSlotFromItem(BattleMap& bm, int idx) noexcept;
    // Single-agent Initiative roll for deploying on-deck reinforcements (see .cpp).
    InitiativeEntry rollInitiativeFor(const BattleMap& bm, int agent_idx);

    // Alert (Origin feat) — Initiative Swap: immediately after rolling Initiative, swap
    // your Initiative with a willing ally's. Returns a copy of `order` with the two agents'
    // totals exchanged and re-sorted; returns it unchanged if either index is absent.
    // (The willing-ally / not-Incapacitated constraint is left to the caller/GUI.)
    std::vector<InitiativeEntry> swapInitiative(std::vector<InitiativeEntry> order,
                                                int agent_a, int agent_b) const;

    // ── Round execution ───────────────────────────────────────────────────
    //
    // Execute one full combat round from a caller-supplied list of turns.
    //
    // For each TurnActions entry (in the order supplied):
    //   1. Skip the turn entirely if the agent's hp_cur <= 0 (incapacitated).
    //   2. Call agent->action().
    //      If an Attack is attached, resolve it via executeAction().
    //      The targeted agent's reaction() is then triggered.
    //   3. Call agent->bonusAction().
    //      Same: resolve the Attack if present, trigger target's reaction().
    //   4. Call agent->walk().
    //   5. Call agent->fly().
    //
    // Callers are responsible for ordering the turns (initiative).
    //
    // Returns one AttackResult per resolved Attack (hits and misses).
    std::vector<AttackResult> runRound(BattleMap& bm,
                                       const std::vector<TurnActions>& turns);

    // ── Spell mechanics ───────────────────────────────────────────────────

    // Execute a spell cast: validates range/LoS, rolls to hit or saving throw,
    // applies damage/healing to each target, and writes stats back into the map.
    // For duration > 1, also pushes an ActiveEffect (apply per-turn via tickEffects).
    // Returns an invalid SpellResult (valid==false) if the action is illegal.
    [[nodiscard]] SpellResult executeSpell(BattleMap& bm,
                                           const SpellAction& action);
    // executeSpell's body; executeSpell adds the Time Stop check on the resolved targets (SP7).
    [[nodiscard]] SpellResult executeSpellBody(BattleMap& bm, const SpellAction& action);

    // Drop concentration for the given agent: removes terrain, spell effects, conditions.
    [[nodiscard]] DropConcentrationResult dropConcentration(BattleMap& bm, int agent_idx);

    // Hunter's Mark / Hex — moving the mark: if the marked creature drops to 0 HP while the caster
    // still concentrates on the spell, the caster can take a Bonus Action to move the mark to a new
    // creature it can see within 90 ft. canMoveHuntersMark is the gate for offering the option (no
    // target yet); canMoveHuntersMarkTo adds the target test; moveHuntersMark spends the Bonus
    // Action and retargets the rider.
    [[nodiscard]] bool canMoveHuntersMark(const BattleMap& bm, int caster_idx) const;
    [[nodiscard]] bool canMoveHuntersMarkTo(const BattleMap& bm, int caster_idx, int target_idx) const;
    bool moveHuntersMark(BattleMap& bm, int caster_idx, int target_idx);

    // Dispel Magic (Phase 4): end ongoing magical effects on target_idx. Each attached
    // ActiveAgentCondition / ActiveSpellEffect (and terrain at the target's cell) is ended
    // automatically if its cast level <= slot_level; otherwise the caster rolls d20 +
    // spellcasting ability modifier vs DC 10 + the effect's level. Everything ended routes
    // through the onConditionEnded / removeSpellEffect teardown so buffs (Aid HP, Haste AC,
    // Haste lethargy) are reversed correctly. If a dispelled effect's original caster is left
    // concentrating on a spell with no remaining footprint, that concentration flag is cleared.
    // Dispatched from executeSpell when Spell::dispels_magic is set.
    void dispelMagic(BattleMap& bm, int caster_idx, int target_idx, int slot_level) noexcept;

    // Cell-aimed Dispel Magic: ends ongoing area magic (persistent spell zones like Hunger of
    // Hadar / Cloudkill and spell-sourced difficult terrain like Web / Grease / Spike Growth)
    // whose footprint covers (col, row). One dispel attempt per distinct source spell — success
    // removes that spell's ENTIRE map footprint (both its zone and its terrain), not just the
    // clicked cell — mirroring dispelMagic's auto-end-or-check rule and concentration cleanup.
    // Dispatched from executeSpell when dispels_magic is set and no creature target was aimed.
    void dispelMagicAtCell(BattleMap& bm, int caster_idx, int col, int row, int slot_level) noexcept;

    // Dispel Magic candidate enumeration for the GUI picker — the dispellable ongoing spells on a
    // creature (dispelCandidatesOnAgent) or overlapping a cell (dispelCandidatesAtCell), grouped so
    // each entry is one spell (one roll). No dice rolled and nothing removed — read-only.
    [[nodiscard]] std::vector<DispelCandidate>
        dispelCandidatesOnAgent(BattleMap& bm, int caster_idx, int target_idx) noexcept;
    [[nodiscard]] std::vector<DispelCandidate>
        dispelCandidatesAtCell(BattleMap& bm, int caster_idx, int col, int row) noexcept;

    // Dispel exactly the chosen structures (the picker's selection): the ids are looked up, grouped
    // by source spell, and each group gets ONE auto-end-or-check roll; success removes the group's
    // structures and clears a now-empty concentration. Handles both creature effects (conditions +
    // anchored effects) and area effects (zones + terrain) uniformly. Dispatched from executeSpell
    // when a dispels_magic cast carries a selection.
    void dispelSelected(BattleMap& bm, int caster_idx,
                        const std::vector<int>& condition_ids,
                        const std::vector<int>& spell_effect_ids,
                        const std::vector<int>& terrain_ids, int slot_level) noexcept;

    // Apply one candidate: roll (auto-end at level<=slot, else d20 + spellcasting mod vs DC 10+level)
    // and, on success, remove its structures and clear a now-empty concentration. Returns success.
    bool applyDispelCandidate(BattleMap& bm, int caster_idx,
                              const DispelCandidate& candidate, int slot_level) noexcept;

    // Shared post-dispel cleanup: for each (owner, spell_idx) whose footprint a dispel just ended,
    // clear that caster's concentration flag only if NOTHING owned by that pair remains anywhere.
    void endDispelledConcentration(
        BattleMap& bm, const std::vector<std::pair<int,int>>& ended_owner_spell) noexcept;

    // Drop concentration for every concentrating agent (e.g. on End Combat).
    void clearAllConcentration(BattleMap& bm);

    // Grave Domain — Sentinel at Death's Door (L6, Reaction, WIS-mod uses per Long Rest): when the
    // cleric, or a Bloodied ally it can see within 60 ft, is hit by a weapon attack, halve the damage
    // (round down); a Critical Hit's crit effects are canceled first (the base damage is re-rolled as
    // a normal hit and r.crit_canceled is set). Scope matches Uncanny Dodge: it halves the hit as
    // rolled, not riders added after the reaction.
    [[nodiscard]] bool canSentinelAtDeathsDoor(const BattleMap& bm, int cleric_idx, int target_idx) const;
    bool applySentinelAtDeathsDoor(BattleMap& bm, int cleric_idx, const Attack& action, const Weapon& w,
                                   AttackResult& r);
    bool maybeSentinelAtDeathsDoorInline(BattleMap& bm, const Attack& action, const Weapon& w, AttackResult& r);
    [[nodiscard]] std::vector<int> sentinelAtDeathsDoorReactors(const BattleMap& bm, const Attack& action,
                                                                const AttackResult& r) const;

    // Spend a named class resource (e.g. "War Priest", "Superiority Dice"). Returns true if the
    // agent had >= amount and it was spent. Generic so any feature (War Priest bonus attack, Battle
    // Master maneuvers, …) can pay its cost; the actual attack goes through executeAction.
    bool spendResource(BattleMap& bm, int idx, const std::string& name, int amount = 1) noexcept;
    // Fighter Action Surge (Step 5c C13, ported from the GUI): spend a use, clear action_used so one more
    // Action can be taken this turn, and mark action_surge_used_this_combat. False if not a Fighter or
    // no use is left.
    bool useActionSurge(BattleMap& bm, int idx) noexcept;
    // Haste's extra action (Step 5c.3, ported from the GUI's Haste Action button): spend the turn's
    // haste_action_available and regain the Action, limited RAW to one weapon attack, Dash, Disengage,
    // Hide or Utilize (the caller keeps to that). False if the creature has no Haste action this turn.
    bool useHasteAction(BattleMap& bm, int idx) noexcept;
    // War Domain War Priest (Step 5c C13, ported from the GUI): a War Cleric L3+ with a War Priest use
    // and its Bonus Action free may make one weapon attack as a Bonus Action. useWarPriest makes it
    // (slot "bonus"), spending the Bonus Action, and the use only when the attack is valid.
    [[nodiscard]] bool canWarPriest(const BattleMap& bm, int idx) const noexcept;
    AttackResult useWarPriest(BattleMap& bm, int idx, int target_idx, int weapon_idx);

    // Tick the given agent's terrain at the start of their turn. Decrements durations,
    // removes expired effects, and clears concentration if a concentration terrain expired.
    [[nodiscard]] TerrainTickResult tickTerrainForTurn(BattleMap& bm, int agent_idx);

    // Phase 3: Tick light effects (Darkness, fog, etc.) at turn start. Expires effects by turns_remaining,
    // re-evaluates blinding for all agents if any expire.
    void tickLightEffectsForTurn(BattleMap& bm, int agent_idx) noexcept;

    // ── Contested physical actions (combat_contested.cpp) ──────────────────
    // Shove / Grapple / Grapple Escape / Pick Lock / Break Door: one creature's check
    // against another creature's check or a fixed object DC. Split out of
    // combat_riders.cpp per COMBAT_REFACTOR_PLAN.md R4 — they are neither on-hit riders
    // nor reactions. Stateless, hence a TU and not a sub-engine class; see that file's
    // header. applyTelekineticShove below is deliberately NOT one of these (save, not
    // contested check) and lives in combat_feats.cpp.

    // Execute a shove attempt (bonus action, contested Athletics check).
    // Attacker vs target Athletics/Acrobatics (target chooses higher).
    // On success: either push 5ft or knock prone based on knock_prone flag.
    [[nodiscard]] ShoveResult executeShove(BattleMap& bm,
                                           const ShoveAction& action);

    // Pick a door's lock with a Sleight of Hand check: roll(20) + the agent's
    // sleightOfHand() vs the door's lock_dc. On success the mundane lock is removed
    // via BattleMap::unlockDoor (the door stays closed until opened). An Arcane Lock
    // cannot be picked. door_id is the Door::id (not the doors_ index).
    [[nodiscard]] PickLockResult attemptPickLock(BattleMap& bm, int agent_idx, int door_id);

    // Force a door with a Strength (Athletics) check: roll(20) + the agent's athletics()
    // vs the door's break_dc (+10 while an Arcane Lock is active). On success the door is
    // smashed off its frame via BattleMap::breakDoor (permanently open; no lock survives).
    // Unlike picking, this works on a locked or arcane-locked door. door_id is the Door::id.
    [[nodiscard]] BreakDoorResult attemptBreakDoor(BattleMap& bm, int agent_idx, int door_id);

    // A saving throw against a fixed DC that isn't a spell (Strahd's Shadow Theft lair action,
    // DC 17 Cha): d20 (Advantage / curse Disadvantage) + saveModFor (Bless, auras) + Indomitable
    // Might; Paralyzed/Stunned auto-fail Str/Dex. A failed save is turned into a success with
    // Legendary Resistance when the saver has a use left. Logs the roll; returns true on a success.
    // `condition_name` names the condition a failed save brings ("" = none), so a save against
    // it gets condition-save Advantage (D5).
    [[nodiscard]] bool rollFixedDcSave(BattleMap& bm, int saver_idx, SaveAbility_t ab, int dc,
                                       const std::string& source,
                                       const std::string& condition_name = "");

    // ── Chests (plans/archive/ITEMS_AND_CHESTS_PLAN.md) ─────────────────────────────
    // Pick a chest's lock: Sleight of Hand vs lock_dc, as attemptPickLock. An Arcane Lock
    // can't be picked. A failure by 5 or more sets off an armed trap on the picker.
    [[nodiscard]] ChestCheckResult attemptPickChestLock(BattleMap& bm, int agent_idx, int chest_id);
    // Break a chest open: Athletics vs break_dc (+10 under an active Arcane Lock), as
    // attemptBreakDoor. Success leaves it broken and open, which sets off an armed trap.
    [[nodiscard]] ChestCheckResult attemptBreakChest(BattleMap& bm, int agent_idx, int chest_id);
    // Search a chest for traps: the better of Wisdom (Perception) and Intelligence
    // (Investigation) vs detect_dc. Success marks the trap found. A chest with no live trap
    // still costs the roll and reports nothing found.
    [[nodiscard]] ChestCheckResult attemptFindChestTrap(BattleMap& bm, int agent_idx, int chest_id);
    // Disarm a found trap: Sleight of Hand vs disarm_dc. A failure by 5 or more sets it off.
    [[nodiscard]] ChestCheckResult attemptDisarmChestTrap(BattleMap& bm, int agent_idx, int chest_id);
    // Set off the chest's trap on agent_idx if it is live (armed, not disarmed, not yet
    // fired); otherwise does nothing (fired == false). Called by the GUI when a creature
    // opens the chest, and by the attempts above.
    ChestTrapResult triggerChestTrap(BattleMap& bm, int agent_idx, int chest_id);

    // Shared grapple core — used by the standalone Grapple Weapon Action
    // (executeGrapple), on-hit weapon grapple riders (combat_attack), and the
    // future Grappler feat. Does NOT check adjacency (callers gate range).
    //   contested          — true: roll attacker Athletics vs target max(Athletics,
    //                        Acrobatics); false: grapple lands automatically.
    //   escape_dc_override  — >0: fixed escape DC; 0: compute 10 + STR mod + prof.
    // On success applies the Grappled condition via applyGrappled().
    GrappleResult resolveGrapple(BattleMap& bm, int attacker_idx, int target_idx,
                                 bool contested, int escape_dc_override) noexcept;

    // Execute a grapple attempt (contested Athletics check).
    // Attacker vs target Athletics/Acrobatics (target chooses higher).
    // On success: target gains Grappled condition with escape DC.
    [[nodiscard]] GrappleResult executeGrapple(BattleMap& bm,
                                               const GrappleAction& action);

    // Execute a grapple escape attempt (action to break free).
    // Target rolls best of STR (Athletics) or DEX (Acrobatics) vs escape DC.
    // On success: clears Grappled condition.
    [[nodiscard]] GrappleEscapeResult executeGrappleEscape(BattleMap& bm,
                                                           int agent_idx);

    // ── End of the combat_contested.cpp group ─────────────────────────────

    // Drop all grapples initiated by an agent (free action — voluntarily end grapples).
    // Iterates through all agents and clears grappled/grappler_idx for those held by agent_idx.
    // Grapple-shaped but it is condition teardown, so it lives in combat_conditions.cpp
    // (with applyGrappled and the rest of the condition flag handling), not with the
    // contested checks above.
    void dropGrapplesBy(BattleMap& bm, int agent_idx) noexcept;

    // Single "this creature stops influencing the battlefield" sweep, invoked from the down/death
    // chokepoint (applyUnconscious). Ends EVERY effect this agent was sustaining on others:
    //   · all ActiveAgentConditions with caster_idx == agent_idx (reverses their flags, then
    //     removes the tracking entry) — not just concentration ones (dropConcentration handles those);
    //   · every reverse-reference mark other creatures hold pointing back at this agent
    //     (charmed_by, *_marked_by, goaded_by, distracted_by, disarmed_by, feint/vex/sundering
    //     target, retaliation/eldritch-strike/zealous-blessing sources, multiattack-defense list).
    // Grapples and concentration are handled by their own helpers alongside this one.
    void releaseAgentInfluence(BattleMap& bm, int agent_idx) noexcept;

    // Self-healing grapple validity. grapplerActive returns true iff victim_idx is grappled AND its
    // grappler is a live, conscious, non-incapacitated agent (a grapple ends the instant the grappler
    // is Incapacitated/Unconscious/dead, RAW). reconcileGrapples sweeps every agent and clears any
    // grapple whose grappler can no longer maintain it — recovering from a missed release or a stale
    // grappler_idx. Called at the top of beginTurn; the movement gate self-heals the mover inline.
    [[nodiscard]] bool grapplerActive(const BattleMap& bm, int victim_idx) const noexcept;
    void reconcileGrapples(BattleMap& bm) noexcept;

    // Decrement turns_remaining on all active effects; apply per-tick damage/heal;
    // remove effects whose turns_remaining reaches 0.
    void tickEffects(BattleMap& bm);

    [[nodiscard]] const std::vector<ActiveEffect>& activeEffects() const noexcept;

    void clearEffects() noexcept;

    // Check if concentrating agent must save (on damage). Rolls CON save (DC = max(10, damage/2)).
    // Clears concentration if save is failed. Returns a detailed result.
    [[nodiscard]] ConcentrationSaveResult concentrationSave(
        BattleMap& bm, int agent_idx, int damage_taken);

    // ── RL action space ───────────────────────────────────────────────────

    // Enumerate all legal (weapon, target) pairs for the given attacker.
    [[nodiscard]] std::vector<Attack> availableAttacks(
        const BattleMap& bm, int attacker_idx) const;

    // Enumerate castable spell indices for the given agent this turn.
    // For NPCs: spells where uses_remaining > 0 (leveled spells also need canCastLeveledSpell)
    // For players: spells where slot exists at >= spell.level (leveled spells also need canCastLeveledSpell)
    [[nodiscard]] std::vector<int> availableCastableSpells(
        const BattleMap& bm, int agent_idx) const;
    // The same check off the caster's own turn (a reaction): the one-slot-per-turn rule governs
    // only the caster's own turn, so it is not applied.
    [[nodiscard]] std::vector<int> reactionCastableSpells(
        const BattleMap& bm, int agent_idx) const;

    // Calculate the number of targets for a Multiple geometry spell when cast at a given slot level.
    // Formula: spell.num_targets + (slot_level - spell.level) * spell.targets_per_upcast_level
    // For non-Multiple geometries, returns 1 (Single geometry) or 0 (AoE spells).
    // caster_level: character level for special cases like Eldritch Blast (default -1 means use normal formula)
    // twinned: Twinned Spell (Sorcerer Metamagic) grants one extra target (Single → 2, Multiple → +1).
    [[nodiscard]] int getNumTargetsForSpell(const Spell& sp, int slot_level,
                                            int caster_level = -1, bool twinned = false) const noexcept;
    // Darts/rays/beams (Magic Missile, Scorching Ray, Eldritch Blast): the only spells whose
    // targets may repeat one creature.
    [[nodiscard]] static bool repeatTargetSpell(const Spell& sp) noexcept;
    // Twinned Spell can apply: a single-target spell, or one that targets an additional
    // creature per upcast level (not darts/rays/beams).
    [[nodiscard]] static bool twinnableSpell(const Spell& sp) noexcept;

    // Effective casting range (ft) for a spell as cast by a specific agent, after
    // range-extending invocations. Eldritch Spear (code 2): the chosen damage cantrip's
    // range increases by 30 ft × Warlock level. Returns sp.range unchanged otherwise.
    // (executeSpell applies this to its local copy; the GUI range-gate may also consult it.)
    [[nodiscard]] int effectiveSpellRange(const BattleMap& bm, int caster_idx, const Spell& sp) const noexcept;

    // ── RL observation vector ─────────────────────────────────────────────
    //
    // Returns a fixed-length float vector suitable as NN input.
    //
    // Layout:
    //
    //   Attacker block (12 floats):
    //     col/cols, row/rows, hp_frac, ac/30,
    //     (str−10)/10, (dex−10)/10, (con−10)/10,
    //     (int−10)/10, (wis−10)/10, (cha−10)/10,
    //     speed_walk/60, speed_fly/60
    //
    //   Per target (14 floats, up to max_targets slots; zero-padded):
    //     col/cols, row/rows, hp_frac, ac/30,
    //     (str−10)/10 … (cha−10)/10,
    //     speed_walk/60, speed_fly/60,
    //     chebyshev_dist / max(cols, rows),
    //     has_line_of_sight (0 or 1)
    //
    // Total size: 12 + max_targets × 14
    [[nodiscard]] std::vector<float> getBattleObservation(
        const BattleMap& bm,
        int attacker_idx,
        const std::vector<int>& target_indices,
        int max_targets = 8) const;

    // ── RNG control ───────────────────────────────────────────────────────
    void reseed(uint32_t seed);

    // The encounter record (NPC_LEARNING_PLAN.md Step 5d; encounter_record.hpp). Off by default.
    [[nodiscard]] EncounterRecorder& recorder() noexcept { return *ctx_.rec_; }
    [[nodiscard]] const EncounterRecorder& recorder() const noexcept { return *ctx_.rec_; }
    [[nodiscard]] std::shared_ptr<EncounterRecorder> recorderPtr() const noexcept { return ctx_.rec_; }
    // The encounter record's segment for an attack / a cast (Action, Bonus Action or Reaction).
    void recAttackSegment(const BattleMap& bm, const Attack& a);
    // recCastSegment returns the RAII handle of a Reaction segment it had to open (a reaction cast with
    // no Reaction segment open), else null.
    std::unique_ptr<RecSegmentScope> recCastSegment(const SpellAction& a, const Spell& sp);
    // A Reaction segment for a reaction window's answer (null when recording is off or it is a Skip);
    // the segment closes when the handle goes.
    [[nodiscard]] std::unique_ptr<RecSegmentScope> recReactionSegment(const ReactionCtx& ctx,
                                                                      const ReactionResponse& resp);

    // ── Snapshot / restore (COMBAT_REFACTOR_PLAN.md R5) ───────────────────
    // Round-trip the engine's whole combat state: the RNG's mt19937 STATE (not its
    // seed — a reseed diverges the moment any roll happened before the snapshot),
    // the sub-engines (CombatContext / MovementController / ConditionTracker /
    // VisibilityService), active spell effects, the per-agent bookkeeping maps, and
    // the park/resume state of every in-flight flow so a suspended reaction window
    // survives the trip. Implemented in combat_serialization.cpp, which documents
    // what is deliberately excluded (host callbacks, NPC animation plumbing, the
    // npc_automation_config.json cache) and why.
    //
    // ENGINE state only — agents, terrain and lighting live in BattleMap and save
    // separately. Indices are raw BattleMap agent indices, so a snapshot restores
    // only against the agent list it was taken from.
    //
    // restore() returns false and changes nothing if the payload is not an object or
    // was written by a newer engine; restoreJson() additionally absorbs malformed
    // input. Members the payload omits keep their current value, so an older save
    // loads into a newer engine with the missing pieces left at their defaults.
    static constexpr int kSnapshotVersion = 1;
    [[nodiscard]] nlohmann::json snapshot() const;
    bool restore(const nlohmann::json& j);
    // String forms — what the Python layer and any on-disk save go through.
    [[nodiscard]] std::string snapshotJson() const;
    bool restoreJson(const std::string& text);

    // ══ Barbarian (combat_barbarian.cpp) ═════════════════════════════════════════════════════════
    // OnTurnStartNearby eligibility + apply (declared public for tests / GUI gating).
    // Mirrors canRiposte's 5 ft reach test plus reaction-free/alive/!incapacitated. (Sentinel is NOT a
    // turn-start reaction — it provokes an OA on Disengage; see detectProvokes / Agent::Stats::has_sentinel.)
    [[nodiscard]] bool canBranchesOfTree(const BattleMap& bm, int reactor, int source) const; // has_branches_of_the_tree

    // Branches: spend the reaction; the source makes a STR save vs the reactor's spell save DC; on a
    // failure it is Grappled (escape DC = the same). Rolls directly → no nested window opens.
    bool         applyBranchesOfTree(BattleMap& bm, int reactor, int source);

    // World Tree "Vitality of the Tree" (Barbarian L3+, OnTurnStartNearby self-option): while raging,
    // at the start of its own turn the Barbarian may grant one creature within 10 ft Xd6 temp HP
    // (X = Rage Damage bonus, min 1). Free (not the reaction) but once per turn. canVitalityOfTheTree
    // gates class/subclass/level/raging/once-per-turn + a valid target in range; applyVitalityOfTheTree
    // rolls and grants to target_idx (tagging rage provenance so endRage clears it).
    [[nodiscard]] bool canVitalityOfTheTree(const BattleMap& bm, int source) const;

    bool               applyVitalityOfTheTree(BattleMap& bm, int source, int target);

    // Barbarian Rage lifecycle methods
    // Activate Rage: set raging=true, apply BPS resistance (0.5x multiplier)
    // Returns false (no effect) when already raging, with no bonus action, or with no Rage use left.
    bool activateRage(BattleMap& bm, int idx);

    // Extend Rage: reset duration_remaining on Rage resource
    void extendRage(BattleMap& bm, int idx);

    // End Rage: set raging=false, clear BPS resistance (restore 1.0x multiplier)
    void endRage(BattleMap& bm, int idx);

    // Barbarian Path of the Berserker L10 — Intimidating Presence (Bonus Action):
    // Each creature of the Barbarian's choice within a 30-ft emanation makes a WIS save
    // (DC 8 + STR mod + PB) or is Frightened until the end of the Barbarian's next turn.
    // Usable PB times per long rest, or expend one Rage use. Spends a bonus action.
    bool useIntimidatingPresence(BattleMap& bm, int idx) noexcept;

    // Barbarian Path of the Zealot L10 — Zealous Presence (Bonus Action):
    // Up to 10 creatures of the Barbarian's choice (allies) within 60 ft gain Advantage on attack
    // rolls and saving throws until the start of the Barbarian's next turn.
    // Usable 1 time per long rest, or expend one Rage use. Spends a bonus action.
    bool useZealousPresence(BattleMap& bm, int idx) noexcept;

    // Barbarian Path of the Zealot L14 — Rage of the Gods: while raging, assume a divine-warrior
    // form (once per long rest) — Fly Speed = Speed (can hover), Resistance to Necrotic/Psychic/
    // Radiant. The form ends when Rage ends or the Barbarian drops to 0 HP. While the form is active,
    // the Barbarian may use the Revivification reaction (handled at the drop-to-0 site in applyDamage).
    bool activateRageOfTheGods(BattleMap& bm, int idx) noexcept;

    // Barbarian Path of the World Tree L14 — Travel along the Tree: while raging, teleport up to
    // 60 ft (or up to 150 ft once per Rage when long_range=true) to a visible unoccupied space.
    // Spends a bonus action. (Bringing willing allies on the 150-ft hop is deferred — see notes.)
    bool travelAlongTree(BattleMap& bm, int idx, int target_col, int target_row,
                         bool long_range) noexcept;

    // Barbarian Path of the Berserker L10 — Retaliation: when a creature within 5 ft damages this
    // Barbarian, they may spend their reaction to make one melee weapon attack back. The eligible
    // attacker is recorded in retaliation_target_idx (set in applyAttackResult). Returns the attack.
    AttackResult applyRetaliation(BattleMap& bm, int defender_idx) noexcept;

    // Apply Brutal Strike effects: damage + chosen effects (Forceful/Hamstring/Staggering/Sundering)
    // effects: vector of effect indices (0=Forceful, 1=Hamstring, 2=Staggering, 3=Sundering)
    void applyBrutalStrikeEffect(BattleMap& bm, int attacker_idx, int target_idx,
                                const std::vector<int>& effects, AttackResult& result) noexcept;

    // Reckless Attack (Barbarian) — post-hoc entry point. After a miss the engine flags
    // reckless_reroll_available; the GUI prompts and calls this to commit Reckless (sets
    // reckless_attack → enemies gain advantage vs you until your next turn) and re-resolve the
    // same attack with advantage. Returns the fresh AttackResult. No-op (invalid result) if the
    // flag isn't set.
    [[nodiscard]] AttackResult applyRecklessReroll(BattleMap& bm, int attacker_idx,
                                                   int target_idx, int weapon_idx) noexcept;

    // Barbarian Primal Knowledge: check if agent can use STR for Acrobatics/Stealth while Raging
    // Returns true if: Barbarian L3+, Raging, and skill is "Acrobatics" or "Stealth"
    bool canUsePrimalKnowledge(const BattleMap& bm, int idx, const std::string& skill_name) const noexcept;

    // ══ Bard (combat_bard.cpp) ═══════════════════════════════════════════════════════════════════
    // Grant a Bardic Inspiration die of size d (6/8/10/12) to a creature. Overwrites
    // any die it already holds (RAW: one Bardic Inspiration die at a time). The bard's
    // "Bardic Inspiration" resource is spent separately by the bonus-action caller.
    bool grantBardicDie(BattleMap& bm, int agent_idx, int d = 8) noexcept;

    // Spend the held Bardic Inspiration die: roll it, stash the result in
    // pending_roll_bonus_ so the NEXT d20 Test for that agent adds it, then clear the
    // held die. Returns the rolled value (0 if the agent holds no die).
    int useBardicDie(BattleMap& bm, int agent_idx) noexcept;

    // Combat Inspiration damage mode (Valor Bard L3+, any held die): roll the held Bardic
    // Inspiration die and fold it into pending_damage_bonus_ so the NEXT weapon damage roll
    // adds it, then clear the held die. Returns the rolled value (0 if no die held).
    int useBardicDieForDamage(BattleMap& bm, int agent_idx) noexcept;

    // Font of Inspiration (Bard L5+): expend a spell slot of slot_level (no action) to
    // regain one expended use of Bardic Inspiration. Returns the new Bardic Inspiration
    // count, or -1 on failure (not a L5+ Bard, no such slot, or already at max).
    int bardRegainInspirationFromSlot(BattleMap& bm, int agent_idx, int slot_level) noexcept;

    // Superior Inspiration (Bard L18+): at combat start, every qualifying Bard regains
    // Bardic Inspiration up to 2 if it has fewer. RNG-free; call once after rolling
    // initiative (mirrored in replay.py so checked replays stay in sync).
    void applySuperiorInspiration(BattleMap& bm) noexcept;

    // College of Lore — Cutting Words (Bard L3+): reaction that expends one use of Bardic
    // Inspiration to SUBTRACT the die from a creature's next D20 Test (the negative sibling
    // of useBardicDie — it primes pending_roll_bonus_ with -value). Returns the rolled
    // amount subtracted, or 0 on failure (not a L3+ Lore Bard, or no use left).
    int bardCuttingWords(BattleMap& bm, int bard_idx) noexcept;

    // College of Glamour — Mantle of Inspiration (Bard L3+): Bonus Action that expends one
    // use of Bardic Inspiration and rolls the Bardic Inspiration die ONCE; each chosen creature
    // gains Temporary HP equal to twice the number rolled (max() semantics, non-rage source).
    // The caller (GUI) supplies the chosen targets and validates the 60 ft range per click; this
    // caps the list to the bard's Charisma modifier (min 1) and skips the bard itself (2024 RAW:
    // "other creatures"). Returns the Temporary HP granted to each recipient, or 0 on failure
    // (not a L3+ College of Glamour Bard, or no Bardic Inspiration use left). The 2024 rider that
    // lets each recipient Reaction-move up to its Speed without provoking OAs is not modeled.
    int bardMantleOfInspiration(BattleMap& bm, int bard_idx,
                                const std::vector<int>& targets) noexcept;

    // College of Glamour — Beguiling Magic (Bard L3+): the once/long-rest benefit fired immediately
    // after the bard casts an Enchantment or Illusion spell with a slot (the GUI gates the school/slot
    // condition). Spends the "Beguiling Magic" resource, then forces a WIS save (vs the bard's spell
    // save DC) on the chosen target within 60 ft; on a failure the target gains the Charmed (use_frightened
    // == false) or Frightened (true) condition for 1 minute (10 rounds), repeating the WIS save at the
    // start of each of its turns. Returns true if the benefit was used (resource spent + save attempted),
    // false if it could not be used (not a L3+ Glamour Bard, no use left, bad/own/out-of-range target).
    bool bardBeguilingMagic(BattleMap& bm, int bard_idx, int target_idx, bool use_frightened) noexcept;

    // Restore the expended "Beguiling Magic" use by spending one Bardic Inspiration use (no action).
    // Returns the resource's new current count, or -1 on failure (not a Glamour Bard L3+, no Bardic
    // Inspiration use, or already full).
    int bardRestoreBeguilingMagic(BattleMap& bm, int bard_idx) noexcept;

    // College of Whispers — Psychic Blades (Bard L3+). Number of d6s for a bard level:
    // 2 (L3), 3 (L5), 5 (L10), 8 (L15); 0 below L3.
    [[nodiscard]] static int psychicBladesDice(int bard_level) noexcept;
    // After a weapon hit flagged by conditions.psychic_blades_available, spend one Bardic
    // Inspiration use and add the psychic dice (doubled on a crit) to the target, folding them into
    // `result`. Clears the flag and sets psychic_blades_used. Returns the psychic damage dealt, or
    // -1 when it could not be used (no flag, already used, no Bardic Inspiration left).
    int applyPsychicBlades(BattleMap& bm, int attacker_idx, int target_idx, AttackResult& result) noexcept;

    // College of Glamour — Mantle of Majesty (Bard L6+): Bonus Action that spends the once/long-rest
    // "Mantle of Majesty" resource, opens a 1-minute (10-round) "unearthly appearance" window
    // (mantle_majesty_turns = 10) and starts Concentration on the literal name "Mantle of Majesty"
    // (replacing any prior concentration). While the window is active the bard may re-cast Command as
    // a Bonus Action with no slot, and a creature Charmed by this bard auto-fails its save vs that
    // Command. The free Command cast itself is driven separately by the caller (SpellAction.free_cast).
    // Returns true on success, false if the agent is not a College of Glamour Bard L6+ or has no use.
    [[nodiscard]] bool activateMantleOfMajesty(BattleMap& bm, int bard_idx) noexcept;

    // Restore the expended "Mantle of Majesty" use by spending an unused level 3+ spell slot (no
    // action). Mirrors bardRegainInspirationFromSlot. Returns the resource's new current count, or
    // -1 on failure (not a Glamour Bard L6+, slot_level < 3, no such slot, or already full).
    int bardRestoreMantleOfMajestyFromSlot(BattleMap& bm, int bard_idx, int slot_level) noexcept;

    // College of Glamour — Unbreakable Majesty (Bard L14): Bonus Action that spends the once/long-rest
    // "Unbreakable Majesty" resource, opens a 1-minute (10-round) "majestic presence" window
    // (majestic_presence_turns = 10) and starts Concentration on the literal name "Unbreakable Majesty"
    // (replacing any prior concentration). While the window is active any creature that hits the bard
    // with a melee attack takes Psychic damage equal to the bard's CHA modifier (min 1) automatically,
    // and must succeed at a CHA save vs the bard's spell save DC or gain Disadvantage on the next save
    // throw vs the bard's spells (TODO: full rider impl). Returns true on success, false if the agent
    // is not a College of Glamour Bard L14+ or has no use.
    [[nodiscard]] bool activateUnbreakableMajesty(BattleMap& bm, int bard_idx) noexcept;

    // Restore the expended "Unbreakable Majesty" use by spending an unused level 3+ spell slot (no
    // action). Mirrors bardRestoreMantleOfMajestyFromSlot. Returns the resource's new current count, or
    // -1 on failure (not a Glamour Bard L14+, slot_level < 3, no such slot, or already full).
    int bardRestoreUnbreakableMajestyFromSlot(BattleMap& bm, int bard_idx, int slot_level) noexcept;

    // ══ Cleric (combat_cleric.cpp) ═══════════════════════════════════════════════════════════════
    // Cleric Light Domain — Corona of Light (L17+): a Magic action that lights a 60-ft radius for 1
    // minute (10 rounds). While active, enemies within 60 ft have Disadvantage on saves vs the
    // caster's Fire/Radiant spells (applied in rollSpellSave). Returns true if activated, false if not
    // eligible (wrong class/domain/level). Sets corona_of_light_turns; ticked down in beginTurn.
    bool activateCoronaOfLight(BattleMap& bm, int idx) noexcept;

    // Trickery Domain Cleric — Invoke Duplicity duplicate movement (Bonus Action, later turns): move
    // the cleric's illusory duplicate (summon_spell == "Invoke Duplicity") up to 30 ft. Returns true
    // iff moved. Creation: invokeDuplicity below (automation); the GUI still spawns its own.
    bool moveDuplicate(BattleMap& bm, int cleric_idx, int dup_idx,
                       int target_col, int target_row) noexcept;

    // Trickery Domain Cleric — Invoke Duplicity (Bonus Action, one Channel Divinity use): ends any
    // illusions the cleric already has, then places one per cell in `cells` (one below level 17, up to
    // four from 17), each a free cell within 30 ft the cleric can see. The illusion is an intangible
    // 1-HP summon (summon_spell "Invoke Duplicity", 10 rounds) on the cleric's side. Spends the Channel
    // Divinity use and the Bonus Action only when at least one lands. Returns the number placed.
    int invokeDuplicity(BattleMap& bm, int cleric_idx, const std::vector<Cell>& cells);

    // Trickster's Transposition (L6+): swap the cleric's position with their duplicate. No resource or
    // action cost (it rides on creating/moving the duplicate). Returns true iff swapped.
    bool swapWithDuplicate(BattleMap& bm, int cleric_idx, int dup_idx) noexcept;

    // Cleric Blessed Strikes — Divine Strike: out-of-band rider after a qualifying weapon hit
    // (divine_strike_available). Rolls 1d8 (2d8 at L14) Radiant or Necrotic (radiant flag), adds it
    // to result/damage and the target's HP, marks Divine Strike used for the turn. Mirrors
    // applyBrutalStrikeEffect / applyCunningStrikeEffect.
    void applyDivineStrikeEffect(BattleMap& bm, int attacker_idx, int target_idx,
                                 bool radiant, AttackResult& result) noexcept;

    // Divine Intervention (Cleric L10+): once per Long Rest, free-cast a chosen Cleric spell of
    // level ≤ 5. canUse owns the class/level + resource-availability + Greater-DI-lock gate; the
    // GUI orchestrates the picker (like Wish). useDivineIntervention spends the one use and, if
    // chose_wish (Greater DI, L20), sets the 2d4-Long-Rest recharge lock; returns false with no
    // state change when unavailable. The caller free-casts the chosen spell.
    [[nodiscard]] bool canUseDivineIntervention(const BattleMap& bm, int agent_idx) const noexcept;

    bool useDivineIntervention(BattleMap& bm, int agent_idx, bool chose_wish) noexcept;

    // War Domain — Guided Strike: a War Cleric L3+ (the attacker, or an ally within 30 ft who also
    // spends a Reaction) expends Channel Divinity to add +10 to a missed attack roll (result), turning
    // it into a hit when it now meets AC — in which case weapon damage is rolled and applied here.
    void applyGuidedStrike(BattleMap& bm, const Attack& action, int cleric_idx, AttackResult& result) noexcept;

    // Cleric Turn Undead (Channel Divinity, L2+): each Undead within 30 ft makes a WIS save;
    // on a failure it is Frightened + Incapacitated for 1 minute (ends if it takes damage).
    // Sear Undead (L5+) also deals WIS-mod d8 Radiant (rolled once) to each undead that fails.
    // Spends one Channel Divinity use.
    TurnUndeadResult useTurnUndead(BattleMap& bm, int caster_idx);

    // Life Domain Preserve Life (Channel Divinity, L3+): distribute a pool of 5 × cleric level HP
    // among the chosen creatures within 30 ft (order = distribution priority), each restored to no
    // more than half its HP maximum. Undead cannot be healed. Spends one Channel Divinity use.
    PreserveLifeResult usePreserveLife(BattleMap& bm, int caster_idx, const std::vector<int>& targets);

    // Life Domain — Supreme Healing (L17): the cleric maximizes every healing die it rolls.
    [[nodiscard]] bool lifeSupremeHealing(const Agent::Stats& s) const noexcept;

    // Life Domain — Disciple of Life (L3): a slot-level-1+ heal restores an extra 2 + slot level HP
    // to each creature healed. Returns 0 when it does not apply.
    [[nodiscard]] int discipleOfLifeBonus(const Agent::Stats& s, int slot_level) const noexcept;

    // Grave Domain — Circle of Mortality (L3): healing dice from a spell or Channel Divinity aimed at
    // a creature at 0 HP use their maximum instead of being rolled.
    [[nodiscard]] bool graveCircleOfMortality(const Agent::Stats& caster,
                                              const Agent::Stats& target) const noexcept;

    // Grave Domain — Pull of Death (L3): once per turn (any turn), when the cleric deals damage to a
    // creature that was missing any HP before that damage, by a spell or an attack-roll hit, the
    // creature takes an extra 1d4 Necrotic (1d6 at Cleric L11). Rolls the die, applies the target's
    // Necrotic multiplier, marks the once-per-turn use on the cleric and returns the extra damage —
    // or 0 when it doesn't apply. The caller adds it to the target's HP loss.
    int pullOfDeathDamage(BattleMap& bm, int cleric_idx, const Agent::Stats& target,
                          int target_hp_before) noexcept;

    // Grave Domain — Path to the Grave (L3, Channel Divinity, Bonus Action): curse one creature the
    // cleric can see within 30 ft until the start of the cleric's next turn (Disadvantage on attack
    // rolls and saving throws). can* is the pure gate; use* spends the Channel Divinity use and the
    // Bonus Action and lays the curse (replacing any curse that cleric had on another creature).
    [[nodiscard]] bool canPathToTheGrave(const BattleMap& bm, int cleric_idx, int target_idx) const;

    bool usePathToTheGrave(BattleMap& bm, int cleric_idx, int target_idx);

    // The cursing cleric who may end the curse on target_idx to boost a hit by attacker_idx (the
    // cleric itself, or an ally the cleric can see), or -1 when no detonation is available.
    [[nodiscard]] int pathToTheGraveCleric(const BattleMap& bm, int attacker_idx, int target_idx) const;

    // End the curse early: the hit deals extra Radiant (radiant=true) or Necrotic damage equal to the
    // cleric's level. Applies the damage to the target (and to `r` when given), including a 0-HP
    // drop. Returns the damage dealt, or -1 when not eligible.
    // standalone=false (inside executeSpell) only lowers HP: the caller folds the damage into its own
    // total and runs concentration, on-damage effects and the 0-HP transition itself.
    int detonatePathToTheGrave(BattleMap& bm, int cleric_idx, int attacker_idx, int target_idx,
                               bool radiant, AttackResult* r = nullptr, bool standalone = true);

    // Auto choice of damage type: Radiant unless the target takes more from Necrotic.
    [[nodiscard]] bool pathToTheGraveAutoRadiant(const Agent::Stats& target) const noexcept;

    // Grave Domain — Divine Reaper: Keeper of Souls (L17). When an enemy dies within 60 ft of the
    // cleric (not Incapacitated), the cleric or one creature it can see within 60 ft regains 2 x cleric
    // level HP. Once per Short/Long Rest; a level 6+ slot can restore the use (no action).
    // onCreatureDied is the hook (applyUnconscious's NPC-death branch): auto/RL (decider present)
    // heals the most-hurt ally at once and never spends a slot; the GUI gets keeper_of_souls_pending.
    void onCreatureDied(BattleMap& bm, int dead_idx);

    [[nodiscard]] bool canKeeperOfSouls(const BattleMap& bm, int cleric_idx) const;

    // Living allies (and the cleric) the cleric can see within 60 ft — the heal's legal recipients.
    [[nodiscard]] std::vector<int> keeperOfSoulsTargets(const BattleMap& bm, int cleric_idx) const;

    // Lowest available spell slot of level 6+ (0 = none) — what restoring the use would cost.
    [[nodiscard]] int keeperOfSoulsSlot(const Agent::Stats& s) const noexcept;

    // Heal target_idx. slot_level 0 spends the Keeper of Souls use; 6-9 spends that slot instead.
    // Clears keeper_of_souls_pending. Returns the HP restored, or -1 when not allowed.
    int useKeeperOfSouls(BattleMap& bm, int cleric_idx, int target_idx, int slot_level = 0);

    // Grave Domain — Divine Reaper: Enhanced Necromancy (L17). True iff this caster may spend a
    // Channel Divinity use to give `sp` (cast at slot_level; 0 = base) a second target: a
    // single-target Necromancy spell of level <= 5, or any single-target Grave Domain spell.
    [[nodiscard]] bool canEnhancedNecromancy(const Agent::Stats& caster, const Spell& sp,
                                             int slot_level) const noexcept;

    // ══ Druid (combat_druid.cpp) ═════════════════════════════════════════════════════════════════
    bool activateWildShape(BattleMap& bm, int idx, const std::string& beast_name, std::vector<Weapon> weapons, const std::string& beast_forms_path = "") noexcept;

    bool deactivateWildShape(BattleMap& bm, int idx) noexcept;

    // Animal Shapes / Shapechange (ADDRESSING_OPEN_ITEMS.md SP5, D9): put idx into `form_name` on the
    // Wild Shape machinery. `form` carries the form's STR/DEX/CON, AC (base_ac, final), HP (hp_max →
    // Temporary HP, 2024: the first form's HP), speeds, attack count and damage multipliers; the
    // creature keeps its own HP, INT/WIS/CHA and creature type. A creature already in a form reverts
    // first (re-shaping keeps the first form's THP). Spends no Wild Shape use. The spell's tracked
    // condition ("AnimalShapes" / "Shapechange") ends the form when it ends.
    bool applyShapeForm(BattleMap& bm, int idx, const std::string& spell, const std::string& form_name,
                        const Agent::Stats& form, std::vector<Weapon> weapons) noexcept;
    // End idx's form, whatever made it: drops the spell's tracked condition for idx (whose teardown
    // reverts) and reverts any form left untracked. The bonus-action "end it" and the DM's click.
    bool endShapeForm(BattleMap& bm, int idx) noexcept;

    bool activateStarryForm(BattleMap& bm, int idx, int constellation) noexcept;

    bool deactivateStarryForm(BattleMap& bm, int idx) noexcept;

    bool activateWrathOfSea(BattleMap& bm, int idx) noexcept;

    bool deactivateWrathOfSea(BattleMap& bm, int idx) noexcept;

    int  applyDragonMinRoll(BattleMap& bm, int idx, int d20_roll) noexcept;

    // ══ Fighter (combat_fighter.cpp) ═════════════════════════════════════════════════════════════
    // Eldritch Knight War Magic (L7+): during the Attack action, one weapon attack may be replaced
    // by casting a spell. canUseWarMagic owns the class/subclass/level + once-per-Attack-action gate
    // (the "mid Attack action with attacks left" part is GUI turn-economy state); the spell itself is
    // cast through the normal executeSpell path. markWarMagicUsed sets the once-per gate; the GUI
    // clears war_magic_used when a fresh action-attack sequence seeds (Action Surge → another use).
    [[nodiscard]] bool canUseWarMagic(BattleMap& bm, int idx) const noexcept;

    void markWarMagicUsed(BattleMap& bm, int idx) noexcept;

    // Spell indices an EK may cast via War Magic: action-casting-time cantrips (L7+), plus level
    // 1-5 action spells at L18+ (Improved War Magic). Reuses availableCastableSpells, so the
    // slot / one-leveled-spell-per-turn rules already apply to the leveled case.
    [[nodiscard]] std::vector<int> availableWarMagicSpells(const BattleMap& bm, int idx) const;

    // Eldritch Knight Arcane Charge (L15): teleport up to 30 ft (the optional rider on Action
    // Surge). Validates EK L15+, the 30-ft range, and a clear destination, then teleports.
    // Returns feet moved (>=0) on success, or a negative code: -1 not eligible / invalid,
    // -2 out of range, -3 destination blocked.
    int applyArcaneCharge(BattleMap& bm, int idx, int target_col, int target_row) noexcept;

    // Psi Warrior Psionic Strike (on-hit): spend one Psionic Energy die to add Force damage
    // (die roll + INT mod) to a hit, once per turn. Mirrors applyDivineStrikeEffect. Requires
    // psionic_strike_available; clears it and sets psionic_strike_used.
    void applyPsionicStrikeEffect(BattleMap& bm, int attacker_idx, int target_idx, AttackResult& result) noexcept;

    // Psi Warrior Protective Field (reaction): spend one Psionic Energy die + the defender's reaction
    // to reduce incoming damage by (die roll + INT mod), capped at damage_taken. Modeled as a post-hit
    // heal-back of the prevented amount. Returns the damage prevented, or -1 if it could not be used.
    int applyProtectiveField(BattleMap& bm, int defender_idx, int damage_taken) noexcept;
    // Protective Field as a reaction window (5c.4, 2024 RAW): "when you or another creature you can see
    // within 30 feet of you takes damage", reduce it by one Psionic Energy die + INT mod (min 1). Offered
    // to the Psi Warrior for itself or an ally, BEFORE the hit's damage lands (so it can keep a creature
    // up). Allies only: the engine never offers to shield an enemy.
    [[nodiscard]] bool canProtectiveField(const BattleMap& bm, int reactor_idx, int protected_idx) const;
    bool applyProtectiveFieldToHit(BattleMap& bm, int reactor_idx, int protected_idx, AttackResult& r);
    [[nodiscard]] std::vector<int> protectiveFieldReactors(const BattleMap& bm, const Attack& action,
                                                           const AttackResult& r) const;
    bool maybeProtectiveFieldInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // Abjurer Projected Ward (L6, 5c.5): "when a creature that you can see within 30 feet of yourself
    // takes damage, you can take a Reaction to cause your Arcane Ward to absorb that damage". The ward
    // is the Abjurer's temp_hp; it soaks what it can and the rest goes through. Offered for an ally,
    // never for an enemy nor for the Abjurer itself (its own ward already shields it). Weapon attacks
    // get an OnHit window after Protective Field (GUI parks, auto asks the decider); spell damage is
    // warded inline by spellDamageWards: the decider when one is installed, else an automated
    // Abjurer by rule (always), and a human Abjurer is not asked (the GUI can't pause a spell's damage).
    [[nodiscard]] bool canProjectedWard(const BattleMap& bm, int reactor_idx, int protected_idx) const;
    // Soak `damage` meant for protected_idx with reactor_idx's ward, spending its reaction. Returns the
    // damage left over. No checks: callers test canProjectedWard first.
    int absorbProjectedWard(BattleMap& bm, int reactor_idx, int protected_idx, int damage);
    bool applyProjectedWardToHit(BattleMap& bm, int reactor_idx, int protected_idx, AttackResult& r);
    [[nodiscard]] std::vector<int> projectedWardReactors(const BattleMap& bm, int source_idx,
                                                         int protected_idx) const;
    bool maybeProjectedWardInline(BattleMap& bm, const Attack& action, AttackResult& r);
    // The wards a spell's damage passes through before temp HP: Bastion of Law, then Projected Ward.
    int spellDamageWards(BattleMap& bm, int caster_idx, int tgt_idx, Agent::Stats& tgt_stats, int damage);

    // The creatures a cast reaches, as executeSpellBody resolves them (W3b3c; the spell-turn forecast
    // reads the same list). castBaseTargets: the explicit targets or the area's catchment, less a type
    // the spell can't affect. castFinalTargets: the target cap (`twinned`: its +1), Share Spells, the
    // faction rule for heals, the safe set (Evoker, Careful, Sculpt Spells, selective areas), and the
    // caster's own square for an Emanation.
    [[nodiscard]] std::vector<int> castBaseTargets(const BattleMap& bm, const SpellAction& action,
                                                   const Spell& sp) const;
    [[nodiscard]] std::vector<int> castFinalTargets(const BattleMap& bm, const SpellAction& action, const Spell& sp,
                                                    std::vector<int> targets, bool twinned,
                                                    const std::vector<int>& careful_set, bool careful,
                                                    CastTargetNotes* notes = nullptr) const;
    // Evoker Sculpt Spells (L6, SRD 5.2, 5c.5): for an Evocation area spell, the creatures among `hit`
    // the caster shields, in order: its allies it can see (never itself), not already in `already_safe`,
    // up to 1 + spell_level. Empty for anyone else, or a Single/Multiple spell. executeSpell adds them to
    // the cast's safe set; the area planners count them as spared.
    [[nodiscard]] std::vector<int> sculptSpellsPicks(const BattleMap& bm, int caster_idx, const Spell& sp,
                                                     int spell_level, const std::vector<int>& hit,
                                                     const std::vector<int>& already_safe) const;

    // Call Lightning re-bolt (5c.5). callLightningSpellIdx: the caster's "Call Lightning" entry while it
    // concentrates on the storm (-1 otherwise). callLightningBolt: a bolt at (col,row) as a resolved
    // SpellAction with rebolt set (no slot, no Counterspell window; the caller charges the Action).
    [[nodiscard]] int callLightningSpellIdx(const BattleMap& bm, int caster_idx) const;
    // T7.4 repeatable actions, the generalized re-bolt. actionSpell: the Spell a SpellAction resolves as
    // (a rebolt on a spell with a sub_action resolves as the sub_action). repeatActionSpellIdx: the
    // caster's spell that offers a repeat action right now (Call Lightning's storm, or the spell with a
    // sub_action it concentrates on), -1 if none. repeatActionCast: that action aimed at (col,row), as a
    // resolved SpellAction with rebolt set (no slot, no Counterspell window; the caller charges the Action).
    [[nodiscard]] static const Spell& actionSpell(const std::vector<Spell>& spells, const SpellAction& a) noexcept;
    [[nodiscard]] int repeatActionSpellIdx(const BattleMap& bm, int caster_idx) const;
    SpellResult repeatActionCast(BattleMap& bm, int caster_idx, int col, int row);
    // Cloud of Daggers' Magic action (a sub_action with moves_zone): the caster's static zone of
    // spell_idx. spellZoneCenter: its centre cell ({-1,-1} if none). moveSpellZone: teleport it so it
    // is centred on (col,row), at most mover.range ft (Chebyshev) from its centre, re-traced there;
    // each creature it lands on (not in it before) takes the zone's effect, once per turn. False,
    // nothing moved, if there is no zone, the cell is off the map or its own centre, or out of range.
    [[nodiscard]] Cell spellZoneCenter(const BattleMap& bm, int caster_idx, int spell_idx) const;
    bool moveSpellZone(BattleMap& bm, int caster_idx, int spell_idx, const Spell& mover, int col, int row);
    SpellResult callLightningBolt(BattleMap& bm, int caster_idx, int col, int row);
    // Automated: on a fresh turn, a caster concentrating on Call Lightning calls a bolt as its Action
    // where it catches the most enemies and no living ally (itself included). True if it bolted.
    bool npcTryCallLightningBolt(BattleMap& bm, int idx);
    // Automated (T7.4): the same for a spell with a sub_action (Lightning Ring, the Investitures): the
    // Action, aimed where it catches the most enemies and no living ally. True if it acted.
    bool npcTryRepeatAction(BattleMap& bm, int idx);

    // Psi Warrior Telekinetic Movement: spend the once-per-rest "Telekinetic Movement" use to push a
    // creature up to 30 ft straight away from the Psi Warrior. Returns feet moved, or -1 if unavailable.
    int applyTelekineticMovement(BattleMap& bm, int idx, int target_idx) noexcept;

    // Battle Master Riposte (on-miss DEFENDER reaction) — post-hoc entry. After a missing melee
    // attack the engine flags the target's riposte_available; the GUI prompts (or the auto/RL path
    // calls maybeRiposteInline) and invokes this to commit the riposte: spend the reaction + 1
    // Superiority Die, make a melee attack defender→attacker, and on a hit add the Superiority Die to
    // the damage. Returns the riposte AttackResult (invalid if the flag wasn't set / no die / no weapon).
    [[nodiscard]] AttackResult applyRiposte(BattleMap& bm, int defender_idx,
                                            int attacker_idx, int weapon_idx) noexcept;

    // Battle Master Maneuver (on-hit): spend 1 Superiority Die, add it to the hit's damage (doubled on a
    // crit, the weapon's damage type, folded into `result` in place), then apply one rider: 0=Trip
    // (STR save or Prone), 1=Menacing (WIS save or Frightened), 2=Pushing (15 ft), 3=Goading,
    // 4=Distracting, 5=Disarming. A target the die drops gets no save and no effect.
    // Clears maneuver_available. Returns a ManeuverResult with save details / push distance /
    // extra_damage (the die's damage) / extra_target_down.
    ManeuverResult applyManeuverEffect(BattleMap& bm, int attacker_idx, int target_idx, int maneuver_type,
                                       AttackResult& result) noexcept;

    // Arcane Archer Arcane Shot (ARCANE_ARCHER_PLAN.md AA2), on-hit options. After a ranged weapon
    // hit (conditions.arcane_shot_available), spend one "Arcane Shot" use (once per turn) and apply a
    // KNOWN option: Banishing (psychic 1 die, CHA save → banished until the end of its next turn),
    // Beguiling (psychic 2 dice, WIS save → Charmed by the archer until the start of the archer's
    // next turn; ends early if the archer attacks/damages it or forces it to save), Bursting (force
    // 2 dice to the target and each creature in a 10-ft emanation from it), Grasping (slashing 1
    // die, STR save → Restrained for 1 minute; escapeGraspingShot), Shadow (psychic 1 die, WIS save
    // → Blinded until the end of its next turn). The target's damage is folded into `result`.
    ArcaneShotResult applyArcaneShot(BattleMap& bm, int archer_idx, int target_idx, int option,
                                     AttackResult& result) noexcept;

    // Arcane Archer Arcane Shot (AA3), the no-attack-roll options. Each replaces one attack of the
    // Attack action (the attack budget is the caller's) and spends one use, once per turn, with a
    // RANGED weapon (weapon_idx). Neither rolls to hit, so neither is affected by cover.
    // canUseArcaneShot: the shared gate (Fighter L3+ Arcane Archer, knows `option`, a use left,
    // none used this turn).
    [[nodiscard]] bool canUseArcaneShot(const BattleMap& bm, int archer_idx, int option) const noexcept;

    // The cells of a Piercing Shot's 30-ft line from the archer toward (aim_col, aim_row). It passes
    // through objects (walls don't stop it).
    [[nodiscard]] std::vector<Cell> piercingShotCells(const BattleMap& bm, int archer_idx,
                                                      int aim_col, int aim_row) const;

    // Piercing Shot: each creature in the line makes a DEX save. Fail: weapon damage + 2 dice
    // Piercing; success: half of that.
    ArcaneShotSaveResult piercingShot(BattleMap& bm, int archer_idx, int weapon_idx,
                                      int aim_col, int aim_row) noexcept;

    // Seeking Shot target legality: a creature within the weapon's long range (no line of sight
    // needed; "seen in the past minute" isn't tracked, so any creature on the archer's level).
    [[nodiscard]] bool seekingShotTargetValid(const BattleMap& bm, int archer_idx, int weapon_idx,
                                              int target_idx) const noexcept;

    // Seeking Shot: the target makes a DEX save. Fail: weapon damage + 2 dice Force; success: half
    // the weapon damage.
    ArcaneShotSaveResult seekingShot(BattleMap& bm, int archer_idx, int weapon_idx, int target_idx) noexcept;

    // Shared by the two above once their gates pass: spends the use and resolves each DEX save.
    ArcaneShotSaveResult finishArcaneSaveShot(BattleMap& bm, int archer_idx, const Weapon& w,
                                              ArcaneShotOption opt, const std::vector<int>& targets,
                                              ArcaneShotSaveResult res) noexcept;

    // Curving Shot (Arcane Archer L7, AA4): after a ranged weapon miss (conditions.curving_shot_available),
    // spend the Bonus Action to reroll the attack against a different creature the archer can see,
    // within the weapon's range and within 60 ft of the original target. curvingShotTargets lists the
    // legal creatures; applyCurvingShot spends the Bonus Action and resolves the new attack.
    [[nodiscard]] std::vector<int> curvingShotTargets(const BattleMap& bm, int archer_idx, int original_idx,
                                                      int weapon_idx) const noexcept;

    AttackResult applyCurvingShot(BattleMap& bm, int archer_idx, int original_idx, int new_target_idx,
                                  int weapon_idx) noexcept;

    // Ever-Ready Shot (Arcane Archer L10, AA4): at combat start, each such archer with no Arcane Shot
    // uses left regains one. RNG-free; call once after initiative.
    void applyEverReadyShot(BattleMap& bm) noexcept;

    // Indomitable Teleport (Arcane Archer L15, AA5): after an Indomitable reroll SUCCEEDS on a spell
    // save, the archer may teleport up to 60 ft to an unoccupied space it can see. The cast flow opens
    // an AfterSave window for it (applySaveFailReaction flags it on the in-flight cast).
    [[nodiscard]] bool canIndomitableTeleport(const BattleMap& bm, int idx) const noexcept;

    [[nodiscard]] bool isIndomitableTeleportDestination(const BattleMap& bm, int idx, Cell dest) const;

    bool applyIndomitableTeleport(BattleMap& bm, int idx, int col, int row);

    [[nodiscard]] std::vector<ReactionOption> indomitableTeleportOptions() const;

    // Masterful Shots (Arcane Archer L18, AA5): a Reaction when a creature the archer can see misses
    // it with an attack roll. The archer moves up to half its Speed away from the attacker without
    // provoking Opportunity Attacks, then makes one ranged weapon attack against it if it is in range.
    // Offered through the AfterAttack window (GUI) or the decider (auto).
    [[nodiscard]] bool canMasterfulShots(const BattleMap& bm, int archer_idx, int attacker_idx) const;

    // A Ranged weapon slot that can attack attacker_idx from `from` (one without the long-range
    // Disadvantage first), or -1.
    [[nodiscard]] int  masterfulShotsWeapon(const BattleMap& bm, int archer_idx, int attacker_idx,
                                            Cell from) const;

    // The archer's own cell (no move), or a cell reachable on foot within half its Speed, unoccupied,
    // and farther from the attacker than where it stands.
    [[nodiscard]] bool isMasterfulShotsDestination(const BattleMap& bm, int archer_idx, int attacker_idx,
                                                   Cell dest) const;

    // The engine's pick: a legal cell from which a weapon reaches the attacker (without long-range
    // Disadvantage if possible), as far from it as possible, then the shortest move.
    [[nodiscard]] Cell masterfulShotsDestination(const BattleMap& bm, int archer_idx, int attacker_idx) const;

    // Spend the Reaction, move to (col,row) (-1,-1 = masterfulShotsDestination), then attack. Returns
    // the attack (invalid when ineligible, the cell is illegal, or the attacker is out of range).
    AttackResult applyMasterfulShots(BattleMap& bm, int archer_idx, int attacker_idx, int col, int row);

    [[nodiscard]] std::vector<ReactionOption> masterfulShotsOptions() const;

    // Grasping Shot escape: an action by the restrained creature, or a creature within 5 ft of it,
    // makes a STR (Athletics) check against the archer's Arcane Shot DC; success ends Restrained.
    // The action cost is the caller's to charge.
    GraspingEscapeResult escapeGraspingShot(BattleMap& bm, int actor_idx, int target_idx) noexcept;

    // True if target_idx is Restrained by a Grasping Shot.
    [[nodiscard]] bool heldByGraspingShot(int target_idx) const noexcept;

    // Battle Master Sweeping Attack (on-hit): spend 1 Superiority Die to splash the same attack onto a
    // 2nd creature within 5 ft of the original target. If the original attack roll (result.total_roll)
    // would hit the 2nd creature's AC, it takes superiority-die damage of the attack's damage type.
    // Clears maneuver_available. action/result are the original (primary) attack.
    ManeuverResult applySweepingAttack(BattleMap& bm, const Attack& action, const AttackResult& result,
                                       int secondary_idx) noexcept;

    // Battle Master bonus-action maneuvers. Each spends 1 Superiority Die (returns false / 0 if none).
    //  · Rally: grant a creature within 30 ft Temporary HP = superiority die + your CHA modifier.
    //    Returns the temp HP granted (0 = could not — no die or bad index).
    int  applyRally(BattleMap& bm, int fighter_idx, int target_idx) noexcept;

    //  · Feinting Attack: feint a creature within 5 ft → Advantage on your next attack vs it this turn
    //    and that hit adds the die to damage (feint_target_idx; consumed in applyAttackResult).
    bool applyFeintingAttack(BattleMap& bm, int fighter_idx, int target_idx) noexcept;

    //  · Quick Toss: arm a superiority-die damage bonus on your next thrown-weapon attack this turn
    //    (quick_toss_die_pending). The GUI then makes the actual thrown attack.
    bool prepareQuickToss(BattleMap& bm, int fighter_idx) noexcept;

    // Battle Master Precision Attack (on-miss): spend 1 Superiority Die, add 1d8/d10 to the
    // attack roll, and recompute the hit (may convert a miss to a hit with full damage).
    // Clears maneuver_precision_available. Mutates result in place (mirrors applyGuidedStrike).
    // A miss lifted to the target's AC by a post-roll bonus becomes a hit: roll and apply the weapon's
    // damage. Shared by Precision Attack and an automated Bardic Inspiration die (5c.3).
    void landMissedAttack(BattleMap& bm, const Attack& action, AttackResult& result, const char* label) noexcept;
    void applyPrecisionAttackEffect(BattleMap& bm, const Attack& action, AttackResult& result) noexcept;

    // ══ Monk (combat_monk.cpp) ═══════════════════════════════════════════════════════════════════
    // Monk Way of the Open Hand L17 — plant Quivering Palm vibrations on target_idx after an Unarmed
    // Strike hit, spending Focus Points. Builds a delayed-trigger condition (10d12 Force, CON save for
    // half) that the monk later detonates via triggerDelayedEffect. Only one creature may be affected
    // at a time, so any prior vibrations this monk planted are ended first. Returns true on success.
    bool plantQuiveringPalm(BattleMap& bm, int monk_idx, int target_idx) noexcept;

    // Shadow Step (L6+): a Bonus Action teleport for Warrior of Shadow Monks. L6 requires dim/dark,
    // L11+ works from any light level. Sets shadow_step_advantage flag for next attack. Returns true
    // iff teleport succeeds. The GUI handles target-cell selection (like Psychic Teleportation).
    bool shadowStepTeleport(BattleMap& bm, int idx, int target_col, int target_row) noexcept;

    // Cloak of Shadows (L17): a Bonus Action for Warrior of Shadow Monks. Gain Invisible condition
    // in dim/dark light. Invisibility persists through attacks (doesn't end on action). Returns true
    // iff activated. Expires on turn start if agent moves to bright light.
    bool cloakOfShadows(BattleMap& bm, int idx) noexcept;

    // Shadow Arts: Darkness (L3): a Warrior of Shadow Monk spends 1 Focus Point to fill a 15-ft-radius
    // Sphere (centered on the chosen point) with magical Darkness for 1 minute. The casting Monk can
    // see through their own Darkness (the light effect is tagged see-through for this Monk), so they
    // are not Blinded by it; other creatures inside without Devil's Sight gain the Blinded condition.
    // Returns the new light-effect id (>= 0) on success, or -1 on failure (wrong class/level/no focus).
    int shadowArtsDarkness(BattleMap& bm, int idx, int target_col, int target_row) noexcept;

    // Elemental Attunement (L3): Magic action + 1 Focus Point → for the rest of the encounter (the sim
    // doesn't track the 10-min duration; reset on a short/long rest) the Monk's unarmed strikes reach
    // +10 ft, deal the chosen element (Acid/Cold/Fire/Lightning/Thunder), and can push/pull the target
    // 10 ft. `element` is a MagicDamage_t value. Returns true on success, false on wrong class/level/no
    // focus / invalid element.
    bool activateElementalAttunement(BattleMap& bm, int idx, int element) noexcept;

    // Elemental Attunement push/pull rider: while attunement is active, an unarmed hit can push the
    // target 10 ft away (pull=false) or pull it 10 ft toward the Monk (pull=true). No save. Returns the
    // feet actually moved (0 if blocked/invalid).
    int elementalAttunementMove(BattleMap& bm, int attacker_idx, int target_idx, bool pull) noexcept;

    // Elemental Burst (L6): Magic action + 2 Focus Points → a 20-ft-radius sphere centered on the chosen
    // point. Each creature there (faction-aware: allies of the caster are spared) makes a DEX save vs the
    // Monk's Ki DC (8 + PB + WIS); on a failure it takes (Martial Arts die count) × d8 of the chosen
    // element, half on a success. `element` is a MagicDamage_t value. Returns true on success.
    bool elementalBurst(BattleMap& bm, int idx, int target_col, int target_row, int element) noexcept;

    // Monk Stunning Strike (SRD 5.2): after a hit with a Monk weapon or an Unarmed Strike
    // (stunning_strike_available), spend 1 Focus Point; the target makes a CON save against the Focus
    // DC (8 + WIS + PB) or is Stunned until the start of the Monk's next turn. On a success its Speed is
    // halved and the next attack roll against it has Advantage, for as long. Once per turn.
    StunningStrikeResult applyStunningStrike(BattleMap& bm, int attacker_idx, int target_idx) noexcept;

    // Monk Warrior of the Open Hand — Open Hand Technique (SRD 5.2): a Flurry hit
    // (open_hand_rider_available) imposes one effect, free: Topple (DEX save or Prone), Push (STR save or
    // pushed up to 15 ft) or Addle (no Opportunity Attacks until its next turn), against the Focus DC.
    // `option` is an OpenHand* code; OpenHandToppleElsePush picks Topple, or Push on a Prone target.
    OpenHandRiderResult applyOpenHandRider(BattleMap& bm, int attacker_idx, int target_idx, int option) noexcept;

    // Monk Warrior of Mercy — Hand of Healing (L3+): a Bonus Action that spends 1 Focus Point to heal a
    // creature within reach for (Martial Arts die + WIS mod). At L6 (Physician's Touch) it also ends one
    // of Blinded/Deafened/Paralyzed/Poisoned/Stunned on the target. free=true folds the heal into a Flurry
    // strike that it replaces (L3 RAW; executeFlurryOfBlows passes it): no Focus Point, no Bonus Action.
    HandOfHealingResult handOfHealing(BattleMap& bm, int monk_idx, int target_idx, bool free = false) noexcept;

    // Monk Warrior of the Open Hand — Wholeness of Body (L6+): a Bonus Action that spends one use of the
    // "Wholeness of Body" resource (PB per long rest) to heal yourself (Martial Arts die + WIS mod, min 1).
    // Returns the HP actually restored, or 0 if unavailable (wrong subclass/level, no uses, no Bonus Action).
    int wholenessOfBody(BattleMap& bm, int monk_idx) noexcept;

    // Monk Warrior of Mercy — Hand of Harm (L3+): once per turn, after a qualifying unarmed hit
    // (hand_of_harm_available), spend 1 Focus Point to add (Martial Arts die + WIS mod) Necrotic damage to
    // the AttackResult and the target's HP. At L6 (Physician's Touch) the target also becomes Poisoned. At
    // L11 (Flurry of Healing and Harm) it costs no Focus Point and may be used any number of times per turn,
    // but only once per target. Mirrors applyPsionicStrikeEffect (deferred on-hit rider).
    void applyHandOfHarmEffect(BattleMap& bm, int attacker_idx, int target_idx, AttackResult& result) noexcept;

    // Monk Flurry of Blows (SRD 5.2): spends 1 Focus Point and the Bonus Action for two unarmed strikes
    // (three from L10) against target_idx, stopping if it drops. An Open Hand Monk applies Open Hand
    // Technique on each hit (rider_option: an OpenHand* code, -1 = none). A Warrior of Mercy may pass
    // heal_target >= 0 to replace one strike with a free Hand of Healing on that creature. Returns
    // valid=false (nothing spent) without a Focus Point or a Bonus Action.
    FlurryResult executeFlurryOfBlows(BattleMap& bm, int attacker_idx, int target_idx, int rider_option,
                                      int heal_target = -1) noexcept;

    // ══ Paladin (combat_paladin.cpp) ═════════════════════════════════════════════════════════════
    // Lay on Hands (Paladin): spends from the "Lay on Hands" pool resource to heal a target.
    // Clamps the spent amount to the min of (pool remaining, target's HP deficit).
    // Returns actual HP healed (0 if nothing to heal, -1 if no pool remaining).
    static int layOnHands (BattleMap& bm, int caster_idx, int target_idx, int amount) noexcept;

    // Sacred Weapon (Paladin Oath of Devotion): Bonus Action, spend 1 Channel Oath use to add
    // +CHA mod (min +1) to weapon attack rolls for 1 minute (10 rounds). Requires Oath of Devotion
    // and an available Channel Oath use. Returns the attack bonus granted, or -1 if it could not
    // be activated (wrong oath, no resource, or already active).
    int activateSacredWeapon(BattleMap& bm, int idx) noexcept;

    // Vow of Enmity (Paladin Oath of Vengeance L3): spend 1 Channel Oath use to swear enmity against
    // a visible enemy within 30 ft, gaining Advantage on attacks against it for 1 minute (or until
    // used again). On the target's death the vow auto-transfers to the nearest enemy within 30 ft
    // (see applyUnconscious). Returns true on success, false if not eligible (wrong oath, no resource,
    // out of range/LOS). Sets vow_of_enmity_target/turns; ticked down in beginTurn.
    bool activateVowOfEnmity(BattleMap& bm, int idx, int target_idx) noexcept;

    // Avenging Angel (Paladin Oath of Vengeance L20): Bonus Action, 10 minutes. Grants Fly 60 (+ hover)
    // and a Frightful Aura in the Aura of Protection (enemy WIS save at turn start or Frightened until
    // damaged; applied in beginTurn). Costs one "Avenging Angel" use per long rest, or a level-5 spell
    // slot when exhausted. Returns true on success. Sets avenging_angel_turns; ticked down in beginTurn.
    bool activateAvengingAngel(BattleMap& bm, int idx) noexcept;

    // Elder Champion (Paladin Oath of the Ancients L20): Bonus Action, 1 minute. Regain 10 HP at each
    // of your turn starts (beginTurn), and enemies in your Aura of Protection have Disadvantage on saves
    // vs your spells & Channel Oath options (rollSpellSave). Costs one "Elder Champion" use per long
    // rest, or a level-5 spell slot when exhausted. Returns true on success. Sets elder_champion_turns.
    bool activateElderChampion(BattleMap& bm, int idx) noexcept;

    // Inspiring Smite (Paladin Oath of Glory L3): immediately after a Divine Smite this turn, spend one
    // Channel Oath use to grant a creature within 30 ft (may be self) 2d8 + Paladin level temporary HP.
    // Once per turn. Returns the temp HP granted, or -1 if not allowed (wrong oath, no smite this turn,
    // already used, no resource, out of range).
    int activateInspiringSmite(BattleMap& bm, int idx, int target_idx) noexcept;

    // Living Legend (Paladin Oath of Glory L20): Bonus Action, 10 minutes. While active you gain a
    // reaction to reroll a failed saving throw (canLivingLegendReroll) and can turn your first weapon
    // miss each turn into a hit (maybeUnerringStrike). Costs one "Living Legend" use per long rest, or
    // a level-5 spell slot when exhausted. Returns true on success. Sets living_legend_turns.
    bool activateLivingLegend(BattleMap& bm, int idx) noexcept;

    // Paladin Divine Smite (on a melee/unarmed hit): spend a level-slot_level spell slot as a
    // Bonus Action to add (1 + min(slot_level,5))d8 Radiant, +1d8 vs Undead/Fiend. Requires
    // divine_smite_available, a free bonus action, the chosen slot, and no leveled spell cast
    // this turn; spends the slot + bonus action, sets leveled_spell_cast_this_turn and
    // divine_smite_used. Returns the Radiant damage dealt, or -1 if not allowed.
    int applyDivineSmiteEffect(BattleMap& bm, int attacker_idx, int target_idx,
                               int slot_level, AttackResult& result) noexcept;

    // Apply Soul of Vengeance: the paladin makes a melee attack against its sworn foe and spends its
    // reaction. Re-validates the reaction is free. Returns the counter-attack's result.
    [[nodiscard]] AttackResult applySoulOfVengeance(BattleMap& bm, int paladin_idx,
                                                    int attacker_idx, int weapon_idx) noexcept;

    // ── Paladin auras (team-scoped emanations) ─────────────────────────────
    // A Paladin's aura reaches itself and same-team allies within 10 ft (30 ft
    // at L18). The aura is suppressed while the Paladin is unconscious/incapacitated.
    // The shared primitive is rules::bestPaladinAura (rules.hpp) — the strongest CHA-mod
    // (min 1) bonus from any qualifying Paladin of level >= min_level reaching agent_idx, or 0
    // if none, optionally oath-scoped. It has no engine forwarder: it is unbound to Python and
    // every caller is inside rules.hpp itself (R3's forwarder cleanup).
    // Aura of Protection (L6+): the bonus that agent_idx adds to every saving throw.
    [[nodiscard]] int auraSaveBonus(const BattleMap& bm, int agent_idx) const noexcept;
    // Aura of Courage (L10+): agent_idx can't be Frightened while in an allied Paladin's aura.
    [[nodiscard]] bool hasAuraOfCourage(const BattleMap& bm, int agent_idx) const noexcept;
    // Aura of Warding (Oath of the Ancients L7+): agent_idx has Resistance to Necrotic, Psychic, and
    // Radiant damage while in an allied Ancients Paladin's Aura of Protection.
    [[nodiscard]] bool hasAuraOfWarding(const BattleMap& bm, int agent_idx) const noexcept;
    // Aura of Alacrity (Oath of Glory L7+): agent_idx's Speed increases by 10 ft while in an allied
    // Glory Paladin's Aura of Protection (the paladin itself always benefits — it is in its own aura).
    [[nodiscard]] bool hasAuraOfAlacrity(const BattleMap& bm, int agent_idx) const noexcept;

    // ══ Ranger (combat_ranger.cpp) ═══════════════════════════════════════════════════════════════
    // Misty Wanderer (Fey Wanderer Ranger L15): a slotless Misty Step (Bonus Action, ≤30 ft to an
    // unoccupied space you can see), spending one "Misty Wanderer" use. ally_idx >= 0 brings one willing
    // creature from within 5 ft (mistyWandererAllies) to (ally_col, ally_row), a free space within 5 ft of
    // the destination; a negative ally cell picks the first free one (mistyWandererAllyCell). Every check
    // runs before anything moves. autoMistyWanderer is the NpcDriver's use: a ranged Ranger an enemy has
    // in reach teleports to the nearest cell out of every enemy's reach or sight (shadowyDodgeDestination),
    // bringing an adjacent ally who is in melee too, if there is room.
    [[nodiscard]] std::vector<int> mistyWandererAllies(const BattleMap& bm, int idx) const;

    [[nodiscard]] bool isMistyWandererAllyCell(const BattleMap& bm, int ally_idx, Cell dest,
                                               int ranger_idx, Cell ranger_dest) const;

    [[nodiscard]] Cell mistyWandererAllyCell(const BattleMap& bm, int ally_idx, int ranger_idx,
                                             Cell ranger_dest) const;

    bool mistyWanderer(BattleMap& bm, int idx, int target_col, int target_row,
                       int ally_idx = -1, int ally_col = -1, int ally_row = -1) noexcept;

    bool autoMistyWanderer(BattleMap& bm, int idx) noexcept;

    // Beguiling Shot break rule: end any Charmed condition source_idx's Beguiling Shot put on target_idx.
    void endBeguilingCharm(BattleMap& bm, int source_idx, int target_idx) noexcept;

    // Dreadful Strike (L3): a weapon hit by a Gloom Stalker with Dread Ambusher uses left, once per
    // turn, flags dreadful_strike_available. Applying it spends a use and deals 2d6 Psychic (2d8 at L11)
    // to dreadful_strike_target, added to `result`; at L11 it leaves stalkers_flurry_pending for the
    // Stalker's Flurry choice. Returns true iff the damage was dealt.
    bool applyDreadfulStrikeEffect(BattleMap& bm, int attacker_idx, AttackResult& result);

    // Stalker's Flurry (L11), right after Dreadful Strike: 0 = neither, 1 = Sudden Strike (arms
    // sudden_strike_available — one free attack with the same weapon), 2 = Mass Fear. Returns true iff
    // a pending choice was resolved.
    bool chooseStalkersFlurry(BattleMap& bm, int attacker_idx, int option);

    // Mass Fear: the target and every other creature within 10 ft of it (allies too; never the Ranger)
    // makes a WIS save vs the Ranger's spell save DC or is Frightened of it until the start of the
    // Ranger's next turn. Returns how many became Frightened.
    int applyMassFear(BattleMap& bm, int ranger_idx, int target_idx);

    // Advantage half: true when `saver` (a Fey Wanderer Ranger L7+) has Advantage
    // on a save against `condition_name` ("Charmed" / "Frightened"). Every Charm/Fear save site asks.
    [[nodiscard]] bool beguilingTwistAdvantage(const BattleMap& bm, int saver,
                                               std::string_view condition_name) const;
    // Every save to avoid or end a condition asks this (SPECIES_PLAN.md D5): Fey Wanderer's
    // Beguiling Twist half, plus Stats::hasConditionSaveAdv (Brave, Fey Ancestry, Dwarven
    // Resilience, condition_save_adv). "" never has Advantage.
    [[nodiscard]] bool conditionSaveAdvantage(const BattleMap& bm, int saver,
                                              std::string_view condition_name) const;

    // Reaction half. Every site where a save to AVOID or END Charmed/Frightened succeeds calls
    // charmFearSaveSucceeded(saver). Each Fey Wanderer L7+ with its Reaction — the saver itself, or
    // one that can see the saver within 120 ft — that has a target may react: an automated one
    // (is_npc_automated) resolves at once (Frightened, on the enemy npcSelectTarget ranks first, else
    // the nearest), a human one is queued for the GUI (takeBeguilingTwistOffers → (reactor, saver)).
    void charmFearSaveSucceeded(BattleMap& bm, int saver);

    [[nodiscard]] bool canBeguilingTwist(const BattleMap& bm, int reactor, int saver) const;

    // A different creature (not the saver, not the reactor) the reactor can see within 120 ft.
    [[nodiscard]] std::vector<int> beguilingTwistTargets(const BattleMap& bm, int reactor, int saver) const;

    // Spend the Reaction; the target makes a WIS save vs the Ranger's spell DC or is Charmed
    // (frightened = false) / Frightened of the Ranger for 1 minute, repeating the save at the end of
    // each of its turns. Returns true iff the reaction was spent.
    bool applyBeguilingTwist(BattleMap& bm, int reactor, int saver, int target, bool frightened);

    [[nodiscard]] std::vector<std::pair<int,int>> takeBeguilingTwistOffers();

    // Sudden Strike: the creatures the armed free attack may strike — a different creature within 5 ft
    // of the Dreadful Strike target, not an ally, alive and in play, in reach/range + LoS of the same
    // weapon. Empty unless sudden_strike_available.
    [[nodiscard]] std::vector<int> suddenStrikeTargets(const BattleMap& bm, int attacker_idx) const;

    // The automated Ranger's half (D3/D4): spend a pending Dreadful Strike on a target still standing,
    // then pick Sudden Strike when it has a target, else Mass Fear. A no-op when nothing is pending.
    void autoDreadfulStrike(BattleMap& bm, int attacker_idx);
    // An empty AttackResult for an automated on-hit rider (Dreadful Strike, Giant Ancestry) that
    // carries the offering hit's Critical Hit, so the rider's dice double on a crit (BT1).
    [[nodiscard]] AttackResult critScratch(int attacker_idx) const noexcept {
        AttackResult s;
        if (rx_.attack().action.attacker_idx == attacker_idx) {
            s.critical      = last_attack_result_.critical;
            s.crit_canceled = last_attack_result_.crit_canceled;
        }
        return s;
    }

    // primalCompanionOf: the Ranger's live (in play, not dead) Primal Companion, or -1.
    // companionRanger: the Beast Master Ranger L3+ that owns companion `comp_idx`, or -1.
    [[nodiscard]] int primalCompanionOf(const BattleMap& bm, int ranger_idx) const;

    [[nodiscard]] int companionRanger(const BattleMap& bm, int comp_idx) const;

    // True when `comp_idx` is a Primal Companion whose action this turn is limited to Dodge: its
    // Ranger is alive, not Incapacitated, and did not command it (companion_commanded) on its turn.
    [[nodiscard]] bool companionRestricted(const BattleMap& bm, int comp_idx) const;
    // Command (Flee or Approach): the caster whose Command binds this creature this turn, or -1. The
    // GUI offers such a creature Dash as its only Action and no Bonus Action (it spends the turn moving
    // away from, or toward, the caster).
    [[nodiscard]] int commandMoveSource(int agent_idx) const noexcept;

    // Command (Bonus Action): the companion may take any action on its next turn (and, from L7,
    // Dash/Disengage/Hide with its Bonus Action; from L11, Beast's Strike twice). Spends the
    // Ranger's Bonus Action. Returns true iff it was spent.
    [[nodiscard]] bool canCommandCompanion(const BattleMap& bm, int ranger_idx) const;

    bool commandCompanion(BattleMap& bm, int ranger_idx);

    // Beast's Strike in place of one of the Ranger's attacks. The CALLER pays the attack (the GUI's
    // attacks_remaining, the NpcDriver's st.attacks_remaining); armBeastsStrike then sets
    // beast_strikes_left (2 with Bestial Fury at L11, else 1). beastsStrikeTargets lists the enemies
    // the companion can strike where it stands. beastsStrike spends one strike (before the roll, so a
    // parked attack never repeats it) and launches the companion's attack. Completed when refused.
    bool armBeastsStrike(BattleMap& bm, int ranger_idx);

    [[nodiscard]] std::vector<int> beastsStrikeTargets(const BattleMap& bm, int ranger_idx) const;

    FlowStatus beastsStrike(BattleMap& bm, int ranger_idx, int target_idx);

    // Tombstone every Primal Companion whose Ranger has died (death, not 0 HP) or left play.
    void vanishOrphanedCompanions(BattleMap& bm);

    // ══ Rogue (combat_rogue.cpp) ═════════════════════════════════════════════════════════════════
    // Rogue Cunning Strike rider application (save + condition): Poison/Trip/Withdraw/KnockOut/Obscure.
    // Internal helper called by applyCunningStrikeEffect after the Sneak Attack dice are spent. result
    // is forwarded so the Assassin's Envenom Weapons (L13+) bonus 2d6 Poison (on a failed Poison save,
    // ignoring Poison Resistance) folds into the same AttackResult/target HP.
    void applyCunningStrikeRiders(BattleMap& bm, int attacker_idx, int target_idx,
                                  const std::vector<int>& effects, AttackResult& result) noexcept;

    // Apply Rogue Sneak Attack + optional Cunning Strike riders out of band, after a qualifying hit
    // (cunning_strike_available). Rolls (sneak_dice − rider cost)d6, adds it to result/damage and the
    // target's HP, marks Sneak Attack used, then applies any rider conditions. effects: rider codes
    // (0=Poison 1=Trip 2=Withdraw 4=KnockOut 5=Obscure); empty = full Sneak Attack with no rider.
    // Invalid/over-budget rider sets are ignored (full Sneak Attack still applies, no rider).
    //
    // round_num (default -1 = caller doesn't track rounds): the current combat round (0 = first
    // round). Drives the Assassin subclass round-1 features folded into this Sneak Attack:
    //   · Assassinate (L3+): +Rogue-level flat damage on a first-round Sneak hit.
    //   · Envenom Weapons (L13+): the Poison rider costs 0 Sneak dice and adds 2d6 Poison ignoring
    //     Resistance (applied in applyCunningStrikeRiders on a failed save).
    //   · Death Strike (L17+): a first-round Sneak hit forces a CON save (DC 8 + DEX + PB); on a
    //     failure the whole attack's damage is doubled.
    void applyCunningStrikeEffect(BattleMap& bm, int attacker_idx, int target_idx,
                                  const std::vector<int>& effects, AttackResult& result,
                                  int round_num = -1) noexcept;

    // Soul Blades — Homing Strikes (L9): after a MISS with a Psychic Blade, spend 1 Psionic Energy
    // Die, roll it and add the result to the attack roll; if that converts the miss to a hit, roll
    // damage and apply it (the die is expended only when it causes a hit). Returns true iff it
    // converted to a hit. v1: a Homing-converted hit does NOT open the Sneak Attack window.
    bool applyHomingStrike(BattleMap& bm, int attacker_idx, int target_idx, int weapon_idx,
                           AttackResult& result) noexcept;

    // Soul Blades — Psychic Teleportation (L9): a Bonus Action; spend 1 Psionic Energy Die, roll it,
    // and teleport up to (10 × roll) feet to the target cell. Returns true on success (in range +
    // unoccupied). Spends the die only on a successful teleport.
    bool psychicTeleportation(BattleMap& bm, int idx, int target_col, int target_row) noexcept;

    // Psychic Veil (L13): a Magic action → gain the Invisible condition. Once per Long Rest, or by
    // expending 1 Psionic Energy Die. Returns true if activated.
    bool activatePsychicVeil(BattleMap& bm, int idx) noexcept;

    // Rend Mind (L17): after a Psychic-Blade Sneak Attack, force a WIS save (DC 8 + DEX + PB) or be
    // Stunned for 1 minute (repeat the save at end of each of its turns). Once per Long Rest, or by
    // expending 3 Psionic Energy Dice. canRendMind gates availability; applyRendMind resolves it and
    // returns true iff the target is Stunned.
    [[nodiscard]] bool canRendMind(const BattleMap& bm, int attacker_idx) const noexcept;

    bool applyRendMind(BattleMap& bm, int attacker_idx, int target_idx) noexcept;

    // ══ Sorcerer (combat_sorcerer.cpp) ═══════════════════════════════════════════════════════════
    // Innate Sorcery (L1): Bonus Action, spend 1 use to gain +1 spell save DC and
    // advantage on spell attack rolls for 1 minute (10 rounds). Returns true if
    // activated, false otherwise (not a Sorcerer / no uses left).
    // Sorcery Incarnate (L7): with no uses left, 2 Sorcery Points activate it instead.
    bool activateInnateSorcery(BattleMap& bm, int idx) noexcept;

    // Sorcery Incarnate (L7): true while a Sorcerer of level 7+ has Innate Sorcery running. While
    // it is, the caster may put TWO Metamagic options on one spell (SpellAction::metamagic +
    // metamagic2) — the GUI gates its second arm-slot on this, and executeSpell enforces it.
    [[nodiscard]] static bool sorceryIncarnateActive(const Agent::Stats& s) noexcept;

    // Draconic L14 — Dragon Wings: grant fly speed = walk speed (persistent, no concentration).
    // Toggle: activating when already active (dragon_wings_active = true) resets fly speed to 0
    // and clears the flag. Returns true if the agent is a Draconic Sorcerer L14+.
    bool activateDragonWings(BattleMap& bm, int idx) noexcept;

    // Draconic L6 Elemental Affinity — resistance half (Bonus Action, 1 SP): spend 1 Sorcery Point
    // to gain resistance (0.5x) to the chosen draconic damage type for 1 hour (600 rounds in the sim).
    // Gate: Draconic L6+, draconic_affinity_type >= 0, >= 1 SP, not already active. Returns true if used.
    bool activateDraconicResistance(BattleMap& bm, int idx) noexcept;

    // Clockwork L14 Trance of Order (Bonus Action). For 1 minute (10 rounds): attacks against this
    // sorcerer can't benefit from Advantage, and they treat their own d20 of 9-or-lower as a 10 on
    // D20 Tests (applyTranceFloor). Free 1/long rest via the "Trance of Order" Resource, else 5
    // Sorcery Points. Sets trance_of_order_turns = 10 and spends the bonus action. Returns true if used.
    bool activateTranceOfOrder(BattleMap& bm, int idx) noexcept;

    // Clockwork L6 Bastion of Law (Magic Action). Spend 1-5 Sorcery Points to ward `target_idx`
    // (self or a creature within 30 ft) with a pre-rolled (sp)d8 absorption pool stored in
    // Stats::bastion_ward. Overwrites any existing ward on the target. Returns the ward total
    // rolled, or -1 on failure (gating / range / not enough Sorcery Points).
    int activateBastionOfLaw(BattleMap& bm, int caster_idx, int target_idx, int sp) noexcept;

    // Bastion of Law absorption: reduce `dmg` by the remaining bastion_ward on `s`, decrementing
    // the ward (caller persists `s`). Returns the post-ward damage. Logs when the ward soaks. Called
    // at each damage-absorption site BEFORE temp HP. No-op when ward == 0 or dmg <= 0.
    int applyBastionWard(BattleMap& bm, int idx, Agent::Stats& s, int dmg) noexcept;

    // Clockwork L18 Clockwork Cavalcade (Magic Action). Each ally within 30 ft of the caster (and the
    // caster) regains 100 HP and has its active spell-applied conditions ended. Free 1/long rest via
    // the "Clockwork Cavalcade" Resource, else 7 Sorcery Points. Returns the number of creatures
    // affected, or -1 on failure (gating / no use & < 7 Sorcery Points).
    int clockworkCavalcade(BattleMap& bm, int caster_idx) noexcept;

    // Aberrant L14 Revelation in Flesh (Bonus Action). Spend 1 Sorcery Point to transform for 10
    // minutes (100 rounds): gain a fly speed (= walk) with hover, a swim speed (= walk), and
    // truesight 60 ft (see Invisible creatures). Snapshots the prior speeds/truesight and reverts them
    // on expiry (beginTurn) / long rest. Gate Sorcerer/AberrantPath/L14+. Returns true if activated.
    bool activateRevelationInFlesh(BattleMap& bm, int idx) noexcept;

    // Aberrant L18 Warping Implosion. Teleport the caster to (dest_col,dest_row) — an unoccupied cell
    // within 120 ft it can see — then every OTHER creature within 30 ft of the space it LEFT makes a
    // Dexterity save vs the sorcerer's spell DC, taking 3d10 Force (half on a success). Free 1/long
    // rest via the "Warping Implosion" Resource, else 5 Sorcery Points. Gate Aberrant L18+. Returns the
    // number of creatures damaged, or -1 on failure (gating / range / occupied dest / no use & < 5 SP).
    int warpingImplosion(BattleMap& bm, int caster_idx, int dest_col, int dest_row) noexcept;

    // Font of Magic (L2): convert a remaining spell slot of slot_level (1-9) into
    // slot_level Sorcery Points (capped at max). Returns new SP total, or -1 if it
    // could not be done (not a Sorcerer / no such slot).
    int convertSlotToSorceryPoints(BattleMap& bm, int idx, int slot_level) noexcept;

    // Font of Magic (L2): spend Sorcery Points to create a temporary spell slot of
    // slot_level (1-5; cost 2/3/5/6/7). The slot is cleared at the next long rest.
    // Returns remaining SP, or -1 if it could not be done (not a Sorcerer / not enough SP).
    int createSpellSlot(BattleMap& bm, int idx, int slot_level) noexcept;

    // Sorcerer Metamagic — Sorcery Point cost per option (2024 PHB).
    static int metamagicSpCost(MetamagicOption opt) noexcept;

    // Wild Magic — Bend Luck (Sorcerer L6+): spend 1 Sorcery Point to roll 1d4 and apply it
    // as a bonus (boost=true) or penalty (boost=false) to the next D20 Test, via the additive
    // pending_roll_bonus_ path. Returns the 1d4 value rolled, or 0 on failure (not a L6+ Wild
    // Magic Sorcerer, or not enough Sorcery Points).
    int sorcererBendLuck(BattleMap& bm, int idx, bool boost) noexcept;

    // Wild Magic Surge (Sorcerer L3+, College of Wild Magic): roll d100 on the curated surge
    // table and return the classified effect band (1-10) + description. The effect itself is
    // applied by the caller (see known_limitations.md). effect == 0 if the agent is not a
    // L3+ Wild Magic Sorcerer.
    WildMagicSurgeResult rollWildMagicSurge(BattleMap& bm, int idx) noexcept;

    // Curated Wild Magic Surge table text for an effect band (1-10); "" if out of range.
    static std::string wildMagicSurgeDescription(int effect) noexcept;

    // Apply the engine-handled portion of a Wild Magic Surge effect band. Currently only
    // band 1 (Plant Growth — Quartered difficult terrain in a sphere on the caster) is applied
    // here; other bands return false (their application is handled by the caller / not yet
    // wired). Returns true if the engine applied the effect.
    bool applyWildMagicSurgeEffect(BattleMap& bm, int idx, int effect) noexcept;

    // Tides of Chaos (Wild Magic Sorcerer L3+): spend the use to grant the caster Advantage on
    // their next D20 Test (via grantPendingAdvantage). One use, regained on a long rest OR when a
    // Wild Magic Surge fires (see maybeWildMagicSurge). Returns true if the use was spent.
    bool activateTidesOfChaos(BattleMap& bm, int idx) noexcept;
    // The same use, spent instead on the caster's coming Initiative roll (2024: Initiative is
    // a D20 Test). Same eligibility check and resource spend as activateTidesOfChaos, but the
    // Advantage is held for this agent alone and used by rollInitiative / rollInitiativeFor.
    // Call before rolling. Returns true if the use was spent.
    bool armTidesForInitiative(BattleMap& bm, int idx) noexcept;

    // Aberrant Mind L3+ Psionic Sorcery: spend `spell_level` Sorcery Points to cast a psionic-list
    // spell without consuming a spell slot. Gate: AberrantPath L3+, spell_level >= 1, >= spell_level SP.
    // Caller must pass free_cast=true on the SpellAction so C++ skips slot consumption. Returns true
    // if the SP were spent (false on gating or insufficient SP).
    bool spendSorceryPointsForSpell(BattleMap& bm, int idx, int spell_level) noexcept;

    // Wild Magic Surge trigger (Sorcerer L3+, Wild Magic). Call immediately after the caster
    // resolves a Sorcerer spell cast with a spell slot (level ≥ 1). Rolls 1d20: on a natural 20
    // — OR automatically if Tides of Chaos is currently expended — it rolls + applies a surge
    // (rollWildMagicSurge + applyWildMagicSurgeEffect) and recharges Tides of Chaos. Returns the
    // applied surge (effect band 1-10), or effect == 0 if no surge occurred / not eligible.
    WildMagicSurgeResult maybeWildMagicSurge(BattleMap& bm, int idx) noexcept;

    // Wild Magic Surge OFFER phase — same trigger logic as maybeWildMagicSurge (nat-20 or an
    // expended Tides of Chaos forces a surge) but it only ROLLS, it does not apply. With Controlled
    // Chaos (L14) it rolls the table twice so the caller can use either result; with Tamed Surge
    // (L18) it sets can_choose_any so the caller may replace the roll with any band 1-10. Pair with
    // resolveWildMagicSurge() to apply the chosen band. surged == false means no surge occurred.
    WildMagicSurgeOffer offerWildMagicSurge(BattleMap& bm, int idx) noexcept;

    // Apply a chosen Wild Magic Surge band (1-10) selected from a WildMagicSurgeOffer:
    // applyWildMagicSurgeEffect + (if tides_expended) recharge Tides of Chaos. Returns the applied
    // WildMagicSurgeResult (effect == 0 if the band is out of range).
    WildMagicSurgeResult resolveWildMagicSurge(BattleMap& bm, int idx, int effect,
                                               bool tides_expended) noexcept;

    // End every lingering Wild Magic Surge effect on every agent (End Combat): the 1-minute
    // bands (2 shield — its +2 AC comes off too, 3 regen, 6 bonus-cast, 10 teleport) and the
    // one-shot flags (7 skip-next-turn, 8 extra action). A minute never outlasts the fight.
    void clearWildMagicSurgeEffects(BattleMap& bm) noexcept;

    // ══ Warlock (combat_warlock.cpp) ═════════════════════════════════════════════════════════════
    // One with Shadows (Warlock invocation 8): while in an area of Dim Light or Darkness,
    // cast Invisibility on self for free (no slot). Sets the Invisible condition (ends on the
    // Warlock's next attack/cast, like Invisibility). Returns true if applied, false if the
    // agent isn't an invocation-8 Warlock or isn't standing in dim/dark.
    bool applyOneWithShadows(BattleMap& bm, int idx) noexcept;

    // Celestial Warlock L14 — Searing Vengeance: when a Celestial warlock would make a death save at
    // the start of its turn, it may instead spring back to its feet — regaining half its HP maximum,
    // standing up, and searing every enemy within 30 ft for 2d8 + CHA radiant + Blinded (until the end
    // of the warlock's next turn). Once per long rest ("Searing Vengeance" resource). Auto-fires from
    // the start-of-turn death-save site. Returns true if it triggered (skip the normal death save).
    bool triggerSearingVengeance(BattleMap& bm, int idx) noexcept;

    // Fiend Warlock L14 — Hurl Through Hell. canHurlThroughHell: warlock_idx is a Fiend Warlock 14+
    // that hasn't tried it this turn (any turn), has the use or a Pact slot to restore it, and
    // target_idx is another creature, up and not already Banished. applyHurlThroughHell (after an
    // attack-roll hit that set conditions.hurl_through_hell_available): the target makes a CHA save
    // (rollFixedDcSave) vs the warlock's spell save DC. On a failure the use is spent (else a Pact slot,
    // no action), the target takes 8d10 Psychic (none if it is a Fiend; added to `result`) and is
    // Banished (Untouchable + Incapacitated) until the end of the warlock's next turn, then returns to
    // its space or the nearest free one. A target the damage drops stays put. A passed save spends
    // nothing. Either way the once-per-turn try is used. Returns the Psychic damage dealt on a
    // failure (>= 0), -2 on a passed save, -1 if not allowed.
    [[nodiscard]] bool canHurlThroughHell(const BattleMap& bm, int warlock_idx, int target_idx) const noexcept;
    int applyHurlThroughHell(BattleMap& bm, int warlock_idx, int target_idx, AttackResult& result) noexcept;

    // Great Old One Warlock L6 — Clairvoyant Combatant: as a Bonus Action, a GOO warlock makes telepathic
    // contact with one creature it can see within 60 ft, forcing a WIS save (vs the warlock's CHA spell
    // save DC). On a failure the warlock has Advantage on attack rolls against that creature, and the
    // creature has Disadvantage on attack rolls against the warlock, for the duration of the Awakened Mind
    // bond: 10 × Warlock level rounds, ticked on the warlock's turns (a directed "ClairvoyantCombatant"
    // ActiveAgentCondition, caster=warlock, agent=target). One bond at a time: a new activation removes
    // the warlock's earlier mark. Once per short/long rest ("Clairvoyant Combatant" resource); when
    // exhausted, a Pact Magic slot may be spent instead. Returns true if it activated (use surfaced via a
    // GUI bonus-action button).
    bool activateClairvoyantCombatant(BattleMap& bm, int warlock_idx, int target_idx) noexcept;

    // Steps of the Fey (Archfey Warlock L3): a Bonus-Action Misty Step (30 ft) cast with no slot,
    // spending one "Steps of the Fey" use. effect selects the rider: 0 None, 1 Refreshing (self 1d10
    // temp HP), 2 Taunting (WIS save near departure → FeyTaunt Disadvantage), 3 Disappearing (L6+,
    // self Invisible), 4 Dreadful (L6+, 2d10 Psychic near departure on a failed WIS save). The GUI
    // handles effect selection + target-cell selection. Returns true iff the teleport happens.
    // Misty Escape (L6): pass as_reaction=true to cast this Misty Step as a Reaction (spending the
    // reaction instead of a Bonus Action) in response to taking damage.
    bool stepsOfTheFey(BattleMap& bm, int idx, int target_col, int target_row, int effect,
                       bool as_reaction = false) noexcept;

    // Shared additional-effect rider for a Steps of the Fey / Misty Escape / Bewitching Magic Misty
    // Step. `from` is the square the warlock departed (Taunting/Dreadful key off it). effect: 1
    // Refreshing (self 1d10 temp HP), 2 Taunting (FeyTaunt on a failed WIS save), 3 Disappearing (self
    // Invisible), 4 Dreadful (2d10 Psychic on a failed WIS save), 0 = none. Caller has already gated.
    void applyStepsOfFeyRider(BattleMap& bm, int idx, const Cell& from, int effect) noexcept;

    // Bewitching Magic (Archfey Warlock L14): a free (no slot, no use, no action) Misty Step cast
    // immediately after an Enchantment/Illusion action-cast. Gates patron/L14 + 30-ft range, teleports,
    // and applies the chosen rider. The GUI enforces the "just cast Enchantment/Illusion" timing.
    bool bewitchingMistyStep(BattleMap& bm, int idx, int target_col, int target_row, int effect) noexcept;

    // Warlock Eldritch Smite (invocation 15, L5+, Pact of the Blade): on a pact-weapon hit, expend a
    // Pact Magic spell slot as a Bonus Action to add (slot_level + 1)d8 Force damage, and knock a
    // Huge-or-smaller target Prone. slot_level is the Warlock's pact slot level (pact_slot_level()).
    // Requires eldritch_smite_available, a free bonus action, a pact slot, and no leveled spell cast
    // this turn; spends the pact slot + bonus action, sets leveled_spell_cast_this_turn and
    // eldritch_smite_used. Returns the Force damage dealt, or -1 if not allowed.
    int applyEldritchSmiteEffect(BattleMap& bm, int attacker_idx, int target_idx,
                                 int slot_level, AttackResult& result) noexcept;

    // Warlock Lifedrinker (invocation 16, L9+, Pact of the Blade): after a pact-weapon hit
    // (lifedrinker_available), once per turn, add 1d6 (2d6 on a crit) of damage_type — Necrotic,
    // Psychic or Radiant (MagicDamage_t) — and, with heal, the warlock regains max(1, 5 + CON mod)
    // HP (a fixed Hit Point Die; no Hit Dice pool). Returns the damage dealt, or -1 if not allowed.
    int applyLifedrinkerEffect(BattleMap& bm, int attacker_idx, int target_idx,
                               int damage_type, bool heal, AttackResult& result) noexcept;

    // Warlock Magical Cunning (L2+): recover expended Pact Magic slots up to ceil(max/2)
    // — or all of them at L20 (Eldritch Master) — once per long rest. Returns true if used.
    bool useMagicalCunning(BattleMap& bm, int agent_idx);

    // Celestial Warlock Healing Light (L3+): spend d6 healing dice from the pool.
    // Validates healer is Celestial L3+, clamps num_dice, spends from resource, rolls and heals target.
    // Returns HP healed (0 if invalid).
    int useHealingLight(BattleMap& bm, int healer_idx, int target_idx, int num_dice);

    // ══ Wizard (combat_wizard.cpp) ═══════════════════════════════════════════════════════════════
    // Use a portent die on the next roll: validates agent is Diviner, has dice, and
    // hasn't used portent this round. Sets pending_portent_die which CombatEngine::roll()
    // will return instead of rolling. Decrements the Portent Dice resource.
    // die_index: index into agent's portent_dice deque (0-based)
    // current_round: current round number for per-round limit enforcement
    // Returns true on success, false if agent/die is invalid or already used this round.
    [[nodiscard]] bool usePortentDie(BattleMap& bm, int agent_idx, int die_index, int current_round) noexcept;

    // Regenerate portent dice pool for a Diviner after long rest.
    // Rolls count d20s and populates agent's portent_dice deque.
    void regeneratePortentDice(BattleMap& bm, int agent_idx) noexcept;
    // Portent automation (5c.4): an automated Diviner casting a save spell that imposes a condition arms
    // its lowest Portent die on the enemy target with the best save that the die still fails (once per
    // turn; dice are rolled on first need). portentDisarm refunds an armed die no save consumed.
    void npcArmPortent(BattleMap& bm, const SpellAction& action);
    // Metamagic automation (C6, 5c.6): an automated Sorcerer's cast with no option chosen gets one:
    // Careful Spell when its area would catch an exposed ally; else, on a leveled spell, Extended
    // Spell (concentration) or Empowered Spell (not concentration, rolls damage). Needs the option
    // known and the Sorcery Point. Called by beginCast / resolveCast on their copy of the action.
    void npcPickMetamagic(const BattleMap& bm, SpellAction& action) const;
    // Net enemies an area spell catches when aimed at `aim`: the enemies in the resolveAoeTargets catchment,
    // or 0 when it would also catch an exposed living ally (C16, below). Single-sources the catchment-scoring loop shared by npcPlanAoeCast (Step 6) and
    // the area branch of npcPlanControlCast (Step 8) — resolveAoeTargets is the SAME resolver executeSpell uses.
    // C16 (5c.6): a Harm area that would catch a living ally (the caster included) nothing spares
    // scores 0, a veto, unless the caster's Careful Spell can cover them all (npcCarefulCovers).
    [[nodiscard]] int npcAreaNetEnemies(const BattleMap& bm, const Spell& sp, int agent_idx,
                                        const Cell& aim) const noexcept;
    // The living allies, the caster included, that a Harm area aimed at `aim` would catch and that
    // nothing spares (safe list, Sculpt Spells, selective_targeting, "other than you"). C16, 5c.6.
    [[nodiscard]] std::vector<int> npcAreaExposedAllies(const BattleMap& bm, const Spell& sp, int agent_idx,
                                                        const Cell& aim) const;
    // True if the caster knows Careful Spell, has the Sorcery Point, and the spell is a save spell whose
    // Careful set (CHA mod creatures, at least 1; the caster is free) covers all of `exposed`.
    [[nodiscard]] bool npcCarefulCovers(const BattleMap& bm, int agent_idx, const Spell& sp,
                                        const std::vector<int>& exposed) const;
    void portentDisarm(BattleMap& bm);

    // ── Abjurer Wizard Arcane Ward ────────────────────────────────────────
    // Expend a spell slot as a bonus action to charge Arcane Ward (L3+).
    // Adds 2 × slot_level HP to the ward (capped at max = 2 × level + INT mod).
    // Returns true on success, false if agent is not an Abjurer L3+ or has no ward.
    [[nodiscard]] bool expendArcaneWardSlot(BattleMap& bm, int agent_idx, int slot_level) noexcept;

    // ══ Feats, fighting styles, Epic Boons, Weapon Mastery, species (combat_feats.cpp) ═══════════
    // Lucky (Origin feat) — spend one Luck Point to grant the agent Advantage on its next
    // d20 Test (via grantPendingAdvantage, consumed by the next d20 roll). Returns true if a
    // point was spent, false if the agent has the Lucky feat exhausted / no points remaining.
    bool spendLuckForAdvantage(BattleMap& bm, int idx);

    // ── Species features (SPECIES_PLAN.md SP4) ──
    // Orc Adrenaline Rush: a Bonus Action Dash that also grants temp HP equal to the PB.
    // PB uses per Short or Long Rest. The caller pays the Bonus Action (as for Cunning Action).
    [[nodiscard]] bool canAdrenalineRush(const BattleMap& bm, int idx) const noexcept;
    bool useAdrenalineRush(BattleMap& bm, int idx);
    // Dragonborn Draconic Flight (SP5, D8): from level 5, a Bonus Action gives a fly Speed equal
    // to the Speed for 100 rounds, once per Long Rest. It ends early on Incapacitated (beginTurn,
    // applyIncapacitated) or when dismissed, which is free. toggleDraconicFlight starts it when
    // canDraconicFlight holds (the caller pays the Bonus Action) and dismisses it while it runs;
    // false when it did neither.
    [[nodiscard]] bool canDraconicFlight(const BattleMap& bm, int idx) const noexcept;
    bool toggleDraconicFlight(BattleMap& bm, int idx);
    // ── Goliath (SP6) ────────────────────────────────────────────────────────────────────────
    // Large Form (D6): from level 5, a Bonus Action makes the Goliath Large (a 2×2 footprint) for
    // 100 rounds, with +10 ft Speed and Advantage on Strength checks; once per Long Rest. It needs
    // room: largeFormOrigin is the top-left of a free 2×2 that keeps the token's cell, {-1,-1}
    // when there is none (then it is refused). Ending it (free dismissal, the 100 rounds, a Long
    // Rest) shrinks the token back to its top-left cell. toggleLargeForm starts it (the caller
    // pays the Bonus Action) or dismisses it; false when it did neither.
    [[nodiscard]] Cell largeFormOrigin(const BattleMap& bm, int idx) const;
    [[nodiscard]] bool canLargeForm(const BattleMap& bm, int idx) const;
    bool toggleLargeForm(BattleMap& bm, int idx);
    void endLargeForm(BattleMap& bm, int idx, std::string_view why);
    // Giant Ancestry (D9), PB uses per Long Rest shared across the benefit:
    //  · Fire's Burn / Frost's Chill / Hill's Tumble ride a hit that dealt damage. The hit only
    //    offers it (conditions.giant_ancestry_available, set in applyAttackResult); the GUI
    //    prompts and calls applyGiantAncestryOnHit, the auto path calls autoGiantAncestry.
    //    Fire: +1d10 Fire. Frost: +1d6 Cold and the target's Speed −10 ft (the `slowed` flag).
    //    Hill: the target, Large or smaller, has the Prone condition.
    //  · Cloud's Jaunt: a Bonus Action teleport of up to 30 ft to an unoccupied space it can see.
    //    The caller pays the Bonus Action.
    //  · Stone's Endurance (reduce the damage by 1d12 + CON mod) and Storm's Thunder (1d8 Thunder
    //    to the attacker, within 60 ft) are reactions in the defender OnHit window.
    bool applyGiantAncestryOnHit(BattleMap& bm, int attacker_idx, AttackResult& result);
    void autoGiantAncestry(BattleMap& bm, int attacker_idx);
    [[nodiscard]] bool canCloudsJaunt(const BattleMap& bm, int idx) const;
    bool cloudsJaunt(BattleMap& bm, int idx, int col, int row);
    [[nodiscard]] bool canStonesEndurance(const BattleMap& bm, int reactor_idx) const;
    bool applyStonesEndurance(BattleMap& bm, int reactor_idx, AttackResult& r);
    [[nodiscard]] bool canStormsThunder(const BattleMap& bm, int reactor_idx, int attacker_idx) const;
    bool applyStormsThunder(BattleMap& bm, int reactor_idx, int attacker_idx);
    // Hellish Rebuke (SP6): the reaction spell, cast when the reactor is damaged by a creature it
    // can see within 60 ft. Offered in the defender OnHit window to a creature that knows it (its
    // spell list or a granted spell) with a free cast or a slot left. The attacker makes a DEX
    // save against the caster's spell save DC (the grant's ability when it has one) and takes
    // 2d10 Fire, +1d10 per slot level above 1, half on a success. A free granted cast is spent
    // first, else the lowest slot.
    [[nodiscard]] bool canHellishRebuke(const BattleMap& bm, int reactor_idx, int attacker_idx) const;
    bool applyHellishRebuke(BattleMap& bm, int reactor_idx, int attacker_idx);
    // Absorb Elements (SP2, D5): reaction to an attack hit that deals Acid/Cold/Fire/Lightning/Thunder
    // damage. Offered in the defender OnHit window to a creature that knows it with a free cast or a
    // slot. Resistance to that type (the triggering hit included) until the start of the caster's
    // next turn, and its first melee hit on that turn adds 1d6 of the type per slot level.
    [[nodiscard]] bool canAbsorbElements(const BattleMap& bm, int reactor_idx, const AttackResult& r) const;
    bool applyAbsorbElements(BattleMap& bm, int reactor_idx, AttackResult& r);
    // ── More species (MORE_SPECIES_PLAN.md MS3) ──────────────────────────────────────────────
    // Bugbear Surprise Attack (D13): when a hit with an attack roll lands on a creature that
    // hasn't taken a turn this combat, 2d6 extra damage of the attack's type, once per combat.
    // Returns the damage after `mult` (the target's multiplier for that type), or -1 when it
    // doesn't apply. The caller adds it, folds it into HP and sets surprise_attack_used.
    int surpriseAttackDamage(BattleMap& bm, int attacker_idx, int target_idx, float mult, bool crit = false);
    // Reborn Knowledge from a Past Life (D10): PB uses per Long Rest, each +1d6 to an ability
    // check that failed. Engine-rolled checks (shove, grapple, grapple escape, Net, doors,
    // chests) go through beginCheck / checkD20 / checkContestD20 / checkBonus / endCheck, which
    // record the d20s. After a failure canPastLife(idx) holds; armPastLife spends a use and rolls
    // the d6, and the caller runs the same check again: it replays the recorded d20s (the
    // defender's too) and adds the d6, so it is the same check re-evaluated. A check that was
    // already re-evaluated is not offered again. spendPastLife is the tracker button for a check
    // the DM rolls at the table: it only spends a use.
    void beginCheck(int idx) noexcept;
    int  checkD20(int rolled) noexcept;
    int  checkContestD20(int defender_idx, int rolled) noexcept;
    int  checkBonus(BattleMap& bm, int idx) noexcept;
    void endCheck(bool success) noexcept;
    [[nodiscard]] bool canPastLife(const BattleMap& bm, int idx) const noexcept;
    int  armPastLife(BattleMap& bm, int idx);
    bool spendPastLife(BattleMap& bm, int idx);
    // ── Lupin (MORE_SPECIES_PLAN.md MS4) ─────────────────────────────────────────────────────
    // Howl (D8): a Bonus Action, PB uses per Long Rest. Every hostile within 15 ft that can hear
    // the Lupin makes a WIS save against DC 8 + CON mod + PB; on a failure it is Howled
    // (conditions.howled_by = the Lupin): Disadvantage on attack rolls and saving throws until the
    // start of the Lupin's next turn. Not a Frightened save. useHowl returns how many were Howled,
    // or -1 when it is unavailable. The caller pays the Bonus Action.
    [[nodiscard]] bool canHowl(const BattleMap& bm, int idx) const noexcept;
    [[nodiscard]] int  howlDc(const BattleMap& bm, int idx) const noexcept;
    int useHowl(BattleMap& bm, int idx);
    // Feral Pounce (D9): an Unarmed-Strike hit in the Attack action on the Lupin's own turn sets
    // feral_pounce_available; this then Shoves the target (push 5 ft or Prone) through the normal
    // executeShove contest, once per turn. Invalid result when the flag wasn't set.
    ShoveResult applyFeralPounce(BattleMap& bm, int attacker_idx, int target_idx, bool knock_prone);
    // ── Aasimar (MORE_SPECIES_PLAN.md MS5) ───────────────────────────────────────────────────
    // Healing Hands (D5): a Magic action, once per Long Rest — one creature within 5 ft regains
    // PB d4 HP (none while it can't regain HP). Returns the HP regained, -1 when unavailable. The
    // caller pays the Action. spendHealingHands is the tracker button: it spends the use for a
    // heal the table rolled (the DM types the amount in the HP box).
    [[nodiscard]] bool canHealingHands(const BattleMap& bm, int idx) const noexcept;
    int  useHealingHands(BattleMap& bm, int healer_idx, int target_idx);
    bool spendHealingHands(BattleMap& bm, int idx);
    // Celestial Revelation (D6, level 3): a Bonus Action, once per Long Rest, for 10 rounds, in
    // one of three forms (kCelestialForm*). Heavenly Wings gives fly Speed = Speed; Inner Radiance
    // deals PB Radiant to each non-ally within 10 ft at the end of each of the Aasimar's turns;
    // Necrotic Shroud makes each non-ally within 10 ft save (CHA, DC 8 + CHA mod + PB) or be
    // Frightened until the end of the Aasimar's next turn. Every form adds PB damage (Necrotic for
    // the Shroud, else Radiant) to the first damaging attack or spell on each of its turns. It ends
    // when dismissed (free) or when the rounds run out, never on Incapacitated. The caller pays the
    // Bonus Action for a start.
    [[nodiscard]] bool canCelestialRevelation(const BattleMap& bm, int idx) const noexcept;
    [[nodiscard]] int  celestialRevelationDc(const BattleMap& bm, int idx) const noexcept;
    bool startCelestialRevelation(BattleMap& bm, int idx, int form);
    void endCelestialRevelation(BattleMap& bm, int idx, std::string_view why);
    // The once-per-turn extra damage: PB of the form's type with `target`'s multiplier, or -1
    // when it doesn't apply (not transformed, not the Aasimar's turn, already used). Marks it used.
    int  celestialRevelationDamage(BattleMap& bm, int attacker_idx, int target_idx, MagicDamage_t& type);
    // Inner Radiance's end-of-turn burst (endTurn). Returns the number of creatures damaged.
    int  innerRadianceTick(BattleMap& bm, int idx);
    void failedChestCheckTrap(BattleMap& bm, int agent_idx, int chest_id, ChestCheckResult& r);

    // Heroic Inspiration (D11): after a missed attack with the ★ held, the GUI offers a reroll
    // (heroic_reroll_available). Spending it clears the ★ and re-resolves the same attack; the
    // new roll stands. Returns the new AttackResult (default when the offer was not open).
    AttackResult applyHeroicReroll(BattleMap& bm, int attacker_idx, int target_idx, int weapon_idx);
    // The failed-save half: the saver itself, ★ held (OnSaveFail window, "HeroicInspiration").
    [[nodiscard]] bool canHeroicSaveReroll(const BattleMap& bm, int reactor, int save_target) const;
    bool applyHeroicRerollToSave(BattleMap& bm, int reactor, SpellSave& ss);

    // Merge with Shadows (Boon of the Night Spirit): a Bonus Action grants the Invisible condition
    // while the boon-holder stands in Dim Light or Darkness (ends when it next acts). Returns true if
    // applied, false if the agent lacks the boon or isn't standing in dim/dark.
    bool applyMergeWithShadows(BattleMap& bm, int idx) noexcept;

    // Grappler feat — Punch-and-Grab (on-hit): after an Unarmed-Strike hit as part of the Attack action,
    // the attacker may ALSO attempt a Grapple this attack (normally you pick damage OR grapple), once per
    // turn. Routes the grapple through the shared resolveGrapple core (contested check, computed escape
    // DC) — never a parallel path. Requires grappler_punch_grab_available; clears it and sets
    // grappler_punch_grab_used. Returns the GrappleResult (invalid if the flag wasn't set).
    [[nodiscard]] GrappleResult applyPunchAndGrab(BattleMap& bm, int attacker_idx, int target_idx) noexcept;

    // Weapon Mastery — Topple: a qualifying hit (topple_available) forces the target to make a
    // CON save (DC 8 + attacker's attack ability mod + prof bonus) or be knocked Prone. Clears
    // the flag. weapon_idx identifies the striking weapon (for the save DC's ability).
    ToppleResult applyTopple(BattleMap& bm, int attacker_idx, int target_idx, int weapon_idx) noexcept;

    // Apply Sentinel Guardian: the Sentinel makes a melee attack against the attacking creature and
    // spends its reaction. Re-validates the reaction is free. Returns the counter-attack's result.
    [[nodiscard]] AttackResult applySentinelGuard(BattleMap& bm, int sentinel_idx,
                                                  int attacker_idx, int weapon_idx) noexcept;

    // Apply Interception: roll 1d10 + PB, heal the target back by min(reduction, damage_taken), spend the
    // interceptor's reaction. Re-validates the reaction is free + feat. Returns the damage prevented (or -1).
    int applyInterception(BattleMap& bm, int interceptor_idx, int target_idx, int damage_taken) noexcept;

    // Luck Points the agent can spend right now: the Lucky feat's plus its items' (the Luck Blade).
    [[nodiscard]] int luckAvailable(const BattleMap& bm, int idx) const noexcept;

    // Telekinetic (general feat) — Telekinetic Shove: a Bonus Action that shoves one creature within
    // 30 ft. The target makes a STR save (DC = 8 + caster PB + best of INT/WIS/CHA mod); on a failure
    // it is pushed 5 ft away from the caster (reuses forceMoveAgent, the Thunderwave knockback path).
    // Returns a ShoveResult: attacker_roll = save DC, defender_roll = target's save total,
    // success = the shove landed (save failed and the target moved).
    [[nodiscard]] ShoveResult applyTelekineticShove(BattleMap& bm, int caster_idx, int target_idx) noexcept;

    // Peerless Aim eligibility (path-agnostic): the attacker holds Boon of Combat Prowess, is alive, and
    // has not yet used the once-per-turn miss→hit this turn. Caller confirms the attack actually missed.
    [[nodiscard]] bool canPeerlessAim(const BattleMap& bm, int attacker_idx) const;

    // Boon of Combat Prowess (Peerless Aim) — post-hoc GUI entry point. After a miss the engine flags
    // peerless_aim_available; the GUI prompts and calls this to turn the miss into a hit: sets
    // peerless_aim_used, rolls + applies weapon damage, and updates result (mirrors applyGuidedStrike).
    void applyPeerlessAim(BattleMap& bm, const Attack& action, AttackResult& result) noexcept;

    // Boon of Fate (epic boon — Improve Fate): once per short-or-long rest (also refreshed at
    // initiative), roll 2d4 and apply it as a bonus (boost=true) or penalty (boost=false) to the
    // next D20 Test (attack roll or saving throw), via the pending_roll_bonus_ path — the same
    // primitive Bend Luck / Bardic Inspiration / Cutting Words use. Returns the 2d4 value rolled,
    // or 0 on failure (no Boon of Fate feat, or the use is already spent this rest).
    int applyBoonOfFate(BattleMap& bm, int idx, bool boost) noexcept;

    // Dhampir Vampiric Bite — Strengthen: return and clear `idx`'s held bonus (0 if none). Called
    // by each roll it may land on: the next attack roll (rollInFlightAttack) or ability check
    // (lock picking, door/chest forcing, chest traps, grapple escape).
    int consumeStrengthenBonus(BattleMap& bm, int idx) noexcept;

private:
    // availableCastableSpells / reactionCastableSpells: own_turn applies the one-slot-per-turn rule.
    [[nodiscard]] std::vector<int> castableSpellIndices(const BattleMap& bm, int agent_idx,
                                                        bool own_turn) const;

    // Cross-cutting scratch state (RNG, logger, GUI hooks, one-shot pending-roll modifiers,
    // NPC-turn visual event stream) — see combat_context.hpp (COMBAT_REFACTOR_PLAN.md R3).
    CombatContext ctx_;

    // One agent's Initiative d20: at Advantage for Feral Instinct (Barbarian L7+), Assassinate
    // (Assassin L3+) or an armed Tides of Chaos, which this consumes.
    int rollInitiativeD20(const BattleMap& bm, int agent_idx, const Agent::Stats& s);

    // Per-turn walk/fly/swim/burrow budgets and the slipping-terrain counter — the maps that
    // used to be walkRemaining_/flyRemaining_/swimRemaining_/burrowRemaining_/slipDistanceMoved_
    // here. See movement_controller.hpp (COMBAT_REFACTOR_PLAN.md R4b), including why the movement
    // FLOW (moveAgent/jumpAgent/teleportAgent/checkSlippingTerrain/standup) stayed on the engine:
    // it is entangled with the parked decision. in_flight_move_ now lives in rx_ (ReactionArbiter,
    // R4g); the flow still stays here (see reaction_arbiter.hpp).
    MovementController mv_;

    // The active spell-applied conditions (Hold Person, Stun, …), the id counter, and the
    // pre-Petrified / pre-Gaseous-Form stat snapshots — what used to be
    // activeAgentConditions_/nextConditionId_/petrifySnapshots_/gaseousSnapshots_ here, along with
    // the two snapshot structs. See condition_tracker.hpp (COMBAT_REFACTOR_PLAN.md R4c), which
    // also explains the split: the container lives there, the effect logic that drives it
    // (addAgentCondition's per-condition application, onConditionEnded, the tick drivers) stays
    // on the engine in combat_conditions.cpp.
    ConditionTracker conditions_;

    // The ticking spell effects, the Evoker safe targets and the persistent-zone once-per-turn
    // ledger — what used to be activeEffects_/safeTargets_/zoneAppliedTurn_ here. See
    // spell_effect_store.hpp (COMBAT_REFACTOR_PLAN.md R4e): the container lives there, the
    // effect logic (tickEffects, applyZoneIfNewThisTurn, zoneSparesTarget) stays on the engine.
    SpellEffectStore effects_;

    // Vision, perception and hiding, plus the (source_idx, target_idx) -> VisibilityLevel cache
    // that used to be visibilityMap_ here — see visibility_service.hpp (COMBAT_REFACTOR_PLAN.md
    // R4, first sub-engine cut). The public computeVisibility/getVisibility/canPerceiveTarget/
    // sealedApart/areAllies/checkHide/checkHiddenAgentDetection methods above are now
    // one-line forwarders to this, defined in combat_visibility.cpp.
    // Declared after ctx_ so the CombatContext& it binds is already initialized.
    VisibilityService vis_{ctx_};

    // Overchannel, Portent Dice, Sentinel-guard re-entrancy, Bardic Inspiration's pending roll/damage
    // bonus, pending one-shot advantage, the logger, the NPC-turn render hook, and the NPC visual
    // event stream all moved to ctx_ (CombatContext, combat_context.hpp) in R3. These forwarders
    // keep every existing call site (`consumePendingRollBonus()`, `logger_`-via-`log_`, …) unchanged.
    int consumePendingRollBonus() noexcept { return ctx_.consumePendingRollBonus(); }
    int consumePendingDamageBonus() noexcept { return ctx_.consumePendingDamageBonus(); }
    int consumePendingAdvantage() noexcept { return ctx_.consumePendingAdvantage(); }
    int consumePendingAdvantageFor(int idx) noexcept { return ctx_.consumePendingAdvantageFor(idx); }

    CombatDecider* decider_{nullptr};  // nullptr = built-in defaults (RL/headless)
    // Portent armed by automation (NPC_LEARNING_PLAN 5c.4): the Diviner `owner` replaces `target`'s
    // next d20 Test (its save against the Diviner's spell) with `value`. Consumed by d20TestFor;
    // refunded when the cast ends without that save being rolled. Never set across a turn boundary.
    int portent_armed_target_{-1};
    int portent_armed_value_{0};
    int portent_armed_owner_{-1};
    std::unordered_map<int, int> portent_turn_used_;   // Diviner -> ctx_.turnCounter_ of its last Portent
    // Beguiling Twist offers for human-controlled reactors, (reactor, saver), drained by the GUI.
    std::vector<std::pair<int,int>> beguiling_twist_offers_;

    // Notify the GUI (if a hook is installed) that an automated NPC's action from attacker→target
    // resolved, so it can animate. No-op when no hook is installed (headless / tests).
    // ── NPC visual event stream (NPC turn playback) ──────────────────────────
    void recordNpcMove(int agent_idx, const std::vector<Cell>& path) {
        if (!(ctx_.npc_recording_ || ctx_.record_moves_) || path.size() < 2) return;
        NpcVisualEvent e;
        e.kind = NpcVisualEvent::Move; e.agent_idx = agent_idx; e.path = path;
        ctx_.npc_visual_events_.push_back(std::move(e));
    }
    void recordNpcAnnounce(int agent_idx, int target_idx, std::string text) {
        if (!ctx_.npc_recording_) return;
        NpcVisualEvent e;
        e.kind = NpcVisualEvent::Announce; e.agent_idx = agent_idx;
        e.target_idx = target_idx; e.text = std::move(text);
        ctx_.npc_visual_events_.push_back(std::move(e));
    }
    // sync_hp=false records a flash-only outcome (hp_after stays -1): used where the roll is known
    // but its damage applies later in the pipeline (spell saves / spell attack rolls) — the GUI's
    // HP-bar override simply holds until playback ends and the live value shows.
    // Defined in combat_core.cpp (needs the full BattleMap definition to read hp/conditions).
    void recordNpcOutcome(const BattleMap& bm, int target_idx, std::string text, bool good,
                          bool sync_hp = true);

    void renderAttack(int attacker_idx, int target_idx) const {
        if (ctx_.render_attack_hook_) ctx_.render_attack_hook_(attacker_idx, target_idx);
    }

    // ── Reaction system internals (combat_movement.cpp) ──────────────────────
    // The parked decision, the in-flight move / attack / turn-start flows and the cast stack —
    // what used to be pending_decision_/in_flight_move_/in_flight_attack_/in_flight_turn_/
    // cast_stack_ here. See reaction_arbiter.hpp (COMBAT_REFACTOR_PLAN.md R4g): the state lives
    // there, the park/resume flow that drives it stays on the engine.
    ReactionArbiter rx_;
    // Detect which creatures the mover leaves the reach of along origin→dest (per-creature,
    // per-step via the straight-line path). Returns events ordered by path step.
    [[nodiscard]] std::vector<ProvokeEvent> detectProvokes(const BattleMap& bm, int mover_idx,
                                                           Cell origin, Cell dest,
                                                           MovementType type) const;
    // Build the checkpoint ctx for one reactor: enumerate its legal melee weapons, then (War Caster
    // only, Reactive Spell) its single-target, one-Action spells it can pay for, then Skip.
    [[nodiscard]] ReactionCtx buildReactionCheckpoint(const BattleMap& bm, ReactionWindow window,
                                                      int reactor_idx, int source_idx,
                                                      Cell source_cell) const;
    // Validate + execute a chosen reaction; consume the reactor's reaction; note stop-on-down.
    void applyReactionResponse(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp);
    // Drive the in-flight move: resolve provokes (inline for auto, suspend for GUI), then commit.
    FlowStatus advanceMove(BattleMap& bm);

    // ── Cast interrupt internals (combat_spells.cpp) — counter-counterspell decision stack
    //    A Counterspell is a genuine nested cast pushed on top of the cast
    //    it targets; the stack lets a deeper Counterspell negate it before it fires. back() = the cast
    //    currently resolving; empty = idle. The bottom (original) cast's outcome is snapshotted into
    //    last_cast_result_/last_cast_countered_ when the stack empties (the GUI accessors read those).
    //    The stack itself lives in rx_ (ReactionArbiter, R4g); castActive/topCast forward to it. ──
    SpellResult last_cast_result_{};
    bool        last_cast_countered_{false};
    [[nodiscard]] bool          castActive() const noexcept { return rx_.castActive(); }
    [[nodiscard]] InFlightCast& topCast()           noexcept { return rx_.topCast(); }   // precond: castActive()
    [[nodiscard]] const InFlightCast& topCast() const noexcept { return rx_.topCast(); }
    // OnDeclareCast reactors for a cast: Counterspell casters that can see the caster, plus (for
    // Magic Missile) targets that can cast Shield. advanceCast builds each reactor's options.
    [[nodiscard]] std::vector<int> declareCastReactors(const BattleMap& bm, const SpellAction& action) const;
    // True if `idx` can cast Shield as a reaction now (knows Shield, has an L1+ slot, reaction free).
    [[nodiscard]] bool canCastShield(const BattleMap& bm, int idx) const;
    // True if `idx` can cast Counterspell at `caster_idx` now (knows it, L3+ slot, reaction free, and
    // can see the caster within 60 ft; not the caster itself).
    [[nodiscard]] bool canCastCounterspell(const BattleMap& bm, int idx, int caster_idx) const;
    // True if `idx` (an Arcane Trickster Rogue L17+) can use Spell Thief on `caster_idx`'s spell now:
    // reaction free, not incapacitated, sees the caster within 60 ft, not the caster / an ally. On a
    // failed INT save (applied in applyCastReaction) the cast is countered AND the spell is added to
    // the caster's stolen_spell_names (it can't recast it until a long rest).
    [[nodiscard]] bool canSpellThief(const BattleMap& bm, int idx, int caster_idx) const;
    // Apply one chosen OnDeclareCast reaction (dispatches on ReactionOption.feature, e.g. "Shield").
    void applyCastReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp);
    // Drive the cast stack: step the top cast through its windows; on a Counterspell choice push a
    // nested cast; finalize+pop completed casts; suspend (AwaitingDecision) for the GUI.
    FlowStatus advanceCast(BattleMap& bm);
    // One step of cast_stack_.back() through its OnDeclareCast/OnHit/OnSaveFail windows. Internal
    // result (not the bound FlowStatus): Pushed = a Counterspell went on top (loop to it), Awaiting =
    // suspended for the GUI, Completed = all windows done (caller finalizes+pops).
    enum class CastStep { Completed, Awaiting, Pushed };
    CastStep stepTopCast(BattleMap& bm);
    // Resolve cast_stack_.back() (executeSpell, or a Counterspell's deferred CON save) and pop it;
    // snapshot the bottom cast's result/countered when the stack empties.
    void finalizeAndPop(BattleMap& bm);
    // Counterspell-as-nested-cast:
    //  spendCounterspellCost spends the reactor's payment (NPC innate use, else L3+ slot) + reaction.
    void spendCounterspellCost(BattleMap& bm, int reactor) noexcept;
    //  castCounterspell spends the reactor's L3+ slot + reaction (declaration only — no save yet).
    void castCounterspell(BattleMap& bm, int reactor, int target_caster) noexcept;
    //  pushCounterspell pushes a Counterspell cast targeting target_caster onto cast_stack_.
    void pushCounterspell(BattleMap& bm, int reactor, int target_caster);
    //  resolveCounterspellEffect rolls the deferred CON save (at pop time) and, on a fail, marks the
    //  parent cast (directly below on the stack) countered.
    void resolveCounterspellEffect(BattleMap& bm, InFlightCast& c);
    // Index of a named spell in an agent's spell list (or -1). Used to synthesize a Counterspell cast.
    [[nodiscard]] int agentSpellIndex(const BattleMap& bm, int idx, const std::string& name) const;
    // True if the chosen reaction option is a Counterspell Feature (→ push a nested cast).
    [[nodiscard]] bool isCounterspellChoice(const ReactionCtx& ctx, const ReactionResponse& resp) const;

    // ── NPC automation internals (combat_turn.cpp, NPC_AUTOMATION_PLAN.md Step 3) ─────────────
    // All NPC-automation state — the in-flight turn (npc_.turn(), resume point of an automated turn parked
    // at a reaction window), the npc_automation_config.json cache, the Level 5/6 clamp warning guard, the
    // archetype models, the latest fresh-turn decision, the installed policy, the forced macro-action
    // executeMacroAction is running, and the policy's held exception. See npc_state.hpp (R4f).
    // (npcControlPriority / npcHealThreshold / npcClassificationIgnore accessors are public above.)
    NpcState npc_;
    // Ask the policy: fill d.strategy = Policy, d.macro and the rung when it ranks a legal candidate.
    bool npcPolicyPick(const BattleMap& bm, int agent_idx, NpcDecision& d) const;
    // The forced macro-action's cast as a plan from the current cell (spell_idx -1 when it can't be cast
    // from here; approach_target set when the spell is still castable and the target is worth closing on).
    [[nodiscard]] NpcAoePlan  npcForcedAoePlan(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const;
    [[nodiscard]] NpcCastPlan npcForcedCastPlan(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const;
    // Move-only macro turns: Dash toward a target, Disengage / Flee away from the enemies, Dodge in place.
    // Resumable via npc_.turn().flee_move_launched (a parked move ends the turn on resume).
    FlowStatus runMoveMacroTurn(BattleMap& bm, int agent_idx, const NpcMacroAction& a);
    // The Level 1-4 resolver (difficulty `eff`), split out so the Level 5/6 chain can call it as rung 4.
    [[nodiscard]] NpcAutomationStrategy resolveHeuristicStrategy(const BattleMap& bm, int agent_idx,
                                                                 int eff) const noexcept;
    // Everything runNpcTurn does AFTER the strategy is known (resume routing, NoOp, Bucket-D recharge,
    // policy dispatch). Split out so runNpcTurn can stamp the resolved strategy onto npc_.turn() when the
    // dispatched turn parks — the resume then reuses it instead of re-resolving (see resolveStrategy).
    FlowStatus dispatchNpcTurn(BattleMap& bm, int agent_idx, NpcAutomationStrategy strategy);
    // Where dispatchNpcTurn sends a FRESH turn of `strategy` (W3b2: the forecast routes the same way),
    // and for a weapon turn the policy runWeaponTurn gets.
    enum class NpcTurnRoute { NoOp, Aoe, Caster, Weapon };
    [[nodiscard]] NpcTurnRoute npcFreshTurnRoute(const BattleMap& bm, int agent_idx, NpcAutomationStrategy strategy,
                                                 NpcStrategyPolicy& policy) const noexcept;
    // True when the agent owns any stealth tool PreferHide's conceal routes A-C can use: a castable
    // self-invisibility spell (bonus OR action) or Cunning Action. Gates the L4 Ranged→PreferHide upgrade.
    // Deliberately ignores Route B's cover-cell reachability — that needs the live walk budget, which is
    // unseeded at resolve time; the conceal tail itself copes with "no cover reachable" (ends exposed).
    [[nodiscard]] bool npcHasStealthTools(const BattleMap& bm, int agent_idx) const noexcept;
    // Single shared NPC turn executor (Steps 3-5). It engages an enemy and makes a full Attack action,
    // with target selection, weapon choice, and positioning all driven by `policy` — so Simple (Step 3),
    // PreferTargetCaster (Step 4), and PreferRange (Step 5) are the SAME code with different policies.
    // Resumable: returns AwaitingDecision when a move/attack it attempts parks at a human reaction window;
    // the GUI resolves it and re-calls run_npc_turn to continue (npc_.turn() holds the resume point).
    FlowStatus runWeaponTurn(BattleMap& bm, int agent_idx, const NpcStrategyPolicy& policy);
    // Command (Flee) turn: a creature commanded to flee spends its whole turn moving away from the fear
    // source (the caster) by the fastest available route and takes no action (Command RAW). Picks the
    // reachable cell that MAXIMISES footprint distance from the fear source; if boxed in and no cell is
    // farther, it holds. Movement runs through the parkable beginMove (an OA on the way out surfaces
    // normally); resumable via npc_.turn().flee_move_launched. Returns -1 fear source ⇒ caller falls through.
    FlowStatus runFleeTurn(BattleMap& bm, int agent_idx, int fear_idx);
    // Beast Master: an uncommanded Primal Companion's turn (companionRestricted) — it takes the Dodge
    // action, then moves into reach of the nearest enemy so a Beast's Strike next turn can land.
    // Resumable via npc_.turn().companion_dodge_done (a park on the move just ends the turn).
    FlowStatus runCompanionDodgeTurn(BattleMap& bm, int agent_idx);

    // ── Buffs (NPC_LEARNING_PLAN.md Step 5b, combat_npc_buffs.cpp) ───────────
    // The turn-start buff phase (S2-S5, A3-A5): on a fresh automated turn, after the movement is seeded
    // and before the macro runs, fire at most one bonus-action buff (rage/form, then weapon buff, then
    // target mark) plus any free one (Tides of Chaos), when combat is imminent. A buff spell's cast can
    // park at a reaction window; runNpcTurn then resumes into the dispatch. Records into lastDecision().
    FlowStatus runNpcBuffPhase(BattleMap& bm, int agent_idx);
    // The free buffs taken WITH the Attack action (A3): Sacred Weapon and Vow of Enmity, fired by the
    // weapon executor just before a swing at target_idx. No-op when neither applies or both are active.
    void npcAttackActionBuffs(BattleMap& bm, int agent_idx, int target_idx, int weapon_idx);
    // ── Class riders (NPC_LEARNING_PLAN.md Step 5c, combat_npc_riders.cpp) ──
    // Before each Attack-action swing: Reckless Attack (C3).
    void npcBeforeSwing(BattleMap& bm, int idx, int weapon_idx);
    // After each swing resolves: Brutal Strike, a maneuver, Psionic Strike, Divine Smite (+ Inspiring
    // Smite). Spends only what the swing offered, then clears the offers it passed over.
    void npcAfterSwing(BattleMap& bm, int idx);
    // W3a (T4): the rider rules as pure deciders, applied by npcBeforeSwing / npcAfterSwing in this order.
    [[nodiscard]] NpcRecklessChoice npcDecideReckless(const BattleMap& bm, int idx, int weapon_idx) const;
    [[nodiscard]] NpcSwingSnapshot  npcSwingSnapshot(const BattleMap& bm, int idx, int t) const;
    [[nodiscard]] static bool npcDecidePrecision(const NpcSwingSnapshot& sn, const AttackResult& r) noexcept;
    // The on-hit maneuvers that would do something to `t` (0 Trip … 5 Disarming), picked uniformly;
    // empty when no maneuver is taken.
    [[nodiscard]] std::vector<int> npcManeuverOptions(const BattleMap& bm, int idx, int t,
                                                      const NpcSwingSnapshot& sn) const;
    [[nodiscard]] static bool npcDecideBardicOnMiss(const Agent::Stats& s, const AttackResult& r) noexcept;
    [[nodiscard]] NpcBrutalStrikeChoice npcDecideBrutalStrike(const BattleMap& bm, int idx, int t) const;
    [[nodiscard]] NpcSneakChoice npcDecideSneakAttack(const BattleMap& bm, int idx, int t,
                                                      const AttackResult& r) const;
    [[nodiscard]] bool npcDecidePsionicStrike(const BattleMap& bm, int idx, int t) const;
    [[nodiscard]] bool npcDecideStunningStrike(const BattleMap& bm, int idx, int t) const;
    [[nodiscard]] bool npcDecideHandOfHarm(const BattleMap& bm, int idx, int t) const;
    // The slot Divine Smite spends (lowest; highest on a crit), 0 for none.
    [[nodiscard]] int  npcDecideDivineSmiteSlot(const BattleMap& bm, int idx, int t, const AttackResult& r) const;
    // Inspiring Smite's ally (Glory: the most-wounded within 30 ft), -1 for none.
    [[nodiscard]] int  npcInspiringSmiteTarget(const BattleMap& bm, int idx) const;
    // The pact slot Eldritch Smite spends, 0 for none.
    [[nodiscard]] int  npcDecideEldritchSmiteSlot(const BattleMap& bm, int idx, int t, const AttackResult& r) const;
    [[nodiscard]] NpcLifedrinkerChoice npcDecideLifedrinker(const BattleMap& bm, int idx, int t,
                                                            const AttackResult& r) const;
    [[nodiscard]] bool npcDecideHurlThroughHell(const BattleMap& bm, int idx, int t, const AttackResult& r) const;
    // W3b3b (U6, U7): the Monk's Bonus Action (`target_idx`: the executor's target; `attacked`: the
    // Attack action swung), and the spare Bonus Action's first four options from option `from` on
    // (0: Healing Light, 1: Clairvoyant Combatant, 2: War Priest, 3: the second Psychic Blade).
    // `last_target`: the creature this one last attacked (-1: none), Clairvoyant Combatant's first pick.
    [[nodiscard]] NpcMonkBonusChoice npcDecideMonkBonusAction(const BattleMap& bm, int idx, int target_idx,
                                                              bool attacked) const;
    [[nodiscard]] NpcSpareBonusChoice npcDecideSpareBonusAction(const BattleMap& bm, int idx, int last_target,
                                                                int from = 0) const;
    // W3a (T3): the weapon turn's decisions, as pure builders runWeaponTurn reads (combat_turn.cpp).
    // Geometry (cells; budget < 0 = the live remaining budget, else a hypothetical one).
    [[nodiscard]] int  npcMoveBudget(const BattleMap& bm, int idx, MovementType mt) const;
    [[nodiscard]] int  npcMoveSpeed(const BattleMap& bm, int idx, MovementType mt) const;
    [[nodiscard]] bool npcCanAttackFrom(const BattleMap& bm, int idx, Cell from, int t, int w) const;
    [[nodiscard]] bool npcInReachOf(const BattleMap& bm, int idx, int t, int w) const;
    [[nodiscard]] bool npcFindStrikeCell(const BattleMap& bm, int idx, int t, int w, MovementType mt,
                                         bool kite, Cell& out, int budget = -1) const;
    [[nodiscard]] bool npcFindApproachCell(const BattleMap& bm, int idx, int t, MovementType mt,
                                           Cell& out, int budget = -1) const;
    [[nodiscard]] int  npcNearestReachableTarget(const BattleMap& bm, int idx, int w, MovementType mt,
                                                 bool kite, int budget) const;
    // The target rule: the forced target while attackable, else the policy's priority.
    [[nodiscard]] int  npcWeaponTurnTarget(const BattleMap& bm, int idx, const NpcStrategyPolicy& policy) const;
    // Pop the next deliverable (slot, count) off `segs`; false when none is left.
    [[nodiscard]] static bool npcNextSegment(const std::vector<Weapon>& weapons,
                                             std::vector<std::pair<int,int>>& segs, int& slot, int& count);
    [[nodiscard]] WeaponTurnPick npcPickWeaponTurn(const BattleMap& bm, int idx,
                                                   const NpcStrategyPolicy& policy) const;
    [[nodiscard]] WeaponApproachPlan npcPlanWeaponApproach(const BattleMap& bm, int idx,
                                                           const NpcStrategyPolicy& policy, bool kite,
                                                           MovementType mt, int target, int weapon) const;
    [[nodiscard]] WeaponNoReachPlan npcPlanNoReach(const BattleMap& bm, int idx, MovementType mt, int target,
                                                   bool burst_cast, int dashed_budget) const;
    // Between swings: the grapple bite's victim, else re-acquire a dropped target (target in/out).
    [[nodiscard]] WeaponSegmentStep npcSegmentTarget(const BattleMap& bm, int idx, const NpcStrategyPolicy& policy,
                                                     int weapon, int& target) const;
    // The Attack action has run out: a Fighter's once-a-combat Action Surge (C5). True if surged.
    bool npcTryActionSurge(BattleMap& bm, int idx);
    // Monk (5c.2): Elemental Burst as the turn's Action when two or more enemies fit (true if cast);
    // Shadow Step beside target_idx for the Advantage (true if it teleported); the Bonus Action after
    // the Attack action (Flurry of Blows / Hand of Healing / Martial Arts). `attacked`: the Attack
    // action swung, which Martial Arts needs.
    bool npcTryElementalBurst(BattleMap& bm, int idx);
    bool npcTryShadowStep(BattleMap& bm, int idx, int target_idx, int weapon_idx);
    void npcMonkBonusAction(BattleMap& bm, int idx, int target_idx, bool attacked);
    // 5c.3: the turn's start and end. npcTurnStartFeatures runs on a fresh automated turn before the
    // decision: Steps of the Fey away from an adjacent enemy, Moon Wild Shape, Invoke Duplicity and
    // Mantle of Inspiration (Bonus Actions), then Preserve Life or Bastion of Law, which take the turn's
    // Action: it returns the feature's name when one did, and the turn ends there ("" otherwise).
    // npcSpareBonusAction runs when the turn completes with its Bonus Action unspent: Healing Light, War
    // Priest, the Soulknife's bonus blade, Bardic Inspiration, Mantle of Majesty's Command, moving the
    // Invoke Duplicity illusion, in that order.
    std::string npcTurnStartFeatures(BattleMap& bm, int idx);
    void npcSpareBonusAction(BattleMap& bm, int idx);
    // 5c.3: Moon Wild Shape (Bonus Action): the best Circle Form allowed, from beast_forms.json. True
    // if it shaped. npcTryWarMagic: an Eldritch Knight's War Magic on the Attack action's first swing,
    // a damage cantrip at target_idx in place of the attack. True if it cast.
    bool npcTryWildShape(BattleMap& bm, int idx);
    bool npcTryWarMagic(BattleMap& bm, int idx, int target_idx);
    // npcTurnStartFeatures' steps, each true if it fired (rules in combat_npc_riders.cpp).
    bool npcTryStepsOfTheFey(BattleMap& bm, int idx);
    bool npcTryInvokeDuplicity(BattleMap& bm, int idx);
    bool npcTryMantleOfInspiration(BattleMap& bm, int idx);
    bool npcTryPreserveLife(BattleMap& bm, int idx);
    bool npcTryBastionOfLaw(BattleMap& bm, int idx);
    // An automated holder's Bardic Inspiration die on a missed attack roll the die could still turn
    // (5c.3): roll it; if the total reaches the AC the miss becomes a hit. True if the die was spent.
    bool npcSpendBardicDieOnMiss(BattleMap& bm, const Attack& action, AttackResult& r);
    [[nodiscard]] bool npcMonkCanStrike(const BattleMap& bm, int idx, int t) const;
    // Seed the actor's own movement budget for a fresh automated turn, unless runNpcTurn already did so
    // this turn ahead of the buff phase (A5). Every executor's fresh-turn seeding goes through this.
    void npcSeedTurnMovement(BattleMap& bm, int agent_idx);
    // availableCastableSpells minus the Bonus Action spells when the actor's bonus action is spent (the
    // buff phase may have taken it). Every NPC planner reads its castable list through this.
    [[nodiscard]] std::vector<int> npcCastableSpells(const BattleMap& bm, int agent_idx) const;
    // S3's "combat is imminent": an attackable enemy within the actor's remaining move + melee reach
    // (melee), or within range_ft and line of sight from where it stands (range_ft > 0).
    [[nodiscard]] bool npcMeleeImminent(const BattleMap& bm, int agent_idx, int extra_move_ft = 0) const;
    [[nodiscard]] bool npcRangedImminent(const BattleMap& bm, int agent_idx, int range_ft) const;
    // The same test from a FULL move (the stat speeds, not the remaining budget), for a decision taken
    // before the turn's movement is seeded: Level 4's Buff rule (S7).
    [[nodiscard]] bool npcFightImminentFullMove(const BattleMap& bm, int agent_idx) const;
    // The Buff macro-action (S6): the actor's Buff candidates, in list order (self-aura spells by spell
    // index, then the Action-cost features), each flagged legal by the resource / not-active /
    // concentration tests. Appended to availableMacroActions.
    void npcAppendBuffCandidates(const BattleMap& bm, int agent_idx, std::vector<NpcMacroAction>& out) const;
    [[nodiscard]] bool npcBuffCandidateLegal(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const;
    // Level 4's Buff rule (S7): with combat imminent from a full move, no enemy adjacent and a
    // non-heal turn, the best legal Buff candidate (highest spell level, then the features in order).
    [[nodiscard]] bool npcLevel4BuffPick(const BattleMap& bm, int agent_idx, NpcAutomationStrategy strategy,
                                         NpcMacroAction& out) const;
    // "Corona of Light" / the spell's name, for describeMacroAction.
    [[nodiscard]] std::string npcBuffCandidateName(const BattleMap& bm, int agent_idx, const NpcMacroAction& a) const;
    // Run a Buff macro-action: the buff with the Action, then close on the nearest enemy with the
    // remaining speed (a ranged actor already in range holds). A buff no longer legal falls back to a
    // weapon turn. Resumable: cast_launched (the cast parked) → move; flee_move_launched → done.
    FlowStatus runBuffMacroTurn(BattleMap& bm, int agent_idx, const NpcMacroAction& a);
    // Index of the creature a Command (Flee) condition on agent_idx points its victim away from (the
    // condition's caster), or -1 if agent_idx is not currently under Command (Flee).
    [[nodiscard]] int  npcCommandFleeSource(int agent_idx) const noexcept;
    // Best attackable enemy of agent_idx by the given priority (Nearest, ties→lowest HP; or LowestHp,
    // ties→nearest), or -1 if none. "Enemy" = any non-ally (areAllies==false) alive, in play, in initiative.
    // prefer_caster (Step 4): restrict the pool to enemy spellcasters if any are attackable, else fall back
    // to the full enemy pool (so PreferTargetCaster degrades to its base priority when no caster is present).
    [[nodiscard]] int  npcSelectTarget(const BattleMap& bm, int agent_idx, bool prefer_caster = false,
                                       NpcTargetPriority priority = NpcTargetPriority::Nearest) const noexcept;
    // True if the agent knows any COMBAT-RELEVANT spell (npcClassificationIgnore filters flavor/utility
    // spells, so a monster whose only spell is Speak with Animals is NOT a caster). Drives Step 4
    // PreferTargetCaster targeting AND the difficulty resolver's role classification — one definition.
    [[nodiscard]] bool npcIsCaster(const BattleMap& bm, int idx) const noexcept;
    // True if target_idx is a currently-valid attack target for agent_idx (alive, in play, in initiative,
    // not an ally). Used to re-acquire mid-multiattack when the current target drops.
    [[nodiscard]] bool npcAttackable(const BattleMap& bm, int agent_idx, int target_idx) const noexcept;
    // Weapon slot (0..2) with the highest average-damage MELEE weapon, or — if the agent has no usable
    // melee weapon — the highest average-damage weapon of any type (Simple / preferMelee).
    [[nodiscard]] int  npcSelectWeapon(const BattleMap& bm, int agent_idx) const noexcept;
    // Weapon slot (0..2) with the highest average-damage RANGED weapon, or — if the agent has no ranged
    // weapon — falls back to npcSelectWeapon so a melee-only creature still acts (PreferRange, Step 5).
    [[nodiscard]] int  npcSelectRangedWeapon(const BattleMap& bm, int agent_idx) const noexcept;
    // The primary movement type an NPC should use this turn (NPC_AUTOMATION_PLAN.md Step 14): Walk if it has
    // a walk speed, else Fly, else Swim — a purely-flying or aquatic monster otherwise can't move under
    // automation (its walk budget is 0). The positioning/approach steps read this so the driver moves by
    // whatever means the creature actually has; the teleport fallback fires only when none of them reach an
    // enemy. Degenerate all-zero speeds return Walk (the finders then simply find no reachable cell).
    [[nodiscard]] MovementType npcMovementType(const BattleMap& bm, int agent_idx) const noexcept;
    // Last-resort escape hatch (NPC_AUTOMATION_PLAN.md Step 14): when an NPC can bring no attack/spell to
    // bear and no ordinary movement (walk/fly/swim) closes on an enemy — walled off by terrain, too far, or
    // sealed in a Forcecage — teleport toward the nearest enemy if it has a castable teleportation spell.
    // Picks the in-range, legal, unoccupied destination that most reduces footprint distance to the nearest
    // enemy (never sideways); spends the spell's resource (mirrors executeSpell's NPC branch) and funnels
    // through teleportAgent, which rolls the Forcecage CHA save. Returns true if a teleport was attempted
    // (the turn is spent) — a failed Forcecage save still counts (RAW). false ⇒ no teleport available/useful.
    bool npcTeleportEscape(BattleMap& bm, int agent_idx) noexcept;

    // PreferAOE turn (Step 6). Picks the available area spell + aim cell that maximizes the net enemies
    // caught (npcPlanAoeCast), casts it once through the parkable beginCast (so a human reaction window
    // surfaces identically to a player cast), then ends the turn. With no worthwhile AoE it falls back to
    // the Simple weapon turn so an AoE caster with nothing to blast still acts. Resumable via npc_.turn().
    FlowStatus runAoeTurn(BattleMap& bm, int agent_idx);
    // Among the caster's currently-castable AoE blast spells (Sphere/Cone/Line/Square, Harm type), and over
    // candidate aim points (each attackable enemy's cell), choose the spell+aim with the most net enemies
    // (enemies caught minus friendly-fire allies caught, unless the spell spares allies). Catchment is
    // counted with resolveAoeTargets — the SAME resolver executeSpell uses — so geometry is single-sourced.
    // Placed areas (Sphere/Square) are range+LoS gated to the aim; self-origin Cone/Line need only LoS.
    [[nodiscard]] NpcAoePlan npcPlanAoeCast(const BattleMap& bm, int agent_idx) const noexcept;
    // True if the agent has ANY currently-castable AoE blast spell (Sphere/Cone/Line/Square, Harm type),
    // regardless of whether an enemy is in range right now. Distinguishes "no AoE to cast → melee" from
    // "has an AoE but must first move into range" so PreferAOE never falls back to melee while it holds one.
    [[nodiscard]] bool npcHasCastableAoeSpell(const BattleMap& bm, int agent_idx) const noexcept;
    // Bucket D: true if the agent has a currently-castable RECHARGE AoE feature (recharge_min > 0, a
    // remaining/un-expended use, and an AoE blast shape). runNpcTurn routes any strategy through runAoeTurn
    // when this holds so a monster spends its breath weapon as often as it recharges — see MULTIATTACK_RECIPES_PLAN.md.
    [[nodiscard]] bool npcHasAvailableRechargeAoe(const BattleMap& bm, int agent_idx) const noexcept;
    // The reachable cell that most reduces footprint distance to agent[approach_target] — a caster's
    // "close the gap so the spell can reach" move. Mirrors runWeaponTurn's approach finder. The approach
    // target is a parameter (not always the nearest enemy) so Heal/Support can close on an ALLY (Steps
    // 9-10) while AoE/Control close on an enemy (Steps 6/8). Single-sourced by runAoeTurn + runCasterTurn.
    [[nodiscard]] bool npcFindApproachCell(const BattleMap& bm, int agent_idx, int approach_target,
                                           Cell& out) const noexcept;

    // ── Caster turn (NPC_AUTOMATION_PLAN.md Steps 8-10 shared foundation) ─────
    // Structurally identical to runAoeTurn: plan a spell + target(s), approach if the plan is out of range,
    // cast ONCE through the parkable beginCast, guard the resume via cast_launched/cast_moving, and fall
    // back to a weapon turn when nothing is worth casting (spell_idx < 0 with no approach target). The
    // intent selects which planner runs; the executor itself is intent-agnostic. Resumable via npc_.turn().
    FlowStatus runCasterTurn(BattleMap& bm, int agent_idx, CasterIntent intent);
    // Dispatch to the intent's planner. The single seam runCasterTurn plans through.
    [[nodiscard]] NpcCastPlan npcPlanCasterCast(const BattleMap& bm, int agent_idx,
                                                CasterIntent intent) const noexcept;
    // Per-intent planners (each filled in by its own step; foundation ships them as no-cast stubs so a
    // Control/Heal/Support NPC simply takes a weapon turn until its planner lands).
    //   Control (Step 8): first castable control spell (DM control_priority order) on a valid enemy target.
    //   Heal    (Step 9): a Heal spell on the most-wounded ally (downed first) below heal_threshold_fraction.
    //   Support (Step 10): a Help buff on allies that don't already carry it.
    [[nodiscard]] NpcCastPlan npcPlanControlCast(const BattleMap& bm, int agent_idx) const noexcept;
    [[nodiscard]] NpcCastPlan npcPlanHealCast   (const BattleMap& bm, int agent_idx) const noexcept;
    [[nodiscard]] NpcCastPlan npcPlanSupportCast(const BattleMap& bm, int agent_idx) const noexcept;
    // Wall of Force planner use (a) (SPELL_IMPLEMENTATION_PLAN.md WF2): may the caster dome enemy `j` from
    // where it stands? `j` is attackable and Medium or smaller (a Large footprint can't fit the dome's
    // inside), another attackable enemy remains outside (doming the last enemy is a stalemate), neither the
    // caster nor a living ally stands in the sealed inside, and no Wall of Force already stands on the ring.
    // Range is the caller's to check.
    [[nodiscard]] bool npcForceDomeOk(const BattleMap& bm, int agent_idx, const Spell& sp, int j) const;
    // PreferBlast (C17, Step 5c.7a): Level 4's damage spell in place of a weapon. Among the castable Blast spells
    // that spend no slot (cantrips; an NPC's spells; resource and item spells), the most average damage on the
    // lowest-HP enemy it can reach from here; approach_target = the nearest enemy when none is in range.
    [[nodiscard]] NpcCastPlan npcPlanBlastCast  (const BattleMap& bm, int agent_idx) const noexcept;
    // A Blast spell: a Single / Multiple Harm spell cast as the Action that rolls damage, no weapon rider, not on
    // the control list (a control spell is a Control candidate).
    [[nodiscard]] bool npcIsBlastSpell(const Spell& sp) const noexcept;
    // Average damage of a Blast cast at this slot (0 = base): its dice with cantrip tiers or upcast dice, times
    // its beams / rays (Eldritch Blast, Scorching Ray). Ranks spells only.
    [[nodiscard]] double npcBlastAvgDamage(const BattleMap& bm, int agent_idx, const Spell& sp, int slot) const noexcept;
    // The slot an automated cast of spell_idx spends: the forced macro's slot_level (C19) when it names one that
    // is still there, else npcCoverCastSlot (W8b).
    [[nodiscard]] int npcMacroCastSlot(const BattleMap& bm, int agent_idx, int spell_idx) const noexcept;
    // Concentration guard (Control + Support, Steps 8/10): true if agent[agent_idx] already concentrates on
    // a spell, so its planner should not spend an action re-casting a concentration effect it already holds
    // (and never drop a live concentration effect for a weaker one). Reads Stats.concentrating.
    [[nodiscard]] bool npcHoldsConcentration(const BattleMap& bm, int agent_idx) const noexcept;

    // ── Attack interrupt internals (combat_attack.cpp) ───────────────────────
    // (in_flight_attack_ moved to rx_ — ReactionArbiter::attack(), R4g)
    AttackResult   last_attack_result_{};    // result of the most recent begin_attack flow (read by GUI)
    // True iff the target should be offered a Shield reaction vs this just-rolled attack: a non-crit
    // hit whose +5 AC would flip it to a miss, and the target can cast Shield right now. Shared by the
    // inline (maybeDefenderOnHitInline) and suspendable (advanceAttack) paths so they gate identically.
    [[nodiscard]] bool shouldOfferDefenderShield(const BattleMap& bm, const Attack& action,
                                                 const AttackResult& r) const;
    // Riposte eligibility: defender_idx is a Battle Master with a Superiority Die and its reaction
    // free, alive, has a melee weapon, and attacker_idx is within the defender's melee reach. The
    // single eligibility gate, called from applyAttackResult's melee-miss branch to set the flag.
    [[nodiscard]] bool canRiposte(const BattleMap& bm, int defender_idx, int attacker_idx) const;
    // Index of the defender's first melee weapon (the one a Riposte strikes with), or -1 if none.
    [[nodiscard]] int  riposteWeaponIdx(const BattleMap& bm, int idx) const;
    // Apply one chosen OnHit reaction (this pass: the target's Shield → negates the hit on r).
    void applyAttackReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp);
    // Drive the in-flight attack: open the Shield window (suspend for GUI) or finalize via
    // applyAttackResult. Stores the finished result in last_attack_result_.
    FlowStatus advanceAttack(BattleMap& bm);

    // ── OnD20Seen reactions (attack rolls only) ─────────────────────────────────
    // "lowering-only" reactions a nearby creature may use AFTER seeing an attack roll: they can turn a
    // hit into a miss (never a miss into a hit), so the only consequence is r.hit=false — identical to
    // the Shield contract (no post-hoc damage roll needed). Each gate mirrors canCastCounterspell
    // (60 ft + line-of-sight to the roller, reaction free, alive) plus the feature's own requirements.
public:
    [[nodiscard]] bool canBendLuck    (const BattleMap& bm, int reactor, int roller) const; // L6+ WildMagic Sorc, ≥1 SP
    [[nodiscard]] bool canCuttingWords(const BattleMap& bm, int reactor, int roller) const; // L3+ Lore Bard, ≥1 Bardic use
    [[nodiscard]] bool canSilveryBarbs(const BattleMap& bm, int reactor, int roller) const; // knows Silvery Barbs + L1+ slot
    [[nodiscard]] bool canWardingFlare(const BattleMap& bm, int reactor, int roller, int target) const; // L3+ Light Domain Cleric, ≥1 Warding Flare use, within 30ft, target on reactor's team
    // Clockwork Soul Sorcerer (L3+): cancel advantage/disadvantage on a d20 Test within 60 ft, PB uses /
    // long rest, no Sorcery Point cost. In the attack-roll window this fires only when the roll was made
    // at advantage (r.advantage && !r.disadvantage): reverting r.d20 to r.d20_primary is then a LOWERING
    // (it drops max(d1,d2) to d1), which fits the lowering-only window. (The disadvantage-cancel
    // direction would RAISE a missed roll and is deferred — see known_limitations.md.)
    [[nodiscard]] bool canRestoreBalance(const BattleMap& bm, int reactor, int roller, const AttackResult& r) const;
    // Recompute r.hit / r.critical from r.d20 + r.total_roll vs r.target_ac (nat 20 hits/crits, nat 1
    // misses, else total >= AC). Additive reactions leave r.d20 untouched (crit preserved); the
    // Silvery Barbs reroll sets r.d20 to the new die.
    void reevaluateAttackHit(AttackResult& r) const noexcept;
    // Promote a missed roll to a hit when s.auto_hit is set (vampire Bite vs a creature it has
    // Grappled). Runs after resolveAttack, before the defender reaction windows. No-op otherwise.
    void forceAutoHit(BattleMap& bm, InFlightAttack& s);
    // Living Legend (Oath of Glory L20) Unerring Strike: promote the attacker's first weapon miss of the
    // turn into a hit while Living Legend is active. Called right after forceAutoHit in both attack paths.
    void maybeUnerringStrike(BattleMap& bm, InFlightAttack& s);
    // Boon of Combat Prowess (Peerless Aim): for an NPC boon-holder, auto-promote its first missed weapon
    // attack of the turn into a hit (once/turn). Called right after maybeUnerringStrike in both attack
    // paths; no-ops for PCs (they get the deferred peerless_aim_available prompt via applyPeerlessAim).
    void maybePeerlessAim(BattleMap& bm, InFlightAttack& s);
    // "Auto-use-when-grappling" intent (Vampire Bite auto-offer/auto-attempt). For attacker `atk`,
    // scan its weapons for one flagged auto_use_when_grappling and find a legal victim it is currently
    // Grappling (alive, not tombstoned, in reach of that weapon). Returns {weapon_slot, victim_idx},
    // or {-1,-1} if none. Shared by manual play (CP1) and NPC automation (CP2). See
    // MONSTER_AUTO_EFFECTS_PLAN.md.
    [[nodiscard]] std::pair<int,int> pendingAutoGrappleStrike(const BattleMap& bm, int atk) const;
    // Apply one lowering reaction to the in-flight roll r (spends the resource + the reactor's reaction,
    // mutates r, reevaluates). Return true if r changed. Write to the in-flight r, not pending_roll_bonus_.
    bool applyBendLuckToAttack    (BattleMap& bm, int reactor, AttackResult& r);
    bool applyCuttingWordsToAttack(BattleMap& bm, int reactor, AttackResult& r);
    bool applySilveryBarbsToAttack(BattleMap& bm, int reactor, AttackResult& r);
    bool applyWardingFlareToAttack(BattleMap& bm, int reactor, int target, AttackResult& r); // Disadvantage: plain → reroll, take lower; vs Advantage → cancel to r.d20_primary; L6+ also grants target 2d6+WIS temp HP (Improved Warding Flare)
    bool applyRestoreBalanceToAttack(BattleMap& bm, int reactor, AttackResult& r); // cancel advantage: r.d20 ← r.d20_primary

    // Clockwork Restore Balance — the OnMiss (raising) counterpart of the OnD20Seen advantage-cancel.
    // When a creature (the reactor itself or an ally) attacked AT DISADVANTAGE and missed, a Clockwork
    // Sorcerer L3+ within 60 ft may cancel the Disadvantage by reverting the kept die to the first
    // (primary) die — min(d1,d2) → d1, a RAISING that can flip the miss to a hit. Only offered when
    // r.d20_primary > r.d20 (else the cancel is a no-op). Spends one Restore Balance use + reaction.
    [[nodiscard]] bool canRestoreBalanceMiss(const BattleMap& bm, int reactor, int roller,
                                             const AttackResult& r) const;
    // Cancel disadvantage on the missed attack `action`; if the raised roll now meets AC, the miss
    // becomes a hit and weapon damage is rolled + applied (mirrors applyGuidedStrike). Pass the Attack
    // that missed (for the target + weapon) and its AttackResult.
    bool applyRestoreBalanceMissToAttack(BattleMap& bm, const Attack& action, int reactor, AttackResult& r);
    // Auto/RL OnMiss window for the above (the GUI uses the restore_balance_miss_available flag). Loops
    // eligible Clockwork allies, asks decider_, applies the chosen cancel. Returns true if r changed.
    bool maybeRestoreBalanceMissInline(BattleMap& bm, const Attack& action, AttackResult& r);
private:
    // The creatures (≠ attacker) that may lower this attack roll, in initiative order. Silvery Barbs is
    // only included on a hit (it triggers on a success). Empty when no lowering reaction could change
    // the outcome (parallels shouldOfferDefenderShield: only a hit a worst-case lower could miss).
    [[nodiscard]] std::vector<int> d20SeenReactors(const BattleMap& bm, const Attack& action,
                                                   const AttackResult& r) const;
    // The legal lowering options for one reactor vs this roll, plus a trailing Skip (size 1 == only Skip).
    [[nodiscard]] std::vector<ReactionOption> d20SeenOptions(const BattleMap& bm, int reactor,
                                                             const Attack& action, const AttackResult& r) const;
    // GUI dispatch: route a chosen OnD20Seen option to the matching apply* on in_flight_attack_.r.
    void applyD20SeenReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp);
    // Auto/RL: loop d20SeenReactors, ask decider_, apply the chosen lowering reaction. Called in
    // executeAction between resolveAttack and maybeDefenderOnHitInline. Stops once r becomes a miss.
    bool maybeD20SeenInline(BattleMap& bm, const Attack& action, AttackResult& r);

    // ── OnSaveFail reactions (spell saves only) ────────────────────────────────
    // "raising-only" reactions a creature may use AFTER a spell save FAILS: they reroll the save, which
    // can only turn a failure into a success (less/no damage, no condition) — so executeSpell consuming
    // the corrected save needs no post-hoc undo (mirror of the OnD20Seen lowering-only contract).
public:
    // Bard L7+, reaction free, alive, within 30 ft + line-of-sight of the failed creature, and the
    // offending spell would apply Charmed or Frightened. The reactor MAY be the failed creature itself.
    [[nodiscard]] bool canCountercharm(const BattleMap& bm, int reactor, int save_target,
                                       const SpellAction& action) const;
    // Fighter L9+, ≥1 "Indomitable" use, alive, and reactor == save_target (you reroll your OWN save).
    // No range/LoS test (it's self); does NOT require a free reaction (RAW "no action" — see §6).
    [[nodiscard]] bool canIndomitable(const BattleMap& bm, int reactor, int save_target) const;
    // Fiend Warlock L6+, ≥1 "Dark One's Own Luck" use, alive, and reactor == save_target (you add a
    // d10 to your OWN failed save after seeing the roll). No range/LoS, costs no reaction (RAW).
    [[nodiscard]] bool canDarkOnesOwnLuck(const BattleMap& bm, int reactor, int save_target) const;
    // Paladin Oath of Glory L20 Living Legend (while active): reactor == save_target rerolls its OWN
    // failed save. Costs the reaction. No range/LoS (self).
    [[nodiscard]] bool canLivingLegendReroll(const BattleMap& bm, int reactor, int save_target) const;
    // Creature with Legendary Resistance, ≥1 use remaining, alive, and reactor == save_target.
    // No range/LoS test (it's self); does NOT require a free reaction.
    [[nodiscard]] bool canLegendaryResist(const BattleMap& bm, int reactor, int save_target) const;
    // Mage Slayer — Guarded Mind: reactor == save_target, has the feat, the use unspent, alive, and
    // the failed save is INT, WIS or CHA. No range/LoS (self); costs no reaction.
    [[nodiscard]] bool canGuardedMind(const BattleMap& bm, int reactor, const SpellSave& ss) const;
    // War Domain — War God's Blessing (L6 Channel Divinity): a War Cleric within 60 ft of the failed
    // creature (itself or an ally) with ≥1 Channel Divinity use and a free reaction. Costs the reaction.
    [[nodiscard]] bool canWarGodsBlessing(const BattleMap& bm, int reactor, int save_target) const;
    // Recompute ss.total / ss.saved from ss.d20 + ss.save_mod + ss.bonus vs ss.dc (pass/fail only).
    void reevaluateSave(SpellSave& ss) const noexcept;
    // Apply one reroll reaction to a pre-rolled save (spends the resource, mutates ss, reevaluates).
    // Return true iff ss changed. Countercharm rerolls WITH ADVANTAGE + spends the bard's reaction;
    // Indomitable rerolls + adds the Fighter level to ss.bonus + spends 1 "Indomitable" use (not the
    // reaction); Legendary Resistance adds +99 to the save to make it succeed + spends 1 use/day.
    // Each rolls its d20 directly (no fresh save → no recursive OnSaveFail).
    bool applyCountercharmToSave(BattleMap& bm, int reactor, SpellSave& ss);
    bool applyIndomitableToSave (BattleMap& bm, int reactor, SpellSave& ss);
    // Dark One's Own Luck adds 1d10 to ss.bonus + spends 1 "Dark One's Own Luck" use (not the reaction).
    bool applyDarkOnesOwnLuckToSave(BattleMap& bm, int reactor, SpellSave& ss);
    // Living Legend rerolls ss.d20 (no added bonus — "you must use the new roll") + spends the reaction.
    bool applyLivingLegendRerollToSave(BattleMap& bm, int reactor, SpellSave& ss);
    bool applyLegendaryResistanceToSave(BattleMap& bm, int reactor, SpellSave& ss);
    // Guarded Mind turns the failed save into a success (+99, like Legendary Resistance) and marks
    // guarded_mind_used (refilled by a short or long rest).
    bool applyGuardedMindToSave(BattleMap& bm, int reactor, SpellSave& ss);
    // War God's Blessing adds +10 to ss.bonus + spends 1 Channel Divinity use + the cleric's reaction.
    bool applyWarGodsBlessingToSave(BattleMap& bm, int reactor, SpellSave& ss);
private:
    // The creatures eligible for ANY reroll-save reaction vs one FAILED save (ss.saved==false,
    // !ss.auto_fail), in initiative order: the target itself (Indomitable) + bards within 30 ft on a
    // charm/frighten spell (Countercharm). Empty for a passed/auto-fail save (nothing to reroll).
    [[nodiscard]] std::vector<int> saveFailReactors(const BattleMap& bm, const SpellAction& action,
                                                    const SpellSave& ss) const;
    // The legal reroll options (Feature kind) for one reactor vs this failed save, + a trailing Skip
    // (size 1 == only Skip → nothing offered).
    [[nodiscard]] std::vector<ReactionOption> saveFailOptions(const BattleMap& bm, int reactor,
                                                              const SpellAction& action,
                                                              const SpellSave& ss) const;
    // GUI dispatch: route a chosen OnSaveFail option to the matching apply* on the pre-rolled save in
    // topCast().save_prerolls (found by ctx.source_idx == the failed creature).
    void applySaveFailReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp);

    // ── OnTurnStartNearby internals (combat_reactions.cpp) ───────────────
    // (in_flight_turn_ moved to rx_ — ReactionArbiter::turn(), R4g)
    // The creatures (≠ source) eligible for ANY turn-start reaction vs `source`, in order.
    [[nodiscard]] std::vector<int> turnStartReactors(const BattleMap& bm, int source) const;
    // reactor's legal Feature options ("BranchesOfTheTree") vs `source`, + a trailing Skip
    // (size 1 == only Skip → nothing offered).
    [[nodiscard]] std::vector<ReactionOption> turnStartOptions(const BattleMap& bm, int reactor,
                                                               int source) const;
    // GUI dispatch: route a chosen OnTurnStartNearby option to the matching apply*.
    void applyTurnStartReaction(BattleMap& bm, const ReactionCtx& ctx, const ReactionResponse& resp);
    // Drive the in-flight turn start: offer each reactor (suspend for GUI, inline for auto), then finish.
    FlowStatus advanceTurnStart(BattleMap& bm);

    // Evoker safe targets and the persistent-zone "once per turn" ledger (keyed on ctx_.turnCounter_,
    // which increments on each beginTurn) moved into effects_ — see spell_effect_store.hpp (R4e).

    // Death Burst re-entrancy guard: agent indices whose death burst has already detonated. Ensures a
    // creature explodes at most once even if applyUnconscious runs again, and lets a burst-kills-burster
    // chain terminate. Session-only (per-encounter agent indices).
    std::unordered_set<int> deathBurstFired_;

    // Emit a message to the logger (if attached). Forwards to CombatContext::log, which is the
    // single implementation — R4's sub-engines log through ctx_ without an engine to hand.
    template<typename... Args>
    void log_(std::format_string<Args...> fmt, Args&&... args) const {
        ctx_.log(fmt, std::forward<Args>(args)...);
    }

    // ── Spell helpers ─────────────────────────────────────────────────────
    // spellAttackMod / spellSaveDc / spellSaveDcFromAbility used to be declared here as
    // forwarders to rules.hpp. They were unbound to Python, so R3's "delete the forwarders"
    // step could actually delete them — call rules::spellAttackMod(...) etc. directly.
    // (The other 15 rules:: functions keep their forwarders permanently: they ARE the Python
    // API, per cross-cutting decision #1.)

    // ── Item helpers ──────────────────────────────────────────────────────
    // The save-and-effect half of a Thrown item (useItem has already validated the throw and is
    // about to spend the flask). Rolls the target's save vs 8 + the thrower's ability mod + PB and,
    // on a failure, deals the item's damage and applies its condition; fills the Thrown fields of
    // `res`. Split out of useItem to keep the two item kinds' rules side by side rather than nested.
    void resolveThrownItem(BattleMap& bm, int user_idx, int target_idx,
                           const Item& item, UseItemResult& res) noexcept;

    // Apply a persistent spell effect (damage) to a target agent.
    void applySpellEffect(BattleMap& bm, const ActiveSpellEffect& effect, int target_idx) noexcept;

    // T7.3: a failed save against a zone_conditions zone's tick applies the spell's conditions:
    // Prone (applyProne), "Push" push_ft away from the caster, any other by name for its duration.
    void applyZoneConditions(BattleMap& bm, const ActiveSpellEffect& effect, int target_idx) noexcept;

    // T7.3 Conjure Minor Elementals: when `attacker` holds an anchored Emanation whose spell has
    // emanation_hit_dice and `target` stands in it, roll the extra dice (+upcast_dice_bonus per
    // slot above the spell's level) as Acid, Cold, Fire or Lightning, whichever the target takes
    // the most damage from (dice doubled on a critical), and return it after that multiplier (type in
    // type_out). 0 = no rider.
    int emanationHitDamage(BattleMap& bm, int attacker, int target, bool critical,
                           MagicDamage_t& type_out) noexcept;

    // Re-center persistent Sphere effects anchored to this agent (moving Emanation).
    void recomputeAnchoredEffects(BattleMap& bm, int agent_idx) noexcept;

    // The anchor moved in play (walk, fly, teleport, swap): re-center its Emanations and
    // affect the creatures each one newly covers — "whenever the Emanation enters a
    // creature's space" (once per turn).
    void followAnchoredEffects(BattleMap& bm, int agent_idx) noexcept;

    // Apply a persistent zone effect to a target at most once per turn (D&D "a creature makes
    // this save only once per turn"). Returns true if applied, false if already applied this turn.
    bool applyZoneIfNewThisTurn(BattleMap& bm, const ActiveSpellEffect& effect, int target_idx) noexcept;

    // True if a target is NOT affected by a persistent zone effect, mirroring the faction
    // rules executeSpell applies at cast time so the ongoing zone behaves the same:
    //   • the caster never triggers their own zone;
    //   • Heal zones only affect the caster's allies (faction rule 3);
    //   • "creatures of your choice" harmful zones (selective_targeting, e.g. Spirit Guardians)
    //     spare the caster's allies (faction rule 2) — plain zones keep friendly fire on;
    //   • the caster's Evoker safe targets are fully excluded.
    [[nodiscard]] bool zoneSparesTarget(const BattleMap& bm, const ActiveSpellEffect& effect,
                                        int target_idx) const noexcept;

    // Post-damage hook: call after an agent takes > 0 damage from any source. Resolves
    // on-damage condition behavior — ends conditions flagged End, and re-rolls the save (at
    // Advantage) for those flagged RepeatSave, ending them on success. `magic_type_mask` is a
    // bitmask over MagicDamage_t (bit t = damage of type t was actually dealt); when it intersects
    // a regenerating creature's regen_interrupt_damage_types, it suppresses that creature's next
    // turn of Regeneration (Troll acid/fire, Vampire radiant). 0 = no magic types / not tracked.
    void processDamageTaken(BattleMap& bm, int idx, int amount, unsigned magic_type_mask = 0u) noexcept;

    // Clear the Agent::Conditions flag(s) that a spell-applied condition set (Charmed, Stunned, …).
    // Private helper of the onConditionEnded chokepoint — call onConditionEnded, not this directly.
    void clearSpellConditionEffect(BattleMap& bm, const ActiveAgentCondition& cond) noexcept;

    // Check for slipping terrain (ice/grease) and trigger saves/prone as needed.
    void checkSlippingTerrain(BattleMap& bm, int agent_idx, Cell oldOrigin, Cell newOrigin,
                              const std::vector<Cell>& pathCells) noexcept;

    // Roll + apply a delayed-trigger condition's stored damage to its affected agent (save honored).
    // Shared by triggerDelayedEffect (owner detonates) and tickAgentConditions (auto-on-expire).
    // Returns the damage dealt.
    int resolveDelayedEffect(BattleMap& bm, const ActiveAgentCondition& cond) noexcept;

    // THE single end-of-condition chokepoint (in the spirit of applyUnconscious / applyIncapacitated).
    // Runs on EVERY end path: (1) reverses the condition's base flags via clearSpellConditionEffect
    // (Charmed/Stunned/Invisible/Gaseous/…), then (2) restores a Vistani curse's vulnerability
    // multiplier, then (3) fires the caster "kickback" — kickback_dice × d(kickback_die_size) of
    // kickback_damage_type onto the CASTER (no save; no-op unless kickback_dice > 0; suppressed when
    // the cursed target has died). Called from removeAgentCondition (save-success / concentration-drop
    // / Dispel / death cleanup / detonate) and from both tick loops on natural duration expiry
    // (deferred, to keep the container stable — the teardown may add a condition or cascade).
    void onConditionEnded(BattleMap& bm, const ActiveAgentCondition& cond) noexcept;

    // ══ Feats, fighting styles, Epic Boons, Weapon Mastery, species (combat_feats.cpp) ═══════════
    ItemSpells* itemLuckSource(BattleMap& bm, int idx) noexcept;   // M6
};

} // namespace rpg
