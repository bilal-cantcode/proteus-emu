#include "StepGrid.h"

namespace proteus::ui {

namespace t = theme;

const char* stepFieldName(StepField f)
{
    switch (f) {
        case StepField::Key:      return "KEY";
        case StepField::Velocity: return "VEL";
        case StepField::Duration: return "DUR";
        case StepField::Repeats:  return "RPT";
    }
    return "?";
}

juce::StringArray stepFieldNames() { return { "KEY", "VEL", "DUR", "RPT" }; }

namespace {

/// The short glyph for one of the four commands below -48.
const char* commandGlyph(std::int8_t key)
{
    if (key == kArpKeyTie)  return "TIE";
    if (key == kArpKeyRest) return "REST";
    if (key == kArpKeySkip) return "SKIP";
    if (key == kArpKeyEnd)  return "END";
    return nullptr;
}

juce::String keyText(std::int8_t key)
{
    if (const auto* g = commandGlyph(key)) return g;
    if (key == 0) return "0";
    return (key > 0 ? "+" : "") + juce::String(static_cast<int>(key));
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// StepGrid
// ---------------------------------------------------------------------------------------------
StepGrid::StepGrid()
{
    setWantsKeyboardFocus(true);
}

void StepGrid::setPage(int p)
{
    const int pages = static_cast<int>(kArpMaxSteps) / juce::jmax(1, stepsPerPage);
    page = juce::jlimit(0, juce::jmax(0, pages - 1), p);
    repaint();
}

void StepGrid::setSelectedStep(int index, juce::NotificationType notify)
{
    index = juce::jlimit(0, static_cast<int>(kArpMaxSteps) - 1, index);
    if (index == selectedStep) return;
    selectedStep = index;

    // Follow the selection onto its page, so selecting step 20 from the keyboard does not leave
    // the player looking at an unchanged grid.
    setPage(index / juce::jmax(1, stepsPerPage));

    repaint();
    if (notify != juce::dontSendNotification && onSelectionChanged) onSelectionChanged(selectedStep);
}

void StepGrid::setPlayheadStep(int index)
{
    if (index == playheadStep) return;
    playheadStep = index;
    repaint();
}

juce::Rectangle<int> StepGrid::barsArea() const
{
    auto r = getLocalBounds();
    // Room under the bars for the step numbers and, on the full grid, the value text.
    const int footer = compact ? juce::roundToInt(t::fontSize(9.0f, uiScale, 8.0f) + 3.0f)
                               : juce::roundToInt(t::fontSize(10.0f, uiScale, 8.5f) * 2.0f + 6.0f);
    r.removeFromBottom(footer);
    return r;
}

juce::Rectangle<float> StepGrid::stepBounds(int stepIndex) const
{
    const int visible = stepIndex - firstVisibleStep();
    if (visible < 0 || visible >= stepsPerPage) return {};

    const auto area = getLocalBounds().toFloat();
    const float w = area.getWidth() / static_cast<float>(stepsPerPage);
    return { area.getX() + static_cast<float>(visible) * w, area.getY(), w, area.getHeight() };
}

int StepGrid::stepAt(juce::Point<int> position) const
{
    if (!getLocalBounds().contains(position)) return -1;
    const float w = static_cast<float>(getWidth()) / static_cast<float>(stepsPerPage);
    if (w <= 0.0f) return -1;
    const int visible = static_cast<int>(static_cast<float>(position.x) / w);
    const int index = firstVisibleStep() + visible;
    return index < static_cast<int>(kArpMaxSteps) ? index : -1;
}

void StepGrid::mouseDown(const juce::MouseEvent& e)
{
    const int index = stepAt(e.getPosition());
    if (index < 0) return;

    setSelectedStep(index);
    grabKeyboardFocus();

    if (e.mods.isPopupMenu()) { showStepMenu(index); return; }

    // A CLICK TURNS A STEP ON AND OFF. A DRAG SETS ITS VALUE.
    //
    // This used to call applyDrag() straight from mouseDown, so a single click overwrote the
    // step's value with whatever height the pointer happened to be at -- there was no way to
    // switch a step off, and trying to select one to read it changed it. Now the press only arms
    // the drag; if the pointer never moves, mouseUp reads it as a click and toggles the step.
    dragging = true;
    pressedStep = index;
    pressedAt = e.getPosition();
}

void StepGrid::toggleStep(int stepIndex)
{
    if (!setStep || !getPattern) return;
    if (stepIndex < 0 || stepIndex >= static_cast<int>(kArpMaxSteps)) return;

    // A COPY, not a reference: setStep() below mutates the pattern this would point into, and
    // the fill loop reads it after the first call.
    const ArpPattern pattern = getPattern();
    auto step = pattern.steps[static_cast<std::size_t>(stepIndex)];

    // "Off" is Rest: the step still takes its time, it just sounds nothing -- which is what the
    // dot going dark in a step sequencer means. Skip and End are not "off", they change the
    // pattern's shape, so the right-click menu keeps those and a plain click never reaches them.
    const bool sounding = step.key != kArpKeyRest && step.key != kArpKeyEnd
                       && step.key != kArpKeySkip;

    if (sounding) {
        // Remember the offset so switching back restores the note, not a unison.
        restoreKey[static_cast<std::size_t>(stepIndex)] = step.key;
        step.key = kArpKeyRest;
        setStep(stepIndex, step);
        return;
    }

    // Switching a step on past the end of the pattern has to make the steps in between real, or
    // the pattern still ends before it and the click looks ignored. They come back as Rests.
    if (step.key == kArpKeyEnd) {
        for (int i = 0; i < stepIndex; ++i) {
            if (pattern.steps[static_cast<std::size_t>(i)].key != kArpKeyEnd) continue;
            auto filler = pattern.steps[static_cast<std::size_t>(i)];
            filler.key = kArpKeyRest;
            setStep(i, filler);
        }
    }

    const std::int8_t saved = restoreKey[static_cast<std::size_t>(stepIndex)];
    step.key = arpKeyIsNote(saved) ? saved : static_cast<std::int8_t>(0);
    setStep(stepIndex, step);
}

void StepGrid::mouseDrag(const juce::MouseEvent& e)
{
    if (!dragging) return;
    // Below the slop threshold this is still a click, not a drag; a mouse moves a pixel or two
    // under any finger and a step must not change value because of it.
    if (!dragged && e.getPosition().getDistanceFrom(pressedAt) < kDragSlop) return;
    dragged = true;
    // Dragging sideways paints across steps, which is how a pattern actually gets shaped: you
    // sweep a velocity ramp, you do not set sixteen values one at a time.
    const int index = stepAt(e.getPosition());
    if (index < 0) return;
    setSelectedStep(index);
    applyDrag(index, e.getPosition());
}

void StepGrid::mouseUp(const juce::MouseEvent&)
{
    if (dragging && !dragged && pressedStep >= 0) toggleStep(pressedStep);
    dragging = false;
    dragged = false;
    pressedStep = -1;
}

void StepGrid::mouseMove(const juce::MouseEvent& e)
{
    const int index = stepAt(e.getPosition());
    if (index == hoveredStep) return;
    hoveredStep = index;
    repaint();
}

void StepGrid::mouseExit(const juce::MouseEvent&)
{
    hoveredStep = -1;
    repaint();
}

bool StepGrid::keyPressed(const juce::KeyPress& key)
{
    if (!getPattern || !setStep) return false;

    if (key == juce::KeyPress::leftKey)  { setSelectedStep(selectedStep - 1); return true; }
    if (key == juce::KeyPress::rightKey) { setSelectedStep(selectedStep + 1); return true; }

    auto step = getPattern().steps[static_cast<std::size_t>(selectedStep)];
    const int delta = key.getModifiers().isShiftDown() ? 12 : 1;

    const auto nudge = [&](int by) {
        switch (field) {
            case StepField::Key:
                if (arpKeyIsNote(step.key))
                    step.key = static_cast<std::int8_t>(
                        juce::jlimit<int>(kArpKeyMin, kArpKeyMax, step.key + by));
                break;
            case StepField::Velocity:
                step.vel = static_cast<std::uint8_t>(juce::jlimit(0, 127, step.vel + by));
                break;
            case StepField::Duration:
                step.dur = static_cast<std::uint8_t>(
                    juce::jlimit<int>(static_cast<int>(kArpDurMin), static_cast<int>(kArpDurMax),
                                      step.dur + by));
                break;
            case StepField::Repeats:
                step.rpt = static_cast<std::uint8_t>(juce::jlimit(1, 32, step.rpt + by));
                break;
        }
        setStep(selectedStep, step);
    };

    if (key == juce::KeyPress::upKey)   { nudge(delta);  return true; }
    if (key == juce::KeyPress::downKey) { nudge(-delta); return true; }

    return false;
}

void StepGrid::applyDrag(int stepIndex, juce::Point<int> position)
{
    if (!getPattern || !setStep) return;

    const auto bars = barsArea();
    if (bars.getHeight() <= 0) return;

    const float norm = juce::jlimit(
        0.0f, 1.0f,
        1.0f - static_cast<float>(position.y - bars.getY()) / static_cast<float>(bars.getHeight()));

    auto step = getPattern().steps[static_cast<std::size_t>(stepIndex)];

    switch (field) {
        case StepField::Key: {
            // Dragging sets a note offset. The four commands are deliberately NOT reachable by
            // drag: sweeping across a row would otherwise drop an End into the middle of the
            // pattern and silently shorten it, which is a destructive edit from a careless gesture.
            // They are on the right-click menu and in the value panel.
            const int span = kArpKeyMax - kArpKeyMin;
            step.key = static_cast<std::int8_t>(
                juce::jlimit<int>(kArpKeyMin, kArpKeyMax,
                                  kArpKeyMin + juce::roundToInt(norm * static_cast<float>(span))));
            break;
        }
        case StepField::Velocity:
            // 0 is `ply`, which is a mode and not a quiet note, so a drag never lands on it: the
            // bottom of the bar is velocity 1. `ply` is the dedicated toggle in the value panel.
            step.vel = static_cast<std::uint8_t>(juce::jlimit(1, 127, 1 + juce::roundToInt(norm * 126.0f)));
            break;
        case StepField::Duration:
            step.dur = static_cast<std::uint8_t>(
                juce::jlimit<int>(static_cast<int>(kArpDurMin), static_cast<int>(kArpDurMax),
                                  static_cast<int>(kArpDurMin)
                                      + juce::roundToInt(norm * static_cast<float>(kArpDurMax - kArpDurMin))));
            break;
        case StepField::Repeats:
            step.rpt = static_cast<std::uint8_t>(juce::jlimit(1, 32, 1 + juce::roundToInt(norm * 31.0f)));
            break;
    }

    setStep(stepIndex, step);
}

void StepGrid::showStepMenu(int stepIndex)
{
    if (!getPattern || !setStep) return;
    const auto step = getPattern().steps[static_cast<std::size_t>(stepIndex)];

    juce::PopupMenu menu;
    menu.addSectionHeader("Step " + juce::String(stepIndex + 1));
    menu.addItem(1, "Note offset", true, arpKeyIsNote(step.key));
    menu.addSeparator();
    menu.addItem(2, "Tie - extend the previous step", true, step.key == kArpKeyTie);
    menu.addItem(3, "Rest - advance time, sound nothing", true, step.key == kArpKeyRest);
    menu.addItem(4, "Skip - removed, consumes no time", true, step.key == kArpKeySkip);
    menu.addItem(5, "End - pattern ends here", true, step.key == kArpKeyEnd);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [this, stepIndex](int result) {
        if (result == 0 || !getPattern || !setStep) return;
        auto s = getPattern().steps[static_cast<std::size_t>(stepIndex)];
        switch (result) {
            case 1: if (!arpKeyIsNote(s.key)) s.key = 0; break;
            case 2: s.key = kArpKeyTie;  break;
            case 3: s.key = kArpKeyRest; break;
            case 4: s.key = kArpKeySkip; break;
            case 5: s.key = kArpKeyEnd;  break;
            default: return;
        }
        setStep(stepIndex, s);
    });
}

void StepGrid::drawKeyStep(juce::Graphics& g, const ArpStep& step, juce::Rectangle<float> cell,
                           bool past, bool selected, bool playing, bool tiedFromPrevious) const
{
    const auto bars = barsArea().toFloat();
    const auto column = cell.withTop(bars.getY()).withBottom(bars.getBottom());
    const float centreY = column.getCentreY();
    const float alpha = past ? 0.3f : 1.0f;

    // The centre line is what makes KEY readable: offsets are signed, so "no transposition" has to
    // be a visible place and not the floor of the chart.
    g.setColour(t::textDim.withAlpha(0.3f * alpha));
    g.drawHorizontalLine(juce::roundToInt(centreY), column.getX() + 1.0f, column.getRight() - 1.0f);

    if (const auto* glyph = commandGlyph(step.key)) {
        const auto badge = column.withSizeKeepingCentre(column.getWidth() - 3.0f,
                                                        juce::jmin(column.getHeight() - 4.0f,
                                                                   16.0f * uiScale));
        const bool isEnd = step.key == kArpKeyEnd;

        if (isEnd) {
            // End is a boundary, not a value. It gets a solid terminator so the eye stops there.
            g.setColour(t::warn.withAlpha(0.75f * alpha));
            g.fillRect(column.getX() + 1.0f, column.getY(), 2.0f * uiScale, column.getHeight());
        }

        g.setColour((isEnd ? t::warn : t::secondary).withAlpha(0.22f * alpha));
        g.fillRoundedRectangle(badge, 2.0f);
        g.setColour((isEnd ? t::warn : t::secondary).withAlpha(alpha));
        g.setFont(t::uiFont(juce::jmax(7.5f, 8.5f * uiScale), true));
        g.drawFittedText(glyph, badge.toNearestInt(), juce::Justification::centred, 1, 0.6f);

        if (tiedFromPrevious && step.key == kArpKeyTie) {
            g.setColour(t::secondary.withAlpha(0.7f * alpha));
            g.drawHorizontalLine(juce::roundToInt(centreY), column.getX() - 2.0f, column.getX() + 2.0f);
        }
        return;
    }

    // A note offset: a bar from the centre line, up for sharp and down for flat.
    const float norm = static_cast<float>(step.key) / static_cast<float>(kArpKeyMax);
    const float height = std::abs(norm) * (column.getHeight() * 0.5f - 2.0f);
    auto bar = juce::Rectangle<float>(column.getX() + 2.0f,
                                      norm >= 0.0f ? centreY - height : centreY,
                                      column.getWidth() - 4.0f,
                                      juce::jmax(1.5f, height));

    g.setColour((playing ? t::secondary : t::accent).withAlpha(alpha));
    g.fillRoundedRectangle(bar, 1.5f);

    if (step.key == 0) {
        // Offset zero is a real and common value — "play the held key" — and a zero-height bar is
        // invisible, so it gets a tick on the centre line instead of nothing at all.
        g.fillRect(column.getX() + 2.0f, centreY - 1.0f, column.getWidth() - 4.0f, 2.0f);
    }

    juce::ignoreUnused(selected);
}

void StepGrid::drawValueStep(juce::Graphics& g, const ArpStep& step, juce::Rectangle<float> cell,
                             bool past, bool selected, bool playing) const
{
    const auto bars = barsArea().toFloat();
    const auto column = cell.withTop(bars.getY()).withBottom(bars.getBottom());
    const float alpha = past ? 0.3f : 1.0f;
    const auto inner = column.reduced(2.0f, 2.0f);

    float norm = 0.0f;
    bool dashed = false;

    switch (field) {
        case StepField::Velocity:
            // `ply` is not a value. Drawing it as a bar of some height would be a lie about what
            // the pattern contains, so it is a dashed outline at full height: the step sounds, and
            // how loud is the player's business.
            if (step.vel == 0) { dashed = true; norm = 1.0f; }
            else norm = static_cast<float>(step.vel) / 127.0f;
            break;
        case StepField::Duration:
            norm = static_cast<float>(juce::jlimit<int>(0, static_cast<int>(kArpDurMax), step.dur))
                 / static_cast<float>(kArpDurMax);
            break;
        case StepField::Repeats:
            norm = static_cast<float>(juce::jlimit<int>(1, 32, step.rpt)) / 32.0f;
            break;
        case StepField::Key:
            break;
    }

    const float height = juce::jmax(1.5f, norm * inner.getHeight());
    const auto bar = inner.withTop(inner.getBottom() - height);

    if (dashed) {
        g.setColour(t::accent.withAlpha(0.8f * alpha));
        const float dashes[] = { 3.0f * uiScale, 3.0f * uiScale };
        juce::Path outline;
        outline.addRoundedRectangle(bar, 1.5f);
        juce::PathStrokeType(juce::jmax(1.0f, 1.2f * uiScale))
            .createDashedStroke(outline, outline, dashes, 2);
        g.strokePath(outline, juce::PathStrokeType(juce::jmax(1.0f, 1.2f * uiScale)));
    } else {
        g.setColour((playing ? t::secondary : t::accent).withAlpha(alpha));
        g.fillRoundedRectangle(bar, 1.5f);
    }

    juce::ignoreUnused(selected);
}

void StepGrid::paint(juce::Graphics& g)
{
    if (!getPattern) return;
    const auto& pattern = getPattern();

    const auto bars = barsArea();
    g.setColour(t::ground);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), t::kCorner);

