#include "PresetTreePanel.h"

#include <algorithm>

namespace proteus::ui {
namespace {

/// One preset. A leaf: picking it is the whole point of the panel.
class PresetItem : public juce::TreeViewItem {
public:
    PresetItem(juce::String text, int presetIndex, const std::function<void(int)>* chosen)
        : label(std::move(text)), index(presetIndex), callback(chosen) {}

    bool mightContainSubItems() override { return false; }
    int  getItemHeight() const override  { return 22; }

    void paintItem(juce::Graphics& g, int width, int height) override
    {
        if (isSelected()) {
            g.setColour(juce::Colours::white.withAlpha(0.12f));
            g.fillRect(0, 0, width, height);
        }
        g.setColour(juce::Colours::white.withAlpha(isSelected() ? 0.95f : 0.75f));
        g.drawFittedText(label, 4, 0, width - 8, height, juce::Justification::centredLeft, 1);
    }

    // itemClicked, not itemSelectionChanged: selection also fires when the tree is rebuilt or
    // when the keyboard moves through it, and loading a preset is not something to do by accident
    // while someone arrows past it.
    void itemClicked(const juce::MouseEvent&) override
    {
        if (callback != nullptr && *callback) (*callback)(index);
    }

    juce::String getUniqueName() const override { return "p" + juce::String(index); }

private:
    juce::String             label;
    int                      index{ 0 };
    const std::function<void(int)>* callback{ nullptr };
};

/// A row that opens. JUCE draws its arrow for a light background, which on this one cannot be seen.
class FolderItem : public juce::TreeViewItem {
public:
    void paintOpenCloseButton(juce::Graphics& g, const juce::Rectangle<float>& area, juce::Colour,
                              bool isMouseOver) override
    {
        juce::Path p;
        p.addTriangle(0.0f, 0.0f, 1.0f, isOpen() ? 0.0f : 0.5f, isOpen() ? 0.5f : 0.0f, 1.0f);
        g.setColour(juce::Colours::white.withAlpha(isMouseOver ? 0.9f : 0.55f));
        g.fillPath(p, p.getTransformToScaleToFit(area.withSizeKeepingCentre(8.0f, 8.0f), true));
    }

    // ONE CLICK ANYWHERE ON THE ROW. The second click of a double is the same wish and not its opposite.
    void itemClicked(const juce::MouseEvent& e) override
    {
        if (e.getNumberOfClicks() == 1) setOpen(!isOpen());
    }
    void itemDoubleClicked(const juce::MouseEvent&) override {}
};

/// One category, holding its presets.
class CategoryItem : public FolderItem {
public:
    CategoryItem(const proteus::PresetTree::Category& cat, const juce::String& filter,
                 const std::function<void(int)>* chosen)
        : name(cat.name)
    {
        for (const auto& p : cat.presets) {
            const juce::String text = juce::String::fromUTF8(p.name.c_str());
            if (filter.isNotEmpty() && !text.containsIgnoreCase(filter)) continue;
            addSubItem(new PresetItem(text, p.index, chosen));
        }
        shown = getNumSubItems();
    }

    bool mightContainSubItems() override { return shown > 0; }
    int  getItemHeight() const override  { return 24; }

    void paintItem(juce::Graphics& g, int width, int height) override
    {
        g.setColour(juce::Colours::white.withAlpha(0.92f));
        g.setFont(juce::Font(juce::FontOptions{}).boldened());
        g.drawFittedText(name + "   (" + juce::String(shown) + ")",
                         4, 0, width - 8, height, juce::Justification::centredLeft, 1);
    }

    juce::String getUniqueName() const override { return "c" + name; }

    int shownCount() const { return shown; }

private:
    juce::String name;
    int          shown{ 0 };
};

/// One ROM, loaded or not: every one of them holds its presets, read from the file without loading it.
/// OPENING IT CHANGES NOTHING ANYONE CAN HEAR. Loading used to be how you looked inside, so a look meant
/// a wait and the sound under your hands being swapped. Now only choosing a preset loads its ROM.
class RomItem : public FolderItem {
public:
    RomItem(const proteus::RomEntry& rom, const juce::String& filter,
            const std::function<void(juce::String, int)>* chosen)
        : name(juce::String::fromUTF8(rom.name.c_str())),
          path(juce::String::fromUTF8(rom.path.c_str())), readable(rom.tree != nullptr)
    {
        pick = [this, chosen](int index) { if (chosen != nullptr && *chosen) (*chosen)(path, index); };
        if (rom.tree == nullptr) return;
        for (const auto& cat : rom.tree->categories) {
            auto item = std::make_unique<CategoryItem>(cat, filter, &pick);
            // A category with nothing left after filtering is noise, not information.
            if (item->shownCount() == 0) continue;
            shown += item->shownCount();
            addSubItem(item.release());
        }
    }

    bool mightContainSubItems() override { return getNumSubItems() > 0; }
    int  getItemHeight() const override  { return 26; }

    void setState(const juce::String& loadedPath, const juce::String& loadingPath)
    {
        const bool isLoaded = path == loadedPath, isLoading = path == loadingPath;
        if (isLoaded == loaded && isLoading == loading) return;
        loaded  = isLoaded;
        loading = isLoading;
        repaintItem();
    }

    void paintItem(juce::Graphics& g, int width, int height) override
    {
        g.setColour(juce::Colours::white.withAlpha(loaded || loading ? 1.0f : 0.7f));
        g.setFont(juce::Font(juce::FontOptions{}).boldened());
        const juce::String note = !readable ? "   (cannot be read)" : loading ? "   loading..."
                                : loaded ? "   (playing)" : juce::String();
        g.drawFittedText(name + note, 4, 0, width - 8, height, juce::Justification::centredLeft, 1);
    }

