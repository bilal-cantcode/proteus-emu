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
