# Working log

Written 2026-12-29 so that a conversation compaction loses nothing. If you are picking this
project up cold, read this first, then `CLAUDE.md`, then the ADRs.

Everything below was verified against the repository at the time of writing, not recalled.
Where a thing is unverified it says so, and says how to check it. Where a number was measured,
the number is here.

---

## 1. Where the build is

**`main` is at `d464500`.** Ten pull requests are merged. Four are open and none of them can
merge right now — see §3.1.

The plugin **loads in a DAW and makes a sound**. That is new as of today; for most of the project
`processBlock` cleared the buffer. It is one part, not sixteen.

### On `main` and working

| Area | Modules |
|---|---|
| Format readers | `Chunk`, `Bank`, `SamplePool`, `Sysex`, `PresetParams` |
| Synthesis | `Voice`, `VoiceEngine`, `Envelope`, `ZPlaneFilter`, `FilterModel` |
| Arpeggiator | `ArpPattern` (decoder), `ArpPlayer` (playback + MIDI out) |
| Plugin | Full custom JUCE editor: synth page, arp page, step grid, look-and-feel, telemetry |

Docs `00`–`12`, ADRs `0001`–`0003`, agent briefs, and UI screenshots at Retina and 800×480.

**Measured, not claimed:** all 12,508 samples across 17 banks resolve. The arp decoder was proved
against all 4,200 pattern files — 134,400 step records, zero range violations. Bank load is 11.8 ms
mean, 51.5 ms worst. 230 tests pass on `main`.

### What it does NOT do

- **One part, not sixteen.** `VoiceEngine` is mono-timbral and says so in its own header.
- **Presets select the wrong filter.** The stored filter code is not an index into the 50-name
  table. Deliberately unresolved — see §2.3.
- **Factory modulation mostly does not play.** See §1.1; this is the biggest honest caveat here.
- **No FX.** Two effects processors (FXA, FXB with FXB feeding FXA) exist on the hardware; we have
  none.
- `COMPANY_NAME` in `src/plugin/CMakeLists.txt` is literally `"TODO"`, so `auval` reports
  `Manufacturer String: TODO` and that is the name a player sees in their DAW.

### 1.1 In flight — four open PRs

| PR | Branch | What |
|---|---|---|
| **#15** | `claude/mod-matrix-3ac6ed` | Modulation matrix + ADR 0003 ranges. 270 tests green (276 with plugin) |
| **#13** | `claude/host-harness-180c7c` | Headless host rig, `pluginval` and `auval` in CI for the first time |
| **#14** | `docs/adr-multitimbral` | ADR 0004. Docs only |
| **#12** | `fix/ci-plugin-build` | CI builds the plugin at all. Docs for both in §7.6 |

**The modulation number you need to know: 28.6% of the corpus's patched cords actually route.**
Five routings are identified and the rest are *counted, not silently dropped*
(`Bank::unresolvedCordCount()`). Critically, **the envelopes and LFOs are not among the identified
sources**, so a factory preset's own filter-envelope sweep still does not play. A player patching
the cord page by hand gets everything. `docs/13-modulation-matrix.md` on PR #15 is the real
document — its §3 lists three approaches that *looked* conclusive and were not.

---

## 2. Decisions, and why

The ADRs carry the decisions. What follows is reasoning that never reached one, and which somebody
will otherwise "fix" without knowing.

### 2.1 Routing was decided one way, then reversed

First decision: stereo main plus 16 individual part outs, for per-part channel strips in a DAW.
**Reversed** once the manual was read: the hardware has **three programmable stereo pairs — Main,
Sub 1, Sub 2** — with each preset or MIDI channel directed to one, and the Sub jacks doubling as
effect sends.

The reversal is not deference for its own sake. **The preset data already carries a Main/Sub1/Sub2
assignment.** Copying the hardware gives that field somewhere real to go; 16 arbitrary outs would
have meant inventing a destination for it. Recorded in ADR 0004.

### 2.2 Voice stealing is deliberately NOT faithful

Both manuals were searched: zero hits for voice stealing, voice priority, channel priority, voice
allocation. The twelve "note priority" hits are all solo and mono modes within a layer.

**The hardware documents no scheme, so there is nothing to be faithful to.** The owner's decision
is to design a good modern one — priority or a per-part floor is permitted here. The reasoning,
which matters more than the decision: faithfulness governs how this *sounds*, not how it manages a
resource the original was merely constrained by.

Do not "correct" this toward hardware behaviour later. There is no hardware behaviour to correct
toward.

### 2.3 The filter code mapping is deliberately left open

ADR 0003 measured it: across 104,329 filter blocks there are **54 distinct codes running to 163**,
with `127` meaning bypass and accounting for ~50% of blocks. `FilterTypeNames.h` assumed the
parameter value *is* the index. It is not.

The structural evidence is tantalising and does not close. Splitting codes on their top two bits
gives groups of **11, 9 and 33**; `docs/07` independently counts **11 six-pole and 33 twelve-pole**
filters — two exact matches. But group 1 holds 9 codes where two- and four-pole account for only 6,
the low bits cluster like a sub-field rather than an index, and three codes appear 2, 4 and 6 times
in the entire corpus.

**The decision is to carry the raw code so presets round-trip losslessly, and resolve the display
name through a lookup allowed to answer "unknown".** A wrong 54-entry table would silently select
the wrong filter across 11,904 presets — heard as "the emulation is off" rather than seen as a bug.
Ground truth comes from Proteus VX, which displays the filter name per preset. See §4.

One subtlety from PR #15 worth preserving: **an unresolved code leaves the player's filter
selection alone rather than forcing bypass.** Forcing bypass took the filter off half the library
and made the filter page do nothing on a loaded preset.

### 2.4 Licence: GPLv3 (ADR 0002)

Chosen deliberately. It also makes GPL code reuse available — Surge XT and Vital are
licence-compatible references. Note the open-source steer arrived *after* the voice engine was
built, tested and batching by four; it was correctly overruled for the engine itself, because
swapping working allocation-free batched code for a library that does not batch by four trades a
real live-performance property for tidiness.

### 2.5 128 voices, 16 channels

The manual's opening line is "128 voice polyphony". `kMaxVoices` was **64** and `docs/00-spec.md`
said 32–64 — half the machine. A one-line change to 128 was in progress at the time of writing on
branch `fix/128-voices`, not yet pushed.

The hardware also offers **32 MIDI channels** via a second input. 16 is confirmed as a deliberate
scope choice, not an oversight.

Also: **a layer with chorus enabled uses twice the polyphony**, so the voice budget is not a simple
note count.

---

## 3. Open issues, ranked

### 3.1 CI cannot run — almost certainly out of free Actions minutes

**This blocks all four open PRs.** Nothing can be verified or merged.

Evidence:
- Every job on every branch fails with **`steps=0`** — created, never allocated, no logs.
- A branch containing **one markdown file** fails identically.
- Logs return `BlobNotFound`; annotations return `404`.
- **87 CI runs in one day** on a free private repo with 2,000 minutes/month, and **macOS bills at
  10×**.
- `main` last ran green at **15:16 on `d464500`**; failures began after.

**Unconfirmed**, because `gh api users/.../settings/billing/actions` needs a `user` scope this
token does not have, and widening a token's scope was not done unilaterally.

**How to confirm:** GitHub → Settings → Billing → Actions.

**Options:** make the repo public (free unlimited Actions, consistent with GPLv3, and it also fixes
§3.5); wait for the monthly reset; pay; or burn far less — macOS on pull requests only, ARM64 Linux
on a schedule, and stop the duplicate runs. The last is worth doing regardless: a good share of
those 87 were duplicates, and PR #13 already found that `on: [push, pull_request]` fires a whole
workflow twice for a branch with an open PR.

### 3.2 Factory modulation does not play

28.6% of patched cords route; envelopes and LFOs are unidentified. This is the gap between "a
sampler playing Proteus samples" and "a Proteus". `docs/13` §3 and §4 on PR #15 set out what was
tried and the procedure for closing it at a real unit.

### 3.3 The filter code mapping — blocked on Proteus VX

See §2.3 and §4.

### 3.4 23 of 41 live-performance lines unchecked

The bar went from 29 lines to 41 because several rows were asking two or three questions and got
split. Currently **17 passing, 1 failing, 23 not checked** (was 14/0/15). Each unchecked line
carries its reason. The remaining blockers are a real Pi, a second audio interface, multitimbral
rendering, and a night for the 4-hour soak.

### 3.5 Branch protection is impossible

Free private repo: both branch protection and rulesets return 403. Mitigated by the `gate` job,
which fails a run when any job was skipped or cancelled — so a never-started job can no longer
look like success. Nothing stops a bad merge.

### 3.6 One pinned defect, not fixed

`src/plugin/ParameterLayout.cpp:266` and `:284` dereference a `findSpec()` result guarded only by
`jassert`, which vanishes under `NDEBUG`. Severity genuinely low — both look up string literals in
the frozen contract, so no bank, preset or MIDI input can make them null. But `docs/11` §1 says no
`assert` as error handling in release.

Pinned by `scripts/qa/assert-audit.sh` on PR #13; the CI step tracks the count at exactly 2.
**Delete the allowance in `.github/workflows/host-harness.yml`'s `audit` job when you fix these.**

### 3.7 Resolved — do not re-investigate

- **Cord counts.** The manual says 24 per layer plus 12 per preset; the data shows 36 and 16. An
  earlier brief asserted "36 per layer, 12 of them hardwired" as fact — **that was inference and it
  is wrong.** PR #15 settled it: slots 30–35 are `{0,0,0}` in **104,329 of 104,329 layers**.
  `kNumCords = 24` is right for the UI; the loader applies all 36 anyway.
- **Filter order.** `docs/07` is correct. The Proteus 2000 manual carries the *same* 50-filter
  table with the same order-12 values as the XL-7's. The conflicting "2nd to 6th order" lines
  describe only the three simple lowpasses and a product blurb.
- **Mo'Phatt / Orbit-3 "missing" samples.** Nothing was missing. 45 and 156 pool files were
  renumbered to `SL001…` instead of their real high IDs. Resolved by name matching; the corpus now
  resolves **12,508 of 12,508**.
- **There is no SysEx appendix.** Both manuals say the spec is out of scope and point at a dead
  emu.com URL. What resolved the preset decode is the **Edit-menu parameter pages**, which print
  each control's range and unit. Do not send anyone hunting for an appendix.

---

## 4. Next steps, in order

1. **Unblock CI** (§3.1). Everything else queues behind it.
2. **Merge #12, #13, #14, #15** once CI is trustworthy. Expect #15 and #13 to need a rebase.
3. **Push `fix/128-voices`** — `kMaxVoices` 64 → 128, plus `docs/00-spec.md`. Verify locally,
   because CI cannot.
4. **Proteus VX bank load.** *Five minutes of a human's screen, and it closes two things at once:*
   the filter code→name mapping (§2.3) and the 18 unmeasured filters. VX runs headlessly under Wine
   on this Mac — that is proved, and the measurement rig is verified to **0.08 dB** against a
   synthetic filter with known answers. The one step that cannot be scripted is loading a bank
   through VX's own window, because headless means no window.
