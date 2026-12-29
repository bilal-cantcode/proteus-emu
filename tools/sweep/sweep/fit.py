"""fit.py — fit a cascade (or parallel bank) of 2-pole sections to a measured
magnitude response, and emit frames in the shape FilterModel.h already expects.

WHAT IS BEING FITTED, AND WHY THE SHAPE IS SO CONSTRAINED
---------------------------------------------------------
docs/10-rossum-patent.md settles the structure from E-MU's own disclosure: the
filter is two-pole IIR sections with complex-conjugate poles plus an optional
second-order FIR stage for zeros, and a single interpolating variable walks each
coefficient linearly from frame A to frame B. So we are not fitting an arbitrary
filter. We are fitting:

  * a KNOWN number of sections (docs/07 gives every type's pole count), and
  * two endpoint frames, because Freq = 0 is frame A and Freq = max is frame B.

That is what makes this tractable. A general 12-pole fit to a magnitude response
is badly conditioned; a 6-section fit where the section count is known and the
only free values are per-section (frequency, Q, output mix) is not.

TWO FRAMES, ONE ORDERING
------------------------
The hardware morph interpolates coefficient-by-coefficient, which means section i
of frame A becomes section i of frame B. A fit that ordered the sections
differently in the two frames would still match both measured endpoints and then
sweep through nonsense in between. So frame B is warm-started from frame A's
solution and both are sorted the same way, which keeps the correspondence.

GAIN IS NOT FITTED
------------------
A measured response carries an unknown overall level (the sample, the amp, the
output stage). Fitting it as a parameter wastes a degree of freedom and lets the
optimiser trade level against shape. Instead the mean dB offset is removed
analytically at every evaluation and reported separately as makeupGainDb, so the
fit error is a SHAPE error and nothing else.
"""
from __future__ import annotations

import math
from dataclasses import dataclass
from typing import List, Optional, Tuple

import numpy as np
from scipy.optimize import least_squares

from .model import SectionFrame, ModelFrame, frame_response, db

# Bounds kept inside what the engine can actually realise: fastTanW() clamps
# w to 0.45*pi, and poleCoeffsToSvf() clamps to strictly-complex poles.
F_MIN_HZ = 20.0
Q_MIN, Q_MAX = 0.3, 40.0
MIX_LIM = 4.0


def normalise_frame(frame: ModelFrame, base_hz: float, q_mult: float,
                    f_hz: np.ndarray, fs: float, parallel: bool) -> float:
    """Scale a fitted frame so its peak response is 0 dB, returning the dB that
    was taken out.

    The fit is free to make every mix tiny and put 100 dB back as a level offset:
    the shape is identical either way, so the optimiser has no reason to prefer
    sane numbers. The engine does. Mixes of order 1e-6 are a float32 hazard in
    SvfSection::tick(), and a frame whose values are all near zero is impossible
    to read or sanity-check by eye. Scaling is exact -- series multiplies, so
    scaling one section scales the product; parallel sums, so every gain scales
    together -- and the removed level goes to makeupGainDb, which is where the
    engine already expects per-model level trim to live.
    """
    h = np.abs(frame_response(frame, base_hz, q_mult, f_hz, fs, parallel))
    peak = float(np.max(h))
    if not np.isfinite(peak) or peak <= 0.0:
        return 0.0
    scale = 1.0 / peak
    if parallel:
        for sec in frame.s:
            sec.gain *= scale
    else:
        sec = frame.s[0]
        sec.mLP *= scale
        sec.mBP *= scale
        sec.mHP *= scale
    return 20.0 * math.log10(peak)


@dataclass
class FitResult:
    frame: ModelFrame
    rms_db: float
    max_db: float
    makeup_db: float
    n_restarts: int


def _unpack(x: np.ndarray, n: int, parallel: bool) -> ModelFrame:
    """Vector -> ModelFrame. Frequency and Q are fitted in log space, which is the
    space the ear and the coefficient encoding both work in."""
    per = 6 if parallel else 5
    secs = []
    for i in range(n):
        o = i * per
        secs.append(SectionFrame(
            freqRatio=float(2.0 ** x[o + 0]),
            q=float(math.exp(x[o + 1])),
            mLP=float(x[o + 2]),
            mBP=float(x[o + 3]),
            mHP=float(x[o + 4]),
            gain=float(x[o + 5]) if parallel else 1.0,
        ))
    return ModelFrame(s=secs)


