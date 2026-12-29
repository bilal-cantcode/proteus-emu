#include "FuzzTargets.h"

#include "proteus/ArpPattern.h"
#include "proteus/Bank.h"
#include "proteus/Chunk.h"
#include "proteus/SamplePool.h"
#include "proteus/Sysex.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <unistd.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace proteus::qa::fuzz {
namespace {

std::atomic<unsigned long long> g_execs{0};

// -------------------------------------------------------------------------------------------
// Scratch file for the targets that take a path.
//
// Bank::load and SamplePool::load map a file, so an in-memory input has to land on disk first.
// One directory and one filename per process, rewritten in place: creating a file per iteration
// would make the file system the bottleneck rather than the parser.
// -------------------------------------------------------------------------------------------
struct Scratch {
    fs::path dir;
    fs::path exb;
    fs::path poolDir;
    fs::path splitEbl;
    bool ok{false};

    Scratch() {
        std::error_code ec;
        dir = fs::temp_directory_path(ec)
            / ("proteus-fuzz-" + std::to_string(static_cast<unsigned long>(::getpid())));
        fs::create_directories(dir, ec);
        poolDir = dir / "SamplePool";
        fs::create_directories(poolDir, ec);
        exb = dir / "QAFUZZ.exb";
        // SamplePool::pathFor, one-file-per-sample layout: <stem>SL<id padded to 3>.ebl
        splitEbl = poolDir / "QAFUZZSL001.ebl";
        ok = !ec;
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

Scratch& scratch() {
    static Scratch s;
    return s;
}

bool writeFile(const fs::path& p, const std::uint8_t* data, std::size_t size) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (size) out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    return static_cast<bool>(out);
}

// -------------------------------------------------------------------------------------------
// Targets
// -------------------------------------------------------------------------------------------

void fuzzContainer(const std::uint8_t* data, std::size_t size) {
    const ByteView view(data, size);
    std::string error;

    FormHeader header{};
    if (readFormHeader(view, "fuzz", header, error)) {
        // The header validated, so the stream bounds are inside the mapping. Walk it: this is
        // the path that must never step outside the view however the sizes are arranged.
        ChunkWalker walker(view, header.streamBegin, header.streamEnd);
        Chunk chunk{};
        int guard = 0;
        while (walker.next(chunk) && ++guard < 100000) {
            // Touch the derived offsets the rest of the code trusts.
            volatile std::size_t sink = chunk.payload() + chunk.body() + chunk.end();
            (void)sink;
            FourCC type = 0;
            (void)ChunkWalker::listType(view, chunk, type);
        }
        (void)walker.landedExactly();
    }

    Container container;
    error.clear();
    if (readContainer(view, "fuzz", container, error)) {
        // Every entry readContainer returned must be safe to dereference: that is the whole
        // promise of the function. Read each body's index word back.
        for (const TocEntry& e : container.toc) {
            std::uint16_t index = 0;
            (void)view.readBE16(static_cast<std::size_t>(e.fileOffset) + 8, index);
        }
    }
}

void fuzzBank(const std::uint8_t* data, std::size_t size) {
    Scratch& s = scratch();
    if (!s.ok) return;
    if (!writeFile(s.exb, data, size)) return;

    Bank bank;
    std::string error;
    if (bank.load(s.exb.string(), error)) {
        // A successful load must leave a self-consistent object: every layer range inside
        // layers_, every zone range inside zones_. A fuzzer finding here is a real one.
        const auto& presets = bank.presets();
        const auto& layers = bank.layers();
        const auto& zones = bank.zones();
        for (const auto& p : presets) {
            if (static_cast<std::size_t>(p.firstLayer) + p.layerCount > layers.size()) {
                std::fprintf(stderr, "FUZZ: preset layer range escapes layers()\n");
                std::abort();
            }
        }
        for (const auto& l : layers) {
            if (static_cast<std::size_t>(l.firstZone) + l.zoneCount > zones.size()) {
                std::fprintf(stderr, "FUZZ: layer zone range escapes zones()\n");
                std::abort();
            }
        }
    } else if (error.empty()) {
        std::fprintf(stderr, "FUZZ: Bank::load failed with no message\n");
        std::abort();
    }
}

void fuzzSamplePoolFile(const std::uint8_t* data, std::size_t size) {
    Scratch& s = scratch();
    if (!s.ok) return;
    if (!writeFile(s.splitEbl, data, size)) return;

    SamplePool pool;
    std::string error;
    const std::vector<SampleRequest> requests{SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}};
    if (pool.load(s.poolDir.string(), "QAFUZZ", requests, error)) {
        // Every resolved sample must point at real frames inside the mapping.
        for (std::size_t i = 0; i < pool.size(); ++i) {
            const SamplePool::Entry& e = pool.at(i);
            if (e.ref.frames == 0) continue;
            if (e.ref.data[0] == nullptr) {
                std::fprintf(stderr, "FUZZ: resolved sample with null channel 1\n");
                std::abort();
            }
            // Read the first and last frame: an out-of-bounds extent shows up here under ASan.
            volatile std::int16_t first = e.ref.data[0][0];
            volatile std::int16_t last = e.ref.data[0][e.ref.frames - 1];
            (void)first;
            (void)last;
            if (e.ref.loopEnabled) {
                if (e.ref.loopEnd > e.ref.frames || e.ref.loopEnd <= e.ref.loopStart) {
                    std::fprintf(stderr, "FUZZ: loop outside the sample survived validation\n");
                    std::abort();
                }
            }
        }
    } else if (error.empty()) {
        std::fprintf(stderr, "FUZZ: SamplePool::load failed with no message\n");
        std::abort();
    }
}

void fuzzSysexFrames(const std::uint8_t* data, std::size_t size) {
    sysex::FrameList frames{};
    const sysex::Status status = sysex::scanFrames(std::span<const std::uint8_t>(data, size),
                                                   frames);
    if (status != sysex::Status::Ok) return;
    if (frames.count > sysex::kMaxFrames) {
        std::fprintf(stderr, "FUZZ: scanFrames reported %u frames, max is %zu\n",
                     static_cast<unsigned>(frames.count), sysex::kMaxFrames);
        std::abort();
    }
    for (std::size_t i = 0; i < frames.count; ++i) {
        const sysex::Frame& f = frames.frames[i];
        if (static_cast<std::size_t>(f.offset) + f.size > size) {
            std::fprintf(stderr, "FUZZ: frame %zu [%u, %u) leaves a %zu-byte file\n",
                         i, f.offset, f.offset + f.size, size);
            std::abort();
        }
    }
}

void fuzzSysexPreset(const std::uint8_t* data, std::size_t size) {
    sysex::PresetRecord record{};
    const sysex::Status status = sysex::parsePreset(std::span<const std::uint8_t>(data, size),
                                                    record);
    if (status != sysex::Status::Ok) return;

    // Round-trip: a record that parsed must re-encode to the identical bytes. This is the
    // cheapest proof that nothing was read from outside the input.
    //
    // Qualified by one known divergence, found by this very check: parsePreset takes the device
    // id from frame 0 only, while encodePreset writes that id into all eight frames, so a dump
    // whose frames disagree parses as Ok and re-encodes differently. Reported; the expectation
    // is pinned in tests/unit/test_malformed.cpp as a [!shouldfail] case. Until it is settled,
    // byte-identity is asserted only where the ids already agree — which is every file in the
    // real corpus, and so still the invariant that matters.
    bool deviceIdsAgree = true;
    {
        sysex::FrameList frames{};
        if (sysex::scanFrames(std::span<const std::uint8_t>(data, size), frames)
            == sysex::Status::Ok) {
            for (std::size_t i = 1; i < frames.count; ++i) {
                if (data[frames.frames[i].offset + 3] != data[frames.frames[0].offset + 3]) {
                    deviceIdsAgree = false;
                    break;
                }
            }
        }
    }

    std::vector<std::uint8_t> encoded(sysex::kPresetFileSize, 0);
    if (deviceIdsAgree && sysex::encodePreset(record, encoded) == sysex::Status::Ok) {
        if (size == sysex::kPresetFileSize
            && std::memcmp(encoded.data(), data, sysex::kPresetFileSize) != 0) {
            std::fprintf(stderr, "FUZZ: preset round-trip is not byte-identical\n");
            std::abort();
        }
    }
    for (std::size_t w = 0; w < 754; ++w) (void)sysex::presetPayloadWord(record, w);
}

void fuzzArp(const std::uint8_t* data, std::size_t size) {
    ArpPattern pattern{};
    if (parseArp(std::span<const std::uint8_t>(data, size), pattern) != sysex::Status::Ok) return;
    if (pattern.length > kArpMaxSteps) {
        std::fprintf(stderr, "FUZZ: arp length %u exceeds %zu steps\n",
                     static_cast<unsigned>(pattern.length), kArpMaxSteps);
        std::abort();
    }
    FlatArp flat{};
    flatten(pattern, flat);
    if (flat.count > kArpMaxEvents) {
        std::fprintf(stderr, "FUZZ: flatten produced %u events, max is %zu\n",
                     static_cast<unsigned>(flat.count), kArpMaxEvents);
        std::abort();
    }
    (void)arpContentHash(pattern);

    std::vector<std::uint8_t> encoded(kArpFileSize, 0);
    (void)encodeArp(pattern, encoded);
}

}  // namespace

