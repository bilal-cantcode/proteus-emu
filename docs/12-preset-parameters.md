# Preset DSP parameters — verified format

What is inside the preset tree that `Bank` walks past: oscillator, amplifier, filter,
envelopes, LFOs, function generators and patchcords. Reader: `src/core/include/proteus/PresetParams.h`.

Everything here was measured against **all 17 banks in `banks/exb`** — 7,331 presets,
104,329 layers — and cross-checked against **all 11,904 preset dumps in `banks/syx`**.
Where this contradicts an earlier assumption, the bytes won.

**PROVEN** below means a measured byte-level result, with the number of records it holds
over. **INFERRED** means the position and range are measured but the *meaning* rests on
the manual's parameter list. **UNKNOWN** means exactly that, and the reader hands those
bytes back rather than naming them.

---

## 1. The two formats carry the same parameters

The `.exb` is a Proteus X conversion of the same ROM the `.syx` dumps came off. 482 of
Xtreme Lead-1's 512 presets exist in both under the same name, and so do most of Vintage
Pro's, Mo'Phatt's and Planet Earth's. **1,491 presets agree in both formats on layer 0-3
filter type, filter frequency, filter Q and amp pan simultaneously** — those are the
"trusted pairs" every cross-check below is measured over. The residual ~5% of
name-matches are genuinely different presets (ROM revisions, or two ROMs reusing a name).

This matters because the two formats have complementary weaknesses. The `.exb` stores
parameters as **big-endian IEEE-754 float32** already in human units, which makes them
readable but says nothing about the hardware's own integer range. The `.syx` stores the
hardware integer, which the manual's printed ranges then name. Neither alone would have
settled Filter Freq; together they settle it in one step.

### The `.syx` word grid starts at offset 17, not 16

`docs/04-sysex-format.md` reasoned that the 1,509-byte payload is "754 14-bit values plus
a trailing 7-bit value". The odd byte is at the **front**, not the back:

```
payload[0..15]      preset name, 16 ASCII characters
payload[16]         one byte, not decoded
payload[17..1508]   746 little-endian 14-bit words:  lo = p[17+2k], hi = p[18+2k]
```

Reading the grid one byte early is why the preset body looked undecodable. With the
correct base the record resolves immediately:

```
payload[0..15]        name
payload[16..240]      preset common, 225 bytes
payload[241..557]     layer 0  |  317 bytes
payload[558..874]     layer 1  |
payload[875..1191]    layer 2  |
payload[1192..1508]   layer 3  |   1192 + 317 == 1509 exactly
```

PROVEN: the filter type of `.exb` layer *n* is found at `241 + 317n + 60` in the `.syx`
for every layer of every trusted pair. The four layer bases and the 317-byte stride fall
out of that and add up to the record size with nothing left over.

---

## 2. Chunk inventory

Chunk sizes do not vary across the corpus, which is what makes a field census possible.
Two record generations exist and both are read by the same code.

### Preset — children of `E5P1`, walked from `chunk.body()` (offset + 10)

| Tag | Size | Count | What |
|---|---|---|---|
| `Phdr` | 148 or 154 | 7,331 | name, group name, flags |
| `E5IC` | 20 | 7,331 | 16 initial controller amounts |
| `E5CL` | 516 | 7,331 | 16 controller labels |
| `E5MP` | 12 | 7,331 | two floats — UNKNOWN; non-default in 26 presets |
| `EXPs` | 12 | 7,331 | UNKNOWN; non-default in 6 presets |
| `LIST[AEL ]` → `E5E1` | 12 | 2 per preset | UNKNOWN |
| `LIST[RmpL]` → `ERmp` | 14 | 2 per preset | a float, always 0.25 — UNKNOWN; non-default in 8 |
| `LIST[CrdL]` → `E5Cd` | 10 | 12 or 16 | preset patchcords |
| `LIST[E5VL]` → `E5V1` | — | 0–928 | layers |
| `EXEd` | 72–176 | 1,338 | Proteus X editor extras — UNKNOWN, not needed for playback |

148-byte `Phdr` goes with 12 preset cords (2,094 presets); 154-byte goes with 16 (5,237).

### Layer — children of `E5V1`, walked from `offset + 8`

`E5V1` is a **container**: its children start at `offset + 8`, with no index word to skip.
Reading from `offset + 10` yields a garbage tag and a phantom multi-megabyte chunk. Same
trap `Bank.h` documents; it bites here too.

