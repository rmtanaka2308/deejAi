// Acceptance tests for #577, part 1: the file of a song with the volume of each separated part along it (ADR 0016).
//
// Every part of the song here is a tone of its own, so what each sample must be is known without any separator. The
// "other" stem of the cache is a loud whistle that is not in the song. It must never be heard, because "other" is the
// song minus the other three.
#include "FlacWriter.h"
#include "ProjectModel.h"
#include "StemCache.h"
#include "StretchCacheInternal.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <numbers>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr int rate = 48000, channels = 2;
constexpr std::int64_t frames = 4 * rate;
constexpr std::uint64_t noLimit = std::numeric_limits<std::uint64_t>::max();

// The cache keeps the stems in 16 bits, so each sample of a stem is off by up to half a step, 1/65536, and by twice
// that after the 6 dB that these tests take from them are given back. An error in a stem is heard multiplied by its
// gain minus the one of "other", because "other" has the opposite error. With the volumes of these tests that adds up
// to 2 for the three stems together: 2 * 2 / 65536 = 6.1e-5. The rest is for the 32-bit samples of the files.
constexpr double tolerance = 6.5e-5;

// In the order of kStemNames. The last one is what is left of the song without the others.
double partAt(std::size_t part, std::int64_t frame, int channel)
{
    constexpr std::array hz{300.0, 700.0, 100.0, 1900.0};
    const double t = static_cast<double>(frame) / rate;
    return 0.15 * std::sin(2 * std::numbers::pi * hz[part] * (1 + 0.5 * channel) * t);
}

// The rule of the ADR, written again: a straight line in dB, the nearest point outside of them, and silence at -120.
double gainAt(const StemLevels &levels, std::size_t part, std::int64_t frame)
{
    const auto it = levels.find(std::string(kStemNames[part]));
    if (it == levels.end() || it->second.empty())
        return 1;
    const auto &points = it->second;
    double db = frame < points.front().sample ? points.front().db : points.back().db;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
        if (frame >= points[i].sample && frame < points[i + 1].sample)
            db = std::lerp(points[i].db, points[i + 1].db,
                           static_cast<double>(frame - points[i].sample) /
                               static_cast<double>(points[i + 1].sample - points[i].sample));
    return db <= -120 ? 0 : std::pow(10, db / 20);
}

std::int64_t at(double seconds)
{
    return std::llround(seconds * rate);
}

// The voice leaves and comes back, "other" dips and the bass gets louder, all between 1 s and 3 s.
StemLevels swapInTheMiddle()
{
    return {{"vocals", {{at(1), 0}, {at(1.5), -120}, {at(2.5), -120}, {at(3), 0}}},
            {"bass", {{at(2), 0}, {at(2.5), 6}, {at(3), 0}}},
            {"other", {{at(1.75), 0}, {at(2), -20}, {at(2.25), 0}}}};
}

std::string readFile(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Every file and folder, half-made ones included. Compare with double parentheses: trying to print audio as text stops
// the Debug build on Windows with a dialog.
std::map<std::string, std::string> everythingIn(const fs::path &directory)
{
    std::map<std::string, std::string> all;
    for (const auto &entry : fs::recursive_directory_iterator(directory))
        all[entry.path().lexically_relative(directory).generic_string()] =
            entry.is_directory() ? "folder" : readFile(entry.path());
    return all;
}

struct Song
{
    ScopedTempDir temp{"stem_mix"};
    fs::path wav = temp.path() / "song.wav", cache = temp.path() / "cache";
    std::vector<float> samples;

    Song()
    {
        for (std::int64_t frame = 0; frame < frames; ++frame)
            for (int channel = 0; channel < channels; ++channel)
            {
                double sum = 0;
                for (std::size_t part = 0; part < kStemCount; ++part)
                    sum += partAt(part, frame, channel);
                samples.push_back(static_cast<float>(sum));
            }
        writePcmWavFile(wav, rate, channels, samples, true);
    }

    // As StemCache keeps them.
    std::shared_ptr<CachedStems> stems(double gainDb = -6, std::optional<SampleRange> part = {}) const
    {
        static int made = 0;
        const auto folder = temp.path() / ("stems" + std::to_string(++made));
        fs::create_directories(folder);
        auto stems = std::make_shared<CachedStems>();
        stems->sampleRate = rate;
        stems->channels = channels;
        stems->durationSamples = frames;
        stems->gainDb = gainDb;
        stems->part = part;
        const auto range = stems->range();
        for (std::size_t i = 0; i < kStemCount; ++i)
        {
            std::vector<float> sound;
            for (auto frame = range.startSample; frame < range.endSample; ++frame)
                for (int channel = 0; channel < channels; ++channel)
                    sound.push_back(static_cast<float>(i == 3 ? 0.5 * std::sin(0.4 * static_cast<double>(frame))
                                                              : partAt(i, frame, channel)));
            stems->files[i] = folder / (std::string(kStemNames[i]) + ".flac");
            detail::FlacWriter writer;
            std::string error;
            if (!writer.open(stems->files[i], rate, channels, {}, error) ||
                !writer.write(sound, std::pow(10, gainDb / 20), error) || !writer.publish(stems->files[i], error))
                throw std::runtime_error("The stem could not be written: " + error);
        }
        return stems;
    }

    StretchCacheOptions request(StemLevels levels, std::shared_ptr<const CachedStems> stems, double speed = 1,
                                int semitones = 0) const
    {
        StretchCacheOptions options;
        options.sourcePath = wav;
        options.cacheDirectory = cache;
        options.speedRatio = speed;
        options.pitchSemitones = semitones;
        options.maxCacheBytes = noLimit;
        options.stemLevels = std::move(levels);
        options.stems = std::move(stems);
        return options;
    }

    // Compares every sample with the sum of the parts, each at its volume.
    void checkSound(const fs::path &path, const StemLevels &levels) const
    {
        const auto made = readWavWithJuce(path);
        REQUIRE(made.ok);
        REQUIRE(made.numFrames == frames);
        REQUIRE(made.channels == channels);
        double worst = 0;
        std::int64_t worstFrame = 0;
        for (std::int64_t frame = 0; frame < frames; ++frame)
            for (int channel = 0; channel < channels; ++channel)
            {
                double expected = 0;
                for (std::size_t part = 0; part < kStemCount; ++part)
                    expected += gainAt(levels, part, frame) * partAt(part, frame, channel);
                const auto error =
                    std::abs(made.interleaved[static_cast<std::size_t>(frame * channels + channel)] - expected);
                // A sample that is not a number is the worst of all.
                if (!(error <= worst))
                {
                    worst = std::isnan(error) ? std::numeric_limits<double>::infinity() : error;
                    worstFrame = frame;
                }
            }
        INFO("Worst at frame " << worstFrame);
        CHECK(worst <= tolerance);
    }
};
} // namespace