5. **Identify the envelope and LFO cord sources** (§3.2).
6. **Multitimbral.** ADR 0004 has the decisions. Blocked only on the per-part control set.
7. **FX bus** — `juce::dsp` for reverb/chorus/delay; the hardware's FXA/FXB with FXB→FXA.
8. **Fix `COMPANY_NAME`.** It currently says `TODO` in players' DAWs.

---

## 5. Known-good revert points

**Read this carefully; a wrong revert instruction is worse than none.**

### The reassuring part: there is currently nothing to revert

`origin/main` **is** `d464500`, and `d464500` **is** the last commit verified green (CI success at
15:16, 230 tests). Nothing has merged since CI became unreliable. Every piece of unverified work
sits on its own branch behind an open PR.

So if something looks broken on `main`, it is almost certainly **not** a bad merge — check §3.1
first.

### If you do need to recover

```
d464500   main, last verified green. 230 tests, CI success 2026-12-29T15:16Z.
```

- `git reset --hard origin/main` in a **scratch worktree** gets you a known-good tree.
- **Never hard-reset the shared checkout** at `/Users/bilalahmad/Documents/repos/proteus-emu`.
  Other sessions work there and it has held uncommitted work repeatedly. An attempt to do this was
  correctly blocked by auto mode earlier today.
- Reverting to `d464500` loses **nothing that is merged**, because it *is* the merge head. It
  discards only the four open PRs' branches, which remain on the remote and can be re-opened.

### Earlier green commits, if `d464500` is somehow suspect

| Commit | What it is | Verified |
|---|---|---|
| `7137990` | Merge of PR #8 (QA harness) | CI success on `main` |
| `665217e` | Merge of PR #9 (arp player) | CI success on `main` |

Each of the three commits above was checked against its actual run conclusion on `main`, not
assumed from the fact that it merged.

`9dac812` (merge of PR #3, the macOS CI fix) is **deliberately not listed as a revert point**: no
`main` run could be found for it, so its state is unverified. It is also before the macOS CI fix
took effect in practice — so treat any apparent "green" at or before that point as meaning "Linux
was green" only, which is precisely the failure in §7.4.

---

## 6. Sessions and lanes

File ownership is what has kept concurrent sessions from colliding. **Do not write outside your
lane; report instead and let it be routed.**

| Session | Owns | State |
|---|---|---|
| top (`local_78b92da8…`) | the engine, historically | idle |
| `mod-matrix` | `src/core`, `src/plugin`, `tests/unit` | PR #15 |
| `host-harness` | `tests/`, `tools/`, `scripts/`, `.github/workflows/` | PR #13 |
| `gui-editor` | GUI + parameter contract | done, PR #2 merged |
| `filter-rig` | `tools/sweep/`, `resources/zplane/` | done, PR #5 merged |
| `preset-params` | `PresetParams.*`, `docs/12` | done, PR #7 merged |
| `qa` | the live-performance harness | done, PR #8 merged |
| `arp-player` | `ArpPlayer.*` | done, PR #9 merged |

**Hand-over notes live outside the repo**, at
`~/Library/Application Support/Claude/side-session-notes/local_d0e74abc-.../`. The `mod-matrix` and
`host-harness` notes are the two richest documents in this project and contain measurements and
traps that are in no committed file. **Read them before touching either area.**

**Research agents must not write to the repository.** One wrote `docs/10-rossum-patent.md` straight
into the tree despite its brief. The content was good and was kept, but it reached the working tree
without review and was caught only because `git status` was read before committing. `CLAUDE.md`
rule 7 now forbids it.

---

## 7. What went wrong, and the lessons

The valuable part of this document. None of these is hypothetical.

### 7.1 The manuals were not read systematically until very late

Both manuals were on disk from the first hour and were consulted only when a specific question
forced it. The cost was real and compounding:

- Briefs went out specifying **32–64 voices** when the hardware does **128**.
- A **routing decision** was taken, and then reversed, because the hardware's own three-output
  model had not been read.
- An agent was briefed that **"36 cords per layer, 12 hardwired"** was fact. It was inference. The
  manual says 24+12 and the data says 36+16; the real answer (slots 30–35 are empty) was found by
  the agent, not by the brief.

**Lesson: read the primary documentation before writing briefs, not when a question forces it.**
The manuals have repeatedly resolved things assumed undocumented — that `Freq` is the morph axis,
that `Q` latches at note-on, the full 50-filter table, the arp special key codes.

### 7.2 Repo state was relayed from memory, three times, stale each time

Claimed `PluginProcessor` was "still the 28-line stub" when it had not been for some time. Claimed
a branch was unpushed when it had been pushed — because `main` was checked instead of the branch.
Each time, a session was redirected on bad information; once, an agent was told to build against a
test double when a real interface existed.

**Lesson: `git fetch` and look, every time, before relaying repo state.** It costs seconds. A
session rewired on stale information costs far more. The session that pushed back on this was
right to.

### 7.3 A PR was merged into the wrong base and nobody noticed

PR #5 was targeted at `scaffold/phase-0` instead of `main`. GitHub reported it **MERGED** while
none of its files were anywhere near `main`. Seven commits sat stranded — including three defect
fixes and an ADR — until a file-level check found them.

**Lesson: a merged PR is not evidence its work is on `main`. Check for the files.**

### 7.4 macOS CI was cancelled with zero steps for eleven consecutive runs

The `macos-14` label went unsatisfied on this account. Every macOS job was created and killed about
a second later with an empty `runner_name` and zero steps. Linux stayed green, so the matrix looked
healthy on every PR. **Nothing checked macOS — the primary platform, and the only one with AU and
`auval` — from the repository's creation until it was found.**

**Lesson: a job that never starts must fail, not pass quietly.** This is now enforced by the `gate`
job. The same signature — `steps=0` — is how §3.1 was diagnosed.

### 7.5 The plugin was never built by CI at all

Every job configured `-DPROTEUS_BUILD_PLUGIN=OFF`. The core had 230 tests; the half a player
actually touches was not compiled on any platform. The job added to close this **found real
breakage on its first run** — an OOM kill on Linux — and PR #13's first CI run then found four more
things, including a `run-pluginval.sh` that could never have worked on macOS (`mapfile` is bash 4;
macOS ships 3.2) and had been sitting there looking complete.

**Lesson: untested does not mean working. It means unknown.**

### 7.6 Known-defect markers fired and looked like a regression

Merging the QA harness with the defect fixes brought two halves of one mechanism together for the
first time. `WILL_FAIL` and `[!shouldfail]` markers are *designed* to fail once their defect is
fixed, so they cannot be forgotten. Four fired at once. **888 of 888 assertions passed throughout.**

They were retired into live regression gates rather than deleted, so a returning defect still fails
the suite — and only after rebuilding the merged state and running them, rather than inferring from
the markers firing.

**Lesson: when a test fails, read what it says before assuming breakage.** Each of those printed
its own retirement instructions.

### 7.7 Two false green results, caught by the sessions that produced them

PR #13's rig once reported a clean denormal measurement taken on **4,000 blocks of digital zero** —
the synthetic bank's samples had not resolved, the engine was silent, and every check "passed" on a
plugin making no sound. It also reported "64 of 64 keys stuck" when the real cause was a block
budget shorter than a note's release.

**Lesson: prove the thing under test is actually doing something before measuring it.** Every check
now plays a chord and proves the output is non-silent first.

### 7.8 Statistical structure in this corpus is treacherous

From PR #15, and the single most expensive trap here: **the Proteus X converter writes a fixed cord
template into every layer**, very often at amount exactly 0.00. Sources 17, 22, 104, 96 and 81
appear in ~99% of layers for that reason and correlate with everything. Filtering to "active" cords
manufactures correlations — source 81 selects layers with a programmed filter envelope 96.4% of the
time counting only non-zero cords, and **25.3% counting all of them, which is the base rate to the
decimal.**

Separately: knob labels that look like thousands of observations are **45 presets of one bank**,
counted once per layer.

**Lesson: count presets, not cords. Check your base rate. This corpus will confirm almost any
hypothesis if you let it.**

---

## Addendum — found after this log was first written

### The Raspberry Pi target has never built. One line.

`proteus_core` is a STATIC library linked into shared objects: the VST3 and the LV2 are both
shared libraries. Linux requires position-independent code in every object they absorb, or the
link fails outright. **So there has never been a Linux VST3 or LV2, and the Pi target — a stated
shipping platform — has never produced anything.**

macOS does not need PIC, and until the `plugin` CI job existed no job built the plugin on any
platform, so nothing ever reported it. Two sessions hit the identical link error independently on
the same day, which is how it finally surfaced.

Fix: `set_target_properties(proteus_core PROPERTIES POSITION_INDEPENDENT_CODE ON)` — **PR #17**.

**It is verified by CI, not locally.** A Linux link cannot be tested from the development Mac,
which is the whole reason this survived the project's entire life. PR #12's
`plugin (linux-x86_64)` job is the thing that proves it, so #17 and #12 belong together and
**#17 must merge first** — otherwise `main` inherits a CI job that fails on every run, and a
permanently red `main` teaches everyone to ignore red. That is exactly how eleven cancelled
macOS runs went unnoticed.

This is the strongest argument in this document for the general point: an untested layer hides
defects indefinitely, and the cost of the blind spot is paid later and by someone else.

### Repository and CI state at the time of writing

- The repo is **public** (GPLv3). This was done to resolve exhausted Actions minutes, and
  simultaneously unblocked branch protection, which had been impossible all day on a free
  private repo. Three problems, one decision.
- **Branch protection is on**, requiring `gate (every job must have actually run)`. That check
  was deliberately chosen over the build jobs: it fails the run when any job was skipped or
  cancelled, so a job that never starts can no longer merge.
- Open PRs, in the order they should merge:
  **#17** (`-fPIC`) → **#12** (plugin CI) → **#14** (ADR 0004) → **#16** (this log) →
  **#13** (host test rig) → **#15** (modulation matrix) → **#18** (CLAUDE.md rules).
- At the time of writing all are BLOCKED purely on CI queue time, not on code. `main` remains
  `d464500`, still the last verified-green commit, and nothing has merged since.

### The CLAUDE.md rules (PR #18)

Five rules were added, each one a specific failure from this day: fetch before stating repo
state; never poll CI; never background what the harness already backgrounds; target pull
requests at `main`; prefer one verified step to six batched ones.

They are in `CLAUDE.md` rather than here because every session reads that file and no session
reads a conversation. §7's lessons are only worth the paper they are on if they are enforced
somewhere a future agent will actually look.


---

# Addendum 2 — the CI unblock, the modulation result, and the part engine

Written later the same day. Everything here was measured or read, not recalled.

## A. One correction to this log

**§4 step 3 and §2.5 say `kMaxVoices` 64 → 128 is "in progress on branch `fix/128-voices`, not yet
pushed". That branch holds nothing.** It sits at `d464500`, which is plain old `main`; the change
was written, built, tested and then deliberately reverted, and the branch was never committed to.
So there was nothing to push and nobody should go looking for it. The change has since been made
properly, with the shared voice pool it belongs to — see §D.

## B. Why nothing could merge, which was not the code

All seven pull requests were BLOCKED, and §3.1's diagnosis — exhausted Actions minutes — was only
half of it and stopped being true when the repo went public. The real cause, measured over 14
macOS jobs on 2026-12-29:

| | count |
|---|---|
| macOS jobs that succeeded | **5**, each taking 15–19 minutes |
| macOS jobs CANCELLED with zero steps | **9**, after waiting 15–29 minutes |

**This account gets one macOS runner at a time, and a macOS job that cannot have it within
roughly 15–25 minutes is cancelled rather than left queued.** Whenever several were wanted at
once, one got the runner and the rest died. `gate` correctly failed those runs, branch protection
requires `gate`, so a pull request whose code was fine could not merge. Same `steps=0` signature
as §7.4's eleven cancelled `macos-14` runs.

Two fixes, both on PR #12:

1. `on: [push, pull_request]` ran the whole workflow **twice per branch on the identical SHA**.
   Branches now run on `pull_request` alone and `main` on push.
2. Halving the demand was **not sufficient**, and this is the part worth remembering: #17's macOS
   job was cancelled again on a re-run with no duplicate of its own in flight, because four macOS
   jobs from other branches held the slot. So every macOS job now takes **one repo-wide
   concurrency group** and they queue for each other instead of racing.

The group keys off `matrix.os`, not `runner.os` — a job-level `concurrency` is evaluated before a
runner exists, so `runner.os` is empty there and every job would land in one group, serialising
Linux too.

**Known wart, not yet fixed:** the non-macOS group is `ci-<matrix.name>-<ref>`, and `matrix.name`
is `linux-x86_64` in *both* the `build` and `plugin` jobs, so those two serialise unnecessarily.
It costs a few minutes per run and breaks nothing. Fix it by putting the job name in the group.

**Process lesson, which cost a cancelled job.** Pushing a branch that does NOT yet carry these
fixes, while another PR's macOS job is queued, fires two un-serialised runs and can kill it. Until
every branch is rebased onto a `main` carrying PR #12, push one branch at a time.

## C. The modulation matrix: 28.6% → 48.4%

**`docs/13-modulation-matrix.md` §1.10 is the section to read.** The cord code numbering is
**8-aligned blocks, one per module, in the manual's printed order**. That is testable rather than
suggestive: counting the destination list's groups puts "Cord 1-24 Amount" at block 21, and
8 × 21 = **168**, which is exactly where §1.1 had already *proven* it sits by a completely
different argument. The same arithmetic independently lands Filter on 56 and Amp on 64. Three
predictions, three hits, nothing fitted.

The three envelopes are now identified as sources, which is the thing that makes a preset move:
source blocks 72, 80 and 88, each using exactly offsets 0, 1 and 2 — the (+, ±, <) triple. The
**80 block routes to filter frequency in 99.44% of its 104,891 cords**, and the **72 block has 69
cords in the entire corpus**, which is the confirmation rather than a weakness because the manual
lists the volume envelope as *permanently connected*. So **source 81 → destination 56, 87,047
cords across 5,833 presets, is the factory filter sweep, and it plays.**

Still unmapped on purpose, with reasoning in §3: sources 20/21/22 (195,448 cords, the two manuals
disagree), sources 96/104 (the two LFOs by position, but six offsets where an LFO needs two and
"+" outnumbering "±" 163:1), the envelopes' own stage destinations (167,066 cords, blocked on
three `ModDest` enumerators), and destination 8 (102,743 cords, block position says Key Sustain
which makes no sense of an active cord in 92,342 layers).

