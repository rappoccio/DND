# Join code per app run

**Status 2026-12-07: Step 0 frozen (D1–D7, from a grilling session). J1–J3 implemented (300/0), J4 live-checked; plan complete.**

Today the roster (join code + seats + in-memory signing key) lives in a `_session.json`
beside each loose encounter, or one per campaign. `_point_session` (`gui/main.py`)
*replaces* the roster whenever that file changes, so opening a loose map, Save As,
Generate, Blank map, or another campaign mints a new code, a new signing key, and sends
every phone back to the join card.

## Step 0 (frozen 2026-12-07)

- **D1 — The code lasts one app run.** Minted at launch, never written to disk; the next
  launch mints a new one. Table → New join code / Lock table are unchanged and are the
  only mid-run changes.
- **D2 — The roster object is created once per run.** No map or encounter change
  replaces it, so the signing key survives and phones stay connected; they get the new
  scene on the next view.
- **D3 — A campaign is the source of truth for seats.** Its `session.json` keeps seats
  (principals) and settings (autosave slots, save limit), not the join code (any old
  `join_code` key is ignored on read and dropped on write).
- **D4 — Loose files bring no seats.** Opening a loose map/encounter (Load, Save As,
  Generate, Blank, a v1 dungeon) leaves the roster alone. Their `_session.json` files are
  neither read nor written. Tokens whose `controller` names an unknown seat load as
  DM-controlled (existing A1 behavior). With no campaign open the roster is in-memory
  only.
- **D5 — Opening a campaign (or switching to another) adopts its seats** into the live
  roster, in place: code and signing key kept. Each current player seat is matched by id,
  then by display name (case-insensitive); a match makes the old id an **alias** of the
  campaign's seat, so the phone's credential keeps resolving with no rejoin. An unmatched
  seat stays seated, owning nothing (a spectator); it is written to the campaign file
  only once it controls a token.
- **D6 — Players' log** says "The DM changed the scene." (no map name) instead of
  "Everyone joins again." The DM still sees nothing new about the code: it did not change.
- **D7 — Settings** (autosave slots, save limit) come from the campaign adopted; loose
  files leave them as they are.

Out of scope: seats tied to campaign PCs ("pick your PC") — a possible follow-up.

## Steps

- **J1 — Roster.** `SessionRoster.to_dict` drops `join_code`; `from_dict` ignores it.
  New `adopt(other)`: take `other`'s settings and principals, keep code / key / revoked
  kids, alias or carry each current player seat (D5). `verify_credential` and
  `get`/ownership resolve aliases. Carried, token-less seats are omitted from `to_dict`.
- **J2 — App.** `_point_session(path)` becomes: `path is None` → no file (loose, D4);
  a new campaign path → `roster.adopt(SessionRoster.load(path))`, re-sync tokens, log D6.
  `_set_encounter_base` passes the campaign's path when a `CampaignStore` is active,
  else None. `save_session` no-ops with no path. New-dungeon-from-scene seeds the
  campaign's `session.json` from the live roster (so the seats already playing carry in).
- **J3 — Tests.** Update `test_hardening.test_another_table_names_its_join_code` (now:
  the code and credentials survive a table change), `test_session_roster` round-trip,
  and add: adopt by id / by name / unmatched spectator; loose load keeps the roster.
- **J4 — Live check** (user): phone joins, DM opens another map and another campaign,
  phone never sees the join card.
