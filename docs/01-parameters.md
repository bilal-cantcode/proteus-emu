# Parameter contract (FROZEN — changes need an ADR)

<!-- GENERATED FILE. Do not edit by hand.
     Source: src/core/include/proteus/ParameterIds.h
     Regenerate: cmake --build build --target paramdoc && ./build/tools/paramdoc/paramdoc > docs/01-parameters.md -->

Every automatable value is an APVTS parameter with a **stable string ID**. IDs are the
public contract: once a player has saved a set, changing an ID silently empties that
automation lane and there is no way to tell them. Renaming a *label* is free; renaming an
*ID* is a breaking change and needs an ADR plus a state migration.

Single source of truth: `src/core/include/proteus/ParameterIds.h`. This document is
generated from it. `tools/paramdoc --check` fails CI if the two disagree.

## Naming

`<scope>_<section>_<control>`, lower snake case.

| Scope | Shape | Example |
|---|---|---|
| Global | `global_<section>_<control>` | `global_master_volume` |
| FX | `fx_<section>_<control>` | `fx_reverb_mix` |
| Sequencer | `seq_<section>_<control>` | `seq_arp_mode` |
| Part N | `part<N>_<section>_<control>` | `part3_mix_level` |
| Part N / Layer M | `part<N>_l<M>_<section>_<control>` | `part1_l2_filter_freq` |
| Patch cord K | `part<N>_l<M>_cord<KK>_<control>` | `part1_l2_cord07_amount` |
| Macro K | `rt_knob<K>_<control>` | `rt_knob4_value` |

The layer and cord infixes extend the original three-part scheme, which predates the
decision to expose four layers per part. The extension is additive: no ID shape that was
already published changes.

## Value spaces

Where the hardware has a field, the parameter uses the **hardware's own value space**:
Freq 0-255, Q 0-127, Pan -64..+63, envelope rates 0-127, cord amounts -128..+127. Where
the parameter is ours and has no hardware counterpart — master volume, the 16-part mixer,
the effects — it uses musical units.

This is deliberate. `docs/02-dsp-spec.md` says the envelope rate tables come from the
manual and they are not transcribed yet. If envelope times were parameters in seconds,
every saved session would shift on the day the real table lands. In the hardware's 0-127
space the contract cannot move: only the engine's index-to-seconds mapping changes.

## Modulation column

| Value | Meaning |
|---|---|
| `smooth` | continuous, smoothed per block by the engine |
| `block` | re-read once per control block, not interpolated |
| `note-on` | **sampled when a voice starts and held for that voice's life** |

`note-on` does not mean the host cannot automate it. A player changing Q between notes is
a real and useful thing to do, and the hardware allows it. It means the value must not be
smoothed or re-read per sample.

**Filter Q is latched because the hardware latches it.** Stated twice in both manuals and
confirmed by the modulation destination list, where `FiltFreq` is live and `FiltRes` is
marked note-on (`docs/05-zplane-research.md`). If our Q were continuously modulatable we
would be more modulatable than the machine, and wrong in a way nobody could diagnose from
the sound. Its label carries the warning because a generic host UI shows nothing else.

Filter type, LFO shape and the sample index are latched for a weaker reason: they
re-initialise state, so changing them under a sounding voice is a discontinuity. That is
an engineering decision where the manual is silent, and is marked as such in the header.

## Grouping

Hosts render `AudioProcessorParameterGroup` as pages, and that is what makes a generic
Linux or Raspberry Pi host usable with no plugin window open at all. Groups are kept to
**four parameters**, so one group is one page of four rotary encoders.

The AHDSR envelopes are the deliberate exception in spirit: an envelope is one object to
a player, so each is split A/H/D/S + R rather than cut at an arbitrary boundary. That
gives a page of four and a page of one or two, and never splits attack from decay.

## Counts

| Scope | Instances | Parameters each | Total |
|---|---|---|---|
| Global | 1 | 6 | 6 |
| FX | 1 | 12 | 12 |
| Sequencer | 1 | 11 | 11 |
| Part | 16 | 8 | 128 |
| Layer | 4 | 35 | 140 |
| Patch cord | 96 | 3 | 288 |
| Macro | 6 | 2 | 12 |
| **Total** | | | **597** |

