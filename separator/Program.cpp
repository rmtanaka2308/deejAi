#include "Program.h"

#include "UnfinishedFile.h"

#include "PlatformFile.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <deque>
#include <exception>
#include <new>
#include <ostream>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <psapi.h>
#include <shellapi.h>
#else
#include <sys/resource.h>
#endif

namespace deejai::separator
{
namespace
{
namespace detail = media::detail;

// In the order of the model.
constexpr std::array<const char *, kStems> kFileNames{"drums.wav", "bass.wav", "other.wav", "vocals.wav"};

class BadUsage : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

struct Request
{
    std::filesystem::path weights, input, output;
    // Without it, the whole song.
    std::optional<SampleRange> part;
};

// Only digits.
std::optional<std::int64_t> frameIn(const std::string &text)
{
    std::int64_t frame = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), frame);
    return error == std::errc{} && end == text.data() + text.size() && frame >= 0 ? std::optional(frame) : std::nullopt;
}

Request parse(std::span<const std::string> arguments)
{
    Request request;
    std::optional<std::int64_t> from, to;
    for (std::size_t i = 0; i < arguments.size(); i += 2)
    {
        auto *path = arguments[i] == "--weights"  ? &request.weights
                     : arguments[i] == "--input"  ? &request.input
                     : arguments[i] == "--output" ? &request.output
                                                  : nullptr;
        auto *frame = arguments[i] == "--from" ? &from : arguments[i] == "--to" ? &to : nullptr;
        const bool known = path ? path->empty() : frame && !*frame;
        if (!known || i + 1 == arguments.size())
            throw BadUsage("Usage: deejai_separator --weights <file.th> --input <song.wav> --output <folder> "
                           "[--from <frame> --to <frame>]");
        if (path)
            *path = detail::utf8ToPath(arguments[i + 1]);
        else if (*frame = frameIn(arguments[i + 1]); !*frame)
            throw BadUsage("--from and --to are frames of the song, counted from 0");
    }
    if (request.weights.empty() || request.input.empty() || request.output.empty())
        throw BadUsage("--weights, --input and --output are all needed");
    if (from || to)
    {
        if (!from || !to || *from >= *to)
            throw BadUsage("--from and --to go together, and --from is the smaller one");
        request.part = SampleRange{*from, *to};
    }
    return request;
}

// The threads that start later inherit it.
void lowerPriority()
{
#if defined(_WIN32)
    if (::GetPriorityClass(::GetCurrentProcess()) != IDLE_PRIORITY_CLASS)
        ::SetPriorityClass(::GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#else
    ::setpriority(PRIO_PROCESS, 0, std::max(::getpriority(PRIO_PROCESS, 0), 10));
#endif
}

std::uint64_t peakBytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    ::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters));
    return counters.PeakWorkingSetSize;
#else
    rusage usage{};
    ::getrusage(RUSAGE_SELF, &usage);
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
#endif
}

// Messages of the system come in the encoding of the computer, so only ASCII goes through.
std::string quoted(std::string_view text)
{
    std::string result = "\"";
    for (const char letter : text)
    {
        if (letter == '"' || letter == '\\')
            result += '\\';
        result += letter >= ' ' && letter <= '~' ? letter : '?';
    }
    return result + '"';
}

ExitCode reportError(std::ostream &output, ExitCode code, std::string_view name, std::string_view message)
{
    output << R"({"type":"error","code":)" << quoted(name) << R"(,"message":)" << quoted(message) << "}" << std::endl;
    return code;
}

// The four files, which get their names together.
class StemFiles
{
  public:
    StemFiles(const std::filesystem::path &folder, int channels, std::int64_t frames,
              std::optional<std::uint64_t> failAfterBytes)
        : left_(failAfterBytes)
    {
        for (const auto *name : kFileNames)
            files_.emplace_back(folder / name);
        const auto header = detail::floatWavHeader(kSampleRate, channels, frames);
        for (auto &file : files_)
            write(file, std::as_bytes(std::span(header)));
    }

    void write(std::span<const std::span<const float>, kStems> interleaved)
    {
        for (std::size_t stem = 0; stem < kStems; ++stem)
            write(files_[stem], std::as_bytes(interleaved[stem]));
    }

