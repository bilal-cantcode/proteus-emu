#include "ArpLibrary.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "proteus/PresetArp.h"
#include "proteus/Sysex.h"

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

const PresetArpEntry* findPresetArp(const PatternIndex& index, const juce::String& presetName,
                                    const juce::String& preferredRom)
{
    const auto it = index.presetArpByName.find(presetName);
    if (it == index.presetArpByName.end()) return nullptr;

    const PresetArpEntry* first = &index.presetArps[it->second];
    if (preferredRom.isEmpty()) return first;

    // A tie between ROMs is rare and almost always harmless, but when the caller knows which ROM
    // is loaded, taking that ROM's copy is free and strictly more correct.
    for (const auto& e : index.presetArps)
        if (e.presetName == presetName && e.rom == preferredRom) return &e;
    return first;
}

// ---------------------------------------------------------------------------------------------

ArpLibrary::ArpLibrary() : juce::Thread("proteus-arp-scan") {}

ArpLibrary::~ArpLibrary()
{
    notifier.cancelPendingUpdate();
    // Waits, never kills: a thread killed while it holds the allocator's lock takes the host with it.
    // `run` looks at the exit flag on every file, so the wait is one file long.
    stopThread(-1);
    notifier.cancelPendingUpdate();
}

void ArpLibrary::beginScan(const juce::File& banksRoot)
{
    stopThread(-1);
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
        for (const auto& found : juce::RangedDirectoryIterator(syxRoot, true, "*.syx", juce::File::findFiles)) {
            if (threadShouldExit()) return;      // 16,000 files take seconds on a busy machine
            files.add(found.getFile());
        }

    std::map<std::uint64_t, std::size_t> byContent;
    // (ROM, pattern slot) -> entry index, so a preset's pattern NUMBER can be resolved to the
    // pattern it actually names. De-duplication collapses identical patterns across ROMs, so the
    // surviving entry's own `slot` is only one of the slots it answers to — this map is what
    // remembers the rest, and without it a preset's pattern index resolves to the wrong phrase
    // whenever the de-duplicated representative came from another ROM.
    std::map<std::pair<juce::String, std::uint16_t>, std::size_t> bySlot;
    std::vector<juce::File> presetFiles;

    const int total = juce::jmax(1, files.size());
    int done = 0;

    for (const auto& file : files) {
        if (threadShouldExit()) return;

        ++done;
        if ((done & 63) == 0) progress.store(static_cast<float>(done) / static_cast<float>(total));

        // Every arp dump is exactly 285 bytes and every preset dump exactly 1615. A preset dump
        // is collected for the second pass below rather than skipped: it is where the preset's
        // OWN arpeggiator settings live, and the `.exb` the plugin plays has none.
        if (file.getSize() == static_cast<juce::int64>(sysex::kPresetFileSize)) {
            presetFiles.push_back(file);
            continue;
        }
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
            bySlot.emplace(std::make_pair(rom, pattern.slot), existing->second);
            continue;
        }

        PatternEntry entry;
        entry.pattern = pattern;
        entry.contentHash = hash;
        entry.sourceRoms.add(rom);
        deriveFacets(entry);

        byContent.emplace(hash, built->entries.size());
        bySlot.emplace(std::make_pair(rom, pattern.slot), built->entries.size());
        built->entries.push_back(std::move(entry));
    }

    // -----------------------------------------------------------------------------------------
    // Second pass: the preset dumps, for the arpeggiator block each preset carries.
    //
    // 11,904 files of 1,615 bytes is about 19 MB of reads. It happens once, on this background
    // thread, and the result is published whole — the same contract the pattern pass has always
    // had. `PresetRecord` is 1.7 kB and lives on the stack here rather than being allocated per
    // file.
    // -----------------------------------------------------------------------------------------
    for (const auto& file : presetFiles) {
        if (threadShouldExit()) return;

        juce::MemoryBlock block;
        if (!file.loadFileAsData(block)
            || block.getSize() != sysex::kPresetFileSize) { ++built->presetsRejected; continue; }

        sysex::PresetRecord record{};
        PresetArpSettings   settings{};
        const auto status = parsePresetArp(
            std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(block.getData()),
                                          block.getSize()),
            record, settings);
        if (status != sysex::Status::Ok) { ++built->presetsRejected; continue; }

        ++built->presetsScanned;

        // The ROM is the folder above `presets/`, matching how the pattern pass reads it.
        const auto rom = file.getParentDirectory().getFileName() == "presets"
                             ? file.getParentDirectory().getParentDirectory().getFileName()
                             : file.getParentDirectory().getFileName();

        PresetArpEntry pe;
        pe.presetName   = juce::String(record.name).trimEnd();
        pe.rom          = rom;
        pe.presetNumber = record.presetNumber;
        pe.settings     = settings;

        if (settings.playsStoredPattern()) {
            ++built->presetsWithArpOn;
            const auto hit = bySlot.find(std::make_pair(rom, settings.pattern));
            if (hit != bySlot.end()) {
                pe.patternEntry = static_cast<int>(hit->second);
                built->entries[hit->second].stockFor.addIfNotAlreadyThere(
                    rom + " / " + pe.presetName);
            }
        }

        built->presetArpByName.emplace(pe.presetName, built->presetArps.size());
        built->presetArps.push_back(std::move(pe));
    }

    for (const auto& e : built->entries)
        for (const auto& rom : e.sourceRoms)
            built->roms.addIfNotAlreadyThere(rom);
    built->roms.sort(true);

    // SORTING MOVES THE ENTRIES, and `PresetArpEntry::patternEntry` is an index into them. Sorting
    // first and resolving afterwards would be simpler but would need the slot map rebuilt against
    // the new order; remapping is cheaper and, more to the point, it cannot be forgotten the next
    // time somebody changes the sort. Without this every preset would load a pattern chosen by
    // alphabetical accident, which is precisely the class of bug the old `entries.front()` check
    // shipped on.
    std::vector<std::size_t> oldToNew(built->entries.size());
    {
        std::vector<std::size_t> order(built->entries.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(),
                  [&](std::size_t a, std::size_t b) {
                      const auto& ea = built->entries[a];
                      const auto& eb = built->entries[b];
                      const auto an = ea.displayName(), bn = eb.displayName();
                      const int c = an.compareIgnoreCase(bn);
                      return c != 0 ? c < 0 : ea.contentHash < eb.contentHash;
                  });
        std::vector<PatternEntry> sorted;
        sorted.reserve(order.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            oldToNew[order[i]] = i;
            sorted.push_back(std::move(built->entries[order[i]]));
        }
        built->entries = std::move(sorted);
    }
    for (auto& pe : built->presetArps)
        if (pe.patternEntry >= 0)
            pe.patternEntry = static_cast<int>(oldToNew[static_cast<std::size_t>(pe.patternEntry)]);

    progress.store(1.0f);
    pending = built;
    notifier.triggerAsyncUpdate();
}

}  // namespace proteus::ui
