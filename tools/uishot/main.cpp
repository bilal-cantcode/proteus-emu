// Renders the plugin editor to PNG files at given sizes.
//
// `docs/definition-of-done.md` requires every user-visible change to be screenshotted at 1x and at
// the small size. Doing that by hand means dragging a window to approximately the right size and
// hoping, which is not reproducible and tends to drift. This renders exactly 800x480 and exactly
// the Retina size, every time, so two screenshots taken a month apart are comparable.
//
// A dev tool. It is not shipped and nothing in src/plugin depends on it.
//
//   uishot <output-dir> [banks-root] [WxH ...]

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdlib>

#include "PluginEditor.h"
#include "PluginProcessor.h"

namespace {

/// Renders one size and writes `<name>.png`.
bool shoot(proteus::ui::ProteusEmuProcessor& processor, const juce::File& outDir,
           const juce::String& name, int width, int height, float pixelScale)
{
    std::unique_ptr<juce::AudioProcessorEditor> editor{ processor.createEditor() };
    if (editor == nullptr) return false;

    editor->setSize(width, height);

    // Let the editor's timer tick and any async update land before capturing: the pattern browser
    // fills in from a background scan, and a screenshot taken too early shows an empty list and
    // misrepresents the thing being reviewed.
    for (int i = 0; i < 40; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(25);

    const auto image = editor->createComponentSnapshot(editor->getLocalBounds(), false, pixelScale);
    if (!image.isValid()) return false;

    const auto file = outDir.getChildFile(name + ".png");
    file.deleteFile();

    juce::FileOutputStream stream{ file };
    if (!stream.openedOk()) return false;

    juce::PNGImageFormat png;
    if (!png.writeImageToStream(image, stream)) return false;

    juce::Logger::writeToLog(file.getFullPathName() + "  " + juce::String(image.getWidth()) + "x"
                             + juce::String(image.getHeight()));
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;

    if (argc < 2) {
        std::fprintf(stderr, "usage: uishot <output-dir> [banks-root] [WxH ...]\n");
        return 2;
    }

    const juce::File outDir{ juce::String(argv[1]) };
    outDir.createDirectory();

    proteus::ui::ProteusEmuProcessor processor;
    processor.prepareToPlay(48000.0, 512);

    // Load the player's banks if a path was given, so the pattern browser in the screenshot shows
    // real patterns with real derived facets rather than an empty list.
    if (argc > 2) {
        const juce::File banks{ juce::String(argv[2]) };
        if (banks.isDirectory()) {
            processor.setBanksRoot(banks);
            // The scan runs on a background thread; wait for it, but with a bound, because a tool
            // that hangs forever on a missing disk is worse than one that reports an empty index.
            const auto deadline = juce::Time::getMillisecondCounter() + 60000;
            while (processor.getArpLibrary().isScanning()
                   && juce::Time::getMillisecondCounter() < deadline)
                juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
            juce::Logger::writeToLog("banks: " + processor.getLoadMessage());
        }
    }

    // A bank named by PROTEUS_BANK loads on its own thread. Wait for it, or the page is photographed
    // with nothing on it.
    if (const char* bank = std::getenv("PROTEUS_BANK"); bank != nullptr && *bank != 0) {
        const auto deadline = juce::Time::getMillisecondCounter() + 60000;
        while (!processor.getLoadMessage().contains(", preset ")
               && juce::Time::getMillisecondCounter() < deadline)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    }

    struct Shot { juce::String name; int page, w, h; float scale; };
    std::vector<Shot> shots;

    for (int i = 3; i < argc; ++i) {
        const juce::String arg{ argv[i] };
        const auto x = arg.indexOfIgnoreCase("x");
        if (x <= 0) continue;
        shots.push_back({ "ui-" + arg, 0, arg.substring(0, x).getIntValue(),
                          arg.substring(x + 1).getIntValue(), 1.0f });
    }

    if (shots.empty()) {
        // Both pages, at the two sizes the definition of done asks for: the small screen the
        // plugin must stay operable on, and the same layout at Retina density.
        const int w = proteus::ui::theme::kDefaultWidth;
        const int h = proteus::ui::theme::kDefaultHeight;
        shots.push_back({ "synth-800x480", 0, 800, 480, 1.0f });
        shots.push_back({ "synth-retina",  0, w, h, 2.0f });
        shots.push_back({ "arp-800x480",   1, 800, 480, 1.0f });
        shots.push_back({ "arp-retina",    1, w, h, 2.0f });
    }

    bool ok = true;
    for (const auto& s : shots) {
        // The page is view state, not a parameter, so it is set on the processor and the editor
        // picks it up when it is constructed. That is the same path a reopened session takes.
        processor.getViewState().setProperty("page", s.page, nullptr);
        // WHICH PART the window opens on, the same way: view state, read by the editor when it
        // is constructed. Settable because the sixteen parts do not all look alike -- only part 1
        // has the deep-edit pages (kDeepEditParts), so parts 2-16 open with the sound-design
        // block insensitive and a line saying whose knobs those are. That state has to be
        // screenshotable or it cannot be reviewed.
        //
        //   PROTEUS_UISHOT_PART=7 uishot out/
        if (const char* part = std::getenv("PROTEUS_UISHOT_PART"); part != nullptr && *part != 0)
            processor.getViewState().setProperty(
                "part", juce::jlimit(1, proteus::params::kNumParts, std::atoi(part)), nullptr);
        // PROTEUS_UISHOT_LAYER=2 opens on a layer tab other than the first.
        if (const char* layer = std::getenv("PROTEUS_UISHOT_LAYER"); layer != nullptr && *layer != 0)
            processor.getViewState().setProperty(
                "layer", juce::jlimit(1, proteus::params::kNumLayers, std::atoi(layer)) - 1, nullptr);
        ok = shoot(processor, outDir, s.name, s.w, s.h, s.scale) && ok;
    }

    return ok ? 0 : 1;
}
