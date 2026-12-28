#include "PlatformFile.h"
#include "StretchCacheInternal.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr double speed = 1.25;
// One second of mono at that speed, with the header of WavWriter. Every song of these tests has this size.
constexpr std::uint64_t fileBytes = 80 + 38400 * sizeof(float);
constexpr std::uint64_t noLimit = std::numeric_limits<std::uint64_t>::max();

// Compare with double parentheses: trying to print audio as text stops the Debug build on Windows with a dialog.
std::string readFile(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Writes over the file in place, as another program would.
void writeFile(const fs::path &path, const std::string &bytes)
{
    std::ofstream(path, std::ios::binary) << bytes;
}

struct FileState
{
    std::string bytes;
    // Tracktion reloads a file whose modification time changes, even in the middle of the music.
    fs::file_time_type modified;
    bool operator==(const FileState &) const = default;
};

FileState stateOf(const fs::path &path)
{
    return {readFile(path), fs::last_write_time(path)};
}

std::map<fs::path, FileState> filesIn(const fs::path &directory)
{
    std::map<fs::path, FileState> files;
    if (fs::exists(directory))
        for (const auto &entry : fs::recursive_directory_iterator(directory))
            if (entry.is_regular_file())
                files[entry.path()] = stateOf(entry.path());
    return files;
}

struct Folder
{
    ScopedTempDir temp{"stretch_cache"};
    fs::path cache = temp.path() / "cache";

    // Songs with different tones have the same size.
    fs::path song(const std::string &name, double hz, int rate = 48000) const
    {
        const auto path = temp.path() / name;
        writePcmWavFile(path, rate, 1, generateSine(48000, 1, 48000, hz), true);
        return path;
    }

    StretchCacheOptions request(const fs::path &source, std::uint64_t limit = noLimit) const
    {
        StretchCacheOptions options;
        options.sourcePath = source;
        options.cacheDirectory = cache;
        options.speedRatio = speed;
        options.maxCacheBytes = limit;
        return options;
    }

    // What the cache must give for this song, made without it.
    std::string expected(const fs::path &source, double speedRatio = speed, int semitones = 0) const
    {
        const auto output = temp.path() / "expected.wav";
        fs::remove(output);
        StretchOptions options;
        options.sourcePath = source;
        options.outputPath = output;
        options.speedRatio = speedRatio;
        options.pitchSemitones = semitones;
        if (!stretchWav(options).ok())
            throw std::runtime_error("expected: the stretch failed");
        return readFile(output);
    }
};

// Runs a hidden test of this file in another process, inside the folder. Returns true when it passed.
bool runInAnotherProcess(const fs::path &folder, const std::string &tag)
{
    const auto command = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName().quoted() +
                         " " + juce::String(tag);
    const auto previous = fs::current_path();
    fs::current_path(folder);
#if defined(_WIN32)
    const int code = ::_wsystem(("\"" + command + " >nul 2>&1\"").toWideCharPointer()); // cmd drops the outer quotes
#else
    const int code = std::system((command + " >/dev/null 2>&1").toRawUTF8());
#endif
    fs::current_path(previous);
    return code == 0;
}
} // namespace

