#pragma once

// ─────────────────────────────────────────────────────────────────────────────
//  encounter_record.hpp – the per-encounter structured record (NPC_LEARNING_PLAN.md Step 5d)
// ─────────────────────────────────────────────────────────────────────────────
//
//  5d.1: the C++ recorder. One EncounterRecorder lives in CombatContext (`rec_`). It is OFF by
//  default and every entry point returns at once while it is off, so an unrecorded fight pays
//  one branch per die and nothing else (E13).
//
//  Hierarchy (E3): encounter → round → turn → segment (Move, Action, Bonus Action, Reaction, Free,
//  Legendary) → resolutions: rolls (d20 tests and damage/healing dice), damage applications and
//  effects. A reaction is a segment whose `parent` is the segment that triggered it.
//
//  Dice (E2, E12): rules::roll is the only place the engine's RNG is drawn, and it reports every
//  face here. A face lands on the innermost open roll scope (RecRollScope, opened at the dice
//  chokepoints: rollToHit, rollSpellAttack, rollSpellSave, rollFixedDcSave, rollDamageDice,
//  rollDeathSave, initiative, …). A face with no roll open is an ORPHAN: it is counted, with the
//  call site that rolled it, and tests/test_encounter_record.py asserts the count is zero across
//  a spread of arena encounters, so a new feature cannot roll dice off the record.
//
//  Recording never draws from the RNG, so the stream, and the determinism golden, are identical
//  with the recorder on or off (E13).
//
//  Not serialized: like the NPC playback buffers in CombatContext, the record is drained by the
//  host (take_encounter_record) and is not game state.
// ─────────────────────────────────────────────────────────────────────────────

#include <algorithm>
#include <cstdint>
#include <format>
#include <array>
#include <map>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rpg {

struct RecCell { int col{-1}; int row{-1}; };

struct RecTurn {
    int turn{-1};
    int round{-1};
    int actor{-1};
    std::string driver{"human"};   // "npc" once runNpcTurn drives it (E15: human turns, no decision)
};

struct RecSegment {
    int segment{-1};
    int turn{-1};                  // -1: outside any turn (e.g. initiative)
    int parent{-1};                // the triggering segment, for a Reaction
    std::string kind;              // Move | Action | Bonus Action | Reaction | Free | Legendary
    int actor{-1};
    std::string action;            // what was done: "Attack", "Cast", a feature, "Start of turn", …
    std::string spell;
    int slot_level{-1};
    std::vector<int> targets;
    std::vector<RecCell> path;     // Move: start cell first, end cell last
    std::string mode;              // Move: walk | fly | teleport | jump
    int feet{0};                   // Move: feet spent
};

struct RecRoll {
    int roll{-1};
    int turn{-1};
    int segment{-1};
    int parent{-1};                // the roll this one belongs to (damage under its attack roll)
    std::string kind;              // attack | save | check | death_save | initiative | concentration
                                   // | damage | healing | other
    std::string label;             // weapon / spell / feature that called for the roll
    std::string ability;           // a save or check's ability ("DEX"); "" otherwise
    int roller{-1};
    int target{-1};
    std::vector<int> dice_sides;   // every die rolled inside this roll, in order (E4: every d20 face)
    std::vector<int> dice_faces;
    int kept{0};                   // the d20 that stood (after adv/dis and any replacement)
    int adv{0};                    // +1 advantage, -1 disadvantage, 0 straight (net, after cancelling)
    std::vector<std::string> adv_sources;
    std::vector<std::string> dis_sources;
    int total{0};
    int target_number{0};          // AC or DC; 0 when there is none
    std::string result;            // hit | miss | success | fail | "" (damage)
    bool totaled{false};           // a chokepoint set `total`; otherwise a dice roll's total is its faces' sum
    bool crit{false};
    bool nat1{false};
    // Damage rolls: one entry per damage type, the amount after that type's multiplier (E4).
    std::vector<std::string> dmg_types;
    std::vector<int> dmg_amounts;
    std::vector<float> dmg_mults;
    void addDamageType(std::string_view type, int amount, float mult) {
        dmg_types.emplace_back(type);
        dmg_amounts.push_back(amount);
        dmg_mults.push_back(mult);
    }
};

struct RecModifier { int roll{-1}; std::string name; int value{0}; };

