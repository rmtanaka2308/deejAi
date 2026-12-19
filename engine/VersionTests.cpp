#include "Version.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Version displays all three numeric components in order")
{
    const deejai::Version version{12, 0, 34};
    REQUIRE(version.toString() == "12.0.34");
}

TEST_CASE("App version matches the version declared in CMake")
{
    REQUIRE(deejai::appVersion().toString() == EXPECTED_VERSION);
}
