#include "PluginEditor.h"

#include "PluginProcessor.h"

namespace proteus::ui {

namespace t = theme;
namespace p = params;

ProteusEmuEditor::ProteusEmuEditor(ProteusEmuProcessor& proc)
    : AudioProcessorEditor(&proc), proteus(proc), performance(proc.getState()), synthPage(proc), arpPage(proc)
{
    setLookAndFeel(&lookAndFeel);

    // --- resizing ----------------------------------------------------------------------
    // A minimum, not a fixed size. 800x480 is the floor the layout is designed to stay operable
    // at; below it the panels would be smaller than a fingertip and there is no honest way to draw
    // them, so the constrainer refuses rather than letting the window become a liar.
    constrainer.setSizeLimits(t::kMinWidth, t::kMinHeight, t::kMaxWidth, t::kMaxHeight);
    setConstrainer(&constrainer);
    setResizable(true, true);

    // --- top bar -----------------------------------------------------------------------
    pageTabs.onChange = [this](int page) { showPage(page); };
    addAndMakeVisible(pageTabs);

    loadBankButton.onClick = [this] { chooseBank(); };
    addAndMakeVisible(loadBankButton);

    arpToggle.setClickingTogglesState(true);
    arpToggle.setToggleState(proteus.isArpEnabled(), juce::dontSendNotification);
    arpToggle.setTooltip("Play the selected pattern from the Arp page. Works on any preset, "
                         "including ones the ROM never gave a riff.");
    arpToggle.onClick = [this] { proteus.setArpEnabled(arpToggle.getToggleState()); };
    addAndMakeVisible(arpToggle);

    // --- the picker and the keyboard -----------------------------------------------------
    addAndMakeVisible(presetPanel);
    presetPanel.onPresetChosen = [this](int presetIndex) {
        // THE SELECTED PART, not part 0. This was hardcoded to 0, which is what made the whole
        // sixteen-part engine unreachable from the window: the picker could only ever re-point
        // part 1, so "put a bass on part 2" had no path through the UI at all. Re-pointing a part
        // is atomic and safe under a held chord (see setPartPreset), so this is safe to do while
        // something is sounding.
        if (!proteus.setPartPreset(selectedPart, presetIndex)) return;
        chosenPresetName = presetNameFor(presetIndex);
    };

    presetPanel.onRomChosen = [this](juce::String exbPath) {
        // Loading is the loader thread's work and takes a moment; the tree refreshes itself when
        // the new bank's stamp changes, so there is nothing to do here but ask.
        proteus.chooseRom(exbPath);
    };

    addAndMakeVisible(keyboard);
    // PLAYABLE FROM THE LAPTOP KEYBOARD. JUCE maps a QWERTY row to notes -- A W S E D F T G Y H
    // U J K for an octave, with Z and X moving the base octave -- but ONLY while
    // the component has keyboard focus, and it does not ask for focus on its own. Without these
    // two lines the computer keyboard silently does nothing, which reads as a bug rather than as
    // a missing setting.
    keyboard.setWantsKeyboardFocus(true);
    keyboard.setKeyPressBaseOctave(keyboardBaseOctave);   // A is middle C; Z and X shift it
    keyboard.setKeyWidth(18.0f);

    // Focus moves to the keys only on a deliberate click INSIDE this editor. The first version
    // of this grabbed focus from a timer whenever nothing in the editor held it -- which in a
    // host means whenever the player is working in the DAW, so the plugin would have stolen
    // Logic's key commands out from under them. `true` here asks for clicks on nested children
    // too, so clicking a knob or the tree also hands the computer keyboard back; clicking the
    // preset search box is the one exception, because that is someone trying to type.
    addMouseListener(this, true);
    // The Proteus is a 128-note instrument; the editor is not 128 keys wide. Five octaves from
    // C1 covers everything a factory bank maps without scrolling for most of them.
    keyboard.setAvailableRange(24, 96);
    keyboard.setLowestVisibleKey(36);
    keyState.addListener(&keyForwarder);

    // ALL SIXTEEN, LIVE. Parts 2-16 were listed and then disabled, so the sixteen-part engine
    // could not be reached from its own window: nothing could put a patch anywhere but part 1.
    // They are enabled now and the selector is what the picker, the patch volume knob and the
    // on-screen keyboard all follow.
    // CLASSIC OR MODERN. Item ids are 1-based and the parameter is 0-based, which the attachment
    // handles; the order here must match `kEngineModes` or the labels would lie about the value.
    for (std::size_t i = 0; i < p::kNumEngineModes; ++i)
        modeSelector.addItem(p::kEngineModes[i], static_cast<int>(i) + 1);
    modeSelector.setTooltip("Classic plays the hardware exactly. Modern allows this plugin's "
                            "documented departures from it: the master Resolution re-times a "
                            "preset's own arpeggiator riff, and the macro knobs reach every part "
                            "at once instead of only the selected one. See docs/adr/0006.");
    modeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        proteus.getState(), scopeParamId(p::Scope::Global, "engine", "mode"), modeSelector);
    addAndMakeVisible(modeSelector);

