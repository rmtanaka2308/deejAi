#include "ClipFades.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Effective fades preserve the stored ratio and fit the clip", "[fades]")
{
    deejai::Clip clip;
    clip.lengthSamples = 1001;
    clip.fadeInBeats = 1;
    clip.fadeOutBeats = 3;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{250, 751});
    clip.fadeInBeats = 0;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{0, 1001});
    clip.fadeInBeats = 0.01;
    clip.fadeOutBeats = 0.02;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{240, 480});
    clip.lengthSamples = 1;
    clip.fadeInBeats = clip.fadeOutBeats = 1;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{1, 0});
}
