// Portable fuzz driver: no libFuzzer, no sanitiser, no compiler support required.
//
// WHY THIS EXISTS ALONGSIDE libFuzzer
// -----------------------------------
// libFuzzer is the better fuzzer by a wide margin — coverage feedback finds structure this
// driver will never find. But `-fsanitize=fuzzer` is not available on every toolchain we build
// on, and a gate that only runs on some platforms is a gate that is quietly off on the others.
// That is the same failure the macOS CI job had: it reported nothing and nobody noticed.
//
// So this driver runs everywhere, on every push, inside ctest, with a bounded iteration count,
// and the coverage-guided run is the deeper per-release pass on top. Both feed the same
// `runDispatch`, so a reproducer from either replays in the other.
//
//   proteus_fuzz_standalone [--iterations N] [--seed S] [--quiet]
//   proteus_fuzz_standalone --replay <file> [<file> ...]
//
// Exit code 0 means every input was consumed without a crash. A crash is the finding: the
// process dies and ctest reports the failing seed, which reproduces the run exactly.
#include "FuzzTargets.h"
#include "../support/SyntheticBank.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using proteus::qa::Bytes;

/// xorshift64*: small, fast, and reproducible from a seed on every platform. A test that
/// cannot be replayed from its seed is not a test, it is an anecdote.
struct Rng {
    std::uint64_t s;
    explicit Rng(std::uint64_t seed) : s(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    std::uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 0x2545F4914F6CDD1Dull;
    }
    std::uint32_t below(std::uint32_t n) { return n ? static_cast<std::uint32_t>(next() % n) : 0; }
};

/// The seed corpus: one structurally valid example of every layout the readers accept, built
/// from the format description and never from a real bank.
std::vector<Bytes> seedCorpus() {
    using namespace proteus::qa;
    std::vector<Bytes> seeds;

    ExbSpec exb;
    exb.presets = 2;
    exb.layersPerPreset = 2;
    exb.zones = {ZoneSpec{}, ZoneSpec{1, 72, 2, 0, 63, 0, 127}};
    exb.declaredSamplesPerFile = {1, 2};
    seeds.push_back(buildExb(exb));

    ExbSpec mono = exb;
    mono.declaredSamplesPerFile.clear();
    mono.declaredSamplesMonolithic = {1, 2, 3};
    mono.withInfo = true;
    mono.multisetups = 1;
    seeds.push_back(buildExb(mono));

    seeds.push_back(buildEblSplitFile(SampleSpec{}));
    seeds.push_back(buildEblMonolith({SampleSpec{1, 32}, SampleSpec{2, 48, 22050, 3}}));
    seeds.push_back(buildSyxPreset(17));
    seeds.push_back(buildSyxArp(42));
    seeds.push_back(buildNestedListExb(8));

    // Each seed is prefixed with a target selector so runDispatch sends it somewhere sensible,
    // and a copy of each is given to every target so no parser is starved.
    std::vector<Bytes> prefixed;
    prefixed.reserve(seeds.size() * static_cast<std::size_t>(proteus::qa::fuzz::Target::Count));
    for (int t = 0; t < static_cast<int>(proteus::qa::fuzz::Target::Count); ++t) {
        for (const Bytes& s : seeds) {
            Bytes withSelector;
            withSelector.reserve(s.size() + 1);
            withSelector.push_back(static_cast<std::uint8_t>(t));
            withSelector.insert(withSelector.end(), s.begin(), s.end());
            prefixed.push_back(std::move(withSelector));
        }
    }
    return prefixed;
}

