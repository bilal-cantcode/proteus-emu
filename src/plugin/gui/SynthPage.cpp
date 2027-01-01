#include "SynthPage.h"

#include "../PluginProcessor.h"

namespace proteus::ui {

namespace t = theme;

// ---------------------------------------------------------------------------------------------
// ArpStrip
// ---------------------------------------------------------------------------------------------
ArpStrip::ArpStrip(ProteusEmuProcessor& proc) : processor(proc)
{
    fieldSwitch.setHeading("Field");
    fieldSwitch.onChange = [this](int index) {
        stepGrid.setField(static_cast<StepField>(index));
    };

    stepGrid.setCompact(true);
    stepGrid.setStepsPerPage(16);
    stepGrid.getPattern = [this]() -> const ArpPattern& { return processor.getEditPattern(); };
    stepGrid.setStep = [this](int index, const ArpStep& s) { processor.setStep(index, s); };
    stepGrid.onSelectionChanged = [this](int index) {
        valuePanel.setStepIndex(index);
        pageSwitch.setSelected(index / 16, juce::dontSendNotification);
        if (onSelectionChanged) onSelectionChanged(index);
    };

    pageSwitch.onChange = [this](int index) { stepGrid.setPage(index); };

    valuePanel.getPattern = [this]() -> const ArpPattern& { return processor.getEditPattern(); };
    valuePanel.setStep = [this](int index, const ArpStep& s) { processor.setStep(index, s); };

    addAndMakeVisible(fieldSwitch);
    addAndMakeVisible(stepGrid);
    addAndMakeVisible(valuePanel);
    addAndMakeVisible(pageSwitch);

    valuePanel.setStepIndex(0);
}

void ArpStrip::setUiScale(float s)
{
    uiScale = s;
    fieldSwitch.setUiScale(s);
    stepGrid.setUiScale(s);
    valuePanel.setUiScale(s);
    pageSwitch.setUiScale(s);
    resized();
    repaint();
}

void ArpStrip::refresh()
{
    valuePanel.refresh();
    stepGrid.repaint();
}

void ArpStrip::setPlayheadStep(int step) { stepGrid.setPlayheadStep(step); }

void ArpStrip::setSelectedStep(int step)
{
    stepGrid.setSelectedStep(step, juce::dontSendNotification);
    valuePanel.setStepIndex(step);
    pageSwitch.setSelected(step / 16, juce::dontSendNotification);
}

void ArpStrip::paint(juce::Graphics& g)
{
    t::drawPanel(g, getLocalBounds().toFloat().reduced(0.5f));
    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                      juce::roundToInt(5.0f * uiScale));
    const int headingH = juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 6.0f);
    auto heading = r.removeFromTop(headingH);
    t::drawHeading(g, heading, "Arpeggiator", uiScale);

    g.setColour(t::textDim.withAlpha(0.7f));
    g.setFont(t::uiFont(t::fontSize(9.5f, uiScale, 8.5f)));
    g.drawText("full editor and pattern browser on the ARP page",
               heading, juce::Justification::centredRight, false);
}

void ArpStrip::resized()
{
    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                      juce::roundToInt(5.0f * uiScale));
    r.removeFromTop(juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 6.0f));

    const int gap = juce::jmax(3, juce::roundToInt(6.0f * uiScale));

    fieldSwitch.setBounds(r.removeFromLeft(juce::roundToInt(84.0f * uiScale)));
    r.removeFromLeft(gap);

    valuePanel.setBounds(r.removeFromRight(juce::roundToInt(196.0f * uiScale)));
    r.removeFromRight(gap);

    pageSwitch.setBounds(r.removeFromBottom(juce::roundToInt(17.0f * uiScale))
                             .removeFromLeft(juce::roundToInt(104.0f * uiScale)));
    stepGrid.setBounds(r);
}

