"""model.py — the engine's filter model, in Python, for fitting against.

This mirrors src/core/include/proteus/SvfSection.h and FilterModel.h EXACTLY.
If the two ever disagree, a fit that looks good here will sound wrong there, so
the section transfer function below is derived from the same structure the C++
runs, not from a textbook biquad:

    v3 = v0 - s2
    v1 = r*s1 + a2*v3          (bandpass)
    v2 = s2 + a2*s1 + a3*v3    (lowpass)
    hp = v0 - k*v1 - v2        (highpass)
    out = gain * (mLP*v2 + mBP*v1 + mHP*hp)

which is the TPT/trapezoidal SVF with g = tan(pi*fc/fs) prewarped. Its analogue
prototypes are LP = 1/(s^2+ks+1), BP = s/(s^2+ks+1), HP = s^2/(s^2+ks+1), and
HP + k*BP + LP == 1 holds, as the code's `hp` line asserts structurally.

Applying the bilinear transform with g already prewarped gives, for
d = 1/(1 + k*g + g^2):

    LP(z) = d*g*g*(1 + 2z^-1 +  z^-2) / D(z)
    BP(z) = d*g    *(1        -  z^-2) / D(z)
    HP(z) = d      *(1 - 2z^-1 + z^-2) / D(z)
    D(z)  = 1 + b1 z^-1 + b2 z^-2
    b1    = 2*(g*g - 1)*d
    b2    = (1 - k*g + g*g)*d

and those b1/b2 are term-for-term what svfToPoleCoeffs() in FilterModel.h
returns, which is the check that this file and the engine agree.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field, asdict
from typing import List

import numpy as np

K_MAX_SECTIONS = 6


@dataclass
class SectionFrame:
    """One 2-pole section of one frame. Normalised, exactly as the C++ struct."""
    freqRatio: float = 1.0      # multiple of the model's base frequency
    q: float = 0.70710678       # section Q before the Q knob's multiplier
    mLP: float = 1.0            # output mix -- this is what makes the zeros
    mBP: float = 0.0
    mHP: float = 0.0
    gain: float = 1.0           # signed; alternating on adjacent formants


@dataclass
class ModelFrame:
    s: List[SectionFrame] = field(default_factory=list)


def section_response(w: np.ndarray, g: float, k: float,
                     mLP: float, mBP: float, mHP: float, gain: float) -> np.ndarray:
    """Complex response of ONE section at normalised radian frequencies w = 2*pi*f/fs."""
    z1 = np.exp(-1j * w)
    z2 = z1 * z1
    d = 1.0 / (1.0 + k * g + g * g)
    num = (mLP * d * g * g * (1.0 + 2.0 * z1 + z2)
           + mBP * d * g * (1.0 - z2)
           + mHP * d * (1.0 - 2.0 * z1 + z2))
    b1 = 2.0 * (g * g - 1.0) * d
    b2 = (1.0 - k * g + g * g) * d
    den = 1.0 + b1 * z1 + b2 * z2
    return gain * num / den


def prewarp_g(fc_hz: float, fs: float) -> float:
    """g = tan(pi*fc/fs), clamped the way fastTanW() clamps it in the engine."""
    w = math.pi * fc_hz / fs
    wmax = 0.45 * math.pi
    w = min(max(w, 1.0e-6), wmax)
    return math.tan(w)


def frame_response(frame: ModelFrame, base_hz: float, q_mult: float,
                   f_hz: np.ndarray, fs: float, parallel: bool) -> np.ndarray:
    """Complex response of a whole frame: sections in series or summed in parallel.

    q_mult is the Q knob's multiplier, applied to every section's Q. The hardware
    latches Q at note-on (docs/05), so within one render it is a constant -- which
    is exactly why it can be a scalar here.
    """
    w = 2.0 * np.pi * f_hz / fs
    total = None
    for sec in frame.s:
        fc = base_hz * sec.freqRatio
        fc = min(max(fc, 1.0), 0.449 * fs)          # keep inside fastTanW's range
        qq = max(sec.q * q_mult, 0.05)
        g = prewarp_g(fc, fs)
        k = 1.0 / qq
        h = section_response(w, g, k, sec.mLP, sec.mBP, sec.mHP, sec.gain)
        if total is None:
            total = h
        elif parallel:
            total = total + h
        else:
            total = total * h
    if total is None:
        return np.ones_like(w, dtype=complex)
    return total


def db(x: np.ndarray, floor_db: float = -140.0) -> np.ndarray:
    """Magnitude in dB with a floor, so deep notches cannot produce -inf."""
    mag = np.abs(x)
    out = 20.0 * np.log10(np.maximum(mag, 10.0 ** (floor_db / 20.0)))
    return out
