#!/usr/bin/env python3
"""measure.py — measure one or more Z-plane filter types and emit fitted frames.

    python3 tools/sweep/measure.py --config tools/sweep/config.example.json

WHAT A MEASUREMENT IS HERE
--------------------------
For each filter type, two renders matter above all others:

    Freq at minimum  -> frame A
    Freq at maximum  -> frame B

because Freq IS the morph axis (docs/05) and the two extremes are the two
coefficient frames the hardware interpolates between. Intermediate Freq values
are rendered too, but as a CHECK on the interpolation law rather than as fitting
data: if frames A and B are right and the patent's linear-interpolation-of-
log-coded-coefficients is right, the midpoints follow with no further freedom.
Fitting the midpoints as well would let a wrong pair of frames hide behind a
flattering average.

MAKING THE MEASUREMENT ABSOLUTE
-------------------------------
Every render is `sample x filter x envelope x output stage`, so a single render
says nothing about the filter alone. Dividing a test render by a reference render
of the same preset and note cancels everything the two have in common. But a
ratio against frame A would only ever give B relative to A, and both would stay
unknown.

So the reference is a render whose filter response we can compute exactly: one of
the 13 tier-A conventional types (docs/07), wide open, where the topology is
textbook rather than approximate. Its known response is then added back, which
turns the ratio into an absolute response. `reference_model` in the config names
that filter and its setting; get it wrong and every fitted frame is wrong by that
filter's response, which is precisely why it is stated in the file and recorded in
the output rather than assumed.
"""
from __future__ import annotations

import argparse
import datetime
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from sweep.analyse import transfer_db, transfer_db_multi
from sweep.emit import build_model_json, write_model_json
from sweep.fit import fit_frame
from sweep.model import ModelFrame, SectionFrame, frame_response, db
from sweep.render import HostConfig, RenderSpec, render, probe


def reference_correction_db(spec: dict, f_hz: np.ndarray, fs: float) -> np.ndarray:
    """The reference filter's own response, to be added back to the ratio.

    Expressed with the same SectionFrame values the engine uses, so the
    correction is the engine's own idea of that filter and not a second model
    that might disagree with it.
    """
    if not spec:
        return np.zeros_like(f_hz)
    secs = [SectionFrame(**s) for s in spec["sections"]]
    frame = ModelFrame(s=secs)
    return db(frame_response(frame, float(spec.get("baseHz", 1000.0)),
                             float(spec.get("qMult", 1.0)),
                             f_hz, fs, bool(spec.get("parallel", False))))


