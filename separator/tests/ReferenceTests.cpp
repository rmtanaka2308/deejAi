// The whole program against the original in PyTorch (#435, ADR 0015). It needs the official weights, which are for
// personal use and never go to the repository nor to CI, so it runs only where DEEJAI_STEM_REFERENCE is the folder of
// the risk test, with its weights, its song made by code and the stems that PyTorch made of it.
#include "Program.h"
#include "TestSupport.h"

#include "PlatformFile.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>

using namespace deejai::separator;

TEST_CASE("The stems are those of the original", "[reference]")
{
    const auto folder = juce::SystemStats::getEnvironmentVariable("DEEJAI_STEM_REFERENCE", {}).toStdString();
    if (folder.empty())
        SKIP("DEEJAI_STEM_REFERENCE is not set");
    // From here on, a file that is missing is a failure.
    const auto root = deejai::media::detail::utf8ToPath(folder);

    // The last 17.7 s of the song are its last four segments, the final one with only 0.15 s of music.
    constexpr std::int64_t first = 38 * kSegmentStep;
    constexpr std::int64_t frames = 10'584'000 - first;
    // In the whole song, the segment before these also counts here.
    constexpr std::int64_t shared = kSegmentFrames - kSegmentStep;

    const test::TempFolder in, out;
    test::writeWav(in.path() / "song.wav", test::readWav(root / "audio/song_a_120bpm_Am_4min.wav", first, frames));
    std::vector<test::Song> expected;
    const std::vector<std::string> names{"vocals", "drums", "bass", "other"};
    for (const auto &name : names)
        expected.push_back(test::readWav(root / "out/stems_a_pytorch_cpu" / (name + ".wav"), first, frames));

    const auto finished =
        test::RunningProgram(test::separatorProgram(),
                             {"--weights", test::utf8(root / "cache/torch/hub/checkpoints/955717e8-8726e21a.th"),
                              "--input", test::utf8(in.path() / "song.wav"), "--output", test::utf8(out.path())})
            .finish();
    INFO((finished.lines.empty() ? std::string() : finished.lines.back()));
    REQUIRE(finished.code == 0);

    for (std::size_t stem = 0; stem < names.size(); ++stem)
    {
        CAPTURE(names[stem]);
        const auto separated = test::readWav(out.path() / (names[stem] + ".wav"));
        REQUIRE(separated.samples.size() == expected[stem].samples.size());
        double worst = 0, squares = 0;
        for (auto i = static_cast<std::size_t>(2 * shared); i < separated.samples.size(); ++i)
        {
            const double difference = double{separated.samples[i]} - expected[stem].samples[i];
            worst = std::max(worst, std::abs(difference));
            squares += difference * difference;
        }
        const double typical = std::sqrt(squares / static_cast<double>(separated.samples.size() - 2 * shared));
        CAPTURE(worst, typical);
        // The prototype had at most 1.2e-4 and 5e-6. Other processors round in another order, so about ten times that:
        // -60 dB at the worst instant and -86 dB overall, under what can be heard with the music. Filling the last
        // segment in the wrong way gives 3.6e-2 and 2.9e-4.
        CHECK(worst < 1e-3);
        CHECK(typical < 5e-5);
    }

    // The target of ADR 0015: 2.5 GiB, that is, 2560 MiB. It does not depend on the length of the song.
    const double peak = juce::JSON::parse(juce::String(finished.lines.back()))["peakBytes"];
    CHECK(peak < 2.5 * 1024 * 1024 * 1024);
}
