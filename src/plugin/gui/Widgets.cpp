#include "Widgets.h"

#include <string>
#include <unordered_map>

#include "../ParameterLayout.h"

namespace proteus::ui {

namespace t = theme;
namespace p = params;

// ---------------------------------------------------------------------------------------------
// id helpers
// ---------------------------------------------------------------------------------------------
namespace {

const p::Spec* specIn(const p::Spec* table, std::size_t n, const char* section, const char* control)
{
    const auto* s = p::findSpec(table, n, section, control);
    jassert(s != nullptr);  // a typo'd section/control is a build-time bug, not a runtime one
    return s;
}

}  // namespace

juce::String layerParamId(int part, int layer, const char* section, const char* control)
{
    const auto* s = specIn(p::kLayerSpecs, p::kNumLayerSpecs, section, control);
    return s != nullptr ? juce::String(p::makeId(*s, part, layer)) : juce::String();
}

juce::String cordParamId(int part, int layer, int cord, const char* control)
{
    const auto* s = specIn(p::kCordSpecs, p::kNumCordSpecs, "cord", control);
    return s != nullptr ? juce::String(p::makeId(*s, part, layer, cord)) : juce::String();
}

juce::String partParamId(int part, const char* section, const char* control)
{
    const auto* s = specIn(p::kPartSpecs, p::kNumPartSpecs, section, control);
    return s != nullptr ? juce::String(p::makeId(*s, part)) : juce::String();
}

juce::String scopeParamId(p::Scope scope, const char* section, const char* control, int index)
{
    const p::Spec* table = nullptr;
    std::size_t n = 0;
    switch (scope) {
        case p::Scope::Global: table = p::kGlobalSpecs; n = p::kNumGlobalSpecs; break;
        case p::Scope::Fx:     table = p::kFxSpecs;     n = p::kNumFxSpecs;     break;
        case p::Scope::Seq:    table = p::kSeqSpecs;    n = p::kNumSeqSpecs;    break;
        case p::Scope::Macro:  table = p::kMacroSpecs;  n = p::kNumMacroSpecs;  break;
        case p::Scope::Performance:
            table = p::kPerformanceSpecs; n = p::kNumPerformanceSpecs; break;
        case p::Scope::Part:
        case p::Scope::Layer:
        case p::Scope::Cord:
            jassertfalse;  // use the dedicated helpers; these scopes need part/layer indices
            return {};
    }
    const auto* s = specIn(table, n, section, control);
    return s != nullptr ? juce::String(p::makeId(*s, 0, 0, index)) : juce::String();
}

// ---------------------------------------------------------------------------------------------
// What a control IS, in the contract's own words
// ---------------------------------------------------------------------------------------------
//
// Every row of `ParameterIds.h` already carries a `name` and a `notes` sentence. Nothing read
// them, so a player hovering a knob was told nothing at all -- the only tooltip in the instrument
// was the note-on-latch warning, on the handful of controls that latch. The id is the key, so the
// lookup is built by generating every id the contract can produce and remembering which row made
// it. Built once, on the message thread, the first time a knob asks.

const p::Spec* specForParamId(const juce::String& id)
{
    static const std::unordered_map<std::string, const p::Spec*> kById = [] {
        std::unordered_map<std::string, const p::Spec*> m;
        const auto add = [&m](const p::Spec& sp, int part, int layer, int index) {
            m.emplace(p::makeId(sp, part, layer, index), &sp);
        };
        for (std::size_t i = 0; i < p::kNumGlobalSpecs; ++i) add(p::kGlobalSpecs[i], 0, 0, 0);
        for (std::size_t i = 0; i < p::kNumFxSpecs;     ++i) add(p::kFxSpecs[i],     0, 0, 0);
        for (std::size_t i = 0; i < p::kNumSeqSpecs;    ++i) add(p::kSeqSpecs[i],    0, 0, 0);
        for (std::size_t i = 0; i < p::kNumPerformanceSpecs; ++i) add(p::kPerformanceSpecs[i], 0, 0, 0);
        for (std::size_t i = 0; i < p::kNumMacroSpecs;  ++i)
            for (int k = 1; k <= p::kNumMacros; ++k) add(p::kMacroSpecs[i], 0, 0, k);
        for (std::size_t i = 0; i < p::kNumPartSpecs; ++i)
            for (int part = 1; part <= p::kNumParts; ++part) add(p::kPartSpecs[i], part, 0, 0);
        for (std::size_t i = 0; i < p::kNumLayerSpecs; ++i)
            for (int part = 1; part <= p::kNumParts; ++part)
                for (int layer = 1; layer <= p::kNumLayers; ++layer)
                    add(p::kLayerSpecs[i], part, layer, 0);
        for (std::size_t i = 0; i < p::kNumCordSpecs; ++i)
            for (int part = 1; part <= p::kNumParts; ++part)
                for (int layer = 1; layer <= p::kNumLayers; ++layer)
                    for (int cord = 1; cord <= p::kNumCords; ++cord)
                        add(p::kCordSpecs[i], part, layer, cord);
        return m;
    }();

    const auto it = kById.find(id.toStdString());
    return it != kById.end() ? it->second : nullptr;
}

juce::String describeParamId(const juce::String& id)
{
    const p::Spec* sp = specForParamId(id);
    if (sp == nullptr) return {};

    juce::String out = sp->name;
    if (sp->notes != nullptr && *sp->notes != '\0') out << " - " << sp->notes;
    if (isNoteOnLatchedId(id))
        out << "  Takes effect at the next note-on: the hardware latches this, so turning it "
               "under a held note is meant to do nothing.";
    return out;
}

// ---------------------------------------------------------------------------------------------
// ParamKnob
// ---------------------------------------------------------------------------------------------
ParamKnob::ParamKnob(juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
                     juce::String labelText, bool bipolar)
    : label(std::move(labelText))
{
    parameter = state.getParameter(parameterId);
    jassert(parameter != nullptr);  // a wrong id is a build-time mistake; fail loudly in debug

    noteOnLatched = isNoteOnLatchedId(parameterId);

    slider.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f,
                               juce::MathConstants<float>::pi * 2.75f, true);
    slider.getProperties().set(ProteusLookAndFeel::kBipolarProperty, bipolar);
    slider.getProperties().set(ProteusLookAndFeel::kNoteOnProperty, noteOnLatched);
    slider.setDoubleClickReturnValue(true, parameter != nullptr
                                               ? parameter->convertFrom0to1(
                                                     parameter->getDefaultValue())
                                               : 0.0);
    // Fine drag with a modifier, so a player can set a cord amount exactly without a text box.
    slider.setVelocityBasedMode(false);
    slider.setScrollWheelEnabled(true);

