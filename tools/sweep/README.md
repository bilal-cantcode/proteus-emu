# tools/sweep — measuring the Z-plane filters

This measures a reference implementation of the E-MU Z-plane filters and fits the
result into the frames `src/core/include/proteus/FilterModel.h` already expects,
so a measured filter replaces a hand-designed guess **without a line of DSP
changing**.

## The one rule

**Black-box only: signals in, audio out.** This rig starts a process, gives it
MIDI notes and controller values, and reads the WAV it wrote. Nothing here
disassembles Proteus VX, inspects its binaries for coefficient tables, or
extracts data from the DLL. Measuring behaviour is legitimate reverse
engineering and is this project's entire legal footing; lifting tables is not,
and would make the clean-room claim worthless.

Two things deserve saying plainly, because both look adjacent to that line:

- `host/vst2_abi.h` declares the VST2 binary interface — the struct layout and
  opcode numbers a host needs in order to *call* a plugin. It is written from the
  published, widely-reimplemented description of that interface, contains no
  Steinberg code, and describes how to talk to a plugin rather than anything
  inside one.
- The host can save and restore a plugin's **state chunk** (`--dump-chunk`,
  `--chunk`). That is the plugin's own host-facing state interface, the thing
  every DAW writes into its project file. It is used here only to put the plugin
  back into a configuration a human already set up, never to read coefficients
  out of it.

If measuring something turns out to be hard, the answer is to report that it is
hard. It is never to open the binary.

## How a measurement works

Proteus VX is a sampler, so there is no audio input and you cannot feed it a
sweep. Every render is

    source sample  x  filter  x  amp envelope  x  output stage

and only the middle term is wanted. So each measurement is a **ratio of two
renders** that differ in exactly one thing — the setting under test — against a
reference render of the same preset, note and sample. Dividing the two spectra
cancels the sample, the envelope and the output stage exactly, because they are
identical in both.

A ratio against frame A would only give B relative to A and leave both unknown,
so the reference is instead a preset whose filter is one of the **13 tier-A
conventional types** (`docs/07-filter-types.md`), wide open, whose response we
can compute exactly. Adding that known response back turns the ratio into an
absolute one. The config names that filter and the output file records it.

Two renders carry nearly all the information:

| Freq | what it is |
|---|---|
| minimum | **frame A** |
| maximum | **frame B** |

because Freq *is* the morph axis (`docs/05-zplane-research.md`) and the extremes
are the two coefficient frames the hardware interpolates between. Intermediate
Freq values are rendered as a **check** on the interpolation law, not as fitting
data — fitting them too would let a wrong pair of frames hide behind a flattering
average.

Measurements use **several notes per setting**, not one. A sampled tone excites
only its own harmonics, spaced f0 apart, and a resonance narrower than that
spacing falls between the teeth of the comb: at a 110 Hz note a Q = 9 peak at
225 Hz has a 25 Hz bandwidth and perhaps one partial near it. Several notes
interleave several combs. This mattered in practice — it moved usable band
coverage from 55% to 88% and cut the fit error roughly fourfold.

## Layout

```
host/vst2_abi.h     clean-room VST2 interface declarations
host/vsthost.c      headless 32-bit VST2 host: MIDI + params in, WAV out
host/refplug.c      a reference plugin whose filter is KNOWN, to prove the rig
host/Makefile       cross-builds both with i686-w64-mingw32

sweep/model.py      the engine's filter model in Python, for fitting against
sweep/analyse.py    WAV -> transfer function (the ratio method)
sweep/fit.py        fits 2-pole sections + zeros to a measured response
sweep/emit.py       writes resources/zplane/<filter>.json
sweep/render.py     drives the host under Wine

measure.py          the driver: render a grid, fit, emit JSON
selftest.py         proves the fitter and the analysis on known inputs
verify_rig.py       proves the WHOLE chain against refplug.dll
refplug_truth.json  refplug.dll's known coefficients
```

## Getting Proteus VX running on an Apple Silicon Mac

This works, and the route matters because the obvious ones do not.

**Use an x86_64 Wine, not a native arm64 one.** Rosetta 2 translates 32-bit x86
instructions even though it cannot run 32-bit *Mac* applications, and that is
what lets a 32-bit Windows binary run at all. A native arm64 Wine has no such
translator underneath it.

