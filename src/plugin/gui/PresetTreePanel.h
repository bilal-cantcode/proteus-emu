#pragma once

// The preset picker: ROM -> category -> preset, as a tree.
//
// A flat list is not usable here. One ROM carries up to 1,057 presets and the seventeen banks
// carry 7,331 between them, so "scroll until you find it" is the whole interaction. The grouping
// is the ROM's own: every preset record stores a category word, which `proteus::buildPresetTree`
// reads. See `proteus/PresetTree.h` for where those words come from and what happens for the six
// banks that set none.

#include "proteus/PresetTree.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace proteus::ui {

class PresetTreePanel : public juce::Component {
public:
    PresetTreePanel();
    ~PresetTreePanel() override;

    /// Every ROM there is, each with its presets, which one is playing and which is being loaded. Only a
    /// changed list rebuilds anything, so this may be called as often as the state moves.
    void setRoms(const std::vector<proteus::RomEntry>& roms, const juce::String& loadedPath,
                 const juce::String& loadingPath);

    /// Called with a ROM's .exb path and an index into its `Bank::presets()` when the player picks a
    /// preset, whether or not that ROM is loaded.
    std::function<void(juce::String, int)> onPresetChosen;

    /// Narrows the tree to presets whose name contains this text, case-insensitively. Empty shows
    /// everything. A player hunting "Rhodes" across 1,057 presets should not have to know which
    /// category someone filed it under.
    void setFilter(const juce::String& text);

    void resized() override;
    void paint(juce::Graphics&) override;

    void setUiScale(float scale);

private:
    void rebuild();
    void showState();

    std::vector<proteus::RomEntry>    roms;
    juce::String                      loadedRom, loadingRom, filter;
    std::unique_ptr<juce::XmlElement> beforeSearch;      ///< what was open when the search began
    bool                              openedFirst{ false };
    float               uiScale{ 1.0f };

    juce::TreeView                      tree;
    juce::TextEditor                    search;
    juce::Label                         summary;
    std::unique_ptr<juce::TreeViewItem> root;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PresetTreePanel)
};

}  // namespace proteus::ui
