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
  the times. Rate tables come from the manual.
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
