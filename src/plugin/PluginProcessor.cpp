// WHICH PARAMETERS REACH THE ENGINE
// ---------------------------------------------------------------------------------------------
// The parameter contract is frozen and complete; the engine behind it is not. These are wired:
//
//   global_master_volume        smoothed output gain, the spec's minimum as the -inf point
//   global_master_transpose     added at note-on; the sounding note is remembered per key so a
//                               transpose change between key-down and key-up cannot strand a note
//   global_engine_voice_limit   reported to the UI voice readout (the pool itself is fixed at 64)
//   part1_l1..l4_*              the Synth page: every control of every tab edits that one layer of
//                               part 1's preset, as a difference from what the preset stores. Read in
//                               `readPlayerEdits`, and described in ADR 0007. The one exception is
//                               `sample_index`, which nothing reads and no page shows.
//   part1_l1..l4_cordNN_*       the patch-cord matrix, the same way.
//   rt_ampenv_*, rt_filtenv_*   the performance strip's envelope pages: the same edits, but to every
//                               layer of the preset at once.
//   part1_l1_volenv_*, part1_l1_filter_*
//                               also the FALLBACK envelope and filter, for a bank whose layer
//                               parameters did not read and which therefore has nothing to edit.
//
// The `fx_*` parameters are inert: there is no effects bus here yet.
//
// BANK AND PRESET SELECTION have no parameter yet, on purpose: adding one would change the frozen
// contract. Until a browser exists the bank comes from the player's banks folder (the same folder
// the editor already asks for, scanned for a `.exb`) and, at startup only, from the environment:
//
//   PROTEUS_BANK    a .exb, or a directory holding one (searched one level deep, then recursively)
//   PROTEUS_PRESET  preset index within that bank, default 0
//
// With neither set and no folder chosen the plugin loads, validates, passes auval and renders
// silence. That is deliberate: a missing bank is not an error, it is an empty instrument, and it
// is exactly how CI and a fresh install behave.
#include "PluginProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <utility>

#include "proteus/LayerProgram.h"   // envTimeFromRate01
#include "proteus/Lfo.h"            // lfoIndexFromRate, the panel's inverse of the rate curve
#include "proteus/PresetLevels.h"

#include "ParameterLayout.h"
#include "PluginEditor.h"
#include "gui/Widgets.h"

namespace proteus::ui {

namespace {
constexpr const char* kStateRoot    = "ProteusEmuState";
constexpr const char* kBanksRootKey = "banksRoot";
constexpr const char* kPatternKey   = "arpPattern";
constexpr const char* kVersionKey   = "stateVersion";
/// The ROM that was loaded. The folder alone is not enough: with several ROMs in it, reopening a
/// session loaded the first one, and the saved preset numbers and knob positions then belonged to
/// sounds that were not there.
constexpr const char* kRomPathKey   = "romPath";
/// Which preset each of the sixteen parts is pointed at, as a comma-separated list of indices
/// into the loaded bank, -1 for "nothing published".
///
/// NOT PARAMETERS, deliberately. A preset selection is an index into whichever bank happens to be
/// loaded, so as an automatable parameter it would mean a different patch in every ROM and the
/// host would record nonsense. It travels here, beside the banks folder and the arp pattern,
/// which are the same kind of thing. A missing property leaves every part where the bank load
/// put it, so an older session still loads (docs/11: a session that will not reload is a set that
/// does not happen).
constexpr const char* kPartPresetsKey = "partPresets";

/// How long the master gain takes to reach a new value. Short enough to feel immediate on a
/// fader, long enough that a jumped automation value is a ramp rather than an edge.
constexpr double kGainRampSeconds = 0.02;

/// Finds the bank to load under a file or directory. LOADER THREAD ONLY: this walks the file
/// system, which must never happen on the audio thread and must not block the message thread
/// either (docs/11: "nothing that blocks the UI thread waiting for IO").
///
/// The editor asks the player for "the folder holding syx/ and exb/", so `exb/` is searched first;
/// PROTEUS_BANK usually names one bank's own directory, which is the second case. The result is
/// sorted, so the same folder always yields the same bank — docs/11 section 4 asks for no
/// dependence on load order, and "whichever the file system listed first" is exactly that.
juce::File resolveBankFile(const juce::File& fileOrDir)
{
    if (fileOrDir == juce::File{}) return {};
    if (fileOrDir.existsAsFile())
        return fileOrDir.hasFileExtension("exb") ? fileOrDir : juce::File{};
    if (!fileOrDir.isDirectory()) return {};

    for (const juce::File& root : { fileOrDir.getChildFile("exb"), fileOrDir }) {
        if (!root.isDirectory()) continue;
        for (const bool recursive : { false, true }) {
            auto found = root.findChildFiles(juce::File::findFiles, recursive, "*.exb");
            if (found.isEmpty()) continue;
            std::sort(found.begin(), found.end(), [](const juce::File& a, const juce::File& b) {
                return a.getFullPathName() < b.getFullPathName();
            });
            return found.getFirst();
        }
    }
    return {};
}

/// Rows of `params::kLayerSpecs`. The envelopes' and LFOs' controls follow each of these in order.
constexpr std::size_t kFilterType = params::layerSpecIndex("filter", "type");
constexpr std::size_t kFilterFreq = params::layerSpecIndex("filter", "freq");
constexpr std::size_t kFilterQ    = params::layerSpecIndex("filter", "q");
constexpr std::size_t kVolAttack  = params::layerSpecIndex("volenv", "attack");
constexpr std::size_t kFilAttack  = params::layerSpecIndex("filtenv", "attack");
constexpr std::size_t kFilAmount  = params::layerSpecIndex("filtenv", "amount");
constexpr std::size_t kAuxAttack  = params::layerSpecIndex("auxenv", "attack");
constexpr std::size_t kAuxAmount  = params::layerSpecIndex("auxenv", "amount");
constexpr std::size_t kCoarse     = params::layerSpecIndex("sample", "coarse");
constexpr std::size_t kFine       = params::layerSpecIndex("sample", "fine");
constexpr std::size_t kStartDelay = params::layerSpecIndex("sample", "delay");
constexpr std::size_t kLevel      = params::layerSpecIndex("layer", "level");
constexpr std::size_t kPan        = params::layerSpecIndex("layer", "pan");
constexpr std::size_t kEnable     = params::layerSpecIndex("layer", "enable");
constexpr std::size_t kLfo1Rate   = params::layerSpecIndex("lfo1", "rate");
constexpr std::size_t kLfo2Rate   = params::layerSpecIndex("lfo2", "rate");
static_assert(params::layerSpecIndex("volenv", "release") == kVolAttack + 4
              && params::layerSpecIndex("filtenv", "release") == kFilAttack + 4
              && params::layerSpecIndex("auxenv", "release") == kAuxAttack + 4
              && params::layerSpecIndex("lfo1", "variation") == kLfo1Rate + 3
              && params::layerSpecIndex("lfo2", "variation") == kLfo2Rate + 3);

int presetIndexFromEnvironment()
{
    const char* env = std::getenv("PROTEUS_PRESET");
    if (env == nullptr || *env == '\0') return 0;
    const int n = std::atoi(env);
    return n > 0 ? n : 0;
}
}  // namespace

ProteusEmuProcessor::ProteusEmuProcessor()
    : AudioProcessor(BusesProperties()
                         .withOutput("Main",  juce::AudioChannelSet::stereo(), true)
                         .withOutput("Sub 1", juce::AudioChannelSet::stereo(), false)
                         .withOutput("Sub 2", juce::AudioChannelSet::stereo(), false)),
      apvts(*this, nullptr, "params", buildParameterLayout())
{
    editPattern = makeDefaultPattern();

    viewState.setProperty("page", 0, nullptr);
    viewState.setProperty("layer", 0, nullptr);
    viewState.setProperty("step", 0, nullptr);
    viewState.setProperty("stepPage", 0, nullptr);
    viewState.setProperty("arpField", 0, nullptr);

    for (auto& p : partPreset) p.store(-1, std::memory_order_relaxed);
    partPicks.fill(-1);
    lastChannel.fill(-1);
    for (auto& part : sounding) part.fill(kNotSounding);

    // Parameter pointers are resolved once, here. `getRawParameterValue` hashes a string, which
    // has no business on the audio thread; the pointers it returns are stable for the life of the
    // APVTS and the floats behind them are lock-free atomics.
    const auto raw = [this](const juce::String& id) { return apvts.getRawParameterValue(id); };
    engineParams.masterVolume    = raw(scopeParamId(params::Scope::Global, "master", "volume"));
    engineParams.masterTranspose = raw(scopeParamId(params::Scope::Global, "master", "transpose"));
    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) {
        engineParams.macro[m]   = raw(scopeParamId(params::Scope::Macro, "knob", "value", m + 1));
        engineParams.macroCc[m] = raw(scopeParamId(params::Scope::Macro, "knob", "cc",    m + 1));
        macroCcInbox[m].store(-1.0f, std::memory_order_relaxed);
    }
    engineParams.voiceLimit      = raw(scopeParamId(params::Scope::Global, "engine", "voice_limit"));
    engineParams.engineMode      = raw(scopeParamId(params::Scope::Global, "engine", "mode"));
    engineParams.volAttack       = raw(layerParamId(1, 1, "volenv", "attack"));
    engineParams.volHold         = raw(layerParamId(1, 1, "volenv", "hold"));
    engineParams.volDecay        = raw(layerParamId(1, 1, "volenv", "decay"));
    engineParams.volSustain      = raw(layerParamId(1, 1, "volenv", "sustain"));
    engineParams.volRelease      = raw(layerParamId(1, 1, "volenv", "release"));
    engineParams.filterType      = raw(layerParamId(1, 1, "filter", "type"));
    engineParams.filterFreq      = raw(layerParamId(1, 1, "filter", "freq"));
    engineParams.filterQ         = raw(layerParamId(1, 1, "filter", "q"));
    for (int layer = 1; layer <= params::kNumLayers; ++layer) {
        auto& slots = layerParam[static_cast<std::size_t>(layer - 1)];
        for (std::size_t i = 0; i < params::kNumLayerSpecs; ++i)
            slots.control[i] = raw(juce::String(params::makeId(params::kLayerSpecs[i], 1, layer)));
        for (int cord = 1; cord <= params::kNumCords; ++cord)
            for (std::size_t i = 0; i < params::kNumCordSpecs; ++i)
                slots.cord[static_cast<std::size_t>(cord - 1)][i] =
                    raw(juce::String(params::makeId(params::kCordSpecs[i], 1, layer, cord)));
    }
    for (std::size_t i = 0; i < params::kNumPerformanceSpecs; ++i)
        performanceParam[i] = raw(juce::String(params::makeId(params::kPerformanceSpecs[i])));

    arpParams.mode        = raw(scopeParamId(params::Scope::Seq, "arp",  "mode"));
    arpParams.octaveRange = raw(scopeParamId(params::Scope::Seq, "arp",  "octave_range"));
    arpParams.resolution  = raw(scopeParamId(params::Scope::Seq, "arp",  "resolution"));
    arpParams.gate        = raw(scopeParamId(params::Scope::Seq, "feel", "gate"));
    arpParams.swing       = raw(scopeParamId(params::Scope::Seq, "feel", "swing"));
    arpParams.hold        = raw(scopeParamId(params::Scope::Seq, "feel", "hold"));
    arpParams.syncSource  = raw(scopeParamId(params::Scope::Seq, "sync", "source"));
    arpParams.tempo       = raw(scopeParamId(params::Scope::Seq, "sync", "tempo"));
    arpParams.midiChannel = raw(scopeParamId(params::Scope::Seq, "sync", "midi_channel"));
    arpParams.route       = raw(scopeParamId(params::Scope::Seq, "sync", "route"));

    // The sixteen parts' mixer strips and gates. `partParamId` is 1-based, as the ids are.
    for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part) {
        auto& pp = partParams[static_cast<std::size_t>(part)];
        const int n = part + 1;
        pp.level     = raw(partParamId(n, "mix",   "level"));
        pp.pan       = raw(partParamId(n, "mix",   "pan"));
        pp.mute      = raw(partParamId(n, "mix",   "mute"));
        pp.solo      = raw(partParamId(n, "setup", "solo"));
        pp.transpose = raw(partParamId(n, "setup", "transpose"));
        pp.keyLow    = raw(partParamId(n, "setup", "key_low"));
        pp.keyHigh   = raw(partParamId(n, "setup", "key_high"));
        pp.velLow    = raw(partParamId(n, "setup", "vel_low"));
        pp.velHigh   = raw(partParamId(n, "setup", "vel_high"));
        pp.output    = raw(partParamId(n, "mix",   "output"));
        pp.sendA     = raw(partParamId(n, "mix",   "send"));
        pp.sendB     = raw(partParamId(n, "mix",   "send_b"));
        pp.channel   = raw(partParamId(n, "setup", "channel"));
        pendingPartPreset[static_cast<std::size_t>(part)].store(-1, std::memory_order_relaxed);
    }

    // The channel map, before the first block rather than inside it: `handleMidi` reads it and a
    // note arriving in block one must not be dropped because nothing had built it yet.
    for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
        channelParts[static_cast<std::size_t>(part)] =
            static_cast<std::uint16_t>(1u << static_cast<unsigned>(part));

    // Read from the contract rather than written here as a literal, so the bottom of the fader is
    // silence even if the spec's minimum moves.
    if (const auto* spec = params::findSpec(params::kGlobalSpecs, params::kNumGlobalSpecs,
                                            "master", "volume"))
        masterVolumeFloorDb = spec->minValue;

    for (std::size_t i = 0; i < params::kNumFxSpecs; ++i)
        fxParams[i] = raw(scopeParamId(params::Scope::Fx, params::kFxSpecs[i].section, params::kFxSpecs[i].control));

    masterGain.setCurrentAndTargetValue(currentMasterGain());

    loaderThread = std::thread([this] { loaderThreadMain(); });

    // The default pattern has to reach the player the same way every later one does, and the
    // timer has to be running before anything can need a retry.
    publishPattern();
    startTimerHz(20);

    // Startup-only environment override. A shipped build must not have a path to anybody's E-MU
    // data compiled into it, and there is no bank parameter to persist one in, so this is how a
    // test harness, auval and the reference renders name a bank.
    if (const char* env = std::getenv("PROTEUS_BANK"); env != nullptr && *env != '\0') {
        const juce::File named{ juce::String::fromUTF8(env) };
        bankNamedByEnvironment = true;
        requestBankLoad(named, presetIndexFromEnvironment());

        // AND SCAN FOR ARP PATTERNS, which this did not do. `exb/` holds the voice engine's
        // banks and `syx/` holds the arp dumps, and only `setBanksRoot` -- the LOAD BANK button's
        // path -- ever looked at the second. So a session started from PROTEUS_BANK got a bank
        // with no patterns at all, and the arp then had nothing to play: the toggle appeared
        // dead, and every "arp:" preset, which is written to be arpeggiated, just held one note.
        // That is reported as "the arp doesn't work" and "the arp presets play a sine", and it
        // was one missing scan.
        //
        // Walk up from whatever was named -- a .exb, its ROM folder, or `exb/` itself -- until a
        // folder holding `syx/` is found, and scan that. Nothing happens if there is none.
        // SCAN ONLY. `setBanksRoot` also calls `requestBankLoad` on the folder, which fired a
        // SECOND load straight over the one two lines above -- so naming a .exb loaded it and
        // then immediately replaced it with whatever the folder walk found. That is why the
        // preset tree emptied. The arp library is all that is wanted here.
        juce::File root = named.isDirectory() ? named : named.getParentDirectory();
        for (int up = 0; up < 4 && root.exists(); ++up) {
            if (root.getChildFile("syx").isDirectory()) { arpLibrary.beginScan(root); break; }
            root = root.getParentDirectory();
        }
    }
}

ProteusEmuProcessor::~ProteusEmuProcessor()
{
    stopTimer();
    {
        const std::lock_guard<std::mutex> lock(loaderMutex);
        loaderQuit = true;
    }
    loaderStop.store(true, std::memory_order_release);      // a measurement under way returns at once
    loaderCv.notify_one();
    // Joined here, never on the audio thread. By the time the destructor runs the host has stopped
    // calling processBlock, so every bank a voice could point into is safe to release.
    if (loaderThread.joinable()) loaderThread.join();
    stopLevels();
    reclaimRetiredBanks(true);
}