// A changed d20 (E4): Portent, Halfling Luck, Lucky, Silvery Barbs, … `by` = who changed it.
struct RecReplacement { int roll{-1}; int from{0}; int to{0}; std::string source; int by{-1}; };

struct RecDamage {
    int roll{-1};                  // the damage roll it came from (-1: flat, no dice)
    int turn{-1};
    int segment{-1};
    int source{-1};
    int target{-1};
    std::string type;
    int amount{0};                 // damage dealt after multipliers, before temp HP
    float mult{1.0f};              // resistance 0.5 / vulnerability 2 / immunity 0
    int temp_absorbed{0};
    int hp_before{0};
    int hp_after{0};
};

struct RecEffect {
    int turn{-1};
    int segment{-1};
    std::string kind;              // condition_on | condition_off | healing | forced_move
                                   // | concentration_end | death | temp_hp
    int source{-1};
    int target{-1};
    std::string name;
    int amount{0};
    RecCell from;
    RecCell to;
};

// The kinds of roll that are d20 Tests (they carry advantage, a kept d20, a target number).
inline bool isD20Kind(std::string_view k) noexcept
{
    return k == "attack" || k == "save" || k == "check" || k == "death_save" || k == "initiative" ||
           k == "concentration";
}

class EncounterRecorder {
public:
    [[nodiscard]] bool on() const noexcept { return on_; }

    // Start a fresh record (everything earlier is discarded) / stop recording (the record stays
    // until taken or restarted).
    void start() { *this = EncounterRecorder{}; on_ = true; }
    void stop() noexcept { closeTurn(); on_ = false; }

    void setRound(int r) noexcept { round_ = r; }

    // ── Turns ─────────────────────────────────────────────────────────────
    void beginTurn(int actor) {
        if (!on_) return;
        closeTurn();
        cur_turn_ = static_cast<int>(turns_.size());
        turns_.push_back(RecTurn{cur_turn_, round_, actor, "human"});
    }
    void setDriver(std::string_view driver) {
        if (!on_ || cur_turn_ < 0) return;
        turns_[static_cast<std::size_t>(cur_turn_)].driver = std::string(driver);
    }
    void closeTurn() noexcept {
        for (int id : roll_stack_)   // still open at the turn's end: no segment to give them
            if (RecRoll& r = rolls_[static_cast<std::size_t>(id)]; r.segment == kSegmentLater) r.segment = -1;
        seg_stack_.clear();
        roll_stack_.clear();
        act_stack_.clear();
        act_labels_.clear();
        pending_damage_.clear();
        pending_sources_.clear();
        shared_damage_ = -1;
        open_check_ = -1;
        implicit_seg_ = -1;
        open_top_ = -1;
        cur_turn_ = -1;
    }
    [[nodiscard]] int currentTurn() const noexcept { return cur_turn_; }

    // ── Segments ──────────────────────────────────────────────────────────
    int openSegment(std::string_view kind, int actor, std::string_view action = {}) {
        if (!on_) return -1;
        implicit_seg_ = -1;
        RecSegment s;
        s.segment = static_cast<int>(segments_.size());
        s.turn = cur_turn_;
        s.parent = seg_stack_.empty() ? -1 : seg_stack_.back();
        s.kind = std::string(kind);
        s.actor = actor;
        s.action = std::string(action);
        segments_.push_back(std::move(s));
        seg_stack_.push_back(segments_.back().segment);
        return segments_.back().segment;
    }
    // A top-level segment (Move, Action, Bonus Action, Free, Legendary): it stays open until the next
    // one begins or the turn ends, so a flow that parks for a reaction and resumes stays inside it.
    // Consecutive Actions (a Multiattack, Extra Attack), Bonus Actions or Moves of one actor are one
    // segment. Inside an open Reaction, the reaction's own attack or cast stays in the reaction.
    int beginSegment(std::string_view kind, int actor, std::string_view action = {}) {
        if (!on_) return -1;
        if (!seg_stack_.empty()) {
            const RecSegment& top = segments_[static_cast<std::size_t>(seg_stack_.back())];
            if (top.kind == "Reaction") return top.segment;
        }
        seg_stack_.clear();
        if (last_top_ >= 0) {
            RecSegment& last = segments_[static_cast<std::size_t>(last_top_)];
            if (last.turn == cur_turn_ && last.actor == actor && last.kind == kind &&
                (kind == "Action" || kind == "Bonus Action" || kind == "Move") && open_top_ == last_top_) {
                seg_stack_.push_back(last_top_);
                if (last.action.empty()) last.action = std::string(action);
                return last_top_;
            }
        }
        const int id = openSegment(kind, actor, action);
        last_top_ = open_top_ = id;
        return id;
    }
    // Move segments (E5): the path walked, its mode and the feet it cost, appended across merged moves.
    void addMove(const std::vector<RecCell>& path, std::string_view mode, int feet) {
        RecSegment* sg = segment(currentSegment());
        if (!sg || sg->kind != "Move") return;
        for (const RecCell& c : path)
            if (sg->path.empty() || sg->path.back().col != c.col || sg->path.back().row != c.row)
                sg->path.push_back(c);
        if (sg->mode.empty()) sg->mode = std::string(mode);
        else if (sg->mode != mode && sg->mode.find(mode) == std::string::npos) sg->mode += "+" + std::string(mode);
        sg->feet += feet;
    }
    void addSegmentTarget(int target) {
        RecSegment* sg = segment(currentSegment());
        if (!sg || target < 0) return;
        if (std::find(sg->targets.begin(), sg->targets.end(), target) == sg->targets.end())
            sg->targets.push_back(target);
    }

