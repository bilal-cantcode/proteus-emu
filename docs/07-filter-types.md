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

## Why the codes are not switched on yet

The stored filter code's structure is very probably solved, and switching it on would still be a
mistake today. Both halves of that matter, so both are written down.

### The structure, and the five predictions that hold

The stored byte decomposes as **`(class << 3) | index`**. What makes this usable, where ADR 0003
§1's top-two-bits split was not, is that it predicts which codes should be **absent** — and every
prediction holds across all 104,329 layers:

| prediction | because | result |
|---|---|---|
| no codes 3–7 | LPF has exactly three non-12-pole members | **confirmed** |
| no code 10 | HPF has two; this table lists **no 6-pole HPF** | **confirmed** |
| no codes 19–23 | BPF has exactly three | **confirmed** |
| no codes 35–39 | EQ+ has exactly three non-12-pole members | **confirmed** |
| **no class at all in 40–47** | EQ− has **zero** non-12-pole members, so the whole group should be missing rather than short | **confirmed** |

The last is the load-bearing one: an entire absent group, exactly where this table says there is
nothing to put in it. Separately, **codes 131–163 are exactly 33 contiguous codes**, and this
table independently counts exactly **33 twelve-pole filters**.

That reads as: `0,1,2` = Smooth, Classic, Steeper; `8,9` = Shallow, Deeper; `16,17,18` =
Band-pass1, Band-pass2, ContraBand. Eight codes covering **46,443 layers — 88% of the 52,681
layers that have a filter at all.**

### And it still must not be switched on

It was switched on, and reverted, because **it made the instrument 26× quieter**. The
"a preset loads, resolves and plays" case went from peak 0.350 to 0.013 on a factory preset.

The mapping is not what broke. This is:

| | stored `frequency01` |
|---|---|
| all 52,681 filtered layers | median **0.000**, mean 0.300, 57.8% below 0.25 |
| code 0's 23,160 layers | median **0.000**, mean 0.096, **86.9% below 0.25** |
| code 1's 18,658 layers | median 0.541, mean 0.589, 18.4% below 0.25 |

`docs/05` says FilterFreq is **the Z-plane morph axis**, on which 0 is an ordinary position — but
`ZPlaneFilter` currently treats 0 as a closed cutoff. Put a real filter on a layer that stores 0
and it goes nearly silent. Most code-0 layers store 0.

**So the code mapping and the Freq axis are one piece of work, not two.** They are closed by the
same Proteus VX session, and closing either alone produces something that looks right and sounds
wrong. That is the failure ADR 0003 set out to avoid, reached from a direction it did not
anticipate: not "we guessed the wrong filter", but "we guessed the right filter and the axis
underneath it was not ready".

### What is still genuinely open in the structure

- The class numbers that occur are **0, 1, 2, 4, 8, 9, 10, 12, 13** — not the sequential 0–11
  that this table's twelve classes would give. There is no class 3.
- The low region holds **20 codes for 17** non-12-pole filters: exactly one group of three too
  many, with class 8 the likely culprit (three codes where VOW has two non-12-pole members).
- Nothing above resolves the 33 twelve-pole codes individually, which is where most of the
  *types* are even though the eight above cover most of the *layers*.