    const int footerTop = bars.getBottom();
    const int numberH = juce::roundToInt(t::fontSize(9.0f, uiScale, 8.0f) + 3.0f);

    for (int visible = 0; visible < stepsPerPage; ++visible) {
        const int index = firstVisibleStep() + visible;
        if (index >= static_cast<int>(kArpMaxSteps)) break;

        const auto cell = stepBounds(index);
        if (cell.isEmpty()) continue;

        const auto& step = pattern.steps[static_cast<std::size_t>(index)];
        const bool past = index >= pattern.length;
        const bool selected = index == selectedStep;
        const bool playing = index == playheadStep;

        // Every fourth step gets a lighter well, so the player can count beats without reading
        // numbers. On a dark stage that is the difference between finding step 11 and guessing.
        const bool accentBeat = (index % 4) == 0;
        g.setColour(accentBeat ? t::raised.withAlpha(past ? 0.35f : 0.75f)
                               : t::panel.withAlpha(past ? 0.3f : 0.6f));
        g.fillRect(cell.reduced(0.5f, 0.0f).withBottom(static_cast<float>(footerTop)));

        if (playing) {
            g.setColour(t::secondary.withAlpha(0.16f));
            g.fillRect(cell.withBottom(static_cast<float>(footerTop)));
        }

        const bool tiedFrom = index > 0
                           && pattern.steps[static_cast<std::size_t>(index - 1)].key != kArpKeyEnd;

        if (field == StepField::Key)
            drawKeyStep(g, step, cell, past, selected, playing, tiedFrom);
        else
            drawValueStep(g, step, cell, past, selected, playing);

        // Selection and hover, drawn last so they sit over the bar.
        if (selected) {
            g.setColour(t::text.withAlpha(0.85f));
            g.drawRoundedRectangle(cell.reduced(1.0f).withBottom(static_cast<float>(footerTop)),
                                   2.0f, juce::jmax(1.0f, 1.4f * uiScale));
        } else if (index == hoveredStep) {
            g.setColour(t::text.withAlpha(0.22f));
            g.drawRoundedRectangle(cell.reduced(1.0f).withBottom(static_cast<float>(footerTop)),
                                   2.0f, 1.0f);
        }

        // Footer: step number, and on the full grid the value as text.
        auto footer = cell.withTop(static_cast<float>(footerTop)).toNearestInt();
        g.setColour(past ? t::textDim.withAlpha(0.4f)
                         : (selected ? t::text : t::textDim));
        g.setFont(t::valueFont(t::fontSize(9.0f, uiScale, 8.0f), accentBeat));
        g.drawFittedText(juce::String(index + 1), footer.removeFromTop(numberH),
                         juce::Justification::centred, 1, 0.6f);

        if (!compact) {
            juce::String value;
            switch (field) {
                case StepField::Key:      value = keyText(step.key); break;
                case StepField::Velocity: value = step.vel == 0 ? "ply" : juce::String(step.vel); break;
                case StepField::Duration:
                    value = (step.dur >= kArpDurMin && step.dur <= kArpDurMax)
                                ? kArpDurationNames[step.dur] : "?";
                    break;
                case StepField::Repeats:  value = "x" + juce::String(step.rpt); break;
            }
            g.setColour(past ? t::textDim.withAlpha(0.35f) : t::text.withAlpha(0.85f));
            g.setFont(t::valueFont(t::fontSize(9.5f, uiScale, 8.0f)));
            g.drawFittedText(value, footer, juce::Justification::centredTop, 1, 0.55f);
        }
    }

