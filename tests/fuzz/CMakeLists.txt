# Fuzzing targets.
#
# Two binaries from one body of target code (tests/fuzz/FuzzTargets.cpp):
#
#   proteus_fuzz_standalone  always built. Deterministic PRNG driver, no sanitiser needed,
#                            registered with ctest so every push gets a bounded smoke run.
#   proteus_fuzz             built only where -fsanitize=fuzzer works. Coverage-guided, with
#                            ASan and UBSan, for the per-release wall-clock budget.
#
# A gate that only runs on some platforms is a gate that is off on the others, so the portable
# driver is the one wired into CI and the coverage-guided one is the deeper pass on top.

add_library(proteus_fuzz_targets STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/FuzzTargets.cpp")
target_include_directories(proteus_fuzz_targets PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(proteus_fuzz_targets PUBLIC proteus_core)
target_compile_options(proteus_fuzz_targets PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

add_executable(proteus_fuzz_standalone
    "${CMAKE_CURRENT_SOURCE_DIR}/fuzz_standalone.cpp")
target_link_libraries(proteus_fuzz_standalone PRIVATE proteus_fuzz_targets proteus_qa_support)
target_compile_options(proteus_fuzz_standalone PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

# A fixed seed so a failure in CI reproduces exactly. Short enough not to slow a push; the long
# run is scripts/qa/run_fuzz.sh.
add_test(NAME "fuzz smoke: every parser, 20k mutated inputs"
         COMMAND proteus_fuzz_standalone --iterations 20000 --seed 0xC0FFEE)
set_tests_properties("fuzz smoke: every parser, 20k mutated inputs"
                     PROPERTIES TIMEOUT 600 LABELS "fuzz")

# A second seed, so a push exercises inputs the first seed never reaches.
add_test(NAME "fuzz smoke: second seed"
         COMMAND proteus_fuzz_standalone --iterations 20000 --seed 0x5EED5EED)
set_tests_properties("fuzz smoke: second seed" PROPERTIES TIMEOUT 600 LABELS "fuzz")

# ------------------------------------------------------------------------------------------
# libFuzzer, where the toolchain has it.
# ------------------------------------------------------------------------------------------
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
check_cxx_source_compiles([[
#include <cstddef>
#include <cstdint>
extern "C" int LLVMFuzzerTestOneInput(const uint8_t*, size_t) { return 0; }
]] PROTEUS_HAVE_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)

if(PROTEUS_HAVE_LIBFUZZER)
    # Sanitisers are the point: without them a heap overrun is a silent pass.
    set(PROTEUS_FUZZ_FLAGS -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g)
    add_executable(proteus_fuzz
        "${CMAKE_CURRENT_SOURCE_DIR}/fuzz_libfuzzer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/FuzzTargets.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../support/SyntheticBank.cpp")
    target_include_directories(proteus_fuzz PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../support")
    # proteus_core is rebuilt into this target rather than linked, so the engine itself is
    # instrumented. Linking the uninstrumented static library would leave every parser — the
    # only code we are actually fuzzing — outside ASan's view. Re-globbed here because
    # src/core's own glob is scoped to that directory.
    file(GLOB_RECURSE PROTEUS_CORE_SOURCES_FOR_FUZZ CONFIGURE_DEPENDS
         "${CMAKE_SOURCE_DIR}/src/core/src/*.cpp")
    target_sources(proteus_fuzz PRIVATE ${PROTEUS_CORE_SOURCES_FOR_FUZZ})
    target_include_directories(proteus_fuzz PRIVATE "${CMAKE_SOURCE_DIR}/src/core/include")
    target_compile_options(proteus_fuzz PRIVATE ${PROTEUS_FUZZ_FLAGS} -Wall -Wextra)
    target_link_options(proteus_fuzz PRIVATE ${PROTEUS_FUZZ_FLAGS})
    message(STATUS "proteus: libFuzzer available, building proteus_fuzz (ASan + UBSan)")
else()
    message(STATUS "proteus: no -fsanitize=fuzzer on this toolchain; "
                   "only proteus_fuzz_standalone will be built")
endif()