**One of this project's own claims retracted.** §1.6 leant on destination 56 being 23:1
filter-selective. Filter-selectivity does not discriminate: **sixteen** destination codes show
ratios between 50:1 and 1,611:1, and there are not sixteen filter parameters — a layer with a
filter is a layer somebody edited. 56's 23:1 is the *lowest* of the sixteen. Its mapping survives
on other evidence; the ratio must not be cited again as independent.

**What opened it was reading the Proteus 2000 manual's copy of the PatchCord table**, which the
text extraction renders as two clean columns where the XL-7's interleaves them. Both manuals had
been on disk since the first hour. §7.1, again.

## D. The Raspberry Pi builds, and the part engine

**PR #17 merged and `plugin (linux-x86_64)` passed with "Every expected format must exist" green.
The Pi target has produced a plugin for the first time in this project's life.** One line of CMake.
It had to be verified by CI and could not have been verified locally, which is exactly why it
survived the whole project.

**PR #12 merged** and both macOS jobs succeeded in the same run, which had not happened all day.

ADR 0004 is **accepted in full** — the owner settled per-part controls (all three sets: mute/solo/
transpose, key and velocity range, FX sends) and voice priority (design a modern scheme; the
hardware documents none).

The engine core is built and tested. The finding worth carrying: **the shared pool forces a change
to `VoiceGroup`'s output contract.** `VoiceEngine.h` planned "16 parts … will own 16 of these",
which is sixteen pools of 64 and not one shared pool of 128. The part dimension went inside one
engine instead — and then a 4-lane batch can hold voices from four parts bound for three buses, so
`addToBuses()` takes per-lane routing with the original branch-free accumulate kept as the fast
path for when every active lane shares a bus.

`kMaxVoices` is **128** now. The cost is real and unmeasured: worst case doubles and `docs/02`'s
budget table is still TODO for every target, so **the Pi CPU measurement is the thing standing
behind that number** — and it is newly possible, because the Pi finally builds.

## E. State at the time of writing

- `main` is at the merge of **PR #12**. PRs **#17** and **#12** are merged.
- Open, in the order they should merge: **#14** (ADR 0004) → **#16** (this log) → **#13** (host
  test rig) → **#15** (modulation matrix) → **#18** (CLAUDE.md rules), then the two stacked
  branches below.
- Branch protection: `strict` is **false**, so a branch does not need to be up to date to merge —
  but it *does* need rebasing onto a `main` carrying PR #12 or its CI will race (see §B).
- Two branches stacked above #15, not yet pushed: the cord code mappings (§C) and the part engine
  (§D). They sit above #15 because they build on its `CordMap` and `ModMatrix`.
- Still open and unchanged: the filter type code mapping (presets select the **wrong filter**),
  the FX bus, `COMPANY_NAME` still literally `"TODO"`, and the plugin side of multitimbral —
  bus layout, part-aware parameter contract, sixteen arpeggiators, GUI part selector.

---

# 2026-12-30

Written at the end of the day. Everything with a number against it was measured today, in this
repository or by a probe against the real banks; everything unverified says so.

## F. What landed on `main`

Seven pull requests, all merged, `main` at `e9a7e2b` plus the day's later merges.

| PR | What |
|---|---|
| #23 | Parameter fuzz into the audio path, and a readable pluginval crash |
| #24 | Volume-envelope rates read as the floats ADR 0003 made them, not rounded to 0 or 1 |
| #25 | The envelope rate table does not exist in any Proteus 2000 source |
| #26 | E-MU's printed rate table, from the **Proteus/1** manual p.116 |
| #27 | CI tells a starved runner from a label that does not resolve; `preflight.sh` |
| #28 | The 34 unimplemented filter types dropped: they are 6% of the library |
| #29 | All four printed per-stage ladders, not one for every stage |

### The envelope story, because it is the day's one solved problem

`docs/02-dsp-spec.md` said "Rate tables come from the manual." It was wrong, and that line is why
the engine shipped an invented curve. Three official sources were read end to end and none maps a
rate to a time: the Proteus 2000 manual (210 pp), the XL-7 manual (364 pp), and the *Proteus
Family MIDI SysEx Specification v2.2*, which lists every rate parameter as a bare `min = 0;
max = 127` with no unit in tables that give `%`, `ms` and `dB` freely.

**The table is in the Proteus/1 manual, p.116**, "LFO, DELAY and ENVELOPE TIMES" — printed
knob-to-seconds for Delay, Attack, Hold, Decay and Release. Four columns, not one: at knob 99 Hold
reaches 6.5 s where Decay reaches 40 s and Release 60 s. Attack and Release are identical to the
digit, which the page's own note explains.

Measured effect: non-zero releases under 44 ms in Xtreme Lead-1 fell from **93.8% to 0.3%**.
`pad:Strings Box` went from a 3 ms attack and a 26 ms release to 0.29 s and 1.58 s.

Still assumed, and the only assumption: the Proteus/1 axis is 0..99 and the Proteus 2000's is
0..127, so each ladder is extended from its own printed knob-99 value by the 8/3 the Proteus 2000
manual's "approximately 160 seconds" implies against the Proteus/1's printed 60 s.

### CI, and why it kept going red

Every red run was `build (macOS-arm64)` cancelled after exactly 15m03s with `runner_name: ""` and
zero steps — GitHub never assigned a machine, about half the time. Pinning the image would not
have helped; the label resolves. The gate could not tell that from an unsatisfiable label, which
cancels in about a second and is the bug the gate exists to catch. It now tells them apart by how
long the job waited, reports starvation as NOT MEASURED on a branch and still fails on `main`, and
has nine tests of its own.

`scripts/qa/preflight.sh` does the whole check locally in **3m31s** — core, tests, and all three
plugin formats including the AU — against fifteen minutes of waiting to be told GitHub had no Mac.
CLAUDE.md rule 6 now names it.

## G. The open branch: `feat/preset-tree-and-keyboard`

Pushed, **no pull request opened yet**. Everything in §H below lives here.

- **Preset tree picker.** ROM → category → preset. The categories are the ROMs' own: every preset
  record carries a second name field in `Phdr` holding a category word, read since the parser was
  written and used by nothing. 5,642 of 7,331 presets carry one, 70 distinct categories.
- **ROM picker.** `banks/exb/` holds seventeen and the plugin loads one at a time, so "load a bank
  from this folder" took whichever sorted first — AstroTones, eight presets, three of them the
  bank author's copyright line. **Every bug reported from a live session before this was measured
  against that bank.** The tree's top level is now the machines.
- **On-screen keyboard**, playable by mouse, by computer keyboard, and by MIDI. Not
  `juce::MidiKeyboardState`: its `processNextMidiBuffer` takes a lock and rule 3 forbids one on
  the audio thread. A lock-free `AbstractFifo` of three-byte events instead.
- **The arpeggiator is wired in** — `ArpPlayer` had never appeared in `src/plugin` at all.
- **The knobs show the loaded patch**, which they never did. Still display, not control: the
  engine plays from the preset's compiled layer programs, not from these parameters.
- **Host rig checks:** `keyboard`, `presets`, `arp`, `roms`, `presetparams`, and
  `PROTEUS_RIG_BANK` so the rig can run against a real ROM instead of only its synthetic one.

## H. The seven-point plan, where it actually got to

| # | | State |
|---|---|---|
| 1 | Crash diagnostics | **Done**, #23. The VST3 segfault has not reproduced since; the diagnostics are in place for when it does |
| 2 | Dead envelope parameters | **Done**, #24 |
| 2b | The envelope rate ladder | **Done**, #25 / #26 / #29 |
| 3 | Make it auditionable | **Mostly done**, on the open branch: ROM picker, category tree, keyboard, knobs following the patch |
| 4 | A/B against real hardware | **Partly unblocked, and this row was wrong.** Proteus VX runs here under Wine Staging 11.23 and renders headlessly -- see `docs/05` and section M below. No Proteus 2000 or XL-7 hardware. `tests/reference/` is still empty, because VX cannot yet be made to LOAD a bank: that goes through an Access catalogue over ODBC which this Wine prefix has no driver for (section M). |
| 5 | Arpeggiator into the plugin | **Done**, on the open branch |
| 6 | The remaining 34 filter types | **Dropped**, #28 — 6% of the library |
| 7 | Front panel | **Not started.** A macro / quick-edit page is being designed |

