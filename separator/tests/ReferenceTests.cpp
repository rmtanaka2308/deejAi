// The whole program against the original in PyTorch (#435, ADR 0015). It needs the official weights, which are for
// personal use and never go to the repository nor to CI, so it runs only where DEEJAI_STEM_REFERENCE is the folder of
// the risk test, with its weights, its song made by code and the stems that PyTorch made of it.
#include "Program.h"
#include "TestSupport.h"

#include "MediaImporter.h"
#include "PlatformFile.h"
#include "SeparatorProgram.h"
#include "StemCache.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>

using namespace deejai::separator;

namespace
{
std::filesystem::path referenceFolder()
{
    const auto folder = juce::SystemStats::getEnvironmentVariable("DEEJAI_STEM_REFERENCE", {}).toStdString();
    if (folder.empty())
        SKIP("DEEJAI_STEM_REFERENCE is not set");
    // From here on, a file that is missing is a failure.
    return deejai::media::detail::utf8ToPath(folder);
}

struct Difference
{
    double worst = 0, typical = 0;
};
Difference differenceOf(std::span<const float> one, std::span<const float> other)
{
    REQUIRE(one.size() == other.size());
    Difference difference;
    for (std::size_t i = 0; i < one.size(); ++i)
    {
        const double at = double{one[i]} - other[i];
        difference.worst = std::max(difference.worst, std::abs(at));
        difference.typical += at * at;
    }
    difference.typical = std::sqrt(difference.typical / static_cast<double>(one.size()));
    return difference;
}

constexpr auto kWeights = "cache/torch/hub/checkpoints/955717e8-8726e21a.th";
} // namespace

TEST_CASE("The stems are those of the original", "[reference]")
{
    const auto root = referenceFolder();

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

    const auto finished = test::RunningProgram(test::separatorProgram(),
                                               {"--weights", test::utf8(root / kWeights), "--input",
                                                test::utf8(in.path() / "song.wav"), "--output", test::utf8(out.path())})
                              .finish();
    INFO((finished.lines.empty() ? std::string() : finished.lines.back()));
    REQUIRE(finished.code == 0);

    for (std::size_t stem = 0; stem < names.size(); ++stem)
    {
        CAPTURE(names[stem]);
        const auto separated = test::readWav(out.path() / (names[stem] + ".wav"));
        REQUIRE(separated.samples.size() == expected[stem].samples.size());
        const auto [worst, typical] = differenceOf(std::span(separated.samples).subspan(2 * shared),
                                                   std::span(expected[stem].samples).subspan(2 * shared));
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

// #537. All the way that a song goes in the app: the rate of the project and back, the segments, the volume and the
// 16 bits of the cache.
TEST_CASE("A part that is separated alone sounds as the same part of the whole song", "[reference]")
{
    namespace media = deejai::media;
    const auto root = referenceFolder();
    const test::TempFolder folder;
    constexpr int rate = 48000;
    // 45 s of the song made by code, played a little faster. Louder around second 4, outside of the part, so only the
    // whole song is turned down to fit in 16 bits.
    auto song = test::readWav(root / "audio/song_a_120bpm_Am_4min.wav", 60 * kSampleRate, 45 * rate);
    song.sampleRate = rate;
    for (std::size_t i = 0; i < 16 * rate; ++i)
        song.samples[i] *= static_cast<float>(2 - std::cos(std::numbers::pi * static_cast<double>(i / 2) / (4 * rate)));
    media::StemCacheOptions options;
    options.sourcePath = folder.path() / "song.wav";
    test::writeWav(options.sourcePath, song);
    options.cacheDirectory = folder.path() / "stems";
    options.separator =
        std::make_shared<media::SeparatorProgram>(media::detail::utf8ToPath(test::separatorProgram()), root / kWeights);
    options.maxCacheBytes = std::numeric_limits<std::uint64_t>::max();

    // 24.5 s, as in a mashup, from a place that is between two frames of the model.
    constexpr deejai::SampleRange asked{15 * rate + 123, 15 * rate + 123 + 49 * rate / 2};
    const auto separate = [&](std::optional<deejai::SampleRange> part) {
        options.part = part;
        const auto result = media::prepareStems(options);
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.stems);
        CHECK_FALSE(result.reused);
        return result.stems;
    };
    // The volume of the song again, and only what was asked for.
    const auto read = [&](const media::CachedStems &stems, std::size_t stem) {
        media::DecodeOptions decode;
        decode.sourcePath = stems.files[stem];
        decode.outputPath = folder.path() / "decoded.wav";
        decode.targetSampleRate = rate;
        REQUIRE(media::decodeToWav(decode).ok());
        const auto start = stems.part ? stems.part->startSample : 0;
        auto sound = test::readWav(decode.outputPath, asked.startSample - start, asked.length()).samples;
        std::filesystem::remove(decode.outputPath);
        for (auto &sample : sound)
            sample *= static_cast<float>(std::pow(10, -stems.gainDb / 20));
        return sound;
    };
    const auto part = separate(asked);
    REQUIRE(part->part);
    REQUIRE(part->part->contains(asked));
    const auto whole = separate({});
    CHECK_FALSE(whole->part);
    // Or the volumes would prove nothing.
    CHECK(part->gainDb > whole->gainDb + 3);

    for (std::size_t stem = 0; stem < media::kStemCount; ++stem)
    {
        CAPTURE(media::kStemNames[stem], whole->gainDb);
        const auto [worst, typical] = differenceOf(read(*part, stem), read(*whole, stem));
        CAPTURE(worst, typical);
        // With the segments and the filters of the whole song, the two are equal in 32 bits, bit by bit. What is left
        // is the rounding to 16 bits, half a step of each one, and the whole song was turned down by 8 dB: 5.4e-5 at
        // the worst instant and 2.4e-5 overall. With segments of its own, the part differed by 1e-1 and 3e-3.
        CHECK(worst < 1e-4);
        CHECK(typical < 5e-5);
    }
}
