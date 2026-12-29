"""analyse.py — turn rendered WAVs into a filter magnitude response.

THE PROBLEM THIS SOLVES
-----------------------
Proteus VX is a sampler, not a filter plugin: there is no audio input, so you
cannot feed it a sweep and read the filter off the output. Whatever comes out is

    source sample  x  filter  x  amp envelope  x  output stage

and only the middle term is wanted. Measuring the output alone would hand the
fitter the sample's own spectrum and it would dutifully fit that.

So every measurement is a RATIO of two renders that differ in exactly one thing:
the Freq (or Q) setting under test, against a reference render of the same note,
same preset, same sample, with the filter at a known reference setting. Dividing
the two spectra cancels the sample, the envelope and the output stage exactly,
because they are identical in both renders. What is left is the filter's response
relative to the reference setting.

That is also why the rig renders to file rather than playing live: the two renders
must be sample-for-sample comparable, which an offline render guarantees and a
live capture does not.

WHY WELCH AND NOT A PLAIN FFT
-----------------------------
The excitation is a sampled instrument tone, so its spectrum is a line spectrum,
not flat. Between its partials there is no energy, and a ratio there is noise
divided by noise. Averaging periodograms over the sustain reduces the variance,
and `coherence_mask` then DISCARDS the bins where the reference has too little
energy to say anything, rather than feeding the fitter a made-up number. A fit
over 300 trustworthy bins beats a fit over 2000 where half are fabricated.
"""
from __future__ import annotations

import struct
import wave
from dataclasses import dataclass
from typing import Optional, Tuple

import numpy as np


