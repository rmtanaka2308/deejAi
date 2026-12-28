// Splitting the song in segments and joining the stems (#435), with false models.
#include "Separation.h"
#include "TestSong.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

using namespace deejai::separator;

namespace
{
struct FunctionModel final : SegmentModel
{
    std::function<void(int, std::span<const float>, std::span<float>)> answer;
    int segments = 0;

    void run(std::span<const float> mix, std::span<float> stems) override
    {
        REQUIRE(mix.size() == 2 * kSegmentFrames);
        REQUIRE(stems.size() == kStems * mix.size());
        answer(segments++, mix, stems);
    }
};

void gains(int, std::span<const float> mix, std::span<float> stems)
{
    for (std::size_t i = 0; i < stems.size(); ++i)
        stems[i] = test::kGains[i / mix.size()] * mix[i % mix.size()];
}

struct Separated
{
    std::array<std::vector<float>, kStems> stems;
    std::vector<double> progress;
    std::int64_t mostWaiting = 0; // frames read and not yet written
};

Separated run(const test::Song &song, SegmentModel &model, std::optional<deejai::SampleRange> part = {})
{
    Separated result;
    std::size_t taken = 0;
    separate(
        song.frames(), song.channels, part.value_or(deejai::SampleRange{0, song.frames()}),
        [&](std::int64_t first, std::span<float> block) {
            // Only the start of the song may be passed over.
            const auto start = static_cast<std::size_t>(first * song.channels);
            REQUIRE((start == taken || (part && taken == 0)));
            taken = start;
            // Never asks for more than the song has.
            REQUIRE(taken + block.size() <= song.samples.size());
            std::copy_n(song.samples.data() + taken, block.size(), block.data());
            taken += block.size();
        },
        model,
        [&](std::span<const std::span<const float>, kStems> blocks) {
            result.mostWaiting =
                std::max(result.mostWaiting, static_cast<std::int64_t>(taken - result.stems[0].size()) / song.channels);
            for (std::size_t i = 0; i < kStems; ++i)
            {
                REQUIRE(blocks[i].size() == blocks[0].size());
                result.stems[i].insert(result.stems[i].end(), blocks[i].begin(), blocks[i].end());
            }
        },
        [&](double value) { result.progress.push_back(value); });
    CHECK((part || taken == song.samples.size()));
    return result;
}
} // namespace

TEST_CASE("Every stem has the frames of the song, in their place, for any length", "[segments]")
{
    // Around one segment, around a step, and a last piece of only 6615 frames.
    for (const std::int64_t frames : {std::int64_t{1}, std::int64_t{1000}, kSegmentStep, kSegmentStep + 1,
                                      kSegmentFrames - 1, kSegmentFrames, kSegmentFrames + 1, 5 * kSegmentStep + 6615})
        for (const int channels : {1, 2})
        {
            CAPTURE(frames, channels);
            const auto song = test::noise(frames, channels);
            FunctionModel model;
            model.answer = gains;
            const auto result = run(song, model);
            CHECK(model.segments == (frames + kSegmentStep - 1) / kSegmentStep);
            for (std::size_t stem = 0; stem < kStems; ++stem)
            {
                REQUIRE(result.stems[stem].size() == song.samples.size());
                double worst = 0;
                for (std::size_t i = 0; i < song.samples.size(); ++i)
                    worst =
                        std::max<double>(worst, std::abs(result.stems[stem][i] - test::kGains[stem] * song.samples[i]));
                // Two float weights that add up to one. The stem goes up to 1.
                CHECK(worst < 1e-6);
            }
        }
}

TEST_CASE("Any part of a song of any length has the samples that the whole song has there, bit by bit", "[segments]")
{
    // Shorter than a segment, a little longer, and with two centred segments at the end (#537).
    for (const auto &[frames, channels] :
         {std::pair{std::int64_t{1000}, 2}, {kSegmentFrames + 1, 1}, {3 * kSegmentStep + 6615, 2}})
    {
        const auto song = test::noise(frames, channels);
        FunctionModel model;
        // Each sample also depends on another one of the segment, so on where the segment is.
        model.answer = [](int segment, std::span<const float> mix, std::span<float> stems) {
            gains(segment, mix, stems);
            for (std::size_t i = 0; i < stems.size(); ++i)
                stems[i] += mix[mix.size() - 1 - i % mix.size()] / 2;
        };
        const auto whole = run(song, model);
        for (const auto &part :
             {deejai::SampleRange{0, 1}, {frames - 1, frames}, {0, frames}, {frames / 3, frames / 2}})
        {
            CAPTURE(frames, part.startSample, part.endSample);
            const auto result = run(song, model, part);
            for (std::size_t stem = 0; stem < kStems; ++stem)
                CHECK(std::ranges::equal(result.stems[stem],
                                         std::span(whole.stems[stem])
                                             .subspan(static_cast<std::size_t>(part.startSample * channels),
                                                      static_cast<std::size_t>(part.length() * channels))));
        }
    }
    FunctionModel model;
    const auto song = test::noise(1000, 2);
    for (const auto &outside : {deejai::SampleRange{-1, 10}, {990, 1001}, {20, 10}})
        CHECK_THROWS_AS(run(song, model, outside), std::invalid_argument);
    CHECK(model.segments == 0);
}

