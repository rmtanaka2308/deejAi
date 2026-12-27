// Acceptance test for #482, from the suggestion to the sound: what suggestMashups chooses goes as it is to
// renderMashup. The other criteria are in media/tests/MashupTests.cpp.
#include "MashupSuggestions.h"

#include "FlacWriter.h"
#include "Mashup.h"
#include "TestMusic.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace
{
using namespace deejai::mix;
namespace media = deejai::media;
namespace fs = std::filesystem;
constexpr int rate = 48000;

struct Folder
{
    Folder()
    {
        fs::create_directories(path);
    }
    ~Folder()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    const fs::path path = fs::temp_directory_path() / ("deejai_mashup_" + deejai::generateId());
};

// A hit on each beat of music(), five times stronger on the first of each bar, equal or opposite on the two sides.
std::vector<float> hits(const media::AudioAnalysis &song, double hz, bool opposite)
{
    std::vector<float> sound(static_cast<std::size_t>(song.durationSamples) * 2);
    for (std::size_t beat = 0; beat < song.beats.beats.size(); ++beat)
        for (int i = 0; i < rate / 10; ++i)
        {
            const auto frame = static_cast<std::size_t>(song.beats.beats[beat] + i);
            if (frame * 2 + 1 >= sound.size())
                break;
            const double t = static_cast<double>(i) / rate;
            const auto value = static_cast<float>((beat % 4 == 0 ? 0.4 : 0.08) * std::exp(-t / 0.02) *
                                                  std::sin(2 * std::numbers::pi * hz * t));
            sound[frame * 2] += value;
            sound[frame * 2 + 1] += opposite ? -value : value;
        }
    return sound;
}

media::MashupPart part(const fs::path &file, const MashupExcerpt &excerpt, const media::AudioAnalysis &song,
                       const std::vector<float> &vocals)
{
    media::detail::FlacWriter writer;
    std::string error;
    REQUIRE((writer.open(file, rate, 2, {}, error) && writer.write(vocals, 1, error) && writer.publish(file, error)));
    auto stems = std::make_shared<media::CachedStems>();
    stems->files.fill(file);
    stems->sampleRate = rate;
    stems->channels = 2;
    stems->durationSamples = song.durationSamples;
    return {excerpt.startSample, excerpt.endSample, stems, song.audioSha256};
}

TEST_CASE("Both parts of a suggested mashup start on the first beat of a bar and stay together", "[mashupSound]")
{
    // At these speeds every beat falls on one of the 20 ms steps of the analysis, so the marks are exact. In real music
    // each mark, and so each cut, can be up to 10 ms away from the beat.
    const auto a = test::music("a", 125, "8B");
    auto b = test::music("b", 120, "3B");
    // B starts with a pickup of one beat, so the bars of the two songs do not start together.
    b.beats.downbeats.clear();
    for (std::size_t i = 1; i < b.beats.beats.size(); i += 4)
        b.beats.downbeats.push_back(b.beats.beats[i]);
    b.grid = media::buildBeatGrid(b.beats, b.keyEnergy.energy, b.durationSamples, b.sampleRate);
    const MashupSong songs[]{{"a", &a}, {"b", &b}};
    const auto pairs = suggestMashups(songs);
    REQUIRE(pairs.size() == 2);
    const auto &pair = pairs[0].voice.mediaId == "a" ? pairs[0] : pairs[1];
    REQUIRE(pair.reason.voiceSemitones == 1);

    const Folder folder;
    // The strong hits of B follow its own bars: its first beat is the last of a bar.
    auto shifted = b;
    shifted.beats.beats.erase(shifted.beats.beats.begin());
    const auto base = hits(shifted, 1000, true);
    media::MashupOptions options;
    options.voice = part(folder.path / "voice.flac", pair.voice, a, hits(a, 1000, false));
    options.backing = part(folder.path / "backing.flac", pair.backing, b, std::vector<float>(base.size()));
    options.backingSongPath = folder.path / "backing.wav";
    options.voiceSpeed = pair.reason.voiceSpeed;
    options.voiceSemitones = pair.reason.voiceSemitones;
    options.outputPath = folder.path / "mashup.wav";
    std::string error;
    {
        media::detail::WavWriter writer;
        bool rf64 = false;
        REQUIRE((writer.open(options.backingSongPath, rate, 2, 0xFFFFFFFFULL, {}, error) &&
                 writer.writeInterleavedFrames(base.data(), base.size() / 2, error) && writer.finalize(rf64, error) &&
                 writer.publishNoOverwrite(options.backingSongPath, error) == media::detail::PublishStatus::Ok));
    }

    const auto result = media::renderMashup(options);
    INFO((result.error ? result.error->message : ""));
    REQUIRE(result.status == media::MashupStatus::Ok);
    media::detail::WavReader reader;
    REQUIRE(reader.open(options.outputPath, 16384, error) == media::detail::WavOpenStatus::Ok);
    REQUIRE(reader.channels() == 2);
    REQUIRE(reader.frames() == pair.backing.endSample - pair.backing.startSample);
    CHECK(reader.frames() == 24 * rate);
    std::vector<float> heard(static_cast<std::size_t>(reader.frames()) * 2);
    REQUIRE(reader.readInterleaved(heard.data(), heard.size() / 2, error));

    // Energy of the voice and of the base in 60 ms from a point of the song.
    const auto energy = [&](double second) {
        std::array<double, 2> sum{};
        const auto first = static_cast<std::size_t>(std::llround(second * rate));
        for (auto frame = first; frame < first + static_cast<std::size_t>(rate * 6 / 100) && frame * 2 < heard.size();
             ++frame)
        {
            const double voice = (heard[frame * 2] + heard[frame * 2 + 1]) / 2.0;
            const double backing = (heard[frame * 2] - heard[frame * 2 + 1]) / 2.0;
            sum[0] += voice * voice;
            sum[1] += backing * backing;
        }
        return sum;
    };
    for (int beat = 0; beat + 4 <= 48; beat += 4)
        for (const std::size_t who : {0U, 1U})
        {
            CAPTURE(beat, who);
            const double strong = energy(beat * 0.5)[who];
            // In the source a strong hit has 25 times the energy of a weak one. The stretcher spreads the hits of the
            // voice a little, and 4 times already tells the first beat of the bar from the others.
            for (int weak = 1; weak < 4; ++weak)
                CHECK(strong > 4 * energy((beat + weak) * 0.5)[who]);
            // Right on the beat, and not between two of them.
            CHECK(strong > 10 * energy(beat * 0.5 + 0.25)[who]);
        }
}
} // namespace
