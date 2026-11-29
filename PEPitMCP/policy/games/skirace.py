"""Skirennen (games/skirace, "Skirennen") — downhill ski game, joystick-only.

Mechanics (init.lua / mainGame.lua):
  * the skier sits at the road baseline (y 170) at lane PlayerX in +-112;
    speed eases to the zone cap with a +45-ryo push at the END of every
    successful blow (NewRepetition pulse), capped per zone (piste 0.008);
    steering = 0.07 px/ms * jx, plus curve drift
  * one ramp entity re-seeded 40-90 z ahead after crossing; a crossing only
    launches a jump when Speed >= MIN_JUMP_SPEED (0.004) and the player is
    on piste or shoulder - the 900 ms air window is a draw offset, and the
    landing-frame joystick deflection decides the outcome: charge 0.04/ms
    while |(jx, jy)| >= 0.3, +8 per pi-rad segment (max 4); neutral landing
    (m <= 0.25) = points + 5, wobbly 0.25..0.5 = half points, crash > 0.5.
    Banners at y 90: SAUBER! green, WACKELIG! orange, GESTURZT! red
  * rocks inside the piste (hit gap 10, x0.7 speed), trees in fixed columns
    at |x| = 104 (only when off-piste, x0.5 + crash), one gate pole per
    cycle: +10 float text when crossing at |x| 20..56 on the pole side;
    five competitors form the pack, Position = rank
  * joystick-only game: the policy channels are pressure + joystick, no touch

Deterministic signals (colors as init.lua's rgb() draws, 565-quantized):
  player : green blob in the near band y 128..170 (the jump lifts the blob
           above 140, so the band must reach 128); lane = blob x - 160
  ramp   : gray trapezoid blob; the crossing is inferred when its blob
           reaches row 140 (~3.25 z ahead => ~150 ms before crossing)
  meter  : the trick meter at x 210..310 y 56..62 is drawn ONLY while
           airborne: a COL_WHITE DrawRect outline, then a COL_ORANGE charge
           fill painted over it from the left edge. Rows 56..62 are above the
           road (sky/background in the ground state), so the white outline
           (charge 0, 208 px) or the orange fill area means airborne; the
           orange area is the charge proxy (charge is only counted while the
           stick is deflected, so the bar appears a frame into the jump)
  banner : green/orange/red text pixels in band y 86..116, x >= 104, count
           >= 200 (size-3 glyphs are ~28 px each). Caveat: the task-change
           bonus banner is orange too and lands in the same slot, so an
           orange hit inside a landing window may be that banner rather than
           WACKELIG!
  gates  : a narrow pole streak 0.75..1.02 piste-half-widths off the *road*
           centre, measured against the pavement extent in the same row (the
           road sways with RoadXOffset and everything on it scales per row):
           the gate is at GATE_X / PISTE_HALF = 62/70 = 0.89, the per-row
           phase poles at 78/70 = 1.11 (rejected). A gate is only drawn until
           it reaches the player plane, so it leaving the field = it was
           crossed, and a scored crossing shows its "+10" float text right
           after - the white base circle that marks a scored gate is drawn
           for at most one frame at the plane and is not observable. Record
           only: the bot cannot know the gate side in advance, so gates are
           verified statistically over a task
  float  : white blobs at least a size-2 glyph tall (10x14 px) and >= 8 px
           wide in the bottom band - the centerline dash, the gate base
           circle and the skier's pole dots are all smaller

Rulebot (open loop): the standard blow cycle builds the speed (every
successful blow is the poling push that keeps Speed above the jump threshold);
a weave at joystick x = +-0.5 alternating every 1.5 s (peak lane ~52, still on
piste) sweeps across the center line so the gate reward window is exercised
statistically; the ramp blob reaching the player band arms the trick program
(landing predicted at band entry + 0.1 s approach + 0.9 s air, tightened -
never relaxed - when the charge bar shows up): deflect hard (x 0.8, y 0.6,
m = 1.0) for ~550 ms (charge ~22, 2 pi-segments), then a neutral stick from
350 ms before the predicted landing through a landing guard, so the frame the
game uses to evaluate the landing sees m = 0 = clean; the
grounded skier holds the joystick button: the GetJoystickButton() tuck halves
the speed decay, which is what keeps Speed above the jump threshold.
Perception is record/verify only (counters), it never steers the bot.
"""

