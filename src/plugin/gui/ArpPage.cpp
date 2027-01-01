#include "ArpPage.h"

#include "../PluginProcessor.h"

namespace proteus::ui {

namespace t = theme;
namespace p = params;

namespace {

/// See the note in Panels.cpp: explicit UTF-8 bytes, not a literal whose encoding depends on the
/// compiler's execution charset.
const juce::String kDot = juce::String::fromUTF8(" \xc2\xb7 ");

/// The length buckets the measured corpus actually supports. Pattern length is the index of the
/// first End step, and across the 603 distinct non-empty patterns it clusters at 16 and 32 with a
/// long tail of odd lengths, so a bucket for "odd" is more useful than 32 separate choices.
enum class LengthBucket { Any, UpTo8, Nine16, Seventeen32, Odd };

bool matchesLength(LengthBucket bucket, int length)
{
    switch (bucket) {
        case LengthBucket::Any:         return true;
        case LengthBucket::UpTo8:       return length >= 1 && length <= 8;
        case LengthBucket::Nine16:      return length >= 9 && length <= 16;
        case LengthBucket::Seventeen32: return length >= 17;
        case LengthBucket::Odd:         return (length % 4) != 0;
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// PatternBrowser
// ---------------------------------------------------------------------------------------------
PatternBrowser::PatternBrowser(ProteusEmuProcessor& proc) : processor(proc)
{
    const auto label = [this](juce::Label& l, const juce::String& text) {
        l.setText(text, juce::dontSendNotification);
        l.setColour(juce::Label::textColourId, t::textDim);
        addAndMakeVisible(l);
    };

    label(lengthLabel, "Length");
    label(feelLabel, "Feel");
    label(motionLabel, "Motion");
    label(velocityLabel, "Velocity");
    label(romLabel, "Source ROM");

    lengthFacet.addItem("Any", 1);
    lengthFacet.addItem("1-8", 2);
    lengthFacet.addItem("9-16", 3);
    lengthFacet.addItem("17-32", 4);
    lengthFacet.addItem("Odd (not a multiple of 4)", 5);
    lengthFacet.setSelectedId(1, juce::dontSendNotification);

    feelFacet.addItem("Any", 1);
    feelFacet.addItem(feelName(Feel::Straight), 2);
    feelFacet.addItem(feelName(Feel::Syncopated), 3);
    feelFacet.addItem(feelName(Feel::RestHeavy), 4);
    feelFacet.setSelectedId(1, juce::dontSendNotification);

    motionFacet.addItem("Any", 1);
    motionFacet.addItem(motionName(Motion::Static), 2);
    motionFacet.addItem(motionName(Motion::WithinOctave), 3);
    motionFacet.addItem(motionName(Motion::MultiOctave), 4);
    motionFacet.addItem(motionName(Motion::Chromatic), 5);
    motionFacet.setSelectedId(1, juce::dontSendNotification);

    velocityFacet.addItem("Any", 1);
    velocityFacet.addItem(velocityStyleName(VelocityStyle::Played), 2);
    velocityFacet.addItem(velocityStyleName(VelocityStyle::Fixed), 3);
    velocityFacet.addItem(velocityStyleName(VelocityStyle::Dynamic), 4);
    velocityFacet.setSelectedId(1, juce::dontSendNotification);

    romFacet.addItem("Any", 1);
    romFacet.setSelectedId(1, juce::dontSendNotification);

    for (auto* box : { &lengthFacet, &feelFacet, &motionFacet, &velocityFacet, &romFacet }) {
        box->onChange = [this] { applyFilters(); };
        addAndMakeVisible(*box);
    }

    search.setTextToShowWhenEmpty("Search names", t::textDim);
    search.setColour(juce::TextEditor::backgroundColourId, t::raised);
    search.setColour(juce::TextEditor::outlineColourId, t::edge);
    search.setColour(juce::TextEditor::focusedOutlineColourId, t::accent.withAlpha(0.7f));
    search.setColour(juce::TextEditor::textColourId, t::text);
    search.onTextChange = [this] { applyFilters(); };
    addAndMakeVisible(search);

    list.setModel(this);
    list.setRowHeight(22);
    list.setColour(juce::ListBox::backgroundColourId, t::ground);
    addAndMakeVisible(list);

    summary.setColour(juce::Label::textColourId, t::textDim);
    summary.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(summary);

    // Selecting a pattern here replaces the preset's own. This puts it back without making the
    // player reselect the patch, which is the only other way back.
    stockButton.setTooltip("Load this preset's own arp pattern and settings again, discarding "
                           "the pattern picked here.");
    stockButton.onClick = [this] {
        processor.reapplyStockArp();
        applyFilters();   // redraws the summary, which names the pattern now in play
    };
    stockButton.setEnabled(false);
    addAndMakeVisible(stockButton);

    refreshIndex();
}

PatternBrowser::~PatternBrowser() { list.setModel(nullptr); }

void PatternBrowser::setUiScale(float s)
{
    uiScale = s;
    const auto font = t::uiFont(t::fontSize(10.0f, s, 9.0f), true);
    for (auto* l : { &lengthLabel, &feelLabel, &motionLabel, &velocityLabel, &romLabel })
        l->setFont(font);
    summary.setFont(t::uiFont(t::fontSize(10.0f, s, 9.0f)));
    search.setFont(t::valueFont(t::fontSize(11.5f, s, 10.0f)));
    list.setRowHeight(juce::jmax(17, juce::roundToInt(22.0f * s)));
    resized();
    repaint();
}

void PatternBrowser::refreshIndex()
{
    index = processor.getArpLibrary().getIndex();
    rebuildFacets();
    applyFilters();
}

void PatternBrowser::rebuildFacets()
{
    const auto previous = romFacet.getText();
    romFacet.clear(juce::dontSendNotification);
    romFacet.addItem("Any", 1);

    if (index != nullptr) {
        int id = 2;
        for (const auto& rom : index->roms) romFacet.addItem(rom, id++);
    }

    const auto restored = romFacet.getItemId(
        juce::jmax(0, romFacet.getNumItems() > 0 ? 0 : 0));
    juce::ignoreUnused(restored);

    // Keep the player's ROM choice across a rescan where it still exists; a rescan that silently
    // resets the filter looks like the browser lost their place.
    bool found = false;
    for (int i = 0; i < romFacet.getNumItems(); ++i) {
        if (romFacet.getItemText(i) == previous) {
            romFacet.setSelectedItemIndex(i, juce::dontSendNotification);
            found = true;
            break;
        }
    }
    if (!found) romFacet.setSelectedId(1, juce::dontSendNotification);
}

void PatternBrowser::applyFilters()
{
    filtered.clear();
    if (index == nullptr) { list.updateContent(); repaint(); return; }

    const auto bucket = static_cast<LengthBucket>(lengthFacet.getSelectedId() - 1);
    const int feelId = feelFacet.getSelectedId();
    const int motionId = motionFacet.getSelectedId();
    const int velId = velocityFacet.getSelectedId();
    const auto rom = romFacet.getSelectedId() == 1 ? juce::String() : romFacet.getText();
    const auto query = search.getText().trim();

    for (std::size_t i = 0; i < index->entries.size(); ++i) {
        const auto& e = index->entries[i];

        if (!matchesLength(bucket, e.length)) continue;
        if (feelId > 1 && static_cast<int>(e.feel) != feelId - 2) continue;
        if (motionId > 1 && static_cast<int>(e.motion) != motionId - 2) continue;
        if (velId > 1 && static_cast<int>(e.velocity) != velId - 2) continue;
        if (rom.isNotEmpty() && !e.sourceRoms.contains(rom)) continue;
        if (query.isNotEmpty() && !e.displayName().containsIgnoreCase(query)) continue;

        filtered.push_back(static_cast<int>(i));
    }

    if (index->entries.empty()) {
        summary.setText(index->filesScanned == 0
                            ? "No bank loaded. Use LOAD BANK to pick your banks folder."
                            : "No patterns parsed from " + juce::String(index->filesScanned)
                                  + " files.",
                        juce::dontSendNotification);
    } else {
        const auto stock = processor.getStockArp();
        juce::String text = juce::String(filtered.size()) + " of "
                          + juce::String(index->entries.size()) + " patterns";
        if (index->duplicatesCollapsed > 0)
            text += kDot + juce::String(index->duplicatesCollapsed) + " duplicates collapsed";
        // The selected preset's OWN pattern, named, so that picking another one is a visible
        // choice rather than something the player discovers by ear.
        if (stock.patternLoaded)
            text += kDot + "stock for " + stock.presetName + ": " + stock.patternName;
        else if (stock.found && stock.settings.enabled)
            text += kDot + stock.presetName + " wants pattern "
                  + juce::String(static_cast<int>(stock.settings.pattern))
                  + ", not in this folder";
        summary.setText(text, juce::dontSendNotification);
    }

    // Only offer it when there is something to go back to.
    {
        const auto stock = processor.getStockArp();
        stockButton.setEnabled(stock.patternLoaded);
    }

    list.updateContent();
    list.repaint();
    repaint();
}

int PatternBrowser::getNumRows() { return static_cast<int>(filtered.size()); }

void PatternBrowser::paintListBoxItem(int row, juce::Graphics& g, int width, int height,
                                      bool selected)
{
    if (index == nullptr || row < 0 || row >= static_cast<int>(filtered.size())) return;
    const auto& e = index->entries[static_cast<std::size_t>(filtered[static_cast<std::size_t>(row)])];

    if (selected) {
        g.setColour(t::accent.withAlpha(0.2f));
        g.fillRect(0, 0, width, height);
        g.setColour(t::accent);
        g.fillRect(0, 0, juce::roundToInt(2.0f * uiScale), height);
    }

    auto r = juce::Rectangle<int>(width, height).reduced(juce::roundToInt(7.0f * uiScale), 0);

    // The facets go on the row, right-aligned, because the point of the browser is choosing
    // without auditioning: a player wants to see "16, syncopated, within an octave, played" and
    // decide, not click through forty patterns.
    g.setColour(t::textDim);
    g.setFont(t::uiFont(t::fontSize(9.5f, uiScale, 8.5f)));
    const juce::String facets = juce::String(e.length) + kDot + feelNameShort(e.feel) + kDot
                              + motionNameShort(e.motion) + kDot
                              + juce::String(velocityStyleName(e.velocity)).toLowerCase();
    const int facetW = juce::jmin(r.getWidth() * 3 / 5, juce::roundToInt(230.0f * uiScale));
    g.drawText(facets, r.removeFromRight(facetW), juce::Justification::centredRight, false);

    g.setColour(selected ? t::text : t::text.withAlpha(0.88f));
    const auto nameFont = t::valueFont(t::fontSize(11.5f, uiScale, 10.0f), selected);
    g.setFont(nameFont);
    const auto name = e.displayName();
    const int nameW = juce::jmin(r.getWidth(),
                                 juce::GlyphArrangement::getStringWidthInt(nameFont, name));
    g.drawText(name, r.removeFromLeft(nameW), juce::Justification::centredLeft, false);

    // WHICH PRESET THIS PATTERN BELONGS TO. 198 of the 604 distinct patterns in the archive are
    // some preset's own stock phrase, and that is the single most useful thing the browser can
    // say about a row: "this is what arp:Sine Drum plays" tells a player more than any derived
    // facet. It is read out of the preset dumps' own arpeggiator block (PresetArp.h), not guessed
    // from the names -- a pattern and the preset that uses it are very often named differently.
    if (!e.stockFor.isEmpty() && r.getWidth() > juce::roundToInt(60.0f * uiScale)) {
        // "ROM / preset name"; the ROM is dropped here because the row has no room for it and
        // the preset name is what the player recognises.
        auto label = e.stockFor[0].fromLastOccurrenceOf("/ ", false, false);
        if (e.stockFor.size() > 1)
            label += " +" + juce::String(e.stockFor.size() - 1);
        g.setColour(t::accent.withAlpha(selected ? 0.95f : 0.7f));
        g.setFont(t::uiFont(t::fontSize(9.5f, uiScale, 8.5f)));
        g.drawText(kDot + label, r, juce::Justification::centredLeft, false);
    }
}

void PatternBrowser::selectedRowsChanged(int) { loadSelected(); }

void PatternBrowser::listBoxItemDoubleClicked(int, const juce::MouseEvent&) { loadSelected(); }

void PatternBrowser::loadSelected()
{
    const int row = list.getSelectedRow();
    if (index == nullptr || row < 0 || row >= static_cast<int>(filtered.size())) return;

    processor.setEditPattern(
        index->entries[static_cast<std::size_t>(filtered[static_cast<std::size_t>(row)])].pattern);
    if (onPatternChosen) onPatternChosen();
}

void PatternBrowser::paint(juce::Graphics& g)
{
    t::drawPanel(g, getLocalBounds().toFloat().reduced(0.5f));
    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                      juce::roundToInt(6.0f * uiScale));
    auto heading = r.removeFromTop(juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 6.0f));
    t::drawHeading(g, heading, "Pattern Browser", uiScale);

    if (processor.getArpLibrary().isScanning()) {
        g.setColour(t::secondary);
        g.setFont(t::uiFont(t::fontSize(9.5f, uiScale, 8.5f)));
        g.drawText("scanning " + juce::String(juce::roundToInt(
                       processor.getArpLibrary().getProgress() * 100.0f)) + "%",
                   heading, juce::Justification::centredRight, false);
    }
}

void PatternBrowser::resized()
{
    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                      juce::roundToInt(6.0f * uiScale));
    r.removeFromTop(juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 6.0f));

