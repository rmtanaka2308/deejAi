// The engine with the real stretcher and the real cache, joined the way the app will do it (#69).
#include "PlaybackFixture.h"
#include "StretchCache.h"
#include <catch2/catch_test_macros.hpp>
#include <numbers>
#include <thread>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;
namespace fs = std::filesystem;

constexpr double songBpm = 128.7;
constexpr int songBeats = 30;
constexpr double songBeat = 60.0 * rate / songBpm;

// A song at 128.7 BPM with a short burst of 2 kHz on every beat, imported in a project folder with its cache.
struct StretchedSong
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File folder =
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("deejai-" + juce::Uuid().toString());
    std::map<double, std::shared_ptr<const media::CachedStretch>> ready;
    ProjectSnapshot project;
    const Id media = generateId();
    std::vector<float> original = std::vector<float>(std::size_t((songBeats + 1) * songBeat));
    PlaybackEngine engine{[this](const std::string &path) { return toPath(folder.getChildFile(path)); }, block,
                          [this](const Id &, double speed) -> std::optional<StretchedFile> {
                              const auto file = ready.find(speed);
                              if (file == ready.end())
                                  return std::nullopt;
                              return StretchedFile{file->second->path, file->second};
                          }};

    StretchedSong()
    {
        REQUIRE(folder.createDirectory());
        for (int beat = 0; beat < songBeats; ++beat)
            for (int i = 0; i < rate / 50; ++i)
            {
                const double t = double(i) / rate;
                original[std::size_t(std::llround(beat * songBeat)) + i] = float(
                    0.5 * std::min(1.0, t / 0.0005) * std::exp(-t / 0.003) * std::sin(4000 * std::numbers::pi * t));
            }
        std::unique_ptr<juce::OutputStream> stream(folder.getChildFile("song.wav").createOutputStream().release());
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}
                        .withSampleRate(rate)
                        .withNumChannels(1)
                        .withBitsPerSample(32)
                        .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        REQUIRE(writer);
        const float *channels[]{original.data()};
        REQUIRE(writer->writeFromFloatArrays(channels, 1, int(original.size())));
        writer.reset();
        project.id = generateId();
        project.media.push_back({media, "song.wav", "sha256:song", std::int64_t(original.size())});
    }
    ~StretchedSong()
    {
        ready.clear();
        folder.deleteRecursively();
    }

    void prepare(double speed, std::uint64_t limit = 1 << 30)
    {
        media::StretchCacheOptions options;
        options.sourcePath = toPath(folder.getChildFile("song.wav"));
        options.cacheDirectory = toPath(folder.getChildFile("cache"));
        options.speedRatio = speed;
        options.maxCacheBytes = limit;
        const auto result = media::prepareStretchedWav(options);
        REQUIRE(result.status == media::StretchStatus::Ok);
        ready[speed] = result.file;
    }
};

// Where a burst near a place rises through half of its level, measured over windows of 0.5 ms.
double onset(const std::vector<float> &audio, double near)
{
    constexpr int window = rate / 2000, reach = rate / 50;
    const auto first = std::llround(near) - reach;
    std::vector<double> energy;
    for (auto at = first; at < first + 2 * reach; ++at)
    {
        double sum = 0;
        for (auto i = at - window / 2; i < at + window / 2; ++i)
            sum += i < 0 || i >= std::int64_t(audio.size()) ? 0 : std::pow(audio[std::size_t(i)], 2);
        energy.push_back(std::sqrt(sum));
    }
    const auto top = std::ranges::max_element(energy);
    REQUIRE(*top > 0.05);
    auto at = std::size_t(top - energy.begin());
    while (at > 0 && energy[at] > *top / 2)
        --at;
    return double(first + std::int64_t(at)) + (*top / 2 - energy[at]) / (energy[at + 1] - energy[at]);
}