    void closeSegment(int id) noexcept {
        if (id < 0) return;
        if (id == open_top_) open_top_ = -1;
        // Close it and anything opened inside it that is still open (an early return).
        while (!seg_stack_.empty()) {
            const int top = seg_stack_.back();
            seg_stack_.pop_back();
            if (top == id) break;
        }
    }
    [[nodiscard]] RecSegment* segment(int id) noexcept {
        return (on_ && id >= 0 && id < static_cast<int>(segments_.size()))
                   ? &segments_[static_cast<std::size_t>(id)] : nullptr;
    }
    [[nodiscard]] int currentSegment() const noexcept { return seg_stack_.empty() ? -1 : seg_stack_.back(); }

    // ── Rolls ─────────────────────────────────────────────────────────────
    int openRoll(std::string_view kind, int roller, int target = -1, std::string_view label = {}) {
        if (!on_) return -1;
        // A chokepoint that only sees stats (rollToHit, rollDamage) passes -1: the roller and target
        // come from the innermost act (RecActScope) or, failing that, the open segment's actor.
        if (roller < 0 && !act_stack_.empty()) roller = act_stack_.back().first;
        if (target < 0 && !act_stack_.empty()) target = act_stack_.back().second;
        if (roller < 0 && !seg_stack_.empty()) roller = segments_[static_cast<std::size_t>(seg_stack_.back())].actor;
        if (label.empty() && !act_labels_.empty()) label = act_labels_.back();
        RecRoll r;
        r.roll = static_cast<int>(rolls_.size());
        r.turn = cur_turn_;
        r.segment = seg_stack_.empty() ? kSegmentLater : seg_stack_.back();   // resolved when it closes
        r.parent = roll_stack_.empty() ? -1 : roll_stack_.back();
        // E20: a damage roll made while a weapon hit is being finalized (a rider: Divine Fury,
        // Hunter's Mark, …) belongs to that hit's attack roll.
        if (hit_attack_ >= 0 && kind == "damage") {
            if (r.parent < 0) r.parent = hit_attack_;
            if (target < 0) target = hit_target_;
        }
        r.kind = std::string(kind);
        r.label = std::string(label);
        r.roller = roller;
        r.target = target;
        // A d20 test takes the advantage / disadvantage sources named while it was being decided.
        if (isD20Kind(r.kind) && !pending_sources_.empty()) {
            for (auto& [sign, name] : pending_sources_)
                (sign > 0 ? r.adv_sources : r.dis_sources).push_back(std::move(name));
            pending_sources_.clear();
        }
        rolls_.push_back(std::move(r));
        roll_stack_.push_back(rolls_.back().roll);
        return rolls_.back().roll;
    }
    void closeRoll(int id) noexcept {
        if (id < 0) return;
        while (!roll_stack_.empty()) {
            const int top = roll_stack_.back();
            roll_stack_.pop_back();
            // A scope opened at a feature's entry that never rolled (its guard returned early) leaves
            // nothing behind: the newest roll, with no dice, no result and nothing attached to it.
            if (top + 1 == static_cast<int>(rolls_.size()) && emptyRoll(rolls_.back())) {
                rolls_.pop_back();
                if (top == id) break;
                continue;
            }
            RecRoll& r = rolls_[static_cast<std::size_t>(top)];
            if (r.segment == kSegmentLater) r.segment = segmentForResolution(r.roller);
            // Dice-only rolls a chokepoint did not total: the faces' sum.
            if (!r.totaled && !isD20Kind(r.kind))
                for (int f : r.dice_faces) r.total += f;
            last_closed_ = top;
            if (r.kind == "attack") last_attack_ = top;
            // A damage roll waits for the HP change it causes (hpChange) to claim it.
            if (r.kind == "damage" && r.target >= 0) pending_damage_[r.target] = top;
            if (r.kind == "damage") shared_damage_ = r.target < 0 ? top : -1;
            if (top == id) break;
        }
    }
    // The latest closed attack roll: a weapon damage roll's parent.
    [[nodiscard]] int lastAttackRoll() const noexcept { return last_attack_; }
    // The latest closed roll: lets a caller add what it folds in after the chokepoint returns
    // (Rage, Combat Inspiration on a weapon's damage).
    [[nodiscard]] int lastClosedRoll() const noexcept { return last_closed_; }
    // Add `value` to a closed roll's total and name it (E4).
    void addToRoll(int roll_id, std::string_view name, int value) {
        RecRoll* r = roll(roll_id);
        if (!r || value == 0) return;
        r->total += value;
        r->totaled = true;
        modifiers_.push_back(RecModifier{roll_id, std::string(name), value});
    }
    // ── A weapon hit's damage (E20) ───────────────────────────────────────
    // A hit's damage lands as one HP change, made of its weapon damage roll, flat pieces folded
    // in after it (GWM, Dueling, Savage Attacker's better reroll, …) and rider rolls (children of
    // the attack). beginHit names the hit's attack and weapon damage rolls; hitFlat adds a flat
    // piece to the weapon roll by name; reconcileHit compares the record with the hit's real
    // damage and books any difference as "unrecorded" (counted, by name of the hit's label, so a
    // test can require none).
    void beginHit(int attack_roll, int damage_roll, int target) noexcept {
        if (!on_) return;
        hit_attack_ = attack_roll;
        hit_damage_ = damage_roll;
        hit_target_ = target;
    }
    void endHit() noexcept { hit_attack_ = hit_damage_ = hit_target_ = -1; }
    [[nodiscard]] std::array<int, 3> hitState() const noexcept { return {hit_attack_, hit_damage_, hit_target_}; }
    [[nodiscard]] int hitDamageRoll() const noexcept { return hit_damage_; }
    void setHitDamageRoll(int id) noexcept { if (on_ && hit_attack_ >= 0) hit_damage_ = id; }
    void hitFlat(std::string_view name, int value) { addToRoll(hit_damage_, name, value); }
    // The hit's damage was rolled again from scratch (the automatic crit on a Paralyzed or
    // Unconscious target): what was rolled for it so far is void; `new_roll` is its damage now.
    void replaceHitDamage(int new_roll) {
        if (!on_ || hit_attack_ < 0) return;
        for (RecRoll& r : rolls_)
            if (r.roll != new_roll && (r.roll == hit_damage_ ||
                (r.parent == hit_attack_ && r.kind == "damage" && r.target == hit_target_ &&
                 r.result.empty())))
                r.result = "void";
        hit_damage_ = new_roll;
    }
    // A damage roll outside a hit scope replaced by a fresh one (Sentinel at Death's Door):
    // the old one is void; returns the new one.
    int replaceDamageRoll(int old_roll, int new_roll) {
        if (RecRoll* r = roll(old_roll)) r->result = "void";
        return on_ ? new_roll : -1;
    }
    // What the record says the hit dealt: the weapon roll plus the riders rolled on its target.
    [[nodiscard]] int hitRecorded() const {
        if (!on_ || hit_attack_ < 0) return 0;
        int sum = 0;
        if (hit_damage_ >= 0 && hit_damage_ < static_cast<int>(rolls_.size()))
            sum += rolls_[static_cast<std::size_t>(hit_damage_)].total;
        for (const RecRoll& r : rolls_)
            if (r.roll != hit_damage_ && r.parent == hit_attack_ && r.kind == "damage" &&
                r.target == hit_target_ && r.result != "not kept" && r.result != "kept" &&
                r.result != "void")
                sum += r.total;
        return sum;
    }
    void reconcileHit(bool landed, int actual, std::string_view where) {
        if (!on_ || hit_attack_ < 0) return;
        // A hit a reaction turned into a miss (Shield, Bend Luck, …): its damage roll stands on the
        // record but dealt nothing.
        if (!landed && hit_damage_ >= 0 && hit_damage_ < static_cast<int>(rolls_.size()) &&
            rolls_[static_cast<std::size_t>(hit_damage_)].label != "Graze") {
            rolls_[static_cast<std::size_t>(hit_damage_)].result = "void";
            hit_damage_ = -1;
        }
        const int diff = actual - hitRecorded();
        if (diff == 0) return;
        if (hit_damage_ < 0) {        // damage with no weapon roll (a graze): one roll of its own
            hit_damage_ = openRoll("damage", -1, hit_target_, where);
            rolls_[static_cast<std::size_t>(hit_damage_)].parent = hit_attack_;
            closeRoll(hit_damage_);
        }
        addToRoll(hit_damage_, "unrecorded", diff);
        ++unrecorded_;
        ++unrecorded_sites_[std::string(where)];
    }
    [[nodiscard]] long unrecorded() const noexcept { return unrecorded_; }
    [[nodiscard]] const std::map<std::string, long>& unrecordedSites() const noexcept { return unrecorded_sites_; }