Step 4 is the one that matters and it has not moved. Nothing in this instrument has ever been
compared to a real Proteus: **all 16 implemented filters are `HandDesigned`, zero `Fitted`**, the
envelope ladder is a previous generation's printed table, and the Freq axis is unresolved.

## I. Found today, not fixed

These are the day's real output and none of them is closed.

1. **Layer windows are parsed and applied nowhere.** `keyWindow`, `velocityWindow` and
   `realtimeWindow` are all marked PROVEN in `PresetParams.h` and appear in neither
   `VoiceEngine.cpp` nor `Voice.cpp`. We gate on the *zone's* key and velocity and on nothing
   else, so **every layer of every preset sounds on every note.** Reported from a live session as
   a Bass preset playing drums: TSCY preset 293 "Dokter SH101" has two SH-101 bass layers and a
   third of 41 one-key zones — a drum map — and nothing gates it.
   **Gating on them was written and reverted:** the windows decode as `keys 0..0` on the bass
   layers and `keys 141..194` on the drums, and keys stop at 127. `decodeWindow`'s offsets or the
   `ETW` slot assignment is wrong. Shipping it would have muted most of the library.
2. **Preset levels: it is the filter, not the amplifier.** Sample peaks are normalised — 87.2% of
   Xtreme Lead-1's 1,372 samples peak at ≥ 0.90, p5→p95 spread 1.12x — and `volumeDb` predicts
   output at log-log r = 0.971 over 507 presets. The divergence is the filter: ×0.75 against
   ×0.0135 on two presets, 55x. `startModulated` refused to guess the filter TYPE for an
   unresolved code and applied the preset's Freq and Q anyway; 1,133 of 1,146 layers (98.9%) carry
   an unresolved code and 741 of those store `filterFreq01 == 0.000`, dead data behind a bypassed
   filter, handed to a live Z-plane model as a cutoff. Eleven presets, a perfect split.
   **The rule was changed and the measured levels did not move.** The agent measured
   engine-direct; the rig measures through `PluginProcessor`, which pushes Filter Type 1 and a
   Freq parameter into every preset. Closing that gap is step one of fixing levels.
3. **Once the filter stops muting, 276 of 512 presets (53.9%) peak above full scale.**
   `kVoiceHeadroom` is a flat 0.5 against `volumeDb` spanning −96..+10 dB, and 25.1% of layers
   boost above 0 dB. Separately, velocity has been removed from the gain for 99.4% of layers in
   favour of an AmpVolume cord whose corpus mean amount is 0.261 — 1.2x to 1.5x of velocity range
   across the whole bank. `docs/13` justifies the linear law at cord amount 1.00, which **occurs
   in no cord in this bank**.
4. **Preset-level cords are parsed and never compiled.** 1,022 active cords across 511 presets,
   exactly two per preset and identical in every one, so they cannot explain inter-preset
   variation — but they are dropped on the floor.
5. **My own arp check was a false pass.** It took `entries.front()` as its pattern — always
   `"--empty--"`, 32 End bytes, because `-` sorts below every letter — and never set the transport
   rolling, so the arp could not emit a note under any circumstance. The peak it reported as proof
   was the dry note's release tail. It would have passed on a plugin incapable of arpeggiating,
   and it did. Rewritten to require a pattern with steps, silence proven between passes, and both
   transport states.
6. Smaller, from the arp investigation: a 2-slot publish race loses a second pattern selection
   inside one audio block; `setPattern`/`collectRetired` are called from the audio thread against
   their documented contract; two controls in the top bar are both labelled "ARP"; the pattern
   browser's first row is the empty pattern.

## J. Next

In the order they are worth doing.

1. **A sweep check over every preset in every ROM** — 7,331 across 17 — asserting each one sounds,
   is finite, does not clip and leaves nothing held. Every bug above was found by a person playing
   the instrument and reporting it. This is the thing that stops that.
2. **Settle the layer-window decode** against the `.syx`, then gate on it. A whole class of "this
   preset sounds wrong" is explained by every layer always sounding.
3. **Levels**, starting by measuring engine-direct rather than through the plugin.
4. **Hover descriptions in a footer.** Every parameter already carries a written description in
   `ParameterIds.h` and nothing displays it.
5. **The macro / quick-edit page** — one set of core controls over the whole patch, as the XL-1
   and JV-1080 do.
6. Open a pull request for `feat/preset-tree-and-keyboard`. It has grown well past one change.

And standing above all of it: **step 4 of the seven, the reference render.** The filter codes, the
Freq axis, the envelope curve and the level structure are four unknowns that one afternoon with a
real machine would collapse into measurements.

## L. The preset sweep, and what it found

`proteus_hostrig sweep`, with `PROTEUS_RIG_BANK` pointing at a folder holding `exb/`. **7,331
presets across 17 ROMs, seven keys each, in 81 seconds.** Per-preset results land in
`preset-sweep.csv` beside the build.

Seven keys (C2–C6 plus two drum-map keys), not one, because a kit maps one sample per key and a
bass maps only the bottom octave — judging either on middle C alone reports it silent when it is
merely empty there. A preset counts as silent only when every key tried is. The stuck-note pass
deliberately does **not** send a panic first: a panic hides a held note rather than revealing it.

Master volume sits at its default, not `bringUp`'s maximum, so these are the levels a player
hears.

### First run

```
silent                     54    0.7%
clipping                2,423   33.1%
non-finite                  0
still sounding at 3.2 s    67    0.9%
mean peak               1.069          <- the AVERAGE preset is over full scale
loudest                13.557          Vintage Keys "drm:Poly 2/3", +22.6 dB over
```

Clipping by ROM — it is most of the library, not a handful of presets:

```
Orbit 8080     253/256   98.8%      SP-1200        334/346   96.5%
Vintage Keys   250/253   98.8%      Planet Phatt   195/203   96.1%
Proteus 3      124/128   96.9%      Synth Mania    240/254   94.5%
PROcussion     165/181   91.2%      Beat Garden    287/528   54.4%
```

The check PASSES today: only a non-finite sample fails it. Clipping is a known open bug and a
check that goes red on every run is one everyone learns to ignore. When levels are fixed, that
33% becomes the threshold.

### L.1 The five envelope knobs have never done anything to a patch

**Verified, not inferred: all 104,329 layer programs in all 17 ROMs have
`hasVolumeEnvelope == true`.** `Voice.cpp:310` selects the program's own envelope whenever it has
one and the engine's `defaultEnv_` otherwise — so the fallback is never reached for any preset in
any bank. `Vol Attack`, `Vol Hold`, `Vol Decay`, `Vol Sustain` and `Vol Release` drive only that
fallback.

Filter Type, Freq and Q are the opposite: 98.9% of filter codes do not resolve, so the engine's
value stands and those three knobs do reach a loaded preset — globally, across every voice.

### L.2 Level varies 380x by category, and in the wrong direction

Median peak per category, categories with 40+ presets:

```
led (leads)        3.454          Electric Piano     0.064
Orchestra Hit      1.977          Percussion         0.054
Uncategorised      1.517          Combination        0.038
Bass               1.271          Wind               0.037
Kit                1.262          Tuned Percussion   0.023
Synth              1.222          Plucked Strings    0.009
```

The split is not random: the quiet categories are the **acoustic, sampled** ones and the loud ones
are **synth** material. That is the fingerprint of §I.2 — the filter near-muting layers whose code
we could not resolve. On the hardware a player does not reach for the volume knob moving between a
Rhodes and a lead.

**And this is the open question.** The rule in §I.2 was changed so Freq and Q are no longer applied
to an unresolved layer, and the measured levels did not move at all. Until that is understood,
nothing downstream of it can be fixed with confidence. It is the next thing.

### L.3 Fifty-four presets make no sound on any key

Some are not presets: `v1.0`, `E-MU Systems 2005`, and AstroTones' `(C) 2005` /
`Keith R. Crosley` / `krc@gehenna.com` are strings stored in preset slots. The rest are real and
silent: `Doppler FX 1`–`4`, `prc:Finger snap`, `prc:Vintage Metal`, `sfx:Huh of Jon`,
`syn:Ting Shells`, `sfx:GardenChimes`. Several appear in two ROMs under both names, which suggests
one shared cause rather than six.

### L.4 Sixty-seven presets ring on 3.2 seconds after key-up

`key:Faithfull EP`, `key:VirtualWurli`, `arp:Squareorama`, `kit:Overloaded 2`, `sfx:a cold wind`,
`bts:Indonese` and others. `docs/11-live-performance.md` grades a stuck note as severely as a
crash, because on stage neither can be undone. Whether these are genuinely stuck or merely have
releases longer than the window is not yet established — the sweep measures 3.2 s and the rate
ladder reaches 160 s, so a very long release would look identical. Distinguishing the two is part
of fixing it.

## M. The night of 2026-12-30: levels, the arp, and what Proteus VX will not do

Four things reported from playing the instrument, two agent investigations that each
closed a question the log had open for weeks, and one negative result that is worth more
than it looks.

### M.1 Levels — the open question from §L.2 is answered

The log asked why guarding the filter rule changed nothing. Two reasons, both measured:

1. **The sweep was never running the filter the probe ran.** The sweep goes through
   `PluginProcessor`, which forces `engine.setFilterType()` from the parameter default onto
   every layer. The engine-direct probe never called it, so `filterType_` stayed 0 and the
   filter block never executed at all. Same code, both ways, 25 presets: mean peak 0.697
   unfiltered against 0.207 filtered.
2. **The guard was a no-op**, because two lines below it `startModulated` did
   `baseFreq01_[lane] = program->filterFreq01` unconditionally and the render's first
   `updateModulation()` pushed it into the live filter. The stored 0 arrived one control
   block later by a second road. The head and a build with the guard removed entirely are
   identical to four decimal places on every preset.

Measured with `proteus_hostrig sweep`, same tool both sides, 7,331 presets:

```
                   before      after
clipping        2,426 (33.1%)  18 (0.2%)      -> 27 (0.4%) after the gate fix
silent               55          23
mean peak         1.071       0.779
loudest          13.557       1.343
```

The category-median spread closes from 455x to 1.42x. 32 of the 55 silent presets play.
The 23 that remain are data, not engine. The 84 "held" notes are **not stuck** — every one
was rendered 30 s past key-up and is decaying or already at zero; they have programmed
releases between 3.2 s and 160 s and the sweep's window is 3.2 s.

**The remaining clipping is all `arp:` presets** and it got slightly worse with the gate
fix, 18 to 27, because a correct gate makes notes longer and overlapping arpeggio notes
sum. The trim is calibrated for one note at a time. That is the next levels decision and
it is not papered over.

### M.2 The arp plays the patch's own phrase

The `.exb` carries no arpeggiator block at all — measured across all 17 banks. It is in the
`.syx` dumps, read from there and matched by preset name. 493 presets have the arp on,
naming 198 distinct patterns.