ArpPattern ProteusEmuProcessor::makeDefaultPattern()
{
    // A plain rising octave arpeggio: eight steps of 0, +3, +7, +12 and back down, eighth notes,
    // played velocity. It is a pattern a player can hear immediately and recognise as working,
    // and every field in it is legal: key offsets inside -48..+48, DUR 7 (an eighth), RPT 1,
    // VEL 0 meaning "use the played velocity", and an End step to set the length.
    ArpPattern p{};
    std::memset(p.name, 0, sizeof(p.name));
    std::strncpy(p.name, "Init Arp", kArpNameChars);
    p.slot = 0;
    p.bankId = 0;
    p.deviceId = 0;

    constexpr std::int8_t offsets[] = { 0, 3, 7, 12, 7, 3, 0, -12 };
    constexpr int count = static_cast<int>(sizeof(offsets) / sizeof(offsets[0]));

    for (int i = 0; i < count; ++i)
        p.steps[i] = ArpStep{ offsets[i], 0, 7, 1 };

    p.steps[count] = ArpStep{ kArpKeyEnd, 0, 7, 1 };

    // Everything past End still has to be a valid record, because the player can walk into it and
    // the editor draws it dimmed rather than hiding it.
    for (int i = count + 1; i < static_cast<int>(kArpMaxSteps); ++i)
        p.steps[i] = ArpStep{ kArpKeyEnd, 0, 7, 1 };

    p.length = static_cast<std::uint8_t>(count);
    p.declaredLength = static_cast<std::uint16_t>(count);
    return p;
}

bool ProteusEmuProcessor::isBusesLayoutSupported(const BusesLayout& layout) const
{
    // The hardware's three programmable stereo pairs -- Main, Sub 1, Sub 2 (ADR 0004). Main is
    // stereo or mono and always on; each Sub is stereo or disabled.
    //
    // ADR 0004 is explicit that the full layout must not be forced on anyone: "it never forces a
    // 17-bus setup on someone who only wants to play". So the Subs ship DISABLED, a host that
    // offers plain stereo is accepted unchanged, and in that case every part folds into Main
    // whatever its output assignment. Generic Raspberry Pi support is a shipping target and some
    // LV2 hosts are awkward about multi-bus plugins.
    const auto& out = layout.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono())
        return false;

    for (int b = 1; b < proteus::VoiceEngine::kNumBuses; ++b) {
        if (b >= layout.outputBuses.size()) continue;
        const auto& sub = layout.outputBuses.getReference(b);
        if (sub != juce::AudioChannelSet::stereo() && !sub.isDisabled())
            return false;
    }
    return layout.getMainInputChannels() == 0;
}

void ProteusEmuProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    engine.prepare(sampleRate);

    arpSink.owner = this;
    arpPlayer.prepare(sampleRate);

    // Settings are built from the page's own parameters once per block in `runArp`, not pinned
    // here. Pinning them was why every control on the Arp page did nothing.
    arpPlayer.reset();
    // `prepare` clears the player's buffers, so the current pattern has to be published again
    // or the first note after a sample-rate change arpeggiates nothing.
    publishPattern();
    // 512 events is well past what a pattern can emit in one block, and reserving here means the
    // swap in runArp never allocates on the audio thread.
    arpScratch.ensureSize(512 * 4);
    // docs/11 section 3: a sample-rate or buffer-size change mid-session must not leave a voice
    // behind at the old rate.
    engine.allNotesOff();
    for (auto& part : sounding) part.fill(kNotSounding);
    arpPedalDown = false;
    arpKeysOnPedal.fill(false);
    lastEnvRates.fill(-1.0f);   // forces the envelope to be rebuilt on the first block
    lastFilterType = -1;     // ...and the filter type to be pushed again at the new rate

    // The second channel a mono host does not give us. Sized here, on the message thread, and
    // never resized on the audio thread.
    scratchRight.setSize(1, juce::jmax(samplesPerBlock, 512), false, false, true);
    sendBuffer.setSize(4, scratchRight.getNumSamples(), false, false, true);
    effects.prepare(sampleRate, scratchRight.getNumSamples());
    for (auto& l : limiters) l.prepare(sampleRate);

    masterGain.reset(sampleRate, kGainRampSeconds);
    masterGain.setCurrentAndTargetValue(currentMasterGain());

    // The host is not calling processBlock across this call, so nothing can still be INSIDE a
    // retired bank -- but a part's selection can still NAME one, and does when a bank swap is in
    // flight. `reclaimRetiredBanks` keeps those; see the note on `force` there.
    reclaimRetiredBanks(true);

    telemetry.reset();
    telemetry.voiceLimit.store(latchedVoiceLimit(), std::memory_order_relaxed);
}

void ProteusEmuProcessor::releaseResources()
{
    engine.allNotesOff();
    effects.reset();
    for (auto& part : sounding) part.fill(kNotSounding);
    reclaimRetiredBanks(true);
    telemetry.reset();
}

float ProteusEmuProcessor::currentMasterGain() const noexcept
{
    // THE INSTRUMENT'S OUTPUT LEVEL, AND ONLY THAT. `part1_mix_level` used to be summed in here
    // as well, back when nothing read `PartState` and a knob on the top bar was the only way the
    // patch's own fader could reach anything. It is read now -- `latchParameters` pushes all
    // sixteen strips into the engine and `VoiceEngine::noteOn` spends `PartState::volume` as a
    // note-on gain -- so leaving it here applied it twice, and two things followed, both of them
    // wrong on a sixteen-part instrument:
    //
    //   * part 1's fader moved in DOUBLE dB. Measured by `multitimbral-parts`: -12 dB on the
    //     strip came out at 0.063 of unity, which is 0.251 squared, where every other part's
    //     fader came out at 0.251 as the contract says.
    //   * it attenuated THE WHOLE OUTPUT. Pulling part 1 down pulled parts 2-16 down with it,
    //     so the mixer could not be used to balance anything -- the one thing a mixer is for.
    //
    // The engine is the right place and the only place. The top bar's knob is unchanged; it now
    // moves part 1's strip and nothing else, which is what its own label claims.
    if (engineParams.masterVolume == nullptr) return 1.0f;
    return juce::Decibels::decibelsToGain(kHeadroomDb)
         * juce::Decibels::decibelsToGain(
               engineParams.masterVolume->load(std::memory_order_relaxed), masterVolumeFloorDb);
}

int ProteusEmuProcessor::latchedVoiceLimit() const noexcept
{
    if (engineParams.voiceLimit == nullptr) return proteus::VoiceEngine::kMaxVoices;
    return static_cast<int>(std::lround(engineParams.voiceLimit->load(std::memory_order_relaxed)));
}

void ProteusEmuProcessor::latchParameters() noexcept
{
    const auto readInt = [](std::atomic<float>* p, int fallback) {
        return p != nullptr ? static_cast<int>(std::lround(p->load(std::memory_order_relaxed)))
                            : fallback;
    };

    transposeSemitones = readInt(engineParams.masterTranspose, 0);

    // THE MACRO KNOBS, once a block, on the audio thread. Pushed every block rather than on
    // change: six floats is nothing beside rendering, and change detection is one more piece of
    // state that can go stale -- the same reasoning as the part mixer below. Because they land in
    // the modulation matrix's per-block update, turning one moves a note that is already
    // sounding, which is what a macro has to do to be worth having.
    // WHERE THE KNOBS POINT, before what they are set to -- a scope change rewrites every row, so
    // it has to land before this block's values or the knobs would reach the old part for a block.
    // ADR 0006: Classic aims them at the selected part, as the XL-7 does ("The Quick Edit knobs
    // are only active on the Basic Channel"); Modern aims them at all sixteen, which the hardware
    // cannot do at all because its knobs work by sending a controller on one channel.
    engine.setMacroScope(isModernMode() ? -1
                                        : static_cast<int>(macroScopePart.load(
                                              std::memory_order_relaxed)));

    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m)
        engine.setMacro(m, engineParams.macro[m] != nullptr
                               ? engineParams.macro[m]->load(std::memory_order_relaxed)
                               : 64.0f);

    // The per-part mixer and gates, pushed into the engine every block. Written here and not from
    // the message thread on purpose: `latchParameters` runs on the AUDIO thread, which is the only
    // thread that reads `PartState` in noteOn(), so there is no race to synchronise and no lock to
    // take. Sixteen 48-byte copies is nothing next to rendering, so there is no change detection
    // either -- one less piece of state that can go stale.
    const auto readFloat = [](std::atomic<float>* p, float fallback) {
        return p != nullptr ? p->load(std::memory_order_relaxed) : fallback;
    };
    const auto readBool = [](std::atomic<float>* p) {
        return p != nullptr && p->load(std::memory_order_relaxed) >= 0.5f;
    };
    // THE INPUT CHANNEL MAP, rebuilt here beside the mixer because it is read by `handleMidi`
    // on this same thread and because `setup/channel` is `Latch::Block` -- once a block is
    // exactly its contract. Sixteen reads and sixteen ors; there is nothing to cache.
    channelParts.fill(0);

    for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part) {
        const auto& pp = partParams[static_cast<std::size_t>(part)];

        // 0 is Off and claims no channel at all; 1..16 is the channel, so the choice INDEX is
        // the channel number. Defaults to the part number (see ParameterLayout.cpp), which is
        // what makes the out-of-the-box map "part N answers channel N" with nothing configured.
        const int channel = juce::jlimit(0, 16, readInt(pp.channel, part + 1));
        // A part that has just changed channel will never hear its keys or its pedal come up.
        if (channel != lastChannel[static_cast<std::size_t>(part)]) {
            if (lastChannel[static_cast<std::size_t>(part)] >= 0) releasePart(part);
            lastChannel[static_cast<std::size_t>(part)] = channel;
        }
        if (channel > 0)
            channelParts[static_cast<std::size_t>(channel - 1)] |=
                static_cast<std::uint16_t>(1u << static_cast<unsigned>(part));

        proteus::VoiceEngine::PartState ps{};
        // Level is dB in the contract and a linear gain in the engine. -60 dB is the contract's
        // floor and it means silent, not 0.001: a fader at the bottom must actually be off.
        const float levelDb = readFloat(pp.level, 0.0f);
        ps.volume    = levelDb <= -60.0f ? 0.0f : juce::Decibels::decibelsToGain(levelDb);
        ps.pan       = readFloat(pp.pan, 0.0f);
        ps.mute      = readBool(pp.mute);
        ps.solo      = readBool(pp.solo);
        ps.transpose = readInt(pp.transpose, 0);
        ps.keyLow    = static_cast<std::uint8_t>(juce::jlimit(0, 127, readInt(pp.keyLow, 0)));
        ps.keyHigh   = static_cast<std::uint8_t>(juce::jlimit(0, 127, readInt(pp.keyHigh, 127)));
        ps.velLow    = static_cast<std::uint8_t>(juce::jlimit(1, 127, readInt(pp.velLow, 1)));
        ps.velHigh   = static_cast<std::uint8_t>(juce::jlimit(1, 127, readInt(pp.velHigh, 127)));
        ps.outputBus = static_cast<std::uint8_t>(
            juce::jlimit(0, proteus::VoiceEngine::kNumBuses - 1, readInt(pp.output, 0)));
        ps.fxaSend   = readFloat(pp.sendA, proteus::VoiceEngine::kNeutralSendA);
        ps.fxbSend   = readFloat(pp.sendB, proteus::VoiceEngine::kNeutralSendB);
        engine.setPart(part, ps);
    }

    // Rebuilt only when a rate actually moves: `envTimeFromRate01` is a pow() per stage, and there
    // is no reason to pay for four of them on every block of a set that never touches them.
    //
    // THESE FOUR RATES ARE NORMALISED FLOATS, NOT INTEGERS. ADR 0003 moved `volenv`
    // attack/hold/decay/release to `Type::Float` 0..1 because no integer range holds 36.8% of the
    // factory rates (`ParameterIds.h`, and `docs/adr/0003`). Reading them with `readInt` -- which
    // is `std::lround` -- collapsed every one of them to 0 or 1 out of an effective 0..127, so the
    // stock envelope had a zero-second release: every note ended on a hard edge and clicked. The
    // 0..1 overload has existed in `LayerProgram.h` the whole time and is pinned by
    // `test_mod_matrix.cpp` against the integer table at rate 64. Sustain is the exception: it is
    // a LEVEL and `Type::Int` 0..127, so it still reads as an integer, below.
    //
    // With a preset loaded these are layer 1's UNTOUCHED values: what the player does to an envelope
    // reaches each layer as its own edit, and must not reach a neighbour that falls back to this one.
    std::array<float, 5> rates{ { readFloat(engineParams.volAttack, 0.0f),
                                 readFloat(engineParams.volHold, 0.0f),
                                 readFloat(engineParams.volDecay, 0.503937f),
                                 static_cast<float>(readInt(engineParams.volSustain, 127)),
                                 readFloat(engineParams.volRelease, 0.251969f) } };
    if (editsValid.load(std::memory_order_acquire))
        for (std::size_t k = 0; k < rates.size(); ++k)
            rates[k] = layerBaseline[0].control[kVolAttack + k].load(std::memory_order_relaxed);
    if (rates != lastEnvRates) {
        lastEnvRates = rates;
        // Safe to write here and nowhere else: the engine reads this shape in noteOn(), on this
        // same thread, so the write below is ordered against every read of it. Writing it from the
        // message thread would be a race, which is what `setDefaultEnvelope`'s own comment warns
        // about.
        engine.setDefaultEnvelope(proteus::EnvShape::ahdsr(
            proteus::envTimeFromRate01(rates[0]),
            proteus::envTimeFromRate01(rates[1]),
            proteus::envTimeFromRate01(rates[2]),
            rates[3] / 127.0f,
            proteus::envTimeFromRate01(rates[4])));
    }

    // --- the filter -------------------------------------------------------------------------
    //
    // THE TYPE IS A CHOICE INDEX, AND THAT IS ALL IT IS. The parameter is a 0..49 choice over
    // `FilterTypeNames.h`, whose order is docs/07's order, which is also how `proteus::
    // filterModel()` numbers the types from 1. So the index maps to a model by +1 and by nothing
    // else. 16 of the 50 have designed frames and filter; the other 34 are data-only entries and
    // play as exact pass-through, which is already their behaviour inside the filter and is not
    // special-cased here.
    //
    // THIS IS THE FALLBACK FILTER, heard only on a layer whose parameters did not read. A preset's
    // layers play their own, and what the player changes about them is worked out below.
    //
    // Type and Q walk 16 groups, so the type is pushed only when it moves. Q does not need the
    // same treatment — it is latched per voice at note-on and a store per group is four stores —
    // and Freq must be pushed every block, because it is the live axis.
    const int typeIndex = readInt(engineParams.filterType, 0);
    if (typeIndex != lastFilterType) {
        lastFilterType = typeIndex;
        engine.setFilterType(typeIndex + 1);
    }
    if (engineParams.filterQ != nullptr) {
        // Raw 0..127, as the hardware encodes it, normalised for the engine's 0..1 axis.
        engine.setFilterQ01(engineParams.filterQ->load(std::memory_order_relaxed) / 127.0f);
    }
    if (engineParams.filterFreq != nullptr) {
        // Raw 0..255. THE MORPH AXIS: one control driving both the morph position and the
        // frequency shift, per model (docs/05). Per block, never per sample — the filter
        // recomputes coefficients once per 32-sample control block and ramps between them.
        engine.setFilterFreq01(engineParams.filterFreq->load(std::memory_order_relaxed) / 255.0f);
    }

    // --- the player's edits to the loaded preset --------------------------------------------
    const std::uint32_t generation = editGeneration.load(std::memory_order_acquire);
    if (generation != seenEditGeneration) {
        seenEditGeneration = generation;
        engine.beginPlayerEdits();
    }
    if (editPublishers.load(std::memory_order_acquire) == 0) {
        const proteus::PlayerEdits edits = readPlayerEdits();
        // Read again: a preset change that began while the knobs were being read makes them a mixture.
        std::atomic_thread_fence(std::memory_order_acquire);
        if (editPublishers.load(std::memory_order_relaxed) == 0
            && editGeneration.load(std::memory_order_relaxed) == generation)
            engine.setPlayerEdits(edits);
    }
}

