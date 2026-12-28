// Takes the place of deejai_separator in the tests: same arguments, lines and exit codes, without a model. Beside the
// weights, behaviour.txt says what goes wrong, and pid.txt says who ran:
//   stubborn         says that it started and then hears nobody for a minute
//   dies             ends halfway like a program that the system kills, without the last line
//   old              is of a version that only separates whole songs
//   <code> <name>    ends with that code and that error
// Weights that do not start with "weights" are refused, like those of another model. An input that is not a WAV gives
// stems with their own names inside, and the frames that were asked for, if it was only a part.
//
// With --host first, it takes the place of the app: it separates with SeparatorProgram until someone kills it.
#include "SeparatorProgram.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
std::string read(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The same part of the song in every stem.
bool cut(const fs::path &song, std::int64_t from, std::int64_t to, const fs::path &stem)
{
    namespace detail = deejai::media::detail;
    detail::WavReader reader;
    detail::WavWriter writer;
    std::string message;
    bool rf64 = false;
    if (reader.open(song, 65536, message) != detail::WavOpenStatus::Ok || to > reader.frames() ||
        !reader.skipFrames(from, message))
        return false;
    std::vector<float> frames(static_cast<std::size_t>((to - from) * reader.channels()));
    const auto count = static_cast<std::size_t>(to - from);
    return reader.readInterleaved(frames.data(), count, message) &&
           writer.open(stem, reader.sampleRate(), reader.channels(), 0xFFFFFFFF, {}, message) &&
           writer.writeInterleavedFrames(frames.data(), count, message) && writer.finalize(rf64, message) &&
           writer.publishNoOverwrite(stem, message) == detail::PublishStatus::Ok;
}

int fail(int code, const std::string &name)
{
    std::cout << R"({"type":"error","code":")" << name << R"(","message":"by request of the test"})" << std::endl;
    return code;
}

int host(const fs::path &self, const std::vector<fs::path> &arguments)
{
    using namespace deejai::media;
    SeparationRequest request;
    request.input = arguments[2];
    for (std::size_t i = 0; i < kStemCount; ++i)
        request.outputs[i] = arguments[3] / (std::string(kStemNames[i]) + ".wav");
    request.onProgress = [](double) {};
    request.isCancelled = [] { return false; };
    return static_cast<int>(SeparatorProgram(self, arguments[1]).separate(request).status);
}

int run(const fs::path &self, const std::vector<fs::path> &arguments)
{
    if (arguments.size() == 4 && arguments[0] == "--host")
        return host(self, arguments);
    const bool isPart = arguments.size() == 10 && arguments[6] == "--from" && arguments[8] == "--to";
    if ((arguments.size() != 6 && !isPart) || arguments[0] != "--weights" || arguments[2] != "--input" ||
        arguments[4] != "--output")
        return fail(2, "usage");
    const auto weights = arguments[1], input = arguments[3], output = arguments[5];
    std::ifstream behaviour(weights.parent_path() / "behaviour.txt");
    std::string what, name;
    behaviour >> what >> name;
    if (isPart && what == "old")
        return fail(2, "usage");
    if (!read(weights).starts_with("weights"))
        return fail(3, "unavailable");
#if defined(_WIN32)
    std::ofstream(weights.parent_path() / "pid.txt") << ::GetCurrentProcessId();
#else
    std::ofstream(weights.parent_path() / "pid.txt") << ::getpid();
#endif
    std::cout << R"({"type":"progress","value":0.25})" << std::endl;

    if (what == "stubborn")
        std::this_thread::sleep_for(std::chrono::minutes(1));
    else if (what == "dies")
#if defined(_WIN32)
        ::TerminateProcess(::GetCurrentProcess(), 9);
#else
        ::raise(SIGKILL);
#endif
    else if (!what.empty() && what != "old")
        return fail(std::stoi(what), name);

    const auto song = read(input);
    const auto from = isPart ? arguments[7].string() : "", to = isPart ? arguments[9].string() : "";
    for (const std::string stem : {"vocals", "drums", "bass", "other"})
    {
        const auto file = output / (stem + ".wav");
        if (!song.starts_with("RIFF"))
            std::ofstream(file, std::ios::binary) << stem << (isPart ? " " + from + " " + to : "");
        else if (!isPart)
            std::ofstream(file, std::ios::binary) << song;
        else if (!cut(input, std::stoll(from), std::stoll(to), file))
            return fail(5, "failed");
    }
    std::cout << R"({"type":"progress","value":1})" << std::endl;
    std::cout << R"({"type":"done","seconds":0.1,"peakBytes":1000})" << std::endl;
    return 0;
}
} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t **argv)
#else
int main(int argc, char **argv)
#endif
{
    return run(argv[0], {argv + 1, argv + argc});
}
