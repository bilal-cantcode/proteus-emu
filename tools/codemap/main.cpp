// proteus-codemap: lists, for one .exb, each preset's per-layer stored filter type code.
//
// This exists for ONE job: closing ADR 0003 part 1. The mapping from a layer's stored filter
// code to one of the fifty Z-plane models has to be read off a reference instrument, preset by
// preset, and to do that you first have to know which presets carry which code. Counts are not
// enough -- `proteus-census` already gives those -- you need a NAME to type into the reference
// instrument's preset tree.
//
// Prints nothing but what is already in the player's own bank file.
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/FilterTypeCode.h"
#include "proteus/LayerProgram.h"
#include "proteus/Envelope.h"
#include "proteus/ModMatrix.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: proteus-codemap <bank.exb> [code ...]\n"
                     "  With no code, summarises every code in the bank.\n"
                     "  With codes, lists presets whose FIRST layer stores one of them.\n");
        return 2;
    }

    proteus::Bank bank;
    std::string error;
    if (!bank.load(argv[1], error)) {
        std::fprintf(stderr, "FAILED to load %s: %s\n", argv[1], error.c_str());
        return 1;
    }

    std::vector<int> wanted;
    for (int i = 2; i < argc; ++i) wanted.push_back(std::atoi(argv[i]));

    std::printf("bank %s: %zu presets, %zu layers\n",
                bank.name().c_str(), bank.presets().size(), bank.layers().size());

    // --dist: how the stored Freq is DISTRIBUTED per code, across the whole bank.
    //
    // This is the question "is the Freq field real for this code, or is it dead data?". Behind a
    // bypassed filter the field is never written and reads 0.000; if a supposedly live filter
    // code shows the same shape, either the code is not live either, or Freq is not what we
    // think it is for it. Switching codes on without asking this made one preset 26x quieter.
    if (argc >= 3 && std::string(argv[2]) == "--dist") {
        std::map<int, std::vector<float>> byCode;
        for (const auto& lp : bank.layerPrograms())
            if (lp.valid) byCode[lp.filterTypeCode].push_back(lp.filterFreq01);
        std::printf("%-6s %-8s %-8s %-8s %-8s %-8s\n",
                    "code", "layers", "zero%", "<0.25%", "median", "max");
        for (auto& [code, v] : byCode) {
            if (v.size() < 20) continue;
            std::sort(v.begin(), v.end());
            std::size_t zero = 0, low = 0;
            for (float f : v) { if (f <= 0.0f) ++zero; if (f < 0.25f) ++low; }
            std::printf("%-6d %-8zu %-8.1f %-8.1f %-8.3f %-8.3f\n", code, v.size(),
                        100.0 * static_cast<double>(zero) / static_cast<double>(v.size()),
                        100.0 * static_cast<double>(low) / static_cast<double>(v.size()),
                        static_cast<double>(v[v.size() / 2]),
                        static_cast<double>(v.back()));
        }
        return 0;
    }

    // --preset <index>: everything a voice is handed for one preset's layers, including the cords
    // that reach the filter. This is the "why is this preset quiet?" view: a layer whose stored
    // Freq is 0 is shut unless something opens it, and on this hardware the only thing that can
    // is a PatchCord into Filter Frequency (xl7.txt:13684). Printing the Freq without the cords
    // that move it is how the 26x-quieter result got misread twice.
    if (argc >= 4 && std::string(argv[2]) == "--preset") {
        const unsigned want = static_cast<unsigned>(std::atoi(argv[3]));
        for (const auto& pr : bank.presets()) {
            if (pr.index != want) continue;
            std::printf("preset %u '%s': %u layer(s)\n", pr.index, pr.name.c_str(), pr.layerCount);
            for (unsigned i = 0; i < pr.layerCount; ++i) {
                const auto* lp = bank.layerProgram(pr.firstLayer + i);
                if (lp == nullptr || !lp->valid) { std::printf("  layer %u: INVALID\n", i); continue; }
                const auto info = proteus::filterTypeForCode(lp->filterTypeCode);
                std::printf("  layer %u: code %-4u %-12s freq01 %.3f  q01 %.3f  vol %.1f dB\n",
                            i, lp->filterTypeCode,
                            info.name != nullptr ? info.name : "UNKNOWN",
                            static_cast<double>(lp->filterFreq01),
                            static_cast<double>(lp->filterQ01),
                            static_cast<double>(lp->volumeDb));
                std::printf("           cords: %zu resolved, %u dropped\n",
                            lp->cords.count, static_cast<unsigned>(lp->cords.unresolved));
                bool anyFilt = false;
                for (std::size_t c = 0; c < lp->cords.count; ++c) {
                    const auto& cd = lp->cords.cord[c];
                    if (cd.dest == proteus::ModDest::AmpVolume && cd.isActive())
                        std::printf("           -> AmpVolume from %s amount %+.2f\n",
                                    proteus::modSourceName(cd.source), static_cast<double>(cd.amount01));
                    if (cd.dest != proteus::ModDest::FilterFreq) continue;
                    anyFilt = true;
                    std::printf("           -> FilterFreq from %s amount %+.3f\n",
                                proteus::modSourceName(cd.source), static_cast<double>(cd.amount01));
                }
                if (!anyFilt) std::printf("           -> NOTHING reaches FilterFreq\n");
                // The filter envelope's own shape. A cord from FilEnvPlus is worth nothing
                // without it: a -0.86 amount against an envelope that sustains at full slams the
                // cutoff shut for the whole note, and against one that decays to zero it is a
                // sweep. Printing the cord without the envelope cannot tell those apart.
                const auto& fe = lp->env[static_cast<int>(proteus::ProgramEnv::Filter)];
                std::printf("           filt env levels");
                for (int k = 0; k < proteus::kEnvSegments; ++k)
                    std::printf(" %.2f", static_cast<double>(fe.level[k]));
                std::printf("  secs");
                for (int k = 0; k < proteus::kEnvSegments; ++k)
                    std::printf(" %.3f", static_cast<double>(fe.seconds[k]));
                std::printf("\n");
            }
            return 0;
        }
        std::fprintf(stderr, "no preset with index %u\n", want);
        return 1;
    }

    if (wanted.empty()) {
        std::map<int, std::size_t> counts;
        for (const auto& lp : bank.layerPrograms())
            if (lp.valid) ++counts[lp.filterTypeCode];
        std::printf("%-6s %-10s %s\n", "code", "layers", "resolves to");
        for (const auto& [code, n] : counts) {
            const auto info = proteus::filterTypeForCode(static_cast<std::uint8_t>(code));
            std::printf("%-6d %-10zu %s\n", code, n,
                        info.name != nullptr ? info.name : "UNKNOWN");
        }
        return 0;
    }

    // Presets whose FIRST layer carries a wanted code, and whose first layer is the ONLY layer.
    // A single-layer preset is what you want to read on the reference instrument: with one layer
    // there is no ambiguity about which layer's filter the screen is showing.
    for (int code : wanted) {
        std::printf("\n=== code %d ===\n", code);
        int shown = 0;
        for (const auto& p : bank.presets()) {
            if (p.layerCount == 0) continue;
            const auto* lp = bank.layerProgram(p.firstLayer);
            if (lp == nullptr || !lp->valid) continue;
            if (lp->filterTypeCode != code) continue;
            std::printf("  preset %-4u  layers %-2u  freq01 %.3f  q01 %.3f  %s\n",
                        p.index, p.layerCount, static_cast<double>(lp->filterFreq01),
                        static_cast<double>(lp->filterQ01), p.name.c_str());
            if (++shown >= 12) break;
        }
        if (shown == 0) std::printf("  (none)\n");
    }
    return 0;
}