    [[nodiscard]] RecRoll* roll(int id) noexcept {
        return (on_ && id >= 0 && id < static_cast<int>(rolls_.size()))
                   ? &rolls_[static_cast<std::size_t>(id)] : nullptr;
    }
    [[nodiscard]] RecRoll* currentRoll() noexcept {
        return (on_ && !roll_stack_.empty()) ? &rolls_[static_cast<std::size_t>(roll_stack_.back())] : nullptr;
    }

    // The one feed from rules::roll: one die, its face. With no roll open it is an orphan (E12).
    void die(int sides, int face, const std::source_location& where) {
        if (!on_) return;
        ++dice_;
        if (roll_stack_.empty()) {
            ++orphans_;
            ++orphan_sites_[std::format("{}:{} {} d{}", shortFile(where.file_name()), where.line(),
                                        where.function_name(), sides)];
            return;
        }
        RecRoll& r = rolls_[static_cast<std::size_t>(roll_stack_.back())];
        r.dice_sides.push_back(sides);
        r.dice_faces.push_back(face);
    }

    // A d20 replaced or rerolled on the current roll (Portent, Halfling Luck, …).
    void replaced(int from, int to, std::string_view source, int by = -1) {
        RecRoll* r = currentRoll();
        if (!r) return;
        replacements_.push_back(RecReplacement{r->roll, from, to, std::string(source), by});
    }
    // A named modifier on the current roll (E4).
    void modifier(std::string_view name, int value) {
        RecRoll* r = currentRoll();
        if (!r || value == 0) return;
        modifiers_.push_back(RecModifier{r->roll, std::string(name), value});
    }
    void modifierOn(int roll_id, std::string_view name, int value) {
        if (!roll(roll_id) || value == 0) return;
        modifiers_.push_back(RecModifier{roll_id, std::string(name), value});
    }

