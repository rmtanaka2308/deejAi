// The separator as another process, the way the app runs it (#435). A false model stands for the weights.
#include "PlatformFile.h"
#include "Program.h"
#include "SeparatorProgram.h"
#include "TestSupport.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <fstream>

using namespace deejai::separator;

namespace
{
const std::vector<std::string> kFiles{"bass.wav", "drums.wav", "other.wav", "vocals.wav"};
// In the order of the model.
const std::vector<std::string> kStemFiles{"drums.wav", "bass.wav", "other.wav", "vocals.wav"};

juce::var json(const std::string &line)
{
    INFO(line);
    juce::var value;
    REQUIRE(juce::JSON::parse(juce::String::fromUTF8(line.c_str()), value).wasOk());
    REQUIRE(value.isObject());
    return value;
}

std::string type(const std::string &line)
{
    return json(line)["type"].toString().toStdString();
}

struct Folders
{
    test::TempFolder in, out;
    std::filesystem::path song = in.path() / "song.wav";

    std::vector<std::string> arguments(std::vector<std::string> before = {}) const
    {
        for (const auto &argument :
             {std::string("--weights"), test::utf8(in.path() / "weights.th"), std::string("--input"), test::utf8(song),
              std::string("--output"), test::utf8(out.path())})
            before.push_back(argument);
        return before;
    }

    test::Finished run(const std::string &kind, const std::string &failWriteAfter = "-") const
    {
        return test::RunningProgram(test::thisProgram(), arguments(test::falseModel(kind, failWriteAfter))).finish();
    }
};

void checkError(const test::Finished &finished, ExitCode code, const std::string &name)
{
    CHECK(finished.code == static_cast<int>(code));
    REQUIRE_FALSE(finished.lines.empty());
    const auto last = json(finished.lines.back());
    CHECK(last["type"].toString() == "error");
    CHECK(last["code"].toString().toStdString() == name);
    CHECK(last["message"].toString().isNotEmpty());
}
} // namespace

TEST_CASE("The four stems appear with the length and channels of the song", "[program]")
{
    for (const int channels : {1, 2})
    {
        CAPTURE(channels);
        const Folders folders;
        const auto song = test::noise(2 * kSegmentStep + 12345, channels);
        test::writeWav(folders.song, song);
        const auto finished = folders.run("gains");

        CHECK(finished.code == 0);
        CHECK(folders.out.names() == kFiles);
        for (std::size_t stem = 0; stem < kStems; ++stem)
        {
            CAPTURE(stem);
            const auto separated = test::readWav(folders.out.path() / kStemFiles[stem]);
            CHECK(separated.sampleRate == kSampleRate);
            CHECK(separated.channels == channels);
            REQUIRE(separated.frames() == song.frames());
            double worst = 0;
            for (std::size_t i = 0; i < song.samples.size(); ++i)
                worst = std::max<double>(worst, std::abs(separated.samples[i] - test::kGains[stem] * song.samples[i]));
            CHECK(worst < 1e-6);
        }

        REQUIRE(finished.lines.size() >= 2);
        double before = 0;
        for (std::size_t i = 0; i + 1 < finished.lines.size(); ++i)
        {
            const auto line = json(finished.lines[i]);
            CHECK(line["type"].toString() == "progress");
            const double value = line["value"];
            CHECK(value >= before);
            before = value;
        }
        CHECK(before == 1.0);
        const auto done = json(finished.lines.back());
        CHECK(done["type"].toString() == "done");
        CHECK(static_cast<double>(done["seconds"]) >= 0);
        CHECK(static_cast<double>(done["peakBytes"]) > 1'000'000);
    }
}

