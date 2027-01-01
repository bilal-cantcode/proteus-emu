# ADR 0005 — What a macro reaches, and how two patches sound on one key

Status: **draft (2026-12-31). Nothing here is implemented beyond what section 1 describes as
already shipped.** Sections 2 and 3 are proposals and want the owner's answer before any code.

## Context

Six macro knobs shipped today (`VoiceEngine::kMacroDest`). The brief was "knobs that have
immediate effect, to control the entire patch", and the question that followed it is the right
one: *what does "the entire patch" actually mean — one layer, four layers, or all sixteen parts?*

That question has a different answer today than it will once two patches can sound on one key,
and getting it wrong is not a visible bug. It is a knob that quietly moves something the player
did not mean to move. So it is settled here before the stacking work starts, not after.

---

## 1. What a macro reaches today — measured, not intended

A macro is **not** a patch cord. Cords are per layer and a preset can have all 24 in use, so a
macro routed through one would reach a single layer and sometimes none at all. Instead:

* `VoiceEngine` owns **one** `macroOffsets_[kNumModDests]` array.
* Every `VoiceGroup` is handed a pointer to that same array in `prepare()`.
* `VoiceGroup::updateModulation` adds `macroOffsets_[dest]` to the matrix's own value, once per
  control block, for every lane.

Three consequences, in widening circles:

**Within a layer — correct.** The macro sums with whatever the preset's own cords already route
to that destination. A patch whose LFO 1 already sweeps the morph axis still answers the MORPH
knob; the two add.

**Across the four layers of a patch — correct, and this is what was asked for.** One knob moves
every layer at once because the offset is read per lane, not per cord.

**Across all sixteen parts — NOT YET A PROBLEM, AND ABOUT TO BE ONE.** ADR 0004 decision 2 gives
every part one shared voice pool, and `groups_[voice / kLanes]` is indexed by voice, not by part.
So a macro reaches **every sounding voice of every part**. Today every part holds the same patch,
so nobody can tell. The moment a drum kit sits on part 2 and a lead on part 1, MORPH sweeps both.

### Two limits worth writing down

**A lane with no `LayerProgram` is skipped.** `updateModulation` returns early on
`program_[l] == nullptr`, so a bank whose parameter chunks did not read answers no macro at all.
Every real ROM has programs on every layer, so this is a synthetic-fixture limit, not a player's.

**MORPH is one-sided on about half the library.** The morph axis is clamped to 0..1 and
`LayerProgram::filterFreq01` defaults to 1.0 — the top of the axis. On a layer sitting at 1.0,
turning MORPH up does nothing and only downward travel is audible. That is arithmetic, not a bug,
and it is why the shipped measurement shows the knob working (40.2%) while a player might still
find one half of its travel dead on a given patch. A centre-normalising scheme would fix it and
would also make the knob mean something different on every patch, which is worse.

---

## 2. Proposal: how two patches sound on one key

### The gap

ADR 0004 fixed **MIDI channel N is part N**, one to one, and the per-part table it settled has no
channel control in it. A player with one keyboard sends on one channel, so one key reaches exactly
one part. Drums and a synth together is therefore impossible today, not because the engine cannot
do it, but because nothing can address two parts at once.

Everything else is already built: `PartState` carries `keyLow`/`keyHigh` and `velLow`/`velHigh`,
and `VoiceEngine::noteOn` already gates on both. Splits are *done*; they are just unreachable.

### Three ways out, and the recommendation

**(a) A per-part input channel — recommended.** One new parameter, `part<N>_midi_channel`,
defaulting to N so today's behaviour is exactly preserved. `handleMidi` stops indexing by channel
and instead offers the note to every part listening on it. Stacking is then "set part 2 to channel
1", splitting is "and give it keys 36-47", and the two compose without a mode switch. It is also
the only option that survives a player who DOES have a multi-channel controller.

**(b) A global stack mode.** One parameter, "all parts listen to channel 1". Cheaper, and it
throws away per-channel addressing the moment it is on.

**(c) Do it inside one preset.** The hardware's own answer: four layers, drums and synth in the
same patch. Costs nothing to build because it already works — and it cannot combine two FACTORY
patches, which is the thing actually being asked for.

**Recommendation: (a).** It is one parameter, it defaults to today's behaviour, and splits and
stacks fall out of it rather than being separate features.

### What it costs

A new per-part parameter is a frozen-contract change under CLAUDE.md rule 4: this ADR plus a state
migration (16 new ids, defaulting to the part number, absent in a v2 session). The migration is
the easy kind — a missing value has one correct answer.

---

## 3. Proposal: what a macro should reach once parts differ

Four options, from least to most work:

| | behaviour | cost |
|---|---|---|
| **A** | leave it: macros hit every part | none |
| **B** | macros hit only the part the editor has selected | small — the offset array becomes per part and `noteOn` picks by part |
| **C** | per-part "follow macros" switch | B plus one parameter per part |
| **D** | six macros per part | 96 parameters; no |

**Recommendation: B, when (a) above lands — and not before.** A performer reaching for MORPH
means "this sound", not "everything on stage". B costs one dimension on an array that is already
indexed per block, and `PresetSelection` already carries the part. Doing it before parts can
differ would be a change nobody can hear, tested against a setup that cannot exist yet.

Until then A is not a compromise — it is indistinguishable from B, because every part holds the
same patch.

---

## Open questions for the owner

1. Stacking by **per-part channel** (a), or a simpler global stack mode (b)?
2. Should macros stay global (A) or follow the selected part (B) once stacking lands?
3. When a part is stacked onto another's channel, should its **own** arp run? ADR 0004 decision 3
   gives every part an independent arpeggiator; two stacked parts would then arpeggiate
   independently against one key, which may be a feature or a mess.