TEST_CASE("The joint between two segments cannot be heard", "[segments]")
{
    // Each segment disagrees with its neighbours by 0.2, which would click if one simply followed the other.
    test::Song silence;
    silence.samples.resize(2 * (4 * kSegmentStep + 100));
    FunctionModel model;
    model.answer = [](int segment, std::span<const float>, std::span<float> stems) {
        std::ranges::fill(stems, segment % 2 ? 0.1f : -0.1f);
    };
    const auto result = run(silence, model);

    const auto &stem = result.stems[2];
    double jump = 0;
    for (std::size_t i = 2; i < stem.size(); ++i)
        jump = std::max<double>(jump, std::abs(stem[i] - stem[i - 2]));
    // Spread evenly over the 85995 shared frames it is 2.4e-6 for each one, about -112 dB. The rest is rounding.
    CHECK(jump < 3e-6);
    // It did go from one to the other.
    CHECK(stem.front() == Catch::Approx(-0.1));
    CHECK(stem[2 * 300000] == Catch::Approx(-0.1 + 0.2 * (300000 - kSegmentStep) / 85995.0).margin(1e-4));
    CHECK(stem[2 * 400000] == Catch::Approx(0.1));
}

TEST_CASE("The last segment is centred, with the song before it and silence after it", "[segments]")
{
    // As in TensorChunk.padded of Demucs. Silence on the left would change what the model hears.
    constexpr std::int64_t rest = 6615;
    const auto song = test::noise(3 * kSegmentStep + rest, 2);
    std::vector<float> last;
    FunctionModel model;
    model.answer = [&](int segment, std::span<const float> mix, std::span<float> stems) {
        if (segment == 3)
            last.assign(mix.begin(), mix.end());
        gains(segment, mix, stems);
    };
    run(song, model);

    REQUIRE(last.size() == 2 * kSegmentFrames);
    const auto start = 3 * kSegmentStep - (kSegmentFrames - rest) / 2;
    std::int64_t wrong = 0;
    for (std::int64_t i = 0; i < kSegmentFrames; ++i)
        for (std::int64_t channel = 0; channel < 2; ++channel)
        {
            const auto at = start + i;
            const float expected = at < song.frames() ? song.samples[static_cast<std::size_t>(2 * at + channel)] : 0.0f;
            wrong += last[static_cast<std::size_t>(channel * kSegmentFrames + i)] != expected;
        }
    CHECK(wrong == 0);
}

TEST_CASE("A mono song reaches both sides of the model, and the stem is the mean of the two", "[segments]")
{
    const auto song = test::noise(1000, 1);
    FunctionModel model;
    model.answer = [](int, std::span<const float> mix, std::span<float> stems) {
        const auto half = mix.size() / 2;
        CHECK(std::equal(mix.begin(), mix.begin() + half, mix.begin() + half));
        for (std::size_t i = 0; i < stems.size(); ++i)
            stems[i] = (i / half % 2 ? 0.5f : 1.0f) * mix[i % mix.size()];
    };
    const auto result = run(song, model);
    REQUIRE(result.stems[0].size() == song.samples.size());
    double worst = 0;
    for (std::size_t i = 0; i < song.samples.size(); ++i)
        worst = std::max<double>(worst, std::abs(result.stems[0][i] - 0.75f * song.samples[i]));
    CHECK(worst < 1e-6);
}

TEST_CASE("A long song does not stay in memory, and the progress only grows until 1", "[segments]")
{
    test::Song song;
    song.channels = 1;
    song.samples.resize(20 * kSegmentStep);
    FunctionModel model;
    model.answer = gains;
    const auto result = run(song, model);
    CHECK(result.mostWaiting <= 2 * kSegmentFrames);
    REQUIRE(result.progress.size() == 20);
    CHECK(std::ranges::is_sorted(result.progress));
    CHECK(result.progress.front() > 0);
    CHECK(result.progress.front() < 0.1);
    CHECK(result.progress.back() == 1.0);
}

TEST_CASE("What the model answers must be finite", "[segments]")
{
    const auto song = test::noise(2 * kSegmentStep, 2);
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
    {
        FunctionModel model;
        model.answer = [&](int segment, std::span<const float> mix, std::span<float> stems) {
            gains(segment, mix, stems);
            if (segment == 1)
                stems[kSegmentFrames / 2] = bad;
        };
        CHECK_THROWS_AS(run(song, model), std::runtime_error);
    }
}

TEST_CASE("An empty song ends right away, without asking the model", "[segments]")
{
    test::Song song;
    FunctionModel model;
    const auto result = run(song, model);
    CHECK(model.segments == 0);
    CHECK(result.stems[0].empty());
    CHECK(result.progress == std::vector<double>{1.0});
}