    for (int i = 1; i <= p::kNumParts; ++i)
        partSelector.addItem("Part " + juce::String(i), i);
    partSelector.setTooltip("Which part the preset picker, the patch volume and the on-screen "
                            "keys address. Only part 1 has the deep-edit pages below; see "
                            "kDeepEditParts in ParameterIds.h.");
    partSelector.onChange = [this] { setSelectedPart(partSelector.getSelectedId()); };
    addAndMakeVisible(partSelector);

    // Says what the selected part answers, because with a per-part MIDI channel the answer is no
    // longer "its own number" and a part set to Off looks like a broken keyboard otherwise.
    partChannel.setJustificationType(juce::Justification::centredLeft);
    partChannel.setColour(juce::Label::textColourId, t::textDim);
    addAndMakeVisible(partChannel);

    patternName.setJustificationType(juce::Justification::centredLeft);
    patternName.setColour(juce::Label::textColourId, t::text);
    addAndMakeVisible(patternName);

    statusLine.setJustificationType(juce::Justification::centredLeft);
    statusLine.setColour(juce::Label::textColourId, t::textDim);
    addAndMakeVisible(statusLine);

    voiceReadout.setJustificationType(juce::Justification::centredRight);
    voiceReadout.setColour(juce::Label::textColourId, t::textDim);
    addAndMakeVisible(voiceReadout);

    addAndMakeVisible(meter);

    // TWO KNOBS, NOT ONE, AND THE PATCH'S IS THE BIG ONE.
    //
    // The hardware has both: a part has its own Volume on the mixer page, and the box has an
    // output level. One knob labelled "Master" over the top of a 380x spread in preset level is
    // not a volume control, it is a workaround. `part1_mix_level` is the selected patch's own
    // level and is what a player reaches for, so it sits first. The global output level stays
    // beside it, narrower, for the times you want the whole instrument down.
    //
    // It does NOT yet follow the preset: `PresetParams` decodes no preset-level volume field --
    // only the per-layer `volumeDb`, which the voice already applies. Until that field is found
    // in the record this knob is the player's own trim over the patch, set by hand and held
    // across preset changes, which is honest. Making it jump to a number we have not decoded
    // would be worse than leaving it still.
    //
    // The patch knob is built in `setSelectedPart`, not here, because it is bound to
    // `part<N>_mix_level` and N moves with the part selector. A knob showing part 1's fader
    // while the player is working on part 7 is worse than no knob: it reads as a control that
    // does nothing. Only the instrument's own output level is fixed, so only it is built here.

    masterVolume = std::make_unique<ParamKnob>(
        proteus.getState(), scopeParamId(p::Scope::Global, "master", "volume"), "Master", false);
    masterVolume->getSlider().setTooltip("The whole instrument's output level. Not the patch's.");
    addAndMakeVisible(*masterVolume);

