# The modulation matrix — what plays, what does not, and how to finish it

The patch bay: `src/core/include/proteus/ModMatrix.h` (the engine),
`src/core/include/proteus/CordMap.h` (the stored bytes), `src/core/include/proteus/Lfo.h`,
`src/core/include/proteus/LayerProgram.h`.

Measured over **all 17 banks in `banks/exb`** — 7,331 presets, 104,329 layers, 3,755,844 layer
cord slots (1,364,678 of them patched) and 108,920 preset cord slots. Everything below is a count
or a code number; no preset name, sample name or byte of sample data appears here or in the code
(CLAUDE.md rule 1). `tests/unit/test_mod_corpus.cpp` re-measures every figure in §1 and fails if
the reader and this document disagree.

---

## 0. The short version

The matrix is built, it is real-time clean, Filter Q is latched the way the hardware latches it,
and a player can patch all 24 cords by hand and hear them. **What does not work is a factory
preset's own routing**, because the source and destination code numbering is still mostly unknown:
**28.6% of the corpus's patched cords route and 71.4% do not**, and the three envelopes and two
LFOs — the sources that make a Proteus preset move — are among the ones not identified.

That is a data problem, not an engine problem. Closing it is an afternoon at a unit (§4) and one
table edit in `CordMap.cpp`.

---

## 1. What is established

### 1.1 Destination `168 + k` is "Cord (k+1) Amount" — PROVEN

The manual's destination list ends with "Cord 1-24 Amount", which is 24 entries, and codes 168..191
are exactly 24 contiguous codes. That much is arithmetic. What makes it proof is a falsifiable
prediction: modulating the amount of an **empty** cord does nothing, so a cord pointing at 168+k
should only exist in a layer whose cord **slot k** is itself patched.

| | count |
|---|---|
| cords targeting 168..191 | 255,969 |
| of those, whose slot *k* is patched | **255,828 (99.94%)** |
| exceptions | 141, over nine codes |

Code 191 — cord 24, the last one — accounts for 105 of the 141. That is what an off-by-one at the
end of an editor's list looks like, not a different meaning.

### 1.2 Two tiers: 24 cords per layer and 12 per preset — PROVEN

The manual's product description is explicit, and it is the sentence to go by:

> "The digital patch bay, with 24 cords per layer, (and 12 more cords per preset) lets you connect
> modulation sources to 64 destinations in any imaginable way."

Both tiers store **more slots than the hardware has cords**, and in both the surplus is always
empty. That is the shape of the record, and it is the same shape twice:

| tier | slots stored | cords | surplus |
|---|---|---|---|
| layer | 36, in every layer | 24 | 12, empty |
| preset | 12 (2,094 presets) or 16 (5,237) | 12 | 0 or 4, empty |

The older preset record stores **exactly the twelve the manual names**, which is the strongest
evidence available for the count; the newer one grew to sixteen the way the layer record carries
thirty-six. In the sixteen-slot record, **slots 9..15 are patched in 0 of 7,331 presets**.

**The two tiers do not share a destination code space.** The test that proved the layer tier's
cord-amount block (§1.1) was run again against the preset tier's candidate block, 128..143:

| | layer tier (168..191) | preset tier (128..143) |
|---|---|---|
| cords targeting the block | 255,969 | 2,585 |
| pointing at a patched slot *k* | **255,828 (99.94%)** | **216 (8.36%)** |

8.36% is chance. What the preset tier's destinations actually pair with is knobs: destinations
140..143 with sources 44..47, which are knobs 12..15, and destinations 69 and 70 with knobs 10 and
11 — preset-level targets, which by the labels that reach them are the preset's two effects
processors, not layer parameters.

So `cordDestForCode` answers for the **layer tier only**, a preset's cords resolve to nothing, and
a test pins that so the two tiers cannot be quietly merged later.

### 1.2a The layer tier's twelve spare slots are empty, not hardwired

