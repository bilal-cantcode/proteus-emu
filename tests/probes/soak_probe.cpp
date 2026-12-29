// Soak probe: load, unload, repeat, and watch memory and time.
//
// `docs/11-live-performance.md` §4: "CPU does not creep over a long set. Soak for hours, not
// minutes: random preset changes, note storms, transport starts and stops, with RSS and CPU
// sampled throughout. Flat lines or it fails."
//
// The note storms and transport need the voice engine. What exists today — and is worth soaking
// on its own, because it runs on stage every time someone changes bank — is the load path: map
// the container, validate the TOC, decode the sample pool, resolve every zone, tear it all down.
// A leak there creeps exactly as badly as a leak in a voice, and a 620 MB corpus makes it visible
// fast.
//
//   proteus_soak_probe [--seconds N] [--iterations N] [--banks <dir>] [--max-growth-mb N]
//                      [--quiet]
//
// With no --banks it soaks synthetic banks, so it runs in CI with no corpus at all. Exit 0 means
// RSS came back flat; non-zero means it grew past --max-growth-mb, and the figure is printed.
//
// WHAT "FLAT" MEANS HERE, AND HOW IT IS MEASURED
// ----------------------------------------------
// RSS is sampled only when NO bank is loaded — after the Bank has been destroyed and its mapping
// released. That detail is the whole measurement. Sampling while a bank is live reads the
// resident pages of its mmap'd sample pool, which is 5 MB for AstroTones and 150 MB for Beat
// Garden, so the figure swings by two orders of magnitude depending on which bank the sample
// happened to land on. The first version of this probe did exactly that and reported +12.6 MB of
// "growth" that was nothing but which bank was loaded last.
//
// Growth is then the median of the last quarter of the settled samples minus the median of the
// first quarter, after a warm-up. Medians rather than first-and-last, so one unlucky sample
// cannot decide a release; a real leak moves the whole distribution.
#include "SyntheticBank.h"
#include "TempDir.h"

#include "proteus/Bank.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(__APPLE__)
  #include <mach/mach.h>
#else
  // sysconf and _SC_PAGESIZE. Missing this built fine on macOS, where the mach path is used
  // instead, and failed on both Linux jobs — which is the whole argument for the Linux matrix
  // entries rather than trusting one platform.
  #include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

/// Resident set size in bytes, or 0 when it cannot be read.
std::size_t residentBytes() {
#if defined(__APPLE__)
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) {
        return 0;
    }
    return static_cast<std::size_t>(info.resident_size);
#else
    std::FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return 0;
    long pages = 0, resident = 0;
    const int read = std::fscanf(f, "%ld %ld", &pages, &resident);
    std::fclose(f);
    if (read != 2) return 0;
    return static_cast<std::size_t>(resident) * static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
#endif
}

double megabytes(std::size_t bytes) {
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

struct Rng {
    std::uint64_t s{0x243F6A8885A308D3ull};
    std::uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 0x2545F4914F6CDD1Dull;
    }
    std::size_t below(std::size_t n) { return n ? static_cast<std::size_t>(next() % n) : 0; }
};

}  // namespace