TEST_CASE("A song is stretched once, and only the same audio at the same speed reuses it", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.song("song.wav", 440);
    const auto first = prepareStretchedWav(folder.request(song));
    REQUIRE(first.file);
    CHECK_FALSE(first.reused);
    CHECK(first.cacheBytes == fileBytes);
    CHECK(first.file->durationSamples == 38400);
    CHECK((readFile(first.file->path) == folder.expected(song)));

    const auto ready = filesIn(folder.cache);
    CHECK(ready.size() == 1);
    const auto copy = folder.temp.path() / "another name.wav";
    fs::copy_file(song, copy);
    for (const auto &source : {song, copy})
    {
        const auto again = prepareStretchedWav(folder.request(source));
        REQUIRE(again.file);
        CHECK(again.reused);
        CHECK(again.file->path == first.file->path);
        CHECK(again.file->durationSamples == first.file->durationSamples);
    }
    CHECK(filesIn(folder.cache) == ready); // The file was not written again.

    std::set<fs::path> paths{first.file->path};
    const auto checkIsAnother = [&](const StretchCacheOptions &options, const detail::StretchCacheHooks &hooks) {
        const auto result = detail::prepareStretchedWavWithHooks(options, hooks);
        REQUIRE(result.file);
        CHECK_FALSE(result.reused);
        CHECK(paths.insert(result.file->path).second);
    };
    auto barelyFaster = folder.request(song);
    barelyFaster.speedRatio = std::nextafter(speed, 2.0);
    checkIsAnother(barelyFaster, {});
    auto otherRate = folder.request(folder.song("same samples.wav", 440, 44100));
    otherRate.projectSampleRate = 44100;
    checkIsAnother(otherRate, {});
    checkIsAnother(folder.request(song), {"another version", {}});
    checkIsAnother(folder.request(folder.song("song.wav", 550)), {}); // Another song at the same path.

    CHECK(filesIn(folder.cache).size() == 5);
    CHECK(prepareStretchedWav(folder.request(copy)).file->path == first.file->path);

    fs::remove_all(folder.cache); // Someone empties the folder by hand, with the song still in use.
    const auto remade = prepareStretchedWav(folder.request(copy));
    REQUIRE(remade.file);
    CHECK_FALSE(remade.reused);
    CHECK((readFile(remade.file->path) == folder.expected(copy)));
}

TEST_CASE("Each pitch of a song has its own file, also at its own speed", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.song("song.wav", 440);
    std::set<fs::path> paths;
    for (const double ratio : {1.0, speed})
        for (const int semitones : {-2, -1, 0, 1, 2})
        {
            CAPTURE(ratio, semitones);
            auto options = folder.request(song);
            options.speedRatio = ratio;
            options.pitchSemitones = semitones;
            const auto made = prepareStretchedWav(options);
            REQUIRE(made.file);
            CHECK_FALSE(made.reused);
            CHECK(paths.insert(made.file->path).second);
            CHECK((readFile(made.file->path) == folder.expected(song, ratio, semitones)));
            const auto again = prepareStretchedWav(options);
            REQUIRE(again.file);
            CHECK(again.reused);
            CHECK(again.file->path == made.file->path);
        }

    const auto before = filesIn(folder.cache);
    for (const int semitones : {-3, 3})
    {
        auto options = folder.request(song);
        options.pitchSemitones = semitones;
        const auto refused = prepareStretchedWav(options);
        REQUIRE(refused.error);
        CHECK(refused.error->code == StretchErrorCode::PitchOutOfRange);
    }
    CHECK(filesIn(folder.cache) == before);
}

TEST_CASE("Songs prepared before the pitch existed are still found", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.temp.path() / "song.wav";
    // Exact in binary, unlike a sine, so that every system hashes the same bytes.
    std::vector<float> samples(48000);
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<float>(i * 7919 % 1024) / 2048.0f - 0.25f;
    writePcmWavFile(song, 48000, 1, samples, true);
    const auto result = detail::prepareStretchedWavWithHooks(folder.request(song), {"a fixed version", {}});
    REQUIRE(result.file);
    // The key that the app gave this song before the pitch was part of it. With another one, everyone would have to
    // prepare again every song that they already have, only to get the same sound.
    CHECK(result.file->path.filename().string().substr(0, 48) == "deejai-stretch-4f86ae7c3127688338260864a1be900a-");
}

TEST_CASE("A song at another speed does not wait for the disk, because a damaged one is made again", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.song("song.wav", 440);
    const DeviceWaits waits;
    REQUIRE(prepareStretchedWav(folder.request(song)).file);
    CHECK(waits.names() == std::vector<std::string>{});
}

