// The x0x-style step grid. One component, used twice: condensed in the strip on the synth page,
// and full size on the arp page. Both show the same pattern and the same selection, because two
// editors that disagree about which step is selected is a bug a player finds on stage.
//
// What a step is, and what it is not, is settled by `proteus/ArpPattern.h` and
// `docs/04-sysex-format.md`, both proven against all 4,200 factory patterns:
//
//   - A pattern has at most 32 steps, each with exactly FOUR editable fields: KEY, VEL, DUR, RPT.
//     That is why the field switch has four positions and not five.
//   - KEY is an OFFSET in semitones from each held key, not a note. Polyphony comes from how many
//     keys the player holds; the pattern itself is monophonic. Offsets are signed, so KEY draws
//     bipolar around a centre line.
//   - Four values below -48 are the commands Tie, Rest, Skip and End.
//   - VEL of 0 is the manual's `ply`: use the played velocity. There is no fixed value to draw, so
//     it is drawn as a dashed outline rather than a solid bar.
//   - DUR is the step's LENGTH, from a 19-entry note-value table. It is not gate. Gate is a master
//     parameter and lives in the settings row.
//   - Length is the index of the first End step. Steps past it keep their values and draw dimmed,
//     because the player can walk back into them.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"
#include "proteus/ArpPattern.h"

namespace proteus::ui {

/// Which of the step's four fields the grid is editing.
enum class StepField { Key, Velocity, Duration, Repeats };

[[nodiscard]] const char* stepFieldName(StepField);
/// The four field names, in the order the 2x2 switch shows them.
[[nodiscard]] juce::StringArray stepFieldNames();

class StepGrid : public juce::Component, public juce::SettableTooltipClient {
public:
    StepGrid();

    /// Where the grid reads the pattern. Called often; must be cheap and must not be null.
    std::function<const ArpPattern&()> getPattern;
    /// Where an edit goes. The grid never mutates the pattern itself.
    std::function<void(int stepIndex, const ArpStep&)> setStep;
    /// Fired when the selection moves, so the value panel follows.
    std::function<void(int stepIndex)> onSelectionChanged;

    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    bool keyPressed(const juce::KeyPress&) override;

    void setField(StepField f) { field = f; repaint(); }
    [[nodiscard]] StepField getField() const noexcept { return field; }

    /// Which half of the 32 steps is shown: 0 for steps 1-16, 1 for 17-32.
    void setPage(int p);
    [[nodiscard]] int getPage() const noexcept { return page; }

    /// How many steps are visible at once. 16 on both the strip and the page; a grid of 32 at
    /// 800 px wide gives 23 px per step, which cannot be hit reliably.
    void setStepsPerPage(int n) { stepsPerPage = juce::jmax(1, n); repaint(); }

    void setSelectedStep(int index, juce::NotificationType = juce::sendNotification);
    [[nodiscard]] int getSelectedStep() const noexcept { return selectedStep; }

    /// -1 for "not playing". Highlighted so the player can see where in the pattern they are.
    void setPlayheadStep(int index);

    /// The condensed variant: shorter bars, no per-step numbers under every column.
    void setCompact(bool c) { compact = c; repaint(); }

    void setUiScale(float s) { uiScale = s; repaint(); }

private:
    [[nodiscard]] int firstVisibleStep() const noexcept { return page * stepsPerPage; }
    [[nodiscard]] juce::Rectangle<int> barsArea() const;
    [[nodiscard]] juce::Rectangle<float> stepBounds(int stepIndex) const;
    [[nodiscard]] int stepAt(juce::Point<int>) const;

    /// Turns a y position inside the bars area into a value for the current field.
    void applyDrag(int stepIndex, juce::Point<int> position);
    /// A click, as opposed to a drag: Rest <-> note. See the note in `mouseDown`.
    void toggleStep(int stepIndex);
    void showStepMenu(int stepIndex);

    /// How far the pointer may move and still count as a click, in pixels.
    static constexpr int kDragSlop = 3;

    void drawKeyStep(juce::Graphics&, const ArpStep&, juce::Rectangle<float>, bool past,
                     bool selected, bool playing, bool tiedFromPrevious) const;
    void drawValueStep(juce::Graphics&, const ArpStep&, juce::Rectangle<float>, bool past,
                       bool selected, bool playing) const;

    StepField field{ StepField::Key };
    int page{ 0 };
    int stepsPerPage{ 16 };
    int selectedStep{ 0 };
    int playheadStep{ -1 };
    int hoveredStep{ -1 };
    bool compact{ false };
    bool dragging{ false };
    /// Whether this press has passed `kDragSlop` and become a value drag.
    bool dragged{ false };
    int  pressedStep{ -1 };
    juce::Point<int> pressedAt;
    /// The note offset each step held before it was switched off, so switching it back on
    /// restores the note rather than dropping it to unison.
    std::array<std::int8_t, kArpMaxSteps> restoreKey{};
    float uiScale{ 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StepGrid)
};

/// The panel that shows the selected step's four values and lets them be set exactly. The grid is
/// for shaping a pattern by hand; this is for getting one value right.
class StepValuePanel : public juce::Component {
public:
    StepValuePanel();

    std::function<const ArpPattern&()> getPattern;
    std::function<void(int stepIndex, const ArpStep&)> setStep;

    void setStepIndex(int index);
    void setUiScale(float s);
    void refresh();

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void buildControls();

    int stepIndex{ 0 };
    float uiScale{ 1.0f };
    bool updating{ false };

    juce::Slider keySlider{ juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::ComboBox keyCommand;
    juce::Slider velSlider{ juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::ToggleButton velPlayed{ "ply" };
    juce::ComboBox durBox;
    juce::Slider rptSlider{ juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };

    juce::Label keyLabel, velLabel, durLabel, rptLabel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StepValuePanel)
};

}  // namespace proteus::ui