import numpy as np

from .. import extract as E
from .base import GameSpec, a_pressure, a_joystick_xy, a_joystick_btn


def _q565(r, g, b):
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _deq565(c):
    r = ((c >> 11) & 31) * 255 // 31
    g = ((c >> 5) & 63) * 255 // 63
    b = (c & 31) * 255 // 31
    return (r, g, b)


# exact 565-quantized references (what init.lua's rgb() draws)
PLAYER_GREEN = np.array(_deq565(_q565(0, 148, 0)), dtype=np.int16)
RAMP_GRAY = np.array(_deq565(_q565(128, 128, 128)), dtype=np.int16)
POLE_BLUE = np.array(_deq565(_q565(32, 72, 224)), dtype=np.int16)
POLE_RED = np.array(_deq565(_q565(224, 40, 40)), dtype=np.int16)
BANNER_ORANGE = np.array(_deq565(_q565(232, 136, 40)), dtype=np.int16)
TREE_GREEN = np.array(_deq565(_q565(32, 96, 48)), dtype=np.int16)
PISTE_A = np.array(_deq565(_q565(236, 240, 246)), dtype=np.int16)
PISTE_B = np.array(_deq565(_q565(222, 228, 238)), dtype=np.int16)
WHITE = np.array([255, 255, 255], dtype=np.int16)

HORIZON_Y, BASELINE_Y = 40, 170
PLAYER_ROWS = (128, 170)         # airborne jump lifts the blob above row 140
FLOAT_ROWS = (140, 170)          # float text + gate base circle
RAMP_ENTRY_ROW = 120             # ramp blob *bottom* row: 1.6 ryo (~0.3 s) before crossing
RAMP_CROSS_CONFIRM = 140         # a track that reached this row was at the plane
RAMP_RESEED_ROW = 100            # a fresh ramp (40+ ryo away) projects above this row
BANNER_ROWS = (86, 116)
METER_RECT = (210, 56, 100, 6)   # trick meter, drawn only in the air
MIN_METER_ORANGE_PX = 100        # airborne: charge fill area (charge >= ~1.4)
MIN_METER_WHITE_PX = 180         # ... or the 208 px outline at charge 0
MIN_BANNER_PX = 200
MIN_FLOAT_PX = 30
MIN_FLOAT_BLOB_H = 10            # size-2 float glyphs are 10x14 px
TRICK_MAX_CHARGE = 54.0

# Lateral positions become scale-invariant when measured as a fraction of the
# road's half-width at the same row (both scale with the perspective factor t):
# the gate sits at GATE_X / PISTE_HALF = 62/70 = 0.89, the per-row phase poles
# at (PISTE_HALF + 8) / PISTE_HALF = 1.11 (off piste).
GATE_NORM_MIN, GATE_NORM_MAX = 0.75, 1.02
GATE_MAX_W = 6                   # gate silhouette; the crash-skier V is 13 px wide
FLOAT_GATE_S = 0.6               # gate crossing -> its +10 float text

APPROACH_S = 0.3                 # ramp bottom row 120 -> crossing (speed-dependent)
METER_LAG_S = 0.25               # launch -> charge bar visible (charge build-up + MCP latency)
AIR_S = 0.9                      # game AIR_MS
CENTER_S = 0.35                  # neutral stick well before the landing frame:
                                 # the game reads m at landing, and the policy
                                 # loop + MCP latency mean a later centering
                                 # still lands deflected (m > 0.5 = crash)