The working assumption going in was that the extra twelve were hardwired routings the front panel
never showed. They are not:

| slots | patched | empty |
|---|---|---|
| 30..35 | **0** | 625,974 (all of them) |
| 24..29 | 3,812 | 1,248,136 |

So slots 30–35 are empty in 104,329 of 104,329 layers, and 24–29 are empty in 99.7% of them. They
are spare record space that a few hundred presets reach into. §1.1 agrees independently: there are
24 cord-amount destination codes, and they index slots 0..23. So does the manual's own sentence in
§1.2: the twelve extra cords it names are at PRESET level, a separate tier, and not twelve hidden
ones inside the layer.

The loader still applies all 36, because it costs nothing and the few hundred layers that do use
slots 24–28 get their modulation.

**The three permanently connected routings are not cords at all.** The manual: "There are three
permanently connected control routings: volume envelope to amplifier, pitch wheel to pitch and key
to pitch." The engine implements the first directly (the volume envelope is the voice's amplitude
envelope) and the third through the zone's root key; nothing looks for them in the cord list.

### 1.3 Source `32 + n` is real-time controller knob *n* (MIDI A..P) — PROVEN

The XL-7 manual says its sixteen knobs are "shown in the PatchCord menu as MIDI A through MIDI P",
and a preset carries sixteen controller labels (`E5CL`) and sixteen initial amounts (`E5IC`). The
offset that ties them together is measurable over a large, independent population:

| | count |
|---|---|
| presets whose controller labels at index 10 and 11 are the two "Aux" labels | 5,249 |
| of those, carrying the preset cord `42 -> 69` at +100 | **5,245** |
| of those, carrying the preset cord `43 -> 70` at +100 | **5,244** |

42 = 32 + 10 and 43 = 32 + 11. Two label/code pairs landing on the same offset in 99.9% of 5,249
presets is the mapping.

### 1.4 Source 12 is Velocity, in its "<" form — MEASURED

Two independent directions.

**Ubiquity.** A cord from source 12 is present in **104,176 of 104,329 layers (99.85%)**. Velocity
is the only source every layer of a factory bank would use.

**Polarity.** Its commonest routing is `12 -> 64` at exactly +100. The manual says "in general, <
modulation is the proper choice when modulating Volume" and defines "<" as reaching 0 at full
control value and -1 at zero. That is the only one of the three polarities under which a +100 cord
means "full velocity plays at the layer's own volume, zero velocity is silent". Any other polarity
at +100 would make a zero-velocity note play at full level, which no sampler does.

### 1.5 Destination 64 is Amp Volume — MEASURED

Actively modulated (amount ≠ 0) in **99.1% of the 51,648 layers whose filter is bypassed** and
60.6% of the 52,681 that have one. A destination that is near-universal and demonstrably not
filter-related can only be the amplifier on this instrument.

The preset labels agree: 47 presets label knob 8 "Vel>Vol" and point it at the amount of cord
`12 -> 64`. But the universality is the load-bearing evidence — see §3 for why the labels are not.

### 1.6 Destination 56 is Filter Frequency — MEASURED, and the weakest of the five

For it:

- the single most-targeted destination in the corpus, 363,685 cords, about 3.5 per layer;
- actively modulated in 76.7% of filtered layers against 3.3% of bypassed ones, a **23:1** ratio;
- knobs labelled "Tone" point at it in 96% of 12,495 direct cords, spread over **1,304 presets** —
  the one label result that is not confined to a single bank.

Against it: a different bank's 45 presets label knob 0 "Filter" and point it at destination **81**,
which is also filter-selective (83:1) and which occurs without 56 in only **3 of 104,329 layers**.
So 56 and 81 are both filter destinations, 81 never appears alone, and the evidence says 56 is the
main one without establishing what 81 is.

Routing 56 is the choice that is wrong in the right family if it is wrong at all. 81 stays unknown.

