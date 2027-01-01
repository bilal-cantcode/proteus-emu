#include "proteus/PresetTree.h"

#include "proteus/Bank.h"
#include "proteus/Chunk.h"
#include "proteus/Chunk.h"

#include <algorithm>
#include <cctype>
#include <map>

namespace proteus {
namespace {

/// Fold for GROUPING only. The same ROM writes "BEATS", "BEATs" and "Beats", and "Drum Kit"
/// beside "Drum kit"; those are one category typed three ways, not three categories. Trailing
/// and leading spaces occur too. Digits are kept, because "Bass 1".."Bass 5" really are five
/// groups in that ROM's own layout.
std::string foldKey(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (const char c : in) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            // collapse runs, drop leading
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

/// The `bas:` / `pad:` / `arp:` prefix, where there is one. Returned as written: the codes are
/// not documented anywhere, so expanding them would be invention presented to the player as fact.
std::string namePrefix(const std::string& name) {
    const std::size_t colon = name.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 4) return {};
    for (std::size_t i = 0; i < colon; ++i)
        if (std::isspace(static_cast<unsigned char>(name[i]))) return {};
    return name.substr(0, colon);
}

}  // namespace

std::size_t PresetTree::presetCount() const noexcept {
    std::size_t n = 0;
    for (const Category& c : categories) n += c.presets.size();
    return n;
}

namespace {

struct Named { std::string name, group; };

PresetTree group(std::string bankName, const std::vector<Named>& presets) {
    PresetTree tree;
    tree.bank = std::move(bankName);

    // Keyed by the folded name so spellings merge; the value remembers the first spelling seen,
    // which is what the player is shown.
    std::map<std::string, PresetTree::Category> byKey;
    for (std::size_t i = 0; i < presets.size(); ++i) {
        std::string display = presets[i].group;
        if (display.empty()) display = namePrefix(presets[i].name);
        if (display.empty()) display = kUncategorised;

        const std::string key = foldKey(display);
        auto it = byKey.find(key);
        if (it == byKey.end())
            it = byKey.emplace(key, PresetTree::Category{ display, {} }).first;
        it->second.presets.push_back(
            PresetTree::Entry{ presets[i].name, static_cast<std::uint16_t>(i) });
    }

    tree.categories.reserve(byKey.size());
    for (auto& [key, cat] : byKey) tree.categories.push_back(std::move(cat));

    // Alphabetical, with the catch-all last however the alphabet falls: a player scanning the
    // list wants the real categories together and the leftovers at the bottom.
    std::sort(tree.categories.begin(), tree.categories.end(),
              [](const PresetTree::Category& a, const PresetTree::Category& b) {
                  const bool au = a.name == kUncategorised, bu = b.name == kUncategorised;
                  if (au != bu) return bu;
                  return foldKey(a.name) < foldKey(b.name);
              });
    return tree;
}

}  // namespace

PresetTree buildPresetTree(const Bank& bank) {
    std::vector<Named> presets;
    presets.reserve(bank.presets().size());
    for (const Bank::Preset& p : bank.presets()) presets.push_back({ p.name, p.groupName });
    return group(bank.name(), presets);
}

bool readPresetTree(const std::string& exbPath, PresetTree& out) {
    out = PresetTree{};
    MappedFile file;
    std::string error;
    if (file.open(exbPath, error) != MappedFile::Status::Ok) return false;
    const ByteView view = file.view();
    Container container;
    if (!readContainer(view, exbPath, container, error)) return false;

    std::vector<Named> presets;
    for (const TocEntry& entry : container.toc) {
        if (entry.tag != tags::E5P1) continue;
        Named named{ entry.name, {} };
        Chunk preset{};
        preset.tag    = entry.tag;
        preset.size   = entry.payloadSize + 2;
        preset.offset = entry.fileOffset;
        // The category is the second name in `Phdr`; see `readPresetParams`. The preset's own name is the
        // contents table's, as `Bank` has it.
        ChunkWalker walker(view, preset.body(), preset.end());
        Chunk child{};
        while (walker.next(child)) {
            if (child.tag != makeFourCC('P', 'h', 'd', 'r')) continue;
            std::string text;
            if (view.readName(child.payload() + 68, 32, text)) named.group = text;
            break;
        }
        presets.push_back(std::move(named));
    }
    out = group(Bank::stemFor(exbPath), presets);
    return true;
}

}  // namespace proteus