    // --- pages -------------------------------------------------------------------------
    addAndMakeVisible(performance);
    addChildComponent(synthPage);
    addChildComponent(arpPage);

    // The two step editors share one selection. A player who selects a step in the strip and then
    // opens the arp page expects to find the same step waiting.
    synthPage.onStepSelectionChanged = [this](int step) {
        arpPage.setSelectedStep(step);
        proteus.getViewState().setProperty("step", step, nullptr);
    };
    arpPage.onStepSelectionChanged = [this](int step) {
        synthPage.setSelectedStep(step);
        proteus.getViewState().setProperty("step", step, nullptr);
    };
    synthPage.onLayerChanged = [this](int layer) {
        proteus.getViewState().setProperty("layer", layer - 1, nullptr);
    };

    proteus.onPatternChanged = [this] {
        synthPage.refreshPattern();
        arpPage.refreshPattern();
        patternName.setText(juce::String(proteus.getEditPattern().name).trim(),
                            juce::dontSendNotification);
    };

    proteus.getArpLibrary().onScanFinished = [this] { arpPage.refreshIndex(); };

    // --- restore view state ---------------------------------------------------------------
    auto& view = proteus.getViewState();
    const int layer = juce::jlimit(0, p::kNumLayers - 1, static_cast<int>(view.getProperty("layer", 0)));
    const int step = juce::jlimit(0, static_cast<int>(kArpMaxSteps) - 1,
                                  static_cast<int>(view.getProperty("step", 0)));
    synthPage.setLayer(layer + 1);
    synthPage.setSelectedStep(step);
    arpPage.setSelectedStep(step);

    patternName.setText(juce::String(proteus.getEditPattern().name).trim(),
                        juce::dontSendNotification);

    const int page = juce::jlimit(0, 1, static_cast<int>(view.getProperty("page", 0)));
    pageTabs.setSelected(page, juce::dontSendNotification);
    showPage(page);

    // Which part the window was last working on. Editor-local view state, like the page and the
    // layer: automating "which strip is on screen" would change nothing audible.
    setSelectedPart(juce::jlimit(1, p::kNumParts, static_cast<int>(view.getProperty("part", 1))));

    arpPage.refreshIndex();

    setSize(t::kDefaultWidth, t::kDefaultHeight);

    // 40 Hz: inside the 30-60 Hz the brief asks for, and a flat cost on a Pi. The callback only
    // reads atomics and repaints what changed.
    startTimerHz(40);
}

ProteusEmuEditor::~ProteusEmuEditor()
{
    stopTimer();
    // Before anything else: the forwarder holds a reference to the processor and the state holds
    // a pointer to the forwarder.
    keyState.removeListener(&keyForwarder);
    proteus.onPatternChanged = nullptr;
    proteus.getArpLibrary().onScanFinished = nullptr;
    setLookAndFeel(nullptr);
}

juce::String ProteusEmuEditor::presetNameFor(int presetIndex) const
{
    if (presetIndex < 0) return {};
    const auto tree = proteus.getPresetTree();
    for (const auto& cat : tree.categories)
        for (const auto& e : cat.presets)
            if (e.index == presetIndex)
                return juce::String::fromUTF8(cat.name.c_str()) + " / "
                     + juce::String::fromUTF8(e.name.c_str());
    return "preset " + juce::String(presetIndex);
}