TEST_CASE("A damaged file is made again and never returned", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.song("song.wav", 440);
    const auto good = folder.expected(song);
    const auto flipped = [&](std::size_t at) {
        auto bytes = good;
        bytes[at] ^= 1;
        return bytes;
    };
    const std::map<std::string, std::string> damages{
        {"empty", ""},
        {"cut in the header", good.substr(0, 40)},
        {"cut in half", good.substr(0, good.size() / 2)},
        {"without the last sample", good.substr(0, good.size() - 4)},
        {"with something after the end", good + "tail"},
        {"one bit of the header", flipped(24)},
        {"one bit of the audio", flipped(good.size() / 2)},
        {"another whole song", folder.expected(folder.song("other.wav", 550))},
    };
    enum class OpenBy
    {
        Nobody,
        Engine,
        AnotherProgram,
    };
    for (const auto &[name, bytes] : damages)
        for (const auto openBy : {OpenBy::Nobody, OpenBy::Engine, OpenBy::AnotherProgram})
        {
            CAPTURE(name, static_cast<int>(openBy));
            fs::remove_all(folder.cache);
            auto file = prepareStretchedWav(folder.request(song)).file;
            REQUIRE(file);
            const auto path = file->path;
            // Damage from a failing disk does not change the date.
            const auto modified = fs::last_write_time(path);
            writeFile(path, bytes);
            fs::last_write_time(path, modified);
            if (openBy != OpenBy::Engine)
                file.reset();
#if defined(_WIN32)
            HANDLE reader = INVALID_HANDLE_VALUE;
            if (openBy == OpenBy::AnotherProgram)
                reader = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            const bool cannotBeDeleted = openBy != OpenBy::Nobody;
#else
            const bool cannotBeDeleted = openBy == OpenBy::Engine;
#endif
            const auto again = prepareStretchedWav(folder.request(song));
            REQUIRE(again.file);
            CHECK_FALSE(again.reused);
            CHECK((readFile(again.file->path) == good));
            CHECK(filesIn(folder.cache).size() == (cannotBeDeleted ? 2 : 1));
            if (cannotBeDeleted)
                CHECK(stateOf(path) == FileState{bytes, modified});
            // The good one is found, even with the damaged one still beside it.
            CHECK(prepareStretchedWav(folder.request(song)).reused);
#if defined(_WIN32)
            if (reader != INVALID_HANDLE_VALUE)
                ::CloseHandle(reader);
#endif
        }
}

TEST_CASE("The folder keeps to the limit by deleting what was used the longest ago", "[stretchCache]")
{
    const Folder folder;
    std::vector<fs::path> songs;
    for (int i = 0; i < 5; ++i)
        songs.push_back(folder.song(std::to_string(i) + ".wav", 400 + 50 * i));
    std::map<int, fs::path> paths;
    const auto use = [&](int song, std::uint64_t limit = 3 * fileBytes) {
        const auto result = prepareStretchedWav(folder.request(songs[static_cast<std::size_t>(song)], limit));
        REQUIRE(result.file);
        paths[song] = result.file->path;
        return result;
    };
    // Looks only at the names, because reading a file also counts as using it on some systems.
    const auto kept = [&] {
        std::set<int> found;
        for (const auto &[song, path] : paths)
            if (fs::exists(path))
                found.insert(song);
        return found;
    };

    use(0);
    use(1);
    CHECK(use(2).cacheBytes == 3 * fileBytes); // Exactly at the limit.
    CHECK(kept() == std::set{0, 1, 2});
    CHECK(use(0).reused);
    CHECK(use(3).cacheBytes == 3 * fileBytes);
    CHECK(kept() == std::set{0, 2, 3});

    // A song counts as used until the engine lets go of it, and not only when it was prepared.
    auto playing = use(2);
    use(0);
    use(3);
    playing.file.reset();
    use(4);
    CHECK(kept() == std::set{2, 3, 4});

    // The start of the use counts too, in case the app dies with the song still playing.
    use(4);
    playing = use(2);
    CHECK(detail::inspectFileUse(paths[2])->lastUse >= detail::inspectFileUse(paths[4])->lastUse);
    playing.file.reset();

    CHECK(use(3, fileBytes).cacheBytes == fileBytes); // The person chose a smaller limit.
    CHECK(kept() == std::set{3});
}