int main(int argc, char** argv) {
    double seconds = 0.0;
    long iterations = 200;
    std::string banksDir;
    double maxGrowthMb = 8.0;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--seconds" && i + 1 < argc) {
            seconds = std::strtod(argv[++i], nullptr);
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = std::strtol(argv[++i], nullptr, 10);
        } else if (arg == "--banks" && i + 1 < argc) {
            banksDir = argv[++i];
        } else if (arg == "--max-growth-mb" && i + 1 < argc) {
            maxGrowthMb = std::strtod(argv[++i], nullptr);
        } else if (arg == "--quiet") {
            quiet = true;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--seconds N] [--iterations N] [--banks <dir>] "
                         "[--max-growth-mb N] [--quiet]\n", argv[0]);
            return 2;
        }
    }

    // ---- the corpus ------------------------------------------------------------------------
    std::vector<std::string> paths;
    proteus::qa::TempDir scratch("soak");
    std::error_code ec;

    if (!banksDir.empty() && fs::is_directory(fs::path(banksDir) / "exb", ec)) {
        for (fs::recursive_directory_iterator it(fs::path(banksDir) / "exb", ec), end;
             it != end && !ec; it.increment(ec)) {
            if (it->is_regular_file(ec) && it->path().extension() == ".exb") {
                paths.push_back(it->path().string());
            }
        }
        std::sort(paths.begin(), paths.end());
    }

    const bool synthetic = paths.empty();
    if (synthetic) {
        // Three shapes, so the soak covers both pool layouts and a dangling id.
        proteus::qa::ExbSpec a;
        a.presets = 64;
        a.layersPerPreset = 4;
        a.zones = {proteus::qa::ZoneSpec{}, proteus::qa::ZoneSpec{1}, proteus::qa::ZoneSpec{2}};
        a.declaredSamplesPerFile = {1, 2};
        paths.push_back(scratch.write("SOAKA.exb", proteus::qa::buildExb(a)));

        proteus::qa::ExbSpec b = a;
        b.declaredSamplesPerFile.clear();
        b.declaredSamplesMonolithic = {1, 2, 3};
        b.withInfo = true;
        paths.push_back(scratch.write("SOAKB.exb", proteus::qa::buildExb(b)));

        proteus::qa::ExbSpec c;
        c.presets = 8;
        c.zones = {proteus::qa::ZoneSpec{9999}};  // dangling on purpose
        c.declaredSamplesPerFile = {9999};
        paths.push_back(scratch.write("SOAKC.exb", proteus::qa::buildExb(c)));

        const fs::path pool = fs::path(scratch.path()) / "SamplePool";
        fs::create_directories(pool, ec);
        for (const char* stem : {"SOAKA", "SOAKB"}) {
            for (std::uint16_t id : {std::uint16_t{1}, std::uint16_t{2}}) {
                char name[64];
                std::snprintf(name, sizeof(name), "SamplePool/%sSL%03u.ebl", stem,
                              static_cast<unsigned>(id));
                scratch.write(name, proteus::qa::buildEblSplitFile(
                                        proteus::qa::SampleSpec{id, 256}));
            }
        }
        scratch.write("SamplePool/SOAKB.ebl",
                      proteus::qa::buildEblMonolith({proteus::qa::SampleSpec{1, 128},
                                                     proteus::qa::SampleSpec{2, 128},
                                                     proteus::qa::SampleSpec{3, 128}}));
    }

    if (paths.empty()) {
        std::fprintf(stderr, "soak: nothing to load\n");
        return 2;
    }

    if (!quiet) {
        std::printf("soak: %zu bank(s), %s corpus, budget %s\n", paths.size(),
                    synthetic ? "synthetic" : "real",
                    seconds > 0.0 ? "time" : "iterations");
        std::fflush(stdout);
    }

    // ---- warm up ---------------------------------------------------------------------------
    // The allocator's arenas and the page cache settle in the first few passes. Measuring from
    // zero would report that settling as a leak on every run.
    Rng rng;
    for (int warm = 0; warm < 3; ++warm) {
        for (const std::string& p : paths) {
            proteus::Bank bank;
            std::string error;
            (void)bank.load(p, error);
        }
    }
    const std::size_t baseline = residentBytes();
    std::vector<std::size_t> settled;  // RSS with nothing loaded; see the header note

    // ---- soak ------------------------------------------------------------------------------
    const auto start = std::chrono::steady_clock::now();
    long pass = 0;
    long loads = 0;
    long failures = 0;
    std::size_t peak = baseline;
    double worstLoadMs = 0.0;
    double totalLoadMs = 0.0;

    auto elapsedSeconds = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };

    while ((seconds > 0.0) ? (elapsedSeconds() < seconds) : (pass < iterations)) {
        // Random order, so a leak that depends on load sequence shows up too.
        const std::string& p = paths[rng.below(paths.size())];

        {
            proteus::Bank bank;
            std::string error;
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = bank.load(p, error);
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0).count();
            ++loads;
            totalLoadMs += ms;
            worstLoadMs = std::max(worstLoadMs, ms);
            if (!ok) ++failures;

            // Touch the loaded data the way a voice would, so nothing is optimised away.
            std::size_t touched = 0;
            for (const auto& zone : bank.zones()) {
                if (zone.sample != nullptr && zone.sample->frames > 0) {
                    touched += static_cast<std::size_t>(zone.sample->data[0][0]);
                }
            }
            (void)touched;

            peak = std::max(peak, residentBytes());
        }  // the Bank, and its mapping, go here

        settled.push_back(residentBytes());
        ++pass;

        if (!quiet && (pass % 50) == 0) {
            std::printf("  pass %ld: settled RSS %.1f MB (baseline %.1f, peak while loaded "
                        "%.1f), worst load %.1f ms\n",
                        pass, megabytes(settled.back()), megabytes(baseline), megabytes(peak),
                        worstLoadMs);
            std::fflush(stdout);
        }
    }

    // Median of the last quarter minus the median of the first quarter.
    auto medianOf = [](std::vector<std::size_t> v) -> std::size_t {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    const std::size_t quarter = std::max<std::size_t>(settled.size() / 4, 1);
    const std::size_t early = medianOf(
        std::vector<std::size_t>(settled.begin(),
                                 settled.begin() + static_cast<std::ptrdiff_t>(quarter)));
    const std::size_t late = medianOf(
        std::vector<std::size_t>(settled.end() - static_cast<std::ptrdiff_t>(quarter),
                                 settled.end()));
    const std::size_t finalRss = settled.empty() ? residentBytes() : settled.back();
    const double growthMb = megabytes(late) - megabytes(early);

    std::printf("soak: %ld passes, %ld loads, %ld load failures, %.1f s\n",
                pass, loads, failures, elapsedSeconds());
    std::printf("soak: settled RSS median %.1f MB early -> %.1f MB late, growth %+.1f MB "
                "(limit %.1f); final %.1f MB, peak while loaded %.1f MB\n",
                megabytes(early), megabytes(late), growthMb, maxGrowthMb,
                megabytes(finalRss), megabytes(peak));
    std::printf("soak: load time mean %.1f ms, worst %.1f ms\n",
                loads ? totalLoadMs / static_cast<double>(loads) : 0.0, worstLoadMs);

    if (failures != 0 && !synthetic) {
        std::fprintf(stderr, "soak: %ld real bank(s) failed to load\n", failures);
        return 1;
    }
    if (growthMb > maxGrowthMb) {
        std::fprintf(stderr,
                     "soak: settled RSS grew %.1f MB over %ld passes, past the %.1f MB limit. "
                     "Measured with no bank loaded, so this is a leak, not a mapping.\n",
                     growthMb, pass, maxGrowthMb);
        return 1;
    }
    return 0;
}
