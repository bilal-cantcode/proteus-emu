# The filter is documented — US5170369A

**US5170369A, "Dynamic digital IIR audio filter". Inventor David P. Rossum (E-MU's chief
scientist). Assignee E-mu Systems, now Creative Technology. Filed 29 Aug 1990, priority
25 Sep 1989, granted 8 Dec 1992. Status: EXPIRED, anticipated expiration 8 Dec 2009.**

This is E-MU's own description of how the Z-plane filter works, written by the person who
designed it. Expired, so the disclosure is free to read *and* free to implement.

Note: the XL-7 manual's patent list says `5,170,367`. That number is an unrelated patent about
measuring composite materials. The filter patent is `5,170,369` — one digit out in the manual.

## What it discloses

- **Structure:** a second-order (two-pole) IIR section with complex-conjugate poles, plus an
  **optional second-order FIR stage for zeros**. The chip is described as capable of up to
  128th-order filtering. It does not state how many sections a given filter type uses.
- **Coefficient encoding:** coefficients are transformed so they are always positive and usable
  with unsigned multiplies — `B1' = B1 + 2`, `B2' = 1 − B2` — and encoded *approximately*
  logarithmically, with the pole-radius term scaled by its distance from unity. Decoding is a
  shift based on the top four bits. Block floating point in the multiplier.
- **Interpolation — the important part:** `C(x) = Ca + x(Cb − Ca)`, with `x` from 0 to 1.
  So it is **linear interpolation between two coefficient sets**, A and B, performed on the
  *approximately-log-encoded* values. Not true logarithmic interpolation, and not pole-position
  interpolation. One multiply per coefficient; four multipliers time-division multiplexed across
  two pole and two zero coefficients.
- **Precision:** 16-bit coefficients stated as adequate (prior art used 24-bit or longer).
  Interpolating variable 16-bit; sweep increment 8-bit expanded to signed 16-bit.
- **Rate:** the interpolating variable increments **every sample period**. The filter runs in
  eight cycles per sample. The increment is derived from a destination value and an approach
  time, which takes one of eight power-of-two values starting at 32 samples.

## This corrects our architecture doc

`05-zplane-research.md` recommends interpolating `(log f, log Q)` and mapping to `(g, R)` at
update time, explicitly rejecting raw-coefficient interpolation on stability and path-geometry
grounds. That is better DSP practice. **It is not what the hardware does.**

For an emulator, fidelity beats practice. The machine linearly interpolates log-encoded raw
coefficients at 16-bit precision, every sample, with a quantised approach time. Its artefacts —
the exact path the poles take, any mid-morph dip, the quantisation of the sweep — are part of
how it sounds. Reproduce the documented method first; keep the cleaner approach behind a flag as
an "improved" mode if it turns out to be audibly better rather than merely more correct.

The FIR-stage-for-zeros disclosure also independently confirms the per-stage zero mix that the
EQ+/EQ− filter types forced into the model. Two separate routes to the same conclusion.

## Still open

- **How many sections per filter type.** The manual states orders 2/4/6/12. A Kyma community
  post claims seven cascaded two-pole sections (= 14 poles), which does not match. The forum
  post is unverified and informal; the manual's own order column is the better source until
  something contradicts it.
- The other 13 patents in the manual's list are unexamined. At least one is wrong (above), and
  `US5111727` ("Digital sampling instrument for digital audio data") looks relevant to the
  sample-playback side rather than the filter.
- Frame A and Frame B coefficient *values* per filter type are still not published anywhere.
  The patent gives the mechanism, not the 50 tables. Measurement is still the route to those —
  but we now know exactly what shape the measured data has to be fitted into, which makes
  fitting far more constrained and therefore far more likely to land close.

## Source
US5170369A, full text at https://patents.google.com/patent/US5170369A/en
