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
