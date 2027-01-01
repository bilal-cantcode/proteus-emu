// proteus-hostrig — the headless host for docs/11-live-performance.md.
//
//   proteus_hostrig <command> [options]
//
// Commands
//   all            every check below, in order
//   rates          sample-rate and buffer-size changes, including mid-session (§3)
//   device         the interface disappearing and returning (§3)
//   state          save/restore, older schema versions, unknown fields, damaged state (§3, §5)
//   buses          the three output pairs against a host that under-provisions the buffer
//   fuzz           every parameter driven to random values while notes play (§3)
//   panic          MIDI panic and stuck notes (§3)
//   parts          sixteen parts: channel routing, Off, stacking, mute/solo/level/pan
//   partpresets    a different real patch on each of several parts (needs PROTEUS_RIG_BANK)
//   denormals      denormals flushed per block (§2)
//   cpu            worst-case CPU (§2, §5)
//   keywindow      one key plays one layer of a key map, not every layer at once
//   arptakeover    a key held when the arp switches on is released, not stranded
//   library        every preset makes a sound of its own (needs PROTEUS_RIG_BANK)
//   presetedits    every Synth page control changes its own layer and no other (needs PROTEUS_RIG_BANK)
//   sustain        the sustain pedal holds, lets go, and strands nothing
//   glide          a cord into Glide makes the second note slide (needs PROTEUS_RIG_BANK)
//   fingerprint    a hash of every sampled preset untouched, to compare two builds; not part of `all`
//   soak           the long run: note storms, preset changes, transport (§4, §5)
//   ui             nothing blocking the UI thread on IO (§3)
//   write-fixture  mint a state fixture for the current (or a given) schema version
//
// Options
//   --soak-seconds N     soak budget; the §5 gate is 14400 (4 hours)
//   --state-version N    the version a written fixture should claim; default: this build's
//   --fuzz-seed N        the parameter fuzzer's seed; printed with its verdict either way
//   --fuzz-rounds N      how many fuzz rounds to run
//   --fixtures <dir>     where older-version state fixtures live; default tests/golden/state
//   --out <file>         also write the results as JSON
//   --max-rss-growth-mb N
//   --max-cpu-drift-pct N
//
// Exit code is 0 when nothing FAILED. PENDING does not fail the run — it is printed, loudly,
// because the point of this rig is that an unmeasured thing cannot look measured.
#include "Checks.h"
#include "Rig.h"
#include "proteus/ParameterIds.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int usage()
{
    std::printf("usage: proteus_hostrig <all|rates|device|state|buses|fuzz|panic|denormals|cpu|"
                "parts|partpresets|keywindow|arptakeover|presetfilter|library|presetedits|sustain|glide|fingerprint|soak|ui|write-fixture> [options]\n"
                "       see the comment at the top of tools/hostrig/main.cpp\n");
    return 2;
}

