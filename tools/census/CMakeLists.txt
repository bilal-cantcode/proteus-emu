# proteus-census: regenerates tests/golden/bank-census.json. Counts only, never content.
add_executable(proteus-census main.cpp)
target_link_libraries(proteus-census PRIVATE proteus_core)
target_compile_options(proteus-census PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)
