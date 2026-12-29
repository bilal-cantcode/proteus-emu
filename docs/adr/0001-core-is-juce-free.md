# ADR 0001 — The core engine does not depend on JUCE

Status: accepted

## Context
Two engineers working in parallel on one new codebase collide in the build system and the base
classes. We also cannot test DSP or parsing properly through a plugin host.

## Decision
`src/core` is a plain C++20 static library: format parsers, voice engine, filters, modulation,
sequencer logic. No `juce::` types in its headers or sources. `src/plugin` is the only place
JUCE appears, and it depends on core, never the reverse.

## Consequences
- Core is unit-testable headlessly and runs in CI without a display or audio device.
- The CLI inspector exercises the same code the plugin uses.
- Engineers can work in parallel: core owner and shell owner touch different trees.
- Cost: some duplication of small utilities that JUCE would have given us. Accepted.