All 16 parts have a mixer strip. Only **part 1** currently exposes the per-layer deep edit. Giving all 16 parts the full set would be 6848 parameters, which no host handles gracefully and nobody can navigate on four encoders.
The IDs already carry the part index, so raising `kDeepEditParts` adds parameters and
renames nothing.

## Global

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `global_master_volume` | Master Volume | Master | float | -60 .. 6 dB | centre -12 dB | 0 dB | smooth |
| `global_master_tune` | Master Tune | Master | float | -100 .. 100 ct | linear | 0 ct | block |
| `global_master_transpose` | Master Transpose | Master | int | -24 .. 24 st | - | 0 st | note-on |
| `global_engine_voice_limit` | Voice Limit | Engine | int | 16 .. 64 | - | 32 | block |
| `global_engine_midi_mode` | MIDI Mode | Engine | choice | 0..2 (3 options) | - | 0 | block |
| `global_engine_velocity_curve` | Velocity Curve | Engine | choice | 0..4 (5 options) | - | 0 | note-on |

## FX

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `fx_reverb_mix` | Reverb Mix | Reverb | float | 0 .. 100 % | linear | 18 % | smooth |
| `fx_reverb_time` | Reverb Time | Reverb | float | 0.2 .. 20 s | centre 2 s | 2.2 s | block |
| `fx_reverb_damping` | Reverb Damping | Reverb | float | 0 .. 100 % | linear | 40 % | block |
| `fx_reverb_predelay` | Reverb Pre-Delay | Reverb | float | 0 .. 250 ms | centre 40 ms | 18 ms | block |
| `fx_delay_mix` | Delay Mix | Delay | float | 0 .. 100 % | linear | 0 % | smooth |
| `fx_delay_time` | Delay Time | Delay | float | 1 .. 2000 ms | centre 300 ms | 375 ms | block |
| `fx_delay_feedback` | Delay Feedback | Delay | float | 0 .. 95 % | linear | 28 % | smooth |
| `fx_delay_hf_damp` | Delay HF Damp | Delay | float | 0 .. 100 % | linear | 30 % | block |
| `fx_chorus_mix` | Chorus Mix | Chorus | float | 0 .. 100 % | linear | 0 % | smooth |
| `fx_chorus_rate` | Chorus Rate | Chorus | float | 0.02 .. 10 Hz | centre 0.5 Hz | 0.45 Hz | smooth |
| `fx_chorus_depth` | Chorus Depth | Chorus | float | 0 .. 100 % | linear | 35 % | smooth |
| `fx_chorus_feedback` | Chorus Feedback | Chorus | float | -95 .. 95 % | linear | 0 % | smooth |

## Sequencer / arpeggiator — master state

Every parameter here applies to the **whole pattern**, not to a step. The on-disk arp
record holds exactly four editable fields per step (KEY, VEL, DUR, RPT); `ArpPattern.h`
states that gate, mode, resolution, octave, sync and pre-delay are master parameters and
are deliberately absent from that record. Presenting any of them per step would
misrepresent the format to the player, so the UI labels this row as master state.

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `seq_arp_mode` | Arp Mode | Arp | choice | 0..7 (8 options) | - | 7 | block |
| `seq_arp_pattern` | Arp Pattern | Arp | int | 0 .. 603 | - | 0 | block |
| `seq_arp_octave_range` | Octave Range | Arp | int | 0 .. 3 | - | 0 | block |
| `seq_arp_resolution` | Resolution | Arp | choice | 0..18 (19 options) | - | 6 | block |
| `seq_feel_gate` | Note Length | Arp Feel | float | 1 .. 200 % | linear | 50 % | block |
| `seq_feel_swing` | Swing | Arp Feel | float | 50 .. 75 % | linear | 50 % | block |
| `seq_feel_hold` | Hold | Arp Feel | bool | off / on | - | off | block |
| `seq_sync_source` | Sync Source | Arp Sync | choice | 0..1 (2 options) | - | 0 | block |
| `seq_sync_tempo` | Internal Tempo | Arp Sync | float | 20 .. 300 BPM | linear | 120 BPM | block |
| `seq_sync_midi_channel` | MIDI Out Channel | Arp Sync | choice | 0..16 (17 options) | - | 1 | block |
| `seq_sync_route` | Arp Route | Arp Sync | choice | 0..2 (3 options) | - | 2 | block |

### Per-step fields are not parameters

