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

/// The ROM. One root, named for the .exb that is loaded.
class BankItem : public juce::TreeViewItem {
public:
    BankItem(const proteus::PresetTree& tree, const juce::String& filter,
             std::function<void(int)>* chosen)
    {
        for (const auto& cat : tree.categories) {
            auto* item = new CategoryItem(cat, filter, chosen);
            // A category with nothing left after filtering is noise, not information.
            if (item->shownCount() == 0) { delete item; continue; }
            addSubItem(item);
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
    tree.setRootItem(nullptr);
    root = std::make_unique<BankItem>(model, filter, &onPresetChosen);
    tree.setRootItem(root.get());

    const int cats = root->getNumSubItems();
    int shown = 0;
    for (int i = 0; i < cats; ++i) shown += root->getSubItem(i)->getNumSubItems();

    if (model.categories.empty()) {
        summary.setText("No bank loaded", juce::dontSendNotification);
    } else {
        juce::String text = juce::String::fromUTF8(model.bank.c_str()) + " -- "
                          + juce::String(shown) + " of "
                          + juce::String(static_cast<int>(model.presetCount())) + " presets, "
                          + juce::String(cats) + " categories";
        summary.setText(text, juce::dontSendNotification);
    }

    // With a search running, open everything: the player is looking for a name, not browsing a
    // hierarchy, and a filtered tree that is still collapsed shows them nothing.
    for (int i = 0; i < cats; ++i) root->getSubItem(i)->setOpen(filter.isNotEmpty());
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
