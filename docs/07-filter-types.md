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
| A exact | 13 | Conventional topology — textbook, not an approximation. |
| B high | 19 | Target is a documented thing (vowel formants / parametric EQ with a stated dB range and bandwidth). Designable well without hearing the hardware. |
| C needs measurement | 18 | Bespoke. Pole count and class known; actual pole placement and Q behaviour not derivable from prose. |

**64% buildable properly from documentation alone.** The remaining 18 are the characterful ones.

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
| 13 | ContraBand | 6-pole | BPF | A |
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

**What is ours and not E-MU's:** the shapes of the 34 types beyond the 13 conventional ones and the
three first vowels. They have the right class, pole count and axis and are designed to sound like
their description, not measured.