// ---------------------------------------------------------------------------------------------
// SynthPage
// ---------------------------------------------------------------------------------------------
SynthPage::SynthPage(ProteusEmuProcessor& proc)
    : processor(proc),
      osc(proc.getState(), 1),
      filter(proc.getState(), 1),
      volEnv(proc.getState(), 1, "Volume Envelope", "volenv", false),
      filtEnv(proc.getState(), 1, "Filter Envelope", "filtenv", true),
      auxEnv(proc.getState(), 1, "Aux Envelope", "auxenv", true),
      lfo1(proc.getState(), 1, 1),
      lfo2(proc.getState(), 1, 2),
      matrix(proc.getState(), 1),
      arpStrip(proc)
{
    layerTabs.setHeading("Layer");
    layerTabs.onChange = [this](int index) {
        applyLayer(index + 1);
        if (onLayerChanged) onLayerChanged(index + 1);
    };

    arpStrip.onSelectionChanged = [this](int step) {
        if (onStepSelectionChanged) onStepSelectionChanged(step);
    };

    addAndMakeVisible(layerTabs);

    designView.setViewedComponent(&designHolder, false);
    designView.setScrollBarsShown(true, false);
    designView.setScrollBarThickness(10);
    addAndMakeVisible(designView);

    for (auto* panel : std::initializer_list<juce::Component*>{
             &osc, &filter, &volEnv, &filtEnv, &auxEnv, &lfo1, &lfo2, &matrix })
        designHolder.addAndMakeVisible(panel);

    deepEditNotice.setJustificationType(juce::Justification::centred);
    deepEditNotice.setColour(juce::Label::textColourId, t::textDim);
    deepEditNotice.setInterceptsMouseClicks(false, false);
    addChildComponent(deepEditNotice);

    addAndMakeVisible(arpStrip);
}

void SynthPage::setDeepEditEnabled(bool enabled, int selectedPart1Based)
{
    deepEditEnabled = enabled;
    selectedPart    = selectedPart1Based;
    layerTabs.setEnabled(enabled);
    refreshNotices();
    resized();
}

void SynthPage::refreshNotices()
{
    const int layers = processor.editableLayerCount();
    const bool missing = layers > 0 && getLayer() > layers;
    const bool usable = deepEditEnabled && !missing;

    // One call, because JUCE propagates insensitivity down: every knob, box and cord row inside
    // the holder stops taking the mouse with it.
    if (designHolder.isEnabled() != usable) {
        designHolder.setEnabled(usable);
        designView.setAlpha(usable ? 1.0f : 0.45f);
    }

    juce::String text;
    if (!deepEditEnabled)
        text = "These pages edit PART 1. Part " + juce::String(selectedPart)
             + " has its mixer and setup parameters but no deep edit.";
    else if (missing)
        text = "This preset has " + juce::String(layers) + (layers == 1 ? " layer" : " layers")
             + ", so there is no layer " + juce::String(getLayer()) + " to edit.";
    else if (layers > params::kNumLayers)
        text = "This preset has " + juce::String(layers) + " layers. The tabs edit the first "
             + juce::String(params::kNumLayers) + "; the strip below moves them all.";
    if (deepEditNotice.getText() != text) deepEditNotice.setText(text, juce::dontSendNotification);
    deepEditNotice.setVisible(text.isNotEmpty());

    // A modulator that no cord uses is silent however it is set. Saying so beats letting its knobs
    // look broken.
    using S = proteus::ModSource;
    const int layer = getLayer();
    const auto used = [&](std::initializer_list<S> s) { return missing || processor.anyCordUses(layer, s); };
    const juce::String unused = "no patch cord uses this";
    lfo1.setNote(used({ S::Lfo1Plus, S::Lfo1Bipolar }) ? juce::String() : unused);
    lfo2.setNote(used({ S::Lfo2Plus, S::Lfo2Bipolar }) ? juce::String() : unused);
    auxEnv.setNote(used({ S::AuxEnvPlus, S::AuxEnvBipolar, S::AuxEnvLess }) ? juce::String() : unused);
    filtEnv.setNote(used({ S::FilEnvPlus, S::FilEnvBipolar, S::FilEnvLess }) ? juce::String()
                                                                            : "not patched: raise Amt to hear it");
}

