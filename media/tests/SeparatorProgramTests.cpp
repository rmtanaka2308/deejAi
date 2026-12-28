// Acceptance tests for the separator in another process (#483, RF-21). A false program stands for the real one, which
// has its own tests in separator/.
#include "PlatformFile.h"
#include "ProcessAlive.h"
#include "SeparatorProgram.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using namespace deejai::media;
using deejai::media::test::isAlive;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

template <class Pred> bool waitUntil(Pred &&pred, std::chrono::milliseconds limit = 10s)
{
    for (const auto end = Clock::now() + limit; !pred(); std::this_thread::sleep_for(5ms))
        if (Clock::now() >= end)
            return false;
    return true;
}

struct Work
{
    // Spaces and accents, as in the folder of many people.
    const fs::path folder =
        fs::temp_directory_path() / detail::utf8ToPath("deejAi separação " + juce::Uuid().toString().toStdString());
    const fs::path program = detail::utf8ToPath(DEEJAI_FALSE_SEPARATOR);
    const fs::path weights = folder / "model" / "weights.th", song = folder / detail::utf8ToPath("canção.wav"),
                   out = folder / "out";
    std::vector<double> progress;
    std::optional<Clock::time_point> cancelled;
    std::optional<deejai::SampleRange> part;

    Work()
    {
        fs::create_directories(weights.parent_path());
        fs::create_directories(out);
        std::ofstream(weights) << "weights";
        std::ofstream(song) << "a song";
    }
    ~Work()
    {
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }

    void behaves(const std::string &how) const
    {
        std::ofstream(weights.parent_path() / "behaviour.txt") << how;
    }
    long pid() const
    {
        long id = 0;
        std::ifstream(weights.parent_path() / "pid.txt") >> id;
        return id;
    }
    static std::string text(const fs::path &path)
    {
        std::ifstream in(path);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    SeparationResult separate(bool cancelsHalfway = false)
    {
        SeparationRequest request;
        request.input = song;
        request.part = part;
        for (std::size_t i = 0; i < kStemCount; ++i)
            request.outputs[i] = out / (std::to_string(i) + ".wav");
        request.onProgress = [this](double value) { progress.push_back(value); };
        request.isCancelled = [this, cancelsHalfway] {
            if (cancelsHalfway && !cancelled && !progress.empty())
                cancelled = Clock::now();
            return cancelled.has_value();
        };
        return SeparatorProgram(program, weights).separate(request);
    }
    std::optional<SeparationErrorCode> error()
    {
        const auto result = separate();
        CHECK(result.status == SeparationStatus::Error);
        // Not even the stems of a program that failed.
        CHECK(fs::is_empty(out));
        return result.error ? std::optional(result.error->code) : std::nullopt;
    }
};
} // namespace

TEST_CASE("The program separates, tells how far it is and gives each stem in its place", "[separatorProgram]")
{
    Work work;
    const auto result = work.separate();
    INFO((result.error ? result.error->message : ""));
    REQUIRE(result.status == SeparationStatus::Ok);
    for (std::size_t i = 0; i < kStemCount; ++i)
        CHECK(Work::text(work.out / (std::to_string(i) + ".wav")) == kStemNames[i]);
    CHECK(std::distance(fs::directory_iterator(work.out), {}) == 4);
    CHECK(work.progress == std::vector{0.25, 1.0});
}

TEST_CASE("The program is asked for a part of the song, unless it is of a version that only knows whole songs",
          "[separatorProgram]")
{
    {
        Work work;
        work.part = {10, 20};
        REQUIRE(work.separate().status == SeparationStatus::Ok);
        for (std::size_t i = 0; i < kStemCount; ++i)
            CHECK(Work::text(work.out / (std::to_string(i) + ".wav")) == std::string(kStemNames[i]) + " 10 20");
    }
    Work work;
    work.behaves("old");
    work.part = {10, 20};
    CHECK(work.error() == SeparationErrorCode::OtherVersion);
    // For the log.
    CHECK(work.separate().error->message.find("another version") != std::string::npos);
    work.part.reset();
    CHECK(work.separate().status == SeparationStatus::Ok);
}

TEST_CASE("Each way to fail has its own cause", "[separatorProgram]")
{
    using enum SeparationErrorCode;
    Work work;
    for (const auto &[how, cause] : {std::pair{"2 usage", Failed},
                                     {"3 unavailable", Unavailable},
                                     {"4 writeFailed", WriteFailed},
                                     {"5 failed", Failed},
                                     {"6 noMemory", NoMemory},
                                     {"7 unsupportedDisk", UnsupportedDisk},
#if defined(_WIN32)
                                     {"dies", Failed}})
#else
                                     // Linux ends a program like this when the memory runs out.
                                     {"dies", NoMemory}})
#endif
    {
        CAPTURE(how);
        work.behaves(how);
        CHECK(work.error() == cause);
    }
    work.behaves("");
    fs::remove(work.weights);
    CHECK(work.error() == Unavailable);
}

TEST_CASE("Cancelling ends at once a program that hears nobody", "[separatorProgram]")
{
    Work work;
    work.behaves("stubborn");
    const auto result = work.separate(true);
    REQUIRE(result.status == SeparationStatus::Cancelled);
    // The program would take a minute. The limit has room for a busy computer.
    CHECK(Clock::now() - *work.cancelled < 5s);
    CHECK_FALSE(isAlive(work.pid()));
    CHECK(fs::is_empty(work.out));
}

TEST_CASE("The program does not outlive an app that dies", "[separatorProgram]")
{
    Work work;
    work.behaves("stubborn");
    const auto utf8 = [](const fs::path &path) { return juce::String::fromUTF8(detail::pathToUtf8(path).c_str()); };
    juce::ChildProcess app;
    REQUIRE(app.start(
        juce::StringArray{utf8(work.program), "--host", utf8(work.weights), utf8(work.song), utf8(work.out)}));
    REQUIRE(waitUntil([&] { return work.pid() != 0; }));
    REQUIRE(isAlive(work.pid()));
    REQUIRE(app.kill());
    CHECK(waitUntil([&] { return !isAlive(work.pid()); }, 5s));
}