TEST_CASE("A song that is ready again was used after all that was used while it was being checked", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.song("song.wav", 440);
    const auto other = prepareStretchedWav(folder.request(folder.song("other.wav", 550))).file->path;
    REQUIRE(prepareStretchedWav(folder.request(song)).file);

    // Checking the file reads it, and then the system may put its own time, from a slower clock, over ours.
    auto request = folder.request(song);
    request.isCancelled = [&] {
        detail::markFileUsed(other);
        return false;
    };
    const auto playing = prepareStretchedWav(request);
    REQUIRE(playing.reused);
    CHECK(detail::inspectFileUse(playing.file->path)->lastUse > detail::inspectFileUse(other)->lastUse);
}

TEST_CASE("Files in use are never deleted or changed, even when they alone pass the limit", "[stretchCache]")
{
    const Folder folder;
    const auto prepare = [&](double hz, std::uint64_t limit) {
        return prepareStretchedWav(folder.request(folder.song("song.wav", hz), limit));
    };
    auto first = prepare(440, 0);
    REQUIRE(first.file); // The new file is already in use, so it is there although nothing fits.
    CHECK(first.cacheBytes == fileBytes);
    const auto second = prepare(550, 0);
    REQUIRE(second.file);
    CHECK(second.cacheBytes == 2 * fileBytes);

    const auto inUse = filesIn(folder.cache);
    REQUIRE(inUse.size() == 2);
    const auto third = prepare(660, fileBytes);
    REQUIRE(third.file);
    CHECK(third.cacheBytes == 3 * fileBytes);
    CHECK(prepare(440, fileBytes).reused);
    for (const auto &[path, state] : inUse)
        CHECK(stateOf(path) == state);

    const auto released = first.file->path;
    auto copy = first.file;
    first.file.reset();
    CHECK(prepare(550, 0).cacheBytes == 3 * fileBytes); // Someone still has a copy of the pointer.
    CHECK(fs::exists(released));
    copy.reset();
    CHECK(prepare(550, 0).cacheBytes == 2 * fileBytes);
    CHECK_FALSE(fs::exists(released));
}

#if defined(_WIN32)
TEST_CASE("A file that Windows does not let go is skipped until it can be deleted", "[stretchCache]")
{
    const Folder folder;
    auto first = prepareStretchedWav(folder.request(folder.song("1.wav", 440))).file;
    REQUIRE(first);
    const auto path = first->path;
    first.reset();
    const auto handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);

    const auto blocked = prepareStretchedWav(folder.request(folder.song("2.wav", 550), fileBytes));
    ::CloseHandle(handle);
    REQUIRE(blocked.file);
    CHECK(fs::exists(path));
    CHECK(blocked.cacheBytes == 2 * fileBytes);

    const auto free = prepareStretchedWav(folder.request(folder.song("2.wav", 550), fileBytes));
    CHECK(free.reused);
    CHECK(free.cacheBytes == fileBytes);
    CHECK_FALSE(fs::exists(path));
}
#endif