def _pack(frame: ModelFrame, parallel: bool) -> np.ndarray:
    out = []
    for s in frame.s:
        out += [math.log2(max(s.freqRatio, 1e-6)), math.log(max(s.q, 1e-6)),
                s.mLP, s.mBP, s.mHP]
        if parallel:
            out.append(s.gain)
    return np.asarray(out, dtype=float)


def _bounds(n: int, parallel: bool, base_hz: float, fs: float) -> Tuple[np.ndarray, np.ndarray]:
    lo_ratio = math.log2(max(F_MIN_HZ / base_hz, 1e-6))
    hi_ratio = math.log2(0.449 * fs / base_hz)
    lo, hi = [], []
    for _ in range(n):
        lo += [lo_ratio, math.log(Q_MIN), -MIX_LIM, -MIX_LIM, -MIX_LIM]
        hi += [hi_ratio, math.log(Q_MAX),  MIX_LIM,  MIX_LIM,  MIX_LIM]
        if parallel:
            lo.append(-MIX_LIM); hi.append(MIX_LIM)
    return np.asarray(lo), np.asarray(hi)


def _residual(x, n, parallel, base_hz, q_mult, f_hz, fs, target_db, weight, reg):
    frame = _unpack(x, n, parallel)
    mdl = db(frame_response(frame, base_hz, q_mult, f_hz, fs, parallel))
    # Remove the overall level analytically: shape error only.
    offset = float(np.average(target_db - mdl, weights=weight))
    r = (mdl + offset - target_db) * np.sqrt(weight)
    if reg > 0.0:
        # Light pull against huge cancelling mix values, which fit the grid and
        # then misbehave between grid points.
        r = np.concatenate([r, reg * x])
    return r


def _seed_from_peaks(f_hz: np.ndarray, target_db: np.ndarray, n: int,
                     base_hz: float, parallel: bool, rng) -> ModelFrame:
    """Seed section centres at the measured peaks, which is where the poles are.

    A resonant 12-pole type has its information in a handful of narrow peaks; a
    uniform seed across the band starts every section in the wrong place and the
    optimiser has no gradient telling it which peak to claim.
    """
    from scipy.signal import find_peaks
    sm = np.convolve(target_db, np.ones(5) / 5.0, mode="same")
    idx, _ = find_peaks(sm, prominence=1.5)
    centres = list(f_hz[idx]) if len(idx) else []
    centres.sort(key=lambda fv: -sm[int(np.argmin(np.abs(f_hz - fv)))])
    centres = centres[:n]
    while len(centres) < n:
        # Spread the remainder logarithmically over the measured band.
        lo, hi = math.log2(f_hz[0]), math.log2(f_hz[-1])
        centres.append(2.0 ** (lo + (hi - lo) * (len(centres) + 0.5) / n))
    centres.sort()
    secs = []
    for i, fc in enumerate(centres):
        secs.append(SectionFrame(
            freqRatio=max(fc, F_MIN_HZ) / base_hz,
            q=float(rng.uniform(0.7, 4.0)),
            mLP=float(rng.uniform(-0.2, 1.0)),
            mBP=float(rng.uniform(-0.2, 1.0)),
            mHP=float(rng.uniform(-0.2, 1.0)),
            gain=(-1.0 if (parallel and i % 2) else 1.0),
        ))
    return ModelFrame(s=secs)