Homebrew's `wine-stable`, `wine@devel` and `wine@staging` casks were all disabled
on 2026-09-01 for failing the Gatekeeper check, so take the portable tarball
directly. Downloading with `curl` also avoids the quarantine attribute that is
what Gatekeeper objects to:

```bash
curl -L -o wine.tar.xz \
  https://github.com/Gcenx/macOS_Wine_builds/releases/download/11.23/wine-staging-11.23-macos-x64.tar.xz
tar xf wine.tar.xz          # -> "Wine Staging.app"
export WINE="$PWD/Wine Staging.app/Contents/Resources/wine/bin/wine"
export WINEPREFIX=/path/to/a/scratch/prefix
export WINEDEBUG=-all
"$WINE" wineboot -u
```

**Do not run the InstallShield installer.** It is unnecessary: `Bin.cab` in the
download is an ordinary Microsoft cabinet, so the payload comes straight out.

```bash
unzip proteus-vx_202103.zip -d outer          # contains ProteusVX.zip
unzip "outer/ProteusVX.zip" -d inner
cabextract -d payload -F "TargetDir/ProteusVX.*" "inner/Proteus VX/ProtVX/Bin.cab"
# -> payload/TargetDir/ProteusVX.dll  (the VST2 plugin -- this is the one we want)
# -> payload/TargetDir/ProteusVX.exe  (the standalone -- see below)
```

Put `ProteusVX.dll` and `vsthost.exe` in the same directory and probe it:

```bash
cd that-directory && "$WINE" vsthost.exe --plugin ProteusVX.dll --probe
```

You should see `Proteus VX VSTi`, `numParams: 256`, `numPrograms: 1`.

**The standalone `ProteusVX.exe` is not a path to anything.** It does not start
under Wine without a proper install — it wants a COM class the installer
registers, tries to allocate ~2.2 GB from registry settings that do not exist in
a bare prefix, and looks for `Library.mdb`, an Access catalogue needing ODBC/Jet
that Wine has no driver for. The plugin reads none of that, which is why the
plugin is the supported path here.

**Known remaining gap:** the filter *type* lives in the preset, not in any VST
parameter, so measuring the 18 tier-C types needs a bank of presets that differ
only in filter type. See `docs/05-zplane-research.md`, "Where the measurement
actually stands", for the three ways to get one.

## Running it

Prerequisites: `brew install mingw-w64 cabextract`, a Wine build as above, and a
Python venv with `pip install -r tools/sweep/requirements.txt`.

```bash
make -C tools/sweep/host                      # vsthost.exe + refplug.dll (32-bit)
python3 tools/sweep/selftest.py               # fitter + analysis, no Wine needed
python3 tools/sweep/verify_rig.py --config tools/sweep/config.refplug.json
python3 tools/sweep/measure.py --config my-proteus-config.json --out resources/zplane
```

**Run `verify_rig.py` before believing any number measured from Proteus VX.** It
points the entire chain — Wine, the 32-bit host, the MIDI and CC path, the
offline render, the ratio method, the fitter — at a plugin whose filter is
written down, and checks that it comes back. If the rig cannot recover a filter
it is standing right next to, a disagreement with Proteus VX tells you nothing
about Proteus VX.

Current measured accuracy against that known filter: **0.08 dB and 0.02 dB rms**
for the two frames, with section centre frequencies inside 0.2% and Q inside 5%.

## Reading the error figure

Each emitted JSON carries `fitErrorDb`, which is the **worse** of the two frames'
RMS dB error, not their average: a model is only as good as its weaker endpoint
and the morph spends time at both. `measurement.bandCoverageA/B` says what
fraction of the band had usable reference energy. **A good fit over poor coverage
is not a good measurement** — it means the fitter interpolated across a gap, so
treat low coverage as a reason to re-measure with more notes or a brighter
reference preset, not as a number to publish.

One parameter caution, learned the hard way here: a section's `gain` is **not**
identifiable on its own, because `gain` multiplies the output mix and
(gain 2, mBP 0.5) is the same filter as (gain 1, mBP 1). Compare responses, not
individual gains. An earlier version of `verify_rig.py` compared gains and
reported an 81% error for a fit that was in fact correct to 0.08 dB.

## Status

The rig is complete and verified end to end against a known filter. What it has
not yet done is measure Proteus VX, because of a bank/preset problem rather than
anything in this directory — see `docs/05-zplane-research.md`, "Where the
measurement actually stands".