    // ── Ability checks: CombatEngine::beginCheck / endCheck bracket every engine-rolled check ──
    void beginCheck(int idx, std::string_view label = {}) {
        if (!on_) return;
        endCheck(false, false);
        open_check_ = openRoll("check", idx, -1, label);
    }
    void endCheck(bool success, bool set_result = true) noexcept {
        if (open_check_ < 0) return;
        if (set_result) rolls_[static_cast<std::size_t>(open_check_)].result = success ? "success" : "fail";
        closeRoll(open_check_);
        open_check_ = -1;
    }

    // ── Named advantage / disadvantage (E4) ────────────────────────────────
    // A source of Advantage (sign > 0) or Disadvantage (sign < 0) on the d20 test being decided.
    // Held until the next d20 roll opens (the deciding code runs before the roll's chokepoint), or
    // added to the open d20 roll at once.
    void advSource(int sign, std::string_view name) {
        if (!on_) return;
        if (RecRoll* r = currentRoll(); r && isD20Kind(r->kind)) {
            (sign > 0 ? r->adv_sources : r->dis_sources).emplace_back(name);
            return;
        }
        pending_sources_.emplace_back(sign, std::string(name));
    }
    // Drop sources whose roll never came (an attack found illegal after its advantage was decided).
    void clearPendingSources() noexcept { pending_sources_.clear(); }

