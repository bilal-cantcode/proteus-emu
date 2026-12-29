# Definition of done

No work hands off to QA, and no PR opens, until all of these are true.

1. Builds clean on macOS arm64 **and** Linux x86_64 with `-Wall -Wextra` and no new warnings.
2. Unit tests cover the new behaviour and `ctest` passes.
3. For anything touching audio: no allocation, no locks, no file IO on the audio thread.
   Checked, not assumed.
4. For anything touching parsing: tested against real files in `banks/`, and against at least one
   deliberately truncated/corrupt file — must fail cleanly, never crash.
5. For anything touching parameters: `01-parameters.md` regenerated, no ID changed without an ADR.
6. For anything user-visible: screenshotted at 1x and at 480x320.
7. `pluginval --strictness-level 8` passes; on macOS `auval` passes.
8. The engineer has written, in the PR, what they tested and what they did **not** test.

9. For anything that runs while audio runs: `docs/11-live-performance.md` is satisfied and
   demonstrated. Real-time safety is proven by a check, not asserted in a PR description.

QA is the gate, not the safety net. An engineer who hands over untested work has not finished.

**This plugin is used on stage.** A crash, a dropout, a stuck note or a session that will not
reload are all the same severity: they end a performance. When in doubt about whether something is
real-time safe, it is not — move it off the audio thread.
