# Proteus Emu — master spec

## What this is
A faithful playback emulator for the E-MU Proteus 2000 family (Proteus 2000, XL-7 / Xtreme Lead,
MP-7 / Mo'Phatt, PX-7, Command Station ROMs, Techno Synth Construction Yard, Beat Garden and the
rest), built as a cross-platform synth plugin. It loads **user-supplied** E-MU data at runtime and
plays it the way the hardware does — presets, arpeggiator patterns, filters, modulation.

**It is not a from-scratch synthesizer.** The sounds, presets and patterns come from the real data
files. Our job is to read them correctly and reproduce the hardware's playback behaviour.
"Close enough that it sits in a mix like the hardware" is the bar; sample-exact null against the
hardware is not required, but the sound must be recognisably the machine.

Zero copyrighted E-MU data ships in this repository. Ever.

## Platforms, in order
1. **macOS first** — Apple Silicon + Intel, AU / VST3 / Standalone. This is the one that must be good.
2. **Generic Raspberry Pi / Linux ARM64 second** — must run on *any* Pi, not only Zynthian.
   VST3 / LV2 / Standalone, ALSA and JACK, headless standalone included. Zynthian is one host
   among many, so we do not build to its encoder layout; we expose everything through APVTS with
   clean grouped names (which Zynthian, Carla, Jalv and every other host then map themselves) and
   we keep the UI legible from 480x320 up.

## Engine
- 16-part multitimbral, 16 MIDI channels, per-part volume/pan/mute/solo/FX send
- Up to 4 layers per note, key/velocity crossfade, cubic Hermite interpolation, sample-accurate looping
- Z-plane filter: 50 types, ZDF/TPT sections, per-model series-or-parallel topology.
  **`Freq` is the morph axis and `Q` latches at note-on** — see `05-zplane-research.md`
- 3 AHDSR envelopes (volume, filter, aux), 2 LFOs
- 24-slot patch-cord modulation matrix
- Master reverb + chorus/delay sends
- Voice count 32–64, configurable. **No heap allocation in `processBlock`.**
  **The hardware's is 128** ("128 voice polyphony", both manuals' introductions), and raising
  `kMaxVoices` to it is one constexpr that builds and passes the whole suite — but it doubles
  worst-case CPU against a budget `02-dsp-spec.md` still records as TODO. See
  `13-modulation-matrix.md` §7.1, and note §7.2: a layer with chorus costs twice the polyphony,
  so the budget is not a note count.

## Sequencer / arp — the feature that matters
- Plays the factory arp patterns from the `.syx` data, as the hardware does
- Step grid showing up to 32 steps (or the pattern's own max), current step highlighted,
  per-step values editable
- Patterns selectable **independently of sounds**, via a categorised browser — see `06-arp-taxonomy.md`
- **MIDI out**, so patterns drive external gear
- Host-sync or internal clock; swing; pattern chaining
- **One deliberate deviation:** the master Resolution control scales a stored pattern's
  clock, where the hardware ignores it in Pattern mode. 1/8 is the identity, so an
  untouched control plays the phrase as E-MU wrote it. See `docs/01-parameters.md` and
  `DEVIATION 2` in `proteus/ArpPlayer.h`.

## UI
Front panel in subtractive-synth layout, not a photo of the rack: oscillator / filter / amp
envelope / filter envelope / LFO laid out as a synth, with the rack's identity kept in the styling.
Six macro knobs on the front, switchable by category (OSC, FILTER, ADSR, FILTER ENV, LFO, MOD),
sitting **on top of** a full deep-edit page — the macros are the fast path, not the only path.
Native JUCE vector drawing. No WebView.

## Data we hold (see `04-sysex-format.md`)
- 11,904 factory presets and 4,200 arp patterns as `.syx`, across 23 ROMs ✅
- `.exb` + `SamplePool` sample audio for **PROcussion, SP-1200, Vintage Keys only** ⚠️
- Proteus 2000 operation manual (SysEx appendix) ✅

## Open questions
1. ~~**Sample audio for the ROMs that matter.**~~ **SOLVED, and this line was stale for a
   while.** `banks/exb/` holds **17 ROMs, 656 MB**, one `.exb` each: AstroTones, Beat Garden,
   Mo'Phatt, Orbit 8080, Orbit-3, PROcussion, PX-7, Planet Earth, Planet Phatt, Proteus 3,
   Proteus X Composer, SP-1200, Synth Mania, Techno Synth Construction Yard, Vintage Keys,
   Vintage Pro and Xtreme Lead-1. `tests/golden/bank-census.json` shows
   `declaredSamples == resolvedSamples` for **all 17**, with no dangling pointers, and the
   corpus tests pass 1,582,515 assertions against them. Nothing here plays silence for want of
   waveform data. The real blocker is the one in `docs/12` §4 and `docs/07`: a reference render
   to settle the envelope rate ladder and the filter Freq axis.
2. ~~Riffs absent~~ — resolved. Riffs are unmodifiable demo phrases for the Audition
   button, not sequencer patterns; the arps are the editable patterns and we have all of them.
   See `04-sysex-format.md`.
3. **Reference source for measuring 18 of the 50 filters** — hardware or Proteus VX in a VM.
   No longer blocking: 32 of 50 are buildable from documentation first.
4. Licence: JUCE 8 is GPL unless bought. Decides whether this can ever be closed-source.