void SynthPage::applyLayer(int layer)
{
    osc.setLayer(layer);
    filter.setLayer(layer);
    volEnv.setLayer(layer);
    filtEnv.setLayer(layer);
    auxEnv.setLayer(layer);
    lfo1.setLayer(layer);
    lfo2.setLayer(layer);
    matrix.setLayer(layer);
    refreshNotices();
    setUiScale(uiScale);
}

void SynthPage::setLayer(int layer1Based)
{
    layerTabs.setSelected(layer1Based - 1, juce::dontSendNotification);
    applyLayer(layer1Based);
}

void SynthPage::setUiScale(float s)
{
    uiScale = s;
    layerTabs.setUiScale(s);
    osc.setUiScale(s);
    filter.setUiScale(s);
    volEnv.setUiScale(s);
    filtEnv.setUiScale(s);
    auxEnv.setUiScale(s);
    lfo1.setUiScale(s);
    lfo2.setUiScale(s);
    matrix.setUiScale(s);
    arpStrip.setUiScale(s);
    resized();
}

void SynthPage::refreshPattern() { arpStrip.refresh(); }
void SynthPage::setPlayheadStep(int step) { arpStrip.setPlayheadStep(step); }
void SynthPage::setSelectedStep(int step) { arpStrip.setSelectedStep(step); }

void SynthPage::updateTelemetry()
{
    refreshNotices();
    auto& tele = processor.getTelemetry();
    const int layer = juce::jlimit(0, params::kNumLayers - 1, getLayer() - 1);
    const bool live = tele.modulatorsLive.load(std::memory_order_relaxed);

    // With no engine reporting, -1 tells the panels to draw no live dot at all. A dot parked at
    // zero would read as "the envelope is idle", which is a different and untrue statement.
    const auto envAt = [&](int slot) {
        return live ? tele.envLevel[static_cast<std::size_t>(layer)][static_cast<std::size_t>(slot)]
                          .load(std::memory_order_relaxed)
                    : -1.0f;
    };
    volEnv.setLiveLevel(envAt(0));
    filtEnv.setLiveLevel(envAt(1));
    auxEnv.setLiveLevel(envAt(2));

    const auto lfoAt = [&](int slot) {
        return live ? tele.lfoValue[static_cast<std::size_t>(layer)][static_cast<std::size_t>(slot)]
                          .load(std::memory_order_relaxed)
                    : -2.0f;
    };
    lfo1.setLiveValue(lfoAt(0));
    lfo2.setLiveValue(lfoAt(1));
}

void SynthPage::resized()
{
    auto r = getLocalBounds();
    const int gap = juce::jmax(3, juce::roundToInt(7.0f * uiScale));
    const bool compact = getWidth() < t::kCompactWidth;

    // Bottom up: the arp strip is fixed furniture and the sound-design panels take whatever is
    // left, so a strip a player touches during a song never shrinks to make room for an envelope.
    // The macro knobs used to sit below this one. They now belong to the editor, above the
    // keyboard, where they are on screen whichever page is showing -- on the hardware the Quick
    // Edit knobs are always under your hand, and a macro row you have to find a page for is a
    // macro row nobody turns.
    // "About 150px" at the reference width, scaled, with a floor that keeps the 16 bars hittable.
    arpStrip.setBounds(r.removeFromBottom(
        juce::jmax(112, juce::roundToInt((compact ? 128.0f : 150.0f) * uiScale))));
    r.removeFromBottom(gap);

    {
        auto head = r.removeFromTop(juce::roundToInt(42.0f * uiScale));
        layerTabs.setBounds(head.removeFromLeft(juce::roundToInt(190.0f * uiScale)));
        // Beside the layer tabs, in the space the tabs do not use, so it is read before the
        // player reaches for a knob that is not the one they think it is.
        head.removeFromLeft(gap);
        deepEditNotice.setBounds(head);
        deepEditNotice.setFont(t::uiFont(t::fontSize(11.0f, uiScale, 9.0f)));
    }
    r.removeFromTop(gap);

    designView.setBounds(r);

    // The holder is as tall as the viewport when there is room, and no shorter than the panels
    // need. When the window cannot give them that, the difference becomes scroll rather than
    // squash: every knob stays full size and reachable.
    // Absolute, then scaled UP for large windows — never down. The minimum is about how many
    // pixels a knob and a readable label actually need, and that does not shrink just because the
    // window did. Scaling it down was why everything collapsed at 800x480 instead of scrolling.
    const int minHeight = juce::jmax(t::kSoundDesignMinHeight,
                                     juce::roundToInt(t::kSoundDesignMinHeight * uiScale));
    const int holderHeight = juce::jmax(r.getHeight(), minHeight);
    const bool scrolls = holderHeight > r.getHeight();
    const int holderWidth = r.getWidth() - (scrolls ? designView.getScrollBarThickness() : 0);

    designHolder.setSize(holderWidth, holderHeight);
    layoutDesignPanels(designHolder.getLocalBounds());
}