### 1.7 Cord amounts are ±100 — PROVEN

Maximum absolute amount over all 3,864,764 cord slots is exactly **100.0000**, and nothing exceeds
it. This is ADR 0003 part 3 and the contract now matches it.

### 1.8 Envelope rates: no integer range holds them — PROVEN

ADR 0003 part 2, re-measured independently here over the same 282,758 non-zero stage rates:

| grid | this measurement | ADR 0003 |
|---|---|---|
| on the 1/127 grid | 46.6% | 41.8% |
| on the 1/254 grid | 68.0% | 63.2% |
| on neither | **32.0%** | **36.8%** |

The two differ by the tolerance each used for "on the grid" and agree on the conclusion, which is
the part that matters: an `Int 0..127` parameter cannot round-trip over half of the factory
envelope timings and an `Int 0..254` cannot round-trip about a third. The contract carries a
normalised float, which is what the record stores.

### 1.9 The source and destination lists account for the manual's "64" exactly

The same product description says "The 64 modulation sources include three multistage envelopes and
two LFOs per layer" and "connect modulation sources to 64 destinations". `ModSource` holds 76
non-`Off` entries and `ModDest` holds 64, and the difference is accounted for rather than being a
sign that something is missing. Both are asserted in `test_mod_matrix.cpp`.

**Destinations: 64 is exact.** The manual's list expands to 40 named destinations, then ends with
"Cord 1-24 Amount", which is 24 more. 40 + 24 = 64.

**Sources: 64 is exact too, for the Proteus 2000.** Expanding the manual's list — polarity variants
counted separately, because a cord selects one — comes to exactly 64 at the end of the eight clock
divisors, with the Proteus 2000's twelve controllers (MIDI A-L). The twelve extra entries here are:

- **four more controllers**, MIDI M-P. The XL-7 has sixteen knobs "shown in the PatchCord menu as
  MIDI A through MIDI P", and the preset record's sixteen controller labels and sixteen initial
  amounts confirm sixteen is the count that matches the data;
- **eight arithmetic modifiers** — DC, the summing amp and the six processor outputs — which the
  very same sentence counts separately: "The patch bay also contains a set of arithmetic
  modifiers, allowing you to create complex synthesis models."

64 + 4 + 8 = 76. Nothing is missing, and the manual's figure corroborates the transcription instead
of contradicting it.

---

## 2. Two guards the data asked for

Both are measured, both are rare, and one of them is fatal if trusted.

### 2.1 Twenty layers would stick a note forever

**20 of the 104,329 layers store a non-zero Release 2 level on the volume envelope**, fourteen of
them at a full 100%. An amplitude envelope that never reaches zero never finishes, so its voice
never retires and the pool leaks one voice per note until the instrument goes silent.
`docs/11-live-performance.md` grades a stuck note with a crash, so `compileLayerProgram` forces the
final level to zero and counts it in `LayerProgram::clampedVolumeRelease`.

The preceding release stage is left alone, so the shape of the release is still the preset's; only
the destination changes.

### 2.2 A missing envelope record must not play silence

`EnvelopeParams` default-constructs with every stage level at zero, which is correct for a parser
and **silent** for a player: the note takes a voice, runs, retires and makes no sound. A layer
whose `E5Ev` chunk did not read would therefore look exactly like a broken load.

**0 of the 104,329 layers have an all-zero-level volume envelope**, and 0 are missing the record.
So an all-zero volume envelope never means "this preset is silent"; it only ever means "this
layer's envelope did not read", and falling back on the engine's own envelope is the right answer
rather than a guess. `LayerProgram::hasVolumeEnvelope` is that flag.

---

## 3. What is NOT established, and the attempts that failed

70 of the 75 source codes and 73 of the 77 destination codes in use. In particular **the three
envelopes and the two LFOs are not identified**, so a factory preset's own filter-envelope sweep
does not play. Writing down what did not work is the point of this section: the next person should
not spend the afternoon these cost.