TEST_CASE_METHOD(StretchedSong, "Every beat of a stretched song is heard within 1 ms of its place in the project",
                 "[stretched]")
{
    // At the tempo of the project and faster than it.
    const double slow = 0.963480963, fast = 1.21;
    prepare(slow);
    prepare(fast);
    project.tempo.bpm = 124;
    const int cut = int(12.3 * songBeat), offset = int(2.4 * songBeat);
    project.tracks.push_back({generateId(), "Slow", {}, {}, {}});
    const auto place = [&](Tempo tempo) {
        project.tempo = tempo;
        const double startBeat = 1.7, beat = 60.0 * rate / tempo.bpm;
        // Two parts of a divided clip, with fades at the ends.
        project.tracks[0].clips = {
            {generateId(), media, startBeat, cut - offset, offset, 2, 0, slow},
            {generateId(), media, startBeat + (cut - offset) / slow / beat, int(12 * songBeat), cut, 0, 2, slow}};
        engine.apply(project);
        for (const auto &song : engine.stretched())
            CHECK(song.status == MediaStatus::ready);
        const double start = startBeat * beat;
        const auto audio = engine.render(0, int(start + 22 * songBeat / slow))[0];
        double worst = 0;
        // Beats 5 to 21 are away from the silent ends of the fades.
        for (int number = 5; number <= 21; ++number)
        {
            const double source = double(std::llround(number * songBeat));
            const double wanted = start + (source - offset) / slow;
            // The burst takes a moment to rise. Measuring the original too leaves that out.
            const double error = onset(audio, wanted) - wanted - (onset(original, source) - source);
            worst = std::max(worst, std::abs(error) * 1000 / rate);
        }
        CAPTURE(tempo.bpm, worst);
        // The limit of issue #70. The engine rounds to a sample (0.02 ms). The rest is the stretcher, which the ADR
        // 0009 measured at up to 0.25 ms.
        CHECK(worst < 1.0);
    };
    place({124});
    place({117.3});

    // The other speed on its own, so that no burst hides another.
    project.tracks[0].clips = {{generateId(), media, 0.5, int(28 * songBeat), 0, 0, 0, fast}};
    engine.apply(project);
    const double start = 0.5 * 60 * rate / project.tempo.bpm;
    const auto audio = engine.render(0, int(start + 28 * songBeat / fast))[0];
    double worst = 0;
    for (int number = 1; number < 27; ++number)
    {
        const double source = double(std::llround(number * songBeat)), wanted = start + source / fast;
        const double error = onset(audio, wanted) - wanted - (onset(original, source) - source);
        worst = std::max(worst, std::abs(error) * 1000 / rate);
    }
    CAPTURE(worst);
    CHECK(worst < 1.0);
}

TEST_CASE_METHOD(StretchedSong, "The cache only deletes a song after the engine has closed it, with the sound playing",
                 "[stretched]")
{
    prepare(0.97);
    const auto first = ready.at(0.97)->path;
    project.tracks.push_back({generateId(), "Now", {}, {}, {{generateId(), media, 0, 28 * int(songBeat)}}});
    project.tracks.push_back(
        {generateId(), "Next", {}, {}, {{generateId(), media, 60, 10 * int(songBeat), 0, 0, 0, 0.97}}});
    engine.apply(project);
    engine.prepare();
    engine.play();
    std::jthread card([&](std::stop_token token) {
        float left[block], right[block];
        while (!token.stop_requested())
        {
            engine.process(left, right);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    pump(200);
    // The app wants another speed for the next song. Until the engine lets go of the old one, the cache is over its
    // limit rather than without a file that may be heard.
    ready.clear();
    prepare(1.03, 1);
    CHECK(fs::exists(first));
    project.tracks[1].clips.front().speed = 1.03;
    engine.apply(project);
    // Each preparation cleans the folder. Nothing else tells the cache that the file is free.
    CHECK(waitUntil(
        [&] {
            pump(500);
            prepare(1.03, 1);
            return !fs::exists(first);
        },
        15000));
    CHECK(fs::exists(ready.at(1.03)->path));
    CHECK(engine.stretched().size() == 1);
    CHECK(engine.position().state == PlaybackEngine::State::playing);
}
} // namespace