    const int gap = juce::jmax(2, juce::roundToInt(4.0f * uiScale));
    const int labelH = juce::roundToInt(t::fontSize(10.0f, uiScale, 9.0f) + 3.0f);
    const int boxH = juce::jmax(18, juce::roundToInt(22.0f * uiScale));

    search.setBounds(r.removeFromTop(boxH));
    r.removeFromTop(gap);

    // The facets go in a column at the left when there is room, and above the list when there is
    // not. At 800 px a side-by-side facet column leaves the list too narrow to read a name in.
    const bool sideBySide = r.getWidth() > juce::roundToInt(430.0f * uiScale);
    auto facetArea = sideBySide ? r.removeFromLeft(juce::roundToInt(168.0f * uiScale))
                                : r.removeFromTop((labelH + boxH) * 2 + gap * 3);
    if (sideBySide) r.removeFromLeft(gap); else r.removeFromTop(gap);

    const auto placeFacet = [&](juce::Label& l, juce::ComboBox& b, juce::Rectangle<int> cell) {
        l.setBounds(cell.removeFromTop(labelH));
        b.setBounds(cell.removeFromTop(boxH));
    };

    if (sideBySide) {
        const int cellH = labelH + boxH + gap;
        placeFacet(lengthLabel, lengthFacet, facetArea.removeFromTop(cellH));
        placeFacet(feelLabel, feelFacet, facetArea.removeFromTop(cellH));
        placeFacet(motionLabel, motionFacet, facetArea.removeFromTop(cellH));
        placeFacet(velocityLabel, velocityFacet, facetArea.removeFromTop(cellH));
        placeFacet(romLabel, romFacet, facetArea.removeFromTop(cellH));
    } else {
        const int cellW = (facetArea.getWidth() - gap * 2) / 3;
        auto top = facetArea.removeFromTop(labelH + boxH);
        facetArea.removeFromTop(gap);
        placeFacet(lengthLabel, lengthFacet, top.removeFromLeft(cellW));
        top.removeFromLeft(gap);
        placeFacet(feelLabel, feelFacet, top.removeFromLeft(cellW));
        top.removeFromLeft(gap);
        placeFacet(motionLabel, motionFacet, top);

        auto bottom = facetArea.removeFromTop(labelH + boxH);
        placeFacet(velocityLabel, velocityFacet, bottom.removeFromLeft(cellW));
        bottom.removeFromLeft(gap);
        placeFacet(romLabel, romFacet, bottom.removeFromLeft(cellW * 2 + gap));
    }

