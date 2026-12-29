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