    // ── Acts: who is acting on whom, for the chokepoints below that cannot tell ──
    void pushAct(int actor, int target, std::string_view label = {}) {
        if (!on_) return;
        // An act inside an act keeps the outer label when it has none of its own.
        std::string l = !label.empty() ? std::string(label) : (act_stack_.empty() ? std::string{} : act_labels_.back());
        act_stack_.emplace_back(actor, target);
        act_labels_.push_back(std::move(l));
    }
    void popAct() noexcept {
        if (act_stack_.empty()) return;
        act_stack_.pop_back();
        act_labels_.pop_back();
    }
    [[nodiscard]] bool inAct() const noexcept { return on_ && !act_stack_.empty(); }
    [[nodiscard]] int actActor() const noexcept { return act_stack_.empty() ? -1 : act_stack_.back().first; }
    [[nodiscard]] int actTarget() const noexcept { return act_stack_.empty() ? -1 : act_stack_.back().second; }
    [[nodiscard]] std::string_view actLabel() const noexcept {
        return act_labels_.empty() ? std::string_view{} : std::string_view(act_labels_.back());
    }

    // ── Damage and effects ────────────────────────────────────────────────
    void damage(RecDamage d) {
        if (!on_) return;
        d.turn = cur_turn_;
        d.segment = segmentForResolution(d.source);
        if (d.roll < 0 && !roll_stack_.empty()) d.roll = roll_stack_.back();
        damage_.push_back(std::move(d));
    }
    // The BattleMap observer's feed (BattleMap::setRecordObserver): every change of HP or temp HP.
    // A loss is a damage row, claimed by the damage roll that caused it when there is one; a gain is
    // a healing / temp_hp effect; reaching 0 HP is a "down" effect.
    void hpChange(int idx, int hp_before, int hp_after, int temp_before, int temp_after) {
        if (!on_) return;
        const int hp_loss = hp_before - hp_after;
        const int temp_loss = temp_before - temp_after;
        if (hp_loss > 0 || (temp_loss > 0 && hp_loss >= 0)) {
            RecDamage d;
            int rid = -1;
            if (RecRoll* cur = currentRoll(); cur && cur->kind == "damage") rid = cur->roll;
            else if (auto it = pending_damage_.find(idx); it != pending_damage_.end()) rid = it->second;
            else rid = shared_damage_;   // an area's one roll (Fireball): every target's damage comes from it
            pending_damage_.erase(idx);
            d.roll = rid;
            d.source = resolveSource(-1);
            if (rid >= 0) {
                const RecRoll& r = rolls_[static_cast<std::size_t>(rid)];
                if (r.roller >= 0) d.source = r.roller;
                if (!r.dmg_types.empty()) { d.type = r.dmg_types.front(); d.mult = r.dmg_mults.front(); }
            }
            d.target = idx;
            d.amount = std::max(0, hp_loss) + std::max(0, temp_loss);
            d.temp_absorbed = std::max(0, temp_loss);
            d.hp_before = hp_before;
            d.hp_after = hp_after;
            d.turn = cur_turn_;
            d.segment = segmentForResolution(d.source);
            damage_.push_back(std::move(d));
            if (hp_after <= 0 && hp_before > 0) effect("down", -1, idx);
            return;
        }
        if (hp_after > hp_before) effect("healing", -1, idx, {}, hp_after - hp_before);
        if (temp_after > temp_before) effect("temp_hp", -1, idx, {}, temp_after - temp_before);
    }

    void effect(std::string_view kind, int source, int target, std::string_view name = {},
                int amount = 0, RecCell from = {}, RecCell to = {}) {
        if (!on_) return;
        source = resolveSource(source);
        RecEffect e;
        e.turn = cur_turn_;
        e.segment = segmentForResolution(source);
        e.kind = std::string(kind);
        e.source = source;
        e.target = target;
        e.name = std::string(name);
        e.amount = amount;
        e.from = from;
        e.to = to;
        effects_.push_back(std::move(e));
    }