/// Structure-aware-ish mutation. Byte flips alone almost never get past a size or tag check,
/// so the mutator also splices, truncates, and writes whole 32-bit words — the shapes that
/// actually break a length-prefixed format.
void mutate(Bytes& b, Rng& rng, const std::vector<Bytes>& corpus) {
    const int rounds = 1 + static_cast<int>(rng.below(6));
    for (int r = 0; r < rounds; ++r) {
        if (b.empty()) {
            b.push_back(static_cast<std::uint8_t>(rng.next()));
            continue;
        }
        switch (rng.below(8)) {
            case 0: {  // single byte flip
                b[rng.below(static_cast<std::uint32_t>(b.size()))] ^=
                    static_cast<std::uint8_t>(1u << rng.below(8));
                break;
            }
            case 1: {  // interesting byte
                static const std::uint8_t kInteresting[] = {0x00, 0x01, 0x7F, 0x80, 0xF0,
                                                            0xF7, 0xFE, 0xFF};
                b[rng.below(static_cast<std::uint32_t>(b.size()))] =
                    kInteresting[rng.below(8)];
                break;
            }
            case 2: {  // write an interesting 32-bit word: the size-field attack
                if (b.size() < 4) break;
                static const std::uint32_t kWords[] = {0u, 1u, 2u, 8u, 0x7FFFFFFFu, 0x80000000u,
                                                       0xFFFFFFFFu, 0xFFFFFFF8u};
                const std::uint32_t v = kWords[rng.below(8)];
                const std::uint32_t at = rng.below(static_cast<std::uint32_t>(b.size() - 3));
                b[at] = static_cast<std::uint8_t>(v >> 24);
                b[at + 1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
                b[at + 2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
                b[at + 3] = static_cast<std::uint8_t>(v & 0xFF);
                break;
            }
            case 3: {  // truncate — the half-copied bank
                const std::uint32_t keep = rng.below(static_cast<std::uint32_t>(b.size()));
                b.resize(keep);
                break;
            }
            case 4: {  // grow with noise
                const std::uint32_t add = 1 + rng.below(64);
                for (std::uint32_t i = 0; i < add; ++i) {
                    b.push_back(static_cast<std::uint8_t>(rng.next()));
                }
                break;
            }
            case 5: {  // splice a run from another corpus entry
                if (corpus.empty()) break;
                const Bytes& other = corpus[rng.below(static_cast<std::uint32_t>(corpus.size()))];
                if (other.empty()) break;
                const std::uint32_t len =
                    1 + rng.below(static_cast<std::uint32_t>(std::min<std::size_t>(other.size(), 64)));
                const std::uint32_t from =
                    rng.below(static_cast<std::uint32_t>(other.size() - len + 1));
                const std::uint32_t at = rng.below(static_cast<std::uint32_t>(b.size()));
                for (std::uint32_t i = 0; i < len && at + i < b.size(); ++i) {
                    b[at + i] = other[from + i];
                }
                break;
            }
            case 6: {  // repoint a 4-byte offset at itself: the cyclic-offset attack
                if (b.size() < 4) break;
                const std::uint32_t at = rng.below(static_cast<std::uint32_t>(b.size() - 3));
                b[at] = static_cast<std::uint8_t>(at >> 24);
                b[at + 1] = static_cast<std::uint8_t>((at >> 16) & 0xFF);
                b[at + 2] = static_cast<std::uint8_t>((at >> 8) & 0xFF);
                b[at + 3] = static_cast<std::uint8_t>(at & 0xFF);
                break;
            }
            default: {  // swap two bytes
                const std::uint32_t a = rng.below(static_cast<std::uint32_t>(b.size()));
                const std::uint32_t c = rng.below(static_cast<std::uint32_t>(b.size()));
                std::swap(b[a], b[c]);
                break;
            }
        }
    }
}

bool readFile(const char* path, Bytes& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamsize n = in.tellg();
    in.seekg(0);
    out.resize(static_cast<std::size_t>(n < 0 ? 0 : n));
    if (!out.empty()) in.read(reinterpret_cast<char*>(out.data()), n);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    unsigned long iterations = 20000;
    std::uint64_t seed = 0xC0FFEEULL;
    bool quiet = false;
    std::vector<const char*> replay;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--iterations" && i + 1 < argc) {
            iterations = std::strtoul(argv[++i], nullptr, 10);
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = std::strtoull(argv[++i], nullptr, 0);
        } else if (arg == "--quiet") {
            quiet = true;
        } else if (arg == "--replay") {
            for (int k = i + 1; k < argc; ++k) replay.push_back(argv[k]);
            i = argc;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--iterations N] [--seed S] [--quiet] "
                         "| --replay <file>...\n",
                         argv[0]);
            return 2;
        }
    }

    if (!replay.empty()) {
        for (const char* path : replay) {
            Bytes b;
            if (!readFile(path, b)) {
                std::fprintf(stderr, "cannot read %s\n", path);
                return 2;
            }
            std::fprintf(stderr, "replaying %s (%zu bytes)\n", path, b.size());
            proteus::qa::fuzz::runDispatch(b.data(), b.size());
        }
        std::fprintf(stderr, "replay finished without a crash\n");
        return 0;
    }

    const std::vector<Bytes> corpus = seedCorpus();
    Rng rng(seed);

    // Every seed verbatim first: a seed that crashes is the most embarrassing finding there is.
    for (const Bytes& s : corpus) {
        proteus::qa::fuzz::runDispatch(s.data(), s.size());
    }

    Bytes scratch;
    for (unsigned long i = 0; i < iterations; ++i) {
        scratch = corpus[rng.below(static_cast<std::uint32_t>(corpus.size()))];
        mutate(scratch, rng, corpus);
        proteus::qa::fuzz::runDispatch(scratch.data(), scratch.size());
    }

    if (!quiet) {
        std::printf("fuzz: seed 0x%llX, %lu iterations, %llu parser executions, no crash\n",
                    static_cast<unsigned long long>(seed), iterations,
                    proteus::qa::fuzz::executions());
    }
    return 0;
}
