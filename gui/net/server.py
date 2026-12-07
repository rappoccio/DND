"""The player-facing HTTP server (MULTIPLAYER_PLAN.md M4).

One `aiohttp` application on an asyncio loop of its own, on a thread of its own, inside
the pygame process. The skeleton — the thread, the single middleware point A9 requires,
and `GET /map.png` — landed in M4; `POST /join` and `GET /state` (M4c) added two routes,
one pre-auth exemption and one shared queue; `WS /live`, `GET /` and the two files beside
it are M4e's, and with them the route table the plan wrote down is complete. M4b.2 adds
`GET /events?since=` (Envelope 3), answered on the frame tick like `GET /state`. M4b.5
adds `GET /sprite?name=<basename>`: the token art, looked up on the frame tick and read here.

**The socket is the one route that authenticates itself.** A browser cannot put a header on
a WebSocket handshake (A3), so `GET /live` is pre-auth in the middleware and validates its
own first frame — sending nothing, registering nothing and building no view until it does.

**It is also the one route the pygame thread talks back to.** `GET /state` is a request that
waits for the frame tick; a push is the frame tick looking for requesters, which means this
thread has to publish *who is connected* in the direction `MapImageCache` publishes a
picture (D-M4e-4). `live_viewers()` is that snapshot and `push_views()` is the only way the
other thread may act on it — it schedules, and F5 allows it nothing else.

**`GET /state` is not a call to `build_view`.** That function reads `app.bm`, so it is a
pygame-thread reader and NN1 puts it out of this thread's reach (D-M4c-1). The route
submits a command to `net.commands.CommandQueue` and parks on the future the frame tick
resolves. This module therefore never imports `net.view` — the builder is handed in by
`net.link`, which is the half that may hold both.

**What it may touch, and why that is not NN1.** NN1 says the net thread never touches the
`CombatEngine`, the `BattleMap` or `App` — read or write. So this holds neither an `App`
nor anything reachable from the map. It holds exactly two objects, both handed to it by
the pygame thread:

  · a `SessionRoster`, which is plain Python and holds no `BattleMap` by construction —
    `TokenInfo` exists precisely so ownership can be answered off-thread (Step 0.4), and
    steps 2-5 of the request order cannot be answered anywhere else;
  · a `MapImageCache`, which is explicitly the handoff: the frame tick publishes an
    immutable snapshot and the net thread renders from it, holding no lock across the
    encode.

Named honestly: the roster is mutated on the pygame thread (`sync_tokens`,
`add_principal`) while this thread reads it — and, since M4c, `POST /join` mutates it from
*here* as well, because a join that needed the frame tick would be a join that hangs
behind whichever modal the DM has open. No read can tear: these are dict and dataclass
reads under the GIL, not C++ invariants mid-mutation, which is the distinction NN1's
tightening draws, and `sync_tokens` rebinds `_tokens` rather than mutating it, so a
concurrent `_rebuild_ownership()` here iterates a dict nothing will touch again.

One cost, liveness and not safety: a request can see a **stale ownership answer** for the
one frame between a `Controller ▸` reassignment and the next `sync_tokens`, the same window
the DM's own screen has. The race this paragraph used to name (a DM seating a principal by
hand in the same instant as a join, which could 500 the join) is closed: since M7 the
roster holds a lock around every read and write of its tables (D-M7-2).

**F6, tested rather than assumed**: `web.run_app` installs signal handlers and dies off the
main thread with `set_wakeup_fd only works in main thread of the main interpreter`. The
runner form is not a style preference (D-M4-5).

`aiohttp` is imported at module scope on purpose, so `main.py`'s guarded import either
gets a working server or gets `ImportError` and says so once (D1/F7). There is no
half-initialized middle state.
"""

from __future__ import annotations

import asyncio
import collections
import dataclasses
import hashlib
import json
import os
import socket
import threading
import time

from aiohttp import web

from .roster import PROTOCOL_VERSION, Action

# D2: the player port, and the only one that ever faces the LAN. 6080 is the DM console
# and is bound to loopback in run.sh / interactive.sh (S2, A10) — these are two trust
# domains and the port numbers are where that becomes a fact.
PLAYER_PORT = 6081
PLAYER_HOST = "0.0.0.0"       # A6/A7: listens plain on the LAN; TLS is a proxy's job

# D-M4c-2: F1's number. A wedged frame loop becomes a visible failed request rather than
# a silent stall, which F1 recorded as strictly the better of the two.
STATE_TIMEOUT_S = 5.0

# D-M4c-5. The join code is 6 characters of a 31-symbol alphabet — 887,503,681 of them.
# Unthrottled, an attacker already on the LAN at 100 req/s has an even chance inside 51
# days, which is a long weekend rather than a lifetime. At 10 failures a minute it is 168
# years. A SUCCESSFUL join does not count, so a table typing the code correctly never
# meets this and one player fat-fingering it cannot lock out another.
JOIN_FAILURE_LIMIT = 10
JOIN_FAILURE_WINDOW_S = 60.0

# A3's ~5 s, for the one window where a connected socket has proved nothing. Patched down
# by the suite the way `STATE_TIMEOUT_S` is, and asserted at this value there so the patch
# cannot hide a changed freeze.
LIVE_AUTH_TIMEOUT_S = 5.0

# A frame arriving on this socket is an auth envelope (~200 bytes) and, from M5, one submit.
# aiohttp's default cap is 4 MB — on a route that is reachable *before* a credential exists,
# which makes it 4 MB an unauthenticated peer can ask the net loop to assemble. 64 KB is
# three orders of magnitude above anything the protocol defines.
LIVE_MAX_MSG_BYTES = 64 * 1024

# aiohttp pings on this interval and closes a socket that stops answering. A phone that
# walks out of range otherwise sits in the connection table forever — and D-M4e-4 makes that
# cost real, because the frame tick builds a view per connected socket whether or not
# anything is still on the other end of it.
LIVE_HEARTBEAT_S = 20.0

# One close code for every authentication failure on the socket, for the same reason
# `_auth_error` has one shape: a forged credential, a malformed first frame and a client
# that never speaks are one answer on the wire and three lines in A9's counter. 4401 is in
# the 4000-4999 range RFC 6455 leaves to the application.
WS_CLOSE_UNAUTHENTICATED = 4401
WS_CLOSE_GOING_AWAY = 1001          # the server is stopping, not the client's fault

# D-M7-3's close codes. Each says something the client acts on differently, so unlike the
# one auth-failure code they are distinct: a newer screen took this seat's slot (stop
# reconnecting), the DM removed the seat (show it), the table is full (retry later), and a
# client broke the frame-rate rule (a bug or an attack; reconnecting is allowed).
WS_CLOSE_REPLACED = 4408
WS_CLOSE_REMOVED = 4403
WS_CLOSE_TRY_LATER = 1013
WS_CLOSE_POLICY = 1008

# D-M7-3, the limits. Each sits well above what the real client does, so a table never
# meets one, and each bounds work the net loop or the frame tick would otherwise do on a
# client's say-so (F-M7-5).
#
# Sockets: the frame tick builds a view per socket 4 times a second, so the socket count
# is frame-tick load. Four per principal covers a phone, a tablet and a reload's ghost
# socket still waiting out its heartbeat. A fifth evicts the oldest.
LIVE_MAX_PER_PRINCIPAL = 4
LIVE_MAX_SOCKETS = 64
# Sockets that connected and have not yet sent their first frame. Each holds the loop's
# attention for up to `LIVE_AUTH_TIMEOUT_S`, and nothing has been proved about any of them.
LIVE_MAX_PENDING = 16
# Frames in: a bucket per socket. The client sends one auth frame, then one submit per
# answer, so 40 in a burst and 10 a second sustained is an order of magnitude of headroom.
LIVE_FRAME_BURST = 40
LIVE_FRAME_RATE = 10.0
# Submits in flight per socket. The client waits for each ack before it sends the next.
LIVE_MAX_SUBMITS = 2
# Frame-tick requests (`GET /state`, `/events`, `/sprite`) outstanding per principal.
TICK_MAX_PER_PRINCIPAL = 4