| Tag | Size | Per layer | What | Non-default layers |
|---|---|---|---|---|
| `Vhdr` | 16 | 1 | zone count, pitch bend range | 46,279 |
| `E5Vs` | 14 | 1 | five 16-bit values — UNKNOWN | 706 |
| `E5MP` | 12 | 1 | two floats — UNKNOWN | 45,522 |
| `LIST[TWL ]` → `ETW ` | 8 | 3 | key / velocity / real-time windows | 121,958 |
| `LIST[CCWL]` → `ECCw` | 10 | 5 | conditional windows — UNKNOWN | **143** |
| `E5Oc` | 40 or 50 | 1 | oscillator | 70,386 |
| `E5Am` | 12 | 1 | amplifier | 89,120 |
| `E5Fl` | 62 | 1 | filter | 55,935 |
| `LIST[EvL ]` → `E5Ev` | 64 | 3 | envelopes | 250,364 |
| `LIST[LFOL]` → `E5LF` | 22 | 2 | LFOs | 163,536 |
| `LIST[FuGL]` → `EFGn` | 417 | 3 | function generators | **1** |
| `LIST[CrdL]` → `E5Cd` | 10 | 36 | patchcords | 1,364,678 cords |
| `LIST[E5ZL]` | — | — | zones — `Bank`'s job | — |

`E5Oc` version 2 (40 bytes, 22,496 layers) has no `LIST[FuGL]`; version 3 (50 bytes,
81,833 layers) does. The fields decoded below sit at identical offsets in both.

**`E5Fl` is 62 bytes and only the first 21 are ever non-zero.** Offsets 21–61 are zero in
all 104,329 layers and 15–20 are non-zero in seven. Reserved space, not hidden parameters.

---

## 3. Function generators are unused — the single most useful finding

**All 245,499 `EFGn` records in all 17 banks are byte-identical except one, which differs
by one byte at offset 294.** Only seven byte positions are ever non-zero across the whole
corpus, six of them the shared default.

No factory preset in this library programs a function generator. A voice engine that
implements envelopes, LFOs and cords and *ignores function generators entirely* reproduces
every preset in this corpus exactly. That removes 417 bytes × 3 per layer of unknown
format from the critical path.

The default is: version 1, a float32 at +8 reading **4.0815** — the same number as the
default LFO rate, so this is very probably a rate — and byte +19 = 16.

---

## 4. Envelopes — `E5Ev`, three per layer

Six stages: Attack 1, Attack 2, Decay 1, Decay 2, Release 1, Release 2.

| Offset | Type | Field |
|---|---|---|
| +0 | be32 | version, always 2 |
| +4..+7 | — | zero in all 312,987 records |
| +8 | u8 | mode: 1 (311,896) or 2 (1,091), nothing else |
| +9 | u8 | envelope repeat, 0 or 1 |
| +10 + 9*s | f32 | stage *s* rate, normalised [0, 1] |
| +14 + 9*s | f32 | stage *s* level, percent [-100, +100] |
| +18 + 9*s | u8 | zero in all 1,877,922 stage records |

**Stage order is A1, A2, D1, D2, R1, R2 — PROVEN by musical sense, not assumption.** The
first layer read decodes to rate 0/level 100, 0/100, 0/100, then 0.315/95.3, then
0.197/0, then 0/0: instant attack to full, held, a slow fall to 95%, a release to silence.
Under any other stage order the same bytes say the release rises instantly to 100%, which
no envelope does. The same bytes also settle rate-before-level: swapped, the record claims
a 100-unit rate and a 0% level on the attack.

**Rate scaling: hardware value = `rate01 × 254`.** PROVEN against the `.syx` on 18,299 of
19,776 stage readings. The front panel shows **0..127**, i.e. half of this.

That factor of two is not cosmetic, and anyone putting envelope rates into a parameter
should read this paragraph. Of the 282,758 non-zero stage rates in the corpus:

| | count | share |
|---|---|---|
| lands on an **even** hardware step — exactly representable in 0..127 | 144,117 | 51% |
| lands on an **odd** hardware step — needs the full 0..254 | 68,277 | 24% |
| **not on the 1/254 grid at all** | 70,364 | 25% |

The third row is the interesting one. Those values sit *between* hardware steps, by 0.08 to
0.38 of a step — near the grid, not on it. The `.exb` is a Proteus X bank, not a byte-exact
hardware dump, and Proteus X evidently edits envelope rates at finer resolution than the
unit's own front panel. So **a 0..127 integer cannot round-trip about half of these
presets' envelope rates**, and a 0..254 integer cannot round-trip a quarter of them.
`rate01` is kept as a float for exactly that reason.

**Level scaling: the stored percent is the hardware integer.** PROVEN at 83–91% per slot
against the `.syx`. Values are multiples of 100/127, so the hardware parameter is
**0..±127 displayed as 0..±100%**.

### Which envelope is which — PROVEN

| Slot | Envelope | Layers with any negative level |
|---|---|---|
| 0 | Volume | **0** of 104,329 |
| 1 | Filter | 3,192 |
| 2 | Auxiliary | 6,100 |