proteus::PlayerEdits ProteusEmuProcessor::readPlayerEdits() const noexcept
{
    proteus::PlayerEdits out;
    const auto perf = [this](std::size_t i, float range) {
        return performanceParam[i] != nullptr
                   ? performanceParam[i]->load(std::memory_order_relaxed) / range : 0.0f;
    };
    for (std::size_t k = 0; k < 5; ++k) {
        out.all.env[0][k] = perf(k, 127.0f);
        out.all.env[1][k] = perf(5 + k, 127.0f);
    }
    out.all.filterEnvAmount = perf(10, 100.0f);

    if (!editsValid.load(std::memory_order_acquire)) return out;

    for (std::size_t n = 0; n < layerParam.size(); ++n) {
        const auto& now  = layerParam[n];
        const auto& base = layerBaseline[n];
        proteus::LayerEdits& e = out.layer[n];

        // A host's round trip through text or 0..1 is not an edit: a switch or a whole number has to
        // land on a different one, and a continuous control has to move by more than a 500th.
        const auto value = [&](std::size_t i) { return now.control[i]->load(std::memory_order_relaxed); };
        const auto moved = [&](std::size_t i) {
            const auto& spec = params::kLayerSpecs[i];
            const float d = value(i) - base.control[i].load(std::memory_order_relaxed);
            const float least = spec.type == params::Type::Float
                                    ? 0.002f * (spec.maxValue - spec.minValue) : 0.5f;
            return std::fabs(d) < least ? 0.0f : d;
        };
        const auto index = [&](std::size_t i) { return static_cast<int>(std::lround(value(i))); };

        if (moved(kFilterType) != 0.0f) e.filterType = index(kFilterType) + 1;
        e.filterFreq01 = moved(kFilterFreq) / 255.0f;
        e.filterQ01    = moved(kFilterQ) / 127.0f;
        for (std::size_t k = 0; k < 5; ++k) {
            const float range = k == 3 ? 127.0f : 1.0f;     // sustain is a 0..127 level
            e.env[0][k] = moved(kVolAttack + k) / range;
            e.env[1][k] = moved(kFilAttack + k) / range;
            e.env[2][k] = moved(kAuxAttack + k) / range;
        }
        e.filterEnvAmount = moved(kFilAmount) / 100.0f;
        e.auxEnvAmount    = moved(kAuxAmount) / 100.0f;

        e.coarseSemis       = moved(kCoarse);
        e.fineCents         = moved(kFine);
        e.startDelaySeconds = moved(kStartDelay) * 0.001f;
        if (moved(kLevel) != 0.0f) {
            // The MIDI volume law, 40 log10: half way down is -12 dB. Level starts at 127, "as
            // stored", so it only ever turns a layer down.
            const float v = value(kLevel) / 127.0f;
            e.gain = v * v;
        }
        e.pan = moved(kPan);
        if (moved(kEnable) != 0.0f) e.enable = value(kEnable) >= 0.5f ? 1 : -1;

        for (std::size_t n2 = 0; n2 < 2; ++n2) {
            const std::size_t at = n2 == 0 ? kLfo1Rate : kLfo2Rate;      // rate, shape, delay, variation
            auto& l = e.lfo[n2];
            l.rateIndex = moved(at);
            if (moved(at + 1) != 0.0f) l.shape = proteus::lfoShapeForChoice(index(at + 1));
            if (moved(at + 2) != 0.0f)
                l.delaySeconds = proteus::lfoDelayFromIndex(value(at + 2))
                               - proteus::lfoDelayFromIndex(base.control[at + 2].load(std::memory_order_relaxed));
            l.variation = moved(at + 3) / 127.0f;
        }

        for (std::size_t c = 0; c < now.cord.size(); ++c) {
            const auto cur  = [&](std::size_t i) { return now.cord[c][i]->load(std::memory_order_relaxed); };
            const auto diff = [&](std::size_t i) {
                const float d = cur(i) - base.cord[c][i].load(std::memory_order_relaxed);
                return std::fabs(d) < 0.5f ? 0.0f : d;
            };
            proteus::CordEdit& cord = e.cord[c];
            if (diff(0) != 0.0f) cord.source = static_cast<std::int8_t>(std::lround(cur(0)));
            if (diff(1) != 0.0f) cord.dest   = static_cast<std::int8_t>(std::lround(cur(1)));
            cord.amount01 = diff(2) / proteus::kCordAmountFullScale;
            e.anyCord = e.anyCord || cord != proteus::CordEdit{};
        }
    }
    return out;
}

bool ProteusEmuProcessor::anyCordUses(int layer1Based,
                                      std::initializer_list<proteus::ModSource> sources) const noexcept
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    if (layer1Based < 1 || layer1Based > params::kNumLayers) return false;
    for (const auto& cord : layerParam[static_cast<std::size_t>(layer1Based - 1)].cord) {
        const auto src = static_cast<proteus::ModSource>(std::lround(cord[0]->load(std::memory_order_relaxed)));
        if (cord[1]->load(std::memory_order_relaxed) < 0.5f) continue;    // no destination
        for (const auto s : sources) if (s == src) return true;
    }
    return false;
}

void ProteusEmuProcessor::handleMidi(const std::uint8_t* data, int numBytes) noexcept
{
    if (data == nullptr || numBytes < 1) return;

    // WHICH PARTS ANSWER THIS CHANNEL, which used to be a cast and is now a lookup.
    //
    // This read `part = data[0] & 0x0F` -- channel N is part N, unconditionally -- which left
    // `part<N>_setup_channel` in the frozen contract with nothing reading it. Two consequences
    // for a player, both of them "the control does nothing": a part set to Off still answered its
    // channel, and two parts could never be stacked on one channel, so playing a drum kit and a
    // lead from one keyboard was unreachable however the parameters were set (ADR 0005 §2).
    //
    // The DEFAULTS are unchanged. Every part defaults to its own number, so the map this builds
    // on a fresh instance is exactly the identity the cast used to be.
    const int channel = data[0] & 0x0Fu;
    const std::uint16_t listeners = channelParts[static_cast<std::size_t>(channel)];
    if (listeners == 0) return;   // a channel no part has claimed: Off means Off

    for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
        if ((listeners & static_cast<std::uint16_t>(1u << static_cast<unsigned>(part))) != 0)
            handleMidiForPart(part, data, numBytes);
}

void ProteusEmuProcessor::handleMidiForPart(int part, const std::uint8_t* data,
                                            int numBytes) noexcept
{
    const std::uint8_t status = static_cast<std::uint8_t>(data[0] & 0xF0u);

    switch (status) {
        case 0x90: {  // note on
            if (numBytes < 3) return;
            const int played   = data[1] & 0x7F;
            const int velocity = data[2] & 0x7F;
            if (velocity == 0) { releaseKey(part, played); return; }   // running-status note-off

            const auto key = static_cast<std::size_t>(played);
            // Master Transpose is the PLAYER's global shift and is latched here; the part's own
            // transpose is applied inside the engine, and the two compose. The engine re-applies
            // the part's shift on note-off, so passing the same `sounded` back is symmetrical.
            const int sounded = juce::jlimit(0, 127, played + transposeSemitones);

            // A second note-on for a key that is already down (a host repeating, or a transpose
            // that moved between the two) must not orphan the first: release it, or its key-up
            // arrives for a note number we are no longer tracking and the note sticks.
            if (sounding[part][key] != kNotSounding
                && sounding[part][key] != static_cast<std::uint8_t>(sounded))
                engine.noteOff(part, sounding[part][key]);

            sounding[part][key] = static_cast<std::uint8_t>(sounded);
            engine.noteOn(part, static_cast<std::uint8_t>(sounded),
                          static_cast<std::uint8_t>(velocity));
            return;
        }

        case 0x80:    // note off
            if (numBytes < 3) return;
            releaseKey(part, data[1] & 0x7F);
            return;

        case 0xB0: {  // control change
            if (numBytes < 3) return;
            switch (data[1] & 0x7F) {
                case 1: {  // mod wheel: a cord source, and most presets patch it to vibrato
                    auto c = engine.partControllers(part);
                    c.modWheel = static_cast<float>(data[2] & 0x7F) / 127.0f;
                    engine.setPartControllers(part, c);
                    return;
                }
                case 4: case 7: case 10: {
                    auto c = engine.partControllers(part);
                    const float v = static_cast<float>(data[2] & 0x7F) / 127.0f;
                    (data[1] == 4 ? c.pedal : data[1] == 7 ? c.volume : c.pan) = v;
                    engine.setPartControllers(part, c);
                    return;
                }
                case 64: case 65: case 66: {  // foot switches 1 to 3, and 64 is the sustain pedal
                    auto c = engine.partControllers(part);
                    const int n   = (data[1] & 0x7F) - 64;
                    const float v = (data[2] & 0x7F) >= 64 ? 1.0f : 0.0f;
                    if (v > c.foot[n]) c.footFlip[n] = 1.0f - c.footFlip[n];
                    c.foot[n] = v;
                    engine.setPartControllers(part, c);
                    return;
                }
                case 120:  // All Sound Off
                case 121:  // Reset All Controllers
                case 123:  // All Notes Off
                    // docs/11: "MIDI panic: all-notes-off clears every voice ... immediately. A
                    // stuck note is a bug of the same severity as a crash."
                    //
                    // Per CHANNEL, as the MIDI spec has it -- a panic on channel 3 is for part 2
                    // and must not silence a part the player is holding on another channel. The
                    // host-wide panic path (reset(), releaseResources()) still clears everything.
                    engine.allNotesOff(part);
                    sounding[part].fill(kNotSounding);
                    // The effects are shared, so only the one that asks for SILENCE reaches them. A
                    // host sends All Notes Off whenever it stops, and a reverb should ring out then.
                    if ((data[1] & 0x7F) == 120) effects.silence();
                    if ((data[1] & 0x7F) == 121) engine.setPartControllers(part, {});
                    return;
                default:
                    return;
            }
        }

        case 0xE0: {  // pitch wheel, 14 bits, 8192 is the centre
            if (numBytes < 3) return;
            const int v = (data[1] & 0x7F) | ((data[2] & 0x7F) << 7);
            auto c = engine.partControllers(part);
            c.pitchWheel = juce::jlimit(-1.0f, 1.0f, static_cast<float>(v - 8192) / 8191.0f);
            engine.setPartControllers(part, c);
            return;
        }

        case 0xD0: {  // channel pressure
            auto c = engine.partControllers(part);
            c.pressure = numBytes >= 2 ? static_cast<float>(data[1] & 0x7F) / 127.0f : 0.0f;
            engine.setPartControllers(part, c);
            return;
        }

        default:
            return;
    }
}

void ProteusEmuProcessor::releaseKey(int part, int playedNote) noexcept
{
    if (part < 0 || part >= proteus::VoiceEngine::kNumParts) return;
    if (playedNote < 0 || playedNote > 127) return;
    const auto key = static_cast<std::size_t>(playedNote);
    if (sounding[part][key] == kNotSounding) return;
    const auto sounded = sounding[part][key];
    sounding[part][key] = kNotSounding;
    engine.noteOff(part, sounded);
}

void ProteusEmuProcessor::releasePart(int part) noexcept
{
    for (std::uint8_t& slot : sounding[static_cast<std::size_t>(part)]) {
        if (slot == kNotSounding) continue;
        engine.noteOff(part, slot);
        slot = kNotSounding;
    }
    // After the keys, so that what the pedal was holding goes with them.
    auto c = engine.partControllers(part);
    for (float& f : c.foot) f = 0.0f;
    engine.setPartControllers(part, c);
}

void ProteusEmuProcessor::releaseAllPlayedKeys() noexcept
{
    for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part) releasePart(part);
}

void ProteusEmuProcessor::liftArpPedal(int offset) noexcept
{
    arpPedalDown = false;
    for (std::size_t key = 0; key < arpKeysOnPedal.size(); ++key)
        if (arpKeysOnPedal[key]) arpPlayer.noteOff(static_cast<int>(key), offset);
    arpKeysOnPedal.fill(false);
}

void ProteusEmuProcessor::latchEffects() noexcept
{
    // ONE PRESET OWNS THE TWO PROCESSORS, as on the hardware, where a multisetup names it. Part 1 here.
    // Every part decides for itself how much of it is sent to them.
    if (const auto* fx = engine.effectsOf(0)) effects.setSettings(proteus::effectsSettings(*fx));

    const auto v = [this](std::size_t i) {
        return fxParams[i] != nullptr ? fxParams[i]->load(std::memory_order_relaxed)
                                      : params::kFxSpecs[i].defaultValue;
    };
    proteus::EffectsAdjust a;      // in the order of `kFxSpecs`
    a.reverbMix = v(0);  a.reverbTime = v(1);  a.reverbDamping = v(2);   a.reverbPredelay = v(3);
    a.delayMix  = v(4);  a.delayTime  = v(5);  a.delayFeedback = v(6);   a.delayHfDamp    = v(7);
    a.chorusMix = v(8);  a.chorusRate = v(9);  a.chorusDepth   = v(10);  a.chorusFeedback = v(11);
    effects.setAdjust(a);
}

void ProteusEmuProcessor::renderSpan(float* const* left, float* const* right, int buses, int count) noexcept
{
    // Sliced to what `prepareToPlay` allocated, so a host that sends a longer block than it promised
    // costs another turn of this loop and not an allocation.
    const int capacity = sendBuffer.getNumSamples();
    if (capacity <= 0) {
        // Called before `prepareToPlay`: silence, and not whatever the host left in its buffer.
        for (int b = 0; b < buses; ++b) {
            juce::FloatVectorOperations::clear(left[b], count);
            if (right[b] != nullptr) juce::FloatVectorOperations::clear(right[b], count);
        }
        return;
    }
    for (int offset = 0; offset < count;) {
        const int len = juce::jmin(capacity, count - offset);
        float* const sends[4] = { sendBuffer.getWritePointer(0), sendBuffer.getWritePointer(1),
                                  sendBuffer.getWritePointer(2), sendBuffer.getWritePointer(3) };
        engine.setSendBuffers(sends);

        float* l[proteus::VoiceEngine::kNumBuses]{};
        float* r[proteus::VoiceEngine::kNumBuses]{};
        const bool mono = right[0] == nullptr;      // a mono host: render in stereo and fold down
        for (int b = 0; b < buses; ++b) {
            l[b] = left[b] + offset;
            r[b] = mono ? scratchRight.getWritePointer(0) : right[b] + offset;
        }
        if (buses >= 2) engine.renderBuses(l, r, buses, len);
        else            engine.render(l[0], r[0], len);
        if (!effectsOff.load(std::memory_order_relaxed))
            effects.process(l[0], r[0], sends[0], sends[1], sends[2], sends[3], l[0], r[0], len);
        if (mono)
            for (int n = 0; n < len; ++n) l[0][n] = 0.5f * (l[0][n] + r[0][n]);
        offset += len;
    }
}

void ProteusEmuProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // Denormals are flushed for the whole block, before anything else. One denormal storm mid-set
    // is indistinguishable from a crash (docs/11-live-performance.md). Belt and braces over the
    // engine's own flush: JUCE restores the host's FP mode on scope exit too.
    const juce::ScopedNoDenormals noDenormals;

    const int numSamples  = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    // Lets the loader thread see that the audio thread has moved on past a retired bank.
    blockCount.fetch_add(1, std::memory_order_relaxed);

    // AND THE ONE THAT MEANS IT. Counted on the way OUT, by a guard so the early returns below
    // count too: a reclaimer needs "the audio thread is no longer inside a block that began
    // before I looked", and only a completed block says that.
    struct BlockExit {
        std::atomic<std::uint64_t>& n;
        ~BlockExit() { n.fetch_add(1, std::memory_order_release); }
    } blockExit{ blocksCompleted };

    if (numSamples <= 0 || numChannels <= 0) return;

    // The on-screen keyboard's notes join the host's own MIDI before anything reads it, so a key
    // pressed in the editor is indistinguishable downstream from a key pressed on a controller.
    drainKeyEvents(midi);

    // Note-on-latched values, sampled once for the whole block.
    latchParameters();

    // The enabled output buses, in order, stopping at the first that is off: the engine's bus
    // indices are Main, Sub 1, Sub 2 and it writes bus b to busL[b], so they have to be
    // contiguous from zero. A layout that enables Sub 2 while Sub 1 is off therefore falls back
    // to Main-only, which sums every part rather than dropping the ones routed to a Sub -- the
    // wrong bus is recoverable, silence is not.
    // THE BUFFER IS THE AUTHORITY, NOT THE LAYOUT. A host may hand processBlock fewer channels
    // than the enabled bus layout implies -- pluginval does exactly that after its bus tests --
    // and the first version of this trusted `isEnabled()` plus `getBusBuffer`, which computes
    // channel offsets from the LAYOUT. With three buses enabled and a two-channel buffer that
    // walked off the end: REPRODUCED LOCALLY as a hard SIGSEGV by a probe that enables all three
    // buses and hands processBlock a two-channel buffer. That part is measured and settled.
    //
    // What this comment used to claim, and should not have, is that the same bug is what crashed
    // the VST3 under pluginval. It was attributed to pluginval's "Fuzz parameters" test because
    // that was the last test named in the log -- but pluginval's Fuzz parameters test
    // (source/tests/ParameterFuzzTests.cpp, read since) only sets parameter values and asks for
    // their text, on a background thread, and calls processBlock nowhere at all. A segfault also
    // discards whatever stdout had buffered, so the last test NAMED in the log is the last one
    // that flushed, not the one that died. Both of those are now fixed in
    // scripts/qa/run-pluginval.sh: it line-buffers the run and prints a stack when it crashes.
    // Until a stack says otherwise, the pluginval crash is open and unattributed.
    //
    // So the offsets are walked here against `numChannels` and the loop stops at the last bus
    // that genuinely fits. A bus the buffer cannot hold is not rendered, and everything routed to
    // it folds into Main by the single-bus path below -- the wrong bus is recoverable, reading
    // another object's memory is not.
    float* busL[proteus::VoiceEngine::kNumBuses]{};
    float* busR[proteus::VoiceEngine::kNumBuses]{};
    int liveBuses = 0;
    {
        int channel = 0;
        for (int b = 0; b < proteus::VoiceEngine::kNumBuses; ++b) {
            const auto* bus = getBus(false, b);
            if (bus == nullptr || !bus->isEnabled()) break;
            const int busChannels = bus->getNumberOfChannels();
            if (busChannels < 2) break;                      // mono: single-bus path handles it
            if (channel + 2 > numChannels) break;            // the buffer does not reach this far
            busL[b] = buffer.getWritePointer(channel);
            busR[b] = buffer.getWritePointer(channel + 1);
            channel += busChannels;
            ++liveBuses;
        }
    }

    float* const left  = buffer.getWritePointer(0);
    float* const right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;
    const bool multiBus = liveBuses >= 2;

    // Split the block at every MIDI event so notes land on the sample they were sent on, not on
    // the block boundary. docs/03: "events sample-accurate within the block". Both render paths
    // clear the span they write, so there is no separate clear of what they cover.
    auto renderChunkAt = [&](int offset, int count) {
        if (count <= 0) return;
        float* l[proteus::VoiceEngine::kNumBuses]{ left + offset };
        float* r[proteus::VoiceEngine::kNumBuses]{ right != nullptr ? right + offset : nullptr };
        if (multiBus)
            for (int b = 0; b < liveBuses; ++b) { l[b] = busL[b] + offset; r[b] = busR[b] + offset; }
        renderSpan(l, r, multiBus ? liveBuses : 1, count);
    };

    // The arp rewrites `midi` in place when it is on: the player's keys go in, the pattern's
    // notes come out. Everything below is unchanged and does not know the arp exists.
    runArp(midi, numSamples);
    latchEffects();

    int cursor = 0;
    for (const juce::MidiMessageMetadata metadata : midi) {
        const int at = juce::jlimit(0, numSamples, metadata.samplePosition);
        if (at > cursor) {
            renderChunkAt(cursor, at - cursor);
            cursor = at;
        }
        captureMacroCc(metadata.data, metadata.numBytes);
        handleMidi(metadata.data, metadata.numBytes);
    }
    if (cursor < numSamples)
        renderChunkAt(cursor, numSamples - cursor);

    // Only the channels nothing wrote. In the single-bus path that is everything past the Main
    // pair, INCLUDING any Sub the host enabled -- folding every part into Main means the Subs
    // must be silent rather than stale. In the multi-bus path the Subs were just rendered, so
    // only channels past the last live bus are cleared.
    for (int ch = multiBus ? liveBuses * 2 : 2; ch < numChannels; ++ch)
        if (ch < buffer.getNumChannels()) buffer.clear(ch, 0, numSamples);

    // Master volume, ramped across the block.
    masterGain.setTargetValue(currentMasterGain());
    masterGain.applyGain(buffer, numSamples);
    if (multiBus)
        for (int b = 0; b < liveBuses; ++b)
            limiters[static_cast<std::size_t>(b)].process(busL[b], busR[b], numSamples);
    else
        limiters[0].process(left, right, numSamples);

    // MIDI is left as it arrived: this plugin declares a MIDI output and the arpeggiator will add
    // its notes to this same buffer when it produces any. Clearing it instead would eat the
    // player's own notes, which looks like a broken plugin rather than an unfinished one. That is
    // the choice this branch already made and nothing here changes it.

    // --- telemetry -----------------------------------------------------------------------
    // Relaxed atomic stores only. No allocation, no locks, no IO, nothing that can block.
    telemetry.activeVoices.store(engine.activeVoiceCount(), std::memory_order_relaxed);
    telemetry.voiceLimit.store(latchedVoiceLimit(), std::memory_order_relaxed);

    float peakL = 0.0f, peakR = 0.0f;
    if (numChannels > 0) peakL = buffer.getMagnitude(0, 0, numSamples);
    if (numChannels > 1) peakR = buffer.getMagnitude(1, 0, numSamples);
    telemetry.peakLeft.store(peakL, std::memory_order_relaxed);
    telemetry.peakRight.store(peakR, std::memory_order_relaxed);

    // The audio thread stores the transport position and nothing more. Turning a position into a
    // step index needs the duration table and a walk over 32 steps, so the UI timer does that.
    if (auto* playHead = getPlayHead()) {
        if (const auto pos = playHead->getPosition()) {
            telemetry.transportRunning.store(pos->getIsPlaying(), std::memory_order_relaxed);
            if (const auto ppq = pos->getPpqPosition())
                telemetry.ppqPosition.store(*ppq, std::memory_order_relaxed);
            if (const auto bpm = pos->getBpm())
                telemetry.hostBpm.store(*bpm, std::memory_order_relaxed);
        }
    } else {
        telemetry.transportRunning.store(false, std::memory_order_relaxed);
    }
}

double ProteusEmuProcessor::getTailLengthSeconds() const
{
    // Normalised 0..1, not a 0..127 index -- see the note on the rate reads in latchParameters.
    // Rounding it to an int reported a tail of zero for every release below half, which is most
    // of them.
    const float rate01 = engineParams.volRelease != nullptr
                             ? engineParams.volRelease->load(std::memory_order_relaxed)
                             : 0.251969f;
    // The release time plus a margin, floored at the 0.25 s the previous wiring reported. A host
    // that trusts a shorter figure would cut the tail of a long release off.
    // AND THE EFFECT ON TOP. Which preset part 1 is on can change at any time and a host asks once, so
    // this is the longest the preset's own kind of reverb rings at the time the knob is set to.
    const float time = fxParams[1] != nullptr ? fxParams[1]->load(std::memory_order_relaxed) : 2.2f;
    return juce::jmax(0.25, static_cast<double>(proteus::envTimeFromRate01(rate01)) + 0.05)
         + juce::jlimit(0.0, 30.0, static_cast<double>(time) * 2.0);
}

juce::AudioProcessorEditor* ProteusEmuProcessor::createEditor()
{
    return new ProteusEmuEditor(*this);
}

// ---------------------------------------------------------------------------------------------
// Pattern publication
// ---------------------------------------------------------------------------------------------
void ProteusEmuProcessor::publishPattern()
{
    // MESSAGE THREAD ONLY, which is `ArpPlayer`'s stated contract for both of these calls. It
    // flattens into a spare buffer and parks it; the audio thread takes it with one exchange at
    // the top of a block. Nothing is copied, freed or locked under the audio thread.
    arpPlayer.collectRetired();
    patternPublishPending = !arpPlayer.setPattern(editPattern);

    // What the audio thread needs to know about the pattern without reading it: whether it has
    // any steps at all. The browser's first row really is "--empty--" and a player clicks it.
    arpPatternPlayable.store(!proteus::arpIsEmpty(editPattern), std::memory_order_release);
}

void ProteusEmuProcessor::timerCallback()
{
    // Takes back whatever the audio thread displaced, and retries a publish that found no free
    // buffer. `setPattern` can only fail when two selections land between two audio blocks, so
    // this is the path that makes the SECOND of two fast browser clicks actually play -- the
    // thing the old two-slot index silently dropped.
    arpPlayer.collectRetired();
    if (patternPublishPending)
        patternPublishPending = !arpPlayer.setPattern(editPattern);

    // The arpeggiator of a preset that came with a ROM load. Waits for the patterns to be read, which on
    // a first start takes longer than the ROM.
    if (arpLibrary.getIndex() != nullptr && stockArpWanted.exchange(false, std::memory_order_acq_rel))
        reapplyStockArp();

    // A controller knob on the player's keyboard, moved into its macro parameter. Done here, on
    // the message thread, because `setValueNotifyingHost` has no business in `processBlock`.
    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) {
        const float v = macroCcInbox[m].exchange(-1.0f, std::memory_order_relaxed);
        if (v < 0.0f) continue;
        const auto id = scopeParamId(params::Scope::Macro, "knob", "value", m + 1);
        if (auto* prm = dynamic_cast<juce::RangedAudioParameter*>(apvts.getParameter(id)))
            prm->setValueNotifyingHost(prm->convertTo0to1(v));
    }
}

void ProteusEmuProcessor::captureMacroCc(const std::uint8_t* data, int numBytes) noexcept
{
    // A Control Change is 0xBn cc value. Nothing else is of interest here, and the message is
    // left in the buffer untouched: a CC the player's keyboard sends is still a CC the rest of
    // the instrument, and anything downstream of our MIDI out, is entitled to see.
    if (data == nullptr || numBytes < 3) return;
    if ((data[0] & 0xF0) != 0xB0) return;

    const int cc = data[1] & 0x7F;
    if (cc == 0) return;                    // 0 is the parameter's "unassigned" value

    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) {
        const auto* p = engineParams.macroCc[m];
        if (p == nullptr) continue;
        if (static_cast<int>(std::lround(p->load(std::memory_order_relaxed))) != cc) continue;
        macroCcInbox[m].store(static_cast<float>(data[2] & 0x7F), std::memory_order_relaxed);
    }
}

void ProteusEmuProcessor::setEditPattern(const ArpPattern& p)
{
    editPattern = p;

    // Length is the index of the first End step, never the declared count: the count at 0x0C
    // disagrees with reality in 1,848 of the 4,200 factory files, so it is recomputed on every
    // edit rather than trusted.
    editPattern.length = static_cast<std::uint8_t>(kArpMaxSteps);
    for (std::size_t i = 0; i < kArpMaxSteps; ++i) {
        if (editPattern.steps[i].key == kArpKeyEnd) {
            editPattern.length = static_cast<std::uint8_t>(i);
            break;
        }
    }

    publishPattern();
    if (onPatternChanged) onPatternChanged();
}

void ProteusEmuProcessor::setStep(int stepIndex, const ArpStep& step)
{
    if (stepIndex < 0 || stepIndex >= static_cast<int>(kArpMaxSteps)) return;
    auto p = editPattern;
    p.steps[static_cast<std::size_t>(stepIndex)] = step;
    setEditPattern(p);
}

// ---------------------------------------------------------------------------------------------
// Banks
// ---------------------------------------------------------------------------------------------
juce::File ProteusEmuProcessor::getBanksRoot() const
{
    const juce::ScopedLock sl(pathLock);
    return banksRoot;
}

void ProteusEmuProcessor::setBanksRoot(const juce::File& dir)
{
    // The same folder feeds both halves of the plugin: `exb/` is where the voice engine's banks
    // live and `syx/` is where the arp dumps live, which is why the editor asks for the folder
    // holding both. Returns immediately — the walk and the load are the loader thread's work.
    adoptBanksFolder(dir);
    requestBankLoad(dir, presetIndexFromEnvironment());
}

void ProteusEmuProcessor::adoptBanksFolder(const juce::File& dir)
{
    {
        const juce::ScopedLock sl(pathLock);
        banksRoot = dir;
        loadMessage = "Scanning " + dir.getFileName() + "...";
        bankMessage = "Looking for a bank in " + dir.getFileName() + "...";
    }

    arpLibrary.onScanFinished = [this] {
        const auto idx = arpLibrary.getIndex();
        const juce::ScopedLock sl(pathLock);
        if (idx->filesScanned == 0) {
            loadMessage = "No arp dumps found under " + idx->scannedPath;
        } else {
            loadMessage = juce::String(idx->entries.size()) + " patterns from "
                        + juce::String(idx->filesScanned) + " files, "
                        + juce::String(idx->duplicatesCollapsed) + " duplicates collapsed";
            if (idx->filesRejected > 0)
                loadMessage += ", " + juce::String(idx->filesRejected) + " rejected";
        }
    };

    arpLibrary.beginScan(dir);
}

void ProteusEmuProcessor::scanRoms(const juce::File& banksFolder)
{
    // `exb/` if it is there, otherwise the folder itself -- a player who points at the folder
    // they can see is not wrong, which is the same rule the arp library follows.
    juce::File root = banksFolder.getChildFile("exb");
    if (!root.isDirectory()) root = banksFolder;
    if (!root.isDirectory()) return;

    juce::Array<juce::File> found;
    root.findChildFiles(found, juce::File::findFiles, true, "*.exb");

    std::vector<proteus::RomEntry> roms;
    roms.reserve(static_cast<std::size_t>(found.size()));
    for (const auto& f : found) {
        // The ROM's name is its folder's where there is one -- "Xtreme Lead-1" reads better than
        // a repeated stem -- and the stem for a loose .exb.
        const juce::File parent = f.getParentDirectory();
        const juce::String name = (parent != root && parent.isDirectory())
                                      ? parent.getFileName() : f.getFileNameWithoutExtension();
        // ITS PRESETS TOO, without loading it: about 3 ms a ROM. This is what lets the picker open any
        // of them at a click instead of after a load.
        auto presets = std::make_shared<proteus::PresetTree>();
        if (!proteus::readPresetTree(f.getFullPathName().toStdString(), *presets)) presets.reset();
        roms.push_back(proteus::RomEntry{ name.toStdString(), f.getFullPathName().toStdString(),
                                          std::move(presets) });
    }
    std::sort(roms.begin(), roms.end(),
              [](const proteus::RomEntry& a, const proteus::RomEntry& b) {
                  return juce::String(a.name).compareIgnoreCase(juce::String(b.name)) < 0;
              });

    const juce::ScopedLock sl(pathLock);
    const bool same = std::equal(roms.begin(), roms.end(), uiRoms.begin(), uiRoms.end(),
                                 [](const proteus::RomEntry& a, const proteus::RomEntry& b) {
                                     return a.path == b.path && (a.tree == nullptr) == (b.tree == nullptr)
                                         && (a.tree == nullptr || a.tree->presetCount() == b.tree->presetCount());
                                 });
    if (same) return;      // the picker keeps its list, and everything the player has open in it
    uiRoms = std::move(roms);
    romsVersion.fetch_add(1, std::memory_order_release);
}

std::vector<proteus::RomEntry> ProteusEmuProcessor::getRoms() const
{
    const juce::ScopedLock sl(pathLock);
    return uiRoms;
}

juce::String ProteusEmuProcessor::getLoadedRomPath() const
{
    const juce::ScopedLock sl(pathLock);
    return loadedRomPath;
}

juce::String ProteusEmuProcessor::getLoadingRomPath() const
{
    const juce::ScopedLock sl(pathLock);
    return loadingRomPath;
}

void ProteusEmuProcessor::chooseRom(const juce::String& exbPath, int presetIndex)
{
    const juce::File f{ exbPath };
    if (!f.existsAsFile()) {
        const juce::ScopedLock sl(pathLock);
        bankMessage = f.getFileName() + " is not there any more";
        return;
    }
    requestBankLoad(f, presetIndex);
}

