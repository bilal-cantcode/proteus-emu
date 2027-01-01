# SysEx format — observed facts

Source: `banks/syx/` (haxorhax E-MU archive), 23 banks, 11,904 presets, 4,200 arps.

## Confirmed by inspection

- Every preset file is **exactly 1615 bytes**; every arp file is **exactly 285 bytes**. Fixed-size records.
- A *preset* file contains **more than one SysEx message** concatenated. First message is short
  (~0x23 bytes) and looks like a header/setup packet; the second carries the name and body.
  The parser must iterate F0…F7 frames, not assume one message per file.
- Header: `F0 18 0F 00 55 <cmd>` — `18` = manufacturer E-MU, `0F` = product family,
  `00` = device id, `55` = "preset dump"-class command group, then a sub-command
  (`10` seen on presets, `18` on arps).
- Names are ASCII, space-padded to 12 characters.
- Numeric fields are stored as **two 7-bit bytes, little-endian** (LSB first), as SysEx requires.
  A raw `xxd` read looks like 16-bit LE values whose high byte never exceeds 0x7F. Do not read
  these as plain uint16.
- Filenames carry bank id and slot: `14-0000-LILY_ARP.syx` = bank 14, slot 0000, name LILY.
  Bank ids differ per ROM (XL-7 = 14, XLEAD = 07, TECNO_v2 = 65), so the same pattern appears
  under several ids. **De-duplicate across banks.**

## Arp record layout (partially decoded, needs completion)

- `0x00–0x0D` header + command
- `0x0E–0x19` name (12 ASCII)
- `0x1A–0x5F` a run of small values (0–13 observed) — candidate note/interval table
- `0x60–0x11A` repeating **6-byte step records**, pattern `4C 7F 00 00 01 00`
  → likely {note/key 14-bit, velocity 14-bit, duration/gate 14-bit} per step
- `0x11B–0x11C` trailer, `F7`

TODO(engineer-core): confirm field meanings against the Proteus 2000 operation manual
(`reference/manuals/p2000_opman_revd.pdf`, SysEx appendix) before writing the struct.

## CORRECTED — arp record, proven against all 4,200 files

Earlier versions of this document were wrong in two ways, both now fixed: step records are
**8 bytes starting at 0x1A**, not 6 bytes at 0x60. What looked like "a run of small values at
0x1A-0x5F" was already step data, and the `4C 7F 00 00 01 00` pattern spotted at 0x60 is the first
six bytes of an End step sitting in the trailing padding.

| Offset | Len | Field |
|---|---|---|
| 0x00–0x05 | 6 | `F0 18 0F <dev> 55 18` — E-MU, product family, device, arp pattern dump |
| 0x06 | 2 | pattern slot, 0–399; equals the filename's slot in all 4,200 |
| 0x08 | 2 | constant 32 — step array size |
| 0x0A | 2 | constant 4 — fields per step |
| 0x0C | 2 | declared step count — **do not trust**, see below |
| 0x0E | 12 | name, ASCII, space-padded |
| 0x1A | 256 | 32 × 8-byte step records: KEY (signed 14-bit), VEL, DUR, RPT−1 |
| 0x11A | 2 | bank id; equals the filename prefix in all 4,200 |
| 0x11C | 1 | `F7` |

No checksum: 0x06–0x11B is exactly 278 bytes, a whole number of 7-bit pairs with nothing left over.

**Declared count.** Agrees with reality in 2,352 of 4,200. The disagreement is wider than first
recorded — **twelve** banks, not two (7, 8, 9, 13–19, 65, 67). The pattern is `declared == L+1`
(1,533 files), `31 where the real length is 32` (215), and `0` for all 100 of bank 65.
The rule stands regardless: **length = index of the first End step, else 32.** Ignore 0x0C.