    void publish()
    {
        for (auto &file : files_)
            file.publish();
        // If any of them failed, those before it go away again.
        for (auto &file : files_)
            file.keep();
    }

  private:
    void write(UnfinishedFile &file, std::span<const std::byte> bytes)
    {
        if (left_)
        {
            if (bytes.size() > *left_)
                throw WriteError("The disk is full, by request of the test");
            *left_ -= bytes.size();
        }
        file.write(bytes);
    }

    std::deque<UnfinishedFile> files_;
    std::optional<std::uint64_t> left_;
};

void run(const Request &request, const ProgramOptions &options, std::ostream &output)
{
    detail::WavReader song;
    std::string message;
    if (song.open(request.input, 1U << 16U, message) != detail::WavOpenStatus::Ok)
        throw std::runtime_error(message);
    if (song.sampleRate() != kSampleRate)
        throw std::runtime_error("The song is not at 44.1 kHz");
    const SampleRange whole{0, song.frames()};
    const auto part = request.part.value_or(whole);
    if (!whole.contains(part))
        throw std::runtime_error("The song ends before the part that was asked for");
    // Before the minutes of work, because the folder may be wrong.
    StemFiles stems(request.output, song.channels(), part.length(), options.failWriteAfterBytes);
    const auto model = options.openModel(request.weights);

    const auto channels = static_cast<std::size_t>(song.channels());
    std::int64_t position = 0;
    separate(
        song.frames(), song.channels(), part,
        [&](std::int64_t first, std::span<float> interleaved) {
            const auto count = interleaved.size() / channels;
            // Only before the first ones is there something to pass over.
            if ((first > position && !song.skipFrames(first - position, message)) ||
                !song.readInterleaved(interleaved.data(), count, message))
                throw std::runtime_error(message);
            position = first + static_cast<std::int64_t>(count);
        },
        *model, [&](std::span<const std::span<const float>, kStems> interleaved) { stems.write(interleaved); },
        [&](double progress) {
            output << R"({"type":"progress","value":)" << progress << "}" << std::endl;
            // The app is gone, so nobody wants the stems.
            if (!output)
                throw std::runtime_error("Nobody reads the progress any more");
        });
    stems.publish();
}
} // namespace

std::vector<std::string> programArguments([[maybe_unused]] int argc, [[maybe_unused]] char **argv)
{
    std::vector<std::string> arguments;
#if defined(_WIN32)
    // argv has lost the letters that the code page of the computer does not have.
    int count = 0;
    auto *wide = ::CommandLineToArgvW(::GetCommandLineW(), &count);
    if (!wide)
        return arguments;
    for (int i = 1; i < count; ++i)
        arguments.push_back(detail::pathToUtf8(wide[i]));
    ::LocalFree(wide);
#else
    for (int i = 1; i < argc; ++i)
        arguments.emplace_back(argv[i]);
#endif
    return arguments;
}

ExitCode runSeparator(std::span<const std::string> arguments, const ProgramOptions &options, std::ostream &output)
{
    const auto start = std::chrono::steady_clock::now();
    try
    {
        const auto request = parse(arguments);
        lowerPriority();
        run(request, options, output);
        const std::chrono::duration<double> taken = std::chrono::steady_clock::now() - start;
        output << R"({"type":"done","seconds":)" << taken.count() << R"(,"peakBytes":)" << peakBytes() << "}"
               << std::endl;
        return ExitCode::Ok;
    }
    catch (const BadUsage &error)
    {
        return reportError(output, ExitCode::BadUsage, "usage", error.what());
    }
    catch (const ModelUnavailable &error)
    {
        return reportError(output, ExitCode::Unavailable, "unavailable", error.what());
    }
    catch (const UnsupportedDisk &error)
    {
        return reportError(output, ExitCode::UnsupportedDisk, "unsupportedDisk", error.what());
    }
    catch (const WriteError &error)
    {
        return reportError(output, ExitCode::WriteFailed, "writeFailed", error.what());
    }
    catch (const std::bad_alloc &)
    {
        return reportError(output, ExitCode::NoMemory, "noMemory", "There is not enough memory");
    }
    catch (const std::exception &error)
    {
        return reportError(output, ExitCode::Failed, "failed", error.what());
    }
}
} // namespace deejai::separator