bool ProteusEmuProcessor::choosePreset(const juce::String& exbPath, int part, int presetIndex)
{
    if (part < 0 || part >= proteus::VoiceEngine::kNumParts) return false;
    bool here = false;
    {
        const std::lock_guard<std::mutex> loader(loaderMutex);
        const juce::ScopedLock sl(pathLock);
        const bool loading = requestPending || loaderBusy;
        const bool isLoaded = exbPath.isEmpty() || exbPath == loadedRomPath;
        here = !loading && isLoaded;
        if (!here) {
            const juce::File f{ exbPath };
            if (!f.existsAsFile()) {
                bankMessage = f.getFileName() + " is not there any more";
                return false;
            }
            const juce::String coming = requestPending ? juce::String::fromUTF8(requestedPath.c_str())
                                                       : loadingRomPath;
            const bool onItsWay = loading && exbPath == coming;
            // ONE ROM AT A TIME. Loading another one puts every part on it, so a click meant for part 2
            // must not do that behind the back of the other fifteen.
            if (part > 0 && !isLoaded && !onItsWay && loadedRomPath.isNotEmpty()) {
                bankMessage = "All parts share one ROM. To change it to " + f.getFileNameWithoutExtension()
                            + ", choose a preset with part 1 selected.";
                return false;
            }
            const auto path = exbPath.toStdString();
            if (picksPath != path) partPicks.fill(-1);
            picksPath = path;
            if (part > 0) partPicks[static_cast<std::size_t>(part)] = presetIndex;
            if (part == 0 || !onItsWay) {
                // Asked for twice is asked for once: what is already waiting keeps what it was for.
                const bool again = requestPending && requestedPath == path;
                if (!again) { requestedPreset = -1; requestedAll = false; }
                if (part == 0) requestedPreset = presetIndex;
                requestedPath  = path;
                requestPending = true;
            }
        }
    }
    if (here) return setPartPreset(part, presetIndex);
    loaderCv.notify_one();
    return false;
}

proteus::PresetTree ProteusEmuProcessor::getPresetTree() const
{
    const juce::ScopedLock sl(pathLock);
    return uiTree;
}

juce::String ProteusEmuProcessor::getLoadMessage() const
{
    const juce::ScopedLock sl(pathLock);
    if (bankMessage.isEmpty()) return loadMessage;
    if (loadMessage.isEmpty()) return bankMessage;
    return bankMessage + "   |   " + loadMessage;
}

// ---------------------------------------------------------------------------------------------
// The loader thread
// ---------------------------------------------------------------------------------------------
void ProteusEmuProcessor::requestBankLoad(const juce::File& fileOrDir, int presetIndex)
{
    {
        const std::lock_guard<std::mutex> lock(loaderMutex);
        requestedPath   = fileOrDir.getFullPathName().toStdString();
        requestedPreset = juce::jmax(0, presetIndex);
        requestedAll    = true;
        requestPending  = true;
        partPicks.fill(-1);
    }
    loaderCv.notify_one();
}

void ProteusEmuProcessor::reclaimRetiredBanks(bool force)
{
    // Message or loader thread only. docs/11: "Old data is reclaimed later, never freed under the
    // audio thread."
    const std::lock_guard<std::mutex> lock(retiredMutex);

    // `force` MEANS "THE AUDIO THREAD IS STOPPED", NOT "NOTHING NEEDS THESE".
    //
    // This used to be `retiredBanks.clear()`, on the reasoning written at the `prepareToPlay`
    // call site: the host is not calling processBlock across it, so nothing can still be INSIDE a
    // retired bank. That is true and it is not enough. A part's live selection survives
    // `prepareToPlay` untouched, so a bank freed here is still NAMED when the host resumes, and
    // the next note-on reads the selection and walks into freed memory. AddressSanitizer:
    // heap-use-after-free at VoiceEngine.cpp:266, freed from here, read from `noteOn`.
    //
    // It needs a bank swap in flight to bite -- the loader retires the outgoing bank and
    // publishes the incoming one a few lines apart, and a buffer-size change landing between the
    // two frees a bank every part still points at.
    //
    // So even a forced reclaim keeps what is still referenced. Doing that cannot leak: the next
    // publish clears the reference and the ordinary path below takes it, and in the destructor
    // `retiredBanks` frees whatever is left as a member anyway.
    if (force) {
        retiredBanks.erase(std::remove_if(retiredBanks.begin(), retiredBanks.end(),
                                          [this](const auto& entry) {
                                              return !engine.referencesBank(entry.first.get());
                                          }),
                           retiredBanks.end());
        return;
    }

    // THREE CONDITIONS, AND THE FIRST ONE WAS MISSING.
    //
    // A voice copies a SampleRef that points into its bank's mapping, so "no voice is running"
    // has to hold. But that says nothing about the NEXT note-on: `VoiceEngine::noteOn` reads the
    // part's live selection and dereferences the bank it names, so a bank that is still NAMED is
    // reachable however quiet the instrument is. Freeing on voice count alone is how a retired
    // bank was freed while a part still pointed at it, and the next key crashed in `noteOn`.
    //
    //   1. no part's selection names it   -- nothing can start using it
    //   2. no voice is sounding           -- nothing is still using it
    //   3. two blocks have COMPLETED since 1 and 2 first both held -- the audio thread cannot
    //      still be inside a block that read the selection before 1 became true
    //
    // Condition 3 counts `blocksCompleted`, not `blockCount`: the latter moves at the top of
    // `processBlock`, so it rose past the old stamp while the audio thread was inside the block
    // doing the very dereference this is meant to protect.
    //
    // Any entry that fails a condition drops back to "not eligible" and waits. Nothing is ever
    // freed under the audio thread, and nothing blocks it; whatever is still held here is freed
    // at the next chance, or in the destructor.
    const bool quiet = telemetry.activeVoices.load(std::memory_order_relaxed) == 0;
    const auto completed = blocksCompleted.load(std::memory_order_acquire);

    retiredBanks.erase(std::remove_if(retiredBanks.begin(), retiredBanks.end(),
                                      [&](auto& entry) {
                                          if (!quiet || engine.referencesBank(entry.first.get())) {
                                              entry.second = 0;   // back to square one
                                              return false;
                                          }
                                          if (entry.second == 0) {
                                              entry.second = completed + 2;
                                              return false;
                                          }
                                          return completed >= entry.second;
                                      }),
                       retiredBanks.end());
}

void ProteusEmuProcessor::loaderThreadMain()
{
    for (;;) {
        std::string path;
        int  preset = 0;         // for part 1; -1 leaves it where it is
        bool all    = true;      // every part goes to it, even when the ROM is already loaded
        {
            std::unique_lock<std::mutex> lock(loaderMutex);
            loaderCv.wait(lock, [this] { return requestPending || loaderQuit; });
            if (loaderQuit) return;
            path           = requestedPath;
            preset         = requestedPreset;
            all            = requestedAll;
            requestPending = false;
            loaderBusy     = true;
        }

        reclaimRetiredBanks(false);

        const auto say = [this](const juce::String& text) {
            const juce::ScopedLock sl(pathLock);
            bankMessage = text;
        };
        const auto setLoading = [this](const juce::String& romPath) {
            const juce::ScopedLock sl(pathLock);
            if (loadingRomPath == romPath) return;
            loadingRomPath = romPath;
            romsVersion.fetch_add(1, std::memory_order_release);
        };
        // However this request ends, the picker stops saying "loading".
        struct Done {
            const decltype(setLoading)& set;
            ProteusEmuProcessor&        owner;
            ~Done()
            {
                set({});
                // Clicks for the other parts that came while this was loading.
                std::unique_lock<std::mutex> lock(owner.loaderMutex);
                while (std::any_of(owner.partPicks.begin(), owner.partPicks.end(), [](int p) { return p >= 0; })
                       && !owner.loaderQuit && !owner.requestPending) {
                    const auto picks = owner.partPicks;
                    const auto from  = owner.picksPath;
                    owner.partPicks.fill(-1);
                    lock.unlock();
                    if (owner.getLoadedRomPath().toStdString() == from)
                        for (int part = 1; part < proteus::VoiceEngine::kNumParts; ++part)
                            if (const int pick = picks[static_cast<std::size_t>(part)]; pick >= 0)
                                owner.publishPartPreset(part, pick);
                    lock.lock();
                }
                owner.loaderBusy = false;
            }
        } done{ setLoading, *this };

        if (path.empty()) { say({}); continue; }

        const juce::File given{ juce::String::fromUTF8(path.c_str()) };
        const juce::File exb = resolveBankFile(given);
        if (exb == juce::File{}) {
            say("No .exb bank found in " + given.getFileName());
            continue;
        }
        const juce::String exbPath = exb.getFullPathName();
        setLoading(exbPath);

        // THE LIST FIRST. Every ROM's presets, so the picker is complete before anything is loaded.
        juce::File folder;
        { const juce::ScopedLock sl(pathLock); folder = banksRoot; }
        if (folder == juce::File{} || !exb.isAChildOf(folder)) {
            // Started from a .exb with no folder set: walk up to whatever holds `exb/`.
            juce::File up = exb.getParentDirectory();
            for (int i = 0; i < 4 && up.exists(); ++i) {
                if (up.getChildFile("exb").isDirectory() || up.getFileName() == "exb") {
                    folder = up.getFileName() == "exb" ? up.getParentDirectory() : up;
                    const juce::ScopedLock sl(pathLock);
                    if (banksRoot == juce::File{}) banksRoot = folder;
                    break;
                }
                up = up.getParentDirectory();
            }
        }
        // Once per folder, and again when the player picks a folder: the walk passes every sample file
        // under it and takes a third of a second, which no click on a preset should have to wait for.
        if (folder != juce::File{} && (given.isDirectory() || folder != romsFolder)) {
            scanRoms(folder);
            romsFolder = folder;
        }

        // A NEWER CLICK WINS. Checked wherever a load can still be dropped for nothing.
        // The same ROM clicked again is not newer, only more impatient: it keeps the load and takes the
        // preset. Restarting would make every extra click cost the whole wait again.
        const auto superseded = [&] {
            const std::lock_guard<std::mutex> lock(loaderMutex);
            if (loaderQuit) return true;
            if (!requestPending) return false;
            if (requestedPath != path || given.isDirectory()) return true;
            if (requestedPreset >= 0) preset = requestedPreset;
            all            = all || requestedAll;
            requestPending = false;
            return false;
        };

        const auto stamp = static_cast<std::uint64_t>(exb.getSize()) * 1000003u
                         + static_cast<std::uint64_t>(exb.getLastModificationTime().toMilliseconds());
        // The ROM that is already loaded, asked for again: only the preset changes.
        const bool reuse = liveBank != nullptr && stamp == liveBankStamp
                        && juce::String::fromUTF8(liveBank->path().c_str()) == exbPath;

        std::unique_ptr<proteus::Bank> bank;
        if (!reuse) {
            say("Loading " + exb.getFileNameWithoutExtension() + "...");

            // The presets' own settings, from the dumps beside the banks. Once per folder: about a
            // second the first time a computer reads them, a sixth of one after that.
            const juce::File syx = folder.getChildFile("syx");
            if (folder != juce::File{} && dumpsFolder != syx.getFullPathName()) {
                dumps = proteus::DumpLibrary{};
                if (syx.isDirectory()) dumps.scan(syx.getFullPathName().toStdString());
                dumpsFolder = syx.getFullPathName();
            }
            if (superseded()) continue;

            bank = std::make_unique<proteus::Bank>();
            std::string error;
            if (!bank->load(exbPath.toStdString(), error, &dumps)) {
                // docs/11 section 1: a bank that fails validation is rejected, with a message, and
                // whatever was live stays live. Nothing is half-built.
                say(exb.getFileName() + ": " + juce::String(error));
                continue;
            }
        }
        if (superseded()) continue;

        const auto& incoming   = reuse ? *liveBank : *bank;
        const auto presetCount = static_cast<int>(incoming.presets().size());
        if (presetCount == 0) {
            say(exb.getFileName() + ": no presets");
            continue;
        }
        const auto describe = [&exb](const proteus::Bank& from, int at) {
            juce::String text = exb.getFileNameWithoutExtension() + ", preset " + juce::String(at)
                              + " \"" + juce::String(from.presets()[static_cast<std::size_t>(at)]
                                                         .name)
                              + "\", " + juce::String(static_cast<int>(from.presets().size())) + " presets, "
                              + juce::String(static_cast<int>(from.resolvedSampleCount()))
                              + "/" + juce::String(static_cast<int>(from.declaredSampleCount()))
                              + " samples";
            if (!from.diagnostics().empty())
                text += ", " + juce::String(static_cast<int>(from.diagnostics().size()))
                      + " diagnostics";
            return text;
        };

        // The loaded ROM, and a click rather than a session or a folder: part 1 moves, if it was asked to,
        // and the other fifteen stay where they are.
        if (reuse && !all) {
            if (preset < 0 || preset >= presetCount) continue;
            proteus::calibratePreset(*liveBank, static_cast<std::size_t>(preset), levelState(), &loaderStop);
            const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
            const EditPublish publishing{ *this };
            if (!publishPartPreset(0, preset)) continue;
            publishPresetToParameters(preset);
            publishEditBaseline(preset);
            stockArpWanted.store(true, std::memory_order_release);
            say(describe(*liveBank, preset));
            continue;
        }
        const int index = (preset >= 0 && preset < presetCount) ? preset : 0;

        // LEVELS. `Bank::load` gives every preset a trim from its own structure. Here the ones measured on
        // an earlier day are put back, and the preset about to be heard is measured if it is not among
        // them; `startLevels` below does the rest while the player plays.
        if (!reuse) {
            stopLevels();
            // What was read from the dumps is part of what was measured.
            std::uint64_t content = static_cast<std::uint64_t>(exb.getSize());
            for (const auto& p : bank->presets())
                for (const char c : p.dumpRom + (p.fromDump ? '1' : '0'))
                    content = (content ^ static_cast<unsigned char>(c)) * 1099511628211ull;
            levelKey = proteus::calibrationKey(content, exb.getLastModificationTime().toMilliseconds(), levelState());
            juce::MemoryBlock saved;
            if (levelFile(levelKey).loadFileAsData(saved))
                proteus::restoreLevels(*bank, levelKey, static_cast<const std::uint8_t*>(saved.getData()), saved.getSize());
        }
        proteus::calibratePreset(reuse ? *liveBank : *bank, static_cast<std::size_t>(index), levelState(), &loaderStop);
        // A restored session opens on its parts' own presets and not on this one.
        for (const auto& wanted : pendingPartPreset)
            if (const int w = wanted.load(std::memory_order_acquire); w >= 0 && w < presetCount)
                proteus::calibratePreset(reuse ? *liveBank : *bank, static_cast<std::size_t>(w), levelState(), &loaderStop);

        const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
        if (!reuse) {
            if (liveBank != nullptr) {
                // Voices started from the outgoing bank are still holding pointers into it, so it is
                // retired rather than freed. The audio thread is never blocked for this and never
                // frees anything.
                const std::lock_guard<std::mutex> lock(retiredMutex);
                // 0, not a block stamp: eligibility is decided in `reclaimRetiredBanks` once no part
                // names this bank any more, which is a condition that does not hold yet -- the new
                // preset is published a few lines below.
                retiredBanks.emplace_back(std::move(liveBank), std::uint64_t{ 0 });
            }
            liveBank      = std::move(bank);
            liveBankStamp = stamp;

            proteus::PresetTree tree = proteus::buildPresetTree(*liveBank);
            const juce::ScopedLock sl(pathLock);
            uiTree = std::move(tree);
            treeVersion.fetch_add(1, std::memory_order_release);
            loadedRomPath = exbPath;
            romsVersion.fetch_add(1, std::memory_order_release);
        }
        auto* published = liveBank.get();

        // Release store inside the engine: the audio thread sees a fully-built bank or no bank.
        // Voices already sounding keep playing from the retired bank and finish normally, which is
        // what makes a preset change under a held chord seamless (docs/11 section 2).
        // EVERY part, not just part 0. A sixteen-part instrument whose other fifteen channels
        // have no preset published is a sixteen-part instrument that is silent on fifteen
        // channels, and the player has no way to tell that from a broken bank. They all start on
        // the same preset and each can be pointed somewhere else afterwards, which is what
        // "synth1, synth2, each selecting its own patch" means in practice.
        // The filter and envelope pages show the preset that is now playing, on a fresh load as
        // much as on a click. Left out, the knobs kept the previous bank's values and the first
        // touch of one was measured from the wrong place. Opened BEFORE the publish, so that no note
        // of the new preset can be played with the old one's edits.
        const EditPublish publishing{ *this };
        bool anyPublished = false;
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
            if (engine.publishPreset(part, published, static_cast<std::uint16_t>(index)))
                anyPublished = true;
        if (!anyPublished) {
            say(exb.getFileName() + ": preset " + juce::String(index) + " could not be selected");
            continue;
        }
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
            partPreset[static_cast<std::size_t>(part)] = index;

        // A restored session is the exception: its saved knob positions are already in the
        // parameters, and `applyPendingPartPresets` below measures them against its own preset.
        if (pendingPartPreset[0].load(std::memory_order_acquire) < 0) {
            publishPresetToParameters(index);
            publishEditBaseline(index);
            // Its arpeggiator too, but from the message thread, which owns the pattern.
            stockArpWanted.store(true, std::memory_order_release);
        }

        // A RELOADED SESSION PUTS ITS OWN PATCHES BACK. The sixteen-everywhere publish above is
        // what a fresh bank load should do; it is not what reopening a set should do, and until
        // this line the two were the same thing -- a session saved with a bass on part 2 and a
        // lead on part 3 reloaded with preset 0 on all sixteen. Drained here, immediately after
        // the publish it has to beat, and consumed once.
        applyPendingPartPresets();

        say(describe(*published, index));
        if (!reuse) startLevels();
    }
}

