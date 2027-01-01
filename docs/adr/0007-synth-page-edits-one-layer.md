# ADR 0007 — The Synth page edits one layer, the performance strip edits them all

Status: accepted (2027-01-01).

## Context

Layer 1's filter and envelope knobs were bound in two places, the Synth page and the performance strip,
and moved every layer of the preset. Every other control on the Synth page showed the preset's value and
did nothing, and the L2, L3 and L4 tabs did nothing at all.

## Decision

**Every control on tabs L1 to L4 edits that one layer of part 1's preset.** An edit is the difference
between the knob and where the preset put it, so with nothing touched the preset plays exactly as stored.
One function, `ProteusEmuProcessor::panelFor`, turns a preset layer into knob positions. Both the knobs and
the baselines are written from it, so loading a preset cannot be mistaken for an edit.

**The performance strip's Amp Env and Filter Env pages move the whole preset.** They have eleven new
parameters of their own, `rt_ampenv_*` and `rt_filtenv_*`: offsets, in panel steps, with 0 as stored. Two
kinds of edit on one parameter could not both be right.

**Layers five and up have no tab.** Only kits have them. They answer the performance strip, the macros and
the part's own controls.

**An edit ends with its preset.** Selecting a preset rewrites every knob and returns the strip to 0. Notes
still sounding from the last preset keep the edits they had.

Some controls have no stored value to show, or none with an exact inverse. They start at a neutral position
on every preset: Level is a trim under the layer's own volume (127 is as stored, 40 log10 below it), and the
two envelope Amounts are extra depth. Aux Amount scales what the preset's cords receive from that envelope,
because the aux envelope has no destination of its own.

`sample_index` is read by nothing: a layer is a map of samples, not one. It keeps its id and has no knob.

## Consequences

- State version 4. A session older than that had only layer 1's filter and envelope edits, which moved every
  layer. They are re-applied to all four tabs, and its other layer values, which were never heard, are
  replaced by the preset's.
- The session now also records which ROM was loaded. Without it a saved preset number and its knob positions
  were applied to the first ROM in the folder.
- `kLfoShapes` gains ten entries at the end, so that every shape a preset stores can be shown. Indices do
  not move, but the range of those eight parameters grows from 0..7 to 0..17, and hosts record automation as
  a fraction of the range. **Automation of an LFO shape recorded before version 4 will pick different
  shapes.** Saved sessions are unaffected, because the plugin stores the values themselves. Accepted:
  nothing was released with the old range, and the alternative was shapes the page could not show.
- The new parameters are laid out after all existing ones, so no existing parameter changes place.