The manual: *"On the Volume Envelope, levels can only be set to positive values."* Nothing
else in the record distinguishes the three, and nothing needs to. Envelope Repeat is also
never set on slot 0 (0 layers, against 150 and 45) — consistent, and a second check on the
same conclusion.

### The rate-to-time curve is NOT in this data

The manual says the displayed 0..127 spans "approximately 1 ms to 160 seconds" and prints
no table. The `.exb` stores a normalised rate and the `.syx` stores the same integer;
**neither carries a time.** So the mapping from rate to seconds, and the non-linear segment
shape `docs/02-dsp-spec.md` calls for, cannot be derived from the corpus. This is the one
place where the preset data genuinely does not answer the question, and it needs a
reference render or a hardware measurement. Do not invent it: a wrong envelope curve is
audible on every single note.

#### Three official sources checked, none of them has a table

Searched end to end, 2026-12-30:

| Source | Pages | What it says about rate units |
|---|---|---|
| Proteus 2000 Operation Manual rev D | 210 | Endpoints only: *"Defines the Volume Envelope rates from 0 to 127 (approximately 1 ms to 160 seconds)"*, repeated verbatim for the Filter Envelope. No table. |
| XL-7 Operation Manual rev F | 364 | The same two sentences, same wording. No table. |
| Proteus Family MIDI SysEx Specification v2.2 | — | Every rate parameter — `LAYER_VENV_ATK1_RATE` id 1794, `…DCY1…` 1796, `…RLS1…` 1798, and the Filter and Aux equivalents from id 1807 and 1820 — is listed as `min = 0; max = 127` with **no unit at all**, in tables that give `%`, `ms` and `dB` freely elsewhere. |

The only numeric table anywhere near the envelope pages is the 25-entry *tempo-based* note
division list (8/1 down to 1/32), which is a note value, not a time. The grep that looks like
it should find a rate table — any line carrying two or more `ms`/`sec` figures — returns
nothing in either manual.

So the curve is not recoverable from documentation, and `docs/02-dsp-spec.md`'s former claim
that "rate tables come from the manual" was simply wrong. That line is what let a placeholder
curve into `envTimeFromRate` / `envTimeFromRate01` looking like a decoded fact.

#### The placeholder curve is measurably wrong

The placeholder is geometric between the two endpoints: `t = 0.001 × 160000^(rate/127)`.
Inverting it over every compiled layer program and bucketing by panel value shows why that
cannot be the hardware's curve. Of the **non-zero** volume-envelope release stages:

| Bank | Non-zero R1 stages | Under 44 ms | Under 93 ms |
|---|---|---|---|
| Xtreme Lead-1 | 660 | 619 (93.8%) | 638 (96.7%) |
| Planet Earth | 1,281 | 1,034 (80.7%) | 1,125 (87.8%) |
| Vintage Pro | 1,188 | 1,144 (96.3%) | 1,188 (**100%**) |

Vintage Pro is pianos, strings, brass and organs. A curve under which every single one of its
1,188 programmed releases finishes inside 93 ms is not the curve E-MU shipped — that is a
click on note-off, on every preset, across the whole library. The factory data clusters at
panel 8–70, and the placeholder spends almost all of its useful travel above 70: it puts
panel 48 at 93 ms and only reaches 0.42 s at panel 64.

Whatever the true curve is, this is the constraint it has to satisfy: **the panel 8–70 band
has to land roughly in 10 ms – 3 s**, because that is where the factory library lives.

#### E-MU printed the table — in the PREVIOUS manual

Proteus/1 operation manual, **p.116, "LFO, DELAY and ENVELOPE TIMES"**. Knob → seconds, for
every stage. The envelope axis there is 0..99, not the Proteus 2000's 0..127.

| Knob | Alt attack | Hold | Decay | Release | Aux attack | Delay (0..127) |
|---|---|---|---|---|---|---|
| 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| 5 | 0.125 | 0.125 | 0.125 | 0.125 | 0.125 | 0.125 |
| 10 | 0.25 | 0.25 | 0.25 | 0.25 | 0.25 | 0.25 |
| 15 | 0.4 | — | — | 0.4 | 0.5 | — |
| 20 | 0.6 | 0.4 | 0.4 | 0.6 | 0.8 | 0.6 |
| 30 | 1.2 | 0.8 | 0.75 | 1.2 | 1.5 | — |
| 40 | 2.2 | 1.3 | 1.5 | 2.2 | 2.75 | 1.5 |
| 50 | 4 | 1.75 | 3 | 4 | 5.25 | — |
| 60 | 9 | 2.3 | 5 | 9 | 9 | — |
| 70 | — | 3.2 | 9 | — | — | — |
| 75 | 15 | 3.5 | 12 | 15 | 23 | 3.5 |
| 80 | 20 | 4.2 | 18 | 20 | — | 4.2 |
| 99 | 60 | 6.5 | 40 | 60 | 136 | — |