proteus::CalibrationState ProteusEmuProcessor::levelState()
{
    // Measured FOR the stock filter and volume-envelope pages, which is where a preset is heard the
    // moment it is selected. The envelope matters because 99 layers of the corpus fall back on it, and
    // the plugin's own default is built from the volume-envelope page and is not the engine's built-in
    // shape -- the literals are the same parameter defaults `latchParameters` reads as its fallbacks.
    proteus::CalibrationState state{};
    state.defaultEnvelope = proteus::EnvShape::ahdsr(
        proteus::envTimeFromRate01(0.0f), proteus::envTimeFromRate01(0.0f),
        proteus::envTimeFromRate01(0.503937f), 127.0f / 127.0f,
        proteus::envTimeFromRate01(0.251969f));
    return state;
}

juce::File ProteusEmuProcessor::levelFile(std::uint64_t key)
{
    juce::File dir;
    if (const char* env = std::getenv("PROTEUS_CACHE"); env != nullptr && *env != '\0')
        dir = juce::File{ juce::String::fromUTF8(env) };
    else {
        dir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
       #if JUCE_MAC
        dir = dir.getChildFile("Application Support");
       #endif
        dir = dir.getChildFile("Proteus Emu").getChildFile("levels");
    }
    return dir.getChildFile(juce::String::toHexString(static_cast<juce::int64>(key)) + ".lvl");
}

void ProteusEmuProcessor::startLevels()
{
    levelsStop.store(false, std::memory_order_release);
    levelsSettled.store(false, std::memory_order_release);
    levelThread = std::thread([this, bank = liveBank.get(), key = levelKey] {
        // Two threads and no more, so the audio thread keeps its core.
        const auto before = proteus::saveLevels(*bank, key);
        const bool all    = proteus::calibrateBankLevels(*bank, levelState(), { &levelsStop, 2 });
        const auto bytes  = proteus::saveLevels(*bank, key);
        if (bytes != before || !levelFile(key).existsAsFile()) {
            // A file that cannot be written costs the next load a little time and nothing else.
            const juce::File f = levelFile(key);
            if (f.getParentDirectory().createDirectory().wasOk())
                f.replaceWithData(bytes.data(), bytes.size());
        }
        if (all) levelsSettled.store(true, std::memory_order_release);
    });
}

void ProteusEmuProcessor::stopLevels()
{
    levelsStop.store(true, std::memory_order_release);
    if (levelThread.joinable()) levelThread.join();
}

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------

// Version 1 -> 2, per ADR 0003. Three things moved and all three would otherwise load as a wrong
// number rather than as a failure, which is the worse outcome: a set that reloads looking fine
// and sounding wrong is harder to diagnose than one that refuses.
//
//   * envelope rates were Int 0..127 and are now normalised floats in [0,1]. Read raw, a stored
//     32 becomes "clamped to 1.0", i.e. the slowest rate there is, so every attack in the session
//     becomes a 160-second ramp -- silent on stage.
//   * cord amounts were -128..+127 and are now +-100, so the two unreachable ends need clamping.
//   * the cord source and destination choice lists were replaced with the manual's own, so a
//     stored index means something different and has to be translated by name.
//
// Walks the APVTS tree in place, matching on the id suffix. An id this does not recognise is left
// exactly as it is: an unknown field must never abort a load (docs/11).
void ProteusEmuProcessor::migrateStateToClassicMode(juce::ValueTree& params)
{
    // ADR 0006's migration. A session saved before the mode existed was played on a build that
    // only did the hardware's thing, so it reloads as Classic -- explicitly, because a parameter
    // missing from the incoming tree keeps whatever it currently holds, and the player may have
    // Modern selected from the session they just closed.
    const juce::String id = scopeParamId(proteus::params::Scope::Global, "engine", "mode");
    for (int i = 0; i < params.getNumChildren(); ++i) {
        juce::ValueTree node = params.getChild(i);
        if (node.hasProperty("id") && node.getProperty("id").toString() == id) {
            node.setProperty("value", 0.0f, nullptr);   // Classic
            return;
        }
    }
    // Not in the tree at all, which is the usual case for a genuinely old session: add it, so
    // `replaceState` carries Classic in rather than leaving the live value untouched.
    juce::ValueTree node{ "PARAM" };
    node.setProperty("id", id, nullptr);
    node.setProperty("value", 0.0f, nullptr);
    params.addChild(node, -1, nullptr);
}

void ProteusEmuProcessor::migrateStateToLayerEdits(juce::ValueTree& params)
{
    // The performance strip's own parameters did not exist. Written in as 0 for the reason given
    // above: a parameter missing from the tree keeps whatever it holds now.
    for (const auto& spec : proteus::params::kPerformanceSpecs) {
        const juce::String id{ proteus::params::makeId(spec) };
        if (params.getChildWithProperty("id", id).isValid()) continue;
        juce::ValueTree node{ "PARAM" };
        node.setProperty("id", id, nullptr);
        node.setProperty("value", spec.defaultValue, nullptr);
        params.addChild(node, -1, nullptr);
    }
}

void ProteusEmuProcessor::migrateStateToV2(juce::ValueTree& params)
{
    namespace pid = proteus::params;

    for (int i = 0; i < params.getNumChildren(); ++i) {
        juce::ValueTree node = params.getChild(i);
        if (!node.hasProperty("id") || !node.hasProperty("value")) continue;

        const juce::String id = node.getProperty("id").toString();
        const float stored = static_cast<float>(node.getProperty("value"));

        const auto endsWith = [&id](const char* suffix) { return id.endsWith(suffix); };

        if (endsWith("_attack") || endsWith("_hold") || endsWith("_decay")
            || endsWith("_release")) {
            // Only the three envelopes' rate parameters changed type. "sustain" is a LEVEL and
            // stayed an integer, which is why it is not in this list.
            if (id.contains("volenv_") || id.contains("filtenv_") || id.contains("auxenv_"))
                node.setProperty("value", pid::migrateEnvRateFromV1(stored), nullptr);
        } else if (endsWith("_amount")) {
            node.setProperty("value", pid::migrateCordAmountFromV1(stored), nullptr);
        } else if (endsWith("_source") && id.contains("_cord")) {
            node.setProperty("value",
                             static_cast<float>(pid::migrateModSourceFromV1(
                                 juce::roundToInt(stored))),
                             nullptr);
        } else if (endsWith("_dest") && id.contains("_cord")) {
            node.setProperty("value",
                             static_cast<float>(pid::migrateModDestFromV1(
                                 juce::roundToInt(stored))),
                             nullptr);
        }
    }
}
void ProteusEmuProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    juce::ValueTree root{ kStateRoot };
    root.setProperty(kVersionKey, params::kStateVersion, nullptr);
    root.appendChild(apvts.copyState(), nullptr);
    root.appendChild(viewState.createCopy(), nullptr);

    root.setProperty(kBanksRootKey, getBanksRoot().getFullPathName(), nullptr);
    root.setProperty(kRomPathKey, getLoadedRomPath(), nullptr);

    // The sixteen parts' patches. Saved as a list rather than sixteen properties so the shape is
    // one thing to read and one thing to migrate.
    {
        juce::StringArray indices;
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
            indices.add(juce::String(partPreset[static_cast<std::size_t>(part)].load()));
        root.setProperty(kPartPresetsKey, indices.joinIntoString(","), nullptr);
    }

    // The pattern is saved as its original 285-byte SysEx record, which `encodeArp` round-trips
    // byte-for-byte across all 4,200 factory files. That is both the smallest and the most
    // durable representation available: if our struct ever changes shape, the bytes still parse.
    std::array<std::uint8_t, kArpFileSize> encoded{};
    if (encodeArp(editPattern, std::span<std::uint8_t>(encoded)) == sysex::Status::Ok)
        root.setProperty(kPatternKey, juce::Base64::toBase64(encoded.data(), encoded.size()),
                         nullptr);

    if (auto xml = root.createXml()) copyXmlToBinary(*xml, destData);
}

void ProteusEmuProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    // A session that will not reload is a set that does not happen. Every step below fails soft:
    // a missing, unknown or malformed field leaves that part at its default and the rest of the
    // state still loads. Nothing here can throw into the host.
    auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr) return;

    auto root = juce::ValueTree::fromXml(*xml);
    if (!root.isValid()) return;

    // Tolerate state written before this wrapper existed: a bare APVTS tree with no root.
    if (root.hasType("params")) {
        const EditPublish publishing{ *this };
        migrateStateToLayerEdits(root);
        apvts.replaceState(root);
        legacyKnobs.store(true, std::memory_order_release);
        adoptRestoredKnobs();
        return;
    }
    if (!root.hasType(kStateRoot)) return;

    // From here until the knobs have been measured against their own preset they mean nothing.
    const EditPublish publishing{ *this };

    // The version is read but not enforced as a floor. A newer file opened in an older build
    // should load what it understands rather than refuse: refusing is the failure mode that ends
    // a set. An OLDER file, though, has to be converted, because ADR 0003 moved three things.
    const int version = root.getProperty(kVersionKey, 0);

    if (auto params = root.getChildWithName("params"); params.isValid()) {
        if (version < proteus::params::kStateVersionEnvRateFloat) migrateStateToV2(params);
        if (version < proteus::params::kStateVersionEngineMode) migrateStateToClassicMode(params);
        if (version < proteus::params::kStateVersionLayerEdits) migrateStateToLayerEdits(params);
        legacyKnobs.store(version < proteus::params::kStateVersionLayerEdits, std::memory_order_release);
        editsValid.store(false, std::memory_order_release);
        apvts.replaceState(params);
    }

    if (auto view = root.getChildWithName("view"); view.isValid())
        viewState.copyPropertiesFrom(view, nullptr);

    if (root.hasProperty(kPatternKey)) {
        juce::MemoryOutputStream decoded;
        if (juce::Base64::convertFromBase64(decoded, root.getProperty(kPatternKey).toString())
            && decoded.getDataSize() == kArpFileSize) {
            ArpPattern restored{};
            if (parseArp(std::span<const std::uint8_t>(
                             static_cast<const std::uint8_t*>(decoded.getData()),
                             decoded.getDataSize()),
                         restored) == sysex::Status::Ok) {
                editPattern = restored;
                publishPattern();
            }
        }
        // A pattern that will not decode leaves the default in place. The set still happens.
    }

    // THE PARTS' PATCHES, PARKED BEFORE THE BANK IS ASKED FOR. The bank below loads on the loader
    // thread and publishes one preset to all sixteen parts when it lands, so a selection applied
    // here would be overwritten by it. Parked instead, and drained by the loader the moment after
    // that publish; if no load follows, it is applied against the live bank a few lines down.
    bool havePendingPartPresets = false;
    stockArpWanted.store(false, std::memory_order_release);      // the session's own pattern wins
    if (root.hasProperty(kPartPresetsKey)) {
        const auto list = juce::StringArray::fromTokens(
            root.getProperty(kPartPresetsKey).toString(), ",", "");
        for (int part = 0; part < proteus::VoiceEngine::kNumParts && part < list.size(); ++part) {
            const int index = list[part].trim().getIntValue();
            if (index < 0) continue;   // never published: leave that part on whatever loads
            pendingPartPreset[static_cast<std::size_t>(part)].store(index,
                                                                    std::memory_order_release);
            havePendingPartPresets = true;
        }
    }

    bool bankLoadRequested = false;
    if (root.hasProperty(kBanksRootKey)) {
        const juce::File dir{ root.getProperty(kBanksRootKey).toString() };
        if (dir.isDirectory()) {
            if (bankNamedByEnvironment) {
                // Keep the bank the environment named and take only the pattern library from the
                // remembered folder. Restoring the folder here reloaded ITS first bank over the
                // one this process was started for -- which, with seventeen ROMs under `exb/`,
                // meant AstroTones every time: eight presets, several of which are the bank
                // author's copyright line rather than a sound.
                arpLibrary.beginScan(dir);
                const juce::ScopedLock sl(pathLock);
                banksRoot = dir;
            } else {
                adoptBanksFolder(dir);
                // The ROM the session was saved with, or the folder's first when it did not say.
                const juce::File rom{ root.getProperty(kRomPathKey).toString() };
                requestBankLoad(rom.existsAsFile() ? rom : dir, presetIndexFromEnvironment());
                bankLoadRequested = true;
            }
        }
    }

    // No load on the way -- the environment named the bank, or the session remembered no folder.
    // Whatever is live now is what those indices were saved against, so apply them here. The
    // exchange inside makes this safe against the loader reaching them first.
    if (!bankLoadRequested) {
        if (havePendingPartPresets) applyPendingPartPresets();
        if (!editsValid.load(std::memory_order_acquire)) adoptRestoredKnobs();
    }

    if (onPatternChanged) onPatternChanged();
}


// ---------------------------------------------------------------------------------------------
// Per-part preset selection and mixer
// ---------------------------------------------------------------------------------------------

bool ProteusEmuProcessor::publishPartPreset(int part, int presetIndex)
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    if (part < 0 || part >= proteus::VoiceEngine::kNumParts) return false;
    if (liveBank == nullptr) return false;
    const auto count = static_cast<int>(liveBank->presets().size());
    if (presetIndex < 0 || presetIndex >= count) return false;
    // Measured already, nearly always. If not, now, so that it is never first heard at the wrong level.
    proteus::calibratePreset(*liveBank, static_cast<std::size_t>(presetIndex), levelState());

    if (!engine.publishPreset(part, liveBank.get(), static_cast<std::uint16_t>(presetIndex)))
        return false;
    partPreset[static_cast<std::size_t>(part)] = presetIndex;
    return true;
}

bool ProteusEmuProcessor::setPartPreset(int part, int presetIndex)
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    // Before the publish, so no note of the new preset is played with the old one's edits.
    std::optional<EditPublish> publishing;
    if (part == 0 && liveBank != nullptr && presetIndex >= 0
        && presetIndex < static_cast<int>(liveBank->presets().size()))
        publishing.emplace(*this);
    if (!publishPartPreset(part, presetIndex)) return false;
    // Part 0 alone, because `kDeepEditParts` is 1: it is the only part with layer parameters to
    // write into, and the arp is one master set rather than sixteen (ADR 0004 decision 3 is still
    // outstanding). Choosing a patch for part 7 therefore changes that part's sound and leaves
    // the deep-edit page and the arpeggiator exactly where they were, which is the honest
    // behaviour -- the alternative is a knob that claims to describe a patch it is not editing.
    if (part == 0) {
        publishPresetToParameters(presetIndex);
        publishEditBaseline(presetIndex);
        applyPresetArp(presetIndex);
    }
    return true;
}

