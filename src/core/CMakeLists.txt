# proteus_core: no JUCE, no juce:: types, no audio-thread allocation.
#
# Sources are discovered, not listed. Several engineers add files here in parallel;
# a hand-maintained list means every one of them edits this file and they collide.
file(GLOB_RECURSE PROTEUS_CORE_SOURCES CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
file(GLOB_RECURSE PROTEUS_CORE_HEADERS CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/include/proteus/*.h")

add_library(proteus_core STATIC ${PROTEUS_CORE_SOURCES} ${PROTEUS_CORE_HEADERS})
target_include_directories(proteus_core PUBLIC include)
target_compile_options(proteus_core PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>)

# Tests need to know where the user's banks are. Never baked into a shipped build.
if(DEFINED PROTEUS_TEST_BANKS)
    target_compile_definitions(proteus_core PUBLIC PROTEUS_TEST_BANKS="${PROTEUS_TEST_BANKS}")
endif()
