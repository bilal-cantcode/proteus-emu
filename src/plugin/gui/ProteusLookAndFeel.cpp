#include "ProteusLookAndFeel.h"

namespace proteus::ui {

namespace t = theme;

ProteusLookAndFeel::ProteusLookAndFeel()
{
    setColour(juce::ResizableWindow::backgroundColourId, t::ground);
    setColour(juce::Label::textColourId, t::text);
    setColour(juce::Slider::textBoxTextColourId, t::text);
    setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour(juce::ComboBox::backgroundColourId, t::raised);
    setColour(juce::ComboBox::textColourId, t::text);
    setColour(juce::ComboBox::outlineColourId, t::edge);
    setColour(juce::ComboBox::arrowColourId, t::textDim);
    setColour(juce::PopupMenu::backgroundColourId, t::raised);
    setColour(juce::PopupMenu::textColourId, t::text);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, t::accent.withAlpha(0.22f));
    setColour(juce::PopupMenu::highlightedTextColourId, t::text);
    setColour(juce::TextButton::buttonColourId, t::raised);
    setColour(juce::TextButton::textColourOffId, t::textDim);
    setColour(juce::TextButton::textColourOnId, t::ground);
    setColour(juce::ScrollBar::thumbColourId, t::edge.brighter(0.4f));
    setColour(juce::TooltipWindow::backgroundColourId, t::raised);
    setColour(juce::TooltipWindow::textColourId, t::text);
    setColour(juce::TooltipWindow::outlineColourId, t::edge);
    setColour(juce::ListBox::backgroundColourId, t::panel);
    setColour(juce::ListBox::textColourId, t::text);
}

namespace {

/// Where a control's fill starts, as a proportion of its travel: the control's own zero.
///
/// A control that spans zero reads as a deflection FROM NOTHING, not as a quantity from the left
/// stop. A patch cord amount of 0 is "not routed" and must look like nothing; drawn from the left
/// stop it looks like a cord at half strength, which is the opposite of true.
float originProportion(juce::Slider& s)
{
    if (static_cast<bool>(s.getProperties().getWithDefault(ProteusLookAndFeel::kBipolarProperty,
                                                           false)))
        return 0.5f;

    const auto range = s.getRange();
    if (range.getStart() < 0.0 && range.getEnd() > 0.0)
        return static_cast<float>(s.valueToProportionOfLength(0.0));

    return 0.0f;
}

float arcOrigin(juce::Slider& s, float startAngle, float endAngle)
{
    return startAngle + (endAngle - startAngle) * originProportion(s);
}

}  // namespace

void ProteusLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                                          float sliderPos, float rotaryStartAngle,
                                          float rotaryEndAngle, juce::Slider& slider)
{
    const auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(1.0f);
    const float size = juce::jmin(bounds.getWidth(), bounds.getHeight());
    const auto square = juce::Rectangle<float>(size, size).withCentre(bounds.getCentre());

    const float thickness = juce::jmax(2.0f, size * 0.115f);
    const float radius = (size - thickness) * 0.5f;
    const auto centre = square.getCentre();
    const float angle = rotaryStartAngle + sliderPos * (rotaryEndAngle - rotaryStartAngle);
    const float origin = arcOrigin(slider, rotaryStartAngle, rotaryEndAngle);

    const bool enabled = slider.isEnabled();
    const auto arcColour = enabled ? t::accent : t::textDim.withAlpha(0.4f);

    // Track.
    {
        juce::Path track;
        track.addCentredArc(centre.x, centre.y, radius, radius, 0.0f,
                            rotaryStartAngle, rotaryEndAngle, true);
        g.setColour(t::raised);
        g.strokePath(track, juce::PathStrokeType(thickness, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::butt));
    }

    // Value arc, from the control's own zero.
    if (std::abs(angle - origin) > 0.001f) {
        juce::Path value;
        value.addCentredArc(centre.x, centre.y, radius, radius, 0.0f,
                            juce::jmin(origin, angle), juce::jmax(origin, angle), true);
        g.setColour(arcColour);
        g.strokePath(value, juce::PathStrokeType(thickness, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::butt));
    }

    // Pointer. Stops short of the centre so the knob reads as a ring, not a clock hand.
    {
        const float inner = radius - thickness * 0.5f;
        const float outer = radius + thickness * 0.5f;
        juce::Path pointer;
        pointer.startNewSubPath(0.0f, -inner * 0.42f);
        pointer.lineTo(0.0f, -outer);
        g.setColour(enabled ? t::text : t::textDim.withAlpha(0.5f));
        g.strokePath(pointer, juce::PathStrokeType(juce::jmax(1.0f, thickness * 0.34f),
                                                   juce::PathStrokeType::curved,
                                                   juce::PathStrokeType::rounded),
                     juce::AffineTransform::rotation(angle).translated(centre));
    }

    // A note-on-latched control carries a small ring inside the arc. The player needs to know,
    // while turning it, that nothing will change until the next note — otherwise the control looks
    // broken. Teal, because teal means "this is about what the engine is doing".
    const bool noteOn = static_cast<bool>(
        slider.getProperties().getWithDefault(kNoteOnProperty, false));
    if (noteOn) {
        const float r = radius - thickness * 0.95f;
        if (r > 2.0f) {
            g.setColour(t::secondary.withAlpha(0.55f));
            g.drawEllipse(juce::Rectangle<float>(r * 2.0f, r * 2.0f).withCentre(centre),
                          juce::jmax(1.0f, thickness * 0.16f));
        }
    }
}

void ProteusLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                                          float sliderPos, float, float,
                                          juce::Slider::SliderStyle style, juce::Slider& slider)
{
    const auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat();
    const bool vertical = style == juce::Slider::LinearVertical
                       || style == juce::Slider::LinearBarVertical;

    const float track = juce::jmax(3.0f, (vertical ? bounds.getWidth() : bounds.getHeight()) * 0.3f);
    auto groove = vertical ? bounds.withSizeKeepingCentre(track, bounds.getHeight())
                           : bounds.withSizeKeepingCentre(bounds.getWidth(), track);

    g.setColour(t::raised);
    g.fillRoundedRectangle(groove, track * 0.5f);

    // Fill from the control's own zero, for the same reason the rotary arc does.
    const float origin = originProportion(slider);
    g.setColour(slider.isEnabled() ? t::accent : t::textDim.withAlpha(0.4f));

    if (vertical) {
        const float originY = groove.getBottom() - origin * groove.getHeight();
        const auto fill = juce::Rectangle<float>(groove.getX(), juce::jmin(originY, sliderPos),
                                                 groove.getWidth(),
                                                 std::abs(sliderPos - originY));
        if (fill.getHeight() > 0.5f) g.fillRoundedRectangle(fill, track * 0.5f);
    } else {
        const float originX = groove.getX() + origin * groove.getWidth();
        const auto fill = juce::Rectangle<float>(juce::jmin(originX, sliderPos), groove.getY(),
                                                 std::abs(sliderPos - originX), groove.getHeight());
        if (fill.getWidth() > 0.5f) g.fillRoundedRectangle(fill, track * 0.5f);
    }

    // The zero mark, so "not routed" has a visible place on the track.
    if (origin > 0.01f && origin < 0.99f) {
        g.setColour(t::textDim.withAlpha(0.45f));
        if (vertical)
            g.fillRect(bounds.getX(), groove.getBottom() - origin * groove.getHeight() - 0.5f,
                       bounds.getWidth(), 1.0f);
        else
            g.fillRect(groove.getX() + origin * groove.getWidth() - 0.5f, bounds.getY(), 1.0f,
                       bounds.getHeight());
    }

    const float knob = juce::jmax(6.0f, track * 2.1f);
    const auto centre = vertical ? juce::Point<float>(bounds.getCentreX(), sliderPos)
                                 : juce::Point<float>(sliderPos, bounds.getCentreY());
    g.setColour(t::text);
    g.fillRoundedRectangle(juce::Rectangle<float>(vertical ? knob * 1.7f : knob * 0.55f,
                                                  vertical ? knob * 0.55f : knob * 1.7f)
                               .withCentre(centre),
                           1.5f);
}

void ProteusLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button,
                                             const juce::Colour&, bool isHighlighted, bool isDown)
{
    const auto r = button.getLocalBounds().toFloat().reduced(0.5f);
    const bool on = button.getToggleState();

    g.setColour(on ? t::accent : (isDown ? t::edge : t::raised));
    g.fillRoundedRectangle(r, t::kCorner);

    g.setColour(on ? t::accent : (isHighlighted ? t::accent.withAlpha(0.55f) : t::edge));
    g.drawRoundedRectangle(r, t::kCorner, 1.0f);
}

void ProteusLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& button,
                                        bool isHighlighted, bool)
{
    const bool on = button.getToggleState();
    g.setColour(on ? t::ground : (isHighlighted ? t::text : t::textDim));
    g.setFont(t::uiFont(t::fontSize(11.0f, uiScale, 9.5f), on));
    g.drawFittedText(button.getButtonText(), button.getLocalBounds().reduced(4, 0),
                     juce::Justification::centred, 1, 0.85f);
}

void ProteusLookAndFeel::drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                                          bool isHighlighted, bool)
{
    const auto r = button.getLocalBounds().toFloat();
    const float box = juce::jmin(r.getHeight(), 16.0f * uiScale);
    const auto tick = juce::Rectangle<float>(box, box).withCentre({ r.getX() + box * 0.5f + 1.0f,
                                                                   r.getCentreY() });
    const bool on = button.getToggleState();

    g.setColour(on ? t::accent : t::raised);
    g.fillRoundedRectangle(tick, 2.0f);
    g.setColour(on ? t::accent : (isHighlighted ? t::accent.withAlpha(0.55f) : t::edge));
    g.drawRoundedRectangle(tick.reduced(0.5f), 2.0f, 1.0f);

    if (on) {
        juce::Path check;
        const auto c = tick.reduced(box * 0.27f);
        check.startNewSubPath(c.getX(), c.getCentreY());
        check.lineTo(c.getCentreX() - c.getWidth() * 0.08f, c.getBottom());
        check.lineTo(c.getRight(), c.getY());
        g.setColour(t::ground);
        g.strokePath(check, juce::PathStrokeType(juce::jmax(1.4f, box * 0.14f),
                                                 juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::rounded));
    }

    if (button.getButtonText().isNotEmpty()) {
        g.setColour(on ? t::text : t::textDim);
        g.setFont(t::uiFont(t::fontSize(11.0f, uiScale, 9.5f)));
        g.drawText(button.getButtonText(),
                   button.getLocalBounds().withTrimmedLeft(juce::roundToInt(box + 6.0f * uiScale)),
                   juce::Justification::centredLeft, false);
    }
}

void ProteusLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height, bool,
                                      int, int, int, int, juce::ComboBox& box)
{
    const auto r = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width),
                                          static_cast<float>(height)).reduced(0.5f);
    g.setColour(t::raised);
    g.fillRoundedRectangle(r, t::kCorner);
    g.setColour(box.hasKeyboardFocus(false) ? t::accent.withAlpha(0.7f) : t::edge);
    g.drawRoundedRectangle(r, t::kCorner, 1.0f);

    // A small chevron rather than JUCE's triangle: it reads at 9 px, a filled triangle does not.
    const float s = juce::jmin(5.0f * uiScale, r.getHeight() * 0.22f);
    const auto c = juce::Point<float>(r.getRight() - s * 2.0f, r.getCentreY());
    juce::Path chevron;
    chevron.startNewSubPath(c.x - s, c.y - s * 0.45f);
    chevron.lineTo(c.x, c.y + s * 0.55f);
    chevron.lineTo(c.x + s, c.y - s * 0.45f);
    g.setColour(t::textDim);
    g.strokePath(chevron, juce::PathStrokeType(juce::jmax(1.0f, 1.3f * uiScale),
                                               juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
}

void ProteusLookAndFeel::positionComboBoxText(juce::ComboBox& box, juce::Label& label)
{
    label.setBounds(juce::roundToInt(5.0f * uiScale), 0,
                    box.getWidth() - juce::roundToInt(18.0f * uiScale), box.getHeight());
    label.setFont(getComboBoxFont(box));
}

juce::Font ProteusLookAndFeel::getComboBoxFont(juce::ComboBox&)
{
    return t::valueFont(t::fontSize(11.5f, uiScale, 10.0f));
}

juce::Font ProteusLookAndFeel::getPopupMenuFont()
{
    return t::valueFont(t::fontSize(12.5f, uiScale, 11.0f));
}

juce::Font ProteusLookAndFeel::getLabelFont(juce::Label& label)
{
    return label.getFont().getHeight() > 0.0f ? label.getFont()
                                              : t::uiFont(t::fontSize(11.0f, uiScale));
}

void ProteusLookAndFeel::drawPopupMenuBackground(juce::Graphics& g, int width, int height)
{
    g.fillAll(t::raised);
    g.setColour(t::edge);
    g.drawRect(0, 0, width, height, 1);
}

void ProteusLookAndFeel::drawScrollbar(juce::Graphics& g, juce::ScrollBar&, int x, int y,
                                       int width, int height, bool isVertical,
                                       int thumbStart, int thumbSize, bool isMouseOver, bool isDown)
{
    const auto area = juce::Rectangle<int>(x, y, width, height).toFloat();
    g.setColour(t::ground.withAlpha(0.6f));
    g.fillRect(area);

    if (thumbSize <= 0) return;

    auto thumb = isVertical
        ? juce::Rectangle<float>(area.getX() + area.getWidth() * 0.25f, static_cast<float>(thumbStart),
                                 area.getWidth() * 0.5f, static_cast<float>(thumbSize))
        : juce::Rectangle<float>(static_cast<float>(thumbStart), area.getY() + area.getHeight() * 0.25f,
                                 static_cast<float>(thumbSize), area.getHeight() * 0.5f);

    g.setColour(isDown ? t::accent : (isMouseOver ? t::edge.brighter(0.7f) : t::edge.brighter(0.3f)));
    g.fillRoundedRectangle(thumb, thumb.getWidth() * 0.5f);
}

void ProteusLookAndFeel::drawTooltip(juce::Graphics& g, const juce::String& text,
                                     int width, int height)
{
    const auto r = juce::Rectangle<int>(width, height).toFloat();
    g.setColour(t::raised);
    g.fillRoundedRectangle(r, t::kCorner);
    g.setColour(t::edge);
    g.drawRoundedRectangle(r.reduced(0.5f), t::kCorner, 1.0f);

    g.setColour(t::text);
    g.setFont(t::uiFont(t::fontSize(11.5f, uiScale, 10.5f)));
    g.drawFittedText(text, juce::Rectangle<int>(width, height).reduced(7, 4),
                     juce::Justification::centredLeft, 6, 0.9f);
}

}  // namespace proteus::ui