// #537. A mashup plays about 24 s of each song, and the time depends on how many segments there are.
TEST_CASE("Only the segments of the part that was asked for are separated, and it is the same as in the whole song",
          "[program]")
{
    // Nine segments. The last two reach the end of the song, so they are centred.
    const auto song = test::noise(8 * kSegmentStep + 6615, 2);
    struct Separated
    {
        std::vector<test::Song> stems;
        std::vector<double> progress;
    };
    const auto separate = [&](const std::vector<std::string> &part) {
        const Folders folders;
        test::writeWav(folders.song, song);
        auto arguments = folders.arguments(test::falseModel("mirror"));
        arguments.insert(arguments.end(), part.begin(), part.end());
        const auto finished = test::RunningProgram(test::thisProgram(), arguments).finish();
        INFO((finished.lines.empty() ? std::string() : finished.lines.back()));
        REQUIRE(finished.code == 0);
        Separated separated;
        for (const auto &name : kStemFiles)
            separated.stems.push_back(test::readWav(folders.out.path() / name));
        for (const auto &line : finished.lines)
            if (type(line) == "progress")
                separated.progress.push_back(json(line)["value"]);
        return separated;
    };
    const auto whole = separate({});
    CHECK(whole.progress.size() == 9);

    struct Part
    {
        std::int64_t first, end;
        std::size_t segments;
    };
    constexpr auto shared = kSegmentFrames - kSegmentStep;
    for (const auto [first, end, segments] :
         {Part{0, 1000, 1}, Part{kSegmentStep + shared, 2 * kSegmentStep, 1},
          // Where one segment fades into the next.
          Part{2 * kSegmentStep + shared / 2, 2 * kSegmentStep + shared / 2 + 1, 2},
          // 24.5 s, as in a mashup.
          Part{2 * kSegmentStep + 1000, 2 * kSegmentStep + 1000 + 49 * kSampleRate / 2, 6},
          Part{8 * kSegmentStep - 1000, song.frames(), 2}})
    {
        CAPTURE(first, end);
        const auto part = separate({"--from", std::to_string(first), "--to", std::to_string(end)});
        CHECK(part.progress.size() == segments);
        CHECK(std::ranges::is_sorted(part.progress));
        CHECK(part.progress.back() == 1.0);
        for (std::size_t stem = 0; stem < kStems; ++stem)
        {
            CAPTURE(stem);
            REQUIRE(part.stems[stem].frames() == end - first);
            double worst = 0;
            for (std::size_t i = 0; i < part.stems[stem].samples.size(); ++i)
                worst = std::max<double>(worst,
                                         std::abs(part.stems[stem].samples[i] -
                                                  whole.stems[stem].samples[static_cast<std::size_t>(2 * first) + i]));
            // Only rounding: a segment one frame out of place changes these stems by up to 0.5.
            CHECK(worst < 1e-6);
        }
    }
}

TEST_CASE("Killing the program leaves nothing behind", "[program]")
{
    const Folders folders;
    test::writeWav(folders.song, test::noise(6 * kSegmentStep, 2));
    test::RunningProgram program(test::thisProgram(), folders.arguments(test::falseModel("endless")));
    REQUIRE(type(program.nextLine()) == "progress");

    // It is in the middle of the second segment, with the first one ready to be written.
    for (const auto &name : folders.out.names())
        CHECK(std::ranges::find(kFiles, name) == kFiles.end());
    program.kill();
    CHECK(folders.out.names().empty());
    // And the song is free: nobody holds it any more.
    CHECK(std::filesystem::remove(folders.song));
}

TEST_CASE("The progress arrives while the program works", "[program]")
{
    const Folders folders;
    test::writeWav(folders.song, test::noise(3 * kSegmentStep, 2));
    test::RunningProgram program(test::thisProgram(), folders.arguments(test::falseModel("slow")));
    REQUIRE(type(program.nextLine()) == "progress");
    // Two more segments of 300 ms are missing, so the line was not kept until the end.
    CHECK(folders.out.names() != kFiles);
    CHECK(program.finish().code == 0);
}

TEST_CASE("A full disk has its own answer and leaves nothing behind", "[program]")
{
    const Folders folders;
    const auto song = test::noise(3 * kSegmentStep, 2);
    test::writeWav(folders.song, song);
    const auto bytes = song.samples.size() * 4;
    // In the middle of the work, and in the very last bytes.
    for (const auto limit : {bytes, 4 * bytes})
    {
        CAPTURE(limit);
        checkError(folders.run("gains", std::to_string(limit)), ExitCode::WriteFailed, "writeFailed");
        CHECK(folders.out.names().empty());
    }
    std::filesystem::remove(folders.out.path());
    checkError(folders.run("gains"), ExitCode::WriteFailed, "writeFailed");
}

TEST_CASE("A file that is already there stays as it was, and no stem appears beside it", "[program]")
{
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 2));
    std::ofstream(folders.out.path() / "vocals.wav") << "mine";
    checkError(folders.run("gains"), ExitCode::WriteFailed, "writeFailed");
    CHECK(folders.out.names() == std::vector<std::string>{"vocals.wav"});
    CHECK(std::filesystem::file_size(folders.out.path() / "vocals.wav") == 4);
}

TEST_CASE("A song that it cannot read, or a model that breaks, is a failure without files", "[program]")
{
    const Folders folders;
    checkError(folders.run("gains"), ExitCode::Failed, "failed"); // no song
    std::ofstream(folders.song) << "this is not a song";
    checkError(folders.run("gains"), ExitCode::Failed, "failed");

    std::filesystem::remove(folders.song);
    auto song = test::noise(48000, 2);
    song.sampleRate = 48000;
    test::writeWav(folders.song, song);
    checkError(folders.run("gains"), ExitCode::Failed, "failed");

    std::filesystem::remove(folders.song);
    test::writeWav(folders.song, test::noise(3 * kSegmentStep, 2));
    checkError(folders.run("broken"), ExitCode::Failed, "failed");
    CHECK(folders.out.names().empty());
}

