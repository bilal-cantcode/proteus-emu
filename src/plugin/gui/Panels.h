// The synth page's sections. Each one owns its controls and lays them out with FlexBox, and each
// is re-pointed at a different layer when the player picks a layer tab rather than being rebuilt:
// rebuilding would drop the APVTS attachments and lose the player's drag mid-gesture.
#pragma once

#include <array>
#include <memory>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "../UiTelemetry.h"
#include "Widgets.h"

namespace proteus::ui {

/// Everything on the synth page that edits one layer shares this: it is handed the APVTS and the
/// part, and told which layer to show.
class LayerPanel : public Panel {
public:
    LayerPanel(juce::AudioProcessorValueTreeState& s, juce::String title, int part)
        : Panel(std::move(title)), state(s), partIndex(part) {}

    /// Rebinds every control to `layer` (1-based). Attachments are recreated here and nowhere
    /// else, so a layer switch is one well-defined operation.
    virtual void setLayer(int layer) = 0;

protected:
    juce::AudioProcessorValueTreeState& state;
    int partIndex{ 1 };
    int layerIndex{ 1 };
};

// ---------------------------------------------------------------------------------------------

/// Sample selection and tuning, plus the layer's own level, pan and on/off.
class OscPanel : public LayerPanel {
public:
    OscPanel(juce::AudioProcessorValueTreeState&, int part);
    void setLayer(int layer) override;
    void resized() override;
    void setUiScale(float);

private:
    std::vector<std::unique_ptr<ParamKnob>> knobs;
    std::unique_ptr<ParamToggle> enable;
};

// ---------------------------------------------------------------------------------------------

/// The filter page, which on the hardware is exactly three things: type, Freq and Q.
///
/// Freq IS the morph axis — the hardware has no separate morph control — so it gets the big knob
/// and the label says so. Q carries the note-on ring, because a player turning Q under a held note
/// and hearing nothing needs to know that is correct rather than broken.
class FilterPanel : public LayerPanel {
public:
    FilterPanel(juce::AudioProcessorValueTreeState&, int part);
    ~FilterPanel() override;

    void setLayer(int layer) override;
    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);

private:
    /// A small schematic of what the selected class does, with the corner following Freq and the
    /// peak following Q. It is NOT a measured response and is captioned as such: the filter model
    /// is being built separately and drawing a curve we have not measured would be a claim we
    /// cannot support. It is here because the player asked for the shape to be visible, and it is
    /// deliberately small because it was wasting space.
    void drawResponse(juce::Graphics&, juce::Rectangle<float>) const;

    std::unique_ptr<ParamChoice> type;
    std::unique_ptr<ParamKnob> freq;
    std::unique_ptr<ParamKnob> q;

    juce::Rectangle<int> responseArea;
    std::unique_ptr<juce::ParameterAttachment> typeWatch, freqWatch, qWatch;
    std::atomic<float> typeValue{ 1.0f }, freqValue{ 255.0f }, qValue{ 0.0f };
};

// ---------------------------------------------------------------------------------------------

/// One AHDSR envelope: a drawn curve plus its knobs. `hasAmount` adds the depth control that the
/// filter and aux envelopes have and the volume envelope does not.
class EnvelopePanel : public LayerPanel {
public:
    EnvelopePanel(juce::AudioProcessorValueTreeState&, int part, juce::String title,
                  const char* section, bool hasAmount);
    ~EnvelopePanel() override;

    void setLayer(int layer) override;
    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);

    /// Fed from the editor's timer. A negative value means the engine is not reporting, and the
    /// panel then draws no live dot at all rather than a misleading one parked at zero.
    void setLiveLevel(float level);

private:
    void drawCurve(juce::Graphics&, juce::Rectangle<float>) const;

    const char* sectionName;
    bool withAmount;
    float liveLevel{ -1.0f };

    std::vector<std::unique_ptr<ParamKnob>> knobs;
    std::vector<std::unique_ptr<juce::ParameterAttachment>> watches;
    /// A H D S R, then Amount when present. Mirrored here so `paint` never touches the APVTS.
    std::array<std::atomic<float>, 6> values{};
    juce::Rectangle<int> curveArea;
};

// ---------------------------------------------------------------------------------------------

