#include "ArpLibrary.h"

#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace proteus::ui {

namespace {

/// Duration indices whose note value is dotted or a triplet, read off `kArpDurationNames`
/// rather than hard-coded, so the one open question at index 14 cannot drift out of sync here.
bool durationIsUneven(std::uint8_t dur)
{
    if (dur < kArpDurMin || dur > kArpDurMax) return false;
    const juce::String name{ kArpDurationNames[dur] };
    return name.endsWithChar('t') || name.endsWithChar('d');
}

}  // namespace

juce::String PatternEntry::displayName() const
{
    return juce::String(pattern.name).trim();
}

const char* feelName(Feel f)
{
    switch (f) {
        case Feel::Straight:   return "Straight";
        case Feel::Syncopated: return "Syncopated";
        case Feel::RestHeavy:  return "Rest-heavy";
    }
    return "?";
}

const char* motionName(Motion m)
{
    switch (m) {
        case Motion::Static:       return "Static";
        case Motion::WithinOctave: return "Within an octave";
        case Motion::MultiOctave:  return "Multi-octave";
        case Motion::Chromatic:    return "Chromatic";
    }
    return "?";
}

const char* motionNameShort(Motion m)
{
    switch (m) {
        case Motion::Static:       return "static";
        case Motion::WithinOctave: return "<=1 oct";
        case Motion::MultiOctave:  return "multi-oct";
        case Motion::Chromatic:    return "chromatic";
    }
    return "?";
}

const char* feelNameShort(Feel f)
{
    switch (f) {
        case Feel::Straight:   return "straight";
        case Feel::Syncopated: return "synco";
        case Feel::RestHeavy:  return "rests";
    }
    return "?";
}

const char* velocityStyleName(VelocityStyle v)
{
    switch (v) {
        case VelocityStyle::Played:  return "Played";
        case VelocityStyle::Fixed:   return "Fixed";
        case VelocityStyle::Dynamic: return "Dynamic";
    }
    return "?";
}

void deriveFacets(PatternEntry& entry)
{
    const auto& p = entry.pattern;
    entry.length = p.length;

    int notes = 0, rests = 0, ties = 0;
    int minKey = 127, maxKey = -127;
    std::vector<int> offsets;           // note offsets in play order, for the chromatic test
    std::set<std::uint8_t> durations;
    std::set<int> velocities;
    bool anyPlayed = false, anyFixed = false, anyUneven = false;

    for (int i = 0; i < entry.length; ++i) {
        const auto& s = p.steps[i];

        if (s.key == kArpKeyRest) { ++rests; }
        else if (s.key == kArpKeyTie) { ++ties; }
        else if (s.key == kArpKeySkip) { continue; }  // consumes no time; contributes nothing
        else if (arpKeyIsNote(s.key)) {
            ++notes;
            minKey = juce::jmin(minKey, static_cast<int>(s.key));
            maxKey = juce::jmax(maxKey, static_cast<int>(s.key));
            offsets.push_back(s.key);

            if (s.vel == 0) anyPlayed = true;
            else { anyFixed = true; velocities.insert(s.vel); }
        }

        durations.insert(s.dur);
        if (durationIsUneven(s.dur)) anyUneven = true;
    }

    const int timed = notes + rests + ties;

    // --- Feel -------------------------------------------------------------------------------
    // Rest-heavy wins over syncopated: if a third of the pattern is silence that is the first
    // thing a player notices about it, whatever the surviving notes do.
    if (timed > 0 && static_cast<float>(rests + ties) / static_cast<float>(timed) >= 0.34f)
        entry.feel = Feel::RestHeavy;
    else if (anyUneven || durations.size() > 1)
        entry.feel = Feel::Syncopated;
    else
        entry.feel = Feel::Straight;

    // --- Motion ------------------------------------------------------------------------------
    // Heuristics over measured step data, in the spirit of docs/06-arp-taxonomy.md: derived, not
    // hand-classified, and deliberately coarse. Chromatic is tested first because a chromatic run
    // is often also multi-octave, and the narrower label is the more useful one.
    //
    // Chromatic means the pattern actually WALKS in semitones: three or more consecutive moves all
    // of +1, or all of -1. Counting distinct pitch classes instead looks equivalent and is not —
    // the factory pattern `5ths` stacks fifths across 25 semitones and touches eight pitch classes
    // without ever moving by one, and calling that chromatic would be wrong in the browser in a
    // way a player would notice the moment they auditioned it.
    int longestRun = 0, currentRun = 0, lastDelta = 0;
    for (std::size_t i = 1; i < offsets.size(); ++i) {
        const int delta = offsets[i] - offsets[i - 1];
        if (delta == 1 || delta == -1) {
            currentRun = (delta == lastDelta) ? currentRun + 1 : 1;
            lastDelta = delta;
        } else {
            currentRun = 0;
            lastDelta = 0;
        }
        longestRun = juce::jmax(longestRun, currentRun);
    }

    if (notes == 0) {
        entry.motion = Motion::Static;
    } else {
        const int span = maxKey - minKey;
        if (longestRun >= 3)  entry.motion = Motion::Chromatic;
        else if (span > 12)   entry.motion = Motion::MultiOctave;
        else if (span > 0)    entry.motion = Motion::WithinOctave;
        else                  entry.motion = Motion::Static;
    }

    // --- Velocity ----------------------------------------------------------------------------
    // `ply` (stored as 0) means "use the played velocity", so a pattern that is all `ply` responds
    // to the player and a pattern with fixed values overrides them. A mix is dynamic because the
    // player's touch gets through on some steps and not others.
    if (anyPlayed && anyFixed)           entry.velocity = VelocityStyle::Dynamic;
    else if (velocities.size() > 1)      entry.velocity = VelocityStyle::Dynamic;
    else if (anyFixed)                   entry.velocity = VelocityStyle::Fixed;
    else                                 entry.velocity = VelocityStyle::Played;
}

