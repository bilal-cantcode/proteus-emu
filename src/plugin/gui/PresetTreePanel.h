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

    /// Replaces the whole tree. Called when a bank finishes loading, not per repaint.
    void setTree(const proteus::PresetTree& tree);

    /// The ROMs that can be loaded, and which one is loaded now. The top level of the tree:
    /// `banks/exb/` holds seventeen and the plugin loads one at a time, so without this the
    /// picker can only ever show whichever one a folder walk picked.
    void setRoms(const std::vector<proteus::RomEntry>& roms, const juce::String& loadedPath);

    /// Called with a ROM's .exb path when the player picks one that is not loaded.
    std::function<void(juce::String)> onRomChosen;

    /// Called with a preset's index into `Bank::presets()` when the player picks one.
    std::function<void(int)> onPresetChosen;

    /// Narrows the tree to presets whose name contains this text, case-insensitively. Empty shows
    /// everything. A player hunting "Rhodes" across 1,057 presets should not have to know which
    /// category someone filed it under.
    void setFilter(const juce::String& text);

    void resized() override;
    void paint(juce::Graphics&) override;

    void setUiScale(float scale);

private:
    void rebuild();

    proteus::PresetTree            model;
    std::vector<proteus::RomEntry> roms;
    juce::String                   loadedRom;
    juce::String        filter;
    /// The filter as of the last time openness was forced, and whether that has happened yet.
    /// Compared so a rebuild that did not change the search leaves the player's expansions alone.
    juce::String        opennessFilter;
    bool                opennessForced{ false };
    /// The ROM that was loaded when openness was last forced, so switching ROM opens the new one
    /// and nothing else does. Starts at a byte no file path can hold, so the first build counts
    /// as a change even before any ROM is loaded.
    juce::String        opennessRom{ "\x01" };
    float               uiScale{ 1.0f };

    juce::TreeView                      tree;
    juce::TextEditor                    search;
    juce::Label                         summary;
    std::unique_ptr<juce::TreeViewItem> root;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PresetTreePanel)
};

}  // namespace proteus::ui