# D-M4c-3. Exact `(method, path)` pairs, matched against the *registered* route rather
# than the requested string — never a prefix and never a path alone. `GET /join` is not a
# member, and a prefix is how `/join/../state` becomes one.
PRE_AUTH_ROUTES = frozenset({
    ("POST", "/join"),
    # D-M4e-1: the client's three files, as three exact pairs. **Never `add_static`** — a
    # prefix resource's `canonical` IS the prefix, so one membership test against it would
    # exempt the whole subtree. That is D-M4c-3's "never a prefix" arriving through the
    # router rather than through a URL, which is the more dangerous of the two because no
    # request has to look strange for it to happen. Adding a file to the client means adding
    # a line here, and the friction is the feature.
    ("GET", "/"),
    ("GET", "/app.js"),
    ("GET", "/app.css"),
    # A3: the browser `WebSocket` API cannot set a handshake header, so the socket connects
    # unauthenticated and its first frame carries the credential. The exemption suppresses
    # the 401 and **nothing else** — `_live` sends nothing, registers nothing and builds no
    # view until that frame verifies, and the `Origin` check still runs in front of it,
    # which matters more here than anywhere: a browser does not apply same-origin to a
    # WebSocket by itself.
    ("GET", "/live"),
})

# Deliberately **not** in that set: `("HEAD", "/")`. `add_get` registers HEAD on the same
# resource, whose `canonical` is the same path, so a `HEAD /` is a second method on an
# exempt path and answers 401. That is the pair being a pair, observable on the real route
# table rather than only in a test's subclass — and the error leans the safe way, since
# nothing in the client HEADs anything.

# The client, as three files this module names literally. There is no path parameter in any
# of the three routes, so there is no traversal surface to defend: `..` cannot be smuggled
# through a name that is a constant in this file.
_STATIC_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "static")


# ── Origin (A6, D-M4-6) ─────────────────────────────────────────────────────

def _origin_host(origin: str) -> str | None:
    """The ``host:port`` inside an ``Origin``, or None if it is not one.

    Compared against the request's own ``Host``, never against a configured list: a phone
    at the table sends ``Origin: http://<lan-ip>:6081`` and the address varies with the
    network, so an allowlist is a thing that cannot be written down correctly in advance.
    """
    if not origin or origin == "null":
        return None
    scheme, sep, rest = origin.partition("://")
    if not sep or "/" in rest or not rest:
        return None                          # not an origin; treat as absent-and-hostile
    return rest


def _is_pre_auth(request) -> bool:
    """Is this request for one of the routes that runs without a credential (D-M4c-3)?

    Matched against the **registered** route's canonical path, not against
    `request.path`: the router has already decided which handler this is, so asking it
    cannot be fooled by anything a client can put in a URL. An unmatched path resolves to
    a `SystemRoute` with no resource and is therefore never exempt — which also means an
    unknown path still answers 401 rather than 404 to an anonymous caller, and that is the
    pre-existing behaviour, kept.
    """
    resource = getattr(request.match_info.route, "resource", None)
    canonical = getattr(resource, "canonical", None)
    return canonical is not None and (request.method, canonical) in PRE_AUTH_ROUTES


def _same_origin(request) -> bool:
    """D-M4-6, in full: present ⇒ must match `Host`; absent ⇒ allow.

    Absent is allowed because native clients and `curl` send none and a strict deny breaks
    the tooling. That is safe *because* A3 forbids cookies — a credential is a bearer token
    a cross-origin page can neither read nor cause to be sent, so this is defense in depth
    and never the primary CSRF defense.
    """
    origin = request.headers.get("Origin")
    if origin is None:
        return True
    host = request.headers.get("Host")
    return bool(host) and _origin_host(origin) == host


# ── Rate limiting (A9's first implementation, D-M4c-5; D-M7-3) ───────────────

class _AuthLimiter:
    """Failed authentications per source address, in a rolling window.

    `POST /join` is the one route with nothing in front of it, so it is where A9's owed
    rate limiting comes due. Scoped to *failures* because the thing being rationed is
    guesses at the join code, not joining. Since M7 (D-M7-3) a `/live` first frame that
    fails counts against the same bucket: it is a guess at a credential, and before M7 it
    was the one guess that cost nothing.

    `request.remote` is the peer address and **`X-Forwarded-For` is never consulted**:
    A6/A7 put any proxy outside this process, and trusting a header the client writes
    converts this from a per-attacker bucket into a per-attacker-per-forged-header one.
    The documented consequence is that behind a reverse proxy this degrades to a single
    global bucket. M7 revisits it; M4c states it.

    No lock: every caller is a handler on the one net loop.
    """

    def __init__(self, limit: int = JOIN_FAILURE_LIMIT,
                 window: float = JOIN_FAILURE_WINDOW_S) -> None:
        self._limit = limit
        self._window = window
        self._failures: dict[str, collections.deque] = {}

    def allowed(self, addr: str, now: float | None = None) -> bool:
        now = time.monotonic() if now is None else now
        self._prune(now)
        return len(self._failures.get(addr, ())) < self._limit

    def record_failure(self, addr: str, now: float | None = None) -> None:
        now = time.monotonic() if now is None else now
        self._failures.setdefault(addr, collections.deque()).append(now)
        self._prune(now)

    def _prune(self, now: float) -> None:
        """Drop expired hits, and the addresses left with none.

        Pruning every address rather than only the one being asked about is what bounds
        the dict to *currently failing* addresses — otherwise a scan from a rotating
        source leaves an entry per address it ever used.
        """
        cutoff = now - self._window
        for addr in list(self._failures):
            hits = self._failures[addr]
            while hits and hits[0] <= cutoff:
                hits.popleft()
            if not hits:
                del self._failures[addr]


# ── The connected sockets (D-M4e-4) ─────────────────────────────────────────

@dataclasses.dataclass(frozen=True)
class LiveViewer:
    """One entry in the snapshot the frame tick reads: who is listening, and as whom.

    Immutable, and carrying **no socket**. The pygame thread is allowed to learn that a
    viewer exists so it can build that viewer's view; it is not handed the object it is
    forbidden to send on (F5). `id` is how it names the connection back — an opaque string
    the net loop resolves, so a stale id is a lookup that misses rather than a reference to
    a socket that has gone.

    The credential rides because A5's revocation check has to keep running on a connection
    that is one request an hour long, and `push_cycle` is the only tick that happens.

    `sent_seq` is the `view.seq` of the last send that succeeded, or ``None`` before one
    has (M4b.2, B-3). The frame tick `ack`s the socket's event cursor from it, which is
    the only way that cursor moves.
    """
    id: str
    principal: object
    credential: str
    sent_seq: int | None = None


@dataclasses.dataclass
class _LiveConn:
    """A connected socket, owned entirely by the net loop. Never crosses the seam.

    `send_lock` serializes the two kinds of outbound traffic since M5a: pushes, which are
    dropped while one is in flight, and `submit_ack`s, which are never dropped and wait
    their turn. Frames on one socket must not interleave, and `in_flight` alone only
    governed pushes.
    """
    id: str
    ws: object
    principal: object
    credential: str
    in_flight: bool = False
    sent_seq: int | None = None
    send_lock: asyncio.Lock = dataclasses.field(default_factory=asyncio.Lock)
    tasks: set = dataclasses.field(default_factory=set)
    # D-M7-3: the inbound frame bucket, and the submits this socket has in flight.
    tokens: float = float(LIVE_FRAME_BURST)
    refilled: float = dataclasses.field(default_factory=time.monotonic)
    submits: int = 0

    def take_frame(self, now: float | None = None) -> bool:
        """Spend one token on an inbound frame. False when the bucket is empty."""
        now = time.monotonic() if now is None else now
        self.tokens = min(float(LIVE_FRAME_BURST),
                          self.tokens + (now - self.refilled) * LIVE_FRAME_RATE)
        self.refilled = now
        if self.tokens < 1.0:
            return False
        self.tokens -= 1.0
        return True


