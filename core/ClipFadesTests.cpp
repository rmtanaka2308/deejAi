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

TEST_CASE("Effective fades fit the time a stretched clip is heard", "[fades]")
{
    // One beat is 24000 samples. The song has 96000, heard for 120000 at 0.8 and for 64000 at 1.5.
    deejai::Clip clip;
    clip.lengthSamples = 96000;
    clip.fadeInBeats = 1;
    clip.fadeOutBeats = 3;
    clip.speed = 0.8;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{24000, 72000});
    clip.speed = 1.5;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{16000, 48000});
    // It is heard from frame 1 (2 / 1.5) to frame 669 (1003 / 1.5), one more than its length alone would give.
    clip.sourceOffsetSamples = 2;
    clip.lengthSamples = 1001;
    CHECK(deejai::effectiveFades(clip, 48000, 120) == deejai::ClipFades{167, 501});
}
