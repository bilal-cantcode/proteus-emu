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
    /// True once PROTEUS_RIG_BANK pointed `bankDir` at a real ROM. Some checks can only be
    /// MEASURED against real preset data and have to say so rather than fail the fixture.
    bool       realBank{ false };
    juce::File corpusRoot;     ///< root of the synthetic corpus, for preset-change checks
    juce::File fixtureDir;     ///< tests/golden/state
    int        soakSeconds{ 120 };
    int        stateVersion{ -1 };  ///< -1 = whatever the build says
    double     maxRssGrowthMb{ 24.0 };
    double     maxCpuDriftPct{ 15.0 };
    bool       quick{ false };
    unsigned   fuzzSeed{ 20261230u };  ///< printed with every verdict, so a failure can be replayed
    int        fuzzRounds{ 250 };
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
/// buffer walked off the end. pluginval does precisely that after its own bus tests. Whether it
/// is also the crash the VST3 took on linux-x86_64 is NOT established -- see the note in
/// `processBlock` -- but the out-of-bounds write itself was reproduced locally and is fixed.
void checkBusLayouts(Report&, const Options&);

/// pluginval's "Fuzz parameters", in-process: every parameter driven to random values, including
/// both ends of every range, while notes sound into a buffer and bus layout that change under it.
///
/// The VST3 died at pluginval's fuzz stage and nothing here could reproduce it, because every
/// other check runs with DEFAULT parameter values. This is the product of the two hostile axes.
void checkParameterFuzz(Report&, const Options&);

/// §3 "MIDI panic: all-notes-off clears every voice ... immediately."
void checkPanic(Report&, const Options&);

/// §2 "Denormals flushed per block."
void checkDenormals(Report&, const Options&);
/// The editor's on-screen keyboard: its lock-free queue is a second path into the engine.
void checkOnScreenKeyboard(Report&, const Options&);
/// Do different presets actually produce different audio? Needs a real bank to mean anything.
void checkPresetSelection(Report&, const Options&);
/// Does engaging the arp produce notes rather than silence? Needs a folder holding syx/.
void checkArp(Report&, const Options&);
/// Does selecting a preset load THAT preset's own arpeggiator pattern and settings -- and do the
/// master controls still win afterwards? Runs on its own generated fixture, so it needs no banks.
void checkPresetArp(Report&, const Options&);
/// Can a ROM be listed and chosen, rather than stumbled into by sort order?
void checkMacros(Report&, const Options&);
void checkArpEnableFollowsPreset(Report&, const Options&);
void checkRomPicker(Report&, const Options&);
/// Every ROM opened and played from by real mouse presses, against the clock.
void checkRomSpeed(Report&, const Options&);
/// Do the editor's knobs follow the selected patch?
void checkPresetParameters(Report&, const Options&);
/// Every preset in every ROM, played: silent, clipping, non-finite or stuck.
void checkPresetSweep(Report&, const Options&);

/// ADR 0004: does a note on MIDI channel N reach part N, does Off mean Off, do two parts share a
/// channel, and do that part's mute, solo, level and pan change what comes out? Every other check
/// in this file sends on channel 1 and measures part 1, so none of them can see the other fifteen.
void checkMultitimbralParts(Report&, const Options&);
/// The half of that which needs real preset data: two different patches on two different parts
/// sounding different. PENDING on the synthetic fixture, which has one patch sixteen times over.
void checkMultitimbralPresets(Report&, const Options&);

/// §2 / §5 "Worst case is the budget, not average."
void checkWorstCaseCpu(Report&, const Options&);

/// §4 / §5 "CPU does not creep over a long set. Soak for hours, not minutes."
void checkSoak(Report&, const Options&);

/// §3 "No modal dialogs. Nothing that blocks the UI thread waiting for IO."
void checkUiNonBlocking(Report&, const Options&);

/// Does one key play ONE layer of a multi-layer key map, instead of every layer at once? The
/// layer key window, which nothing used to test. Needs real preset data: the synthetic corpus
/// writes no layer parameter chunks and so has no windows to honour.
void checkLayerKeyWindows(Report&, const Options&);

/// The edge where the arpeggiator takes the keys over. A note started before the arp was on has
/// its key-up swallowed by `runArp` from that block on, so without a release at the edge it hangs
/// for the rest of the session and everything played afterwards piles on top of it. Selecting a
/// preset whose patch switches the arp on is enough to reach it.
void checkArpTakeover(Report&, const Options&);

/// Does choosing one preset after another leave the instrument sounding like those presets, or
/// like one filter setting? Selecting a patch rewrites the panel's layer knobs from the record,
/// and the panel's Filter Freq is applied to EVERY voice -- so a record whose stored Freq is dead
/// data behind a bypassed filter near-mutes the whole instrument and every patch after it.
void checkPresetFilter(Report&, const Options&);

/// Writes a state fixture for the given version into `file`. Not a check: how a new version's
/// fixture is minted when the schema is bumped.
bool writeStateFixture(const juce::File& file, int version);

/// Plays presets across a whole ROM through the real processor: silent ones, identical ones, and
/// whether loading a preset is mistaken for the player editing it.
void checkLibrary(Report&, const Options&);

/// Every control of the Synth page on each of its four layer tabs, and the performance strip's
/// envelope pages, against real presets: each must change the sound of its own layer and no other, an
/// edit must end with the preset it was made to, and a saved session must bring it back.
void checkPresetEdits(Report&, const Options&);

/// The sustain pedal: holds, lets go, strands nothing under random playing, and holds the arp's keys
/// rather than its notes.
void checkSustain(Report&, const Options&);

/// Glide through the processor, turned on by a cord in the matrix.
void checkGlide(Report&, const Options&);
/// Effects reach the output and can be turned off; big chords stay under full scale.
void checkEffects(Report&, const Options&);
/// Clicks as they really come: twice, four times, for part 2, in another ROM, while one is loading.
void checkRomClicks(Report&, const Options&);
/// Not a check: records presets through the whole plugin, for a person to listen to. PROTEUS_RIG_PRESETS
/// is a comma-separated list of names or numbers; one WAV, in the working directory.
void recordClips(Report&, const Options&);

/// A hash of what every sampled preset sounds like with nothing touched, for comparing two builds.
void checkFingerprint(Report&, const Options&);

}  // namespace proteus::rig