class _LiveConnections:
    """The sockets, and the immutable snapshot of them the frame tick reads (D-M4e-4).

    Every mutation happens on the net loop — `_live` adds and removes, `_send` flips
    `in_flight` — so this holds no lock, for the same reason `_JoinLimiter` holds none.
    What crosses to the pygame thread is a **tuple, republished whole on every change**,
    which is the decision `MapImageCache` already made in the other direction. A lock over
    the connection table would be a lock the frame loop waits on while the net loop is
    inside a send.

    A connection with a send outstanding is left **out** of the snapshot, so the frame tick
    does not pay to build a view for a client that will not receive it. That is an economy,
    not the guarantee: "never two in flight" is enforced in `_send`, on the loop that owns
    the flag, because a snapshot read and a schedule are two operations with 250 ms of
    someone else's timing between them.
    """

    def __init__(self) -> None:
        self._conns: dict[str, _LiveConn] = {}
        self._snapshot: tuple[LiveViewer, ...] = ()
        self._ids: frozenset[str] = frozenset()
        self.connected = 0          # cumulative; the suite reads it, the routes never do

    # ── The net loop's half ─────────────────────────────────────────────────

    def add(self, ws, principal, credential) -> _LiveConn:
        self.connected += 1
        conn = _LiveConn(id=f"live-{self.connected}", ws=ws, principal=principal,
                         credential=credential)
        self._conns[conn.id] = conn
        self.republish()
        return conn

    def remove(self, conn: _LiveConn) -> None:
        self._conns.pop(conn.id, None)
        self.republish()

    def get(self, conn_id: str) -> _LiveConn | None:
        return self._conns.get(conn_id)

    def all(self) -> tuple[_LiveConn, ...]:
        return tuple(self._conns.values())

    def of(self, principal_id: str) -> list[_LiveConn]:
        """This principal's sockets, oldest first (the dict keeps connection order)."""
        return [c for c in self._conns.values() if c.principal.id == principal_id]

    def __len__(self) -> int:
        return len(self._conns)

    def republish(self) -> None:
        """Rebuild the published tuple, and the id set. One store of one immutable object
        each.

        The id set names every connection, in flight or not (M4b.2). The frame tick
        detaches an event cursor only for an id missing from it: a socket mid-send is still
        connected, and its cursor is what lets the next cycle re-send what it may be losing.
        """
        self._snapshot = tuple(LiveViewer(c.id, c.principal, c.credential, c.sent_seq)
                               for c in self._conns.values() if not c.in_flight)
        self._ids = frozenset(self._conns)

    # ── The pygame thread's half: one attribute read ─────────────────────────

    @property
    def snapshot(self) -> tuple[LiveViewer, ...]:
        return self._snapshot

    @property
    def ids(self) -> frozenset[str]:
        return self._ids


# ── The server ──────────────────────────────────────────────────────────────