TEST_CASE("The folder can have accents and go beyond 260 characters", "[stretchCache]")
{
    Folder folder;
    auto deep = folder.temp.path() / u8"Músicas é ação 🎵";
    for (int i = 0; i < 5; ++i)
        deep /= std::string(60, 'p');
    folder.cache = deep;
    // Reached through a name that is not the canonical one, like a folder typed by hand. Case only matters on Linux.
#if defined(_WIN32)
    const std::string typed(60, 'P');
#else
    const std::string typed(60, 'p');
#endif
    auto options = folder.request(folder.song("song.wav", 440), fileBytes);
    const auto first = prepareStretchedWav(options);
    REQUIRE(first.file);
    options.cacheDirectory = deep / ".." / typed;
    CHECK(prepareStretchedWav(options).reused);

    options.sourcePath = folder.song("other.wav", 550);
    CHECK(prepareStretchedWav(options).cacheBytes == 2 * fileBytes); // The first is still in use, by its other name.
    CHECK(fs::exists(detail::toNativeLongPath(first.file->path)));
    fs::remove_all(detail::toNativeLongPath(folder.temp.path() / u8"Músicas é ação 🎵"));
}

TEST_CASE("Only files made by the cache are ever deleted", "[stretchCache]")
{
    const Folder folder;
    const auto name = [&] {
        const auto result = prepareStretchedWav(folder.request(folder.song("song.wav", 440)));
        REQUIRE(result.file);
        return result.file->path.filename().string();
    }();
    // Names that look like ours, a folder with exactly one of ours, and what other parts of the app write.
    fs::remove(folder.cache / name);
    for (const auto &other :
         {"copy of " + name, name + ".bak", "x" + name.substr(1), std::string("song.wav"), std::string("notes.tmp"),
          std::string(".deejai-media-.tmp"), std::string(".deejai-media-notes.tmp"), std::string(64, 'a') + ".json"})
        writeFile(folder.cache / other, "mine");
    for (const auto &directory : {folder.cache / "folder", folder.cache / name})
    {
        fs::create_directories(directory);
        writeFile(directory / name, "mine");
    }
    const auto others = filesIn(folder.cache);
    REQUIRE(others.size() == 10);

    const auto result = prepareStretchedWav(folder.request(folder.song("song.wav", 550), 0));
    REQUIRE(result.file);
    CHECK(result.cacheBytes == fileBytes); // They do not count either.
    auto after = filesIn(folder.cache);
    CHECK(after.erase(result.file->path) == 1);
    CHECK(after == others);
}