    // ── Completeness (E12) ────────────────────────────────────────────────
    [[nodiscard]] long dice() const noexcept { return dice_; }
    [[nodiscard]] long orphans() const noexcept { return orphans_; }
    [[nodiscard]] const std::map<std::string, long>& orphanSites() const noexcept { return orphan_sites_; }
    // Resolutions made inside a turn with no segment open: they get a Free segment of their own,
    // labelled "unsegmented", and are counted so the hooks can be completed.
    [[nodiscard]] long unsegmented() const noexcept { return unsegmented_; }

    [[nodiscard]] int round() const noexcept { return round_; }
    [[nodiscard]] const std::vector<RecTurn>& turns() const noexcept { return turns_; }
    [[nodiscard]] const std::vector<RecSegment>& segments() const noexcept { return segments_; }
    [[nodiscard]] const std::vector<RecRoll>& rolls() const noexcept { return rolls_; }
    [[nodiscard]] const std::vector<RecModifier>& modifiers() const noexcept { return modifiers_; }
    [[nodiscard]] const std::vector<RecReplacement>& replacements() const noexcept { return replacements_; }
    [[nodiscard]] const std::vector<RecDamage>& damageRows() const noexcept { return damage_; }
    [[nodiscard]] const std::vector<RecEffect>& effects() const noexcept { return effects_; }

private:
    static std::string_view shortFile(std::string_view f) noexcept {
        const auto p = f.find_last_of('/');
        return p == std::string_view::npos ? f : f.substr(p + 1);
    }
    bool emptyRoll(const RecRoll& r) const noexcept {
        if (!r.dice_faces.empty() || r.totaled || !r.result.empty() || r.kept != 0) return false;
        if (!modifiers_.empty() && modifiers_.back().roll == r.roll) return false;
        if (!replacements_.empty() && replacements_.back().roll == r.roll) return false;
        if (!damage_.empty() && damage_.back().roll == r.roll) return false;
        return true;
    }
    // Who caused a resolution that did not say: the open roll's roller, the act, the segment's actor.
    int resolveSource(int source) const noexcept {
        if (source >= 0) return source;
        if (!roll_stack_.empty()) {
            const int r = rolls_[static_cast<std::size_t>(roll_stack_.back())].roller;
            if (r >= 0) return r;
        }
        if (!act_stack_.empty() && act_stack_.back().first >= 0) return act_stack_.back().first;
        if (!seg_stack_.empty()) return segments_[static_cast<std::size_t>(seg_stack_.back())].actor;
        return -1;
    }
    // The segment a resolution belongs to: the open one, else (inside a turn) a fresh Free segment
    // marked "unsegmented" (counted), else -1 (outside any turn: initiative, the host's own calls).
    int segmentForResolution(int actor) {
        if (!seg_stack_.empty()) return seg_stack_.back();
        if (cur_turn_ < 0) return -1;
        ++unsegmented_;
        if (implicit_seg_ < 0) {   // one Free segment for the turn's unsegmented run, until a real one opens
            implicit_seg_ = openSegment("Free", actor, "unsegmented");
            seg_stack_.pop_back();
        }
        return implicit_seg_;
    }
    static constexpr int kSegmentLater = -2;

    bool on_{false};
    int round_{0};
    int cur_turn_{-1};
    std::vector<int> seg_stack_;
    std::vector<int> roll_stack_;
    std::vector<std::pair<int, int>> act_stack_;   // (actor, target)
    std::vector<std::string> act_labels_;
    int shared_damage_{-1};                        // an area's one damage roll, for every target it hits
    std::map<int, int> pending_damage_;            // target → its latest unclaimed damage roll
    int last_attack_{-1};
    int last_closed_{-1};
    int open_check_{-1};
    int implicit_seg_{-1};
    int last_top_{-1};                             // the newest top-level segment
    int open_top_{-1};                             // the top-level segment still open (-1: none)
    std::vector<std::pair<int, std::string>> pending_sources_;

    std::vector<RecTurn> turns_;
    std::vector<RecSegment> segments_;
    std::vector<RecRoll> rolls_;
    std::vector<RecModifier> modifiers_;
    std::vector<RecReplacement> replacements_;
    std::vector<RecDamage> damage_;
    std::vector<RecEffect> effects_;

