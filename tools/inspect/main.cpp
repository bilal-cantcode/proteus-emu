// Phase 1 CLI: load one .exb + SamplePool and one .syx, print what was parsed.
#include <cstdio>
int main(int argc, char** argv) {
    if (argc < 2) { std::puts("usage: proteus_inspect <path to .exb | .syx | bank dir>"); return 1; }
    std::printf("TODO(engineer-core): parse %s\n", argv[1]);
    return 0;
}