void SynthPage::layoutDesignPanels(juce::Rectangle<int> r)
{
    const int gap = juce::jmax(3, juce::roundToInt(7.0f * uiScale));
    const bool narrow = r.getWidth() < t::kCompactWidth;

    // The matrix is the one panel that scrolls internally, so it gets a bounded share and the rest
    // of the page keeps its proportions as the window grows.
    auto matrixArea = r.removeFromBottom(
        juce::jlimit(96, juce::roundToInt(220.0f * uiScale), juce::roundToInt(r.getHeight() * 0.3f)));
    r.removeFromBottom(gap);
    matrix.setBounds(matrixArea);

    if (narrow) {
        // Narrow: two columns. Sources down the left, envelopes down the right. At this width
        // three columns gives each knob about 26 px and nothing is grabbable.
        const int colW = (r.getWidth() - gap) / 2;
        auto left = r.removeFromLeft(colW);
        r.removeFromLeft(gap);
        auto right = r;

        const int leftRow = (left.getHeight() - gap * 2) / 3;
        osc.setBounds(left.removeFromTop(leftRow));
        left.removeFromTop(gap);
        filter.setBounds(left.removeFromTop(leftRow));
        left.removeFromTop(gap);
        {
            const int half = (left.getWidth() - gap) / 2;
            auto a = left.removeFromLeft(half);
            left.removeFromLeft(gap);
            lfo1.setBounds(a);
            lfo2.setBounds(left);
        }

        const int rightRow = (right.getHeight() - gap * 2) / 3;
        volEnv.setBounds(right.removeFromTop(rightRow));
        right.removeFromTop(gap);
        filtEnv.setBounds(right.removeFromTop(rightRow));
        right.removeFromTop(gap);
        auxEnv.setBounds(right);
        return;
    }

    // Wide: three columns. Sources on the left, modulators in the middle, envelopes on the right,
    // which is the order a signal actually travels and the order a player reads.
    const int colW = (r.getWidth() - gap * 2) / 3;
    auto left = r.removeFromLeft(colW);
    r.removeFromLeft(gap);
    auto mid = r.removeFromLeft(colW);
    r.removeFromLeft(gap);
    auto right = r;

    {
        const int half = (left.getHeight() - gap) / 2;
        osc.setBounds(left.removeFromTop(half));
        left.removeFromTop(gap);
        filter.setBounds(left);
    }
    {
        const int half = (mid.getHeight() - gap) / 2;
        lfo1.setBounds(mid.removeFromTop(half));
        mid.removeFromTop(gap);
        lfo2.setBounds(mid);
    }
    {
        const int third = (right.getHeight() - gap * 2) / 3;
        volEnv.setBounds(right.removeFromTop(third));
        right.removeFromTop(gap);
        filtEnv.setBounds(right.removeFromTop(third));
        right.removeFromTop(gap);
        auxEnv.setBounds(right);
    }
}

}  // namespace proteus::ui