    // EVERY knob says what it is, not just the ones that latch. The contract's own sentence is
    // better than anything restated here and cannot drift from the parameter.
    const juce::String described = describeParamId(parameterId);
    if (described.isNotEmpty())
        slider.setTooltip(described);
    else if (noteOnLatched)
        slider.setTooltip(label + " - takes effect at the next note-on. The hardware latches this; "
                          "turning it under a held note is meant to do nothing.");

    addAndMakeVisible(slider);
    slider.onValueChange = [this] { repaint(); };

    if (parameter != nullptr)
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            state, parameterId, slider);
}

ParamKnob::~ParamKnob() = default;

void ParamKnob::resized()
{
    // A knob that has been squeezed to nothing is worse than a knob with no caption: the caption
    // is usually repeated by the panel heading, but an arc of four pixels cannot be grabbed or
    // read. So when the cell is short the label goes first, then the value text, and the arc keeps
    // what is left. This is what holds the layout together at 800x480.
    const int textH = juce::roundToInt(t::fontSize(11.0f, uiScale, 9.5f) + 2.0f);
    const int height = getHeight();

    drawLabel = showLabel && height >= kMinKnobSize + textH * 2;
    drawValue = height >= kMinKnobSize + textH;

    auto r = getLocalBounds();
    if (drawLabel) r.removeFromTop(textH);
    if (drawValue) r.removeFromBottom(textH);
    slider.setBounds(r);
}

void ParamKnob::paint(juce::Graphics& g)
{
    const int textH = juce::roundToInt(t::fontSize(11.0f, uiScale, 9.5f) + 2.0f);
    const int labelH = textH, valueH = textH;

    if (drawLabel) {
        g.setColour(t::textDim);
        g.setFont(t::uiFont(t::fontSize(10.5f, uiScale, 9.0f)));
        g.drawFittedText(label, getLocalBounds().removeFromTop(labelH),
                         juce::Justification::centred, 1, 0.8f);
    }

    if (!drawValue) return;

    g.setColour(slider.isMouseOverOrDragging() ? t::accent : t::text);
    g.setFont(t::valueFont(t::fontSize(11.0f, uiScale, 9.5f)));
    const auto text = parameter != nullptr
                          ? parameter->getText(parameter->getValue(), 10)
                          : juce::String();
    g.drawFittedText(text, getLocalBounds().removeFromBottom(valueH),
                     juce::Justification::centred, 1, 0.75f);
}

