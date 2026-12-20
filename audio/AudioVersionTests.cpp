#include "AudioVersion.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Audio reports the pinned Tracktion runtime version")
{
    // The pinned commit reports an older version than VERSION.md (see THIRD_PARTY.md).
    REQUIRE(deejai::tracktionVersion() == "Tracktion Engine v3.1.0");
}
