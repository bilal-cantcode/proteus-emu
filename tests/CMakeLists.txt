add_executable(proteus_tests unit/test_placeholder.cpp)
target_link_libraries(proteus_tests PRIVATE proteus_core Catch2::Catch2WithMain)
include(Catch)
catch_discover_tests(proteus_tests)