### 3.1 The "literal label" trap — the one that looks strongest and is weakest

Some presets label their knobs with the parameter they move rather than with a macro word, and
those knobs point at one destination with total unanimity:

| knob label | destination | cords | **presets** |
|---|---|---|---|
| `Filt Atk` | 73 | 3,117 (100%) | **47** |
| `Filt Dcy` | 74 | 3,107 (100%) | **45** |
| `Amp Dcy` | 75 | 3,107 (100%) | **45** |
| `Amp Atk` | 76 | 3,107 (100%) | **45** |
| `Filter` | 81 | 3,107 (99%) | **45** |
| `Filter Q` | 82 | 3,107 (59%) | **45** |
| `Vel>Vol` | cord `12 -> 64` | 3,117 | **47** |
| `Vel>Fc` | cord `12 -> 56` | 3,098 | **45** |

The cord counts flatter this badly. **It is 45 to 47 presets of one bank**, counted once per layer;
one bank's convention repeated across its layers is one observation, not thousands. So the
attack/decay destinations are not mapped here even though their labels are unanimous — and there is
a structural reason to distrust them too: 73, 74, 75 and 76 would sit inside one eight-aligned
block, and two different envelopes cannot share one block.

`Vel>Vol` and `Vel>Fc` are used in §1.4–1.6 only as corroboration behind evidence that stands
without them.

### 3.2 Resonance: three banks, three different codes

| knob label | destination | presets |
|---|---|---|
| `Filter Q` | 82 | 45 |
| `Res` | 48 | 336 |
| `Res` | 47 | 204 |

Destination 47 is the **most filter-selective code in the whole corpus** — 13,146 active cords in
filtered layers against **8** in 51,648 bypassed ones, a ratio of 1,611:1. It is still not mapped,
because "this is a filter parameter" is not the same as knowing which one, and resonance is
note-on latched so getting it wrong is inaudible until it is loud.

### 3.3 The envelope-source test that looked conclusive and was not

Only 25.1% of layers programme a filter envelope, so a source code that *is* the filter envelope
should select those layers. Source 81 does — **96.4%** of the layers where it has an active cord
have a programmed filter envelope.

That number is an artefact. Counted over all of source 81's occurrences rather than only its active
ones, the figure is **25.3%**, which is the base rate to the decimal. The confound is that a layer
somebody edited is edited in more than one place: restricting to active cords selects edited layers,
and edited layers programme envelopes. The same artefact inflates codes 8, 9, 88, 99, 105 and 167
in exactly the same way.

The equivalent test on the auxiliary envelope saturates: almost every low-count source shows
P(aux envelope programmed) between 0.987 and 1.000 against a base rate of 0.443, for the same
reason.

### 3.4 Why the big codes resist everything

Sources 17 (101,937 layers), 22 (103,088), 104 (103,156), 96 (90,645), 81 (87,260), 20 and 21
(45,8xx each) are in nearly every layer because the Proteus X converter writes a fixed cord template
into every layer, very often with an amount of **exactly 0.00**. A code that appears everywhere
correlates with everything, which is what defeats every statistical approach above.

The template is visible directly in the slot census — the commonest pairs per slot are the same in
more than half the corpus — and reading it is how §1.1 and §1.3 were found, but it cannot name a
source on its own.

### 3.5 One thing the template DID settle: amounts are added, not multiplied

A cord's amount can itself be modulated ("Cord 1-24 Amount"). Whether that contribution is **added
to** the amount or **multiplied by** it is not in the manual, and the corpus answers it: factory
layers routinely store a real source, a real destination and an amount of **exactly 0.00**,
together with a second cord driving that first cord's amount. In one measured template, cord 10 is
`velocity -> amp volume` at 0.00 and cord 11 is a knob into `Cord 10 Amount` at +80.