/// One LFO: rate, shape, delay, variation, and a drawn waveform.
class LfoPanel : public LayerPanel {
public:
    LfoPanel(juce::AudioProcessorValueTreeState&, int part, int lfoNumber);
    ~LfoPanel() override;

    void setLayer(int layer) override;
    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);
    void setLiveValue(float v);

private:
    void drawShape(juce::Graphics&, juce::Rectangle<float>) const;

    int number;
    float liveValue{ -2.0f };
    std::unique_ptr<ParamChoice> shape;
    std::vector<std::unique_ptr<ParamKnob>> knobs;
    std::unique_ptr<juce::ParameterAttachment> shapeWatch;
    std::atomic<float> shapeValue{ 0.0f };
    juce::Rectangle<int> shapeArea;
};

// ---------------------------------------------------------------------------------------------

/// The 24-slot patch-cord matrix, as a compact scrolling list.
///
/// 24 rows will not fit beside everything else at 800x480, so the rows are small and the list
/// scrolls. A matrix grid of 19 sources against 19 destinations would fit even less and is harder
/// to read: what a player wants to know is "what is routed", which is a list of 24 answers.
class ModMatrixPanel : public LayerPanel {
public:
    ModMatrixPanel(juce::AudioProcessorValueTreeState&, int part);
    /// Out of line: `Row` is defined in the .cpp, so the destructor of `unique_ptr<Row>` can only
    /// be instantiated there.
    ~ModMatrixPanel() override;

    void setLayer(int layer) override;
    void resized() override;
    void setUiScale(float);

private:
    class Row;
    std::unique_ptr<juce::Viewport> viewport;
    std::unique_ptr<juce::Component> rowHolder;
    std::vector<std::unique_ptr<Row>> rows;
    float scale{ 1.0f };
};

// ---------------------------------------------------------------------------------------------

/// The performance strip: six macro knobs with their CC numbers under them.
/// The row a player turns mid-song: three pages of it, selected by tabs in the heading.
///
/// WHY THREE PAGES AND NOT ONE ROW OF SIX. The six macros are the hardware's own real-time
/// controls and they belong together, but the two things a player reaches for most while a sound
/// is held -- how the note swells and fades, and how the filter moves under it -- are envelopes,
/// not macros. They have existed as Layer parameters since the contract was frozen
/// (`volenv`/`filtenv` in ParameterIds.h) and nothing in the UI reached them, so the only way to
/// shape an envelope was the deep-edit page. The tabs sit in the HEADING row rather than above
/// the knobs on purpose: the strip is 104 px and `ParamKnob::resized` drops a knob's caption
/// below 56 px of cell, so spending height on a tab bar would silently un-name all six macros --
/// which is the exact bug that made them look missing in the first place.
class PerformanceStrip : public Panel {
public:
    explicit PerformanceStrip(juce::AudioProcessorValueTreeState&);

    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);

    /// 0 macros, 1 amp envelope, 2 filter envelope, 3 effects. Out of range is ignored.
    void setPage(int page);
    [[nodiscard]] int page() const noexcept { return activePage; }
    /// The envelope pages edit part 1, like the Synth page, so they go insensitive with it when the
    /// player selects another part. The macros follow the selection and stay live.
    void setEnvelopePagesEnabled(bool enabled);

private:
    /// One page's controls. `subLabels` carries the macros' CC readout and is empty elsewhere,
    /// because an envelope stage has no controller assignment to show.
    struct Page {
        juce::String name;
        std::vector<std::unique_ptr<ParamKnob>> knobs;
        std::vector<std::unique_ptr<juce::Label>> subLabels;
    };

    void layOutPage(Page&, juce::Rectangle<int> area);
    /// Width of the tabs together, so `resized` and `paint` cannot disagree about where
    /// they start -- the hint text in the heading is right-aligned into the same corner.
    [[nodiscard]] int tabStripWidth() const;

    juce::AudioProcessorValueTreeState& state;
    std::array<Page, 4> pages;
    std::array<std::unique_ptr<juce::TextButton>, 4> tabs;
    int activePage{ 0 };
    bool envelopesEnabled{ true };
    std::vector<std::unique_ptr<juce::ParameterAttachment>> ccWatches;
    std::array<std::atomic<int>, params::kNumMacros> ccValues{};
};

}  // namespace proteus::ui
