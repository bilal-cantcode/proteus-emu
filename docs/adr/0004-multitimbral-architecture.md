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

### 1. Audio routing: stereo main **plus** 16 individual stereo part outs

Not either/or. The main mix for quick work and standalone use; the individual outs when each part
wants its own channel strip and processing in a host.

Rendering to separate buses costs essentially nothing over rendering to one — the summing is
skipped rather than added. The real cost is host-side.

**The bus layout must be negotiable.** Declaring 34 output channels unconditionally will make some
LV2 hosts awkward, and generic Raspberry Pi support is a shipping target. The plugin offers the
full layout and falls back cleanly to stereo-only where a host asks for that, so it never forces a
17-bus setup on someone who only wants to play.

### 2. Voices: one shared pool across all parts

As the hardware did. A fixed per-part reservation wastes voices that a quiet part is not using,
and the musical behaviour people remember from these machines comes from the shared pool.

**Consequence that needs handling, not ignoring:** a busy part can starve another. With decision 3
below, sixteen arpeggiators can be running simultaneously, so this is an ordinary Tuesday rather
than a pathological case. Voice stealing must stay well-behaved under that load — stealing already
fades rather than cuts, and that property must survive the change.

### 3. Each part gets its own arpeggiator, running independently

This is the decision that makes the instrument. Sixteen patterns playing at once is the XL-7
groovebox rather than a multitimbral rack, and the arps are the reason this project exists.

It is also the largest piece of work in the list, and it changes the arp player that has just
landed: that was built for one pattern driving one engine. Sixteen independent players need their
own pattern, clock phase, held-key set and MIDI output channel each, all referenced to one host
clock.

## Still open

- **MIDI input.** Part 1 fixed to channel 1, or freely assignable? Does a part listen to one
  channel or several?
- **Per-part controls** beyond volume and pan: mute, solo, FX send, transpose, key range for
  splits, velocity range for layering parts.
- **Voice priority under a shared pool**, which falls out of decisions 2 and 3 together. With
  sixteen arps competing, should a part be able to reserve a floor, or hold priority, so a busy
  part cannot silence a lead mid-set? The hardware's answer should be checked in the manual before
  anyone invents one.

## Consequences

The parameter contract becomes part-aware, which is a breaking change: `part<N>_` prefixes, a
state version bump, and migration for anything saved under the old IDs. The GUI gains a part
selector and the per-part mixer the original spec described. `VoiceEngine` stops being
mono-timbral and its voice pool becomes part-aware while staying one pool.

None of this starts until the two open questions above are answered, so that it is built from the
owner's decisions rather than from a guess.
