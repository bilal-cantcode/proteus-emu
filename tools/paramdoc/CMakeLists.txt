# Generates docs/01-parameters.md from src/core/include/proteus/ParameterIds.h.
# The document claims to be generated; this target is what makes that true.
add_executable(paramdoc main.cpp)
target_link_libraries(paramdoc PRIVATE proteus_core)
target_compile_options(paramdoc PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>)