**Duration table order is proven from data, not inferred from the manual.** The factory pattern
`COIN` walks indices 13 down to 1 in consecutive steps, which fixes 1–13 independently of any
printed table. One open question remains at index 14: the monotonic order says `1/1t`, the XL-7
manual's page-240 table prints `1/1d`. The data cannot arbitrate — index 14 appears in exactly one
pattern family and 15–18 never appear at all. Flagged in the code as the single place to change if
hardware ever says otherwise.

**Specials below −48** are Tie (−49), Rest (−50), Skip (−51), End (−52). That four exist is proven;
which is which is inference from the manual's dial order plus behaviour. Supporting evidence found
since: across all 134,400 step records, −52 is the only sub-−48 value that never appears before the
terminator.

**43 empty patterns**, all named `--empty--` (not `emptyL`, as previously recorded).

**Deduplication key is the 256 step bytes only.** Hashing the whole file minus the bank id gives
649; hashing step content gives **604 unique, 603 of them non-empty**. Slot (0x06) and declared
count (0x0C) also vary between ROM copies of an identical pattern, so they must be excluded too.

**`5ths` is 16 steps, not 12** — the fourth group repeats the second:
`+0 +7 +14 +21 / −2 +5 +12 +19 / −4 +3 +10 +17 / −2 +5 +12 +19`, End at step 17.

## CORRECTED — preset records

**Names are 16 characters, not 12.** At 12 you get `cmb:Advanced` where the real name is
`cmb:AdvancedOrch`. Proven by reconstructing all 11,904 filenames from the name field with zero
mismatches.

**`name[3]` is `':'` in all 11,904 files, so `name[0..2]` is the category** — 85 distinct tags
(`kit`, `prc`, `syn`, `bas`, `pad`, `arp`, `str`, `gtr`, …). That gives the preset browser its
category axis for free, with no classification needed.

Each file is exactly 1615 bytes and holds **eight** concatenated `F0…F7` frames, not one.

**CORRECTED 2027-01-01: preset bodies are decoded.** E-MU published the layout in the "Proteus Family MIDI
SysEx Specification"; `DumpPreset.h` holds it and docs/WORKING-LOG O.14 says what it took. The paragraph
below is kept as the record of why this was believed impossible. What it missed: every 244-byte packet
ends in a checksum, and with those bytes left in, nothing lines up.

**Preset bodies remain undecoded, deliberately.** There is no SysEx appendix in either manual —
both say the spec is "beyond the scope of this manual" and point at a long-dead URL. So no layer
count, waveform index, filter index, cutoff, Q or morph has been labelled, because any label would
be invention. What is established structurally: the concatenated payload is 1,509 bytes; the odd
trailing byte is **not** a checksum (sum&0x7F, two's-complement, XOR and whole-file sum all fail);
300 payload offsets are zero in every file; and from roughly offset 60 there is a repeating 6-byte
group shaped `[≤255][full-14-bit][small]` that resembles the patchcord array. A lead, not a finding.

## Test data convention

`PROTEUS_TEST_BANKS` points at the **`banks/` root**, which contains `exb/` and `syx/`.
Suites resolve their own subdirectory from it. Tests skip, not fail, when it is undefined,
because CI has no banks.

## Arps vs Riffs — settled from the manual

These are two different objects on the hardware, and only one of them matters.

- **Arp pattern** — the arpeggiator's musical pattern. Editable on the unit, dumped over SysEx.
  **We have all 4,200 of these.** This is what the sequencer feature is built on.
- **Riff** — per the Proteus 2000 manual (Audition Riff Selection): "a short pre-recorded musical
  phrase designed to demonstrate the presets", assigned to a preset and played by the front-panel
  Audition button. The manual states plainly: "The Riffs themselves cannot be modified." They are
  demo phrases, not sequencer material, and the listing runs to roughly 3,000 entries.

The riff *note data* lives in the device OS, not in the preset dumps, so it is not in this archive.
The preset record does carry an **audition riff index**, so the Audition button can be reproduced
later by resolving that index — a nice-to-have for preset browsing, not a sequencer feature.

Conclusion: nothing the sequencer needs is missing. Earlier note that "riffs are missing" was
correct but unimportant.
