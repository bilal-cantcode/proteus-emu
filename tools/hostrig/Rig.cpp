#include "Rig.h"

#include "SyntheticBank.h"
#include "proteus/ParameterIds.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#if defined(__APPLE__)
  #include <mach/mach.h>
#else
  #include <unistd.h>
#endif

namespace proteus::rig {

namespace {
const char* verdictWord(Verdict v)
{
    switch (v) {
        case Verdict::Pass:    return "PASS";
        case Verdict::Fail:    return "FAIL";
        case Verdict::Pending: return "PENDING";
    }
    return "PENDING";
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------------------------
void Report::add(std::string id, Verdict v, std::string detail)
{
    if (v == Verdict::Fail)    ++failures_;
    if (v == Verdict::Pending) ++pendings_;

    // One grep-able line per verdict. scripts/qa/live-bar.sh parses exactly this shape, so the
    // bar reads the rig's own measurement rather than re-deciding it in bash.
    std::printf("RESULT %-34s %-8s %s\n", id.c_str(), verdictWord(v), detail.c_str());
    std::fflush(stdout);

    results_.push_back(Result{ std::move(id), v, std::move(detail) });
}

void Report::note(const std::string& text)
{
    std::printf("  note    %s\n", text.c_str());
    std::fflush(stdout);
}

void Report::writeJson(const juce::File& file) const
{
    juce::DynamicObject::Ptr root{ new juce::DynamicObject() };
    juce::Array<juce::var> items;
    for (const auto& r : results_) {
        juce::DynamicObject::Ptr o{ new juce::DynamicObject() };
        o->setProperty("id", juce::String(r.id));
        o->setProperty("verdict", juce::String(verdictWord(r.verdict)));
        o->setProperty("detail", juce::String(r.detail));
        items.add(juce::var{ o.get() });
    }
    root->setProperty("results", items);
    root->setProperty("failures", failures_);
    root->setProperty("pendings", pendings_);
    root->setProperty("host", juce::SystemStats::getOperatingSystemName()
                                  + " " + juce::SystemStats::getCpuModel());
    root->setProperty("cores", juce::SystemStats::getNumCpus());
    file.getParentDirectory().createDirectory();
    file.replaceWithText(juce::JSON::toString(juce::var{ root.get() }));
}

// ---------------------------------------------------------------------------------------------
// Play head
// ---------------------------------------------------------------------------------------------
juce::Optional<juce::AudioPlayHead::PositionInfo> RigPlayHead::getPosition() const
{
    PositionInfo info;
    info.setIsPlaying(playing);
    info.setBpm(bpm);
    info.setPpqPosition(ppq);
    info.setTimeInSamples(samplePosition);
    return info;
}

void RigPlayHead::advance(int numSamples, double sr) noexcept
{
    if (!playing || sr <= 0.0) return;
    samplePosition += numSamples;
    ppq += (static_cast<double>(numSamples) / sr) * (bpm / 60.0);
}

// ---------------------------------------------------------------------------------------------
// RenderStats
// ---------------------------------------------------------------------------------------------
void RenderStats::merge(const RenderStats& o) noexcept
{
    if (o.lastNonZeroSample >= 0) lastNonZeroSample = samples + o.lastNonZeroSample;
    blocks       += o.blocks;
    samples      += o.samples;
    peak          = std::max(peak, o.peak);
    nonFinite    += o.nonFinite;
    subnormal    += o.subnormal;
    silentBlocks += o.silentBlocks;
    sumSquares   += o.sumSquares;
    for (int c = 0; c < 2; ++c) { sumSquaresCh[c] += o.sumSquaresCh[c]; sumCountCh[c] += o.sumCountCh[c]; }
    sumCount     += o.sumCount;
    totalSeconds += o.totalSeconds;
    worstBlockSeconds = std::max(worstBlockSeconds, o.worstBlockSeconds);
}

double RenderStats::worstLoad(double sr, int bs) const noexcept
{
    if (sr <= 0.0 || bs <= 0) return 0.0;
    return worstBlockSeconds / (static_cast<double>(bs) / sr);
}

double RenderStats::meanLoad(double sr) const noexcept
{
    if (sr <= 0.0 || samples == 0) return 0.0;
    return totalSeconds / (static_cast<double>(samples) / sr);
}

// ---------------------------------------------------------------------------------------------
// Synthetic corpus
//
// Each bank gets its own directory with an `exb/` child, because that is the shape the plugin's
// resolver walks (src/plugin/PluginProcessor.cpp: the folder holds exb/ and syx/). The banks
// differ from one another in preset count and zone layout, so cycling between them is a real
// preset change and not the same bytes re-read.
// ---------------------------------------------------------------------------------------------
SyntheticCorpus::SyntheticCorpus(const juce::File& root, int count) : root_(root)
{
    root_.createDirectory();

    for (int i = 0; i < count; ++i) {
        auto dir = root_.getChildFile("bank" + juce::String(i));
        auto exb = dir.getChildFile("exb");
        auto pool = exb.getChildFile("SamplePool");
        pool.createDirectory();

        // Four samples, four zones per layer, every zone covering the whole keyboard, so one
        // note lights up every layer at once. That is what "all layers sounding" means for a
        // worst case, and it is the same shape tests/rt/test_rt_audio_path.cpp uses.
        const juce::String stem = "QARIG" + juce::String(i);
        for (std::uint16_t id = 1; id <= 4; ++id) {
            qa::SampleSpec sample;
            sample.id          = id;
            sample.frames      = 24000;      // long enough to sustain across many blocks
            sample.sampleRate  = 44100;
            sample.channelCode = 1;
            sample.loopEnabled = true;
            sample.name        = "QA SAMPLE";

            const auto bytes = qa::buildEblSplitFile(sample);
            // `<stem>SL<ddd>.ebl` inside `SamplePool/`, which is where
            // proteus::SamplePool looks for a one-file-per-sample pool.
            const auto name = stem + "SL" + juce::String(static_cast<int>(id)).paddedLeft('0', 3)
                            + ".ebl";
            pool.getChildFile(name).replaceWithData(bytes.data(), bytes.size());
        }

        qa::ExbSpec spec;
        spec.presets         = 2 + i;          // distinct per bank, so a change really changes
        spec.layersPerPreset = 4;
        spec.zones           = { qa::ZoneSpec{ 1, 60, 2, 0, 127, 0, 127 },
                                 qa::ZoneSpec{ 2, 60, 2, 0, 127, 0, 127 },
                                 qa::ZoneSpec{ 3, 60, 2, 0, 127, 0, 127 },
                                 qa::ZoneSpec{ 4, 60, 2, 0, 127, 0, 127 } };
        spec.declaredSamplesPerFile = { 1, 2, 3, 4 };

        const auto exbBytes = qa::buildExb(spec);
        exb.getChildFile(stem + ".exb").replaceWithData(exbBytes.data(), exbBytes.size());

        dirs_.push_back(dir);
    }
}

SyntheticCorpus::~SyntheticCorpus()
{
    root_.deleteRecursively();
}

// ---------------------------------------------------------------------------------------------
// Rig
// ---------------------------------------------------------------------------------------------
Rig::Rig(const juce::File& bankDir)
{
    // PROTEUS_BANK is read in the processor's constructor, so it has to be set before the
    // instance exists. That hook is already in the plugin for exactly this purpose: a shipped
    // build must not have a path to anybody's E-MU data compiled into it.
    if (bankDir != juce::File{})
        ::setenv("PROTEUS_BANK", bankDir.getFullPathName().toRawUTF8(), 1);
    else
        ::unsetenv("PROTEUS_BANK");

    proc_ = std::make_unique<proteus::ui::ProteusEmuProcessor>();
    proc_->setPlayHead(&playHead_);
    prepare(sampleRate_, blockSize_);
}

Rig::~Rig()
{
    if (proc_ != nullptr) {
        proc_->setPlayHead(nullptr);
        proc_->releaseResources();
    }
    proc_.reset();
}

void Rig::pump(int ms)
{
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
        mm->runDispatchLoopUntil(ms);
    else
        juce::Thread::sleep(ms);
}

bool Rig::waitForBank(int timeoutMs, juce::String& message)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<std::uint32_t>(timeoutMs);
    for (;;) {
        message = proc_->getLoadMessage();
        // The loader's success text is `<name>, preset N "<title>", M presets, X/Y samples`.
        // Every failure text is of a different shape, so this match is the published-or-not
        // question and not a guess.
        if (message.contains(", preset ")) return true;
        if (juce::Time::getMillisecondCounter() > deadline) return false;
        pump(20);
    }
}

void Rig::prepare(double sr, int bs)
{
    sampleRate_ = sr;
    blockSize_  = bs;
    buffer_.setSize(2, bs, false, true, true);
    proc_->setRateAndBufferSizeDetails(sr, bs);
    proc_->prepareToPlay(sr, bs);
}

void Rig::release()
{
    proc_->releaseResources();
}

void Rig::noteOn(int note, int velocity, int offset)
{
    pending_.addEvent(juce::MidiMessage::noteOn(1, note, static_cast<std::uint8_t>(velocity)), offset);
}

void Rig::noteOff(int note, int offset)
{
    pending_.addEvent(juce::MidiMessage::noteOff(1, note), offset);
}

void Rig::cc(int controller, int value, int offset)
{
    pending_.addEvent(juce::MidiMessage::controllerEvent(1, controller, value), offset);
}

void Rig::noteOnCh(int channel, int note, int velocity, int offset)
{
    pending_.addEvent(juce::MidiMessage::noteOn(juce::jlimit(1, 16, channel), note,
                                                static_cast<std::uint8_t>(velocity)), offset);
}

void Rig::noteOffCh(int channel, int note, int offset)
{
    pending_.addEvent(juce::MidiMessage::noteOff(juce::jlimit(1, 16, channel), note), offset);
}

void Rig::ccCh(int channel, int controller, int value, int offset)
{
    pending_.addEvent(
        juce::MidiMessage::controllerEvent(juce::jlimit(1, 16, channel), controller, value),
        offset);
}

void Rig::chordOn(int lowest, int count, int velocity)
{
    for (int i = 0; i < count; ++i) noteOn(juce::jlimit(0, 127, lowest + i), velocity);
}

void Rig::chordOff(int lowest, int count)
{
    for (int i = 0; i < count; ++i) noteOff(juce::jlimit(0, 127, lowest + i));
}

void Rig::chordOnCh(int channel, int lowest, int count, int velocity)
{
    for (int i = 0; i < count; ++i) noteOnCh(channel, juce::jlimit(0, 127, lowest + i), velocity);
}

void Rig::chordOffCh(int channel, int lowest, int count)
{
    for (int i = 0; i < count; ++i) noteOffCh(channel, juce::jlimit(0, 127, lowest + i));
}

double RenderStats::rms() const noexcept
{
    return sumCount > 0 ? std::sqrt(sumSquares / static_cast<double>(sumCount)) : 0.0;
}

double RenderStats::balance() const noexcept
{
    const double l = sumCountCh[0] > 0 ? std::sqrt(sumSquaresCh[0] / static_cast<double>(sumCountCh[0])) : 0.0;
    const double r = sumCountCh[1] > 0 ? std::sqrt(sumSquaresCh[1] / static_cast<double>(sumCountCh[1])) : 0.0;
    const double sum = l + r;
    return sum > 1.0e-12 ? (l - r) / sum : 0.0;
}

RenderStats Rig::renderBlocks(int blocks)
{
    RenderStats stats;
    stats.blocks  = blocks;
    stats.samples = blocks * blockSize_;
    blockTimes.clear();
    blockTimes.reserve(static_cast<std::size_t>(blocks));

    for (int b = 0; b < blocks; ++b) {
        buffer_.clear();
        juce::MidiBuffer midi;
        midi.swapWith(pending_);

        const auto t0 = std::chrono::steady_clock::now();
        proc_->processBlock(buffer_, midi);
        const auto t1 = std::chrono::steady_clock::now();

        const double seconds = std::chrono::duration<double>(t1 - t0).count();
        stats.totalSeconds += seconds;
        stats.worstBlockSeconds = std::max(stats.worstBlockSeconds, seconds);
        blockTimes.push_back(seconds);

        float blockPeak = 0.0f;
        for (int ch = 0; ch < buffer_.getNumChannels(); ++ch) {
            const float* p = buffer_.getReadPointer(ch);
            if (capture != nullptr) capture->insert(capture->end(), p, p + blockSize_);
            for (int s = 0; s < blockSize_; ++s) {
                const float v = p[s];
                if (!std::isfinite(v)) { ++stats.nonFinite; continue; }
                // A subnormal that reached the output means it was never flushed. FTZ turns
                // these into zero, so a non-zero count here is the measurement, not a proxy.
                if (v != 0.0f && std::fpclassify(v) == FP_SUBNORMAL) ++stats.subnormal;
                const float a = std::abs(v);
                if (a > blockPeak) blockPeak = a;
                stats.sumSquares += static_cast<double>(v) * static_cast<double>(v);
                ++stats.sumCount;
                if (ch < 2) {
                    stats.sumSquaresCh[ch] += static_cast<double>(v) * static_cast<double>(v);
                    ++stats.sumCountCh[ch];
                }
                if (v != 0.0f) stats.lastNonZeroSample = b * blockSize_ + s;
            }
        }
        if (blockPeak == 0.0f) ++stats.silentBlocks;
        stats.peak = std::max(stats.peak, blockPeak);

        playHead_.advance(blockSize_, sampleRate_);
    }
    return stats;
}

bool Rig::setParam(const juce::String& id, float value01)
{
    if (auto* p = proc_->getState().getParameter(id)) {
        p->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, value01));
        return true;
    }
    return false;
}

