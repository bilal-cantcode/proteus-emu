# Same reasoning as src/core: discovered, not listed, so parallel work never collides.
file(GLOB PROTEUS_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp")

add_executable(proteus_tests ${PROTEUS_TEST_SOURCES})
target_link_libraries(proteus_tests PRIVATE proteus_core Catch2::Catch2WithMain)
target_compile_options(proteus_tests PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)
if(DEFINED PROTEUS_TEST_BANKS)
    target_compile_definitions(proteus_tests PRIVATE PROTEUS_TEST_BANKS="${PROTEUS_TEST_BANKS}")
endif()
include(Catch)
catch_discover_tests(proteus_tests)

# The plugin-side suite needs JUCE, so it only exists when the plugin is being built.
if(PROTEUS_BUILD_PLUGIN)
    add_subdirectory(plugin)
endif()