void ProteusEmuProcessor::applyPendingPartPresets()
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    // Nothing to apply them against yet. Left parked rather than consumed, because the load that
    // is still in flight will call this again the moment it has published -- consuming them here
    // would silently drop the restored session.
    if (liveBank == nullptr) return;

    for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part) {
        const int wanted =
            pendingPartPreset[static_cast<std::size_t>(part)].exchange(-1,
                                                                       std::memory_order_acq_rel);
        if (wanted >= 0) publishPartPreset(part, wanted);
        if (wanted >= 0 && part == 0) adoptRestoredKnobs();
    }
}

// ---------------------------------------------------------------------------------------------
// The preset's own arpeggiator
// ---------------------------------------------------------------------------------------------
//
// WHAT THE HARDWARE DOES, because that is the behaviour to prefer and it answers the awkward
// question directly. XL-7 manual, p228: "The Arp field in the main screen defines which
// arpeggiator settings will be used. 'M' uses the master Arpeggiator settings and on/off status.
// 'P' uses the preset's arpeggiator settings and on/off status. Choosing 'On' uses the preset's
// arpeggiator settings regardless of whether or not it is turned on in the Edit menu and Off
// turns off the arpeggiator regardless." And p208, on changing presets while arpeggiating:
// "changing the preset not only changes the sound, but the arpeggiator as well."
//
// So on the hardware there are TWO stores of arpeggiator settings and a three-way switch choosing
// between them. In 'P' every preset change replaces every arpeggiator parameter; in 'M' a preset
// change touches none of them.
//
// WHAT HAPPENS HERE. There is one store -- the ten frozen `seq_*` parameters -- because that
// switch would be a new parameter and parameter ids are frozen (CLAUDE.md rule 4). So this plugin
// behaves as the hardware does in 'P': selecting a preset WRITES the preset's arpeggiator block
// into the master controls and loads its pattern, and any knob the player moves afterwards
// overrides it and keeps overriding it until the next preset change. The master page therefore
// always shows what is actually playing, which the hardware's 'M' mode cannot claim.
//
// The missing piece is named rather than built: a `seq_arp_source` choice of Master / Preset /
// On / Off would reproduce the hardware exactly, and it needs an ADR and a state migration.
// `reapplyStockArp()` is the stopgap -- it is 'P' applied on demand.
void ProteusEmuProcessor::applyPresetArp(int presetIndex)
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    stockArp = StockArp{};

    // A PATCH'S CLAIM ON THE ARP LASTS EXACTLY AS LONG AS THE PATCH. Dropped here, before the new
    // one is read, so browsing past an `arp:` patch does not leave its arpeggiator playing over
    // everything after it. The player's own switch is untouched.
    arpEnabledByPreset.store(false, std::memory_order_relaxed);
    refreshArpEnabled();

    if (liveBank == nullptr) return;
    const auto& presets = liveBank->presets();
    if (presetIndex < 0 || presetIndex >= static_cast<int>(presets.size())) return;

    stockArp.presetName = juce::String(presets[static_cast<std::size_t>(presetIndex)].name);

    const auto index = arpLibrary.getIndex();
    if (index == nullptr) return;

    // The `.exb` carries NO arpeggiator block -- see PresetArp.h for the measurement -- so the
    // preset's own phrase can only come from its `.syx` dump, matched by name. A bank with no
    // `.syx` counterpart in the folder simply leaves the arp alone, which is the right thing: a
    // player who has chosen a pattern does not want it silently cleared by a preset that has
    // nothing to say about the arpeggiator.
    const PresetArpEntry* stock = findPresetArp(*index, stockArp.presetName,
                                               juce::String(presets[static_cast<std::size_t>(presetIndex)].dumpRom));
    if (stock == nullptr) return;

    stockArp.found    = true;
    stockArp.rom      = stock->rom;
    stockArp.settings = stock->settings;

    if (stock->patternEntry >= 0
        && stock->patternEntry < static_cast<int>(index->entries.size())) {
        const auto& entry = index->entries[static_cast<std::size_t>(stock->patternEntry)];
        stockArp.patternName   = entry.displayName();
        stockArp.patternLoaded = true;
        setEditPattern(entry.pattern);   // publishes, and recomputes the length from the End step
    }

    writeArpSettingsToParameters(stock->settings);

    // A PATCH MAY SWITCH THE ARP ON. IT MAY NOT SWITCH IT OFF.
    //
    // This was `setArpEnabled(stock->settings.enabled)`, which reads like faithfulness to the
    // preset and plays like a fault. Measured over Xtreme Lead-1's 512 presets: 45 would turn the
    // arp on and 436 would turn it OFF. So a player who switches the arp on loses it again on
    // the next patch they touch, and -- until the editor started polling -- the button went on
    // saying ON while nothing on the Arp page did anything.
    //
    // The brief was "arp master settings should control the arp for the selected patch if it had
    // a riff/arp; if another is picked from the arp picker, master settings should control that
    // too". So the switch belongs to the player. A patch that carries its own enabled
    // arpeggiator still turns it on, which is the other half of the same brief -- "a patch from
    // arp category should play its original riff/arp when played" -- and a patch that does not
    // simply leaves the player's choice where they put it.
    if (stock->settings.enabled) {
        arpEnabledByPreset.store(true, std::memory_order_relaxed);
        refreshArpEnabled();
    }
}

void ProteusEmuProcessor::writeArpSettingsToParameters(const PresetArpSettings& a)
{
    const auto set = [this](const juce::String& id, float realValue) {
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(apvts.getParameter(id)))
            p->setValueNotifyingHost(p->convertTo0to1(realValue));
    };

    // Only the fields the frozen ten can express. `PresetArp.h` states what each translation
    // drops; the rest of the block (Velocity, Pre-Delay, Duration, Post-Delay's absence, Recycle,
    // Keyboard Thru, Key Range) is decoded and reported but has nowhere to go, and inventing a
    // parameter for it is the one thing rule 4 forbids.
    set(scopeParamId(params::Scope::Seq, "arp", "mode"),
        static_cast<float>(static_cast<int>(proteus::arpModeFromPreset(a.mode))));
    // NOTE VALUE IS A DON'T-CARE BYTE IN PATTERN MODE, and `ArpPlayer`'s DEVIATION 2 has just
    // given the control it feeds an effect. On the hardware "Note value has no effect when the
    // mode is set to pattern" (XL-7 p231), which is exactly why the factory dumps carry junk in
    // that field: measured over Xtreme Lead-1's 47 Pattern-mode arps, nineteen store a quarter
    // note and "arp:X-light" stores a dotted thirty-second for a phrase written entirely in
    // sixteenths. Writing those through would stretch or squash every factory riff by an
    // arbitrary factor the moment it loaded. So a Pattern-mode preset gets the reference
    // resolution, at which the phrase plays with the lengths E-MU wrote, and the knob is then the
    // player's to turn. The generated modes DO use Note Value as their step length, so they keep
    // taking it. Same judgement `PresetArp.h` already makes about the stored Gate of 1.
    set(scopeParamId(params::Scope::Seq, "arp", "resolution"),
        a.mode == proteus::PresetArpMode::Pattern
            ? static_cast<float>(proteus::kArpPatternReferenceResolution)
            : static_cast<float>(proteus::arpResolutionFromNoteValue(a.noteValue)));
    set(scopeParamId(params::Scope::Seq, "arp", "octave_range"),
        static_cast<float>(proteus::arpOctaveRangeFromPreset(a.extensionCount,
                                                             a.extensionInterval)));
    // GATE APPLIES IN EVERY MODE, PATTERN INCLUDED, and it scales the step's own length there.
    //
    // This used to be skipped in Pattern mode. The reasoning was that Gate is "a percentage of the
    // Note Value" (XL-7 manual p232) and that Note Value "has no effect when the mode is set to
    // pattern" (p231), so a percentage of an ignored quantity is itself ignored. The manual
    // refutes that seven pages later, in the description of Tie -- a command that exists only
    // inside an arpeggiator pattern, and so only in Pattern mode (p239):
    //
    //     "IMPORTANT: The Gate function in the arpeggiator MUST be set to 100% when using the
    //      tie function, otherwise the tied note is retriggered instead of extended."
    //
    // A control the mode ignored could not retrigger a tie. What Gate scales in Pattern mode is
    // the step's own DUR, which is the only thing that sets a note's length there -- and that is
    // already what `ArpPlayer` does with `seq_feel_gate` and what `kSeqSpecs` says it means.
    //
    // What actually broke the first attempt was the VALUE, not the mode: 296 of the 493 enabled
    // factory arps store 1, and taken as one percent that sounds every note for 0.4 to 10 ms --
    // "arp:X-light" loaded correctly and played at a peak of 0.000007 against a dry note of
    // 0.004290. `PresetArp.h` sets out why a stored 1 is an unwritten field rather than a 1%
    // gate (whole ROMs carry it for every preset; the same preset carries 60 and 87 in the ROM
    // that kept the designer's value), and `effectiveGatePercent()` substitutes the hardware's
    // documented 100% there. The other 197 presets -- 184 of them in Pattern mode -- get the gate
    // their designer chose, which until now was thrown away.
    set(scopeParamId(params::Scope::Seq, "feel", "gate"),
        static_cast<float>(a.effectiveGatePercent()));
    set(scopeParamId(params::Scope::Seq, "feel", "hold"), a.latch ? 1.0f : 0.0f);

    arpKeyStart.store(static_cast<std::uint8_t>(proteus::arpKeyStartFromPreset(a.sync)),
                      std::memory_order_relaxed);
}

void ProteusEmuProcessor::reapplyStockArp()
{
    if (partPreset[0] >= 0) applyPresetArp(partPreset[0]);
}

namespace {

/// What the filter page shows for one layer: what is HEARD with the preset untouched. The cutoff
/// includes the preset's own stored knob positions, because on most presets it is knob A, parked at
/// full, that opens a filter whose stored cutoff is 0.
struct LayerFilterPanel { float type; float freq; float q; };

LayerFilterPanel filterPanelFor(const proteus::LayerProgram& lp)
{
    const proteus::FilterTypeInfo info = proteus::filterTypeForCode(lp.filterTypeCode);
    // No filter: the type list has no "Off", so show the default type, fully open.
    if (info.modelIndex == 0) return { 1.0f, 255.0f, 0.0f };
    return { static_cast<float>(info.modelIndex - 1),
             255.0f * juce::jlimit(0.0f, 1.0f, lp.filterFreq01 + lp.controllerFreq01),
             127.0f * lp.filterQ01 };
}

}  // namespace

const proteus::LayerProgram* ProteusEmuProcessor::layerOf(int presetIndex, int layer1Based) const
{
    if (liveBank == nullptr || presetIndex < 0
        || presetIndex >= static_cast<int>(liveBank->presets().size())) return nullptr;
    const auto& preset = liveBank->presets()[static_cast<std::size_t>(presetIndex)];
    if (layer1Based < 1 || static_cast<std::uint32_t>(layer1Based) > preset.layerCount) return nullptr;
    const auto* lp = liveBank->layerProgram(static_cast<std::size_t>(preset.firstLayer)
                                            + static_cast<std::size_t>(layer1Based - 1));
    // A record whose parameter chunk did not read leaves a default program behind, and the engine
    // refuses it and plays the layer the stock way. Stock is what the page must show.
    return lp != nullptr && lp->valid ? lp : nullptr;
}

ProteusEmuProcessor::LayerPanel
ProteusEmuProcessor::panelFor(const proteus::LayerProgram* lp, int layer1Based)
{
    // EVERY CONTROL STARTS AT ITS DEFAULT, so a control the preset says nothing about goes back to
    // neutral with each preset instead of keeping what was last done to it. Those are Level (the
    // record's -96..+10 dB has no exact place on a 0..127 knob, so the knob is a trim under it)
    // and the two envelope Amounts (extra depth on top of the preset's cords).
    LayerPanel out;
    for (std::size_t i = 0; i < params::kNumLayerSpecs; ++i)
        out.control[i] = params::kLayerSpecs[i].defaultValue;
    if (lp == nullptr) {
        out.control[kEnable] = layer1Based == 1 ? 1.0f : 0.0f;
        return out;
    }

    const LayerFilterPanel f = filterPanelFor(*lp);
    out.control[kFilterType] = f.type;
    out.control[kFilterFreq] = f.freq;
    out.control[kFilterQ]    = f.q;

    // Six record stages (A1, A2, D1, D2, R1, R2) onto the panel's five controls. Sustain is a LEVEL
    // and comes from the stage the envelope waits at. A volume envelope the engine refused is left at
    // the stock values, because stock is what plays: see `LayerProgram::hasVolumeEnvelope`.
    constexpr std::size_t kFirst[3] = { kVolAttack, kFilAttack, kAuxAttack };
    for (std::size_t slot = 0; slot < 3; ++slot) {
        if (slot == 0 && !lp->hasVolumeEnvelope) continue;
        const std::size_t at = kFirst[slot];
        out.control[at + 0] = lp->envRate01[slot][0];
        out.control[at + 1] = lp->envRate01[slot][1];
        out.control[at + 2] = lp->envRate01[slot][2];
        out.control[at + 3] = lp->env[slot].level[3] * 127.0f;
        out.control[at + 4] = lp->envRate01[slot][4];
    }

    out.control[kPan]    = static_cast<float>(lp->pan);
    out.control[kCoarse] = static_cast<float>(lp->coarseTuneSemis);
    out.control[kFine]   = lp->fineTuneCents;
    out.control[kStartDelay] = lp->startDelaySeconds * 1000.0f;
    // What the engine does: a layer on the -96 dB floor is skipped unless a cord can raise it.
    out.control[kEnable] = lp->volumeDb <= -96.0f && !lp->risesFromSilence ? 0.0f : 1.0f;

    for (std::size_t n = 0; n < 2; ++n) {
        const std::size_t at = n == 0 ? kLfo1Rate : kLfo2Rate;
        out.control[at + 0] = proteus::lfoIndexFromRate(lp->lfo[n].rateHz);
        out.control[at + 1] = static_cast<float>(proteus::lfoChoiceForShape(lp->lfo[n].shapeIndex));
        // A delay given as a note value has no place on the knob. It shows 0, and turning it adds.
        out.control[at + 2] = lp->lfo[n].delayDivision > 0 ? 0.0f : proteus::lfoIndexFromDelay(lp->lfo[n].delaySeconds);
        out.control[at + 3] = lp->lfo[n].variation * 127.0f;
    }

    for (std::size_t c = 0; c < out.cord.size(); ++c) {
        const proteus::ModCord& cord = lp->cords.cord[c];
        out.cord[c] = { static_cast<float>(cord.source), static_cast<float>(cord.dest),
                        cord.amount01 * proteus::kCordAmountFullScale };
    }
    return out;
}

template <typename Fn>
void ProteusEmuProcessor::forEachLayerControl(int presetIndex, Fn&& fn)
{
    const auto param = [this](const juce::String& id) {
        return dynamic_cast<juce::RangedAudioParameter*>(apvts.getParameter(id));
    };
    for (int layer = 1; layer <= params::kNumLayers; ++layer) {
        const LayerPanel panel = panelFor(layerOf(presetIndex, layer), layer);
        auto& base = layerBaseline[static_cast<std::size_t>(layer - 1)];
        for (std::size_t i = 0; i < params::kNumLayerSpecs; ++i)
            if (auto* p = param(juce::String(params::makeId(params::kLayerSpecs[i], 1, layer))))
                fn(*p, base.control[i], panel.control[i]);
        for (int c = 1; c <= params::kNumCords; ++c) {
            const auto& row = panel.cord[static_cast<std::size_t>(c - 1)];
            const float values[3] = { row.source, row.dest, row.amount };
            for (std::size_t i = 0; i < params::kNumCordSpecs; ++i)
                if (auto* p = param(juce::String(params::makeId(params::kCordSpecs[i], 1, layer, c))))
                    fn(*p, base.cord[static_cast<std::size_t>(c - 1)][i], values[i]);
        }
    }
}