def measure_target(cfg: HostConfig, tgt: dict, conf: dict, outdir: str,
                   verbose: bool = True) -> dict:
    freq_cc = int(conf["freq_cc"])
    q_cc = int(conf["q_cc"])
    q_positions = conf.get("q_positions", [0])
    freq_a = int(conf.get("freq_min", 0))
    freq_b = int(conf.get("freq_max", 127))
    checks = [int(v) for v in conf.get("freq_checks", [32, 64, 96])]
    ref_prog = conf["reference_program"]
    ref_freq = int(conf.get("reference_freq", 127))

    name = tgt["name"]
    # A list of notes, not one: see transfer_db_multi() for why one note cannot
    # resolve a resonance narrower than its own harmonic spacing.
    notes = tgt.get("notes", conf.get("notes"))
    if not notes:
        notes = [int(tgt.get("note", conf.get("note", 60)))]
    notes = [int(n) for n in notes]
    prog = int(tgt["program"])
    poles = int(tgt["poles"])
    sections = max(1, poles // 2)
    parallel = bool(tgt.get("parallel", tgt.get("class") in ("VOW", "REZ")))

    tag = name.replace(" ", "_")
    q_mult_used = float(q_positions[0]) / 127.0 * float(conf.get("q_scale", 8.0)) + 1.0

    # Reference: a tier-A filter, wide open, same notes, same sample.
    ref_wavs = {}
    for nn in notes:
        rw, ref_peak = render(cfg, RenderSpec(
            out_name=f"{tag}_ref_n{nn}.wav", note=nn, program=ref_prog,
            ccs=[(freq_cc, ref_freq), (q_cc, 0)]))
        if ref_peak <= 1e-7:
            raise RuntimeError(
                f"{name}: the reference render at note {nn} is silent "
                f"(peak={ref_peak:.2e}). That means no bank/preset is loaded, not "
                "that the filter is closed. Fix the bank before trusting anything "
                "downstream.")
        ref_wavs[nn] = rw

    results = {}
    for label, fval in (("a", freq_a), ("b", freq_b)):
        pairs, peak = [], 0.0
        for nn in notes:
            wav, pk = render(cfg, RenderSpec(
                out_name=f"{tag}_{label}_n{nn}.wav", note=nn, program=prog,
                ccs=[(q_cc, int(q_positions[0])), (freq_cc, fval)]))
            peak = max(peak, pk)
            pairs.append((wav, ref_wavs[nn]))
        f_hz, mag_db, coverage = transfer_db_multi(pairs)
        if coverage < 0.5:
            print(f"  WARNING {name} frame {label}: only {coverage*100:.0f}% of the "
                  f"band had usable reference energy; the excitation is too dull.")
        mag_db = mag_db + reference_correction_db(conf.get("reference_model", {}),
                                                 f_hz, cfg.sample_rate)
        results[label] = (f_hz, mag_db, coverage, peak)

    fa_f, fa_db, cov_a, pk_a = results["a"]
    res_a = fit_frame(fa_f, fa_db, sections, cfg.sample_rate,
                      parallel=parallel, restarts=int(conf.get("restarts", 16)),
                      q_mult=q_mult_used, seed=17)
    fb_f, fb_db, cov_b, pk_b = results["b"]
    res_b = fit_frame(fb_f, fb_db, sections, cfg.sample_rate,
                      parallel=parallel, restarts=int(conf.get("restarts", 16)),
                      q_mult=q_mult_used, seed=17, warm_start=res_a.frame)

    # The reported figure is the WORSE of the two frames, not their average: a
    # model is only as good as its weaker endpoint, and the morph spends time at
    # both.
    fit_err = max(res_a.rms_db, res_b.rms_db)

    doc = build_model_json(
        name=name, index=int(tgt["id"]), cls=tgt.get("class", "LPF"),
        poles=poles, sections=sections, parallel=parallel,
        frame_a=res_a.frame, frame_b=res_b.frame,
        fit_error_db=fit_err,
        makeup_db=0.5 * (res_a.makeup_db + res_b.makeup_db),
        in_loop_saturation=bool(tgt.get("inLoopSaturation", False)),
        input_drive=float(tgt.get("inputDrive", 0.0)),
        measurement={
            "measuredUtc": datetime.datetime.now(datetime.timezone.utc)
                           .strftime("%Y-%m-%dT%H:%M:%SZ"),
            "method": "black-box: MIDI in, rendered WAV out, ratio against a "
                      "tier-A reference filter whose response is added back",
            "sampleRateHz": cfg.sample_rate,
            "notes": notes,
            "program": prog,
            "referenceProgram": ref_prog,
            "freqCc": freq_cc, "qCc": q_cc,
            "freqA": freq_a, "freqB": freq_b,
            "qPosition": int(q_positions[0]),
            "bandCoverageA": round(cov_a, 3),
            "bandCoverageB": round(cov_b, 3),
            "rmsErrorDbFrameA": round(res_a.rms_db, 4),
            "rmsErrorDbFrameB": round(res_b.rms_db, 4),
            "maxErrorDbFrameA": round(res_a.max_db, 4),
            "maxErrorDbFrameB": round(res_b.max_db, 4),
            "freqCheckPoints": checks,
        })

    path = os.path.join(outdir, f"{tag.lower()}.json")
    write_model_json(path, doc)
    if verbose:
        print(f"  {name:<14} sections={sections} {'parallel' if parallel else 'series':<8} "
              f"A rms={res_a.rms_db:6.2f} dB  B rms={res_b.rms_db:6.2f} dB  "
              f"coverage={min(cov_a, cov_b)*100:3.0f}%  -> {path}")
    return doc


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", required=True)
    ap.add_argument("--out", default="resources/zplane")
    ap.add_argument("--only", default=None, help="comma-separated filter names")
    ap.add_argument("--probe", action="store_true",
                    help="print the plugin's identity and exit")
    args = ap.parse_args()

    with open(args.config) as f:
        conf = json.load(f)

    h = conf["host"]
    cfg = HostConfig(wine=h["wine"], wine_prefix=h["wine_prefix"],
                     host_exe=h["host_exe"], plugin=h["plugin"],
                     work_dir=h["work_dir"],
                     sample_rate=float(h.get("sample_rate", 48000.0)),
                     block_size=int(h.get("block_size", 512)),
                     chunk=h.get("chunk"))
    os.makedirs(cfg.work_dir, exist_ok=True)

    if args.probe:
        print(probe(cfg))
        return 0

    only = set(s.strip() for s in args.only.split(",")) if args.only else None
    targets = [t for t in conf["targets"] if only is None or t["name"] in only]
    if not targets:
        print("no matching targets", file=sys.stderr)
        return 2

    print(f"measuring {len(targets)} filter type(s)")
    failures = []
    for tgt in targets:
        try:
            measure_target(cfg, tgt, conf, args.out)
        except Exception as exc:                       # keep going, report at the end
            print(f"  {tgt['name']:<14} FAILED: {exc}")
            failures.append((tgt["name"], str(exc)))

    if failures:
        print(f"\n{len(failures)} of {len(targets)} failed:")
        for n, e in failures:
            print(f"  {n}: {e.splitlines()[0]}")
        return 1
    print("\nall targets measured")
    return 0


if __name__ == "__main__":
    sys.exit(main())
