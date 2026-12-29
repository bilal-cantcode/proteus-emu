# Proteus Emu

Faithful playback emulator for the E-MU Proteus 2000 / XL-7 Command Station family, as a
cross-platform plugin. **macOS first**, then generic Raspberry Pi / Linux ARM64 (any Pi, not
only Zynthian). Loads user-supplied E-MU data at runtime.

**Not a from-scratch synth.** The sounds and patterns are the real data. Read it correctly,
play it like the hardware.

## Read first
- `docs/00-spec.md` — what we are building, and the open questions
- `docs/adr/0001-core-is-juce-free.md` — the module boundary, which is not negotiable
- `docs/definition-of-done.md` — nothing hands off until this is true
- `docs/agents/` — who owns what

## Hard rules
1. **Never commit anything from `banks/` or `reference/`.** No E-MU samples, presets or firmware
   in this repository, in any form, ever. `.gitignore` covers it — do not override it.
2. `src/core` stays JUCE-free.
3. No allocation, locks or file IO on the audio thread.
4. Parameter IDs are frozen. Changing one needs an ADR and a state migration.
5. Every feature branch is its own branch, pushed, merged by PR only. Never merge to main locally.
6. Verify the build before you commit. A broken main blocks three other agents.
7. **Research agents never write to this repository.** A spawned agent that investigates
   something returns its findings as its final message, and a human-reviewed commit puts them in.
   Research agents work only in the scratch directory. This already went wrong once: an agent
   wrote `docs/10-rossum-patent.md` straight into the tree. The content was good and it was kept,
   but it reached the working tree without review, and the only reason it was caught is that
   `git status` was read before committing. Read the staged file list, every time.
8. **This plugin gets used live.** A crash on stage cannot be undone or apologised for.
   `docs/11-live-performance.md` is not advisory — it is the acceptance bar.

## Layout
```
src/core/     engine + parsers, no JUCE, unit-tested headlessly
src/plugin/   JUCE plugin, UI, sequencer
tools/inspect CLI that dumps what the parsers found
tests/        Catch2 unit tests + reference-audio comparison
banks/        user data (gitignored) — syx/ and exb/
reference/    manuals and reference audio renders (gitignored)
docs/         spec, contracts, ADRs, agent briefs
```

## Build
```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```
Core + tests only (fast, no JUCE fetch): add `-DPROTEUS_BUILD_PLUGIN=OFF`.