TEST_CASE("Running out of memory has its own answer and leaves nothing behind", "[program]")
{
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 2));
    checkError(folders.run("memory"), ExitCode::NoMemory, "noMemory");
    CHECK(folders.out.names().empty());
}

#if defined(__linux__)
TEST_CASE("A disk that cannot hold an unfinished file has its own answer", "[program]")
{
    // Everybody can write here, and like exFAT and some network disks it has no O_TMPFILE.
    const std::filesystem::path disk = "/dev/mqueue";
    REQUIRE(std::filesystem::is_directory(disk));
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 2));
    auto arguments = folders.arguments(test::falseModel("gains"));
    arguments.back() = disk.string();
    checkError(test::RunningProgram(test::thisProgram(), arguments).finish(), ExitCode::UnsupportedDisk,
               "unsupportedDisk");
    CHECK_FALSE(std::filesystem::exists(disk / "vocals.wav"));
}
#endif

TEST_CASE("The program gives way to the sound of the app", "[program]")
{
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 1));
    // This model refuses to work at normal priority.
    CHECK(folders.run("priority").code == 0);
}

TEST_CASE("Without the official weights the real program says so and writes nothing", "[program]")
{
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 2));
    const auto run = [&] { return test::RunningProgram(test::separatorProgram(), folders.arguments()).finish(); };
    checkError(run(), ExitCode::Unavailable, "unavailable");
    std::ofstream(folders.in.path() / "weights.th") << "other weights";
    checkError(run(), ExitCode::Unavailable, "unavailable");
    CHECK(folders.out.names().empty());
}

TEST_CASE("The app opens the real program, and hears when something that it needs is missing", "[program]")
{
    using namespace deejai::media;
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 2));
    const auto weights = folders.in.path() / "weights.th";
    std::ofstream(weights) << "other weights";
    const auto messageOf = [&](const std::filesystem::path &program) {
        SeparationRequest request;
        request.input = folders.song;
        for (std::size_t stem = 0; stem < kStemCount; ++stem)
            request.outputs[stem] = folders.out.path() / (std::to_string(stem) + ".wav");
        request.onProgress = [](double) {};
        request.isCancelled = [] { return false; };
        const auto result = SeparatorProgram(program, weights).separate(request);
        REQUIRE(result.error);
        CHECK(result.error->code == SeparationErrorCode::Unavailable);
        CHECK(folders.out.names().empty());
        return result.error->message;
    };
    const auto program = detail::utf8ToPath(test::separatorProgram());
    // Before any work, the app opens it with nothing to do.
    CHECK_FALSE(SeparatorProgram(program, weights).missing([] {}));
    // Its own words, so it understood the arguments.
    CHECK(json(messageOf(program))["code"].toString() == "unavailable");
    messageOf(folders.in.path() / "no program");
#if defined(_WIN32)
    // Without onnxruntime.dll beside it, Windows may refuse to open it or give it an older one.
    const auto alone = folders.in.path() / program.filename();
    std::filesystem::copy_file(program, alone);
    messageOf(alone);
#endif
}

TEST_CASE("Arguments that make no sense are refused", "[program]")
{
    const Folders folders;
    auto extra = folders.arguments();
    extra.push_back("--fast");
    auto missing = folders.arguments();
    missing.resize(4);
    auto noValue = folders.arguments();
    noValue.pop_back();
    for (const auto &arguments : {std::vector<std::string>{}, extra, missing, noValue})
        checkError(test::RunningProgram(test::separatorProgram(), arguments).finish(), ExitCode::BadUsage, "usage");
}

TEST_CASE("A part that makes no sense is refused, and one that the song does not have is a failure", "[program]")
{
    using Part = std::vector<std::string>;
    const Folders folders;
    test::writeWav(folders.song, test::noise(1000, 2));
    const auto run = [&](const Part &part) {
        auto arguments = folders.arguments(test::falseModel("gains"));
        arguments.insert(arguments.end(), part.begin(), part.end());
        return test::RunningProgram(test::thisProgram(), arguments).finish();
    };
    for (const auto &part : {Part{"--from", "10"}, Part{"--to", "10"}, Part{"--from", "10", "--to", "10"},
                             Part{"--from", "20", "--to", "10"}, Part{"--from", "-1", "--to", "10"},
                             Part{"--from", "1.5", "--to", "10"}, Part{"--from", "1", "--to", "10", "--to", "20"}})
        checkError(run(part), ExitCode::BadUsage, "usage");
    // The app takes the other answer for a program that does not know parts.
    checkError(run({"--from", "990", "--to", "1001"}), ExitCode::Failed, "failed");
    CHECK(folders.out.names().empty());
}
