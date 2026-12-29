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

QA is the gate, not the safety net. An engineer who hands over untested work has not finished.
