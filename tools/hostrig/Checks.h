// One function per line of docs/11-live-performance.md that needed a host.
//
// Every one of these ends in a measured number or a definite yes/no. Where this environment
// genuinely cannot measure something — no second audio interface, no Raspberry Pi on the bench —
// the check reports PENDING with the reason, and never a PASS. An unchecked thing that looks
// checked is the exact failure this harness exists to prevent.
#pragma once

#include "Rig.h"

namespace proteus::rig {

struct Options {
    juce::File bankDir;        ///< a synthetic bank directory the rig can play
    juce::File corpusRoot;     ///< root of the synthetic corpus, for preset-change checks
    juce::File fixtureDir;     ///< tests/golden/state
    int        soakSeconds{ 120 };
    int        stateVersion{ -1 };  ///< -1 = whatever the build says
    double     maxRssGrowthMb{ 24.0 };
    double     maxCpuDriftPct{ 15.0 };
    bool       quick{ false };
};

/// §3 "Sample-rate and buffer-size changes mid-session, without restart."
void checkRatesAndBuffers(Report&, const Options&);

/// §3 "Audio device disappearing and returning — unplugged interface, switched output."
void checkDeviceLoss(Report&, const Options&);

/// §3 / §5 "State save and restore must never fail ... test loading old versions."
void checkStateRoundTrip(Report&, const Options&);

/// ADR 0004's three output pairs, against a host that does not give you what the layout says.
///
/// There was no coverage for this and it cost a crash: with Main, Sub 1 and Sub 2 all enabled,
/// `processBlock` trusted the LAYOUT for its channel offsets, so a host handing it a two-channel
/// buffer walked off the end. pluginval does precisely that after its own bus tests, and the VST3
/// segfaulted there.
void checkBusLayouts(Report&, const Options&);

/// §3 "MIDI panic: all-notes-off clears every voice ... immediately."
void checkPanic(Report&, const Options&);

/// §2 "Denormals flushed per block."
void checkDenormals(Report&, const Options&);

/// §2 / §5 "Worst case is the budget, not average."
void checkWorstCaseCpu(Report&, const Options&);

/// §4 / §5 "CPU does not creep over a long set. Soak for hours, not minutes."
void checkSoak(Report&, const Options&);

/// §3 "No modal dialogs. Nothing that blocks the UI thread waiting for IO."
void checkUiNonBlocking(Report&, const Options&);

/// Writes a state fixture for the given version into `file`. Not a check: how a new version's
/// fixture is minted when the schema is bumped.
bool writeStateFixture(const juce::File& file, int version);

}  // namespace proteus::rig