class PlayerServer:
    """The thread, the middleware, and M4's routes.

    Built and started by the pygame thread; every attribute it then reads is either
    immutable or swapped whole (`set_roster`), because a partially-updated reference is
    the one thing a bare attribute read cannot survive.
    """

    def __init__(self, roster, map_images, commands, build_view, *,
                 submits=None, handle_submit=None, build_live=None, events_since=None,
                 sprite_for=None,
                 host: str = PLAYER_HOST, port: int = PLAYER_PORT) -> None:
        """`commands` and `build_view` are the seam, and both are handed in (D-M4c-1).

        `build_view` is injected rather than imported because `net.view` imports the C++
        extension — importing it here would make the net thread's module require the thing
        NN1 forbids it to touch, which is a contradiction worth not writing down. `net.link`
        supplies it; that module holds a live `App` already and is the half allowed to.
        """
        self._roster = roster
        self._images = map_images
        self._commands = commands
        self._build_view = build_view
        # M5a, handed in by `net.link` for the same reason `build_view` is. `submits` is a
        # second `CommandQueue` that only the frame loop drains (see `net.submit`), and
        # `build_live` returns the frames a socket is sent per cycle: its view, then the
        # prompt it may answer, if there is one. A server built without them, as the
        # older suites build it, pushes views only and refuses every submit as `protocol`.
        self._submits = submits
        self._handle_submit = handle_submit
        self._build_live = build_live or (lambda app, viewer: [build_view(app, viewer)])
        # M4b.2, handed in the same way: `GET /events?since=`'s answer, built on the frame
        # tick because the event stream lives there. Without one, every `since` gets a
        # fresh view, which is the resync answer and therefore always a correct one.
        self._events_since = events_since or (lambda app, viewer, since:
                                              build_view(app, viewer))
        # M4b.5, handed in the same way: `sprite_for(app, viewer, basename)` is the file a
        # sprite this viewer's view carries, or None. It reads the map, so it runs on the
        # frame tick. Without one, every sprite is a 404 — the client draws its letter.
        self._sprite_for = sprite_for or (lambda app, viewer, basename: None)
        self._auth_limiter = _AuthLimiter()
        self._live_conns = _LiveConnections()
        # D-M7-3's counters. Both live on the net loop only, like the limiter: sockets
        # waiting on their first frame, and frame-tick requests outstanding per principal.
        self._pending_auth = 0
        self._tick_requests: dict[str, int] = {}
        # D-M7-4's hook, installed by `net.link`: ``audit(text, dm_only=, principal=)``
        # records one line in the session log (`SessionLog.add`). Called on the net
        # thread; the log is thread-safe.
        self.audit = None
        self._host = host
        self._port = port
        self._loop: asyncio.AbstractEventLoop | None = None
        self._thread: threading.Thread | None = None
        self._runner: web.AppRunner | None = None
        self._ready = threading.Event()
        self._error: BaseException | None = None
        self.denials = 0          # A9's audit log, in the form M4 actually needs: a count

    # ── Lifecycle ───────────────────────────────────────────────────────────

    def start(self, timeout: float = 5.0) -> None:
        """Start the thread and block until the socket is accepting, or raise.

        Blocking is deliberate: the frozen user procedure prints the URL at startup, and a
        URL printed before the bind is a URL that may never work. Five seconds is a bind,
        not a network round trip.
        """
        if self._thread is not None:
            return
        self._thread = threading.Thread(target=self._serve, name="player-server",
                                        daemon=True)
        self._thread.start()
        if not self._ready.wait(timeout):
            raise RuntimeError(f"player server did not bind {self._host}:{self._port}")
        if self._error is not None:
            raise self._error

    def stop(self, timeout: float = 5.0) -> None:
        """Stop accepting and join the thread. Safe to call twice, and on a failed start."""
        loop, thread = self._loop, self._thread
        self._thread = None
        if loop is not None:
            loop.call_soon_threadsafe(loop.stop)
        if thread is not None:
            thread.join(timeout)
        self._loop = None

    def set_roster(self, roster) -> None:
        """Re-point at another roster. The app makes one per run and changes table by
        `SessionRoster.adopt` (JOIN_CODE_PLAN D2), so this is for tests and start-up.
        One attribute store, which is atomic."""
        self._roster = roster

    def refresh_principals(self) -> None:
        """After the roster adopted a campaign's seats, from the pygame thread: re-resolve
        every socket's principal through its credential, so a seat matched by name
        (JOIN_CODE_PLAN D5) is the one the socket acts as. Scheduled on the net loop,
        which owns the connections."""
        loop = self._loop
        if loop is None:
            return
        try:
            loop.call_soon_threadsafe(self._refresh_principals)
        except RuntimeError:
            pass

    def _refresh_principals(self) -> None:
        for conn in self._live_conns.all():
            principal = self._roster.verify_credential(conn.credential)
            if principal is not None:
                conn.principal = principal
        self._live_conns.republish()

    @property
    def port(self) -> int:
        return self._port

    @property
    def url(self) -> str:
        """The address to read out at the table (user procedure, step 2)."""
        return f"http://{_lan_ip()}:{self._port}/"

    def _serve(self) -> None:
        loop = asyncio.new_event_loop()
        asyncio.set_event_loop(loop)
        self._loop = loop
        runner = None
        try:
            runner = web.AppRunner(self._build(), access_log=None)
            loop.run_until_complete(runner.setup())
            site = web.TCPSite(runner, self._host, self._port)
            loop.run_until_complete(site.start())
            self._runner = runner
        except BaseException as exc:          # a taken port is the realistic one
            self._error = exc
            self._ready.set()
            loop.close()
            self._loop = None
            return
        self._ready.set()
        try:
            loop.run_forever()                # F6/D-M4-5: never web.run_app
        finally:
            try:
                loop.run_until_complete(runner.cleanup())
            finally:
                loop.close()

    # ── The one middleware point (A9) ───────────────────────────────────────

    def _build(self) -> web.Application:
        app = web.Application(middlewares=[self._authenticate])
        # The client first, because the route table is the order a player meets it in.
        app.router.add_get("/", self._index)
        app.router.add_get("/app.js", self._app_js)
        app.router.add_get("/app.css", self._app_css)
        app.router.add_get("/map.png", self._map_png)
        app.router.add_post("/join", self._join)
        app.router.add_get("/state", self._state)
        app.router.add_get("/events", self._events)
        app.router.add_get("/sprite", self._sprite)
        app.router.add_get("/live", self._live)
        # `stop()` stops the loop and then runs `runner.cleanup()`, which fires this.
        # Without it a player's browser holds a half-open socket to a process that has gone.
        app.on_shutdown.append(self._close_live)
        return app

    @web.middleware
    async def _authenticate(self, request, handler):
        """Steps 1-5 of the frozen request order (A6 → A5 → A3), for every route alike.

        Step 6 — `authorize()` — is the only step a route parameterizes, so it is not here.
        M8 replaces steps 2-5 inside this one function and touches nothing else.

        `POST /join` is the one pre-auth route (it is what *mints* a credential), and its
        exemption is narrower than skipping this function (D-M4c-3): **it suppresses the
        401 and nothing else.** The `Origin` check still runs, because a cross-origin page
        that can mint principals is a defacement vector even though A3 stops it reading the
        response. And `verify_credential` still runs, because its answer *is* D-M4-4's step
        1 — "a live, unrevoked credential re-attaches to its own principal" is exactly what
        a successful verification of this request's own header says. So an exempt route
        reads `request["principal"]` where `None` means *not authenticated* rather than
        *denied*, and it may not call `_authorize()`; `authorize()` enforces the other half
        by denying a `None` principal everything, without exception.
        """
        if not _same_origin(request):
            self.denials += 1
            return web.Response(status=403, text="origin")

        credential = ""
        header = request.headers.get("Authorization", "")
        scheme, _, rest = header.partition(" ")
        if scheme.lower() == "bearer":
            credential = rest.strip()

        # verify_credential is steps 3, 4 and 5 in one call — signature, expiry, the
        # revocation list (A5, which runs even while empty), then the principal id. It
        # returns None on any of them, and the caller never learns which.
        principal = self._roster.verify_credential(credential) if credential else None
        if principal is None and not _is_pre_auth(request):
            self.denials += 1
            return web.Response(status=401, text="unauthenticated",
                                headers={"WWW-Authenticate": "Bearer"})

        request["principal"] = principal
        return await handler(request)

    def _audit(self, text: str, dm_only: bool = True, principal: str | None = None) -> None:
        """One line in the session log (D-M7-4), when one is installed. DM-only unless
        said otherwise, since most of what the server has to say is a refusal. Never
        raises: the log must not cost a request its answer."""
        hook = self.audit
        if hook is None:
            return
        try:
            hook(text, dm_only=dm_only, principal=principal)
        except Exception:
            pass

    def _auth_failed(self, addr: str, what: str) -> None:
        """A failed authentication from ``addr``: A9's counter, the address's bucket, and a
        DM-only log line. The first failure that fills the bucket says so once, which
        bounds the log to the limiter's own rate (D-M7-4)."""
        self.denials += 1
        self._auth_limiter.record_failure(addr)
        self._audit(f"Refused {what} from {addr}.")
        if not self._auth_limiter.allowed(addr):
            self._audit(f"Throttled {addr}: {JOIN_FAILURE_LIMIT} failed attempts in "
                        f"{int(JOIN_FAILURE_WINDOW_S)} s.")

    async def _on_frame_tick(self, request, fn):
        """Run ``fn(app)`` on the frame tick for this request's principal, under D-M7-3's
        per-principal cap. Returns ``(result, None)``, or ``(None, response)`` when the
        answer is a status instead.

        The cap is counted on the net loop, which is the only thread that touches it, so it
        needs no lock. A request over the cap is refused before it queues anything: the
        point is that the frame tick never sees it.
        """
        pid = request["principal"].id
        if self._tick_requests.get(pid, 0) >= TICK_MAX_PER_PRINCIPAL:
            self.denials += 1
            return None, web.Response(status=429, text="busy", headers={"Retry-After": "1"})
        self._tick_requests[pid] = self._tick_requests.get(pid, 0) + 1
        try:
            return await asyncio.wait_for(self._commands.submit(fn), STATE_TIMEOUT_S), None
        except asyncio.TimeoutError:
            return None, web.Response(status=503, text="timeout",
                                      headers={"Retry-After": "1"})
        except PermissionError:
            self.denials += 1
            return None, web.Response(status=403, text="forbidden")
        finally:
            left = self._tick_requests[pid] - 1
            if left:
                self._tick_requests[pid] = left
            else:
                del self._tick_requests[pid]

    def _authorize(self, request, action: Action, target=None) -> bool:
        """NN6's chokepoint, reached through the one helper so no route grows its own."""
        ok = self._roster.authorize(request["principal"], action, target)
        if not ok:
            self.denials += 1
        return ok

    # ── GET /map.png (D-M4-1) ───────────────────────────────────────────────

    async def _map_png(self, request):
        """The page image cropped to its grid, masked for a player and unmasked for the DM.

        Which of the two is a **policy** question, so it is asked of `authorize()` and not
        of `Role`: `VIEW_DM_CHANNEL` is the entitlement whose description is literally
        "whole map" (A8 — no `if viewer == "dm"` branches anywhere).

        `?v=` is not read. The cache always serves the newest published mask, which can
        only ever reveal cells the party has already earned; honouring an older `?v=` would
        mean retaining every mask a client might still be holding, to show it *more* fog
        than it is entitled to. So the query string is a cache-buster for the client's
        benefit, and the **ETag is the key actually served** — which is what makes a
        conditional request correct even when the two disagree.
        """
        if not self._authorize(request, Action.VIEW_SESSION):
            return web.Response(status=403, text="forbidden")
        is_dm = self._authorize(request, Action.VIEW_DM_CHANNEL)

        # Up to 95 ms of PNG encode on the largest page in the tree. Off the loop, or one
        # player's fetch stalls every other player's socket — and, from M4b, the pushes.
        got = await asyncio.get_running_loop().run_in_executor(
            None, self._images.png, is_dm)
        if got is None:
            # Nothing published: no page loaded, or the frame tick has not run a push
            # cycle yet. A 404 is the honest answer and the client retries on its next view.
            return web.Response(status=404, text="no page published")

        key, data = got
        etag = f'"{key}"'
        if _etag_matches(request.headers.get("If-None-Match"), etag):
            # The whole point of the 3 s key lag: a re-key costs a player 0.8-2.5 MB, and
            # between re-keys this is what they pay instead.
            return web.Response(status=304, headers={"ETag": etag,
                                                     "Cache-Control": _CACHE_CONTROL})
        return web.Response(body=data, content_type="image/png",
                            headers={"ETag": etag, "Cache-Control": _CACHE_CONTROL})

    # ── POST /join (Envelope 1, D-M4-4 as amended, D-M4c-3/4/5) ─────────────

    async def _join(self, request):
        """The one pre-auth route: a join code in, a bearer credential out (A3).

        Never a cookie, and never an identity — the code is an *invite* that mints a
        credential, which is why one table-wide code is safe (A2): each join resolves to a
        distinct principal and the DM can reassign every seat (NN4).
        """
        try:
            body = await request.json()
        except Exception:
            return _auth_error(400, "protocol")
        if (not isinstance(body, dict) or body.get("v") != PROTOCOL_VERSION
                or body.get("t") != "auth"):
            return _auth_error(400, "protocol")

        # The address, before the code is even looked at: a guesser must not be able to
        # spend a bucket-free attempt by sending a malformed body, and a well-formed one
        # must not be cheaper than a wrong code.
        addr = request.remote or "?"
        if not self._auth_limiter.allowed(addr):
            self.denials += 1
            return _auth_error(429, "denied")

        roster = self._roster
        if not roster.check_join_code(str(body.get("join_code") or "")):
            self._auth_failed(addr, "a join with a wrong code")
            return _auth_error(403, "denied")

        before = {p.id for p in roster.players()}
        principal = self._claim_seat(roster, request["principal"], body)
        credential = roster.mint_credential(principal.id)
        if credential is None:
            # The seat went away between the match and the mint — the DM unseated them in
            # that window. Indistinguishable from a bad code on the wire, deliberately.
            return _auth_error(403, "denied")
        self._audit(f"{principal.display_name} "
                    + ("took back their seat." if principal.id in before
                       else "joined the table."),
                    dm_only=False, principal=principal.id)

        return web.json_response(status=202, data={
            "v": PROTOCOL_VERSION,
            "t": "auth",
            "ok": True,
            "credential": credential,
            "principal": {"id": principal.id,
                          "display_name": principal.display_name,
                          # A label the client picks a layout with, never a permission —
                          # Envelope 1 says so, and every real decision was already made
                          # server-side by authorize(). Serialized, never branched on (A8).
                          "role": principal.role.value},
            # Answerable here rather than on the frame tick precisely because `TokenInfo`
            # exists so ownership can be (Step 0.4). A seated player owning zero tokens is
            # a spectator, which is legal and is what `false` means.
            "seated": bool(roster.controlled_by(principal.id)),
            # Still 0 since M4b.2. The stream lives on the frame tick (NN1) and this answer
            # does not wait for one; the client's `seq` comes from its first `view`.
            "server_seq": 0,
        }, headers={"Cache-Control": "no-store"})

    def _claim_seat(self, roster, authenticated, body):
        """D-M4-4, as amended 2026-09-24. The order is the whole decision.

        1. A live credential re-attaches to **its own principal**. Names are not consulted,
           and neither is the body: this is the holder proving which seat is theirs.
        2. An explicit `principal_id` claims that seat — R3's case, where the process
           restarted and took every credential with it — but only if it names an existing
           **player**. The DM's seat is not claimable with a join code: R2 accepts that a
           code-holder can claim to be Kira, not that they can become the DM.
        3. Otherwise `display_name`, case-insensitively, against player principals.
        4. Otherwise a new seat.

        An id that names nothing falls through to 3 rather than failing, because an error
        distinguishing "no such seat" from "not your seat" is an oracle for which ids
        exist, and Step 0.5's `error` set is closed for exactly that reason.

        **Nothing here renames anything it matches** (D-M4c-4). Accepting the body's
        `display_name` as an update is the obvious implementation, and through path 2 it
        hands anyone holding the join code the ability to relabel a seat they otherwise
        never touched. Renaming is the DM's (NN4). `display_name` is a matching hint, which
        is all "never a key" (`roster.py:73`) has ever allowed it to be.

        `Role` is never read here: `players()` is the roster answering the same question
        through its own vocabulary, which is what A8 asks for.
        """
        if authenticated is not None:
            return authenticated                                        # 1

        players = {p.id: p for p in roster.players()}

        wanted = str(body.get("principal_id") or "").strip()
        if wanted in players:
            return players[wanted]                                      # 2

        name = str(body.get("display_name") or "").strip()
        if name:
            folded = name.casefold()
            for player in players.values():
                if player.display_name.casefold() == folded:
                    return player                                       # 3

        # An empty name is the roster's fallback to make, not this route's: it substitutes
        # the opaque id, so the DM sees an unnamed seat rather than a second "Player".
        return roster.add_principal(name)                               # 4

    # ── GET /state (Envelope 2, D-M4c-1 / D-M4c-2) ──────────────────────────

    async def _state(self, request):
        """The caller's whole view, built on the frame tick because it has to be.

        `build_view` reads the `BattleMap`, so NN1 forbids this thread from calling it.
        The command runs on the pygame thread and hands back a dict it built fresh; the
        JSON encoding happens here, which is the same division `GET /map.png` makes when
        it runs the PNG encode in an executor. The frame tick pays for the projection and
        never for the transport.
        """
        if not self._authorize(request, Action.VIEW_SESSION):
            return web.Response(status=403, text="forbidden")
        viewer = request["principal"]
        # A timeout is a 503: the frame loop is not pumping. Since M4d that is no longer a
        # DM reading a dialog — the six modals pump — but generation work still blocks it,
        # and D-M4d-3 says why nothing pumps through a terrain carve: a command reads
        # `app.bm` while the carve is rewriting it. F1: a hung request is strictly better
        # than a silent stall, and this is the bounded form of it. Envelope 2 has no error
        # shape and is not given one. A `PermissionError` from `build_view` is a 403: a seat
        # pulled between the middleware and the pump, which is a flow once there are two
        # threads. Both answers come from `_on_frame_tick`.
        view, refused = await self._on_frame_tick(
            request, lambda app: self._build_view(app, viewer))
        if refused is not None:
            return refused

        # A view is per-viewer live state that changes every tick. The conditional-request
        # machinery `GET /map.png` earned is exactly wrong here, where nothing repeats.
        return web.json_response(view, headers={"Cache-Control": "no-store"})

    # ── GET /events?since= (Envelope 3, M4b.2 / B-3) ────────────────────────

    async def _events(self, request):
        """The caller's events after ``since``, or a fresh `view` when the ring cannot say.

        Answered on the frame tick, as `GET /state` is: the stream is pygame-thread state,
        and this thread is handed frames, never the stream (NN1). The two answers differ
        by `t`. An `events` frame continues from ``since``, and a `view` replaces the board
        and restarts at its `seq` (the M6 resync contract).

        A ``since`` that is not an integer is `400 protocol`, the closed set's answer for a
        malformed request. A well-formed one that is merely out of range is a `view`, so
        the route says nothing about how far the stream has run past it.
        """
        if not self._authorize(request, Action.VIEW_SESSION):
            return web.Response(status=403, text="forbidden")
        try:
            since = int(request.query["since"])
        except (KeyError, ValueError):
            return web.Response(status=400, text="protocol")
        viewer = request["principal"]
        answer = self._events_since

        frame, refused = await self._on_frame_tick(
            request, lambda app: answer(app, viewer, since))
        if refused is not None:
            return refused
        return web.json_response(frame, headers={"Cache-Control": "no-store"})

    # ── GET /sprite?name=<basename> (M4b.5, B-8) ────────────────────────────

    async def _sprite(self, request):
        """One token's art, for a viewer whose view carries it, and a 404 for anything else.

        Authenticated like `GET /map.png`. Which names a viewer may fetch is a question
        about the map — is some agent this viewer can see wearing it? — so it is answered
        on the frame tick by `sprite_for`, and only the file read happens here, off the
        loop. A name outside the view is 404 rather than 403, so the route does not say
        whether the file exists: it cannot be used to list the bestiary.

        The name is a query parameter and not a path segment (`/sprite/<basename>` in
        Step 0) because the route table holds plain resources only: `test_live` pins that
        no resource matches more than one path, and a `{basename}` resource would.

        Cacheable with an ETag over the bytes, `GET /map.png`'s way. The art behind a name
        does not change in play, so a client pays for it once.
        """
        if not self._authorize(request, Action.VIEW_SESSION):
            return web.Response(status=403, text="forbidden")
        viewer = request["principal"]
        basename = request.query.get("name", "")
        lookup = self._sprite_for

        path, refused = await self._on_frame_tick(
            request, lambda app: lookup(app, viewer, basename))
        if refused is not None:
            return refused
        if not path:
            return web.Response(status=404, text="no such sprite")

        try:
            data = await asyncio.get_running_loop().run_in_executor(None, _read_file, path)
        except OSError:
            return web.Response(status=404, text="no such sprite")
        etag = f'"{hashlib.sha256(data).hexdigest()[:32]}"'
        if _etag_matches(request.headers.get("If-None-Match"), etag):
            return web.Response(status=304, headers={"ETag": etag,
                                                     "Cache-Control": _CACHE_CONTROL})
        return web.Response(body=data, content_type=_SPRITE_TYPES.get(
                                os.path.splitext(path)[1].lower(), "application/octet-stream"),
                            headers={"ETag": etag, "Cache-Control": _CACHE_CONTROL})

    # ── The client's three files (D-M4e-1) ──────────────────────────────────

    async def _index(self, request):
        return self._client_file("index.html", "text/html")

    async def _app_js(self, request):
        return self._client_file("app.js", "application/javascript")

    async def _app_css(self, request):
        return self._client_file("app.css", "text/css")

    def _client_file(self, name: str, content_type: str):
        """One named file out of `static/`, read per request.

        Read rather than cached at startup: three files of a few KB, fetched once per page
        load, are not a cost worth a cache-invalidation question — and a DM who edits the
        client gets the edited client on the next reload instead of on the next restart.
        The read is a few microseconds on the net loop, which is the reason it is not in an
        executor the way the 95 ms PNG encode is.

        `no-store`, not the `no-cache` + ETag `GET /map.png` earned. These bytes *are* the
        client: a player running last week's copy against this week's server is a bug report
        with no evidence in it, and the whole client is ~20 KB over a LAN.
        """
        try:
            with open(os.path.join(_STATIC_DIR, name), "rb") as fh:
                body = fh.read()
        except OSError:
            # A tree without `static/` still runs — the DM console is unaffected and this
            # is the only route that notices. Not a 500: nothing failed, there is no client.
            return web.Response(status=404, text="no client")
        return web.Response(body=body, content_type=content_type, charset="utf-8",
                            headers={"Cache-Control": "no-store"})

    # ── WS /live (A3 first-frame auth, D-M4e-3 / D-M4e-4) ───────────────────

    async def _live(self, request):
        """The push socket: authenticate by first frame, then one `view` per push cycle.

        Pre-auth in the middleware and **not** unauthenticated: A3's first frame is the
        credential, because the browser `WebSocket` API cannot set a header. Until that
        frame verifies, this socket is prepared and nothing else — it is sent nothing, it is
        not in the connection table, and no view is built for it.

        The order is the same order every other route follows, with one step moved: the
        `Origin` check ran in the middleware (and is the whole of the browser defense here,
        since a browser does not apply same-origin to a WebSocket by itself), the credential
        is verified below instead of above, and `authorize()` is then the same call through
        the same chokepoint (NN6).

        Since M5a it carries three frame kinds out: `view`, the `prompt` its holder may
        answer (sent only when `you.prompt_id` names it, so the body crosses behind the same
        `ANSWER_PROMPT` gate as the id, per F-M5-6), and `submit_ack`. It carries one kind
        in, `submit`, after the auth frame.
        """
        ws = web.WebSocketResponse(heartbeat=LIVE_HEARTBEAT_S,
                                   max_msg_size=LIVE_MAX_MSG_BYTES)
        ready = ws.can_prepare(request)
        if not ready.ok:
            # Not an upgrade at all — a browser pointed at `/live`, or a probe.
            return web.Response(status=400, text="protocol")
        addr = request.remote or "?"
        await ws.prepare(request)

        # D-M7-3, before anything is read. A full table and a crowd of sockets that have
        # proved nothing are both "try later"; an address out of guesses is refused as
        # unauthenticated, exactly as its next guess would have been.
        if len(self._live_conns) >= LIVE_MAX_SOCKETS or self._pending_auth >= LIVE_MAX_PENDING:
            self.denials += 1
            self._audit(f"Turned away a connection from {addr}: the table is full.")
            await ws.close(code=WS_CLOSE_TRY_LATER, message=b"busy")
            return ws
        if not self._auth_limiter.allowed(addr):
            self.denials += 1
            await ws.close(code=WS_CLOSE_UNAUTHENTICATED, message=b"unauthenticated")
            return ws

        self._pending_auth += 1
        try:
            principal, credential = await self._live_authenticate(ws)
        finally:
            self._pending_auth -= 1
        if principal is None:
            self._auth_failed(addr, "a connection with no valid credential")
            await ws.close(code=WS_CLOSE_UNAUTHENTICATED, message=b"unauthenticated")
            return ws

        # The first frame's principal is written where the middleware would have written a
        # header's, so `_authorize` is the same call here as on every other route.
        request["principal"] = principal
        if not self._authorize(request, Action.VIEW_SESSION):
            await ws.close(code=WS_CLOSE_UNAUTHENTICATED, message=b"unauthenticated")
            return ws

        # D-M7-3: a fifth socket for one principal takes the oldest one's place. The newest
        # screen is the one in someone's hand; the oldest is usually a reload's ghost.
        mine = self._live_conns.of(principal.id)
        while len(mine) >= LIVE_MAX_PER_PRINCIPAL:
            oldest = mine.pop(0)
            self._live_conns.remove(oldest)
            self._audit(f"Closed an older connection for {principal.display_name}: "
                        f"{LIVE_MAX_PER_PRINCIPAL} screens at once.")
            asyncio.ensure_future(oldest.ws.close(code=WS_CLOSE_REPLACED, message=b"replaced"))

        conn = self._live_conns.add(ws, principal, credential)
        if len(self._live_conns.of(principal.id)) == 1:
            # The first screen, not every reload: one line when someone arrives and one
            # when their last screen goes (D-M7-4).
            self._audit(f"{principal.display_name} connected.", dm_only=False,
                        principal=principal.id)
        try:
            await self._live_resync(conn)
            async for msg in ws:
                # D-M7-3: every frame spends a token, read or dropped, because parsing one
                # is the cost being rationed. An empty bucket closes the socket.
                if not conn.take_frame():
                    self.denials += 1
                    self._audit(f"Closed {principal.display_name}'s connection from {addr}: "
                                "too many messages.")
                    await ws.close(code=WS_CLOSE_POLICY, message=b"rate")
                    break
                # After the auth frame the client speaks one kind of frame, `submit` (M5a).
                # Anything else is read and dropped, which keeps the socket alive and the
                # pongs flowing. A submit is handed to a task so this loop keeps reading
                # while the frame tick decides it: a loop parked on a 5 s future is a loop
                # not answering pings.
                frame = _submit_frame(msg)
                if frame is None:
                    continue
                if conn.submits >= LIVE_MAX_SUBMITS:
                    # The client waits for each ack, so a third in flight is not the client.
                    # Refused here, so the frame tick never sees it.
                    self.denials += 1
                    prompt_id = frame.get("id") if isinstance(frame.get("id"), str) else ""
                    await self._send_ack(conn, _ack(prompt_id, "protocol"))
                    continue
                conn.submits += 1
                task = asyncio.ensure_future(self._submit(conn, frame))
                conn.tasks.add(task)
                task.add_done_callback(conn.tasks.discard)
        finally:
            self._live_conns.remove(conn)
            if not self._live_conns.of(principal.id):
                self._audit(f"{principal.display_name} disconnected.", dm_only=False,
                            principal=principal.id)
        return ws

    async def _submit(self, conn, frame) -> None:
        """One `submit`, decided on the frame tick, acknowledged to its sender (Envelope 4).

        Authorization is **not** decided here, and not skipped either. The credential was
        verified on the first frame, and `push_cycle` re-verifies it every cycle and closes
        the socket when it stops verifying (A5). Whether this principal may answer this
        prompt is `authorize()`'s question, asked by `PromptBus.submit` on the frame tick,
        because the prompt's owner and liveness are game state (F1).

        `timeout` is the one error raised on this side of the seam, and Step 0.5 gives it
        exactly one meaning: the submit was queued and the frame loop did not answer in
        time. It may still be decided later. The client re-reads and never resubmits.
        """
        prompt_id = frame.get("id") if isinstance(frame.get("id"), str) else ""
        try:
            ack = await self._decide_submit(conn, frame, prompt_id)
        finally:
            conn.submits -= 1
        await self._send_ack(conn, ack)

    async def _decide_submit(self, conn, frame, prompt_id: str) -> dict:
        """`_submit`'s decision, apart from the in-flight count it is wrapped in."""
        if self._submits is None or self._handle_submit is None:
            ack = _ack(prompt_id, "protocol")
        else:
            principal = conn.principal
            handle = self._handle_submit
            try:
                ack = await asyncio.wait_for(
                    self._submits.submit(lambda app: handle(app, principal, frame)),
                    STATE_TIMEOUT_S)
            except asyncio.TimeoutError:
                ack = _ack(prompt_id, "timeout")
            except Exception:
                # A handler that raised: its exception rode the future (rule 2). The
                # client learns only that the frame was not accepted.
                ack = _ack(prompt_id, "protocol")
        return ack

    async def _send_ack(self, conn, ack) -> None:
        """An ack waits for the socket rather than being dropped, unlike a push."""
        try:
            async with conn.send_lock:
                await conn.ws.send_json(ack)
        except Exception:
            pass

    async def _live_authenticate(self, ws):
        """Read the one frame a socket may send before it has proved anything (A3).

        Returns `(principal, credential)`, or `(None, "")` for every failure alike: a
        malformed frame, the wrong envelope, a forged credential and a client that never
        speaks are one answer on the wire. The caller counts them in A9's tally, which is
        where the distinction belongs.

        An `Authorization` header is **not honoured here**, even though the middleware would
        have verified one and left the principal in `request`. A browser can never send it,
        so honouring it would add a second authentication path that the only real client
        cannot exercise — and then A3's first frame would be the untested one of the two.
        """
        try:
            msg = await asyncio.wait_for(ws.receive(), LIVE_AUTH_TIMEOUT_S)
        except asyncio.TimeoutError:
            return None, ""
        if msg.type is not web.WSMsgType.TEXT:
            return None, ""
        try:
            frame = json.loads(msg.data)
        except Exception:
            return None, ""
        if (not isinstance(frame, dict) or frame.get("v") != PROTOCOL_VERSION
                or frame.get("t") != "auth"):
            return None, ""
        credential = str(frame.get("credential") or "")
        principal = self._roster.verify_credential(credential) if credential else None
        return principal, (credential if principal is not None else "")

    async def _live_resync(self, conn) -> None:
        """The current view, immediately on connect — F5's free late-joiner resync.

        Through the same queue `GET /state` uses, because it is the same problem: a view
        reads `app.bm` and this thread may not (NN1). So a client that connects mid-combat
        sees the board now rather than at the next cycle boundary, and M4e needs no resync
        path of its own.

        A timeout here is **not** a closed socket. It means the frame loop is busy — a
        terrain carve is running, which D-M4d-3 says the pump deliberately does not reach —
        and the next push cycle carries the view anyway. Closing would turn a two-second
        stall into a simultaneous reconnect from every connected player.
        """
        try:
            frames = await asyncio.wait_for(
                self._commands.submit(lambda app: self._build_live(app, conn.principal)),
                STATE_TIMEOUT_S)
        except Exception:
            # Including `PermissionError` for a seat pulled in the handshake window: the
            # next push cycle re-verifies the credential and drops the socket properly.
            return
        await self._send(conn, frames)

    # ── The push, on the net loop ───────────────────────────────────────────

    def _dispatch(self, views: dict) -> None:
        """One scheduled hop's worth of sends (F5's middle step). Runs on the net loop.

        An id that no longer resolves is a socket that closed between the frame tick's
        snapshot read and this callback. Dropping its view here is the whole of that
        cleanup, and it is why the snapshot may carry a stale entry safely.
        """
        for conn_id, frames in views.items():
            conn = self._live_conns.get(conn_id)
            if conn is not None:
                asyncio.ensure_future(self._send(conn, frames))

    async def _send(self, conn, frames) -> None:
        """One push to one socket, and the whole of "never two in flight" (D-M4e-4).

        The flag is read and set with no `await` between, on the one loop that touches it,
        which is what makes this a guarantee instead of a race. A view arriving while a send
        is outstanding is **dropped, not queued**: the next cycle is at most 250 ms away and
        carries fresher state, so a queue here would be a backlog of snapshots that are
        already wrong by the time they leave. A slow client coalesces to the next boundary
        and never grows one.

        `send_json` serializes here rather than on the frame tick — the same division
        `GET /state` makes when the projection is built on the pygame thread and the JSON
        encoding is not.

        Since M5a a cycle is a list of frames — the view, then the prompt this viewer may
        answer — sent back to back under the socket's lock, so an ack cannot land between
        a view and the prompt it names.

        **Since M4b.2 a dropped cycle is not a lost event (F-M4b-5).** The `events` frame
        at the front of a cycle runs from the socket's cursor, and that cursor moves only
        when this publishes `sent_seq`, after every frame went out. A dropped or failed
        send publishes nothing, so the next cycle carries the same events again.
        `_contiguous` then holds the client's one invariant: an `events` frame always
        starts at the `seq` this socket was last sent.
        """
        if conn.in_flight:
            return
        conn.in_flight = True
        self._live_conns.republish()
        frames = _contiguous(frames, conn.sent_seq)
        sent = None
        try:
            async with conn.send_lock:
                for frame in frames:
                    await conn.ws.send_json(frame)
            sent = _view_seq(frames)
        except Exception:
            # A client that went away mid-send. `_live`'s own `finally` unregisters it; this
            # only declines to take the loop down on its behalf.
            pass
        finally:
            if sent is not None:
                conn.sent_seq = sent
            conn.in_flight = False
            self._live_conns.republish()

    def _close_one(self, conn_id: str, code: int) -> None:
        conn = self._live_conns.get(conn_id)
        if conn is None:
            return
        self.denials += 1          # A9: a socket closed under a viewer IS a denial
        asyncio.ensure_future(conn.ws.close(code=code, message=b"unauthenticated"))

    async def _close_live(self, _app=None) -> None:
        """Close every socket as the runner shuts down (registered in `_build`)."""
        for conn in self._live_conns.all():
            try:
                await conn.ws.close(code=WS_CLOSE_GOING_AWAY, message=b"shutting down")
            except Exception:
                pass

    # ── The reverse handoff, called on the PYGAME thread (D-M4e-4, F5) ──────

    def live_viewers(self) -> tuple:
        """Who is listening, as the net loop last published it.

        One attribute read of a tuple that is replaced whole — never a walk of the
        connection table and never a lock. It is stale in two directions and neither is a
        correctness problem: a socket that closed a moment ago is still listed, and the view
        built for it is dropped in `_dispatch`; a socket that connected a moment ago is not
        listed, and costs one 250 ms cycle its own resync has already covered.
        """
        return self._live_conns.snapshot

    def live_ids(self) -> frozenset:
        """Every connection the net loop holds, in flight or not (M4b.2). One attribute
        read, like `live_viewers()`. The frame tick detaches the event cursor of a socket
        missing from it, and of no other."""
        return self._live_conns.ids

    def push_views(self, views: dict) -> None:
        """Hand the frame tick's freshly-built views to the net loop. **Schedule only** (F5).

        One `call_soon_threadsafe` for the whole cycle rather than one per socket: the
        pygame thread's cost is a single hop whatever the table size, and the sends are the
        loop's from there.

        The dicts must be freshly built, which is `CommandQueue`'s rule 3 arriving on the
        other side of the seam: they are read on the net thread after this call returns, so
        a view aliasing live game state would hand it a reference NN1 forbids.
        """
        loop = self._loop
        if loop is None or not views:
            return
        try:
            loop.call_soon_threadsafe(self._dispatch, views)
        except RuntimeError:
            pass          # the loop closed while the frame was drawing; the server is going

    def drop_viewer(self, conn_id: str,
                    code: int = WS_CLOSE_UNAUTHENTICATED) -> None:
        """Close one socket, from the pygame thread, by scheduling it (F5).

        `push_cycle` calls this when a credential stops verifying mid-socket. A5 says the
        revocation check runs on every request, and a socket that lives for an hour is *one*
        request — so without this, revoking a credential or unseating a player would be a
        kick that takes effect when they choose to reconnect.
        """
        loop = self._loop
        if loop is None:
            return
        try:
            loop.call_soon_threadsafe(self._close_one, conn_id, code)
        except RuntimeError:
            pass


    def close_principal(self, principal_id: str, code: int = WS_CLOSE_REMOVED) -> None:
        """Close every socket ``principal_id`` holds, from the pygame thread (D-M7-5).

        The DM removing a seat. The next push cycle would close these anyway, since the
        credential stops verifying once the seat is gone, but it would close them with
        4401, and the player would read "your seat was closed, or the game restarted".
        Scheduled first, so this close lands before that one. A second close on a closing
        socket does nothing.
        """
        loop = self._loop
        if loop is None:
            return
        try:
            loop.call_soon_threadsafe(self._close_principal, principal_id, code)
        except RuntimeError:
            pass

    def _close_principal(self, principal_id: str, code: int) -> None:
        for conn in self._live_conns.of(principal_id):
            asyncio.ensure_future(conn.ws.close(code=code, message=b"removed"))


