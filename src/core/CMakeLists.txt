# proteus_core: no JUCE, no juce:: types, no audio-thread allocation.
add_library(proteus_core STATIC
    src/placeholder.cpp
)
target_include_directories(proteus_core PUBLIC include)
target_compile_options(proteus_core PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>)
