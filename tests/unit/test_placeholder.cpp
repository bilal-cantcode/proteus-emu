#include <catch2/catch_test_macros.hpp>
namespace proteus { int version(); }
TEST_CASE("core links") { REQUIRE(proteus::version() == 1); }
