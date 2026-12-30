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

---

## How much of the library the codes actually cover

Measured over all 104,329 layers, from `kCensus` in `FilterTypeCode.cpp`. This is the number
that should decide how much more work the filter codes deserve, and it had not been written
down before.

| what | layers | share | running |
|---|---|---|---|
| **bypass** (code 127) — no filter at all | 51,648 | 49.5% | 49.5% |
| **low-pass** (codes 0, 1, 2) | 42,940 | 41.2% | **90.7%** |
| **band-pass** (codes 16, 17, 18) | 2,092 | 2.0% | 92.7% |
| **high-pass** (codes 8, 9) | 1,411 | 1.4% | **94.0%** |
| everything else — 45 distinct codes | 6,238 | 6.0% | 100% |
| *of which the 33 twelve-pole filters (131–163)* | *2,872* | *2.8%* | |

**Half the library is bypass and almost all the rest is a plain low-pass filter.** Nine codes
cover 94% of every layer in all seventeen banks, and all nine already have frames: models 1–3,
9–10 and 11–13 are implemented.

So "the remaining 34 filter types" is **6% of the library**, and 2.8% of it is the twelve-pole
tail. That item is no longer gated on a measurement and waiting — it is **dropped**. The work
that matters is the Freq axis plus eight rows of `kKnownNames`, which is a far smaller job than
the roadmap implied, and nothing downstream of it needs the other 34.

### Why "assign the closest matching filter" cannot be done yet

The obvious way to cover that 6% is to give an unresolved code the nearest implemented member of
its own class — a different EQ+ rather than no filter at all. The structure looks like it
supports that, since `(class << 3) | index` predicts which codes are absent and every prediction
holds. **It does not support it, because the class blocks do not line up with this table.**

```
class block   codes      present in the corpus   layers
     0        0 –  7     0, 1, 2                 42,940
     1        8 – 15     8, 9                     1,411
     2       16 – 23     16, 17, 18               2,092
     3       24 – 31     (none)                       0
     4       32 – 39     32, 33, 34               1,335
     5       40 – 47     (none)                       0
     8       64 – 71     64, 65, 66               1,359
     9       72 – 79     72                         361
    10       80 – 87     80, 81                     299
    12       96 –103     96, 97                       6
    13      104 –111     104                          6
```

`FilterClass` puts EQ+ at index 3 with three non-twelve-pole members and EQ− at index 4 with
none. The corpus has **nothing** in block 3 and **three populated codes** in block 4. That is
backwards, so either the hardware's class order differs from this table's or the class index is
shifted by one somewhere after BPF — and until that is settled, blocks 8, 9, 10, 12 and 13
(2,031 layers between them) cannot be named at all.

Substituting "the closest filter" on top of an unresolved class means substituting the wrong
family: a band-pass where a vowel filter belongs. That is the same failure this document already
warns about one section above — *a filter that is one row out is heard as "the emulation is off",
not seen as a bug* — reached from a different direction. The idea is sound and worth keeping for
the 6%; it needs the class order settled first, which is the same Proteus VX session as the Freq
axis.

### And all of it sits behind the Freq axis

Whatever filter a code selects, exact or substituted, it goes nearly silent on a layer whose
stored `frequency01` is low — the median for code 0 is **0.000** and 86.9% of its 23,160 layers
are under 0.25, because that field is the morph position and not a cutoff. Fixing what Freq means
comes first and is not optional for any version of this work.