KEY, VEL, DUR and RPT are **pattern data**, not automation. They are saved in the plugin
state as the original 285-byte SysEx record (which `encodeArp` round-trips byte-for-byte
across all 4,200 factory files), not as 128 parameters. The pattern *selection* is the parameter: `seq_arp_pattern`.

| Field | Range | Notes |
|---|---|---|
| KEY | -48 .. +48 semitones, plus Tie / Rest / Skip / End | An **offset** from each held key, not a note. Polyphony comes from how many keys the player holds; the pattern itself is monophonic. Drawn bipolar around a centre line. |
| VEL | `ply` (0) or 1..127 | `ply` uses the played velocity. Drawn as a dashed outline, because there is no fixed value to draw. |
| DUR | 1..19, the 19-entry note-value table | Step **length**, not gate. Gate is master (`seq_feel_gate`). |
| RPT | 1..32 | Stored on disk as rpt-1. |

Pattern length is set by the **End** step. Steps past it keep their values and render
dimmed; the declared count at offset 0x0C is unreliable and is ignored.

## Part N — all 16 parts

Shown with N = 1. Every part has the same 8.

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `part1_mix_level` | Level | Mix | float | -60 .. 6 dB | centre 3 dB | 0 dB | smooth |
| `part1_mix_pan` | Pan | Mix | int | -64 .. 63 | - | 0 | smooth |
| `part1_mix_send` | FX Send | Mix | float | 0 .. 100 % | linear | 25 % | smooth |
| `part1_mix_mute` | Mute | Mix | bool | off / on | - | off | smooth |
| `part1_setup_solo` | Solo | Setup | bool | off / on | - | off | smooth |
| `part1_setup_channel` | MIDI Channel | Setup | choice | 0..16 (17 options) | - | 0 | block |
| `part1_setup_bend_range` | Bend Range | Setup | int | 0 .. 24 st | - | 2 st | block |
| `part1_setup_transpose` | Transpose | Setup | int | -24 .. 24 st | - | 0 st | note-on |

## Part N / Layer M

Shown with N = 1, M = 1.

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `part1_l1_sample_index` | Sample | Sample | int | 0 .. 4095 | - | 0 | note-on |
| `part1_l1_sample_coarse` | Coarse Tune | Sample | int | -36 .. 36 st | - | 0 st | note-on |
| `part1_l1_sample_fine` | Fine Tune | Sample | int | -50 .. 50 ct | - | 0 ct | block |
| `part1_l1_sample_delay` | Start Delay | Sample | float | 0 .. 2000 ms | centre 100 ms | 0 ms | note-on |
| `part1_l1_layer_level` | Layer Level | Layer Mix | int | 0 .. 127 | - | 127 | smooth |
| `part1_l1_layer_pan` | Layer Pan | Layer Mix | int | -64 .. 63 | - | 0 | smooth |
| `part1_l1_layer_enable` | Layer On | Layer Mix | bool | off / on | - | on | smooth |
| `part1_l1_filter_type` | Filter Type | Filter | choice | 0..49 (50 options) | - | 1 | note-on |
| `part1_l1_filter_freq` | Filter Freq | Filter | float | 0 .. 255 | linear | 255 | smooth |
| `part1_l1_filter_q` | Filter Q (note-on) | Filter | float | 0 .. 127 | linear | 0 | note-on |
| `part1_l1_volenv_attack` | Vol Attack | Volume Env AHDS | float | 0 .. 1 | linear | 0 | note-on |
| `part1_l1_volenv_hold` | Vol Hold | Volume Env AHDS | float | 0 .. 1 | linear | 0 | note-on |
| `part1_l1_volenv_decay` | Vol Decay | Volume Env AHDS | float | 0 .. 1 | linear | 0.5039 | note-on |
| `part1_l1_volenv_sustain` | Vol Sustain | Volume Env AHDS | int | 0 .. 127 | - | 127 | note-on |
| `part1_l1_volenv_release` | Vol Release | Volume Env R | float | 0 .. 1 | linear | 0.252 | note-on |
| `part1_l1_filtenv_attack` | Filt Attack | Filter Env AHDS | float | 0 .. 1 | linear | 0 | note-on |
| `part1_l1_filtenv_hold` | Filt Hold | Filter Env AHDS | float | 0 .. 1 | linear | 0 | note-on |
| `part1_l1_filtenv_decay` | Filt Decay | Filter Env AHDS | float | 0 .. 1 | linear | 0.5039 | note-on |
| `part1_l1_filtenv_sustain` | Filt Sustain | Filter Env AHDS | int | 0 .. 127 | - | 64 | note-on |
| `part1_l1_filtenv_release` | Filt Release | Filter Env R | float | 0 .. 1 | linear | 0.252 | note-on |
| `part1_l1_filtenv_amount` | Filt Env Amt | Filter Env R | int | -100 .. 100 | - | 0 | note-on |
| `part1_l1_auxenv_attack` | Aux Attack | Aux Env AHDS | float | 0 .. 1 | linear | 0 | note-on |
| `part1_l1_auxenv_hold` | Aux Hold | Aux Env AHDS | float | 0 .. 1 | linear | 0 | note-on |
| `part1_l1_auxenv_decay` | Aux Decay | Aux Env AHDS | float | 0 .. 1 | linear | 0.5039 | note-on |
| `part1_l1_auxenv_sustain` | Aux Sustain | Aux Env AHDS | int | 0 .. 127 | - | 64 | note-on |
| `part1_l1_auxenv_release` | Aux Release | Aux Env R | float | 0 .. 1 | linear | 0.252 | note-on |
| `part1_l1_auxenv_amount` | Aux Env Amt | Aux Env R | int | -100 .. 100 | - | 0 | note-on |
| `part1_l1_lfo1_rate` | LFO 1 Rate | LFO 1 | int | 0 .. 127 | - | 64 | block |
| `part1_l1_lfo1_shape` | LFO 1 Shape | LFO 1 | choice | 0..7 (8 options) | - | 0 | note-on |
| `part1_l1_lfo1_delay` | LFO 1 Delay | LFO 1 | int | 0 .. 127 | - | 0 | note-on |
| `part1_l1_lfo1_variation` | LFO 1 Variation | LFO 1 | int | 0 .. 127 | - | 0 | note-on |
| `part1_l1_lfo2_rate` | LFO 2 Rate | LFO 2 | int | 0 .. 127 | - | 64 | block |
| `part1_l1_lfo2_shape` | LFO 2 Shape | LFO 2 | choice | 0..7 (8 options) | - | 0 | note-on |
| `part1_l1_lfo2_delay` | LFO 2 Delay | LFO 2 | int | 0 .. 127 | - | 0 | note-on |
| `part1_l1_lfo2_variation` | LFO 2 Variation | LFO 2 | int | 0 .. 127 | - | 0 | note-on |