def _contiguous(frames: list, sent_seq: int | None) -> list:
    """``frames`` with its `events` frame made to start at ``sent_seq`` (M4b.2, B-3).

    Two cycles can be built from the same cursor and sent one after the other: the second
    was built before the first one's ack crossed back. Its events up to ``sent_seq`` were
    already delivered, so they are cut, and an `events` frame left with nothing is
    dropped. A frame that starts *past* ``sent_seq``, or a socket that has not yet been
    sent a view, would be a gap on the client. That frame is dropped too, and the `view`
    in the same cycle is the resync. So a client only ever sees `since` equal to its seq.
    """
    out = []
    for frame in frames:
        if frame.get("t") == "events":
            since = frame["since"]
            if sent_seq is None or since > sent_seq:
                continue
            if since < sent_seq:
                events = [e for e in frame["events"] if e["seq"] > sent_seq]
                if not events:
                    continue
                frame = {**frame, "since": sent_seq, "events": events}
        out.append(frame)
    return out


def _view_seq(frames: list) -> int | None:
    """The `seq` of the `view` in a cycle: what the client holds once the cycle lands."""
    for frame in frames:
        if frame.get("t") == "view" and "seq" in frame:
            return int(frame["seq"])
    return None


def _submit_frame(msg) -> dict | None:
    """A text frame that parses as a v1 `submit`, or None. Shape past that is `net.submit`'s."""
    if msg.type is not web.WSMsgType.TEXT:
        return None
    try:
        frame = json.loads(msg.data)
    except Exception:
        return None
    if (not isinstance(frame, dict) or frame.get("v") != PROTOCOL_VERSION
            or frame.get("t") != "submit"):
        return None
    return frame