void ProteusEmuProcessor::publishEditBaseline(int presetIndex)
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    const EditPublish publishing{ *this };
    editsValid.store(false, std::memory_order_release);
    if (liveBank == nullptr || presetIndex < 0
        || presetIndex >= static_cast<int>(liveBank->presets().size())) return;
    layerCount.store(static_cast<int>(liveBank->presets()[static_cast<std::size_t>(presetIndex)].layerCount),
                     std::memory_order_relaxed);
    // The value the parameter would hold, after its own range and rounding.
    forEachLayerControl(presetIndex, [](juce::RangedAudioParameter& p, std::atomic<float>& base, float v) {
        base.store(p.convertFrom0to1(p.convertTo0to1(v)), std::memory_order_relaxed);
    });
    // With no readable first layer the fallback filter and envelope apply, from the knobs themselves.
    if (layerOf(presetIndex, 1) != nullptr) editsValid.store(true, std::memory_order_release);
}

namespace {
/// Moves a control to a value and tells the host, unless it is already there: a preset change touches
/// some four hundred of them and most do not move.
void moveTo(juce::RangedAudioParameter& p, float value)
{
    const float n = p.convertTo0to1(value);
    if (p.getValue() != n) p.setValueNotifyingHost(n);
}
}  // namespace

void ProteusEmuProcessor::publishPresetToParameters(int presetIndex)
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    if (liveBank == nullptr || presetIndex < 0
        || presetIndex >= static_cast<int>(liveBank->presets().size())) return;

    const EditPublish publishing{ *this };
    forEachLayerControl(presetIndex, [](juce::RangedAudioParameter& p, std::atomic<float>&, float v) {
        moveTo(p, v);
    });
    // The performance strip's envelope pages are offsets, and no offset outlives its preset.
    for (const auto& spec : params::kPerformanceSpecs)
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(
                apvts.getParameter(juce::String(params::makeId(spec)))))
            moveTo(*p, spec.defaultValue);
}

void ProteusEmuProcessor::adoptRestoredKnobs()
{
    const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
    const int preset = partPreset[0];
    const EditPublish publishing{ *this };
    if (!legacyKnobs.load(std::memory_order_acquire) || layerOf(preset, 1) == nullptr) {
        publishEditBaseline(preset);
        return;
    }
    legacyKnobs.store(false, std::memory_order_release);

    // AN OLDER SESSION. Its layer 1 filter and envelope knobs moved every layer, and nothing read its
    // other layer controls or its cords, so those are replaced by what the preset stores. What the
    // player did to the filter and envelopes is put on all four tabs, where it does what it did.
    const LayerPanel stored = panelFor(layerOf(preset, 1), 1);
    std::array<float, params::kNumLayerSpecs> change{};
    for (std::size_t i = kFilterType; i <= kFilAmount; ++i) {
        auto* p = dynamic_cast<juce::RangedAudioParameter*>(
            apvts.getParameter(juce::String(params::makeId(params::kLayerSpecs[i], 1, 1))));
        if (p == nullptr) continue;
        const float was = p->convertFrom0to1(p->convertTo0to1(stored.control[i]));
        change[i] = p->convertFrom0to1(p->getValue()) - was;
    }
    publishPresetToParameters(preset);
    publishEditBaseline(preset);
    for (int layer = 1; layer <= params::kNumLayers; ++layer) {
        if (layerOf(preset, layer) == nullptr) continue;
        for (std::size_t i = kFilterType; i <= kFilAmount; ++i) {
            if (std::fabs(change[i]) < 1.0e-4f) continue;
            if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(
                    apvts.getParameter(juce::String(params::makeId(params::kLayerSpecs[i], 1, layer)))))
                moveTo(*p, i == kFilterType ? stored.control[i] + change[i]
                                            : p->convertFrom0to1(p->getValue()) + change[i]);
        }
    }
}

int ProteusEmuProcessor::partPresetIndex(int part) const noexcept
{
    if (part < 0 || part >= proteus::VoiceEngine::kNumParts) return -1;
    return partPreset[static_cast<std::size_t>(part)];
}

void ProteusEmuProcessor::setPartState(int part,
                                       const proteus::VoiceEngine::PartState& state) noexcept
{
    engine.setPart(part, state);
}

const proteus::VoiceEngine::PartState&
ProteusEmuProcessor::partStateOf(int part) const noexcept
{
    return engine.partState(part);
}

// ---------------------------------------------------------------------------------------------
// The on-screen keyboard's lock-free path to the audio thread. See the note in the header for why
// this is not `juce::MidiKeyboardState`.
// ---------------------------------------------------------------------------------------------
bool ProteusEmuProcessor::pushKeyEvent(std::uint8_t status, int note, int velocity) noexcept
{
    if (note < 0 || note > 127) return false;

    const auto scope = keyFifo.write(1);
    if (scope.blockSize1 + scope.blockSize2 < 1) return false;   // full: drop, never block

    const int slot = scope.blockSize1 > 0 ? scope.startIndex1 : scope.startIndex2;
    keyQueue[static_cast<std::size_t>(slot)] =
        KeyEvent{ status,
                  static_cast<std::uint8_t>(note),
                  static_cast<std::uint8_t>(juce::jlimit(0, 127, velocity)) };
    return true;
}

void ProteusEmuProcessor::EngineArpSink::arpNoteOn(int offset, int note, int velocity,
                                                   proteus::ArpDest dest) noexcept
{
    // `ArpDest` can also mean "out of the MIDI port". Nothing routes MIDI out of this plugin yet,
    // so those are dropped rather than played internally -- playing them would be a different
    // sound from what the player asked for, which is worse than silence from a route we do not
    // support.
    if (out == nullptr || !proteus::toInternal(dest)) return;
    out->addEvent(juce::MidiMessage::noteOn(channel, note, static_cast<juce::uint8>(velocity)),
                  offset);
}

void ProteusEmuProcessor::EngineArpSink::arpNoteOff(int offset, int note,
                                                    proteus::ArpDest dest) noexcept
{
    if (out == nullptr || !proteus::toInternal(dest)) return;
    out->addEvent(juce::MidiMessage::noteOff(channel, note), offset);
}

void ProteusEmuProcessor::setArpEnabled(bool shouldBeOn) noexcept
{
    // The ARP button. The player's own choice, so it also clears a patch's claim: switching the
    // arp off has to switch it off, not leave the current patch's arpeggiator still running.
    arpEnabledByPlayer.store(shouldBeOn, std::memory_order_relaxed);
    if (!shouldBeOn) arpEnabledByPreset.store(false, std::memory_order_relaxed);
    refreshArpEnabled();
}

void ProteusEmuProcessor::refreshArpEnabled() noexcept
{
    arpEnabled.store(arpEnabledByPlayer.load(std::memory_order_relaxed)
                         || arpEnabledByPreset.load(std::memory_order_relaxed),
                     std::memory_order_relaxed);
}

void ProteusEmuProcessor::runArp(juce::MidiBuffer& midi, int numSamples) noexcept
{
    const auto f = [](std::atomic<float>* p, float fallback) {
        return p != nullptr ? p->load(std::memory_order_relaxed) : fallback;
    };

    // THE TRANSPORT, READ FIRST, because what it says decides the clock below.
    proteus::ArpTransport transport;
    if (auto* playHead = getPlayHead()) {
        if (const auto pos = playHead->getPosition()) {
            transport.valid   = true;
            transport.playing = pos->getIsPlaying();
            if (const auto ppq = pos->getPpqPosition()) transport.ppqPosition = *ppq;
            if (const auto bpm = pos->getBpm())         transport.bpm         = *bpm;
        }
    }
    const bool rolling = transport.valid && transport.playing;

    // The same tempo for everything a preset times in note values. With no host tempo the internal one.
    engine.setTempo(transport.valid && transport.bpm > 1.0
                        ? transport.bpm : static_cast<double>(f(arpParams.tempo, 120.0f)));
    effects.setTempo(transport.valid && transport.bpm > 1.0
                         ? transport.bpm : static_cast<double>(f(arpParams.tempo, 120.0f)));
    if (rolling) engine.setSongPosition(transport.ppqPosition);

    // THE PAGE'S OWN SETTINGS. These eleven parameters were bound in the editor and read by
    // nothing: `setSettings` ran once at startup with hardcoded values, so every control on the
    // Arp page did precisely nothing. All of them are Latch::Block, so once per block is the
    // contract.
    proteus::ArpSettings settings;
    settings.mode          = static_cast<proteus::ArpMode>(
                                juce::jlimit(0, 7, juce::roundToInt(f(arpParams.mode, 7.0f))));
    settings.octaveRange   = juce::jlimit(0, 3, juce::roundToInt(f(arpParams.octaveRange, 0.0f)));
    settings.resolution    = juce::jlimit(0, 18, juce::roundToInt(f(arpParams.resolution, 6.0f)));
    settings.gatePercent   = f(arpParams.gate, 50.0f);
    settings.swingPercent  = f(arpParams.swing, 50.0f);
    // ADR 0006. Classic is 0 and is also what a null pointer reads as, so a build or a test that
    // never created this parameter behaves like the hardware rather than like our deviation.
    settings.modernMode    = isModernMode();
    settings.hold          = f(arpParams.hold, 0.0f) > 0.5f;
    settings.internalTempo = f(arpParams.tempo, 120.0f);
    settings.midiChannel   = juce::jlimit(0, 16, juce::roundToInt(f(arpParams.midiChannel, 1.0f)));
    // Route is an INDEX into {Internal, MIDI Out, Internal + MIDI}, not the enum's own value.
    settings.route         = proteus::arpRouteFromIndex(
                                juce::jlimit(0, 2, juce::roundToInt(f(arpParams.route, 2.0f))));
    // The manual's Sync parameter, which the selected preset carries and which is not a frozen
    // automatable id -- so it travels in an atomic rather than through the APVTS.
    settings.keyStart      = static_cast<proteus::ArpKeyStart>(
                                arpKeyStart.load(std::memory_order_relaxed));
    settings.enabled       = true;   // the ARP toggle is the wrapper's, not the player's

    // THE SECOND TRANSPORT GATE, which the last fix missed. `keyStart = Transport` was one; this
    // is the other. With `clock = Host`, `ArpPlayer` only advances while the host transport is
    // actually rolling -- so a standalone, which has no play head at all, and a DAW parked at the
    // start, which is where anyone auditioning sits, both produce zero notes for ever. Since
    // `runArp` consumes the player's keys and re-emits only what the arp makes, the result is not
    // "the arp does nothing", it is total silence. Every hardware arp free-runs when nothing is
    // driving it, so that is what this does.
    const int syncSource = juce::jlimit(0, 1, juce::roundToInt(f(arpParams.syncSource, 0.0f)));
    settings.clock = (syncSource == 1 || !rolling) ? proteus::ArpClock::Internal
                                                   : proteus::ArpClock::Host;
    arpPlayer.setSettings(settings);

    const bool on = arpEnabled.load(std::memory_order_relaxed);

    if (!on) {
        // Turning it off must not leave the pattern's last notes hanging: the engine has note-ons
        // the player never sent and will never send a matching key-up for.
        if (arpWasEnabled) {
            arpScratch.clear();
            arpSink.out = &arpScratch;
            arpPlayer.allNotesOff(0, arpSink);
            arpPlayer.reset();
            liftArpPedal(0);
            arpSink.out = nullptr;
            midi.addEvents(arpScratch, 0, numSamples, 0);
            arpWasEnabled = false;
        }
        return;
    }

    // Nothing to do here any more: the message thread publishes straight into the player, and the
    // player's own exchange at the top of `processBlock` picks it up. `setPattern` and
    // `collectRetired` used to be called from THIS line, on the audio thread, against their
    // documented contract.

    // CAN IT SOUND AT ALL? Mode Off, or a pattern with no steps -- and the pattern browser's
    // first row is literally "--empty--", 32 End bytes, which is the row a player clicks first --
    // both make the arp correctly emit nothing. Swallowing the keys as well turns "the arp is
    // not running" into "the instrument is broken". Pass them straight through instead: the
    // worst case is then an un-arpeggiated note, which is honest and audible.
    const bool patternPlayable = arpPatternPlayable.load(std::memory_order_acquire);
    if (settings.mode == proteus::ArpMode::Off || !patternPlayable) {
        if (arpWasEnabled) {
            arpScratch.clear();
            arpSink.out = &arpScratch;
            arpPlayer.allNotesOff(0, arpSink);
            liftArpPedal(0);
            arpSink.out = nullptr;
            midi.addEvents(arpScratch, 0, numSamples, 0);
        }
        arpWasEnabled = false;
        return;
    }
    if (!arpWasEnabled) {
        // THE EDGE WHERE NOTES USED TO HANG. From the next line on, this function eats every
        // note-off in the buffer and the engine only ever hears what the pattern emits. Anything
        // the engine is sounding right now was started by a key the player is still holding, and
        // that key's key-up is about to be swallowed -- so it would never stop, and every note
        // played afterwards would pile on top of it. Release them here instead, while the key-up
        // path still works, and the arp starts from silence as the hardware's does.
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
            arpPedalDown = arpPedalDown || engine.partControllers(part).foot[0] >= 0.5f;
        releaseAllPlayedKeys();
    }
    arpWasEnabled = true;

    // The player's keys drive the arp instead of the engine. Everything else -- CCs, panic,
    // program change -- passes straight through untouched.
    //
    // EXCEPT THE SUSTAIN PEDAL, which holds the player's KEYS down and not the notes the pattern makes
    // from them. Left to reach the engine it would hold every step the arp plays, and the riff would
    // pile up into one chord until the voices ran out.
    arpScratch.clear();
    for (const juce::MidiMessageMetadata m : midi) {
        const juce::MidiMessage msg = m.getMessage();
        const int at = juce::jlimit(0, numSamples, m.samplePosition);
        const auto key = static_cast<std::size_t>(juce::jlimit(0, 127, msg.getNoteNumber()));
        if (msg.isNoteOn()) {
            if (arpKeysOnPedal[key]) arpKeysOnPedal[key] = false;     // it never went up, to the arp
            else                     arpPlayer.noteOn(msg.getNoteNumber(), msg.getVelocity(), at);
        } else if (msg.isNoteOff()) {
            if (arpPedalDown) arpKeysOnPedal[key] = true;
            else              arpPlayer.noteOff(msg.getNoteNumber(), at);
        } else if (msg.isController() && msg.getControllerNumber() == 64) {
            if (msg.getControllerValue() >= 64) arpPedalDown = true;
            else                                liftArpPedal(at);
        } else {
            if (msg.isController() && (msg.getControllerNumber() == 120 || msg.getControllerNumber() == 121
                                       || msg.getControllerNumber() == 123))
                liftArpPedal(at);
            arpScratch.addEvent(msg, at);
        }
    }

    arpSink.out     = &arpScratch;
    arpSink.channel = juce::jlimit(1, 16, settings.midiChannel == 0 ? 1 : settings.midiChannel);
    arpPlayer.processBlock(transport, numSamples, arpSink);
    arpSink.out = nullptr;

    midi.swapWith(arpScratch);
}

void ProteusEmuProcessor::drainKeyEvents(juce::MidiBuffer& buffer) noexcept
{
    const auto scope = keyFifo.read(keyFifo.getNumReady());

    // THE CHANNEL THE EDITOR'S PART SELECTOR ASKED FOR, not a hardcoded 1.
    //
    // The keys used to go out on channel 1 always, which under the default map is part 1 -- so
    // putting a patch on part 7 and pressing a key played part 1's patch instead, and the feature
    // was unusable from the plugin's own window. Routing them through the selected part's channel
    // means the on-screen keys behave exactly like a controller on that channel, stacking
    // included. Still drained when the channel is Off, so the queue cannot fill behind a part
    // that is not listening.
    const int channel = keyboardChannel.load(std::memory_order_relaxed);
    if (channel < 1 || channel > 16) return;
    const auto channelBits = static_cast<std::uint8_t>(channel - 1);

    const auto emit = [&](int start, int size) {
        for (int i = 0; i < size; ++i) {
            const KeyEvent& e = keyQueue[static_cast<std::size_t>(start + i)];
            // `addEvent` copies three bytes into storage the buffer already owns, so there is no
            // allocation here for any block the host has already sized -- and the queue is
            // bounded, so the count is too.
            const auto status = static_cast<std::uint8_t>((e.status & 0xF0u) | channelBits);
            buffer.addEvent(juce::MidiMessage(status, e.note, e.velocity), 0);
        }
    };
    emit(scope.startIndex1, scope.blockSize1);
    emit(scope.startIndex2, scope.blockSize2);
}

}  // namespace proteus::ui

// JUCE's entry point, which must be at global scope.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new proteus::ui::ProteusEmuProcessor();
}

