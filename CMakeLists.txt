cmake_minimum_required(VERSION 3.22)

# MUST be set before project(): CMake reads these during compiler/platform detection,
# so setting them afterwards is silently ignored and you get a native-arch-only build.
if(APPLE)
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Build universal binaries")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
endif()

project(ProteusEmu VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(PROTEUS_BUILD_PLUGIN "Build the JUCE plugin targets" ON)
option(PROTEUS_BUILD_TESTS  "Build unit tests" ON)
option(PROTEUS_BUILD_TOOLS  "Build the CLI inspector" ON)

include(FetchContent)

# core is JUCE-free and must stay that way: it is the unit-testable engine.
add_subdirectory(src/core)

if(PROTEUS_BUILD_TOOLS)
    add_subdirectory(tools/inspect)
    add_subdirectory(tools/paramdoc)
    add_subdirectory(tools/census)
    add_subdirectory(tools/codemap)
endif()

if(PROTEUS_BUILD_PLUGIN)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        8.0.6
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(JUCE)
    add_subdirectory(src/plugin)
    # Renders the editor to PNG at exact sizes for the definition-of-done screenshots.
    add_subdirectory(tools/uishot)
    # The headless host rig: answers the lines of docs/11-live-performance.md that need the
    # plugin running under a host rather than a unit test.
    add_subdirectory(tools/hostrig)
endif()

if(PROTEUS_BUILD_TESTS)
    enable_testing()
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        v3.7.1
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(Catch2)
    add_subdirectory(tests)
endif()