# ------------------------------------------------------------------- wav io
def read_wav(path: str) -> Tuple[np.ndarray, float]:
    """Read a WAV as float32 (channels, frames). Handles 16/24/32-bit PCM and
    32-bit float, because the host writes float and other tools may not."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError(f"{path}: not a RIFF/WAVE file")

    pos, fmt, nch, sr, bits = 12, None, 0, 0.0, 0
    samples = None
    while pos + 8 <= len(data):
        cid = data[pos:pos + 4]
        csz = struct.unpack("<I", data[pos + 4:pos + 8])[0]
        body = data[pos + 8:pos + 8 + csz]
        if cid == b"fmt ":
            fmt, nch, sr_i, _, _, bits = struct.unpack("<HHIIHH", body[:16])
            sr = float(sr_i)
        elif cid == b"data":
            samples = body
        pos += 8 + csz + (csz & 1)

    if fmt is None or samples is None:
        raise ValueError(f"{path}: missing fmt or data chunk")

    if fmt == 3 and bits == 32:
        x = np.frombuffer(samples, dtype="<f4").astype(np.float64)
    elif fmt == 1 and bits == 16:
        x = np.frombuffer(samples, dtype="<i2").astype(np.float64) / 32768.0
    elif fmt == 1 and bits == 32:
        x = np.frombuffer(samples, dtype="<i4").astype(np.float64) / 2147483648.0
    elif fmt == 1 and bits == 24:
        b = np.frombuffer(samples, dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        v = (b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16))
        v = np.where(v & 0x800000, v - 0x1000000, v)
        x = v.astype(np.float64) / 8388608.0
    else:
        raise ValueError(f"{path}: unsupported format {fmt} / {bits} bit")

    nch = max(nch, 1)
    usable = (x.size // nch) * nch
    return x[:usable].reshape(-1, nch).T, sr


@dataclass
class Spectrum:
    f_hz: np.ndarray
    power: np.ndarray     # averaged periodogram
    sr: float


def welch_power(x: np.ndarray, sr: float, nfft: int = 16384,
                overlap: float = 0.75, skip_s: float = 0.15,
                take_s: Optional[float] = None) -> Spectrum:
    """Averaged periodogram over the sustain.

    skip_s drops the attack: during it the amp envelope and the filter envelope
    are both moving, so those blocks describe a different filter than the sustain
    does, and averaging them in would smear the very peaks being measured.
    """
    if x.ndim > 1:
        x = x.mean(axis=0)
    i0 = int(skip_s * sr)
    i1 = x.size if take_s is None else min(x.size, i0 + int(take_s * sr))
    seg = x[i0:i1]
    if seg.size < nfft:
        seg = np.pad(seg, (0, nfft - seg.size))

    win = np.hanning(nfft)
    step = max(1, int(nfft * (1.0 - overlap)))
    acc = np.zeros(nfft // 2 + 1)
    n = 0
    for s in range(0, seg.size - nfft + 1, step):
        blk = seg[s:s + nfft] * win
        acc += np.abs(np.fft.rfft(blk)) ** 2
        n += 1
    if n == 0:
        acc = np.abs(np.fft.rfft(seg[:nfft] * win)) ** 2
        n = 1
    acc /= n
    f = np.fft.rfftfreq(nfft, 1.0 / sr)
    return Spectrum(f_hz=f, power=acc, sr=sr)


def transfer_db(test_wav: str, ref_wav: str, *, nfft: int = 16384,
                f_lo: float = 30.0, f_hi: float = 18000.0,
                snr_db: float = 60.0, n_out: int = 240
                ) -> Tuple[np.ndarray, np.ndarray, float]:
    """|test| / |reference| in dB, on a log frequency grid.

    Returns (f_hz, mag_db, coverage) where coverage is the fraction of the
    requested log-frequency grid that had enough reference energy to be believed.
    A low coverage number is the rig telling you the excitation was too dull for
    this filter, not a reason to fit anyway. Note that with a line-spectrum
    excitation coverage is also bounded from above by the harmonic spacing: grid
    cells narrower than f0 cannot all contain a partial, so judge a measurement
    by the NUMBER of usable bins as well as by the fraction.
    """
    xt, srt = read_wav(test_wav)
    xr, srr = read_wav(ref_wav)
    if abs(srt - srr) > 1e-6:
        raise ValueError("sample rates differ between test and reference")

    st = welch_power(xt, srt, nfft=nfft)
    sr_ = welch_power(xr, srr, nfft=nfft)

    # Keep only bins where the REFERENCE has real energy. Everything else is a
    # ratio of noise to noise.
    #
    # snr_db is deliberately WIDE (60 dB, not 20). A sampled instrument tone is a
    # line spectrum whose harmonics fall away steeply -- by the 100th harmonic of
    # a sawtooth they are already ~40 dB down -- and they are all perfectly good
    # measurement points. A narrow gate here silently discards most of the band
    # and leaves the fitter a handful of bins near the fundamental, which is how
    # you get a confident fit to almost no data. The floor only needs to sit
    # above the numerical noise of a 32-bit float render.
    band = (sr_.f_hz >= f_lo) & (sr_.f_hz <= f_hi)
    ref_peak = np.max(sr_.power[band]) if band.any() else 0.0
    floor = ref_peak * 10.0 ** (-snr_db / 10.0) if ref_peak > 0 else np.inf
    good = band & (sr_.power > floor)

    ratio_db = np.full(sr_.f_hz.shape, np.nan)
    ratio_db[good] = 10.0 * np.log10(st.power[good] / sr_.power[good])

    # Resample onto a log grid by averaging the trusted bins inside each cell.
    edges = np.geomspace(f_lo, f_hi, n_out + 1)
    centres = np.sqrt(edges[:-1] * edges[1:])
    out = np.full(n_out, np.nan)
    for i in range(n_out):
        sel = good & (sr_.f_hz >= edges[i]) & (sr_.f_hz < edges[i + 1])
        if sel.any():
            out[i] = float(np.nanmean(ratio_db[sel]))

    keep = ~np.isnan(out)
    coverage = float(keep.sum()) / n_out
    return centres[keep], out[keep], coverage


def transfer_db_multi(pairs, *, nfft: int = 16384, f_lo: float = 30.0,
                      f_hi: float = 18000.0, snr_db: float = 60.0,
                      n_out: int = 240) -> Tuple[np.ndarray, np.ndarray, float]:
    """Combine several (test_wav, reference_wav) pairs into one response.

    WHY SEVERAL NOTES ARE NEEDED, NOT JUST ONE
    A sampled tone excites only its own harmonics, spaced f0 apart. A resonance
    narrower than that spacing falls between the teeth of the comb and simply is
    not measured: at a 110 Hz note, a Q = 9 peak at 225 Hz has a 25 Hz bandwidth
    and perhaps one partial anywhere near it, so its height and width are
    guesswork. Rendering the same filter setting at several notes interleaves
    several combs, and their union covers the band densely enough to pin the peak
    down. This is why the rig renders a chord's worth of notes per setting rather
    than one, and why `notes` in the config is a list.

    Each pair must differ from the others ONLY in pitch: same filter setting,
    same reference setting, so every pair measures the same filter.
    """
    fs_all, db_all = [], []
    for test_wav, ref_wav in pairs:
        f, d, _ = transfer_db(test_wav, ref_wav, nfft=nfft, f_lo=f_lo, f_hi=f_hi,
                              snr_db=snr_db, n_out=n_out * 3)
        fs_all.append(f)
        db_all.append(d)
    if not fs_all:
        raise ValueError("no measurement pairs supplied")

    f_cat = np.concatenate(fs_all)
    d_cat = np.concatenate(db_all)
    order = np.argsort(f_cat)
    f_cat, d_cat = f_cat[order], d_cat[order]

    edges = np.geomspace(f_lo, f_hi, n_out + 1)
    centres = np.sqrt(edges[:-1] * edges[1:])
    out = np.full(n_out, np.nan)
    idx = np.searchsorted(f_cat, edges)
    for i in range(n_out):
        lo_i, hi_i = idx[i], idx[i + 1]
        if hi_i > lo_i:
            out[i] = float(np.mean(d_cat[lo_i:hi_i]))
    keep = ~np.isnan(out)
    return centres[keep], out[keep], float(keep.sum()) / n_out