    // The pattern-length boundary, so "dimmed" reads as "past the end" and not as "broken".
    if (pattern.length < static_cast<int>(kArpMaxSteps)) {
        const auto endCell = stepBounds(pattern.length);
        if (!endCell.isEmpty()) {
            g.setColour(t::warn.withAlpha(0.5f));
            g.drawVerticalLine(juce::roundToInt(endCell.getX()), static_cast<float>(bars.getY()),
                               static_cast<float>(bars.getBottom()));
        }
    }

    g.setColour(t::edge);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), t::kCorner, 1.0f);
}

// ---------------------------------------------------------------------------------------------
// StepValuePanel
// ---------------------------------------------------------------------------------------------
StepValuePanel::StepValuePanel()
{
    buildControls();
}

void StepValuePanel::buildControls()
{
    const auto setupLabel = [this](juce::Label& l, const juce::String& text) {
        l.setText(text, juce::dontSendNotification);
        l.setColour(juce::Label::textColourId, t::textDim);
        l.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(l);
    };

    setupLabel(keyLabel, "KEY");
    setupLabel(velLabel, "VEL");
    setupLabel(durLabel, "DUR");
    setupLabel(rptLabel, "RPT");

    keySlider.setRange(kArpKeyMin, kArpKeyMax, 1.0);
    keySlider.setTextValueSuffix(" st");
    keySlider.setTooltip("Semitone offset from each held key. Not an absolute note: polyphony "
                         "comes from how many keys you hold.");
    addAndMakeVisible(keySlider);

    keyCommand.addItem("Note", 1);
    keyCommand.addItem("Tie", 2);
    keyCommand.addItem("Rest", 3);
    keyCommand.addItem("Skip", 4);
    keyCommand.addItem("End", 5);
    keyCommand.setTooltip("End sets the pattern's length. Steps after it keep their values and "
                          "are ignored.");
    addAndMakeVisible(keyCommand);

    velSlider.setRange(1.0, 127.0, 1.0);
    addAndMakeVisible(velSlider);

    velPlayed.setTooltip("Use the velocity the player struck, rather than a fixed value. This is "
                         "the hardware's `ply`, and it is stored as velocity 0.");
    addAndMakeVisible(velPlayed);

    for (std::size_t i = kArpDurMin; i <= kArpDurMax; ++i)
        durBox.addItem(kArpDurationNames[i], static_cast<int>(i));
    durBox.setTooltip("Step LENGTH, from the hardware's 19-entry note-value table. This is not "
                      "gate: gate is a master setting in the row above.");
    addAndMakeVisible(durBox);

    rptSlider.setRange(1.0, 32.0, 1.0);
    rptSlider.setTooltip("How many times this step plays before the pattern moves on.");
    addAndMakeVisible(rptSlider);

    const auto commit = [this] {
        if (updating || !getPattern || !setStep) return;
        auto step = getPattern().steps[static_cast<std::size_t>(stepIndex)];

        switch (keyCommand.getSelectedId()) {
            case 2: step.key = kArpKeyTie;  break;
            case 3: step.key = kArpKeyRest; break;
            case 4: step.key = kArpKeySkip; break;
            case 5: step.key = kArpKeyEnd;  break;
            default:
                step.key = static_cast<std::int8_t>(juce::roundToInt(keySlider.getValue()));
                break;
        }

        step.vel = velPlayed.getToggleState()
                       ? 0
                       : static_cast<std::uint8_t>(juce::roundToInt(velSlider.getValue()));
        step.dur = static_cast<std::uint8_t>(
            juce::jlimit<int>(static_cast<int>(kArpDurMin), static_cast<int>(kArpDurMax),
                              durBox.getSelectedId()));
        step.rpt = static_cast<std::uint8_t>(juce::roundToInt(rptSlider.getValue()));

        setStep(stepIndex, step);
    };

    keySlider.onValueChange = commit;
    keyCommand.onChange = [this, commit] { commit(); refresh(); };
    velSlider.onValueChange = commit;
    velPlayed.onClick = [this, commit] { commit(); refresh(); };
    durBox.onChange = commit;
    rptSlider.onValueChange = commit;
}