void ProteusEmuEditor::setSelectedPart(int part1Based)
{
    selectedPart = juce::jlimit(1, p::kNumParts, part1Based) - 1;
    const int shown = selectedPart + 1;

    // THE MACRO KNOBS FOLLOW THE SELECTION in Classic mode, because that is the hardware's
    // "Basic Channel" behaviour (ADR 0006). In Modern the processor ignores this and the knobs
    // reach every part, so it is still correct to tell it which part is selected either way.
    proteus.setMacroScopePart(selectedPart);

    if (partSelector.getSelectedId() != shown)
        partSelector.setSelectedId(shown, juce::dontSendNotification);
    proteus.getViewState().setProperty("part", shown, nullptr);

    // THE PATCH VOLUME FOLLOWS. Rebuilt rather than retargeted because a SliderAttachment binds
    // one parameter for its lifetime; on the message thread, once per part change, which is
    // nothing. The knob is the selected part's own fader -- the thing a player reaches for when
    // the bass on part 2 is too loud.
    patchVolume = std::make_unique<ParamKnob>(
        proteus.getState(), partParamId(shown, "mix", "level"),
        "P" + juce::String(shown) + " Vol", false);
    patchVolume->getSlider().setTooltip(
        "Part " + juce::String(shown) + "'s own level, over the top of the preset's own layer "
        "volumes. Separate from the instrument's output level.");
    patchVolume->setUiScale(uiScale);
    addAndMakeVisible(*patchVolume);

    // THE ON-SCREEN KEYS FOLLOW TOO, through this part's input channel rather than around it, so
    // they behave exactly like a controller on that channel. See setKeyboardChannel.
    selectedPartChannel = proteus.getState().getRawParameterValue(
        partParamId(shown, "setup", "channel"));
    proteus.setKeyboardChannel(selectedPartChannel != nullptr
                                   ? juce::roundToInt(selectedPartChannel->load())
                                   : shown);

    // The picker shows what this part is actually playing, not what the last part was given.
    chosenPresetName = presetNameFor(proteus.partPresetIndex(selectedPart));

    // THE DEEP EDIT DOES NOT FOLLOW, AND SAYS SO. `kDeepEditParts` is 1: only part 1 has layer,
    // filter, envelope, LFO and cord parameters, and raising that number would add thousands of
    // ids to a frozen contract (ADR 0004). So the sound-design pages keep editing part 1 whatever
    // the selector says, and rather than let that look like a bug the page is disabled and the
    // label beside the selector names the part the knobs belong to.
    const bool deepEditable = shown <= p::kDeepEditParts;
    synthPage.setDeepEditEnabled(deepEditable, shown);
    performance.setEnvelopePagesEnabled(deepEditable);

    refreshPartChannelLabel();
    resized();
}

void ProteusEmuEditor::refreshPartChannelLabel()
{
    const int shown = selectedPart + 1;

    // Re-read every tick, because `part<N>_setup_channel` is an automatable parameter: a host, a
    // generic UI or a restored session can move it without going through this editor, and the
    // on-screen keys have to follow it there too. The POINTER is cached; only the load is per
    // tick, which is one relaxed read.
    int channel = shown;
    if (selectedPartChannel != nullptr)
        channel = juce::jlimit(0, 16, juce::roundToInt(selectedPartChannel->load()));
    if (channel != proteus.getKeyboardChannel()) proteus.setKeyboardChannel(channel);

    juce::String text = "Part " + juce::String(shown) + " ";
    text += channel == 0 ? juce::String("MIDI Off, receives nothing")
                         : "on MIDI ch " + juce::String(channel);
    if (chosenPresetName.isNotEmpty()) text += " - " + chosenPresetName;
    if (partChannel.getText() != text) partChannel.setText(text, juce::dontSendNotification);
}

void ProteusEmuEditor::showPage(int page)
{
    currentPage = juce::jlimit(0, 1, page);
    synthPage.setVisible(currentPage == 0);
    arpPage.setVisible(currentPage == 1);
    proteus.getViewState().setProperty("page", currentPage, nullptr);
    resized();
}

void ProteusEmuEditor::chooseBank()
{
    // Async only. A modal `browseForDirectory` blocks the message thread, and a host whose UI
    // thread is blocked is a host that can stop servicing audio callbacks on some platforms.
    const auto start = proteus.getBanksRoot().isDirectory()
                           ? proteus.getBanksRoot()
                           : juce::File::getSpecialLocation(juce::File::userHomeDirectory);

    fileChooser = std::make_unique<juce::FileChooser>(
        "Choose your banks folder (the one holding syx/ and exb/)", start);

    fileChooser->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& chooser) {
            const auto dir = chooser.getResult();
            if (dir.isDirectory()) proteus.setBanksRoot(dir);
        });
}

