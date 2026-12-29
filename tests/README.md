# The QA harness

This directory is the gate for `docs/11-live-performance.md`. One command answers the only
question that matters:

```
scripts/qa/live-bar.sh
```

It walks every line of the acceptance bar and prints `PASS`, `FAIL` or `PENDING` for each, then a
plain-language verdict. **`PENDING` is not a pass.** It means nobody has checked that line — the
voice engine does not exist yet, or a tool is missing, or the bank corpus was not configured. The
whole design here is that an unchecked thing cannot look like a checked one, because that is
exactly how this repository lost months of macOS coverage to a build job that was cancelled in one
second with zero steps on every single run.

## Running it

```
cmake -B build -DCMAKE_BUILD_TYPE=Release -DPROTEUS_BUILD_PLUGIN=OFF \
      -DPROTEUS_TEST_BANKS=/path/to/banks
cmake --build build -j
ctest --test-dir build --output-on-failure
scripts/qa/live-bar.sh
```

`-DPROTEUS_TEST_BANKS` is optional. Without it the suite still runs: everything synthetic works
with no corpus at all, and the cases that need real banks skip *with a reason printed*. CI runs
without it, because `banks/` is never committed.

Select a single gate by label:

| label | what it runs |
| --- | --- |
| `gate` | the three headline gates, one named ctest entry each |
| `malformed` | corrupt, truncated and hostile fixtures |
| `census` | per-bank counts against the golden file |
| `rt` | real-time safety |
| `fuzz` | the bounded fuzz smoke runs |
| `soak` | the short leak check |
| `known-defect` | defects found here, reported, and not yet fixed |

## What is here

```
support/        synthetic fixtures, scratch directories, the real-time detector
unit/           Catch2 tests: test_malformed.cpp, test_census.cpp, and the pre-existing suite
rt/             the real-time gate, in its own binary (see below)
fuzz/           one body of fuzz targets, two drivers
probes/         things whose failure mode kills the process, so they run as their own process
golden/         bank-census.json — counts only, never content
```

`scripts/qa/` holds the runners: `live-bar.sh` (the report), `run-fuzz.sh`, `run-soak.sh`,
`run-pluginval.sh`.

## Decisions worth knowing before you change something here

**The real-time detector lives in its own binary and its own shared library.** Its own binary
because `unit/test_zplane.cpp` already defines a global `operator new`, and two definitions in one
link is a duplicate-symbol error. A shared library because on macOS `std::mutex::lock()` is
compiled into `libc++.dylib`, so its `pthread_mutex_lock` call never reaches a definition in the
executable — a `std::lock_guard` on the audio thread would be invisible on the primary platform.
The interposers are published as `__DATA,__interpose` tuples, which dyld applies to every image.
This was measured with a probe, not assumed, and `rt/test_rtcheck_selftest.cpp` holds it in place:
if the `std::mutex` case there ever starts failing on macOS, the lock gate has gone silent.

**Arming is per thread.** `unit/test_zplane.cpp` uses a process-wide allocation counter, which
cannot tell an audio-thread allocation from a loader allocation and so either misses real faults
or invents phantom ones as soon as a second thread exists. Anything new should use
`support/RtCheck.h`.

**Fixtures are generated, never copied.** `CLAUDE.md` rule 1 forbids committing anything from
`banks/` "in any form, including preset or sample names in test fixtures or golden files".
`support/SyntheticBank.{h,cpp}` builds every fixture byte by byte from the format description in
`proteus/Chunk.h` and `proteus/SamplePool.h`. The corrupt-fixture matrix *does* also cut real
banks down — at run time, into a scratch directory that is deleted afterwards, never into the
tree. The golden census holds integers and bank stems, which is the "reference counts rather than
content" the rule explicitly allows.

**There are two fuzz drivers and that is deliberate.** libFuzzer is the better fuzzer by a wide
margin, but AppleClang does not ship `-fsanitize=fuzzer`, and a gate that only runs on some
platforms is a gate that is off on the others. So `proteus_fuzz_standalone` is a deterministic
PRNG driver that builds everywhere and runs in `ctest` on every push, and `proteus_fuzz` is the
coverage-guided run with ASan and UBSan for the per-release budget. Both feed the same
`runDispatch`, so a reproducer from either replays in the other.

**Soak measures RSS only with no bank loaded.** Sampling while a bank is live reads the resident
pages of its `mmap`'d sample pool, which is 5 MB for the smallest bank and 150 MB for the largest
— so the figure tells you which bank was loaded last and nothing else. The first version of the
probe did that and reported +12.6 MB of "growth" that was pure artefact.

**A known defect gets a ctest entry, not a comment.** `probes/nesting_probe.cpp --find-limit`
passes while the unbounded recursion in `forEachList` exists and starts failing the moment it is
capped, which is the prompt to delete the entry. The preset round-trip divergence is pinned the
same way with Catch2's `[!shouldfail]`. A defect recorded only in prose is a defect that gets
fixed twice or never.

## Adding to the harness

Pick the right home:

- an assertion about parsed data → `unit/`
- an assertion about the audio path → `rt/`, inside an `rt::Guard`
- a new malformed input → extend `support/SyntheticBank.h` and add a case to
  `unit/test_malformed.cpp`; add it to the fuzz seed corpus too if it is structurally valid
- anything whose failure kills the process → `probes/`, as its own binary and its own ctest entry

Then add a row to `scripts/qa/live-bar.sh` so it shows up in the report. A check nobody reads is
the same as no check.