Three things make this trustworthy rather than a lucky find:

* **Alt attack and Release are identical to the digit**, and the page's own note explains why:
  *"the alternate and auxiliary envelope parameters are identical except for the attack times"*.
  An extraction artefact would not reproduce a documented relationship.
* **The stages have genuinely different ceilings** — Hold tops out at 6.5 s, Decay at 40 s,
  Release at 60 s, Aux attack at 136 s. So the hardware used per-stage ladders, which is
  consistent with `docs/02-dsp-spec.md`'s "non-linear segment curves".
* Fitting the same `a·2^(x/k) − b` family that recovered the LFO curve in §5 gives
  `0.296·2^(x/12.93) − 0.284` for Release, within 5% from knob 10 to 50 and 21% worst case at
  knob 60. Close, but not exact — so the engine **interpolates the printed points** rather than
  substituting a formula, and reproduces all twelve exactly.

#### How it maps onto the Proteus 2000, and what is assumed

Knob and panel are read as **the same axis**, with the Proteus 2000's extra 28 steps as travel
added on top:

```
panel 0..99    → the Proteus/1 times above, unchanged
panel 99..127  → 60 s rising to the Proteus 2000 manual's documented 160 s
panel 0..5     → the manual's "approximately 1 ms" rising to the printed 0.125 s
```

This is the reading that leaves every published number from both manuals intact. Rescaling the
axis by 127/99 instead would move all twelve printed Proteus/1 points *and* still need the top
stretched, honouring neither. It also explains the two manuals' different floors: 0..99 is the
old range and the Proteus 2000 added slower times above it, so the bottom of the ladder is the
same in both, and 1 ms sits just above zero where the Proteus/1 table simply prints nothing.

**It is corroborated by the corpus.** Factory volume-envelope rates cluster at panel 8–70, with
releases concentrated at 8–47. On this ladder that band is **0.2 s – 3.3 s** — exactly where a
sample library's releases belong. The geometric placeholder mapped the same band to 2–44 ms.
After the change, non-zero releases under 44 ms in Xtreme Lead-1 fall from **93.8% to 0.3%**,
and presets read as what their names say: `pad:Strings Box` 0.29 s attack / 1.58 s release where
it had 3 ms / 26 ms, `bas:ReedBass` 0.76 s and 1.31 s decays where it had 9 ms and 20 ms.

**Still assumed, and worth a reference render:** that a Proteus 2000 reuses its predecessor's
ladder at all, and the shape between the printed points. `envTimeFromRate01` carries one ladder
for every stage even though the Proteus/1 prints four; wiring per-stage curves needs the stage
index at the call site and has not been done.

#### Remaining lead

**Tempo-based envelopes in the corpus.** 1,091 of the 312,987 `E5Ev` records are mode 2. In that
mode the hardware displays note divisions, and the tempo table has exactly 25 entries — so if
`rate01` on those records encodes a division index, the pairs give an independent check on the
ladder above, the way §5's LFO curve was recovered (max error 0.00063 Hz from 72 pairs). Not yet
checked.

Note also, from the SysEx spec: `LAYER_VOL_ENV_MODE` is `min = 0; max = 2` with **0 = factory**,
1 = abs time-based, 2 = tempo-based. That confirms as documented what `PresetParams.h` had only
inferred from the manual's three modes — and the absence of mode 0 from all 312,987 `.exb`
records confirms that a Proteus X conversion resolves "factory" into explicit stage values.

---

## 5. LFOs — `E5LF`, two per layer

| Offset | Type | Field | Status |
|---|---|---|---|
| +0 | be32 | version, always 2 | |
| +4 | f32 | **delay**, seconds, [0, 21.7] | PROVEN |
| +8 | f32 | **rate, in Hz** | PROVEN |
| +12 | u8 | rate tempo division, 1..25 | PROVEN |
| +13 | u8 | **shape**, 0..15 (plus 0xFF in 247 records) | PROVEN |
| +14 | f32 | **variation**, the percentage divided by 16 | PROVEN |
| +18 | u8 | sync: 0 is key sync, 1 is free run | PROVEN |
| +19 | u8 | rate is tempo-based, 0 or 1 | PROVEN |
| +20 | u8 | delay tempo division, 0..25 | PROVEN |
| +21 | u8 | zero in all records | |

**Rate is never zero in any of the 208,658 LFOs**, and its range is `[0.08, 18.147]` Hz —
which is the manual's stated LFO span, *"absolute frequency values from 0.08 Hz to
18.14 Hz"*, to the hundredth. That alone identifies the field.

