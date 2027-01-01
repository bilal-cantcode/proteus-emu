#include "Panels.h"

#include "../FilterTypeNames.h"
#include "../ParameterLayout.h"

#include "proteus/Lfo.h"
#include "proteus/ModMatrix.h"
#include "proteus/VoiceEngine.h"   // kMacroName: the knobs are named for what they drive

namespace proteus::ui {

namespace t = theme;
namespace p = params;

namespace {

/// A middle dot with spaces, written as explicit UTF-8 bytes. A bare "·" in a narrow string
/// literal depends on the compiler's execution charset, and when it is wrong the user sees
/// mojibake rather than a separator.
const juce::String kDot = juce::String::fromUTF8(" \xc2\xb7 ");

/// Lays children out in a row with equal widths. Used everywhere a panel is "some knobs".
void layoutRow(const std::vector<juce::Component*>& items, juce::Rectangle<int> area, int gap)
{
    if (items.empty()) return;
    const int n = static_cast<int>(items.size());
    const int w = (area.getWidth() - gap * (n - 1)) / n;
    int x = area.getX();
    for (int i = 0; i < n; ++i) {
        const int width = (i == n - 1) ? area.getRight() - x : w;
        items[static_cast<std::size_t>(i)]->setBounds(x, area.getY(), width, area.getHeight());
        x += width + gap;
    }
}

/// Watches one parameter and mirrors it into an atomic, so `paint` never reads the APVTS.
/// `paint` can run on a different thread from the one that changed the value, and reading a
/// parameter object from the paint callback is how a plugin ends up with a torn `juce::String`.
///
/// NOTE: `juce::ParameterAttachment` calls back with `convertFrom0to1(value)` — the DENORMALISED
/// value, in the parameter's own units. A filter type arrives as 0..49, Freq as 0..255, an
/// envelope rate as 0..127. Do not scale it again.
std::unique_ptr<juce::ParameterAttachment> mirror(juce::AudioProcessorValueTreeState& state,
                                                  const juce::String& id,
                                                  std::atomic<float>& target,
                                                  juce::Component& toRepaint)
{
    auto* param = state.getParameter(id);
    jassert(param != nullptr);
    if (param == nullptr) return nullptr;

    auto attachment = std::make_unique<juce::ParameterAttachment>(
        *param,
        [&target, &toRepaint](float v) {
            target.store(v, std::memory_order_relaxed);
            toRepaint.repaint();
        },
        nullptr);
    attachment->sendInitialUpdate();
    return attachment;
}

/// Greys out the entries of a patch-cord list that the engine does not act on. A preset that uses one
/// still shows it; it just cannot be picked.
template <typename IsLive>
void disableDead(juce::ComboBox& box, IsLive isLive)
{
    for (int i = 0; i < box.getNumItems(); ++i)
        box.setItemEnabled(box.getItemId(i), isLive(i));
}

/// For DRAWING only, a stored 0..1 envelope rate is mapped to a normalised time
/// with a square law, which is the right general shape for a synth rate table: the low half of the
/// dial covers short times. This affects the picture, not the sound.
float rateToNormalisedTime(float rate01)
{
    const float x = juce::jlimit(0.0f, 1.0f, rate01);
    return x * x;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// OscPanel
// ---------------------------------------------------------------------------------------------
OscPanel::OscPanel(juce::AudioProcessorValueTreeState& s, int part)
    : LayerPanel(s, "Oscillator / Sample", part)
{
    setLayer(1);
}

void OscPanel::setLayer(int layer)
{
    layerIndex = layer;
    knobs.clear();
    enable.reset();

    const auto add = [&](const char* section, const char* control, const char* label,
                         bool bipolar) {
        auto k = std::make_unique<ParamKnob>(state, layerParamId(partIndex, layer, section, control),
                                            label, bipolar);
        addAndMakeVisible(*k);
        knobs.push_back(std::move(k));
    };

    // `sample_index` has no knob. A layer here is a whole map of samples rather than one, so there is
    // no single number to show and nothing reads the parameter.
    add("sample", "coarse", "Coarse",  true);
    add("sample", "fine",   "Fine",    true);
    add("sample", "delay",  "Delay",   false);
    add("layer",  "level",  "Level",   false);
    add("layer",  "pan",    "Pan",     true);

    enable = std::make_unique<ParamToggle>(state, layerParamId(partIndex, layer, "layer", "enable"),
                                          "Layer " + juce::String(layer));
    addAndMakeVisible(*enable);

    resized();
}

void OscPanel::setUiScale(float s)
{
    uiScale = s;
    for (auto& k : knobs) k->setUiScale(s);
    if (enable) enable->setUiScale(s);
    repaint();
}

void OscPanel::resized()
{
    auto area = contentArea();
    if (area.isEmpty() || knobs.empty()) return;

    const int gap = juce::jmax(2, juce::roundToInt(5.0f * uiScale));
    if (enable) enable->setBounds(area.removeFromBottom(juce::roundToInt(20.0f * uiScale)));
    area.removeFromBottom(gap);

    // Two rows, so the knobs stay big enough to grab at 800 px wide. A single row of six
    // gives 6 px of knob on a Pi screen, which is a dot, not a control.
    const int rowH = (area.getHeight() - gap) / 2;
    auto top = area.removeFromTop(rowH);
    area.removeFromTop(gap);

    std::vector<juce::Component*> first, second;
    for (std::size_t i = 0; i < knobs.size(); ++i)
        (i < 3 ? first : second).push_back(knobs[i].get());

    layoutRow(first, top, gap);
    layoutRow(second, area, gap);
}

// ---------------------------------------------------------------------------------------------
// FilterPanel
// ---------------------------------------------------------------------------------------------
FilterPanel::FilterPanel(juce::AudioProcessorValueTreeState& s, int part)
    : LayerPanel(s, "Z-Plane Filter", part)
{
    setLayer(1);
}

FilterPanel::~FilterPanel() = default;

void FilterPanel::setLayer(int layer)
{
    layerIndex = layer;
    typeWatch.reset();
    freqWatch.reset();
    qWatch.reset();

    type = std::make_unique<ParamChoice>(state, layerParamId(partIndex, layer, "filter", "type"),
                                        "Type");
    // "Freq = morph" is on the knob because it is the single most surprising thing about this
    // instrument: there is no morph control, Freq is the morph axis.
    freq = std::make_unique<ParamKnob>(state, layerParamId(partIndex, layer, "filter", "freq"),
                                      "Freq / Morph", false);
    q = std::make_unique<ParamKnob>(state, layerParamId(partIndex, layer, "filter", "q"), "Q", false);

    addAndMakeVisible(*type);
    addAndMakeVisible(*freq);
    addAndMakeVisible(*q);

    typeWatch = mirror(state, layerParamId(partIndex, layer, "filter", "type"), typeValue, *this);
    freqWatch = mirror(state, layerParamId(partIndex, layer, "filter", "freq"), freqValue, *this);
    qWatch    = mirror(state, layerParamId(partIndex, layer, "filter", "q"), qValue, *this);

    resized();
}

void FilterPanel::setUiScale(float s)
{
    uiScale = s;
    if (type) type->setUiScale(s);
    if (freq) freq->setUiScale(s);
    if (q) q->setUiScale(s);
    repaint();
}

void FilterPanel::resized()
{
    auto area = contentArea();
    if (area.isEmpty() || !type) return;

    const int gap = juce::jmax(2, juce::roundToInt(5.0f * uiScale));

    if (type) type->setBounds(area.removeFromTop(juce::roundToInt(34.0f * uiScale)));
    area.removeFromTop(gap);

    // The response graphic is decoration and was wasting space, so it gets a fixed small strip at
    // the bottom and the knobs get everything else.
    responseArea = area.removeFromBottom(juce::jmin(area.getHeight() / 3,
                                                    juce::roundToInt(46.0f * uiScale)));
    area.removeFromBottom(gap);

    std::vector<juce::Component*> items{ freq.get(), q.get() };
    layoutRow(items, area, gap);
}

void FilterPanel::drawResponse(juce::Graphics& g, juce::Rectangle<float> r) const
{
    g.setColour(t::ground);
    g.fillRoundedRectangle(r, 2.0f);

    const int typeIndex = juce::jlimit(0, p::kFilterTypeCount - 1,
                                       juce::roundToInt(typeValue.load()));
    const juce::String cls{ kFilterTypeClass[typeIndex] };

    // Freq is the morph axis, so it moves the whole shape rather than only a corner. Normalised
    // from the hardware's 0-255.
    const float fx = juce::jlimit(0.03f, 0.97f, freqValue.load() / 255.0f);
    const float qn = juce::jlimit(0.0f, 1.0f, qValue.load() / 127.0f);

    const auto plot = r.reduced(3.0f, 2.0f);
    juce::Path curve;
    constexpr int steps = 56;

    for (int i = 0; i <= steps; ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(steps);
        float y;  // 0 at the bottom, 1 at the top

        const float d = (x - fx);
        const float peak = qn * 0.85f * std::exp(-(d * d) / 0.0024f);

        if (cls == "LPF")       y = 1.0f / (1.0f + std::pow(x / fx, 6.0f)) + peak;
        else if (cls == "HPF")  y = 1.0f / (1.0f + std::pow(fx / juce::jmax(0.02f, x), 6.0f)) + peak;
        else if (cls == "BPF")  y = std::exp(-(d * d) / (0.012f + 0.03f * (1.0f - qn))) + peak * 0.4f;
        else if (cls == "EQ+")  y = 0.5f + peak;
        else if (cls == "EQ-")  y = 0.5f - peak;
        else if (cls == "VOW") {
            // Three formants, which is what makes a vowel a vowel. Their spacing follows Freq
            // because Freq is the morph.
            y = 0.12f;
            for (int f = 0; f < 3; ++f) {
                const float c = fx * (0.45f + 0.42f * static_cast<float>(f));
                const float dd = x - c;
                y += (0.75f - 0.16f * static_cast<float>(f))
                   * std::exp(-(dd * dd) / (0.006f + 0.012f * (1.0f - qn)));
            }
        } else if (cls == "PHA" || cls == "FLG") {
            y = 0.5f + 0.42f * std::sin((x * 14.0f + fx * 8.0f) * juce::MathConstants<float>::pi)
                       * (0.35f + 0.65f * qn);
        } else if (cls == "REZ") {
            y = 1.0f / (1.0f + std::pow(x / fx, 8.0f)) + peak * 1.25f;
        } else {
            y = 0.5f + peak;  // DST, SFX, WAH: bespoke, and honestly not derivable from prose
        }

        y = juce::jlimit(0.0f, 1.0f, y);
        const auto pt = juce::Point<float>(plot.getX() + x * plot.getWidth(),
                                          plot.getBottom() - y * plot.getHeight());
        if (i == 0) curve.startNewSubPath(pt); else curve.lineTo(pt);
    }

    g.setColour(t::secondary.withAlpha(0.85f));
    g.strokePath(curve, juce::PathStrokeType(juce::jmax(1.0f, 1.3f * uiScale)));

    // The caption is not optional. A curve next to a filter looks like a measurement, and this is
    // not one: 18 of the 50 types need hardware to measure and the engine is being built
    // elsewhere. Saying so costs 9 px and avoids a claim we cannot support.
    if (r.getHeight() >= 28.0f) {
        g.setColour(t::textDim.withAlpha(0.75f));
        g.setFont(t::uiFont(juce::jmax(8.0f, 8.5f * uiScale)));
        g.drawText(cls + kDot + juce::String(kFilterTypePoles[typeIndex]) + "-pole" + kDot
                       + "schematic",
                   r.toNearestInt().reduced(4, 1), juce::Justification::bottomRight, false);
    }
}

void FilterPanel::paint(juce::Graphics& g)
{
    Panel::paint(g);
    if (!responseArea.isEmpty()) drawResponse(g, responseArea.toFloat());
}

// ---------------------------------------------------------------------------------------------
// EnvelopePanel
// ---------------------------------------------------------------------------------------------
EnvelopePanel::EnvelopePanel(juce::AudioProcessorValueTreeState& s, int part, juce::String title,
                             const char* section, bool hasAmount)
    : LayerPanel(s, std::move(title), part), sectionName(section), withAmount(hasAmount)
{
    setLayer(1);
}

EnvelopePanel::~EnvelopePanel() = default;

void EnvelopePanel::setLayer(int layer)
{
    layerIndex = layer;
    knobs.clear();
    watches.clear();

    static const char* controls[] = { "attack", "hold", "decay", "sustain", "release", "amount" };
    static const char* labels[]   = { "A", "H", "D", "S", "R", "Amt" };
    const int count = withAmount ? 6 : 5;

    for (int i = 0; i < count; ++i) {
        const auto id = layerParamId(partIndex, layer, sectionName, controls[i]);
        auto k = std::make_unique<ParamKnob>(state, id, labels[i],
                                             juce::String(controls[i]) == "amount");
        addAndMakeVisible(*k);
        knobs.push_back(std::move(k));
        watches.push_back(mirror(state, id, values[static_cast<std::size_t>(i)], *this));
    }

    resized();
}

void EnvelopePanel::setUiScale(float s)
{
    uiScale = s;
    for (auto& k : knobs) k->setUiScale(s);
    repaint();
}

void EnvelopePanel::setLiveLevel(float level)
{
    if (juce::approximatelyEqual(level, liveLevel)) return;
    liveLevel = level;
    repaint(curveArea);
}

void EnvelopePanel::resized()
{
    auto area = contentArea();
    if (area.isEmpty() || knobs.empty()) return;

    const int gap = juce::jmax(2, juce::roundToInt(4.0f * uiScale));
    curveArea = area.removeFromTop(juce::jmax(juce::roundToInt(26.0f * uiScale),
                                              area.getHeight() / 3));
    area.removeFromTop(gap);

    std::vector<juce::Component*> items;
    for (auto& k : knobs) items.push_back(k.get());
    layoutRow(items, area, gap);
}

void EnvelopePanel::drawCurve(juce::Graphics& g, juce::Rectangle<float> r) const
{
    g.setColour(t::ground);
    g.fillRoundedRectangle(r, 2.0f);

    const float a = rateToNormalisedTime(values[0].load());
    const float h = rateToNormalisedTime(values[1].load());
    const float d = rateToNormalisedTime(values[2].load());
    const float sus = juce::jlimit(0.0f, 1.0f, values[3].load() / 127.0f);
    const float rel = rateToNormalisedTime(values[4].load());

    // The sustain segment gets a fixed slice of the picture: it has no duration of its own, it
    // lasts as long as the key is held, and drawing it as zero-width makes a long release look
    // like it starts at the decay.
    constexpr float sustainShare = 0.18f;
    const float timed = a + h + d + rel;
    const float scale = timed > 0.0001f ? (1.0f - sustainShare) / timed : 0.0f;

    const auto plot = r.reduced(3.0f, 3.0f);
    const auto at = [&](float xNorm, float yNorm) {
        return juce::Point<float>(plot.getX() + xNorm * plot.getWidth(),
                                  plot.getBottom() - yNorm * plot.getHeight());
    };

    float x = 0.0f;
    juce::Path path;
    path.startNewSubPath(at(0.0f, 0.0f));
    x += a * scale;              path.lineTo(at(x, 1.0f));
    x += h * scale;              path.lineTo(at(x, 1.0f));
    x += d * scale;              path.lineTo(at(x, sus));
    const float sustainStart = x;
    x += sustainShare;           path.lineTo(at(x, sus));
    const float releaseStart = x;
    x += rel * scale;            path.lineTo(at(juce::jmin(1.0f, x), 0.0f));

    g.setColour(t::accent.withAlpha(0.14f));
    {
        auto filled = path;
        filled.lineTo(at(juce::jmin(1.0f, x), 0.0f));
        filled.closeSubPath();
        g.fillPath(filled);
    }
    g.setColour(t::accent);
    g.strokePath(path, juce::PathStrokeType(juce::jmax(1.0f, 1.4f * uiScale)));

    // The held-key span, marked so the sustain segment is not read as a time.
    g.setColour(t::textDim.withAlpha(0.35f));
    g.drawVerticalLine(juce::roundToInt(at(sustainStart, 0.0f).x), plot.getY(), plot.getBottom());
    g.drawVerticalLine(juce::roundToInt(at(releaseStart, 0.0f).x), plot.getY(), plot.getBottom());

    // The live dot appears only when the engine is actually reporting. With no engine there is no
    // dot, which is the honest picture: the curve is what you are editing, not what is playing.
    if (liveLevel >= 0.0f) {
        g.setColour(t::secondary);
        g.fillEllipse(juce::Rectangle<float>(5.0f, 5.0f)
                          .withCentre(at(releaseStart, juce::jlimit(0.0f, 1.0f, liveLevel))));
    }
}

void EnvelopePanel::paint(juce::Graphics& g)
{
    Panel::paint(g);
    if (!curveArea.isEmpty()) drawCurve(g, curveArea.toFloat());
}

// ---------------------------------------------------------------------------------------------
// LfoPanel
// ---------------------------------------------------------------------------------------------
LfoPanel::LfoPanel(juce::AudioProcessorValueTreeState& s, int part, int lfoNumber)
    : LayerPanel(s, "LFO " + juce::String(lfoNumber), part), number(lfoNumber)
{
    setLayer(1);
}

LfoPanel::~LfoPanel() = default;

void LfoPanel::setLayer(int layer)
{
    layerIndex = layer;
    knobs.clear();
    shapeWatch.reset();

    const juce::String section = "lfo" + juce::String(number);
    const auto id = [&](const char* control) {
        return layerParamId(partIndex, layer, section.toRawUTF8(), control);
    };

    shape = std::make_unique<ParamChoice>(state, id("shape"), "Shape");
    addAndMakeVisible(*shape);

    for (const auto* c : { "rate", "delay", "variation" }) {
        auto k = std::make_unique<ParamKnob>(
            state, id(c), juce::String(c).substring(0, 1).toUpperCase() + juce::String(c).substring(1),
            false);
        addAndMakeVisible(*k);
        knobs.push_back(std::move(k));
    }

    shapeWatch = mirror(state, id("shape"), shapeValue, *this);
    resized();
}

void LfoPanel::setUiScale(float s)
{
    uiScale = s;
    if (shape) shape->setUiScale(s);
    for (auto& k : knobs) k->setUiScale(s);
    repaint();
}

void LfoPanel::setLiveValue(float v)
{
    if (juce::approximatelyEqual(v, liveValue)) return;
    liveValue = v;
    repaint(shapeArea);
}

void LfoPanel::resized()
{
    auto area = contentArea();
    if (area.isEmpty() || !shape) return;

    const int gap = juce::jmax(2, juce::roundToInt(4.0f * uiScale));
    shape->setBounds(area.removeFromTop(juce::roundToInt(34.0f * uiScale)));
    area.removeFromTop(gap);
    shapeArea = area.removeFromTop(juce::jmin(area.getHeight() / 3,
                                              juce::roundToInt(30.0f * uiScale)));
    area.removeFromTop(gap);

    std::vector<juce::Component*> items;
    for (auto& k : knobs) items.push_back(k.get());
    layoutRow(items, area, gap);
}

void LfoPanel::drawShape(juce::Graphics& g, juce::Rectangle<float> r) const
{
    g.setColour(t::ground);
    g.fillRoundedRectangle(r, 2.0f);

    const int idx = juce::jlimit(0, static_cast<int>(p::kNumLfoShapes) - 1,
                                 juce::roundToInt(shapeValue.load()));
    const auto plot = r.reduced(3.0f, 3.0f);

    juce::Path path;
    constexpr int steps = 72;
    juce::Random rng{ 0x517e1f0 };  // fixed seed: the random shapes must draw the same every frame

    std::uint32_t drawRng = 0x517e1f0u;

    float sampleHold = rng.nextFloat() * 2.0f - 1.0f;
    for (int i = 0; i <= steps; ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(steps);
        const float phase = x * 2.0f;  // two cycles across the window
        const float frac = phase - std::floor(phase);
        float y = 0.0f;

        switch (idx) {
            case 6:   // random: a staircase, held for a cycle at a time
                if (i % 9 == 0) sampleHold = rng.nextFloat() * 2.0f - 1.0f;
                y = sampleHold;
                break;
            case 7:   // random smooth
                y = std::sin(frac * juce::MathConstants<float>::twoPi * 0.7f)
                  * 0.6f + std::sin(frac * 5.3f) * 0.3f;
                break;
            default:  // drawn by the code that plays it
                y = proteus::LfoBank<1>::shapeValue(proteus::lfoShapeForChoice(idx), frac, drawRng);
                break;
        }

        const auto pt = juce::Point<float>(plot.getX() + x * plot.getWidth(),
                                          plot.getCentreY() - y * plot.getHeight() * 0.44f);
        if (i == 0) path.startNewSubPath(pt); else path.lineTo(pt);
    }

    g.setColour(t::textDim.withAlpha(0.25f));
    g.drawHorizontalLine(juce::roundToInt(plot.getCentreY()), plot.getX(), plot.getRight());
    g.setColour(t::accent.withAlpha(0.9f));
    g.strokePath(path, juce::PathStrokeType(juce::jmax(1.0f, 1.3f * uiScale)));

    if (liveValue >= -1.0f) {
        g.setColour(t::secondary);
        g.fillEllipse(juce::Rectangle<float>(5.0f, 5.0f).withCentre(
            { plot.getRight() - 3.0f, plot.getCentreY() - liveValue * plot.getHeight() * 0.44f }));
    }
}

void LfoPanel::paint(juce::Graphics& g)
{
    Panel::paint(g);
    if (!shapeArea.isEmpty()) drawShape(g, shapeArea.toFloat());
}

// ---------------------------------------------------------------------------------------------
// ModMatrixPanel
// ---------------------------------------------------------------------------------------------
class ModMatrixPanel::Row : public juce::Component {
public:
    Row(juce::AudioProcessorValueTreeState& s, int part, int layer, int cord)
        : index(cord)
    {
        source = std::make_unique<ParamChoice>(s, cordParamId(part, layer, cord, "source"), "");
        dest   = std::make_unique<ParamChoice>(s, cordParamId(part, layer, cord, "dest"), "");
        amount = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal,
                                               juce::Slider::NoTextBox);
        // -100..+100, so it fills from the centre: an amount of 0 is "not routed" and has to look
        // like nothing rather than like a cord at half strength.
        amount->getProperties().set(ProteusLookAndFeel::kBipolarProperty, true);

        disableDead(source->getBox(), [](int i) {
            return proteus::isModSourceLive(static_cast<proteus::ModSource>(i));
        });
        disableDead(dest->getBox(), [](int i) {
            return proteus::isModDestLive(static_cast<proteus::ModDest>(i));
        });

        source->setShowLabel(false);
        dest->setShowLabel(false);

        addAndMakeVisible(*source);
        addAndMakeVisible(*dest);
        addAndMakeVisible(*amount);

        amountAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            s, cordParamId(part, layer, cord, "amount"), *amount);

        // A cord pointing at a note-on destination takes effect when the voice starts and never
        // again, whatever its source does — Filter Res because the hardware latches Q, and Sample
        // Start and the envelope triggers because they are events. The row says so rather than
        // leaving the player to wonder why a live LFO on Q does nothing. `isLatchedDest` is the
        // engine's own answer, so the UI and the matrix can never disagree about which rows these
        // are.
        destWatch = std::make_unique<juce::ParameterAttachment>(
            *s.getParameter(cordParamId(part, layer, cord, "dest")),
            [this](float v) {
                const int index = juce::roundToInt(v);
                const bool latched =
                    index >= 0 && index < static_cast<int>(proteus::kNumModDests)
                    && proteus::isLatchedDest(static_cast<proteus::ModDest>(index));
                if (latched != showsLatched) { showsLatched = latched; repaint(); }
            },
            nullptr);
        destWatch->sendInitialUpdate();
    }

