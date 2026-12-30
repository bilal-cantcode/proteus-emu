#include "PresetTreePanel.h"

namespace proteus::ui {
namespace {

/// One preset. A leaf: picking it is the whole point of the panel.
class PresetItem : public juce::TreeViewItem {
public:
    PresetItem(juce::String text, int presetIndex, std::function<void(int)>* chosen)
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
    std::function<void(int)>* callback{ nullptr };
};

/// One category, holding its presets.
class CategoryItem : public juce::TreeViewItem {
public:
    CategoryItem(const proteus::PresetTree::Category& cat, const juce::String& filter,
                 std::function<void(int)>* chosen)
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

/// One ROM. The loaded one holds its categories; the rest are a click away from being loaded.
class RomItem : public juce::TreeViewItem {
public:
    RomItem(juce::String romName, juce::String romPath, bool isLoaded,
            const proteus::PresetTree& tree, const juce::String& filter,
            std::function<void(int)>* chosen, std::function<void(juce::String)>* romChosen)
        : name(std::move(romName)), path(std::move(romPath)), loaded(isLoaded),
          callback(romChosen)
    {
        if (!loaded) return;
        for (const auto& cat : tree.categories) {
            auto* item = new CategoryItem(cat, filter, chosen);
            // A category with nothing left after filtering is noise, not information.
            if (item->shownCount() == 0) { delete item; continue; }
            addSubItem(item);
        }
    }

    // An unloaded ROM shows a twisty too: it has presets, they are just not in memory yet, and a
    // row with no twisty reads as "this one is empty".
    bool mightContainSubItems() override { return loaded ? getNumSubItems() > 0 : true; }
    int  getItemHeight() const override  { return 26; }

    void paintItem(juce::Graphics& g, int width, int height) override
    {
        g.setColour(juce::Colours::white.withAlpha(loaded ? 1.0f : 0.55f));
        g.setFont(juce::Font(juce::FontOptions{}).boldened());
        g.drawFittedText(loaded ? name : name + "   (click to load)",
                         4, 0, width - 8, height, juce::Justification::centredLeft, 1);
    }

    void itemClicked(const juce::MouseEvent&) override
    {
        if (!loaded && callback != nullptr && *callback) (*callback)(path);
    }

    // Opening an unloaded ROM is the same intent as clicking it: the player wants to see inside.
    void itemOpennessChanged(bool isNowOpen) override
    {
        if (isNowOpen && !loaded && callback != nullptr && *callback) (*callback)(path);
    }

    juce::String getUniqueName() const override { return "r" + path; }

private:
    juce::String name, path;
    bool         loaded{ false };
    std::function<void(juce::String)>* callback{ nullptr };
};

/// The invisible root: every ROM hangs off it.
class BankItem : public juce::TreeViewItem {
public:
    BankItem(const proteus::PresetTree& tree, const std::vector<proteus::RomEntry>& roms,
             const juce::String& loadedRom, const juce::String& filter,
             std::function<void(int)>* chosen, std::function<void(juce::String)>* romChosen)
    {
        if (roms.empty()) {
            // No folder scanned yet: show the one bank that is loaded rather than nothing.
            addSubItem(new RomItem(juce::String::fromUTF8(tree.bank.c_str()), {}, true,
                                   tree, filter, chosen, romChosen));
            return;
        }
        for (const auto& r : roms) {
            const juce::String path = juce::String::fromUTF8(r.path.c_str());
            addSubItem(new RomItem(juce::String::fromUTF8(r.name.c_str()), path,
                                   path == loadedRom, tree, filter, chosen, romChosen));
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

void PresetTreePanel::setTree(const proteus::PresetTree& newTree)
{
    model = newTree;
    rebuild();
}

void PresetTreePanel::setRoms(const std::vector<proteus::RomEntry>& newRoms,
                              const juce::String& loadedPath)
{
    roms      = newRoms;
    loadedRom = loadedPath;
    rebuild();
}

void PresetTreePanel::setFilter(const juce::String& text)
{
    if (filter == text) return;
    filter = text;
    rebuild();
}

void PresetTreePanel::setUiScale(float scale)
{
    uiScale = scale;
    resized();
}

void PresetTreePanel::rebuild()
{
    // WHAT THE PLAYER OPENED SURVIVES A REBUILD.
    //
    // Every rebuild throws the item tree away and builds a new one, so without this the ROMs and
    // categories the player had expanded all slammed shut again -- and a rebuild happens on every
    // bank load and every ROM scan. Clicking a ROM to load it rebuilt the tree and closed it, so
    // the click looked like it had done nothing and the player clicked again. JUCE keys openness
    // off `getUniqueName`, which every item here implements, so a save and restore around the
    // swap is all it takes.
    std::unique_ptr<juce::XmlElement> openness;
    if (root != nullptr) openness = tree.getOpennessState(false);

    tree.setRootItem(nullptr);
    root = std::make_unique<BankItem>(model, roms, loadedRom, filter,
                                      &onPresetChosen, &onRomChosen);
    tree.setRootItem(root.get());

    if (openness != nullptr) tree.restoreOpennessState(*openness, false);

    juce::TreeViewItem* live = nullptr;
    for (int i = 0; i < root->getNumSubItems(); ++i) {
        auto* item = root->getSubItem(i);
        if (item->getNumSubItems() > 0) live = item;
    }
    // The loaded ROM is the one worth opening -- but only when the loaded ROM has CHANGED.
    // Forcing it open on every rebuild means a player who collapses it watches it reopen itself.
    const bool romChanged = loadedRom != opennessRom;
    if (live != nullptr && romChanged) live->setOpen(true);
    opennessRom = loadedRom;

    const int cats = live != nullptr ? live->getNumSubItems() : 0;
    int shown = 0;
    for (int i = 0; i < cats; ++i) shown += live->getSubItem(i)->getNumSubItems();

    if (model.categories.empty()) {
        summary.setText("No bank loaded", juce::dontSendNotification);
    } else {
        juce::String text = juce::String(static_cast<int>(roms.size())) + " ROMs | "
                          + juce::String::fromUTF8(model.bank.c_str()) + " -- "
                          + juce::String(shown) + " of "
                          + juce::String(static_cast<int>(model.presetCount())) + " presets, "
                          + juce::String(cats) + " categories";
        summary.setText(text, juce::dontSendNotification);
    }

    // With a search running, open everything: the player is looking for a name, not browsing a
    // hierarchy, and a filtered tree that is still collapsed shows them nothing. Only when the
    // search itself changed, though -- this used to run on every rebuild and shut every category
    // the player had opened by hand.
    if (live != nullptr && (!opennessForced || filter != opennessFilter || romChanged)) {
        for (int i = 0; i < cats; ++i) live->getSubItem(i)->setOpen(filter.isNotEmpty());
        opennessFilter = filter;
        opennessForced = true;
    }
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
