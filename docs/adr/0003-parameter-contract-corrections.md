# ADR 0003 — Three corrections to the frozen parameter contract

Status: accepted (2026-12-29)
Supersedes the ranges set in `ParameterIds.h` by PR #2.

## Context

The contract was frozen early and deliberately, so that saved sessions would not break under
later work. Decoding the preset DSP payloads then showed three of its choices cannot represent
what the factory banks actually contain. A contract that cannot hold the data is not protecting
anything, so it is better corrected now, while almost nothing depends on it, than defended.

Every figure below was measured over the whole corpus, independently of the session that
reported the problem.

## 1. Filter type: the stored code is not an index

**Measured:** across 104,329 filter blocks there are **54 distinct codes, running to 163**, with
code **127 by far the most common (51,648, ~50%)** and meaning bypass. `FilterTypeNames.h` states
the parameter value *is* the index into the 50-name table. It is not, so a preset's filter
currently cannot be selected at all. This is the one defect that blocks correct preset loading;
the other two degrade fidelity.

**The structure, as far as it goes.** Splitting the codes on their top two bits gives groups of
**11, 9 and 33**. `docs/07-filter-types.md` independently counts **11 six-pole** and **33
twelve-pole** filters — exact matches on both, and group 2 is a clean contiguous run (131–163).
That is very unlikely to be coincidence.

**But it does not close.** Group 1 holds 9 codes where two-pole (3) plus four-pole (3) accounts
for only 6, and the low-six-bit values in groups 0 and 1 cluster oddly (0,1,2 / 8,9 / 16,17,18 /
32,33,34), which looks like a sub-field rather than a dense index. Three of group 1's codes occur
2, 4 and 6 times in the entire corpus.

**Decision: do not hand-build a 54-entry table from this.** A wrong table silently selects the
wrong filter across 11,904 presets, which is worse than selecting none — it would be heard as
"the emulation is off" rather than seen as a bug. Instead:

- the parameter carries the **raw code**, so presets load losslessly and round-trip;
- the name shown is resolved through a lookup that is allowed to answer "unknown";
- the mapping is closed against ground truth, not structure. The filter-measurement session has
  Proteus VX running headlessly under Wine, and VX loads these same banks and displays the filter
  name per preset. That is the authority; derive the table from it and this ADR gets an amendment.

## 2. Envelope rates: no integer range can hold them

The contract chose `Int 0..127` to match the hardware parameter space. The reasoning was right —
pin the range to the hardware so it cannot drift — but no integer range works.

**Measured** over 282,758 non-zero stage rates:

| grid | share |
|---|---|
| on the 1/127 grid | 41.8% |
| on 1/254 but not 1/127 | 21.3% |
| **on neither** | **36.8%** |

Widening to `0..254`, as first proposed, recovers about a fifth and still cannot represent **over a
third** of factory envelope timings. These banks are Proteus X files, edited at a finer resolution
than the front panel ever exposed, and the record stores a float.

**Decision:** envelope rate parameters become **normalised floats in [0,1]**, which is what the
file stores, with the 0–127 hardware integer shown in the UI as a *display* convention rather than
the storage format. Display can round; storage must not.

## 3. Cord amounts are ±100

**Measured:** across **3,864,764 cords**, the maximum absolute amount is exactly **100.0000** and
**none exceeds it**. The manual's PatchCord screen displays ±100. The annotated `-128..+127` is
not wrong so much as unreachable, and it costs knob resolution for range that never occurs.

**Decision:** cord amount parameters are `±100`.

## Consequences

- This is a **breaking change**. A session saved against the previous contract would otherwise
  load with wrong values, silently. A state migration keyed on the stored version therefore
  converts old values rather than letting them through; see `setStateInformation`.
- The parameter IDs, their count and their order are **unchanged**. Only ranges and types move,
  which keeps host automation lanes attached.
- The freeze still stands. This ADR is the mechanism working as intended, not an exception to it:
  a change with a measurement behind it and a migration attached. The next one needs the same.

---

# Amendment 1 — implementing parts 1 to 3 (2026-12-29)

Added when the three corrections were implemented alongside the modulation matrix. Four things:
one correction to a figure above, one decision this ADR left to the implementation, one place where
the implementation deliberately reads part 1 narrowly, and one contract change part 3 did not
anticipate. `docs/13-modulation-matrix.md` carries the measurements.