/// The repository root, found by walking up from the executable until docs/11 is there. The rig
/// needs it for the state fixtures, and hard-coding a relative path breaks the moment somebody
/// runs it from a different directory — which in CI they will.
juce::File findRepoRoot()
{
    auto dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    for (int i = 0; i < 8; ++i) {
        if (dir.getChildFile("docs/11-live-performance.md").existsAsFile()) return dir;
        dir = dir.getParentDirectory();
    }
    auto cwd = juce::File::getCurrentWorkingDirectory();
    for (int i = 0; i < 8; ++i) {
        if (cwd.getChildFile("docs/11-live-performance.md").existsAsFile()) return cwd;
        cwd = cwd.getParentDirectory();
    }
    return juce::File{};
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) return usage();

    const std::string command = argv[1];

    proteus::rig::Options opt;
    juce::File jsonOut;
    juce::File fixtureOut;

    const auto repo = findRepoRoot();
    opt.fixtureDir = repo.getChildFile("tests/golden/state");

    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : std::string{}; };
        if      (a == "--soak-seconds")       opt.soakSeconds = std::stoi(next());
        else if (a == "--state-version")      opt.stateVersion = std::stoi(next());
        else if (a == "--fixtures")           opt.fixtureDir = juce::File(juce::String(next()));
        else if (a == "--out")                jsonOut = juce::File(juce::String(next()));
        else if (a == "--fixture-out")        fixtureOut = juce::File(juce::String(next()));
        else if (a == "--max-rss-growth-mb")  opt.maxRssGrowthMb = std::stod(next());
        else if (a == "--max-cpu-drift-pct")  opt.maxCpuDriftPct = std::stod(next());
        else if (a == "--fuzz-seed")          opt.fuzzSeed = static_cast<unsigned>(std::stoul(next()));
        else if (a == "--fuzz-rounds")        opt.fuzzRounds = std::stoi(next());
        else if (a == "--quick")              opt.quick = true;
        else if (a == "-h" || a == "--help")  return usage();
        else { std::printf("unknown argument: %s\n", a.c_str()); return usage(); }
    }

    // A console app still needs the message loop: the plugin's bank loader publishes its result
    // through it, and the editor's timer runs on it.
    const juce::ScopedJuceInitialiser_GUI juceInit;

    if (command == "write-fixture") {
        const int version = opt.stateVersion >= 0 ? opt.stateVersion : proteus::params::kStateVersion;
        auto file = fixtureOut != juce::File{}
                        ? fixtureOut
                        : opt.fixtureDir.getChildFile("state-v" + juce::String(version) + ".xml");
        if (!proteus::rig::writeStateFixture(file, version)) {
            std::printf("FAIL     could not write %s\n", file.getFullPathName().toRawUTF8());
            return 1;
        }
        std::printf("wrote    %s  (state version %d)\n", file.getFullPathName().toRawUTF8(), version);
        return 0;
    }

    // Every check that needs sound plays a synthetic bank. CLAUDE.md rule 1: nothing derived from
    // banks/ ever reaches this repository, so the rig generates its own corpus and deletes it on
    // the way out.
    auto scratch = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("proteus-hostrig-" + juce::String(juce::Random::getSystemRandom()
                                                                           .nextInt(1 << 30)));
    opt.corpusRoot = scratch;
    proteus::rig::SyntheticCorpus corpus{ scratch.getChildFile("main"), 2 };
    opt.bankDir = corpus.dir(0);

    // ...UNLESS a real bank is named. The synthetic corpus is what lets this rig run in CI with
    // no E-MU data in the repository, and that is right -- but it also means every check here
    // has only ever proved the plugin audible with a bank the rig built itself. "The plugin is
    // silent with a real .exb" was therefore a thing no check could catch. Point it at one:
    //
    //   PROTEUS_RIG_BANK="$HOME/.../banks/exb/Xtreme Lead-1" proteus_hostrig keyboard
    //
    // Never set in CI; nothing in the repository depends on it existing.
    if (const char* realBank = std::getenv("PROTEUS_RIG_BANK");
        realBank != nullptr && *realBank != '\0') {
        const juce::File f{ juce::String::fromUTF8(realBank) };
        if (f.exists()) {
            opt.bankDir = f;
            opt.realBank = true;
            std::printf(" bank override: %s\n", f.getFullPathName().toRawUTF8());
        } else {
            std::printf(" bank override IGNORED, no such path: %s\n", realBank);
        }
    }

    std::printf("================================================================================\n");
    std::printf(" proteus-hostrig: %s\n", command.c_str());
    std::printf(" %s, %s\n",
                proteus::rig::machineDescription().toRawUTF8(),
                juce::SystemStats::getOperatingSystemName().toRawUTF8());
    std::printf(" state schema version in this build: %d\n", proteus::params::kStateVersion);
    std::printf("================================================================================\n");

    proteus::rig::Report report;

    const bool all = (command == "all");
    bool ran = false;
    const auto want = [&](const char* name) {
        const bool yes = all || command == name;
        ran = ran || yes;
        return yes;
    };

    if (want("state"))     proteus::rig::checkStateRoundTrip(report, opt);
    if (want("buses"))     proteus::rig::checkBusLayouts(report, opt);
    if (want("fuzz"))      proteus::rig::checkParameterFuzz(report, opt);
    if (want("rates"))     proteus::rig::checkRatesAndBuffers(report, opt);
    if (want("device"))    proteus::rig::checkDeviceLoss(report, opt);
    if (want("panic"))     proteus::rig::checkPanic(report, opt);
    if (want("denormals")) proteus::rig::checkDenormals(report, opt);
    if (want("keyboard"))  proteus::rig::checkOnScreenKeyboard(report, opt);
    if (want("presets"))   proteus::rig::checkPresetSelection(report, opt);
    if (want("arp"))       proteus::rig::checkArp(report, opt);
    if (want("presetarp")) proteus::rig::checkPresetArp(report, opt);
    if (want("macros"))    proteus::rig::checkMacros(report, opt);
    if (want("arpenable")) proteus::rig::checkArpEnableFollowsPreset(report, opt);
    if (want("roms"))      proteus::rig::checkRomPicker(report, opt);
    if (want("romspeed"))  proteus::rig::checkRomSpeed(report, opt);
    if (want("presetparams")) proteus::rig::checkPresetParameters(report, opt);
    if (want("sweep"))     proteus::rig::checkPresetSweep(report, opt);
    if (want("parts"))     proteus::rig::checkMultitimbralParts(report, opt);
    if (want("partpresets")) proteus::rig::checkMultitimbralPresets(report, opt);
    if (want("keywindow")) proteus::rig::checkLayerKeyWindows(report, opt);
    if (want("arptakeover")) proteus::rig::checkArpTakeover(report, opt);
    if (want("presetfilter")) proteus::rig::checkPresetFilter(report, opt);
    if (want("library")) proteus::rig::checkLibrary(report, opt);
    if (want("presetedits")) proteus::rig::checkPresetEdits(report, opt);
    if (want("sustain")) proteus::rig::checkSustain(report, opt);
    if (want("glide"))   proteus::rig::checkGlide(report, opt);
    if (want("effects")) proteus::rig::checkEffects(report, opt);
    if (command == "romclicks") { ran = true; proteus::rig::checkRomClicks(report, opt); }
    if (command == "clips") { ran = true; proteus::rig::recordClips(report, opt); }
    if (command == "fingerprint") { ran = true; proteus::rig::checkFingerprint(report, opt); }
    if (want("cpu"))       proteus::rig::checkWorstCaseCpu(report, opt);
    if (want("ui"))        proteus::rig::checkUiNonBlocking(report, opt);
    if (want("soak"))      proteus::rig::checkSoak(report, opt);

    if (!ran) return usage();

    std::printf("--------------------------------------------------------------------------------\n");
    std::printf(" %d failing, %d not measured, %d checks in total\n",
                report.failures(), report.pendings(),
                static_cast<int>(report.results().size()));
    std::printf("--------------------------------------------------------------------------------\n");

    if (jsonOut != juce::File{}) {
        report.writeJson(jsonOut);
        std::printf("json     %s\n", jsonOut.getFullPathName().toRawUTF8());
    }

    scratch.deleteRecursively();
    return report.failures() == 0 ? 0 : 1;
}