    {
        auto footer = r.removeFromBottom(labelH);
        stockButton.setBounds(footer.removeFromRight(juce::jmax(72, footer.getWidth() / 4)));
        footer.removeFromRight(gap);
        summary.setBounds(footer);
    }
    r.removeFromBottom(gap);
    list.setBounds(r);
}

// ---------------------------------------------------------------------------------------------
// ArpPage
// ---------------------------------------------------------------------------------------------
ArpPage::ArpPage(ProteusEmuProcessor& proc) : processor(proc), browser(proc)
{
    auto& state = proc.getState();
    const auto id = [](const char* section, const char* control) {
        return scopeParamId(p::Scope::Seq, section, control);
    };

    mode       = std::make_unique<ParamChoice>(state, id("arp", "mode"), "Mode");
    resolution = std::make_unique<ParamChoice>(state, id("arp", "resolution"), "Resolution");
    syncSource = std::make_unique<ParamChoice>(state, id("sync", "source"), "Sync");
    route      = std::make_unique<ParamChoice>(state, id("sync", "route"), "Route");

    pattern     = std::make_unique<ParamKnob>(state, id("arp", "pattern"), "Pattern", false);
    octaveRange = std::make_unique<ParamKnob>(state, id("arp", "octave_range"), "Octaves", false);
    gate        = std::make_unique<ParamKnob>(state, id("feel", "gate"), "Note Len", false);
    swing       = std::make_unique<ParamKnob>(state, id("feel", "swing"), "Swing", false);
    tempo       = std::make_unique<ParamKnob>(state, id("sync", "tempo"), "Tempo", false);
    hold        = std::make_unique<ParamToggle>(state, id("feel", "hold"), "HOLD");

    for (auto* c : std::initializer_list<juce::Component*>{
             mode.get(), resolution.get(), syncSource.get(), route.get(), pattern.get(),
             octaveRange.get(), gate.get(), swing.get(), tempo.get(), hold.get() })
        settingsPanel.addAndMakeVisible(c);

    contentView.setViewedComponent(&contentHolder, false);
    contentView.setScrollBarsShown(true, false);
    contentView.setScrollBarThickness(10);
    addAndMakeVisible(contentView);

    contentHolder.addAndMakeVisible(settingsPanel);

    fieldSwitch.setHeading("Step field");
    fieldSwitch.onChange = [this](int index) {
        stepGrid.setField(static_cast<StepField>(index));
        repaint(fieldHintArea);
    };

    pageSwitch.onChange = [this](int index) { stepGrid.setPage(index); };

    stepGrid.setStepsPerPage(16);
    stepGrid.getPattern = [this]() -> const ArpPattern& { return processor.getEditPattern(); };
    stepGrid.setStep = [this](int index, const ArpStep& s) { processor.setStep(index, s); };
    stepGrid.onSelectionChanged = [this](int index) {
        valuePanel.setStepIndex(index);
        pageSwitch.setSelected(index / 16, juce::dontSendNotification);
        if (onStepSelectionChanged) onStepSelectionChanged(index);
    };

    valuePanel.getPattern = [this]() -> const ArpPattern& { return processor.getEditPattern(); };
    valuePanel.setStep = [this](int index, const ArpStep& s) { processor.setStep(index, s); };

    browser.onPatternChosen = [this] { refreshPattern(); };

    for (auto* c : std::initializer_list<juce::Component*>{
             &fieldSwitch, &pageSwitch, &stepGrid, &valuePanel, &browser })
        contentHolder.addAndMakeVisible(c);

    valuePanel.setStepIndex(0);
}