**Gate: the first answer was wrong and the correction came from the user.** The code threw
the preset's gate away in Pattern mode, reasoning that Gate is a percentage of Note Value
and Note Value has no effect there. The user asked why it could not scale the step's own
length instead. It can, and the manual says so under Tie (XL-7 p239): "The Gate function in
the arpeggiator MUST be set to 100% when using the tie function, otherwise the tied note is
retriggered instead of extended." Tie exists only inside a pattern. A parameter the mode
ignored could not retrigger a tie.

What actually broke the first attempt was the *value*: a stored 1 is an unwritten field,
not a 1% gate. Seven ROMs store 100 in every preset; eight store 1 in 95-99% of theirs —
the two ends of the range, two exporters filling a field nobody set. `arp:JUNOsis` ships in
three ROMs identical in all sixteen arp words except this one: XLEAD 60, the others 1.

### M.3 Proteus VX: the GUI is scriptable, and that is not the blocker

> **§M.4 overturns the second half of this section.** The ODBC failure described below
> is real and still happens, but it is NOT what stopped a bank loading. Read M.4 first.


`docs/05` said measuring the filter codes "needs somebody at the machine with the screen".
That turns out to be false twice over.

**First, no screen is needed.** Wine's window is not an application macOS can see, so the
background screenshot tools cannot reach it and the only alternative was taking over the
user's display. Instead `tools/sweep/host/vsthost.c` grew an `--editor` and `--script`
mode: it captures its own window with `PrintWindow`, posts its own clicks, enumerates the
window tree, dumps the menu with its command ids, reads combo boxes, and types into
controls — all driven a line at a time over a pipe, entirely in the background. VX's whole
editor was captured and its File menu enumerated this way.

**Second, the screen would not have helped.** With `WINEDEBUG=+odbc` the open traces to:

```
SQLDriverConnectW  DRIVER={Microsoft Access Driver (*.mdb)};
                   DBQ=C:\Program Files (x86)\Common Files\
                       Creative Professional\Emulator X\Library.mdb
  -> Returning -1
warn:odbc:SQLDriverConnectW can't find driver filename
warn:file:NtQueryAttributesFile ...\Library.mdb not found
```

Loading a bank goes through VX's Access catalogue over ODBC. Wine has no Access driver and
the catalogue was never installed, so **File > Open fails silently, with no error dialog**
— for a Proteus 2000 `.exb` and for VX's own bundled Proteus X Composer bank alike. That
second half is the important control: it is not the P2000 format being rejected.

So the filter-code mapping is still not measured, and the reason is now known rather than
assumed. Two ways on, neither attempted:

1. **Run the InstallShield installer under Wine**, so the registration and `Library.mdb`
   exist. `docs/05`'s "the installer was never needed" is true of loading the plugin and
   false of loading a bank; corrected there.
2. **Give the prefix an Access ODBC driver** — unixODBC plus mdbtools, registered in the
   prefix as `Microsoft Access Driver (*.mdb)`. mdbtools is read-only, which may be enough
   to open a bank and may not.

### M.4 The morning of 2026-12-31: a bank loads, and §M.3's diagnosis was wrong

**Proteus VX loads our Proteus 2000 banks.** Its window title reads
`Xtreme Lead-1.exb - Proteus VX` and its preset tree reads back `syn:ORiON`,
`bts:Trancer`, `arp:X-light` — the same names our own reader produces. The filter-code
measurement is no longer blocked.

**The ODBC failure is real and harmless.** It happens exactly as §M.3 recorded, and VX
carries on regardless. The full trace, now that the sequence is visible, says more than the
fragment did:

```
SQLDriverConnectW  DRIVER={Microsoft Access Driver (*.mdb)};DBQ=...\Library.mdb
  -> Returning -1
SQLConfigDataSourceW  L"Microsoft Access Driver (*.mdb)"  CREATE_DB="...\Library.mdb"
SQLInstallerErrorW ... SQLDisconnect -> -1 ... SQLFreeHandle -> 0
```

VX tries to **create** the catalogue (`CREATE_DB`), not to read a pre-existing one. That is
why no installer ever shipped a `Library.mdb`: there is nothing to ship. It then frees the
handle and loads the bank anyway. The catalogue is a sound-library index, not a gate on
`File > Open`.

**What was actually wrong: VX had never been installed.** It was being run as a bare
extracted `.dll`/`.exe` with no registry keys, no `TargetDir`, and no
`Creative Professional\E-MU Sound Central`. §M.3 read a failure that was in the trace and
attached it to a failure that had another cause.

**Both of §M.3's "two ways on" are now closed, and neither was the way.**

1. **The InstallShield route does not work and would not have helped.** `Setup.exe` reaches
   its first wizard dialog under Wine and then dies inside InstallShield's own engine
   (`err:seh:NtRaiseException Exception frame is not in stack limits`). Separately, it was
   never going to produce a catalogue: `Bin.cab` is the complete payload and holds
   `ProteusVX.exe`, `ProteusVX.dll`, `EMUDSPDetect.exe`, `gdiplus.dll`, four `.session`
   files, the Proteus X Composer bank and the template XML — no `.mdb`, no MDAC, no Jet.
   `Support.cab`'s `Registry.rgi` is the complete registry script and contains **zero** ODBC
   entries. The grep hits for "jet/odbc/dao" inside `Bin.cab` are compressed-data noise
   (`*JeT`, `MDaoC`), not strings.
2. **The mdbtools route is moot.** Wine's `odbc32` is a thin bridge to the host's unixODBC
   (`odbc32.so` links `libodbc.dylib`), and that library is absent, so there is no ODBC
   driver *manager* at all — a level below "no Access driver". It does not matter, because
   nothing needs it.

**What replaced the installer.** Its effect was reproduced by hand, which is deterministic
and took minutes: the `Bin.cab` payload copied to
`C:\Program Files (x86)\Creative Professional\Proteus VX`, the bundled bank and its
1,901-file `SamplePool` to `...\E-MU Sound Central\`, and `Registry.rgi` transcribed to a
`.reg` and applied. The InstallShield engine itself (`09\01\Intel32\iKernel.dll` and
friends) *does* install cleanly — it is only the product wizard that crashes.

**The tool.** `tools/sweep/host/winctl.c` drives any window in the prefix from a second
process, in the background, without taking the screen: `tree`, `kids`, `click`, `settext`,
`shot`, plus cross-process `combo`, `list`, `tv` and `tvdbl` readers that allocate the
control's buffer inside the owning process with `VirtualAllocEx`. This is how the preset
tree above was read. Two cautions for the next session, both met the hard way:

* `EnumWindows` only sees the caller's desktop, so the driver must not be started inside
  `explorer /desktop=`, and neither must the target.
* `SendMessage` into a busy or modal target blocks forever. `tvdbl` on a preset hung for
  exactly this reason, while the app was loading that preset's samples. Use
  `SendMessageTimeout` for anything that may arrive mid-load.

**Where the filter name lives, and the one step left.** Double-clicking a preset opens an
editor pane whose controls answer `WM_GETTEXT` even though they are owner-drawn — the
preset-globals page reads back `Equal Temperament`, and its sixteen controller slots read
`Filter 127`, `Filter Q 0`, `Shape 64`, `Image 0`. That is the *controller* page. The
filter **type name** is one level deeper, on the voice page. Reading it per preset, against
the 54 codes in `kFilterTypeCodeCensus`, is what closes `FilterTypeCode.cpp`.

**And it still must not be switched on by itself.** `FilterTypeCode.cpp` records that
routing eight codes made one factory preset 26x quieter, because the median stored
`frequency01` for code 0 is 0.000 and `ZPlaneFilter` treats 0 as a closed cutoff while
`docs/05` says it is the morph axis. The names and the axis are one piece of work. Nothing
in this session changes that.

**Also on disk, and not used yet.** The installer ships E-MU's own manual at
`Manual/English/Manual.pdf`, whose filter table gives all 54 types with a Type class
(`LPF`, `HPF`, `BPF`, `EQ+`, `EQ-`, `VOW`, `PHA`, `FLG`, `REZ`, `WAH`, `DST`, `SFX`) and an
Order column. It names and orders them; it does **not** give the stored code, so it is a
cross-check on a measured table and not a substitute for measuring one.

What the FILTER OVERRIDE panel in VX's own UI implies is worth noting for whoever picks
this up: it sets a filter for every preset at once, which is the scriptable path to
measuring all 50 models once a bank will load — and it does not need the per-preset code
reading at all.

## N. The day of 2026-12-31: six reports, five fixes, and one regression I shipped

Everything below came from a player using the instrument and saying what was wrong. That is the
only reason any of it was found: none of it showed up in 316 unit tests, and one of them had been
red in CI for a day while I read it as noise.

### N.1 A use-after-free that crashed the instrument under preset switching

`a060522`. Two CI runs and the local soak died at 55-65 s with `EXC_BAD_ACCESS` in
`VoiceEngine::noteOn`. I spent an hour reasoning about it and got the cause wrong twice.
AddressSanitizer named it in one run:

```
heap-use-after-free, READ of size 8
  #0 proteus::VoiceEngine::noteOn            VoiceEngine.cpp:266
freed by:
  #1 ProteusEmuProcessor::reclaimRetiredBanks PluginProcessor.cpp:915
  #2 ProteusEmuProcessor::prepareToPlay       PluginProcessor.cpp:319