TEST_CASE("Cancelling or failing leaves nothing behind and keeps what was ready", "[stretchCache]")
{
    const Folder folder;
    const auto ready = folder.song("ready.wav", 440);
    const auto song = folder.song("song.wav", 550);
    REQUIRE(prepareStretchedWav(folder.request(ready)).file);
    const auto before = filesIn(folder.cache);
    REQUIRE(before.size() == 1);

    // Room for one song only, so a preparation that ends well deletes the other.
    auto options = folder.request(song, fileBytes);
    double progress = 0;
    options.onProgress = [&](double fraction) {
        CHECK(fraction >= progress);
        progress = fraction;
    };
    const auto check = [&](const StretchCacheResult &result, StretchStatus status) {
        CHECK(result.status == status);
        CHECK_FALSE(result.file);
        CHECK(progress < 1);
        CHECK(filesIn(folder.cache) == before);
        progress = 0;
    };

    SECTION("Cancelled at each point where it asks")
    {
        int polls = 0;
        int cancelAt = 1;
        options.isCancelled = [&] { return ++polls == cancelAt; };
        for (;; ++cancelAt)
        {
            CAPTURE(cancelAt);
            polls = 0;
            const auto result = prepareStretchedWav(options);
            if (result.status == StretchStatus::Ok)
                break;
            check(result, StretchStatus::Cancelled);
            REQUIRE(polls == cancelAt); // It stops at the first yes.
        }
        CHECK(cancelAt > 30); // Every 30 ms of a song of 0.8 s, and while reading it.
        CHECK(progress == 1);
        CHECK(filesIn(folder.cache).size() == 1);
        CHECK(filesIn(folder.cache) != before);

        // Reading a song that is ready can be cancelled too.
        options.isCancelled = [] { return true; };
        CHECK(prepareStretchedWav(options).status == StretchStatus::Cancelled);
    }
    SECTION("The disk is full")
    {
        for (const std::uint64_t bytes : {std::uint64_t{0}, fileBytes / 2, fileBytes})
        {
            const auto result = detail::prepareStretchedWavWithHooks(options, {detail::stretcherVersion(), bytes});
            check(result, StretchStatus::Error);
            CHECK(result.error->code == StretchErrorCode::WriteFailed);
        }
    }
    SECTION("A callback throws")
    {
        options.onProgress = [](double fraction) {
            if (fraction > 0.5)
                throw std::runtime_error("stop");
        };
        const auto result = prepareStretchedWav(options);
        check(result, StretchStatus::Error);
        CHECK(result.error->code == StretchErrorCode::InternalError);
    }
    SECTION("The request makes no sense")
    {
        const auto codeOf = [&](const StretchCacheOptions &request) {
            const auto result = prepareStretchedWav(request);
            check(result, StretchStatus::Error);
            return result.error ? result.error->code : StretchErrorCode::InternalError;
        };
        auto wrong = options;
        wrong.sourcePath = folder.temp.path() / "missing.wav";
        CHECK(codeOf(wrong) == StretchErrorCode::FileNotFoundOrAccess);
        wrong = options;
        wrong.speedRatio = 2;
        CHECK(codeOf(wrong) == StretchErrorCode::RatioOutOfRange);
        for (const auto &source : {song, ready}) // Even when it is ready at the right rate.
        {
            wrong = folder.request(source);
            wrong.projectSampleRate = 44100;
            CHECK(codeOf(wrong) == StretchErrorCode::SampleRateMismatch);
        }
        wrong = options;
        wrong.cacheDirectory.clear();
        CHECK(codeOf(wrong) == StretchErrorCode::InvalidArgument);
        wrong.cacheDirectory = song; // A file where the folder should be.
        CHECK(codeOf(wrong) == StretchErrorCode::WriteFailed);
    }
}

// Run by the test below in a process of their own, inside its folder.
TEST_CASE("Dies in the middle of a preparation", "[.][stretchCacheCrash]")
{
    StretchCacheOptions options{"crash.wav", "cache", speed, 48000, noLimit, {}, {}};
    options.onProgress = [](double fraction) {
        if (fraction > 0.5)
            std::_Exit(3);
    };
    prepareStretchedWav(options);
}

TEST_CASE("Prepares a song while another process does the same", "[.][stretchCacheNeighbour]")
{
    const auto result = prepareStretchedWav({"neighbour.wav", "cache", speed, 48000, noLimit, {}, {}});
    REQUIRE(result.file);
}

TEST_CASE("What a crashed run left is deleted, and what a live one is writing is not", "[stretchCache]")
{
    const Folder folder;
    folder.song("crash.wav", 440);
    folder.song("neighbour.wav", 550);
    const auto song = folder.song("song.wav", 660);

    CHECK_FALSE(runInAnotherProcess(folder.temp.path(), "[stretchCacheCrash]"));
    REQUIRE(filesIn(folder.cache).size() == 1); // The half made file.

    // Both preparations clean the folder while this one is halfway.
    auto options = folder.request(song);
    std::optional<StretchCacheResult> sameProcess;
    bool neighbour = false;
    options.onProgress = [&](double fraction) {
        if (fraction < 0.5 || sameProcess)
            return;
        sameProcess = prepareStretchedWav(folder.request(folder.temp.path() / "crash.wav"));
        neighbour = runInAnotherProcess(folder.temp.path(), "[stretchCacheNeighbour]");
    };
    const auto result = prepareStretchedWav(options);
    REQUIRE(result.file);
    CHECK((readFile(result.file->path) == folder.expected(song)));
    REQUIRE(sameProcess);
    CHECK(sameProcess->file);
    CHECK_FALSE(sameProcess->reused);
    CHECK(neighbour);
    CHECK(filesIn(folder.cache).size() == 3);
}

