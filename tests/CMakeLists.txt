# Same reasoning as src/core: discovered, not listed, so parallel work never collides.
file(GLOB PROTEUS_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp")

# ------------------------------------------------------------------------------------------
# QA support: synthetic fixtures and scratch directories.
#
# Deliberately does NOT contain support/RtCheck.cpp. That file defines global operator new and
# interposes pthread/IO symbols, and tests/unit/test_zplane.cpp defines its own operator new —
# two definitions in one link is a duplicate-symbol error. The real-time detector therefore
# lives in its own executable below, which also keeps the real-time gate reportable on its own.
# ------------------------------------------------------------------------------------------
add_library(proteus_qa_support STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/support/SyntheticBank.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/support/TempDir.cpp")
target_include_directories(proteus_qa_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(proteus_qa_support PUBLIC proteus_core)
target_compile_options(proteus_qa_support PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

# ------------------------------------------------------------------------------------------
# Unit tests
# ------------------------------------------------------------------------------------------
add_executable(proteus_tests ${PROTEUS_TEST_SOURCES})
target_link_libraries(proteus_tests PRIVATE proteus_qa_support Catch2::Catch2WithMain)
target_compile_options(proteus_tests PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)
target_compile_definitions(proteus_tests PRIVATE
    PROTEUS_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
if(DEFINED PROTEUS_TEST_BANKS)
    target_compile_definitions(proteus_tests PRIVATE PROTEUS_TEST_BANKS="${PROTEUS_TEST_BANKS}")
endif()
include(Catch)
catch_discover_tests(proteus_tests)

# Aggregate gate entries.
#
# catch_discover_tests does not turn Catch2 tags into ctest labels, so `ctest -L census` matches
# nothing however the test cases are tagged. These entries give each gate one labelled ctest
# name, which is what scripts/qa/live-bar.sh selects on and what reads usefully in a CI log.
# They re-run the tagged subset; it costs a few seconds and buys a gate that can be named.
add_test(NAME "gate: corrupt, truncated and hostile fixtures"
         COMMAND proteus_tests "[malformed]")
set_tests_properties("gate: corrupt, truncated and hostile fixtures"
                     PROPERTIES TIMEOUT 600 LABELS "gate;malformed")

add_test(NAME "gate: golden per-bank census" COMMAND proteus_tests "[census]")
set_tests_properties("gate: golden per-bank census"
                     PROPERTIES TIMEOUT 600 LABELS "gate;census")

# docs/11 §2: "Denormals flushed per block." Whether ScopedFlushDenormals actually takes effect
# is a property of the running CPU, not of the source, so this produces a subnormal and looks at
# what comes out — and self-checks that this platform can produce one at all before it reports
# anything. Labelled so scripts/qa/live-bar.sh can select it.
add_test(NAME "gate: denormals are flushed, and the mode is restored"
         COMMAND proteus_tests "[denormal]")
set_tests_properties("gate: denormals are flushed, and the mode is restored"
                     PROPERTIES TIMEOUT 300 LABELS "gate;denormal")

# docs/11 §3: "...and every sequencer-scheduled note-off." The plugin wrapper does not drive
# ArpPlayer yet, so nothing in the running plugin schedules one; this pins the core player's
# panic path so the behaviour is already covered on the day it is wired up.
add_test(NAME "gate: the arpeggiator's panic clears every scheduled note-off"
         COMMAND proteus_tests "[panic]")
set_tests_properties("gate: the arpeggiator's panic clears every scheduled note-off"
                     PROPERTIES TIMEOUT 300 LABELS "gate;panic")

# ------------------------------------------------------------------------------------------
# Real-time safety gate — its own binary, see the note above.
#
# The interposing half is a SHARED library on purpose. On macOS it publishes __DATA,__interpose
# tuples, which dyld applies to every image including libc++.dylib — and std::mutex::lock() is
# compiled into libc++.dylib, so a definition in the executable never sees its pthread call.
# Verified with a probe before this was written: without the tuples, a std::lock_guard on an
# armed thread is invisible on the primary platform.
# ------------------------------------------------------------------------------------------
add_library(proteus_rtcheck SHARED "${CMAKE_CURRENT_SOURCE_DIR}/support/RtCheckCore.cpp")
target_include_directories(proteus_rtcheck PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(proteus_rtcheck PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(proteus_rtcheck PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

file(GLOB PROTEUS_RT_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/rt/*.cpp")
add_executable(proteus_rt_tests
    ${PROTEUS_RT_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/support/RtCheckNewDelete.cpp")
target_link_libraries(proteus_rt_tests PRIVATE proteus_rtcheck proteus_qa_support
                                               Catch2::Catch2WithMain)
target_compile_options(proteus_rt_tests PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)
if(DEFINED PROTEUS_TEST_BANKS)
    target_compile_definitions(proteus_rt_tests PRIVATE PROTEUS_TEST_BANKS="${PROTEUS_TEST_BANKS}")
endif()
catch_discover_tests(proteus_rt_tests)

add_test(NAME "gate: real-time safety (no alloc, lock or file IO on the audio thread)"
         COMMAND proteus_rt_tests "[rt]")
set_tests_properties("gate: real-time safety (no alloc, lock or file IO on the audio thread)"
                     PROPERTIES TIMEOUT 600 LABELS "gate;rt")

# ------------------------------------------------------------------------------------------
# Standalone probes: things that cannot be asserted from inside a test process because the
# failure mode kills the process.
# ------------------------------------------------------------------------------------------
add_executable(proteus_nesting_probe "${CMAKE_CURRENT_SOURCE_DIR}/probes/nesting_probe.cpp")
target_link_libraries(proteus_nesting_probe PRIVATE proteus_qa_support)
target_compile_options(proteus_nesting_probe PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

add_test(NAME "nested LIST chunks at depth 1000 do not crash the reader"
         COMMAND proteus_nesting_probe 1000)
set_tests_properties("nested LIST chunks at depth 1000 do not crash the reader"
                     PROPERTIES TIMEOUT 60 LABELS "malformed")

# KNOWN DEFECT, reported not fixed (src/core belongs to another agent).
# forEachList (src/core/src/Bank.cpp:29) recurses once per nested LIST with no depth limit.
# Measured on macOS arm64, Release -O3, main thread, 8 MB stack: depth 18,000 (216,108 bytes)
# loads; depth 18,500 (222,108 bytes) SIGSEGVs. About 440 bytes of stack per level, so a
# 512 KB worker stack dies at roughly 1,100 levels — a 13 KB file.
#
# --find-limit bisects in forked children for the shallowest nesting depth that kills the reader,
# and exits non-zero when it finds one. WILL_FAIL inverts that, so this entry passes while the
# defect stands. It must be a search rather than a fixed depth: the boundary moves with whatever
# stack the launcher gives the process, and an earlier fixed-depth version of this test crashed
# from a shell and passed under ctest.
#
# When the recursion is capped, --find-limit finds no boundary, exits 0, WILL_FAIL turns that
# into a failure, and that is the signal to delete this entry.
# FIXED: the recursion is now capped, so --find-limit finds no crashing depth and exits 0.
# The WILL_FAIL inversion is retired and the probe stays as an ordinary gate: if nesting ever
# becomes unbounded again it will find a boundary, exit non-zero, and fail here.
add_test(NAME "nested LIST chunks do not overflow the stack at any depth"
         COMMAND proteus_nesting_probe --find-limit)
set_tests_properties("nested LIST chunks do not overflow the stack at any depth"
                     PROPERTIES TIMEOUT 300 LABELS "malformed")

# "Is the FIRST note of the process real-time clean?" needs its own process: one-time lazy
# initialisation is paid once, so inside a shared test binary whichever case runs first hides it.
add_executable(proteus_first_note_probe
    "${CMAKE_CURRENT_SOURCE_DIR}/probes/first_note_probe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/support/RtCheckNewDelete.cpp")
target_link_libraries(proteus_first_note_probe PRIVATE proteus_rtcheck proteus_qa_support)
target_compile_options(proteus_first_note_probe PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

# VoiceEngine::noteOn reaches a function-local static with a runtime initialiser
# (src/core/src/Envelope.cpp:43). Whether that costs a lock on the audio thread turns out to
# depend on the compiler, so this is registered two different ways and both of them are real:
#
#   AppleClang keeps the lazy guard, so the first note of the process takes
#   __cxa_guard_acquire. That is the defect, on the primary platform. --expect-defect inverts
#   inside the probe (not via WILL_FAIL, so that "this platform cannot measure it" stays
#   distinguishable from "it passed"), and the entry flips when the defect is fixed.
#
#   GCC constant-folds 1.0f - std::exp(-kEnvCurve) and emits no guard at all, so the first note
#   is genuinely clean there and the plain probe is an ordinary gate that must pass.
#
# Measured, not assumed: CI showed macOS dirty and both Linux jobs clean with the guard
# confirmed observable on each, which is the probe's own self-check talking.
# FIXED on every platform. The probe self-checks that lazy-static initialisation is observable
# here before it reports clean, so a pass means "measured and clean", never "could not measure".
# One gate now, no platform split and no --expect-defect inversion.
add_test(NAME "the first noteOn of a process is real-time clean"
         COMMAND proteus_first_note_probe)
set_tests_properties("the first noteOn of a process is real-time clean"
                     PROPERTIES TIMEOUT 120 LABELS "rt")

add_executable(proteus_soak_probe "${CMAKE_CURRENT_SOURCE_DIR}/probes/soak_probe.cpp")
target_link_libraries(proteus_soak_probe PRIVATE proteus_qa_support)
target_compile_options(proteus_soak_probe PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

# A short soak on every push: enough to catch a leak that grows per load, not a substitute for
# the hours-long run in scripts/qa/run-soak.sh.
if(DEFINED PROTEUS_TEST_BANKS)
    add_test(NAME "soak: 150 bank loads, RSS must stay flat"
             COMMAND proteus_soak_probe --iterations 150 --banks "${PROTEUS_TEST_BANKS}"
                     --max-growth-mb 24 --quiet)
else()
    add_test(NAME "soak: 150 bank loads, RSS must stay flat"
             COMMAND proteus_soak_probe --iterations 150 --max-growth-mb 8 --quiet)
endif()
set_tests_properties("soak: 150 bank loads, RSS must stay flat"
                     PROPERTIES TIMEOUT 900 LABELS "soak")

# ------------------------------------------------------------------------------------------
# Fuzzing
# ------------------------------------------------------------------------------------------
add_subdirectory(fuzz)

# The plugin-side suite needs JUCE, so it only exists when the plugin is being built.
if(PROTEUS_BUILD_PLUGIN)
    add_subdirectory(plugin)
endif()
