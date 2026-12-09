# Addressing open items

Plans for working through `plans/OPEN_ITEMS.md`, one header per group. Each step leaves
`./test.sh` green and gets a regression test in `tests/` (registered in
`tests/run_all_tests.py`). C++ steps need `./build.sh`; pure Python steps don't.

---

## Dungeon levels open items

Drafted 2026-12-09 from the *Found along the way* list of the closed
`DUNGEON_LEVELS_PLAN.md`, re-checked against the code the same day.

**Step 0 FROZEN 2026-12-09** (user): D1, D2, D3 agreed; DL4 includes `d20ReactorBase`;
DL5 uses the full `canSee` check.

**Status 2026-12-09: COMPLETE.** DL1–DL6 committed (`bbc9224` … `dcb2ade`), live check
confirmed by the user.

### Step 0: decisions (frozen 2026-12-09)

- **D1. One sight rule.** "A creature you can see" means: in line of sight
  (`BattleMap::hasLineOfSight`, which already honours wall cells and edge walls) **and**
  perceivable (`canPerceiveTarget`: not Blinded, target not Invisible, …). One engine
  helper, `canSee(bm, viewer, target)` = both, used everywhere below. **Agreed.**
- **D2. Protection fighting style** is new feature work, not a sight fix: out of this plan.
  **Agreed**; recorded in `memory/known_limitations.md` (Fighter — Deferred Features), to
  use D1's helper when built.
- **D3. Zones from the real route.** **Agreed.** Zones and opportunity attacks read
  `bm.lastMovePath()` (the Dijkstra route `moveAgent` took) instead of the straight line.
  Fly, jump, teleport and forced moves keep their own paths (straight line or none), since
  they really are straight.

### DL1 — Grapple and shove use footprint distance

- `combat_contested.cpp` ~L69 (grapple) and ~L658 (shove): replace the origin-to-origin
  Chebyshev with `footprintDistance(attacker.origin, attackerSize, target.origin, targetSize)`.
- **Test:** a Large attacker grapples and shoves a Medium target that touches its far side
  (origin distance 2, footprint distance 1) — accepted; a target one cell beyond — refused.

### DL2 — Jump preview matches the engine

- Factor the line trace out of `BattleMap::jumpAgent` (`battle_map.cpp` ~L849–866) into a
  const query, `canJumpTo(idx, newOrigin) const`, which `jumpAgent` then calls. Bind it as
  `can_jump_to`.
- `main.py` `_update_jump_reachable`: replace the landing-cell `is_blocked` test with
  `bm.can_jump_to(idx, cell)`, so cells behind a wall or an edge wall are no longer offered.
- **Test:** a wall cell and an edge wall between the jumper and an open landing cell —
  `can_jump_to` false, `jump_agent` refuses; an open line — both true.

### DL3 — Zones along a move follow the route taken

- `combat_movement.cpp`: at the walk call sites (~L205, ~L504) use `bm.lastMovePath()`
  instead of `getCellsAlongPath(oldOrigin, newOrigin)`. Check what ~L287 (jump) is, and keep
  the straight line there per D3.
- Opportunity attacks (~L616, marked "interim; plan §11"): same change, if the caller has the
  route; otherwise pass the route in.
- **Test:** a creature walks round a wall; a zone sits on the straight line through the wall
  but off the route — no damage; a zone on the route — damage once.

### DL4 — The sight helper, and the rules that need it

- Add `canSee` (D1) beside `canPerceiveTarget` in `combat_visibility.cpp`.
- **Beguiling Magic:** engine `combat_bard.cpp` ~L294 adds `canSee`; the GUI picker
  (`menus/features.py` ~L604) refuses an unseen target with a log line, like the range check.
- **Interception** (`canIntercept`, `combat_attack.cpp` ~L1659): `canPerceiveTarget` →
  `canSee`.
- **`d20ReactorBase`**: switch to `canSee` too, so the reactions also respect Blinded /
  Invisible (today it checks LoS only). **Agreed 2026-12-09.**
- Sweep: grep comments and `spells.json` / feature text for "you can see" / "can see within"
  and list any other distance-only check found; fix in this step or add to `OPEN_ITEMS.md`.
- **Test:** for Beguiling Magic and Interception, a target in range behind a wall → refused;
  in range and in sight → allowed; Blinded reactor → refused.

### DL5 — Item use at range needs line of sight

- `combat_resources.cpp` ~L136–140: after the distance check, require
  `canSee(user, target)` — the full D1 check (**decided 2026-12-09**).
- **Test:** healing potion at range to an ally behind a wall → invalid; a Blinded user or an
  Invisible ally → invalid; same ally in the open → valid; self-use unaffected.

### DL6 — Close-out

- Tick the items in `OPEN_ITEMS.md`; `memory/known_limitations.md` entries for any of these
  removed; one live check on `./run.sh` (jump preview round a wall, Large grapple).
  **Done 2026-12-09** — docs updated, live check confirmed by the user.

Already done, no step: generated-dungeon region units (fixed `7d46c9d`).
