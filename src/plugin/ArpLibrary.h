// The arpeggiator pattern index that the browser searches.
//
// Scanning is done on a background thread and published to the message thread as one immutable
// block. Nothing here is reachable from the audio thread: the audio thread only ever sees a single
// selected `ArpPattern`, which the processor publishes separately by pointer swap.
//
// The facets are DERIVED from the step data, not read from the ROM. `docs/06-arp-taxonomy.md` is
// explicit that the ROM carries no metadata saying what a pattern suits, which is why the browser
// offers Length, Feel, Motion, Velocity and Source ROM — all five are measurable from the 32 step
// records — and does not offer a Drums / Bass / Poly / Mono menu. That menu was tested against the
// corpus and the format does not contain the information: a pattern is a list of key OFFSETS, so
// whether it sounds like a bass line or a drum part depends entirely on what preset is loaded and
// which keys the player is holding, neither of which the pattern knows.
#pragma once

#include <atomic>
#include <memory>
#include <vector>

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include "proteus/ArpPattern.h"

namespace proteus::ui {

/// How even the pattern's timing is.
enum class Feel { Straight, Syncopated, RestHeavy };

/// How far the key offsets travel. `Chromatic` means the pattern walks in semitones — three or
/// more consecutive moves of +1 or of -1 — not merely that it touches many pitch classes.
enum class Motion { Static, WithinOctave, MultiOctave, Chromatic };

/// What the pattern does with velocity.
enum class VelocityStyle { Played, Fixed, Dynamic };

struct PatternEntry {
    ArpPattern pattern{};
    std::uint64_t contentHash{ 0 };

    // Derived facets.
    int           length{ 0 };
    Feel          feel{ Feel::Straight };
    Motion        motion{ Motion::Static };
    VelocityStyle velocity{ VelocityStyle::Played };

    /// Every ROM this pattern was found in. The same factory pattern appears under several bank
    /// ids, so this is a list, not a field — and it is why de-duplication is by step content.
    juce::StringArray sourceRoms;

    [[nodiscard]] juce::String displayName() const;
};

/// An immutable snapshot. Built on a background thread, then handed to the message thread whole.
struct PatternIndex {
    std::vector<PatternEntry> entries;
    juce::StringArray roms;         ///< every ROM seen, sorted, for the Source facet
    int filesScanned{ 0 };
    int filesRejected{ 0 };         ///< failed validation; counted, never fatal
    int duplicatesCollapsed{ 0 };
    juce::String scannedPath;
};

/// Derives the facets for one pattern. Pure, so a test can check it against known factory
/// patterns without touching the filesystem.
void deriveFacets(PatternEntry& entry);

/// Scans a `banks/` root for arp dumps and builds the index, off the message thread.
///
/// A corrupt or truncated file is counted in `filesRejected` and skipped. It never fails the scan
/// and never throws: `docs/11-live-performance.md` requires a malformed bank to degrade, not die,
/// and a player plugging in a half-copied SD card mid-set must still get the patterns that parsed.
class ArpLibrary : private juce::Thread {
public:
    ArpLibrary();
    ~ArpLibrary() override;

    /// Starts a scan. Returns immediately. Any scan already running is stopped first.
    void beginScan(const juce::File& banksRoot);

    /// Called on the message thread when a scan finishes. Set before `beginScan`.
    std::function<void()> onScanFinished;

    /// The current index. Never null; empty until the first scan completes. Message thread only.
    [[nodiscard]] std::shared_ptr<const PatternIndex> getIndex() const { return index; }

    [[nodiscard]] bool isScanning() const noexcept { return scanning.load(); }
    /// 0..1, for a progress bar that does not block anything.
    [[nodiscard]] float getProgress() const noexcept { return progress.load(); }

private:
    void run() override;

    juce::File rootToScan;
    std::shared_ptr<const PatternIndex> index{ std::make_shared<PatternIndex>() };
    std::shared_ptr<const PatternIndex> pending;
    std::atomic<bool> scanning{ false };
    std::atomic<float> progress{ 0.0f };

    /// Hands the finished index to the message thread. A background thread must not touch
    /// components, and the browser is a component.
    class Notifier : public juce::AsyncUpdater {
    public:
        explicit Notifier(ArpLibrary& o) : owner(o) {}
        void handleAsyncUpdate() override;
    private:
        ArpLibrary& owner;
    };
    Notifier notifier{ *this };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArpLibrary)
};

[[nodiscard]] const char* feelName(Feel);
[[nodiscard]] const char* motionName(Motion);
[[nodiscard]] const char* velocityStyleName(VelocityStyle);

/// Abbreviated forms for the browser's list rows, where the full name truncates mid-word and
/// "Within an octav" tells the player less than "<=1 oct" does. The facet dropdowns keep the long
/// names, because there the label has room and precision is worth more.
[[nodiscard]] const char* motionNameShort(Motion);
[[nodiscard]] const char* feelNameShort(Feel);

}  // namespace proteus::ui