// ---------------------------------------------------------------------------------------------
// ParamChoice
// ---------------------------------------------------------------------------------------------
ParamChoice::ParamChoice(juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
                         juce::String labelText)
    : label(std::move(labelText))
{
    auto* parameter = dynamic_cast<juce::AudioParameterChoice*>(state.getParameter(parameterId));
    jassert(parameter != nullptr);

    if (parameter != nullptr) {
        box.addItemList(parameter->choices, 1);
        addAndMakeVisible(box);
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
            state, parameterId, box);
    }
}

void ParamChoice::resized()
{
    auto r = getLocalBounds();
    if (showLabel) r.removeFromTop(juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 3.0f));
    box.setBounds(r.withSizeKeepingCentre(r.getWidth(),
                                          juce::jmin(r.getHeight(),
                                                     juce::roundToInt(22.0f * uiScale))));
}

void ParamChoice::paint(juce::Graphics& g)
{
    if (!showLabel) return;
    g.setColour(t::textDim);
    g.setFont(t::uiFont(t::fontSize(10.5f, uiScale, 9.0f)));
    g.drawFittedText(label,
                     getLocalBounds().removeFromTop(
                         juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 3.0f)),
                     juce::Justification::centredLeft, 1, 0.8f);
}

// ---------------------------------------------------------------------------------------------
// ParamToggle
// ---------------------------------------------------------------------------------------------
ParamToggle::ParamToggle(juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
                         juce::String buttonText)
{
    button.setButtonText(buttonText);
    button.setClickingTogglesState(true);
    addAndMakeVisible(button);
    attachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        state, parameterId, button);
}

void ParamToggle::resized() { button.setBounds(getLocalBounds()); }

// ---------------------------------------------------------------------------------------------
// SegmentedControl
// ---------------------------------------------------------------------------------------------
SegmentedControl::SegmentedControl(juce::StringArray items, int cols)
    : labels(std::move(items)), columns(cols)
{
    setWantsKeyboardFocus(true);
}

juce::Rectangle<int> SegmentedControl::buttonArea() const
{
    auto r = getLocalBounds();
    if (heading.isNotEmpty())
        r.removeFromTop(juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 4.0f));
    return r;
}

juce::Rectangle<int> SegmentedControl::cellBounds(int index) const
{
    const auto area = buttonArea();
    const int n = labels.size();
    if (n == 0) return {};

    const int cols = columns > 0 ? columns : n;
    const int rows = (n + cols - 1) / cols;
    const int col = index % cols;
    const int row = index / cols;

    const int w = area.getWidth() / cols;
    const int h = area.getHeight() / rows;
    // Last column and row absorb the rounding remainder, so there is never a 1 px gap on the right.
    const int wExtra = (col == cols - 1) ? area.getWidth() - w * cols : 0;
    const int hExtra = (row == rows - 1) ? area.getHeight() - h * rows : 0;

    return { area.getX() + col * w, area.getY() + row * h, w + wExtra, h + hExtra };
}

void SegmentedControl::setSelected(int index, juce::NotificationType notify)
{
    index = juce::jlimit(0, juce::jmax(0, labels.size() - 1), index);
    if (index == selected) return;
    selected = index;
    repaint();
    if (notify != juce::dontSendNotification && onChange) onChange(selected);
}

void SegmentedControl::mouseDown(const juce::MouseEvent& e)
{
    for (int i = 0; i < labels.size(); ++i)
        if (cellBounds(i).contains(e.getPosition())) { setSelected(i); return; }
}

void SegmentedControl::mouseMove(const juce::MouseEvent& e)
{
    int under = -1;
    for (int i = 0; i < labels.size(); ++i)
        if (cellBounds(i).contains(e.getPosition())) { under = i; break; }
    if (under == hovered) return;
    hovered = under;
    repaint();
}

void SegmentedControl::mouseExit(const juce::MouseEvent&)
{
    if (hovered < 0) return;
    hovered = -1;
    repaint();
}

bool SegmentedControl::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress::leftKey || key == juce::KeyPress::upKey) {
        setSelected(selected - 1);
        return true;
    }
    if (key == juce::KeyPress::rightKey || key == juce::KeyPress::downKey) {
        setSelected(selected + 1);
        return true;
    }
    return false;
}

