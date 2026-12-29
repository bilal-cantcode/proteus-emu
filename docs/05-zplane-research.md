# Z-plane filter — architecture and the measurement question

## Two manual findings that change the design (verified against the manual)

**1. There is no Morph parameter. `Freq` IS the morph axis.**
The hardware filter page exposes exactly two controls: `Freq` (0–255) and `Q`. The manual says
the Freq and Q fields "control various elements of the filter depending on the type of filter used".
So the morph is not a third knob interpolating between two states while frequency moves separately —
the single Freq axis drives both the morph position and the frequency shift, differently per model.

**2. Q is latched at note-on.** Stated twice in both manuals: "The Q parameter can be modulated only
at note-on time." The modulation destination list confirms it — `FiltFreq` is a live destination,
`FiltRes` is explicitly marked note-on.

Consequences, and they are good ones:
- Only **one** coefficient axis moves per sample. Every Q-dependent term is computed once per voice
  at note-on and then held. That roughly halves the per-sample modulation work.
- The "zipper on fast modulation" risk shrinks to a single axis.
- Our parameter contract must mark filter Q as note-on-latched, not smoothly automatable, or we will
  be more modulatable than the hardware and sound wrong in a way nobody can diagnose.

## Architecture

Cascade/parallel of 2-pole **ZDF/TPT state-variable** sections, up to 6 sections (12 poles).
Not direct-form biquads:

- Cost is a wash (TPT ~4 mul + 6 add vs TDF2 5 mul + 4 add), so cost is not the argument.
- TPT states are integrator outputs with physical meaning, so reinterpreting them after a
  coefficient change is benign. Direct-form states are not — that is the audible zipper.
- Interpolate `(log f, log Q)` and map to `(g, R)` at update time. That region is convex, so every
  intermediate morph point is provably stable. Interpolating raw biquad coefficients is *also*
  frozen-stable (the Jury region is a triangle, hence convex) — the real objections are that
  time-varying stability does not follow from endpoint stability, and that a chord through the
  pole disc dips in radius mid-path, giving a dull spot halfway through the morph.
- **Topology is per-model, not fixed.** A 6-deep cascade cannot hold a narrow hot resonant peak:
  cascading identical resonant sections raises peak height, and compensating with lower R widens it.
  The VOW and REZ models therefore want a **parallel bank** of normalised bandpasses with explicit
  per-formant gain and alternating signs on adjacent formants. Parallel also removes the 6-deep
  dependency chain, making those the *cheapest* 12-pole models rather than the most expensive.
- **Every stage needs a 3-way LP/BP/HP output mix**, not a lowpass tap. That is what produces zeros,
  and the 11 EQ+/EQ− parametric types cannot be expressed without them.
- Saturation: one clamped-cubic saturator per stage **at the stage input, outside the ZDF solve**,
  by default. Note honestly in the code that in an SVF cascade this buys tone and level limiting,
  **not stability** — feedback-loop saturation only stabilises globally-fed-back designs (ladder,
  SKF), which this is not. Only `FuzziFace` and the hot-Q REZ models put it inside the loop, gated
  by a flag so it costs nothing on the other 45.

## Performance (Cortex-A72, from ARM's optimisation guide)

12 poles = 6 sections × ~15 ops = ~90 FP ops/sample/voice.
- Throughput-bound: 32 voices at 48k ≈ **4.6% of one 1.5 GHz core**.
- Latency-bound, one voice at a time: ≈ **25% of a core** — the serial dependency chain dominates.
- **Therefore: process ≥4 voices SIMD-interleaved.** This dictates the voice architecture, so
  benchmark it on real Pi 4 hardware *before* fixing that architecture.
- Never call `tan()` or divide per sample. Recompute `g` per 16–32-sample control block and
  interpolate; reciprocal by Newton steps, not `FDIV`. Add a CI guard that fails the build if
  `tan`/`sin`/`cos`/`fdiv` appear in the filter translation unit.

## The measurement question

Frame A and Frame B are **data, not architecture**. Hand-design them from the manual and the engine
runs; fit them from measurements later and the engine is unchanged. The model struct carries
`provenance` (hand-designed vs fitted) and `fitErrorDb` so QA has a per-filter number.

32 of the 50 types (tier A and B in `07-filter-types.md`) are buildable properly from documentation
alone. The other 18 need a reference to measure — Proteus VX in a VM, or recorded hardware.
**This is no longer blocking**: build tier A and B first, rank tier C by how often the real presets
use each type, and measure only what earns it.

Cheapest first test: hand-design three models, render the manual's own suggested patch for one of
them, and A/B against any recording of the hardware. An afternoon, and it tells you whether
hand-design lands within 6 dB or 20.

## Sources
Zavalishin, *The Art of VA Filter Design* (TPT SVF op counts and stability proof, normalised
bandpass, saturation placement, cascading identical filters). ARM Cortex-A72 Software Optimization
Guide UAN 0016A (FP/ASIMD latency and throughput). Klatt 1980 (cascade vs parallel formant
synthesis). Laroche, "On the Stability of Time-Varying Recursive Filters", JAES 55(6) 2007 —
**abstract only, full text paywalled and unread**; treat its detail as unverified.
