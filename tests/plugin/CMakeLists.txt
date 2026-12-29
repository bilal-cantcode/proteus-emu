# Tests for the plugin tree's non-GUI logic: the pattern index and its derived facets.
#
# Separate from tests/unit because these need JUCE, and tests/unit must stay JUCE-free so the core
# suite runs headlessly with no display (ADR 0001). Only juce_core and juce_events are linked —
# nothing here constructs a Component — so this suite also runs headlessly.
file(GLOB PROTEUS_PLUGIN_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

add_executable(proteus_ui_tests
    ${PROTEUS_PLUGIN_TEST_SOURCES}
    "${CMAKE_SOURCE_DIR}/src/plugin/ArpLibrary.cpp")

target_include_directories(proteus_ui_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/plugin")

target_link_libraries(proteus_ui_tests PRIVATE
    proteus_core
    Catch2::Catch2WithMain
    juce::juce_core
    juce::juce_events
    juce::juce_recommended_config_flags)

target_compile_definitions(proteus_ui_tests PRIVATE
    JUCE_STANDALONE_APPLICATION=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)

target_compile_options(proteus_ui_tests PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

if(DEFINED PROTEUS_TEST_BANKS)
    target_compile_definitions(proteus_ui_tests PRIVATE PROTEUS_TEST_BANKS="${PROTEUS_TEST_BANKS}")
endif()

catch_discover_tests(proteus_ui_tests)
