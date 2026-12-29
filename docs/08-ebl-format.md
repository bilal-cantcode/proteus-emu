# .exb / .ebl — verified format

All figures proven against 17 banks and 11,169 `.ebl`. Where this contradicts an earlier version of
this document, the bytes won.

## .exb and .ebl are the SAME container

`FORM` + be32 formSize + `E5B0` FORM type, then a chunk stream. `formSize + 8 == fileSize` always.
An optional `INFO` chunk (payload `ROM1` + 4 zero bytes) sits before `TOC2` in **Beat Garden and
Techno Synth Construction Yard only**. `E5B0TOC2` is not a magic string — it is the FORM type
followed by a chunk named `TOC2`, which is why the Go reference, which hardcodes the concatenation,
cannot open either monolith at all.

TOC2 payload is N × 78 bytes: tag[4], be32 payloadSize (== body size − 2), be32 absolute offset,
be16 index, char16 name[32] UTF-16LE. Body chunk: tag[4], be32 size, be16 index, payload.
Next chunk at `off + 8 + size`. No alignment padding. Verified with zero mismatches.

## THE TRAP: the data-offset base is `chunkOffset + 10`, not `+8`

Header *fields* are read from `payload() = chunkOffset + 8`. But the byte offsets *stored inside*
those fields are measured from **`chunkOffset + 10`**, past the be16 index word.

Measured: with `+10`, sample data ends exactly on the payload end — or exactly 40 bytes short when
an `EXLZ` trailer is present — for every resolvable sample. With `+8` there are two unexplained
bytes on every single one. Checked independently here: **400 of 400 land exactly with `+10`,
0 of 400 with `+8`.**

This is the easiest thing in the format to get wrong and it is invisible until you check `MARK`.

## THE CRASH: 36 samples name a loop end past the end of their own data

35 in Proteus X Composer, 1 in Techno Synth Construction Yard. They overshoot by between 1 and
26,387 frames (52 KB). Confirmed independently.

A reader that trusts `loopLast` reads past the sample **on every loop cycle** — into the next
sample in a monolith, and past the end of the mapping in a per-file pool, where the next page is
unmapped. That is a **SIGBUS, which cannot be caught, in the middle of a held note**. Precisely the
failure `11-live-performance.md` exists to prevent.

Every loop must be validated against the sample's own frame count at load, and dropped if it does
not fit. None of the 36 carries a `MARK` trailer, so nothing in the file contradicts dropping it,
and all 36 are one-shots (hats, snares, triangle) that do not need a loop.

## Sample header

Field offsets from `payload()`; these twelve are little-endian, the rest of the format is big-endian.

| Offset | Field |
|---|---|
| +0 | be16 index |
| +4 | version, 1 or 2 (version 2 always starts data at 188) |
| +6 | char16 name[32] |
| +74 / +78 | ch1 / ch2 data start (182, 184 or 188 — read it, never assume) |
| +82 / +86 | ch1 / ch2 last sample word, **inclusive** |
| +90 / +94 | ch1 / ch2 loop start |
| +98 / +102 | ch1 / ch2 loop last word, **inclusive** |
| +106 | sample rate, varies per sample, 2001–192000 Hz |
| +114 | format word; byte 2 is the channel code |
| +118 | char16 comment[32] |

```
frames    = (last - start) / 2 + 1
loopStart = (loopS - start) / 2
loopEnd   = (loopL - start) / 2 + 1     // exclusive
loopValid = loopLast > loopStart && loopEnd <= frames   // the second half is not optional
```

Channel codes: 1 mono, 3 split stereo, 2 unexplained. **There is no interleaved-stereo case.**
Split stereo pairs as `ch1 = (+74, +82)`, `ch2 = (+78, +86)` — start/start/last/last, not
offset/size/offset/size. The Go reference pairs these wrongly and silently truncates.

4,630 samples carry a 40-byte `EXLZ` trailer whose sizes are little-endian, holding `INFO` and
`MARK`; `MARK` stores loop start and end frames and is an independent check on the arithmetic
above — 4,630 of 4,630 agree.

## Sample resolution — two layouts, one interface

- **`E5SL`** (15 banks): `SamplePool/<stem>SL<id>.ebl`, id zero-padded to **three** digits.
  That file's single TOC entry has **index 0** — the id lives only in the filename, so matching on
  index in this layout finds nothing.
- **`EXSL`** (Beat Garden, TSCY): one monolithic `.ebl`; use the TOC entry whose index == id.
  Same id space as the `.exb`, verified 767/767 and 574/574.
- `sampleId == 0` is the no-sample sentinel. Skip it, never error.

Treat the monolith as the general case and one-per-file as its degenerate form.

**Beat Garden holds 767 samples**, not 1,534. An earlier figure here counted `E5S1` occurrences by
byte search, which counts each TOC entry *and* its body. There is 1 `E5S1` body per sample.

## Presets

`E5P1` → `LIST[E5VL]` → N × `E5V1` (a container; **children start at +8** — reading from +10 yields
a garbage tag and a phantom 1 MB chunk) → `LIST[E5ZL]` → zones. Zone header: be32 version
(1 → 16 bytes, 2 → 28), +4 be16 sampleId, +10 rootKey. Key and velocity ranges come from the zone's
two sibling `ETW` chunks, **never** the zone header — exactly 2 per zone, 235,545 of 235,545.

## Known data problems in this corpus

- **Mo'Phatt and Orbit-3 have renumbered pool files — nothing is missing.** An earlier version of
  this document said 45 and 156 files were absent and advised re-downloading both banks. That was
  wrong. Those files are present; their *filenames* carry sequential low numbers (`SL001` upward)
  instead of the ids the `.exb` asks for, and their internal `E5S1` header reports index 0, so the
  id cannot be recovered from inside the file. But the **name** is correct, and the TOC holds a
  name for every id it requests. The match is exact and total: 45 of 45 and 156 of 156. The loader
  therefore falls back to a name lookup among unclaimed pool files when `<stem>SL<id>.ebl` is
  absent, building that index lazily so the 15 clean banks pay nothing. An ambiguous name is left
  missing rather than guessed. No re-download is needed and no audio was ever lost.
- Dangling sample ids, expected and benign: SP-1200 {335,336,337,338}, Mo'Phatt {371},
  Composer {1997}.
- **Counts are measured over this corpus.** The test file names which constants are
  corpus-dependent, so a bank that is genuinely replaced or completed fails loudly rather than
  drifting quietly.

## Still unexplained

- Channel code 2 (Composer 136 + Vintage Pro 38 = 174). All are mono-shaped, so reading them as
  mono is byte-correct, but if the code means compression or de-emphasis the audio could be subtly
  wrong. Needs a reference render, not more structure.
- What differs between header versions 1 and 2 beyond the start offset.
- PROcussion needs **no** special case. An earlier instruction here to force "mono, no loop" on it
  would have silently destroyed **50 real, in-bounds loops** — e.g. "Real 808 Kick", loop
  [4166, 4483) of 4503 frames. The general path handles it correctly.
