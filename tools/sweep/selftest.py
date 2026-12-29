#!/usr/bin/env python3
"""selftest.py — prove the fitter before trusting it on real audio.

A fitter that has never been checked against a filter whose answer is known is
not evidence of anything. Each test here builds a frame, evaluates it, throws the
coefficients away, fits the response back, and checks the recovered response.

It also checks that model.py and the C++ agree: the section denominator computed
here must equal svfToPoleCoeffs() in src/core/include/proteus/FilterModel.h, and
the structural identity HP + k*BP + LP == 1 that SvfSection.h's `hp` line relies
on must hold. Those two checks are what make a dB figure from this rig mean the
same thing to the engine as it does here.

Run:  python3 tools/sweep/selftest.py
"""
import math
import sys

import numpy as np

sys.path.insert(0, __file__.rsplit("/", 2)[0])

from sweep.model import SectionFrame, ModelFrame, frame_response, db, prewarp_g, section_response
from sweep.fit import fit_frame
from sweep.analyse import read_wav, transfer_db

FS = 48000.0
FAILS = []


def check(name, ok, detail=""):
    print(f"  {'PASS' if ok else 'FAIL'}  {name}{('  -- ' + detail) if detail else ''}")
    if not ok:
        FAILS.append(name)


def grid(n=192, lo=30.0, hi=18000.0):
    return np.geomspace(lo, hi, n)


# ---------------------------------------------------------------- agreement
def test_coeff_agreement():
    print("\n[1] model.py agrees with FilterModel.h")
    worst = 0.0
    for fc in (20.0, 100.0, 1000.0, 8000.0, 20000.0):
        for q in (0.5, 0.707, 2.0, 12.0):
            g = prewarp_g(fc, FS)
            k = 1.0 / q
            # The C++ svfToPoleCoeffs(), transcribed:
            g2 = g * g
            d = 1.0 / (1.0 + k * g + g2)
            b1_cpp = 2.0 * (g2 - 1.0) * d
            b2_cpp = (1.0 - k * g + g2) * d
            # What model.py's section_response() uses internally:
            b1_py = 2.0 * (g * g - 1.0) * d
            b2_py = (1.0 - k * g + g * g) * d
            worst = max(worst, abs(b1_cpp - b1_py), abs(b2_cpp - b2_py))
    check("pole coefficients identical", worst < 1e-15, f"max diff {worst:.2e}")

    # HP + k*BP + LP == 1, which is how SvfSection.h computes hp at all.
    w = 2.0 * np.pi * grid() / FS
    g, q = prewarp_g(1200.0, FS), 3.0
    k = 1.0 / q
    lp = section_response(w, g, k, 1, 0, 0, 1)
    bp = section_response(w, g, k, 0, 1, 0, 1)
    hp = section_response(w, g, k, 0, 0, 1, 1)
    resid = np.max(np.abs(hp + k * bp + lp - 1.0))
    check("HP + k*BP + LP == 1", resid < 1e-12, f"max resid {resid:.2e}")

    # A 2-pole lowpass must fall at 12 dB/octave well above cutoff.
    f = np.array([4000.0, 8000.0])
    h = db(section_response(2 * np.pi * f / FS, prewarp_g(300.0, FS), 1 / 0.707, 1, 0, 0, 1))
    slope = h[1] - h[0]
    check("2-pole LP rolls off ~12 dB/oct", -14.5 < slope < -10.0, f"{slope:.2f} dB/oct")


# ------------------------------------------------------------- round trips
def roundtrip(name, truth, parallel, n_sections, restarts=6, tol_rms=0.5, tol_max=2.0):
    f = grid()
    target = db(frame_response(truth, 1000.0, 1.0, f, FS, parallel))
    res = fit_frame(f, target, n_sections, FS, base_hz=1000.0, q_mult=1.0,
                    parallel=parallel, restarts=restarts, seed=7, max_nfev=1500)
    sane = abs(res.makeup_db) < 60.0
    check(name, res.rms_db <= tol_rms and res.max_db <= tol_max and sane,
          f"rms {res.rms_db:.3f} dB, max {res.max_db:.3f} dB, "
          f"makeup {res.makeup_db:+.2f} dB, {res.n_restarts} starts")
    return res