```

The forced reclaim was `retiredBanks.clear()`, on reasoning written at the call site: the host is
not calling processBlock across `prepareToPlay`, so nothing can still be INSIDE a retired bank.
True, and not enough -- a part's live selection survives `prepareToPlay` untouched, so a bank
freed there is still NAMED when the host resumes and the next note-on walks into freed memory. It
needs a bank swap in flight to bite, which is why only the soak, with 778 buffer-size changes
against 2,416 preset changes, ever saw it.

Three things were wrong: the forced path ignored every safety condition; nothing asked whether a
bank was still REFERENCED (`VoiceEngine::referencesBank` is new and is the question a reclaimer
has to ask); and `blockCount` moved at the TOP of `processBlock`, so "two blocks have passed"
proved only that a block had STARTED. `blocksCompleted` is counted on the way out by a scope guard.

**Lesson, and it cost the most time today: I reported the run that introduced this as clean.** I
ran ctest and the rig checks against a real ROM and never the long soak the way CI does.

### N.2 Hover said nothing -- because one line gated it

`0a06fb5`. `ParamKnob` set a tooltip in exactly one case, when a parameter is note-on latched, so
a handful of controls explained themselves and ~7,000 said nothing. Nothing needed writing: every
row of `ParameterIds.h` already carries a `name` and a `notes` sentence and no UI had ever read
either. 7,113 ids now resolve, 5,710 with a real sentence.

### N.3 Selecting a patch moved three envelopes and nothing else

`0e6a7b4`. Pan, both tunings and both LFOs were never published, so they kept whatever the
previous patch left behind. Now published -- and the rule for what is NOT is the one ADR 0003 set:
every value must invert exactly. `layer/level` stays out because the record stores dB and the
control is the hardware's 0..127 with no transcribed curve between them.

Two further bugs fell out: an INVALID layer program was being published as if real, and a
four-layer patch followed by a one-layer patch left layers 2-4 showing the previous patch.

The `preset-parameters` check had been FAILING in CI on this the whole time and I had set it aside
as pre-existing noise. It was not noise; it was this. It now watches 14 parameters instead of 6,
and reports PENDING rather than FAIL on the synthetic bank, which builds one preset body and
reuses it so its presets cannot differ whatever the publisher does.

### N.4 The arp button showed the opposite of the truth

`327c177`. Reported as "the arp master settings don't do anything". Measured over Xtreme Lead-1's
512 presets: selecting a patch moved `isArpEnabled()` **481 times** -- 45 on, **436 off** -- and
the button never found out, because `setToggleState` ran once in the editor's constructor. So the
arp died on a patch change, the button still read ON, the Arp page went inert, and the player's
next press did the opposite of what the button said.

The switch is the player's now: a patch may turn the arp on and may not turn it off. The editor
polls. New `arpenable` check.

### N.5 Six macros that move the whole patch

`d434764`. Deliberately NOT patch cords: a cord is per layer and a preset can have all 24 in use.
They sum into the matrix's per-block update, so one knob moves every layer at once and costs no
cord. MORPH / LFO 1 RATE / LFO 2 RATE / DETUNE / PAN / LEVEL -- only destinations the engine
applies per block, which is why resonance is not among them (the hardware latches Q at note-on and
`ZPlaneFilter` has no per-lane Q setter at all).

Measured against a six-note chord held throughout with no new note-on: MORPH 40.2%, LFO 1 40.8%,
LFO 2 40.8%, DETUNE 40.7%, PAN 100%, LEVEL 181%.

Incoming MIDI CC reaches them, which it never did -- the six `rt_knobN_cc` parameters had existed
since the contract was written and nothing read a controller message at all.

Two things the check learned the hard way, both of which made working knobs read as dead: **a pan
knob is invisible to total RMS** (hence `RenderStats::balance()`), and **an LFO-rate knob is
silent on a patch that does not route that LFO**, which is correct behaviour.

### N.6 THE REGRESSION I SHIPPED, and what caught it

`c217c80`. N.4's fix let a patch switch the arp on and nothing switch it off. One flag held both
reasons it could be on, so the first `arp:` patch in a ROM switched it on and every patch browsed
after it played with an arpeggiator over the top.

```
                  last night    after N.4      after the fix
  clipping         27 (0.4%)    847 (11.6%)      26 (0.4%)
  loudest             1.460        150.475          1.460
  mean peak           0.781          0.825          0.781
```

In Mo'Phatt: zero clipping before index 48, which is `arp:SupermanSaw`, and twenty-two from there
on. Two flags now -- `arpEnabledByPlayer` and `arpEnabledByPreset`, the second dropped on every
preset change.

**I found this by accident.** I was measuring something else, reverted my working tree to HEAD to
get a clean baseline, and the baseline was wrong. Had I not needed a baseline for another reason,
this would have shipped. The lesson is narrow and worth keeping: **a change that touches what
plays must be re-measured by the sweep, not only by the check that covers the thing changed.** I
measured the arp and never re-measured the levels.

### N.7 One key plays a drum and a synth: root cause found, and the key half SHIPPED (see O.3)

The report was "I hit a key and it plays a drum and synth together", and `d69a681` had already
recorded the shape of it. Today it was measured properly.

Every layer carries its own key and velocity window. Both parse correctly -- **zero impossible
values and zero inverted across all 104,329 layers** -- and neither is ever applied; only the
PART's window is tested. Measured over all seventeen banks:

| | |
|---|---|
| layers with a narrowed key window | 99,580 (95.4%) |
| of those, zones WIDER than the window | 94.9% |
| key window 0..0 | 1,666, every one with zones on real keys |
| velocity window wide open | 84,800 (81.3%), none degenerate |

The clearest case is `Proteus X Composer / Steel Real`: eight layers of a multisampled guitar at
0..42, 43..47, 48..52, 53..57, 58..61, 62..66, 67..94 and 95..108, each ONE zone spanning the
whole keyboard. The window is the key mapping. Ignore it and middle C plays all eight.

`0..0` is an UNWRITTEN field, not a silent layer -- all 1,666 have zones on real keys, the same
shape as the arp gate's stored 1.

**Why it is not shipped.** On a clean baseline the gate costs clipping 26 -> 40 and silent 22 ->
30. Most of the new silence is correct -- credit slots, and `lnk:Cym1..5` mapped to one key each.
Six real Vintage Pro patches are not. `epo:Wurly` is a three-way velocity split (0..80, 81..119,
120..127) whose two upper layers are stored at **-96 dB**, which section M.1's levels work treats
as "layer turned off". Today layer 0 sounds at every velocity so the patch plays; gate on velocity
and a hard keystroke finds only the two "off" layers and the Wurly goes silent.

So either -96 dB is not "off" on these layers, or the velocity decode is wrong. One measurement
settles it. The patch is kept out of tree until it is.

### N.8 Measured today, not changed

**Proteus VX loads our banks** (section M.4), so the filter-code measurement is unblocked. Nobody
has done it: `kKnownNames[256]` is still entirely empty. Worth remembering why it is not urgent --
`f9651ab` counted that nine codes cover **94%** of every layer in all seventeen banks and all nine
are implemented. The unmapped filters are 6% of the library.

**CPU is not the problem.** 64 voices, the dearest of the 50 filters, Q and frequency swept every
block: p99 **26% of one core** on an Apple M4 at 48 kHz / 64 samples.

**Memory might be.** The standalone sits at **180-220 MB** and loading a 34 MB bank barely moves
it -- samples stay 16-bit rather than being converted to float, so the cost is baseline, not
content. Not profiled; that is the next step if this matters.

### N.9 Still open

* The arp report that started N.4 is STILL NOT FIXED: master Resolution does not re-time a
  preset's riff. In Pattern mode `makeGrid` sets `stepTicks = 0` and the pattern's own step
  lengths drive it, so 1/8 against 1/16 is correctly ignored -- the manual agrees. Making
  Resolution SCALE the pattern's clock is a deliberate deviation and is the fix worth making.
  Whether swing works in Pattern mode is read from the code and NOT measured.
* N.7's velocity question.
* ADR 0005's three questions: per-part input channel, macro scope once parts differ, and whether a
  stacked part runs its own arp.


## O. The evening of 2026-12-31: three agents in parallel, and a mode switch

The owner asked for everything working in two hours, with three agents. Three ran at once, each in
its own worktree on its own branch, split so no two touched the same files. All three merged with
one conflict -- `tools/hostrig/main.cpp`, where two of them had registered new checks in the same
list, and both sides were keeping.

### O.1 Sixteen parts a player can actually reach

`feat/multitimbral-parts`. The engine was already 16-part and already routed MIDI channel 1-16 to
part 0-15; what was missing was everything a player touches. The part selector listed all sixteen
and disabled fifteen of them, and every caller of `setPartPreset` passed part 0.

**I briefed this one wrong.** I said nothing read the per-part mixer parameters. `b46dd40` had
already wired level, pan, mute, solo, transpose, key/velocity range, bus and sends into
`PartState` two days earlier. What genuinely had no reader was `setup/channel`: `handleMidi` did
`part = data[0] & 0x0F` unconditionally, so the MIDI Channel parameter did nothing at all. The
agent read the tree rather than the brief, found that, and built a channel-to-parts bitmask
instead -- which also made two parts on one channel work, so one key plays both.

**A real bug the new check caught:** `part1_mix_level` was being applied TWICE -- summed into
`currentMasterGain()` (a leftover from when nothing read `PartState`) and again as the engine's
note-on gain. Part 1's fader moved in double dB (-12 dB came out at 0.063, which is 0.251 squared)
and it attenuated the whole output, so pulling part 1 down pulled parts 2-16 down with it. Nobody
could see it before, because nothing could play on part 2 to reveal it.

### O.2 Resolution re-times a preset's riff -- and swing was never broken

`feat/arp-resolution`. The owner reported two things; one of them was a misdiagnosis and finding
that out was worth more than the fix.

Resolution really was inert: sweeping it across a stored pattern gave bit-identical onsets.
Scaling the pattern's clock fixed it, with 1/8 the identity so an untouched control plays the
phrase as authored.

**Swing was live the whole time.** What was wrong is subtler and is the actual complaint: swing
keyed to the MASTER RESOLUTION grid rather than to the pattern's own step, so on a sixteenth-note
riff at an eighth-note setting it delayed alternate PAIRS of sixteenths. Audible, and nothing a
musician would call swing -- which is why it read as "does nothing". Fixed in O.4.

**And one catch that would have made the fix look broken.** A preset's stored Note Value is a
don't-care field on the hardware precisely BECAUSE Pattern mode ignores it, so the dumps carry
junk: nineteen of Xtreme Lead-1's forty-seven Pattern-mode arps store a quarter note, and
`arp:X-light` stores a dotted thirty-second for a phrase written entirely in sixteenths. The
moment Resolution became live, loading any of them would have re-timed the riff on load --
X-light at 0.375x, nineteen others at 2x.

### O.3 One layer per key

`feat/layer-key-window`. Shipped the key window from the patch saved the night before; the
velocity gate is still out, still commented, still naming `epo:Wurly`.

The sweep got BETTER, not merely different: clipping 26 -> 17, loudest peak unchanged at 1.460,
zero non-finite. Six presets went newly silent and all six are explained -- PX-7 `lnk:Cym1-5` and
`lnk:Toms 3`, link presets mapped one sample per key over keys 41..81, and none of the sweep's
seven keys falls inside any of their windows. They are mapped, not broken; before the change every
one of those layers fired on every key, which is the reported defect itself.

The agent disabled its own fix, confirmed the new check went red on 91 of 93 keys, and restored
it. That is the standard: a check that cannot fail proves nothing.

### O.4 Classic and Modern (ADR 0006)

Two deviations had arrived the same day -- Resolution re-timing a pattern, and macros reaching
every part -- and both were shipping unconditionally. The owner's framing settled it: "an
authentic classic mode and a modern" one.

**The hardware answer on macros, which contradicted what we both assumed.** The XL-7 manual: "The
Quick Edit knobs are only active on the Basic Channel." The knobs work by SENDING A CONTROLLER ON
ONE CHANNEL, which each preset's own patch cords interpret, so one knob physically cannot reach
sixteen parts. The hardware's only all-channel knobs are Multichannel Volume and Pan -- one knob
per channel, CC#7 and CC#10 -- and there is nothing equivalent for filter or envelope. So E-MU
split it exactly where you would expect: mixing across all parts, sound-shaping one part at a time.

- `global_engine_mode`, Classic (0, default) or Modern (1). Appended at the end of `kGlobalSpecs`
  so no recorded automation shifts. `kStateVersion` 3, and the migration WRITES Classic into an
  old tree rather than relying on the default -- `replaceState` leaves an absent parameter at
  whatever it currently holds, so an old session opened while Modern was selected would have kept
  Modern and silently re-timed its arps.
- Macro offsets became one row PER PART, and a voice is pointed at its own part's row when the
  note starts, exactly as it is pointed at its part's pan trim. Scope is which rows get written,
  so the render loop never learns the mode exists.
- **A cost this introduced and then removed.** The plugin pushes all six knobs every block whether
  or not they moved, and a row per part made each recompute sixteen times more expensive -- a
  still hand would have become the most expensive case on the Pi. `setMacro` now returns early
  when the value is unchanged.

### O.5 Two mistakes of mine, both caught by tests rather than by reading

1. **A field added to `ArpSettings` and silently dropped.** Settings cross into the player as
   individual atomics, field by field, not as a struct -- so `modernMode` was stored nowhere and
   read back as its default. The Resolution tests failed loudly and named it. There is now a
   comment on the atomics saying that adding a field up there means adding an atomic down here.
2. **The host rig measured Classic and reported the deviation as missing.** Both arp checks failed
   after the gate landed, because they set Resolution and never set the mode. Correct failures. The
   checks now assert BOTH sides, and `preset-arp-real` additionally asserts that Classic is
   bit-identical across a Resolution sweep on a real ROM, with no tolerance -- a tolerance there
   would concede the emulator's central claim.

### O.6 Still open after today

- **The velocity window.** Unchanged: `epo:Wurly` and five other Vintage Pro patches are three-way
  velocity splits whose upper layers sit at -96 dB. One measurement settles whether -96 dB is
  really off or the velocity decode is wrong. Nobody has made it.
- **Whether a stacked part runs its own arpeggiator** (ADR 0005 section 3, ADR 0006's open list).
  Two parts on one channel would arpeggiate independently against one key.
- **A pre-existing swing ordering defect** is now unreachable rather than impossible for patterns
  finer than 1/32 -- with the grid derived from the pattern, every event tick is a multiple of the
  swing cell and the largest nudge is half a cell, so order holds by construction on everything the
  corpus contains.
- The in-plugin feedback button, dropped from today by the owner's own re-prioritisation.
- Filter-code mapping via VX: `kKnownNames[256]` is still empty; 9 codes cover 94% of layers.

## O.7 2027-01-01: the filter-code measurement, and exactly where it stops

**Everything up to the last step now works, and none of it has to be rediscovered.**

* Wine and the Proteus VX install still exist, in a Claude scratchpad rather than anywhere
  obvious: `/private/tmp/claude-501/s/680077796101/scratchpad/{wine,wineprefix}`. Find it again
  with `find /private/tmp/claude-501 -maxdepth 6 -type d -name drive_c`. **Do not try to install
  Wine from Homebrew**: `wine-stable`, `wine@staging` and `wine@devel` were all disabled on
  2026-09-01 for failing the macOS Gatekeeper check, and `brew install` refuses outright.
* The binary to run is `Wine Staging.app/Contents/Resources/wine/bin/wine`, **not**
  `Contents/MacOS/wine` — the latter is the .app launcher and answers any argument with
  "Application could not be started".
* VX starts, raises one modal "The audio system could not be initialized" (no audio device under
  Wine; harmless, it is not needed to read names), and opens with `Xtreme Lead-1.exb` already
  loaded. Its preset tree reads back in bank order, so tree position == our preset index.
* `tools/codemap` is new and is the other half: for one `.exb` it lists which presets carry which
  stored filter code, preferring **single-layer** presets so that whatever the reference screen
  shows can only be that layer's filter. Targets already picked out of Xtreme Lead-1:
  code 0 -> preset 9 `led:Wet`, code 1 -> preset 21 `syn:Synthex 80's`.