## Patch cords — 24 per layer

Shown with N = 1, M = 1, K = 1.

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `part1_l1_cord01_source` | Source | Cord | choice | 0..76 (77 options) | - | 0 | note-on |
| `part1_l1_cord01_dest` | Dest | Cord | choice | 0..64 (65 options) | - | 0 | note-on |
| `part1_l1_cord01_amount` | Amount | Cord | int | -100 .. 100 | - | 0 | smooth |

## Macros — 6

Shown with K = 1. A macro has no destination of its own: it appears in the modulation
source list as `RT Knob N` and the player routes it in the matrix. That is how the
hardware does it, and it keeps the macro count out of the routing logic.

| ID | Name | Group | Type | Range | Centre | Default | Modulation |
|---|---|---|---|---|---|---|---|
| `rt_knob1_value` | Value | Macro | float | 0 .. 127 | linear | 64 | smooth |
| `rt_knob1_cc` | CC | Macro | int | 0 .. 127 | - | 0 | block |

Default CC numbers: knob 1 = CC 21, knob 2 = CC 22, knob 3 = CC 23, knob 4 = CC 24, knob 5 = unassigned, knob 6 = unassigned. The hardware has four real-time controllers; macros 5 and 6 are ours and start
unassigned. `docs/03-midi-spec.md` lists the CC map as an open question and asks for the
controllers to be user-remappable, which `rt_knob<K>_cc` is.

## Choice option lists

Choice parameters are stored by **index**, so these lists are **append-only**. Adding an
option at the end is safe; inserting or reordering silently rewrites every saved preset.

**Modulation sources** (77, append-only) — incomplete. This is the subset our own documents name; the hardware's full source table is in the XL-7 manual and is not transcribed. The gap is that there are more, not that these are wrong.