    long dice_{0};
    long orphans_{0};
    long unsegmented_{0};
    std::map<std::string, long> orphan_sites_;
    int hit_attack_{-1};                           // E20: the weapon hit being finalized
    int hit_damage_{-1};
    int hit_target_{-1};
    long unrecorded_{0};
    std::map<std::string, long> unrecorded_sites_;
};

// RAII roll scope: opens a typed roll on construction (a no-op while recording is off), closes it
// on destruction. `get()` is null while off, so `if (auto* r = scope.get()) r->total = …` is the
// zero-cost idiom at the chokepoints.
class RecRollScope {
public:
    RecRollScope(EncounterRecorder& rec, std::string_view kind, int roller, int target = -1,
                 std::string_view label = {})
        : rec_(rec), id_(rec.on() ? rec.openRoll(kind, roller, target, label) : -1) {}
    ~RecRollScope() { rec_.closeRoll(id_); }
    RecRollScope(const RecRollScope&) = delete;
    RecRollScope& operator=(const RecRollScope&) = delete;

    [[nodiscard]] RecRoll* get() noexcept { return rec_.roll(id_); }
    [[nodiscard]] int id() const noexcept { return id_; }
    // A roll whose total the caller sets (a rider's dice plus a flat part, a reroll's delta).
    void total(int value) { if (RecRoll* r = get()) { r->total = value; r->totaled = true; } }

    // Fill a finished d20 test.
    void d20(int total, int target_number, std::string_view result, bool crit = false, bool nat1 = false) {
        if (RecRoll* r = get()) {
            r->total = total;
            r->totaled = true;
            r->target_number = target_number;
            r->result = std::string(result);
            r->crit = crit;
            r->nat1 = nat1;
        }
    }
    void modifier(std::string_view name, int value) { rec_.modifierOn(id_, name, value); }
    void ability(std::string_view ab) { if (RecRoll* r = get()) r->ability = std::string(ab); }

private:
    EncounterRecorder& rec_;
    int id_;
};

// RAII weapon hit (E20): rider damage rolls inside it belong to the hit's attack roll.
class RecHitScope {
public:
    RecHitScope(EncounterRecorder& rec, int attack_roll, int damage_roll, int target)
        : rec_(rec), on_(rec.on() && attack_roll >= 0) {
        if (on_) { prev_ = rec_.hitState(); rec_.beginHit(attack_roll, damage_roll, target); }
    }
    ~RecHitScope() { if (on_) rec_.beginHit(prev_[0], prev_[1], prev_[2]); }   // a nested hit restores the outer one
    RecHitScope(const RecHitScope&) = delete;
    RecHitScope& operator=(const RecHitScope&) = delete;

private:
    EncounterRecorder& rec_;
    bool on_;
    std::array<int, 3> prev_{-1, -1, -1};
};

// RAII act: rolls opened inside it with no roller/target of their own take these.
class RecActScope {
public:
    RecActScope(EncounterRecorder& rec, int actor, int target = -1, std::string_view label = {})
        : rec_(rec), pushed_(rec.on()) {
        if (pushed_) rec_.pushAct(actor, target, label);
    }
    ~RecActScope() { if (pushed_) rec_.popAct(); }
    RecActScope(const RecActScope&) = delete;
    RecActScope& operator=(const RecActScope&) = delete;

private:
    EncounterRecorder& rec_;
    bool pushed_;
};

// Closes the recorder's current turn on scope exit (endTurn: whatever the host does between turns
// is outside any turn).
struct RecTurnCloser {
    EncounterRecorder& rec;
    ~RecTurnCloser() { rec.closeTurn(); }
};

// RAII segment scope.
class RecSegmentScope {
public:
    RecSegmentScope(EncounterRecorder& rec, std::string_view kind, int actor, std::string_view action = {})
        : rec_(rec), id_(rec.on() ? rec.openSegment(kind, actor, action) : -1) {}
    ~RecSegmentScope() { rec_.closeSegment(id_); }
    RecSegmentScope(const RecSegmentScope&) = delete;
    RecSegmentScope& operator=(const RecSegmentScope&) = delete;

    [[nodiscard]] RecSegment* get() noexcept { return rec_.segment(id_); }
    [[nodiscard]] int id() const noexcept { return id_; }

private:
    EncounterRecorder& rec_;
    int id_;
};

} // namespace rpg