**Where it stops, and it is the same wall as M.4.** Double-clicking a preset opens its editor on
the **Preset Globals** page — `Equal Temperament`, the transpose fields, and the sixteen
controller slots (`Filter 127`, `Filter Q 0`, `Shape 64`, `Image 0`). Those are controller
ASSIGNMENTS, not the voice's filter. The filter type name is on the voice page, and three ways in
were tried and closed:

1. **Screenshot the window** — `winctl shot` returns an all-black bitmap. VX renders through
   Wine's Metal/Vulkan backend and `BitBlt` sees nothing. There is no picture to click against.
2. **Drive the menus** — `winctl` grew a `menu` command for this (and a `cmd` to post
   `WM_COMMAND`). `GetMenu` returns NULL on the frame, the MDI frame, the MDI client and the
   editor alike: VX is fully skinned and has no Win32 menu bar at all.
3. **Expand the preset in the tree** — presets have no children. The left panel's other two
   trees are a file browser (the import tab) and an empty one.

What is left is the owner-drawn page switcher inside the editor, which has to be found among the
`Afx:...:83:`/`:8b:` controls by position and clicked blind, since there is no usable screenshot.
That is the next session's first job, and it is the ONLY thing between here and the mapping.

**`preset-filter` is a new host-rig check and it measures the whole library, not one ROM.**
17 ROMs, 104,329 layers: 0 resolve to a model, 51,648 are bypass, **52,681 (50%) play unfiltered
because their stored code has no model**. 53 distinct codes unresolved; codes 0, 1 and 18 alone
are 43,189 layers. Worst ROM is SP-1200 at 100%. It fails today by design and goes green when the
mapping closes. An earlier draft of this check asserted on `Rig::getParam`, which returns the
NORMALISED value — it read 1.0 as "shut" when 1.0 is fully open, and reported a failure that was
not there. Measure the stored codes, not a knob.

**Still true, and the reason this must not be half-landed:** the names and the Freq axis are one
piece of work. Switching codes on alone made a factory preset 26x quieter, because the median
stored `frequency01` for code 0 is 0.000 and `ZPlaneFilter` reads 0 as a closed cutoff.

## O.8 The VX manual corroborates the code structure — a hypothesis, still not a measurement

The Proteus VX installer ships E-MU's own manual (`Manual/English/Manual.pdf`). Its filter table
lists the types with GENERIC names -- `2-pole Lowpass`, `4-pole Lowpass`, `6-pole Lowpass`,
`2-pole Highpass`, `4-pole Highpass`, `2-pole Bandpass`, `4-pole Bandpass`, `Contrary Band pass`,
the SweptEQs -- where the XL-7 manual gives the same filters their marketing names (`Smooth`,
`Classic`, `Steeper`, `Shallow`, `Deeper`, `Band-pass1`, `Band-pass2`, `ContraBand`). Two
documents, independently written, ordering and grouping the same set.

Put the family SIZES from the manuals beside the codes the corpus actually uses:

| family | members, per both manuals | codes observed in 17 ROMs |
|---|---|---|
| LPF | 8 (Smooth .. BassBox-303) | 0, 1, 2 |
| HPF | **2** (Shallow, Deeper) | **8, 9** |
| BPF | **3** (Band-pass1, Band-pass2, ContraBand) | **16, 17, 18** |
| EQ+ | first three are the 6-pole Swept set | 32, 33, 34 |

The high-pass family has exactly two members and exactly two codes, and it starts at 8 -- which is
where it lands if the low-pass family reserves eight slots. Band-pass has exactly three members
and exactly three codes. That is the low bits indexing WITHIN a family, and it reads
`0 = Smooth`, `1 = Classic`, `2 = Steeper`, `8 = Shallow`, `9 = Deeper`, `16 = Band-pass1`.

**This is stronger than ADR 0003 §1's argument, and it is still not ground truth.** §1 split the
codes on their top two bits and got 11/9/33; this splits them on family and the member counts
match two independent sources. But the family BASES are 0, 8, 16, 32, 64, 72, 80, and no clean
rule produces that sequence -- 16 to 32 skips sixteen for a family of three, 32 to 64 skips
thirty-two for a family of nine. Until that is explained or measured, a base that is one step out
puts every filter in that family one row out, which ADR 0003 rightly calls worse than selecting
none. NOTHING HAS BEEN WRITTEN INTO `kKnownNames`.

**The one test that would settle it, and it needs no screen reading.** Drive VX backwards: set a
layer's filter to a named type, save the bank, and read the stored byte with `tools/codemap`.
Set `Smooth`, see whether 0 comes back. That is pure black box, it confirms or kills the table in
one step, and repeated fifty times it closes the whole mapping rather than three families. VX has
no menu bar, but it is MFC: `winctl`'s new `cmd` command posts `WM_COMMAND`, and Save is the
standard id 57603, so saving needs no click. The only missing piece is still reaching the page
where the filter is set (O.7).

**Reverse engineering the VX binary was considered and rejected on both counts.** It is against
the project's clean-room rule, which is what keeps this repo publishable under GPLv3; and it
would not answer the question anyway -- a string table gives fifty names in some order, not the
sparse bit-fielded code that indexes them. Getting that needs the lookup table and the code
around it, which is the part the rule exists to forbid.

## O.9 Cracking the skinned UI: what is now possible, and what still is not

**New capability, and it is the real gain: VX's command ids are readable.** It has no menu bar,
but it has three standard `ToolbarWindow32` controls, and a toolbar will name its buttons'
command ids. `winctl` grew `tb <hwnd>` (TB_BUTTONCOUNT / TB_GETBUTTON through the same
`VirtualAllocEx` path the tree reader uses) and `cmd <hwnd> <id>` (posts `WM_COMMAND`). The main
toolbar `ToolbarWindow32` under the ReBar holds 27 buttons:

```
32784 32782 32783 | 32809 32810 32811 | 57635 57634 57637 | 57643 57644
| 32922* 32923 32924 | 59409 59408 59410 59411 | 32988 | 57667
```

`32922/32923/32924` and `32948/32949/32950` (second toolbar) are TBSTYLE_CHECK radio groups with
the first of each checked. The `576xx` ids are standard MFC. **`32784` opens the File > Open
dialog** -- learned by posting it, which is also the lesson below.

**Three more routes closed, so nobody tries them again.**

1. **`PrintWindow` does not help.** `shot` already calls `PrintWindow(h, mdc, PW_RENDERFULLCONTENT)`
   with a `PrintWindow(h, mdc, 0)` fallback before `GetDIBits`. It still returns an all-black
   bitmap. Wine's Mac driver does not render this window into a DC by any route available here.
   There is no picture of VX to be had from inside the prefix.
2. **Neither radio group switches the editor's page.** Posted with a preset editor open; the
   window tree is unchanged and no filter name appears anywhere in it at any depth.
3. **Depth was not the problem.** The earlier dumps defaulted to two levels; re-dumped at twelve
   (1,532 windows with no editor, 1,010 with one) and the voice page is not present-but-hidden.
   It is not instantiated until something navigates to it.

**The mistake worth recording.** Sweeping unknown command ids into a running app with a file open
is not exploration, it is a random edit. It opened a File dialog and two more windows, left VX in
a state where `tvdbl` stopped opening editors, and rewrote `Xtreme Lead-1.exb`'s timestamp --
which looked exactly like a truncated save and was not: the bank re-loads with 512 presets,
1372/1372 samples and byte-identical render RMS on four presets. No data was lost, but only by
luck. **Do not post an id you have not identified while a bank is loaded.** Identify it first
against a scratch copy, or not at all.

**What is left.** The page switcher is drawn inside the editor's client area rather than being a
child window, so it answers mouse position, not a command. Reaching it needs `winctl` to post
`WM_LBUTTONDOWN/UP` with a real `lParam` position (today `lclick` sends 0,0) and then a grid
probe -- blind, because there is no screenshot. That is worth doing only against a COPY of a bank
in a throwaway prefix, never the library.

## O.10 The blocker is not the code mapping. It is one hand-designed constant.

**The filter chunk decodes correctly.** Raw `E5Fl` payload, confirmed against 1,146 chunks in
Xtreme Lead-1:

```
00 00 00 01 | 01 | 3f 2a aa ab | 00 00 00 00
version       code  Freq float    Q float
```