0. Off
1. Key +
2. Key ±
3. Vel +
4. Vel ±
5. Vel <
6. RlsVel
7. Gate
8. Pressure
9. PitchWhl
10. ModWhl
11. Pedal
12. MIDI A
13. MIDI B
14. MIDI C
15. MIDI D
16. MIDI E
17. MIDI F
18. MIDI G
19. MIDI H
20. MIDI I
21. MIDI J
22. MIDI K
23. MIDI L
24. MIDI M
25. MIDI N
26. MIDI O
27. MIDI P
28. PLagOut
29. PRampOut
30. FootSw1
31. FootSw2
32. FootSw3
33. FootFF1
34. FootFF2
35. FootFF3
36. MIDI Vol
37. MIDI Pan
38. KeyGlide
39. VolEnv +
40. VolEnv ±
41. VolEnv <
42. FilEnv +
43. FilEnv ±
44. FilEnv <
45. AuxEnv +
46. AuxEnv ±
47. AuxEnv <
48. LFO 1 +
49. LFO 1 ±
50. LFO 2 +
51. LFO 2 ±
52. White
53. Pink
54. XfdRnd
55. KeyRand1
56. KeyRand2
57. Lag0sum
58. Lag1sum
59. Lag0
60. Lag1
61. Clk Octal
62. Clk Quad
63. Clk Dbl Whole
64. Clk Whole
65. Clk Half
66. Clk Qtr
67. Clk 8th
68. Clk 16th
69. DC
70. Sum Amp
71. Switch
72. Abs
73. Diode
74. FlipFlop
75. Quantizer
76. Gain 4x

**Modulation destinations** (65, append-only) — incomplete, as the sources. `Filter Res` is the one destination the manual marks note-on, which is the same fact that makes `..._filter_q` latched; the UI marks cord rows pointing at it.

0. Off
1. KeySust
2. FinePtch
3. Pitch
4. Glide
5. ChrsAmt
6. SStart
7. SLoop
8. SRetrig
9. FiltFreq
10. FiltRes
11. AmpVol
12. AmpPan
13. RTXfade
14. VEnvRts
15. VEnvAtk
16. VEnvDcy
17. VEnvRls
18. FEnvRts
19. FEnvAtk
20. FEnvDcy
21. FEnvRls
22. FEnvTrig
23. AEnvRts
24. AEnvAtk
25. AEnvDcy
26. AEnvRls
27. AEnvTrig
28. LFO 1 Rate
29. LFO 2 Rate
30. LFO 1 Trig
31. LFO 2 Trig
32. Lag In 0
33. Lag In 1
34. Sum
35. Switch
36. Abs
37. Diode
38. Quantize
39. FlipFlop
40. Gain 4x
41. Cord 01 Amt
42. Cord 02 Amt
43. Cord 03 Amt
44. Cord 04 Amt
45. Cord 05 Amt
46. Cord 06 Amt
47. Cord 07 Amt
48. Cord 08 Amt
49. Cord 09 Amt
50. Cord 10 Amt
51. Cord 11 Amt
52. Cord 12 Amt
53. Cord 13 Amt
54. Cord 14 Amt
55. Cord 15 Amt
56. Cord 16 Amt
57. Cord 17 Amt
58. Cord 18 Amt
59. Cord 19 Amt
60. Cord 20 Amt
61. Cord 21 Amt
62. Cord 22 Amt
63. Cord 23 Amt
64. Cord 24 Amt

**LFO shapes** (8, append-only) — a GENERIC set. The manual's own shape table is not transcribed, so these names are ours. Replacing them means appending the missing ones and relabelling, never reordering.

0. Triangle
1. Sine
2. Sawtooth
3. Square
4. Pulse 33%
5. Pulse 25%
6. Random S&H
7. Random Smooth

**Arp modes** (8, append-only) — `Pattern` plays a factory pattern's key offsets; the others are generated modes.

0. Off
1. Up
2. Down
3. Up/Down
4. Forward Assign
5. Backward Assign
6. Random
7. Pattern

**Arp route** (3, append-only) — `docs/03-midi-spec.md` asks for this to be decided: both, selectable, is the answer. `Internal + MIDI` is the default because a player who has configured nothing expects to hear the plugin.

0. Internal
1. MIDI Out
2. Internal + MIDI

**Sync source** (2, append-only)

0. Host
1. Internal

**MIDI mode** (3, append-only)

0. Omni
1. Single
2. Multi

**Velocity curve** (5, append-only)

0. Linear
1. Soft
2. Hard
3. Compress
4. Expand