void StepValuePanel::setStepIndex(int index)
{
    stepIndex = juce::jlimit(0, static_cast<int>(kArpMaxSteps) - 1, index);
    refresh();
}

void StepValuePanel::setUiScale(float s)
{
    uiScale = s;
    // Slider text boxes take their font from the LookAndFeel, so only the box geometry is set
    // here; the font follows the rest of the plugin automatically.
    const int boxW = juce::roundToInt(44.0f * s);
    const int boxH = juce::jmax(14, juce::roundToInt(18.0f * s));
    for (auto* sl : { &keySlider, &velSlider, &rptSlider })
        sl->setTextBoxStyle(juce::Slider::TextBoxLeft, false, boxW, boxH);
    for (auto* l : { &keyLabel, &velLabel, &durLabel, &rptLabel })
        l->setFont(t::uiFont(t::fontSize(10.0f, s, 9.0f), true));
    resized();
    repaint();
}

void StepValuePanel::refresh()
{
    if (!getPattern) return;

    const juce::ScopedValueSetter<bool> guard(updating, true);
    const auto& step = getPattern().steps[static_cast<std::size_t>(stepIndex)];

    int command = 1;
    if (step.key == kArpKeyTie)       command = 2;
    else if (step.key == kArpKeyRest) command = 3;
    else if (step.key == kArpKeySkip) command = 4;
    else if (step.key == kArpKeyEnd)  command = 5;
    keyCommand.setSelectedId(command, juce::dontSendNotification);

    keySlider.setEnabled(command == 1);
    if (arpKeyIsNote(step.key)) keySlider.setValue(step.key, juce::dontSendNotification);

    velPlayed.setToggleState(step.vel == 0, juce::dontSendNotification);
    velSlider.setEnabled(step.vel != 0);
    if (step.vel != 0) velSlider.setValue(step.vel, juce::dontSendNotification);

    durBox.setSelectedId(juce::jlimit<int>(static_cast<int>(kArpDurMin),
                                           static_cast<int>(kArpDurMax), step.dur),
                         juce::dontSendNotification);
    rptSlider.setValue(juce::jlimit<int>(1, 32, step.rpt), juce::dontSendNotification);

    repaint();
}