**Rate tempo division is 1..25 and the manual's tempo table has exactly 25 entries**, 8/1
down to 1/32. The `.syx` stores a single signed rate field where negative means
tempo-based, and `-division` matches `E5LF+12` on 1,807 of 2,153 tempo-based readings,
while `E5LF+19` agrees with "the `.syx` rate is negative" on 6,423 of 6,604. Two
independent confirmations of the same structure.

**Shape** matches the `.syx`'s own shape field on 6,311 of 6,604 readings. The manual draws
17 shapes; only indices 0..15 occur here, so one is unused by every factory preset. 0xFF
appears in 247 records and is the converter writing −1, which is Random.

**Names.** E-MU's SysEx specification numbers them: −1 random, 0 triangle, 1 sine, 2 sawtooth, 3 square, then
33%, 25%, 16% and 12% pulse, the four patterns, sine 1,2, sine 1,3,5, sine + noise, hemi-quaver at 15. Its
printed list repeats "sine" at 4 and so runs to 16, against its own stated maximum of 15. The second sine is
a misprint. The four pattern waves are the ones presets patch to pitch at +38, the amount the manual gives for
them, and those are 8 to 11; one place up, 12% pulse would be among them and "neener" never patched to pitch.

**Delay and Variation.** Matched against the `.syx` dumps of 2,249 presets found in both formats. Every `.syx`
delay step always arrives as the same number of seconds at +4, and every variation percentage as itself over
16 at +14, which is why that field looked like a time in sixteenths of a second.

### The hardware's LFO rate curve, measured

The `.exb` gives Hz directly, so the engine needs none of this; it is here because a
`.syx` reader does, and because it is a clean result. Fitting the 72 measured
index→Hz pairs:

```
rateHz(index) = 1.589135 * 2^(index / 35) - 1.507666        index 0..127
```

**Maximum absolute error 0.00063 Hz over all 72 measured indices**, including both
endpoints: index 0 → 0.081 Hz, index 127 → 18.147 Hz. Not a table — a formula.

---

## 6. Filter — `E5Fl`

| Offset | Type | Field | Status |
|---|---|---|---|
| +0 | be32 | version, always 1 | |
| +4 | u8 | filter type code | PROVEN |
| +5 | f32 | **frequency**, normalised [0, 1]; hardware = `× 255` | PROVEN |
| +9 | f32 | **Q / resonance**, normalised [0, 1]; hardware = `× 127` | PROVEN |
| +13..+61 | — | zero in all but seven layers | |

The strongest single result in this decode. Against the `.syx`: type agrees on 4,813 of
5,454 layer readings, frequency on 5,167, Q on 5,198 — and the hardware integers are
**0..255 for Freq and 0..127 for Q**, which is exactly what the manual's filter page
prints (`FILTER  Freq: 255  Q: 019`).

Per `docs/07-filter-types.md`, Freq is the morph axis as well as a cutoff. One control,
not two; the parser returns one number.

### The type code is NOT a 1..50 index — UNRESOLVED

**54 distinct codes occur.** `docs/07` names 50 filters. The code is structured: the top
two bits split it into three groups, of 11, 10 and 33 codes.

| Group (`code >> 6`) | Codes | Count |
|---|---|---|
| 0 | 0, 1, 2, 8, 9, 16, 17, 18, 32, 33, 34 | 11 |
| 1 | 0, 1, 2, 8, 16, 17, 32, 33, 40, **63** | 10 |
| 2 | 3 … 35, contiguous | 33 |

Two things are worth noticing and neither is proof. `docs/07` counts **11 six-pole and 33
twelve-pole** filters, which matches groups 0 and 2 exactly. And within group 0 the low
bits cluster as {0,1,2}, {8,9}, {16,17,18}, {32,33,34} — which matches the manual's LPF
(3 of them at 2, 4 and 6 poles), HPF (2), BPF (3) and the three 6-pole EQ+ "Swept" filters,
in the manual's own order. That is suggestive enough to be worth writing down and nowhere
near enough to ship a name table on.

**`code == 127` means no filter.** It is the most common value in the corpus — 51,648 of
104,329 layers — and it is the single isolated code in its group. That it means *bypass*
rather than a 51st filter type is INFERRED.

Code census, all 104,329 layers:

```
  0:23160   1:18658   2:1122    8:694     9:717    16:298   17:423   18:1371
 32:339    33:685    34:311    64:333    65:469    66:557   72:361   80:136
 81:163    96:2      97:4     104:6     127:51648 131:410  132:209  133:527
134:242   135:89    136:49    137:195   138:11    139:25   140:13   141:5
142:74    143:38    144:30    145:7     146:115   147:8    148:295  149:11
150:15    151:165   152:67    153:20    154:13    155:6    156:25   157:10
158:31    159:28    160:38    161:46    162:46    163:9
```

`docs/07` says preset usage should rank which filters to build first. It still can — the
ranking above is real — but it ranks *codes*, and turning that into names needs a unit.