TEST_CASE("Each part follows its volume, and where nothing changes the song is the original, bit by bit", "[stemMix]")
{
    const Song song;
    SECTION("Only the middle changes")
    {
        const auto levels = swapInTheMiddle();
        for (const double gainDb : {0.0, -6.0})
        {
            CAPTURE(gainDb);
            auto request = song.request(levels, song.stems(gainDb));
            // The file does not depend on the stems, so in the same folder the second one would only find the first.
            request.cacheDirectory = song.temp.path() / ("cache" + std::to_string(gainDb));
            const auto made = prepareStretchedWav(request);
            REQUIRE(made.file);
            CHECK(made.file->durationSamples == frames);
            song.checkSound(made.file->path, levels);
            const auto sound = readWavWithJuce(made.file->path).interleaved;
            REQUIRE(sound.size() == song.samples.size());
            const auto same = [&](std::int64_t from, std::int64_t to) {
                return std::equal(sound.begin() + from * channels, sound.begin() + to * channels,
                                  song.samples.begin() + from * channels);
            };
            // No tolerance: with every part at 0 dB there is nothing to add to the original.
            CHECK(same(0, at(1) + 1));
            CHECK(same(at(3), frames));
        }
    }
    SECTION("Stems of only the part that changes are enough")
    {
        const auto levels = swapInTheMiddle();
        const auto made = prepareStretchedWav(song.request(levels, song.stems(-6, SampleRange{at(1), at(3)})));
        REQUIRE(made.file);
        song.checkSound(made.file->path, levels);
    }
    SECTION("One volume for the whole song: only the voice, no voice and nothing at all")
    {
        const std::vector<StemLevelPoint> silent{{at(2), -120}};
        for (const auto &levels :
             {StemLevels{{"drums", silent}, {"bass", silent}, {"other", silent}}, StemLevels{{"vocals", silent}},
              StemLevels{{"vocals", silent}, {"drums", silent}, {"bass", silent}, {"other", silent}}})
        {
            const auto made = prepareStretchedWav(song.request(levels, song.stems()));
            REQUIRE(made.file);
            song.checkSound(made.file->path, levels);
        }
    }
}

