// One LookAndFeel for the whole plugin, so a control drawn in two places looks the same in both.
//
// Flat arc knobs: a dim track, an amber arc from the control's zero point to its value, and a
// pointer line. No bevels, no photoreal metal, no shadow. A bipolar control draws its arc from
// twelve o'clock in whichever direction the value went, because "how far from nothing" is the
// question a player is asking of pan, tune and a cord amount.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"

namespace proteus::ui {

class ProteusLookAndFeel : public juce::LookAndFeel_V4 {
public:
    ProteusLookAndFeel();

    /// Set per-component with `setComponentID("bipolar")`, or via `Slider::getProperties()`.
    static constexpr const char* kBipolarProperty = "proteusBipolar";
    /// Marks a control whose value only takes effect at the next note-on, so the knob can say so.
    static constexpr const char* kNoteOnProperty = "proteusNoteOn";

    void drawRotarySlider(juce::Graphics&, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider&) override;

    void drawLinearSlider(juce::Graphics&, int x, int y, int width, int height,
                          float sliderPos, float minSliderPos, float maxSliderPos,
                          juce::Slider::SliderStyle, juce::Slider&) override;

    void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override;

    void drawButtonText(juce::Graphics&, juce::TextButton&, bool shouldDrawButtonAsHighlighted,
                        bool shouldDrawButtonAsDown) override;

    void drawToggleButton(juce::Graphics&, juce::ToggleButton&,
                          bool shouldDrawButtonAsHighlighted,
                          bool shouldDrawButtonAsDown) override;

    void drawComboBox(juce::Graphics&, int width, int height, bool isButtonDown,
                      int buttonX, int buttonY, int buttonW, int buttonH,
                      juce::ComboBox&) override;

    void positionComboBoxText(juce::ComboBox&, juce::Label&) override;

    juce::Font getComboBoxFont(juce::ComboBox&) override;
    juce::Font getPopupMenuFont() override;
    juce::Font getLabelFont(juce::Label&) override;

    void drawPopupMenuBackground(juce::Graphics&, int width, int height) override;

    void drawScrollbar(juce::Graphics&, juce::ScrollBar&, int x, int y, int width, int height,
                       bool isScrollbarVertical, int thumbStartPosition, int thumbSize,
                       bool isMouseOver, bool isMouseDown) override;

    void drawTooltip(juce::Graphics&, const juce::String& text, int width, int height) override;

    /// Updated by the editor on resize so every control scales from one number.
    void setUiScale(float s) noexcept { uiScale = s; }
    [[nodiscard]] float getUiScale() const noexcept { return uiScale; }

private:
    float uiScale{ 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProteusLookAndFeel)
};

}  // namespace proteus::ui