---

## 7. Amplifier — `E5Am`

| Offset | Type | Field | Status |
|---|---|---|---|
| +0 | be32 | version, always 1 | |
| +4 | f32 | **volume, dB** | PROVEN |
| +8 | i8 | **pan**, negative is left | PROVEN |
| +9 | u8 | UNKNOWN, 0..3 | real parameter, unnamed |
| +10, +11 | — | zero | |

Observed volume range across all 104,329 layers is **exactly [-96, +10] dB**, and the
manual says *"the value range for the volume is from -96 dB to +10 dB"*. Pan is **exactly
[-64, +63]**, and the manual says *"from 64L to 0 (left) and 0 to 63R (right)"*. Neither
range is one the wrong offset would produce.

`E5Am+9` is a real hardware parameter — it matches a field in the `.syx` layer block on
5,441 of 5,454 readings — and it has exactly four values. Mix Output / FX send routing is
four-valued and lives in the layer's edit menu, which makes it the obvious candidate, and
obvious is not proof, so it stays `unknownMode`.

---

## 8. Oscillator — `E5Oc`

| Offset | Type | Field | Status | `.syx` layer offset |
|---|---|---|---|---|
| +0 | be32 | version, 2 or 3 | | |
| +14 | i8 | **transpose**, semitones, [-36, +36] | PROVEN | +38 |
| +15 | i8 | **coarse tune**, semitones, [-36, +24] | PROVEN | +30 |
| +16 | f32 | **fine tune**, cents | PROVEN | +32 |
| +6 | u16 | **start delay**: ms, or a note value 1..25 when +38 is 1 | PROVEN | +50 |
| +10 | f32 | **sound start offset**, percent | PROVEN | +52 |
| +20 | f32 | **glide rate**, seconds/octave, [0, 32.738] | PROVEN | +44 |
| +24 | u8 | **non-transpose**, 0 or 1 | PROVEN | +40 |
| +25 | u8 | **solo mode**, 0..8 | PROVEN | +54 |
| +27 | f32 | chorus width, percent: 100 where the `.syx` has 0 | INFERRED | +36 |
| +31 | f32 | chorus amount, percent | INFERRED | +34 |
| +37 | u8 | **glide curve**, 0 linear, 1..8 exponential | PROVEN | +46 |

**Fine tune is in cents and the unit proves itself**: every stored value is a multiple of
**1.5625 cents**, which is 1/64 semitone — the manual's own unit for Fine (*"1/64 semitones
(or 1.56 cents)"*). Range ±100 cents = ±64 steps; eleven layers of 104,329 store more than
that and the reader clamps them.

Transpose and coarse tune sit adjacent in the chunk, in the manual's own page order
(Transpose, then Tuning: Coarse and Fine), and the `.syx` puts coarse and fine adjacent at
+30 and +32 — the Tuning page as one unit. Both readings agree, which is why the
assignment is called PROVEN; if a unit ever says otherwise, the two are a one-line swap.

### How the rest was named

The SysEx specification lists the layer's parameters in order, and that order is the `.syx` layer block at two
bytes each: volume +0, pan +2, submix +4, the three windows, coarse +30, fine +32, detune +34, detune width
+36, transpose +38, non-transpose +40, bend +42, glide rate +44, glide curve +46, loop +48, start delay +50,
start offset +52, solo +54, group +56. The offsets proven earlier all fall where it says. The `.exb` positions
then follow from matching the 2,249 presets found in both formats.

Transpose is added to the key. A drum layer answers one key and carries one sample, and over the library's
29,834 transposed ones, key plus transpose is the sample's own root in 13,583, and key minus transpose in 151.

Still open: Assign Group, and the sample-loop switch.

---

## 9. Patchcords — `E5Cd`

| Offset | Type | Field |
|---|---|---|
| +0 | be32 | version, always 1 |
| +4 | u8 | source |
| +5 | u8 | destination |
| +6 | f32 | amount, [-100, +100] |

**36 per layer in all 104,329 layers** (3,755,844 cord slots, 1,364,678 of them patched),
and 12 or 16 per preset (108,920 slots, 13,487 patched). The manual says the hardware has
*"24 general purpose PatchCords for each layer"* and its destination list ends with
"Cord 1-24 Amount", so 24 of the 36 are the user cords and 12 are hardwired ones the front
panel never shows. Which 12 is not established, so all 36 are returned in stored order.

### Source and destination numbering — UNRESOLVED

The manual lists roughly 64 sources and 64 destinations **by name with no numbers**, and no
code-to-name mapping can be read out of the bytes alone. What the corpus does give is the
census — 75 source codes and 77 destination codes in use — and one structural observation:
the codes cluster into runs of 3 and 4 within 8-aligned blocks, which is what the manual's
polarity variants (`Velocity (+, ±, <)`, `VolEnv +, ±, <`) would produce.

