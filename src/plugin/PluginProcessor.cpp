#include "PluginProcessor.h"

#include "ParameterLayout.h"
#include "PluginEditor.h"

namespace proteus::ui {

namespace {
constexpr const char* kStateRoot    = "ProteusEmuState";
constexpr const char* kBanksRootKey = "banksRoot";
constexpr const char* kPatternKey   = "arpPattern";
constexpr const char* kVersionKey   = "stateVersion";
}  // namespace

ProteusEmuProcessor::ProteusEmuProcessor()
    : AudioProcessor(BusesProperties().withOutput("Out", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "params", buildParameterLayout())
{
    editPattern = makeDefaultPattern();
    publishedSlots[0] = editPattern;
    publishedSlots[1] = editPattern;

    viewState.setProperty("page", 0, nullptr);
    viewState.setProperty("layer", 0, nullptr);
    viewState.setProperty("step", 0, nullptr);
    viewState.setProperty("stepPage", 0, nullptr);
    viewState.setProperty("arpField", 0, nullptr);
}

ProteusEmuProcessor::~ProteusEmuProcessor() = default;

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
    // Stereo or mono out, and nothing in. A host that offers something else gets a clean no
    // rather than a plugin that loads and then produces nothing anybody expected.
    const auto& out = layout.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono())
        return false;
    return layout.getMainInputChannels() == 0;
}

void ProteusEmuProcessor::prepareToPlay(double, int)
{
    telemetry.reset();
    telemetry.voiceLimit.store(
        juce::roundToInt(apvts.getRawParameterValue(
            scopeParamId(params::Scope::Global, "engine", "voice_limit"))->load()),
        std::memory_order_relaxed);
}

void ProteusEmuProcessor::releaseResources()
{
    telemetry.reset();
}

void ProteusEmuProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;

    // Denormals are flushed for the whole block, before anything else. One denormal storm mid-set
    // is indistinguishable from a crash (docs/11-live-performance.md).

    for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
        buffer.clear(ch, 0, buffer.getNumSamples());

    // There is no voice engine on this branch, so the output is silence. This is a real clear, not
    // a placeholder that will later be forgotten: when the engine lands it renders into this
    // buffer and the metering below starts reading something other than zero.
    buffer.clear();

    // MIDI passes straight through. The arpeggiator produces no notes yet; when it does, it will
    // add them here. Clearing the buffer instead would eat the player's own notes, which is worse
    // than silence because it looks like the plugin is broken rather than unfinished.
    juce::ignoreUnused(midi);

    // --- telemetry -----------------------------------------------------------------------
    // Relaxed atomic stores only. No allocation, no locks, no IO, nothing that can block.
    float peakL = 0.0f, peakR = 0.0f;
    if (buffer.getNumChannels() > 0)
        peakL = buffer.getMagnitude(0, 0, buffer.getNumSamples());
    if (buffer.getNumChannels() > 1)
        peakR = buffer.getMagnitude(1, 0, buffer.getNumSamples());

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

juce::AudioProcessorEditor* ProteusEmuProcessor::createEditor()
{
    return new ProteusEmuEditor(*this);
}

// ---------------------------------------------------------------------------------------------
// Pattern publication
// ---------------------------------------------------------------------------------------------
void ProteusEmuProcessor::publishPattern()
{
    // Write the slot the audio thread is NOT reading, then flip. A trivially copyable 164-byte
    // struct, so the copy cannot allocate or throw.
    const int target = 1 - liveSlot.load(std::memory_order_relaxed);
    publishedSlots[static_cast<std::size_t>(target)] = editPattern;
    liveSlot.store(target, std::memory_order_release);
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
    {
        const juce::ScopedLock sl(pathLock);
        banksRoot = dir;
        loadMessage = "Scanning " + dir.getFileName() + "...";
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

juce::String ProteusEmuProcessor::getLoadMessage() const
{
    const juce::ScopedLock sl(pathLock);
    return loadMessage;
}

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------
void ProteusEmuProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    juce::ValueTree root{ kStateRoot };
    root.setProperty(kVersionKey, params::kStateVersion, nullptr);
    root.appendChild(apvts.copyState(), nullptr);
    root.appendChild(viewState.createCopy(), nullptr);

    root.setProperty(kBanksRootKey, getBanksRoot().getFullPathName(), nullptr);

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
        apvts.replaceState(root);
        return;
    }
    if (!root.hasType(kStateRoot)) return;

    // The version is read but not enforced. A newer file opened in an older build should load
    // what it understands rather than refuse: refusing is the failure mode that ends a set.
    const int version = root.getProperty(kVersionKey, 0);
    juce::ignoreUnused(version);

    if (auto params = root.getChildWithName("params"); params.isValid())
        apvts.replaceState(params);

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

    if (root.hasProperty(kBanksRootKey)) {
        const juce::File dir{ root.getProperty(kBanksRootKey).toString() };
        if (dir.isDirectory()) setBanksRoot(dir);
    }

    if (onPatternChanged) onPatternChanged();
}

}  // namespace proteus::ui

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new proteus::ui::ProteusEmuProcessor();
}