int ProteusEmuEditor::playheadStepFromTransport() const
{
    auto& tele = proteus.getTelemetry();
    if (!tele.transportRunning.load(std::memory_order_relaxed)) return -1;

    const auto& pattern = proteus.getEditPattern();
    if (pattern.length == 0) return -1;

    // Walk the pattern's own step durations to find where the transport is. Skip consumes no time,
    // so it is passed over; every other step occupies DUR ticks times its repeat count.
    std::int32_t total = 0;
    for (int i = 0; i < pattern.length; ++i) {
        const auto& s = pattern.steps[static_cast<std::size_t>(i)];
        if (s.key == kArpKeySkip) continue;
        const auto dur = kArpDurationTicks[juce::jlimit<std::size_t>(0, kArpDurMax, s.dur)];
        total += dur * juce::jmax(1, static_cast<int>(s.rpt));
    }
    if (total <= 0) return -1;

    const double ppq = tele.ppqPosition.load(std::memory_order_relaxed);
    const auto ticks = static_cast<std::int32_t>(ppq * kArpPPQN);
    auto position = ticks % total;
    if (position < 0) position += total;

    std::int32_t cursor = 0;
    for (int i = 0; i < pattern.length; ++i) {
        const auto& s = pattern.steps[static_cast<std::size_t>(i)];
        if (s.key == kArpKeySkip) continue;
        const auto dur = kArpDurationTicks[juce::jlimit<std::size_t>(0, kArpDurMax, s.dur)]
                       * juce::jmax(1, static_cast<int>(s.rpt));
        if (position < cursor + dur) return i;
        cursor += dur;
    }
    return -1;
}

bool ProteusEmuEditor::keyPressed(const juce::KeyPress& key)
{
    // JUCE's MidiKeyboardComponent maps the note row (A W S E D F T G Y H U J K) and binds
    // NOTHING to shift the octave -- the comment beside `setKeyPressBaseOctave` used to claim two
    // buttons did it and there were no such buttons. An unmapped key returns false from the
    // keyboard and arrives here, which is where Z and X get their meaning.
    const auto c = juce::CharacterFunctions::toLowerCase(key.getTextCharacter());
    if (c != 'z' && c != 'x') return false;

    // Clamped to the keyboard's own available range, 24..96: base octave N puts the row's first
    // key at N*12 and its last at N*12+12, so 2..7 is every octave the player can actually reach.
    const int next = juce::jlimit(2, 7, keyboardBaseOctave + (c == 'x' ? 1 : -1));
    if (next != keyboardBaseOctave) {
        keyboardBaseOctave = next;
        keyboard.setKeyPressBaseOctave(next);
        // Scroll the drawn keys to follow. Without this the octave moves and nothing on screen
        // says so, which reads as the key having done nothing -- the original complaint.
        keyboard.setLowestVisibleKey(next * 12);
    }
    return true;
}