LANDING_GUARD_S = 0.25
BANNER_WINDOW_S = 2.2
WEAVE_X, WEAVE_MS = 0.5, 1.5     # 35 px/s, peak lane ~52: on piste, in the gate window
TRICK_X, TRICK_Y = 0.8, 0.6      # m = 1.0, above the MIN_DEFLECT charge gate
RELEASE_MARGIN_S, IDLE_PAUSE_S = 1.2, 1.5

BANNER_OUTCOME = {"SAUBER!": "clean", "WACKELIG!": "wobbly", "GESTURZT!": "crash"}
BANNER_COLORS = (("SAUBER!", PLAYER_GREEN), ("WACKELIG!", BANNER_ORANGE),
                 ("GESTURZT!", POLE_RED))


def _blobs(mask, min_size=8):
    """4-connected components as dicts cx/cy/size/w/h/y_bottom/x_at_bottom.

    The shape matters: the road sways and every road-scaled entity grows per
    row, so a pole (gate or phase post) renders as a diagonal streak whose
    *bottom* row is the one projected at the near plane - the only row where
    its screen offset equals its lateral road position in ryo.
    """
    seen = np.zeros_like(mask, dtype=bool)
    out = []
    ys0, xs0 = np.nonzero(mask)
    if xs0.size == 0:
        return out
    x0, x1, y0, y1 = int(xs0.min()), int(xs0.max()), int(ys0.min()), int(ys0.max())
    mask = mask[y0:y1 + 1, x0:x1 + 1]
    seen = np.zeros_like(mask, dtype=bool)
    h, w = mask.shape
    for sy in range(h):
        for sx in range(w):
            if not mask[sy][sx] or seen[sy][sx]:
                continue
            stack = [(sx, sy)]
            seen[sy][sx] = True
            pixels = []
            while stack:
                cx, cy = stack.pop()
                pixels.append((cx, cy))
                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                    nx, ny = cx + dx, cy + dy
                    if 0 <= nx < w and 0 <= ny < h and mask[ny][nx] and not seen[ny][nx]:
                        seen[ny][nx] = True
                        stack.append((nx, ny))
            if len(pixels) >= min_size:
                xs = [p[0] + x0 for p in pixels]
                ys = [p[1] + y0 for p in pixels]
                ybot = max(ys)
                out.append({"cx": sum(xs) // len(xs), "cy": sum(ys) // len(ys),
                            "size": len(pixels),
                            "w": max(xs) - min(xs) + 1,
                            "h": max(ys) - min(ys) + 1,
                            "y_bottom": ybot,
                            "x_at_bottom": sum(x for x, y in zip(xs, ys)
                                               if y == ybot)
                            // sum(1 for y in ys if y == ybot)})
    return out


def _road_geometry(px, rows):
    """row -> (centre x, half-width) from the pavement's own extent.

    The road sways (RoadXOffset) and every road-scaled entity scales with the
    same per-row factor, so measuring the pavement edges per row gives a
    reference frame in which entity offsets are comparable at any depth.
    """
    piste = (np.all(np.abs(px - PISTE_A) <= 8, axis=2) |
             np.all(np.abs(px - PISTE_B) <= 8, axis=2))
    geo = {}
    for y in rows:
        xs = np.nonzero(piste[y])[0]
        if xs.size >= 30:
            c = (int(xs.min()) + int(xs.max())) // 2
            geo[y] = (c, (int(xs.max()) - int(xs.min())) // 2)
    return geo


class SkiraceSpec(GameSpec):
    name = "skirace"

    def __init__(self):
        self._phase = "wait"        # wait | blow: blow rhythm state
        self._phase_t = 0.0
        self._reps_seen = -1
        self._joy = (0.0, 0.0)
        self._weave_side = 1
        self._weave_t = 0.0
        self._landing_t = None      # predicted landing, for the banner window
        self._deflect_until = None  # trick program: hard deflection until then
        self._center_until = None   # ... and neutral stick until then
        self._btn = False
        self._ramp_row = None     # last ramp bottom row (crossing = a drop)
        self._gate_cross_t = None  # last gate crossing, for the +10 float window
        self._prev = {"ramp_band": False, "air": False,
                      "banner": None, "gate": False, "float": False}
        self._counters = {"ramps": 0, "crossings": 0, "airborne": 0, "clean": 0,
                          "wobbly": 0, "crash": 0, "gates": 0, "gates_scored": 0,
                          "floats": 0, "player_frames": 0}
        self._max_charge = 0.0

    # ------------------------------------------------------------------
    def extract(self, img, meta, ctx) -> dict:
        bars = E.Extractor(img, meta).bars()
        px = img.astype(np.int16)

        def band(rows):
            m = np.zeros(px.shape[:2], dtype=bool)
            m[rows[0]:rows[1], :] = True
            return m

        # exact-color masks: the pale piste/snow background and the near-
        # neighbour entity colors (tree green vs player green, scree gray vs
        # ramp gray) stay outside these tolerances
        green = np.all(np.abs(px - PLAYER_GREEN) <= 8, axis=2) & band(PLAYER_ROWS)
        grey = np.all(np.abs(px - RAMP_GRAY) <= 6, axis=2) & band((HORIZON_Y, BASELINE_Y))
        white = np.all(np.abs(px - WHITE) <= 12, axis=2) & band(FLOAT_ROWS)

        player = None
        blobs = E.find_blobs(green, min_size=15)
        if blobs:
            cx, cy, size = max(blobs, key=lambda b: b[2])
            player = {"x": int(cx), "y": int(cy), "size": int(size),
                      "lane": int(cx - 160)}

        ramp = None
        rb = _blobs(grey, min_size=8)
        if rb:
            b = max(rb, key=lambda b: b["size"])
            ramp = {"x": b["cx"], "y": b["cy"], "size": b["size"],
                    "y_bottom": b["y_bottom"],
                    "in_band": b["y_bottom"] >= RAMP_ENTRY_ROW}

        # trick meter: COL_WHITE DrawRect outline then a COL_ORANGE charge
        # FillRect painted over it, drawn ONLY while PlayerState == "air".
        # Rows 56..62 sit above the road (sky/background only in the ground
        # state), so the airborne signal is either the white outline (charge
        # 0, 208 px) or the orange fill (charge > 0 the moment a deflect
        # starts); the orange area is the charge proxy (the segment dots
        # punch a few white px out of the fill).
        mx, my, mw, mh = METER_RECT
        m = px[my:my + mh, mx:mx + mw]
        is_orange = np.all(np.abs(m - BANNER_ORANGE) <= 20, axis=2)
        is_white = np.all(np.abs(m - WHITE) <= 12, axis=2)
        orange_px = int(is_orange.sum())
        white_px = int(is_white.sum())
        meter = {"orange": orange_px, "white": white_px,
                 "charge": round(orange_px / (mw * mh) * TRICK_MAX_CHARGE, 1)}

        banner_zone = band(BANNER_ROWS)
        banner_zone[:, :104] = False
        banner = None
        for name, color in BANNER_COLORS:
            mask = np.all(np.abs(px - color) <= 12, axis=2) & banner_zone
            if int(mask.sum()) >= MIN_BANNER_PX:
                banner = name
                break

        # The firmware sways the road (RoadXOffset) and scales everything on it
        # per row, so lateral thresholds are measured against the pavement's
        # own extent in the same row.
        geo = _road_geometry(px, range(FLOAT_ROWS[0], BASELINE_Y))
        bottom = geo.get(BASELINE_Y - 1) or geo.get(max(geo, default=0))
        center = bottom[0] if bottom else 160

        # gate: a narrow pole streak 0.75..1.02 piste-half-widths off the road
        # centre (gate at 62/70 = 0.89; the phase poles are at 1.11, outside)
        gate = None
        wblobs = _blobs(white, min_size=8)
        for color, side in ((POLE_BLUE, -1), (POLE_RED, 1)):
            gmask = np.all(np.abs(px - color) <= 8, axis=2) & band(FLOAT_ROWS)
            for b in _blobs(gmask, min_size=10):
                g = geo.get(b["y_bottom"])
                if not g or b["w"] > GATE_MAX_W or b["h"] < 4:
                    continue
                n = abs(b["x_at_bottom"] - g[0]) / max(g[1], 1)
                if GATE_NORM_MIN <= n <= GATE_NORM_MAX:
                    gate = {"x": int(b["cx"]), "y": int(b["cy"]), "side": side,
                            "size": int(b["size"]), "norm": round(n, 3),
                            "y_bottom": b["y_bottom"]}
                    break
            if gate:
                break

        # float text: size-2 glyphs are 10x14 px, so only blobs at least as
        # tall as a glyph count (the centerline dash, the gate base circle and
        # the skier's white pole dots are all smaller and merge with each other)
        float_px = sum(b["size"] for b in wblobs
                       if b["h"] >= MIN_FLOAT_BLOB_H and b["w"] >= 8)
        float_text = float_px >= MIN_FLOAT_PX

        self._record(player, ramp, meter, banner, gate, float_text, ctx)

        return {
            "bars": bars,
            "player": player,
            "ramp": ramp,
            "meter": meter,
            "banner": banner,
            "gate": gate,
            "counters": self._counters,
            "max_charge": self._max_charge,
            "task": ctx.get("task", {}),
        }

    # ------------------------------------------------------------------
    def _record(self, player, ramp, meter, banner, gate, float_text,
                ctx) -> None:
        """Counters for signal transitions + the trick-window arming."""
        now = ctx["now"]
        if player:
            self._counters["player_frames"] += 1
        # trick window: armed when the ramp bottom row enters the approach band
        # (~APPROACH_S before the crossing) and confirmed when the ramp reaches
        # the crossing row; the airborne transition only *tightens* the landing
        # estimate (METER_LAG_S compensates the delay until the charge bar or
        # the outline shows up), never relaxes it. Airborne is sticky: the bar
        # is undetectable for the first ~100 ms of a jump (charge < ~1.4 fills
        # < MIN_METER_ORANGE_PX px).
        def arm(landing):
            self._landing_t = landing if self._landing_t is None else \
                min(self._landing_t, landing)
            self._deflect_until = self._landing_t - CENTER_S
            self._center_until = self._landing_t + LANDING_GUARD_S

        air = self._prev["air"]
        if meter["orange"] >= MIN_METER_ORANGE_PX or meter["white"] >= MIN_METER_WHITE_PX:
            air = True
        elif self._prev["air"] and self._landing_t is not None and now < self._landing_t + 0.6:
            air = True          # bar invisible mid-air (charge 0 glide)
        else:
            air = False
        if ramp and ramp["in_band"] and not self._prev["ramp_band"] and not air:
            self._counters["ramps"] += 1
            arm(now + APPROACH_S + AIR_S)
        self._prev["ramp_band"] = bool(ramp and ramp["in_band"])
        # crossing: an approaching ramp's bottom row only grows, so a drop (or
        # the blob vanishing) after it passed the entry row means the game
        # crossed it and re-seeded it far ahead
        row = ramp["y_bottom"] if ramp else None
        track = self._ramp_row
        # crossing = the track that reached the near plane jumping back to a
        # far projection (the re-seed) or vanishing; ordinary detection jitter
        # never spans that distance
        reseeding = track is not None and track >= RAMP_CROSS_CONFIRM and (
            row is None or row < RAMP_RESEED_ROW)
        if reseeding:
            self._counters["crossings"] += 1
            if not air:
                arm(now + AIR_S)
            self._ramp_row = row
        elif row is not None:
            self._ramp_row = row if track is None else max(track, row)
        if air and not self._prev["air"]:
            self._counters["airborne"] += 1
            arm(now + AIR_S - METER_LAG_S)
        self._prev["air"] = air
        if air:
            self._max_charge = max(self._max_charge, meter["charge"])
        if banner and banner != self._prev["banner"]:
            if self._landing_t is not None and self._landing_t - 0.3 <= now <= self._landing_t + BANNER_WINDOW_S:
                self._counters[BANNER_OUTCOME[banner]] += 1
                self._landing_t = None
        self._prev["banner"] = banner
        if self._prev["gate"] and not gate:
            self._counters["gates"] += 1
            self._gate_cross_t = now
        self._prev["gate"] = bool(gate)
        if float_text and not self._prev["float"]:
            self._counters["floats"] += 1
            # a scored gate pays out "+10" as float text right after it left
            # the field; trick payouts happen at a landing (air still sticky
            # or a banner drawn), so those are excluded
            if (self._gate_cross_t is not None
                    and 0 <= now - self._gate_cross_t <= FLOAT_GATE_S
                    and not self._prev["air"] and banner is None):
                self._counters["gates_scored"] += 1
        self._prev["float"] = float_text

    # ------------------------------------------------------------------
    def rulebot(self, state, ctx) -> list:
        now = ctx["now"]
        task = ctx.get("task", {})
        reps_left = self._reps_left(task)
        reps_done = task.get("reps_done", 0)
        target_s = task.get("time_s", 5.0)
        actions = []

        if reps_done != self._reps_seen:
            self._reps_seen = reps_done
            self._phase = "done" if (reps_left is not None and reps_left <= 0) else "wait"
            self._phase_t = now

        # blow rhythm: every successful blow is the poling push that keeps
        # Speed above the jump threshold when the ramp is crossed
        if self._phase == "wait" and (reps_left is None or reps_left > 0):
            if now - self._phase_t >= IDLE_PAUSE_S:
                actions.append(a_pressure(100.0))
                ctx["blowing"] = True
                ctx["blow_start"] = now
                self._phase = "blow"
                self._phase_t = now
        elif self._phase == "blow":
            if now - ctx.get("blow_start", now) > target_s + RELEASE_MARGIN_S:
                actions.append(a_pressure(0))
                ctx["blowing"] = False
                ctx["blow_end"] = now
                self._phase = "wait"
                self._phase_t = now

        # the trick program is armed by _record on the airborne transition:
        # deflect hard to charge, neutral stick from 200 ms before the
        # predicted landing through the landing guard
        if self._center_until is not None and now < self._center_until:
            # deflect toward the piste centre: the stick still steers during
            # the grounded part of the window, and the landing must stay zone 1
            lane = (state.get("player") or {}).get("lane", 0)
            joy = ((TRICK_X * (-1 if lane > 0 else 1), TRICK_Y)
                   if now < self._deflect_until else (0.0, 0.0))
        else:
            if now - self._weave_t >= WEAVE_MS:
                self._weave_side = -self._weave_side
                self._weave_t = now
            joy = (WEAVE_X * self._weave_side, 0.0)

        if self._center_until is not None and now >= self._center_until:
            self._center_until = None
            self._deflect_until = None
            self._weave_t = now      # restart the weave phase after a trick
        if self._landing_t is not None and now > self._landing_t + BANNER_WINDOW_S:
            self._landing_t = None   # banner window elapsed without an outcome

        # tuck: the game halves the speed decay while the joystick button is
        # held and the skier is grounded, which is what keeps Speed above
        # MIN_JUMP_SPEED for the next ramp. Released in the air and off the
        # play field (no pressure bars drawn = change screen), so the held
        # button can never act as a menu confirmation.
        grounded = not self._prev["air"] and ctx.get("bars_present", True)
        if not self._btn and grounded:
            self._btn = True
            actions.append(a_joystick_btn(True))
        elif self._btn and not grounded:
            self._btn = False
            actions.append(a_joystick_btn(False))

        if joy != self._joy:
            actions.append(a_joystick_xy(joy[0], joy[1]))
            self._joy = joy
        return actions

    # ------------------------------------------------------------------
    def llm_questions(self, state, ctx) -> dict:
        return {
            "piste_side": {
                "type": "choice",
                "instructions": "Where is the green skier blob relative to the piste edges?",
                "criteria": {
                    "left": "Skier is in the left third of the slope",
                    "center": "Skier is near the middle stripe",
                    "right": "Skier is in the right third of the slope",
                    "off piste": "Skier is outside the piste, in the shoulder or scree",
                },
            },
            "ramp_visible": {
                "type": "choice",
                "instructions": "Is the gray ramp trapezoid visible in the lower slope rows?",
                "criteria": {
                    "yes": "A gray ramp blob is visible near the bottom of the slope",
                    "no": "No gray ramp blob in the lower rows",
                },
            },
            "air_action": {
                "type": "choice",
                "instructions": (
                    "While the trick meter block is visible the skier is "
                    "airborne: hold a strong deflection to charge the trick, "
                    "but the stick must be NEUTRAL again in the last ~200 ms "
                    "so the landing frame evaluates clean."
                ),
                "criteria": {
                    "deflect": "Keep a strong joystick deflection for the trick",
                    "center": "Center the joystick for the neutral landing",
                    "n/a": "Not airborne, no trick decision",
                },
            },
        }

    def llm_actions(self, answers, state, ctx) -> list:
        a = answers.get("answers", {})
        now = ctx["now"]
        task = ctx.get("task", {})
        target_s = task.get("time_s", 5.0)
        reps_left = self._reps_left(task)
        actions = []

        side = a.get("piste_side", {}).get("choice")
        act = a.get("air_action", {}).get("choice")
        if act == "center":
            joy = (0.0, 0.0)
        elif act == "deflect":
            joy = (TRICK_X, TRICK_Y)
        elif side == "off piste":
            lane = (state.get("player") or {}).get("lane", 0)
            joy = (-0.7 if lane > 0 else 0.7, 0.0)
        elif side == "left":
            joy = (0.4, 0.0)
        elif side == "right":
            joy = (-0.4, 0.0)
        else:
            joy = self._joy
        if joy != self._joy:
            actions.append(a_joystick_xy(joy[0], joy[1]))
            self._joy = joy

        # same blow rhythm as the rulebot; the ramp answer records intent only
        if ctx.get("blowing"):
            if (now - (ctx.get("blow_start") or 0.0)) > target_s + RELEASE_MARGIN_S:
                ctx["blowing"] = False
                ctx["blow_end"] = now
                actions.append(a_pressure(0))
        elif (reps_left is None or reps_left > 0) and \
                (now - (ctx.get("blow_end") or 0.0)) >= IDLE_PAUSE_S:
            ctx["blowing"] = True
            ctx["blow_start"] = now
            actions.append(a_pressure(100.0))
        return actions

    # ------------------------------------------------------------------
    @staticmethod
    def _reps_left(task) -> int | None:
        reps = task.get("reps")
        done = task.get("reps_done")
        if reps is None or done is None:
            return None
        return max(0, reps - done)

    def summary_line(self, state, ctx) -> str:
        p = state.get("player")
        parts = [f"player={p['x']},{p['y']}" if p else "player=-"]
        r = state.get("ramp")
        if r:
            parts.append(f"ramp={r['x']},{r['y']}" + (" band" if r["in_band"] else ""))
        meter = state.get("meter", {})
        vis = meter.get("orange", 0) >= MIN_METER_ORANGE_PX or meter.get("white", 0) >= MIN_METER_WHITE_PX
        parts.append(f"air={'yes' if vis else 'no'} charge={meter.get('charge', 0)}"
                     f" maxcharge={state.get('max_charge', 0)}")
        if state.get("banner"):
            parts.append(f"banner={state['banner']}")
        c = state.get("counters", {})
        parts.append("counters[" + " ".join(f"{k}={v}" for k, v in c.items()) + "]")
        return " ".join(parts)