Multiplying would make every one of those patches permanently silent, because zero times anything
is zero, and the knob the preset names would do nothing at all. Adding makes the knob that cord's
amount control, which is plainly what the preset is built to do.

---

## 4. How to close this

At a unit or in Proteus VX, in commonness order so each answer unlocks the most cords:

1. **Set one cord at a time on one layer and save.** Source first: point a known knob (MIDI A) at a
   known destination, then change only the source and diff the byte at `E5Cd+4`. Fifteen sources
   covers the template; the full list is ~64.
2. **Priority order for sources**, by the number of layers each appears in: 12 (done, 104,176),
   104 (103,156), 22 (103,088), 17 (101,937), 96 (90,645), 81 (87,260), 20 (45,862), 21 (45,853),
   11 (30,328), 8 (30,215), 80 (17,064), 88 (13,326), 18 (6,447), 9 (4,530), 167 (4,739),
   160 (2,074).
3. **Priority order for destinations**, by patched cords: 56 (done, 363,685), 48 (181,908),
   64 (done, 114,631), 8 (102,743), 73 (51,677), 57 (50,309), 75 (47,838), 104 (46,165),
   65 (31,114), 81 (22,857), 74 (20,006), 82 (19,304), 47 (15,408).
4. Fill in `cordSourceForCode` / `cordDestForCode` in `src/core/src/CordMap.cpp` and raise each
   entry's grade. Nothing in `ModMatrix.h` changes. `test_mod_corpus.cpp`'s coverage case will show
   the routed share climbing.

The same session can close the filter-type codes (ADR 0003 part 1); `FilterTypeCode.cpp` holds the
54-code census in commonness order for exactly that purpose.

---

## 5. What the engine assumes where the manual is silent

Marked so that a reference render can correct them one constant at a time.

| thing | reading | basis |
|---|---|---|
| Pitch at full-scale cord | ±31.6 semitones | **MEASURED** from the manual's PatchCord Amount Chart: 1 semitone at amount 3, 5 at 16, 21 at 66, 25 at 79 — 3.16 units per semitone across the printed range |
| Amp Volume modulation | **linear** gain offset, `1 + sum` | the manual's "lower key velocities would scale back the volume" is a multiply, and read linearly the standard `Vel < -> AmpVol` at +100 comes out as exactly `velocity/127`. Read as dB over the layer volume range's 96 dB, the same routing puts a velocity-100 note 20 dB down, which no instrument does by default |
| Amp Pan | equal power, ±64 units full scale | neither manual states a pan law; equal power is the one that keeps a modulated pan from pumping |
| Filter Freq modulation | linear in the normalised 0..1 axis | the morph is defined on that axis (docs/05); no chart is printed |
| Envelope rate modulation | linear in the normalised rate | consumed **at note-on**, see below |
| LFO rate modulation | moves the rate **index**, not the frequency | the index-to-Hz curve is exponential (`1.589135 · 2^(i/35) − 1.507666`, max error 0.00063 Hz over 72 measured pairs), so a fixed amount must mean a fixed interval at both ends |
| LFO pattern shapes | step tables named for what the manual's figure draws | the figure is a picture with no numbers; isolated in tables in `Lfo.cpp` so one can be corrected alone |
| LFO Variation | always 0 | the field that would hold it is not decoded — docs/12 §5 says `E5LF+4` is rate-like, not percentage-like, and "is not named Variation" |

### Known limitation: envelope-rate destinations are consumed at note-on

The manual lists the nine envelope-rate destinations as live, meaning modulating one changes the
rate of a segment that is already running. `EnvelopeBank` computes a segment's coefficients when
that segment starts, so a rate change mid-segment has nothing to act on. The matrix computes these
destinations every block like any other; the engine applies them when the voice starts.