void ProteusEmuEditor::timerCallback()
{
    auto& tele = proteus.getTelemetry();

    meter.push(tele.peakLeft.load(std::memory_order_relaxed),
               tele.peakRight.load(std::memory_order_relaxed));

    const int voices = tele.activeVoices.load(std::memory_order_relaxed);
    const int limit = tele.voiceLimit.load(std::memory_order_relaxed);
    voiceReadout.setText(juce::String(voices) + " / " + juce::String(limit) + " voices",
                         juce::dontSendNotification);

    // THE ARP BUTTON HAS TO FOLLOW THE ARP, NOT JUST SET IT.
    //
    // `setToggleState` ran once in the constructor and nothing ever moved it again, while
    // `applyPresetArp` calls `setArpEnabled(...)` on EVERY preset change. Select a patch whose
    // stored arpeggiator is off and the arp went off with the button still lit, so every control
    // on the Arp page stopped doing anything while the instrument said the arp was on. That is
    // what "the arp master settings don't do anything" was.
    const bool arpOn = proteus.isArpEnabled();
    if (arpOn != arpToggle.getToggleState())
        arpToggle.setToggleState(arpOn, juce::dontSendNotification);

    const int step = playheadStepFromTransport();
    synthPage.setPlayheadStep(step);
    arpPage.setPlayheadStep(step);

    if (currentPage == 0) synthPage.updateTelemetry();

    // ONE ATOMIC READ PER TICK, not a copy of the library.
    //
    // This used to call getPresetTree() every tick and compare a string stamp built from the
    // result. getPresetTree() takes `pathLock` and deep-copies the whole tree -- 7,331 presets of
    // std::string across 70 categories -- and the loader thread holds the same lock while it
    // builds. At 40 Hz that is the message thread spending its time copying a tree nobody asked
    // for, and blocking on the loader whenever a bank is loading. THAT is why expanding a ROM or
    // a category needed several clicks to take: the clicks were landing on a stalled message
    // thread. The processor now counts its own publications and we copy only when the count moves.
    {
        const std::uint64_t treeV = proteus.getPresetTreeVersion();
        if (treeV != loadedTreeVersion) {
            loadedTreeVersion = treeV;
            presetPanel.setTree(proteus.getPresetTree());
        }
        const std::uint64_t romsV = proteus.getRomsVersion();
        if (romsV != loadedRomsVersion) {
            loadedRomsVersion = romsV;
            presetPanel.setRoms(proteus.getRoms(), proteus.getLoadedRomPath());
            // A bank that has just landed published a preset to all sixteen parts, so the part
            // line is stale until the name is looked up again.
            chosenPresetName = presetNameFor(proteus.partPresetIndex(selectedPart));
        }
    }

    // The selected part's channel is an automatable parameter and can move without this editor.
    refreshPartChannelLabel();

    const auto message = proteus.getLoadMessage();
    if (statusLine.getText() != message) {
        statusLine.setText(message.isEmpty() ? "No bank loaded" : message,
                           juce::dontSendNotification);
    }
    if (proteus.getArpLibrary().isScanning()) arpPage.repaint();
}

void ProteusEmuEditor::applyScale()
{
    uiScale = t::scaleFor(getWidth());
    lookAndFeel.setUiScale(uiScale);

    pageTabs.setUiScale(uiScale);
    meter.setUiScale(uiScale);
    if (masterVolume) masterVolume->setUiScale(uiScale);
    if (patchVolume) patchVolume->setUiScale(uiScale);
    performance.setUiScale(uiScale);
    synthPage.setUiScale(uiScale);
    arpPage.setUiScale(uiScale);

    patternName.setFont(t::valueFont(t::fontSize(15.0f, uiScale, 12.0f), true));
    statusLine.setFont(t::uiFont(t::fontSize(10.5f, uiScale, 9.0f)));
    partChannel.setFont(t::uiFont(t::fontSize(10.5f, uiScale, 9.0f)));
    voiceReadout.setFont(t::valueFont(t::fontSize(10.5f, uiScale, 9.0f)));
}

void ProteusEmuEditor::paint(juce::Graphics& g)
{
    g.fillAll(t::ground);

    if (topBarArea.isEmpty()) return;
    t::drawPanel(g, topBarArea.toFloat().reduced(0.5f));

    // The product name, drawn rather than set as a label so it can carry the accent mark. Nothing
    // here imitates anyone else's artwork: it is a word and a dot.
    auto r = topBarArea.reduced(juce::roundToInt(10.0f * uiScale), 0);
    const int nameW = juce::roundToInt(118.0f * uiScale);
    auto brand = r.removeFromLeft(nameW);

    g.setColour(t::accent);
    g.fillEllipse(juce::Rectangle<float>(6.0f * uiScale, 6.0f * uiScale)
                      .withCentre({ static_cast<float>(brand.getX()) + 3.0f * uiScale,
                                    static_cast<float>(brand.getCentreY()) - 5.0f * uiScale }));

    g.setColour(t::text);
    g.setFont(t::uiFont(t::fontSize(15.0f, uiScale, 12.0f), true));
    g.drawText("PROTEUS EMU", brand.withTrimmedLeft(juce::roundToInt(11.0f * uiScale))
                                   .removeFromTop(brand.getHeight() / 2 + 4),
               juce::Justification::bottomLeft, false);

    g.setColour(t::textDim);
    g.setFont(t::uiFont(t::fontSize(9.0f, uiScale, 8.0f)));
    g.drawText("E-MU Proteus 2000 / XL-7 playback",
               brand.withTrimmedLeft(juce::roundToInt(11.0f * uiScale))
                   .removeFromBottom(brand.getHeight() / 2),
               juce::Justification::topLeft, false);
}

