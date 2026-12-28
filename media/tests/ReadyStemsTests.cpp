// Stems that are ready stay when the separation of another song cannot even start, however full the disk is (#483).
#include "PlatformFile.h"
#include "SeparatorProgram.h"
#include "Sha256.h"
#include "StemCacheInternal.h"
#include "TestFixtures.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr int rate = 44100, frames = rate / 10;

struct Disk
{
    const ScopedTempDir temp{"ready-stems"};
    const fs::path weights = temp.path() / "model" / "weights.th", cache = temp.path() / "stems";
    fs::path program = detail::utf8ToPath(DEEJAI_FALSE_SEPARATOR);
    std::uint64_t size = std::numeric_limits<std::uint64_t>::max();

    Disk()
    {
        fs::create_directories(weights.parent_path());
        std::ofstream(weights) << "weights";
    }
    std::uint64_t used() const
    {
        std::uint64_t bytes = 0;
        if (fs::exists(cache))
            for (const auto &entry : fs::recursive_directory_iterator(cache))
                if (entry.is_regular_file())
                    bytes += entry.file_size();
        return bytes;
    }
    // One more song only fits if one that is ready leaves.
    void fill()
    {
        size = used() + 5 * frames * 2 * sizeof(float) - 1;
    }
    StemCacheResult separate(int hz) const
    {
        std::vector<float> sound;
        for (int i = 0; i < 2 * frames; ++i)
            sound.push_back(static_cast<float>(0.2 * std::sin(6.2831853 * hz * (i / 2) / rate)));
        StemCacheOptions options;
        options.sourcePath = temp.path() / (std::to_string(hz) + ".wav");
        writePcmWavFile(options.sourcePath, rate, 2, sound, true);
        options.cacheDirectory = cache;
        detail::Sha256 hash;
        hash.update("weights", 7);
        options.separator = std::make_shared<SeparatorProgram>(program, weights, hash.hexDigest());
        options.maxCacheBytes = std::numeric_limits<std::uint64_t>::max();
        detail::StemCacheHooks hooks;
        hooks.freeBytes = [this] { return size - std::min(size, used()); };
        return detail::prepareStemsWithHooks(options, hooks);
    }
    std::optional<StemErrorCode> refusal() const
    {
        const auto result = separate(500);
        INFO((result.error ? result.error->message : ""));
        CHECK(result.status == StemStatus::Error);
        return result.error ? std::optional(result.error->code) : std::nullopt;
    }
};
} // namespace

TEST_CASE("A separation that cannot start does not take the stems of another song", "[separatorProgram]")
{
    Disk disk;
    fs::path voice;
    // Nobody keeps the stems open, or they would stay for that.
    if (const auto ready = disk.separate(200).stems)
        voice = ready->files[0];
    REQUIRE(fs::exists(voice));
    disk.fill();
    std::shared_ptr<void> held;
    bool stay = true;
    auto expected = StemErrorCode::SeparatorUnavailable;
    SECTION("Without the weights")
    {
        fs::remove(disk.weights);
        expected = StemErrorCode::ModelMissing;
        stay = false;
    }
    SECTION("With something else in the place of the weights")
    {
        std::ofstream(disk.weights) << "another";
        expected = StemErrorCode::ModelMissing;
    }
    SECTION("Without the program")
    {
        disk.program = disk.temp.path() / "none.exe";
    }
    SECTION("With a program that the system does not open")
    {
        disk.program = disk.temp.path() / "broken.exe";
        std::ofstream(disk.program) << "not a program";
    }
#if defined(_WIN32)
    SECTION("While an antivirus holds the weights")
    {
        held.reset(::CreateFileW(disk.weights.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr),
                   ::CloseHandle);
        REQUIRE(held.get() != INVALID_HANDLE_VALUE);
    }
#endif
    CHECK(disk.refusal() == expected);
    // Only a download that ended well takes the place of the weights, whatever is wrong.
    CHECK(fs::exists(disk.weights) == stay);
    CHECK(fs::exists(voice));
}

TEST_CASE("Without the weights nobody is told to make room in the disk", "[separatorProgram]")
{
    Disk disk;
    fs::remove(disk.weights);
    disk.fill();
    CHECK(disk.refusal() == StemErrorCode::ModelMissing);
}