## A. §1's group counts are 11, 10 and 33, not 11, 9 and 33

Re-measured: splitting the 54 filter type codes on their top two bits gives groups of **11, 10 and
33**. `docs/12-preset-parameters.md` §6 already says 10 and the figure of 9 above is a slip. It
weakens §1's own argument slightly rather than strengthening it — group 1 holds ten codes where
two-pole plus four-pole accounts for six — and it changes nothing about the decision, which was to
close the mapping against ground truth rather than against structure.

## B. Part 1 is implemented in the preset path, not in the player's filter parameter

§1 says "the parameter carries the raw code". Implemented literally, that means
`part1_l1_filter_type` stops being a 50-name choice and becomes an integer 0..255 — which would
take away the player's ability to select a filter by name, and give nothing back, because no code
resolves to a model yet.

So the raw code is carried where loading and round-tripping actually happen:
`LayerProgram::filterTypeCode`, per layer, straight from `E5Fl+4` and never reinterpreted. The
player-facing `filter_type` parameter stays a choice over the 50 names, which is their own control
and is unaffected by preset loading. `FilterTypeCode.h` is the lookup that is allowed to answer
"unknown", and for 53 of the 54 codes it does.

**Behaviour for an unresolved code.** The first implementation forced bypass, on the reasoning that
playing unfiltered is the conservative failure. That was wrong in practice: it took the filter away
from half the library *and* made the player's own filter page do nothing on a loaded preset. So:
the bypass code bypasses (settled, 51,648 layers), a code whose model is known selects it (none
yet), and an unresolved code leaves the player's selection alone. The preset's Freq and Q apply in
all three cases, and both of those are PROVEN.

## C. Part 2: the display convention is 0..127 and it rounds

§2 said the hardware integer is "shown in the UI as a *display* convention". Implemented as
`params::envRateDisplay` / `envRateFromDisplay`, which round. Storage does not: the parameter is a
float in [0,1], which is what the record holds.

Re-measuring §2's table over the same 282,758 non-zero stage rates gives 46.6% on the 1/127 grid
and 68.0% on the 1/254 grid, against this document's 41.8% and 63.2%. The difference is the
tolerance each measurement used for "on the grid"; the conclusion is identical and is what the
decision rests on. Both are recorded in `docs/13-modulation-matrix.md` §1.8 rather than one being
quietly replaced.

## D. A fourth change: the cord source and destination choice lists

Not anticipated by part 3, and it is a breaking change to a frozen contract, so it is recorded here
under the same rule.

The contract's `kModSources` and `kModDests` were nineteen generic entries each, with invented names
("RT Knob 1".."RT Knob 6", "FX Send"), marked "append-only, incomplete". They are now the manual's
complete lists — 77 sources and 65 destinations — transcribed from the Edit-menu PatchCord pages and
in the same order as `proteus::ModSource` and `proteus::ModDest`, so that a choice index **is** the
enumerator.

**Replaced rather than appended, which the append-only rule otherwise forbids.** Appending would
have left the invented entries selectable forever, at indices that match nothing in the engine, with
the hardware's own sources starting at index 19. The entries were not merely incomplete; six of the
nineteen name controls the hardware does not have, and `FX Send` is not a modulation destination at
all — the send is the layer's Mix Output page. Nothing has shipped and there are no saved sessions,
so this is the same "last cheap moment" argument the three corrections above rest on.

A version 1 cord selection is translated by name, not by index: `migrateModSourceFromV1` and
`migrateModDestFromV1`, with the two entries that are not one-to-one resolved towards the hardware
(both pressure sources become the manual's single `Pressure`; a cord that pointed at `FX Send`
becomes `Off`). `kStateVersion` is 2, as part 2 and part 3 already required.

## E. What still needs ground truth

Unchanged, and now with a work list attached. The filter type mapping (§1) and the patchcord source
and destination numbering are both open, both need a unit or Proteus VX, and
`docs/13-modulation-matrix.md` §4 gives the procedure and the priority order for each. The 54-code
filter census in `FilterTypeCode.cpp` is sorted commonest-first for the same reason.