**Arp resolution** and the per-step DUR field share the hardware's 19-entry note-value table. It is not duplicated here: the
authoritative table, with its tick values and its one open question at index 14, is
`kArpDurationNames` in `proteus/ArpPattern.h`.

### `global_engine_mode` — Classic or Modern

Choice of two, `kEngineModes`, **default Classic (0)**. Classic reproduces the hardware; Modern
enables this plugin's documented deviations from it. **ADR 0006 holds the complete list of what
the switch governs** — a behaviour that differs from the hardware and is not in that list is a
bug, not a feature. Added to a frozen contract under rule 4 by that ADR, appended at the end of
`kGlobalSpecs` so no recorded automation shifts, and migrated at `kStateVersion` 3.

Note what it does NOT govern: a defect fix applies in both modes. The swing grid is the example —
swing used to be keyed to the master Resolution rather than to the pattern's own step, so on a
riff finer than the Resolution setting it delayed alternate *pairs* of notes instead of alternate
notes. Neither manual describes that and no evidence supports it, so it was simply wrong and is
fixed everywhere.

**Arp resolution in Pattern mode is a DELIBERATE DEVIATION from the hardware, and since ADR 0006
it only happens in MODERN mode.** In Classic, `global_engine_mode` = 0 — the default, and what any
session saved before that parameter existed reloads as — Resolution is inert here and the stored
phrase plays exactly as E-MU wrote it, bit for bit, at every setting. Everything below describes
what Modern does. The XL-7 manual
says "Note value has no effect when the mode is set to pattern" (p231), and that was reproduced
exactly: sweeping `seq_arp_resolution` across a stored pattern produced bit-identical note
onsets, measured on XLEAD pattern 29 ("LB 2", the phrase `arp:X-light` loads) at 0, 6000, 12000,
18000, 24000, 30000 and 42000 samples for every setting from 1/8t to 1/2t. We now **scale the
pattern's clock with it** instead: every event tick, every step duration and the cycle length are
multiplied by `resolutionTicks / 480`, so the same phrase measures 0, 3000, 6000, 9000, … at 1/16
and 0, 12000, 24000, 36000, … at 1/4. The relative rhythm the designer wrote — the rests, ties
and mixed step lengths — is untouched, because every tick scales by the same factor.

- **1/8 (the default, resolution index 6) is the identity**, so a player who never touches the
  control hears the phrase with the lengths E-MU wrote.
- **A Pattern-mode preset does not write its own Note Value into this parameter.** That byte is a
  don't-care field on the hardware precisely *because* Pattern mode ignores it, and the factory
  dumps show it: of Xtreme Lead-1's 47 Pattern-mode arps nineteen store a quarter note, and
  `arp:X-light` stores a dotted thirty-second for a phrase written entirely in sixteenths.
  Feeding that into a control that now has an effect would re-time every factory riff by an
  arbitrary factor, so `writeArpSettingsToParameters` writes the reference instead — the same
  judgement `PresetArp.h` already makes about the stored Gate of 1. The generated chord modes do
  use Note Value as their step length, and keep taking it.
- **Swing is unaffected by this.** The swing grid is the same `arpResolutionTicks(resolution)`,
  so it stretches by exactly the factor the pattern does and swing's relationship to the phrase
  is invariant under Resolution: re-timing a riff must not also change its feel.

Why we differ at all: the control sits on the master page with a note-value list on it, next to
Swing and Gate, and a player turning it expects the riff to re-time. The full reasoning, and the
monotonicity argument the cursor walk depends on, is `DEVIATION 2` at the top of
`proteus/ArpPlayer.h`. The host rig measures it in `arp` and `preset-arp-real`
(`tools/hostrig/Checks.cpp`), and `tests/unit/test_arp_player.cpp` pins the sample numbers.

**Filter types**: 50, listed with their pole order, class and build-confidence tier in
`docs/07-filter-types.md`.

## Rules

- Ranges, skews and defaults are defined once, in the header, and used by both the UI and
  the engine. Nothing re-derives them.
- Anything the front-panel macros can reach exists as a parameter.
- Choice option lists are append-only.
- Plugin state version is `2`, written into
  `getStateInformation`. Bump it on any schema change, and keep `setStateInformation`
  loading every older version: a session that will not reload is a set that does not
  happen (`docs/11-live-performance.md`).
- An unknown field in saved state is skipped, never a load failure.