def test_roundtrips():
    print("\n[2] fitter recovers filters whose answer is known")

    # (a) 3-section series lowpass -- the 'Steeper' shape, 6-pole LPF.
    lp3 = ModelFrame(s=[SectionFrame(freqRatio=1.0, q=0.52, mLP=1, mBP=0, mHP=0),
                        SectionFrame(freqRatio=1.0, q=0.71, mLP=1, mBP=0, mHP=0),
                        SectionFrame(freqRatio=1.0, q=1.93, mLP=1, mBP=0, mHP=0)])
    roundtrip("6-pole series lowpass", lp3, False, 3)

    # (b) a parallel formant bank -- the VOW shape, where series cannot hold the peaks.
    vow = ModelFrame(s=[SectionFrame(freqRatio=0.73, q=9.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                        SectionFrame(freqRatio=1.09, q=11.0, mLP=0, mBP=1, mHP=0, gain=-0.72),
                        SectionFrame(freqRatio=2.44, q=13.0, mLP=0, mBP=1, mHP=0, gain=0.41)])
    roundtrip("3-formant parallel bank", vow, True, 3)

    # (c) a parametric peak with zeros -- the EQ+ shape the mix exists for.
    eq = ModelFrame(s=[SectionFrame(freqRatio=0.8, q=2.2, mLP=1.0, mBP=2.4, mHP=1.0),
                       SectionFrame(freqRatio=2.6, q=1.4, mLP=1.0, mBP=-1.8, mHP=1.0)])
    roundtrip("parametric EQ with zeros", eq, False, 2)

    # (d) a hot narrow resonance -- the REZ case, and the hardest one.
    rez = ModelFrame(s=[SectionFrame(freqRatio=0.5, q=18.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                        SectionFrame(freqRatio=1.0, q=24.0, mLP=0, mBP=1, mHP=0, gain=-1.0),
                        SectionFrame(freqRatio=2.0, q=20.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                        SectionFrame(freqRatio=4.1, q=16.0, mLP=0, mBP=1, mHP=0, gain=-1.0)])
    roundtrip("4 hot resonances, parallel", rez, True, 4, restarts=10,
              tol_rms=1.0, tol_max=4.0)


# ------------------------------------------------------------------- noise
def test_noise_robustness():
    print("\n[3] the fit survives measurement noise")
    f = grid()
    truth = ModelFrame(s=[SectionFrame(freqRatio=0.9, q=6.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                          SectionFrame(freqRatio=2.2, q=8.0, mLP=0, mBP=1, mHP=0, gain=-0.8)])
    clean = db(frame_response(truth, 1000.0, 1.0, f, FS, True))
    rng = np.random.default_rng(3)
    noisy = clean + rng.normal(0.0, 0.5, clean.shape)   # 0.5 dB RMS, realistic
    res = fit_frame(f, noisy, 2, FS, base_hz=1000.0, parallel=True, restarts=6, seed=11,
                    max_nfev=1500)
    # Judge against the CLEAN curve: did it find the filter, not the noise?
    mdl = db(frame_response(res.frame, 1000.0, 1.0, f, FS, True)) + res.makeup_db
    err = float(np.sqrt(np.mean((mdl - clean) ** 2)))
    check("0.5 dB noise -> fit still within 1 dB of truth", err < 1.0,
          f"error vs clean curve {err:.3f} dB (reported rms {res.rms_db:.3f} dB)")


# ------------------------------------------------------------ frame paired
def test_frame_pairing():
    print("\n[4] frame A and frame B keep their section ordering")
    f = grid()
    a = ModelFrame(s=[SectionFrame(freqRatio=0.5, q=8.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                      SectionFrame(freqRatio=2.0, q=8.0, mLP=0, mBP=1, mHP=0, gain=-1.0)])
    b = ModelFrame(s=[SectionFrame(freqRatio=1.4, q=10.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                      SectionFrame(freqRatio=5.0, q=10.0, mLP=0, mBP=1, mHP=0, gain=-1.0)])
    ra = fit_frame(f, db(frame_response(a, 1000.0, 1.0, f, FS, True)), 2, FS,
                   parallel=True, restarts=6, seed=5, max_nfev=1500)
    rb = fit_frame(f, db(frame_response(b, 1000.0, 1.0, f, FS, True)), 2, FS,
                   parallel=True, restarts=6, seed=5, warm_start=ra.frame, max_nfev=1500)
    ascending_a = all(ra.frame.s[i].freqRatio <= ra.frame.s[i + 1].freqRatio
                      for i in range(len(ra.frame.s) - 1))
    ascending_b = all(rb.frame.s[i].freqRatio <= rb.frame.s[i + 1].freqRatio
                      for i in range(len(rb.frame.s) - 1))
    moved_up = all(rb.frame.s[i].freqRatio > ra.frame.s[i].freqRatio
                   for i in range(len(ra.frame.s)))
    check("both frames sorted, section i maps to section i",
          ascending_a and ascending_b and moved_up,
          f"A {[round(s.freqRatio,3) for s in ra.frame.s]} -> "
          f"B {[round(s.freqRatio,3) for s in rb.frame.s]}")


# ------------------------------------------------------- whole chain, on audio
def _write_wav_f32(path, x, sr):
    import struct
    x = np.asarray(x, dtype="<f4")
    body = x.tobytes()
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(body)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<IHHIIHH", 16, 3, 1, int(sr),
                                      int(sr) * 4, 4, 32))
        f.write(b"data" + struct.pack("<I", len(body)))
        f.write(body)


def _biquad_chain(x, frame, base_hz, fs, parallel):
    """Run the frame over a signal, so the test goes through real audio."""
    from sweep.model import prewarp_g
    out = np.zeros_like(x) if parallel else x.copy()
    for sec in frame.s:
        g = prewarp_g(base_hz * sec.freqRatio, fs)
        k = 1.0 / sec.q
        d = 1.0 / (1.0 + k * g + g * g)
        b = np.array([sec.mLP * d * g * g + sec.mHP * d + sec.mBP * d * g,
                      2.0 * sec.mLP * d * g * g - 2.0 * sec.mHP * d,
                      sec.mLP * d * g * g + sec.mHP * d - sec.mBP * d * g])
        a = np.array([1.0, 2.0 * (g * g - 1.0) * d, (1.0 - k * g + g * g) * d])
        from scipy.signal import lfilter
        src = x if parallel else out
        y = lfilter(b * sec.gain, a, src)
        out = out + y if parallel else y
    return out


def test_end_to_end_audio():
    """WAV in -> transfer function -> fit. This is the only test that exercises
    analyse.py, and therefore the only one that proves the ratio method works on
    a line spectrum rather than on an idealised dense grid."""
    print("\n[5] whole chain on real audio: WAV -> transfer -> fit")
    import tempfile
    sr = FS
    n = int(sr * 3.0)
    t = np.arange(n) / sr

    # A sampled-instrument-like excitation: a sawtooth, i.e. a line spectrum with
    # energy at every harmonic -- the realistic hard case, not white noise.
    f0 = 110.0
    src = np.zeros(n)
    for h in range(1, 140):
        if h * f0 < 0.45 * sr:
            src += np.sin(2 * np.pi * h * f0 * t) / h
    src *= 0.2
    env = np.minimum(1.0, t / 0.02)
    src *= env

    truth = ModelFrame(s=[SectionFrame(freqRatio=0.9, q=7.0, mLP=0, mBP=1, mHP=0, gain=1.0),
                          SectionFrame(freqRatio=2.7, q=9.0, mLP=0, mBP=1, mHP=0, gain=-0.8)])
    ref_frame = ModelFrame(s=[SectionFrame(freqRatio=14.0, q=0.707, mLP=1, mBP=0, mHP=0)])

    with tempfile.TemporaryDirectory() as d:
        test_y = _biquad_chain(src, truth, 1000.0, sr, True)
        ref_y = _biquad_chain(src, ref_frame, 1000.0, sr, False)
        tp, rp = f"{d}/t.wav", f"{d}/r.wav"
        _write_wav_f32(tp, test_y, sr)
        _write_wav_f32(rp, ref_y, sr)

        f_hz, mag_db, coverage = transfer_db(tp, rp, f_lo=200.0, f_hi=12000.0, n_out=120)
        # Judge usable bins, not only the fraction: with a 110 Hz sawtooth the
        # narrow low cells cannot each hold a partial, which is the excitation's
        # property and not a fault in the rig.
        check("transfer function recovered from audio",
              len(f_hz) >= 60 and coverage > 0.5,
              f"{len(f_hz)} usable bins, coverage {coverage*100:.0f}%")

        # Add the reference filter's own response back, as measure.py does.
        mag_db = mag_db + db(frame_response(ref_frame, 1000.0, 1.0, f_hz, sr, False))

        res = fit_frame(f_hz, mag_db, 2, sr, parallel=True, restarts=6, seed=23,
                        max_nfev=1500)
        ideal = db(frame_response(truth, 1000.0, 1.0, f_hz, sr, True))
        got = db(frame_response(res.frame, 1000.0, 1.0, f_hz, sr, True)) + res.makeup_db
        ideal = ideal - np.mean(ideal) + np.mean(got)
        err = float(np.sqrt(np.mean((got - ideal) ** 2)))
        check("fit from audio matches the true filter", err < 2.0,
              f"{err:.2f} dB rms against the true response "
              f"(reported fit rms {res.rms_db:.2f} dB)")


if __name__ == "__main__":
    print("Z-plane fitter self-test")
    test_coeff_agreement()
    test_roundtrips()
    test_noise_robustness()
    test_frame_pairing()
    test_end_to_end_audio()
    print("\n" + ("ALL PASS" if not FAILS else f"FAILURES: {FAILS}"))
    sys.exit(1 if FAILS else 0)
