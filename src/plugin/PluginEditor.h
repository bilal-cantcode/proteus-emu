// The editor shell: top bar, page switch, and the timer that reads UI telemetry.
//
// Resizable with a `ComponentBoundsConstrainer`, legible down to 800x480 and up to Retina.
// Bank loading is `FileChooser::launchAsync` and nothing else — a modal dialog freezes the host,
// and `docs/11-live-performance.md` forbids anything that blocks the UI thread waiting for IO.
#pragma once

#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
// MidiKeyboardComponent and MidiKeyboardState live here, not in juce_audio_processors. The module
// was already linked; only the header was missing, and the error it gives is "no type named
// MidiKeyboardComponent in namespace juce", which reads like a missing library.
#include <juce_audio_utils/juce_audio_utils.h>

#include "gui/Panels.h"
#include "gui/PresetTreePanel.h"
#include "gui/ArpPage.h"
#include "gui/ProteusLookAndFeel.h"
#include "gui/SynthPage.h"
#include "gui/Widgets.h"

namespace proteus::ui {

class ProteusEmuProcessor;

class ProteusEmuEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit ProteusEmuEditor(ProteusEmuProcessor&);
    ~ProteusEmuEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    /// Hands the computer keyboard back to the on-screen keys on a click anywhere in the editor
    /// except a text box. See the note where the mouse listener is registered.
    void mouseDown(const juce::MouseEvent&) override;
    /// Z and X move the computer-keyboard octave. JUCE's MidiKeyboardComponent maps the note row
    /// but binds nothing to shift it, so an unhandled key arrives here and we do it.
    bool keyPressed(const juce::KeyPress&) override;

private:
    void timerCallback() override;
    void showPage(int page);
    void chooseBank();
    void applyScale();

    /// Points the picker, the patch volume knob and the on-screen keyboard at one of the sixteen
    /// parts. 1-based, as the selector and the parameter ids are. Message thread.
    void setSelectedPart(int part1Based);
    /// Rewrites the line that says which channel the selected part answers, and whether the
    /// deep-edit pages belong to it. Cheap; called from the timer and on every part change.
    void refreshPartChannelLabel();
    /// "Category / Name" for a preset index of the live bank, or an empty string for -1.
    [[nodiscard]] juce::String presetNameFor(int presetIndex) const;

    /// Works out which step the host transport is currently on, from the ppq position the audio
    /// thread stored and the pattern's own durations. Done here, on the UI thread, because it is a
    /// branchy walk over 32 steps that has no business anywhere near `processBlock`.
    [[nodiscard]] int playheadStepFromTransport() const;

    ProteusEmuProcessor& proteus;
    ProteusLookAndFeel lookAndFeel;
    juce::ComponentBoundsConstrainer constrainer;
    juce::TooltipWindow tooltips{ this, 600 };

    // --- top bar -------------------------------------------------------------------------
    SegmentedControl pageTabs{ { "SYNTH", "ARP" } };
    juce::TextButton loadBankButton{ "LOAD BANK" };
    /// The arp runs on ANY preset, including the many that never had a riff in the ROM: it is a
    /// performance control here, like the front panel's, not a property of the preset.
    /// Named ARP ON, not ARP: the page tab two controls to its left is also called ARP, and a
    /// player reaching for one in a hurry got the other.
    juce::TextButton arpToggle{ "ARP ON" };

    // --- auditioning: a picker and a keyboard -------------------------------------------------
    //
    // Until these existed the editor could load a bank and then play preset 0 only, with no way
    // to hear anything without a MIDI controller and a DAW. Nothing in this instrument could be
    // judged by ear, which is the only way an emulator is judged at all.
    PresetTreePanel presetPanel;
    /// The component's own state. `processNextMidiBuffer` is deliberately NEVER called on it:
    /// that takes a lock, and the audio thread may not (CLAUDE.md rule 3). This state is touched
    /// on the message thread only, and key events reach the engine through the processor's
    /// lock-free queue instead.
    juce::MidiKeyboardState    keyState;
    juce::MidiKeyboardComponent keyboard{ keyState,
                                          juce::MidiKeyboardComponent::horizontalKeyboard };
    /// Forwards the on-screen keyboard to `pushKeyEvent`.
    struct KeyForwarder : juce::MidiKeyboardState::Listener {
        explicit KeyForwarder(ProteusEmuProcessor& p) : proc(p) {}
        void handleNoteOn(juce::MidiKeyboardState*, int, int note, float vel) override;
        void handleNoteOff(juce::MidiKeyboardState*, int, int note, float vel) override;
        ProteusEmuProcessor& proc;
    };
    KeyForwarder keyForwarder{ proteus };
    /// Which preset the tree last published, so the status line can name it.
    juce::String chosenPresetName;
    /// The processor's publication counts, as of the last tick. Compared instead of copying the
    /// tree 40 times a second; see `timerCallback`.
    std::uint64_t loadedTreeVersion{ 0 };
    std::uint64_t loadedRomsVersion{ 0 };
    /// The computer keyboard's base octave, moved by Z and X. 4 puts A on middle C. Clamped to
    /// 2..7 so the mapped row always lands inside the keyboard's available range.
    int keyboardBaseOctave{ 4 };
    /// Classic or Modern (ADR 0006). The only global engine parameter with a control in the
    /// window: the others (voice limit, MIDI mode, velocity curve) are set once and left, but this
    /// one decides whether the instrument is the hardware or not, and a player has to be able to
    /// reach it without a host's generic parameter list -- the standalone build has no such list
    /// at all, so without this the switch would be unreachable where it matters most.
    juce::ComboBox modeSelector;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> modeAttachment;

    juce::ComboBox partSelector;
    /// Which of the sixteen parts the window is working on, 0-based. The selector's own id is
    /// this plus one.
    int selectedPart{ 0 };
    juce::Label partChannel;
    /// The selected part's `setup/channel` parameter, resolved once per part change rather than
    /// hashed out of the APVTS on every one of the timer's forty ticks a second.
    std::atomic<float>* selectedPartChannel{ nullptr };
    juce::Label patternName, statusLine, voiceReadout;
    LevelMeter meter;
    std::unique_ptr<ParamKnob> patchVolume;
    std::unique_ptr<ParamKnob> masterVolume;
    std::unique_ptr<juce::FileChooser> fileChooser;

    /// The six macro knobs. Editor furniture rather than a page's, so they are reachable from
    /// the Synth page and the Arp page alike: this is the row a player turns mid-song.
    PerformanceStrip performance;
    SynthPage synthPage;
    ArpPage arpPage;

    juce::Rectangle<int> topBarArea;
    float uiScale{ 1.0f };
    int currentPage{ 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProteusEmuEditor)
};

}  // namespace proteus::ui