const char* targetName(Target t) noexcept {
    switch (t) {
        case Target::Container:      return "container (.exb/.ebl FORM+TOC2)";
        case Target::Bank:           return "Bank::load (presets/layers/zones)";
        case Target::SamplePoolFile: return "SamplePool::load (split .ebl)";
        case Target::SysexFrames:    return "sysex::scanFrames";
        case Target::SysexPreset:    return "sysex::parsePreset";
        case Target::Arp:            return "parseArp + flatten";
        case Target::Count:          break;
    }
    return "?";
}

bool runOne(Target t, const std::uint8_t* data, std::size_t size) {
    if (data == nullptr) return false;
    g_execs.fetch_add(1, std::memory_order_relaxed);
    switch (t) {
        case Target::Container:      fuzzContainer(data, size); return true;
        case Target::Bank:           fuzzBank(data, size); return true;
        case Target::SamplePoolFile: fuzzSamplePoolFile(data, size); return true;
        case Target::SysexFrames:    fuzzSysexFrames(data, size); return true;
        case Target::SysexPreset:    fuzzSysexPreset(data, size); return true;
        case Target::Arp:            fuzzArp(data, size); return true;
        case Target::Count:          break;
    }
    return false;
}

bool runDispatch(const std::uint8_t* data, std::size_t size) {
    if (size < 2) return false;
    const int n = static_cast<int>(Target::Count);
    const auto t = static_cast<Target>(data[0] % n);
    return runOne(t, data + 1, size - 1);
}

unsigned long long executions() noexcept { return g_execs.load(std::memory_order_relaxed); }

}  // namespace proteus::qa::fuzz