TEST_CASE("A song that changes while it is read is never kept as if it were whole", "[stretchCache]")
{
    const Folder folder;
    const auto song = folder.song("song.wav", 440);
    const std::array<std::string, 2> sources{readFile(song), readFile(folder.song("other.wav", 550))};
    REQUIRE(sources[0].size() == sources[1].size());
    std::array<std::string, 2> expected;
    for (std::size_t i = 0; i < 2; ++i)
    {
        writeFile(song, sources[i]);
        expected[i] = folder.expected(song);
    }
    REQUIRE((expected[0] != expected[1]));

    auto options = folder.request(song);
    int polls = 0;
    int changeAt = -1;
    options.isCancelled = [&] {
        if (++polls == changeAt)
            writeFile(song, sources[1]);
        return false;
    };
    writeFile(song, sources[0]);
    REQUIRE(prepareStretchedWav(options).file);
    const int total = polls;
    REQUIRE(total > 30);

    int refused = 0;
    for (changeAt = 1; changeAt <= total; ++changeAt)
    {
        CAPTURE(changeAt);
        fs::remove_all(folder.cache);
        writeFile(song, sources[0]);
        polls = 0;
        const auto result = prepareStretchedWav(options);
        if (result.file)
        {
            const auto bytes = readFile(result.file->path);
            CHECK((bytes == expected[0] || bytes == expected[1]));
        }
        else
        {
            REQUIRE(result.error);
            CHECK(result.error->code == StretchErrorCode::SourceChanged);
            CHECK(filesIn(folder.cache).empty());
            ++refused;
        }
        // Whatever happened, each song gives its own audio afterwards.
        for (std::size_t i = 0; i < 2; ++i)
        {
            writeFile(song, sources[i]);
            const auto after = prepareStretchedWav(folder.request(song));
            REQUIRE(after.file);
            CHECK((readFile(after.file->path) == expected[i]));
        }
    }
    CHECK(refused > 0);
}

TEST_CASE("Requests at the same time, equal or not, all end with their own song", "[stretchCache]")
{
    const Folder folder;
    std::vector<fs::path> songs;
    std::vector<std::string> expected;
    for (int i = 0; i < 3; ++i)
    {
        songs.push_back(folder.song(std::to_string(i) + ".wav", 400 + 100 * i));
        expected.push_back(folder.expected(songs.back()));
    }
    // Nothing fits, so every call tries to delete what the others have just made.
    std::atomic<int> right = 0;
    {
        std::vector<std::jthread> threads;
        for (std::size_t thread = 0; thread < 4; ++thread)
            threads.emplace_back([&, thread] {
                for (std::size_t round = 0; round < 12; ++round)
                {
                    // Two threads always ask for the same song at the same time.
                    const auto song = (thread / 2 + round) % songs.size();
                    const auto result = prepareStretchedWav(folder.request(songs[song], 0));
                    right += result.file && readFile(result.file->path) == expected[song];
                }
            });
    }
    CHECK(right == 4 * 12);
    const auto last = prepareStretchedWav(folder.request(songs[0], 0));
    CHECK(last.cacheBytes == fileBytes);
    CHECK(filesIn(folder.cache).size() == 1);

    // Someone else finishes the same song first, and both get the same file.
    std::shared_ptr<const CachedStretch> faster;
    auto options = folder.request(songs[1]);
    options.onProgress = [&](double fraction) {
        if (fraction > 0.5 && !faster)
            faster = prepareStretchedWav(folder.request(songs[1])).file;
    };
    const auto slower = prepareStretchedWav(options);
    REQUIRE(faster);
    REQUIRE(slower.file);
    CHECK(slower.file->path == faster->path);
    CHECK(filesIn(folder.cache).size() == 2);
}