def _ack(prompt_id: str, error: str) -> dict:
    """A failed `submit_ack` built on this side of the seam: `timeout`, or no handler."""
    return {"v": PROTOCOL_VERSION, "t": "submit_ack", "id": prompt_id, "ok": False,
            "error": error}


def _auth_error(status: int, error: str):
    """Envelope 1's failure shape — one shape for every failure, deliberately.

    It never says *which* check failed and never echoes anything the client sent. The
    reason lives in A9's audit log, exactly as Step 0.4 decided for `authorize()`'s bool.
    """
    return web.json_response(status=status, data={"v": PROTOCOL_VERSION, "t": "auth",
                                                  "ok": False, "error": error},
                             headers={"Cache-Control": "no-store"})


# `no-cache` means "revalidate", not "do not store" — the client keeps the bytes and
# spends one conditional request to learn they are still current. `immutable` would be
# wrong however tempting the `?v=` makes it look: the same URL serves whatever mask is
# newest, so its body genuinely changes. `private` because a masked page is scoped to the
# party and the DM's copy is not scoped at all.
_CACHE_CONTROL = "private, no-cache"


# The art `sprites/` holds. Anything else is served as bytes, which an `<img>` refuses.
_SPRITE_TYPES = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg",
                 ".gif": "image/gif", ".webp": "image/webp"}