// ---------------------------------------------------------------------------------------------

ArpLibrary::ArpLibrary() : juce::Thread("proteus-arp-scan") {}

ArpLibrary::~ArpLibrary()
{
    notifier.cancelPendingUpdate();
    stopThread(4000);
}

void ArpLibrary::beginScan(const juce::File& banksRoot)
{
    stopThread(4000);
    rootToScan = banksRoot;
    progress.store(0.0f);
    scanning.store(true);
    startThread(juce::Thread::Priority::background);
}

void ArpLibrary::Notifier::handleAsyncUpdate()
{
    if (owner.pending != nullptr) {
        owner.index = owner.pending;
        owner.pending.reset();
    }
    owner.scanning.store(false);
    if (owner.onScanFinished) owner.onScanFinished();
}

void ArpLibrary::run()
{
    auto built = std::make_shared<PatternIndex>();
    built->scannedPath = rootToScan.getFullPathName();

    // `PROTEUS_TEST_BANKS` points at the banks root, which holds `exb/` and `syx/`. Accept either
    // the root or the `syx/` folder itself, because a player who picks the folder they can see is
    // not wrong.
    auto syxRoot = rootToScan.getChildFile("syx");
    if (!syxRoot.isDirectory()) syxRoot = rootToScan;

    juce::Array<juce::File> files;
    if (syxRoot.isDirectory())
        syxRoot.findChildFiles(files, juce::File::findFiles, true, "*.syx");

    std::map<std::uint64_t, std::size_t> byContent;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(kArpFileSize);

    const int total = juce::jmax(1, files.size());
    int done = 0;

    for (const auto& file : files) {
        if (threadShouldExit()) return;

        ++done;
        if ((done & 63) == 0) progress.store(static_cast<float>(done) / static_cast<float>(total));

        // Every arp dump is exactly 285 bytes. Anything else is a preset dump or something else
        // entirely, and is skipped silently rather than counted as a rejection — it was never
        // claiming to be a pattern.
        if (file.getSize() != static_cast<juce::int64>(kArpFileSize)) continue;

        juce::MemoryBlock block;
        if (!file.loadFileAsData(block)) { ++built->filesRejected; continue; }
        if (block.getSize() != kArpFileSize) { ++built->filesRejected; continue; }

        ++built->filesScanned;

        ArpPattern pattern{};
        const auto status = parseArp(
            std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(block.getData()),
                                          block.getSize()),
            pattern);

        if (status != sysex::Status::Ok) { ++built->filesRejected; continue; }

        // The source ROM is the folder above `arps/`: banks/syx/MP-7/arps/15-0038-....syx
        auto rom = file.getParentDirectory().getFileName() == "arps"
                       ? file.getParentDirectory().getParentDirectory().getFileName()
                       : file.getParentDirectory().getFileName();

        const auto hash = arpContentHash(pattern);
        const auto existing = byContent.find(hash);
        if (existing != byContent.end()) {
            ++built->duplicatesCollapsed;
            built->entries[existing->second].sourceRoms.addIfNotAlreadyThere(rom);
            continue;
        }

        PatternEntry entry;
        entry.pattern = pattern;
        entry.contentHash = hash;
        entry.sourceRoms.add(rom);
        deriveFacets(entry);

        byContent.emplace(hash, built->entries.size());
        built->entries.push_back(std::move(entry));
    }

    for (const auto& e : built->entries)
        for (const auto& rom : e.sourceRoms)
            built->roms.addIfNotAlreadyThere(rom);
    built->roms.sort(true);

    std::sort(built->entries.begin(), built->entries.end(),
              [](const PatternEntry& a, const PatternEntry& b) {
                  const auto an = a.displayName(), bn = b.displayName();
                  const int c = an.compareIgnoreCase(bn);
                  return c != 0 ? c < 0 : a.contentHash < b.contentHash;
              });

    progress.store(1.0f);
    pending = built;
    notifier.triggerAsyncUpdate();
}

}  // namespace proteus::ui
