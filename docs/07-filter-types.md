# Z-plane filter types — all 50

Functional data from the XL-7 manual (`reference/manuals/`, user-supplied, gitignored) so the
engine names and classes match the hardware. The manual also gives a behaviour note per filter —
what Q does, where it inverts, where it distorts. **Those notes are the design brief.** Read them
in the manual; not copied here.

The manual advertises 50 types and this is all 50 of them. The 11 found late are the `EQ+`/`EQ-`
parametric classes — their class code is four characters, which is why a three-letter pattern missed
them. They matter disproportionately: they need shelving/peaking **zeros**, which forced a per-stage
output mix into the engine's filter model rather than a lowpass-only tap.

Classes: BPF (3), DST (1), EQ+ (9), EQ- (2), FLG (3), HPF (2), LPF (8), PHA (4), REZ (7), SFX (2), VOW (8), WAH (1)
Orders: 2-pole (3), 4-pole (3), 6-pole (11), 12-pole (33)

## Build confidence without measurement

| Tier | Count | Meaning |
|---|---|---|
| A exact | 12 | Conventional topology — textbook, not an approximation. |
| B high | 19 | Target is a documented thing (vowel formants / parametric EQ with a stated dB range and bandwidth). Designable well without hearing the hardware. |
| C needs measurement | 19 | Bespoke. Pole count and class known; actual pole placement and Q behaviour not derivable from prose. |

**62% buildable properly from documentation alone.** The remaining 19 are the characterful ones.

Priority order comes from the data, not taste: 11,904 presets each name a filter index, so once the
preset parser lands we compute which types the library actually uses and rank tier C by that.

| # | Filter | Order | Class | Tier |
|---|---|---|---|---|
| 1 | Smooth | 2-pole | LPF | A |
| 2 | Classic | 4-pole | LPF | A |
| 3 | Steeper | 6-pole | LPF | A |
| 4 | MegaSweepz | 12-pole | LPF | A |
| 5 | EarlyRizer | 12-pole | LPF | A |
| 6 | Millennium | 12-pole | LPF | A |
| 7 | KlubKlassik | 12-pole | LPF | A |
| 8 | BassBox-303 | 12-pole | LPF | A |
| 9 | Shallow | 2-pole | HPF | A |
| 10 | Deeper | 4-pole | HPF | A |
| 11 | Band-pass1 | 2-pole | BPF | A |
| 12 | Band-pass2 | 4-pole | BPF | A |
| 13 | ContraBand | 6-pole | BPF | C |
| 14 | Swept1>1oct | 6-pole | EQ+ | B |
| 15 | Swept2>1oct | 6-pole | EQ+ | B |
| 16 | Swept3>1oct | 6-pole | EQ+ | B |
| 17 | DJAlkaline | 12-pole | EQ+ | B |
| 18 | AceOfBass | 12-pole | EQ+ | B |
| 19 | TB-OrNot-TB | 12-pole | EQ+ | B |
| 20 | BolandBass | 12-pole | EQ+ | B |
| 21 | BassTracer | 12-pole | EQ+ | B |
| 22 | RogueHertz | 12-pole | EQ+ | B |
| 23 | RazorBlades | 12-pole | EQ- | B |
| 24 | RadioCraze | 12-pole | EQ- | B |
| 25 | AahAyEeh | 6-pole | VOW | B |
| 26 | Ooh-To-Aah | 6-pole | VOW | B |
| 27 | MultiQVox | 12-pole | VOW | B |
| 28 | Ooh-To-Eee | 12-pole | VOW | B |
| 29 | TalkingHedz | 12-pole | VOW | B |
| 30 | Eeh-To-Aah | 12-pole | VOW | B |
| 31 | UbuOrator | 12-pole | VOW | B |
| 32 | DeepBouche | 12-pole | VOW | B |
| 33 | PhazeShift1 | 6-pole | PHA | C |
| 34 | PhazeShift2 | 6-pole | PHA | C |
| 35 | FreakShifta | 12-pole | PHA | C |
| 36 | CruzPusher | 12-pole | PHA | C |
| 37 | FlangerLite | 6-pole | FLG | C |
| 38 | AngelzHairz | 12-pole | FLG | C |
| 39 | DreamWeava | 12-pole | FLG | C |
| 40 | MeatyGizmo | 12-pole | REZ | C |
| 41 | DeadRinger | 12-pole | REZ | C |
| 42 | ZoomPeaks | 12-pole | REZ | C |
| 43 | AcidRavage | 12-pole | REZ | C |
| 44 | BassOMatic | 12-pole | REZ | C |
| 45 | LucifersQ | 12-pole | REZ | C |
| 46 | ToothComb | 12-pole | REZ | C |
| 47 | EarBender | 12-pole | WAH | C |
| 48 | FuzziFace | 12-pole | DST | C |
| 49 | BlissBatz | 6-pole | SFX | C |
| 50 | KlangKling | 12-pole | SFX | C |


---

## The stored codes

Published. E-MU's "Proteus Family MIDI SysEx Specification", section "Filter Types", lists all fifty
with their numbers; `src/core/src/FilterTypeCode.cpp` transcribes it. The same section gives the
cutoff curve for each class, which `applyAxis` in `FilterModel.cpp` uses:

| class | range | function |
|---|---|---|
| LPF | 57 Hz to 20 kHz | `fil_freq(f, 20000, 1002)` |
| HPF | 69 Hz to 18 kHz | `fil_freq(f, 18000, 1003)` |
| BPF, swept EQ | 57 or 83 Hz to 10 kHz | `fil_freq(f, 10000, 1006)` |

On the swept EQs the Q parameter is the band's gain, -24 to +23.6 dB. The specification gives no
curve for the 12-pole types, so those use their class's.

