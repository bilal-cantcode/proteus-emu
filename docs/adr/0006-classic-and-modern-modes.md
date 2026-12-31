# ADR 0006 — Classic and Modern modes

Status: **accepted (2026-12-31).** Agreed by the owner. Classic is the default.

## Context

This is a playback emulator: "read the data correctly, play it like the hardware" (CLAUDE.md).
Faithfulness is the product. But the owner also intends to build features the hardware never had,
and two of them arrived on the same day:

- Master **Resolution** re-timing a preset's own arpeggiator riff. The XL-7 ignores Note Value in
  Pattern mode — "Note value has no effect when the mode is set to pattern" (XL-7 manual p231) —
  but the control sits on the master page next to Swing and Gate and a player turning it expects
  the riff to re-time.
- The **macro knobs** reaching every part at once. On the hardware they cannot: "The Quick Edit
  knobs are only active on the Basic Channel" (XL-7 manual). The knobs work by *sending a MIDI
  controller on one channel*, which each preset's own patch cords then interpret, so one knob
  physically cannot touch sixteen parts. The hardware's only all-channel knobs are the
  Multichannel Volume and Pan modes — one knob per channel, CC#7 and CC#10, and nothing for
  filter or envelope.

Shipped unconditionally, each of those is a silent lie about the instrument. Shipped not at all,
the plugin is worse to play than it needs to be. Before this ADR the first one was already in the
tree with no way to turn it off.

## Decision

One global parameter, `global_engine_mode`, a choice of **Classic (0, default)** and
**Modern (1)**.

**Classic reproduces the hardware.** Not approximately, and not only at convenient settings: where
a deviation is gated off, the output must be bit-identical to what the hardware's behaviour
produces. The arp test asserts exactly that — identical onsets, not merely proportional ones.

**Modern is the only place a deviation may live.** A behaviour that differs from the hardware and
is not in the list below is a bug, not a feature.

**Classic is the default**, for a fresh instance and for any session saved before this parameter
existed. A player who never finds the control gets the instrument.

**A defect is not a deviation.** Where our behaviour differs from the hardware because we got it
wrong, it is fixed in both modes and does not appear below. The swing-grid fix shipped alongside
this ADR is one: swing was keyed to the master Resolution instead of to the pattern's own step,
which neither manual describes and which no evidence supports.

## The list

Every deviation Modern enables. Nothing else may differ.

| # | Behaviour | Classic | Modern |
|---|---|---|---|
| 1 | Master Resolution vs. a preset's own arp pattern | inert, as XL-7 p231 | scales the pattern's clock, 1/8 the identity |
| 2 | Which part the macro knobs reach | the selected part, the hardware's Basic Channel | every part at once |

Deviation 2 is only observable now that parts can hold different patches (ADR 0004's
implementation landed the same day). Before that every part held the same preset, so the two
behaviours were indistinguishable — which is why ADR 0005 §3 deferred the question to "when (a)
lands, and not before".

## Consequences

- **Rule 4.** This adds a parameter to a frozen contract, which is what this ADR authorises. It is
  appended at the END of `kGlobalSpecs`: the ids are what rule 4 freezes, but a host stores
  automation against parameter *order*, so appending shifts nothing a player has already recorded.
- **State migration.** `kStateVersion` goes to 3. A session written at version < 3 has Classic
  written into its tree explicitly by `migrateStateToClassicMode`, not merely left at the default:
  `APVTS::replaceState` leaves a parameter absent from the incoming tree at whatever it currently
  holds, so an old session opened while the player had Modern selected would otherwise keep Modern
  and silently re-time its arps.
- **No audio-thread cost.** Neither deviation is a per-sample or per-voice branch. The arp gate
  chooses a scale factor once per block in `makeGrid`. Macro scope decides which of
  `macroOffsets_[part]`'s rows get written; a voice is pointed at its own part's row when the note
  starts, exactly as it is pointed at its part's pan trim, so the render loop never learns the
  mode exists.
- **Live safety (rule 8).** Mode is `Latch::Block`, and a change re-seeks the arp grid the same
  way a Resolution change or a pattern swap does, so nothing the old grid started is stranded.
- **The honest risk.** Two modes are two behaviours to test, and a deviation added later without
  a row in the table above is how this becomes decoration. The table is the contract: a reviewer
  should be able to read it and know everything that differs.

## Alternatives rejected

**Ship the deviations unconditionally.** What was already happening. It makes the emulator's
central claim untestable — there is no setting at which you can ask "is this the hardware?".

**Per-deviation switches.** One toggle per deviation is more precise and much worse to use: the
player would face a growing list of questions they have no basis to answer. The owner's framing —
"an authentic classic mode and a modern one" — is also how a player thinks about it.

**Make Modern the default** because it is nicer to play. Rejected: a first-time player comparing
this against hardware or against a reference render must get the hardware, or the comparison is
meaningless and every bug report starts from the wrong baseline.

## Open

- Whether a stacked part should run its own arpeggiator (carried over from ADR 0005 §3, still
  unanswered, and a candidate for a future row in the table).
- Whether Modern should expose the hardware's Multichannel Volume/Pan knob modes, which are
  per-channel and therefore *not* a deviation — they are a UI the hardware had and we do not.
