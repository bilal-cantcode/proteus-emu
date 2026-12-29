#!/usr/bin/env python3
"""verify_rig.py — point the whole rig at a plugin whose answer is known and
check that it comes back.

    python3 tools/sweep/verify_rig.py --config tools/sweep/config.refplug.json

selftest.py proves the fitter in isolation, on synthetic curves and synthetic
WAVs. This proves the REST of it: Wine, the 32-bit host, the MIDI note and CC
path, the offline render, the WAV writer, the ratio against a reference render
and the analytic reference correction -- the parts that a pure-Python test cannot
reach. It measures tools/sweep/host/refplug.dll, whose filter is written down in
refplug_truth.json, and compares.

Run this before believing any number measured from Proteus VX. If the rig cannot
recover a filter it is standing right next to, a disagreement with Proteus VX
tells you nothing about Proteus VX.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import numpy as np

from measure import measure_target
from sweep.model import ModelFrame, SectionFrame, frame_response, db
from sweep.render import HostConfig

# WHAT IS AND IS NOT WORTH COMPARING
#
# A section's `gain` on its own is NOT identifiable, and an early version of this
# script wrongly treated it as if it were. `gain` multiplies the output mix, so
# (gain 2, mBP 0.5) and (gain 1, mBP 1) are the same filter; the optimiser has no
# reason to prefer either. Comparing gain alone therefore reports a large error
# for a fit that is in fact correct, which is exactly what happened here.
#
# What IS identifiable, and what the engine actually reproduces, is the RESPONSE.
# So the primary check is the fitted frame's magnitude curve against the known
# filter's magnitude curve, in dB. Centre frequencies are compared too because
# they are well determined and are the thing a wrong fit gets wrong first; Q is
# compared loosely, since peak width is read off fewer points.
TOL_RATIO_PCT   = 3.0
TOL_Q_PCT       = 25.0
TOL_RESPONSE_DB = 1.0
TOL_FIT_DB      = 1.5


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", required=True)
    ap.add_argument("--truth", default=None)
    ap.add_argument("--out", default=None)
    args = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    truth_path = args.truth or os.path.join(here, "refplug_truth.json")
    with open(truth_path) as f:
        truth = json.load(f)
    with open(args.config) as f:
        conf = json.load(f)

    h = conf["host"]
    cfg = HostConfig(wine=h["wine"], wine_prefix=h["wine_prefix"],
                     host_exe=h["host_exe"], plugin=h["plugin"],
                     work_dir=h["work_dir"],
                     sample_rate=float(h.get("sample_rate", 48000.0)))
    os.makedirs(cfg.work_dir, exist_ok=True)
    outdir = args.out or os.path.join(cfg.work_dir, "verify")
    os.makedirs(outdir, exist_ok=True)

    print("verifying the measurement rig against a known filter")
    doc = measure_target(cfg, conf["targets"][0], conf, outdir)

    # Frame B is rendered at Freq CC max, so its base frequency is the truth
    # file's baseHzAtFreqCc127 and the fitted freqRatios should be the truth's
    # freqRatios directly. Frame A is at CC 0, scaled by the base ratio.
    base_hi = float(truth["baseHzAtFreqCc127"])
    base_lo = float(truth["baseHzAtFreqCc0"])
    expect = {
        "b": [(s["freqRatio"], s["q"], s["gain"]) for s in truth["s"]],
        "a": [(s["freqRatio"] * base_lo / base_hi, s["q"], s["gain"]) for s in truth["s"]],
    }

    fails = []
    parallel = doc["topology"] == "Parallel"
    q_mult = float(truth.get("qMultAtMeasuredPoint", 1.0))
    f_hz = np.geomspace(40.0, 16000.0, 400)

    def pct(got, want):
        return abs(got - want) / abs(want) * 100.0 if want else abs(got) * 100.0

    for lab in ("a", "b"):
        got = doc[lab]["s"]
        want = expect[lab]
        if len(got) != len(want):
            fails.append(f"frame {lab}: {len(got)} sections, expected {len(want)}")
            continue

        # The real check: does the fitted frame have the known filter's response?
        got_frame = ModelFrame(s=[SectionFrame(**{k: s[k] for k in
                                 ("freqRatio", "q", "mLP", "mBP", "mHP", "gain")})
                                  for s in got])
        want_frame = ModelFrame(s=[SectionFrame(freqRatio=wr, q=wq, mLP=0.0,
                                                mBP=1.0, mHP=0.0, gain=wg)
                                   for (wr, wq, wg) in want])
        gdb = db(frame_response(got_frame, 1000.0, q_mult, f_hz, cfg.sample_rate, parallel))
        wdb = db(frame_response(want_frame, 1000.0, q_mult, f_hz, cfg.sample_rate, parallel))
        gdb = gdb - np.mean(gdb) + np.mean(wdb)          # level is carried separately
        resp_err = float(np.sqrt(np.mean((gdb - wdb) ** 2)))
        resp_ok = resp_err <= TOL_RESPONSE_DB
        print(f"  frame {lab} response: {resp_err:.2f} dB rms against the known "
              f"filter  {'ok' if resp_ok else 'OUT OF TOLERANCE'}")
        if not resp_ok:
            fails.append(f"frame {lab} response ({resp_err:.2f} dB)")

        for i, (gs, (wr, wq, wg)) in enumerate(zip(got, want)):
            e_ratio = pct(gs["freqRatio"], wr)
            e_q = pct(gs["q"], wq)
            ok = e_ratio <= TOL_RATIO_PCT and e_q <= TOL_Q_PCT
            print(f"    section {i}: freqRatio {gs['freqRatio']:.4f} vs {wr:.4f} "
                  f"({e_ratio:4.1f}%)   Q {gs['q']:.2f} vs {wq:.2f} ({e_q:4.1f}%)   "
                  f"{'ok' if ok else 'OUT OF TOLERANCE'}")
            if not ok:
                fails.append(f"frame {lab} section {i}")

    if doc["fitErrorDb"] > TOL_FIT_DB:
        fails.append(f"fit error {doc['fitErrorDb']:.2f} dB > {TOL_FIT_DB} dB")
    print(f"  reported fit error: {doc['fitErrorDb']:.3f} dB")

    if fails:
        print(f"\nRIG VERIFICATION FAILED: {fails}")
        return 1
    print("\nRIG VERIFIED -- the chain recovers a known filter, so a number "
          "measured from Proteus VX can be believed to roughly this accuracy.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