**What is ours and not E-MU's:** every shape that is not one of the twelve textbook ones. They have
the right class, pole count and axis, and each was designed to one short line in the manual, as we read
it. That line is rarely more than a few words, so most of the detail is our choice. None is measured
against a unit, because there is no recording of one.

---

## What each one has to do

The manual's line on each filter, in our own words and as something that can be measured. The idea in
each row is the manual's; every NUMBER in it (dB, octaves, how many peaks) is ours unless it says so.
`tests/unit/test_zplane.cpp` measures all of it, tag `[brief]`, at low, middle and high Freq and at both
ends of Q. "Layers" is how many audible layers of the 17 ROMs use it.

| # | Filter | Layers | Claim under test |
|---|---|---|---|
| 4 | MegaSweepz | 208 | Steep low-pass; hard peak with Q; the passband does not sink when Q rises |
| 5 | EarlyRizer | 526 | Analogue-style low-pass, hot peak, and the lows come up with Q |
| 6 | Millennium | 242 | No peaks at Q 0, three separate spikes at full Q |
| 7 | KlubKlassik | 49 | More than 15 dB between the peak at Q 0 and at full Q |
| 8 | BassBox-303 | 195 | Lows lifted at every Q; thin peak at high Q |
| 13 | ContraBand | 1371 | A band-pass whose dip moves against its peak; they cross halfway up Freq |
| 14-16 | Swept EQs | 1335 | -24 to +23.6 dB; one, two or three octaves wide at the bottom, one at the top |
| 17 | DJAlkaline | 115 | One ringing band; Q moves its pitch two octaves and not its height |
| 18 | AceOfBass | 410 | Bass against treble falls steadily from a boost to a cut as Freq rises |
| 19 | TB-OrNot-TB | 13 | Resonant low-pass that gains bass with Q instead of losing it |
| 20 | BolandBass | 74 | Bass boost the same at any Freq and Q; Q lifts the mid range |
| 21 | BassTracer | 8 | Bass boost at low Q; at Q 115 a strong peak at the cutoff instead |
| 22 | RogueHertz | 295 | Bass and mid range both lifted; Q is a hump over half an octave wide |
| 23 | RazorBlades | 11 | Five or more cuts; the bands cut at one end of Q pass at the other |
| 24 | RadioCraze | 14 | 25 dB down at 80 Hz and at 15 kHz |
| 25, 26 | AahAyEeh, Ooh-To-Aah | 298 | Formants on the named vowels at each end of Freq; Q lowers them all |
| 27 | MultiQVox | 38 | Q alone changes the vowel |
| 28-30 | Ooh-To-Eee, TalkingHedz, Eeh-To-Aah | 200 | Named vowels at each end; Q makes them peakier, and adds peaks on 29 |
| 31 | UbuOrator | 66 | Almost no peaks at Q 0; aah to uh with Q up |
| 32 | DeepBouche | 20 | "ou" to "est"; peakier with Q |
| 33, 34 | PhazeShift1, 2 | 800 | Three notches, moved by Freq, deepened by Q; the two differ in where |
| 35 | FreakShifta | 13 | Five notches that close up as Freq rises; a ring at high Q |
| 36 | CruzPusher | 6 | Nearly flat at Q 0; harmonics 1, 2 and 3 stand up at high Q |
| 37 | FlangerLite | 361 | Three notches at 1, 3 and 5; Freq moves them and the gap; Q is depth |
| 38 | AngelzHairz | 25 | Six odd-harmonic notches, gentler; nothing boosted |
| 39 | DreamWeava | 10 | Freq moves it down at low Q and up at high Q |
| 40 | MeatyGizmo | 89 | Three peaks below the middle of Q, the same bands cut above it |
| 41 | DeadRinger | 25 | Rings at least 15 dB at every Q; Q changes the intervals |
| 42 | ZoomPeaks | 7 | No bottom; three tall narrow peaks between 500 Hz and 4 kHz |
| 43 | AcidRavage | 31 | No peak at Q 0, more than 18 dB of it at full Q |
| 44 | BassOMatic | 28 | Lows lifted; clean until the top of Q, over 10% distortion there |
| 45 | LucifersQ | 38 | At least 8 dB hotter through Q 44-86 than at either end |
| 46 | ToothComb | 46 | Six harmonics of one pitch, moving together, strongest at middle Q |
| 47 | EarBender | 46 | Strong middle with a second formant; harsher with Q |
| 48 | FuzziFace | 11 | Over 10% distortion at any Q; Q is an 18 dB mid-range tone control |
| 49 | BlissBatz | 556 | Three notches with a peak in each gap, both stronger with Q |
| 50 | KlangKling | 8 | A flanger with a ring that Q tunes over two octaves |

**Judgement calls, where the manual leaves room.** The notches of the phasers and flangers are 11 dB
deep at Q 0, because most presets that use them store Q 0 and a flat phaser would be no phaser.
AceOfBass boosts at the bottom of Freq and cuts at the top, the order the manual gives the words in. Most
of its layers are drum kits at the top, so the cut is held to about 6 dB in case the order is the other way.
ContraBand's dip running against its band is our reading of an ambiguous line. BlissBatz (556 layers) is
described only as the Emulator 4's "Bat" phaser, so its shape is invented. FreakShifta, CruzPusher and
TB-OrNot-TB have almost no description and are mostly ours.

**How a model is written.** `FilterModel` holds two frames that Freq morphs between. On most of these Q
is not a resonance, so a model may give its frames at up to four positions of Q and the note takes the
blend at its own (`QStop`). A section can also be fixed in place or made to run against Freq (`track`),
and can state its height in dB (`peak`).

**The picture.** `tools/filterplot` draws all fifty responses on one page.