bool Rig::setParamValue(const juce::String& id, float value)
{
    if (auto* p = proc_->getState().getParameter(id)) {
        p->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, p->convertTo0to1(value)));
        return true;
    }
    return false;
}

float Rig::getParam(const juce::String& id) const
{
    if (auto* p = proc_->getState().getParameter(id)) return p->getValue();
    return -1.0f;
}

int Rig::activeVoices() const
{
    return proc_->getTelemetry().activeVoices.load(std::memory_order_relaxed);
}

juce::String machineDescription()
{
    auto model = juce::SystemStats::getCpuModel().trim();
    if (model.isEmpty()) model = juce::SystemStats::getCpuVendor().trim();
    if (model.isEmpty()) {
        // Nothing usable from JUCE on this target. The OS name plus the architecture is still
        // enough to tell an arm64 Linux figure from an x86_64 one, which is the distinction that
        // matters when somebody is deciding whether a number applies to their Pi.
        model = juce::SystemStats::getOperatingSystemName() + " "
              + (juce::SystemStats::isOperatingSystem64Bit() ? "64-bit" : "32-bit")
#if defined(__aarch64__) || defined(_M_ARM64)
              + " arm64";
#elif defined(__x86_64__) || defined(_M_X64)
              + " x86_64";
#else
              + " (unknown architecture)";
#endif
    }
    return model + ", " + juce::String(juce::SystemStats::getNumCpus()) + " cores";
}

// ---------------------------------------------------------------------------------------------
std::size_t residentBytes()
{
#if defined(__APPLE__)
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return static_cast<std::size_t>(info.resident_size);
#else
    std::FILE* f = std::fopen("/proc/self/statm", "r");
    if (f == nullptr) return 0;
    long total = 0, resident = 0;
    const int read = std::fscanf(f, "%ld %ld", &total, &resident);
    std::fclose(f);
    if (read != 2) return 0;
    const long page = sysconf(_SC_PAGESIZE);
    return static_cast<std::size_t>(resident) * static_cast<std::size_t>(page > 0 ? page : 4096);
#endif
}

}  // namespace proteus::rig
