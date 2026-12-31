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

## Where the measurement actually stands

Written after building the rig in `tools/sweep/`. Short version: **Proteus VX
runs on this Mac and renders audio headlessly, which nobody expected; the rig
that measures it is built and verified; and the thing now in the way is not Wine
but getting a bank of measurement presets into the plugin.**

### Proteus VX runs under Wine on Apple Silicon

The estimate before trying was about a one-in-three chance, resting on the
assumption that Apple Silicon cannot execute 32-bit x86 at all. **That assumption
was wrong.** Rosetta 2 cannot run 32-bit *Mac* applications, because macOS has
shipped no 32-bit system libraries since Catalina, but it does translate 32-bit
x86 instructions. Wine does not need those libraries, so a 32-bit Windows
application is a different and much easier case.

What works, verified:

- Wine Staging 11.23 (x86_64 build, under Rosetta) runs a 32-bit Windows binary.
- `ProteusVX.dll` loads and instantiates: *Proteus VX VSTi*, Creative
  Professional, VST 2.2, a synth with 0 inputs and 2 outputs, **256 parameters**
  (16 MIDI channels x the Proteus 16 real-time controllers, "Ctrl A".."Ctrl P"),
  1 program, and program-chunk support (a 2867-byte state blob).
- It accepts MIDI, processes blocks and renders to WAV through our own headless
  host with no audio device, no window and no GUI anywhere.

**The InstallShield installer was never needed** -- and that is now true of banks too.
This paragraph was corrected once, wrongly, and is corrected again from a working
instrument; see working log section M.4, which supersedes M.3.

Opening a bank does call `SQLDriverConnectW` with
`DRIVER={Microsoft Access Driver (*.mdb)}; DBQ=C:\Program Files (x86)\Common Files\Creative
Professional\Emulator X\Library.mdb`, and it does return -1 with `can't find driver filename`.
**That failure is harmless.** VX follows it with `SQLConfigDataSource ... CREATE_DB=`, i.e. it
is trying to CREATE its catalogue, not open one the installer left; it then frees the handle
and loads the bank. Wine in fact has no ODBC driver *manager* at all -- its `odbc32` bridges to
a host `libodbc.dylib` that is absent -- and a Proteus 2000 `.exb` loads regardless.

What actually stopped a bank loading was that VX had never been INSTALLED: run as a bare
extracted `.dll`/`.exe` it has no registry keys, no `TargetDir` and no `E-MU Sound Central`.
The 2006 wizard itself crashes under Wine inside InstallShield's own engine, so its effect was
reproduced by hand -- payload copied into place, `Support.cab`'s `Registry.rgi` transcribed to a
`.reg` and applied. `Registry.rgi` is the installer's COMPLETE registry script and contains no
ODBC entry, and `Bin.cab` is the COMPLETE payload and contains no `.mdb` and no MDAC/Jet. `Bin.cab` inside the download is
an ordinary Microsoft cabinet, so `cabextract` lifts `ProteusVX.dll`,
`ProteusVX.exe` and the bundled *Proteus X Composer* bank straight out of it. That
sidesteps the 2006 InstallShield package and Creative's registration components
entirely — the exact thing the plan expected to fail on.

### The VST plugin is the headless path; the standalone is not

This question was worth settling early and the answer is clear. The **VST2 plugin
driven by our own host is fully scriptable**: parameters and MIDI on the command
line, WAV out, no GUI. The **standalone is not** a viable offline path, and under
Wine it does not currently start at all — it wants a COM class the installer
would have registered, it tries to allocate about 2.2 GB (a sample-streaming
buffer sized from registry settings that do not exist in an un-installed prefix),
and it looks for `Library.mdb`, an Access catalogue needing ODBC/Jet that Wine has
no driver for. None of that blocks the plugin, which reads none of it.

### What is actually blocking a measurement

The filter *type* is not a VST parameter. Those 256 parameters are the 16
real-time controller knobs per channel, nothing more. A Proteus filter type lives
in the **preset**, so measuring 18 types means 18 presets that differ only in
filter type, over a known sample, with controllers routed to Filter Freq and
Filter Res. Three ways to get them, and none is free:

1. **Load the bundled bank and use its presets.** The plugin has no registry
   setting naming a startup bank and its state chunk holds only the 16-part multi
   setup, so a bank gets in through the plugin's own editor window — i.e. a GUI,
   once. Afterwards `--dump-chunk` / `--chunk` should make every later render
   headless again. This is the cheapest route and the one to try next. It needs
   somebody at the machine with the screen, which is why this session stopped
   here rather than guessing.
2. **Author a measurement bank.** Ideal — one bank, 50 presets, a known
   excitation, controllers wired to Freq and Q — and out of reach today: it needs
   an `.exb` *writer*, and the preset parser does not exist yet (`docs/07` still
   lists computing filter usage across the 11,904 presets as future work). Worth
   revisiting once that parser lands, because it would make the whole measurement
   a single unattended run.
3. **Cloud Windows.** Still viable and now clearly a fallback rather than the
   plan. It would need: a Windows instance, the installer run properly (which
   fixes COM registration, the registry defaults and `Library.mdb` in one go),
   then the same `tools/sweep` rig unchanged — the host is a plain Win32 binary
   and does not care that it is not under Wine. Offline rendering to WAV means
   there is no audio-routing problem at all.

### The rig is built and verified

`tools/sweep/` is complete: a headless 32-bit VST2 host, the ratio-based
analysis, the frame fitter, and JSON output in exactly the shape `FilterModel.h`
loads.

It is verified rather than merely written. `tools/sweep/host/refplug.c` is a
reference VST2 plugin whose filter coefficients are written down in
`refplug_truth.json`, and `verify_rig.py` points the entire chain at it — Wine,
the host, MIDI, CC handling, the offline render, the ratio method, the fitter —
and checks the answer comes back. It does: **0.08 dB and 0.02 dB RMS** for the two
frames, section centre frequencies inside **0.2%**, Q inside **5%**. So the rig is
not the limiting factor on accuracy; whatever we eventually measure will be
limited by the measurement conditions, not the maths.

Three things that building it taught, all of which would have quietly corrupted
real measurements:

- **One note is not enough.** A sampled tone excites only its harmonics, spaced
  f0 apart, and a resonance narrower than that spacing falls between them and is
  not measured. Rendering several notes per setting interleaves their combs:
  usable band coverage went from 55% to 88% and the fit error dropped about
  fourfold. The REZ and VOW types — narrow peaks, exactly the tier-C ones that
  need measuring — are the ones this matters most for.
- **A narrow dynamic-range gate throws away the band.** Discarding bins more than
  20 dB below the reference peak sounds conservative and is ruinous: a sampled
  tone's harmonics fall away steeply, and the gate left the fitter a handful of
  bins near the fundamental. It is 60 dB now, which only has to clear the
  numerical floor of a float render.
- **A section's `gain` is not identifiable on its own.** `gain` multiplies the
  output mix, so (gain 2, mBP 0.5) and (gain 1, mBP 1) are the same filter.
  Comparing gains reported an 81% error for a fit that was correct to 0.08 dB.
  Compare responses, not parameters — and when QA reads `fitErrorDb`, read
  `bandCoverage` next to it, because a good fit over poor coverage means the
  fitter interpolated across a gap.

One correction to the plan's framing, worth recording: the reference render
cannot be frame A. Dividing frame B by frame A gives only their ratio and leaves
both unknown. The reference has to be a filter whose response we can compute — one
of the 13 tier-A conventional types, wide open — whose known response is then
added back. Get that wrong and every fitted frame is wrong by that filter's
response, so the config states it and each output file records it.

## Sources
Zavalishin, *The Art of VA Filter Design* (TPT SVF op counts and stability proof, normalised
bandpass, saturation placement, cascading identical filters). ARM Cortex-A72 Software Optimization
Guide UAN 0016A (FP/ASIMD latency and throughput). Klatt 1980 (cascade vs parallel formant
synthesis). Laroche, "On the Stability of Time-Varying Recursive Filters", JAES 55(6) 2007 —
**abstract only, full text paywalled and unread**; treat its detail as unverified.