void StepValuePanel::resized()
{
    auto r = getLocalBounds().reduced(juce::roundToInt(6.0f * uiScale));
    const int headingH = juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 6.0f);
    r.removeFromTop(headingH);

    const int gap = juce::jmax(2, juce::roundToInt(4.0f * uiScale));
    const int rowH = juce::jmax(18, (r.getHeight() - gap * 3) / 4);
    // "KEY" has to fit: a label that truncates to "K..." tells the player nothing.
    const int labelW = juce::jmax(28, juce::roundToInt(34.0f * uiScale));

    const auto row = [&](juce::Label& label, juce::Component& a, juce::Component* b) {
        auto line = r.removeFromTop(rowH);
        r.removeFromTop(gap);
        label.setBounds(line.removeFromLeft(labelW));
        if (b != nullptr) {
            b->setBounds(line.removeFromRight(juce::jmax(46, juce::roundToInt(58.0f * uiScale))));
            line.removeFromRight(gap);
        }
        // Cap the control's width. A juce::Slider in IncDecButtons mode gives its buttons whatever
        // is left over, so an unbounded row turns two small steppers into two enormous ones.
        a.setBounds(line.removeFromLeft(
            juce::jmin(line.getWidth(), juce::jmax(118, juce::roundToInt(150.0f * uiScale)))));
    };

    row(keyLabel, keySlider, &keyCommand);
    row(velLabel, velSlider, &velPlayed);
    row(durLabel, durBox, nullptr);
    row(rptLabel, rptSlider, nullptr);
}

void StepValuePanel::paint(juce::Graphics& g)
{
    t::drawPanel(g, getLocalBounds().toFloat().reduced(0.5f));
    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale),
                                      juce::roundToInt(6.0f * uiScale));
    t::drawHeading(g, r.removeFromTop(juce::roundToInt(t::fontSize(10.5f, uiScale, 9.0f) + 6.0f)),
                   "Step " + juce::String(stepIndex + 1), uiScale, t::text);
}

}  // namespace proteus::ui