void ProteusEmuEditor::resized()
{
    applyScale();

    auto r = getLocalBounds().reduced(juce::roundToInt(8.0f * uiScale));
    const int gap = juce::jmax(3, juce::roundToInt(7.0f * uiScale));
    const bool compact = getWidth() < t::kCompactWidth;

    // Floor of 44, for the same reason the performance strip has one: the volume knobs, the page
    // tabs and the bank button all live here and all get used with the show running.
    //
    // 70 and not 54 on a full-size window, because a ParamKnob drops its caption below
    // kMinKnobSize + two text rows (see ParamKnob::resized) and 54 minus the bar's own 6px inset
    // top and bottom is 42 -- under it. Two unlabelled knobs side by side is worse than one: with
    // one you can guess, with two you cannot tell which is which. The compact height and the
    // floor are untouched, so the 800x480 Pi layout is as it was and sheds the captions there,
    // where the window simply has no room for them.
    topBarArea = r.removeFromTop(juce::jmax(44, juce::roundToInt((compact ? 46.0f : 70.0f) * uiScale)));
    r.removeFromTop(gap);

    {
        auto bar = topBarArea.reduced(juce::roundToInt(10.0f * uiScale),
                                      juce::roundToInt(6.0f * uiScale));
        bar.removeFromLeft(juce::roundToInt(118.0f * uiScale));  // brand, drawn in paint()
        bar.removeFromLeft(gap);

        pageTabs.setBounds(bar.removeFromLeft(juce::roundToInt(120.0f * uiScale)));
        bar.removeFromLeft(gap);

        if (masterVolume) {
            masterVolume->setBounds(bar.removeFromRight(juce::roundToInt(64.0f * uiScale)));
            bar.removeFromRight(juce::jmax(2, gap / 2));
        }
        if (patchVolume) {
            patchVolume->setBounds(bar.removeFromRight(juce::roundToInt(72.0f * uiScale)));
            bar.removeFromRight(gap);
        }
        meter.setBounds(bar.removeFromRight(juce::roundToInt(80.0f * uiScale))
                            .withSizeKeepingCentre(juce::roundToInt(80.0f * uiScale),
                                                   juce::roundToInt(10.0f * uiScale)));
        bar.removeFromRight(gap);
        voiceReadout.setBounds(bar.removeFromRight(juce::roundToInt(92.0f * uiScale)));
        bar.removeFromRight(gap);

        loadBankButton.setBounds(bar.removeFromLeft(juce::roundToInt(96.0f * uiScale))
                                     .withSizeKeepingCentre(juce::roundToInt(96.0f * uiScale),
                                                            juce::roundToInt(24.0f * uiScale)));
        bar.removeFromLeft(gap);
        arpToggle.setBounds(bar.removeFromLeft(juce::roundToInt(68.0f * uiScale))
                                .withSizeKeepingCentre(juce::roundToInt(68.0f * uiScale),
                                                       juce::roundToInt(24.0f * uiScale)));
        bar.removeFromLeft(gap);
        partSelector.setBounds(bar.removeFromLeft(juce::roundToInt(84.0f * uiScale))
                                   .withSizeKeepingCentre(juce::roundToInt(84.0f * uiScale),
                                                          juce::roundToInt(24.0f * uiScale)));
        bar.removeFromLeft(gap);
        modeSelector.setBounds(bar.removeFromLeft(juce::roundToInt(88.0f * uiScale))
                                   .withSizeKeepingCentre(juce::roundToInt(88.0f * uiScale),
                                                          juce::roundToInt(24.0f * uiScale)));
        bar.removeFromLeft(gap);

        // Pattern name over the load status. At the compact width the status line is dropped
        // rather than squeezed: a truncated message is worse than no message.
        if (compact) {
            patternName.setBounds(bar);
            statusLine.setBounds({});
            partChannel.setBounds({});
        } else {
            patternName.setBounds(bar.removeFromTop(bar.getHeight() / 2));
            // The part's channel takes the left third of the lower line, the load status the
            // rest. Both are secondary text; the part line is the one a player needs when a
            // key makes no sound.
            auto lower = bar;
            partChannel.setBounds(lower.removeFromLeft(
                juce::jmin(lower.getWidth() / 2, juce::roundToInt(250.0f * uiScale))));
            lower.removeFromLeft(gap);
            statusLine.setBounds(lower);
        }
    }

    // The keyboard gets a fixed strip at the bottom, across the whole width: it is the thing a
    // player reaches for and it should not move when pages change.
    keyboard.setBounds(r.removeFromBottom(juce::jmax(56, juce::roundToInt(72.0f * uiScale))));
    r.removeFromBottom(gap);

    // The macro knobs, directly above the keys and below both pages, so they are on screen
    // whichever page is showing.
    //
    // 104 AND NOT 90, WHICH IS WHAT MAKES THE KNOBS SAY WHAT THEY DO. `ParamKnob::resized` drops
    // its caption below kMinKnobSize + two text rows, and this strip spends a heading, a 7px
    // inset and a CC row before the knob gets anything: at 90 the cell came out at about 48
    // against the 56 it needs, so all six rendered as a bare arc over a number. Six unlabelled
    // knobs is not a macro row -- it is six knobs nobody can tell apart, which is exactly how
    // this was found. The compact height and the floor are untouched, so the 800x480 Pi layout
    // still sheds the captions, where there genuinely is no room for them.
    performance.setBounds(r.removeFromBottom(
        juce::jmax(72, juce::roundToInt((compact ? 74.0f : 104.0f) * uiScale))));
    r.removeFromBottom(gap);

    // The picker takes a column on the left at a usable width, and is hidden entirely at the
    // compact width rather than squeezed into something unreadable.
    if (compact) {
        presetPanel.setVisible(false);
    } else {
        presetPanel.setVisible(true);
        presetPanel.setUiScale(uiScale);
        presetPanel.setBounds(r.removeFromLeft(juce::roundToInt(248.0f * uiScale)));
        r.removeFromLeft(gap);
    }

    synthPage.setBounds(r);
    arpPage.setBounds(r);
}

void ProteusEmuEditor::mouseDown(const juce::MouseEvent& e)
{
    if (!keyboard.isShowing()) return;
    // Typing a preset name must not be interrupted by the keys grabbing focus back.
    if (auto* ed = dynamic_cast<juce::TextEditor*>(e.eventComponent)) {
        juce::ignoreUnused(ed);
        return;
    }
    if (!keyboard.hasKeyboardFocus(true)) keyboard.grabKeyboardFocus();
}

void ProteusEmuEditor::KeyForwarder::handleNoteOn(juce::MidiKeyboardState*, int, int note,
                                                  float vel)
{
    proc.pushKeyEvent(0x90, note, juce::roundToInt(juce::jlimit(0.0f, 1.0f, vel) * 127.0f));
}

void ProteusEmuEditor::KeyForwarder::handleNoteOff(juce::MidiKeyboardState*, int, int note, float)
{
    proc.pushKeyEvent(0x80, note, 0);
}

}  // namespace proteus::ui