Layer cord sources, code:count, patched cords only:

```
  0:13133    2:1        4:17       8:30450    9:8701    10:2939   11:31766   12:180811
 13:18      14:647     16:2129    17:107640  18:9010   19:3      20:45907   21:46188
 22:103353  24:8       27:2       32:58167   33:57083  34:58825  35:62801   36:52945
 37:45923   38:3       39:15      40:45896   41:65727  42:872    43:361     44:4
 45:9       48:3       72:39      73:28      74:2      80:17301  81:87346   82:244
 88:13372   89:665     90:18      96:92453   97:566    98:268    99:627    100:412
101:137    104:105675 105:1777   106:54     107:575   109:355   128:333    129:12
144:69     145:256    146:69     147:140    148:170   149:149   150:101    151:121
160:2582   161:23     162:114    163:25     164:103   165:8     166:165    167:4741
208:94     209:6      211:83
```

Layer cord destinations:

```
  0:6114     8:102743  47:15408   48:181908  49:1431   50:1977   52:8953   53:206
 54:2093    56:363685  57:50309   58:1128    59:83     64:114631 65:31114  66:2176
 69:672     70:516     72:131     73:51677   74:20006  75:47838  76:3656   80:91
 81:22857   82:19304   83:1096    86:81      88:29     89:121    90:48     91:60
 94:71      96:1569    97:94     104:46165  105:27    106:540   108:246   113:2
144:176    161:27     162:149    163:24     164:113   165:2     166:226   167:4678
168:531    169:12091  170:58785  171:8863   172:6     173:831   174:31043 175:12210
176:878    177:3123   178:1819   179:32799  180:79    181:15033 182:29234 183:637
184:29255  185:300    186:1457   187:12711  188:335   189:1684  190:448   191:1817
192:50     193:185    194:75     195:4     196:101
```

Preset-level cords use a much smaller space: sources {0, 16–18, 22, 24, 33, 37, 42–47, 128,
130, 160} and destinations {0, 69, 70, 128–143, 156–159}. The two commonest preset cords
by far are `42 -> 69` at +100 (5,245 presets) and `43 -> 70` at +100 (5,244) — one fixed
pair of routings written into almost every preset of the newer 16-cord generation.

**This is the gap that matters most.** A cord whose source and destination are unnamed is a
modulation the engine cannot apply. Everything else in this document is enough to make a
preset sound like itself *structurally*; the cords are what make it sound like itself
*specifically*. Closing this needs a unit: set one cord at a time on a layer, dump, and the
codes fall out in an afternoon.

**Partly closed since this was written.** `docs/13-modulation-matrix.md` establishes five of the
mappings — destination `168+k` is "Cord (k+1) Amount" (99.94% of 255,969 cords), source `32+n` is
real-time controller knob *n* (5,245 of 5,249 presets), source 12 is Velocity, destination 64 is
Amp Volume and destination 56 is Filter Frequency — which comes to 28.6% of the corpus's patched
cords. It also settles what the 36 slots are: 24 cords and twelve EMPTY spares, since slots 30..35
are `{0,0,0}` in 104,329 of 104,329 layers and 24..29 are patched in 3,812 of 1,251,948. They are
not twelve hardwired routings. The envelope and LFO sources are still open, and §4 of that document
is the priority-ordered procedure for a unit.

---

## 10. Layer header and windows

`Vhdr` (16 bytes):

| Offset | Type | Field | Status |
|---|---|---|---|
| +4 | u8 | zone count — matches `Bank`'s own walk in all 104,329 layers | PROVEN |
| +5 | u8 | UNKNOWN, 0..10 | |
| +6 | u8 | UNKNOWN, 0 or 1 | |
| +7 | f32 | pitch bend range, semitones, [-1, 24] | PROVEN |
| +11 | f32 | pitch bend range again | PROVEN |

−1 is the hardware's "Master", meaning defer to the global setting; 2.0 is the default and
by far the most common. The two floats are equal in all but 164 layers, and the `.syx` has
only one such field at layer+42 which both match — so the hardware has one control and the
converted bank writes it twice. A caller should use `pitchBendUpSemis` and ignore the
other unless it is building a Proteus X editor.

`LIST[TWL ]` holds exactly three `ETW ` chunks per layer, in this order — PROVEN, 312,987
of 312,987:

| Slot | Window | `.syx` layer offsets (low, lowFade, high, highFade) |
|---|---|---|
| 0 | key range | +6, +8, +10, +12 |
| 1 | velocity crossfade range | +14, +16, +18, +20 |
| 2 | real-time crossfade range | +22, +24, +26, +28 |