    void setUiScale(float s)
    {
        scale = s;
        source->setUiScale(s);
        dest->setUiScale(s);
        resized();
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(t::textDim);
        g.setFont(t::valueFont(juce::jmax(9.0f, 9.5f * scale)));
        g.drawText(juce::String(index).paddedLeft('0', 2),
                   getLocalBounds().removeFromLeft(juce::roundToInt(18.0f * scale)),
                   juce::Justification::centred, false);

        if (showsLatched) {
            g.setColour(t::secondary.withAlpha(0.8f));
            g.setFont(t::uiFont(juce::jmax(8.0f, 8.5f * scale)));
            g.drawText("note-on", latchArea, juce::Justification::centredRight, false);
        }
    }

    void resized() override
    {
        auto r = getLocalBounds();
        const int gap = juce::jmax(2, juce::roundToInt(3.0f * scale));
        r.removeFromLeft(juce::roundToInt(18.0f * scale));

        const int choiceW = juce::jmax(60, juce::roundToInt(r.getWidth() * 0.3f));
        source->setBounds(r.removeFromLeft(choiceW));
        r.removeFromLeft(gap);
        dest->setBounds(r.removeFromLeft(choiceW));
        r.removeFromLeft(gap);

        latchArea = r.removeFromRight(juce::roundToInt(46.0f * scale));
        amount->setBounds(r);
    }

private:
    int index;
    float scale{ 1.0f };
    bool showsLatched{ false };
    juce::Rectangle<int> latchArea;
    std::unique_ptr<ParamChoice> source, dest;
    std::unique_ptr<juce::Slider> amount;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> amountAttachment;
    std::unique_ptr<juce::ParameterAttachment> destWatch;
};

ModMatrixPanel::~ModMatrixPanel() = default;

ModMatrixPanel::ModMatrixPanel(juce::AudioProcessorValueTreeState& s, int part)
    : LayerPanel(s, "Patch Cords", part)
{
    viewport = std::make_unique<juce::Viewport>();
    rowHolder = std::make_unique<juce::Component>();
    viewport->setViewedComponent(rowHolder.get(), false);
    viewport->setScrollBarsShown(true, false);
    addAndMakeVisible(*viewport);
    setLayer(1);
}

void ModMatrixPanel::setLayer(int layer)
{
    layerIndex = layer;
    rows.clear();

    for (int cord = 1; cord <= p::kNumCords; ++cord) {
        auto row = std::make_unique<Row>(state, partIndex, layer, cord);
        row->setUiScale(scale);
        rowHolder->addAndMakeVisible(*row);
        rows.push_back(std::move(row));
    }
    resized();
}

void ModMatrixPanel::setUiScale(float s)
{
    uiScale = s;
    scale = s;
    for (auto& r : rows) r->setUiScale(s);
    resized();
    repaint();
}

void ModMatrixPanel::resized()
{
    const auto area = contentArea();
    if (area.isEmpty()) return;
    viewport->setBounds(area);

    const int rowH = juce::jmax(18, juce::roundToInt(24.0f * scale));
    const int width = area.getWidth() - (viewport->isVerticalScrollBarShown()
                                            ? viewport->getScrollBarThickness() : 0);
    rowHolder->setSize(width, rowH * static_cast<int>(rows.size()));

    for (std::size_t i = 0; i < rows.size(); ++i)
        rows[i]->setBounds(0, static_cast<int>(i) * rowH, width, rowH);
}

// ---------------------------------------------------------------------------------------------
// PerformanceStrip
// ---------------------------------------------------------------------------------------------
PerformanceStrip::PerformanceStrip(juce::AudioProcessorValueTreeState& s)
    : Panel("Performance"), state(s)
{
    // ---- page 0: the six macros -------------------------------------------------------------
    pages[0].name = "Macros";
    for (int m = 1; m <= p::kNumMacros; ++m) {
        // Named for what the knob actually does, not for its number.
        auto k = std::make_unique<ParamKnob>(state, scopeParamId(p::Scope::Macro, "knob", "value", m),
                                            juce::String(proteus::VoiceEngine::kMacroName[m - 1]),
                                            true);   // bipolar: 64 is the centre and is neutral
        addAndMakeVisible(*k);
        pages[0].knobs.push_back(std::move(k));

        auto label = std::make_unique<juce::Label>();
        label->setJustificationType(juce::Justification::centred);
        label->setColour(juce::Label::textColourId, t::textDim);
        label->setInterceptsMouseClicks(false, false);
        addAndMakeVisible(*label);
        pages[0].subLabels.push_back(std::move(label));

        const auto ccId = scopeParamId(p::Scope::Macro, "knob", "cc", m);
        auto* ccParam = state.getParameter(ccId);
        const std::size_t slot = static_cast<std::size_t>(m - 1);
        if (ccParam != nullptr) {
            auto watch = std::make_unique<juce::ParameterAttachment>(
                *ccParam,
                [this, slot](float v) {
                    const int cc = juce::roundToInt(v);
                    ccValues[slot].store(cc, std::memory_order_relaxed);
                    pages[0].subLabels[slot]->setText(
                        cc == 0 ? juce::String::fromUTF8("\xe2\x80\x94") : "CC " + juce::String(cc),
                        juce::dontSendNotification);
                },
                nullptr);
            watch->sendInitialUpdate();
            ccWatches.push_back(std::move(watch));
        }
    }

    // ---- pages 1 and 2: the envelopes -------------------------------------------------------
    //
    // THE WHOLE PRESET, which is what a performer expects of this row: each knob is an offset from
    // the centre that moves every layer alike. One layer at a time is the Synth page's job (ADR 0007).
    struct Stage { const char* control; const char* caption; };
    static constexpr Stage kEnvStages[] = {
        { "attack",  "Attack"  }, { "hold",    "Hold"    }, { "decay", "Decay" },
        { "sustain", "Sustain" }, { "release", "Release" },
    };

    const auto buildEnvPage = [this](int index, juce::String name, const char* section,
                                     bool withAmount) {
        pages[static_cast<std::size_t>(index)].name = std::move(name);
        for (const auto& st : kEnvStages) {
            auto k = std::make_unique<ParamKnob>(
                state, scopeParamId(p::Scope::Performance, section, st.control), st.caption, true);
            addChildComponent(*k);              // hidden until its page is selected
            pages[static_cast<std::size_t>(index)].knobs.push_back(std::move(k));
        }
        if (withAmount) {
            // The filter envelope is not heard directly -- it is heard through a PatchCord into
            // Filter Frequency, and Amount is how far that cord opens or closes the filter. It is
            // signed. On a preset with no such cord the other five do nothing until this one is
            // turned, which is why the filter page gets six knobs and the amp page five.
            auto k = std::make_unique<ParamKnob>(
                state, scopeParamId(p::Scope::Performance, section, "amount"), "Amount", true);
            addChildComponent(*k);
            pages[static_cast<std::size_t>(index)].knobs.push_back(std::move(k));
        }
    };
    buildEnvPage(1, "Amp Env", "ampenv", false);
    buildEnvPage(2, "Filter Env", "filtenv", true);

    // ---- page 3: the effects ----------------------------------------------------------------
    // Every preset brings its own reverb and chorus. REVERB and TIME scale what it brought; the delay
    // and the chorus here are the player's own, added on top, and start at nothing.
    pages[3].name = "Effects";
    struct Effect { const char* section; const char* control; const char* caption; };
    static constexpr Effect kEffects[] = {
        { "reverb", "mix", "Reverb" },  { "reverb", "time", "Rev Time" },    { "delay", "mix", "Delay" },
        { "delay", "time", "Dly Time" }, { "delay", "feedback", "Feedback" }, { "chorus", "mix", "Chorus" },
    };
    for (const auto& e : kEffects) {
        auto k = std::make_unique<ParamKnob>(state, scopeParamId(p::Scope::Fx, e.section, e.control), e.caption);
        addChildComponent(*k);
        pages[3].knobs.push_back(std::move(k));
    }

    // ---- the tabs ----------------------------------------------------------------------------
    for (int i = 0; i < static_cast<int>(pages.size()); ++i) {
        auto b = std::make_unique<juce::TextButton>(pages[static_cast<std::size_t>(i)].name);
        b->setClickingTogglesState(false);
        b->setConnectedEdges(juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
        b->onClick = [this, i] { setPage(i); };
        addAndMakeVisible(*b);
        tabs[static_cast<std::size_t>(i)] = std::move(b);
    }
    setPage(0);
}

void PerformanceStrip::setEnvelopePagesEnabled(bool enabled)
{
    if (enabled == envelopesEnabled) return;
    envelopesEnabled = enabled;
    for (const std::size_t i : { std::size_t{ 1 }, std::size_t{ 2 } })
        for (auto& k : pages[i].knobs) k->setEnabled(enabled);
    repaint();
}

void PerformanceStrip::setPage(int pageIndex)
{
    if (pageIndex < 0 || pageIndex >= static_cast<int>(pages.size())) return;
    activePage = pageIndex;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const bool on = static_cast<int>(i) == activePage;
        for (auto& k : pages[i].knobs) k->setVisible(on);
        for (auto& l : pages[i].subLabels) l->setVisible(on);
        if (tabs[i] != nullptr) {
            tabs[i]->setColour(juce::TextButton::buttonColourId, on ? t::accent : t::panel);
            tabs[i]->setColour(juce::TextButton::textColourOffId, on ? t::text : t::textDim);
        }
    }
    resized();
    repaint();
}

void PerformanceStrip::setUiScale(float s)
{
    uiScale = s;
    for (auto& page : pages) {
        for (auto& k : page.knobs) k->setUiScale(s);
        for (auto& l : page.subLabels) l->setFont(t::valueFont(t::fontSize(9.5f, s, 8.5f)));
    }
    resized();
    repaint();
}

int PerformanceStrip::tabStripWidth() const
{
    return juce::jmax(34, juce::roundToInt(56.0f * uiScale)) * static_cast<int>(tabs.size());
}

void PerformanceStrip::layOutPage(Page& page, juce::Rectangle<int> area)
{
    if (area.isEmpty() || page.knobs.empty()) return;

    const int ccH = page.subLabels.empty()
                        ? 0
                        : juce::roundToInt(t::fontSize(9.5f, uiScale, 8.5f) + 3.0f);
    const int gap = juce::jmax(2, juce::roundToInt(6.0f * uiScale));
    const int n = static_cast<int>(page.knobs.size());
    const int w = (area.getWidth() - gap * (n - 1)) / n;

    int x = area.getX();
    for (int i = 0; i < n; ++i) {
        const int width = (i == n - 1) ? area.getRight() - x : w;
        auto cell = juce::Rectangle<int>(x, area.getY(), width, area.getHeight());
        if (ccH > 0 && static_cast<std::size_t>(i) < page.subLabels.size())
            page.subLabels[static_cast<std::size_t>(i)]->setBounds(cell.removeFromBottom(ccH));
        page.knobs[static_cast<std::size_t>(i)]->setBounds(cell);
        x += width + gap;
    }
}

void PerformanceStrip::resized()
{
    // The tabs ride in the heading row, right-aligned, so the knobs keep the whole content area.
    auto heading = getLocalBounds().removeFromTop(headingHeight());
    const int tabW = tabStripWidth() / static_cast<int>(tabs.size());
    const int tabH = juce::jmax(12, heading.getHeight() - 2);
    int x = heading.getRight() - juce::roundToInt(4.0f * uiScale) - tabStripWidth();
    for (auto& b : tabs) {
        if (b != nullptr) {
            b->setBounds(x, heading.getY() + (heading.getHeight() - tabH) / 2, tabW, tabH);
        }
        x += tabW;
    }

    layOutPage(pages[static_cast<std::size_t>(activePage)], contentArea());
}

void PerformanceStrip::paint(juce::Graphics& g)
{
    Panel::paint(g);

    // The envelope pages say whose envelopes they are. The CC numbers are what make this strip usable from a controller keyboard, so the heading
    // says what they are for rather than leaving six bare numbers under six knobs.
    // Only in the room the tabs leave. It is right-aligned into the same corner the tabs now
    // occupy, so it has to stop where they start or it reads as a clipped word.
    const juce::String hint =
        activePage == 0 ? "incoming CC" + kDot + "route in Patch Cords as RT Knob N"
        : activePage == 3 ? juce::String("added to each preset's own effects")
        : envelopesEnabled ? "every layer of part 1's preset" + kDot + "centre is as stored"
                           : juce::String("these edit PART 1 only");
    g.setColour(t::textDim.withAlpha(0.7f));
    g.setFont(t::uiFont(t::fontSize(9.5f, uiScale, 8.5f)));
    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                      juce::roundToInt(5.0f * uiScale));
    auto row = r.removeFromTop(headingHeight());
    row.removeFromRight(tabStripWidth() + juce::roundToInt(6.0f * uiScale));
    if (row.getWidth() > juce::roundToInt(120.0f * uiScale))
        g.drawText(hint, row, juce::Justification::centredRight, false);
}

}  // namespace proteus::ui