TEST_CASE("The same recipe is the same file, and any other recipe is another one", "[stemMix]")
{
    const Song song;
    const auto levels = swapInTheMiddle();
    const auto stems = song.stems();
    std::set<fs::path> paths;
    const auto make = [&](const StemLevels &wanted, double speed, int semitones) {
        CAPTURE(speed, semitones);
        const auto made = prepareStretchedWav(song.request(wanted, stems, speed, semitones));
        REQUIRE(made.file);
        CHECK_FALSE(made.reused);
        CHECK(paths.insert(made.file->path).second);
        return made.file;
    };
    const auto plain = make({}, 1.25, 0);
    const auto original = make(levels, 1, 0);
    const auto faster = make(levels, 1.25, 0);
    const auto both = make(levels, 1.25, 1);
    auto later = levels;
    ++later["vocals"][0].sample;
    make(later, 1.25, 0);
    auto louder = levels;
    louder["bass"][1].db = 5.5;
    make(louder, 1.25, 0);
    auto renamed = levels;
    std::swap(renamed["bass"], renamed["drums"]);
    renamed.erase("bass");
    make(renamed, 1.25, 0);

    // The parts are added up before the stretch, so this is only a stretch of the file at the original speed.
    for (const auto &[file, semitones] : {std::pair{faster, 0}, std::pair{both, 1}})
    {
        StretchOptions options;
        options.sourcePath = original->path;
        options.outputPath = song.temp.path() / ("expected" + std::to_string(semitones) + ".wav");
        options.speedRatio = 1.25;
        options.pitchSemitones = semitones;
        REQUIRE(stretchWav(options).ok());
        CHECK((readFile(file->path) == readFile(options.outputPath)));
    }

    const auto before = everythingIn(song.cache);
    // What is ready goes on being found after someone deletes the stems.
    const auto again = prepareStretchedWav(song.request(levels, nullptr, 1.25));
    REQUIRE(again.file);
    CHECK(again.reused);
    CHECK(again.file->path == faster->path);
    // Everything at 0 dB is the plain song, however it is written, and needs no stems.
    for (const auto &flat :
         {StemLevels{{"vocals", {}}}, StemLevels{{"vocals", {{0, 0}, {at(2), 0}}}, {"other", {{5, 0}}}}})
    {
        const auto same = prepareStretchedWav(song.request(flat, nullptr, 1.25));
        REQUIRE(same.file);
        CHECK(same.reused);
        CHECK(same.file->path == plain->path);
    }
    CHECK((everythingIn(song.cache) == before));
}

TEST_CASE("Without the parts, the disk, the memory or the patience, nothing is left and the reason is told",
          "[stemMix]")
{
    const Song song;
    const auto stems = song.stems();
    // The plain file of the song is ready, and stays whatever happens. There is no room for another.
    const auto plain = prepareStretchedWav(song.request({}, nullptr, 1.25));
    REQUIRE(plain.file);
    auto request = song.request(swapInTheMiddle(), stems, 1.25);
    auto before = everythingIn(song.temp.path());
    detail::StretchCacheHooks hooks;
    const auto check = [&](StretchStatus status, std::optional<StretchErrorCode> code = {}) {
        const auto result = detail::prepareStretchedWavWithHooks(request, hooks);
        CHECK(result.status == status);
        CHECK_FALSE(result.file);
        CHECK(result.error.has_value() == code.has_value());
        if (result.error && code)
            CHECK(result.error->code == *code);
        CHECK((everythingIn(song.temp.path()) == before));
    };

    SECTION("Cancelled, from the first time it asks to the last")
    {
        int polls = 0, cancelAt = 0;
        request.isCancelled = [&] { return ++polls == cancelAt; };
        auto elsewhere = request;
        elsewhere.cacheDirectory = song.temp.path() / "elsewhere";
        REQUIRE(prepareStretchedWav(elsewhere).file);
        const int total = polls;
        before = everythingIn(song.temp.path());
        REQUIRE(total > 100);
        for (int step = 0; step <= 12; ++step)
        {
            cancelAt = 1 + (total - 1) * step / 12;
            CAPTURE(cancelAt, total);
            polls = 0;
            check(StretchStatus::Cancelled);
            CHECK(polls == cancelAt); // It stops at the first yes.
        }
    }
    SECTION("The disk is full, at the start, halfway and at the end")
    {
        const auto size = static_cast<std::uint64_t>(fs::file_size(plain.file->path));
        for (const std::uint64_t bytes : {std::uint64_t{0}, size / 2, size - 1})
        {
            hooks.failWriteAfterBytes = bytes;
            check(StretchStatus::Error, StretchErrorCode::WriteFailed);
        }
    }
    SECTION("The memory is over halfway")
    {
        request.onProgress = [](double fraction) {
            if (fraction > 0.5)
                throw std::bad_alloc();
        };
        check(StretchStatus::Error, StretchErrorCode::NoMemory);
    }
    SECTION("There are no stems, or they do not reach all that changes")
    {
        request.stems = nullptr;
        check(StretchStatus::Error, StretchErrorCode::StemsMissing);
        request.stems = song.stems(-6, SampleRange{at(1), at(3) - rate / 10});
        before = everythingIn(song.temp.path());
        check(StretchStatus::Error, StretchErrorCode::StemsMissing);
    }
    SECTION("Someone deleted a stem, or it is damaged, or it is of another song")
    {
        fs::resize_file(stems->files[0], fs::file_size(stems->files[0]) / 2);
        before = everythingIn(song.temp.path());
        check(StretchStatus::Error, StretchErrorCode::StemsUnreadable);
        fs::remove(stems->files[0]);
        before = everythingIn(song.temp.path());
        check(StretchStatus::Error, StretchErrorCode::StemsUnreadable);
        const auto others = song.stems();
        others->durationSamples = frames + 1;
        request.stems = others;
        before = everythingIn(song.temp.path());
        check(StretchStatus::Error, StretchErrorCode::StemsUnreadable);
    }
}