`PresetParams::decodeFilter` reads exactly those offsets, and the values are exactly n/255
(0.235294 = 60/255, 0.047059 = 12/255), matching the manual's 0..255 Freq range. Nothing is
misaligned and nothing is dead data. 400 of 1,146 layers sweep Freq; 746 sit at 0.

**And 741 of those 746 have a LIVE filter code, not bypass.** Only 5 are code 127. So on real
hardware, 741 layers of one ROM play through a live filter with Freq at 0 -- and they are plainly
not silent on the machine. **Freq 0 is not a closed cutoff.**

**What our engine does with Freq 0:** `FilterModel.cpp applyConventional` sets
`refHz = 1000, freqSpanOct = 10, freqCenter01 = 0.5`, and `ZPlaneFilter` computes
`base = refHz * 2^(freqSpanOct * (f01 - freqCenter01))`. At f01 = 0 that is
`1000 * 2^-5 = 31 Hz`. A lowpass at 31 Hz is silence. **That is the entire "routing eight codes
made one preset 26x quieter" result**, and it has nothing to do with which model a code names.
Those three constants carry `Provenance::HandDesigned` -- they were never measured.

**This overturns O.8.** That section argued from two manuals that code 0 = Smooth (2-pole LPF),
code 1 = Classic (4-pole LPF). If that were right, 455 layers in this one ROM would ship with a
lowpass shut. Far more likely: **code 0 is a second way of writing "no filter"**, alongside 127 --
a default that was never set, rather than a selection. The manual argument only ever constrained
the GROUPING; it said nothing about which code is the group's zero, and I read more into it than
it carries. O.8's table should be treated as unproven, not as a near-miss.

**What this changes about the work.** The next step is no longer "read names off Proteus VX". It
is:

1. Decide what Freq 0 means for a live filter, which is a question about `freqCenter01` /
   `freqSpanOct` / `refHz` and is answerable by measurement against a reference render -- step 4,
   not the code mapping.
2. Establish whether code 0 is a filter at all, which the Freq distribution can probably settle
   on its own: compare the Freq distribution of code 0 against code 127's, and against codes that
   are unambiguously live.

Both are pure data and DSP work in this repo. Neither needs the VX UI cracked. `preset-filter`
stays failing and stays honest; it measures the code mapping, which is still unclosed, but the
mapping is no longer the first thing in the way.

## O.11 — Code 0 IS a filter. The hypothesis in O.10 is dead, its conclusion stands.

O.10 guessed that code 0 might be a second way of writing "no filter", alongside 127. The Freq
distribution across all 17 ROMs (104,329 layers) says no, and says it clearly.

```
 code   layers   zero%  <0.05%  median    mean    max  distinct
  127    51648     0.2     0.2   1.000   0.969  1.000        53   <- bypass
    0    23160    82.5    82.8   0.000   0.096  1.000       199
    1    18658    14.8    15.1   0.541   0.589  1.000       522
   18     1371     2.1     2.2   0.757   0.699  1.000        69
    2     1122    61.9    64.3   0.000   0.104  1.000        72
```

**Bypass does not look like zero. Bypass looks like ONE.** Where the filter is bypassed the Freq
field is parked wide open: median 1.000, mean 0.969, and only 0.2% of 51,648 layers hold a zero.
That is the opposite end of the axis from code 0, which sits at zero 82.5% of the time. The two are
not the same convention, so code 0 is not a bypass alias. Code 0 also carries 199 distinct Freq
values (code 1 carries 522) — a do-nothing code would not be written to that precisely.

So the ground established in O.10 is unchanged and is now the whole problem:

**Freq 0 is a live, audible setting, and we render it as silence.**

`FilterModel.cpp applyConventional` treats Freq as a plain cutoff over a 10-octave span centred at
`freqCenter01 = 0.5`, with `morphDepth = 0.0f` and the comment "Freq is a plain cutoff: no morph, by
design". That comment contradicts this repo's own research: `docs/05-zplane-research.md:5` —
"There is no Morph parameter. `Freq` IS the morph axis." A morph axis at 0 is one end of a usable
path. A cutoff at 0 under these constants is 31 Hz.

Not measured, but worth recording as the first thing to test, because the bypass convention
corroborates it: with `freqCenter01` near 0 instead of 0.5, Freq 0 lands at `refHz` (1 kHz, a sane
neutral) and Freq 1.0 clamps wide open — which is exactly what bypass parking Freq at 1.000 means.
Under `freqCenter01 = 0.5` the same 1.000 also reads open, but 0 reads as silence, and 23,160
layers disagree.

Two families are visible in the data and should not be flattened: zero-heavy codes
(0, 2, 33, 133, 148, 151, 142) and swept codes (1, 18, 17, 34, 135). Whatever replaces
`applyConventional` has to leave both audible at their commonest stored value.

Status: the `preset-filter` check still fails by design. The blocker is three constants in our own
DSP (`refHz`, `freqSpanOct`, `freqCenter01`), not the code->model mapping, and not anything in
Proteus VX. Script kept at scratchpad `q2/dist.py`; `proteus-codemap --dist` covers one ROM.

## O.12 RETRACTED. The "hardware renders" were ours, and the change did not work in the plugin.

Commit 59cf28e claimed the filter was on, justified by two "XL-1 hardware renders". Both halves were
wrong:

* **There is no hardware audio in this project.** `reference/audio/ours/XL1-*.wav` were written by
  our own `render_arp` on 2026-12-30; XL1 is the ROM's name. Every conclusion drawn from their
  spectral centroids is void, including the `freqCenter01` fit and the open-filter guard.
* **The plugin never used the presets' filters.** `latchParameters` pushes Freq and Q every block, and
  each push set the "player has taken over" flag, so it was always set. Every layer got one filter at
  layer 1's cutoff, usually 0. The unit tests passed because they drive the engine directly.
* The code table was also wrong in most rows, and the "macros move 5.2-5.3%" figure was run-to-run
  drift: the macro offsets were only wired to voices that had been stolen.

## O.13 The codes are published. Presets now play with all of their own settings.

**Source: E-MU, "Proteus Family MIDI SysEx Specification"** (archive.org item
`synthmanual-e-mu-proteus-family-sysex-spec`), cross-checked against the EOS 4.0 SysEx specification.
It prints every filter code, every patch-cord source and destination, and the function that turns
Freq 0..255 into Hz. That replaces the statistical work in O.7 to O.11, ADR 0003 part 1 and docs/13.

Why "Freq 0" presets are not silent: source 20 is MIDI A, and tens of thousands of layers patch it to
the cutoff at +100. Knob A is the preset's "Tone"/"Filter" knob, commonly stored at 127. We dropped
that cord and never applied the stored knob positions.

What changed: all 50 filter codes; the published cutoff curves; the full cord table (it had Pitch
Wheel, Mod Wheel and Pressure in the wrong order and the knobs off by two); the 16 stored knob
positions; cords into envelope rates, pitch, LFO rates; lag and arithmetic processors; mod wheel,
pitch bend (with the layer's own range) and pressure; velocity windows; layers that start at -96 dB
and are raised by a cord. The player's filter and envelope controls are now DIFFERENCES from the
preset, so loading one is not an edit. Macros reach every voice.

**Known / assumed.** KNOWN, from the specification: codes, names, orders, cutoff curves, swept-EQ gain
table. ASSUMED: the shapes of the 34 filters that had no frames (right class and pole count, our
design); cord depth into cutoff being the full range; lag times; the sign of envelope-rate cords.

**Not applied yet:** preset-level cords (the two effects sends), the effects themselves, glide,
chorus, sample-loop and retrigger destinations, sustain pedal, tempo-clock sources, flip-flops, the
function generators, real-time crossfade windows, LFO variation, the separate pitch-bend-down range.

**There is still no recording of the real instrument**, so "sounds like a Proteus" is unproven. What
is measured is that presets make sound, differ from each other and use their own data:
`PROTEUS_RIG_EVERY=1 proteus_hostrig library`.

## O.14 Every preset loads its original settings, with its effects, from a picker that is instant

**The `.syx` dumps are the source of a preset's settings; the `.exb` supplies the samples.** All 11,904
preset dumps decode with no value out of range. A dump is eight messages; each data packet is 242 bytes
and a checksum (ones' complement of the sum, 7 bits). Treating the checksums as data is why O.1 to O.13
found "no field map". A dump counts for a preset when the name matches and at least three quarters of the
layers carry the same filter settings: 4,770 of 7,331 presets (65%). Another 11% match by name only
(mostly PX-7 kits) and 24% have no dump anywhere (SP-1200, Orbit 8080, Synth Mania, Vintage Keys,
PROcussion, Planet Phatt, AstroTones). Those play from the `.exb`, with effects approximated by category.

**What was wrong and is fixed.** LFO shape 0 is a triangle, not random (72% of LFOs); LFO sync was
inverted, delay and variation misread. Layer Transpose was never applied (2,367 presets). Envelope times
are E-MU's table, 2.5 to 4.4 times shorter than ours were. The Synth page's controls edit their own layer
(ADR 0007). Glide, solo modes and the sustain pedal work. Effects A and B run with the preset's own
algorithms and sends; part 1's preset owns the two processors.

**Levels.** One note is set to about 0.9 of full scale, 9 dB of fixed headroom sits before the output and
a limiter after it, so ten notes at full velocity stay under 1.0. Measured per preset when it is chosen and
for the rest in the background, and kept in `Application Support/Proteus Emu/levels`. RAISE
`kCalibrationVersion` when anything that moves a level changes.

**ROMs.** The picker lists every ROM's presets without loading any (`readPresetTree`, 48 ms for all 17).
Opening one is a click and loads nothing. Choosing a preset loads its ROM. By real mouse presses over all
17 ROMs, before and after: open 334 to 4,409 ms, now under 2 ms; to a playable preset up to 760 ms the
first time and 350 ms after that. `proteus_hostrig romspeed` measures it. The old cost was measuring every
preset before showing any, and a walk of the whole banks folder on every load.

**Checks that had to change, and why.** `preset-arp`, `multitimbral-parts` and the All Notes Off half of
`midi-panic-host` measure when notes stop, so they run with the effects out. All Sound Off (CC 120) fades
the effects as well; All Notes Off lets them ring, because hosts send it on every stop.

**Reviewed (Fable), and what it found.** Clicking a preset again while its ROM loaded restarted the load, so
four clicks took four times as long; it now keeps the load and takes the last preset. A click for part 2 in
another ROM, or during a load, moved all sixteen parts; now only that part moves, and another ROM is refused
with a message unless part 1 is selected. Found while fixing those: a preset chosen from another ROM came
without its arpeggiator. `proteus_hostrig romclicks` covers all three. A dump now has to come from a ROM that
makes up at least a tenth of the bank (five presets had taken a stranger's settings). Thread and address
sanitizers are clean over random clicks against a live audio thread.

LEFT AS IT IS: a preset never measured before is measured when clicked, on the message thread: 45 ms on
average and 153 at worst on an M4, only until the background pass has been through that ROM once. A Pi will
need it moved.

**Still not done:** function generators, assign groups, envelope repeat, tempo-based envelopes, per-layer
chorus amount (21% of layers), real-time crossfade windows, linked presets (likely what the PX-7 kits are).
All parts share one ROM at a time. **There is still no recording of the real instrument.**
