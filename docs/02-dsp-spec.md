# DSP spec

Where the "sounds wrong" bugs live. Decide these before Phase 2, not during.

- **Interpolation:** cubic Hermite (4-point) for pitched playback. Linear is audibly wrong on
  transposed one-shots; document the cost difference on Pi before choosing anything cheaper.
- **Transposition aliasing:** downsampling a bright sample up many semitones aliases. Decide:
  oversample the voice, or pre-filter per playback ratio. Needs a measurement, not an opinion.
- **Looping:** sample-accurate, loop points read from `.ebl`. Forward and bidirectional.
  Zero-crossing fix-up only where the ROM loop is itself bad.
- **Sample rate:** ROM data is 44.1k. At other host rates, resample on load (cached) rather than
  per voice. Document the quality/memory trade.
- **Envelopes:** AHDSR, hardware uses non-linear segment curves — match the curve shape, not just
  the times. **There is no rate table in the manual.** An earlier version of this line said there
  was, and that claim is why the engine ships an invented curve. Three official sources were
  checked end to end and none of them maps a rate to a time: the Proteus 2000 operation manual
  (210 pp) and the XL-7 operation manual (364 pp) each state only the endpoints, "0 to 127
  (approximately 1 ms to 160 seconds)", once for the volume envelope and once for the filter
  envelope; the *Proteus Family MIDI SysEx Specification v2.2* lists every rate parameter
  (`LAYER_VENV_ATK1_RATE` id 1794 onward) as `min = 0; max = 127` with **no unit at all**, while
  giving units freely elsewhere in the same tables (`%`, `ms`, `dB`).
  **The table is in the Proteus/1 manual instead** — p.116, "LFO, DELAY and ENVELOPE TIMES", a
  printed knob-to-seconds table for every stage. That is the previous generation of the same
  family on a 0..99 axis rather than 0..127, so it is published manufacturer data and not a
  measurement of a Proteus 2000; the engine now uses it, and a reference render is still what
  would confirm it. See `docs/12-preset-parameters.md` §4 for the table and the reasoning.
- **Filter:** see `05-zplane-research.md`. Must be stable across the whole morph range at every
  cutoff and Q; add a sweep test that asserts no NaN/blow-up.
- **Voice stealing:** bounded voice pool, oldest-quietest-released first, with a short fade to
  avoid clicks. No allocation.
- **Denormals:** FTZ/DAZ on, per-block.

Performance budget (to be measured, then enforced in CI):
| Target | Voices | Max CPU |
|---|---|---|
| macOS arm64 | 64 | TODO |
| Pi 4 (ARM64, 48k/256) | 32 | TODO |
| Pi 5 | 64 | TODO |