def _read_file(path: str) -> bytes:
    with open(path, "rb") as fh:
        return fh.read()


def _etag_matches(header: str | None, etag: str) -> bool:
    """RFC 9110 `If-None-Match`: a list, and possibly weak. `*` matches anything we hold."""
    if not header:
        return False
    for candidate in header.split(","):
        candidate = candidate.strip()
        if candidate == "*":
            return True
        if candidate.startswith("W/"):
            candidate = candidate[2:]
        if candidate == etag:
            return True
    return False


# run.sh sets this to the HOST's LAN address before it starts the container.
ADVERTISE_ENV = "PLAYER_ADVERTISE_HOST"


def _lan_ip() -> str:
    """The address a phone on the same wifi can reach.

    **Inside the container, this process cannot work that out.** The routing-table trick
    below answers correctly for a bare `python gui/main.py`, but under Docker it returns
    the bridge address — `172.17.0.2` — which is reachable from nothing a player owns. The
    port is *published* to the host (`-p 6081:6081`), so the address to read out at the
    table belongs to the host, and only the host knows it. `run.sh` measures it and passes
    it in; this prefers it whenever it is set.

    This matters more than it looks: the frozen user procedure is *read the URL printed at
    startup and give it to your players*, so a URL that only resolves inside the container
    does not make the procedure longer — it makes it wrong.
    """
    advertised = os.environ.get(ADVERTISE_ENV, "").strip()
    if advertised:
        return advertised
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))      # unroutable: picks an interface, sends nothing
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()