This is an engine limitation, not a decode gap, and it is stated rather than hidden. Fixing it means
letting `EnvelopeBank` recompute a running segment's coefficients from the remaining distance and
time, which is a change to the envelope DSP and belongs with whatever settles the rate-to-seconds
curve (docs/02).

---

## 6. Real-time shape

`ModMatrix<Lanes>` is lane-interleaved like `EnvelopeBank`, `SvfSection` and `ZPlaneVoiceFilter`,
because docs/05 measured batched voices at ~4.6% of a Pi 4 core against ~25% one at a time and an
engine that went back to one voice at a time would undo it.

Being honest about the inner loop, the way `Voice.h` is about its pass 1: *evaluating* the cords is
a sparse scatter and does not vectorise. What the layout buys is everything either side — sources
arrive lane-interleaved from banks that do vectorise, destinations are written lane-interleaved so
the voice hands the block straight to the filter, and **the scatter runs once per 32-sample control
block**, so its cost is divided by 32 before it is compared with anything.

There is deliberately no per-sample path. `ZPlaneVoiceFilter::kControlBlock` and
`VoiceGroup::kChunk` are both 32, so per-block is the finest rate anything downstream can observe;
a per-sample destination would be computed 32 times and discarded 31 of them.

The Q latch is structural rather than remembered: latched and live destinations live in separate
arrays, `noteOn` is the only thing that writes the latched one, and `updateBlock` never names it.
`tests/unit/test_mod_matrix.cpp` asserts it by trying — a live LFO on Filter Res, a hundred blocks,
and the value must not move a bit.

---

## 7. Adjacent findings, verified in the manual and NOT acted on

Both came up while the matrix was being built, both are about the voice pool rather than the
matrix, and both are quoted from the manual rather than paraphrased.

### 7.1 Polyphony is 128, not 64

> "The power of Proteus 2000 begins with 128 voice polyphony, which means that 128 different
> instrument lines can be played at once!" — Proteus 2000 manual, Introduction

The XL-7 manual says the same ("128 voice polyphony ensures that you can play and sequence the most
complex material"). `VoiceEngine::kMaxVoices` is **64** and `docs/00-spec.md` says 32-64, so the
project is at half the instrument's polyphony.

**Raising it is structurally free, and that was verified rather than assumed.** `kMaxVoices` is one
constexpr and `kNumGroups` derives from it; 128 / 4 lanes = 32 groups, so the batch-of-four
structure is untouched. Set to 128, the whole suite builds and **all 270 tests pass**, including
the real-time gate. Memory goes from 226 KiB to about 441 KiB for the engine (a `VoiceGroup<4>` is
13,760 bytes, of which the matrix is 4,896), which is nothing on any target.

**It was left at 64 anyway**, because the cheap part is not the part that matters. Doubling the
pool doubles worst-case CPU, and `docs/11-live-performance.md` is explicit that "worst case is the
budget, not average... Measure it on a Raspberry Pi 4 and on the lowest-spec Mac we claim support
for" — while `docs/02-dsp-spec.md`'s own budget table still reads **TODO** for every target. Going
to 128 would be making a performance commitment against a budget nobody has measured yet, on
hardware this session cannot reach. It is one constant and a Pi, in that order.

### 7.2 Chorus doubles a layer's voice cost, and we cannot yet tell which layers

> "Every layer with chorus turned on uses twice the polyphony for that layer." — both manuals

So the voice budget is not a note count, and a worst-case CPU measurement has to account for it.
We cannot act on this yet for a reason already recorded in `docs/12-preset-parameters.md` §8: the
two oscillator percentage fields that look like Chorus Amount and Chorus Width **are not named
Chorus**, because they quantise on different denominators (k/128 and k/127) and one Chorus page
would not. Until that is settled against a unit, nothing in the engine knows which layers chorus,
so nothing can charge them double.

Whoever has a unit can close it in one step, and §8 of that document says which: set Chorus Amount
to 50 and Width to 50 on one layer, save, and compare.
