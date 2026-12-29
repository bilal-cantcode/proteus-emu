# ADR 0004 — 16-part multitimbral architecture

Status: accepted in part (2026-12-29). Three decisions settled by the owner, two still open.

## Context

`docs/00-spec.md` always called for a 16-part multitimbral engine. The engine built so far is
mono-timbral and declares itself so in `VoiceEngine.h`. The parameter contract is not part-aware:
166 parameters, none prefixed `part1_`, `part2_`.

Retrofitting 16 parts into a mono-timbral engine with a flat contract is expensive, and it gets
more expensive once the modulation matrix and FX are built on a one-part assumption. Nothing has
shipped and there are no saved sessions, so breaking the contract costs nothing today. This is the
last cheap moment, which is why it is being settled now rather than later.

## Decisions

**32 MIDI channels: not wanted.** The hardware offers 32 via a second input. The owner has
confirmed 16 is enough, so this is a deliberate scope choice rather than an oversight.

**Chorus doubling a layer's polyphony: accepted as the hardware behaves.**

### 1. Audio routing: copy the hardware — Main, Sub 1, Sub 2

**Revised.** An earlier version of this ADR specified a stereo main plus 16 individual part outs.
The owner reversed that once the manual showed the hardware's own model, and copying the hardware
is now the decision: **three programmable stereo pairs, Main, Sub 1 and Sub 2**, with each preset
or MIDI channel directed to one of them.

This has the considerable advantage that the preset data's existing Main/Sub1/Sub2 assignment maps
straight onto it instead of needing somewhere invented to go. On the hardware the Sub jacks also
double as effect sends and returns, which is worth preserving in spirit.

Rendering to separate buses costs essentially nothing over rendering to one — the summing is
skipped rather than added. The real cost is host-side.

**The bus layout must be negotiable.** Declaring 34 output channels unconditionally will make some
LV2 hosts awkward, and generic Raspberry Pi support is a shipping target. The plugin offers the
full layout and falls back cleanly to stereo-only where a host asks for that, so it never forces a
17-bus setup on someone who only wants to play.

### 2. Voices: one shared pool across all parts

As the hardware did. A fixed per-part reservation wastes voices that a quiet part is not using,
and the musical behaviour people remember from these machines comes from the shared pool.

**Consequence:** a busy part can starve another, and with sixteen arpeggiators running that is an
ordinary Tuesday rather than a pathological case.

**Decision on stealing: design a good modern one rather than copy the hardware.** The manuals
document no voice-priority or reservation scheme, so there is nothing to be faithful to — and as
the owner put it, we do not have the limitations of 1990. Faithfulness governs how it *sounds*,
not how it manages a resource the original was merely constrained by.

Requirements: stealing already fades rather than cuts and that must survive; at 128 voices the
pressure is halved relative to the 64 assumed before; and the aim is that a busy drum part cannot
silence a held lead. Priority or a per-part floor is permitted here, which plain hardware
emulation would not have allowed.

### 3. Each part gets its own arpeggiator, running independently

This is the decision that makes the instrument. Sixteen patterns playing at once is the XL-7
groovebox rather than a multitimbral rack, and the arps are the reason this project exists.

It is also the largest piece of work in the list, and it changes the arp player that has just
landed: that was built for one pattern driving one engine. Sixteen independent players need their
own pattern, clock phase, held-key set and MIDI output channel each, all referenced to one host
clock.

## Still open

- **Per-part controls** beyond volume and pan: mute, solo, FX send, transpose, key range for
  splits, velocity range for layering parts.
- **Voice priority under a shared pool**, which falls out of decisions 2 and 3 together. With
  sixteen arps competing, should a part be able to reserve a floor, or hold priority, so a busy
  part cannot silence a lead mid-set? The hardware's answer should be checked in the manual before
  anyone invents one.

## What the manual says, read late

These were found by reading the manuals *after* the decisions above were taken, which is the
wrong order. Several contradict what the project currently assumes, and they are recorded here
because the hardware's own answer should outrank anyone's inference.

**Polyphony is 128 voices, not 64.** The manual's opening line: "128 voice polyphony… 128
different instrument lines can be played at once". `VoiceEngine::kMaxVoices` is 64 and
`docs/00-spec.md` says 32-64. **Action: raise to 128.** This also largely dissolves the voice-
priority question below — starvation across 16 parts is far less pressing at 128 than at 64.

**There is no voice-priority or reservation scheme, and we should not invent one.** Searching both
manuals returns nothing for voice stealing, voice priority, channel priority or voice allocation.
The twelve "note priority" hits are all solo and mono modes within a layer — last-note and
low-note priority — not allocation across parts. Plain shared allocation with well-behaved
stealing is the faithful answer.

**The hardware offers 32 MIDI channels, not 16.** A second MIDI input jack doubles it. The 16-part
decision above is therefore a subset of what the machine did, which may be the right scope, but it
should be a choice rather than an oversight.

**The hardware's routing is three stereo pairs: Main, Sub 1 and Sub 2.** Each preset, or each MIDI
channel, is directed to one of them, and the Sub jacks double as effect sends and returns. The
decision above — main plus 16 individual outs — is more capable than the hardware, which is fine,
but **the preset data carries a Main/Sub1/Sub2 assignment and that field must map onto something
rather than being silently dropped.**

**Chorus doubles the polyphony used by a layer.** The voice budget is not a simple note count.

**64 modulation sources and 64 destinations.** If our enums are smaller, they are incomplete.

**Two effects processors, FXA and FXB, with FxB feeding FxA.** Not one master bus.

## Two unresolved contradictions, flagged not guessed

**Cord counts.** The manual: "24 cords per layer, (and 12 more cords per preset)". The parsed data:
36 `E5Cd` entries per layer and 16 at preset level. Neither 36 nor 16 matches 24 or 12. An earlier
brief asserted "36 per layer, 12 of them hardwired" — that was inference presented as fact and it
has been retracted. **Settle against the corpus before building on either number.**

**Filter order — RESOLVED, no contradiction.** `docs/07-filter-types.md` is correct and the filter
architecture stands. The Proteus 2000 manual carries the *same* 50-filter table with the same
Order column and the same 12 values, identical to the XL-7's. The apparent conflict was a
misreading on my part: "selectable 2, 4, and 6-pole low-pass filters" describes only the three
simple lowpasses, and "2nd to 6th order" in the product blurb does not match the machine's own
table. The 12-order types are real and the measurement rig is aimed correctly.

## Consequences

The parameter contract becomes part-aware, which is a breaking change: `part<N>_` prefixes, a
state version bump, and migration for anything saved under the old IDs. The GUI gains a part
selector and the per-part mixer the original spec described. `VoiceEngine` stops being
mono-timbral and its voice pool becomes part-aware while staying one pool.

None of this starts until the two open questions above are answered, so that it is built from the
owner's decisions rather than from a guess.
