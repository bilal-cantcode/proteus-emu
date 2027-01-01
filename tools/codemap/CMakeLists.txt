# proteus-codemap: which presets carry which stored filter code. For closing ADR 0003 part 1.
add_executable(proteus-codemap main.cpp)
target_link_libraries(proteus-codemap PRIVATE proteus_core)
target_compile_options(proteus-codemap PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)