Each is `{low, lowFade, highFade, high}` at +4..+7, identical in layout to the zone's two
`ETW ` chunks that `Bank` already reads. Note the `.syx` orders them low, lowFade, **high,
highFade** — the stored order differs between the formats, which is a good reason to keep
reading them by name rather than by position.

`LIST[CCWL]` holds five `ECCw` chunks and is **non-default in 143 of 521,645 records**.
Effectively unused, like the function generators.

---

## 11. Controller labels and initial amounts — PROVEN

`E5CL` is 16 fields of 32 bytes, each a UTF-16LE name, and `E5IC` is 16 bytes of initial
amounts. They line up index for index, which is how the pairing was established.

A typical preset gives twelve of the sixteen slots a real label and fills the other four
with a single placeholder character. The labels are the hardware's own words for what each
front-panel knob does *in that preset* — cutoff, resonance, attack and so on — so they are
per preset, not global, and they are exactly what a preset browser and the plugin's macro
knobs should display.

`docs/01-parameters.md` wants the front-panel macros to exist as parameters; these are
their labels. No label text is reproduced in this repository: read them out of the bank at
load (CLAUDE.md rule 1).

---

## 12. The `.syx` layer block, as far as it is mapped

Offsets are relative to the layer base (241, 558, 875, 1192). Read as a 14-bit LE pair at
`base + k`. Everything here is a by-product of cross-checking the `.exb`, and the
unlabelled offsets are left unlabelled on purpose.

| Offset | Field | Confidence |
|---|---|---|
| +0 | amp volume, dB, signed | PROVEN by range [-96, +10] |
| +2 | amp pan, signed [-64, +63] | PROVEN, 5,202 of 5,454 |
| +4 | `E5Am+9`, 0..3 | PROVEN position, unnamed |
| +6, +8, +10, +12 | key range: low, lowFade, high, highFade | PROVEN |
| +14, +16, +18, +20 | velocity range | PROVEN |
| +22, +24, +26, +28 | real-time range | PROVEN |
| +30 | coarse tune | PROVEN, 568 of 641 |
| +32 | fine tune, 1/64 semitone | PROVEN, 458 of 607 |
| +34 | `E5Oc+31` percent | PROVEN position, unnamed |
| +38 | transpose | PROVEN, 565 of 628 |
| +42 | pitch bend range | PROVEN, 2,845 of 3,124 |
| +46 | `E5Oc+37`, 0..8 | PROVEN position, unnamed |
| +54 | `E5Oc+25`, 0..8 | PROVEN position, unnamed |
| +60, +62, +64 | filter type, frequency, Q | PROVEN |
| +66 … +75 | LFO 1: rate(+0), shape(+2), ?, ?, sync(+8) | PROVEN |
| +76 … +85 | LFO 2, same layout | PROVEN |
| +88 … +111 | volume envelope, 6 × (rate, level) at stride 4 | PROVEN |
| +114 … +137 | filter envelope | PROVEN |
| +140 … +163 | auxiliary envelope | PROVEN |

The envelope pairs are stored in the order **A1, D1, R1, A2, D2, R2** — the `.exb`'s
A1, A2, D1, D2, R1, R2 transposed. The `.syx` groups the first stage of each phase, then
the second.

---

## 13. Still unknown, in the order it matters

1. **Patchcord source and destination numbering.** 75 and 77 codes in use. Five are now
   established and route — see `docs/13-modulation-matrix.md` — and 70 sources and 73
   destinations are not, including all three envelopes and both LFOs. This is still the one that
   stops a preset from sounding specifically right.
2. **The envelope rate-to-time curve and segment shape.** Not in the data at all. Needs a
   reference render; see `docs/02-dsp-spec.md`.
3. **Filter type code to filter name.** 54 codes, 50 names, strong structural hints
   (§6), no mapping.
4. **The oscillator's remaining named parameters**: Sound Start Offset, Delay,
   Non-transpose, Solo Mode, Assign Group, Glide Curve. Two 0..8 fields and two percentages
   are confirmed real and unnamed.
5. **LFO shape index order.** 16 of the manual's 17 shapes are used; the index-to-name
   assignment is the manual's drawing order and is unverified.
6. **`E5LF+4`** — rate-like, [0, 21.7], not Variation.
7. **`E5MP`, `E5Vs`, `E5E1`, `ERmp`, `EXPs`, `ECCw`, `EXEd`.** All either near-constant
   across the corpus or absent from the manual. `E5MP` is the only one used widely enough
   to matter (45,522 layers, two floats, usually 4.0 and 7.0).
8. **`Zhdr` +11..+15 and `V11` in the `.ebl` header.** Carried over from the brief and
   **not addressed** — they are in `Bank`'s and `SamplePool`'s records, not in the
   parameter chunks this document covers, and touching those readers was out of scope.

Nothing in this list stops a preset from playing. Items 1 and 2 stop it from playing
*exactly* right.