void ArpPage::setUiScale(float s)
{
    uiScale = s;
    settingsPanel.setUiScale(s);
    for (auto* c : { mode.get(), resolution.get(), syncSource.get(), route.get() })
        c->setUiScale(s);
    for (auto* c : { pattern.get(), octaveRange.get(), gate.get(), swing.get(), tempo.get() })
        c->setUiScale(s);
    hold->setUiScale(s);
    fieldSwitch.setUiScale(s);
    pageSwitch.setUiScale(s);
    stepGrid.setUiScale(s);
    valuePanel.setUiScale(s);
    browser.setUiScale(s);
    resized();
}

void ArpPage::refreshPattern()
{
    valuePanel.refresh();
    stepGrid.repaint();
}

void ArpPage::refreshIndex() { browser.refreshIndex(); repaint(); }
void ArpPage::setPlayheadStep(int step) { stepGrid.setPlayheadStep(step); }

void ArpPage::setSelectedStep(int step)
{
    stepGrid.setSelectedStep(step, juce::dontSendNotification);
    valuePanel.setStepIndex(step);
    pageSwitch.setSelected(step / 16, juce::dontSendNotification);
}

void ArpPage::paint(juce::Graphics& g)
{
    if (fieldHintArea.isEmpty()) return;

    // One line that says what the selected field means. KEY being an offset and DUR being length
    // rather than gate are the two things a player will otherwise get wrong, and a sentence on
    // screen costs less than a support conversation during a soundcheck.
    juce::String hint;
    switch (stepGrid.getField()) {
        case StepField::Key:
            hint = "KEY is an offset in semitones from each held key, not a note. Drawn bipolar "
                   "around the centre line. Right-click a step for Tie, Rest, Skip or End.";
            break;
        case StepField::Velocity:
            hint = "VEL is ply (use the played velocity, drawn as a dashed outline) or a fixed "
                   "1-127.";
            break;
        case StepField::Duration:
            hint = "DUR is the step's LENGTH, from the hardware's 19-entry note-value table. Gate "
                   "is a master setting above, not a per-step value.";
            break;
        case StepField::Repeats:
            hint = "RPT is how many times the step plays, 1 to 32, before the pattern moves on.";
            break;
    }

    g.setColour(t::textDim);
    g.setFont(t::uiFont(t::fontSize(10.0f, uiScale, 9.0f)));
    g.drawFittedText(hint, fieldHintArea, juce::Justification::centredLeft, 2, 0.9f);
}

