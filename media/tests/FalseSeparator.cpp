// Takes the place of deejai_separator in the tests: same arguments, lines and exit codes, without a model. Beside the
// weights, behaviour.txt says what goes wrong, and pid.txt says who ran:
//   stubborn         says that it started and then hears nobody for a minute
//   dies             ends halfway like a program that the system kills, without the last line
//   <code> <name>    ends with that code and that error
// Weights that do not start with "weights" are refused, like those of another model. An input that is not a WAV gives
// stems with their own names inside.
//
// With --host first, it takes the place of the app: it separates with SeparatorProgram until someone kills it.
#include "SeparatorProgram.h"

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
    if (arguments.size() != 6 || arguments[0] != "--weights" || arguments[2] != "--input" || arguments[4] != "--output")
        return fail(2, "usage");
    const auto weights = arguments[1], input = arguments[3], output = arguments[5];
    if (!read(weights).starts_with("weights"))
        return fail(3, "unavailable");
#if defined(_WIN32)
    std::ofstream(weights.parent_path() / "pid.txt") << ::GetCurrentProcessId();
#else
    std::ofstream(weights.parent_path() / "pid.txt") << ::getpid();
#endif
    std::cout << R"({"type":"progress","value":0.25})" << std::endl;

    std::ifstream behaviour(weights.parent_path() / "behaviour.txt");
    std::string what, name;
    behaviour >> what >> name;
    if (what == "stubborn")
        std::this_thread::sleep_for(std::chrono::minutes(1));
    else if (what == "dies")
#if defined(_WIN32)
        ::TerminateProcess(::GetCurrentProcess(), 9);
#else
        ::raise(SIGKILL);
#endif
    else if (!what.empty())
        return fail(std::stoi(what), name);

    const auto song = read(input);
    for (const std::string stem : {"vocals", "drums", "bass", "other"})
        std::ofstream(output / (stem + ".wav"), std::ios::binary) << (song.starts_with("RIFF") ? song : stem);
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