def _corner_hz(f_hz: np.ndarray, target_db: np.ndarray) -> float:
    """Where the response has fallen 3 dB from its loudest region.

    For a lowpass or highpass there are no peaks at all, so peak-seeding has
    nothing to go on and spreads the sections at random across the band. The
    -3 dB point is the one landmark every conventional type does have, and it is
    within an octave of where the poles actually sit.
    """
    top = float(np.max(target_db))
    below = np.where(target_db <= top - 3.0)[0]
    if below.size == 0:
        return float(f_hz[len(f_hz) // 2])
    return float(f_hz[below[0]])


def _structured_seeds(f_hz: np.ndarray, target_db: np.ndarray, n: int,
                      base_hz: float, parallel: bool) -> List[ModelFrame]:
    """Deterministic seeds, one per filter archetype.

    Cheaper and far more reliable than hoping a random restart lands near a
    conventional lowpass: these put the optimiser inside the right basin for the
    LPF/HPF/BPF shapes before any randomness is spent.
    """
    fc = _corner_hz(f_hz, target_db)
    out: List[ModelFrame] = []
    # Butterworth-ish Q ladder for a cascade of n identical-frequency sections.
    qs = [1.0 / (2.0 * math.cos(math.pi * (2 * i + 1) / (4 * n))) for i in range(n)]
    for mix in ((1, 0, 0), (0, 0, 1), (0, 1, 0)):
        secs = []
        for i in range(n):
            secs.append(SectionFrame(
                freqRatio=max(fc, F_MIN_HZ) / base_hz,
                q=min(max(abs(qs[i]), Q_MIN), Q_MAX),
                mLP=float(mix[0]), mBP=float(mix[1]), mHP=float(mix[2]),
                gain=(-1.0 if (parallel and i % 2) else 1.0)))
        out.append(ModelFrame(s=secs))
    return out


def fit_frame(f_hz: np.ndarray, target_db: np.ndarray, n_sections: int,
              fs: float, base_hz: float = 1000.0, q_mult: float = 1.0,
              parallel: bool = False, restarts: int = 24, seed: int = 0,
              warm_start: Optional[ModelFrame] = None,
              reg: float = 1e-3, max_nfev: int = 4000) -> FitResult:
    """Fit one frame. Multi-start, because the problem is not convex."""
    f_hz = np.asarray(f_hz, dtype=float)
    target_db = np.asarray(target_db, dtype=float)
    assert f_hz.shape == target_db.shape and f_hz.size > 8

    # Equal weight per octave: a linear grid would let the top octave, which has
    # most of the bins, decide the whole fit.
    weight = np.gradient(np.log2(f_hz))
    weight = np.maximum(weight, 1e-12)
    weight = weight / weight.sum() * weight.size

    lo, hi = _bounds(n_sections, parallel, base_hz, fs)
    rng = np.random.default_rng(seed)

    best: Optional[Tuple[float, np.ndarray]] = None
    starts: List[ModelFrame] = []
    if warm_start is not None and len(warm_start.s) == n_sections:
        starts.append(warm_start)
    starts.extend(_structured_seeds(f_hz, target_db, n_sections, base_hz, parallel))
    starts.append(_seed_from_peaks(f_hz, target_db, n_sections, base_hz, parallel, rng))
    while len(starts) < restarts:
        starts.append(_seed_from_peaks(f_hz, target_db, n_sections, base_hz, parallel, rng))

    for st in starts:
        x0 = np.clip(_pack(st, parallel), lo, hi)
        try:
            res = least_squares(
                _residual, x0, bounds=(lo, hi), method="trf",
                args=(n_sections, parallel, base_hz, q_mult, f_hz, fs,
                      target_db, weight, reg),
                max_nfev=max_nfev, xtol=1e-12, ftol=1e-12, gtol=1e-12)
        except Exception:
            continue
        r = _residual(res.x, n_sections, parallel, base_hz, q_mult, f_hz, fs,
                      target_db, weight, 0.0)
        cost = float(np.sqrt(np.mean(r ** 2)))
        if best is None or cost < best[0]:
            best = (cost, res.x.copy())

    if best is None:
        raise RuntimeError("every restart failed to converge")

    x = best[1]
    frame = _unpack(x, n_sections, parallel)
    # Sort sections by centre frequency so frame A and frame B stay in step.
    frame.s.sort(key=lambda s: s.freqRatio)

    normalise_frame(frame, base_hz, q_mult, f_hz, fs, parallel)

    mdl = db(frame_response(frame, base_hz, q_mult, f_hz, fs, parallel))
    makeup = float(np.average(target_db - mdl, weights=weight))
    err = (mdl + makeup) - target_db
    rms = float(np.sqrt(np.average(err ** 2, weights=weight)))
    mx = float(np.max(np.abs(err)))
    return FitResult(frame=frame, rms_db=rms, max_db=mx,
                     makeup_db=makeup, n_restarts=len(starts))
