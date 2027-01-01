// Prints the magnitude response of every filter model as CSV, for contact_sheet.py.
//
// Deliberately outside CMake: it is one file against the core library.
//   c++ -std=c++20 -O2 -Isrc/core/include tools/filterplot/response.cpp \
//       build-core/src/core/libproteus_core.a -o build-core/filter-response
//   build-core/filter-response > build-core/filters.csv
//
// Columns: model, name, class, q01, freq01, hz, dB. The impulse is small so that the two models with
// saturation are measured in their linear range.
#include "proteus/FilterModel.h"
#include "proteus/ZPlaneFilter.h"

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    using namespace proteus;
    static const char* const kClass[] = { "LPF", "HPF", "BPF", "EQ+", "EQ-", "VOW",
                                          "REZ", "PHA", "FLG", "DST", "SFX", "WAH" };
    constexpr double kFs = 48000.0;
    constexpr int kLen = 16384, kPoints = 220;
    constexpr float kImpulse = 1.0e-3f;
    std::vector<float> h(kLen);
    for (int id = 1; id <= kNumFilterTypes; ++id)
        for (float q : { 0.0f, 0.5f, 1.0f })
            for (float f : { 0.25f, 0.5f, 0.75f }) {
                ZPlaneFilter z;
                z.prepare(kFs);
                z.noteOn(0, id, q, f);
                std::fill(h.begin(), h.end(), 0.0f);
                z.process(h.data(), h.data(), 256);
                h[0] = kImpulse;
                z.process(h.data(), h.data(), kLen);
                for (int p = 0; p < kPoints; ++p) {
                    const double hz = 30.0 * std::pow(20000.0 / 30.0, p / double(kPoints - 1));
                    const double w = 2.0 * 3.14159265358979323846 * hz / kFs;
                    // Goertzel: one frequency of the transform without a sine per sample.
                    const double c = 2.0 * std::cos(w);
                    double s1 = 0.0, s2 = 0.0;
                    for (float v : h) { const double s0 = v + c * s1 - s2; s2 = s1; s1 = s0; }
                    const double mag = std::sqrt(std::fabs(s1 * s1 + s2 * s2 - c * s1 * s2)) / kImpulse;
                    std::printf("%d,%s,%s,%.2f,%.2f,%.1f,%.2f\n", id, filterModel(id).name,
                                kClass[static_cast<int>(filterModel(id).cls)], q, f, hz,
                                20.0 * std::log10(mag > 1e-9 ? mag : 1e-9));
                }
            }
}