void SegmentedControl::paint(juce::Graphics& g)
{
    if (heading.isNotEmpty())
        t::drawHeading(g, getLocalBounds().removeFromTop(
                              juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 4.0f)),
                       heading, uiScale);

    for (int i = 0; i < labels.size(); ++i) {
        const auto cell = cellBounds(i).toFloat().reduced(1.0f);
        const bool on = i == selected;

        const bool hot = i == hovered;
        g.setColour(on ? t::accent : (hot ? t::raised.brighter(0.25f) : t::raised));
        g.fillRoundedRectangle(cell, t::kCorner);
        g.setColour(on ? t::accent : (hot ? t::accent.withAlpha(0.5f) : t::edge));
        g.drawRoundedRectangle(cell.reduced(0.5f), t::kCorner, 1.0f);

        g.setColour(on ? t::ground : t::textDim);
        g.setFont(t::uiFont(t::fontSize(11.0f, uiScale, 9.5f), on));
        g.drawFittedText(labels[i], cell.toNearestInt().reduced(2, 0),
                         juce::Justification::centred, 1, 0.75f);
    }

    if (hasKeyboardFocus(false)) {
        g.setColour(t::accent.withAlpha(0.5f));
        g.drawRoundedRectangle(buttonArea().toFloat().reduced(0.5f), t::kCorner, 1.0f);
    }
}

// ---------------------------------------------------------------------------------------------
// LevelMeter
// ---------------------------------------------------------------------------------------------
void LevelMeter::push(float left, float right)
{
    // Decay is the UI's job. The audio thread stores a peak and moves on; holding a falloff state
    // there would mean the meter's look dictating what the audio thread does, which is backwards.
    constexpr float decay = 0.72f;
    displayL = juce::jmax(left, displayL * decay);
    displayR = juce::jmax(right, displayR * decay);

    if (displayL >= peakHoldL) { peakHoldL = displayL; holdFramesL = 30; }
    else if (--holdFramesL <= 0) { peakHoldL *= decay; holdFramesL = 0; }

    if (displayR >= peakHoldR) { peakHoldR = displayR; holdFramesR = 30; }
    else if (--holdFramesR <= 0) { peakHoldR *= decay; holdFramesR = 0; }

    repaint();
}

void LevelMeter::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const float gap = juce::jmax(1.0f, 2.0f * uiScale);
    const float barH = (r.getHeight() - gap) * 0.5f;

    const auto drawBar = [&](juce::Rectangle<float> bar, float level, float hold) {
        g.setColour(t::raised);
        g.fillRoundedRectangle(bar, 1.5f);

        // dBFS mapped over a 60 dB window, so quiet signals are visible rather than a dead bar.
        const float norm = level <= 0.0f
                               ? 0.0f
                               : juce::jlimit(0.0f, 1.0f,
                                              (juce::Decibels::gainToDecibels(level, -60.0f) + 60.0f)
                                                  / 66.0f);
        if (norm > 0.0f) {
            g.setColour(level >= 1.0f ? t::warn : t::secondary);
            g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * norm), 1.5f);
        }

        const float holdNorm = hold <= 0.0f
                                   ? 0.0f
                                   : juce::jlimit(0.0f, 1.0f,
                                                  (juce::Decibels::gainToDecibels(hold, -60.0f) + 60.0f)
                                                      / 66.0f);
        if (holdNorm > 0.01f) {
            g.setColour(hold >= 1.0f ? t::warn : t::text.withAlpha(0.65f));
            g.fillRect(bar.getX() + bar.getWidth() * holdNorm - 1.0f, bar.getY(), 1.5f,
                       bar.getHeight());
        }
    };

    drawBar(r.withHeight(barH), displayL, peakHoldL);
    drawBar(r.withHeight(barH).withY(r.getY() + barH + gap), displayR, peakHoldR);
}

// ---------------------------------------------------------------------------------------------
// Panel
// ---------------------------------------------------------------------------------------------
int Panel::headingHeight() const
{
    return heading.isEmpty() ? 0 : juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 9.0f);
}

juce::Rectangle<int> Panel::contentArea() const
{
    auto r = getLocalBounds().reduced(juce::roundToInt(7.0f * uiScale));
    r.removeFromTop(headingHeight());
    return r;
}

void Panel::paint(juce::Graphics& g)
{
    t::drawPanel(g, getLocalBounds().toFloat().reduced(0.5f));
    if (heading.isNotEmpty()) {
        auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                          juce::roundToInt(5.0f * uiScale));
        auto row = r.removeFromTop(headingHeight());
        t::drawHeading(g, row, heading, uiScale);
        if (note.isNotEmpty()) {
            g.setColour(t::textDim);
            g.setFont(t::uiFont(t::fontSize(9.5f, uiScale, 8.5f)));
            g.drawFittedText(note, row.removeFromRight(row.getWidth() * 3 / 5),
                             juce::Justification::centredRight, 1, 0.8f);
        }
    }
}

}  // namespace proteus::ui
