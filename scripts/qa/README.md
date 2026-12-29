# The QA harness

Everything here exists to answer one question — *can this be trusted on stage?* — and to answer it
with a number rather than an impression. `docs/11-live-performance.md` is the bar; this directory
is how each of its lines gets checked.

## Start here

```bash
# the whole bar, as a report
cmake -B build -DPROTEUS_BUILD_PLUGIN=OFF -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
cmake -B build-plugin -DPROTEUS_BUILD_PLUGIN=ON -DCMAKE_BUILD_TYPE=Release && cmake --build build-plugin -j
scripts/qa/live-bar.sh
```

`live-bar.sh` walks every line of the bar and prints `PASS`, `FAIL` or `PENDING` for each, then a
plain-language verdict at the end. **`PENDING` is never a pass.** It means nobody measured that
line, the reason is printed beside it, and "ready to gig" means zero PENDING, not zero FAIL. This
repository once lost its entire macOS CI coverage to a cancelled job that read as "nothing
happened" instead of "nothing was checked, and that is a failure"; the three-way split is there so
that cannot happen again.

Add `--quick` to skip the two slow feeds. The lines they answer then read PENDING, which is
correct: in a quick run nobody measured them.

## What feeds it

| | What it checks | Needs |
|---|---|---|
| `ctest` | the core: parsers, hostile fixtures, real-time safety, denormal flushing, the arpeggiator's panic | core build |
| `run-pluginval.sh` | the built VST3/AU/LV2 binaries through a real validator at `--strictness-level 10`, plus `auval` | plugin build, `pluginval` |
| `run-host-checks.sh` | `tools/hostrig` — the plugin driven through the `AudioProcessor` contract a DAW uses | plugin build |
| `run-soak.sh` | hours of load path *and* hours of playing | both builds |
| `run-fuzz.sh` | coverage-guided fuzzing of the `.exb` / `.ebl` / `.syx` readers | clang build |
| `assert-audit.sh` | no bare `assert`, no `throw`, `NDEBUG` in Release, no `jassert` standing in for error handling | core build |

## The two hosts, and why there are two

`docs/11-live-performance.md` §5 names `pluginval` first, and it is not optional: it loads the
**built binary** through the real VST3/AU/LV2 wrapper, which is the code a DAW actually talks to.
Nothing else here touches that wrapper.

`tools/hostrig` links `ProteusEmuProcessor` directly. That is a deliberate trade: it does *not*
exercise the wrapper, and in exchange it can do things a validator has no vocabulary for —
change the sample rate in the middle of a held chord, pull the audio device away between two
blocks and give back a different one, load a state file that claims a schema version seven ahead
of this build, hold 64 voices down and panic, or play for four hours while sampling CPU and RSS.

Neither replaces the other. A release needs both, and CI runs both:
`.github/workflows/host-harness.yml` has one job per platform that builds the plugin and the rig
once, then runs `pluginval`, `auval` and the whole rig against that build. One job rather than two
because a macOS runner minute costs ten times a Linux one and this plugin is not quick to compile.

### Writing scripts here: macOS ships bash 3.2

Not 4, not 5 — `/bin/bash --version` says **3.2.57**, on a current macOS and on GitHub's macOS
runners. So no `mapfile`, no `readarray`, no `declare -A`, no `${var^^}`. And under `set -u`,
`${arr[@]}` on an *empty* array is an unbound-variable error, which is the half people miss.

This is not hypothetical. `run-pluginval.sh` used `mapfile` and therefore could never have worked
on the primary platform; it sat in the repository looking complete for as long as nobody had
pluginval installed, because every run stopped at the "pluginval is not installed" line before
reaching the broken part. The first CI job that ever executed it found it immediately.

`auval -a` is the other trap. It lists and *opens* every Audio Unit on the machine, which on a
musician's Mac is hundreds of plug-ins; measured here it ran past ten minutes without finishing.
Read the type/subtype/manufacturer out of the component's own `Info.plist` with `plutil -extract`
instead — instant, equally drift-proof, and it touches nothing but our own bundle.

Note that running `run-pluginval.sh` on macOS **installs the built `.component` into
`~/Library/Audio/Plug-Ins/Components/`**. It has to: auval cannot see a component anywhere else.
The script prints the full destination path when it does.

## The host rig

```bash
scripts/qa/run-host-checks.sh all                    # every check
scripts/qa/run-host-checks.sh rates                  # just the sample-rate / buffer-size matrix
scripts/qa/run-host-checks.sh soak --soak-seconds 14400   # the 4-hour gate
```

It generates its own synthetic banks and deletes them afterwards, so it needs no corpus and runs
in CI with no banks at all. **Every bank it plays is built from the format description in
`proteus/Chunk.h` and `proteus/SamplePool.h`** — `CLAUDE.md` rule 1 forbids anything derived from
`banks/` reaching this repository, and that includes a preset name in a fixture.

Before any check measures anything, the rig plays a chord and checks the output is not silent. An
earlier version did not, and reported a beautifully clean denormal measurement taken on four
thousand blocks of digital zero, because the synthetic bank's samples had not resolved. A check
that cannot prove it is making sound reports PENDING with the loader's own message.

### State fixtures

`tests/golden/state/state-v*.xml` are plugin states from past schema versions. The round-trip
check loads every one of them into the current build and compares all 597 parameter values.

When the schema version is bumped (`params::kStateVersion` in `proteus/ParameterIds.h`), mint a
fixture for the version being left behind, and commit it:

```bash
proteus_hostrig write-fixture --state-version 1
```

The fixture carries no banks path by construction — a committed state must not name anybody's
E-MU folder, whatever machine it was minted on.

## The Linux plugin does not build

`pluginval` cannot validate a Linux VST3 or LV2 because **there is no Linux VST3 or LV2**.
`src/core/CMakeLists.txt:10` builds `proteus_core` as a STATIC library with no
`POSITION_INDEPENDENT_CODE`, so the shared-module formats fail to link:

```
relocation R_X86_64_PC32 against symbol ... can not be used when making a shared object;
recompile with -fPIC
```

The Standalone links (it is an executable) and so does the host rig, which is why the rig still
runs on all three platforms and only the validator is blocked. That means the **Raspberry Pi and
Zynthian half of this project's stated platform goal does not currently build** — and it was
invisible because until now no CI job ever built the plugin at all.

Reported, not fixed: `src/core` belongs to another agent. The known-defect step in
`.github/workflows/host-harness.yml` is the pin, and it is the usual shape for this repository —
it passes while the defect stands and **fails once the artefacts appear**, which is the signal to
delete it.

## What is still not measured, and why

Two lines need hardware nobody here has, and no amount of test code will change that:

- **A worst-case CPU figure from a Raspberry Pi.** CI measures ARM Linux, which is closer than an
  M-series Mac, but it is not a Pi 4. Run `scripts/qa/run-host-checks.sh cpu` on the Pi and paste
  the figure into `docs/02-dsp-spec.md`, whose budget table still says TODO.
- **An interface physically unplugged.** The rig reproduces the exact call sequence a host makes
  when a device goes away and returns, a hundred times, mid-chord. Whether the *host* survives
  having its device yanked is the host's problem, and checking it needs a real interface on a
  real desk.

Two more are waiting on engine features rather than on test code: 16-part multitimbral worst-case
CPU (the engine is mono-timbral), and the sequencer's scheduled note-offs in the running plugin
(nothing in `src/plugin` drives `ArpPlayer` yet — the core player's panic path is already pinned
by `tests/unit/test_arp_panic.cpp`).

Each of those prints its own reason in the report. None of them is a pass.