    juce::String getUniqueName() const override { return "r" + path; }
    int shownCount() const { return shown; }
    int categoryCount() const { return getNumSubItems(); }

private:
    juce::String name, path;
    bool         readable{ false }, loaded{ false }, loading{ false };
    int          shown{ 0 };
    std::function<void(int)> pick;
};

/// The invisible root: every ROM hangs off it.
class BankItem : public juce::TreeViewItem {
public:
    BankItem(const std::vector<proteus::RomEntry>& roms, const juce::String& filter,
             const std::function<void(juce::String, int)>* chosen)
    {
        for (const auto& r : roms) {
            auto item = std::make_unique<RomItem>(r, filter, chosen);
            if (filter.isNotEmpty() && item->shownCount() == 0) continue;
            addSubItem(item.release());
        }
    }

    bool mightContainSubItems() override { return getNumSubItems() > 0; }
};

}  // namespace

PresetTreePanel::PresetTreePanel()
{
    tree.setDefaultOpenness(false);
    tree.setRootItemVisible(false);
    tree.setMultiSelectEnabled(false);
    tree.setColour(juce::TreeView::backgroundColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(tree);

    search.setTextToShowWhenEmpty("search presets", juce::Colours::white.withAlpha(0.35f));
    search.onTextChange = [this] { setFilter(search.getText()); };
    addAndMakeVisible(search);

    summary.setJustificationType(juce::Justification::centredLeft);
    summary.setColour(juce::Label::textColourId, juce::Colours::white.withAlpha(0.55f));
    addAndMakeVisible(summary);

    rebuild();
}

PresetTreePanel::~PresetTreePanel()
{
    // The TreeView must not outlive its root item.
    tree.setRootItem(nullptr);
}

void PresetTreePanel::setRoms(const std::vector<proteus::RomEntry>& newRoms,
                              const juce::String& loadedPath, const juce::String& loadingPath)
{
    const bool sameList = std::equal(roms.begin(), roms.end(), newRoms.begin(), newRoms.end(),
                                     [](const auto& a, const auto& b) { return a.path == b.path && a.tree == b.tree; });
    const bool newlyLoaded = loadedPath != loadedRom;
    loadedRom  = loadedPath;
    loadingRom = loadingPath;
    if (!sameList) {
        roms = newRoms;
        rebuild();
    }
    showState();

    // The one that is playing when the window first opens is the one worth having open. After that,
    // what is open is the player's business.
    if (newlyLoaded && !openedFirst)
        for (int i = 0; i < root->getNumSubItems(); ++i)
            if (auto* item = root->getSubItem(i); item->getUniqueName() == "r" + loadedRom) {
                item->setOpen(true);
                openedFirst = true;
            }
}

void PresetTreePanel::showState()
{
    for (int i = 0; i < root->getNumSubItems(); ++i)
        static_cast<RomItem*>(root->getSubItem(i))->setState(loadedRom, loadingRom);
}

void PresetTreePanel::setFilter(const juce::String& text)
{
    if (filter == text) return;
    // What was open before a search is open again after it.
    if (filter.isEmpty()) beforeSearch = tree.getOpennessState(true);
    filter = text;
    rebuild();
    showState();
    if (filter.isEmpty() && beforeSearch != nullptr) tree.restoreOpennessState(*beforeSearch, false);
}

void PresetTreePanel::setUiScale(float scale)
{
    uiScale = scale;
    resized();
}

void PresetTreePanel::rebuild()
{
    // Only when the list itself or the search changes. What is loaded or loading is drawn by `showState`
    // on the items that are there, so a load never moves the list under the mouse.
    std::unique_ptr<juce::XmlElement> openness;
    if (root != nullptr && filter.isEmpty()) openness = tree.getOpennessState(true);

    tree.setRootItem(nullptr);
    root = std::make_unique<BankItem>(roms, filter, &onPresetChosen);
    tree.setRootItem(root.get());
    if (openness != nullptr) tree.restoreOpennessState(*openness, true);

    int shown = 0;
    for (int i = 0; i < root->getNumSubItems(); ++i) {
        auto* rom = static_cast<RomItem*>(root->getSubItem(i));
        shown += rom->shownCount();
        // With a search running the player is looking for a name, not browsing, so matches are on show.
        if (filter.isNotEmpty()) {
            rom->setOpen(true);
            for (int c = 0; c < rom->getNumSubItems(); ++c) rom->getSubItem(c)->setOpen(true);
        }
    }

    if (roms.empty())
        summary.setText("No bank loaded", juce::dontSendNotification);
    else
        summary.setText(juce::String(static_cast<int>(roms.size())) + " ROMs, " + juce::String(shown)
                            + (filter.isNotEmpty() ? " matches" : " presets"),
                        juce::dontSendNotification);
}

void PresetTreePanel::resized()
{
    auto r = getLocalBounds().reduced(juce::roundToInt(6.0f * uiScale));
    const int row = juce::roundToInt(26.0f * uiScale);
    search.setBounds(r.removeFromTop(row));
    r.removeFromTop(juce::roundToInt(4.0f * uiScale));
    summary.setBounds(r.removeFromBottom(row));
    tree.setBounds(r);
}

void PresetTreePanel::paint(juce::Graphics& g)
{
    g.setColour(juce::Colours::black.withAlpha(0.25f));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 4.0f * uiScale);
}

}  // namespace proteus::ui
