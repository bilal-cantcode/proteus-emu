// The small reusable pieces. Everything here derives from a stock JUCE control where one exists,
// so the APVTS attachments, host automation gestures, undo and keyboard access all keep working.
// A hand-rolled knob that is not a `juce::Slider` loses all four, and nobody notices until a
// host starts writing automation.
#pragma once

#include <functional>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ProteusLookAndFeel.h"
#include "Theme.h"
#include "proteus/ParameterIds.h"

namespace proteus::ui {

/// A labelled arc knob bound to one APVTS parameter.
///
/// Draws its own label and value, because a `Slider` text box cannot be styled to sit under an arc
/// without fighting the layout. The value text is monospaced so it does not jitter while turning.
class ParamKnob : public juce::Component {
public:
    ParamKnob(juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
              juce::String labelText, bool bipolar = false);
    ~ParamKnob() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    void setUiScale(float s) { uiScale = s; repaint(); }
    /// Hides the label row, for strips where the heading already says what the knob is.
    void setShowLabel(bool show) { showLabel = show; resized(); repaint(); }

    [[nodiscard]] juce::Slider& getSlider() noexcept { return slider; }

    /// The smallest arc that can still be grabbed and read on a Pi screen at arm's length. Below
    /// this the knob sheds its caption rather than shrinking further.
    static constexpr int kMinKnobSize = 30;

private:
    juce::Slider slider{ juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    juce::RangedAudioParameter* parameter{ nullptr };
    juce::String label;
    float uiScale{ 1.0f };
    bool showLabel{ true };
    bool drawLabel{ true };
    bool drawValue{ true };
    bool noteOnLatched{ false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ParamKnob)
};

/// A combo box bound to a choice parameter, with a small label above it.
class ParamChoice : public juce::Component {
public:
    ParamChoice(juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
                juce::String labelText);
    ~ParamChoice() override = default;

    void paint(juce::Graphics&) override;
    void resized() override;
    void setUiScale(float s) { uiScale = s; resized(); repaint(); }
    void setShowLabel(bool show) { showLabel = show; resized(); }

    [[nodiscard]] juce::ComboBox& getBox() noexcept { return box; }

private:
    juce::ComboBox box;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> attachment;
    juce::String label;
    float uiScale{ 1.0f };
    bool showLabel{ true };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ParamChoice)
};

/// A latching button bound to a bool parameter.
class ParamToggle : public juce::Component {
public:
    ParamToggle(juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
                juce::String buttonText);
    ~ParamToggle() override = default;

    void resized() override;
    void setUiScale(float s) { uiScale = s; repaint(); }

private:
    juce::TextButton button;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> attachment;
    float uiScale{ 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ParamToggle)
};

/// A row or grid of mutually exclusive flat buttons: layer tabs, page tabs, the arp mode switch.
/// `columns` of 2 with four items gives the 2x2 arrangement the arp strip uses.
class SegmentedControl : public juce::Component {
public:
    explicit SegmentedControl(juce::StringArray items, int columns = 0);

    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    bool keyPressed(const juce::KeyPress&) override;

    void setSelected(int index, juce::NotificationType notify = juce::sendNotification);
    [[nodiscard]] int getSelected() const noexcept { return selected; }

    void setUiScale(float s) { uiScale = s; repaint(); }
    /// Shown dim above the buttons. Empty draws nothing.
    void setHeading(juce::String h) { heading = std::move(h); repaint(); }

    std::function<void(int)> onChange;

private:
    [[nodiscard]] juce::Rectangle<int> cellBounds(int index) const;
    [[nodiscard]] juce::Rectangle<int> buttonArea() const;

    juce::StringArray labels;
    int columns{ 0 };
    int selected{ 0 };
    int hovered{ -1 };
    float uiScale{ 1.0f };
    juce::String heading;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SegmentedControl)
};

/// A stereo peak meter fed from UI telemetry. Holds its own decay so the audio thread does not
/// have to: the audio thread stores a peak and forgets it.
class LevelMeter : public juce::Component {
public:
    void paint(juce::Graphics&) override;

    /// Called from the editor's timer with the values read out of `Telemetry`.
    void push(float left, float right);
    void setUiScale(float s) { uiScale = s; }

private:
    float displayL{ 0.0f }, displayR{ 0.0f };
    float peakHoldL{ 0.0f }, peakHoldR{ 0.0f };
    int holdFramesL{ 0 }, holdFramesR{ 0 };
    float uiScale{ 1.0f };
};

/// A flat panel with a heading, used as the frame for every section of the synth page.
class Panel : public juce::Component {
public:
    explicit Panel(juce::String title) : heading(std::move(title)) {}

    void paint(juce::Graphics&) override;
    void setUiScale(float s) { uiScale = s; repaint(); }
    void setHeading(juce::String h) { heading = std::move(h); repaint(); }
    /// A short line beside the heading, for what a player has to know before turning anything here.
    void setNote(const juce::String& n) { if (n != note) { note = n; repaint(); } }

    /// The area inside the heading, where a subclass puts its children.
    [[nodiscard]] juce::Rectangle<int> contentArea() const;
    [[nodiscard]] int headingHeight() const;

protected:
    float uiScale{ 1.0f };

private:
    juce::String heading, note;
};

/// Builds the id of a layer parameter without every call site repeating the string shape.
/// The contract row behind a concrete parameter id, or null if there is none.
///
/// `ParameterIds.h` already carries a `name` and a `notes` sentence for every parameter -- the
/// frozen contract documents itself -- and until now nothing in the UI read either, so hovering a
/// knob said nothing. Built once into a lookup the first time it is called.
[[nodiscard]] const params::Spec* specForParamId(const juce::String& id);

/// What to show when the pointer rests on a control: the parameter's name, its own sentence from
/// the contract, and the note-on-latch warning where that applies. Empty when the id is unknown.
[[nodiscard]] juce::String describeParamId(const juce::String& id);

[[nodiscard]] juce::String layerParamId(int part, int layer, const char* section,
                                        const char* control);
[[nodiscard]] juce::String cordParamId(int part, int layer, int cord, const char* control);
[[nodiscard]] juce::String partParamId(int part, const char* section, const char* control);
[[nodiscard]] juce::String scopeParamId(params::Scope scope, const char* section,
                                        const char* control, int index = 0);

}  // namespace proteus::ui