void ArpPage::resized()
{
    contentView.setBounds(getLocalBounds());

    const bool compact = getWidth() < t::kCompactWidth;
    // What the page needs for every piece to be usable: the master settings row with its knob
    // labels, the field switch, a 32-step grid tall enough to drag in, and the value panel. When
    // the browser sits below rather than beside, it needs its own share on top of that.
    // Absolute, then scaled UP only; see the same note in SynthPage::resized.
    const int base = compact ? 720 : 500;
    const int minHeight = juce::jmax(base, juce::roundToInt(static_cast<float>(base) * uiScale));

    const int holderHeight = juce::jmax(getHeight(), minHeight);
    const bool scrolls = holderHeight > getHeight();
    const int holderWidth = getWidth() - (scrolls ? contentView.getScrollBarThickness() : 0);

    contentHolder.setSize(holderWidth, holderHeight);
    layoutContent(contentHolder.getLocalBounds());
}

void ArpPage::layoutContent(juce::Rectangle<int> r)
{
    const int gap = juce::jmax(3, juce::roundToInt(7.0f * uiScale));
    const bool compact = getWidth() < t::kCompactWidth;

    // --- master settings row -------------------------------------------------------------
    // 150 compact is two knob rows that still show their captions. A settings row where Pattern,
    // Octaves, Note Length and Swing all render as a bare number is not a settings row.
    settingsPanel.setBounds(r.removeFromTop(
        juce::jmax(compact ? 150 : 104, juce::roundToInt((compact ? 150.0f : 108.0f) * uiScale))));
    r.removeFromTop(gap);
    {
        auto area = settingsPanel.contentArea();
        const int cellGap = juce::jmax(2, juce::roundToInt(5.0f * uiScale));

        std::vector<juce::Component*> firstRow{ mode.get(), pattern.get(), octaveRange.get(),
                                                resolution.get(), gate.get(), swing.get() };
        std::vector<juce::Component*> secondRow{ syncSource.get(), tempo.get(), route.get(),
                                                 hold.get() };

        if (compact) {
            const int rowH = (area.getHeight() - cellGap) / 2;
            auto top = area.removeFromTop(rowH);
            area.removeFromTop(cellGap);
            const auto place = [&](const std::vector<juce::Component*>& items,
                                   juce::Rectangle<int> row) {
                const int n = static_cast<int>(items.size());
                const int w = (row.getWidth() - cellGap * (n - 1)) / n;
                int x = row.getX();
                for (int i = 0; i < n; ++i) {
                    const int width = (i == n - 1) ? row.getRight() - x : w;
                    items[static_cast<std::size_t>(i)]->setBounds(x, row.getY(), width,
                                                                   row.getHeight());
                    x += width + cellGap;
                }
            };
            place(firstRow, top);
            place(secondRow, area);
        } else {
            std::vector<juce::Component*> all = firstRow;
            all.insert(all.end(), secondRow.begin(), secondRow.end());
            const int n = static_cast<int>(all.size());
            const int w = (area.getWidth() - cellGap * (n - 1)) / n;
            int x = area.getX();
            for (int i = 0; i < n; ++i) {
                const int width = (i == n - 1) ? area.getRight() - x : w;
                // Hold is a button, not a knob, so it keeps the button height and sits centred.
                auto cell = juce::Rectangle<int>(x, area.getY(), width, area.getHeight());
                if (all[static_cast<std::size_t>(i)] == hold.get())
                    cell = cell.withSizeKeepingCentre(width - 6,
                                                      juce::roundToInt(24.0f * uiScale));
                all[static_cast<std::size_t>(i)]->setBounds(cell);
                x += width + cellGap;
            }
        }
    }

    // --- browser -----------------------------------------------------------------------------
    // Fixed share at the bottom on a wide window, a right-hand column when there is width for it.
    if (compact) {
        browser.setBounds(r.removeFromBottom(juce::jmax(150, juce::roundToInt(r.getHeight() * 0.42f))));
        r.removeFromBottom(gap);
    } else {
        browser.setBounds(r.removeFromRight(juce::jmax(360, juce::roundToInt(r.getWidth() * 0.38f))));
        r.removeFromRight(gap);
    }

    // --- step editor ---------------------------------------------------------------------------
    // Floor of 46: the field switch is a 2x2 grid, so half of this is one button's height.
    auto controlRow = r.removeFromTop(juce::jmax(46, juce::roundToInt(46.0f * uiScale)));
    r.removeFromTop(gap);
    fieldSwitch.setBounds(controlRow.removeFromLeft(juce::roundToInt(118.0f * uiScale)));
    controlRow.removeFromLeft(gap);
    pageSwitch.setBounds(controlRow.removeFromLeft(juce::roundToInt(168.0f * uiScale))
                             .withSizeKeepingCentre(juce::roundToInt(168.0f * uiScale),
                                                    juce::roundToInt(24.0f * uiScale)));
    controlRow.removeFromLeft(gap);
    fieldHintArea = controlRow;

    const int wantedValueH = juce::jmax(104, juce::roundToInt(132.0f * uiScale));
    const int minGridH = juce::jmax(140, juce::roundToInt(170.0f * uiScale));
    const int valueH = juce::jmax(88, juce::jmin(wantedValueH, r.getHeight() - minGridH - gap));

    valuePanel.setBounds(r.removeFromBottom(valueH));
    r.removeFromBottom(gap);
    stepGrid.setBounds(r);
}

}  // namespace proteus::ui
