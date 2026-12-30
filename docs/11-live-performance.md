# Live performance — the acceptance bar

This plugin is used on stage. That is not a feature request, it is a constraint on everything
below, and it outranks sound quality: a filter that is 3 dB off is a compromise, a crash is the
end of the set. Nothing here is advisory. An engineer who cannot demonstrate these has not
finished, whatever else works.

## 1. It must not crash. Ever.

Every byte we parse comes from a file we did not write, and a malformed bank must degrade, never
die.

- Every parser validates before it trusts: `formSize + 8 == fileSize`, every `offset + 8 + size`
  inside the mapping, every chunk walk landing exactly on the end. A file that fails validation is
  **rejected at load**, with a message, and the previously loaded bank stays live.
- Truncated, corrupt and hostile fixtures are part of the test suite, not an afterthought — one
  of each layout, cut at 50%, plus files with absurd sizes, cyclic offsets and out-of-range ids.
- Fuzz the `.exb`, `.ebl` and `.syx` readers. A fuzzer finds in an hour what a gig finds at the
  worst possible moment.
- A dangling sample id is normal data, not an error — SP-1200, Mo'Phatt and Composer all have some.
  Silence for that zone, never a crash or a load failure.
- No `assert` as error handling in release. No exceptions escaping into the host.

## 2. It must not drop out

- **Zero allocation, zero locks, zero file IO on the audio thread.** Not "nearly zero". Verified
  by a real-time safety check in CI, not by inspection.
- **Worst case is the budget, not average.** 16 parts, all layers, maximum voices, the most
  expensive filter in the set, all modulating. That is the number that matters. Measure it on a
  Raspberry Pi 4 and on the lowest-spec Mac we claim support for.
- Bounded voice count with graceful stealing. Running out of voices thins the sound; it never
  glitches, clicks or blocks.
- Denormals flushed per block. One denormal storm mid-set is indistinguishable from a crash.
- Preset and bank changes happen on another thread and are published atomically. The audio thread
  reads a pointer and keeps going. Old data is reclaimed later, never freed under the audio thread.
- **Preset change while holding a chord must not glitch.** This is the single most common live
  action and it is the easiest to get wrong.

## 3. It must survive the room

- Sample-rate and buffer-size changes mid-session, without restart.
- Audio device disappearing and returning — unplugged interface, switched output.
- MIDI panic: all-notes-off clears every voice and every sequencer-scheduled note-off, immediately.
- A stuck note is a bug of the same severity as a crash.
- State save and restore must never fail. A session that will not reload is a set that does not
  happen. Version the state, test loading old versions, and never let an unknown field abort a load.
- No modal dialogs. Nothing that blocks the UI thread waiting for IO. A spinning beachball during
  a bank load is unacceptable — load asynchronously and stay responsive.

## 4. It must be predictable

- Same input, same output, every time. No uninitialised state, no dependence on load order.
- Bank load time is bounded and stated. The index cache exists so this is measured in milliseconds,
  not the seconds a 620 MB scan would take.
- CPU does not creep over a long set. Soak for **hours**, not minutes: random preset changes, note
  storms, transport starts and stops, with RSS and CPU sampled throughout. Flat lines or it fails.

## 5. How this is tested, per release

| Test | Gate |
|---|---|
| `pluginval --strictness-level 10` | all formats, all platforms |
| `auval` | macOS, AU |
| Real-time safety check (no alloc/lock/IO on audio thread) | automated, in CI |
| Corrupt and truncated fixtures | every parser, every layout |
| Fuzz run | minimum duration per release, no new crashes |
| Worst-case CPU sweep | Pi 4 and minimum-spec Mac, against the stated budget |
| 4-hour soak | flat CPU, flat memory, no stuck notes |
| Device/rate/buffer change matrix | no dropout, no crash |
| State round-trip, including previous versions | never fails |
| Parameter fuzz: every id to random values while notes sound | no crash, no non-finite sample |

### What "Fuzz run" above does and does not cover

`pluginval` is in the table twice over, and it is worth being precise about what its own fuzz test
actually is, because this project spent a day assuming otherwise. From
`source/tests/ParameterFuzzTests.cpp`:

> For each automatable non-bypass parameter, set five random normalised values, and around each
> one call `getValue`, `getCurrentValueAsText`, `getText (value, 1024)` and `getValueForText`.

That is the whole test. **It never calls `processBlock`.** It also runs on a background thread —
`source/PluginTests.h`: "By default tests are run on a background thread", and Fuzz parameters
declares no requirements — so what it exercises is the parameter and text-conversion surface
across threads, not the DSP.

Nothing was therefore driving a fuzzed parameter *set* into the audio path, which is where a
parameter can index, divide or route. `proteus_hostrig fuzz` is that missing half: every one of
the 693 ids to a random value (a third of them to an exact endpoint), a few parts' gates forced
open so notes genuinely sound, note storms across all sixteen channels, into a buffer of 1 to 6
channels at 1 to 512 samples with 1 to 3 output buses enabled, parameters moving again between
blocks. It then repeats pluginval's own shape on a background thread for completeness. The seed is
printed with the verdict either way, and the check fails rather than passes if no round ever
started a voice.

Measured at the time of writing: 800 rounds across ten seeds under
`-fsanitize=address,undefined`, peaking at 128 simultaneous voices, with nothing reported. The
linux-x86_64 VST3 crash under pluginval is **not** explained by this and remains open; what
changed is that `scripts/qa/run-pluginval.sh` now line-buffers the run (a segfault was discarding
the buffered test names, so the test named last in the log was not the test that died) and prints
a stack from a single gdb re-run when it crashes.

## 6. The rule when something is uncertain

If an engineer is unsure whether something is real-time safe, it is not. Move it off the audio
thread. The cost of being wrong is not a bug report — it is a stage.
